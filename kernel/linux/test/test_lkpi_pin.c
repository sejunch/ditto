/*
 * Unit tests for the linuxkpi's user pages: get_user_pages and
 * pin_user_pages on a test address space (references, faulting in,
 * write access), pins outliving munmap, fork keeping a pinned page the
 * parent's, refusals (holes, read-only, device memory, kernel
 * addresses), copy_to/from_user, and page reference counts.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/uaccess.h>

KTEST(lkpi_page_refcounts)
{
    struct page *p = alloc_page(GFP_KERNEL);
    KEXPECT(p != NULL);
    if (!p) return;
    KEXPECT_EQ(page_count(p), 1);
    get_page(p);
    get_page(p);
    KEXPECT_EQ(page_count(p), 3);
    put_page(p);
    KEXPECT_EQ(page_ref_count(p), 2);
    put_page(p);
    KEXPECT_EQ(page_count(p), 1);
    KEXPECT(pfn_to_page(page_to_pfn(p)) == p);
    KEXPECT(virt_to_page(page_address(p)) == p);
    KEXPECT_EQ(page_to_phys(p), (phys_addr_t)page_to_pfn(p) << PAGE_SHIFT);
    KEXPECT(nth_page(p, 1) == pfn_to_page(page_to_pfn(p) + 1));
    put_page(p);                    /* the last reference frees it */
}

KTEST(lkpi_pin_user_pages)
{
    void *mm = lkpi_os_ktest_mm_new();
    KEXPECT(mm != NULL);
    if (!mm) return;
    long a = lkpi_os_ktest_mm_map(mm, 4 * PAGE_SIZE, true);
    KEXPECT(a > 0);
    char __user *u = (char __user *)a;
    KEXPECT_EQ(copy_to_user(u + 10, "hello", 6), 0);

    /* pinning faults pages in: the untouched ones too */
    struct page *pages[4] = { 0 };
    KEXPECT_EQ(pin_user_pages(a, 4, FOLL_WRITE | FOLL_LONGTERM, pages), 4);
    KEXPECT(strcmp((char *)page_address(pages[0]) + 10, "hello") == 0);
    for (int i = 0; i < 4; i++) KEXPECT_EQ(page_count(pages[i]), 2);   /* mapping + pin */
    /* the device's view and the process's are the same memory */
    strcpy((char *)page_address(pages[2]) + 5, "dma");
    char buf[8] = { 0 };
    KEXPECT_EQ(copy_from_user(buf, u + 2 * PAGE_SIZE + 5, 4), 0);
    KEXPECT(strcmp(buf, "dma") == 0);
    /* unaligned start: the page holding it */
    struct page *one = NULL;
    KEXPECT_EQ(get_user_pages(a + PAGE_SIZE + 123, 1, 0, &one), 1);
    KEXPECT(one == pages[1]);
    KEXPECT_EQ(page_count(one), 3);
    put_page(one);

    /* munmap with pins held: the pages live on until unpinned */
    KEXPECT_EQ(lkpi_os_ktest_mm_unmap(mm, a + 2 * PAGE_SIZE, 2 * PAGE_SIZE), 0);
    KEXPECT_EQ(page_count(pages[2]), 1);
    KEXPECT(strcmp((char *)page_address(pages[2]) + 5, "dma") == 0);
    KEXPECT(copy_from_user(buf, u + 2 * PAGE_SIZE + 5, 4) != 0);
    unpin_user_pages(pages + 2, 2);
    unpin_user_pages_dirty_lock(pages, 2, true);
    KEXPECT_EQ(page_count(pages[0]), 1);

    /* refusals: a hole, a short run into one, read-only for writing,
     * kernel addresses, device memory */
    struct page *p2[2];
    KEXPECT_EQ(pin_user_pages(a + 2 * PAGE_SIZE, 1, 0, p2), -EFAULT);
    KEXPECT_EQ(pin_user_pages(a + PAGE_SIZE, 2, 0, p2), 1);
    unpin_user_page(p2[0]);
    long ro = lkpi_os_ktest_mm_map(mm, PAGE_SIZE, false);
    KEXPECT(ro > 0);
    KEXPECT_EQ(pin_user_pages(ro, 1, FOLL_WRITE, p2), -EFAULT);
    KEXPECT_EQ(pin_user_pages(ro, 1, 0, p2), 1);    /* reading is allowed */
    unpin_user_page(p2[0]);
    KEXPECT_EQ(pin_user_pages((unsigned long)page_address(pages[0]), 1, 0, p2), -EFAULT);
    KEXPECT_EQ(pin_user_pages(~0UL & PAGE_MASK, 2, 0, p2), -EFAULT);
    long io = lkpi_os_ktest_mm_map(mm, PAGE_SIZE, true);
    KEXPECT(io > 0);
    KEXPECT_EQ(lkpi_os_ktest_mm_map_io(mm, io, 0xfebf0000ULL), 0);
    KEXPECT_EQ(pin_user_pages(io, 1, FOLL_WRITE, p2), -EFAULT);
    KEXPECT_EQ(get_user_pages_fast(io, 1, 0, p2), -EFAULT);
    KEXPECT_EQ(pin_user_pages(a, 1, 0, NULL), -EINVAL);
    KEXPECT_EQ(pin_user_pages_remote(NULL, a, 1, 0, p2, NULL), -EFAULT);
    KEXPECT_EQ(get_user_pages(a, 0, 0, p2), 0);

    lkpi_os_ktest_mm_use(NULL);
    lkpi_os_ktest_mm_put(mm);
}

/* fork while a page is pinned: the parent keeps the pinned page (and
 * the device keeps seeing the parent's writes); the child gets a copy. */
KTEST(lkpi_pin_across_fork)
{
    void *parent = lkpi_os_ktest_mm_new();
    KEXPECT(parent != NULL);
    if (!parent) return;
    long a = lkpi_os_ktest_mm_map(parent, 2 * PAGE_SIZE, true);
    char __user *u = (char __user *)a;
    KEXPECT_EQ(copy_to_user(u, "before", 7), 0);
    KEXPECT_EQ(copy_to_user(u + PAGE_SIZE, "shared", 7), 0);
    struct page *pinned;
    KEXPECT_EQ(pin_user_pages(a, 1, FOLL_WRITE | FOLL_LONGTERM, &pinned), 1);
    struct page *plain;
    KEXPECT_EQ(get_user_pages(a + PAGE_SIZE, 1, 0, &plain), 1);

    void *child = lkpi_os_ktest_mm_fork(parent);
    KEXPECT(child != NULL);
    if (child) {
        lkpi_os_ktest_mm_use(child);
        char buf[8] = { 0 };
        KEXPECT_EQ(copy_from_user(buf, u, 7), 0);
        KEXPECT(strcmp(buf, "before") == 0);
        KEXPECT_EQ(copy_to_user(u, "child", 6), 0);
        lkpi_os_ktest_mm_use(parent);
        KEXPECT_EQ(copy_to_user(u, "parent", 7), 0);
        KEXPECT(strcmp((char *)page_address(pinned), "parent") == 0);
        lkpi_os_ktest_mm_use(child);
        KEXPECT_EQ(copy_from_user(buf, u, 6), 0);
        KEXPECT(strcmp(buf, "child") == 0);
        /* the unpinned page is shared copy-on-write as ever */
        KEXPECT_EQ(page_count(plain), 3);
        lkpi_os_ktest_mm_use(parent);
        lkpi_os_ktest_mm_put(child);
        KEXPECT_EQ(page_count(plain), 2);
    }
    put_page(plain);
    unpin_user_page(pinned);
    lkpi_os_ktest_mm_use(NULL);
    lkpi_os_ktest_mm_put(parent);
}
