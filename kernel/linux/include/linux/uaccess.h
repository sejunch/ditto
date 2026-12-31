/* linux/uaccess.h: copying from and to user space through Ditto's
 * (faults in what is not there yet, SMAP-aware).  As Linux, the copies
 * answer the bytes not copied.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_UACCESS_H
#define _LKPI_LINUX_UACCESS_H
#include <linux/types.h>
#include <linux/compiler.h>
#include <lkpi/os.h>
#include <asm/uaccess.h>
static inline unsigned long copy_to_user(void __user *to, const void *from, unsigned long n)
{ return lkpi_os_copy_to_user((void *)to, from, n) ? n : 0; }
static inline unsigned long copy_from_user(void *to, const void __user *from, unsigned long n)
{ return lkpi_os_copy_from_user(to, (const void *)from, n) ? n : 0; }
static inline unsigned long clear_user(void __user *to, unsigned long n)
{ return lkpi_os_clear_user((void *)to, n) ? n : 0; }
#define get_user(x, ptr) ({ __typeof__(*(ptr)) __v; int __r = lkpi_os_copy_from_user(&__v, (const void *)(ptr), sizeof __v); \
        if (!__r) (x) = __v; __r; })
#define put_user(x, ptr) ({ __typeof__(*(ptr)) __v = (x); lkpi_os_copy_to_user((void *)(ptr), &__v, sizeof __v); })
#endif
