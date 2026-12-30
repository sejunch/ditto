/*
 * kthread.c: Linux kernel threads on Ditto's.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/completion.h>
#include <linux/slab.h>

struct lkpi_kthread {
    int (*fn)(void *data);
    void *data;
    struct task_struct *task;
    int started;
    int should_stop;
    int state;                  /* RUNNING, STOPPING (kthread_stop waits), GONE */
    int result;
    struct completion exited;
};

enum { KT_RUNNING, KT_STOPPING, KT_GONE };

static void kthread_entry(void *arg)
{
    struct lkpi_kthread *k = arg;
    int r = k->fn ? k->fn(k->data) : -EINTR;    /* stopped before it ran */
    k->result = r;
    int expect = KT_RUNNING;
    if (__atomic_compare_exchange_n(&k->state, &expect, KT_GONE, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        /* Nobody stops it: it ends by itself and takes its record along. */
        struct task_struct *t = k->task;
        kfree(k);
        lkpi_os_task_put(t);
        return;
    }
    /* kthread_stop() waits; after this it frees k. */
    complete(&k->exited);
}

static struct lkpi_kthread *to_kthread(struct task_struct *t)
{
    return t ? lkpi_os_thread_arg(t, kthread_entry) : NULL;
}

struct task_struct *lkpi_kthread_create_on_node(int (*threadfn)(void *data), void *data,
                                                int node, const char namefmt[], ...)
{
    char name[TASK_COMM_LEN];
    va_list ap;
    (void)node;
    va_start(ap, namefmt);
    lkpi_vsnprintf(name, sizeof name, namefmt, ap);
    va_end(ap);

    struct lkpi_kthread *k = kzalloc(sizeof *k, GFP_KERNEL);
    if (!k) return ERR_PTR(-ENOMEM);
    k->fn = threadfn;
    k->data = data;
    init_completion(&k->exited);
    struct task_struct *t = lkpi_os_thread_create(kthread_entry, k, name);
    if (!t) {
        kfree(k);
        return ERR_PTR(-ENOMEM);
    }
    /* Held until kthread_stop(): the task stays valid after it exits. */
    lkpi_os_task_get(t);
    k->task = t;
    return t;
}

/* wake_up_process() for every task: a new linuxkpi thread starts. */
int lkpi_wake_up_process(struct task_struct *t)
{
    struct lkpi_kthread *k = to_kthread(t);
    if (k && !__atomic_exchange_n(&k->started, 1, __ATOMIC_SEQ_CST)) {
        lkpi_os_thread_start(t);
        return 1;
    }
    return lkpi_os_wake(t, true);
}

bool lkpi_kthread_should_stop(void)
{
    struct lkpi_kthread *k = to_kthread(current);
    return k && READ_ONCE(k->should_stop);
}

void *lkpi_kthread_data(struct task_struct *t)
{
    struct lkpi_kthread *k = to_kthread(t);
    return k ? k->data : NULL;
}

int lkpi_kthread_stop(struct task_struct *t)
{
    struct lkpi_kthread *k = to_kthread(t);
    if (WARN_ON(!k)) return -EINVAL;
    int expect = KT_RUNNING;
    if (!__atomic_compare_exchange_n(&k->state, &expect, KT_STOPPING, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        WARN(1, "kthread_stop: the thread has already ended\n");
        return -EINTR;
    }
    WRITE_ONCE(k->should_stop, 1);
    smp_mb();
    if (!__atomic_exchange_n(&k->started, 1, __ATOMIC_SEQ_CST)) {
        /* Never started: Linux does not run the function then. */
        k->fn = NULL;
        lkpi_os_thread_start(t);
    } else {
        lkpi_os_wake(t, true);
    }
    wait_for_completion(&k->exited);
    int r = k->result;
    lkpi_os_task_put(t);
    kfree(k);
    return r;
}
