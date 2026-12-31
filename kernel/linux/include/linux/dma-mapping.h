/*
 * linux/dma-mapping.h: DMA addresses for devices.
 *
 * Ditto runs without an IOMMU, and x86 keeps DMA coherent with the CPU's
 * caches, so this is Linux's dma-direct with nothing in between: a DMA
 * address is the physical address, mapping only checks it against the
 * device's mask (there are no bounce buffers: a buffer the device cannot
 * reach fails with DMA_MAPPING_ERROR), unmapping does nothing and the
 * sync calls are barriers.  dma_alloc_coherent() takes whole pages
 * below the coherent mask, zeroed and write-back cached.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_DMA_MAPPING_H
#define _LKPI_LINUX_DMA_MAPPING_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/err.h>
#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/dma-direction.h>
#include <linux/scatterlist.h>
#include <linux/mm.h>
#include <linux/sizes.h>
#include <asm/barrier.h>

#define DMA_BIT_MASK(n) (((n) >= 64) ? ~0ULL : ((1ULL << ((n) & 63)) - 1))
#define DMA_MAPPING_ERROR (~(dma_addr_t)0)

/* Attributes: accepted and, with no IOMMU and coherent caches, all moot. */
#define DMA_ATTR_WEAK_ORDERING      (1UL << 1)
#define DMA_ATTR_WRITE_COMBINE      (1UL << 2)
#define DMA_ATTR_NO_KERNEL_MAPPING  (1UL << 4)
#define DMA_ATTR_SKIP_CPU_SYNC      (1UL << 5)
#define DMA_ATTR_FORCE_CONTIGUOUS   (1UL << 6)
#define DMA_ATTR_ALLOC_SINGLE_PAGES (1UL << 7)
#define DMA_ATTR_NO_WARN            (1UL << 8)
#define DMA_ATTR_PRIVILEGED         (1UL << 9)

/* The lowest mask a device may set: Linux's ZONE_DMA (16 MiB). */
#define LKPI_DMA_MIN_MASK DMA_BIT_MASK(24)

static inline int dma_supported(struct device *dev, u64 mask) { (void)dev; return mask >= LKPI_DMA_MIN_MASK; }
static inline int dma_set_mask(struct device *dev, u64 mask)
{
    if (!dev->dma_mask || !dma_supported(dev, mask)) return -EIO;
    *dev->dma_mask = mask;
    return 0;
}
static inline int dma_set_coherent_mask(struct device *dev, u64 mask)
{
    if (!dma_supported(dev, mask)) return -EIO;
    dev->coherent_dma_mask = mask;
    return 0;
}
static inline int dma_set_mask_and_coherent(struct device *dev, u64 mask)
{
    int r = dma_set_mask(dev, mask);
    if (!r) dma_set_coherent_mask(dev, mask);
    return r;
}
static inline int dma_coerce_mask_and_coherent(struct device *dev, u64 mask)
{
    dev->dma_mask = &dev->coherent_dma_mask;
    return dma_set_mask_and_coherent(dev, mask);
}
static inline u64 dma_get_mask(struct device *dev)
{ return dev && dev->dma_mask && *dev->dma_mask ? *dev->dma_mask : DMA_BIT_MASK(32); }
static inline u64 dma_get_required_mask(struct device *dev)
{ (void)dev; return DMA_BIT_MASK(fls64(((u64)lkpi_os_total_pages() << PAGE_SHIFT) - 1)); }
static inline bool dma_addressing_limited(struct device *dev)
{ return dma_get_mask(dev) < dma_get_required_mask(dev); }
static inline size_t dma_max_mapping_size(struct device *dev) { (void)dev; return SIZE_MAX; }
static inline size_t dma_opt_mapping_size(struct device *dev) { (void)dev; return SIZE_MAX; }
static inline bool dma_need_sync(struct device *dev, dma_addr_t a) { (void)dev; (void)a; return false; }

/* Segment limits (dma_parms): 64 KiB unless the driver sets them, as Linux. */
static inline unsigned int dma_get_max_seg_size(struct device *dev)
{ return dev->dma_parms && dev->dma_parms->max_segment_size ? dev->dma_parms->max_segment_size : SZ_64K; }
static inline int dma_set_max_seg_size(struct device *dev, unsigned int size)
{
    if (!dev->dma_parms) return -EIO;
    dev->dma_parms->max_segment_size = size;
    return 0;
}
static inline unsigned long dma_get_seg_boundary(struct device *dev)
{ return dev->dma_parms && dev->dma_parms->segment_boundary_mask ? dev->dma_parms->segment_boundary_mask : ~0UL; }
static inline int dma_set_seg_boundary(struct device *dev, unsigned long mask)
{
    if (!dev->dma_parms) return -EIO;
    dev->dma_parms->segment_boundary_mask = mask;
    return 0;
}

/* Streaming mappings (dma.c). */
dma_addr_t lkpi_dma_map_phys(struct device *dev, phys_addr_t pa, size_t size, enum dma_data_direction dir);
int lkpi_dma_map_sg(struct device *dev, struct scatterlist *sg, int nents, enum dma_data_direction dir);

static inline int dma_mapping_error(struct device *dev, dma_addr_t a) { (void)dev; return a == DMA_MAPPING_ERROR ? -ENOMEM : 0; }

static inline dma_addr_t dma_map_page_attrs(struct device *dev, struct page *page, size_t offset,
                                            size_t size, enum dma_data_direction dir, unsigned long attrs)
{ (void)attrs; return lkpi_dma_map_phys(dev, page_to_phys(page) + offset, size, dir); }
static inline dma_addr_t dma_map_page(struct device *dev, struct page *page, size_t offset,
                                      size_t size, enum dma_data_direction dir)
{ return dma_map_page_attrs(dev, page, offset, size, dir, 0); }
static inline void dma_unmap_page_attrs(struct device *dev, dma_addr_t a, size_t size,
                                        enum dma_data_direction dir, unsigned long attrs)
{ (void)dev; (void)a; (void)size; (void)dir; (void)attrs; }
static inline void dma_unmap_page(struct device *dev, dma_addr_t a, size_t size, enum dma_data_direction dir)
{ (void)dev; (void)a; (void)size; (void)dir; }
/* ptr must be in the direct map (kmalloc, pages), as Linux requires. */
static inline dma_addr_t dma_map_single_attrs(struct device *dev, void *ptr, size_t size,
                                              enum dma_data_direction dir, unsigned long attrs)
{
    (void)attrs;
    if (WARN_ON_ONCE(is_vmalloc_addr(ptr))) return DMA_MAPPING_ERROR;
    return lkpi_dma_map_phys(dev, virt_to_phys(ptr), size, dir);
}
static inline dma_addr_t dma_map_single(struct device *dev, void *ptr, size_t size, enum dma_data_direction dir)
{ return dma_map_single_attrs(dev, ptr, size, dir, 0); }
static inline void dma_unmap_single_attrs(struct device *dev, dma_addr_t a, size_t size,
                                          enum dma_data_direction dir, unsigned long attrs)
{ (void)dev; (void)a; (void)size; (void)dir; (void)attrs; }
static inline void dma_unmap_single(struct device *dev, dma_addr_t a, size_t size, enum dma_data_direction dir)
{ (void)dev; (void)a; (void)size; (void)dir; }
/* Another device's MMIO (peer-to-peer): its bus address, as dma-direct. */
static inline dma_addr_t dma_map_resource(struct device *dev, phys_addr_t pa, size_t size,
                                          enum dma_data_direction dir, unsigned long attrs)
{ (void)attrs; return lkpi_dma_map_phys(dev, pa, size, dir); }
static inline void dma_unmap_resource(struct device *dev, dma_addr_t a, size_t size,
                                      enum dma_data_direction dir, unsigned long attrs)
{ (void)dev; (void)a; (void)size; (void)dir; (void)attrs; }

static inline int dma_map_sg_attrs(struct device *dev, struct scatterlist *sg, int nents,
                                   enum dma_data_direction dir, unsigned long attrs)
{ (void)attrs; return lkpi_dma_map_sg(dev, sg, nents, dir); }
#define dma_map_sg(d, s, n, r) dma_map_sg_attrs(d, s, n, r, 0)
static inline void dma_unmap_sg_attrs(struct device *dev, struct scatterlist *sg, int nents,
                                      enum dma_data_direction dir, unsigned long attrs)
{ (void)dev; (void)sg; (void)nents; (void)dir; (void)attrs; }
#define dma_unmap_sg(d, s, n, r) dma_unmap_sg_attrs(d, s, n, r, 0)
/* The table's nents becomes the count of mapped entries; 0 or -errno. */
static inline int dma_map_sgtable(struct device *dev, struct sg_table *sgt,
                                  enum dma_data_direction dir, unsigned long attrs)
{
    int n = dma_map_sg_attrs(dev, sgt->sgl, sgt->orig_nents, dir, attrs);
    if (n <= 0) return -EIO;
    sgt->nents = n;
    return 0;
}
static inline void dma_unmap_sgtable(struct device *dev, struct sg_table *sgt,
                                     enum dma_data_direction dir, unsigned long attrs)
{ dma_unmap_sg_attrs(dev, sgt->sgl, sgt->orig_nents, dir, attrs); }

/* Caches are coherent with DMA: a sync only orders the CPU's accesses
 * against the device's (writes before handing a buffer over, reads after
 * getting it back). */
static inline void lkpi_dma_sync(enum dma_data_direction dir, bool for_device)
{
    (void)dir;
    if (for_device) wmb(); else rmb();
}
static inline void dma_sync_single_for_cpu(struct device *dev, dma_addr_t a, size_t size, enum dma_data_direction dir)
{ (void)dev; (void)a; (void)size; lkpi_dma_sync(dir, false); }
static inline void dma_sync_single_for_device(struct device *dev, dma_addr_t a, size_t size, enum dma_data_direction dir)
{ (void)dev; (void)a; (void)size; lkpi_dma_sync(dir, true); }
static inline void dma_sync_single_range_for_cpu(struct device *dev, dma_addr_t a, unsigned long off, size_t size, enum dma_data_direction dir)
{ (void)dev; (void)a; (void)off; (void)size; lkpi_dma_sync(dir, false); }
static inline void dma_sync_single_range_for_device(struct device *dev, dma_addr_t a, unsigned long off, size_t size, enum dma_data_direction dir)
{ (void)dev; (void)a; (void)off; (void)size; lkpi_dma_sync(dir, true); }
static inline void dma_sync_sg_for_cpu(struct device *dev, struct scatterlist *sg, int nents, enum dma_data_direction dir)
{ (void)dev; (void)sg; (void)nents; lkpi_dma_sync(dir, false); }
static inline void dma_sync_sg_for_device(struct device *dev, struct scatterlist *sg, int nents, enum dma_data_direction dir)
{ (void)dev; (void)sg; (void)nents; lkpi_dma_sync(dir, true); }
static inline void dma_sync_sgtable_for_cpu(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir)
{ dma_sync_sg_for_cpu(dev, sgt->sgl, sgt->orig_nents, dir); }
static inline void dma_sync_sgtable_for_device(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir)
{ dma_sync_sg_for_device(dev, sgt->sgl, sgt->orig_nents, dir); }

/* Coherent memory (dma.c): pages below the coherent mask. */
void *lkpi_dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *handle, gfp_t gfp);
void lkpi_dma_free_coherent(struct device *dev, size_t size, void *cpu, dma_addr_t handle);
static inline void *dma_alloc_attrs(struct device *dev, size_t size, dma_addr_t *handle, gfp_t gfp, unsigned long attrs)
{ (void)attrs; return lkpi_dma_alloc_coherent(dev, size, handle, gfp); }
static inline void dma_free_attrs(struct device *dev, size_t size, void *cpu, dma_addr_t handle, unsigned long attrs)
{ (void)attrs; lkpi_dma_free_coherent(dev, size, cpu, handle); }
static inline void *dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *handle, gfp_t gfp)
{ return lkpi_dma_alloc_coherent(dev, size, handle, gfp); }
static inline void dma_free_coherent(struct device *dev, size_t size, void *cpu, dma_addr_t handle)
{ lkpi_dma_free_coherent(dev, size, cpu, handle); }
#define dma_zalloc_coherent dma_alloc_coherent
#endif
