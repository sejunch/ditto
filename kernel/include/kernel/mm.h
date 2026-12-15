/* mm.h: physical/virtual address helpers.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_MM_H
#define KERNEL_MM_H

#include <arch/layout.h>
#include <kernel/types.h>

static inline void *phys_to_virt(paddr_t pa) { return (void *)(pa + DIRECT_MAP_BASE); }

static inline paddr_t virt_to_phys(const void *va)
{
    vaddr_t v = (vaddr_t)va;
    if (v >= KERNEL_VMA) return v - KERNEL_VMA;
    return v - DIRECT_MAP_BASE;
}

extern char __kernel_start[], __kernel_end[], __text_start[], __text_end[],
            __rodata_start[], __rodata_end[], __data_start[], __bss_end[];

#endif
