/*
 * Unit tests for the linuxkpi's cache modes: the PAT as Ditto programs
 * it, set_memory_wc/uc/wb and set_pages_array_* on the direct map
 * (splitting its large pages; the neighbours keep their mode), and vmap
 * with write-combining and uncached protections, checked by the memory
 * type the page-table entry selects in the CPU's PAT.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/highmem.h>
#include <asm/pgtable.h>
#include <asm/set_memory.h>
#include <asm/cacheflush.h>
#include <asm/tlbflush.h>

/* PAT memory types. */
#define MT_UC  0
#define MT_WC  1
#define MT_WB  6
#define MT_UCM 7    /* UC- */

static int mtype(const void *va) { return lkpi_os_cache_type(va, NULL); }

static bool run_is(const void *va, int pages, int type)
{
    for (int i = 0; i < pages; i++)
        if (mtype((const char *)va + i * PAGE_SIZE) != type) return false;
    return true;
}

KTEST(lkpi_cache_set_memory)
{
    /* the direct map and the kernel image are write-back */
    void *k = kmalloc(64, GFP_KERNEL);
    KEXPECT_EQ(mtype(k), MT_WB);
    kfree(k);
    static const int in_image = 1;
    KEXPECT_EQ(mtype(&in_image), MT_WB);

    /* 8 pages; the middle 4 change, those around them stay write-back */
    struct page *p = alloc_pages(GFP_KERNEL, 3);
    KEXPECT(p != NULL);
    if (!p) return;
    char *va = page_address(p);
    memset(va, 0x3c, 8 * PAGE_SIZE);
    unsigned long mid = (unsigned long)va + 2 * PAGE_SIZE;
    KEXPECT_EQ(set_memory_wc(mid, 4), 0);
    KEXPECT(run_is((void *)mid, 4, MT_WC));
    KEXPECT(run_is(va, 2, MT_WB) && run_is(va + 6 * PAGE_SIZE, 2, MT_WB));
    u64 pte = 0;
    KEXPECT_EQ(lkpi_os_cache_type((void *)mid, &pte), MT_WC);
    KEXPECT_EQ(pte & _PAGE_CACHE_MASK, _PAGE_PWT);           /* PAT entry 1 */
    KEXPECT(memchr_inv(va, 0x3c, 8 * PAGE_SIZE) == NULL);    /* contents kept */
    memset((void *)mid, 0x5a, 4 * PAGE_SIZE);
    wmb();
    KEXPECT(memchr_inv((void *)mid, 0x5a, 4 * PAGE_SIZE) == NULL);
    KEXPECT_EQ(set_memory_uc(mid, 4), 0);
    KEXPECT(run_is((void *)mid, 4, MT_UC));
    lkpi_os_cache_type((void *)mid, &pte);
    KEXPECT_EQ(pte & _PAGE_CACHE_MASK, _PAGE_PWT | _PAGE_PCD);
    KEXPECT(memchr_inv((void *)mid, 0x5a, 4 * PAGE_SIZE) == NULL);
    KEXPECT_EQ(set_memory_wb(mid, 4), 0);
    KEXPECT(run_is(va, 8, MT_WB));
    lkpi_os_cache_type((void *)mid, &pte);
    KEXPECT_EQ(pte & _PAGE_CACHE_MASK, 0);
    KEXPECT_EQ(set_pages_wc(p, 1), 0);
    KEXPECT_EQ(mtype(va), MT_WC);
    KEXPECT_EQ(set_pages_wb(p, 1), 0);
    KEXPECT_EQ(mtype(va), MT_WB);

    /* refused: not page-aligned, outside the direct map */
    KEXPECT_EQ(set_memory_wc(mid + 1, 1), -EINVAL);
    KEXPECT_EQ(set_memory_wc(0x1000, 1), -EINVAL);
    KEXPECT_EQ(set_memory_wc(mid, 0), 0);
    __free_pages(p, 3);
}

KTEST(lkpi_cache_pages_array)
{
    struct page *block = alloc_pages(GFP_KERNEL, 4);
    KEXPECT(block != NULL);
    if (!block) return;
    struct page *pages[8];
    for (int i = 0; i < 8; i++) pages[i] = pfn_to_page(page_to_pfn(block) + 2 * i);
    KEXPECT_EQ(set_pages_array_uc(pages, 8), 0);
    for (int i = 0; i < 8; i++) {
        KEXPECT_EQ(mtype(page_address(pages[i])), MT_UC);
        KEXPECT_EQ(mtype((char *)page_address(pages[i]) + PAGE_SIZE), MT_WB);
    }
    KEXPECT_EQ(set_pages_array_wc(pages, 8), 0);
    KEXPECT_EQ(mtype(page_address(pages[7])), MT_WC);
    KEXPECT_EQ(set_pages_array_wb(pages, 8), 0);
    for (int i = 0; i < 16; i++) KEXPECT_EQ(mtype((char *)page_address(block) + i * PAGE_SIZE), MT_WB);
    __free_pages(block, 4);
}

KTEST(lkpi_cache_vmap)
{
    struct page *pages[6];
    int got = 0;
    for (; got < 6; got++) {
        pages[got] = alloc_page(GFP_KERNEL | __GFP_ZERO);
        if (!pages[got]) break;
    }
    KEXPECT_EQ(got, 6);
    if (got < 6) goto out;

    /* write-back: one virtual range over scattered pages */
    char *v = vmap(pages, 6, VM_MAP, PAGE_KERNEL);
    KEXPECT(v != NULL && is_vmalloc_addr(v));
    if (v) {
        KEXPECT(run_is(v, 6, MT_WB));
        for (int i = 0; i < 6; i++) {
            KEXPECT(vmalloc_to_page(v + i * PAGE_SIZE) == pages[i]);
            v[i * PAGE_SIZE + 7] = (char)(i + 1);
            KEXPECT_EQ(((char *)page_address(pages[i]))[7], i + 1);
        }
        vunmap(v);
        KEXPECT_EQ(mtype(v), -1);                       /* gone */
    }

    /* write-combining, the direct map made to match first */
    KEXPECT_EQ(set_pages_array_wc(pages, 6), 0);
    v = vmap(pages, 6, VM_MAP, pgprot_writecombine(PAGE_KERNEL));
    KEXPECT(v != NULL);
    if (v) {
        u64 pte = 0;
        KEXPECT_EQ(lkpi_os_cache_type(v + 3 * PAGE_SIZE, &pte), MT_WC);
        KEXPECT_EQ(pte & _PAGE_CACHE_MASK, _PAGE_PWT);
        KEXPECT(pte & _PAGE_NX);
        KEXPECT(run_is(v, 6, MT_WC));
        memset(v, 0xee, 6 * PAGE_SIZE);
        wmb();                                          /* drain the WC buffers */
        KEXPECT(memchr_inv(page_address(pages[5]), 0xee, PAGE_SIZE) == NULL);
        vunmap(v);
    }
    /* uncached (UC-, as Linux's pgprot_noncached) */
    KEXPECT_EQ(set_pages_array_uc(pages, 6), 0);
    v = vmap(pages, 6, VM_MAP, pgprot_noncached(PAGE_KERNEL));
    KEXPECT(v != NULL);
    if (v) {
        KEXPECT(run_is(v, 6, MT_UCM));
        KEXPECT_EQ((unsigned char)v[PAGE_SIZE], 0xee);
        vunmap(v);
    }
    KEXPECT_EQ(set_pages_array_wb(pages, 6), 0);
    for (int i = 0; i < 6; i++) KEXPECT_EQ(mtype(page_address(pages[i])), MT_WB);
    /* the TLB and cache helpers run */
    clflush_cache_range(page_address(pages[0]), PAGE_SIZE);
    flush_cache_all();
    flush_tlb_kernel_range((unsigned long)page_address(pages[0]), (unsigned long)page_address(pages[0]) + PAGE_SIZE);
    /* kmap is the direct map */
    KEXPECT(kmap_local_page(pages[1]) == page_address(pages[1]));
out:
    for (int i = 0; i < got; i++) __free_page(pages[i]);
}
