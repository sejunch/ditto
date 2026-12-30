/* linux/irqflags.h: the interrupt flag on x86-64.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_IRQFLAGS_H
#define _LKPI_LINUX_IRQFLAGS_H
#include <linux/types.h>

#define X86_EFLAGS_IF 0x200UL
static inline unsigned long arch_local_save_flags(void)
{
    unsigned long f;
    __asm__ __volatile__("pushfq; popq %0" : "=rm"(f) : : "memory");
    return f;
}
static inline void arch_local_irq_disable(void) { __asm__ __volatile__("cli" ::: "memory"); }
static inline void arch_local_irq_enable(void) { __asm__ __volatile__("sti" ::: "memory"); }
static inline unsigned long arch_local_irq_save(void) { unsigned long f = arch_local_save_flags(); arch_local_irq_disable(); return f; }
static inline void arch_local_irq_restore(unsigned long f) { if (f & X86_EFLAGS_IF) arch_local_irq_enable(); }
static inline bool arch_irqs_disabled_flags(unsigned long f) { return !(f & X86_EFLAGS_IF); }

#define local_irq_save(flags)    do { (flags) = arch_local_irq_save(); } while (0)
#define local_irq_restore(flags) arch_local_irq_restore(flags)
#define local_irq_disable()      arch_local_irq_disable()
#define local_irq_enable()       arch_local_irq_enable()
#define local_save_flags(flags)  do { (flags) = arch_local_save_flags(); } while (0)
#define irqs_disabled()          arch_irqs_disabled_flags(arch_local_save_flags())
#define irqs_disabled_flags(f)   arch_irqs_disabled_flags(f)
#define raw_local_irq_save(f)    local_irq_save(f)
#define raw_local_irq_restore(f) local_irq_restore(f)
#define lockdep_assert_irqs_enabled() do { } while (0)
#endif
