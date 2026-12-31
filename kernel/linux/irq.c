/*
 * irq.c: request_irq() and friends (linux/interrupt.h).
 *
 * One descriptor per interrupt number holds the Linux handlers on it and
 * is attached to Ditto once (lkpi_os_irq_attach), while it has any.  The
 * handlers run with the descriptor's lock dropped, so a handler may call
 * disable_irq_nosync() on its own interrupt; free_irq() unlinks the
 * action under the lock and frees it only once no handler is running.
 *
 * A threaded handler has a kernel thread of its own that sleeps until
 * the hard handler (or, without one, the interrupt itself) wakes it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/interrupt.h>
#include <linux/kthread.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/delay.h>
#include <asm/processor.h>

#define NR_IRQS 256

struct irqaction {
    irq_handler_t handler, thread_fn;
    void *dev_id;
    const char *name;
    unsigned long flags;
    unsigned int irq;
    struct task_struct *thread;
    wait_queue_head_t wq;
    atomic_t wake;                  /* the thread has work */
    atomic_t busy;                  /* the thread is in thread_fn */
    struct irqaction *next;
};

struct irqdesc {
    spinlock_t lock;
    struct irqaction *actions;
    int depth;                      /* disable_irq() nesting */
    bool oneshot_masked;            /* masked until the threads are done */
    bool replay;                    /* came while disabled (an edge, not to lose) */
    bool attached;
    atomic_t running;               /* hard handlers in progress */
    unsigned long count;
};

static struct irqdesc descs[NR_IRQS];
static DEFINE_MUTEX(request_lock);  /* requests and frees, one at a time */
static bool descs_ready;

static void descs_init(void)
{
    if (descs_ready) return;
    for (int i = 0; i < NR_IRQS; i++) {
        spin_lock_init(&descs[i].lock);
        atomic_set(&descs[i].running, 0);
    }
    descs_ready = true;
}

static unsigned int irq_of(struct irqdesc *d) { return (unsigned int)(d - descs); }

/* Called by Ditto, in interrupt context.  True if a handler took it. */
static bool dispatch(void *ctx)
{
    struct irqdesc *d = ctx;
    unsigned int irq = irq_of(d);
    unsigned long f;
    spin_lock_irqsave(&d->lock, f);
    if (d->depth > 0) {
        /* MSI without per-vector masking can still come: run it at
         * enable_irq(); an INTx line is masked meanwhile */
        d->replay = true;
        spin_unlock_irqrestore(&d->lock, f);
        return irq >= LKPI_OS_IRQ_LINES;
    }
    atomic_inc(&d->running);
    struct irqaction *a = d->actions;
    d->count++;
    spin_unlock_irqrestore(&d->lock, f);

    bool handled = false, oneshot = false;
    for (; a; a = a->next) {
        irqreturn_t r = a->handler ? a->handler((int)irq, a->dev_id) : IRQ_WAKE_THREAD;
        if (r & IRQ_WAKE_THREAD) {
            if (a->thread) {
                if (a->flags & IRQF_ONESHOT) oneshot = true;
                atomic_set(&a->wake, 1);
                wake_up(&a->wq);
            }
            r = IRQ_HANDLED;
        }
        if (r != IRQ_NONE) handled = true;
    }
    if (oneshot) {
        spin_lock_irqsave(&d->lock, f);
        if (!d->oneshot_masked) {
            d->oneshot_masked = true;
            lkpi_os_irq_mask(irq, true);
        }
        spin_unlock_irqrestore(&d->lock, f);
    }
    atomic_dec(&d->running);
    return handled;
}

/* After a oneshot thread: unmask, unless another thread still works or
 * the interrupt is disabled. */
static void oneshot_done(struct irqdesc *d)
{
    unsigned long f;
    spin_lock_irqsave(&d->lock, f);
    bool busy = false;
    for (struct irqaction *a = d->actions; a; a = a->next)
        if ((a->flags & IRQF_ONESHOT) && (atomic_read(&a->wake) || atomic_read(&a->busy))) busy = true;
    if (d->oneshot_masked && !busy) {
        d->oneshot_masked = false;
        if (d->depth == 0) lkpi_os_irq_mask(irq_of(d), false);
    }
    spin_unlock_irqrestore(&d->lock, f);
}

static int irq_thread(void *arg)
{
    struct irqaction *a = arg;
    while (!kthread_should_stop()) {
        wait_event_interruptible(a->wq, atomic_read(&a->wake) || kthread_should_stop());
        if (kthread_should_stop()) break;
        atomic_set(&a->busy, 1);
        if (atomic_xchg(&a->wake, 0)) a->thread_fn((int)a->irq, a->dev_id);
        atomic_set(&a->busy, 0);
        if (a->flags & IRQF_ONESHOT) oneshot_done(&descs[a->irq]);
    }
    return 0;
}

int lkpi_request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev_id)
{
    if (irq == 0 || irq >= NR_IRQS) return -EINVAL;
    if (!handler && !thread_fn) return -EINVAL;
    if ((flags & IRQF_SHARED) && !dev_id) return -EINVAL;
    if (!handler && !(flags & IRQF_ONESHOT)) return -EINVAL;     /* as Linux: a level line would storm */
    struct irqaction *a = kzalloc(sizeof *a, GFP_KERNEL);
    if (!a) return -ENOMEM;
    a->handler = handler;
    a->thread_fn = thread_fn;
    a->dev_id = dev_id;
    a->name = name;
    a->flags = flags;
    a->irq = irq;
    init_waitqueue_head(&a->wq);
    atomic_set(&a->wake, 0);
    atomic_set(&a->busy, 0);
    if (thread_fn) {
        a->thread = kthread_run(irq_thread, a, "irq/%u-%s", irq, name ? name : "?");
        if (IS_ERR(a->thread)) {
            int r = (int)PTR_ERR(a->thread);
            kfree(a);
            return r;
        }
    }

    mutex_lock(&request_lock);
    descs_init();
    struct irqdesc *d = &descs[irq];
    int r = 0;
    if (d->actions && (!(flags & IRQF_SHARED) || !(d->actions->flags & IRQF_SHARED))) {
        r = -EBUSY;
    } else {
        if (!d->attached) {
            d->depth = 0;
            d->oneshot_masked = false;
            d->replay = false;
            r = lkpi_os_irq_attach(irq, dispatch, d, name);
            if (r >= 0) d->attached = true;
            if (r > 0) r = 0;
        }
        if (r == 0) {
            unsigned long f;
            spin_lock_irqsave(&d->lock, f);
            struct irqaction **p = &d->actions;
            while (*p) p = &(*p)->next;
            *p = a;
            if ((flags & IRQF_NO_AUTOEN) && d->depth++ == 0) lkpi_os_irq_mask(irq, true);
            spin_unlock_irqrestore(&d->lock, f);
        }
    }
    mutex_unlock(&request_lock);
    if (r) {
        if (a->thread) kthread_stop(a->thread);
        kfree(a);
    }
    return r;
}

static void wait_quiet(struct irqdesc *d, struct irqaction *only)
{
    while (atomic_read(&d->running)) cpu_relax();
    for (struct irqaction *a = only ? only : d->actions; a; a = only ? NULL : a->next)
        while (a->thread && (atomic_read(&a->wake) || atomic_read(&a->busy))) msleep(1);
}

const void *lkpi_free_irq(unsigned int irq, void *dev_id)
{
    if (irq == 0 || irq >= NR_IRQS) return NULL;
    mutex_lock(&request_lock);
    descs_init();
    struct irqdesc *d = &descs[irq];
    struct irqaction *a = NULL;
    unsigned long f;
    spin_lock_irqsave(&d->lock, f);
    for (struct irqaction **p = &d->actions; *p; p = &(*p)->next) {
        if ((*p)->dev_id == dev_id) {
            a = *p;
            *p = a->next;               /* a->next stays: a running dispatch may follow it */
            break;
        }
    }
    bool last = d->attached && !d->actions;
    spin_unlock_irqrestore(&d->lock, f);
    if (a && last) {
        lkpi_os_irq_detach(irq, dispatch, d);
        d->attached = false;
    }
    mutex_unlock(&request_lock);
    if (WARN(!a, "free_irq(%u): no handler for this dev_id\n", irq)) return NULL;
    while (atomic_read(&d->running)) cpu_relax();
    if (a->thread) kthread_stop(a->thread);
    if ((a->flags & IRQF_ONESHOT) && !last) oneshot_done(d);
    const char *name = a->name;
    kfree(a);
    return name;
}

void lkpi_disable_irq(unsigned int irq, bool sync)
{
    if (irq == 0 || irq >= NR_IRQS || !descs_ready) return;
    struct irqdesc *d = &descs[irq];
    unsigned long f;
    spin_lock_irqsave(&d->lock, f);
    if (d->depth++ == 0 && !d->oneshot_masked) lkpi_os_irq_mask(irq, true);
    spin_unlock_irqrestore(&d->lock, f);
    if (sync) wait_quiet(d, NULL);
}

void lkpi_enable_irq(unsigned int irq)
{
    if (irq == 0 || irq >= NR_IRQS || !descs_ready) return;
    struct irqdesc *d = &descs[irq];
    unsigned long f;
    spin_lock_irqsave(&d->lock, f);
    bool replay = false;
    if (WARN(d->depth == 0, "enable_irq(%u): not disabled\n", irq)) {
        spin_unlock_irqrestore(&d->lock, f);
        return;
    }
    if (--d->depth == 0) {
        if (!d->oneshot_masked) lkpi_os_irq_mask(irq, false);
        replay = d->replay;
        d->replay = false;
    }
    spin_unlock_irqrestore(&d->lock, f);
    if (replay && d->attached) {
        /* the handlers expect interrupt context: at least no interrupts */
        local_irq_save(f);
        dispatch(d);
        local_irq_restore(f);
    }
}

void lkpi_synchronize_irq(unsigned int irq)
{
    if (irq == 0 || irq >= NR_IRQS || !descs_ready) return;
    wait_quiet(&descs[irq], NULL);
}

unsigned long lkpi_irq_count(unsigned int irq)
{
    return irq < NR_IRQS && descs_ready ? descs[irq].count : 0;
}
