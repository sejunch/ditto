/*
 * percpu.h: per-CPU data, reached through the GS base.
 *
 * In kernel mode GS points at the running CPU's `struct cpu`; the first
 * field points at itself so `this_cpu()` is one load.  On entry from user
 * mode the trap and syscall paths `swapgs` to get here.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ARCH_PERCPU_H
#define ARCH_PERCPU_H

/* Shared with assembly (syscall.S). */
#define CPU_OFF_KERNEL_RSP 8
#define CPU_OFF_USER_RSP   16
#define CPU_OFF_CURRENT    24
#define SEL_KCODE   0x08
#define SEL_KDATA   0x10
#define SEL_UCODE32 0x1B
#define SEL_UDATA   0x23
#define SEL_UCODE   0x2B
#define SEL_TSS     0x30

#ifndef __ASSEMBLER__
#include <kernel/types.h>

struct task;

struct tss {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __packed;

#define GDT_ENTRIES 12  /* null, kcode, kdata, ucode32, udata, ucode64, tss(2), spare, 3 TLS */
#define GDT_TLS     9   /* the i386 TLS entries (set_thread_area): 9, 10, 11 */
#define GDT_TLS_N   3

struct cpu {
    struct cpu *self;           /* offset 0: used by this_cpu() */
    uint64_t kernel_rsp;        /* offset 8: syscall entry loads this */
    uint64_t user_rsp;          /* offset 16: syscall entry saves user rsp here */
    struct task *curr;          /* offset 24: the running task */
    uint32_t id;                /* 0 = bootstrap CPU */
    uint32_t apic_id;
    bool online;
    uint64_t ticks;             /* scheduler ticks taken on this CPU */
    uint64_t next_tick_ns;      /* one-shot timer: when this CPU's next tick is due */
    uint64_t timer_armed_ns;    /* one-shot timer: when it is set to fire */
    bool tick_due;              /* this timer interrupt is a tick */
    uint64_t idle_ticks;
    uint64_t user_ticks, system_ticks;  /* split of the busy ticks (/proc/stat) */
    int preempt_count;          /* >0: no rescheduling */
    bool need_resched;
    struct task *idle_task;
    void *runq;                 /* struct runq * (sched.c) */
    uint64_t gdt[GDT_ENTRIES] __aligned(16);
    struct tss tss __aligned(16);
};


#define MAX_CPUS 64

extern struct cpu cpus[MAX_CPUS];
extern int cpu_count;

static inline struct cpu *this_cpu(void)
{
    struct cpu *c;
    __asm__ volatile("movq %%gs:0, %0" : "=r"(c));
    return c;
}


_Static_assert(__builtin_offsetof(struct cpu, kernel_rsp) == CPU_OFF_KERNEL_RSP, "cpu layout");
_Static_assert(__builtin_offsetof(struct cpu, user_rsp) == CPU_OFF_USER_RSP, "cpu layout");
_Static_assert(__builtin_offsetof(struct cpu, curr) == CPU_OFF_CURRENT, "cpu layout");

void gdt_init_cpu(struct cpu *c);
/* i386 TLS (gdt.c): put the thread's descriptors in this CPU's GDT, and load
 * the user GS selector (from the kernel, with the user's GS base in place). */
struct task;
void tls_load(struct task *t);
void set_user_gs(struct task *t, uint16_t sel);
uint32_t tls_base(const struct task *t, uint16_t sel);   /* the base GS selects, 0 for none */

#endif /* __ASSEMBLER__ */
#endif
