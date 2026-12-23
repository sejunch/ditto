/*
 * timing: how exactly the kernel keeps time for programs.
 *
 * Games pace their frames with short sleeps (SDL_Delay, nanosleep) and
 * timed waits; if each sleep is rounded up to the 4 ms scheduler tick,
 * frames come unevenly and a smooth game stutters.  These tests hold
 * the kernel to sleeps close to what was asked, and print the numbers
 * (mean, worst, frame-to-frame spread) for comparing builds.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <sys/timerfd.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

static long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Sleep `ask` ns `n` times; mean and worst actual sleep in microseconds. */
static void sleep_stats(long ask, int n, double *mean_us, double *worst_us)
{
    double sum = 0, worst = 0;
    for (int i = 0; i < n; i++) {
        long long a = now_ns();
        struct timespec ts = { 0, ask };
        nanosleep(&ts, NULL);
        double d = (double)(now_ns() - a) / 1000.0;
        sum += d;
        if (d > worst) worst = d;
    }
    *mean_us = sum / n;
    *worst_us = worst;
}

T(short_sleeps_are_short)
{
    double mean, worst;
    sleep_stats(1000000, 100, &mean, &worst);           /* 1 ms */
    printf("      nanosleep 1 ms: 평균 %.0f µs, 최악 %.0f µs\n", mean, worst);
    CHECK(mean >= 1000);                                /* never early */
    CHECK(mean < 2500);                                 /* a tick would make it 4000+ */
    sleep_stats(100000, 100, &mean, &worst);            /* 0.1 ms */
    printf("      nanosleep 0.1 ms: 평균 %.0f µs, 최악 %.0f µs\n", mean, worst);
    CHECK(mean >= 100);
    CHECK(mean < 1500);
}

/* A game loop at 60 frames a second: draw (here: nothing), then sleep
 * until the next frame's time.  The frames must come evenly. */
T(frame_pacing_at_60_fps)
{
    const long long frame = 1000000000LL / 60;
    long long next = now_ns() + frame, last = now_ns();
    double sum = 0, sq = 0, worst = 0;
    int n = 120;
    for (int i = 0; i < n; i++) {
        struct timespec ts = { (time_t)(next / 1000000000LL), (long)(next % 1000000000LL) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        long long t = now_ns();
        double d = (double)(t - last) / 1000.0;
        last = t;
        next += frame;
        sum += d;
        sq += d * d;
        if (d > worst) worst = d;
    }
    double mean = sum / n, var = sq / n - mean * mean;
    double sd = 0;                                      /* square root, by Newton (no libm) */
    if (var > 0) { sd = var; for (int i = 0; i < 40; i++) sd = (sd + var / sd) / 2; }
    printf("      60 fps 화면 간격: 평균 %.0f µs, 흔들림(표준편차) %.0f µs, 최악 %.0f µs\n", mean, sd, worst);
    CHECK(mean > 16667 - 1500 && mean < 16667 + 1500);
    CHECK(sd < 1000);                                   /* a 4 ms tick gave 1500 */
}

T(poll_timeout_is_close)
{
    int p[2];
    CHECK_EQ(pipe(p), 0);
    struct pollfd f = { p[0], POLLIN, 0 };
    double sum = 0;
    for (int i = 0; i < 50; i++) {
        long long a = now_ns();
        CHECK_EQ(poll(&f, 1, 1), 0);                    /* 1 ms */
        sum += (double)(now_ns() - a) / 1000.0;
    }
    printf("      poll 1 ms: 평균 %.0f µs\n", sum / 50);
    CHECK(sum / 50 >= 1000);
    CHECK(sum / 50 < 2500);
    close(p[0]);
    close(p[1]);
}

/* A 1 ms timerfd fires every millisecond, not every 4 ms tick. */
T(timerfd_ticks_every_millisecond)
{
    int fd = timerfd_create(CLOCK_MONOTONIC, 0);
    CHECK(fd >= 0);
    struct itimerspec its = { { 0, 1000000 }, { 0, 1000000 } };
    long long a = now_ns();
    CHECK_EQ(timerfd_settime(fd, 0, &its, NULL), 0);
    uint64_t total = 0;
    while (total < 50) {
        uint64_t n;
        CHECK_EQ(read(fd, &n, sizeof n), (ssize_t)sizeof n);
        total += n;
    }
    double per = (double)(now_ns() - a) / 1000.0 / (double)total;
    printf("      timerfd 1 ms: 한 번에 평균 %.0f µs (%llu번)\n", per, (unsigned long long)total);
    CHECK(per >= 900);
    CHECK(per < 1500);
    close(fd);
}

/* POSIX timers (timer_create): a signal with SI_TIMER and the value given,
 * at the interval asked; an absolute realtime deadline; a callback on a
 * thread (musl's SIGEV_THREAD, over SIGEV_THREAD_ID); none after delete. */
static volatile int pt_count, pt_code, pt_value, pt_thread;

static void pt_handler(int sig, siginfo_t *si, void *uc)
{
    (void)sig; (void)uc;
    pt_count++;
    pt_code = si->si_code;
    pt_value = si->si_value.sival_int;
}

static void pt_notify(union sigval v)
{
    if (v.sival_int == 7) __atomic_add_fetch(&pt_thread, 1, __ATOMIC_SEQ_CST);
}

T(posix_timers)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = pt_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    CHECK_EQ(sigaction(SIGUSR1, &sa, NULL), 0);
    struct sigevent ev = { 0 };
    ev.sigev_notify = SIGEV_SIGNAL;
    ev.sigev_signo = SIGUSR1;
    ev.sigev_value.sival_int = 42;
    timer_t t;
    CHECK_EQ(timer_create(CLOCK_MONOTONIC, &ev, &t), 0);
    struct itimerspec its = { { 0, 2000000 }, { 0, 2000000 } };
    CHECK_EQ(timer_settime(t, 0, &its, NULL), 0);
    struct itimerspec cur;
    CHECK_EQ(timer_gettime(t, &cur), 0);
    CHECK_EQ(cur.it_interval.tv_nsec, 2000000);
    CHECK(cur.it_value.tv_sec == 0 && cur.it_value.tv_nsec > 0 && cur.it_value.tv_nsec <= 2000000);
    long long a = now_ns();
    while (pt_count < 10 && now_ns() - a < 2000000000LL) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    double ms = (double)(now_ns() - a) / 1e6;
    printf("      timer_create 2 ms 간격: %d번에 %.1f ms\n", pt_count, ms);
    CHECK(pt_count >= 10);
    CHECK(ms < 200);
    CHECK_EQ(pt_code, SI_TIMER);
    CHECK_EQ(pt_value, 42);
    CHECK(timer_getoverrun(t) >= 0);
    CHECK_EQ(timer_delete(t), 0);
    int after = pt_count;
    struct timespec gap = { 0, 20000000 };
    nanosleep(&gap, NULL);
    CHECK_EQ(pt_count, after);                          /* deleted: no more signals */

    /* an absolute deadline on the realtime clock, once */
    CHECK_EQ(timer_create(CLOCK_REALTIME, &ev, &t), 0);
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    now.tv_nsec += 5000000;
    if (now.tv_nsec >= 1000000000) { now.tv_sec++; now.tv_nsec -= 1000000000; }
    struct itimerspec abs = { { 0, 0 }, now };
    pt_count = 0;
    CHECK_EQ(timer_settime(t, TIMER_ABSTIME, &abs, NULL), 0);
    a = now_ns();
    while (!pt_count && now_ns() - a < 1000000000LL) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(pt_count, 1);
    CHECK(now_ns() - a < 100000000LL);
    CHECK_EQ(timer_delete(t), 0);

    /* a callback on a thread */
    struct sigevent th = { 0 };
    th.sigev_notify = SIGEV_THREAD;
    th.sigev_notify_function = pt_notify;
    th.sigev_value.sival_int = 7;
    CHECK_EQ(timer_create(CLOCK_MONOTONIC, &th, &t), 0);
    struct itimerspec once = { { 0, 0 }, { 0, 3000000 } };
    CHECK_EQ(timer_settime(t, 0, &once, NULL), 0);
    a = now_ns();
    while (!__atomic_load_n(&pt_thread, __ATOMIC_SEQ_CST) && now_ns() - a < 1000000000LL) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(__atomic_load_n(&pt_thread, __ATOMIC_SEQ_CST), 1);
    CHECK_EQ(timer_delete(t), 0);
}

T_MAIN("timing", TCASE(short_sleeps_are_short), TCASE(frame_pacing_at_60_fps), TCASE(poll_timeout_is_close),
       TCASE(timerfd_ticks_every_millisecond), TCASE(posix_timers))
