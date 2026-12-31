/*
 * text.c: UTF-16 (Windows' WCHAR strings) and UTF-8 (Ditto's), and the
 * path names of the two.
 *
 * Paths: Ditto's root is drive C:, so "C:\Users\a.txt" is "/Users/a.txt"
 * and "/home/x" is "C:\home\x".  Other drive letters are the disks Ditto
 * mounts under /mnt: "D:\" is "/mnt/d".  "\\?\" prefixes are dropped, and
 * the device names NUL, CON, CONIN$ and CONOUT$ are /dev/null and the
 * terminal.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "w64.h"

/* NULL counts as empty, as lstrlenW and RtlInitUnicodeString take it: many
 * Windows functions take an optional string (a window's title, an
 * object's name, a value's name) and pass the NULL on to here. */
size_t wlen(const WCHAR *s)
{
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

WCHAR wupper(WCHAR c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xe0 && c <= 0xfe && c != 0xf7) return c - 32;
    if (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) return c - 32;     /* Greek */
    if (c >= 0x430 && c <= 0x44f) return c - 32;                    /* Cyrillic */
    if (c >= 0x450 && c <= 0x45f) return c - 80;
    if (c >= 0xff41 && c <= 0xff5a) return c - 32;                  /* fullwidth */
    return c;
}

/* Returns the number of units written (it may stop short of cap); with
 * out == NULL counts.  Invalid UTF-8 becomes U+FFFD and sets *bad. */
size_t utf8_to_utf16(const char *s, size_t n, WCHAR *out, size_t cap, int *bad)
{
    const uint8_t *p = (const uint8_t *)s, *end = p + n;
    size_t k = 0;
    while (p < end) {
        uint32_t c = *p++;
        int more = 0;
        if (c >= 0xf0 && c < 0xf5) { c &= 7; more = 3; }
        else if (c >= 0xe0 && c < 0xf0) { c &= 15; more = 2; }
        else if (c >= 0xc2 && c < 0xe0) { c &= 31; more = 1; }
        else if (c >= 0x80) { c = 0xfffd; if (bad) *bad = 1; }
        const uint8_t *start = p;
        for (int i = 0; i < more; i++) {
            if (p >= end || (*p & 0xc0) != 0x80) { c = 0xfffd; if (bad) *bad = 1; p = start; more = 0; break; }
            c = c << 6 | (*p++ & 0x3f);
        }
        if (more && ((more == 2 && (c < 0x800 || (c >= 0xd800 && c < 0xe000))) ||
                     (more == 3 && (c < 0x10000 || c > 0x10ffff)))) {
            c = 0xfffd;
            if (bad) *bad = 1;
        }
        if (c >= 0x10000) {
            if (out) {
                if (k + 2 > cap) return k;
                out[k] = 0xd800 | ((c - 0x10000) >> 10);
                out[k + 1] = 0xdc00 | ((c - 0x10000) & 0x3ff);
            }
            k += 2;
        } else {
            if (out) {
                if (k + 1 > cap) return k;
                out[k] = c;
            }
            k++;
        }
    }
    return k;
}

size_t utf16_to_utf8(const WCHAR *s, size_t n, char *out, size_t cap, int *bad)
{
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) {
            c = 0x10000 + ((c - 0xd800) << 10) + (s[i + 1] - 0xdc00);
            i++;
        } else if (c >= 0xd800 && c < 0xe000) {
            c = 0xfffd;
            if (bad) *bad = 1;
        }
        char b[4];
        int m;
        if (c < 0x80) { b[0] = c; m = 1; }
        else if (c < 0x800) { b[0] = 0xc0 | c >> 6; b[1] = 0x80 | (c & 0x3f); m = 2; }
        else if (c < 0x10000) { b[0] = 0xe0 | c >> 12; b[1] = 0x80 | ((c >> 6) & 0x3f); b[2] = 0x80 | (c & 0x3f); m = 3; }
        else { b[0] = 0xf0 | c >> 18; b[1] = 0x80 | ((c >> 12) & 0x3f); b[2] = 0x80 | ((c >> 6) & 0x3f); b[3] = 0x80 | (c & 0x3f); m = 4; }
        if (out) {
            if (k + m > cap) return k;
            memcpy(out + k, b, m);
        }
        k += m;
    }
    return k;
}

char *w2u(const WCHAR *s, long n)
{
    if (!s) return NULL;
    size_t len = n < 0 ? wlen(s) : (size_t)n;
    size_t m = utf16_to_utf8(s, len, NULL, 0, NULL);
    char *out = malloc(m + 1);
    if (!out) return NULL;
    utf16_to_utf8(s, len, out, m, NULL);
    out[m] = 0;
    return out;
}

WCHAR *u2w(const char *s, long n, size_t *outlen)
{
    size_t len = n < 0 ? strlen(s) : (size_t)n;
    size_t m = utf8_to_utf16(s, len, NULL, 0, NULL);
    WCHAR *out = malloc((m + 1) * sizeof(WCHAR));
    if (!out) return NULL;
    utf8_to_utf16(s, len, out, m, NULL);
    out[m] = 0;
    if (outlen) *outlen = m;
    return out;
}

/* ---- paths ---- */

static int is_sep(char c)
{
    return c == '\\' || c == '/';
}

char *win_to_unix(const char *w)
{
    if (!w) return NULL;
    /* "\\?\" and "\??\" (NT paths) and "\\.\" (devices) */
    if ((is_sep(w[0]) && is_sep(w[1]) && (w[2] == '?' || w[2] == '.') && is_sep(w[3])) ||
        (is_sep(w[0]) && w[1] == '?' && w[2] == '?' && is_sep(w[3])))
        w += 4;
    const char *dev = w;
    if (!strcasecmp(dev, "NUL") || !strcasecmp(dev, "NUL:")) return strdup("/dev/null");
    if (!strcasecmp(dev, "CON") || !strcasecmp(dev, "CONIN$") || !strcasecmp(dev, "CONOUT$"))
        return strdup("/dev/tty");
    size_t n = strlen(w);
    char *out = malloc(n + 8);
    if (!out) return NULL;
    char *o = out;
    if (((w[0] >= 'a' && w[0] <= 'z') || (w[0] >= 'A' && w[0] <= 'Z')) && w[1] == ':') {
        char d = w[0] | 32;
        w += 2;
        if (d != 'c') {
            memcpy(o, "/mnt/", 5);
            o += 5;
            *o++ = d;
            if (*w && !is_sep(*w)) *o++ = '/';
        }
        /* "C:foo" is relative to the drive's current directory: treat as relative */
        if (!is_sep(*w) && d == 'c') { /* relative */ }
        else if (!*w && d == 'c') *o++ = '/';
    }
    for (; *w; w++) {
        char c = is_sep(*w) ? '/' : *w;
        if (c == '/' && o > out && o[-1] == '/') continue;
        *o++ = c;
    }
    /* "C:\dir\" -> "/dir" (but keep "/") */
    if (o - out > 1 && o[-1] == '/') o--;
    *o = 0;
    if (!*out) strcpy(out, ".");
    return out;
}

char *wwin_to_unix(const WCHAR *w)
{
    char *u = w2u(w, -1);
    if (!u) return NULL;
    char *r = win_to_unix(u);
    free(u);
    return r;
}

char *unix_to_win(const char *u)
{
    size_t n = strlen(u);
    char *out = malloc(n + 4);
    if (!out) return NULL;
    char *o = out;
    if (u[0] == '/') {
        if (!strncmp(u, "/mnt/", 5) && u[5] >= 'a' && u[5] <= 'z' && (u[6] == '/' || !u[6])) {
            *o++ = u[5] - 32;
            u += 6;
        } else {
            *o++ = 'C';
        }
        *o++ = ':';
        if (!*u) *o++ = '\\';
    }
    for (; *u; u++) *o++ = *u == '/' ? '\\' : *u;
    *o = 0;
    return out;
}
