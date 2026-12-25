/*
 * gameio32.c: game sound and input for 32-bit programs.
 *
 * pe32.c passes a 32-bit program's calls to winrun's 64-bit functions by
 * a signature per function; this file has the signatures of winmm,
 * DirectSound, XAudio2, WASAPI, XInput and DirectInput, and the
 * functions that cannot simply be passed on: those that write a handle
 * or an object back, read structures with pointers in them, or call the
 * program back.  The objects themselves (sound buffers, voices, devices)
 * are the 64-bit ones; a 32-bit program holds a small object below
 * 4 GiB whose vtable is 32-bit stubs into the functions here, and each
 * of those converts its arguments and calls the 64-bit method.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "com.h"
#include "pe32.h"
#include "w64.h"

#define W __attribute__((ms_abi))

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);

static void *p32(uint64_t v) { return (void *)(uintptr_t)(uint32_t)v; }
static uint64_t sx(uint64_t v) { return (uint64_t)(int64_t)(int32_t)(uint32_t)v; }   /* a handle */

/* ---- winmm ---- */

typedef UINT MMRESULT;
MMRESULT winmm_wave_open(void **out, UINT dev, const void *fmt, uint64_t cb, uint64_t inst, DWORD flags, int abi32);
MMRESULT winmm_wave_prepare(void *h, void *hdr, UINT size, int abi32);
MMRESULT winmm_wave_unprepare(void *h, void *hdr, UINT size, int abi32);
MMRESULT winmm_wave_write(void *h, void *hdr, UINT size, int abi32);
WINAPI UINT winmm_timeSetEvent(UINT delay, UINT resolution, void *cb, uint64_t user, UINT flags);

#define CALLBACK_TYPEMASK 0x70000
#define CALLBACK_WINDOW 0x10000
#define CALLBACK_EVENT 0x50000

static uint32_t W w32_waveOutOpen(uint64_t out, uint64_t dev, uint64_t fmt, uint64_t cb, uint64_t inst, uint64_t flags)
{
    void *h = NULL;
    uint32_t type = (uint32_t)flags & CALLBACK_TYPEMASK;
    if (type == CALLBACK_WINDOW || type == CALLBACK_EVENT) cb = sx(cb);
    else cb = (uint32_t)cb;
    MMRESULT r = winmm_wave_open((uint32_t)out ? &h : NULL, (UINT)dev, p32(fmt), cb, (uint32_t)inst, (DWORD)flags, 1);
    if (!r && (uint32_t)out) *(uint32_t *)p32(out) = (uint32_t)(uintptr_t)h;
    return r;
}

static uint32_t W w32_waveOutPrepareHeader(uint64_t h, uint64_t hdr, uint64_t n)
{
    return winmm_wave_prepare(p32(h), p32(hdr), (UINT)n, 1);
}

static uint32_t W w32_waveOutUnprepareHeader(uint64_t h, uint64_t hdr, uint64_t n)
{
    return winmm_wave_unprepare(p32(h), p32(hdr), (UINT)n, 1);
}

static uint32_t W w32_waveOutWrite(uint64_t h, uint64_t hdr, uint64_t n)
{
    return winmm_wave_write(p32(h), p32(hdr), (UINT)n, 1);
}

/* timeSetEvent: winrun's timer calls a 64-bit bridge, which calls the
 * program's function (an event handle goes as it is) */
#define TIME_CALLBACK_EVENT_SET 0x10
#define TIME_CALLBACK_EVENT_PULSE 0x20

struct tbridge {
    uint32_t fn, user;
};

static WINAPI void timer_bridge(UINT id, UINT msg, uint64_t user, uint64_t a, uint64_t b)
{
    const struct tbridge *t = (const struct tbridge *)(uintptr_t)user;
    uint32_t args[5] = { id, msg, t->user, (uint32_t)a, (uint32_t)b };
    pe32_run32(t->fn, args, 5);
}

static uint32_t W w32_timeSetEvent(uint64_t delay, uint64_t res, uint64_t cb, uint64_t user, uint64_t flags)
{
    if ((uint32_t)flags & (TIME_CALLBACK_EVENT_SET | TIME_CALLBACK_EVENT_PULSE))
        return winmm_timeSetEvent((UINT)delay, (UINT)res, (void *)(uintptr_t)sx(cb), (uint32_t)user, (UINT)flags);
    struct tbridge *t = malloc(sizeof *t);         /* kept: the timer may fire until it is killed */
    if (!t) return 0;
    t->fn = (uint32_t)cb;
    t->user = (uint32_t)user;
    UINT id = winmm_timeSetEvent((UINT)delay, (UINT)res, (void *)timer_bridge, (uint64_t)(uintptr_t)t, (UINT)flags);
    if (!id) free(t);
    return id;
}


/* ---- objects for 32-bit programs ----
 * A 32-bit program's interface pointer is a 16-byte stand-in below
 * 4 GiB: its vtable (32-bit stubs), a mark, and the 64-bit interface.
 * Each object keeps its stand-ins (com.h), so the same interface gives
 * the same pointer and they go with the object.  A method without a
 * function of its own here is passed on by its place in the vtable: the
 * 32-bit arguments as they are (pointers below 4 GiB are good 64-bit
 * pointers too; floats go in both registers, see pe32_callms). */

uint64_t pe32_callms(void *fn, const uint64_t *a, uint64_t *x0);

struct o32 {
    uint32_t vt, mark;
    void *iface;
};

#define O32_MARK 0x4f43334au

struct m32 {
    const char *sig;
    void *fn;               /* NULL: passed on */
};

struct iface32 {
    const char *name;
    const struct m32 *m;
    int n;
    uint32_t vt;            /* made the first time */
};

static pthread_mutex_t o32_lock = PTHREAD_MUTEX_INITIALIZER;

static void *unwrap(uint64_t p)
{
    const struct o32 *w = p32(p);
    return w && w->mark == O32_MARK ? w->iface : NULL;
}

#define FWD(i)                                                                                                       \
    static uint64_t W fwd##i(uint64_t t, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, \
                             uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12,          \
                             uint64_t a13)                                                                           \
    {                                                                                                                \
        void *o = unwrap(t);                                                                                         \
        uint64_t a[14] = { (uint64_t)(uintptr_t)o, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13 }, x0;     \
        return o ? pe32_callms((*(void *const *const *)o)[i], a, &x0) : 0x80004003u;                                \
    }
FWD(0) FWD(1) FWD(2) FWD(3) FWD(4) FWD(5) FWD(6) FWD(7) FWD(8) FWD(9) FWD(10) FWD(11) FWD(12) FWD(13) FWD(14)
FWD(15) FWD(16) FWD(17) FWD(18) FWD(19) FWD(20) FWD(21) FWD(22) FWD(23) FWD(24) FWD(25) FWD(26) FWD(27) FWD(28)
FWD(29) FWD(30) FWD(31) FWD(32) FWD(33) FWD(34) FWD(35) FWD(36) FWD(37) FWD(38) FWD(39)
static void *const fwds[] = {
    fwd0, fwd1, fwd2, fwd3, fwd4, fwd5, fwd6, fwd7, fwd8, fwd9, fwd10, fwd11, fwd12, fwd13, fwd14, fwd15, fwd16,
    fwd17, fwd18, fwd19, fwd20, fwd21, fwd22, fwd23, fwd24, fwd25, fwd26, fwd27, fwd28, fwd29, fwd30, fwd31, fwd32,
    fwd33, fwd34, fwd35, fwd36, fwd37, fwd38, fwd39,
};

static struct iface32 *iface_named(const char *name);

/* the stand-in for a 64-bit interface of one of com.h's objects */
static uint32_t wrap(void *iface)
{
    if (!iface) return 0;
    struct comobj *o = com_obj(iface);
    int k = com_index(iface);
    pthread_mutex_lock(&o32_lock);
    if (!o->wrap32[k]) {
        struct iface32 *d = iface_named(com_name32(iface));
        if (!d) w64_die("32비트 인터페이스 %s를 모릅니다", "no 32-bit interface %s", com_name32(iface));
        if (!d->vt) {
            uint32_t *vt = h32_alloc(4u * (uint32_t)d->n, 1);
            for (int i = 0; vt && i < d->n; i++)
                if (!(vt[i] = pe32_stub(d->name, d->m[i].sig, d->m[i].fn ? d->m[i].fn : fwds[i])))
                    w64_die("32비트 메서드를 만들 자리가 없습니다 (%s)", "no room for 32-bit methods (%s)", d->name);
            d->vt = (uint32_t)(uintptr_t)vt;
        }
        struct o32 *w = h32_alloc(sizeof *w, 1);
        if (w && d->vt) {
            w->vt = d->vt;
            w->mark = O32_MARK;
            w->iface = iface;
            o->wrap32[k] = (uint32_t)(uintptr_t)w;
        }
    }
    uint32_t r = o->wrap32[k];
    pthread_mutex_unlock(&o32_lock);
    return r;
}

/* an interface written back: the 64-bit one in, the stand-in out */
static uint32_t put_iface(uint64_t out, HRESULT r, void *iface)
{
    if ((uint32_t)out) *(uint32_t *)p32(out) = r >= 0 ? wrap(iface) : 0;
    return (uint32_t)r;
}

typedef HRESULT (WINAPI *qi_fn)(void *, const void *, void **);

static uint64_t W o32_qi(uint64_t t, uint64_t iid, uint64_t out)
{
    void *o = unwrap(t), *r = NULL;
    if (!o) return (uint32_t)E_POINTER;
    if (!(uint32_t)out) return (uint32_t)E_POINTER;
    HRESULT h = ((qi_fn)(*(void *const *const *)o)[0])(o, p32(iid), &r);
    return put_iface(out, h, r);
}

/* the methods of IUnknown, first in every vtable */
#define UNK32 { "ppp", (void *)o32_qi }, { "p", NULL }, { "p", NULL }

/* CoCreateInstance for 32-bit programs (pe32.c) */
uint32_t gio32_create(uint64_t clsid, uint64_t iid, uint64_t out)
{
    void *r = NULL;
    HRESULT h = gameio_create(p32(clsid), p32(iid), &r);
    return put_iface(out, h, r);
}

/* ---- DirectSound ---- */

struct dsbdesc {
    DWORD size, flags, bytes, reserved;
    const void *wfx;
    struct guid algo;
};

struct dsnotify {
    DWORD off;
    HANDLE ev;
};

HRESULT dsound_create_buffer(void *t, const struct dsbdesc *desc, void **out, void *outer);
HRESULT dsound_set_notify(void *t, DWORD n, const struct dsnotify *pos);
WINAPI HRESULT dsound_DirectSoundCreate8(const void *guid, void **out, void *outer);
extern const struct guid dsound_device_guid;

static uint32_t W ds32_create(uint64_t guid, uint64_t out, uint64_t outer)
{
    void *r = NULL;
    HRESULT h = dsound_DirectSoundCreate8(p32(guid), &r, p32(outer));
    return put_iface(out, h, r);
}

/* DSBUFFERDESC: the format pointer at 16, the 3D algorithm at 20 (36 bytes) */
static uint64_t W ds32_createbuffer(uint64_t t, uint64_t desc, uint64_t out, uint64_t outer)
{
    const uint32_t *d = p32(desc);
    if (!d) return (uint32_t)E_INVALIDARG;
    struct dsbdesc d64 = { d[0] == 36 ? (DWORD)sizeof d64 : d[0], d[1], d[2], d[3], p32(d[4]), { 0 } };
    if (d[0] >= 36) memcpy(&d64.algo, d + 5, 16);
    void *r = NULL;
    HRESULT h = dsound_create_buffer(unwrap(t), &d64, &r, p32(outer));
    return put_iface(out, h, r);
}

typedef HRESULT (WINAPI *dup_fn)(void *, void *, void **);

static uint64_t W ds32_duplicate(uint64_t t, uint64_t orig, uint64_t out)
{
    void *o = unwrap(t), *r = NULL;
    HRESULT h = ((dup_fn)(*(void *const *const *)o)[5])(o, unwrap(orig), &r);
    return put_iface(out, h, r);
}

typedef HRESULT (WINAPI *lock_fn)(void *, DWORD, DWORD, void **, DWORD *, void **, DWORD *, DWORD);

static uint64_t W dsb32_lock(uint64_t t, uint64_t off, uint64_t bytes, uint64_t pp1, uint64_t pn1, uint64_t pp2,
                             uint64_t pn2, uint64_t flags)
{
    void *o = unwrap(t), *a = NULL, *b = NULL;
    HRESULT h = ((lock_fn)(*(void *const *const *)o)[11])(o, (DWORD)off, (DWORD)bytes, (uint32_t)pp1 ? &a : NULL,
                                                         p32(pn1), (uint32_t)pp2 ? &b : NULL, p32(pn2), (DWORD)flags);
    if ((uint32_t)pp1) *(uint32_t *)p32(pp1) = (uint32_t)(uintptr_t)a;
    if ((uint32_t)pp2) *(uint32_t *)p32(pp2) = (uint32_t)(uintptr_t)b;
    return (uint32_t)h;
}

static uint64_t W dsb32_getobject(uint64_t t, uint64_t guid, uint64_t i, uint64_t iid, uint64_t out)
{
    if ((uint32_t)out) *(uint32_t *)p32(out) = 0;
    return 0x88781161u;                                 /* DSERR_OBJECTNOTFOUND */
}

/* DSBPOSITIONNOTIFY: 8 bytes, the event a 32-bit handle */
static uint64_t W dsn32_set(uint64_t t, uint64_t n, uint64_t pos)
{
    const uint32_t *p = p32(pos);
    uint32_t k = (uint32_t)n;
    if (k > 100000) return (uint32_t)E_INVALIDARG;
    struct dsnotify *a = k ? malloc(k * sizeof *a) : NULL;
    if (k && (!a || !p)) {
        free(a);
        return (uint32_t)E_INVALIDARG;
    }
    for (uint32_t i = 0; i < k; i++) a[i] = (struct dsnotify){ p[2 * i], (HANDLE)(uintptr_t)sx(p[2 * i + 1]) };
    HRESULT h = dsound_set_notify(unwrap(t), k, a);
    free(a);
    return (uint32_t)h;
}

/* DirectSoundEnumerate: the callback is the program's, with its strings below 4 GiB */
static uint32_t W ds32_enumerate(uint64_t cb, uint64_t ctx, int wide)
{
    static uint8_t *low;
    if (!(uint32_t)cb) return (uint32_t)E_INVALIDARG;
    pthread_mutex_lock(&o32_lock);
    if (!low && (low = h32_alloc(256, 1))) {
        memcpy(low, &dsound_device_guid, 16);
        const char *s[3] = { "Primary Sound Driver", "Ditto sound", "ditto.drv" };
        for (int i = 0; i < 3; i++) {
            memcpy(low + 16 + 32 * i, s[i], strlen(s[i]) + 1);
            WCHAR *w = (WCHAR *)(low + 112 + 48 * i);
            for (int j = 0; s[i][j]; j++) w[j] = (WCHAR)s[i][j];
        }
    }
    pthread_mutex_unlock(&o32_lock);
    if (!low) return (uint32_t)E_OUTOFMEMORY;
    uint32_t base = (uint32_t)(uintptr_t)low, str = wide ? base + 112 : base + 16, step = wide ? 48 : 32;
    uint32_t none = wide ? base + 112 + 46 : base + 16 + 31;     /* an empty string */
    uint32_t a[4] = { 0, str, none, (uint32_t)ctx };
    if (pe32_run32((uint32_t)cb, a, 4)) {
        uint32_t b[4] = { base, str + step, str + 2 * step, (uint32_t)ctx };
        pe32_run32((uint32_t)cb, b, 4);
    }
    return 0;
}

static uint32_t W ds32_enumerateA(uint64_t cb, uint64_t ctx) { return ds32_enumerate(cb, ctx, 0); }
static uint32_t W ds32_enumerateW(uint64_t cb, uint64_t ctx) { return ds32_enumerate(cb, ctx, 1); }

static uint32_t W ds32_nocapture(uint64_t guid, uint64_t out, uint64_t outer)
{
    if ((uint32_t)out) *(uint32_t *)p32(out) = 0;
    return 0x88780078u;                                 /* DSERR_NODRIVER */
}

static const struct m32 m_ds8[] = {
    UNK32, { "pppp", (void *)ds32_createbuffer }, { "pp", NULL }, { "ppp", (void *)ds32_duplicate }, { "phu", NULL },
    { "p", NULL }, { "pp", NULL }, { "pu", NULL }, { "pp", NULL }, { "pp", NULL },
};
static const struct m32 m_dsb8[] = {
    UNK32, { "pp", NULL }, { "ppp", NULL }, { "ppup", NULL }, { "pp", NULL }, { "pp", NULL }, { "pp", NULL },
    { "pp", NULL }, { "ppp", NULL }, { "puuppppu", (void *)dsb32_lock }, { "puuu", NULL }, { "pu", NULL },
    { "pp", NULL }, { "pi", NULL }, { "pi", NULL }, { "pu", NULL }, { "p", NULL }, { "ppupu", NULL }, { "p", NULL },
    { "pupp", NULL }, { "puup", NULL }, { "ppupp", (void *)dsb32_getobject },
};
static const struct m32 m_dsn[] = { UNK32, { "pup", (void *)dsn32_set } };
static const struct m32 m_ds3db[] = {
    UNK32, { "pp", NULL }, { "ppp", NULL }, { "pp", NULL }, { "pp", NULL }, { "pp", NULL }, { "pp", NULL },
    { "pp", NULL }, { "pp", NULL }, { "pp", NULL }, { "ppu", NULL }, { "puuu", NULL }, { "pfffu", NULL },
    { "piu", NULL }, { "pfu", NULL }, { "pfu", NULL }, { "puu", NULL }, { "pfffu", NULL }, { "pfffu", NULL },
};
static const struct m32 m_ds3dl[] = {
    UNK32, { "pp", NULL }, { "pp", NULL }, { "pp", NULL }, { "ppp", NULL }, { "pp", NULL }, { "pp", NULL },
    { "pp", NULL }, { "ppu", NULL }, { "pfu", NULL }, { "pfu", NULL }, { "pffffffu", NULL }, { "pfffu", NULL },
    { "pfu", NULL }, { "pfffu", NULL }, { "p", NULL },
};

/* ---- XAudio2 ----
 * Its structures are packed; in 32 bits their pointers are 4 bytes, and
 * a voice (not a COM object, but a stand-in like one) is turned back
 * into the 64-bit one wherever it is passed. */

#pragma pack(push, 1)
struct xsd64 { uint32_t flags; void *voice; };
struct xsends64 { uint32_t n; const struct xsd64 *p; };
struct xchain64 { uint32_t n; const void *p; };
struct xbuf64 { uint32_t flags, bytes; const void *data; uint32_t pb, pl, lb, ll, lc; void *ctx; };
struct xstate64 { void *ctx; uint32_t queued; uint64_t samples; };
#pragma pack(pop)

#define VTFN(o, i) ((*(void *const *const *)(o))[i])

/* XAUDIO2_VOICE_SENDS {count, pointer} of {flags, voice}: into s and d */
static const struct xsends64 *sends64(uint64_t p, struct xsends64 *s, struct xsd64 *d)
{
    const uint32_t *x = p32(p);
    if (!x) return NULL;
    const uint32_t *e = p32(x[1]);
    for (uint32_t i = 0; e && i < x[0] && i < 16; i++) d[i] = (struct xsd64){ e[2 * i], unwrap(e[2 * i + 1]) };
    *s = (struct xsends64){ x[0], e ? d : NULL };
    return s;
}

/* XAUDIO2_EFFECT_CHAIN: only its count is read */
static const struct xchain64 *chain64(uint64_t p, struct xchain64 *c)
{
    const uint32_t *x = p32(p);
    if (!x) return NULL;
    *c = (struct xchain64){ x[0], NULL };
    return c;
}

static float f32(uint64_t bits)
{
    float f;
    uint32_t b = (uint32_t)bits;
    memcpy(&f, &b, 4);
    return f;
}

typedef HRESULT (WINAPI *xsrc_fn)(void *, void **, const void *, uint32_t, float, void *, const void *, const void *);
typedef HRESULT (WINAPI *xsub_fn)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t, const void *, const void *);
typedef HRESULT (WINAPI *xmaster_fn)(void *, void **, uint32_t, uint32_t, uint32_t, const void *, const void *, uint32_t);
typedef HRESULT (WINAPI *xmaster27_fn)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t, const void *);

static uint32_t xa32_source(int at, uint64_t t, uint64_t out, uint64_t wfx, uint64_t flags, uint64_t ratio, uint64_t cb,
                            uint64_t sends, uint64_t chain)
{
    void *o = unwrap(t), *r = NULL;
    struct xsends64 s;
    struct xsd64 d[16];
    struct xchain64 c;
    HRESULT h = ((xsrc_fn)VTFN(o, at))(o, &r, p32(wfx), (uint32_t)flags, f32(ratio), p32(cb), sends64(sends, &s, d),
                                      chain64(chain, &c));
    return put_iface(out, h, r);
}
static uint64_t W xa32_source29(uint64_t t, uint64_t out, uint64_t wfx, uint64_t flags, uint64_t ratio, uint64_t cb,
                                uint64_t sends, uint64_t chain)
{
    return xa32_source(5, t, out, wfx, flags, ratio, cb, sends, chain);
}
static uint64_t W xa32_source27(uint64_t t, uint64_t out, uint64_t wfx, uint64_t flags, uint64_t ratio, uint64_t cb,
                                uint64_t sends, uint64_t chain)
{
    return xa32_source(8, t, out, wfx, flags, ratio, cb, sends, chain);
}

static uint32_t xa32_submix(int at, uint64_t t, uint64_t out, uint64_t ch, uint64_t rate, uint64_t flags,
                            uint64_t stage, uint64_t sends, uint64_t chain)
{
    void *o = unwrap(t), *r = NULL;
    struct xsends64 s;
    struct xsd64 d[16];
    struct xchain64 c;
    HRESULT h = ((xsub_fn)VTFN(o, at))(o, &r, (uint32_t)ch, (uint32_t)rate, (uint32_t)flags, (uint32_t)stage,
                                      sends64(sends, &s, d), chain64(chain, &c));
    return put_iface(out, h, r);
}
static uint64_t W xa32_submix29(uint64_t t, uint64_t out, uint64_t ch, uint64_t rate, uint64_t flags, uint64_t stage,
                                uint64_t sends, uint64_t chain)
{
    return xa32_submix(6, t, out, ch, rate, flags, stage, sends, chain);
}
static uint64_t W xa32_submix27(uint64_t t, uint64_t out, uint64_t ch, uint64_t rate, uint64_t flags, uint64_t stage,
                                uint64_t sends, uint64_t chain)
{
    return xa32_submix(9, t, out, ch, rate, flags, stage, sends, chain);
}

static uint64_t W xa32_master29(uint64_t t, uint64_t out, uint64_t ch, uint64_t rate, uint64_t flags, uint64_t dev,
                                uint64_t chain, uint64_t cat)
{
    void *o = unwrap(t), *r = NULL;
    struct xchain64 c;
    HRESULT h = ((xmaster_fn)VTFN(o, 7))(o, &r, (uint32_t)ch, (uint32_t)rate, (uint32_t)flags, p32(dev),
                                        chain64(chain, &c), (uint32_t)cat);
    return put_iface(out, h, r);
}

static uint64_t W xa32_master27(uint64_t t, uint64_t out, uint64_t ch, uint64_t rate, uint64_t flags, uint64_t index,
                                uint64_t chain)
{
    void *o = unwrap(t), *r = NULL;
    struct xchain64 c;
    HRESULT h = ((xmaster27_fn)VTFN(o, 10))(o, &r, (uint32_t)ch, (uint32_t)rate, (uint32_t)flags, (uint32_t)index,
                                           chain64(chain, &c));
    return put_iface(out, h, r);
}

typedef HRESULT (WINAPI *xp_fn)(void *, const void *);
typedef HRESULT (WINAPI *xpp_fn)(void *, const void *, const void *);
typedef HRESULT (WINAPI *xmatrix_fn)(void *, void *, uint32_t, uint32_t, const void *, uint32_t);
typedef HRESULT (WINAPI *xfilter_fn)(void *, void *, const void *, uint32_t);

static uint64_t W xv32_setoutputs(uint64_t t, uint64_t sends)
{
    void *o = unwrap(t);
    struct xsends64 s;
    struct xsd64 d[16];
    return (uint32_t)((xp_fn)VTFN(o, 1))(o, sends64(sends, &s, d));
}

static uint64_t W xv32_seteffects(uint64_t t, uint64_t chain)
{
    void *o = unwrap(t);
    struct xchain64 c;
    return (uint32_t)((xp_fn)VTFN(o, 2))(o, chain64(chain, &c));
}

static uint64_t W xv32_setoutfilter(uint64_t t, uint64_t dest, uint64_t p, uint64_t op)
{
    void *o = unwrap(t);
    return (uint32_t)((xfilter_fn)VTFN(o, 10))(o, unwrap(dest), p32(p), (uint32_t)op);
}

static uint64_t W xv32_getoutfilter(uint64_t t, uint64_t dest, uint64_t p)
{
    void *o = unwrap(t);
    ((xfilter_fn)VTFN(o, 11))(o, unwrap(dest), p32(p), 0);
    return 0;
}

static uint64_t W xv32_setmatrix(uint64_t t, uint64_t dest, uint64_t src, uint64_t dst, uint64_t m, uint64_t op)
{
    void *o = unwrap(t);
    return (uint32_t)((xmatrix_fn)VTFN(o, 16))(o, unwrap(dest), (uint32_t)src, (uint32_t)dst, p32(m), (uint32_t)op);
}

static uint64_t W xv32_getmatrix(uint64_t t, uint64_t dest, uint64_t src, uint64_t dst, uint64_t m)
{
    void *o = unwrap(t);
    ((xmatrix_fn)VTFN(o, 17))(o, unwrap(dest), (uint32_t)src, (uint32_t)dst, p32(m), 0);
    return 0;
}

/* XAUDIO2_BUFFER: 36 bytes in 32 bits, its data and context pointers 4 */
static uint64_t W xs32_submit(uint64_t t, uint64_t buf, uint64_t wma)
{
    void *o = unwrap(t);
    const uint32_t *b = p32(buf);
    if (!b) return (uint32_t)E_INVALIDARG;
    struct xbuf64 x = { b[0], b[1], p32(b[2]), b[3], b[4], b[5], b[6], b[7], p32(b[8]) };
    return (uint32_t)((xpp_fn)VTFN(o, 21))(o, &x, NULL);
}

typedef void (WINAPI *xstate_fn)(void *, struct xstate64 *, uint32_t);

/* XAUDIO2_VOICE_STATE: { context, queued, samples (at 8) } in 32 bits */
static void put_state(uint64_t out, const struct xstate64 *s)
{
    uint8_t *p = p32(out);
    if (!p) return;
    uint32_t c = (uint32_t)(uintptr_t)s->ctx;
    memcpy(p, &c, 4);
    memcpy(p + 4, &s->queued, 4);
    memcpy(p + 8, &s->samples, 8);
}

static uint64_t W xs32_getstate(uint64_t t, uint64_t out, uint64_t flags)
{
    void *o = unwrap(t);
    struct xstate64 s = { 0 };
    const uint8_t *p = p32(out);
    if (p) memcpy(&s.samples, p + 8, 8);
    ((xstate_fn)VTFN(o, 25))(o, &s, (uint32_t)flags);
    put_state(out, &s);
    return 0;
}

static uint64_t W xs32_getstate27(uint64_t t, uint64_t out) { return xs32_getstate(t, out, 0); }

WINAPI HRESULT xaudio2_XAudio2Create(void **out, uint32_t flags, uint32_t processor);
WINAPI HRESULT xaudio2_CreateAudioVolumeMeter(void **out);
WINAPI HRESULT xaudio2_CreateAudioReverb(void **out);
WINAPI HRESULT xapofx_CreateFX(const void *clsid, void **out, const void *init, uint32_t n);
WINAPI HRESULT x3daudio_X3DAudioInitialize(uint32_t mask, float speed, uint8_t *h);
void x3d_calc32(const uint8_t *h, const uint8_t *ls, const uint8_t *em, uint32_t flags, uint8_t *dsp);

static uint32_t W xa32_create(uint64_t out, uint64_t flags, uint64_t proc)
{
    void *r = NULL;
    HRESULT h = xaudio2_XAudio2Create(&r, (uint32_t)flags, (uint32_t)proc);
    return put_iface(out, h, r);
}

static uint32_t W xa32_create4(uint64_t out, uint64_t flags, uint64_t proc, uint64_t ntddi)
{
    return xa32_create(out, flags, proc);
}

static uint32_t W xa32_meter(uint64_t out)
{
    void *r = NULL;
    HRESULT h = xaudio2_CreateAudioVolumeMeter(&r);
    return put_iface(out, h, r);
}

static uint32_t W xa32_reverb(uint64_t out)
{
    void *r = NULL;
    HRESULT h = xaudio2_CreateAudioReverb(&r);
    return put_iface(out, h, r);
}

static uint32_t W xa32_createfx(uint64_t clsid, uint64_t out, uint64_t init, uint64_t n)
{
    void *r = NULL;
    HRESULT h = xapofx_CreateFX(p32(clsid), &r, NULL, 0);
    return put_iface(out, h, r);
}

static uint32_t W x3d32_init(uint64_t mask, uint64_t speed, uint64_t h)
{
    return (uint32_t)x3daudio_X3DAudioInitialize((uint32_t)mask, f32(speed), p32(h));
}

static uint32_t W x3d32_calc(uint64_t h, uint64_t ls, uint64_t em, uint64_t flags, uint64_t dsp)
{
    x3d_calc32(p32(h), p32(ls), p32(em), (uint32_t)flags, p32(dsp));
    return 0;
}

#define XVOICE32                                                                                                 \
    { "pp", NULL }, { "pp", (void *)xv32_setoutputs }, { "pp", (void *)xv32_seteffects }, { "puu", NULL },        \
        { "puu", NULL }, { "pup", NULL }, { "pupuu", NULL }, { "pupu", NULL }, { "ppu", NULL }, { "pp", NULL },  \
        { "pppu", (void *)xv32_setoutfilter }, { "ppp", (void *)xv32_getoutfilter }, { "pfu", NULL },            \
        { "pp", NULL }, { "pupu", NULL }, { "pup", NULL }, { "ppuupu", (void *)xv32_setmatrix },                 \
        { "ppuup", (void *)xv32_getmatrix }, { "p", NULL }
#define XSOURCE32(gsig, gfn)                                                                                    \
    { "puu", NULL }, { "puu", NULL }, { "ppp", (void *)xs32_submit }, { "p", NULL }, { "p", NULL },               \
        { "pu", NULL }, { gsig, (void *)gfn }, { "pfu", NULL }, { "pp", NULL }, { "pu", NULL }

static const struct m32 m_xa29[] = {
    UNK32, { "pp", NULL }, { "pp", NULL }, { "pppufppp", (void *)xa32_source29 },
    { "ppuuuupp", (void *)xa32_submix29 }, { "ppuuuppu", (void *)xa32_master29 }, { "p", NULL }, { "p", NULL },
    { "pu", NULL }, { "pp", NULL }, { "ppp", NULL },
};
static const struct m32 m_xa27[] = {
    UNK32, { "pp", NULL }, { "pup", NULL }, { "puu", NULL }, { "pp", NULL }, { "pp", NULL },
    { "pppufppp", (void *)xa32_source27 }, { "ppuuuupp", (void *)xa32_submix27 },
    { "ppuuuup", (void *)xa32_master27 }, { "p", NULL }, { "p", NULL }, { "pu", NULL }, { "pp", NULL },
    { "ppp", NULL },
};
static const struct m32 m_xsrc[] = { XVOICE32, XSOURCE32("ppu", xs32_getstate) };
static const struct m32 m_xsrc27[] = { XVOICE32, XSOURCE32("pp", xs32_getstate27) };
static const struct m32 m_xsub[] = { XVOICE32 };
static const struct m32 m_xmaster[] = { XVOICE32, { "pp", NULL } };
static const struct m32 m_xapo[] = {
    UNK32, { "pp", NULL }, { "pppp", NULL }, { "pppp", NULL }, { "ppu", NULL }, { "p", NULL }, { "pupup", NULL },
    { "p", NULL }, { "pupupu", NULL }, { "pu", NULL }, { "pu", NULL }, { "p", NULL }, { "p", NULL },
};

/* ---- MMDevice and WASAPI ----
 * Interfaces and memory written back are 4 bytes; the memory itself is
 * below 4 GiB already (audio_alloc).  REFERENCE_TIME arguments are 64-bit
 * ('q'). */

typedef HRESULT (WINAPI *m1o_fn)(void *, void **);
typedef HRESULT (WINAPI *m2o_fn)(void *, uint64_t, void **);
typedef HRESULT (WINAPI *m3o_fn)(void *, uint64_t, uint64_t, void **);
typedef HRESULT (WINAPI *m4o_fn)(void *, uint64_t, uint64_t, uint64_t, void **);

/* method at of t, its last argument an interface written back */
static uint32_t iface_out(uint64_t t, int at, int n, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t out)
{
    void *o = unwrap(t), *r = NULL;
    if (!o) return (uint32_t)E_POINTER;
    HRESULT h = n == 0 ? ((m1o_fn)VTFN(o, at))(o, &r) :
                n == 1 ? ((m2o_fn)VTFN(o, at))(o, a1, &r) :
                n == 2 ? ((m3o_fn)VTFN(o, at))(o, a1, a2, &r) : ((m4o_fn)VTFN(o, at))(o, a1, a2, a3, &r);
    return put_iface(out, h, r);
}

/* the same with a pointer to memory written back */
static uint32_t ptr_out(uint64_t t, int at, int n, uint64_t a1, uint64_t a2, uint64_t out)
{
    void *o = unwrap(t), *r = NULL;
    if (!o) return (uint32_t)E_POINTER;
    HRESULT h = n == 0 ? ((m1o_fn)VTFN(o, at))(o, (uint32_t)out ? &r : NULL) :
                n == 1 ? ((m2o_fn)VTFN(o, at))(o, a1, (uint32_t)out ? &r : NULL) :
                ((m3o_fn)VTFN(o, at))(o, a1, a2, (uint32_t)out ? &r : NULL);
    if ((uint32_t)out) *(uint32_t *)p32(out) = (uint32_t)(uintptr_t)r;
    return (uint32_t)h;
}

static uint64_t W mm32_enum(uint64_t t, uint64_t flow, uint64_t mask, uint64_t out) { return iface_out(t, 3, 2, flow, mask, 0, out); }
static uint64_t W mm32_default(uint64_t t, uint64_t flow, uint64_t role, uint64_t out) { return iface_out(t, 4, 2, flow, role, 0, out); }
static uint64_t W mm32_getdevice(uint64_t t, uint64_t id, uint64_t out) { return iface_out(t, 5, 1, (uintptr_t)p32(id), 0, 0, out); }
static uint64_t W mm32_item(uint64_t t, uint64_t i, uint64_t out) { return iface_out(t, 4, 1, (uint32_t)i, 0, 0, out); }
static uint64_t W mm32_activate(uint64_t t, uint64_t iid, uint64_t ctx, uint64_t params, uint64_t out)
{
    return iface_out(t, 3, 3, (uintptr_t)p32(iid), (uint32_t)ctx, (uintptr_t)p32(params), out);
}
static uint64_t W mm32_openprops(uint64_t t, uint64_t access, uint64_t out) { return iface_out(t, 4, 1, (uint32_t)access, 0, 0, out); }
static uint64_t W mm32_getid(uint64_t t, uint64_t out) { return ptr_out(t, 5, 0, 0, 0, out); }
static uint64_t W ac32_getservice(uint64_t t, uint64_t iid, uint64_t out) { return iface_out(t, 14, 1, (uintptr_t)p32(iid), 0, 0, out); }
static uint64_t W ac32_mixformat(uint64_t t, uint64_t out) { return ptr_out(t, 8, 0, 0, 0, out); }
static uint64_t W ac32_isformat(uint64_t t, uint64_t mode, uint64_t wfx, uint64_t out)
{
    return ptr_out(t, 7, 2, (uint32_t)mode, (uintptr_t)p32(wfx), out);
}
static uint64_t W rc32_getbuffer(uint64_t t, uint64_t n, uint64_t out) { return ptr_out(t, 3, 1, (uint32_t)n, 0, out); }

typedef HRESULT (WINAPI *curperiod_fn)(void *, void **, uint32_t *);
static uint64_t W ac32_curperiod(uint64_t t, uint64_t wfx, uint64_t p)
{
    void *o = unwrap(t), *r = NULL;
    HRESULT h = ((curperiod_fn)VTFN(o, 19))(o, (uint32_t)wfx ? &r : NULL, p32(p));
    if ((uint32_t)wfx) *(uint32_t *)p32(wfx) = (uint32_t)(uintptr_t)r;
    return (uint32_t)h;
}

HRESULT mmdev_property(const uint8_t *key, uint8_t *pv, int ps);
static uint64_t W ps32_getvalue(uint64_t t, uint64_t key, uint64_t pv) { return (uint32_t)mmdev_property(p32(key), p32(pv), 4); }

static const struct m32 m_mmenum[] = {
    UNK32, { "puup", (void *)mm32_enum }, { "puup", (void *)mm32_default }, { "ppp", (void *)mm32_getdevice },
    { "pp", NULL }, { "pp", NULL },
};
static const struct m32 m_mmcoll[] = { UNK32, { "pp", NULL }, { "pup", (void *)mm32_item } };
static const struct m32 m_mmdev[] = {
    UNK32, { "ppupp", (void *)mm32_activate }, { "pup", (void *)mm32_openprops }, { "pp", (void *)mm32_getid },
    { "pp", NULL },
};
static const struct m32 m_mmendpoint[] = { UNK32, { "pp", NULL } };
static const struct m32 m_props[] = {
    UNK32, { "pp", NULL }, { "pup", NULL }, { "ppp", (void *)ps32_getvalue }, { "ppp", NULL }, { "p", NULL },
};
static const struct m32 m_aclient[] = {
    UNK32, { "puuqqpp", NULL }, { "pp", NULL }, { "pp", NULL }, { "pp", NULL }, { "pupp", (void *)ac32_isformat },
    { "pp", (void *)ac32_mixformat }, { "ppp", NULL }, { "p", NULL }, { "p", NULL }, { "p", NULL },
    { "ph", NULL }, { "ppp", (void *)ac32_getservice }, { "pup", NULL }, { "pp", NULL }, { "ppupp", NULL },
    { "pppppp", NULL }, { "ppp", (void *)ac32_curperiod }, { "puupp", NULL },
};
static const struct m32 m_arender[] = { UNK32, { "pup", (void *)rc32_getbuffer }, { "puu", NULL } };
static const struct m32 m_aclock[] = { UNK32, { "pp", NULL }, { "ppp", NULL }, { "pp", NULL } };
static const struct m32 m_asimple[] = { UNK32, { "pfp", NULL }, { "pp", NULL }, { "pup", NULL }, { "pp", NULL } };
static const struct m32 m_astream[] = { UNK32, { "pp", NULL }, { "puf", NULL }, { "pup", NULL }, { "pup", NULL }, { "pup", NULL } };

/* ---- DirectInput ----
 * The structures with pointers are read by dinput.c itself in 32-bit
 * layout, and its callbacks are called as 32-bit code; here only the
 * interfaces written back. */

WINAPI HRESULT dinput8_DirectInput8Create(HANDLE inst, DWORD ver, const void *iid, void **out, void *outer);
WINAPI HRESULT dinput_DirectInputCreateEx(HANDLE inst, DWORD ver, const void *iid, void **out, void *outer);
WINAPI HRESULT dinput_DirectInputCreateA(HANDLE inst, DWORD ver, void **out, void *outer);
WINAPI HRESULT dinput_DirectInputCreateW(HANDLE inst, DWORD ver, void **out, void *outer);

static uint32_t W di32_create8(uint64_t inst, uint64_t ver, uint64_t iid, uint64_t out, uint64_t outer)
{
    void *r = NULL;
    HRESULT h = dinput8_DirectInput8Create(NULL, (DWORD)ver, p32(iid), &r, NULL);
    return put_iface(out, h, r);
}

static uint32_t W di32_createex(uint64_t inst, uint64_t ver, uint64_t iid, uint64_t out, uint64_t outer)
{
    void *r = NULL;
    HRESULT h = dinput_DirectInputCreateEx(NULL, (DWORD)ver, p32(iid), &r, NULL);
    return put_iface(out, h, r);
}

static uint32_t W di32_createA(uint64_t inst, uint64_t ver, uint64_t out, uint64_t outer)
{
    void *r = NULL;
    HRESULT h = dinput_DirectInputCreateA(NULL, (DWORD)ver, &r, NULL);
    return put_iface(out, h, r);
}

static uint32_t W di32_createW(uint64_t inst, uint64_t ver, uint64_t out, uint64_t outer)
{
    void *r = NULL;
    HRESULT h = dinput_DirectInputCreateW(NULL, (DWORD)ver, &r, NULL);
    return put_iface(out, h, r);
}

typedef HRESULT (WINAPI *cdev_fn)(void *, const void *, void **, void *);
typedef HRESULT (WINAPI *cdevex_fn)(void *, const void *, const void *, void **, void *);

static uint64_t W di32_createdevice(uint64_t t, uint64_t guid, uint64_t out, uint64_t outer)
{
    void *o = unwrap(t), *r = NULL;
    if (!o) return (uint32_t)E_POINTER;
    HRESULT h = ((cdev_fn)VTFN(o, 3))(o, p32(guid), &r, NULL);
    return put_iface(out, h, r);
}

static uint64_t W di32_createdeviceex(uint64_t t, uint64_t guid, uint64_t iid, uint64_t out, uint64_t outer)
{
    void *o = unwrap(t), *r = NULL;
    if (!o) return (uint32_t)E_POINTER;
    HRESULT h = ((cdevex_fn)VTFN(o, 9))(o, p32(guid), p32(iid), &r, NULL);
    return put_iface(out, h, r);
}

#define DI32_COMMON                                                                                              \
    UNK32, { "pppp", (void *)di32_createdevice }, { "puppu", NULL }, { "pp", NULL }, { "phu", NULL },            \
        { "phu", NULL }, { "pppp", NULL }

static const struct m32 m_di8[] = { DI32_COMMON, { "pppppu", NULL }, { "pppup", NULL } };
static const struct m32 m_di7[] = { DI32_COMMON, { "ppppp", (void *)di32_createdeviceex } };
static const struct m32 m_didev[] = {
    UNK32, { "pp", NULL }, { "pppu", NULL }, { "ppp", NULL }, { "ppp", NULL }, { "p", NULL }, { "p", NULL },
    { "pup", NULL }, { "puppu", NULL }, { "pp", NULL }, { "ph", NULL }, { "phu", NULL }, { "ppuu", NULL },
    { "pp", NULL }, { "phu", NULL }, { "phup", NULL }, { "ppppp", NULL }, { "pppu", NULL }, { "ppp", NULL },
    { "pp", NULL }, { "pu", NULL }, { "pppu", NULL }, { "pp", NULL }, { "p", NULL }, { "puppu", NULL },
    { "ppppu", NULL }, { "ppupu", NULL }, { "pppu", NULL }, { "pppu", NULL }, { "pp", NULL },
};

#define IFACE(name, m) { name, m, (int)(sizeof m / sizeof *m), 0 }

static struct iface32 ifaces[] = {
    IFACE("IDirectSound8", m_ds8),
    IFACE("IDirectSoundBuffer8", m_dsb8),
    IFACE("IDirectSoundNotify", m_dsn),
    IFACE("IDirectSound3DBuffer", m_ds3db),
    IFACE("IDirectSound3DListener", m_ds3dl),
    IFACE("IXAudio2", m_xa29),
    IFACE("IXAudio27", m_xa27),
    IFACE("IXAudio2SourceVoice", m_xsrc),
    IFACE("IXAudio27SourceVoice", m_xsrc27),
    IFACE("IXAudio2SubmixVoice", m_xsub),
    IFACE("IXAudio27SubmixVoice", m_xsub),
    IFACE("IXAudio2MasteringVoice", m_xmaster),
    IFACE("IXAudio27MasteringVoice", m_xsub),
    IFACE("IXAPO", m_xapo),
    IFACE("IMMDeviceEnumerator", m_mmenum),
    IFACE("IMMDeviceCollection", m_mmcoll),
    IFACE("IMMDevice", m_mmdev),
    IFACE("IMMEndpoint", m_mmendpoint),
    IFACE("IPropertyStore", m_props),
    IFACE("IAudioClient", m_aclient),
    IFACE("IAudioRenderClient", m_arender),
    IFACE("IAudioClock", m_aclock),
    IFACE("ISimpleAudioVolume", m_asimple),
    IFACE("IAudioStreamVolume", m_astream),
    IFACE("IDirectInput8", m_di8),
    IFACE("IDirectInput7", m_di7),
    IFACE("IDirectInputDevice8", m_didev),
};

static struct iface32 *iface_named(const char *name)
{
    for (size_t i = 0; i < sizeof ifaces / sizeof *ifaces; i++)
        if (!strcmp(ifaces[i].name, name)) return &ifaces[i];
    return NULL;
}

/* ---- the table ---- */

static const struct { const char *name, *sig; void *fn; } table[] = {
    /* winmm: time */
    { "timeGetTime", "", NULL },
    { "timeBeginPeriod", "u", NULL },
    { "timeEndPeriod", "u", NULL },
    { "timeGetDevCaps", "pu", NULL },
    { "timeGetSystemTime", "pu", NULL },
    { "timeSetEvent", "uupuu", (void *)w32_timeSetEvent },
    { "timeKillEvent", "u", NULL },
    /* winmm: wave output (MMTIME and the caps hold no pointers) */
    { "waveOutGetNumDevs", "", NULL },
    { "waveOutGetDevCapsA", "upu", NULL },
    { "waveOutGetDevCapsW", "upu", NULL },
    { "waveOutOpen", "pupuuu", (void *)w32_waveOutOpen },
    { "waveOutPrepareHeader", "upu", (void *)w32_waveOutPrepareHeader },
    { "waveOutUnprepareHeader", "upu", (void *)w32_waveOutUnprepareHeader },
    { "waveOutWrite", "upu", (void *)w32_waveOutWrite },
    { "waveOutPause", "u", NULL },
    { "waveOutRestart", "u", NULL },
    { "waveOutReset", "u", NULL },
    { "waveOutBreakLoop", "u", NULL },
    { "waveOutClose", "u", NULL },
    { "waveOutGetPosition", "upu", NULL },
    { "waveOutGetVolume", "up", NULL },
    { "waveOutSetVolume", "uu", NULL },
    { "waveOutGetID", "up", NULL },
    { "waveOutGetPitch", "up", NULL },
    { "waveOutGetPlaybackRate", "up", NULL },
    { "waveOutMessage", "uuuu", NULL },
    { "waveOutGetErrorTextA", "upu", NULL },
    { "waveOutGetErrorTextW", "upu", NULL },
    { "waveInGetNumDevs", "", NULL },
    { "waveInOpen", "pupuuu", NULL },
    { "PlaySoundA", "pmu", NULL },
    { "PlaySoundW", "pmu", NULL },
    { "sndPlaySoundA", "pu", NULL },
    { "sndPlaySoundW", "pu", NULL },
    { "midiOutGetNumDevs", "", NULL },
    { "midiOutOpen", "puuuu", NULL },
    { "mixerGetNumDevs", "", NULL },
    /* winmm: MCI (no CD drive) */
    { "mciSendCommandA", "uuuu", NULL },
    { "mciSendCommandW", "uuuu", NULL },
    { "mciSendStringA", "ppuh", NULL },
    { "mciSendStringW", "ppuh", NULL },
    { "mciGetErrorStringA", "upu", NULL },
    { "mciGetErrorStringW", "upu", NULL },
    /* DirectSound */
    { "DirectSoundCreate", "ppp", (void *)ds32_create },
    { "DirectSoundCreate8", "ppp", (void *)ds32_create },
    { "DirectSoundEnumerateA", "pp", (void *)ds32_enumerateA },
    { "DirectSoundEnumerateW", "pp", (void *)ds32_enumerateW },
    { "GetDeviceID", "pp", NULL },
    { "DirectSoundCaptureCreate", "ppp", (void *)ds32_nocapture },
    { "DirectSoundCaptureCreate8", "ppp", (void *)ds32_nocapture },
    { "DirectSoundCaptureEnumerateA", "pp", NULL },
    { "DirectSoundCaptureEnumerateW", "pp", NULL },
    /* XAudio2 2.8 and 2.9, X3DAudio (cdecl, see pe32.c's is_cdecl), XAPOFX */
    { "XAudio2Create", "ppu", (void *)xa32_create },
    { "XAudio2CreateWithVersionInfo", "ppuu", (void *)xa32_create4 },
    { "CreateAudioVolumeMeter", "p", (void *)xa32_meter },
    { "CreateAudioReverb", "p", (void *)xa32_reverb },
    { "CreateFX", "pppu", (void *)xa32_createfx },
    { "X3DAudioInitialize", "ufp", (void *)x3d32_init },
    { "X3DAudioCalculate", "pppup", (void *)x3d32_calc },
    /* DirectInput */
    { "DirectInput8Create", "puppp", (void *)di32_create8 },
    { "DirectInputCreateEx", "puppp", (void *)di32_createex },
    { "DirectInputCreateA", "pupp", (void *)di32_createA },
    { "DirectInputCreateW", "pupp", (void *)di32_createW },
    { "DllCanUnloadNow", "", NULL },
    /* XInput */
    { "XInputGetState", "up", NULL },
    { "XInputGetStateEx", "up", NULL },
    { "XInputSetState", "up", NULL },
    { "XInputGetCapabilities", "uup", NULL },
    { "XInputGetCapabilitiesEx", "uuup", NULL },
    { "XInputEnable", "u", NULL },
    { "XInputGetBatteryInformation", "uup", NULL },
    { "XInputGetKeystroke", "uup", NULL },
    { "XInputGetDSoundAudioDeviceGuids", "upp", NULL },
    { "XInputGetAudioDeviceIds", "upppp", NULL },
    { "XInputWaitForGuideButton", "uup", NULL },
    { "XInputCancelGuideButtonWait", "u", NULL },
    { "XInputPowerOffController", "u", NULL },
    /* raw input: gui.c writes the 32-bit layouts itself */
    { "GetRawInputData", "hupup", NULL },
    { "GetRawInputDeviceList", "ppu", NULL },
    { "GetRawInputDeviceInfoA", "hupp", NULL },
    { "GetRawInputDeviceInfoW", "hupp", NULL },
    { "GetRegisteredRawInputDevices", "ppu", NULL },
    { "GetRawInputBuffer", "ppu", NULL },
    /* avrt */
    { "AvSetMmThreadCharacteristicsA", "pp", NULL },
    { "AvSetMmThreadCharacteristicsW", "pp", NULL },
    { "AvSetMmMaxThreadCharacteristicsA", "ppp", NULL },
    { "AvSetMmMaxThreadCharacteristicsW", "ppp", NULL },
    { "AvRevertMmThreadCharacteristics", "h", NULL },
    { "AvSetMmThreadPriority", "hi", NULL },
};

const char *gio32_sig(const char *name, void **fn)
{
    for (size_t i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) {
            if (fn) *fn = table[i].fn;
            return table[i].sig;
        }
    return NULL;
}
