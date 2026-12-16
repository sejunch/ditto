/*
 * pci.c: finding PCI functions and sharing their interrupt lines.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <kernel/irq.h>
#include <kernel/pci.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <lib/string.h>
#include <arch/cpu.h>

#include "../fs/proc/procfs.h"

#define CONFIG_ADDRESS 0xCF8
#define CONFIG_DATA    0xCFC

static spinlock_t cfg_lock = SPINLOCK_INIT("pci config");
static struct deck devices = DECK_INIT(devices);
static struct deck drivers = DECK_INIT(drivers);

static uint32_t cfg_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off)
{
    return 0x80000000u | (uint32_t)bus << 16 | (uint32_t)slot << 11 | (uint32_t)func << 8 | (off & 0xFC);
}

static uint32_t raw_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off)
{
    uint64_t f = spin_lock_irqsave(&cfg_lock);
    outl(CONFIG_ADDRESS, cfg_addr(bus, slot, func, off));
    uint32_t v = inl(CONFIG_DATA);
    spin_unlock_irqrestore(&cfg_lock, f);
    return v;
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off) { return raw_read32(d->bus, d->slot, d->func, off); }
uint16_t pci_read16(const struct pci_dev *d, uint8_t off) { return (uint16_t)(pci_read32(d, off) >> ((off & 2) * 8)); }
uint8_t pci_read8(const struct pci_dev *d, uint8_t off) { return (uint8_t)(pci_read32(d, off) >> ((off & 3) * 8)); }

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    uint64_t f = spin_lock_irqsave(&cfg_lock);
    outl(CONFIG_ADDRESS, cfg_addr(d->bus, d->slot, d->func, off));
    outl(CONFIG_DATA, v);
    spin_unlock_irqrestore(&cfg_lock, f);
}

void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v)
{
    uint64_t f = spin_lock_irqsave(&cfg_lock);
    outl(CONFIG_ADDRESS, cfg_addr(d->bus, d->slot, d->func, off));
    outw((uint16_t)(CONFIG_DATA + (off & 2)), v);
    spin_unlock_irqrestore(&cfg_lock, f);
}

void pci_enable(struct pci_dev *d)
{
    /* command register: I/O space, memory space, bus master */
    pci_write16(d, 0x04, (uint16_t)(pci_read16(d, 0x04) | 0x7));
}

uint16_t pci_bar_io(const struct pci_dev *d, int bar)
{
    if (bar < 0 || bar > 5 || !(d->bar[bar] & 1)) return 0;
    return (uint16_t)(d->bar[bar] & ~3u);
}

const char *pci_class_name(uint8_t c, uint8_t s)
{
    switch (c) {
    case 0x01:
        switch (s) {
        case 0x00: return "SCSI storage";
        case 0x01: return "IDE storage";
        case 0x06: return "SATA storage";
        case 0x08: return "NVMe storage";
        default: return "storage";
        }
    case 0x02: return "network";
    case 0x03: return "display";
    case 0x04: return "multimedia";
    case 0x05: return "memory";
    case 0x06:
        switch (s) {
        case 0x00: return "host bridge";
        case 0x01: return "ISA bridge";
        case 0x04: return "PCI bridge";
        default: return "bridge";
        }
    case 0x07: return "communication";
    case 0x08: return "system";
    case 0x0C: return s == 0x03 ? "USB" : "serial bus";
    case 0x00: return s == 0x00 ? "unclassified" : "VGA-compatible (old)";
    default: return "other";
    }
}

static void add_function(uint8_t bus, uint8_t slot, uint8_t func)
{
    uint32_t id = raw_read32(bus, slot, func, 0);
    if ((id & 0xFFFF) == 0xFFFF) return;
    struct pci_dev *d = kzalloc(sizeof *d);
    if (!d) return;
    d->bus = bus;
    d->slot = slot;
    d->func = func;
    d->vendor = (uint16_t)id;
    d->device = (uint16_t)(id >> 16);
    uint32_t cls = raw_read32(bus, slot, func, 0x08);
    d->revision = (uint8_t)cls;
    d->prog_if = (uint8_t)(cls >> 8);
    d->subclass = (uint8_t)(cls >> 16);
    d->class_code = (uint8_t)(cls >> 24);
    uint32_t irq = raw_read32(bus, slot, func, 0x3C);
    d->irq_line = (uint8_t)irq;
    d->irq_pin = (uint8_t)(irq >> 8);
    uint8_t type = (uint8_t)(raw_read32(bus, slot, func, 0x0C) >> 16) & 0x7F;
    if (type == 0)
        for (int b = 0; b < 6; b++) d->bar[b] = raw_read32(bus, slot, func, (uint8_t)(0x10 + 4 * b));
    deck_node_init(&d->node);
    deck_push_back(&devices, &d->node);
}

void pci_init(void)
{
    int n = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = raw_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            if ((id & 0xFFFF) == 0xFFFF) continue;
            uint8_t hdr = (uint8_t)(raw_read32((uint8_t)bus, (uint8_t)slot, 0, 0x0C) >> 16);
            int funcs = (hdr & 0x80) ? 8 : 1;
            for (int fn = 0; fn < funcs; fn++) {
                size_t before = deck_count(&devices);
                add_function((uint8_t)bus, (uint8_t)slot, (uint8_t)fn);
                n += (int)(deck_count(&devices) - before);
            }
        }
    }
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct pci_dev *d = deck_entry(pos, struct pci_dev, node);
        printk("pci: %02x:%02x.%x %04x:%04x %s%s\n", d->bus, d->slot, d->func, d->vendor, d->device,
               pci_class_name(d->class_code, d->subclass),
               "");
    }
    printk("pci: %d functions\n", n);
}

static void try_probe(struct pci_driver *drv, struct pci_dev *d)
{
    if (d->driver) return;
    if (drv->by_class) {
        if (d->class_code != drv->class_code || d->subclass != drv->subclass) return;
        if (drv->prog_if != 0xFF && d->prog_if != drv->prog_if) return;
    } else {
        if (d->vendor != drv->vendor) return;
        if (drv->device != 0xFFFF && d->device != drv->device) return;
    }
    d->driver = drv;
    int r = drv->probe(d);
    if (r) {
        printk("pci: %02x:%02x.%x: %s: probe failed (%d)\n", d->bus, d->slot, d->func, drv->name, r);
        d->driver = NULL;
    }
}

void pci_register_driver(struct pci_driver *drv)
{
    deck_node_init(&drv->node);
    deck_push_back(&drivers, &drv->node);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) try_probe(drv, deck_entry(pos, struct pci_dev, node));
}

/* ---- shared INTx lines ---- */

struct irq_user {
    pci_irq_fn fn;
    void *ctx;
    struct irq_user *next;
};

static struct irq_user *line_users[16];

static void line_dispatch(void *arg)
{
    struct irq_user *u = *(struct irq_user **)arg;
    for (; u; u = u->next) u->fn(u->ctx);   /* level-triggered: let everyone look */
}

int pci_request_irq(struct pci_dev *d, pci_irq_fn fn, void *ctx)
{
    uint8_t line = d->irq_line;
    if (!d->irq_pin || line == 0 || line > 15 || line == 2) return -1;
    struct irq_user *u = kzalloc(sizeof *u);
    if (!u) return -1;
    u->fn = fn;
    u->ctx = ctx;
    uint64_t f = irq_save();
    bool first = !line_users[line];
    u->next = line_users[line];
    line_users[line] = u;
    irq_restore(f);
    if (first) {
        int r = irq_request_isa(line, line_dispatch, &line_users[line], d->driver ? d->driver->name : "pci");
        if (r < 0) {
            line_users[line] = u->next;
            kfree(u);
            return r;
        }
    }
    return 0;
}

void pci_describe(struct sbuf *s)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct pci_dev *d = deck_entry(pos, struct pci_dev, node);
        sb_printf(s, "%02x:%02x.%x %04x:%04x %02x%02x %-14s irq %-2u %s\n", d->bus, d->slot, d->func,
                  d->vendor, d->device, d->class_code, d->subclass,
                  pci_class_name(d->class_code, d->subclass), d->irq_pin ? d->irq_line : 0,
                  d->driver ? d->driver->name : "-");
    }
}
