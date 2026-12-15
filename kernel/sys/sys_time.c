/*
 * sys_time.c: clocks, sleeping and interval timers.
 *
 * Every time read goes through a system call (Ditto has no vDSO), so the
 * record/replay layer sees, and can replay, every clock a program reads.
 *
 * Sleeps have the resolution of the scheduler tick (4 ms at 250 Hz);
 * they never end early.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/time.h>
#include <kernel/timer.h>
#include <arch/cpu.h>
#include <lib/string.h>

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID 3
#define CLOCK_MONOTONIC_RAW 4
#define CLOCK_REALTIME_COARSE 5
#define CLOCK_MONOTONIC_COARSE 6
#define CLOCK_BOOTTIME 7
#define CLOCK_REALTIME_ALARM 8
#define CLOCK_BOOTTIME_ALARM 9
#define TIMER_ABSTIME 1

#define NS_PER_TICK (NSEC_PER_SEC / HZ)

static struct timespec_k ns_to_ts(uint64_t ns)
{
    return (struct timespec_k){ (int64_t)(ns / NSEC_PER_SEC), (int64_t)(ns % NSEC_PER_SEC) };
}

static uint64_t group_cpu_ns(void)
{
    struct tgroup *g = current->group;
    uint64_t ticks = g->dead_utime + g->dead_stime;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &g->threads) {
        struct task *t = deck_entry(pos, struct task, thread_node);
        ticks += t->utime_ticks + t->stime_ticks;
    }
    spin_unlock_irqrestore(&tasklist_lock, f);
    return ticks * NS_PER_TICK;
}

static int read_clock(int clk, struct timespec_k *ts)
{
    switch (clk) {
    case CLOCK_REALTIME:
    case CLOCK_REALTIME_COARSE:
    case CLOCK_REALTIME_ALARM:
        clock_realtime(ts);
        return 0;
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_MONOTONIC_COARSE:
    case CLOCK_BOOTTIME:
    case CLOCK_BOOTTIME_ALARM:
        *ts = ns_to_ts(clock_monotonic_ns());
        return 0;
    case CLOCK_PROCESS_CPUTIME_ID:
        *ts = ns_to_ts(group_cpu_ns());
        return 0;
    case CLOCK_THREAD_CPUTIME_ID:
        *ts = ns_to_ts((current->utime_ticks + current->stime_ticks) * NS_PER_TICK);
        return 0;
    default:
        return -EINVAL;
    }
}

int64_t sys_clock_gettime(int clk, struct timespec_k *uts)
{
    struct timespec_k ts;
    int r = read_clock(clk, &ts);
    if (r) return r;
    return copy_to_user(uts, &ts, sizeof ts) ? -EFAULT : 0;
}

int64_t sys_clock_getres(int clk, struct timespec_k *uts)
{
    struct timespec_k ts;
    if (read_clock(clk, &ts)) return -EINVAL;
    struct timespec_k res = { 0, 1 };
    if (clk == CLOCK_PROCESS_CPUTIME_ID || clk == CLOCK_THREAD_CPUTIME_ID ||
        clk == CLOCK_REALTIME_COARSE || clk == CLOCK_MONOTONIC_COARSE)
        res.nsec = (int64_t)NS_PER_TICK;
    if (uts && copy_to_user(uts, &res, sizeof res)) return -EFAULT;
    return 0;
}

struct timeval_k { int64_t sec, usec; };

int64_t sys_gettimeofday(struct timeval_k *utv, void *utz)
{
    if (utv) {
        struct timespec_k ts;
        clock_realtime(&ts);
        struct timeval_k tv = { ts.sec, ts.nsec / 1000 };
        if (copy_to_user(utv, &tv, sizeof tv)) return -EFAULT;
    }
    if (utz) {
        int32_t tz[2] = { 0, 0 };   /* UTC, no DST */
        if (copy_to_user(utz, tz, sizeof tz)) return -EFAULT;
    }
    return 0;
}

int64_t sys_time(int64_t *ut)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    if (ut && put_user(ts.sec, ut)) return -EFAULT;
    return ts.sec;
}

int64_t sys_settimeofday(const void *tv, const void *tz) { return -EPERM; }
int64_t sys_clock_settime(int clk, const void *ts) { return -EPERM; }

/* ---- sleeping ---- */

/* Sleep until the monotonic clock reaches `deadline`.  0, or -EINTR when
 * a signal arrived first. */
static int sleep_until(uint64_t deadline)
{
    struct task *t = current;
    for (;;) {
        uint64_t now = clock_monotonic_ns();
        if (now >= deadline) return 0;
        uint64_t ticks = (deadline - now + NS_PER_TICK - 1) / NS_PER_TICK;
        cli();
        t->state = TASK_SLEEPING;
        if (signal_pending(t)) {
            t->state = TASK_RUNNING;
            sti();
            return -EINTR;
        }
        schedule_timeout(ticks);
        sti();
    }
}

int sleep_ns(uint64_t ns, uint64_t *left_ns)
{
    uint64_t deadline = clock_monotonic_ns() + ns;
    int r = sleep_until(deadline);
    if (left_ns) {
        uint64_t now = clock_monotonic_ns();
        *left_ns = now < deadline ? deadline - now : 0;
    }
    return r;
}

/* restart_syscall after a stop or an ignored signal: carry on to the same
 * deadline (arg[0]), then report through arg[1] as nanosleep would. */
static int64_t nanosleep_restart(struct restart_block *rb)
{
    uint64_t deadline = rb->arg[0];
    struct timespec_k *urem = (struct timespec_k *)rb->arg[1];
    if (sleep_until(deadline) == 0) return 0;
    if (urem) {
        uint64_t now = clock_monotonic_ns();
        struct timespec_k rem = ns_to_ts(now < deadline ? deadline - now : 0);
        if (copy_to_user(urem, &rem, sizeof rem)) return -EFAULT;
    }
    rb->fn = nanosleep_restart;                 /* interrupted again: same deadline */
    return -ERESTART_RESTARTBLOCK;
}

static int64_t do_nanosleep(uint64_t deadline, struct timespec_k *urem)
{
    if (sleep_until(deadline) == 0) return 0;
    if (urem) {
        uint64_t now = clock_monotonic_ns();
        struct timespec_k rem = ns_to_ts(now < deadline ? deadline - now : 0);
        if (copy_to_user(urem, &rem, sizeof rem)) return -EFAULT;
    }
    struct restart_block *rb = &current->restart;
    rb->fn = nanosleep_restart;
    rb->arg[0] = deadline;
    rb->arg[1] = (uint64_t)urem;
    return -ERESTART_RESTARTBLOCK;              /* EINTR if a handler runs */
}

static int get_ts(const struct timespec_k *uts, struct timespec_k *ts)
{
    if (copy_from_user(ts, uts, sizeof *ts)) return -EFAULT;
    if (ts->sec < 0 || ts->nsec < 0 || ts->nsec >= (int64_t)NSEC_PER_SEC) return -EINVAL;
    return 0;
}

static uint64_t ts_ns(const struct timespec_k *ts)
{
    if ((uint64_t)ts->sec > UINT64_MAX / NSEC_PER_SEC - 1) return UINT64_MAX / 2;
    return (uint64_t)ts->sec * NSEC_PER_SEC + (uint64_t)ts->nsec;
}

int64_t sys_nanosleep(const struct timespec_k *ureq, struct timespec_k *urem)
{
    struct timespec_k ts;
    int r = get_ts(ureq, &ts);
    if (r) return r;
    return do_nanosleep(clock_monotonic_ns() + ts_ns(&ts), urem);
}

int64_t sys_clock_nanosleep(int clk, int flags, const struct timespec_k *ureq, struct timespec_k *urem)
{
    struct timespec_k ts;
    int r = get_ts(ureq, &ts);
    if (r) return r;
    if (clk == CLOCK_PROCESS_CPUTIME_ID || clk == CLOCK_THREAD_CPUTIME_ID) return -ENOTSUP;
    struct timespec_k now;
    if (read_clock(clk, &now)) return -EINVAL;
    uint64_t deadline;
    if (flags & TIMER_ABSTIME) {
        /* Convert an absolute time on clk into a monotonic deadline. */
        int64_t delta = (int64_t)ts_ns(&ts) - (int64_t)ts_ns(&now);
        deadline = clock_monotonic_ns() + (delta > 0 ? (uint64_t)delta : 0);
        urem = NULL;                            /* absolute sleeps report no remainder */
    } else {
        deadline = clock_monotonic_ns() + ts_ns(&ts);
    }
    int64_t res = do_nanosleep(deadline, urem);
    /* clock_nanosleep returns the error instead of setting errno. */
    return res;
}

int64_t sys_restart_syscall(void)
{
    struct restart_block *rb = &current->restart;
    if (!rb->fn) return -EINTR;
    int64_t (*fn)(struct restart_block *) = rb->fn;
    rb->fn = NULL;
    return fn(rb);
}

/* ---- interval timers (ITIMER_REAL only) ---- */

struct itimerval_k { struct timeval_k interval, value; };
#define ITIMER_REAL 0

static uint64_t tv_ns(const struct timeval_k *tv)
{
    return (uint64_t)tv->sec * NSEC_PER_SEC + (uint64_t)tv->usec * 1000;
}

static struct timeval_k ns_tv(uint64_t ns)
{
    return (struct timeval_k){ (int64_t)(ns / NSEC_PER_SEC), (int64_t)((ns % NSEC_PER_SEC) / 1000) };
}

static void itimer_get(struct tgroup *g, struct itimerval_k *v)
{
    uint64_t left = 0;
    if (ktimer_pending(&g->real_timer)) {
        uint64_t now = jiffies, exp = g->real_timer.expires;
        left = (exp > now ? exp - now : 1) * NS_PER_TICK;
    }
    v->value = ns_tv(left);
    v->interval = ns_tv(g->real_interval_ns);
}

int64_t sys_getitimer(int which, struct itimerval_k *uv)
{
    if (which < 0 || which > 2) return -EINVAL;
    struct itimerval_k v;
    memset(&v, 0, sizeof v);
    if (which == ITIMER_REAL) itimer_get(current->group, &v);
    return copy_to_user(uv, &v, sizeof v) ? -EFAULT : 0;
}

int64_t sys_setitimer(int which, const struct itimerval_k *unew, struct itimerval_k *uold)
{
    if (which < 0 || which > 2) return -EINVAL;
    if (which != ITIMER_REAL) return -EINVAL;           /* VIRTUAL/PROF: not yet */
    struct itimerval_k nw, old;
    memset(&nw, 0, sizeof nw);
    if (unew && copy_from_user(&nw, unew, sizeof nw)) return -EFAULT;
    if (nw.value.usec < 0 || nw.value.usec >= 1000000 || nw.interval.usec < 0 ||
        nw.interval.usec >= 1000000 || nw.value.sec < 0 || nw.interval.sec < 0)
        return -EINVAL;
    struct tgroup *g = current->group;
    itimer_get(g, &old);
    if (unew) {
        ktimer_cancel(&g->real_timer);
        g->real_interval_ns = tv_ns(&nw.interval);
        uint64_t ns = tv_ns(&nw.value);
        if (ns) ktimer_arm(&g->real_timer, (ns + NS_PER_TICK - 1) / NS_PER_TICK);
    }
    if (uold && copy_to_user(uold, &old, sizeof old)) return -EFAULT;
    return 0;
}

int64_t sys_alarm(uint32_t secs)
{
    struct tgroup *g = current->group;
    struct itimerval_k old;
    itimer_get(g, &old);
    ktimer_cancel(&g->real_timer);
    g->real_interval_ns = 0;
    if (secs) ktimer_arm(&g->real_timer, (uint64_t)secs * HZ);
    /* Round up, and never report 0 for a pending alarm. */
    int64_t left = old.value.sec + (old.value.usec >= 500000 || (old.value.sec == 0 && old.value.usec) ? 1 : 0);
    return left;
}
