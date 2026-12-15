/*
 * han: compile a hanlang program and run it, in one step.
 *
 *     han 프로그램.han [인자 ...]
 *
 * hanc (found next to han, then on PATH) compiles the program into a
 * temporary directory; the program then runs with the given arguments,
 * and han exits with its status.  This is hanlang's own `han` script,
 * in C, because Ditto's shell is not bash.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static char tmpdir[64];
static char prog[128];

static void cleanup(void)
{
    if (prog[0]) unlink(prog);
    if (tmpdir[0]) rmdir(tmpdir);
}

static const char *find_hanc(void)
{
    static char buf[PATH_MAX + 16];
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = 0;
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = 0;
            snprintf(buf, sizeof buf, "%s/hanc", self);
            if (access(buf, X_OK) == 0) return buf;
        }
    }
    return "hanc";      /* execvp looks on PATH */
}

static int wait_for(pid_t pid)
{
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return 127;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int main(int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
        fprintf(argc < 2 ? stderr : stdout, "사용법: han 파일.han [인자 ...]\n"
                "한랭 프로그램을 컴파일하고 바로 실행합니다.\n");
        return argc < 2 ? 1 : 0;
    }
    const char *tmp = getenv("TMPDIR");
    snprintf(tmpdir, sizeof tmpdir, "%.40s/han-XXXXXX", tmp && *tmp && strlen(tmp) < 40 ? tmp : "/tmp");
    if (!mkdtemp(tmpdir)) {
        fprintf(stderr, "han: 임시 폴더를 만들 수 없음: %s\n", strerror(errno));
        return 1;
    }
    atexit(cleanup);
    snprintf(prog, sizeof prog, "%s/prog", tmpdir);

    const char *hanc = find_hanc();
    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = { (char *)hanc, argv[1], "-o", prog, NULL };
        execvp(hanc, args);
        fprintf(stderr, "han: hanc 를 실행할 수 없음: %s\n", strerror(errno));
        _exit(127);
    }
    if (pid < 0 || wait_for(pid) != 0) return 1;

    pid = fork();
    if (pid == 0) {
        argv[1] = prog;
        execv(prog, argv + 1);
        fprintf(stderr, "han: %s: %s\n", prog, strerror(errno));
        _exit(127);
    }
    return pid < 0 ? 1 : wait_for(pid);
}
