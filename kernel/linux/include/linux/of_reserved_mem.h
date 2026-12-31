/* linux/of_reserved_mem.h: device tree reserved memory: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_OF_RESERVED_MEM_H
#define _LKPI_LINUX_OF_RESERVED_MEM_H
#include <linux/of.h>
struct device;
struct reserved_mem { const char *name; unsigned long fdt_node; phys_addr_t base; phys_addr_t size; void *priv; };
static inline struct reserved_mem *of_reserved_mem_lookup(struct device_node *n) { (void)n; return NULL; }
static inline int of_reserved_mem_device_init(struct device *d) { (void)d; return -ENODEV; }
static inline void of_reserved_mem_device_release(struct device *d) { (void)d; }
#endif
