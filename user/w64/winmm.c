/*
 * winmm.c: the Windows multimedia library (winmm.dll): its timers, wave
 * output, joysticks and MCI.
 *
 * Wave output plays on Ditto's sound card through /dev/dsp.  Each open
 * device has a player thread that takes the buffers in order, turns their
 * samples (8, 16, 24 or 32-bit integers or 32-bit floats, one to eight
 * channels, any rate) into 16-bit stereo at a rate the card plays, and
 * writes them to /dev/dsp in pieces.  The card's queue is kept to about
 * 90 ms (SNDCTL_DSP_SETFRAGMENT), so a buffer is handed back the way the
 * program asked (a callback function, a window or thread message, or an
 * event) as its last samples go to the card, and a game's mixer is never
 * far ahead of what you hear.  The position a program asks for is what
 * the card has really played (SNDCTL_DSP_GETODELAY).
 *
 * Without a card, or when another program has /dev/dsp, the device is a
 * null one that plays in real time: each buffer is "played" for as long
 * as its samples last, so the game runs at the speed it expects and its
 * music keeps time, silently.
 *
 * There are no joysticks and no CD drive: they are reported as absent,
 * which programs are written to handle.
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

#include "../../kernel/include/uapi/linux/soundcard.h"
#include "handle.h"
#include "w64.h"

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);
WINAPI DWORD k32_WaitForSingleObject(HANDLE h, DWORD ms);
WINAPI BOOL k32_CloseHandle(HANDLE h);
WINAPI BOOL k32_SetEvent(HANDLE h);
WINAPI BOOL k32_PulseEvent(HANDLE h);
WINAPI BOOL user32_PostMessageA(HANDLE hwnd, UINT msg, uint64_t wp, int64_t lp);
WINAPI BOOL user32_PostThreadMessageA(DWORD tid, UINT msg, uint64_t wp, int64_t lp);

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

/* ---- wave output: the null device ---- */

#pragma pack(push, 1)
struct waveformatex {
    WORD tag, channels;
    DWORD rate, avg_bytes;
    WORD align, bits, extra;
};
#pragma pack(pop)

struct wavehdr {
    char *data;
    DWORD length, recorded;
    uint64_t user;
    DWORD flags, loops;
    struct wavehdr *next;
    uint64_t reserved;
};

#define WHDR_DONE 1
#define WHDR_PREPARED 2
#define WHDR_BEGINLOOP 4
#define WHDR_ENDLOOP 8
#define WHDR_INQUEUE 0x10

#define WAVE_FORMAT_PCM 1
#define WAVE_FORMAT_IEEE_FLOAT 3
#define WAVE_FORMAT_EXTENSIBLE 0xfffe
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

struct waveout {
    uint32_t magic;
    struct waveformatex fmt;
    DWORD cbtype;
    void *cb;
    uint64_t inst;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    struct wavehdr *head, *tail;
    uint64_t head_start;            /* when the buffer at the head began to play */
    uint64_t done_bytes;            /* bytes of the buffers already played */
    uint64_t paused_at;             /* when paused, else 0 */
    int quit;
    DWORD volume;
    HANDLE thread;

    /* the sound card; dsp < 0 is the null device */
    int dsp;
    int dev_rate;                   /* what /dev/dsp plays */
    int is_float;                   /* samples are IEEE floats */
    int in_frame;                   /* bytes of one source frame */
    struct wavehdr *wr;             /* the first buffer not yet fully sent to the card */
    uint64_t head_off;              /* bytes of that buffer already sent */
    struct wavehdr *loop_hdr;       /* the buffer loops_left counts for */
    DWORD loops_left;
    uint64_t sent_bytes;            /* source bytes sent to the card since open or reset */
    uint64_t phase;                 /* resampler position */
};

#define WAVE_MAGIC 0x574f5554u      /* "WOUT" */

static struct waveout *wave_of(void *h)
{
    struct waveout *w = h;
    return w && w->magic == WAVE_MAGIC ? w : NULL;
}

static void notify(struct waveout *w, UINT msg, struct wavehdr *hdr)
{
    switch (w->cbtype) {
    case CALLBACK_FUNCTION:
        if (w->cb) ((wave_fn)w->cb)(w, msg, w->inst, (uint64_t)(uintptr_t)hdr, 0);
        break;
    case CALLBACK_WINDOW:
        if (w->cb) user32_PostMessageA(w->cb, msg, (uint64_t)(uintptr_t)w, (int64_t)(intptr_t)hdr);
        break;
    case CALLBACK_THREAD:
        user32_PostThreadMessageA((DWORD)(uintptr_t)w->cb, msg, (uint64_t)(uintptr_t)w, (int64_t)(intptr_t)hdr);
        break;
    case CALLBACK_EVENT:
        if (w->cb) k32_SetEvent(w->cb);
        break;
    }
}

/* how long a buffer plays, in nanoseconds */
static uint64_t play_ns(struct waveout *w, struct wavehdr *h)
{
    uint64_t n = h->length;
    if ((h->flags & (WHDR_BEGINLOOP | WHDR_ENDLOOP)) == (WHDR_BEGINLOOP | WHDR_ENDLOOP) && h->loops > 1)
        n *= h->loops;
    return w->fmt.avg_bytes ? n * 1000000000ull / w->fmt.avg_bytes : 0;
}

/* One sample of channel c in frame p, as a 16-bit value. */
static int sample16(const struct waveout *w, const unsigned char *p, int c)
{
    int bits = w->fmt.bits;
    const unsigned char *q = p + c * (bits / 8);
    if (w->is_float) {
        float f;
        memcpy(&f, q, 4);
        if (!(f == f)) return 0;            /* NaN */
        f *= 32767.0f;
        return f > 32767.0f ? 32767 : f < -32768.0f ? -32768 : (int)f;
    }
    switch (bits) {
    case 8: return (q[0] - 128) << 8;
    case 16: return (int16_t)(q[0] | q[1] << 8);
    case 24: return (int16_t)(q[1] | q[2] << 8);
    default: return (int16_t)(q[2] | q[3] << 8);
    }
}

/* Turn up to n source frames at src into 16-bit stereo frames at out
 * (room for max of them), at the card's rate and the device's volume.
 * Returns the frames made; *used gets the source frames taken. */
static int convert_frames(struct waveout *w, const unsigned char *src, uint64_t n, int16_t *out, int max,
                          uint64_t *used)
{
    int ch = w->fmt.channels;
    int vl = (int)(w->volume & 0xFFFF), vr = (int)(w->volume >> 16);
    uint64_t u = 0;
    int k = 0;
    while (u < n && k < max) {
        const unsigned char *p = src + u * (uint64_t)w->in_frame;
        int l = sample16(w, p, 0), r = ch > 1 ? sample16(w, p, 1) : l;
        if (ch > 2) {                       /* the centre goes half to each side */
            int c = sample16(w, p, 2) / 2;
            l += c;
            r += c;
        }
        l = l * vl / 65535;
        r = r * vr / 65535;
        out[2 * k] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * k + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
        k++;
        if ((int)w->fmt.rate == w->dev_rate) {
            u++;
        } else {
            /* nearest frame: each card frame moves rate steps of phase */
            w->phase += w->fmt.rate;
            while (w->phase >= (uint64_t)w->dev_rate) {
                w->phase -= (uint64_t)w->dev_rate;
                u++;
            }
        }
    }
    if (u > n) u = n;
    *used = u;
    return k;
}

/* The head buffer is done: hand it back.  Lock held, dropped for the call. */
static void finish_head(struct waveout *w, struct wavehdr *h, uint64_t end)
{
    w->head = h->next;
    if (!w->head) w->tail = NULL;
    w->head_start = end;
    w->done_bytes += h->length;
    h->next = NULL;
    h->flags = (h->flags & ~WHDR_INQUEUE) | WHDR_DONE;
    pthread_mutex_unlock(&w->lock);
    notify(w, WOM_DONE, h);
    pthread_mutex_lock(&w->lock);
}

/* Source bytes the card has really played since open or reset.  Lock held. */
static uint64_t card_played(struct waveout *w)
{
    int delay = 0;
    if (ioctl(w->dsp, SNDCTL_DSP_GETODELAY, &delay) < 0) delay = 0;
    uint64_t frames = (uint64_t)delay / 4 * w->fmt.rate / (uint64_t)w->dev_rate;
    uint64_t behind = frames * (uint64_t)w->in_frame;
    return w->sent_bytes > behind ? w->sent_bytes - behind : 0;
}

/*
 * The player of a device with a sound card.  The queue head..tail holds
 * the buffers not yet handed back; w->wr is the first one not yet fully
 * sent to the card.  A sent buffer is done once the card has played up
 * to its last byte, whose position is kept in its reserved field (the
 * one WAVEHDR keeps for the driver).
 */
static void play_on_card(struct waveout *w)
{
    int16_t out[2048];
    while (!w->quit) {
        /* hand back what has been heard */
        if (w->head && w->head != w->wr) {
            uint64_t played = card_played(w);
            if (played >= w->head->reserved) {
                finish_head(w, w->head, 0);
                continue;
            }
        }
        struct wavehdr *h = w->wr;
        if (!h || w->paused_at) {
            if (w->head && w->head != w->wr) {
                /* the last piece may be shorter than the card's buffer: send it */
                ioctl(w->dsp, SNDCTL_DSP_POST, 0);
                struct timespec ts;
                deadline_after(&ts, now_ns() + 5000000u);
                pthread_cond_timedwait(&w->cond, &w->lock, &ts);
            } else {
                pthread_cond_wait(&w->cond, &w->lock);
            }
            continue;
        }
        if (w->loop_hdr != h) {
            w->loop_hdr = h;
            w->loops_left = (h->flags & (WHDR_BEGINLOOP | WHDR_ENDLOOP)) == (WHDR_BEGINLOOP | WHDR_ENDLOOP) &&
                            h->loops > 1 ? h->loops : 1;
        }
        uint64_t avail = (h->length - w->head_off) / (uint64_t)w->in_frame;
        if (!avail) {
            if (w->loops_left > 1) {
                w->loops_left--;
                w->head_off = 0;
                continue;
            }
            h->reserved = w->sent_bytes;        /* done when the card gets here */
            w->wr = h->next;
            w->head_off = 0;
            continue;
        }
        audio_buf_info bi;
        if (ioctl(w->dsp, SNDCTL_DSP_GETOSPACE, &bi) < 0) bi.bytes = 4096;
        int room = bi.bytes / 4;
        if (room <= 0) {
            /* the card's queue is full: come back when some of it is played */
            struct timespec ts;
            deadline_after(&ts, now_ns() + 5000000u);
            pthread_cond_timedwait(&w->cond, &w->lock, &ts);
            continue;
        }
        uint64_t used;
        int k = convert_frames(w, (const unsigned char *)h->data + w->head_off, avail, out,
                               room < 1024 ? room : 1024, &used);
        w->head_off += used * (uint64_t)w->in_frame;
        w->sent_bytes += used * (uint64_t)w->in_frame;
        pthread_mutex_unlock(&w->lock);
        const char *b = (const char *)out;
        size_t left = (size_t)k * 4;
        while (left) {
            ssize_t r = write(w->dsp, b, left);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            b += r;
            left -= (size_t)r;
        }
        pthread_mutex_lock(&w->lock);
    }
}

static WINAPI DWORD wave_thread(void *arg)
{
    struct waveout *w = arg;
    pthread_mutex_lock(&w->lock);
    if (w->dsp >= 0) {
        play_on_card(w);
        pthread_mutex_unlock(&w->lock);
        return 0;
    }
    while (!w->quit) {
        struct wavehdr *h = w->head;
        if (!h || w->paused_at) {
            pthread_cond_wait(&w->cond, &w->lock);
            continue;
        }
        uint64_t end = w->head_start + play_ns(w, h);
        if (now_ns() < end) {
            struct timespec ts;
            deadline_after(&ts, end);
            pthread_cond_timedwait(&w->cond, &w->lock, &ts);
            continue;               /* reset, pause and new buffers all wake us */
        }
        finish_head(w, h, end);
    }
    pthread_mutex_unlock(&w->lock);
    return 0;
}

static int format_ok(const struct waveformatex *f)
{
    if (!f || f->channels < 1 || f->channels > 8 || f->rate < 1000 || f->rate > 384000) return 0;
    if (f->tag == WAVE_FORMAT_PCM) return f->bits == 8 || f->bits == 16 || f->bits == 24 || f->bits == 32;
    if (f->tag == WAVE_FORMAT_IEEE_FLOAT) return f->bits == 32;
    if (f->tag == WAVE_FORMAT_EXTENSIBLE) return f->bits >= 8 && f->bits <= 32 && f->extra >= 22;
    return 0;
}

WINAPI UINT winmm_waveOutGetNumDevs(void) { return 1; }

/* WAVEOUTCAPSA: WORD mid, pid; UINT driver version; char name[32];
 * DWORD formats; WORD channels, reserved; DWORD support */
WINAPI MMRESULT winmm_waveOutGetDevCapsA(uint64_t dev, BYTE *caps, UINT size)
{
    if (dev != 0 && dev != WAVE_MAPPER && !wave_of((void *)(uintptr_t)dev)) return MMSYSERR_BADDEVICEID;
    if (!caps) return MMSYSERR_INVALPARAM;
    BYTE c[52] = {0};
    WORD mid = 1, pid = 2, ch = 2;
    UINT ver = 0x0100;
    DWORD formats = 0xfffff, support = 0x4 | 0x8 | 0x10;   /* volume, left/right volume, playback rate */
    memcpy(c, &mid, 2);
    memcpy(c + 2, &pid, 2);
    memcpy(c + 4, &ver, 4);
    strcpy((char *)c + 8, access("/dev/dsp", F_OK) == 0 ? "Ditto AC97 sound" : "Ditto wave output");
    memcpy(c + 40, &formats, 4);
    memcpy(c + 44, &ch, 2);
    memcpy(c + 48, &support, 4);
    memcpy(caps, c, size < sizeof c ? size : sizeof c);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetDevCapsW(uint64_t dev, BYTE *caps, UINT size)
{
    /* the same, with a name of 32 WCHARs */
    if (dev != 0 && dev != WAVE_MAPPER && !wave_of((void *)(uintptr_t)dev)) return MMSYSERR_BADDEVICEID;
    if (!caps) return MMSYSERR_INVALPARAM;
    BYTE c[84] = {0};
    WORD mid = 1, pid = 2, ch = 2;
    UINT ver = 0x0100;
    DWORD formats = 0xfffff, support = 0x4 | 0x8 | 0x10;
    const char *name = "Ditto wave output";
    memcpy(c, &mid, 2);
    memcpy(c + 2, &pid, 2);
    memcpy(c + 4, &ver, 4);
    for (int i = 0; name[i]; i++) c[8 + 2 * i] = name[i];
    memcpy(c + 72, &formats, 4);
    memcpy(c + 76, &ch, 2);
    memcpy(c + 80, &support, 4);
    memcpy(caps, c, size < sizeof c ? size : sizeof c);
    return MMSYSERR_NOERROR;
}

/* Give the device the sound card if there is one and nobody else has it. */
static void open_card(struct waveout *w)
{
    if (getenv("DITTO_NO_SOUND")) return;
    int fd = open("/dev/dsp", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    int rate = (int)w->fmt.rate > 48000 ? 48000 : (int)w->fmt.rate;
    /* fragments of about 25 ms (2^n bytes of 16-bit stereo), four of them */
    int shift = 7;
    while ((1 << (shift + 1)) <= rate * 4 / 40 && shift < 12) shift++;
    int frag = 4 << 16 | shift, fmt = AFMT_S16_LE, ch = 2;
    if (ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &frag) < 0 || ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) < 0 ||
        ioctl(fd, SNDCTL_DSP_CHANNELS, &ch) < 0 || ioctl(fd, SNDCTL_DSP_SPEED, &rate) < 0 ||
        fmt != AFMT_S16_LE || ch != 2 || rate < 1000) {
        close(fd);
        return;
    }
    w->dsp = fd;
    w->dev_rate = rate;
}

WINAPI MMRESULT winmm_waveOutOpen(void **out, UINT dev, const struct waveformatex *fmt, uint64_t cb, uint64_t inst,
                                  DWORD flags)
{
    if (dev != 0 && dev != WAVE_MAPPER) return MMSYSERR_BADDEVICEID;
    if (!format_ok(fmt)) return WAVERR_BADFORMAT;
    if (flags & WAVE_FORMAT_QUERY) return MMSYSERR_NOERROR;
    if (!out) return MMSYSERR_INVALPARAM;
    struct waveout *w = calloc(1, sizeof *w);
    if (!w) return MMSYSERR_NOMEM;
    w->magic = WAVE_MAGIC;
    w->fmt = *fmt;
    if (!w->fmt.avg_bytes) w->fmt.avg_bytes = fmt->rate * fmt->channels * (fmt->bits / 8);
    w->cbtype = flags & CALLBACK_TYPEMASK;
    w->cb = (void *)(uintptr_t)cb;
    w->inst = inst;
    w->volume = 0xffffffffu;
    w->dsp = -1;
    w->in_frame = fmt->align ? fmt->align : fmt->channels * (fmt->bits / 8);
    w->is_float = fmt->tag == WAVE_FORMAT_IEEE_FLOAT;
    if (fmt->tag == WAVE_FORMAT_EXTENSIBLE) {
        /* WAVEFORMATEXTENSIBLE: the sub-format GUID starts with the tag */
        WORD sub;
        memcpy(&sub, (const char *)fmt + 24, 2);
        if (sub != WAVE_FORMAT_PCM && sub != WAVE_FORMAT_IEEE_FLOAT) {
            free(w);
            return WAVERR_BADFORMAT;
        }
        w->is_float = sub == WAVE_FORMAT_IEEE_FLOAT;
    }
    if (w->is_float && fmt->bits != 32) {
        free(w);
        return WAVERR_BADFORMAT;
    }
    open_card(w);
    pthread_mutex_init(&w->lock, NULL);
    pthread_cond_init(&w->cond, NULL);
    w->thread = k32_CreateThread(NULL, 0, wave_thread, w, 0, NULL);
    if (!w->thread) {
        if (w->dsp >= 0) close(w->dsp);
        free(w);
        return MMSYSERR_NOMEM;
    }
    *out = w;
    notify(w, WOM_OPEN, NULL);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutPrepareHeader(void *h, struct wavehdr *hdr, UINT size)
{
    if (!wave_of(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof *hdr || !hdr->data) return MMSYSERR_INVALPARAM;
    if (hdr->flags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hdr->flags |= WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutUnprepareHeader(void *h, struct wavehdr *hdr, UINT size)
{
    if (!wave_of(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof *hdr) return MMSYSERR_INVALPARAM;
    if (hdr->flags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hdr->flags &= ~WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutWrite(void *h, struct wavehdr *hdr, UINT size)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof *hdr) return MMSYSERR_INVALPARAM;
    if (!(hdr->flags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
    if (hdr->flags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    pthread_mutex_lock(&w->lock);
    hdr->flags = (hdr->flags & ~WHDR_DONE) | WHDR_INQUEUE;
    hdr->next = NULL;
    if (w->tail) w->tail->next = hdr;
    else {
        w->head = hdr;
        w->head_start = w->paused_at ? w->paused_at : now_ns();
    }
    w->tail = hdr;
    if (!w->wr) w->wr = hdr;
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutPause(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    if (!w->paused_at) w->paused_at = now_ns();
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutRestart(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    if (w->paused_at) {
        w->head_start += now_ns() - w->paused_at;   /* the head plays on from where it stopped */
        w->paused_at = 0;
    }
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
    return MMSYSERR_NOERROR;
}

/* every queued buffer handed back, and the position back to 0 */
WINAPI MMRESULT winmm_waveOutReset(void *h)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    pthread_mutex_lock(&w->lock);
    struct wavehdr *q = w->head;
    w->head = w->tail = NULL;
    w->done_bytes = 0;
    w->paused_at = 0;
    w->wr = NULL;
    w->head_off = 0;
    w->loop_hdr = NULL;
    w->sent_bytes = 0;
    w->phase = 0;
    /* waits for a write in progress, then drops what the card has queued */
    if (w->dsp >= 0) ioctl(w->dsp, SNDCTL_DSP_RESET, 0);
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
    while (q) {
        struct wavehdr *n = q->next;
        q->next = NULL;
        q->flags = (q->flags & ~WHDR_INQUEUE) | WHDR_DONE;
        notify(w, WOM_DONE, q);
        q = n;
    }
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutBreakLoop(void *h)
{
    return wave_of(h) ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE;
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
    w->quit = 1;
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
    k32_WaitForSingleObject(w->thread, 0xffffffffu);
    k32_CloseHandle(w->thread);
    if (w->dsp >= 0) close(w->dsp);       /* plays out what is queued */
    notify(w, WOM_CLOSE, NULL);
    w->magic = 0;
    pthread_mutex_destroy(&w->lock);
    pthread_cond_destroy(&w->cond);
    free(w);
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetPosition(void *h, struct mmtime *t, UINT size)
{
    struct waveout *w = wave_of(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!t || size < 8) return MMSYSERR_INVALPARAM;
    pthread_mutex_lock(&w->lock);
    uint64_t bytes = w->done_bytes;
    if (w->dsp >= 0) {
        bytes = card_played(w);         /* sent, less what the card still has to play */
    } else if (w->head) {
        uint64_t at = w->paused_at ? w->paused_at : now_ns();
        uint64_t ns = at > w->head_start ? at - w->head_start : 0;
        uint64_t in = ns * w->fmt.avg_bytes / 1000000000ull;
        uint64_t cap = w->head->length;
        if (in > cap) in = cap;
        bytes += in - in % (w->fmt.align ? w->fmt.align : 1);
    }
    pthread_mutex_unlock(&w->lock);
    switch (t->type) {
    case TIME_SAMPLES:
        t->value = (DWORD)(bytes / (w->fmt.align ? w->fmt.align : 1));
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
    static DWORD global = 0xffffffffu;
    if (!v) return MMSYSERR_INVALPARAM;
    *v = w ? w->volume : global;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutSetVolume(void *h, DWORD v)
{
    struct waveout *w = wave_of(h);
    if (w) w->volume = v;
    return MMSYSERR_NOERROR;
}

WINAPI MMRESULT winmm_waveOutGetID(void *h, UINT *id)
{
    if (!wave_of(h)) return MMSYSERR_INVALHANDLE;
    if (!id) return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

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
                  : "The wave device reported an error.";
    snprintf(buf, n, "%s", s);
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
