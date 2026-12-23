/*
 * version.c: version.dll, which reads the version resource of a
 * program or DLL file: GetFileVersionInfoSize, GetFileVersionInfo and
 * VerQueryValue, in their W and A forms.
 *
 * The file is read from disk (it need not be loaded): its sections place
 * the resource directory, whose RT_VERSION entry holds a VS_VERSIONINFO
 * tree.  Each node of the tree is
 *     WORD length, WORD value length, WORD type (1 text, 0 binary),
 *     WCHAR key[] (ended by a zero), padding to 4 bytes,
 *     the value, padding to 4 bytes, the children,
 * and VerQueryValue walks it by the keys of a path like
 * \StringFileInfo\040904B0\ProductVersion.
 *
 * SPDX-License-Identifier: MIT
 */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "w64.h"

#define RT_VERSION 16

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

/* The file offset of an RVA, by the section that holds it */
static long rva_off(const uint8_t *f, size_t n, const uint8_t *sects, int ns, uint32_t rva)
{
    for (int i = 0; i < ns; i++) {
        const uint8_t *s = sects + 40 * i;
        if ((size_t)(s + 40 - f) > n) return -1;
        uint32_t va = rd32(s + 12), vsize = rd32(s + 8), raw = rd32(s + 20), rsize = rd32(s + 16);
        uint32_t span = vsize > rsize ? vsize : rsize;
        if (rva >= va && rva < va + span) {
            uint32_t off = raw + (rva - va);
            return off < n ? (long)off : -1;
        }
    }
    return -1;
}

/* The first entry of a resource directory (or the one with id `want`) */
static long res_entry(const uint8_t *f, size_t n, long base, long dir, int want, int *is_dir)
{
    if (dir < 0 || (size_t)dir + 16 > n) return -1;
    int count = rd16(f + dir + 12) + rd16(f + dir + 14);
    for (int i = 0; i < count; i++) {
        long e = dir + 16 + 8 * i;
        if ((size_t)e + 8 > n) return -1;
        uint32_t id = rd32(f + e), to = rd32(f + e + 4);
        if (want >= 0 && ((id & 0x80000000u) || id != (uint32_t)want)) continue;
        *is_dir = (to & 0x80000000u) != 0;
        return base + (long)(to & 0x7fffffffu);
    }
    return -1;
}

/* The version resource of a file, read whole: a malloc'd copy */
static uint8_t *version_resource(const char *upath, uint32_t *size)
{
    int fd = open(upath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    uint8_t *f = MAP_FAILED;
    if (fstat(fd, &st) == 0 && st.st_size > 64)
        f = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) return NULL;
    size_t n = (size_t)st.st_size;
    uint8_t *out = NULL;
    uint32_t pe = rd32(f + 0x3c);
    if (f[0] != 'M' || f[1] != 'Z' || (size_t)pe + 24 > n || memcmp(f + pe, "PE\0\0", 4)) goto done;
    int ns = rd16(f + pe + 6);
    uint16_t opt = rd16(f + pe + 20);
    const uint8_t *oh = f + pe + 24;
    if ((size_t)(oh - f) + opt > n) goto done;
    int plus = rd16(oh) == 0x20b;
    uint32_t ndirs = rd32(oh + (plus ? 108 : 92));
    if (ndirs < 3) goto done;
    const uint8_t *dd = oh + (plus ? 112 : 96) + 8 * 2;    /* the resource directory */
    uint32_t rva = rd32(dd);
    if (!rva) goto done;
    const uint8_t *sects = oh + opt;
    long base = rva_off(f, n, sects, ns, rva);
    if (base < 0) goto done;
    int isdir = 0;
    long t = res_entry(f, n, base, base, RT_VERSION, &isdir);
    if (t < 0 || !isdir) goto done;
    long nm = res_entry(f, n, base, t, -1, &isdir);
    if (nm < 0 || !isdir) goto done;
    long lg = res_entry(f, n, base, nm, -1, &isdir);
    if (lg < 0 || isdir || (size_t)lg + 8 > n) goto done;
    uint32_t drva = rd32(f + lg), dsize = rd32(f + lg + 4);
    long doff = rva_off(f, n, sects, ns, drva);
    if (doff < 0 || (size_t)doff + dsize > n || dsize < 6) goto done;
    out = malloc(dsize);
    if (out) {
        memcpy(out, f + doff, dsize);
        *size = dsize;
    }
done:
    munmap(f, n);
    return out;
}

WINAPI DWORD version_GetFileVersionInfoSizeW(const WCHAR *path, DWORD *handle)
{
    if (handle) *handle = 0;
    if (!path) { set_error(ERROR_INVALID_PARAMETER); return 0; }
    char *u = wwin_to_unix(path);
    uint32_t size = 0;
    uint8_t *r = u ? version_resource(u, &size) : NULL;
    free(u);
    if (!r) {
        set_error(1813);                    /* ERROR_RESOURCE_TYPE_NOT_FOUND */
        return 0;
    }
    free(r);
    return size * 2 + 4;                    /* room Windows also asks for (an "A" copy) */
}

WINAPI BOOL version_GetFileVersionInfoW(const WCHAR *path, DWORD handle, DWORD len, void *data)
{
    if (!path || !data) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    char *u = wwin_to_unix(path);
    uint32_t size = 0;
    uint8_t *r = u ? version_resource(u, &size) : NULL;
    free(u);
    if (!r) {
        set_error(1813);
        return FALSE;
    }
    memset(data, 0, len);
    memcpy(data, r, size < len ? size : len);
    free(r);
    return TRUE;
}

WINAPI DWORD version_GetFileVersionInfoSizeA(const char *path, DWORD *handle)
{
    WCHAR *w = path ? u2w(path, -1, NULL) : NULL;
    DWORD r = version_GetFileVersionInfoSizeW(w, handle);
    free(w);
    return r;
}

WINAPI BOOL version_GetFileVersionInfoA(const char *path, DWORD handle, DWORD len, void *data)
{
    WCHAR *w = path ? u2w(path, -1, NULL) : NULL;
    BOOL r = version_GetFileVersionInfoW(w, handle, len, data);
    free(w);
    return r;
}

WINAPI DWORD version_GetFileVersionInfoSizeExW(DWORD flags, const WCHAR *path, DWORD *handle)
{
    return version_GetFileVersionInfoSizeW(path, handle);
}

WINAPI BOOL version_GetFileVersionInfoExW(DWORD flags, const WCHAR *path, DWORD handle, DWORD len, void *data)
{
    return version_GetFileVersionInfoW(path, handle, len, data);
}

static WCHAR lower_w(WCHAR c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static size_t align4(size_t v) { return (v + 3) & ~(size_t)3; }

/* A node's parts: key, value and the first child, as offsets in the node */
struct vnode { const uint8_t *p; uint16_t len, vlen, type; const WCHAR *key; size_t value, children; };

static int node_at(const uint8_t *p, const uint8_t *end, struct vnode *v)
{
    if (p + 6 > end) return 0;
    v->p = p;
    v->len = rd16(p);
    v->vlen = rd16(p + 2);
    v->type = rd16(p + 4);
    if (v->len < 6 || p + v->len > end) return 0;
    v->key = (const WCHAR *)(p + 6);
    size_t k = 6;
    while (k + 2 <= v->len && rd16(p + k)) k += 2;
    k += 2;
    v->value = align4(k);
    size_t vbytes = v->type == 1 ? 2 * (size_t)v->vlen : v->vlen;
    v->children = align4(v->value + vbytes);
    if (v->value > v->len) v->value = v->len;
    if (v->children > v->len) v->children = v->len;
    return 1;
}

static int key_is(const WCHAR *key, const uint8_t *end, const WCHAR *part, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if ((const uint8_t *)(key + i + 1) > end) return 0;
        if (lower_w(key[i]) != lower_w(part[i])) return 0;
    }
    return !key[n];
}

static BOOL query(const void *block, const WCHAR *sub, void **out, UINT *len)
{
    if (!block || !sub || !out) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    const uint8_t *b = block;
    struct vnode v;
    if (!node_at(b, b + rd16(b), &v)) return FALSE;
    const WCHAR *s = sub;
    for (;;) {
        while (*s == '\\') s++;
        if (!*s) break;
        size_t n = 0;
        while (s[n] && s[n] != '\\') n++;
        const uint8_t *c = v.p + v.children, *end = v.p + v.len;
        struct vnode ch;
        int found = 0;
        while (c + 6 <= end && node_at(c, end, &ch)) {
            if (key_is(ch.key, end, s, n)) { found = 1; break; }
            c += align4(ch.len);
        }
        if (!found) {
            set_error(1813);
            return FALSE;
        }
        v = ch;
        s += n;
    }
    *out = (void *)(v.p + v.value);
    if (len) *len = v.vlen;
    return v.vlen != 0 || v.type == 1;
}

WINAPI BOOL version_VerQueryValueW(const void *block, const WCHAR *sub, void **out, UINT *len)
{
    return query(block, sub, out, len);
}

/* The A form: the same tree, the path given in UTF-8; text values are
   returned as they are kept (UTF-16), as winrun's narrow strings would
   need a copy the caller does not free */
WINAPI BOOL version_VerQueryValueA(const void *block, const char *sub, void **out, UINT *len)
{
    WCHAR *w = sub ? u2w(sub, -1, NULL) : NULL;
    BOOL r = query(block, w, out, len);
    free(w);
    return r;
}
