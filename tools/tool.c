/*
 * tool.c: helpers shared by the tools in tools/ (see tool.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wctype.h>

const char *tool_name = "tool";

void die(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "%s: ", tool_name);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

void die_errno(const char *fmt, ...)
{
    int e = errno;
    va_list ap;
    fprintf(stderr, "%s: ", tool_name);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, ": %s\n", strerror(e));
    exit(1);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

void *xcalloc(size_t n, size_t m)
{
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) die("out of memory");
    return p;
}

void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

char *xstrndup(const char *s, size_t n)
{
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *xasprintf(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    return s;
}

void buf_reserve(struct buf *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra + 1) cap *= 2;
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
    b->data[b->len] = 0;
}

void buf_add(struct buf *b, const void *p, size_t n)
{
    buf_reserve(b, n);
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_addc(struct buf *b, int c)
{
    uint8_t ch = c;
    buf_add(b, &ch, 1);
}

void buf_adds(struct buf *b, const char *s) { buf_add(b, s, strlen(s)); }

void buf_printf(struct buf *b, const char *fmt, ...)
{
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) die("bad format");
    buf_reserve(b, n);
    vsnprintf((char *)b->data + b->len, n + 1, fmt, aq);
    va_end(aq);
    b->len += n;
}

void buf_zero(struct buf *b, size_t n)
{
    buf_reserve(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_free(struct buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

uint8_t *try_read_file(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct buf b = {0};
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) buf_reserve(&b, st.st_size);
    else buf_reserve(&b, 4096);
    for (;;) {
        buf_reserve(&b, 65536);
        ssize_t n = read(fd, b.data + b.len, b.cap - b.len - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            buf_free(&b);
            errno = e;
            return NULL;
        }
        if (n == 0) break;
        b.len += n;
    }
    close(fd);
    b.data[b.len] = 0;
    if (len) *len = b.len;
    return b.data;
}

uint8_t *read_file(const char *path, size_t *len)
{
    uint8_t *p = try_read_file(path, len);
    if (!p) die_errno("%s", path);
    return p;
}

void write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) die_errno("%s", path);
    if (len && fwrite(data, 1, len, f) != len) die_errno("%s", path);
    if (fclose(f)) die_errno("%s", path);
}

void write_file_if_changed(const char *path, const void *data, size_t len)
{
    size_t old_len;
    uint8_t *old = try_read_file(path, &old_len);
    bool same = old && old_len == len && memcmp(old, data, len) == 0;
    free(old);
    if (!same) write_file(path, data, len);
}

bool ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && memcmp(s + a - b, suffix, b) == 0;
}

int cmp_strp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* ---- text ---- */

size_t utf8_to_utf16(const char *s, uint16_t *out, size_t max)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t n = 0;
    while (*p) {
        uint32_t c = *p;
        if (c < 0x80) p++;
        else if (c < 0xE0 && p[1]) c = (c & 0x1F) << 6 | (p[1] & 0x3F), p += 2;
        else if (c < 0xF0 && p[1] && p[2]) c = (c & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F), p += 3;
        else if (p[1] && p[2] && p[3])
            c = (c & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F), p += 4;
        else c = 0xFFFD, p++;
        if (c >= 0x10000) {
            if (n + 2 > max) break;
            c -= 0x10000;
            out[n++] = 0xD800 + (c >> 10);
            out[n++] = 0xDC00 + (c & 0x3FF);
        } else {
            if (n + 1 > max) break;
            out[n++] = c;
        }
    }
    return n;
}

char *utf16_to_utf8(const uint16_t *u, size_t n)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (u[++i] - 0xDC00);
        else if (c >= 0xD800 && c < 0xE000)
            c = 0xFFFD;
        if (c < 0x80) {
            buf_addc(&b, c);
        } else if (c < 0x800) {
            buf_addc(&b, 0xC0 | c >> 6);
            buf_addc(&b, 0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            buf_addc(&b, 0xE0 | c >> 12);
            buf_addc(&b, 0x80 | (c >> 6 & 0x3F));
            buf_addc(&b, 0x80 | (c & 0x3F));
        } else {
            buf_addc(&b, 0xF0 | c >> 18);
            buf_addc(&b, 0x80 | (c >> 12 & 0x3F));
            buf_addc(&b, 0x80 | (c >> 6 & 0x3F));
            buf_addc(&b, 0x80 | (c & 0x3F));
        }
    }
    return (char *)b.data;
}

/* characters whose full upper case (Unicode's SpecialCasing) is more than
   one character */
bool upper_is_longer(uint32_t c)
{
    static const uint16_t one[] = {0x00DF, 0x0149, 0x01F0, 0x0390, 0x03B0, 0x0587, 0x1E96, 0x1E97, 0x1E98, 0x1E99,
                                   0x1E9A, 0x1F50, 0x1F52, 0x1F54, 0x1F56, 0x1FB2, 0x1FB3, 0x1FB4, 0x1FB6, 0x1FB7,
                                   0x1FBC, 0x1FC2, 0x1FC3, 0x1FC4, 0x1FC6, 0x1FC7, 0x1FCC, 0x1FD2, 0x1FD3, 0x1FD6,
                                   0x1FD7, 0x1FE2, 0x1FE3, 0x1FE4, 0x1FE6, 0x1FE7, 0x1FF2, 0x1FF3, 0x1FF4, 0x1FF6,
                                   0x1FF7, 0x1FFC};
    if ((c >= 0x1F80 && c <= 0x1FAF) || (c >= 0xFB00 && c <= 0xFB06) || (c >= 0xFB13 && c <= 0xFB17)) return true;
    for (size_t i = 0; i < sizeof one / sizeof one[0]; i++)
        if (one[i] == c) return true;
    return false;
}

void unicode_upcase(uint16_t *t)
{
    if (!setlocale(LC_CTYPE, "C.UTF-8") && !setlocale(LC_CTYPE, "C.utf8") && !setlocale(LC_CTYPE, "en_US.UTF-8"))
        die("no UTF-8 locale for the up-case table");
    for (uint32_t i = 0; i < 65536; i++) {
        t[i] = i;
        if (i >= 0xD800 && i < 0xE000) continue;
        wint_t u = towupper(i);
        if (u != i && u < 0x10000 && !upper_is_longer(i)) t[i] = u;
    }
}
