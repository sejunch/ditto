/* linux/platform_device.h: platform (SoC) devices: the types, for code that a PC never runs.  Registering a platform driver succeeds and finds no device
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_PLATFORM_DEVICE_H
#define _LKPI_LINUX_PLATFORM_DEVICE_H
#include <linux/device.h>
#include <linux/ioport.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
struct platform_device_id { char name[20]; unsigned long driver_data; };
struct platform_device {
    const char *name;
    int id;
    struct device dev;
    u32 num_resources;
    struct resource *resource;
    const struct platform_device_id *id_entry;
};
struct platform_driver {
    int (*probe)(struct platform_device *);
    int (*remove)(struct platform_device *);
    void (*remove_new)(struct platform_device *);
    void (*shutdown)(struct platform_device *);
    struct device_driver driver;
    const struct platform_device_id *id_table;
};
#define to_platform_device(x) container_of((x), struct platform_device, dev)
static inline void *platform_get_drvdata(const struct platform_device *p) { return p->dev.driver_data; }
static inline void platform_set_drvdata(struct platform_device *p, void *d) { p->dev.driver_data = d; }
static inline int platform_driver_register(struct platform_driver *d) { (void)d; return 0; }
static inline void platform_driver_unregister(struct platform_driver *d) { (void)d; }
static inline struct resource *platform_get_resource(struct platform_device *p, unsigned int t, unsigned int n) { (void)p; (void)t; (void)n; return NULL; }
static inline struct resource *platform_get_resource_byname(struct platform_device *p, unsigned int t, const char *n) { (void)p; (void)t; (void)n; return NULL; }
static inline int platform_get_irq(struct platform_device *p, unsigned int n) { (void)p; (void)n; return -ENXIO; }
static inline int platform_get_irq_byname(struct platform_device *p, const char *n) { (void)p; (void)n; return -ENXIO; }
static inline int platform_irq_count(struct platform_device *p) { (void)p; return 0; }
static inline void __iomem *devm_platform_ioremap_resource(struct platform_device *p, unsigned int i) { (void)p; (void)i; return (void __iomem *)ERR_PTR(-ENODEV); }
#endif
