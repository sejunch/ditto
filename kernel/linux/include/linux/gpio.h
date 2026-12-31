/* linux/gpio.h: GPIO: none on a PC's path (every call fails or reads 0)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_GPIO_H
#define _LKPI_LINUX_GPIO_H
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/err.h>
struct device;
struct gpio_desc;
struct gpio_device;
#define GPIOF_IN 1
#define GPIOF_OUT_INIT_LOW 0
#define GPIOF_OUT_INIT_HIGH 2
static inline bool gpio_is_valid(int g) { (void)g; return false; }
static inline int gpio_request(unsigned g, const char *l) { (void)g; (void)l; return -ENOSYS; }
static inline void gpio_free(unsigned g) { (void)g; }
static inline int gpio_get_value(unsigned g) { (void)g; return 0; }
static inline void gpio_set_value(unsigned g, int v) { (void)g; (void)v; }
static inline int gpio_direction_input(unsigned g) { (void)g; return -ENOSYS; }
static inline int gpio_direction_output(unsigned g, int v) { (void)g; (void)v; return -ENOSYS; }
static inline int gpio_to_irq(unsigned g) { (void)g; return -ENOSYS; }
static inline int devm_gpio_request_one(struct device *d, unsigned g, unsigned long f, const char *l) { (void)d; (void)g; (void)f; (void)l; return -ENOSYS; }
static inline struct gpio_desc *gpio_to_desc(unsigned g) { (void)g; return NULL; }
static inline int desc_to_gpio(const struct gpio_desc *d) { (void)d; return -EINVAL; }
static inline int gpiod_get_raw_value(const struct gpio_desc *d) { (void)d; return 0; }
static inline int gpiod_get_value(const struct gpio_desc *d) { (void)d; return 0; }
static inline void gpiod_set_value(struct gpio_desc *d, int v) { (void)d; (void)v; }
static inline int gpiod_direction_input(struct gpio_desc *d) { (void)d; return -ENOSYS; }
static inline int gpiod_direction_output(struct gpio_desc *d, int v) { (void)d; (void)v; return -ENOSYS; }
static inline int gpiod_to_irq(const struct gpio_desc *d) { (void)d; return -ENOSYS; }
#endif
