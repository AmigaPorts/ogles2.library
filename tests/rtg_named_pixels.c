/* SPDX-License-Identifier: MIT */
#include <graphics/displayinfo.h>
#include <proto/exec.h>
#include <proto/ogles2.h>
#include <GLES2/gl2ext.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GLuint compileShader(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    return shader;
}

static BOOL clientArrays(void)
{
    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; attribute vec4 col; varying vec4 c;"
        "void main(){gl_Position=vec4(p,0.0,1.0);c=col;}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec4 c; void main(){gl_FragColor=c;}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glBindAttribLocation(program, 1, "col");
    glLinkProgram(program);
    glUseProgram(program);
    glViewport(0, 0, 16, 16);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);

    struct Vertex {
        GLfloat xy[2], unused[4];
        GLubyte rgba[4];
    } vertices[9];
    GLuint buffers[2];
    glGenBuffers(2, buffers);

    /* Nonzero first, sparse client indices, element buffer with an offset,
     * then the same indices with a mixture of client and buffered attributes. */
    BOOL ok = TRUE;
    for (unsigned test = 0; test < 4; ++test) {
        GLushort indices[] = {0, 2, 5, 8};
        unsigned first = test ? 2 : 3;
        unsigned step = test ? 3 : 1;
        memset(vertices, 0, sizeof(vertices));
        for (unsigned j = 0; j < 3; ++j) {
            struct Vertex *a = &vertices[first + j * step];
            a->xy[0] = j == 1 ? 3 : -1;
            a->xy[1] = j == 2 ? 3 : -1;
            a->rgba[test % 2] = 255;
            a->rgba[3] = 255;
        }

        glClearColor(0, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct Vertex), vertices[0].xy);
        if (test == 3) {
            glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
            glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
        }
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct Vertex),
            test == 3 ? (void *)offsetof(struct Vertex, rgba) : vertices[0].rgba);

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        if (test >= 2) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
        }
        if (test == 0) {
            glDrawArrays(GL_TRIANGLES, first, 3);
        } else {
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT,
                test >= 2 ? (void *)sizeof(GLushort) : &indices[1]);
        }

        /* The queued draw must be independent of both source arrays now. */
        memset(vertices, 0, sizeof(vertices));
        memset(indices, 0, sizeof(indices));
        GLubyte pixel[4] = {0};
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        if (glGetError() || pixel[test % 2] != 255 || pixel[1 - test % 2] || pixel[2] || pixel[3] != 255) {
            printf("Client array case %u failed\n", test);
            ok = FALSE;
        }
    }

    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDeleteBuffers(2, buffers);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return ok;
}

/* A texture written and sampled within one batch must see the latest clear. */
static BOOL sampleAttachment(GLuint framebuffer)
{
    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; uniform sampler2D tex;"
        "void main(){gl_FragColor=texture2D(tex,vec2(0.5));}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);

    const GLfloat vertices[] = {-1, -1, 3, -1, -1, 3};
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, 16, 16);

    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(16, 0, 16, 16);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    GLubyte left[4] = {0}, right[4] = {0};
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
    glReadPixels(24, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, right);
    glDisableVertexAttribArray(0);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);

    const GLubyte blue[] = {0, 0, 255, 255};
    const GLubyte red[] = {255, 0, 0, 255};
    if (glGetError() || memcmp(left, blue, 4) || memcmp(right, red, 4)) {
        printf("Attachment sampling failed: %u,%u,%u,%u and %u,%u,%u,%u\n",
            left[0], left[1], left[2], left[3], right[0], right[1], right[2], right[3]);
        return FALSE;
    }
    return TRUE;
}

/* Each face must have an independent, complete chain, even at 1x1. */
static BOOL sampleCube(void)
{
    const GLfloat directions[6][3] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}
    };
    const GLubyte colors[6][4] = {
        {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255},
        {0, 255, 255, 255}, {255, 0, 255, 255}, {255, 255, 0, 255}
    };
    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; uniform samplerCube tex; uniform vec3 dir;"
        "void main(){gl_FragColor=textureCube(tex,dir);}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);

    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char reason[256] = {0};
        glGetProgramInfoLog(program, sizeof(reason), NULL, reason);
        printf("Cube link failed: %s\n", reason);
    }

    GLuint cube = 0;
    BOOL ok = FALSE;
    if (linked) {
        const GLfloat vertices[] = {-1, -1, 3, -1, -1, 3};
        glUseProgram(program);
        GLint dir = glGetUniformLocation(program, "dir");
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
        glEnableVertexAttribArray(0);
        glGenTextures(1, &cube);
        glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

        for (unsigned i = 0; i < 6; ++i) {
            GLubyte pixels[16];
            for (unsigned j = 0; j < 4; ++j) {
                memcpy(pixels + j * 4, colors[i], 4);
            }
            GLenum face = GL_TEXTURE_CUBE_MAP_POSITIVE_X + i;
            glTexImage2D(face, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            if (i != 5) {
                glTexImage2D(face, 1, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, colors[5-i]);
            }
        }

        glViewport(0, 0, 16, 16);
        glUniform3fv(dir, 1, directions[0]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glTexImage2D(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 1, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, colors[0]);
        for (unsigned i = 0; i < 6; ++i) {
            glViewport((i + 1) * 16, 0, 16, 16);
            glUniform3fv(dir, 1, directions[i]);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        const GLubyte black[] = {0, 0, 0, 255};
        ok = TRUE;
        for (unsigned i = 0; i < 7; ++i) {
            GLubyte pixel[4] = {0};
            glReadPixels(i * 16 + 8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            GLenum error = glGetError();
            if (error || memcmp(pixel, i ? colors[i-1] : black, 4)) {
                printf("Cube case %u: %u,%u,%u,%u error %lx\n", i, pixel[0], pixel[1], pixel[2], pixel[3], error);
                ok = FALSE;
            }
        }

        glDeleteTextures(1, &cube);
        glDisableVertexAttribArray(0);
        glUseProgram(0);
    }
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return ok;
}

static BOOL vectorDerivatives(void)
{
    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; varying vec2 uv; void main(){uv=p*0.5+0.5;gl_Position=vec4(p,0.0,1.0);}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "#extension GL_OES_standard_derivatives : enable\n"
        "precision highp float; varying vec2 uv;"
        "void main(){gl_FragColor=vec4(fwidth(uv)*8.0,0.0,1.0);}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);

    const GLfloat vertices[] = {-1, -1, 3, -1, -1, 3};
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, 16, 16);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    GLubyte pixels[16 * 16 * 4];
    glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    BOOL ok = glGetError() == GL_NO_ERROR;
    for (unsigned offset = 0; ok && offset < sizeof(pixels); offset += 4) {
        const GLubyte *pixel = &pixels[offset];
        if (pixel[0] < 127 || pixel[0] > 128 || pixel[1] < 127 || pixel[1] > 128 ||
            pixel[2] || pixel[3] != 255) {
            printf("Vector fwidth failed at %u: %u,%u,%u,%u\n", offset / 4, pixel[0], pixel[1], pixel[2], pixel[3]);
            ok = FALSE;
        }
    }

    glDisableVertexAttribArray(0);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return ok;
}

static BOOL sampleDepth(void)
{
    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; varying vec2 uv; void main(){uv=p*0.5+0.5;gl_Position=vec4(p,0.0,1.0);}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec2 uv; uniform sampler2D tex;"
        "void main(){gl_FragColor=texture2D(tex,uv);}");
    GLuint solid = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; void main(){gl_FragColor=vec4(1.0);}");
    GLuint write = glCreateProgram();
    glAttachShader(write, vs);
    glAttachShader(write, solid);
    glBindAttribLocation(write, 0, "p");
    glLinkProgram(write);
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    const GLfloat vertices[] = {-1, -1, 3, -1, -1, 3};
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, 16, 16);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 16, 16, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, texture, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    BOOL ok = status == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        glClearDepthf(0.75f);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 8, 16);
        glEnable(GL_DEPTH_TEST);
        glUseProgram(write);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_SCISSOR_TEST);
        glClearDepthf(1.0f);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUseProgram(program);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        for (int i = 0; i < 4; ++i) {
            if (i == 2) {
                // A partial upload must preserve the rendered half of the image.
                const GLushort value = 0x4000;
                glTexSubImage2D(GL_TEXTURE_2D, 0, 12, 8, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &value);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            GLubyte pixel[4] = {0};
            glReadPixels(4 + 8 * (i & 1), 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            GLenum error = glGetError();
            int expected = i == 3 ? 64 : i == 1 ? 191 : 128;
            if (error || pixel[0] + 1 < expected || pixel[0] > expected + 1 ||
                pixel[0] != pixel[1] || pixel[0] != pixel[2] || pixel[3] != 255) {
                printf("D16 %d error %x pixel %u,%u,%u,%u\n", i, error, pixel[0], pixel[1], pixel[2], pixel[3]);
                ok = FALSE;
            }
        }
    } else {
        printf("D16 framebuffer status %x\n", status);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    glDeleteFramebuffers(1, &framebuffer);
    glDeleteProgram(write);
    glDeleteShader(solid);
    glDisableVertexAttribArray(0);
    glUseProgram(0);
    glDeleteTextures(1, &texture);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return ok;
}

static BOOL sampleBlocks(void)
{
    static const GLubyte data[4][16] = {
        {0, 0, 255, 255, 255, 255, 255, 255},
        {0, 0, 255, 255, 255, 255, 255, 255},
        {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0, 0xf8},
        {64, 255, 0, 0, 0, 0, 0, 0, 0xe0, 7}
    };
    static const GLubyte expected[4][4] = {
        {0, 0, 0, 255}, {0, 0, 0, 0}, {255, 0, 0, 136}, {0, 255, 0, 64}
    };
    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; uniform sampler2D tex;"
        "void main(){gl_FragColor=texture2D(tex,vec2(0.5));}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    const GLfloat vertices[] = {-1, -1, 3, -1, -1, 3};
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, 16, 16);
    BOOL ok = TRUE;
    for (unsigned i = 0; i < 4; ++i) {
        GLubyte pixel[4] = {0};
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, 0x83f0 + i, 4, 4, 0, i < 2 ? 8 : 16, data[i]);
        GLenum upload = glGetError();
        glDrawArrays(GL_TRIANGLES, 0, 3);
        GLenum draw = glGetError();
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        GLenum readback = glGetError();
        printf("S3TC %lx: upload %lx draw %lx read %lx pixel %u,%u,%u,%u\n",
            0x83f0UL + i, upload, draw, readback, pixel[0], pixel[1], pixel[2], pixel[3]);
        if (upload || draw || readback || memcmp(pixel, expected[i], 4)) {
            ok = FALSE;
        }
    }

    // Cross both tile boundaries and include the sub-block mip levels.
    static GLubyte blocks[16 * 16 * 16];
    memcpy(blocks + (8 * 16 + 8) * 16, data[2], 16);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    for (unsigned level = 0, size = 64; size; ++level, size >>= 1) {
        unsigned side = (size + 3) / 4;
        glCompressedTexImage2D(GL_TEXTURE_2D, level, 0x83f2, size, size, 0, side * side * 16, blocks);
    }
    GLubyte center[4] = {0};
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
    if (glGetError() || memcmp(center, expected[2], 4)) {
        printf("DXT3 mip chain failed: %u,%u,%u,%u\n", center[0], center[1], center[2], center[3]);
        ok = FALSE;
    }

    glDisableVertexAttribArray(0);
    glUseProgram(0);
    glDeleteTextures(1, &texture);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return ok;
}

static BOOL multisampleEdge(void)
{
    GLint samples = 0, buffers = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetIntegerv(GL_SAMPLE_BUFFERS, &buffers);
    if (samples != 4 || buffers != 1) {
        printf("Expected 4 samples, got %ld in %ld buffers\n", (long)samples, (long)buffers);
        return FALSE;
    }

    GLuint vs = compileShader(GL_VERTEX_SHADER,
        "attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER,
        "precision mediump float; void main(){gl_FragColor=vec4(1.0);}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);

    // The diagonal cuts each pixel on x + y = 15 through the center.
    const GLfloat xy[] = {-1, -1, 1, -1, -1, 1};
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(xy), xy, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, 16, 16);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    GLubyte pixels[12 * 12 * 4] = {0};
    glReadPixels(2, 2, 12, 12, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    GLenum error = glGetError();
    unsigned failures = 0;
    for (unsigned y = 0; y < 12; ++y) {
        for (unsigned x = 0; x < 12; ++x) {
            const GLubyte *c = pixels + (y * 12 + x) * 4;
            int value = x + y < 11 ? 255 : x + y == 11 ? 128 : 0;
            if (abs(c[0] - value) > 5 || abs(c[1] - value) > 5 || abs(c[2] - value) > 5) {
                ++failures;
            }
        }
    }
    printf("4x resolve: inside %u edge %u outside %u, %u mismatches, GL error %x\n",
        pixels[40], pixels[44], pixels[92], failures, error);

    glDisableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &buffer);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return !failures && error == GL_NO_ERROR;
}

int main(int argc, char **argv)
{
    BOOL msaa = argc == 3 && !strcmp(argv[2], "MSAA");
    if ((argc != 2 && !msaa) || !OGLES2Open()) {
        puts("Usage: RTGGLES2NamedPixels <Picasso96 mode ID in hexadecimal> [MSAA]");
        return 20;
    }

    char *end;
    ULONG mode = strtoul(argv[1], &end, 16);
    if (!mode || mode == INVALID_ID || *end) {
        puts("Invalid mode ID");
        OGLES2Close();
        return 20;
    }

    ULONG error = 99, width = 0, height = 0;
    void *context = aglCreateContextTags2(&error, OGLES2_CCT_MODEID, mode, OGLES2_CCT_DEPTH, 16,
        OGLES2_CCT_PISTORM_MSAA, msaa ? 4 : 0,
        OGLES2_CCT_GET_WIDTH, (ULONG)&width,
        OGLES2_CCT_GET_HEIGHT, (ULONG)&height, OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!context) {
        printf("Context error %lu\n", error);
        OGLES2Close();
        return 20;
    }

    BOOL ok = FALSE;
    aglMakeCurrent(context);
    const GLubyte *renderer = glGetString(GL_RENDERER);
    if (!renderer || strcmp((const char *)renderer, "Picasso96 RTG3D")) {
        puts("Shared provider was not selected");
        goto done;
    }
    if ((msaa && !multisampleEdge()) || !clientArrays()) {
        goto done;
    }

    GLuint texture = 0, framebuffer = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 3, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("Framebuffer status %04lx\n", status);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        goto done;

    const GLubyte magenta[] = {255, 0, 255, 255};
    const GLubyte green[] = {0, 255, 0, 128};
    GLubyte initial[4] = {0}, changed[4] = {0}, retained[4] = {0};
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Change both destination and clear value before forcing submission. */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, initial);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, green);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, changed);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, retained);

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        !clientArrays() || !sampleAttachment(framebuffer) || !sampleCube() || !sampleBlocks() ||
        !sampleDepth() || !vectorDerivatives()) {
        goto done;
    }

    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);

    GLuint renderbuffer = 0;
    glGenRenderbuffers(1, &renderbuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, 3, 2);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
    status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("Renderbuffer status %04lx\n", status);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        goto done;

    GLubyte blue[] = {0, 0, 255, 255};
    GLubyte resolved[4] = {0};
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, resolved);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &renderbuffer);

    GLenum gl_error = glGetError();
    printf("Initial RGBA %u,%u,%u,%u\n", initial[0], initial[1], initial[2], initial[3]);
    printf("Updated RGBA %u,%u,%u,%u\n", changed[0], changed[1], changed[2], changed[3]);
    printf("Retained RGBA %u,%u,%u,%u\n", retained[0], retained[1], retained[2], retained[3]);
    printf("Renderbuffer RGBA %u,%u,%u,%u\n", resolved[0], resolved[1], resolved[2], resolved[3]);
    printf("GL error %04lx\n", gl_error);
    ok = gl_error == GL_NO_ERROR && !memcmp(initial, magenta, 4) &&
        !memcmp(changed, green, 4) && !memcmp(retained, magenta, 4) && !memcmp(resolved, blue, 4);

done:
    aglDestroyContext(context);
    OGLES2Close();
    puts(ok ? "PASS GLES2 RTG3D offscreen texture and renderbuffer pixels" : "FAIL GLES2 RTG3D named color");
    return ok ? 0 : 20;
}
