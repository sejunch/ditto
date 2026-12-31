/*
 * lkpi_testdev.c: /dev/lkpi-mmap, a Linux-style driver for the
 * user-space test of device mappings (user/tests/lkpi_mmap.c, which
 * make check-pci runs).  Only with lkpi_testdev on the kernel command
 * line (kernel/linux/bridge.c's lkpi_drivers_init calls it) and QEMU's
 * edu device present (`-device edu`).
 *
 * mmap maps edu's BAR 0 into the process uncached, page by page from
 * the fault method (vmf_insert_pfn), as NVIDIA maps a GPU's registers:
 * the program reads and writes the registers with 4-byte accesses, which
 * edu requires.  Its ioctls:
 *
 *   LKPI_MMAP_REVOKE  take the pages away from every mapping
 *                     (unmap_mapping_range) and answer the next faults
 *                     with VM_FAULT_SIGBUS: the next access is a SIGBUS
 *   LKPI_MMAP_ALLOW   fault the pages in again
 *   LKPI_MMAP_FAULTS  how many faults the method has served
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/fs.h>
#include <linux/device.h>
#include <linux/mm.h>
#include <asm/pgtable.h>
#include <linux/mutex.h>
#include <linux/string.h>

#define LKPI_MMAP_REVOKE 0x4d01
#define LKPI_MMAP_ALLOW  0x4d02
#define LKPI_MMAP_FAULTS 0x4d03

int lkpi_testdev_boot(void);

static struct {
    struct pci_dev *pdev;
    struct address_space *mapping;  /* of the device's inode: every file shares it */
    struct mutex lock;              /* revoked, against the fault */
    bool revoked;
    long faults;
} td;

static vm_fault_t td_fault(struct vm_fault *vmf)
{
    mutex_lock(&td.lock);
    vm_fault_t r = VM_FAULT_SIGBUS;
    if (!td.revoked) {
        td.faults++;
        r = vmf_insert_pfn(vmf->vma, vmf->address, (pci_resource_start(td.pdev, 0) >> PAGE_SHIFT) + vmf->pgoff);
    }
    mutex_unlock(&td.lock);
    return r;
}

static const struct vm_operations_struct td_vm_ops = { .fault = td_fault };

static int td_mmap(struct file *f, struct vm_area_struct *vma)
{
    (void)f;
    if ((vma->vm_pgoff << PAGE_SHIFT) + (vma->vm_end - vma->vm_start) > pci_resource_len(td.pdev, 0))
        return -EINVAL;
    vm_flags_set(vma, VM_IO | VM_PFNMAP | VM_DONTEXPAND | VM_DONTDUMP);
    vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
    vma->vm_ops = &td_vm_ops;
    return 0;
}

static int td_open(struct inode *inode, struct file *f)
{
    (void)inode;
    td.mapping = f->f_mapping;
    return 0;
}

static long td_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
    (void)f; (void)arg;
    long r = 0;
    mutex_lock(&td.lock);
    switch (cmd) {
    case LKPI_MMAP_REVOKE:
        td.revoked = true;
        /* under the lock the fault takes, as NVIDIA revokes its mappings */
        unmap_mapping_range(td.mapping, 0, 0, 1);
        break;
    case LKPI_MMAP_ALLOW: td.revoked = false; break;
    case LKPI_MMAP_FAULTS: r = td.faults; break;
    default: r = -ENOTTY;
    }
    mutex_unlock(&td.lock);
    return r;
}

static const struct file_operations td_fops = {
    .owner = THIS_MODULE, .open = td_open, .mmap = td_mmap, .unlocked_ioctl = td_ioctl,
};

static int td_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
    (void)id;
    int r = pci_enable_device(pdev);
    if (r) return r;
    r = pci_request_regions(pdev, "lkpi-mmap");
    if (r) {
        pci_disable_device(pdev);
        return r;
    }
    td.pdev = pdev;
    return 0;
}

static const struct pci_device_id td_ids[] = {
    { PCI_DEVICE(PCI_VENDOR_ID_QEMU, 0x11e8) },
    { 0 }
};

static struct pci_driver td_driver = { .name = "lkpi-mmap", .id_table = td_ids, .probe = td_probe };

static char *td_devnode(const struct device *dev, umode_t *mode)
{
    (void)dev;
    if (mode) *mode = 0666;
    return NULL;
}

int lkpi_testdev_boot(void)
{
    mutex_init(&td.lock);
    int r = pci_register_driver(&td_driver);
    if (r || !td.pdev) {
        pr_info("lkpi-mmap: no edu device\n");
        if (!r) pci_unregister_driver(&td_driver);
        return r ? r : -ENODEV;
    }
    int major = register_chrdev(0, "lkpi-mmap", &td_fops);
    if (major < 0) return major;
    struct class *cls = class_create("lkpi-mmap");
    if (IS_ERR(cls)) return (int)PTR_ERR(cls);
    cls->devnode = td_devnode;
    struct device *d = device_create(cls, NULL, MKDEV(major, 0), NULL, "lkpi-mmap");
    if (IS_ERR(d)) return (int)PTR_ERR(d);
    pr_info("lkpi-mmap: /dev/lkpi-mmap maps edu's BAR 0 (%u:0)\n", major);
    return 0;
}
