/* SPDX-License-Identifier: MIT */
#include <graphics/displayinfo.h>
#include <proto/exec.h>
#include <proto/ogles2.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 2 || !OGLES2Open()) {
        puts("Usage: RTGGLES2NamedPixels <Picasso96 mode ID in hexadecimal>");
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
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, initial);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, green);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, changed);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, retained);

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
