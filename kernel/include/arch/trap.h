/* trap.h: interrupt/exception frames and handler registration.
 * SPDX-License-Identifier: MIT */
#ifndef ARCH_TRAP_H
#define ARCH_TRAP_H

#include <kernel/types.h>

/* Register state saved by isr.S, lowest address first. */
struct trap_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    /* pushed by the CPU */
    uint64_t rip, cs, rflags, rsp, ss;
};

#define TRAP_FRAME_SIZE (22 * 8)

static inline bool trap_from_user(const struct trap_frame *f) { return (f->cs & 3) == 3; }

enum {
    VEC_DE = 0, VEC_DB = 1, VEC_NMI = 2, VEC_BP = 3, VEC_OF = 4, VEC_BR = 5,
    VEC_UD = 6, VEC_NM = 7, VEC_DF = 8, VEC_TS = 10, VEC_NP = 11, VEC_SS = 12,
    VEC_GP = 13, VEC_PF = 14, VEC_MF = 16, VEC_AC = 17, VEC_MC = 18, VEC_XM = 19,
    VEC_VE = 20, VEC_CP = 21,
    VEC_IRQ0 = 32,          /* legacy PIC / IOAPIC IRQs: 32..55 */
    VEC_IA32 = 0x80,        /* int $0x80: i386 programs' system calls (sys_ia32.c) */
    VEC_IPI_RESCHED = 0xF0,
    VEC_IPI_HALT = 0xF1,
    VEC_IPI_TLB = 0xF2,
    VEC_APIC_ERROR = 0xFD,
    VEC_APIC_TIMER = 0xFE,
    VEC_SPURIOUS = 0xFF,
};

typedef void (*irq_handler_t)(struct trap_frame *f, void *ctx);

void idt_init(void);
void idt_load(void);
/* A handler that runs before the kernel lock is taken (smp.h); it returns
 * true if the interrupt needs nothing more. */
typedef bool (*trap_early_t)(struct trap_frame *f);
void trap_set_early(int vector, trap_early_t fn);
/* Register a handler for a vector >= 32. */
void trap_set_handler(int vector, irq_handler_t fn, void *ctx);

/* Work done on every return to user mode: rescheduling, signals. */
void trap_exit_to_user(struct trap_frame *f);
const char *exception_name(int vector);
void user_exception(struct trap_frame *f);
void trap_dump(const struct trap_frame *f);
/* int $0x80 from user mode: an i386 system call (sys_ia32.c). */
void ia32_syscall(struct trap_frame *f);
void arch_backtrace(uint64_t rbp);

#endif
