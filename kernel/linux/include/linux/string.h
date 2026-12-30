/*
 * linux/string.h: string and memory helpers.  The C library names that
 * Ditto's kernel has (memcpy, strlen, ...) are Ditto's own functions;
 * the rest are lkpi_* functions under their Linux names.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_STRING_H
#define _LKPI_LINUX_STRING_H
#include <linux/types.h>
#include <linux/err.h>
#include <stdarg.h>

/* Ditto's (kernel/lib/string.c) */
void *memcpy(void *restrict dst, const void *restrict src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
size_t strlcpy(char *dst, const char *src, size_t size);
size_t strlcat(char *dst, const char *src, size_t size);
char *strstr(const char *hay, const char *needle);

/* linuxkpi (kernel/linux/lib.c) */
char *lkpi_strcpy(char *dst, const char *src);
char *lkpi_strncpy(char *dst, const char *src, size_t n);
char *lkpi_strcat(char *dst, const char *src);
char *lkpi_strncat(char *dst, const char *src, size_t n);
ssize_t lkpi_strscpy(char *dst, const char *src, size_t size);
ssize_t lkpi_strscpy_pad(char *dst, const char *src, size_t size);
char *lkpi_strsep(char **s, const char *ct);
size_t lkpi_strspn(const char *s, const char *accept);
size_t lkpi_strcspn(const char *s, const char *reject);
char *lkpi_strpbrk(const char *s, const char *ct);
char *lkpi_strnchr(const char *s, size_t n, int c);
char *lkpi_strnstr(const char *s1, const char *s2, size_t len);
int lkpi_strcasecmp(const char *a, const char *b);
int lkpi_strncasecmp(const char *a, const char *b, size_t n);
char *lkpi_skip_spaces(const char *s);
char *lkpi_strim(char *s);
void *lkpi_memchr_inv(const void *s, int c, size_t n);
bool lkpi_sysfs_streq(const char *a, const char *b);
int lkpi_match_string(const char *const *array, size_t n, const char *string);

static inline char *strcpy(char *d, const char *s) { return lkpi_strcpy(d, s); }
static inline char *strncpy(char *d, const char *s, size_t n) { return lkpi_strncpy(d, s, n); }
static inline char *strcat(char *d, const char *s) { return lkpi_strcat(d, s); }
static inline char *strncat(char *d, const char *s, size_t n) { return lkpi_strncat(d, s, n); }
#define strscpy(dst, src, ...) lkpi_strscpy(dst, src, __lkpi_strscpy_size(dst, ##__VA_ARGS__))
#define strscpy_pad(dst, src, ...) lkpi_strscpy_pad(dst, src, __lkpi_strscpy_size(dst, ##__VA_ARGS__))
#define __lkpi_strscpy_size(dst, ...) __lkpi_strscpy_size_(dst, ##__VA_ARGS__, sizeof(dst))
#define __lkpi_strscpy_size_(dst, size, ...) (size)
#define sized_strscpy(d, s, n) lkpi_strscpy(d, s, n)
static inline char *strsep(char **s, const char *ct) { return lkpi_strsep(s, ct); }
static inline size_t strspn(const char *s, const char *a) { return lkpi_strspn(s, a); }
static inline size_t strcspn(const char *s, const char *r) { return lkpi_strcspn(s, r); }
static inline char *strpbrk(const char *s, const char *ct) { return lkpi_strpbrk(s, ct); }
static inline char *strnchr(const char *s, size_t n, int c) { return lkpi_strnchr(s, n, c); }
static inline char *strnstr(const char *a, const char *b, size_t n) { return lkpi_strnstr(a, b, n); }
static inline int strcasecmp(const char *a, const char *b) { return lkpi_strcasecmp(a, b); }
static inline int strncasecmp(const char *a, const char *b, size_t n) { return lkpi_strncasecmp(a, b, n); }
static inline char *skip_spaces(const char *s) { return lkpi_skip_spaces(s); }
static inline char *strim(char *s) { return lkpi_strim(s); }
static inline char *strstrip(char *s) { return lkpi_strim(s); }
static inline void *memchr_inv(const void *s, int c, size_t n) { return lkpi_memchr_inv(s, c, n); }
static inline bool sysfs_streq(const char *a, const char *b) { return lkpi_sysfs_streq(a, b); }
static inline int match_string(const char *const *a, size_t n, const char *s) { return lkpi_match_string(a, n, s); }
#define sysfs_match_string(a, s) match_string(a, ARRAY_SIZE(a), s)
static inline size_t str_has_prefix(const char *s, const char *prefix)
{ size_t n = strlen(prefix); return strncmp(s, prefix, n) == 0 ? n : 0; }
static inline bool strstarts(const char *s, const char *prefix)
{ return strncmp(s, prefix, strlen(prefix)) == 0; }
static inline void memzero_explicit(void *s, size_t n) { memset(s, 0, n); barrier_data(s); }
static inline void *memset32(u32 *s, u32 v, size_t n) { for (size_t i = 0; i < n; i++) s[i] = v; return s; }
static inline void *memset64(u64 *s, u64 v, size_t n) { for (size_t i = 0; i < n; i++) s[i] = v; return s; }
static inline const char *str_yes_no(bool v) { return v ? "yes" : "no"; }
static inline const char *str_on_off(bool v) { return v ? "on" : "off"; }
static inline const char *str_enabled_disabled(bool v) { return v ? "enabled" : "disabled"; }
static inline const char *str_true_false(bool v) { return v ? "true" : "false"; }

/* the heap ones: linux/slab.h's gfp flags */
char *lkpi_kstrdup(const char *s, gfp_t gfp);
char *lkpi_kstrndup(const char *s, size_t max, gfp_t gfp);
void *lkpi_kmemdup(const void *p, size_t n, gfp_t gfp);
static inline char *kstrdup(const char *s, gfp_t gfp) { return lkpi_kstrdup(s, gfp); }
static inline const char *kstrdup_const(const char *s, gfp_t gfp) { return lkpi_kstrdup(s, gfp); }
static inline char *kstrndup(const char *s, size_t max, gfp_t gfp) { return lkpi_kstrndup(s, max, gfp); }
static inline void *kmemdup(const void *p, size_t n, gfp_t gfp) { return lkpi_kmemdup(p, n, gfp); }
static inline char *kmemdup_nul(const char *s, size_t n, gfp_t gfp) { return lkpi_kstrndup(s, n, gfp); }
#endif
