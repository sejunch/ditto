/* linux/highmem.h: x86-64 has no high memory: every page is in the
 * direct map, and kmap() is page_address().  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_HIGHMEM_H
#define _LKPI_LINUX_HIGHMEM_H
#include <linux/types.h>
#include <linux/string.h>
#include <linux/mm.h>
#include <asm/cacheflush.h>
static inline void *kmap(struct page *page) { return page_address(page); }
static inline void kunmap(struct page *page) { (void)page; }
static inline void *kmap_atomic(struct page *page) { return page_address(page); }
static inline void kunmap_atomic(void *addr) { (void)addr; }
static inline void *kmap_local_page(struct page *page) { return page_address(page); }
static inline void kunmap_local(const void *addr) { (void)addr; }
#define PageHighMem(p) false
static inline void clear_highpage(struct page *page) { memset(page_address(page), 0, PAGE_SIZE); }
static inline void copy_highpage(struct page *to, struct page *from) { memcpy(page_address(to), page_address(from), PAGE_SIZE); }
static inline void memcpy_to_page(struct page *page, size_t off, const char *from, size_t len)
{ memcpy((char *)page_address(page) + off, from, len); }
static inline void memcpy_from_page(char *to, struct page *page, size_t off, size_t len)
{ memcpy(to, (char *)page_address(page) + off, len); }
static inline void memzero_page(struct page *page, size_t off, size_t len) { memset((char *)page_address(page) + off, 0, len); }
#endif
