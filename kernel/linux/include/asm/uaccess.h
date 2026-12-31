/* asm/uaccess.h: the user half of the address space.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_UACCESS_H
#define _LKPI_ASM_UACCESS_H
#include <linux/types.h>
#include <linux/compiler.h>
#define TASK_SIZE_MAX 0x00007FFFFFFFF000UL      /* Ditto's USER_TOP */
#define TASK_SIZE TASK_SIZE_MAX
static inline bool access_ok(const void __user *addr, unsigned long size)
{
    unsigned long a = (unsigned long)addr;
    return a <= TASK_SIZE_MAX && size <= TASK_SIZE_MAX - a;
}
#endif
