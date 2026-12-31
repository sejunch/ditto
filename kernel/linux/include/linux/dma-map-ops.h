/*
 * linux/dma-map-ops.h: the per-device DMA operations.  Every device uses
 * dma-direct, which Linux says with no operations at all: get_dma_ops()
 * is NULL, as on a Linux PC without an IOMMU.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_DMA_MAP_OPS_H
#define _LKPI_LINUX_DMA_MAP_OPS_H
#include <linux/dma-mapping.h>

struct dma_map_ops {
    void *(*alloc)(struct device *dev, size_t size, dma_addr_t *handle, gfp_t gfp, unsigned long attrs);
    void (*free)(struct device *dev, size_t size, void *cpu, dma_addr_t handle, unsigned long attrs);
    dma_addr_t (*map_page)(struct device *dev, struct page *page, unsigned long offset, size_t size,
                           enum dma_data_direction dir, unsigned long attrs);
    void (*unmap_page)(struct device *dev, dma_addr_t a, size_t size, enum dma_data_direction dir, unsigned long attrs);
    int (*map_sg)(struct device *dev, struct scatterlist *sg, int nents, enum dma_data_direction dir, unsigned long attrs);
    void (*unmap_sg)(struct device *dev, struct scatterlist *sg, int nents, enum dma_data_direction dir, unsigned long attrs);
    dma_addr_t (*map_resource)(struct device *dev, phys_addr_t pa, size_t size, enum dma_data_direction dir, unsigned long attrs);
    void (*unmap_resource)(struct device *dev, dma_addr_t a, size_t size, enum dma_data_direction dir, unsigned long attrs);
    u64 (*get_required_mask)(struct device *dev);
};
static inline const struct dma_map_ops *get_dma_ops(struct device *dev) { (void)dev; return NULL; }
static inline void set_dma_ops(struct device *dev, const struct dma_map_ops *ops) { (void)dev; (void)ops; }
static inline bool dma_is_direct(const struct dma_map_ops *ops) { return ops == NULL; }
#endif
