/* linux/fb.h: framebuffer devices: none registered (num_registered_fb is 0)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_FB_H
#define _LKPI_LINUX_FB_H
#include <linux/types.h>
struct fb_info;
#define FB_MAX 32
#define num_registered_fb 0
#define registered_fb ((struct fb_info **)NULL)
#endif
