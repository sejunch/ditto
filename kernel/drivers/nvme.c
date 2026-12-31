/*
 * nvme.c: NVMe SSDs.
 *
 * Most PCs sold since about 2018 boot from an M.2 NVMe SSD, which is not
 * a SATA disk: it sits straight on PCI Express and speaks NVMe, a protocol
 * of command and completion queues in memory.  Each namespace of each
 * controller becomes a disk named the way Linux names them, /dev/nvme0n1,
 * with partitions /dev/nvme0n1p1 and so on.
 *
 * The controller is found by its PCI class (01:08:02), whatever its
 * vendor.  The driver resets it, gives it an admin queue pair, asks who
 * it is (IDENTIFY), and makes one I/O queue pair.  Like the AHCI driver
 * it runs one command at a time per controller, through a 64 KiB bounce
 * buffer that is physically contiguous: the PRP list that describes it
 * is written once and never changes.  Namespaces with 4096-byte blocks
 * work too: reads cut whole blocks into the 512-byte sectors the block
 * layer uses, and a write that covers part of a block reads it first.
 *
 * Interrupts come by MSI-X when the controller has it (every real NVMe
 * SSD does): one message for both queues, which only wakes the waiter.
 * Otherwise by the legacy INTx pin, which stays asserted while
 * completions are unread, so the handler masks the controller's
 * interrupt (INTMS), wakes the waiter, and the waiter unmasks it (INTMC)
 * once it has taken the completion (MSI-X forbids touching those).  The
 * waiter also looks every 10 ms, so a lost interrupt costs time and never
 * a hang; a command that takes more than 30 s fails with EIO.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <kernel/block.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/power.h>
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
#define REG_CAP   0x00
#define REG_VS    0x08
#define REG_INTMS 0x0C
#define REG_INTMC 0x10
#define REG_CC    0x14
#define REG_CSTS  0x1C
#define REG_AQA   0x24
#define REG_ASQ   0x28
#define REG_ACQ   0x30
#define REG_DB    0x1000

#define CC_EN      (1u << 0)
#define CC_IOSQES  (6u << 16)       /* 64-byte submission entries */
#define CC_IOCQES  (4u << 20)       /* 16-byte completion entries */
#define CC_SHN_MASK (3u << 14)
#define CC_SHN_NORMAL (1u << 14)
#define CSTS_RDY   (1u << 0)
#define CSTS_CFS   (1u << 1)
#define CSTS_SHST_MASK (3u << 2)
#define CSTS_SHST_DONE (2u << 2)

/* admin commands */
#define ADM_CREATE_SQ 0x01
#define ADM_CREATE_CQ 0x05
#define ADM_IDENTIFY  0x06
/* I/O commands */
#define IO_FLUSH 0x00
#define IO_WRITE 0x01
#define IO_READ  0x02

#define QDEPTH 64                   /* entries in every queue */
#define BOUNCE_ORDER 4
#define BOUNCE_SIZE (4096u << BOUNCE_ORDER)
#define MAX_NS 8
#define TIMEOUT_MS 30000

struct sqe {
    uint8_t opcode, flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t reserved;
    uint64_t mptr;
    uint64_t prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
} __attribute__((packed));

struct cqe {
    uint32_t dw0, dw1;
    uint16_t sqhd, sqid;
    uint16_t cid;
    uint16_t status;                /* bit 0: phase; 1-15: status */
} __attribute__((packed));

struct queue {
    struct sqe *sq;
    volatile struct cqe *cq;
    paddr_t sq_pa, cq_pa;
    uint16_t sq_tail, cq_head;
    uint8_t phase;
    int qid;
};

struct ctrl;

struct ns {
    struct blkdev bd;
    struct ctrl *c;
    uint32_t nsid;
    uint32_t lba_size;              /* 512 or 4096 */
    uint32_t shift;                 /* log2(lba_size / 512) */
};

struct ctrl {
    struct pci_dev *pci;
    volatile uint8_t *regs;
    int no;
    uint32_t dstrd;                 /* doorbell stride, bytes */
    uint32_t max_bytes;             /* per command: MDTS and the bounce buffer */
    bool irq, vwc;
    bool msix;                      /* interrupts by MSI-X, not INTx */
    struct queue admin, io;
    uint8_t *bounce;                /* BOUNCE_SIZE, physically contiguous */
    paddr_t bounce_pa;
    uint64_t *prp_list;             /* one page: the bounce buffer's pages 1.. */
    paddr_t prp_list_pa;
    struct mutex lock;
    struct wait_queue wq;
    uint16_t next_cid;
    uint64_t errors, timeouts;
    int nns;
    struct ns *ns[MAX_NS];
    char model[41], serial[21], firmware[9];
};

static int nctrls;
static struct ctrl *ctrls[8];
static void nvme_shutdown(void);

static inline uint32_t rd32(struct ctrl *c, uint32_t r) { return *(volatile uint32_t *)(c->regs + r); }
static inline void wr32(struct ctrl *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)(c->regs + r) = v; }
static inline uint64_t rd64(struct ctrl *c, uint32_t r)
{
    return (uint64_t)rd32(c, r) | (uint64_t)rd32(c, r + 4) << 32;
}
static inline void wr64(struct ctrl *c, uint32_t r, uint64_t v)
{
    wr32(c, r, (uint32_t)v);
    wr32(c, r + 4, (uint32_t)(v >> 32));
}

static void ring_sq(struct ctrl *c, struct queue *q)
{
    wr32(c, REG_DB + (uint32_t)(2 * q->qid) * c->dstrd, q->sq_tail);
}

static void ring_cq(struct ctrl *c, struct queue *q)
{
    wr32(c, REG_DB + (uint32_t)(2 * q->qid + 1) * c->dstrd, q->cq_head);
}

/* Wait until (CSTS & mask) == want, for at most ms milliseconds. */
static bool wait_csts(struct ctrl *c, uint32_t mask, uint32_t want, uint64_t ms)
{
    uint64_t end = clock_monotonic_ns() + ms * 1000000;
    for (;;) {
        uint32_t s = rd32(c, REG_CSTS);
        if (s != 0xFFFFFFFF && (s & mask) == want) return true;
        if (clock_monotonic_ns() > end) return false;
        msleep(1);
    }
}

static bool queue_alloc(struct queue *q, int qid)
{
    struct page *s = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    struct page *cp = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!s || !cp) {
        if (s) free_pages(s, 0);
        if (cp) free_pages(cp, 0);
        return false;
    }
    q->sq = page_address(s);
    q->sq_pa = page_to_phys(s);
    q->cq = page_address(cp);
    q->cq_pa = page_to_phys(cp);
    q->sq_tail = q->cq_head = 0;
    q->phase = 1;
    q->qid = qid;
    return true;
}

static void queue_free(struct queue *q)
{
    if (q->sq) free_pages(phys_to_page(q->sq_pa), 0);
    if (q->cq) free_pages(phys_to_page(q->cq_pa), 0);
    q->sq = NULL;
    q->cq = NULL;
}

static bool nvme_irq(void *ctx)
{
    struct ctrl *c = ctx;
    /* ours if a completion waits on either queue */
    bool mine = false;
    if (c->admin.cq && (c->admin.cq[c->admin.cq_head].status & 1) == c->admin.phase) mine = true;
    if (c->io.cq && (c->io.cq[c->io.cq_head].status & 1) == c->io.phase) mine = true;
    if (!mine) return false;
    wr32(c, REG_INTMS, 1);          /* until the waiter has read it */
    wake_up(&c->wq);
    return true;
}

/* MSI-X: the vector is the controller's alone, and nothing to mask. */
static void nvme_msix(void *ctx)
{
    struct ctrl *c = ctx;
    wake_up(&c->wq);
}

/*
 * Put one command on q and wait for its completion.  The caller holds
 * c->lock (or is the probe, before the disk exists).  Returns 0, or -EIO
 * with the controller's status in *status when it is not NULL.
 */
static int submit(struct ctrl *c, struct queue *q, struct sqe *cmd, uint32_t *result)
{
    cmd->cid = c->next_cid++;
    q->sq[q->sq_tail] = *cmd;
    q->sq_tail = (uint16_t)((q->sq_tail + 1) % QDEPTH);
    ring_sq(c, q);

    uint64_t end = clock_monotonic_ns() + (uint64_t)TIMEOUT_MS * 1000000;
    int r = -ETIMEDOUT;
    uint16_t st = 0;
    for (;;) {
        prepare_to_wait(&c->wq, TASK_UNINTERRUPTIBLE);
        volatile struct cqe *e = &q->cq[q->cq_head];
        if ((e->status & 1) == q->phase) {
            uint16_t cid = e->cid;
            st = e->status >> 1;
            uint32_t dw0 = e->dw0;
            q->cq_head = (uint16_t)((q->cq_head + 1) % QDEPTH);
            if (q->cq_head == 0) q->phase ^= 1;
            ring_cq(c, q);
            if (cid != cmd->cid) continue;          /* a stale completion: skip it */
            if (result) *result = dw0;
            r = st ? -EIO : 0;
            break;
        }
        if (clock_monotonic_ns() > end) break;
        if (c->irq && !c->msix) wr32(c, REG_INTMC, 1);
        schedule_timeout(ms_to_ticks(10) ? ms_to_ticks(10) : 1);
    }
    finish_wait(&c->wq);
    if (c->irq && !c->msix) wr32(c, REG_INTMC, 1);
    if (r) {
        if (r == -ETIMEDOUT) c->timeouts++;
        else c->errors++;
        printk("nvme%d: command %02x on queue %d %s (status %#x, csts %#x)\n", c->no, cmd->opcode, q->qid,
               r == -ETIMEDOUT ? "timed out" : "failed", st, rd32(c, REG_CSTS));
        return -EIO;
    }
    return 0;
}

/* Point a command at the first bytes of the bounce buffer. */
static void set_prps(struct ctrl *c, struct sqe *cmd, uint32_t bytes)
{
    cmd->prp1 = c->bounce_pa;
    if (bytes <= 4096) cmd->prp2 = 0;
    else if (bytes <= 8192) cmd->prp2 = c->bounce_pa + 4096;
    else cmd->prp2 = c->prp_list_pa;
}

static int identify(struct ctrl *c, uint32_t cns, uint32_t nsid)
{
    struct sqe cmd = { .opcode = ADM_IDENTIFY, .nsid = nsid, .cdw10 = cns };
    set_prps(c, &cmd, 4096);
    return submit(c, &c->admin, &cmd, NULL);
}

/* ---- the block device ---- */

/* Whole blocks between the bounce buffer and the namespace. */
static int ns_blocks(struct ns *n, uint64_t lba, uint32_t blocks, bool write)
{
    struct ctrl *c = n->c;
    struct sqe cmd = {
        .opcode = write ? IO_WRITE : IO_READ,
        .nsid = n->nsid,
        .cdw10 = (uint32_t)lba,
        .cdw11 = (uint32_t)(lba >> 32),
        .cdw12 = blocks - 1,
    };
    set_prps(c, &cmd, blocks * n->lba_size);
    return submit(c, &c->io, &cmd, NULL);
}

static int ns_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write)
{
    struct ns *n = bd->priv;
    struct ctrl *c = n->c;
    uint32_t per = 1u << n->shift;              /* sectors per block */
    mutex_lock(&c->lock);
    int r = 0;
    while (count) {
        uint32_t skip = (uint32_t)(sector & (per - 1));   /* sectors into the first block */
        uint32_t room = c->max_bytes / SECTOR_SIZE - skip;
        uint32_t n_sect = count < room ? count : room;
        uint32_t blocks = (skip + n_sect + per - 1) >> n->shift;
        uint64_t lba = sector >> n->shift;
        uint32_t bytes = n_sect * SECTOR_SIZE;
        if (write) {
            /* a block only partly written is read first */
            if (skip || ((skip + n_sect) & (per - 1))) {
                if ((r = ns_blocks(n, lba, blocks, false))) break;
            }
            memcpy(c->bounce + skip * SECTOR_SIZE, buf, bytes);
            if ((r = ns_blocks(n, lba, blocks, true))) break;
        } else {
            if ((r = ns_blocks(n, lba, blocks, false))) break;
            memcpy(buf, c->bounce + skip * SECTOR_SIZE, bytes);
        }
        buf = (uint8_t *)buf + bytes;
        sector += n_sect;
        count -= n_sect;
    }
    mutex_unlock(&c->lock);
    return r;
}

static int ns_flush(struct blkdev *bd)
{
    struct ns *n = bd->priv;
    struct ctrl *c = n->c;
    if (!c->vwc) return 0;          /* no volatile write cache: nothing to flush */
    mutex_lock(&c->lock);
    struct sqe cmd = { .opcode = IO_FLUSH, .nsid = n->nsid };
    int r = submit(c, &c->io, &cmd, NULL);
    mutex_unlock(&c->lock);
    return r;
}

static const struct blkdev_ops ns_ops = { .rw = ns_rw, .flush = ns_flush };

/* ---- bringing a controller up ---- */

/* IDENTIFY strings are ASCII padded with spaces. */
static void id_string(char *out, const uint8_t *p, int len)
{
    int k = 0;
    for (int i = 0; i < len; i++) out[k++] = (char)p[i];
    out[k] = 0;
    while (k && out[k - 1] == ' ') out[--k] = 0;
    char *s = out;
    while (*s == ' ') s++;
    memmove(out, s, strlen(s) + 1);
}

static void add_namespace(struct ctrl *c, uint32_t nsid)
{
    if (c->nns >= MAX_NS) return;
    if (identify(c, 0, nsid)) return;
    const uint8_t *id = c->bounce;
    uint64_t nsze;
    memcpy(&nsze, id, 8);
    if (!nsze) return;                          /* inactive */
    uint8_t flbas = id[26] & 0xF;
    uint32_t lbaf;
    memcpy(&lbaf, id + 128 + 4 * flbas, 4);
    uint32_t lbads = (lbaf >> 16) & 0xFF;
    uint16_t ms = (uint16_t)lbaf;
    if (lbads < 9 || lbads > 12 || ms) {
        printk("nvme%d: namespace %u: %u-byte blocks%s are not supported yet\n", c->no, nsid, 1u << lbads,
               ms ? " with metadata" : "");
        return;
    }
    struct ns *n = kzalloc(sizeof *n);
    if (!n) return;
    n->c = c;
    n->nsid = nsid;
    n->lba_size = 1u << lbads;
    n->shift = lbads - 9;
    n->bd.nsectors = nsze << n->shift;
    n->bd.ops = &ns_ops;
    n->bd.priv = n;
    snprintf(n->bd.name, sizeof n->bd.name, "nvme%dn%u", c->no, nsid);
    snprintf(n->bd.model, sizeof n->bd.model, "%s", c->model);
    n->bd.transport = "nvme";
    n->bd.block_size = n->lba_size;
    uint64_t mib = (n->bd.nsectors * SECTOR_SIZE) >> 20;
    printk("nvme%d: %s: %lu MiB, %u바이트 블록\n", c->no, n->bd.name, (unsigned long)mib, n->lba_size);
    if (blk_register_disk(&n->bd)) {
        kfree(n);
        return;
    }
    c->ns[c->nns++] = n;
}

static void ctrl_free(struct ctrl *c)
{
    queue_free(&c->admin);
    queue_free(&c->io);
    if (c->bounce) free_pages(phys_to_page(c->bounce_pa), BOUNCE_ORDER);
    if (c->prp_list) free_pages(phys_to_page(c->prp_list_pa), 0);
    kfree(c);
}

static int nvme_probe(struct pci_dev *pci)
{
    uint32_t bar0 = pci->bar[0];
    if (!bar0 || (bar0 & 1)) return -ENODEV;
    paddr_t base = bar0 & ~(paddr_t)0xF;
    if (((bar0 >> 1) & 3) == 2) base |= (paddr_t)pci->bar[1] << 32;
    pci_enable(pci);
    struct ctrl *c = kzalloc(sizeof *c);
    if (!c) return -ENOMEM;
    c->pci = pci;
    c->no = nctrls;
    mutex_init(&c->lock);
    wait_queue_init(&c->wq);
    c->regs = ioremap(base, 0x2000, PTE_CACHE_UC);
    struct page *bb = alloc_pages(BOUNCE_ORDER, GFP_DMA32);
    struct page *pl = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!c->regs || !bb || !pl || !queue_alloc(&c->admin, 0)) {
        if (bb) free_pages(bb, BOUNCE_ORDER);
        if (pl) free_pages(pl, 0);
        queue_free(&c->admin);
        kfree(c);
        return -ENOMEM;
    }
    c->bounce = page_address(bb);
    c->bounce_pa = page_to_phys(bb);
    c->prp_list = page_address(pl);
    c->prp_list_pa = page_to_phys(pl);
    /* the PRP list: every page of the bounce buffer after the first */
    for (uint32_t i = 1; i < BOUNCE_SIZE / 4096; i++) c->prp_list[i - 1] = c->bounce_pa + 4096ull * i;

    uint64_t cap = rd64(c, REG_CAP);
    uint32_t vs = rd32(c, REG_VS);
    if (cap == ~0ull) {
        printk("nvme: %04x:%04x answers nothing\n", pci->vendor, pci->device);
        ctrl_free(c);
        return -ENODEV;
    }
    uint32_t mqes = (uint32_t)(cap & 0xFFFF) + 1;
    uint64_t to_ms = ((cap >> 24) & 0xFF) * 500;
    if (!to_ms) to_ms = 500;
    c->dstrd = 4u << ((cap >> 32) & 0xF);
    uint32_t mpsmin = (uint32_t)(cap >> 48) & 0xF;
    if (mpsmin != 0 || !((cap >> 37) & 1) || mqes < QDEPTH) {
        printk("nvme: %04x:%04x: needs %s; leaving it\n", pci->vendor, pci->device,
               mpsmin ? "pages larger than 4 KiB" : mqes < QDEPTH ? "shorter queues" : "a command set we lack");
        ctrl_free(c);
        return -ENODEV;
    }

    /* reset: disable, then set up the admin queues and enable */
    if (rd32(c, REG_CC) & CC_EN) {
        wr32(c, REG_CC, rd32(c, REG_CC) & ~CC_EN);
    }
    if (!wait_csts(c, CSTS_RDY, 0, to_ms)) {
        printk("nvme: %04x:%04x does not stop; leaving it\n", pci->vendor, pci->device);
        ctrl_free(c);
        return -ENODEV;
    }
    wr32(c, REG_AQA, (QDEPTH - 1) << 16 | (QDEPTH - 1));
    wr64(c, REG_ASQ, c->admin.sq_pa);
    wr64(c, REG_ACQ, c->admin.cq_pa);
    wr32(c, REG_INTMS, 0xFFFFFFFF);
    wr32(c, REG_CC, CC_EN | CC_IOSQES | CC_IOCQES);
    if (!wait_csts(c, CSTS_RDY | CSTS_CFS, CSTS_RDY, to_ms)) {
        printk("nvme: %04x:%04x does not start (csts %#x); leaving it\n", pci->vendor, pci->device,
               rd32(c, REG_CSTS));
        ctrl_free(c);
        return -ENODEV;
    }
    pci->priv = c;
    if (pci_intr_alloc(pci, 1, 1, PCI_INTR_MSIX) == 1 &&
        pci_intr_set_handler(pci, 0, nvme_msix, c, "nvme") == 0) {
        c->irq = c->msix = true;
    } else {
        c->irq = pci_request_irq(pci, nvme_irq, c) == 0;
        wr32(c, REG_INTMC, 1);
    }

    /* who is it? */
    if (identify(c, 1, 0)) {
        printk("nvme: %04x:%04x: IDENTIFY failed; leaving it\n", pci->vendor, pci->device);
        goto fail;
    }
    const uint8_t *id = c->bounce;
    id_string(c->serial, id + 4, 20);
    id_string(c->model, id + 24, 40);
    id_string(c->firmware, id + 64, 8);
    uint8_t mdts = id[77];
    uint32_t nn;
    memcpy(&nn, id + 516, 4);
    c->vwc = id[525] & 1;
    c->max_bytes = BOUNCE_SIZE;
    if (mdts && mdts < 5 && (4096u << mdts) < c->max_bytes) c->max_bytes = 4096u << mdts;

    /* one I/O queue pair */
    if (!queue_alloc(&c->io, 1)) goto fail;
    struct sqe cq = { .opcode = ADM_CREATE_CQ, .prp1 = c->io.cq_pa,
                      .cdw10 = (QDEPTH - 1) << 16 | 1, .cdw11 = 1u << 1 | 1 };   /* IEN, contiguous */
    struct sqe sq = { .opcode = ADM_CREATE_SQ, .prp1 = c->io.sq_pa,
                      .cdw10 = (QDEPTH - 1) << 16 | 1, .cdw11 = 1u << 16 | 1 };  /* CQ 1, contiguous */
    if (submit(c, &c->admin, &cq, NULL) || submit(c, &c->admin, &sq, NULL)) {
        printk("nvme: %04x:%04x: no I/O queue; leaving it\n", pci->vendor, pci->device);
        goto fail;
    }

    char ver[16];
    snprintf(ver, sizeof ver, "%u.%u", vs >> 16, (vs >> 8) & 0xFF);
    printk("nvme%d: %04x:%04x NVMe %s, %s #%s (펌웨어 %s), 쓰기 캐시 %s, irq %s\n", c->no,
           pci->vendor, pci->device, ver, c->model, c->serial, c->firmware, c->vwc ? "있음" : "없음",
           c->msix ? "있음(MSI-X)" : c->irq ? "있음(INTx)" : "없음(10ms마다 살핌)");
    if (nctrls < 8) ctrls[nctrls] = c;
    if (nctrls == 0) power_on_shutdown(nvme_shutdown);
    nctrls++;

    /* namespaces: the active list when the controller has one (NVMe 1.1) */
    uint32_t list[MAX_NS];
    int nlist = 0;
    if (vs >= 0x10100 && identify(c, 2, 0) == 0) {
        const uint32_t *l = (const uint32_t *)c->bounce;
        for (int i = 0; i < 1024 && l[i] && nlist < MAX_NS; i++) list[nlist++] = l[i];
    } else {
        for (uint32_t i = 1; i <= nn && nlist < MAX_NS; i++) list[nlist++] = i;
    }
    for (int i = 0; i < nlist; i++) add_namespace(c, list[i]);
    if (!c->nns) printk("nvme%d: 쓸 수 있는 이름공간이 없습니다\n", c->no);
    return 0;

fail:
    if (c->msix) {
        pci_intr_set_handler(pci, 0, NULL, NULL, NULL);
        pci_intr_free(pci);
        c->msix = c->irq = false;
    } else {
        wr32(c, REG_INTMS, 0xFFFFFFFF);
    }
    wr32(c, REG_CC, rd32(c, REG_CC) & ~CC_EN);
    /* the IRQ handler stays registered with c: keep c, drop its memory */
    queue_free(&c->io);
    return -EIO;
}

/* Before the power goes: a normal shutdown, so the SSD writes out its
 * cache and its own tables instead of recovering them at the next boot. */
static void nvme_shutdown(void)
{
    for (int i = 0; i < nctrls && i < 8; i++) {
        struct ctrl *c = ctrls[i];
        mutex_lock(&c->lock);
        wr32(c, REG_CC, (rd32(c, REG_CC) & ~CC_SHN_MASK) | CC_SHN_NORMAL);
        if (!wait_csts(c, CSTS_SHST_MASK, CSTS_SHST_DONE, 5000))
            printk("nvme%d: shutdown did not finish in 5 s\n", c->no);
        else
            printk("nvme%d: 정상 종료했습니다\n", c->no);
        mutex_unlock(&c->lock);     /* the power goes next; nothing else runs */
    }
}

static struct pci_driver nvme_driver = {
    .name = "nvme",
    .by_class = true,
    .class_code = 0x01,
    .subclass = 0x08,
    .prog_if = 0x02,
    .probe = nvme_probe,
};

void nvme_init(void)
{
    pci_register_driver(&nvme_driver);
}
