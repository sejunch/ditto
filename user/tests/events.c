/*
 * events: eventfd, epoll, timerfd and signalfd.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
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

static void now(struct timespec *t) { clock_gettime(CLOCK_MONOTONIC, t); }

static uint64_t rd64(int fd)
{
    uint64_t v = 0;
    if (read(fd, &v, 8) != 8) return UINT64_MAX;
    return v;
}

static int wr64(int fd, uint64_t v) { return (int)write(fd, &v, 8); }

static int add(int ep, int fd, uint32_t events, uint64_t data)
{
    struct epoll_event ev = { .events = events, .data.u64 = data };
    return epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
}

static int link_of(int fd, char *buf, size_t len)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, buf, len - 1);
    if (n < 0) return -1;
    buf[n] = 0;
    return 0;
}

/* ---- eventfd ---- */

T(eventfd_counter)
{
    int e = eventfd(5, EFD_NONBLOCK);
    CHECK(e >= 0);
    CHECK_EQ(rd64(e), 5);
    uint64_t v;
    CHECK_ERR(read(e, &v, 8), EAGAIN);
    CHECK_EQ(wr64(e, 3), 8);
    CHECK_EQ(wr64(e, 4), 8);
    CHECK_EQ(rd64(e), 7);
    CHECK_ERR(wr64(e, UINT64_MAX), EINVAL);
    CHECK_ERR(read(e, &v, 4), EINVAL);
    CHECK_ERR(write(e, &v, 4), EINVAL);
    CHECK_ERR(lseek(e, 0, SEEK_SET), ESPIPE);
    /* The counter tops out at 2^64 - 2. */
    CHECK_EQ(wr64(e, UINT64_MAX - 1), 8);
    CHECK_ERR(wr64(e, 1), EAGAIN);
    CHECK_EQ(wr64(e, 0), 8);
    CHECK_EQ(rd64(e), UINT64_MAX - 1);
    struct stat st;
    CHECK_EQ(fstat(e, &st), 0);
    CHECK_EQ(st.st_mode & S_IFMT, 0);
    CHECK_EQ(st.st_mode & 0777, 0600);
    CHECK_ERR(eventfd(0, 0x1000), EINVAL);
    close(e);
}

T(eventfd_semaphore)
{
    int e = eventfd(3, EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(e >= 0);
    CHECK_EQ(fcntl(e, F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);
    CHECK_EQ(rd64(e), 1);
    CHECK_EQ(rd64(e), 1);
    CHECK_EQ(rd64(e), 1);
    uint64_t v;
    CHECK_ERR(read(e, &v, 8), EAGAIN);
    close(e);
}

T(eventfd_wakes_another_process)
{
    int e = eventfd(0, 0);
    pid_t c = fork();
    if (c == 0) {
        msleep(50);
        wr64(e, 9);
        _exit(0);
    }
    struct timespec t0;
    now(&t0);
    CHECK_EQ(rd64(e), 9);                       /* blocks until the child writes */
    CHECK(ms_since(&t0) >= 40);
    waitpid(c, NULL, 0);
    close(e);
}

T(eventfd_poll)
{
    int e = eventfd(0, 0);
    struct pollfd p = { e, POLLIN | POLLOUT, 0 };
    CHECK_EQ(poll(&p, 1, 0), 1);
    CHECK_EQ(p.revents, POLLOUT);
    wr64(e, 1);
    CHECK_EQ(poll(&p, 1, 0), 1);
    CHECK_EQ(p.revents, POLLIN | POLLOUT);
    close(e);
}

/* ---- epoll ---- */

T(epoll_level_triggered)
{
    int ep = epoll_create1(0);
    CHECK(ep >= 0);
    int p[2];
    pipe(p);
    CHECK_EQ(add(ep, p[0], EPOLLIN, 42), 0);
    struct epoll_event ev[4];
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 0);
    write(p[1], "ab", 2);
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 1);
    CHECK_EQ(ev[0].events, EPOLLIN);
    CHECK_EQ(ev[0].data.u64, 42);
    /* Still readable, so still reported. */
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 1);
    char b[2];
    read(p[0], b, 2);
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 0);
    close(p[0]); close(p[1]); close(ep);
}

T(epoll_edge_triggered)
{
    int ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK_EQ(fcntl(ep, F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);
    int p[2];
    pipe(p);
    CHECK_EQ(add(ep, p[0], EPOLLIN | EPOLLET, 1), 0);
    struct epoll_event ev[4];
    write(p[1], "a", 1);
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 1);
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 0);      /* no new edge */
    write(p[1], "b", 1);
    CHECK_EQ(epoll_wait(ep, ev, 4, 0), 1);      /* new data is a new edge */
    close(p[0]); close(p[1]); close(ep);
}

T(epoll_oneshot)
{
    int ep = epoll_create(1);
    int e = eventfd(1, 0);
    CHECK_EQ(add(ep, e, EPOLLIN | EPOLLONESHOT, 7), 0);
    struct epoll_event ev[2];
    CHECK_EQ(epoll_wait(ep, ev, 2, 0), 1);
    wr64(e, 1);
    CHECK_EQ(epoll_wait(ep, ev, 2, 0), 0);      /* disabled until MOD */
    struct epoll_event m = { .events = EPOLLIN, .data.u64 = 8 };
    CHECK_EQ(epoll_ctl(ep, EPOLL_CTL_MOD, e, &m), 0);
    CHECK_EQ(epoll_wait(ep, ev, 2, 0), 1);
    CHECK_EQ(ev[0].data.u64, 8);
    close(e); close(ep);
}

T(epoll_ctl_errors)
{
    CHECK_ERR(epoll_create(0), EINVAL);
    CHECK_ERR(epoll_create1(1), EINVAL);
    int ep = epoll_create1(0);
    int e = eventfd(0, 0);
    struct epoll_event ev = { .events = EPOLLIN };
    CHECK_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev), 0);
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev), EEXIST);
    CHECK_EQ(epoll_ctl(ep, EPOLL_CTL_DEL, e, NULL), 0);
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_DEL, e, NULL), ENOENT);
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_MOD, e, &ev), ENOENT);
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_ADD, ep, &ev), EINVAL);
    CHECK_ERR(epoll_ctl(e, EPOLL_CTL_ADD, ep, &ev), EINVAL);
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_ADD, 999, &ev), EBADF);
    CHECK_ERR(epoll_ctl(ep, 99, e, &ev), EINVAL);
    int f = open("/test/events", O_RDONLY);
    CHECK(f >= 0);
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_ADD, f, &ev), EPERM);
    struct epoll_event bad = { .events = EPOLLIN | EPOLLEXCLUSIVE | EPOLLONESHOT };
    CHECK_ERR(epoll_ctl(ep, EPOLL_CTL_ADD, e, &bad), EINVAL);
    struct epoll_event out[1];
    CHECK_ERR(epoll_wait(ep, out, 0, 0), EINVAL);
    CHECK_ERR(epoll_wait(e, out, 1, 0), EINVAL);
    CHECK_ERR(epoll_wait(ep, (void *)8, 1, 0), EFAULT);
    char l[64];
    CHECK_EQ(link_of(ep, l, sizeof l), 0);
    CHECK_EQ(strcmp(l, "anon_inode:[eventpoll]"), 0);
    close(f); close(e); close(ep);
}

T(epoll_items_belong_to_the_open_file)
{
    int ep = epoll_create1(0);
    int p[2];
    pipe(p);
    int dupd = dup(p[0]);
    CHECK_EQ(add(ep, p[0], EPOLLIN, 5), 0);
    close(p[0]);                                /* the file lives on in dupd */
    write(p[1], "x", 1);
    struct epoll_event ev[2];
    CHECK_EQ(epoll_wait(ep, ev, 2, 0), 1);
    CHECK_EQ(ev[0].data.u64, 5);
    close(dupd);                                /* last reference: item gone */
    CHECK_EQ(epoll_wait(ep, ev, 2, 0), 0);
    int e = eventfd(1, 0);                      /* likely reuses the number */
    CHECK_EQ(add(ep, e, EPOLLIN, 6), 0);
    CHECK_EQ(epoll_wait(ep, ev, 2, 0), 1);
    CHECK_EQ(ev[0].data.u64, 6);
    close(e); close(p[1]); close(ep);
}

T(epoll_wait_blocks_and_times_out)
{
    int ep = epoll_create1(0);
    int e = eventfd(0, 0);
    add(ep, e, EPOLLIN, 1);
    struct epoll_event ev[1];
    struct timespec t0;
    now(&t0);
    CHECK_EQ(epoll_wait(ep, ev, 1, 100), 0);
    long ms = ms_since(&t0);
    CHECK(ms >= 90 && ms < 400);
    pid_t c = fork();
    if (c == 0) {
        msleep(50);
        wr64(e, 1);
        _exit(0);
    }
    now(&t0);
    CHECK_EQ(epoll_wait(ep, ev, 1, -1), 1);
    CHECK(ms_since(&t0) >= 40);
    waitpid(c, NULL, 0);
    close(e); close(ep);
}

T(epoll_hangup_and_error_always_reported)
{
    int ep = epoll_create1(0);
    int p[2];
    pipe(p);
    CHECK_EQ(add(ep, p[0], 0, 1), 0);           /* asks for nothing */
    struct epoll_event ev[1];
    CHECK_EQ(epoll_wait(ep, ev, 1, 0), 0);
    close(p[1]);
    CHECK_EQ(epoll_wait(ep, ev, 1, 100), 1);
    CHECK_EQ(ev[0].events, EPOLLHUP);
    close(p[0]); close(ep);
}

T(epoll_nesting_and_loops)
{
    int inner = epoll_create1(0), outer = epoll_create1(0);
    int e = eventfd(0, 0);
    add(inner, e, EPOLLIN, 1);
    CHECK_EQ(add(outer, inner, EPOLLIN, 2), 0);
    CHECK_ERR(add(inner, outer, EPOLLIN, 3), ELOOP);
    struct epoll_event ev[1];
    CHECK_EQ(epoll_wait(outer, ev, 1, 0), 0);
    struct pollfd p = { inner, POLLIN, 0 };
    CHECK_EQ(poll(&p, 1, 0), 0);
    wr64(e, 1);
    CHECK_EQ(poll(&p, 1, 0), 1);
    CHECK_EQ(epoll_wait(outer, ev, 1, 100), 1);
    CHECK_EQ(ev[0].data.u64, 2);
    CHECK_EQ(epoll_wait(inner, ev, 1, 0), 1);
    CHECK_EQ(ev[0].data.u64, 1);
    /* A chain deeper than Linux allows is refused. */
    int chain[7];
    chain[0] = inner;
    int depth_ok = 1;
    for (int i = 1; i < 7; i++) {
        chain[i] = epoll_create1(0);
        if (add(chain[i], chain[i - 1], EPOLLIN, 0) != 0) { CHECK_EQ(errno, ELOOP); break; }
        depth_ok++;
    }
    CHECK(depth_ok >= 4 && depth_ok < 7);
    for (int i = 1; i < depth_ok + 1 && i < 7; i++) close(chain[i]);
    close(e); close(inner); close(outer);
}

T(epoll_reports_every_ready_item_in_turn)
{
    int ep = epoll_create1(0);
    enum { N = 100 };
    int fds[N];
    for (int i = 0; i < N; i++) {
        fds[i] = eventfd(i % 2, 0);             /* odd ones ready */
        CHECK_EQ(add(ep, fds[i], EPOLLIN, (uint64_t)i), 0);
    }
    char seen[N] = { 0 };
    int distinct = 0;
    for (int round = 0; round < 5; round++) {
        struct epoll_event ev[10];
        int n = epoll_wait(ep, ev, 10, 0);
        CHECK_EQ(n, 10);
        for (int i = 0; i < n; i++) {
            int k = (int)ev[i].data.u64;
            CHECK_EQ(k % 2, 1);
            if (!seen[k]) { seen[k] = 1; distinct++; }
        }
    }
    CHECK_EQ(distinct, N / 2);                  /* nobody starves */
    for (int i = 0; i < N; i++) close(fds[i]);
    close(ep);
}

static volatile int got_usr1;
static void on_usr1(int s) { (void)s; got_usr1 = 1; }

T(epoll_pwait_signal_mask)
{
    struct sigaction sa = { .sa_handler = on_usr1 };
    sigaction(SIGUSR1, &sa, NULL);
    sigset_t block, old, none;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigprocmask(SIG_BLOCK, &block, &old);
    int ep = epoll_create1(0);
    int e = eventfd(0, 0);
    add(ep, e, EPOLLIN, 1);
    pid_t parent = getpid(), c = fork();
    if (c == 0) {
        msleep(50);
        kill(parent, SIGUSR1);
        _exit(0);
    }
    got_usr1 = 0;
    sigemptyset(&none);
    struct epoll_event ev[1];
    CHECK_ERR(epoll_pwait(ep, ev, 1, 2000, &none), EINTR);
    CHECK_EQ(got_usr1, 1);
    sigset_t cur;
    sigprocmask(SIG_SETMASK, NULL, &cur);
    CHECK(sigismember(&cur, SIGUSR1));          /* the old mask is back */
    waitpid(c, NULL, 0);
    sigprocmask(SIG_SETMASK, &old, NULL);
    signal(SIGUSR1, SIG_DFL);
    close(e); close(ep);
}

/* ---- timerfd ---- */

T(timerfd_one_shot)
{
    int t = timerfd_create(CLOCK_MONOTONIC, 0);
    CHECK(t >= 0);
    struct itimerspec its = { .it_value = { 0, 50 * 1000000L } };
    struct timespec t0;
    now(&t0);
    CHECK_EQ(timerfd_settime(t, 0, &its, NULL), 0);
    CHECK_EQ(rd64(t), 1);
    long ms = ms_since(&t0);
    CHECK(ms >= 49 && ms < 300);
    struct itimerspec cur;
    CHECK_EQ(timerfd_gettime(t, &cur), 0);
    CHECK_EQ(cur.it_value.tv_sec, 0);
    CHECK_EQ(cur.it_value.tv_nsec, 0);          /* spent */
    close(t);
}

T(timerfd_interval_counts_expirations)
{
    int t = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    struct itimerspec its = { .it_interval = { 0, 20 * 1000000L }, .it_value = { 0, 20 * 1000000L } };
    timerfd_settime(t, 0, &its, NULL);
    uint64_t v;
    CHECK_ERR(read(t, &v, 8), EAGAIN);
    msleep(110);
    v = rd64(t);
    CHECK(v >= 4 && v <= 6);
    struct itimerspec cur;
    timerfd_gettime(t, &cur);
    CHECK_EQ(cur.it_interval.tv_nsec, 20 * 1000000L);
    CHECK(cur.it_value.tv_nsec > 0 && cur.it_value.tv_nsec <= 20 * 1000000L);
    struct itimerspec off = { 0 }, old;
    CHECK_EQ(timerfd_settime(t, 0, &off, &old), 0);
    CHECK_EQ(old.it_interval.tv_nsec, 20 * 1000000L);
    timerfd_gettime(t, &cur);
    CHECK_EQ(cur.it_value.tv_sec + cur.it_value.tv_nsec, 0);
    msleep(50);
    CHECK_ERR(read(t, &v, 8), EAGAIN);           /* disarmed */
    close(t);
}

T(timerfd_absolute_realtime_in_epoll)
{
    int t = timerfd_create(CLOCK_REALTIME, 0);
    int ep = epoll_create1(0);
    add(ep, t, EPOLLIN, 3);
    struct timespec rt;
    clock_gettime(CLOCK_REALTIME, &rt);
    rt.tv_nsec += 60 * 1000000L;
    if (rt.tv_nsec >= 1000000000L) { rt.tv_sec++; rt.tv_nsec -= 1000000000L; }
    struct itimerspec its = { .it_value = rt };
    CHECK_EQ(timerfd_settime(t, TFD_TIMER_ABSTIME, &its, NULL), 0);
    struct epoll_event ev[1];
    CHECK_EQ(epoll_wait(ep, ev, 1, 0), 0);
    struct timespec t0;
    now(&t0);
    CHECK_EQ(epoll_wait(ep, ev, 1, 1000), 1);
    CHECK_EQ(ev[0].data.u64, 3);
    CHECK(ms_since(&t0) >= 30);
    CHECK_EQ(rd64(t), 1);
    /* A time already past counts at once. */
    its.it_value.tv_sec -= 10;
    timerfd_settime(t, TFD_TIMER_ABSTIME, &its, NULL);
    CHECK_EQ(rd64(t), 1);
    CHECK_ERR(timerfd_create(CLOCK_PROCESS_CPUTIME_ID, 0), EINVAL);
    struct itimerspec bad = { .it_value = { 0, 1000000000L } };
    CHECK_ERR(timerfd_settime(t, 0, &bad, NULL), EINVAL);
    CHECK_ERR(timerfd_settime(ep, 0, &its, NULL), EINVAL);
    close(t); close(ep);
}

/* ---- signalfd ---- */

T(signalfd_reads_blocked_signals)
{
    sigset_t m, old;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigaddset(&m, SIGUSR2);
    sigprocmask(SIG_BLOCK, &m, &old);
    int s = signalfd(-1, &m, SFD_NONBLOCK);
    CHECK(s >= 0);
    struct signalfd_siginfo si[4];
    CHECK_ERR(read(s, si, sizeof si), EAGAIN);
    CHECK_ERR(read(s, si, 64), EINVAL);
    kill(getpid(), SIGUSR2);
    kill(getpid(), SIGUSR1);
    struct pollfd p = { s, POLLIN, 0 };
    CHECK_EQ(poll(&p, 1, 0), 1);
    CHECK_EQ(read(s, si, sizeof si), 2 * (ssize_t)sizeof si[0]);
    CHECK_EQ(si[0].ssi_signo, SIGUSR1);          /* lowest number first */
    CHECK_EQ(si[1].ssi_signo, SIGUSR2);
    CHECK_EQ(si[0].ssi_pid, (uint32_t)getpid());
    CHECK_EQ(si[0].ssi_code, SI_USER);
    CHECK_EQ(poll(&p, 1, 0), 0);
    /* Changing the mask of an existing signalfd. */
    sigset_t only1;
    sigemptyset(&only1);
    sigaddset(&only1, SIGUSR1);
    CHECK_EQ(signalfd(s, &only1, 0), s);
    kill(getpid(), SIGUSR2);
    CHECK_ERR(read(s, si, sizeof si), EAGAIN);
    sigset_t pend;
    sigpending(&pend);
    CHECK(sigismember(&pend, SIGUSR2));
    signalfd(s, &m, 0);
    CHECK_EQ(read(s, si, sizeof si), (ssize_t)sizeof si[0]);
    char l[64];
    CHECK_EQ(link_of(s, l, sizeof l), 0);
    CHECK_EQ(strcmp(l, "anon_inode:[signalfd]"), 0);
    int e = eventfd(0, 0);
    CHECK_ERR(signalfd(e, &m, 0), EINVAL);
    close(e);
    close(s);
    sigprocmask(SIG_SETMASK, &old, NULL);
}

T(signalfd_child_exit_in_epoll)
{
    sigset_t m, old;
    sigemptyset(&m);
    sigaddset(&m, SIGCHLD);
    sigprocmask(SIG_BLOCK, &m, &old);
    int s = signalfd(-1, &m, SFD_CLOEXEC);
    int ep = epoll_create1(0);
    add(ep, s, EPOLLIN, 4);
    pid_t c = fork();
    if (c == 0) { msleep(30); _exit(7); }
    struct epoll_event ev[1];
    CHECK_EQ(epoll_wait(ep, ev, 1, 2000), 1);
    CHECK_EQ(ev[0].data.u64, 4);
    struct signalfd_siginfo si;
    CHECK_EQ(read(s, &si, sizeof si), (ssize_t)sizeof si);
    CHECK_EQ(si.ssi_signo, SIGCHLD);
    CHECK_EQ(si.ssi_code, CLD_EXITED);
    CHECK_EQ(si.ssi_pid, (uint32_t)c);
    CHECK_EQ(si.ssi_status, 7);
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK_EQ(WEXITSTATUS(st), 7);
    close(ep); close(s);
    sigprocmask(SIG_SETMASK, &old, NULL);
}

/* ---- /proc ---- */

T(fdinfo_shows_state)
{
    int e = eventfd(0x2a, 0);
    int ep = epoll_create1(0);
    add(ep, e, EPOLLIN | EPOLLET, 0x1234);
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/self/fdinfo/%d", e);
    int f = open(path, O_RDONLY);
    ssize_t n = read(f, buf, sizeof buf - 1);
    close(f);
    CHECK(n > 0);
    buf[n > 0 ? n : 0] = 0;
    CHECK(strstr(buf, "eventfd-count:               2a\n") != NULL);
    snprintf(path, sizeof path, "/proc/self/fdinfo/%d", ep);
    f = open(path, O_RDONLY);
    n = read(f, buf, sizeof buf - 1);
    close(f);
    buf[n > 0 ? n : 0] = 0;
    char want[64];
    snprintf(want, sizeof want, "tfd: %8d events: %8x data: %16x", e, EPOLLIN | EPOLLET | EPOLLERR | EPOLLHUP, 0x1234);
    CHECK(strstr(buf, want) != NULL);
    char l[64];
    link_of(e, l, sizeof l);
    CHECK_EQ(strcmp(l, "anon_inode:[eventfd]"), 0);
    int t = timerfd_create(CLOCK_MONOTONIC, 0);
    link_of(t, l, sizeof l);
    CHECK_EQ(strcmp(l, "anon_inode:[timerfd]"), 0);
    close(t); close(ep); close(e);
}

T_MAIN("events",
       TCASE(eventfd_counter), TCASE(eventfd_semaphore), TCASE(eventfd_wakes_another_process),
       TCASE(eventfd_poll), TCASE(epoll_level_triggered), TCASE(epoll_edge_triggered),
       TCASE(epoll_oneshot), TCASE(epoll_ctl_errors), TCASE(epoll_items_belong_to_the_open_file),
       TCASE(epoll_wait_blocks_and_times_out), TCASE(epoll_hangup_and_error_always_reported),
       TCASE(epoll_nesting_and_loops), TCASE(epoll_reports_every_ready_item_in_turn),
       TCASE(epoll_pwait_signal_mask), TCASE(timerfd_one_shot),
       TCASE(timerfd_interval_counts_expirations), TCASE(timerfd_absolute_realtime_in_epoll),
       TCASE(signalfd_reads_blocked_signals), TCASE(signalfd_child_exit_in_epoll),
       TCASE(fdinfo_shows_state))
