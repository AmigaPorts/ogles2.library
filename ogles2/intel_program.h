/* SPDX-License-Identifier: MIT */
#pragma once

#include <exec/types.h>
struct OGLES2Context;
struct OGLES2Program;
struct OGLES2Shader;
struct OGLES2NativeImage;
struct OGLES2Image;
struct Intel3DProgram;

BOOL ogles2_intel_compile(const struct OGLES2Shader *shader, char **log);
BOOL ogles2_intel_link(struct OGLES2Context *ctx, const struct OGLES2Program *program,
    struct OGLES2NativeImage **image, char **log);
struct Intel3DProgram *ogles2_intel_program(struct OGLES2Context *ctx, const struct OGLES2Image *image);
void ogles2_intel_delete_image(struct OGLES2NativeImage *image);
void ogles2_intel_release_programs(struct OGLES2Context *ctx);
