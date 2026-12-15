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

#endif
