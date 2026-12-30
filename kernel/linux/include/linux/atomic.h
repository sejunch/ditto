/*
 * linux/atomic.h: atomic_t, atomic64_t and atomic_long_t, cmpxchg and the
 * memory barriers, on the compiler's __atomic builtins.
 *
 * Every value-returning operation is fully ordered and the void ones are
 * relaxed, as in Linux; the _relaxed/_acquire/_release forms are the
 * fully ordered ones (stronger is allowed).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_ATOMIC_H
#define _LKPI_LINUX_ATOMIC_H
#include <linux/types.h>
#include <linux/compiler.h>
#include <asm/barrier.h>

#define ATOMIC_INIT(i)   { (i) }
#define ATOMIC64_INIT(i) { (i) }
#define ATOMIC_LONG_INIT(i) ATOMIC64_INIT(i)

#define __LKPI_ATOMIC_OPS(pfx, atype, vtype)                                          \
static inline vtype pfx##_read(const atype *v) { return __atomic_load_n(&v->counter, __ATOMIC_RELAXED); } \
static inline vtype pfx##_read_acquire(const atype *v) { return __atomic_load_n(&v->counter, __ATOMIC_ACQUIRE); } \
static inline void pfx##_set(atype *v, vtype i) { __atomic_store_n(&v->counter, i, __ATOMIC_RELAXED); } \
static inline void pfx##_set_release(atype *v, vtype i) { __atomic_store_n(&v->counter, i, __ATOMIC_RELEASE); } \
static inline void pfx##_add(vtype i, atype *v) { __atomic_fetch_add(&v->counter, i, __ATOMIC_RELAXED); } \
static inline void pfx##_sub(vtype i, atype *v) { __atomic_fetch_sub(&v->counter, i, __ATOMIC_RELAXED); } \
static inline void pfx##_inc(atype *v) { pfx##_add(1, v); }                                 \
static inline void pfx##_dec(atype *v) { pfx##_sub(1, v); }                                 \
static inline void pfx##_and(vtype i, atype *v) { __atomic_fetch_and(&v->counter, i, __ATOMIC_RELAXED); } \
static inline void pfx##_or(vtype i, atype *v) { __atomic_fetch_or(&v->counter, i, __ATOMIC_RELAXED); } \
static inline void pfx##_xor(vtype i, atype *v) { __atomic_fetch_xor(&v->counter, i, __ATOMIC_RELAXED); } \
static inline void pfx##_andnot(vtype i, atype *v) { __atomic_fetch_and(&v->counter, ~i, __ATOMIC_RELAXED); } \
static inline vtype pfx##_add_return(vtype i, atype *v) { return __atomic_add_fetch(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_sub_return(vtype i, atype *v) { return __atomic_sub_fetch(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_inc_return(atype *v) { return pfx##_add_return(1, v); }           \
static inline vtype pfx##_dec_return(atype *v) { return pfx##_sub_return(1, v); }           \
static inline vtype pfx##_fetch_add(vtype i, atype *v) { return __atomic_fetch_add(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_fetch_sub(vtype i, atype *v) { return __atomic_fetch_sub(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_fetch_inc(atype *v) { return pfx##_fetch_add(1, v); }             \
static inline vtype pfx##_fetch_dec(atype *v) { return pfx##_fetch_sub(1, v); }             \
static inline vtype pfx##_fetch_and(vtype i, atype *v) { return __atomic_fetch_and(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_fetch_or(vtype i, atype *v) { return __atomic_fetch_or(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_fetch_xor(vtype i, atype *v) { return __atomic_fetch_xor(&v->counter, i, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_fetch_andnot(vtype i, atype *v) { return __atomic_fetch_and(&v->counter, ~i, __ATOMIC_SEQ_CST); } \
static inline bool pfx##_sub_and_test(vtype i, atype *v) { return pfx##_sub_return(i, v) == 0; } \
static inline bool pfx##_dec_and_test(atype *v) { return pfx##_dec_return(v) == 0; }        \
static inline bool pfx##_inc_and_test(atype *v) { return pfx##_inc_return(v) == 0; }        \
static inline bool pfx##_add_negative(vtype i, atype *v) { return pfx##_add_return(i, v) < 0; } \
static inline vtype pfx##_xchg(atype *v, vtype n) { return __atomic_exchange_n(&v->counter, n, __ATOMIC_SEQ_CST); } \
static inline vtype pfx##_cmpxchg(atype *v, vtype o, vtype n)                                \
{ __atomic_compare_exchange_n(&v->counter, &o, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; } \
static inline bool pfx##_try_cmpxchg(atype *v, vtype *o, vtype n)                            \
{ return __atomic_compare_exchange_n(&v->counter, o, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); } \
/* Add a unless the value is u; returns the old value. */                                   \
static inline vtype pfx##_fetch_add_unless(atype *v, vtype a, vtype u)                      \
{ vtype c = pfx##_read(v); do { if (c == u) break; } while (!pfx##_try_cmpxchg(v, &c, c + a)); return c; } \
static inline bool pfx##_add_unless(atype *v, vtype a, vtype u) { return pfx##_fetch_add_unless(v, a, u) != u; } \
static inline bool pfx##_inc_not_zero(atype *v) { return pfx##_add_unless(v, 1, 0); }       \
static inline vtype pfx##_dec_if_positive(atype *v)                                          \
{ vtype c = pfx##_read(v), d; do { d = c - 1; if (d < 0) break; } while (!pfx##_try_cmpxchg(v, &c, d)); return d; } \
static inline bool pfx##_inc_unless_negative(atype *v)                                       \
{ vtype c = pfx##_read(v); do { if (c < 0) return false; } while (!pfx##_try_cmpxchg(v, &c, c + 1)); return true; } \
static inline bool pfx##_dec_unless_positive(atype *v)                                       \
{ vtype c = pfx##_read(v); do { if (c > 0) return false; } while (!pfx##_try_cmpxchg(v, &c, c - 1)); return true; }

__LKPI_ATOMIC_OPS(atomic, atomic_t, int)
__LKPI_ATOMIC_OPS(atomic64, atomic64_t, s64)
__LKPI_ATOMIC_OPS(atomic_long, atomic_long_t, s64)

#define atomic_add_return_relaxed   atomic_add_return
#define atomic_inc_return_relaxed   atomic_inc_return
#define atomic_dec_return_relaxed   atomic_dec_return
#define atomic_cmpxchg_relaxed      atomic_cmpxchg
#define atomic_cmpxchg_acquire      atomic_cmpxchg
#define atomic_cmpxchg_release      atomic_cmpxchg
#define atomic_xchg_relaxed         atomic_xchg
#define atomic_fetch_add_relaxed    atomic_fetch_add
#define atomic_fetch_or_relaxed     atomic_fetch_or
#define atomic_try_cmpxchg_acquire  atomic_try_cmpxchg
#define atomic_try_cmpxchg_release  atomic_try_cmpxchg
#define atomic_try_cmpxchg_relaxed  atomic_try_cmpxchg
#define atomic64_add_return_relaxed atomic64_add_return
#define atomic64_inc_return_relaxed atomic64_inc_return
#define atomic64_cmpxchg_relaxed    atomic64_cmpxchg
#define atomic64_xchg_relaxed       atomic64_xchg
#define atomic64_fetch_add_relaxed  atomic64_fetch_add
#define atomic_long_cmpxchg_relaxed atomic_long_cmpxchg
#define atomic_long_cmpxchg_acquire atomic_long_cmpxchg
#define atomic_long_cmpxchg_release atomic_long_cmpxchg
#define atomic_long_try_cmpxchg_acquire atomic_long_try_cmpxchg
#define atomic_long_try_cmpxchg_release atomic_long_try_cmpxchg

/* Plain variables. */
#define xchg(ptr, v) __atomic_exchange_n((ptr), (v), __ATOMIC_SEQ_CST)
#define cmpxchg(ptr, o, n) ({ typeof(*(ptr)) __o = (o);                                    \
        __atomic_compare_exchange_n((ptr), &__o, (n), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); __o; })
#define try_cmpxchg(ptr, po, n) \
        __atomic_compare_exchange_n((ptr), (po), (n), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#define cmpxchg64(ptr, o, n)  cmpxchg(ptr, o, n)
#define cmpxchg_relaxed(ptr, o, n) cmpxchg(ptr, o, n)
#define cmpxchg_acquire(ptr, o, n) cmpxchg(ptr, o, n)
#define cmpxchg_release(ptr, o, n) cmpxchg(ptr, o, n)
#define xchg_relaxed(ptr, v) xchg(ptr, v)
#define xchg_acquire(ptr, v) xchg(ptr, v)
#define xchg_release(ptr, v) xchg(ptr, v)
#define cmpxchg_local(ptr, o, n) cmpxchg(ptr, o, n)
#endif
