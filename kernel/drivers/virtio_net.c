/*
 * virtio_net.c: virtio network cards (QEMU's -device virtio-net-pci),
 * through the legacy virtio-PCI interface.
 *
 * Queue 0 receives, queue 1 sends.  Every buffer is one packet buffer
 * (struct netbuf) in one descriptor: the 10-byte virtio-net header, then
 * the Ethernet frame.  No offloads are asked for, so the header is all
 * zeros going out and is skipped coming in.
 *
 * The interrupt only wakes the card's own thread, which takes the
 * received frames, hands them to the stack and puts fresh buffers back;
 * it also looks every 100 ms, so a lost interrupt costs time, never the
 * link.  Sent buffers are reclaimed when the next frame goes out.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/net.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/timer.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

#define VP_HOST_FEATURES  0x00
#define VP_GUEST_FEATURES 0x04
#define VP_QUEUE_PFN      0x08
#define VP_QUEUE_NUM      0x0C
#define VP_QUEUE_SEL      0x0E
#define VP_QUEUE_NOTIFY   0x10
#define VP_STATUS         0x12
#define VP_ISR            0x13
#define VP_CONFIG         0x14

#define ST_ACK       1
#define ST_DRIVER    2
#define ST_DRIVER_OK 4
#define ST_FAILED    128

#define NET_F_MAC    5
#define NET_F_STATUS 16

#define DESC_WRITE 2

#define VNET_HDR 10
#define RX_BUF   (VNET_HDR + 1514)

struct vdesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
} __attribute__((packed));

struct vused_elem {
    uint32_t id, len;
};

struct vq {
    uint16_t size;
    struct vdesc *desc;
    volatile uint16_t *avail;
    volatile uint16_t *used;
    volatile struct vused_elem *used_ring;
    uint16_t avail_idx, last_used;
    struct netbuf **bufs;           /* what each descriptor holds */
    uint16_t *free_list;            /* free descriptor numbers (send queue) */
    uint16_t nfree;
};

struct vnet {
    struct netif dev;
    struct pci_dev *pci;
    uint16_t io;
    struct vq rx, tx;
    struct wait_queue wq;
    volatile bool kicked;
    uint64_t lost_irqs;
};

static int ncards;

static uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) & ~(a - 1); }

static int vq_setup(struct vnet *v, uint16_t index, struct vq *q)
{
    outw((uint16_t)(v->io + VP_QUEUE_SEL), index);
    uint16_t size = inw((uint16_t)(v->io + VP_QUEUE_NUM));
    if (size < 2) return -ENODEV;
    q->size = size;
    uint64_t avail_off = 16ull * size;
    uint64_t used_off = align_up(avail_off + 6 + 2ull * size, 4096);
    uint64_t total = used_off + align_up(6 + 8ull * size, 4096);
    unsigned order = 0;
    while ((4096ull << order) < total) order++;
    struct page *ring = alloc_pages(order, GFP_ZERO | GFP_DMA32);
    q->bufs = kzalloc(size * sizeof *q->bufs);
    q->free_list = kmalloc(size * sizeof *q->free_list);
    if (!ring || !q->bufs || !q->free_list) return -ENOMEM;
    uint8_t *base = page_address(ring);
    q->desc = (struct vdesc *)base;
    q->avail = (volatile uint16_t *)(base + avail_off);
    q->used = (volatile uint16_t *)(base + used_off);
    q->used_ring = (volatile struct vused_elem *)(base + used_off + 4);
    for (uint16_t i = 0; i < size; i++) q->free_list[i] = (uint16_t)(size - 1 - i);
    q->nfree = size;
    outl((uint16_t)(v->io + VP_QUEUE_PFN), (uint32_t)(page_to_phys(ring) >> 12));
    return 0;
}

/* Offer descriptor d to the device. */
static void vq_offer(struct vq *q, uint16_t d)
{
    q->avail[2 + q->avail_idx % q->size] = d;
    __sync_synchronize();
    q->avail_idx++;
    q->avail[1] = q->avail_idx;
    __sync_synchronize();
}

static bool vq_has_used(struct vq *q)
{
    __sync_synchronize();
    return q->used[1] != q->last_used;
}

/* ---- receiving ---- */

static bool rx_fill_one(struct vnet *v)
{
    struct vq *q = &v->rx;
    if (!q->nfree) return false;
    struct netbuf *nb = nb_alloc(0);
    if (!nb) return false;
    uint16_t d = q->free_list[--q->nfree];
    q->bufs[d] = nb;
    q->desc[d] = (struct vdesc){ virt_to_phys(nb->data), RX_BUF, DESC_WRITE, 0 };
    vq_offer(q, d);
    return true;
}

static void rx_harvest(struct vnet *v)
{
    struct vq *q = &v->rx;
    bool refilled = false;
    while (vq_has_used(q)) {
        volatile struct vused_elem *e = &q->used_ring[q->last_used % q->size];
        uint16_t d = (uint16_t)e->id;
        uint32_t len = e->len;
        q->last_used++;
        struct netbuf *nb = q->bufs[d];
        q->bufs[d] = NULL;
        q->free_list[q->nfree++] = d;
        if (!nb) continue;
        if (len <= VNET_HDR + 14 || len > RX_BUF) {
            v->dev.stats.rx_errors++;
            nb_free(nb);
        } else {
            nb_put(nb, len);
            nb_pull(nb, VNET_HDR);
            v->dev.stats.rx_packets++;
            v->dev.stats.rx_bytes += nb->len;
            net_rx(&v->dev, nb);
        }
        refilled |= rx_fill_one(v);
    }
    /* Top up anything an allocation failure left empty. */
    while (rx_fill_one(v)) refilled = true;
    if (refilled) outw((uint16_t)(v->io + VP_QUEUE_NOTIFY), 0);
}

static void vnet_thread(void *arg)
{
    struct vnet *v = arg;
    for (;;) {
        prepare_to_wait(&v->wq, TASK_UNINTERRUPTIBLE);
        if (!v->kicked && !vq_has_used(&v->rx)) schedule_timeout(ms_to_ticks(100));
        finish_wait(&v->wq);
        if (!v->kicked && vq_has_used(&v->rx)) v->lost_irqs++;
        v->kicked = false;
        rx_harvest(v);
    }
}

static bool vnet_irq(void *ctx)
{
    struct vnet *v = ctx;
    uint8_t isr = inb((uint16_t)(v->io + VP_ISR));
    if (!isr) return false;
    v->kicked = true;
    wake_up(&v->wq);
    return true;
}

/* ---- sending (called with net_lock held) ---- */

static void tx_reclaim(struct vnet *v)
{
    struct vq *q = &v->tx;
    while (vq_has_used(q)) {
        uint16_t d = (uint16_t)q->used_ring[q->last_used % q->size].id;
        q->last_used++;
        if (q->bufs[d]) nb_free(q->bufs[d]);
        q->bufs[d] = NULL;
        q->free_list[q->nfree++] = d;
    }
}

static int vnet_xmit(struct netif *dev, struct netbuf *nb)
{
    struct vnet *v = dev->priv;
    struct vq *q = &v->tx;
    tx_reclaim(v);
    if (!q->nfree || (uint32_t)(nb->data - nb->buf) < VNET_HDR) {
        nb_free(nb);
        return -ENOBUFS;
    }
    memset(nb_push(nb, VNET_HDR), 0, VNET_HDR);
    uint16_t d = q->free_list[--q->nfree];
    q->bufs[d] = nb;
    q->desc[d] = (struct vdesc){ virt_to_phys(nb->data), nb->len, 0, 0 };
    vq_offer(q, d);
    outw((uint16_t)(v->io + VP_QUEUE_NOTIFY), 1);
    return 0;
}

static const struct netif_ops vnet_ops = { .xmit = vnet_xmit };

static int vnet_probe(struct pci_dev *pci)
{
    uint16_t io = pci_bar_io(pci, 0);
    if (!io) return -ENODEV;
    pci_enable(pci);
    struct vnet *v = kzalloc(sizeof *v);
    if (!v) return -ENOMEM;
    v->pci = pci;
    v->io = io;
    wait_queue_init(&v->wq);

    outb((uint16_t)(io + VP_STATUS), 0);
    outb((uint16_t)(io + VP_STATUS), ST_ACK);
    outb((uint16_t)(io + VP_STATUS), ST_ACK | ST_DRIVER);
    uint32_t feat = inl((uint16_t)(io + VP_HOST_FEATURES));
    uint32_t want = feat & (1u << NET_F_MAC);
    outl((uint16_t)(io + VP_GUEST_FEATURES), want);
    if (vq_setup(v, 0, &v->rx) || vq_setup(v, 1, &v->tx)) goto fail;

    if (want & (1u << NET_F_MAC)) {
        for (int i = 0; i < 6; i++) v->dev.mac[i] = inb((uint16_t)(io + VP_CONFIG + i));
    } else {
        /* a locally administered address */
        uint64_t r = 0x020000000000ull | (uint64_t)(ncards + 1);
        for (int i = 0; i < 6; i++) v->dev.mac[i] = (uint8_t)(r >> (40 - 8 * i));
    }
    snprintf(v->dev.name, sizeof v->dev.name, "eth%d", ncards);
    v->dev.mtu = 1500;
    v->dev.flags = IFF_UP | IFF_RUNNING | IFF_BROADCAST | IFF_MULTICAST;
    v->dev.ops = &vnet_ops;
    v->dev.priv = v;
    pci->priv = v;

    if (pci_request_irq(pci, vnet_irq, v) < 0)
        printk("%s: no interrupt line; polling every 100 ms\n", v->dev.name);
    outb((uint16_t)(io + VP_STATUS), ST_ACK | ST_DRIVER | ST_DRIVER_OK);
    while (rx_fill_one(v)) {}
    outw((uint16_t)(io + VP_QUEUE_NOTIFY), 0);
    ncards++;
    netif_register(&v->dev);
    char name[24];
    snprintf(name, sizeof name, "%s-rx", v->dev.name);
    kthread_run(vnet_thread, v, kstrdup(name));
    return 0;

fail:
    outb((uint16_t)(io + VP_STATUS), ST_FAILED);
    kfree(v);
    return -ENODEV;
}

static struct pci_driver vnet_driver = {
    .name = "virtio-net",
    .vendor = 0x1AF4,
    .device = 0x1000,               /* the transitional network device */
    .probe = vnet_probe,
};

void virtio_net_init(void)
{
    pci_register_driver(&vnet_driver);
}
