/* linux/fdtable.h: descriptor tables are Ditto's; linux/file.h has the
 * functions drivers use, and close_fd() closes one of the current task's.
 * iterate_fd() visits the linuxkpi device files of a table (others are
 * not struct files here), under the table's lock as on Linux.
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_FDTABLE_H
#define _LKPI_LINUX_FDTABLE_H
#include <linux/file.h>
struct files_struct;
static inline int close_fd(unsigned int fd) { return lkpi_os_fd_close((int)fd); }
static inline int iterate_fd(struct files_struct *files, unsigned n,
                             int (*f)(const void *, struct file *, unsigned), const void *p)
{ return lkpi_os_iterate_fd(files, n, (int (*)(const void *, void *, unsigned))f, p); }
#endif
