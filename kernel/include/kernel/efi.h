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
void efivarfs_register(void);

#endif
