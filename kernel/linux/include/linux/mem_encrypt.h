/* linux/mem_encrypt.h: memory encryption (SME, TDX): never active
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_MEM_ENCRYPT_H
#define _LKPI_LINUX_MEM_ENCRYPT_H
#include <linux/types.h>
static inline bool mem_encrypt_active(void) { return false; }
#endif
