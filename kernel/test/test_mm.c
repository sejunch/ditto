/* Unit tests: physical allocator, kmalloc.  SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/pmm.h>
#include <kernel/slab.h>
#include <kernel/mm.h>
#include <kernel/printk.h>
#include <lib/string.h>

KTEST(pmm_alloc_free_restores_counts)
{
    struct pmm_stats before, after;
    pmm_get_stats(&before);
    struct page *pages[64];
    for (int i = 0; i < 64; i++) {
        pages[i] = alloc_pages((unsigned)(i % 4), GFP_ZERO);
        KEXPECT(pages[i] != NULL);
        uint8_t *p = page_address(pages[i]);
        KEXPECT(p[0] == 0 && p[(PAGE_SIZE << (i % 4)) - 1] == 0);
        memset(p, 0xAA, PAGE_SIZE << (i % 4));
    }
    for (int i = 0; i < 64; i++) free_pages(pages[i], (unsigned)(i % 4));
    pmm_get_stats(&after);
    KEXPECT_EQ(after.free_pages, before.free_pages);
}

KTEST(pmm_freed_page_is_reused_first)
{
    /* The deck property: a freed (warm) page goes to the front. */
    struct page *a = alloc_pages(0, 0);
    struct page *b = alloc_pages(0, 0);
    KEXPECT(a && b);
    free_pages(b, 0);
    struct page *c = alloc_pages(0, 0);
    KEXPECT(c == b);
    free_pages(c, 0);
    free_pages(a, 0);
}

KTEST(pmm_dma32_below_4g)
{
    struct page *p = alloc_pages(2, GFP_DMA32);
    KEXPECT(p != NULL);
    KEXPECT(page_to_phys(p) + (4 * PAGE_SIZE) <= (4ULL << 30));
    KEXPECT(IS_ALIGNED(page_to_phys(p), 4 * PAGE_SIZE));
    free_pages(p, 2);
}

KTEST(kmalloc_sizes)
{
    static const size_t sizes[] = { 1, 8, 16, 17, 100, 200, 1000, 2048, 2049, 5000, 70000 };
    void *ptrs[ARRAY_SIZE(sizes)];
    for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
        ptrs[i] = kmalloc(sizes[i]);
        KEXPECT(ptrs[i] != NULL);
        KEXPECT(ksize(ptrs[i]) >= sizes[i]);
        memset(ptrs[i], (int)i, sizes[i]);
    }
    for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
        uint8_t *p = ptrs[i];
        KEXPECT(p[0] == i && p[sizes[i] - 1] == i);
        kfree(ptrs[i]);
    }
}

KTEST(kmalloc_many_small)
{
    enum { N = 2000 };
    void **v = kmalloc(N * sizeof(void *));
    KEXPECT(v != NULL);
    for (int i = 0; i < N; i++) {
        v[i] = kmalloc(48);
        KEXPECT(v[i] != NULL);
        *(int *)v[i] = i;
    }
    for (int i = 0; i < N; i++) KEXPECT_EQ(*(int *)v[i], i);
    for (int i = 0; i < N; i += 2) kfree(v[i]);
    for (int i = 1; i < N; i += 2) kfree(v[i]);
    kfree(v);
}

KTEST(krealloc_keeps_data)
{
    char *p = kmalloc(10);
    strlcpy(p, "keep me", 10);
    p = krealloc(p, 5000);
    KEXPECT(p != NULL);
    KEXPECT_STREQ(p, "keep me");
    kfree(p);
}
