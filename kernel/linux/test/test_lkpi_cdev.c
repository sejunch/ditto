/*
 * Unit tests for the linuxkpi's character devices, files and mappings: a
 * small Linux-style driver with four minors (alloc_chrdev_region,
 * cdev_add, device_create) opened through Ditto's VFS; read, write,
 * llseek, ioctl and poll (woken from a Linux wait queue); mmap of its
 * pages into a test address space by remap_pfn_range, by a fault method
 * with vmf_insert_pfn (write-combining), and by vm_insert_page; splits,
 * munmap, fork (and VM_DONTCOPY), taking the frames away again
 * (unmap_mapping_range: the next access is a SIGBUS while the driver
 * says so, and works again afterwards), find_vma and current->mm, and a
 * file that stays open while it is mapped.  /dev nodes made by a rule
 * (lkpi/devnode.h) for a driver that makes none.  Notifier chains too.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/poll.h>
#include <linux/mm.h>
#include <linux/sched/mm.h>
#include <linux/mmap_lock.h>
#include <linux/pagemap.h>
#include <linux/notifier.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <asm/pgtable.h>
#include <lkpi/os.h>
#include <lkpi/devnode.h>

#define NPAGES 4
#define T_IOC_ECHO   0x4c01         /* returns arg * 2 */
#define T_IOC_REVOKE 0x4c02         /* arg 1: take the mappings away and refuse faults; 0: allow */

/* Minors: what mmap does. */
enum { M_REMAP, M_FAULT, M_DONTCOPY, M_PAGES };

static struct tdev {
    char buf[64];
    struct page *pages;             /* NPAGES contiguous pages (frames for remap and fault) */
    struct page *single[2];         /* pages of their own (vm_insert_page) */
    wait_queue_head_t wq;
    bool ready, revoked;
    struct address_space *mapping;  /* of the device's inode */
    struct inode *inode;
    atomic_t opens, releases, vm_opens, vm_closes, faults;
} T;

static int t_open(struct inode *inode, struct file *f)
{
    f->private_data = &T;
    T.inode = inode;
    T.mapping = f->f_mapping;
    atomic_inc(&T.opens);
    return 0;
}

static int t_release(struct inode *inode, struct file *f)
{
    (void)inode; (void)f;
    atomic_inc(&T.releases);
    return 0;
}

static ssize_t t_read(struct file *f, char __user *buf, size_t len, loff_t *pos)
{
    (void)f;
    if (*pos >= (loff_t)sizeof T.buf) return 0;
    len = min(len, sizeof T.buf - (size_t)*pos);
    if (copy_to_user(buf, T.buf + *pos, len)) return -EFAULT;
    *pos += len;
    return len;
}

static ssize_t t_write(struct file *f, const char __user *buf, size_t len, loff_t *pos)
{
    (void)f;
    if (*pos >= (loff_t)sizeof T.buf) return -ENOSPC;
    len = min(len, sizeof T.buf - (size_t)*pos);
    if (copy_from_user(T.buf + *pos, buf, len)) return -EFAULT;
    *pos += len;
    return len;
}

static long t_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
    (void)f;
    switch (cmd) {
    case T_IOC_ECHO: return (long)arg * 2;
    case T_IOC_REVOKE:
        T.revoked = arg;
        if (arg) unmap_mapping_range(T.mapping, 0, 0, 1);
        return 0;
    }
    return -ENOTTY;
}

static __poll_t t_poll(struct file *f, poll_table *pt)
{
    poll_wait(f, &T.wq, pt);
    return READ_ONCE(T.ready) ? EPOLLIN | EPOLLRDNORM : 0;
}

static void t_vm_open(struct vm_area_struct *vma) { (void)vma; atomic_inc(&T.vm_opens); }
static void t_vm_close(struct vm_area_struct *vma) { (void)vma; atomic_inc(&T.vm_closes); }

/* Every page of the mapping at once, as NVIDIA's fault does. */
static vm_fault_t t_vm_fault(struct vm_fault *vmf)
{
    struct vm_area_struct *vma = vmf->vma;
    atomic_inc(&T.faults);
    if (READ_ONCE(T.revoked)) return VM_FAULT_SIGBUS;
    vm_fault_t r = VM_FAULT_NOPAGE;
    for (unsigned long i = 0; i < vma_pages(vma) && r == VM_FAULT_NOPAGE; i++)
        r = vmf_insert_pfn(vma, vma->vm_start + i * PAGE_SIZE, page_to_pfn(T.pages) + vma->vm_pgoff + i);
    return r;
}

static const struct vm_operations_struct t_vm_ops = {
    .open = t_vm_open, .close = t_vm_close, .fault = t_vm_fault,
};

static int t_mmap(struct file *f, struct vm_area_struct *vma)
{
    if (vma->vm_pgoff + vma_pages(vma) > NPAGES) return -EINVAL;
    vma->vm_private_data = &T;
    vma->vm_ops = &t_vm_ops;
    switch (iminor(file_inode(f))) {
    case M_REMAP:
        return remap_pfn_range(vma, vma->vm_start, page_to_pfn(T.pages) + vma->vm_pgoff,
                               vma->vm_end - vma->vm_start, vma->vm_page_prot);
    case M_DONTCOPY:
        vm_flags_set(vma, VM_DONTCOPY);
        fallthrough;
    case M_FAULT:
        vm_flags_set(vma, VM_IO | VM_PFNMAP | VM_DONTEXPAND);
        vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
        return 0;
    case M_PAGES:
        for (unsigned long i = 0; i < vma_pages(vma); i++) {
            if (vma->vm_pgoff + i >= 2) return -EINVAL;
            int r = vm_insert_page(vma, vma->vm_start + i * PAGE_SIZE, T.single[vma->vm_pgoff + i]);
            if (r) return r;
        }
        return 0;
    }
    return -ENODEV;
}

static const struct file_operations t_fops = {
    .owner = THIS_MODULE,
    .open = t_open,
    .release = t_release,
    .read = t_read,
    .write = t_write,
    .llseek = default_llseek,
    .unlocked_ioctl = t_ioctl,
    .poll = t_poll,
    .mmap = t_mmap,
};

static int t_waker(void *arg)
{
    (void)arg;
    msleep(30);
    WRITE_ONCE(T.ready, true);
    wake_up(&T.wq);
    return 0;
}

/* The entry's cache bits (PWT, PCD) and whether it is there. */
#define PTE_P   0x1ULL
#define PTE_W   0x2ULL
#define PTE_PWT 0x8ULL
#define PTE_PCD 0x10ULL

static void *t_open_node(int minor, unsigned flags)
{
    char path[32];
    snprintf(path, sizeof path, "/dev/lkpi-test%d", minor);
    int err = 0;
    void *f = lkpi_os_ktest_open(path, flags, &err);
    return f;
}

KTEST(lkpi_cdev_files)
{
    memset(&T, 0, sizeof T);
    init_waitqueue_head(&T.wq);
    T.pages = alloc_pages(GFP_KERNEL | __GFP_ZERO, 2);
    T.single[0] = alloc_page(GFP_KERNEL | __GFP_ZERO);
    T.single[1] = alloc_page(GFP_KERNEL | __GFP_ZERO);
    KEXPECT(T.pages && T.single[0] && T.single[1]);
    if (!T.pages || !T.single[0] || !T.single[1]) return;
    long b = -1, c = -1, d = -1;
    int maps = 0;
    dev_t dev = 0;
    KEXPECT_EQ(alloc_chrdev_region(&dev, 0, 4, "lkpi-test"), 0);
    KEXPECT(MAJOR(dev) >= CHRDEV_MAJOR_DYN_END && MAJOR(dev) <= 254 && MINOR(dev) == 0);
    /* the region is held: not twice */
    KEXPECT_EQ(register_chrdev_region(MKDEV(MAJOR(dev), 2), 1, "again"), -EBUSY);
    struct cdev cd;
    cdev_init(&cd, &t_fops);
    cd.owner = THIS_MODULE;
    KEXPECT_EQ(cdev_add(&cd, dev, 4), 0);
    struct class *cls = class_create("lkpi-test");
    KEXPECT(!IS_ERR(cls));
    for (int m = 0; m < 4; m++)
        KEXPECT(!IS_ERR(device_create(cls, NULL, MKDEV(MAJOR(dev), m), NULL, "lkpi-test%d", m)));

    void *mm = lkpi_os_ktest_mm_new();
    KEXPECT(mm != NULL);
    if (!mm) return;
    long ub = lkpi_os_ktest_mm_map(mm, PAGE_SIZE, true);
    char __user *u = (char __user *)ub;
    KEXPECT(ub > 0);

    void *f = t_open_node(M_REMAP, O_RDWR);
    KEXPECT(f != NULL);
    if (!f) goto out;
    KEXPECT_EQ(atomic_read(&T.opens), 1);
    KEXPECT(T.inode && iminor(T.inode) == M_REMAP && imajor(T.inode) == MAJOR(dev));
    KEXPECT(T.mapping == T.inode->i_mapping);
    /* the inode is the node's, shared by its files */
    struct inode *first = T.inode;
    void *f2 = t_open_node(M_REMAP, O_RDONLY);
    KEXPECT(f2 != NULL && T.inode == first);

    /* read, write, llseek, ioctl */
    KEXPECT_EQ(copy_to_user(u, "hello", 6), 0);
    KEXPECT_EQ(lkpi_os_ktest_write(f, u, 6), 6);
    KEXPECT_EQ(lkpi_os_ktest_lseek(f, 0, 1 /* SEEK_CUR */), 6);
    KEXPECT_EQ(lkpi_os_ktest_lseek(f, 1, 0 /* SEEK_SET */), 1);
    KEXPECT_EQ(lkpi_os_ktest_read(f, u + 100, 5), 5);
    char kb[8] = { 0 };
    KEXPECT_EQ(copy_from_user(kb, u + 100, 5), 0);
    KEXPECT(strcmp(kb, "ello") == 0);
    KEXPECT_EQ(lkpi_os_ktest_write(f2, u, 1), -EBADF);         /* opened read-only */
    KEXPECT_EQ(lkpi_os_ktest_read(f, (void *)8, 4), -EFAULT);  /* the driver's copy_to_user fails */
    KEXPECT_EQ(lkpi_os_ktest_ioctl(f, T_IOC_ECHO, 21), 42);
    KEXPECT_EQ(lkpi_os_ktest_ioctl(f, 0x1234, 0), -ENOTTY);

    /* poll: not ready, then woken by the driver's wait queue */
    KEXPECT_EQ(lkpi_os_ktest_poll(f, POLLIN, 0) & POLLIN, 0);
    KEXPECT(waitqueue_active(&T.wq));                           /* the file's entry stays */
    unsigned long t0 = jiffies;
    struct task_struct *w = kthread_run(t_waker, NULL, "lkpi-waker");
    KEXPECT(!IS_ERR(w));
    KEXPECT(lkpi_os_ktest_poll(f, POLLIN, 2000) & POLLIN);
    KEXPECT(time_before(jiffies, t0 + HZ));                     /* woken, not timed out */
    msleep(10);                                                 /* the waker ends */

    /* current->mm and the mm_struct */
    struct mm_struct *lmm = current->mm;
    KEXPECT(lmm != NULL && lmm->lkpi_os == mm && current->mm == lmm);
    mmgrab(lmm);
    KEXPECT_EQ(atomic_read(&lmm->mm_count), 2);
    mmdrop(lmm);
    KEXPECT(mmget_not_zero(lmm));
    mmput(lmm);
    mmap_read_lock(lmm);
    struct vm_area_struct *av = find_vma(lmm, ub);
    KEXPECT(av && av->vm_start == (unsigned long)ub && (av->vm_flags & VM_WRITE) && !(av->vm_flags & VM_IO));
    KEXPECT(find_vma_intersection(lmm, 0x10000, 0x20000) == NULL);
    mmap_read_unlock(lmm);

    /* mmap by remap_pfn_range: there at once, write-back, the driver's pages */
    long a = lkpi_os_ktest_mm_map_file(mm, f, NPAGES * PAGE_SIZE, true, true, 0);
    KEXPECT(a > 0);
    if (a <= 0) goto out_files;
    for (int i = 0; i < NPAGES; i++) {
        u64 e = lkpi_os_ktest_pte(mm, a + i * PAGE_SIZE);
        KEXPECT((e & PTE_P) && (e & PTE_W) && !(e & (PTE_PWT | PTE_PCD)));
        KEXPECT_EQ(e & 0x000ffffffffff000ULL, page_to_phys(T.pages) + i * PAGE_SIZE);
    }
    KEXPECT_EQ(copy_to_user((char __user *)a + PAGE_SIZE + 8, "dev", 4), 0);
    KEXPECT(strcmp((char *)page_address(T.pages) + PAGE_SIZE + 8, "dev") == 0);
    struct vm_area_struct *dv = find_vma(lmm, a);
    KEXPECT(dv && dv->vm_private_data == &T && dv->vm_ops == &t_vm_ops && dv->vm_file);
    KEXPECT(dv && (dv->vm_flags & (VM_IO | VM_PFNMAP)) == (VM_IO | VM_PFNMAP) && (dv->vm_flags & VM_SHARED));
    struct page *pg = NULL;
    KEXPECT_EQ(get_user_pages(a, 1, 0, &pg), -EFAULT);         /* VM_IO: no pages */
    /* a hole in the middle: two splits (open), one part gone (close) */
    KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, a + PAGE_SIZE, PAGE_SIZE), 0);
    KEXPECT_EQ(atomic_read(&T.vm_opens), 2);
    KEXPECT_EQ(atomic_read(&T.vm_closes), 1);
    KEXPECT_EQ(lkpi_os_ktest_pte(mm, a + PAGE_SIZE), 0);
    KEXPECT(lkpi_os_ktest_pte(mm, a + 2 * PAGE_SIZE) & PTE_P);
    struct vm_area_struct *hi = find_vma(lmm, a + PAGE_SIZE);
    KEXPECT(hi && hi->vm_start == (unsigned long)a + 2 * PAGE_SIZE && hi->vm_pgoff == 2);
    struct vm_area_struct *lo = find_vma(lmm, a);
    KEXPECT(lo && lo->vm_end == (unsigned long)a + PAGE_SIZE && lo != hi);
    KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, a, NPAGES * PAGE_SIZE), 0);
    KEXPECT_EQ(atomic_read(&T.vm_closes), 3);
    /* too long for the device: refused, and nothing is left */
    KEXPECT_EQ(lkpi_os_ktest_mm_map_file(mm, f, 2 * NPAGES * PAGE_SIZE, true, true, 0), -EINVAL);
    KEXPECT_EQ(atomic_read(&T.vm_closes), 3);

    /* mmap by a fault method, write-combining */
    void *ff = t_open_node(M_FAULT, O_RDWR);
    KEXPECT(ff != NULL);
    b = ff ? lkpi_os_ktest_mm_map_file(mm, ff, NPAGES * PAGE_SIZE, true, true, 0) : -1;
    KEXPECT(b > 0);
    if (b > 0) {
        KEXPECT_EQ(lkpi_os_ktest_pte(mm, b), 0);                /* nothing until touched */
        KEXPECT_EQ(atomic_read(&T.faults), 0);
        strcpy((char *)page_address(T.pages) + 3 * PAGE_SIZE, "wc");
        KEXPECT_EQ(copy_from_user(kb, (char __user *)b + 3 * PAGE_SIZE, 3), 0);
        KEXPECT(strcmp(kb, "wc") == 0);
        KEXPECT_EQ(atomic_read(&T.faults), 1);
        for (int i = 0; i < NPAGES; i++) {                      /* one fault put them all in */
            u64 e = lkpi_os_ktest_pte(mm, b + i * PAGE_SIZE);
            KEXPECT((e & PTE_P) && (e & PTE_PWT) && !(e & PTE_PCD));
        }
        /* a fork: the child's copy is the driver's too (open) */
        void *child = lkpi_os_ktest_mm_fork(mm);
        KEXPECT(child != NULL);
        KEXPECT_EQ(atomic_read(&T.vm_opens), 3);
        KEXPECT(child && (lkpi_os_ktest_pte(child, b) & PTE_P));
        /* revoked: gone from both, and an access is a SIGBUS */
        KEXPECT_EQ(lkpi_os_ktest_ioctl(ff, T_IOC_REVOKE, 1), 0);
        for (int i = 0; i < NPAGES; i++) KEXPECT_EQ(lkpi_os_ktest_pte(mm, b + i * PAGE_SIZE), 0);
        KEXPECT(child && lkpi_os_ktest_pte(child, b) == 0);
        KEXPECT_EQ(lkpi_os_ktest_fault(mm, b + PAGE_SIZE, false), -EIO);
        KEXPECT(copy_from_user(kb, (char __user *)b, 1) != 0);  /* the kernel's access fails cleanly */
        KEXPECT_EQ(atomic_read(&T.faults), 3);
        /* allowed again: back on the next access */
        KEXPECT_EQ(lkpi_os_ktest_ioctl(ff, T_IOC_REVOKE, 0), 0);
        KEXPECT_EQ(copy_from_user(kb, (char __user *)b + 3 * PAGE_SIZE, 3), 0);
        KEXPECT(strcmp(kb, "wc") == 0);
        KEXPECT(lkpi_os_ktest_pte(mm, b) & PTE_P);
        KEXPECT_EQ(lkpi_os_ktest_fault(child, b, true), 0);    /* the child faults its own in */
        KEXPECT(lkpi_os_ktest_pte(child, b) & PTE_P);
        /* revoking part of the file: only those pages */
        unmap_mapping_range(T.mapping, PAGE_SIZE, PAGE_SIZE, 1);
        KEXPECT(lkpi_os_ktest_pte(mm, b) & PTE_P);
        KEXPECT_EQ(lkpi_os_ktest_pte(mm, b + PAGE_SIZE), 0);
        KEXPECT(lkpi_os_ktest_pte(mm, b + 2 * PAGE_SIZE) & PTE_P);
        int closes = atomic_read(&T.vm_closes);
        if (child) lkpi_os_ktest_mm_put(child);
        KEXPECT_EQ(atomic_read(&T.vm_closes), closes + 1);
        /* the file stays while it is mapped */
        int rel = atomic_read(&T.releases);
        lkpi_os_ktest_close(ff);
        ff = NULL;
        KEXPECT_EQ(atomic_read(&T.releases), rel);
        KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, b, NPAGES * PAGE_SIZE), 0);
        KEXPECT_EQ(atomic_read(&T.releases), rel + 1);
    }
    if (ff) lkpi_os_ktest_close(ff);

    /* VM_DONTCOPY: a fork's child has a hole there */
    void *fd = t_open_node(M_DONTCOPY, O_RDWR);
    c = fd ? lkpi_os_ktest_mm_map_file(mm, fd, PAGE_SIZE, false, true, 0) : -1;
    KEXPECT(c > 0);
    if (c > 0) {
        KEXPECT_EQ(lkpi_os_ktest_fault(mm, c, false), 0);
        KEXPECT_EQ(lkpi_os_ktest_fault(mm, c, true), -EFAULT);  /* mapped read-only */
        int opens = atomic_read(&T.vm_opens);
        void *child = lkpi_os_ktest_mm_fork(mm);
        KEXPECT(child != NULL);
        KEXPECT_EQ(atomic_read(&T.vm_opens), opens);
        KEXPECT(child && lkpi_os_ktest_fault(child, c, false) == -EFAULT);
        if (child) lkpi_os_ktest_mm_put(child);
        KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, c, PAGE_SIZE), 0);
    }
    if (fd) lkpi_os_ktest_close(fd);

    /* vm_insert_page: the mapping holds references to the pages */
    void *fp = t_open_node(M_PAGES, O_RDWR);
    int before = page_count(T.single[1]);
    d = fp ? lkpi_os_ktest_mm_map_file(mm, fp, PAGE_SIZE, true, true, PAGE_SIZE) : -1;
    KEXPECT(d > 0);
    if (d > 0) {
        KEXPECT_EQ(page_count(T.single[1]), before + 1);
        KEXPECT_EQ(lkpi_os_ktest_pte(mm, d) & 0x000ffffffffff000ULL, page_to_phys(T.single[1]));
        strcpy((char *)page_address(T.single[1]) + 8, "pg");
        KEXPECT_EQ(copy_from_user(kb, (char __user *)d + 8, 3), 0);
        KEXPECT(strcmp(kb, "pg") == 0);
        KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, d, PAGE_SIZE), 0);
        KEXPECT_EQ(page_count(T.single[1]), before);
    }
    if (fp) lkpi_os_ktest_close(fp);

out_files:
    /* every mapping and every copy was closed once */
    maps = (b > 0) + (c > 0) + (d > 0) + 1;
    KEXPECT_EQ(atomic_read(&T.vm_opens) + maps, atomic_read(&T.vm_closes));
    lkpi_os_ktest_close(f2);
    lkpi_os_ktest_close(f);
    KEXPECT_EQ(atomic_read(&T.releases), atomic_read(&T.opens));
    KEXPECT(!waitqueue_active(&T.wq));                          /* the poll entries went with the file */
out:
    lkpi_os_ktest_mm_use(NULL);
    lkpi_os_ktest_mm_put(mm);
    for (int m = 0; m < 4; m++) device_destroy(cls, MKDEV(MAJOR(dev), m));
    class_destroy(cls);
    void *gone = t_open_node(M_REMAP, O_RDWR);
    KEXPECT(gone == NULL);                                      /* the node went with device_destroy */
    if (gone) lkpi_os_ktest_close(gone);
    cdev_del(&cd);
    unregister_chrdev_region(dev, 4);
    __free_pages(T.pages, 2);
    __free_page(T.single[0]);
    __free_page(T.single[1]);
    /* the major is free again */
    KEXPECT_EQ(register_chrdev_region(dev, 4, "lkpi-test"), 0);
    unregister_chrdev_region(dev, 4);
}

static int t_whole_opens;
static int t_whole_open(struct inode *inode, struct file *f) { (void)inode; (void)f; t_whole_opens++; return 0; }
static const struct file_operations t_whole_fops = { .open = t_whole_open };

KTEST(lkpi_cdev_register_chrdev)
{
    /* register_chrdev(0) finds a major and takes every minor */
    int major = register_chrdev(0, "lkpi-whole", &t_whole_fops);
    KEXPECT(major >= CHRDEV_MAJOR_DYN_END && major <= 254);
    if (major < 0) return;
    struct class *cls = class_create("lkpi-whole");
    KEXPECT(!IS_ERR(device_create(cls, NULL, MKDEV(major, 200), NULL, "lkpi-whole200")));
    int err = 0;
    void *f = lkpi_os_ktest_open("/dev/lkpi-whole200", O_RDONLY, &err);
    KEXPECT(f != NULL && t_whole_opens == 1);
    if (f) {
        KEXPECT_EQ(lkpi_os_ktest_ioctl(f, 1, 0), -ENOTTY);    /* no ioctl method */
        KEXPECT_EQ(lkpi_os_ktest_poll(f, POLLIN, 0), DEFAULT_POLLMASK);
        KEXPECT_EQ(lkpi_os_ktest_lseek(f, 0, 0), -ESPIPE);    /* no llseek method */
        lkpi_os_ktest_close(f);
    }
    KEXPECT_EQ(register_chrdev_region(MKDEV(major, 5), 1, "taken"), -EBUSY);
    device_destroy(cls, MKDEV(major, 200));
    class_destroy(cls);
    unregister_chrdev(major, "lkpi-whole");
    KEXPECT_EQ(register_chrdev_region(MKDEV(major, 5), 1, "free"), 0);
    unregister_chrdev_region(MKDEV(major, 5), 1);
}

/* ---- device nodes made by a rule (lkpi/devnode.h) ----
 * A driver in NVIDIA's manner: a region and a cdev, no device_create.
 * The rule gives a node per "probed" minor, one in a directory with an
 * owner, and one per file under a /proc directory it watches (the file's
 * name is the minor), as NVIDIA's capabilities. */

static unsigned int nr_present;         /* minors 0.. the "driver probed" */
static bool with_sub, with_stray;

static void node_set(struct lkpi_devnode *n, dev_t devt, const char *name, umode_t mode, unsigned int id)
{
    strscpy(n->name, name, sizeof n->name);
    n->mode = mode;
    n->uid = n->gid = id;
    n->devt = devt;
}

struct pwalk { dev_t first; struct lkpi_devnode *out; int k, max; };
static void pnode(void *ctx, const char *path)
{
    struct pwalk *w = ctx;
    const char *leaf = strrchr(path, '/');
    unsigned int minor;
    char name[32];
    if (!leaf || sscanf(leaf + 1, "%u", &minor) != 1 || w->k >= w->max) return;
    snprintf(name, sizeof name, "lkpi-node-p%u", minor);
    node_set(&w->out[w->k++], MKDEV(MAJOR(w->first), minor), name, 0640, 0);
}

static int t_nodes(const struct lkpi_devnode_rule *r, dev_t first, unsigned int count, struct lkpi_devnode *out,
                   int max)
{
    (void)r;
    int k = 0;
    char name[32];
    for (unsigned int i = 0; i < nr_present && i < count && k < max; i++) {
        snprintf(name, sizeof name, "lkpi-node%u", i);
        node_set(&out[k++], MKDEV(MAJOR(first), MINOR(first) + i), name, 0666, 0);
    }
    if (with_sub && k < max) node_set(&out[k++], MKDEV(MAJOR(first), 7), "lkpi-nodes/sub7", 0660, 1000);
    if (with_stray && k < max) node_set(&out[k++], MKDEV(MAJOR(first) + 1, 0), "lkpi-node-stray", 0666, 0);   /* not its own */
    struct pwalk w = { first, out, k, max };
    lkpi_proc_walk("lkpi-nodes-test", pnode, &w);
    return w.k;
}

static struct lkpi_devnode_rule t_rule = { .region = "lkpi-nodes", .proc_watch = "lkpi-nodes-test", .nodes = t_nodes };

static bool node_is(const char *path, unsigned int mode, unsigned int id, dev_t devt)
{
    unsigned int m, u, g, ma, mi;
    if (lkpi_os_ktest_stat(path, &m, &u, &g, &ma, &mi)) return false;
    return m == (S_IFCHR | mode) && u == id && g == id && ma == MAJOR(devt) && mi == MINOR(devt);
}

static bool node_there(const char *path)
{
    unsigned int m, u, g, ma, mi;
    return lkpi_os_ktest_stat(path, &m, &u, &g, &ma, &mi) == 0;
}

static int t_pshow(struct seq_file *m, void *v) { (void)m; (void)v; return 0; }
static int t_popen(struct inode *inode, struct file *file) { return single_open(file, t_pshow, NULL); }
static const struct file_operations t_pfops = { .open = t_popen, .read = seq_read, .release = single_release };

KTEST(lkpi_cdev_devnode_rules)
{
    dev_t dev = 0;
    struct cdev cd;
    nr_present = 1;
    with_sub = false;
    with_stray = true;
    t_whole_opens = 0;
    KEXPECT_EQ(alloc_chrdev_region(&dev, 0, 8, "lkpi-nodes"), 0);
    cdev_init(&cd, &t_whole_fops);
    KEXPECT_EQ(cdev_add(&cd, dev, 8), 0);
    KEXPECT(!node_there("/dev/lkpi-node0"));                   /* no rule yet: no node, as on Linux */
    /* a rule added later makes the nodes of a cdev already there */
    lkpi_devnode_rule_add(&t_rule);
    KEXPECT(lkpi_devnode_rule_find("lkpi-nodes") == &t_rule);
    KEXPECT(node_is("/dev/lkpi-node0", 0666, 0, MKDEV(MAJOR(dev), 0)));
    KEXPECT(!node_there("/dev/lkpi-node1"));
    KEXPECT(!node_there("/dev/lkpi-node-stray"));               /* another major's: refused */
    with_stray = false;
    int err = 0;
    void *f = lkpi_os_ktest_open("/dev/lkpi-node0", O_RDWR, &err);
    KEXPECT(f != NULL && t_whole_opens == 1);                  /* it opens the driver's cdev */
    if (f) lkpi_os_ktest_close(f);
    /* more minors in use: a refresh adds theirs, fewer takes them away */
    nr_present = 3;
    lkpi_devnodes_refresh();
    KEXPECT(node_there("/dev/lkpi-node1") && node_is("/dev/lkpi-node2", 0666, 0, MKDEV(MAJOR(dev), 2)));
    nr_present = 2;
    lkpi_devnodes_refresh();
    KEXPECT(node_there("/dev/lkpi-node1") && !node_there("/dev/lkpi-node2"));
    /* a node in a directory, with an owner */
    with_sub = true;
    lkpi_devnodes_refresh();
    KEXPECT(node_is("/dev/lkpi-nodes/sub7", 0660, 1000, MKDEV(MAJOR(dev), 7)));
    /* a node someone made already is left alone, and stays */
    KEXPECT_EQ(lkpi_os_devnode_add("lkpi-node2", 0600, MAJOR(dev), 2), 0);
    nr_present = 3;
    lkpi_devnodes_refresh();
    KEXPECT(node_is("/dev/lkpi-node2", 0600, 0, MKDEV(MAJOR(dev), 2)));
    /* a /proc file under the watched directory: a node, from a work item */
    struct proc_dir_entry *pd = proc_mkdir("lkpi-nodes-test/caps", NULL);
    struct proc_dir_entry *pf = pd ? proc_create_data("5", 0444, pd, &t_pfops, NULL) : NULL;
    KEXPECT(pd && pf);
    lkpi_devnodes_flush();
    KEXPECT(node_is("/dev/lkpi-node-p5", 0640, 0, MKDEV(MAJOR(dev), 5)));
    proc_remove(pf);
    lkpi_devnodes_flush();
    KEXPECT(!node_there("/dev/lkpi-node-p5"));
    remove_proc_entry("lkpi-nodes-test", NULL);
    /* cdev_del takes the rule's nodes away (not the one made by hand) */
    cdev_del(&cd);
    KEXPECT(!node_there("/dev/lkpi-node0") && !node_there("/dev/lkpi-node1") && !node_there("/dev/lkpi-nodes/sub7"));
    KEXPECT(node_there("/dev/lkpi-node2"));
    lkpi_os_devnode_remove("lkpi-node2");
    /* a cdev added while the rule is there gets its nodes at once */
    nr_present = 1;
    with_sub = false;
    cdev_init(&cd, &t_whole_fops);
    KEXPECT_EQ(cdev_add(&cd, dev, 8), 0);
    KEXPECT(node_there("/dev/lkpi-node0"));
    /* and removing the rule takes them away */
    lkpi_devnode_rule_remove(&t_rule);
    KEXPECT(!node_there("/dev/lkpi-node0"));
    KEXPECT(lkpi_devnode_rule_find("lkpi-nodes") == NULL);
    cdev_del(&cd);
    unregister_chrdev_region(dev, 8);
}

static int nb_calls[3];
static int nb_fn(struct notifier_block *nb, unsigned long action, void *data)
{
    (void)data;
    nb_calls[nb->priority]++;
    return action == 7 && nb->priority == 2 ? NOTIFY_STOP : NOTIFY_OK;
}

KTEST(lkpi_notifier_chains)
{
    static BLOCKING_NOTIFIER_HEAD(bh);
    static ATOMIC_NOTIFIER_HEAD(ah);
    struct notifier_block a = { nb_fn, NULL, 0 }, b = { nb_fn, NULL, 2 }, c = { nb_fn, NULL, 1 };
    KEXPECT_EQ(blocking_notifier_chain_register(&bh, &a), 0);
    KEXPECT_EQ(blocking_notifier_chain_register(&bh, &b), 0);
    KEXPECT_EQ(blocking_notifier_chain_register(&bh, &c), 0);
    KEXPECT(bh.head == &b && b.next == &c && c.next == &a);   /* highest priority first */
    KEXPECT_EQ(blocking_notifier_call_chain(&bh, 1, NULL), NOTIFY_OK);
    KEXPECT(nb_calls[0] == 1 && nb_calls[1] == 1 && nb_calls[2] == 1);
    KEXPECT_EQ(blocking_notifier_call_chain(&bh, 7, NULL), NOTIFY_STOP);    /* b stops it */
    KEXPECT(nb_calls[0] == 1 && nb_calls[1] == 1 && nb_calls[2] == 2);   /* c and a not reached */
    KEXPECT_EQ(blocking_notifier_chain_unregister(&bh, &b), 0);
    KEXPECT_EQ(blocking_notifier_chain_unregister(&bh, &b), -ENOENT);
    KEXPECT_EQ(blocking_notifier_call_chain(&bh, 7, NULL), NOTIFY_OK);
    KEXPECT(nb_calls[0] == 2 && nb_calls[1] == 2);
    blocking_notifier_chain_unregister(&bh, &a);
    blocking_notifier_chain_unregister(&bh, &c);
    KEXPECT_EQ(blocking_notifier_call_chain(&bh, 1, NULL), NOTIFY_DONE);
    KEXPECT_EQ(atomic_notifier_chain_register(&ah, &a), 0);
    KEXPECT_EQ(atomic_notifier_call_chain(&ah, 1, NULL), NOTIFY_OK);
    KEXPECT_EQ(atomic_notifier_chain_unregister(&ah, &a), 0);
    KEXPECT_EQ(notifier_to_errno(notifier_from_errno(-EINVAL)), -EINVAL);
    KEXPECT_EQ(notifier_to_errno(NOTIFY_OK), 0);
}
