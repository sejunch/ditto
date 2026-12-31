/* linux/efi.h: efi_enabled: only EFI_BOOT is known (the bridge asks how Ditto booted); no runtime services
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_EFI_H
#define _LKPI_LINUX_EFI_H
#include <linux/types.h>
#include <lkpi/os.h>
#define EFI_BOOT 0
#define EFI_CONFIG_TABLES 2
#define EFI_RUNTIME_SERVICES 3
#define EFI_MEMMAP 4
#define EFI_64BIT 5
static inline bool efi_enabled(int feature) { return feature == EFI_BOOT && lkpi_os_efi_boot(); }
#endif
