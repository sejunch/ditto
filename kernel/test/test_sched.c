/* Unit tests: threads, wait queues, mutexes, sleeping.  SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/sched.h>
#include <kernel/wait.h>
#include <kernel/time.h>

static struct wait_queue pp_wq = WAIT_QUEUE_INIT(pp_wq);
static volatile int pp_turn, pp_count;
static struct completion pp_done;

static void ping(void *arg)
{
    int me = (int)(uintptr_t)arg;
    for (int i = 0; i < 50; i++) {
        wait_event(&pp_wq, pp_turn == me);
        pp_count++;
        pp_turn = !me;
        wake_up(&pp_wq);
    }
    complete(&pp_done);
}

KTEST(threads_ping_pong)
{
    completion_init(&pp_done);
    pp_turn = 0;
    pp_count = 0;
    KEXPECT(kthread_run(ping, (void *)0, "ping") != NULL);
    KEXPECT(kthread_run(ping, (void *)1, "pong") != NULL);
    wait_for_completion(&pp_done);
    wait_for_completion(&pp_done);
    KEXPECT_EQ(pp_count, 100);
}

static struct mutex mtx = MUTEX_INIT(mtx);
static volatile int shared_counter;
static struct completion mtx_done;

static void contend(void *arg)
{
    for (int i = 0; i < 200; i++) {
        mutex_lock(&mtx);
        int v = shared_counter;
        if (i % 7 == 0) yield();        /* hold the lock across a switch */
        shared_counter = v + 1;
        mutex_unlock(&mtx);
    }
    complete(&mtx_done);
}

KTEST(mutex_protects_across_switches)
{
    completion_init(&mtx_done);
    shared_counter = 0;
    for (int i = 0; i < 4; i++) KEXPECT(kthread_run(contend, NULL, "contend") != NULL);
    for (int i = 0; i < 4; i++) wait_for_completion(&mtx_done);
    KEXPECT_EQ(shared_counter, 800);
}

KTEST(msleep_duration)
{
    uint64_t t0 = clock_monotonic_ns();
    msleep(40);
    uint64_t dt = clock_monotonic_ns() - t0;
    KEXPECT(dt >= 36 * NSEC_PER_MSEC);  /* a tick of rounding at most */
    KEXPECT(dt < 400 * NSEC_PER_MSEC);
}

static volatile uint64_t spin_progress[2];
static volatile bool spin_stop;
static struct completion spin_done;

static void spinner(void *arg)
{
    int me = (int)(uintptr_t)arg;
    while (!spin_stop) {
        spin_progress[me]++;
        cond_resched();
    }
    complete(&spin_done);
}

KTEST(cpu_bound_tasks_share_fairly)
{
    completion_init(&spin_done);
    spin_stop = false;
    spin_progress[0] = spin_progress[1] = 0;
    kthread_run(spinner, (void *)0, "spin0");
    kthread_run(spinner, (void *)1, "spin1");
    msleep(200);
    spin_stop = true;
    wait_for_completion(&spin_done);
    wait_for_completion(&spin_done);
    uint64_t a = spin_progress[0], b = spin_progress[1];
    KEXPECT(a > 0 && b > 0);
    /* Equal slices: neither should get more than about 3x the other. */
    KEXPECT(a < 3 * b && b < 3 * a);
}

static volatile uint64_t woke_at_ns, hog_stop;
static struct completion lat_done;

static void sleeper(void *arg)
{
    msleep(20);
    woke_at_ns = clock_monotonic_ns();
    complete(&lat_done);
}

static void hog(void *arg)
{
    while (!hog_stop) cond_resched();
    complete(&lat_done);
}

KTEST(woken_task_runs_before_cpu_hogs)
{
    /* A sleeper that wakes while two hogs run must go to the front of the
     * deck: it runs within one slice, not after both hogs' turns. */
    completion_init(&lat_done);
    hog_stop = 0;
    woke_at_ns = 0;
    kthread_run(hog, NULL, "hog0");
    kthread_run(hog, NULL, "hog1");
    uint64_t start = clock_monotonic_ns();
    kthread_run(sleeper, NULL, "sleeper");
    wait_for_completion(&lat_done);
    hog_stop = 1;
    wait_for_completion(&lat_done);
    wait_for_completion(&lat_done);
    uint64_t delay = woke_at_ns - start;
    KEXPECT(delay >= 16 * NSEC_PER_MSEC);
    /* 20 ms sleep + at most one 16 ms slice + slack for emulation. */
    KEXPECT(delay < 120 * NSEC_PER_MSEC);
}
