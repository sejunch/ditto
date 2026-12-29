/*
 * ahci.c: SATA disks and optical drives behind an AHCI controller.
 *
 * Every PC made since about 2008 talks to its SATA disks (and many M.2
 * SATA SSDs) through AHCI, and so do QEMU's q35 machine, VirtualBox and
 * VMware when asked.  Disks become /dev/sda, /dev/sdb ...; optical drives
 * become /dev/sr0 ... and are read-only.
 *
 * The controller is found by its PCI class (01:06:01), whatever its
 * vendor.  The firmware has already set it up, so the driver does not
 * reset the whole controller (on some chips that forgets which ports
 * exist); it asks the firmware to let go if it says it owns it, then
 * stops each port, gives it its own memory and starts it again.
 *
 * Each port runs one command at a time, in slot 0: a command FIS, one
 * PRD entry and a 64 KiB bounce buffer that is physically contiguous, so
 * callers may pass any kernel buffer.  Disks are read with READ DMA EXT
 * (or READ DMA on drives without 48-bit addressing); optical drives with
 * the SCSI READ(10) command in an ATAPI packet, 2048-byte blocks cut into
 * the 512-byte sectors the block layer uses.  Completion comes by
 * interrupt; the waiter also looks every 100 ms, so a lost interrupt costs
 * time and never a hang.  A command that fails or takes more than 10 s
 * restarts the port and returns EIO.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <kernel/block.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

/* controller registers */
#define CAP   0x00
#define GHC   0x04
#define IS    0x08
#define PI    0x0C
#define VS    0x10
#define CAP2  0x24
#define BOHC  0x28

#define CAP_SCLO (1u << 24)
#define CAP_SSS  (1u << 27)
#define GHC_IE   (1u << 1)
#define GHC_AE   (1u << 31)
#define CAP2_BOH (1u << 0)
#define BOHC_BOS (1u << 0)
#define BOHC_OOS (1u << 1)
#define BOHC_BB  (1u << 4)

/* port registers, at 0x100 + port * 0x80 */
#define PxCLB  0x00
#define PxCLBU 0x04
#define PxFB   0x08
#define PxFBU  0x0C
#define PxIS   0x10
#define PxIE   0x14
#define PxCMD  0x18
#define PxTFD  0x20
#define PxSIG  0x24
#define PxSSTS 0x28
#define PxSCTL 0x2C
#define PxSERR 0x30
#define PxCI   0x38

#define CMD_ST    (1u << 0)
#define CMD_SUD   (1u << 1)
#define CMD_POD   (1u << 2)
#define CMD_CLO   (1u << 3)
#define CMD_FRE   (1u << 4)
#define CMD_FR    (1u << 14)
#define CMD_CR    (1u << 15)
#define CMD_ATAPI (1u << 24)

#define IS_DHRS (1u << 0)
#define IS_PSS  (1u << 1)
#define IS_IFS  (1u << 27)
#define IS_HBDS (1u << 28)
#define IS_HBFS (1u << 29)
#define IS_TFES (1u << 30)
#define IS_ERRORS (IS_IFS | IS_HBDS | IS_HBFS | IS_TFES)

#define TFD_ERR (1u << 0)
#define TFD_DRQ (1u << 3)
#define TFD_BSY (1u << 7)

#define SIG_ATA   0x00000101u
#define SIG_ATAPI 0xEB140101u

/* ATA commands */
#define ATA_READ_DMA       0xC8
#define ATA_WRITE_DMA      0xCA
#define ATA_READ_DMA_EXT   0x25
#define ATA_WRITE_DMA_EXT  0x35
#define ATA_FLUSH          0xE7
#define ATA_FLUSH_EXT      0xEA
#define ATA_IDENTIFY       0xEC
#define ATA_IDENTIFY_PACKET 0xA1
#define ATA_PACKET         0xA0

#define BOUNCE_ORDER 4
#define BOUNCE_SIZE (4096u << BOUNCE_ORDER)
#define CD_BLOCK 2048u

/* command header, 32 bytes, 32 to a list */
struct cmd_header {
    uint32_t flags;             /* CFL 0-4, A 5, W 6, PRDTL 16-31 */
    volatile uint32_t prdbc;
    uint32_t ctba, ctbau;
    uint32_t reserved[4];
} __attribute__((packed));

struct prd {
    uint32_t dba, dbau, reserved, dbc;  /* dbc: bytes - 1 */
} __attribute__((packed));

struct cmd_table {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t reserved[48];
    struct prd prdt[1];
} __attribute__((packed));

struct hba;

struct port {
    struct blkdev bd;
    struct hba *hba;
    int no;
    volatile uint8_t *regs;
    struct cmd_header *list;    /* 1 KiB at the start of the port's page */
    struct cmd_table *table;    /* at 0x800 */
    uint8_t *bounce;
    paddr_t page_pa, bounce_pa;
    bool atapi, lba48, can_flush;
    struct mutex lock;
    struct wait_queue wq;
    volatile bool done;
    volatile uint32_t irq_status;
    uint64_t errors, timeouts;
};

struct hba {
    struct pci_dev *pci;
    volatile uint8_t *regs;
    uint32_t cap;
    bool irq;
    struct port *ports[32];
};

static int ncds;

static inline uint32_t hrd(struct hba *h, uint32_t r) { return *(volatile uint32_t *)(h->regs + r); }
static inline void hwr(struct hba *h, uint32_t r, uint32_t v) { *(volatile uint32_t *)(h->regs + r) = v; }
static inline uint32_t prd(struct port *p, uint32_t r) { return *(volatile uint32_t *)(p->regs + r); }
static inline void pwr(struct port *p, uint32_t r, uint32_t v) { *(volatile uint32_t *)(p->regs + r) = v; }

/* Wait until (reg & mask) == want, for at most ms milliseconds. */
static bool wait_reg(volatile uint8_t *base, uint32_t reg, uint32_t mask, uint32_t want, uint64_t ms)
{
    uint64_t end = clock_monotonic_ns() + ms * 1000000;
    for (;;) {
        if ((*(volatile uint32_t *)(base + reg) & mask) == want) return true;
        if (clock_monotonic_ns() > end) return false;
        udelay(ms > 50 ? 1000 : 50);
    }
}

static bool port_stop(struct port *p)
{
    pwr(p, PxCMD, prd(p, PxCMD) & ~CMD_ST);
    if (!wait_reg(p->regs, PxCMD, CMD_CR, 0, 500)) return false;
    pwr(p, PxCMD, prd(p, PxCMD) & ~CMD_FRE);
    return wait_reg(p->regs, PxCMD, CMD_FR, 0, 500);
}

/* COMRESET: hold DET at 1 for a millisecond, then wait for the link. */
static bool port_comreset(struct port *p)
{
    pwr(p, PxSCTL, (prd(p, PxSCTL) & ~0xFu) | 1);
    udelay(2000);
    pwr(p, PxSCTL, prd(p, PxSCTL) & ~0xFu);
    bool up = wait_reg(p->regs, PxSSTS, 0xF, 3, 1000);
    pwr(p, PxSERR, 0xFFFFFFFF);
    return up;
}

/* After an error or a timeout: stop the port, clear the error, start it. */
static void port_recover(struct port *p)
{
    port_stop(p);
    pwr(p, PxSERR, 0xFFFFFFFF);
    pwr(p, PxIS, 0xFFFFFFFF);
    pwr(p, PxCMD, prd(p, PxCMD) | CMD_FRE);
    if (prd(p, PxTFD) & (TFD_BSY | TFD_DRQ)) {
        bool clo = false;
        if (p->hba->cap & CAP_SCLO) {
            pwr(p, PxCMD, prd(p, PxCMD) | CMD_CLO);
            clo = wait_reg(p->regs, PxCMD, CMD_CLO, 0, 500);
        }
        if (!clo || (prd(p, PxTFD) & (TFD_BSY | TFD_DRQ))) {
            port_comreset(p);
            wait_reg(p->regs, PxTFD, TFD_BSY | TFD_DRQ, 0, 5000);
        }
    }
    pwr(p, PxCMD, prd(p, PxCMD) | CMD_ST);
}

static bool ahci_irq(void *ctx)
{
    struct hba *h = ctx;
    uint32_t is = hrd(h, IS);
    if (!is) return false;
    for (int i = 0; i < 32; i++) {
        if (!(is & (1u << i))) continue;
        struct port *p = h->ports[i];
        if (!p) {
            /* a port without a drive: quiet it */
            volatile uint8_t *pr = h->regs + 0x100 + 0x80 * i;
            *(volatile uint32_t *)(pr + PxIS) = *(volatile uint32_t *)(pr + PxIS);
            continue;
        }
        uint32_t pis = prd(p, PxIS);
        pwr(p, PxIS, pis);
        p->irq_status |= pis;
        p->done = true;
        wake_up(&p->wq);
    }
    hwr(h, IS, is);
    return true;
}

/*
 * Build the command in slot 0 and run it.  fis: the 20-byte register
 * FIS; packet: a 12-byte ATAPI command or NULL; bytes of data move
 * through the bounce buffer (0: none).
 */
static int run_command(struct port *p, const uint8_t fis[20], const uint8_t *packet, uint32_t bytes,
                       bool write, uint64_t timeout_ms)
{
    struct cmd_table *t = p->table;
    memset(t, 0, sizeof *t);
    memcpy(t->cfis, fis, 20);
    if (packet) memcpy(t->acmd, packet, 12);
    if (bytes) {
        t->prdt[0].dba = (uint32_t)p->bounce_pa;
        t->prdt[0].dbau = (uint32_t)(p->bounce_pa >> 32);
        t->prdt[0].dbc = bytes - 1;
    }
    struct cmd_header *c = &p->list[0];
    c->flags = 5 | (packet ? 1u << 5 : 0) | (write ? 1u << 6 : 0) | (bytes ? 1u << 16 : 0);
    c->prdbc = 0;
    __sync_synchronize();

    p->done = false;
    p->irq_status = 0;
    pwr(p, PxIS, 0xFFFFFFFF);
    pwr(p, PxCI, 1);

    uint64_t end = clock_monotonic_ns() + timeout_ms * 1000000;
    int r = 0;
    for (;;) {
        prepare_to_wait(&p->wq, TASK_UNINTERRUPTIBLE);
        uint32_t is = p->irq_status | prd(p, PxIS);
        if (is & IS_ERRORS) {
            r = -EIO;
            break;
        }
        if (!(prd(p, PxCI) & 1)) {
            if (prd(p, PxTFD) & TFD_ERR) r = -EIO;
            break;
        }
        if (clock_monotonic_ns() > end) {
            r = -ETIMEDOUT;
            break;
        }
        schedule_timeout(p->hba->irq ? ms_to_ticks(100) : 1);
    }
    finish_wait(&p->wq);
    if (r) {
        if (r == -ETIMEDOUT) p->timeouts++;
        else p->errors++;
        /* An optical drive answers "check condition" for ordinary things,
         * such as having no disc in; its callers decide what that means. */
        if (!packet || r == -ETIMEDOUT)
            printk("%s: command %02x failed (tfd %02x, is %08x, serr %08x)\n", p->bd.name, fis[2],
                   prd(p, PxTFD), p->irq_status | prd(p, PxIS), prd(p, PxSERR));
        port_recover(p);
        return -EIO;
    }
    return 0;
}

static void ata_fis(uint8_t f[20], uint8_t cmd, uint64_t lba, uint16_t count, bool lba_mode)
{
    memset(f, 0, 20);
    f[0] = 0x27;                /* register, host to device */
    f[1] = 0x80;                /* this is a command */
    f[2] = cmd;
    f[4] = (uint8_t)lba;
    f[5] = (uint8_t)(lba >> 8);
    f[6] = (uint8_t)(lba >> 16);
    f[7] = lba_mode ? 0x40 : 0;
    f[8] = (uint8_t)(lba >> 24);
    f[9] = (uint8_t)(lba >> 32);
    f[10] = (uint8_t)(lba >> 40);
    f[12] = (uint8_t)count;
    f[13] = (uint8_t)(count >> 8);
}

/* ---- disks ---- */

static int disk_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write)
{
    struct port *p = bd->priv;
    uint32_t max = BOUNCE_SIZE / SECTOR_SIZE;
    mutex_lock(&p->lock);
    int r = 0;
    while (count) {
        uint32_t n = count < max ? count : max;
        uint32_t bytes = n * SECTOR_SIZE;
        uint8_t fis[20];
        if (p->lba48) {
            ata_fis(fis, write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT, sector, (uint16_t)n, true);
        } else {
            ata_fis(fis, write ? ATA_WRITE_DMA : ATA_READ_DMA, sector & 0xFFFFFF, (uint16_t)n, true);
            fis[7] |= (uint8_t)((sector >> 24) & 0xF);
            fis[8] = fis[9] = fis[10] = 0;
        }
        if (write) memcpy(p->bounce, buf, bytes);
        if ((r = run_command(p, fis, NULL, bytes, write, 10000))) break;
        if (!write) memcpy(buf, p->bounce, bytes);
        buf = (uint8_t *)buf + bytes;
        sector += n;
        count -= n;
    }
    mutex_unlock(&p->lock);
    return r;
}

static int disk_flush(struct blkdev *bd)
{
    struct port *p = bd->priv;
    if (!p->can_flush) return 0;
    mutex_lock(&p->lock);
    uint8_t fis[20];
    ata_fis(fis, p->lba48 ? ATA_FLUSH_EXT : ATA_FLUSH, 0, 0, false);
    int r = run_command(p, fis, NULL, 0, false, 30000);
    mutex_unlock(&p->lock);
    return r;
}

static const struct blkdev_ops disk_ops = { .rw = disk_rw, .flush = disk_flush };

/* ---- optical drives ---- */

static int packet(struct port *p, const uint8_t cdb[12], uint32_t bytes)
{
    uint8_t fis[20];
    ata_fis(fis, ATA_PACKET, 0, 0, false);
    fis[3] = bytes ? 1 : 0;     /* features: DMA */
    fis[5] = 0xFE;              /* byte count limit, for PIO; harmless with DMA */
    fis[6] = 0xFF;
    return run_command(p, fis, cdb, bytes, false, 10000);
}

static int cd_read_blocks(struct port *p, uint32_t lba, uint16_t blocks)
{
    uint8_t cdb[12] = { 0x28, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                        (uint8_t)lba, 0, (uint8_t)(blocks >> 8), (uint8_t)blocks, 0, 0, 0 };
    return packet(p, cdb, blocks * CD_BLOCK);
}

static int cd_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write)
{
    struct port *p = bd->priv;
    if (write) return -EROFS;
    mutex_lock(&p->lock);
    int r = 0;
    while (count) {
        uint32_t off = (uint32_t)(sector % 4) * SECTOR_SIZE;
        uint32_t bytes = count * SECTOR_SIZE;
        if (bytes > BOUNCE_SIZE - off) bytes = BOUNCE_SIZE - off;
        uint32_t blocks = (off + bytes + CD_BLOCK - 1) / CD_BLOCK;
        if ((r = cd_read_blocks(p, (uint32_t)(sector / 4), (uint16_t)blocks))) break;
        memcpy(buf, p->bounce + off, bytes);
        buf = (uint8_t *)buf + bytes;
        sector += bytes / SECTOR_SIZE;
        count -= bytes / SECTOR_SIZE;
    }
    mutex_unlock(&p->lock);
    return r;
}

static int cd_flush(struct blkdev *bd)
{
    (void)bd;
    return 0;
}

static const struct blkdev_ops cd_ops = { .rw = cd_rw, .flush = cd_flush };

/* READ CAPACITY: the number of 2048-byte blocks, 0 if no disc is in. */
static uint64_t cd_capacity(struct port *p)
{
    for (int tries = 0; tries < 4; tries++) {
        uint8_t tur[12] = { 0 };    /* TEST UNIT READY: clears "medium changed" */
        packet(p, tur, 0);
        uint8_t cdb[12] = { 0x25 };
        if (packet(p, cdb, 8) == 0) {
            const uint8_t *b = p->bounce;
            uint32_t last = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
            uint32_t bsize = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
            if (bsize && bsize != CD_BLOCK) printk("%s: block size %u, reading 2048\n", p->bd.name, bsize);
            return (uint64_t)last + 1;
        }
        msleep(100);
    }
    return 0;
}

/* ---- bringing a port up ---- */

/* IDENTIFY strings are big-endian words padded with spaces. */
static void ata_string(char *out, size_t n, const uint16_t *w, int words)
{
    size_t k = 0;
    for (int i = 0; i < words && k + 2 < n; i++) {
        out[k++] = (char)(w[i] >> 8);
        out[k++] = (char)w[i];
    }
    out[k] = 0;
    while (k && out[k - 1] == ' ') out[--k] = 0;
    char *s = out;
    while (*s == ' ') s++;
    memmove(out, s, strlen(s) + 1);
}

static void free_port(struct port *p)
{
    if (p->bounce) free_pages(phys_to_page(p->bounce_pa), BOUNCE_ORDER);
    if (p->list) free_pages(phys_to_page(p->page_pa), 0);
    kfree(p);
}

static void port_init(struct hba *h, int no)
{
    struct port *p = kzalloc(sizeof *p);
    if (!p) return;
    p->hba = h;
    p->no = no;
    p->regs = h->regs + 0x100 + 0x80 * no;
    mutex_init(&p->lock);
    wait_queue_init(&p->wq);
    snprintf(p->bd.name, sizeof p->bd.name, "port%d", no);

    if (!port_stop(p)) {
        printk("ahci: port %d does not stop; leaving it\n", no);
        kfree(p);
        return;
    }
    struct page *pg = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    struct page *bb = alloc_pages(BOUNCE_ORDER, GFP_DMA32);
    if (!pg || !bb) {
        if (pg) free_pages(pg, 0);
        if (bb) free_pages(bb, BOUNCE_ORDER);
        kfree(p);
        return;
    }
    p->page_pa = page_to_phys(pg);
    p->list = page_address(pg);
    p->table = (struct cmd_table *)((uint8_t *)p->list + 0x800);
    p->bounce = page_address(bb);
    p->bounce_pa = page_to_phys(bb);
    paddr_t fis_pa = p->page_pa + 0x400, table_pa = p->page_pa + 0x800;
    p->list[0].ctba = (uint32_t)table_pa;
    p->list[0].ctbau = (uint32_t)(table_pa >> 32);

    pwr(p, PxCLB, (uint32_t)p->page_pa);
    pwr(p, PxCLBU, (uint32_t)(p->page_pa >> 32));
    pwr(p, PxFB, (uint32_t)fis_pa);
    pwr(p, PxFBU, (uint32_t)(fis_pa >> 32));
    pwr(p, PxSERR, 0xFFFFFFFF);
    pwr(p, PxIS, 0xFFFFFFFF);
    uint32_t cmd = prd(p, PxCMD) | CMD_FRE | CMD_POD;
    if (h->cap & CAP_SSS) cmd |= CMD_SUD;
    pwr(p, PxCMD, cmd);

    /* Is anything there?  An empty port says so at once (DET 0); a drive
     * that sees the link but not the conversation (DET 1) gets a COMRESET. */
    wait_reg(p->regs, PxSSTS, 0xF, 3, 50);
    uint32_t det = prd(p, PxSSTS) & 0xF;
    if (det == 0 || det == 4) goto empty;
    if (det != 3 && !port_comreset(p)) goto empty;
    if (!wait_reg(p->regs, PxTFD, TFD_BSY | TFD_DRQ, 0, 10000)) {
        port_comreset(p);
        if (!wait_reg(p->regs, PxTFD, TFD_BSY | TFD_DRQ, 0, 10000)) {
            printk("ahci: port %d: the drive stays busy; leaving it\n", no);
            goto empty;
        }
    }
    pwr(p, PxSERR, 0xFFFFFFFF);
    uint32_t sig = prd(p, PxSIG);
    if (sig != SIG_ATA && sig != SIG_ATAPI) {
        printk("ahci: port %d: signature %08x (not a disk or an optical drive)\n", no, sig);
        goto empty;
    }
    p->atapi = sig == SIG_ATAPI;
    if (p->atapi) pwr(p, PxCMD, prd(p, PxCMD) | CMD_ATAPI);
    pwr(p, PxIS, 0xFFFFFFFF);
    pwr(p, PxIE, IS_DHRS | IS_PSS | IS_ERRORS | (1u << 3) /* SDBS */ | (1u << 5) /* DPS */);
    pwr(p, PxCMD, prd(p, PxCMD) | CMD_ST);
    h->ports[no] = p;

    uint8_t fis[20];
    ata_fis(fis, p->atapi ? ATA_IDENTIFY_PACKET : ATA_IDENTIFY, 0, 0, false);
    if (run_command(p, fis, NULL, 512, false, 5000)) {
        printk("ahci: port %d: IDENTIFY failed\n", no);
        goto drop;
    }
    const uint16_t *id = (const uint16_t *)p->bounce;
    char model[48], serial[24];
    ata_string(model, sizeof model, id + 27, 20);
    ata_string(serial, sizeof serial, id + 10, 10);
    uint64_t sectors;
    if (p->atapi) {
        snprintf(p->bd.name, sizeof p->bd.name, "sr%d", ncds);
        sectors = cd_capacity(p) * (CD_BLOCK / SECTOR_SIZE);
        if (!sectors) {
            printk("ahci: port %d: %s 광학 드라이브, 디스크가 없습니다\n", no, model);
            goto drop;
        }
        ncds++;
        p->bd.readonly = true;
        p->bd.ops = &cd_ops;
    } else {
        if (!(id[49] & (1u << 9))) {
            printk("ahci: port %d: %s: LBA를 모르는 디스크라 쓰지 않습니다\n", no, model);
            goto drop;
        }
        /* logical sectors other than 512 bytes (word 106 bit 12) */
        if ((id[106] & 0xC000) == 0x4000 && (id[106] & (1u << 12))) {
            uint32_t words = id[117] | (uint32_t)id[118] << 16;
            if (words != 256) {
                printk("ahci: port %d: %s: %u바이트 섹터 디스크는 아직 모릅니다\n", no, model, words * 2);
                goto drop;
            }
        }
        p->lba48 = id[83] & (1u << 10);
        sectors = p->lba48 ? (uint64_t)id[100] | (uint64_t)id[101] << 16 | (uint64_t)id[102] << 32 |
                                 (uint64_t)id[103] << 48
                           : (uint64_t)id[60] | (uint64_t)id[61] << 16;
        p->can_flush = (id[83] & (1u << 12)) || (id[82] & (1u << 5)) || p->lba48;
        blk_sd_name(p->bd.name, sizeof p->bd.name);
        p->bd.ops = &disk_ops;
    }
    p->bd.nsectors = sectors;
    p->bd.priv = p;
    snprintf(p->bd.model, sizeof p->bd.model, "%s", model);
    p->bd.transport = "sata";
    uint32_t spd = (prd(p, PxSSTS) >> 4) & 0xF;
    printk("ahci: port %d: %s: %s%s%s, SATA %s\n", no, p->bd.name, model, serial[0] ? " #" : "", serial,
           spd == 1 ? "1.5 Gb/s" : spd == 2 ? "3 Gb/s" : spd == 3 ? "6 Gb/s" : "?");
    if (blk_register_disk(&p->bd)) goto drop;
    return;

drop:
    h->ports[no] = NULL;
    pwr(p, PxIE, 0);
    port_stop(p);
    free_port(p);
    return;
empty:
    port_stop(p);
    free_port(p);
}

static int ahci_probe(struct pci_dev *pci)
{
    uint32_t bar = pci->bar[5];
    if (!bar || (bar & 1)) return -ENODEV;
    paddr_t base = bar & ~(paddr_t)0xF;
    pci_enable(pci);
    struct hba *h = kzalloc(sizeof *h);
    if (!h) return -ENOMEM;
    h->pci = pci;
    h->regs = ioremap(base, 0x2000, PTE_CACHE_UC);
    if (!h->regs) {
        kfree(h);
        return -ENOMEM;
    }
    pci->priv = h;
    hwr(h, GHC, hrd(h, GHC) | GHC_AE);
    h->cap = hrd(h, CAP);

    /* The firmware may still own the controller (BIOS/OS handoff). */
    if (hrd(h, CAP2) & CAP2_BOH) {
        hwr(h, BOHC, hrd(h, BOHC) | BOHC_OOS);
        if (!wait_reg(h->regs, BOHC, BOHC_BOS, 0, 25) || (hrd(h, BOHC) & BOHC_BB))
            wait_reg(h->regs, BOHC, BOHC_BOS | BOHC_BB, 0, 2000);
    }

    hwr(h, GHC, hrd(h, GHC) & ~GHC_IE);
    uint32_t pi = hrd(h, PI);
    uint32_t vs = hrd(h, VS);
    int nports = (int)(h->cap & 0x1F) + 1;
    if (!pi) pi = nports >= 32 ? 0xFFFFFFFF : (1u << nports) - 1;
    h->irq = pci_request_irq(pci, ahci_irq, h) == 0;
    char ver[16];
    snprintf(ver, sizeof ver, (vs & 0xFF) ? "%u.%u.%u" : "%u.%u", vs >> 16, (vs >> 8) & 0xFF, vs & 0xFF);
    printk("ahci: %04x:%04x AHCI %s, 포트 %d개, irq %s\n", pci->vendor, pci->device, ver, nports,
           h->irq ? "있음" : "없음(100ms마다 살핌)");
    hwr(h, IS, 0xFFFFFFFF);
    hwr(h, GHC, hrd(h, GHC) | GHC_IE);
    for (int i = 0; i < 32; i++)
        if (pi & (1u << i)) port_init(h, i);
    return 0;
}

static struct pci_driver ahci_driver = {
    .name = "ahci",
    .by_class = true,
    .class_code = 0x01,
    .subclass = 0x06,
    .prog_if = 0x01,
    .probe = ahci_probe,
};

void ahci_init(void)
{
    pci_register_driver(&ahci_driver);
}
