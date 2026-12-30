/*
 * linux/spinlock.h: spinlocks and reader-writer spinlocks.
 *
 * Ticket locks, as Ditto's own.  Holding one counts as atomic context
 * (preempt_count), so in_atomic() and might_sleep() see it.  The _bh
 * forms turn interrupts off: Ditto runs timer callbacks, Linux's softirq
 * work, from the timer interrupt.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SPINLOCK_H
#define _LKPI_LINUX_SPINLOCK_H
#include <linux/types.h>
#include <linux/compiler.h>
#include <linux/spinlock_types.h>
#include <linux/irqflags.h>
#include <linux/preempt.h>
#include <linux/lockdep.h>
#include <linux/atomic.h>
#include <linux/bug.h>
#include <linux/bottom_half.h>
#include <asm/processor.h>

static inline void raw_spin_lock_init(raw_spinlock_t *l) { l->next = 0; l->owner = 0; l->bh_flags = 0; }
static inline void __lkpi_raw_spin_lock(raw_spinlock_t *l)
{
    u32 me = __atomic_fetch_add(&l->next, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&l->owner, __ATOMIC_ACQUIRE) != me) cpu_relax();
}
static inline bool __lkpi_raw_spin_trylock(raw_spinlock_t *l)
{
    u32 owner = __atomic_load_n(&l->owner, __ATOMIC_RELAXED);
    u32 expect = owner;
    return __atomic_compare_exchange_n(&l->next, &expect, owner + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static inline void __lkpi_raw_spin_unlock(raw_spinlock_t *l)
{
    __atomic_store_n(&l->owner, l->owner + 1, __ATOMIC_RELEASE);
}
static inline bool raw_spin_is_locked(raw_spinlock_t *l)
{
    return __atomic_load_n(&l->next, __ATOMIC_RELAXED) != __atomic_load_n(&l->owner, __ATOMIC_RELAXED);
}
static inline void raw_spin_lock(raw_spinlock_t *l) { preempt_disable(); __lkpi_raw_spin_lock(l); }
static inline int raw_spin_trylock(raw_spinlock_t *l)
{
    preempt_disable();
    if (__lkpi_raw_spin_trylock(l)) return 1;
    preempt_enable();
    return 0;
}
static inline void raw_spin_unlock(raw_spinlock_t *l) { __lkpi_raw_spin_unlock(l); preempt_enable(); }
static inline void raw_spin_lock_irq(raw_spinlock_t *l) { local_irq_disable(); raw_spin_lock(l); }
static inline void raw_spin_unlock_irq(raw_spinlock_t *l) { raw_spin_unlock(l); local_irq_enable(); }
static inline unsigned long __lkpi_raw_spin_lock_irqsave(raw_spinlock_t *l)
{
    unsigned long f = arch_local_irq_save();
    raw_spin_lock(l);
    return f;
}
#define raw_spin_lock_irqsave(l, flags) do { (flags) = __lkpi_raw_spin_lock_irqsave(l); } while (0)
static inline void raw_spin_unlock_irqrestore(raw_spinlock_t *l, unsigned long f)
{
    raw_spin_unlock(l);
    arch_local_irq_restore(f);
}
static inline int __lkpi_raw_spin_trylock_irqsave(raw_spinlock_t *l, unsigned long *f)
{
    *f = arch_local_irq_save();
    if (raw_spin_trylock(l)) return 1;
    arch_local_irq_restore(*f);
    return 0;
}
#define raw_spin_trylock_irqsave(l, flags) __lkpi_raw_spin_trylock_irqsave(l, &(flags))
static inline void raw_spin_lock_bh(raw_spinlock_t *l)
{
    unsigned long f = arch_local_irq_save();
    raw_spin_lock(l);
    l->bh_flags = f;
}
static inline void raw_spin_unlock_bh(raw_spinlock_t *l)
{
    unsigned long f = l->bh_flags;
    raw_spin_unlock(l);
    arch_local_irq_restore(f);
}
#define raw_spin_lock_nested(l, sub) raw_spin_lock(l)

#define spin_lock_init(l) raw_spin_lock_init(&(l)->rlock)
static inline void spin_lock(spinlock_t *l) { raw_spin_lock(&l->rlock); }
static inline int spin_trylock(spinlock_t *l) { return raw_spin_trylock(&l->rlock); }
static inline void spin_unlock(spinlock_t *l) { raw_spin_unlock(&l->rlock); }
static inline void spin_lock_irq(spinlock_t *l) { raw_spin_lock_irq(&l->rlock); }
static inline void spin_unlock_irq(spinlock_t *l) { raw_spin_unlock_irq(&l->rlock); }
static inline void spin_lock_bh(spinlock_t *l) { raw_spin_lock_bh(&l->rlock); }
static inline void spin_unlock_bh(spinlock_t *l) { raw_spin_unlock_bh(&l->rlock); }
static inline int spin_trylock_bh(spinlock_t *l)
{
    unsigned long f = arch_local_irq_save();
    if (raw_spin_trylock(&l->rlock)) { l->rlock.bh_flags = f; return 1; }
    arch_local_irq_restore(f);
    return 0;
}
#define spin_lock_irqsave(l, flags) do { (flags) = __lkpi_raw_spin_lock_irqsave(&(l)->rlock); } while (0)
#define spin_lock_irqsave_nested(l, flags, sub) spin_lock_irqsave(l, flags)
static inline void spin_unlock_irqrestore(spinlock_t *l, unsigned long f) { raw_spin_unlock_irqrestore(&l->rlock, f); }
#define spin_trylock_irqsave(l, flags) __lkpi_raw_spin_trylock_irqsave(&(l)->rlock, &(flags))
#define spin_lock_nested(l, sub) spin_lock(l)
#define spin_lock_nest_lock(l, nest) spin_lock(l)
static inline int spin_is_locked(spinlock_t *l) { return raw_spin_is_locked(&l->rlock); }
static inline int spin_is_contended(spinlock_t *l)
{
    return (u32)(__atomic_load_n(&l->rlock.next, __ATOMIC_RELAXED) - __atomic_load_n(&l->rlock.owner, __ATOMIC_RELAXED)) > 1;
}
#define assert_spin_locked(l) WARN_ON(!spin_is_locked(l))
#define assert_raw_spin_locked(l) WARN_ON(!raw_spin_is_locked(l))
static inline int spin_needbreak(spinlock_t *l) { return spin_is_contended(l); }
static inline int cond_resched_lock(spinlock_t *l) { (void)l; return 0; }

/* Dropping a refcount to zero takes the lock (to free under it). */
static inline int lkpi_atomic_dec_and_lock(atomic_t *a, spinlock_t *l)
{
    if (atomic_add_unless(a, -1, 1)) return 0;
    spin_lock(l);
    if (atomic_dec_and_test(a)) return 1;
    spin_unlock(l);
    return 0;
}
#define atomic_dec_and_lock(a, l) lkpi_atomic_dec_and_lock(a, l)
static inline int lkpi_atomic_dec_and_lock_irqsave(atomic_t *a, spinlock_t *l, unsigned long *f)
{
    if (atomic_add_unless(a, -1, 1)) return 0;
    *f = __lkpi_raw_spin_lock_irqsave(&l->rlock);
    if (atomic_dec_and_test(a)) return 1;
    spin_unlock_irqrestore(l, *f);
    return 0;
}
#define atomic_dec_and_lock_irqsave(a, l, flags) lkpi_atomic_dec_and_lock_irqsave(a, l, &(flags))

/* ---- rwlock_t ---- */

#define __LKPI_RW_WRITER 0x80000000u
static inline void rwlock_init(rwlock_t *l) { l->cnt = 0; l->bh_flags = 0; }
static inline int __lkpi_read_trylock(rwlock_t *l)
{
    u32 c = __atomic_load_n(&l->cnt, __ATOMIC_RELAXED);
    return !(c & __LKPI_RW_WRITER) &&
           __atomic_compare_exchange_n(&l->cnt, &c, c + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static inline int __lkpi_write_trylock(rwlock_t *l)
{
    u32 c = 0;
    return __atomic_compare_exchange_n(&l->cnt, &c, __LKPI_RW_WRITER, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static inline void read_lock(rwlock_t *l) { preempt_disable(); while (!__lkpi_read_trylock(l)) cpu_relax(); }
static inline void read_unlock(rwlock_t *l) { __atomic_fetch_sub(&l->cnt, 1, __ATOMIC_RELEASE); preempt_enable(); }
static inline void write_lock(rwlock_t *l) { preempt_disable(); while (!__lkpi_write_trylock(l)) cpu_relax(); }
static inline void write_unlock(rwlock_t *l) { __atomic_store_n(&l->cnt, 0, __ATOMIC_RELEASE); preempt_enable(); }
static inline int read_trylock(rwlock_t *l)
{
    preempt_disable();
    if (__lkpi_read_trylock(l)) return 1;
    preempt_enable();
    return 0;
}
static inline int write_trylock(rwlock_t *l)
{
    preempt_disable();
    if (__lkpi_write_trylock(l)) return 1;
    preempt_enable();
    return 0;
}
static inline void read_lock_irq(rwlock_t *l) { local_irq_disable(); read_lock(l); }
static inline void read_unlock_irq(rwlock_t *l) { read_unlock(l); local_irq_enable(); }
static inline void write_lock_irq(rwlock_t *l) { local_irq_disable(); write_lock(l); }
static inline void write_unlock_irq(rwlock_t *l) { write_unlock(l); local_irq_enable(); }
static inline unsigned long __lkpi_read_lock_irqsave(rwlock_t *l) { unsigned long f = arch_local_irq_save(); read_lock(l); return f; }
static inline unsigned long __lkpi_write_lock_irqsave(rwlock_t *l) { unsigned long f = arch_local_irq_save(); write_lock(l); return f; }
#define read_lock_irqsave(l, flags)  do { (flags) = __lkpi_read_lock_irqsave(l); } while (0)
#define write_lock_irqsave(l, flags) do { (flags) = __lkpi_write_lock_irqsave(l); } while (0)
static inline void read_unlock_irqrestore(rwlock_t *l, unsigned long f) { read_unlock(l); arch_local_irq_restore(f); }
static inline void write_unlock_irqrestore(rwlock_t *l, unsigned long f) { write_unlock(l); arch_local_irq_restore(f); }
/* Readers may nest, so _bh readers turn interrupts off around each hold. */
#define read_lock_bh(l)    do { local_bh_disable(); read_lock(l); } while (0)
#define read_unlock_bh(l)  do { read_unlock(l); local_bh_enable(); } while (0)
#define write_lock_bh(l)   do { local_bh_disable(); write_lock(l); } while (0)
#define write_unlock_bh(l) do { write_unlock(l); local_bh_enable(); } while (0)

#endif
