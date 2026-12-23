/*
 * serial.c: 16550-compatible UARTs (COM1..COM4) as /dev/ttyS0..3.
 *
 * Two kinds of output share a port:
 *
 *   - the kernel console (printk) writes by polling, so it works with
 *     interrupts off and in a panic;
 *   - the tty queues output in a ring that the transmit interrupt drains
 *     16 bytes (one FIFO) at a time, so a writer does not spin while
 *     115200 baud trickles out.
 *
 * Before printk writes it drains the ring by polling, which keeps the
 * order on the wire the same as the order things happened: a kernel
 * message never jumps ahead of program output written before it.
 *
 * Input arrives by the receive interrupt and goes straight to the line
 * discipline, which runs in interrupt context.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/serial.h>
#include <kernel/irq.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/tty.h>
#include <kernel/vfs.h>
#include <arch/io.h>
#include <arch/cpu.h>
#include <lib/format.h>

enum {
    UART_DATA = 0,  /* RBR/THR, or divisor low with DLAB */
    UART_IER  = 1,  /* interrupt enable, or divisor high with DLAB */
    UART_IIR  = 2,  /* interrupt identification (read) */
    UART_FCR  = 2,  /* FIFO control (write) */
    UART_LCR  = 3,  /* line control */
    UART_MCR  = 4,  /* modem control */
    UART_LSR  = 5,  /* line status */
    UART_MSR  = 6,  /* modem status */
    UART_SCR  = 7,  /* scratch */
};

#define LSR_DATA_READY 0x01
#define LSR_THR_EMPTY  0x20
#define LSR_TX_IDLE    0x40
#define IER_RX         0x01
#define IER_TX         0x02
#define UART_FIFO      16

#define TX_RING 4096

struct uart {
    uint16_t port;
    uint8_t irq;
    bool present;
    spinlock_t lock;
    uint8_t ier;
    uint8_t lcr;
    uint32_t tx_head, tx_tail;
    uint8_t tx[TX_RING];
    struct tty *tty;
};

static struct uart uarts[4] = {
    { .port = 0x3F8, .irq = 4, .lock = SPINLOCK_INIT("ttyS0") },
    { .port = 0x2F8, .irq = 3, .lock = SPINLOCK_INIT("ttyS1") },
    { .port = 0x3E8, .irq = 4, .lock = SPINLOCK_INIT("ttyS2") },
    { .port = 0x2E8, .irq = 3, .lock = SPINLOCK_INIT("ttyS3") },
};

static struct uart *uart_of(uint16_t port)
{
    for (int i = 0; i < 4; i++)
        if (uarts[i].port == port) return &uarts[i];
    return NULL;
}

static void set_divisor(struct uart *u, uint16_t div, uint8_t lcr)
{
    outb(u->port + UART_LCR, 0x80 | lcr);       /* DLAB on */
    outb(u->port + UART_DATA, div & 0xFF);
    outb(u->port + UART_IER, div >> 8);
    outb(u->port + UART_LCR, lcr);
    outb(u->port + UART_IER, u->ier);
    u->lcr = lcr;
}

bool serial_init(uint16_t port)
{
    struct uart *u = uart_of(port);
    if (!u) return false;
    /* Probe: a UART keeps what is written to its scratch register. */
    outb(port + UART_SCR, 0xA5);
    if (inb(port + UART_SCR) != 0xA5) return false;

    u->ier = 0;
    set_divisor(u, 1, 0x03);        /* 115200 baud, 8 data bits, no parity, 1 stop */
    outb(port + UART_FCR, 0xC7);    /* FIFOs on, cleared, 14-byte trigger */
    outb(port + UART_MCR, 0x0B);    /* DTR, RTS, OUT2 (routes the IRQ) */

    /* Loopback self-test; some real chips are absent but echo scratch. */
    outb(port + UART_MCR, 0x1E);
    outb(port + UART_DATA, 0xAE);
    if (inb(port + UART_DATA) != 0xAE) return false;
    outb(port + UART_MCR, 0x0B);

    u->present = true;
    return true;
}

static void put_polled(struct uart *u, uint8_t c)
{
    /* Bounded wait, so a wedged UART cannot hang the kernel. */
    for (int i = 0; i < 100000 && !(inb(u->port + UART_LSR) & LSR_THR_EMPTY); i++)
        __asm__ volatile("pause");
    outb(u->port + UART_DATA, c);
}

/* Drain the tty ring by polling.  u->lock held. */
static void drain_polled(struct uart *u)
{
    while (u->tx_tail != u->tx_head) put_polled(u, u->tx[u->tx_tail++ % TX_RING]);
}

void serial_putc(uint16_t port, char c)
{
    struct uart *u = uart_of(port);
    if (!u || !u->present) return;
    uint64_t f = spin_lock_irqsave(&u->lock);
    drain_polled(u);
    put_polled(u, (uint8_t)c);
    spin_unlock_irqrestore(&u->lock, f);
}

void serial_write(uint16_t port, const char *s, size_t n)
{
    struct uart *u = uart_of(port);
    if (!u || !u->present) return;
    uint64_t f = spin_lock_irqsave(&u->lock);
    drain_polled(u);
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n') put_polled(u, '\r');
        put_polled(u, (uint8_t)s[i]);
    }
    spin_unlock_irqrestore(&u->lock, f);
}

int serial_getc_nowait(uint16_t port)
{
    struct uart *u = uart_of(port);
    if (!u || !u->present) return -1;
    if (!(inb(port + UART_LSR) & LSR_DATA_READY)) return -1;
    return inb(port + UART_DATA);
}

void serial_flush_all(void)
{
    for (int i = 0; i < 4; i++) {
        struct uart *u = &uarts[i];
        if (!u->present) continue;
        /* trylock: a panic may have interrupted the lock's holder. */
        uint64_t f = irq_save();
        if (spin_trylock(&u->lock)) {
            drain_polled(u);
            spin_unlock(&u->lock);
        }
        irq_restore(f);
    }
}

void serial_break_locks(void)
{
    for (int i = 0; i < 4; i++) uarts[i].lock = (spinlock_t)SPINLOCK_INIT("ttyS");
}

/* Fill the transmit FIFO from the ring; keep the transmit interrupt on
 * while there is more.  u->lock held. */
static void tx_fill(struct uart *u)
{
    if (inb(u->port + UART_LSR) & LSR_THR_EMPTY)
        for (int i = 0; i < UART_FIFO && u->tx_tail != u->tx_head; i++)
            outb(u->port + UART_DATA, u->tx[u->tx_tail++ % TX_RING]);
    uint8_t ier = u->tx_tail != u->tx_head ? (u->ier | IER_TX) : (u->ier & ~IER_TX);
    if (ier != u->ier) {
        u->ier = ier;
        outb(u->port + UART_IER, ier);
    }
}

static void uart_irq(void *ctx)
{
    struct uart *u = ctx;
    bool wake = false;
    for (int loops = 0; loops < 256; loops++) {
        uint8_t iir = inb(u->port + UART_IIR);
        if (iir & 1) break;                     /* nothing pending */
        switch (iir & 0x0E) {
        case 0x06:                              /* line status */
            inb(u->port + UART_LSR);
            break;
        case 0x04:                              /* received data */
        case 0x0C: {                            /* character timeout */
            uint8_t rx[64];
            size_t n = 0;
            while (n < sizeof rx && (inb(u->port + UART_LSR) & LSR_DATA_READY))
                rx[n++] = inb(u->port + UART_DATA);
            if (n && u->tty) tty_receive(u->tty, rx, n);
            break;
        }
        case 0x02: {                            /* transmitter empty */
            uint64_t f = spin_lock_irqsave(&u->lock);
            tx_fill(u);
            wake = u->tx_head - u->tx_tail < TX_RING / 2;
            spin_unlock_irqrestore(&u->lock, f);
            break;
        }
        default:                                /* modem status */
            inb(u->port + UART_MSR);
            break;
        }
    }
    if (wake && u->tty) tty_wakeup(u->tty);
}

/* ---- tty driver ---- */

static size_t uart_write(struct tty *t, const uint8_t *s, size_t n)
{
    struct uart *u = t->driver_data;
    spin_lock(&u->lock);
    size_t room = TX_RING - (u->tx_head - u->tx_tail);
    if (n > room) n = room;
    for (size_t i = 0; i < n; i++) u->tx[u->tx_head++ % TX_RING] = s[i];
    tx_fill(u);
    spin_unlock(&u->lock);
    return n;
}

static size_t uart_write_room(struct tty *t)
{
    struct uart *u = t->driver_data;
    return TX_RING - (u->tx_head - u->tx_tail);
}

static size_t uart_chars_in_buffer(struct tty *t)
{
    struct uart *u = t->driver_data;
    /* Sending goes on from here too, so a wait for the output to drain
     * (tcdrain, TCSETSW) ends even when the transmitter's interrupt does
     * not come. */
    uint64_t f = spin_lock_irqsave(&u->lock);
    tx_fill(u);
    size_t n = u->tx_head - u->tx_tail;
    spin_unlock_irqrestore(&u->lock, f);
    if (!(inb(u->port + UART_LSR) & LSR_TX_IDLE)) n++;
    return n;
}

static void uart_flush_output(struct tty *t)
{
    struct uart *u = t->driver_data;
    spin_lock(&u->lock);
    u->tx_tail = u->tx_head;
    spin_unlock(&u->lock);
}

static void uart_set_termios(struct tty *t, const struct termios_k *old)
{
    struct uart *u = t->driver_data;
    uint32_t c = t->termios.c_cflag;
    if (((c ^ old->c_cflag) & (CBAUD | CSIZE | CSTOPB | PARENB | PARODD)) == 0) return;
    uint32_t speed = t->ospeed ? t->ospeed : 115200;
    uint16_t div = (uint16_t)(115200 / speed);
    if (!div) div = 1;
    uint8_t lcr = (c & CSIZE) == CS7 ? 0x02 : 0x03;
    if (c & CSTOPB) lcr |= 0x04;
    if (c & PARENB) lcr |= (c & PARODD) ? 0x08 : 0x18;
    uint64_t f = spin_lock_irqsave(&u->lock);
    drain_polled(u);
    set_divisor(u, div, lcr);
    spin_unlock_irqrestore(&u->lock, f);
}

static const struct tty_ops uart_ops = {
    .write = uart_write,
    .write_room = uart_write_room,
    .chars_in_buffer = uart_chars_in_buffer,
    .flush_output = uart_flush_output,
    .set_termios = uart_set_termios,
};

void serial_tty_init(void)
{
    for (int i = 0; i < 4; i++) {
        struct uart *u = &uarts[i];
        if (i > 0 && !u->present) serial_init(u->port);
        if (!u->present) continue;
        struct tty *t = kzalloc(sizeof *t);
        if (!t) continue;
        char name[8];
        snprintf(name, sizeof name, "ttyS%d", i);
        tty_init(t, name, MKDEV(TTY_MAJOR, TTYS_MINOR_BASE + i), &uart_ops);
        t->driver_data = u;
        t->termios.c_cflag = B115200 | CS8 | CREAD | HUPCL | CLOCAL;
        t->ispeed = t->ospeed = 115200;
        u->tty = t;
        tty_register(t);
        if (irq_request_isa(u->irq, uart_irq, u, t->name) < 0) {
            printk("%s: no interrupt, input disabled\n", name);
            continue;
        }
        /* Discard what arrived before anyone listened, then take input
         * by interrupt. */
        while (inb(u->port + UART_LSR) & LSR_DATA_READY) inb(u->port + UART_DATA);
        uint64_t f = spin_lock_irqsave(&u->lock);
        u->ier |= IER_RX;
        outb(u->port + UART_IER, u->ier);
        spin_unlock_irqrestore(&u->lock, f);
        printk("%s: 16550 at %#x, IRQ %u\n", name, u->port, u->irq);
    }
}
