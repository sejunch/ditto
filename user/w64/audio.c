/*
 * audio.c: the mixer every Windows sound API plays through (audio.h).
 *
 * One thread owns /dev/dsp.  The card is opened at 48000 Hz, 16-bit
 * stereo, with a short queue: fragments of DITTO_AUDIO_PERIOD frames (256
 * at first, 5.3 ms), DITTO_AUDIO_FRAGS of them (4).  Each pass the thread
 * asks every stream for one fragment of stereo floats, adds them, clips
 * the sum and writes it; the write blocks while the card's queue is full,
 * which is what paces the passes.  After each write the card is asked how
 * much of what it was given it has still to play (SNDCTL_DSP_GETODELAY),
 * which gives the frames heard so far, and every stream is told (its
 * heard op) so it can hand back buffers, fire notifications and say
 * where the play cursor is.
 *
 * Without a card, or when another program has /dev/dsp, a clock stands
 * in for it: passes come when the card would have taken them, the frames
 * count as played as they would have been heard, and nothing is written.
 * Games that wait for their sound to drain run at the same speed either
 * way.
 *
 * With no stream for a second, the card is closed (after it has played
 * what it has) so other programs can have it, and the thread sleeps.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "../../kernel/include/uapi/linux/soundcard.h"
#include "audio.h"
#include "w64.h"

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);
extern int w64_low_dibs;

struct mix_stream {
    const struct mix_ops *ops;
    void *ctx;
    int dead;
    struct mix_stream *next;
};

static pthread_mutex_t mlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mcond = PTHREAD_COND_INITIALIZER;
static struct mix_stream *streams;
static int thread_started;
static __thread int in_mixer;

static int dsp = -1;
static int rate = 48000, period = 256, frags = 4;
static uint64_t mixed, played;          /* frames: atomics, read without the lock */
static uint64_t clock_t0, clock_base;   /* the stand-in clock: started at t0, when base frames were played */

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}

int mix_rate(void) { return __atomic_load_n(&rate, __ATOMIC_RELAXED); }
int mix_period(void) { return period; }
uint64_t mix_mixed(void) { return __atomic_load_n(&mixed, __ATOMIC_ACQUIRE); }
uint64_t mix_played(void) { return __atomic_load_n(&played, __ATOMIC_ACQUIRE); }
int mix_latency(void) { return period * frags; }
int mix_on_card(void) { return __atomic_load_n(&dsp, __ATOMIC_RELAXED) >= 0; }
int mix_in_thread(void) { return in_mixer; }

static int env_int(const char *name, int def, int lo, int hi)
{
    const char *s = getenv(name);
    int v = s && *s ? atoi(s) : def;
    return v < lo ? lo : v > hi ? hi : v;
}

/* Open the card for the next passes; -1 leaves the clock. */
static int open_card(void)
{
    if (getenv("DITTO_NO_SOUND")) return -1;
    int fd = open("/dev/dsp", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int shift = 0;
    while ((4 << shift) < period * 4) shift++;
    int frag = frags << 16 | (shift + 2), fmt = AFMT_S16_LE, ch = 2, r = 48000;
    if (ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &frag) < 0 || ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) < 0 ||
        ioctl(fd, SNDCTL_DSP_CHANNELS, &ch) < 0 || ioctl(fd, SNDCTL_DSP_SPEED, &r) < 0 || fmt != AFMT_S16_LE ||
        ch != 2 || r < 8000 || r > 192000) {
        close(fd);
        return -1;
    }
    __atomic_store_n(&rate, r, __ATOMIC_RELAXED);
    return fd;
}

static int live_streams(void)
{
    for (struct mix_stream *s = streams; s; s = s->next)
        if (!s->dead) return 1;
    return 0;
}

static void sweep(void)
{
    for (struct mix_stream **p = &streams; *p;) {
        struct mix_stream *s = *p;
        if (s->dead) {
            *p = s->next;
            free(s);
        } else p = &s->next;
    }
}

/* The mixer must get the CPU whenever the card wants more, even while a
 * game keeps every CPU busy: it keeps only a few fragments (about 21 ms)
 * ahead of the card.  Windows runs its audio engine above the programs'
 * threads, and Linux sound servers ask for a real-time priority or a
 * better nice value; so does this thread: SCHED_FIFO at 20 (above the
 * 1..17 that time-critical game threads get, sync.c) when the user may
 * have it (root, or RLIMIT_RTPRIO: Ditto gives the audio group 95 in
 * /etc/security/limits.d/audio.conf), else nice -11 as PipeWire's
 * fallback, else the best nice value RLIMIT_NICE allows.  The kernel
 * throttles real-time tasks at 95% of each second, so even a mixer gone
 * wrong cannot hang the system.  DITTO_AUDIO_RT=0 skips the real-time
 * try; DITTO_AUDIO_LOG=1 says which it got. */
#define MIXER_RT_PRIO 20
#define MIXER_NICE (-11)

static void mixer_priority(void)
{
    long tid = syscall(SYS_gettid);
    char got[64];
    const char *rt = getenv("DITTO_AUDIO_RT");
    int p = MIXER_RT_PRIO;
    if ((!rt || strcmp(rt, "0")) && syscall(SYS_sched_setscheduler, tid, SCHED_FIFO | SCHED_RESET_ON_FORK, &p) == 0) {
        snprintf(got, sizeof got, "SCHED_FIFO %d", MIXER_RT_PRIO);
    } else {
        int nice = MIXER_NICE;
        if (setpriority(PRIO_PROCESS, (id_t)tid, nice) < 0) {
            struct rlimit rl;
            nice = 0;
            if (getrlimit(RLIMIT_NICE, &rl) == 0 && rl.rlim_cur > 20) nice = 20 - (int)(rl.rlim_cur > 40 ? 40 : rl.rlim_cur);
            if (nice < MIXER_NICE) nice = MIXER_NICE;
            if (nice < 0 && setpriority(PRIO_PROCESS, (id_t)tid, nice) < 0) nice = 0;
        }
        snprintf(got, sizeof got, "nice %d", nice);
    }
    const char *log = getenv("DITTO_AUDIO_LOG");
    if (log && !strcmp(log, "1")) fprintf(stderr, "    winrun: 소리 믹서 스레드 우선순위: %s\n", got);
}

static WINAPI DWORD mixer_thread(void *arg)
{
    (void)arg;
    in_mixer = 1;
    mixer_priority();
    uint64_t last_live = 0;
    static float buf[MIX_MAX_PERIOD * 2];
    static int16_t out[MIX_MAX_PERIOD * 2];
    pthread_mutex_lock(&mlock);
    for (;;) {
        /* nothing to play: silence for a second (the card keeps time
         * through a game's short pauses and goes on without a click),
         * then close the card and sleep */
        if (live_streams()) last_live = mixed;
        else if (dsp >= 0 && mixed - last_live < (uint64_t)rate) sweep();
        else {
            sweep();
            if (streams) continue;
            int fd = dsp;
            __atomic_store_n(&dsp, -1, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&mlock);
            if (fd >= 0) close(fd);         /* plays out what it has */
            pthread_mutex_lock(&mlock);
            __atomic_store_n(&played, mixed, __ATOMIC_RELEASE);
            while (!streams) pthread_cond_wait(&mcond, &mlock);
            pthread_mutex_unlock(&mlock);
            int fd2 = open_card();
            pthread_mutex_lock(&mlock);
            __atomic_store_n(&dsp, fd2, __ATOMIC_RELAXED);
            clock_t0 = now_ns();
            clock_base = mixed;
            continue;
        }

        /* the clock: wait until the card would take another fragment */
        if (dsp < 0) {
            uint64_t due = clock_base + (now_ns() - clock_t0) * (uint64_t)rate / 1000000000u;
            uint64_t ahead = mixed > due ? mixed - due : 0;
            if (ahead + (uint64_t)period > (uint64_t)(period * frags)) {
                uint64_t wait = (ahead + (uint64_t)period - (uint64_t)(period * frags)) * 1000000000u / (uint64_t)rate;
                pthread_mutex_unlock(&mlock);
                struct timespec ts = { (time_t)(wait / 1000000000u), (long)(wait % 1000000000u) };
                nanosleep(&ts, NULL);
                pthread_mutex_lock(&mlock);
                continue;
            }
        }

        memset(buf, 0, sizeof(float) * 2 * (size_t)period);
        uint64_t at = mixed;
        for (struct mix_stream *s = streams; s; s = s->next)
            if (!s->dead && s->ops->pull) s->ops->pull(s->ctx, buf, period, at);
        int fd = dsp;
        if (fd >= 0) {
            for (int i = 0; i < 2 * period; i++) {
                float v = buf[i] * 32768.0f;
                out[i] = (int16_t)(v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int)lrintf(v));
            }
            pthread_mutex_unlock(&mlock);
            const char *p = (const char *)out;
            size_t left = (size_t)period * 4;
            int broken = 0;
            while (left) {
                ssize_t r = write(fd, p, left);
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) {
                    broken = 1;
                    break;
                }
                p += r;
                left -= (size_t)r;
            }
            int delay = 0;
            if (broken || ioctl(fd, SNDCTL_DSP_GETODELAY, &delay) < 0) delay = 0;
            pthread_mutex_lock(&mlock);
            uint64_t m = mixed + (uint64_t)period;
            uint64_t behind = (uint64_t)(delay > 0 ? delay : 0) / 4;
            __atomic_store_n(&mixed, m, __ATOMIC_RELEASE);
            __atomic_store_n(&played, m > behind ? m - behind : 0, __ATOMIC_RELEASE);
            if (broken) {                   /* the card went away: on with the clock */
                close(fd);
                __atomic_store_n(&dsp, -1, __ATOMIC_RELAXED);
                clock_t0 = now_ns();
                clock_base = m;
            }
        } else {
            uint64_t m = mixed + (uint64_t)period;
            uint64_t due = clock_base + (now_ns() - clock_t0) * (uint64_t)rate / 1000000000u;
            __atomic_store_n(&mixed, m, __ATOMIC_RELEASE);
            __atomic_store_n(&played, due < m ? due : m, __ATOMIC_RELEASE);
        }
        uint64_t heard = played;
        for (struct mix_stream *s = streams; s; s = s->next)
            if (!s->dead && s->ops->heard) s->ops->heard(s->ctx, heard);
        sweep();
    }
    return 0;
}

struct mix_stream *mix_add(const struct mix_ops *ops, void *ctx)
{
    struct mix_stream *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ops = ops;
    s->ctx = ctx;
    if (!in_mixer) pthread_mutex_lock(&mlock);
    if (!thread_started) {
        period = env_int("DITTO_AUDIO_PERIOD", 256, 64, MIX_MAX_PERIOD);
        for (int p = 64; p <= MIX_MAX_PERIOD; p *= 2)       /* a power of two: the card's fragment */
            if (p >= period) {
                period = p;
                break;
            }
        frags = env_int("DITTO_AUDIO_FRAGS", 4, 2, 16);
        dsp = open_card();
        clock_t0 = now_ns();
        clock_base = 0;
        HANDLE t = k32_CreateThread(NULL, 0, mixer_thread, NULL, 0, NULL);
        if (!t) {
            if (dsp >= 0) close(dsp);
            dsp = -1;
            if (!in_mixer) pthread_mutex_unlock(&mlock);
            free(s);
            return NULL;
        }
        thread_started = 1;
    }
    s->next = streams;
    streams = s;
    pthread_cond_broadcast(&mcond);
    if (!in_mixer) pthread_mutex_unlock(&mlock);
    return s;
}

void mix_remove(struct mix_stream *s)
{
    if (!s) return;
    if (in_mixer) {
        s->dead = 1;                        /* swept after the pass */
        return;
    }
    pthread_mutex_lock(&mlock);             /* waits for a pass in progress */
    s->dead = 1;
    sweep();
    pthread_cond_broadcast(&mcond);
    pthread_mutex_unlock(&mlock);
}

/* ---- formats ---- */

#define WAVE_FORMAT_PCM 1
#define WAVE_FORMAT_IEEE_FLOAT 3
#define WAVE_FORMAT_EXTENSIBLE 0xfffe

uint32_t afmt_default_mask(int channels)
{
    static const uint32_t m[9] = { 0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3f, 0x13f, 0x63f };
    return channels >= 1 && channels <= 8 ? m[channels] : 0;
}

int afmt_read(struct afmt *f, const void *wfx)
{
    if (!wfx) return -1;
    const uint8_t *w = wfx;
    uint16_t tag, ch, align, bits, extra;
    uint32_t r, avg;
    memcpy(&tag, w, 2);
    memcpy(&ch, w + 2, 2);
    memcpy(&r, w + 4, 4);
    memcpy(&avg, w + 8, 4);
    memcpy(&align, w + 12, 2);
    memcpy(&bits, w + 14, 2);
    extra = 0;
    if (tag != WAVE_FORMAT_PCM) memcpy(&extra, w + 16, 2);
    memset(f, 0, sizeof *f);
    f->rate = (int)r;
    f->channels = ch;
    f->bits = bits;
    f->mask = afmt_default_mask(ch);
    if (ch < 1 || ch > MIX_MAX_CH || r < 1000 || r > 384000) return -1;
    if (tag == WAVE_FORMAT_EXTENSIBLE) {
        if (extra < 22) return -1;
        uint16_t sub;
        uint32_t mask;
        memcpy(&mask, w + 20, 4);
        memcpy(&sub, w + 24, 2);
        if (mask && __builtin_popcount(mask) == ch) f->mask = mask;
        tag = sub;
    }
    f->tag = tag;
    if (tag == WAVE_FORMAT_PCM) {
        if (bits != 8 && bits != 16 && bits != 24 && bits != 32) return -1;
    } else if (tag == WAVE_FORMAT_IEEE_FLOAT) {
        if (bits != 32) return -1;
    } else return -1;
    f->align = ch * (bits / 8);             /* what the samples take, whatever the header says */
    f->avg_bytes = (uint32_t)f->align * r;
    return 0;
}

void afmt_frame(const struct afmt *f, const uint8_t *p, float *out)
{
    for (int c = 0; c < f->channels; c++) {
        float v;
        switch (f->tag == WAVE_FORMAT_IEEE_FLOAT ? 0 : f->bits) {
        case 0:
            memcpy(&v, p + 4 * c, 4);
            if (!(v == v)) v = 0;           /* NaN */
            break;
        case 8: v = (float)((int)p[c] - 128) * (1.0f / 128); break;
        case 16: v = (float)(int16_t)(p[2 * c] | p[2 * c + 1] << 8) * (1.0f / 32768); break;
        case 24: {
            const uint8_t *q = p + 3 * c;
            int32_t s = (int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24) >> 8;
            v = (float)s * (1.0f / 8388608);
            break;
        }
        default: {
            int32_t s;
            memcpy(&s, p + 4 * c, 4);
            v = (float)s * (1.0f / 2147483648.0f);
            break;
        }
        }
        out[c] = v;
    }
}

/* Each speaker position's share of left and right, in the order of the
 * channel mask's bits (front left, front right, centre, LFE, back left,
 * back right, front left and right of centre, back centre, side left and
 * right, then the top ones). */
static const float to_left[18] = { 1, 0, 0.7071f, 0, 0.7071f, 0, 1, 0.3f, 0.5f, 0.7071f, 0, 0.5f, 0.7071f, 0.5f, 0, 0.7071f, 0.5f, 0 };
static const float to_right[18] = { 0, 1, 0.7071f, 0, 0, 0.7071f, 0.3f, 1, 0.5f, 0, 0.7071f, 0.5f, 0, 0.5f, 0.7071f, 0, 0.5f, 0.7071f };

void afmt_to_stereo(const struct afmt *f, const float *in, float *lr)
{
    if (f->channels == 1) {
        lr[0] = lr[1] = in[0];
        return;
    }
    if (f->channels == 2 && (f->mask == 3 || !f->mask)) {
        lr[0] = in[0];
        lr[1] = in[1];
        return;
    }
    float l = 0, r = 0;
    uint32_t m = f->mask;
    int c = 0;
    for (int bit = 0; bit < 18 && c < f->channels; bit++) {
        if (m && !(m & (1u << bit))) continue;
        l += in[c] * to_left[bit];
        r += in[c] * to_right[bit];
        c++;
    }
    lr[0] = l;
    lr[1] = r;
}

/* ---- the resampler ---- */

#define ONE (1ull << 32)

void resamp_init(struct resamp *r, int channels)
{
    memset(r, 0, sizeof *r);
    r->ch = channels < 1 ? 1 : channels > MIX_MAX_CH ? MIX_MAX_CH : channels;
    r->step = ONE;
}

void resamp_ratio(struct resamp *r, double src_rate, double dst_rate)
{
    double s = dst_rate > 0 ? src_rate / dst_rate : 1;
    if (!(s > 1.0 / 4096)) s = 1.0 / 4096;
    if (s > 1024) s = 1024;
    r->step = (uint64_t)(s * (double)ONE + 0.5);
}

/* primed: bit 0 a is held, bit 1 b is held */
int resamp_run(struct resamp *r, float *out, int n, int (*next)(void *ctx, float *frame), void *ctx)
{
    int k = 0, ch = r->ch;
    while (k < n) {
        if (!(r->primed & 1)) {
            if (!next(ctx, r->a)) break;
            r->primed |= 1;
        }
        if (!(r->primed & 2)) {
            if (!next(ctx, r->b)) break;
            r->primed |= 2;
        }
        while (r->pos >= ONE) {
            memcpy(r->a, r->b, sizeof(float) * (size_t)ch);
            r->primed &= ~2;
            r->pos -= ONE;
            if (!next(ctx, r->b)) return k;
            r->primed |= 2;
        }
        float t = (float)(r->pos & (ONE - 1)) * (1.0f / 4294967296.0f);
        float *o = out + (size_t)k * ch;
        for (int c = 0; c < ch; c++) o[c] = r->a[c] + (r->b[c] - r->a[c]) * t;
        r->pos += r->step;
        k++;
    }
    return k;
}

void *audio_alloc(size_t n)
{
    return w64_low_dibs ? h32_alloc(n ? n : 1, 1) : calloc(1, n ? n : 1);
}

void audio_free(void *p)
{
    if (!p) return;
    if (w64_low_dibs) h32_free(p);
    else free(p);
}
