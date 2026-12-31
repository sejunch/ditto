/* linux/fdtable.h: descriptor tables are Ditto's; linux/file.h has the
 * functions drivers use, and close_fd() closes one of the current task's.
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_FDTABLE_H
#define _LKPI_LINUX_FDTABLE_H
#include <linux/file.h>
static inline int close_fd(unsigned int fd) { return lkpi_os_fd_close((int)fd); }
#endif
