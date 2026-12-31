/*
 * linux/mm.h: pages, their references and user pages (get_user_pages,
 * pin_user_pages), and mappings: vm_area_struct, the mmap of a device
 * file, its faults, and taking its frames away again (kernel/linux/vma.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MM_H
#define _LKPI_LINUX_MM_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/gfp.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/mm_types.h>
#include <linux/mmzone.h>
#include <linux/overflow.h>
#include <asm/page.h>
#include <linux/mmap_lock.h>

static inline void get_page(struct page *p) { lkpi_os_page_get(p); }
static inline void put_page(struct page *p) { lkpi_os_page_put(p); }
static inline int page_count(const struct page *p) { return lkpi_os_page_count(p); }
static inline int page_ref_count(const struct page *p) { return lkpi_os_page_count(p); }
static inline int page_to_nid(const struct page *p) { (void)p; return 0; }
/* Ditto has no compound pages: every page is its own head, of order 0.
 * page_zonenum: DMA32 below 4 GiB, Normal above (linux/mmzone.h). */
static inline struct page *compound_head(struct page *p) { return p; }
static inline unsigned int compound_order(struct page *p) { (void)p; return 0; }
static inline bool PageCompound(const struct page *p) { (void)p; return false; }
static inline int page_zonenum(const struct page *p) { return lkpi_os_page_to_phys(p) < (1ULL << 32) ? 0 : 1; }
static inline unsigned long totalram_pages(void) { return (unsigned long)lkpi_os_total_pages(); }
static inline unsigned long get_num_physpages(void) { return totalram_pages(); }
static inline struct page *kmap_to_page(void *addr)
{ return lkpi_os_is_vmalloc_addr(addr) ? lkpi_os_vmalloc_to_page(addr) : virt_to_page(addr); }

/* get_user_pages() and pin_user_pages() (mem.c).  A pin keeps the page
 * the mapping's: it is never freed while pinned, and fork gives the child
 * a copy instead of sharing it copy-on-write.  Device memory (no struct
 * page, or a VM_IO mapping) and unmapped or forbidden ranges are refused
 * with -EFAULT.  The _remote forms take an mm_struct (current->mm or one
 * kept with mmget); the others use the current task's address space. */
#define FOLL_WRITE    0x01
#define FOLL_GET      0x04
#define FOLL_DUMP     0x08
#define FOLL_FORCE    0x10
#define FOLL_NOWAIT   0x20
#define FOLL_NOFAULT  0x80
#define FOLL_HWPOISON 0x100
#define FOLL_ANON     0x200
#define FOLL_LONGTERM 0x400
#define FOLL_SPLIT_PMD 0x800
#define FOLL_PCI_P2PDMA 0x1000
#define FOLL_INTERRUPTIBLE 0x2000
#define FOLL_HONOR_NUMA_FAULT 0x4000
#define FOLL_PIN      0x8000
long lkpi_get_user_pages(struct mm_struct *mm, bool remote, unsigned long start, unsigned long nr_pages,
                         unsigned int gup_flags, struct page **pages, bool pin);
static inline long get_user_pages(unsigned long start, unsigned long nr_pages, unsigned int gup_flags, struct page **pages)
{ return lkpi_get_user_pages(NULL, false, start, nr_pages, gup_flags, pages, false); }
static inline int get_user_pages_fast(unsigned long start, int nr_pages, unsigned int gup_flags, struct page **pages)
{ return (int)lkpi_get_user_pages(NULL, false, start, (unsigned long)nr_pages, gup_flags, pages, false); }
static inline long get_user_pages_unlocked(unsigned long start, unsigned long nr_pages, struct page **pages, unsigned int gup_flags)
{ return lkpi_get_user_pages(NULL, false, start, nr_pages, gup_flags, pages, false); }
static inline long get_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long nr_pages,
                                         unsigned int gup_flags, struct page **pages, int *locked)
{ (void)locked; return lkpi_get_user_pages(mm, true, start, nr_pages, gup_flags, pages, false); }
static inline long pin_user_pages(unsigned long start, unsigned long nr_pages, unsigned int gup_flags, struct page **pages)
{ return lkpi_get_user_pages(NULL, false, start, nr_pages, gup_flags, pages, true); }
static inline int pin_user_pages_fast(unsigned long start, int nr_pages, unsigned int gup_flags, struct page **pages)
{ return (int)lkpi_get_user_pages(NULL, false, start, (unsigned long)nr_pages, gup_flags, pages, true); }
static inline long pin_user_pages_unlocked(unsigned long start, unsigned long nr_pages, struct page **pages, unsigned int gup_flags)
{ return lkpi_get_user_pages(NULL, false, start, nr_pages, gup_flags, pages, true); }
static inline long pin_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long nr_pages,
                                         unsigned int gup_flags, struct page **pages, int *locked)
{ (void)locked; return lkpi_get_user_pages(mm, true, start, nr_pages, gup_flags, pages, true); }
static inline void unpin_user_page(struct page *page) { lkpi_os_unpin_page(page); }
static inline void unpin_user_pages(struct page **pages, unsigned long npages)
{ for (unsigned long i = 0; i < npages; i++) lkpi_os_unpin_page(pages[i]); }
/* Pages are never written back to a file behind the driver's back, so
 * there is no dirty state to keep. */
static inline void unpin_user_pages_dirty_lock(struct page **pages, unsigned long npages, bool make_dirty)
{ (void)make_dirty; unpin_user_pages(pages, npages); }
static inline bool set_page_dirty(struct page *page) { (void)page; return true; }
static inline bool set_page_dirty_lock(struct page *page) { (void)page; return true; }
static inline void SetPageDirty(struct page *page) { (void)page; }
static inline struct page *nth_page(struct page *page, unsigned long n) { return pfn_to_page(page_to_pfn(page) + n); }
static inline void *page_to_virt(const struct page *page) { return page_address(page); }

/* ---- mappings (kernel/linux/vma.c) ---- */

#define VM_NONE         0x00000000UL
#define VM_READ         0x00000001UL
#define VM_WRITE        0x00000002UL
#define VM_EXEC         0x00000004UL
#define VM_SHARED       0x00000008UL
#define VM_MAYREAD      0x00000010UL
#define VM_MAYWRITE     0x00000020UL
#define VM_MAYEXEC      0x00000040UL
#define VM_MAYSHARE     0x00000080UL
#define VM_GROWSDOWN    0x00000100UL
#define VM_PFNMAP       0x00000400UL
#define VM_LOCKED       0x00002000UL
#define VM_IO           0x00004000UL
#define VM_SEQ_READ     0x00008000UL
#define VM_RAND_READ    0x00010000UL
#define VM_DONTCOPY     0x00020000UL
#define VM_DONTEXPAND   0x00040000UL
#define VM_LOCKONFAULT  0x00080000UL
#define VM_ACCOUNT      0x00100000UL
#define VM_NORESERVE    0x00200000UL
#define VM_HUGETLB      0x00400000UL
#define VM_SYNC         0x00800000UL
#define VM_WIPEONFORK   0x02000000UL
#define VM_DONTDUMP     0x04000000UL
#define VM_MIXEDMAP     0x10000000UL
#define VM_HUGEPAGE     0x20000000UL
#define VM_NOHUGEPAGE   0x40000000UL
#define VM_STACK        VM_GROWSDOWN
#define VM_ACCESS_FLAGS (VM_READ | VM_WRITE | VM_EXEC)

static inline void vm_flags_init(struct vm_area_struct *vma, vm_flags_t flags) { vma->__vm_flags = flags; }
static inline void vm_flags_reset(struct vm_area_struct *vma, vm_flags_t flags) { vma->__vm_flags = flags; }
static inline void vm_flags_set(struct vm_area_struct *vma, vm_flags_t flags) { vma->__vm_flags |= flags; }
static inline void vm_flags_clear(struct vm_area_struct *vma, vm_flags_t flags) { vma->__vm_flags &= ~flags; }
static inline void vm_flags_mod(struct vm_area_struct *vma, vm_flags_t set, vm_flags_t clear)
{ vma->__vm_flags = (vma->__vm_flags | set) & ~clear; }
static inline unsigned long vma_pages(const struct vm_area_struct *vma) { return (vma->vm_end - vma->vm_start) >> PAGE_SHIFT; }
static inline bool vma_is_anonymous(const struct vm_area_struct *vma) { return !vma->vm_ops && !vma->vm_file; }

#define VM_FAULT_OOM            ((vm_fault_t)0x000001)
#define VM_FAULT_SIGBUS         ((vm_fault_t)0x000002)
#define VM_FAULT_MAJOR          ((vm_fault_t)0x000004)
#define VM_FAULT_HWPOISON       ((vm_fault_t)0x000010)
#define VM_FAULT_HWPOISON_LARGE ((vm_fault_t)0x000020)
#define VM_FAULT_SIGSEGV        ((vm_fault_t)0x000040)
#define VM_FAULT_NOPAGE         ((vm_fault_t)0x000100)
#define VM_FAULT_LOCKED         ((vm_fault_t)0x000200)
#define VM_FAULT_RETRY          ((vm_fault_t)0x000400)
#define VM_FAULT_FALLBACK       ((vm_fault_t)0x000800)
#define VM_FAULT_DONE_COW       ((vm_fault_t)0x001000)
#define VM_FAULT_NEEDDSYNC      ((vm_fault_t)0x002000)
#define VM_FAULT_COMPLETED      ((vm_fault_t)0x004000)
#define VM_FAULT_ERROR (VM_FAULT_OOM | VM_FAULT_SIGBUS | VM_FAULT_SIGSEGV | VM_FAULT_HWPOISON | \
                        VM_FAULT_HWPOISON_LARGE | VM_FAULT_FALLBACK)

enum fault_flag {
    FAULT_FLAG_WRITE = 1 << 0,
    FAULT_FLAG_MKWRITE = 1 << 1,
    FAULT_FLAG_ALLOW_RETRY = 1 << 2,
    FAULT_FLAG_RETRY_NOWAIT = 1 << 3,
    FAULT_FLAG_KILLABLE = 1 << 4,
    FAULT_FLAG_TRIED = 1 << 5,
    FAULT_FLAG_USER = 1 << 6,
    FAULT_FLAG_REMOTE = 1 << 7,
    FAULT_FLAG_INSTRUCTION = 1 << 8,
    FAULT_FLAG_INTERRUPTIBLE = 1 << 9,
};

struct vm_fault {
    struct vm_area_struct *vma;
    gfp_t gfp_mask;
    pgoff_t pgoff;                      /* of the page, in the file */
    unsigned long address;              /* page aligned */
    unsigned long real_address;
    enum fault_flag flags;
    struct page *page;                  /* the fault's answer, if it gives a page */
};

/* Called with Ditto's lock of the address space held (open and close
 * too).  fault may install any page of the VMA (vmf_insert_pfn and the
 * like) and answer VM_FAULT_NOPAGE, or give a page in vmf->page (with a
 * reference, which it gives up) and answer 0.  may_split, mremap,
 * huge_fault, page_mkwrite, pfn_mkwrite, access and name are not called:
 * device mappings do not move or grow, and their frames are mapped
 * writable when the mapping is. */
struct vm_operations_struct {
    void (*open)(struct vm_area_struct *area);
    void (*close)(struct vm_area_struct *area);
    int (*may_split)(struct vm_area_struct *area, unsigned long addr);
    int (*mremap)(struct vm_area_struct *area);
    vm_fault_t (*fault)(struct vm_fault *vmf);
    vm_fault_t (*huge_fault)(struct vm_fault *vmf, unsigned int order);
    vm_fault_t (*page_mkwrite)(struct vm_fault *vmf);
    vm_fault_t (*pfn_mkwrite)(struct vm_fault *vmf);
    int (*access)(struct vm_area_struct *vma, unsigned long addr, void *buf, int len, int write);
    const char *(*name)(struct vm_area_struct *vma);
};

/* The protection of a mapping with these flags: user, read-only unless
 * shared and writable (private mappings are copy-on-write), NX unless
 * executable; write-back. */
static inline pgprot_t vm_get_page_prot(vm_flags_t flags)
{
    unsigned long p = _PAGE_PRESENT | _PAGE_USER | _PAGE_ACCESSED;
    if (!(flags & (VM_READ | VM_WRITE | VM_EXEC))) return PAGE_NONE;
    if ((flags & VM_WRITE) && (flags & VM_SHARED)) p |= _PAGE_RW;
    if (!(flags & VM_EXEC)) p |= _PAGE_NX;
    return __pgprot(p);
}

/* Frames into a device mapping.  remap_pfn_range() fills a range at once
 * (from the driver's mmap); the vmf_insert_* and vm_insert_page() put one
 * frame in (from its fault, or mmap), a page with a reference the mapping
 * keeps.  prot's cache bits (pgprot_writecombine, pgprot_noncached) and
 * _PAGE_RW count; the rest comes from the mapping. */
int lkpi_remap_pfn_range(struct vm_area_struct *vma, unsigned long addr, unsigned long pfn,
                         unsigned long size, pgprot_t prot);
int lkpi_vm_insert(struct vm_area_struct *vma, unsigned long addr, struct page *page, unsigned long pfn,
                   pgprot_t prot);
static inline int remap_pfn_range(struct vm_area_struct *vma, unsigned long addr, unsigned long pfn,
                                  unsigned long size, pgprot_t prot)
{ return lkpi_remap_pfn_range(vma, addr, pfn, size, prot); }
static inline int io_remap_pfn_range(struct vm_area_struct *vma, unsigned long addr, unsigned long pfn,
                                     unsigned long size, pgprot_t prot)
{ return lkpi_remap_pfn_range(vma, addr, pfn, size, prot); }
static inline vm_fault_t lkpi_vmf_errno(int r)
{
    if (r == -ENOMEM) return VM_FAULT_OOM;
    if (r < 0 && r != -EBUSY) return VM_FAULT_SIGBUS;
    return VM_FAULT_NOPAGE;             /* there now, or already (another fault was first) */
}
static inline vm_fault_t vmf_insert_pfn_prot(struct vm_area_struct *vma, unsigned long addr, unsigned long pfn,
                                             pgprot_t prot)
{ return lkpi_vmf_errno(lkpi_vm_insert(vma, addr, NULL, pfn, prot)); }
static inline vm_fault_t vmf_insert_pfn(struct vm_area_struct *vma, unsigned long addr, unsigned long pfn)
{ return vmf_insert_pfn_prot(vma, addr, pfn, vma->vm_page_prot); }
static inline int vm_insert_page(struct vm_area_struct *vma, unsigned long addr, struct page *page)
{
    vm_flags_set(vma, VM_MIXEDMAP);
    return lkpi_vm_insert(vma, addr, page, 0, vma->vm_page_prot);
}
static inline vm_fault_t vmf_insert_page(struct vm_area_struct *vma, unsigned long addr, struct page *page)
{ return lkpi_vmf_errno(vm_insert_page(vma, addr, page)); }
static inline int vm_map_pages(struct vm_area_struct *vma, struct page **pages, unsigned long num)
{
    unsigned long n = vma_pages(vma) - vma->vm_pgoff;
    if (vma->vm_pgoff > vma_pages(vma) || num < vma->vm_pgoff + n) return -ENXIO;
    for (unsigned long i = 0; i < n; i++) {
        int r = vm_insert_page(vma, vma->vm_start + i * PAGE_SIZE, pages[vma->vm_pgoff + i]);
        if (r) return r;
    }
    return 0;
}
/* Take the frames of [addr, addr + size) out of a device mapping. */
void lkpi_zap_vma_ptes(struct vm_area_struct *vma, unsigned long addr, unsigned long size);
static inline void zap_vma_ptes(struct vm_area_struct *vma, unsigned long addr, unsigned long size)
{ lkpi_zap_vma_ptes(vma, addr, size); }

/* The first mapping that ends past addr (Linux's find_vma), and the like. */
struct vm_area_struct *lkpi_find_vma(struct mm_struct *mm, unsigned long addr);
static inline struct vm_area_struct *find_vma(struct mm_struct *mm, unsigned long addr) { return lkpi_find_vma(mm, addr); }
static inline struct vm_area_struct *find_vma_intersection(struct mm_struct *mm, unsigned long start, unsigned long end)
{
    struct vm_area_struct *v = lkpi_find_vma(mm, start);
    return v && end > v->vm_start ? v : NULL;
}
static inline struct vm_area_struct *vma_lookup(struct mm_struct *mm, unsigned long addr)
{ return find_vma_intersection(mm, addr, addr + 1); }

#endif
