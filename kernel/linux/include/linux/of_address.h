/* linux/of_address.h: device tree addresses: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_OF_ADDRESS_H
#define _LKPI_LINUX_OF_ADDRESS_H
#include <linux/of.h>
#include <linux/ioport.h>
static inline int of_address_to_resource(struct device_node *n, int i, struct resource *r) { (void)n; (void)i; (void)r; return -ENODEV; }
static inline void __iomem *of_iomap(struct device_node *n, int i) { (void)n; (void)i; return NULL; }
#endif
