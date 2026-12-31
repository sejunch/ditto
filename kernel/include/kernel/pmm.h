/*
 * pmm.h: physical page allocator (buddy system over decks).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_PMM_H
#define KERNEL_PMM_H

#include <kernel/deck.h>
#include <kernel/types.h>

#define MAX_ORDER 10            /* largest block: 2^10 pages = 4 MiB */

enum {
    PG_RESERVED = 1 << 0,       /* never handed out (kernel, firmware, holes) */
    PG_FREE     = 1 << 1,       /* head of a free buddy block */
    PG_SLAB     = 1 << 2,       /* owned by the slab allocator */
    PG_USER     = 1 << 3,       /* mapped into some user address space */
    PG_PAGETABLE = 1 << 4,
};

struct page {
    struct deck_node node;      /* free list, slab list, or LRU */
    uint32_t flags;
    uint8_t order;              /* block order while PG_FREE or allocated as a block */
    uint8_t zone;
    uint16_t slab_inuse;        /* objects in use (PG_SLAB) */
    int32_t refcount;           /* mappings + kernel references */
    uint32_t pins;              /* of the references, pins (page_pin) */
    void *owner;                /* slab cache (PG_SLAB) */
    void *freelist;             /* slab free objects (PG_SLAB) */
};

/* Allocation flags. */
#define GFP_KERNEL 0
#define GFP_ZERO   (1u << 0)    /* clear the memory */
#define GFP_DMA32  (1u << 1)    /* below 4 GiB (32-bit DMA devices) */

/* Early boot: reserve ranges and hand out pages before the buddy
 * allocator exists.  Only valid until pmm_init(). */
void pmm_early_init(void);
paddr_t early_alloc_page(void);         /* zeroed */
paddr_t early_alloc(uint64_t size, uint64_t align);
paddr_t pmm_max_phys(void);             /* end of the highest RAM range */

void pmm_init(void);

struct page *alloc_pages(unsigned order, unsigned gfp);
/* A block that lies wholly below the physical address limit (a device's
 * DMA mask + 1), or NULL. */
struct page *alloc_pages_below(unsigned order, unsigned gfp, paddr_t limit);
void free_pages(struct page *p, unsigned order);
paddr_t alloc_page_phys(unsigned gfp);  /* 0 on failure */
void free_page_phys(paddr_t pa);

struct page *phys_to_page(paddr_t pa);
paddr_t page_to_phys(const struct page *p);
void *page_address(const struct page *p);

/* Reference counting for pages shared between address spaces. */
void page_get(struct page *p);
void page_put(struct page *p);   /* frees at zero */
/* A pin is a reference that also says the page must stay the one the
 * mapping holds (DMA into a user buffer): fork gives the child a copy of
 * a pinned private page at once instead of sharing it copy-on-write. */
void page_pin(struct page *p);
void page_unpin(struct page *p);  /* page_put too */
static inline bool page_pinned(const struct page *p) { return __atomic_load_n(&p->pins, __ATOMIC_ACQUIRE) != 0; }

struct pmm_stats {
    uint64_t total_pages, free_pages, reserved_pages;
    uint64_t free_by_order[MAX_ORDER + 1];
};
void pmm_get_stats(struct pmm_stats *s);
void pmm_dump(void);

#endif
