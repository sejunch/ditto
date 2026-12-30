/* linux/minmax.h: type-careful min, max and clamp.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_MINMAX_H
#define _LKPI_LINUX_MINMAX_H
#include <linux/compiler.h>

#define __lkpi_cmp(op, x, y) ({ typeof(x) __x = (x); typeof(y) __y = (y);; __x op __y ? __x : __y; })
#define min(x, y)       __lkpi_cmp(<, x, y)
#define max(x, y)       __lkpi_cmp(>, x, y)
#define min_t(t, x, y)  ({ t __x = (x); t __y = (y); __x < __y ? __x : __y; })
#define max_t(t, x, y)  ({ t __x = (x); t __y = (y); __x > __y ? __x : __y; })
#define umin(x, y)      min_t(unsigned long long, x, y)
#define umax(x, y)      max_t(unsigned long long, x, y)
#define min3(x, y, z)   min((typeof(x))min(x, y), z)
#define max3(x, y, z)   max((typeof(x))max(x, y), z)
#define min_not_zero(x, y) ({ typeof(x) __a = (x); typeof(y) __b = (y); \
        __a == 0 ? __b : (__b == 0 ? __a : min(__a, __b)); })
#define clamp(v, lo, hi)      min((typeof(v))max(v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define clamp_val(v, lo, hi)  clamp_t(typeof(v), v, lo, hi)
#define swap(a, b) do { typeof(a) __t = (a); (a) = (b); (b) = __t; } while (0)
#endif
