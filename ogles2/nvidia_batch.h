/* SPDX-License-Identifier: MIT */
#ifndef OGLES_NVIDIA_BATCH_H
#define OGLES_NVIDIA_BATCH_H

#include "nvidia_target.h"

struct NvidiaDrawBatch;

/* The caller transfers one AllocVec block containing any attributes and indices.
 * Uniforms, sampler descriptors, stencil and render state are copied if deferred.
 * The target must be unlocked on entry. Its bitmap is locked during submission.
 * Enqueue submits captured work. Flush also waits for its last GPU fence.
 * The caller finishes every relevant context before mutating shared VRAM. */
BOOL queueNvidiaDraw(struct NvidiaDrawBatch **batch, struct NvidiaTarget *target,
    const struct NvidiaProgramBatchDraw *item, const struct NvidiaRasterState *raster, APTR storage, BOOL defer);
BOOL queueNvidiaClear(struct NvidiaDrawBatch **batch, struct NvidiaTarget *target,
    const struct G84RenderCommand *command, const struct NvidiaStencilState *stencil);
BOOL enqueueNvidiaDraws(struct NvidiaDrawBatch *batch);
BOOL getNvidiaDrawFence(const struct NvidiaDrawBatch *batch, struct NvidiaBatchFence *fence);
BOOL flushNvidiaDraws(struct NvidiaDrawBatch *batch);
void freeNvidiaDrawBatch(struct NvidiaDrawBatch *batch);

#endif
