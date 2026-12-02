/* SPDX-License-Identifier: MIT */
#ifndef OGLES_NVIDIA_TARGET_H
#define OGLES_NVIDIA_TARGET_H

#include <exec/types.h>
#include <nvidia/programmable.h>
#include <libraries/Picasso96.h>

struct BitMap;
struct ExecBase;
struct BoardInfo;

/* The card and P96 libraries stay open while this context owns board memory.
 * A bitmap is borrowed from the display. Its current address is obtained only
 * within a P96 lock and is never retained between commands. */
struct NvidiaTarget {
    struct Library *card, *p96;
    struct BoardInfo* board;
    struct BitMap* bitmap;
    APTR allocation;
    struct G84RenderState render;
    struct RenderInfo locked;
    struct RenderInfo private_linear;
    ULONG chipset;
    ULONG format;
    struct NvidiaBatchFence fence;
    BOOL dirty;
    BOOL sample_current; /* the linear sampler has the current FBO color contents */
    BOOL mip_current;    /* the corresponding level in the tiled sampler is current */
};

/* A known NVIDIA board with no programmable interface must not fall through
 * to another GPU when both are installed. */
enum NvidiaOwner { NVIDIA_FOREIGN, NVIDIA_UNSUPPORTED, NVIDIA_PROGRAMMABLE };
enum NvidiaOwner acquireNvidiaTarget(struct ExecBase*, struct BitMap*, struct NvidiaTarget*);
BOOL nvidiaOwnsDrawable(struct ExecBase*, struct BitMap*);
void releaseNvidiaTarget(struct ExecBase*, struct NvidiaTarget*);
BOOL ownsNvidiaBitmap(const struct NvidiaTarget*, struct BitMap*);
BOOL resizeNvidiaTarget(struct NvidiaTarget*, struct BitMap*, UWORD width, UWORD height, UBYTE depth_bits);
BOOL resizeNvidiaWindow(struct NvidiaTarget*, struct BitMap*, UWORD width, UWORD height, UBYTE depth_bits);
BOOL writeNvidiaPixels(
    struct NvidiaTarget*, unsigned x, unsigned y, unsigned width, unsigned height, const UBYTE*, ULONG stride);
BOOL readNvidiaPixels(
    struct NvidiaTarget*, unsigned x, unsigned y, unsigned width, unsigned height, UBYTE*, ULONG stride);
struct Window;
void presentNvidiaWindow(struct NvidiaTarget*, struct Window*);
BOOL storeNvidiaTarget(struct NvidiaTarget*);
LONG lockNvidiaTarget(struct NvidiaTarget*, struct RenderInfo*);
void unlockNvidiaTarget(struct NvidiaTarget*, LONG lock);

BOOL allocateNvidiaPlane(
    const struct NvidiaTarget*, UWORD width, UWORD height, unsigned bytes, APTR* raw, APTR* aligned);
void freeNvidiaPlane(const struct NvidiaTarget*, APTR raw);

struct NvidiaMipSample {
    struct Library *card, *p96;
    struct BoardInfo* board;
    const struct NvidiaMipImage* image;
    ULONG uploaded;
    UWORD first, last;
};
void freeNvidiaMipSample(struct ExecBase*, struct NvidiaMipSample*);
BOOL prepareNvidiaMipSample(struct ExecBase*, const struct NvidiaTarget*, struct NvidiaMipSample*,
    UWORD width, UWORD height, UWORD first, UWORD last);

struct NvidiaSample {
    struct NvidiaTarget owner;
    APTR pixels;
    UWORD level;
};
void freeNvidiaSample(struct ExecBase*, struct NvidiaSample**);
struct NvidiaSample* newNvidiaSample(struct ExecBase*, const struct NvidiaTarget*, UWORD width, UWORD height,
    UWORD level);

struct NvidiaImage {
    struct NvidiaTarget target;
    struct NvidiaImage* next;
    UWORD face, level;
};
struct NvidiaImage* newNvidiaImage(struct ExecBase*, const struct NvidiaTarget*, unsigned face, unsigned level,
    UWORD width, UWORD height, UBYTE* rgba);
void freeNvidiaImages(struct ExecBase*, struct NvidiaImage**);
struct NvidiaImage* findNvidiaImage(struct NvidiaImage*, unsigned face, unsigned level);
BOOL readNvidiaImage(
    struct NvidiaImage*, unsigned x, unsigned y, unsigned width, unsigned height, UBYTE* rgba, ULONG stride);

#endif
