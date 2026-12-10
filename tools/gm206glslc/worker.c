/* SPDX-License-Identifier: MIT */
#include "../../ogles2/gm206_compiler_port.h"

#include <proto/exec.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int gm206CompileJob(int argc, char **argv);

static LONG compileRequest(const struct Gm206CompilerMessage *request)
{
    if (!request->message.mn_ReplyPort || !request->log_path ||
        (request->argc != 3 && request->argc != 6)) {
        return 20;
    }

    char *args[7] = {0};
    for (unsigned i = 0; i < request->argc; ++i) {
        if (!request->args[i]) {
            return 20;
        }
        args[i] = (char *)request->args[i];
    }

    FILE *log = fopen(request->log_path, "w");
    if (!log) {
        return 20;
    }

    LONG result = 20;
    int out = fileno(stdout);
    int saved = dup(out);
    if (saved >= 0) {
        if (fflush(stdout) == 0 && dup2(fileno(log), out) >= 0) {
            clearerr(stdout);
            result = gm206CompileJob((int)request->argc, args);
            if (fflush(stdout) != 0 || ferror(stdout)) {
                result = 20;
            }
            if (dup2(saved, out) < 0) {
                result = 20;
            }
            clearerr(stdout);
        }
        close(saved);
    }
    if (fclose(log) != 0) {
        result = 20;
    }
    return result;
}

static void finish(struct Gm206CompilerMessage *request, LONG result)
{
    if (request->message.mn_Length >= offsetof(struct Gm206CompilerMessage, result) + sizeof(request->result)) {
        request->result = result;
    }
    if (!request->message.mn_ReplyPort && request->message.mn_Length == sizeof(*request) &&
        request->operation == GM206_QUIT) {
        FreeVec(request);
        return;
    }
    if (request->message.mn_ReplyPort) {
        ReplyMsg(&request->message);
    }
}

static int serve(const char *name)
{
    if (!*name) {
        return 20;
    }
    char *client = malloc(strlen(name) + sizeof(".client"));
    if (!client) {
        return 20;
    }
    strcpy(client, name);
    strcat(client, ".client");

    struct MsgPort *port = CreateMsgPort();
    if (!port) {
        free(client);
        return 20;
    }
    port->mp_Node.ln_Name = (char *)name;
    Forbid();
    BOOL start = FindPort((CONST_STRPTR)client) && !FindPort((CONST_STRPTR)name);
    if (start) {
        AddPort(port);
    }
    Permit();
    free(client);

    if (start) {
        BOOL quit = FALSE;
        while (!quit) {
            WaitPort(port);
            struct Gm206CompilerMessage *request;
            while (!quit && (request = (struct Gm206CompilerMessage *)GetMsg(port))) {
                LONG result = 20;
                if (request->message.mn_Length == sizeof(*request)) {
                    if (request->operation == GM206_COMPILE) {
                        result = compileRequest(request);
                    } else if (request->operation == GM206_QUIT && request->argc == 0) {
                        Forbid();
                        RemPort(port);
                        Permit();
                        result = 0;
                        quit = TRUE;
                    }
                }
                finish(request, result);
            }
        }

        struct Gm206CompilerMessage *pending;
        while ((pending = (struct Gm206CompilerMessage *)GetMsg(port))) {
            finish(pending, 20);
        }
    }
    DeleteMsgPort(port);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "SERVER?")) {
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "SERVER")) {
        return serve(argv[2]);
    }
    return gm206CompileJob(argc, argv);
}
