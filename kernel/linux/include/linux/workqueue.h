/*
 * linux/workqueue.h: deferred work run by kernel threads.
 *
 * A workqueue is a list of work items and its worker threads: one for an
 * ordered queue (alloc_ordered_workqueue, max_active 1), else up to four,
 * started on the first queue_work().  As in Linux, a work item is queued
 * at most once at a time (queue_work() says false while it is pending)
 * and never runs on two workers at once.  The system queues
 * (system_wq, ...) are made the first time something uses them, so the
 * linuxkpi starts no thread unless it is used.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_WORKQUEUE_H
#define _LKPI_LINUX_WORKQUEUE_H
#include <linux/types.h>
#include <linux/list.h>
#include <linux/timer.h>
#include <linux/atomic.h>
#include <linux/bitops.h>

struct work_struct;
struct workqueue_struct;
typedef void (*work_func_t)(struct work_struct *work);

#define WORK_STRUCT_PENDING_BIT 0

struct work_struct {
    unsigned long data;                 /* WORK_STRUCT_PENDING_BIT */
    struct list_head entry;
    work_func_t func;
    struct workqueue_struct *wq;        /* where it was last queued */
    u64 seq;                            /* queue order, for flush_workqueue */
};

struct delayed_work {
    struct work_struct work;
    struct timer_list timer;
    struct workqueue_struct *wq;        /* where the timer will queue it */
    int cpu;
};

struct rcu_work {
    struct work_struct work;
    struct rcu_head rcu;
    struct workqueue_struct *wq;
};

enum {
    WQ_UNBOUND = 1 << 1,
    WQ_FREEZABLE = 1 << 2,
    WQ_MEM_RECLAIM = 1 << 3,
    WQ_HIGHPRI = 1 << 4,
    WQ_CPU_INTENSIVE = 1 << 5,
    WQ_SYSFS = 1 << 6,
    WQ_POWER_EFFICIENT = 1 << 7,
    WQ_PERCPU = 1 << 8,
    __WQ_ORDERED = 1 << 17,
    WQ_MAX_ACTIVE = 512,
    WQ_DFL_ACTIVE = WQ_MAX_ACTIVE / 2,
};

void lkpi_work_init(struct work_struct *work, work_func_t func);
void lkpi_delayed_work_init(struct delayed_work *dw, work_func_t func);
#define __INIT_WORK(w, f, onstack) lkpi_work_init((w), (f))
#define INIT_WORK(w, f) lkpi_work_init((w), (f))
#define INIT_WORK_ONSTACK(w, f) lkpi_work_init((w), (f))
#define INIT_DELAYED_WORK(w, f) lkpi_delayed_work_init((w), (f))
#define INIT_DELAYED_WORK_ONSTACK(w, f) lkpi_delayed_work_init((w), (f))
#define INIT_DEFERRABLE_WORK(w, f) lkpi_delayed_work_init((w), (f))
#define destroy_work_on_stack(w) do { } while (0)
#define destroy_delayed_work_on_stack(w) do { } while (0)

void lkpi_delayed_work_timer_fn(struct timer_list *t);
#define __WORK_INITIALIZER(n, f) { .data = 0, .entry = LIST_HEAD_INIT((n).entry), .func = (f) }
#define DECLARE_WORK(n, f) struct work_struct n = __WORK_INITIALIZER(n, f)
#define __DELAYED_WORK_INITIALIZER(n, f, tflags) { .work = __WORK_INITIALIZER((n).work, (f)), \
        .timer = { .function = lkpi_delayed_work_timer_fn, .flags = (tflags) } }
#define DECLARE_DELAYED_WORK(n, f) struct delayed_work n = __DELAYED_WORK_INITIALIZER(n, f, 0)
#define DECLARE_DEFERRABLE_WORK(n, f) struct delayed_work n = __DELAYED_WORK_INITIALIZER(n, f, TIMER_DEFERRABLE)

static inline struct delayed_work *to_delayed_work(struct work_struct *work)
{ return container_of(work, struct delayed_work, work); }
static inline struct rcu_work *to_rcu_work(struct work_struct *work)
{ return container_of(work, struct rcu_work, work); }
#define work_data_bits(work) ((unsigned long *)(&(work)->data))
#define work_pending(work) test_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work))
#define delayed_work_pending(w) work_pending(&(w)->work)

__printf(1, 4) struct workqueue_struct *lkpi_alloc_workqueue(const char *fmt, unsigned int flags, int max_active, ...);
void lkpi_destroy_workqueue(struct workqueue_struct *wq);
bool lkpi_queue_work(struct workqueue_struct *wq, struct work_struct *work);
bool lkpi_queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay);
bool lkpi_mod_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay);
bool lkpi_flush_work(struct work_struct *work);
bool lkpi_flush_delayed_work(struct delayed_work *dw);
void lkpi_flush_workqueue(struct workqueue_struct *wq);
void lkpi_drain_workqueue(struct workqueue_struct *wq);
bool lkpi_cancel_work(struct work_struct *work, bool sync);
bool lkpi_cancel_delayed_work(struct delayed_work *dw, bool sync);
struct workqueue_struct *lkpi_system_wq(int which);
struct work_struct *lkpi_current_work(void);
bool lkpi_queue_rcu_work(struct workqueue_struct *wq, struct rcu_work *rw);

#define alloc_workqueue(fmt, flags, max_active, ...) lkpi_alloc_workqueue(fmt, flags, max_active, ##__VA_ARGS__)
#define alloc_ordered_workqueue(fmt, flags, ...) \
        lkpi_alloc_workqueue(fmt, WQ_UNBOUND | __WQ_ORDERED | (flags), 1, ##__VA_ARGS__)
#define create_workqueue(name) alloc_workqueue("%s", WQ_MEM_RECLAIM, 1, (name))
#define create_freezable_workqueue(name) alloc_workqueue("%s", __WQ_ORDERED | WQ_FREEZABLE | WQ_UNBOUND | WQ_MEM_RECLAIM, 1, (name))
#define create_singlethread_workqueue(name) alloc_ordered_workqueue("%s", WQ_MEM_RECLAIM, name)
static inline void destroy_workqueue(struct workqueue_struct *wq) { lkpi_destroy_workqueue(wq); }

#define system_wq lkpi_system_wq(0)
#define system_percpu_wq lkpi_system_wq(0)
#define system_highpri_wq lkpi_system_wq(0)
#define system_long_wq lkpi_system_wq(1)
#define system_unbound_wq lkpi_system_wq(2)
#define system_dfl_wq lkpi_system_wq(2)
#define system_freezable_wq lkpi_system_wq(0)
#define system_power_efficient_wq lkpi_system_wq(0)
#define system_freezable_power_efficient_wq lkpi_system_wq(0)

static inline bool queue_work(struct workqueue_struct *wq, struct work_struct *work) { return lkpi_queue_work(wq, work); }
static inline bool queue_work_on(int cpu, struct workqueue_struct *wq, struct work_struct *work)
{ (void)cpu; return lkpi_queue_work(wq, work); }
static inline bool queue_work_node(int node, struct workqueue_struct *wq, struct work_struct *work)
{ (void)node; return lkpi_queue_work(wq, work); }
static inline bool queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{ return lkpi_queue_delayed_work(wq, dw, delay); }
static inline bool queue_delayed_work_on(int cpu, struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{ (void)cpu; return lkpi_queue_delayed_work(wq, dw, delay); }
static inline bool mod_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{ return lkpi_mod_delayed_work(wq, dw, delay); }
static inline bool mod_delayed_work_on(int cpu, struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{ (void)cpu; return lkpi_mod_delayed_work(wq, dw, delay); }
static inline bool queue_rcu_work(struct workqueue_struct *wq, struct rcu_work *rw) { return lkpi_queue_rcu_work(wq, rw); }
static inline bool schedule_work(struct work_struct *work) { return lkpi_queue_work(system_wq, work); }
static inline bool schedule_work_on(int cpu, struct work_struct *work) { (void)cpu; return lkpi_queue_work(system_wq, work); }
static inline bool schedule_delayed_work(struct delayed_work *dw, unsigned long delay)
{ return lkpi_queue_delayed_work(system_wq, dw, delay); }
static inline bool schedule_delayed_work_on(int cpu, struct delayed_work *dw, unsigned long delay)
{ (void)cpu; return lkpi_queue_delayed_work(system_wq, dw, delay); }
static inline bool flush_work(struct work_struct *work) { return lkpi_flush_work(work); }
static inline bool flush_delayed_work(struct delayed_work *dw) { return lkpi_flush_delayed_work(dw); }
static inline bool flush_rcu_work(struct rcu_work *rw) { return lkpi_flush_work(&rw->work); }
static inline void flush_workqueue(struct workqueue_struct *wq) { lkpi_flush_workqueue(wq); }
static inline void drain_workqueue(struct workqueue_struct *wq) { lkpi_drain_workqueue(wq); }
#define flush_scheduled_work() lkpi_flush_workqueue(system_wq)
/* true when it was pending.  _sync also waits for a running callback. */
static inline bool cancel_work(struct work_struct *work) { return lkpi_cancel_work(work, false); }
static inline bool cancel_work_sync(struct work_struct *work) { return lkpi_cancel_work(work, true); }
static inline bool cancel_delayed_work(struct delayed_work *dw) { return lkpi_cancel_delayed_work(dw, false); }
static inline bool cancel_delayed_work_sync(struct delayed_work *dw) { return lkpi_cancel_delayed_work(dw, true); }
static inline bool disable_work_sync(struct work_struct *work) { return lkpi_cancel_work(work, true); }
static inline bool disable_delayed_work_sync(struct delayed_work *dw) { return lkpi_cancel_delayed_work(dw, true); }
static inline struct work_struct *current_work(void) { return lkpi_current_work(); }
static inline bool current_is_workqueue_rescuer(void) { return false; }
unsigned int lkpi_work_busy(struct work_struct *work);
static inline unsigned int work_busy(struct work_struct *work) { return lkpi_work_busy(work); }
#define WORK_BUSY_PENDING 1
#define WORK_BUSY_RUNNING 2
static inline void workqueue_set_max_active(struct workqueue_struct *wq, int max_active) { (void)wq; (void)max_active; }
#endif
