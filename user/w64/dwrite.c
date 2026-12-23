/*
 * dwrite.c: DirectWrite (dwrite.dll), Windows' font and text API, as
 * far as a program that lays out its own text needs it: the system font
 * collection, custom collections of the program's own fonts, fonts and
 * their faces (names, metrics, the character map, glyph metrics, the
 * font's tables), glyph outlines, and glyphs drawn as alpha textures.
 *
 * The system font collection is the OpenType and TrueType files in
 * C:\Windows\Fonts and in Ditto's own font folders (/usr/share/fonts and
 * /usr/local/share/fonts, searched down), grouped into families by
 * their names as DirectWrite groups them (the typographic family name,
 * else the family name).  The fonts are read with sfnt.c.
 *
 * Text layout (IDWriteTextLayout), text analysis and font fallback
 * aren't here yet: CreateTextFormat, CreateTextLayout and
 * CreateTextAnalyzer say E_NOTIMPL, as do the other methods that have no
 * implementation (WINRUN_VERBOSE=1 names each one that is called).
 * ClearType textures are grey-scale anti-aliasing in all three channels.
 *
 * Every object is a COM object: a pointer to its table of methods
 * first, then a reference count.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sfnt.h"
#include "w64.h"

typedef struct {
    LONG left, top, right, bottom;
} RECT;

typedef int32_t HRESULT;
#define S_OK 0
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_FAIL ((HRESULT)0x80004005)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define DWRITE_E_FILEFORMAT ((HRESULT)0x88985000)
#define DWRITE_E_NOFONT ((HRESULT)0x88985002)
#define DWRITE_E_FILENOTFOUND ((HRESULT)0x88985003)

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

static int same_guid(const struct guid *x, const struct guid *y)
{
    return !memcmp(x, y, sizeof *x);
}

static const struct guid IID_IUnknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const struct guid IID_IDWriteFactory = {0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
static const struct guid IID_IDWriteFontCollection = {0xa84cee02, 0x3eea, 0x4eee, {0xa8, 0x27, 0x87, 0xc1, 0xa0, 0x2a, 0x0f, 0xcc}};
static const struct guid IID_IDWriteFontList = {0x1a0d8438, 0x1d97, 0x4ec1, {0xae, 0xf9, 0xa2, 0xfb, 0x86, 0xed, 0x6a, 0xcb}};
static const struct guid IID_IDWriteFontFamily = {0xda20d8ef, 0x812a, 0x4c43, {0x98, 0x02, 0x62, 0xec, 0x4a, 0xbd, 0x7a, 0xdd}};
static const struct guid IID_IDWriteFont = {0xacd16696, 0x8c14, 0x4f5d, {0x87, 0x7e, 0xfe, 0x3f, 0xc1, 0xd3, 0x27, 0x37}};
static const struct guid IID_IDWriteFontFace = {0x5f49804d, 0x7024, 0x4d43, {0xbf, 0xa9, 0xd2, 0x59, 0x84, 0xf5, 0x38, 0x49}};
static const struct guid IID_IDWriteFontFile = {0x739d886a, 0xcef5, 0x47dc, {0x87, 0x69, 0x1a, 0x8b, 0x41, 0xbe, 0xbb, 0xb0}};
static const struct guid IID_IDWriteLocalizedStrings = {0x08256209, 0x099a, 0x4b34, {0xb8, 0x6d, 0xc2, 0x2b, 0x11, 0x0e, 0x77, 0x71}};
static const struct guid IID_IDWriteGdiInterop = {0x1edd9491, 0x9853, 0x4299, {0x89, 0x8f, 0x64, 0x32, 0x98, 0x3b, 0x6f, 0x3a}};
static const struct guid IID_IDWriteRenderingParams = {0x2f0da53a, 0x2add, 0x47cd, {0x82, 0xee, 0xd9, 0xec, 0x34, 0x68, 0x8e, 0x75}};
static const struct guid IID_IDWriteGlyphRunAnalysis = {0x7d97dbf7, 0xe085, 0x42d4, {0x81, 0xe3, 0x6a, 0x88, 0x3b, 0xde, 0xd1, 0x18}};
static const struct guid IID_IDWriteFontFileLoader = {0x727cad4e, 0xd6af, 0x4c9e, {0x8a, 0x08, 0xd6, 0x95, 0xb1, 0x1c, 0xaa, 0x49}};
static const struct guid IID_IDWriteLocalFontFileLoader = {0xb2d9f3ec, 0xc9fe, 0x4a11, {0xa2, 0xec, 0xd8, 0x62, 0x08, 0xf7, 0xc0, 0xa2}};
static const struct guid IID_IDWriteFontFileStream = {0x6d4865fe, 0x0ab8, 0x4d91, {0x8f, 0x62, 0x5d, 0xd6, 0xbe, 0x34, 0xa3, 0xe0}};

/* ---- the unimplemented methods ---- */

static void not_implemented(const char *what)
{
    if (getenv("WINRUN_VERBOSE")) dprintf(2, "winrun: dwrite: %s isn't implemented\n", what);
}

#define NOTIMPL(name)                                                                                              \
    static WINAPI HRESULT name(void *self)                                                                         \
    {                                                                                                              \
        not_implemented(#name);                                                                                    \
        return E_NOTIMPL;                                                                                          \
    }

/* ---- the objects' common part ---- */

struct obj {
    const void *const *vt;
    LONG refs;
    void (*destroy)(struct obj *);
    const struct guid *const *iids;     /* what QueryInterface gives this object as (and IUnknown) */
};

static WINAPI HRESULT o_QueryInterface(struct obj *o, const struct guid *iid, void **out)
{
    if (!out) return E_POINTER;
    int ok = same_guid(iid, &IID_IUnknown);
    for (int i = 0; !ok && o->iids && o->iids[i]; i++) ok = same_guid(iid, o->iids[i]);
    if (!ok) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    *out = o;
    return S_OK;
}

static WINAPI ULONG o_AddRef(struct obj *o)
{
    return (ULONG)__atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
}

static WINAPI ULONG o_Release(struct obj *o)
{
    LONG n = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (n == 0 && o->destroy) o->destroy(o);
    return (ULONG)n;
}

static void obj_init(struct obj *o, const void *const *vt, const struct guid *const *iids, void (*destroy)(struct obj *))
{
    o->vt = vt;
    o->refs = 1;
    o->iids = iids;
    o->destroy = destroy;
}

/* a method of another object, through its table */
typedef ULONG(WINAPI *addref_fn)(void *);
#define VT(p) (*(void *const **)(p))
static void com_addref(void *p)
{
    if (p) ((addref_fn)VT(p)[1])(p);
}
static void com_release(void *p)
{
    if (p) ((addref_fn)VT(p)[2])(p);
}

static void free_destroy(struct obj *o)
{
    free(o);
}

/* ---- font file data ---- */

/* the bytes of a font file, kept while a face or a file refers to them */
struct fdata {
    LONG refs;
    uint8_t *data;
    size_t size;
    int mapped;
    uint64_t mtime;             /* FILETIME */
};

static struct fdata *fdata_map(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < 12) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    struct fdata *d = calloc(1, sizeof *d);
    if (!d) {
        munmap(p, (size_t)st.st_size);
        return NULL;
    }
    d->refs = 1;
    d->data = p;
    d->size = (size_t)st.st_size;
    d->mapped = 1;
    d->mtime = unix_to_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    return d;
}

static void fdata_ref(struct fdata *d)
{
    __atomic_add_fetch(&d->refs, 1, __ATOMIC_SEQ_CST);
}

static void fdata_unref(struct fdata *d)
{
    if (!d || __atomic_sub_fetch(&d->refs, 1, __ATOMIC_SEQ_CST)) return;
    if (d->mapped) munmap(d->data, d->size);
    else free(d->data);
    free(d);
}

/* ---- localized strings ---- */

struct lstr {
    WCHAR locale[16];
    WCHAR *text;
};

struct strings {
    struct obj o;
    int n;
    struct lstr *s;
};

static const void *const strings_vt[];
static const struct guid *const strings_iids[] = {&IID_IDWriteLocalizedStrings, NULL};

static void strings_destroy(struct obj *o)
{
    struct strings *s = (struct strings *)o;
    for (int i = 0; i < s->n; i++) free(s->s[i].text);
    free(s->s);
    free(s);
}

static struct strings *strings_new(void)
{
    struct strings *s = calloc(1, sizeof *s);
    if (s) obj_init(&s->o, strings_vt, strings_iids, strings_destroy);
    return s;
}

static int wieq(const WCHAR *a, const WCHAR *b)
{
    for (; *a && *b; a++, b++)
        if (wupper(*a) != wupper(*b)) return 0;
    return *a == *b;
}

static void strings_add(struct strings *s, const char *locale, const WCHAR *text, int n)
{
    for (int i = 0; i < s->n; i++) {
        int same = 1;
        for (int k = 0; locale[k] || s->s[i].locale[k]; k++)
            if (wupper((WCHAR)(unsigned char)locale[k]) != wupper(s->s[i].locale[k])) {
                same = 0;
                break;
            }
        if (same) return;           /* the first name for a locale stays */
    }
    struct lstr *ns = realloc(s->s, sizeof *ns * (size_t)(s->n + 1));
    if (!ns) return;
    s->s = ns;
    struct lstr *e = &ns[s->n];
    memset(e, 0, sizeof *e);
    for (int k = 0; locale[k] && k < 15; k++) e->locale[k] = (unsigned char)locale[k];
    e->text = malloc(((size_t)n + 1) * sizeof(WCHAR));
    if (!e->text) return;
    memcpy(e->text, text, (size_t)n * sizeof(WCHAR));
    e->text[n] = 0;
    s->n++;
}

static struct strings *strings_copy(const struct strings *from)
{
    struct strings *s = strings_new();
    if (!s) return NULL;
    for (int i = 0; i < from->n; i++) {
        char loc[16];
        int k = 0;
        for (; from->s[i].locale[k] && k < 15; k++) loc[k] = (char)from->s[i].locale[k];
        loc[k] = 0;
        strings_add(s, loc, from->s[i].text, (int)wlen(from->s[i].text));
    }
    return s;
}

static WINAPI uint32_t s_GetCount(struct strings *s)
{
    return (uint32_t)s->n;
}

static WINAPI HRESULT s_FindLocaleName(struct strings *s, const WCHAR *loc, uint32_t *index, BOOL *exists)
{
    *index = 0xffffffffu;
    *exists = FALSE;
    for (int i = 0; loc && i < s->n; i++)
        if (wieq(s->s[i].locale, loc)) {
            *index = (uint32_t)i;
            *exists = TRUE;
            break;
        }
    return S_OK;
}

static WINAPI HRESULT s_GetLocaleNameLength(struct strings *s, uint32_t i, uint32_t *len)
{
    if ((int)i >= s->n) return E_INVALIDARG;
    *len = (uint32_t)wlen(s->s[i].locale);
    return S_OK;
}

static WINAPI HRESULT s_GetLocaleName(struct strings *s, uint32_t i, WCHAR *buf, uint32_t size)
{
    if ((int)i >= s->n) return E_INVALIDARG;
    size_t n = wlen(s->s[i].locale);
    if (size < n + 1) return E_INVALIDARG;
    memcpy(buf, s->s[i].locale, (n + 1) * sizeof(WCHAR));
    return S_OK;
}

static WINAPI HRESULT s_GetStringLength(struct strings *s, uint32_t i, uint32_t *len)
{
    if ((int)i >= s->n) return E_INVALIDARG;
    *len = (uint32_t)wlen(s->s[i].text);
    return S_OK;
}

static WINAPI HRESULT s_GetString(struct strings *s, uint32_t i, WCHAR *buf, uint32_t size)
{
    if ((int)i >= s->n) return E_INVALIDARG;
    size_t n = wlen(s->s[i].text);
    if (size < n + 1) return E_INVALIDARG;     /* E_NOT_SUFFICIENT_BUFFER would be HRESULT 0x8007007A */
    memcpy(buf, s->s[i].text, (n + 1) * sizeof(WCHAR));
    return S_OK;
}

static const void *const strings_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, s_GetCount, s_FindLocaleName, s_GetLocaleNameLength, s_GetLocaleName,
    s_GetStringLength, s_GetString,
};

/* the locale of a name record's language */
static const char *locale_of(int platform, int lang)
{
    if (platform == 1) return lang == 0 ? "en-us" : NULL;
    switch (lang) {
    case 0x0409: return "en-us";
    case 0x0809: return "en-gb";
    case 0x0412: return "ko-kr";
    case 0x0411: return "ja-jp";
    case 0x0804: return "zh-cn";
    case 0x0404: return "zh-tw";
    case 0x0c04: return "zh-hk";
    case 0x0407: return "de-de";
    case 0x040c: return "fr-fr";
    case 0x0410: return "it-it";
    case 0x0c0a: return "es-es";
    case 0x0419: return "ru-ru";
    case 0x0416: return "pt-br";
    case 0x0413: return "nl-nl";
    case 0x041d: return "sv-se";
    case 0x0415: return "pl-pl";
    }
    return NULL;
}

struct name_ctx {
    struct strings *s;
    int any;                    /* take a name in any language as en-us */
};

static void add_name(void *c, int platform, int lang, const uint16_t *text, int n)
{
    struct name_ctx *nc = c;
    const char *loc = locale_of(platform, lang);
    if (!loc && nc->any) loc = "en-us";
    if (loc && n > 0) strings_add(nc->s, loc, (const WCHAR *)text, n);
}

/* the names of a face for id (and fallback, when it has none) */
static struct strings *face_names(const struct sfnt *f, int id, int fallback)
{
    struct strings *s = strings_new();
    if (!s) return NULL;
    struct name_ctx c = {s, 0};
    sfnt_names(f, id, add_name, &c);
    if (!s->n && fallback) sfnt_names(f, fallback, add_name, &c);
    if (!s->n) {
        c.any = 1;
        sfnt_names(f, id, add_name, &c);
        if (!s->n && fallback) sfnt_names(f, fallback, add_name, &c);
    }
    return s;
}

/* ---- faces of the system's fonts ---- */

/* what DirectWrite says about one face before it is opened */
struct face_info {
    char *path;                 /* NULL for a face of a custom collection */
    struct fdata *data;         /* NULL until the file is read again */
    int index;
    int weight, stretch, style;
    struct strings *family, *face, *full, *postscript;
    struct sfnt_metrics m;
    int symbol;
    struct family *fam;
};

struct family {
    struct strings *names;
    struct face_info **faces;
    int n;
};

struct collection {
    struct obj o;
    struct family *fams;
    int n;
};

/* the face's file data, read again if the face was listed earlier */
static struct fdata *face_data(struct face_info *fi)
{
    if (!fi->data && fi->path) fi->data = fdata_map(fi->path);
    return fi->data;
}

static const WCHAR *first_name(const struct strings *s)
{
    if (!s || !s->n) return NULL;
    for (int i = 0; i < s->n; i++) {
        static const WCHAR en[] = {'e', 'n', '-', 'u', 's', 0};
        if (wieq(s->s[i].locale, en)) return s->s[i].text;
    }
    return s->s[0].text;
}

/* add one face to the collection's families */
static void collection_add(struct collection *c, struct face_info *fi)
{
    const WCHAR *name = first_name(fi->family);
    if (!name) return;
    struct family *fam = NULL;
    for (int i = 0; i < c->n && !fam; i++) {
        const WCHAR *n2 = first_name(c->fams[i].names);
        if (n2 && wieq(n2, name)) fam = &c->fams[i];
    }
    if (!fam) {
        struct family *nf = realloc(c->fams, sizeof *nf * (size_t)(c->n + 1));
        if (!nf) return;
        c->fams = nf;
        fam = &nf[c->n++];
        memset(fam, 0, sizeof *fam);
        fam->names = strings_copy(fi->family);
    }
    struct face_info **nfs = realloc(fam->faces, sizeof *nfs * (size_t)(fam->n + 1));
    if (!nfs) return;
    fam->faces = nfs;
    nfs[fam->n++] = fi;
}

/* a face of a file, for a collection; data: the file's bytes (kept) */
static struct face_info *face_info_new(const char *path, struct fdata *data, int index)
{
    struct sfnt f;
    if (sfnt_open(&f, data->data, data->size, index)) return NULL;
    struct face_info *fi = calloc(1, sizeof *fi);
    if (!fi) return NULL;
    fi->path = path ? strdup(path) : NULL;
    fi->index = index;
    fi->weight = sfnt_weight(&f);
    fi->stretch = sfnt_width(&f);
    fi->style = sfnt_slope(&f);
    fi->family = face_names(&f, 16, 1);
    fi->face = face_names(&f, 17, 2);
    fi->full = face_names(&f, 4, 0);
    fi->postscript = face_names(&f, 6, 0);
    fi->symbol = f.symbol;
    sfnt_metrics(&f, &fi->m);
    if (!fi->family || !fi->family->n) {
        free(fi->path);
        free(fi);
        return NULL;
    }
    return fi;
}

/* the font files under dir (down to depth) */
static void scan_dir(struct collection *c, const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) < 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 0) scan_dir(c, path, depth - 1);
            continue;
        }
        size_t l = strlen(e->d_name);
        if (l < 5) continue;
        const char *ext = e->d_name + l - 4;
        if (strcasecmp(ext, ".ttf") && strcasecmp(ext, ".otf") && strcasecmp(ext, ".ttc")) continue;
        struct fdata *data = fdata_map(path);
        if (!data) continue;
        int nf = sfnt_face_count(data->data, data->size);
        for (int i = 0; i < nf && i < 64; i++) {
            struct face_info *fi = face_info_new(path, data, i);
            if (fi) collection_add(c, fi);
        }
        fdata_unref(data);              /* read again when a face is opened */
    }
    closedir(d);
}

/* ---- the objects ---- */

struct font_file {
    struct obj o;
    void *key;                  /* the loader's key: a Windows path for the local loader */
    uint32_t key_size;
    void *loader;               /* IDWriteFontFileLoader */
    struct fdata *data;         /* read when first needed */
};

struct font_face {
    struct obj o;
    struct fdata *data;
    struct sfnt f;
    int index;
    int simulations;
    struct font_file *file;
    struct face_info *info;     /* NULL for a face made from files */
};

struct font {
    struct obj o;
    struct face_info *fi;
    struct collection *coll;    /* kept while the font is */
};

struct font_family {
    struct obj o;
    struct family *fam;
    struct collection *coll;
    struct face_info **list;    /* a matching-fonts list: its own order (NULL: the family's) */
    int nlist;
};

static const void *const collection_vt[], *const family_vt[], *const font_vt[], *const face_vt[], *const file_vt[];
static const struct guid *const collection_iids[] = {&IID_IDWriteFontCollection, NULL};
static const struct guid *const family_iids[] = {&IID_IDWriteFontFamily, &IID_IDWriteFontList, NULL};
static const struct guid *const list_iids[] = {&IID_IDWriteFontList, NULL};
static const struct guid *const font_iids[] = {&IID_IDWriteFont, NULL};
static const struct guid *const face_iids[] = {&IID_IDWriteFontFace, NULL};
static const struct guid *const file_iids[] = {&IID_IDWriteFontFile, NULL};

/* ---- the local font file loader ---- */

struct loader {
    struct obj o;
};

static const void *const loader_vt[];
static const struct guid *const loader_iids[] = {&IID_IDWriteFontFileLoader, &IID_IDWriteLocalFontFileLoader, NULL};
static struct loader local_loader = {{loader_vt, 1, NULL, loader_iids}};

struct stream {
    struct obj o;
    struct fdata *data;
};

static const void *const stream_vt[];
static const struct guid *const stream_iids[] = {&IID_IDWriteFontFileStream, NULL};

static void stream_destroy(struct obj *o)
{
    fdata_unref(((struct stream *)o)->data);
    free(o);
}

static WINAPI HRESULT st_ReadFileFragment(struct stream *s, const void **start, uint64_t off, uint64_t n, void **ctx)
{
    *ctx = NULL;
    if (off > s->data->size || n > s->data->size - off) {
        *start = NULL;
        return E_FAIL;
    }
    *start = s->data->data + off;
    return S_OK;
}

static WINAPI void st_ReleaseFileFragment(struct stream *s, void *ctx) {}

static WINAPI HRESULT st_GetFileSize(struct stream *s, uint64_t *n)
{
    *n = s->data->size;
    return S_OK;
}

static WINAPI HRESULT st_GetLastWriteTime(struct stream *s, uint64_t *t)
{
    *t = s->data->mtime;
    return S_OK;
}

static const void *const stream_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, st_ReadFileFragment, st_ReleaseFileFragment, st_GetFileSize,
    st_GetLastWriteTime,
};

/* the key is the file's Windows path, with its zero */
static char *key_path(const void *key, uint32_t size)
{
    if (!key || size < 2) return NULL;
    return wwin_to_unix((const WCHAR *)key);
}

static WINAPI HRESULT ld_CreateStreamFromKey(struct loader *l, const void *key, uint32_t size, struct stream **out)
{
    char *p = key_path(key, size);
    struct fdata *d = p ? fdata_map(p) : NULL;
    free(p);
    if (!d) {
        *out = NULL;
        return DWRITE_E_FILENOTFOUND;
    }
    struct stream *s = calloc(1, sizeof *s);
    if (!s) {
        fdata_unref(d);
        return E_OUTOFMEMORY;
    }
    obj_init(&s->o, stream_vt, stream_iids, stream_destroy);
    s->data = d;
    *out = s;
    return S_OK;
}

static WINAPI HRESULT ld_GetFilePathLengthFromKey(struct loader *l, const void *key, uint32_t size, uint32_t *len)
{
    *len = size >= 2 ? (uint32_t)wlen(key) : 0;
    return S_OK;
}

static WINAPI HRESULT ld_GetFilePathFromKey(struct loader *l, const void *key, uint32_t size, WCHAR *buf, uint32_t cap)
{
    size_t n = wlen(key);
    if (cap < n + 1) return E_INVALIDARG;
    memcpy(buf, key, (n + 1) * sizeof(WCHAR));
    return S_OK;
}

static WINAPI HRESULT ld_GetLastWriteTimeFromKey(struct loader *l, const void *key, uint32_t size, uint64_t *t)
{
    char *p = key_path(key, size);
    struct stat st;
    int ok = p && stat(p, &st) == 0;
    free(p);
    if (!ok) return DWRITE_E_FILENOTFOUND;
    *t = unix_to_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    return S_OK;
}

static const void *const loader_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, ld_CreateStreamFromKey, ld_GetFilePathLengthFromKey,
    ld_GetFilePathFromKey, ld_GetLastWriteTimeFromKey,
};

/* ---- font files ---- */

typedef HRESULT(WINAPI *create_stream_fn)(void *loader, const void *key, uint32_t size, void **stream);
typedef HRESULT(WINAPI *read_fragment_fn)(void *stream, const void **start, uint64_t off, uint64_t n, void **ctx);
typedef void(WINAPI *release_fragment_fn)(void *stream, void *ctx);
typedef HRESULT(WINAPI *file_size_fn)(void *stream, uint64_t *n);

static void file_destroy(struct obj *o)
{
    struct font_file *f = (struct font_file *)o;
    if (f->loader != &local_loader) com_release(f->loader);
    fdata_unref(f->data);
    free(f->key);
    free(f);
}

/* the file's bytes, read through its loader */
static struct fdata *file_data(struct font_file *f)
{
    if (f->data) return f->data;
    if (f->loader == &local_loader) {
        char *p = key_path(f->key, f->key_size);
        f->data = p ? fdata_map(p) : NULL;
        free(p);
        return f->data;
    }
    void *stream = NULL;
    if (((create_stream_fn)VT(f->loader)[3])(f->loader, f->key, f->key_size, &stream) < 0 || !stream) return NULL;
    uint64_t n = 0;
    struct fdata *d = NULL;
    if (((file_size_fn)VT(stream)[5])(stream, &n) >= 0 && n >= 12 && n < (1ull << 31)) {
        const void *frag = NULL;
        void *ctx = NULL;
        if (((read_fragment_fn)VT(stream)[3])(stream, &frag, 0, n, &ctx) >= 0 && frag) {
            d = calloc(1, sizeof *d);
            if (d) {
                d->refs = 1;
                d->data = malloc((size_t)n);
                d->size = (size_t)n;
                if (d->data) memcpy(d->data, frag, (size_t)n);
                else {
                    free(d);
                    d = NULL;
                }
            }
            ((release_fragment_fn)VT(stream)[4])(stream, ctx);
        }
    }
    com_release(stream);
    f->data = d;
    return d;
}

static struct font_file *file_new(const void *key, uint32_t size, void *loader)
{
    struct font_file *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    obj_init(&f->o, file_vt, file_iids, file_destroy);
    f->key = malloc(size ? size : 1);
    if (!f->key) {
        free(f);
        return NULL;
    }
    memcpy(f->key, key, size);
    f->key_size = size;
    f->loader = loader;
    if (loader != &local_loader) com_addref(loader);
    return f;
}

/* a local file by its Windows path */
static struct font_file *file_for_path(const char *upath)
{
    char *win = unix_to_win(upath);
    if (!win) return NULL;
    size_t n;
    WCHAR *w = u2w(win, -1, &n);
    free(win);
    if (!w) return NULL;
    struct font_file *f = file_new(w, (uint32_t)((n + 1) * sizeof(WCHAR)), &local_loader);
    free(w);
    return f;
}

static WINAPI HRESULT ff_GetReferenceKey(struct font_file *f, const void **key, uint32_t *size)
{
    *key = f->key;
    *size = f->key_size;
    return S_OK;
}

static WINAPI HRESULT ff_GetLoader(struct font_file *f, void **loader)
{
    *loader = f->loader;
    com_addref(f->loader);
    return S_OK;
}

/* DWRITE_FONT_FILE_TYPE: TRUETYPE 3, TRUETYPE_COLLECTION 4, CFF 1;
 * DWRITE_FONT_FACE_TYPE: CFF 0, TRUETYPE 1, TRUETYPE_COLLECTION 2 */
static WINAPI HRESULT ff_Analyze(struct font_file *f, BOOL *supported, int *file_type, int *face_type, uint32_t *faces)
{
    struct fdata *d = file_data(f);
    int n = d ? sfnt_face_count(d->data, d->size) : 0;
    *supported = n > 0;
    *file_type = 0;
    if (face_type) *face_type = 6;      /* DWRITE_FONT_FACE_TYPE_UNKNOWN */
    *faces = (uint32_t)n;
    if (!n) return S_OK;
    int cff = d->size >= 4 && !memcmp(d->data, "OTTO", 4), ttc = !memcmp(d->data, "ttcf", 4);
    *file_type = ttc ? 4 : cff ? 1 : 3;
    if (face_type) *face_type = ttc ? 2 : cff ? 0 : 1;
    return S_OK;
}

static const void *const file_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, ff_GetReferenceKey, ff_GetLoader, ff_Analyze,
};

/* ---- font faces ---- */

static void face_destroy(struct obj *o)
{
    struct font_face *f = (struct font_face *)o;
    fdata_unref(f->data);
    if (f->file) com_release(f->file);
    free(f);
}

static struct font_face *face_new(struct fdata *d, int index, int sim, struct font_file *file, struct face_info *fi)
{
    struct font_face *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    if (sfnt_open(&f->f, d->data, d->size, index)) {
        free(f);
        return NULL;
    }
    obj_init(&f->o, face_vt, face_iids, face_destroy);
    fdata_ref(d);
    f->data = d;
    f->index = index;
    f->simulations = sim;
    f->file = file;
    f->info = fi;
    if (file) com_addref(file);
    return f;
}

static WINAPI int fc_GetType(struct font_face *f)
{
    if (f->f.cff) return 0;
    return f->data->size >= 4 && !memcmp(f->data->data, "ttcf", 4) ? 2 : 1;
}

static WINAPI HRESULT fc_GetFiles(struct font_face *f, uint32_t *n, struct font_file **files)
{
    if (!f->file && f->info && f->info->path) f->file = file_for_path(f->info->path);
    if (!files) {
        *n = f->file ? 1 : 0;
        return S_OK;
    }
    if (*n < 1 || !f->file) return E_INVALIDARG;
    files[0] = f->file;
    com_addref(f->file);
    *n = 1;
    return S_OK;
}

static WINAPI uint32_t fc_GetIndex(struct font_face *f) { return (uint32_t)f->index; }
static WINAPI int fc_GetSimulations(struct font_face *f) { return f->simulations; }
static WINAPI BOOL fc_IsSymbolFont(struct font_face *f) { return f->f.symbol; }

/* DWRITE_FONT_METRICS */
struct font_metrics {
    uint16_t upem, ascent, descent;
    int16_t line_gap;
    uint16_t cap_height, x_height;
    int16_t underline_pos;
    uint16_t underline_size;
    int16_t strike_pos;
    uint16_t strike_size;
};

static void put_metrics(const struct sfnt_metrics *m, struct font_metrics *out)
{
    out->upem = (uint16_t)m->upem;
    out->ascent = (uint16_t)m->ascent;
    out->descent = (uint16_t)m->descent;
    out->line_gap = (int16_t)m->line_gap;
    out->cap_height = (uint16_t)m->cap_height;
    out->x_height = (uint16_t)m->x_height;
    out->underline_pos = (int16_t)m->underline_pos;
    out->underline_size = (uint16_t)m->underline_size;
    out->strike_pos = (int16_t)m->strike_pos;
    out->strike_size = (uint16_t)m->strike_size;
}

static WINAPI void fc_GetMetrics(struct font_face *f, struct font_metrics *m)
{
    struct sfnt_metrics sm;
    sfnt_metrics(&f->f, &sm);
    put_metrics(&sm, m);
}

static WINAPI uint16_t fc_GetGlyphCount(struct font_face *f) { return (uint16_t)f->f.nglyphs; }

/* DWRITE_GLYPH_METRICS */
struct glyph_metrics {
    int32_t lsb;
    uint32_t advance;
    int32_t rsb, tsb;
    uint32_t advance_h;
    int32_t bsb, vorigin_y;
};

static void glyph_metrics(const struct sfnt *f, uint16_t g, struct glyph_metrics *gm)
{
    int adv, lsb, xa, ya, xb, yb;
    sfnt_hmetrics(f, g, &adv, &lsb);
    int has = sfnt_glyph_box(f, g, &xa, &ya, &xb, &yb);
    struct sfnt_metrics m;
    sfnt_metrics(f, &m);
    gm->lsb = has ? xa : 0;
    gm->advance = (uint32_t)adv;
    gm->rsb = has ? adv - xb : adv;
    int vadv, tsb;
    gm->vorigin_y = m.ascent;
    if (sfnt_vmetrics(f, g, &vadv, &tsb)) {
        gm->advance_h = (uint32_t)vadv;
        gm->tsb = tsb;
    } else {
        gm->advance_h = (uint32_t)(m.ascent + m.descent);
        gm->tsb = has ? m.ascent - yb : 0;
    }
    gm->bsb = has ? (int32_t)gm->advance_h - (m.ascent - ya) : 0;
}

static WINAPI HRESULT fc_GetDesignGlyphMetrics(struct font_face *f, const uint16_t *glyphs, uint32_t n,
                                               struct glyph_metrics *out, BOOL sideways)
{
    for (uint32_t i = 0; i < n; i++) glyph_metrics(&f->f, glyphs[i], &out[i]);
    return S_OK;
}

static WINAPI HRESULT fc_GetGlyphIndices(struct font_face *f, const uint32_t *cps, uint32_t n, uint16_t *out)
{
    for (uint32_t i = 0; i < n; i++) out[i] = sfnt_glyph(&f->f, cps[i]);
    return S_OK;
}

/* tags come in the order of their bytes: 'cmap' is 0x70616d63 */
static WINAPI HRESULT fc_TryGetFontTable(struct font_face *f, uint32_t tag, const void **data, uint32_t *size,
                                         void **ctx, BOOL *exists)
{
    uint32_t be = (tag & 0xff) << 24 | (tag & 0xff00) << 8 | (tag >> 8 & 0xff00) | tag >> 24;
    uint32_t len = 0;
    const uint8_t *t = sfnt_table(&f->f, be, &len);
    *ctx = NULL;
    *exists = t != NULL;
    *data = t;
    *size = t ? len : 0;
    return S_OK;
}

static WINAPI void fc_ReleaseFontTable(struct font_face *f, void *ctx) {}

/* outlines to an ID2D1SimplifiedGeometrySink, curves as cubic Béziers */
struct point2 {
    float x, y;
};
typedef void(WINAPI *sink_fill_fn)(void *, int);
typedef void(WINAPI *sink_begin_fn)(void *, struct point2, int);
typedef void(WINAPI *sink_lines_fn)(void *, const struct point2 *, uint32_t);
typedef void(WINAPI *sink_beziers_fn)(void *, const struct point2 *, uint32_t);
typedef void(WINAPI *sink_end_fn)(void *, int);

struct geo {
    void *sink;
    float x, y;
    int open;
};

static void g_close(void *c);

static void g_move(void *c, float x, float y)
{
    struct geo *g = c;
    if (g->open) g_close(c);
    ((sink_begin_fn)VT(g->sink)[5])(g->sink, (struct point2){x, y}, 0);     /* D2D1_FIGURE_BEGIN_FILLED */
    g->x = x;
    g->y = y;
    g->open = 1;
}

static void g_line(void *c, float x, float y)
{
    struct geo *g = c;
    struct point2 p = {x, y};
    ((sink_lines_fn)VT(g->sink)[6])(g->sink, &p, 1);
    g->x = x;
    g->y = y;
}

static void g_quad(void *c, float cx, float cy, float x, float y)
{
    struct geo *g = c;
    struct point2 b[3] = {
        {g->x + 2.0f / 3 * (cx - g->x), g->y + 2.0f / 3 * (cy - g->y)},
        {x + 2.0f / 3 * (cx - x), y + 2.0f / 3 * (cy - y)},
        {x, y},
    };
    ((sink_beziers_fn)VT(g->sink)[7])(g->sink, b, 1);
    g->x = x;
    g->y = y;
}

static void g_cubic(void *c, float ax, float ay, float bx, float by, float x, float y)
{
    struct geo *g = c;
    struct point2 b[3] = {{ax, ay}, {bx, by}, {x, y}};
    ((sink_beziers_fn)VT(g->sink)[7])(g->sink, b, 1);
    g->x = x;
    g->y = y;
}

static void g_close(void *c)
{
    struct geo *g = c;
    if (!g->open) return;
    ((sink_end_fn)VT(g->sink)[8])(g->sink, 1);     /* D2D1_FIGURE_END_CLOSED */
    g->open = 0;
}

struct glyph_offset {
    float advance, ascender;
};

static WINAPI HRESULT fc_GetGlyphRunOutline(struct font_face *f, float em, const uint16_t *glyphs, const float *adv,
                                            const struct glyph_offset *offs, uint32_t n, BOOL sideways, BOOL rtl,
                                            void *sink)
{
    if (!sink) return E_INVALIDARG;
    ((sink_fill_fn)VT(sink)[3])(sink, 1);           /* D2D1_FILL_MODE_WINDING */
    struct geo g = {sink, 0, 0, 0};
    struct sfnt_sink s = {&g, g_move, g_line, g_quad, g_close, g_cubic};
    float scale = em / (float)f->f.upem, x = 0;
    for (uint32_t i = 0; i < n; i++) {
        float a;
        if (adv) a = adv[i];
        else {
            int ad, l;
            sfnt_hmetrics(&f->f, glyphs[i], &ad, &l);
            a = ad * scale;
        }
        float ox = x + (offs ? (rtl ? -offs[i].advance : offs[i].advance) : 0);
        float oy = offs ? -offs[i].ascender : 0;
        if (rtl) ox -= a;
        sfnt_outline(&f->f, glyphs[i], scale, ox, oy, 1, &s);
        if (g.open) g_close(&g);
        x += rtl ? -a : a;
    }
    return S_OK;
}

/* DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, or OUTLINE for big text */
static WINAPI HRESULT fc_GetRecommendedRenderingMode(struct font_face *f, float em, float ppd, int measuring,
                                                     void *params, int *mode)
{
    *mode = em * ppd >= 100 ? 6 : 5;
    return S_OK;
}

static WINAPI HRESULT fc_GetGdiCompatibleMetrics(struct font_face *f, float em, float ppd, const void *xf,
                                                 struct font_metrics *m)
{
    fc_GetMetrics(f, m);
    return S_OK;
}

static WINAPI HRESULT fc_GetGdiCompatibleGlyphMetrics(struct font_face *f, float em, float ppd, const void *xf,
                                                      BOOL natural, const uint16_t *glyphs, uint32_t n,
                                                      struct glyph_metrics *out, BOOL sideways)
{
    return fc_GetDesignGlyphMetrics(f, glyphs, n, out, sideways);
}

static const void *const face_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, fc_GetType, fc_GetFiles, fc_GetIndex, fc_GetSimulations,
    fc_IsSymbolFont, fc_GetMetrics, fc_GetGlyphCount, fc_GetDesignGlyphMetrics, fc_GetGlyphIndices,
    fc_TryGetFontTable, fc_ReleaseFontTable, fc_GetGlyphRunOutline, fc_GetRecommendedRenderingMode,
    fc_GetGdiCompatibleMetrics, fc_GetGdiCompatibleGlyphMetrics,
};

/* ---- fonts ---- */

static void font_destroy(struct obj *o)
{
    struct font *f = (struct font *)o;
    com_release(f->coll);
    free(f);
}

static struct font *font_new(struct collection *c, struct face_info *fi)
{
    struct font *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    obj_init(&f->o, font_vt, font_iids, font_destroy);
    f->fi = fi;
    f->coll = c;
    com_addref(c);
    return f;
}

static struct font_family *family_new(struct collection *c, struct family *fam);

static WINAPI HRESULT ft_GetFontFamily(struct font *f, struct font_family **out)
{
    *out = family_new(f->coll, f->fi->fam);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI int ft_GetWeight(struct font *f) { return f->fi->weight; }
static WINAPI int ft_GetStretch(struct font *f) { return f->fi->stretch; }
static WINAPI int ft_GetStyle(struct font *f) { return f->fi->style; }
static WINAPI BOOL ft_IsSymbolFont(struct font *f) { return f->fi->symbol; }

static WINAPI HRESULT ft_GetFaceNames(struct font *f, struct strings **out)
{
    *out = strings_copy(f->fi->face);
    return *out ? S_OK : E_OUTOFMEMORY;
}

/* DWRITE_INFORMATIONAL_STRING_ID: FULL_NAME 12, POSTSCRIPT_NAME 13,
 * WIN32_FAMILY_NAMES 7, WIN32_SUBFAMILY_NAMES 8, PREFERRED_FAMILY 9 */
static WINAPI HRESULT ft_GetInformationalStrings(struct font *f, int id, struct strings **out, BOOL *exists)
{
    const struct strings *s = id == 12 ? f->fi->full : id == 13 ? f->fi->postscript : NULL;
    struct fdata *d = NULL;
    *out = NULL;
    *exists = FALSE;
    if (!s && (id == 7 || id == 8 || id == 9 || id == 10) && (d = face_data(f->fi))) {
        struct sfnt sf;
        if (!sfnt_open(&sf, d->data, d->size, f->fi->index)) {
            int nid = id == 7 ? 1 : id == 8 ? 2 : id == 9 ? 16 : 17;
            struct strings *ns = face_names(&sf, nid, 0);
            if (ns && ns->n) {
                *out = ns;
                *exists = TRUE;
            } else if (ns) {
                com_release(ns);
            }
        }
        return S_OK;
    }
    if (s && s->n) {
        *out = strings_copy(s);
        *exists = *out != NULL;
    }
    return S_OK;
}

static WINAPI int ft_GetSimulations(struct font *f) { return 0; }

static WINAPI void ft_GetMetrics(struct font *f, struct font_metrics *m)
{
    put_metrics(&f->fi->m, m);
}

static WINAPI HRESULT ft_HasCharacter(struct font *f, uint32_t cp, BOOL *exists)
{
    struct fdata *d = face_data(f->fi);
    struct sfnt sf;
    *exists = d && !sfnt_open(&sf, d->data, d->size, f->fi->index) && sfnt_glyph(&sf, cp) != 0;
    return S_OK;
}

static WINAPI HRESULT ft_CreateFontFace(struct font *f, struct font_face **out)
{
    struct fdata *d = face_data(f->fi);
    *out = d ? face_new(d, f->fi->index, 0, NULL, f->fi) : NULL;
    return *out ? S_OK : DWRITE_E_FILEFORMAT;
}

static const void *const font_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, ft_GetFontFamily, ft_GetWeight, ft_GetStretch, ft_GetStyle,
    ft_IsSymbolFont, ft_GetFaceNames, ft_GetInformationalStrings, ft_GetSimulations, ft_GetMetrics,
    ft_HasCharacter, ft_CreateFontFace,
};

/* ---- font families and font lists ---- */

static void family_destroy(struct obj *o)
{
    struct font_family *f = (struct font_family *)o;
    com_release(f->coll);
    free(f->list);
    free(f);
}

static struct font_family *family_new(struct collection *c, struct family *fam)
{
    struct font_family *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    obj_init(&f->o, family_vt, family_iids, family_destroy);
    f->fam = fam;
    f->coll = c;
    com_addref(c);
    return f;
}

static WINAPI HRESULT fm_GetFontCollection(struct font_family *f, struct collection **out)
{
    *out = f->coll;
    com_addref(f->coll);
    return S_OK;
}

static WINAPI uint32_t fm_GetFontCount(struct font_family *f)
{
    return (uint32_t)(f->list ? f->nlist : f->fam->n);
}

static WINAPI HRESULT fm_GetFont(struct font_family *f, uint32_t i, struct font **out)
{
    struct face_info **faces = f->list ? f->list : f->fam->faces;
    int n = f->list ? f->nlist : f->fam->n;
    if ((int)i >= n) {
        *out = NULL;
        return E_INVALIDARG;
    }
    *out = font_new(f->coll, faces[i]);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT fm_GetFamilyNames(struct font_family *f, struct strings **out)
{
    *out = strings_copy(f->fam->names);
    return *out ? S_OK : E_OUTOFMEMORY;
}

/* how far a face is from what is wanted: slope first, then width, then weight */
static long distance(const struct face_info *fi, int weight, int stretch, int style)
{
    long d = 0;
    if (fi->style != style) d += (style && fi->style) ? 1000000 : 2000000;
    d += 10000L * labs((long)fi->stretch - stretch);
    long dw = (long)fi->weight - weight;
    /* for a heavier weight, heavier faces first; for a lighter one, lighter */
    if (weight > 500 ? dw < 0 : weight < 400 ? dw > 0 : 0) dw = labs(dw) + 1000;
    d += labs(dw);
    return d;
}

static WINAPI HRESULT fm_GetFirstMatchingFont(struct font_family *f, int weight, int stretch, int style,
                                              struct font **out)
{
    struct family *fam = f->fam;
    if (!fam->n) return DWRITE_E_NOFONT;
    int best = 0;
    for (int i = 1; i < fam->n; i++)
        if (distance(fam->faces[i], weight, stretch, style) < distance(fam->faces[best], weight, stretch, style))
            best = i;
    *out = font_new(f->coll, fam->faces[best]);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static int want_w, want_s, want_st;
static int by_distance(const void *a, const void *b)
{
    long x = distance(*(struct face_info *const *)a, want_w, want_s, want_st);
    long y = distance(*(struct face_info *const *)b, want_w, want_s, want_st);
    return x < y ? -1 : x > y;
}

static WINAPI HRESULT fm_GetMatchingFonts(struct font_family *f, int weight, int stretch, int style,
                                          struct font_family **out)
{
    struct font_family *l = family_new(f->coll, f->fam);
    if (!l) return E_OUTOFMEMORY;
    l->o.iids = list_iids;
    l->list = malloc(sizeof *l->list * (size_t)(f->fam->n ? f->fam->n : 1));
    if (!l->list) {
        com_release(l);
        return E_OUTOFMEMORY;
    }
    memcpy(l->list, f->fam->faces, sizeof *l->list * (size_t)f->fam->n);
    l->nlist = f->fam->n;
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    want_w = weight, want_s = stretch, want_st = style;
    qsort(l->list, (size_t)l->nlist, sizeof *l->list, by_distance);
    pthread_mutex_unlock(&m);
    *out = l;
    return S_OK;
}

static const void *const family_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, fm_GetFontCollection, fm_GetFontCount, fm_GetFont,
    fm_GetFamilyNames, fm_GetFirstMatchingFont, fm_GetMatchingFonts,
};

/* ---- font collections ---- */

static WINAPI uint32_t co_GetFontFamilyCount(struct collection *c) { return (uint32_t)c->n; }

static WINAPI HRESULT co_GetFontFamily(struct collection *c, uint32_t i, struct font_family **out)
{
    if ((int)i >= c->n) {
        *out = NULL;
        return E_INVALIDARG;
    }
    *out = family_new(c, &c->fams[i]);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT co_FindFamilyName(struct collection *c, const WCHAR *name, uint32_t *index, BOOL *exists)
{
    *index = 0xffffffffu;
    *exists = FALSE;
    for (int i = 0; name && i < c->n; i++) {
        struct strings *s = c->fams[i].names;
        for (int k = 0; s && k < s->n; k++)
            if (wieq(s->s[k].text, name)) {
                *index = (uint32_t)i;
                *exists = TRUE;
                return S_OK;
            }
    }
    return S_OK;
}

static WINAPI HRESULT co_GetFontFromFontFace(struct collection *c, struct font_face *face, struct font **out)
{
    *out = NULL;
    for (int i = 0; i < c->n; i++)
        for (int k = 0; k < c->fams[i].n; k++) {
            struct face_info *fi = c->fams[i].faces[k];
            if (fi == face->info || (fi->data && fi->data == face->data && fi->index == face->index)) {
                *out = font_new(c, fi);
                return *out ? S_OK : E_OUTOFMEMORY;
            }
        }
    return DWRITE_E_NOFONT;
}

static const void *const collection_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, co_GetFontFamilyCount, co_GetFontFamily, co_FindFamilyName,
    co_GetFontFromFontFace,
};

static struct collection *collection_new(void)
{
    struct collection *c = calloc(1, sizeof *c);
    if (c) obj_init(&c->o, collection_vt, collection_iids, NULL);       /* kept: their faces are shared */
    return c;
}

static void link_families(struct collection *c)
{
    for (int i = 0; i < c->n; i++)
        for (int k = 0; k < c->fams[i].n; k++) c->fams[i].faces[k]->fam = &c->fams[i];
}

static struct collection *system_fonts;
static pthread_once_t system_once = PTHREAD_ONCE_INIT;

static void system_scan(void)
{
    struct collection *c = collection_new();
    if (!c) return;
    char *win = win_to_unix("C:\\Windows\\Fonts");
    if (win) scan_dir(c, win, 2);
    free(win);
    const char *more = getenv("WINRUN_FONT_DIRS");     /* more folders, separated by ':' */
    if (more) {
        char *copy = strdup(more), *save = NULL;
        for (char *p = copy ? strtok_r(copy, ":", &save) : NULL; p; p = strtok_r(NULL, ":", &save)) scan_dir(c, p, 4);
        free(copy);
    }
    scan_dir(c, "/usr/share/fonts", 4);
    scan_dir(c, "/usr/local/share/fonts", 4);
    link_families(c);
    system_fonts = c;
    if (getenv("WINRUN_VERBOSE")) dprintf(2, "winrun: dwrite: %d font families\n", c->n);
}

/* ---- rendering parameters ---- */

struct params {
    struct obj o;
    float gamma, contrast, cleartype;
    int geometry, mode;
};

static const void *const params_vt[];
static const struct guid *const params_iids[] = {&IID_IDWriteRenderingParams, NULL};

static WINAPI float rp_GetGamma(struct params *p) { return p->gamma; }
static WINAPI float rp_GetEnhancedContrast(struct params *p) { return p->contrast; }
static WINAPI float rp_GetClearTypeLevel(struct params *p) { return p->cleartype; }
static WINAPI int rp_GetPixelGeometry(struct params *p) { return p->geometry; }
static WINAPI int rp_GetRenderingMode(struct params *p) { return p->mode; }

static const void *const params_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, rp_GetGamma, rp_GetEnhancedContrast, rp_GetClearTypeLevel,
    rp_GetPixelGeometry, rp_GetRenderingMode,
};

static struct params *params_new(float gamma, float contrast, float cleartype, int geometry, int mode)
{
    struct params *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    obj_init(&p->o, params_vt, params_iids, free_destroy);
    p->gamma = gamma;
    p->contrast = contrast;
    p->cleartype = cleartype;
    p->geometry = geometry;
    p->mode = mode;
    return p;
}

/* ---- glyph run analysis: glyphs drawn into an alpha texture ---- */

struct glyph_run {
    struct font_face *face;
    float em;
    uint32_t count;
    const uint16_t *glyphs;
    const float *advances;
    const struct glyph_offset *offsets;
    BOOL sideways;
    uint32_t bidi;
};

struct matrix {
    float m11, m12, m21, m22, dx, dy;
};

struct placed {
    uint16_t g;
    float x, y;                 /* the origin in pixels, y down */
};

struct analysis {
    struct obj o;
    struct font_face *face;
    float scale;                /* pixels per font unit */
    struct placed *p;
    uint32_t n;
    int aliased;                /* DWRITE_RENDERING_MODE_ALIASED: a 1x1 texture */
    RECT bounds;
    uint8_t *cover;             /* bounds' size, made when first asked */
};

static const void *const analysis_vt[];
static const struct guid *const analysis_iids[] = {&IID_IDWriteGlyphRunAnalysis, NULL};

static void analysis_destroy(struct obj *o)
{
    struct analysis *a = (struct analysis *)o;
    com_release(a->face);
    free(a->p);
    free(a->cover);
    free(a);
}

static void make_cover(struct analysis *a)
{
    int w = a->bounds.right - a->bounds.left, h = a->bounds.bottom - a->bounds.top;
    if (a->cover || w <= 0 || h <= 0) return;
    a->cover = calloc((size_t)w, (size_t)h);
    if (!a->cover) return;
    for (uint32_t i = 0; i < a->n; i++)
        sfnt_draw(&a->face->f, a->p[i].g, a->scale, a->p[i].x - a->bounds.left, a->p[i].y - a->bounds.top,
                  a->cover, w, h, w);
    if (a->aliased)
        for (long i = 0; i < (long)w * h; i++) a->cover[i] = a->cover[i] >= 128 ? 255 : 0;
}

/* DWRITE_TEXTURE_ALIASED_1x1 0, DWRITE_TEXTURE_CLEARTYPE_3x1 1: a run has
 * the one its rendering mode makes, and an empty one of the other */
static WINAPI HRESULT ga_GetAlphaTextureBounds(struct analysis *a, int type, RECT *r)
{
    if ((type == 0) != (a->aliased != 0)) *r = (RECT){0, 0, 0, 0};
    else *r = a->bounds;
    return S_OK;
}

static WINAPI HRESULT ga_CreateAlphaTexture(struct analysis *a, int type, const RECT *r, uint8_t *out, uint32_t size)
{
    int bpp = type == 1 ? 3 : 1;
    int w = r->right - r->left, h = r->bottom - r->top;
    if (w <= 0 || h <= 0) return S_OK;
    if ((size_t)size < (size_t)w * h * bpp) return E_INVALIDARG;
    memset(out, 0, (size_t)w * h * bpp);
    if ((type == 0) != (a->aliased != 0)) return S_OK;
    make_cover(a);
    if (!a->cover) return S_OK;
    int bw = a->bounds.right - a->bounds.left;
    for (int y = r->top; y < r->bottom; y++) {
        if (y < a->bounds.top || y >= a->bounds.bottom) continue;
        for (int x = r->left; x < r->right; x++) {
            if (x < a->bounds.left || x >= a->bounds.right) continue;
            uint8_t c = a->cover[(size_t)(y - a->bounds.top) * bw + (x - a->bounds.left)];
            uint8_t *o = out + ((size_t)(y - r->top) * w + (x - r->left)) * bpp;
            for (int k = 0; k < bpp; k++) o[k] = c;
        }
    }
    return S_OK;
}

static WINAPI HRESULT ga_GetAlphaBlendParams(struct analysis *a, struct params *p, float *gamma, float *contrast,
                                             float *cleartype)
{
    *gamma = p ? p->gamma : 1.8f;
    *contrast = p ? p->contrast : 0.5f;
    *cleartype = p ? p->cleartype : 1.0f;
    return S_OK;
}

static const void *const analysis_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, ga_GetAlphaTextureBounds, ga_CreateAlphaTexture, ga_GetAlphaBlendParams,
};

/* ---- GDI interop ---- */

struct interop {
    struct obj o;
};

static const void *const interop_vt[];
static const struct guid *const interop_iids[] = {&IID_IDWriteGdiInterop, NULL};
static struct interop the_interop = {{interop_vt, 1, NULL, interop_iids}};

/* LOGFONTW */
struct logfont {
    LONG height, width, escapement, orientation, weight;
    BYTE italic, underline, strikeout, charset, out_precision, clip_precision, quality, pitch_family;
    WCHAR face[32];
};

static WINAPI HRESULT gi_CreateFontFromLOGFONT(struct interop *g, const struct logfont *lf, struct font **out)
{
    *out = NULL;
    pthread_once(&system_once, system_scan);
    struct collection *c = system_fonts;
    uint32_t i;
    BOOL exists;
    if (!c || !lf) return E_INVALIDARG;
    co_FindFamilyName(c, lf->face, &i, &exists);
    if (!exists) return DWRITE_E_NOFONT;
    struct font_family fam = {{family_vt, 1, NULL, family_iids}, &c->fams[i], c, NULL, 0};
    return fm_GetFirstMatchingFont(&fam, lf->weight ? (int)lf->weight : 400, 5, lf->italic ? 2 : 0, out);
}

static WINAPI HRESULT gi_ConvertFontToLOGFONT(struct interop *g, struct font *f, struct logfont *lf, BOOL *system)
{
    memset(lf, 0, sizeof *lf);
    lf->weight = f->fi->weight;
    lf->italic = f->fi->style != 0;
    lf->charset = 1;                    /* DEFAULT_CHARSET */
    const WCHAR *name = first_name(f->fi->family);
    for (int i = 0; name && name[i] && i < 31; i++) lf->face[i] = name[i];
    if (system) *system = f->coll == system_fonts;
    return S_OK;
}

static WINAPI HRESULT gi_ConvertFontFaceToLOGFONT(struct interop *g, struct font_face *face, struct logfont *lf)
{
    memset(lf, 0, sizeof *lf);
    if (face->info) {
        struct font f = {{font_vt, 1, NULL, font_iids}, face->info, system_fonts};
        return gi_ConvertFontToLOGFONT(g, &f, lf, NULL);
    }
    lf->weight = 400;
    return S_OK;
}

NOTIMPL(gi_CreateFontFaceFromHdc)
NOTIMPL(gi_CreateBitmapRenderTarget)

static const void *const interop_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, gi_CreateFontFromLOGFONT, gi_ConvertFontToLOGFONT,
    gi_ConvertFontFaceToLOGFONT, gi_CreateFontFaceFromHdc, gi_CreateBitmapRenderTarget,
};

/* ---- the factory ---- */

struct factory {
    struct obj o;
};

static const void *const factory_vt[];
static const struct guid *const factory_iids[] = {&IID_IDWriteFactory, NULL};
static struct factory the_factory = {{factory_vt, 1, NULL, factory_iids}};

static WINAPI HRESULT f_GetSystemFontCollection(struct factory *f, struct collection **out, BOOL check)
{
    pthread_once(&system_once, system_scan);
    *out = system_fonts;
    if (!system_fonts) return E_OUTOFMEMORY;
    com_addref(system_fonts);
    return S_OK;
}

typedef HRESULT(WINAPI *enum_from_key_fn)(void *loader, void *factory, const void *key, uint32_t size, void **e);
typedef HRESULT(WINAPI *move_next_fn)(void *e, BOOL *has);
typedef HRESULT(WINAPI *current_file_fn)(void *e, void **file);

/* a collection of the program's own font files, as its loader lists them */
static WINAPI HRESULT f_CreateCustomFontCollection(struct factory *f, void *loader, const void *key, uint32_t size,
                                                   struct collection **out)
{
    *out = NULL;
    if (!loader) return E_INVALIDARG;
    void *e = NULL;
    HRESULT hr = ((enum_from_key_fn)VT(loader)[3])(loader, f, key, size, &e);
    if (hr < 0 || !e) return hr < 0 ? hr : E_FAIL;
    struct collection *c = collection_new();
    if (!c) {
        com_release(e);
        return E_OUTOFMEMORY;
    }
    BOOL has = FALSE;
    while (((move_next_fn)VT(e)[3])(e, &has) >= 0 && has) {
        void *file = NULL;
        if (((current_file_fn)VT(e)[4])(e, &file) < 0 || !file) continue;
        /* the file is ours only when it was made by this factory */
        struct font_file *ff = (const void *)VT(file) == (const void *)file_vt ? file : NULL;
        struct fdata *d = ff ? file_data(ff) : NULL;
        if (d) {
            int nf = sfnt_face_count(d->data, d->size);
            for (int i = 0; i < nf && i < 64; i++) {
                struct face_info *fi = face_info_new(NULL, d, i);
                if (!fi) continue;
                fdata_ref(d);
                fi->data = d;
                collection_add(c, fi);
            }
        }
        com_release(file);
    }
    com_release(e);
    link_families(c);
    *out = c;
    return S_OK;
}

static WINAPI HRESULT f_RegisterFontCollectionLoader(struct factory *f, void *loader)
{
    com_addref(loader);
    return S_OK;
}

static WINAPI HRESULT f_UnregisterFontCollectionLoader(struct factory *f, void *loader)
{
    com_release(loader);
    return S_OK;
}

static WINAPI HRESULT f_CreateFontFileReference(struct factory *f, const WCHAR *path, const uint64_t *mtime,
                                                struct font_file **out)
{
    *out = NULL;
    if (!path) return E_INVALIDARG;
    char *u = wwin_to_unix(path);
    struct stat st;
    int ok = u && stat(u, &st) == 0;
    free(u);
    if (!ok) return DWRITE_E_FILENOTFOUND;
    *out = file_new(path, (uint32_t)((wlen(path) + 1) * sizeof(WCHAR)), &local_loader);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT f_CreateCustomFontFileReference(struct factory *f, const void *key, uint32_t size, void *loader,
                                                      struct font_file **out)
{
    *out = loader ? file_new(key, size, loader) : NULL;
    return *out ? S_OK : E_INVALIDARG;
}

static WINAPI HRESULT f_CreateFontFace(struct factory *f, int type, uint32_t nfiles, struct font_file *const *files,
                                       uint32_t index, int sim, struct font_face **out)
{
    *out = NULL;
    if (nfiles < 1 || !files || !files[0] || (const void *)VT(files[0]) != (const void *)file_vt) return E_INVALIDARG;
    struct fdata *d = file_data(files[0]);
    if (!d) return DWRITE_E_FILENOTFOUND;
    *out = face_new(d, (int)index, sim, files[0], NULL);
    return *out ? S_OK : DWRITE_E_FILEFORMAT;
}

static WINAPI HRESULT f_CreateRenderingParams(struct factory *f, struct params **out)
{
    *out = params_new(1.8f, 0.5f, 1.0f, 1, 5);      /* RGB stripes, NATURAL_SYMMETRIC */
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT f_CreateMonitorRenderingParams(struct factory *f, HANDLE monitor, struct params **out)
{
    return f_CreateRenderingParams(f, out);
}

static WINAPI HRESULT f_CreateCustomRenderingParams(struct factory *f, float gamma, float contrast, float cleartype,
                                                    int geometry, int mode, struct params **out)
{
    *out = params_new(gamma, contrast, cleartype, geometry, mode);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT f_RegisterFontFileLoader(struct factory *f, void *loader)
{
    com_addref(loader);
    return S_OK;
}

static WINAPI HRESULT f_UnregisterFontFileLoader(struct factory *f, void *loader)
{
    com_release(loader);
    return S_OK;
}

NOTIMPL(f_CreateTextFormat)
NOTIMPL(f_CreateTypography)

static WINAPI HRESULT f_GetGdiInterop(struct factory *f, struct interop **out)
{
    *out = &the_interop;
    return S_OK;
}

NOTIMPL(f_CreateTextLayout)
NOTIMPL(f_CreateGdiCompatibleTextLayout)
NOTIMPL(f_CreateEllipsisTrimmingSign)
NOTIMPL(f_CreateTextAnalyzer)
NOTIMPL(f_CreateNumberSubstitution)

static WINAPI HRESULT f_CreateGlyphRunAnalysis(struct factory *f, const struct glyph_run *run, float ppd,
                                               const struct matrix *m, int mode, int measuring, float bx, float by,
                                               struct analysis **out)
{
    *out = NULL;
    if (!run || !run->face || (const void *)VT(run->face) != (const void *)face_vt || mode == 6) return E_INVALIDARG;   /* not OUTLINE */
    struct analysis *a = calloc(1, sizeof *a);
    if (!a) return E_OUTOFMEMORY;
    obj_init(&a->o, analysis_vt, analysis_iids, analysis_destroy);
    a->face = run->face;
    com_addref(a->face);
    a->aliased = mode == 1;
    float sx = 1, sy = 1;
    if (m) {
        /* a scale only (rotation and shear aren't drawn); the offset is kept */
        sx = sqrtf(m->m11 * m->m11 + m->m12 * m->m12);
        sy = sqrtf(m->m21 * m->m21 + m->m22 * m->m22);
    }
    a->scale = run->em * ppd * sx / (float)run->face->f.upem;
    float yscale = run->em * ppd * sy / (float)run->face->f.upem;
    (void)yscale;
    a->n = run->count;
    a->p = calloc(run->count ? run->count : 1, sizeof *a->p);
    if (!a->p) {
        com_release(a);
        return E_OUTOFMEMORY;
    }
    int rtl = run->bidi & 1;
    float x = 0;
    int x0 = 0x7fffffff, y0 = 0x7fffffff, x1 = -0x7fffffff, y1 = -0x7fffffff;
    for (uint32_t i = 0; i < run->count; i++) {
        uint16_t g = run->glyphs[i];
        float adv;
        if (run->advances) adv = run->advances[i];
        else {
            int ad, l;
            sfnt_hmetrics(&run->face->f, g, &ad, &l);
            adv = ad * run->em / (float)run->face->f.upem;
        }
        float ox = x + (run->offsets ? (rtl ? -run->offsets[i].advance : run->offsets[i].advance) : 0);
        float oy = run->offsets ? -run->offsets[i].ascender : 0;
        if (rtl) ox -= adv;
        float px = bx + ox * ppd * sx, py = by + oy * ppd * sy;
        if (m) {
            px += m->dx;
            py += m->dy;
        }
        a->p[i] = (struct placed){g, px, py};
        int gx0, gy0, gx1, gy1;
        if (sfnt_glyph_box(&run->face->f, g, &gx0, &gy0, &gx1, &gy1)) {
            int l = (int)floorf(px + gx0 * a->scale) - 1, r = (int)ceilf(px + gx1 * a->scale) + 1;
            int t = (int)floorf(py - gy1 * a->scale) - 1, b = (int)ceilf(py - gy0 * a->scale) + 1;
            if (l < x0) x0 = l;
            if (t < y0) y0 = t;
            if (r > x1) x1 = r;
            if (b > y1) y1 = b;
        }
        x += rtl ? -adv : adv;
    }
    a->bounds = x1 > x0 ? (RECT){x0, y0, x1, y1} : (RECT){0, 0, 0, 0};
    *out = a;
    return S_OK;
}

static const void *const factory_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, f_GetSystemFontCollection, f_CreateCustomFontCollection,
    f_RegisterFontCollectionLoader, f_UnregisterFontCollectionLoader, f_CreateFontFileReference,
    f_CreateCustomFontFileReference, f_CreateFontFace, f_CreateRenderingParams, f_CreateMonitorRenderingParams,
    f_CreateCustomRenderingParams, f_RegisterFontFileLoader, f_UnregisterFontFileLoader, f_CreateTextFormat,
    f_CreateTypography, f_GetGdiInterop, f_CreateTextLayout, f_CreateGdiCompatibleTextLayout,
    f_CreateEllipsisTrimmingSign, f_CreateTextAnalyzer, f_CreateNumberSubstitution, f_CreateGlyphRunAnalysis,
};

/* DWRITE_FACTORY_TYPE_SHARED 0 or ISOLATED 1: both are the one factory */
WINAPI HRESULT dwrite_DWriteCreateFactory(int type, const struct guid *iid, void **out)
{
    if (!out) return E_POINTER;
    return o_QueryInterface(&the_factory.o, iid, out);
}
