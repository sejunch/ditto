/*
 * sched: nice values and scheduling policies, as Linux programs use them.
 *
 * setpriority, getpriority and nice (per thread, as Linux applies them),
 * the policies SCHED_OTHER, FIFO, RR, BATCH and IDLE through
 * sched_setscheduler and sched_setattr, what fork passes on (and what
 * SCHED_RESET_ON_FORK takes away), /proc/PID/stat's priority fields, the
 * rules for a user without CAP_SYS_NICE (RLIMIT_NICE, RLIMIT_RTPRIO, other
 * users' tasks), and that nice values really change the CPU's share.
 * musl's sched_setscheduler family only says ENOSYS (the calls are per
 * thread on Linux), so they are made directly, as glibc does.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "ulimits.h"

#include <grp.h>
#include <pthread.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

#ifndef SCHED_RESET_ON_FORK
#define SCHED_RESET_ON_FORK 0x40000000
#endif

static int setsched(pid_t pid, int policy, int prio)
{
    return (int)syscall(SYS_sched_setscheduler, pid, policy, &prio);
}

static int getsched(pid_t pid) { return (int)syscall(SYS_sched_getscheduler, pid); }

static int getparam(pid_t pid)
{
    int p = -1;
    return syscall(SYS_sched_getparam, pid, &p) < 0 ? -1 : p;
}

static int gettid_(void) { return (int)syscall(SYS_gettid); }

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* /proc/self/stat field n (1-based, as proc(5) numbers them) */
static long stat_field(int n)
{
    FILE *f = fopen("/proc/thread-self/stat", "r");
    if (!f) return -9999;
    char buf[1024];
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = 0;
    char *p = strrchr(buf, ')');
    if (!p) return -9999;
    p += 2;                         /* field 3 starts here */
    for (int i = 3; i < n; i++) {
        p = strchr(p, ' ');
        if (!p) return -9999;
        p++;
    }
    return strtol(p, NULL, 10);
}

/* Run fn in a child; its exit status (0: passed). */
static int in_child(int (*fn)(void))
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) _exit(fn());
    int st;
    if (pid < 0 || waitpid(pid, &st, 0) != pid) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static volatile int thread_nice = -100, thread_tid;

static void *nice_thread(void *arg)
{
    (void)arg;
    thread_tid = gettid_();
    if (setpriority(PRIO_PROCESS, (id_t)thread_tid, 12) == 0) thread_nice = getpriority(PRIO_PROCESS, 0);
    return NULL;
}

T(nice_values_belong_to_threads)
{
    CHECK_EQ(getpriority(PRIO_PROCESS, 0), 0);
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, 5), 0);
    CHECK_EQ(getpriority(PRIO_PROCESS, 0), 5);
    errno = 0;
    CHECK_EQ(nice(2), 7);
    CHECK_EQ(stat_field(18), 27);   /* priority: 20 + nice */
    CHECK_EQ(stat_field(19), 7);
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, 50), 0);  /* clamped */
    CHECK_EQ(getpriority(PRIO_PROCESS, 0), 19);
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, 7), 0);
    /* another thread's value is its own */
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, nice_thread, NULL), 0);
    pthread_join(th, NULL);
    CHECK_EQ(thread_nice, 12);
    CHECK_EQ(getpriority(PRIO_PROCESS, 0), 7);
    /* a new thread starts with its creator's */
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, 0), 0);
    CHECK_ERR(getpriority(PRIO_PROCESS, 999999), ESRCH);
    CHECK_ERR(setpriority(7, 0, 0), EINVAL);
}

T(policies_and_their_priorities)
{
    CHECK_EQ(sched_get_priority_min(SCHED_FIFO), 1);
    CHECK_EQ(sched_get_priority_max(SCHED_FIFO), 99);
    CHECK_EQ(sched_get_priority_max(SCHED_RR), 99);
    CHECK_EQ(sched_get_priority_max(SCHED_OTHER), 0);
    CHECK_EQ(sched_get_priority_min(SCHED_IDLE), 0);
    CHECK_ERR(sched_get_priority_max(42), EINVAL);
    CHECK_EQ(getsched(0), SCHED_OTHER);
    CHECK_EQ(setsched(0, SCHED_FIFO, 10), 0);
    CHECK_EQ(getsched(0), SCHED_FIFO);
    CHECK_EQ(getparam(0), 10);
    CHECK_EQ(stat_field(18), -11);  /* -1 - rt_priority */
    CHECK_EQ(stat_field(40), 10);
    CHECK_EQ(stat_field(41), SCHED_FIFO);
    struct timespec ts;
    CHECK_EQ(sched_rr_get_interval(0, &ts), 0);
    CHECK(ts.tv_sec == 0 && ts.tv_nsec == 0);
    CHECK_EQ(setsched(0, SCHED_RR, 20), 0);
    CHECK_EQ(getsched(0), SCHED_RR);
    CHECK_EQ(sched_rr_get_interval(0, &ts), 0);
    CHECK(ts.tv_sec == 0 && ts.tv_nsec == 100000000);
    int p = 30;
    CHECK_EQ(syscall(SYS_sched_setparam, 0, &p), 0);
    CHECK_EQ(getparam(0), 30);
    CHECK_ERR(setsched(0, SCHED_FIFO, 0), EINVAL);
    CHECK_ERR(setsched(0, SCHED_FIFO, 100), EINVAL);
    CHECK_ERR(setsched(0, SCHED_OTHER, 5), EINVAL);
    CHECK_ERR(setsched(0, 7, 0), EINVAL);
    CHECK_ERR(setsched(-1, SCHED_OTHER, 0), EINVAL);
    CHECK_ERR(setsched(999999, SCHED_OTHER, 0), ESRCH);
    CHECK_EQ(setsched(0, SCHED_BATCH, 0), 0);
    CHECK_EQ(getsched(0), SCHED_BATCH);
    CHECK_EQ(setsched(0, SCHED_IDLE, 0), 0);
    CHECK_EQ(getsched(0), SCHED_IDLE);
    CHECK_EQ(setsched(0, SCHED_OTHER, 0), 0);
    CHECK_EQ(getsched(0), SCHED_OTHER);
    CHECK_EQ(getparam(0), 0);
    CHECK_EQ(stat_field(40), 0);
}

/* struct sched_attr as Linux defines it (SCHED_ATTR_SIZE_VER1) */
struct sattr {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime, deadline, period;
    uint32_t util_min, util_max;
};

T(sched_setattr_and_getattr)
{
    struct sattr a = { .size = 48, .policy = SCHED_OTHER, .nice = 6 };
    CHECK_EQ(syscall(SYS_sched_setattr, 0, &a, 0), 0);
    CHECK_EQ(getpriority(PRIO_PROCESS, 0), 6);
    struct sattr g;
    memset(&g, 0xff, sizeof g);
    CHECK_EQ(syscall(SYS_sched_getattr, 0, &g, sizeof g, 0), 0);
    CHECK_EQ(g.policy, SCHED_OTHER);
    CHECK_EQ(g.nice, 6);
    CHECK_EQ(g.priority, 0);
    a = (struct sattr){ .size = 48, .policy = SCHED_RR, .priority = 15, .flags = 1 /* RESET_ON_FORK */ };
    CHECK_EQ(syscall(SYS_sched_setattr, 0, &a, 0), 0);
    CHECK_EQ(getsched(0), SCHED_RR | SCHED_RESET_ON_FORK);
    CHECK_EQ(syscall(SYS_sched_getattr, 0, &g, 48, 0), 0);
    CHECK_EQ(g.priority, 15);
    CHECK_EQ(g.flags, 1);
    CHECK_EQ(g.nice, 6);            /* kept while real-time */
    a = (struct sattr){ .size = 48, .policy = 6 /* SCHED_DEADLINE */ };
    CHECK_ERR(syscall(SYS_sched_setattr, 0, &a, 0), EINVAL);
    CHECK_ERR(syscall(SYS_sched_getattr, 0, &g, 16, 0), EINVAL);
    a = (struct sattr){ .size = 48, .policy = SCHED_OTHER, .nice = 0 };
    CHECK_EQ(syscall(SYS_sched_setattr, 0, &a, 0), 0);
    CHECK_EQ(getsched(0), SCHED_OTHER);
    CHECK_EQ(getpriority(PRIO_PROCESS, 0), 0);
}

static int child_report(void)
{
    /* policy, parameter and nice value, as one number */
    int s = getsched(0);
    return (s & SCHED_RESET_ON_FORK ? 100 : 0) + (s & 0xff) * 10 + (getparam(0) == 10) + 2 * (getpriority(PRIO_PROCESS, 0) == 0);
}

static volatile int thr_policy = -1;
static void *policy_thread(void *arg)
{
    (void)arg;
    thr_policy = getsched(0) * 100 + getparam(0);
    return NULL;
}

T(fork_passes_policies_on_unless_reset)
{
    CHECK_EQ(setsched(0, SCHED_FIFO, 10), 0);
    CHECK_EQ(in_child(child_report), SCHED_FIFO * 10 + 1 + 2);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, policy_thread, NULL), 0);
    pthread_join(th, NULL);
    CHECK_EQ(thr_policy, SCHED_FIFO * 100 + 10);
    /* reset on fork: the child is SCHED_OTHER, nice 0 instead of -5,
     * without the flag */
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, -5), 0);
    CHECK_EQ(setsched(0, SCHED_FIFO | SCHED_RESET_ON_FORK, 10), 0);
    CHECK_EQ(in_child(child_report), SCHED_OTHER * 10 + 0 + 2);
    /* a nicer value than 0 stays */
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, 5), 0);
    CHECK_EQ(in_child(child_report), SCHED_OTHER * 10);
    CHECK_EQ(setsched(0, SCHED_OTHER, 0), 0);
    CHECK_EQ(setpriority(PRIO_PROCESS, 0, 0), 0);
    CHECK_EQ(in_child(child_report), SCHED_OTHER * 10 + 2);
}

/* As user 1000 with RLIMIT_NICE 25 (down to nice -5) and RLIMIT_RTPRIO 10. */
static int unprivileged(void)
{
    struct rlimit nl = { 25, 25 }, rl = { 10, 10 };
    if (setrlimit(RLIMIT_NICE, &nl) || setrlimit(RLIMIT_RTPRIO, &rl)) return 1;
    if (setpgid(0, 0) || setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000)) return 2;
    int fails = 0;
#define WANT(c) do { if (!(c)) { printf("    unprivileged: %s failed (errno %d)\n", #c, errno); fails++; } } while (0)
    WANT(setpriority(PRIO_PROCESS, 0, 3) == 0);
    WANT(setpriority(PRIO_PROCESS, 0, -5) == 0);
    errno = 0;
    WANT(setpriority(PRIO_PROCESS, 0, -6) == -1 && errno == EACCES);
    WANT(getpriority(PRIO_PROCESS, 0) == -5);
    /* another user's task: may look, not change */
    WANT(getpriority(PRIO_PROCESS, 1) >= -20);
    errno = 0;
    WANT(setpriority(PRIO_PROCESS, 1, 5) == -1 && errno == EPERM);
    errno = 0;
    WANT(setsched(1, SCHED_OTHER, 0) == -1 && errno == EPERM);
    /* real time up to RLIMIT_RTPRIO */
    WANT(setsched(0, SCHED_FIFO, 5) == 0);
    WANT(setsched(0, SCHED_RR, 10) == 0);
    errno = 0;
    WANT(setsched(0, SCHED_FIFO, 11) == -1 && errno == EPERM);
    /* the reset flag, once set, stays without the capability */
    WANT(setsched(0, SCHED_FIFO | SCHED_RESET_ON_FORK, 5) == 0);
    errno = 0;
    WANT(setsched(0, SCHED_FIFO, 5) == -1 && errno == EPERM);
    WANT(setsched(0, SCHED_OTHER | SCHED_RESET_ON_FORK, 0) == 0);
    WANT(setsched(0, SCHED_IDLE | SCHED_RESET_ON_FORK, 0) == 0);
    WANT(setsched(0, SCHED_OTHER | SCHED_RESET_ON_FORK, 0) == 0);
    /* PRIO_USER: every task of this user, which is this one */
    WANT(setpriority(PRIO_USER, 0, 4) == 0);
    WANT(getpriority(PRIO_PROCESS, 0) == 4);
    WANT(getpriority(PRIO_USER, 1000) == 4);
    WANT(setpriority(PRIO_PGRP, 0, 6) == 0);
    WANT(getpriority(PRIO_PGRP, 0) == 6);
    /* with no limits at all: nicer only, and no real time */
    struct rlimit zero = { 0, 0 };
    WANT(setrlimit(RLIMIT_NICE, &zero) == 0 && setrlimit(RLIMIT_RTPRIO, &zero) == 0);
    WANT(setpriority(PRIO_PROCESS, 0, 8) == 0);
    errno = 0;
    WANT(setpriority(PRIO_PROCESS, 0, 7) == -1 && errno == EACCES);
    errno = 0;
    WANT(setsched(0, SCHED_FIFO | SCHED_RESET_ON_FORK, 1) == -1 && errno == EPERM);
    return fails ? 10 + fails : 0;
}

T(unprivileged_users_follow_the_limits)
{
    CHECK_EQ(in_child(unprivileged), 0);
}

/* The desktop's user, as Ditto's logins set it up from
 * /etc/security/limits.d/audio.conf: the audio group may have real time
 * up to 95 and nice values down to -19. */
static int desktop_user(void)
{
    if (apply_user_limits_for("user", 1000) < 0) return 1;
    struct rlimit rl;
    if (getrlimit(RLIMIT_RTPRIO, &rl) || rl.rlim_cur != 95 || rl.rlim_max != 95) return 2;
    if (getrlimit(RLIMIT_NICE, &rl) || rl.rlim_cur != 39) return 3;
    gid_t g = 29;
    if (setgroups(1, &g) || setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000)) return 4;
    if (setsched(0, SCHED_FIFO, 20)) return 5;
    errno = 0;
    if (setsched(0, SCHED_FIFO, 96) != -1 || errno != EPERM) return 6;
    if (setsched(0, SCHED_OTHER, 0) || setpriority(PRIO_PROCESS, 0, -19)) return 7;
    errno = 0;
    if (setpriority(PRIO_PROCESS, 0, -20) != -1 || errno != EACCES) return 8;
    return 0;
}

T(the_desktop_user_may_have_real_time)
{
    if (access("/etc/security/limits.d/audio.conf", F_OK) != 0 || !getpwnam("user")) {
        printf("    no audio.conf or no user 1000 in this image: skipped\n");
        return;
    }
    CHECK_EQ(in_child(desktop_user), 0);
}

/* A child pinned to CPU 0 at a nice value, spinning until the time;
 * writes how far it got. */
static void share_child(int fd, int nice_v, double until)
{
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(0, &s);
    sched_setaffinity(0, sizeof s, &s);
    setpriority(PRIO_PROCESS, 0, nice_v);
    uint64_t n = 0;
    while (now() < until)
        for (int i = 0; i < 1000; i++) {
            __asm__ volatile("" ::: "memory");
            n++;
        }
    if (write(fd, &n, sizeof n) != sizeof n) _exit(1);
    _exit(0);
}

T(nice_values_change_cpu_shares)
{
    int p[2][2];
    CHECK(pipe(p[0]) == 0 && pipe(p[1]) == 0);
    double until = now() + 1.2;
    fflush(stdout);
    pid_t a = fork();
    if (a == 0) share_child(p[0][1], 0, until);
    pid_t b = fork();
    if (b == 0) share_child(p[1][1], 10, until);
    uint64_t na = 0, nb = 0;
    CHECK(read(p[0][0], &na, sizeof na) == sizeof na);
    CHECK(read(p[1][0], &nb, sizeof nb) == sizeof nb);
    waitpid(a, NULL, 0);
    waitpid(b, NULL, 0);
    for (int i = 0; i < 2; i++) close(p[i][0]), close(p[i][1]);
    printf("    nice 0 : nice 10 = %.1f : 1 (1024 : 110 is 9.3 : 1)\n", nb ? (double)na / nb : 0.0);
    CHECK(nb > 0);
    CHECK(na > 5 * nb && na < 16 * nb);
}

T_MAIN("sched",
       TCASE(nice_values_belong_to_threads),
       TCASE(policies_and_their_priorities),
       TCASE(sched_setattr_and_getattr),
       TCASE(fork_passes_policies_on_unless_reset),
       TCASE(unprivileged_users_follow_the_limits),
       TCASE(the_desktop_user_may_have_real_time),
       TCASE(nice_values_change_cpu_shares))
