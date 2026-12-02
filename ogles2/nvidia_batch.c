/* SPDX-License-Identifier: MIT */
#include "nvidia_batch.h"

#include <boardinfo.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>

struct SavedDraw {
    struct NvidiaProgramDraw draw;
    struct G84RenderState state;
    struct NvidiaStencilState stencil;
    struct NvidiaProgramSamplers samplers;
    APTR storage;
    APTR parameters;
};

struct NvidiaDrawBatch {
    struct NvidiaTarget *target;
    struct Library *card;
    struct NvidiaBatchFence fence;
    ULONG count;
    struct NvidiaProgramBatchDraw items[NVIDIA_PROGRAM_BATCH_MAX];
    struct SavedDraw saved[NVIDIA_PROGRAM_BATCH_MAX];
};

static BOOL legacyDraw(struct Library *card, const struct NvidiaProgramBatchDraw *item)
{
    struct NvidiaProgramDraw draw = *item->draw;
    FLOAT *vertices = NULL;
    if (item->vertex_id_base)
        return FALSE;

    if (item->indices) {
        ULONG stride = draw.slots * 4UL;
        if (stride && item->index_count > 0x7fffffffUL / (stride * sizeof(FLOAT)))
            return FALSE;
        if (stride) {
            vertices = AllocVec(item->index_count * stride * sizeof(FLOAT), MEMF_PUBLIC);
            if (!vertices)
                return FALSE;
            for (ULONG i = 0; i < item->index_count; ++i)
                memcpy(vertices + i * stride, draw.attributes + item->indices[i] * stride, stride * sizeof(FLOAT));
        }
        draw.attributes = vertices;
        draw.vertices = item->index_count;
    }

    BOOL ok;
    if (item->stencil)
        ok = nvidiaDrawStencilProgram(card, &draw, item->samplers, item->stencil);
    else if (item->samplers)
        ok = nvidiaDrawSampledProgram(card, &draw, item->samplers);
    else
        ok = nvidiaDrawProgram(card, &draw);

    if (vertices)
        FreeVec(vertices);
    return ok;
}

/* A rejected packet has not reached the GPU. Split in submission order, and
 * use the older single-draw vector for packets outside the batch footprint. */
static BOOL submit(struct NvidiaDrawBatch *batch, struct NvidiaTarget *target,
    const struct NvidiaProgramBatchDraw *items, ULONG count, LONG *key)
{
    struct Library *card = target->card;
    if (batch && nvidiaHasAsyncInterface(card)) {
        struct NvidiaStreamBatchDraw commands[NVIDIA_PROGRAM_BATCH_MAX];
        for (ULONG i = 0; i < count; ++i) {
            commands[i].command = items[i];
            commands[i].inputs = NULL;
        }

        for (;;) {
            struct NvidiaBatchFence fence;
            LONG queued = nvidiaQueueStreamBatch(card, commands, count, &fence);
            if (queued == NVIDIA_QUEUE_ACCEPTED) {
                batch->card = card;
                batch->fence = target->fence = fence;
                return TRUE;
            }
            if (queued == NVIDIA_QUEUE_REJECTED)
                break;
            if (queued != NVIDIA_QUEUE_BUSY)
                return FALSE;

            /* A P96 screen bitmap may move while the hardware queue drains.
             * Reacquiring refreshes target->locked before revalidation. */
            unlockNvidiaTarget(target, *key);
            *key = 0;
            if (nvidiaWaitBatchFence(card, &fence) != NVIDIA_FENCE_COMPLETE)
                return FALSE;
            struct RenderInfo surface;
            *key = lockNvidiaTarget(target, &surface);
            if (!*key)
                return FALSE;
        }
    }

    /* A singleton outside the async ring's footprint may still fit the
     * synchronous indexed entry, including a nonzero vertex ID base. */
    if (!batch || !nvidiaHasAsyncInterface(card) || count == 1) {
        LONG result = nvidiaDrawProgramBatch(card, items, count);
        if (result != NVIDIA_BATCH_REJECTED)
            return result == NVIDIA_BATCH_COMPLETE;
    }

    if (count == 1)
        return legacyDraw(card, items);

    ULONG left = count / 2;
    return submit(batch, target, items, left, key) && submit(batch, target, items + left, count - left, key);
}

static BOOL immediate(struct NvidiaDrawBatch *batch, struct NvidiaTarget *target, const struct NvidiaProgramBatchDraw *item)
{
    struct RenderInfo surface;
    LONG key = lockNvidiaTarget(target, &surface);
    if (!key)
        return FALSE;
    struct G84RenderState state = *item->draw->state;
    struct NvidiaProgramDraw draw = *item->draw;
    struct NvidiaProgramBatchDraw single = *item;
    state.target.surface = target->render.target.surface;
    draw.state = &state;
    single.draw = &draw;
    BOOL ok = submit(batch, target, &single, 1, &key);
    if (key)
        unlockNvidiaTarget(target, key);
    return ok;
}

BOOL enqueueNvidiaDraws(struct NvidiaDrawBatch *batch)
{
    if (!batch || !batch->count)
        return TRUE;

    struct NvidiaTarget *target = batch->target;
    struct RenderInfo surface;
    LONG key = lockNvidiaTarget(target, &surface);
    BOOL ok = FALSE;
    if (key) {
        for (ULONG i = 0; i < batch->count; ++i)
            batch->saved[i].state.target.surface = target->render.target.surface;
        ok = submit(batch, target, batch->items, batch->count, &key);
        if (key)
            unlockNvidiaTarget(target, key);
    }

    for (ULONG i = 0; i < batch->count; ++i) {
        if (batch->saved[i].parameters)
            FreeVec(batch->saved[i].parameters);
        if (batch->saved[i].storage)
            FreeVec(batch->saved[i].storage);
    }
    batch->count = 0;
    batch->target = NULL;
    return ok;
}

BOOL getNvidiaDrawFence(const struct NvidiaDrawBatch *batch, struct NvidiaBatchFence *fence)
{
    if (!batch || !batch->fence.board)
        return FALSE;

    *fence = batch->fence;
    return TRUE;
}

BOOL flushNvidiaDraws(struct NvidiaDrawBatch *batch)
{
    BOOL ok = enqueueNvidiaDraws(batch);
    if (batch && batch->fence.board) {
        LONG result = nvidiaWaitBatchFence(batch->card, &batch->fence);
        batch->fence.board = NULL;
        if (result != NVIDIA_FENCE_COMPLETE)
            return FALSE;
    }
    return ok;
}

static BOOL saveDraw(struct NvidiaDrawBatch *batch, struct NvidiaTarget *target,
    const struct NvidiaProgramBatchDraw *item, APTR storage)
{
    struct SavedDraw *saved = &batch->saved[batch->count];
    struct NvidiaProgramBatchDraw *copy = &batch->items[batch->count];
    const struct NvidiaProgramDraw *draw = item->draw;
    const struct NvidiaProgramSamplers *s = item->samplers;

    ULONG vu = draw->vertex_uniform_bytes, fu = draw->fragment_uniform_bytes;
    ULONG vs = s ? s->vertex_count * sizeof(*s->vertex) : 0;
    ULONG fs = s ? s->fragment_count * sizeof(*s->fragment) : 0;
    if (vu > 0x7fffffffUL - vs - fs || fu > 0x7fffffffUL - vs - fs - vu)
        return FALSE;
    ULONG bytes = vu + fu + vs + fs;
    UBYTE *p = bytes ? AllocVec(bytes, MEMF_PUBLIC) : NULL;
    if (bytes && !p)
        return FALSE;

    saved->storage = storage;
    saved->parameters = p;
    saved->state = *draw->state;
    saved->state.target.surface = NULL;
    saved->draw = *draw;
    saved->draw.state = &saved->state;
    saved->draw.vertex_uniforms = NULL;
    saved->draw.fragment_uniforms = NULL;
    *copy = *item;
    copy->draw = &saved->draw;
    if (vu) {
        memcpy(p, draw->vertex_uniforms, vu);
        saved->draw.vertex_uniforms = (const ULONG *)p;
        p += vu;
    }
    if (fu) {
        memcpy(p, draw->fragment_uniforms, fu);
        saved->draw.fragment_uniforms = (const ULONG *)p;
        p += fu;
    }
    if (s) {
        saved->samplers = *s;
        saved->samplers.vertex = NULL;
        saved->samplers.fragment = NULL;
        copy->samplers = &saved->samplers;
        if (vs) {
            memcpy(p, s->vertex, vs);
            saved->samplers.vertex = (const struct NvidiaSampler2D *)p;
            p += vs;
        }
        if (fs) {
            memcpy(p, s->fragment, fs);
            saved->samplers.fragment = (const struct NvidiaSampler2D *)p;
        }
    }
    if (item->stencil) {
        saved->stencil = *item->stencil;
        copy->stencil = &saved->stencil;
    }
    batch->target = target;
    ++batch->count;
    return TRUE;
}

BOOL queueNvidiaDraw(struct NvidiaDrawBatch **slot, struct NvidiaTarget *target,
    const struct NvidiaProgramBatchDraw *item, APTR storage, BOOL defer)
{
    struct NvidiaDrawBatch *batch = *slot;
    BOOL ok = TRUE;
    if (batch && batch->count && (batch->target != target || !defer))
        ok = enqueueNvidiaDraws(batch);

    if (ok && (defer || nvidiaHasAsyncInterface(target->card)) && nvidiaHasBatchInterface(target->card)) {
        if (!batch) {
            batch = AllocVec(sizeof(*batch), MEMF_PUBLIC | MEMF_CLEAR);
            *slot = batch;
        }
        if (defer && batch && saveDraw(batch, target, item, storage))
            return batch->count < NVIDIA_PROGRAM_BATCH_MAX || enqueueNvidiaDraws(batch);
    }

    if (ok)
        ok = enqueueNvidiaDraws(batch) && immediate(batch, target, item);
    if (storage)
        FreeVec(storage);
    return ok;
}

void freeNvidiaDrawBatch(struct NvidiaDrawBatch *batch)
{
    if (batch)
        FreeVec(batch);
}
