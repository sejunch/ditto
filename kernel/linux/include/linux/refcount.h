/*
 * linux/refcount.h: reference counts that saturate instead of wrapping.
 * A count that would overflow, or a decrement or increment from zero,
 * warns and leaves the count at REFCOUNT_SATURATED, so the object leaks
 * instead of being freed twice.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_REFCOUNT_H
#define _LKPI_LINUX_REFCOUNT_H
#include <linux/atomic.h>
#include <linux/limits.h>

typedef struct refcount_struct { atomic_t refs; } refcount_t;
#define REFCOUNT_INIT(n)    { .refs = ATOMIC_INIT(n) }
#define REFCOUNT_MAX        INT_MAX
#define REFCOUNT_SATURATED  (INT_MIN / 2)

void lkpi_refcount_warn_saturate(refcount_t *r, const char *what);

static inline void refcount_set(refcount_t *r, int n) { atomic_set(&r->refs, n); }
static inline unsigned int refcount_read(const refcount_t *r) { return (unsigned int)atomic_read(&r->refs); }

static inline bool refcount_add_not_zero(int i, refcount_t *r)
{
    int old = atomic_read(&r->refs);
    do {
        if (!old) return false;
        if (old < 0) { lkpi_refcount_warn_saturate(r, "add on a saturated count"); return true; }
    } while (!atomic_try_cmpxchg(&r->refs, &old, old + i));
    if (old + i < 0) lkpi_refcount_warn_saturate(r, "addition overflowed");
    return true;
}
static inline bool refcount_inc_not_zero(refcount_t *r) { return refcount_add_not_zero(1, r); }
static inline void refcount_add(int i, refcount_t *r)
{
    int old = atomic_fetch_add(i, &r->refs);
    if (old == 0) lkpi_refcount_warn_saturate(r, "addition on 0; use-after-free");
    else if (old < 0 || old + i < 0) lkpi_refcount_warn_saturate(r, "addition overflowed");
}
static inline void refcount_inc(refcount_t *r) { refcount_add(1, r); }
static inline bool refcount_sub_and_test(int i, refcount_t *r)
{
    int old = atomic_fetch_sub(i, &r->refs);
    if (old == i) return true;
    if (old < 0 || old - i < 0) { lkpi_refcount_warn_saturate(r, "underflow; use-after-free"); return false; }
    return false;
}
static inline bool refcount_dec_and_test(refcount_t *r) { return refcount_sub_and_test(1, r); }
static inline void refcount_dec(refcount_t *r)
{
    if (refcount_dec_and_test(r)) lkpi_refcount_warn_saturate(r, "decrement hit 0; leaking memory");
}
static inline bool refcount_dec_not_one(refcount_t *r)
{
    int old = atomic_read(&r->refs);
    do {
        if (old < 0) return true;
        if (old == 1) return false;
    } while (!atomic_try_cmpxchg(&r->refs, &old, old - 1));
    return true;
}
#endif
