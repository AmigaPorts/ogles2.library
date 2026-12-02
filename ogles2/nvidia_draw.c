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

void ogles2_nvidia_clear(struct OGLES2Context* ctx, GLbitfield mask, const GLfloat color[4], GLfloat depth, GLint clear_stencil)
{
    struct NvidiaTarget* target = ogles2_nvidia_draw_target(ctx);
    if (!target) {
        ogles2_error(ctx, GL_INVALID_FRAMEBUFFER_OPERATION);
        return;
    }
    if (!mask)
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

static GLfloat component(const UBYTE* p, GLenum type, BOOL normalized)
{
    union {
        ULONG u;
        LONG i;
        GLfloat f;
    } v;
    unsigned size = componentBytes(type);
    v.u = p[0];
    for (unsigned i = 1; i < size; ++i)
        v.u = (v.u << 8) | p[i];
    switch (type) {
        case GL_BYTE: {
            LONG x = (BYTE)v.u;
            return normalized ? (x == -128 ? -1.f : x / 127.f) : (GLfloat)x;
        }
        case GL_UNSIGNED_BYTE:
            return normalized ? v.u / 255.f : (GLfloat)v.u;
        case GL_SHORT: {
            LONG x = (WORD)v.u;
            return normalized ? (x == -32768 ? -1.f : x / 32767.f) : (GLfloat)x;
        }
        case GL_UNSIGNED_SHORT:
            return normalized ? v.u / 65535.f : (GLfloat)v.u;
        case GL_INT:
            return normalized ? (v.i == (-2147483647L - 1) ? -1.f : v.i / 2147483647.f) : (GLfloat)v.i;
        case GL_UNSIGNED_INT:
            return normalized ? v.u / 4294967295.f : (GLfloat)v.u;
        case GL_FIXED:
            return v.i / 65536.f;
        default:
            return v.f;
    }
}
static BOOL gather(
    struct OGLES2Context* ctx, const UBYTE* locations, unsigned slots, ULONG index, ULONG instance, GLfloat* dst)
{
    (void)instance;
    for (unsigned i = 0; i < slots; ++i, dst += 4) {
        unsigned attr = locations[i];
        if (attr >= OGLES2_MAX_VERTEX_ATTRIBS)
            continue;
        const struct OGLES2Array* a = &ctx->array[attr];
        if (!a->enabled) {
            for (unsigned k = 0; k < 4; ++k)
                dst[k] = ctx->state.attrib[attr][k];
            continue;
        }
        unsigned es = componentBytes(a->type);
        if (!es || a->size < 1 || a->size > 4)
            return FALSE;
        ULONG element = index;
        ULONG stride = a->stride ? a->stride : (ULONG)a->size * es;

        const UBYTE* p = a->pointer;
        ULONG bytes = a->size * es;
        if (a->buffer) {
            ULONG size = ogles2_buffer_size(a->buffer), offset = (ULONG)p;
            if (offset > size || bytes > size - offset || (stride && element > (size - offset - bytes) / stride))
                return FALSE;
            const UBYTE* shadow = ogles2_buffer_shadow(ctx, a->buffer);
            if (!shadow)
                return FALSE;
            p = shadow + offset;
        }
        if (!p || (stride && element > (~0UL - (ULONG)p) / stride))
            return FALSE;
        p += element * stride;
        for (unsigned k = 0; k < 4; ++k)
            dst[k] = k < (unsigned)a->size ? component(p + k * es, a->type, a->normalized) : (k == 3 ? 1.f : 0.f);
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
    if (slots && count > 0x7fffffffUL / (slots * 16)) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    GLfloat* vertices = slots ? AllocVec(count * slots * 16, MEMF_PUBLIC | MEMF_CLEAR) : NULL;
    if (slots && !vertices) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    struct RenderInfo surface;
    LONG key = lockNvidiaTarget(target, &surface);
    BOOL ok = key != 0;
    if (ok)
        targetState(ctx, target);
    for (ULONG instance = 0; ok && instance < instances; ++instance) {
        for (ULONG i = 0; slots && ok && i < count; ++i) {
            ULONG idx = indices ? type == GL_UNSIGNED_INT ? ((const ULONG*)indices)[i]
                    : type == GL_UNSIGNED_SHORT           ? ((const UWORD*)indices)[i]
                                                          : ((const UBYTE*)indices)[i]
                                : first + i;
            if ((base < 0 && idx < 0u - (ULONG)base) || (base > 0 && idx > ~0UL - (ULONG)base)) {
                ok = FALSE;
                break;
            }
            ok = gather(ctx, loc, slots, idx + (ULONG)base, instance, vertices + i * slots * 4);
        }
        struct NvidiaProgramDraw draw = {.program = p->image->nvidia_program,
            .state = &target->render,
            .attributes = vertices,
            .vertices = count,
            .slots = slots,
            .primitive = mode,
            .vertex_uniforms = p->cbuf[0],
            .fragment_uniforms = p->cbuf[1],
            .vertex_uniform_bytes = p->image->cbuf_words[0] * 4UL,
            .fragment_uniform_bytes = p->image->cbuf_words[1] * 4UL};
        if (ok) {
            const struct NvidiaProgramSamplers* sampled = samplers.vertex_count || samplers.fragment_count ?
                &samplers : NULL;
            if (target->render.depth_bits == 24) {
                struct NvidiaStencilState stencil = stencilState(ctx);
                ok = nvidiaDrawStencilProgram(target->card, &draw, sampled, &stencil);
            } else {
                ok = sampled ? nvidiaDrawSampledProgram(target->card, &draw, sampled) :
                    nvidiaDrawProgram(target->card, &draw);
            }
        }
        if (ok) {
            target->dirty = TRUE;
            target->sample_current = FALSE;
            target->mip_current = FALSE;
        }
    }
    if (key)
        unlockNvidiaTarget(target, key);
    if (vertices)
        FreeVec(vertices);
    if (!ok)
        ogles2_error(ctx, GL_INVALID_OPERATION);
}
