/*
 * stats.h: timings the window system keeps for measuring itself.
 *
 * A series holds up to SERIES_MAX samples (microseconds, pixels...) and
 * gives their count, mean, median, 90th percentile and largest.  dwin and
 * dwl keep a few of them while DWIN_STATS / DWL_STATS is set and write
 * them out, then start over, when they get SIGUSR1 (tools/ffbench.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_STATS_H
#define DITTO_WIN_STATS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SERIES_MAX 8192

struct series {
    uint32_t n;                     /* samples taken, also past SERIES_MAX */
    uint64_t sum;
    uint32_t max;
    uint32_t v[SERIES_MAX];
};

static inline uint64_t stats_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline void series_add(struct series *s, uint64_t v)
{
    uint32_t x = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)v;
    if (s->n < SERIES_MAX) s->v[s->n] = x;
    s->n++;
    s->sum += x;
    if (x > s->max) s->max = x;
}

static int series_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* "name n=N mean=M med=D p90=P max=X" on one line, then start over. */
static inline void series_report(FILE *f, const char *who, const char *name, struct series *s)
{
    uint32_t k = s->n < SERIES_MAX ? s->n : SERIES_MAX;
    uint32_t med = 0, p90 = 0;
    if (k) {
        qsort(s->v, k, sizeof s->v[0], series_cmp);
        med = s->v[k / 2];
        p90 = s->v[k * 9 / 10];
    }
    fprintf(f, "%s-report %s n=%u mean=%llu med=%u p90=%u max=%u\n", who, name, s->n,
            (unsigned long long)(s->n ? s->sum / s->n : 0), med, p90, s->max);
    s->n = 0;
    s->sum = 0;
    s->max = 0;
}

#endif
