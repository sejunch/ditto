/* linux/pm_domain.h: power domains: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_PM_DOMAIN_H
#define _LKPI_LINUX_PM_DOMAIN_H
#include <linux/device.h>
static inline int dev_pm_domain_attach(struct device *d, bool on) { (void)d; (void)on; return 0; }
static inline void dev_pm_domain_detach(struct device *d, bool off) { (void)d; (void)off; }
#endif
