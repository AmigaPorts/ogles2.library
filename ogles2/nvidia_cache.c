/* SPDX-License-Identifier: MIT */
#include "nvidia_cache.h"
#include "blake3.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>

/* This is disposable CPU compiler output, never a shared card program or
 * uniform state. Bound retained memory independently of application lifetime. */
struct NvidiaCompileEntry
{
    struct NvidiaCompileEntry *next;
    UBYTE hash[32];
    ULONG bytes, key_bytes, binary_bytes, log_bytes;
    UBYTE data[];
};

static void hashKey(const void *key, ULONG bytes, UBYTE hash[32])
{
    struct blake3 state;
    blake3_init(&state);
    blake3_update(&state, key, bytes);
    blake3_final(&state, hash);
}

BOOL nvidiaCompileCacheGet(struct NvidiaCompileCache *cache, const void *key, ULONG key_bytes,
    void **binary, ULONG *binary_bytes, char **log)
{
    UBYTE hash[32];
    hashKey(key, key_bytes, hash);

    for (struct NvidiaCompileEntry **at = &cache->first; *at; at = &(*at)->next) {
        struct NvidiaCompileEntry *entry = *at;
        if (entry->key_bytes != key_bytes || memcmp(entry->hash, hash, sizeof(hash)) ||
            memcmp(entry->data, key, key_bytes)) {
            continue;
        }

        void *copy = entry->binary_bytes ? AllocVec(entry->binary_bytes, MEMF_ANY) : NULL;
        char *info = entry->log_bytes ? AllocVec(entry->log_bytes, MEMF_ANY) : NULL;
        if ((entry->binary_bytes && !copy) || (entry->log_bytes && !info)) {
            if (copy) {
                FreeVec(copy);
            }
            if (info) {
                FreeVec(info);
            }
            return FALSE;
        }

        if (copy) {
            memcpy(copy, entry->data + key_bytes, entry->binary_bytes);
        }
        if (info) {
            memcpy(info, entry->data + key_bytes + entry->binary_bytes, entry->log_bytes);
        }

        *at = entry->next;
        entry->next = cache->first;
        cache->first = entry;
        *binary = copy;
        *binary_bytes = entry->binary_bytes;
        *log = info;
        return TRUE;
    }
    return FALSE;
}

void nvidiaCompileCachePut(struct NvidiaCompileCache *cache, const void *key, ULONG key_bytes,
    const void *binary, ULONG binary_bytes, const char *log)
{
    ULONG log_bytes = log ? strlen(log) + 1 : 0;
    if (key_bytes > NVIDIA_COMPILE_CACHE_BYTES || binary_bytes > NVIDIA_COMPILE_CACHE_BYTES ||
        log_bytes > NVIDIA_COMPILE_CACHE_BYTES) {
        return;
    }

    ULONG bytes = sizeof(struct NvidiaCompileEntry) + key_bytes + binary_bytes + log_bytes;
    if (bytes > NVIDIA_COMPILE_CACHE_BYTES) {
        return;
    }

    struct NvidiaCompileEntry *entry = AllocVec(bytes, MEMF_ANY);
    if (!entry) {
        return;
    }

    hashKey(key, key_bytes, entry->hash);
    entry->bytes = bytes;
    entry->key_bytes = key_bytes;
    entry->binary_bytes = binary_bytes;
    entry->log_bytes = log_bytes;
    memcpy(entry->data, key, key_bytes);
    if (binary_bytes) {
        memcpy(entry->data + key_bytes, binary, binary_bytes);
    }
    if (log_bytes) {
        memcpy(entry->data + key_bytes + binary_bytes, log, log_bytes);
    }

    while (cache->bytes > NVIDIA_COMPILE_CACHE_BYTES - bytes) {
        struct NvidiaCompileEntry **last = &cache->first;
        while ((*last)->next) {
            last = &(*last)->next;
        }
        cache->bytes -= (*last)->bytes;
        FreeVec(*last);
        *last = NULL;
    }

    entry->next = cache->first;
    cache->first = entry;
    cache->bytes += bytes;
}

void nvidiaCompileCacheFree(struct NvidiaCompileCache *cache)
{
    while (cache->first) {
        struct NvidiaCompileEntry *entry = cache->first;
        cache->first = entry->next;
        FreeVec(entry);
    }
    cache->bytes = 0;
}
