/* linux/iommu.h: there is no IOMMU (DMA addresses are physical), so no
 * device has a domain.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_IOMMU_H
#define _LKPI_LINUX_IOMMU_H
#include <linux/types.h>
#include <linux/device.h>
#define __IOMMU_DOMAIN_PAGING   (1U << 0)
#define __IOMMU_DOMAIN_DMA_API  (1U << 1)
#define __IOMMU_DOMAIN_PT       (1U << 2)
#define IOMMU_DOMAIN_IDENTITY   __IOMMU_DOMAIN_PT
#define IOMMU_DOMAIN_DMA        (__IOMMU_DOMAIN_PAGING | __IOMMU_DOMAIN_DMA_API)
struct iommu_domain { unsigned type; };
static inline struct iommu_domain *iommu_get_domain_for_dev(struct device *dev) { (void)dev; return NULL; }
static inline bool device_iommu_mapped(struct device *dev) { (void)dev; return false; }
static inline bool iommu_present_lkpi(void) { return false; }
#endif
