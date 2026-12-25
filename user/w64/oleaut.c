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
#include "shlink.h"
int32_t gameio_create(const void *clsid, const void *iid, void **out);   /* com.c */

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

/* Each thread's apartment: COINIT_APARTMENTTHREADED (2) makes it a
 * single-threaded one, anything else the multithreaded one.  A second
 * CoInitialize in the same kind says S_FALSE, in the other kind
 * RPC_E_CHANGED_MODE, as on Windows. */
static __thread int co_inits, co_sta;
static int mta_users;

#define S_FALSE_ 1
#define RPC_E_CHANGED_MODE ((int32_t)0x80010106)
#define CO_E_NOTINITIALIZED ((int32_t)0x800401F0)

WINAPI int32_t ole32_CoInitializeEx(void *reserved, DWORD flags)
{
    int sta = (flags & 2) != 0;
    if (co_inits) {
        if (sta != co_sta) return RPC_E_CHANGED_MODE;
        co_inits++;
        return S_FALSE_;
    }
    co_inits = 1;
    co_sta = sta;
    return 0;
}

WINAPI int32_t ole32_CoInitialize(void *reserved) { return ole32_CoInitializeEx(reserved, 2); }
WINAPI void ole32_CoUninitialize(void)
{
    if (co_inits) co_inits--;
}
WINAPI int32_t ole32_OleInitialize(void *reserved)
{
    int32_t r = ole32_CoInitializeEx(reserved, 2);
    return r < 0 ? r : 0;
}
WINAPI void ole32_OleUninitialize(void) { ole32_CoUninitialize(); }

/* APTTYPE_STA 0, APTTYPE_MTA 1, APTTYPE_MAINSTA 3; a thread that hasn't
 * joined one is in the MTA while another thread keeps it alive */
WINAPI int32_t ole32_CoGetApartmentType(int *type, int *qualifier)
{
    if (!type || !qualifier) return ((int32_t)0x80070057);
    *qualifier = 0;                     /* APTTYPEQUALIFIER_NONE */
    if (co_inits) {
        *type = co_sta ? 0 : 1;
        return 0;
    }
    if (__atomic_load_n(&mta_users, __ATOMIC_SEQ_CST)) {
        *type = 1;
        *qualifier = 1;                 /* APTTYPEQUALIFIER_IMPLICIT_MTA */
        return 0;
    }
    *type = -1;                         /* APTTYPE_CURRENT: none */
    return CO_E_NOTINITIALIZED;
}

WINAPI int32_t ole32_CoIncrementMTAUsage(void **cookie)
{
    if (!cookie) return ((int32_t)0x80070057);
    __atomic_add_fetch(&mta_users, 1, __ATOMIC_SEQ_CST);
    *cookie = (void *)(uintptr_t)1;
    return 0;
}

WINAPI int32_t ole32_CoDecrementMTAUsage(void *cookie)
{
    if (cookie) __atomic_sub_fetch(&mta_users, 1, __ATOMIC_SEQ_CST);
    return 0;
}
WINAPI void *ole32_CoTaskMemAlloc(SIZE_T n) { return malloc(n ? n : 1); }
WINAPI void *ole32_CoTaskMemRealloc(void *p, SIZE_T n) { return realloc(p, n ? n : 1); }
WINAPI void ole32_CoTaskMemFree(void *p) { free(p); }

/* The shell's ShellLink (shlink.c) and the game APIs' classes (com.c:
 * DirectSound, WASAPI's device enumerator, XAudio2 2.7, DirectInput); for
 * the rest programs fall back or report it */
WINAPI int32_t ole32_CoCreateInstance(const void *clsid, void *outer, DWORD ctx, const void *iid, void **out)
{
    if (out) *out = NULL;
    if (clsid && iid && out && !outer && !memcmp(clsid, shlink_clsid, 16)) return shlink_create64(iid, out);
    if (clsid && iid && out && !outer) return gameio_create(clsid, iid, out);   /* sound and input (com.c) */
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

/* COM's process-wide settings: there are no other processes' objects
 * to call, so nothing is checked against them. */
WINAPI int32_t ole32_CoInitializeSecurity(void *sd, LONG nauth, void *auth, void *reserved, DWORD level,
                                          DWORD imp, void *list, DWORD caps, void *reserved3)
{
    return 0;
}

WINAPI int32_t ole32_CoAllowSetForegroundWindow(void *unk, void *reserved)
{
    return 0;
}

/* SetOaNoCache: BSTRs are never cached here anyway */
WINAPI void oleaut32_SetOaNoCache(void)
{
}

/* ---- Windows Runtime: strings and classes ----
 * An HSTRING is a pointer to this, made by WindowsCreateString or kept
 * by the caller in its HSTRING_HEADER (24 bytes) for a reference string,
 * which isn't copied and needn't be freed. */
struct hstring {
    uint32_t flags;             /* 1: a reference string */
    uint32_t len;
    const WCHAR *buf;
    int32_t refs;
    uint32_t pad;
};

#define E_INVALIDARG ((int32_t)0x80070057)
#define E_OUTOFMEMORY ((int32_t)0x8007000E)

WINAPI int32_t ole32_WindowsCreateString(const WCHAR *s, uint32_t len, struct hstring **out)
{
    if (!out || (!s && len)) return E_INVALIDARG;
    *out = NULL;
    if (!len) return 0;                     /* the empty string is NULL */
    struct hstring *h = malloc(sizeof *h + ((size_t)len + 1) * 2);
    if (!h) return E_OUTOFMEMORY;
    WCHAR *b = (WCHAR *)(h + 1);
    memcpy(b, s, (size_t)len * 2);
    b[len] = 0;
    h->flags = 0;
    h->len = len;
    h->buf = b;
    h->refs = 1;
    *out = h;
    return 0;
}

WINAPI int32_t ole32_WindowsCreateStringReference(const WCHAR *s, uint32_t len, struct hstring *header,
                                                  struct hstring **out)
{
    if (!out || !header || (!s && len) || (s && s[len])) return E_INVALIDARG;
    *out = NULL;
    if (!len) return 0;
    header->flags = 1;
    header->len = len;
    header->buf = s;
    header->refs = 0;
    *out = header;
    return 0;
}

WINAPI int32_t ole32_WindowsDeleteString(struct hstring *h)
{
    if (h && !(h->flags & 1) && !__atomic_sub_fetch(&h->refs, 1, __ATOMIC_SEQ_CST)) free(h);
    return 0;
}

WINAPI int32_t ole32_WindowsDuplicateString(struct hstring *h, struct hstring **out)
{
    if (!out) return E_INVALIDARG;
    if (!h) {
        *out = NULL;
        return 0;
    }
    if (h->flags & 1) return ole32_WindowsCreateString(h->buf, h->len, out);
    __atomic_add_fetch(&h->refs, 1, __ATOMIC_SEQ_CST);
    *out = h;
    return 0;
}

WINAPI const WCHAR *ole32_WindowsGetStringRawBuffer(struct hstring *h, uint32_t *len)
{
    if (len) *len = h ? h->len : 0;
    return h ? h->buf : (const WCHAR *)L"";
}

WINAPI uint32_t ole32_WindowsGetStringLen(struct hstring *h)
{
    return h ? h->len : 0;
}

WINAPI BOOL ole32_WindowsIsStringEmpty(struct hstring *h)
{
    return !h || !h->len;
}

/* No Windows Runtime classes are registered: the program learns that
 * the class it wants isn't on this system, as on Windows 7. */
WINAPI int32_t ole32_RoGetActivationFactory(struct hstring *cls, const void *iid, void **out)
{
    if (out) *out = NULL;
    return (int32_t)0x80040154;             /* REGDB_E_CLASSNOTREG */
}

WINAPI int32_t ole32_RoActivateInstance(struct hstring *cls, void **out)
{
    if (out) *out = NULL;
    return (int32_t)0x80040154;
}

WINAPI int32_t ole32_RoInitialize(int type)
{
    return 0;
}

WINAPI void ole32_RoUninitialize(void)
{
}
