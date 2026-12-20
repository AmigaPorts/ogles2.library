/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include "rtg_draw.h"
#include <exec/memory.h>
#include <graphics/displayinfo.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/rtg3d.h>
#include <proto/Picasso96.h>
#include <intuition/intuition.h>
#include <string.h>
#include <rtg3d/window.h>

enum { OGLES2_RTG_BATCH_DRAWS = 24 };

struct OGLES2RTGSavedDraw {
    struct RTG3DBindings bindings;
    struct RTG3DDepthBiasRaster raster;
    struct RTG3DVertexAttrib attribs[OGLES2_MAX_VERTEX_ATTRIBS];
    struct RTG3DTextureBinding textures[OGLES2_MAX_TEXTURE_UNITS];
    void *uniforms;
    ULONG uniformCapacity;
    struct RTG3DTarget target;
    RTG3DHandle color;
    RTG3DHandle transientBuffer;
};

struct OGLES2RTGBatch {
    struct RTG3DCommand commands[OGLES2_RTG_BATCH_DRAWS];
    struct OGLES2RTGSavedDraw saved[OGLES2_RTG_BATCH_DRAWS];
    ULONG count;
    RTG3DHandle retiredImages[OGLES2_RTG_BATCH_DRAWS];
    ULONG retiredCount;
};

static APTR bitmapBoard(struct Library *P96Base, struct BitMap *bm)
{
    struct RenderInfo surface;
    LONG key = p96LockBitMap(bm, (UBYTE *)&surface, sizeof(surface));
    if (!key)
        return NULL;
    APTR board = NULL;
    if (p96GetBitMapAttr(bm, P96BMA_ISP96) && p96GetBitMapAttr(bm, P96BMA_ISONBOARD))
        board = (APTR)p96GetBitMapAttr(bm, P96BMA_BOARDMEMBASE);
    p96UnlockBitMap(bm, key);
    return board;
}

/* A missing provider does not make another card's display a V3D target.
 * Check the screen owner even when the window renders to a RAM bitmap. */
BOOL ogles2_display_v3d_target(struct OGLES2Display *d)
{
    struct Library *P96Base = OpenLibrary("Picasso96API.library", 2);
    if (P96Base) {
        struct BitMap *front = d->screen ? d->screen->RastPort.BitMap : d->bitmap;
        APTR owner = bitmapBoard(P96Base, front);
        CloseLibrary(P96Base);

        if (owner && owner != ogles2_device_vc4_base()) {
            return FALSE;
        }
    }

    if (d->private_window || !ogles2_display_lock(d)) {
        return FALSE;
    }
    ogles2_display_unlock(d);
    return TRUE;
}

LONG ogles2_open_rtg(struct OGLES2Context *ctx)
{
    const struct OGLES2Display *d = &ctx->display;
    struct Library *RTG3DBase = OpenLibrary("rtg3d.library", RTG3D_ABI_VERSION);
    if (!RTG3DBase)
        return RTG3D_NO_PROVIDER;
    struct OGLES2RTGDraw *owner = AllocVec(sizeof(*owner), MEMF_ANY | MEMF_CLEAR);
    if (!owner) {
        CloseLibrary(RTG3DBase);
        return RTG3D_NO_MEMORY;
    }
    struct RTG3DMultisampleOpenInfo request = {
        .open = {.size = ctx->msaa ? sizeof(request) : sizeof(request.open),
            .abiVersion = RTG3D_ABI_VERSION,
            .bitmap = d->screen ? d->screen->RastPort.BitMap : d->bitmap,
            .modeID = d->screen ? GetVPModeID(&d->screen->ViewPort) : INVALID_ID,
            .drawableWidth = d->width, .drawableHeight = d->height},
        .samples = ctx->msaa ? 4 : 1};
    owner->binding.size = sizeof(owner->binding);
    owner->binding.abiVersion = RTG3D_ABI_VERSION;
    LONG rc = RTG3DOpen(&request.open, &owner->binding);
    if (!rc) {
        owner->caps.size = sizeof(owner->caps);
        rc = owner->binding.operations->getCaps(owner->binding.context, &owner->caps);
        if (!rc && (!owner->caps.maxColorAttachments || d->width > owner->caps.maxImageWidth ||
            d->height > owner->caps.maxImageHeight))
            rc = RTG3D_UNSUPPORTED;
        if (!rc && d->window && !d->direct) {
            owner->window = rtg3dAllocWindow(d->window, &owner->binding, owner->caps.features, d->width, d->height);
            if (!owner->window) {
                rc = RTG3D_NO_MEMORY;
            }
        }
        if (!rc) {
            owner->program = ogles2_rtg_program;
            owner->ctx = ctx;
            owner->registry = RTG3DBase;
            ctx->rtg_draw = owner;
            return RTG3D_OK;
        }
        RTG3DClose(&owner->binding);
    }
    FreeVec(owner);
    CloseLibrary(RTG3DBase);
    return rc;
}

void ogles2_close_rtg(struct OGLES2Context *ctx)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    if (!owner || !owner->registry)
        return;
    struct Library *RTG3DBase = owner->registry;
    ogles2_rtg_enqueue(owner);
    if (owner->batch) {
        for (unsigned i = 0; i < OGLES2_RTG_BATCH_DRAWS; ++i) {
            if (owner->batch->saved[i].uniforms)
                FreeVec(owner->batch->saved[i].uniforms);
        }
        FreeVec(owner->batch);
        owner->batch = NULL;
    }
    ogles2_log("RTG3D batches: packets %lu grouped %lu largest %lu resource flushes %lu program flushes %lu",
        owner->packets, owner->groupedPackets, owner->largestPacket, owner->resourceFlushes, owner->programFlushes);
    ogles2_log("RTG3D resource flush causes: full-buffer %lu partial-buffer %lu constant %lu buffer-retire %lu texture-retire %lu",
        owner->resourceFlushReasons[OGLES2_RTG_FLUSH_BUFFER_FULL],
        owner->resourceFlushReasons[OGLES2_RTG_FLUSH_BUFFER_PARTIAL],
        owner->resourceFlushReasons[OGLES2_RTG_FLUSH_CONSTANT],
        owner->resourceFlushReasons[OGLES2_RTG_FLUSH_BUFFER_RETIRE],
        owner->resourceFlushReasons[OGLES2_RTG_FLUSH_TEXTURE_RETIRE]);
    ogles2_log("RTG3D orphan pool: rotations %lu fallbacks %lu handles %lu bytes %lu",
        owner->bufferRotations, owner->rotationFallbacks, owner->spareCount, owner->spareBytes);
    for (ULONG i = 0; i < owner->spareCount; ++i) {
        owner->binding.operations->destroyResource(owner->binding.context, owner->spareBuffers[i].handle);
    }
    ogles2_log("RTG3D rendering: submitted %lu rejected %lu frontend rejected %lu presented %lu present failures %lu",
        owner->submitted, owner->rejected, owner->frontRejected, owner->presented, owner->presentFailed);
    rtg3dFreeWindow(owner->window);
    ogles2_rtg_drop_images(owner);
    RTG3DClose(&owner->binding);
    ctx->rtg_draw = NULL;
    FreeVec(owner);
    CloseLibrary(RTG3DBase);
}

static void advanceFence(struct OGLES2RTGDraw *owner)
{
    owner->firstPending = (owner->firstPending + 1) % OGLES2_RTG_TRACKED_FENCES;
    --owner->countPending;
}

static void rememberFence(struct OGLES2RTGDraw *owner, RTG3DFence fence)
{
    if (!fence || fence == owner->lastFence)
        return;
    if (owner->countPending == OGLES2_RTG_TRACKED_FENCES)
        advanceFence(owner);
    unsigned tail = (owner->firstPending + owner->countPending) % OGLES2_RTG_TRACKED_FENCES;
    owner->pending[tail] = fence;
    ++owner->countPending;
    owner->lastFence = fence;
}

static LONG waitForRoom(struct OGLES2RTGDraw *owner)
{
    const struct RTG3DOperations *ops = owner->binding.operations;
    APTR context = owner->binding.context;
    while (owner->countPending) {
        RTG3DFence fence = owner->pending[owner->firstPending];
        LONG rc = ops->poll(context, fence);
        if (rc == RTG3D_BUSY) {
            rc = ops->wait(context, fence);
            if (rc == RTG3D_OK)
                advanceFence(owner);
            return rc;
        }
        if (rc != RTG3D_OK)
            return rc;
        advanceFence(owner);
    }
    return RTG3D_OK;
}

BOOL ogles2_rtg_finish(struct OGLES2Context *ctx)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    if (ogles2_rtg_enqueue(owner) != RTG3D_OK)
        return FALSE;
    if (!owner->lastFence)
        return TRUE;
    if (owner->binding.operations->wait(owner->binding.context, owner->lastFence) != RTG3D_OK) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return FALSE;
    }
    owner->countPending = 0;
    return TRUE;
}

static LONG submitCommands(struct OGLES2RTGDraw *owner, const struct RTG3DCommand *commands, ULONG count)
{
    const struct RTG3DOperations *ops = owner->binding.operations;
    APTR context = owner->binding.context;
    RTG3DFence fence = 0;
    LONG rc = ops->submit(context, commands, count, &fence);

    while (rc == RTG3D_BUSY && owner->countPending) {
        rc = waitForRoom(owner);
        if (rc != RTG3D_OK)
            break;
        rc = ops->submit(context, commands, count, &fence);
    }

    // A provider can reject a command group before recording any work.
    if (count > 1 && (rc == RTG3D_UNSUPPORTED || rc == RTG3D_INVALID)) {
        ULONG left = count / 2;
        LONG first = submitCommands(owner, commands, left);
        if (first == RTG3D_DEVICE_LOST || first == RTG3D_BUSY)
            return first;
        LONG second = submitCommands(owner, commands + left, count - left);
        return first == RTG3D_OK ? second : first;
    }
    if (rc != RTG3D_OK) {
        if (!owner->rejected)
            ogles2_log("RTG3D first rejected command kind %lu status %ld", commands->kind, rc);
        owner->rejected += count;
        return rc;
    }

    owner->submitted += count;
    ++owner->packets;
    owner->groupedPackets += count > 1;
    if (count > owner->largestPacket)
        owner->largestPacket = count;
    rememberFence(owner, fence);
    return RTG3D_OK;
}

static BOOL saveDraw(struct OGLES2RTGBatch *batch, const struct RTG3DCommand *command, RTG3DHandle transientBuffer)
{
    struct OGLES2RTGSavedDraw *saved = &batch->saved[batch->count];
    struct RTG3DCommand *queued = &batch->commands[batch->count];
    const struct RTG3DTarget *target = command->kind == RTG3D_CLEAR ?
        command->data.clear.target : command->data.draw.target;

    /* An isolated offscreen pass can start while the application prepares
     * its next draw. Keep consecutive work together after a queued clear. */
    if (target && command->kind == RTG3D_DRAW && !batch->count) {
        return FALSE;
    }

    /* Both the target and its attachment list belong to the caller's stack. */
    if (target) {
        saved->target = *target;
        if (target->colorCount == 1 && target->colors && !target->depthStencil) {
            saved->color = target->colors[0];
            saved->target.colors = &saved->color;
        } else if (target->colorCount || !target->depthStencil) {
            return FALSE;
        }
    }

    if (command->kind == RTG3D_CLEAR) {
        saved->transientBuffer = 0;
        *queued = *command;
        queued->data.clear.target = target ? &saved->target : NULL;
        ++batch->count;
        return TRUE;
    }

    const struct RTG3DDraw *draw = &command->data.draw;
    const struct RTG3DBindings *source = draw->bindings;
    if (source->storageCount || source->attribCount > OGLES2_MAX_VERTEX_ATTRIBS ||
        source->textureCount > OGLES2_MAX_TEXTURE_UNITS ||
        draw->raster->size > sizeof(struct RTG3DDepthBiasRaster) ||
        source->uniformCount > INT32_MAX / sizeof(struct RTG3DUniform))
        return FALSE;

    ULONG uniformBytes = source->uniformCount * sizeof(struct RTG3DUniform);
    for (ULONG i = 0; i < source->uniformCount; ++i) {
        ULONG bytes = source->uniforms[i].byteCount;
        if (bytes > INT32_MAX - uniformBytes)
            return FALSE;
        uniformBytes += bytes;
    }

    if (uniformBytes > saved->uniformCapacity) {
        void *buffer = AllocVec(uniformBytes, MEMF_ANY);
        if (!buffer)
            return FALSE;
        if (saved->uniforms)
            FreeVec(saved->uniforms);
        saved->uniforms = buffer;
        saved->uniformCapacity = uniformBytes;
    }

    saved->bindings = *source;
    memcpy(&saved->raster, draw->raster, draw->raster->size);
    if (source->attribCount)
        memcpy(saved->attribs, source->attribs, source->attribCount * sizeof(*saved->attribs));
    if (source->textureCount)
        memcpy(saved->textures, source->textures, source->textureCount * sizeof(*saved->textures));
    saved->bindings.attribs = saved->attribs;
    saved->bindings.textures = saved->textures;
    saved->bindings.uniforms = saved->uniforms;
    if (source->uniformCount) {
        struct RTG3DUniform *uniforms = saved->uniforms;
        UBYTE *values = (void *)(uniforms + source->uniformCount);
        for (ULONG i = 0; i < source->uniformCount; ++i) {
            uniforms[i] = source->uniforms[i];
            uniforms[i].values = values;
            if (uniforms[i].byteCount)
                memcpy(values, source->uniforms[i].values, uniforms[i].byteCount);
            values += uniforms[i].byteCount;
        }
    }

    ++batch->count;
    *queued = *command;
    queued->data.draw.target = target ? &saved->target : NULL;
    queued->data.draw.bindings = &saved->bindings;
    queued->data.draw.raster = &saved->raster.raster;
    saved->transientBuffer = transientBuffer;
    return TRUE;
}

LONG ogles2_rtg_enqueue(struct OGLES2RTGDraw *owner)
{
    struct OGLES2RTGBatch *batch = owner ? owner->batch : NULL;
    if (!batch || !batch->count)
        return RTG3D_OK;

    ULONG count = batch->count;
    batch->count = 0;
    LONG rc = submitCommands(owner, batch->commands, count);
    for (ULONG i = 0; i < batch->retiredCount; ++i) {
        owner->binding.operations->destroyResource(owner->binding.context, batch->retiredImages[i]);
    }
    batch->retiredCount = 0;
    for (ULONG i = 0; i < count; ++i) {
        RTG3DHandle handle = batch->saved[i].transientBuffer;
        if (handle) {
            owner->binding.operations->destroyResource(owner->binding.context, handle);
            batch->saved[i].transientBuffer = 0;
        }
    }
    if (rc != RTG3D_OK && owner->ctx->error == GL_NO_ERROR)
        owner->ctx->error = rc == RTG3D_NO_MEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION;
    return rc;
}

LONG ogles2_rtg_queue(struct OGLES2RTGDraw *owner, const struct RTG3DCommand *command, RTG3DHandle transientBuffer)
{
    if (!owner->ctx->share_lock) {
        if (!owner->batch)
            owner->batch = AllocVec(sizeof(*owner->batch), MEMF_ANY | MEMF_CLEAR);
        if (owner->batch && saveDraw(owner->batch, command, transientBuffer)) {
            if (owner->batch->count == OGLES2_RTG_BATCH_DRAWS)
                return ogles2_rtg_enqueue(owner);
            return RTG3D_OK;
        }
    }

    LONG rc = ogles2_rtg_enqueue(owner);
    if (rc == RTG3D_OK)
        rc = submitCommands(owner, command, 1);
    if (transientBuffer)
        owner->binding.operations->destroyResource(owner->binding.context, transientBuffer);
    return rc;
}

BOOL ogles2_rtg_resource_queued(const struct OGLES2RTGDraw *owner, RTG3DHandle handle)
{
    if (!owner->batch || !handle) {
        return FALSE;
    }

    for (ULONG i = 0; i < owner->batch->count; ++i) {
        const struct RTG3DCommand *command = &owner->batch->commands[i];
        const struct RTG3DTarget *target = command->kind == RTG3D_CLEAR ?
            command->data.clear.target : command->data.draw.target;
        if (target && (target->depthStencil == handle || (target->colorCount && target->colors[0] == handle))) {
            return TRUE;
        }
        if (command->kind != RTG3D_DRAW) {
            continue;
        }

        const struct RTG3DDraw *draw = &command->data.draw;
        const struct RTG3DBindings *bindings = draw->bindings;
        BOOL used = draw->indexBuffer == handle;
        for (ULONG a = 0; !used && a < bindings->attribCount; ++a)
            used = bindings->attribs[a].buffer == handle;
        for (ULONG t = 0; !used && t < bindings->textureCount; ++t)
            used = bindings->textures[t].image == handle;
        if (used) {
            return TRUE;
        }
    }
    return FALSE;
}

/* A queued draw still owns the old image after a texture is redefined.
 * Keep its handle through submission, just like a transient vertex buffer. */
void ogles2_rtg_retire_image(struct OGLES2RTGDraw *owner, RTG3DHandle handle)
{
    struct OGLES2RTGBatch *batch = owner->batch;
    if (ogles2_rtg_resource_queued(owner, handle)) {
        if (batch->retiredCount < OGLES2_RTG_BATCH_DRAWS) {
            batch->retiredImages[batch->retiredCount++] = handle;
            return;
        }
        ogles2_rtg_flush_resource(owner, handle, OGLES2_RTG_FLUSH_TEXTURE_RETIRE);
    }
    owner->binding.operations->destroyResource(owner->binding.context, handle);
}

/* Resource creation and the provider's upload staging area can both need
 * the storage still held by this batch. Retry only after releasing images. */
LONG ogles2_rtg_reclaim_images(struct OGLES2RTGDraw *owner)
{
    if (!owner->batch || !owner->batch->retiredCount) {
        return RTG3D_NO_MEMORY;
    }
    ++owner->resourceFlushes;
    ++owner->resourceFlushReasons[OGLES2_RTG_FLUSH_TEXTURE_RETIRE];
    return ogles2_rtg_enqueue(owner);
}

LONG ogles2_rtg_create_resource(struct OGLES2RTGDraw *owner, const struct RTG3DResourceInfo *info,
    RTG3DHandle *handle)
{
    struct RTG3DBinding *bind = &owner->binding;
    LONG rc = bind->operations->createResource(bind->context, info, handle);
    if (rc == RTG3D_NO_MEMORY) {
        rc = ogles2_rtg_reclaim_images(owner);
        if (rc == RTG3D_OK) {
            rc = bind->operations->createResource(bind->context, info, handle);
        }
    }
    return rc;
}

LONG ogles2_rtg_flush_resource(struct OGLES2RTGDraw *owner, RTG3DHandle handle, enum OGLES2RTGFlushReason reason)
{
    if (!ogles2_rtg_resource_queued(owner, handle)) {
        return RTG3D_OK;
    }

    ++owner->resourceFlushes;
    ++owner->resourceFlushReasons[reason];
    return ogles2_rtg_enqueue(owner);
}

void ogles2_rtg_flush_program(struct OGLES2RTGDraw *owner, RTG3DHandle handle)
{
    if (!owner->batch)
        return;
    for (ULONG i = 0; i < owner->batch->count; ++i) {
        const struct RTG3DCommand *command = &owner->batch->commands[i];
        if (command->kind == RTG3D_DRAW && command->data.draw.program == handle) {
            ++owner->programFlushes;
            ogles2_rtg_enqueue(owner);
            return;
        }
    }
}

static LONG edge(int64_t v, UWORD size)
{
    return v < 0 ? 0 : v > size ? size : (LONG)v;
}

void ogles2_rtg_clear(struct OGLES2Context *ctx, GLbitfield mask)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    const struct OGLES2State *s = &ctx->state;
    if (!ctx->fb_draw_mask) mask &= ~GL_COLOR_BUFFER_BIT;
    if (!ctx->fb_depth_bits || !s->depth_mask) mask &= ~GL_DEPTH_BUFFER_BIT;
    if (!ctx->fb_stencil_bits) mask &= ~GL_STENCIL_BUFFER_BIT;
    if (!mask)
        return;
    LONG x0 = 0, y0 = 0, x1 = ctx->fb_w, y1 = ctx->fb_h;
    if (s->caps & OGLES2_CAP_SCISSOR_TEST) {
        x0 = edge(ctx->scissor[0], ctx->fb_w);
        y0 = edge(ctx->scissor[1], ctx->fb_h);
        x1 = edge((int64_t)ctx->scissor[0] + ctx->scissor[2], ctx->fb_w);
        y1 = edge((int64_t)ctx->scissor[1] + ctx->scissor[3], ctx->fb_h);
        if (x1 <= x0 || y1 <= y0) return;
    }
    struct RTG3DCommand cmd = {.size = sizeof(cmd), .kind = RTG3D_CLEAR};
    struct RTG3DClear *clear = &cmd.data.clear;
    *clear = (struct RTG3DClear){.mask = mask, .rect = {x0,y0,(ULONG)(x1-x0),(ULONG)(y1-y0)},
        .depth = s->clear_depth, .stencil = s->clear_stencil, .stencilWriteMask = s->stencil_write_mask[0]};
    memcpy(clear->color, s->clear_color, sizeof(clear->color));
    for (unsigned i = 0; i < 4; ++i)
        if (s->color_mask[i]) clear->colorWriteMask |= 1U << i;
    RTG3DHandle handle;
    struct RTG3DTarget target;
    struct OGLES2Texture *attachment = NULL;
    LONG rc = RTG3D_OK;
    if (ctx->draw_fb) {
        rc = ogles2_rtg_fbo_attachment(ctx, &attachment, &handle, &target);
        clear->target = &target;
    }
    if (rc == RTG3D_OK)
        rc = ogles2_rtg_queue(owner, &cmd, 0);
    if (rc != RTG3D_OK) {
        ogles2_error(ctx, rc == RTG3D_NO_MEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION);
    } else if (attachment && (target.depthStencil ? (mask & GL_DEPTH_BUFFER_BIT) : clear->colorWriteMask)) {
        ogles2_rtg_attachment_written(owner, attachment);
    }
}

void ogles2_rtg_present(struct OGLES2Context *ctx)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    if (ogles2_rtg_enqueue(owner) != RTG3D_OK)
        return;
    if (owner->window) {
        if (ctx->display.vsync) {
            WaitTOF();
        }
        LONG result = rtg3dPresentWindow(owner->window, &owner->lastFence);
        if (result != RTG3D_OK) {
            if (!owner->presentFailed++) {
                ogles2_log("RTG3D first window presentation failure status %ld", result);
            }
            ogles2_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        ++owner->presented;
        ++ctx->frames;
        return;
    }
    struct RTG3DPresentInfo present = {.size = sizeof(present), .bitmap = ctx->display.bitmap,
        .sourceRect = {0, 0, ctx->width, ctx->height}, .after = owner->lastFence};
    RTG3DFence fence = 0;
    const struct RTG3DOperations *ops = owner->binding.operations;
    APTR context = owner->binding.context;
    LONG rc = ops->present(context, &present, &fence);
    while (rc == RTG3D_BUSY && owner->countPending) {
        rc = waitForRoom(owner);
        if (rc != RTG3D_OK)
            break;
        rc = ops->present(context, &present, &fence);
    }
    if (rc || !fence) {
        if (!owner->presentFailed++)
            ogles2_log("RTG3D first presentation failure status %ld fence %lu", rc, fence);
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    ++owner->presented;
    rememberFence(owner, fence);
    ++ctx->frames;
}
