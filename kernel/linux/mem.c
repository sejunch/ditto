/*
 * mem.c: the linuxkpi's allocators: kmalloc with gfp flags, kvmalloc,
 * vmalloc, kmem_cache and the page allocator, on Ditto's.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/gfp.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/spinlock.h>
#include <linux/rcupdate.h>
#include <linux/poison.h>

/* ---- kmalloc ---- */

static void alloc_failed(const char *what, size_t size, gfp_t gfp)
{
    if (!(gfp & __GFP_NOWARN)) printk(KERN_WARNING "linuxkpi: %s of %zu bytes failed\n", what, size);
}

void *lkpi_kmalloc(size_t size, gfp_t gfp)
{
    if (!size) return ZERO_SIZE_PTR;
    if (size > KMALLOC_MAX_SIZE) { alloc_failed("kmalloc", size, gfp); return NULL; }
    void *p = lkpi_os_kmalloc(size);
    if (!p) { alloc_failed("kmalloc", size, gfp); return NULL; }
    /* All of the usable size, as SLUB: krealloc(__GFP_ZERO) relies on it. */
    if (gfp & __GFP_ZERO) memset(p, 0, lkpi_os_ksize(p));
    return p;
}

void lkpi_kfree(const void *p)
{
    if (ZERO_OR_NULL_PTR(p)) return;
    lkpi_os_kfree((void *)p);
}

size_t lkpi_ksize(const void *p)
{
    if (ZERO_OR_NULL_PTR(p)) return 0;
    return lkpi_os_ksize(p);
}

void lkpi_kfree_sensitive(const void *p)
{
    if (ZERO_OR_NULL_PTR(p)) return;
    memzero_explicit((void *)p, lkpi_os_ksize(p));
    lkpi_os_kfree((void *)p);
}

/* Bytes past the old usable size are zeroed with __GFP_ZERO, as Linux. */
void *lkpi_krealloc(const void *p, size_t size, gfp_t gfp)
{
    if (!size) { lkpi_kfree(p); return ZERO_SIZE_PTR; }
    if (ZERO_OR_NULL_PTR(p)) return lkpi_kmalloc(size, gfp);
    size_t old = lkpi_os_ksize(p);
    if (size <= old) return (void *)p;
    void *n = lkpi_kmalloc(size, gfp & ~__GFP_ZERO);
    if (!n) return NULL;
    memcpy(n, p, old);
    if (gfp & __GFP_ZERO) memset((char *)n + old, 0, size - old);
    lkpi_os_kfree((void *)p);
    return n;
}

/* Up to 128 KiB from kmalloc, which keeps big runs of whole pages for
 * those that need them; vmalloc above (and when kmalloc fails). */
#define KVMALLOC_KMALLOC_MAX (32 * PAGE_SIZE)

void *lkpi_kvmalloc(size_t size, gfp_t gfp)
{
    if (!size) return ZERO_SIZE_PTR;
    if (size <= KVMALLOC_KMALLOC_MAX) {
        void *p = lkpi_kmalloc(size, gfp | __GFP_NOWARN);
        if (p) return p;
    }
    void *p = lkpi_os_vmalloc(size);      /* zeroed */
    if (!p) alloc_failed("kvmalloc", size, gfp);
    return p;
}

void lkpi_kvfree(const void *p)
{
    if (ZERO_OR_NULL_PTR(p)) return;
    if (lkpi_os_is_vmalloc_addr(p)) lkpi_os_vfree((void *)p);
    else lkpi_os_kfree((void *)p);
}

void *lkpi_kvrealloc(const void *p, size_t oldsize, size_t newsize, gfp_t gfp)
{
    if (ZERO_OR_NULL_PTR(p)) return lkpi_kvmalloc(newsize, gfp);
    if (newsize <= oldsize) return (void *)p;
    void *n = lkpi_kvmalloc(newsize, gfp);
    if (!n) return NULL;
    memcpy(n, p, oldsize);
    lkpi_kvfree(p);
    return n;
}

void *lkpi_vmalloc(unsigned long size)
{
    if (!size) return NULL;
    void *p = lkpi_os_vmalloc(size);
    if (!p) alloc_failed("vmalloc", size, 0);
    return p;
}

/* ---- pages ---- */

struct page *lkpi_alloc_pages(gfp_t gfp, unsigned int order)
{
    if (order > MAX_PAGE_ORDER) { alloc_failed("alloc_pages", PAGE_SIZE << order, gfp); return NULL; }
    struct page *p = lkpi_os_alloc_pages(order, lkpi_gfp_to_os(gfp));
    if (!p) alloc_failed("alloc_pages", PAGE_SIZE << order, gfp);
    return p;
}

unsigned long lkpi_get_free_pages(gfp_t gfp, unsigned int order)
{
    struct page *p = lkpi_alloc_pages(gfp, order);
    return p ? (unsigned long)page_address(p) : 0;
}

void lkpi_free_pages(unsigned long addr, unsigned int order)
{
    if (!addr) return;
    struct page *p = virt_to_page((void *)addr);
    if (WARN_ON(!p)) return;
    lkpi_os_free_pages(p, order);
}

/* Whole power-of-two blocks: the tail is not given back early. */
void *lkpi_alloc_pages_exact(size_t size, gfp_t gfp)
{
    return (void *)lkpi_get_free_pages(gfp, (unsigned)get_order(size));
}

void lkpi_free_pages_exact(void *virt, size_t size)
{
    lkpi_free_pages((unsigned long)virt, (unsigned)get_order(size));
}

/* ---- kmem_cache ---- */

/*
 * Each object is a kmalloc block: [object (size rounded to 8)][free-list
 * pointer], so a constructed object keeps its constructed contents while
 * it waits on the free list.  For an alignment above kmalloc's 16 the
 * block is bigger and the object starts at the first aligned address,
 * with the block's address stored just before it.
 */
#define CACHE_KEEP_FREE 64          /* objects kept for reuse at most */

struct kmem_cache {
    const char *name;
    unsigned int size;              /* asked for */
    unsigned int obj_size;          /* rounded; the free pointer follows */
    unsigned int align;
    slab_flags_t flags;
    void (*ctor)(void *);
    spinlock_t lock;
    void *free;                     /* free list */
    unsigned int nfree;
    unsigned long active;           /* handed out, not yet freed */
};

static void **free_ptr(struct kmem_cache *c, void *obj) { return (void **)((char *)obj + c->obj_size); }

static size_t block_size(struct kmem_cache *c)
{
    size_t n = c->obj_size + sizeof(void *);
    return c->align > ARCH_KMALLOC_MINALIGN ? n + c->align + sizeof(void *) : n;
}

static void *obj_new(struct kmem_cache *c, gfp_t gfp)
{
    char *raw = lkpi_kmalloc(block_size(c), gfp & ~__GFP_ZERO);
    if (!raw) return NULL;
    if (c->align <= ARCH_KMALLOC_MINALIGN) return raw;
    char *obj = PTR_ALIGN(raw + sizeof(void *), c->align);
    ((void **)obj)[-1] = raw;
    return obj;
}

static void obj_release(struct kmem_cache *c, void *obj)
{
    lkpi_kfree(c->align <= ARCH_KMALLOC_MINALIGN ? obj : ((void **)obj)[-1]);
}

struct kmem_cache *lkpi_kmem_cache_create(const char *name, unsigned int size, unsigned int align,
                                          slab_flags_t flags, void (*ctor)(void *))
{
    if (align & (align - 1)) {
        WARN(1, "kmem_cache_create(%s): alignment %u is not a power of two\n", name, align);
        return NULL;
    }
    struct kmem_cache *c = kzalloc(sizeof *c, GFP_KERNEL);
    if (!c) goto fail;
    c->name = kstrdup(name ? name : "?", GFP_KERNEL);
    if (!c->name) { kfree(c); goto fail; }
    if (flags & SLAB_HWCACHE_ALIGN) align = max(align, size >= 64 ? 64u : 16u);
    c->size = size;
    c->obj_size = (unsigned)ALIGN(max(size, 1u), sizeof(void *));
    c->align = max(align, (unsigned)sizeof(void *));
    c->flags = flags;
    c->ctor = ctor;
    spin_lock_init(&c->lock);
    return c;
fail:
    if (flags & SLAB_PANIC) panic("kmem_cache_create(%s) failed", name);
    return NULL;
}

void *lkpi_kmem_cache_alloc(struct kmem_cache *c, gfp_t gfp)
{
    unsigned long f;
    void *obj;
    spin_lock_irqsave(&c->lock, f);
    obj = c->free;
    if (obj) {
        c->free = *free_ptr(c, obj);
        c->nfree--;
    }
    if (obj) c->active++;
    spin_unlock_irqrestore(&c->lock, f);
    if (!obj) {
        obj = obj_new(c, gfp);
        if (!obj) return NULL;
        if (c->ctor) c->ctor(obj);
        spin_lock_irqsave(&c->lock, f);
        c->active++;
        spin_unlock_irqrestore(&c->lock, f);
    }
    if (gfp & __GFP_ZERO) memset(obj, 0, c->size);
    return obj;
}

void lkpi_kmem_cache_free(struct kmem_cache *c, void *obj)
{
    unsigned long f;
    if (!obj) return;
    /* A freed object is poisoned, so a use after free shows (not with a
     * constructor, whose objects stay constructed, nor with
     * SLAB_TYPESAFE_BY_RCU, whose readers may still look at it). */
    if (!c->ctor && !(c->flags & SLAB_TYPESAFE_BY_RCU)) memset(obj, POISON_FREE, c->size);
    spin_lock_irqsave(&c->lock, f);
    WARN_ON(c->active == 0);
    c->active--;
    /* SLAB_TYPESAFE_BY_RCU objects stay in the cache until it is destroyed. */
    bool keep = c->nfree < CACHE_KEEP_FREE || (c->flags & SLAB_TYPESAFE_BY_RCU);
    if (keep) {
        *free_ptr(c, obj) = c->free;
        c->free = obj;
        c->nfree++;
    }
    spin_unlock_irqrestore(&c->lock, f);
    if (!keep) obj_release(c, obj);
}

static unsigned drain(struct kmem_cache *c)
{
    unsigned long f;
    unsigned n = 0;
    spin_lock_irqsave(&c->lock, f);
    void *list = c->free;
    c->free = NULL;
    c->nfree = 0;
    spin_unlock_irqrestore(&c->lock, f);
    while (list) {
        void *next = *free_ptr(c, list);
        obj_release(c, list);
        list = next;
        n++;
    }
    return n;
}

int lkpi_kmem_cache_shrink(struct kmem_cache *c)
{
    if (c->flags & SLAB_TYPESAFE_BY_RCU) return 0;
    drain(c);
    return 0;
}

void lkpi_kmem_cache_destroy(struct kmem_cache *c)
{
    if (!c) return;
    if (c->flags & SLAB_TYPESAFE_BY_RCU) rcu_barrier();
    if (READ_ONCE(c->active)) {
        /* As Linux: the cache and its objects leak rather than be freed under their users. */
        printk(KERN_ERR "kmem_cache_destroy %s: Slab cache still has objects (%lu)\n", c->name, c->active);
        lkpi_dump_stack();
        return;
    }
    if (c->flags & SLAB_TYPESAFE_BY_RCU) synchronize_rcu();
    drain(c);
    kfree(c->name);
    kfree(c);
}

unsigned int lkpi_kmem_cache_size(struct kmem_cache *c) { return c->size; }

/* For tests: objects waiting for reuse. */
unsigned int lkpi_kmem_cache_nfree(struct kmem_cache *c) { return c->nfree; }

/* ---- vmap and cache modes ---- */

void *lkpi_vmap(struct page **pages, unsigned int count, unsigned long flags, pgprot_t prot)
{
    (void)flags;
    if (!count) return NULL;
    u64 *pa = kvmalloc_array(count, sizeof *pa, GFP_KERNEL);
    if (!pa) return NULL;
    for (unsigned int i = 0; i < count; i++) pa[i] = page_to_phys(pages[i]);
    void *v = lkpi_os_vmap(pa, count, pgprot_val(prot));
    kvfree(pa);
    return v;
}

int lkpi_set_pages_array(struct page **pages, int n, int cache)
{
    if (n <= 0) return n ? -EINVAL : 0;
    void **va = kvmalloc_array((size_t)n, sizeof *va, GFP_KERNEL);
    if (!va) return -ENOMEM;
    for (int i = 0; i < n; i++) va[i] = page_address(pages[i]);
    int r = lkpi_os_set_cache(va, (size_t)n, 1, cache);
    kvfree(va);
    return r;
}

/* ---- user pages ---- */

long lkpi_get_user_pages(struct mm_struct *mm, bool remote, unsigned long start, unsigned long nr_pages,
                         unsigned int gup_flags, struct page **pages, bool pin)
{
    if (remote && (!mm || !mm->lkpi_os)) return -EFAULT;     /* no mm_struct yet (step 4) */
    if (pin && !pages) return -EINVAL;
    return lkpi_os_get_user_pages(remote ? mm->lkpi_os : NULL, start, nr_pages,
                                  gup_flags & FOLL_WRITE, pin, pages);
}

/* ---- the one node ---- */

/* Ditto's zones as Linux shows them: DMA32 below 4 GiB, Normal above,
 * up to the end of the page array. */
struct pglist_data *lkpi_node_data(int nid)
{
    static struct pglist_data node;
    if (nid != 0) return NULL;
    if (!node.nr_zones) {
        unsigned long end = (unsigned long)lkpi_os_total_pages();
        unsigned long low = min(end, 1UL << (32 - PAGE_SHIFT));
        node.node_zones[ZONE_DMA32] = (struct zone){ 0, low, low, low, "DMA32" };
        node.node_zones[ZONE_NORMAL] = (struct zone){ low, end - low, end - low, end - low, "Normal" };
        node.node_spanned_pages = node.node_present_pages = end;
        node.nr_zones = MAX_NR_ZONES;
    }
    return &node;
}

unsigned long lkpi_nr_free_pages(void)
{
    return (unsigned long)lkpi_os_free_page_count();
}
