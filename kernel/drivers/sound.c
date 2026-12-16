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
 * only ever has to start from the beginning of its ring.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/printk.h>
#include "../fs/proc/procfs.h"
#include <kernel/sched.h>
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

/* Take back the buffers the card has finished.  Lock held. */
static void reap(void)
{
    if (!sd.queued) return;
    int cur = 0, left = 0, done;
    bool playing = C()->ops->position(C(), &cur, &left);
    if (playing) {
        done = (cur - sd.tail) & MASK;
        if (done >= sd.queued) {
            /* past the last queued buffer: a looping card plays silence */
            if (C()->ops->halt) C()->ops->halt(C());
            playing = false;
        }
    }
    if (!playing) {
        done = sd.queued;           /* stopped: everything queued was played */
        sd.halted = true;
    }
    for (int i = 0; i < done; i++) {
        sd.played_bytes += (uint64_t)sd.bytes[sd.tail];
        sd.tail = (sd.tail + 1) & MASK;
    }
    sd.queued -= done;
}

/* Send the buffer being filled to the card.  Lock held. */
static void submit(void)
{
    if (!sd.fill) return;
    if (sd.halted && !sd.queued) {
        /* It ran dry: start the ring again from buffer 0. */
        if (sd.started) sd.underruns++;
        if (sd.head != 0) memcpy(C()->page[0], C()->page[sd.head], (size_t)sd.fill);
        C()->ops->reset(C());
        sd.head = sd.tail = 0;
        sd.started = sd.halted = false;
    }
    int i = sd.head;
    sd.bytes[i] = sd.fill;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sd.head = (i + 1) & MASK;
    sd.queued++;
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
