/*
 * rsrc.c: a module's resources (the PE resource directory), for 64-bit
 * programs and, through pe32.c, for 32-bit ones.
 *
 * The directory is a tree three levels deep: types, then the names of
 * one type, then the languages of one name, whose leaves are data
 * entries { rva, size, code page, 0 }.  Each directory lists its named
 * entries first (the key's high bit set: an offset to a counted UTF-16
 * string, kept upper case by the resource compilers), then the ones
 * with a number.  A program names a type or a resource by a number below
 * 0x10000 (MAKEINTRESOURCE), by a string, or by "#123", which is the
 * number 123.
 *
 * FindResource's handle (HRSRC) is the address of the data entry, as on
 * Windows; LoadResource turns it into the data's address.  The
 * enumerations call the program back with each type, name or language:
 * a number as MAKEINTRESOURCE, a string as a NUL-terminated copy that
 * lives as long as the callback runs.  A callback that returns FALSE
 * stops the walk, and the enumeration then fails with
 * ERROR_RESOURCE_ENUM_USER_STOP, as Windows' does since Vista.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>

#include "pe.h"
#include "w64.h"
#include "rsrc.h"

/* The resource directory of an image mapped at base (PE32 or PE32+). */
int w64_rsrc_at(const void *base, uint64_t image_size, struct w64_rsrc *r)
{
    r->root = NULL;
    r->size = 0;
    if (!base || image_size < 0x200) return 0;
    const uint8_t *b = base;
    if (b[0] != 'M' || b[1] != 'Z') return 0;
    uint32_t pe = *(const uint32_t *)(b + 0x3c);
    if (pe > image_size - 24 - 112 - 16 * 8 || memcmp(b + pe, "PE\0\0", 4)) return 0;
    const uint8_t *o = b + pe + 24;
    uint16_t magic = *(const uint16_t *)o;
    uint32_t ndirs, at;
    if (magic == 0x10b) ndirs = *(const uint32_t *)(o + 92), at = 96;
    else if (magic == 0x20b) ndirs = *(const uint32_t *)(o + 108), at = 112;
    else return 0;
    if (ndirs <= PE_DIR_RESOURCE) return 0;
    uint32_t rva = *(const uint32_t *)(o + at + 8 * PE_DIR_RESOURCE);
    uint32_t size = *(const uint32_t *)(o + at + 8 * PE_DIR_RESOURCE + 4);
    if (!rva || size < 16 || rva >= image_size || size > image_size - rva) return 0;
    r->root = b + rva;
    r->size = size;
    return 1;
}

/* The key as given: a number below 0x10000, "#123", or a name */
static void key_of(const void *v, int wide, struct w64_rsrc_key *k)
{
    k->id = 0;
    k->w = NULL;
    k->a = NULL;
    uintptr_t u = (uintptr_t)v;
    if (u < 0x10000) {
        k->id = (uint32_t)u;
        return;
    }
    if (wide) {
        const WCHAR *w = v;
        if (w[0] == '#') {
            uint32_t n = 0;
            for (const WCHAR *p = w + 1; *p >= '0' && *p <= '9'; p++) n = n * 10 + (uint32_t)(*p - '0');
            k->id = n & 0xffff;
            return;
        }
        k->w = w;
    } else {
        const char *a = v;
        if (a[0] == '#') {
            k->id = (uint32_t)atoi(a + 1) & 0xffff;
            return;
        }
        k->a = a;
    }
}

static int entries(const struct w64_rsrc *r, uint32_t dir, uint32_t *n)
{
    if (dir > r->size || r->size - dir < 16) return 0;
    const uint16_t *h = (const uint16_t *)(r->root + dir);
    *n = (uint32_t)h[6] + h[7];
    if ((r->size - dir - 16) / 8 < *n) *n = (r->size - dir - 16) / 8;
    return 1;
}

/* the counted string at off, or NULL if it isn't inside */
static const uint16_t *name_at(const struct w64_rsrc *r, uint32_t off)
{
    if (off > r->size || r->size - off < 2) return NULL;
    const uint16_t *s = (const uint16_t *)(r->root + off);
    if ((r->size - off - 2) / 2 < s[0]) return NULL;
    return s;
}

static uint32_t up(uint32_t c) { return c < 0x10000 ? wupper((WCHAR)c) : c; }

static int key_match(const struct w64_rsrc *r, uint32_t key, const struct w64_rsrc_key *k)
{
    if (!k->w && !k->a) return !(key & 0x80000000u) && key == k->id;
    if (!(key & 0x80000000u)) return 0;
    const uint16_t *s = name_at(r, key & 0x7fffffffu);
    if (!s) return 0;
    for (uint16_t i = 0; i < s[0]; i++) {
        uint32_t c = k->w ? k->w[i] : (uint8_t)k->a[i];
        if (!c || up(c) != up(s[1 + i])) return 0;
    }
    return k->w ? !k->w[s[0]] : !k->a[s[0]];
}

/* The entry of directory dir for a key: its offset word (the high bit:
 * a directory), or 0 */
static uint32_t lookup(const struct w64_rsrc *r, uint32_t dir, const struct w64_rsrc_key *k)
{
    uint32_t n;
    if (!entries(r, dir, &n)) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t *e = (const uint32_t *)(r->root + dir + 16 + 8 * i);
        if (key_match(r, e[0], k)) return e[1];
    }
    return 0;
}

/* The language to use among a name's: the one asked for, then one of
 * the same primary language, then neutral, the user's default, US
 * English, and the first (FindResource's order, near enough). */
static uint32_t pick_lang(const struct w64_rsrc *r, uint32_t dir, WORD lang)
{
    uint32_t n;
    if (!entries(r, dir, &n) || !n) return 0;
    const uint32_t *e = (const uint32_t *)(r->root + dir + 16);
    const uint32_t want[] = { lang, 0x10000u | (lang & 0x3ffu), 0, 0x400, 0x800, 0x409, 0x10009 };
    for (size_t w = lang ? 0 : 2; w < sizeof want / sizeof *want; w++)
        for (uint32_t i = 0; i < n; i++) {
            uint32_t key = e[2 * i];
            if (key & 0x80000000u) continue;
            if (want[w] & 0x10000u ? (key & 0x3ffu) == (want[w] & 0x3ffu) : key == want[w]) return e[2 * i + 1];
        }
    return e[1];
}

const void *w64_rsrc_find(const struct w64_rsrc *r, const void *type, const void *name, WORD lang, int wide)
{
    if (!r->root) {
        set_error(ERROR_RESOURCE_DATA_NOT_FOUND);
        return NULL;
    }
    struct w64_rsrc_key kt, kn;
    key_of(type, wide, &kt);
    key_of(name, wide, &kn);
    uint32_t t = lookup(r, 0, &kt);
    if (!(t & 0x80000000u)) {
        set_error(ERROR_RESOURCE_TYPE_NOT_FOUND);
        return NULL;
    }
    uint32_t nm = lookup(r, t & 0x7fffffffu, &kn);
    if (!(nm & 0x80000000u)) {
        set_error(ERROR_RESOURCE_NAME_NOT_FOUND);
        return NULL;
    }
    uint32_t l = pick_lang(r, nm & 0x7fffffffu, lang);
    if (!l || (l & 0x80000000u) || l > r->size || r->size - l < 16) {
        set_error(ERROR_RESOURCE_LANG_NOT_FOUND);
        return NULL;
    }
    return r->root + l;
}

int w64_rsrc_enum(const struct w64_rsrc *r, int level, const void *type, const void *name, int wide, DWORD flags,
                  WORD lang, w64_rsrc_visit visit, void *ctx)
{
    if (!flags) flags = W64_RESOURCE_ENUM_LN | W64_RESOURCE_ENUM_MUI;
    if (!(flags & W64_RESOURCE_ENUM_LN)) {      /* only the MUI files, which Ditto has none of */
        set_error(ERROR_MUI_FILE_NOT_FOUND);
        return 0;
    }
    if (!r->root) {
        set_error(ERROR_RESOURCE_DATA_NOT_FOUND);
        return 0;
    }
    uint32_t dir = 0;
    if (level >= 1) {
        struct w64_rsrc_key k;
        key_of(type, wide, &k);
        uint32_t t = lookup(r, 0, &k);
        if (!(t & 0x80000000u)) {
            set_error(ERROR_RESOURCE_TYPE_NOT_FOUND);
            return 0;
        }
        dir = t & 0x7fffffffu;
    }
    if (level >= 2) {
        struct w64_rsrc_key k;
        key_of(name, wide, &k);
        uint32_t nm = lookup(r, dir, &k);
        if (!(nm & 0x80000000u)) {
            set_error(ERROR_RESOURCE_NAME_NOT_FOUND);
            return 0;
        }
        dir = nm & 0x7fffffffu;
    }
    uint32_t n;
    if (!entries(r, dir, &n)) {
        set_error(ERROR_RESOURCE_DATA_NOT_FOUND);
        return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t *e = (const uint32_t *)(r->root + dir + 16 + 8 * i);
        uint32_t key = e[0];
        int ok;
        if (level == 2) {
            if (key & 0x80000000u) continue;            /* a language is a number */
            if (lang && key != lang) continue;
            ok = visit(ctx, NULL, key, (WORD)key);
        } else if (key & 0x80000000u) {
            const uint16_t *s = name_at(r, key & 0x7fffffffu);
            if (!s) continue;
            WCHAR *w = malloc(2u * s[0] + 2);
            if (!w) {
                set_error(ERROR_NOT_ENOUGH_MEMORY);
                return 0;
            }
            memcpy(w, s + 1, 2u * s[0]);
            w[s[0]] = 0;
            ok = visit(ctx, w, 0, 0);
            free(w);
        } else {
            ok = visit(ctx, NULL, key & 0xffff, 0);
        }
        if (!ok) {
            set_error(ERROR_RESOURCE_ENUM_USER_STOP);
            return 0;
        }
    }
    return 1;
}

/* ---- the 64-bit functions ---- */

/* A module's resources: NULL is the program; any other value must be the
 * base of a loaded module (a DLL's stand-in for a system DLL has none). */
static int module_rsrc(HMODULE m, struct w64_rsrc *r)
{
    const uint8_t *base = m ? (const uint8_t *)((uintptr_t)m & ~(uintptr_t)3) : w64_image.base;
    struct pe_image *im = w64_module_at(base);
    if (!im || im->base != base || !w64_rsrc_at(base, im->size, r)) {
        r->root = NULL;
        r->size = 0;
        return 0;
    }
    return 1;
}

WINAPI HANDLE k32_FindResourceExW(HMODULE m, const WCHAR *type, const WCHAR *name, WORD lang)
{
    struct w64_rsrc r;
    module_rsrc(m, &r);
    return (HANDLE)w64_rsrc_find(&r, type, name, lang, 1);
}

WINAPI HANDLE k32_FindResourceExA(HMODULE m, const char *type, const char *name, WORD lang)
{
    struct w64_rsrc r;
    module_rsrc(m, &r);
    return (HANDLE)w64_rsrc_find(&r, type, name, lang, 0);
}

WINAPI HANDLE k32_FindResourceW(HMODULE m, const WCHAR *name, const WCHAR *type)
{
    return k32_FindResourceExW(m, type, name, 0);
}

WINAPI HANDLE k32_FindResourceA(HMODULE m, const char *name, const char *type)
{
    return k32_FindResourceExA(m, type, name, 0);
}

/* the data of a resource: its module is the one the entry lies in */
WINAPI HANDLE k32_LoadResource(HMODULE m, HANDLE res)
{
    if (!res) {
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    struct pe_image *im = w64_module_at(res);
    const uint8_t *base = im ? im->base : m ? (const uint8_t *)m : w64_image.base;
    uint32_t rva = ((const uint32_t *)res)[0];
    return (HANDLE)(base + rva);
}

WINAPI void *k32_LockResource(HANDLE h) { return h; }
WINAPI BOOL k32_FreeResource(HANDLE h) { return FALSE; }

WINAPI DWORD k32_SizeofResource(HMODULE m, HANDLE res)
{
    if (!res) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return ((const uint32_t *)res)[1];
}

/* The enumerations: one visitor for every kind of callback.  A string
 * goes to an A callback in the ANSI code page (UTF-8 here). */
struct enum64 {
    HMODULE m;
    const void *type, *name;
    void *fn;
    LONG_PTR lp;
    int level, wide;
};

typedef BOOL(WINAPI *type_proc)(HMODULE, void *, LONG_PTR);
typedef BOOL(WINAPI *name_proc)(HMODULE, const void *, void *, LONG_PTR);
typedef BOOL(WINAPI *lang_proc)(HMODULE, const void *, const void *, WORD, LONG_PTR);

static int visit64(void *ctx, const WCHAR *s, uint32_t id, WORD lang)
{
    const struct enum64 *e = ctx;
    void *key = (void *)(uintptr_t)id;
    char *a = NULL;
    if (s) key = (void *)s;
    if (s && !e->wide) key = a = w2u(s, -1);
    BOOL go;
    if (e->level == 0) go = ((type_proc)e->fn)(e->m, key, e->lp);
    else if (e->level == 1) go = ((name_proc)e->fn)(e->m, e->type, key, e->lp);
    else go = ((lang_proc)e->fn)(e->m, e->type, e->name, lang, e->lp);
    free(a);
    return go != 0;
}

static BOOL enum64(int level, int wide, HMODULE m, const void *type, const void *name, void *fn, LONG_PTR lp,
                   DWORD flags, WORD lang)
{
    if (!fn) {
        set_error(ERROR_NOACCESS);
        return FALSE;
    }
    struct w64_rsrc r;
    module_rsrc(m, &r);
    struct enum64 e = { m, type, name, fn, lp, level, wide };
    return w64_rsrc_enum(&r, level, type, name, wide, flags, lang, visit64, &e) ? TRUE : FALSE;
}

WINAPI BOOL k32_EnumResourceTypesW(HMODULE m, void *fn, LONG_PTR lp) { return enum64(0, 1, m, NULL, NULL, fn, lp, 0, 0); }
WINAPI BOOL k32_EnumResourceTypesA(HMODULE m, void *fn, LONG_PTR lp) { return enum64(0, 0, m, NULL, NULL, fn, lp, 0, 0); }

WINAPI BOOL k32_EnumResourceTypesExW(HMODULE m, void *fn, LONG_PTR lp, DWORD flags, WORD lang)
{
    return enum64(0, 1, m, NULL, NULL, fn, lp, flags, lang);
}

WINAPI BOOL k32_EnumResourceTypesExA(HMODULE m, void *fn, LONG_PTR lp, DWORD flags, WORD lang)
{
    return enum64(0, 0, m, NULL, NULL, fn, lp, flags, lang);
}

WINAPI BOOL k32_EnumResourceNamesW(HMODULE m, const WCHAR *type, void *fn, LONG_PTR lp)
{
    return enum64(1, 1, m, type, NULL, fn, lp, 0, 0);
}

WINAPI BOOL k32_EnumResourceNamesA(HMODULE m, const char *type, void *fn, LONG_PTR lp)
{
    return enum64(1, 0, m, type, NULL, fn, lp, 0, 0);
}

WINAPI BOOL k32_EnumResourceNamesExW(HMODULE m, const WCHAR *type, void *fn, LONG_PTR lp, DWORD flags, WORD lang)
{
    return enum64(1, 1, m, type, NULL, fn, lp, flags, lang);
}

WINAPI BOOL k32_EnumResourceNamesExA(HMODULE m, const char *type, void *fn, LONG_PTR lp, DWORD flags, WORD lang)
{
    return enum64(1, 0, m, type, NULL, fn, lp, flags, lang);
}

WINAPI BOOL k32_EnumResourceLanguagesW(HMODULE m, const WCHAR *type, const WCHAR *name, void *fn, LONG_PTR lp)
{
    return enum64(2, 1, m, type, name, fn, lp, 0, 0);
}

WINAPI BOOL k32_EnumResourceLanguagesA(HMODULE m, const char *type, const char *name, void *fn, LONG_PTR lp)
{
    return enum64(2, 0, m, type, name, fn, lp, 0, 0);
}

WINAPI BOOL k32_EnumResourceLanguagesExW(HMODULE m, const WCHAR *type, const WCHAR *name, void *fn, LONG_PTR lp,
                                         DWORD flags, WORD lang)
{
    return enum64(2, 1, m, type, name, fn, lp, flags, lang);
}

WINAPI BOOL k32_EnumResourceLanguagesExA(HMODULE m, const char *type, const char *name, void *fn, LONG_PTR lp,
                                         DWORD flags, WORD lang)
{
    return enum64(2, 0, m, type, name, fn, lp, flags, lang);
}

/* LoadString: strings come in blocks of sixteen (RT_STRING, block id/16+1),
 * each a count and that many UTF-16 units.  cap 0 gives a pointer to the
 * string itself (read-only, not NUL-terminated) and returns its length. */
WINAPI int user32_LoadStringW(HMODULE m, UINT id, WCHAR *buf, int cap)
{
    struct w64_rsrc r;
    module_rsrc(m, &r);
    const uint32_t *e = w64_rsrc_find(&r, (const void *)(uintptr_t)6, (const void *)(uintptr_t)((id >> 4) + 1), 0, 1);
    if (!buf) {
        set_error(ERROR_NOACCESS);
        return 0;
    }
    const uint16_t *p = NULL, *end = NULL;
    if (e) {
        p = (const uint16_t *)k32_LoadResource(m, (HANDLE)e);
        end = p + e[1] / 2;
        for (UINT i = 0; i < (id & 15) && p < end; i++) p += 1 + *p;
    }
    if (!p || p >= end || !*p || p + 1 + *p > end) {
        if (cap > 0) buf[0] = 0;
        if (e) set_error(ERROR_RESOURCE_NAME_NOT_FOUND);
        return 0;
    }
    int len = *p;
    if (cap == 0) {
        *(const WCHAR **)buf = p + 1;
        return len;
    }
    if (len > cap - 1) len = cap - 1;
    memcpy(buf, p + 1, 2u * (unsigned)len);
    buf[len] = 0;
    return len;
}

WINAPI int user32_LoadStringA(HMODULE m, UINT id, char *buf, int cap)
{
    WCHAR *w;
    int n = user32_LoadStringW(m, id, (WCHAR *)&w, 0);
    if (!buf || cap <= 0) return 0;
    buf[0] = 0;
    if (n <= 0) return 0;
    char *u = w2u(w, n);
    if (!u) return 0;
    size_t l = strlen(u);
    if (l > (size_t)cap - 1) l = (size_t)cap - 1;
    memcpy(buf, u, l);
    buf[l] = 0;
    free(u);
    return (int)l;
}
