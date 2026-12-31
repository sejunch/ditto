/*
 * pci.c: Linux's PCI driver interface on Ditto's PCI layer (linux/pci.h).
 *
 * struct pci_dev objects are made the first time a Ditto function is
 * asked about and kept for good; struct pci_bus the same, one per bus
 * number, with the bridge that leads to it found by its secondary bus
 * number.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/list.h>
#include <linux/string.h>

static DEFINE_MUTEX(devs_lock);         /* the lists and the pci_bus table */
static LIST_HEAD(devs);
static struct pci_bus *buses[256];

static struct pci_dev *dev_of(void *h);

static unsigned long res_flags(uint32_t f)
{
    unsigned long r = 0;
    if (f & LKPI_OS_RES_IO) r |= IORESOURCE_IO;
    if (f & LKPI_OS_RES_MEM) r |= IORESOURCE_MEM;
    if (f & LKPI_OS_RES_MEM64) r |= IORESOURCE_MEM_64;
    if (f & LKPI_OS_RES_PREFETCH) r |= IORESOURCE_PREFETCH;
    if (f & LKPI_OS_RES_ROM) r |= IORESOURCE_READONLY | IORESOURCE_PREFETCH;
    if (r) r |= IORESOURCE_SIZEALIGN;
    return r;
}

/* Called with devs_lock held. */
static struct pci_bus *bus_of(unsigned int nr)
{
    if (buses[nr & 0xff]) return buses[nr & 0xff];
    struct pci_bus *b = kzalloc(sizeof *b, GFP_KERNEL);
    if (!b) return NULL;
    b->number = (unsigned char)nr;
    buses[nr & 0xff] = b;               /* first: the bridge search below may ask again */
    if (nr == 0) return b;
    for (void *h = lkpi_os_pci_next(NULL); h; h = lkpi_os_pci_next(h)) {
        struct lkpi_os_pci_info i;
        lkpi_os_pci_info(h, &i);
        if (i.hdr_type == PCI_HEADER_TYPE_BRIDGE && i.bus != nr &&
            lkpi_os_pci_read(h, PCI_SECONDARY_BUS, 1) == nr) {
            struct pci_dev *self = dev_of(h);
            if (self) {
                b->self = self;
                b->parent = self->bus;
                b->primary = self->bus ? self->bus->number : 0;
                self->subordinate = b;
            }
            break;
        }
    }
    return b;
}

/* The pci_dev of a Ditto function, made the first time; devs_lock held. */
static struct pci_dev *dev_of(void *h)
{
    struct pci_dev *d;
    list_for_each_entry(d, &devs, lkpi_node)
        if (d->lkpi_os == h) return d;
    struct lkpi_os_pci_info i;
    lkpi_os_pci_info(h, &i);
    d = kzalloc(sizeof *d, GFP_KERNEL);
    if (!d) return NULL;
    d->lkpi_os = h;
    d->devfn = PCI_DEVFN(i.slot, i.func);
    d->vendor = i.vendor;
    d->device = i.device;
    d->subsystem_vendor = i.subvendor;
    d->subsystem_device = i.subdevice;
    d->class = i.class_code;
    d->revision = i.revision;
    d->hdr_type = i.hdr_type;
    d->pin = i.irq_pin;
    d->cfg_size = i.cfg_size;
    d->irq = d->lkpi_intx_irq = i.irq_pin && i.irq_line > 0 && i.irq_line < LKPI_OS_IRQ_LINES ? i.irq_line : 0;
    for (int r = 0; r <= PCI_ROM_RESOURCE; r++) {
        if (!i.res[r].len) continue;
        d->resource[r].start = i.res[r].start;
        d->resource[r].end = i.res[r].start + i.res[r].len - 1;
        d->resource[r].flags = res_flags(i.res[r].flags);
    }
    d->pcie_cap = (u8)lkpi_os_pci_find_cap(h, 0, PCI_CAP_ID_EXP);
    d->msi_cap = (u8)lkpi_os_pci_find_cap(h, 0, PCI_CAP_ID_MSI);
    d->msix_cap = (u8)lkpi_os_pci_find_cap(h, 0, PCI_CAP_ID_MSIX);
    d->pm_cap = (u8)lkpi_os_pci_find_cap(h, 0, PCI_CAP_ID_PM);
    if (d->pcie_cap) d->pcie_flags_reg = (u16)lkpi_os_pci_read(h, d->pcie_cap + PCI_EXP_FLAGS, 2);
    d->current_state = (pci_power_t __force)lkpi_os_pci_power_state(h);
    d->error_state = pci_channel_io_normal;
    d->dma_mask = 0xffffffffULL;
    d->dev.dma_mask = &d->dma_mask;
    d->dev.coherent_dma_mask = 0xffffffffULL;
    d->dev.dma_parms = &d->dma_parms;
    d->dev.numa_node = -1;
    snprintf(d->lkpi_name, sizeof d->lkpi_name, "0000:%02x:%02x.%d", i.bus, i.slot, i.func);
    d->dev.init_name = d->lkpi_name;
    atomic_set(&d->enable_cnt, 0);
    list_add_tail(&d->lkpi_node, &devs);
    d->bus = bus_of(i.bus);
    if (d->bus && d->bus->self) d->dev.parent = &d->bus->self->dev;
    return d;
}

static struct pci_dev *dev_get(void *h)
{
    mutex_lock(&devs_lock);
    struct pci_dev *d = dev_of(h);
    mutex_unlock(&devs_lock);
    return d;
}

/* ---- drivers ---- */

const struct pci_device_id *lkpi_pci_match_id(const struct pci_device_id *id, struct pci_dev *dev)
{
    for (; id && (id->vendor || id->subvendor || id->class_mask); id++) {
        if ((id->vendor == (__u32)PCI_ANY_ID || id->vendor == dev->vendor) &&
            (id->device == (__u32)PCI_ANY_ID || id->device == dev->device) &&
            (id->subvendor == (__u32)PCI_ANY_ID || id->subvendor == dev->subsystem_vendor) &&
            (id->subdevice == (__u32)PCI_ANY_ID || id->subdevice == dev->subsystem_device) &&
            !((id->class ^ dev->class) & id->class_mask))
            return id;
    }
    return NULL;
}

static bool glue_match(void *ctx, void *h)
{
    struct pci_driver *drv = ctx;
    struct pci_dev *d = dev_get(h);
    return d && lkpi_pci_match_id(drv->id_table, d);
}

static int glue_probe(void *ctx, void *h)
{
    struct pci_driver *drv = ctx;
    struct pci_dev *d = dev_get(h);
    if (!d) return -ENOMEM;
    const struct pci_device_id *id = lkpi_pci_match_id(drv->id_table, d);
    if (!id) return -ENODEV;
    d->driver = drv;
    d->dev.driver = &drv->driver;
    int r = drv->probe(d, id);
    if (r) {
        d->driver = NULL;
        d->dev.driver = NULL;
        d->dev.driver_data = NULL;
    }
    return r;
}

static void glue_remove(void *ctx, void *h)
{
    struct pci_driver *drv = ctx;
    struct pci_dev *d = dev_get(h);
    if (!d || d->driver != drv) return;
    if (drv->remove) drv->remove(d);
    WARN(d->msi_enabled || d->msix_enabled, "%s: %s left its MSI vectors\n", pci_name(d), drv->name);
    d->driver = NULL;
    d->dev.driver = NULL;
    d->dev.driver_data = NULL;
}

int lkpi_pci_register_driver(struct pci_driver *drv)
{
    struct lkpi_os_pci_driver *os = kzalloc(sizeof *os, GFP_KERNEL);
    if (!os) return -ENOMEM;
    if (!drv->driver.name) drv->driver.name = drv->name;
    os->name = drv->name;
    os->match = glue_match;
    os->probe = glue_probe;
    os->remove = glue_remove;
    os->ctx = drv;
    drv->lkpi_os = os;
    int r = lkpi_os_pci_register(os);
    if (r) {
        kfree(os);
        drv->lkpi_os = NULL;
    }
    return r;
}

void lkpi_pci_unregister_driver(struct pci_driver *drv)
{
    struct lkpi_os_pci_driver *os = drv->lkpi_os;
    if (!os) return;
    lkpi_os_pci_unregister(os);
    kfree(os);
    drv->lkpi_os = NULL;
}

/* ---- configuration space ---- */

static bool cfg_ok(const struct pci_dev *dev, int where, int size)
{
    return where >= 0 && where + size <= dev->cfg_size && !(where & (size - 1));
}

int lkpi_pci_read_config(const struct pci_dev *dev, int where, int size, u32 *val)
{
    if (!cfg_ok(dev, where, size)) {
        *val = size == 4 ? 0xffffffffu : size == 2 ? 0xffffu : 0xffu;
        return PCIBIOS_BAD_REGISTER_NUMBER;
    }
    *val = lkpi_os_pci_read(dev->lkpi_os, (unsigned)where, size);
    return PCIBIOS_SUCCESSFUL;
}

int lkpi_pci_write_config(const struct pci_dev *dev, int where, int size, u32 val)
{
    if (!cfg_ok(dev, where, size)) return PCIBIOS_BAD_REGISTER_NUMBER;
    lkpi_os_pci_write(dev->lkpi_os, (unsigned)where, size, val);
    return PCIBIOS_SUCCESSFUL;
}

int lkpi_pci_bus_read_config(struct pci_bus *bus, unsigned int devfn, int where, int size, u32 *val)
{
    struct pci_dev *d = lkpi_pci_get_slot(bus->domain_nr, bus->number, devfn);
    if (!d) {
        *val = size == 4 ? 0xffffffffu : size == 2 ? 0xffffu : 0xffu;
        return PCIBIOS_DEVICE_NOT_FOUND;
    }
    return lkpi_pci_read_config(d, where, size, val);
}

int lkpi_pci_bus_write_config(struct pci_bus *bus, unsigned int devfn, int where, int size, u32 val)
{
    struct pci_dev *d = lkpi_pci_get_slot(bus->domain_nr, bus->number, devfn);
    return d ? lkpi_pci_write_config(d, where, size, val) : PCIBIOS_DEVICE_NOT_FOUND;
}

/* Registers past the slot ones exist from version 2 of the capability. */
static bool pcie_reg_ok(struct pci_dev *dev, int pos)
{
    if (!dev->pcie_cap) return false;
    return pos < PCI_EXP_DEVCAP2 || (dev->pcie_flags_reg & PCI_EXP_FLAGS_VERS) >= 2;
}

int lkpi_pcie_capability_read(struct pci_dev *dev, int pos, int size, u32 *val)
{
    *val = 0;
    if (pos & (size - 1)) return PCIBIOS_BAD_REGISTER_NUMBER;
    if (!pcie_reg_ok(dev, pos)) return dev->pcie_cap ? 0 : -EINVAL;
    return lkpi_pci_read_config(dev, dev->pcie_cap + pos, size, val);
}

int lkpi_pcie_capability_write(struct pci_dev *dev, int pos, int size, u32 val)
{
    if (pos & (size - 1)) return PCIBIOS_BAD_REGISTER_NUMBER;
    if (!pcie_reg_ok(dev, pos)) return dev->pcie_cap ? 0 : -EINVAL;
    return lkpi_pci_write_config(dev, dev->pcie_cap + pos, size, val);
}

u8 lkpi_pci_find_next_capability(struct pci_dev *dev, u8 pos, int cap)
{
    return (u8)lkpi_os_pci_find_cap(dev->lkpi_os, pos, (unsigned)cap);
}

u16 lkpi_pci_find_next_ext_capability(struct pci_dev *dev, u16 start, int cap)
{
    return (u16)lkpi_os_pci_find_ext_cap(dev->lkpi_os, start, (unsigned)cap);
}

/* ---- enabling ---- */

int lkpi_pci_enable_device(struct pci_dev *dev, unsigned long flags)
{
    if (dev->current_state != PCI_D0) lkpi_pci_set_power_state(dev, PCI_D0);
    bool io = false, mem = false;
    for (int r = 0; r <= PCI_ROM_RESOURCE; r++) {
        if (!(pci_resource_flags(dev, r) & flags)) continue;
        if (pci_resource_flags(dev, r) & IORESOURCE_IO) io = true;
        else if (r != PCI_ROM_RESOURCE) mem = true;
    }
    u16 cmd;
    pci_read_config_word(dev, PCI_COMMAND, &cmd);
    /* turn on what the BARs need, keep what was on */
    lkpi_os_pci_set_decode(dev->lkpi_os, io || (cmd & PCI_COMMAND_IO), mem || (cmd & PCI_COMMAND_MEMORY));
    atomic_inc(&dev->enable_cnt);
    return 0;
}

void lkpi_pci_disable_device(struct pci_dev *dev)
{
    if (WARN_ON(atomic_read(&dev->enable_cnt) <= 0)) return;
    if (atomic_dec_return(&dev->enable_cnt) == 0) lkpi_pci_set_master(dev, false);   /* as Linux: decoding stays */
}

void lkpi_pci_set_master(struct pci_dev *dev, bool on)
{
    lkpi_os_pci_set_master(dev->lkpi_os, on);
    dev->is_busmaster = on;
}

void lkpi_pci_intx(struct pci_dev *dev, int enable) { lkpi_os_pci_set_intx(dev->lkpi_os, enable != 0); }

/* ---- regions and MMIO ---- */

struct held {
    struct resource res;
    struct list_head node;
};
static LIST_HEAD(held_list);
static DEFINE_SPINLOCK(held_lock);

struct resource *lkpi_request_region(resource_size_t start, resource_size_t n, const char *name, unsigned long type)
{
    if (!n) return NULL;
    struct held *h = kzalloc(sizeof *h, GFP_KERNEL);
    if (!h) return NULL;
    h->res.start = start;
    h->res.end = start + n - 1;
    h->res.name = name;
    h->res.flags = type | IORESOURCE_BUSY;
    unsigned long f;
    spin_lock_irqsave(&held_lock, f);
    struct held *o;
    list_for_each_entry(o, &held_list, node) {
        if (resource_type(&o->res) == type && o->res.start <= h->res.end && h->res.start <= o->res.end) {
            spin_unlock_irqrestore(&held_lock, f);
            kfree(h);
            return NULL;
        }
    }
    list_add_tail(&h->node, &held_list);
    spin_unlock_irqrestore(&held_lock, f);
    return &h->res;
}

void lkpi_release_region(resource_size_t start, resource_size_t n, unsigned long type)
{
    struct held *o, *gone = NULL;
    unsigned long f;
    spin_lock_irqsave(&held_lock, f);
    list_for_each_entry(o, &held_list, node) {
        if (resource_type(&o->res) == type && o->res.start == start && resource_size(&o->res) == n) {
            list_del(&o->node);
            gone = o;
            break;
        }
    }
    spin_unlock_irqrestore(&held_lock, f);
    WARN(!gone, "release_region: %#llx+%#llx was not held\n", (unsigned long long)start, (unsigned long long)n);
    kfree(gone);
}

int lkpi_pci_request_region(struct pci_dev *dev, int bar, const char *name)
{
    if (bar < 0 || bar > PCI_ROM_RESOURCE) return -EINVAL;
    if (!pci_resource_len(dev, bar)) return 0;
    if (dev->lkpi_regions & (1u << bar)) return -EBUSY;
    unsigned long type = resource_type(&dev->resource[bar]);
    struct resource *r = lkpi_request_region(pci_resource_start(dev, bar), pci_resource_len(dev, bar), name, type);
    if (!r) {
        dev_warn(&dev->dev, "BAR %d: can't reserve %#llx-%#llx\n", bar,
                 (unsigned long long)pci_resource_start(dev, bar), (unsigned long long)pci_resource_end(dev, bar));
        return -EBUSY;
    }
    dev->lkpi_held[bar] = r;
    dev->lkpi_regions |= 1u << bar;
    return 0;
}

void lkpi_pci_release_region(struct pci_dev *dev, int bar)
{
    if (bar < 0 || bar > PCI_ROM_RESOURCE || !(dev->lkpi_regions & (1u << bar))) return;
    lkpi_release_region(pci_resource_start(dev, bar), pci_resource_len(dev, bar), resource_type(&dev->resource[bar]));
    dev->lkpi_held[bar] = NULL;
    dev->lkpi_regions &= ~(1u << bar);
}

void __iomem *lkpi_pci_iomap(struct pci_dev *dev, int bar, unsigned long offset, unsigned long maxlen, bool wc)
{
    if (bar < 0 || bar > PCI_ROM_RESOURCE) return NULL;
    resource_size_t start = pci_resource_start(dev, bar), len = pci_resource_len(dev, bar);
    if (!len || offset >= len) return NULL;
    len -= offset;
    if (maxlen && len > maxlen) len = maxlen;
    if (pci_resource_flags(dev, bar) & IORESOURCE_IO)
        return ioport_map((unsigned long)(start + offset), (unsigned int)len);
    if (!(pci_resource_flags(dev, bar) & IORESOURCE_MEM)) return NULL;
    return wc ? ioremap_wc(start + offset, len) : ioremap(start + offset, len);
}

/* ---- power and reset ---- */

int lkpi_pci_set_power_state(struct pci_dev *dev, pci_power_t state)
{
    int s = (int __force)state;
    if (s == (int __force)PCI_D3cold) s = 3;    /* no platform power control: D3hot */
    if (s < 0 || s > 3) return -EINVAL;
    int r = lkpi_os_pci_set_power_state(dev->lkpi_os, s);
    dev->current_state = (pci_power_t __force)lkpi_os_pci_power_state(dev->lkpi_os);
    /* the PM capability is optional; without it the device is in D0 */
    return dev->pm_cap ? r : 0;
}

int lkpi_pci_save_state(struct pci_dev *dev)
{
    lkpi_os_pci_save(dev->lkpi_os);
    dev->state_saved = 1;
    return 0;
}

void lkpi_pci_restore_state(struct pci_dev *dev)
{
    if (!dev->state_saved) return;
    lkpi_os_pci_restore(dev->lkpi_os);
}

int lkpi_pcie_flr(struct pci_dev *dev, bool probe)
{
    u32 cap;
    if (pcie_capability_read_dword(dev, PCI_EXP_DEVCAP, &cap) || !(cap & PCI_EXP_DEVCAP_FLR)) return -ENOTTY;
    if (probe) return 0;
    return lkpi_os_pci_reset(dev->lkpi_os);
}

/* ---- MSI and MSI-X ---- */

int lkpi_pci_alloc_irq_vectors(struct pci_dev *dev, unsigned int min, unsigned int max, unsigned int flags)
{
    if (dev->msi_enabled || dev->msix_enabled) return -EINVAL;
    unsigned kinds = 0;
    if ((flags & PCI_IRQ_MSIX) && !dev->no_msi) kinds |= LKPI_OS_INTR_MSIX;
    if ((flags & PCI_IRQ_MSI) && !dev->no_msi) kinds |= LKPI_OS_INTR_MSI;
    if (flags & PCI_IRQ_INTX) kinds |= LKPI_OS_INTR_INTX;
    if (!kinds) return -EINVAL;
    int r = lkpi_os_pci_intr_alloc(dev->lkpi_os, (int)min, (int)max, kinds);
    if (r < 0) return r;
    int kind = lkpi_os_pci_intr_kind(dev->lkpi_os);
    if (kind == LKPI_OS_INTR_MSIX) {
        dev->msix_enabled = 1;
    } else if (kind == LKPI_OS_INTR_MSI) {
        dev->msi_enabled = 1;
        dev->irq = (unsigned int)lkpi_os_pci_intr_vector(dev->lkpi_os, 0);
    } else if (!dev->irq) {
        return -ENOSPC;                 /* INTx, but no line routed */
    }
    return r;
}

void lkpi_pci_free_irq_vectors(struct pci_dev *dev)
{
    if (!dev->msi_enabled && !dev->msix_enabled) return;
    lkpi_os_pci_intr_free(dev->lkpi_os);
    dev->msi_enabled = dev->msix_enabled = 0;
    dev->irq = dev->lkpi_intx_irq;
}

int lkpi_pci_irq_vector(struct pci_dev *dev, unsigned int nr)
{
    if (dev->msi_enabled || dev->msix_enabled) return lkpi_os_pci_intr_vector(dev->lkpi_os, (int)nr);
    return nr == 0 && dev->irq ? (int)dev->irq : -EINVAL;
}

int lkpi_pci_vec_count(struct pci_dev *dev, bool msix)
{
    int n = lkpi_os_pci_msi_count(dev->lkpi_os, msix);
    return n ? n : -EINVAL;
}

int lkpi_pci_enable_msix_range(struct pci_dev *dev, struct msix_entry *entries, int minvec, int maxvec)
{
    if (minvec < 1 || maxvec < minvec) return -ERANGE;
    /* entries name table slots; here they must be the first ones, in order */
    for (int i = 0; entries && i < maxvec; i++)
        if (entries[i].entry != i) return -EINVAL;
    int r = lkpi_pci_alloc_irq_vectors(dev, (unsigned)minvec, (unsigned)maxvec, PCI_IRQ_MSIX);
    if (r < 0) return r;
    for (int i = 0; entries && i < r; i++) entries[i].vector = (u32)lkpi_pci_irq_vector(dev, (unsigned)i);
    return r;
}

/* ---- finding devices ---- */

struct pci_dev *lkpi_pci_get_device(unsigned int vendor, unsigned int device, unsigned int subvendor,
                                    unsigned int subdevice, unsigned int cls, unsigned int cls_mask,
                                    struct pci_dev *from)
{
    void *h = from ? lkpi_os_pci_next(from->lkpi_os) : lkpi_os_pci_next(NULL);
    struct pci_dev *found = NULL;
    for (; h; h = lkpi_os_pci_next(h)) {
        struct pci_dev *d = dev_get(h);
        if (!d) continue;
        if ((vendor == (unsigned)PCI_ANY_ID || vendor == d->vendor) &&
            (device == (unsigned)PCI_ANY_ID || device == d->device) &&
            (subvendor == (unsigned)PCI_ANY_ID || subvendor == d->subsystem_vendor) &&
            (subdevice == (unsigned)PCI_ANY_ID || subdevice == d->subsystem_device) &&
            !((cls ^ d->class) & cls_mask)) {
            found = d;
            break;
        }
    }
    lkpi_pci_dev_put(from);
    return lkpi_pci_dev_get(found);
}

struct pci_dev *lkpi_pci_get_slot(int domain, unsigned int bus, unsigned int devfn)
{
    if (domain != 0) return NULL;
    for (void *h = lkpi_os_pci_next(NULL); h; h = lkpi_os_pci_next(h)) {
        struct lkpi_os_pci_info i;
        lkpi_os_pci_info(h, &i);
        if (i.bus == bus && (unsigned int)PCI_DEVFN(i.slot, i.func) == devfn) return lkpi_pci_dev_get(dev_get(h));
    }
    return NULL;
}

/* Devices live for good: the counts are kept only for symmetry. */
struct pci_dev *lkpi_pci_dev_get(struct pci_dev *dev) { return dev; }
void lkpi_pci_dev_put(struct pci_dev *dev) { (void)dev; }

void lkpi_pci_stop_and_remove_bus_device(struct pci_dev *dev)
{
    struct pci_driver *drv = dev->driver;
    if (!drv) return;
    if (drv->remove) drv->remove(dev);
    dev->driver = NULL;
    dev->dev.driver = NULL;
    dev->dev.driver_data = NULL;
}

struct resource lkpi_iomem_resource = {
    .name = "PCI mem", .start = 0, .end = ~(resource_size_t)0, .flags = IORESOURCE_MEM,
};
struct resource lkpi_ioport_resource = {
    .name = "PCI IO", .start = 0, .end = 0xffff, .flags = IORESOURCE_IO,
};
