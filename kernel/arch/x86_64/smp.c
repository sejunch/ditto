/*
 * smp.c: starting the other CPUs, the kernel lock, and the messages CPUs
 * send each other (inter-processor interrupts).
 *
 * Starting a CPU.  The firmware lists the CPUs in the ACPI MADT (acpi.c).
 * For each one the bootstrap CPU prepares an idle task with its own kernel
 * stack, copies the real-mode trampoline (trampoline.S) to SMP_TRAMP_BASE
 * and sends INIT, STARTUP, STARTUP.  The new CPU climbs to long mode on a
 * small set of page tables that map the trampoline page at its own
 * address, calls smp_ap_main(), switches to the kernel's page tables and
 * sets itself up the way kmain() set up the first CPU: segments and TSS,
 * the interrupt table, control registers, FPU, local APIC and its timer.
 * Then it says it is online and waits for the go-ahead, so a CPU that
 * comes up late never counts.  CPUs are started one at a time; the
 * trampoline's data is shared.
 *
 * The kernel lock.  A ticket lock that also remembers its owner, so a CPU
 * can ask "do I hold it?" (an interrupt that arrives while this CPU is in
 * the kernel must not take it again).  It is held per CPU, not per task:
 * the scheduler switches tasks while holding it, the task that runs next
 * keeps it, and it is let go only on the way out to user mode (trap_return)
 * or when the idle loop has nothing to run.  The bootstrap CPU holds it
 * from the first instruction of kmain().
 *
 * While a CPU waits for the lock it still answers TLB flush requests (the
 * holder may be waiting for exactly that), with interrupts off.
 *
 * TLB flushes.  When the lock holder takes away or changes a mapping that
 * other CPUs may have cached (munmap, mprotect, copy-on-write), it posts
 * one request (address space, range) and a bit per CPU whose CR3 is that
 * address space, sends them VEC_IPI_TLB, and waits until every bit is
 * clear.  The handler runs without the lock.  Mappings that only appear
 * (a first touch) need nothing: the TLB never caches a missing page, and a
 * stale read-only entry only costs a spurious fault that the fault handler
 * already recognises.  The kernel's own half is shared by every address
 * space: mappings that only appear need nothing, but a change of cache
 * mode (set_memory_uc and friends) or a vunmap goes to every CPU
 * (tlb_shootdown_kernel), global entries included.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/smp.h>
#include <arch/apic.h>
#include <arch/cpu.h>
#include <arch/fpu.h>
#include <arch/paging.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <kernel/acpi.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/task.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/cpufreq.h>
#include <kernel/vmm.h>
#include <lib/string.h>

struct smp_stats smp_stats;

/* ---- the kernel lock ---- */

static struct {
    volatile uint32_t next;         /* tickets handed out */
    volatile uint32_t serving;      /* ticket that may enter */
    volatile int owner;             /* CPU id, -1 = free */
} bkl = { 1, 0, 0 };                /* CPU 0 holds ticket 0 from boot */

static void tlb_poll(void);

static inline int my_id(void) { return (int)this_cpu()->id; }

bool bkl_held(void)
{
    return __atomic_load_n(&bkl.owner, __ATOMIC_RELAXED) == my_id();
}

/* Interrupts must be off: an interrupt that took the lock on top of a
 * half-taken ticket would wait for itself. */
bool bkl_enter(void)
{
    int me = my_id();
    if (__atomic_load_n(&bkl.owner, __ATOMIC_RELAXED) == me) return false;
    uint32_t t = __atomic_fetch_add(&bkl.next, 1, __ATOMIC_RELAXED);
    if (__atomic_load_n(&bkl.serving, __ATOMIC_ACQUIRE) != t) {
        uint64_t spins = 0;
        while (__atomic_load_n(&bkl.serving, __ATOMIC_ACQUIRE) != t) {
            tlb_poll();
            cpu_relax();
            spins++;
        }
        __atomic_add_fetch(&smp_stats.bkl_waits, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&smp_stats.bkl_spins, spins, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&bkl.owner, me, __ATOMIC_RELAXED);
    return true;
}

void bkl_exit(void)
{
    if (__atomic_load_n(&bkl.owner, __ATOMIC_RELAXED) != my_id())
        panic("bkl_exit: CPU %d does not hold the kernel lock (owner %d)", my_id(), bkl.owner);
    __atomic_store_n(&bkl.owner, -1, __ATOMIC_RELAXED);
    __atomic_store_n(&bkl.serving, bkl.serving + 1, __ATOMIC_RELEASE);
}

void bkl_yield(void)
{
    uint32_t serving = __atomic_load_n(&bkl.serving, __ATOMIC_RELAXED);
    if (__atomic_load_n(&bkl.next, __ATOMIC_RELAXED) - serving <= 1) return;   /* nobody waits */
    uint64_t f = irq_save();        /* see bkl_enter() */
    bkl_exit();
    bkl_enter();                    /* behind everyone who was waiting */
    irq_restore(f);
}

void bkl_leave_user(void)
{
    if (__atomic_load_n(&bkl.owner, __ATOMIC_RELAXED) == my_id()) bkl_exit();
}

/* ---- TLB flush requests ---- */

static uint64_t active_root[MAX_CPUS];     /* CR3 of each CPU */
static struct { uint64_t root, start, end; } tlb_req;
static volatile uint64_t tlb_pending;      /* one bit per CPU still to flush */

#define TLB_FULL_FLUSH_PAGES 32

void smp_set_root(uint64_t root)
{
    __atomic_store_n(&active_root[my_id()], root, __ATOMIC_RELEASE);
}

#define TLB_KERNEL_ROOT 1          /* tlb_req.root of kernel requests (no CR3 is odd) */

/* Kernel entries, global ones too: invlpg drops those, a CR3 reload
 * does not. */
static void tlb_flush_kernel_local(uint64_t start, uint64_t end)
{
    if (end - start > TLB_FULL_FLUSH_PAGES * PAGE_SIZE) {
        uint64_t cr4 = read_cr4();
        if (cr4 & CR4_PGE) {
            write_cr4(cr4 & ~CR4_PGE);
            write_cr4(cr4);
        } else {
            write_cr3(read_cr3());
        }
        return;
    }
    for (uint64_t va = start; va < end; va += PAGE_SIZE) invlpg(va);
}

static void tlb_flush_local(void)
{
    if (tlb_req.root == TLB_KERNEL_ROOT) {
        tlb_flush_kernel_local(tlb_req.start, tlb_req.end);
        return;
    }
    uint64_t cr3 = read_cr3();
    if ((cr3 & PTE_ADDR_MASK) != tlb_req.root) return;
    if (tlb_req.end - tlb_req.start > TLB_FULL_FLUSH_PAGES * PAGE_SIZE) {
        write_cr3(cr3);
        return;
    }
    for (uint64_t va = tlb_req.start; va < tlb_req.end; va += PAGE_SIZE) invlpg(va);
}

static void tlb_poll(void)
{
    uint64_t bit = 1ULL << my_id();
    if (!(__atomic_load_n(&tlb_pending, __ATOMIC_ACQUIRE) & bit)) return;
    tlb_flush_local();
    __atomic_fetch_and(&tlb_pending, ~bit, __ATOMIC_RELEASE);
}

void tlb_shootdown(uint64_t root, uint64_t start, uint64_t end)
{
    if (cpu_count == 1 || start >= end) return;
    int me = my_id();
    uint64_t mask = 0;
    for (int i = 0; i < cpu_count; i++)
        if (i != me && __atomic_load_n(&active_root[i], __ATOMIC_ACQUIRE) == root)
            mask |= 1ULL << i;
    if (!mask) return;
    tlb_req.root = root;
    tlb_req.start = start;
    tlb_req.end = end;
    __atomic_store_n(&tlb_pending, mask, __ATOMIC_RELEASE);
    for (int i = 0; i < cpu_count; i++)
        if (mask & (1ULL << i)) lapic_send_ipi(cpus[i].apic_id, VEC_IPI_TLB);
    while (__atomic_load_n(&tlb_pending, __ATOMIC_ACQUIRE)) cpu_relax();
    __atomic_add_fetch(&smp_stats.shootdowns, 1, __ATOMIC_RELAXED);
}

void tlb_shootdown_kernel(uint64_t start, uint64_t end)
{
    if (start >= end) return;
    start = ALIGN_DOWN(start, PAGE_SIZE);
    uint64_t f = irq_save();
    tlb_flush_kernel_local(start, end);
    irq_restore(f);
    if (cpu_count == 1) return;
    int me = my_id();
    uint64_t mask = 0;
    for (int i = 0; i < cpu_count; i++)
        if (i != me && __atomic_load_n(&active_root[i], __ATOMIC_ACQUIRE))
            mask |= 1ULL << i;      /* started: it may hold kernel entries */
    if (!mask) return;
    tlb_req.root = TLB_KERNEL_ROOT;
    tlb_req.start = start;
    tlb_req.end = end;
    __atomic_store_n(&tlb_pending, mask, __ATOMIC_RELEASE);
    for (int i = 0; i < cpu_count; i++)
        if (mask & (1ULL << i)) lapic_send_ipi(cpus[i].apic_id, VEC_IPI_TLB);
    while (__atomic_load_n(&tlb_pending, __ATOMIC_ACQUIRE)) cpu_relax();
    __atomic_add_fetch(&smp_stats.shootdowns, 1, __ATOMIC_RELAXED);
}

static bool tlb_ipi(struct trap_frame *f)
{
    (void)f;
    lapic_eoi();
    tlb_poll();
    return true;                    /* done: no kernel lock, no rescheduling */
}

/* ---- rescheduling ---- */

void smp_send_resched(int cpu)
{
    __atomic_add_fetch(&smp_stats.resched_ipis, 1, __ATOMIC_RELAXED);
    lapic_send_ipi(cpus[cpu].apic_id, VEC_IPI_RESCHED);
}

/* The sender already set need_resched; the interrupt only wakes the CPU
 * (from hlt, or from user mode so it passes through trap_exit_to_user). */
static void resched_ipi(struct trap_frame *f, void *ctx)
{
    (void)f; (void)ctx;
    lapic_eoi();
    this_cpu()->need_resched = true;
}

/* ---- stopping everything (panic) ---- */

volatile bool smp_halting;

void arch_halt_others(void)
{
    if (cpu_count == 1) return;
    smp_halting = true;
    lapic_send_nmi_all_but_self();
}

/* ---- starting the other CPUs ---- */

extern char smp_tramp_start[], smp_tramp_end[];
extern char smp_tramp_cr3[], smp_tramp_efer[], smp_tramp_stack[], smp_tramp_entry[], smp_tramp_arg[];

static volatile bool ap_go[MAX_CPUS];

static void *tramp_field(const char *sym)
{
    return (char *)phys_to_virt(SMP_TRAMP_BASE) + (sym - smp_tramp_start);
}

__noreturn void smp_ap_main(struct cpu *c);
__noreturn void smp_ap_main(struct cpu *c)
{
    write_cr3(kernel_root);         /* off the trampoline's tables */
    gdt_init_cpu(c);                /* GS now points at c */
    idt_load();
    cpu_init_bsp();                 /* same control registers as CPU 0 */
    paging_init_pat();              /* and the same PAT (WC is entry 1) */
    cpufreq_init_cpu();             /* and ask for speed as CPU 0 did */
    fpu_init_cpu();
    lapic_init();
    smp_set_root(kernel_root);
    timer_init_ap();
    __atomic_store_n(&c->online, true, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&ap_go[c->id], __ATOMIC_ACQUIRE)) cpu_relax();
    cpu_idle();                     /* never holds the lock here */
}

bool smp_started(void) { return cpu_count > 1; }

/* Page tables for the climb: the trampoline's page at its own address
 * (the first 2 MiB, one large page) and the kernel half shared with
 * kernel_root.  CR3 is loaded in 32-bit mode, so the top table must be
 * below 4 GiB. */
static paddr_t tramp_tables[3];

static paddr_t build_tramp_tables(void)
{
    for (int i = 0; i < 3; i++) {
        tramp_tables[i] = alloc_page_phys(GFP_ZERO | GFP_DMA32);
        if (!tramp_tables[i]) return 0;
    }
    pte_t *pml4 = phys_to_virt(tramp_tables[0]);
    pte_t *pdpt = phys_to_virt(tramp_tables[1]);
    pte_t *pd = phys_to_virt(tramp_tables[2]);
    const pte_t *kpml4 = phys_to_virt(kernel_root);
    for (int i = 256; i < 512; i++) pml4[i] = kpml4[i];
    pml4[0] = tramp_tables[1] | PTE_P | PTE_W;
    pdpt[0] = tramp_tables[2] | PTE_P | PTE_W;
    pd[0] = 0 | PTE_P | PTE_W | PTE_PS;
    return tramp_tables[0];
}

static bool start_cpu(int id, uint8_t apic_id)
{
    struct cpu *c = &cpus[id];
    c->id = (uint32_t)id;
    c->apic_id = apic_id;
    void *stack = vmalloc(KSTACK_SIZE);
    if (!stack) return false;
    struct task *idle = sched_make_idle(id, stack, (uint64_t)stack + KSTACK_SIZE);
    if (!idle) { vfree(stack); return false; }

    *(uint64_t *)tramp_field(smp_tramp_stack) = idle->kstack_top;
    *(uint64_t *)tramp_field(smp_tramp_entry) = (uint64_t)smp_ap_main;
    *(uint64_t *)tramp_field(smp_tramp_arg) = (uint64_t)c;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    lapic_send_init_sipi(apic_id, SMP_TRAMP_BASE >> 12);
    for (int waited = 0; waited < 2000; waited++) {     /* up to 200 ms */
        if (__atomic_load_n(&c->online, __ATOMIC_ACQUIRE)) return true;
        udelay(100);
    }
    /* Never came up: leave its slot unused.  The idle task stays (the
     * CPU might still wake and run on that stack). */
    return false;
}

void smp_init(void)
{
    trap_set_early(VEC_IPI_TLB, tlb_ipi);
    trap_set_handler(VEC_IPI_RESCHED, resched_ipi, NULL);
    smp_set_root(kernel_root);
    cpus[0].online = true;

    int want = acpi.ncpus;
    const char *arg = boot_cmdline_get("cpus");       /* cpus=N: use at most N */
    if (arg) {
        int n = 0;
        for (const char *p = arg; *p >= '0' && *p <= '9'; p++) n = n * 10 + (*p - '0');
        if (n >= 1 && n < want) want = n;
    }
    if (boot_cmdline_has("nosmp")) want = 1;
    if (want > MAX_CPUS) want = MAX_CPUS;
    if (want <= 1) {
        printk("smp: 1 CPU\n");
        return;
    }

    size_t size = (size_t)(smp_tramp_end - smp_tramp_start);
    memcpy(phys_to_virt(SMP_TRAMP_BASE), smp_tramp_start, size);
    paddr_t root = build_tramp_tables();
    if (!root) { printk("smp: no memory for the start-up page tables\n"); return; }
    *(uint32_t *)tramp_field(smp_tramp_cr3) = (uint32_t)root;
    *(uint32_t *)tramp_field(smp_tramp_efer) = EFER_LME | (cpu_features.nx ? EFER_NXE : 0);

    uint32_t bsp = cpus[0].apic_id;
    int failed = 0;
    for (int i = 0; i < acpi.ncpus && cpu_count < want; i++) {
        uint8_t apic_id = acpi.cpu_apic_ids[i];
        if (apic_id == bsp) continue;
        int id = cpu_count;
        if (start_cpu(id, apic_id)) {
            cpu_count = id + 1;
            __atomic_store_n(&ap_go[id], true, __ATOMIC_RELEASE);
        } else {
            printk("smp: CPU with APIC id %u did not start\n", apic_id);
            failed++;
        }
    }
    if (!failed)                    /* a late starter may still be climbing */
        for (int i = 0; i < 3; i++) free_page_phys(tramp_tables[i]);
    printk("smp: %d CPUs online%s\n", cpu_count, failed ? " (some did not start)" : "");
}
