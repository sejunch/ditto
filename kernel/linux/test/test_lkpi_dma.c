/*
 * Unit tests for the linuxkpi's DMA layer: masks, coherent memory below
 * a mask, streaming mappings and their refusal past the mask, and
 * scatterlists (tables over contiguous and scattered pages, segment
 * limits, chaining, copying, page iterators, mapping a table).
 * The edu device's DMA engine is in test_lkpi_pci.c.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/dma-mapping.h>
#include <linux/dma-map-ops.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/gfp.h>

/* A device as a bus would set one up: a streaming mask and segment limits. */
struct fake_dev {
    struct device dev;
    u64 mask;
    struct device_dma_parameters parms;
};

static void fake_init(struct fake_dev *f)
{
    memset(f, 0, sizeof *f);
    f->dev.init_name = "lkpi-dma-test";
    f->dev.dma_mask = &f->mask;
    f->dev.dma_parms = &f->parms;
    f->mask = DMA_BIT_MASK(32);
    f->dev.coherent_dma_mask = DMA_BIT_MASK(32);
}

KTEST(lkpi_dma_masks)
{
    struct fake_dev f;
    fake_init(&f);
    KEXPECT(get_dma_ops(&f.dev) == NULL && dma_is_direct(get_dma_ops(&f.dev)));
    KEXPECT_EQ(dma_set_mask_and_coherent(&f.dev, DMA_BIT_MASK(64)), 0);
    KEXPECT_EQ(dma_get_mask(&f.dev), ~0ULL);
    KEXPECT_EQ(f.dev.coherent_dma_mask, ~0ULL);
    KEXPECT_EQ(dma_set_mask(&f.dev, DMA_BIT_MASK(20)), -EIO);   /* below ZONE_DMA */
    KEXPECT_EQ(dma_get_mask(&f.dev), ~0ULL);
    KEXPECT_EQ(dma_set_coherent_mask(&f.dev, DMA_BIT_MASK(32)), 0);
    KEXPECT_EQ(DMA_BIT_MASK(32), 0xffffffffULL);
    KEXPECT_EQ(DMA_BIT_MASK(0), 0);
    /* a device with no streaming mask refuses one */
    struct device bare = { .init_name = "bare" };
    KEXPECT_EQ(dma_set_mask(&bare, DMA_BIT_MASK(32)), -EIO);
    KEXPECT_EQ(dma_set_max_seg_size(&bare, SZ_1M), -EIO);
    KEXPECT_EQ(dma_get_max_seg_size(&bare), SZ_64K);
    KEXPECT_EQ(dma_get_max_seg_size(&f.dev), SZ_64K);
    KEXPECT_EQ(dma_set_max_seg_size(&f.dev, UINT_MAX), 0);
    KEXPECT_EQ(dma_get_max_seg_size(&f.dev), UINT_MAX);
    KEXPECT(dma_get_required_mask(&f.dev) >= DMA_BIT_MASK(24));
}

KTEST(lkpi_dma_coherent)
{
    struct fake_dev f;
    fake_init(&f);
    const u64 masks[] = { DMA_BIT_MASK(64), DMA_BIT_MASK(32), DMA_BIT_MASK(30), DMA_BIT_MASK(28) };
    for (unsigned m = 0; m < ARRAY_SIZE(masks); m++) {
        KEXPECT_EQ(dma_set_mask_and_coherent(&f.dev, masks[m]), 0);
        const size_t sizes[] = { 1, PAGE_SIZE, 3 * PAGE_SIZE + 5, 64 * 1024 };
        for (unsigned s = 0; s < ARRAY_SIZE(sizes); s++) {
            dma_addr_t h = 0;
            u8 *p = dma_alloc_coherent(&f.dev, sizes[s], &h, GFP_KERNEL);
            KEXPECT(p != NULL);
            if (!p) continue;
            KEXPECT(PAGE_ALIGNED(p) && PAGE_ALIGNED(h));
            KEXPECT_EQ(h, virt_to_phys(p));
            KEXPECT(h + PAGE_ALIGN(sizes[s]) - 1 <= masks[m]);
            KEXPECT(memchr_inv(p, 0, PAGE_ALIGN(sizes[s])) == NULL);
            memset(p, 0xa5, sizes[s]);
            dma_free_coherent(&f.dev, sizes[s], p, h);
        }
    }
    /* many at once under 28 bits: none may stray past the mask */
    KEXPECT_EQ(dma_set_coherent_mask(&f.dev, DMA_BIT_MASK(28)), 0);
    void *v[32];
    dma_addr_t hs[32];
    for (int i = 0; i < 32; i++) {
        v[i] = dma_alloc_attrs(&f.dev, 2 * PAGE_SIZE, &hs[i], GFP_KERNEL, 0);
        KEXPECT(v[i] != NULL && hs[i] + 2 * PAGE_SIZE <= (1ULL << 28));
    }
    for (int i = 0; i < 32; i++)
        if (v[i]) dma_free_attrs(&f.dev, 2 * PAGE_SIZE, v[i], hs[i], 0);
}

KTEST(lkpi_dma_streaming)
{
    struct fake_dev f;
    fake_init(&f);
    char *buf = kmalloc(512, GFP_KERNEL);
    KEXPECT(buf != NULL);
    if (!buf) return;
    dma_addr_t a = dma_map_single(&f.dev, buf, 512, DMA_TO_DEVICE);
    if (virt_to_phys(buf) + 511 <= DMA_BIT_MASK(32)) {
        KEXPECT(!dma_mapping_error(&f.dev, a));
        KEXPECT_EQ(a, virt_to_phys(buf));
    } else {
        KEXPECT(dma_mapping_error(&f.dev, a));
    }
    dma_sync_single_for_device(&f.dev, a, 512, DMA_TO_DEVICE);
    dma_sync_single_for_cpu(&f.dev, a, 512, DMA_TO_DEVICE);
    dma_unmap_single(&f.dev, a, 512, DMA_TO_DEVICE);
    kfree(buf);

    struct page *pg = alloc_pages(GFP_KERNEL | __GFP_DMA32, 1);
    KEXPECT(pg != NULL);
    if (pg) {
        a = dma_map_page(&f.dev, pg, 100, PAGE_SIZE, DMA_BIDIRECTIONAL);
        KEXPECT(!dma_mapping_error(&f.dev, a));
        KEXPECT_EQ(a, page_to_phys(pg) + 100);
        dma_unmap_page(&f.dev, a, PAGE_SIZE, DMA_BIDIRECTIONAL);
        __free_pages(pg, 1);
    }
    /* past the mask: an error, never a truncated address */
    a = dma_map_resource(&f.dev, 0x100000000ULL, PAGE_SIZE, DMA_BIDIRECTIONAL, 0);
    KEXPECT(dma_mapping_error(&f.dev, a));
    a = dma_map_resource(&f.dev, 0xfffff000ULL, 2 * PAGE_SIZE, DMA_BIDIRECTIONAL, 0);
    KEXPECT(dma_mapping_error(&f.dev, a));
    KEXPECT_EQ(dma_map_resource(&f.dev, 0xfebf0000ULL, PAGE_SIZE, DMA_BIDIRECTIONAL, 0), 0xfebf0000ULL);
    KEXPECT_EQ(dma_set_mask(&f.dev, DMA_BIT_MASK(64)), 0);
    KEXPECT_EQ(dma_map_resource(&f.dev, 0x100000000ULL, PAGE_SIZE, DMA_BIDIRECTIONAL, 0), 0x100000000ULL);
    KEXPECT(dma_mapping_error(&f.dev, dma_map_resource(&f.dev, ~0ULL - 10, 100, DMA_TO_DEVICE, 0)));
}

/* n pages no two of which are neighbours: every other page of a block. */
static struct page *scattered(struct page **out, unsigned n)
{
    struct page *block = alloc_pages(GFP_KERNEL, 5);   /* 32 pages */
    if (!block) return NULL;
    for (unsigned i = 0; i < n; i++) out[i] = pfn_to_page(page_to_pfn(block) + 2 * i + 1);
    return block;
}

KTEST(lkpi_sg_tables)
{
    struct page *pages[16];
    struct page *block = scattered(pages, 16);
    KEXPECT(block != NULL);
    if (!block) return;
    struct sg_table t;
    struct scatterlist *sg;
    unsigned int i;

    /* scattered pages: one entry each */
    KEXPECT_EQ(sg_alloc_table_from_pages(&t, pages, 16, 0, 16 * PAGE_SIZE, GFP_KERNEL), 0);
    KEXPECT_EQ(t.orig_nents, 16);
    KEXPECT_EQ(sg_nents(t.sgl), 16);
    for_each_sgtable_sg(&t, sg, i) {
        KEXPECT(sg_page(sg) == pages[i]);
        KEXPECT_EQ(sg->length, PAGE_SIZE);
        KEXPECT_EQ(sg->offset, 0);
    }
    KEXPECT(sg_is_last(sg_last(t.sgl, t.orig_nents)));
    struct fake_dev f;
    fake_init(&f);
    KEXPECT_EQ(dma_set_mask(&f.dev, DMA_BIT_MASK(64)), 0);
    KEXPECT_EQ(dma_map_sgtable(&f.dev, &t, DMA_BIDIRECTIONAL, 0), 0);
    KEXPECT_EQ(t.nents, 16);
    for_each_sgtable_dma_sg(&t, sg, i) {
        KEXPECT_EQ(sg_dma_address(sg), page_to_phys(pages[i]));
        KEXPECT_EQ(sg_dma_len(sg), PAGE_SIZE);
    }
    struct sg_dma_page_iter dit;
    unsigned int n = 0;
    for_each_sgtable_dma_page(&t, &dit, 0) {
        KEXPECT_EQ(sg_page_iter_dma_address(&dit), page_to_phys(pages[n]));
        n++;
    }
    KEXPECT_EQ(n, 16);
    dma_sync_sgtable_for_device(&f.dev, &t, DMA_BIDIRECTIONAL);
    dma_unmap_sgtable(&f.dev, &t, DMA_BIDIRECTIONAL, 0);
    sg_free_table(&t);
    KEXPECT(t.sgl == NULL);

    /* contiguous runs, an offset and a short tail */
    struct page *run[8];
    for (i = 0; i < 4; i++) run[i] = pfn_to_page(page_to_pfn(block) + 20 + i);     /* 4 together */
    run[4] = pages[0];                                                              /* alone */
    for (i = 5; i < 8; i++) run[i] = pfn_to_page(page_to_pfn(block) + 24 + i);     /* 3 together */
    unsigned long size = 8 * PAGE_SIZE - 300 - 1000;
    KEXPECT_EQ(sg_alloc_table_from_pages(&t, run, 8, 300, size, GFP_KERNEL), 0);
    KEXPECT_EQ(t.orig_nents, 3);
    unsigned long total = 0;
    for_each_sgtable_sg(&t, sg, i) total += sg->length;
    KEXPECT_EQ(total, size);
    KEXPECT_EQ(t.sgl[0].offset, 300);
    KEXPECT_EQ(t.sgl[0].length, 4 * PAGE_SIZE - 300);
    KEXPECT(sg_page(&t.sgl[1]) == pages[0]);
    KEXPECT_EQ(t.sgl[2].length, 3 * PAGE_SIZE - 1000);
    struct sg_page_iter it;
    n = 0;
    for_each_sgtable_page(&t, &it, 0) {
        KEXPECT(sg_page_iter_page(&it) == run[n]);
        n++;
    }
    KEXPECT_EQ(n, 8);
    /* copying through it */
    char *lin = kmalloc(size, GFP_KERNEL);
    char *back = kzalloc(size, GFP_KERNEL);
    KEXPECT(lin && back);
    if (lin && back) {
        for (unsigned long b = 0; b < size; b++) lin[b] = (char)(b * 7 + 3);
        KEXPECT_EQ(sg_copy_from_buffer(t.sgl, t.orig_nents, lin, size), size);
        KEXPECT_EQ(((char *)page_address(run[4]))[5], lin[4 * PAGE_SIZE - 300 + 5]);
        KEXPECT_EQ(sg_copy_to_buffer(t.sgl, t.orig_nents, back, size), size);
        KEXPECT(memcmp(lin, back, size) == 0);
        KEXPECT_EQ(sg_pcopy_to_buffer(t.sgl, t.orig_nents, back, 10, 4 * PAGE_SIZE - 300), 10);
        KEXPECT(memcmp(back, lin + 4 * PAGE_SIZE - 300, 10) == 0);
    }
    kfree(lin);
    kfree(back);
    sg_free_table(&t);

    /* a segment limit splits runs */
    KEXPECT_EQ(sg_alloc_table_from_pages_segment(&t, run, 4, 0, 4 * PAGE_SIZE, 2 * PAGE_SIZE, GFP_KERNEL), 0);
    KEXPECT_EQ(t.orig_nents, 2);
    KEXPECT_EQ(t.sgl[1].length, 2 * PAGE_SIZE);
    KEXPECT(sg_page(&t.sgl[1]) == run[2]);
    sg_free_table(&t);
    KEXPECT_EQ(sg_alloc_table_from_pages(&t, run, 2, 0, 3 * PAGE_SIZE, GFP_KERNEL), -EINVAL);
    KEXPECT_EQ(sg_alloc_table(&t, 0, GFP_KERNEL), -EINVAL);

    /* a big table is one array (kvmalloc) */
    KEXPECT_EQ(sg_alloc_table(&t, 5000, GFP_KERNEL), 0);
    KEXPECT_EQ(sg_nents(t.sgl), 5000);
    sg_free_table(&t);

    /* hand-chained arrays, as a driver may build them */
    struct scatterlist a[3], b[2];
    sg_init_table(a, 3);
    sg_init_table(b, 2);
    sg_set_page(&a[0], pages[1], 100, 0);
    sg_set_page(&a[1], pages[2], 200, 8);
    sg_chain(a, 3, b);
    sg_set_page(&b[0], pages[3], 300, 0);
    sg_init_one(&b[1], page_address(pages[4]) + 16, 400);
    sg_mark_end(&b[1]);
    KEXPECT(sg_is_chain(&a[2]) && !sg_is_last(&a[2]));
    KEXPECT_EQ(sg_nents(a), 4);
    unsigned int lens = 0;
    for_each_sg(a, sg, 4, i) lens += sg->length;
    KEXPECT_EQ(lens, 1000);
    KEXPECT(sg_next(&a[1]) == &b[0]);
    KEXPECT(sg_next(&b[1]) == NULL);
    KEXPECT_EQ(sg_phys(&b[1]), page_to_phys(pages[4]) + 16);
    KEXPECT(sg_virt(&b[1]) == page_address(pages[4]) + 16);
    KEXPECT_EQ(dma_map_sg(&f.dev, a, 4, DMA_TO_DEVICE), 4);
    KEXPECT_EQ(sg_dma_address(&b[0]), page_to_phys(pages[3]));
    dma_unmap_sg(&f.dev, a, 4, DMA_TO_DEVICE);
    /* a mask that cannot reach one entry fails the whole list */
    f.mask = DMA_BIT_MASK(24);
    if (page_to_phys(pages[1]) >= (1u << 24)) KEXPECT_EQ(dma_map_sg(&f.dev, a, 4, DMA_TO_DEVICE), 0);

    __free_pages(block, 5);
}
