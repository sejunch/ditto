/* asm/tlbflush.h: flushing the kernel's TLB entries on every CPU.
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_TLBFLUSH_H
#define _LKPI_ASM_TLBFLUSH_H
#include <linux/types.h>
#include <lkpi/os.h>
static inline void flush_tlb_all(void) { lkpi_os_flush_tlb_kernel(0, ~0ULL); }
static inline void __flush_tlb_all(void) { lkpi_os_flush_tlb_kernel(0, ~0ULL); }
static inline void flush_tlb_kernel_range(unsigned long start, unsigned long end) { lkpi_os_flush_tlb_kernel(start, end); }
#endif
