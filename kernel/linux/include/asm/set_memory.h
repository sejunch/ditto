/*
 * asm/set_memory.h: the cache mode of the kernel's direct map.  The
 * memory keeps its contents; its mapping in the direct map becomes
 * uncached, write-combining or write-back again (Ditto splits the 1 GiB
 * and 2 MiB pages it maps RAM with as needed), every CPU forgets the old
 * entry, and for UC and WC the old cache lines are flushed.  Map the
 * memory elsewhere with the same mode (vmap, user mappings): two modes
 * for one page are undefined on x86.  numpages counts 4 KiB pages.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_ASM_SET_MEMORY_H
#define _LKPI_ASM_SET_MEMORY_H
#include <linux/types.h>
#include <linux/errno.h>
#include <asm/page.h>
#include <lkpi/os.h>

static inline int lkpi_set_memory(unsigned long addr, int numpages, int cache)
{
    void *va = (void *)addr;
    if (numpages <= 0) return numpages ? -EINVAL : 0;
    return lkpi_os_set_cache(&va, 1, (size_t)numpages, cache);
}
static inline int set_memory_uc(unsigned long addr, int numpages) { return lkpi_set_memory(addr, numpages, LKPI_OS_UC); }
static inline int set_memory_wc(unsigned long addr, int numpages) { return lkpi_set_memory(addr, numpages, LKPI_OS_WC); }
static inline int set_memory_wb(unsigned long addr, int numpages) { return lkpi_set_memory(addr, numpages, LKPI_OS_WB); }
static inline int set_pages_uc(struct page *page, int numpages) { return set_memory_uc((unsigned long)page_address(page), numpages); }
static inline int set_pages_wc(struct page *page, int numpages) { return set_memory_wc((unsigned long)page_address(page), numpages); }
static inline int set_pages_wb(struct page *page, int numpages) { return set_memory_wb((unsigned long)page_address(page), numpages); }
/* Pages anywhere: one TLB flush for all of them. */
int lkpi_set_pages_array(struct page **pages, int n, int cache);
static inline int set_pages_array_uc(struct page **pages, int n) { return lkpi_set_pages_array(pages, n, LKPI_OS_UC); }
static inline int set_pages_array_wc(struct page **pages, int n) { return lkpi_set_pages_array(pages, n, LKPI_OS_WC); }
static inline int set_pages_array_wb(struct page **pages, int n) { return lkpi_set_pages_array(pages, n, LKPI_OS_WB); }
/* No memory encryption: nothing to change. */
static inline int set_memory_encrypted(unsigned long addr, int numpages) { (void)addr; (void)numpages; return 0; }
static inline int set_memory_decrypted(unsigned long addr, int numpages) { (void)addr; (void)numpages; return 0; }
#endif
