/* linux/shmem_fs.h: shmem files: none (the caller falls back or fails)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_SHMEM_FS_H
#define _LKPI_LINUX_SHMEM_FS_H
#include <linux/fs.h>
static inline struct file *shmem_file_setup(const char *name, loff_t size, unsigned long flags)
{ (void)name; (void)size; (void)flags; return ERR_PTR(-ENOSYS); }
#endif
