/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include "rtg_draw.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdint.h>
#include <string.h>

struct OGLES2RTGBuffer {
    struct OGLES2RTGBuffer *next;
    struct OGLES2Buffer *source;
    RTG3DHandle handle;
    ULONG version;
    ULONG size;
};

void ogles2_rtg_drop_buffer(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    if (!owner)
        return;
    struct OGLES2RTGBuffer **link = &owner->buffers;
    while (*link) {
        struct OGLES2RTGBuffer *item = *link;
        if (!b || b == item->source) {
            *link = item->next;
            ogles2_rtg_flush_resource(owner, item->handle, OGLES2_RTG_FLUSH_BUFFER_RETIRE);
            owner->binding.operations->destroyResource(owner->binding.context, item->handle);
            FreeVec(item);
        } else {
            link = &item->next;
        }
    }
}

void ogles2_rtg_drop_buffers(struct OGLES2Context *ctx)
{
    ogles2_rtg_drop_buffer(ctx, NULL);
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    if (!owner)
        return;
    ogles2_rtg_enqueue(owner);
    for (unsigned i = 0; i < OGLES2_MAX_VERTEX_ATTRIBS; ++i) {
        if (owner->constants[i].handle) {
            owner->binding.operations->destroyResource(owner->binding.context, owner->constants[i].handle);
            owner->constants[i].handle = 0;
        }
    }
    if (owner->uniformStorage) {
        FreeVec(owner->uniformStorage);
        owner->uniformStorage = NULL;
        owner->uniformCapacity = 0;
    }
}

static LONG upload(struct RTG3DBinding *bind, const void *src, ULONG bytes, RTG3DHandle *out)
{
    struct RTG3DResourceInfo info = {.size = sizeof(info), .kind = RTG3D_BUFFER, .byteSize = bytes};
    if (!src || !bytes)
        return RTG3D_INVALID;
    LONG rc = bind->operations->createResource(bind->context, &info, out);
    if (rc)
        return rc;
    struct RTG3DTransfer transfer = {.size = sizeof(transfer), .resource = *out, .byteCount = bytes, .data = (APTR)src};
    rc = bind->operations->upload(bind->context, &transfer);
    if (rc) {
        bind->operations->destroyResource(bind->context, *out);
        *out = 0;
    }
    return rc;
}

static LONG rotateOrphanBuffer(struct OGLES2RTGDraw *owner, struct OGLES2RTGBuffer *buffer,
    const struct RTG3DTransfer *update)
{
    ULONG slot = 0;
    while (slot < owner->spareCount) {
        const struct OGLES2RTGSpareBuffer *spare = &owner->spareBuffers[slot];
        if (spare->size == buffer->size && !ogles2_rtg_resource_queued(owner, spare->handle)) {
            break;
        }
        ++slot;
    }

    BOOL allocate = slot == owner->spareCount;
    const struct RTG3DOperations *ops = owner->binding.operations;
    APTR binding = owner->binding.context;
    RTG3DHandle alternate;
    if (allocate) {
        if (slot == OGLES2_RTG_SPARE_BUFFERS || buffer->size > OGLES2_RTG_SPARE_BYTES - owner->spareBytes) {
            return RTG3D_NO_MEMORY;
        }

        const struct RTG3DResourceInfo info = {
            .size = sizeof(info), .kind = RTG3D_BUFFER, .byteSize = buffer->size,
        };
        LONG rc = ops->createResource(binding, &info, &alternate);
        if (rc != RTG3D_OK) {
            return rc;
        }
    } else {
        alternate = owner->spareBuffers[slot].handle;
    }

    struct RTG3DTransfer transfer = *update;
    transfer.resource = alternate;
    LONG rc = ops->upload(binding, &transfer);
    if (rc != RTG3D_OK) {
        if (allocate) {
            ops->destroyResource(binding, alternate);
        }
        return rc;
    }

    // The queued draws still own the old storage until they are submitted.
    owner->spareBuffers[slot] = (struct OGLES2RTGSpareBuffer){buffer->handle, buffer->size};
    buffer->handle = alternate;
    if (allocate) {
        ++owner->spareCount;
        owner->spareBytes += buffer->size;
    }
    ++owner->bufferRotations;
    return RTG3D_OK;
}

static LONG bufferHandle(struct OGLES2Context *ctx, struct OGLES2Buffer *buffer, RTG3DHandle *handle)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    ULONG version = ogles2_buffer_version(buffer);
    ULONG size = ogles2_buffer_size(buffer);
    for (struct OGLES2RTGBuffer *it = owner->buffers; it; it = it->next) {
        if (it->source == buffer) {
            if (it->version == version) {
                *handle = it->handle;
                return RTG3D_OK;
            }
            if (it->size == size) {
                ULONG offset, length;
                ogles2_buffer_upload_range(buffer, it->version, &offset, &length);
                if (length) {
                    struct RTG3DTransfer transfer = {.size = sizeof(transfer), .resource = it->handle,
                        .offset = offset, .byteCount = length,
                        .data = (APTR)((const UBYTE *)ogles2_buffer_shadow(ctx, buffer) + offset)};
                    LONG rc = RTG3D_UNSUPPORTED;
                    if (ogles2_buffer_orphan_update(buffer, it->version) && ogles2_rtg_resource_queued(owner, it->handle)) {
                        rc = rotateOrphanBuffer(owner, it, &transfer);
                        if (rc == RTG3D_DEVICE_LOST) {
                            return rc;
                        }
                        if (rc != RTG3D_OK) {
                            ++owner->rotationFallbacks;
                        }
                    }
                    if (rc != RTG3D_OK) {
                        enum OGLES2RTGFlushReason reason = length == size ?
                            OGLES2_RTG_FLUSH_BUFFER_FULL : OGLES2_RTG_FLUSH_BUFFER_PARTIAL;
                        rc = ogles2_rtg_flush_resource(owner, it->handle, reason);
                        if (rc != RTG3D_OK) {
                            return rc;
                        }

                        rc = owner->binding.operations->upload(owner->binding.context, &transfer);
                        if (rc != RTG3D_OK) {
                            return rc;
                        }
                    }
                }
                ogles2_buffer_uploaded(buffer, version);
                it->version = version;
                *handle = it->handle;
                return RTG3D_OK;
            }
            ogles2_rtg_drop_buffer(ctx, buffer);
            break;
        }
    }
    struct OGLES2RTGBuffer *item = AllocVec(sizeof(*item), MEMF_ANY);
    if (!item)
        return RTG3D_NO_MEMORY;
    LONG rc = upload(&owner->binding, ogles2_buffer_shadow(ctx, buffer), size, handle);
    if (rc) {
        FreeVec(item);
        return rc;
    }
    ogles2_buffer_uploaded(buffer, version);
    *item = (struct OGLES2RTGBuffer){owner->buffers, buffer, *handle, version, size};
    owner->buffers = item;
    return RTG3D_OK;
}

static LONG constantAttrib(struct OGLES2Context *ctx, unsigned slot, struct RTG3DVertexAttrib *out)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    struct OGLES2RTGConstant *constant = &owner->constants[slot];
    const GLfloat *value = ctx->state.attrib[slot];
    ULONG bytes = sizeof(constant->values);
    if (!constant->handle || memcmp(constant->values, value, bytes)) {
        LONG rc;
        if (constant->handle) {
            rc = ogles2_rtg_flush_resource(owner, constant->handle, OGLES2_RTG_FLUSH_CONSTANT);
            if (rc != RTG3D_OK)
                return rc;
            struct RTG3DTransfer transfer = {.size = sizeof(transfer), .resource = constant->handle,
                .byteCount = bytes, .data = (APTR)value};
            rc = owner->binding.operations->upload(owner->binding.context, &transfer);
        } else {
            rc = upload(&owner->binding, value, bytes, &constant->handle);
        }
        if (rc != RTG3D_OK)
            return rc;
        CopyMem((APTR)value, constant->values, bytes);
    }

    *out = (struct RTG3DVertexAttrib){.buffer = constant->handle, .location = slot, .stride = bytes,
        .components = 4, .type = GL_FLOAT, .divisor = 1};
    return RTG3D_OK;
}

static ULONG elementBytes(GLenum type, ULONG size)
{
    switch (type) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE:
            return size;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
            return size * 2;
        case GL_FIXED:
        case GL_FLOAT:
            return size * 4;
        default:
            return 0;
    }
}

static ULONG clientIndex(const UBYTE *data, ULONG width)
{
    if (width == 1) {
        return *data;
    }
    if (width == 2) {
        UWORD word;
        memcpy(&word, data, sizeof(word));
        return word;
    }
    ULONG value;
    memcpy(&value, data, sizeof(value));
    return value;
}

/* Client arrays may change as soon as the draw returns. Snapshot the referenced
 * elements and indices in one buffer owned by this command until submission.
 * Sparse indices must not cause reads from the gaps between vertices. */
static LONG snapshotArrays(struct OGLES2Context *ctx, struct RTG3DDraw *draw,
    struct RTG3DVertexAttrib *attrs, const void *indices, RTG3DHandle *buffer)
{
    ULONG count = draw->count;
    ULONG low = 0, high = count - 1;
    ULONG width = 0, bytes = 0;
    ULONG first = draw->first;
    const UBYTE *values = NULL;
    if (draw->indexType) {
        width = draw->indexType == GL_UNSIGNED_INT ? 4 : draw->indexType == GL_UNSIGNED_SHORT ? 2 : 1;
        if (count > ~0UL / width) {
            return RTG3D_INVALID;
        }
        bytes = count * width;
        BOOL bad;
        values = ogles2_buffer_indices(ctx, (ULONG)indices, bytes, &bad);
        if (!values) {
            if (bad || !indices || (ULONG)indices > ~0UL - (bytes - 1)) {
                return RTG3D_INVALID;
            }
            values = indices;
        }

        low = ~0UL;
        high = 0;
        for (ULONG i = 0; i < count; ++i) {
            ULONG index = clientIndex(values + i * width, width);
            if (index < low) {
                low = index;
            }
            if (index > high) {
                high = index;
            }
        }
        if ((int64_t)low + draw->baseVertex < 0 || (int64_t)high + draw->baseVertex > INT32_MAX) {
            return RTG3D_INVALID;
        }
        first = low + draw->baseVertex;
    }

    ULONG span = high - low + 1;
    for (ULONG i = 0; i < draw->bindings->attribCount; ++i) {
        struct RTG3DVertexAttrib *attr = &attrs[i];
        if (attr->divisor) {
            continue;
        }

        ULONG size = elementBytes(attr->type, attr->components);
        if (!size) {
            return RTG3D_UNSUPPORTED;
        }
        ULONG stride = attr->stride ? attr->stride : size;
        if ((uint64_t)attr->offset + ((uint64_t)first + span - 1) * stride + size > 0x100000000ULL) {
            return RTG3D_INVALID;
        }
        if (attr->buffer) {
            attr->offset += first * stride;
            continue;
        }

        if (!attr->offset || bytes > ~0UL - 3) {
            return RTG3D_INVALID;
        }
        bytes = (bytes + 3) & ~3UL;
        if (span > (~0UL - bytes) / size) {
            return RTG3D_INVALID;
        }
        attr->offset = bytes;
        attr->stride = size;
        bytes += size * span;
    }

    UBYTE *data = AllocVec(bytes, MEMF_ANY | MEMF_CLEAR);
    if (!data) {
        return RTG3D_NO_MEMORY;
    }
    if (values) {
        for (ULONG i = 0; i < count; ++i) {
            ULONG index = clientIndex(values + i * width, width) - low;
            if (width == 1) {
                data[i] = index;
            } else if (width == 2) {
                UWORD word = index;
                memcpy(data + i * width, &word, sizeof(word));
            } else {
                memcpy(data + i * width, &index, sizeof(index));
            }
        }
    }
    for (ULONG i = 0; i < draw->bindings->attribCount; ++i) {
        const struct RTG3DVertexAttrib *attr = &attrs[i];
        if (attr->buffer) {
            continue;
        }
        const struct OGLES2Array *a = &ctx->array[attr->location];
        ULONG size = attr->stride;
        ULONG stride = a->stride ? (ULONG)a->stride : size;
        const UBYTE *source = (const UBYTE *)a->pointer + first * stride;
        UBYTE *dest = data + attr->offset;
        if (!values && stride == size) {
            memcpy(dest, source, count * size);
            continue;
        }
        for (ULONG j = 0; j < count; ++j) {
            ULONG row = values ? clientIndex(data + j * width, width) : j;
            memcpy(dest + row * size, source + row * stride, size);
        }
    }

    LONG rc = upload(&ctx->rtg_draw->binding, data, bytes, buffer);
    FreeVec(data);
    if (rc != RTG3D_OK) {
        return rc;
    }

    for (ULONG i = 0; i < draw->bindings->attribCount; ++i) {
        if (!attrs[i].buffer) {
            attrs[i].buffer = *buffer;
        }
    }
    draw->first = 0;
    if (values) {
        draw->baseVertex = 0;
        draw->indexBuffer = *buffer;
    }
    return RTG3D_OK;
}

static LONG submit(struct OGLES2Context *ctx, GLenum mode, GLint first, GLsizei count, GLenum type,
    const void *indices, GLint base)
{
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    const struct OGLES2Program *p = ctx->program;
    if (!count || !p || !p->image)
        return RTG3D_OK;
    if (!owner->program)
        return RTG3D_INVALID;
    const struct OGLES2State *s = &ctx->state;
    if (ctx->msaa ||
        s->polygon_mode != GL_FILL || s->provoking_vertex != GL_LAST_VERTEX_CONVENTION ||
        s->clip_origin != GL_LOWER_LEFT_EXT || s->clip_depth != GL_NEGATIVE_ONE_TO_ONE_EXT ||
        (s->caps & ~(OGLES2_CAP_SCISSOR_TEST | OGLES2_CAP_DITHER | OGLES2_CAP_DEPTH_TEST |
            OGLES2_CAP_STENCIL_TEST | OGLES2_CAP_CULL_FACE | OGLES2_CAP_BLEND | OGLES2_CAP_POLYGON_OFFSET_FILL)))
        return RTG3D_UNSUPPORTED;

    struct RTG3DVertexAttrib attrs[OGLES2_MAX_VERTEX_ATTRIBS];
    struct RTG3DBindings b = {.size = sizeof(b), .attribs = attrs};
    struct RTG3DDepthBiasRaster raster_state;
    struct RTG3DRasterState *raster = &raster_state.raster;
    *raster = (struct RTG3DRasterState){.size = sizeof(*raster), .depthNear = s->depth_range[0],
        .depthFar = s->depth_range[1], .viewport = {ctx->viewport[0], ctx->viewport[1], ctx->viewport[2], ctx->viewport[3]},
        .scissor = {ctx->scissor[0], ctx->scissor[1], ctx->scissor[2], ctx->scissor[3]}};
    raster->frontFace = s->front_face;
    if (s->caps & OGLES2_CAP_CULL_FACE) {
        raster->flags |= RTG3D_RASTER_CULL;
        raster->cullFace = s->cull_face_mode;
    }

    if (s->caps & OGLES2_CAP_POLYGON_OFFSET_FILL) {
        if (!(owner->caps.features & RTG3D_CAP_DEPTH_BIAS)) {
            return RTG3D_UNSUPPORTED;
        }
        raster->size = sizeof(raster_state);
        raster->flags |= RTG3D_RASTER_DEPTH_BIAS;
        raster_state.factor = s->polygon_offset_factor;
        raster_state.units = s->polygon_offset_units;
    }

    if (s->caps & OGLES2_CAP_BLEND) {
        raster->flags |= RTG3D_RASTER_BLEND;
        raster->blendSrcRGB = s->blend_src_rgb;
        raster->blendDestRGB = s->blend_dst_rgb;
        raster->blendSrcAlpha = s->blend_src_alpha;
        raster->blendDestAlpha = s->blend_dst_alpha;
        raster->blendEquationRGB = s->blend_eq_rgb;
        raster->blendEquationAlpha = s->blend_eq_alpha;
        memcpy(raster->blendColor, s->blend_color, sizeof(raster->blendColor));
    }
    if (ctx->fb_depth_bits && (s->caps & OGLES2_CAP_DEPTH_TEST)) {
        raster->flags |= RTG3D_RASTER_DEPTH_TEST;
        if (s->depth_mask) raster->flags |= RTG3D_RASTER_DEPTH_WRITE;
        raster->depthCompare = s->depth_func;
    }
    if (ctx->fb_stencil_bits && (s->caps & OGLES2_CAP_STENCIL_TEST)) {
        raster->flags |= RTG3D_RASTER_STENCIL;
        for (unsigned i = 0; i < 2; ++i) {
            struct RTG3DStencilFace* f = i ? &raster->backStencil : &raster->frontStencil;
            GLint ref = s->stencil_ref[i];
            *f = (struct RTG3DStencilFace){
                .compare = s->stencil_func[i], .fail = s->stencil_fail[i], .depthFail = s->stencil_zfail[i],
                .pass = s->stencil_zpass[i], .reference = ref < 0 ? 0 : ref > 255 ? 255 : (ULONG)ref,
                .compareMask = s->stencil_value_mask[i] & 255, .writeMask = s->stencil_write_mask[i] & 255
            };
        }
    }
    if (s->caps & OGLES2_CAP_SCISSOR_TEST)
        raster->flags |= RTG3D_RASTER_SCISSOR;
    if (ctx->fb_draw_mask & 1)
        for (unsigned i = 0; i < 4; ++i)
            if (s->color_mask[i])
                raster->colorWriteMask |= 1U << i;
    struct RTG3DCommand cmd = {.size = sizeof(cmd), .kind = RTG3D_DRAW};
    struct RTG3DDraw *draw = &cmd.data.draw;
    *draw = (struct RTG3DDraw){.target = owner->registry ? NULL : &owner->target, .program = owner->program(owner->binding.context, p),
        .bindings = &b, .raster = raster, .primitive = mode, .first = first, .count = count,
        .indexType = type, .baseVertex = base, .instanceCount = 1};
    if (!draw->program)
        return RTG3D_INVALID;
    BOOL clientArrays = FALSE;
    unsigned seen = 0;
    for (unsigned i = 0; i < p->image->nattribs; ++i) {
        const struct OGLES2ImageAttrib *in = &p->image->attribs[i];
        if (in->slot == 0xff)
            continue;
        for (unsigned column = 0; column < in->columns; ++column) {
            if (in->colmask && !(in->colmask & (1U << column)))
                continue;
            unsigned slot = p->attrib_index[i] + column;
            if (slot >= OGLES2_MAX_VERTEX_ATTRIBS)
                return RTG3D_INVALID;
            if (seen & (1U << slot))
                continue;
            seen |= 1U << slot;
            const struct OGLES2Array *a = &ctx->array[slot];
            struct RTG3DVertexAttrib *out = &attrs[b.attribCount++];
            LONG rc;
            if (!a->enabled) {
                rc = constantAttrib(ctx, slot, out);
            } else {
                *out = (struct RTG3DVertexAttrib){.location = slot, .offset = (ULONG)a->pointer, .stride = a->stride,
                    .components = a->size, .type = a->type, .normalized = a->normalized};
                if (!a->buffer) {
                    clientArrays = TRUE;
                    continue;
                }
                rc = bufferHandle(ctx, a->buffer, &out->buffer);
            }
            if (rc)
                return rc;
        }
    }
    LONG rc = ogles2_rtg_uniforms(owner, p, &b);
    if (rc)
        return rc;
    struct RTG3DTextureBinding textures[OGLES2_MAX_TEXTURE_UNITS];
    b.textures = textures;
    GLenum units[OGLES2_MAX_TEXTURE_UNITS] = {0};
    for (unsigned i = 0; i < p->image->nuniforms; ++i) {
        const struct OGLES2ImageUniform *u = &p->image->uniforms[i];
        if ((u->type != GL_SAMPLER_2D && u->type != GL_SAMPLER_CUBE) || p->uniform_loc[i] == 0xffff) {
            continue;
        }
        unsigned n = u->array ? u->array : 1;
        for (unsigned e = 0; e < n; ++e) {
            unsigned unit = p->sampler_unit[p->uniform_loc[i] + e];
            if (unit >= OGLES2_MAX_TEXTURE_UNITS) return RTG3D_INVALID;
            if (units[unit] && units[unit] != u->type) {
                return RTG3D_INVALID;
            }
            if (!units[unit]) {
                rc = ogles2_rtg_sampler(ctx, unit, u->type == GL_SAMPLER_CUBE, &textures[b.textureCount]);
                if (rc) return rc;
                ++b.textureCount;
                units[unit] = u->type;
            }
        }
    }
    RTG3DHandle transient = 0;
    if (clientArrays) {
        rc = snapshotArrays(ctx, draw, attrs, indices, &transient);
        if (rc != RTG3D_OK) {
            return rc;
        }
    } else if (type) {
        ULONG width = type == GL_UNSIGNED_INT ? 4 : type == GL_UNSIGNED_SHORT ? 2 : 1;
        if ((ULONG)count > 0xffffffffUL / width)
            return RTG3D_INVALID;
        ULONG bytes = (ULONG)count * width;
        struct OGLES2Buffer *elements = ogles2_element_buffer(ctx);
        if (elements) {
            ULONG size = ogles2_buffer_size(elements);
            draw->indexOffset = (ULONG)indices;
            if (draw->indexOffset > size || bytes > size - draw->indexOffset)
                return RTG3D_INVALID;
            rc = bufferHandle(ctx, elements, &draw->indexBuffer);
        } else {
            rc = upload(&owner->binding, indices, bytes, &transient);
            draw->indexBuffer = transient;
        }
        if (rc)
            return rc;
    }
    RTG3DHandle handle;
    struct RTG3DTarget target;
    struct OGLES2Texture *attachment = NULL;
    if (ctx->draw_fb) {
        rc = ogles2_rtg_fbo_attachment(ctx, &attachment, &handle, &target);
        if (rc != RTG3D_OK) {
            if (transient)
                owner->binding.operations->destroyResource(owner->binding.context, transient);
            return rc;
        }
        draw->target = &target;
    }

    rc = ogles2_rtg_queue(owner, &cmd, transient);
    if (rc == RTG3D_OK && attachment &&
        (target.depthStencil ? (raster->flags & RTG3D_RASTER_DEPTH_WRITE) : raster->colorWriteMask))
        ogles2_rtg_attachment_written(owner, attachment);
    return rc;
}

void ogles2_rtg_draw(struct OGLES2Context *ctx, GLenum mode, GLint first, GLsizei count, GLenum type,
    const void *indices, GLint base)
{
    ULONG backendRejected = ctx->rtg_draw->rejected;
    LONG rc = submit(ctx, mode, first, count, type, indices, base);
    if (rc) {
        if (backendRejected == ctx->rtg_draw->rejected && !ctx->rtg_draw->frontRejected++)
            ogles2_log("RTG3D first frontend draw failure status %ld caps %08lx mode %lu count %lu",
                rc, ctx->state.caps, mode, (ULONG)count);
        ogles2_error(ctx, rc == RTG3D_NO_MEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION);
    }
}
