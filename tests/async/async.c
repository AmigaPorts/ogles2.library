/* SPDX-License-Identifier: MIT */
/* Draws flushed before sampler mutation and deletion must keep their colors. */
#include <stdio.h>
#include <string.h>
#include <proto/ogles2.h>
#include "../common/tex_shaders.h"

enum { Width = 32, Height = 8 };

static GLuint makeShader(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);

    GLint compiled;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[512];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        puts(log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static GLuint makeProgram(void)
{
    GLuint vertex = makeShader(GL_VERTEX_SHADER, tex1_vs);
    GLuint fragment = makeShader(GL_FRAGMENT_SHADER, tex1_fs);
    GLuint program = 0;
    if (vertex && fragment) {
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glBindAttribLocation(program, 0, "a_position");
        glBindAttribLocation(program, 1, "a_texcoord");
        glLinkProgram(program);

        GLint linked;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program);
            program = 0;
        }
    }
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    return program;
}

static GLuint makeTexture(GLsizei width, GLsizei height, const GLubyte *data)
{
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    return texture;
}

static int render(void)
{
    static const GLubyte red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    GLubyte pixels[Height][Width][4];
    GLuint program = makeProgram();
    if (!program)
        return 0;

    GLuint attachment = makeTexture(Width, Height, NULL);
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, attachment, 0);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    GLuint source = makeTexture(1, 1, red);

    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "u_tex"), 0);
    glDisable(GL_DITHER);
    glDisable(GL_BLEND);
    glEnableVertexAttribArray(0);
    glVertexAttrib2f(1, 0.5f, 0.5f);

    for (unsigned x = 0; ok && x < Width; ++x) {
        GLfloat xy[] = {-1,-1, 1,-1, 1,1, -1,1};
        GLushort indices[] = {0,1,2, 0,2,3};
        glViewport(x, 0, 1, Height);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, xy);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, indices);
        glFlush();
        memset(xy, 0, sizeof(xy));
        memset(indices, 0, sizeof(indices));

        if (x + 1 == Width / 2) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, green);
        }
    }

    /* Deleting or unbinding the source before readback must preserve the
     * sampled contents of every earlier draw. */
    glDeleteTextures(1, &source);
    glBindTexture(GL_TEXTURE_2D, 0);
    glReadPixels(0, 0, Width, Height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    unsigned wrong = 0;
    for (unsigned y = 0; y < Height; ++y) {
        for (unsigned x = 0; x < Width; ++x) {
            if (memcmp(pixels[y][x], x < Width / 2 ? red : green, 4))
                ++wrong;
        }
    }

    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &attachment);
    GLenum producerError = glGetError();
    printf("%u of %u pixels differed, GL error 0x%x\n",
           wrong, Width * Height, producerError);
    return ok && !wrong && !producerError;
}

int main(void)
{
    ULONG error = 0;
    if (!OGLES2Open())
        return 20;

    void *producer = aglCreateContextTags2(&error, OGLES2_CCT_PISTORM_WIDTH, 96UL,
                                            OGLES2_CCT_PISTORM_HEIGHT, 96UL, TAG_DONE);
    int ok = 0;
    if (producer) {
        aglMakeCurrent(producer);
        ok = render();
        aglMakeCurrent(NULL);
        aglDestroyContext(producer);
    } else {
        printf("could not create context (error %lu)\n", error);
    }
    OGLES2Close();
    return ok ? 0 : 10;
}
