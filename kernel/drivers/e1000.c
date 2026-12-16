/*
 * e1000.c: Intel PRO/1000 network cards (the 8254x family and the 82574L).
 *
 * These are the network cards QEMU, VirtualBox and VMware give a machine
 * when nothing else is asked for, and they were on countless desktop and
 * server boards, so this is the driver that brings the network to a PC
 * that has no virtio.
 *
 * The card is programmed the plain way the 8254x manual describes: one
 * ring of legacy receive descriptors, one of legacy transmit descriptors,
 * no offloads.  Each receive buffer is one packet buffer (struct netbuf);
 * long frames are off (RCTL.LPE = 0), so the card never writes more than
 * 1522 bytes into one.  Like virtio_net.c, the interrupt only wakes the
 * card's own thread, which also looks every 100 ms, so a lost interrupt
 * costs time and never the link.  Sent buffers are given back when the
 * next frame goes out.
 *
 * The MAC address comes from the receive-address register the card
 * loads from its EEPROM at reset, or from the EEPROM itself.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <arch/paging.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/net.h>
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

/* Registers (byte offsets into BAR 0). */
#define CTRL   0x0000
#define STATUS 0x0008
#define EERD   0x0014
#define ICR    0x00C0
#define IMS    0x00D0
#define IMC    0x00D8
#define RCTL   0x0100
#define TCTL   0x0400
#define TIPG   0x0410
#define RDBAL  0x2800
#define RDBAH  0x2804
#define RDLEN  0x2808
#define RDH    0x2810
#define RDT    0x2818
#define RDTR   0x2820
#define TDBAL  0x3800
#define TDBAH  0x3804
#define TDLEN  0x3808
#define TDH    0x3810
#define TDT    0x3818
#define MTA    0x5200
#define RAL0   0x5400
#define RAH0   0x5404

#define CTRL_ASDE    (1u << 5)
#define CTRL_SLU     (1u << 6)
#define CTRL_RST     (1u << 26)
#define CTRL_VME     (1u << 30)
#define CTRL_PHY_RST (1u << 31)

#define STATUS_FD (1u << 0)
#define STATUS_LU (1u << 1)

#define RCTL_EN    (1u << 1)
#define RCTL_MPE   (1u << 4)
#define RCTL_BAM   (1u << 15)
#define RCTL_SECRC (1u << 26)

#define TCTL_EN  (1u << 1)
#define TCTL_PSP (1u << 3)

#define INT_TXDW   (1u << 0)
#define INT_LSC    (1u << 2)
#define INT_RXDMT0 (1u << 4)
#define INT_RXO    (1u << 6)
#define INT_RXT0   (1u << 7)

#define TX_EOP  0x01
#define TX_IFCS 0x02
#define TX_RS   0x08
#define DESC_DD 0x01
#define RX_EOP  0x02

#define NRX 128                 /* descriptors a ring: 16 bytes each, 2 KiB */
#define NTX 128
#define RX_BUF 2048             /* RCTL.BSIZE 00 */

struct rx_desc {
    uint64_t addr;
    uint16_t length, csum;
    uint8_t status, errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso, cmd, status, css;
    uint16_t special;
} __attribute__((packed));

struct e1000 {
    struct netif dev;
    struct pci_dev *pci;
    volatile uint8_t *regs;
    volatile struct rx_desc *rx;
    volatile struct tx_desc *tx;
    struct netbuf *rx_nb[NRX];
    struct netbuf *tx_nb[NTX];
    unsigned rx_next;           /* the next descriptor the card fills */
    unsigned tx_tail, tx_clean; /* next to fill, oldest not yet given back */
    struct wait_queue wq;
    volatile bool kicked;
    bool link;
    const char *model;
};

static inline uint32_t rd(struct e1000 *e, uint32_t reg) { return *(volatile uint32_t *)(e->regs + reg); }
static inline void wr(struct e1000 *e, uint32_t reg, uint32_t v) { *(volatile uint32_t *)(e->regs + reg) = v; }

/* ---- the MAC address ---- */

/* One EEPROM word.  The 8254x put the address at bit 8 and "done" at
 * bit 4; the 82541/82547/82574 moved them to bit 2 and bit 1.  Try both. */
static bool eeprom_read(struct e1000 *e, uint8_t word, uint16_t *out)
{
    static const struct { uint8_t shift, done; } kinds[] = { { 8, 4 }, { 2, 1 } };
    for (int k = 0; k < 2; k++) {
        wr(e, EERD, ((uint32_t)word << kinds[k].shift) | 1);
        for (int i = 0; i < 10000; i++) {
            uint32_t v = rd(e, EERD);
            if (v & (1u << kinds[k].done)) {
                *out = (uint16_t)(v >> 16);
                return true;
            }
            udelay(5);
        }
    }
    return false;
}

static bool read_mac(struct e1000 *e)
{
    uint32_t lo = rd(e, RAL0), hi = rd(e, RAH0);
    if ((hi & (1u << 31)) && (lo || (hi & 0xFFFF))) {
        for (int i = 0; i < 4; i++) e->dev.mac[i] = (uint8_t)(lo >> (8 * i));
        e->dev.mac[4] = (uint8_t)hi;
        e->dev.mac[5] = (uint8_t)(hi >> 8);
        return true;
    }
    for (uint8_t w = 0; w < 3; w++) {
        uint16_t v;
        if (!eeprom_read(e, w, &v)) return false;
        e->dev.mac[2 * w] = (uint8_t)v;
        e->dev.mac[2 * w + 1] = (uint8_t)(v >> 8);
    }
    return true;
}

/* ---- the link ---- */

static void check_link(struct e1000 *e)
{
    uint32_t st = rd(e, STATUS);
    bool up = st & STATUS_LU;
    if (up == e->link) return;
    e->link = up;
    if (up) {
        static const int mbps[4] = { 10, 100, 1000, 1000 };
        e->dev.flags |= IFF_RUNNING;
        printk("%s: 연결됨, %d Mbps %s\n", e->dev.name, mbps[(st >> 6) & 3],
               (st & STATUS_FD) ? "전이중" : "반이중");
    } else {
        e->dev.flags &= ~IFF_RUNNING;
        printk("%s: 연결 끊김\n", e->dev.name);
    }
}

/* ---- receiving ---- */

static bool rx_give(struct e1000 *e, unsigned i)
{
    struct netbuf *nb = nb_alloc(0);
    if (!nb) return false;
    e->rx_nb[i] = nb;
    e->rx[i].addr = virt_to_phys(nb->data);
    e->rx[i].status = 0;
    return true;
}

static void rx_harvest(struct e1000 *e)
{
    unsigned last = NRX;
    for (;;) {
        unsigned i = e->rx_next;
        __sync_synchronize();
        if (!(e->rx[i].status & DESC_DD)) break;
        uint16_t len = e->rx[i].length;
        uint8_t status = e->rx[i].status, errors = e->rx[i].errors;
        struct netbuf *nb = e->rx_nb[i];
        if (!(status & RX_EOP) || errors || len < 14 || len > 1522 || !nb) {
            /* A frame spread over buffers can only come from a long frame
             * the card should not take; drop it and keep the buffer. */
            e->dev.stats.rx_errors++;
            e->rx[i].status = 0;
        } else if (rx_give(e, i)) {
            nb_put(nb, len);
            e->dev.stats.rx_packets++;
            e->dev.stats.rx_bytes += len;
            net_rx(&e->dev, nb);
        } else {
            e->dev.stats.rx_dropped++;   /* no memory: reuse the buffer */
            e->rx[i].status = 0;
        }
        last = i;
        e->rx_next = (i + 1) % NRX;
    }
    if (last != NRX) {
        __sync_synchronize();
        wr(e, RDT, last);       /* everything up to and including it is free again */
    }
}

static void e1000_thread(void *arg)
{
    struct e1000 *e = arg;
    for (;;) {
        prepare_to_wait(&e->wq, TASK_UNINTERRUPTIBLE);
        if (!e->kicked) schedule_timeout(ms_to_ticks(100));
        finish_wait(&e->wq);
        e->kicked = false;
        check_link(e);
        rx_harvest(e);
    }
}

static bool e1000_irq(void *ctx)
{
    struct e1000 *e = ctx;
    uint32_t cause = rd(e, ICR);        /* reading clears it */
    if (!cause) return false;
    e->kicked = true;
    wake_up(&e->wq);
    return true;
}

/* ---- sending (net_lock held) ---- */

static void tx_reclaim(struct e1000 *e)
{
    while (e->tx_clean != e->tx_tail) {
        unsigned i = e->tx_clean;
        __sync_synchronize();
        if (!(e->tx[i].status & DESC_DD)) break;
        if (e->tx_nb[i]) nb_free(e->tx_nb[i]);
        e->tx_nb[i] = NULL;
        e->tx_clean = (i + 1) % NTX;
    }
}

static int e1000_xmit(struct netif *dev, struct netbuf *nb)
{
    struct e1000 *e = dev->priv;
    tx_reclaim(e);
    unsigned i = e->tx_tail, next = (i + 1) % NTX;
    if (next == e->tx_clean || nb->len > 1514) {
        nb_free(nb);
        return -ENOBUFS;
    }
    e->tx_nb[i] = nb;
    e->tx[i].addr = virt_to_phys(nb->data);
    e->tx[i].length = (uint16_t)nb->len;
    e->tx[i].cso = 0;
    e->tx[i].css = 0;
    e->tx[i].special = 0;
    e->tx[i].status = 0;
    e->tx[i].cmd = TX_EOP | TX_IFCS | TX_RS;
    e->tx_tail = next;
    __sync_synchronize();
    wr(e, TDT, next);
    return 0;
}

static const struct netif_ops e1000_ops = { .xmit = e1000_xmit };

/* ---- bringing a card up ---- */

static const struct {
    uint16_t device;
    const char *model;
} models[] = {
    { 0x1000, "82542" },   { 0x1001, "82543GC" }, { 0x1004, "82543GC" }, { 0x1008, "82544EI" },
    { 0x100C, "82544GC" }, { 0x100D, "82544GC" }, { 0x100E, "82540EM" }, { 0x100F, "82545EM" },
    { 0x1010, "82546EB" }, { 0x1011, "82545EM" }, { 0x1012, "82546EB" }, { 0x1013, "82541EI" },
    { 0x1015, "82540EM" }, { 0x1016, "82540EP" }, { 0x1017, "82540EP" }, { 0x1018, "82541EI" },
    { 0x1019, "82547EI" }, { 0x101A, "82547EI" }, { 0x101D, "82546EB" }, { 0x101E, "82540EP" },
    { 0x1026, "82545GM" }, { 0x1027, "82545GM" }, { 0x1028, "82545GM" }, { 0x1075, "82547GI" },
    { 0x1076, "82541GI" }, { 0x1077, "82541GI" }, { 0x1078, "82541ER" }, { 0x1079, "82546GB" },
    { 0x107A, "82546GB" }, { 0x107B, "82546GB" }, { 0x107C, "82541PI" }, { 0x108A, "82546GB" },
    { 0x1099, "82546GB" }, { 0x10B5, "82546GB" }, { 0x10D3, "82574L" },  { 0x10F6, "82574L" },
};
#define NMODELS (sizeof models / sizeof models[0])

static struct pci_driver drivers[NMODELS];

static int e1000_probe(struct pci_dev *pci)
{
    const char *model = "?";
    for (unsigned k = 0; k < NMODELS; k++)
        if (models[k].device == pci->device) model = models[k].model;
    if (pci->bar[0] & 1) return -ENODEV;        /* BAR 0 must be memory */
    paddr_t base = pci->bar[0] & ~(paddr_t)0xF;
    if ((pci->bar[0] & 6) == 4) base |= (paddr_t)pci->bar[1] << 32;
    if (!base) return -ENODEV;
    pci_enable(pci);

    struct e1000 *e = kzalloc(sizeof *e);
    struct page *rings = alloc_pages(0, GFP_ZERO | GFP_DMA32);  /* rx 2 KiB + tx 2 KiB */
    if (!e || !rings) {
        if (rings) free_pages(rings, 0);
        kfree(e);
        return -ENOMEM;
    }
    e->pci = pci;
    e->model = model;
    e->regs = ioremap(base, 128 * 1024, PTE_CACHE_UC);
    if (!e->regs) {
        free_pages(rings, 0);
        kfree(e);
        return -ENOMEM;
    }
    wait_queue_init(&e->wq);

    /* Reset, then bring the link up the way the card works it out. */
    wr(e, IMC, 0xFFFFFFFF);
    wr(e, CTRL, rd(e, CTRL) | CTRL_RST);
    udelay(20000);
    for (int i = 0; i < 1000 && (rd(e, CTRL) & CTRL_RST); i++) udelay(100);
    wr(e, IMC, 0xFFFFFFFF);
    (void)rd(e, ICR);
    wr(e, CTRL, (rd(e, CTRL) | CTRL_SLU | CTRL_ASDE) & ~(CTRL_PHY_RST | CTRL_VME));

    if (!read_mac(e)) {
        printk("e1000: %04x: MAC 주소를 읽지 못했습니다\n", pci->device);
        free_pages(rings, 0);
        kfree(e);
        return -EIO;
    }
    /* The card filters on receive address 0: say it again, valid. */
    wr(e, RAL0, (uint32_t)e->dev.mac[0] | (uint32_t)e->dev.mac[1] << 8 | (uint32_t)e->dev.mac[2] << 16 |
                    (uint32_t)e->dev.mac[3] << 24);
    wr(e, RAH0, (uint32_t)e->dev.mac[4] | (uint32_t)e->dev.mac[5] << 8 | (1u << 31));
    for (int i = 0; i < 128; i++) wr(e, MTA + 4 * i, 0);

    uint8_t *ring = page_address(rings);
    paddr_t ring_pa = page_to_phys(rings);
    e->rx = (volatile struct rx_desc *)ring;
    e->tx = (volatile struct tx_desc *)(ring + NRX * sizeof(struct rx_desc));

    for (unsigned i = 0; i < NRX; i++)
        if (!rx_give(e, i)) {
            printk("e1000: 받기 버퍼가 모자랍니다\n");
            for (unsigned j = 0; j < i; j++) nb_free(e->rx_nb[j]);
            free_pages(rings, 0);
            kfree(e);
            return -ENOMEM;
        }
    wr(e, RDBAL, (uint32_t)ring_pa);
    wr(e, RDBAH, (uint32_t)(ring_pa >> 32));
    wr(e, RDLEN, NRX * sizeof(struct rx_desc));
    wr(e, RDH, 0);
    wr(e, RDT, NRX - 1);
    wr(e, RDTR, 0);
    wr(e, RCTL, RCTL_EN | RCTL_MPE | RCTL_BAM | RCTL_SECRC);

    paddr_t tx_pa = ring_pa + NRX * sizeof(struct rx_desc);
    wr(e, TDBAL, (uint32_t)tx_pa);
    wr(e, TDBAH, (uint32_t)(tx_pa >> 32));
    wr(e, TDLEN, NTX * sizeof(struct tx_desc));
    wr(e, TDH, 0);
    wr(e, TDT, 0);
    wr(e, TIPG, 10 | (8u << 10) | (6u << 20));
    wr(e, TCTL, TCTL_EN | TCTL_PSP | (0x0Fu << 4) | (0x40u << 12));

    netif_eth_name(e->dev.name, sizeof e->dev.name);
    e->dev.mtu = 1500;
    e->dev.flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST;
    e->dev.ops = &e1000_ops;
    e->dev.priv = e;
    pci->priv = e;

    bool irq = pci_request_irq(pci, e1000_irq, e) == 0;
    wr(e, IMS, INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC | INT_TXDW);
    printk("e1000: %04x:%04x Intel %s 랜카드, irq %s\n", pci->vendor, pci->device, model,
           irq ? "있음" : "없음(100ms마다 살핌)");
    netif_register(&e->dev);
    check_link(e);
    char name[24];
    snprintf(name, sizeof name, "%s-rx", e->dev.name);
    kthread_run(e1000_thread, e, kstrdup(name));
    return 0;
}

void e1000_init(void)
{
    for (unsigned k = 0; k < NMODELS; k++) {
        drivers[k] = (struct pci_driver){ .name = "e1000", .vendor = 0x8086, .device = models[k].device,
                                          .probe = e1000_probe };
        pci_register_driver(&drivers[k]);
    }
}
