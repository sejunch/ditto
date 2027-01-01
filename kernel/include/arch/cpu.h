/* cpu.h: control registers, MSRs, and other privileged instructions.
 * SPDX-License-Identifier: MIT */
#ifndef ARCH_CPU_H
#define ARCH_CPU_H

#include <kernel/types.h>

#define CR0_PE (1UL << 0)
#define CR0_MP (1UL << 1)
#define CR0_EM (1UL << 2)
#define CR0_TS (1UL << 3)
#define CR0_NE (1UL << 5)
#define CR0_WP (1UL << 16)
#define CR0_PG (1UL << 31)

#define CR4_TSD        (1UL << 2)
#define CR4_PAE        (1UL << 5)
#define CR4_PGE        (1UL << 7)
#define CR4_PCE        (1UL << 8)
#define CR4_OSFXSR     (1UL << 9)
#define CR4_OSXMMEXCPT (1UL << 10)
#define CR4_UMIP       (1UL << 11)
#define CR4_FSGSBASE   (1UL << 16)
#define CR4_OSXSAVE    (1UL << 18)
#define CR4_SMEP       (1UL << 20)
#define CR4_SMAP       (1UL << 21)

#define MSR_EFER          0xC0000080
#define MSR_STAR          0xC0000081
#define MSR_LSTAR         0xC0000082
#define MSR_CSTAR         0xC0000083
#define MSR_SFMASK        0xC0000084
#define MSR_FS_BASE       0xC0000100
#define MSR_GS_BASE       0xC0000101
#define MSR_KERNEL_GS_BASE 0xC0000102
#define MSR_APIC_BASE     0x1B
#define MSR_TSC_AUX       0xC0000103

#define EFER_SCE (1UL << 0)
#define EFER_LME (1UL << 8)
#define EFER_NXE (1UL << 11)

#define RFLAGS_CF  (1UL << 0)
#define RFLAGS_TF  (1UL << 8)
#define RFLAGS_IF  (1UL << 9)
#define RFLAGS_DF  (1UL << 10)
#define RFLAGS_IOPL (3UL << 12)
#define RFLAGS_NT  (1UL << 14)
#define RFLAGS_RF  (1UL << 16)
#define RFLAGS_AC  (1UL << 18)
#define RFLAGS_ID  (1UL << 21)

#define DEFINE_CR(n) \
    static inline uint64_t read_cr##n(void) { uint64_t v; __asm__ volatile("mov %%cr" #n ", %0" : "=r"(v)); return v; } \
    static inline void write_cr##n(uint64_t v) { __asm__ volatile("mov %0, %%cr" #n :: "r"(v) : "memory"); }
DEFINE_CR(0)
DEFINE_CR(2)
DEFINE_CR(3)
DEFINE_CR(4)
#undef DEFINE_CR

/* CR4.FSGSBASE is on: user code may set its FS and GS bases itself
 * (wrfsbase), so the kernel reads them back when it switches tasks. */
extern bool fsgsbase_enabled;

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

/* The same, for MSRs the CPU may not have: 0, or -1 after a #GP
 * (uaccess.S; the fault is recovered through the exception table). */
int rdmsr_safe(uint32_t msr, uint64_t *val);
int wrmsr_safe(uint32_t msr, uint64_t val);

/* The current FS base, read and written without an MSR access where
 * CR4.FSGSBASE is on (rdmsr and wrmsr are slow, microcoded instructions;
 * rdfsbase and wrfsbase take a few cycles). */
static inline uint64_t fs_base_read(void)
{
    if (fsgsbase_enabled) {
        uint64_t v;
        __asm__ volatile("rdfsbase %0" : "=r"(v));
        return v;
    }
    return rdmsr(MSR_FS_BASE);
}

static inline void fs_base_write(uint64_t v)
{
    if (fsgsbase_enabled) __asm__ volatile("wrfsbase %0" :: "r"(v) : "memory");
    else wrmsr(MSR_FS_BASE, v);
}

static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}

static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t read_rflags(void)
{
    uint64_t f;
    __asm__ volatile("pushfq; popq %0" : "=r"(f));
    return f;
}

static inline void cli(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void sti(void) { __asm__ volatile("sti" ::: "memory"); }
static inline void hlt(void) { __asm__ volatile("hlt" ::: "memory"); }
static inline void cpu_relax(void) { __asm__ volatile("pause" ::: "memory"); }
static inline void invlpg(vaddr_t va) { __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory"); }

static inline bool irqs_enabled(void) { return read_rflags() & RFLAGS_IF; }

/* Save and disable interrupts; restore the saved state later. */
static inline uint64_t irq_save(void) { uint64_t f = read_rflags(); cli(); return f; }
static inline void irq_restore(uint64_t f) { if (f & RFLAGS_IF) sti(); }

#define barrier() __asm__ volatile("" ::: "memory")

/* Features detected at boot (arch/x86_64/cpu.c). */
struct cpu_features {
    char vendor[13];
    char brand[49];
    bool nx, pge, pdpe1gb, fxsr, sse, sse2, xsave, avx, rdrand, rdseed,
         fsgsbase, smep, smap, umip, invariant_tsc, apic, x2apic, tsc_deadline;
    uint32_t family, model, stepping;
};
extern struct cpu_features cpu_features;
void cpu_detect(void);
void cpu_init_bsp(void);
void syscall_init_cpu(void);

#endif
