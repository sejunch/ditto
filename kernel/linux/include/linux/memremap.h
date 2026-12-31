/* linux/memremap.h: device memory pages (ZONE_DEVICE): none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_MEMREMAP_H
#define _LKPI_LINUX_MEMREMAP_H
#include <linux/types.h>
#include <linux/mm.h>
struct dev_pagemap;
static inline bool is_device_private_page(const struct page *p) { (void)p; return false; }
static inline bool is_zone_device_page(const struct page *p) { (void)p; return false; }
static inline bool is_device_coherent_page(const struct page *p) { (void)p; return false; }
#endif
