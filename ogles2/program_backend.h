/* SPDX-License-Identifier: MIT */
#pragma once

#include <exec/types.h>
struct OGLES2Context;
struct OGLES2Program;
struct OGLES2Shader;
struct OGLES2NativeImage;
struct OGLES2Image;

struct OGLES2ProgramBackend {
    BOOL (*compile)(const struct OGLES2Shader *shader, char **log);
    BOOL (*link)(struct OGLES2Context *ctx, const struct OGLES2Program *program,
        struct OGLES2NativeImage **image, char **log);
    BOOL (*use)(struct OGLES2Context *ctx, const struct OGLES2Image *image);
    void (*releaseImage)(struct OGLES2NativeImage *image);
    void (*releaseContext)(struct OGLES2Context *ctx);
};

const struct OGLES2ProgramBackend *ogles2_program_backend(const struct OGLES2Context *ctx);
#ifdef OGLES2_HAVE_INTEL
const struct OGLES2ProgramBackend *ogles2_intel_backend(const struct OGLES2Context *ctx);
#endif
