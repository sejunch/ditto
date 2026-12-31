/* linux/vmalloc.h: virtually contiguous memory (Ditto's vmalloc, zeroed).  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_VMALLOC_H
#define _LKPI_LINUX_VMALLOC_H
#include <linux/types.h>
#include <linux/gfp.h>
#include <lkpi/os.h>
#include <asm/pgtable_types.h>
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
/* vmap: pages (no references taken) at one virtual range, with prot
 * (PAGE_KERNEL, pgprot_writecombine(PAGE_KERNEL)...).  The direct map
 * of the pages should have the same cache mode (asm/set_memory.h). */
#define VM_IOREMAP 0x01
#define VM_ALLOC   0x02
#define VM_MAP     0x04
#define VM_USERMAP 0x08
void *lkpi_vmap(struct page **pages, unsigned int count, unsigned long flags, pgprot_t prot);
static inline void *vmap(struct page **pages, unsigned int count, unsigned long flags, pgprot_t prot)
{ return lkpi_vmap(pages, count, flags, prot); }
static inline void vunmap(const void *addr) { if (addr) lkpi_os_vunmap((void *)addr); }
#define vmalloc_to_pfn(addr) page_to_pfn(vmalloc_to_page(addr))
#endif
