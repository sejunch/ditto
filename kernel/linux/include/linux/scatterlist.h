/*
 * linux/scatterlist.h: lists of (page, offset, length) segments and the
 * DMA addresses a device sees them at.  The layout and the chaining are
 * Linux's: page_link holds the page pointer with SG_CHAIN (the entry
 * points at the next array) and SG_END (the last entry) in its low bits.
 * sg_alloc_table() gives one array however long the table (kvmalloc),
 * so its tables never chain; tables a driver chains itself with
 * sg_chain() are followed all the same.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SCATTERLIST_H
#define _LKPI_LINUX_SCATTERLIST_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/bug.h>
#include <linux/mm.h>
#include <asm/page.h>

struct scatterlist {
    unsigned long page_link;
    unsigned int offset;
    unsigned int length;
    dma_addr_t dma_address;
    unsigned int dma_length;
    unsigned int dma_flags;
};

struct sg_table {
    struct scatterlist *sgl;
    unsigned int nents;             /* mapped entries (after dma_map_sgtable) */
    unsigned int orig_nents;        /* entries */
};

struct sg_append_table {
    struct sg_table sgt;
    struct scatterlist *prv;
    unsigned int total_nents;
};

#define SG_CHAIN    0x01UL
#define SG_END      0x02UL
#define SG_PAGE_LINK_MASK (SG_CHAIN | SG_END)
/* The most one entry may cover: what unsigned int length holds, in pages. */
#define SCATTERLIST_MAX_SEGMENT (UINT_MAX & PAGE_MASK)
#define SG_MAX_SINGLE_ALLOC (PAGE_SIZE / sizeof(struct scatterlist))

#define sg_dma_address(sg) ((sg)->dma_address)
#define sg_dma_len(sg)     ((sg)->dma_length)

static inline bool sg_is_chain(const struct scatterlist *sg) { return sg->page_link & SG_CHAIN; }
static inline bool sg_is_last(const struct scatterlist *sg) { return sg->page_link & SG_END; }
static inline struct scatterlist *sg_chain_ptr(const struct scatterlist *sg)
{ return (struct scatterlist *)(sg->page_link & ~SG_PAGE_LINK_MASK); }
static inline struct page *sg_page(const struct scatterlist *sg)
{ return (struct page *)(sg->page_link & ~SG_PAGE_LINK_MASK); }

static inline void sg_assign_page(struct scatterlist *sg, struct page *page)
{
    unsigned long flags = sg->page_link & SG_PAGE_LINK_MASK;
    BUG_ON((unsigned long)page & SG_PAGE_LINK_MASK);
    sg->page_link = flags | (unsigned long)page;
}
static inline void sg_set_page(struct scatterlist *sg, struct page *page, unsigned int len, unsigned int offset)
{
    sg_assign_page(sg, page);
    sg->offset = offset;
    sg->length = len;
}
/* buf in the direct map (kmalloc, pages), as Linux. */
static inline void sg_set_buf(struct scatterlist *sg, const void *buf, unsigned int buflen)
{ sg_set_page(sg, virt_to_page(buf), buflen, offset_in_page(buf)); }
static inline phys_addr_t sg_phys(const struct scatterlist *sg) { return page_to_phys(sg_page(sg)) + sg->offset; }
static inline void *sg_virt(const struct scatterlist *sg) { return (char *)page_address(sg_page(sg)) + sg->offset; }

static inline void sg_mark_end(struct scatterlist *sg) { sg->page_link = (sg->page_link | SG_END) & ~SG_CHAIN; }
static inline void sg_unmark_end(struct scatterlist *sg) { sg->page_link &= ~SG_END; }
static inline void sg_init_marker(struct scatterlist *sgl, unsigned int nents) { sg_mark_end(&sgl[nents - 1]); }
static inline void sg_init_table(struct scatterlist *sgl, unsigned int nents)
{
    memset(sgl, 0, sizeof(*sgl) * nents);
    sg_init_marker(sgl, nents);
}
static inline void sg_init_one(struct scatterlist *sg, const void *buf, unsigned int buflen)
{
    sg_init_table(sg, 1);
    sg_set_buf(sg, buf, buflen);
}
/* The last entry of prv (prv_nents long) becomes a link to sgl. */
static inline void sg_chain(struct scatterlist *prv, unsigned int prv_nents, struct scatterlist *sgl)
{
    struct scatterlist *l = &prv[prv_nents - 1];
    l->offset = 0;
    l->length = 0;
    l->page_link = ((unsigned long)sgl | SG_CHAIN) & ~SG_END;
}

static inline struct scatterlist *sg_next(struct scatterlist *sg)
{
    if (sg_is_last(sg)) return NULL;
    sg++;
    if (sg_is_chain(sg)) sg = sg_chain_ptr(sg);
    return sg;
}
static inline int sg_nents(struct scatterlist *sg)
{
    int n = 0;
    for (; sg; sg = sg_next(sg)) n++;
    return n;
}
struct scatterlist *lkpi_sg_last(struct scatterlist *sgl, unsigned int nents);
#define sg_last lkpi_sg_last

#define for_each_sg(sglist, sg, nr, __i) \
    for (__i = 0, sg = (sglist); __i < (nr); __i++, sg = sg_next(sg))
#define for_each_sgtable_sg(sgt, sg, i) for_each_sg((sgt)->sgl, sg, (sgt)->orig_nents, i)
#define for_each_sgtable_dma_sg(sgt, sg, i) for_each_sg((sgt)->sgl, sg, (sgt)->nents, i)

/* Tables (dma.c).  gfp says how to allocate the array. */
int lkpi_sg_alloc_table(struct sg_table *t, unsigned int nents, gfp_t gfp);
void lkpi_sg_free_table(struct sg_table *t);
int lkpi_sg_alloc_table_from_pages_segment(struct sg_table *t, struct page **pages, unsigned int n_pages,
                                           unsigned int offset, unsigned long size,
                                           unsigned int max_segment, gfp_t gfp);
static inline int sg_alloc_table(struct sg_table *t, unsigned int nents, gfp_t gfp)
{ return lkpi_sg_alloc_table(t, nents, gfp); }
static inline void sg_free_table(struct sg_table *t) { lkpi_sg_free_table(t); }
/* One entry per run of physically contiguous pages (at most max_segment
 * bytes each), offset into the first page, size bytes in all. */
static inline int sg_alloc_table_from_pages_segment(struct sg_table *t, struct page **pages, unsigned int n_pages,
                                                    unsigned int offset, unsigned long size,
                                                    unsigned int max_segment, gfp_t gfp)
{ return lkpi_sg_alloc_table_from_pages_segment(t, pages, n_pages, offset, size, max_segment, gfp); }
static inline int sg_alloc_table_from_pages(struct sg_table *t, struct page **pages, unsigned int n_pages,
                                            unsigned int offset, unsigned long size, gfp_t gfp)
{ return lkpi_sg_alloc_table_from_pages_segment(t, pages, n_pages, offset, size, SCATTERLIST_MAX_SEGMENT, gfp); }
size_t lkpi_sg_copy_buffer(struct scatterlist *sgl, unsigned int nents, void *buf, size_t buflen,
                           off_t skip, bool to_buffer);
static inline size_t sg_copy_from_buffer(struct scatterlist *sgl, unsigned int nents, const void *buf, size_t buflen)
{ return lkpi_sg_copy_buffer(sgl, nents, (void *)buf, buflen, 0, false); }
static inline size_t sg_copy_to_buffer(struct scatterlist *sgl, unsigned int nents, void *buf, size_t buflen)
{ return lkpi_sg_copy_buffer(sgl, nents, buf, buflen, 0, true); }
static inline size_t sg_pcopy_to_buffer(struct scatterlist *sgl, unsigned int nents, void *buf, size_t buflen, off_t skip)
{ return lkpi_sg_copy_buffer(sgl, nents, buf, buflen, skip, true); }
static inline size_t sg_pcopy_from_buffer(struct scatterlist *sgl, unsigned int nents, const void *buf, size_t buflen, off_t skip)
{ return lkpi_sg_copy_buffer(sgl, nents, (void *)buf, buflen, skip, false); }

/* Page iterators: every page of the entries, and every page of the DMA
 * segments (the two differ only after merging, which never happens here). */
struct sg_page_iter {
    struct scatterlist *sg;
    unsigned int sg_pgoffset;       /* page index within sg */
    unsigned int __nents;
    int __pg_advance;
};
struct sg_dma_page_iter { struct sg_page_iter base; };

static inline unsigned int lkpi_sg_page_count(const struct scatterlist *sg)
{ return (unsigned int)PAGE_ALIGN(sg->offset + sg->length) >> PAGE_SHIFT; }
static inline unsigned int lkpi_sg_dma_page_count(const struct scatterlist *sg)
{ return (unsigned int)PAGE_ALIGN(sg->offset + sg_dma_len(sg)) >> PAGE_SHIFT; }
static inline void __sg_page_iter_start(struct sg_page_iter *it, struct scatterlist *sglist,
                                        unsigned int nents, unsigned long pgoffset)
{
    it->__pg_advance = 0;
    it->__nents = nents;
    it->sg = sglist;
    it->sg_pgoffset = (unsigned int)pgoffset;
}
static inline bool __sg_page_iter_next(struct sg_page_iter *it)
{
    if (!it->__nents || !it->sg) return false;
    it->sg_pgoffset += it->__pg_advance;
    it->__pg_advance = 1;
    while (it->sg_pgoffset >= lkpi_sg_page_count(it->sg)) {
        it->sg_pgoffset -= lkpi_sg_page_count(it->sg);
        it->sg = sg_next(it->sg);
        if (!--it->__nents || !it->sg) return false;
    }
    return true;
}
static inline bool __sg_page_iter_dma_next(struct sg_dma_page_iter *dit)
{
    struct sg_page_iter *it = &dit->base;
    if (!it->__nents || !it->sg) return false;
    it->sg_pgoffset += it->__pg_advance;
    it->__pg_advance = 1;
    while (it->sg_pgoffset >= lkpi_sg_dma_page_count(it->sg)) {
        it->sg_pgoffset -= lkpi_sg_dma_page_count(it->sg);
        it->sg = sg_next(it->sg);
        if (!--it->__nents || !it->sg) return false;
    }
    return true;
}
static inline struct page *sg_page_iter_page(struct sg_page_iter *it)
{ return pfn_to_page(page_to_pfn(sg_page(it->sg)) + it->sg_pgoffset); }
static inline dma_addr_t sg_page_iter_dma_address(struct sg_dma_page_iter *dit)
{ return sg_dma_address(dit->base.sg) + ((dma_addr_t)dit->base.sg_pgoffset << PAGE_SHIFT); }
#define for_each_sg_page(sglist, piter, nents, pgoffset) \
    for (__sg_page_iter_start((piter), (sglist), (nents), (pgoffset)); __sg_page_iter_next(piter);)
#define for_each_sg_dma_page(sglist, dma_iter, dma_nents, pgoffset) \
    for (__sg_page_iter_start(&(dma_iter)->base, sglist, dma_nents, pgoffset); __sg_page_iter_dma_next(dma_iter);)
#define for_each_sgtable_page(sgt, piter, pgoffset) for_each_sg_page((sgt)->sgl, piter, (sgt)->orig_nents, pgoffset)
#define for_each_sgtable_dma_page(sgt, dma_iter, pgoffset) for_each_sg_dma_page((sgt)->sgl, dma_iter, (sgt)->nents, pgoffset)
#endif
