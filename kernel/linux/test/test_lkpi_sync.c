/*
 * Unit tests for the linuxkpi's locks and waits: spinlocks and rwlocks,
 * mutexes, rw_semaphores and semaphores under contention from several
 * kernel threads, wait_event and its timeouts, completions, RCU and
 * kthread_stop.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/semaphore.h>
#include <linux/wait.h>
#include <linux/completion.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/ktime.h>

#define NTHREADS 4

/* Start n copies of fn(arg_i) and wait for all of them. */
static struct completion threads_done;
struct thread_arg { int id; void *data; };

static void run_threads(int (*fn)(void *), struct thread_arg *args, int n)
{
    init_completion(&threads_done);
    for (int i = 0; i < n; i++) {
        struct task_struct *t = kthread_run(fn, &args[i], "lkpitest%d", i);
        if (IS_ERR(t)) complete(&threads_done);
    }
    for (int i = 0; i < n; i++) wait_for_completion(&threads_done);
}

/* ---- spinlocks ---- */

static DEFINE_SPINLOCK(sp_lock);
static DEFINE_RWLOCK(rw_lock);
static volatile long sp_counter;

static int spin_worker(void *p)
{
    (void)p;
    for (int i = 0; i < 1000; i++) {
        unsigned long f;
        spin_lock_irqsave(&sp_lock, f);
        long v = sp_counter;
        if (i % 100 == 0) udelay(1);
        sp_counter = v + 1;
        spin_unlock_irqrestore(&sp_lock, f);
        write_lock(&rw_lock);
        sp_counter += 1;
        write_unlock(&rw_lock);
        if (i % 50 == 0) cond_resched();
    }
    complete(&threads_done);
    return 0;
}

KTEST(lkpi_spinlocks)
{
    struct thread_arg args[NTHREADS];
    sp_counter = 0;
    run_threads(spin_worker, args, NTHREADS);
    KEXPECT_EQ(sp_counter, 2 * 1000 * NTHREADS);
    KEXPECT(!spin_is_locked(&sp_lock));
    KEXPECT_EQ(preempt_count(), 0);
    spin_lock(&sp_lock);
    KEXPECT(in_atomic());
    KEXPECT(!spin_trylock(&sp_lock));
    spin_unlock(&sp_lock);
    KEXPECT(!in_atomic());
    spin_lock_bh(&sp_lock);
    KEXPECT(irqs_disabled());
    spin_unlock_bh(&sp_lock);
    KEXPECT(!irqs_disabled());
    read_lock(&rw_lock);
    read_lock(&rw_lock);                /* readers share */
    KEXPECT(!write_trylock(&rw_lock));
    read_unlock(&rw_lock);
    read_unlock(&rw_lock);
    KEXPECT(write_trylock(&rw_lock));
    KEXPECT(!read_trylock(&rw_lock));
    write_unlock(&rw_lock);
}

/* ---- mutexes ---- */

static DEFINE_MUTEX(mtx);
static volatile int mtx_inside, mtx_max_inside;
static volatile long mtx_counter;

static int mutex_worker(void *p)
{
    (void)p;
    for (int i = 0; i < 100; i++) {
        mutex_lock(&mtx);
        int in = ++mtx_inside;
        if (in > mtx_max_inside) mtx_max_inside = in;
        long v = mtx_counter;
        if (i % 3 == 0) msleep(1);              /* sleep holding it */
        else if (i % 3 == 1) yield();
        mtx_counter = v + 1;
        mtx_inside--;
        mutex_unlock(&mtx);
    }
    complete(&threads_done);
    return 0;
}

KTEST(lkpi_mutex_contention)
{
    struct thread_arg args[NTHREADS];
    mtx_counter = 0;
    mtx_max_inside = 0;
    run_threads(mutex_worker, args, NTHREADS);
    KEXPECT_EQ(mtx_counter, 100 * NTHREADS);
    KEXPECT_EQ(mtx_max_inside, 1);
    KEXPECT(!mutex_is_locked(&mtx));
    KEXPECT(mutex_trylock(&mtx));
    KEXPECT(mutex_is_locked(&mtx));
    mutex_unlock(&mtx);
    KEXPECT_EQ(mutex_lock_interruptible(&mtx), 0);
    mutex_unlock(&mtx);
    struct mutex dyn;
    mutex_init(&dyn);
    mutex_lock(&dyn);
    mutex_unlock(&dyn);
    mutex_destroy(&dyn);
}

/* ---- rw_semaphores ---- */

static DECLARE_RWSEM(rws);
static volatile int rws_readers, rws_writers, rws_max_readers, rws_bad;
static volatile long rws_value;

static int rwsem_worker(void *p)
{
    struct thread_arg *a = p;
    for (int i = 0; i < 60; i++) {
        if (a->id == 0 && i % 4 == 0) {
            down_write(&rws);
            if (rws_readers || rws_writers) rws_bad++;
            rws_writers++;
            long v = rws_value;
            msleep(1);
            rws_value = v + 1;
            rws_writers--;
            up_write(&rws);
        } else {
            down_read(&rws);
            if (rws_writers) rws_bad++;
            int r = __atomic_add_fetch(&rws_readers, 1, __ATOMIC_SEQ_CST);
            if (r > rws_max_readers) rws_max_readers = r;
            msleep(1);
            __atomic_sub_fetch(&rws_readers, 1, __ATOMIC_SEQ_CST);
            up_read(&rws);
        }
    }
    complete(&threads_done);
    return 0;
}

KTEST(lkpi_rwsem_contention)
{
    struct thread_arg args[NTHREADS];
    for (int i = 0; i < NTHREADS; i++) args[i].id = i;
    rws_readers = rws_writers = rws_max_readers = rws_bad = 0;
    rws_value = 0;
    run_threads(rwsem_worker, args, NTHREADS);
    KEXPECT_EQ(rws_bad, 0);
    KEXPECT_EQ(rws_value, 15);
    KEXPECT(rws_max_readers >= 2);              /* readers did overlap */
    KEXPECT(!rwsem_is_locked(&rws));
    KEXPECT(down_read_trylock(&rws));
    KEXPECT(down_read_trylock(&rws));
    KEXPECT(!down_write_trylock(&rws));
    up_read(&rws);
    up_read(&rws);
    KEXPECT(down_write_trylock(&rws));
    KEXPECT(!down_read_trylock(&rws));
    downgrade_write(&rws);
    KEXPECT(down_read_trylock(&rws));
    up_read(&rws);
    up_read(&rws);
    KEXPECT(!rwsem_is_locked(&rws));
}

/* ---- semaphores ---- */

static struct semaphore sem;
static volatile int sem_inside, sem_max_inside;

static int sem_worker(void *p)
{
    (void)p;
    for (int i = 0; i < 40; i++) {
        down(&sem);
        int in = __atomic_add_fetch(&sem_inside, 1, __ATOMIC_SEQ_CST);
        if (in > sem_max_inside) sem_max_inside = in;
        msleep(1);
        __atomic_sub_fetch(&sem_inside, 1, __ATOMIC_SEQ_CST);
        up(&sem);
    }
    complete(&threads_done);
    return 0;
}

KTEST(lkpi_semaphore)
{
    struct thread_arg args[NTHREADS];
    sema_init(&sem, 2);
    sem_inside = sem_max_inside = 0;
    run_threads(sem_worker, args, NTHREADS);
    KEXPECT(sem_max_inside >= 1 && sem_max_inside <= 2);
    KEXPECT_EQ(sem.count, 2);
    KEXPECT_EQ(down_trylock(&sem), 0);
    KEXPECT_EQ(down_trylock(&sem), 0);
    KEXPECT_EQ(down_trylock(&sem), 1);          /* none left */
    u64 t0 = ktime_get_ns();
    KEXPECT_EQ(down_timeout(&sem, msecs_to_jiffies(40)), -ETIME);
    u64 dt = ktime_get_ns() - t0;
    KEXPECT(dt >= 36 * NSEC_PER_MSEC && dt < 1000 * NSEC_PER_MSEC);
    up(&sem);
    KEXPECT_EQ(down_timeout(&sem, msecs_to_jiffies(40)), 0);
    up(&sem);
    up(&sem);
    KEXPECT_EQ(down_interruptible(&sem), 0);
    up(&sem);
    DEFINE_SEMAPHORE(one);
    DEFINE_SEMAPHORE(three, 3);
    KEXPECT_EQ(one.count, 1);
    KEXPECT_EQ(three.count, 3);
}

/* ---- wait queues ---- */

static DECLARE_WAIT_QUEUE_HEAD(wq);
static volatile int wq_flag;

static int wq_setter(void *p)
{
    struct thread_arg *a = p;
    msleep(a->id);
    WRITE_ONCE(wq_flag, 1);
    wake_up(&wq);
    complete(&threads_done);
    return 0;
}

KTEST(lkpi_wait_event)
{
    /* timeout: condition never true */
    wq_flag = 0;
    u64 t0 = ktime_get_ns();
    long r = wait_event_timeout(wq, wq_flag, msecs_to_jiffies(30));
    u64 dt = ktime_get_ns() - t0;
    KEXPECT_EQ(r, 0);
    KEXPECT(dt >= 26 * NSEC_PER_MSEC && dt < 1000 * NSEC_PER_MSEC);
    /* already true: at least 1 left, no sleep */
    wq_flag = 1;
    KEXPECT(wait_event_timeout(wq, wq_flag, 0) == 1);
    KEXPECT(wait_event_timeout(wq, wq_flag, 100) == 100);
    /* woken by another thread before the timeout */
    wq_flag = 0;
    struct thread_arg a = { .id = 20 };
    init_completion(&threads_done);
    kthread_run(wq_setter, &a, "lkpisetter");
    t0 = ktime_get_ns();
    r = wait_event_timeout(wq, READ_ONCE(wq_flag), msecs_to_jiffies(2000));
    dt = ktime_get_ns() - t0;
    KEXPECT(r > 0 && r < (long)msecs_to_jiffies(2000));
    KEXPECT(dt < 1000 * NSEC_PER_MSEC);
    wait_for_completion(&threads_done);
    /* interruptible forms: no signals in a kernel thread */
    wq_flag = 0;
    a.id = 5;
    init_completion(&threads_done);
    kthread_run(wq_setter, &a, "lkpisetter");
    KEXPECT_EQ(wait_event_interruptible(wq, READ_ONCE(wq_flag)), 0);
    wait_for_completion(&threads_done);
    wq_flag = 0;
    KEXPECT_EQ(wait_event_interruptible_timeout(wq, wq_flag, 2), 0);
    wq_flag = 1;
    wait_event(wq, wq_flag);
    KEXPECT(!waitqueue_active(&wq));
}

/* ---- completions ---- */

static DECLARE_COMPLETION(done_one);
static struct completion done_all;
static volatile int all_woken;

static int completer(void *p)
{
    (void)p;
    msleep(10);
    complete(&done_one);
    complete(&threads_done);
    return 0;
}

static int all_waiter(void *p)
{
    (void)p;
    wait_for_completion(&done_all);
    __atomic_add_fetch(&all_woken, 1, __ATOMIC_SEQ_CST);
    complete(&threads_done);
    return 0;
}

KTEST(lkpi_completion)
{
    reinit_completion(&done_one);
    init_completion(&threads_done);
    kthread_run(completer, NULL, "lkpicompleter");
    wait_for_completion(&done_one);
    wait_for_completion(&threads_done);
    KEXPECT(!completion_done(&done_one));       /* taken */
    KEXPECT_EQ(wait_for_completion_timeout(&done_one, msecs_to_jiffies(20)), 0);
    complete(&done_one);
    complete(&done_one);                        /* counts */
    KEXPECT(try_wait_for_completion(&done_one));
    KEXPECT(wait_for_completion_timeout(&done_one, 10) > 0);
    KEXPECT(!try_wait_for_completion(&done_one));

    init_completion(&done_all);
    all_woken = 0;
    init_completion(&threads_done);
    for (int i = 0; i < 3; i++) kthread_run(all_waiter, NULL, "lkpiwaiter%d", i);
    msleep(10);
    KEXPECT_EQ(all_woken, 0);
    complete_all(&done_all);
    for (int i = 0; i < 3; i++) wait_for_completion(&threads_done);
    KEXPECT_EQ(all_woken, 3);
    KEXPECT(completion_done(&done_all));        /* stays done */
    KEXPECT_EQ(wait_for_completion_interruptible(&done_all), 0);
}

/* ---- RCU ---- */

struct rcu_obj { int value; struct rcu_head rcu; };
static struct rcu_obj *rcu_ptr;
static volatile int rcu_reader_in, rcu_reader_out, rcu_reader_saw;
static volatile int rcu_cb_ran;

static int rcu_reader(void *p)
{
    (void)p;
    rcu_read_lock();
    struct rcu_obj *o = rcu_dereference(rcu_ptr);
    WRITE_ONCE(rcu_reader_in, 1);
    /* A long read section (busy: readers do not sleep). */
    u64 end = ktime_get_ns() + 30 * NSEC_PER_MSEC;
    while (ktime_get_ns() < end) cpu_relax();
    rcu_reader_saw = o->value;
    WRITE_ONCE(rcu_reader_out, 1);
    rcu_read_unlock();
    complete(&threads_done);
    return 0;
}

static void rcu_cb(struct rcu_head *h)
{
    struct rcu_obj *o = container_of(h, struct rcu_obj, rcu);
    rcu_cb_ran = o->value;
    kfree(o);
}

KTEST(lkpi_rcu_grace_period)
{
    struct rcu_obj *a = kzalloc(sizeof *a, GFP_KERNEL);
    a->value = 1;
    rcu_assign_pointer(rcu_ptr, a);
    rcu_reader_in = rcu_reader_out = 0;
    init_completion(&threads_done);
    kthread_run(rcu_reader, NULL, "lkpircu");
    while (!READ_ONCE(rcu_reader_in)) msleep(1);
    struct rcu_obj *b = kzalloc(sizeof *b, GFP_KERNEL);
    b->value = 2;
    rcu_assign_pointer(rcu_ptr, b);
    synchronize_rcu();
    /* The reader that had the old pointer has left. */
    KEXPECT_EQ(rcu_reader_out, 1);
    KEXPECT_EQ(rcu_reader_saw, 1);
    kfree(a);
    wait_for_completion(&threads_done);

    rcu_read_lock();
    rcu_read_lock();                            /* nests */
    KEXPECT(rcu_read_lock_held());
    KEXPECT(in_atomic());
    KEXPECT_EQ(rcu_dereference(rcu_ptr)->value, 2);
    rcu_read_unlock();
    rcu_read_unlock();
    KEXPECT(!rcu_read_lock_held());

    rcu_cb_ran = 0;
    RCU_INIT_POINTER(rcu_ptr, NULL);
    call_rcu(&b->rcu, rcu_cb);
    rcu_barrier();
    KEXPECT_EQ(rcu_cb_ran, 2);
    struct rcu_obj *c = kzalloc(sizeof *c, GFP_KERNEL);
    kfree_rcu(c, rcu);
    struct rcu_obj *d = kzalloc(sizeof *d, GFP_KERNEL);
    kfree_rcu(d);                               /* waits here */
    rcu_barrier();
    synchronize_rcu_expedited();
}

/* ---- kthreads ---- */

static volatile int kt_loops;

static int stoppable(void *p)
{
    (void)p;
    while (!kthread_should_stop()) {
        kt_loops++;
        msleep(1);
    }
    return 42;
}

static int never_runs(void *p) { *(int *)p = 1; return 0; }

KTEST(lkpi_kthread_stop)
{
    kt_loops = 0;
    struct task_struct *t = kthread_run(stoppable, NULL, "lkpistop");
    KEXPECT(!IS_ERR(t));
    while (kt_loops < 3) msleep(1);
    KEXPECT(!kthread_should_stop());            /* not a kthread of ours */
    KEXPECT_EQ(kthread_stop(t), 42);
    /* Created and stopped before it ever ran: the function never runs. */
    int ran = 0;
    struct task_struct *u = kthread_create(never_runs, &ran, "lkpinever");
    KEXPECT(!IS_ERR(u));
    KEXPECT_EQ(kthread_stop(u), -EINTR);
    KEXPECT_EQ(ran, 0);
    KEXPECT(task_pid_nr(current) > 0);
}
