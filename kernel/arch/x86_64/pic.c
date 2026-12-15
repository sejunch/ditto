/*
 * pic.c: the legacy 8259 pair.
 *
 * Even when the I/O APIC is used, the PICs must be remapped away from the
 * exception vectors and masked, because a spurious IRQ7/IRQ15 can still
 * be delivered.  Without an I/O APIC they are the interrupt controller.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/apic.h>
#include <arch/io.h>
#include <arch/trap.h>

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

static uint16_t mask = 0xFFFF;

static void write_mask(void)
{
    outb(PIC1_DATA, (uint8_t)mask);
    outb(PIC2_DATA, (uint8_t)(mask >> 8));
}

void pic_init(void)
{
    outb(PIC1_CMD, 0x11); io_wait();        /* ICW1: init, expect ICW4 */
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DATA, VEC_IRQ0); io_wait();   /* ICW2: vector offsets */
    outb(PIC2_DATA, VEC_IRQ0 + 8); io_wait();
    outb(PIC1_DATA, 4); io_wait();          /* ICW3: slave on IRQ2 */
    outb(PIC2_DATA, 2); io_wait();
    outb(PIC1_DATA, 1); io_wait();          /* ICW4: 8086 mode */
    outb(PIC2_DATA, 1); io_wait();
    mask = 0xFFFF & ~(1u << 2);             /* cascade line stays open */
    write_mask();
}

void pic_mask(uint8_t irq, bool masked)
{
    if (irq > 15) return;
    if (masked) mask |= (uint16_t)(1u << irq);
    else mask &= (uint16_t)~(1u << irq);
    write_mask();
}

void pic_eoi(uint8_t irq)
{
    if (irq >= 8) outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

void pic_disable(void)
{
    mask = 0xFFFF;
    write_mask();
}
