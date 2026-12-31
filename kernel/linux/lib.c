/*
 * lib.c: the linuxkpi's printing, BUG/WARN, string, number-parsing,
 * bitmap and module-parameter helpers.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/ctype.h>
#include <linux/bitmap.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/moduleparam.h>
#include <linux/notifier.h>

/* ---- printing ---- */

/* Take off the KERN_<level> prefixes (there may be several). */
static const char *skip_level(const char *fmt)
{
    while (fmt[0] == KERN_SOH_ASCII && fmt[1]) fmt += 2;
    return fmt;
}

static int os_printk(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = lkpi_os_vprintk(fmt, ap);
    va_end(ap);
    return n;
}

int lkpi_vprintk(const char *fmt, va_list ap)
{
    fmt = skip_level(fmt);
    /* printk("%s...", KERN_INFO, ...): Linux takes the level from the
     * formatted text, so a leading %s may bring one. */
    if (fmt[0] == '%' && fmt[1] == 's') {
        char buf[512];
        lkpi_vsnprintf(buf, sizeof buf, fmt, ap);
        return os_printk("%s", skip_level(buf));
    }
    return lkpi_os_vprintk(fmt, ap);
}

int lkpi_printk(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = lkpi_vprintk(fmt, ap);
    va_end(ap);
    return n;
}

void lkpi_dump_stack(void) { lkpi_os_dump_stack(); }

void lkpi_dev_printk(const char *level, const struct device *dev, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    lkpi_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    (void)level;
    lkpi_printk("%s: %s", dev_name(dev), buf);
}

void lkpi_bug(const char *what, const char *file, int line)
{
    lkpi_os_panic(what, file, line);
}

void lkpi_panic(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    lkpi_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    lkpi_os_panic(buf, "linuxkpi", 0);
}

void lkpi_warn(const char *file, int line)
{
    lkpi_printk("WARNING: at %s:%d\n", file, line);
    lkpi_os_dump_stack();
}

void lkpi_refcount_warn_saturate(refcount_t *r, const char *what)
{
    atomic_set(&r->refs, REFCOUNT_SATURATED);
    WARN(1, "refcount_t: %s\n", what);
}

/* ---- formatting ---- */

int lkpi_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    return lkpi_os_vsnprintf(buf, size, fmt, ap);
}

int lkpi_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = lkpi_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

/* Like vsnprintf, but the characters actually written (not counting the NUL). */
int lkpi_vscnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    if (!size) return 0;
    int n = lkpi_vsnprintf(buf, size, fmt, ap);
    if (n < 0) return 0;
    return (size_t)n < size ? n : (int)(size - 1);
}

int lkpi_scnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = lkpi_vscnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

int lkpi_sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = lkpi_vsnprintf(buf, INT_MAX, fmt, ap);
    va_end(ap);
    return n;
}

char *lkpi_kvasprintf(gfp_t gfp, const char *fmt, va_list ap)
{
    va_list aq;
    va_copy(aq, ap);
    int n = lkpi_vsnprintf(NULL, 0, fmt, aq);
    va_end(aq);
    if (n < 0) return NULL;
    char *p = kmalloc((size_t)n + 1, gfp);
    if (p) lkpi_vsnprintf(p, (size_t)n + 1, fmt, ap);
    return p;
}

char *lkpi_kasprintf(gfp_t gfp, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *p = lkpi_kvasprintf(gfp, fmt, ap);
    va_end(ap);
    return p;
}

/* ---- strings ---- */

char *lkpi_strcpy(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++)) {}
    return dst;
}

char *lkpi_strncpy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

char *lkpi_strcat(char *dst, const char *src)
{
    lkpi_strcpy(dst + strlen(dst), src);
    return dst;
}

char *lkpi_strncat(char *dst, const char *src, size_t n)
{
    char *d = dst + strlen(dst);
    while (n-- && *src) *d++ = *src++;
    *d = 0;
    return dst;
}

/* Copy with truncation; the length, or -E2BIG when src did not fit. */
ssize_t lkpi_strscpy(char *dst, const char *src, size_t size)
{
    if (!size || size > INT_MAX) return -E2BIG;
    size_t i = 0;
    for (; i < size - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
    return src[i] ? -E2BIG : (ssize_t)i;
}

ssize_t lkpi_strscpy_pad(char *dst, const char *src, size_t size)
{
    ssize_t n = lkpi_strscpy(dst, src, size);
    size_t used = n < 0 ? size : (size_t)n + 1;
    if (used < size) memset(dst + used, 0, size - used);
    return n;
}

char *lkpi_strpbrk(const char *s, const char *ct)
{
    for (; *s; s++)
        if (strchr(ct, *s)) return (char *)s;
    return NULL;
}

char *lkpi_strsep(char **s, const char *ct)
{
    char *start = *s;
    if (!start) return NULL;
    char *end = lkpi_strpbrk(start, ct);
    if (end) *end++ = 0;
    *s = end;
    return start;
}

size_t lkpi_strspn(const char *s, const char *accept)
{
    size_t n = 0;
    while (s[n] && strchr(accept, s[n])) n++;
    return n;
}

size_t lkpi_strcspn(const char *s, const char *reject)
{
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) n++;
    return n;
}

char *lkpi_strnchr(const char *s, size_t n, int c)
{
    for (; n-- && *s; s++)
        if (*s == (char)c) return (char *)s;
    return NULL;
}

char *lkpi_strnstr(const char *s1, const char *s2, size_t len)
{
    size_t l2 = strlen(s2);
    if (!l2) return (char *)s1;
    while (len >= l2) {
        len--;
        if (!memcmp(s1, s2, l2)) return (char *)s1;
        s1++;
    }
    return NULL;
}

int lkpi_strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
    return 0;
}

int lkpi_strcasecmp(const char *a, const char *b) { return lkpi_strncasecmp(a, b, SIZE_MAX); }

char *lkpi_skip_spaces(const char *s)
{
    while (isspace(*s)) s++;
    return (char *)s;
}

char *lkpi_strim(char *s)
{
    size_t n = strlen(s);
    while (n && isspace(s[n - 1])) s[--n] = 0;
    return lkpi_skip_spaces(s);
}

void *lkpi_memchr_inv(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++)
        if (p[i] != (unsigned char)c) return (void *)(p + i);
    return NULL;
}

/* Equal, but a trailing newline on either side does not count. */
bool lkpi_sysfs_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    if (*a == *b) return true;
    if (!*a && *b == '\n' && !b[1]) return true;
    if (*a == '\n' && !a[1] && !*b) return true;
    return false;
}

int lkpi_match_string(const char *const *array, size_t n, const char *string)
{
    for (size_t i = 0; i < n; i++) {
        if (!array[i]) break;
        if (!strcmp(array[i], string)) return (int)i;
    }
    return -EINVAL;
}

char *lkpi_kstrdup(const char *s, gfp_t gfp)
{
    if (!s) return NULL;
    return lkpi_kmemdup(s, strlen(s) + 1, gfp);
}

char *lkpi_kstrndup(const char *s, size_t max, gfp_t gfp)
{
    if (!s) return NULL;
    size_t n = strnlen(s, max);
    char *p = kmalloc(n + 1, gfp);
    if (p) { memcpy(p, s, n); p[n] = 0; }
    return p;
}

void *lkpi_kmemdup(const void *p, size_t n, gfp_t gfp)
{
    void *q = kmalloc(n, gfp);
    if (q) memcpy(q, p, n);
    return q;
}

/* ---- numbers ---- */

static unsigned int digit_value(char c)
{
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    c = (char)tolower((unsigned char)c);
    if (c >= 'a' && c <= 'z') return (unsigned)(c - 'a' + 10);
    return 99;
}

/* base 0: 0x for hex, a leading 0 for octal, else decimal; base 16 also takes 0x. */
static const char *parse_base(const char *s, unsigned int *base)
{
    if (*base == 0) {
        if (s[0] == '0' && tolower((unsigned char)s[1]) == 'x' && isxdigit(s[2])) { *base = 16; return s + 2; }
        *base = s[0] == '0' ? 8 : 10;
    } else if (*base == 16 && s[0] == '0' && tolower((unsigned char)s[1]) == 'x') {
        return s + 2;
    }
    return s;
}

int lkpi_kstrtoull(const char *s, unsigned int base, unsigned long long *res)
{
    if (*s == '+') s++;
    s = parse_base(s, &base);
    unsigned long long v = 0;
    const char *start = s;
    for (; *s; s++) {
        unsigned int d = digit_value(*s);
        if (d >= base) break;
        if (__builtin_mul_overflow(v, base, &v) || __builtin_add_overflow(v, d, &v)) return -ERANGE;
    }
    if (s == start) return -EINVAL;
    if (*s == '\n') s++;
    if (*s) return -EINVAL;
    *res = v;
    return 0;
}

int lkpi_kstrtoll(const char *s, unsigned int base, long long *res)
{
    unsigned long long v;
    int r;
    if (*s == '-') {
        if ((r = lkpi_kstrtoull(s + 1, base, &v))) return r;
        if (v > (unsigned long long)LLONG_MAX + 1) return -ERANGE;
        *res = (long long)(0 - v);
        return 0;
    }
    if ((r = lkpi_kstrtoull(s, base, &v))) return r;
    if (v > (unsigned long long)LLONG_MAX) return -ERANGE;
    *res = (long long)v;
    return 0;
}

int lkpi_kstrtobool(const char *s, bool *res)
{
    if (!s) return -EINVAL;
    switch (s[0]) {
    case 'y': case 'Y': case 't': case 'T': case '1': *res = true; return 0;
    case 'n': case 'N': case 'f': case 'F': case '0': *res = false; return 0;
    case 'o': case 'O':
        if (s[1] == 'n' || s[1] == 'N') { *res = true; return 0; }
        if (s[1] == 'f' || s[1] == 'F') { *res = false; return 0; }
        break;
    }
    return -EINVAL;
}

unsigned long long lkpi_simple_strtoull(const char *cp, char **endp, unsigned int base)
{
    cp = parse_base(cp, &base);
    unsigned long long v = 0;
    for (unsigned int d; (d = digit_value(*cp)) < base; cp++) v = v * base + d;
    if (endp) *endp = (char *)cp;
    return v;
}

long long lkpi_simple_strtoll(const char *cp, char **endp, unsigned int base)
{
    if (*cp == '-') return -(long long)lkpi_simple_strtoull(cp + 1, endp, base);
    return (long long)lkpi_simple_strtoull(cp, endp, base);
}

/* ---- bitmaps ---- */

unsigned long lkpi_find_next_bit(const unsigned long *addr, unsigned long size, unsigned long offset, bool invert)
{
    if (offset >= size) return size;
    unsigned long xor = invert ? ~0UL : 0;
    unsigned long idx = offset / BITS_PER_LONG;
    unsigned long w = (addr[idx] ^ xor) & BITMAP_FIRST_WORD_MASK(offset);
    for (;;) {
        if (w) {
            unsigned long bit = idx * BITS_PER_LONG + __ffs(w);
            return bit < size ? bit : size;
        }
        if (++idx * BITS_PER_LONG >= size) return size;
        w = addr[idx] ^ xor;
    }
}

unsigned long lkpi_find_next_and_bit(const unsigned long *a, const unsigned long *b, unsigned long size, unsigned long offset)
{
    if (offset >= size) return size;
    unsigned long idx = offset / BITS_PER_LONG;
    unsigned long w = a[idx] & b[idx] & BITMAP_FIRST_WORD_MASK(offset);
    for (;;) {
        if (w) {
            unsigned long bit = idx * BITS_PER_LONG + __ffs(w);
            return bit < size ? bit : size;
        }
        if (++idx * BITS_PER_LONG >= size) return size;
        w = a[idx] & b[idx];
    }
}

unsigned long lkpi_find_last_bit(const unsigned long *addr, unsigned long size)
{
    if (!size) return 0;
    unsigned long idx = (size - 1) / BITS_PER_LONG;
    unsigned long w = addr[idx] & BITMAP_LAST_WORD_MASK(size);
    for (;;) {
        if (w) return idx * BITS_PER_LONG + __fls(w);
        if (!idx--) return size;
        w = addr[idx];
    }
}

void lkpi_bitmap_set(unsigned long *map, unsigned int start, unsigned int len)
{
    for (unsigned int i = start; i < start + len; i++) __set_bit(i, map);
}

void lkpi_bitmap_clear(unsigned long *map, unsigned int start, unsigned int len)
{
    for (unsigned int i = start; i < start + len; i++) __clear_bit(i, map);
}

#define FULL_WORDS(nbits) ((nbits) / BITS_PER_LONG)
#define TAIL_MASK(nbits)  BITMAP_LAST_WORD_MASK(nbits)

unsigned int lkpi_bitmap_weight(const unsigned long *src, unsigned int nbits)
{
    unsigned int w = 0, k;
    for (k = 0; k < FULL_WORDS(nbits); k++) w += (unsigned)hweight_long(src[k]);
    if (nbits % BITS_PER_LONG) w += (unsigned)hweight_long(src[k] & TAIL_MASK(nbits));
    return w;
}

bool lkpi_bitmap_equal(const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    unsigned int k;
    for (k = 0; k < FULL_WORDS(nbits); k++) if (a[k] != b[k]) return false;
    if (nbits % BITS_PER_LONG && ((a[k] ^ b[k]) & TAIL_MASK(nbits))) return false;
    return true;
}

bool lkpi_bitmap_intersects(const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    unsigned int k;
    for (k = 0; k < FULL_WORDS(nbits); k++) if (a[k] & b[k]) return true;
    if (nbits % BITS_PER_LONG && ((a[k] & b[k]) & TAIL_MASK(nbits))) return true;
    return false;
}

bool lkpi_bitmap_subset(const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    unsigned int k;
    for (k = 0; k < FULL_WORDS(nbits); k++) if (a[k] & ~b[k]) return false;
    if (nbits % BITS_PER_LONG && ((a[k] & ~b[k]) & TAIL_MASK(nbits))) return false;
    return true;
}

bool lkpi_bitmap_and(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    unsigned long any = 0;
    unsigned int k;
    for (k = 0; k < FULL_WORDS(nbits); k++) any |= (dst[k] = a[k] & b[k]);
    if (nbits % BITS_PER_LONG) any |= (dst[k] = a[k] & b[k] & TAIL_MASK(nbits));
    return any != 0;
}

bool lkpi_bitmap_andnot(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    unsigned long any = 0;
    unsigned int k;
    for (k = 0; k < FULL_WORDS(nbits); k++) any |= (dst[k] = a[k] & ~b[k]);
    if (nbits % BITS_PER_LONG) any |= (dst[k] = a[k] & ~b[k] & TAIL_MASK(nbits));
    return any != 0;
}

void lkpi_bitmap_or(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    for (unsigned int k = 0; k < BITS_TO_LONGS(nbits); k++) dst[k] = a[k] | b[k];
}

void lkpi_bitmap_xor(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits)
{
    for (unsigned int k = 0; k < BITS_TO_LONGS(nbits); k++) dst[k] = a[k] ^ b[k];
}

void lkpi_bitmap_complement(unsigned long *dst, const unsigned long *src, unsigned int nbits)
{
    for (unsigned int k = 0; k < BITS_TO_LONGS(nbits); k++) dst[k] = ~src[k];
}

void lkpi_bitmap_shift_right(unsigned long *dst, const unsigned long *src, unsigned int shift, unsigned int nbits)
{
    for (unsigned int i = 0; i < nbits; i++) {
        bool v = i + shift < nbits && test_bit(i + shift, src);
        __assign_bit(i, dst, v);
    }
}

void lkpi_bitmap_shift_left(unsigned long *dst, const unsigned long *src, unsigned int shift, unsigned int nbits)
{
    for (unsigned int i = nbits; i-- > 0;) {
        bool v = i >= shift && test_bit(i - shift, src);
        __assign_bit(i, dst, v);
    }
}

/* The first run of nr clear bits at or after start, aligned to
 * align_mask + 1; size or more when there is none. */
unsigned long lkpi_bitmap_find_next_zero_area(unsigned long *map, unsigned long size, unsigned long start,
                                              unsigned int nr, unsigned long align_mask)
{
    for (;;) {
        unsigned long index = (find_next_zero_bit(map, size, start) + align_mask) & ~align_mask;
        unsigned long end = index + nr;
        if (end > size) return end;
        unsigned long i = find_next_bit(map, end, index);
        if (i < end) { start = i + 1; continue; }
        return index;
    }
}

unsigned long *lkpi_bitmap_alloc(unsigned int nbits, gfp_t flags, bool zero)
{
    return kmalloc_array(BITS_TO_LONGS(nbits), sizeof(unsigned long), flags | (zero ? __GFP_ZERO : 0));
}

void lkpi_bitmap_free(const unsigned long *bitmap) { kfree(bitmap); }

/* ---- module parameters ---- */

extern const struct lkpi_param __start_lkpi_param[];   /* kernel.ld */
extern const struct lkpi_param __stop_lkpi_param[];

const struct lkpi_param *lkpi_param_find(const char *module, const char *name)
{
    for (const struct lkpi_param *p = __start_lkpi_param; p < __stop_lkpi_param; p++)
        if (!strcmp(p->module, module) && !strcmp(p->name, name)) return p;
    return NULL;
}

int lkpi_param_set(const char *module, const char *name, const char *value)
{
    const struct lkpi_param *p = lkpi_param_find(module, name);
    long long s;
    unsigned long long u;
    bool b;
    if (!p) return -ENOENT;
    switch (p->type) {
    case LKPI_PARAM_INT:
        if (kstrtoll(value, 0, &s) || s < INT_MIN || s > INT_MAX) return -EINVAL;
        *(int *)p->var = (int)s;
        return 0;
    case LKPI_PARAM_SHORT:
        if (kstrtoll(value, 0, &s) || s < SHRT_MIN || s > SHRT_MAX) return -EINVAL;
        *(short *)p->var = (short)s;
        return 0;
    case LKPI_PARAM_LONG:
        if (kstrtoll(value, 0, &s)) return -EINVAL;
        *(long *)p->var = (long)s;
        return 0;
    case LKPI_PARAM_UINT:
        if (kstrtoull(value, 0, &u) || u > UINT_MAX) return -EINVAL;
        *(unsigned int *)p->var = (unsigned int)u;
        return 0;
    case LKPI_PARAM_USHORT:
        if (kstrtoull(value, 0, &u) || u > USHRT_MAX) return -EINVAL;
        *(unsigned short *)p->var = (unsigned short)u;
        return 0;
    case LKPI_PARAM_BYTE:
        if (kstrtoull(value, 0, &u) || u > 255) return -EINVAL;
        *(unsigned char *)p->var = (unsigned char)u;
        return 0;
    case LKPI_PARAM_ULONG:
        if (kstrtoull(value, 0, &u)) return -EINVAL;
        *(unsigned long *)p->var = (unsigned long)u;
        return 0;
    case LKPI_PARAM_BOOL:
        if (kstrtobool(value, &b)) return -EINVAL;
        *(bool *)p->var = b;
        return 0;
    case LKPI_PARAM_CHARP: {
        /* The new string stays allocated (as Linux's module parameters). */
        char *copy = kstrdup(value, GFP_KERNEL);
        if (!copy) return -ENOMEM;
        *(char **)p->var = copy;
        return 0;
    }
    case LKPI_PARAM_STRING:
        if (strlen(value) >= p->size) return -ENOSPC;
        lkpi_strscpy(p->var, value, p->size);
        return 0;
    }
    return -EINVAL;
}

/* ---- notifier chains (linux/notifier.h): the caller locks ---- */

int lkpi_notifier_register(struct notifier_block **head, struct notifier_block *n, bool unique)
{
    struct notifier_block **p = head;
    while (*p) {
        if (*p == n) {
            WARN(1, "notifier %p registered twice\n", n);
            return -EEXIST;
        }
        if (unique && (*p)->priority == n->priority) return -EBUSY;
        if (n->priority > (*p)->priority) break;
        p = &(*p)->next;
    }
    n->next = *p;
    WRITE_ONCE(*p, n);
    return 0;
}

int lkpi_notifier_unregister(struct notifier_block **head, struct notifier_block *n)
{
    for (struct notifier_block **p = head; *p; p = &(*p)->next) {
        if (*p == n) {
            WRITE_ONCE(*p, n->next);
            return 0;
        }
    }
    return -ENOENT;
}

int lkpi_notifier_call(struct notifier_block **head, unsigned long val, void *v, int nr_to_call, int *nr_calls)
{
    int ret = NOTIFY_DONE;
    struct notifier_block *nb = READ_ONCE(*head);
    while (nb && nr_to_call) {
        struct notifier_block *next = READ_ONCE(nb->next);    /* it may unregister itself */
        ret = nb->notifier_call(nb, val, v);
        if (nr_calls) (*nr_calls)++;
        if (ret & NOTIFY_STOP_MASK) break;
        nb = next;
        nr_to_call--;
    }
    return ret;
}

/* ---- sscanf ---- */

static int scan_digit(char c, unsigned base)
{
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 :
            c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
    return d < (int)base ? d : -1;
}

int lkpi_vsscanf(const char *str, const char *fmt, va_list ap)
{
    const char *s = str;
    int assigned = 0;
    while (*fmt) {
        if (isspace(*fmt)) {
            while (isspace(*fmt)) fmt++;
            while (isspace(*s)) s++;
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%') {
            if (*fmt == '%') fmt++;
            if (*s != *fmt) break;
            s++, fmt++;
            continue;
        }
        fmt++;
        bool skip = *fmt == '*';
        if (skip) fmt++;
        unsigned width = 0;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (unsigned)(*fmt++ - '0');
        int len = 0;                    /* 1 h, 2 hh, 3 l, 4 ll, 5 z */
        if (*fmt == 'h') { fmt++; len = 1; if (*fmt == 'h') { fmt++; len = 2; } }
        else if (*fmt == 'l') { fmt++; len = 3; if (*fmt == 'l') { fmt++; len = 4; } }
        else if (*fmt == 'z') { fmt++; len = 5; }
        char conv = *fmt++;
        if (!conv) break;
        if (conv == 'n') {
            if (!skip) *va_arg(ap, int *) = (int)(s - str);
            continue;
        }
        if (conv == 'c') {
            unsigned w = width ? width : 1;
            char *out = skip ? NULL : va_arg(ap, char *);
            for (unsigned i = 0; i < w; i++) {
                if (!*s) return assigned ? assigned : -1;
                if (out) out[i] = *s;
                s++;
            }
            if (out) assigned++;
            continue;
        }
        while (isspace(*s)) s++;
        if (!*s) return assigned ? assigned : -1;
        if (!width) width = ~0u;
        if (conv == 's') {
            char *out = skip ? NULL : va_arg(ap, char *);
            while (*s && !isspace(*s) && width--) { if (out) *out++ = *s; s++; }
            if (out) { *out = 0; assigned++; }
            continue;
        }
        unsigned base = conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : 10;
        bool is_signed = conv == 'd' || conv == 'i';
        if (conv != 'd' && conv != 'i' && conv != 'u' && conv != 'x' && conv != 'X' && conv != 'o') break;
        bool neg = false;
        if ((*s == '-' || *s == '+') && width) { neg = *s == '-'; s++; width--; }
        if (conv == 'i' || base == 16) {
            if (width >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && scan_digit(s[2], 16) >= 0) { s += 2; width -= 2; base = 16; }
            else if (conv == 'i' && s[0] == '0') base = 8;
        }
        if (scan_digit(*s, base) < 0) break;
        unsigned long long v = 0;
        int d;
        while (width && (d = scan_digit(*s, base)) >= 0) { v = v * base + (unsigned)d; s++; width--; }
        if (neg) v = -v;
        if (skip) continue;
        void *p = va_arg(ap, void *);
        switch (len) {
        case 1: *(short *)p = (short)v; break;
        case 2: *(char *)p = (char)v; break;
        case 3: *(long *)p = (long)v; break;
        case 4: *(long long *)p = (long long)v; break;
        case 5: *(size_t *)p = (size_t)v; break;
        default: if (is_signed) *(int *)p = (int)v; else *(unsigned *)p = (unsigned)v;
        }
        assigned++;
    }
    return assigned;
}

int lkpi_sscanf(const char *str, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = lkpi_vsscanf(str, fmt, ap);
    va_end(ap);
    return n;
}

/* ---- dev_printk_emit: "%s"s, then one "%pV" ---- */

int lkpi_dev_printk_emit(int level, const struct device *dev, const char *fmt, ...)
{
    static const char *const lv[] = { KERN_EMERG, KERN_ALERT, KERN_CRIT, KERN_ERR,
                                      KERN_WARNING, KERN_NOTICE, KERN_INFO, KERN_DEBUG };
    char buf[512];
    size_t n = 0;
    va_list ap;
    (void)dev;
    va_start(ap, fmt);
    for (const char *f = fmt; *f && n < sizeof buf - 1; f++) {
        if (f[0] == '%' && f[1] == 's') {
            const char *s = va_arg(ap, const char *);
            n += (size_t)scnprintf(buf + n, sizeof buf - n, "%s", s ? s : "(null)");
            f++;
        } else if (f[0] == '%' && f[1] == 'p' && f[2] == 'V') {
            struct va_format *vaf = va_arg(ap, struct va_format *);
            va_list aq;
            va_copy(aq, *vaf->va);
            n += (size_t)vscnprintf(buf + n, sizeof buf - n, vaf->fmt, aq);
            va_end(aq);
            f += 2;
        } else {
            buf[n++] = *f;
        }
    }
    va_end(ap);
    buf[n < sizeof buf ? n : sizeof buf - 1] = 0;
    printk("%s%s", lv[level >= 0 && level < 8 ? level : 6], buf);
    return (int)n;
}
