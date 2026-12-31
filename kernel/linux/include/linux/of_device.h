/* linux/of_device.h: device tree devices: none (linux/of.h)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_OF_DEVICE_H
#define _LKPI_LINUX_OF_DEVICE_H
#include <linux/of.h>
#include <linux/device.h>
static inline const void *of_device_get_match_data(const struct device *d) { (void)d; return NULL; }
static inline const struct of_device_id *of_match_device(const struct of_device_id *m, const struct device *d) { (void)m; (void)d; return NULL; }
static inline int of_dma_configure(struct device *d, struct device_node *n, bool f) { (void)d; (void)n; (void)f; return -ENODEV; }
#endif
