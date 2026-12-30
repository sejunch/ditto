/*
 * linux/bitops.h: bit operations on unsigned long arrays.  set_bit,
 * clear_bit and the test_and_ forms are atomic; the __ forms are not.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_BITOPS_H
#define _LKPI_LINUX_BITOPS_H
#include <linux/types.h>
#include <linux/bits.h>
#include <asm/barrier.h>

#define BITS_TO_LONGS(nr)  (((nr) + BITS_PER_LONG - 1) / BITS_PER_LONG)
#define BITS_TO_U64(nr)    (((nr) + 63) / 64)
#define BITS_TO_U32(nr)    (((nr) + 31) / 32)
#define BITS_TO_BYTES(nr)  (((nr) + 7) / 8)

static inline void set_bit(long nr, volatile unsigned long *addr)
{ __atomic_fetch_or(&addr[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_RELAXED); }
static inline void clear_bit(long nr, volatile unsigned long *addr)
{ __atomic_fetch_and(&addr[BIT_WORD(nr)], ~BIT_MASK(nr), __ATOMIC_RELAXED); }
static inline void change_bit(long nr, volatile unsigned long *addr)
{ __atomic_fetch_xor(&addr[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_RELAXED); }
static inline bool test_and_set_bit(long nr, volatile unsigned long *addr)
{ return __atomic_fetch_or(&addr[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_SEQ_CST) & BIT_MASK(nr); }
static inline bool test_and_clear_bit(long nr, volatile unsigned long *addr)
{ return __atomic_fetch_and(&addr[BIT_WORD(nr)], ~BIT_MASK(nr), __ATOMIC_SEQ_CST) & BIT_MASK(nr); }
static inline bool test_and_change_bit(long nr, volatile unsigned long *addr)
{ return __atomic_fetch_xor(&addr[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_SEQ_CST) & BIT_MASK(nr); }
static inline bool test_and_set_bit_lock(long nr, volatile unsigned long *addr) { return test_and_set_bit(nr, addr); }
static inline void clear_bit_unlock(long nr, volatile unsigned long *addr)
{ __atomic_fetch_and(&addr[BIT_WORD(nr)], ~BIT_MASK(nr), __ATOMIC_RELEASE); }
static inline void __clear_bit_unlock(long nr, volatile unsigned long *addr) { clear_bit_unlock(nr, addr); }

static inline void __set_bit(long nr, volatile unsigned long *addr) { addr[BIT_WORD(nr)] |= BIT_MASK(nr); }
static inline void __clear_bit(long nr, volatile unsigned long *addr) { addr[BIT_WORD(nr)] &= ~BIT_MASK(nr); }
static inline void __change_bit(long nr, volatile unsigned long *addr) { addr[BIT_WORD(nr)] ^= BIT_MASK(nr); }
static inline bool __test_and_set_bit(long nr, volatile unsigned long *addr)
{ unsigned long m = BIT_MASK(nr), old = addr[BIT_WORD(nr)]; addr[BIT_WORD(nr)] = old | m; return old & m; }
static inline bool __test_and_clear_bit(long nr, volatile unsigned long *addr)
{ unsigned long m = BIT_MASK(nr), old = addr[BIT_WORD(nr)]; addr[BIT_WORD(nr)] = old & ~m; return old & m; }
static inline bool __test_and_change_bit(long nr, volatile unsigned long *addr)
{ unsigned long m = BIT_MASK(nr), old = addr[BIT_WORD(nr)]; addr[BIT_WORD(nr)] = old ^ m; return old & m; }
static inline bool test_bit(long nr, const volatile unsigned long *addr)
{ return 1UL & (__atomic_load_n(&addr[BIT_WORD(nr)], __ATOMIC_RELAXED) >> (nr & (BITS_PER_LONG - 1))); }
static inline bool test_bit_acquire(long nr, const volatile unsigned long *addr)
{ return 1UL & (__atomic_load_n(&addr[BIT_WORD(nr)], __ATOMIC_ACQUIRE) >> (nr & (BITS_PER_LONG - 1))); }
#define assign_bit(nr, addr, value) ((value) ? set_bit((nr), (addr)) : clear_bit((nr), (addr)))
#define __assign_bit(nr, addr, value) ((value) ? __set_bit((nr), (addr)) : __clear_bit((nr), (addr)))

/* ffs/fls count from 1 (0 for no bit); __ffs/__fls from 0 (undefined for 0). */
static inline int ffs(int x) { return __builtin_ffs(x); }
static inline int fls(unsigned int x) { return x ? 32 - __builtin_clz(x) : 0; }
static inline int fls64(u64 x) { return x ? 64 - __builtin_clzll(x) : 0; }
static inline int fls_long(unsigned long x) { return fls64(x); }
static inline unsigned long __ffs(unsigned long w) { return (unsigned long)__builtin_ctzl(w); }
static inline unsigned long __fls(unsigned long w) { return 63 - (unsigned long)__builtin_clzl(w); }
static inline unsigned long __ffs64(u64 w) { return (unsigned long)__builtin_ctzll(w); }
static inline unsigned long ffz(unsigned long w) { return __ffs(~w); }
static inline unsigned int hweight8(unsigned int w) { return (unsigned int)__builtin_popcount(w & 0xff); }
static inline unsigned int hweight16(unsigned int w) { return (unsigned int)__builtin_popcount(w & 0xffff); }
static inline unsigned int hweight32(unsigned int w) { return (unsigned int)__builtin_popcount(w); }
static inline unsigned long hweight64(u64 w) { return (unsigned long)__builtin_popcountll(w); }
static inline unsigned long hweight_long(unsigned long w) { return (unsigned long)__builtin_popcountl(w); }
static inline u32 rol32(u32 w, unsigned int s) { return (w << (s & 31)) | (w >> ((-s) & 31)); }
static inline u32 ror32(u32 w, unsigned int s) { return (w >> (s & 31)) | (w << ((-s) & 31)); }
static inline u64 rol64(u64 w, unsigned int s) { return (w << (s & 63)) | (w >> ((-s) & 63)); }
static inline u64 ror64(u64 w, unsigned int s) { return (w >> (s & 63)) | (w << ((-s) & 63)); }
static inline unsigned long get_count_order_long(unsigned long n) { return n ? (unsigned long)fls_long(n - 1) : (unsigned long)-1; }
static inline int get_count_order(unsigned int n) { return n ? fls(n - 1) : -1; }
#define sign_extend32(value, index) ((s32)((u32)(value) << (31 - (index))) >> (31 - (index)))
#define sign_extend64(value, index) ((s64)((u64)(value) << (63 - (index))) >> (63 - (index)))

#include <linux/find.h>
#endif
