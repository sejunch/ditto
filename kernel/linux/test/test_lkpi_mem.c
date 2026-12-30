/*
 * Unit tests for the linuxkpi's allocators: kmalloc and friends with gfp
 * flags, kvmalloc on both sides of its switch to vmalloc, vmalloc,
 * kmem_cache (reuse, constructors, alignment, destroy) and the page
 * allocator with the address conversions.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/gfp.h>

static bool all_bytes(const void *p, int c, size_t n)
{
    return memchr_inv(p, c, n) == NULL;
}

KTEST(lkpi_kmalloc_family)
{
    char *p = kmalloc(100, GFP_KERNEL);
    KEXPECT(p != NULL);
    KEXPECT(ksize(p) >= 100);
    memset(p, 0x5a, 100);
    p = krealloc(p, 5000, GFP_KERNEL);          /* grows: contents kept */
    KEXPECT(p != NULL && all_bytes(p, 0x5a, 100));
    KEXPECT(ksize(p) >= 5000);
    KEXPECT(krealloc(p, 10, GFP_KERNEL) == p);  /* shrinking keeps it */
    kfree(p);

    char *z = kzalloc(300, GFP_ATOMIC);
    KEXPECT(z && all_bytes(z, 0, 300));
    z = krealloc(z, 3000, GFP_KERNEL | __GFP_ZERO);
    KEXPECT(z && all_bytes(z, 0, 3000));        /* the new part zeroed too */
    kfree(z);

    int *a = kcalloc(1000, sizeof(int), GFP_KERNEL);
    KEXPECT(a && all_bytes(a, 0, 1000 * sizeof(int)));
    kfree(a);
    KEXPECT(kcalloc(SIZE_MAX / 2, 4, GFP_KERNEL) == NULL);     /* overflow */
    KEXPECT(kmalloc_array(SIZE_MAX / 8 + 1, 8, GFP_KERNEL) == NULL);
    KEXPECT(kmalloc(64UL << 20, GFP_KERNEL | __GFP_NOWARN) == NULL);   /* past KMALLOC_MAX_SIZE */

    void *zero = kmalloc(0, GFP_KERNEL);
    KEXPECT(zero == ZERO_SIZE_PTR);
    KEXPECT(ZERO_OR_NULL_PTR(zero));
    kfree(zero);
    kfree(NULL);
    KEXPECT_EQ(ksize(NULL), 0);

    void *d = kmemdup("abcdef", 7, GFP_KERNEL);
    KEXPECT(d && !memcmp(d, "abcdef", 7));
    kfree_sensitive(d);
    char *s = kstrndup("abcdef", 3, GFP_KERNEL);
    KEXPECT_STREQ(s, "abc");
    kfree(s);

    /* Many sizes, every one freed. */
    void *ptrs[24];
    for (int i = 0; i < 24; i++) {
        ptrs[i] = kmalloc((size_t)1 << (i % 22), GFP_KERNEL);
        KEXPECT(ptrs[i] != NULL);
    }
    for (int i = 0; i < 24; i++) kfree(ptrs[i]);
}

KTEST(lkpi_kvmalloc_vmalloc)
{
    void *small = kvmalloc(4000, GFP_KERNEL);
    KEXPECT(small && !is_vmalloc_addr(small));
    kvfree(small);
    char *big = kvzalloc(8UL << 20, GFP_KERNEL);        /* above kmalloc's 4 MiB */
    KEXPECT(big && is_vmalloc_addr(big));
    KEXPECT(all_bytes(big, 0, 8UL << 20));
    big[0] = 1;
    big[(8UL << 20) - 1] = 2;
    kvfree(big);
    void *mid = kvmalloc_array(1024, 1024, GFP_KERNEL); /* 1 MiB: vmalloc side */
    KEXPECT(mid != NULL);
    kvfree(mid);
    KEXPECT(kvmalloc_array(SIZE_MAX, 2, GFP_KERNEL) == NULL);
    kvfree(NULL);

    char *v = vzalloc(3 * PAGE_SIZE + 10);
    KEXPECT(v && is_vmalloc_addr(v) && all_bytes(v, 0, 3 * PAGE_SIZE + 10));
    struct page *pg = vmalloc_to_page(v + PAGE_SIZE);
    KEXPECT(pg != NULL);
    v[PAGE_SIZE + 5] = 0x77;
    KEXPECT_EQ(((char *)page_address(pg))[5], 0x77);   /* same memory through the direct map */
    vfree(v);
    vfree(NULL);
    KEXPECT(vmalloc(0) == NULL);
}

struct cobj { int magic; char pad[60]; };
static int ctor_calls;
static void cobj_ctor(void *p) { ((struct cobj *)p)->magic = 0xc0de; ctor_calls++; }
unsigned int lkpi_kmem_cache_nfree(struct kmem_cache *c);

KTEST(lkpi_kmem_cache)
{
    struct kmem_cache *c = kmem_cache_create("lkpi_test", sizeof(struct cobj), 0, SLAB_HWCACHE_ALIGN, cobj_ctor);
    KEXPECT(c != NULL);
    KEXPECT_EQ(kmem_cache_size(c), sizeof(struct cobj));
    ctor_calls = 0;
    struct cobj *a = kmem_cache_alloc(c, GFP_KERNEL);
    struct cobj *b = kmem_cache_alloc(c, GFP_KERNEL);
    KEXPECT(a && b && a != b);
    KEXPECT(a->magic == 0xc0de && b->magic == 0xc0de);
    KEXPECT_EQ(ctor_calls, 2);
    KEXPECT(IS_ALIGNED((unsigned long)a, 64) && IS_ALIGNED((unsigned long)b, 64));
    a->pad[0] = 'x';
    kmem_cache_free(c, a);
    KEXPECT_EQ(lkpi_kmem_cache_nfree(c), 1);
    struct cobj *a2 = kmem_cache_alloc(c, GFP_KERNEL);
    KEXPECT(a2 == a);                           /* reused */
    KEXPECT_EQ(ctor_calls, 2);                  /* constructed once */
    KEXPECT_EQ(a2->magic, 0xc0de);
    kmem_cache_free(c, a2);
    kmem_cache_free(c, b);

    /* More than it keeps: the rest goes back to kmalloc. */
    struct cobj *many[100];
    for (int i = 0; i < 100; i++) many[i] = kmem_cache_alloc(c, GFP_KERNEL);
    for (int i = 0; i < 100; i++) kmem_cache_free(c, many[i]);
    KEXPECT(lkpi_kmem_cache_nfree(c) <= 64);
    kmem_cache_shrink(c);
    KEXPECT_EQ(lkpi_kmem_cache_nfree(c), 0);
    kmem_cache_destroy(c);

    /* Plain cache, big alignment, zalloc and the KMEM_CACHE form. */
    struct kmem_cache *d = kmem_cache_create("lkpi_align", 24, 256, 0, NULL);
    void *objs[8];
    for (int i = 0; i < 8; i++) {
        objs[i] = kmem_cache_zalloc(d, GFP_ATOMIC);
        KEXPECT(objs[i] && IS_ALIGNED((unsigned long)objs[i], 256) && all_bytes(objs[i], 0, 24));
        memset(objs[i], 0xff, 24);
    }
    for (int i = 0; i < 8; i++) kmem_cache_free(d, objs[i]);
    void *again = kmem_cache_zalloc(d, GFP_KERNEL);
    KEXPECT(again && all_bytes(again, 0, 24));
    kmem_cache_free(d, again);
    kmem_cache_destroy(d);
    struct kmem_cache *e = KMEM_CACHE(cobj, 0);
    KEXPECT(e != NULL);
    kmem_cache_free(e, kmem_cache_alloc(e, GFP_KERNEL));
    kmem_cache_destroy(e);
    kmem_cache_destroy(NULL);

    /* Destroying a cache with objects out warns and keeps them valid. */
    struct kmem_cache *f = kmem_cache_create("lkpi_leak", 32, 0, 0, NULL);
    void *out = kmem_cache_alloc(f, GFP_KERNEL);
    printk("ktest: (a kmem_cache_destroy error follows, on purpose)\n");
    kmem_cache_destroy(f);
    memset(out, 0, 32);
}

KTEST(lkpi_pages)
{
    struct page *p = alloc_pages(GFP_KERNEL | __GFP_ZERO, 2);
    KEXPECT(p != NULL);
    char *va = page_address(p);
    KEXPECT(all_bytes(va, 0, 4 * PAGE_SIZE));
    phys_addr_t pa = page_to_phys(p);
    KEXPECT(IS_ALIGNED(pa, 4 * PAGE_SIZE));     /* buddy blocks are aligned */
    KEXPECT(virt_to_phys(va) == pa);
    KEXPECT(phys_to_virt(pa) == va);
    KEXPECT(virt_to_page(va + PAGE_SIZE) == pfn_to_page(page_to_pfn(p) + 1));
    KEXPECT(__pa(va) == pa && __va(pa) == va);
    KEXPECT_EQ(page_to_nid(p), 0);
    KEXPECT(page_count(p) >= 1);
    __free_pages(p, 2);

    unsigned long addr = __get_free_pages(GFP_KERNEL, 1);
    KEXPECT(addr && PAGE_ALIGNED(addr));
    memset((void *)addr, 1, 2 * PAGE_SIZE);
    free_pages(addr, 1);
    unsigned long zp = get_zeroed_page(GFP_KERNEL);
    KEXPECT(zp && all_bytes((void *)zp, 0, PAGE_SIZE));
    free_page(zp);
    struct page *low = alloc_page(GFP_KERNEL | GFP_DMA32);
    KEXPECT(low && page_to_phys(low) < (1ULL << 32));
    __free_page(low);
    void *ex = alloc_pages_exact(3 * PAGE_SIZE, GFP_KERNEL);
    KEXPECT(ex != NULL);
    free_pages_exact(ex, 3 * PAGE_SIZE);
    KEXPECT(alloc_pages(GFP_KERNEL | __GFP_NOWARN, MAX_PAGE_ORDER + 1) == NULL);
    free_pages(0, 0);
    KEXPECT(totalram_pages() > 1000);
}
