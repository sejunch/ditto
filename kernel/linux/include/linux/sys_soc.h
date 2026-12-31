/* linux/sys_soc.h: SoC identification: not a SoC, nothing matches
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_SYS_SOC_H
#define _LKPI_LINUX_SYS_SOC_H
#include <linux/types.h>
struct soc_device_attribute { const char *machine; const char *family; const char *revision; const char *serial_number; const char *soc_id; const void *data; };
static inline const struct soc_device_attribute *soc_device_match(const struct soc_device_attribute *m) { (void)m; return NULL; }
#endif
