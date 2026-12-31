/*
 * linux/device.h: struct device, as far as drivers use it: a name, a
 * parent, driver data, the driver and its power callbacks, DMA masks
 * and segment limits (linux/dma-mapping.h).  Buses, classes and sysfs are not modelled.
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

struct device_dma_parameters {
    unsigned int max_segment_size;
    unsigned int min_align_mask;
    unsigned long segment_boundary_mask;
};

struct device {
    struct device *parent;
    const char *init_name;
    void *driver_data;
    void *platform_data;
    const struct device_driver *driver;
    u64 *dma_mask;
    u64 coherent_dma_mask;
    struct device_dma_parameters *dma_parms;
    int numa_node;
};
static inline const char *dev_name(const struct device *dev) { return dev && dev->init_name ? dev->init_name : "(no name)"; }
static inline void *dev_get_drvdata(const struct device *dev) { return dev->driver_data; }
static inline void dev_set_drvdata(struct device *dev, void *data) { dev->driver_data = data; }
static inline int dev_to_node_lkpi(const struct device *dev) { (void)dev; return -1; }
static inline struct device *get_device(struct device *dev) { return dev; }
static inline void put_device(struct device *dev) { (void)dev; }
#endif
