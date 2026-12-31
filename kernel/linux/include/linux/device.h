/*
 * linux/device.h: struct device, as far as drivers use it: a name, a
 * parent, driver data, the driver and its power callbacks, DMA masks
 * (for step 3).  Buses, classes and sysfs are not modelled.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_DEVICE_H
#define _LKPI_LINUX_DEVICE_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/dev_printk.h>
#include <linux/pm.h>

struct module;

struct device_driver {
    const char *name;
    struct module *owner;
    const struct dev_pm_ops *pm;
    bool suppress_bind_attrs;
};

struct device {
    struct device *parent;
    const char *init_name;
    void *driver_data;
    void *platform_data;
    const struct device_driver *driver;
    u64 *dma_mask;
    u64 coherent_dma_mask;
    int numa_node;
};
static inline const char *dev_name(const struct device *dev) { return dev && dev->init_name ? dev->init_name : "(no name)"; }
static inline void *dev_get_drvdata(const struct device *dev) { return dev->driver_data; }
static inline void dev_set_drvdata(struct device *dev, void *data) { dev->driver_data = data; }
static inline int dev_to_node_lkpi(const struct device *dev) { (void)dev; return -1; }
static inline struct device *get_device(struct device *dev) { return dev; }
static inline void put_device(struct device *dev) { (void)dev; }
#endif
