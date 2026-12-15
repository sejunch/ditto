/*
 * uaccess.h: copying to and from user memory.
 *
 * Every access goes through these helpers.  They check the range is in
 * user space, open the SMAP window, and survive faults: a bad pointer
 * makes the call fail with -EFAULT instead of crashing the kernel.  They
 * are also the one place where record/replay sees every byte the kernel
 * hands to a program (copy_to_user).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_UACCESS_H
#define KERNEL_UACCESS_H

#include <arch/layout.h>
#include <kernel/errno.h>
#include <kernel/types.h>

static inline bool access_ok(uint64_t addr, uint64_t size)
{
    /* Like Linux, an empty range is valid anywhere: nothing will be touched
     * (musl's stdio passes {NULL, 0} as the second iovec of a flush). */
    if (size == 0) return true;
    return addr >= USER_BASE && addr <= USER_TOP && size <= USER_TOP - addr;
}

/* Low level, in uaccess.S: return the number of bytes NOT copied. */
size_t __copy_user(void *dst, const void *src, size_t n);
size_t __clear_user(void *dst, size_t n);
/* Copy up to n bytes, stopping after a NUL; returns the length copied
 * without the NUL, n if no NUL was found, or -1 on a fault. */
long __strncpy_from_user(char *dst, const char *src, size_t n);

/* Return 0 or -EFAULT. */
int copy_from_user(void *dst, const void *usrc, size_t n);
int copy_to_user(void *udst, const void *src, size_t n);
int clear_user(void *udst, size_t n);
/* Copy a NUL-terminated string of at most n-1 chars; returns its length,
 * -EFAULT, or -ENAMETOOLONG. */
long strncpy_from_user(char *dst, const char *usrc, size_t n);

#define get_user(var, uptr) copy_from_user(&(var), (uptr), sizeof(var))
#define put_user(val, uptr) ({ __typeof__(*(uptr)) __v = (val); copy_to_user((uptr), &__v, sizeof __v); })

/* Hook for record/replay: called with every successful copy_to_user. */
void rr_note_copy_to_user(void *udst, const void *src, size_t n);

struct trap_frame;
/* Page fault fix-up for the routines above (exception table). */
bool uaccess_fixup(struct trap_frame *f);
/* Is rip one of the instructions allowed to fault on user memory? */
bool uaccess_insn(uint64_t rip);

#endif
