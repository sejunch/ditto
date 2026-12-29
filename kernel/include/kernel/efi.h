/*
 * efi.h: UEFI runtime services (kernel/core/efi.c), for the firmware's
 * variables; efivarfs shows them at /sys/firmware/efi/efivars.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_EFI_H
#define KERNEL_EFI_H

#include <kernel/types.h>

/* Take the runtime services the UEFI loader handed over (efi_rt=), once
 * the page allocator works; nothing when there are none. */
void efi_init(void);
bool efi_runtime(void);
/* An exception from the kernel: true if it came from the firmware inside a
 * runtime services call, which is then abandoned (idt.c calls this first). */
struct trap_frame;
bool efi_fault(struct trap_frame *f);
void efivarfs_register(void);

#endif
