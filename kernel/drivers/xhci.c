/*
 * xhci.c: USB through an xHCI controller.
 *
 * Every PC since about 2012 has its USB ports on an xHCI controller (USB
 * 3), and its USB 2 ports usually are on the same controller too.  This
 * driver finds the controller by its PCI class (0C:03:30), takes it from
 * the firmware (which until then has been pretending a USB keyboard is a
 * PS/2 one), resets it and gives it its rings in memory:
 *
 *   - the device context base array: one pointer per device slot;
 *   - the command ring, where the driver asks for slots and addresses;
 *   - the event ring, where the controller answers and reports transfers
 *     and port changes;
 *   - a transfer ring per endpoint of every device.
 *
 * A ring is one page of 16-byte TRBs whose last TRB links back to the
 * first; the cycle bit tells the controller (or us, on the event ring)
 * which TRBs are new.
 *
 * A thread per controller ("xhci0") watches the ports: on a connection
 * it resets the port (USB 2) or waits for the link (USB 3), asks for a
 * slot, addresses the device, reads its descriptors and strings, sets its
 * first configuration and offers each interface to the class drivers
 * (usb_hid.c, usb_storage.c).  Hubs are handled here too: a hub's ports
 * are watched through its status endpoint, and devices behind it get a
 * route string and, at low or full speed behind a high-speed hub, the
 * hub's transaction translator.  On a disconnection the device and its
 * class drivers are told it is gone.
 *
 * Events are taken by the interrupt handler (INTx: the kernel has no MSI
 * yet) and by whoever waits for one, so a lost interrupt only costs a
 * little time.  Boot option usb=off leaves the controllers to the firmware.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/cpu.h>
#include <arch/paging.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/usb.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

/* capability registers */
#define CAP_LENGTH     0x00
#define CAP_HCSPARAMS1 0x04
#define CAP_HCSPARAMS2 0x08
#define CAP_HCCPARAMS1 0x10
#define CAP_DBOFF      0x14
#define CAP_RTSOFF     0x18
/* operational registers */
#define OP_USBCMD  0x00
#define OP_USBSTS  0x04
#define OP_PAGESIZE 0x08
#define OP_CRCR    0x18
#define OP_DCBAAP  0x30
#define OP_CONFIG  0x38
#define OP_PORTSC(p) (0x400 + 0x10 * ((p) - 1))
/* interrupter 0, from the runtime registers */
#define RT_IMAN   0x20
#define RT_IMOD   0x24
#define RT_ERSTSZ 0x28
#define RT_ERSTBA 0x30
#define RT_ERDP   0x38

#define CMD_RUN   (1u << 0)
#define CMD_RESET (1u << 1)
#define CMD_INTE  (1u << 2)
#define STS_HALTED (1u << 0)
#define STS_HSE    (1u << 2)
#define STS_EINT   (1u << 3)
#define STS_CNR    (1u << 11)
#define IMAN_IP (1u << 0)
#define IMAN_IE (1u << 1)

#define PORT_CCS (1u << 0)
#define PORT_PED (1u << 1)
#define PORT_PR  (1u << 4)
#define PORT_PP  (1u << 9)
#define PORT_CSC (1u << 17)
#define PORT_PEC (1u << 18)
#define PORT_WRC (1u << 19)
#define PORT_OCC (1u << 20)
#define PORT_PRC (1u << 21)
#define PORT_PLC (1u << 22)
#define PORT_CEC (1u << 23)
#define PORT_WPR (1u << 31)
#define PORT_CHANGES (PORT_CSC | PORT_PEC | PORT_WRC | PORT_OCC | PORT_PRC | PORT_PLC | PORT_CEC)
/* bits that keep their value when written back (no RW1C, no PED, no PR) */
#define PORT_KEEP (PORT_PP | (3u << 14) | (7u << 25))

/* TRB types */
#define TRB_NORMAL   1
#define TRB_SETUP    2
#define TRB_DATA     3
#define TRB_STATUS   4
#define TRB_LINK     6
#define TRB_NOOP     8
#define TRB_ENABLE_SLOT  9
#define TRB_DISABLE_SLOT 10
#define TRB_ADDRESS_DEV  11
#define TRB_CONFIG_EP    12
#define TRB_EVAL_CTX     13
#define TRB_RESET_EP     14
#define TRB_STOP_EP      15
#define TRB_SET_DEQ      16
#define TRB_EV_TRANSFER  32
#define TRB_EV_COMMAND   33
#define TRB_EV_PORT      34
#define TRB_EV_HC        37

#define TRB_CYCLE (1u << 0)
#define TRB_TC    (1u << 1)         /* link: toggle cycle */
#define TRB_ISP   (1u << 2)
#define TRB_IOC   (1u << 5)
#define TRB_IDT   (1u << 6)
#define TRB_DIR_IN (1u << 16)
#define TRB_TYPE(t) ((uint32_t)(t) << 10)

/* completion codes */
#define CC_SUCCESS 1
#define CC_DATA_BUFFER 2
#define CC_BABBLE 3
#define CC_TRANSACTION 4
#define CC_STALL 6
#define CC_SHORT 13

/* endpoint types in the endpoint context */
#define EP_CONTROL 4
#define EP_BULK_OUT 2
#define EP_BULK_IN 6
#define EP_INTR_OUT 3
#define EP_INTR_IN 7
#define EP_ISOC_OUT 1
#define EP_ISOC_IN 5

#define RING_TRBS 256
#define CMD_TIMEOUT_MS 5000
#define CTRL_TIMEOUT_MS 5000
#define MAX_PORTS 31
#define MAX_HUB_PORTS 15

struct trb {
    uint32_t d0, d1, d2, d3;
};

struct ring {
    volatile struct trb *trb;
    paddr_t pa;
    uint32_t enq;
    uint32_t cycle;
};

struct xep {
    struct ring ring;
    bool open;
    uint8_t type;
    uint16_t mps;
    /* one synchronous transfer at a time */
    volatile bool busy, done;
    uint32_t cc, residual, data_residual;
    bool short_seen;
    paddr_t final_trb;
    /* an interrupt IN endpoint kept polled */
    usb_intr_fn fn;
    void *ctx;
    uint8_t *buf;
    paddr_t buf_pa;
    uint16_t len;
    volatile bool needs_reset;
    uint32_t errors;
};

struct xhci;

struct usb_dev {
    struct xhci *hc;
    int slot;
    int root_port;                  /* 1-based port of the controller */
    int speed;
    uint32_t route;                 /* 4 bits per hub level */
    int depth;                      /* 0: on a root port */
    struct usb_dev *parent;         /* the hub, or NULL */
    int parent_port;
    char name[24];
    char product[64], maker[64];
    struct usb_device_desc dd;
    uint8_t *cfg;
    int cfg_len;
    uint8_t *ictx, *dctx;           /* input and output device contexts */
    paddr_t ictx_pa, dctx_pa;
    uint8_t *ctl;                   /* a page for control data */
    paddr_t ctl_pa;
    struct xep ep[32];              /* by device context index */
    int max_dci;
    struct mutex lock;
    volatile bool gone;
    /* hubs */
    bool hub;
    int hub_ports;
    bool hub_mtt;                   /* a high-speed hub with a TT per port */
    int hub_ttt;
    struct usb_dev *child[MAX_HUB_PORTS + 1];
    volatile uint32_t hub_changed;  /* bit per port, from the status endpoint */
    uint8_t hub_fail[MAX_HUB_PORTS + 1];
};

struct xhci {
    struct pci_dev *pci;
    int no;
    volatile uint8_t *cap, *op, *rt;
    volatile uint32_t *db;
    uint32_t max_slots, max_ports;
    uint32_t ctx_size;              /* 32 or 64 */
    uint32_t hci_version;           /* 0x0100 for xHCI 1.0 */
    uint64_t *dcbaa;
    paddr_t dcbaa_pa;
    struct ring cmd;
    volatile struct trb *ev;
    paddr_t ev_pa;
    uint32_t ev_deq, ev_cycle;
    spinlock_t lock;                /* rings, events, endpoint state */
    struct mutex cmd_mutex;
    volatile bool cmd_done;
    uint32_t cmd_cc, cmd_slot;
    paddr_t cmd_trb;
    struct wait_queue wq;           /* transfers and commands */
    struct wait_queue port_wq;      /* the port thread */
    volatile uint32_t port_events;  /* bit per root port */
    volatile bool hub_events;
    struct usb_dev *slots[256];
    struct usb_dev *root[MAX_PORTS + 1];
    uint8_t port_major[MAX_PORTS + 1];  /* 2 or 3 */
    uint8_t port_fail[MAX_PORTS + 1];
    bool irq;
    uint64_t events;
};

static int nhc;

static inline uint32_t cap32(struct xhci *c, uint32_t r) { return *(volatile uint32_t *)(c->cap + r); }
static inline uint32_t op32(struct xhci *c, uint32_t r) { return *(volatile uint32_t *)(c->op + r); }
static inline void op_w32(struct xhci *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)(c->op + r) = v; }
static inline void op_w64(struct xhci *c, uint32_t r, uint64_t v)
{
    op_w32(c, r, (uint32_t)v);
    op_w32(c, r + 4, (uint32_t)(v >> 32));
}
static inline uint32_t rt32(struct xhci *c, uint32_t r) { return *(volatile uint32_t *)(c->rt + r); }
static inline void rt_w32(struct xhci *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)(c->rt + r) = v; }
static inline void rt_w64(struct xhci *c, uint32_t r, uint64_t v)
{
    rt_w32(c, r, (uint32_t)v);
    rt_w32(c, r + 4, (uint32_t)(v >> 32));
}

static void doorbell(struct xhci *c, int slot, uint32_t target)
{
    __sync_synchronize();
    c->db[slot] = target;
}

static uint64_t now_ms(void) { return clock_monotonic_ns() / 1000000; }

static const char *speed_name(int s)
{
    switch (s) {
    case USB_SPEED_LOW: return "로우스피드 1.5Mb/s";
    case USB_SPEED_FULL: return "풀스피드 12Mb/s";
    case USB_SPEED_HIGH: return "하이스피드 480Mb/s";
    case USB_SPEED_SUPER: return "슈퍼스피드 5Gb/s";
    case USB_SPEED_SUPER_PLUS: return "슈퍼스피드+ 10Gb/s";
    }
    return "?";
}

/* ---- memory ---- */

static void *dma_page(paddr_t *pa)
{
    struct page *p = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!p) return NULL;
    *pa = page_to_phys(p);
    return page_address(p);
}

static bool ring_init(struct ring *r)
{
    void *v = dma_page(&r->pa);
    if (!v) return false;
    r->trb = v;
    r->enq = 0;
    r->cycle = 1;
    return true;
}

/* Put one TRB on a producer ring (command or transfer); returns its address. */
static paddr_t ring_put(struct ring *r, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3)
{
    volatile struct trb *t = &r->trb[r->enq];
    paddr_t pa = r->pa + 16ull * r->enq;
    t->d0 = d0;
    t->d1 = d1;
    t->d2 = d2;
    barrier();
    t->d3 = (d3 & ~TRB_CYCLE) | r->cycle;
    if (++r->enq == RING_TRBS - 1) {
        volatile struct trb *l = &r->trb[RING_TRBS - 1];
        l->d0 = (uint32_t)r->pa;
        l->d1 = (uint32_t)(r->pa >> 32);
        l->d2 = 0;
        barrier();
        l->d3 = TRB_TYPE(TRB_LINK) | TRB_TC | r->cycle;
        r->enq = 0;
        r->cycle ^= 1;
    }
    return pa;
}

/* Keep a transfer descriptor of n TRBs away from the link TRB. */
static void ring_room(struct ring *r, uint32_t n)
{
    while (r->enq + n > RING_TRBS - 1) ring_put(r, 0, 0, 0, TRB_TYPE(TRB_NOOP));
}

static paddr_t ring_deq(struct ring *r) { return r->pa + 16ull * r->enq; }

/* ---- contexts ---- */

static uint32_t *ictx_ctl(struct usb_dev *d) { return (uint32_t *)d->ictx; }
static uint32_t *ictx_slot(struct usb_dev *d) { return (uint32_t *)(d->ictx + d->hc->ctx_size); }
static uint32_t *ictx_ep(struct usb_dev *d, int dci) { return (uint32_t *)(d->ictx + (1 + dci) * d->hc->ctx_size); }
static uint32_t *dctx_slot(struct usb_dev *d) { return (uint32_t *)d->dctx; }

/* ---- events ---- */

static void ep_requeue(struct usb_dev *d, int dci)
{
    struct xep *e = &d->ep[dci];
    ring_put(&e->ring, (uint32_t)e->buf_pa, (uint32_t)(e->buf_pa >> 32), e->len,
             TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
    doorbell(d->hc, d->slot, (uint32_t)dci);
}

static void transfer_event(struct xhci *c, volatile struct trb *ev)
{
    uint32_t slot = ev->d3 >> 24, dci = (ev->d3 >> 16) & 31;
    uint32_t cc = ev->d2 >> 24, resid = ev->d2 & 0xFFFFFF;
    paddr_t pa = ev->d0 | (paddr_t)ev->d1 << 32;
    struct usb_dev *d = c->slots[slot];
    if (!d || !dci) return;
    struct xep *e = &d->ep[dci];
    if (e->fn) {
        if (cc == CC_SUCCESS || cc == CC_SHORT) {
            int n = e->len - (int)resid;
            e->errors = 0;
            if (n > 0) e->fn(d, e->ctx, e->buf, n);
            if (!d->gone && e->fn) ep_requeue(d, (int)dci);
        } else if (!d->gone) {
            /* a stall or a bus error halts the endpoint: the thread resets it */
            e->needs_reset = true;
            c->hub_events = true;
            wake_up(&c->port_wq);
        }
        return;
    }
    if (!e->busy) return;
    if (cc != CC_SUCCESS && cc != CC_SHORT) {
        e->cc = cc;
        e->residual = resid;
        e->done = true;
        return;
    }
    if (pa != e->final_trb) {
        /* a short data stage: the controller goes on to the status stage */
        if (cc == CC_SHORT) {
            e->short_seen = true;
            e->data_residual = resid;
        }
        return;
    }
    e->cc = cc;
    e->residual = resid;
    e->done = true;
}

/* Take every new event; the caller holds c->lock. */
static void take_events(struct xhci *c)
{
    bool any = false;
    for (;;) {
        volatile struct trb *e = &c->ev[c->ev_deq];
        uint32_t d3 = e->d3;
        if ((d3 & TRB_CYCLE) != c->ev_cycle) break;
        barrier();
        switch ((d3 >> 10) & 63) {
        case TRB_EV_COMMAND: {
            paddr_t pa = e->d0 | (paddr_t)e->d1 << 32;
            if (pa == c->cmd_trb) {
                c->cmd_cc = e->d2 >> 24;
                c->cmd_slot = d3 >> 24;
                c->cmd_done = true;
            }
            break;
        }
        case TRB_EV_TRANSFER:
            transfer_event(c, e);
            break;
        case TRB_EV_PORT: {
            uint32_t port = e->d0 >> 24;
            if (port >= 1 && port <= MAX_PORTS) c->port_events |= 1u << port;
            wake_up(&c->port_wq);
            break;
        }
        }
        any = true;
        c->events++;
        if (++c->ev_deq == RING_TRBS) {
            c->ev_deq = 0;
            c->ev_cycle ^= 1;
        }
    }
    if (any) {
        rt_w64(c, RT_ERDP, (c->ev_pa + 16ull * c->ev_deq) | (1u << 3));
        wake_up(&c->wq);
    }
}

static void poll_events(struct xhci *c)
{
    uint64_t fl = spin_lock_irqsave(&c->lock);
    take_events(c);
    spin_unlock_irqrestore(&c->lock, fl);
}

static bool xhci_irq(void *ctx)
{
    struct xhci *c = ctx;
    uint32_t sts = op32(c, OP_USBSTS);
    if (sts == 0xFFFFFFFF) return false;
    uint32_t iman = rt32(c, RT_IMAN);
    if (!(iman & IMAN_IP) && !(sts & STS_EINT)) return false;
    rt_w32(c, RT_IMAN, iman | IMAN_IP);
    op_w32(c, OP_USBSTS, STS_EINT);
    poll_events(c);
    return true;
}

/* Wait for *flag, taking events meanwhile; false after ms milliseconds. */
static bool wait_flag(struct xhci *c, volatile bool *flag, uint64_t ms)
{
    uint64_t end = now_ms() + ms;
    for (;;) {
        poll_events(c);
        if (*flag) return true;
        if (now_ms() > end) return false;
        prepare_to_wait(&c->wq, TASK_UNINTERRUPTIBLE);
        if (!*flag) schedule_timeout(c->irq ? ms_to_ticks(20) : 1);
        finish_wait(&c->wq);
    }
}

/* ---- commands ---- */

static int command(struct xhci *c, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3, uint32_t *slot)
{
    mutex_lock(&c->cmd_mutex);
    uint64_t fl = spin_lock_irqsave(&c->lock);
    c->cmd_done = false;
    c->cmd_trb = ring_put(&c->cmd, d0, d1, d2, d3);
    spin_unlock_irqrestore(&c->lock, fl);
    doorbell(c, 0, 0);
    bool ok = wait_flag(c, &c->cmd_done, CMD_TIMEOUT_MS);
    uint32_t cc = c->cmd_cc;
    if (slot) *slot = c->cmd_slot;
    mutex_unlock(&c->cmd_mutex);
    if (!ok) {
        printk("xhci%d: command %u timed out\n", c->no, (d3 >> 10) & 63);
        return -ETIMEDOUT;
    }
    if (cc != CC_SUCCESS) return -(int)(1000 + cc);   /* the code, for the log */
    return 0;
}

static int cmd_slot_ep(struct xhci *c, int type, struct usb_dev *d, int dci)
{
    return command(c, 0, 0, 0, TRB_TYPE(type) | (uint32_t)d->slot << 24 | (uint32_t)dci << 16, NULL);
}

/* Point an endpoint at the free end of its ring, dropping what was queued. */
static int set_dequeue(struct usb_dev *d, int dci)
{
    struct xep *e = &d->ep[dci];
    uint64_t fl = spin_lock_irqsave(&d->hc->lock);
    paddr_t pa = ring_deq(&e->ring) | e->ring.cycle;
    spin_unlock_irqrestore(&d->hc->lock, fl);
    return command(d->hc, (uint32_t)pa, (uint32_t)(pa >> 32), 0,
                   TRB_TYPE(TRB_SET_DEQ) | (uint32_t)d->slot << 24 | (uint32_t)dci << 16, NULL);
}

static uint32_t ep_state(struct usb_dev *d, int dci)
{
    return ((uint32_t *)(d->dctx + dci * d->hc->ctx_size))[0] & 7;
}

/* After a stall or a timeout: the endpoint runs again from an empty ring. */
static void ep_recover(struct usb_dev *d, int dci, bool clear_halt)
{
    uint32_t st = ep_state(d, dci);
    if (st == 2) cmd_slot_ep(d->hc, TRB_RESET_EP, d, dci);          /* halted */
    else if (st == 1) cmd_slot_ep(d->hc, TRB_STOP_EP, d, dci);      /* running */
    set_dequeue(d, dci);
    if (clear_halt && dci > 1) {
        uint8_t addr = (uint8_t)((dci / 2) | (dci & 1 ? USB_DIR_IN : 0));
        usb_control(d, USB_RECIP_EP, USB_REQ_CLEAR_FEATURE, 0, addr, NULL, 0);
    }
}

/* ---- transfers ---- */

int usb_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, void *data,
                uint16_t len)
{
    if (len > 4096) return -EINVAL;
    struct xhci *c = d->hc;
    mutex_lock(&d->lock);
    if (d->gone) {
        mutex_unlock(&d->lock);
        return -ENODEV;
    }
    bool in = reqtype & USB_DIR_IN;
    if (len && !in) memcpy(d->ctl, data, len);
    struct xep *e = &d->ep[1];
    uint64_t fl = spin_lock_irqsave(&c->lock);
    ring_room(&e->ring, 3);
    uint32_t trt = !len ? 0 : in ? 3 : 2;
    ring_put(&e->ring, (uint32_t)reqtype | (uint32_t)req << 8 | (uint32_t)value << 16,
             (uint32_t)index | (uint32_t)len << 16, 8, TRB_TYPE(TRB_SETUP) | TRB_IDT | trt << 16);
    if (len)
        ring_put(&e->ring, (uint32_t)d->ctl_pa, (uint32_t)(d->ctl_pa >> 32), len,
                 TRB_TYPE(TRB_DATA) | TRB_ISP | (in ? TRB_DIR_IN : 0));
    e->busy = true;
    e->done = false;
    e->short_seen = false;
    e->data_residual = 0;
    e->final_trb = ring_put(&e->ring, 0, 0, 0, TRB_TYPE(TRB_STATUS) | TRB_IOC | (len && in ? 0 : TRB_DIR_IN));
    spin_unlock_irqrestore(&c->lock, fl);
    doorbell(c, d->slot, 1);
    bool ok = wait_flag(c, &e->done, CTRL_TIMEOUT_MS);
    e->busy = false;
    int r;
    if (!ok || d->gone) {
        r = d->gone ? -ENODEV : -ETIMEDOUT;
        if (!d->gone) ep_recover(d, 1, false);
    } else if (e->cc == CC_STALL) {
        r = -EPIPE;
        ep_recover(d, 1, false);
    } else if (e->cc != CC_SUCCESS && e->cc != CC_SHORT) {
        r = -EIO;
        ep_recover(d, 1, false);
    } else {
        r = len - (int)(e->short_seen ? e->data_residual : 0);
        if (r < 0) r = 0;
        if (in && r) memcpy(data, d->ctl, (size_t)r);
    }
    mutex_unlock(&d->lock);
    return r;
}

static int ep_dci(uint8_t addr) { return (addr & 15) * 2 + (addr & USB_DIR_IN ? 1 : 0); }

int usb_bulk(struct usb_dev *d, uint8_t ep_addr, paddr_t pa, uint32_t len, uint32_t *actual, uint32_t timeout_ms)
{
    struct xhci *c = d->hc;
    int dci = ep_dci(ep_addr);
    struct xep *e = &d->ep[dci];
    *actual = 0;
    if (d->gone) return -ENODEV;
    if (!e->open || len > 65536) return -EINVAL;
    uint64_t fl = spin_lock_irqsave(&c->lock);
    e->busy = true;
    e->done = false;
    e->final_trb = ring_put(&e->ring, (uint32_t)pa, (uint32_t)(pa >> 32), len & 0x1FFFF,
                            TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
    spin_unlock_irqrestore(&c->lock, fl);
    doorbell(c, d->slot, (uint32_t)dci);
    bool ok = wait_flag(c, &e->done, timeout_ms);
    e->busy = false;
    if (d->gone) return -ENODEV;
    if (!ok) {
        ep_recover(d, dci, false);
        return -ETIMEDOUT;
    }
    if (e->cc == CC_STALL) {
        ep_recover(d, dci, true);
        return -EPIPE;
    }
    if (e->cc != CC_SUCCESS && e->cc != CC_SHORT) {
        ep_recover(d, dci, true);
        return -EIO;
    }
    *actual = len - (e->residual > len ? len : e->residual);
    return 0;
}

int usb_interrupt_start(struct usb_dev *d, uint8_t ep_addr, uint16_t len, usb_intr_fn fn, void *ctx)
{
    int dci = ep_dci(ep_addr);
    struct xep *e = &d->ep[dci];
    if (!e->open || len > 1024) return -EINVAL;
    if (!e->buf && !(e->buf = dma_page(&e->buf_pa))) return -ENOMEM;
    uint64_t fl = spin_lock_irqsave(&d->hc->lock);
    e->len = len;
    e->ctx = ctx;
    e->fn = fn;
    ep_requeue(d, dci);
    spin_unlock_irqrestore(&d->hc->lock, fl);
    return 0;
}

/* The xHCI interval: 2^n units of 125 us. */
static uint32_t ep_interval(struct usb_dev *d, const struct usb_endpoint_desc *ep, int type)
{
    uint32_t b = ep->bInterval;
    if (type == EP_BULK_IN || type == EP_BULK_OUT || type == EP_CONTROL) return 0;
    if (d->speed == USB_SPEED_HIGH || d->speed >= USB_SPEED_SUPER || type == EP_ISOC_IN || type == EP_ISOC_OUT) {
        if (b < 1) b = 1;
        if (b > 16) b = 16;
        return b - 1;
    }
    /* low and full speed interrupt: bInterval frames of 1 ms */
    if (b < 1) b = 1;
    uint32_t n = 3;                 /* 8 units = 1 ms */
    while (n < 10 && (1u << (n + 1)) <= b * 8) n++;
    return n;
}

int usb_open_endpoint(struct usb_dev *d, const struct usb_endpoint_desc *ep, const uint8_t *ss_comp)
{
    int dci = ep_dci(ep->bEndpointAddress);
    if (dci < 2) return -EINVAL;
    struct xep *e = &d->ep[dci];
    if (e->open) return 0;
    if (!e->ring.trb && !ring_init(&e->ring)) return -ENOMEM;
    bool in = ep->bEndpointAddress & USB_DIR_IN;
    int type;
    switch (ep->bmAttributes & 3) {
    case 1: type = in ? EP_ISOC_IN : EP_ISOC_OUT; break;
    case 2: type = in ? EP_BULK_IN : EP_BULK_OUT; break;
    case 3: type = in ? EP_INTR_IN : EP_INTR_OUT; break;
    default: return -EINVAL;
    }
    uint32_t mps = ep->wMaxPacketSize & 0x7FF;
    uint32_t mult = (ep->wMaxPacketSize >> 11) & 3;      /* high-speed extra transactions */
    uint32_t burst = d->speed == USB_SPEED_HIGH && (type == EP_INTR_IN || type == EP_INTR_OUT) ? mult : 0;
    if (ss_comp) burst = ss_comp[2];
    uint32_t esit = mps * (burst + 1);
    if (ss_comp && type != EP_BULK_IN && type != EP_BULK_OUT) esit = ss_comp[4] | (uint32_t)ss_comp[5] << 8;

    memset(d->ictx, 0, (size_t)(2 + 31) * d->hc->ctx_size);
    ictx_ctl(d)[1] = 1u | 1u << dci;
    uint32_t *s = ictx_slot(d);
    memcpy(s, dctx_slot(d), 16);
    if (dci > d->max_dci) d->max_dci = dci;
    s[0] = (s[0] & ~(31u << 27)) | (uint32_t)d->max_dci << 27;
    s[3] = 0;
    uint32_t *x = ictx_ep(d, dci);
    x[0] = ep_interval(d, ep, type) << 16 | (esit >> 16) << 24;
    x[1] = 3u << 1 | (uint32_t)type << 3 | burst << 8 | mps << 16;
    paddr_t deq = e->ring.pa | 1;
    x[2] = (uint32_t)deq;
    x[3] = (uint32_t)(deq >> 32);
    x[4] = (type == EP_BULK_IN || type == EP_BULK_OUT ? 3072 : esit ? esit : 8) | (esit & 0xFFFF) << 16;
    int r = command(d->hc, (uint32_t)d->ictx_pa, (uint32_t)(d->ictx_pa >> 32), 0,
                    TRB_TYPE(TRB_CONFIG_EP) | (uint32_t)d->slot << 24, NULL);
    if (r) {
        printk("usb %s: endpoint %02x: configure failed (%d)\n", d->name, ep->bEndpointAddress, r);
        return -EIO;
    }
    e->open = true;
    e->type = (uint8_t)type;
    e->mps = (uint16_t)mps;
    return 0;
}

const char *usb_name(const struct usb_dev *d) { return d->name; }
const char *usb_product(const struct usb_dev *d) { return d->product; }
const struct usb_device_desc *usb_device_desc(const struct usb_dev *d) { return &d->dd; }
int usb_speed(const struct usb_dev *d) { return d->speed; }
bool usb_gone(const struct usb_dev *d) { return d->gone; }

/* ---- enumeration ---- */

static int get_descriptor(struct usb_dev *d, uint8_t type, uint8_t index, uint16_t lang, void *buf, uint16_t len)
{
    return usb_control(d, USB_DIR_IN, USB_REQ_GET_DESCRIPTOR, (uint16_t)(type << 8 | index), lang, buf, len);
}

/* A string descriptor as UTF-8 (UTF-16 in, BMP only). */
static void get_string(struct usb_dev *d, uint8_t index, char *out, size_t size)
{
    out[0] = 0;
    if (!index) return;
    uint8_t buf[256];
    int n = get_descriptor(d, USB_DT_STRING, 0, 0, buf, 4);
    uint16_t lang = n >= 4 ? (uint16_t)(buf[2] | buf[3] << 8) : 0x0409;
    n = get_descriptor(d, USB_DT_STRING, index, lang, buf, 255);
    if (n < 2) return;
    if (buf[0] < n) n = buf[0];
    size_t k = 0;
    for (int i = 2; i + 1 < n; i += 2) {
        uint32_t ch = buf[i] | (uint32_t)buf[i + 1] << 8;
        char tmp[4];
        size_t m;
        if (ch < 0x80) { tmp[0] = (char)ch; m = 1; }
        else if (ch < 0x800) { tmp[0] = (char)(0xC0 | ch >> 6); tmp[1] = (char)(0x80 | (ch & 63)); m = 2; }
        else {
            tmp[0] = (char)(0xE0 | ch >> 12);
            tmp[1] = (char)(0x80 | ((ch >> 6) & 63));
            tmp[2] = (char)(0x80 | (ch & 63));
            m = 3;
        }
        if (ch < 0x20) continue;
        if (k + m >= size) break;
        memcpy(out + k, tmp, m);
        k += m;
    }
    out[k] = 0;
    while (k && out[k - 1] == ' ') out[--k] = 0;
}

static const char *class_name(uint8_t cls, uint8_t sub, uint8_t proto)
{
    switch (cls) {
    case 1: return "소리";
    case 2: return "통신";
    case 3: return sub == 1 && proto == 1 ? "키보드" : sub == 1 && proto == 2 ? "마우스" : "HID";
    case 6: return "사진기";
    case 7: return "프린터";
    case 8: return "저장 장치";
    case 9: return "허브";
    case 0x0A: return "통신 데이터";
    case 0x0B: return "스마트카드";
    case 0x0E: return "카메라";
    case 0xE0: return "무선(블루투스)";
    case 0xEF: return "복합";
    case 0xFF: return "회사 고유";
    }
    return "기타";
}

static void hub_attach(struct usb_dev *hub);
static void dev_detach(struct usb_dev *d);

/* Offer each interface (alternate setting 0) to the class drivers. */
static void bind_interfaces(struct usb_dev *d)
{
    const uint8_t *p = d->cfg, *end = d->cfg + d->cfg_len;
    while (p + 2 <= end && p[0] >= 2) {
        if (p[1] == USB_DT_INTERFACE && p[0] >= 9) {
            const struct usb_interface_desc *id = (const void *)p;
            const uint8_t *q = p + p[0];
            while (q + 2 <= end && q[0] >= 2 && q[1] != USB_DT_INTERFACE) q += q[0];
            if (id->bAlternateSetting == 0) {
                struct usb_iface intf = { id, p, (int)(q - p) };
                bool taken = usb_hid_probe(d, &intf) || usb_storage_probe(d, &intf);
                if (!taken)
                    printk("usb %s: 인터페이스 %u: %s (%02x:%02x:%02x), 드라이버 없음\n", d->name,
                           id->bInterfaceNumber, class_name(id->bInterfaceClass, id->bInterfaceSubClass,
                                                            id->bInterfaceProtocol),
                           id->bInterfaceClass, id->bInterfaceSubClass, id->bInterfaceProtocol);
            }
            p = q;
            continue;
        }
        p += p[0];
    }
}

static void dev_free(struct usb_dev *d)
{
    struct xhci *c = d->hc;
    if (d->slot) {
        uint64_t fl = spin_lock_irqsave(&c->lock);
        c->slots[d->slot] = NULL;
        spin_unlock_irqrestore(&c->lock, fl);
        command(c, 0, 0, 0, TRB_TYPE(TRB_DISABLE_SLOT) | (uint32_t)d->slot << 24, NULL);
        c->dcbaa[d->slot] = 0;
    }
    /* The rings and contexts stay: a class driver may still hold the device
     * (a disk that was mounted).  It finds d->gone and fails cleanly. */
}

/*
 * A device has just appeared on a port and the port is enabled: give it a
 * slot and an address, read what it is, configure it, bind drivers.
 */
static struct usb_dev *dev_attach(struct xhci *c, struct usb_dev *parent, int port, int speed)
{
    struct usb_dev *d = kzalloc(sizeof *d);
    if (!d) return NULL;
    d->hc = c;
    d->speed = speed;
    d->parent = parent;
    d->parent_port = port;
    mutex_init(&d->lock);
    if (parent) {
        d->root_port = parent->root_port;
        d->depth = parent->depth + 1;
        d->route = parent->route | (uint32_t)(port > 15 ? 15 : port) << (4 * parent->depth);
        snprintf(d->name, sizeof d->name, "%s.%d", parent->name, port);
    } else {
        d->root_port = port;
        snprintf(d->name, sizeof d->name, "%d-%d", c->no + 1, port);
    }

    uint32_t slot = 0;
    int r = command(c, 0, 0, 0, TRB_TYPE(TRB_ENABLE_SLOT), &slot);
    if (r || !slot || slot >= 256) {
        printk("usb %s: 슬롯을 받지 못했습니다 (%d)\n", d->name, r);
        kfree(d);
        return NULL;
    }
    d->slot = (int)slot;
    if (!(d->ictx = dma_page(&d->ictx_pa)) || !(d->dctx = dma_page(&d->dctx_pa)) || !(d->ctl = dma_page(&d->ctl_pa)) ||
        !ring_init(&d->ep[1].ring))
        goto fail;
    c->dcbaa[slot] = d->dctx_pa;
    uint64_t fl = spin_lock_irqsave(&c->lock);
    c->slots[slot] = d;
    spin_unlock_irqrestore(&c->lock, fl);

    /* the input context: the slot and endpoint 0 */
    uint32_t mps0 = speed == USB_SPEED_LOW ? 8 : speed == USB_SPEED_FULL ? 8 : speed == USB_SPEED_HIGH ? 64 : 512;
    ictx_ctl(d)[1] = 3;
    uint32_t *s = ictx_slot(d);
    s[0] = d->route | (uint32_t)speed << 20 | 1u << 27;
    s[1] = (uint32_t)d->root_port << 16;
    if (parent && parent->speed == USB_SPEED_HIGH && speed <= USB_SPEED_LOW) {
        /* behind a high-speed hub, a low or full speed device talks
         * through the hub's transaction translator */
        s[2] = (uint32_t)parent->slot | (uint32_t)port << 8 | (uint32_t)parent->hub_ttt << 16;
        if (parent->hub_mtt) s[0] |= 1u << 25;
    } else if (parent && parent->speed <= USB_SPEED_LOW) {
        /* behind a full speed hub: whatever TT that hub goes through */
        s[2] = dctx_slot(parent)[2] & 0xFFFF;
        s[0] |= dctx_slot(parent)[0] & (1u << 25);
    }
    d->max_dci = 1;
    uint32_t *e0 = ictx_ep(d, 1);
    e0[1] = 3u << 1 | (uint32_t)EP_CONTROL << 3 | mps0 << 16;
    paddr_t deq = d->ep[1].ring.pa | 1;
    e0[2] = (uint32_t)deq;
    e0[3] = (uint32_t)(deq >> 32);
    e0[4] = 8;
    d->ep[1].open = true;
    d->ep[1].mps = (uint16_t)mps0;
    r = command(c, (uint32_t)d->ictx_pa, (uint32_t)(d->ictx_pa >> 32), 0,
                TRB_TYPE(TRB_ADDRESS_DEV) | slot << 24, NULL);
    if (r) {
        printk("usb %s: 주소를 주지 못했습니다 (%d)\n", d->name, r);
        goto fail;
    }

    /* the first 8 bytes say how big endpoint 0's packets are */
    uint8_t buf[18];
    r = get_descriptor(d, USB_DT_DEVICE, 0, 0, buf, 8);
    if (r < 8) {
        printk("usb %s: 장치 설명을 읽지 못했습니다 (%d)\n", d->name, r);
        goto fail;
    }
    uint32_t want = speed >= USB_SPEED_SUPER ? 1u << (buf[7] & 15) : buf[7];
    if (want && want != mps0 && speed < USB_SPEED_SUPER) {
        memset(d->ictx, 0, 3 * (size_t)c->ctx_size);
        ictx_ctl(d)[1] = 2;
        e0 = ictx_ep(d, 1);
        e0[1] = 3u << 1 | (uint32_t)EP_CONTROL << 3 | want << 16;
        e0[2] = (uint32_t)deq;
        e0[3] = (uint32_t)(deq >> 32);
        e0[4] = 8;
        command(c, (uint32_t)d->ictx_pa, (uint32_t)(d->ictx_pa >> 32), 0,
                TRB_TYPE(TRB_EVAL_CTX) | slot << 24, NULL);
        d->ep[1].mps = (uint16_t)want;
    }
    if (get_descriptor(d, USB_DT_DEVICE, 0, 0, &d->dd, 18) < 18) {
        printk("usb %s: 장치 설명을 읽지 못했습니다\n", d->name);
        goto fail;
    }
    get_string(d, d->dd.iProduct, d->product, sizeof d->product);
    get_string(d, d->dd.iManufacturer, d->maker, sizeof d->maker);

    /* the first configuration, whole */
    uint8_t c9[9];
    if (get_descriptor(d, USB_DT_CONFIG, 0, 0, c9, 9) < 9) goto fail;
    uint32_t total = c9[2] | (uint32_t)c9[3] << 8;
    if (total < 9) total = 9;
    if (total > 4096) total = 4096;
    d->cfg = kmalloc(total);
    if (!d->cfg) goto fail;
    d->cfg_len = get_descriptor(d, USB_DT_CONFIG, 0, 0, d->cfg, (uint16_t)total);
    if (d->cfg_len < 9) goto fail;

    /* what it is: from the device, or its first interface */
    uint8_t cls = d->dd.bDeviceClass, sub = d->dd.bDeviceSubClass, proto = d->dd.bDeviceProtocol;
    if (!cls) {
        for (const uint8_t *p = d->cfg; p + 9 <= d->cfg + d->cfg_len && p[0]; p += p[0])
            if (p[1] == USB_DT_INTERFACE) { cls = p[5]; sub = p[6]; proto = p[7]; break; }
    }
    char who[140];
    if (d->maker[0] && d->product[0] && strncmp(d->product, d->maker, strlen(d->maker)))
        snprintf(who, sizeof who, "%s %s", d->maker, d->product);
    else
        snprintf(who, sizeof who, "%s", d->product[0] ? d->product : d->maker[0] ? d->maker : "(이름 없음)");
    printk("usb %s: %04x:%04x %s, %s, %s\n", d->name, d->dd.idVendor, d->dd.idProduct, who,
           class_name(cls, sub, proto), speed_name(speed));

    if (usb_control(d, 0, USB_REQ_SET_CONFIG, d->cfg[5], 0, NULL, 0) < 0) {
        printk("usb %s: 구성을 고르지 못했습니다\n", d->name);
        goto fail;
    }
    if (d->dd.bDeviceClass == 9) hub_attach(d);
    else bind_interfaces(d);
    return d;

fail:
    d->gone = true;
    dev_free(d);
    return NULL;
}

/* Gone: tell the class drivers, the hubs below, and free the slot. */
static void dev_detach(struct usb_dev *d)
{
    if (d->hub)
        for (int i = 1; i <= d->hub_ports && i <= MAX_HUB_PORTS; i++)
            if (d->child[i]) {
                dev_detach(d->child[i]);
                d->child[i] = NULL;
            }
    uint64_t fl = spin_lock_irqsave(&d->hc->lock);
    d->gone = true;
    for (int i = 0; i < 32; i++) {
        d->ep[i].fn = NULL;
        if (d->ep[i].busy) d->ep[i].done = true;
    }
    spin_unlock_irqrestore(&d->hc->lock, fl);
    wake_up(&d->hc->wq);
    usb_hid_gone(d);
    usb_storage_gone(d);
    printk("usb %s: 빠졌습니다 (%s)\n", d->name, d->product[0] ? d->product : "장치");
    dev_free(d);
}

/* ---- hubs ---- */

#define HUB_PORT_CONNECTION 0
#define HUB_PORT_ENABLE     1
#define HUB_PORT_RESET      4
#define HUB_PORT_POWER      8
#define HUB_C_CONNECTION    16
#define HUB_C_ENABLE        17
#define HUB_C_RESET         20
#define HUB_BH_RESET        28      /* USB 3 hubs */
#define HUB_C_BH_RESET      29

static int hub_port_status(struct usb_dev *h, int port, uint16_t *st, uint16_t *ch)
{
    uint8_t b[4];
    int r = usb_control(h, USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_OTHER, USB_REQ_GET_STATUS, 0, (uint16_t)port,
                        b, 4);
    if (r < 4) return -EIO;
    *st = (uint16_t)(b[0] | b[1] << 8);
    *ch = (uint16_t)(b[2] | b[3] << 8);
    return 0;
}

static int hub_feature(struct usb_dev *h, bool set, int feature, int port)
{
    return usb_control(h, USB_TYPE_CLASS | USB_RECIP_OTHER, set ? USB_REQ_SET_FEATURE : USB_REQ_CLEAR_FEATURE,
                       (uint16_t)feature, (uint16_t)port, NULL, 0);
}

static void hub_status_report(struct usb_dev *h, void *ctx, const uint8_t *data, int len)
{
    (void)ctx;
    uint32_t bits = 0;
    for (int i = 0; i < len && i < 4; i++) bits |= (uint32_t)data[i] << (8 * i);
    h->hub_changed |= bits >> 1;        /* bit 0 is the hub itself */
    if (bits >> 1) {
        h->hc->hub_events = true;
        wake_up(&h->hc->port_wq);
    }
}

static void hub_port_check(struct usb_dev *h, int port)
{
    uint16_t st, ch;
    if (hub_port_status(h, port, &st, &ch)) return;
    bool ss = h->speed >= USB_SPEED_SUPER;
    if (ch & 1) hub_feature(h, false, HUB_C_CONNECTION, port);
    if (ch & 2) hub_feature(h, false, HUB_C_ENABLE, port);
    if (ch & 0x10) hub_feature(h, false, HUB_C_RESET, port);
    if (ss && (ch & 0x20)) hub_feature(h, false, HUB_C_BH_RESET, port);
    if (ch & 0x40 && ss) hub_feature(h, false, 25 /* C_PORT_LINK_STATE */, port);
    bool conn = st & 1;
    if (h->child[port] && (!conn || (ch & 1))) {
        dev_detach(h->child[port]);
        h->child[port] = NULL;
    }
    if (!(ch & 1)) h->hub_fail[port] = 0;
    if (!conn || h->child[port] || h->hub_fail[port] >= 3) return;

    msleep(100);                        /* the connection settles */
    hub_feature(h, true, HUB_PORT_RESET, port);
    uint64_t end = now_ms() + 1000;
    do {
        msleep(10);
        if (hub_port_status(h, port, &st, &ch)) return;
    } while (!(ch & 0x10) && now_ms() < end);
    hub_feature(h, false, HUB_C_RESET, port);
    if (ss && (ch & 0x20)) hub_feature(h, false, HUB_C_BH_RESET, port);
    if (!(st & 2)) {
        printk("usb %s: 허브 포트 %d를 켜지 못했습니다\n", h->name, port);
        h->hub_fail[port]++;
        return;
    }
    int speed;
    if (ss) speed = USB_SPEED_SUPER;
    else if (st & (1u << 9)) speed = USB_SPEED_LOW;
    else if (st & (1u << 10)) speed = USB_SPEED_HIGH;
    else speed = USB_SPEED_FULL;
    msleep(10);
    h->child[port] = dev_attach(h->hc, h, port, speed);
    if (!h->child[port]) h->hub_fail[port]++;
}

static void hub_attach(struct usb_dev *h)
{
    bool ss = h->speed >= USB_SPEED_SUPER;
    uint8_t hd[12];
    int r = usb_control(h, USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_DEVICE, USB_REQ_GET_DESCRIPTOR,
                        (uint16_t)((ss ? USB_DT_SS_HUB : USB_DT_HUB) << 8), 0, hd, sizeof hd);
    if (r < 7) {
        printk("usb %s: 허브 설명을 읽지 못했습니다\n", h->name);
        return;
    }
    int ports = hd[2];
    if (ports > MAX_HUB_PORTS) ports = MAX_HUB_PORTS;
    if (h->depth >= 5) {
        printk("usb %s: 허브가 너무 깊이 이어졌습니다\n", h->name);
        return;
    }
    h->hub = true;
    h->hub_ports = ports;
    /* A high-speed hub with a transaction translator per port (protocol 2)
     * starts with one shared translator: its second interface setting turns
     * the per-port ones on.  The controller must be told which it is. */
    h->hub_mtt = false;
    if (h->speed == USB_SPEED_HIGH && h->dd.bDeviceProtocol == 2 &&
        usb_control(h, USB_RECIP_IFACE, USB_REQ_SET_INTERFACE, 1, 0, NULL, 0) >= 0)
        h->hub_mtt = true;
    h->hub_ttt = ss ? 0 : (hd[3] >> 5) & 3;
    uint32_t pwr = hd[5] * 2u;          /* ms from power on to power good */

    /* Tell the controller it is a hub.  From xHCI 1.0 on the hub fields
     * are taken by Configure Endpoint only (Evaluate Context ignores them),
     * and a real controller then refuses addresses behind the hub. */
    memset(h->ictx, 0, 2 * (size_t)h->hc->ctx_size);
    ictx_ctl(h)[1] = 1;
    uint32_t *s = ictx_slot(h);
    memcpy(s, dctx_slot(h), 16);
    s[0] |= 1u << 26;
    if (h->hub_mtt) s[0] |= 1u << 25;
    s[1] = (s[1] & 0x00FFFFFF) | (uint32_t)ports << 24;
    s[2] = (s[2] & ~(3u << 16)) | (uint32_t)h->hub_ttt << 16;
    s[3] = 0;
    uint32_t cmd = h->hc->hci_version > 0x95 ? TRB_CONFIG_EP : TRB_EVAL_CTX;
    r = command(h->hc, (uint32_t)h->ictx_pa, (uint32_t)(h->ictx_pa >> 32), 0,
                TRB_TYPE(cmd) | (uint32_t)h->slot << 24, NULL);
    if (r) printk("usb %s: 컨트롤러에 허브를 알리지 못했습니다 (%d)\n", h->name, r);
    if (ss) usb_control(h, USB_TYPE_CLASS | USB_RECIP_DEVICE, 12 /* SET_HUB_DEPTH */, (uint16_t)h->depth, 0, NULL, 0);

    /* the status-change endpoint */
    const struct usb_endpoint_desc *ep = NULL;
    const uint8_t *comp = NULL;
    for (const uint8_t *p = h->cfg; p + 2 <= h->cfg + h->cfg_len && p[0]; p += p[0]) {
        if (p[1] == USB_DT_ENDPOINT && !ep) ep = (const void *)p;
        else if (p[1] == USB_DT_SS_EP_COMP && ep && !comp) comp = p;
    }
    printk("usb %s: 허브, 포트 %d개\n", h->name, ports);
    for (int i = 1; i <= ports; i++) hub_feature(h, true, HUB_PORT_POWER, i);
    msleep(pwr < 100 ? 100 : pwr);
    if (ep && !usb_open_endpoint(h, ep, comp))
        usb_interrupt_start(h, ep->bEndpointAddress, ep->wMaxPacketSize & 0x7FF ? ep->wMaxPacketSize & 0x7FF : 1,
                            hub_status_report, NULL);
    for (int i = 1; i <= ports; i++) hub_port_check(h, i);
}

/* Changes on any hub's ports, and endpoints that need a reset. */
static void walk_hubs(struct xhci *c, struct usb_dev *d)
{
    if (!d || d->gone) return;
    for (int i = 2; i < 32; i++) {
        struct xep *e = &d->ep[i];
        if (e->needs_reset) {
            e->needs_reset = false;
            if (++e->errors > 20) {
                printk("usb %s: 끝점 %d가 계속 실패해 멈춥니다\n", d->name, i);
                e->fn = NULL;
                continue;
            }
            ep_recover(d, i, true);
            uint64_t fl = spin_lock_irqsave(&c->lock);
            if (e->fn) ep_requeue(d, i);
            spin_unlock_irqrestore(&c->lock, fl);
        }
    }
    if (!d->hub) return;
    uint32_t ch = __atomic_exchange_n(&d->hub_changed, 0, __ATOMIC_SEQ_CST);
    for (int i = 1; i <= d->hub_ports; i++)
        if (ch & (1u << (i - 1))) hub_port_check(d, i);
    for (int i = 1; i <= d->hub_ports; i++) walk_hubs(c, d->child[i]);
}

/* ---- root ports ---- */

static uint32_t portsc(struct xhci *c, int p) { return op32(c, OP_PORTSC(p)); }

static void root_port_check(struct xhci *c, int p)
{
    uint32_t sc = portsc(c, p);
    op_w32(c, OP_PORTSC(p), (sc & PORT_KEEP) | (sc & PORT_CHANGES));     /* acknowledge the changes */
    bool conn = sc & PORT_CCS;
    if (c->root[p] && (!conn || (sc & PORT_CSC))) {
        dev_detach(c->root[p]);
        c->root[p] = NULL;
    }
    if (sc & PORT_CSC) c->port_fail[p] = 0;
    if (!conn || c->root[p] || c->port_fail[p] >= 3) return;

    msleep(50);                         /* debounce */
    sc = portsc(c, p);
    if (!(sc & PORT_CCS)) return;
    if (c->port_major[p] != 3 && !(sc & PORT_PED)) {
        /* USB 2: a reset enables the port and tells the speed */
        op_w32(c, OP_PORTSC(p), (sc & PORT_KEEP) | PORT_PR);
        uint64_t end = now_ms() + 500;
        while (!(portsc(c, p) & PORT_PRC) && now_ms() < end) msleep(5);
        sc = portsc(c, p);
        op_w32(c, OP_PORTSC(p), (sc & PORT_KEEP) | PORT_PRC);
    } else {
        /* USB 3 trains the link itself */
        uint64_t end = now_ms() + 1000;
        while (!((sc = portsc(c, p)) & PORT_PED) && now_ms() < end) msleep(10);
        if (!(sc & PORT_PED)) {
            op_w32(c, OP_PORTSC(p), (sc & PORT_KEEP) | PORT_WPR);
            end = now_ms() + 1000;
            while (!((sc = portsc(c, p)) & PORT_PED) && now_ms() < end) msleep(10);
            op_w32(c, OP_PORTSC(p), (sc & PORT_KEEP) | (sc & PORT_CHANGES));
        }
    }
    sc = portsc(c, p);
    if (!(sc & PORT_PED)) {
        printk("usb %d-%d: 포트를 켜지 못했습니다 (portsc %#x)\n", c->no + 1, p, sc);
        c->port_fail[p]++;
        return;
    }
    int speed = (int)((sc >> 10) & 15);
    msleep(10);                         /* reset recovery */
    c->root[p] = dev_attach(c, NULL, p, speed);
    if (!c->root[p]) c->port_fail[p]++;
}

static void port_thread(void *arg)
{
    struct xhci *c = arg;
    /* at start, every port with something on it */
    for (uint32_t p = 1; p <= c->max_ports && p <= MAX_PORTS; p++)
        if (portsc(c, (int)p) & (PORT_CCS | PORT_CHANGES)) c->port_events |= 1u << p;
    for (;;) {
        uint32_t ev = __atomic_exchange_n(&c->port_events, 0, __ATOMIC_SEQ_CST);
        for (uint32_t p = 1; p <= c->max_ports && p <= MAX_PORTS; p++)
            if (ev & (1u << p)) root_port_check(c, (int)p);
        if (c->hub_events) {
            c->hub_events = false;
            for (uint32_t p = 1; p <= c->max_ports && p <= MAX_PORTS; p++) walk_hubs(c, c->root[p]);
        }
        prepare_to_wait(&c->port_wq, TASK_UNINTERRUPTIBLE);
        if (!c->port_events && !c->hub_events) schedule_timeout(c->irq ? ms_to_ticks(1000) : ms_to_ticks(10));
        finish_wait(&c->port_wq);
        poll_events(c);
    }
}

/* ---- bringing a controller up ---- */

/* Extended capabilities: the firmware's ownership, and which ports are USB 3. */
static void walk_ext_caps(struct xhci *c)
{
    uint32_t off = (cap32(c, CAP_HCCPARAMS1) >> 16) * 4;
    for (int guard = 0; off && guard < 64; guard++) {
        volatile uint32_t *x = (volatile uint32_t *)(c->cap + off);
        uint32_t v = x[0];
        uint8_t id = v & 0xFF;
        if (id == 1) {
            /* USB legacy support: ask the BIOS to let go */
            if (v & (1u << 16)) {
                x[0] = v | (1u << 24);
                uint64_t end = now_ms() + 1000;
                while ((x[0] & (1u << 16)) && now_ms() < end) msleep(10);
                if (x[0] & (1u << 16)) {
                    printk("xhci%d: 펌웨어가 놓아 주지 않아 빼앗습니다\n", c->no);
                    x[0] = (x[0] & ~(1u << 16)) | (1u << 24);
                }
            } else {
                x[0] = v | (1u << 24);
            }
            /* no more SMIs from USB events */
            x[1] = (x[1] & ~0x0000E011u) | 0xE0000000u;
        } else if (id == 2) {
            uint8_t major = (uint8_t)(v >> 24);
            uint32_t d2 = x[2];
            uint32_t first = d2 & 0xFF, count = (d2 >> 8) & 0xFF;
            for (uint32_t p = first; p < first + count && p <= MAX_PORTS; p++) c->port_major[p] = major;
        }
        uint32_t next = (v >> 8) & 0xFF;
        off = next ? off + next * 4 : 0;
    }
}

/* Intel 7, 8 and 9 series chipsets start with their ports on the EHCI
 * controller; they move to xHCI when asked, as Linux does. */
static void intel_switch_ports(struct pci_dev *pci)
{
    if (pci->vendor != 0x8086) return;
    switch (pci->device) {
    case 0x1E31: case 0x8C31: case 0x9C31: case 0x9CB1: case 0x8CB1:
        break;
    default:
        return;
    }
    pci_write32(pci, 0xD8, pci_read32(pci, 0xDC));      /* USB3_PSSEN = USB3PRM */
    pci_write32(pci, 0xD0, pci_read32(pci, 0xD4));      /* XUSB2PR = XUSB2PRM */
}

static int xhci_probe(struct pci_dev *pci)
{
    const char *opt = boot_cmdline_get("usb");
    if (opt && !strncmp(opt, "off", 3)) return -ENODEV;
    uint32_t bar0 = pci->bar[0];
    if (!bar0 || (bar0 & 1)) return -ENODEV;
    paddr_t base = bar0 & ~(paddr_t)0xF;
    if (((bar0 >> 1) & 3) == 2) base |= (paddr_t)pci->bar[1] << 32;
    pci_enable(pci);
    intel_switch_ports(pci);

    struct xhci *c = kzalloc(sizeof *c);
    if (!c) return -ENOMEM;
    c->pci = pci;
    c->no = nhc;
    c->lock = (spinlock_t)SPINLOCK_INIT("xhci");
    mutex_init(&c->cmd_mutex);
    wait_queue_init(&c->wq);
    wait_queue_init(&c->port_wq);
    c->cap = ioremap(base, 0x10000, PTE_CACHE_UC);
    if (!c->cap || cap32(c, CAP_LENGTH) == 0xFFFFFFFF) {
        printk("xhci: %04x:%04x answers nothing\n", pci->vendor, pci->device);
        kfree(c);
        return -ENODEV;
    }
    uint32_t caplen = cap32(c, CAP_LENGTH) & 0xFF, hciver = cap32(c, CAP_LENGTH) >> 16;
    c->op = c->cap + caplen;
    c->rt = c->cap + (cap32(c, CAP_RTSOFF) & ~0x1Fu);
    c->db = (volatile uint32_t *)(c->cap + (cap32(c, CAP_DBOFF) & ~3u));
    uint32_t hcs1 = cap32(c, CAP_HCSPARAMS1), hcs2 = cap32(c, CAP_HCSPARAMS2), hcc1 = cap32(c, CAP_HCCPARAMS1);
    c->hci_version = hciver;
    c->max_slots = hcs1 & 0xFF;
    c->max_ports = hcs1 >> 24;
    if (c->max_slots > 255) c->max_slots = 255;
    c->ctx_size = hcc1 & (1u << 2) ? 64 : 32;

    for (uint32_t p = 1; p <= MAX_PORTS; p++) c->port_major[p] = 2;
    walk_ext_caps(c);

    /* stop and reset */
    op_w32(c, OP_USBCMD, op32(c, OP_USBCMD) & ~CMD_RUN);
    uint64_t end = now_ms() + 1000;
    while (!(op32(c, OP_USBSTS) & STS_HALTED) && now_ms() < end) msleep(1);
    op_w32(c, OP_USBCMD, CMD_RESET);
    end = now_ms() + 1000;
    while ((op32(c, OP_USBCMD) & CMD_RESET || op32(c, OP_USBSTS) & STS_CNR) && now_ms() < end) msleep(1);
    if (op32(c, OP_USBCMD) & CMD_RESET || op32(c, OP_USBSTS) & STS_CNR) {
        printk("xhci%d: 초기화가 끝나지 않습니다; 그냥 둡니다\n", c->no);
        kfree(c);
        return -EIO;
    }

    /* the device context array, with the scratchpad the controller asks for */
    c->dcbaa = dma_page(&c->dcbaa_pa);
    if (!c->dcbaa || !ring_init(&c->cmd)) goto nomem;
    uint32_t nscratch = ((hcs2 >> 21) & 0x1F) << 5 | hcs2 >> 27;
    if (nscratch) {
        paddr_t arr_pa;
        uint64_t *arr = dma_page(&arr_pa);
        if (!arr || nscratch > 512) goto nomem;
        for (uint32_t i = 0; i < nscratch; i++) {
            paddr_t pa;
            if (!dma_page(&pa)) goto nomem;
            arr[i] = pa;
        }
        c->dcbaa[0] = arr_pa;
    }
    op_w32(c, OP_CONFIG, (op32(c, OP_CONFIG) & ~0xFFu) | c->max_slots);
    op_w64(c, OP_DCBAAP, c->dcbaa_pa);
    op_w64(c, OP_CRCR, c->cmd.pa | 1);

    /* one event ring segment */
    paddr_t erst_pa;
    uint64_t *erst = dma_page(&erst_pa);
    void *ev = dma_page(&c->ev_pa);
    if (!erst || !ev) goto nomem;
    c->ev = ev;
    c->ev_cycle = 1;
    erst[0] = c->ev_pa;
    erst[1] = RING_TRBS;
    rt_w32(c, RT_ERSTSZ, 1);
    rt_w64(c, RT_ERDP, c->ev_pa);
    rt_w64(c, RT_ERSTBA, erst_pa);
    rt_w32(c, RT_IMOD, 4000);           /* at most one interrupt per ms */

    c->irq = pci_request_irq(pci, xhci_irq, c) == 0;
    rt_w32(c, RT_IMAN, IMAN_IP | IMAN_IE);
    op_w32(c, OP_USBCMD, CMD_RUN | (c->irq ? CMD_INTE : 0));
    end = now_ms() + 100;
    while ((op32(c, OP_USBSTS) & STS_HALTED) && now_ms() < end) msleep(1);

    /* ports with power control start unpowered */
    if (hcc1 & (1u << 3))
        for (uint32_t p = 1; p <= c->max_ports && p <= MAX_PORTS; p++) {
            uint32_t sc = portsc(c, (int)p);
            if (!(sc & PORT_PP)) op_w32(c, OP_PORTSC(p), (sc & PORT_KEEP) | PORT_PP);
        }

    int usb3 = 0;
    for (uint32_t p = 1; p <= c->max_ports && p <= MAX_PORTS; p++) usb3 += c->port_major[p] == 3;
    printk("xhci%d: %04x:%04x xHCI %x.%02x, 포트 %u개 (USB 3 %d개), 슬롯 %u, irq %s\n", c->no, pci->vendor,
           pci->device, hciver >> 8, hciver & 0xFF, c->max_ports, usb3, c->max_slots,
           c->irq ? "있음" : "없음(10ms마다 살핌)");
    nhc++;
    char name[16];
    snprintf(name, sizeof name, "xhci%d", c->no);
    kthread_run(port_thread, c, kstrdup(name));
    return 0;

nomem:
    printk("xhci%d: 메모리가 모자랍니다\n", c->no);
    op_w32(c, OP_USBCMD, 0);
    return -ENOMEM;
}

static struct pci_driver xhci_driver = {
    .name = "xhci",
    .by_class = true,
    .class_code = 0x0C,
    .subclass = 0x03,
    .prog_if = 0x30,
    .probe = xhci_probe,
};

void xhci_init(void)
{
    pci_register_driver(&xhci_driver);
}
