/*
 * tool.h: small helpers shared by the build and test tools in tools/,
 * which are C programs built for the build machine (build/host/).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_TOOL_H
#define DITTO_TOOL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The program's name in messages; set by each tool's main(). */
extern const char *tool_name;

/* Print "name: message" to stderr and exit 1. */
__attribute__((noreturn, format(printf, 1, 2))) void die(const char *fmt, ...);
/* The same with ": strerror(errno)" appended. */
__attribute__((noreturn, format(printf, 1, 2))) void die_errno(const char *fmt, ...);

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t m);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
__attribute__((format(printf, 1, 2))) char *xasprintf(const char *fmt, ...);

/* A growing byte buffer. */
struct buf {
    uint8_t *data;
    size_t len, cap;
};

void buf_reserve(struct buf *b, size_t extra);
void buf_add(struct buf *b, const void *p, size_t n);
void buf_addc(struct buf *b, int c);
void buf_adds(struct buf *b, const char *s);
__attribute__((format(printf, 2, 3))) void buf_printf(struct buf *b, const char *fmt, ...);
void buf_zero(struct buf *b, size_t n);
void buf_free(struct buf *b);

/* Read a whole file (NUL-terminated past its end); dies on failure. */
uint8_t *read_file(const char *path, size_t *len);
/* The same, but returns NULL (errno set) when it cannot be read. */
uint8_t *try_read_file(const char *path, size_t *len);
/* Write a whole file; dies on failure. */
void write_file(const char *path, const void *data, size_t len);
/* Write it only if the file does not already hold exactly this. */
void write_file_if_changed(const char *path, const void *data, size_t len);

/* Little-endian stores and loads. */
static inline void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static inline void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static inline void put64(uint8_t *p, uint64_t v) { put32(p, v); put32(p + 4, v >> 32); }
static inline uint16_t get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static inline uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }
static inline uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

static inline bool starts_with(const char *s, const char *prefix)
{
    while (*prefix)
        if (*s++ != *prefix++) return false;
    return true;
}
bool ends_with(const char *s, const char *suffix);

/* qsort comparator for an array of char * (strcmp order, which is the
   order of bytes, as Python sorts str of UTF-8 file names). */
int cmp_strp(const void *a, const void *b);

/* UTF-8 to UTF-16 units (at most max); the count.  UTF-16 to UTF-8, a
   lone surrogate read as U+FFFD; a new string. */
size_t utf8_to_utf16(const char *s, uint16_t *out, size_t max);
char *utf16_to_utf8(const uint16_t *u, size_t n);
/* The up-case table of exFAT and NTFS (65536 units): each character's
   Unicode upper case when that is one character (towupper in a UTF-8
   locale, without the characters whose full upper case is longer, which
   upper_is_longer tells); surrogates map to themselves. */
void unicode_upcase(uint16_t *t);
bool upper_is_longer(uint32_t c);

#endif
