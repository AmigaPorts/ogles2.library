/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <proto/ogles2.h>
#define OpenGLES OGLES2Open
#define CloseGLES OGLES2Close
#define DepthTag OGLES2_CCT_DEPTH
#define StencilTag OGLES2_CCT_STENCIL
#define WidthTag OGLES2_CCT_PISTORM_WIDTH
#define HeightTag OGLES2_CCT_PISTORM_HEIGHT

static GLuint stage(GLenum type, const char* source)
{
    GLuint shader = glCreateShader(type);
    if (shader) {
        glShaderSource(shader, 1, &source, NULL);
        glCompileShader(shader);
    }
    return shader;
}

static unsigned failures, checks;
static GLint color;
static void draw(float r, float g, float b)
{
    glUniform4f(color, r, g, b, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}
static void test(const char* label)
{
    GLint z = 0, s = 0;
    glGetIntegerv(GL_DEPTH_BITS, &z);
    glGetIntegerv(GL_STENCIL_BITS, &s);
    printf("%s depth %d stencil %d\n", label, z, s);
    ++checks;
    failures += z != 24 || s != 8;
    glViewport(0, 0, 8, 8);
    glDisable(GL_DITHER);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilMask(0xff);
    glClearStencil(0x35);
    glClearDepthf(1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    draw(1, 0, 0);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 4, 8);
    glColorMask(GL_FALSE, GL_FALSE, GL_TRUE, GL_FALSE);
    glClearColor(0, 0, 1, 1);
    glDepthMask(GL_FALSE);
    glClearDepthf(.25f);
    glStencilMask(0x0f);
    glClearStencil(0xaa);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glScissor(2, 0, 2, 8);
    glDepthMask(GL_TRUE);
    glClear(GL_DEPTH_BUFFER_BIT);
    glScissor(0, 0, 8, 4);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilMask(0xff);
    glEnable(GL_STENCIL_TEST);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 0x3a, 0xff);
    glDepthFunc(GL_LEQUAL);
    draw(0, 1, 0);
    glScissor(7, 7, 1, 1);
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    if (!strcmp(label, "default"))
        glFinish();
    GLubyte pixels[8][8][4];
    glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    unsigned bad = 0;
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            int green = x < 2 && y < 4, white = x == 7 && y == 7;
            unsigned char expected[] = {
                green ? 0 : 255, green || white ? 255 : 0, ((x < 4 && !green) || white) ? 255 : 0};
            if (memcmp(pixels[y][x], expected, 3)) {
                if (bad++ < 3)
                    printf("Mismatch %u/%u: %u,%u,%u vs %u,%u,%u\n", x, y, pixels[y][x][0], pixels[y][x][1],
                        pixels[y][x][2], expected[0], expected[1], expected[2]);
            }
        }
    GLenum err = glGetError();
    checks += 65;
    failures += bad + (err != GL_NO_ERROR);
    printf("%s %u/64 wrong pixels, GLES error 0x%x\n", label, bad, err);
}
int main(void)
{
    ULONG error = 0;
    if (!OpenGLES())
        return 20;
    void* ctx =
        aglCreateContextTags2(&error, WidthTag, 96UL, HeightTag, 96UL, DepthTag, 24UL, StencilTag, 8UL, TAG_DONE);
    if (!ctx) {
        printf("no D24S8 context: %lu\n", (unsigned long)error);
        CloseGLES();
        return 20;
    }
    aglMakeCurrent(ctx);
    printf("%s %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    GLuint vs = stage(GL_VERTEX_SHADER, "attribute vec4 pos;void main(){gl_Position=pos;}");
    GLuint fs = stage(GL_FRAGMENT_SHADER, "precision mediump float;uniform vec4 k;void main(){gl_FragColor=k;}");
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
        goto failed;
    glUseProgram(p);
    color = glGetUniformLocation(p, "k");
    if (color < 0)
        goto failed;
    static const GLfloat corners[] = {-1, -1, 3, -1, -1, 3};
    GLuint vb;
    glGenBuffers(1, &vb);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    test("default");
    GLuint tex, rb, fb;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, 0x88f0, 8, 8);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("FBO status %x\n", (unsigned)status);
    if (status == GL_FRAMEBUFFER_COMPLETE)
        test("FBO");
    else
        ++failures;
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &rb);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &vb);
    glUseProgram(0);
    glDeleteProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    aglDestroyContext(ctx);
    CloseGLES();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 10 : 0;

failed:
    aglMakeCurrent(NULL);
    aglDestroyContext(ctx);
    CloseGLES();
    return 20;
}
