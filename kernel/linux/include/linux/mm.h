/*
 * linux/mm.h: pages, their references and user pages (get_user_pages,
 * pin_user_pages).  The address-space side (vm_area_struct, mmap,
 * faults) is step 4 of docs/nvidia.md.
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
static inline unsigned long totalram_pages(void) { return (unsigned long)lkpi_os_total_pages(); }
static inline unsigned long get_num_physpages(void) { return totalram_pages(); }
static inline struct page *kmap_to_page(void *addr)
{ return lkpi_os_is_vmalloc_addr(addr) ? lkpi_os_vmalloc_to_page(addr) : virt_to_page(addr); }

/* get_user_pages() and pin_user_pages() (mem.c).  A pin keeps the page
 * the mapping's: it is never freed while pinned, and fork gives the child
 * a copy instead of sharing it copy-on-write.  Device memory (no struct
 * page) and unmapped or forbidden ranges are refused with -EFAULT.  The
 * mm_struct of the _remote forms is step 4's (current->mm is NULL until
 * then); the others use the current task's address space. */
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
#endif
