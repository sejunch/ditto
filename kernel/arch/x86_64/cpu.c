/*
 * cpu.c: CPU feature detection and per-CPU control register setup.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/cpu.h>
#include <arch/percpu.h>
#include <kernel/printk.h>
#include <lib/string.h>

bool fsgsbase_enabled;

struct cpu_features cpu_features;

void cpu_detect(void)
{
    struct cpu_features *f = &cpu_features;
    uint32_t a, b, c, d;

    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t max_leaf = a;
    memcpy(f->vendor + 0, &b, 4);
    memcpy(f->vendor + 4, &d, 4);
    memcpy(f->vendor + 8, &c, 4);
    f->vendor[12] = 0;

    cpuid(1, 0, &a, &b, &c, &d);
    f->stepping = a & 0xF;
    f->model = (a >> 4) & 0xF;
    f->family = (a >> 8) & 0xF;
    if (f->family == 0xF) f->family += (a >> 20) & 0xFF;
    if (f->family >= 6) f->model |= ((a >> 16) & 0xF) << 4;
    f->fxsr = d & (1 << 24);
    f->sse = d & (1 << 25);
    f->sse2 = d & (1 << 26);
    f->apic = d & (1 << 9);
    f->pge = d & (1 << 13);
    f->x2apic = c & (1 << 21);
    f->tsc_deadline = c & (1 << 24);
    f->xsave = c & (1 << 26);
    f->avx = c & (1 << 28);
    f->rdrand = c & (1 << 30);

    if (max_leaf >= 7) {
        cpuid(7, 0, &a, &b, &c, &d);
        f->fsgsbase = b & (1 << 0);
        f->smep = b & (1 << 7);
        f->rdseed = b & (1 << 18);
        f->smap = b & (1 << 20);
        f->umip = c & (1 << 2);
    }

    cpuid(0x80000000, 0, &a, &b, &c, &d);
    uint32_t max_ext = a;
    if (max_ext >= 0x80000001) {
        cpuid(0x80000001, 0, &a, &b, &c, &d);
        f->nx = d & (1 << 20);
        f->pdpe1gb = d & (1 << 26);
    }
    if (max_ext >= 0x80000004) {
        uint32_t *p = (uint32_t *)f->brand;
        for (uint32_t leaf = 0x80000002; leaf <= 0x80000004; leaf++, p += 4)
            cpuid(leaf, 0, &p[0], &p[1], &p[2], &p[3]);
        f->brand[48] = 0;
    }
    if (max_ext >= 0x80000007) {
        cpuid(0x80000007, 0, &a, &b, &c, &d);
        f->invariant_tsc = d & (1 << 8);
    }
}

/*
 * Control registers every CPU gets:
 *  - SSE on (user programs use it; the kernel is built without it), with
 *    FXSAVE/FXRSTOR for context switches.
 *  - CR4.TSD: user-mode RDTSC traps.  Time is an input like any other, so
 *    the kernel must see every read to record and replay it.
 *  - CR4.PCE off: RDPMC traps too, for the same reason.
 *  - SMEP/SMAP/UMIP when available: the kernel never executes or touches
 *    user memory by accident, and user code cannot read descriptor tables.
 */
void cpu_init_bsp(void)
{
    uint64_t cr0 = read_cr0();
    cr0 &= ~(CR0_EM | CR0_TS);
    cr0 |= CR0_MP | CR0_NE | CR0_WP;
    write_cr0(cr0);

    uint64_t cr4 = read_cr4();
    cr4 |= CR4_OSFXSR | CR4_OSXMMEXCPT | CR4_TSD;
    cr4 &= ~CR4_PCE;
    if (cpu_features.pge) cr4 |= CR4_PGE;
    if (cpu_features.smep) cr4 |= CR4_SMEP;
    if (cpu_features.smap) { cr4 |= CR4_SMAP; extern bool smap_enabled; smap_enabled = true; }
    if (cpu_features.umip) cr4 |= CR4_UMIP;
    if (cpu_features.fsgsbase) { cr4 |= CR4_FSGSBASE; fsgsbase_enabled = true; }
    write_cr4(cr4);

    if (!cpu_features.fxsr || !cpu_features.sse2)
        panic("this CPU lacks SSE2/FXSR, which x86-64 requires");

    __asm__ volatile("fninit");
    uint32_t mxcsr = 0x1F80;    /* all exceptions masked, round to nearest */
    __asm__ volatile("ldmxcsr %0" :: "m"(mxcsr));

    uint64_t efer = rdmsr(MSR_EFER);
    if (cpu_features.nx) efer |= EFER_NXE;
    efer |= EFER_SCE;
    wrmsr(MSR_EFER, efer);
    syscall_init_cpu();
}

/*
 * SYSCALL/SYSRET setup.  STAR holds the selector bases: SYSCALL loads
 * CS = STAR[47:32] (kernel code) and SS = that + 8; SYSRET would load
 * CS = STAR[63:48] + 16 and SS = STAR[63:48] + 8, which with 0x1B gives
 * the 64-bit user code 0x2B and user data 0x23 of our GDT.  SFMASK clears
 * IF (no interrupt before the stack switch), TF, DF, AC and NT.
 */
extern char syscall_entry[];

void syscall_init_cpu(void)
{
    wrmsr(MSR_STAR, ((uint64_t)SEL_UCODE32 << 48) | ((uint64_t)SEL_KCODE << 32));
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    wrmsr(MSR_CSTAR, 0);
    wrmsr(MSR_SFMASK, RFLAGS_IF | RFLAGS_TF | RFLAGS_DF | RFLAGS_AC | RFLAGS_NT | RFLAGS_IOPL);
}
