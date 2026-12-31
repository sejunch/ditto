/*
 * Unit tests: PCI configuration space through ECAM, capability walks,
 * BAR sizing, MSI-X, power state and function level reset.
 *
 * They need devices `make check` does not give QEMU; `make check-pci`
 * boots q35 (with ECAM) and pc (without) with them (see the Makefile).
 * Without the device a test needs, it says so and passes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/irq.h>
#include <kernel/ktest.h>
#include <kernel/pci.h>
#include <kernel/sched.h>

static struct pci_dev *find(uint16_t vendor, uint16_t device)
{
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d))
        if (d->vendor == vendor && d->device == device) return d;
    return NULL;
}

/* virtio-rng: transitional 1005 on a PCI bus, modern 1044 behind a PCIe port */
static struct pci_dev *find_rng(void)
{
    struct pci_dev *d = find(0x1af4, 0x1044);
    return d ? d : find(0x1af4, 0x1005);
}

static struct pci_dev *find_class(uint8_t c, uint8_t s)
{
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d))
        if (d->class_code == c && d->subclass == s) return d;
    return NULL;
}

#define SKIP_UNLESS(cond, what) do { \
    if (!(cond)) { printk("    skipped: %s\n", what); return; } \
} while (0)

KTEST(pci_config_access)
{
    int n = 0;
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d), n++) {
        /* port I/O and the fields read at enumeration agree */
        KEXPECT_EQ(pci_read16(d, 0), d->vendor);
        KEXPECT_EQ(pci_read16(d, 2), d->device);
        KEXPECT_EQ(pci_read8(d, 0x0B), d->class_code);
        KEXPECT(d->cfg_size == 256 || d->cfg_size == 4096);
        if (d->ecam) KEXPECT_EQ(*(volatile uint32_t *)d->ecam, pci_read32(d, 0));
        /* past the end: all ones, and no fault */
        if (d->cfg_size == 256) KEXPECT_EQ(pci_read32(d, 0x100), 0xFFFFFFFF);
        KEXPECT(pci_find_slot(d->bus, d->slot, d->func) == d);
    }
    KEXPECT(n > 0);
    /* a byte write lands in its byte: the latency timer is read-write on
     * most functions, and harmless */
    struct pci_dev *d = pci_next(NULL);
    uint8_t lat = pci_read8(d, 0x0D);
    pci_write8(d, 0x0D, lat);
    KEXPECT_EQ(pci_read8(d, 0x0D), lat);
}

KTEST(pci_capability_walk)
{
    int pcie = 0;
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d)) {
        uint8_t e = pci_find_cap(d, PCI_CAP_PCIE);
        if (e) {
            pcie++;
            KEXPECT(e >= 0x40);
            KEXPECT_EQ(pci_read8(d, e), PCI_CAP_PCIE);
        }
        /* every entry is found again by its own id */
        for (uint8_t p = pci_find_next_cap(d, 0, 0x05); p; p = pci_find_next_cap(d, p, 0x05))
            KEXPECT_EQ(pci_read8(d, p), 0x05);
        KEXPECT_EQ(pci_find_cap(d, 0xFE), 0);
    }
    SKIP_UNLESS(pcie, "no PCI Express function");
}

KTEST(pci_ecam_extended_caps)
{
    SKIP_UNLESS(pci_ecam_available(), "no ECAM (MCFG)");
    /* QEMU's pcie-root-port has AER (1) and ACS (13) past 0x100 */
    struct pci_dev *rp = find(0x1b36, 0x000c);
    SKIP_UNLESS(rp, "no pcie-root-port");
    KEXPECT_EQ(rp->cfg_size, 4096);
    KEXPECT(rp->ecam != NULL);
    uint16_t aer = pci_find_ext_cap(rp, 0x0001);
    KEXPECT(aer >= 0x100);
    KEXPECT_EQ(pci_read32(rp, aer) & 0xFFFF, 0x0001);
    uint16_t acs = pci_find_ext_cap(rp, 0x000D);
    KEXPECT(acs >= 0x100 && acs != aer);
    KEXPECT_EQ(pci_read16(rp, acs), 0x000D);
    KEXPECT_EQ(pci_find_next_ext_cap(rp, aer, 0x0001), 0);    /* only one AER */
    KEXPECT_EQ(pci_find_ext_cap(rp, 0x0FFF), 0);
    /* a write through ECAM: AER's uncorrectable error mask (offset 8) */
    uint32_t mask = pci_read32(rp, (uint16_t)(aer + 8));
    pci_write32(rp, (uint16_t)(aer + 8), mask | 0x1000);
    KEXPECT_EQ(pci_read32(rp, (uint16_t)(aer + 8)) & 0x1000, 0x1000);
    pci_write32(rp, (uint16_t)(aer + 8), mask);
    KEXPECT_EQ(pci_read32(rp, (uint16_t)(aer + 8)), mask);
    /* the walk ends on every function */
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d)) {
        int n = 0;
        for (uint16_t p = 0x100; p >= 0x100 && n < 600; n++) {
            uint32_t h = pci_read32(d, p);
            if (h == 0 || h == 0xFFFFFFFF) break;
            p = (uint16_t)((h >> 20) & 0xFFC);
        }
        KEXPECT(n < 600);
    }
}

KTEST(pci_bar_sizing)
{
    int seen = 0;
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d)) {
        for (int b = 0; b < 6; b++) {
            const struct pci_res *r = &d->res[b];
            if (!r->len) continue;
            seen++;
            KEXPECT((r->len & (r->len - 1)) == 0);          /* a power of two */
            KEXPECT((r->start & (r->len - 1)) == 0);        /* aligned to it */
            if (d->hdr_type == 0) {
                /* sizing put the BAR back */
                KEXPECT_EQ(pci_read32(d, (uint16_t)(0x10 + 4 * b)), d->bar[b]);
                if (r->flags & PCI_RES_IO) KEXPECT_EQ(r->start, d->bar[b] & ~3u);
                else KEXPECT_EQ(r->start & 0xFFFFFFF0u, d->bar[b] & ~0xFu);
            }
            if (r->flags & PCI_RES_MEM64) {
                KEXPECT(b < 5 && d->res[b + 1].len == 0);   /* the high half is no BAR of its own */
                if (d->hdr_type == 0) KEXPECT_EQ(r->start >> 32, d->bar[b + 1]);
            }
        }
    }
    KEXPECT(seen > 0);
    /* NVMe's BAR 0 is 64-bit memory */
    struct pci_dev *nv = find_class(0x01, 0x08);
    SKIP_UNLESS(nv, "no NVMe controller");
    KEXPECT(nv->res[0].flags & PCI_RES_MEM);
    KEXPECT(nv->res[0].flags & PCI_RES_MEM64);
    KEXPECT(nv->res[0].len >= 0x2000);
    /* QEMU's VGA: a 16 MiB prefetchable framebuffer and an expansion ROM */
    struct pci_dev *vga = find(0x1234, 0x1111);
    SKIP_UNLESS(vga, "no QEMU VGA");
    KEXPECT(vga->res[0].flags & PCI_RES_PREFETCH);
    KEXPECT_EQ(vga->res[0].len, 16u << 20);
    if (vga->res[PCI_ROM_RES].len) KEXPECT(vga->res[PCI_ROM_RES].flags & PCI_RES_ROM);
}

KTEST(pci_msix_nvme)
{
    struct pci_dev *nv = find_class(0x01, 0x08);
    SKIP_UNLESS(nv && nv->driver, "no NVMe controller with its driver");
    SKIP_UNLESS(pci_find_cap(nv, PCI_CAP_MSIX), "NVMe without MSI-X");
    KEXPECT_EQ(pci_intr_kind(nv), PCI_INTR_MSIX);
    KEXPECT_EQ(pci_intr_count(nv), 1);
    int v = pci_intr_vector(nv, 0);
    KEXPECT(v >= 0x30 && v <= 0xEF);
    int n = -1;
    KEXPECT(pci_intr_owner(v, &n) == nv && n == 0);
    /* the probe's commands came back by this vector */
    KEXPECT(irq_vector_count(v) > 0);
    KEXPECT(!pci_intr_pending(nv, 0));
    /* the INTx pin is off meanwhile */
    KEXPECT(pci_read16(nv, 0x04) & 0x0400);
    KEXPECT_EQ(pci_intr_vector(nv, 1), -EINVAL);
}

KTEST(pci_msix_alloc_free)
{
    /* virtio-rng: MSI-X and nothing in Ditto that drives it */
    struct pci_dev *d = find_rng();
    SKIP_UNLESS(d && !d->driver && pci_find_cap(d, PCI_CAP_MSIX), "no free virtio-rng with MSI-X");
    uint8_t cap = pci_find_cap(d, PCI_CAP_MSIX);
    KEXPECT(pci_msix_count(d) >= 2);
    KEXPECT_EQ(pci_intr_alloc(d, 3, 2, PCI_INTR_MSIX), -EINVAL);
    KEXPECT_EQ(pci_intr_alloc(d, 1, 2, PCI_INTR_MSI), -ENODEV);   /* it has no MSI */
    int r = pci_intr_alloc(d, 1, 2, PCI_INTR_MSIX | PCI_INTR_INTX);
    KEXPECT_EQ(r, 2);
    KEXPECT_EQ(pci_intr_alloc(d, 1, 1, PCI_INTR_MSIX), -EBUSY);
    KEXPECT_EQ(pci_intr_kind(d), PCI_INTR_MSIX);
    int v0 = pci_intr_vector(d, 0), v1 = pci_intr_vector(d, 1);
    KEXPECT(v0 >= 0x30 && v1 >= 0x30 && v0 != v1);
    uint16_t ctrl = pci_read16(d, (uint16_t)(cap + 2));
    KEXPECT(ctrl & 0x8000);                         /* enabled */
    KEXPECT(!(ctrl & 0x4000));                      /* function not masked */
    KEXPECT(pci_read16(d, 0x04) & 0x0400);          /* INTx off */
    pci_intr_mask(d, 0, false);
    pci_intr_mask(d, 0, true);
    KEXPECT(!pci_intr_pending(d, 0));
    pci_intr_free(d);
    KEXPECT_EQ(pci_intr_kind(d), PCI_INTR_INTX);
    KEXPECT(!(pci_read16(d, (uint16_t)(cap + 2)) & 0x8000));
    KEXPECT(!(pci_read16(d, 0x04) & 0x0400));
    KEXPECT(pci_intr_owner(v0, NULL) == NULL);
    /* the vectors are free again: a second round gets some */
    KEXPECT_EQ(pci_intr_alloc(d, 1, 1, PCI_INTR_MSIX), 1);
    pci_intr_free(d);
    /* INTx is what is left when MSI-X is not allowed */
    if (d->irq_pin) KEXPECT_EQ(pci_intr_alloc(d, 1, 4, PCI_INTR_INTX), 1);
    KEXPECT_EQ(pci_intr_alloc(d, 2, 4, PCI_INTR_INTX), -ENODEV);   /* INTx is one */
    KEXPECT(d->intr == NULL);
}

KTEST(pci_power_and_flr)
{
    /* the virtio-rng behind a root port is PCI Express, with PM and FLR */
    struct pci_dev *d = find_rng();
    SKIP_UNLESS(d && !d->driver, "no free virtio-rng");
    KEXPECT_EQ(pci_set_power_state(d, 0), 0);
    KEXPECT_EQ(pci_power_state(d), 0);
    KEXPECT_EQ(pci_set_power_state(d, 4), -EINVAL);
    uint8_t pm = pci_find_cap(d, PCI_CAP_PM);
    if (pm) {
        pci_save_state(d);
        KEXPECT_EQ(pci_set_power_state(d, 3), 0);
        KEXPECT_EQ(pci_power_state(d), 3);
        KEXPECT_EQ(pci_set_power_state(d, 0), 0);
        KEXPECT_EQ(pci_power_state(d), 0);
        pci_restore_state(d);
    }
    uint8_t e = pci_find_cap(d, PCI_CAP_PCIE);
    SKIP_UNLESS(e && (pci_read32(d, (uint16_t)(e + 4)) & (1u << 28)), "virtio-rng without FLR");
    /* MSI-X on, then a reset: the BARs and the MSI-X programming survive */
    KEXPECT_EQ(pci_intr_alloc(d, 1, 1, PCI_INTR_MSIX), 1);
    pci_intr_mask(d, 0, false);
    uint32_t bars[6];
    for (int b = 0; b < 6; b++) bars[b] = pci_read32(d, (uint16_t)(0x10 + 4 * b));
    uint16_t cmd = pci_read16(d, 0x04);
    KEXPECT_EQ(pci_reset_function(d), 0);
    for (int b = 0; b < 6; b++) KEXPECT_EQ(pci_read32(d, (uint16_t)(0x10 + 4 * b)), bars[b]);
    KEXPECT_EQ(pci_read16(d, 0x04), cmd);
    uint8_t cap = pci_find_cap(d, PCI_CAP_MSIX);
    KEXPECT(pci_read16(d, (uint16_t)(cap + 2)) & 0x8000);
    pci_intr_free(d);
    struct pci_dev *rp = find(0x1b36, 0x000c);
    if (rp) KEXPECT_EQ(pci_reset_function(rp), -ENOTTY);   /* root ports have no FLR */
}
