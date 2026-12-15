/*
 * utest: the user-space test runner.
 *
 * Runs as PID 1 in test boots (`make test`).  It forks and executes every
 * program in /test, in name order, gives each a time limit, and reports
 * PASS or FAIL from its exit status.  Its own exit status is the number of
 * failed programs, and the kernel turns PID 1's exit into QEMU's exit code,
 * so the host sees the result.
 *
 * Running tests this way exercises fork, execve, wait4, alarm and signal
 * delivery for every test, before the tests themselves start.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TIME_LIMIT 60   /* seconds per test program (QEMU without KVM is slow) */
#define MAX_TESTS 256

static int cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int run_one(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "/test/%s", name);
    printf("[ RUN  ] %s\n", name);
    double start = now();

    pid_t pid = fork();
    if (pid < 0) {
        printf("[ FAIL ] %s: fork: %s\n", name, strerror(errno));
        return 1;
    }
    if (pid == 0) {
        /* A new process group, so a test's kill(0, ...) stays inside it. */
        setpgid(0, 0);
        alarm(TIME_LIMIT);  /* survives execve; SIGALRM ends a hung test */
        char *argv[] = { path, NULL };
        char *envp[] = { "PATH=/bin:/sbin:/test", "HOME=/", "TERM=linux", NULL };
        execve(path, argv, envp);
        printf("    execve %s: %s\n", path, strerror(errno));
        _exit(127);
    }

    int status;
    pid_t r;
    while ((r = waitpid(pid, &status, 0)) < 0 && errno == EINTR) { }
    double secs = now() - start;
    if (r != pid) {
        printf("[ FAIL ] %s: waitpid returned %d: %s\n", name, r, strerror(errno));
        return 1;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        printf("[ PASS ] %s (%.2f s)\n", name, secs);
        return 0;
    }
    if (WIFEXITED(status))
        printf("[ FAIL ] %s: %d failed case(s) (%.2f s)\n", name, WEXITSTATUS(status), secs);
    else if (WIFSIGNALED(status))
        printf("[ FAIL ] %s: killed by signal %d%s (%.2f s)\n", name, WTERMSIG(status),
               WTERMSIG(status) == SIGALRM ? ", time limit" : "", secs);
    else
        printf("[ FAIL ] %s: status 0x%x\n", name, status);
    return 1;
}

/* Reap orphans that tests leave behind; PID 1 inherits them. */
static void reap_orphans(void)
{
    while (waitpid(-1, NULL, WNOHANG) > 0) { }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("utest: Ditto 사용자 공간 시험을 시작합니다\n");

    char *names[MAX_TESTS];
    int n = 0;
    if (argc > 1) {
        for (int i = 1; i < argc && n < MAX_TESTS; i++) names[n++] = argv[i];
    } else {
        DIR *d = opendir("/test");
        if (!d) {
            printf("utest: cannot open /test: %s\n", strerror(errno));
            return 1;
        }
        struct dirent *e;
        while ((e = readdir(d)) && n < MAX_TESTS) {
            if (e->d_name[0] == '.') continue;
            /* Only programs: /test also holds data, such as the shell
             * scripts in /test/sh that the busybox test runs. */
            char path[300];
            struct stat st;
            snprintf(path, sizeof path, "/test/%s", e->d_name);
            if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || !(st.st_mode & 0111))
                continue;
            names[n++] = strdup(e->d_name);
        }
        closedir(d);
        qsort(names, n, sizeof names[0], cmp);
    }

    int failed = 0;
    double start = now();
    for (int i = 0; i < n; i++) {
        failed += run_one(names[i]);
        reap_orphans();
    }
    printf("utest: %d개 중 %d개 통과, %d개 실패 (%.2f s)\n", n, n - failed, failed, now() - start);
    return failed > 125 ? 125 : failed;
}
