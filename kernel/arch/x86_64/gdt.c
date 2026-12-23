/*
 * gdt.c: segment descriptors and the TSS.
 *
 * Long mode ignores segment bases and limits (except FS/GS), but the GDT
 * still decides privilege levels, and the TSS holds the stack pointers the
 * CPU switches to when an interrupt arrives from user mode (rsp0) or on a
 * fault that needs a known-good stack (IST).
 *
 * The order of the user selectors is fixed by SYSRET: it loads
 * CS = STAR[63:48] + 16 and SS = STAR[63:48] + 8.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/percpu.h>
#include <arch/cpu.h>
#include <kernel/printk.h>
#include <kernel/task.h>
#include <lib/string.h>

struct cpu cpus[MAX_CPUS];
int cpu_count = 1;

/* IST stacks: 1 = double fault, 2 = NMI, 3 = machine check. */
#define IST_STACK_SIZE 8192
static uint8_t ist_stacks[MAX_CPUS][3][IST_STACK_SIZE] __aligned(16);

static uint64_t seg(uint32_t flags)
{
    /* flags: access byte in bits 8..15, flags nibble in 20..23 of the
     * high dword; base 0, limit 0xFFFFF. */
    return 0x000F00000000FFFFULL | ((uint64_t)flags << 32);
}

void gdt_init_cpu(struct cpu *c)
{
    memset(c->gdt, 0, sizeof c->gdt);
    c->gdt[1] = seg(0x00209A00);    /* kernel code: P, DPL0, code, L */
    c->gdt[2] = seg(0x00009200);    /* kernel data: P, DPL0, data, W */
    c->gdt[3] = seg(0x00CFFA00);    /* user code 32: P, DPL3, D, 4 GiB */
    /* User data: P, DPL3, W, and for 32-bit code (compatibility mode, as
     * WoW64 and i386 programs run) a 4 GiB limit and a 32-bit stack (B);
     * 64-bit code ignores both. */
    c->gdt[4] = seg(0x00CFF200);
    c->gdt[5] = seg(0x0020FA00);    /* user code 64: P, DPL3, L */

    memset(&c->tss, 0, sizeof c->tss);
    c->tss.iomap_base = sizeof c->tss;  /* no I/O permission bitmap */
    for (int i = 0; i < 3; i++)
        c->tss.ist[i] = (uint64_t)&ist_stacks[c->id][i][IST_STACK_SIZE];

    uint64_t base = (uint64_t)&c->tss;
    uint64_t limit = sizeof c->tss - 1;
    c->gdt[6] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) |
                (0x89ULL << 40) |                   /* P, 64-bit TSS (available) */
                (((limit >> 16) & 0xF) << 48) |
                (((base >> 24) & 0xFF) << 56);
    c->gdt[7] = base >> 32;

    struct { uint16_t limit; uint64_t base; } __packed gdtr = {
        sizeof c->gdt - 1, (uint64_t)c->gdt,
    };
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq %1\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw %w2, %%ds\n\t"
        "movw %w2, %%es\n\t"
        "movw %w2, %%ss\n\t"
        "movw %w3, %%fs\n\t"
        "movw %w3, %%gs\n\t"
        :
        : "m"(gdtr), "i"((uint64_t)SEL_KCODE), "r"(SEL_KDATA), "r"(0)
        : "rax", "memory");
    __asm__ volatile("ltr %w0" :: "r"(SEL_TSS));

    /* Loading GS cleared its base: point it back at this CPU. */
    c->self = c;
    wrmsr(MSR_GS_BASE, (uint64_t)c);
    wrmsr(MSR_KERNEL_GS_BASE, 0);
}

/* ---- i386 thread-local storage ----
 * An i386 program's threads each have three TLS descriptors
 * (set_thread_area); while one runs they are entries GDT_TLS.. of its
 * CPU's GDT, and its GS selects one of them. */

void tls_load(struct task *t)
{
    struct cpu *c = this_cpu();
    for (int i = 0; i < GDT_TLS_N; i++) c->gdt[GDT_TLS + i] = t->tls[i];
}

uint32_t tls_base(const struct task *t, uint16_t sel)
{
    int i = (sel >> 3) - GDT_TLS;
    if (!(sel & 4) && i >= 0 && i < GDT_TLS_N) {
        uint64_t d = t->tls[i];
        return (uint32_t)(((d >> 16) & 0xFFFFFF) | ((d >> 32) & 0xFF000000));
    }
    return 0;
}

void set_user_gs(struct task *t, uint16_t sel)
{
    t->user_gs = sel;
    /* In the kernel the user's GS base waits in KERNEL_GS_BASE: swap it in
     * for the load, so the kernel's own GS base is not touched. */
    uint64_t f;
    __asm__ volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(f) :: "memory");
    __asm__ volatile("swapgs\n\tmovw %w0, %%gs\n\tswapgs" :: "r"(sel) : "memory");
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
}
