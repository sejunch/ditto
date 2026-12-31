/* linux/smp.h.  on_each_cpu runs the function on the calling CPU only,
 * with interrupts off: the linuxkpi has no cross-CPU calls yet.  NVIDIA
 * uses it once, on module unload, to wait out interrupt top halves,
 * which here all run on CPU 0 (MSI goes to CPU 0).
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_SMP_H
#define _LKPI_LINUX_SMP_H
#include <linux/sched.h>
#include <linux/irqflags.h>
typedef void (*smp_call_func_t)(void *info);
static inline void on_each_cpu(smp_call_func_t func, void *info, int wait)
{
    unsigned long flags;
    (void)wait;
    local_irq_save(flags);
    func(info);
    local_irq_restore(flags);
}
#endif
