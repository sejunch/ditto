/*
 * linux/mm.h: pages, for now.  The address-space side (vm_area_struct,
 * mmap, faults, get_user_pages) is step 3 and 4 of docs/nvidia.md.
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

static inline void get_page(struct page *p) { lkpi_os_page_get(p); }
static inline void put_page(struct page *p) { lkpi_os_page_put(p); }
static inline int page_count(const struct page *p) { return lkpi_os_page_count(p); }
static inline int page_ref_count(const struct page *p) { return lkpi_os_page_count(p); }
static inline int page_to_nid(const struct page *p) { (void)p; return 0; }
static inline unsigned long totalram_pages(void) { return (unsigned long)lkpi_os_total_pages(); }
static inline struct page *kmap_to_page(void *addr)
{ return lkpi_os_is_vmalloc_addr(addr) ? lkpi_os_vmalloc_to_page(addr) : virt_to_page(addr); }
#endif
