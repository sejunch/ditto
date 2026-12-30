/* linux/log2.h: integer logarithms and powers of two.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_LOG2_H
#define _LKPI_LINUX_LOG2_H
#include <linux/types.h>

static inline __attribute_const__ int __ilog2_u32(u32 n) { return 31 - __builtin_clz(n); }
static inline __attribute_const__ int __ilog2_u64(u64 n) { return 63 - __builtin_clzll(n); }
/* ilog2(0) is -1 at run time, as Linux's fls-based one. */
#define ilog2(n) ((n) == 0 ? -1 : (int)(sizeof(n) <= 4 ? __ilog2_u32((u32)(n)) : __ilog2_u64((u64)(n))))
static inline __attribute_const__ bool is_power_of_2(unsigned long n) { return n != 0 && ((n & (n - 1)) == 0); }
static inline __attribute_const__ unsigned long __roundup_pow_of_two(unsigned long n)
{ return n <= 1 ? 1 : 1UL << (64 - __builtin_clzl(n - 1)); }
static inline __attribute_const__ unsigned long __rounddown_pow_of_two(unsigned long n)
{ return 1UL << (63 - __builtin_clzl(n)); }
#define roundup_pow_of_two(n)   __roundup_pow_of_two(n)
#define rounddown_pow_of_two(n) __rounddown_pow_of_two(n)
#define order_base_2(n) ((n) > 1 ? ilog2((n) - 1) + 1 : 0)
#define const_ilog2(n) ilog2(n)
#endif
