/* linux/math64.h and asm/div64.h: 64-bit division helpers.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_MATH64_H
#define _LKPI_LINUX_MATH64_H
#include <linux/types.h>

/* do_div(n, base): n becomes n / base; the value is the remainder. */
#define do_div(n, base) ({ u32 __base = (base); u32 __rem = (u32)((n) % __base); (n) = (n) / __base; __rem; })

static inline u64 div_u64_rem(u64 dividend, u32 divisor, u32 *remainder)
{ *remainder = (u32)(dividend % divisor); return dividend / divisor; }
static inline s64 div_s64_rem(s64 dividend, s32 divisor, s32 *remainder)
{ *remainder = (s32)(dividend % divisor); return dividend / divisor; }
static inline u64 div64_u64_rem(u64 dividend, u64 divisor, u64 *remainder)
{ *remainder = dividend % divisor; return dividend / divisor; }
static inline u64 div_u64(u64 dividend, u32 divisor) { return dividend / divisor; }
static inline s64 div_s64(s64 dividend, s32 divisor) { return dividend / divisor; }
static inline u64 div64_u64(u64 dividend, u64 divisor) { return dividend / divisor; }
static inline s64 div64_s64(s64 dividend, s64 divisor) { return dividend / divisor; }
static inline u64 div64_ul(u64 dividend, unsigned long divisor) { return dividend / divisor; }
static inline u64 mul_u64_u32_div(u64 a, u32 mul, u32 divisor)
{ return (u64)(((unsigned __int128)a * mul) / divisor); }
static inline u64 mul_u64_u64_div_u64(u64 a, u64 mul, u64 divisor)
{ return (u64)(((unsigned __int128)a * mul) / divisor); }
#define DIV64_U64_ROUND_UP(ll, d) ({ u64 __d = (d); div64_u64((ll) + __d - 1, __d); })
#define DIV_ROUND_UP_ULL(ll, d) ({ unsigned long long __d = (d); ((ll) + __d - 1) / __d; })
#define DIV_ROUND_DOWN_ULL(ll, d) ((unsigned long long)(ll) / (d))
#endif
