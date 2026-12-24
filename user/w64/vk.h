/*
 * vk.h: winrun's vulkan-1.dll inside (vulkan.c), for the calls
 * tools/vkgen.c makes (vkthunk.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_VK_H
#define W64_VK_H

#include "vkcmds.h"

#define WINAPI __attribute__((ms_abi))

/* The Linux loader's function for command i: global (no object), for the
   instance or physical device h, for the device, queue or command buffer h. */
void *vk_glob_fn(int i);
void *vk_inst_fn(void *h, int i);
void *vk_dev_fn(void *h, int i);

#endif
