/*
 * linux/gfp.h: allocation flags and the page allocator.
 *
 * Ditto's allocators never sleep to reclaim memory and work in any
 * context, so the flags that say how hard to try or whether sleeping is
 * allowed change nothing; __GFP_ZERO zeroes and GFP_DMA/GFP_DMA32 take
 * memory below 4 GiB.  There is one memory node (0).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_GFP_H
#define _LKPI_LINUX_GFP_H
#include <linux/types.h>
#include <linux/mmzone.h>
#include <lkpi/os.h>

#define __GFP_DMA           0x01u
#define __GFP_HIGHMEM       0x02u
#define __GFP_DMA32         0x04u
#define __GFP_MOVABLE       0x08u
#define __GFP_RECLAIMABLE   0x10u
#define __GFP_HIGH          0x20u
#define __GFP_IO            0x40u
#define __GFP_FS            0x80u
#define __GFP_ZERO          0x100u
#define __GFP_DIRECT_RECLAIM 0x400u
#define __GFP_KSWAPD_RECLAIM 0x800u
#define __GFP_WRITE         0x1000u
#define __GFP_NOWARN        0x2000u
#define __GFP_RETRY_MAYFAIL 0x4000u
#define __GFP_NOFAIL        0x8000u
#define __GFP_NORETRY       0x10000u
#define __GFP_MEMALLOC      0x20000u
#define __GFP_COMP          0x40000u
#define __GFP_NOMEMALLOC    0x80000u
#define __GFP_HARDWALL      0x100000u
#define __GFP_THISNODE      0x200000u
#define __GFP_ACCOUNT       0x400000u
#define __GFP_ZEROTAGS      0x800000u
#define __GFP_RECLAIM       (__GFP_DIRECT_RECLAIM | __GFP_KSWAPD_RECLAIM)
#define __GFP_ATOMIC        0u

#define GFP_ATOMIC          (__GFP_HIGH | __GFP_KSWAPD_RECLAIM)
#define GFP_KERNEL          (__GFP_RECLAIM | __GFP_IO | __GFP_FS)
#define GFP_KERNEL_ACCOUNT  (GFP_KERNEL | __GFP_ACCOUNT)
#define GFP_NOWAIT          (__GFP_KSWAPD_RECLAIM)
#define GFP_NOIO            (__GFP_RECLAIM)
#define GFP_NOFS            (__GFP_RECLAIM | __GFP_IO)
#define GFP_USER            (__GFP_RECLAIM | __GFP_IO | __GFP_FS | __GFP_HARDWALL)
#define GFP_DMA             __GFP_DMA
#define GFP_DMA32           __GFP_DMA32
#define GFP_HIGHUSER        (GFP_USER | __GFP_HIGHMEM)
#define GFP_HIGHUSER_MOVABLE (GFP_HIGHUSER | __GFP_MOVABLE)
#define GFP_TRANSHUGE_LIGHT (GFP_HIGHUSER_MOVABLE | __GFP_COMP | __GFP_NOMEMALLOC | __GFP_NOWARN)
#define GFP_TRANSHUGE       (GFP_TRANSHUGE_LIGHT | __GFP_DIRECT_RECLAIM)

static inline unsigned lkpi_gfp_to_os(gfp_t gfp)
{
    return ((gfp & __GFP_ZERO) ? LKPI_OS_ZERO : 0) | ((gfp & (__GFP_DMA | __GFP_DMA32)) ? LKPI_OS_DMA32 : 0);
}
static inline bool gfpflags_allow_blocking(gfp_t gfp) { return (gfp & __GFP_DIRECT_RECLAIM) != 0; }

struct page *lkpi_alloc_pages(gfp_t gfp, unsigned int order);
static inline struct page *alloc_pages(gfp_t gfp, unsigned int order) { return lkpi_alloc_pages(gfp, order); }
static inline struct page *alloc_page(gfp_t gfp) { return lkpi_alloc_pages(gfp, 0); }
static inline struct page *alloc_pages_node(int nid, gfp_t gfp, unsigned int order) { (void)nid; return lkpi_alloc_pages(gfp, order); }
static inline struct page *__alloc_pages_node(int nid, gfp_t gfp, unsigned int order) { (void)nid; return lkpi_alloc_pages(gfp, order); }
static inline void __free_pages(struct page *p, unsigned int order) { if (p) lkpi_os_free_pages(p, order); }
static inline void __free_page(struct page *p) { __free_pages(p, 0); }
unsigned long lkpi_get_free_pages(gfp_t gfp, unsigned int order);
void lkpi_free_pages(unsigned long addr, unsigned int order);
static inline unsigned long __get_free_pages(gfp_t gfp, unsigned int order) { return lkpi_get_free_pages(gfp, order); }
static inline unsigned long __get_free_page(gfp_t gfp) { return lkpi_get_free_pages(gfp, 0); }
static inline unsigned long get_zeroed_page(gfp_t gfp) { return lkpi_get_free_pages(gfp | __GFP_ZERO, 0); }
static inline void free_pages(unsigned long addr, unsigned int order) { lkpi_free_pages(addr, order); }
static inline void free_page(unsigned long addr) { lkpi_free_pages(addr, 0); }
void *lkpi_alloc_pages_exact(size_t size, gfp_t gfp);
void lkpi_free_pages_exact(void *virt, size_t size);
static inline void *alloc_pages_exact(size_t size, gfp_t gfp) { return lkpi_alloc_pages_exact(size, gfp); }
static inline void free_pages_exact(void *virt, size_t size) { lkpi_free_pages_exact(virt, size); }
#endif
