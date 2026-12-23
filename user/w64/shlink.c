/*
 * shlink.c: shortcuts (.lnk files) and the shell's ShellLink object.
 *
 * Installers make shortcuts with CoCreateInstance(CLSID_ShellLink): an
 * IShellLinkW (or A) to fill in, and its IPersistFile to save.  The file
 * written is a real Shell Link (MS-SHLLINK): the header, a LinkInfo with
 * the target's path (no item list: Ditto has no shell namespace), and the
 * description, working folder, arguments and icon as strings.  Load reads
 * such files back.  The object for 64-bit programs is here; pe32.c gives
 * 32-bit programs one of their own over the same struct shlink.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "w64.h"
#include "shlink.h"

const uint8_t shlink_clsid[16] = { 0x01, 0x14, 0x02, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
const uint8_t shlink_iid_w[16] = { 0xf9, 0x14, 0x02, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
const uint8_t shlink_iid_a[16] = { 0xee, 0x14, 0x02, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
const uint8_t shlink_iid_file[16] = { 0x0b, 0x01, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
const uint8_t shlink_iid_persist[16] = { 0x0c, 0x01, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
const uint8_t shlink_iid_unknown[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };

#define LF_HAS_IDLIST 0x1
#define LF_HAS_LINKINFO 0x2
#define LF_HAS_NAME 0x4
#define LF_HAS_RELPATH 0x8
#define LF_HAS_WORKDIR 0x10
#define LF_HAS_ARGS 0x20
#define LF_HAS_ICON 0x40
#define LF_UNICODE 0x80

static size_t wl(const WCHAR *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

void shlink_set(struct shlink *l, int field, const WCHAR *v)
{
    WCHAR *f = l->text[field];
    size_t n = v ? wl(v) : 0;
    if (n >= SHLINK_MAX) n = SHLINK_MAX - 1;
    if (n) memcpy(f, v, n * sizeof *f);
    f[n] = 0;
}

void shlink_set_a(struct shlink *l, int field, const char *v)
{
    WCHAR *w = v ? u2w(v, -1, NULL) : NULL;
    shlink_set(l, field, w);
    free(w);
}

/* field into buf (cap characters, cut short with its NUL) */
void shlink_get(const struct shlink *l, int field, WCHAR *buf, int cap)
{
    if (!buf || cap <= 0) return;
    size_t n = wl(l->text[field]);
    if (n >= (size_t)cap) n = (size_t)cap - 1;
    memcpy(buf, l->text[field], n * sizeof *buf);
    buf[n] = 0;
}

void shlink_get_a(const struct shlink *l, int field, char *buf, int cap)
{
    if (!buf || cap <= 0) return;
    char *u = w2u(l->text[field], -1);
    snprintf(buf, (size_t)cap, "%s", u ? u : "");
    free(u);
}

static void put(uint8_t **p, const void *v, size_t n)
{
    memcpy(*p, v, n);
    *p += n;
}

static void put32(uint8_t **p, uint32_t v) { put(p, &v, 4); }
static void put16(uint8_t **p, uint16_t v) { put(p, &v, 2); }

static void put_string(uint8_t **p, const WCHAR *s)
{
    size_t n = wl(s);
    put16(p, (uint16_t)n);
    put(p, s, n * sizeof *s);
}

/* make the folders above a file, as a shortcut's folder may not be there yet */
static void make_parents(const char *u)
{
    char *t = strdup(u);
    if (!t) return;
    for (char *c = t + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(t, 0755);
            *c = '/';
        }
    free(t);
}

LONG shlink_save(const struct shlink *l, const WCHAR *file)
{
    if (!file || !*file) return (LONG)0x80070057;      /* E_INVALIDARG */
    char *path = w2u(l->text[SHLINK_PATH], -1);
    size_t plen = path ? strlen(path) : 0;
    size_t cap = 76 + 0x24 + 0x11 + 2 * (plen + 1) + 4 + 4 * 6 * SHLINK_MAX + 16;
    uint8_t *buf = calloc(1, cap), *p = buf;
    if (!buf) {
        free(path);
        return (LONG)0x8007000E;                        /* E_OUTOFMEMORY */
    }
    uint32_t flags = LF_UNICODE | (plen ? LF_HAS_LINKINFO : 0);
    static const uint32_t bits[] = { 0, LF_HAS_NAME, LF_HAS_WORKDIR, LF_HAS_ARGS, LF_HAS_ICON, LF_HAS_RELPATH };
    for (int f = 1; f < SHLINK_FIELDS; f++)
        if (l->text[f][0]) flags |= bits[f];
    put32(&p, 0x4c);
    put(&p, shlink_clsid, 16);
    put32(&p, flags);
    put32(&p, 0x20);                                    /* FILE_ATTRIBUTE_ARCHIVE */
    p += 24;                                            /* the target's times: not known */
    put32(&p, 0);
    put32(&p, (uint32_t)l->icon_index);
    put32(&p, (uint32_t)(l->show ? l->show : 1));       /* SW_SHOWNORMAL */
    put16(&p, l->hotkey);
    p += 10;
    if (plen) {
        /* LinkInfo: VolumeIDAndLocalBasePath, with the Unicode path too */
        uint32_t wlen = (uint32_t)wl(l->text[SHLINK_PATH]);
        uint32_t vol = 0x24, base = vol + 0x11, suffix = base + (uint32_t)plen + 1, wbase = suffix + 1,
                 wsuffix = wbase + 2 * (wlen + 1), size = wsuffix + 2;
        put32(&p, size);
        put32(&p, 0x24);
        put32(&p, 1);
        put32(&p, vol);
        put32(&p, base);
        put32(&p, 0);
        put32(&p, suffix);
        put32(&p, wbase);
        put32(&p, wsuffix);
        put32(&p, 0x11);                                /* VolumeID */
        put32(&p, 3);                                   /* DRIVE_FIXED */
        put32(&p, 0x44697474);                          /* "Ditt" */
        put32(&p, 0x10);
        *p++ = 0;                                       /* no label */
        put(&p, path, plen + 1);
        *p++ = 0;                                       /* CommonPathSuffix */
        put(&p, l->text[SHLINK_PATH], 2 * (wlen + 1));
        put16(&p, 0);
    }
    /* the strings, in the order the format gives */
    if (flags & LF_HAS_NAME) put_string(&p, l->text[SHLINK_DESC]);
    if (flags & LF_HAS_RELPATH) put_string(&p, l->text[SHLINK_RELPATH]);
    if (flags & LF_HAS_WORKDIR) put_string(&p, l->text[SHLINK_DIR]);
    if (flags & LF_HAS_ARGS) put_string(&p, l->text[SHLINK_ARGS]);
    if (flags & LF_HAS_ICON) put_string(&p, l->text[SHLINK_ICON]);
    put32(&p, 0);                                       /* the end of ExtraData */
    free(path);
    char *u = wwin_to_unix(file);
    LONG r = (LONG)0x80004005;                          /* E_FAIL */
    if (u) {
        make_parents(u);
        FILE *f = fopen(u, "wbe");
        if (f) {
            if (fwrite(buf, 1, (size_t)(p - buf), f) == (size_t)(p - buf)) r = 0;
            if (fclose(f)) r = (LONG)0x80004005;
        } else r = (LONG)0x80070003;                    /* the path was not found */
        free(u);
    }
    free(buf);
    return r;
}

static int get32(const uint8_t *b, size_t n, size_t at, uint32_t *v)
{
    if (at > n || n - at < 4) return 0;
    memcpy(v, b + at, 4);
    return 1;
}

LONG shlink_load(struct shlink *l, const WCHAR *file)
{
    char *u = file ? wwin_to_unix(file) : NULL;
    FILE *f = u ? fopen(u, "rbe") : NULL;
    free(u);
    if (!f) return (LONG)0x80070002;                    /* the file was not found */
    uint8_t *b = malloc(1 << 20);
    size_t n = b ? fread(b, 1, 1 << 20, f) : 0;
    fclose(f);
    uint32_t hs = 0, flags = 0, v;
    if (!b || !get32(b, n, 0, &hs) || hs != 0x4c || n < 76 || memcmp(b + 4, shlink_clsid, 16)) {
        free(b);
        return (LONG)0x80004005;
    }
    memset(l, 0, sizeof *l);
    memcpy(&flags, b + 20, 4);
    memcpy(&v, b + 56, 4);
    l->icon_index = (int)v;
    memcpy(&v, b + 60, 4);
    l->show = (int)v;
    memcpy(&l->hotkey, b + 64, 2);
    size_t at = 76;
    if (flags & LF_HAS_IDLIST) {
        uint16_t idl = 0;
        if (at + 2 <= n) memcpy(&idl, b + at, 2);
        at += 2 + idl;
    }
    if (flags & LF_HAS_LINKINFO) {
        uint32_t size = 0, hsize = 0, lflags = 0, base = 0, wbase = 0;
        if (get32(b, n, at, &size) && get32(b, n, at + 4, &hsize) && get32(b, n, at + 8, &lflags) && (lflags & 1) &&
            size <= n - at) {
            if (hsize >= 0x24 && get32(b, n, at + 28, &wbase) && wbase && wbase < size) {
                const uint8_t *w = b + at + wbase;
                size_t k = 0;
                while (wbase + 2 * k + 1 < size && (w[2 * k] || w[2 * k + 1]) && k < SHLINK_MAX - 1) k++;
                memcpy(l->text[SHLINK_PATH], w, 2 * k);
                l->text[SHLINK_PATH][k] = 0;
            } else if (get32(b, n, at + 16, &base) && base < size) {
                char t[SHLINK_MAX];
                snprintf(t, sizeof t, "%.*s", (int)(size - base), (const char *)b + at + base);
                shlink_set_a(l, SHLINK_PATH, t);
            }
        }
        at += size;
    }
    static const struct { uint32_t bit; int field; } order[] = {
        { LF_HAS_NAME, SHLINK_DESC }, { LF_HAS_RELPATH, SHLINK_RELPATH }, { LF_HAS_WORKDIR, SHLINK_DIR },
        { LF_HAS_ARGS, SHLINK_ARGS }, { LF_HAS_ICON, SHLINK_ICON } };
    for (size_t i = 0; i < sizeof order / sizeof *order; i++) {
        if (!(flags & order[i].bit)) continue;
        uint16_t count = 0;
        if (at + 2 > n) break;
        memcpy(&count, b + at, 2);
        at += 2;
        size_t bytes = (flags & LF_UNICODE) ? 2u * count : count;
        if (at + bytes > n) break;
        if (flags & LF_UNICODE) {
            size_t k = count < SHLINK_MAX ? count : SHLINK_MAX - 1;
            memcpy(l->text[order[i].field], b + at, 2 * k);
            l->text[order[i].field][k] = 0;
        } else {
            char t[SHLINK_MAX];
            snprintf(t, sizeof t, "%.*s", (int)count, (const char *)b + at);
            shlink_set_a(l, order[i].field, t);
        }
        at += bytes;
    }
    free(b);
    return 0;
}

/* ---- the object for 64-bit programs: IShellLinkW, IPersistFile, IShellLinkA ---- */

struct link64 {
    const void *const *vt_w, *const *vt_file, *const *vt_a;
    LONG refs;
    struct shlink s;
};

#define FROM_W(t) ((struct link64 *)(t))
#define FROM_FILE(t) ((struct link64 *)((char *)(t) - sizeof(void *)))
#define FROM_A(t) ((struct link64 *)((char *)(t) - 2 * sizeof(void *)))

static LONG query(struct link64 *o, const uint8_t *iid, void **out)
{
    if (!out) return (LONG)0x80004003;                  /* E_POINTER */
    if (!memcmp(iid, shlink_iid_unknown, 16) || !memcmp(iid, shlink_iid_w, 16)) *out = &o->vt_w;
    else if (!memcmp(iid, shlink_iid_file, 16) || !memcmp(iid, shlink_iid_persist, 16)) *out = &o->vt_file;
    else if (!memcmp(iid, shlink_iid_a, 16)) *out = &o->vt_a;
    else {
        *out = NULL;
        return (LONG)0x80004002;                        /* E_NOINTERFACE */
    }
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static ULONG addref(struct link64 *o) { return (ULONG)__atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST); }

static ULONG release(struct link64 *o)
{
    LONG r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (!r) free(o);
    return (ULONG)r;
}

#define E_NOTIMPL_ ((LONG)0x80004001)

/* the target's find data: its name and attributes as the file is now */
void shlink_find_data(const struct shlink *l, void *fd)
{
    if (!fd) return;
    memset(fd, 0, 592);                                 /* WIN32_FIND_DATAW */
    WINAPI DWORD k32_GetFileAttributesW(const WCHAR *name);
    DWORD a = k32_GetFileAttributesW(l->text[SHLINK_PATH]);
    uint32_t attrs = a == 0xffffffffu ? 0 : a;
    memcpy(fd, &attrs, 4);
    const WCHAR *b = l->text[SHLINK_PATH];
    for (const WCHAR *c = b; *c; c++)
        if (*c == '\\' || *c == '/') b = c + 1;
    size_t n = wl(b);
    if (n > 259) n = 259;
    memcpy((uint8_t *)fd + 44, b, 2 * n);
}

static WINAPI LONG w_qi(void *t, const uint8_t *iid, void **out) { return query(FROM_W(t), iid, out); }
static WINAPI ULONG w_addref(void *t) { return addref(FROM_W(t)); }
static WINAPI ULONG w_release(void *t) { return release(FROM_W(t)); }
static WINAPI LONG w_getpath(void *t, WCHAR *buf, int cap, void *fd, DWORD flags)
{
    shlink_get(&FROM_W(t)->s, SHLINK_PATH, buf, cap);
    shlink_find_data(&FROM_W(t)->s, fd);
    return FROM_W(t)->s.text[SHLINK_PATH][0] ? 0 : 1;   /* S_FALSE: no path */
}
static WINAPI LONG w_getidlist(void *t, void **out) { if (out) *out = NULL; return E_NOTIMPL_; }
static WINAPI LONG w_setidlist(void *t, const void *pidl) { return E_NOTIMPL_; }
static WINAPI LONG w_getdesc(void *t, WCHAR *buf, int cap) { shlink_get(&FROM_W(t)->s, SHLINK_DESC, buf, cap); return 0; }
static WINAPI LONG w_setdesc(void *t, const WCHAR *v) { shlink_set(&FROM_W(t)->s, SHLINK_DESC, v); return 0; }
static WINAPI LONG w_getdir(void *t, WCHAR *buf, int cap) { shlink_get(&FROM_W(t)->s, SHLINK_DIR, buf, cap); return 0; }
static WINAPI LONG w_setdir(void *t, const WCHAR *v) { shlink_set(&FROM_W(t)->s, SHLINK_DIR, v); return 0; }
static WINAPI LONG w_getargs(void *t, WCHAR *buf, int cap) { shlink_get(&FROM_W(t)->s, SHLINK_ARGS, buf, cap); return 0; }
static WINAPI LONG w_setargs(void *t, const WCHAR *v) { shlink_set(&FROM_W(t)->s, SHLINK_ARGS, v); return 0; }
static WINAPI LONG w_gethotkey(void *t, WORD *k) { if (k) *k = FROM_W(t)->s.hotkey; return 0; }
static WINAPI LONG w_sethotkey(void *t, WORD k) { FROM_W(t)->s.hotkey = k; return 0; }
static WINAPI LONG w_getshow(void *t, int *s) { if (s) *s = FROM_W(t)->s.show ? FROM_W(t)->s.show : 1; return 0; }
static WINAPI LONG w_setshow(void *t, int s) { FROM_W(t)->s.show = s; return 0; }
static WINAPI LONG w_geticon(void *t, WCHAR *buf, int cap, int *i)
{
    shlink_get(&FROM_W(t)->s, SHLINK_ICON, buf, cap);
    if (i) *i = FROM_W(t)->s.icon_index;
    return 0;
}
static WINAPI LONG w_seticon(void *t, const WCHAR *v, int i)
{
    shlink_set(&FROM_W(t)->s, SHLINK_ICON, v);
    FROM_W(t)->s.icon_index = i;
    return 0;
}
static WINAPI LONG w_setrel(void *t, const WCHAR *v, DWORD r) { shlink_set(&FROM_W(t)->s, SHLINK_RELPATH, v); return 0; }
static WINAPI LONG w_resolve(void *t, HANDLE hwnd, DWORD flags) { return 0; }
static WINAPI LONG w_setpath(void *t, const WCHAR *v) { shlink_set(&FROM_W(t)->s, SHLINK_PATH, v); return 0; }

static const void *const vt_w[] = {
    (void *)w_qi, (void *)w_addref, (void *)w_release, (void *)w_getpath, (void *)w_getidlist, (void *)w_setidlist,
    (void *)w_getdesc, (void *)w_setdesc, (void *)w_getdir, (void *)w_setdir, (void *)w_getargs, (void *)w_setargs,
    (void *)w_gethotkey, (void *)w_sethotkey, (void *)w_getshow, (void *)w_setshow, (void *)w_geticon,
    (void *)w_seticon, (void *)w_setrel, (void *)w_resolve, (void *)w_setpath,
};

static WINAPI LONG f_qi(void *t, const uint8_t *iid, void **out) { return query(FROM_FILE(t), iid, out); }
static WINAPI ULONG f_addref(void *t) { return addref(FROM_FILE(t)); }
static WINAPI ULONG f_release(void *t) { return release(FROM_FILE(t)); }
static WINAPI LONG f_classid(void *t, uint8_t *id) { if (id) memcpy(id, shlink_clsid, 16); return 0; }
static WINAPI LONG f_isdirty(void *t) { return 0; }
static WINAPI LONG f_load(void *t, const WCHAR *file, DWORD mode) { return shlink_load(&FROM_FILE(t)->s, file); }
static WINAPI LONG f_save(void *t, const WCHAR *file, BOOL remember) { return shlink_save(&FROM_FILE(t)->s, file); }
static WINAPI LONG f_savecompleted(void *t, const WCHAR *file) { return 0; }
static WINAPI LONG f_getcurfile(void *t, WCHAR **out) { if (out) *out = NULL; return E_NOTIMPL_; }

static const void *const vt_file[] = {
    (void *)f_qi, (void *)f_addref, (void *)f_release, (void *)f_classid, (void *)f_isdirty, (void *)f_load,
    (void *)f_save, (void *)f_savecompleted, (void *)f_getcurfile,
};

static WINAPI LONG a_qi(void *t, const uint8_t *iid, void **out) { return query(FROM_A(t), iid, out); }
static WINAPI ULONG a_addref(void *t) { return addref(FROM_A(t)); }
static WINAPI ULONG a_release(void *t) { return release(FROM_A(t)); }
static WINAPI LONG a_getpath(void *t, char *buf, int cap, void *fd, DWORD flags)
{
    shlink_get_a(&FROM_A(t)->s, SHLINK_PATH, buf, cap);
    if (fd) memset(fd, 0, 320);                         /* WIN32_FIND_DATAA */
    return FROM_A(t)->s.text[SHLINK_PATH][0] ? 0 : 1;
}
static WINAPI LONG a_getdesc(void *t, char *buf, int cap) { shlink_get_a(&FROM_A(t)->s, SHLINK_DESC, buf, cap); return 0; }
static WINAPI LONG a_setdesc(void *t, const char *v) { shlink_set_a(&FROM_A(t)->s, SHLINK_DESC, v); return 0; }
static WINAPI LONG a_getdir(void *t, char *buf, int cap) { shlink_get_a(&FROM_A(t)->s, SHLINK_DIR, buf, cap); return 0; }
static WINAPI LONG a_setdir(void *t, const char *v) { shlink_set_a(&FROM_A(t)->s, SHLINK_DIR, v); return 0; }
static WINAPI LONG a_getargs(void *t, char *buf, int cap) { shlink_get_a(&FROM_A(t)->s, SHLINK_ARGS, buf, cap); return 0; }
static WINAPI LONG a_setargs(void *t, const char *v) { shlink_set_a(&FROM_A(t)->s, SHLINK_ARGS, v); return 0; }
static WINAPI LONG a_gethotkey(void *t, WORD *k) { return w_gethotkey(FROM_A(t), k); }
static WINAPI LONG a_sethotkey(void *t, WORD k) { return w_sethotkey(FROM_A(t), k); }
static WINAPI LONG a_getshow(void *t, int *s) { return w_getshow(FROM_A(t), s); }
static WINAPI LONG a_setshow(void *t, int s) { return w_setshow(FROM_A(t), s); }
static WINAPI LONG a_geticon(void *t, char *buf, int cap, int *i)
{
    shlink_get_a(&FROM_A(t)->s, SHLINK_ICON, buf, cap);
    if (i) *i = FROM_A(t)->s.icon_index;
    return 0;
}
static WINAPI LONG a_seticon(void *t, const char *v, int i)
{
    shlink_set_a(&FROM_A(t)->s, SHLINK_ICON, v);
    FROM_A(t)->s.icon_index = i;
    return 0;
}
static WINAPI LONG a_setrel(void *t, const char *v, DWORD r) { shlink_set_a(&FROM_A(t)->s, SHLINK_RELPATH, v); return 0; }
static WINAPI LONG a_setpath(void *t, const char *v) { shlink_set_a(&FROM_A(t)->s, SHLINK_PATH, v); return 0; }

static const void *const vt_a[] = {
    (void *)a_qi, (void *)a_addref, (void *)a_release, (void *)a_getpath, (void *)w_getidlist, (void *)w_setidlist,
    (void *)a_getdesc, (void *)a_setdesc, (void *)a_getdir, (void *)a_setdir, (void *)a_getargs, (void *)a_setargs,
    (void *)a_gethotkey, (void *)a_sethotkey, (void *)a_getshow, (void *)a_setshow, (void *)a_geticon,
    (void *)a_seticon, (void *)a_setrel, (void *)w_resolve, (void *)a_setpath,
};

/* CoCreateInstance's answer for CLSID_ShellLink */
LONG shlink_create64(const void *iid, void **out)
{
    struct link64 *o = calloc(1, sizeof *o);
    if (!o) return (LONG)0x8007000E;
    o->vt_w = vt_w;
    o->vt_file = vt_file;
    o->vt_a = vt_a;
    LONG r = query(o, iid, out);
    if (r) free(o);
    return r;
}
