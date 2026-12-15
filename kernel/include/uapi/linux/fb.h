/*
 * linux/fb.h: the framebuffer device interface, as Linux defines it.
 *
 * Ditto's /dev/fb0 speaks this, so programs written for the Linux
 * framebuffer (fbset, fbi, SDL's fbcon driver, our own display server)
 * work on it.  Only the parts Ditto implements are here.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef UAPI_LINUX_FB_H
#define UAPI_LINUX_FB_H

#if !__STDC_HOSTED__
#include <kernel/types.h>
#else
#include <stdint.h>
#endif

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPUT_VSCREENINFO 0x4601
#define FBIOGET_FSCREENINFO 0x4602
#define FBIOGETCMAP         0x4604
#define FBIOPUTCMAP         0x4605
#define FBIOPAN_DISPLAY     0x4606
#define FBIOBLANK           0x4611
#define FBIO_WAITFORVSYNC   0x40044620

#define FB_TYPE_PACKED_PIXELS 0
#define FB_VISUAL_TRUECOLOR   2
#define FB_ACTIVATE_NOW       0
#define FB_BLANK_UNBLANK      0
#define FB_BLANK_POWERDOWN    4

struct fb_bitfield {
    uint32_t offset;            /* bit position of the field */
    uint32_t length;            /* how many bits */
    uint32_t msb_right;         /* 0: most significant bit is left */
};

struct fb_var_screeninfo {
    uint32_t xres, yres;                    /* visible resolution */
    uint32_t xres_virtual, yres_virtual;
    uint32_t xoffset, yoffset;              /* panning */
    uint32_t bits_per_pixel;
    uint32_t grayscale;
    struct fb_bitfield red, green, blue, transp;
    uint32_t nonstd;
    uint32_t activate;
    uint32_t height, width;                 /* in millimetres, -1 unknown */
    uint32_t accel_flags;
    uint32_t pixclock;
    uint32_t left_margin, right_margin, upper_margin, lower_margin;
    uint32_t hsync_len, vsync_len;
    uint32_t sync, vmode, rotate, colorspace;
    uint32_t reserved[4];
};

struct fb_fix_screeninfo {
    char id[16];
    unsigned long smem_start;               /* physical address of the memory */
    uint32_t smem_len;
    uint32_t type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;                   /* bytes a row */
    unsigned long mmio_start;
    uint32_t mmio_len;
    uint32_t accel;
    uint16_t capabilities;
    uint16_t reserved[2];
};

#endif
