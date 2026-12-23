/*
 * ole.c: the OLE side of ole32 a windowed program calls once it has a
 * window: drop targets and drag and drop, the OLE clipboard over the
 * Win32 one, streams in memory, STGMEDIUM and PROPVARIANT clean-up,
 * and the small COM helpers (agile references, the free-threaded
 * marshaler, a thread's error object).
 *
 * Ditto's windows get no drags from other programs, so a registered
 * drop target is kept but never called, and DoDragDrop ends at once as
 * cancelled.  The OLE clipboard renders what a program puts there as
 * text into the Win32 clipboard (user32.c), and hands out the
 * clipboard's text as a data object.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "w64.h"

typedef int32_t HRESULT;

#define S_OK 0
#define S_FALSE 1
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_FAIL ((HRESULT)0x80004005)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define STG_E_INVALIDFUNCTION ((HRESULT)0x80030001)
#define STG_E_INVALIDPOINTER ((HRESULT)0x80030009)
#define DV_E_FORMATETC ((HRESULT)0x80040064)
#define DV_E_TYMED ((HRESULT)0x80040069)
#define OLE_E_ADVISENOTSUPPORTED ((HRESULT)0x80040003)
#define DRAGDROP_E_NOTREGISTERED ((HRESULT)0x80040100)
#define DRAGDROP_E_ALREADYREGISTERED ((HRESULT)0x80040101)
#define DRAGDROP_E_INVALIDHWND ((HRESULT)0x80040102)
#define DRAGDROP_S_CANCEL ((HRESULT)0x00040101)
#define CLIPBRD_E_CANT_OPEN ((HRESULT)0x800401D0)

#define CF_TEXT 1
#define CF_UNICODETEXT 13
#define TYMED_HGLOBAL 1
#define TYMED_ISTREAM 4
#define TYMED_GDI 16
#define DVASPECT_CONTENT 1

WINAPI void *k32_GlobalAlloc(UINT flags, SIZE_T n);
WINAPI void *k32_GlobalFree(void *p);
WINAPI SIZE_T k32_GlobalSize(void *p);
WINAPI DWORD k32_GetCurrentThreadId(void);
WINAPI BOOL user32_IsWindow(HANDLE w);
WINAPI BOOL user32_OpenClipboard(HANDLE window);
WINAPI BOOL user32_CloseClipboard(void);
WINAPI BOOL user32_EmptyClipboard(void);
WINAPI HANDLE user32_SetClipboardData(UINT fmt, HANDLE mem);
WINAPI HANDLE user32_GetClipboardData(UINT fmt);
WINAPI BOOL user32_IsClipboardFormatAvailable(UINT fmt);
WINAPI DWORD user32_GetClipboardSequenceNumber(void);
WINAPI void *ole32_CoTaskMemAlloc(SIZE_T n);
WINAPI void ole32_CoTaskMemFree(void *p);
WINAPI int ole32_StringFromGUID2(const void *guid, WCHAR *buf, int cch);
WINAPI void oleaut32_SysFreeString(WCHAR *b);

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

static const struct guid IID_IUnknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const struct guid IID_ISequentialStream = {0x0c733a30, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const struct guid IID_IStream = {0x0000000c, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const struct guid IID_IDataObject = {0x0000010e, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const struct guid IID_IEnumFORMATETC = {0x00000103, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const struct guid IID_IAgileReference = {0xc03f6a43, 0x65a4, 0x9818, {0x98, 0x7e, 0xe0, 0xb8, 0x10, 0xd2, 0xa6, 0xf2}};

/* ---- the objects' common part ---- */

struct obj {
    const void *const *vt;
    LONG refs;
    void (*destroy)(struct obj *);
    const struct guid *const *iids;     /* what QueryInterface gives it as, besides IUnknown */
};

static WINAPI HRESULT o_QueryInterface(struct obj *o, const struct guid *iid, void **out)
{
    if (!out) return E_POINTER;
    int ok = !memcmp(iid, &IID_IUnknown, sizeof *iid);
    for (int i = 0; !ok && o->iids && o->iids[i]; i++) ok = !memcmp(iid, o->iids[i], sizeof *iid);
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
    if (n == 0) o->destroy(o);
    return (ULONG)n;
}

static void obj_init(struct obj *o, const void *const *vt, const struct guid *const *iids, void (*destroy)(struct obj *))
{
    o->vt = vt;
    o->refs = 1;
    o->iids = iids;
    o->destroy = destroy;
}

/* another object's methods, through its table */
#define VT(p) (*(void *const **)(p))
typedef ULONG(WINAPI *addref_fn)(void *);
typedef HRESULT(WINAPI *qi_fn)(void *, const struct guid *, void **);
static void com_addref(void *p)
{
    if (p) ((addref_fn)VT(p)[1])(p);
}
static void com_release(void *p)
{
    if (p) ((addref_fn)VT(p)[2])(p);
}

static WINAPI HRESULT o_notimpl(void *self)
{
    return E_NOTIMPL;
}

/* ---- drop targets and drag and drop ---- */

#define DROP_MAX 64

static pthread_mutex_t drop_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    HANDLE window;
    void *target;               /* IDropTarget, held */
} drops[DROP_MAX];

WINAPI HRESULT ole32_RegisterDragDrop(HANDLE window, void *target)
{
    if (!target) return E_INVALIDARG;
    if (!window || !user32_IsWindow(window)) return DRAGDROP_E_INVALIDHWND;
    pthread_mutex_lock(&drop_lock);
    int free_slot = -1;
    for (int i = 0; i < DROP_MAX; i++) {
        if (drops[i].window == window) {
            pthread_mutex_unlock(&drop_lock);
            return DRAGDROP_E_ALREADYREGISTERED;
        }
        if (!drops[i].window && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) {
        pthread_mutex_unlock(&drop_lock);
        return E_OUTOFMEMORY;
    }
    drops[free_slot].window = window;
    drops[free_slot].target = target;
    com_addref(target);
    pthread_mutex_unlock(&drop_lock);
    return S_OK;
}

WINAPI HRESULT ole32_RevokeDragDrop(HANDLE window)
{
    void *target = NULL;
    pthread_mutex_lock(&drop_lock);
    for (int i = 0; i < DROP_MAX; i++)
        if (drops[i].window == window) {
            target = drops[i].target;
            drops[i].window = NULL;
            drops[i].target = NULL;
            break;
        }
    pthread_mutex_unlock(&drop_lock);
    if (!target) return DRAGDROP_E_NOTREGISTERED;
    com_release(target);
    return S_OK;
}

/* DoDragDrop: no drag loop runs here, so the drag ends at once as if the
 * user had pressed Escape */
WINAPI HRESULT ole32_DoDragDrop(void *data, void *source, DWORD allowed, DWORD *effect)
{
    if (!data || !source || !effect) return E_INVALIDARG;
    *effect = 0;                /* DROPEFFECT_NONE */
    return DRAGDROP_S_CANCEL;
}

/* ---- STGMEDIUM and FORMATETC ---- */

struct formatetc {
    uint16_t cf;
    void *ptd;
    DWORD aspect;
    LONG lindex;
    DWORD tymed;
};

struct stgmedium {
    DWORD tymed;
    void *h;                    /* HGLOBAL, IStream *, HBITMAP ... */
    void *release;              /* IUnknown * that owns h, or NULL */
};

WINAPI void ole32_ReleaseStgMedium(struct stgmedium *m)
{
    if (!m) return;
    if (m->release) {
        com_release(m->release);
    } else if (m->tymed == TYMED_HGLOBAL) {
        k32_GlobalFree(m->h);
    } else if (m->tymed == TYMED_ISTREAM || m->tymed == 8 /* TYMED_ISTORAGE */) {
        com_release(m->h);
    }
    m->tymed = 0;
    m->h = NULL;
    m->release = NULL;
}

/* OleDuplicateData: a copy of a block of clipboard data */
WINAPI HANDLE ole32_OleDuplicateData(HANDLE src, uint16_t cf, UINT flags)
{
    if (!src) return NULL;
    SIZE_T n = k32_GlobalSize(src);
    void *d = k32_GlobalAlloc(flags ? flags : 0x42 /* GMEM_MOVEABLE | GMEM_ZEROINIT */, n);
    if (d) memcpy(d, src, n);
    return d;
}

WINAPI HRESULT ole32_OleQueryLinkFromData(void *data)
{
    return S_FALSE;
}

/* ---- IEnumFORMATETC over a fixed list ---- */

struct fmt_enum {
    struct obj o;
    ULONG pos, n;
    struct formatetc f[4];
};

static const struct guid *const fmt_enum_iids[] = {&IID_IEnumFORMATETC, NULL};
static const void *const fmt_enum_vt[];

static void plain_destroy(struct obj *o)
{
    free(o);
}

static struct fmt_enum *fmt_enum_new(const struct formatetc *f, ULONG n)
{
    struct fmt_enum *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    obj_init(&e->o, fmt_enum_vt, fmt_enum_iids, plain_destroy);
    if (n > 4) n = 4;
    memcpy(e->f, f, n * sizeof *f);
    e->n = n;
    return e;
}

static WINAPI HRESULT fe_Next(struct fmt_enum *e, ULONG want, struct formatetc *out, ULONG *got)
{
    ULONG k = 0;
    while (k < want && e->pos < e->n) out[k++] = e->f[e->pos++];
    if (got) *got = k;
    return k == want ? S_OK : S_FALSE;
}

static WINAPI HRESULT fe_Skip(struct fmt_enum *e, ULONG n)
{
    e->pos = e->pos + n > e->n ? e->n : e->pos + n;
    return e->pos < e->n ? S_OK : S_FALSE;
}

static WINAPI HRESULT fe_Reset(struct fmt_enum *e)
{
    e->pos = 0;
    return S_OK;
}

static WINAPI HRESULT fe_Clone(struct fmt_enum *e, struct fmt_enum **out)
{
    if (!out) return E_POINTER;
    *out = fmt_enum_new(e->f, e->n);
    if (!*out) return E_OUTOFMEMORY;
    (*out)->pos = e->pos;
    return S_OK;
}

static const void *const fmt_enum_vt[] = {o_QueryInterface, o_AddRef, o_Release, fe_Next, fe_Skip, fe_Reset, fe_Clone};

/* ---- the clipboard's text as a data object ---- */

/* what the clipboard has now, as FORMATETCs */
static ULONG clip_formats(struct formatetc *f)
{
    ULONG n = 0;
    if (user32_IsClipboardFormatAvailable(CF_UNICODETEXT))
        f[n++] = (struct formatetc){CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    if (user32_IsClipboardFormatAvailable(CF_TEXT))
        f[n++] = (struct formatetc){CF_TEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return n;
}

static HRESULT clip_check(const struct formatetc *f)
{
    if (!f) return E_INVALIDARG;
    if (f->cf != CF_UNICODETEXT && f->cf != CF_TEXT) return DV_E_FORMATETC;
    if (!(f->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
    if (!user32_IsClipboardFormatAvailable(f->cf)) return DV_E_FORMATETC;
    return S_OK;
}

static WINAPI HRESULT cd_GetData(struct obj *o, const struct formatetc *f, struct stgmedium *m)
{
    if (!m) return E_INVALIDARG;
    HRESULT r = clip_check(f);
    if (r != S_OK) return r;
    if (!user32_OpenClipboard(NULL)) return CLIPBRD_E_CANT_OPEN;
    void *src = user32_GetClipboardData(f->cf);
    void *copy = NULL;
    if (src) {
        SIZE_T n = k32_GlobalSize(src);
        copy = k32_GlobalAlloc(0x42, n);
        if (copy) memcpy(copy, src, n);
    }
    user32_CloseClipboard();
    if (!copy) return src ? E_OUTOFMEMORY : DV_E_FORMATETC;
    m->tymed = TYMED_HGLOBAL;
    m->h = copy;
    m->release = NULL;
    return S_OK;
}

static WINAPI HRESULT cd_QueryGetData(struct obj *o, const struct formatetc *f)
{
    return clip_check(f);
}

static WINAPI HRESULT cd_GetCanonicalFormatEtc(struct obj *o, const struct formatetc *in, struct formatetc *out)
{
    if (!out) return E_INVALIDARG;
    if (in) *out = *in;
    out->ptd = NULL;
    return 0x00040130;          /* DATA_S_SAMEFORMATETC */
}

static WINAPI HRESULT cd_EnumFormatEtc(struct obj *o, DWORD dir, struct fmt_enum **out)
{
    if (!out) return E_POINTER;
    if (dir != 1 /* DATADIR_GET */) {
        *out = NULL;
        return E_NOTIMPL;
    }
    struct formatetc f[4];
    *out = fmt_enum_new(f, clip_formats(f));
    return *out ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT cd_DAdvise(struct obj *o, void *f, DWORD adv, void *sink, DWORD *conn)
{
    return OLE_E_ADVISENOTSUPPORTED;
}

static const struct guid *const clip_data_iids[] = {&IID_IDataObject, NULL};
static const void *const clip_data_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, cd_GetData, o_notimpl /* GetDataHere */, cd_QueryGetData,
    cd_GetCanonicalFormatEtc, o_notimpl /* SetData */, cd_EnumFormatEtc, cd_DAdvise,
    cd_DAdvise /* DUnadvise */, cd_DAdvise /* EnumDAdvise */,
};

/* ---- the OLE clipboard ---- */

static pthread_mutex_t clip_lock = PTHREAD_MUTEX_INITIALIZER;
static void *clip_held;         /* the IDataObject last put there, held */
static DWORD clip_seq;          /* the clipboard's sequence number then */

typedef HRESULT(WINAPI *getdata_fn)(void *, const struct formatetc *, struct stgmedium *);

/* render: ask the data object for its text and put it on the clipboard */
static HRESULT clip_render(void *data)
{
    if (!user32_OpenClipboard(NULL)) return CLIPBRD_E_CANT_OPEN;
    user32_EmptyClipboard();
    static const uint16_t want[] = {CF_UNICODETEXT, CF_TEXT};
    for (int i = 0; data && i < 2; i++) {
        struct formatetc f = {want[i], NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        struct stgmedium m = {0};
        if (((getdata_fn)VT(data)[3])(data, &f, &m) != S_OK) continue;
        if (m.tymed == TYMED_HGLOBAL && m.h) {
            SIZE_T n = k32_GlobalSize(m.h);
            void *copy = k32_GlobalAlloc(0x42, n);
            if (copy) {
                memcpy(copy, m.h, n);
                user32_SetClipboardData(want[i], copy);
            }
        }
        ole32_ReleaseStgMedium(&m);
        break;                  /* the text in one form is enough: user32 serves both */
    }
    user32_CloseClipboard();
    return S_OK;
}

WINAPI HRESULT ole32_OleSetClipboard(void *data)
{
    HRESULT r = clip_render(data);
    if (r != S_OK) return r;
    pthread_mutex_lock(&clip_lock);
    void *old = clip_held;
    clip_held = data;
    com_addref(data);
    clip_seq = user32_GetClipboardSequenceNumber();
    pthread_mutex_unlock(&clip_lock);
    com_release(old);
    return S_OK;
}

WINAPI HRESULT ole32_OleGetClipboard(void **out)
{
    if (!out) return E_INVALIDARG;
    pthread_mutex_lock(&clip_lock);
    if (clip_held && clip_seq == user32_GetClipboardSequenceNumber()) {
        *out = clip_held;
        com_addref(clip_held);
        pthread_mutex_unlock(&clip_lock);
        return S_OK;
    }
    pthread_mutex_unlock(&clip_lock);
    struct obj *o = calloc(1, sizeof *o);
    if (!o) return E_OUTOFMEMORY;
    obj_init(o, clip_data_vt, clip_data_iids, plain_destroy);
    *out = o;
    return S_OK;
}

WINAPI HRESULT ole32_OleIsCurrentClipboard(void *data)
{
    pthread_mutex_lock(&clip_lock);
    int cur = data && data == clip_held && clip_seq == user32_GetClipboardSequenceNumber();
    pthread_mutex_unlock(&clip_lock);
    return cur ? S_OK : S_FALSE;
}

/* OleFlushClipboard: the data stays on the clipboard (it already went
 * there as text), the object is let go */
WINAPI HRESULT ole32_OleFlushClipboard(void)
{
    pthread_mutex_lock(&clip_lock);
    void *old = clip_held;
    clip_held = NULL;
    pthread_mutex_unlock(&clip_lock);
    com_release(old);
    return S_OK;
}

/* ---- IStream in memory ---- */

struct mstream {
    struct obj o;
    pthread_mutex_t lock;
    uint8_t *data;              /* a GlobalAlloc block: GetHGlobalFromStream hands it out */
    uint64_t size, pos;
    int free_on_release;
};

static const struct guid *const mstream_iids[] = {&IID_ISequentialStream, &IID_IStream, NULL};
static const void *const mstream_vt[];

static void mstream_destroy(struct obj *o)
{
    struct mstream *s = (struct mstream *)o;
    if (s->free_on_release) k32_GlobalFree(s->data);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

static int mstream_grow(struct mstream *s, uint64_t need)
{
    SIZE_T cap = s->data ? k32_GlobalSize(s->data) : 0;
    if (need <= cap) return 1;
    SIZE_T ncap = cap ? cap : 64;
    while (ncap < need) ncap *= 2;
    uint8_t *d = k32_GlobalAlloc(0x40, ncap);
    if (!d) return 0;
    if (s->data) memcpy(d, s->data, s->size);
    /* a block the caller gave and still owns is not ours to free */
    if (s->data && s->free_on_release) k32_GlobalFree(s->data);
    s->data = d;
    s->free_on_release = 1;
    return 1;
}

static WINAPI HRESULT ms_Read(struct mstream *s, void *buf, ULONG n, ULONG *got)
{
    if (!buf) return STG_E_INVALIDPOINTER;
    pthread_mutex_lock(&s->lock);
    uint64_t k = s->pos < s->size ? s->size - s->pos : 0;
    if (k > n) k = n;
    memcpy(buf, s->data + s->pos, k);
    s->pos += k;
    pthread_mutex_unlock(&s->lock);
    if (got) *got = (ULONG)k;
    return k == n ? S_OK : S_FALSE;
}

static WINAPI HRESULT ms_Write(struct mstream *s, const void *buf, ULONG n, ULONG *put)
{
    if (!buf) return STG_E_INVALIDPOINTER;
    pthread_mutex_lock(&s->lock);
    if (!mstream_grow(s, s->pos + n)) {
        pthread_mutex_unlock(&s->lock);
        return E_OUTOFMEMORY;
    }
    if (s->pos > s->size) memset(s->data + s->size, 0, s->pos - s->size);
    memcpy(s->data + s->pos, buf, n);
    s->pos += n;
    if (s->pos > s->size) s->size = s->pos;
    pthread_mutex_unlock(&s->lock);
    if (put) *put = n;
    return S_OK;
}

static WINAPI HRESULT ms_Seek(struct mstream *s, int64_t off, DWORD origin, uint64_t *newpos)
{
    pthread_mutex_lock(&s->lock);
    int64_t base = origin == 0 ? 0 : origin == 1 ? (int64_t)s->pos : origin == 2 ? (int64_t)s->size : -1;
    if (base < 0 || base + off < 0) {
        pthread_mutex_unlock(&s->lock);
        return STG_E_INVALIDFUNCTION;
    }
    s->pos = (uint64_t)(base + off);
    if (newpos) *newpos = s->pos;
    pthread_mutex_unlock(&s->lock);
    return S_OK;
}

static WINAPI HRESULT ms_SetSize(struct mstream *s, uint64_t n)
{
    pthread_mutex_lock(&s->lock);
    int ok = mstream_grow(s, n);
    if (ok && n > s->size) memset(s->data + s->size, 0, n - s->size);
    if (ok) s->size = n;
    pthread_mutex_unlock(&s->lock);
    return ok ? S_OK : E_OUTOFMEMORY;
}

typedef HRESULT(WINAPI *write_fn)(void *, const void *, ULONG, ULONG *);

static WINAPI HRESULT ms_CopyTo(struct mstream *s, void *to, uint64_t n, uint64_t *nread, uint64_t *nwritten)
{
    if (!to) return STG_E_INVALIDPOINTER;
    pthread_mutex_lock(&s->lock);
    uint64_t k = s->pos < s->size ? s->size - s->pos : 0;
    if (k > n) k = n;
    uint64_t done = 0;
    HRESULT r = S_OK;
    while (done < k) {
        ULONG chunk = k - done > 0x40000000 ? 0x40000000 : (ULONG)(k - done), w = 0;
        r = ((write_fn)VT(to)[4])(to, s->data + s->pos + done, chunk, &w);
        done += w;
        if (r != S_OK || w < chunk) break;
    }
    s->pos += k;
    pthread_mutex_unlock(&s->lock);
    if (nread) *nread = k;
    if (nwritten) *nwritten = done;
    return r;
}

static WINAPI HRESULT ms_Commit(struct mstream *s, DWORD flags)
{
    return S_OK;
}

static WINAPI HRESULT ms_Lock(struct mstream *s, uint64_t off, uint64_t n, DWORD type)
{
    return STG_E_INVALIDFUNCTION;
}

struct statstg {
    WCHAR *name;
    DWORD type;
    uint64_t size;
    uint64_t mtime, ctime, atime;
    DWORD mode, locks;
    struct guid clsid;
    DWORD state, reserved;
};

static WINAPI HRESULT ms_Stat(struct mstream *s, struct statstg *st, DWORD flags)
{
    if (!st) return STG_E_INVALIDPOINTER;
    memset(st, 0, sizeof *st);
    st->type = 2;               /* STGTY_STREAM */
    pthread_mutex_lock(&s->lock);
    st->size = s->size;
    pthread_mutex_unlock(&s->lock);
    st->mode = 2;               /* STGM_READWRITE */
    return S_OK;
}

static struct mstream *mstream_new(void *h, int free_on_release);

static WINAPI HRESULT ms_Clone(struct mstream *s, struct mstream **out)
{
    if (!out) return STG_E_INVALIDPOINTER;
    /* a clone shares the bytes on Windows; here it gets a copy */
    pthread_mutex_lock(&s->lock);
    struct mstream *c = mstream_new(NULL, 1);
    if (c && s->size && !mstream_grow(c, s->size)) {
        com_release(c);
        c = NULL;
    }
    if (c) {
        memcpy(c->data, s->data, s->size);
        c->size = s->size;
        c->pos = s->pos;
    }
    pthread_mutex_unlock(&s->lock);
    *out = c;
    return c ? S_OK : E_OUTOFMEMORY;
}

static const void *const mstream_vt[] = {
    o_QueryInterface, o_AddRef, o_Release, ms_Read, ms_Write, ms_Seek, ms_SetSize, ms_CopyTo,
    ms_Commit, ms_Commit /* Revert */, ms_Lock, ms_Lock /* UnlockRegion */, ms_Stat, ms_Clone,
};

static struct mstream *mstream_new(void *h, int free_on_release)
{
    struct mstream *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    obj_init(&s->o, mstream_vt, mstream_iids, mstream_destroy);
    pthread_mutex_init(&s->lock, NULL);
    s->data = h;
    s->size = h ? k32_GlobalSize(h) : 0;
    s->free_on_release = free_on_release;
    return s;
}

/* CreateStreamOnHGlobal: a stream over a block; with no block it makes
 * its own.  The stream's size starts as the block's size. */
WINAPI HRESULT ole32_CreateStreamOnHGlobal(void *h, BOOL delete_on_release, void **out)
{
    if (!out) return E_INVALIDARG;
    struct mstream *s = mstream_new(h, h ? delete_on_release : 1);
    *out = s;
    return s ? S_OK : E_OUTOFMEMORY;
}

WINAPI HRESULT ole32_GetHGlobalFromStream(void *stream, void **h)
{
    if (!stream || !h) return E_INVALIDARG;
    struct obj *o = stream;
    if (o->vt != (const void *const *)mstream_vt) return E_INVALIDARG;
    *h = ((struct mstream *)o)->data;
    return S_OK;
}

WINAPI HRESULT ole32_StgCreateStorageEx(const WCHAR *name, DWORD mode, DWORD fmt, DWORD attrs, void *opts,
                                        void *sd, const struct guid *iid, void **out)
{
    if (out) *out = NULL;
    return STG_E_INVALIDFUNCTION;
}

/* ---- GUIDs as strings ---- */

static HRESULT guid_string(const void *g, WCHAR **out)
{
    if (!out) return E_INVALIDARG;
    *out = ole32_CoTaskMemAlloc(39 * sizeof(WCHAR));
    if (!*out) return E_OUTOFMEMORY;
    ole32_StringFromGUID2(g, *out, 39);
    return S_OK;
}

WINAPI HRESULT ole32_StringFromCLSID(const void *clsid, WCHAR **out)
{
    return guid_string(clsid, out);
}

WINAPI HRESULT ole32_StringFromIID(const void *iid, WCHAR **out)
{
    return guid_string(iid, out);
}

/* ---- PROPVARIANT ---- */

#define VT_BSTR 8
#define VT_DISPATCH 9
#define VT_UNKNOWN 13
#define VT_LPSTR 30
#define VT_LPWSTR 31
#define VT_BLOB 65
#define VT_STREAM 66
#define VT_CLSID 72
#define VT_CF 71
#define VT_VECTOR 0x1000

WINAPI HRESULT ole32_PropVariantClear(void *pv)
{
    if (!pv) return S_OK;
    uint16_t vt = *(uint16_t *)pv;
    void **val = (void **)((uint8_t *)pv + 8);
    switch (vt) {
    case VT_BSTR:
        oleaut32_SysFreeString(*val);
        break;
    case VT_DISPATCH:
    case VT_UNKNOWN:
    case VT_STREAM:
        com_release(*val);
        break;
    case VT_LPSTR:
    case VT_LPWSTR:
    case VT_CLSID:
        ole32_CoTaskMemFree(*val);
        break;
    case VT_BLOB:
        ole32_CoTaskMemFree(*(void **)((uint8_t *)pv + 16));   /* cbSize, then pBlobData */
        break;
    default:
        if (vt & VT_VECTOR) {
            /* a counted array: the strings in it, then the array */
            ULONG n = *(ULONG *)((uint8_t *)pv + 8);
            void **elems = *(void ***)((uint8_t *)pv + 16);
            uint16_t base = vt & 0xfff;
            for (ULONG i = 0; elems && i < n; i++) {
                if (base == VT_LPWSTR || base == VT_LPSTR) ole32_CoTaskMemFree(elems[i]);
                else if (base == VT_BSTR) oleaut32_SysFreeString(elems[i]);
            }
            ole32_CoTaskMemFree(elems);
        }
        break;
    }
    memset(pv, 0, 24);
    return S_OK;
}

/* ---- COM odds and ends ---- */

/* CoGetCallerTID: every call here comes from this process's own thread */
WINAPI HRESULT ole32_CoGetCallerTID(DWORD *tid)
{
    if (!tid) return E_INVALIDARG;
    *tid = k32_GetCurrentThreadId();
    return S_OK;
}

/* CoRegisterChannelHook: no calls cross apartments here, so a hook has
 * nothing to see */
WINAPI HRESULT ole32_CoRegisterChannelHook(const struct guid *ext, void *hook)
{
    return S_OK;
}

/* CoCreateFreeThreadedMarshaler: the marshaler's own IUnknown.  Objects
 * are never marshaled between apartments here, so it needs no IMarshal. */
static const void *const ftm_vt[] = {o_QueryInterface, o_AddRef, o_Release};

WINAPI HRESULT ole32_CoCreateFreeThreadedMarshaler(void *outer, void **out)
{
    if (!out) return E_INVALIDARG;
    struct obj *o = calloc(1, sizeof *o);
    if (!o) return E_OUTOFMEMORY;
    obj_init(o, ftm_vt, NULL, plain_destroy);
    *out = o;
    return S_OK;
}

/* RoGetAgileReference: the object itself, given back on Resolve; every
 * apartment here can call it directly */
struct agile {
    struct obj o;
    void *target;
};

static void agile_destroy(struct obj *o)
{
    com_release(((struct agile *)o)->target);
    free(o);
}

static WINAPI HRESULT ag_Resolve(struct agile *a, const struct guid *iid, void **out)
{
    if (!out) return E_POINTER;
    return ((qi_fn)VT(a->target)[0])(a->target, iid, out);
}

static const struct guid *const agile_iids[] = {&IID_IAgileReference, NULL};
static const void *const agile_vt[] = {o_QueryInterface, o_AddRef, o_Release, ag_Resolve};

WINAPI HRESULT ole32_RoGetAgileReference(DWORD options, const struct guid *iid, void *unk, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!unk || !iid) return E_INVALIDARG;
    void *check = NULL;
    HRESULT r = ((qi_fn)VT(unk)[0])(unk, iid, &check);
    if (r != S_OK) return r;
    com_release(check);
    struct agile *a = calloc(1, sizeof *a);
    if (!a) return E_OUTOFMEMORY;
    obj_init(&a->o, agile_vt, agile_iids, agile_destroy);
    a->target = unk;
    com_addref(unk);
    *out = a;
    return S_OK;
}

/* the thread's error object: SetErrorInfo keeps it, GetErrorInfo hands
 * it over and forgets it */
static __thread void *error_info;

WINAPI HRESULT oleaut32_SetErrorInfo(DWORD reserved, void *info)
{
    void *old = error_info;
    error_info = info;
    com_addref(info);
    com_release(old);
    return S_OK;
}

WINAPI HRESULT oleaut32_GetErrorInfo(DWORD reserved, void **out)
{
    if (!out) return E_INVALIDARG;
    *out = error_info;
    error_info = NULL;
    return *out ? S_OK : S_FALSE;
}

/* WindowsCompareStringOrdinal: two HSTRINGs, code unit by code unit */
WINAPI const WCHAR *ole32_WindowsGetStringRawBuffer(void *s, UINT *len);

WINAPI HRESULT ole32_WindowsCompareStringOrdinal(void *a, void *b, int32_t *result)
{
    if (!result) return E_INVALIDARG;
    UINT la, lb;
    const WCHAR *pa = ole32_WindowsGetStringRawBuffer(a, &la), *pb = ole32_WindowsGetStringRawBuffer(b, &lb);
    UINT n = la < lb ? la : lb;
    int r = 0;
    for (UINT i = 0; i < n && !r; i++) r = pa[i] < pb[i] ? -1 : pa[i] > pb[i];
    if (!r) r = la < lb ? -1 : la > lb;
    *result = r;
    return S_OK;
}
