/*
 * busybox: Linux's own BusyBox binary, unmodified, on Ditto.
 *
 * The test image carries the build host's statically linked busybox
 * (Ubuntu's busybox-static, built against glibc for Linux) with a link
 * for every applet in /bin.  These cases run the shell scripts in
 * /test/sh, which check the shell language, the text and file tools and
 * process control, and then drive an interactive shell on a pty the way
 * a person would: background jobs, ^Z, fg, bg and ^C.
 *
 * When the image has no busybox (the host had none), every case passes
 * with a note: the rest of the suite does not depend on it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>

static char *const shell_env[] = { "PATH=/bin:/sbin", "HOME=/", "TERM=dumb", "PS1=$ ", NULL };

static bool have_busybox(void)
{
    if (access("/bin/busybox", X_OK) == 0) return true;
    static bool said;
    if (!said) printf("    (no /bin/busybox in this image: skipped)\n");
    said = true;
    return false;
}

static int run_script(const char *name)
{
    char path[64];
    snprintf(path, sizeof path, "/test/sh/%s", name);
    pid_t c = fork();
    if (c == 0) {
        char *argv[] = { "sh", path, NULL };
        execve("/bin/sh", argv, shell_env);
        _exit(127);
    }
    int st;
    if (waitpid(c, &st, 0) != c) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

T(shell_language)       { if (have_busybox()) CHECK_EQ(run_script("lang.sh"), 0); }
T(text_and_file_tools)  { if (have_busybox()) CHECK_EQ(run_script("tools.sh"), 0); }
T(processes_and_system) { if (have_busybox()) CHECK_EQ(run_script("procs.sh"), 0); }

/* ---- an interactive shell on a pty ---- */

static char screen[65536];
static size_t screen_len, seen;

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Read from the master until `needle` shows up after what earlier calls
 * matched, or `ms` pass.  True if it did. */
static bool expect(int m, const char *needle, int ms)
{
    long end = now_ms() + ms;
    for (;;) {
        screen[screen_len] = 0;
        char *hit = strstr(screen + seen, needle);
        if (hit) {
            seen = (size_t)(hit - screen) + strlen(needle);
            return true;
        }
        long left = end - now_ms();
        if (left <= 0) break;
        struct pollfd p = { m, POLLIN, 0 };
        if (poll(&p, 1, (int)left) <= 0) continue;
        ssize_t n = read(m, screen + screen_len, sizeof screen - 1 - screen_len);
        if (n <= 0) break;
        /* Answer the shell's cursor-position query as a terminal would. */
        size_t from = screen_len > 3 ? screen_len - 3 : 0;
        screen_len += (size_t)n;
        screen[screen_len] = 0;
        for (char *q = screen + from; (q = strstr(q, "\033[6n")); q += 4)
            write(m, "\033[24;1R", 8);
    }
    printf("    expected \"%s\"; the screen ends with:\n", needle);
    size_t from = screen_len > 400 ? screen_len - 400 : 0;
    printf("%s\n", screen + from);
    return false;
}

static void type(int m, const char *s) { write(m, s, strlen(s)); }

static void pause_ms(int ms)
{
    struct timespec t = { 0, ms * 1000000L };
    nanosleep(&t, NULL);
}

T(interactive_job_control)
{
    if (!have_busybox()) return;
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(m >= 0);
    grantpt(m);
    unlockpt(m);
    char *name = ptsname(m);
    struct winsize ws = { 24, 80, 0, 0 };
    ioctl(m, TIOCSWINSZ, &ws);
    /* Hold the slave open ourselves until the child has it: reading a
     * master whose slave is not open yet gives EIO, as on Linux. */
    int hold = open(name, O_RDWR | O_NOCTTY);
    CHECK(hold >= 0);
    pid_t c = fork();
    if (c == 0) {
        close(hold);
        setsid();
        int s = open(name, O_RDWR);         /* becomes the controlling tty */
        dup2(s, 0); dup2(s, 1); dup2(s, 2);
        if (s > 2) close(s);
        char *argv[] = { "sh", "-i", NULL };
        execve("/bin/sh", argv, shell_env);
        _exit(127);
    }
    screen_len = seen = 0;

    type(m, "echo READY-$((40 + 2))\n");
    bool ready = expect(m, "READY-42", 3000);
    close(hold);
    CHECK(ready);

    /* A background job, listed and killed by job number. */
    type(m, "sleep 30 &\n");
    pause_ms(100);
    type(m, "jobs\n");
    CHECK(expect(m, "Running", 2000));
    type(m, "kill %1; wait %1; echo KILLED=$?\n");
    CHECK(expect(m, "KILLED=143", 3000));

    /* ^Z stops the foreground job; fg resumes it; ^C ends it.  (A plain
     * "sleep" would run inside the shell itself: BusyBox runs small
     * applets without forking.  "sh -c" makes it a job of its own.) */
    type(m, "sh -c 'sleep 30'\n");
    pause_ms(300);
    type(m, "\x1a");
    CHECK(expect(m, "Stopped", 3000));
    type(m, "fg\n");
    pause_ms(300);
    type(m, "\x03");
    type(m, "echo FG=$?\n");
    CHECK(expect(m, "FG=130", 3000));

    /* bg lets a stopped job carry on in the background. */
    type(m, "sh -c 'sleep 30'\n");
    pause_ms(300);
    type(m, "\x1a");
    CHECK(expect(m, "Stopped", 3000));
    type(m, "bg; jobs\n");
    CHECK(expect(m, "Running", 3000));
    type(m, "kill %1; wait %1; echo BG=$?\n");
    CHECK(expect(m, "BG=143", 3000));

    /* Ctrl-C at the prompt only cancels the line. */
    type(m, "echo never\x03");
    type(m, "echo ALI\"\"VE\n");
    CHECK(expect(m, "ALIVE", 3000));

    type(m, "exit 5\n");
    int st = 0;
    long end = now_ms() + 3000;
    pid_t r;
    while ((r = waitpid(c, &st, WNOHANG)) == 0 && now_ms() < end) pause_ms(20);
    if (r != c) { kill(c, SIGKILL); waitpid(c, &st, 0); }
    CHECK_EQ(r, c);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 5);
    close(m);
}

T_MAIN("busybox",
       TCASE(shell_language), TCASE(text_and_file_tools), TCASE(processes_and_system),
       TCASE(interactive_job_control))
