/*
 * irq.c: device interrupt routing.
 *
 * Vectors 0x30..0xEF are handed out to devices.  Each handler is wrapped
 * so the core counts the interrupt and acknowledges the controller after
 * the handler returns, so drivers never deal with EOIs.
 *
 * With an I/O APIC (every PC since ~2005, and QEMU) ISA IRQs go through
 * it with the MADT's overrides and the 8259s stay masked.  Without one the
 * 8259s are used directly on vectors 0x20..0x2F.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/irq.h>
#include <kernel/acpi.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <arch/apic.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <lib/format.h>
#include <lib/string.h>

#define VEC_DEV_FIRST 0x30
#define VEC_DEV_LAST  0xEF

struct irq_desc {
    irq_fn_t fn;
    void *ctx;
    const char *name;
    enum { SRC_NONE, SRC_PIC, SRC_IOAPIC, SRC_MSI } src;
    uint32_t line;                  /* ISA IRQ for the PIC, GSI for the I/O APIC */
    uint64_t count;
};

static struct irq_desc descs[256];
static int isa_vector[16] = { [0 ... 15] = -1 };
static bool use_ioapic;
static spinlock_t lock = SPINLOCK_INIT("irq");

bool irq_using_ioapic(void) { return use_ioapic; }

static void dispatch(struct trap_frame *f, void *arg)
{
    struct irq_desc *d = arg;
    d->count++;
    irq_fn_t fn = *(irq_fn_t volatile *)&d->fn;
    if (fn) fn(*(void *volatile *)&d->ctx);
    if (d->src == SRC_PIC) pic_eoi((uint8_t)d->line);
    else lapic_eoi();
}

void irq_init(void)
{
    pic_init();                     /* remap away from exceptions, all masked */
    ioapic_init();
    use_ioapic = ioapic_count() > 0;
    if (use_ioapic)
        pic_disable();
    printk("irq: routing through %s\n", use_ioapic ? "I/O APIC" : "8259 PIC");
}

static int alloc_vector(void)
{
    for (int v = VEC_DEV_FIRST; v <= VEC_DEV_LAST; v++)
        if (descs[v].src == SRC_NONE && v != VEC_IA32)     /* 0x80: i386 system calls */
            return v;
    return -ENOSPC;
}

static int attach(int vec, int src, uint32_t line, irq_fn_t fn, void *ctx, const char *name)
{
    struct irq_desc *d = &descs[vec];
    d->fn = fn;
    d->ctx = ctx;
    d->name = name;
    d->src = src;
    d->line = line;
    d->count = 0;
    trap_set_handler(vec, dispatch, d);
    return vec;
}

int irq_request_isa(uint8_t irq, irq_fn_t fn, void *ctx, const char *name)
{
    if (irq > 15 || irq == 2) return -EINVAL;
    uint64_t f = spin_lock_irqsave(&lock);
    int vec;
    if (isa_vector[irq] >= 0) {
        spin_unlock_irqrestore(&lock, f);
        return -EBUSY;              /* no sharing of ISA lines */
    }
    if (use_ioapic) {
        bool low, level;
        uint32_t gsi = acpi_isa_gsi(irq, &low, &level);
        vec = alloc_vector();
        if (vec >= 0) {
            attach(vec, SRC_IOAPIC, gsi, fn, ctx, name);
            ioapic_route(gsi, (uint8_t)vec, cpus[0].apic_id, low, level);
            ioapic_mask(gsi, false);
        }
    } else {
        vec = VEC_IRQ0 + irq;
        attach(vec, SRC_PIC, irq, fn, ctx, name);
        pic_mask(irq, false);
    }
    if (vec >= 0) isa_vector[irq] = vec;
    spin_unlock_irqrestore(&lock, f);
    return vec;
}

void irq_mask_isa(uint8_t irq, bool masked)
{
    if (irq > 15 || isa_vector[irq] < 0) return;
    struct irq_desc *d = &descs[isa_vector[irq]];
    if (d->src == SRC_PIC) pic_mask(irq, masked);
    else ioapic_mask(d->line, masked);
}

int irq_request_gsi(uint32_t gsi, bool active_low, bool level,
                    irq_fn_t fn, void *ctx, const char *name)
{
    if (!use_ioapic) return -ENODEV;
    uint64_t f = spin_lock_irqsave(&lock);
    int vec = alloc_vector();
    if (vec >= 0) {
        attach(vec, SRC_IOAPIC, gsi, fn, ctx, name);
        ioapic_route(gsi, (uint8_t)vec, cpus[0].apic_id, active_low, level);
        ioapic_mask(gsi, false);
    }
    spin_unlock_irqrestore(&lock, f);
    return vec;
}

int irq_request_msi(irq_fn_t fn, void *ctx, const char *name)
{
    uint64_t f = spin_lock_irqsave(&lock);
    int vec = alloc_vector();
    if (vec >= 0) attach(vec, SRC_MSI, 0, fn, ctx, name);
    spin_unlock_irqrestore(&lock, f);
    return vec;
}

int irq_alloc_vectors(int count, const char *name)
{
    if (count < 1 || count > 32 || (count & (count - 1))) return -EINVAL;
    uint64_t f = spin_lock_irqsave(&lock);
    int vec = -ENOSPC;
    for (int v = ALIGN_UP(VEC_DEV_FIRST, count); v + count - 1 <= VEC_DEV_LAST; v += count) {
        bool free = true;
        for (int i = 0; i < count && free; i++)
            if (descs[v + i].src != SRC_NONE || v + i == VEC_IA32) free = false;
        if (!free) continue;
        for (int i = 0; i < count; i++) attach(v + i, SRC_MSI, 0, NULL, NULL, name);
        vec = v;
        break;
    }
    spin_unlock_irqrestore(&lock, f);
    return vec;
}

void irq_set_handler(int vec, irq_fn_t fn, void *ctx, const char *name)
{
    if (vec < VEC_DEV_FIRST || vec > VEC_DEV_LAST) return;
    struct irq_desc *d = &descs[vec];
    uint64_t f = spin_lock_irqsave(&lock);
    /* dispatch reads fn, then ctx: never a new fn with an old ctx */
    *(irq_fn_t volatile *)&d->fn = NULL;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d->ctx = ctx;
    if (name) d->name = name;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *(irq_fn_t volatile *)&d->fn = fn;
    spin_unlock_irqrestore(&lock, f);
}

void irq_free_vector(int vec)
{
    if (vec < VEC_DEV_FIRST || vec > VEC_DEV_LAST) return;
    struct irq_desc *d = &descs[vec];
    uint64_t f = spin_lock_irqsave(&lock);
    if (d->src == SRC_MSI) {
        /* The trap handler stays: a late message is counted and acknowledged. */
        *(irq_fn_t volatile *)&d->fn = NULL;
        d->ctx = NULL;
        d->src = SRC_NONE;
    }
    spin_unlock_irqrestore(&lock, f);
}

uint64_t irq_vector_count(int vec)
{
    if (vec < 0 || vec > 255) return 0;
    return *(volatile uint64_t *)&descs[vec].count;
}

size_t irq_describe(char *buf, size_t len)
{
    size_t n = 0;
    for (int v = 0; v < 256; v++) {
        struct irq_desc *d = &descs[v];
        if (d->src == SRC_NONE) continue;
        static const char *const src[] = { "", "PIC", "IO-APIC", "MSI" };
        int k = snprintf(buf + n, n < len ? len - n : 0, "%3d: %10lu  %-7s %3u  %s\n",
                         v, d->count, src[d->src], d->line, d->name ? d->name : "?");
        if (k > 0) n += (size_t)k;
    }
    return n < len ? n : len;
}

/* A device vector's name and source for /proc/interrupts; false if the
 * vector has no device. */
bool irq_vector_info(int v, const char **name, const char **src, uint32_t *line)
{
    if (v < 0 || v > 255 || descs[v].src == SRC_NONE) return false;
    static const char *const srcs[] = { "", "PIC", "IO-APIC", "MSI" };
    *name = descs[v].name ? descs[v].name : "?";
    *src = srcs[descs[v].src];
    *line = descs[v].line;
    return true;
}
