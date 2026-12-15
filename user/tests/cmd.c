/*
 * cmd: Ditto's own commands (ditto-cmd), with nothing else on PATH.
 *
 * user/tests/sh/cmd.sh runs under dsh and checks each command: the
 * usual options, Korean messages and help, UTF-8 aware text handling
 * (cut -c, rev, wc -m keep Hangul whole) and the system commands.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <sys/stat.h>
#include <sys/wait.h>

static char *const env[] = { "PATH=/bin:/sbin", "HOME=/", "TERM=dumb", NULL };

T(every_command)
{
    if (access("/bin/ditto-cmd", X_OK) != 0) {
        printf("    (no /bin/ditto-cmd in this image: skipped)\n");
        return;
    }
    pid_t c = fork();
    if (c == 0) {
        char *argv[] = { "dsh", "/test/sh/cmd.sh", NULL };
        execve("/bin/dsh", argv, env);
        _exit(127);
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

T(one_binary_many_names)
{
    struct stat ls_st, cmd_st;
    CHECK_EQ(stat("/bin/ls", &ls_st), 0);
    CHECK_EQ(stat("/bin/ditto-cmd", &cmd_st), 0);
    CHECK_EQ(ls_st.st_ino, cmd_st.st_ino);
}

T_MAIN("cmd", TCASE(one_binary_many_names), TCASE(every_command))
