/*
 * shlwapi.c: the string and path helpers of shlwapi.dll that programs
 * use most: StrStrI, StrCmpI, PathCombine, PathRemoveFileSpec and the
 * rest of the Path family, in their W and A forms.
 *
 * Paths are Windows paths here (C:\a\b); case is ignored the way
 * Windows ignores it for ASCII and for the rest of Unicode as far as
 * towlower goes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "w64.h"

#define MAX_PATH 260

WINAPI DWORD k32_GetFileAttributesW(const WCHAR *name);

static WCHAR lw(WCHAR c) { return c < 128 ? (c >= 'A' && c <= 'Z' ? c + 32 : c) : (WCHAR)towlower(c); }
static int sep(WCHAR c) { return c == '\\' || c == '/'; }

/* ---- strings ---- */

WINAPI WCHAR *shlwapi_StrStrIW(const WCHAR *s, const WCHAR *find)
{
    if (!s || !find) return NULL;
    size_t n = wlen(find);
    for (; *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && lw(s[i]) == lw(find[i])) i++;
        if (i == n) return (WCHAR *)s;
    }
    return NULL;
}

WINAPI char *shlwapi_StrStrIA(const char *s, const char *find)
{
    if (!s || !find) return NULL;
    size_t n = strlen(find);
    for (; *s; s++)
        if (!strncasecmp(s, find, n)) return (char *)s;
    return NULL;
}

WINAPI WCHAR *shlwapi_StrStrW(const WCHAR *s, const WCHAR *find)
{
    if (!s || !find) return NULL;
    size_t n = wlen(find);
    for (; *s; s++)
        if (!memcmp(s, find, n * sizeof *s)) return (WCHAR *)s;
    return NULL;
}

WINAPI char *shlwapi_StrStrA(const char *s, const char *find)
{
    return s && find ? strstr(s, find) : NULL;
}

static int cmp_n(const WCHAR *a, const WCHAR *b, long n, int icase)
{
    for (long i = 0; n < 0 || i < n; i++) {
        WCHAR x = icase ? lw(a[i]) : a[i], y = icase ? lw(b[i]) : b[i];
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
    return 0;
}

WINAPI int shlwapi_StrCmpIW(const WCHAR *a, const WCHAR *b) { return cmp_n(a, b, -1, 1); }
WINAPI int shlwapi_StrCmpW(const WCHAR *a, const WCHAR *b) { return cmp_n(a, b, -1, 0); }
WINAPI int shlwapi_StrCmpNIW(const WCHAR *a, const WCHAR *b, int n) { return cmp_n(a, b, n, 1); }
WINAPI int shlwapi_StrCmpNW(const WCHAR *a, const WCHAR *b, int n) { return cmp_n(a, b, n, 0); }
WINAPI int shlwapi_StrCmpIA(const char *a, const char *b) { return strcasecmp(a, b); }
WINAPI int shlwapi_StrCmpNIA(const char *a, const char *b, int n) { return strncasecmp(a, b, n); }
WINAPI int shlwapi_StrCmpNA(const char *a, const char *b, int n) { return strncmp(a, b, n); }

/* StrCmpLogicalW: Explorer's order, where "file2" sorts before "file10" */
WINAPI int shlwapi_StrCmpLogicalW(const WCHAR *a, const WCHAR *b)
{
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0') a++;
            while (*b == '0') b++;
            const WCHAR *ea = a, *eb = b;
            while (*ea >= '0' && *ea <= '9') ea++;
            while (*eb >= '0' && *eb <= '9') eb++;
            if (ea - a != eb - b) return ea - a < eb - b ? -1 : 1;
            for (; a < ea; a++, b++)
                if (*a != *b) return *a < *b ? -1 : 1;
            continue;
        }
        WCHAR x = lw(*a), y = lw(*b);
        if (x != y) return x < y ? -1 : 1;
        a++;
        b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}

WINAPI WCHAR *shlwapi_StrChrW(const WCHAR *s, WCHAR c)
{
    if (!s) return NULL;
    for (; *s; s++)
        if (*s == c) return (WCHAR *)s;
    return NULL;
}

WINAPI WCHAR *shlwapi_StrChrIW(const WCHAR *s, WCHAR c)
{
    if (!s) return NULL;
    for (; *s; s++)
        if (lw(*s) == lw(c)) return (WCHAR *)s;
    return NULL;
}

WINAPI char *shlwapi_StrChrA(const char *s, WORD c) { return s ? strchr(s, (char)c) : NULL; }

WINAPI WCHAR *shlwapi_StrRChrW(const WCHAR *s, const WCHAR *end, WCHAR c)
{
    if (!s) return NULL;
    if (!end) end = s + wlen(s);
    for (const WCHAR *p = end; p > s;)
        if (*--p == c) return (WCHAR *)p;
    return NULL;
}

WINAPI char *shlwapi_StrRChrA(const char *s, const char *end, WORD c)
{
    if (!s) return NULL;
    if (!end) end = s + strlen(s);
    for (const char *p = end; p > s;)
        if (*--p == (char)c) return (char *)p;
    return NULL;
}

/* The copying and appending functions do nothing with a NULL string, and
 * StrDup of NULL is an empty string, as shlwapi has them. */
WINAPI WCHAR *shlwapi_StrCpyW(WCHAR *d, const WCHAR *s)
{
    if (d && s) memcpy(d, s, (wlen(s) + 1) * sizeof *s);
    return d;
}

WINAPI WCHAR *shlwapi_StrCpyNW(WCHAR *d, const WCHAR *s, int n)
{
    if (n <= 0 || !d || !s) return d;
    int i = 0;
    for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}

WINAPI WCHAR *shlwapi_StrCatW(WCHAR *d, const WCHAR *s)
{
    if (d && s) shlwapi_StrCpyW(d + wlen(d), s);
    return d;
}

WINAPI WCHAR *shlwapi_StrCatBuffW(WCHAR *d, const WCHAR *s, int cap)
{
    if (!d) return NULL;
    int l = wlen(d);
    if (l < cap) shlwapi_StrCpyNW(d + l, s, cap - l);
    return d;
}

WINAPI WCHAR *shlwapi_StrDupW(const WCHAR *s)
{
    size_t n = (wlen(s) + 1) * sizeof *s;
    WCHAR *d = malloc(n);     /* freed with LocalFree, which is free() */
    if (d && s) memcpy(d, s, n);
    else if (d) *d = 0;
    return d;
}

WINAPI char *shlwapi_StrDupA(const char *s) { return strdup(s); }

/* SHStrDup: the copy in CoTaskMemAlloc's memory (malloc here) */
WINAPI LONG shlwapi_SHStrDupW(const WCHAR *s, WCHAR **out)
{
    if (!s || !out) return (LONG)0x80070057;        /* E_INVALIDARG */
    *out = shlwapi_StrDupW(s);
    return *out ? 0 : (LONG)0x8007000E;             /* E_OUTOFMEMORY */
}

WINAPI int shlwapi_StrToIntW(const WCHAR *s)
{
    int sign = 1, v = 0;
    if (*s == '-') {
        sign = -1;
        s++;
    }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return sign * v;
}

WINAPI int shlwapi_StrToIntA(const char *s) { return atoi(s); }

WINAPI BOOL shlwapi_StrToIntExW(const WCHAR *s, DWORD flags, int *out)
{
    while (*s == ' ' || *s == '\t') s++;
    int sign = 1;
    if (*s == '-' || *s == '+') {
        if (*s == '-') sign = -1;
        s++;
    }
    long long v = 0;
    int digits = 0;
    if ((flags & 1) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {     /* STIF_SUPPORT_HEX */
        s += 2;
        for (;; s++, digits++) {
            int d = *s >= '0' && *s <= '9' ? *s - '0' : lw(*s) >= 'a' && lw(*s) <= 'f' ? lw(*s) - 'a' + 10 : -1;
            if (d < 0) break;
            v = v * 16 + d;
        }
    } else {
        for (; *s >= '0' && *s <= '9'; s++, digits++) v = v * 10 + (*s - '0');
    }
    if (!digits) return FALSE;
    *out = (int)(sign * v);
    return TRUE;
}

WINAPI BOOL shlwapi_StrTrimW(WCHAR *s, const WCHAR *chars)
{
    size_t l = wlen(s), a = 0, b = l;
    while (a < b && shlwapi_StrChrW(chars, s[a])) a++;
    while (b > a && shlwapi_StrChrW(chars, s[b - 1])) b--;
    if (a == 0 && b == l) return FALSE;
    memmove(s, s + a, (b - a) * sizeof *s);
    s[b - a] = 0;
    return TRUE;
}

/* ---- paths ---- */

WINAPI WCHAR *shlwapi_PathFindFileNameW(const WCHAR *p)
{
    const WCHAR *r = p;
    for (const WCHAR *q = p; *q; q++)
        if ((sep(*q) || *q == ':') && q[1] && !sep(q[1])) r = q + 1;
    return (WCHAR *)r;
}

WINAPI char *shlwapi_PathFindFileNameA(const char *p)
{
    const char *r = p;
    for (const char *q = p; *q; q++)
        if ((sep(*q) || *q == ':') && q[1] && !sep(q[1])) r = q + 1;
    return (char *)r;
}

WINAPI WCHAR *shlwapi_PathFindExtensionW(const WCHAR *p)
{
    const WCHAR *dot = NULL, *q = p;
    for (; *q; q++) {
        if (sep(*q) || *q == ' ') dot = NULL;
        else if (*q == '.') dot = q;
    }
    return (WCHAR *)(dot ? dot : q);
}

WINAPI char *shlwapi_PathFindExtensionA(const char *p)
{
    const char *dot = NULL, *q = p;
    for (; *q; q++) {
        if (sep(*q) || *q == ' ') dot = NULL;
        else if (*q == '.') dot = q;
    }
    return (char *)(dot ? dot : q);
}

/* the root part of a path: "C:\", "\", "\\server\share\" or nothing */
static size_t root_len(const WCHAR *p)
{
    if (sep(p[0]) && sep(p[1])) {
        const WCHAR *q = p + 2;
        int parts = 0;
        while (*q && parts < 2) {
            if (sep(*q)) parts++;
            q++;
        }
        return q - p;
    }
    if (p[0] && p[1] == ':') return sep(p[2]) ? 3 : 2;
    if (sep(p[0])) return 1;
    return 0;
}

WINAPI BOOL shlwapi_PathRemoveFileSpecW(WCHAR *p)
{
    if (!p) return FALSE;
    size_t root = root_len(p);
    WCHAR *last = NULL;
    for (WCHAR *q = p + root; *q; q++)
        if (sep(*q)) last = q;
    if (last) {
        *last = 0;
        return TRUE;
    }
    if (p[root]) {
        p[root] = 0;
        return TRUE;
    }
    return FALSE;
}

WINAPI BOOL shlwapi_PathRemoveFileSpecA(char *p)
{
    if (!p) return FALSE;
    size_t l;
    WCHAR *w = u2w(p, -1, &l);
    BOOL r = shlwapi_PathRemoveFileSpecW(w);
    char *u = w2u(w, -1);
    strcpy(p, u);
    free(u);
    free(w);
    return r;
}

WINAPI void shlwapi_PathStripPathW(WCHAR *p)
{
    WCHAR *f = shlwapi_PathFindFileNameW(p);
    if (f != p) memmove(p, f, (wlen(f) + 1) * sizeof *p);
}

WINAPI void shlwapi_PathRemoveExtensionW(WCHAR *p)
{
    *shlwapi_PathFindExtensionW(p) = 0;
}

WINAPI void shlwapi_PathRemoveExtensionA(char *p)
{
    *shlwapi_PathFindExtensionA(p) = 0;
}

WINAPI BOOL shlwapi_PathRenameExtensionW(WCHAR *p, const WCHAR *ext)
{
    WCHAR *e = shlwapi_PathFindExtensionW(p);
    if ((e - p) + wlen(ext) >= MAX_PATH) return FALSE;
    shlwapi_StrCpyW(e, ext);
    return TRUE;
}

WINAPI BOOL shlwapi_PathAddExtensionW(WCHAR *p, const WCHAR *ext)
{
    if (*shlwapi_PathFindExtensionW(p)) return FALSE;
    static const WCHAR exe[] = {'.', 'e', 'x', 'e', 0};
    if (!ext) ext = exe;
    if (wlen(p) + wlen(ext) >= MAX_PATH) return FALSE;
    shlwapi_StrCatW(p, ext);
    return TRUE;
}

WINAPI WCHAR *shlwapi_PathAddBackslashW(WCHAR *p)
{
    size_t l = wlen(p);
    if (l >= MAX_PATH - 1) return NULL;
    if (l && !sep(p[l - 1])) {
        p[l++] = '\\';
        p[l] = 0;
    }
    return p + l;
}

WINAPI char *shlwapi_PathAddBackslashA(char *p)
{
    size_t l = strlen(p);
    if (l >= MAX_PATH - 1) return NULL;
    if (l && !sep(p[l - 1])) {
        p[l++] = '\\';
        p[l] = 0;
    }
    return p + l;
}

WINAPI WCHAR *shlwapi_PathRemoveBackslashW(WCHAR *p)
{
    size_t l = wlen(p);
    if (l && sep(p[l - 1]) && l > root_len(p)) {
        p[--l] = 0;
        return p + l;
    }
    return l ? p + l - 1 : p;
}

WINAPI BOOL shlwapi_PathIsRelativeW(const WCHAR *p)
{
    return !p || !(sep(p[0]) || (p[0] && p[1] == ':'));
}

WINAPI BOOL shlwapi_PathIsRelativeA(const char *p)
{
    return !p || !(sep(p[0]) || (p[0] && p[1] == ':'));
}

WINAPI BOOL shlwapi_PathIsRootW(const WCHAR *p)
{
    size_t r = p ? root_len(p) : 0;
    return r && !p[r];
}

WINAPI BOOL shlwapi_PathIsUNCW(const WCHAR *p)
{
    return p && sep(p[0]) && sep(p[1]);
}

WINAPI BOOL shlwapi_PathFileExistsW(const WCHAR *p)
{
    return p && k32_GetFileAttributesW(p) != 0xffffffff;
}

WINAPI BOOL shlwapi_PathFileExistsA(const char *p)
{
    if (!p) return FALSE;
    size_t l;
    WCHAR *w = u2w(p, -1, &l);
    BOOL r = shlwapi_PathFileExistsW(w);
    free(w);
    return r;
}

WINAPI BOOL shlwapi_PathIsDirectoryW(const WCHAR *p)
{
    DWORD a = p ? k32_GetFileAttributesW(p) : 0xffffffff;
    return a != 0xffffffff && (a & 0x10) ? 0x10 : FALSE;
}

WINAPI BOOL shlwapi_PathIsDirectoryA(const char *p)
{
    if (!p) return FALSE;
    size_t l;
    WCHAR *w = u2w(p, -1, &l);
    BOOL r = shlwapi_PathIsDirectoryW(w);
    free(w);
    return r;
}

/* PathCanonicalize: "." and ".." taken out, as text (the disk isn't asked) */
WINAPI BOOL shlwapi_PathCanonicalizeW(WCHAR *out, const WCHAR *in)
{
    if (!out || !in) return FALSE;
    size_t n = wlen(in);
    if (n >= MAX_PATH) return FALSE;
    WCHAR buf[MAX_PATH];
    size_t root = root_len(in), o = 0;
    for (size_t i = 0; i < root; i++) buf[o++] = in[i] == '/' ? '\\' : in[i];
    size_t floor = o;
    const WCHAR *s = in + root;
    while (*s) {
        const WCHAR *e = s;
        while (*e && !sep(*e)) e++;
        size_t len = e - s;
        if (len == 1 && s[0] == '.') {
            /* nothing */
        } else if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (o > floor) {
                if (buf[o - 1] == '\\') o--;
                while (o > floor && buf[o - 1] != '\\') o--;
            }
        } else if (len) {
            if (o > floor && buf[o - 1] != '\\') buf[o++] = '\\';
            memcpy(buf + o, s, len * sizeof *s);
            o += len;
        }
        s = *e ? e + 1 : e;
        if (!*s && *e && len && !(len <= 2 && s[-2] == '.') && o > floor && buf[o - 1] != '\\') {
            /* a trailing separator after a name stays */
            buf[o++] = '\\';
        }
    }
    if (!o) buf[o++] = '\\';
    buf[o] = 0;
    memcpy(out, buf, (o + 1) * sizeof *out);
    return TRUE;
}

WINAPI WCHAR *shlwapi_PathCombineW(WCHAR *out, const WCHAR *dir, const WCHAR *file)
{
    if (!out || (!dir && !file)) return NULL;
    WCHAR tmp[MAX_PATH * 2];
    if (!file || !*file) {
        if (wlen(dir) >= MAX_PATH) return NULL;
        shlwapi_StrCpyW(tmp, dir);
    } else if (!dir || !*dir || !shlwapi_PathIsRelativeW(file)) {
        if (dir && *dir && sep(file[0]) && !sep(file[1]) && dir[0] && dir[1] == ':') {
            /* "\x" goes on the directory's drive */
            tmp[0] = dir[0];
            tmp[1] = ':';
            shlwapi_StrCpyW(tmp + 2, file);
        } else {
            shlwapi_StrCpyW(tmp, file);
        }
    } else {
        if (wlen(dir) + wlen(file) + 2 >= MAX_PATH * 2) return NULL;
        shlwapi_StrCpyW(tmp, dir);
        shlwapi_PathAddBackslashW(tmp);
        shlwapi_StrCatW(tmp, file);
    }
    if (!shlwapi_PathCanonicalizeW(out, tmp)) {
        out[0] = 0;
        return NULL;
    }
    return out;
}

WINAPI char *shlwapi_PathCombineA(char *out, const char *dir, const char *file)
{
    size_t l;
    WCHAR *wd = dir ? u2w(dir, -1, &l) : NULL, *wf = file ? u2w(file, -1, &l) : NULL, wo[MAX_PATH];
    WCHAR *r = shlwapi_PathCombineW(wo, wd, wf);
    free(wd);
    free(wf);
    if (!r) {
        if (out) out[0] = 0;
        return NULL;
    }
    char *u = w2u(wo, -1);
    strncpy(out, u, MAX_PATH - 1);
    out[MAX_PATH - 1] = 0;
    free(u);
    return out;
}

WINAPI BOOL shlwapi_PathAppendW(WCHAR *path, const WCHAR *more)
{
    if (!path || !more) return FALSE;
    while (sep(*more)) more++;
    WCHAR out[MAX_PATH];
    if (!shlwapi_PathCombineW(out, path, more)) return FALSE;
    shlwapi_StrCpyW(path, out);
    return TRUE;
}

WINAPI BOOL shlwapi_PathAppendA(char *path, const char *more)
{
    if (!path || !more) return FALSE;
    while (sep(*more)) more++;
    char out[MAX_PATH];
    if (!shlwapi_PathCombineA(out, path, more)) return FALSE;
    strcpy(path, out);
    return TRUE;
}

WINAPI void shlwapi_PathQuoteSpacesW(WCHAR *p)
{
    size_t l = wlen(p);
    if (!shlwapi_StrChrW(p, ' ') || l + 3 > MAX_PATH) return;
    memmove(p + 1, p, (l + 1) * sizeof *p);
    p[0] = '"';
    p[l + 1] = '"';
    p[l + 2] = 0;
}

WINAPI void shlwapi_PathUnquoteSpacesW(WCHAR *p)
{
    size_t l = wlen(p);
    if (l >= 2 && p[0] == '"' && p[l - 1] == '"') {
        memmove(p, p + 1, (l - 2) * sizeof *p);
        p[l - 2] = 0;
    }
}

WINAPI BOOL shlwapi_PathMatchSpecW(const WCHAR *name, const WCHAR *spec)
{
    /* one pattern, or several separated by ';' */
    for (;;) {
        while (*spec == ' ') spec++;
        const WCHAR *end = spec;
        while (*end && *end != ';') end++;
        /* glob match name against spec..end */
        const WCHAR *n = name, *s = spec, *star = NULL, *mark = NULL;
        int ok = 1;
        while (*n) {
            if (s < end && (*s == '?' || lw(*s) == lw(*n))) {
                s++;
                n++;
            } else if (s < end && *s == '*') {
                star = s++;
                mark = n;
            } else if (star) {
                s = star + 1;
                n = ++mark;
            } else {
                ok = 0;
                break;
            }
        }
        while (ok && s < end && *s == '*') s++;
        if (ok && s == end) return TRUE;
        if (!*end) return FALSE;
        spec = end + 1;
    }
}

/* ---- IsOS (shlwapi #437): what kind of Windows this is ----
   Ditto answers as Windows 10 Pro, a workstation in no domain with fast
   user switching; OS_WOW6432 is for 32-bit programs (pe32.c answers it). */
WINAPI BOOL shlwapi_IsOS(DWORD id)
{
    switch (id) {
    case 1:     /* OS_NT */
    case 3:     /* OS_NT4ORGREATER */
    case 7:     /* OS_WIN2000ORGREATER */
    case 8:     /* OS_WIN2000PRO */
    case 18:    /* OS_XPORGREATER */
    case 20:    /* OS_PROFESSIONAL */
    case 26:    /* OS_FASTUSERSWITCHING */
    case 27:    /* OS_WELCOMELOGONUI */
        return TRUE;
    }
    return FALSE;
}

/* Ditto's paths are all on its own disk: none is on the network */
WINAPI BOOL shlwapi_PathIsNetworkPathW(const WCHAR *path)
{
    return path && path[0] == '\\' && path[1] == '\\' && path[2] != '?' && path[2] != '.';
}

/* "C:\home\a\x" with %USERPROFILE% for the part that is the profile */
WINAPI BOOL shlwapi_PathUnExpandEnvStringsW(const WCHAR *path, WCHAR *out, UINT cap)
{
    static const char *const vars[] = {"APPDATA", "LOCALAPPDATA", "USERPROFILE", "ProgramFiles", "SystemRoot"};
    WINAPI DWORD k32_GetEnvironmentVariableW(const WCHAR *name, WCHAR *buf, DWORD cap);
    for (size_t i = 0; i < sizeof vars / sizeof *vars; i++) {
        WCHAR name[32], val[1024];
        size_t k = 0;
        for (; vars[i][k]; k++) name[k] = (WCHAR)vars[i][k];
        name[k] = 0;
        DWORD n = k32_GetEnvironmentVariableW(name, val, 1024);
        if (!n || n >= 1024) continue;
        size_t j = 0;
        while (j < n && path[j] && wupper(path[j]) == wupper(val[j])) j++;
        if (j < n || (path[j] && path[j] != '\\')) continue;
        size_t rest = wlen(path + j);
        if (k + 2 + rest + 1 > cap) return FALSE;
        out[0] = '%';
        memcpy(out + 1, name, k * 2);
        out[k + 1] = '%';
        memcpy(out + k + 2, path + j, (rest + 1) * 2);
        return TRUE;
    }
    return FALSE;
}

/* completion lists under edit boxes: none here, and the box works without */
WINAPI LONG shlwapi_SHAutoComplete(HANDLE edit, DWORD flags) { return 0; }
