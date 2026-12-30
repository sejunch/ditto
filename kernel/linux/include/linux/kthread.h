/*
 * linux/kthread.h: kernel threads on Ditto's.
 *
 * kthread_create() makes the thread asleep; wake_up_process() starts it.
 * kthread_stop() sets the stop flag, wakes the thread, waits for its
 * function to return and gives back that value.  A thread whose function
 * returns without a kthread_stop() ends by itself, and a kthread_stop()
 * after that is a bug (Linux allows it while get_task_struct() holds the
 * task; here the thread's record is gone with it).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_KTHREAD_H
#define _LKPI_LINUX_KTHREAD_H
#include <linux/err.h>
#include <linux/sched.h>

__printf(4, 5) struct task_struct *lkpi_kthread_create_on_node(int (*threadfn)(void *data), void *data,
                                                               int node, const char namefmt[], ...);
int lkpi_kthread_stop(struct task_struct *k);
bool lkpi_kthread_should_stop(void);
void *lkpi_kthread_data(struct task_struct *k);

#define kthread_create_on_node(threadfn, data, node, namefmt, ...) \
        lkpi_kthread_create_on_node(threadfn, data, node, namefmt, ##__VA_ARGS__)
#define kthread_create(threadfn, data, namefmt, ...) \
        lkpi_kthread_create_on_node(threadfn, data, -1, namefmt, ##__VA_ARGS__)
#define kthread_run(threadfn, data, namefmt, ...) ({                                   \
        struct task_struct *__k = kthread_create(threadfn, data, namefmt, ##__VA_ARGS__); \
        if (!IS_ERR(__k)) wake_up_process(__k);                                         \
        __k; })
static inline int kthread_stop(struct task_struct *k) { return lkpi_kthread_stop(k); }
static inline int kthread_stop_put(struct task_struct *k) { return lkpi_kthread_stop(k); }
static inline bool kthread_should_stop(void) { return lkpi_kthread_should_stop(); }
static inline bool kthread_should_park(void) { return false; }
static inline bool kthread_freezable_should_stop(bool *was_frozen) { if (was_frozen) *was_frozen = false; return lkpi_kthread_should_stop(); }
static inline void *kthread_data(struct task_struct *k) { return lkpi_kthread_data(k); }
static inline void kthread_bind(struct task_struct *k, unsigned int cpu) { (void)k; (void)cpu; }
static inline int set_freezable(void) { return 0; }
static inline bool try_to_freeze(void) { return false; }
static inline bool freezing(struct task_struct *p) { (void)p; return false; }
#endif
