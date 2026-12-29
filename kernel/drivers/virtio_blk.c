/*
 * virtio_blk.c: virtio disks (QEMU's -drive if=virtio), through the
 * legacy virtio-PCI interface, which every virtio-blk device offers.
 *
 * One request is in flight per disk at a time: a header, the data and a
 * status byte, three descriptors in a ring of the device's size.  Data
 * goes through a 64 KiB bounce buffer that is physically contiguous, so
 * callers may pass any kernel buffer (stacks are not in the direct map).
 * Completion comes by interrupt; the waiter also looks at the ring every
 * 100 ms, so a lost interrupt costs time, never a hang.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <kernel/block.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/timer.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

/* legacy virtio-PCI registers (I/O BAR 0) */
#define VP_HOST_FEATURES  0x00
#define VP_GUEST_FEATURES 0x04
#define VP_QUEUE_PFN      0x08
#define VP_QUEUE_NUM      0x0C
#define VP_QUEUE_SEL      0x0E
#define VP_QUEUE_NOTIFY   0x10
#define VP_STATUS         0x12
#define VP_ISR            0x13
#define VP_CONFIG         0x14      /* without MSI-X */

#define ST_ACK      1
#define ST_DRIVER   2
#define ST_DRIVER_OK 4
#define ST_FAILED   128

#define BLK_F_RO    5
#define BLK_F_FLUSH 9

#define T_IN    0
#define T_OUT   1
#define T_FLUSH 4

#define DESC_NEXT  1
#define DESC_WRITE 2

struct vdesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
} __attribute__((packed));

struct vused_elem {
    uint32_t id, len;
};

struct req_hdr {
    uint32_t type, ioprio;
    uint64_t sector;
} __attribute__((packed));

#define BOUNCE_ORDER 4
#define BOUNCE_SIZE (4096u << BOUNCE_ORDER)
#define MAX_SECTORS (BOUNCE_SIZE / SECTOR_SIZE)

struct vblk {
    struct blkdev bd;
    struct pci_dev *pci;
    uint16_t io;
    uint16_t qsize;
    struct vdesc *desc;
    volatile uint16_t *avail;       /* flags, idx, ring[qsize], used_event */
    volatile uint16_t *used;        /* flags, idx, then elems */
    volatile struct vused_elem *used_ring;
    uint16_t avail_idx, last_used;
    struct req_hdr *hdr;            /* in a DMA page, with the status byte after it */
    volatile uint8_t *status;
    uint8_t *bounce;
    bool can_flush;
    struct mutex lock;              /* one request at a time */
    struct wait_queue wq;
    volatile bool done;
    uint64_t lost_irqs;
};

static int ndisks;

static bool used_advanced(struct vblk *v)
{
    __sync_synchronize();
    return v->used[1] != v->last_used;
}

static bool vblk_irq(void *ctx)
{
    struct vblk *v = ctx;
    uint8_t isr = inb((uint16_t)(v->io + VP_ISR));     /* reading it clears the line */
    if (!(isr & 1)) return false;
    if (used_advanced(v)) {
        v->done = true;
        wake_up(&v->wq);
    }
    return true;
}

/* Run the request already in descriptors 0..n-1 and wait for it. */
static int submit(struct vblk *v, int ndesc)
{
    (void)ndesc;
    *v->status = 0xFF;
    v->done = false;
    uint16_t slot = v->avail_idx % v->qsize;
    v->avail[2 + slot] = 0;                 /* the chain starts at descriptor 0 */
    __sync_synchronize();
    v->avail_idx++;
    v->avail[1] = v->avail_idx;
    __sync_synchronize();
    outw((uint16_t)(v->io + VP_QUEUE_NOTIFY), 0);
    for (;;) {
        prepare_to_wait(&v->wq, TASK_UNINTERRUPTIBLE);
        if (v->done) break;
        if (used_advanced(v)) {
            v->lost_irqs++;
            break;
        }
        schedule_timeout(ms_to_ticks(100));
    }
    finish_wait(&v->wq);
    v->last_used = v->used[1];
    __sync_synchronize();
    uint8_t st = *v->status;
    return st == 0 ? 0 : st == 2 ? -EOPNOTSUPP : -EIO;
}

static int vblk_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write)
{
    struct vblk *v = bd->priv;
    mutex_lock(&v->lock);
    int r = 0;
    while (count) {
        uint32_t n = count < MAX_SECTORS ? count : MAX_SECTORS;
        uint32_t bytes = n * SECTOR_SIZE;
        if (write) memcpy(v->bounce, buf, bytes);
        v->hdr->type = write ? T_OUT : T_IN;
        v->hdr->ioprio = 0;
        v->hdr->sector = sector;
        v->desc[0] = (struct vdesc){ virt_to_phys(v->hdr), sizeof *v->hdr, DESC_NEXT, 1 };
        v->desc[1] = (struct vdesc){ virt_to_phys(v->bounce), bytes,
                                     (uint16_t)(DESC_NEXT | (write ? 0 : DESC_WRITE)), 2 };
        v->desc[2] = (struct vdesc){ virt_to_phys((const void *)v->status), 1, DESC_WRITE, 0 };
        if ((r = submit(v, 3))) {
            printk("%s: %s of sector %lu failed (%d)\n", bd->name, write ? "write" : "read",
                   (unsigned long)sector, r);
            break;
        }
        if (!write) memcpy(buf, v->bounce, bytes);
        buf = (uint8_t *)buf + bytes;
        sector += n;
        count -= n;
    }
    mutex_unlock(&v->lock);
    return r;
}

static int vblk_flush(struct blkdev *bd)
{
    struct vblk *v = bd->priv;
    if (!v->can_flush) return 0;
    mutex_lock(&v->lock);
    v->hdr->type = T_FLUSH;
    v->hdr->ioprio = 0;
    v->hdr->sector = 0;
    v->desc[0] = (struct vdesc){ virt_to_phys(v->hdr), sizeof *v->hdr, DESC_NEXT, 1 };
    v->desc[1] = (struct vdesc){ virt_to_phys((const void *)v->status), 1, DESC_WRITE, 0 };
    int r = submit(v, 2);
    mutex_unlock(&v->lock);
    return r;
}

static const struct blkdev_ops vblk_ops = { .rw = vblk_rw, .flush = vblk_flush };

static uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) & ~(a - 1); }

static int vblk_probe(struct pci_dev *pci)
{
    uint16_t io = pci_bar_io(pci, 0);
    if (!io) return -ENODEV;
    pci_enable(pci);
    struct vblk *v = kzalloc(sizeof *v);
    if (!v) return -ENOMEM;
    v->pci = pci;
    v->io = io;
    mutex_init(&v->lock);
    wait_queue_init(&v->wq);

    outb((uint16_t)(io + VP_STATUS), 0);                    /* reset */
    outb((uint16_t)(io + VP_STATUS), ST_ACK);
    outb((uint16_t)(io + VP_STATUS), ST_ACK | ST_DRIVER);
    uint32_t feat = inl((uint16_t)(io + VP_HOST_FEATURES));
    uint32_t want = feat & ((1u << BLK_F_RO) | (1u << BLK_F_FLUSH));
    outl((uint16_t)(io + VP_GUEST_FEATURES), want);
    v->can_flush = want & (1u << BLK_F_FLUSH);

    outw((uint16_t)(io + VP_QUEUE_SEL), 0);
    uint16_t qsize = inw((uint16_t)(io + VP_QUEUE_NUM));
    if (qsize < 3) goto fail;
    v->qsize = qsize;
    uint64_t avail_off = 16ull * qsize;
    uint64_t used_off = align_up(avail_off + 6 + 2ull * qsize, 4096);
    uint64_t total = used_off + align_up(6 + 8ull * qsize, 4096);
    unsigned order = 0;
    while ((4096ull << order) < total) order++;
    struct page *ring = alloc_pages(order, GFP_ZERO | GFP_DMA32);
    struct page *dma = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    struct page *bounce = alloc_pages(BOUNCE_ORDER, GFP_DMA32);
    if (!ring || !dma || !bounce) goto fail;
    uint8_t *base = page_address(ring);
    v->desc = (struct vdesc *)base;
    v->avail = (volatile uint16_t *)(base + avail_off);
    v->used = (volatile uint16_t *)(base + used_off);
    v->used_ring = (volatile struct vused_elem *)(base + used_off + 4);
    v->hdr = page_address(dma);
    v->status = (volatile uint8_t *)page_address(dma) + 64;
    v->bounce = page_address(bounce);
    outl((uint16_t)(io + VP_QUEUE_PFN), (uint32_t)(page_to_phys(ring) >> 12));

    uint64_t cap = inl((uint16_t)(io + VP_CONFIG)) | (uint64_t)inl((uint16_t)(io + VP_CONFIG + 4)) << 32;
    snprintf(v->bd.name, sizeof v->bd.name, "vd%c", 'a' + ndisks);
    v->bd.nsectors = cap;
    v->bd.readonly = feat & (1u << BLK_F_RO);
    v->bd.ops = &vblk_ops;
    v->bd.transport = "virtio";
    snprintf(v->bd.model, sizeof v->bd.model, "Virtio Block Device");
    v->bd.priv = v;
    pci->priv = v;

    if (pci_request_irq(pci, vblk_irq, v) < 0)
        printk("%s: no interrupt line; polling every 100 ms\n", v->bd.name);
    outb((uint16_t)(io + VP_STATUS), ST_ACK | ST_DRIVER | ST_DRIVER_OK);
    ndisks++;
    return blk_register_disk(&v->bd);

fail:
    outb((uint16_t)(io + VP_STATUS), ST_FAILED);
    kfree(v);
    return -ENODEV;
}

static struct pci_driver vblk_driver = {
    .name = "virtio-blk",
    .vendor = 0x1AF4,
    .device = 0x1001,               /* the transitional (legacy-capable) block device */
    .probe = vblk_probe,
};

void virtio_blk_init(void)
{
    pci_register_driver(&vblk_driver);
}
