/*
 * winmm.c: the Windows multimedia library (winmm.dll): its timers, wave
 * output, joysticks and MCI.
 *
 * Wave output plays through the process's mixer (audio.c), which owns
 * /dev/dsp: every open device is one of its streams, so waveOut is heard
 * together with DirectSound, XAudio2 and WASAPI.  Samples may be 8, 16,
 * 24 or 32-bit integers or 32-bit floats, one to eight channels, at any
 * rate; a buffer is handed back the way the program asked (a callback
 * function, a window or thread message, or an event) once the card has
 * played its last frame, and the position a program asks for is what the
 * card has really played.  Without a card, or when another program has
 * /dev/dsp, the mixer's clock plays in real time and silence: buffers
 * come back when they would have been heard, so a game runs at the speed
 * it expects and its music keeps time.
 *
 * There is no CD drive: MCI reports it as absent, which programs are
 * written to handle.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "audio.h"
#include "handle.h"
#include "pe32.h"
#include "w64.h"

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);
WINAPI DWORD k32_WaitForSingleObject(HANDLE h, DWORD ms);
WINAPI BOOL k32_CloseHandle(HANDLE h);
WINAPI BOOL k32_SetEvent(HANDLE h);
WINAPI BOOL k32_PulseEvent(HANDLE h);
WINAPI BOOL user32_PostMessageA(HANDLE hwnd, UINT msg, uint64_t wp, int64_t lp);
WINAPI BOOL user32_PostThreadMessageA(DWORD tid, UINT msg, uint64_t wp, int64_t lp);
WINAPI DWORD k32_GetCurrentThreadId(void);

typedef UINT MMRESULT;
#define MMSYSERR_NOERROR 0
#define MMSYSERR_ERROR 1
#define MMSYSERR_BADDEVICEID 2
#define MMSYSERR_ALLOCATED 4
#define MMSYSERR_INVALHANDLE 5
#define MMSYSERR_NODRIVER 6
#define MMSYSERR_NOMEM 7
#define MMSYSERR_NOTSUPPORTED 8
#define MMSYSERR_INVALFLAG 10
#define MMSYSERR_INVALPARAM 11
#define WAVERR_BADFORMAT 32
#define WAVERR_STILLPLAYING 33
#define WAVERR_UNPREPARED 34
#define TIMERR_NOCANDO 97
#define JOYERR_UNPLUGGED 167

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}

static uint64_t boot_ns;

/* ---- time ---- */

WINAPI DWORD winmm_timeGetTime(void)
{
    if (!boot_ns) boot_ns = now_ns() - 1000000000ull * 5;   /* never 0 at the start */
    return (DWORD)((now_ns() - boot_ns) / 1000000u);
}

WINAPI MMRESULT winmm_timeBeginPeriod(UINT ms) { return ms ? MMSYSERR_NOERROR : TIMERR_NOCANDO; }
WINAPI MMRESULT winmm_timeEndPeriod(UINT ms) { return ms ? MMSYSERR_NOERROR : TIMERR_NOCANDO; }

WINAPI MMRESULT winmm_timeGetDevCaps(UINT *caps, UINT size)
{
    if (!caps || size < 8) return TIMERR_NOCANDO;
    caps[0] = 1;
    caps[1] = 1000000;
    return MMSYSERR_NOERROR;
}

/* MMTIME: a type, then a union; the types below are the ones Windows fills */
#define TIME_MS 1
#define TIME_SAMPLES 2
#define TIME_BYTES 4

struct mmtime {
    UINT type;
    DWORD value;
    DWORD more[2];
};

WINAPI MMRESULT winmm_timeGetSystemTime(struct mmtime *t, UINT size)
{
    if (!t || size < 8) return MMSYSERR_INVALPARAM;
    t->type = TIME_MS;
    t->value = winmm_timeGetTime();
    return MMSYSERR_NOERROR;
}

/* timeSetEvent: a thread per timer, calling back or setting an event */
#define TIME_PERIODIC 1
#define TIME_CALLBACK_EVENT_SET 0x10
#define TIME_CALLBACK_EVENT_PULSE 0x20
#define TIME_KILL_SYNCHRONOUS 0x100

typedef void (WINAPI *timer_fn)(UINT id, UINT msg, uint64_t user, uint64_t a, uint64_t b);

struct mmtimer {
    UINT id;
    UINT delay;
    UINT flags;
    void *cb;
    uint64_t user;
    int dead;
    HANDLE thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    struct mmtimer *next;
};

static pthread_mutex_t timers_lock = PTHREAD_MUTEX_INITIALIZER;
static struct mmtimer *timers;
static UINT next_timer = 1;

static void deadline_after(struct timespec *ts, uint64_t at_ns)
{
    /* condition variables wait on CLOCK_REALTIME: turn a monotonic
     * deadline into one */
    struct timespec rt;
    clock_gettime(CLOCK_REALTIME, &rt);
    uint64_t n = now_ns();
    uint64_t wait = at_ns > n ? at_ns - n : 0;
    uint64_t r = (uint64_t)rt.tv_sec * 1000000000u + rt.tv_nsec + wait;
    ts->tv_sec = r / 1000000000u;
    ts->tv_nsec = r % 1000000000u;
}

static WINAPI DWORD timer_thread(void *arg)
{
    struct mmtimer *t = arg;
    uint64_t next = now_ns() + (uint64_t)t->delay * 1000000u;
    pthread_mutex_lock(&t->lock);
    for (;;) {
        while (!t->dead && now_ns() < next) {
            struct timespec ts;
            deadline_after(&ts, next);
            pthread_cond_timedwait(&t->cond, &t->lock, &ts);
        }
        if (t->dead) break;
        pthread_mutex_unlock(&t->lock);
        if (t->flags & TIME_CALLBACK_EVENT_SET) k32_SetEvent(t->cb);
        else if (t->flags & TIME_CALLBACK_EVENT_PULSE) k32_PulseEvent(t->cb);
        else ((timer_fn)t->cb)(t->id, 0, t->user, 0, 0);
        pthread_mutex_lock(&t->lock);
        if (!(t->flags & TIME_PERIODIC)) break;
        next += (uint64_t)(t->delay ? t->delay : 1) * 1000000u;
        uint64_t n = now_ns();
        if (next + 1000000000u < n) next = n;       /* far behind (a stop in a debugger): start again */
    }
    pthread_mutex_unlock(&t->lock);
    return 0;
}

WINAPI UINT winmm_timeSetEvent(UINT delay, UINT resolution, void *cb, uint64_t user, UINT flags)
{
    if (!cb) return 0;
    struct mmtimer *t = calloc(1, sizeof *t);
    if (!t) return 0;
    t->delay = delay;
    t->flags = flags;
    t->cb = cb;
    t->user = user;
    pthread_mutex_init(&t->lock, NULL);
    pthread_cond_init(&t->cond, NULL);
    pthread_mutex_lock(&timers_lock);
    t->id = next_timer++;
    t->next = timers;
    timers = t;
    pthread_mutex_unlock(&timers_lock);
    t->thread = k32_CreateThread(NULL, 0, timer_thread, t, 0, NULL);
    if (!t->thread) {
        pthread_mutex_lock(&timers_lock);
        timers = t->next;
        pthread_mutex_unlock(&timers_lock);
        free(t);
        return 0;
    }
    return t->id;
}

WINAPI MMRESULT winmm_timeKillEvent(UINT id)
{
    pthread_mutex_lock(&timers_lock);
    struct mmtimer **p = &timers;
    while (*p && (*p)->id != id) p = &(*p)->next;
    struct mmtimer *t = *p;
    if (t) *p = t->next;
    pthread_mutex_unlock(&timers_lock);
    if (!t) return MMSYSERR_INVALPARAM;
    pthread_mutex_lock(&t->lock);
    t->dead = 1;
    pthread_cond_signal(&t->cond);
    pthread_mutex_unlock(&t->lock);
    /* a callback may kill its own timer: then it can't be waited for */
    if (k32_WaitForSingleObject(t->thread, 0) != 0) {
        extern WINAPI DWORD k32_GetCurrentThreadId(void);
        extern WINAPI DWORD k32_GetThreadId(HANDLE h);
        if (k32_GetThreadId(t->thread) != k32_GetCurrentThreadId()) k32_WaitForSingleObject(t->thread, 0xffffffffu);
        else {
            k32_CloseHandle(t->thread);     /* the thread frees nothing; it ends after this return */
            return MMSYSERR_NOERROR;
        }
    }
    k32_CloseHandle(t->thread);
    pthread_mutex_destroy(&t->lock);
    pthread_cond_destroy(&t->cond);
    free(t);
    return MMSYSERR_NOERROR;
}

/* ---- wave output ----
 * A device is a stream of the mixer (audio.c).  Its buffers are read in
 * order as the mixer asks for frames, turned into stereo floats at the
 * mixer's rate (any of the formats afmt_read takes), scaled by the
 * device's volume and added in.  A buffer is handed back once the card
 * has played its last frame: the mixer says after each pass how far the
 * card has got, and a buffer remembers the pass that mixed its end.  The
 * hand-back itself (WHDR_DONE, then the callback the program chose) is
 * done by the device's own thread, as winmm's is, so a program's
 * callback never holds up the mixer.  waveOutGetPosition says what the
 * card has played: after each pass the device notes how many of its bytes
 * were mixed by then, and the card's position finds the bytes among those
 * notes.
 *
 * 32-bit programs (gameio32.c) come in through the same functions with
 * abi32 set: their WAVEHDR is laid out with 4-byte pointers, and their
 * callback function is 32-bit code. */

#pragma pack(push, 1)
struct waveformatex {
    WORD tag, channels;
    DWORD rate, avg_bytes;
    WORD align, bits, extra;
};
#pragma pack(pop)

#define WHDR_DONE 1
#define WHDR_PREPARED 2
#define WHDR_BEGINLOOP 4
#define WHDR_ENDLOOP 8
#define WHDR_INQUEUE 0x10

#define WAVE_FORMAT_QUERY 1
#define WAVE_MAPPER 0xffffffffu

#define CALLBACK_TYPEMASK 0x70000
#define CALLBACK_NULL 0
#define CALLBACK_WINDOW 0x10000
#define CALLBACK_THREAD 0x20000
#define CALLBACK_FUNCTION 0x30000
#define CALLBACK_EVENT 0x50000

#define WOM_OPEN 0x3BB
#define WOM_CLOSE 0x3BC
#define WOM_DONE 0x3BD

typedef void (WINAPI *wave_fn)(void *hwo, UINT msg, uint64_t inst, uint64_t a, uint64_t b);

/* a buffer the program gave, from waveOutWrite until it is handed back */
struct wq {
    uint8_t *hdr;                   /* the program's WAVEHDR */
    const uint8_t *data;
    uint32_t len, loops_left;
    int ended;                      /* 1: its last byte was mixed this pass; 2: end_mix says when */
    uint64_t end_mix;               /* the mixed frame by which its last byte was mixed */
    struct wq *next;
};

#define NCHECK 256                  /* notes of the bytes mixed, one a pass (over a second at 256 frames) */
#define NWAVE 32

struct waveout {
    int slot, abi32;
    struct afmt fmt;
    DWORD cbtype;
    uint64_t cb, inst;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    struct wq *head, *tail;         /* written and not yet handed back */
    struct wq *rd;                  /* the first not wholly mixed */
    uint32_t rd_off;
    struct wq *done, *done_tail;    /* to hand back (the device's thread) */
    int notifying;                  /* the thread is handing one back */
    int paused, quit;
    DWORD volume;
    struct resamp rs;
    uint64_t consumed;              /* bytes mixed since open or reset */
    uint64_t ck_frame[NCHECK], ck_bytes[NCHECK];
    unsigned nck;
    struct mix_stream *ms;
    HANDLE thread;
    DWORD thread_id;
};

static struct waveout *waves[NWAVE];
static pthread_mutex_t waves_lock = PTHREAD_MUTEX_INITIALIZER;
static DWORD wave_volume = 0xffffffffu;     /* waveOutSetVolume on the device rather than a handle */

#define WAVE_HANDLE_BASE 0x57000010u

static void *wave_handle(const struct waveout *w) { return (void *)(uintptr_t)(WAVE_HANDLE_BASE + 16u * (uint32_t)w->slot); }

static struct waveout *wave_of(void *h)
{
    uint64_t v = (uint64_t)(uintptr_t)h;
    if (v < WAVE_HANDLE_BASE || (v - WAVE_HANDLE_BASE) % 16 || (v - WAVE_HANDLE_BASE) / 16 >= NWAVE) return NULL;
    return waves[(v - WAVE_HANDLE_BASE) / 16];
}

/* the WAVEHDR's fields, in either layout */
static const uint8_t *hdr_data(int abi32, const uint8_t *h)
{
    if (abi32) return (const uint8_t *)(uintptr_t)*(const uint32_t *)h;
    const uint8_t *p;
    memcpy(&p, h, sizeof p);
    return p;
}
static DWORD hdr_length(int abi32, const uint8_t *h) { return *(const DWORD *)(h + (abi32 ? 4 : 8)); }
static DWORD *hdr_flags(int abi32, uint8_t *h) { return (DWORD *)(h + (abi32 ? 16 : 24)); }
static DWORD hdr_loops(int abi32, const uint8_t *h) { return *(const DWORD *)(h + (abi32 ? 20 : 28)); }
static UINT hdr_size(int abi32) { return abi32 ? 32 : 48; }

static void set_flags(DWORD *f, DWORD set, DWORD clear)
{
    DWORD o = __atomic_load_n(f, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(f, &o, (o & ~clear) | set, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
        ;
}

static void notify(struct waveout *w, UINT msg, uint8_t *hdr)
{
    void *hwo = wave_handle(w);
    switch (w->cbtype) {
    case CALLBACK_FUNCTION:
        if (!w->cb) break;
        if (w->abi32) {
            uint32_t a[5] = { (uint32_t)(uintptr_t)hwo, msg, (uint32_t)w->inst, (uint32_t)(uintptr_t)hdr, 0 };
            pe32_run32((uint32_t)w->cb, a, 5);
        } else ((wave_fn)(uintptr_t)w->cb)(hwo, msg, w->inst, (uint64_t)(uintptr_t)hdr, 0);
        break;
    case CALLBACK_WINDOW:
        if (w->cb) user32_PostMessageA((HANDLE)(uintptr_t)w->cb, msg, (uint64_t)(uintptr_t)hwo, (int64_t)(intptr_t)hdr);
        break;
    case CALLBACK_THREAD:
        user32_PostThreadMessageA((DWORD)w->cb, msg, (uint64_t)(uintptr_t)hwo, (int64_t)(intptr_t)hdr);
        break;
    case CALLBACK_EVENT:
        if (w->cb) k32_SetEvent((HANDLE)(uintptr_t)w->cb);
        break;
    }
}

/* The resampler's source: the next frame of the queue, as stereo.  Lock held. */
static int wave_next(void *ctx, float *frame)
{
    struct waveout *w = ctx;
    for (;;) {
        struct wq *q = w->rd;
        if (!q) return 0;
        if (q->len - w->rd_off >= (uint32_t)w->fmt.align) {
            float raw[MIX_MAX_CH];
            afmt_frame(&w->fmt, q->data + w->rd_off, raw);
            afmt_to_stereo(&w->fmt, raw, frame);
            w->rd_off += (uint32_t)w->fmt.align;
            w->consumed += (uint64_t)w->fmt.align;
            return 1;
        }
        if (q->loops_left > 1) {
            q->loops_left--;
            w->rd_off = 0;
            if (q->len < (uint32_t)w->fmt.align) q->loops_left = 1;
            continue;
        }
        q->ended = 1;
        w->rd = q->next;
        w->rd_off = 0;
    }
}

static void wave_pull(void *ctx, float *out, int n, uint64_t at)
{
    struct waveout *w = ctx;
    static float tmp[MIX_MAX_PERIOD * 2];
    pthread_mutex_lock(&w->lock);
    if (!w->paused && w->rd) {
        resamp_ratio(&w->rs, w->fmt.rate, mix_rate());
        int k = resamp_run(&w->rs, tmp, n, wave_next, w);
        DWORD v = w->volume, g = wave_volume;
        float vl = (float)(v & 0xffff) / 65535.0f * (float)(g & 0xffff) / 65535.0f;
        float vr = (float)(v >> 16) / 65535.0f * (float)(g >> 16) / 65535.0f;
        for (int i = 0; i < k; i++) {
            out[2 * i] += tmp[2 * i] * vl;
            out[2 * i + 1] += tmp[2 * i + 1] * vr;
        }
    }
    for (struct wq *q = w->head; q && q != w->rd; q = q->next)
        if (q->ended == 1) {
            q->end_mix = at + (uint64_t)n;
            q->ended = 2;
        }
    unsigned i = w->nck++ % NCHECK;
    w->ck_frame[i] = at + (uint64_t)n;
    w->ck_bytes[i] = w->consumed;
    pthread_mutex_unlock(&w->lock);
}

static void wave_heard(void *ctx, uint64_t played)
{
    struct waveout *w = ctx;
    pthread_mutex_lock(&w->lock);
    int moved = 0;
    while (w->head && w->head->ended == 2 && played >= w->head->end_mix) {
        struct wq *q = w->head;
        w->head = q->next;
        if (!w->head) w->tail = NULL;
        q->next = NULL;
        if (w->done_tail) w->done_tail->next = q;
        else w->done = q;
        w->done_tail = q;
        moved = 1;
    }
    if (moved) pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->lock);
}

static const struct mix_ops wave_ops = { wave_pull, wave_heard };

/* The device's thread: hands back what was played, in order. */
static WINAPI DWORD wave_thread(void *arg)
{
    struct waveout *w = arg;
    pthread_mutex_lock(&w->lock);
    for (;;) {
        if (w->done) {
            struct wq *q = w->done;
            w->done = q->next;
            if (!w->done) w->done_tail = NULL;
            w->notifying = 1;
            pthread_mutex_unlock(&w->lock);
            set_flags(hdr_flags(w->abi32, q->hdr), WHDR_DONE, WHDR_INQUEUE);
            notify(w, WOM_DONE, q->hdr);
            free(q);
            pthread_mutex_lock(&w->lock);
            w->notifying = 0;
            pthread_cond_broadcast(&w->cond);
            continue;
        }
        if (w->quit) break;
        pthread_cond_wait(&w->cond, &w->lock);
    }
    pthread_mutex_unlock(&w->lock);
    return 0;
}

static int on_wave_thread(const struct waveout *w) { return k32_GetCurrentThreadId() == w->thread_id; }

/* Wait until the thread has handed back all it has.  Lock held. */
static void wait_handed_back(struct waveout *w)
{
    if (on_wave_thread(w)) return;
    while (w->done || w->notifying) pthread_cond_wait(&w->cond, &w->lock);
}

WINAPI UINT winmm_waveOutGetNumDevs(void) { return 1; }

static const char *wave_name(void) { return "Ditto sound"; }

/* WAVEOUTCAPSA: WORD mid, pid; UINT driver version; char name[32];
 * DWORD formats; WORD channels, reserved; DWORD support */
WINAPI MMRESULT winmm_waveOutGetDevCapsA(uint64_t dev, BYTE *caps, UINT size)
{
    if (dev != 0 && dev != WAVE_MAPPER && (uint32_t)dev != WAVE_MAPPER && !wave_of((void *)(uintptr_t)dev))
        return MMSYSERR_BADDEVICEID;
    if (!caps) return MMSYSERR_INVALPARAM;
    BYTE c[52] = {0};
    WORD mid = 1, pid = 2, ch = 2;
    UINT ver = 0x0100;
    DWORD formats = 0xfffff, support = 0x4 | 0x8 | 0x10 | 0x20;   /* volume, left/right volume, playback rate, sample accurate */
    memcpy(c, &mid, 2);
    memcpy(c + 2, &pid, 2);
    memcpy(c + 4, &ver, 4);
    strcpy((char *)c + 8, wave_name());
    memcpy(c + 40, &formats, 4);
    memcpy(c + 44, &ch, 2);
    memcpy(c + 48, &support, 4);
    memcpy(caps, c, size < sizeof c ? size : sizeof c);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetDevCapsW(uint64_t dev, BYTE *caps, UINT size)
{
    /* the same, with a name of 32 WCHARs */
    if (dev != 0 && dev != WAVE_MAPPER && (uint32_t)dev != WAVE_MAPPER && !wave_of((void *)(uintptr_t)dev))
        return MMSYSERR_BADDEVICEID;
    if (!caps) return MMSYSERR_INVALPARAM;
    BYTE c[84] = {0};
    WORD mid = 1, pid = 2, ch = 2;
    UINT ver = 0x0100;
    DWORD formats = 0xfffff, support = 0x4 | 0x8 | 0x10 | 0x20;
    const char *name = wave_name();
    memcpy(c, &mid, 2);
    memcpy(c + 2, &pid, 2);
    memcpy(c + 4, &ver, 4);
    for (int i = 0; name[i]; i++) c[8 + 2 * i] = (BYTE)name[i];
    memcpy(c + 72, &formats, 4);
    memcpy(c + 76, &ch, 2);
    memcpy(c + 80, &support, 4);
    memcpy(caps, c, size < sizeof c ? size : sizeof c);
    return MMSYSERR_NOERROR;
}

MMRESULT winmm_wave_open(void **out, UINT dev, const void *fmt, uint64_t cb, uint64_t inst, DWORD flags, int abi32)
{
    if (dev != 0 && dev != WAVE_MAPPER) return MMSYSERR_BADDEVICEID;
    struct afmt af;
    if (afmt_read(&af, fmt)) return WAVERR_BADFORMAT;
    if (flags & WAVE_FORMAT_QUERY) return MMSYSERR_NOERROR;
    if (!out) return MMSYSERR_INVALPARAM;
    struct waveout *w = calloc(1, sizeof *w);
    if (!w) return MMSYSERR_NOMEM;
    w->abi32 = abi32;
    w->fmt = af;
    w->cbtype = flags & CALLBACK_TYPEMASK;
    w->cb = cb;
    w->inst = inst;
    w->volume = 0xffffffffu;
    resamp_init(&w->rs, 2);
    pthread_mutex_init(&w->lock, NULL);
    pthread_cond_init(&w->cond, NULL);
    pthread_mutex_lock(&waves_lock);
    int slot = -1;
    for (int i = 0; i < NWAVE; i++)
        if (!waves[i]) {
            slot = i;
            break;
        }
    if (slot >= 0) {
        w->slot = slot;
        waves[slot] = w;
    }
    pthread_mutex_unlock(&waves_lock);
    if (slot < 0) {
        free(w);
        return MMSYSERR_ALLOCATED;
    }
    w->thread = k32_CreateThread(NULL, 0, wave_thread, w, 0, &w->thread_id);
    w->ms = w->thread ? mix_add(&wave_ops, w) : NULL;
    if (!w->ms) {
        if (w->thread) {
            pthread_mutex_lock(&w->lock);
            w->quit = 1;
            pthread_cond_broadcast(&w->cond);
            pthread_mutex_unlock(&w->lock);
            k32_WaitForSingleObject(w->thread, 0xffffffffu);
            k32_CloseHandle(w->thread);
        }
        waves[slot] = NULL;
        free(w);
        return MMSYSERR_NOMEM;
    }
    *out = wave_handle(w);
    notify(w, WOM_OPEN, NULL);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutOpen(void **out, UINT dev, const void *fmt, uint64_t cb, uint64_t inst, DWORD flags)
{
    return winmm_wave_open(out, dev, fmt, cb, inst, flags, 0);
}

MMRESULT winmm_wave_prepare(void *h, void *hdr, UINT size, int abi32)
{
    if (!wave_of(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < hdr_size(abi32) || !hdr_data(abi32, hdr)) return MMSYSERR_INVALPARAM;
    DWORD *f = hdr_flags(abi32, hdr);
    if (*f & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    set_flags(f, WHDR_PREPARED, 0);
    return MMSYSERR_NOERROR;
}

MMRESULT winmm_wave_unprepare(void *h, void *hdr, UINT size, int abi32)
{
    if (!wave_of(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < hdr_size(abi32)) return MMSYSERR_INVALPARAM;
    DWORD *f = hdr_flags(abi32, hdr);
    if (*f & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    set_flags(f, 0, WHDR_PREPARED);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutPrepareHeader(void *h, void *hdr, UINT size) { return winmm_wave_prepare(h, hdr, size, 0); }
WINAPI MMRESULT winmm_waveOutUnprepareHeader(void *h, void *hdr, UINT size) { return winmm_wave_unprepare(h, hdr, size, 0); }

MMRESULT winmm_wave_write(void *h, void *hdr, UINT size, int abi32)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < hdr_size(abi32)) return MMSYSERR_INVALPARAM;
    DWORD *f = hdr_flags(abi32, hdr);
    if (!(*f & WHDR_PREPARED)) return WAVERR_UNPREPARED;
    if (*f & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    struct wq *q = calloc(1, sizeof *q);
    if (!q) return MMSYSERR_NOMEM;
    q->hdr = hdr;
    q->data = hdr_data(abi32, hdr);
    q->len = hdr_length(abi32, hdr);
    q->len -= q->len % (uint32_t)w->fmt.align;
    q->loops_left = (*f & (WHDR_BEGINLOOP | WHDR_ENDLOOP)) == (WHDR_BEGINLOOP | WHDR_ENDLOOP) && hdr_loops(abi32, hdr) > 1
                        ? hdr_loops(abi32, hdr) : 1;
    set_flags(f, WHDR_INQUEUE, WHDR_DONE);
    pthread_mutex_lock(&w->lock);
    if (w->tail) w->tail->next = q;
    else w->head = q;
    w->tail = q;
    if (!w->rd) {
        w->rd = q;
        w->rd_off = 0;
    }
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutWrite(void *h, void *hdr, UINT size) { return winmm_wave_write(h, hdr, size, 0); }

WINAPI MMRESULT winmm_waveOutPause(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    w->paused = 1;
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutRestart(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    w->paused = 0;
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

/* every queued buffer handed back, and the position back to 0 */
WINAPI MMRESULT winmm_waveOutReset(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    wait_handed_back(w);
    struct wq *q = w->head;
    w->head = w->tail = w->rd = NULL;
    w->rd_off = 0;
    w->paused = 0;
    w->consumed = 0;
    w->nck = 0;
    resamp_init(&w->rs, 2);
    pthread_mutex_unlock(&w->lock);
    while (q) {
        struct wq *n = q->next;
        set_flags(hdr_flags(w->abi32, q->hdr), WHDR_DONE, WHDR_INQUEUE);
        notify(w, WOM_DONE, q->hdr);
        free(q);
        q = n;
    }
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutBreakLoop(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    if (w->rd) w->rd->loops_left = 1;
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutClose(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    if (w->head) {
        pthread_mutex_unlock(&w->lock);
        return WAVERR_STILLPLAYING;
    }
    pthread_mutex_unlock(&w->lock);
    mix_remove(w->ms);
    pthread_mutex_lock(&waves_lock);
    waves[w->slot] = NULL;
    pthread_mutex_unlock(&waves_lock);
    pthread_mutex_lock(&w->lock);
    wait_handed_back(w);
    w->quit = 1;
    pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->lock);
    int self = on_wave_thread(w);
    if (!self) k32_WaitForSingleObject(w->thread, 0xffffffffu);
    k32_CloseHandle(w->thread);
    notify(w, WOM_CLOSE, NULL);
    if (!self) {                    /* a callback that closes its own device leaves it to the thread's end */
        pthread_mutex_destroy(&w->lock);
        pthread_cond_destroy(&w->cond);
        free(w);
    }
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetPosition(void *h, struct mmtime *t, UINT size)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!t || size < 8) return MMSYSERR_INVALPARAM;
    uint64_t heard = mix_played();
    pthread_mutex_lock(&w->lock);
    /* the newest note at or before what is heard, and the one after it */
    uint64_t bytes = 0;
    unsigned n = w->nck < NCHECK ? w->nck : NCHECK;
    for (unsigned k = 0; k < n; k++) {
        unsigned i = (w->nck - 1 - k) % NCHECK;
        if (w->ck_frame[i] > heard) continue;
        bytes = w->ck_bytes[i];
        if (k) {
            unsigned j = (i + 1) % NCHECK;
            uint64_t df = w->ck_frame[j] - w->ck_frame[i], db = w->ck_bytes[j] - w->ck_bytes[i];
            if (df) bytes += db * (heard - w->ck_frame[i]) / df;
        }
        break;
    }
    pthread_mutex_unlock(&w->lock);
    int align = w->fmt.align ? w->fmt.align : 1;
    bytes -= bytes % (uint64_t)align;
    switch (t->type) {
    case TIME_SAMPLES:
        t->value = (DWORD)(bytes / (uint64_t)align);
        break;
    case TIME_MS:
        t->value = (DWORD)(w->fmt.avg_bytes ? bytes * 1000 / w->fmt.avg_bytes : 0);
        break;
    default:
        t->type = TIME_BYTES;
        t->value = (DWORD)bytes;
        break;
    }
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetVolume(void *h, DWORD *v)
{
    struct waveout *w = wave_of(h);
    if (!v) return MMSYSERR_INVALPARAM;
    *v = w ? w->volume : wave_volume;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutSetVolume(void *h, DWORD v)
{
    struct waveout *w = wave_of(h);
    if (w) w->volume = v;
    else wave_volume = v;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetID(void *h, UINT *id)
{
    if (!wave_of(h)) return MMSYSERR_INVALHANDLE;
    if (!id) return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetPitch(void *h, DWORD *v) { return MMSYSERR_NOTSUPPORTED; }
WINAPI MMRESULT winmm_waveOutGetPlaybackRate(void *h, DWORD *v) { return MMSYSERR_NOTSUPPORTED; }

WINAPI MMRESULT winmm_waveOutMessage(void *h, UINT msg, uint64_t a, uint64_t b)
{
    return MMSYSERR_NOTSUPPORTED;
}

WINAPI MMRESULT winmm_waveOutGetErrorTextA(MMRESULT e, char *buf, UINT n)
{
    if (!buf || !n) return MMSYSERR_INVALPARAM;
    const char *s = e == WAVERR_BADFORMAT ? "The wave format is not supported."
                  : e == MMSYSERR_NOMEM ? "Not enough memory."
                  : e == MMSYSERR_INVALHANDLE ? "The handle is not valid."
                  : e == WAVERR_STILLPLAYING ? "Buffers are still queued."
                  : "The wave device reported an error.";
    snprintf(buf, n, "%s", s);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetErrorTextW(MMRESULT e, WCHAR *buf, UINT n)
{
    char a[96];
    if (!buf || !n) return MMSYSERR_INVALPARAM;
    winmm_waveOutGetErrorTextA(e, a, sizeof a);
    UINT i = 0;
    for (; a[i] && i + 1 < n; i++) buf[i] = (WCHAR)a[i];
    buf[i] = 0;
    return MMSYSERR_NOERROR;
}

/* no recording device */
WINAPI UINT winmm_waveInGetNumDevs(void) { return 0; }
WINAPI MMRESULT winmm_waveInOpen(void **out, UINT dev, const void *fmt, uint64_t cb, uint64_t inst, DWORD flags)
{
    return MMSYSERR_BADDEVICEID;
}

/* PlaySound: played on the null device, which takes no time to find */
WINAPI BOOL winmm_PlaySoundA(const char *s, HMODULE m, DWORD flags) { return TRUE; }
WINAPI BOOL winmm_PlaySoundW(const WCHAR *s, HMODULE m, DWORD flags) { return TRUE; }
WINAPI BOOL winmm_sndPlaySoundA(const char *s, UINT flags) { return TRUE; }
WINAPI BOOL winmm_sndPlaySoundW(const WCHAR *s, UINT flags) { return TRUE; }

/* MIDI: no synthesizer */
WINAPI UINT winmm_midiOutGetNumDevs(void) { return 0; }
WINAPI MMRESULT winmm_midiOutOpen(void **out, UINT dev, uint64_t cb, uint64_t inst, DWORD flags)
{
    return MMSYSERR_BADDEVICEID;
}

/* mixer: none */
WINAPI UINT winmm_mixerGetNumDevs(void) { return 0; }

/* ---- joysticks: none plugged in ---- */

WINAPI UINT winmm_joyGetNumDevs(void) { return 0; }
WINAPI MMRESULT winmm_joyGetPos(UINT id, void *info) { return id < 16 ? JOYERR_UNPLUGGED : MMSYSERR_INVALPARAM; }
WINAPI MMRESULT winmm_joyGetPosEx(UINT id, void *info) { return id < 16 ? JOYERR_UNPLUGGED : MMSYSERR_INVALPARAM; }
WINAPI MMRESULT winmm_joyGetDevCapsA(uint64_t id, void *caps, UINT size) { return MMSYSERR_NODRIVER; }
WINAPI MMRESULT winmm_joyGetDevCapsW(uint64_t id, void *caps, UINT size) { return MMSYSERR_NODRIVER; }

/* ---- MCI: no CD drive and no media players ---- */

#define MCIERR_DEVICE_NOT_INSTALLED (256 + 50)

WINAPI DWORD winmm_mciSendCommandA(UINT dev, UINT msg, uint64_t flags, uint64_t params)
{
    return MCIERR_DEVICE_NOT_INSTALLED;
}

WINAPI DWORD winmm_mciSendCommandW(UINT dev, UINT msg, uint64_t flags, uint64_t params)
{
    return MCIERR_DEVICE_NOT_INSTALLED;
}

WINAPI DWORD winmm_mciSendStringA(const char *cmd, char *ret, UINT n, HANDLE cb)
{
    if (ret && n) ret[0] = 0;
    return MCIERR_DEVICE_NOT_INSTALLED;
}

WINAPI BOOL winmm_mciGetErrorStringA(DWORD e, char *buf, UINT n)
{
    if (!buf || !n) return FALSE;
    snprintf(buf, n, "%s", e == MCIERR_DEVICE_NOT_INSTALLED ? "The specified device is not installed." : "MCI error.");
    return TRUE;
}

WINAPI DWORD winmm_mciSendStringW(const WCHAR *cmd, WCHAR *ret, UINT n, HANDLE cb)
{
    if (ret && n) ret[0] = 0;
    return MCIERR_DEVICE_NOT_INSTALLED;
}

WINAPI BOOL winmm_mciGetErrorStringW(DWORD e, WCHAR *buf, UINT n)
{
    char a[64];
    if (!buf || !n || !winmm_mciGetErrorStringA(e, a, sizeof a)) return FALSE;
    UINT i = 0;
    for (; a[i] && i + 1 < n; i++) buf[i] = (WCHAR)a[i];
    buf[i] = 0;
    return TRUE;
}
