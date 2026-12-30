/* linux/kstrtox.h: number parsing.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_KSTRTOX_H
#define _LKPI_LINUX_KSTRTOX_H
#include <linux/types.h>

/* 0 or -EINVAL / -ERANGE; one trailing newline is allowed, as in Linux. */
int lkpi_kstrtoull(const char *s, unsigned int base, unsigned long long *res);
int lkpi_kstrtoll(const char *s, unsigned int base, long long *res);
int lkpi_kstrtobool(const char *s, bool *res);
unsigned long long lkpi_simple_strtoull(const char *cp, char **endp, unsigned int base);
long long lkpi_simple_strtoll(const char *cp, char **endp, unsigned int base);

static inline int kstrtoull(const char *s, unsigned int base, unsigned long long *res) { return lkpi_kstrtoull(s, base, res); }
static inline int kstrtoll(const char *s, unsigned int base, long long *res) { return lkpi_kstrtoll(s, base, res); }
#define __LKPI_KSTRTO_U(name, type, maxv) \
static inline int name(const char *s, unsigned int base, type *res) { \
    unsigned long long v; int r = lkpi_kstrtoull(s, base, &v); \
    if (r) return r; if (v > (maxv)) return -34; *res = (type)v; return 0; }
#define __LKPI_KSTRTO_S(name, type, minv, maxv) \
static inline int name(const char *s, unsigned int base, type *res) { \
    long long v; int r = lkpi_kstrtoll(s, base, &v); \
    if (r) return r; if (v < (minv) || v > (maxv)) return -34; *res = (type)v; return 0; }
__LKPI_KSTRTO_U(kstrtoul, unsigned long, ~0UL)
__LKPI_KSTRTO_U(kstrtouint, unsigned int, ~0U)
__LKPI_KSTRTO_U(kstrtou64, u64, ~0ULL)
__LKPI_KSTRTO_U(kstrtou32, u32, 0xffffffffULL)
__LKPI_KSTRTO_U(kstrtou16, u16, 0xffffULL)
__LKPI_KSTRTO_U(kstrtou8, u8, 0xffULL)
__LKPI_KSTRTO_S(kstrtol, long, (long)(-(~0UL >> 1) - 1), (long)(~0UL >> 1))
__LKPI_KSTRTO_S(kstrtoint, int, -2147483647 - 1, 2147483647)
__LKPI_KSTRTO_S(kstrtos64, s64, (-9223372036854775807LL - 1), 9223372036854775807LL)
__LKPI_KSTRTO_S(kstrtos32, s32, -2147483647 - 1, 2147483647)
__LKPI_KSTRTO_S(kstrtos16, s16, -32768, 32767)
__LKPI_KSTRTO_S(kstrtos8, s8, -128, 127)
static inline int kstrtobool(const char *s, bool *res) { return lkpi_kstrtobool(s, res); }
static inline unsigned long simple_strtoul(const char *cp, char **endp, unsigned int base) { return lkpi_simple_strtoull(cp, endp, base); }
static inline long simple_strtol(const char *cp, char **endp, unsigned int base) { return lkpi_simple_strtoll(cp, endp, base); }
static inline unsigned long long simple_strtoull(const char *cp, char **endp, unsigned int base) { return lkpi_simple_strtoull(cp, endp, base); }
static inline long long simple_strtoll(const char *cp, char **endp, unsigned int base) { return lkpi_simple_strtoll(cp, endp, base); }
#endif
