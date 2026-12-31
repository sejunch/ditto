/*
 * asm/page.h: pages and Ditto's direct map.  struct page is Ditto's own,
 * opaque here: page_address() and the rest go through the bridge.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_ASM_PAGE_H
#define _LKPI_ASM_PAGE_H
#include <linux/types.h>
#include <lkpi/os.h>

#define PAGE_SHIFT 12
#define PAGE_SIZE  (1UL << PAGE_SHIFT)
#define PAGE_MASK  (~(PAGE_SIZE - 1))
#define PAGE_ALIGN(addr) (((addr) + PAGE_SIZE - 1) & PAGE_MASK)
#define PAGE_ALIGN_DOWN(addr) ((addr) & PAGE_MASK)
#define PAGE_ALIGNED(addr) (((unsigned long)(addr) & (PAGE_SIZE - 1)) == 0)
#define offset_in_page(p) ((unsigned long)(p) & ~PAGE_MASK)
#define PFN_UP(x)   (((x) + PAGE_SIZE - 1) >> PAGE_SHIFT)
#define PFN_DOWN(x) ((x) >> PAGE_SHIFT)
#define PFN_PHYS(x) ((phys_addr_t)(x) << PAGE_SHIFT)
#define PHYS_PFN(x) ((unsigned long)((x) >> PAGE_SHIFT))
#define PAGE_OFFSET 0xffff800000000000UL    /* Ditto's DIRECT_MAP_BASE */

static inline phys_addr_t virt_to_phys(const volatile void *va) { return lkpi_os_virt_to_phys((const void *)va); }
static inline void *phys_to_virt(phys_addr_t pa) { return lkpi_os_phys_to_virt(pa); }
#define __pa(x) virt_to_phys((void *)(x))
#define __va(x) phys_to_virt((phys_addr_t)(x))
#define __pa_symbol(x) __pa(x)
static inline void *page_address(const struct page *p) { return lkpi_os_page_address(p); }
static inline phys_addr_t page_to_phys(const struct page *p) { return lkpi_os_page_to_phys(p); }
static inline unsigned long page_to_pfn(const struct page *p) { return (unsigned long)(lkpi_os_page_to_phys(p) >> PAGE_SHIFT); }
static inline struct page *pfn_to_page(unsigned long pfn) { return lkpi_os_phys_to_page((u64)pfn << PAGE_SHIFT); }
static inline struct page *phys_to_page(phys_addr_t pa) { return lkpi_os_phys_to_page(pa); }
static inline struct page *virt_to_page(const void *va) { return lkpi_os_phys_to_page(lkpi_os_virt_to_phys(va)); }
#define virt_to_pfn(va) (virt_to_phys(va) >> PAGE_SHIFT)
#define pfn_valid(pfn) (pfn_to_page(pfn) != NULL)
#define virt_addr_valid(va) ((unsigned long)(va) >= PAGE_OFFSET && (unsigned long)(va) < PAGE_OFFSET + 0x0000400000000000UL)

/* One page of the direct map or vmalloc space. */
static inline void clear_page(void *page) { __builtin_memset(page, 0, PAGE_SIZE); }
static inline void copy_page(void *to, void *from) { __builtin_memcpy(to, from, PAGE_SIZE); }

/* The order of the smallest power-of-two run of pages holding size bytes. */
static inline __attribute_const__ int get_order(unsigned long size)
{
    if (size <= PAGE_SIZE) return 0;
    return 64 - __builtin_clzl((size - 1) >> PAGE_SHIFT);
}
#endif
