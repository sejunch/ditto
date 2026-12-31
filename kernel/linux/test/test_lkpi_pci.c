/*
 * Unit tests for the linuxkpi's PCI layer: finding devices and reading
 * their configuration, and a small Linux-style driver for QEMU's edu
 * device (`-device edu`, docs/specs/edu.rst in QEMU): probe through
 * pci_register_driver(), BAR 0 by pci_iomap(), its identification and
 * liveness registers, the factorial it computes, and its interrupt by
 * INTx and by MSI (threaded, and while disabled), and its DMA engine
 * on coherent memory and a streaming mapping; and /dev/lkpi-edu*: BAR 0
 * mapped into a test address space uncached and write-combining by
 * remap_pfn_range(), and coherent DMA memory by a fault method, with the
 * DMA engine writing into it.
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
#include <linux/dma-mapping.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/mm.h>
#include <linux/uaccess.h>
#include <asm/pgtable.h>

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
#define EDU_DMA_SRC    0x80
#define EDU_DMA_DST    0x88
#define EDU_DMA_COUNT  0x90
#define EDU_DMA_CMD    0x98
#define  EDU_DMA_RUN    0x1
#define  EDU_DMA_TO_RAM 0x2         /* direction: from edu's buffer to RAM */
#define  EDU_DMA_IRQ    0x4
#define EDU_DMA_BUF    0x40000     /* edu's own 4 KiB buffer, in its DMA space */
#define EDU_DMA_DONE   0x100       /* interrupt status bit */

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

/* One DMA transfer of n bytes; true once edu has said by interrupt (the
 * want-th) that it is done. */
static bool edu_dma(struct edu *e, u64 src, u64 dst, u32 n, u32 dir, int want)
{
    e->status = 0;
    writeq(src, e->mmio + EDU_DMA_SRC);
    writeq(dst, e->mmio + EDU_DMA_DST);
    writeq(n, e->mmio + EDU_DMA_COUNT);
    writeq(EDU_DMA_RUN | EDU_DMA_IRQ | dir, e->mmio + EDU_DMA_CMD);
    wait_event_timeout(e->wq, atomic_read(&e->hard) >= want, 2 * HZ);
    return atomic_read(&e->hard) >= want && (e->status & EDU_DMA_DONE) &&
           !(readq(e->mmio + EDU_DMA_CMD) & EDU_DMA_RUN);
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

    /* DMA: edu's engine (28 address bits) copies RAM into its buffer and
     * back out, and says it is done by interrupt */
    KEXPECT_EQ(dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(28)), 0);
    dma_addr_t h = 0;
    u8 *buf = dma_alloc_coherent(&pdev->dev, 2 * PAGE_SIZE, &h, GFP_KERNEL);
    KEXPECT(buf != NULL && h + 2 * PAGE_SIZE <= (1ULL << 28));
    KEXPECT_EQ(pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI), 1);
    irq = pci_irq_vector(pdev, 0);
    if (buf && irq > 0 && request_irq(irq, edu_irq, 0, "lkpi-edu", e) == 0) {
        for (int i = 0; i < (int)PAGE_SIZE; i++) buf[i] = (u8)(i * 13 + 1);
        atomic_set(&e->hard, 0);
        dma_sync_single_for_device(&pdev->dev, h, PAGE_SIZE, DMA_TO_DEVICE);
        KEXPECT(edu_dma(e, h, EDU_DMA_BUF, PAGE_SIZE, 0, 1));
        KEXPECT(edu_dma(e, EDU_DMA_BUF, h + PAGE_SIZE, PAGE_SIZE, EDU_DMA_TO_RAM, 2));
        dma_sync_single_for_cpu(&pdev->dev, h + PAGE_SIZE, PAGE_SIZE, DMA_FROM_DEVICE);
        KEXPECT(memcmp(buf, buf + PAGE_SIZE, PAGE_SIZE) == 0);
        /* a streaming mapping of a kmalloc buffer: edu reaches it, or the
         * mapping says it cannot (no bounce buffers) */
        u8 *s = kzalloc(256, GFP_KERNEL);
        KEXPECT(s != NULL);
        if (s) {
            dma_addr_t sa = dma_map_single(&pdev->dev, s, 256, DMA_FROM_DEVICE);
            if (dma_mapping_error(&pdev->dev, sa)) {
                KEXPECT(virt_to_phys(s) + 255 > DMA_BIT_MASK(28));
            } else {
                KEXPECT(edu_dma(e, EDU_DMA_BUF + 512, sa, 256, EDU_DMA_TO_RAM, 3));
                dma_unmap_single(&pdev->dev, sa, 256, DMA_FROM_DEVICE);
                KEXPECT(memcmp(s, buf + 512, 256) == 0);
            }
            kfree(s);
        }
        /* and one into memory below the mask (part of the coherent buffer) */
        u8 *t = buf + PAGE_SIZE + 2048;
        memset(t, 0, 256);
        dma_addr_t ta = dma_map_single(&pdev->dev, t, 256, DMA_FROM_DEVICE);
        KEXPECT(!dma_mapping_error(&pdev->dev, ta) && ta == h + PAGE_SIZE + 2048);
        KEXPECT(edu_dma(e, EDU_DMA_BUF + 512, ta, 256, EDU_DMA_TO_RAM, atomic_read(&e->hard) + 1));
        dma_unmap_single(&pdev->dev, ta, 256, DMA_FROM_DEVICE);
        KEXPECT(memcmp(t, buf + 512, 256) == 0);
        KEXPECT(free_irq(irq, e) != NULL);
    }
    pci_free_irq_vectors(pdev);
    dma_free_coherent(&pdev->dev, 2 * PAGE_SIZE, buf, h);
    KEXPECT_EQ(dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32)), 0);

    pci_unregister_driver(&edu_driver);
    KEXPECT_EQ(edu_removed, 1);
    KEXPECT(pdev->driver == NULL && edu_probed == NULL);
    /* the regions came back with remove */
    struct resource *r = request_mem_region(pci_resource_start(pdev, 0), 4096, "after");
    KEXPECT(r != NULL);
    if (r) release_mem_region(pci_resource_start(pdev, 0), 4096);
    pci_dev_put(pdev);
}

/* ---- /dev/lkpi-edu: mappings of BAR 0 and of DMA memory ---- */

enum { EM_BAR_UC, EM_BAR_WC, EM_DMA };

static struct {
    struct edu *e;
    void *dma;                      /* 2 pages of coherent memory */
    dma_addr_t dma_handle;
    int faults;
} em;

static vm_fault_t edu_vm_fault(struct vm_fault *vmf)
{
    em.faults++;
    unsigned long pfn = virt_to_phys(em.dma) >> PAGE_SHIFT;
    return vmf_insert_pfn(vmf->vma, vmf->address, pfn + vmf->pgoff);
}

static const struct vm_operations_struct edu_vm_ops = { .fault = edu_vm_fault };

static int edu_dev_mmap(struct file *f, struct vm_area_struct *vma)
{
    struct pci_dev *pdev = em.e->pdev;
    unsigned long len = vma->vm_end - vma->vm_start;
    switch (iminor(file_inode(f))) {
    case EM_BAR_UC:
    case EM_BAR_WC:
        if ((vma->vm_pgoff << PAGE_SHIFT) + len > pci_resource_len(pdev, 0)) return -EINVAL;
        vma->vm_page_prot = iminor(file_inode(f)) == EM_BAR_WC ? pgprot_writecombine(vma->vm_page_prot)
                                                                : pgprot_noncached(vma->vm_page_prot);
        return io_remap_pfn_range(vma, vma->vm_start, (pci_resource_start(pdev, 0) >> PAGE_SHIFT) + vma->vm_pgoff,
                                  len, vma->vm_page_prot);
    case EM_DMA:
        if (vma->vm_pgoff + vma_pages(vma) > 2) return -EINVAL;
        vm_flags_set(vma, VM_IO | VM_PFNMAP | VM_DONTEXPAND | VM_DONTCOPY);
        vma->vm_ops = &edu_vm_ops;
        return 0;
    }
    return -ENODEV;
}

static const struct file_operations edu_dev_fops = { .owner = THIS_MODULE, .mmap = edu_dev_mmap };

KTEST(lkpi_pci_edu_mmap)
{
    struct pci_dev *pdev = pci_get_device(PCI_VENDOR_ID_QEMU, 0x11e8, NULL);
    SKIP_UNLESS(pdev, "no edu device");
    KEXPECT_EQ(pci_register_driver(&edu_driver), 0);
    em.e = edu_probed;
    KEXPECT(em.e != NULL);
    if (!em.e) { pci_dev_put(pdev); return; }
    int major = register_chrdev(0, "lkpi-edu", &edu_dev_fops);
    KEXPECT(major > 0);
    struct class *cls = class_create("lkpi-edu");
    const char *names[] = { "lkpi-edu-uc", "lkpi-edu-wc", "lkpi-edu-dma" };
    for (int m = 0; m < 3; m++) device_create(cls, NULL, MKDEV(major, m), NULL, "%s", names[m]);
    KEXPECT_EQ(dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(28)), 0);
    em.dma = dma_alloc_coherent(&pdev->dev, 2 * PAGE_SIZE, &em.dma_handle, GFP_KERNEL);
    KEXPECT(em.dma != NULL);
    void *mm = lkpi_os_ktest_mm_new();
    KEXPECT(mm != NULL);
    int err;
    u64 bar = pci_resource_start(pdev, 0);

    /* BAR 0, uncached (UC-: PCD) and write-combining (PWT), at the BAR */
    void *fu = lkpi_os_ktest_open("/dev/lkpi-edu-uc", O_RDWR, &err);
    void *fw = lkpi_os_ktest_open("/dev/lkpi-edu-wc", O_RDWR, &err);
    KEXPECT(fu && fw);
    long u = fu ? lkpi_os_ktest_mm_map_file(mm, fu, 4 * PAGE_SIZE, true, true, 0) : -1;
    long w = fw ? lkpi_os_ktest_mm_map_file(mm, fw, PAGE_SIZE, true, true, PAGE_SIZE) : -1;
    KEXPECT(u > 0 && w > 0);
    if (u > 0) {
        u64 e = lkpi_os_ktest_pte(mm, u);
        KEXPECT((e & 1) && (e & 0x10) && !(e & 0x8));            /* present, PCD, not PWT */
        KEXPECT_EQ(e & 0x000ffffffffff000ULL, bar);
        KEXPECT_EQ(lkpi_os_ktest_pte(mm, u + 3 * PAGE_SIZE) & 0x000ffffffffff000ULL, bar + 3 * PAGE_SIZE);
        /* (the registers take only 4- and 8-byte accesses, which the
         * kernel's byte-wise user copies are not: a user program's are) */
        /* device memory has no pages to pin */
        struct page *pg;
        KEXPECT_EQ(get_user_pages(u, 1, 0, &pg), -EFAULT);
        KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, u, 4 * PAGE_SIZE), 0);
        KEXPECT_EQ(lkpi_os_ktest_pte(mm, u), 0);
    }
    if (w > 0) {
        u64 e = lkpi_os_ktest_pte(mm, w);
        KEXPECT((e & 1) && (e & 0x8) && !(e & 0x10));            /* present, PWT, not PCD */
        KEXPECT_EQ(e & 0x000ffffffffff000ULL, bar + PAGE_SIZE);
        KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, w, PAGE_SIZE), 0);
    }
    /* past the BAR: refused */
    KEXPECT_EQ(fu ? lkpi_os_ktest_mm_map_file(mm, fu, 2 * PAGE_SIZE, false, true, (1 << 20) - PAGE_SIZE) : -1,
               -EINVAL);

    /* coherent memory, faulted in; edu's DMA engine writes, the process reads */
    void *fd = lkpi_os_ktest_open("/dev/lkpi-edu-dma", O_RDWR, &err);
    long d = fd && em.dma ? lkpi_os_ktest_mm_map_file(mm, fd, 2 * PAGE_SIZE, true, true, 0) : -1;
    KEXPECT(d > 0);
    int irq = -1;
    if (d > 0 && pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI) == 1) {
        irq = pci_irq_vector(pdev, 0);
        KEXPECT_EQ(request_irq(irq, edu_irq, 0, "lkpi-edu", em.e), 0);
        KEXPECT_EQ(lkpi_os_ktest_pte(mm, d), 0);
        /* the process writes a pattern; edu copies it to its buffer and back to page 2 */
        u8 pat[64];
        for (int i = 0; i < 64; i++) pat[i] = (u8)(i * 7 + 3);
        KEXPECT_EQ(copy_to_user((void __user *)d, pat, sizeof pat), 0);
        KEXPECT_EQ(em.faults, 1);
        KEXPECT(memcmp(em.dma, pat, sizeof pat) == 0);
        atomic_set(&em.e->hard, 0);
        KEXPECT(edu_dma(em.e, em.dma_handle, EDU_DMA_BUF, 64, 0, 1));
        KEXPECT(edu_dma(em.e, EDU_DMA_BUF, em.dma_handle + PAGE_SIZE + 128, 64, EDU_DMA_TO_RAM, 2));
        u8 back[64] = { 0 };
        KEXPECT_EQ(copy_from_user(back, (void __user *)(d + PAGE_SIZE + 128), sizeof back), 0);
        KEXPECT(memcmp(back, pat, sizeof pat) == 0);
        KEXPECT_EQ(em.faults, 2);
        KEXPECT(lkpi_os_ktest_pte(mm, d + PAGE_SIZE) & 1);
        free_irq(irq, em.e);
        pci_free_irq_vectors(pdev);
        /* VM_DONTCOPY: not in a fork's child */
        void *child = lkpi_os_ktest_mm_fork(mm);
        KEXPECT(child && lkpi_os_ktest_fault(child, d, false) == -EFAULT);
        if (child) lkpi_os_ktest_mm_put(child);
    }
    if (d > 0) KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, d, 2 * PAGE_SIZE), 0);
    if (fd) lkpi_os_ktest_close(fd);
    if (fu) lkpi_os_ktest_close(fu);
    if (fw) lkpi_os_ktest_close(fw);
    if (mm) {
        lkpi_os_ktest_mm_use(NULL);
        lkpi_os_ktest_mm_put(mm);
    }
    if (em.dma) dma_free_coherent(&pdev->dev, 2 * PAGE_SIZE, em.dma, em.dma_handle);
    dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
    for (int m = 0; m < 3; m++) device_destroy(cls, MKDEV(major, m));
    class_destroy(cls);
    if (major > 0) unregister_chrdev(major, "lkpi-edu");
    pci_unregister_driver(&edu_driver);
    pci_dev_put(pdev);
}
