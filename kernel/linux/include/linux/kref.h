/* linux/kref.h: reference-counted objects.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_KREF_H
#define _LKPI_LINUX_KREF_H
#include <linux/refcount.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>

struct kref { refcount_t refcount; };
#define KREF_INIT(n) { .refcount = REFCOUNT_INIT(n) }
static inline void kref_init(struct kref *k) { refcount_set(&k->refcount, 1); }
static inline unsigned int kref_read(const struct kref *k) { return refcount_read(&k->refcount); }
static inline void kref_get(struct kref *k) { refcount_inc(&k->refcount); }
static inline bool kref_get_unless_zero(struct kref *k) { return refcount_inc_not_zero(&k->refcount); }
/* Drop a reference; release(k) runs on the last one.  Returns 1 then. */
static inline int kref_put(struct kref *k, void (*release)(struct kref *k))
{
    if (refcount_dec_and_test(&k->refcount)) { release(k); return 1; }
    return 0;
}
static inline int kref_put_mutex(struct kref *k, void (*release)(struct kref *k), struct mutex *m)
{
    if (refcount_dec_not_one(&k->refcount)) return 0;
    mutex_lock(m);
    if (refcount_dec_and_test(&k->refcount)) { release(k); return 1; }  /* release unlocks */
    mutex_unlock(m);
    return 0;
}
static inline int kref_put_lock(struct kref *k, void (*release)(struct kref *k), spinlock_t *l)
{
    if (refcount_dec_not_one(&k->refcount)) return 0;
    spin_lock(l);
    if (refcount_dec_and_test(&k->refcount)) { release(k); return 1; }  /* release unlocks */
    spin_unlock(l);
    return 0;
}
#endif
