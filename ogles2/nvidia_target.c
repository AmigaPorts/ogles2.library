/* SPDX-License-Identifier: MIT */
#include "nvidia_target.h"

#define __NOLIBBASE__
#include <boardinfo.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/Picasso96.h>

static LONG lockBitmap(
    const struct NvidiaTarget* target, struct BitMap* bitmap, struct RenderInfo* surface, struct BoardInfo** owner)
{
    if (!bitmap || !target->p96)
        return 0;

    struct Library* P96Base = target->p96;
    LONG key = p96LockBitMap(bitmap, (UBYTE*)surface, sizeof(*surface));
    if (key) {
        struct BoardInfo* board = nvidiaDrawingBoard(target->card, surface);
        if (!board || (target->board && board != target->board)) {
            p96UnlockBitMap(bitmap, key);
            return 0;
        }
        if (owner)
            *owner = board;
    }
    return key;
}

enum NvidiaOwner acquireNvidiaTarget(struct ExecBase* SysBase, struct BitMap* bitmap, struct NvidiaTarget* target)
{
    if (target->card || !bitmap)
        return FALSE;

    struct NvidiaTarget candidate = {0};
    candidate.card = OpenLibrary("nvidia.card", 1);
    if (nvidiaHasDrawingInterface(candidate.card))
        candidate.p96 = OpenLibrary("Picasso96API.library", 2);

    struct Library* P96Base = candidate.p96;
    struct RenderInfo surface;
    LONG key = lockBitmap(&candidate, bitmap, &surface, &candidate.board);
    if (key) {
        if (nvidiaHasProgramInterface(candidate.card))
            candidate.chipset = nvidiaProgramTarget(candidate.card, &surface);
        p96UnlockBitMap(bitmap, key);
    }

    if (candidate.chipset != 0x126 || !candidate.board || !candidate.board->AllocCardMem ||
        !candidate.board->FreeCardMem) {
        enum NvidiaOwner result = candidate.board ? NVIDIA_UNSUPPORTED : NVIDIA_FOREIGN;
        releaseNvidiaTarget(SysBase, &candidate);
        return result;
    }

    *target = candidate;
    return NVIDIA_PROGRAMMABLE;
}

BOOL nvidiaOwnsDrawable(struct ExecBase* SysBase, struct BitMap* bitmap)
{
    struct NvidiaTarget target = {0};
    enum NvidiaOwner owner = acquireNvidiaTarget(SysBase, bitmap, &target);
    releaseNvidiaTarget(SysBase, &target);
    return owner != NVIDIA_FOREIGN;
}

BOOL ownsNvidiaBitmap(const struct NvidiaTarget* target, struct BitMap* bitmap)
{
    if (!target->board)
        return FALSE;
    struct Library* P96Base = target->p96;
    struct RenderInfo surface;
    LONG key = lockBitmap(target, bitmap, &surface, NULL);
    if (key)
        p96UnlockBitMap(bitmap, key);
    return key != 0;
}

LONG lockNvidiaTarget(struct NvidiaTarget* target, struct RenderInfo* surface)
{
    if (!target->allocation || target->render.target.surface)
        return 0;

    if (target->private_linear.Memory) {
        *surface = target->private_linear;
        target->render.target.surface = &target->private_linear;
        return 1;
    }

    LONG key = lockBitmap(target, target->bitmap, surface, NULL);
    if (!key)
        return 0;
    if (surface->RGBFormat != target->format) {
        struct Library* P96Base = target->p96;
        p96UnlockBitMap(target->bitmap, key);
        return 0;
    }
    target->locked = *surface;
    target->render.target.surface = &target->locked;
    return key;
}

void unlockNvidiaTarget(struct NvidiaTarget* target, LONG key)
{
    struct Library* P96Base = target->p96;
    target->render.target.surface = NULL;
    target->locked = (struct RenderInfo){0};
    if (!target->private_linear.Memory)
        p96UnlockBitMap(target->bitmap, key);
}

static BOOL finishTarget(struct NvidiaTarget* target)
{
    if (!target->fence.board)
        return TRUE;

    LONG result = nvidiaWaitBatchFence(target->card, &target->fence);
    target->fence.board = NULL;
    return result == NVIDIA_FENCE_COMPLETE;
}

BOOL storeNvidiaTarget(struct NvidiaTarget* target)
{
    if (!finishTarget(target))
        return FALSE;
    if (!target->dirty)
        return TRUE;

    struct RenderInfo surface;
    LONG key = lockNvidiaTarget(target, &surface);
    if (!key)
        return FALSE;

    const struct G84RenderCommand command = {.state = &target->render, .operation = NVIDIA_RENDER_STORE};
    BOOL ok = nvidiaRender(target->card, &command);
    unlockNvidiaTarget(target, key);
    if (ok)
        target->dirty = FALSE;
    return ok;
}

/* Mode-0 GM206 tiles have 64-byte rows and groups of eight rows. The
 * maximum GLES display is 4096 x 4096, so both planes fit in a ULONG. */
static ULONG planeSize(UWORD width, UWORD height, unsigned bytes)
{
    ULONG pitch = ((ULONG)width * bytes + 63) & ~63UL;
    ULONG rows = ((ULONG)height + 7) & ~7UL;
    return (pitch * rows + 4095) & ~4095UL;
}

static BOOL allocatePlanes(struct BoardInfo* board, ULONG bytes, APTR* raw, APTR* aligned)
{
    ULONG size = bytes + 4095;
    APTR memory = board->AllocCardMem(board, size, FALSE, FALSE, 0, NULL, RGBFB_NONE);
    if (!memory)
        return FALSE;

    ULONG offset = (ULONG)memory - (ULONG)board->MemoryBase;
    if (offset > board->MemorySize || size > board->MemorySize - offset) {
        board->FreeCardMem(board, memory);
        return FALSE;
    }
    *raw = memory;
    *aligned = (UBYTE*)board->MemoryBase + ((offset + 4095) & ~4095UL);
    return TRUE;
}

BOOL allocateNvidiaPlane(
    const struct NvidiaTarget* target, UWORD width, UWORD height, unsigned bytes, APTR* raw, APTR* aligned)
{
    if (!target->board || !width || width > 4096 || !height || height > 4096 || (bytes != 2 && bytes != 4))
        return FALSE;
    return allocatePlanes(target->board, planeSize(width, height, bytes), raw, aligned);
}

void freeNvidiaPlane(const struct NvidiaTarget* target, APTR raw)
{
    target->board->FreeCardMem(target->board, raw);
}

BOOL resizeNvidiaTarget(struct NvidiaTarget* target, struct BitMap* bitmap, UWORD width, UWORD height, UBYTE depth_bits)
{
    if (!bitmap || !target->board || target->render.target.surface || !width || width > 4096 || !height ||
        height > 4096 || (depth_bits != 0 && depth_bits != 16 && depth_bits != 32 &&
            (depth_bits != 24 || !nvidiaHasStencilInterface(target->card))))
        return FALSE;

    struct Library* P96Base = target->p96;
    if (p96GetBitMapAttr(bitmap, P96BMA_WIDTH) < width || p96GetBitMapAttr(bitmap, P96BMA_HEIGHT) < height)
        return FALSE;

    struct RenderInfo surface;
    LONG key = lockBitmap(target, bitmap, &surface, NULL);
    if (!key)
        return FALSE;
    ULONG format = surface.RGBFormat;
    p96UnlockBitMap(bitmap, key);

    if (format != RGBFB_R5G6B5PC && format != RGBFB_B8G8R8A8)
        return FALSE;
    if (target->allocation && !target->private_linear.Memory && bitmap == target->bitmap && format == target->format &&
        width == target->render.target.width && height == target->render.target.height &&
        depth_bits == target->render.depth_bits)
        return TRUE;

    /* Finish the old bitmap first, even on a same-size rebind. Its caller may
     * use it as soon as the context releases it. A failed resize keeps it. */
    if (!storeNvidiaTarget(target))
        return FALSE;
    ULONG color_size = planeSize(width, height, format == RGBFB_R5G6B5PC ? 2 : 4);
    ULONG depth_size = depth_bits ? planeSize(width, height, depth_bits == 16 ? 2 : 4) : 0;
    struct BoardInfo* board = target->board;
    struct G84RenderState state = target->render;
    APTR memory;
    if (!allocatePlanes(board, color_size + depth_size, &memory, &state.color))
        return FALSE;

    state.depth = depth_size ? (UBYTE*)state.color + color_size : NULL;
    state.depth_bits = depth_bits;
    state.target.width = width;
    state.target.height = height;
    state.target.scissor_x = state.target.scissor_y = 0;
    state.target.scissor_width = width;
    state.target.scissor_height = height;

    /* P96 may move a bitmap during allocation. Lock and recheck the owner
     * and layout before loading the new tiled colour plane. */
    key = lockBitmap(target, bitmap, &surface, NULL);
    BOOL loaded = FALSE;
    if (key) {
        state.target.surface = &surface;
        const struct G84RenderCommand command = {.state = &state, .operation = NVIDIA_RENDER_LOAD};
        loaded = surface.RGBFormat == format && nvidiaRender(target->card, &command);
        state.target.surface = NULL;
        p96UnlockBitMap(bitmap, key);
    }
    if (!loaded) {
        board->FreeCardMem(board, memory);
        return FALSE;
    }

    if (target->allocation)
        board->FreeCardMem(board, target->allocation);
    target->private_linear = (struct RenderInfo){0};
    target->bitmap = bitmap;
    target->allocation = memory;
    target->format = format;
    target->render = state;
    return TRUE;
}

/* P96 can keep undisplayed bitmaps in Fast RAM. Private GPU images need a
 * board allocation for the linear transfer surface as well as the tiled
 * render surface. Both belong to the same allocation and board. */
static BOOL resizePrivate(struct NvidiaTarget* target, UWORD width, UWORD height, UBYTE depth_bits, RGBFTYPE format)
{
    if (!target->board || target->render.target.surface || !width || width > 4096 || !height || height > 4096 ||
        (depth_bits != 0 && depth_bits != 16 && depth_bits != 32 &&
            (depth_bits != 24 || !nvidiaHasStencilInterface(target->card))) ||
        (format != RGBFB_R5G6B5PC && format != RGBFB_B8G8R8A8))
        return FALSE;

    if (target->private_linear.Memory && target->format == format && target->render.target.width == width &&
        target->render.target.height == height && target->render.depth_bits == depth_bits)
        return TRUE;
    if (!storeNvidiaTarget(target))
        return FALSE;

    unsigned cpp = format == RGBFB_R5G6B5PC ? 2 : 4;
    ULONG color_size = planeSize(width, height, cpp);
    ULONG depth_size = depth_bits ? planeSize(width, height, depth_bits == 16 ? 2 : 4) : 0;
    APTR memory, color;
    if (!allocatePlanes(target->board, 2 * color_size + depth_size, &memory, &color))
        return FALSE;

    if (target->allocation)
        target->board->FreeCardMem(target->board, target->allocation);
    target->bitmap = NULL;
    target->allocation = memory;
    target->format = format;
    target->render = (struct G84RenderState){0};
    target->render.color = color;
    target->render.depth = depth_bits ? (UBYTE*)color + color_size : NULL;
    target->render.depth_bits = depth_bits;
    target->render.target.width = target->render.target.scissor_width = width;
    target->render.target.height = target->render.target.scissor_height = height;
    target->private_linear.Memory = (UBYTE*)color + color_size + depth_size;
    target->private_linear.BytesPerRow = ((ULONG)width * cpp + 63) & ~63UL;
    target->private_linear.RGBFormat = format;
    return TRUE;
}

BOOL resizeNvidiaWindow(struct NvidiaTarget* target, struct BitMap* front, UWORD width, UWORD height, UBYTE depth_bits)
{
    struct RenderInfo surface;
    LONG key = lockBitmap(target, front, &surface, NULL);
    if (!key)
        return FALSE;

    struct Library* P96Base = target->p96;
    p96UnlockBitMap(front, key);
    return resizePrivate(target, width, height, depth_bits, surface.RGBFormat);
}

void presentNvidiaWindow(struct NvidiaTarget* target, struct Window* window)
{
    unsigned width = target->render.target.width;
    unsigned height = target->render.target.height;
    LONG w = window->Width - window->BorderLeft - window->BorderRight;
    LONG h = window->Height - window->BorderTop - window->BorderBottom;
    if (w <= 0 || h <= 0)
        return;

    struct Library* P96Base = target->p96;
    BOOL inner = (window->Flags & WFLG_GIMMEZEROZERO) != 0;
    p96WritePixelArray(&target->private_linear, 0, 0, window->RPort, inner ? 0 : window->BorderLeft,
        inner ? 0 : window->BorderTop, (ULONG)w < width ? (ULONG)w : width, (ULONG)h < height ? (ULONG)h : height);
}

void releaseNvidiaTarget(struct ExecBase* SysBase, struct NvidiaTarget* target)
{
    finishTarget(target);
    if (target->allocation)
        target->board->FreeCardMem(target->board, target->allocation);
    if (target->p96)
        CloseLibrary(target->p96);
    if (target->card)
        CloseLibrary(target->card);
    *target = (struct NvidiaTarget){0};
}

/* Offscreen color belongs to the texture image. GL rows run bottom to top;
 * the P96 bitmap and the card's tiled plane use top-to-bottom rows. */
static BOOL transferImage(struct NvidiaTarget* target, unsigned x, unsigned y, unsigned width, unsigned rows,
    UBYTE* rgba, ULONG stride, BOOL upload)
{
    unsigned height = target->render.target.height;
    if (!rgba || x > target->render.target.width || width > target->render.target.width - x || y > height ||
        rows > height - y || stride < width * 4 || (rows > 1 && stride > (~0UL - width * 4) / (rows - 1)))
        return FALSE;

    struct RenderInfo surface;
    LONG key = lockNvidiaTarget(target, &surface);
    if (!key)
        return FALSE;
    BOOL rgb565 = surface.RGBFormat == RGBFB_R5G6B5PC;
    unsigned cpp = rgb565 ? 2 : 4;

    for (unsigned j = 0; j < rows; j++) {
        UBYTE* p = rgba + j * stride;
        volatile UBYTE* v = (UBYTE*)surface.Memory + (height - 1 - y - j) * (ULONG)surface.BytesPerRow + x * cpp;
        for (unsigned i = 0; i < width; i++, p += 4, v += cpp) {
            if (upload && rgb565) {
                unsigned rgb = ((unsigned)(p[0] >> 3) << 11) | ((unsigned)(p[1] >> 2) << 5) | (p[2] >> 3);
                v[0] = rgb;
                v[1] = rgb >> 8;
            } else if (upload) {
                v[0] = p[2];
                v[1] = p[1];
                v[2] = p[0];
                v[3] = p[3];
            } else if (rgb565) {
                unsigned rgb = v[0] | ((unsigned)v[1] << 8);
                unsigned r = rgb >> 11, g = (rgb >> 5) & 63, b = rgb & 31;
                p[0] = (r << 3) | (r >> 2);
                p[1] = (g << 2) | (g >> 4);
                p[2] = (b << 3) | (b >> 2);
                p[3] = 255;
            } else {
                p[0] = v[2];
                p[1] = v[1];
                p[2] = v[0];
                p[3] = v[3];
            }
        }
    }
    BOOL ok = TRUE;
    if (upload) {
        const struct G84RenderCommand command = {.state = &target->render, .operation = NVIDIA_RENDER_LOAD};
        ok = nvidiaRender(target->card, &command);
        if (!ok)
            target->dirty = TRUE; /* reload the authoritative tiled data before the next linear access */
    }
    unlockNvidiaTarget(target, key);
    return ok;
}

void freeNvidiaMipSample(struct ExecBase* SysBase, struct NvidiaMipSample* mip)
{
    if (!mip->card && !mip->p96)
        return;
    if (mip->image)
        nvidiaDeleteMipImage(mip->card, mip->image);
    if (mip->p96)
        CloseLibrary(mip->p96);
    if (mip->card)
        CloseLibrary(mip->card);
    *mip = (struct NvidiaMipSample){0};
}

BOOL prepareNvidiaMipSample(struct ExecBase* SysBase, const struct NvidiaTarget* target, struct NvidiaMipSample* mip,
    UWORD width, UWORD height, UWORD first, UWORD last)
{
    if (mip->image && mip->board == target->board && mip->first == first && mip->last == last)
        return TRUE;

    freeNvidiaMipSample(SysBase, mip);
    mip->card = OpenLibrary("nvidia.card", 1);
    mip->p96 = OpenLibrary("Picasso96API.library", 2);
    if (mip->card == target->card && mip->p96 == target->p96)
        mip->image = nvidiaCreateMipImage(mip->card, target->board, width, height, last - first + 1);
    if (!mip->image) {
        freeNvidiaMipSample(SysBase, mip);
        return FALSE;
    }
    mip->board = target->board;
    mip->first = first;
    mip->last = last;
    return TRUE;
}

struct NvidiaSample* newNvidiaSample(struct ExecBase* SysBase, const struct NvidiaTarget* board, UWORD width,
    UWORD height, UWORD level)
{
    struct NvidiaSample* sample = AllocVec(sizeof(*sample), MEMF_PUBLIC | MEMF_CLEAR);
    if (!sample)
        return NULL;

    struct NvidiaTarget* owner = &sample->owner;
    owner->card = OpenLibrary("nvidia.card", 1);
    owner->p96 = OpenLibrary("Picasso96API.library", 2);
    owner->board = board->board;
    if (owner->card != board->card || owner->p96 != board->p96 ||
        !allocateNvidiaPlane(owner, width, height, 4, &owner->allocation, &sample->pixels)) {
        freeNvidiaSample(SysBase, &sample);
        return NULL;
    }

    sample->level = level;
    return sample;
}

void freeNvidiaSample(struct ExecBase* SysBase, struct NvidiaSample** slot)
{
    struct NvidiaSample* sample = *slot;
    if (sample) {
        releaseNvidiaTarget(SysBase, &sample->owner);
        FreeVec(sample);
        *slot = NULL;
    }
}

BOOL writeNvidiaPixels(
    struct NvidiaTarget* target, unsigned x, unsigned y, unsigned width, unsigned rows, const UBYTE* rgba, ULONG stride)
{
    target->sample_current = FALSE;
    target->mip_current = FALSE;
    return storeNvidiaTarget(target) && transferImage(target, x, y, width, rows, (UBYTE*)rgba, stride, TRUE);
}

BOOL readNvidiaPixels(
    struct NvidiaTarget* target, unsigned x, unsigned y, unsigned width, unsigned rows, UBYTE* rgba, ULONG stride)
{
    return storeNvidiaTarget(target) && transferImage(target, x, y, width, rows, rgba, stride, FALSE);
}

struct NvidiaImage* newNvidiaImage(struct ExecBase* SysBase, const struct NvidiaTarget* owner, unsigned face,
    unsigned level, UWORD width, UWORD height, UBYTE* rgba)
{
    struct NvidiaImage* image = AllocVec(sizeof(*image), MEMF_PUBLIC | MEMF_CLEAR);
    if (!image)
        return NULL;

    struct NvidiaTarget* target = &image->target;
    target->card = OpenLibrary("nvidia.card", 1);
    target->p96 = OpenLibrary("Picasso96API.library", 2);
    target->board = owner->board;
    target->chipset = owner->chipset;
    if (target->card == owner->card && target->p96 == owner->p96 &&
        resizePrivate(target, width, height, 0, RGBFB_B8G8R8A8) &&
        transferImage(target, 0, 0, width, height, rgba, (ULONG)width * 4, TRUE)) {
        image->face = face;
        image->level = level;
        return image;
    }
    releaseNvidiaTarget(SysBase, target);
    FreeVec(image);
    return NULL;
}

void freeNvidiaImages(struct ExecBase* SysBase, struct NvidiaImage** first)
{
    while (*first) {
        struct NvidiaImage* image = *first;
        *first = image->next;
        releaseNvidiaTarget(SysBase, &image->target);
        FreeVec(image);
    }
}

struct NvidiaImage* findNvidiaImage(struct NvidiaImage* first, unsigned face, unsigned level)
{
    for (; first; first = first->next)
        if (first->face == face && first->level == level)
            return first;
    return NULL;
}

BOOL readNvidiaImage(
    struct NvidiaImage* image, unsigned x, unsigned y, unsigned width, unsigned rows, UBYTE* rgba, ULONG stride)
{
    return readNvidiaPixels(&image->target, x, y, width, rows, rgba, stride);
}
