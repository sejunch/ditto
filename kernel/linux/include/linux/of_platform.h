/* linux/of_platform.h: device tree platform devices: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_OF_PLATFORM_H
#define _LKPI_LINUX_OF_PLATFORM_H
#include <linux/of_device.h>
#include <linux/platform_device.h>
static inline struct platform_device *of_find_device_by_node(struct device_node *n) { (void)n; return NULL; }
static inline int of_platform_populate(struct device_node *r, const struct of_device_id *m, const void *l, struct device *p) { (void)r; (void)m; (void)l; (void)p; return -ENODEV; }
#endif
