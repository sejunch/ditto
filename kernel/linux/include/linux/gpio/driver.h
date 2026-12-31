/* linux/gpio/driver.h: GPIO devices: none (linux/gpio.h)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_GPIO_DRIVER_H
#define _LKPI_LINUX_GPIO_DRIVER_H
#include <linux/gpio.h>
#include <linux/of.h>
struct gpio_chip { const char *label; int base; u16 ngpio; };
static inline struct gpio_device *gpio_device_find_by_fwnode(const struct fwnode_handle *f) { (void)f; return NULL; }
static inline struct gpio_desc *gpio_device_get_desc(struct gpio_device *g, unsigned int h) { (void)g; (void)h; return ERR_PTR(-ENODEV); }
static inline struct gpio_chip *gpio_device_get_chip(struct gpio_device *g) { (void)g; return NULL; }
static inline void gpio_device_put(struct gpio_device *g) { (void)g; }
#endif
