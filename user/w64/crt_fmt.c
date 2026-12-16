/*
 * crt_fmt.c: printf and scanf for Windows programs.
 *
 * Musl's printf can't be used: a Windows program's va_list is a plain
 * pointer to 8-byte slots (doubles included), and Windows' formats
 * differ from C99's in places:
 *   - "l" is 32 bits (long is 32 bits); I32, I64 and I (pointer size)
 *     name sizes, and "w" means wide;
 *   - %s, %c in a wide function (wprintf) take wide arguments, and %S,
 *     %C the other kind ("legacy wide specifiers", msvcrt's rule and
 *     ucrt's unless a program asks for C99's);
 *   - %p prints 16 upper-case hex digits; %Z takes an ANSI_STRING or
 *     UNICODE_STRING;
 *   - msvcrt prints exponents with three digits (1.000000e+000);
 *   - long double is double.
 * Numbers are done here; floating point goes through musl's snprintf,
 * then the result is adjusted.  Text is UTF-8 in narrow functions and
 * UTF-16 in wide ones, and a string of the other kind is converted.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crt.h"

static int count_output;        /* _set_printf_count_output: %n allowed in ucrt */

/* ---- output ---- */

void obuf_free(struct obuf *o)
{
    free(o->data);
    o->data = NULL;
    o->len = o->cap = 0;
}

static int obuf_room(struct obuf *o, size_t n)
{
    if (o->oom) return 0;
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->len + n + 1) cap *= 2;
        void *d = realloc(o->data, cap * (o->wide ? 2 : 1));
        if (!d) {
            o->oom = 1;
            return 0;
        }
        o->data = d;
        o->cap = cap;
    }
    return 1;
}

/* ASCII (or, in a narrow buffer, any bytes) */
static void out_bytes(struct obuf *o, const char *s, size_t n)
{
    if (!obuf_room(o, n)) return;
    if (o->wide) {
        WCHAR *w = (WCHAR *)o->data + o->len;
        for (size_t i = 0; i < n; i++) w[i] = (uint8_t)s[i];
    } else {
        memcpy((char *)o->data + o->len, s, n);
    }
    o->len += n;
}

static void out_pad(struct obuf *o, char c, long n)
{
    if (n <= 0 || !obuf_room(o, n)) return;
    if (o->wide) {
        WCHAR *w = (WCHAR *)o->data + o->len;
        for (long i = 0; i < n; i++) w[i] = c;
    } else {
        memset((char *)o->data + o->len, c, n);
    }
    o->len += n;
}

/* UTF-8 text: copied, or converted to UTF-16 */
static void out_utf8(struct obuf *o, const char *s, size_t n)
{
    if (!o->wide) {
        out_bytes(o, s, n);
        return;
    }
    size_t k = utf8_to_utf16(s, n, NULL, 0, NULL);
    if (!obuf_room(o, k)) return;
    utf8_to_utf16(s, n, (WCHAR *)o->data + o->len, k, NULL);
    o->len += k;
}

static void out_utf16(struct obuf *o, const WCHAR *s, size_t n)
{
    if (o->wide) {
        if (!obuf_room(o, n)) return;
        memcpy((WCHAR *)o->data + o->len, s, n * 2);
        o->len += n;
        return;
    }
    size_t k = utf16_to_utf8(s, n, NULL, 0, NULL);
    if (!obuf_room(o, k)) return;
    utf16_to_utf8(s, n, (char *)o->data + o->len, k, NULL);
    o->len += k;
}

/* the format's own code units */
static inline unsigned fch(const void *fmt, int wide, size_t i)
{
    return wide ? ((const WCHAR *)fmt)[i] : ((const uint8_t *)fmt)[i];
}

/* ---- one conversion ---- */

struct spec {
    int minus, plus, space, hash, zero;
    long width, prec;           /* prec -1: none */
    int size;                   /* 0, 'H' (hh), 'h', 'l', 'L' (64 bits) */
    int wsize;                  /* 0, 'h' narrow, 'l' wide: for strings and characters */
    unsigned conv;
};

/* pad a finished piece of `len` units that is already in o at `start` */
static void justify(struct obuf *o, size_t start, const struct spec *sp, size_t prefix_len)
{
    size_t len = o->len - start;
    if (sp->width <= (long)len || o->oom) return;
    long pad = sp->width - len;
    size_t usz = o->wide ? 2 : 1;
    if (!obuf_room(o, pad)) return;
    char *base = (char *)o->data;
    if (sp->minus) {
        out_pad(o, ' ', pad);
        return;
    }
    char c = ' ';
    size_t at = start;
    if (sp->zero) {
        c = '0';
        at = start + prefix_len;        /* zeros go after the sign and 0x */
    }
    memmove(base + (at + pad) * usz, base + at * usz, (o->len - at) * usz);
    if (o->wide) {
        for (long i = 0; i < pad; i++) ((WCHAR *)base)[at + i] = c;
    } else {
        memset(base + at, c, pad);
    }
    o->len += pad;
}

static void fmt_int(struct obuf *o, struct spec *sp, uint64_t v, int is_signed)
{
    char digits[80], *d = digits + sizeof digits;
    char pre[4];
    int npre = 0;
    int neg = 0;
    if (is_signed && (int64_t)v < 0) {
        neg = 1;
        v = -v;
    }
    unsigned base = 10;
    const char *dig = "0123456789abcdef";
    switch (sp->conv) {
    case 'o': base = 8; break;
    case 'x': base = 16; break;
    case 'X': base = 16; dig = "0123456789ABCDEF"; break;
    }
    uint64_t orig = v;
    while (v) {
        *--d = dig[v % base];
        v /= base;
    }
    long n = digits + sizeof digits - d;
    long prec = sp->prec;
    if (prec < 0) prec = 1;
    else sp->zero = 0;          /* a precision turns off the 0 flag */
    if (sp->conv == 'o' && sp->hash && (n == 0 || *d != '0') && prec <= n) prec = n + 1;
    if (neg) pre[npre++] = '-';
    else if (is_signed && sp->plus) pre[npre++] = '+';
    else if (is_signed && sp->space) pre[npre++] = ' ';
    if (sp->hash && base == 16 && orig) {
        pre[npre++] = '0';
        pre[npre++] = sp->conv;
    }
    size_t start = o->len;
    out_bytes(o, pre, npre);
    out_pad(o, '0', prec - n);
    out_bytes(o, d, n);
    justify(o, start, sp, npre);
}

/* default NaN on x86 (0.0/0.0) is negative with only the top mantissa bit */
static int is_indefinite(double x)
{
    uint64_t b;
    memcpy(&b, &x, 8);
    return b == 0xfff8000000000000ull;
}

static void fmt_float(struct obuf *o, struct spec *sp, double x, unsigned long opts)
{
    unsigned c = sp->conv;
    int upper = c == 'E' || c == 'F' || c == 'G' || c == 'A';
    size_t start = o->len;
    if (isnan(x) || isinf(x)) {
        char t[16];
        const char *sign = signbit(x) ? "-" : sp->plus ? "+" : sp->space ? " " : "";
        if (isinf(x)) snprintf(t, sizeof t, "%s%s", sign, upper ? "INF" : "inf");
        else if (is_indefinite(x)) snprintf(t, sizeof t, "-%s", upper ? "NAN(IND)" : "nan(ind)");
        else snprintf(t, sizeof t, "%s%s", sign, upper ? "NAN" : "nan");
        out_bytes(o, t, strlen(t));
        sp->zero = 0;
        justify(o, start, sp, 0);
        return;
    }
    char f[32], *p = f;
    *p++ = '%';
    if (sp->plus) *p++ = '+';
    if (sp->space) *p++ = ' ';
    if (sp->hash) *p++ = '#';
    if (sp->prec >= 0) p += sprintf(p, ".%ld", sp->prec > 100000 ? 100000 : sp->prec);
    *p++ = c == 'F' ? 'f' : c;
    *p = 0;
    char small[128], *t = small;
    int n = snprintf(small, sizeof small, f, x);
    if (n < 0) return;
    if ((size_t)n >= sizeof small) {
        t = malloc(n + 1);
        if (!t) {
            o->oom = 1;
            return;
        }
        snprintf(t, n + 1, f, x);
    }
    if (c == 'a' || c == 'A') {
        /* Windows writes 0x1.000000p+0's like 0x1.0000000000000p+0: fine as it is */
    }
    int prefix = (t[0] == '-' || t[0] == '+' || t[0] == ' ');
    if ((c == 'a' || c == 'A') && t[prefix] == '0' && (t[prefix + 1] == 'x' || t[prefix + 1] == 'X')) prefix += 2;
    if (opts & PF_LEGACY_3DIGIT_EXP && c != 'a' && c != 'A') {
        /* e+05 -> e+005 */
        char *e = NULL;
        for (char *q = t; *q; q++)
            if ((*q == 'e' || *q == 'E') && (q[1] == '+' || q[1] == '-')) e = q;
        if (e && strlen(e + 2) == 2) {
            out_bytes(o, t, e + 2 - t);
            out_bytes(o, "0", 1);
            out_bytes(o, e + 2, 2);
            goto done;
        }
    }
    out_bytes(o, t, n);
done:
    if (t != small) free(t);
    justify(o, start, sp, prefix);
}

/* one character, the program's narrow (a byte) or wide (a UTF-16 unit) */
static void fmt_char(struct obuf *o, struct spec *sp, uint64_t v, int wide_arg)
{
    size_t start = o->len;
    if (wide_arg) {
        WCHAR w = (WCHAR)v;
        out_utf16(o, &w, 1);
    } else {
        char b = (char)v;
        if (o->wide) {
            WCHAR w = (uint8_t)b < 0x80 ? (uint8_t)b : 0xfffd;
            out_utf16(o, &w, 1);
        } else {
            out_bytes(o, &b, 1);
        }
    }
    sp->zero = 0;
    justify(o, start, sp, 0);
}

static void fmt_string(struct obuf *o, struct spec *sp, const void *s, int wide_arg, long known_len)
{
    size_t start = o->len;
    if (!s) {
        static const char null_s[] = "(null)";
        out_bytes(o, null_s, sp->prec >= 0 && sp->prec < 6 ? sp->prec : 6);
    } else if (wide_arg) {
        const WCHAR *w = s;
        long n = 0;
        if (known_len >= 0) n = sp->prec >= 0 && sp->prec < known_len ? sp->prec : known_len;
        else while ((sp->prec < 0 || n < sp->prec) && w[n]) n++;
        out_utf16(o, w, n);
    } else {
        const char *a = s;
        long n = 0;
        if (known_len >= 0) n = sp->prec >= 0 && sp->prec < known_len ? sp->prec : known_len;
        else while ((sp->prec < 0 || n < sp->prec) && a[n]) n++;
        out_utf8(o, a, n);
    }
    sp->zero = 0;
    justify(o, start, sp, 0);
}

/* ---- the format ---- */

long crt_format(struct obuf *o, const void *fmt, char **ap, unsigned long opts)
{
    int wide = o->wide;
    size_t start_len = o->len;
    /* which kind of string %s means: the function's own, or (C99) narrow */
    int legacy = (opts & PF_LEGACY_WIDE) != 0;
    if (!fmt) {
        crt_inval(W_EINVAL);
        return -1;
    }
    for (size_t i = 0;;) {
        size_t lit = i;
        while (fch(fmt, wide, i) && fch(fmt, wide, i) != '%') i++;
        if (i > lit) {
            if (wide) out_utf16(o, (const WCHAR *)fmt + lit, i - lit);
            else out_bytes(o, (const char *)fmt + lit, i - lit);
        }
        if (!fch(fmt, wide, i)) break;
        size_t pct = i++;
        struct spec sp = {.prec = -1};
        for (;; i++) {
            unsigned c = fch(fmt, wide, i);
            if (c == '-') sp.minus = 1;
            else if (c == '+') sp.plus = 1;
            else if (c == ' ') sp.space = 1;
            else if (c == '#') sp.hash = 1;
            else if (c == '0') sp.zero = 1;
            else break;
        }
        if (fch(fmt, wide, i) == '*') {
            int w = (int)va_u64(ap);
            if (w < 0) {
                sp.minus = 1;
                w = -w;
            }
            sp.width = w;
            i++;
        } else {
            while (fch(fmt, wide, i) >= '0' && fch(fmt, wide, i) <= '9')
                sp.width = sp.width * 10 + (fch(fmt, wide, i++) - '0');
        }
        if (fch(fmt, wide, i) == '.') {
            i++;
            sp.prec = 0;
            if (fch(fmt, wide, i) == '*') {
                int p = (int)va_u64(ap);
                sp.prec = p < 0 ? -1 : p;
                i++;
            } else {
                while (fch(fmt, wide, i) >= '0' && fch(fmt, wide, i) <= '9')
                    sp.prec = sp.prec * 10 + (fch(fmt, wide, i++) - '0');
            }
        }
        if (sp.width > 0x7fffffff || sp.prec > 0x7fffffff) {
            crt_inval(W_EINVAL);
            return -1;
        }
        /* size */
        for (int done = 0; !done;) {
            unsigned c = fch(fmt, wide, i);
            switch (c) {
            case 'h':
                i++;
                if (fch(fmt, wide, i) == 'h') {
                    i++;
                    sp.size = 'H';
                } else {
                    sp.size = 'h';
                }
                sp.wsize = 'h';
                break;
            case 'l':
                i++;
                if (fch(fmt, wide, i) == 'l') {
                    i++;
                    sp.size = 'L';
                } else {
                    sp.size = 'l';
                    sp.wsize = 'l';
                }
                break;
            case 'w':
                i++;
                sp.wsize = 'l';
                break;
            case 'L': case 'j': case 'z': case 't':
                i++;
                sp.size = 'L';
                break;
            case 'I':
                if (fch(fmt, wide, i + 1) == '6' && fch(fmt, wide, i + 2) == '4') {
                    i += 3;
                    sp.size = 'L';
                } else if (fch(fmt, wide, i + 1) == '3' && fch(fmt, wide, i + 2) == '2') {
                    i += 3;
                    sp.size = 'l';
                } else {
                    i++;
                    sp.size = 'L';
                }
                break;
            case 'T':       /* ucrt's %Ts: the function's own kind */
                i++;
                sp.wsize = wide ? 'l' : 'h';
                break;
            default:
                done = 1;
            }
        }
        sp.conv = fch(fmt, wide, i);
        if (!sp.conv) {
            if (opts & PF_LEGACY_MSVCRT) break;
            crt_inval(W_EINVAL);
            return -1;
        }
        i++;
        /* the argument's kind for c, s: wide or narrow */
        int wide_arg;
        if (sp.wsize == 'l') wide_arg = 1;
        else if (sp.wsize == 'h') wide_arg = 0;
        else if (sp.conv == 'S' || sp.conv == 'C') wide_arg = legacy ? !wide : 1;
        else wide_arg = legacy ? wide : 0;
        switch (sp.conv) {
        case 'd': case 'i': {
            uint64_t v = va_u64(ap);
            int64_t s = sp.size == 'L' ? (int64_t)v : sp.size == 'h' ? (short)v : sp.size == 'H' ? (signed char)v
                                                                   : (int32_t)v;
            fmt_int(o, &sp, (uint64_t)s, 1);
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            uint64_t v = va_u64(ap);
            if (sp.size != 'L') v = sp.size == 'h' ? (uint16_t)v : sp.size == 'H' ? (uint8_t)v : (uint32_t)v;
            fmt_int(o, &sp, v, 0);
            break;
        }
        case 'p': {
            uint64_t v = va_u64(ap);
            sp.conv = 'X';
            if (sp.prec < 16) sp.prec = 16;
            if (sp.hash) sp.conv = 'x';
            fmt_int(o, &sp, v, 0);
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
            fmt_float(o, &sp, va_dbl(ap), opts);
            break;
        case 'c': case 'C':
            fmt_char(o, &sp, va_u64(ap), wide_arg);
            break;
        case 's': case 'S':
            fmt_string(o, &sp, VA_PTR(ap), wide_arg, -1);
            break;
        case 'Z': {
            /* ANSI_STRING or UNICODE_STRING: length in bytes, then the buffer */
            const struct { uint16_t len, max; uint32_t pad; void *buf; } *s = VA_PTR(ap);
            int w = sp.wsize == 'l';
            if (!s || !s->buf) fmt_string(o, &sp, NULL, 0, -1);
            else fmt_string(o, &sp, s->buf, w, w ? s->len / 2 : s->len);
            break;
        }
        case 'n': {
            void *p = VA_PTR(ap);
            if (!(opts & PF_ALLOW_N) && !count_output) {
                crt_inval(W_EINVAL);
                return -1;
            }
            long n = o->len - start_len;
            if (!p) break;
            if (sp.size == 'L') *(int64_t *)p = n;
            else if (sp.size == 'h') *(short *)p = n;
            else if (sp.size == 'H') *(signed char *)p = n;
            else *(int32_t *)p = n;
            break;
        }
        case '%':
            out_bytes(o, "%", 1);
            break;
        default:
            if (opts & PF_LEGACY_MSVCRT) {
                /* msvcrt prints what it doesn't know */
                if (wide) out_utf16(o, (const WCHAR *)fmt + pct + 1, i - pct - 1);
                else out_bytes(o, (const char *)fmt + pct + 1, i - pct - 1);
                break;
            }
            crt_inval(W_EINVAL);
            return -1;
        }
    }
    if (o->oom) {
        crt_set_errno(W_ENOMEM);
        return -1;
    }
    return o->len - start_len;
}

/*
 * Into a caller's buffer, with ucrt's __stdio_common_vsprintf rules:
 *  - buf NULL: only count;
 *  - LEGACY_VSPRINTF_NULL_TERMINATION (_vsnprintf, sprintf): as much as
 *    fits, the NUL too if there's room; -1 if it didn't all fit;
 *  - otherwise the result is cut to n - 1 units and always ended with a
 *    NUL; STANDARD_SNPRINTF_BEHAVIOR (snprintf) returns the full length,
 *    and without it a cut result is -2 (-1 for n == 0).
 */
int crt_sprintf_core(unsigned long opts, void *buf, size_t n, int wide, const void *fmt, char **ap)
{
    struct obuf o = {.wide = wide};
    long r = crt_format(&o, fmt, ap, opts);
    if (r < 0) {
        obuf_free(&o);
        if (buf && n) {
            if (wide) *(WCHAR *)buf = 0;
            else *(char *)buf = 0;
        }
        return -1;
    }
    size_t usz = wide ? 2 : 1;
    if (r > 0x7fffffff) {
        obuf_free(&o);
        crt_set_errno(W_ERANGE);
        return -1;
    }
    int ret = (int)r;
    if (!buf) {
        obuf_free(&o);
        return ret;
    }
    size_t len = r;
    if (opts & PF_LEGACY_VSPRINTF_NULL) {
        size_t put = len < n ? len : n;
        memcpy(buf, o.data, put * usz);
        if (len < n) {
            if (wide) ((WCHAR *)buf)[len] = 0;
            else ((char *)buf)[len] = 0;
        }
        obuf_free(&o);
        return len > n ? -1 : ret;
    }
    if (len >= n) {
        if (n) {
            memcpy(buf, o.data, (n - 1) * usz);
            if (wide) ((WCHAR *)buf)[n - 1] = 0;
            else ((char *)buf)[n - 1] = 0;
        }
        obuf_free(&o);
        if (opts & PF_STANDARD_SNPRINTF) return ret;
        return n ? -2 : -1;
    }
    memcpy(buf, o.data, len * usz);
    if (wide) ((WCHAR *)buf)[len] = 0;
    else ((char *)buf)[len] = 0;
    obuf_free(&o);
    return ret;
}

int crt_fprintf_core(unsigned long opts, struct crt_file *f, int wide, const void *fmt, char **ap)
{
    if (!f) return crt_inval(W_EINVAL), -1;
    struct obuf o = {.wide = wide};
    long r = crt_format(&o, fmt, ap, opts);
    if (r < 0) {
        obuf_free(&o);
        return -1;
    }
    int ret = (int)r;
    crt_lock_file(f);
    if (wide) {
        for (long k = 0; k < r; k++)
            if (crt_fputwc_nolock(((WCHAR *)o.data)[k], f) == (int)CRT_WEOF) {
                ret = -1;
                break;
            }
    } else if (r && crt_fwrite_nolock(o.data, 1, r, f) != (size_t)r) {
        ret = -1;
    }
    crt_stream_done(f);
    crt_unlock_file(f);
    obuf_free(&o);
    return ret;
}

/* ---- scanf ---- */

struct in {
    int wide;
    const void *s;          /* a string, or NULL for the stream */
    long limit;             /* units of s that may be read, or -1 */
    long pos;
    struct crt_file *f;
    long count;             /* units consumed, for %n */
    int eof;
};

static int in_get(struct in *in)
{
    int c;
    if (in->s) {
        if (in->limit >= 0 && in->pos >= in->limit) c = -1;
        else c = in->wide ? ((const WCHAR *)in->s)[in->pos] : ((const uint8_t *)in->s)[in->pos];
        if (c == 0) c = -1;
        if (c >= 0) in->pos++;
    } else {
        c = in->wide ? crt_fgetwc_nolock(in->f) : crt_fgetc_nolock(in->f);
        if (in->wide && c == (int)CRT_WEOF) c = -1;
    }
    if (c < 0) in->eof = 1;
    else in->count++;
    return c;
}

static void in_unget(struct in *in, int c)
{
    if (c < 0) return;
    in->count--;
    if (in->s) in->pos--;
    else if (in->wide) crt_ungetwc_nolock(c, in->f);
    else crt_ungetc_nolock(c, in->f);
}

static int is_space(int c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* a [set]: returns the index after the ']' */
static size_t scan_set(const void *fmt, int wide, size_t i, uint8_t *set /* 8192 bytes: bit per unit */, int *neg)
{
    memset(set, 0, 8192);
    *neg = 0;
    if (fch(fmt, wide, i) == '^') {
        *neg = 1;
        i++;
    }
    size_t first = i;
    for (;;) {
        unsigned c = fch(fmt, wide, i);
        if (!c) return i;
        if (c == ']' && i > first) return i + 1;
        if (fch(fmt, wide, i + 1) == '-' && fch(fmt, wide, i + 2) && fch(fmt, wide, i + 2) != ']') {
            unsigned a = c, b = fch(fmt, wide, i + 2);
            if (a > b) {
                unsigned t = a;
                a = b;
                b = t;
            }
            for (unsigned x = a; x <= b; x++) set[x >> 3] |= 1 << (x & 7);
            i += 3;
        } else {
            set[c >> 3] |= 1 << (c & 7);
            i++;
        }
    }
}

static int scan_core(struct in *in, const void *fmt, char **ap, unsigned long opts)
{
    int wide = in->wide;
    int legacy = (opts & SF_LEGACY_WIDE) != 0;
    int assigned = 0, converted = 0;
    static __thread uint8_t setbits[8192];
    if (!fmt) return crt_inval(W_EINVAL), -1;
    for (size_t i = 0;;) {
        unsigned fc = fch(fmt, wide, i);
        if (!fc) break;
        if (is_space(fc)) {
            while (is_space(fch(fmt, wide, i))) i++;
            int c;
            while ((c = in_get(in)) >= 0 && is_space(c)) {
            }
            in_unget(in, c);
            continue;
        }
        if (fc != '%' || fch(fmt, wide, i + 1) == '%') {
            if (fc == '%') {
                i++;
                int c;
                while ((c = in_get(in)) >= 0 && is_space(c)) {
                }
                if (c != '%') {
                    in_unget(in, c);
                    goto stop;
                }
                i++;
                continue;
            }
            int c = in_get(in);
            if (c != (int)fc) {
                in_unget(in, c);
                goto stop;
            }
            i++;
            continue;
        }
        i++;
        int skip = 0;
        if (fch(fmt, wide, i) == '*') {
            skip = 1;
            i++;
        }
        long width = 0;
        while (fch(fmt, wide, i) >= '0' && fch(fmt, wide, i) <= '9') width = width * 10 + (fch(fmt, wide, i++) - '0');
        int size = 0, wsize = 0;
        for (int done = 0; !done;) {
            switch (fch(fmt, wide, i)) {
            case 'h':
                i++;
                if (fch(fmt, wide, i) == 'h') {
                    i++;
                    size = 'H';
                } else {
                    size = 'h';
                }
                wsize = 'h';
                break;
            case 'l':
                i++;
                if (fch(fmt, wide, i) == 'l') {
                    i++;
                    size = 'L';
                } else {
                    size = 'l';
                    wsize = 'l';
                }
                break;
            case 'w':
                i++;
                wsize = 'l';
                break;
            case 'L': case 'j': case 'z': case 't':
                i++;
                size = 'L';
                break;
            case 'I':
                if (fch(fmt, wide, i + 1) == '6' && fch(fmt, wide, i + 2) == '4') i += 3, size = 'L';
                else if (fch(fmt, wide, i + 1) == '3' && fch(fmt, wide, i + 2) == '2') i += 3, size = 'l';
                else i++, size = 'L';
                break;
            default:
                done = 1;
            }
        }
        unsigned conv = fch(fmt, wide, i);
        if (!conv) break;
        i++;
        int wide_dst;
        if (wsize == 'l') wide_dst = 1;
        else if (wsize == 'h') wide_dst = 0;
        else if (conv == 'S' || conv == 'C') wide_dst = legacy ? !wide : 1;
        else wide_dst = legacy ? wide : 0;
        if (conv == 'n') {
            if (!skip) {
                void *p = VA_PTR(ap);
                if (size == 'L') *(int64_t *)p = in->count;
                else if (size == 'h') *(short *)p = in->count;
                else if (size == 'H') *(char *)p = in->count;
                else *(int32_t *)p = in->count;
            }
            continue;
        }
        if (conv != 'c' && conv != 'C' && conv != '[') {
            int c;
            while ((c = in_get(in)) >= 0 && is_space(c)) {
            }
            in_unget(in, c);
        }
        switch (conv) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'p': {
            char buf[80];
            int n = 0, c = in_get(in);
            long lim = width ? width : 79;
            if (lim > 79) lim = 79;
            if ((c == '-' || c == '+') && n < lim) {
                buf[n++] = c;
                c = in_get(in);
            }
            int base = conv == 'o' ? 8 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : conv == 'i' ? 0 : 10;
            if ((base == 0 || base == 16) && c == '0' && n < lim) {
                buf[n++] = c;
                c = in_get(in);
                if ((c == 'x' || c == 'X') && n < lim) {
                    buf[n++] = c;
                    c = in_get(in);
                    base = 16;
                } else if (base == 0) {
                    base = 8;
                }
            }
            if (!base) base = 10;
            int digits = 0;
            while (c >= 0 && n < lim) {
                int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10
                      : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
                if (v >= base) break;
                buf[n++] = c;
                digits++;
                c = in_get(in);
            }
            in_unget(in, c);
            if (!digits && !(n && buf[n - 1] == '0')) goto stop;
            buf[n] = 0;
            /* overflow wraps, as on Windows */
            const char *p = buf;
            int neg = 0;
            if (*p == '-' || *p == '+') neg = *p++ == '-';
            uint64_t v = strtoull(p, NULL, base);
            if (neg) v = -v;
            converted++;
            if (skip) break;
            void *dst = VA_PTR(ap);
            if (conv == 'p' || size == 'L') *(uint64_t *)dst = v;
            else if (size == 'h') *(uint16_t *)dst = v;
            else if (size == 'H') *(uint8_t *)dst = v;
            else *(uint32_t *)dst = v;
            assigned++;
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
            char buf[512];
            int n = 0, c = in_get(in);
            long lim = width ? width : 511;
            if (lim > 511) lim = 511;
            /* the longest prefix of a number strtod could read */
            while (c >= 0 && n < lim) {
                int ok = (c >= '0' && c <= '9') || c == '.' ||
                         ((c == '+' || c == '-') && (n == 0 || buf[n - 1] == 'e' || buf[n - 1] == 'E' ||
                                                     buf[n - 1] == 'p' || buf[n - 1] == 'P')) ||
                         c == 'e' || c == 'E' || c == 'x' || c == 'X' || c == 'p' || c == 'P' ||
                         (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') ||
                         c == 'i' || c == 'n' || c == 't' || c == 'y' || c == 'I' || c == 'N' || c == 'T' || c == 'Y';
                if (!ok) break;
                buf[n++] = c;
                c = in_get(in);
            }
            buf[n] = 0;
            char *end;
            double v = strtod(buf, &end);
            /* give back what strtod didn't use (as far as we can) */
            in_unget(in, c);
            for (long k = n - 1; k >= end - buf; k--) {
                if (in->s) in_unget(in, buf[k]);
                else if (k == n - 1) {
                    /* a stream takes back one character: the rest is lost, as on Windows */
                }
            }
            if (end == buf) goto stop;
            converted++;
            if (skip) break;
            void *dst = VA_PTR(ap);
            if (size == 'l' || size == 'L') *(double *)dst = v;
            else *(float *)dst = (float)v;
            assigned++;
            break;
        }
        case 'c': case 'C': case 's': case 'S': case '[': {
            int is_c = conv == 'c' || conv == 'C';
            int neg = 0;
            if (conv == '[') i = scan_set(fmt, wide, i, setbits, &neg);
            long lim = width ? width : is_c ? 1 : 0x7fffffff;
            void *dst = skip ? NULL : VA_PTR(ap);
            size_t cap = (size_t)-1;
            if ((opts & SF_SECURE) && !skip) cap = (uint32_t)va_u64(ap);
            /* collect the units first */
            struct obuf got = {.wide = wide};
            int c;
            long n = 0;
            while (n < lim && (c = in_get(in)) >= 0) {
                int take;
                if (is_c) take = 1;
                else if (conv == '[') take = c < 65536 && !!(setbits[c >> 3] & (1 << (c & 7))) != neg;
                else take = !is_space(c);
                if (!take) {
                    in_unget(in, c);
                    break;
                }
                if (obuf_room(&got, 1)) {
                    if (wide) ((WCHAR *)got.data)[got.len++] = c;
                    else ((char *)got.data)[got.len++] = c;
                }
                n++;
            }
            if (n == 0 || (is_c && n < lim)) {
                obuf_free(&got);
                goto stop;
            }
            converted++;
            if (skip) {
                obuf_free(&got);
                break;
            }
            /* convert to the destination's kind */
            struct obuf conv_out = {.wide = wide_dst};
            if (wide) out_utf16(&conv_out, got.data, got.len);
            else out_utf8(&conv_out, got.data, got.len);
            obuf_free(&got);
            size_t units = conv_out.len + (is_c ? 0 : 1);
            if (units > cap) {
                /* the secure versions: too small a buffer stops the scan */
                if (cap) {
                    if (wide_dst) ((WCHAR *)dst)[0] = 0;
                    else ((char *)dst)[0] = 0;
                }
                obuf_free(&conv_out);
                crt_set_errno(W_ENOMEM);
                goto stop;
            }
            memcpy(dst, conv_out.data ? conv_out.data : "", conv_out.len * (wide_dst ? 2 : 1));
            if (!is_c) {
                if (wide_dst) ((WCHAR *)dst)[conv_out.len] = 0;
                else ((char *)dst)[conv_out.len] = 0;
            }
            obuf_free(&conv_out);
            assigned++;
            break;
        }
        default:
            goto stop;
        }
    }
stop:
    if (!converted && in->eof) return -1;
    return assigned;
}

int crt_sscanf_core(unsigned long opts, const void *s, long n, int wide, const void *fmt, char **ap)
{
    if (!s) return crt_inval(W_EINVAL), -1;
    struct in in = {.wide = wide, .s = s, .limit = n};
    return scan_core(&in, fmt, ap, opts);
}

int crt_fscanf_core(unsigned long opts, struct crt_file *f, int wide, const void *fmt, char **ap)
{
    if (!f) return crt_inval(W_EINVAL), -1;
    struct in in = {.wide = wide, .f = f, .limit = -1};
    crt_lock_file(f);
    int r = scan_core(&in, fmt, ap, opts);
    crt_unlock_file(f);
    return r;
}

/* ---- the exported functions ---- */

typedef struct crt_file FILE_;

/* ucrt: everything goes through these */
WINAPI int crt___stdio_common_vfprintf(uint64_t opts, FILE_ *f, const char *fmt, void *locale, char *ap)
{
    return crt_fprintf_core(opts, f, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vfprintf_s(uint64_t opts, FILE_ *f, const char *fmt, void *locale, char *ap)
{
    return crt_fprintf_core(opts, f, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vfprintf_p(uint64_t opts, FILE_ *f, const char *fmt, void *locale, char *ap)
{
    return crt_fprintf_core(opts, f, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vfwprintf(uint64_t opts, FILE_ *f, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_fprintf_core(opts, f, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vfwprintf_s(uint64_t opts, FILE_ *f, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_fprintf_core(opts, f, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vfwprintf_p(uint64_t opts, FILE_ *f, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_fprintf_core(opts, f, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vsprintf(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap)
{
    return crt_sprintf_core(opts, buf, n, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vsprintf_p(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap)
{
    return crt_sprintf_core(opts, buf, n, 0, fmt, &ap);
}

/* the _s versions: a buffer too small is an invalid argument */
static int sprintf_s_core(uint64_t opts, void *buf, size_t n, int wide, const void *fmt, char **ap)
{
    if (!buf || !n || !fmt) return crt_inval(W_EINVAL), -1;
    int r = crt_sprintf_core((opts | PF_STANDARD_SNPRINTF) & ~(uint64_t)PF_LEGACY_VSPRINTF_NULL, buf, n, wide, fmt, ap);
    if (r >= 0 && (size_t)r >= n) {
        if (wide) *(WCHAR *)buf = 0;
        else *(char *)buf = 0;
        crt_inval(W_ERANGE);
        return -1;
    }
    return r;
}

WINAPI int crt___stdio_common_vsprintf_s(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap)
{
    return sprintf_s_core(opts, buf, n, 0, fmt, &ap);
}

/* _vsnprintf_s: count may be _TRUNCATE ((size_t)-1): cut, return -1 */
static int snprintf_s_core(uint64_t opts, void *buf, size_t n, size_t count, int wide, const void *fmt, char **ap)
{
    if (!buf || !n || !fmt) return crt_inval(W_EINVAL), -1;
    if (count == (size_t)-1) {
        int r = crt_sprintf_core(PF_STANDARD_SNPRINTF | (opts & ~(uint64_t)PF_LEGACY_VSPRINTF_NULL), buf, n, wide, fmt, ap);
        if (r >= 0 && (size_t)r >= n) {
            crt_set_errno(W_STRUNCATE);
            return -1;
        }
        return r;
    }
    if (count >= n) return sprintf_s_core(opts, buf, n, wide, fmt, ap);
    int r = crt_sprintf_core(PF_STANDARD_SNPRINTF | (opts & ~(uint64_t)PF_LEGACY_VSPRINTF_NULL), buf, count + 1, wide, fmt, ap);
    if (r >= 0 && (size_t)r > count) {
        if (wide) *(WCHAR *)buf = 0;
        else *(char *)buf = 0;
        crt_inval(W_ERANGE);
        return -1;
    }
    return r;
}

WINAPI int crt___stdio_common_vsnprintf_s(uint64_t opts, char *buf, size_t n, size_t count, const char *fmt,
                                          void *locale, char *ap)
{
    return snprintf_s_core(opts, buf, n, count, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vswprintf(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_sprintf_core(opts, buf, n, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vswprintf_p(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_sprintf_core(opts, buf, n, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vswprintf_s(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale, char *ap)
{
    return sprintf_s_core(opts, buf, n, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vsnwprintf_s(uint64_t opts, WCHAR *buf, size_t n, size_t count, const WCHAR *fmt,
                                           void *locale, char *ap)
{
    return snprintf_s_core(opts, buf, n, count, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vfscanf(uint64_t opts, FILE_ *f, const char *fmt, void *locale, char *ap)
{
    return crt_fscanf_core(opts, f, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vfwscanf(uint64_t opts, FILE_ *f, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_fscanf_core(opts, f, 1, fmt, &ap);
}

WINAPI int crt___stdio_common_vsscanf(uint64_t opts, const char *s, size_t n, const char *fmt, void *locale, char *ap)
{
    return crt_sscanf_core(opts, s, (long)n, 0, fmt, &ap);
}

WINAPI int crt___stdio_common_vswscanf(uint64_t opts, const WCHAR *s, size_t n, const WCHAR *fmt, void *locale, char *ap)
{
    return crt_sscanf_core(opts, s, (long)n, 1, fmt, &ap);
}

/* msvcrt: the classic functions, with its rules */
#define MSV PF_MSVCRT

WINAPI int crt_vfprintf(FILE_ *f, const char *fmt, char *ap)
{
    return crt_fprintf_core(MSV, f, 0, fmt, &ap);
}

WINAPI int crt_vprintf(const char *fmt, char *ap)
{
    return crt_fprintf_core(MSV, crt_stdstream(1), 0, fmt, &ap);
}

WINAPI int crt_fprintf(FILE_ *f, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, f, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_printf(const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, crt_stdstream(1), 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vfwprintf(FILE_ *f, const WCHAR *fmt, char *ap)
{
    return crt_fprintf_core(MSV, f, 1, fmt, &ap);
}

WINAPI int crt_vwprintf(const WCHAR *fmt, char *ap)
{
    return crt_fprintf_core(MSV, crt_stdstream(1), 1, fmt, &ap);
}

WINAPI int crt_fwprintf(FILE_ *f, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, f, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_wprintf(const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, crt_stdstream(1), 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

/* sprintf: no limit */
WINAPI int crt_vsprintf(char *buf, const char *fmt, char *ap)
{
    return crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, (size_t)-1 >> 1, 0, fmt, &ap);
}

WINAPI int crt_sprintf(char *buf, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, (size_t)-1 >> 1, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt__vsnprintf(char *buf, size_t n, const char *fmt, char *ap)
{
    return crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, n, 0, fmt, &ap);
}

WINAPI int crt__snprintf(char *buf, size_t n, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, n, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

/* C99's, which msvcrt.dll of Windows 10 has too */
WINAPI int crt_vsnprintf(char *buf, size_t n, const char *fmt, char *ap)
{
    int r = crt_sprintf_core(MSV | PF_STANDARD_SNPRINTF, buf, n, 0, fmt, &ap);
    return r < 0 ? -1 : r;
}

WINAPI int crt_snprintf(char *buf, size_t n, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV | PF_STANDARD_SNPRINTF, buf, n, 0, fmt, &ap);
    MS_VA_END(ap);
    return r < 0 ? -1 : r;
}

WINAPI int crt__vscprintf(const char *fmt, char *ap)
{
    return crt_sprintf_core(MSV, NULL, 0, 0, fmt, &ap);
}

WINAPI int crt__scprintf(const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV, NULL, 0, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vsprintf_s(char *buf, size_t n, const char *fmt, char *ap)
{
    return sprintf_s_core(MSV, buf, n, 0, fmt, &ap);
}

WINAPI int crt_sprintf_s(char *buf, size_t n, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = sprintf_s_core(MSV, buf, n, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt__vsnprintf_s(char *buf, size_t n, size_t count, const char *fmt, char *ap)
{
    return snprintf_s_core(MSV, buf, n, count, 0, fmt, &ap);
}

WINAPI int crt__snprintf_s(char *buf, size_t n, size_t count, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = snprintf_s_core(MSV, buf, n, count, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_printf_s(const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, crt_stdstream(1), 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_fprintf_s(FILE_ *f, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, f, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

/* msvcrt's swprintf has no size (the "legacy" one); _snwprintf has */
WINAPI int crt_swprintf(WCHAR *buf, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, (size_t)-1 >> 2, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vswprintf(WCHAR *buf, const WCHAR *fmt, char *ap)
{
    return crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, (size_t)-1 >> 2, 1, fmt, &ap);
}

WINAPI int crt__swprintf(WCHAR *buf, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, (size_t)-1 >> 2, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt__vsnwprintf(WCHAR *buf, size_t n, const WCHAR *fmt, char *ap)
{
    return crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, n, 1, fmt, &ap);
}

WINAPI int crt__snwprintf(WCHAR *buf, size_t n, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV | PF_LEGACY_VSPRINTF_NULL, buf, n, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_swprintf_s(WCHAR *buf, size_t n, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = sprintf_s_core(MSV, buf, n, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vswprintf_s(WCHAR *buf, size_t n, const WCHAR *fmt, char *ap)
{
    return sprintf_s_core(MSV, buf, n, 1, fmt, &ap);
}

WINAPI int crt__snwprintf_s(WCHAR *buf, size_t n, size_t count, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = snprintf_s_core(MSV, buf, n, count, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt__vsnwprintf_s(WCHAR *buf, size_t n, size_t count, const WCHAR *fmt, char *ap)
{
    return snprintf_s_core(MSV, buf, n, count, 1, fmt, &ap);
}

WINAPI int crt__vscwprintf(const WCHAR *fmt, char *ap)
{
    return crt_sprintf_core(MSV, NULL, 0, 1, fmt, &ap);
}

WINAPI int crt__scwprintf(const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sprintf_core(MSV, NULL, 0, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_wprintf_s(const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, crt_stdstream(1), 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_fwprintf_s(FILE_ *f, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fprintf_core(MSV, f, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

/* scanf family (msvcrt) */
#define MSS (SF_LEGACY_WIDE | SF_LEGACY_MSVCRT)

WINAPI int crt_sscanf(const char *s, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sscanf_core(MSS, s, -1, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_sscanf_s(const char *s, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sscanf_core(MSS | SF_SECURE, s, -1, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt__snscanf(const char *s, size_t n, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sscanf_core(MSS, s, (long)n, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vsscanf(const char *s, const char *fmt, char *ap)
{
    return crt_sscanf_core(MSS, s, -1, 0, fmt, &ap);
}

WINAPI int crt_fscanf(FILE_ *f, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS, f, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_fscanf_s(FILE_ *f, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS | SF_SECURE, f, 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vfscanf(FILE_ *f, const char *fmt, char *ap)
{
    return crt_fscanf_core(MSS, f, 0, fmt, &ap);
}

WINAPI int crt_scanf(const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS, crt_stdstream(0), 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_scanf_s(const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS | SF_SECURE, crt_stdstream(0), 0, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_vscanf(const char *fmt, char *ap)
{
    return crt_fscanf_core(MSS, crt_stdstream(0), 0, fmt, &ap);
}

WINAPI int crt_swscanf(const WCHAR *s, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sscanf_core(MSS, s, -1, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_swscanf_s(const WCHAR *s, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_sscanf_core(MSS | SF_SECURE, s, -1, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_fwscanf(FILE_ *f, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS, f, 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_wscanf(const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS, crt_stdstream(0), 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int crt_wscanf_s(const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = crt_fscanf_core(MSS | SF_SECURE, crt_stdstream(0), 1, fmt, &ap);
    MS_VA_END(ap);
    return r;
}

/* %n in ucrt's printf is off unless the program turns it on */
WINAPI int crt__set_printf_count_output(int on)
{
    int old = count_output;
    count_output = on;
    return old;
}

WINAPI int crt__get_printf_count_output(void)
{
    return count_output;
}
