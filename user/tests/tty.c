/*
 * tty: terminals, tested through pseudo-terminals.
 *
 * The test plays the person at the keyboard by writing to a pty master,
 * and the program on the terminal by using the slave: line editing,
 * echo, signals from ^C, job control, window size and hang-up.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"

#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>

/* Open a pty pair; the slave is opened without becoming a controlling tty. */
static int open_pair(int *master, int *slave)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0) return -1;
    if (grantpt(m) || unlockpt(m)) { close(m); return -1; }
    char *name = ptsname(m);
    if (!name) { close(m); return -1; }
    int s = open(name, O_RDWR | O_NOCTTY);
    if (s < 0) { close(m); return -1; }
    *master = m;
    *slave = s;
    return 0;
}

/* Read what is available on fd within `ms` milliseconds. */
static ssize_t read_wait(int fd, char *buf, size_t n, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    size_t got = 0;
    while (got < n) {
        int r = poll(&p, 1, got ? 50 : ms);
        if (r <= 0) break;
        ssize_t k = read(fd, buf + got, n - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    buf[got < n ? got : n - 1] = 0;
    return (ssize_t)got;
}

static void type(int master, const char *s) { write(master, s, strlen(s)); }

T(open_and_identify)
{
    int m, s;
    CHECK_EQ(open_pair(&m, &s), 0);
    CHECK(isatty(s));
    CHECK(isatty(m));
    char *name = ptsname(m);
    CHECK(name && strncmp(name, "/dev/pts/", 9) == 0);
    struct stat st;
    CHECK_EQ(stat(name, &st), 0);
    CHECK(S_ISCHR(st.st_mode));
    CHECK_EQ(st.st_mode & 0777, 0620);
    CHECK_EQ(st.st_uid, getuid());
    int locked = 0;
    CHECK_EQ(ioctl(m, TIOCGPTLCK, &locked), 0);
    CHECK_EQ(locked, 0);
    int p[2];
    pipe(p);
    CHECK(!isatty(p[0]));
    CHECK_EQ(errno, ENOTTY);
    close(p[0]); close(p[1]);
    close(s);
    close(m);
    CHECK_ERR(stat(name, &st), ENOENT);         /* the node goes with the master */
}

T(locked_slave_cannot_open)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(m >= 0);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    CHECK_ERR(open(name, O_RDWR | O_NOCTTY), EIO);
    unlockpt(m);
    int s = open(name, O_RDWR | O_NOCTTY);
    CHECK(s >= 0);
    close(s);
    close(m);
}

T(canonical_line_and_echo)
{
    int m, s;
    open_pair(&m, &s);
    char buf[64];
    type(m, "hel");
    CHECK_EQ(read_wait(s, buf, sizeof buf, 50), 0);     /* no line yet */
    type(m, "lo\n");
    CHECK_EQ(read_wait(s, buf, sizeof buf, 1000), 6);
    CHECK_EQ(strcmp(buf, "hello\n"), 0);
    CHECK_EQ(read_wait(m, buf, sizeof buf, 1000), 7);
    CHECK_EQ(strcmp(buf, "hello\r\n"), 0);              /* echo with ONLCR */

    /* One read returns at most one line. */
    type(m, "one\ntwo\n");
    CHECK_EQ(read(s, buf, sizeof buf), 4);
    CHECK_EQ(read(s, buf, sizeof buf), 4);
    buf[4] = 0;
    CHECK_EQ(strcmp(buf, "two\n"), 0);

    /* Carriage return becomes newline on input (ICRNL); output newline
     * becomes CR LF (ONLCR). */
    read_wait(m, buf, sizeof buf, 50);
    type(m, "cr\r");
    CHECK_EQ(read_wait(s, buf, sizeof buf, 1000), 3);
    CHECK_EQ(strcmp(buf, "cr\n"), 0);
    read_wait(m, buf, sizeof buf, 50);
    write(s, "out\n", 4);
    CHECK_EQ(read_wait(m, buf, sizeof buf, 1000), 5);
    CHECK_EQ(strcmp(buf, "out\r\n"), 0);
    close(s); close(m);
}

T(line_editing)
{
    int m, s;
    open_pair(&m, &s);
    char buf[128];
    type(m, "abc\x7f\n");                               /* ERASE */
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "ab\n"), 0);
    read_wait(m, buf, sizeof buf, 200);
    CHECK_EQ(strcmp(buf, "abc\b \b\r\n"), 0);

    type(m, "foo bar baz\x17\n");                       /* WERASE */
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "foo bar \n"), 0);
    read_wait(m, buf, sizeof buf, 200);

    type(m, "throw away\x15kept\n");                    /* KILL */
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "kept\n"), 0);
    read_wait(m, buf, sizeof buf, 200);

    type(m, "\x16\x7f\n");                              /* LNEXT: a literal DEL */
    CHECK_EQ(read_wait(s, buf, sizeof buf, 1000), 2);
    CHECK_EQ(buf[0], 0x7f);
    read_wait(m, buf, sizeof buf, 200);

    type(m, "\x7f\x7fx\n");                             /* erasing an empty line */
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "x\n"), 0);
    close(s); close(m);
}

T(hangul_erases_two_columns)
{
    int m, s;
    open_pair(&m, &s);
    char buf[128];
    type(m, "한글\x7f\n");
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "한\n"), 0);                   /* the whole character goes */
    read_wait(m, buf, sizeof buf, 200);
    CHECK_EQ(strcmp(buf, "한글\b \b\b \b\r\n"), 0);      /* and two columns of screen */

    /* Mixed widths, then WERASE across a Hangul word. */
    type(m, "ls 디렉터리\x17문서\n");
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "ls 문서\n"), 0);
    read_wait(m, buf, sizeof buf, 200);

    /* A tab erases back to where it started. */
    type(m, "ab\t\x7f\n");
    read_wait(s, buf, sizeof buf, 1000);
    CHECK_EQ(strcmp(buf, "ab\n"), 0);
    read_wait(m, buf, sizeof buf, 200);
    CHECK_EQ(strcmp(buf, "ab\t\b\b\b\b\b\b\r\n"), 0);
    close(s); close(m);
}

T(end_of_file)
{
    int m, s;
    open_pair(&m, &s);
    char buf[32];
    type(m, "\x04");
    CHECK_EQ(read(s, buf, sizeof buf), 0);              /* ^D on an empty line */
    type(m, "ab\x04");
    CHECK_EQ(read(s, buf, sizeof buf), 2);              /* ^D mid-line: no newline */
    CHECK(buf[0] == 'a' && buf[1] == 'b');
    int n = -1;
    type(m, "xyz\n");
    usleep(20000);
    CHECK_EQ(ioctl(s, FIONREAD, &n), 0);
    CHECK_EQ(n, 4);
    close(s); close(m);
}

T(raw_mode_and_vmin_vtime)
{
    int m, s;
    open_pair(&m, &s);
    struct termios tm;
    CHECK_EQ(tcgetattr(s, &tm), 0);
    CHECK(tm.c_lflag & ICANON);
    CHECK(tm.c_iflag & IUTF8);
    cfmakeraw(&tm);
    tm.c_cc[VMIN] = 1;
    tm.c_cc[VTIME] = 0;
    CHECK_EQ(tcsetattr(s, TCSANOW, &tm), 0);
    char buf[32];
    type(m, "q");
    CHECK_EQ(read(s, buf, sizeof buf), 1);              /* no line needed */
    CHECK_EQ(buf[0], 'q');
    CHECK_EQ(read_wait(m, buf, sizeof buf, 50), 0);     /* no echo */
    type(m, "\x03");
    CHECK_EQ(read(s, buf, sizeof buf), 1);              /* ^C is just a byte */
    CHECK_EQ(buf[0], 3);

    /* VMIN 0, VTIME 2: wait up to 0.2 s for the first byte. */
    tm.c_cc[VMIN] = 0;
    tm.c_cc[VTIME] = 2;
    tcsetattr(s, TCSANOW, &tm);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    CHECK_EQ(read(s, buf, sizeof buf), 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK(ms >= 150 && ms < 1500);

    /* VMIN 3: waits for three bytes. */
    tm.c_cc[VMIN] = 3;
    tm.c_cc[VTIME] = 0;
    tcsetattr(s, TCSANOW, &tm);
    if (fork() == 0) {
        usleep(30000); type(m, "1"); usleep(30000); type(m, "23");
        _exit(0);
    }
    CHECK_EQ(read(s, buf, sizeof buf), 3);
    wait(NULL);
    close(s); close(m);
}

T(flow_control)
{
    int m, s;
    open_pair(&m, &s);
    char buf[32];
    type(m, "\x13");                                    /* ^S */
    usleep(10000);
    fcntl(s, F_SETFL, O_NONBLOCK);
    CHECK_ERR(write(s, "x", 1), EAGAIN);
    struct pollfd p = { s, POLLOUT, 0 };
    CHECK_EQ(poll(&p, 1, 0), 0);
    type(m, "\x11");                                    /* ^Q */
    usleep(10000);
    CHECK_EQ(write(s, "y", 1), 1);
    CHECK_EQ(read_wait(m, buf, sizeof buf, 500), 1);
    CHECK_EQ(buf[0], 'y');

    /* tcflow from the program side does the same. */
    CHECK_EQ(tcflow(s, TCOOFF), 0);
    CHECK_ERR(write(s, "z", 1), EAGAIN);
    CHECK_EQ(tcflow(s, TCOON), 0);
    CHECK_EQ(write(s, "z", 1), 1);
    close(s); close(m);
}

T(backpressure)
{
    int m, s;
    open_pair(&m, &s);
    struct termios tm;
    tcgetattr(s, &tm);
    cfmakeraw(&tm);
    tcsetattr(s, TCSANOW, &tm);
    /* Nobody reads the slave: the master fills it, then gets EAGAIN. */
    fcntl(m, F_SETFL, O_NONBLOCK);
    char big[8192];
    memset(big, 'b', sizeof big);
    ssize_t n = write(m, big, sizeof big);
    CHECK(n > 3000 && n < 8192);
    CHECK_ERR(write(m, big, 1), EAGAIN);
    /* Reading makes room again. */
    char got[1024];
    CHECK_EQ(read(s, got, sizeof got), 1024);
    CHECK_EQ(write(m, big, 100), 100);
    close(s); close(m);
}

static int ready_pipe[2];
static volatile sig_atomic_t got_winch;
static void on_winch(int sig) { got_winch = 1; }

/* Child side: new session, take the pty as controlling terminal. */
static void become_session_on(const char *name)
{
    setsid();
    int fd = open(name, O_RDWR);                        /* no O_NOCTTY: becomes the ctty */
    dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
    if (fd > 2) close(fd);
}

T(controlling_terminal)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    pid_t c = fork();
    if (c == 0) {
        close(m);
        close(s);
        int before = open("/dev/tty", O_RDWR);          /* no terminal yet */
        int fail = 0;
        if (!(before < 0 && errno == ENXIO)) fail |= 1;
        become_session_on(name);
        if (tcgetsid(0) != getpid()) fail |= 2;
        if (tcgetpgrp(0) != getpgrp()) fail |= 4;
        int t = open("/dev/tty", O_RDWR);               /* now names the pty */
        if (t < 0) fail |= 8;
        /* fstat names /dev/tty itself (5:0), as on Linux, so ask the
         * terminal behind it instead. */
        pid_t sid = 0;
        if (ioctl(t, TIOCGSID, &sid) != 0 || sid != getpid()) fail |= 16;
        struct winsize ws = { 7, 9, 0, 0 }, back;
        ioctl(0, TIOCSWINSZ, &ws);
        if (ioctl(t, TIOCGWINSZ, &back) != 0 || back.ws_col != 9) fail |= 32;
        _exit(fail);
    }
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);

    /* The test itself has no controlling terminal. */
    CHECK_ERR(tcgetpgrp(s), ENOTTY);
    CHECK_ERR(ioctl(s, TIOCSCTTY, 0), EPERM);           /* not a session leader */
    close(s); close(m);
}

T(ctrl_c_interrupts_foreground)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    pid_t c = fork();
    if (c == 0) {
        close(m);
        close(s);
        become_session_on(name);
        write(1, "ready\n", 6);
        for (;;) pause();
    }
    char buf[32];
    read_wait(m, buf, sizeof buf, 2000);
    CHECK(strstr(buf, "ready") != NULL);
    type(m, "\x03");
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGINT);
    read_wait(m, buf, sizeof buf, 100);
    CHECK(strstr(buf, "^C") != NULL);                   /* ECHOCTL */
    close(s); close(m);
}

T(job_control_stops_background_reader)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    pipe(ready_pipe);
    pid_t shell = fork();
    if (shell == 0) {
        /* A tiny shell: run a job in the background, see it stop on
         * SIGTTIN, bring it to the foreground, and let it read. */
        close(m);
        close(s);
        become_session_on(name);
        signal(SIGTTOU, SIG_IGN);                       /* a shell does this */
        pid_t job = fork();
        if (job == 0) {
            setpgid(0, 0);
            char line[32];
            ssize_t n = read(0, line, sizeof line);     /* background: SIGTTIN */
            _exit(n == 6 && memcmp(line, "input\n", 6) == 0 ? 0 : 1);
        }
        setpgid(job, job);
        int st;
        waitpid(job, &st, WUNTRACED);
        int ok = WIFSTOPPED(st) && WSTOPSIG(st) == SIGTTIN;
        tcsetpgrp(0, job);                              /* fg */
        kill(job, SIGCONT);
        write(ready_pipe[1], "g", 1);
        waitpid(job, &st, 0);
        ok = ok && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        tcsetpgrp(0, getpgrp());
        _exit(ok ? 0 : 1);
    }
    close(ready_pipe[1]);
    char g;
    CHECK_EQ(read(ready_pipe[0], &g, 1), 1);
    usleep(20000);
    type(m, "input\n");
    int st;
    waitpid(shell, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    close(ready_pipe[0]);
    close(s); close(m);
}

T(tostop_stops_background_writer)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    pid_t shell = fork();
    if (shell == 0) {
        close(m);
        close(s);
        become_session_on(name);
        struct termios tm;
        tcgetattr(0, &tm);
        tm.c_lflag |= TOSTOP;
        tcsetattr(0, TCSANOW, &tm);
        pid_t job = fork();
        if (job == 0) {
            setpgid(0, 0);
            write(1, "bg\n", 3);                        /* SIGTTOU stops it */
            _exit(0);
        }
        setpgid(job, job);
        int st;
        waitpid(job, &st, WUNTRACED);
        int ok = WIFSTOPPED(st) && WSTOPSIG(st) == SIGTTOU;
        kill(job, SIGKILL);
        waitpid(job, &st, 0);
        /* Without TOSTOP the background write goes through. */
        tm.c_lflag &= ~TOSTOP;
        tcsetattr(0, TCSANOW, &tm);
        job = fork();
        if (job == 0) {
            setpgid(0, 0);
            _exit(write(1, "bg\n", 3) == 3 ? 0 : 1);
        }
        waitpid(job, &st, 0);
        ok = ok && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        _exit(ok ? 0 : 1);
    }
    int st;
    waitpid(shell, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    close(s); close(m);
}

T(window_size)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    pipe(ready_pipe);
    pid_t c = fork();
    if (c == 0) {
        close(m);
        close(s);
        close(ready_pipe[0]);
        signal(SIGWINCH, on_winch);
        become_session_on(name);
        write(ready_pipe[1], "r", 1);
        while (!got_winch) pause();
        struct winsize ws;
        ioctl(0, TIOCGWINSZ, &ws);
        _exit(ws.ws_row == 40 && ws.ws_col == 132 ? 0 : 1);
    }
    close(ready_pipe[1]);
    char r;
    read(ready_pipe[0], &r, 1);
    close(ready_pipe[0]);
    usleep(20000);
    struct winsize ws = { 40, 132, 0, 0 };
    CHECK_EQ(ioctl(m, TIOCSWINSZ, &ws), 0);
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    struct winsize back;
    CHECK_EQ(ioctl(s, TIOCGWINSZ, &back), 0);
    CHECK(back.ws_row == 40 && back.ws_col == 132);
    close(s); close(m);
}

T(hangup_when_master_closes)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    pid_t c = fork();
    if (c == 0) {
        close(m);
        close(s);
        become_session_on(name);
        signal(SIGHUP, SIG_IGN);
        write(1, "up\n", 3);
        char buf[8];
        ssize_t n = read(0, buf, sizeof buf);           /* hang-up: end of file */
        if (n != 0) _exit(n < 0 ? 100 + errno : 50 + (int)n);
        _exit(write(1, "x", 1) == -1 && errno == EIO ? 0 : 2);
    }
    /* Keep a slave open until the child has said it is up: with none
     * open the master reads EIO (as on Linux), and the wait would end
     * before the child has the terminal or ignores SIGHUP. */
    char buf[8];
    CHECK(read_wait(m, buf, sizeof buf, 10000) >= 3);
    close(s);
    close(m);
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);                       /* 1xx: read failed with errno xx */
}

T(master_reads_eio_after_slave_closes)
{
    int m, s;
    open_pair(&m, &s);
    write(s, "last\n", 5);
    close(s);
    char buf[16];
    CHECK_EQ(read(m, buf, sizeof buf), 6);              /* what was written first */
    CHECK_ERR(read(m, buf, sizeof buf), EIO);
    struct pollfd p = { m, POLLIN, 0 };
    CHECK_EQ(poll(&p, 1, 0), 1);
    CHECK(p.revents & POLLHUP);
    close(m);
}

T(session_leader_exit_hangs_up_foreground)
{
    int m, s;
    open_pair(&m, &s);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    int alive[2];
    pipe(alive);                       /* the job holds the write end while it lives */
    pid_t leader = fork();
    if (leader == 0) {
        close(m);
        close(s);
        close(alive[0]);
        become_session_on(name);
        if (fork() == 0) {
            /* In the leader's (foreground) group: SIGHUP ends it. */
            for (;;) pause();
        }
        _exit(0);
    }
    close(alive[1]);
    int st;
    waitpid(leader, &st, 0);
    /* When the job dies its end of the pipe closes and we read EOF. */
    struct pollfd p = { alive[0], POLLIN, 0 };
    CHECK_EQ(poll(&p, 1, 2000), 1);
    char c;
    CHECK_EQ(read(alive[0], &c, 1), 0);
    close(alive[0]);
    close(s); close(m);
}


/* ---- /dev/pts/N comes and goes with its master, whoever closes it ----
 *
 * The desktop's programs run as an ordinary user, and sandboxes (Landlock,
 * a user namespace) close terminals too: the name must go all the same,
 * or the next terminal, which gets the lowest free number, finds it taken.
 * Each child reports what went wrong as bits of its exit status. */

#define PTY_UID 1000
#define PTY_GID 1000

static int child_status(pid_t pid)
{
    int st = -1;
    if (waitpid(pid, &st, 0) != pid) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

/* n terminals opened, used and closed one after another: 0 when every one
 * opened, carried a line and left no name behind. */
static int pty_cycles(int n)
{
    for (int i = 0; i < n; i++) {
        int m, s;
        if (open_pair(&m, &s)) return 1;
        char name[32];
        snprintf(name, sizeof name, "%s", ptsname(m));
        char buf[16];
        type(m, "x\n");
        if (read_wait(s, buf, sizeof buf, 1000) != 2) { close(s); close(m); return 2; }
        close(s);
        close(m);
        struct stat st;
        if (stat(name, &st) == 0 || errno != ENOENT) return 4;
    }
    return 0;
}

static int become_user(void)
{
    return setgroups(0, NULL) || setgid(PTY_GID) || setuid(PTY_UID) ? -1 : 0;
}

T(user_closes_and_reopens)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (become_user()) _exit(100);
        _exit(pty_cycles(40));
    }
    CHECK_EQ(child_status(pid), 0);
    CHECK_EQ(pty_cycles(3), 0);                 /* and root after it */
}

/* A terminal opened by root, handed on, whose last holder is an ordinary user. */
T(user_holds_the_last_master)
{
    int m, s;
    CHECK_EQ(open_pair(&m, &s), 0);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    close(s);
    int go[2];
    CHECK_EQ(pipe(go), 0);
    pid_t pid = fork();
    if (pid == 0) {
        close(go[1]);
        if (become_user()) _exit(100);
        char c;
        if (read(go[0], &c, 1) != 0) _exit(101);    /* until the parent let go */
        close(m);                                   /* the last master */
        _exit(0);
    }
    close(go[0]);
    close(m);
    close(go[1]);
    CHECK_EQ(child_status(pid), 0);
    struct stat st;
    CHECK_ERR(stat(name, &st), ENOENT);
    CHECK_EQ(pty_cycles(3), 0);
}

/* Landlock that handles removing and making files and allows them nowhere
 * near /dev: the kernel's own name goes and comes all the same. */
static int landlocked(void)
{
    struct landlock_ruleset_attr ra = {
        .handled_access_fs = LANDLOCK_ACCESS_FS_REMOVE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR |
                             LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_REG,
    };
    int rs = (int)sbx_ll_create(&ra, sizeof ra, 0);
    if (rs < 0) return -1;
    mkdir("/tmp/pty-ll", 0755);
    struct landlock_path_beneath_attr pb = { ra.handled_access_fs, open("/tmp/pty-ll", O_PATH | O_CLOEXEC) };
    if (pb.parent_fd < 0 || sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &pb, 0)) return -1;
    close(pb.parent_fd);
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return -1;
    if (syscall(NR_landlock_restrict_self, rs, 0)) return -1;
    close(rs);
    return 0;
}

T(landlocked_process_closes_the_last_master)
{
    /* opened outside the sandbox, closed inside it */
    int m, s;
    CHECK_EQ(open_pair(&m, &s), 0);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    close(s);
    int go[2];
    CHECK_EQ(pipe(go), 0);
    pid_t pid = fork();
    if (pid == 0) {
        close(go[1]);
        if (landlocked()) _exit(100);
        char c;
        if (read(go[0], &c, 1) != 0) _exit(101);    /* until the parent let go */
        close(m);                                   /* the last master */
        _exit(0);
    }
    close(go[0]);
    close(m);
    close(go[1]);
    CHECK_EQ(child_status(pid), 0);
    struct stat st;
    CHECK_ERR(stat(name, &st), ENOENT);

    /* and opened and closed inside it, as root and as a user */
    pid = fork();
    if (pid == 0) {
        if (landlocked()) _exit(100);
        _exit(pty_cycles(20));
    }
    CHECK_EQ(child_status(pid), 0);
    pid = fork();
    if (pid == 0) {
        if (become_user() || landlocked()) _exit(100);
        _exit(pty_cycles(20));
    }
    CHECK_EQ(child_status(pid), 0);
    CHECK_EQ(pty_cycles(3), 0);
}

/* "root" of a user namespace of an ordinary user (Firefox's and
 * bubblewrap's sandboxes) is nobody to the first namespace's /dev. */
T(user_namespace_closes_the_last_master)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (become_user()) _exit(100);
        if (unshare(CLONE_NEWUSER)) _exit(101);
        if (sbx_write_file("/proc/self/setgroups", "deny\n") < 0) _exit(102);
        if (sbx_write_file("/proc/self/uid_map", "0 1000 1\n") < 0) _exit(103);
        if (sbx_write_file("/proc/self/gid_map", "0 1000 1\n") < 0) _exit(104);
        _exit(pty_cycles(20));
    }
    CHECK_EQ(child_status(pid), 0);
    CHECK_EQ(pty_cycles(3), 0);
}

/* A name that no terminal owns (left by an older kernel, or made by hand)
 * does not take its number away: the next terminal replaces it. */
T(stale_name_is_replaced)
{
    int m, s;
    CHECK_EQ(open_pair(&m, &s), 0);
    unsigned int n = 0;
    CHECK_EQ(ioctl(m, TIOCGPTN, &n), 0);
    char name[32];
    snprintf(name, sizeof name, "%s", ptsname(m));
    close(s);
    close(m);
    CHECK_EQ(mknod(name, S_IFCHR | 0620, makedev(136 + n / 256, n % 256)), 0);
    CHECK_EQ(chown(name, PTY_UID, PTY_GID), 0);
    CHECK_EQ(open_pair(&m, &s), 0);             /* the same number again */
    unsigned int n2 = ~0u;
    CHECK_EQ(ioctl(m, TIOCGPTN, &n2), 0);
    CHECK_EQ(n2, n);
    struct stat st;
    CHECK_EQ(stat(name, &st), 0);
    CHECK_EQ(st.st_uid, getuid());              /* the new terminal's own node */
    char buf[16];
    type(m, "y\n");
    CHECK_EQ(read_wait(s, buf, sizeof buf, 1000), 2);
    close(s);
    close(m);
    CHECK_ERR(stat(name, &st), ENOENT);
    CHECK_EQ(pty_cycles(3), 0);
}

T_MAIN("tty",
       TCASE(open_and_identify), TCASE(locked_slave_cannot_open),
       TCASE(canonical_line_and_echo), TCASE(line_editing), TCASE(hangul_erases_two_columns),
       TCASE(end_of_file), TCASE(raw_mode_and_vmin_vtime), TCASE(flow_control),
       TCASE(backpressure), TCASE(controlling_terminal), TCASE(ctrl_c_interrupts_foreground),
       TCASE(job_control_stops_background_reader), TCASE(tostop_stops_background_writer),
       TCASE(window_size), TCASE(hangup_when_master_closes),
       TCASE(master_reads_eio_after_slave_closes), TCASE(session_leader_exit_hangs_up_foreground),
       TCASE(user_closes_and_reopens), TCASE(user_holds_the_last_master),
       TCASE(landlocked_process_closes_the_last_master), TCASE(user_namespace_closes_the_last_master),
       TCASE(stale_name_is_replaced))
