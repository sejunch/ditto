/*
 * paging.h: x86-64 4-level page tables.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ARCH_PAGING_H
#define ARCH_PAGING_H

#include <kernel/types.h>

typedef uint64_t pte_t;

#define PTE_P     (1ULL << 0)   /* present */
#define PTE_W     (1ULL << 1)   /* writable */
#define PTE_U     (1ULL << 2)   /* user accessible */
#define PTE_PWT   (1ULL << 3)
#define PTE_PCD   (1ULL << 4)   /* cache disable */
#define PTE_A     (1ULL << 5)   /* accessed */
#define PTE_D     (1ULL << 6)   /* dirty */
#define PTE_PS    (1ULL << 7)   /* large page (in PDPT/PD entries) */
#define PTE_PAT   (1ULL << 7)   /* PAT bit (in 4 KiB PTEs) */
#define PTE_G     (1ULL << 8)   /* global */
/* Software bits, ignored by the MMU. */
#define PTE_COW   (1ULL << 9)   /* copy-on-write: writable once copied */
#define PTE_SHARED (1ULL << 10) /* not copied on fork (MAP_SHARED, MMIO) */
#define PTE_NOREF (1ULL << 52)  /* device memory: no struct page to count */
#define PTE_NX    (1ULL << 63)  /* no execute */

#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL
#define PTE_FLAGS(e)  ((e) & ~PTE_ADDR_MASK)
#define PTE_ADDR(e)   ((e) & PTE_ADDR_MASK)

/* Cache modes, encoded with PAT/PCD/PWT (see paging.c for the PAT setup). */
#define PTE_CACHE_WB 0
#define PTE_CACHE_WC (PTE_PWT)            /* PAT entry 1 = write-combining */
#define PTE_CACHE_UC (PTE_PCD | PTE_PWT)  /* PAT entry 3 = uncached */

#define PAGE_4K (1ULL << 12)
#define PAGE_2M (1ULL << 21)
#define PAGE_1G (1ULL << 30)

static inline unsigned pt_index(vaddr_t va, int level)
{
    /* level 4 = PML4, 3 = PDPT, 2 = PD, 1 = PT */
    return (unsigned)(va >> (12 + 9 * (level - 1))) & 511;
}

/* Allocator for page-table pages: returns a zeroed page, or 0. */
typedef paddr_t (*pt_alloc_fn)(void);

/*
 * Map [va, va+size) to [pa, pa+size) in the tables rooted at `root`
 * (physical address).  Uses 1 GiB / 2 MiB pages where `allow_large` and
 * alignment permit.  Returns 0 or -ENOMEM.
 */
int pt_map_range(paddr_t root, vaddr_t va, paddr_t pa, uint64_t size, pte_t flags,
                 bool allow_large, pt_alloc_fn alloc);

/* Find the leaf entry for `va`.  Returns a pointer to it (and its page
 * size in *page_size), or NULL if some level is not present.  With
 * `alloc`, missing tables are created down to a 4 KiB leaf. */
pte_t *pt_walk(paddr_t root, vaddr_t va, uint64_t *page_size, pt_alloc_fn alloc);

/* Physical address `va` maps to, or (paddr_t)-1. */
paddr_t pt_translate(paddr_t root, vaddr_t va);

#define MSR_PAT 0x277
/* Program the PAT as the PTE_CACHE_* modes expect; every CPU, at start. */
void paging_init_pat(void);

static inline void tlb_flush_all(void)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) :: "memory");
}

#endif
