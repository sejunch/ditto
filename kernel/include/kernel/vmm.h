/* vmm.h: kernel virtual memory.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_VMM_H
#define KERNEL_VMM_H

#include <arch/paging.h>
#include <kernel/types.h>

extern paddr_t kernel_root;     /* the kernel's PML4 (physical) */

void vmm_init(void);
paddr_t pt_alloc_page(void);    /* zeroed page for page tables */

/* Map device memory.  The result stays valid forever. */
void *ioremap(paddr_t pa, uint64_t size, pte_t cache);

/* Virtually contiguous kernel memory, page-backed (for big buffers). */
void *vmalloc(uint64_t size);
void vfree(void *p);

/* Map the frames (physical addresses, no references taken) at one
 * virtual range of the vmalloc window, with flags (PTE_W, PTE_NX, a
 * PTE_CACHE_* mode); vunmap() takes the range away on every CPU. */
void *vmap_phys(const paddr_t *frames, uint64_t n, pte_t flags);
void vunmap(void *p);

/* The cache mode of direct-map RAM: nruns runs of run_pages pages from
 * starts[i] become cache (a PTE_CACHE_* mode).  Large pages are split as
 * needed (their other pages keep their mode), every CPU forgets the old
 * entries, and for UC and WC the old cache lines are written back.  0,
 * -EINVAL (not page-aligned, or not mapped RAM) or -ENOMEM. */
int kmap_set_cache(const vaddr_t *starts, uint64_t nruns, uint64_t run_pages, pte_t cache);
/* The memory type the PAT gives the kernel mapping of va (0 UC, 1 WC,
 * 4 WT, 5 WP, 6 WB, 7 UC-) and its entry in *pte (optional); -1 if
 * unmapped. */
int kmap_cache_type(vaddr_t va, pte_t *pte);

#endif
