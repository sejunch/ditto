/*
 * xaudio2.c: XAudio2 (xaudio2_9.dll, xaudio2_8.dll, and 2.7 by
 * CoCreateInstance), mixed in software.
 *
 * An XAudio2 engine is a graph of voices: source voices that play the
 * buffers a game submits, submix voices that sum what is sent to them
 * (by processing stage), and the mastering voice that goes to the card.
 * Each send has a matrix from the sender's channels to the receiver's.
 *
 * Here an engine is one stream of the mixer (audio.c).  Each pass of the
 * mixer is a processing pass of the engine, at the mixer's rate: the
 * source voices read their buffers (resampled from their rate times the
 * frequency ratio), through their volume and channel volumes, into the
 * inputs of their destinations; then the submix voices, by stage; then
 * the mastering voice, whose channels are folded to the card's two.  The
 * callbacks a game registers (pass start and end, buffer start and end,
 * loop end, stream end) are called on the mixer's thread as XAudio2 calls
 * them on its own: during the pass, under the engine's lock (recursive,
 * so a callback may submit the next buffer, as games do).
 *
 * Operation sets are applied at once (CommitChanges has nothing left to
 * do).  Effects are accepted and left out (the sound goes through dry),
 * as are filters; formats are those the mixer plays (PCM and float; no
 * ADPCM, xWMA or XMA).  X3DAudio's calculation is a simple one: distance
 * by the emitter's curve (or the inverse distance law) and the direction
 * panned between the two nearest speakers.
 *
 * 32-bit programs go through gameio32.c, which turns their structures
 * into these; their callbacks are 32-bit code (pe32_run32).
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "com.h"
#include "pe32.h"
#include "w64.h"

#define XAUDIO2_E_INVALID_CALL ((HRESULT)0x88960001)
#define XAUDIO2_E_DEVICE_INVALIDATED ((HRESULT)0x88960004)
#define XAUDIO2_END_OF_STREAM 0x40
#define XAUDIO2_LOOP_INFINITE 255
#define XAUDIO2_MAX_QUEUED_BUFFERS 64
#define XAUDIO2_VOICE_NOSAMPLESPLAYED 0x100
#define XAUDIO2_VOICE_NOPITCH 0x2
#define XAUDIO2_MAX_FREQ_RATIO 1024.0f
#define XAUDIO2_DEFAULT_FREQ_RATIO 2.0f

static const struct guid IID_IXAudio29 = { 0x2b02e3cf, 0x2e0b, 0x4ec3, { 0xbe, 0x45, 0x1b, 0x2a, 0x3f, 0xe7, 0x21, 0x0d } };
static const struct guid IID_IXAudio28 = { 0x60d8dac8, 0x5aa1, 0x4e8e, { 0xb5, 0x97, 0x2f, 0x5e, 0x28, 0x83, 0xd4, 0x84 } };
static const struct guid IID_IXAudio27 = { 0x8bcf1f58, 0x9fe7, 0x4583, { 0x8a, 0xc6, 0xe2, 0xad, 0xc4, 0x65, 0xc8, 0xbb } };
/* XAudio2 2.7 and its debug version, then 2.6 and 2.5 (their tables are 2.7's) */
static const struct guid CLSID_XAudio2[] = {
    { 0x5a508685, 0xa254, 0x4fba, { 0x9b, 0x82, 0x9a, 0x24, 0xb0, 0x03, 0x06, 0xaf } },
    { 0xdb05ea35, 0x0329, 0x4d4b, { 0xa5, 0x3a, 0x6d, 0xea, 0xd0, 0x3d, 0x38, 0x52 } },
    { 0x3eda9b49, 0x2085, 0x498b, { 0x9b, 0xb2, 0x39, 0xa6, 0x77, 0x84, 0x93, 0xde } },
    { 0x47199894, 0x7cc2, 0x444d, { 0x98, 0x73, 0xce, 0xd2, 0x56, 0x2c, 0xc6, 0x0e } },
    { 0x4c9b6dde, 0x6809, 0x46e6, { 0xa2, 0x78, 0x9b, 0x6a, 0x97, 0x58, 0x86, 0x70 } },
    { 0x715bdd1a, 0xaa82, 0x436b, { 0xb0, 0xfa, 0x6a, 0xce, 0xa3, 0x9b, 0xd0, 0xa1 } },
};

/* the structures as a 64-bit program has them (XAudio2's are packed) */
#pragma pack(push, 1)
struct xa_senddesc { uint32_t flags; void *voice; };
struct xa_sends { uint32_t n; const struct xa_senddesc *p; };
struct xa_chain { uint32_t n; const void *p; };
struct xa_buffer {
    uint32_t flags, bytes;
    const uint8_t *data;
    uint32_t play_begin, play_length, loop_begin, loop_length, loop_count;
    void *ctx;
};
struct xa_state { void *ctx; uint32_t queued; uint64_t samples; };
struct xa_perf {
    uint64_t audio_cycles, total_cycles;
    uint32_t min_cycles, max_cycles, memory, latency, glitches, active_src, total_src, active_sub, resamplers,
        matrix_mixes, xma_voices, xma_streams;
};
#pragma pack(pop)

struct xa_engine;

#define NEVENTS 128
#define MAXSENDS 16

enum { SRC, SUB, MASTER };

struct qbuf {
    const uint8_t *data;
    uint32_t flags, begin, end, loop_begin, loop_end, loops;
    void *ctx;
    int begun;
};

struct send {
    struct xa_voice *to;
    uint32_t flags;
    float m[MIX_MAX_CH * MIX_MAX_CH];   /* [to's channel][our channel] */
};

struct xa_voice {
    struct comobj com;                  /* the voice's table (voices are not counted) */
    struct xa_engine *e;
    int kind, ch, rate, stage;
    uint32_t flags;
    float volume, chvol[MIX_MAX_CH];
    struct send sends[MAXSENDS];
    int nsends;
    uint32_t neffects;
    float *in;                          /* submix and mastering: what was sent this pass */
    struct xa_voice *next;
    /* source voices */
    struct afmt fmt;
    void *cb;
    float ratio, max_ratio;
    struct resamp rs;
    int started;
    struct qbuf q[XAUDIO2_MAX_QUEUED_BUFFERS];
    unsigned qh, qn;
    uint32_t cur;
    uint64_t samples;
    struct { int what; void *ctx; } ev[NEVENTS];
    int nev;
};

struct xa_engine {
    struct comobj com;                  /* IXAudio2 (2.9 or 2.7) */
    int v27;
    pthread_mutex_t lock;               /* recursive: callbacks call back in */
    struct mix_stream *ms;
    int running;
    struct xa_voice *srcs, *subs, *master;
    void *ecb[16];
    int necb;
    uint32_t glitches;
};

/* the voice callbacks' places; the engine's are 0, 1, 2 */
enum { CB_PASS_START, CB_PASS_END, CB_STREAM_END, CB_BUFFER_START, CB_BUFFER_END, CB_LOOP_END, CB_ERROR };

/* A method of a callback object of the program: 32-bit code for a
 * 32-bit program (stdcall, the object first) */
static void cb_call(void *cb, int n, int nargs, uint64_t a1, uint64_t a2)
{
    if (!cb) return;
    if (w64_low_dibs) {
        uint32_t o = (uint32_t)(uintptr_t)cb;
        const uint32_t *vt = (const uint32_t *)(uintptr_t)*(const uint32_t *)(uintptr_t)o;
        uint32_t a[3] = { o, (uint32_t)a1, (uint32_t)a2 };
        pe32_run32(vt[n], a, 1 + nargs);
        return;
    }
    void *const *vt = *(void *const *const *)cb;
    ((void (WINAPI *)(void *, uint64_t, uint64_t))vt[n])(cb, a1, a2);
}

/* the matrix a send starts with: channels kept, mono to the front pair,
 * the rest folded onto the channels there are */
static void default_matrix(float *m, int src, int dst)
{
    memset(m, 0, sizeof(float) * MIX_MAX_CH * MIX_MAX_CH);
    if (src == 1) {
        for (int d = 0; d < (dst < 2 ? dst : 2); d++) m[d * src] = 1;
        return;
    }
    if (dst == 1) {
        for (int s = 0; s < src; s++) m[s] = 1.0f / (float)src;
        return;
    }
    for (int s = 0; s < src; s++) {
        if (s < dst) m[s * src + s] = 1;
        else m[(s % 2) * src + s] = 0.7071f;
    }
}

static void set_send(struct send *s, struct xa_voice *from, struct xa_voice *to, uint32_t flags)
{
    s->to = to;
    s->flags = flags;
    default_matrix(s->m, from->ch, to->ch);
}

/* the sends asked for (NULL: the mastering voice); 0 or an error */
static HRESULT set_sends(struct xa_voice *v, const struct xa_sends *s)
{
    struct xa_engine *e = v->e;
    if (!s) {
        if (!e->master || v->kind == MASTER) {
            v->nsends = 0;
            return v->kind == MASTER ? S_OK : XAUDIO2_E_INVALID_CALL;
        }
        set_send(&v->sends[0], v, e->master, 0);
        v->nsends = 1;
        return S_OK;
    }
    if (s->n > MAXSENDS || (s->n && !s->p)) return E_INVALIDARG;
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->p[i].voice) return E_INVALIDARG;
        struct xa_voice *to = (struct xa_voice *)com_obj(s->p[i].voice);
        if (to->kind == SRC || to == v || (v->kind == SUB && to->kind == SUB && to->stage <= v->stage))
            return XAUDIO2_E_INVALID_CALL;
    }
    for (uint32_t i = 0; i < s->n; i++)
        set_send(&v->sends[i], v, (struct xa_voice *)com_obj(s->p[i].voice), s->p[i].flags);
    v->nsends = (int)s->n;
    return S_OK;
}

/* ---- the processing pass ---- */

static void event(struct xa_voice *v, int what, void *ctx)
{
    if (v->nev < NEVENTS) {
        v->ev[v->nev].what = what;
        v->ev[v->nev++].ctx = ctx;
    }
}

static void fire_events(struct xa_voice *v)
{
    for (int i = 0; i < v->nev; i++) {
        int w = v->ev[i].what;
        cb_call(v->cb, w, w == CB_STREAM_END ? 0 : 1, (uint64_t)(uintptr_t)v->ev[i].ctx, 0);
    }
    v->nev = 0;
}

static void pop_buffer(struct xa_voice *v)
{
    struct qbuf *b = &v->q[v->qh % XAUDIO2_MAX_QUEUED_BUFFERS];
    event(v, CB_BUFFER_END, b->ctx);
    if (b->flags & XAUDIO2_END_OF_STREAM) event(v, CB_STREAM_END, NULL);
    v->qh++;
    v->qn--;
    if (v->qn) v->cur = v->q[v->qh % XAUDIO2_MAX_QUEUED_BUFFERS].begin;
}

/* the resampler's source: the next frame of the queue, through its loops */
static int src_next(void *ctx, float *frame)
{
    struct xa_voice *v = ctx;
    while (v->qn) {
        struct qbuf *b = &v->q[v->qh % XAUDIO2_MAX_QUEUED_BUFFERS];
        if (!b->begun) {
            b->begun = 1;
            v->cur = b->begin;
            event(v, CB_BUFFER_START, b->ctx);
        }
        uint32_t limit = b->loops ? b->loop_end : b->end;
        if (v->cur < limit) {
            afmt_frame(&v->fmt, b->data + (size_t)v->cur * (size_t)v->fmt.align, frame);
            v->cur++;
            v->samples++;
            return 1;
        }
        if (b->loops) {
            if (b->loops != XAUDIO2_LOOP_INFINITE) b->loops--;
            v->cur = b->loop_begin;
            event(v, CB_LOOP_END, b->ctx);
            continue;
        }
        pop_buffer(v);
    }
    return 0;
}

/* frames still queued (a looping buffer counts as plenty) */
static uint64_t queued_frames(const struct xa_voice *v)
{
    uint64_t n = 0;
    for (unsigned i = 0; i < v->qn; i++) {
        const struct qbuf *b = &v->q[(v->qh + i) % XAUDIO2_MAX_QUEUED_BUFFERS];
        if (b->loops) return UINT32_MAX;
        uint32_t from = i == 0 && b->begun ? v->cur : b->begin;
        n += b->end > from ? b->end - from : 0;
    }
    return n;
}

static float tmp[MIX_MAX_PERIOD * MIX_MAX_CH];      /* the mixer's thread only */

/* what a voice made (ch floats a frame), through its volumes, to its sends */
static void send_out(struct xa_voice *v, float *buf, int n)
{
    float g[MIX_MAX_CH];
    for (int c = 0; c < v->ch; c++) g[c] = v->volume * v->chvol[c];
    for (int i = 0; i < n; i++)
        for (int c = 0; c < v->ch; c++) buf[i * v->ch + c] *= g[c];
    for (int k = 0; k < v->nsends; k++) {
        struct send *s = &v->sends[k];
        struct xa_voice *d = s->to;
        if (!d || !d->in) continue;
        for (int i = 0; i < n; i++) {
            const float *x = buf + i * v->ch;
            float *y = d->in + i * d->ch;
            for (int dc = 0; dc < d->ch; dc++) {
                float acc = 0;
                const float *row = s->m + dc * v->ch;
                for (int c = 0; c < v->ch; c++) acc += x[c] * row[c];
                y[dc] += acc;
            }
        }
    }
}

static void src_pass(struct xa_voice *v, int n)
{
    fire_events(v);                         /* buffers flushed since the last pass */
    if (!v->started) return;
    if (v->cb) {
        double need = (double)n * v->fmt.rate * v->ratio / mix_rate() + 2;
        uint64_t have = queued_frames(v);
        uint32_t bytes = have >= need ? 0 : (uint32_t)((need - (double)have) * v->fmt.align);
        cb_call(v->cb, CB_PASS_START, 1, bytes, 0);
    }
    resamp_ratio(&v->rs, v->fmt.rate * (double)v->ratio, mix_rate());
    int k = resamp_run(&v->rs, tmp, n, src_next, v);
    if (k < n) {
        memset(tmp + (size_t)k * v->ch, 0, sizeof(float) * (size_t)(n - k) * v->ch);
        if (k == 0 && v->qn == 0) resamp_init(&v->rs, v->ch);   /* starved: start afresh */
    }
    send_out(v, tmp, n);
    if (v->cb) cb_call(v->cb, CB_PASS_END, 0, 0, 0);
    fire_events(v);
}

static void engine_pull(void *ctx, float *out, int n, uint64_t at)
{
    struct xa_engine *e = ctx;
    pthread_mutex_lock(&e->lock);
    if (e->running && e->master) {
        for (int i = 0; i < e->necb; i++) cb_call(e->ecb[i], 0, 0, 0, 0);
        for (struct xa_voice *v = e->subs; v; v = v->next) memset(v->in, 0, sizeof(float) * (size_t)n * v->ch);
        struct xa_voice *m = e->master;
        memset(m->in, 0, sizeof(float) * (size_t)n * m->ch);
        for (struct xa_voice *v = e->srcs; v; v = v->next) src_pass(v, n);
        for (struct xa_voice *v = e->subs; v; v = v->next) {     /* in order of stage */
            memcpy(tmp, v->in, sizeof(float) * (size_t)n * v->ch);
            send_out(v, tmp, n);
        }
        struct afmt f = { AFMT_FLOAT, mix_rate(), m->ch, 32, 4 * m->ch, afmt_default_mask(m->ch), 0 };
        for (int i = 0; i < n; i++) {
            float lr[2], x[MIX_MAX_CH];
            for (int c = 0; c < m->ch; c++) x[c] = m->in[i * m->ch + c] * m->volume * m->chvol[c];
            afmt_to_stereo(&f, x, lr);
            out[2 * i] += lr[0];
            out[2 * i + 1] += lr[1];
        }
        for (int i = 0; i < e->necb; i++) cb_call(e->ecb[i], 1, 0, 0, 0);
    } else if (e->running) {
        for (struct xa_voice *v = e->srcs; v; v = v->next) fire_events(v);
    }
    pthread_mutex_unlock(&e->lock);
}

static const struct mix_ops engine_ops = { engine_pull, NULL };

/* ---- voices ---- */

#define VOICE(t) ((struct xa_voice *)com_obj(t))
#define LOCK(v) pthread_mutex_lock(&(v)->e->lock)
#define UNLOCK(v) pthread_mutex_unlock(&(v)->e->lock)

static void unlink_voice(struct xa_voice **list, struct xa_voice *v)
{
    for (struct xa_voice **p = list; *p; p = &(*p)->next)
        if (*p == v) {
            *p = v->next;
            return;
        }
}

static void free_voice(struct xa_voice *v)
{
    com_free32(&v->com);
    free(v->in);
    free(v);
}

/* take v out of the graph: no one sends to it any more */
static void drop_voice(struct xa_engine *e, struct xa_voice *v)
{
    unlink_voice(&e->srcs, v);
    unlink_voice(&e->subs, v);
    if (e->master == v) e->master = NULL;
    struct xa_voice *lists[2] = { e->srcs, e->subs };
    for (int l = 0; l < 2; l++)
        for (struct xa_voice *u = lists[l]; u; u = u->next)
            for (int k = 0; k < u->nsends; k++)
                if (u->sends[k].to == v) {
                    memmove(&u->sends[k], &u->sends[k + 1], sizeof u->sends[0] * (size_t)(u->nsends - k - 1));
                    u->nsends--;
                    k--;
                }
}

/* IXAudio2Voice */

static WINAPI void v_details(void *t, uint32_t *d)
{
    struct xa_voice *v = VOICE(t);
    if (!d) return;
    if (v->e->v27) {
        d[0] = v->flags;
        d[1] = (uint32_t)v->ch;
        d[2] = (uint32_t)v->rate;
    } else {
        d[0] = v->flags;
        d[1] = v->flags;
        d[2] = (uint32_t)v->ch;
        d[3] = (uint32_t)v->rate;
    }
}

static WINAPI HRESULT v_setoutputs(void *t, const struct xa_sends *s)
{
    struct xa_voice *v = VOICE(t);
    if (v->kind == MASTER) return XAUDIO2_E_INVALID_CALL;
    LOCK(v);
    HRESULT r = set_sends(v, s);
    UNLOCK(v);
    return r;
}

static WINAPI HRESULT v_seteffects(void *t, const struct xa_chain *c)
{
    VOICE(t)->neffects = c ? c->n : 0;
    return S_OK;
}

static WINAPI HRESULT v_effect_onoff(void *t, uint32_t i, uint32_t op)
{
    return i < VOICE(t)->neffects ? S_OK : E_INVALIDARG;
}

static WINAPI void v_effectstate(void *t, uint32_t i, BOOL *on)
{
    if (on) *on = i < VOICE(t)->neffects;
}

static WINAPI HRESULT v_seteffectparams(void *t, uint32_t i, const void *p, uint32_t n, uint32_t op)
{
    return i < VOICE(t)->neffects ? S_OK : E_INVALIDARG;
}

static WINAPI HRESULT v_geteffectparams(void *t, uint32_t i, void *p, uint32_t n)
{
    if (i >= VOICE(t)->neffects) return E_INVALIDARG;
    if (p) memset(p, 0, n);
    return S_OK;
}

/* filters: kept, not applied ({ type, frequency, one over Q }) */
static WINAPI HRESULT v_setfilter(void *t, const void *p, uint32_t op) { return S_OK; }
static WINAPI void v_getfilter(void *t, float *p)
{
    if (!p) return;
    uint32_t type = 0;                      /* LowPassFilter, wide open */
    memcpy(p, &type, 4);
    p[1] = 1;
    p[2] = 1;
}
static WINAPI HRESULT v_setoutfilter(void *t, void *dest, const void *p, uint32_t op) { return S_OK; }
static WINAPI void v_getoutfilter(void *t, void *dest, float *p) { v_getfilter(t, p); }

static WINAPI HRESULT v_setvolume(void *t, float vol, uint32_t op)
{
    if (!(vol >= -16777216.0f && vol <= 16777216.0f)) return E_INVALIDARG;
    VOICE(t)->volume = vol;
    return S_OK;
}

static WINAPI void v_getvolume(void *t, float *vol)
{
    if (vol) *vol = VOICE(t)->volume;
}

static WINAPI HRESULT v_setchvolumes(void *t, uint32_t n, const float *vols, uint32_t op)
{
    struct xa_voice *v = VOICE(t);
    if (!vols || n != (uint32_t)v->ch) return E_INVALIDARG;
    LOCK(v);
    memcpy(v->chvol, vols, sizeof(float) * n);
    UNLOCK(v);
    return S_OK;
}

static WINAPI void v_getchvolumes(void *t, uint32_t n, float *vols)
{
    struct xa_voice *v = VOICE(t);
    if (vols) memcpy(vols, v->chvol, sizeof(float) * (n < (uint32_t)v->ch ? n : (uint32_t)v->ch));
}

static struct send *send_to(struct xa_voice *v, void *dest)
{
    if (!dest) return v->nsends == 1 ? &v->sends[0] : NULL;
    struct xa_voice *d = VOICE(dest);
    for (int k = 0; k < v->nsends; k++)
        if (v->sends[k].to == d) return &v->sends[k];
    return NULL;
}

static WINAPI HRESULT v_setmatrix(void *t, void *dest, uint32_t src, uint32_t dst, const float *m, uint32_t op)
{
    struct xa_voice *v = VOICE(t);
    if (!m) return E_INVALIDARG;
    LOCK(v);
    struct send *s = send_to(v, dest);
    HRESULT r = E_INVALIDARG;
    if (s && src == (uint32_t)v->ch && dst == (uint32_t)s->to->ch) {
        memcpy(s->m, m, sizeof(float) * src * dst);
        r = S_OK;
    }
    UNLOCK(v);
    return r;
}

static WINAPI void v_getmatrix(void *t, void *dest, uint32_t src, uint32_t dst, float *m)
{
    struct xa_voice *v = VOICE(t);
    if (!m) return;
    LOCK(v);
    struct send *s = send_to(v, dest);
    if (s && src == (uint32_t)v->ch && dst == (uint32_t)s->to->ch) memcpy(m, s->m, sizeof(float) * src * dst);
    UNLOCK(v);
}

static WINAPI void v_destroy(void *t)
{
    struct xa_voice *v = VOICE(t);
    struct xa_engine *e = v->e;
    if (mix_in_thread()) return;            /* not from a callback (XAudio2 forbids it too) */
    pthread_mutex_lock(&e->lock);
    drop_voice(e, v);
    pthread_mutex_unlock(&e->lock);
    free_voice(v);
}

/* IXAudio2SourceVoice */

static WINAPI HRESULT s_start(void *t, uint32_t flags, uint32_t op)
{
    struct xa_voice *v = VOICE(t);
    LOCK(v);
    v->started = 1;
    UNLOCK(v);
    return S_OK;
}

static WINAPI HRESULT s_stop(void *t, uint32_t flags, uint32_t op)
{
    struct xa_voice *v = VOICE(t);
    LOCK(v);
    v->started = 0;
    UNLOCK(v);
    return S_OK;
}

static WINAPI HRESULT s_submit(void *t, const struct xa_buffer *b, const void *wma)
{
    struct xa_voice *v = VOICE(t);
    if (!b || !b->data || !b->bytes || b->loop_count > XAUDIO2_LOOP_INFINITE) return E_INVALIDARG;
    uint32_t frames = b->bytes / (uint32_t)v->fmt.align;
    uint32_t begin = b->play_begin, end = b->play_length ? begin + b->play_length : frames;
    if (begin >= frames || end > frames || end <= begin) return XAUDIO2_E_INVALID_CALL;
    uint32_t lb = b->loop_begin, le = b->loop_length ? lb + b->loop_length : end;
    if (b->loop_count && (lb >= end || le > end || le <= lb)) return XAUDIO2_E_INVALID_CALL;
    LOCK(v);
    if (v->qn >= XAUDIO2_MAX_QUEUED_BUFFERS) {
        UNLOCK(v);
        return XAUDIO2_E_INVALID_CALL;
    }
    struct qbuf *q = &v->q[(v->qh + v->qn) % XAUDIO2_MAX_QUEUED_BUFFERS];
    *q = (struct qbuf){ b->data, b->flags, begin, end, lb, le, b->loop_count, b->ctx, 0 };
    v->qn++;
    UNLOCK(v);
    return S_OK;
}

/* the queue emptied, but for the buffer playing; their ends are told at the next pass */
static WINAPI HRESULT s_flush(void *t)
{
    struct xa_voice *v = VOICE(t);
    LOCK(v);
    unsigned keep = v->started && v->qn && v->q[v->qh % XAUDIO2_MAX_QUEUED_BUFFERS].begun ? 1 : 0;
    for (unsigned i = keep; i < v->qn; i++) event(v, CB_BUFFER_END, v->q[(v->qh + i) % XAUDIO2_MAX_QUEUED_BUFFERS].ctx);
    v->qn = keep;
    UNLOCK(v);
    return S_OK;
}

static WINAPI HRESULT s_discontinuity(void *t)
{
    struct xa_voice *v = VOICE(t);
    LOCK(v);
    if (v->qn) v->q[(v->qh + v->qn - 1) % XAUDIO2_MAX_QUEUED_BUFFERS].flags |= XAUDIO2_END_OF_STREAM;
    UNLOCK(v);
    return S_OK;
}

static WINAPI HRESULT s_exitloop(void *t, uint32_t op)
{
    struct xa_voice *v = VOICE(t);
    LOCK(v);
    if (v->qn) v->q[v->qh % XAUDIO2_MAX_QUEUED_BUFFERS].loops = 0;
    UNLOCK(v);
    return S_OK;
}

static WINAPI void s_getstate(void *t, struct xa_state *s, uint32_t flags)
{
    struct xa_voice *v = VOICE(t);
    if (!s) return;
    LOCK(v);
    s->ctx = v->qn ? v->q[v->qh % XAUDIO2_MAX_QUEUED_BUFFERS].ctx : NULL;
    s->queued = v->qn;
    if (!(flags & XAUDIO2_VOICE_NOSAMPLESPLAYED)) s->samples = v->samples;
    UNLOCK(v);
}

static WINAPI void s_getstate27(void *t, struct xa_state *s) { s_getstate(t, s, 0); }

static WINAPI HRESULT s_setratio(void *t, float r, uint32_t op)
{
    struct xa_voice *v = VOICE(t);
    if (v->flags & XAUDIO2_VOICE_NOPITCH) return XAUDIO2_E_INVALID_CALL;
    if (!(r > 0)) return E_INVALIDARG;
    if (r < 1.0f / 1024) r = 1.0f / 1024;
    if (r > v->max_ratio) r = v->max_ratio;
    v->ratio = r;
    return S_OK;
}

static WINAPI void s_getratio(void *t, float *r)
{
    if (r) *r = VOICE(t)->ratio;
}

static WINAPI HRESULT s_setrate(void *t, uint32_t rate)
{
    struct xa_voice *v = VOICE(t);
    if (rate < 1000 || rate > 200000) return E_INVALIDARG;
    LOCK(v);
    HRESULT r = XAUDIO2_E_INVALID_CALL;
    if (!v->qn) {
        v->fmt.rate = (int)rate;
        v->rate = (int)rate;
        r = S_OK;
    }
    UNLOCK(v);
    return r;
}

/* IXAudio2MasteringVoice */
static WINAPI HRESULT m_getmask(void *t, DWORD *mask)
{
    if (!mask) return E_INVALIDARG;
    *mask = afmt_default_mask(VOICE(t)->ch);
    return S_OK;
}

#define VOICE_METHODS                                                                                              \
    v_details, v_setoutputs, v_seteffects, v_effect_onoff, v_effect_onoff, v_effectstate, v_seteffectparams,   \
        v_geteffectparams, v_setfilter, v_getfilter, v_setoutfilter, v_getoutfilter, v_setvolume, v_getvolume, \
        v_setchvolumes, v_getchvolumes, v_setmatrix, v_getmatrix, v_destroy

COM_VTABLE(src_vt, "IXAudio2SourceVoice", 0, VOICE_METHODS, s_start, s_stop, s_submit, s_flush, s_discontinuity,
           s_exitloop, s_getstate, s_setratio, s_getratio, s_setrate);
COM_VTABLE(sub_vt, "IXAudio2SubmixVoice", 0, VOICE_METHODS);
COM_VTABLE(master_vt, "IXAudio2MasteringVoice", 0, VOICE_METHODS, m_getmask);
COM_VTABLE(src27_vt, "IXAudio27SourceVoice", 0, VOICE_METHODS, s_start, s_stop, s_submit, s_flush, s_discontinuity,
           s_exitloop, s_getstate27, s_setratio, s_getratio, s_setrate);
COM_VTABLE(sub27_vt, "IXAudio27SubmixVoice", 0, VOICE_METHODS);
COM_VTABLE(master27_vt, "IXAudio27MasteringVoice", 0, VOICE_METHODS);

static struct xa_voice *new_voice(struct xa_engine *e, int kind, int ch, int rate, uint32_t flags)
{
    struct xa_voice *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->e = e;
    v->kind = kind;
    v->ch = ch;
    v->rate = rate;
    v->flags = flags;
    v->volume = 1;
    for (int c = 0; c < MIX_MAX_CH; c++) v->chvol[c] = 1;
    v->ratio = 1;
    const void *const *vt = kind == SRC ? (e->v27 ? VT(src27_vt) : VT(src_vt)) :
                            kind == SUB ? (e->v27 ? VT(sub27_vt) : VT(sub_vt)) :
                            (e->v27 ? VT(master27_vt) : VT(master_vt));
    v->com.vt[0] = vt;
    v->com.refs = 1;
    if (kind != SRC && !(v->in = calloc((size_t)MIX_MAX_PERIOD * (size_t)ch, sizeof(float)))) {
        free(v);
        return NULL;
    }
    return v;
}

static HRESULT create_source(struct xa_engine *e, void **out, const void *wfx, uint32_t flags, float max_ratio,
                             void *cb, const struct xa_sends *sends, const struct xa_chain *chain)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    struct afmt f;
    if (!wfx || afmt_read(&f, wfx)) return E_INVALIDARG;     /* XAUDIO2_E_INVALID_CALL in Windows too */
    if (max_ratio > XAUDIO2_MAX_FREQ_RATIO) max_ratio = XAUDIO2_MAX_FREQ_RATIO;
    struct xa_voice *v = new_voice(e, SRC, f.channels, f.rate, flags);
    if (!v) return E_OUTOFMEMORY;
    v->fmt = f;
    v->cb = cb;
    v->max_ratio = max_ratio >= 1.0f / 1024 ? max_ratio : XAUDIO2_DEFAULT_FREQ_RATIO;
    resamp_init(&v->rs, v->ch);
    v->neffects = chain ? chain->n : 0;
    pthread_mutex_lock(&e->lock);
    HRESULT r = set_sends(v, sends);
    if (r >= 0) {
        v->next = e->srcs;
        e->srcs = v;
    }
    pthread_mutex_unlock(&e->lock);
    if (r < 0) {
        free_voice(v);
        return r;
    }
    *out = com_iface(&v->com, 0);
    return S_OK;
}

static HRESULT create_submix(struct xa_engine *e, void **out, uint32_t ch, uint32_t rate, uint32_t flags,
                             uint32_t stage, const struct xa_sends *sends, const struct xa_chain *chain)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (ch < 1 || ch > MIX_MAX_CH || rate < 1000 || rate > 200000) return E_INVALIDARG;
    struct xa_voice *v = new_voice(e, SUB, (int)ch, (int)rate, flags);
    if (!v) return E_OUTOFMEMORY;
    v->stage = (int)stage;
    v->neffects = chain ? chain->n : 0;
    pthread_mutex_lock(&e->lock);
    HRESULT r = set_sends(v, sends);
    if (r >= 0) {                           /* kept in order of stage */
        struct xa_voice **p = &e->subs;
        while (*p && (*p)->stage <= v->stage) p = &(*p)->next;
        v->next = *p;
        *p = v;
    }
    pthread_mutex_unlock(&e->lock);
    if (r < 0) {
        free_voice(v);
        return r;
    }
    *out = com_iface(&v->com, 0);
    return S_OK;
}

static HRESULT create_master(struct xa_engine *e, void **out, uint32_t ch, uint32_t rate, uint32_t flags,
                             const struct xa_chain *chain)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!ch) ch = 2;
    if (!rate) rate = (uint32_t)mix_rate();
    if (ch > MIX_MAX_CH || rate < 1000 || rate > 200000) return E_INVALIDARG;
    pthread_mutex_lock(&e->lock);
    int had = e->master != NULL;
    pthread_mutex_unlock(&e->lock);
    if (had) return XAUDIO2_E_INVALID_CALL;
    struct xa_voice *v = new_voice(e, MASTER, (int)ch, (int)rate, flags);
    if (!v) return E_OUTOFMEMORY;
    v->neffects = chain ? chain->n : 0;
    pthread_mutex_lock(&e->lock);
    e->master = v;
    pthread_mutex_unlock(&e->lock);
    *out = com_iface(&v->com, 0);
    return S_OK;
}

/* ---- IXAudio2 ---- */

#define ENG(t) ((struct xa_engine *)com_obj(t))

static void engine_destroy(struct comobj *o)
{
    struct xa_engine *e = (struct xa_engine *)o;
    if (e->ms) mix_remove(e->ms);
    struct xa_voice *lists[2] = { e->srcs, e->subs };
    for (int l = 0; l < 2; l++)
        for (struct xa_voice *v = lists[l], *n; v; v = n) {
            n = v->next;
            free_voice(v);
        }
    if (e->master) free_voice(e->master);
    pthread_mutex_destroy(&e->lock);
    free(e);
}

static WINAPI HRESULT x_qi(void *t, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    struct xa_engine *e = ENG(t);
    if (guid_eq(iid, &IID_IUnknown_) || (e->v27 && guid_eq(iid, &IID_IXAudio27)) ||
        (!e->v27 && (guid_eq(iid, &IID_IXAudio29) || guid_eq(iid, &IID_IXAudio28)))) {
        com_addref(t);
        *out = t;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static WINAPI ULONG x_addref(void *t) { return com_addref(t); }
static WINAPI ULONG x_release(void *t) { return com_release(t); }

static WINAPI HRESULT x_register(void *t, void *cb)
{
    struct xa_engine *e = ENG(t);
    if (!cb) return E_INVALIDARG;
    pthread_mutex_lock(&e->lock);
    HRESULT r = S_OK;
    int i = 0;
    while (i < e->necb && e->ecb[i] != cb) i++;
    if (i == e->necb) {
        if (e->necb < 16) e->ecb[e->necb++] = cb;
        else r = E_OUTOFMEMORY;
    }
    pthread_mutex_unlock(&e->lock);
    return r;
}

static WINAPI void x_unregister(void *t, void *cb)
{
    struct xa_engine *e = ENG(t);
    pthread_mutex_lock(&e->lock);
    for (int i = 0; i < e->necb; i++)
        if (e->ecb[i] == cb) {
            e->ecb[i] = e->ecb[--e->necb];
            break;
        }
    pthread_mutex_unlock(&e->lock);
}

static WINAPI HRESULT x_createsource(void *t, void **out, const void *wfx, uint32_t flags, float max_ratio, void *cb,
                                     const struct xa_sends *sends, const struct xa_chain *chain)
{
    return create_source(ENG(t), out, wfx, flags, max_ratio, cb, sends, chain);
}

static WINAPI HRESULT x_createsubmix(void *t, void **out, uint32_t ch, uint32_t rate, uint32_t flags, uint32_t stage,
                                     const struct xa_sends *sends, const struct xa_chain *chain)
{
    return create_submix(ENG(t), out, ch, rate, flags, stage, sends, chain);
}

static WINAPI HRESULT x_createmaster(void *t, void **out, uint32_t ch, uint32_t rate, uint32_t flags,
                                     const WCHAR *device, const struct xa_chain *chain, uint32_t category)
{
    return create_master(ENG(t), out, ch, rate, flags, chain);
}

static WINAPI HRESULT x_createmaster27(void *t, void **out, uint32_t ch, uint32_t rate, uint32_t flags,
                                       uint32_t index, const struct xa_chain *chain)
{
    if (index != 0) return E_INVALIDARG;
    return create_master(ENG(t), out, ch, rate, flags, chain);
}

static WINAPI HRESULT x_start(void *t)
{
    struct xa_engine *e = ENG(t);
    pthread_mutex_lock(&e->lock);
    e->running = 1;
    pthread_mutex_unlock(&e->lock);
    return S_OK;
}

static WINAPI void x_stop(void *t)
{
    struct xa_engine *e = ENG(t);
    pthread_mutex_lock(&e->lock);
    e->running = 0;
    pthread_mutex_unlock(&e->lock);
}

static WINAPI HRESULT x_commit(void *t, uint32_t op) { return S_OK; }

static WINAPI void x_perf(void *t, struct xa_perf *p)
{
    struct xa_engine *e = ENG(t);
    if (!p) return;
    memset(p, 0, sizeof *p);
    pthread_mutex_lock(&e->lock);
    for (struct xa_voice *v = e->srcs; v; v = v->next) {
        p->total_src++;
        if (v->started) p->active_src++;
    }
    for (struct xa_voice *v = e->subs; v; v = v->next) p->active_sub++;
    pthread_mutex_unlock(&e->lock);
    p->resamplers = p->active_src;
    p->latency = (uint32_t)mix_latency();
    p->glitches = e->glitches;
}

static WINAPI void x_debug(void *t, const void *cfg, void *reserved) {}

/* 2.7: the one device, and Initialize */
static WINAPI HRESULT x_devcount(void *t, uint32_t *n)
{
    if (!n) return E_INVALIDARG;
    *n = 1;
    return S_OK;
}

static WINAPI HRESULT x_devdetails(void *t, uint32_t index, uint8_t *d)
{
    if (!d || index) return E_INVALIDARG;
    memset(d, 0, 512 + 512 + 4 + 40);
    static const char id[] = "ditto-sound", name[] = "Ditto sound";
    for (int i = 0; id[i]; i++) d[2 * i] = (uint8_t)id[i];
    for (int i = 0; name[i]; i++) d[512 + 2 * i] = (uint8_t)name[i];
    uint32_t role = 0xf;                    /* GlobalDefaultDevice */
    memcpy(d + 1024, &role, 4);
    /* WAVEFORMATEXTENSIBLE: float stereo at the mixer's rate */
    uint8_t *w = d + 1028;
    uint16_t tag = 0xfffe, ch = 2, align = 8, bits = 32, extra = 22, valid = 32;
    uint32_t rate = (uint32_t)mix_rate(), avg = rate * 8, mask = 3;
    static const uint8_t ieee_float[16] = { 3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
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
    return S_OK;
}

static WINAPI HRESULT x_initialize(void *t, uint32_t flags, uint32_t processor) { return S_OK; }

COM_VTABLE(x29_vt, "IXAudio2", 0, x_qi, x_addref, x_release, x_register, x_unregister, x_createsource,
           x_createsubmix, x_createmaster, x_start, x_stop, x_commit, x_perf, x_debug);
COM_VTABLE(x27_vt, "IXAudio27", 0, x_qi, x_addref, x_release, x_devcount, x_devdetails, x_initialize, x_register,
           x_unregister, x_createsource, x_createsubmix, x_createmaster27, x_start, x_stop, x_commit, x_perf, x_debug);

static struct xa_engine *new_engine(int v27)
{
    struct xa_engine *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    com_init(&e->com, engine_destroy);
    e->com.vt[0] = v27 ? VT(x27_vt) : VT(x29_vt);
    e->v27 = v27;
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&e->lock, &a);
    pthread_mutexattr_destroy(&a);
    e->running = 1;                         /* the engine starts started */
    e->ms = mix_add(&engine_ops, e);
    if (!e->ms) {
        pthread_mutex_destroy(&e->lock);
        free(e);
        return NULL;
    }
    return e;
}

WINAPI HRESULT xaudio2_XAudio2Create(void **out, uint32_t flags, uint32_t processor)
{
    if (!out) return E_INVALIDARG;
    struct xa_engine *e = new_engine(0);
    *out = e ? com_iface(&e->com, 0) : NULL;
    return e ? S_OK : E_OUTOFMEMORY;
}

WINAPI HRESULT xaudio2_XAudio2CreateWithVersionInfo(void **out, uint32_t flags, uint32_t processor, uint32_t ntddi)
{
    return xaudio2_XAudio2Create(out, flags, processor);
}

/* CoCreateInstance(CLSID_XAudio2) of 2.5-2.7 */
HRESULT xaudio2_class(const void *clsid, const void *iid, void **out)
{
    int ours = 0;
    for (size_t i = 0; i < sizeof CLSID_XAudio2 / sizeof *CLSID_XAudio2; i++) ours |= guid_eq(clsid, &CLSID_XAudio2[i]);
    if (!ours) return REGDB_E_CLASSNOTREG;
    struct xa_engine *e = new_engine(1);
    if (!e) return E_OUTOFMEMORY;
    HRESULT r = x_qi(com_iface(&e->com, 0), iid, out);
    com_release(com_iface(&e->com, 0));
    return r;
}

/* ---- effects: objects that are accepted and do nothing ---- */

struct fx {
    struct comobj com;
};

static void fx_destroy(struct comobj *o) { free(o); }
static WINAPI HRESULT fx_qi(void *t, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    com_addref(t);
    *out = t;
    return S_OK;
}
static WINAPI ULONG fx_addref(void *t) { return com_addref(t); }
static WINAPI ULONG fx_release(void *t) { return com_release(t); }
static WINAPI HRESULT fx_ok(void *t) { return S_OK; }

COM_VTABLE(fx_vt, "IXAPO", 0, fx_qi, fx_addref, fx_release, fx_ok, fx_ok, fx_ok, fx_ok, fx_ok, fx_ok, fx_ok, fx_ok,
           fx_ok, fx_ok, fx_ok, fx_ok);

static HRESULT new_fx(void **out)
{
    if (!out) return E_INVALIDARG;
    struct fx *f = calloc(1, sizeof *f);
    *out = NULL;
    if (!f) return E_OUTOFMEMORY;
    com_init(&f->com, fx_destroy);
    f->com.vt[0] = VT(fx_vt);
    *out = com_iface(&f->com, 0);
    return S_OK;
}

WINAPI HRESULT xaudio2_CreateAudioVolumeMeter(void **out) { return new_fx(out); }
WINAPI HRESULT xaudio2_CreateAudioReverb(void **out) { return new_fx(out); }
WINAPI HRESULT xapofx_CreateFX(const void *clsid, void **out, const void *init, uint32_t n) { return new_fx(out); }

/* ---- X3DAudio ---- */

/* the handle (20 bytes): the speakers' mask, the speed of sound */
static void x3d_init(uint32_t mask, float speed, uint8_t *h)
{
    memset(h, 0, 20);
    memcpy(h, &mask, 4);
    memcpy(h + 4, &speed, 4);
}

WINAPI HRESULT x3daudio_X3DAudioInitialize(uint32_t mask, float speed, uint8_t *h)
{
    if (!h || !(speed > 0)) return E_INVALIDARG;
    x3d_init(mask, speed, h);
    return S_OK;
}

struct v3 { float x, y, z; };

static struct v3 v3sub(struct v3 a, struct v3 b) { return (struct v3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static float v3dot(struct v3 a, struct v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static struct v3 v3cross(struct v3 a, struct v3 b)
{
    return (struct v3){ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

/* a distance curve: points (distance, value) by the scaled distance */
static float curve_at(const uint8_t *c, int ps, float d)
{
    const float *pts;
    uint32_t n;
    memcpy(&pts, c, sizeof pts);
    if (ps == 4) pts = (const float *)(uintptr_t)*(const uint32_t *)c;
    memcpy(&n, c + ps, 4);
    if (!pts || !n) return 1;
    if (d <= pts[0]) return pts[1];
    for (uint32_t i = 1; i < n; i++)
        if (d <= pts[2 * i]) {
            float x0 = pts[2 * (i - 1)], x1 = pts[2 * i], y0 = pts[2 * (i - 1) + 1], y1 = pts[2 * i + 1];
            return x1 > x0 ? y0 + (y1 - y0) * (d - x0) / (x1 - x0) : y1;
        }
    return pts[2 * n - 1];
}

/* the speakers' directions (radians clockwise from the front) for a mask's bits */
static const float speaker_angle[18] = { -0.5236f, 0.5236f, 0, -10, -2.4435f, 2.4435f, -0.2618f, 0.2618f, 3.1416f,
                                         -1.5708f, 1.5708f, 0, -0.5236f, 0, 0.5236f, -2.4435f, 3.1416f, 2.4435f };

/* X3DAudioCalculate: the matrix (distance and direction), angle,
 * distance and Doppler factor; ps is the size of the program's pointers */
static void x3d_calc(const uint8_t *h, const uint8_t *ls, const uint8_t *em, uint32_t flags, uint8_t *dsp, int ps)
{
#define PTR(base, off) (ps == 8 ? *(const uint8_t *const *)(const void *)((base) + (off)) \
                                : (const uint8_t *)(uintptr_t)*(const uint32_t *)(const void *)((base) + (off)))
    if (!h || !ls || !em || !dsp) return;
    uint32_t mask;
    float speed;
    memcpy(&mask, h, 4);
    memcpy(&speed, h + 4, 4);
    struct v3 lf, lt, lp, lv, ep, ev;
    memcpy(&lf, ls, 12);
    memcpy(&lt, ls + 12, 12);
    memcpy(&lp, ls + 24, 12);
    memcpy(&lv, ls + 36, 12);
    /* the emitter: cone, front, top, position, velocity, inner radius and
     * angle, channels, channel radius, azimuths, the five curves, scalers */
    const uint8_t *e = em + ps;
    memcpy(&ep, e + 24, 12);
    memcpy(&ev, e + 36, 12);
    uint32_t nch;
    float chradius, scaler, doppler_scaler;
    memcpy(&nch, e + 56, 4);
    memcpy(&chradius, e + 60, 4);
    const uint8_t *az = PTR(e, 64), *volcurve = PTR(e, 64 + ps);
    memcpy(&scaler, e + 64 + 6 * ps, 4);
    memcpy(&doppler_scaler, e + 68 + 6 * ps, 4);
    if (!(scaler > 0)) scaler = 1;
    float *matrix = (float *)(void *)PTR(dsp, 0);
    uint32_t src, dst;
    memcpy(&src, dsp + 2 * ps, 4);
    memcpy(&dst, dsp + 2 * ps + 4, 4);

    struct v3 d = v3sub(ep, lp);
    float dist = sqrtf(v3dot(d, d));
    /* the listener's right, and the direction in its plane */
    struct v3 right = v3cross(lt, lf);
    float fx = v3dot(d, lf), rx = v3dot(d, right);
    float angle = dist > 1e-6f ? atan2f(rx, fx) : 0;
    float gain = volcurve ? curve_at(volcurve, ps, dist / scaler) : (dist / scaler > 1 ? scaler / dist : 1);
    if (flags & 0x1 && matrix && src && dst) {          /* X3DAUDIO_CALCULATE_MATRIX */
        int sp[18], nsp = 0;
        for (int b = 0; b < 18 && nsp < (int)dst; b++)
            if (mask & (1u << b)) sp[nsp++] = b;
        memset(matrix, 0, sizeof(float) * src * dst);
        for (uint32_t c = 0; c < src; c++) {
            float a = angle;
            if (nch > 1 && az) {
                float ca;
                memcpy(&ca, az + 4 * c, 4);
                if (ca > 6.3f) continue;                /* X3DAUDIO_2PI and over: the LFE */
                a += ca;
            }
            /* between the two nearest speakers (by angle), equal power */
            int best = -1, second = -1;
            float bd = 10, sd = 10;
            for (int k = 0; k < nsp; k++) {
                float sa = speaker_angle[sp[k]];
                if (sa < -9) continue;
                float diff = fabsf(remainderf(a - sa, 6.2832f));
                if (diff < bd) {
                    second = best, sd = bd;
                    best = k, bd = diff;
                } else if (diff < sd) second = k, sd = diff;
            }
            if (best < 0) {
                for (uint32_t k = 0; k < dst; k++) matrix[k * src + c] = gain / (float)src;
                continue;
            }
            float wb = second < 0 || bd + sd < 1e-6f ? 1 : sd / (bd + sd), ws = 1 - wb;
            matrix[(uint32_t)best * src + c] += gain * sqrtf(wb) / (nch > 1 ? sqrtf((float)nch) : 1);
            if (second >= 0) matrix[(uint32_t)second * src + c] += gain * sqrtf(ws) / (nch > 1 ? sqrtf((float)nch) : 1);
        }
    }
    float *delay = (float *)(void *)PTR(dsp, ps);
    if ((flags & 0x2) && delay)                         /* X3DAUDIO_CALCULATE_DELAY */
        for (uint32_t k = 0; k < dst; k++) delay[k] = 0;
    float one = 1, zero = 0, dop = 1;
    if (flags & 0x20) {                                 /* X3DAUDIO_CALCULATE_DOPPLER */
        float lvc = dist > 1e-6f ? v3dot(lv, d) / dist : 0, evc = dist > 1e-6f ? v3dot(ev, d) / dist : 0;
        float s = speed > 0 ? speed : 343.5f, ds = doppler_scaler > 0 ? doppler_scaler : 1;
        float num = s - ds * lvc, den = s - ds * evc;
        dop = den > 1e-3f ? num / den : 1;
        if (dop < 0.25f) dop = 0.25f;
        if (dop > 4) dop = 4;
        memcpy(dsp + 2 * ps + 32, &evc, 4);
        memcpy(dsp + 2 * ps + 36, &lvc, 4);
    }
    memcpy(dsp + 2 * ps + 8, &one, 4);                  /* LPF direct and reverb: open */
    memcpy(dsp + 2 * ps + 12, &one, 4);
    memcpy(dsp + 2 * ps + 16, &zero, 4);                /* reverb level */
    memcpy(dsp + 2 * ps + 20, &dop, 4);
    memcpy(dsp + 2 * ps + 24, &angle, 4);
    memcpy(dsp + 2 * ps + 28, &dist, 4);
    (void)chradius;
#undef PTR
}

WINAPI void x3daudio_X3DAudioCalculate(const uint8_t *h, const uint8_t *ls, const uint8_t *em, uint32_t flags,
                                       uint8_t *dsp)
{
    x3d_calc(h, ls, em, flags, dsp, 8);
}

/* for 32-bit programs (gameio32.c): their structures' pointers are 4 bytes */
void x3d_calc32(const uint8_t *h, const uint8_t *ls, const uint8_t *em, uint32_t flags, uint8_t *dsp)
{
    x3d_calc(h, ls, em, flags, dsp, 4);
}
