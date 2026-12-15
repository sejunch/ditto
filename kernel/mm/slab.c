/*
 * slab.c: kmalloc/kfree.
 *
 * Small objects (up to 2 KiB) come from size-class caches.  Each cache
 * keeps its slabs (one page each, carved into equal objects) in two decks:
 * `partial` (some free objects) and `full`.  A slab that becomes partial
 * again is pushed at the front of `partial` so the most recently freed,
 * cache-warm objects are reused first; completely empty slabs beyond a
 * small reserve go back to the page allocator.
 *
 * Bigger requests get whole page blocks.  Either way the struct page of
 * the address says what it is, so allocations carry no header.
 *
 * Freed objects are filled with 0x6b ("poison") so use-after-free shows up
 * as an obvious pattern instead of plausible data.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/slab.h>
#include <kernel/deck.h>
#include <kernel/mm.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <lib/string.h>

#define POISON_FREE 0x6b
#define MAX_EMPTY_SLABS 2

struct cache {
    const char *name;
    size_t size;
    size_t per_slab;
    spinlock_t lock;
    struct deck partial, full;
    size_t empty;       /* fully free slabs kept in `partial` */
    size_t in_use;
    size_t slabs;
};

static struct cache caches[] = {
    { .name = "kmalloc-16", .size = 16 },
    { .name = "kmalloc-32", .size = 32 },
    { .name = "kmalloc-64", .size = 64 },
    { .name = "kmalloc-96", .size = 96 },
    { .name = "kmalloc-128", .size = 128 },
    { .name = "kmalloc-192", .size = 192 },
    { .name = "kmalloc-256", .size = 256 },
    { .name = "kmalloc-512", .size = 512 },
    { .name = "kmalloc-1024", .size = 1024 },
    { .name = "kmalloc-2048", .size = 2048 },
};

void slab_init(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(caches); i++) {
        struct cache *c = &caches[i];
        c->lock = (spinlock_t)SPINLOCK_INIT(c->name);
        c->per_slab = PAGE_SIZE / c->size;
        deck_init(&c->partial);
        deck_init(&c->full);
    }
}

static struct cache *cache_for(size_t size)
{
    for (size_t i = 0; i < ARRAY_SIZE(caches); i++)
        if (size <= caches[i].size) return &caches[i];
    return NULL;
}

static struct page *new_slab(struct cache *c)
{
    struct page *pg = alloc_pages(0, GFP_KERNEL);
    if (!pg) return NULL;
    pg->flags |= PG_SLAB;
    pg->owner = c;
    pg->slab_inuse = 0;
    char *base = page_address(pg);
    /* Thread the free list through the objects, in address order. */
    void *head = NULL;
    for (size_t i = c->per_slab; i-- > 0;) {
        void **obj = (void **)(base + i * c->size);
        memset(obj, POISON_FREE, c->size);
        *obj = head;
        head = obj;
    }
    pg->freelist = head;
    c->slabs++;
    return pg;
}

static void *cache_alloc(struct cache *c)
{
    uint64_t f = spin_lock_irqsave(&c->lock);
    struct page *pg = deck_entry_or_null(deck_front(&c->partial), struct page, node);
    if (!pg) {
        spin_unlock_irqrestore(&c->lock, f);
        struct page *fresh = new_slab(c);   /* page allocator: no cache lock */
        if (!fresh) return NULL;
        f = spin_lock_irqsave(&c->lock);
        deck_push_front(&c->partial, &fresh->node);
        c->empty++;
        pg = fresh;
    }
    if (pg->slab_inuse == 0) c->empty--;
    void **obj = pg->freelist;
    pg->freelist = *obj;
    pg->slab_inuse++;
    c->in_use++;
    if (pg->slab_inuse == c->per_slab) {
        deck_remove(&c->partial, &pg->node);
        deck_push_back(&c->full, &pg->node);
    }
    spin_unlock_irqrestore(&c->lock, f);
    return obj;
}

static void cache_free(struct cache *c, struct page *pg, void *p)
{
    memset(p, POISON_FREE, c->size);
    uint64_t f = spin_lock_irqsave(&c->lock);
    BUG_ON(pg->slab_inuse == 0);
    *(void **)p = pg->freelist;
    pg->freelist = p;
    if (pg->slab_inuse == c->per_slab) {
        deck_remove(&c->full, &pg->node);
        deck_push_front(&c->partial, &pg->node);
    }
    pg->slab_inuse--;
    c->in_use--;
    bool release = false;
    if (pg->slab_inuse == 0) {
        if (c->empty >= MAX_EMPTY_SLABS) {
            deck_remove(&c->partial, &pg->node);
            c->slabs--;
            release = true;
        } else {
            c->empty++;
        }
    }
    spin_unlock_irqrestore(&c->lock, f);
    if (release) {
        pg->flags &= ~PG_SLAB;
        pg->owner = NULL;
        free_pages(pg, 0);
    }
}

static unsigned order_for(size_t size)
{
    unsigned o = 0;
    while ((PAGE_SIZE << o) < size) o++;
    return o;
}

void *kmalloc(size_t size)
{
    if (size == 0) size = 1;
    struct cache *c = cache_for(size);
    if (c) return cache_alloc(c);
    unsigned order = order_for(size);
    if (order > MAX_ORDER) return NULL;
    struct page *pg = alloc_pages(order, GFP_KERNEL);
    return pg ? page_address(pg) : NULL;
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p) memset(p, 0, size);
    return p;
}

static struct page *page_of(const void *p)
{
    vaddr_t v = (vaddr_t)p;
    if (v < DIRECT_MAP_BASE || v >= DIRECT_MAP_BASE + DIRECT_MAP_SIZE)
        panic("kfree/ksize: %p is not a kmalloc address", p);
    return phys_to_page(virt_to_phys(p));
}

size_t ksize(const void *p)
{
    struct page *pg = page_of(p);
    if (pg->flags & PG_SLAB) return ((struct cache *)pg->owner)->size;
    return PAGE_SIZE << pg->order;
}

void kfree(void *p)
{
    if (!p) return;
    struct page *pg = page_of(p);
    if (pg->flags & PG_SLAB) {
        struct cache *c = pg->owner;
        char *base = page_address(pg);
        if (((char *)p - base) % c->size) panic("kfree: %p is inside an object of %s", p, c->name);
        cache_free(c, pg, p);
    } else {
        if (!IS_ALIGNED((vaddr_t)p, PAGE_SIZE) || (pg->flags & (PG_FREE | PG_RESERVED)))
            panic("kfree: bad pointer %p", p);
        free_pages(pg, pg->order);
    }
}

void *krealloc(void *p, size_t size)
{
    if (!p) return kmalloc(size);
    size_t old = ksize(p);
    if (size <= old) return p;
    void *n = kmalloc(size);
    if (!n) return NULL;
    memcpy(n, p, old);
    kfree(p);
    return n;
}

char *kstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = kmalloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

int slab_get_stats(struct slab_stats *out, int max)
{
    int n = 0;
    for (size_t i = 0; i < ARRAY_SIZE(caches) && n < max; i++, n++) {
        struct cache *c = &caches[i];
        out[n] = (struct slab_stats){ c->name, c->size, c->in_use, c->slabs };
    }
    return n;
}
