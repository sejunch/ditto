/*
 * linux/mm_types.h: struct page is Ditto's, opaque here.
 *
 * struct mm_struct is the Linux view of a Ditto address space
 * (kernel/linux/vma.c): one per address space, made on first use
 * (current->mm), let go of when the address space goes.  mm_count
 * (mmgrab/mmdrop) keeps the struct, mmget/mmput the address space.  Its
 * mmap_lock is its own: Ditto's code never takes it, so a driver holding
 * it may call get_user_pages(), and it does not keep Ditto's mmap or
 * munmap out (those hold Ditto's own lock, which device faults run under).
 *
 * struct vm_area_struct is the Linux view of one Ditto VMA: a real one
 * for a mapping of a linuxkpi device file (made by its mmap, kept in step
 * with the VMA through splits, fork and munmap), or for other VMAs a
 * short-lived description from find_vma() (valid until the next
 * find_vma() on the same mm_struct).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MM_TYPES_H
#define _LKPI_LINUX_MM_TYPES_H
#include <linux/types.h>
#include <linux/list.h>
#include <linux/rwsem.h>
#include <linux/atomic.h>
#include <asm/pgtable_types.h>
struct page;
struct file;
struct address_space;
struct vm_operations_struct;

typedef unsigned long vm_flags_t;
typedef unsigned int vm_fault_t;

struct vm_area_struct {
    unsigned long vm_start, vm_end;
    struct mm_struct *vm_mm;
    pgprot_t vm_page_prot;
    union {                             /* 6.3: changed only through vm_flags_set() and the like */
        const vm_flags_t vm_flags;
        vm_flags_t __vm_flags;
    };
    unsigned long vm_pgoff;             /* in pages */
    struct file *vm_file;
    void *vm_private_data;
    const struct vm_operations_struct *vm_ops;
    void *lkpi_os;                      /* the Ditto VMA */
    struct address_space *lkpi_mapping; /* the i_mmap it is on, or NULL */
    struct list_head lkpi_mapping_link;
    bool lkpi_view;                     /* find_vma()'s description of another VMA */
};

enum { MM_FILEPAGES, MM_ANONPAGES, MM_SWAPENTS, MM_SHMEMPAGES, NR_MM_COUNTERS };
struct mm_rss_stat { atomic_long_t count[NR_MM_COUNTERS]; };

struct mm_struct {
    struct rw_semaphore mmap_lock;
    atomic_t mm_count;                  /* mmgrab/mmdrop */
    struct mm_rss_stat rss_stat;        /* counted, not shown anywhere */
    void *lkpi_os;                      /* the Ditto address space; NULL once it is gone */
    struct vm_area_struct lkpi_view;    /* find_vma()'s for VMAs that are not a device's */
};
#endif
