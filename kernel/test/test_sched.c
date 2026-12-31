/* Unit tests: threads, wait queues, mutexes, sleeping.  SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/sched.h>
#include <kernel/wait.h>
#include <kernel/time.h>
#include <kernel/printk.h>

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

/* ---- priorities: weights, real time, the throttle ---- */

/* Spinners that count until told to stop, at the policies given. */
static volatile uint64_t pr_count[2];
static volatile bool pr_stop;
static volatile uint64_t pr_until_ns;   /* real-time spinners stop themselves then */
static struct completion pr_done;
static bool pr_keep_throttle;        /* the others run without it, to measure only their policies */

static void pr_spin(void *arg)
{
    int me = (int)(uintptr_t)arg & 1;
    while (!pr_stop && (!pr_until_ns || clock_monotonic_ns() < pr_until_ns)) {
        pr_count[me]++;
        cond_resched();
    }
    complete(&pr_done);
}

/* Two spinners at (policy, rt priority, nice) each, for ms; their counts. */
static void pr_race(int p0, int r0, int n0, int p1, int r1, int n1, uint64_t ms, uint64_t out[2])
{
    completion_init(&pr_done);
    pr_stop = false;
    pr_count[0] = pr_count[1] = 0;
    bool rt = policy_is_rt(p0) || policy_is_rt(p1);
    /* real-time spinners would keep this thread from stopping them */
    pr_until_ns = rt ? clock_monotonic_ns() + ms * NSEC_PER_MSEC : 0;
    int64_t runtime = sched_rt_runtime_us;
    if (!pr_keep_throttle) sched_set_rt_bandwidth(-1, sched_rt_period_us);
    struct task *a = kthread_create(pr_spin, (void *)0, "prio0");
    struct task *b = kthread_create(pr_spin, (void *)1, "prio1");
    sched_set_policy(a, p0, r0, n0, false);
    sched_set_policy(b, p1, r1, n1, false);
    /* both woken before either runs: above them for that moment */
    int my_policy = current->policy, my_prio = current->rt_priority;
    sched_set_policy(current, SCHED_FIFO, MAX_RT_PRIO, current->nice, false);
    wake_up_new(a);
    wake_up_new(b);
    sched_set_policy(current, my_policy, my_prio, current->nice, false);
    if (!rt) {
        msleep(ms);
        pr_stop = true;
    }
    wait_for_completion(&pr_done);
    wait_for_completion(&pr_done);
    pr_stop = true;
    out[0] = pr_count[0];
    out[1] = pr_count[1];
    pr_until_ns = 0;
    sched_set_rt_bandwidth(runtime, sched_rt_period_us);
}

KTEST(nice_weights_give_cpu_shares)
{
    KEXPECT_EQ(nice_to_weight(0), 1024);
    KEXPECT_EQ(nice_to_weight(-20), 88761);
    KEXPECT_EQ(nice_to_weight(19), 15);
    uint64_t c[2];
    /* nice 0 against nice 5: 1024 / 335, about 3 to 1 */
    pr_race(SCHED_NORMAL, 0, 0, SCHED_NORMAL, 0, 5, 600, c);
    KEXPECT(c[0] > 0 && c[1] > 0);
    KEXPECT(c[0] > 2 * c[1] && c[0] < 5 * c[1]);
    /* nice 0 against nice 10: 1024 / 110, about 9 to 1 */
    pr_race(SCHED_NORMAL, 0, 0, SCHED_NORMAL, 0, 10, 800, c);
    KEXPECT(c[1] > 0);
    KEXPECT(c[0] > 5 * c[1] && c[0] < 16 * c[1]);
    printk("ktest: nice 0 : nice 10 = %lu : %lu (%lu.%lu to 1, 9.3 expected)\n", c[0], c[1], c[0] / (c[1] ? c[1] : 1),
           c[0] * 10 / (c[1] ? c[1] : 1) % 10);
    /* nice -5 against nice 0: the better nice value gets more */
    pr_race(SCHED_NORMAL, 0, -5, SCHED_NORMAL, 0, 0, 600, c);
    KEXPECT(c[0] > 2 * c[1] && c[0] < 5 * c[1]);
    /* SCHED_IDLE against nice 0: next to nothing */
    pr_race(SCHED_NORMAL, 0, 0, SCHED_IDLE, 0, 0, 600, c);
    KEXPECT(c[0] > 50 * c[1]);
    /* equal nice values still share equally */
    pr_race(SCHED_NORMAL, 0, 3, SCHED_NORMAL, 0, 3, 400, c);
    KEXPECT(c[0] < 3 * c[1] && c[1] < 3 * c[0]);
}

KTEST(fifo_runs_before_normal_tasks)
{
    uint64_t c[2];
    /* for 300 ms the FIFO spinner leaves the normal one nothing */
    pr_race(SCHED_FIFO, 10, 0, SCHED_NORMAL, 0, 0, 300, c);
    KEXPECT(c[0] > 0);
    KEXPECT(c[1] * 50 < c[0]);
    /* and a higher real-time priority comes first */
    pr_race(SCHED_FIFO, 10, 0, SCHED_FIFO, 20, 0, 300, c);
    KEXPECT(c[0] * 50 < c[1]);
}

KTEST(rr_tasks_of_one_priority_take_turns)
{
    uint64_t c[2];
    /* 100 ms slices over 800 ms: each gets a good part */
    pr_race(SCHED_RR, 5, 0, SCHED_RR, 5, 0, 800, c);
    KEXPECT(c[0] > 0 && c[1] > 0);
    KEXPECT(c[0] < 4 * c[1] && c[1] < 4 * c[0]);
    /* FIFO of the same priority does not give way */
    pr_race(SCHED_FIFO, 5, 0, SCHED_FIFO, 5, 0, 300, c);
    KEXPECT(c[0] == 0 || c[1] == 0 || c[0] > 20 * c[1] || c[1] > 20 * c[0]);
}

KTEST(rt_throttle_leaves_time_for_normal_tasks)
{
    extern uint64_t rt_throttle_count;
    uint64_t before = rt_throttle_count, c[2];
    pr_keep_throttle = true;
    /* a runaway FIFO loop with 80 ms of every 100: the normal spinner
     * gets the other 20 */
    int64_t runtime = sched_rt_runtime_us, period = sched_rt_period_us;
    sched_set_rt_bandwidth(80000, 100000);
    pr_race(SCHED_FIFO, 50, 0, SCHED_NORMAL, 0, 0, 1000, c);
    sched_set_rt_bandwidth(runtime, period);
    printk("ktest: rt throttle 80/100: fifo %lu normal %lu (%lu%%, 25 expected), throttled %lu times\n", c[0], c[1],
           c[1] * 100 / (c[0] ? c[0] : 1), rt_throttle_count - before);
    KEXPECT(rt_throttle_count > before);
    KEXPECT(c[1] > 0);
    KEXPECT(c[1] * 100 > c[0] * 8);         /* 25% expected */
    KEXPECT(c[1] * 100 < c[0] * 45);
    /* the default, 950 ms of each second, over more than two seconds */
    before = rt_throttle_count;
    pr_race(SCHED_FIFO, 50, 0, SCHED_NORMAL, 0, 0, 2100, c);
    pr_keep_throttle = false;
    printk("ktest: rt throttle 950/1000: fifo %lu normal %lu (%lu.%lu%%, 5.3 expected)\n", c[0], c[1],
           c[1] * 100 / (c[0] ? c[0] : 1), c[1] * 1000 / (c[0] ? c[0] : 1) % 10);
    KEXPECT(rt_throttle_count > before);
    KEXPECT(c[1] * 1000 > c[0] * 15);       /* 50 ms or more of 2 s */
    KEXPECT(c[1] * 100 < c[0] * 15);
}

/* How late a woken task runs while two normal tasks spin. */
static volatile uint64_t lat_max_ns;
static volatile bool lat_hog_stop;
static struct completion lat2_done;

static void lat_hog(void *arg)
{
    while (!lat_hog_stop) cond_resched();
    complete(&lat2_done);
}

static void lat_waker(void *arg)
{
    uint64_t worst = 0;
    for (int i = 0; i < 20; i++) {
        uint64_t due = clock_monotonic_ns() + 7 * NSEC_PER_MSEC;
        current->state = TASK_UNINTERRUPTIBLE;
        while (!schedule_until_ns(due)) current->state = TASK_UNINTERRUPTIBLE;
        uint64_t late = clock_monotonic_ns() - due;
        if (late > worst) worst = late;
    }
    lat_max_ns = worst;
    complete(&lat2_done);
}

static uint64_t wake_latency(int policy, int prio, int nice)
{
    completion_init(&lat2_done);
    lat_hog_stop = false;
    kthread_run(lat_hog, NULL, "lathog0");
    kthread_run(lat_hog, NULL, "lathog1");
    struct task *w = kthread_create(lat_waker, NULL, "latwake");
    sched_set_policy(w, policy, prio, nice, false);
    wake_up_new(w);
    wait_for_completion(&lat2_done);
    lat_hog_stop = true;
    wait_for_completion(&lat2_done);
    wait_for_completion(&lat2_done);
    return lat_max_ns;
}

KTEST(woken_rt_and_better_nice_tasks_preempt)
{
    /* With two hogs a woken task of the hogs' own weight may wait for the
     * running one's slice; a real-time one or one with a better nice value
     * takes the CPU at once (the next return from the timer interrupt). */
    uint64_t rt = wake_latency(SCHED_FIFO, 30, 0);
    uint64_t nice = wake_latency(SCHED_NORMAL, 0, -11);
    uint64_t same = wake_latency(SCHED_NORMAL, 0, 0);
    printk("ktest: worst wake-up delay behind two hogs: FIFO %lu us, nice -11 %lu us, nice 0 %lu us\n", rt / 1000,
           nice / 1000, same / 1000);
    KEXPECT(rt < 6 * NSEC_PER_MSEC);
    KEXPECT(nice < 6 * NSEC_PER_MSEC);
}

KTEST(policies_and_reset_on_fork)
{
    struct task *p = kthread_create(pr_spin, NULL, "forkp");
    struct task *c = kthread_create(pr_spin, NULL, "forkc");
    sched_set_policy(p, SCHED_RR, 7, -3, false);
    sched_fork(c, p);
    KEXPECT_EQ(c->policy, SCHED_RR);
    KEXPECT_EQ(c->rt_priority, 7);
    KEXPECT_EQ(c->nice, -3);
    sched_set_policy(p, SCHED_FIFO, 7, -3, true);
    sched_fork(c, p);
    KEXPECT_EQ(c->policy, SCHED_NORMAL);
    KEXPECT_EQ(c->rt_priority, 0);
    KEXPECT_EQ(c->nice, 0);
    KEXPECT(!c->reset_on_fork);
    KEXPECT_EQ(c->weight, 1024);
    sched_set_policy(p, SCHED_NORMAL, 0, 4, true);
    sched_fork(c, p);
    KEXPECT_EQ(c->nice, 4);             /* a nicer value stays */
    sched_set_policy(p, SCHED_IDLE, 0, 0, false);
    KEXPECT_EQ(p->weight, 3);
    /* never woken: let them go */
    task_free(p);
    task_free(c);
}
