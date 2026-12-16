/*
 * ac97.c: an Intel AC'97 controller (the ICH audio of PCs from 1999 on;
 * QEMU's -device AC97), as a card for drivers/sound.c.
 *
 * The controller has two parts.  The mixer (BAR0) is the codec's
 * registers: volumes, the sample rate.  The bus master (BAR1) reads the
 * samples from memory by itself.  It walks a list of 32 buffer
 * descriptors, each pointing at one of sound.c's pages, from the current
 * index (CIV) up to the last valid one (LVI), and raises an interrupt as
 * each page is done.  Playing more is moving LVI on; if it ran dry it
 * halted at LVI.
 *
 * The rate goes to the codec as it is (Variable Rate Audio); a codec
 * without VRA plays 48000 Hz, and sound.c repeats frames to make the
 * rate fit (boot option ac97=novra does that on any card, to test it).
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include "../fs/proc/procfs.h"
#include <kernel/sched.h>
#include <kernel/sound.h>
#include <kernel/timer.h>
#include <lib/string.h>

/* mixer (codec) registers, BAR0 */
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

/* bus master, BAR1: PCM out box at 0x10 */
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

#define BD_IOC          0x80000000u

struct bd {
    uint32_t addr;
    uint32_t ctl;               /* samples (16-bit units) | BD_IOC */
};

static struct {
    struct snd_card card;
    struct pci_dev *pci;
    uint16_t nam, nabm;
    bool vra;
    uint32_t codec_id;
    struct bd *bdl;
    bool running;
} ac;

/* ---- the codec ---- */

static uint16_t att(int v, int steps)
{
    /* 100 is no attenuation, 0 is mute */
    return v <= 0 ? 0x80 : (uint16_t)((100 - v) * steps / 100);
}

static void set_level(uint16_t reg, int level, int steps, int zero)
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

static bool ac97_set_volume(struct snd_card *c, int master, int pcm)
{
    (void)c;
    set_level(NAM_MASTER, master, 63, 0);               /* 0 dB .. -94.5 dB */
    set_level(NAM_PCM_OUT, pcm, 0x1F - 0x08, 0x08);     /* 0 dB .. -34.5 dB */
    return true;
}

static int ac97_set_rate(struct snd_card *c, int rate)
{
    (void)c;
    if (!ac.vra) return 48000;
    outw((uint16_t)(ac.nam + NAM_FRONT_RATE), (uint16_t)rate);
    int got = inw((uint16_t)(ac.nam + NAM_FRONT_RATE));
    return got < 8000 ? rate : got;
}

/* ---- the bus master ---- */

static void ac97_reset(struct snd_card *c)
{
    (void)c;
    outb((uint16_t)(ac.nabm + PO_CR), 0);
    outb((uint16_t)(ac.nabm + PO_CR), CR_RR);
    for (int i = 0; i < 1000 && (inb((uint16_t)(ac.nabm + PO_CR)) & CR_RR); i++)
        io_wait();
    outl((uint16_t)(ac.nabm + PO_BDBAR), (uint32_t)virt_to_phys(ac.bdl));
    outb((uint16_t)(ac.nabm + PO_SR), SR_CLEAR);
    ac.running = false;
}

static void ac97_queue(struct snd_card *c, int i, int bytes)
{
    (void)c;
    ac.bdl[i].ctl = BD_IOC | (uint32_t)(bytes / 2);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    outb((uint16_t)(ac.nabm + PO_LVI), (uint8_t)i);
    if (!ac.running) {
        outb((uint16_t)(ac.nabm + PO_CR), CR_RPBM | CR_IOCE | CR_LVBIE | CR_FEIE);
        ac.running = true;
    }
}

static bool ac97_position(struct snd_card *c, int *cur, int *left)
{
    (void)c;
    if (inb((uint16_t)(ac.nabm + PO_SR)) & SR_DCH) return false;
    *cur = inb((uint16_t)(ac.nabm + PO_CIV)) & (SND_NBUF - 1);
    *left = inw((uint16_t)(ac.nabm + PO_PICB)) * 2;
    return true;
}

static bool ac97_irq(void *ctx)
{
    (void)ctx;
    uint8_t sr = inb((uint16_t)(ac.nabm + PO_SR));
    if (!(sr & SR_CLEAR)) return false;
    outb((uint16_t)(ac.nabm + PO_SR), sr & SR_CLEAR);
    snd_interrupt(&ac.card);
    return true;
}

static void ac97_describe(struct snd_card *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "card: Intel AC'97 %04x:%04x, irq %u\n", ac.pci->vendor, ac.pci->device, ac.pci->irq_line);
    sb_printf(s, "codec: %08x\n", ac.codec_id);
    sb_printf(s, "vra: %s\n", ac.vra ? "yes" : "no");
}

static const struct snd_ops ac97_ops = {
    .set_rate = ac97_set_rate,
    .reset = ac97_reset,
    .queue = ac97_queue,
    .position = ac97_position,
    .set_volume = ac97_set_volume,
    .describe = ac97_describe,
};

/* ---- finding the card ---- */

static int ac97_probe(struct pci_dev *d)
{
    if (ac.pci) return -EBUSY;
    uint16_t nam = pci_bar_io(d, 0), nabm = pci_bar_io(d, 1);
    if (!nam || !nabm) {
        printk("ac97: I/O 포트가 없는 카드라 건너뜀\n");
        return -ENODEV;
    }
    pci_enable(d);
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

    struct page *p = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!p) return -ENOMEM;
    ac.bdl = page_address(p);
    for (int i = 0; i < SND_NBUF; i++) {
        struct page *b = alloc_pages(0, GFP_ZERO | GFP_DMA32);
        if (!b) return -ENOMEM;
        ac.card.page[i] = page_address(b);
        ac.bdl[i].addr = (uint32_t)page_to_phys(b);
        ac.bdl[i].ctl = 0;
    }
    ac.pci = d;
    ac.card.name = "Intel AC'97";
    ac.card.id = "AC97";
    ac.card.ops = &ac97_ops;
    ac97_reset(&ac.card);
    ac.codec_id = (uint32_t)inw((uint16_t)(nam + NAM_VENDOR1)) << 16 | inw((uint16_t)(nam + NAM_VENDOR2));
    if (pci_request_irq(d, ac97_irq, NULL) < 0)
        printk("ac97: 인터럽트를 받지 못함, 10ms마다 확인으로 재생\n");
    printk("ac97: %04x:%04x 사운드 카드, 코덱 %08x, 가변 샘플레이트 %s, irq %u\n",
           d->vendor, d->device, ac.codec_id, ac.vra ? "있음" : "없음(48000Hz로 맞춤)", d->irq_line);
    snd_register(&ac.card);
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

void ac97_init(void)
{
    for (unsigned i = 0; i < sizeof ac97_drivers / sizeof ac97_drivers[0]; i++) {
        ac97_drivers[i].probe = ac97_probe;
        pci_register_driver(&ac97_drivers[i]);
    }
}
