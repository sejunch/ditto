/*
 * ptyterm.h: drive an interactive program on a pty the way a person at
 * a terminal would, for the tests.  The "screen" is everything the
 * program wrote; expect() waits for text to show up on it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_PTYTERM_H
#define DITTO_PTYTERM_H

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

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
        if (screen_len >= sizeof screen - 1) break;
        ssize_t n = read(m, screen + screen_len, sizeof screen - 1 - screen_len);
        if (n <= 0) break;
        /* Answer a cursor-position query as a terminal would. */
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

/* Start `argv` on a new pty as a session leader with the pty as its
 * controlling terminal.  Returns the master; *pid gets the child.  The
 * slave stays open in *hold until the caller has seen the program run:
 * reading a master whose slave is not open yet gives EIO, as on Linux. */
static int pty_spawn(const char *path, char *const argv[], char *const envp[], pid_t *pid, int *hold)
{
    *pid = -1;
    *hold = -1;
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0) return -1;
    grantpt(m);
    unlockpt(m);
    char *name = ptsname(m);
    struct winsize ws = { 24, 80, 0, 0 };
    ioctl(m, TIOCSWINSZ, &ws);
    *hold = open(name, O_RDWR | O_NOCTTY);
    pid_t c = fork();
    if (c == 0) {
        close(*hold);
        close(m);
        setsid();
        int s = open(name, O_RDWR);         /* becomes the controlling tty */
        dup2(s, 0); dup2(s, 1); dup2(s, 2);
        if (s > 2) close(s);
        execve(path, argv, envp);
        _exit(127);
    }
    *pid = c;
    screen_len = seen = 0;
    return m;
}

/* Wait up to ms for the child to exit; kill it if it does not.  Returns
 * its wait status, or -1 if it had to be killed. */
static int pty_reap(pid_t c, int ms)
{
    int st = 0;
    long end = now_ms() + ms;
    pid_t r;
    while ((r = waitpid(c, &st, WNOHANG)) == 0 && now_ms() < end) pause_ms(20);
    if (r != c) {
        kill(c, SIGKILL);
        waitpid(c, &st, 0);
        return -1;
    }
    return st;
}

#endif
