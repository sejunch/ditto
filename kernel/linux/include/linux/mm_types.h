/*
 * linux/mm_types.h: struct page is Ditto's, opaque here.  struct
 * mm_struct is a stand-in for a Ditto address space (lkpi_os) with its
 * own mmap_lock, which Ditto's code never takes, so a driver holding it
 * may call get_user_pages(); tasks get one in step 4 (current->mm is
 * NULL until then).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MM_TYPES_H
#define _LKPI_LINUX_MM_TYPES_H
#include <linux/types.h>
#include <linux/rwsem.h>
struct page;
struct vm_area_struct;
struct mm_struct {
    struct rw_semaphore mmap_lock;
    void *lkpi_os;                  /* Ditto's struct mm */
};
#endif
