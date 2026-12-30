/*
 * hda.c: Intel High Definition Audio, the sound of nearly every PC since
 * 2004 (QEMU's -device intel-hda with hda-output or hda-duplex), as a
 * card for drivers/sound.c.
 *
 * An HD Audio controller is a DMA engine and a link to codecs.  The
 * controller (PCI class 04:03, registers in BAR0) has stream
 * descriptors that read samples from memory by a list of buffers (the
 * BDL) and send them down the link under a stream tag.  The codecs are
 * separate chips on the link; the analog one holds the converters and
 * the jacks.  Ditto talks to a codec by verbs: 32-bit commands written
 * to a ring in memory (the CORB), answered into another ring (the
 * RIRB), or one at a time through the immediate command registers when
 * the rings do not work.
 *
 * Inside the codec's audio function group, widgets are wired by
 * connection lists: output pins (line out, speaker, headphones) take
 * their signal through mixers and selectors from DACs.  Ditto walks
 * back from every analog output pin to a DAC, selects that route,
 * unmutes the amplifiers on it at 0 dB and turns the pins on.  Every DAC
 * so found listens to stream 1, so the same sound comes out of every
 * jack.  The volume goes to the DAC's and the pin's amplifiers when they
 * have steps; on a route with neither, sound.c scales the samples.
 *
 * The stream loops over its BDL: 32 entries, one per sound.c buffer,
 * each the buffer size long, an interrupt at the end of each.  It does
 * not stop by itself when it runs out of queued buffers, so sound.c
 * calls hda_halt() when the position passes the last one; every buffer
 * that is not queued is kept silent (the one after each queued one here,
 * the rest by sound.c), so getting there costs silence, not old sound.
 * Rates the codec lists (8000-48000) are played as they are; others are
 * played at 48000 Hz and sound.c converts.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include "../fs/proc/procfs.h"
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/sound.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

/* controller registers */
#define GCAP        0x00
#define VMIN        0x02
#define VMAJ        0x03
#define GCTL        0x08
#define STATESTS    0x0E
#define INTCTL      0x20
#define INTSTS      0x24
#define CORBLBASE   0x40
#define CORBUBASE   0x44
#define CORBWP      0x48
#define CORBRP      0x4A
#define CORBCTL     0x4C
#define CORBSIZE    0x4E
#define RIRBLBASE   0x50
#define RIRBUBASE   0x54
#define RIRBWP      0x58
#define RINTCNT     0x5A
#define RIRBCTL     0x5C
#define RIRBSTS     0x5D
#define RIRBSIZE    0x5E
#define ICOI        0x60
#define ICII        0x64
#define ICIS        0x68

#define GCTL_CRST   0x01
#define INT_GIE     0x80000000u
#define ICIS_BUSY   0x01
#define ICIS_VALID  0x02

/* stream descriptor n, at 0x80 + 0x20 * n */
#define SD_CTL      0x00        /* 3 bytes; the stream tag in bits 23:20 */
#define SD_STS      0x03
#define SD_LPIB     0x04
#define SD_CBL      0x08
#define SD_LVI      0x0C
#define SD_FMT      0x12
#define SD_BDPL     0x18
#define SD_BDPU     0x1C
#define SDCTL_SRST  0x01
#define SDCTL_RUN   0x02
#define SDCTL_IOCE  0x04
#define SDCTL_DEIE  0x10
#define SDSTS_CLEAR 0x1C        /* buffer done, FIFO error, descriptor error */

#define STREAM_TAG  1

/* verbs */
#define V_GET_PARAM         0xF00
#define V_GET_CONN_LIST     0xF02
#define V_GET_CONFIG        0xF1C
#define V_SET_CONN_SELECT   0x701
#define V_SET_POWER         0x705
#define V_SET_STREAM        0x706
#define V_SET_PIN_CTL       0x707
#define V_SET_EAPD          0x70C
#define V_SET_FORMAT        0x2     /* 4-bit verbs, 16-bit payload */
#define V_SET_AMP           0x3

#define P_VENDOR    0x00
#define P_NODES     0x04
#define P_FG_TYPE   0x05
#define P_WCAPS     0x09
#define P_PCM       0x0A
#define P_PINCAPS   0x0C
#define P_AMP_IN    0x0D
#define P_CONN_LEN  0x0E
#define P_AMP_OUT   0x12

#define WCAP_TYPE(w)    (((w) >> 20) & 0xF)
#define W_OUT       0
#define W_MIXER     2
#define W_SELECTOR  3
#define W_PIN       4
#define WCAP_IN_AMP     0x002
#define WCAP_OUT_AMP    0x004
#define WCAP_AMP_OVRD   0x008
#define WCAP_FMT_OVRD   0x010
#define WCAP_CONN_LIST  0x100
#define WCAP_DIGITAL    0x200
#define WCAP_POWER      0x400

#define PINCAP_HP   0x08
#define PINCAP_OUT  0x10
#define PINCAP_EAPD 0x10000

#define AMP_OUT     0x8000
#define AMP_IN      0x4000
#define AMP_LEFT    0x2000
#define AMP_RIGHT   0x1000
#define AMP_MUTE    0x80

#define MAXNID      128
#define MAXPATH     6
#define MAXOUT      4

struct path {
    int dev;                    /* default device: 0 line out, 1 speaker, 2 headphones */
    int len;
    uint8_t nid[MAXPATH];       /* pin first, DAC last */
    uint8_t idx[MAXPATH];       /* connection taken from nid[k] to nid[k + 1] */
    int pcm_amp, master_amp;    /* nid with volume steps, -1: none */
};

struct hda {
    struct snd_card card;
    struct pci_dev *pci;
    volatile uint8_t *regs;
    struct mutex cmd;           /* one verb at a time */
    bool imm;                   /* immediate commands, not the rings */
    uint32_t *corb;
    volatile uint64_t *rirb;
    int corb_n, rirb_n, rirb_rp;
    int iss, oss;
    int codec;                  /* its address on the link */
    uint32_t codec_id;
    int afg;
    uint32_t afg_pcm, afg_amp_out, afg_amp_in;
    uint32_t wcaps[MAXNID];
    struct path out[MAXOUT];
    int nout;
    uint32_t rates;             /* P_PCM rate bits every DAC has */

    /* the stream */
    volatile uint8_t *sd;
    uint64_t *bdl;              /* 32 entries of 16 bytes */
    paddr_t bdl_phys;
    paddr_t page_phys[SND_NBUF];
    int period;
    uint16_t fmt;
    bool running;
    uint64_t irqs;
};

static uint8_t rd8(struct hda *h, int r) { return h->regs[r]; }
static uint16_t rd16(struct hda *h, int r) { return *(volatile uint16_t *)(h->regs + r); }
static uint32_t rd32(struct hda *h, int r) { return *(volatile uint32_t *)(h->regs + r); }
static void wr8(struct hda *h, int r, uint8_t v) { h->regs[r] = v; }
static void wr16(struct hda *h, int r, uint16_t v) { *(volatile uint16_t *)(h->regs + r) = v; }
static void wr32(struct hda *h, int r, uint32_t v) { *(volatile uint32_t *)(h->regs + r) = v; }

static uint32_t sd_rd32(struct hda *h, int r) { return *(volatile uint32_t *)(h->sd + r); }
static void sd_wr32(struct hda *h, int r, uint32_t v) { *(volatile uint32_t *)(h->sd + r) = v; }
static void sd_wr16(struct hda *h, int r, uint16_t v) { *(volatile uint16_t *)(h->sd + r) = v; }

/* Wait up to ms for (reg & mask) == want; true if it got there. */
static bool wait8(volatile uint8_t *p, uint8_t mask, uint8_t want, int ms)
{
    for (int i = 0; i < ms * 100; i++) {
        if ((*p & mask) == want) return true;
        udelay(10);
    }
    return (*p & mask) == want;
}

/* ---- talking to the codec ---- */

static void rings_stop(struct hda *h);

static bool imm_cmd(struct hda *h, uint32_t verb, uint32_t *resp)
{
    for (int i = 0; i < 1000 && (rd16(h, ICIS) & ICIS_BUSY); i++) udelay(10);
    if (rd16(h, ICIS) & ICIS_BUSY) return false;
    wr16(h, ICIS, ICIS_VALID);          /* clear an old answer */
    wr32(h, ICOI, verb);
    wr16(h, ICIS, ICIS_BUSY);
    for (int i = 0; i < 1000; i++) {
        uint16_t s = rd16(h, ICIS);
        if ((s & (ICIS_VALID | ICIS_BUSY)) == ICIS_VALID) {
            *resp = rd32(h, ICII);
            return true;
        }
        udelay(10);
    }
    return false;
}

static bool ring_cmd(struct hda *h, uint32_t verb, uint32_t *resp)
{
    int wp = (rd16(h, CORBWP) + 1) % h->corb_n;
    h->corb[wp] = verb;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    wr16(h, CORBWP, (uint16_t)wp);
    for (int i = 0; i < 1000; i++) {
        int rwp = rd16(h, RIRBWP) & 0xFF;
        while (h->rirb_rp != rwp) {
            h->rirb_rp = (h->rirb_rp + 1) % h->rirb_n;
            uint64_t e = h->rirb[h->rirb_rp];
            wr8(h, RIRBSTS, 0x05);      /* lets the next answer in */
            if ((e >> 32) & 0x10) continue;     /* unsolicited */
            *resp = (uint32_t)e;
            return true;
        }
        udelay(10);
    }
    return false;
}

static uint32_t cmd(struct hda *h, int nid, uint32_t verb_payload)
{
    uint32_t v = (uint32_t)h->codec << 28 | (uint32_t)nid << 20 | (verb_payload & 0xFFFFF);
    uint32_t r = 0;
    mutex_lock(&h->cmd);
    bool ok = h->imm ? imm_cmd(h, v, &r) : ring_cmd(h, v, &r);
    if (!ok && !h->imm) {
        /* the rings stopped answering: the immediate registers from now on */
        printk("hda: 명령 링이 답하지 않아 즉시 명령으로 바꿈\n");
        rings_stop(h);
        h->imm = true;
        ok = imm_cmd(h, v, &r);
    }
    mutex_unlock(&h->cmd);
    return ok ? r : 0xFFFFFFFFu;
}

static uint32_t verb(struct hda *h, int nid, uint32_t v12, uint8_t payload)
{
    return cmd(h, nid, v12 << 8 | payload);
}

static uint32_t verb4(struct hda *h, int nid, uint32_t v4, uint16_t payload)
{
    return cmd(h, nid, v4 << 16 | payload);
}

static uint32_t param(struct hda *h, int nid, int p)
{
    return verb(h, nid, V_GET_PARAM, (uint8_t)p);
}

/* The CORB and RIRB in one page: CORB at 0, the BDL at 0x400, RIRB at 0x800. */
static bool rings_start(struct hda *h, uint8_t *page, paddr_t phys)
{
    wr8(h, CORBCTL, 0);
    wr8(h, RIRBCTL, 0);
    wait8(h->regs + CORBCTL, 0x02, 0, 10);
    wait8(h->regs + RIRBCTL, 0x02, 0, 10);
    uint8_t cs = rd8(h, CORBSIZE), rs = rd8(h, RIRBSIZE);
    int csz = cs & 0x40 ? 2 : cs & 0x20 ? 1 : 0;
    int rsz = rs & 0x40 ? 2 : rs & 0x20 ? 1 : 0;
    h->corb_n = csz == 2 ? 256 : csz == 1 ? 16 : 2;
    h->rirb_n = rsz == 2 ? 256 : rsz == 1 ? 16 : 2;
    wr8(h, CORBSIZE, (uint8_t)((cs & ~3) | csz));
    wr8(h, RIRBSIZE, (uint8_t)((rs & ~3) | rsz));
    h->corb = (uint32_t *)page;
    h->rirb = (volatile uint64_t *)(page + 0x800);
    wr32(h, CORBLBASE, (uint32_t)phys);
    wr32(h, CORBUBASE, (uint32_t)(phys >> 32));
    wr32(h, RIRBLBASE, (uint32_t)(phys + 0x800));
    wr32(h, RIRBUBASE, (uint32_t)((phys + 0x800) >> 32));
    /* reset the read pointer: set bit 15, see it, clear it */
    wr16(h, CORBRP, 0x8000);
    for (int i = 0; i < 100 && !(rd16(h, CORBRP) & 0x8000); i++) udelay(10);
    wr16(h, CORBRP, 0);
    for (int i = 0; i < 100 && (rd16(h, CORBRP) & 0x8000); i++) udelay(10);
    wr16(h, CORBWP, 0);
    wr16(h, RIRBWP, 0x8000);
    h->rirb_rp = 0;
    wr16(h, RINTCNT, 1);
    wr8(h, RIRBSTS, 0x05);
    wr8(h, CORBCTL, 0x02);
    /* The answer flag (RINTCTL) on: some controllers (QEMU's among them)
     * take the next command only after the flag of the last answer was
     * cleared.  It reaches the CPU only with INTCTL's controller bit,
     * which stays off: ring_cmd() polls. */
    wr8(h, RIRBCTL, 0x03);
    return wait8(h->regs + CORBCTL, 0x02, 0x02, 10) && wait8(h->regs + RIRBCTL, 0x02, 0x02, 10);
}

static void rings_stop(struct hda *h)
{
    wr8(h, CORBCTL, 0);
    wr8(h, RIRBCTL, 0);
    wait8(h->regs + CORBCTL, 0x02, 0, 10);
    wait8(h->regs + RIRBCTL, 0x02, 0, 10);
}

/* ---- the codec's widgets ---- */

static int conn_list(struct hda *h, int nid, uint8_t *out, int max)
{
    if (!(h->wcaps[nid] & WCAP_CONN_LIST)) return 0;
    uint32_t len = param(h, nid, P_CONN_LEN);
    bool lng = len & 0x80;
    int n = (int)(len & 0x7F), got = 0, prev = 0;
    int per = lng ? 2 : 4, bits = lng ? 16 : 8;
    for (int i = 0; i < n && got < max; i += per) {
        uint32_t r = verb(h, nid, V_GET_CONN_LIST, (uint8_t)i);
        for (int k = 0; k < per && i + k < n && got < max; k++) {
            uint32_t e = (r >> (k * bits)) & ((1u << bits) - 1);
            bool range = e & (1u << (bits - 1));
            int id = (int)(e & ((1u << (bits - 1)) - 1));
            if (range && prev) {
                for (int x = prev + 1; x <= id && got < max; x++) out[got++] = (uint8_t)x;
            } else {
                out[got++] = (uint8_t)id;
            }
            prev = id;
        }
    }
    return got;
}

/* Depth-first from nid toward an analog DAC; fills p from depth on. */
static bool find_dac(struct hda *h, int nid, struct path *p, int depth)
{
    p->nid[depth] = (uint8_t)nid;
    uint32_t w = h->wcaps[nid];
    int t = WCAP_TYPE(w);
    if (t == W_OUT) {
        if (w & WCAP_DIGITAL) return false;
        p->len = depth + 1;
        return true;
    }
    if (depth + 1 >= MAXPATH) return false;
    if (depth > 0 && t != W_MIXER && t != W_SELECTOR) return false;
    uint8_t c[32];
    int n = conn_list(h, nid, c, 32);
    for (int i = 0; i < n; i++) {
        if (c[i] >= MAXNID || !h->wcaps[c[i]]) continue;
        p->idx[depth] = (uint8_t)i;
        if (find_dac(h, c[i], p, depth + 1)) return true;
    }
    return false;
}

static uint32_t amp_caps(struct hda *h, int nid, bool out)
{
    if (h->wcaps[nid] & WCAP_AMP_OVRD) return param(h, nid, out ? P_AMP_OUT : P_AMP_IN);
    return out ? h->afg_amp_out : h->afg_amp_in;
}

static int amp_steps(uint32_t caps) { return (int)((caps >> 8) & 0x7F); }
static int amp_zero(uint32_t caps)
{
    int z = (int)(caps & 0x7F), n = amp_steps(caps);
    return z > n ? n : z;
}

/* Set one amplifier, both channels: level 0-100 of the way to 0 dB, 0 mutes. */
static void set_amp(struct hda *h, int nid, bool out, int index, int l, int r)
{
    uint32_t caps = amp_caps(h, nid, out);
    int zero = amp_zero(caps);
    uint16_t base = (uint16_t)((out ? AMP_OUT : AMP_IN) | (index & 0xF) << 8);
    int lv[2] = { l, r };
    for (int ch = 0; ch < 2; ch++) {
        int g = lv[ch] <= 0 ? 0 : (zero * lv[ch] + 50) / 100;
        uint16_t v = (uint16_t)(base | (ch ? AMP_RIGHT : AMP_LEFT) | (lv[ch] <= 0 ? AMP_MUTE : 0) | g);
        verb4(h, nid, V_SET_AMP, v);
    }
}

static void power_up(struct hda *h, int nid)
{
    if (h->wcaps[nid] & WCAP_POWER) verb(h, nid, V_SET_POWER, 0);
}

/* Select the route, open the amplifiers on it at 0 dB, turn the pin on. */
static void route(struct hda *h, struct path *p, uint32_t pincaps)
{
    p->pcm_amp = p->master_amp = -1;
    for (int k = 0; k < p->len; k++) {
        int nid = p->nid[k];
        uint32_t w = h->wcaps[nid];
        power_up(h, nid);
        if (k + 1 < p->len) {
            if (WCAP_TYPE(w) == W_MIXER) {
                uint8_t c[32];
                int n = conn_list(h, nid, c, 32);
                if (w & WCAP_IN_AMP)
                    for (int i = 0; i < n && i < 16; i++)
                        set_amp(h, nid, false, i, i == p->idx[k] ? 100 : 0, i == p->idx[k] ? 100 : 0);
            } else {
                verb(h, nid, V_SET_CONN_SELECT, p->idx[k]);
                if (w & WCAP_IN_AMP) set_amp(h, nid, false, p->idx[k], 100, 100);
            }
        }
        if (w & WCAP_OUT_AMP) {
            set_amp(h, nid, true, 0, 100, 100);
            if (amp_steps(amp_caps(h, nid, true)) > 0) {
                if (k == p->len - 1) p->pcm_amp = nid;
                else if (k == 0) p->master_amp = nid;
            }
        }
    }
    int pin = p->nid[0];
    uint8_t ctl = 0x40;
    if (p->dev == 2 && (pincaps & PINCAP_HP)) ctl |= 0x80;
    verb(h, pin, V_SET_PIN_CTL, ctl);
    if (pincaps & PINCAP_EAPD) verb(h, pin, V_SET_EAPD, 0x02);
    verb(h, p->nid[p->len - 1], V_SET_STREAM, STREAM_TAG << 4);
}

/* Look at codec addr for analog outputs; true if it has some. */
static bool probe_codec(struct hda *h, int addr)
{
    h->codec = addr;
    h->nout = 0;
    uint32_t vendor = param(h, 0, P_VENDOR);
    if (vendor == 0xFFFFFFFFu || !vendor) return false;
    h->codec_id = vendor;
    uint32_t nodes = param(h, 0, P_NODES);
    int start = (int)(nodes >> 16) & 0xFF, n = (int)nodes & 0xFF;
    h->afg = 0;
    for (int i = 0; i < n; i++)
        if ((param(h, start + i, P_FG_TYPE) & 0xFF) == 1) { h->afg = start + i; break; }
    if (!h->afg) return false;
    verb(h, h->afg, V_SET_POWER, 0);
    msleep(10);
    h->afg_pcm = param(h, h->afg, P_PCM);
    h->afg_amp_out = param(h, h->afg, P_AMP_OUT);
    h->afg_amp_in = param(h, h->afg, P_AMP_IN);
    nodes = param(h, h->afg, P_NODES);
    start = (int)(nodes >> 16) & 0xFF;
    n = (int)nodes & 0xFF;
    memset(h->wcaps, 0, sizeof h->wcaps);
    for (int i = 0; i < n && start + i < MAXNID; i++) h->wcaps[start + i] = param(h, start + i, P_WCAPS);

    /* line outs first, then speakers, then headphones */
    h->rates = 0x7F;
    for (int want = 0; want <= 2; want++) {
        for (int nid = start; nid < start + n && nid < MAXNID && h->nout < MAXOUT; nid++) {
            uint32_t w = h->wcaps[nid];
            if (WCAP_TYPE(w) != W_PIN || (w & WCAP_DIGITAL)) continue;
            uint32_t cfg = verb(h, nid, V_GET_CONFIG, 0);
            if ((cfg >> 30) == 1) continue;             /* nothing wired to it */
            if ((int)((cfg >> 20) & 0xF) != want) continue;
            uint32_t pc = param(h, nid, P_PINCAPS);
            if (!(pc & PINCAP_OUT)) continue;
            struct path *p = &h->out[h->nout];
            memset(p, 0, sizeof *p);
            p->dev = want;
            if (!find_dac(h, nid, p, 0)) continue;
            int dac = p->nid[p->len - 1];
            uint32_t pcm = h->wcaps[dac] & WCAP_FMT_OVRD ? param(h, dac, P_PCM) : h->afg_pcm;
            if (!(pcm & (1u << 17))) continue;           /* no 16-bit */
            route(h, p, pc);
            h->rates &= pcm & 0x7F;
            h->nout++;
        }
    }
    return h->nout > 0;
}

/* ---- the stream ---- */

static const struct { int rate; uint16_t fmt; } rate_fmt[7] = {
    { 8000, 0x0500 }, { 11025, 0x4300 }, { 16000, 0x0200 }, { 22050, 0x4100 },
    { 32000, 0x0A00 }, { 44100, 0x4000 }, { 48000, 0x0000 },
};

static void stream_stop(struct hda *h)
{
    h->sd[SD_CTL] &= (uint8_t)~(SDCTL_RUN | SDCTL_IOCE | SDCTL_DEIE);
    wait8(h->sd + SD_CTL, SDCTL_RUN, 0, 10);
    h->sd[SD_STS] = SDSTS_CLEAR;
    h->running = false;
}

/* The BDL and the ring length for the current buffer size.  Stopped. */
static void program_stream(struct hda *h)
{
    for (int i = 0; i < SND_NBUF; i++) {
        h->bdl[2 * i] = h->page_phys[i];
        h->bdl[2 * i + 1] = (uint64_t)(uint32_t)h->period | (uint64_t)1 << 32;     /* length, IOC */
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sd_wr32(h, SD_BDPL, (uint32_t)h->bdl_phys);
    sd_wr32(h, SD_BDPU, (uint32_t)(h->bdl_phys >> 32));
    sd_wr32(h, SD_CBL, (uint32_t)(h->period * SND_NBUF));
    sd_wr16(h, SD_LVI, SND_NBUF - 1);
    sd_wr16(h, SD_FMT, h->fmt);
    h->sd[SD_CTL + 2] = (uint8_t)(STREAM_TAG << 4);
}

static void hda_reset(struct snd_card *c)
{
    struct hda *h = c->priv;
    stream_stop(h);
    h->sd[SD_CTL] |= SDCTL_SRST;
    wait8(h->sd + SD_CTL, SDCTL_SRST, SDCTL_SRST, 10);
    h->sd[SD_CTL] &= (uint8_t)~SDCTL_SRST;
    wait8(h->sd + SD_CTL, SDCTL_SRST, 0, 10);
    program_stream(h);
}

static int hda_set_rate(struct snd_card *c, int rate)
{
    struct hda *h = c->priv;
    int got = 48000;
    uint16_t fmt = 0;
    for (int i = 0; i < 7; i++)
        if (rate_fmt[i].rate == rate && (h->rates & (1u << i))) { got = rate; fmt = rate_fmt[i].fmt; }
    if (got == 48000 && !(h->rates & 0x40) && (h->rates & 0x20)) { got = 44100; fmt = 0x4000; }
    h->fmt = (uint16_t)(fmt | 0x10 | 1);        /* 16-bit, 2 channels */
    stream_stop(h);
    sd_wr16(h, SD_FMT, h->fmt);
    for (int k = 0; k < h->nout; k++) verb4(h, h->out[k].nid[h->out[k].len - 1], V_SET_FORMAT, h->fmt);
    return got;
}

static int hda_set_period(struct snd_card *c, int bytes)
{
    struct hda *h = c->priv;
    bytes = (bytes + 127) & ~127;
    if (bytes > SND_PAGE) bytes = SND_PAGE;
    if (bytes != h->period) {
        h->period = bytes;
        if (!h->running) program_stream(h);
    }
    return bytes;
}

static void hda_queue(struct snd_card *c, int i, int bytes)
{
    struct hda *h = c->priv;
    if (bytes < h->period) memset(c->page[i] + bytes, 0, (size_t)(h->period - bytes));
    memset(c->page[(i + 1) & (SND_NBUF - 1)], 0, (size_t)h->period);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!h->running) {
        h->sd[SD_STS] = SDSTS_CLEAR;
        h->sd[SD_CTL] |= SDCTL_RUN | SDCTL_IOCE | SDCTL_DEIE;
        h->running = true;
    }
}

static bool hda_position(struct snd_card *c, int *cur, int *left)
{
    struct hda *h = c->priv;
    if (!h->running) return false;
    uint32_t lpib = sd_rd32(h, SD_LPIB) % (uint32_t)(h->period * SND_NBUF);
    *cur = (int)(lpib / (uint32_t)h->period);
    *left = h->period - (int)(lpib % (uint32_t)h->period);
    return true;
}

static void hda_halt(struct snd_card *c)
{
    stream_stop(c->priv);
}

static bool hda_set_volume(struct snd_card *c, int master, int pcm)
{
    struct hda *h = c->priv;
    bool any = false;
    for (int k = 0; k < h->nout; k++) {
        struct path *p = &h->out[k];
        int ml = master & 0xFF, mr = (master >> 8) & 0xFF, pl = pcm & 0xFF, pr = (pcm >> 8) & 0xFF;
        if (p->pcm_amp >= 0 && p->master_amp >= 0) {
            set_amp(h, p->master_amp, true, 0, ml, mr);
            set_amp(h, p->pcm_amp, true, 0, pl, pr);
        } else if (p->pcm_amp >= 0 || p->master_amp >= 0) {
            int nid = p->pcm_amp >= 0 ? p->pcm_amp : p->master_amp;
            set_amp(h, nid, true, 0, ml * pl / 100, mr * pr / 100);
        } else {
            continue;
        }
        any = true;
    }
    return any;
}

static const char *dev_name(int dev)
{
    return dev == 0 ? "line out" : dev == 1 ? "speaker" : "headphones";
}

static void hda_describe(struct snd_card *c, struct sbuf *s)
{
    struct hda *h = c->priv;
    sb_printf(s, "card: Intel HD Audio %04x:%04x, irq %u\n", h->pci->vendor, h->pci->device, h->pci->irq_line);
    sb_printf(s, "codec: %d, %08x%s\n", h->codec, h->codec_id, h->imm ? ", immediate commands" : "");
    for (int k = 0; k < h->nout; k++) {
        struct path *p = &h->out[k];
        sb_printf(s, "output: %s, pin %#x <- dac %#x, volume %s\n", dev_name(p->dev), p->nid[0],
                  p->nid[p->len - 1], p->pcm_amp >= 0 || p->master_amp >= 0 ? "codec" : "software");
    }
    sb_printf(s, "stream: %s, buffer %d bytes, format %#06x\n", h->running ? "running" : "stopped",
              h->period, h->fmt);
}

static const struct snd_ops hda_ops = {
    .set_rate = hda_set_rate,
    .set_period = hda_set_period,
    .reset = hda_reset,
    .queue = hda_queue,
    .position = hda_position,
    .halt = hda_halt,
    .set_volume = hda_set_volume,
    .describe = hda_describe,
};

static bool hda_irq(void *ctx)
{
    struct hda *h = ctx;
    uint32_t is = rd32(h, INTSTS);
    if (!is || is == 0xFFFFFFFFu) return false;
    uint8_t st = h->sd[SD_STS];
    h->sd[SD_STS] = st & SDSTS_CLEAR;
    wr8(h, RIRBSTS, 0x05);
    h->irqs++;
    snd_interrupt(&h->card);
    return true;
}

/* ---- finding the card ---- */

static bool controller_reset(struct hda *h)
{
    wr32(h, GCTL, rd32(h, GCTL) & ~GCTL_CRST);
    for (int i = 0; i < 1000 && (rd32(h, GCTL) & GCTL_CRST); i++) udelay(100);
    if (rd32(h, GCTL) & GCTL_CRST) return false;
    udelay(500);
    wr32(h, GCTL, rd32(h, GCTL) | GCTL_CRST);
    for (int i = 0; i < 1000 && !(rd32(h, GCTL) & GCTL_CRST); i++) udelay(100);
    if (!(rd32(h, GCTL) & GCTL_CRST)) return false;
    msleep(2);          /* codecs say they are there within 521 us */
    return true;
}

static int hda_probe(struct pci_dev *d)
{
    uint32_t bar = d->bar[0];
    if (!bar || (bar & 1)) return -ENODEV;
    paddr_t base = bar & ~(paddr_t)0xF;
    if (((bar >> 1) & 3) == 2) base |= (paddr_t)d->bar[1] << 32;
    pci_enable(d);
    if (d->vendor == 0x8086) {
        /* traffic class 0 for the controller's DMA, as Intel asks */
        uint32_t v = pci_read32(d, 0x44);
        pci_write32(d, 0x44, v & ~7u);
    }
    struct hda *h = kzalloc(sizeof *h);
    if (!h) return -ENOMEM;
    h->pci = d;
    mutex_init(&h->cmd);
    h->regs = ioremap(base, 0x4000, PTE_CACHE_UC);
    if (!h->regs) goto fail;
    uint16_t gcap = rd16(h, GCAP);
    h->iss = (gcap >> 8) & 0xF;
    h->oss = (gcap >> 12) & 0xF;
    if (!h->oss) {
        printk("hda: %04x:%04x 재생 스트림이 없는 컨트롤러라 건너뜀\n", d->vendor, d->device);
        goto fail;
    }
    h->sd = h->regs + 0x80 + 0x20 * h->iss;
    wr32(h, INTCTL, 0);
    rings_stop(h);
    if (!controller_reset(h)) {
        printk("hda: %04x:%04x 컨트롤러가 리셋되지 않음\n", d->vendor, d->device);
        goto fail;
    }
    uint16_t codecs = rd16(h, STATESTS) & 0x7FFF;
    wr16(h, STATESTS, codecs);

    struct page *pg = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!pg) goto fail;
    uint8_t *page = page_address(pg);
    paddr_t phys = page_to_phys(pg);
    h->bdl = (uint64_t *)(page + 0x400);
    h->bdl_phys = phys + 0x400;
    const char *opt = boot_cmdline_get("hda");
    h->imm = opt && !strncmp(opt, "imm", 3);
    if (!h->imm && !rings_start(h, page, phys)) h->imm = true;

    int found = -1;
    for (int a = 0; a < 15 && found < 0; a++)
        if ((codecs & (1u << a)) && probe_codec(h, a)) found = a;
    if (found < 0) {
        /* QEMU's -device intel-hda alone is a controller with no codec on
           its link: the sound needs -device hda-output (or hda-duplex). */
        printk("hda: %04x:%04x 아날로그 출력이 있는 코덱이 없음 (코덱 %#x)%s\n", d->vendor, d->device, codecs,
               codecs ? "" : " - 링크에 코덱이 하나도 없습니다 (QEMU라면 -device hda-output을 함께 넣으세요)");
        goto fail;
    }

    for (int i = 0; i < SND_NBUF; i++) {
        struct page *b = alloc_pages(0, GFP_ZERO | GFP_DMA32);
        if (!b) goto fail;
        h->card.page[i] = page_address(b);
        h->page_phys[i] = page_to_phys(b);
    }
    h->period = SND_PAGE;
    h->card.name = "Intel HD Audio";
    h->card.id = "HDA";
    h->card.ops = &hda_ops;
    h->card.priv = h;
    hda_set_rate(&h->card, 48000);
    hda_reset(&h->card);
    d->priv = h;

    bool irq = pci_request_irq(d, hda_irq, h) >= 0;
    if (irq) wr32(h, INTCTL, INT_GIE | 1u << h->iss);
    else printk("hda: 인터럽트를 받지 못함, 10ms마다 확인으로 재생\n");

    char outs[64];
    size_t o = 0;
    outs[0] = 0;
    for (int k = 0; k < h->nout; k++) {
        const char *nm = h->out[k].dev == 0 ? "라인 출력" : h->out[k].dev == 1 ? "스피커" : "헤드폰";
        o += (size_t)snprintf(outs + o, sizeof outs - o, "%s%s", k ? ", " : "", nm);
        if (o >= sizeof outs) break;
    }
    printk("hda: %04x:%04x HD Audio %u.%u, 코덱 %d %08x, 출력: %s, 명령 %s, irq %u\n", d->vendor, d->device,
           rd8(h, VMAJ), rd8(h, VMIN), h->codec, h->codec_id, outs, h->imm ? "즉시" : "링", d->irq_line);
    snd_register(&h->card);
    return 0;

fail:
    /* pages and the mapping stay: a failed probe happens once, at boot */
    if (h->regs) rings_stop(h);
    kfree(h);
    return -ENODEV;
}

static struct pci_driver hda_driver = {
    .name = "hda",
    .by_class = true,
    .class_code = 0x04,
    .subclass = 0x03,
    .prog_if = 0xFF,
    .probe = hda_probe,
};

void hda_init(void)
{
    pci_register_driver(&hda_driver);
}
