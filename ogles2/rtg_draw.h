/* SPDX-License-Identifier: MIT */
#pragma once
#include <rtg3d/driver.h>
#include <GLES2/gl2.h>
struct OGLES2Context;
struct OGLES2Buffer;
struct OGLES2Program;
struct OGLES2RTGBuffer;
struct OGLES2RTGImage;
struct OGLES2RTGBatch;

struct OGLES2RTGConstant {
    RTG3DHandle handle;
    GLfloat values[4];
};

enum { OGLES2_RTG_TRACKED_FENCES = 16 };

enum OGLES2RTGFlushReason {
    OGLES2_RTG_FLUSH_BUFFER_FULL,
    OGLES2_RTG_FLUSH_BUFFER_PARTIAL,
    OGLES2_RTG_FLUSH_CONSTANT,
    OGLES2_RTG_FLUSH_BUFFER_RETIRE,
    OGLES2_RTG_FLUSH_TEXTURE_RETIRE,
    OGLES2_RTG_FLUSH_REASON_COUNT
};

enum {
    OGLES2_RTG_SPARE_BUFFERS = 32,
    OGLES2_RTG_SPARE_BYTES = 4 * 1024 * 1024
};

struct OGLES2RTGSpareBuffer {
    RTG3DHandle handle;
    ULONG size;
};

struct OGLES2RTGDraw {
    struct RTG3DBinding binding;
    struct OGLES2Context *ctx;
    struct OGLES2RTGBatch *batch;
    struct Library *registry;
    struct RTG3DWindow *window;
    struct RTG3DCaps caps;
    struct RTG3DTarget target;
    RTG3DHandle (*program)(APTR context, const struct OGLES2Program *program);
    struct OGLES2RTGBuffer *buffers;
    struct OGLES2RTGImage *images;
    struct OGLES2RTGConstant constants[OGLES2_MAX_VERTEX_ATTRIBS];
    RTG3DFence lastFence;
    RTG3DFence pending[OGLES2_RTG_TRACKED_FENCES];
    unsigned firstPending, countPending;
    ULONG submitted, rejected, frontRejected, presented, presentFailed;
    ULONG packets, groupedPackets, largestPacket, resourceFlushes, programFlushes;
    ULONG resourceFlushReasons[OGLES2_RTG_FLUSH_REASON_COUNT];
    struct OGLES2RTGSpareBuffer spareBuffers[OGLES2_RTG_SPARE_BUFFERS];
    ULONG spareCount, spareBytes, bufferRotations, rotationFallbacks;
    void *uniformStorage;
    ULONG uniformCapacity;
};

RTG3DHandle ogles2_rtg_program(APTR context, const struct OGLES2Program *program);
void ogles2_rtg_draw(struct OGLES2Context *ctx, GLenum mode, GLint first, GLsizei count, GLenum type,
    const void *indices, GLint base);
void ogles2_rtg_drop_buffer(struct OGLES2Context *ctx, struct OGLES2Buffer *buffer);
void ogles2_rtg_drop_buffers(struct OGLES2Context *ctx);
void ogles2_rtg_drop_images(struct OGLES2RTGDraw *owner);
struct OGLES2Buffer *ogles2_element_buffer(struct OGLES2Context *ctx);
ULONG ogles2_buffer_version(const struct OGLES2Buffer *buffer);
void ogles2_buffer_upload_range(const struct OGLES2Buffer *buffer, ULONG version, ULONG *offset, ULONG *length);
BOOL ogles2_buffer_orphan_update(const struct OGLES2Buffer *buffer, ULONG version);
void ogles2_buffer_uploaded(struct OGLES2Buffer *buffer, ULONG version);

struct OGLES2Texture;
BOOL ogles2_rtg_renderable_texture(const struct OGLES2Texture *texture);
LONG ogles2_rtg_attachment_image(struct OGLES2RTGDraw *owner, struct OGLES2Texture *texture, RTG3DHandle *handle);
void ogles2_rtg_attachment_written(struct OGLES2RTGDraw *owner, struct OGLES2Texture *texture);
LONG ogles2_rtg_fbo_attachment(struct OGLES2Context *ctx, struct OGLES2Texture **texture,
    RTG3DHandle *handle, struct RTG3DTarget *target);
LONG ogles2_rtg_sampler(struct OGLES2Context *ctx, unsigned unit, BOOL cube, struct RTG3DTextureBinding *out);
LONG ogles2_rtg_uniforms(struct OGLES2RTGDraw *owner, const struct OGLES2Program *program, struct RTG3DBindings *bindings);

LONG ogles2_rtg_queue(struct OGLES2RTGDraw *owner, const struct RTG3DCommand *command, RTG3DHandle transientBuffer);
LONG ogles2_rtg_enqueue(struct OGLES2RTGDraw *owner);
BOOL ogles2_rtg_resource_queued(const struct OGLES2RTGDraw *owner, RTG3DHandle handle);
void ogles2_rtg_retire_image(struct OGLES2RTGDraw *owner, RTG3DHandle handle);
LONG ogles2_rtg_reclaim_images(struct OGLES2RTGDraw *owner);
LONG ogles2_rtg_create_resource(struct OGLES2RTGDraw *owner, const struct RTG3DResourceInfo *info,
    RTG3DHandle *handle);
LONG ogles2_rtg_flush_resource(struct OGLES2RTGDraw *owner, RTG3DHandle handle, enum OGLES2RTGFlushReason reason);
void ogles2_rtg_flush_program(struct OGLES2RTGDraw *owner, RTG3DHandle handle);
LONG ogles2_open_rtg(struct OGLES2Context *ctx);
void ogles2_close_rtg(struct OGLES2Context *ctx);
void ogles2_rtg_clear(struct OGLES2Context *ctx, GLbitfield mask);
void ogles2_rtg_present(struct OGLES2Context *ctx);
BOOL ogles2_rtg_finish(struct OGLES2Context *ctx);
