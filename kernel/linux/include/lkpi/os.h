/*
 * lkpi/os.h: the bridge between the Linux world and Ditto.
 *
 * The linuxkpi (kernel/linux/) lets Linux kernel code, NVIDIA's glue
 * first, build against Linux-shaped headers (include/linux/...) on top of
 * Ditto's own primitives.  Linux and Ditto use many of the same names for
 * different things (kmalloc takes gfp flags in one and not the other,
 * alloc_pages takes its arguments the other way round, struct mutex and
 * wait_event differ), so the two never meet in one file:
 *
 *   - Linux-world files (the kernel/linux/ files but bridge.c, the tests in
 *     kernel/linux/test/, and NVIDIA's sources) include only
 *     kernel/linux/include.  Every function they define with external
 *     linkage is named lkpi_*; the Linux names are static inline wrappers
 *     or macros, so nothing can clash with a Ditto symbol at link time
 *     (`make check-linuxkpi` checks this).
 *   - bridge.c includes only Ditto's headers and implements the lkpi_os_*
 *     functions below, the one way into Ditto.
 *
 * Objects the Linux world embeds whose real layout is Ditto's (a ktimer,
 * an hrtimer) are opaque storage here; bridge.c checks the sizes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LKPI_OS_H
#define LKPI_OS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

struct page;            /* Ditto's struct page; opaque to the Linux world */
#include "task.h"          /* struct task_struct: the Linux view of a Ditto task */

/* ---- log ---- */
int lkpi_os_vprintk(const char *fmt, va_list ap);
__attribute__((noreturn)) void lkpi_os_panic(const char *msg, const char *file, int line);
void lkpi_os_dump_stack(void);

/* ---- memory ---- */
#define LKPI_OS_ZERO  1u        /* clear the memory */
#define LKPI_OS_DMA32 2u        /* below 4 GiB */
void *lkpi_os_kmalloc(size_t size);
void *lkpi_os_krealloc(void *p, size_t size);
void lkpi_os_kfree(void *p);
size_t lkpi_os_ksize(const void *p);
void *lkpi_os_vmalloc(size_t size);             /* zeroed */
void lkpi_os_vfree(void *p);
bool lkpi_os_is_vmalloc_addr(const void *p);
struct page *lkpi_os_vmalloc_to_page(const void *p);
struct page *lkpi_os_alloc_pages(unsigned order, unsigned flags);
void lkpi_os_free_pages(struct page *p, unsigned order);
void *lkpi_os_page_address(const struct page *p);
uint64_t lkpi_os_page_to_phys(const struct page *p);
struct page *lkpi_os_phys_to_page(uint64_t pa);
void lkpi_os_page_get(struct page *p);
void lkpi_os_page_put(struct page *p);
int lkpi_os_page_count(const struct page *p);
uint64_t lkpi_os_virt_to_phys(const void *va);
void *lkpi_os_phys_to_virt(uint64_t pa);
uint64_t lkpi_os_total_pages(void);

/* ---- tasks and sleeping ---- */
/* Linux task states, as the Linux world passes them. */
#define LKPI_TASK_RUNNING         0
#define LKPI_TASK_INTERRUPTIBLE   1
#define LKPI_TASK_UNINTERRUPTIBLE 2
struct task_struct *lkpi_os_current(void);
void lkpi_os_set_state(int linux_state);
void lkpi_os_schedule(void);
/* Sleep in the state set before; returns the ticks left (0: timed out). */
long lkpi_os_schedule_timeout(long ticks);
/* As above to a CLOCK_MONOTONIC time; true once it has come. */
bool lkpi_os_schedule_until_ns(uint64_t deadline_ns);
/* Wake t if it sleeps interruptibly (or, with uninterruptible, in either
 * state); returns true if it was asleep. */
bool lkpi_os_wake(struct task_struct *t, bool uninterruptible);
bool lkpi_os_signal_pending(struct task_struct *t);
void lkpi_os_yield(void);
void lkpi_os_cond_resched(void);
void lkpi_os_msleep(uint64_t ms);
void lkpi_os_udelay(uint64_t us);
void lkpi_os_ndelay(uint64_t ns);
int lkpi_os_task_pid(struct task_struct *t);
const char *lkpi_os_task_comm(struct task_struct *t);
void lkpi_os_task_get(struct task_struct *t);
void lkpi_os_task_put(struct task_struct *t);
unsigned lkpi_os_cpu_id(void);
unsigned lkpi_os_cpu_count(void);

/* Kernel threads: fn(arg) runs in a new Ditto kernel thread, which ends
 * when fn returns.  The thread is created asleep; lkpi_os_thread_start()
 * runs it.  lkpi_os_thread_arg() is the arg of the current thread if it
 * is one of these, else NULL. */
struct task_struct *lkpi_os_thread_create(void (*fn)(void *), void *arg, const char *name);
void lkpi_os_thread_start(struct task_struct *t);
void *lkpi_os_thread_arg(struct task_struct *t, void (*fn)(void *));

/* ---- time ---- */
extern volatile unsigned long jiffies;          /* Ditto's tick count */
uint64_t lkpi_os_monotonic_ns(void);
int64_t lkpi_os_realtime_ns(void);
unsigned lkpi_os_hz(void);

/* ---- timers (Ditto ktimer and hrtimer; callbacks in interrupt context) ---- */
struct lkpi_os_timer { unsigned long opaque[8]; };
void lkpi_os_timer_init(struct lkpi_os_timer *t, void (*fn)(void *), void *arg);
void lkpi_os_timer_arm(struct lkpi_os_timer *t, uint64_t ticks);
bool lkpi_os_timer_cancel(struct lkpi_os_timer *t);
struct lkpi_os_hrtimer { unsigned long opaque[6]; };
void lkpi_os_hrtimer_init(struct lkpi_os_hrtimer *t, void (*fn)(void *), void *arg);
void lkpi_os_hrtimer_arm(struct lkpi_os_hrtimer *t, uint64_t expires_ns);
bool lkpi_os_hrtimer_cancel(struct lkpi_os_hrtimer *t);

/* ---- randomness (Ditto's ChaCha20 generator) ---- */
void lkpi_os_get_random_bytes(void *buf, size_t len);

/* ---- strings (Ditto's formatter) ---- */
int lkpi_os_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

#endif
