/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include <dos/dos.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>

enum CompilerFile { VERTEX, FRAGMENT, COMPUTE, BINDINGS, PROGRAM, LOG, FILE_COUNT };

struct CompilerRequest {
    char directory[32];
    char path[FILE_COUNT][48];
};

/* Resolve PROGDIR: in the application process. A shell started by System()
 * has its own program directory. Quote the AmigaShell metacharacters in a
 * volume or directory name before building its argument list. */
static BOOL findCompiler(char* command, unsigned capacity)
{
    static const char* const candidates[] = {
        "LIBS:gm206glslc", "C:gm206glslc", "PROGDIR:libs/gm206glslc", "PROGDIR:gm206glslc"};
    for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        BPTR lock = Lock((STRPTR)candidates[i], ACCESS_READ);
        if (!lock)
            continue;
        char path[512];
        BOOL ok = NameFromLock(lock, (STRPTR)path, sizeof(path));
        UnLock(lock);
        if (!ok)
            continue;

        unsigned used = 0;
        command[used++] = '"';
        for (const char* ch = path; *ch; ++ch) {
            if (used + 4 > capacity || *ch == '\n' || *ch == '\r')
                return FALSE;
            if (*ch == '*' || *ch == '"' || *ch == '$' || *ch == '`')
                command[used++] = '*';
            command[used++] = *ch;
        }
        command[used++] = '"';
        command[used] = 0;
        return TRUE;
    }
    return FALSE;
}

static BOOL beginRequest(struct CompilerRequest* request)
{
    static const char* const leaf[] = {"source.vert", "source.frag", "source.comp", "bindings", "program.nvgp", "log"};
    static ULONG sequence;
    ULONG task = (ULONG)FindTask(NULL);

    for (;;) {
        Forbid();
        ULONG serial = sequence++;
        Permit();
        ogles2_format(request->directory, sizeof(request->directory), "T:NVGL%08lx-%08lx", task, serial);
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

static BOOL invoke(const char* command, const char* log, char** info)
{
    BPTR input = Open((STRPTR) "NIL:", MODE_OLDFILE);
    BPTR output = Open((STRPTR)log, MODE_NEWFILE);
    LONG status = -1;

    if (input && output) {
        struct TagItem tags[] = {{SYS_Input, input}, {SYS_Output, output}, {SYS_Asynch, FALSE},
            {NP_StackSize, 4UL * 1024 * 1024}, {NP_WindowPtr, (ULONG)-1}, {TAG_DONE, 0}};
        status = SystemTagList((STRPTR)command, tags);
    }
    if (input)
        Close(input);
    if (output)
        Close(output);

    ULONG size;
    *info = readFile(log, &size);
    return status == 0 || failed(info, "gm206glslc could not compile the shader.\n");
}

static const char* profile(const struct OGLES2Context* ctx)
{
    (void)ctx;
    return "100";
}

BOOL ogles2_nvidia_compile_shader(struct OGLES2Context* ctx, const struct OGLES2Shader* shader, char** info)
{
    *info = NULL;
    char compiler[1024];
    if (!findCompiler(compiler, sizeof(compiler)))
        return failed(info, "Install gm206glslc in LIBS: or beside the application.\n");

    struct CompilerRequest request;
    if (!beginRequest(&request))
        return failed(info, "Could not create the compiler work directory in T:.\n");

    const char* source = request.path[shader->type == GL_VERTEX_SHADER ? VERTEX
            : shader->type == GL_FRAGMENT_SHADER                       ? FRAGMENT
                                                                       : COMPUTE];
    BOOL ok = writeSource(source, shader->source);
    if (ok) {
        char command[sizeof(compiler) + 128];
        ogles2_format(command, sizeof(command), "%s CHECK%s %s", (ULONG)compiler, (ULONG)profile(ctx), (ULONG)source);
        ok = invoke(command, request.path[LOG], info);
    } else {
        failed(info, "Could not write shader source in T:.\n");
    }
    endRequest(&request);
    return ok;
}

BOOL ogles2_nvidia_compile_linked(
    struct OGLES2Context* ctx, struct OGLES2Program* program, void** bundle, ULONG* size, char** info)
{
    *bundle = NULL;
    *size = 0;
    *info = NULL;

    if (!program->vs || !program->fs || !program->vs->source || !program->fs->source)
        return failed(info, "The NVIDIA graphics program needs vertex and fragment shader sources.\n");

    char compiler[1024];
    if (!findCompiler(compiler, sizeof(compiler)))
        return failed(info, "Install gm206glslc in LIBS: or beside the application.\n");

    struct CompilerRequest request;
    if (!beginRequest(&request))
        return failed(info, "Could not create the compiler work directory in T:.\n");

    BOOL ok = writeSource(request.path[VERTEX], program->vs->source) &&
        writeSource(request.path[FRAGMENT], program->fs->source) && writeBindings(request.path[BINDINGS], program);
    if (ok) {
        char command[sizeof(compiler) + 256];
        ogles2_format(command, sizeof(command), "%s ES%s %s %s %s %s", (ULONG)compiler, (ULONG)profile(ctx),
            (ULONG)request.path[VERTEX], (ULONG)request.path[FRAGMENT], (ULONG)request.path[BINDINGS],
            (ULONG)request.path[PROGRAM]);
        ok = invoke(command, request.path[LOG], info);
        if (ok) {
            *bundle = readFile(request.path[PROGRAM], size);
            ok = *bundle != NULL || failed(info, "Could not read the linked NVIDIA program.\n");
        }
    } else {
        failed(info, "Could not write program sources or attribute bindings in T:.\n");
    }
    endRequest(&request);
    return ok;
}
