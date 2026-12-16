/*
 * ac97.c: sound through an Intel AC'97 controller (the ICH audio of PCs
 * from 1999 on; QEMU's -device AC97), as the Open Sound System files
 * /dev/dsp and /dev/mixer.
 *
 * The controller has two parts.  The mixer (BAR0) is the codec's
 * registers: volumes, the sample rate.  The bus master (BAR1) reads the
 * samples from memory by itself.  It walks a list of 32 buffer
 * descriptors, each pointing at one page of 16-bit stereo samples, from
 * the current index (CIV) up to the last valid one (LVI), and raises an
 * interrupt as each page is done.  Playing more is writing pages ahead
 * of it and moving LVI on; if it ran dry it stopped at LVI, and moving
 * LVI starts it again.
 *
 * A program writes samples in its own format: unsigned 8-bit or signed
 * 16-bit, mono or stereo, at the rate it asked for.  The driver turns
 * them into 16-bit stereo as it copies them into the page being filled.
 * The rate goes to the codec as it is (Variable Rate Audio); a codec
 * without VRA plays 48000 Hz, and then the driver repeats frames to
 * make the rate fit (boot option ac97=novra does that on any card, to
 * test it).
 *
 * A full page goes to the card at once; a partly filled one waits for
 * more, or for SNDCTL_DSP_SYNC, SNDCTL_DSP_POST or close, which send it
 * as it is.  Writers sleep while every buffer the program may use is
 * queued.  SNDCTL_DSP_SETFRAGMENT chooses how many and how big (a page
 * at most), so a game keeps its delay short.  Waiting also looks at CIV every 10 ms, so a lost
 * interrupt costs time, never sound.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <kernel/multiboot.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include "../fs/proc/procfs.h"
#include <kernel/sched.h>
#include <kernel/spinlock.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <lib/string.h>
#include <uapi/linux/soundcard.h>

/* Mixer (codec) registers, BAR0 */
#define NAM_RESET       0x00
#define NAM_MASTER      0x02
#define NAM_PCM_OUT     0x18
#define NAM_POWER       0x26
#define NAM_EXT_ID      0x28
#define NAM_EXT_CTRL    0x2A
#define NAM_FRONT_RATE  0x2C
#define NAM_VENDOR1     0x7C
#define NAM_VENDOR2     0x7E
#define EXT_VRA         0x0001
#define VOL_MUTE        0x8000

/* Bus master registers, BAR1: PCM out is the box at 0x10 */
#define PO_BDBAR        0x10
#define PO_CIV          0x14
#define PO_LVI          0x15
#define PO_SR           0x16
#define PO_PICB         0x18
#define PO_CR           0x1B
#define GLOB_CNT        0x2C
#define GLOB_STA        0x30

#define CR_RPBM         0x01    /* run */
#define CR_RR           0x02    /* reset the box */
#define CR_LVBIE        0x04
#define CR_FEIE         0x08
#define CR_IOCE         0x10
#define SR_DCH          0x01    /* halted */
#define SR_CELV         0x02
#define SR_LVBCI        0x04
#define SR_BCIS         0x08
#define SR_FIFOE        0x10
#define SR_CLEAR        (SR_LVBCI | SR_BCIS | SR_FIFOE)
#define GC_COLD         0x02    /* 1: out of cold reset */
#define GS_PCR          0x100   /* primary codec ready */

#define NBUF            32
#define PAGE_BYTES      4096    /* one buffer: 1024 frames of 16-bit stereo */
#define BD_IOC          0x80000000u

struct bd {
    uint32_t addr;
    uint32_t ctl;               /* samples (16-bit units) | BD_IOC */
};

static struct {
    bool present;
    struct pci_dev *pci;
    uint16_t nam, nabm;
    bool vra;
    struct bd *bdl;
    uint8_t *page[NBUF];
    spinlock_t lock;            /* the ring, against the interrupt */
    struct wait_queue wq;
    struct mutex wlock;         /* one writer at a time */

    /* the ring: [tail, head) is with the card, head is being filled */
    int head, tail, queued, fill;
    bool started;
    uint64_t played_bytes;      /* hardware bytes the card finished */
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
} ac;

/* ---- the codec ---- */

static uint16_t att(int v, int steps)
{
    /* 100 is no attenuation, 0 is mute */
    return v <= 0 ? 0x80 : (uint16_t)((100 - v) * steps / 100);
}

static void set_volume(uint16_t reg, int level, int steps, int zero)
{
    int l = level & 0xFF, r = (level >> 8) & 0xFF;
    if (l > 100) l = 100;
    if (r > 100) r = 100;
    uint16_t al = att(l, steps), ar = att(r, steps);
    uint16_t v;
    if (al == 0x80 && ar == 0x80) v = VOL_MUTE;
    else {
        if (al == 0x80) al = (uint16_t)steps;
        if (ar == 0x80) ar = (uint16_t)steps;
        v = (uint16_t)(((al + zero) << 8) | (ar + zero));
    }
    outw((uint16_t)(ac.nam + reg), v);
}

static void apply_volumes(void)
{
    set_volume(NAM_MASTER, ac.vol_master, 63, 0);       /* 0 dB .. -94.5 dB */
    set_volume(NAM_PCM_OUT, ac.vol_pcm, 0x1F - 0x08, 0x08);  /* 0 dB .. -34.5 dB */
}

static void set_rate(int rate)
{
    if (ac.vra) {
        outw((uint16_t)(ac.nam + NAM_FRONT_RATE), (uint16_t)rate);
        ac.hw_rate = inw((uint16_t)(ac.nam + NAM_FRONT_RATE));
        if (ac.hw_rate < 8000) ac.hw_rate = rate;
        /* QEMU opens a new output voice at full volume on every rate
         * change; saying the levels again costs real cards nothing. */
        apply_volumes();
    } else {
        ac.hw_rate = 48000;
    }
}

/* ---- the ring ---- */

/* Take back the buffers the card has finished.  Lock held. */
static void reap(void)
{
    if (!ac.queued) return;
    uint8_t sr = inb((uint16_t)(ac.nabm + PO_SR));
    int civ = inb((uint16_t)(ac.nabm + PO_CIV)) & (NBUF - 1);
    int done;
    if (sr & SR_DCH) {
        done = ac.queued;               /* stopped: everything queued was played */
    } else {
        done = (civ - ac.tail) & (NBUF - 1);
        if (done > ac.queued) done = ac.queued;
    }
    for (int i = 0; i < done; i++) {
        ac.played_bytes += (ac.bdl[ac.tail].ctl & 0xFFFF) * 2u;
        ac.tail = (ac.tail + 1) & (NBUF - 1);
    }
    ac.queued -= done;
}

/* Send the page being filled to the card.  Lock held. */
static void submit(void)
{
    if (!ac.fill) return;
    int i = ac.head;
    ac.bdl[i].ctl = BD_IOC | (uint32_t)(ac.fill / 2);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    ac.head = (i + 1) & (NBUF - 1);
    ac.queued++;
    ac.fill = 0;
    if (ac.started && (inb((uint16_t)(ac.nabm + PO_SR)) & SR_DCH)) ac.underruns++;
    outb((uint16_t)(ac.nabm + PO_LVI), (uint8_t)i);
    if (!ac.started) {
        outb((uint16_t)(ac.nabm + PO_CR), CR_RPBM | CR_IOCE | CR_LVBIE | CR_FEIE);
        ac.started = true;
    }
}

static bool ac97_irq(void *ctx)
{
    (void)ctx;
    uint8_t sr = inb((uint16_t)(ac.nabm + PO_SR));
    if (!(sr & SR_CLEAR)) return false;
    outb((uint16_t)(ac.nabm + PO_SR), sr & SR_CLEAR);
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    ac.irqs++;
    reap();
    spin_unlock_irqrestore(&ac.lock, fl);
    wake_up(&ac.wq);
    return true;
}

/* Stop the card and forget what it had.  Lock not held. */
static void ring_reset(void)
{
    outb((uint16_t)(ac.nabm + PO_CR), 0);
    outb((uint16_t)(ac.nabm + PO_CR), CR_RR);
    for (int i = 0; i < 1000 && (inb((uint16_t)(ac.nabm + PO_CR)) & CR_RR); i++)
        io_wait();
    outl((uint16_t)(ac.nabm + PO_BDBAR), (uint32_t)virt_to_phys(ac.bdl));
    outb((uint16_t)(ac.nabm + PO_SR), SR_CLEAR);
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    ac.head = ac.tail = ac.queued = ac.fill = 0;
    ac.started = false;
    spin_unlock_irqrestore(&ac.lock, fl);
    wake_up(&ac.wq);
}

static bool has_room(void)
{
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    reap();
    bool r = ac.queued < ac.maxq;
    spin_unlock_irqrestore(&ac.lock, fl);
    return r;
}

static bool drained(void)
{
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    reap();
    bool r = ac.queued == 0;
    spin_unlock_irqrestore(&ac.lock, fl);
    return r;
}

/* Play what is queued to the end.  A dead card gives up after a while
 * longer than the ring could take. */
static int drain(bool interruptible)
{
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    submit();
    spin_unlock_irqrestore(&ac.lock, fl);
    int rate = ac.hw_rate ? ac.hw_rate : 48000;
    uint64_t limit = (uint64_t)NBUF * (PAGE_BYTES / 4) * 1000 / (uint64_t)rate + 500;
    for (uint64_t waited = 0; !drained() && waited < limit; waited += 10) {
        int64_t r = wait_event_timeout(&ac.wq, drained(), ms_to_ticks(10));
        if (r < 0) {
            if (interruptible) return (int)r;
        }
    }
    return 0;
}

/* ---- program format to 16-bit stereo ---- */

static int frame_bytes(void)
{
    return (ac.fmt == AFMT_U8 ? 1 : 2) * ac.channels;
}

static void read_frame(const uint8_t *p, int16_t *l, int16_t *r)
{
    if (ac.fmt == AFMT_U8) {
        *l = (int16_t)((p[0] - 128) << 8);
        *r = ac.channels == 2 ? (int16_t)((p[1] - 128) << 8) : *l;
    } else {
        *l = (int16_t)(p[0] | p[1] << 8);
        *r = ac.channels == 2 ? (int16_t)(p[2] | p[3] << 8) : *l;
    }
}

/* Convert the program's frames in src (n of them) into the page being
 * filled; returns how many were used.  Lock not needed: only the writer
 * touches the page at head. */
static int convert(const uint8_t *src, int n)
{
    int fb = frame_bytes();
    int16_t *dst = (int16_t *)(ac.page[ac.head] + ac.fill);
    int room = (ac.period - ac.fill) / 4;
    int used = 0, out = 0;
    if (ac.hw_rate == ac.rate) {
        int k = n < room ? n : room;
        for (int i = 0; i < k; i++) read_frame(src + i * fb, &dst[2 * i], &dst[2 * i + 1]);
        used = out = k;
    } else {
        /* nearest-frame resampling: each program frame covers hw_rate
         * steps of phase, each card frame takes rate of them */
        while (used < n && out < room) {
            read_frame(src + used * fb, &dst[2 * out], &dst[2 * out + 1]);
            out++;
            ac.phase += ac.rate;
            while (ac.phase >= ac.hw_rate && used < n) {
                ac.phase -= ac.hw_rate;
                used++;
            }
        }
    }
    ac.fill += out * 4;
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
    int period = PAGE_BYTES;
    if (ac.frag_shift) {
        uint64_t prog = 1ull << ac.frag_shift;
        uint64_t frames = prog / (uint64_t)frame_bytes() * (uint64_t)ac.hw_rate / (uint64_t)ac.rate;
        uint64_t hw = frames * 4;
        if (hw < 256) hw = 256;
        if (hw > PAGE_BYTES) hw = PAGE_BYTES;
        period = (int)hw;
    }
    ac.period = period;
    int n = ac.frag_count ? ac.frag_count : NBUF - 1;
    if (n < 2) n = 2;
    if (n > NBUF - 1) n = NBUF - 1;
    ac.maxq = n;
}

static int dsp_open(struct file *f)
{
    if (!ac.present) return -ENODEV;
    if ((f->flags & 3) == 0) return -EINVAL;     /* no recording */
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    bool busy = ac.open;
    ac.open = true;
    spin_unlock_irqrestore(&ac.lock, fl);
    if (busy) return -EBUSY;
    /* OSS defaults: 8 kHz, unsigned 8-bit, mono */
    ac.rate = 8000;
    ac.channels = 1;
    ac.fmt = AFMT_U8;
    ac.frag_shift = ac.frag_count = 0;
    ac.phase = 0;
    ac.written = 0;
    ac.optr_last = 0;
    ac.played_bytes = 0;
    ring_reset();
    set_rate(ac.rate);
    update_period();
    return 0;
}

static int dsp_release(struct file *f)
{
    (void)f;
    drain(false);
    ring_reset();
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    ac.open = false;
    spin_unlock_irqrestore(&ac.lock, fl);
    return 0;
}

static int64_t dsp_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    int fb = frame_bytes();
    uint64_t frames = len / (uint64_t)fb, done = 0;
    if (!frames) return 0;
    int r = mutex_lock_interruptible(&ac.wlock);
    if (r) return r;
    uint8_t tmp[1024];
    int64_t ret = 0;
    while (done < frames) {
        if (!has_room()) {
            if (f->flags & O_NONBLOCK) { ret = -EAGAIN; break; }
            int64_t w = wait_event_timeout(&ac.wq, has_room(), ms_to_ticks(10));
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
            if (ac.fill >= ac.period) {
                uint64_t fl = spin_lock_irqsave(&ac.lock);
                submit();
                spin_unlock_irqrestore(&ac.lock, fl);
            }
        }
        done += used;
    }
    mutex_unlock(&ac.wlock);
    ac.written += done * (uint64_t)fb;
    if (done) return (int64_t)(done * (uint64_t)fb);
    return ret;
}

/* Program bytes per card buffer, rounded to whole frames. */
static int frag_bytes(void)
{
    uint64_t hw_frames = (uint64_t)ac.period / 4;
    uint64_t frames = hw_frames * (uint64_t)ac.rate / (uint64_t)ac.hw_rate;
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
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    reap();
    uint64_t hw = (uint64_t)ac.fill;
    for (int i = 0, j = ac.tail; i < ac.queued; i++, j = (j + 1) & (NBUF - 1))
        hw += (ac.bdl[j].ctl & 0xFFFF) * 2u;
    if (ac.queued) {
        /* the buffer being played is partly done */
        uint16_t picb = inw((uint16_t)(ac.nabm + PO_PICB));
        uint64_t cur = (ac.bdl[ac.tail].ctl & 0xFFFF) * 2u;
        uint64_t left = (uint64_t)picb * 2u;
        if (left < cur) hw -= cur - left;
    }
    spin_unlock_irqrestore(&ac.lock, fl);
    return (int)(hw / 4 * (uint64_t)ac.rate / (uint64_t)ac.hw_rate * (uint64_t)frame_bytes());
}

static int64_t dsp_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    int v, r;
    switch (cmd) {
    case SNDCTL_DSP_RESET:
        mutex_lock(&ac.wlock);
        ring_reset();
        ac.phase = 0;
        mutex_unlock(&ac.wlock);
        return 0;
    case SNDCTL_DSP_SYNC:
        mutex_lock(&ac.wlock);
        r = drain(true);
        mutex_unlock(&ac.wlock);
        return r;
    case SNDCTL_DSP_POST: {
        mutex_lock(&ac.wlock);
        uint64_t fl = spin_lock_irqsave(&ac.lock);
        reap();
        if (ac.queued < NBUF - 1) submit();
        spin_unlock_irqrestore(&ac.lock, fl);
        mutex_unlock(&ac.wlock);
        return 0;
    }
    case SNDCTL_DSP_SPEED:
        if ((r = get_int(arg, &v))) return r;
        if (v > 0) {
            if (v < 8000) v = 8000;
            if (v > 48000) v = 48000;
            mutex_lock(&ac.wlock);
            drain(false);
            ac.rate = v;
            ac.phase = 0;
            set_rate(v);
            update_period();
            mutex_unlock(&ac.wlock);
        }
        return put_int(arg, ac.rate);
    case SOUND_PCM_READ_RATE:
        return put_int(arg, ac.rate);
    case SNDCTL_DSP_STEREO:
        if ((r = get_int(arg, &v))) return r;
        mutex_lock(&ac.wlock);
        drain(false);
        ac.channels = v ? 2 : 1;
        update_period();
        mutex_unlock(&ac.wlock);
        return put_int(arg, ac.channels - 1);
    case SNDCTL_DSP_CHANNELS:
        if ((r = get_int(arg, &v))) return r;
        if (v > 0) {
            mutex_lock(&ac.wlock);
            drain(false);
            ac.channels = v >= 2 ? 2 : 1;
            update_period();
            mutex_unlock(&ac.wlock);
        }
        return put_int(arg, ac.channels);
    case SOUND_PCM_READ_CHANNELS:
        return put_int(arg, ac.channels);
    case SNDCTL_DSP_SETFMT:
        if ((r = get_int(arg, &v))) return r;
        if (v != AFMT_QUERY) {
            mutex_lock(&ac.wlock);
            drain(false);
            ac.fmt = v == AFMT_U8 ? AFMT_U8 : AFMT_S16_LE;
            update_period();
            mutex_unlock(&ac.wlock);
        }
        return put_int(arg, ac.fmt);
    case SOUND_PCM_READ_BITS:
        return put_int(arg, ac.fmt == AFMT_U8 ? 8 : 16);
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
        mutex_lock(&ac.wlock);
        drain(false);
        ac.frag_shift = shift;
        ac.frag_count = (v >> 16) & 0x7FFF;
        update_period();
        mutex_unlock(&ac.wlock);
        return 0;
    }
    case SNDCTL_DSP_SUBDIVIDE:
        return 0;
    case SNDCTL_DSP_GETOSPACE: {
        audio_buf_info bi;
        uint64_t fl = spin_lock_irqsave(&ac.lock);
        reap();
        int free = ac.maxq - ac.queued;
        int fill = ac.fill;
        spin_unlock_irqrestore(&ac.lock, fl);
        int fbytes = frag_bytes();
        bi.fragsize = fbytes;
        bi.fragstotal = ac.maxq;
        bi.fragments = free > 0 ? free - (fill ? 1 : 0) : 0;
        if (bi.fragments < 0) bi.fragments = 0;
        int partial = (int)((uint64_t)fill / 4 * (uint64_t)ac.rate / (uint64_t)ac.hw_rate) * frame_bytes();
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
        uint64_t fl = spin_lock_irqsave(&ac.lock);
        reap();
        uint64_t played = ac.played_bytes;
        spin_unlock_irqrestore(&ac.lock, fl);
        uint64_t prog = played / 4 * (uint64_t)ac.rate / (uint64_t)ac.hw_rate * (uint64_t)frame_bytes();
        int fbytes = frag_bytes();
        ci.bytes = (int)prog;
        ci.blocks = (int)((prog - ac.optr_last) / (uint64_t)fbytes);
        ac.optr_last += (uint64_t)ci.blocks * (uint64_t)fbytes;
        ci.ptr = (int)(prog % ((uint64_t)fbytes * (uint64_t)ac.maxq));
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
    poll_wait(pt, &ac.wq);
    return has_room() ? POLLOUT | POLLWRNORM : 0;
}

/* ---- /dev/mixer ---- */

static int64_t mixer_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    (void)f;
    int v, r;
    switch (cmd) {
    case SOUND_MIXER_READ_VOLUME: return put_int(arg, ac.vol_master);
    case SOUND_MIXER_READ_PCM: return put_int(arg, ac.vol_pcm);
    case SOUND_MIXER_WRITE_VOLUME:
    case SOUND_MIXER_WRITE_PCM:
        if ((r = get_int(arg, &v))) return r;
        if ((v & 0xFF) > 100) v = (v & ~0xFF) | 100;
        if (((v >> 8) & 0xFF) > 100) v = (v & 0xFF) | 100 << 8;
        v &= 0xFFFF;
        if (cmd == SOUND_MIXER_WRITE_VOLUME) ac.vol_master = v; else ac.vol_pcm = v;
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
        strlcpy(mi.id, "AC97", sizeof mi.id);
        strlcpy(mi.name, "Intel AC'97", sizeof mi.name);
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
        return ac.present ? 0 : -ENODEV;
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

/* ---- finding the card ---- */

static int ac97_probe(struct pci_dev *d)
{
    if (ac.present) return -EBUSY;
    uint16_t nam = pci_bar_io(d, 0), nabm = pci_bar_io(d, 1);
    if (!nam || !nabm) {
        printk("ac97: I/O 포트가 없는 카드라 건너뜀\n");
        return -ENODEV;
    }
    pci_enable(d);
    ac.pci = d;
    ac.nam = nam;
    ac.nabm = nabm;

    /* out of cold reset, then wait for the codec */
    outl((uint16_t)(nabm + GLOB_CNT), GC_COLD);
    int tries = 0;
    while (!(inl((uint16_t)(nabm + GLOB_STA)) & GS_PCR) && tries++ < 100) msleep(1);
    if (!(inl((uint16_t)(nabm + GLOB_STA)) & GS_PCR)) {
        printk("ac97: 코덱이 응답하지 않음\n");
        return -ENODEV;
    }
    outw((uint16_t)(nam + NAM_RESET), 0);
    outw((uint16_t)(nam + NAM_POWER), 0);
    ac.vra = inw((uint16_t)(nam + NAM_EXT_ID)) & EXT_VRA;
    const char *opt = boot_cmdline_get("ac97");
    if (opt && !strncmp(opt, "novra", 5)) ac.vra = false;      /* try the resampler */
    if (ac.vra) outw((uint16_t)(nam + NAM_EXT_CTRL), inw((uint16_t)(nam + NAM_EXT_CTRL)) | EXT_VRA);
    ac.vol_master = 100 | 100 << 8;
    ac.vol_pcm = 100 | 100 << 8;
    apply_volumes();

    struct page *p = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!p) return -ENOMEM;
    ac.bdl = page_address(p);
    for (int i = 0; i < NBUF; i++) {
        struct page *b = alloc_pages(0, GFP_ZERO | GFP_DMA32);
        if (!b) return -ENOMEM;
        ac.page[i] = page_address(b);
        ac.bdl[i].addr = (uint32_t)page_to_phys(b);
        ac.bdl[i].ctl = 0;
    }
    ring_reset();
    set_rate(48000);
    ac.rate = 48000;
    ac.channels = 2;
    ac.fmt = AFMT_S16_LE;
    update_period();
    if (pci_request_irq(d, ac97_irq, NULL) < 0)
        printk("ac97: 인터럽트를 받지 못함, 10ms마다 확인으로 재생\n");
    ac.present = true;

    uint32_t vid = (uint32_t)inw((uint16_t)(nam + NAM_VENDOR1)) << 16 | inw((uint16_t)(nam + NAM_VENDOR2));
    printk("ac97: %04x:%04x 사운드 카드, 코덱 %08x, 가변 샘플레이트 %s, irq %u\n",
           d->vendor, d->device, vid, ac.vra ? "있음" : "없음(48000Hz로 맞춤)", d->irq_line);
    return 0;
}

static struct pci_driver ac97_drivers[] = {
    { .name = "ac97", .vendor = 0x8086, .device = 0x2415 },    /* 82801AA (QEMU) */
    { .name = "ac97", .vendor = 0x8086, .device = 0x2425 },    /* 82801AB */
    { .name = "ac97", .vendor = 0x8086, .device = 0x2445 },    /* 82801BA */
    { .name = "ac97", .vendor = 0x8086, .device = 0x2485 },    /* ICH3 */
    { .name = "ac97", .vendor = 0x8086, .device = 0x24C5 },    /* ICH4 */
    { .name = "ac97", .vendor = 0x8086, .device = 0x24D5 },    /* ICH5 */
    { .name = "ac97", .vendor = 0x8086, .device = 0x266E },    /* ICH6 */
    { .name = "ac97", .vendor = 0x8086, .device = 0x27DE },    /* ICH7 */
};

void ac97_describe(struct sbuf *s)
{
    if (!ac.present) {
        sb_printf(s, "카드 없음\n");
        return;
    }
    uint64_t fl = spin_lock_irqsave(&ac.lock);
    reap();
    sb_printf(s, "card: Intel AC'97 %04x:%04x, irq %u\n", ac.pci->vendor, ac.pci->device, ac.pci->irq_line);
    sb_printf(s, "vra: %s\n", ac.vra ? "yes" : "no");
    sb_printf(s, "open: %s\n", ac.open ? "yes" : "no");
    if (ac.open)
        sb_printf(s, "format: %d Hz (card %d Hz), %d ch, %s\n", ac.rate, ac.hw_rate, ac.channels,
                  ac.fmt == AFMT_U8 ? "U8" : "S16_LE");
    sb_printf(s, "queued: %d of %d buffers of %d bytes\n", ac.queued, ac.maxq, ac.period);
    sb_printf(s, "played: %lu bytes\n", (unsigned long)ac.played_bytes);
    sb_printf(s, "interrupts: %lu\n", (unsigned long)ac.irqs);
    sb_printf(s, "underruns: %lu\n", (unsigned long)ac.underruns);
    sb_printf(s, "volume: %d/%d, pcm %d/%d\n", ac.vol_master & 0xFF, ac.vol_master >> 8,
              ac.vol_pcm & 0xFF, ac.vol_pcm >> 8);
    spin_unlock_irqrestore(&ac.lock, fl);
}

void ac97_init(void)
{
    ac.lock = (spinlock_t)SPINLOCK_INIT("ac97");
    wait_queue_init(&ac.wq);
    mutex_init(&ac.wlock);
    for (unsigned i = 0; i < sizeof ac97_drivers / sizeof ac97_drivers[0]; i++) {
        ac97_drivers[i].probe = ac97_probe;
        pci_register_driver(&ac97_drivers[i]);
    }
    if (!ac.present) return;
    chrdev_register(SOUND_MAJOR, "sound", &snd_fops);
    devfs_add("dsp", S_IFCHR | 0666, MKDEV(SOUND_MAJOR, SND_MINOR_DSP));
    devfs_add("mixer", S_IFCHR | 0666, MKDEV(SOUND_MAJOR, SND_MINOR_MIXER));
}
