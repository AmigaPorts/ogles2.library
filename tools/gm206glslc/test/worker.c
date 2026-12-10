/* SPDX-License-Identifier: MIT */
/* m68k-amigaos-gcc -O2 -mcrt=nix20 worker.c -o WorkerTest -lamiga
 * Run WorkerTest on AmigaOS with gm206glslc installed in LIBS:. */
#include "../../../ogles2/gm206_compiler_port.h"

#include <dos/dostags.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#define COMPILER "LIBS:gm206glslc"

static const char *files[] = {"test.vert", "test.frag", "bad.frag", "bindings", "cli.nvgp",
    "worker.nvgp", "cli.log", "worker.log"};
enum { VERT, FRAG, BAD, BINDINGS, CLI_BUNDLE, BUNDLE, CLI_LOG, LOG, FILE_COUNT };

static int cli(const char *args, const char *log, BOOL async)
{
    char command[512];
    snprintf(command, sizeof(command), "%s %s", COMPILER, args);
    BPTR input = Open((STRPTR)"NIL:", MODE_OLDFILE);
    BPTR output = Open((STRPTR)log, MODE_NEWFILE);
    LONG result = -1;
    if (input && output) {
        struct TagItem tags[] = {{SYS_Input, input}, {SYS_Output, output}, {SYS_Asynch, async},
            {NP_StackSize, 4UL * 1024 * 1024}, {NP_WindowPtr, (ULONG)-1}, {TAG_DONE, 0}};
        result = SystemTagList((STRPTR)command, tags);
    }
    if (!async || result < 0) {
        if (input) Close(input);
        if (output) Close(output);
    }
    return result;
}

static BOOL expectCli(const char *args, const char *log, LONG expected)
{
    LONG result = cli(args, log, FALSE);
    if (result != expected) {
        printf("%s %s returned %ld, expected %ld\n", COMPILER, args, result, expected);
        return FALSE;
    }
    return TRUE;
}

static BOOL same(const char *left, const char *right, BOOL require_data)
{
    FILE *a = fopen(left, "rb");
    FILE *b = fopen(right, "rb");
    BOOL equal = FALSE;
    if (a && b) {
        int x, y;
        BOOL data = FALSE;
        do {
            x = fgetc(a);
            y = fgetc(b);
            if (x != EOF) data = TRUE;
        } while (x == y && x != EOF);
        equal = x == y && !ferror(a) && !ferror(b) && (data || !require_data);
    }
    if (b) fclose(b);
    if (a) fclose(a);
    return equal;
}

static LONG check(struct MsgPort *worker, struct MsgPort *reply, unsigned argc, const char **argv, const char *log)
{
    struct Gm206CompilerMessage r = {0};
    r.message.mn_Length = sizeof(r);
    r.message.mn_ReplyPort = reply;
    r.operation = GM206_COMPILE;
    r.argc = argc;
    r.log_path = log;
    memcpy(r.args, argv, argc * sizeof(*argv));
    PutMsg(worker, &r.message);
    WaitPort(reply);
    return GetMsg(reply) == &r.message ? r.result : -1;
}

static BOOL exercise(struct MsgPort *worker, struct MsgPort *reply, char paths[][80])
{
    const char *good[] = {COMPILER, "CHECK100", paths[VERT]};
    const char *bad[] = {COMPILER, "CHECK100", paths[BAD]};
    const char *link[] = {COMPILER, "ES100", paths[VERT], paths[FRAG], paths[BINDINGS], paths[BUNDLE]};

    for (unsigned i = 0; i < 3; ++i) {
        DeleteFile((STRPTR)paths[BUNDLE]);
        LONG valid = check(worker, reply, 3, good, paths[LOG]);
        LONG invalid = check(worker, reply, 3, bad, paths[LOG]);
        BOOL log_ok = same(paths[CLI_LOG], paths[LOG], TRUE);
        LONG linked = check(worker, reply, 6, link, paths[LOG]);
        BOOL bundle_ok = same(paths[CLI_BUNDLE], paths[BUNDLE], TRUE);
        if (valid != 0 || invalid != 10 || !log_ok || linked != 0 || !bundle_ok) {
            printf("Iteration %u: valid=%ld invalid=%ld log=%d link=%ld bundle=%d\n",
                i, valid, invalid, log_ok, linked, bundle_ok);
            return FALSE;
        }
    }
    return TRUE;
}

int main(void)
{
    static const char *sources[] = {
        "attribute vec4 p; void main(){gl_Position=p;}",
        "precision mediump float; void main(){gl_FragColor=vec4(0.5);}",
        "precision mediump float; void main(){gl_FragColor=missing;}", "0 p\n"};
    const unsigned long task = (unsigned long)FindTask(NULL);
    char directory[32], paths[FILE_COUNT][80], name[48], owner[56], args[384];
    snprintf(directory, sizeof(directory), "RAM:gm206-%08lx", task);
    snprintf(name, sizeof(name), "GM206.test.%08lx", task);
    snprintf(owner, sizeof(owner), "%s.client", name);
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        snprintf(paths[i], sizeof(paths[i]), "%s/%s", directory, files[i]);

    BPTR lock = CreateDir((STRPTR)directory);
    if (!lock) return 20;
    UnLock(lock);
    BOOL passed = FALSE;
    struct MsgPort *reply = CreateMsgPort();
    struct MsgPort *control = CreateMsgPort();
    if (!reply || !control) goto done;

    for (unsigned i = 0; i < sizeof(sources) / sizeof(*sources); ++i) {
        FILE *f = fopen(paths[i], "wb");
        if (!f) { printf("Failed to create %s\n",paths[i]); goto done; }
        BOOL ok = fputs(sources[i], f) >= 0;
        if (fclose(f) != 0 || !ok) { printf("Failed to write %s\n",paths[i]); goto done; }
    }
    if (!expectCli("SERVER?", "NIL:", 0)) goto done;
    snprintf(args, sizeof(args), "ES100 %s %s %s %s", paths[VERT], paths[FRAG], paths[BINDINGS], paths[CLI_BUNDLE]);
    if (!expectCli(args, "NIL:", 0)) goto done;
    /* Redirect the command's stdout. AmigaShell also prints its own summary
     * on a failing SystemTagList call when it owns the output handle. */
    snprintf(args, sizeof(args), "CHECK100 %s >%s", paths[BAD], paths[CLI_LOG]);
    if (!expectCli(args, "NIL:", 10)) goto done;

    snprintf(args, sizeof(args), "SERVER %s", name);
    if (!expectCli(args, "NIL:", 0) || FindPort((CONST_STRPTR)name)) goto done;
    control->mp_Node.ln_Name = owner;
    AddPort(control);
    struct MsgPort *worker = NULL;
    if (cli(args, "NIL:", TRUE) >= 0) {
        for (unsigned i = 0; i < 500 && !worker; ++i) {
            worker = FindPort((CONST_STRPTR)name);
            if (!worker) Delay(1);
        }
    }
    Forbid();
    RemPort(control);
    worker = FindPort((CONST_STRPTR)name);
    Permit();
    if (worker) {
        passed = exercise(worker, reply, paths);
        struct Gm206CompilerMessage quit = {0};
        quit.operation = GM206_QUIT;
        quit.message.mn_Length = sizeof(quit);
        quit.message.mn_ReplyPort = reply;
        PutMsg(worker, &quit.message);
        WaitPort(reply);
        if (GetMsg(reply) != &quit.message || quit.result || FindPort((CONST_STRPTR)name))
            passed = FALSE;
    }

done:
    if (control) DeleteMsgPort(control);
    if (reply) DeleteMsgPort(reply);
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        DeleteFile((STRPTR)paths[i]);
    DeleteFile((STRPTR)directory);
    puts(passed ? "Compiler worker passed" : "Compiler worker failed");
    return passed ? 0 : 20;
}
