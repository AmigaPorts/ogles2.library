/* SPDX-License-Identifier: MIT */
#include <proto/exec.h>
#include <proto/ogles2.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <proto/Picasso96.h>
#include <graphics/displayinfo.h>
#include <intuition/screens.h>
#include <stdio.h>
#include <string.h>

struct IntuitionBase *IntuitionBase;
struct Library *CyberGfxBase;
struct Library *P96Base;
struct GfxBase *GfxBase;

static struct Screen* openTestScreen(void)
{
    ULONG mode = INVALID_ID;
    while ((mode = NextDisplayInfo(mode)) != INVALID_ID) {
        const char* board = (const char*)p96GetModeIDAttr(mode, P96IDA_BOARDNAME);
        if (p96GetModeIDAttr(mode, P96IDA_ISP96) && board && !strcmp(board, "GTX 960") &&
            p96GetModeIDAttr(mode, P96IDA_WIDTH) == 1920 && p96GetModeIDAttr(mode, P96IDA_HEIGHT) == 1080 &&
            p96GetModeIDAttr(mode, P96IDA_BYTESPERPIXEL) == 4 && !ModeNotAvailable(mode)) {
            printf("Using fullscreen P96 mode %08lx\n", mode);
            return OpenScreenTags(NULL, SA_DisplayID, mode, SA_Width, 1920, SA_Height, 1080,
                SA_Depth, 32, SA_Quiet, TRUE, SA_ShowTitle, FALSE, TAG_DONE);
        }
    }
    return NULL;
}

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[256];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        printf("Shader rejected: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static BOOL sample(struct RastPort *port, int x, int y, const UBYTE expected[3], unsigned gain)
{
    ULONG rgb = ReadRGBPixel(port, x, y);
    printf("  pixel(%d,%d) = %06lx\n", x, y, rgb);
    if (rgb == ~0UL) return FALSE;
    for (unsigned i = 0; i < 3; ++i) {
        int got = (rgb >> (16 - 8*i)) & 255;
        int wanted = expected[i] / gain;
        int tolerance = !expected[0] && !expected[1] && !expected[2] ? 0 : 11;
        if (got < wanted - tolerance || got > wanted + tolerance) return FALSE;
    }
    return TRUE;
}

static BOOL testTrilinear(struct Screen *screen, GLuint buffer)
{
    GLuint vs = compile(GL_VERTEX_SHADER,
        "attribute vec2 p; uniform float scale; varying vec2 uv;"
        "void main(){gl_Position=vec4(p,0.,1.); uv=(p*0.5+0.5)*scale;}");
    GLuint fs = compile(GL_FRAGMENT_SHADER, "precision mediump float; uniform sampler2D tex; varying vec2 uv;"
        "void main(){gl_FragColor=texture2D(tex,uv);}");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 3, "p");
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    BOOL ok = linked != 0;
    GLuint texture = 0;
    if (ok) {
        glUseProgram(program);
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        for (unsigned l = 0, extent = 16; extent; ++l, extent /= 2) {
            UBYTE data[16 * 16 * 4];
            for (unsigned i = 0; i < extent * extent; ++i) {
                data[4*i] = l == 0 ? 255 : 0;
                data[4*i + 1] = l == 1 ? 255 : 0;
                data[4*i + 2] = l >= 2 ? 255 : 0;
                data[4*i + 3] = 255;
            }
            glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, extent, extent, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        }
        glUniform1i(glGetUniformLocation(program, "tex"), 0);
        GLint scale = glGetUniformLocation(program, "scale");
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 8, 0);
        glEnableVertexAttribArray(3);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);

        static const GLfloat scales[] = {1, 2, 1.41421356f};
        for (unsigned i = 0; i < sizeof(scales) / sizeof(*scales); ++i) {
            glViewport(120 + i * 20, 0, 16, 16);
            glUniform1f(scale, scales[i]);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        aglSwapBuffers();
        glFinish();

        GLenum error = glGetError();
        static const UBYTE expected[][3] = {{255, 0, 0}, {0, 255, 0}, {128, 128, 0}};
        ok = error == GL_NO_ERROR;
        for (unsigned i = 0; i < sizeof(expected) / sizeof(*expected); ++i) {
            if (!sample(&screen->RastPort, 128 + i * 20, screen->Height - 8, expected[i], 1))
                ok = FALSE;
        }
        printf("Trilinear base, mip and half-LOD pixels %s, GL error %04x\n", ok ? "match" : "fail", (unsigned)error);
    }

    glUseProgram(0);
    if (texture)
        glDeleteTextures(1, &texture);
    glDeleteProgram(program);
    glDeleteShader(fs);
    glDeleteShader(vs);
    return ok;
}

static BOOL testDepthBias(struct Screen* screen, GLint z, GLint slope, GLint color)
{
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glViewport(192, 0, 64, 16);
    glScissor(192, 0, 64, 16);
    glClearDepthf(1);
    glClear(GL_DEPTH_BUFFER_BIT);
    glUniform1f(z, 0.25f);
    glUniform1f(slope, 0.125f);
    glUniform4f(color, 1, 0, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glUniform4f(color, 0, 1, 0, 1);
    glScissor(192, 0, 16, 16);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glEnable(GL_POLYGON_OFFSET_FILL);
    glScissor(208, 0, 16, 16);
    glPolygonOffset(0, 8);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glScissor(224, 0, 16, 16);
    glPolygonOffset(0, -8);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glScissor(240, 0, 16, 16);
    glPolygonOffset(-2, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    aglSwapBuffers();
    glFinish();

    GLenum error = glGetError();
    BOOL ok = error == GL_NO_ERROR;
    static const UBYTE expected[][3] = {{255, 0, 0}, {255, 0, 0}, {0, 255, 0}, {0, 255, 0}};
    for (unsigned i = 0; i < sizeof(expected) / sizeof(*expected); ++i) {
        if (!sample(&screen->RastPort, 200 + i * 16, screen->Height - 8, expected[i], 1)) {
            ok = FALSE;
        }
    }
    printf("Depth bias disabled, positive units, negative units and negative slope %s, GL error %04x\n",
        ok ? "match" : "fail", (unsigned)error);
    return ok;
}

static BOOL testBatchedBuffer(struct Screen *screen, GLuint original, GLint z, GLint slope, GLint color)
{
    const GLfloat full[] = {-1, -1, 3, -1, -1, 3};
    const GLfloat outside[] = {2, 2, 3, 2, 2, 3};
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(full), full, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 8, 0);
    glEnableVertexAttribArray(3);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glUniform1f(z, 0);
    glUniform1f(slope, 0);

    glViewport(288, 0, 64, 16);
    glEnable(GL_SCISSOR_TEST);
    glScissor(288, 0, 64, 16);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glScissor(288, 0, 16, 16);
    glUniform4f(color, 1, 0, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glScissor(304, 0, 16, 16);
    glUniform4f(color, 0, 1, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(outside), outside);
    glScissor(320, 0, 16, 16);
    glUniform4f(color, 0, 0, 1, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(full), full);
    glScissor(336, 0, 16, 16);
    glUniform4f(color, 1, 1, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindBuffer(GL_ARRAY_BUFFER, original);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 8, 0);
    glDeleteBuffers(1, &buffer);
    glDisable(GL_SCISSOR_TEST);
    glFlush();
    aglSwapBuffers();
    glFinish();

    GLenum error = glGetError();
    BOOL ok = error == GL_NO_ERROR;
    const UBYTE expect[][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 0}, {255, 255, 0}};
    for (unsigned i = 0; i < sizeof(expect) / sizeof(*expect); ++i) {
        if (!sample(&screen->RastPort, 296 + i * 16, screen->Height - 8, expect[i], 1))
            ok = FALSE;
    }
    printf("Queued GL buffer and uniform updates with resource deletion %s, GL error %04x\n",
        ok ? "match" : "fail", (unsigned)error);
    return ok;
}

static BOOL testBufferStorage(struct Screen *screen, GLuint original, GLint z, GLint slope, GLint color)
{
    const GLfloat vertices[] = {-1, -1, 3, -1, -1, 3, 2, 2, 3, 2, 2, 3};
    const GLfloat inside[] = {-1, -1, 3, -1, -1, 3};
    const GLfloat outside[] = {2, 2, 3, 2, 2, 3};
    const GLushort indexes[] = {0, 1, 2, 3, 4, 5};
    const GLushort second[] = {3, 5, 4};
    const GLushort first[] = {0, 1, 2};
    const ULONG x = 352;
    GLuint buffers[2];

    glGenBuffers(2, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 8, 0);
    glEnableVertexAttribArray(3);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indexes), indexes, GL_DYNAMIC_DRAW);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glUniform1f(z, 0);
    glUniform1f(slope, 0);
    glViewport(x, 0, 64, 16);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, 0, 64, 16);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    glScissor(x, 0, 16, 16);
    glUniform4f(color, 1, 0, 0, 1);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);

    glBufferSubData(GL_ARRAY_BUFFER, sizeof(inside), sizeof(inside), inside);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, sizeof(first), sizeof(second), second);
    glScissor(x + 16, 0, 16, 16);
    glUniform4f(color, 0, 1, 0, 1);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)sizeof(first));

    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), NULL, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(outside), outside);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indexes), NULL, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(first), first);
    glScissor(x + 32, 0, 16, 16);
    glUniform4f(color, 0, 0, 1, 1);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);

    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), NULL, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(inside), inside);
    glScissor(x + 48, 0, 16, 16);
    glUniform4f(color, 1, 1, 0, 1);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);

    glBindBuffer(GL_ARRAY_BUFFER, original);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 8, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(2, buffers);
    glDisable(GL_SCISSOR_TEST);
    glFlush();
    aglSwapBuffers();
    glFinish();

    GLenum error = glGetError();
    BOOL ok = error == GL_NO_ERROR;
    const UBYTE expect[][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 0}, {255, 255, 0}};
    for (unsigned i = 0; i < sizeof(expect) / sizeof(*expect); ++i) {
        if (!sample(&screen->RastPort, x + 8 + i * 16, screen->Height - 8, expect[i], 1)) {
            ok = FALSE;
        }
    }

    printf("Disjoint indexed updates and two NULL buffer replacements %s, GL error %04x\n",
        ok ? "match" : "fail", (unsigned)error);
    return ok;
}

int main(void)
{
    int rc = 20;
    struct OGLES2Context *ctx = NULL;
    struct Screen *screen = NULL;
    IntuitionBase = (APTR)OpenLibrary("intuition.library", 39);
    CyberGfxBase = OpenLibrary("cybergraphics.library", 41);
    P96Base = OpenLibrary("Picasso96API.library", 2);
    GfxBase = (APTR)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !CyberGfxBase || !P96Base || !GfxBase || !OGLES2Open())
        goto done;
    screen = openTestScreen();
    if (!screen)
        goto done;
    ULONG why = 0;
    ctx = aglCreateContextTags2(&why, OGLES2_CCT_BITMAP, (ULONG)screen->RastPort.BitMap,
        OGLES2_CCT_DEPTH, 24, OGLES2_CCT_STENCIL, 8, TAG_DONE);
    if (!ctx) { printf("Context creation failed (%lu)\n", why); goto done; }
    aglMakeCurrent(ctx);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    printf("Renderer: %s\n",renderer ? renderer : "unknown");
    if (!renderer || strcmp(renderer,"Picasso96 RTG3D")) goto done;
    GLint depth=0, stencil=0;
    glGetIntegerv(GL_DEPTH_BITS,&depth);
    glGetIntegerv(GL_STENCIL_BITS,&stencil);
    printf("Depth %ld bits, stencil %ld bits\n",(LONG)depth,(LONG)stencil);
    if (depth != 24 || stencil != 8) goto done;
    GLuint vs=compile(GL_VERTEX_SHADER,"attribute vec2 pos; uniform float z; uniform float slope;"
        "void main(){gl_Position=vec4(pos,z+slope*pos.x,1.);}");
    GLuint fs=compile(GL_FRAGMENT_SHADER,"precision mediump float; uniform vec4 color; void main(){gl_FragColor=color;}");
    GLuint program=glCreateProgram(); glAttachShader(program,vs); glAttachShader(program,fs);
    glBindAttribLocation(program,3,"pos"); glLinkProgram(program);
    GLint linked=0; glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if (!linked) goto objects;
    glUseProgram(program);
    GLint z=glGetUniformLocation(program,"z"), color=glGetUniformLocation(program,"color");
    GLint slope = glGetUniformLocation(program, "slope");
    if (z<0 || color<0 || slope < 0) goto objects;
    const GLfloat verts[]={-1,-1,3,-1,-1,3};
    GLuint buffer; glGenBuffers(1,&buffer); glBindBuffer(GL_ARRAY_BUFFER,buffer);
    glBufferData(GL_ARRAY_BUFFER,sizeof(verts),verts,GL_STATIC_DRAW);
    glVertexAttribPointer(3,2,GL_FLOAT,GL_FALSE,8,0); glEnableVertexAttribArray(3);
    glViewport(0,0,96,48);
    glClearColor(0,0,0,1); glClearDepthf(1); glClearStencil(0x40);
    glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);
    GLenum initial_error=glGetError();
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS,0x55,255); glStencilMask(0x0f); glStencilOp(GL_KEEP,GL_KEEP,GL_REPLACE);
    glUniform1f(z,.25f); glUniform4f(color,0,1,0,1); glDrawArrays(GL_TRIANGLES,0,3);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_SCISSOR_TEST); glScissor(0,0,48,48);
    glUniform1f(z,-.5f);glUniform4f(color,1,0,0,1);glDrawArrays(GL_TRIANGLES,0,3);
    glDisable(GL_SCISSOR_TEST);
    glUniform1f(z,0);glUniform4f(color,0,0,1,1);glDrawArrays(GL_TRIANGLES,0,3);
    GLenum draw_error=glGetError();

    glEnable(GL_SCISSOR_TEST);glScissor(60,0,12,48);
    glClearStencil(10);glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);glDisable(GL_DEPTH_TEST);glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL,0x4a,255);glStencilMask(0);glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);
    glUniform4f(color,1,1,0,1);glDrawArrays(GL_TRIANGLES,0,3);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_SCISSOR_TEST);glScissor(28,0,12,48);glClearDepthf(1);glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);glEnable(GL_DEPTH_TEST);
    glUniform1f(z,.8f);glUniform4f(color,0,1,0,1);glDrawArrays(GL_TRIANGLES,0,3);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);glScissor(4,0,8,48);glEnable(GL_STENCIL_TEST);
    glFrontFace(GL_CCW);glStencilFuncSeparate(GL_FRONT,GL_ALWAYS,0,255);glStencilFuncSeparate(GL_BACK,GL_NEVER,0,255);
    glUniform4f(color,1,0,1,1);glDrawArrays(GL_TRIANGLES,0,3);
    glScissor(20,0,4,48); glFrontFace(GL_CW);
    glStencilFuncSeparate(GL_FRONT,GL_NEVER,0,255); glStencilFuncSeparate(GL_BACK,GL_ALWAYS,0,255);
    glUniform4f(color,0,1,1,1);glDrawArrays(GL_TRIANGLES,0,3);

    glDisable(GL_STENCIL_TEST);
    glEnable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glCullFace(GL_FRONT);
    glScissor(84, 0, 4, 48);
    glUniform4f(color, 1, 0, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glCullFace(GL_BACK);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glScissor(90, 0, 6, 48);
    glUniform4f(color, 1, 0, 0, .5f);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    GLenum test_error=glGetError();aglSwapBuffers();glFinish();GLenum present_error=glGetError();
    printf("GL errors initial=%04x draw=%04x stencil=%04x present=%04x\n",(unsigned)initial_error,(unsigned)draw_error,(unsigned)test_error,(unsigned)present_error);
    rc=initial_error||draw_error||test_error||present_error?20:0;
    static const UBYTE expected[][3] = {
        {255,0,255}, {255,0,0}, {0,255,255}, {0,255,0}, {0,0,255}, {255,255,0}, {0,0,255}, {0,0,255}, {128,0,128},
    };
    static const unsigned x[] = {8,16,22,32,55,64,80,86,92};
    for (unsigned i = 0; i < sizeof(x) / sizeof(*x); ++i) {
        if (!sample(&screen->RastPort, x[i], screen->Height - 24, expected[i], 1)) {
            rc = 20;
        }
    }
    if (!testDepthBias(screen, z, slope, color))
        rc = 20;
    if (!testBatchedBuffer(screen, buffer, z, slope, color))
        rc = 20;
    if (!testBufferStorage(screen, buffer, z, slope, color))
        rc = 20;
    if (!testTrilinear(screen, buffer))
        rc = 20;
    glDeleteBuffers(1,&buffer);
objects:
    glUseProgram(0);
    glDeleteProgram(program); glDeleteShader(fs); glDeleteShader(vs);
done:
    if (ctx) aglDestroyContext(ctx);
    if (screen) CloseScreen(screen);
    OGLES2Close();
    if (CyberGfxBase) CloseLibrary(CyberGfxBase);
    if (P96Base) CloseLibrary(P96Base);
    if (GfxBase) CloseLibrary((APTR)GfxBase);
    if (IntuitionBase) CloseLibrary((APTR)IntuitionBase);
    return rc;
}
