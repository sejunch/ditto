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

T_MAIN("timing", TCASE(short_sleeps_are_short), TCASE(frame_pacing_at_60_fps), TCASE(poll_timeout_is_close),
       TCASE(timerfd_ticks_every_millisecond))
