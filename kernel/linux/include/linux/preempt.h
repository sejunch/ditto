/*
 * linux/preempt.h: contexts.
 *
 * Ditto's kernel is not preemptible, so preempt_disable() only counts
 * (per CPU), for in_atomic().  in_interrupt() is true inside the
 * callbacks the linuxkpi runs from interrupts (timer_list, hrtimer,
 * later interrupt handlers), which count themselves the same way.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_PREEMPT_H
#define _LKPI_LINUX_PREEMPT_H
#include <linux/types.h>
#include <linux/irqflags.h>

#define PREEMPT_OFFSET 1
#define SOFTIRQ_OFFSET 0x100
#define HARDIRQ_OFFSET 0x10000
#define PREEMPT_MASK   0xff
#define SOFTIRQ_MASK   0xff00
#define HARDIRQ_MASK   0xff0000

int *lkpi_preempt_count_ptr(void);
static inline int preempt_count(void) { return *lkpi_preempt_count_ptr(); }
static inline void __preempt_count_add(int n) { *lkpi_preempt_count_ptr() += n; }
static inline void __preempt_count_sub(int n) { *lkpi_preempt_count_ptr() -= n; }
#define preempt_disable()           do { __preempt_count_add(PREEMPT_OFFSET); barrier(); } while (0)
#define preempt_enable()            do { barrier(); __preempt_count_sub(PREEMPT_OFFSET); } while (0)
#define preempt_enable_no_resched() preempt_enable()
#define preempt_disable_notrace()   preempt_disable()
#define preempt_enable_notrace()    preempt_enable()
#define migrate_disable()           preempt_disable()
#define migrate_enable()            preempt_enable()
#define preemptible()               (preempt_count() == 0 && !irqs_disabled())
#define in_irq()                    ((preempt_count() & HARDIRQ_MASK) != 0)
#define in_hardirq()                in_irq()
#define in_softirq()                ((preempt_count() & SOFTIRQ_MASK) != 0)
#define in_serving_softirq()        in_softirq()
#define in_interrupt()              ((preempt_count() & (HARDIRQ_MASK | SOFTIRQ_MASK)) != 0)
#define in_task()                   (!in_interrupt())
#define in_nmi()                    0
#define in_atomic()                 (preempt_count() != 0)
#define irq_count()                 (preempt_count() & (HARDIRQ_MASK | SOFTIRQ_MASK))
#endif
