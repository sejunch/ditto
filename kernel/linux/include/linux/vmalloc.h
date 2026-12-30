/* linux/vmalloc.h: virtually contiguous memory (Ditto's vmalloc, zeroed).  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_VMALLOC_H
#define _LKPI_LINUX_VMALLOC_H
#include <linux/types.h>
#include <linux/gfp.h>
#include <lkpi/os.h>
void *lkpi_vmalloc(unsigned long size);
static inline void *vmalloc(unsigned long size) { return lkpi_vmalloc(size); }
static inline void *vzalloc(unsigned long size) { return lkpi_vmalloc(size); }
static inline void *vmalloc_node(unsigned long size, int node) { (void)node; return lkpi_vmalloc(size); }
static inline void *vzalloc_node(unsigned long size, int node) { (void)node; return lkpi_vmalloc(size); }
static inline void *vmalloc_32(unsigned long size) { return lkpi_vmalloc(size); }
static inline void *__vmalloc(unsigned long size, gfp_t gfp) { (void)gfp; return lkpi_vmalloc(size); }
static inline void *vmalloc_array(size_t n, size_t size)
{ size_t b; if (__builtin_mul_overflow(n, size, &b)) return NULL; return lkpi_vmalloc(b); }
static inline void *vcalloc(size_t n, size_t size) { return vmalloc_array(n, size); }
static inline void vfree(const void *addr) { if (addr) lkpi_os_vfree((void *)addr); }
static inline bool is_vmalloc_addr(const void *x) { return lkpi_os_is_vmalloc_addr(x); }
static inline struct page *vmalloc_to_page(const void *addr) { return lkpi_os_vmalloc_to_page(addr); }
#define vmalloc_to_pfn(addr) page_to_pfn(vmalloc_to_page(addr))
#endif
