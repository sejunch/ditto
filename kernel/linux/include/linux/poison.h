/* linux/poison.h: values that fault when a stale pointer is used.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_POISON_H
#define _LKPI_LINUX_POISON_H
#define POISON_POINTER_DELTA 0xdead000000000000UL
#define LIST_POISON1 ((void *)(0x100 + POISON_POINTER_DELTA))
#define LIST_POISON2 ((void *)(0x122 + POISON_POINTER_DELTA))
#define TIMER_ENTRY_STATIC ((void *)(0x300 + POISON_POINTER_DELTA))
#define POISON_FREE 0x6b
#define POISON_INUSE 0x5a
#endif
