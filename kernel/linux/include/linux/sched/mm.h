/*
 * linux/sched/mm.h: references to an mm_struct (linux/mm_types.h) and
 * the allocation-scope helpers.  mmgrab/mmdrop keep the struct;
 * mmget/mmput keep the address space it stands for, which
 * mmget_not_zero only gets while it still exists.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SCHED_MM_H
#define _LKPI_LINUX_SCHED_MM_H
#include <linux/mm_types.h>
#include <linux/sched.h>
#include <linux/gfp.h>

void lkpi_mmdrop(struct mm_struct *mm);
static inline void mmgrab(struct mm_struct *mm) { atomic_inc(&mm->mm_count); }
static inline void mmdrop(struct mm_struct *mm) { lkpi_mmdrop(mm); }
static inline void mmgrab_lazy_tlb(struct mm_struct *mm) { mmgrab(mm); }
static inline void mmdrop_lazy_tlb(struct mm_struct *mm) { mmdrop(mm); }
static inline bool mmget_not_zero(struct mm_struct *mm)
{
    void *os = READ_ONCE(mm->lkpi_os);
    return os && lkpi_os_mm_get(os);
}
static inline void mmget(struct mm_struct *mm) { lkpi_os_mm_get(mm->lkpi_os); }
static inline void mmput(struct mm_struct *mm) { lkpi_os_mm_put(mm->lkpi_os); }
static inline void mmput_async(struct mm_struct *mm) { mmput(mm); }
/* The current task's address space, with an mmget. */
static inline struct mm_struct *get_task_mm(struct task_struct *t)
{
    struct mm_struct *mm = t == current ? t->mm : NULL;
    return mm && mmget_not_zero(mm) ? mm : NULL;
}

/* Ditto never reclaims memory, so allocations cannot recurse into I/O. */
static inline unsigned int memalloc_noreclaim_save(void) { return 0; }
static inline void memalloc_noreclaim_restore(unsigned int flags) { (void)flags; }
static inline unsigned int memalloc_nofs_save(void) { return 0; }
static inline void memalloc_nofs_restore(unsigned int flags) { (void)flags; }
static inline unsigned int memalloc_noio_save(void) { return 0; }
static inline void memalloc_noio_restore(unsigned int flags) { (void)flags; }
static inline gfp_t current_gfp_context(gfp_t flags) { return flags; }
#endif
