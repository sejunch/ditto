/*
 * linux/device.h: the start of struct device, for dev_printk and driver
 * data.  The driver model (buses, classes, sysfs) comes with PCI in step
 * 2 of docs/nvidia.md.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_DEVICE_H
#define _LKPI_LINUX_DEVICE_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/dev_printk.h>

struct device {
    struct device *parent;
    const char *init_name;
    void *driver_data;
    void *platform_data;
    int numa_node;
};
static inline const char *dev_name(const struct device *dev) { return dev && dev->init_name ? dev->init_name : "(no name)"; }
static inline void *dev_get_drvdata(const struct device *dev) { return dev->driver_data; }
static inline void dev_set_drvdata(struct device *dev, void *data) { dev->driver_data = data; }
static inline int dev_to_node_lkpi(const struct device *dev) { (void)dev; return -1; }
#endif
