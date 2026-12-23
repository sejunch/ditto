/*
 * pipes: pipes, FIFOs, poll and select.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static long ms_since(const struct timespec *a)
{
    struct timespec b;
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (b.tv_sec - a->tv_sec) * 1000 + (b.tv_nsec - a->tv_nsec) / 1000000;
}

T(basic_pipe)
{
    int p[2];
    CHECK_EQ(pipe(p), 0);
    CHECK_EQ(write(p[1], "deck", 4), 4);
    int avail = -1;
    CHECK_EQ(ioctl(p[0], FIONREAD, &avail), 0);
    CHECK_EQ(avail, 4);
    char buf[16] = { 0 };
    CHECK_EQ(read(p[0], buf, sizeof buf), 4);       /* returns what is there */
    CHECK_EQ(strcmp(buf, "deck"), 0);
    CHECK_ERR(lseek(p[0], 0, SEEK_SET), ESPIPE);
    CHECK_ERR(write(p[0], "x", 1), EBADF);
    CHECK_ERR(read(p[1], buf, 1), EBADF);
    struct stat st;
    CHECK_EQ(fstat(p[0], &st), 0);
    CHECK(S_ISFIFO(st.st_mode));
    close(p[1]);
    CHECK_EQ(read(p[0], buf, sizeof buf), 0);       /* no writers: end of file */
    close(p[0]);
}

T(pipe_between_processes)
{
    int p[2];
    pipe(p);
    pid_t c = fork();
    if (c == 0) {
        close(p[0]);
        /* 200 KB: more than the pipe holds, so the writer has to wait. */
        char block[1000];
        for (int i = 0; i < 200; i++) {
            memset(block, 'a' + i % 26, sizeof block);
            if (write(p[1], block, sizeof block) != sizeof block) _exit(1);
        }
        _exit(0);
    }
    close(p[1]);
    long total = 0, bad = 0;
    char buf[777];
    ssize_t n;
    while ((n = read(p[0], buf, sizeof buf)) > 0) {
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] != 'a' + ((total + i) / 1000) % 26) bad++;
        total += n;
    }
    close(p[0]);
    int st;
    waitpid(c, &st, 0);
    CHECK_EQ(total, 200000);
    CHECK_EQ(bad, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

T(small_writes_are_atomic)
{
    /* Four writers each send 500 records of 100 bytes; no record may be
     * split by another writer's data. */
    int p[2];
    pipe(p);
    for (int w = 0; w < 4; w++) {
        if (fork() == 0) {
            close(p[0]);
            char rec[100];
            memset(rec, '0' + w, sizeof rec);
            for (int i = 0; i < 500; i++) write(p[1], rec, sizeof rec);
            _exit(0);
        }
    }
    close(p[1]);
    char rec[100];
    int records = 0, torn = 0;
    for (;;) {
        size_t got = 0;
        ssize_t n = 0;
        while (got < sizeof rec && (n = read(p[0], rec + got, sizeof rec - got)) > 0) got += n;
        if (got == 0) break;
        for (size_t i = 1; i < got; i++) if (rec[i] != rec[0]) { torn++; break; }
        records++;
        if (got < sizeof rec) break;
    }
    close(p[0]);
    while (wait(NULL) > 0) { }
    CHECK_EQ(records, 2000);
    CHECK_EQ(torn, 0);
}

T(sigpipe_and_epipe)
{
    int p[2];
    pipe(p);
    close(p[0]);
    signal(SIGPIPE, SIG_IGN);
    CHECK_ERR(write(p[1], "x", 1), EPIPE);
    signal(SIGPIPE, SIG_DFL);
    pid_t c = fork();
    if (c == 0) { write(p[1], "x", 1); _exit(0); }
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGPIPE);
    close(p[1]);
}

T(nonblocking)
{
    int p[2];
    CHECK_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
    CHECK_EQ(fcntl(p[0], F_GETFD), FD_CLOEXEC);
    char c;
    CHECK_ERR(read(p[0], &c, 1), EAGAIN);
    long size = fcntl(p[1], F_GETPIPE_SZ);
    CHECK_EQ(size, 65536);
    char *big = malloc(size + 10);
    memset(big, 'z', size + 10);
    CHECK_EQ(write(p[1], big, size + 10), size);    /* partial, then full */
    CHECK_ERR(write(p[1], "x", 1), EAGAIN);
    CHECK_EQ(fcntl(p[1], F_SETPIPE_SZ, 4096), -1);  /* the data does not fit */
    CHECK_EQ(errno, EBUSY);
    free(big);
    close(p[0]);
    close(p[1]);

    CHECK_EQ(pipe(p), 0);
    CHECK_EQ(fcntl(p[1], F_SETPIPE_SZ, 100000), 131072);
    CHECK_EQ(fcntl(p[0], F_GETPIPE_SZ), 131072);
    close(p[0]);
    close(p[1]);
}

T(poll_on_pipes)
{
    int p[2];
    pipe(p);
    struct pollfd fds[2] = { { p[0], POLLIN, 0 }, { p[1], POLLOUT, 0 } };
    CHECK_EQ(poll(fds, 2, 0), 1);
    CHECK_EQ(fds[0].revents, 0);
    CHECK_EQ(fds[1].revents, POLLOUT);

    /* A child writes after 50 ms; poll must wake for it. */
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pid_t c = fork();
    if (c == 0) { msleep(50); write(p[1], "!", 1); _exit(0); }
    fds[1].events = 0;
    CHECK_EQ(poll(fds, 1, 5000), 1);
    CHECK_EQ(fds[0].revents, POLLIN);
    long ms = ms_since(&t0);
    CHECK(ms >= 40 && ms < 2000);
    waitpid(c, NULL, 0);

    /* Timeout with nothing ready. */
    char ch;
    read(p[0], &ch, 1);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK_EQ(poll(fds, 1, 60), 0);
    ms = ms_since(&t0);
    CHECK(ms >= 55 && ms < 1000);

    /* Hang-up when the writer goes away; POLLNVAL for a closed fd. */
    close(p[1]);
    CHECK_EQ(poll(fds, 1, 0), 1);
    CHECK(fds[0].revents & POLLHUP);
    struct pollfd bad = { 99, POLLIN, 0 };
    CHECK_EQ(poll(&bad, 1, 0), 1);
    CHECK_EQ(bad.revents, POLLNVAL);
    close(p[0]);
}

T(select_on_pipes)
{
    int a[2], b[2];
    pipe(a);
    pipe(b);
    write(b[1], "x", 1);
    fd_set rd, wr;
    FD_ZERO(&rd); FD_ZERO(&wr);
    FD_SET(a[0], &rd); FD_SET(b[0], &rd); FD_SET(a[1], &wr);
    int maxfd = a[0] > b[0] ? a[0] : b[0];
    if (a[1] > maxfd) maxfd = a[1];
    struct timeval tv = { 1, 0 };
    CHECK_EQ(select(maxfd + 1, &rd, &wr, NULL, &tv), 2);
    CHECK(!FD_ISSET(a[0], &rd));
    CHECK(FD_ISSET(b[0], &rd));
    CHECK(FD_ISSET(a[1], &wr));

    /* Timeout: the kernel writes the time left back (Linux behaviour).
     * musl's select() passes a copy, so call the system call directly. */
    FD_ZERO(&rd);
    FD_SET(a[0], &rd);
    tv.tv_sec = 0; tv.tv_usec = 30000;
    CHECK_EQ(syscall(SYS_select, a[0] + 1, &rd, NULL, NULL, &tv), 0);
    CHECK(tv.tv_sec == 0 && tv.tv_usec == 0);
    CHECK(!FD_ISSET(a[0], &rd));

    FD_ZERO(&rd);
    FD_SET(77, &rd);
    tv.tv_sec = 0; tv.tv_usec = 0;
    CHECK_ERR(select(78, &rd, NULL, NULL, &tv), EBADF);
    close(a[0]); close(a[1]); close(b[0]); close(b[1]);
}

static volatile sig_atomic_t got_usr1;
static void on_usr1(int s) { got_usr1 = 1; }

T(ppoll_with_signal_mask)
{
    int p[2];
    pipe(p);
    signal(SIGUSR1, on_usr1);
    sigset_t block, empty;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigprocmask(SIG_BLOCK, &block, NULL);
    raise(SIGUSR1);                       /* pending, blocked */
    CHECK_EQ(got_usr1, 0);
    /* ppoll unblocks it atomically: the handler runs and ppoll says EINTR. */
    sigemptyset(&empty);
    struct pollfd fd = { p[0], POLLIN, 0 };
    struct timespec ts = { 5, 0 };
    errno = 0;
    CHECK_EQ(ppoll(&fd, 1, &ts, &empty), -1);
    CHECK_EQ(errno, EINTR);
    CHECK_EQ(got_usr1, 1);
    sigset_t now;
    sigprocmask(SIG_SETMASK, NULL, &now);
    CHECK(sigismember(&now, SIGUSR1));    /* the old mask is back */
    sigprocmask(SIG_UNBLOCK, &block, NULL);
    signal(SIGUSR1, SIG_DFL);
    close(p[0]); close(p[1]);
}

T(fifo)
{
    unlink("/tmp/fifo");
    CHECK_EQ(mkfifo("/tmp/fifo", 0600), 0);
    struct stat st;
    CHECK_EQ(stat("/tmp/fifo", &st), 0);
    CHECK(S_ISFIFO(st.st_mode));
    /* No reader yet: a non-blocking writer gets ENXIO. */
    CHECK_ERR(open("/tmp/fifo", O_WRONLY | O_NONBLOCK), ENXIO);

    pid_t c = fork();
    if (c == 0) {
        int fd = open("/tmp/fifo", O_WRONLY);       /* blocks until the reader */
        if (fd < 0) _exit(1);
        write(fd, "through the fifo", 16);
        close(fd);
        _exit(0);
    }
    int fd = open("/tmp/fifo", O_RDONLY);
    CHECK(fd >= 0);
    char buf[32] = { 0 };
    size_t got = 0;
    ssize_t n;
    while ((n = read(fd, buf + got, sizeof buf - 1 - got)) > 0) got += n;
    CHECK_EQ(strcmp(buf, "through the fifo"), 0);
    close(fd);
    int ws;
    waitpid(c, &ws, 0);
    CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0);

    /* O_RDWR never blocks and sees its own data. */
    fd = open("/tmp/fifo", O_RDWR);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "rw", 2), 2);
    CHECK_EQ(read(fd, buf, 2), 2);
    close(fd);
    CHECK_EQ(unlink("/tmp/fifo"), 0);
}

T(shell_style_pipeline)
{
    /* parent | child1 (upper-cases) | child2 (counts) -> parent */
    int a[2], b[2];
    pipe(a);
    pipe(b);
    if (fork() == 0) {
        dup2(a[0], 0); dup2(b[1], 1);
        close(a[0]); close(a[1]); close(b[0]); close(b[1]);
        char c;
        while (read(0, &c, 1) == 1) {
            if (c >= 'a' && c <= 'z') c -= 32;
            write(1, &c, 1);
        }
        _exit(0);
    }
    close(a[0]);
    close(b[1]);
    write(a[1], "ditto os", 8);
    close(a[1]);
    char buf[16] = { 0 };
    size_t got = 0;
    ssize_t n;
    while ((n = read(b[0], buf + got, sizeof buf - 1 - got)) > 0) got += n;
    close(b[0]);
    wait(NULL);
    CHECK_EQ(strcmp(buf, "DITTO OS"), 0);
}

/* bash's <(...): the reader opens /dev/fd/N after the writer may have
 * finished; an anonymous pipe's open never waits for the other end. */
T(reopen_through_proc)
{
    int p[2];
    CHECK_EQ(pipe(p), 0);
    CHECK_EQ(write(p[1], "x\n", 2), 2);
    close(p[1]);
    char path[64], buf[8];
    snprintf(path, sizeof path, "/proc/self/fd/%d", p[0]);
    alarm(5);
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(read(fd, buf, sizeof buf), 2);
    CHECK_EQ(read(fd, buf, sizeof buf), 0);
    alarm(0);
    close(fd);
    close(p[0]);
    /* and the write end with no reader left: opens, then EPIPE */
    CHECK_EQ(pipe(p), 0);
    close(p[0]);
    snprintf(path, sizeof path, "/proc/self/fd/%d", p[1]);
    signal(SIGPIPE, SIG_IGN);
    alarm(5);
    fd = open(path, O_WRONLY);
    CHECK(fd >= 0);
    CHECK_ERR(write(fd, "x", 1), EPIPE);
    alarm(0);
    signal(SIGPIPE, SIG_DFL);
    close(fd);
    close(p[1]);
}

T_MAIN("pipes",
       TCASE(basic_pipe), TCASE(pipe_between_processes), TCASE(small_writes_are_atomic),
       TCASE(sigpipe_and_epipe), TCASE(nonblocking), TCASE(poll_on_pipes),
       TCASE(select_on_pipes), TCASE(ppoll_with_signal_mask), TCASE(fifo),
       TCASE(shell_style_pipeline), TCASE(reopen_through_proc))
