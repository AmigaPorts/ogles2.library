/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include "native_program.h"
#include "program_backend.h"
#include "rtg_draw.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>

static void releaseImage(struct OGLES2NativeImage *image)
{
    struct OGLES2RTGDraw *owner = image->rtg_owner;
    ogles2_rtg_flush_program(owner, image->rtg_handle);
    owner->binding.operations->destroyProgram(owner->binding.context, image->rtg_handle);
    FreeVec(image);
}

RTG3DHandle ogles2_rtg_program(APTR context, const struct OGLES2Program *program)
{
    const struct OGLES2NativeImage *image = program ? (const void *)program->image : NULL;
    return image && image->rtg_owner && image->rtg_owner->binding.context == context ? image->rtg_handle : 0;
}

static BOOL useProgram(struct OGLES2Context *ctx, const struct OGLES2Image *image)
{
    const struct OGLES2NativeImage *native = (const void *)image;
    return native->rtg_owner == ctx->rtg_draw && native->rtg_handle;
}

static BOOL getSymbol(const void *symbols, ULONG i, struct OGLES2NativeSymbol *symbol)
{
    *symbol = ((const struct OGLES2NativeSymbol *)symbols)[i];
    return TRUE;
}

static struct OGLES2NativeImage *reflectProgram(struct OGLES2RTGDraw *owner, RTG3DHandle handle)
{
    struct OGLES2NativeSymbol *symbols = NULL;
    ULONG count = 0, capacity = 0, words = 0, samplers = 0;
    struct OGLES2NativeImage *image = NULL;
    for (unsigned k = 0; k < 2; ++k) {
        ULONG interface = k ? RTG3D_UNIFORM : RTG3D_ATTRIB;
        for (ULONG i = 0; ; ++i) {
            struct RTG3DReflection entry = {.size = sizeof(entry)};
            char *name = NULL;
            LONG rc = RTG3D_NO_MEMORY;
            for (ULONG size = 64; rc == RTG3D_NO_MEMORY && size <= 0x40000000UL; size *= 2) {
                name = AllocVec(size, MEMF_ANY);
                if (!name) goto done;
                rc = owner->binding.operations->reflect(owner->binding.context, handle, interface, i, name, size, &entry);
                if (rc != RTG3D_OK) { FreeVec(name); name = NULL; }
            }
            if (rc == RTG3D_INVALID) break;
            if (rc != RTG3D_OK) goto done;

            if (capacity == count) {
                ULONG cap = capacity ? 2 * capacity : 16;
                if (cap > INT32_MAX / sizeof(*symbols)) { FreeVec(name); goto done; }
                struct OGLES2NativeSymbol *next = AllocVec(cap * sizeof(*symbols), MEMF_ANY);
                if (!next) { FreeVec(name); goto done; }
                if (count) CopyMem(symbols, next, count * sizeof(*symbols));
                FreeVec(symbols);
                symbols = next;
                capacity = cap;
            }

            struct OGLES2NativeSymbol *s = &symbols[count++];
            *s = (struct OGLES2NativeSymbol){name, OGLES2_NATIVE_ATTRIBUTE, entry.type,
                entry.elements, entry.location, {entry.location, UINT32_MAX}};
            if (entry.location < 0 || !entry.elements) goto done;
            if (k) {
                /* These offsets describe only the frontend's glUniform storage.
                 * The card places values into the stages when queuing a draw. */
                if (entry.type == GL_SAMPLER_2D || entry.type == GL_SAMPLER_CUBE) {
                    if (entry.elements > OGLES2_MAX_STAGE_SAMPLERS - samplers) goto done;
                    s->kind = OGLES2_NATIVE_SAMPLER;
                    s->placement[0] = UINT32_MAX;
                    s->placement[1] = samplers;
                    samplers += entry.elements;
                } else {
                    ULONG cols = entry.type == GL_FLOAT_MAT2 ? 2 : entry.type == GL_FLOAT_MAT3 ? 3 :
                        entry.type == GL_FLOAT_MAT4 ? 4 : 1;
                    if (entry.elements > (UINT16_MAX - words) / (4 * cols)) goto done;
                    s->kind = OGLES2_NATIVE_UNIFORM;
                    s->placement[0] = 4 * words;
                    words += entry.elements * 4 * cols;
                }
            }
        }
    }

    struct OGLES2NativeReflection reflection = {.name = "RTG3D", .symbols = symbols, .get_symbol = getSymbol,
        .count = count, .uniform_words = {words, 0}};
    image = ogles2_reflect_native(&reflection);
done:
    for (ULONG i = 0; i < count; ++i) FreeVec((APTR)symbols[i].name);
    FreeVec(symbols);
    return image;
}

static BOOL link(struct OGLES2Context *ctx, const struct OGLES2Program *program,
    struct OGLES2NativeImage **result, char **log)
{
    (void)log;
    struct OGLES2RTGDraw *owner = ctx->rtg_draw;
    const struct RTG3DShaderSource stages[] = {
        {RTG3D_VERTEX_SHADER, strlen(program->vs->source), program->vs->source},
        {RTG3D_FRAGMENT_SHADER, strlen(program->fs->source), program->fs->source}
    };
    struct RTG3DAttribBinding bindings[OGLES2_MAX_BINDINGS];
    for (unsigned i = 0; i < program->nbindings; ++i)
        bindings[i] = (struct RTG3DAttribBinding){program->bind_name[i], program->bind_index[i]};
    struct RTG3DProgramInfo info = {sizeof(info), 2, stages, 100, program->nbindings, bindings};
    RTG3DHandle handle = 0;
    if (owner->binding.operations->createProgram(owner->binding.context, &info, &handle) != RTG3D_OK || !handle)
        return FALSE;

    struct OGLES2NativeImage *image = reflectProgram(owner, handle);
    if (!image) {
        owner->binding.operations->destroyProgram(owner->binding.context, handle);
        return FALSE;
    }

    image->rtg_owner = owner;
    image->rtg_handle = handle;
    image->image.backend = ogles2_program_backend(ctx);
    *result = image;
    return TRUE;
}

const struct OGLES2ProgramBackend *ogles2_program_backend(const struct OGLES2Context *ctx)
{
    static const struct OGLES2ProgramBackend rtg = {NULL, link, useProgram, releaseImage, NULL};
    if (ctx->rtg_draw && ctx->rtg_draw->registry) return &rtg;
#ifdef OGLES2_HAVE_INTEL
    return ogles2_intel_backend(ctx);
#else
    return NULL;
#endif
}
