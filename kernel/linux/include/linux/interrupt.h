/*
 * linux/interrupt.h: interrupt handlers (kernel/linux/irq.c).
 *
 * Interrupt numbers are those the linuxkpi's PCI layer hands out: a
 * device's INTx line as its firmware routed it (1-15; shared with every
 * other device on the line, Ditto's drivers too) and, with MSI or MSI-X,
 * the CPU vector of each message (0x30-0xEF), which is the device's own.
 *
 * request_threaded_irq() runs the handler in interrupt context and, when
 * it answers IRQ_WAKE_THREAD (or there is none), thread_fn in a kernel
 * thread of the request's own.  With IRQF_ONESHOT the interrupt stays
 * masked until thread_fn returns.  disable_irq() nests and waits for
 * running handlers; an MSI that comes while disabled runs at enable_irq()
 * (edge interrupts are not lost, as in Linux).  Tasklets are not used by
 * NVIDIA's glue and are not here.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_INTERRUPT_H
#define _LKPI_LINUX_INTERRUPT_H
#include <linux/kernel.h>
#include <linux/preempt.h>
#include <linux/irqflags.h>
#include <linux/bottom_half.h>
#include <linux/hardirq.h>
#include <linux/irqreturn.h>

typedef irqreturn_t (*irq_handler_t)(int irq, void *dev_id);

#define IRQF_SHARED          0x00000080
#define IRQF_PROBE_SHARED    0x00000100
#define IRQF_TIMER           0x00000200
#define IRQF_PERCPU          0x00000400
#define IRQF_NOBALANCING     0x00000800
#define IRQF_IRQPOLL         0x00001000
#define IRQF_ONESHOT         0x00002000
#define IRQF_NO_SUSPEND      0x00004000
#define IRQF_FORCE_RESUME    0x00008000
#define IRQF_NO_THREAD       0x00010000
#define IRQF_EARLY_RESUME    0x00020000
#define IRQF_COND_SUSPEND    0x00040000
#define IRQF_NO_AUTOEN       0x00080000
#define IRQF_NO_DEBUG        0x00100000
#define IRQF_TRIGGER_NONE    0x00000000
#define IRQF_TRIGGER_RISING  0x00000001
#define IRQF_TRIGGER_FALLING 0x00000002
#define IRQF_TRIGGER_HIGH    0x00000004
#define IRQF_TRIGGER_LOW     0x00000008

int lkpi_request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev_id);
const void *lkpi_free_irq(unsigned int irq, void *dev_id);
void lkpi_disable_irq(unsigned int irq, bool sync);
void lkpi_enable_irq(unsigned int irq);
void lkpi_synchronize_irq(unsigned int irq);
/* For tests: handler calls through the linuxkpi since boot. */
unsigned long lkpi_irq_count(unsigned int irq);

static inline int request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
                                       unsigned long flags, const char *name, void *dev_id)
{
    return lkpi_request_threaded_irq(irq, handler, thread_fn, flags, name, dev_id);
}
static inline int request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags,
                              const char *name, void *dev_id)
{
    return lkpi_request_threaded_irq(irq, handler, NULL, flags, name, dev_id);
}
static inline const void *free_irq(unsigned int irq, void *dev_id) { return lkpi_free_irq(irq, dev_id); }
static inline void disable_irq(unsigned int irq) { lkpi_disable_irq(irq, true); }
static inline void disable_irq_nosync(unsigned int irq) { lkpi_disable_irq(irq, false); }
static inline bool disable_hardirq(unsigned int irq) { lkpi_disable_irq(irq, false); return true; }
static inline void enable_irq(unsigned int irq) { lkpi_enable_irq(irq); }
static inline void synchronize_irq(unsigned int irq) { lkpi_synchronize_irq(irq); }
static inline void synchronize_hardirq(unsigned int irq) { lkpi_synchronize_irq(irq); }
#endif
