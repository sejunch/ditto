/*
 * init.c: Ditto's PID 1.
 *
 *   1. names the machine from /etc/hostname
 *   2. shows the banner and /etc/motd
 *   3. runs /etc/rc, if there is one, and waits for it
 *   4. starts /bin/login on the console in a session of its own (the
 *      auto-login user's shell, or a name and password), and starts a
 *      new one whenever it ends
 *   5. collects every orphan that ends (they all become init's children)
 *   6. on SIGTERM or SIGINT reboots, on SIGUSR2 powers off, on SIGUSR1
 *      halts: it asks every process to end (SIGTERM), waits a little,
 *      ends the rest (SIGKILL), writes the disks out and calls reboot()
 *
 * The reboot, poweroff and halt commands send those signals; so does a
 * plain "kill -TERM 1".  Signals are blocked except inside sigsuspend(),
 * so none can slip in between checking the flags and going to sleep.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../lib/ko.h"

#define TR(ko, en) (lang_is_korean() ? (ko) : (en))

static const char *console = "/dev/console";

static volatile sig_atomic_t want;     /* 0, or RB_AUTOBOOT / RB_POWER_OFF / RB_HALT_SYSTEM */
static volatile sig_atomic_t got_child;

static void on_signal(int sig)
{
    if (sig == SIGCHLD) {
        got_child = 1;
        return;
    }
    if (want) return;           /* the first request wins */
    if (sig == SIGUSR2) want = (int)RB_POWER_OFF;
    else if (sig == SIGUSR1) want = (int)RB_HALT_SYSTEM;
    else want = (int)RB_AUTOBOOT;
}

/* Messages go straight to the console: init has no terminal of its own. */
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof buf) n = sizeof buf - 1;
    int fd = open(console, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) fd = 2;
    write(fd, buf, (size_t)n);
    if (fd != 2) close(fd);
}

static void cat_to_console(const char *path)
{
    int in = open(path, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    int out = open(console, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    char buf[1024];
    ssize_t n;
    while (out >= 0 && (n = read(in, buf, sizeof buf)) > 0) write(out, buf, (size_t)n);
    close(in);
    if (out >= 0) close(out);
}

static void set_hostname(void)
{
    char name[65] = "ditto";
    int fd = open("/etc/hostname", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, name, sizeof name - 1);
        close(fd);
        if (n > 0) {
            name[n] = 0;
            name[strcspn(name, " \t\r\n")] = 0;
        }
        if (!name[0]) strcpy(name, "ditto");
    }
    if (sethostname(name, strlen(name)) < 0) say("init: sethostname: %s\n", ko_strerror(errno));
}

static void banner(void)
{
    say("\n\033[1mDitto OS\033[0m — %s\n\n", TR("모든 실행을 다시 돌릴 수 있는 운영체제", "an OS where every run can be replayed"));
    cat_to_console("/etc/motd");
}

/* Children get the default signal handling and an empty mask back. */
static void child_reset(void)
{
    struct sigaction sa = { .sa_handler = SIG_DFL };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

/* Become a session leader with the console as controlling terminal. */
static void take_console(void)
{
    setsid();
    int fd = open(console, O_RDWR);
    if (fd < 0) _exit(1);
    ioctl(fd, TIOCSCTTY, 0);
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2) close(fd);
}

/* Run /etc/rc and wait for it (orphans it leaves are reaped later). */
static void run_rc(void)
{
    struct stat st;
    if (stat("/etc/rc", &st) < 0) return;
    pid_t pid = fork();
    if (pid == 0) {
        child_reset();
        take_console();
        execl("/bin/sh", "sh", "/etc/rc", (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return;
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status))
        say(TR("init: /etc/rc가 실패했습니다 (%d)\n", "init: /etc/rc failed (%d)\n"),
            WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
}

static pid_t start_shell(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        say("init: fork: %s\n", ko_strerror(errno));
        return -1;
    }
    if (pid > 0) return pid;
    child_reset();
    take_console();
    /* the user's terminal job control: the shell is in the foreground */
    tcsetpgrp(0, getpid());
    setenv("HOME", "/root", 1);
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    setenv("SHELL", "/bin/sh", 1);
    if (chdir("/root") < 0 && chdir("/") < 0) _exit(1);
    char cwd[256];
    setenv("PWD", getcwd(cwd, sizeof cwd) ? cwd : "/", 1);
    /* login starts the session Settings asks for: the auto-login user
     * (root at first) or a name and password; else root's shell here.
     * A leading '-' makes it a login shell: /etc/profile, ~/.profile. */
    if (access("/bin/login", X_OK) == 0) execl("/bin/login", "login", (char *)NULL);
    execl("/bin/sh", "-sh", (char *)NULL);
    say("init: /bin/sh: %s\n", ko_strerror(errno));
    _exit(127);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Reap everything that has ended; returns true if the shell was among them. */
static bool reap(pid_t shell)
{
    bool shell_gone = false;
    int status;
    pid_t p;
    while ((p = waitpid(-1, &status, WNOHANG)) > 0)
        if (p == shell) shell_gone = true;
    return shell_gone;
}

static __attribute__((noreturn)) void shut_down(int how, sigset_t *wait_mask)
{
    const char *what = how == (int)RB_POWER_OFF ? TR("전원을 끕니다", "Powering off")
                       : how == (int)RB_HALT_SYSTEM ? TR("시스템을 멈춥니다", "Halting")
                                                    : TR("다시 시작합니다", "Rebooting");
    say("\ninit: %s...\n", what);
    /* everyone but us: SIGTERM, up to three seconds, then SIGKILL */
    kill(-1, SIGCONT);
    kill(-1, SIGTERM);
    double deadline = now() + 3;
    for (;;) {
        reap(0);
        if (kill(-1, 0) < 0 && errno == ESRCH) break;
        if (now() > deadline) {
            say(TR("init: 끝나지 않은 프로그램을 강제로 끝냅니다\n", "init: killing what is left\n"));
            kill(-1, SIGKILL);
            /* SIGKILL can't be refused; give the kernel a moment */
            double hard = now() + 2;
            while (now() < hard) {
                reap(0);
                if (kill(-1, 0) < 0 && errno == ESRCH) break;
                struct timespec ts = { 0, 20 * 1000 * 1000 };
                nanosleep(&ts, NULL);
            }
            break;
        }
        struct timespec ts = { 0, 20 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    (void)wait_mask;
    sync();
    reboot(how);
    say("init: reboot: %s\n", ko_strerror(errno));
    for (;;) pause();
}

int main(int argc, char **argv)
{
    (void)argc;
    if (getpid() != 1) {
        /* "init 0" and "init 6" as on other systems */
        int sig = 0;
        if (argv[1] && (strcmp(argv[1], "0") == 0)) sig = SIGUSR2;
        else if (argv[1] && strcmp(argv[1], "6") == 0) sig = SIGTERM;
        if (!sig) {
            fprintf(stderr, TR("init: PID 1로만 실행됩니다 (끄기: init 0, 다시 시작: init 6)\n",
                               "init: must be PID 1 (power off: init 0, reboot: init 6)\n"));
            return 1;
        }
        if (kill(1, sig) < 0) {
            fprintf(stderr, "init: %s\n", ko_strerror(errno));
            return 1;
        }
        return 0;
    }

    /* Signals arrive only inside sigsuspend. */
    sigset_t block, wait_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGUSR1);
    sigaddset(&block, SIGUSR2);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &wait_mask);
    struct sigaction sa = { .sa_handler = on_signal };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGHUP, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);

    umask(022);
    setenv("PATH", "/bin:/sbin:/usr/bin", 1);
    mkdir("/root", 0700);
    set_hostname();
    banner();
    run_rc();

    pid_t shell = -1;
    double started = 0;
    int quick_exits = 0;
    for (;;) {
        if (want) shut_down(want, &wait_mask);
        if (shell < 0) {
            /* a shell that dies at once, again and again, is paused on */
            if (started && now() - started < 2) {
                if (++quick_exits >= 5) {
                    say(TR("init: 셸이 계속 바로 끝납니다. 10초 뒤에 다시 시작합니다\n",
                           "init: the shell keeps exiting at once; retrying in 10 seconds\n"));
                    sigprocmask(SIG_SETMASK, &wait_mask, NULL);
                    sleep(10);
                    sigprocmask(SIG_BLOCK, &block, NULL);
                    quick_exits = 0;
                    if (want) continue;
                }
            } else {
                quick_exits = 0;
            }
            started = now();
            shell = start_shell();
        }
        got_child = 0;
        if (reap(shell)) {
            shell = -1;
            continue;
        }
        sigsuspend(&wait_mask);
    }
}
