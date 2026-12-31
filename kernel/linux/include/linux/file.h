/*
 * linux/file.h: open files by descriptor.  fget() finds only the files
 * of the linuxkpi's own devices (any other descriptor reads as bad);
 * get_unused_fd_flags() reserves a descriptor that fd_install() fills.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_FILE_H
#define _LKPI_LINUX_FILE_H
#include <linux/types.h>
#include <linux/fs.h>
#include <lkpi/os.h>
static inline struct file *fget(unsigned int fd) { return lkpi_os_fget((int)fd); }
static inline struct file *fget_raw(unsigned int fd) { return fget(fd); }
static inline int get_unused_fd_flags(unsigned flags) { return lkpi_os_fd_reserve(flags & O_CLOEXEC); }
static inline void put_unused_fd(unsigned int fd) { lkpi_os_fd_unreserve((int)fd); }
/* Takes over the reference to file. */
static inline void fd_install(unsigned int fd, struct file *file) { lkpi_os_fd_fill((int)fd, file->lkpi_os); }
#endif
