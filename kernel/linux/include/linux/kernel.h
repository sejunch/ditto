/*
 * linux/kernel.h: the everyday helpers (rounding, sizes, number parsing,
 * formatting) and the headers Linux code expects with them.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_KERNEL_H
#define _LKPI_LINUX_KERNEL_H
#include <stdarg.h>
#include <linux/types.h>
#include <linux/compiler.h>
#include <linux/limits.h>
#include <linux/minmax.h>
#include <linux/printk.h>
#include <linux/bug.h>
#include <linux/err.h>
#include <linux/math64.h>
#include <linux/log2.h>
#include <linux/byteorder.h>
#include <linux/kstrtox.h>
#include <linux/instruction_pointer.h>
#include <linux/list.h>             /* Linux has it here by way of other headers */

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]) + __must_be_array(a))

#define __ALIGN_KERNEL_MASK(x, mask) (((x) + (mask)) & ~(mask))
#define __ALIGN_KERNEL(x, a)    __ALIGN_KERNEL_MASK(x, (typeof(x))(a) - 1)
#define ALIGN(x, a)             __ALIGN_KERNEL((x), (a))
#define ALIGN_DOWN(x, a)        ((x) & ~((typeof(x))(a) - 1))
#define __ALIGN_MASK(x, mask)   __ALIGN_KERNEL_MASK((x), (mask))
#define PTR_ALIGN(p, a)         ((typeof(p))ALIGN((unsigned long)(p), (a)))
#define PTR_ALIGN_DOWN(p, a)    ((typeof(p))ALIGN_DOWN((unsigned long)(p), (a)))
#define IS_ALIGNED(x, a)        (((x) & ((typeof(x))(a) - 1)) == 0)
#define DIV_ROUND_UP(n, d)      (((n) + (d) - 1) / (d))
#define DIV_ROUND_DOWN(n, d)    ((n) / (d))
#define DIV_ROUND_CLOSEST(x, d) ({ typeof(x) __x = (x); typeof(d) __d = (d); \
        (((typeof(x))-1) > 0 || ((typeof(d))-1) > 0 || ((__x) > 0) == ((__d) > 0)) ? \
        (((__x) + ((__d) / 2)) / (__d)) : (((__x) - ((__d) / 2)) / (__d)); })
#define DIV_ROUND_CLOSEST_ULL(x, d) ({ unsigned long long __x = (x); unsigned long long __d = (d); (__x + __d / 2) / __d; })
#define __round_mask(x, y)      ((__typeof__(x))((y) - 1))
#define round_up(x, y)          ((((x) - 1) | __round_mask(x, y)) + 1)
#define round_down(x, y)        ((x) & ~__round_mask(x, y))
#define roundup(x, y)           ({ typeof(y) __y = (y); (((x) + (__y - 1)) / __y) * __y; })
#define rounddown(x, y)         ({ typeof(x) __x = (x); __x - (__x % (y)); })
#define mult_frac(x, n, d)      ({ typeof(x) __q = (x) / (d); typeof(x) __r = (x) % (d); __q * (n) + __r * (n) / (d); })
#define upper_32_bits(n)        ((u32)(((n) >> 16) >> 16))
#define lower_32_bits(n)        ((u32)((n) & 0xffffffff))
#define upper_16_bits(n)        ((u16)((n) >> 16))
#define lower_16_bits(n)        ((u16)((n) & 0xffff))
#define abs(x) ({ typeof(x) __v = (x); __v < 0 ? -__v : __v; })
#define FIELD_SIZEOF(t, f)      (sizeof(((t *)0)->f))
#define REPEAT_BYTE(x)          ((~0ul / 0xff) * (x))
#define SZ_1K   0x00000400
#define SZ_4K   0x00001000
#define SZ_64K  0x00010000
#define SZ_1M   0x00100000
#define SZ_2M   0x00200000
#define SZ_16M  0x01000000
#define SZ_256M 0x10000000
#define SZ_1G   0x40000000
#define SZ_4G   0x100000000ULL

/* Formatting (Ditto's formatter: no %p extensions such as %pS yet). */
__printf(3, 4) int lkpi_snprintf(char *buf, size_t size, const char *fmt, ...);
int lkpi_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
__printf(3, 4) int lkpi_scnprintf(char *buf, size_t size, const char *fmt, ...);
int lkpi_vscnprintf(char *buf, size_t size, const char *fmt, va_list ap);
__printf(2, 3) int lkpi_sprintf(char *buf, const char *fmt, ...);
__printf(2, 3) char *lkpi_kasprintf(gfp_t gfp, const char *fmt, ...);
char *lkpi_kvasprintf(gfp_t gfp, const char *fmt, va_list ap);
#define snprintf   lkpi_snprintf
#define vsnprintf  lkpi_vsnprintf
#define scnprintf  lkpi_scnprintf
#define vscnprintf lkpi_vscnprintf
#define sprintf    lkpi_sprintf
#define kasprintf  lkpi_kasprintf
#define kvasprintf lkpi_kvasprintf
/* sscanf: %d %i %u %x %o %ld %lu %lx %lld %llu %llx %hhx %s %c %n, field widths,
 * * (assign nothing), literal text and white space (kernel/linux/lib.c). */
__attribute__((format(scanf, 2, 3))) int lkpi_sscanf(const char *str, const char *fmt, ...);
int lkpi_vsscanf(const char *str, const char *fmt, va_list ap);
#define sscanf lkpi_sscanf
#define vsscanf lkpi_vsscanf
static inline int vsprintf(char *buf, const char *fmt, va_list ap) { return lkpi_vsnprintf(buf, INT_MAX, fmt, ap); }

/* Context and scheduling helpers that Linux keeps here. */
#include <linux/preempt.h>
int lkpi_cond_resched(void);
#define cond_resched() lkpi_cond_resched()
void lkpi_might_sleep(const char *file, int line);
#define might_sleep() lkpi_might_sleep(__FILE__, __LINE__)
#define might_sleep_if(cond) do { if (cond) might_sleep(); } while (0)
#define might_fault() do { } while (0)
#define might_resched() do { } while (0)
#define sched_annotate_sleep() do { } while (0)
#define lockdep_assert_irqs_disabled() do { } while (0)

enum system_states { SYSTEM_BOOTING, SYSTEM_SCHEDULING, SYSTEM_RUNNING, SYSTEM_HALT, SYSTEM_POWER_OFF, SYSTEM_RESTART };
#define system_state SYSTEM_RUNNING
#define oops_in_progress 0
__noreturn __printf(1, 2) void lkpi_panic(const char *fmt, ...);
#define panic(fmt, ...) lkpi_panic(fmt, ##__VA_ARGS__)
#define add_taint(flag, lockdep_ok) do { } while (0)
#define TAINT_WARN 9
#define TAINT_PROPRIETARY_MODULE 0
#define LOCKDEP_STILL_OK 0
#endif
