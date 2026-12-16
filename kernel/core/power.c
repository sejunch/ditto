/*
 * power.c: restarting and powering off the machine.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/power.h>
#include <kernel/serial.h>
#include <kernel/acpi.h>
#include <kernel/printk.h>
#include <arch/cpu.h>
#include <arch/io.h>

static void (*shutdown_fns[8])(void);
static int nshutdown;

void power_on_shutdown(void (*fn)(void))
{
    if (nshutdown < (int)(sizeof shutdown_fns / sizeof shutdown_fns[0])) shutdown_fns[nshutdown++] = fn;
}

void power_shutdown_devices(void)
{
    for (int i = 0; i < nshutdown; i++) shutdown_fns[i]();
}

void machine_reboot(void)
{
    cli();
    acpi_reset();
    /* The keyboard controller's reset line. */
    for (int i = 0; i < 1000 && (inb(0x64) & 2); i++) io_wait();
    outb(0x64, 0xFE);
    for (volatile int i = 0; i < 1000000; i++) { }
    /* Last resort: a triple fault (no IDT, then an exception). */
    static const struct { uint16_t limit; uint64_t base; } __attribute__((packed)) null_idt = { 0, 0 };
    __asm__ volatile("lidt %0; int3" :: "m"(null_idt));
    for (;;) hlt();
}

void machine_poweroff(void)
{
    cli();
    acpi_poweroff();
    printk("power: could not power off; it is now safe to turn the machine off\n");
    for (;;) hlt();
}

void qemu_exit(int code)
{
    cli();
    serial_flush_all();             /* what programs wrote last must not be lost */
    outl(0xF4, (uint32_t)code);
    for (;;) hlt();
}
