/*
 * Unit tests for the linuxkpi's PCI layer: finding devices and reading
 * their configuration, and a small Linux-style driver for QEMU's edu
 * device (`-device edu`, docs/specs/edu.rst in QEMU): probe through
 * pci_register_driver(), BAR 0 by pci_iomap(), its identification and
 * liveness registers, the factorial it computes, and its interrupt by
 * INTx and by MSI (threaded, and while disabled).
 *
 * `make check-pci` gives QEMU the devices; without them the tests say so
 * and pass.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/slab.h>
#include <linux/wait.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/atomic.h>

#define SKIP_UNLESS(cond, what) do { \
    if (!(cond)) { printk("    skipped: %s\n", what); return; } \
} while (0)

KTEST(lkpi_pci_lookup)
{
    struct pci_dev *d = NULL;
    int n = 0;
    for_each_pci_dev(d) {
        n++;
        u16 v;
        KEXPECT_EQ(pci_read_config_word(d, PCI_VENDOR_ID, &v), PCIBIOS_SUCCESSFUL);
        KEXPECT_EQ(v, d->vendor);
        u32 cls;
        pci_read_config_dword(d, PCI_CLASS_REVISION, &cls);
        KEXPECT_EQ(cls >> 8, d->class);
        KEXPECT(pci_get_domain_bus_and_slot(0, d->bus->number, d->devfn) == d);
        KEXPECT_EQ(pci_read_config_dword(d, d->cfg_size, &cls), PCIBIOS_BAD_REGISTER_NUMBER);
        KEXPECT(PCI_POSSIBLE_ERROR(cls));
        if (pci_is_pcie(d)) {
            u16 flags;
            KEXPECT_EQ(pcie_capability_read_word(d, PCI_EXP_FLAGS, &flags), 0);
            KEXPECT_EQ(flags, pcie_caps_reg(d));
        } else {
            u16 flags = 1;
            KEXPECT(pcie_capability_read_word(d, PCI_EXP_FLAGS, &flags) != 0);
            KEXPECT_EQ(flags, 0);
        }
        for (int b = 0; b < PCI_STD_NUM_BARS; b++) {
            if (!pci_resource_len(d, b)) continue;
            KEXPECT(pci_resource_flags(d, b) & (IORESOURCE_IO | IORESOURCE_MEM));
            KEXPECT_EQ(pci_resource_end(d, b) - pci_resource_start(d, b) + 1, pci_resource_len(d, b));
        }
    }
    KEXPECT(n > 0);
    KEXPECT(pci_get_domain_bus_and_slot(1, 0, 0) == NULL);
    KEXPECT(pci_get_device(0xdead, 0xbeef, NULL) == NULL);
    struct pci_dev *host = pci_get_class(PCI_CLASS_BRIDGE_HOST << 8, NULL);
    KEXPECT(host != NULL && host->bus->number == 0 && pci_is_root_bus(host->bus));
    pci_dev_put(host);

    /* behind check-pci's root port: the NVMe disk, 64-bit BAR 0, AER past 0x100 */
    struct pci_dev *nv = pci_get_class(PCI_CLASS_STORAGE_EXPRESS << 8 | 0x02, NULL);
    SKIP_UNLESS(nv, "no NVMe controller");
    KEXPECT(pci_resource_flags(nv, 0) & IORESOURCE_MEM_64);
    KEXPECT_EQ(pci_resource_len(nv, 1), 0);
    KEXPECT(nv->msix_cap != 0 && pci_msix_vec_count(nv) > 0);
    struct pci_dev *up = pci_upstream_bridge(nv);
    SKIP_UNLESS(up, "NVMe on the root bus");
    KEXPECT(pci_is_bridge(up) && up->subordinate == nv->bus);
    KEXPECT_EQ(pci_pcie_type(up), PCI_EXP_TYPE_ROOT_PORT);
    u8 sec;
    pci_read_config_byte(up, PCI_SECONDARY_BUS, &sec);
    KEXPECT_EQ(sec, nv->bus->number);
    SKIP_UNLESS(up->cfg_size == PCI_CFG_SPACE_EXP_SIZE, "no ECAM");
    u16 aer = pci_find_ext_capability(up, PCI_EXT_CAP_ID_ERR);
    KEXPECT(aer >= 0x100);
    u32 h;
    pci_read_config_dword(up, aer, &h);
    KEXPECT_EQ(PCI_EXT_CAP_ID(h), PCI_EXT_CAP_ID_ERR);
}

/* ---- the edu driver ---- */

#define EDU_ID        0x00
#define EDU_LIVENESS  0x04
#define EDU_FACT      0x08
#define EDU_STATUS    0x20
#define  EDU_COMPUTING 0x01
#define  EDU_FACT_IRQ  0x80
#define EDU_IRQ_STATUS 0x24
#define EDU_IRQ_RAISE  0x60
#define EDU_IRQ_ACK    0x64

struct edu {
    struct pci_dev *pdev;
    void __iomem *mmio;
    wait_queue_head_t wq;
    atomic_t hard, threaded;
    u32 status;                     /* interrupt status bits seen */
};

static struct edu *edu_probed;
static int edu_removed;

static int edu_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
    (void)id;
    int r = pci_enable_device(pdev);
    if (r) return r;
    r = pci_request_regions(pdev, "lkpi-edu");
    if (r) goto disable;
    struct edu *e = kzalloc(sizeof *e, GFP_KERNEL);
    r = -ENOMEM;
    if (!e) goto release;
    e->pdev = pdev;
    e->mmio = pci_iomap(pdev, 0, 0);
    if (!e->mmio) goto free;
    if ((readl(e->mmio + EDU_ID) & 0xff) != 0xed) {
        r = -ENODEV;
        goto unmap;
    }
    init_waitqueue_head(&e->wq);
    pci_set_master(pdev);
    pci_set_drvdata(pdev, e);
    edu_probed = e;
    return 0;
unmap:
    pci_iounmap(pdev, e->mmio);
free:
    kfree(e);
release:
    pci_release_regions(pdev);
disable:
    pci_disable_device(pdev);
    return r;
}

static void edu_remove(struct pci_dev *pdev)
{
    struct edu *e = pci_get_drvdata(pdev);
    pci_iounmap(pdev, e->mmio);
    pci_release_regions(pdev);
    pci_disable_device(pdev);
    kfree(e);
    edu_probed = NULL;
    edu_removed++;
}

static const struct pci_device_id edu_ids[] = {
    { PCI_DEVICE(PCI_VENDOR_ID_QEMU, 0x11e8) },
    { 0 }
};

static struct pci_driver edu_driver = {
    .name = "lkpi-edu",
    .id_table = edu_ids,
    .probe = edu_probe,
    .remove = edu_remove,
};

static irqreturn_t edu_irq(int irq, void *p)
{
    struct edu *e = p;
    (void)irq;
    u32 st = readl(e->mmio + EDU_IRQ_STATUS);
    if (!st) return IRQ_NONE;       /* the line is shared */
    writel(st, e->mmio + EDU_IRQ_ACK);
    e->status |= st;
    atomic_inc(&e->hard);
    wake_up(&e->wq);
    return IRQ_HANDLED;
}

static irqreturn_t edu_irq_hard(int irq, void *p)
{
    irqreturn_t r = edu_irq(irq, p);
    return r == IRQ_HANDLED ? IRQ_WAKE_THREAD : r;
}

static irqreturn_t edu_irq_thread(int irq, void *p)
{
    struct edu *e = p;
    (void)irq;
    might_sleep();
    msleep(1);                      /* a thread may sleep */
    atomic_inc(&e->threaded);
    wake_up(&e->wq);
    return IRQ_HANDLED;
}

static bool edu_fact(struct edu *e, u32 n, u32 *out, bool irq)
{
    writel(irq ? EDU_FACT_IRQ : 0, e->mmio + EDU_STATUS);
    writel(n, e->mmio + EDU_FACT);
    for (int i = 0; i < 1000 && (readl(e->mmio + EDU_STATUS) & EDU_COMPUTING); i++) msleep(1);
    *out = readl(e->mmio + EDU_FACT);
    return !(readl(e->mmio + EDU_STATUS) & EDU_COMPUTING);
}

/* One interrupt by the raise register; true if it came as status v. */
static bool edu_raise(struct edu *e, u32 v, atomic_t *count, int want)
{
    e->status = 0;
    writel(v, e->mmio + EDU_IRQ_RAISE);
    wait_event_timeout(e->wq, atomic_read(count) >= want, HZ);
    return atomic_read(count) >= want && (e->status & v) == v;
}

KTEST(lkpi_pci_edu)
{
    struct pci_dev *pdev = pci_get_device(PCI_VENDOR_ID_QEMU, 0x11e8, NULL);
    SKIP_UNLESS(pdev, "no edu device");
    KEXPECT(pci_resource_flags(pdev, 0) & IORESOURCE_MEM);
    KEXPECT_EQ(pci_resource_len(pdev, 0), 1u << 20);
    KEXPECT(pci_find_capability(pdev, PCI_CAP_ID_MSI) != 0);
    KEXPECT_EQ(pci_find_capability(pdev, PCI_CAP_ID_MSIX), 0);
    KEXPECT_EQ(pci_msi_vec_count(pdev), 1);

    edu_removed = 0;
    KEXPECT_EQ(pci_register_driver(&edu_driver), 0);
    struct edu *e = edu_probed;
    KEXPECT(e != NULL && e->pdev == pdev && pdev->driver == &edu_driver);
    if (!e) return;
    KEXPECT(pci_is_enabled(pdev) && pdev->is_busmaster);
    /* the regions are held: a second claim fails */
    KEXPECT_EQ(pci_request_region(pdev, 0, "again"), -EBUSY);
    KEXPECT(request_mem_region(pci_resource_start(pdev, 0), 4096, "overlap") == NULL);

    /* MMIO */
    u32 id = readl(e->mmio + EDU_ID);
    KEXPECT_EQ(id & 0xff, 0xed);
    KEXPECT(id >> 16 >= 0x0100);    /* version 1.0 or later */
    writel(0x12345678, e->mmio + EDU_LIVENESS);
    KEXPECT_EQ(readl(e->mmio + EDU_LIVENESS), ~0x12345678u);
    writel(0, e->mmio + EDU_LIVENESS);
    KEXPECT_EQ(ioread32(e->mmio + EDU_LIVENESS), 0xffffffffu);
    u32 f = 0;
    KEXPECT(edu_fact(e, 10, &f, false));
    KEXPECT_EQ(f, 3628800);
    KEXPECT(edu_fact(e, 1, &f, false));
    KEXPECT_EQ(f, 1);

    /* INTx, shared like any line */
    if (pdev->irq) {
        KEXPECT(pdev->irq < 16);
        atomic_set(&e->hard, 0);
        KEXPECT_EQ(request_irq(pdev->irq, edu_irq, IRQF_SHARED, "lkpi-edu", e), 0);
        KEXPECT(edu_raise(e, 0x5, &e->hard, 1));
        /* the factorial's own interrupt (status bit 0) */
        e->status = 0;
        KEXPECT(edu_fact(e, 12, &f, true));
        KEXPECT_EQ(f, 479001600);
        wait_event_timeout(e->wq, atomic_read(&e->hard) >= 2, HZ);
        KEXPECT(e->status & 1);
        KEXPECT(lkpi_irq_count(pdev->irq) >= 2);
        KEXPECT(free_irq(pdev->irq, e) != NULL);
    } else {
        printk("    skipped: edu has no INTx line\n");
    }

    /* MSI-X it has not; MSI it has, one vector */
    KEXPECT(pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSIX) < 0);
    unsigned int intx = pdev->irq;
    KEXPECT_EQ(pci_alloc_irq_vectors(pdev, 1, 4, PCI_IRQ_MSI | PCI_IRQ_MSIX), 1);
    KEXPECT(pdev->msi_enabled && !pdev->msix_enabled);
    int irq = pci_irq_vector(pdev, 0);
    KEXPECT(irq >= 0x30 && irq <= 0xef);
    KEXPECT_EQ((int)pdev->irq, irq);
    KEXPECT_EQ(pci_irq_vector(pdev, 1), -EINVAL);
    u16 cmd;
    pci_read_config_word(pdev, PCI_COMMAND, &cmd);
    KEXPECT(cmd & PCI_COMMAND_INTX_DISABLE);
    if (irq > 0) {
        atomic_set(&e->hard, 0);
        atomic_set(&e->threaded, 0);
        KEXPECT_EQ(request_threaded_irq(irq, edu_irq_hard, edu_irq_thread, 0, "lkpi-edu", e), 0);
        KEXPECT_EQ(request_irq(irq, edu_irq, 0, "taken", e), -EBUSY);   /* MSI is not shared */
        KEXPECT(edu_raise(e, 0x10, &e->threaded, 1));
        KEXPECT_EQ(atomic_read(&e->hard), 1);
        /* disabled, an MSI (edu's cannot be masked) waits for enable_irq */
        disable_irq(irq);
        writel(0x20, e->mmio + EDU_IRQ_RAISE);
        msleep(20);
        KEXPECT_EQ(atomic_read(&e->hard), 1);
        enable_irq(irq);
        wait_event_timeout(e->wq, atomic_read(&e->threaded) >= 2, HZ);
        KEXPECT_EQ(atomic_read(&e->hard), 2);
        KEXPECT(e->status & 0x20);
        synchronize_irq(irq);
        KEXPECT_EQ(atomic_read(&e->threaded), 2);
        KEXPECT(free_irq(irq, e) != NULL);
    }
    pci_free_irq_vectors(pdev);
    KEXPECT(!pdev->msi_enabled);
    KEXPECT_EQ(pdev->irq, intx);
    pci_read_config_word(pdev, PCI_COMMAND, &cmd);
    KEXPECT(!(cmd & PCI_COMMAND_INTX_DISABLE));
    /* the old MSI entry point too */
    KEXPECT_EQ(pci_enable_msi(pdev), 0);
    KEXPECT(pdev->msi_enabled);
    pci_disable_msi(pdev);
    KEXPECT(!pdev->msi_enabled);

    pci_unregister_driver(&edu_driver);
    KEXPECT_EQ(edu_removed, 1);
    KEXPECT(pdev->driver == NULL && edu_probed == NULL);
    /* the regions came back with remove */
    struct resource *r = request_mem_region(pci_resource_start(pdev, 0), 4096, "after");
    KEXPECT(r != NULL);
    if (r) release_mem_region(pci_resource_start(pdev, 0), 4096);
    pci_dev_put(pdev);
}
