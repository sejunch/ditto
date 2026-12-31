/*
 * linux/pagemap.h: the page cache, which Ditto does not have for device
 * files: an address_space holds no pages (linux/fs.h), so there is
 * nothing to look up, lock or write back.  What drivers include it for
 * is linux/mm.h, linux/fs.h and linux/highmem.h, and the page lock calls.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_PAGEMAP_H
#define _LKPI_LINUX_PAGEMAP_H
#include <linux/mm.h>
#include <linux/fs.h>
#include <linux/highmem.h>
#include <linux/list.h>
/* Pages are never locked for I/O: there is none. */
static inline void lock_page(struct page *page) { (void)page; }
static inline void unlock_page(struct page *page) { (void)page; }
static inline int trylock_page(struct page *page) { (void)page; return 1; }
static inline void mapping_set_error(struct address_space *mapping, int error) { (void)mapping; (void)error; }
static inline gfp_t mapping_gfp_mask(struct address_space *mapping) { (void)mapping; return GFP_KERNEL; }
#include <linux/shrinker.h>
#endif
