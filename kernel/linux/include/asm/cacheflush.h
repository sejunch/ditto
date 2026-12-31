/* asm/cacheflush.h: x86's caches are coherent, so the generic flushes do
 * nothing, as in Linux; clflush_cache_range() writes lines back.
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_CACHEFLUSH_H
#define _LKPI_ASM_CACHEFLUSH_H
#include <linux/types.h>
#include <asm/set_memory.h>
#include <lkpi/os.h>
static inline void flush_cache_all(void) { }
static inline void flush_cache_range(void *vma, unsigned long start, unsigned long end) { (void)vma; (void)start; (void)end; }
static inline void flush_dcache_page(struct page *page) { (void)page; }
static inline void clflush_cache_range(void *va, unsigned int size) { lkpi_os_clflush(va, size); }
#endif
