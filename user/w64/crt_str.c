/*
 * crt_str.c: strings, character classes and number conversions of the
 * Windows C runtime.
 *
 * On Windows wchar_t is 16 bits (UTF-16) and long is 32 bits, so the
 * wide functions and the long conversions are written here rather than
 * borrowed from musl.  Multibyte text is always UTF-8 (code page 65001),
 * which is what Windows uses for a program that asks for the ".UTF8"
 * locale, and what Ditto's files and terminal hold.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "crt.h"

#define W_TRUNCATE ((size_t)-1)

/* ---- helpers the rest of the runtime uses ---- */

size_t crt_wlen(const WCHAR *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

WCHAR *crt_wcsdup_utf8(const char *s)
{
    size_t n = strlen(s);
    WCHAR *w = malloc((n + 1) * sizeof *w);
    if (!w) return NULL;
    size_t k = utf8_to_utf16(s, n, w, n, NULL);
    w[k] = 0;
    return w;
}

char *crt_utf8_dup(const WCHAR *s)
{
    size_t n = crt_wlen(s);
    char *u = malloc(n * 3 + 1);
    if (!u) return NULL;
    size_t k = utf16_to_utf8(s, n, u, n * 3, NULL);
    u[k] = 0;
    return u;
}

/* ---- character classes ---- */

#define C_UPPER 0x1
#define C_LOWER 0x2
#define C_DIGIT 0x4
#define C_SPACE 0x8
#define C_PUNCT 0x10
#define C_CONTROL 0x20
#define C_BLANK 0x40
#define C_HEX 0x80
#define C_LEADBYTE 0x8000
#define C_ALPHA (0x0100 | C_UPPER | C_LOWER)

/* entry 0 is EOF; the table a program sees starts at entry 1 */
static unsigned short ctab[257], wtab[256];
W64_DATA const unsigned short *crt__pctype = ctab + 1;
W64_DATA const unsigned short *crt__pwctype = wtab;
W64_DATA int crt___mb_cur_max = 4;

static unsigned short wflags(unsigned c)
{
    unsigned short f = 0;
    if (c < 0x80) {
        if (c >= 'A' && c <= 'Z') f |= C_UPPER | 0x100;
        if (c >= 'a' && c <= 'z') f |= C_LOWER | 0x100;
        if (c >= '0' && c <= '9') f |= C_DIGIT;
        if (c == ' ' || (c >= 9 && c <= 13)) f |= C_SPACE;
        if (c > 32 && c < 127 && !((c | 32) >= 'a' && (c | 32) <= 'z') && !(c >= '0' && c <= '9')) f |= C_PUNCT;
        if (c < 32 || c == 127) f |= C_CONTROL;
        if (c == ' ' || c == '\t') f |= C_BLANK;
        if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f')) f |= C_HEX;
        return f;
    }
    if (c >= 0xd800 && c < 0xe000) return 0;
    if (iswupper(c)) f |= C_UPPER | 0x100;
    if (iswlower(c)) f |= C_LOWER | 0x100;
    if (iswalpha(c)) f |= 0x100;
    if (iswdigit(c)) f |= C_DIGIT;
    if (iswspace(c)) f |= C_SPACE;
    if (iswpunct(c)) f |= C_PUNCT;
    if (iswcntrl(c)) f |= C_CONTROL;
    if (iswblank(c)) f |= C_BLANK;
    return f;
}

__attribute__((constructor)) static void ctype_init(void)
{
    for (int c = 0; c < 256; c++) {
        ctab[c + 1] = c < 0x80 ? wflags(c) : 0;
        wtab[c] = wflags(c);
    }
}

static int cflags(int c)
{
    if (c == -1) return 0;
    if (c < -1 || c > 255) return 0;
    return ctab[c + 1];
}

#define CTYPE(name, mask) \
    WINAPI int name(int c) { return cflags(c) & (mask); }
#define CTYPE_L(name, mask) \
    WINAPI int name(int c, void *loc) { return cflags(c) & (mask); }
#define WCTYPE(name, mask) \
    WINAPI int name(WCHAR c) { return wflags(c) & (mask); }
#define WCTYPE_L(name, mask) \
    WINAPI int name(WCHAR c, void *loc) { return wflags(c) & (mask); }

CTYPE(crt_isalpha, C_ALPHA)
CTYPE(crt_isupper, C_UPPER)
CTYPE(crt_islower, C_LOWER)
CTYPE(crt_isdigit, C_DIGIT)
CTYPE(crt_isxdigit, C_HEX)
CTYPE(crt_isspace, C_SPACE)
CTYPE(crt_ispunct, C_PUNCT)
CTYPE(crt_isalnum, C_ALPHA | C_DIGIT)
CTYPE(crt_isprint, C_ALPHA | C_DIGIT | C_PUNCT | C_BLANK)
CTYPE(crt_isgraph, C_ALPHA | C_DIGIT | C_PUNCT)
CTYPE(crt_iscntrl, C_CONTROL)
CTYPE(crt_isblank, C_BLANK)
CTYPE_L(crt__isalpha_l, C_ALPHA)
CTYPE_L(crt__isupper_l, C_UPPER)
CTYPE_L(crt__islower_l, C_LOWER)
CTYPE_L(crt__isdigit_l, C_DIGIT)
CTYPE_L(crt__isxdigit_l, C_HEX)
CTYPE_L(crt__isspace_l, C_SPACE)
CTYPE_L(crt__ispunct_l, C_PUNCT)
CTYPE_L(crt__isalnum_l, C_ALPHA | C_DIGIT)
CTYPE_L(crt__isprint_l, C_ALPHA | C_DIGIT | C_PUNCT | C_BLANK)
CTYPE_L(crt__isgraph_l, C_ALPHA | C_DIGIT | C_PUNCT)
CTYPE_L(crt__iscntrl_l, C_CONTROL)
CTYPE_L(crt__isblank_l, C_BLANK)
WCTYPE(crt_iswalpha, C_ALPHA)
WCTYPE(crt_iswupper, C_UPPER)
WCTYPE(crt_iswlower, C_LOWER)
WCTYPE(crt_iswdigit, C_DIGIT)
WCTYPE(crt_iswxdigit, C_HEX)
WCTYPE(crt_iswspace, C_SPACE)
WCTYPE(crt_iswpunct, C_PUNCT)
WCTYPE(crt_iswalnum, C_ALPHA | C_DIGIT)
WCTYPE(crt_iswprint, C_ALPHA | C_DIGIT | C_PUNCT | C_BLANK)
WCTYPE(crt_iswgraph, C_ALPHA | C_DIGIT | C_PUNCT)
WCTYPE(crt_iswcntrl, C_CONTROL)
WCTYPE(crt_iswblank, C_BLANK)
WCTYPE_L(crt__iswalpha_l, C_ALPHA)
WCTYPE_L(crt__iswupper_l, C_UPPER)
WCTYPE_L(crt__iswlower_l, C_LOWER)
WCTYPE_L(crt__iswdigit_l, C_DIGIT)
WCTYPE_L(crt__iswxdigit_l, C_HEX)
WCTYPE_L(crt__iswspace_l, C_SPACE)
WCTYPE_L(crt__iswpunct_l, C_PUNCT)
WCTYPE_L(crt__iswalnum_l, C_ALPHA | C_DIGIT)
WCTYPE_L(crt__iswprint_l, C_ALPHA | C_DIGIT | C_PUNCT | C_BLANK)
WCTYPE_L(crt__iswgraph_l, C_ALPHA | C_DIGIT | C_PUNCT)
WCTYPE_L(crt__iswcntrl_l, C_CONTROL)
WCTYPE_L(crt__iswblank_l, C_BLANK)

WINAPI int crt_iswascii(WCHAR c) { return c < 0x80; }

WINAPI int crt__isctype(int c, int mask) { return cflags(c) & mask; }
WINAPI int crt__isctype_l(int c, int mask, void *loc) { return cflags(c) & mask; }
WINAPI int crt_iswctype(WCHAR c, unsigned short mask) { return wflags(c) & mask; }
WINAPI int crt_is_wctype(WCHAR c, unsigned short mask) { return wflags(c) & mask; }
WINAPI int crt__iswctype_l(WCHAR c, unsigned short mask, void *loc) { return wflags(c) & mask; }
WINAPI int crt___isascii(int c) { return (unsigned)c < 0x80; }
WINAPI int crt___toascii(int c) { return c & 0x7f; }
WINAPI int crt___iscsym(int c) { return (cflags(c) & (C_ALPHA | C_DIGIT)) || c == '_'; }
WINAPI int crt___iscsymf(int c) { return (cflags(c) & C_ALPHA) || c == '_'; }
WINAPI int crt___iswcsym(WCHAR c) { return (wflags(c) & (C_ALPHA | C_DIGIT)) || c == '_'; }
WINAPI int crt___iswcsymf(WCHAR c) { return (wflags(c) & C_ALPHA) || c == '_'; }
WINAPI int crt_isleadbyte(int c) { return 0; }
WINAPI int crt__isleadbyte_l(int c, void *loc) { return 0; }
WINAPI const unsigned short *crt___pctype_func(void) { return crt__pctype; }
WINAPI const unsigned short *crt___pwctype_func(void) { return crt__pwctype; }
WINAPI const unsigned short **crt___p__pctype(void) { return &crt__pctype; }
WINAPI const unsigned short **crt___p__pwctype(void) { return &crt__pwctype; }
WINAPI int crt____mb_cur_max_func(void) { return crt___mb_cur_max; }
WINAPI int crt____mb_cur_max_l_func(void *loc) { return crt___mb_cur_max; }
WINAPI int *crt___p___mb_cur_max(void) { return &crt___mb_cur_max; }

WINAPI unsigned short crt_wctype(const char *name)
{
    static const struct {
        const char *n;
        unsigned short m;
    } t[] = {
        {"alnum", C_ALPHA | C_DIGIT}, {"alpha", C_ALPHA}, {"blank", C_BLANK},   {"cntrl", C_CONTROL},
        {"digit", C_DIGIT},           {"graph", C_ALPHA | C_DIGIT | C_PUNCT},   {"lower", C_LOWER},
        {"print", C_ALPHA | C_DIGIT | C_PUNCT | C_BLANK},                       {"punct", C_PUNCT},
        {"space", C_SPACE},           {"upper", C_UPPER},                       {"xdigit", C_HEX},
    };
    for (size_t i = 0; name && i < sizeof t / sizeof *t; i++)
        if (!strcmp(name, t[i].n)) return t[i].m;
    return 0;
}

static int lower_a(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int upper_a(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static WCHAR lower_w(WCHAR c) { return c < 0x80 ? lower_a(c) : (c >= 0xd800 && c < 0xe000) ? c : (WCHAR)towlower(c); }
static WCHAR upper_w(WCHAR c) { return c < 0x80 ? upper_a(c) : (c >= 0xd800 && c < 0xe000) ? c : (WCHAR)towupper(c); }

WINAPI int crt_tolower(int c) { return (unsigned)c < 256 ? lower_a(c) : c; }
WINAPI int crt_toupper(int c) { return (unsigned)c < 256 ? upper_a(c) : c; }
WINAPI int crt__tolower(int c) { return c + 32; }
WINAPI int crt__toupper(int c) { return c - 32; }
WINAPI int crt__tolower_l(int c, void *loc) { return crt_tolower(c); }
WINAPI int crt__toupper_l(int c, void *loc) { return crt_toupper(c); }
WINAPI WCHAR crt_towlower(WCHAR c) { return lower_w(c); }
WINAPI WCHAR crt_towupper(WCHAR c) { return upper_w(c); }
WINAPI WCHAR crt__towlower_l(WCHAR c, void *loc) { return lower_w(c); }
WINAPI WCHAR crt__towupper_l(WCHAR c, void *loc) { return upper_w(c); }

/* ---- narrow strings: musl's, behind the Windows calling convention ---- */

WINAPI void *crt_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
WINAPI void *crt_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
WINAPI void *crt_memset(void *d, int c, size_t n) { return memset(d, c, n); }
WINAPI int crt_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
WINAPI void *crt_memchr(const void *s, int c, size_t n) { return memchr(s, c, n); }
WINAPI size_t crt_strlen(const char *s) { return strlen(s); }
WINAPI size_t crt_strnlen(const char *s, size_t n) { return strnlen(s, n); }
WINAPI size_t crt_strnlen_s(const char *s, size_t n) { return s ? strnlen(s, n) : 0; }
WINAPI char *crt_strcpy(char *d, const char *s) { return strcpy(d, s); }
WINAPI char *crt_strncpy(char *d, const char *s, size_t n) { return strncpy(d, s, n); }
WINAPI char *crt_strcat(char *d, const char *s) { return strcat(d, s); }
WINAPI char *crt_strncat(char *d, const char *s, size_t n) { return strncat(d, s, n); }
WINAPI int crt_strcmp(const char *a, const char *b) { return strcmp(a, b); }
WINAPI int crt_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
WINAPI int crt_strcoll(const char *a, const char *b) { return strcmp(a, b); }
WINAPI int crt__strcoll_l(const char *a, const char *b, void *loc) { return strcmp(a, b); }
WINAPI int crt__strncoll(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
WINAPI char *crt_strchr(const char *s, int c) { return strchr(s, c); }
WINAPI char *crt_strrchr(const char *s, int c) { return strrchr(s, c); }
WINAPI char *crt_strstr(const char *h, const char *n) { return strstr(h, n); }
WINAPI size_t crt_strspn(const char *s, const char *a) { return strspn(s, a); }
WINAPI size_t crt_strcspn(const char *s, const char *a) { return strcspn(s, a); }
WINAPI char *crt_strpbrk(const char *s, const char *a) { return strpbrk(s, a); }
WINAPI size_t crt_strxfrm(char *d, const char *s, size_t n) { return strxfrm(d, s, n); }
WINAPI void *crt__memccpy(void *d, const void *s, int c, size_t n) { return memccpy(d, s, c, n); }
WINAPI void *crt_memccpy(void *d, const void *s, int c, size_t n) { return memccpy(d, s, c, n); }

WINAPI char *crt__strdup(const char *s)
{
    if (!s) return NULL;
    char *d = strdup(s);
    if (!d) crt_set_errno(W_ENOMEM);
    return d;
}

WINAPI char *crt_strdup(const char *s) { return crt__strdup(s); }

WINAPI int crt__stricmp(const char *a, const char *b)
{
    if (!a || !b) return crt_inval(W_EINVAL), 0x7fffffff;
    int ca, cb;
    do {
        ca = lower_a((unsigned char)*a++);
        cb = lower_a((unsigned char)*b++);
    } while (ca && ca == cb);
    return ca - cb;
}

WINAPI int crt__strnicmp(const char *a, const char *b, size_t n)
{
    if (!a || !b) return crt_inval(W_EINVAL), 0x7fffffff;
    int ca = 0, cb = 0;
    while (n--) {
        ca = lower_a((unsigned char)*a++);
        cb = lower_a((unsigned char)*b++);
        if (!ca || ca != cb) break;
    }
    return ca - cb;
}

WINAPI int crt__stricmp_l(const char *a, const char *b, void *loc) { return crt__stricmp(a, b); }
WINAPI int crt__strnicmp_l(const char *a, const char *b, size_t n, void *loc) { return crt__strnicmp(a, b, n); }
WINAPI int crt__strcmpi(const char *a, const char *b) { return crt__stricmp(a, b); }
WINAPI int crt__stricoll(const char *a, const char *b) { return crt__stricmp(a, b); }
WINAPI int crt__stricoll_l(const char *a, const char *b, void *loc) { return crt__stricmp(a, b); }
WINAPI int crt__strnicoll(const char *a, const char *b, size_t n) { return crt__strnicmp(a, b, n); }
WINAPI int crt__memicmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n--; x++, y++) {
        int d = lower_a(*x) - lower_a(*y);
        if (d) return d;
    }
    return 0;
}
WINAPI int crt__memicmp_l(const void *a, const void *b, size_t n, void *loc) { return crt__memicmp(a, b, n); }

WINAPI char *crt__strlwr(char *s)
{
    for (char *p = s; p && *p; p++) *p = lower_a((unsigned char)*p);
    return s;
}

WINAPI char *crt__strupr(char *s)
{
    for (char *p = s; p && *p; p++) *p = upper_a((unsigned char)*p);
    return s;
}

WINAPI int crt__strlwr_s(char *s, size_t n)
{
    if (!s || strnlen(s, n) == n) return crt_inval(W_EINVAL);
    crt__strlwr(s);
    return 0;
}

WINAPI int crt__strupr_s(char *s, size_t n)
{
    if (!s || strnlen(s, n) == n) return crt_inval(W_EINVAL);
    crt__strupr(s);
    return 0;
}

WINAPI char *crt__strlwr_l(char *s, void *loc) { return crt__strlwr(s); }
WINAPI char *crt__strupr_l(char *s, void *loc) { return crt__strupr(s); }

WINAPI char *crt__strrev(char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n / 2; i++) {
        char t = s[i];
        s[i] = s[n - 1 - i];
        s[n - 1 - i] = t;
    }
    return s;
}

WINAPI char *crt__strset(char *s, int c)
{
    for (char *p = s; *p; p++) *p = c;
    return s;
}

WINAPI char *crt__strnset(char *s, int c, size_t n)
{
    for (char *p = s; *p && n--; p++) *p = c;
    return s;
}

static __thread char *tok_next;
static __thread WCHAR *wtok_next;

static char *tok(char *s, const char *delim, char **ctx)
{
    if (!s) s = *ctx;
    if (!s) return NULL;
    s += strspn(s, delim);
    if (!*s) {
        *ctx = s;
        return NULL;
    }
    char *e = s + strcspn(s, delim);
    if (*e) *e++ = 0;
    *ctx = e;
    return s;
}

WINAPI char *crt_strtok(char *s, const char *delim) { return tok(s, delim, &tok_next); }

WINAPI char *crt_strtok_s(char *s, const char *delim, char **ctx)
{
    if (!delim || !ctx || (!s && !*ctx)) return crt_inval(W_EINVAL), NULL;
    return tok(s, delim, ctx);
}

/* the checked copies: on a bad argument the destination is emptied,
 * the program's invalid parameter handler runs, and errno is returned */
WINAPI int crt_strcpy_s(char *d, size_t n, const char *s)
{
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!s) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = strlen(s);
    if (k >= n) return d[0] = 0, crt_inval(W_ERANGE);
    memcpy(d, s, k + 1);
    return 0;
}

WINAPI int crt_strcat_s(char *d, size_t n, const char *s)
{
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!s) return d[0] = 0, crt_inval(W_EINVAL);
    size_t have = strnlen(d, n);
    if (have == n) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = strlen(s);
    if (have + k >= n) return d[0] = 0, crt_inval(W_ERANGE);
    memcpy(d + have, s, k + 1);
    return 0;
}

WINAPI int crt_strncpy_s(char *d, size_t n, const char *s, size_t count)
{
    if (!count && !d && !n) return 0;
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!count) return d[0] = 0, 0;
    if (!s) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = strnlen(s, count == W_TRUNCATE ? n : count);
    if (count == W_TRUNCATE && k >= n) {
        memcpy(d, s, n - 1);
        d[n - 1] = 0;
        return W_STRUNCATE;
    }
    if (k >= n) return d[0] = 0, crt_inval(W_ERANGE);
    memcpy(d, s, k);
    d[k] = 0;
    return 0;
}

WINAPI int crt_strncat_s(char *d, size_t n, const char *s, size_t count)
{
    if (!count && !d && !n) return 0;
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!s && count) return d[0] = 0, crt_inval(W_EINVAL);
    size_t have = strnlen(d, n);
    if (have == n) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = s ? strnlen(s, count == W_TRUNCATE ? n : count) : 0;
    if (have + k >= n) {
        if (count == W_TRUNCATE) {
            memcpy(d + have, s, n - 1 - have);
            d[n - 1] = 0;
            return W_STRUNCATE;
        }
        return d[0] = 0, crt_inval(W_ERANGE);
    }
    memcpy(d + have, s, k);
    d[have + k] = 0;
    return 0;
}

WINAPI int crt_memcpy_s(void *d, size_t n, const void *s, size_t count)
{
    if (!count) return 0;
    if (!d) return crt_inval(W_EINVAL);
    if (!s) return memset(d, 0, n), crt_inval(W_EINVAL);
    if (n < count) return memset(d, 0, n), crt_inval(W_ERANGE);
    memcpy(d, s, count);
    return 0;
}

WINAPI int crt_memmove_s(void *d, size_t n, const void *s, size_t count)
{
    if (!count) return 0;
    if (!d || !s) return crt_inval(W_EINVAL);
    if (n < count) return crt_inval(W_ERANGE);
    memmove(d, s, count);
    return 0;
}

/* ---- wide strings ---- */

WINAPI size_t crt_wcslen(const WCHAR *s) { return crt_wlen(s); }

WINAPI size_t crt_wcsnlen(const WCHAR *s, size_t n)
{
    size_t k = 0;
    while (k < n && s[k]) k++;
    return k;
}

WINAPI size_t crt_wcsnlen_s(const WCHAR *s, size_t n) { return s ? crt_wcsnlen(s, n) : 0; }

/* wcslen itself, exported (crt_wcslen is ours, with the System V convention) */
WINAPI size_t crt_wcslen_export(const WCHAR *s);

WINAPI WCHAR *crt_wcscpy(WCHAR *d, const WCHAR *s)
{
    WCHAR *r = d;
    while ((*d++ = *s++)) {
    }
    return r;
}

WINAPI WCHAR *crt_wcsncpy(WCHAR *d, const WCHAR *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

WINAPI WCHAR *crt_wcscat(WCHAR *d, const WCHAR *s)
{
    crt_wcscpy(d + crt_wlen(d), s);
    return d;
}

WINAPI WCHAR *crt_wcsncat(WCHAR *d, const WCHAR *s, size_t n)
{
    WCHAR *p = d + crt_wlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}

WINAPI int crt_wcscmp(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a < *b ? -1 : *a > *b;
}

WINAPI int crt_wcsncmp(const WCHAR *a, const WCHAR *b, size_t n)
{
    for (; n; n--, a++, b++)
        if (*a != *b || !*a) return *a < *b ? -1 : *a > *b;
    return 0;
}

WINAPI int crt__wcsicmp(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b) return crt_inval(W_EINVAL), 0x7fffffff;
    WCHAR ca, cb;
    do {
        ca = lower_w(*a++);
        cb = lower_w(*b++);
    } while (ca && ca == cb);
    return (int)ca - (int)cb;
}

WINAPI int crt__wcsnicmp(const WCHAR *a, const WCHAR *b, size_t n)
{
    if (!a || !b) return crt_inval(W_EINVAL), 0x7fffffff;
    WCHAR ca = 0, cb = 0;
    while (n--) {
        ca = lower_w(*a++);
        cb = lower_w(*b++);
        if (!ca || ca != cb) break;
    }
    return (int)ca - (int)cb;
}

WINAPI int crt__wcsicmp_l(const WCHAR *a, const WCHAR *b, void *loc) { return crt__wcsicmp(a, b); }
WINAPI int crt__wcsnicmp_l(const WCHAR *a, const WCHAR *b, size_t n, void *loc) { return crt__wcsnicmp(a, b, n); }
WINAPI int crt_wcscoll(const WCHAR *a, const WCHAR *b) { return crt_wcscmp(a, b); }
WINAPI int crt__wcscoll_l(const WCHAR *a, const WCHAR *b, void *loc) { return crt_wcscmp(a, b); }
WINAPI int crt__wcsncoll(const WCHAR *a, const WCHAR *b, size_t n) { return crt_wcsncmp(a, b, n); }
WINAPI int crt__wcsicoll(const WCHAR *a, const WCHAR *b) { return crt__wcsicmp(a, b); }
WINAPI int crt__wcsnicoll(const WCHAR *a, const WCHAR *b, size_t n) { return crt__wcsnicmp(a, b, n); }

WINAPI WCHAR *crt_wcschr(const WCHAR *s, WCHAR c)
{
    for (;; s++) {
        if (*s == c) return (WCHAR *)s;
        if (!*s) return NULL;
    }
}

WINAPI WCHAR *crt_wcsrchr(const WCHAR *s, WCHAR c)
{
    const WCHAR *r = NULL;
    for (;; s++) {
        if (*s == c) r = s;
        if (!*s) return (WCHAR *)r;
    }
}

WINAPI size_t crt_wcsspn(const WCHAR *s, const WCHAR *a)
{
    size_t n = 0;
    while (s[n] && crt_wcschr(a, s[n])) n++;
    return n;
}

WINAPI size_t crt_wcscspn(const WCHAR *s, const WCHAR *a)
{
    size_t n = 0;
    while (s[n] && !crt_wcschr(a, s[n])) n++;
    return n;
}

WINAPI WCHAR *crt_wcspbrk(const WCHAR *s, const WCHAR *a)
{
    s += crt_wcscspn(s, a);
    return *s ? (WCHAR *)s : NULL;
}

WINAPI WCHAR *crt_wcsstr(const WCHAR *h, const WCHAR *n)
{
    size_t k = crt_wlen(n);
    if (!k) return (WCHAR *)h;
    for (; *h; h++)
        if (*h == *n && !crt_wcsncmp(h, n, k)) return (WCHAR *)h;
    return NULL;
}

static WCHAR *wtok(WCHAR *s, const WCHAR *delim, WCHAR **ctx)
{
    if (!s) s = *ctx;
    if (!s) return NULL;
    s += crt_wcsspn(s, delim);
    if (!*s) {
        *ctx = s;
        return NULL;
    }
    WCHAR *e = s + crt_wcscspn(s, delim);
    if (*e) *e++ = 0;
    *ctx = e;
    return s;
}

/* ucrt's wcstok has a context argument; msvcrt's (crt_str.c's mscrt_) doesn't */
WINAPI WCHAR *crt_wcstok(WCHAR *s, const WCHAR *delim, WCHAR **ctx)
{
    return wtok(s, delim, ctx ? ctx : &wtok_next);
}

WINAPI WCHAR *mscrt_wcstok(WCHAR *s, const WCHAR *delim)
{
    return wtok(s, delim, &wtok_next);
}

WINAPI WCHAR *crt_wcstok_s(WCHAR *s, const WCHAR *delim, WCHAR **ctx)
{
    if (!delim || !ctx || (!s && !*ctx)) return crt_inval(W_EINVAL), NULL;
    return wtok(s, delim, ctx);
}

WINAPI WCHAR *crt__wcsdup(const WCHAR *s)
{
    if (!s) return NULL;
    size_t n = crt_wlen(s) + 1;
    WCHAR *d = malloc(n * sizeof *d);
    if (!d) return crt_set_errno(W_ENOMEM), NULL;
    memcpy(d, s, n * sizeof *d);
    return d;
}

WINAPI WCHAR *crt_wcsdup(const WCHAR *s) { return crt__wcsdup(s); }

WINAPI WCHAR *crt__wcslwr(WCHAR *s)
{
    for (WCHAR *p = s; p && *p; p++) *p = lower_w(*p);
    return s;
}

WINAPI WCHAR *crt__wcsupr(WCHAR *s)
{
    for (WCHAR *p = s; p && *p; p++) *p = upper_w(*p);
    return s;
}

WINAPI int crt__wcslwr_s(WCHAR *s, size_t n)
{
    if (!s || crt_wcsnlen(s, n) == n) return crt_inval(W_EINVAL);
    crt__wcslwr(s);
    return 0;
}

WINAPI int crt__wcsupr_s(WCHAR *s, size_t n)
{
    if (!s || crt_wcsnlen(s, n) == n) return crt_inval(W_EINVAL);
    crt__wcsupr(s);
    return 0;
}

WINAPI WCHAR *crt__wcslwr_l(WCHAR *s, void *loc) { return crt__wcslwr(s); }
WINAPI WCHAR *crt__wcsupr_l(WCHAR *s, void *loc) { return crt__wcsupr(s); }

WINAPI WCHAR *crt__wcsrev(WCHAR *s)
{
    size_t n = crt_wlen(s);
    for (size_t i = 0; i < n / 2; i++) {
        WCHAR t = s[i];
        s[i] = s[n - 1 - i];
        s[n - 1 - i] = t;
    }
    return s;
}

WINAPI WCHAR *crt__wcsset(WCHAR *s, WCHAR c)
{
    for (WCHAR *p = s; *p; p++) *p = c;
    return s;
}

WINAPI WCHAR *crt__wcsnset(WCHAR *s, WCHAR c, size_t n)
{
    for (WCHAR *p = s; *p && n--; p++) *p = c;
    return s;
}

WINAPI size_t crt_wcsxfrm(WCHAR *d, const WCHAR *s, size_t n)
{
    size_t k = crt_wlen(s);
    if (n) crt_wcsncpy(d, s, n);
    return k;
}

WINAPI int crt_wcscpy_s(WCHAR *d, size_t n, const WCHAR *s)
{
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!s) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = crt_wlen(s);
    if (k >= n) return d[0] = 0, crt_inval(W_ERANGE);
    memcpy(d, s, (k + 1) * sizeof *d);
    return 0;
}

WINAPI int crt_wcscat_s(WCHAR *d, size_t n, const WCHAR *s)
{
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!s) return d[0] = 0, crt_inval(W_EINVAL);
    size_t have = crt_wcsnlen(d, n);
    if (have == n) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = crt_wlen(s);
    if (have + k >= n) return d[0] = 0, crt_inval(W_ERANGE);
    memcpy(d + have, s, (k + 1) * sizeof *d);
    return 0;
}

WINAPI int crt_wcsncpy_s(WCHAR *d, size_t n, const WCHAR *s, size_t count)
{
    if (!count && !d && !n) return 0;
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!count) return d[0] = 0, 0;
    if (!s) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = crt_wcsnlen(s, count == W_TRUNCATE ? n : count);
    if (count == W_TRUNCATE && k >= n) {
        memcpy(d, s, (n - 1) * sizeof *d);
        d[n - 1] = 0;
        return W_STRUNCATE;
    }
    if (k >= n) return d[0] = 0, crt_inval(W_ERANGE);
    memcpy(d, s, k * sizeof *d);
    d[k] = 0;
    return 0;
}

WINAPI int crt_wcsncat_s(WCHAR *d, size_t n, const WCHAR *s, size_t count)
{
    if (!count && !d && !n) return 0;
    if (!d || !n) return crt_inval(W_EINVAL);
    if (!s && count) return d[0] = 0, crt_inval(W_EINVAL);
    size_t have = crt_wcsnlen(d, n);
    if (have == n) return d[0] = 0, crt_inval(W_EINVAL);
    size_t k = s ? crt_wcsnlen(s, count == W_TRUNCATE ? n : count) : 0;
    if (have + k >= n) {
        if (count == W_TRUNCATE) {
            memcpy(d + have, s, (n - 1 - have) * sizeof *d);
            d[n - 1] = 0;
            return W_STRUNCATE;
        }
        return d[0] = 0, crt_inval(W_ERANGE);
    }
    memcpy(d + have, s, k * sizeof *d);
    d[have + k] = 0;
    return 0;
}

WINAPI WCHAR *crt_wmemcpy(WCHAR *d, const WCHAR *s, size_t n) { return memcpy(d, s, n * 2); }
WINAPI WCHAR *crt_wmemmove(WCHAR *d, const WCHAR *s, size_t n) { return memmove(d, s, n * 2); }

WINAPI WCHAR *crt_wmemset(WCHAR *d, WCHAR c, size_t n)
{
    for (size_t i = 0; i < n; i++) d[i] = c;
    return d;
}

WINAPI int crt_wmemcmp(const WCHAR *a, const WCHAR *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

WINAPI WCHAR *crt_wmemchr(const WCHAR *s, WCHAR c, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] == c) return (WCHAR *)s + i;
    return NULL;
}

WINAPI int crt_wmemcpy_s(WCHAR *d, size_t n, const WCHAR *s, size_t count)
{
    return crt_memcpy_s(d, n * 2, s, count * 2);
}

WINAPI int crt_wmemmove_s(WCHAR *d, size_t n, const WCHAR *s, size_t count)
{
    return crt_memmove_s(d, n * 2, s, count * 2);
}

/* ---- numbers from text ---- */

static int is_space(int c) { return c == ' ' || (c >= 9 && c <= 13); }

/* Read an integer; returns its magnitude, with *neg for a minus sign and
 * *over when it doesn't fit in 64 bits.  *end is where reading stopped
 * (s when there was no number). */
static uint64_t read_int(const char *s, const char **end, int base, int *neg, int *over)
{
    const char *p = s;
    *neg = *over = 0;
    while (is_space((unsigned char)*p)) p++;
    if (*p == '+' || *p == '-') *neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x') {
        int d = (unsigned char)p[2];
        if ((d >= '0' && d <= '9') || ((d | 32) >= 'a' && (d | 32) <= 'f')) {
            p += 2;
            base = 16;
        }
    }
    if (!base) base = *p == '0' ? 8 : 10;
    uint64_t v = 0;
    const char *digits = p;
    for (;; p++) {
        int c = (unsigned char)*p, d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'z') d = (c | 32) - 'a' + 10;
        else break;
        if (d >= base) break;
        if (v > (UINT64_MAX - d) / base) *over = 1;
        v = v * base + d;
    }
    *end = p == digits ? s : p;
    return v;
}

static int base_ok(int base)
{
    if (base == 0 || (base >= 2 && base <= 36)) return 1;
    crt_inval(W_EINVAL);
    return 0;
}

static int32_t to_long(const char *s, char **end, int base)
{
    const char *e = s;
    int neg, over;
    if (!s || !base_ok(base)) {
        if (end) *end = (char *)s;
        return 0;
    }
    uint64_t v = read_int(s, &e, base, &neg, &over);
    if (end) *end = (char *)e;
    if (neg) {
        if (over || v > 0x80000000u) return crt_set_errno(W_ERANGE), INT32_MIN;
        return (int32_t)(0 - v);
    }
    if (over || v > INT32_MAX) return crt_set_errno(W_ERANGE), INT32_MAX;
    return (int32_t)v;
}

static uint32_t to_ulong(const char *s, char **end, int base)
{
    const char *e = s;
    int neg, over;
    if (!s || !base_ok(base)) {
        if (end) *end = (char *)s;
        return 0;
    }
    uint64_t v = read_int(s, &e, base, &neg, &over);
    if (end) *end = (char *)e;
    if (over || v > UINT32_MAX) return crt_set_errno(W_ERANGE), UINT32_MAX;
    return neg ? (uint32_t)(0 - v) : (uint32_t)v;
}

static int64_t to_i64(const char *s, char **end, int base)
{
    const char *e = s;
    int neg, over;
    if (!s || !base_ok(base)) {
        if (end) *end = (char *)s;
        return 0;
    }
    uint64_t v = read_int(s, &e, base, &neg, &over);
    if (end) *end = (char *)e;
    if (neg) {
        if (over || v > (uint64_t)INT64_MAX + 1) return crt_set_errno(W_ERANGE), INT64_MIN;
        return (int64_t)(0 - v);
    }
    if (over || v > INT64_MAX) return crt_set_errno(W_ERANGE), INT64_MAX;
    return (int64_t)v;
}

static uint64_t to_u64(const char *s, char **end, int base)
{
    const char *e = s;
    int neg, over;
    if (!s || !base_ok(base)) {
        if (end) *end = (char *)s;
        return 0;
    }
    uint64_t v = read_int(s, &e, base, &neg, &over);
    if (end) *end = (char *)e;
    if (over) return crt_set_errno(W_ERANGE), UINT64_MAX;
    return neg ? 0 - v : v;
}

static double to_double(const char *s, char **end)
{
    if (!s) {
        crt_inval(W_EINVAL);
        if (end) *end = NULL;
        return 0;
    }
    int saved = errno;
    errno = 0;
    char *e;
    double d = strtod(s, &e);
    if (errno == ERANGE) crt_set_errno(W_ERANGE);
    errno = saved;
    if (end) *end = e;
    return d;
}

WINAPI int32_t crt_strtol(const char *s, char **end, int base) { return to_long(s, end, base); }
WINAPI uint32_t crt_strtoul(const char *s, char **end, int base) { return to_ulong(s, end, base); }
WINAPI int64_t crt_strtoll(const char *s, char **end, int base) { return to_i64(s, end, base); }
WINAPI uint64_t crt_strtoull(const char *s, char **end, int base) { return to_u64(s, end, base); }
WINAPI int64_t crt__strtoi64(const char *s, char **end, int base) { return to_i64(s, end, base); }
WINAPI uint64_t crt__strtoui64(const char *s, char **end, int base) { return to_u64(s, end, base); }
WINAPI int64_t crt_strtoimax(const char *s, char **end, int base) { return to_i64(s, end, base); }
WINAPI uint64_t crt_strtoumax(const char *s, char **end, int base) { return to_u64(s, end, base); }
WINAPI int32_t crt__strtol_l(const char *s, char **end, int base, void *l) { return to_long(s, end, base); }
WINAPI uint32_t crt__strtoul_l(const char *s, char **end, int base, void *l) { return to_ulong(s, end, base); }
WINAPI int64_t crt__strtoll_l(const char *s, char **end, int base, void *l) { return to_i64(s, end, base); }
WINAPI uint64_t crt__strtoull_l(const char *s, char **end, int base, void *l) { return to_u64(s, end, base); }
WINAPI int64_t crt__strtoi64_l(const char *s, char **end, int base, void *l) { return to_i64(s, end, base); }
WINAPI uint64_t crt__strtoui64_l(const char *s, char **end, int base, void *l) { return to_u64(s, end, base); }
WINAPI double crt_strtod(const char *s, char **end) { return to_double(s, end); }
WINAPI double crt__strtod_l(const char *s, char **end, void *l) { return to_double(s, end); }
WINAPI float crt_strtof(const char *s, char **end) { return (float)to_double(s, end); }
WINAPI float crt__strtof_l(const char *s, char **end, void *l) { return (float)to_double(s, end); }
/* long double is double on Windows */
WINAPI double crt_strtold(const char *s, char **end) { return to_double(s, end); }
WINAPI double crt__strtold_l(const char *s, char **end, void *l) { return to_double(s, end); }
WINAPI int crt_atoi(const char *s) { return to_long(s, NULL, 10); }
WINAPI int32_t crt_atol(const char *s) { return to_long(s, NULL, 10); }
WINAPI int64_t crt_atoll(const char *s) { return to_i64(s, NULL, 10); }
WINAPI int64_t crt__atoi64(const char *s) { return to_i64(s, NULL, 10); }
WINAPI int crt__atoi_l(const char *s, void *l) { return to_long(s, NULL, 10); }
WINAPI int32_t crt__atol_l(const char *s, void *l) { return to_long(s, NULL, 10); }
WINAPI int64_t crt__atoll_l(const char *s, void *l) { return to_i64(s, NULL, 10); }
WINAPI int64_t crt__atoi64_l(const char *s, void *l) { return to_i64(s, NULL, 10); }
WINAPI double crt_atof(const char *s) { return to_double(s, NULL); }
WINAPI double crt__atof_l(const char *s, void *l) { return to_double(s, NULL); }

WINAPI int crt__atodbl(double *out, char *s)
{
    *out = to_double(s, NULL);
    return 0;
}

WINAPI int crt__atoflt(float *out, const char *s)
{
    *out = (float)to_double(s, NULL);
    return 0;
}

/* Wide numbers: the text is ASCII as far as a number goes, so it's read
 * from a narrow copy (other characters become 0x01, which ends a
 * number), and the end lands at the same index. */
static char *narrow_copy(const WCHAR *s, char *buf, size_t cap)
{
    size_t n = crt_wlen(s);
    char *d = n < cap ? buf : malloc(n + 1);
    if (!d) return NULL;
    for (size_t i = 0; i <= n; i++) {
        WCHAR c = s[i];
        /* Windows takes the other Unicode spaces as spaces too */
        d[i] = c < 0x80 ? (char)c : (iswspace(c) ? ' ' : 1);
    }
    return d;
}

#define WIDE_NUM(name, type, call)                                                \
    WINAPI type name(const WCHAR *s, WCHAR **end, int base)                       \
    {                                                                             \
        char buf[128], *e;                                                        \
        if (!s) return crt_inval(W_EINVAL), 0;                                    \
        char *n = narrow_copy(s, buf, sizeof buf);                                \
        if (!n) return crt_set_errno(W_ENOMEM), 0;                                \
        type v = call(n, &e, base);                                               \
        if (end) *end = (WCHAR *)s + (e - n);                                     \
        if (n != buf) free(n);                                                    \
        return v;                                                                 \
    }
#define WIDE_NUM_L(name, type, call)                                              \
    WINAPI type name(const WCHAR *s, WCHAR **end, int base, void *loc)            \
    {                                                                             \
        char buf[128], *e;                                                        \
        if (!s) return crt_inval(W_EINVAL), 0;                                    \
        char *n = narrow_copy(s, buf, sizeof buf);                                \
        if (!n) return crt_set_errno(W_ENOMEM), 0;                                \
        type v = call(n, &e, base);                                               \
        if (end) *end = (WCHAR *)s + (e - n);                                     \
        if (n != buf) free(n);                                                    \
        return v;                                                                 \
    }

WIDE_NUM(crt_wcstol, int32_t, to_long)
WIDE_NUM(crt_wcstoul, uint32_t, to_ulong)
WIDE_NUM(crt_wcstoll, int64_t, to_i64)
WIDE_NUM(crt_wcstoull, uint64_t, to_u64)
WIDE_NUM(crt__wcstoi64, int64_t, to_i64)
WIDE_NUM(crt__wcstoui64, uint64_t, to_u64)
WIDE_NUM(crt_wcstoimax, int64_t, to_i64)
WIDE_NUM(crt_wcstoumax, uint64_t, to_u64)
WIDE_NUM_L(crt__wcstol_l, int32_t, to_long)
WIDE_NUM_L(crt__wcstoul_l, uint32_t, to_ulong)
WIDE_NUM_L(crt__wcstoi64_l, int64_t, to_i64)
WIDE_NUM_L(crt__wcstoui64_l, uint64_t, to_u64)
WIDE_NUM_L(crt__wcstoll_l, int64_t, to_i64)
WIDE_NUM_L(crt__wcstoull_l, uint64_t, to_u64)

static double wide_double(const WCHAR *s, WCHAR **end)
{
    char buf[128], *e;
    if (!s) return crt_inval(W_EINVAL), 0;
    char *n = narrow_copy(s, buf, sizeof buf);
    if (!n) return crt_set_errno(W_ENOMEM), 0;
    double v = to_double(n, &e);
    if (end) *end = (WCHAR *)s + (e - n);
    if (n != buf) free(n);
    return v;
}

WINAPI double crt_wcstod(const WCHAR *s, WCHAR **end) { return wide_double(s, end); }
WINAPI double crt__wcstod_l(const WCHAR *s, WCHAR **end, void *l) { return wide_double(s, end); }
WINAPI float crt_wcstof(const WCHAR *s, WCHAR **end) { return (float)wide_double(s, end); }
WINAPI float crt__wcstof_l(const WCHAR *s, WCHAR **end, void *l) { return (float)wide_double(s, end); }
WINAPI double crt_wcstold(const WCHAR *s, WCHAR **end) { return wide_double(s, end); }
WINAPI double crt__wcstold_l(const WCHAR *s, WCHAR **end, void *l) { return wide_double(s, end); }
WINAPI int crt__wtoi(const WCHAR *s) { return crt_wcstol(s, NULL, 10); }
WINAPI int32_t crt__wtol(const WCHAR *s) { return crt_wcstol(s, NULL, 10); }
WINAPI int64_t crt__wtoll(const WCHAR *s) { return crt_wcstoll(s, NULL, 10); }
WINAPI int64_t crt__wtoi64(const WCHAR *s) { return crt_wcstoll(s, NULL, 10); }
WINAPI int crt__wtoi_l(const WCHAR *s, void *l) { return crt_wcstol(s, NULL, 10); }
WINAPI int32_t crt__wtol_l(const WCHAR *s, void *l) { return crt_wcstol(s, NULL, 10); }
WINAPI double crt__wtof(const WCHAR *s) { return wide_double(s, NULL); }
WINAPI double crt__wtof_l(const WCHAR *s, void *l) { return wide_double(s, NULL); }

/* ---- numbers to text ---- */

/* digits of v in radix, with a minus sign if neg; returns the length */
static size_t xtoa(uint64_t v, int neg, char *out, int radix)
{
    char tmp[72];
    size_t n = 0, k = 0;
    do {
        int d = v % radix;
        tmp[n++] = d < 10 ? '0' + d : 'a' + d - 10;
        v /= radix;
    } while (v);
    if (neg) out[k++] = '-';
    while (n) out[k++] = tmp[--n];
    out[k] = 0;
    return k;
}

static void split_signed(int64_t v, int bits, int radix, uint64_t *mag, int *neg)
{
    *neg = radix == 10 && v < 0;
    if (*neg) *mag = 0 - (uint64_t)v;
    else *mag = bits == 32 ? (uint32_t)v : (uint64_t)v;
}

static char *itoa_any(int64_t v, int bits, int is_signed, char *buf, int radix)
{
    if (!buf || radix < 2 || radix > 36) {
        crt_inval(W_EINVAL);
        if (buf) buf[0] = 0;
        return buf;
    }
    uint64_t mag;
    int neg = 0;
    if (is_signed) split_signed(v, bits, radix, &mag, &neg);
    else mag = bits == 32 ? (uint32_t)v : (uint64_t)v;
    xtoa(mag, neg, buf, radix);
    return buf;
}

static int itoa_s_any(int64_t v, int bits, int is_signed, char *buf, size_t n, int radix)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    if (radix < 2 || radix > 36) return buf[0] = 0, crt_inval(W_EINVAL);
    char tmp[72];
    itoa_any(v, bits, is_signed, tmp, radix);
    size_t k = strlen(tmp);
    if (k >= n) return buf[0] = 0, crt_inval(W_ERANGE);
    memcpy(buf, tmp, k + 1);
    return 0;
}

static WCHAR *widen_digits(const char *s, WCHAR *w)
{
    size_t i = 0;
    for (; s[i]; i++) w[i] = (unsigned char)s[i];
    w[i] = 0;
    return w;
}

static WCHAR *itow_any(int64_t v, int bits, int is_signed, WCHAR *buf, int radix)
{
    char tmp[72];
    if (!buf || radix < 2 || radix > 36) {
        crt_inval(W_EINVAL);
        if (buf) buf[0] = 0;
        return buf;
    }
    itoa_any(v, bits, is_signed, tmp, radix);
    return widen_digits(tmp, buf);
}

static int itow_s_any(int64_t v, int bits, int is_signed, WCHAR *buf, size_t n, int radix)
{
    char tmp[72];
    if (!buf || !n) return crt_inval(W_EINVAL);
    if (radix < 2 || radix > 36) return buf[0] = 0, crt_inval(W_EINVAL);
    itoa_any(v, bits, is_signed, tmp, radix);
    if (strlen(tmp) >= n) return buf[0] = 0, crt_inval(W_ERANGE);
    widen_digits(tmp, buf);
    return 0;
}

WINAPI char *crt__itoa(int v, char *b, int r) { return itoa_any(v, 32, 1, b, r); }
WINAPI char *crt__ltoa(int32_t v, char *b, int r) { return itoa_any(v, 32, 1, b, r); }
WINAPI char *crt__ultoa(uint32_t v, char *b, int r) { return itoa_any(v, 32, 0, b, r); }
WINAPI char *crt__i64toa(int64_t v, char *b, int r) { return itoa_any(v, 64, 1, b, r); }
WINAPI char *crt__ui64toa(uint64_t v, char *b, int r) { return itoa_any((int64_t)v, 64, 0, b, r); }
WINAPI char *crt_itoa(int v, char *b, int r) { return itoa_any(v, 32, 1, b, r); }
WINAPI char *crt_ltoa(int32_t v, char *b, int r) { return itoa_any(v, 32, 1, b, r); }
WINAPI int crt__itoa_s(int v, char *b, size_t n, int r) { return itoa_s_any(v, 32, 1, b, n, r); }
WINAPI int crt__ltoa_s(int32_t v, char *b, size_t n, int r) { return itoa_s_any(v, 32, 1, b, n, r); }
WINAPI int crt__ultoa_s(uint32_t v, char *b, size_t n, int r) { return itoa_s_any(v, 32, 0, b, n, r); }
WINAPI int crt__i64toa_s(int64_t v, char *b, size_t n, int r) { return itoa_s_any(v, 64, 1, b, n, r); }
WINAPI int crt__ui64toa_s(uint64_t v, char *b, size_t n, int r) { return itoa_s_any((int64_t)v, 64, 0, b, n, r); }
WINAPI WCHAR *crt__itow(int v, WCHAR *b, int r) { return itow_any(v, 32, 1, b, r); }
WINAPI WCHAR *crt__ltow(int32_t v, WCHAR *b, int r) { return itow_any(v, 32, 1, b, r); }
WINAPI WCHAR *crt__ultow(uint32_t v, WCHAR *b, int r) { return itow_any(v, 32, 0, b, r); }
WINAPI WCHAR *crt__i64tow(int64_t v, WCHAR *b, int r) { return itow_any(v, 64, 1, b, r); }
WINAPI WCHAR *crt__ui64tow(uint64_t v, WCHAR *b, int r) { return itow_any((int64_t)v, 64, 0, b, r); }
WINAPI int crt__itow_s(int v, WCHAR *b, size_t n, int r) { return itow_s_any(v, 32, 1, b, n, r); }
WINAPI int crt__ltow_s(int32_t v, WCHAR *b, size_t n, int r) { return itow_s_any(v, 32, 1, b, n, r); }
WINAPI int crt__ultow_s(uint32_t v, WCHAR *b, size_t n, int r) { return itow_s_any(v, 32, 0, b, n, r); }
WINAPI int crt__i64tow_s(int64_t v, WCHAR *b, size_t n, int r) { return itow_s_any(v, 64, 1, b, n, r); }
WINAPI int crt__ui64tow_s(uint64_t v, WCHAR *b, size_t n, int r) { return itow_s_any((int64_t)v, 64, 0, b, n, r); }

/* _ecvt, _fcvt and _gcvt: digits of a double */
static __thread char cvt_buf[350];

static int ecvt_into(double v, int nd, int *decpt, int *sign, char *out, size_t cap)
{
    if (nd < 0) nd = 0;
    if (nd > 340) nd = 340;
    *sign = signbit(v) != 0;
    if (v < 0) v = -v;
    if (!nd) {
        out[0] = 0;
        char tmp[32];
        snprintf(tmp, sizeof tmp, "%.0e", v);
        *decpt = v == 0 ? 0 : atoi(strchr(tmp, 'e') + 1) + 1;
        return 0;
    }
    char tmp[400];
    snprintf(tmp, sizeof tmp, "%.*e", nd - 1, v);
    if (!strchr(tmp, 'e')) {       /* inf, nan */
        snprintf(out, cap, "%s", tmp);
        *decpt = 1;
        return 0;
    }
    size_t k = 0;
    char *p = tmp;
    for (; *p != 'e' && k + 1 < cap; p++)
        if (*p >= '0' && *p <= '9') out[k++] = *p;
    out[k] = 0;
    *decpt = v == 0 ? 0 : atoi(p + 1) + 1;
    return 0;
}

static int fcvt_into(double v, int nd, int *decpt, int *sign, char *out, size_t cap)
{
    if (nd < 0) nd = 0;
    if (nd > 340) nd = 340;
    *sign = signbit(v) != 0;
    if (v < 0) v = -v;
    char *tmp;
    if (asprintf(&tmp, "%.*f", nd, v) < 0) return -1;
    if (!strchr(tmp, '.') && !(tmp[0] >= '0' && tmp[0] <= '9')) {
        snprintf(out, cap, "%s", tmp);
        *decpt = 1;
        free(tmp);
        return 0;
    }
    char *dot = strchr(tmp, '.');
    size_t ilen = dot ? (size_t)(dot - tmp) : strlen(tmp);
    size_t k = 0;
    if (ilen == 1 && tmp[0] == '0') {
        /* 0.00123: the zeros after the point move into decpt */
        const char *f = dot ? dot + 1 : "";
        int zeros = 0;
        while (f[zeros] == '0') zeros++;
        if (!f[zeros]) {
            *decpt = 0;
            out[0] = 0;
            free(tmp);
            return 0;
        }
        *decpt = -zeros;
        for (const char *q = f + zeros; *q && k + 1 < cap; q++) out[k++] = *q;
    } else {
        *decpt = ilen;
        for (const char *q = tmp; *q && k + 1 < cap; q++)
            if (*q != '.') out[k++] = *q;
    }
    out[k] = 0;
    free(tmp);
    return 0;
}

WINAPI char *crt__ecvt(double v, int nd, int *decpt, int *sign)
{
    ecvt_into(v, nd, decpt, sign, cvt_buf, sizeof cvt_buf);
    return cvt_buf;
}

WINAPI char *crt__fcvt(double v, int nd, int *decpt, int *sign)
{
    fcvt_into(v, nd, decpt, sign, cvt_buf, sizeof cvt_buf);
    return cvt_buf;
}

WINAPI int crt__ecvt_s(char *buf, size_t n, double v, int nd, int *decpt, int *sign)
{
    if (!buf || !n || !decpt || !sign) return crt_inval(W_EINVAL);
    if ((size_t)(nd > 0 ? nd : 0) >= n) return buf[0] = 0, crt_inval(W_ERANGE);
    ecvt_into(v, nd, decpt, sign, buf, n);
    return 0;
}

WINAPI int crt__fcvt_s(char *buf, size_t n, double v, int nd, int *decpt, int *sign)
{
    if (!buf || !n || !decpt || !sign) return crt_inval(W_EINVAL);
    fcvt_into(v, nd, decpt, sign, buf, n);
    return 0;
}

static void gcvt_into(double v, int nd, char *buf, size_t n)
{
    char tmp[400];
    if (nd < 1) nd = 1;
    if (nd > 340) nd = 340;
    snprintf(tmp, sizeof tmp, "%.*g", nd, v);
    /* Windows writes the exponent with three digits, and keeps the point */
    char *e = strchr(tmp, 'e');
    if (e) {
        int x = atoi(e + 1);
        snprintf(e, sizeof tmp - (e - tmp), "e%c%03d", x < 0 ? '-' : '+', x < 0 ? -x : x);
    } else if (!strchr(tmp, '.') && ((tmp[0] >= '0' && tmp[0] <= '9') || tmp[1] >= '0')) {
        if (!strchr(tmp, 'n') && !strchr(tmp, 'i')) strcat(tmp, ".");
    }
    snprintf(buf, n, "%s", tmp);
}

WINAPI char *crt__gcvt(double v, int nd, char *buf)
{
    if (!buf) return crt_inval(W_EINVAL), NULL;
    gcvt_into(v, nd, buf, 350);
    return buf;
}

WINAPI int crt__gcvt_s(char *buf, size_t n, double v, int nd)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    char tmp[400];
    gcvt_into(v, nd, tmp, sizeof tmp);
    if (strlen(tmp) >= n) return buf[0] = 0, crt_inval(W_ERANGE);
    strcpy(buf, tmp);
    return 0;
}

/* ---- multibyte text: UTF-8 against UTF-16 ---- */

/* Windows' mbstate_t is 8 bytes: what's still wanted of a character */
struct mbst {
    uint32_t cp;        /* the bits so far, or a low surrogate still to hand out */
    uint16_t need;      /* continuation bytes still to come */
    uint16_t kind;      /* 0; 1 reading (the length in the high byte); 2 a low surrogate is
                         * waiting; 3 wcrtomb holds a high surrogate */
};
_Static_assert(sizeof(struct mbst) == 8, "Windows' mbstate_t");

static __thread struct mbst mbrtowc_state, mbrlen_state, wcrtomb_state, mbsrtowcs_state, wcsrtombs_state;

#define R_BAD ((size_t)-1)
#define R_MORE ((size_t)-2)
#define R_LOW ((size_t)-3)

static size_t mbr(WCHAR *pwc, const unsigned char *s, size_t n, struct mbst *st)
{
    if (st->kind == 2) {
        if (pwc) *pwc = st->cp;
        st->kind = 0;
        return R_LOW;
    }
    if (!s) {
        if ((st->kind & 0xff) == 1) {
            *st = (struct mbst){0};
            crt_set_errno(W_EILSEQ);
            return R_BAD;
        }
        *st = (struct mbst){0};
        return 0;
    }
    if (!n) return R_MORE;
    size_t i = 0;
    uint32_t cp = st->cp;
    unsigned need = st->need, len = st->kind >> 8;
    if ((st->kind & 0xff) != 1) {
        unsigned c = s[i++];
        if (c < 0x80) {
            if (pwc) *pwc = c;
            return c ? 1 : 0;
        }
        if (c >= 0xc2 && c < 0xe0) cp = c & 0x1f, need = 1;
        else if (c >= 0xe0 && c < 0xf0) cp = c & 0x0f, need = 2;
        else if (c >= 0xf0 && c < 0xf5) cp = c & 0x07, need = 3;
        else goto bad;
        len = need + 1;
    }
    while (need && i < n) {
        unsigned c = s[i++];
        if ((c & 0xc0) != 0x80) goto bad;
        cp = cp << 6 | (c & 0x3f);
        need--;
    }
    if (need) {
        st->cp = cp;
        st->need = need;
        st->kind = 1 | len << 8;
        return R_MORE;
    }
    *st = (struct mbst){0};
    if (cp < 0x80 || (cp >= 0xd800 && cp < 0xe000) || cp > 0x10ffff) goto bad;
    if ((len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000)) goto bad;     /* overlong */
    if (cp >= 0x10000) {
        cp -= 0x10000;
        if (pwc) *pwc = 0xd800 | (cp >> 10);
        st->cp = 0xdc00 | (cp & 0x3ff);
        st->kind = 2;
        return i;
    }
    if (pwc) *pwc = cp;
    return i;
bad:
    *st = (struct mbst){0};
    crt_set_errno(W_EILSEQ);
    return R_BAD;
}

/* UTF-16 unit -> UTF-8 bytes, or 0 while a high surrogate waits */
static size_t wcr(char *s, WCHAR wc, struct mbst *st)
{
    char tmp[4];
    if (!s) s = tmp;
    if (st->kind == 3) {
        if (wc >= 0xdc00 && wc < 0xe000) {
            uint32_t cp = 0x10000 + ((st->cp & 0x3ff) << 10) + (wc & 0x3ff);
            *st = (struct mbst){0};
            s[0] = 0xf0 | cp >> 18;
            s[1] = 0x80 | ((cp >> 12) & 0x3f);
            s[2] = 0x80 | ((cp >> 6) & 0x3f);
            s[3] = 0x80 | (cp & 0x3f);
            return 4;
        }
        *st = (struct mbst){0};
        crt_set_errno(W_EILSEQ);
        return R_BAD;
    }
    if (wc >= 0xd800 && wc < 0xdc00) {
        st->cp = wc;
        st->kind = 3;
        return 0;
    }
    if (wc >= 0xdc00 && wc < 0xe000) {
        crt_set_errno(W_EILSEQ);
        return R_BAD;
    }
    if (wc < 0x80) {
        s[0] = wc;
        return 1;
    }
    if (wc < 0x800) {
        s[0] = 0xc0 | wc >> 6;
        s[1] = 0x80 | (wc & 0x3f);
        return 2;
    }
    s[0] = 0xe0 | wc >> 12;
    s[1] = 0x80 | ((wc >> 6) & 0x3f);
    s[2] = 0x80 | (wc & 0x3f);
    return 3;
}

WINAPI size_t crt_mbrtowc(WCHAR *pwc, const char *s, size_t n, void *ps)
{
    return mbr(pwc, (const unsigned char *)s, n, ps ? ps : &mbrtowc_state);
}

WINAPI size_t crt_mbrlen(const char *s, size_t n, void *ps)
{
    return mbr(NULL, (const unsigned char *)s, n, ps ? ps : &mbrlen_state);
}

WINAPI size_t crt_wcrtomb(char *s, WCHAR wc, void *ps)
{
    struct mbst *st = ps ? ps : &wcrtomb_state;
    if (!s) {
        *st = (struct mbst){0};
        return 1;
    }
    return wcr(s, wc, st);
}

WINAPI int crt_wcrtomb_s(size_t *ret, char *s, size_t n, WCHAR wc, void *ps)
{
    char tmp[4];
    size_t r = wcr(tmp, wc, ps ? ps : &wcrtomb_state);
    if (ret) *ret = r;
    if (r == R_BAD) return W_EILSEQ;
    if (s) {
        if (r > n) return crt_inval(W_ERANGE);
        memcpy(s, tmp, r);
    }
    return 0;
}

WINAPI int crt_mbsinit(const void *ps)
{
    return !ps || !((const struct mbst *)ps)->kind;
}

WINAPI int crt_mbtowc(WCHAR *pwc, const char *s, size_t n)
{
    if (!s) return 0;
    struct mbst st = {0};
    size_t r = mbr(pwc, (const unsigned char *)s, n, &st);
    if (r == R_MORE || r == R_BAD || st.kind == 2) {
        crt_set_errno(W_EILSEQ);
        return -1;
    }
    return (int)r;
}

WINAPI int crt__mbtowc_l(WCHAR *pwc, const char *s, size_t n, void *l) { return crt_mbtowc(pwc, s, n); }

WINAPI int crt_mblen(const char *s, size_t n)
{
    return crt_mbtowc(NULL, s, n);
}

WINAPI int crt__mblen_l(const char *s, size_t n, void *l) { return crt_mblen(s, n); }

WINAPI int crt_wctomb(char *s, WCHAR wc)
{
    if (!s) return 0;
    struct mbst st = {0};
    size_t r = wcr(s, wc, &st);
    if (r == R_BAD || r == 0) {
        crt_set_errno(W_EILSEQ);
        return -1;
    }
    return (int)r;
}

WINAPI int crt_wctomb_s(int *ret, char *s, size_t n, WCHAR wc)
{
    if (!s) {
        if (ret) *ret = 0;
        return 0;
    }
    char tmp[4];
    int r = crt_wctomb(tmp, wc);
    if (r < 0) {
        if (ret) *ret = -1;
        return W_EILSEQ;
    }
    if ((size_t)r > n) return crt_inval(W_ERANGE);
    memcpy(s, tmp, r);
    if (ret) *ret = r;
    return 0;
}

WINAPI WCHAR crt_btowc(int c) { return (unsigned)c < 0x80 ? (WCHAR)c : (WCHAR)CRT_WEOF; }
WINAPI int crt_wctob(WCHAR c) { return c < 0x80 ? c : CRT_EOF; }

/* UTF-8 -> UTF-16: units written (not counting the end), or -1 */
static size_t mbs_to_wcs(WCHAR *d, const char **src, size_t n, struct mbst *st)
{
    const unsigned char *s = (const unsigned char *)*src;
    size_t k = 0;
    while (!d || k < n) {
        WCHAR w;
        size_t r = mbr(&w, s, 4, st);
        if (r == R_BAD) return R_BAD;
        if (r == R_LOW) {
            if (d) d[k] = w;
            k++;
            continue;
        }
        if (r == R_MORE) return R_BAD;
        if (r == 0) {
            if (d) {
                d[k] = 0;
                *src = NULL;
            }
            return k;
        }
        if (d) d[k] = w;
        k++;
        s += r;
        if (d) *src = (const char *)s;
    }
    return k;
}

/* UTF-16 -> UTF-8: bytes written (not counting the end), or -1 */
static size_t wcs_to_mbs(char *d, const WCHAR **src, size_t n)
{
    const WCHAR *s = *src;
    size_t k = 0;
    struct mbst st = {0};
    for (;; s++) {
        char tmp[4];
        if (!*s) {
            if (d && k < n) {
                d[k] = 0;
                *src = NULL;
            }
            return k;
        }
        size_t r = wcr(tmp, *s, &st);
        if (r == R_BAD) return R_BAD;
        if (d && k + r > n) return k;  /* *src stays at the first unit not written */
        if (d) memcpy(d + k, tmp, r);
        k += r;
        if (d && !st.kind) *src = s + 1;
    }
}

WINAPI size_t crt_mbstowcs(WCHAR *d, const char *s, size_t n)
{
    if (!s) return crt_inval(W_EINVAL), R_BAD;
    struct mbst st = {0};
    const char *p = s;
    return mbs_to_wcs(d, &p, n, &st);
}

WINAPI size_t crt__mbstowcs_l(WCHAR *d, const char *s, size_t n, void *l) { return crt_mbstowcs(d, s, n); }

WINAPI size_t crt_wcstombs(char *d, const WCHAR *s, size_t n)
{
    if (!s) return crt_inval(W_EINVAL), R_BAD;
    const WCHAR *p = s;
    return wcs_to_mbs(d, &p, n);
}

WINAPI size_t crt__wcstombs_l(char *d, const WCHAR *s, size_t n, void *l) { return crt_wcstombs(d, s, n); }

WINAPI size_t crt_mbsrtowcs(WCHAR *d, const char **src, size_t n, void *ps)
{
    if (!src || !*src) return crt_inval(W_EINVAL), R_BAD;
    return mbs_to_wcs(d, src, n, ps ? ps : &mbsrtowcs_state);
}

WINAPI size_t crt_wcsrtombs(char *d, const WCHAR **src, size_t n, void *ps)
{
    if (!src || !*src) return crt_inval(W_EINVAL), R_BAD;
    (void)wcsrtombs_state;
    return wcs_to_mbs(d, src, n);
}

/* the _s forms: *ret counts the terminating zero */
WINAPI int crt_mbstowcs_s(size_t *ret, WCHAR *d, size_t dn, const char *s, size_t count)
{
    if (ret) *ret = 0;
    if (!d && dn) return crt_inval(W_EINVAL);
    if (!s) {
        if (d && dn) d[0] = 0;
        return crt_inval(W_EINVAL);
    }
    size_t need = crt_mbstowcs(NULL, s, 0);
    if (need == R_BAD) {
        if (d && dn) d[0] = 0;
        return W_EILSEQ;
    }
    if (!d) {
        if (ret) *ret = need + 1;
        return 0;
    }
    size_t want = count == W_TRUNCATE ? need : (count < need ? count : need);
    int r = 0;
    if (want >= dn) {
        if (count != W_TRUNCATE) {
            d[0] = 0;
            return crt_inval(W_ERANGE);
        }
        want = dn - 1;
        r = W_STRUNCATE;
    }
    WCHAR *tmp = malloc((need + 1) * sizeof *tmp);
    if (!tmp) return W_ENOMEM;
    crt_mbstowcs(tmp, s, need + 1);
    memcpy(d, tmp, want * sizeof *d);
    d[want] = 0;
    free(tmp);
    if (ret) *ret = want + 1;
    return r;
}

WINAPI int crt_wcstombs_s(size_t *ret, char *d, size_t dn, const WCHAR *s, size_t count)
{
    if (ret) *ret = 0;
    if (!d && dn) return crt_inval(W_EINVAL);
    if (!s) {
        if (d && dn) d[0] = 0;
        return crt_inval(W_EINVAL);
    }
    size_t need = crt_wcstombs(NULL, s, 0);
    if (need == R_BAD) {
        if (d && dn) d[0] = 0;
        return W_EILSEQ;
    }
    if (!d) {
        if (ret) *ret = need + 1;
        return 0;
    }
    char *tmp = malloc(need + 1);
    if (!tmp) return W_ENOMEM;
    crt_wcstombs(tmp, s, need + 1);
    /* count limits the bytes; stop at a whole character */
    size_t want = count == W_TRUNCATE || count >= need ? need : count;
    while (want && want < need && (tmp[want] & 0xc0) == 0x80) want--;
    int r = 0;
    if (want >= dn) {
        if (count != W_TRUNCATE) {
            d[0] = 0;
            free(tmp);
            return crt_inval(W_ERANGE);
        }
        want = dn - 1;
        while (want && (tmp[want] & 0xc0) == 0x80) want--;
        r = W_STRUNCATE;
    }
    memcpy(d, tmp, want);
    d[want] = 0;
    free(tmp);
    if (ret) *ret = want + 1;
    return r;
}

/* the mbstring functions: characters are UTF-8 sequences */
static size_t u8len(const unsigned char *s)
{
    unsigned c = *s;
    size_t n = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xc0) != 0x80) return i;
    return n;
}

WINAPI size_t crt__mbslen(const unsigned char *s)
{
    size_t n = 0;
    while (*s) s += u8len(s), n++;
    return n;
}

WINAPI size_t crt__mbstrlen(const char *s)
{
    size_t r = crt_mbstowcs(NULL, s, 0);
    return r;
}

WINAPI size_t crt__mbclen(const unsigned char *s) { return u8len(s); }
WINAPI unsigned char *crt__mbsinc(const unsigned char *s) { return (unsigned char *)s + (*s ? u8len(s) : 1); }

WINAPI unsigned char *crt__mbsdec(const unsigned char *start, const unsigned char *s)
{
    if (s <= start) return NULL;
    const unsigned char *p = s - 1;
    while (p > start && (*p & 0xc0) == 0x80) p--;
    return (unsigned char *)p;
}

WINAPI unsigned crt__mbsnextc(const unsigned char *s)
{
    WCHAR w = 0;
    crt_mbtowc(&w, (const char *)s, 4);
    return w;
}

WINAPI unsigned char *crt__mbschr(const unsigned char *s, unsigned c) { return (unsigned char *)strchr((const char *)s, c); }
WINAPI unsigned char *crt__mbsrchr(const unsigned char *s, unsigned c) { return (unsigned char *)strrchr((const char *)s, c); }
WINAPI unsigned char *crt__mbsstr(const unsigned char *h, const unsigned char *n) { return (unsigned char *)strstr((const char *)h, (const char *)n); }
WINAPI int crt__mbscmp(const unsigned char *a, const unsigned char *b) { return strcmp((const char *)a, (const char *)b); }
WINAPI int crt__mbsicmp(const unsigned char *a, const unsigned char *b) { return crt__stricmp((const char *)a, (const char *)b); }
WINAPI int crt__mbsncmp(const unsigned char *a, const unsigned char *b, size_t n) { return strncmp((const char *)a, (const char *)b, n); }
WINAPI int crt__mbsnbcmp(const unsigned char *a, const unsigned char *b, size_t n) { return strncmp((const char *)a, (const char *)b, n); }
WINAPI int crt__mbsnbicmp(const unsigned char *a, const unsigned char *b, size_t n) { return crt__strnicmp((const char *)a, (const char *)b, n); }
WINAPI unsigned char *crt__mbsdup(const unsigned char *s) { return (unsigned char *)crt__strdup((const char *)s); }
WINAPI unsigned char *crt__mbscpy(unsigned char *d, const unsigned char *s) { return (unsigned char *)strcpy((char *)d, (const char *)s); }
WINAPI unsigned char *crt__mbscat(unsigned char *d, const unsigned char *s) { return (unsigned char *)strcat((char *)d, (const char *)s); }
WINAPI size_t crt__mbsspn(const unsigned char *s, const unsigned char *a) { return strspn((const char *)s, (const char *)a); }
WINAPI size_t crt__mbscspn(const unsigned char *s, const unsigned char *a) { return strcspn((const char *)s, (const char *)a); }
WINAPI unsigned char *crt__mbspbrk(const unsigned char *s, const unsigned char *a) { return (unsigned char *)strpbrk((const char *)s, (const char *)a); }
WINAPI unsigned char *crt__mbslwr(unsigned char *s) { return (unsigned char *)crt__strlwr((char *)s); }
WINAPI unsigned char *crt__mbsupr(unsigned char *s) { return (unsigned char *)crt__strupr((char *)s); }
WINAPI unsigned char *crt__mbstok(unsigned char *s, const unsigned char *d) { return (unsigned char *)crt_strtok((char *)s, (const char *)d); }

WINAPI unsigned char *crt__mbsncpy(unsigned char *d, const unsigned char *s, size_t n)
{
    /* n characters */
    const unsigned char *p = s;
    while (n && *p) p += u8len(p), n--;
    size_t k = p - s;
    memcpy(d, s, k);
    d[k] = 0;
    return d;
}

WINAPI unsigned char *crt__mbsnbcpy(unsigned char *d, const unsigned char *s, size_t n)
{
    return (unsigned char *)strncpy((char *)d, (const char *)s, n);
}

WINAPI int crt__ismbblead(unsigned c) { return 0; }
WINAPI int crt__ismbbtrail(unsigned c) { return 0; }
WINAPI int crt__ismbslead(const unsigned char *start, const unsigned char *s) { return 0; }
WINAPI int crt__ismbstrail(const unsigned char *start, const unsigned char *s) { return 0; }
WINAPI int crt__getmbcp(void) { return 65001; }
WINAPI int crt__setmbcp(int cp) { return 0; }
WINAPI unsigned crt__mbctolower(unsigned c) { return c < 0x80 ? (unsigned)lower_a(c) : c; }
WINAPI unsigned crt__mbctoupper(unsigned c) { return c < 0x80 ? (unsigned)upper_a(c) : c; }
WINAPI int crt__ismbcdigit(unsigned c) { return c >= '0' && c <= '9'; }
WINAPI int crt__ismbcspace(unsigned c) { return is_space(c); }
WINAPI int crt__ismbcalpha(unsigned c) { return c < 0x80 ? (cflags(c) & C_ALPHA) != 0 : 0; }

/* __strncnt: the old CRT's strnlen */
WINAPI size_t crt___strncnt(const char *s, size_t n) { return strnlen(s, n); }
