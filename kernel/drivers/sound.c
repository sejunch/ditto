/*
 * sound.c: the Open Sound System files /dev/dsp and /dev/mixer, over
 * whichever sound card was found first (drivers/ac97.c, drivers/hda.c).
 *
 * A program writes samples in its own format: unsigned 8-bit or signed
 * 16-bit, mono or stereo, at the rate it asked for.  They are turned
 * into 16-bit stereo as they are copied into the card's buffer being
 * filled.  The card plays the rate itself when it can; otherwise it plays
 * a rate it has (48000 Hz) and frames are repeated or dropped to fit.
 *
 * The card has a ring of SND_NBUF buffers: [tail, head) are with the
 * card, head is being filled.  A full buffer goes to the card at once; a
 * partly filled one waits for more, or for SNDCTL_DSP_SYNC,
 * SNDCTL_DSP_POST or close, which send it as it is.  Writers sleep while
 * every buffer the program may use is queued.  SNDCTL_DSP_SETFRAGMENT
 * chooses how many and how big (a page at most), so a game keeps its
 * delay short.  Waiting also looks at the card every 10 ms, so a lost
 * interrupt costs time, never sound.
 *
 * When the card ran dry and stopped, the next buffer starts the ring
 * again at buffer 0 (the one being filled is moved there), so a card
 * only ever has to start from the beginning of its ring.  A card that
 * loops over its ring (HD Audio) is followed by a byte count since the
 * ring started, and every buffer of its ring that is not queued or
 * being filled is kept silent: when it runs past the end it plays
 * silence until sound.c stops it, and a buffer sent after it ran past
 * starts the ring again instead of being counted as played unheard.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/ktest.h>
#include <kernel/mm.h>
#include <kernel/printk.h>
#include "../fs/proc/procfs.h"
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/sound.h>
#include <kernel/spinlock.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <lib/string.h>
#include <uapi/linux/soundcard.h>

#define MASK (SND_NBUF - 1)

static struct {
    struct snd_card *card;
    spinlock_t lock;            /* the ring, against the interrupt */
    struct wait_queue wq;
    struct mutex wlock;         /* one writer at a time */

    int head, tail, queued, fill;
    int bytes[SND_NBUF];        /* what each queued buffer holds */
    bool started, halted;
    uint64_t played_bytes;      /* card bytes the card finished */
    uint64_t irqs, underruns;
    /* a card that loops over its ring (ops->halt): where it is, in card
     * bytes since the ring started, and how many buffers were queued
     * since then, so that a late look is not fooled by the ring */
    uint64_t hw_pos, nsub;

    /* the open /dev/dsp */
    bool open;
    int rate, hw_rate, channels, fmt;
    int maxq;                   /* buffers the program may keep queued */
    int period;                 /* card bytes per buffer: 256-4096 */
    int frag_shift, frag_count; /* what SNDCTL_DSP_SETFRAGMENT asked, 0: nothing */
    int phase;                  /* resampler position, in 1/hw_rate units */
    uint64_t written;           /* program bytes accepted since open */
    uint64_t optr_last;

    /* mixer levels, left | right << 8, 0-100 */
    int vol_master, vol_pcm;
    bool soft_volume;           /* the card has none: scale the samples */
    int gain_l, gain_r;         /* soft volume, 0-65536 */
} sd;

static struct snd_card *C(void) { return sd.card; }

/* ---- the card ---- */

static void apply_volumes(void)
{
    sd.soft_volume = !C()->ops->set_volume(C(), sd.vol_master, sd.vol_pcm);
    int l = (sd.vol_master & 0xFF) * (sd.vol_pcm & 0xFF);
    int r = ((sd.vol_master >> 8) & 0xFF) * ((sd.vol_pcm >> 8) & 0xFF);
    sd.gain_l = l * 65536 / 10000;
    sd.gain_r = r * 65536 / 10000;
}

static void set_rate(int rate)
{
    sd.hw_rate = C()->ops->set_rate(C(), rate);
    if (sd.hw_rate < 8000) sd.hw_rate = 48000;
    /* QEMU opens a new output voice at full volume on every rate
     * change; saying the levels again costs real cards nothing. */
    apply_volumes();
}

/* Where a looping card is, as card bytes since the ring started, from
 * its place on the ring.  Every buffer is sd.period bytes long to the
 * card (a short one is padded with silence), so buffer n since the ring
 * started is bytes [n * period, (n + 1) * period).  A place behind the
 * last one seen means the card went on round the ring; a step back of
 * less than a buffer is a position register that jitters.  Right as
 * long as somebody looks at least once a lap (an interrupt comes every
 * buffer).  Lock held. */
static uint64_t loop_pos(int cur, int left)
{
    uint64_t p = (uint64_t)sd.period, ring = p * SND_NBUF;
    uint64_t at = (uint64_t)cur * p + (p - (uint64_t)left);
    uint64_t pos = sd.hw_pos - sd.hw_pos % ring + at;
    if (pos + p <= sd.hw_pos) pos += ring;
    else if (pos < sd.hw_pos) pos = sd.hw_pos;
    sd.hw_pos = pos;
    return pos;
}

/* Take back the buffers the card has finished.  Lock held. */
static void reap(void)
{
    if (!sd.queued) return;
    int cur = 0, left = 0, done = 0;
    bool looping = C()->ops->halt != NULL;
    bool playing = C()->ops->position(C(), &cur, &left);
    if (playing && looping) {
        uint64_t p = (uint64_t)sd.period, pos = loop_pos(cur, left);
        uint64_t first = sd.nsub - (uint64_t)sd.queued;     /* the number of the buffer at tail */
        if (pos >= sd.nsub * p) {
            /* past the last queued buffer: it plays silence until stopped */
            C()->ops->halt(C());
            playing = false;
        } else if (pos / p > first) {
            done = (int)(pos / p - first);
        }
    } else if (playing) {
        done = (cur - sd.tail) & MASK;      /* it stops at the last one by itself */
    }
    if (!playing) {
        done = sd.queued;           /* stopped: everything queued was played */
        sd.halted = true;
    }
    for (int i = 0; i < done; i++) {
        sd.played_bytes += (uint64_t)sd.bytes[sd.tail];
        /* a looping card that runs past the end plays this again
         * unless it is silent */
        if (looping) memset(C()->page[sd.tail], 0, SND_PAGE);
        sd.tail = (sd.tail + 1) & MASK;
    }
    sd.queued -= done;
}

/* Send the buffer being filled to the card.  Lock held. */
static void submit(void)
{
    if (!sd.fill) return;
    /* Look first: a card that ran past the last queued buffer while this
     * one was being filled may already have played the place it is
     * going to (as silence, or the start of it), and must start again
     * from it rather than be told to play it after the place it passed. */
    reap();
    if (sd.halted && !sd.queued) {
        /* It ran dry: start the ring again from buffer 0. */
        if (sd.started) sd.underruns++;
        if (sd.head != 0) {
            memcpy(C()->page[0], C()->page[sd.head], (size_t)sd.fill);
            if (C()->ops->halt) memset(C()->page[sd.head], 0, SND_PAGE);
        }
        C()->ops->reset(C());
        sd.head = sd.tail = 0;
        sd.hw_pos = sd.nsub = 0;
        sd.started = sd.halted = false;
    }
    int i = sd.head;
    sd.bytes[i] = sd.fill;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sd.head = (i + 1) & MASK;
    sd.queued++;
    sd.nsub++;
    sd.fill = 0;
    sd.started = true;
    C()->ops->queue(C(), i, sd.bytes[i]);
}

void snd_interrupt(struct snd_card *c)
{
    if (c != sd.card) return;
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    sd.irqs++;
    reap();
    spin_unlock_irqrestore(&sd.lock, fl);
    wake_up(&sd.wq);
}

/* Stop the card and forget what it had.  Lock not held. */
static void ring_reset(void)
{
    C()->ops->reset(C());
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    sd.head = sd.tail = sd.queued = sd.fill = 0;
    sd.hw_pos = sd.nsub = 0;
    /* what was queued and never played must not come back when a
     * looping card runs past the end */
    if (C()->ops->halt)
        for (int i = 0; i < SND_NBUF; i++) memset(C()->page[i], 0, SND_PAGE);
    sd.started = sd.halted = false;
    spin_unlock_irqrestore(&sd.lock, fl);
    wake_up(&sd.wq);
}

static bool has_room(void)
{
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    reap();
    bool r = sd.queued < sd.maxq;
    spin_unlock_irqrestore(&sd.lock, fl);
    return r;
}

static bool drained(void)
{
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    reap();
    bool r = sd.queued == 0;
    spin_unlock_irqrestore(&sd.lock, fl);
    return r;
}

/* Play what is queued to the end.  A dead card gives up after a while
 * longer than the ring could take. */
static int drain(bool interruptible)
{
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    submit();
    spin_unlock_irqrestore(&sd.lock, fl);
    int rate = sd.hw_rate ? sd.hw_rate : 48000;
    uint64_t limit = (uint64_t)SND_NBUF * (SND_PAGE / 4) * 1000 / (uint64_t)rate + 500;
    for (uint64_t waited = 0; !drained() && waited < limit; waited += 10) {
        int64_t r = wait_event_timeout(&sd.wq, drained(), ms_to_ticks(10));
        if (r < 0 && interruptible) return (int)r;
    }
    return 0;
}

/* ---- program format to 16-bit stereo ---- */

static int frame_bytes(void)
{
    return (sd.fmt == AFMT_U8 ? 1 : 2) * sd.channels;
}

static void read_frame(const uint8_t *p, int16_t *l, int16_t *r)
{
    if (sd.fmt == AFMT_U8) {
        *l = (int16_t)((p[0] - 128) << 8);
        *r = sd.channels == 2 ? (int16_t)((p[1] - 128) << 8) : *l;
    } else {
        *l = (int16_t)(p[0] | p[1] << 8);
        *r = sd.channels == 2 ? (int16_t)(p[2] | p[3] << 8) : *l;
    }
    if (sd.soft_volume) {
        *l = (int16_t)((int32_t)*l * sd.gain_l >> 16);
        *r = (int16_t)((int32_t)*r * sd.gain_r >> 16);
    }
}

/* Convert the program's frames in src (n of them) into the buffer being
 * filled; returns how many were used.  Lock not needed: only the writer
 * touches the buffer at head. */
static int convert(const uint8_t *src, int n)
{
    int fb = frame_bytes();
    int16_t *dst = (int16_t *)(C()->page[sd.head] + sd.fill);
    int room = (sd.period - sd.fill) / 4;
    int used = 0, out = 0;
    if (sd.hw_rate == sd.rate) {
        int k = n < room ? n : room;
        for (int i = 0; i < k; i++) read_frame(src + i * fb, &dst[2 * i], &dst[2 * i + 1]);
        used = out = k;
    } else {
        /* nearest-frame resampling: each program frame covers hw_rate
         * steps of phase, each card frame takes rate of them */
        while (used < n && out < room) {
            read_frame(src + used * fb, &dst[2 * out], &dst[2 * out + 1]);
            out++;
            sd.phase += sd.rate;
            while (sd.phase >= sd.hw_rate && used < n) {
                sd.phase -= sd.hw_rate;
                used++;
            }
        }
    }
    sd.fill += out * 4;
    return used;
}

/* ---- /dev/dsp ---- */

/*
 * The card's buffer size follows what the program asked with
 * SNDCTL_DSP_SETFRAGMENT (which OSS programs call before choosing the
 * format, so it is worked out again after every change): 2^shift program
 * bytes, as card bytes, between 256 and a page.  Without a request a
 * buffer is a page, 1024 frames.
 */
static void update_period(void)
{
    int period = SND_PAGE;
    if (sd.frag_shift) {
        uint64_t prog = 1ull << sd.frag_shift;
        uint64_t frames = prog / (uint64_t)frame_bytes() * (uint64_t)sd.hw_rate / (uint64_t)sd.rate;
        uint64_t hw = frames * 4;
        if (hw < 256) hw = 256;
        if (hw > SND_PAGE) hw = SND_PAGE;
        period = (int)hw;
    }
    if (C()->ops->set_period) period = C()->ops->set_period(C(), period);
    sd.period = period;
    int n = sd.frag_count ? sd.frag_count : SND_NBUF - 1;
    if (n < 2) n = 2;
    if (n > SND_NBUF - 1) n = SND_NBUF - 1;
    /* A looping card keeps half the ring silent behind the last queued
     * buffer, so a look that comes late (an interrupt held up, or a
     * virtual machine that plays in bursts) costs silence, not old
     * sound played again. */
    if (C()->ops->halt && n > SND_NBUF / 2) n = SND_NBUF / 2;
    sd.maxq = n;
}

/* A new format: nothing may be queued in the old one. */
static void reformat(void)
{
    drain(false);
    ring_reset();
    sd.phase = 0;
}

static int dsp_open(struct file *f)
{
    if (!sd.card) return -ENODEV;
    if ((f->flags & 3) == 0) return -EINVAL;     /* no recording */
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    bool busy = sd.open;
    sd.open = true;
    spin_unlock_irqrestore(&sd.lock, fl);
    if (busy) return -EBUSY;
    /* OSS defaults: 8 kHz, unsigned 8-bit, mono */
    sd.rate = 8000;
    sd.channels = 1;
    sd.fmt = AFMT_U8;
    sd.frag_shift = sd.frag_count = 0;
    sd.phase = 0;
    sd.written = 0;
    sd.optr_last = 0;
    sd.played_bytes = 0;
    ring_reset();
    set_rate(sd.rate);
    update_period();
    return 0;
}

static int dsp_release(struct file *f)
{
    (void)f;
    drain(false);
    ring_reset();
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    sd.open = false;
    spin_unlock_irqrestore(&sd.lock, fl);
    return 0;
}

static int64_t dsp_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    int fb = frame_bytes();
    uint64_t frames = len / (uint64_t)fb, done = 0;
    if (!frames) return 0;
    int r = mutex_lock_interruptible(&sd.wlock);
    if (r) return r;
    uint8_t tmp[1024];
    int64_t ret = 0;
    while (done < frames) {
        if (!has_room()) {
            if (f->flags & O_NONBLOCK) { ret = -EAGAIN; break; }
            int64_t w = wait_event_timeout(&sd.wq, has_room(), ms_to_ticks(10));
            if (w < 0) { ret = w; break; }
            continue;
        }
        uint64_t k = sizeof tmp / (uint64_t)fb;
        if (k > frames - done) k = frames - done;
        const uint8_t *src = (const uint8_t *)buf + done * (uint64_t)fb;
        if (user) {
            if (copy_from_user(tmp, src, k * (uint64_t)fb)) { ret = -EFAULT; break; }
        } else {
            memcpy(tmp, src, k * (uint64_t)fb);
        }
        uint64_t used = 0;
        while (used < k && has_room()) {
            used += (uint64_t)convert(tmp + used * (uint64_t)fb, (int)(k - used));
            if (sd.fill >= sd.period) {
                uint64_t fl = spin_lock_irqsave(&sd.lock);
                submit();
                spin_unlock_irqrestore(&sd.lock, fl);
            }
        }
        done += used;
    }
    mutex_unlock(&sd.wlock);
    sd.written += done * (uint64_t)fb;
    if (done) return (int64_t)(done * (uint64_t)fb);
    return ret;
}

/* Program bytes per card buffer, rounded to whole frames. */
static int frag_bytes(void)
{
    uint64_t hw_frames = (uint64_t)sd.period / 4;
    uint64_t frames = hw_frames * (uint64_t)sd.rate / (uint64_t)sd.hw_rate;
    return (int)(frames * (uint64_t)frame_bytes());
}

static int put_int(uint64_t arg, int v)
{
    return copy_to_user((void *)arg, &v, sizeof v) ? -EFAULT : 0;
}

static int get_int(uint64_t arg, int *v)
{
    return copy_from_user(v, (const void *)arg, sizeof *v) ? -EFAULT : 0;
}

/* Bytes, in program format, still to be played. */
static int odelay(void)
{
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    reap();
    uint64_t hw = (uint64_t)sd.fill;
    for (int i = 0, j = sd.tail; i < sd.queued; i++, j = (j + 1) & MASK) hw += (uint64_t)sd.bytes[j];
    int cur, left;
    if (sd.queued && C()->ops->position(C(), &cur, &left) && cur == sd.tail) {
        /* the buffer being played is partly done */
        uint64_t have = (uint64_t)sd.bytes[sd.tail];
        if ((uint64_t)left < have) hw -= have - (uint64_t)left;
    }
    spin_unlock_irqrestore(&sd.lock, fl);
    return (int)(hw / 4 * (uint64_t)sd.rate / (uint64_t)sd.hw_rate * (uint64_t)frame_bytes());
}

static int64_t dsp_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    int v, r;
    switch (cmd) {
    case SNDCTL_DSP_RESET:
        mutex_lock(&sd.wlock);
        ring_reset();
        sd.phase = 0;
        mutex_unlock(&sd.wlock);
        return 0;
    case SNDCTL_DSP_SYNC:
        mutex_lock(&sd.wlock);
        r = drain(true);
        mutex_unlock(&sd.wlock);
        return r;
    case SNDCTL_DSP_POST: {
        mutex_lock(&sd.wlock);
        uint64_t fl = spin_lock_irqsave(&sd.lock);
        reap();
        if (sd.queued < SND_NBUF - 1) submit();
        spin_unlock_irqrestore(&sd.lock, fl);
        mutex_unlock(&sd.wlock);
        return 0;
    }
    case SNDCTL_DSP_SPEED:
        if ((r = get_int(arg, &v))) return r;
        if (v > 0) {
            if (v < 8000) v = 8000;
            if (v > 48000) v = 48000;
            mutex_lock(&sd.wlock);
            reformat();
            sd.rate = v;
            set_rate(v);
            update_period();
            mutex_unlock(&sd.wlock);
        }
        return put_int(arg, sd.rate);
    case SOUND_PCM_READ_RATE:
        return put_int(arg, sd.rate);
    case SNDCTL_DSP_STEREO:
        if ((r = get_int(arg, &v))) return r;
        mutex_lock(&sd.wlock);
        drain(false);
        sd.channels = v ? 2 : 1;
        update_period();
        mutex_unlock(&sd.wlock);
        return put_int(arg, sd.channels - 1);
    case SNDCTL_DSP_CHANNELS:
        if ((r = get_int(arg, &v))) return r;
        if (v > 0) {
            mutex_lock(&sd.wlock);
            drain(false);
            sd.channels = v >= 2 ? 2 : 1;
            update_period();
            mutex_unlock(&sd.wlock);
        }
        return put_int(arg, sd.channels);
    case SOUND_PCM_READ_CHANNELS:
        return put_int(arg, sd.channels);
    case SNDCTL_DSP_SETFMT:
        if ((r = get_int(arg, &v))) return r;
        if (v != AFMT_QUERY) {
            mutex_lock(&sd.wlock);
            drain(false);
            sd.fmt = v == AFMT_U8 ? AFMT_U8 : AFMT_S16_LE;
            update_period();
            mutex_unlock(&sd.wlock);
        }
        return put_int(arg, sd.fmt);
    case SOUND_PCM_READ_BITS:
        return put_int(arg, sd.fmt == AFMT_U8 ? 8 : 16);
    case SNDCTL_DSP_GETFMTS:
        return put_int(arg, AFMT_U8 | AFMT_S16_LE);
    case SNDCTL_DSP_GETBLKSIZE:
        return put_int(arg, frag_bytes());
    case SNDCTL_DSP_SETFRAGMENT: {
        /* 0xMMMMSSSS: at most MMMM fragments of 2^SSSS bytes */
        if ((r = get_int(arg, &v))) return r;
        int shift = v & 0xFFFF;
        if (shift < 7) shift = 7;
        if (shift > 16) shift = 16;
        mutex_lock(&sd.wlock);
        reformat();
        sd.frag_shift = shift;
        sd.frag_count = (v >> 16) & 0x7FFF;
        update_period();
        mutex_unlock(&sd.wlock);
        return 0;
    }
    case SNDCTL_DSP_SUBDIVIDE:
        return 0;
    case SNDCTL_DSP_GETOSPACE: {
        audio_buf_info bi;
        uint64_t fl = spin_lock_irqsave(&sd.lock);
        reap();
        int free = sd.maxq - sd.queued;
        int fill = sd.fill;
        spin_unlock_irqrestore(&sd.lock, fl);
        int fbytes = frag_bytes();
        bi.fragsize = fbytes;
        bi.fragstotal = sd.maxq;
        bi.fragments = free > 0 ? free - (fill ? 1 : 0) : 0;
        if (bi.fragments < 0) bi.fragments = 0;
        int partial = (int)((uint64_t)fill / 4 * (uint64_t)sd.rate / (uint64_t)sd.hw_rate) * frame_bytes();
        bi.bytes = free > 0 ? free * fbytes - partial : 0;
        if (bi.bytes < 0) bi.bytes = 0;
        return copy_to_user((void *)arg, &bi, sizeof bi) ? -EFAULT : 0;
    }
    case SNDCTL_DSP_GETISPACE:
        return -EINVAL;
    case SNDCTL_DSP_GETODELAY:
        return put_int(arg, odelay());
    case SNDCTL_DSP_GETOPTR: {
        count_info ci;
        uint64_t fl = spin_lock_irqsave(&sd.lock);
        reap();
        uint64_t played = sd.played_bytes;
        spin_unlock_irqrestore(&sd.lock, fl);
        uint64_t prog = played / 4 * (uint64_t)sd.rate / (uint64_t)sd.hw_rate * (uint64_t)frame_bytes();
        int fbytes = frag_bytes();
        ci.bytes = (int)prog;
        ci.blocks = (int)((prog - sd.optr_last) / (uint64_t)fbytes);
        sd.optr_last += (uint64_t)ci.blocks * (uint64_t)fbytes;
        ci.ptr = (int)(prog % ((uint64_t)fbytes * (uint64_t)sd.maxq));
        return copy_to_user((void *)arg, &ci, sizeof ci) ? -EFAULT : 0;
    }
    case SNDCTL_DSP_NONBLOCK:
        f->flags |= O_NONBLOCK;
        return 0;
    case SNDCTL_DSP_GETCAPS:
        return put_int(arg, 1 | DSP_CAP_REALTIME | DSP_CAP_TRIGGER);
    case SNDCTL_DSP_GETTRIGGER:
        return put_int(arg, PCM_ENABLE_OUTPUT);
    case SNDCTL_DSP_SETTRIGGER:
    case SNDCTL_DSP_SETDUPLEX:
        return cmd == SNDCTL_DSP_SETDUPLEX ? -EINVAL : 0;
    case OSS_GETVERSION:
        return put_int(arg, SOUND_VERSION);
    }
    return -ENOTTY;
}

static uint32_t dsp_poll(struct file *f, struct poll_table *pt)
{
    (void)f;
    poll_wait(pt, &sd.wq);
    return has_room() ? POLLOUT | POLLWRNORM : 0;
}

/* ---- /dev/mixer ---- */

static int64_t mixer_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    (void)f;
    int v, r;
    switch (cmd) {
    case SOUND_MIXER_READ_VOLUME: return put_int(arg, sd.vol_master);
    case SOUND_MIXER_READ_PCM: return put_int(arg, sd.vol_pcm);
    case SOUND_MIXER_WRITE_VOLUME:
    case SOUND_MIXER_WRITE_PCM:
        if ((r = get_int(arg, &v))) return r;
        if ((v & 0xFF) > 100) v = (v & ~0xFF) | 100;
        if (((v >> 8) & 0xFF) > 100) v = (v & 0xFF) | 100 << 8;
        v &= 0xFFFF;
        if (cmd == SOUND_MIXER_WRITE_VOLUME) sd.vol_master = v; else sd.vol_pcm = v;
        apply_volumes();
        return put_int(arg, v);
    case SOUND_MIXER_READ_DEVMASK:
    case SOUND_MIXER_READ_STEREODEVS:
        return put_int(arg, SOUND_MASK_VOLUME | SOUND_MASK_PCM);
    case SOUND_MIXER_READ_RECMASK:
    case SOUND_MIXER_READ_RECSRC:
    case SOUND_MIXER_READ_CAPS:
        return put_int(arg, 0);
    case SOUND_MIXER_INFO: {
        mixer_info mi;
        memset(&mi, 0, sizeof mi);
        strlcpy(mi.id, C()->id, sizeof mi.id);
        strlcpy(mi.name, C()->name, sizeof mi.name);
        return copy_to_user((void *)arg, &mi, sizeof mi) ? -EFAULT : 0;
    }
    case OSS_GETVERSION:
        return put_int(arg, SOUND_VERSION);
    }
    if ((cmd & 0xFFFFFF00u) == 0x80044D00u) return put_int(arg, 0);   /* other channels: none */
    return -EINVAL;
}

/* ---- one character device, major 14, minor picks the file ---- */

static int snd_open(struct inode *ino, struct file *f)
{
    switch (MINOR(ino->rdev)) {
    case SND_MINOR_DSP:
        return dsp_open(f);
    case SND_MINOR_MIXER:
        return sd.card ? 0 : -ENODEV;
    }
    return -ENODEV;
}

static bool is_dsp(struct file *f)
{
    return MINOR(f->inode->rdev) == SND_MINOR_DSP;
}

static int snd_release(struct inode *ino, struct file *f)
{
    (void)ino;
    return is_dsp(f) ? dsp_release(f) : 0;
}

static int64_t snd_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)f; (void)buf; (void)len; (void)pos; (void)user;
    return -EINVAL;
}

static int64_t snd_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return is_dsp(f) ? dsp_write(f, buf, len, pos, user) : -EINVAL;
}

static int64_t snd_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    return is_dsp(f) ? dsp_ioctl(f, cmd, arg) : mixer_ioctl(f, cmd, arg);
}

static uint32_t snd_poll(struct file *f, struct poll_table *pt)
{
    return is_dsp(f) ? dsp_poll(f, pt) : 0;
}

static const struct file_ops snd_fops = {
    .open = snd_open,
    .release = snd_release,
    .read = snd_read,
    .write = snd_write,
    .ioctl = snd_ioctl,
    .poll = snd_poll,
};

/* ---- cards ---- */

int snd_register(struct snd_card *c)
{
    if (sd.card) {
        printk("sound: %s: /dev/dsp은 이미 %s이 씁니다\n", c->name, sd.card->name);
        return -EBUSY;
    }
    sd.card = c;
    sd.vol_master = 100 | 100 << 8;
    sd.vol_pcm = 100 | 100 << 8;
    ring_reset();
    sd.rate = 48000;
    sd.channels = 2;
    sd.fmt = AFMT_S16_LE;
    set_rate(48000);
    update_period();
    return 0;
}

void snd_describe(struct sbuf *s)
{
    if (!sd.card) {
        sb_printf(s, "카드 없음\n");
        return;
    }
    C()->ops->describe(C(), s);
    uint64_t fl = spin_lock_irqsave(&sd.lock);
    reap();
    sb_printf(s, "open: %s\n", sd.open ? "yes" : "no");
    if (sd.open)
        sb_printf(s, "format: %d Hz (card %d Hz), %d ch, %s\n", sd.rate, sd.hw_rate, sd.channels,
                  sd.fmt == AFMT_U8 ? "U8" : "S16_LE");
    sb_printf(s, "queued: %d of %d buffers of %d bytes\n", sd.queued, sd.maxq, sd.period);
    sb_printf(s, "played: %lu bytes\n", (unsigned long)sd.played_bytes);
    sb_printf(s, "interrupts: %lu\n", (unsigned long)sd.irqs);
    sb_printf(s, "underruns: %lu\n", (unsigned long)sd.underruns);
    sb_printf(s, "volume: %d/%d, pcm %d/%d%s\n", sd.vol_master & 0xFF, sd.vol_master >> 8,
              sd.vol_pcm & 0xFF, sd.vol_pcm >> 8, sd.soft_volume ? " (software)" : "");
    spin_unlock_irqrestore(&sd.lock, fl);
}

void sound_init(void)
{
    sd.lock = (spinlock_t)SPINLOCK_INIT("sound");
    wait_queue_init(&sd.wq);
    mutex_init(&sd.wlock);
    ac97_init();
    hda_init();
    if (!sd.card) return;
    chrdev_register(SOUND_MAJOR, "sound", &snd_fops);
    devfs_add("dsp", S_IFCHR | 0666, MKDEV(SOUND_MAJOR, SND_MINOR_DSP));
    devfs_add("mixer", S_IFCHR | 0666, MKDEV(SOUND_MAJOR, SND_MINOR_MIXER));
}

/* ---- tests: a looping card played by hand ---- */

/* Like HD Audio: it loops over its ring until halted, and remembers the
 * left sample of every frame it reads (1000 * k for buffer value k,
 * 0 for silence), so a test can tell what was heard. */
static struct {
    bool running;
    uint32_t at;                /* bytes into the ring */
    int resets;
    uint32_t heard[8], other;   /* frames heard of value 1000 * k, and of anything else */
} fk;

static int fk_set_rate(struct snd_card *c, int rate) { (void)c; (void)rate; return 48000; }
static void fk_reset(struct snd_card *c) { (void)c; fk.running = false; fk.at = 0; fk.resets++; }
static void fk_halt(struct snd_card *c) { (void)c; fk.running = false; }
static bool fk_set_volume(struct snd_card *c, int m, int p) { (void)c; (void)m; (void)p; return true; }
static void fk_describe(struct snd_card *c, struct sbuf *s) { (void)c; (void)s; }

static void fk_queue(struct snd_card *c, int i, int bytes)
{
    /* what hda_queue does: pad the buffer, silence the next */
    if (bytes < sd.period) memset(c->page[i] + bytes, 0, (size_t)(sd.period - bytes));
    memset(c->page[(i + 1) & MASK], 0, (size_t)sd.period);
    fk.running = true;
}

static bool fk_position(struct snd_card *c, int *cur, int *left)
{
    (void)c;
    if (!fk.running) return false;
    *cur = (int)(fk.at / (uint32_t)sd.period);
    *left = sd.period - (int)(fk.at % (uint32_t)sd.period);
    return true;
}

static const struct snd_ops fk_ops = {
    .set_rate = fk_set_rate, .reset = fk_reset, .queue = fk_queue, .position = fk_position,
    .halt = fk_halt, .set_volume = fk_set_volume, .describe = fk_describe,
};

/* The card plays n frames, nobody looking. */
static void fk_play(struct snd_card *c, int frames)
{
    uint32_t ring = (uint32_t)sd.period * SND_NBUF;
    for (int k = 0; k < frames && fk.running; k++) {
        int16_t v;
        memcpy(&v, c->page[fk.at / (uint32_t)sd.period] + fk.at % (uint32_t)sd.period, sizeof v);
        if (v >= 0 && v % 1000 == 0 && v / 1000 < 8) fk.heard[v / 1000]++;
        else fk.other++;
        fk.at = (fk.at + 4) % ring;
    }
}

/* The program writes one buffer of value 1000 * k; it is sent. */
static void fk_buffer(int k)
{
    int16_t f[2 * 64];
    for (int i = 0; i < 2 * 64; i++) f[i] = (int16_t)(1000 * k);
    int n = sd.period / 4;
    for (int used = 0; used < n;) used += convert((const uint8_t *)f, n - used < 64 ? n - used : 64);
    submit();
}

/* An interrupt: the card looks back. */
static void fk_look(void) { reap(); }

static bool fk_begin(struct snd_card *c)
{
    if (sd.card) return false;          /* a real card: leave it alone */
    memset(&fk, 0, sizeof fk);
    memset(c, 0, sizeof *c);
    c->name = "test";
    c->id = "TEST";
    c->ops = &fk_ops;
    for (int i = 0; i < SND_NBUF; i++) c->page[i] = kmalloc(SND_PAGE);
    for (int i = 0; i < SND_NBUF; i++) memset(c->page[i], 0x55, SND_PAGE);   /* old sound */
    sd.card = c;
    sd.rate = sd.hw_rate = 48000;
    sd.channels = 2;
    sd.fmt = AFMT_S16_LE;
    sd.soft_volume = false;
    sd.period = 256;                    /* 64 frames */
    sd.played_bytes = sd.underruns = 0;
    ring_reset();
    return true;
}

static void fk_end(struct snd_card *c)
{
    ring_reset();
    sd.card = NULL;
    for (int i = 0; i < SND_NBUF; i++) kfree(c->page[i]);
}

KTEST(sound_buffer_after_run_out)
{
    static struct snd_card c;
    if (!fk_begin(&c)) return;
    fk_buffer(1);
    /* It plays the buffer and 20 frames of the silence after it before
     * anybody looks; then the program's next buffer comes. */
    fk_play(&c, 64 + 20);
    fk_buffer(2);
    fk_play(&c, 100);
    fk_look();
    fk_play(&c, 64 * 40);
    fk_look();
    KEXPECT_EQ(fk.heard[1], 64);
    KEXPECT_EQ(fk.heard[2], 64);        /* all of it, not the 44 frames after the place it was */
    KEXPECT_EQ(fk.other, 0);
    KEXPECT_EQ(sd.played_bytes, 2 * 256);
    KEXPECT_EQ(sd.queued, 0);
    KEXPECT(sd.halted);
    KEXPECT_EQ(sd.underruns, 1);
    fk_end(&c);
}

KTEST(sound_late_look_plays_silence)
{
    static struct snd_card c;
    if (!fk_begin(&c)) return;
    /* 20 buffers, looked at as each is done, so the ring has gone on to
     * the last of them */
    for (int i = 0; i < 20; i++) {
        fk_buffer(1);
        if (i) { fk_play(&c, 64); fk_look(); }
    }
    /* 15 more, over the end of the ring; the card plays them and runs
     * 12 buffers past the last before anybody looks */
    for (int i = 0; i < 15; i++) fk_buffer(3);
    KEXPECT_EQ(sd.queued, 16);
    fk_play(&c, 64 * (16 + 12));
    fk_look();
    fk_play(&c, 64 * 40);
    KEXPECT_EQ(fk.heard[1], 20 * 64);   /* no old sound played again */
    KEXPECT_EQ(fk.heard[3], 15 * 64);
    KEXPECT_EQ(fk.other, 0);
    KEXPECT_EQ(sd.played_bytes, 35 * 256);
    KEXPECT_EQ(sd.queued, 0);
    KEXPECT(sd.halted);
    /* and the next buffer starts the ring again */
    fk_buffer(4);
    fk_play(&c, 64 * 3);
    fk_look();
    KEXPECT_EQ(fk.heard[4], 64);
    KEXPECT_EQ(fk.resets, 2);           /* the one at the start, and the restart */
    fk_end(&c);
}
