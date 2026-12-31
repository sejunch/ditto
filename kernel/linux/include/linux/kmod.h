/*
 * linux/kmod.h: request_module.  Ditto has no module loader; every
 * driver is linked into the kernel, so there is never a module to load.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_KMOD_H
#define _LKPI_LINUX_KMOD_H
#include <linux/errno.h>
#include <linux/umh.h>
#define request_module(...) (-ENOENT)
#define request_module_nowait(...) (-ENOENT)
#endif
