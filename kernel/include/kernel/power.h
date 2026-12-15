/* power.h: restart and power off.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_POWER_H
#define KERNEL_POWER_H

__attribute__((noreturn)) void machine_reboot(void);
__attribute__((noreturn)) void machine_poweroff(void);
/* Leave QEMU through its isa-debug-exit device; the host sees (code << 1) | 1.
 * Only meaningful for automated runs (`ktest`, `panic=exit`). */
__attribute__((noreturn)) void qemu_exit(int code);

#endif
