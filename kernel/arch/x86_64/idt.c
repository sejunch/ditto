/*
 * idt.c: the interrupt descriptor table and trap dispatch.
 *
 * Exceptions (vectors 0..31) from the kernel are fatal and end in a panic
 * with a register dump and backtrace (but for one inside a UEFI runtime
 * services call, which efi.c recovers from); from user mode they are handed to
 * the process layer (which turns them into signals).  Vectors 32..255 go
 * to whatever handler a driver registered.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/trap.h>
#include <arch/percpu.h>
#include <arch/cpu.h>
#include <arch/smp.h>
#include <arch/apic.h>
#include <kernel/printk.h>
#include <kernel/uaccess.h>
#include <lib/string.h>

struct idt_entry {
    uint16_t off_lo;
    uint16_t sel;
    uint8_t ist;
    uint8_t type;
    uint16_t off_mid;
    uint32_t off_hi;
    uint32_t zero;
} __packed;

static struct idt_entry idt[256] __aligned(16);
extern const uint64_t isr_table[256];

static struct {
    irq_handler_t fn;
    void *ctx;
} handlers[256];

static trap_early_t early[256];

static void set_gate(int v, uint64_t addr, int ist, int dpl)
{
    idt[v].off_lo = (uint16_t)addr;
    idt[v].sel = SEL_KCODE;
    idt[v].ist = (uint8_t)ist;
    idt[v].type = (uint8_t)(0x8E | (dpl << 5));   /* P, interrupt gate */
    idt[v].off_mid = (uint16_t)(addr >> 16);
    idt[v].off_hi = (uint32_t)(addr >> 32);
    idt[v].zero = 0;
}

void idt_init(void)
{
    for (int v = 0; v < 256; v++) set_gate(v, isr_table[v], 0, 0);
    set_gate(VEC_DF, isr_table[VEC_DF], 1, 0);
    set_gate(VEC_NMI, isr_table[VEC_NMI], 2, 0);
    set_gate(VEC_MC, isr_table[VEC_MC], 3, 0);
    /* int3 and into may be used from user mode (debuggers). */
    set_gate(VEC_BP, isr_table[VEC_BP], 0, 3);
    set_gate(VEC_OF, isr_table[VEC_OF], 0, 3);
    set_gate(VEC_IA32, isr_table[VEC_IA32], 0, 3);     /* int $0x80 from user mode */
    idt_load();
}

void idt_load(void)
{
    struct { uint16_t limit; uint64_t base; } __packed idtr = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile("lidt %0" :: "m"(idtr));
}

void trap_set_handler(int vector, irq_handler_t fn, void *ctx)
{
    BUG_ON(vector < 32 || vector > 255);
    handlers[vector].ctx = ctx;
    __atomic_store_n(&handlers[vector].fn, fn, __ATOMIC_RELEASE);
}

static const char *const exception_names[32] = {
    "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
    "invalid opcode", "device not available", "double fault", "coprocessor overrun",
    "invalid TSS", "segment not present", "stack fault", "general protection",
    "page fault", "reserved", "x87 floating point", "alignment check",
    "machine check", "SIMD floating point", "virtualization", "control protection",
    "reserved", "reserved", "reserved", "reserved", "reserved", "reserved",
    "hypervisor injection", "VMM communication", "security", "reserved",
};

void trap_dump(const struct trap_frame *f)
{
    printk("  rip %016lx  rsp %016lx  rflags %016lx\n", f->rip, f->rsp, f->rflags);
    printk("  rax %016lx  rbx %016lx  rcx %016lx\n", f->rax, f->rbx, f->rcx);
    printk("  rdx %016lx  rsi %016lx  rdi %016lx\n", f->rdx, f->rsi, f->rdi);
    printk("  rbp %016lx  r8  %016lx  r9  %016lx\n", f->rbp, f->r8, f->r9);
    printk("  r10 %016lx  r11 %016lx  r12 %016lx\n", f->r10, f->r11, f->r12);
    printk("  r13 %016lx  r14 %016lx  r15 %016lx\n", f->r13, f->r14, f->r15);
    printk("  cs %04lx  ss %04lx  cr2 %016lx  cr3 %016lx\n", f->cs, f->ss, read_cr2(), read_cr3());
}

/* Weak hooks the process and memory layers override. */
__attribute__((weak)) bool page_fault_handle(struct trap_frame *f, uint64_t addr) { (void)f; (void)addr; return false; }
__attribute__((weak)) void user_exception(struct trap_frame *f) { (void)f; }
__attribute__((weak)) void trap_exit_to_user(struct trap_frame *f) { (void)f; }
__attribute__((weak)) void irq_exit(struct trap_frame *f) { (void)f; }
__attribute__((weak)) const char *ksym_lookup(uint64_t addr, uint64_t *off) { (void)addr; (void)off; return NULL; }
__attribute__((weak)) bool efi_fault(struct trap_frame *f) { (void)f; return false; }

static void describe_page_fault(uint64_t err, uint64_t addr)
{
    printk("  %s %s at %#lx%s%s\n",
           err & 4 ? "user" : "kernel",
           err & 16 ? "instruction fetch" : err & 2 ? "write" : "read",
           addr,
           err & 1 ? " (protection violation)" : " (page not present)",
           err & 8 ? " (reserved bit set)" : "");
}

static __noreturn void kernel_exception(struct trap_frame *f)
{
    uint64_t cr2 = read_cr2();
    printk("\n*** CPU exception in kernel: %s (vector %lu, error %#lx) on CPU %u\n",
           exception_names[f->vector], f->vector, f->error, this_cpu()->id);
    if (f->vector == VEC_PF) describe_page_fault(f->error, cr2);
    uint64_t off;
    const char *sym = ksym_lookup(f->rip, &off);
    if (sym) printk("  at %s+%#lx\n", sym, off);
    trap_dump(f);
    arch_backtrace(f->rbp);
    panic("unrecoverable exception: %s", exception_names[f->vector]);
}

extern volatile bool smp_halting;

/* Interrupts taken, by CPU and vector (/proc/interrupts): counted before
 * anything else, lock-free, one CPU writing each row. */
uint32_t trap_counts[MAX_CPUS][256];

void trap_dispatch(struct trap_frame *f)
{
    uint64_t v = f->vector;

    /* An NMI can arrive anywhere, even inside the kernel lock's own code;
     * it takes no lock.  After a panic on another CPU it stops this one.
     * It may also arrive between a system call's entry and its swapgs, with
     * the GS base still the user's (any address, with FSGSBASE), so it does
     * not touch per-CPU data: the CPU is named by its local APIC ID. */
    if (v == VEC_NMI) {
        if (smp_halting) for (;;) __asm__ volatile("cli; hlt");
        printk("NMI received on APIC %u (rip %#lx)\n", lapic_id(), f->rip);
        return;
    }
    if (v >= 32 && v != VEC_IA32) trap_counts[this_cpu()->id][v]++;
    /* rdmsr_safe/wrmsr_safe: an MSR this CPU lacks.  Before the lock, since
     * the timer tick samples MSRs without it. */
    if (v == VEC_GP && !trap_from_user(f) && uaccess_fixup(f)) return;
    /* An i386 program's system call (int $0x80). */
    if (v == VEC_IA32 && trap_from_user(f)) {
        ia32_syscall(f);
        return;
    }
    if (v >= 32) {
        trap_early_t e = __atomic_load_n(&early[v], __ATOMIC_ACQUIRE);
        if (e && e(f)) return;
    }
    /* An exception inside a UEFI runtime services call is the firmware's: the
     * call is abandoned, not the kernel (efi.c).  Asked before anything
     * else, since the firmware's page table is still loaded. */
    if (v < 32 && v != VEC_MC && !trap_from_user(f) && efi_fault(f)) return;
    bool took = bkl_enter();

    if (v < 32) {
        if (v == VEC_PF && page_fault_handle(f, read_cr2())) {
            /* handled (demand paging, copy-on-write, user fault) */
        } else if (trap_from_user(f)) {
            user_exception(f);
        } else {
            kernel_exception(f);
        }
    } else {
        irq_handler_t fn = __atomic_load_n(&handlers[v].fn, __ATOMIC_ACQUIRE);
        if (fn) fn(f, handlers[v].ctx);
        else if (v != VEC_SPURIOUS) printk("unexpected interrupt %lu\n", v);
        irq_exit(f);
    }

    /* To user mode: trap_return lets the lock go.  Back into the kernel:
     * only if this interrupt took it (it came in on an idle CPU). */
    if (trap_from_user(f)) trap_exit_to_user(f);
    else if (took) bkl_exit();
}

void trap_set_early(int vector, trap_early_t fn)
{
    BUG_ON(vector < 32 || vector > 255);
    __atomic_store_n(&early[vector], fn, __ATOMIC_RELEASE);
}

const char *exception_name(int v)
{
    return v >= 0 && v < 32 ? exception_names[v] : "interrupt";
}

void arch_backtrace(uint64_t rbp)
{
    printk("  backtrace:\n");
    for (int depth = 0; rbp && depth < 32; depth++) {
        /* Only follow frames inside kernel memory. */
        if (rbp < 0xFFFF800000000000ULL || (rbp & 7)) break;
        uint64_t *frame = (uint64_t *)rbp;
        uint64_t ret = frame[1];
        if (!ret) break;
        uint64_t off;
        const char *sym = ksym_lookup(ret, &off);
        if (sym) printk("    %016lx  %s+%#lx\n", ret, sym, off);
        else printk("    %016lx\n", ret);
        rbp = frame[0];
    }
}

__attribute__((weak)) void arch_halt_others(void) {}
