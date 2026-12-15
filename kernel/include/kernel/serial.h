/* serial.h: 16550 UART driver.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_SERIAL_H
#define KERNEL_SERIAL_H

#include <kernel/types.h>

#define COM1 0x3F8

bool serial_init(uint16_t port);
void serial_putc(uint16_t port, char c);
/* Kernel console output: polled, after whatever the tty queued. */
void serial_write(uint16_t port, const char *s, size_t n);
int serial_getc_nowait(uint16_t port);   /* -1 if nothing waiting */
/* Push queued tty output out by polling (before leaving QEMU, in panic). */
void serial_flush_all(void);
/* Panic: forget who held the port locks (they will never let go). */
void serial_break_locks(void);

#endif
