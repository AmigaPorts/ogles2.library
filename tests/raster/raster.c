/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#define clip(origin) glClipControlEXT(origin, 0x935e)
#include <proto/ogles2.h>
#define libOpen OGLES2Open
#define libClose OGLES2Close
#define WTAG OGLES2_CCT_PISTORM_WIDTH
#define HTAG OGLES2_CCT_PISTORM_HEIGHT
#define DTAG OGLES2_CCT_DEPTH
#define STAG OGLES2_CCT_STENCIL
#define MTAG OGLES2_CCT_PISTORM_MSAA

enum { Width = 8, Height = 8 };
static unsigned passed, tests;
static GLuint shader(GLenum type, const char* source)
{
    GLuint s = glCreateShader(type);
    GLint ok;
    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        puts(log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}
static GLuint program(int facing)
{
    GLuint v = shader(GL_VERTEX_SHADER, "attribute vec4 p;void main(){gl_Position=p;gl_PointSize=3.0;}");
    GLuint f = shader(GL_FRAGMENT_SHADER,
        facing ? "precision mediump float;uniform vec4 k;void main(){gl_FragColor=gl_FrontFacing?k:vec4(0.,1.,0.,1.);}"
               : "precision mediump float;uniform vec4 k;void main(){gl_FragColor=k;}");
    if (!v || !f)
        return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    GLint linked;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    glDeleteShader(v);
    glDeleteShader(f);
    if (!linked) {
        char log[512];
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        puts(log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static void reset(void)
{
    glDisable(GL_DITHER);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glStencilMask(255);
    glClearStencil(0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glViewport(0, 0, Width, Height);
}

/* Each column comes from a distinct draw call. No getter, upload, read or
 * explicit flush intervenes while eight different raster states are pending. */
static void columns(const char* target, int upper, int facing, GLuint p)
{
    static const GLenum modes[] = {
        GL_BACK, GL_FRONT, GL_FRONT_AND_BACK, GL_BACK, GL_FRONT, GL_BACK, GL_FRONT_AND_BACK, GL_BACK};
    static const int cw[] = {0, 1, 1, 0, 0, 1, 0, 1}, rev[] = {0, 0, 0, 1, 1, 1, 1, 1};
    static const int on[] = {1, 1, 1, 0, 1, 1, 1, 0};
    GLubyte pixels[Height][Width][4];
    reset();
    clip(upper ? 0x8ca2 : 0x8ca1);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "k"), 1, 0, 1, 1);
    glEnable(GL_SCISSOR_TEST);
    for (unsigned i = 0; i < Width; i++) {
        glScissor(i, 0, 1, Height);
        glFrontFace(cw[i] ? GL_CW : GL_CCW);
        glCullFace(modes[i]);
        if (on[i])
            glEnable(GL_CULL_FACE);
        else
            glDisable(GL_CULL_FACE);
        glDrawArrays(GL_TRIANGLES, rev[i] * 3, 3);
    }
    glReadPixels(0, 0, Width, Height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    unsigned bad = 0;
    for (unsigned y = 0; y < Height; y++)
        for (unsigned i = 0; i < Width; i++) {
            int front = rev[i] == cw[i],
                shown = !on[i] ||
                (modes[i] == GL_BACK           ? front
                        : modes[i] == GL_FRONT ? !front
                                               : 0);
            const GLubyte wanted[] = {shown && (!facing || front) ? 255 : 0, shown && facing && !front ? 255 : 0,
                shown && (!facing || front) ? 255 : 0};
            if (memcmp(pixels[y][i], wanted, 3)) {
                if (bad++ < 2)
                    printf("  x%u y%u rgb=%u/%u/%u expected %u/%u/%u\n", i, y, pixels[y][i][0], pixels[y][i][1],
                        pixels[y][i][2], wanted[0], wanted[1], wanted[2]);
            }
        }
    GLenum e = glGetError();
    printf("%s %s origin=%d %u/64 wrong GL%x\n", target, facing ? "facing" : "culling", upper, bad, e);
    ++tests;
    passed += !bad && !e;
}

/* Store distinct values on front and back faces with culling disabled;
 * use a second draw to reveal which face wrote every stencil sample. */
static void stencil(const char* target, int upper, GLuint p)
{
    reset();
    clip(upper ? 0x8ca2 : 0x8ca1);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "k"), 1, 0, 1, 1);
    glEnable(GL_STENCIL_TEST);
    glEnable(GL_SCISSOR_TEST);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glStencilFuncSeparate(GL_FRONT, GL_ALWAYS, 0x52, 255);
    glStencilFuncSeparate(GL_BACK, GL_ALWAYS, 0xa6, 255);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    for (unsigned x = 0; x < Width; x++) {
        glScissor(x, 0, 1, Height);
        glFrontFace((x & 1) ? GL_CW : GL_CCW);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    glStencilFunc(GL_EQUAL, 0x52, 255);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    GLubyte px[Height][Width][4];
    glReadPixels(0, 0, Width, Height, GL_RGBA, GL_UNSIGNED_BYTE, px);
    unsigned bad = 0;
    for (unsigned y = 0; y < Height; y++)
        for (unsigned x = 0; x < Width; x++) {
            GLubyte expected = (x & 1) ? 0 : 255;
            bad += px[y][x][0] != expected || px[y][x][1] || px[y][x][2] != expected;
        }
    GLenum e = glGetError();
    printf("%s two-sided stencil origin=%d %u/64 wrong GL%x\n", target, upper, bad, e);
    ++tests;
    passed += !bad && !e;
}

static void nonpolygons(const char* target, GLuint p)
{
    reset();
    clip(0x8ca1);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "k"), 1, 0, 1, 1);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_FRONT_AND_BACK);
    /* Both primitives cover the deliberately chosen interior sample. */
    for (unsigned i = 0; i < 2; i++) {
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(i ? GL_POINTS : GL_LINES, i ? 8 : 6, i ? 1 : 2);
        GLubyte px[4];
        glReadPixels(4, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        GLenum e = glGetError();
        printf("%s %s with BOTH rgb=%u/%u/%u GL%x\n", target, i ? "point" : "line", px[0], px[1], px[2], e);
        ++tests;
        passed += !e && px[0] == 255 && !px[1] && px[2] == 255;
    }
}
int main(void)
{
    ULONG err = 0;
    if (!libOpen())
        return 20;
    void* ctx = aglCreateContextTags2(&err, WTAG, 96UL, HTAG, 96UL, DTAG, 24UL, STAG, 8UL, MTAG, 0UL, TAG_DONE);
    if (!ctx) {
        printf("No D24S8 context %lu\n", err);
        libClose();
        return 20;
    }
    aglMakeCurrent(ctx);
    printf("%s %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    GLuint plain = program(0), facing = program(1);
    int ok = plain != 0;
    if (!facing)
        puts("gl_FrontFacing compiler/link unsupported");
    const GLfloat verts[] = {-1, -1, 3, -1, -1, 3, -1, -1, -1, 3, 3, -1, .125f, -1, .125f, 1, .125f, -.125f};
    GLuint vb;
    glGenBuffers(1, &vb);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(0);
    GLuint fb, tex, rb;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, Width, Height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, 0x88f0, Width, Height);
    glGenFramebuffers(1, &fb);
    for (int f = 0; f < 2 && ok; f++) {
        if (f) {
            glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                ok = 0;
                break;
            }
        }
        const char* target = f ? "fbo" : "default";
        for (int upper = 0; upper < 2; upper++) {
            columns(target, upper, 0, plain);
            if (facing)
                columns(target, upper, 1, facing);
            stencil(target, upper, plain);
        }
        nonpolygons(target, plain);
    }
    printf("raster passed %u/%u, front-facing program %u\n", passed, tests, facing != 0);
    glUseProgram(0);
    glDeleteProgram(plain);
    if (facing)
        glDeleteProgram(facing);
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &rb);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &vb);
    aglMakeCurrent(NULL);
    aglDestroyContext(ctx);
    libClose();
    return ok && facing && passed == tests ? 0 : 10;
}
