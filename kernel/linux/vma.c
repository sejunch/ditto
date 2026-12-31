/*
 * vma.c: address spaces and device mappings for Linux drivers.
 *
 * struct mm_struct (linux/mm_types.h) is made by the bridge the first
 * time an address space is asked about (current->mm) and let go of when
 * the address space goes.
 *
 * A mapping of one of the linuxkpi's device files is a Ditto VMA marked
 * VM_DEVICE (kernel/mm/vm.c).  Its mmap makes a vm_area_struct from it,
 * calls the driver's mmap (which may fill it with remap_pfn_range() or
 * leave it to its fault method), puts it on the i_mmap list of the file's
 * address space and hands Ditto its callbacks.  From then on the two are
 * kept in step: a split or a fork copies it (vm_ops->open), munmap and
 * exit end it (vm_ops->close), and a fault calls vm_ops->fault.
 *
 * unmap_mapping_range() walks a file's i_mmap list and takes the frames
 * of every mapping of the range away; the next access faults into the
 * driver again, which may put them back or answer SIGBUS.  It may be
 * called with the driver's own locks held (its fault takes them under
 * Ditto's lock of the address space), so it takes only i_mmap_rwsem: a
 * VMA leaves the list (under the write lock) before it is freed.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/fs.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/string.h>
#include <lkpi/os.h>

/* ---- address spaces ---- */

struct mm_struct *lkpi_mm_new(void *os_mm)
{
    struct mm_struct *mm = kzalloc(sizeof *mm, GFP_ATOMIC);     /* any context: see the bridge */
    if (!mm) return NULL;
    init_rwsem(&mm->mmap_lock);
    atomic_set(&mm->mm_count, 1);       /* the address space's own */
    mm->lkpi_os = os_mm;
    return mm;
}

void lkpi_mm_gone(struct mm_struct *mm)
{
    WRITE_ONCE(mm->lkpi_os, NULL);
    lkpi_mmdrop(mm);
}

void lkpi_mmdrop(struct mm_struct *mm)
{
    if (atomic_dec_and_test(&mm->mm_count)) kfree(mm);
}

/* ---- mappings ---- */

static vm_flags_t info_flags(const struct lkpi_os_vma_info *i)
{
    vm_flags_t f = VM_MAYREAD | VM_MAYEXEC | VM_MAYWRITE;
    if (i->read) f |= VM_READ;
    if (i->write) f |= VM_WRITE;
    if (i->exec) f |= VM_EXEC;
    if (i->shared) f |= VM_SHARED | VM_MAYSHARE;
    return f;
}

static void link_mapping(struct vm_area_struct *vma, struct address_space *m)
{
    vma->lkpi_mapping = m;
    if (!m) return;
    i_mmap_lock_write(m);
    list_add_tail(&vma->lkpi_mapping_link, &m->i_mmap);
    i_mmap_unlock_write(m);
}

static void unlink_mapping(struct vm_area_struct *vma)
{
    struct address_space *m = vma->lkpi_mapping;
    if (!m) return;
    i_mmap_lock_write(m);
    list_del_init(&vma->lkpi_mapping_link);
    i_mmap_unlock_write(m);
    vma->lkpi_mapping = NULL;
}

/* What Ditto keeps of the driver's choices in vm_flags. */
static unsigned attach_flags(const struct vm_area_struct *vma)
{
    unsigned f = 0;
    if (!(vma->vm_flags & VM_WRITE)) f |= LKPI_OS_VMA_NOWRITE;
    if (!(vma->vm_flags & VM_MAYWRITE)) f |= LKPI_OS_VMA_NOMAYWRITE;
    if (vma->vm_flags & (VM_IO | VM_PFNMAP)) f |= LKPI_OS_VMA_IO;
    if (vma->vm_flags & VM_DONTCOPY) f |= LKPI_OS_VMA_DONTCOPY;
    return f;
}

int lkpi_chr_mmap(void *lfile, void *os_vma)
{
    struct file *file = lfile;
    if (!file->f_op->mmap) return -ENODEV;
    struct lkpi_os_vma_info i;
    lkpi_os_vma_info(os_vma, &i);
    struct vm_area_struct *vma = kzalloc(sizeof *vma, GFP_KERNEL);
    if (!vma) return -ENOMEM;
    vma->vm_start = i.start;
    vma->vm_end = i.end;
    vma->vm_pgoff = i.pgoff;
    vm_flags_init(vma, info_flags(&i));
    /* A shared mapping of a file opened read-only can never be written
     * (Linux's do_mmap). */
    if (i.shared && !(file->f_mode & FMODE_WRITE)) vm_flags_clear(vma, VM_MAYWRITE);
    vma->vm_page_prot = vm_get_page_prot(vma->vm_flags);
    vma->vm_mm = lkpi_os_mm_of(i.os_mm);
    vma->vm_file = file;
    vma->lkpi_os = os_vma;
    INIT_LIST_HEAD(&vma->lkpi_mapping_link);
    int r = file->f_op->mmap(file, vma);
    if (r) {
        kfree(vma);
        return r;               /* Ditto takes away what it put in */
    }
    link_mapping(vma, vma->vm_file ? vma->vm_file->f_mapping : NULL);
    lkpi_os_vma_attach(os_vma, vma, attach_flags(vma));
    return 0;
}

int lkpi_vma_fault(void *lvma, uint64_t addr, bool write)
{
    struct vm_area_struct *vma = lvma;
    if (!vma->vm_ops || !vma->vm_ops->fault) return -EIO;      /* Linux: SIGBUS */
    struct vm_fault vmf = {
        .vma = vma,
        .gfp_mask = GFP_KERNEL,
        .address = (unsigned long)addr & PAGE_MASK,
        .real_address = (unsigned long)addr,
        .pgoff = vma->vm_pgoff + (((unsigned long)addr - vma->vm_start) >> PAGE_SHIFT),
        .flags = FAULT_FLAG_USER | (write ? FAULT_FLAG_WRITE : 0),
    };
    vm_fault_t r = vma->vm_ops->fault(&vmf);
    if (r & VM_FAULT_OOM) return -ENOMEM;
    if (r & VM_FAULT_SIGSEGV) return -EFAULT;
    if (r & VM_FAULT_ERROR) return -EIO;
    if (!(r & VM_FAULT_NOPAGE) && vmf.page) {
        /* The fault's answer is a page with a reference it gives up; the
         * mapping takes one of its own. */
        int e = lkpi_os_vma_insert(vma->lkpi_os, vmf.address, vmf.page, 0, pgprot_val(vma->vm_page_prot));
        put_page(vmf.page);
        if (e == -ENOMEM) return -ENOMEM;
        if (e && e != -EBUSY) return -EIO;
    }
    return 0;
}

int lkpi_vma_open(void *lvma_from, void *os_vma_new, void **lvma_new)
{
    struct vm_area_struct *from = lvma_from;
    struct vm_area_struct *n = kmalloc(sizeof *n, GFP_KERNEL);
    if (!n) return -ENOMEM;
    memcpy(n, from, sizeof *n);         /* vm_flags is const: no assignment */
    struct lkpi_os_vma_info i;
    lkpi_os_vma_info(os_vma_new, &i);
    n->vm_start = i.start;
    n->vm_end = i.end;
    n->vm_pgoff = i.pgoff;
    n->vm_mm = lkpi_os_mm_of(i.os_mm);
    n->lkpi_os = os_vma_new;
    INIT_LIST_HEAD(&n->lkpi_mapping_link);
    /* A split leaves the lower part in from: its end moved. */
    lkpi_os_vma_info(from->lkpi_os, &i);
    from->vm_start = i.start;
    from->vm_end = i.end;
    from->vm_pgoff = i.pgoff;
    link_mapping(n, from->lkpi_mapping);
    if (n->vm_ops && n->vm_ops->open) n->vm_ops->open(n);
    *lvma_new = n;
    return 0;
}

/* Off the i_mmap list first, as Linux unlinks it before vm_ops->close:
 * its frames are gone already, and no revoke reaches it from now on. */
void lkpi_vma_close(void *lvma)
{
    struct vm_area_struct *vma = lvma;
    unlink_mapping(vma);
    if (vma->vm_ops && vma->vm_ops->close) vma->vm_ops->close(vma);
    kfree(vma);
}

int lkpi_vm_insert(struct vm_area_struct *vma, unsigned long addr, struct page *page, unsigned long pfn,
                   pgprot_t prot)
{
    if (vma->lkpi_view || !vma->lkpi_os) return -EINVAL;
    return lkpi_os_vma_insert(vma->lkpi_os, addr, page, (u64)pfn << PAGE_SHIFT, pgprot_val(prot));
}

int lkpi_remap_pfn_range(struct vm_area_struct *vma, unsigned long addr, unsigned long pfn,
                         unsigned long size, pgprot_t prot)
{
    if (vma->lkpi_view || !vma->lkpi_os) return -EINVAL;
    if ((addr | size) & ~PAGE_MASK || addr < vma->vm_start || addr + size > vma->vm_end || addr + size < addr)
        return -EINVAL;
    vm_flags_set(vma, VM_IO | VM_PFNMAP | VM_DONTEXPAND | VM_DONTDUMP);
    for (unsigned long o = 0; o < size; o += PAGE_SIZE) {
        int r = lkpi_os_vma_insert(vma->lkpi_os, addr + o, NULL, (u64)(pfn + (o >> PAGE_SHIFT)) << PAGE_SHIFT,
                                   pgprot_val(prot));
        if (r) {
            lkpi_os_vma_zap(vma->lkpi_os, addr, addr + o);
            return r == -EBUSY ? -EINVAL : r;
        }
    }
    return 0;
}

void lkpi_zap_vma_ptes(struct vm_area_struct *vma, unsigned long addr, unsigned long size)
{
    if (vma->lkpi_view || !vma->lkpi_os || addr < vma->vm_start || addr + size > vma->vm_end) return;
    lkpi_os_vma_zap(vma->lkpi_os, addr, addr + size);
}

void lkpi_unmap_mapping_pages(struct address_space *mapping, unsigned long start, unsigned long nr, bool even_cows)
{
    (void)even_cows;                    /* device mappings are shared: there are no private copies */
    unsigned long first = start, last = start + nr - 1;
    if (nr == 0 || last < first) last = ULONG_MAX;
    i_mmap_lock_read(mapping);
    struct vm_area_struct *vma;
    list_for_each_entry(vma, &mapping->i_mmap, lkpi_mapping_link) {
        unsigned long vfirst = vma->vm_pgoff, vlast = vfirst + vma_pages(vma) - 1;
        if (vlast < first || vfirst > last) continue;
        unsigned long zf = max(first, vfirst), zl = min(last, vlast);
        lkpi_os_vma_zap(vma->lkpi_os, vma->vm_start + ((zf - vfirst) << PAGE_SHIFT),
                        vma->vm_start + ((zl - vfirst + 1) << PAGE_SHIFT));
    }
    i_mmap_unlock_read(mapping);
}

struct vm_area_struct *lkpi_find_vma(struct mm_struct *mm, unsigned long addr)
{
    if (!mm || !mm->lkpi_os) return NULL;
    struct lkpi_os_vma_info i;
    void *lvma = NULL;
    void *os_vma = lkpi_os_vma_find(mm->lkpi_os, addr, &i, &lvma);
    if (!os_vma) return NULL;
    if (lvma) return lvma;              /* a device mapping: the real one */
    /* Any other: described, until the next find_vma() on this mm. */
    struct vm_area_struct *v = &mm->lkpi_view;
    memset(v, 0, sizeof *v);
    v->vm_start = i.start;
    v->vm_end = i.end;
    v->vm_pgoff = i.pgoff;
    v->vm_mm = mm;
    vm_flags_init(v, info_flags(&i));
    v->vm_page_prot = vm_get_page_prot(v->vm_flags);
    v->lkpi_os = os_vma;
    v->lkpi_view = true;
    INIT_LIST_HEAD(&v->lkpi_mapping_link);
    return v;
}
