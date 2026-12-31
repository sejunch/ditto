/*
 * linux/device.h: struct device, as far as drivers use it: a name, a
 * parent, driver data, the driver and its power callbacks, DMA masks
 * and segment limits (linux/dma-mapping.h).  Buses and sysfs are not
 * modelled; a class is a name, and device_create() makes the device's
 * node in /dev (as udev would) and device_destroy() takes it away.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_DEVICE_H
#define _LKPI_LINUX_DEVICE_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/dev_printk.h>
#include <linux/pm.h>
#include <linux/list.h>
#include <linux/err.h>
#include <linux/kdev_t.h>

struct module;

enum probe_type { PROBE_DEFAULT_STRATEGY, PROBE_PREFER_ASYNCHRONOUS, PROBE_FORCE_SYNCHRONOUS };

struct device_driver {
    const char *name;
    enum probe_type probe_type;         /* probes are synchronous whatever it says */
    const struct of_device_id *of_match_table;   /* never matched: no device tree */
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
    struct iommu_group *iommu_group;   /* always NULL: no IOMMU */
    struct device_node *of_node;        /* always NULL: no device tree */
    const char *init_name;
    void *driver_data;
    void *platform_data;
    const struct device_driver *driver;
    u64 *dma_mask;
    u64 coherent_dma_mask;
    struct device_dma_parameters *dma_parms;
    int numa_node;
    dev_t devt;                         /* device_create(): its node's number */
    const struct class *class;
    char lkpi_name[64];                 /* device_create(): its node in /dev */
    struct list_head lkpi_link;
};
static inline const char *dev_name(const struct device *dev) { return dev && dev->init_name ? dev->init_name : "(no name)"; }
static inline const char *dev_driver_string(const struct device *dev)
{ return dev && dev->driver && dev->driver->name ? dev->driver->name : "";  }
static inline void *dev_get_drvdata(const struct device *dev) { return dev->driver_data; }
static inline void dev_set_drvdata(struct device *dev, void *data) { dev->driver_data = data; }
static inline int dev_to_node_lkpi(const struct device *dev) { (void)dev; return -1; }
static inline struct device *get_device(struct device *dev) { return dev; }
static inline void put_device(struct device *dev) { (void)dev; }

struct class {
    const char *name;
    char *(*devnode)(const struct device *dev, umode_t *mode);
};
struct class *lkpi_class_create(const char *name);
void lkpi_class_destroy(const struct class *cls);
__printf(5, 6) struct device *lkpi_device_create(const struct class *cls, struct device *parent, dev_t devt,
                                                 void *drvdata, const char *fmt, ...);
void lkpi_device_destroy(const struct class *cls, dev_t devt);
static inline struct class *class_create(const char *name) { return lkpi_class_create(name); }
static inline void class_destroy(const struct class *cls) { lkpi_class_destroy(cls); }
#define device_create lkpi_device_create
static inline void device_destroy(const struct class *cls, dev_t devt) { lkpi_device_destroy(cls, devt); }
#endif
