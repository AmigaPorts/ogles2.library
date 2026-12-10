/* SPDX-License-Identifier: MIT */
#include "ogles2_internal.h"
#include "gm206_compiler_port.h"
#include <dos/dos.h>
#include <dos/dostags.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>
#include <nvidia/program.h>

enum CompilerFile { VERTEX, FRAGMENT, COMPUTE, BINDINGS, PROGRAM, LOG, FILE_COUNT };

struct CompilerRequest {
    char directory[32];
    char path[FILE_COUNT][48];
};

struct CompilerIdentity
{
    ULONG key, bytes, days, minutes, ticks;
    BOOL valid;
};

/* Resolve PROGDIR: in the application process. A shell started by System()
 * has its own program directory. Quote the AmigaShell metacharacters in a
 * volume or directory name before building its argument list. */
static BOOL findCompiler(char* command, unsigned capacity, struct CompilerIdentity* identity)
{
    identity->valid = FALSE;
    static const char* const candidates[] = {
        "LIBS:gm206glslc", "C:gm206glslc", "PROGDIR:libs/gm206glslc", "PROGDIR:gm206glslc"};
    for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        BPTR lock = Lock((STRPTR)candidates[i], ACCESS_READ);
        if (!lock)
            continue;
        char path[512];
        BOOL ok = NameFromLock(lock, (STRPTR)path, sizeof(path));
        struct FileInfoBlock* file = AllocDosObject(DOS_FIB, NULL);
        if (ok && file && Examine(lock, file) && file->fib_DirEntryType < 0) {
            identity->key = file->fib_DiskKey;
            identity->bytes = file->fib_Size;
            identity->days = file->fib_Date.ds_Days;
            identity->minutes = file->fib_Date.ds_Minute;
            identity->ticks = file->fib_Date.ds_Tick;
            identity->valid = TRUE;
        }
        if (file) {
            FreeDosObject(DOS_FIB, file);
        }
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

/* With an asynchronous System(), DOS owns the two handles after launch. */
static LONG runCommand(const char* command, const char* output_path, BOOL asynchronous)
{
    BPTR input = Open((STRPTR)"NIL:", MODE_OLDFILE);
    BPTR output = Open((STRPTR)output_path, MODE_NEWFILE);
    LONG status = -1;

    if (input && output) {
        struct TagItem tags[] = {{SYS_Input, input}, {SYS_Output, output}, {SYS_Asynch, asynchronous},
            {NP_StackSize, 4UL * 1024 * 1024}, {NP_WindowPtr, (ULONG)-1}, {TAG_DONE, 0}};
        status = SystemTagList((STRPTR)command, tags);
    }
    if (!asynchronous || status == -1) {
        if (input)
            Close(input);
        if (output)
            Close(output);
    }
    return status;
}

struct NvidiaCompilerWorker
{
    struct CompilerIdentity identity;
    struct Gm206CompilerMessage* quit;
    char name[48];
    BOOL running;
    char compiler[];
};

static BOOL sendMessage(const char* name, struct Gm206CompilerMessage* job)
{
    Forbid();
    struct MsgPort* port = FindPort((STRPTR)name);
    if (port)
        PutMsg(port, &job->message);
    Permit();
    return port != NULL;
}

void ogles2_nvidia_compiler_stop(struct OGLES2Share* share)
{
    struct NvidiaCompilerWorker* worker = share->nvidia_worker;
    if (!worker)
        return;

    if (worker->quit && (!worker->running || !sendMessage(worker->name, worker->quit)))
        FreeVec(worker->quit);
    FreeVec(worker);
    share->nvidia_worker = NULL;
}

static BOOL startWorker(struct NvidiaCompilerWorker* worker)
{
    char command[1100];
    ogles2_format(command, sizeof(command), "%s SERVER?", (ULONG)worker->compiler);
    if (runCommand(command, "NIL:", FALSE) != 0)
        return FALSE;

    struct MsgPort* rendezvous = CreateMsgPort();
    if (!rendezvous)
        return FALSE;

    /* Reserve the one-way shutdown message before the process can start. */
    worker->quit = AllocVec(sizeof(*worker->quit), MEMF_PUBLIC | MEMF_CLEAR);
    if (!worker->quit) {
        DeleteMsgPort(rendezvous);
        return FALSE;
    }
    worker->quit->message.mn_Node.ln_Type = NT_MESSAGE;
    worker->quit->message.mn_Length = sizeof(*worker->quit);
    worker->quit->operation = GM206_QUIT;

    static ULONG sequence;
    char name[sizeof(worker->name) + sizeof(".client")];
    Forbid();
    do {
        ogles2_format(worker->name, sizeof(worker->name), "OGLES2.GM206.%08lx.%08lx",
            (ULONG)worker, sequence++);
        ogles2_format(name, sizeof(name), "%s.client", (ULONG)worker->name);
    } while (FindPort((STRPTR)name) || FindPort((STRPTR)worker->name));
    rendezvous->mp_Node.ln_Name = (STRPTR)name;
    AddPort(rendezvous);
    Permit();

    ogles2_format(command, sizeof(command), "%s SERVER %s", (ULONG)worker->compiler, (ULONG)worker->name);
    if (runCommand(command, "NIL:", TRUE) != -1) {
        for (unsigned ticks = 0; ticks < 60 * 50; ticks += 2) {
            Forbid();
            BOOL ready = FindPort((STRPTR)worker->name) != NULL;
            Permit();
            if (ready)
                break;
            Delay(2);
        }
    }

    /* A late child checks for this rendezvous before publishing its port. */
    Forbid();
    BOOL ready = FindPort((STRPTR)worker->name) != NULL;
    RemPort(rendezvous);
    Permit();
    DeleteMsgPort(rendezvous);
    return ready;
}

static struct NvidiaCompilerWorker* getWorker(struct OGLES2Share* share, const char* compiler,
    const struct CompilerIdentity* identity)
{
    struct NvidiaCompilerWorker* worker = share->nvidia_worker;
    if (!identity->valid) {
        ogles2_nvidia_compiler_stop(share);
        return NULL;
    }

    if (worker && (strncmp(worker->compiler, compiler, strlen(compiler) + 1) || worker->identity.key != identity->key ||
        worker->identity.bytes != identity->bytes || worker->identity.days != identity->days ||
        worker->identity.minutes != identity->minutes || worker->identity.ticks != identity->ticks)) {
        ogles2_nvidia_compiler_stop(share);
        worker = NULL;
    }
    if (!worker) {
        worker = AllocVec(sizeof(*worker) + strlen(compiler) + 1, MEMF_ANY | MEMF_CLEAR);
        if (!worker)
            return NULL;
        worker->identity = *identity;
        strcpy(worker->compiler, compiler);
        share->nvidia_worker = worker;
        worker->running = startWorker(worker);
    }
    return worker->running ? worker : NULL;
}

/* The worker has its own AmigaDOS process. Resolve the caller's T: assign
 * while its private request directory exists. A reply releases all paths. */
static BOOL runWorker(struct NvidiaCompilerWorker* worker, const struct CompilerRequest* request,
    unsigned argc, const char* const args[], LONG* status)
{
    char directory[512];
    BPTR lock = Lock((STRPTR)request->directory, ACCESS_READ);
    if (!lock)
        return FALSE;
    BOOL resolved = NameFromLock(lock, (STRPTR)directory, sizeof(directory));
    UnLock(lock);
    if (!resolved)
        return FALSE;

    ULONG stride = strlen(directory) + sizeof(request->path[0]) + 1;
    char* paths = AllocVec((argc - 1) * stride, MEMF_PUBLIC);
    if (!paths)
        return FALSE;
    struct MsgPort* reply = CreateMsgPort();
    BOOL sent = FALSE;
    if (reply) {
        struct Gm206CompilerMessage job = {0};
        job.message.mn_Node.ln_Type = NT_MESSAGE;
        job.message.mn_Length = sizeof(job);
        job.message.mn_ReplyPort = reply;
        job.operation = GM206_COMPILE;
        job.argc = argc;
        job.args[0] = "gm206glslc";
        job.args[1] = args[1];
        for (unsigned i = 2; i <= argc; ++i) {
            char* path = paths + (i - 2) * stride;
            const char* relative = i == argc ? request->path[LOG] : args[i];
            strcpy(path, directory);
            AddPart((STRPTR)path, FilePart((STRPTR)relative), stride);
            if (i == argc)
                job.log_path = path;
            else
                job.args[i] = path;
        }

        sent = sendMessage(worker->name, &job);
        if (sent) {
            WaitPort(reply);
            GetMsg(reply);
            *status = job.result;
        }
        DeleteMsgPort(reply);
    }
    FreeVec(paths);
    return sent;
}

static BOOL invoke(struct OGLES2Share* share, const struct CompilerIdentity* identity,
    struct CompilerRequest* request, unsigned argc, const char* const args[], char** info)
{
    LONG status;
    struct NvidiaCompilerWorker* worker = getWorker(share, args[0], identity);
    if (!worker || !runWorker(worker, request, argc, args, &status)) {
        /* args[0] is shell-quoted. Remaining arguments are generated ASCII
         * mode and T: filenames under our control. */
        char command[1024 + 256];
        unsigned used = 0;
        for (unsigned i = 0; i < argc; ++i)
            used += ogles2_format(command + used, sizeof(command) - used, "%s%s", (ULONG)(i ? " " : ""), (ULONG)args[i]);
        status = runCommand(command, request->path[LOG], FALSE);
    }
    ULONG size;
    *info = readFile(request->path[LOG], &size);
    return status == 0 || failed(info, "gm206glslc could not compile the shader.\n");
}

static const char* profile(const struct OGLES2Context* ctx)
{
    (void)ctx;
    return "100";
}

/* Re-resolve the compiler for every request, including hits. Normal replacement
 * or an assign/path change produces a different key. Sources and bindings are
 * retained verbatim: the digest is only a lookup accelerator, not identity. */
static void* requestKey(const struct CompilerIdentity* identity, const char* compiler,
    const char* language, ULONG kind, const char* first, const char* second,
    const struct OGLES2Program* program, ULONG* bytes)
{
    if (!identity->valid) {
        return NULL;
    }

    const char* text[] = {compiler, language, first, second ? second : ""};
    ULONG header[] = {identity->key, identity->bytes, identity->days, identity->minutes, identity->ticks,
        kind, program ? program->nbindings : 0};
    ULONG lengths[4];
    ULONG total = sizeof(header);
    for (unsigned i = 0; i < 4; ++i) {
        ULONG length = strlen(text[i]);
        if (length >= NVIDIA_COMPILE_CACHE_BYTES - total) {
            return NULL;
        }
        lengths[i] = length + 1;
        total += lengths[i];
    }
    if (program) {
        for (unsigned i = 0; i < program->nbindings; ++i) {
            ULONG length = sizeof(program->bind_index[i]) + strlen(program->bind_name[i]) + 1;
            if (length > NVIDIA_COMPILE_CACHE_BYTES - total) {
                return NULL;
            }
            total += length;
        }
    }

    UBYTE* key = AllocVec(total, MEMF_ANY);
    if (!key) {
        return NULL;
    }
    memcpy(key, header, sizeof(header));
    UBYTE* out = key + sizeof(header);
    for (unsigned i = 0; i < 4; ++i) {
        memcpy(out, text[i], lengths[i]);
        out += lengths[i];
    }
    if (program) {
        for (unsigned i = 0; i < program->nbindings; ++i) {
            ULONG length = strlen(program->bind_name[i]) + 1;
            memcpy(out, &program->bind_index[i], sizeof(program->bind_index[i]));
            out += sizeof(program->bind_index[i]);
            memcpy(out, program->bind_name[i], length);
            out += length;
        }
    }
    *bytes = total;
    return key;
}

BOOL ogles2_nvidia_compile_shader(struct OGLES2Context* ctx, const struct OGLES2Shader* shader, char** info)
{
    *info = NULL;
    char compiler[1024];
    struct CompilerIdentity identity;
    if (!findCompiler(compiler, sizeof(compiler), &identity))
        return failed(info, "Install gm206glslc in LIBS: or beside the application.\n");

    ULONG key_bytes = 0, unused_bytes = 0;
    void* unused = NULL;
    void* key = requestKey(&identity, compiler, profile(ctx), shader->type,
        shader->source, NULL, NULL, &key_bytes);
    if (key && nvidiaCompileCacheGet(&ctx->share->nvidia_cache, key, key_bytes,
            &unused, &unused_bytes, info)) {
        FreeVec(key);
        return TRUE;
    }

    struct CompilerRequest request;
    if (!beginRequest(&request)) {
        if (key) {
            FreeVec(key);
        }
        return failed(info, "Could not create the compiler work directory in T:.\n");
    }

    const char* source = request.path[shader->type == GL_VERTEX_SHADER ? VERTEX
            : shader->type == GL_FRAGMENT_SHADER                       ? FRAGMENT
                                                                       : COMPUTE];
    BOOL ok = writeSource(source, shader->source);
    if (ok) {
        char mode[12];
        ogles2_format(mode, sizeof(mode), "CHECK%s", (ULONG)profile(ctx));
        const char* args[] = {compiler, mode, source};
        ok = invoke(ctx->share, &identity, &request, 3, args, info);
    } else {
        failed(info, "Could not write shader source in T:.\n");
    }
    endRequest(&request);
    if (key) {
        if (ok) {
            nvidiaCompileCachePut(&ctx->share->nvidia_cache, key, key_bytes, NULL, 0, *info);
        }
        FreeVec(key);
    }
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
    struct CompilerIdentity identity;
    if (!findCompiler(compiler, sizeof(compiler), &identity))
        return failed(info, "Install gm206glslc in LIBS: or beside the application.\n");

    ULONG key_bytes = 0;
    void* key = requestKey(&identity, compiler, profile(ctx), 0,
        program->vs->source, program->fs->source, program, &key_bytes);
    if (key && nvidiaCompileCacheGet(&ctx->share->nvidia_cache, key, key_bytes, bundle, size, info)) {
        FreeVec(key);
        return TRUE;
    }

    struct CompilerRequest request;
    if (!beginRequest(&request)) {
        if (key) {
            FreeVec(key);
        }
        return failed(info, "Could not create the compiler work directory in T:.\n");
    }

    BOOL ok = writeSource(request.path[VERTEX], program->vs->source) &&
        writeSource(request.path[FRAGMENT], program->fs->source) && writeBindings(request.path[BINDINGS], program);
    if (ok) {
        char mode[12];
        ogles2_format(mode, sizeof(mode), "ES%s", (ULONG)profile(ctx));
        const char* args[] = {compiler, mode, request.path[VERTEX], request.path[FRAGMENT],
            request.path[BINDINGS], request.path[PROGRAM]};
        ok = invoke(ctx->share, &identity, &request, 6, args, info);
        if (ok) {
            *bundle = readFile(request.path[PROGRAM], size);
            ok = *bundle != NULL || failed(info, "Could not read the linked NVIDIA program.\n");
        }
    } else {
        failed(info, "Could not write program sources or attribute bindings in T:.\n");
    }
    endRequest(&request);
    if (key) {
        struct NvidiaProgram decoded;
        if (ok && readNvidiaProgram(*bundle, *size, &decoded)) {
            nvidiaCompileCachePut(&ctx->share->nvidia_cache, key, key_bytes, *bundle, *size, *info);
        }
        FreeVec(key);
    }
    return ok;
}
