/* SPDX-License-Identifier: MIT */
#ifndef OGLES_NVIDIA_BATCH_H
#define OGLES_NVIDIA_BATCH_H

#include "nvidia_target.h"

struct NvidiaDrawBatch;

/* The caller transfers one AllocVec block containing any attributes and indices.
 * Uniforms, sampler descriptors, stencil and render state are copied if deferred.
 * The target must be unlocked on entry. Its bitmap is locked during submission.
 * Call flush before changing/freeing referenced board allocations or programs. */
BOOL queueNvidiaDraw(struct NvidiaDrawBatch **batch, struct NvidiaTarget *target,
    const struct NvidiaProgramBatchDraw *item, APTR storage, BOOL defer);
BOOL flushNvidiaDraws(struct NvidiaDrawBatch *batch);
void freeNvidiaDrawBatch(struct NvidiaDrawBatch *batch);

#endif
