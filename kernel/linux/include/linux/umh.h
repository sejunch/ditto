/*
 * linux/umh.h: user-mode helpers.  The linuxkpi never starts a user
 * program from the kernel: call_usermodehelper fails with -ENOENT.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_UMH_H
#define _LKPI_LINUX_UMH_H
#include <linux/errno.h>
#define UMH_NO_WAIT   0
#define UMH_WAIT_EXEC 1
#define UMH_WAIT_PROC 2
#define UMH_KILLABLE  4
static inline int call_usermodehelper(const char *path, char **argv, char **envp, int wait)
{
    (void)path; (void)argv; (void)envp; (void)wait;
    return -ENOENT;
}
#endif
