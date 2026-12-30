/*
 * mmdev.c: the Windows audio endpoints (MMDevice) and WASAPI's shared
 * mode (IAudioClient, IAudioRenderClient, IAudioClock and the volumes),
 * and avrt.dll's thread characteristics, which WASAPI programs ask for.
 *
 * There is one endpoint, for playing: the mixer (audio.c).  Its mix
 * format is 32-bit float stereo at the mixer's rate, but a stream may be
 * initialized with any format the mixer plays, as if every program asked
 * for AUTOCONVERTPCM.  A stream is a ring of its frames: the program
 * writes into it with GetBuffer and ReleaseBuffer, the mixer reads it
 * (resampled to its rate) each pass, and then sets the stream's event, so
 * an event-driven program is woken every pass (about 5 ms).  The padding
 * is what is written and not yet read; the clock's position is what the
 * card has played, found among notes of what each pass read.  Exclusive
 * mode is refused (programs fall back to shared mode), and there is no
 * capture endpoint.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "audio.h"
#include "com.h"
#include "w64.h"

WINAPI BOOL k32_SetEvent(HANDLE h);

#define E_NOTFOUND ((HRESULT)0x80070490)
#define AUDCLNT_E_NOT_INITIALIZED ((HRESULT)0x88890001)
#define AUDCLNT_E_ALREADY_INITIALIZED ((HRESULT)0x88890002)
#define AUDCLNT_E_NOT_STOPPED ((HRESULT)0x88890005)
#define AUDCLNT_E_BUFFER_TOO_LARGE ((HRESULT)0x88890006)
#define AUDCLNT_E_OUT_OF_ORDER ((HRESULT)0x88890007)
#define AUDCLNT_E_UNSUPPORTED_FORMAT ((HRESULT)0x88890008)
#define AUDCLNT_E_INVALID_SIZE ((HRESULT)0x88890009)
#define AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED ((HRESULT)0x8889000E)
#define AUDCLNT_E_EVENTHANDLE_NOT_SET ((HRESULT)0x88890014)
#define AUDCLNT_SHAREMODE_SHARED 0
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x40000
#define AUDCLNT_BUFFERFLAGS_SILENT 2
#define DEVICE_STATE_ACTIVE 1
#define VT_EMPTY 0
#define VT_LPWSTR 31
#define VT_BLOB 65

#define G(a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
static const struct guid CLSID_MMDeviceEnumerator = G(0xbcde0395, 0xe52f, 0x467c, 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e);
static const struct guid IID_IMMDeviceEnumerator = G(0xa95664d2, 0x9614, 0x4f35, 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6);
static const struct guid IID_IMMDeviceCollection = G(0x0bd7a1be, 0x7a1a, 0x44db, 0x83, 0x97, 0xcc, 0x53, 0x92, 0x38, 0x7b, 0x5e);
static const struct guid IID_IMMDevice = G(0xd666063f, 0x1587, 0x4e43, 0x81, 0xf1, 0xb9, 0x48, 0xe8, 0x07, 0x36, 0x3f);
static const struct guid IID_IMMEndpoint = G(0x1be09788, 0x6894, 0x4089, 0x85, 0x86, 0x9a, 0x2a, 0x6c, 0x26, 0x5a, 0xc5);
static const struct guid IID_IPropertyStore = G(0x886d8eeb, 0x8cf2, 0x4446, 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99);
static const struct guid IID_IAudioClient = G(0x1cb9ad4c, 0xdbfa, 0x4c32, 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2);
static const struct guid IID_IAudioClient2 = G(0x726778cd, 0xf60a, 0x4eda, 0x82, 0xde, 0xe4, 0x76, 0x10, 0xcd, 0x78, 0xaa);
static const struct guid IID_IAudioClient3 = G(0x7ed4ee07, 0x8e67, 0x4cd4, 0x8c, 0x1a, 0x2b, 0x7a, 0x59, 0x87, 0xad, 0x42);
static const struct guid IID_IAudioRenderClient = G(0xf294acfc, 0x3146, 0x4483, 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2);
static const struct guid IID_IAudioClock = G(0xcd63314f, 0x3fba, 0x4a1b, 0x81, 0x2c, 0xef, 0x96, 0x35, 0x87, 0x28, 0xe7);
static const struct guid IID_ISimpleAudioVolume = G(0x87ce5498, 0x68d6, 0x44e5, 0x92, 0x15, 0x6d, 0xa4, 0x7e, 0xf8, 0x83, 0xd8);
static const struct guid IID_IAudioStreamVolume = G(0x93014887, 0x242d, 0x4068, 0x8a, 0x15, 0xcf, 0x5e, 0x93, 0xb9, 0x0f, 0xe3);
/* the properties asked for: the device's names, and its format */
static const struct guid PKEY_Device = G(0xa45c254e, 0xdf1c, 0x4efd, 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0);
static const struct guid PKEY_DeviceInterface = G(0x026e516e, 0xb814, 0x414b, 0x83, 0xcd, 0x85, 0x6d, 0x6f, 0xef, 0x48, 0x22);
static const struct guid PKEY_AudioEngine = G(0xf19f064d, 0x082c, 0x4e27, 0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c);

static const char device_id[] = "{0.0.0.00000000}.{44697474-6f53-6f75-6e64-446576696365}";
static const char device_name[] = "Ditto sound";

/* memory the program frees with CoTaskMemFree (below 4 GiB for 32-bit programs) */
static WCHAR *task_wstr(const char *s)
{
    size_t n = strlen(s);
    WCHAR *w = audio_alloc(2 * (n + 1));
    for (size_t i = 0; w && i <= n; i++) w[i] = (WCHAR)s[i];
    return w;
}

/* WAVEFORMATEXTENSIBLE: 32-bit float stereo at the mixer's rate */
static void mix_format(uint8_t *w)
{
    static const uint8_t ieee_float[16] = { 3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
    uint16_t tag = 0xfffe, ch = 2, align = 8, bits = 32, extra = 22, valid = 32;
    uint32_t rate = (uint32_t)mix_rate(), avg = rate * 8, mask = 3;
    memcpy(w, &tag, 2);
    memcpy(w + 2, &ch, 2);
    memcpy(w + 4, &rate, 4);
    memcpy(w + 8, &avg, 4);
    memcpy(w + 12, &align, 2);
    memcpy(w + 14, &bits, 2);
    memcpy(w + 16, &extra, 2);
    memcpy(w + 18, &valid, 2);
    memcpy(w + 20, &mask, 4);
    memcpy(w + 24, ieee_float, 16);
}

static HRESULT plain_qi(void *t, const void *iid, const struct guid *own, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, own)) {
        com_addref(t);
        *out = t;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static void plain_destroy(struct comobj *o) { free(o); }
static WINAPI ULONG o_addref(void *t) { return com_addref(t); }
static WINAPI ULONG o_release(void *t) { return com_release(t); }

static void *plain_new(size_t size, const void *const *vt0, const void *const *vt1)
{
    struct comobj *o = calloc(1, size);
    if (!o) return NULL;
    com_init(o, plain_destroy);
    o->vt[0] = vt0;
    o->vt[1] = vt1;
    return o;
}

/* ---- IAudioClient and its services ---- */

#define NNOTE 64

struct aclient {
    struct comobj com;              /* IAudioClient3, IAudioRenderClient, IAudioClock, ISimpleAudioVolume, IAudioStreamVolume */
    pthread_mutex_t lock;
    int inited, running, events;
    struct afmt fmt;
    uint32_t frames;                /* the ring's size */
    uint8_t *ring, *tmp;            /* tmp: a GetBuffer that would wrap */
    uint64_t written, read;
    uint32_t pending;               /* frames given by GetBuffer, not yet released */
    int in_tmp;
    HANDLE ev;
    struct resamp rs;
    float volume, chvol[MIX_MAX_CH];
    int mute;
    struct mix_stream *ms;
    uint64_t nf[NNOTE], nr[NNOTE];  /* after each pass: the mixed frame, read then */
    unsigned nn;
    uint64_t heard;                 /* frames of the stream the card has played */
};

#define AC(t) ((struct aclient *)com_obj(t))

static int ac_next(void *ctx, float *frame)
{
    struct aclient *c = ctx;
    if (c->read >= c->written) return 0;
    afmt_frame(&c->fmt, c->ring + (size_t)(c->read % c->frames) * (size_t)c->fmt.align, frame);
    c->read++;
    return 1;
}

static void ac_pull(void *ctx, float *out, int n, uint64_t at)
{
    static float tmp[MIX_MAX_PERIOD * MIX_MAX_CH];
    struct aclient *c = ctx;
    HANDLE ev = NULL;
    pthread_mutex_lock(&c->lock);
    if (c->running) {
        resamp_ratio(&c->rs, c->fmt.rate, mix_rate());
        int k = resamp_run(&c->rs, tmp, n, ac_next, c);
        float g = c->mute ? 0 : c->volume;
        for (int i = 0; i < k; i++) {
            float x[MIX_MAX_CH], lr[2];
            for (int ch = 0; ch < c->fmt.channels; ch++) x[ch] = tmp[i * c->fmt.channels + ch] * c->chvol[ch];
            afmt_to_stereo(&c->fmt, x, lr);
            out[2 * i] += lr[0] * g;
            out[2 * i + 1] += lr[1] * g;
        }
        if (c->events) ev = c->ev;
    }
    unsigned i = c->nn++ % NNOTE;
    c->nf[i] = at + (uint64_t)n;
    c->nr[i] = c->read;
    pthread_mutex_unlock(&c->lock);
    if (ev) k32_SetEvent(ev);
}

/* what the card has played: the newest note it has got to, and how far into the next */
static void ac_heard(void *ctx, uint64_t played)
{
    struct aclient *c = ctx;
    pthread_mutex_lock(&c->lock);
    unsigned n = c->nn < NNOTE ? c->nn : NNOTE;
    for (unsigned k = 0; k < n; k++) {
        unsigned i = (c->nn - 1 - k) % NNOTE;
        if (c->nf[i] > played) continue;
        uint64_t h = c->nr[i];
        if (k) {
            unsigned j = (i + 1) % NNOTE;
            uint64_t df = c->nf[j] - c->nf[i], dr = c->nr[j] - c->nr[i];
            h += df ? dr * (played - c->nf[i]) / df : 0;
        }
        if (h > c->heard) c->heard = h;
        break;
    }
    pthread_mutex_unlock(&c->lock);
}

static const struct mix_ops ac_ops = { ac_pull, ac_heard };

static void ac_destroy(struct comobj *o)
{
    struct aclient *c = (struct aclient *)o;
    if (c->ms) mix_remove(c->ms);
    audio_free(c->ring);
    audio_free(c->tmp);
    pthread_mutex_destroy(&c->lock);
    free(c);
}

static WINAPI HRESULT c_qi(void *t, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioClient) || guid_eq(iid, &IID_IAudioClient2) ||
        guid_eq(iid, &IID_IAudioClient3)) {
        com_addref(t);
        *out = t;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

/* the engine's period: 10 ms by default, as Windows has it; 3 ms at least */
#define PERIOD_DEFAULT 100000
#define PERIOD_MIN 30000

static WINAPI HRESULT c_initialize(void *t, DWORD mode, DWORD flags, int64_t duration, int64_t period,
                                   const void *wfx, const void *session)
{
    struct aclient *c = AC(t);
    if (!wfx) return E_POINTER;
    if (mode != AUDCLNT_SHAREMODE_SHARED) return AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    struct afmt f;
    if (afmt_read(&f, wfx)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    pthread_mutex_lock(&c->lock);
    if (c->inited) {
        pthread_mutex_unlock(&c->lock);
        return AUDCLNT_E_ALREADY_INITIALIZED;
    }
    /* at least 20 ms and three of the mixer's passes, so a program woken each pass keeps ahead */
    uint64_t frames = (uint64_t)(duration > 0 ? duration : 0) * (uint64_t)f.rate / 10000000u;
    uint64_t least = (uint64_t)f.rate / 50, passes = 3ull * (uint64_t)mix_period() * (uint64_t)f.rate / (uint64_t)mix_rate();
    if (least < passes) least = passes;
    if (frames < least) frames = least;
    if (frames > (uint64_t)f.rate * 4) frames = (uint64_t)f.rate * 4;
    c->ring = audio_alloc((size_t)frames * (size_t)f.align);
    c->tmp = audio_alloc((size_t)frames * (size_t)f.align);
    if (!c->ring || !c->tmp) {
        audio_free(c->ring);
        audio_free(c->tmp);
        c->ring = c->tmp = NULL;
        pthread_mutex_unlock(&c->lock);
        return E_OUTOFMEMORY;
    }
    c->fmt = f;
    c->frames = (uint32_t)frames;
    c->events = (flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) != 0;
    resamp_init(&c->rs, f.channels);
    c->inited = 1;
    pthread_mutex_unlock(&c->lock);
    c->ms = mix_add(&ac_ops, c);
    return c->ms ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT c_getbuffersize(void *t, uint32_t *n)
{
    struct aclient *c = AC(t);
    if (!n) return E_POINTER;
    if (!c->inited) return AUDCLNT_E_NOT_INITIALIZED;
    *n = c->frames;
    return S_OK;
}

static WINAPI HRESULT c_getlatency(void *t, int64_t *v)
{
    struct aclient *c = AC(t);
    if (!v) return E_POINTER;
    if (!c->inited) return AUDCLNT_E_NOT_INITIALIZED;
    *v = (int64_t)mix_latency() * 10000000 / mix_rate();
    return S_OK;
}

static WINAPI HRESULT c_getpadding(void *t, uint32_t *n)
{
    struct aclient *c = AC(t);
    if (!n) return E_POINTER;
    if (!c->inited) return AUDCLNT_E_NOT_INITIALIZED;
    pthread_mutex_lock(&c->lock);
    *n = (uint32_t)(c->written - c->read);
    pthread_mutex_unlock(&c->lock);
    return S_OK;
}

static WINAPI HRESULT c_isformatsupported(void *t, DWORD mode, const void *wfx, void **closest)
{
    struct afmt f;
    if (!wfx || (mode == AUDCLNT_SHAREMODE_SHARED && !closest)) return E_POINTER;
    if (closest) *closest = NULL;
    if (mode != AUDCLNT_SHAREMODE_SHARED) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    return afmt_read(&f, wfx) ? AUDCLNT_E_UNSUPPORTED_FORMAT : S_OK;
}

static WINAPI HRESULT c_getmixformat(void *t, void **out)
{
    if (!out) return E_POINTER;
    uint8_t *w = audio_alloc(40);
    if (!(*out = w)) return E_OUTOFMEMORY;
    mix_format(w);
    return S_OK;
}

static WINAPI HRESULT c_getperiod(void *t, int64_t *def, int64_t *min)
{
    if (!def && !min) return E_POINTER;
    if (def) *def = PERIOD_DEFAULT;
    if (min) *min = PERIOD_MIN;
    return S_OK;
}

static WINAPI HRESULT c_start(void *t)
{
    struct aclient *c = AC(t);
    HRESULT r = S_OK;
    pthread_mutex_lock(&c->lock);
    if (!c->inited) r = AUDCLNT_E_NOT_INITIALIZED;
    else if (c->running) r = AUDCLNT_E_NOT_STOPPED;
    else if (c->events && !c->ev) r = AUDCLNT_E_EVENTHANDLE_NOT_SET;
    else c->running = 1;
    pthread_mutex_unlock(&c->lock);
    return r;
}

static WINAPI HRESULT c_stop(void *t)
{
    struct aclient *c = AC(t);
    if (!c->inited) return AUDCLNT_E_NOT_INITIALIZED;
    pthread_mutex_lock(&c->lock);
    int was = c->running;
    c->running = 0;
    pthread_mutex_unlock(&c->lock);
    return was ? S_OK : S_FALSE;
}

static WINAPI HRESULT c_reset(void *t)
{
    struct aclient *c = AC(t);
    HRESULT r = S_OK;
    pthread_mutex_lock(&c->lock);
    if (!c->inited) r = AUDCLNT_E_NOT_INITIALIZED;
    else if (c->running) r = AUDCLNT_E_NOT_STOPPED;
    else if (c->pending) r = (HRESULT)0x8889000B;       /* AUDCLNT_E_BUFFER_OPERATION_PENDING */
    else {
        c->written = c->read = c->heard = 0;
        c->nn = 0;
        resamp_init(&c->rs, c->fmt.channels);
    }
    pthread_mutex_unlock(&c->lock);
    return r;
}

static WINAPI HRESULT c_seteventhandle(void *t, HANDLE ev)
{
    struct aclient *c = AC(t);
    if (!ev) return E_INVALIDARG;
    if (!c->inited) return AUDCLNT_E_NOT_INITIALIZED;
    if (!c->events) return (HRESULT)0x88890011;         /* AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED */
    c->ev = ev;
    return S_OK;
}

static WINAPI HRESULT c_getservice(void *t, const void *iid, void **out)
{
    struct aclient *c = AC(t);
    if (!out) return E_POINTER;
    *out = NULL;
    if (!c->inited) return AUDCLNT_E_NOT_INITIALIZED;
    int k = guid_eq(iid, &IID_IAudioRenderClient) ? 1 : guid_eq(iid, &IID_IAudioClock) ? 2 :
            guid_eq(iid, &IID_ISimpleAudioVolume) ? 3 : guid_eq(iid, &IID_IAudioStreamVolume) ? 4 : -1;
    if (k < 0) return E_NOINTERFACE;
    com_addref(t);
    *out = com_iface(&c->com, k);
    return S_OK;
}

static WINAPI HRESULT c_offload(void *t, DWORD category, BOOL *v)
{
    if (!v) return E_POINTER;
    *v = 0;
    return S_OK;
}

static WINAPI HRESULT c_setprops(void *t, const void *p) { return p ? S_OK : E_POINTER; }

static WINAPI HRESULT c_sizelimits(void *t, const void *wfx, BOOL event, int64_t *min, int64_t *max)
{
    if (!min || !max) return E_POINTER;
    *min = 200000;
    *max = 40000000;
    return S_OK;
}

/* IAudioClient3: the engine's periods, in frames */
static WINAPI HRESULT c_engineperiod(void *t, const void *wfx, uint32_t *def, uint32_t *fund, uint32_t *min,
                                     uint32_t *max)
{
    struct afmt f;
    if (!wfx || afmt_read(&f, wfx)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    uint32_t p = (uint32_t)((uint64_t)f.rate * PERIOD_DEFAULT / 10000000u);
    if (def) *def = p;
    if (fund) *fund = p;
    if (min) *min = p;
    if (max) *max = p;
    return S_OK;
}

static WINAPI HRESULT c_curperiod(void *t, void **wfx, uint32_t *p)
{
    struct aclient *c = AC(t);
    if (!wfx || !p) return E_POINTER;
    HRESULT r = c_getmixformat(t, wfx);
    *p = (uint32_t)((uint64_t)(c->inited ? c->fmt.rate : mix_rate()) * PERIOD_DEFAULT / 10000000u);
    return r;
}

static WINAPI HRESULT c_initshared(void *t, DWORD flags, uint32_t period, const void *wfx, const void *session)
{
    struct afmt f;
    if (!wfx || afmt_read(&f, wfx)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    return c_initialize(t, AUDCLNT_SHAREMODE_SHARED, flags, (int64_t)period * 10000000 / f.rate, 0, wfx, session);
}

COM_VTABLE(client_vt, "IAudioClient", 0, c_qi, o_addref, o_release, c_initialize, c_getbuffersize, c_getlatency,
           c_getpadding, c_isformatsupported, c_getmixformat, c_getperiod, c_start, c_stop, c_reset,
           c_seteventhandle, c_getservice, c_offload, c_setprops, c_sizelimits, c_engineperiod, c_curperiod,
           c_initshared);

/* IAudioRenderClient */

static WINAPI HRESULT r_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_IAudioRenderClient, out); }

static WINAPI HRESULT r_getbuffer(void *t, uint32_t n, uint8_t **data)
{
    struct aclient *c = AC(t);
    if (!data) return E_POINTER;
    *data = NULL;
    HRESULT r = S_OK;
    pthread_mutex_lock(&c->lock);
    uint32_t room = c->frames - (uint32_t)(c->written - c->read);
    if (c->pending) r = AUDCLNT_E_OUT_OF_ORDER;
    else if (n > room) r = AUDCLNT_E_BUFFER_TOO_LARGE;
    else if (n) {
        uint32_t at = (uint32_t)(c->written % c->frames);
        c->in_tmp = at + n > c->frames;
        *data = c->in_tmp ? c->tmp : c->ring + (size_t)at * (size_t)c->fmt.align;
        c->pending = n;
    }
    pthread_mutex_unlock(&c->lock);
    return r;
}

static WINAPI HRESULT r_releasebuffer(void *t, uint32_t n, DWORD flags)
{
    struct aclient *c = AC(t);
    HRESULT r = S_OK;
    pthread_mutex_lock(&c->lock);
    if (n > c->pending) r = n && !c->pending ? AUDCLNT_E_OUT_OF_ORDER : AUDCLNT_E_INVALID_SIZE;
    else if (n) {
        size_t a = (size_t)c->fmt.align;
        uint32_t at = (uint32_t)(c->written % c->frames);
        uint8_t *src = c->in_tmp ? c->tmp : c->ring + (size_t)at * a;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) memset(src, c->fmt.tag == AFMT_PCM && c->fmt.bits == 8 ? 128 : 0, n * a);
        if (c->in_tmp) {
            uint32_t first = c->frames - at < n ? c->frames - at : n;
            memmove(c->ring + (size_t)at * a, src, first * a);
            memmove(c->ring, src + first * a, (n - first) * a);
        }
        c->written += n;
    }
    if (r >= 0) c->pending = 0;
    pthread_mutex_unlock(&c->lock);
    return r;
}

COM_VTABLE(render_vt, "IAudioRenderClient", 1, r_qi, o_addref, o_release, r_getbuffer, r_releasebuffer);

/* IAudioClock: positions in bytes of the stream */

static WINAPI HRESULT k_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_IAudioClock, out); }

static WINAPI HRESULT k_getfrequency(void *t, uint64_t *f)
{
    if (!f) return E_POINTER;
    *f = (uint64_t)AC(t)->fmt.rate * (uint64_t)AC(t)->fmt.align;
    return S_OK;
}

static WINAPI HRESULT k_getposition(void *t, uint64_t *pos, uint64_t *qpc)
{
    struct aclient *c = AC(t);
    if (!pos) return E_POINTER;
    pthread_mutex_lock(&c->lock);
    *pos = c->heard * (uint64_t)c->fmt.align;
    pthread_mutex_unlock(&c->lock);
    if (qpc) {                                          /* in 100 ns, as QueryPerformanceCounter runs */
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        *qpc = (uint64_t)ts.tv_sec * 10000000u + (uint64_t)ts.tv_nsec / 100u;
    }
    return S_OK;
}

static WINAPI HRESULT k_getchar(void *t, DWORD *v)
{
    if (!v) return E_POINTER;
    *v = 1;                                             /* AUDIOCLOCK_CHARACTERISTIC_FIXED_FREQ */
    return S_OK;
}

COM_VTABLE(clock_vt, "IAudioClock", 2, k_qi, o_addref, o_release, k_getfrequency, k_getposition, k_getchar);

/* ISimpleAudioVolume */

static WINAPI HRESULT s_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_ISimpleAudioVolume, out); }

static WINAPI HRESULT s_setvolume(void *t, float v, const void *ctx)
{
    if (!(v >= 0 && v <= 1)) return E_INVALIDARG;
    AC(t)->volume = v;
    return S_OK;
}

static WINAPI HRESULT s_getvolume(void *t, float *v)
{
    if (!v) return E_POINTER;
    *v = AC(t)->volume;
    return S_OK;
}

static WINAPI HRESULT s_setmute(void *t, BOOL m, const void *ctx)
{
    AC(t)->mute = m != 0;
    return S_OK;
}

static WINAPI HRESULT s_getmute(void *t, BOOL *m)
{
    if (!m) return E_POINTER;
    *m = AC(t)->mute;
    return S_OK;
}

COM_VTABLE(simple_vt, "ISimpleAudioVolume", 3, s_qi, o_addref, o_release, s_setvolume, s_getvolume, s_setmute,
           s_getmute);

/* IAudioStreamVolume */

static WINAPI HRESULT v_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_IAudioStreamVolume, out); }

static WINAPI HRESULT v_count(void *t, uint32_t *n)
{
    if (!n) return E_POINTER;
    *n = (uint32_t)AC(t)->fmt.channels;
    return S_OK;
}

static WINAPI HRESULT v_set(void *t, uint32_t i, float v)
{
    struct aclient *c = AC(t);
    if (i >= (uint32_t)c->fmt.channels || !(v >= 0 && v <= 1)) return E_INVALIDARG;
    c->chvol[i] = v;
    return S_OK;
}

static WINAPI HRESULT v_get(void *t, uint32_t i, float *v)
{
    struct aclient *c = AC(t);
    if (!v) return E_POINTER;
    if (i >= (uint32_t)c->fmt.channels) return E_INVALIDARG;
    *v = c->chvol[i];
    return S_OK;
}

static WINAPI HRESULT v_setall(void *t, uint32_t n, const float *v)
{
    struct aclient *c = AC(t);
    if (!v) return E_POINTER;
    if (n != (uint32_t)c->fmt.channels) return E_INVALIDARG;
    for (uint32_t i = 0; i < n; i++)
        if (!(v[i] >= 0 && v[i] <= 1)) return E_INVALIDARG;
    memcpy(c->chvol, v, n * sizeof(float));
    return S_OK;
}

static WINAPI HRESULT v_getall(void *t, uint32_t n, float *v)
{
    struct aclient *c = AC(t);
    if (!v) return E_POINTER;
    if (n != (uint32_t)c->fmt.channels) return E_INVALIDARG;
    memcpy(v, c->chvol, n * sizeof(float));
    return S_OK;
}

COM_VTABLE(stream_vt, "IAudioStreamVolume", 4, v_qi, o_addref, o_release, v_count, v_set, v_get, v_setall, v_getall);

static HRESULT new_client(const void *iid, void **out)
{
    struct aclient *c = calloc(1, sizeof *c);
    if (!c) return E_OUTOFMEMORY;
    com_init(&c->com, ac_destroy);
    c->com.vt[0] = VT(client_vt);
    c->com.vt[1] = VT(render_vt);
    c->com.vt[2] = VT(clock_vt);
    c->com.vt[3] = VT(simple_vt);
    c->com.vt[4] = VT(stream_vt);
    pthread_mutex_init(&c->lock, NULL);
    c->volume = 1;
    for (int i = 0; i < MIX_MAX_CH; i++) c->chvol[i] = 1;
    HRESULT r = c_qi(&c->com.vt[0], iid, out);
    com_release(&c->com.vt[0]);
    return r;
}

/* ---- IPropertyStore of the device ---- */

static WINAPI HRESULT p_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_IPropertyStore, out); }

static WINAPI HRESULT p_count(void *t, DWORD *n)
{
    if (!n) return E_POINTER;
    *n = 4;
    return S_OK;
}

static WINAPI HRESULT p_at(void *t, DWORD i, uint8_t *key)
{
    static const struct { const struct guid *g; DWORD pid; } keys[4] = {
        { &PKEY_Device, 14 }, { &PKEY_Device, 2 }, { &PKEY_DeviceInterface, 2 }, { &PKEY_AudioEngine, 0 } };
    if (!key) return E_POINTER;
    if (i >= 4) return E_INVALIDARG;
    memcpy(key, keys[i].g, 16);
    memcpy(key + 16, &keys[i].pid, 4);
    return S_OK;
}

/* PROPVARIANT: its type at 0, its value at 8; ps is the size of pointers */
HRESULT mmdev_property(const uint8_t *key, uint8_t *pv, int ps)
{
    if (!key || !pv) return E_POINTER;
    memset(pv, 0, ps == 8 ? 24 : 16);
    DWORD pid;
    memcpy(&pid, key + 16, 4);
    uint16_t vt = VT_EMPTY;
    void *p = NULL;
    uint32_t blob = 0;
    if ((guid_eq(key, &PKEY_Device) && (pid == 14 || pid == 2)) || (guid_eq(key, &PKEY_DeviceInterface) && pid == 2)) {
        vt = VT_LPWSTR;
        if (!(p = task_wstr(device_name))) return E_OUTOFMEMORY;
    } else if (guid_eq(key, &PKEY_AudioEngine) && pid == 0) {
        vt = VT_BLOB;
        if (!(p = audio_alloc(40))) return E_OUTOFMEMORY;
        mix_format(p);
        blob = 40;
    }
    memcpy(pv, &vt, 2);
    if (vt == VT_BLOB) {
        memcpy(pv + 8, &blob, 4);
        if (ps == 8) memcpy(pv + 16, &p, 8);
        else memcpy(pv + 12, &(uint32_t){ (uint32_t)(uintptr_t)p }, 4);
    } else if (vt == VT_LPWSTR) {
        if (ps == 8) memcpy(pv + 8, &p, 8);
        else memcpy(pv + 8, &(uint32_t){ (uint32_t)(uintptr_t)p }, 4);
    }
    return S_OK;
}

static WINAPI HRESULT p_getvalue(void *t, const uint8_t *key, uint8_t *pv) { return mmdev_property(key, pv, 8); }
static WINAPI HRESULT p_setvalue(void *t, const void *key, const void *pv) { return (HRESULT)0x80030005; }   /* STG_E_ACCESSDENIED */
static WINAPI HRESULT p_commit(void *t) { return S_OK; }

COM_VTABLE(props_vt, "IPropertyStore", 0, p_qi, o_addref, o_release, p_count, p_at, p_getvalue, p_setvalue, p_commit);

/* ---- IMMDevice and IMMEndpoint ---- */

static HRESULT new_device(void **out);

static WINAPI HRESULT d_qi(void *t, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    struct comobj *o = com_obj(t);
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDevice) || guid_eq(iid, &IID_IMMEndpoint)) {
        com_addref(t);
        *out = com_iface(o, guid_eq(iid, &IID_IMMEndpoint));
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static WINAPI HRESULT d_activate(void *t, const void *iid, DWORD ctx, const void *params, void **out)
{
    if (!out || !iid) return E_POINTER;
    *out = NULL;
    if (guid_eq(iid, &IID_IAudioClient) || guid_eq(iid, &IID_IAudioClient2) || guid_eq(iid, &IID_IAudioClient3))
        return new_client(iid, out);
    return E_NOINTERFACE;
}

static WINAPI HRESULT d_openprops(void *t, DWORD access, void **out)
{
    if (!out) return E_POINTER;
    struct comobj *o = plain_new(sizeof *o, VT(props_vt), NULL);
    *out = o ? com_iface(o, 0) : NULL;
    return o ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT d_getid(void *t, WCHAR **id)
{
    if (!id) return E_POINTER;
    *id = task_wstr(device_id);
    return *id ? S_OK : E_OUTOFMEMORY;
}

static WINAPI HRESULT d_getstate(void *t, DWORD *s)
{
    if (!s) return E_POINTER;
    *s = DEVICE_STATE_ACTIVE;
    return S_OK;
}

COM_VTABLE(device_vt, "IMMDevice", 0, d_qi, o_addref, o_release, d_activate, d_openprops, d_getid, d_getstate);

static WINAPI HRESULT e_getflow(void *t, DWORD *f)
{
    if (!f) return E_POINTER;
    *f = 0;                                             /* eRender */
    return S_OK;
}

COM_VTABLE(endpoint_vt, "IMMEndpoint", 1, d_qi, o_addref, o_release, e_getflow);

static HRESULT new_device(void **out)
{
    struct comobj *o = plain_new(sizeof *o, VT(device_vt), VT(endpoint_vt));
    *out = o ? com_iface(o, 0) : NULL;
    return o ? S_OK : E_OUTOFMEMORY;
}

/* ---- IMMDeviceCollection ---- */

struct coll {
    struct comobj com;
    int n;
};

static WINAPI HRESULT l_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_IMMDeviceCollection, out); }

static WINAPI HRESULT l_count(void *t, uint32_t *n)
{
    if (!n) return E_POINTER;
    *n = (uint32_t)((struct coll *)com_obj(t))->n;
    return S_OK;
}

static WINAPI HRESULT l_item(void *t, uint32_t i, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (i >= (uint32_t)((struct coll *)com_obj(t))->n) return E_INVALIDARG;
    return new_device(out);
}

COM_VTABLE(coll_vt, "IMMDeviceCollection", 0, l_qi, o_addref, o_release, l_count, l_item);

/* ---- IMMDeviceEnumerator ---- */

static WINAPI HRESULT n_qi(void *t, const void *iid, void **out) { return plain_qi(t, iid, &IID_IMMDeviceEnumerator, out); }

static WINAPI HRESULT n_enum(void *t, DWORD flow, DWORD mask, void **out)
{
    if (!out) return E_POINTER;
    if (flow > 2) return E_INVALIDARG;
    struct coll *c = plain_new(sizeof *c, VT(coll_vt), NULL);
    if (!(*out = c ? com_iface(&c->com, 0) : NULL)) return E_OUTOFMEMORY;
    c->n = flow != 1 && (mask & DEVICE_STATE_ACTIVE) ? 1 : 0;
    return S_OK;
}

static WINAPI HRESULT n_default(void *t, DWORD flow, DWORD role, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (flow > 1 || role > 2) return E_INVALIDARG;
    if (flow == 1) return E_NOTFOUND;                   /* no capture */
    return new_device(out);
}

static WINAPI HRESULT n_getdevice(void *t, const WCHAR *id, void **out)
{
    if (!out || !id) return E_POINTER;
    *out = NULL;
    size_t i = 0;
    while (device_id[i] && id[i] == (WCHAR)device_id[i]) i++;
    if (device_id[i] || id[i]) return E_NOTFOUND;
    return new_device(out);
}

static WINAPI HRESULT n_register(void *t, void *cb) { return cb ? S_OK : E_POINTER; }

COM_VTABLE(enum_vt, "IMMDeviceEnumerator", 0, n_qi, o_addref, o_release, n_enum, n_default, n_getdevice, n_register,
           n_register);

/* CoCreateInstance(CLSID_MMDeviceEnumerator) */
HRESULT mmdev_class(const void *clsid, const void *iid, void **out)
{
    if (!guid_eq(clsid, &CLSID_MMDeviceEnumerator)) return REGDB_E_CLASSNOTREG;
    struct comobj *o = plain_new(sizeof *o, VT(enum_vt), NULL);
    if (!o) return E_OUTOFMEMORY;
    HRESULT r = n_qi(com_iface(o, 0), iid, out);
    com_release(com_iface(o, 0));
    return r;
}

/* ---- avrt.dll: a thread's multimedia class.  Linux has none: the thread
 * becomes a time-critical one until it reverts (sync.c's priorities):
 * for the audio tasks, "Pro Audio" and "Audio", a low real-time priority
 * when the user may have one; for the others ("Games", "Playback" ...)
 * the best nice, so a game's busy render thread cannot shut out the
 * desktop. ---- */

void w64_thread_boost(int on);

/* sync.c's boost for an MMCSS task name (ASCII; case does not matter) */
static int mm_task_boost(const char *task)
{
    return !strcasecmp(task, "Pro Audio") || !strcasecmp(task, "Audio") ? 2 : 1;
}

static int mm_task_boostw(const WCHAR *task)
{
    char a[16];
    size_t n = 0;
    for (; task[n] && n < sizeof a - 1; n++) a[n] = task[n] < 128 ? (char)task[n] : '?';
    a[n] = 0;
    return task[n] ? 1 : mm_task_boost(a);
}

WINAPI HANDLE avrt_AvSetMmThreadCharacteristicsW(const WCHAR *task, DWORD *index)
{
    if (!task || !index) return NULL;
    *index = 1;
    w64_thread_boost(mm_task_boostw(task));
    return (HANDLE)(uintptr_t)0x4156;
}

WINAPI HANDLE avrt_AvSetMmThreadCharacteristicsA(const char *task, DWORD *index)
{
    if (!task || !index) return NULL;
    *index = 1;
    w64_thread_boost(mm_task_boost(task));
    return (HANDLE)(uintptr_t)0x4156;
}

WINAPI HANDLE avrt_AvSetMmMaxThreadCharacteristicsW(const WCHAR *a, const WCHAR *b, DWORD *index)
{
    HANDLE h = avrt_AvSetMmThreadCharacteristicsW(a, index);
    if (h && b && mm_task_boostw(b) == 2) w64_thread_boost(2);
    return h;
}

WINAPI HANDLE avrt_AvSetMmMaxThreadCharacteristicsA(const char *a, const char *b, DWORD *index)
{
    HANDLE h = avrt_AvSetMmThreadCharacteristicsA(a, index);
    if (h && b && mm_task_boost(b) == 2) w64_thread_boost(2);
    return h;
}

WINAPI BOOL avrt_AvRevertMmThreadCharacteristics(HANDLE h)
{
    if (!h) return FALSE;
    w64_thread_boost(0);
    return TRUE;
}
WINAPI BOOL avrt_AvSetMmThreadPriority(HANDLE h, int prio) { return h != NULL; }
