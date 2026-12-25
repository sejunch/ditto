/*
 * dsound.c: DirectSound (dsound.dll), mixed in software.
 *
 * Games of the DirectX 3-9 years play through DirectSound: a primary
 * buffer stands for the card, and each sound is a secondary buffer the
 * game fills with Lock and Unlock and starts with Play, once or looping.
 * Streaming code keeps a looping buffer and refills the part behind the
 * play cursor, woken by notifications (events set when the cursor
 * passes offsets it chose).
 *
 * Here each secondary buffer is a stream of the mixer (audio.c).  While
 * it plays, the mixer reads it at the write cursor, at its frequency
 * (resampled to the mixer's rate), through its volume and pan (and the
 * primary buffer's, and a simple 3D model: distance and direction from
 * the listener), so the write cursor is what has gone to the card and
 * the play cursor what the card has played: after each pass the buffer
 * notes where its read position was, and the card's position finds the
 * play cursor among those notes.  Notifications are set when the play
 * cursor passes them.
 *
 * The memory a game locks is the buffer itself (below 4 GiB for 32-bit
 * programs), so Unlock has nothing to copy.  There is no recording
 * (DirectSoundCapture), and effects (SetFX) are refused, as on a card
 * without them.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "com.h"
#include "w64.h"

WINAPI BOOL k32_SetEvent(HANDLE h);

#define DS_OK 0
#define DSERR_ALLOCATED ((HRESULT)0x8878000A)
#define DSERR_CONTROLUNAVAIL ((HRESULT)0x8878001E)
#define DSERR_INVALIDPARAM E_INVALIDARG
#define DSERR_INVALIDCALL ((HRESULT)0x88780032)
#define DSERR_PRIOLEVELNEEDED ((HRESULT)0x88780046)
#define DSERR_BADFORMAT ((HRESULT)0x88780064)
#define DSERR_NODRIVER ((HRESULT)0x88780078)
#define DSERR_ALREADYINITIALIZED ((HRESULT)0x88780082)
#define DSERR_UNSUPPORTED E_NOTIMPL
#define DSERR_OBJECTNOTFOUND ((HRESULT)0x88781161)

#define DSBCAPS_PRIMARYBUFFER 0x1
#define DSBCAPS_STATIC 0x2
#define DSBCAPS_LOCSOFTWARE 0x8
#define DSBCAPS_CTRL3D 0x10
#define DSBCAPS_CTRLFREQUENCY 0x20
#define DSBCAPS_CTRLPAN 0x40
#define DSBCAPS_CTRLVOLUME 0x80
#define DSBCAPS_CTRLPOSITIONNOTIFY 0x100
#define DSBCAPS_CTRLFX 0x200
#define DSBCAPS_LOCHARDWARE 0x4

#define DSBPLAY_LOOPING 1
#define DSBSTATUS_PLAYING 1
#define DSBSTATUS_LOOPING 4
#define DSBLOCK_FROMWRITECURSOR 1
#define DSBLOCK_ENTIREBUFFER 2
#define DSBPN_OFFSETSTOP 0xffffffffu
#define DSBFREQUENCY_ORIGINAL 0
#define DSBSIZE_MIN 4
#define DSBSIZE_MAX 0x0fffffff
#define DS3DMODE_NORMAL 0
#define DS3DMODE_HEADRELATIVE 1
#define DS3DMODE_DISABLE 2

static const struct guid IID_IDirectSound = { 0x279afa83, 0x4981, 0x11ce, { 0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60 } };
static const struct guid IID_IDirectSound8 = { 0xc50a7e93, 0xf395, 0x4834, { 0x9e, 0xf6, 0x7f, 0xa9, 0x9d, 0xe5, 0x09, 0x66 } };
static const struct guid IID_IDirectSoundBuffer = { 0x279afa85, 0x4981, 0x11ce, { 0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60 } };
static const struct guid IID_IDirectSoundBuffer8 = { 0x6825a449, 0x7524, 0x4d82, { 0x92, 0x0f, 0x50, 0xe3, 0x6a, 0xb3, 0xab, 0x1e } };
static const struct guid IID_IDirectSoundNotify = { 0xb0210783, 0x89cd, 0x11d0, { 0xaf, 0x08, 0x00, 0xa0, 0xc9, 0x25, 0xcd, 0x16 } };
static const struct guid IID_IDirectSound3DBuffer = { 0x279afa86, 0x4981, 0x11ce, { 0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60 } };
static const struct guid IID_IDirectSound3DListener = { 0x279afa84, 0x4981, 0x11ce, { 0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60 } };
static const struct guid CLSID_DirectSound = { 0x47d4d946, 0x62e8, 0x11cf, { 0x93, 0xbc, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const struct guid CLSID_DirectSound8 = { 0x3901cc3f, 0x84b5, 0x4fa4, { 0xba, 0x35, 0xaa, 0x81, 0x72, 0xb8, 0xa0, 0x9b } };
const struct guid DSDEVID_DefaultPlayback_ = { 0xdef00000, 0x9c6d, 0x47ed, { 0xaa, 0xf1, 0x4d, 0xda, 0x8f, 0x2b, 0x5c, 0x03 } };
static const struct guid DSDEVID_DefaultVoicePlayback = { 0xdef00002, 0x9c6d, 0x47ed, { 0xaa, 0xf1, 0x4d, 0xda, 0x8f, 0x2b, 0x5c, 0x03 } };
/* the one device: its own GUID, which GetDeviceID gives for the defaults */
const struct guid dsound_device_guid = { 0x44697474, 0x6f53, 0x6f75, { 0x6e, 0x64, 0x44, 0x65, 0x76, 0x69, 0x63, 0x65 } };

/* DSBUFFERDESC as a 64-bit program has it (gameio32.c turns a 32-bit one into this) */
struct dsbdesc {
    DWORD size, flags, bytes, reserved;
    const void *wfx;
    struct guid algo;
};

struct vec { float x, y, z; };

struct ds3dbuffer {
    DWORD size;
    struct vec pos, vel;
    DWORD inside, outside;
    struct vec orient;
    LONG outside_volume;
    float min_dist, max_dist;
    DWORD mode;
};

struct ds3dlistener {
    DWORD size;
    struct vec pos, vel, front, top;
    float distance_factor, rolloff, doppler;
};

struct dsdev;

/* the memory of a buffer, shared by its duplicates */
struct dsmem {
    uint8_t *p;
    uint32_t size;
    int refs;
};

#define NNOTE 256

struct dsbuf {
    struct comobj com;              /* IDirectSoundBuffer8, IDirectSoundNotify, IDirectSound3DBuffer or Listener */
    struct dsdev *dev;
    int primary;
    DWORD flags;
    struct afmt fmt;
    uint8_t wfx[40];
    struct dsmem *mem;
    pthread_mutex_t lock;
    int playing, looping;
    uint32_t rd;                    /* the mixer's place: the write cursor */
    uint64_t total;                 /* bytes read since the buffer was made */
    DWORD freq;
    LONG volume, pan;
    struct resamp rs;
    uint64_t nf[NNOTE], nt[NNOTE];  /* after each pass: the mixed frame, total then, place then */
    uint32_t np[NNOTE];
    unsigned nn;
    uint64_t heard_total;           /* where the notifications have got to */
    uint32_t heard_pos;
    uint64_t end_frame;             /* a one-shot buffer's end was mixed by this frame (0: none) */
    int nnotify;
    struct { DWORD off; HANDLE ev; } *notify;
    struct ds3dbuffer b3;
    struct mix_stream *ms;
};

struct dsdev {
    struct comobj com;              /* IDirectSound8 */
    DWORD coop, speakers;
    int initialized;
    pthread_mutex_t lock;
    struct dsbuf *primary;
    struct ds3dlistener ls;
    LONG volume, pan;               /* the primary buffer's */
};

static float db_gain(LONG v)       /* hundredths of a decibel to a factor */
{
    if (v >= 0) return 1;
    if (v <= -10000) return 0;
    return powf(10.0f, (float)v / 2000.0f);
}

static void pan_gains(LONG pan, float *l, float *r)
{
    *l = pan > 0 ? db_gain(-pan) : 1;
    *r = pan < 0 ? db_gain(pan) : 1;
}

/* ---- 3D: distance and direction, as gains ---- */

static void gains_3d(const struct dsbuf *b, float *gl, float *gr)
{
    *gl = *gr = 1;
    if (!(b->flags & DSBCAPS_CTRL3D) || b->b3.mode == DS3DMODE_DISABLE) return;
    const struct ds3dlistener *ls = &b->dev->ls;
    struct vec d = b->b3.pos;
    if (b->b3.mode != DS3DMODE_HEADRELATIVE) {
        d.x -= ls->pos.x;
        d.y -= ls->pos.y;
        d.z -= ls->pos.z;
    }
    float dist = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    float mn = b->b3.min_dist > 0 ? b->b3.min_dist : 1, mx = b->b3.max_dist > mn ? b->b3.max_dist : mn;
    float dd = dist < mn ? mn : dist > mx ? mx : dist;
    float roll = ls->rolloff >= 0 ? ls->rolloff : 1;
    float g = mn / (mn + roll * (dd - mn));
    /* how far to the right, along the listener's right (top x front, left-handed) */
    float side = 0;
    if (dist > 1e-6f) {
        struct vec f = b->b3.mode == DS3DMODE_HEADRELATIVE ? (struct vec){ 0, 0, 1 } : ls->front;
        struct vec t = b->b3.mode == DS3DMODE_HEADRELATIVE ? (struct vec){ 0, 1, 0 } : ls->top;
        struct vec r = { t.y * f.z - t.z * f.y, t.z * f.x - t.x * f.z, t.x * f.y - t.y * f.x };
        float rl = sqrtf(r.x * r.x + r.y * r.y + r.z * r.z);
        if (rl > 1e-6f) side = (d.x * r.x + d.y * r.y + d.z * r.z) / (rl * dist);
    }
    *gl = g * (side > 0 ? 1 - side : 1);
    *gr = g * (side < 0 ? 1 + side : 1);
}

/* ---- the mixer's side ---- */

static int buf_next(void *ctx, float *frame)
{
    struct dsbuf *b = ctx;
    uint32_t a = (uint32_t)b->fmt.align, size = b->mem->size;
    if (b->rd + a > size) {
        if (!b->looping) return 0;
        b->rd = 0;
    }
    float raw[MIX_MAX_CH];
    afmt_frame(&b->fmt, b->mem->p + b->rd, raw);
    afmt_to_stereo(&b->fmt, raw, frame);
    b->rd += a;
    b->total += a;
    if (b->rd + a > size && b->looping) b->rd = 0;
    return 1;
}

static void buf_pull(void *ctx, float *out, int n, uint64_t at)
{
    struct dsbuf *b = ctx;
    static float tmp[MIX_MAX_PERIOD * 2];
    pthread_mutex_lock(&b->lock);
    if (b->playing) {
        resamp_ratio(&b->rs, b->freq ? b->freq : b->fmt.rate, mix_rate());
        int k = resamp_run(&b->rs, tmp, n, buf_next, b);
        float pl, pr, ml, mr, tl, tr;
        pan_gains(b->pan, &pl, &pr);
        pan_gains(b->dev->pan, &ml, &mr);
        gains_3d(b, &tl, &tr);
        float v = db_gain(b->volume) * db_gain(b->dev->volume);
        float gl = v * pl * ml * tl, gr = v * pr * mr * tr;
        for (int i = 0; i < k; i++) {
            out[2 * i] += tmp[2 * i] * gl;
            out[2 * i + 1] += tmp[2 * i + 1] * gr;
        }
        if (k < n) {                        /* a one-shot buffer ran out: it stops, back at the start */
            b->playing = 0;
            b->rd = 0;
            resamp_init(&b->rs, 2);
            b->end_frame = at + (uint64_t)n;
        }
    }
    unsigned i = b->nn++ % NNOTE;
    b->nf[i] = at + (uint64_t)n;
    b->nt[i] = b->total;
    b->np[i] = b->rd;
    pthread_mutex_unlock(&b->lock);
}

/* Where the card is in this buffer: its total and place.  Lock held. */
static void heard_at(struct dsbuf *b, uint64_t heard, uint64_t *total, uint32_t *pos)
{
    unsigned n = b->nn < NNOTE ? b->nn : NNOTE;
    for (unsigned k = 0; k < n; k++) {
        unsigned i = (b->nn - 1 - k) % NNOTE;
        if (b->nf[i] > heard) continue;
        uint64_t t = b->nt[i];
        uint32_t p = b->np[i];
        if (k) {
            unsigned j = (i + 1) % NNOTE;
            uint64_t df = b->nf[j] - b->nf[i], db = b->nt[j] - b->nt[i];
            uint64_t more = df ? db * (heard - b->nf[i]) / df : 0;
            more -= more % (uint64_t)b->fmt.align;
            t += more;
            p = (uint32_t)(((uint64_t)p + more) % b->mem->size);
        }
        *total = t;
        *pos = p;
        return;
    }
    /* no note old enough: as far as the oldest one says, less what it had read */
    *total = b->heard_total;
    *pos = b->heard_pos;
}

static void buf_heard(void *ctx, uint64_t played)
{
    struct dsbuf *b = ctx;
    HANDLE fire[64];
    int nfire = 0;
    pthread_mutex_lock(&b->lock);
    if (b->nnotify) {
        uint64_t t;
        uint32_t p;
        heard_at(b, played, &t, &p);
        if (t > b->heard_total) {
            uint64_t d = t - b->heard_total;
            uint32_t p0 = b->heard_pos, size = b->mem->size;
            for (int i = 0; i < b->nnotify && nfire < 64; i++) {
                DWORD o = b->notify[i].off;
                if (o == DSBPN_OFFSETSTOP) continue;
                uint32_t ahead = (uint32_t)(((uint64_t)o + size - p0) % size);
                if (d >= size || (ahead > 0 && ahead <= d) || (ahead == 0 && d == size)) fire[nfire++] = b->notify[i].ev;
            }
        }
        b->heard_total = t;
        b->heard_pos = p;
        if (b->end_frame && played >= b->end_frame) {
            for (int i = 0; i < b->nnotify && nfire < 64; i++)
                if (b->notify[i].off == DSBPN_OFFSETSTOP) fire[nfire++] = b->notify[i].ev;
        }
    }
    if (b->end_frame && played >= b->end_frame) b->end_frame = 0;
    pthread_mutex_unlock(&b->lock);
    for (int i = 0; i < nfire; i++) k32_SetEvent(fire[i]);
}

static const struct mix_ops buf_ops = { buf_pull, buf_heard };

/* ---- IDirectSoundBuffer8 ---- */

#define BUF(t) ((struct dsbuf *)com_obj(t))

static void dsdev_release(struct dsdev *d);

static void buf_destroy(struct comobj *o)
{
    struct dsbuf *b = (struct dsbuf *)o;
    if (b->ms) mix_remove(b->ms);
    if (b->primary) {
        pthread_mutex_lock(&b->dev->lock);
        if (b->dev->primary == b) b->dev->primary = NULL;
        pthread_mutex_unlock(&b->dev->lock);
    }
    if (b->mem && --b->mem->refs == 0) {
        audio_free(b->mem->p);
        free(b->mem);
    }
    free(b->notify);
    pthread_mutex_destroy(&b->lock);
    dsdev_release(b->dev);
    free(b);
}

static HRESULT buf_query(struct dsbuf *b, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    int k = -1;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDirectSoundBuffer) ||
        (guid_eq(iid, &IID_IDirectSoundBuffer8) && !b->primary))
        k = 0;
    else if (guid_eq(iid, &IID_IDirectSoundNotify) && !b->primary && (b->flags & DSBCAPS_CTRLPOSITIONNOTIFY))
        k = 1;
    else if (guid_eq(iid, &IID_IDirectSound3DBuffer) && !b->primary && (b->flags & DSBCAPS_CTRL3D))
        k = 2;
    else if (guid_eq(iid, &IID_IDirectSound3DListener) && b->primary && (b->flags & DSBCAPS_CTRL3D))
        k = 2;
    if (k < 0) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    com_addref(&b->com.vt[0]);
    *out = com_iface(&b->com, k);
    return S_OK;
}

static WINAPI HRESULT b_qi(void *t, const void *iid, void **out) { return buf_query(BUF(t), iid, out); }
static WINAPI ULONG b_addref(void *t) { return com_addref(t); }
static WINAPI ULONG b_release(void *t) { return com_release(t); }

static WINAPI HRESULT b_getcaps(void *t, DWORD *caps)
{
    struct dsbuf *b = BUF(t);
    if (!caps || caps[0] < 20) return DSERR_INVALIDPARAM;
    caps[1] = b->flags | DSBCAPS_LOCSOFTWARE;
    caps[2] = b->mem ? b->mem->size : 32768;
    caps[3] = 0;
    caps[4] = 0;
    return DS_OK;
}

/* the primary buffer's cursors: a ring of 32 KiB of the card's frames */
#define PRIMARY_SIZE 32768u

static WINAPI HRESULT b_getpos(void *t, DWORD *play, DWORD *write)
{
    struct dsbuf *b = BUF(t);
    if (b->primary) {
        if (play) *play = (DWORD)((mix_played() * 4) % PRIMARY_SIZE);
        if (write) *write = (DWORD)((mix_mixed() * 4) % PRIMARY_SIZE);
        return DS_OK;
    }
    pthread_mutex_lock(&b->lock);
    uint32_t p = b->rd;
    if (b->playing) {
        uint64_t tot;
        heard_at(b, mix_played(), &tot, &p);
    }
    if (play) *play = p;
    if (write) *write = b->rd;
    pthread_mutex_unlock(&b->lock);
    return DS_OK;
}

static WINAPI HRESULT b_getformat(void *t, void *wfx, DWORD size, DWORD *written)
{
    struct dsbuf *b = BUF(t);
    uint16_t extra;
    memcpy(&extra, b->wfx + 16, 2);
    DWORD need = 18 + (b->fmt.tag == AFMT_PCM && extra > 22 ? 0 : extra);
    if (need > sizeof b->wfx) need = sizeof b->wfx;
    if (!wfx) {
        if (!written) return DSERR_INVALIDPARAM;
        *written = need;
        return DS_OK;
    }
    DWORD n = size < need ? size : need;
    memcpy(wfx, b->wfx, n);
    if (written) *written = n;
    return DS_OK;
}

static WINAPI HRESULT b_getvolume(void *t, LONG *v)
{
    struct dsbuf *b = BUF(t);
    if (!v) return DSERR_INVALIDPARAM;
    if (!(b->flags & DSBCAPS_CTRLVOLUME)) return DSERR_CONTROLUNAVAIL;
    *v = b->primary ? b->dev->volume : b->volume;
    return DS_OK;
}

static WINAPI HRESULT b_getpan(void *t, LONG *v)
{
    struct dsbuf *b = BUF(t);
    if (!v) return DSERR_INVALIDPARAM;
    if (!(b->flags & DSBCAPS_CTRLPAN)) return DSERR_CONTROLUNAVAIL;
    *v = b->primary ? b->dev->pan : b->pan;
    return DS_OK;
}

static WINAPI HRESULT b_getfrequency(void *t, DWORD *v)
{
    struct dsbuf *b = BUF(t);
    if (!v) return DSERR_INVALIDPARAM;
    if (!(b->flags & DSBCAPS_CTRLFREQUENCY) && !b->primary) return DSERR_CONTROLUNAVAIL;
    *v = b->freq ? b->freq : (DWORD)b->fmt.rate;
    return DS_OK;
}

static WINAPI HRESULT b_getstatus(void *t, DWORD *v)
{
    struct dsbuf *b = BUF(t);
    if (!v) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&b->lock);
    *v = b->playing ? DSBSTATUS_PLAYING | (b->looping ? DSBSTATUS_LOOPING : 0) : 0;
    pthread_mutex_unlock(&b->lock);
    return DS_OK;
}

static WINAPI HRESULT b_initialize(void *t, void *ds, const void *desc) { return DSERR_ALREADYINITIALIZED; }

static WINAPI HRESULT b_lock(void *t, DWORD off, DWORD bytes, void **p1, DWORD *n1, void **p2, DWORD *n2, DWORD flags)
{
    struct dsbuf *b = BUF(t);
    if (b->primary) return DSERR_PRIOLEVELNEEDED;
    if (!p1 || !n1) return DSERR_INVALIDPARAM;
    uint32_t size = b->mem->size;
    pthread_mutex_lock(&b->lock);
    if (flags & DSBLOCK_FROMWRITECURSOR) off = b->rd;
    pthread_mutex_unlock(&b->lock);
    if (flags & DSBLOCK_ENTIREBUFFER) bytes = size;
    if (off >= size || bytes > size || !bytes) return DSERR_INVALIDPARAM;
    uint32_t first = size - off < bytes ? size - off : bytes;
    *p1 = b->mem->p + off;
    *n1 = first;
    if (p2) *p2 = bytes > first ? b->mem->p : NULL;
    if (n2) *n2 = bytes > first ? bytes - first : 0;
    return DS_OK;
}

static WINAPI HRESULT b_play(void *t, DWORD r1, DWORD prio, DWORD flags)
{
    struct dsbuf *b = BUF(t);
    pthread_mutex_lock(&b->lock);
    b->looping = (flags & DSBPLAY_LOOPING) != 0;
    if (!b->primary) {
        if (!b->playing) b->end_frame = 0;
        b->playing = 1;
    }
    pthread_mutex_unlock(&b->lock);
    return DS_OK;
}

static WINAPI HRESULT b_setpos(void *t, DWORD pos)
{
    struct dsbuf *b = BUF(t);
    if (b->primary) return DSERR_INVALIDCALL;
    if (pos >= b->mem->size) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&b->lock);
    b->rd = pos - pos % (uint32_t)b->fmt.align;
    resamp_init(&b->rs, 2);
    b->nn = 0;
    b->heard_pos = b->rd;
    pthread_mutex_unlock(&b->lock);
    return DS_OK;
}

static int set_wfx(struct dsbuf *b, const void *wfx)
{
    struct afmt f;
    if (afmt_read(&f, wfx)) return -1;
    uint16_t tag, extra = 0;
    memcpy(&tag, wfx, 2);
    if (tag != 1) memcpy(&extra, (const uint8_t *)wfx + 16, 2);
    size_t n = 18 + (size_t)(extra > 22 ? 22 : extra);
    memset(b->wfx, 0, sizeof b->wfx);
    memcpy(b->wfx, wfx, tag == 1 ? 16 : n);
    b->fmt = f;
    return 0;
}

static WINAPI HRESULT b_setformat(void *t, const void *wfx)
{
    struct dsbuf *b = BUF(t);
    if (!b->primary) return DSERR_INVALIDCALL;
    return set_wfx(b, wfx) ? DSERR_BADFORMAT : DS_OK;  /* the mixer plays any format as it is */
}

static WINAPI HRESULT b_setvolume(void *t, LONG v)
{
    struct dsbuf *b = BUF(t);
    if (!(b->flags & DSBCAPS_CTRLVOLUME)) return DSERR_CONTROLUNAVAIL;
    if (v > 0 || v < -10000) return DSERR_INVALIDPARAM;
    if (b->primary) b->dev->volume = v;
    else b->volume = v;
    return DS_OK;
}

static WINAPI HRESULT b_setpan(void *t, LONG v)
{
    struct dsbuf *b = BUF(t);
    if (!(b->flags & DSBCAPS_CTRLPAN)) return DSERR_CONTROLUNAVAIL;
    if (v > 10000 || v < -10000) return DSERR_INVALIDPARAM;
    if (b->primary) b->dev->pan = v;
    else b->pan = v;
    return DS_OK;
}

static WINAPI HRESULT b_setfrequency(void *t, DWORD v)
{
    struct dsbuf *b = BUF(t);
    if (!(b->flags & DSBCAPS_CTRLFREQUENCY) || b->primary) return DSERR_CONTROLUNAVAIL;
    if (v != DSBFREQUENCY_ORIGINAL && (v < 100 || v > 200000)) return DSERR_INVALIDPARAM;
    b->freq = v;
    return DS_OK;
}

static WINAPI HRESULT b_stop(void *t)
{
    struct dsbuf *b = BUF(t);
    HANDLE fire[16];
    int nfire = 0;
    pthread_mutex_lock(&b->lock);
    int was = b->playing;
    b->playing = 0;
    if (was)
        for (int i = 0; i < b->nnotify && nfire < 16; i++)
            if (b->notify[i].off == DSBPN_OFFSETSTOP) fire[nfire++] = b->notify[i].ev;
    pthread_mutex_unlock(&b->lock);
    for (int i = 0; i < nfire; i++) k32_SetEvent(fire[i]);
    return DS_OK;
}

static WINAPI HRESULT b_unlock(void *t, void *p1, DWORD n1, void *p2, DWORD n2) { return DS_OK; }
static WINAPI HRESULT b_restore(void *t) { return DS_OK; }

static WINAPI HRESULT b_setfx(void *t, DWORD n, const void *desc, DWORD *results)
{
    struct dsbuf *b = BUF(t);
    if (!(b->flags & DSBCAPS_CTRLFX)) return DSERR_CONTROLUNAVAIL;
    if (n == 0) return DS_OK;
    if (results)
        for (DWORD i = 0; i < n; i++) results[i] = 1;      /* DSFXR_FAILED... (not available) */
    return DSERR_CONTROLUNAVAIL;
}

static WINAPI HRESULT b_acquire(void *t, DWORD flags, DWORD n, DWORD *results)
{
    for (DWORD i = 0; results && i < n; i++) results[i] = 1;
    return DS_OK;
}

static WINAPI HRESULT b_getobject(void *t, const void *guid, DWORD i, const void *iid, void **out)
{
    if (out) *out = NULL;
    return DSERR_OBJECTNOTFOUND;
}

COM_VTABLE(buf_vt, "IDirectSoundBuffer8", 0, b_qi, b_addref, b_release, b_getcaps, b_getpos, b_getformat,
           b_getvolume, b_getpan, b_getfrequency, b_getstatus, b_initialize, b_lock, b_play, b_setpos, b_setformat,
           b_setvolume, b_setpan, b_setfrequency, b_stop, b_unlock, b_restore, b_setfx, b_acquire, b_getobject);

/* ---- IDirectSoundNotify ---- */

#define NOTIFY(t) ((struct dsbuf *)com_obj(t))

static WINAPI HRESULT n_qi(void *t, const void *iid, void **out) { return buf_query(NOTIFY(t), iid, out); }

struct dsnotify {
    DWORD off;
    HANDLE ev;
};

HRESULT dsound_set_notify(void *t, DWORD n, const struct dsnotify *pos)
{
    struct dsbuf *b = NOTIFY(t);
    if (n && !pos) return DSERR_INVALIDPARAM;
    for (DWORD i = 0; i < n; i++)
        if (pos[i].off != DSBPN_OFFSETSTOP && pos[i].off >= b->mem->size) return DSERR_INVALIDPARAM;
    pthread_mutex_lock(&b->lock);
    if (b->playing) {
        pthread_mutex_unlock(&b->lock);
        return DSERR_INVALIDCALL;
    }
    void *a = n ? malloc(n * sizeof *b->notify) : NULL;
    if (n && !a) {
        pthread_mutex_unlock(&b->lock);
        return E_OUTOFMEMORY;
    }
    free(b->notify);
    b->notify = a;
    for (DWORD i = 0; i < n; i++) {
        b->notify[i].off = pos[i].off;
        b->notify[i].ev = pos[i].ev;
    }
    b->nnotify = (int)n;
    b->heard_pos = b->rd;
    b->heard_total = b->total;
    pthread_mutex_unlock(&b->lock);
    return DS_OK;
}

static WINAPI HRESULT n_set(void *t, DWORD n, const struct dsnotify *pos) { return dsound_set_notify(t, n, pos); }

COM_VTABLE(notify_vt, "IDirectSoundNotify", 1, n_qi, b_addref, b_release, n_set);

/* ---- IDirectSound3DBuffer ---- */

static WINAPI HRESULT t_qi(void *t, const void *iid, void **out) { return buf_query(BUF(t), iid, out); }

static WINAPI HRESULT t_getall(void *t, struct ds3dbuffer *p)
{
    if (!p || p->size < sizeof *p) return DSERR_INVALIDPARAM;
    *p = BUF(t)->b3;
    p->size = sizeof *p;
    return DS_OK;
}
static WINAPI HRESULT t_getcone(void *t, DWORD *in, DWORD *out)
{
    if (in) *in = BUF(t)->b3.inside;
    if (out) *out = BUF(t)->b3.outside;
    return DS_OK;
}
static WINAPI HRESULT t_getorient(void *t, struct vec *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.orient; return DS_OK; }
static WINAPI HRESULT t_getconevol(void *t, LONG *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.outside_volume; return DS_OK; }
static WINAPI HRESULT t_getmax(void *t, float *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.max_dist; return DS_OK; }
static WINAPI HRESULT t_getmin(void *t, float *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.min_dist; return DS_OK; }
static WINAPI HRESULT t_getmode(void *t, DWORD *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.mode; return DS_OK; }
static WINAPI HRESULT t_getpos(void *t, struct vec *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.pos; return DS_OK; }
static WINAPI HRESULT t_getvel(void *t, struct vec *v) { if (!v) return DSERR_INVALIDPARAM; *v = BUF(t)->b3.vel; return DS_OK; }
static WINAPI HRESULT t_setall(void *t, const struct ds3dbuffer *p, DWORD apply)
{
    if (!p || p->size < sizeof *p) return DSERR_INVALIDPARAM;
    BUF(t)->b3 = *p;
    return DS_OK;
}
static WINAPI HRESULT t_setcone(void *t, DWORD in, DWORD out, DWORD apply)
{
    BUF(t)->b3.inside = in;
    BUF(t)->b3.outside = out;
    return DS_OK;
}
static WINAPI HRESULT t_setorient(void *t, float x, float y, float z, DWORD apply)
{
    BUF(t)->b3.orient = (struct vec){ x, y, z };
    return DS_OK;
}
static WINAPI HRESULT t_setconevol(void *t, LONG v, DWORD apply) { BUF(t)->b3.outside_volume = v; return DS_OK; }
static WINAPI HRESULT t_setmax(void *t, float v, DWORD apply) { BUF(t)->b3.max_dist = v; return DS_OK; }
static WINAPI HRESULT t_setmin(void *t, float v, DWORD apply) { BUF(t)->b3.min_dist = v; return DS_OK; }
static WINAPI HRESULT t_setmode(void *t, DWORD v, DWORD apply)
{
    if (v > DS3DMODE_DISABLE) return DSERR_INVALIDPARAM;
    BUF(t)->b3.mode = v;
    return DS_OK;
}
static WINAPI HRESULT t_setpos(void *t, float x, float y, float z, DWORD apply)
{
    BUF(t)->b3.pos = (struct vec){ x, y, z };
    return DS_OK;
}
static WINAPI HRESULT t_setvel(void *t, float x, float y, float z, DWORD apply)
{
    BUF(t)->b3.vel = (struct vec){ x, y, z };
    return DS_OK;
}

COM_VTABLE(b3d_vt, "IDirectSound3DBuffer", 2, t_qi, b_addref, b_release, t_getall, t_getcone, t_getorient,
           t_getconevol, t_getmax, t_getmin, t_getmode, t_getpos, t_getvel, t_setall, t_setcone, t_setorient,
           t_setconevol, t_setmax, t_setmin, t_setmode, t_setpos, t_setvel);

/* ---- IDirectSound3DListener (the primary buffer's) ---- */

#define LS(t) (&BUF(t)->dev->ls)

static WINAPI HRESULT l_getall(void *t, struct ds3dlistener *p)
{
    if (!p || p->size < sizeof *p) return DSERR_INVALIDPARAM;
    *p = *LS(t);
    p->size = sizeof *p;
    return DS_OK;
}
static WINAPI HRESULT l_getdist(void *t, float *v) { if (!v) return DSERR_INVALIDPARAM; *v = LS(t)->distance_factor; return DS_OK; }
static WINAPI HRESULT l_getdoppler(void *t, float *v) { if (!v) return DSERR_INVALIDPARAM; *v = LS(t)->doppler; return DS_OK; }
static WINAPI HRESULT l_getorient(void *t, struct vec *f, struct vec *u)
{
    if (!f || !u) return DSERR_INVALIDPARAM;
    *f = LS(t)->front;
    *u = LS(t)->top;
    return DS_OK;
}
static WINAPI HRESULT l_getpos(void *t, struct vec *v) { if (!v) return DSERR_INVALIDPARAM; *v = LS(t)->pos; return DS_OK; }
static WINAPI HRESULT l_getroll(void *t, float *v) { if (!v) return DSERR_INVALIDPARAM; *v = LS(t)->rolloff; return DS_OK; }
static WINAPI HRESULT l_getvel(void *t, struct vec *v) { if (!v) return DSERR_INVALIDPARAM; *v = LS(t)->vel; return DS_OK; }
static WINAPI HRESULT l_setall(void *t, const struct ds3dlistener *p, DWORD apply)
{
    if (!p || p->size < sizeof *p) return DSERR_INVALIDPARAM;
    *LS(t) = *p;
    return DS_OK;
}
static WINAPI HRESULT l_setdist(void *t, float v, DWORD apply) { LS(t)->distance_factor = v; return DS_OK; }
static WINAPI HRESULT l_setdoppler(void *t, float v, DWORD apply) { LS(t)->doppler = v; return DS_OK; }
static WINAPI HRESULT l_setorient(void *t, float fx, float fy, float fz, float ux, float uy, float uz, DWORD apply)
{
    LS(t)->front = (struct vec){ fx, fy, fz };
    LS(t)->top = (struct vec){ ux, uy, uz };
    return DS_OK;
}
static WINAPI HRESULT l_setpos(void *t, float x, float y, float z, DWORD apply)
{
    LS(t)->pos = (struct vec){ x, y, z };
    return DS_OK;
}
static WINAPI HRESULT l_setroll(void *t, float v, DWORD apply) { LS(t)->rolloff = v; return DS_OK; }
static WINAPI HRESULT l_setvel(void *t, float x, float y, float z, DWORD apply)
{
    LS(t)->vel = (struct vec){ x, y, z };
    return DS_OK;
}
static WINAPI HRESULT l_commit(void *t) { return DS_OK; }

COM_VTABLE(l3d_vt, "IDirectSound3DListener", 2, t_qi, b_addref, b_release, l_getall, l_getdist, l_getdoppler,
           l_getorient, l_getpos, l_getroll, l_getvel, l_setall, l_setdist, l_setdoppler, l_setorient, l_setpos,
           l_setroll, l_setvel, l_commit);

/* ---- IDirectSound8 ---- */

#define DEV(t) ((struct dsdev *)com_obj(t))

static void dsdev_destroy(struct comobj *o)
{
    struct dsdev *d = (struct dsdev *)o;
    pthread_mutex_destroy(&d->lock);
    free(d);
}

static void dsdev_release(struct dsdev *d) { com_release(&d->com.vt[0]); }

static struct dsbuf *new_buf(struct dsdev *d, DWORD flags)
{
    struct dsbuf *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    com_init(&b->com, buf_destroy);
    b->com.vt[0] = VT(buf_vt);
    b->com.vt[1] = VT(notify_vt);
    b->com.vt[2] = (flags & DSBCAPS_PRIMARYBUFFER) ? VT(l3d_vt) : VT(b3d_vt);
    b->dev = d;
    com_addref(&d->com.vt[0]);
    b->flags = flags;
    pthread_mutex_init(&b->lock, NULL);
    resamp_init(&b->rs, 2);
    b->b3 = (struct ds3dbuffer){ sizeof b->b3, { 0, 0, 0 }, { 0, 0, 0 }, 360, 360, { 0, 0, 1 }, 0, 1, 1e9f, 0 };
    return b;
}

static WINAPI HRESULT d_qi(void *t, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDirectSound) || guid_eq(iid, &IID_IDirectSound8)) {
        com_addref(t);
        *out = t;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static WINAPI ULONG d_addref(void *t) { return com_addref(t); }
static WINAPI ULONG d_release(void *t) { return com_release(t); }

HRESULT dsound_create_buffer(void *t, const struct dsbdesc *desc, void **out, void *outer)
{
    struct dsdev *d = DEV(t);
    if (!out) return DSERR_INVALIDPARAM;
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!desc || (desc->size != 20 && desc->size < sizeof *desc - 8)) return DSERR_INVALIDPARAM;
    DWORD flags = desc->flags;
    if (flags & DSBCAPS_PRIMARYBUFFER) {
        if (desc->wfx || desc->bytes) return DSERR_INVALIDPARAM;
        pthread_mutex_lock(&d->lock);
        struct dsbuf *p = d->primary;
        if (p) {
            com_addref(&p->com.vt[0]);
            p->flags |= flags & (DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLPAN | DSBCAPS_CTRL3D);
        } else if ((p = new_buf(d, flags | DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLPAN))) {
            /* 22050 Hz, 8-bit stereo until the game says otherwise, as Windows has it */
            static const uint8_t def[18] = { 1, 0, 2, 0, 0x22, 0x56, 0, 0, 0x44, 0xac, 0, 0, 2, 0, 8, 0, 0, 0 };
            p->primary = 1;
            set_wfx(p, def);
            d->primary = p;
        }
        pthread_mutex_unlock(&d->lock);
        if (!p) return E_OUTOFMEMORY;
        *out = com_iface(&p->com, 0);
        return DS_OK;
    }
    if (desc->bytes < DSBSIZE_MIN || desc->bytes > DSBSIZE_MAX || !desc->wfx) return DSERR_INVALIDPARAM;
    struct afmt f;
    if (afmt_read(&f, desc->wfx)) return DSERR_BADFORMAT;
    if ((flags & DSBCAPS_CTRL3D) && f.channels != 1) return DSERR_INVALIDPARAM;
    if ((flags & DSBCAPS_CTRLFX) && desc->bytes < (DWORD)f.avg_bytes / 7) return DSERR_INVALIDPARAM;   /* 150 ms */
    struct dsbuf *b = new_buf(d, flags);
    if (!b) return E_OUTOFMEMORY;
    set_wfx(b, desc->wfx);
    b->mem = calloc(1, sizeof *b->mem);
    if (b->mem) {
        b->mem->size = desc->bytes;
        b->mem->refs = 1;
        b->mem->p = audio_alloc(desc->bytes);
        /* 8-bit silence is 128, the rest 0 */
        if (b->mem->p && f.tag == AFMT_PCM && f.bits == 8) memset(b->mem->p, 128, desc->bytes);
    }
    if (b->mem && b->mem->p) b->ms = mix_add(&buf_ops, b);
    if (!b->ms) {
        com_release(&b->com.vt[0]);
        return E_OUTOFMEMORY;
    }
    *out = com_iface(&b->com, 0);
    return DS_OK;
}

static WINAPI HRESULT d_createbuffer(void *t, const struct dsbdesc *desc, void **out, void *outer)
{
    return dsound_create_buffer(t, desc, out, outer);
}

static WINAPI HRESULT d_getcaps(void *t, DWORD *c)
{
    if (!c || c[0] < 96) return DSERR_INVALIDPARAM;
    memset(c + 1, 0, 92);
    c[1] = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x100 | 0x200 | 0x400 | 0x800;   /* mono, stereo, 8 and 16-bit, any rate */
    c[2] = 100;
    c[3] = 200000;
    c[4] = 1;
    c[21] = 0;                      /* play overhead of software buffers */
    return DS_OK;
}

static WINAPI HRESULT d_duplicate(void *t, void *orig, void **out)
{
    struct dsdev *d = DEV(t);
    if (!orig || !out) return DSERR_INVALIDPARAM;
    *out = NULL;
    struct dsbuf *o = BUF(orig);
    if (o->primary || (o->flags & DSBCAPS_CTRLFX)) return DSERR_INVALIDCALL;
    struct dsbuf *b = new_buf(d, o->flags);
    if (!b) return E_OUTOFMEMORY;
    memcpy(b->wfx, o->wfx, sizeof b->wfx);
    b->fmt = o->fmt;
    b->mem = o->mem;
    b->mem->refs++;
    b->freq = o->freq;
    b->volume = o->volume;
    b->pan = o->pan;
    b->b3 = o->b3;
    b->ms = mix_add(&buf_ops, b);
    if (!b->ms) {
        com_release(&b->com.vt[0]);
        return E_OUTOFMEMORY;
    }
    *out = com_iface(&b->com, 0);
    return DS_OK;
}

static WINAPI HRESULT d_setcoop(void *t, HANDLE hwnd, DWORD level)
{
    if (level < 1 || level > 3) return DSERR_INVALIDPARAM;
    DEV(t)->coop = level;
    return DS_OK;
}

static WINAPI HRESULT d_compact(void *t) { return DS_OK; }

static WINAPI HRESULT d_getspeakers(void *t, DWORD *v)
{
    if (!v) return DSERR_INVALIDPARAM;
    *v = DEV(t)->speakers;
    return DS_OK;
}

static WINAPI HRESULT d_setspeakers(void *t, DWORD v)
{
    DEV(t)->speakers = v;
    return DS_OK;
}

static WINAPI HRESULT d_initialize(void *t, const void *guid)
{
    struct dsdev *d = DEV(t);
    if (d->initialized) return DSERR_ALREADYINITIALIZED;
    if (guid && !guid_eq(guid, &DSDEVID_DefaultPlayback_) && !guid_eq(guid, &DSDEVID_DefaultVoicePlayback) &&
        !guid_eq(guid, &dsound_device_guid))
        return DSERR_NODRIVER;
    d->initialized = 1;
    return DS_OK;
}

static WINAPI HRESULT d_certify(void *t, DWORD *v)
{
    if (!v) return DSERR_INVALIDPARAM;
    *v = 0;                         /* DS_CERTIFIED */
    return DS_OK;
}

COM_VTABLE(dev_vt, "IDirectSound8", 0, d_qi, d_addref, d_release, d_createbuffer, d_getcaps, d_duplicate,
           d_setcoop, d_compact, d_getspeakers, d_setspeakers, d_initialize, d_certify);

static struct dsdev *new_dev(void)
{
    struct dsdev *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    com_init(&d->com, dsdev_destroy);
    d->com.vt[0] = VT(dev_vt);
    d->coop = 1;
    d->speakers = 4 | 20u << 16;    /* stereo, speakers 20 degrees apart */
    pthread_mutex_init(&d->lock, NULL);
    d->ls = (struct ds3dlistener){ sizeof d->ls, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 }, 1, 1, 1 };
    return d;
}

static HRESULT create(const void *guid, void **out, void *outer)
{
    if (!out) return DSERR_INVALIDPARAM;
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    struct dsdev *d = new_dev();
    if (!d) return E_OUTOFMEMORY;
    HRESULT r = d_initialize(&d->com.vt[0], guid);
    if (r) {
        com_release(&d->com.vt[0]);
        return r;
    }
    *out = &d->com.vt[0];
    return DS_OK;
}

WINAPI HRESULT dsound_DirectSoundCreate(const void *guid, void **out, void *outer) { return create(guid, out, outer); }
WINAPI HRESULT dsound_DirectSoundCreate8(const void *guid, void **out, void *outer) { return create(guid, out, outer); }

/* CoCreateInstance(CLSID_DirectSound or 8): an uninitialized device */
HRESULT dsound_class(const void *clsid, const void *iid, void **out)
{
    if (!guid_eq(clsid, &CLSID_DirectSound) && !guid_eq(clsid, &CLSID_DirectSound8)) return REGDB_E_CLASSNOTREG;
    struct dsdev *d = new_dev();
    if (!d) return E_OUTOFMEMORY;
    HRESULT r = d_qi(&d->com.vt[0], iid, out);
    com_release(&d->com.vt[0]);
    return r;
}

/* the one device, then (as Windows lists it) the primary driver first */
typedef BOOL (WINAPI *enum_a)(const void *guid, const char *desc, const char *module, void *ctx);
typedef BOOL (WINAPI *enum_w)(const void *guid, const WCHAR *desc, const WCHAR *module, void *ctx);

WINAPI HRESULT dsound_DirectSoundEnumerateA(enum_a cb, void *ctx)
{
    if (!cb) return DSERR_INVALIDPARAM;
    if (cb(NULL, "Primary Sound Driver", "", ctx)) cb(&dsound_device_guid, "Ditto sound", "ditto.drv", ctx);
    return DS_OK;
}

WINAPI HRESULT dsound_DirectSoundEnumerateW(enum_w cb, void *ctx)
{
    static const WCHAR primary[] = { 'P', 'r', 'i', 'm', 'a', 'r', 'y', ' ', 'S', 'o', 'u', 'n', 'd', ' ', 'D', 'r', 'i', 'v', 'e', 'r', 0 };
    static const WCHAR name[] = { 'D', 'i', 't', 't', 'o', ' ', 's', 'o', 'u', 'n', 'd', 0 };
    static const WCHAR module[] = { 'd', 'i', 't', 't', 'o', '.', 'd', 'r', 'v', 0 };
    static const WCHAR none[] = { 0 };
    if (!cb) return DSERR_INVALIDPARAM;
    if (cb(NULL, primary, none, ctx)) cb(&dsound_device_guid, name, module, ctx);
    return DS_OK;
}

WINAPI HRESULT dsound_GetDeviceID(const void *src, struct guid *dst)
{
    if (!src || !dst) return DSERR_INVALIDPARAM;
    if (guid_eq(src, &DSDEVID_DefaultPlayback_) || guid_eq(src, &DSDEVID_DefaultVoicePlayback) ||
        guid_eq(src, &dsound_device_guid)) {
        *dst = dsound_device_guid;
        return DS_OK;
    }
    return DSERR_NODRIVER;
}

/* no recording */
WINAPI HRESULT dsound_DirectSoundCaptureCreate(const void *guid, void **out, void *outer)
{
    if (out) *out = NULL;
    return DSERR_NODRIVER;
}
WINAPI HRESULT dsound_DirectSoundCaptureCreate8(const void *guid, void **out, void *outer)
{
    if (out) *out = NULL;
    return DSERR_NODRIVER;
}
WINAPI HRESULT dsound_DirectSoundCaptureEnumerateA(void *cb, void *ctx) { return cb ? DS_OK : DSERR_INVALIDPARAM; }
WINAPI HRESULT dsound_DirectSoundCaptureEnumerateW(void *cb, void *ctx) { return cb ? DS_OK : DSERR_INVALIDPARAM; }
WINAPI HRESULT dsound_DirectSoundFullDuplexCreate(const void *a, const void *b, const void *c, const void *d, HANDLE w,
                                                  DWORD level, void **e, void **f, void **g, void *h)
{
    return DSERR_NODRIVER;
}
