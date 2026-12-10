/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include "native_program.h"
#include "intel_program.h"
#include "program_backend.h"
#include <dos/dostags.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <intelgfx/program.h>
#include <intelgfx/render.h>
#include <string.h>

enum CompilerFile { VERTEX, FRAGMENT, BINDINGS, PROGRAM, LOG, FILE_COUNT };

struct CompilerRequest {
    char directory[32];
    char path[FILE_COUNT][48];
};

static BOOL beginRequest(struct CompilerRequest* request)
{
    static const char* const leaf[] = {"source.vert", "source.frag", "bindings", "program.igp", "log"};
    static ULONG sequence;
    ULONG task = (ULONG)FindTask(NULL);

    for (;;) {
        Forbid();
        ULONG serial = sequence++;
        Permit();
        ogles2_format(request->directory, sizeof(request->directory), "T:IGL%08lx-%08lx", task, serial);
        BPTR lock = CreateDir((STRPTR)request->directory);
        if (lock) {
            UnLock(lock);
            break;
        }
        if (IoErr() != ERROR_OBJECT_EXISTS)
            return FALSE;
    }

    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        ogles2_format(request->path[i], sizeof(request->path[i]), "%s/%s", (ULONG)request->directory, (ULONG)leaf[i]);
    }
    return TRUE;
}

static void endRequest(struct CompilerRequest* request)
{
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        DeleteFile((STRPTR)request->path[i]);
    DeleteFile((STRPTR)request->directory);
}

static BOOL writeSource(const char* path, const char* source)
{
    BPTR file = Open((STRPTR)path, MODE_NEWFILE);
    if (!file)
        return FALSE;

    LONG size = strlen(source);
    BOOL ok = Write(file, (APTR)source, size) == size;
    return Close(file) && ok;
}

static BOOL writeBindings(const char* path, const struct OGLES2Program* program)
{
    BPTR file = Open((STRPTR)path, MODE_NEWFILE);
    if (!file)
        return FALSE;

    BOOL ok = TRUE;
    for (unsigned i = 0; ok && i < program->nbindings; ++i) {
        const char* name = program->bind_name[i];
        /* A name containing whitespace cannot identify an active GLSL input. */
        const unsigned char* ch = (const unsigned char*)name;
        while (*ch > ' ')
            ++ch;
        if (!*name || *ch)
            continue;

        char line[80];
        LONG size = ogles2_format(line, sizeof(line), "%lu %s\n", (ULONG)program->bind_index[i], (ULONG)name);
        ok = Write(file, line, size) == size;
    }
    return Close(file) && ok;
}

static void* readFile(const char* path, ULONG* size)
{
    BPTR file = Open((STRPTR)path, MODE_OLDFILE);
    if (!file)
        return NULL;

    UBYTE* data = NULL;
    if (Seek(file, 0, OFFSET_END) != -1) {
        LONG bytes = Seek(file, 0, OFFSET_BEGINNING);
        if (bytes > 0) {
            data = AllocVec((ULONG)bytes + 1, MEMF_ANY);
            if (data && Read(file, data, bytes) == bytes) {
                data[bytes] = 0;
                *size = bytes;
            } else if (data) {
                FreeVec(data);
                data = NULL;
            }
        }
    }
    Close(file);
    return data;
}

static BOOL failed(char** info, const char* message)
{
    if (!*info) {
        ULONG bytes = strlen(message) + 1;
        *info = AllocVec(bytes, MEMF_ANY);
        if (*info)
            memcpy(*info, message, bytes);
    }
    return FALSE;
}

static BOOL runCompiler(struct CompilerRequest *request, const char *args, char **log)
{
    char command[512];
    BPTR input = Open((STRPTR)"NIL:", MODE_OLDFILE);
    BPTR output = Open((STRPTR)request->path[LOG], MODE_NEWFILE);
    LONG rc = -1;

    if (input && output) {
        ogles2_format(command, sizeof(command), "LIBS:intelgfx/intelglslc %s", (ULONG)args);
        struct TagItem tags[] = {{SYS_Input, input}, {SYS_Output, output},
            {NP_StackSize, 4UL * 1024 * 1024}, {NP_WindowPtr, (ULONG)-1}, {TAG_DONE, 0}};
        rc = SystemTagList((STRPTR)command, tags);
    }
    if (input)
        Close(input);
    if (output)
        Close(output);

    ULONG bytes = 0;
    *log = readFile(request->path[LOG], &bytes);
    return rc == 0 || failed(log, "Intel GLSL compiler failed.");
}

BOOL ogles2_intel_compile(const struct OGLES2Shader *shader, char **log)
{
    struct CompilerRequest request;
    if (!beginRequest(&request))
        return failed(log, "Could not create Intel compiler directory in T:.");

    const char *source = request.path[shader->type == GL_VERTEX_SHADER ? VERTEX : FRAGMENT];
    BOOL ok = writeSource(source, shader->source);
    if (ok) {
        char args[96];
        ogles2_format(args, sizeof(args), "CHECK100 %s", (ULONG)source);
        ok = runCompiler(&request, args, log);
    } else {
        failed(log, "Could not write Intel shader source.");
    }

    endRequest(&request);
    return ok;
}

static BOOL symbolAt(const void *view, ULONG index, struct OGLES2NativeSymbol *symbol)
{
    struct IntelProgramSymbol decoded;
    if (!getIntelProgramSymbol(view, index, &decoded))
        return FALSE;

    *symbol = (struct OGLES2NativeSymbol){decoded.name, (enum OGLES2NativeSymbolKind)decoded.kind,
        decoded.type, decoded.array_size, decoded.location, {decoded.placement[0], decoded.placement[1]}};
    return TRUE;
}

struct IntelProgramInstance {
    struct IntelProgramInstance *next;
    const struct OGLES2Image *image;
    struct Intel3DProgram *handle;
};

struct Intel3DProgram *ogles2_intel_program(struct OGLES2Context *ctx, const struct OGLES2Image *image)
{
    const struct OGLES2NativeImage *native = (const struct OGLES2NativeImage *)image;
    if (!ctx->intel_context || !image || image->backend != ogles2_program_backend(ctx))
        return NULL;

    struct IntelProgramInstance *instance;
    for (instance = ctx->intel_programs; instance; instance = instance->next) {
        if (instance->image == image)
            return instance->handle;
    }

    instance = AllocVec(sizeof(*instance), MEMF_ANY);
    if (!instance)
        return NULL;
    instance->handle = ctx->intel_api->createProgram(ctx->intel_context, native->binary, native->bytes);
    if (!instance->handle) {
        FreeVec(instance);
        return NULL;
    }
    instance->image = image;
    instance->next = ctx->intel_programs;
    ctx->intel_programs = instance;
    return instance->handle;
}

static void releasePrograms(struct OGLES2Context *ctx, const struct OGLES2Image *image)
{
    struct IntelProgramInstance **link = &ctx->intel_programs;
    while (*link) {
        struct IntelProgramInstance *instance = *link;
        if (image && instance->image != image) {
            link = &instance->next;
            continue;
        }
        ctx->intel_api->deleteProgram(ctx->intel_context, instance->handle);
        *link = instance->next;
        FreeVec(instance);
    }
}

void ogles2_intel_release_programs(struct OGLES2Context *ctx)
{
    releasePrograms(ctx, NULL);
}

void ogles2_intel_delete_image(struct OGLES2NativeImage *image)
{
    for (struct OGLES2Context *ctx = image->share->first; ctx; ctx = ctx->share_next)
        releasePrograms(ctx, &image->image);
    FreeVec(image->binary);
    FreeVec(image);
}

BOOL ogles2_intel_link(struct OGLES2Context *ctx, const struct OGLES2Program *program,
    struct OGLES2NativeImage **result, char **log)
{
    struct CompilerRequest request;
    if (!beginRequest(&request))
        return failed(log, "Could not create Intel compiler directory in T:.");

    BOOL ok = writeSource(request.path[VERTEX], program->vs->source) &&
        writeSource(request.path[FRAGMENT], program->fs->source) && writeBindings(request.path[BINDINGS], program);
    ULONG size = 0;
    void *bytes = NULL;
    if (ok) {
        char args[320];
        ogles2_format(args, sizeof(args), "ES100 LIBS:intelgfx/kbl.json %s %s %s %s",
            (ULONG)request.path[VERTEX], (ULONG)request.path[FRAGMENT],
            (ULONG)request.path[BINDINGS], (ULONG)request.path[PROGRAM]);
        ok = runCompiler(&request, args, log);
        if (ok)
            bytes = readFile(request.path[PROGRAM], &size);
    } else {
        failed(log, "Could not write Intel shader sources or attribute bindings.");
    }
    endRequest(&request);

    if (!ok)
        return FALSE;

    struct IntelLinkedColor native;
    struct IntelProgramReflection symbols;
    struct OGLES2NativeImage *image = NULL;
    if (bytes && readIntelReflectedProgram(bytes, size, &native, &symbols) && native.reflected) {
        struct OGLES2NativeReflection reflection = {
            .name = "Intel Gen9 GLSL", .symbols = &symbols, .get_symbol = symbolAt,
            .count = symbols.count, .uniform_words = {native.uniform_words[0], native.uniform_words[1]},
            .active_inputs = symbols.attribute_mask, .has_input_mask = TRUE};
        image = ogles2_reflect_native(&reflection);
    }
    if (!image) {
        if (bytes)
            FreeVec(bytes);
        if (*log)
            FreeVec(*log);
        *log = NULL;
        return failed(log, "Invalid or unsupported Intel program reflection.");
    }
    image->image.backend = ogles2_program_backend(ctx);
    image->binary = bytes;
    image->bytes = size;
    image->share = ctx->share;
    if (!ogles2_intel_program(ctx, &image->image)) {
        ogles2_intel_delete_image(image);
        if (*log)
            FreeVec(*log);
        *log = NULL;
        return failed(log, "The Intel card could not load the linked program.");
    }
    *result = image;
    return TRUE;
}

static BOOL useProgram(struct OGLES2Context *ctx, const struct OGLES2Image *image)
{
    return ogles2_intel_program(ctx, image) != NULL;
}

const struct OGLES2ProgramBackend *ogles2_intel_backend(const struct OGLES2Context *ctx)
{
    static const struct OGLES2ProgramBackend intel = {
        ogles2_intel_compile, ogles2_intel_link, useProgram, ogles2_intel_delete_image, ogles2_intel_release_programs
    };
    return ctx->intel_context ? &intel : NULL;
}
