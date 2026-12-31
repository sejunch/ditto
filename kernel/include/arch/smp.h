/*
 * smp.h: more than one CPU.
 *
 * The other CPUs (application processors, APs) are started at boot by
 * smp_init().  The kernel itself still runs on one CPU at a time: every
 * entry from user mode, every interrupt and the idle loop's call into the
 * scheduler take the kernel lock (the "big kernel lock"), and it is let go
 * on the way back to user mode and when a CPU goes idle.  User programs run
 * on all CPUs at once, which is where the time goes; the kernel's data
 * needs no new locking.  A few things run without the lock because the
 * lock holder may be waiting for them: TLB flush requests, the timer's
 * clock tick and NMIs.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ARCH_SMP_H
#define ARCH_SMP_H

/* The page the APs start in (real mode, below 1 MiB, page-aligned). */
#define SMP_TRAMP_BASE 0x7000

#ifndef __ASSEMBLER__
#include <kernel/types.h>

void smp_init(void);                /* start the other CPUs */
bool smp_started(void);             /* more than one CPU online */

/* The kernel lock.  bkl_enter() returns true if this call took it (the
 * CPU did not hold it yet); the caller then lets it go with bkl_exit(). */
bool bkl_enter(void);
void bkl_exit(void);
bool bkl_held(void);                /* by this CPU */
void bkl_leave_user(void);          /* trap_return, on the way to user mode */
/* Let a CPU that waits for the lock have a turn (cond_resched()): long
 * kernel loops would otherwise keep every other CPU out of the kernel. */
void bkl_yield(void);

/* Page tables: this CPU now uses `root` (for TLB flush requests). */
void smp_set_root(uint64_t root);
/* Entries for [start, end) of the address space `root` changed: make the
 * other CPUs that use it forget them.  Returns once they have. */
void tlb_shootdown(uint64_t root, uint64_t start, uint64_t end);
/* Kernel entries for [start, end) changed or went away: every CPU
 * forgets them, global ones included (this one too).  A range over 32
 * pages flushes everything. */
void tlb_shootdown_kernel(uint64_t start, uint64_t end);

void smp_send_resched(int cpu);     /* wake an idle CPU to run new work */

struct smp_stats {
    uint64_t bkl_waits;             /* times a CPU had to wait for the lock */
    uint64_t bkl_spins;             /* rounds spent waiting */
    uint64_t shootdowns;            /* TLB flush requests sent */
    uint64_t resched_ipis;
    uint64_t steals;                /* tasks an idle CPU took from another */
};
extern struct smp_stats smp_stats;
#endif
#endif
