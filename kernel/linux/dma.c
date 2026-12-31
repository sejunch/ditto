/*
 * dma.c: the linuxkpi's DMA mapping and scatterlists (see
 * linux/dma-mapping.h): DMA addresses are physical addresses, checked
 * against the device's masks; coherent memory is pages below the
 * coherent mask.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/dma-mapping.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/mm.h>

/* ---- streaming mappings ---- */

static u64 dev_mask(struct device *dev)
{
    return dev && dev->dma_mask ? *dev->dma_mask : DMA_BIT_MASK(32);
}

/* [pa, pa + size) as the device sees it, or DMA_MAPPING_ERROR when some of
 * it lies past the mask: no bounce buffers, the driver must allocate
 * where its device can reach. */
dma_addr_t lkpi_dma_map_phys(struct device *dev, phys_addr_t pa, size_t size, enum dma_data_direction dir)
{
    if (WARN_ON_ONCE(!valid_dma_direction(dir))) return DMA_MAPPING_ERROR;
    u64 end;
    if (!size || __builtin_add_overflow(pa, size - 1, &end) || end > dev_mask(dev)) {
        printk(KERN_WARNING "linuxkpi: %s: DMA to %#llx+%#zx is past the mask %#llx\n",
               dev_name(dev), (unsigned long long)pa, size, (unsigned long long)dev_mask(dev));
        return DMA_MAPPING_ERROR;
    }
    return pa;
}

/* Every entry at its own address (dma-direct does not merge); the
 * count mapped, or 0 if any lies past the mask. */
int lkpi_dma_map_sg(struct device *dev, struct scatterlist *sgl, int nents, enum dma_data_direction dir)
{
    struct scatterlist *sg;
    int i;
    for_each_sg(sgl, sg, nents, i) {
        dma_addr_t a = lkpi_dma_map_phys(dev, sg_phys(sg), sg->length, dir);
        if (a == DMA_MAPPING_ERROR) return 0;
        sg->dma_address = a;
        sg->dma_length = sg->length;
    }
    return nents;
}

/* ---- coherent memory ---- */

void *lkpi_dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *handle, gfp_t gfp)
{
    (void)gfp;                      /* zeroed always, as Linux */
    if (!size) return NULL;
    int order = get_order(size);
    u64 mask = dev ? dev->coherent_dma_mask : DMA_BIT_MASK(32);
    if (!mask) mask = DMA_BIT_MASK(32);
    struct page *p = mask == DMA_BIT_MASK(64) ? lkpi_os_alloc_pages((unsigned)order, LKPI_OS_ZERO) :
                     lkpi_os_alloc_pages_below((unsigned)order, LKPI_OS_ZERO, mask + 1);
    if (!p) {
        printk(KERN_WARNING "linuxkpi: %s: no coherent memory of %zu bytes below %#llx\n",
               dev_name(dev), size, (unsigned long long)mask);
        return NULL;
    }
    *handle = page_to_phys(p);
    return page_address(p);
}

void lkpi_dma_free_coherent(struct device *dev, size_t size, void *cpu, dma_addr_t handle)
{
    (void)dev;
    if (!cpu) return;
    WARN_ON(virt_to_phys(cpu) != handle);
    lkpi_os_free_pages(virt_to_page(cpu), (unsigned)get_order(size));
}

/* ---- scatterlists ---- */

struct scatterlist *lkpi_sg_last(struct scatterlist *sgl, unsigned int nents)
{
    struct scatterlist *sg, *ret = NULL;
    unsigned int i;
    for_each_sg(sgl, sg, nents, i) ret = sg;
    return ret;
}

int lkpi_sg_alloc_table(struct sg_table *t, unsigned int nents, gfp_t gfp)
{
    memset(t, 0, sizeof *t);
    if (!nents) return -EINVAL;
    t->sgl = kvmalloc_array(nents, sizeof *t->sgl, gfp & ~__GFP_ZERO);
    if (!t->sgl) return -ENOMEM;
    sg_init_table(t->sgl, nents);
    t->nents = t->orig_nents = nents;
    return 0;
}

void lkpi_sg_free_table(struct sg_table *t)
{
    kvfree(t->sgl);
    t->sgl = NULL;
    t->nents = t->orig_nents = 0;
}

static bool pages_follow(struct page *a, struct page *b) { return page_to_pfn(a) + 1 == page_to_pfn(b); }

int lkpi_sg_alloc_table_from_pages_segment(struct sg_table *t, struct page **pages, unsigned int n_pages,
                                           unsigned int offset, unsigned long size,
                                           unsigned int max_segment, gfp_t gfp)
{
    memset(t, 0, sizeof *t);
    max_segment = ALIGN_DOWN(max_segment, PAGE_SIZE);
    if (!n_pages || !max_segment || offset >= PAGE_SIZE ||
        size > ((unsigned long)n_pages << PAGE_SHIFT) - offset)
        return -EINVAL;
    /* Count the runs, then fill them in. */
    unsigned int chunks = 0;
    for (unsigned int i = 0; i < n_pages;) {
        unsigned long len = 0;
        unsigned int j = i;
        do {
            len += PAGE_SIZE;
            j++;
        } while (j < n_pages && pages_follow(pages[j - 1], pages[j]) && len + PAGE_SIZE <= max_segment);
        chunks++;
        i = j;
    }
    int r = lkpi_sg_alloc_table(t, chunks, gfp);
    if (r) return r;
    struct scatterlist *sg = t->sgl;
    unsigned long left = size;
    for (unsigned int i = 0; i < n_pages;) {
        unsigned long len = 0;
        unsigned int j = i;
        do {
            len += PAGE_SIZE;
            j++;
        } while (j < n_pages && pages_follow(pages[j - 1], pages[j]) && len + PAGE_SIZE <= max_segment);
        unsigned int off = i == 0 ? offset : 0;
        unsigned long n = min(len - off, left);
        sg_set_page(sg, pages[i], (unsigned int)n, off);
        left -= n;
        sg = sg_next(sg);
        i = j;
    }
    return 0;
}

/* Copy between a linear buffer and the entries' pages, from skip bytes in. */
size_t lkpi_sg_copy_buffer(struct scatterlist *sgl, unsigned int nents, void *buf, size_t buflen,
                           off_t skip, bool to_buffer)
{
    struct scatterlist *sg;
    unsigned int i;
    size_t done = 0;
    for_each_sg(sgl, sg, nents, i) {
        if (done == buflen) break;
        size_t len = sg->length;
        if ((size_t)skip >= len) { skip -= (off_t)len; continue; }
        size_t n = min(len - (size_t)skip, buflen - done);
        char *p = (char *)sg_virt(sg) + skip;
        if (to_buffer) memcpy((char *)buf + done, p, n);
        else memcpy(p, (char *)buf + done, n);
        done += n;
        skip = 0;
    }
    return done;
}
