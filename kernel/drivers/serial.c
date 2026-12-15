/*
 * serial.c: 16550-compatible UART (COM1).
 *
 * COM1 is the kernel's most reliable console: QEMU connects it to stdio
 * in tests, and on real hardware it is the port of last resort when the
 * screen is not working.  Output is polled; input arrives by interrupt
 * once the tty layer asks for it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/serial.h>
#include <arch/io.h>

enum {
    UART_DATA = 0,  /* RBR/THR, or divisor low with DLAB */
    UART_IER  = 1,  /* interrupt enable, or divisor high with DLAB */
    UART_FCR  = 2,  /* FIFO control (write) */
    UART_LCR  = 3,  /* line control */
    UART_MCR  = 4,  /* modem control */
    UART_LSR  = 5,  /* line status */
    UART_SCR  = 7,  /* scratch */
};

#define LSR_DATA_READY 0x01
#define LSR_THR_EMPTY  0x20

static bool present[4];

static int slot(uint16_t port)
{
    switch (port) {
    case 0x3F8: return 0;
    case 0x2F8: return 1;
    case 0x3E8: return 2;
    default: return 3;
    }
}

bool serial_init(uint16_t port)
{
    /* Probe: a UART keeps what is written to its scratch register. */
    outb(port + UART_SCR, 0xA5);
    if (inb(port + UART_SCR) != 0xA5) return false;

    outb(port + UART_IER, 0x00);    /* no interrupts yet */
    outb(port + UART_LCR, 0x80);    /* DLAB on */
    outb(port + UART_DATA, 0x01);   /* divisor 1 = 115200 baud */
    outb(port + UART_IER, 0x00);
    outb(port + UART_LCR, 0x03);    /* 8 data bits, no parity, 1 stop */
    outb(port + UART_FCR, 0xC7);    /* FIFOs on, cleared, 14-byte trigger */
    outb(port + UART_MCR, 0x0B);    /* DTR, RTS, OUT2 (routes the IRQ) */

    /* Loopback self-test; some real chips are absent but echo scratch. */
    outb(port + UART_MCR, 0x1E);
    outb(port + UART_DATA, 0xAE);
    if (inb(port + UART_DATA) != 0xAE) return false;
    outb(port + UART_MCR, 0x0B);

    present[slot(port)] = true;
    return true;
}

void serial_putc(uint16_t port, char c)
{
    if (!present[slot(port)]) return;
    /* Bounded wait, so a wedged UART cannot hang the kernel. */
    for (int i = 0; i < 100000 && !(inb(port + UART_LSR) & LSR_THR_EMPTY); i++)
        __asm__ volatile("pause");
    outb(port + UART_DATA, (uint8_t)c);
}

void serial_write(uint16_t port, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n') serial_putc(port, '\r');
        serial_putc(port, s[i]);
    }
}

int serial_getc_nowait(uint16_t port)
{
    if (!present[slot(port)]) return -1;
    if (!(inb(port + UART_LSR) & LSR_DATA_READY)) return -1;
    return inb(port + UART_DATA);
}

void serial_enable_rx_irq(uint16_t port)
{
    if (present[slot(port)]) outb(port + UART_IER, 0x01);
}
