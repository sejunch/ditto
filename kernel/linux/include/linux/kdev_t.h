/* linux/kdev_t.h: device numbers, Linux's encoding (12-bit major, 20-bit
 * minor).  Ditto's own numbers have 8-bit minors, so a character device
 * the linuxkpi registers has minors 0-255 (kernel/linux/fs.c).
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_KDEV_T_H
#define _LKPI_LINUX_KDEV_T_H
#include <linux/types.h>
#define MINORBITS 20
#define MINORMASK ((1U << MINORBITS) - 1)
#define MAJOR(dev) ((unsigned int)((dev) >> MINORBITS))
#define MINOR(dev) ((unsigned int)((dev) & MINORMASK))
#define MKDEV(ma, mi) ((dev_t)(((ma) << MINORBITS) | (mi)))
static inline u32 new_encode_dev(dev_t dev) { return (MINOR(dev) & 0xff) | (MAJOR(dev) << 8) | ((MINOR(dev) & ~0xffu) << 12); }
static inline bool old_valid_dev(dev_t dev) { return MAJOR(dev) < 256 && MINOR(dev) < 256; }
#endif
