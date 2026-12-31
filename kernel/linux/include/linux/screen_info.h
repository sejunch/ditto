/* linux/screen_info.h: the boot framebuffer's description: none is passed (NVIDIA then finds no console framebuffer on its BARs)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_SCREEN_INFO_H
#define _LKPI_LINUX_SCREEN_INFO_H
#include <linux/types.h>
struct screen_info { u8 orig_video_isVGA; u16 lfb_width, lfb_height, lfb_depth; u32 lfb_base; u32 lfb_size; u16 lfb_linelength; u32 ext_lfb_base; u16 capabilities; };
#define VIDEO_TYPE_VLFB 0x23
#define VIDEO_TYPE_EFI 0x70
#define VIDEO_CAPABILITY_64BIT_BASE (1 << 1)
#endif
