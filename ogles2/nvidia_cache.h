/* SPDX-License-Identifier: MIT */
#ifndef OGLES2_NVIDIA_CACHE_H
#define OGLES2_NVIDIA_CACHE_H

#include <exec/types.h>

struct NvidiaCompileEntry;

#define NVIDIA_COMPILE_CACHE_BYTES (8UL * 1024 * 1024)

struct NvidiaCompileCache
{
    struct NvidiaCompileEntry *first;
    ULONG bytes;
};

/* Successful compiler results only. The caller owns every returned copy. */
BOOL nvidiaCompileCacheGet(struct NvidiaCompileCache *cache, const void *key, ULONG key_bytes,
    void **binary, ULONG *binary_bytes, char **log);
void nvidiaCompileCachePut(struct NvidiaCompileCache *cache, const void *key, ULONG key_bytes,
    const void *binary, ULONG binary_bytes, const char *log);
void nvidiaCompileCacheFree(struct NvidiaCompileCache *cache);

#endif
