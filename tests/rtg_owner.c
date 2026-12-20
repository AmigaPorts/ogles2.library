/* SPDX-License-Identifier: MIT */
#include <exec/memory.h>
#include <graphics/displayinfo.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <proto/ogles2.h>
#include <GLES2/gl2ext.h>
#include <proto/rtg3d.h>
#include <stdio.h>
#include <string.h>

struct Library *P96Base, *RTG3DBase;
struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

static unsigned failures, checks, opened, closed, uploaded, released, linked, unlinked, clears, draws, presents;
static unsigned validated;
static BOOL extendedProvider;
static ULONG issued, waited;
static struct BitMap *bitmap;
static APTR owner;
static ULONG width, height;

static const GLfloat vertices[] = {-1, -1, 1, -1, 0, 1};
static const GLushort elements[] = {0, 1, 2};
static const char vertex_shader[] =
    "#version 100\nattribute vec2 position;\n"
    "void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char fragment_shader[] =
    "#version 100\nprecision mediump float;\nuniform vec4 paint;\n"
    "void main() { gl_FragColor = paint; }\n";

#define CHECK(test) do { \
    ++checks; \
    if (!(test)) { \
        ++failures; \
        printf("Failure at line %u: %s\n", __LINE__, #test); \
    } \
} while (0)

static BOOL textureTest, mipTest;
static unsigned mipUploads;
static unsigned createdImages, releasedImages, packets, retries;
static const char sample_shader[] =
    "#version 100\nprecision mediump float;\nuniform sampler2D image;\n"
    "void main() { gl_FragColor = texture2D(image, vec2(0.5)); }\n";

static BOOL namedProvider;
static unsigned namedCreates, namedWrites, namedReads, namedReleases, namedClears;
static RTG3DHandle namedHandle;
static UBYTE namedPixels[2][3][4];

static LONG namedTransfer(const struct RTG3DTransfer *transfer, BOOL write)
{
    CHECK(transfer->resource == namedHandle && namedHandle && !transfer->level && !transfer->offset);
    CHECK(transfer->x + transfer->width <= 3 && transfer->y + transfer->height <= 2);
    CHECK(transfer->width && transfer->height && transfer->rowBytes >= transfer->width * 4);
    if (transfer->resource != namedHandle || transfer->x + transfer->width > 3 ||
        transfer->y + transfer->height > 2 || !transfer->width || !transfer->height)
        return RTG3D_INVALID;

    for (unsigned y = 0; y < transfer->height; ++y) {
        UBYTE *gpu = namedPixels[transfer->y + y][transfer->x];
        UBYTE *cpu = (UBYTE *)transfer->data + y * transfer->rowBytes;
        memcpy(write ? gpu : cpu, write ? cpu : gpu, transfer->width * 4);
    }
    if (write)
        ++namedWrites;
    else
        ++namedReads;
    return RTG3D_OK;
}

static LONG openProvider(APTR board, const struct RTG3DOpenInfo *info, APTR *context)
{
    CHECK(board == owner && info->bitmap == bitmap);
    width = info->drawableWidth;
    height = info->drawableHeight;
    *context = board;
    ++opened;
    return RTG3D_OK;
}

static void closeProvider(APTR context)
{
    CHECK(context == owner && waited == issued);
    ++closed;
}

static LONG getCaps(APTR context, struct RTG3DCaps *caps)
{
    CHECK(context == owner);
    caps->features = RTG3D_CAP_DEPTH_STENCIL;
    if (extendedProvider) {
        caps->features |= RTG3D_CAP_SHADER_VALIDATION | RTG3D_CAP_DRAWABLE_READBACK;
    } else {
        /* Hardware builds already use bit 2 to advertise depth bias. */
        caps->features |= 1UL << 2;
    }
    if (namedProvider)
        caps->features |= RTG3D_CAP_IMAGE_TARGET;
    caps->maxImageWidth = caps->maxImageHeight = 2048;
    caps->maxVertexAttributes = 16;
    caps->maxTextureUnits = 16;
    caps->maxColorAttachments = 1;
    return RTG3D_OK;
}

static LONG createBuffer(APTR context, const struct RTG3DResourceInfo *info, RTG3DHandle *handle)
{
    if (namedProvider) {
        CHECK(context == owner && !namedHandle && info->kind == RTG3D_IMAGE && info->format == GL_RGBA8_OES);
        CHECK(info->width == 3 && info->height == 2 && info->levels == 1);
        *handle = namedHandle = 140 + ++namedCreates;
        return RTG3D_OK;
    }
    if (textureTest && info->kind == RTG3D_IMAGE) {
        if (mipTest) {
            CHECK(context == owner && info->width == 4 && info->height == 4 && info->levels == 3);
            *handle = 100 + ++createdImages;
            return RTG3D_OK;
        }
        CHECK(context == owner && info->width == 1 && info->height == 1);
        /* Simulate a provider that can hold only three versions at once. */
        if (createdImages < 6 && createdImages - releasedImages == 3) {
            ++retries;
            return RTG3D_NO_MEMORY;
        }
        *handle = 100 + ++createdImages;
        return RTG3D_OK;
    }
    CHECK(context == owner && info->kind == RTG3D_BUFFER);
    if (info->byteSize == sizeof(vertices)) {
        *handle = 1;
    } else if (info->byteSize == sizeof(elements)) {
        *handle = 2;
    } else {
        return RTG3D_INVALID;
    }
    return RTG3D_OK;
}

static LONG uploadBuffer(APTR context, const struct RTG3DTransfer *transfer)
{
    if (textureTest && transfer->resource > 100) {
        if (mipTest) {
            CHECK(transfer->resource == 101 && transfer->level == mipUploads);
            CHECK(transfer->level < 3 && transfer->width == (4U >> transfer->level) && transfer->height == transfer->width);
            CHECK(transfer->byteCount == transfer->width * transfer->height * 4);
            ++mipUploads;
            return RTG3D_OK;
        }
        CHECK(transfer->byteCount == 4 && transfer->resource == 100 + createdImages);
        CHECK(*(const UBYTE *)transfer->data == createdImages);
        /* The last six draws have space for the image but limited upload storage. */
        if (createdImages > 12 && createdImages - releasedImages > 3) {
            ++retries;
            return RTG3D_NO_MEMORY;
        }
        return RTG3D_OK;
    }
    if (namedProvider)
        return namedTransfer(transfer, TRUE);
    CHECK(context == owner && transfer->offset == 0);
    if (transfer->resource == 1) {
        CHECK(transfer->byteCount == sizeof(vertices) && !memcmp(transfer->data, vertices, sizeof(vertices)));
    } else {
        CHECK(transfer->resource == 2 && transfer->byteCount == sizeof(elements) &&
            !memcmp(transfer->data, elements, sizeof(elements)));
    }
    ++uploaded;
    return RTG3D_OK;
}

static void destroyBuffer(APTR context, RTG3DHandle handle)
{
    if (namedProvider) {
        CHECK(handle == namedHandle && namedHandle);
        namedHandle = 0;
        ++namedReleases;
        return;
    }
    if (textureTest && handle > 100) {
        ++releasedImages;
        CHECK(handle == 100 + releasedImages && releasedImages <= draws);
        return;
    }
    CHECK(context == owner && (handle == 1 || handle == 2) && waited == issued);
    ++released;
}

static unsigned readbacks;
static BOOL failReadback;

static LONG readDrawable(APTR context, const struct RTG3DTransfer *transfer)
{
    if (namedProvider)
        return namedTransfer(transfer, FALSE);
    CHECK(context == owner && extendedProvider);
    CHECK(draws == 1 && presents == 0 && waited < issued);
    CHECK(transfer->size == sizeof(*transfer) && transfer->resource == RTG3D_DEFAULT_DRAWABLE);
    CHECK(transfer->offset == 0 && transfer->level == 0 && transfer->x == 0 && transfer->y == 7);
    CHECK(transfer->width == 2 && transfer->height == 2 && transfer->rowBytes == 16 && transfer->byteCount == 24);
    ++readbacks;
    if (failReadback)
        return RTG3D_DEVICE_LOST;

    UBYTE *pixels = transfer->data;
    memset(pixels, 0x11, 8);
    memset(pixels + transfer->rowBytes, 0x77, 8);
    return RTG3D_OK;
}

static LONG linkProgram(APTR context, const struct RTG3DProgramInfo *info, RTG3DHandle *handle)
{
    CHECK(context == owner && info->glslVersion == 100 && info->sourceCount == 2);
    CHECK(info->attribBindingCount == 1 && info->attribBindings[0].location == 2 &&
        !strcmp(info->attribBindings[0].name, "position"));
    CHECK(info->sources[0].stage == RTG3D_VERTEX_SHADER &&
        info->sources[0].length == sizeof(vertex_shader) - 1 &&
        !memcmp(info->sources[0].source, vertex_shader, sizeof(vertex_shader) - 1));
    const char *fragment = textureTest ? sample_shader : fragment_shader;
    CHECK(info->sources[1].stage == RTG3D_FRAGMENT_SHADER && info->sources[1].length == strlen(fragment) &&
        !memcmp(info->sources[1].source, fragment, strlen(fragment)));
    *handle = 42;
    ++linked;
    return RTG3D_OK;
}

static void destroyProgram(APTR context, RTG3DHandle handle)
{
    CHECK(context == owner && handle == 42 && waited == issued);
    ++unlinked;
}

static LONG reflectProgram(APTR context, RTG3DHandle handle, ULONG interface, ULONG index,
    char *name, ULONG nameSize, struct RTG3DReflection *result)
{
    CHECK(context == owner && handle == 42);
    if (index || (interface != RTG3D_ATTRIB && interface != RTG3D_UNIFORM)) {
        return RTG3D_INVALID;
    }

    BOOL attribute = interface == RTG3D_ATTRIB;
    const char *entry = attribute ? "position" : textureTest ? "image" : "paint";
    if (nameSize <= strlen(entry)) {
        return RTG3D_NO_MEMORY;
    }
    strcpy(name, entry);
    result->location = attribute ? 2 : 7;
    result->type = attribute ? GL_FLOAT_VEC2 : textureTest ? GL_SAMPLER_2D : GL_FLOAT_VEC4;
    result->elements = 1;
    return RTG3D_OK;
}

static LONG submitCommands(APTR context, const struct RTG3DCommand *commands, ULONG count, RTG3DFence *fence)
{
    if (textureTest) {
        ++packets;
        for (ULONG i = 0; i < count; ++i) {
            const struct RTG3DBindings *bind = commands[i].data.draw.bindings;
            if (mipTest) {
                CHECK(commands[i].kind == RTG3D_DRAW && bind && bind->textureCount == 1);
                if (bind) {
                    for (ULONG j = 0; j < bind->textureCount; ++j) {
                        const struct RTG3DTextureBinding *tex = &bind->textures[j];
                        CHECK(tex->image == 101 && !releasedImages);
                        CHECK(tex->unit == j && tex->minFilter == (draws % 2 ? GL_NEAREST : GL_LINEAR_MIPMAP_LINEAR));
                    }
                }
                ++draws;
                continue;
            }
            CHECK(commands[i].kind == RTG3D_DRAW && bind && bind->textureCount == 1);
            ++draws;
            if (bind && bind->textureCount == 1) {
                CHECK(bind->textures[0].image == 100 + draws && draws > releasedImages);
            }
        }
        *fence = ++issued;
        return RTG3D_OK;
    }
    if (namedProvider) {
        CHECK(context == owner && count == 1 && commands->kind == RTG3D_CLEAR);
        const struct RTG3DClear *clear = &commands->data.clear;
        CHECK(clear->target && clear->target->colorCount == 1 && clear->target->colors[0] == namedHandle);
        CHECK(clear->rect.x == 0 && clear->rect.y == 0 && clear->rect.width == 3 && clear->rect.height == 2);
        CHECK(clear->mask == GL_COLOR_BUFFER_BIT && clear->colorWriteMask == 15);
        CHECK(clear->color[0] == 1 && clear->color[1] == 0 && clear->color[2] == 1 && clear->color[3] == 1);
        static const UBYTE magenta[] = {255, 0, 255, 255};
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < 3; ++x)
                memcpy(namedPixels[y][x], magenta, 4);
        ++namedClears;
        *fence = ++issued;
        return RTG3D_OK;
    }
    CHECK(context == owner && count && count <= 2);
    for (ULONG i = 0; i < count; ++i) {
        const struct RTG3DCommand *command = &commands[i];
        if (command->kind == RTG3D_CLEAR) {
            const struct RTG3DClear *clear = &command->data.clear;
            CHECK(!draws && clear->mask == (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
            CHECK(clear->rect.width == width && clear->rect.height == height && clear->color[2] == 1);
            CHECK(clear->depth == 1 && clear->colorWriteMask == 15);
            ++clears;
        } else {
            const struct RTG3DDraw *draw = &command->data.draw;
            CHECK(command->kind == RTG3D_DRAW && clears == 1);
            CHECK(draw->primitive == GL_TRIANGLES && draw->count == 3 && draw->indexOffset == 0);
            CHECK(draw->program == 42 && draw->indexType == GL_UNSIGNED_SHORT && draw->indexBuffer == 2);
            CHECK(draw->raster->flags & RTG3D_RASTER_DEPTH_TEST);
            CHECK(draw->bindings->attribCount == 1 && draw->bindings->uniformCount == 1);
            const struct RTG3DVertexAttrib *attr = draw->bindings->attribs;
            CHECK(attr->buffer == 1 && attr->location == 2 && attr->components == 2 && attr->type == GL_FLOAT);
            const struct RTG3DUniform *uniform = draw->bindings->uniforms;
            const GLfloat *value = uniform->values;
            CHECK(uniform->location == 7 && uniform->elements == 1 && uniform->byteCount == 16);
            CHECK(value[0] == 1 && value[1] == 0.5f && value[2] == 0 && value[3] == 1);
            ++draws;
        }
    }
    *fence = ++issued;
    return RTG3D_OK;
}

static LONG pollFence(APTR context, RTG3DFence fence)
{
    CHECK(context == owner && fence && fence <= issued);
    return fence <= waited ? RTG3D_OK : RTG3D_BUSY;
}

static LONG waitFence(APTR context, RTG3DFence fence)
{
    CHECK(context == owner && fence && fence <= issued);
    if (waited < fence) {
        waited = fence;
    }
    return RTG3D_OK;
}

static LONG present(APTR context, const struct RTG3DPresentInfo *info, RTG3DFence *fence)
{
    CHECK(context == owner && info->bitmap == bitmap && info->after == issued && waited < issued);
    CHECK(draws == 1 && info->sourceRect.width == width && info->sourceRect.height == height);
    ++presents;
    *fence = ++issued;
    return RTG3D_OK;
}

static LONG validateShader(APTR context, const struct RTG3DShaderSource *source, ULONG version, char *log, ULONG size)
{
    CHECK(context == owner && source && version == 100 && log && size > 64);
    CHECK(source->length == strlen(source->source));
    ++validated;
    if (strstr(source->source, "missing_stage_symbol")) {
        CHECK(source->stage == RTG3D_VERTEX_SHADER);
        strcpy(log, "0:2: error: missing_stage_symbol is undeclared");
        return RTG3D_INVALID;
    }

    CHECK((source->stage == RTG3D_VERTEX_SHADER && !strcmp(source->source, vertex_shader)) ||
        (source->stage == RTG3D_FRAGMENT_SHADER && !strcmp(source->source, fragment_shader)));
    log[0] = 0;
    return RTG3D_OK;
}

static const struct RTG3DShaderOperations ops = {
    {sizeof(ops), RTG3D_ABI_VERSION, openProvider, closeProvider, getCaps, createBuffer, destroyBuffer,
        uploadBuffer, readDrawable, linkProgram, destroyProgram, reflectProgram, submitCommands, pollFence, waitFence,
        present},
    validateShader
};

static GLuint shader(GLenum type, const char *source)
{
    GLuint handle = glCreateShader(type);
    glShaderSource(handle, 1, &source, NULL);
    glCompileShader(handle);
    GLint ok = 0;
    glGetShaderiv(handle, GL_COMPILE_STATUS, &ok);
    CHECK(ok);
    return handle;
}

static void mipFrame(void)
{
    GLuint texture;
    GLubyte rgba[4 * 4 * 4] = {0};
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    for (unsigned level = 0; level < 3; ++level) {
        GLsizei size = 4 >> level;
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }

    for (unsigned i = 0; i < 12; ++i) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, i % 2 ? GL_NEAREST : GL_LINEAR_MIPMAP_LINEAR);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
    }
    glFinish();
    glDeleteTextures(1, &texture);
    printf("Filter changes: images %u, uploads %u, draws %u, releases %u\n",
        createdImages, mipUploads, draws, releasedImages);
    CHECK(createdImages == 1 && mipUploads == 3 && draws == 12 && releasedImages == 1);
    CHECK(glGetError() == GL_NO_ERROR);
}

static void retireFrame(void)
{
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    for (unsigned i = 1; i <= 18; ++i) {
        GLubyte rgba[] = {i, 0, 0, 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
        /* glGetError submits pending draws. Check only at the end of each run. */
        if (i == 6) {
            glFinish();
            CHECK(packets == 2 && retries == 1 && glGetError() == GL_NO_ERROR);
        } else if (i == 12) {
            glFinish();
            CHECK(packets == 3 && retries == 1 && glGetError() == GL_NO_ERROR);
        }
    }
    glDeleteTextures(1, &texture);
    glFinish();
    printf("Texture versions %u, draws %u, packets %u, retries %u, releases %u\n",
        createdImages, draws, packets, retries, releasedImages);
    CHECK(createdImages == 18 && draws == 18 && releasedImages == 18);
    CHECK(packets == 5 && retries == 2 && glGetError() == GL_NO_ERROR);
}

static void drawFrame(void)
{
    CHECK(!strcmp((const char *)glGetString(GL_RENDERER), "Picasso96 RTG3D"));
    const GLuint vertex = shader(GL_VERTEX_SHADER, vertex_shader);
    const GLuint fragment = shader(GL_FRAGMENT_SHADER, textureTest ? sample_shader : fragment_shader);
    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glBindAttribLocation(program, 2, "position");
    glLinkProgram(program);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    CHECK(ok);
    if (!ok) {
        char log[256];
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        printf("Link log: %s\n", log);
        return;
    }
    glUseProgram(program);
    if (textureTest) {
        glUniform1i(glGetUniformLocation(program, "image"), 0);
    } else {
        glUniform4f(glGetUniformLocation(program, "paint"), 1, 0.5f, 0, 1);
    }
    GLuint resources[2];
    glGenBuffers(2, resources);
    glBindBuffer(GL_ARRAY_BUFFER, resources[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(2);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, resources[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(elements), elements, GL_STATIC_DRAW);
    if (textureTest) {
        if (mipTest) {
            mipFrame();
        } else {
            retireFrame();
        }
        glDeleteBuffers(2, resources);
        glDeleteProgram(program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        return;
    }
    glEnable(GL_DEPTH_TEST);
    glClearColor(0, 0, 1, 1);
    glClearDepthf(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
    if (extendedProvider) {
        UBYTE pixels[32];

        memset(pixels, 0xa5, sizeof(pixels));
        glPixelStorei(GL_PACK_ALIGNMENT, 8);
        glReadPixels(-1, 7, 3, 2, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        CHECK(glGetError() == GL_NO_ERROR && readbacks == 1);
        for (unsigned i = 0; i < sizeof(pixels); ++i) {
            UBYTE expected = i >= 4 && i < 12 ? 0x11 : i >= 20 && i < 28 ? 0x77 : 0xa5;
            CHECK(pixels[i] == expected);
        }

        memset(pixels, 0xa5, sizeof(pixels));
        failReadback = TRUE;
        glReadPixels(-1, 7, 3, 2, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        CHECK(glGetError() == GL_INVALID_OPERATION && readbacks == 2);
        for (unsigned i = 0; i < sizeof(pixels); ++i) {
            CHECK(pixels[i] == 0xa5);
        }
    }
    aglSwapBuffers();
    glFinish();
    CHECK(glGetError() == GL_NO_ERROR);
    glDeleteBuffers(2, resources);
    glDeleteProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
}

static void namedFrame(void)
{
    GLuint texture, framebuffer;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 3, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(glGetError() == GL_NO_ERROR && namedClears == 1 && namedCreates == 1);

    static const UBYTE magenta[] = {255, 0, 255, 255};
    static const UBYTE green[] = {0, 255, 0, 255};
    UBYTE pixel[4];
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    CHECK(glGetError() == GL_NO_ERROR && !memcmp(pixel, magenta, 4) && namedReads == 1);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, green);
    CHECK(glGetError() == GL_NO_ERROR && namedReads == 2 && namedReleases == 1);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    CHECK(glGetError() == GL_NO_ERROR && !memcmp(pixel, green, 4));
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    CHECK(glGetError() == GL_NO_ERROR && !memcmp(pixel, magenta, 4));
    CHECK(namedReads == 4 && namedCreates == 2 && namedWrites == 2 && presents == 0);

    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);
    CHECK(namedReleases == 2 && !namedHandle && glGetError() == GL_NO_ERROR);

    GLuint renderbuffer;
    glGenRenderbuffers(1, &renderbuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, 3, 2);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(glGetError() == GL_NO_ERROR && namedClears == 2 && namedCreates == 3);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    CHECK(glGetError() == GL_NO_ERROR && !memcmp(pixel, magenta, 4));
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &renderbuffer);
    CHECK(namedReleases == 3 && !namedHandle && glGetError() == GL_NO_ERROR);

}

int main(int argc, char **argv)
{
    mipTest = argc == 2 && !strcmp(argv[1], "mip");
    textureTest = mipTest || (argc == 2 && !strcmp(argv[1], "retire"));
    namedProvider = argc == 2 && !strcmp(argv[1], "named");
    extendedProvider = argc == 1 || namedProvider;
    GfxBase = (APTR)OpenLibrary("graphics.library", 39);
    IntuitionBase = (APTR)OpenLibrary("intuition.library", 39);
    P96Base = OpenLibrary("Picasso96API.library", 2);
    RTG3DBase = OpenLibrary("rtg3d.library", 1);
    if (!GfxBase || !IntuitionBase || !P96Base || !RTG3DBase || !OGLES2Open()) {
        puts("Missing fixture libraries");
        return 20;
    }

    struct Screen *screen = NULL;
    ULONG mode = INVALID_ID;
    while ((mode = NextDisplayInfo(mode)) != INVALID_ID) {
        if (p96GetModeIDAttr(mode, P96IDA_ISP96) && p96GetModeIDAttr(mode, P96IDA_WIDTH) == 640 &&
            p96GetModeIDAttr(mode, P96IDA_RGBFORMAT) == RGBFB_R5G6B5PC) {
            screen = OpenScreenTags(NULL, SA_DisplayID, mode, SA_Depth, 16, SA_Quiet, TRUE, TAG_DONE);
            if (screen) {
                break;
            }
        }
    }
    if (!screen) {
        puts("Missing RGB565 Picasso96 screen");
        return 20;
    }

    bitmap = screen->RastPort.BitMap;
    owner = (APTR)p96GetBitMapAttr(bitmap, P96BMA_BOARDMEMBASE);
    struct RTG3DOperations old = ops.base;
    old.size = sizeof(old);
    struct RTG3DProvider provider = {sizeof(provider), RTG3D_ABI_VERSION, (CONST_STRPTR)"graphics.library",
        owner, owner, extendedProvider ? &ops.base : &old, p96GetModeIDAttr(mode, P96IDA_BOARDNUMBER)};
    APTR otherMemory = AllocVec(16, MEMF_PUBLIC);
    CHECK(otherMemory);
    struct RTG3DProvider other = provider;
    other.board = other.boardMemoryBase = otherMemory;
    other.boardNumber = RTG3D_BOARD_UNKNOWN;
    if (otherMemory) {
        CHECK(RTG3DRegisterProvider(&other) == RTG3D_OK);
    }
    ULONG error = 99;
    void *context = aglCreateContextTags2(&error, OGLES2_CCT_BITMAP, (ULONG)bitmap, OGLES2_CCT_DEPTH, 16,
        OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    CHECK(!context && !opened);
    if (context) {
        aglDestroyContext(context);
    }

    CHECK(RTG3DRegisterProvider(&provider) == RTG3D_OK);
    error = 99;
    context = aglCreateContextTags2(&error, OGLES2_CCT_BITMAP, (ULONG)bitmap, OGLES2_CCT_DEPTH, 16,
        OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    CHECK(context && error == OGLES2_CCE_OK);
    if (!context) {
        printf("Context error %lu\n", error);
    }
    if (context && namedProvider) {
        aglMakeCurrent(context);
        namedFrame();
        aglDestroyContext(context);
    } else if (context) {
        aglMakeCurrent(context);
        const char *invalid = "#version 100\nvoid main() { gl_Position = missing_stage_symbol; }";
        GLuint invalidShader = glCreateShader(GL_VERTEX_SHADER);
        glShaderSource(invalidShader, 1, &invalid, NULL);
        glCompileShader(invalidShader);
        GLint compiled = 0;
        char log[64];
        glGetShaderiv(invalidShader, GL_COMPILE_STATUS, &compiled);
        glGetShaderInfoLog(invalidShader, sizeof(log), NULL, log);
        CHECK(compiled == !extendedProvider);
        CHECK(extendedProvider ? strstr(log, "missing_stage_symbol") != NULL : log[0] == 0);
        CHECK(linked == 0 && glGetError() == GL_NO_ERROR);
        glDeleteShader(invalidShader);
        drawFrame();
        aglDestroyContext(context);
    }
    CHECK(opened == 1 && closed == 1);
    if (namedProvider) {
        CHECK(namedClears == 2 && namedWrites == 3 && namedReads == 5 && namedReleases == 3 && !presents);
    } else {
        CHECK(validated == (extendedProvider ? 3 : 0));
        CHECK(uploaded == 2 && released == 2);
        CHECK(linked == 1 && unlinked == 1);
        if (!textureTest) {
            CHECK(clears == 1 && draws == 1 && presents == 1);
        }
    }
    CHECK(RTG3DUnregisterProvider(&provider) == RTG3D_OK);
    if (otherMemory) {
        CHECK(RTG3DUnregisterProvider(&other) == RTG3D_OK);
        FreeVec(otherMemory);
    }
    CloseScreen(screen);
    printf("GLES2 RTG3D: %u checks, %u errors, %u draws, %u presents\n", checks, failures, draws, presents);
    OGLES2Close();
    CloseLibrary(RTG3DBase);
    CloseLibrary(P96Base);
    CloseLibrary((APTR)IntuitionBase);
    CloseLibrary((APTR)GfxBase);
    return failures ? 20 : 0;
}
