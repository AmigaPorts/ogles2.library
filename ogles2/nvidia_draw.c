/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include <boardinfo.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <nvidia/programmable.h>
#include <string.h>

static unsigned clipped(LONG position, LONG extent, unsigned limit)
{
    if (extent > 0 && position > 0x7fffffffL - extent)
        return limit;
    position += extent;
    return position < 0 ? 0 : (ULONG)position > limit ? limit : (unsigned)position;
}

static void targetState(struct OGLES2Context* ctx, struct NvidiaTarget* target)
{
    struct G84RenderState* r = &target->render;
    struct G84DrawTarget* t = &r->target;
    const struct OGLES2State* s = &ctx->state;
    BOOL upper = s->clip_origin == GL_UPPER_LEFT_EXT;
    unsigned left = 0, bottom = 0, right = t->width, top = t->height;
    if (s->caps & OGLES2_CAP_SCISSOR_TEST) {
        left = clipped(ctx->scissor[0], 0, t->width);
        right = clipped(ctx->scissor[0], ctx->scissor[2], t->width);
        bottom = clipped(ctx->scissor[1], 0, t->height);
        top = clipped(ctx->scissor[1], ctx->scissor[3], t->height);
    }
    t->scissor_x = left;
    t->scissor_y = t->height - top;
    t->scissor_width = right - left;
    t->scissor_height = top - bottom;
    t->scale[0] = 0.5f * ctx->viewport[2];
    t->scale[1] = (upper ? 0.5f : -0.5f) * ctx->viewport[3];
    t->translate[0] = ctx->viewport[0] + 0.5f * ctx->viewport[2];
    t->translate[1] = t->height - ctx->viewport[1] - 0.5f * ctx->viewport[3];
    t->scale[2] = s->depth_range[1] - s->depth_range[0];
    t->translate[2] = s->depth_range[0];
    if (s->clip_depth != GL_ZERO_TO_ONE_EXT) {
        t->scale[2] *= 0.5f;
        t->translate[2] += t->scale[2];
    }

    r->depth_func = ctx->fb_depth_bits && r->depth && (s->caps & OGLES2_CAP_DEPTH_TEST) ? s->depth_func : 0;
    r->depth_write = r->depth_func && s->depth_mask;
    r->blend = (s->caps & OGLES2_CAP_BLEND) != 0;
    r->src_rgb = s->blend_src_rgb;
    r->dst_rgb = s->blend_dst_rgb;
    r->src_alpha = s->blend_src_alpha;
    r->dst_alpha = s->blend_dst_alpha;
    r->equation_rgb = s->blend_eq_rgb;
    r->equation_alpha = s->blend_eq_alpha;
    r->polygon_offset = (s->caps & OGLES2_CAP_POLYGON_OFFSET_FILL) != 0;
    r->offset_factor = s->polygon_offset_factor;
    r->offset_units = s->polygon_offset_units;
    r->color_mask = 0;
    for (unsigned k = 0; k < 4; ++k) {
        if (ctx->fb_draw_mask && s->color_mask[k])
            r->color_mask |= 1u << k;
        r->blend_color[k] = s->blend_color[k];
    }
}

static struct NvidiaStencilFace stencilFace(const struct OGLES2State* state, unsigned face)
{
    GLint ref = state->stencil_ref[face];
    return (struct NvidiaStencilFace){.function = state->stencil_func[face],
        .stencil_fail = state->stencil_fail[face], .depth_fail = state->stencil_zfail[face],
        .pass = state->stencil_zpass[face], .reference = ref < 0 ? 0 : ref > 255 ? 255 : ref,
        .read_mask = state->stencil_value_mask[face], .write_mask = state->stencil_write_mask[face]};
}

static struct NvidiaStencilState stencilState(const struct OGLES2Context* ctx)
{
    const struct OGLES2State* state = &ctx->state;
    return (struct NvidiaStencilState){.front = stencilFace(state, 0), .back = stencilFace(state, 1),
        .front_face = state->front_face, .enabled = ctx->fb_stencil_bits && (state->caps & OGLES2_CAP_STENCIL_TEST)};
}

BOOL ogles2_nvidia_enqueue(struct OGLES2Context *ctx)
{
    if (!ctx || enqueueNvidiaDraws(ctx->nvidia_batch))
        return TRUE;
    ogles2_error(ctx, GL_INVALID_OPERATION);
    return FALSE;
}

BOOL ogles2_nvidia_finish_shared(struct OGLES2Context *ctx)
{
    if (!ctx)
        return TRUE;

    struct OGLES2Context *member = ctx->share ? ctx->share->first : ctx;
    BOOL ok = TRUE;
    while (member) {
        if (!ogles2_nvidia_flush(member))
            ok = FALSE;
        member = member->share_next;
    }
    return ok;
}

BOOL ogles2_nvidia_flush(struct OGLES2Context *ctx)
{
    if (!ctx || !ctx->nvidia_batch || flushNvidiaDraws(ctx->nvidia_batch))
        return TRUE;
    ogles2_error(ctx, GL_INVALID_OPERATION);
    return FALSE;
}

void ogles2_nvidia_clear(struct OGLES2Context* ctx, GLbitfield mask, const GLfloat color[4], GLfloat depth, GLint clear_stencil)
{
    struct NvidiaTarget* target = ogles2_nvidia_draw_target(ctx);
    if (!target) {
        ogles2_error(ctx, GL_INVALID_FRAMEBUFFER_OPERATION);
        return;
    }
    if (!mask || !ogles2_nvidia_flush(ctx))
        return;
    struct RenderInfo surface;
    LONG key = lockNvidiaTarget(target, &surface);
    if (!key) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    targetState(ctx, target);
    struct G84RenderCommand command = {.state = &target->render,
        .operation = NVIDIA_RENDER_CLEAR,
        .clear_channels = mask & GL_COLOR_BUFFER_BIT ? target->render.color_mask : 0,
        .clear_depth = (mask & GL_DEPTH_BUFFER_BIT) && ctx->fb_depth_bits && target->render.depth && ctx->state.depth_mask,
        .depth_value = depth};
    for (unsigned k = 0; k < 4; ++k)
        command.color_value[k] = color[k];
    struct NvidiaStencilState stencil = stencilState(ctx);
    stencil.clear = (mask & GL_STENCIL_BUFFER_BIT) && ctx->fb_stencil_bits && stencil.front.write_mask;
    stencil.clear_value = (UBYTE)clear_stencil;
    if (command.clear_channels || command.clear_depth || stencil.clear) {
        BOOL ok = target->render.depth_bits == 24 ? nvidiaRenderStencil(target->card, &command, &stencil) :
            nvidiaRender(target->card, &command);
        if (ok) {
            if (command.clear_channels) {
                target->dirty = TRUE;
                target->sample_current = FALSE;
                target->mip_current = FALSE;
            }
        } else
            ogles2_error(ctx, GL_INVALID_OPERATION);
    }
    unlockNvidiaTarget(target, key);
}

static unsigned componentBytes(GLenum type)
{
    switch (type) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE:
            return 1;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
            return 2;
        case GL_FIXED:
        case GL_FLOAT:
        case GL_INT:
        case GL_UNSIGNED_INT:
            return 4;
        default:
            return 0;
    }
}

/* 68k vertex arrays allow unaligned components. Read only the declared width. */
static UWORD vertexWord(const UBYTE* p)
{
    UWORD word;
    memcpy(&word, p, sizeof(word));
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    word = __builtin_bswap16(word);
#endif
    return word;
}

static ULONG vertexLong(const UBYTE* p)
{
    ULONG value;
    memcpy(&value, p, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    value = __builtin_bswap32(value);
#endif
    return value;
}

static GLfloat component(const UBYTE* p, GLenum type, BOOL normalized)
{
    switch (type) {
        case GL_BYTE: {
            LONG x = (BYTE)*p;
            return normalized ? (x == -128 ? -1.f : x / 127.f) : (GLfloat)x;
        }
        case GL_UNSIGNED_BYTE:
            return normalized ? *p / 255.f : (GLfloat)*p;
        case GL_SHORT: {
            LONG x = (WORD)vertexWord(p);
            return normalized ? (x == -32768 ? -1.f : x / 32767.f) : (GLfloat)x;
        }
        case GL_UNSIGNED_SHORT: {
            ULONG x = vertexWord(p);
            return normalized ? x / 65535.f : (GLfloat)x;
        }
        case GL_INT: {
            LONG x = (LONG)vertexLong(p);
            return normalized ? (x == (-2147483647L - 1) ? -1.f : x / 2147483647.f) : (GLfloat)x;
        }
        case GL_UNSIGNED_INT: {
            ULONG x = vertexLong(p);
            return normalized ? x / 4294967295.f : (GLfloat)x;
        }
        case GL_FIXED:
            return (LONG)vertexLong(p) / 65536.f;
        default: {
            union { ULONG u; GLfloat f; } value = {.u = vertexLong(p)};
            return value.f;
        }
    }
}

struct VertexArray {
    const UBYTE* data;
    const GLfloat* current;
    ULONG stride, last_index;
    GLenum type;
    UBYTE size, component_bytes;
    GLboolean normalized;
};

/* Stride and the last addressable element are shared by every vertex in this draw. */
static BOOL prepareArrays(struct OGLES2Context* ctx, const UBYTE* locations, unsigned slots,
    struct VertexArray* arrays)
{
    for (unsigned i = 0; i < slots; ++i) {
        struct VertexArray* array = &arrays[i];
        unsigned attr = locations[i];

        array->data = NULL;
        array->current = NULL;
        if (attr >= OGLES2_MAX_VERTEX_ATTRIBS)
            continue;

        const struct OGLES2Array* a = &ctx->array[attr];
        if (!a->enabled) {
            array->current = ctx->state.attrib[attr];
            continue;
        }

        unsigned width = componentBytes(a->type);
        if (!width || a->size < 1 || a->size > 4)
            return FALSE;

        ULONG bytes = a->size * width;
        ULONG stride = a->stride ? a->stride : bytes;

        const UBYTE* data = a->pointer;
        ULONG last = ~0UL;
        if (a->buffer) {
            ULONG size = ogles2_buffer_size(a->buffer), offset = (ULONG)data;
            if (offset > size || bytes > size - offset)
                return FALSE;
            if (stride)
                last = (size - offset - bytes) / stride;

            const UBYTE* shadow = ogles2_buffer_shadow(ctx, a->buffer);
            if (!shadow)
                return FALSE;
            data = shadow + offset;
        }
        if (!data)
            return FALSE;

        if (stride) {
            ULONG address_last = (~0UL - (ULONG)data) / stride;
            if (address_last < last)
                last = address_last;
        }

        array->data = data;
        array->stride = stride;
        array->last_index = last;
        array->type = a->type;
        array->size = a->size;
        array->component_bytes = width;
        array->normalized = a->normalized;
    }
    return TRUE;
}

static BOOL gatherArrays(const struct VertexArray* arrays, unsigned slots, ULONG index, GLfloat* dst)
{
    for (unsigned i = 0; i < slots; ++i, dst += 4) {
        const struct VertexArray* a = &arrays[i];
        if (a->current) {
            for (unsigned k = 0; k < 4; ++k)
                dst[k] = a->current[k];
        } else if (a->data) {
            ULONG element = index;
            if (element > a->last_index)
                return FALSE;
            const UBYTE* p = a->data + element * a->stride;
            for (unsigned k = 0; k < 4; ++k)
                dst[k] = k < a->size ? component(p + k * a->component_bytes, a->type, a->normalized) :
                    (k == 3 ? 1.f : 0.f);
        }
    }
    return TRUE;
}

static ULONG inputIndex(GLenum type, const void *indices, ULONG pos)
{
    const UBYTE *data = indices;
    if (type == GL_UNSIGNED_INT) {
        ULONG word;
        memcpy(&word, data + pos * sizeof(word), sizeof(word));
        return word;
    }
    if (type == GL_UNSIGNED_SHORT) {
        UWORD word;
        memcpy(&word, data + pos * sizeof(word), sizeof(word));
        return word;
    }
    return data[pos];
}

/* Keep the index cache off the stack while the card submits the completed draw. */
static __attribute__((noinline)) BOOL gatherIndexed(const struct VertexArray* arrays, unsigned slots, ULONG count,
    GLenum type, const void* indices, LONG base, GLfloat* dst)
{
    struct {
        const GLfloat* packed;
        ULONG index;
    } recent[16] = {0};

    for (ULONG i = 0; i < count; ++i, dst += slots * 4) {
        ULONG index = inputIndex(type, indices, i);
        if ((base < 0 && index < 0u - (ULONG)base) || (base > 0 && index > ~0UL - (ULONG)base))
            return FALSE;

        unsigned slot = index % (sizeof(recent) / sizeof(*recent));
        if (recent[slot].packed && recent[slot].index == index) {
            for (unsigned j = 0; j < slots; ++j)
                memcpy(dst + 4 * j, recent[slot].packed + 4 * j, 4 * sizeof(GLfloat));
        } else {
            if (!gatherArrays(arrays, slots, index + (ULONG)base, dst))
                return FALSE;
            recent[slot].index = index;
            recent[slot].packed = dst;
        }
    }
    return TRUE;
}

/* Prefer a native U16 stream when the referenced interval packs fewer
 * vertex rows. Only gather referenced entries, including on client arrays. */
static ULONG denseRows(GLenum type, const void *indices, ULONG count, ULONG *first)
{
    ULONG low = ~0UL, high = 0;
    for (ULONG i = 0; i < count; ++i) {
        ULONG index = inputIndex(type, indices, i);
        if (index < low)
            low = index;
        if (index > high)
            high = index;
    }
    ULONG span = high - low;
    *first = low;
    return span < 65536 && span < count - 1 ? span + 1 : 0;
}

static BOOL gatherDense(const struct VertexArray *arrays, unsigned slots, ULONG count,
    GLenum type, const void *indices, LONG base, ULONG first, UWORD *out, UBYTE *seen, GLfloat *vertices)
{
    for (ULONG i = 0; i < count; ++i) {
        ULONG index = inputIndex(type, indices, i);
        if ((base < 0 && index < 0u - (ULONG)base) || (base > 0 && index > ~0UL - (ULONG)base))
            return FALSE;

        ULONG row = index - first;
        out[i] = row;
        UBYTE bit = 1u << (row & 7);
        if (!(seen[row >> 3] & bit)) {
            seen[row >> 3] |= bit;
            if (!gatherArrays(arrays, slots, index + (ULONG)base, vertices + row * slots * 4))
                return FALSE;
        }
    }
    return TRUE;
}

void ogles2_nvidia_draw(struct OGLES2Context* ctx, struct OGLES2Program* p, GLenum mode, ULONG first, ULONG count,
    GLenum type, const void* indices, LONG base, ULONG instances)
{
    if (!p || !count || !instances)
        return;
    struct NvidiaTarget* target = ogles2_nvidia_draw_target(ctx);
    if (!target) {
        ogles2_error(ctx, GL_INVALID_FRAMEBUFFER_OPERATION);
        return;
    }
    if (!p->image || !p->image->nvidia_program) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    struct NvidiaSampler2D sampler_state[2][16];
    struct NvidiaProgramSamplers samplers = {.vertex = sampler_state[0], .fragment = sampler_state[1]};
    for (unsigned i = 0; i < p->image->nuniforms; ++i) {
        const struct OGLES2ImageUniform* u = &p->image->uniforms[i];
        if (u->type != GL_SAMPLER_2D)
            continue;
        if (!nvidiaHasSamplerInterface(target->card) || p->uniform_loc[i] == 0xffff) {
            ogles2_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        unsigned elements = u->array ? u->array : 1;
        for (unsigned e = 0; e < elements; ++e) {
            unsigned location = p->uniform_loc[i] + e;
            if (location >= p->nlocations || p->loc_uniform[location] != i) {
                ogles2_error(ctx, GL_INVALID_OPERATION);
                return;
            }
            struct NvidiaSampler2D desc;
            GLenum error = ogles2_nvidia_sampler(ctx, p->sampler_unit[location], &desc);
            if (error != GL_NO_ERROR) {
                ogles2_error(ctx, error);
                return;
            }
            for (unsigned stage = 0; stage < 2; ++stage) {
                if (u->sampler[stage] == ~0UL)
                    continue;
                if (u->sampler[stage] >= 16 || e >= 16 - u->sampler[stage]) {
                    ogles2_error(ctx, GL_INVALID_OPERATION);
                    return;
                }
                unsigned slot = u->sampler[stage] + e;
                sampler_state[stage][slot] = desc;
                UWORD* count = stage ? &samplers.fragment_count : &samplers.vertex_count;
                if (*count <= slot)
                    *count = slot + 1;
            }
        }
    }
    UBYTE loc[16];
    memset(loc, 0xff, sizeof(loc));
    unsigned slots = 0;
    for (unsigned i = 0; i < p->image->nattribs; ++i) {
        const struct OGLES2ImageAttrib* a = &p->image->attribs[i];
        if (a->slot == 0xff)
            continue;
        unsigned columns = a->columns ? a->columns : 1;
        if (a->slot + columns > 16 || p->attrib_index[i] + columns > OGLES2_MAX_VERTEX_ATTRIBS) {
            ogles2_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        for (unsigned c = 0; c < columns; ++c)
            loc[a->slot + c] = p->attrib_index[i] + c;
        if (a->slot + columns > slots)
            slots = a->slot + columns;
    }
    ULONG array_bytes = slots * sizeof(struct VertexArray);
    if (slots && count > (0x7fffffffUL - array_bytes) / (slots * 16)) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    BOOL batch_card = nvidiaHasBatchInterface(target->card);
    ULONG min_index = 0;
    ULONG rows = batch_card && indices && slots ? denseRows(type, indices, count, &min_index) : 0;
    if (rows && count * sizeof(UWORD) + (rows + 7) / 8 > (count - rows) * slots * 16)
        rows = 0;

    BOOL ok = TRUE;
    for (ULONG instance = 0; ok && instance < instances; ++instance) {
        ULONG vertex_bytes = (rows ? rows : count) * slots * 16;
        ULONG bytes = vertex_bytes + array_bytes;
        if (rows)
            bytes += count * sizeof(UWORD) + (rows + 7) / 8;

        GLfloat *vertices = bytes ? AllocVec(bytes, MEMF_PUBLIC | MEMF_CLEAR) : NULL;
        if (bytes && !vertices) {
            ogles2_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }

        struct VertexArray *arrays = vertices ? (struct VertexArray *)((UBYTE *)vertices + vertex_bytes) : NULL;
        UWORD *packed_indices = rows ? (UWORD *)((UBYTE *)arrays + array_bytes) : NULL;
        ok = prepareArrays(ctx, loc, slots, arrays);
        if (ok && rows) {
            ok = gatherDense(arrays, slots, count, type, indices, base, min_index, packed_indices,
                (UBYTE *)(packed_indices + count), vertices);
        } else if (ok && slots && indices) {
            ok = gatherIndexed(arrays, slots, count, type, indices, base, vertices);
        } else {
            for (ULONG i = 0; slots && ok && i < count; ++i)
                ok = gatherArrays(arrays, slots, first + i, vertices + i * slots * 4);
        }
        if (!ok) {
            if (vertices)
                FreeVec(vertices);
            break;
        }

        targetState(ctx, target);
        struct NvidiaProgramDraw draw = {.program = p->image->nvidia_program,
            .state = &target->render,
            .attributes = vertices,
            .vertices = rows ? rows : count,
            .slots = slots,
            .primitive = mode,
            .vertex_uniforms = p->cbuf[0],
            .fragment_uniforms = p->cbuf[1],
            .vertex_uniform_bytes = p->image->cbuf_words[0] * 4UL,
            .fragment_uniform_bytes = p->image->cbuf_words[1] * 4UL};
        struct NvidiaStencilState stencil = stencilState(ctx);
        struct NvidiaProgramBatchDraw command = {.draw = &draw,
            .samplers = samplers.vertex_count || samplers.fragment_count ? &samplers : NULL,
            .stencil = target->render.depth_bits == 24 ? &stencil : NULL,
            .indices = packed_indices, .index_count = rows ? count : 0};
        ok = queueNvidiaDraw(&ctx->nvidia_batch, target, &command, vertices, !ctx->share_lock);
        if (ok) {
            target->dirty = TRUE;
            target->sample_current = FALSE;
            target->mip_current = FALSE;
        }
    }
    if (!ok)
        ogles2_error(ctx, GL_INVALID_OPERATION);
}
