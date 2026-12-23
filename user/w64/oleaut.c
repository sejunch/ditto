/*
 * oleaut.c: oleaut32's strings and variants, the part programs use
 * without COM objects: BSTR (a length in bytes before the characters, a
 * zero after them) and VARIANT's clearing and copying.  32-bit programs
 * get the same functions with 32-bit memory from pe32.c.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "w64.h"

#define VT_EMPTY 0
#define VT_BSTR 8

WINAPI WCHAR *oleaut32_SysAllocStringLen(const WCHAR *s, UINT n)
{
    uint8_t *m = malloc(4 + (size_t)n * 2 + 2);
    if (!m) return NULL;
    *(uint32_t *)m = n * 2;
    WCHAR *b = (WCHAR *)(m + 4);
    if (s) memcpy(b, s, (size_t)n * 2);
    else memset(b, 0, (size_t)n * 2);
    b[n] = 0;
    return b;
}

WINAPI WCHAR *oleaut32_SysAllocString(const WCHAR *s)
{
    if (!s) return NULL;
    UINT n = 0;
    while (s[n]) n++;
    return oleaut32_SysAllocStringLen(s, n);
}

WINAPI WCHAR *oleaut32_SysAllocStringByteLen(const char *s, UINT n)
{
    uint8_t *m = malloc(4 + (size_t)n + 2);
    if (!m) return NULL;
    *(uint32_t *)m = n;
    if (s) memcpy(m + 4, s, n);
    else memset(m + 4, 0, n);
    m[4 + n] = m[5 + n] = 0;
    return (WCHAR *)(m + 4);
}

WINAPI void oleaut32_SysFreeString(WCHAR *b)
{
    if (b) free((uint8_t *)b - 4);
}

WINAPI UINT oleaut32_SysStringLen(const WCHAR *b) { return b ? ((const uint32_t *)b)[-1] / 2 : 0; }
WINAPI UINT oleaut32_SysStringByteLen(const WCHAR *b) { return b ? ((const uint32_t *)b)[-1] : 0; }

WINAPI int oleaut32_SysReAllocStringLen(WCHAR **b, const WCHAR *s, UINT n)
{
    WCHAR *nb = oleaut32_SysAllocStringLen(s, n);
    if (!nb) return 0;
    oleaut32_SysFreeString(*b);
    *b = nb;
    return 1;
}

WINAPI int oleaut32_SysReAllocString(WCHAR **b, const WCHAR *s)
{
    WCHAR *nb = oleaut32_SysAllocString(s);
    if (s && !nb) return 0;
    oleaut32_SysFreeString(*b);
    *b = nb;
    return 1;
}

/* VARIANT: vt at 0, the value at 8 (24 bytes on x64) */
WINAPI void oleaut32_VariantInit(uint16_t *v) { v[0] = VT_EMPTY; }

WINAPI int32_t oleaut32_VariantClear(uint16_t *v)
{
    if (v[0] == VT_BSTR) oleaut32_SysFreeString(*(WCHAR **)(v + 4));
    v[0] = VT_EMPTY;
    return 0;
}

WINAPI int32_t oleaut32_VariantCopy(uint16_t *dst, const uint16_t *src)
{
    if (dst == src) return 0;
    oleaut32_VariantClear(dst);
    memcpy(dst, src, 24);
    if (src[0] == VT_BSTR) {
        const WCHAR *s = *(WCHAR *const *)(src + 4);
        WCHAR *c = s ? oleaut32_SysAllocStringLen(s, oleaut32_SysStringLen(s)) : NULL;
        if (s && !c) {
            dst[0] = VT_EMPTY;
            return (int32_t)0x8007000e;             /* E_OUTOFMEMORY */
        }
        *(WCHAR **)(dst + 4) = c;
    }
    return 0;
}

/* ---- ole32: COM's start and stop; no COM objects yet ---- */

WINAPI int32_t ole32_CoInitializeEx(void *reserved, DWORD flags) { return 0; }       /* S_OK */
WINAPI int32_t ole32_CoInitialize(void *reserved) { return 0; }
WINAPI void ole32_CoUninitialize(void) {}
WINAPI int32_t ole32_OleInitialize(void *reserved) { return 0; }
WINAPI void ole32_OleUninitialize(void) {}
WINAPI void *ole32_CoTaskMemAlloc(SIZE_T n) { return malloc(n ? n : 1); }
WINAPI void *ole32_CoTaskMemRealloc(void *p, SIZE_T n) { return realloc(p, n ? n : 1); }
WINAPI void ole32_CoTaskMemFree(void *p) { free(p); }

/* no class is registered: programs fall back or report it */
WINAPI int32_t ole32_CoCreateInstance(const void *clsid, void *outer, DWORD ctx, const void *iid, void **out)
{
    if (out) *out = NULL;
    return (int32_t)0x80040154;                     /* REGDB_E_CLASSNOTREG */
}

/* GUIDs as text: {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX} */
#define CO_E_CLASSSTRING ((int32_t)0x800401f3)
#define E_INVALIDARG_ ((int32_t)0x80070057)

static int hexval(WCHAR c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int read_hex(const WCHAR *s, int n, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        int d = hexval(s[i]);
        if (d < 0) return 0;
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return 1;
}

static int32_t guid_from_string(const WCHAR *s, uint8_t *g)
{
    if (!s || !g) return E_INVALIDARG_;
    static const int dash[] = { 9, 14, 19, 24 };
    uint32_t a, b, c, v;
    if (s[0] != '{' || s[37] != '}' || s[38]) return CO_E_CLASSSTRING;
    for (int i = 0; i < 4; i++)
        if (s[dash[i]] != '-') return CO_E_CLASSSTRING;
    if (!read_hex(s + 1, 8, &a) || !read_hex(s + 10, 4, &b) || !read_hex(s + 15, 4, &c)) return CO_E_CLASSSTRING;
    memcpy(g, &a, 4);
    uint16_t b16 = (uint16_t)b, c16 = (uint16_t)c;
    memcpy(g + 4, &b16, 2);
    memcpy(g + 6, &c16, 2);
    static const int at[] = { 20, 22, 25, 27, 29, 31, 33, 35 };
    for (int i = 0; i < 8; i++) {
        if (!read_hex(s + at[i], 2, &v)) return CO_E_CLASSSTRING;
        g[8 + i] = (uint8_t)v;
    }
    return 0;
}

WINAPI int32_t ole32_CLSIDFromString(const WCHAR *s, void *clsid)
{
    if (s && !s[0] && clsid) {                         /* an empty string is CLSID_NULL */
        memset(clsid, 0, 16);
        return 0;
    }
    return guid_from_string(s, clsid);
}

WINAPI int32_t ole32_IIDFromString(const WCHAR *s, void *iid)
{
    if (!s && iid) {
        memset(iid, 0, 16);
        return 0;
    }
    return guid_from_string(s, iid) ? E_INVALIDARG_ : 0;
}

WINAPI int ole32_StringFromGUID2(const void *guid, WCHAR *buf, int cch)
{
    if (!guid || !buf || cch < 39) return 0;
    const uint8_t *g = guid;
    uint32_t a;
    uint16_t b, c;
    memcpy(&a, g, 4);
    memcpy(&b, g + 4, 2);
    memcpy(&c, g + 6, 2);
    char t[40];
    snprintf(t, sizeof t, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", a, b, c, g[8], g[9], g[10], g[11],
             g[12], g[13], g[14], g[15]);
    for (int i = 0; i < 39; i++) buf[i] = (WCHAR)(unsigned char)t[i];
    return 39;
}
