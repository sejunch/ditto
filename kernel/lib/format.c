/*
 * format.c: a small, complete-enough printf engine for the kernel.
 *
 * Output goes through a sink callback in chunks, so the same code serves
 * printk (console), snprintf (buffers) and anything else.  No floating
 * point: the kernel never formats floats, and must not touch SSE state.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lib/format.h>
#include <lib/string.h>

enum {
    F_LEFT  = 1 << 0,   /* '-' */
    F_PLUS  = 1 << 1,   /* '+' */
    F_SPACE = 1 << 2,   /* ' ' */
    F_ZERO  = 1 << 3,   /* '0' */
    F_ALT   = 1 << 4,   /* '#' */
    F_UPPER = 1 << 5,
};

struct out {
    format_sink sink;
    void *ctx;
    int count;
};

static void emit(struct out *o, const char *s, size_t n)
{
    if (n) o->sink(o->ctx, s, n);
    o->count += (int)n;
}

static void pad(struct out *o, char c, int n)
{
    char buf[16];
    memset(buf, c, sizeof buf);
    while (n > 0) {
        int k = n < (int)sizeof buf ? n : (int)sizeof buf;
        emit(o, buf, (size_t)k);
        n -= k;
    }
}

/* Emit one converted field: prefix ("-", "0x"...), digits, with padding. */
static void field(struct out *o, const char *prefix, const char *digits, int ndigits,
                  int precision, int width, int flags)
{
    int plen = (int)strlen(prefix);
    int zeros = precision > ndigits ? precision - ndigits : 0;
    int total = plen + zeros + ndigits;
    int fill = width > total ? width - total : 0;

    if (!(flags & F_LEFT) && !(flags & F_ZERO && precision < 0)) pad(o, ' ', fill);
    emit(o, prefix, (size_t)plen);
    if (!(flags & F_LEFT) && (flags & F_ZERO) && precision < 0) pad(o, '0', fill);
    pad(o, '0', zeros);
    emit(o, digits, (size_t)ndigits);
    if (flags & F_LEFT) pad(o, ' ', fill);
}

static void integer(struct out *o, uint64_t v, bool negative, unsigned base,
                    int precision, int width, int flags)
{
    const char *set = (flags & F_UPPER) ? "0123456789ABCDEF" : "0123456789abcdef";
    char buf[24];
    int n = 0;
    char *end = buf + sizeof buf;

    /* C rule: precision 0 with value 0 produces no digits. */
    if (!(v == 0 && precision == 0)) {
        do {
            *--end = set[v % base];
            v /= base;
            n++;
        } while (v);
    }

    char prefix[3] = "";
    if (negative) strlcpy(prefix, "-", sizeof prefix);
    else if (flags & F_PLUS) strlcpy(prefix, "+", sizeof prefix);
    else if (flags & F_SPACE) strlcpy(prefix, " ", sizeof prefix);
    if (flags & F_ALT) {
        if (base == 16 && n && !(n == 1 && *end == '0'))
            strlcpy(prefix, (flags & F_UPPER) ? "0X" : "0x", sizeof prefix);
        else if (base == 8 && *end != '0') {
            if (precision <= n) precision = n + 1;
        }
    }
    field(o, prefix, end, n, precision, width, flags);
}

int vformat(format_sink sink, void *ctx, const char *fmt, va_list ap)
{
    struct out o = { sink, ctx, 0 };

    while (*fmt) {
        const char *lit = fmt;
        while (*fmt && *fmt != '%') fmt++;
        emit(&o, lit, (size_t)(fmt - lit));
        if (!*fmt) break;
        fmt++; /* '%' */

        int flags = 0;
        for (;; fmt++) {
            if (*fmt == '-') flags |= F_LEFT;
            else if (*fmt == '+') flags |= F_PLUS;
            else if (*fmt == ' ') flags |= F_SPACE;
            else if (*fmt == '0') flags |= F_ZERO;
            else if (*fmt == '#') flags |= F_ALT;
            else break;
        }

        int width = 0;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) { flags |= F_LEFT; width = -width; }
            fmt++;
        } else {
            while (isdigit(*fmt)) width = width * 10 + (*fmt++ - '0');
        }

        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            precision = 0;
            if (*fmt == '*') {
                precision = va_arg(ap, int);
                if (precision < 0) precision = -1;
                fmt++;
            } else {
                while (isdigit(*fmt)) precision = precision * 10 + (*fmt++ - '0');
            }
        }

        /* Length: 0 = int, 1 = long, 2 = long long, -1 = short, -2 = char. */
        int len = 0;
        switch (*fmt) {
        case 'h': fmt++; len = -1; if (*fmt == 'h') { fmt++; len = -2; } break;
        case 'l': fmt++; len = 1; if (*fmt == 'l') { fmt++; len = 2; } break;
        case 'z': case 't': case 'j': fmt++; len = 1; break;
        }

        char conv = *fmt ? *fmt++ : 0;
        switch (conv) {
        case 'd':
        case 'i': {
            int64_t v;
            if (len >= 1) v = va_arg(ap, int64_t);
            else v = va_arg(ap, int);
            if (len == -1) v = (short)v;
            if (len == -2) v = (signed char)v;
            uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
            integer(&o, mag, v < 0, 10, precision, width, flags);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            uint64_t v;
            if (len >= 1) v = va_arg(ap, uint64_t);
            else v = va_arg(ap, unsigned);
            if (len == -1) v = (unsigned short)v;
            if (len == -2) v = (unsigned char)v;
            if (conv == 'X') flags |= F_UPPER;
            unsigned base = conv == 'u' ? 10 : conv == 'o' ? 8 : 16;
            integer(&o, v, false, base, precision, width, flags);
            break;
        }
        case 'p': {
            void *p = va_arg(ap, void *);
            if (!p) {
                field(&o, "", "(null)", 6, -1, width, flags & F_LEFT);
            } else {
                integer(&o, (uint64_t)(uintptr_t)p, false, 16, -1, width, flags | F_ALT);
            }
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            field(&o, "", &c, 1, -1, width, flags & F_LEFT);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int n = (int)(precision >= 0 ? strnlen(s, (size_t)precision) : strlen(s));
            field(&o, "", s, n, -1, width, flags & F_LEFT);
            break;
        }
        case '%':
            emit(&o, "%", 1);
            break;
        case 0:
            break;
        default:
            /* Unknown conversion: show it rather than silently eat it. */
            emit(&o, "%", 1);
            emit(&o, &conv, 1);
            break;
        }
    }
    return o.count;
}

struct buf_ctx {
    char *buf;
    size_t size;
    size_t pos;
};

static void buf_sink(void *ctx, const char *s, size_t n)
{
    struct buf_ctx *b = ctx;
    if (b->size && b->pos < b->size - 1) {
        size_t room = b->size - 1 - b->pos;
        size_t k = n < room ? n : room;
        memcpy(b->buf + b->pos, s, k);
    }
    b->pos += n;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    struct buf_ctx b = { buf, size, 0 };
    int n = vformat(buf_sink, &b, fmt, ap);
    if (size) buf[b.pos < size ? b.pos : size - 1] = 0;
    return n;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
