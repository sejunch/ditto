/*
 * ioapic.c: I/O APICs, which turn device interrupt lines (GSIs) into
 * interrupt messages for a chosen CPU and vector.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/apic.h>
#include <arch/paging.h>
#include <kernel/acpi.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <kernel/vmm.h>

struct ioapic {
    volatile uint32_t *regs;
    uint32_t gsi_base;
    uint32_t nredir;
};

static struct ioapic ioapics[ACPI_MAX_IOAPICS];
static int nioapics;
static spinlock_t lock = SPINLOCK_INIT("ioapic");

static uint32_t rd(struct ioapic *io, uint32_t reg)
{
    io->regs[0] = reg;
    return io->regs[4];
}

static void wr(struct ioapic *io, uint32_t reg, uint32_t v)
{
    io->regs[0] = reg;
    io->regs[4] = v;
}

static struct ioapic *find(uint32_t gsi, uint32_t *pin)
{
    for (int i = 0; i < nioapics; i++) {
        struct ioapic *io = &ioapics[i];
        if (gsi >= io->gsi_base && gsi < io->gsi_base + io->nredir) {
            *pin = gsi - io->gsi_base;
            return io;
        }
    }
    return NULL;
}

int ioapic_count(void) { return nioapics; }

void ioapic_init(void)
{
    for (int i = 0; i < acpi.nioapics; i++) {
        struct ioapic *io = &ioapics[nioapics];
        io->regs = ioremap(acpi.ioapics[i].addr, 4096, PTE_CACHE_UC);
        io->gsi_base = acpi.ioapics[i].gsi_base;
        io->nredir = ((rd(io, 1) >> 16) & 0xFF) + 1;
        for (uint32_t p = 0; p < io->nredir; p++) {
            wr(io, 0x10 + 2 * p, 1u << 16);     /* masked */
            wr(io, 0x11 + 2 * p, 0);
        }
        printk("ioapic: id %u at %#lx, GSIs %u-%u\n", acpi.ioapics[i].id,
               acpi.ioapics[i].addr, io->gsi_base, io->gsi_base + io->nredir - 1);
        nioapics++;
    }
}

void ioapic_route(uint32_t gsi, uint8_t vector, uint32_t apic_id,
                  bool active_low, bool level)
{
    uint32_t pin;
    uint64_t f = spin_lock_irqsave(&lock);
    struct ioapic *io = find(gsi, &pin);
    if (io) {
        uint32_t lo = vector | (1u << 16);      /* fixed delivery, physical, masked */
        if (active_low) lo |= 1u << 13;
        if (level) lo |= 1u << 15;
        wr(io, 0x11 + 2 * pin, apic_id << 24);
        wr(io, 0x10 + 2 * pin, lo);
    }
    spin_unlock_irqrestore(&lock, f);
    if (!io) pr_warn("ioapic: no I/O APIC handles GSI %u\n", gsi);
}

void ioapic_mask(uint32_t gsi, bool masked)
{
    uint32_t pin;
    uint64_t f = spin_lock_irqsave(&lock);
    struct ioapic *io = find(gsi, &pin);
    if (io) {
        uint32_t lo = rd(io, 0x10 + 2 * pin);
        lo = masked ? (lo | (1u << 16)) : (lo & ~(1u << 16));
        wr(io, 0x10 + 2 * pin, lo);
    }
    spin_unlock_irqrestore(&lock, f);
}
