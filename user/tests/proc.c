/*
 * proc: fork, exit, wait, execve, process groups and sessions.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

static char *self;

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

T(fork_exit_status)
{
    pid_t p = fork();
    CHECK(p >= 0);
    if (p == 0) _exit(42);
    int st;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 42);
    CHECK_ERR(waitpid(p, &st, 0), ECHILD);           /* already reaped */
}

T(fork_copies_memory)
{
    static int global = 1;
    int local = 2;
    char *heap = malloc(4096);
    strcpy(heap, "parent");
    pid_t p = fork();
    if (p == 0) {
        /* The child sees the parent's values, then changes its own copies. */
        int ok = global == 1 && local == 2 && !strcmp(heap, "parent");
        global = 10; local = 20; strcpy(heap, "child");
        _exit(ok ? 0 : 1);
    }
    int st;
    waitpid(p, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK_EQ(global, 1);
    CHECK_EQ(local, 2);
    CHECK_EQ(strcmp(heap, "parent"), 0);
    free(heap);
}

T(shared_mapping_is_shared)
{
    int *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(shared != MAP_FAILED);
    if (shared == MAP_FAILED) return;
    *shared = 0;
    pid_t p = fork();
    if (p == 0) { *shared = 1234; _exit(0); }
    waitpid(p, NULL, 0);
    CHECK_EQ(*shared, 1234);
    munmap(shared, 4096);
}

T(many_children)
{
    enum { N = 20 };
    pid_t kids[N];
    for (int i = 0; i < N; i++) {
        kids[i] = fork();
        if (kids[i] == 0) _exit(i);
        CHECK(kids[i] > 0);
    }
    int seen = 0;
    for (int i = 0; i < N; i++) {
        int st;
        pid_t r = wait(&st);
        CHECK(r > 0);
        for (int j = 0; j < N; j++)
            if (kids[j] == r) { CHECK_EQ(WEXITSTATUS(st), j); seen++; }
    }
    CHECK_EQ(seen, N);
    CHECK_ERR(wait(NULL), ECHILD);
}

T(wnohang_and_rusage)
{
    pid_t p = fork();
    if (p == 0) {
        volatile unsigned long x = 0;
        for (unsigned long i = 0; i < 30000000UL; i++) x += i;   /* burn CPU */
        _exit(0);
    }
    int st;
    CHECK_EQ(waitpid(p, &st, WNOHANG), 0);           /* still running */
    struct rusage ru;
    CHECK_EQ(wait4(p, &st, 0, &ru), p);
    CHECK(WIFEXITED(st));
    CHECK(ru.ru_utime.tv_sec > 0 || ru.ru_utime.tv_usec > 0);
}

T(getppid_and_orphans)
{
    pid_t me = getpid();
    pid_t p = fork();
    if (p == 0) {
        if (getppid() != me) _exit(1);
        pid_t g = fork();
        if (g == 0) {
            /* Wait for our parent to exit; init (utest) adopts us. */
            for (int i = 0; i < 200 && getppid() != 1; i++) msleep(5);
            _exit(0);
        }
        _exit(0);
    }
    int st;
    waitpid(p, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

T(killed_by_signal)
{
    pid_t p = fork();
    if (p == 0) { for (;;) pause(); }
    msleep(10);
    CHECK_EQ(kill(p, SIGTERM), 0);
    int st;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGTERM);

    p = fork();
    if (p == 0) { *(volatile int *)0 = 1; _exit(0); }   /* a null write */
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGSEGV);
}

T(stop_and_continue)
{
    pid_t p = fork();
    if (p == 0) { for (;;) pause(); }
    msleep(10);
    int st;
    CHECK_EQ(kill(p, SIGSTOP), 0);
    CHECK_EQ(waitpid(p, &st, WUNTRACED), p);
    CHECK(WIFSTOPPED(st));
    CHECK_EQ(WSTOPSIG(st), SIGSTOP);
    CHECK_EQ(kill(p, SIGCONT), 0);
    CHECK_EQ(waitpid(p, &st, WCONTINUED), p);
    CHECK(WIFCONTINUED(st));
    kill(p, SIGKILL);
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
}

T(vfork_shares_until_exec)
{
    volatile int marker = 0;
    pid_t p = vfork();
    if (p == 0) { marker = 7; _exit(3); }
    /* vfork returns only after the child exits, and memory was shared. */
    CHECK_EQ(marker, 7);
    int st;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK_EQ(WEXITSTATUS(st), 3);
}

T(execve_runs_program)
{
    pid_t p = fork();
    if (p == 0) {
        char *argv[] = { self, "child-exec", "둘째 인자", NULL };
        char *envp[] = { "DITTO_TEST=yes", NULL };
        execve(self, argv, envp);
        _exit(100);
    }
    int st;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 55);

    CHECK_ERR(execve("/no/such/file", (char *[]){ "x", NULL }, NULL), ENOENT);
    CHECK_ERR(execve("/tmp", (char *[]){ "x", NULL }, NULL), EACCES);
}

T(exec_closes_cloexec)
{
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    int keep = open("/dev/null", O_RDONLY);
    CHECK(fd >= 0 && keep >= 0);
    pid_t p = fork();
    if (p == 0) {
        char a[16], b[16];
        snprintf(a, sizeof a, "%d", fd);
        snprintf(b, sizeof b, "%d", keep);
        char *argv[] = { self, "child-fds", a, b, NULL };
        execve(self, argv, (char *[]){ NULL });
        _exit(100);
    }
    int st;
    waitpid(p, &st, 0);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
    close(fd); close(keep);
}

T(shebang_script)
{
    int fd = open("/tmp/script.sh", O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char line[256];
    int n = snprintf(line, sizeof line, "#!%s child-script\n", self);
    CHECK_EQ(write(fd, line, n), n);
    close(fd);
    pid_t p = fork();
    if (p == 0) {
        execve("/tmp/script.sh", (char *[]){ "script.sh", "arg1", NULL }, (char *[]){ NULL });
        _exit(100);
    }
    int st;
    waitpid(p, &st, 0);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

/* A Windows program runs without an execute bit (it goes to /bin/winrun,
 * which reads it like any file); anything else without one is EACCES. */
static int write_file(const char *path, const void *buf, size_t n, mode_t mode)
{
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) return -1;
    int ok = write(fd, buf, n) == (ssize_t)n;
    close(fd);
    return ok ? 0 : -1;
}

static int exec_status(const char *path, char *const argv[])
{
    pid_t p = fork();
    if (p == 0) {
        int null = open("/dev/null", O_WRONLY);
        dup2(null, 1);
        dup2(null, 2);
        execve(path, argv, (char *[]){ NULL });
        _exit(errno == EACCES ? 113 : errno == ENOEXEC ? 108 : 100);
    }
    int st;
    if (waitpid(p, &st, 0) != p || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

T(exec_windows_program_without_x)
{
    char pe[128] = "MZ";
    pe[0x3c] = 0x40;
    memcpy(pe + 0x40, "PE\0\0", 4);         /* a PE header with no machine: winrun says so, 127 */
    CHECK_EQ(write_file("/tmp/nox.exe", pe, sizeof pe, 0644), 0);
    CHECK_EQ(exec_status("/tmp/nox.exe", (char *[]){ "nox.exe", NULL }), 127);
    CHECK_ERR(access("/tmp/nox.exe", X_OK), EACCES);    /* access() still tells the truth */

    char mz[128] = "MZ not a Windows program";     /* "MZ" without "PE": not one */
    CHECK_EQ(write_file("/tmp/mz.bin", mz, sizeof mz, 0644), 0);
    CHECK_EQ(exec_status("/tmp/mz.bin", (char *[]){ "mz.bin", NULL }), 113);
    CHECK_EQ(chmod("/tmp/mz.bin", 0755), 0);
    CHECK_EQ(exec_status("/tmp/mz.bin", (char *[]){ "mz.bin", NULL }), 108);

    char sh[] = "#!/bin/sh\nexit 0\n";              /* a script without x stays refused */
    CHECK_EQ(write_file("/tmp/nox.sh", sh, sizeof sh - 1, 0644), 0);
    CHECK_EQ(exec_status("/tmp/nox.sh", (char *[]){ "nox.sh", NULL }), 113);

    /* a real one, if the image has it: the Windows build of the cave game */
    int in = open("/bin/dcave.exe", O_RDONLY);
    if (in >= 0) {
        struct stat st;
        CHECK_EQ(fstat(in, &st), 0);
        char *buf = malloc((size_t)st.st_size);
        CHECK(buf && read(in, buf, (size_t)st.st_size) == st.st_size);
        close(in);
        CHECK_EQ(write_file("/tmp/cave.exe", buf, (size_t)st.st_size, 0600), 0);
        free(buf);
        CHECK_EQ(exec_status("/tmp/cave.exe", (char *[]){ "cave.exe", "--bench", "1", NULL }), 0);
        unlink("/tmp/cave.exe");
    }
    unlink("/tmp/nox.exe");
    unlink("/tmp/mz.bin");
    unlink("/tmp/nox.sh");
}

T(groups_and_sessions)
{
    pid_t me = getpid();
    CHECK_EQ(getpgid(0), me);
    CHECK_ERR(setsid(), EPERM);                      /* a group leader can't */
    pid_t p = fork();
    if (p == 0) {
        pid_t s = setsid();
        int ok = s == getpid() && getsid(0) == s && getpgrp() == s;
        _exit(ok ? 0 : 1);
    }
    int st;
    waitpid(p, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);

    p = fork();
    if (p == 0) { for (;;) pause(); }
    CHECK_EQ(setpgid(p, p), 0);
    CHECK_EQ(getpgid(p), p);
    CHECK_EQ(kill(-p, SIGKILL), 0);                  /* signal the whole group */
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFSIGNALED(st));
}

/* A pipeline's second command joins the group of the first even when the
 * first has already exited: the group lives on while its leader is a
 * zombie (Linux does the same; shells depend on it). */
T(pgrp_outlives_its_leader_until_reaped)
{
    int st;
    pid_t a = fork();
    if (a == 0) _exit(0);
    CHECK_EQ(setpgid(a, a), 0);
    msleep(50);                                     /* a is now a zombie */
    pid_t b = fork();
    if (b == 0) { for (;;) pause(); }
    CHECK_EQ(setpgid(b, a), 0);
    CHECK_EQ(getpgid(b), a);
    CHECK_EQ(waitpid(a, &st, 0), a);
    /* with the leader reaped, b keeps the group alive and is waited by it */
    CHECK_EQ(kill(-a, SIGKILL), 0);
    CHECK_EQ(waitpid(-a, &st, 0), b);
    CHECK(WIFSIGNALED(st));
    /* now the group is gone */
    pid_t c = fork();
    if (c == 0) { for (;;) pause(); }
    CHECK_EQ(setpgid(c, a), -1);
    CHECK_EQ(errno, EPERM);
    kill(c, SIGKILL);
    waitpid(c, &st, 0);
}

/* Re-executed modes, entered through argv[1]. */
T(waitid_reports_state_changes)
{
    siginfo_t si;
    pid_t c = fork();
    if (c == 0) { for (;;) pause(); }
    /* Nothing yet: WNOHANG leaves si_pid 0. */
    memset(&si, 0xff, sizeof si);
    CHECK_EQ(waitid(P_PID, c, &si, WEXITED | WSTOPPED | WNOHANG), 0);
    CHECK_EQ(si.si_pid, 0);
    kill(c, SIGSTOP);
    CHECK_EQ(waitid(P_PID, c, &si, WSTOPPED), 0);
    CHECK_EQ(si.si_signo, SIGCHLD);
    CHECK_EQ(si.si_code, CLD_STOPPED);
    CHECK_EQ(si.si_status, SIGSTOP);
    CHECK_EQ(si.si_pid, c);
    kill(c, SIGCONT);
    CHECK_EQ(waitid(P_ALL, 0, &si, WCONTINUED), 0);
    CHECK_EQ(si.si_code, CLD_CONTINUED);
    kill(c, SIGTERM);
    /* WNOWAIT peeks: the child stays a zombie for the next wait. */
    CHECK_EQ(waitid(P_PID, c, &si, WEXITED | WNOWAIT), 0);
    CHECK_EQ(si.si_code, CLD_KILLED);
    CHECK_EQ(si.si_status, SIGTERM);
    CHECK_EQ(waitid(P_PGID, 0, &si, WEXITED), 0);
    CHECK_EQ(si.si_pid, c);
    CHECK_ERR(waitid(P_ALL, 0, &si, WEXITED), ECHILD);

    c = fork();
    if (c == 0) _exit(42);
    CHECK_EQ(waitid(P_PID, c, &si, WEXITED), 0);
    CHECK_EQ(si.si_code, CLD_EXITED);
    CHECK_EQ(si.si_status, 42);
    CHECK_ERR(waitid(P_ALL, 0, &si, WNOHANG), EINVAL);      /* no state asked for */
    CHECK_ERR(waitid(P_PID, 0, &si, WEXITED), EINVAL);
    CHECK_ERR(waitid(7, 0, &si, WEXITED), EINVAL);
}

static int child_mode(int argc, char **argv)
{
    if (!strcmp(argv[1], "child-exec")) {
        const char *e = getenv("DITTO_TEST");
        int ok = argc == 3 && !strcmp(argv[2], "둘째 인자") && e && !strcmp(e, "yes");
        return ok ? 55 : 1;
    }
    if (!strcmp(argv[1], "child-fds")) {
        int closed = atoi(argv[2]), kept = atoi(argv[3]);
        int ok = fcntl(closed, F_GETFD) == -1 && errno == EBADF && fcntl(kept, F_GETFD) == 0;
        return ok ? 0 : 1;
    }
    if (!strcmp(argv[1], "child-script")) {
        /* The kernel runs: self child-script /tmp/script.sh arg1 */
        int ok = argc == 4 && !strcmp(argv[2], "/tmp/script.sh") && !strcmp(argv[3], "arg1");
        return ok ? 0 : 1;
    }
    return 99;
}

int main(int argc, char **argv)
{
    self = argv[0];
    if (argc > 1) return child_mode(argc, argv);
    static const struct t_case cases[] = {
        TCASE(fork_exit_status), TCASE(fork_copies_memory), TCASE(shared_mapping_is_shared),
        TCASE(many_children), TCASE(wnohang_and_rusage), TCASE(getppid_and_orphans),
        TCASE(killed_by_signal), TCASE(stop_and_continue), TCASE(vfork_shares_until_exec),
        TCASE(execve_runs_program), TCASE(exec_closes_cloexec), TCASE(shebang_script), TCASE(exec_windows_program_without_x),
        TCASE(groups_and_sessions), TCASE(pgrp_outlives_its_leader_until_reaped),
        TCASE(waitid_reports_state_changes),
    };
    return t_run("proc", cases, sizeof cases / sizeof cases[0]);
}
