/* linux/spinlock_types.h.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_SPINLOCK_TYPES_H
#define _LKPI_LINUX_SPINLOCK_TYPES_H
#include <linux/types.h>

/* A ticket lock.  bh_flags keeps the interrupt flag of spin_lock_bh(),
 * which turns interrupts off (Ditto runs timers from the interrupt). */
typedef struct raw_spinlock {
    u32 next;
    u32 owner;
    unsigned long bh_flags;
} raw_spinlock_t;
typedef struct spinlock { raw_spinlock_t rlock; } spinlock_t;

/* Readers count up; a writer sets the top bit and waits for readers to go. */
typedef struct { u32 cnt; unsigned long bh_flags; } rwlock_t;

#define __RAW_SPIN_LOCK_UNLOCKED(name) { 0, 0, 0 }
#define __RAW_SPIN_LOCK_INITIALIZER(name) __RAW_SPIN_LOCK_UNLOCKED(name)
#define __SPIN_LOCK_UNLOCKED(name) { .rlock = __RAW_SPIN_LOCK_UNLOCKED(name) }
#define __SPIN_LOCK_INITIALIZER(name) __SPIN_LOCK_UNLOCKED(name)
#define __RW_LOCK_UNLOCKED(name) { 0, 0 }
#define DEFINE_RAW_SPINLOCK(x) raw_spinlock_t x = __RAW_SPIN_LOCK_UNLOCKED(x)
#define DEFINE_SPINLOCK(x) spinlock_t x = __SPIN_LOCK_UNLOCKED(x)
#define DEFINE_RWLOCK(x) rwlock_t x = __RW_LOCK_UNLOCKED(x)
#endif
