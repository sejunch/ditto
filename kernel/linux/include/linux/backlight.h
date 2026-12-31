/* linux/backlight.h: backlight devices: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_BACKLIGHT_H
#define _LKPI_LINUX_BACKLIGHT_H
#include <linux/types.h>
#include <linux/device.h>
struct backlight_properties { int brightness; int max_brightness; int power; int type; };
struct backlight_device { struct backlight_properties props; struct device dev; };
static inline struct backlight_device *backlight_device_get_by_name(const char *n) { (void)n; return NULL; }
static inline void put_device_backlight_lkpi(struct backlight_device *b) { (void)b; }
static inline int backlight_device_set_brightness(struct backlight_device *b, unsigned long v) { (void)b; (void)v; return -ENODEV; }
#endif
