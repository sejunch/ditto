/*
 * pmm.c: physical memory.
 *
 * Two phases:
 *
 *  1. Early (pmm_early_init .. pmm_init): the usable RAM ranges from the
 *     boot loader, minus the kernel image, boot modules and the first MiB,
 *     form a small set of free ranges.  early_alloc() carves pages from it
 *     so the kernel can build its page tables and the page array.
 *
 *  2. Buddy allocator (after pmm_init): every page frame has a struct page
 *     in `mem_map`.  Free blocks of 2^order pages sit in per-zone decks.
 *     Freeing pushes the block at the *front* of its deck, because a page
 *     that was just in use is still in the CPU cache and is the best one
 *     to hand out next; memory that was never touched since boot is added
 *     at the *back*.  Allocation always pops the front.
 *
 * Zones: DMA32 (below 4 GiB, for devices that can only address 32 bits)
 * and NORMAL.  Ordinary allocations prefer NORMAL and fall back to DMA32.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/pmm.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <lib/string.h>

/* ------------------------------------------------------------------ */
/* Range sets (early phase)                                            */
/* ------------------------------------------------------------------ */

#define MAX_RANGES 128

struct range { paddr_t base, end; };

static struct range free_ranges[MAX_RANGES];
static int nfree_ranges;
static paddr_t max_phys;
static bool early_done;

static void range_add(paddr_t base, paddr_t end)
{
    if (base >= end) return;
    if (nfree_ranges == MAX_RANGES) {
        pr_warn("pmm: too many memory ranges, ignoring %#lx-%#lx", base, end);
        return;
    }
    /* Keep sorted by base. */
    int i = nfree_ranges++;
    while (i > 0 && free_ranges[i - 1].base > base) {
        free_ranges[i] = free_ranges[i - 1];
        i--;
    }
    free_ranges[i] = (struct range){ base, end };
}

/* Remove [base, end) from the free set, splitting ranges as needed. */
static void range_remove(paddr_t base, paddr_t end)
{
    for (int i = 0; i < nfree_ranges; i++) {
        struct range r = free_ranges[i];
        if (end <= r.base || base >= r.end) continue;
        /* Delete r, then add back what lies outside [base, end). */
        memmove(&free_ranges[i], &free_ranges[i + 1], sizeof(struct range) * (size_t)(nfree_ranges - i - 1));
        nfree_ranges--;
        if (r.base < base) range_add(r.base, base);
        if (end < r.end) range_add(end, r.end);
        i = -1; /* restart: the array changed */
    }
}

extern char __load_start[];

void pmm_early_init(void)
{
    for (int i = 0; i < boot_info.mmap_count; i++) {
        const struct boot_mem_region *r = &boot_info.mmap[i];
        if (r->type != MB_MEM_AVAILABLE) continue;
        paddr_t base = ALIGN_UP(r->base, PAGE_SIZE);
        paddr_t end = ALIGN_DOWN(r->base + r->len, PAGE_SIZE);
        if (end > max_phys) max_phys = end;
        range_add(base, end);
    }
    /* Firmware may list overlapping ranges: merge by removing then adding
     * each, which the sorted insert tolerates; overlaps are rare enough
     * that we simply clip them here. */
    for (int i = 0; i + 1 < nfree_ranges; i++) {
        if (free_ranges[i + 1].base < free_ranges[i].end) {
            if (free_ranges[i + 1].end > free_ranges[i].end) free_ranges[i].end = free_ranges[i + 1].end;
            memmove(&free_ranges[i + 1], &free_ranges[i + 2], sizeof(struct range) * (size_t)(nfree_ranges - i - 2));
            nfree_ranges--;
            i--;
        }
    }

    /* The first MiB: BIOS data, real-mode IVT, EBDA, option ROMs.  The
     * SMP trampoline gets its page from here later, by name. */
    range_remove(0, 0x100000);
    /* The kernel image, from the Multiboot header to the end of .bss. */
    range_remove(0x100000, ALIGN_UP(virt_to_phys(__bss_end), PAGE_SIZE));
    for (int i = 0; i < boot_info.mod_count; i++)
        range_remove(ALIGN_DOWN(boot_info.mods[i].start, PAGE_SIZE),
                     ALIGN_UP(boot_info.mods[i].end, PAGE_SIZE));

    if (nfree_ranges == 0) panic("pmm: no usable memory");
}

paddr_t pmm_max_phys(void) { return max_phys; }

paddr_t early_alloc(uint64_t size, uint64_t align)
{
    BUG_ON(early_done);
    size = ALIGN_UP(size, PAGE_SIZE);
    for (int i = 0; i < nfree_ranges; i++) {
        paddr_t base = ALIGN_UP(free_ranges[i].base, align);
        if (base + size <= free_ranges[i].end) {
            range_remove(base, base + size);
            memset(phys_to_virt(base), 0, size);
            return base;
        }
    }
    panic("pmm: early allocation of %lu bytes failed", size);
}

paddr_t early_alloc_page(void)
{
    return early_alloc(PAGE_SIZE, PAGE_SIZE);
}

/* ------------------------------------------------------------------ */
/* Buddy allocator                                                     */
/* ------------------------------------------------------------------ */

enum { ZONE_DMA32, ZONE_NORMAL, NR_ZONES };
#define DMA32_LIMIT (4ULL << 30)

struct zone {
    const char *name;
    spinlock_t lock;
    struct deck free[MAX_ORDER + 1];
    uint64_t free_pages;
    uint64_t total_pages;
};

static struct zone zones[NR_ZONES] = {
    [ZONE_DMA32] = { .name = "DMA32", .lock = SPINLOCK_INIT("zone dma32") },
    [ZONE_NORMAL] = { .name = "Normal", .lock = SPINLOCK_INIT("zone normal") },
};

static struct page *mem_map;
static uint64_t mem_map_pages;  /* number of struct page entries */
static uint64_t reserved_pages;

struct page *phys_to_page(paddr_t pa)
{
    uint64_t pfn = pa >> PAGE_SHIFT;
    if (pfn >= mem_map_pages) return NULL;
    return &mem_map[pfn];
}

paddr_t page_to_phys(const struct page *p)
{
    return (paddr_t)(p - mem_map) << PAGE_SHIFT;
}

void *page_address(const struct page *p)
{
    return phys_to_virt(page_to_phys(p));
}

static int zone_of_pfn(uint64_t pfn)
{
    return ((paddr_t)pfn << PAGE_SHIFT) < DMA32_LIMIT ? ZONE_DMA32 : ZONE_NORMAL;
}

/* Put a free block of 2^order pages starting at `pfn` into its zone.
 * `hot`: at the front (recently used) or the back (cold).  Merges with
 * free buddies first.  Zone lock held. */
static void free_block_locked(struct zone *z, uint64_t pfn, unsigned order, bool hot)
{
    while (order < MAX_ORDER) {
        uint64_t buddy = pfn ^ (1ULL << order);
        if (buddy + (1ULL << order) > mem_map_pages) break;
        struct page *b = &mem_map[buddy];
        if (!(b->flags & PG_FREE) || b->order != order || b->zone != mem_map[pfn].zone) break;
        deck_remove(&z->free[order], &b->node);
        b->flags &= ~PG_FREE;
        pfn = pfn < buddy ? pfn : buddy;
        order++;
    }
    struct page *p = &mem_map[pfn];
    p->flags = PG_FREE;
    p->order = (uint8_t)order;
    p->refcount = 0;
    if (hot) deck_push_front(&z->free[order], &p->node);
    else deck_push_back(&z->free[order], &p->node);
}

/* Release [base, end) to the buddy allocator at boot. */
static void release_range(paddr_t base, paddr_t end)
{
    uint64_t pfn = base >> PAGE_SHIFT, last = end >> PAGE_SHIFT;
    while (pfn < last) {
        unsigned order = MAX_ORDER;
        while (order > 0 && ((pfn & ((1ULL << order) - 1)) || pfn + (1ULL << order) > last)) order--;
        int zi = zone_of_pfn(pfn);
        /* Never let a block straddle the zone boundary. */
        while (order > 0 && zone_of_pfn(pfn + (1ULL << order) - 1) != zi) order--;
        struct zone *z = &zones[zi];
        for (uint64_t i = 0; i < (1ULL << order); i++) {
            mem_map[pfn + i].flags = 0;
            mem_map[pfn + i].zone = (uint8_t)zi;
        }
        z->total_pages += 1ULL << order;
        z->free_pages += 1ULL << order;
        free_block_locked(z, pfn, order, false);
        pfn += 1ULL << order;
    }
}

void pmm_init(void)
{
    mem_map_pages = max_phys >> PAGE_SHIFT;
    uint64_t bytes = mem_map_pages * sizeof(struct page);
    paddr_t pa = early_alloc(bytes, PAGE_SIZE);
    mem_map = phys_to_virt(pa);

    for (uint64_t i = 0; i < mem_map_pages; i++) {
        deck_node_init(&mem_map[i].node);
        mem_map[i].flags = PG_RESERVED;
        mem_map[i].zone = (uint8_t)zone_of_pfn(i);
    }
    for (int z = 0; z < NR_ZONES; z++)
        for (int o = 0; o <= MAX_ORDER; o++) deck_init(&zones[z].free[o]);

    early_done = true;
    uint64_t freed = 0;
    for (int i = 0; i < nfree_ranges; i++) {
        release_range(free_ranges[i].base, free_ranges[i].end);
        freed += (free_ranges[i].end - free_ranges[i].base) >> PAGE_SHIFT;
    }
    reserved_pages = mem_map_pages - freed;

    printk("pmm: %lu MiB free of %lu MiB (page array %lu KiB)\n",
           (freed * PAGE_SIZE) >> 20, (mem_map_pages * PAGE_SIZE) >> 20, bytes >> 10);
}

/* Take the free block p of order o off its deck and keep its first
 * 2^order pages.  Zone lock held. */
static struct page *take_block_locked(struct zone *z, struct page *p, unsigned o, unsigned order)
{
    deck_remove(&z->free[o], &p->node);
    p->flags &= ~PG_FREE;
    uint64_t pfn = (uint64_t)(p - mem_map);
    /* Split: hand the upper halves back as smaller free blocks.  They are
     * as warm as the block they came from, so they go to the front. */
    while (o > order) {
        o--;
        struct page *half = &mem_map[pfn + (1ULL << o)];
        half->flags = PG_FREE;
        half->order = (uint8_t)o;
        deck_push_front(&z->free[o], &half->node);
    }
    p->order = (uint8_t)order;
    p->refcount = 1;
    p->pins = 0;
    z->free_pages -= 1ULL << order;
    return p;
}

static struct page *alloc_from_zone(struct zone *z, unsigned order)
{
    uint64_t f = spin_lock_irqsave(&z->lock);
    unsigned o = order;
    while (o <= MAX_ORDER && deck_empty(&z->free[o])) o++;
    struct page *p = NULL;
    if (o <= MAX_ORDER) p = take_block_locked(z, deck_entry(deck_front(&z->free[o]), struct page, node), o, order);
    spin_unlock_irqrestore(&z->lock, f);
    return p;
}

/* The first free block whose first 2^order pages end at or below
 * limit_pfn: the lowest pages of a bigger block will do, since splitting
 * keeps them.  This walks the free decks, which is fine for the rare
 * device that addresses less than 32 bits. */
static struct page *alloc_from_zone_below(struct zone *z, unsigned order, uint64_t limit_pfn)
{
    uint64_t f = spin_lock_irqsave(&z->lock);
    struct page *p = NULL;
    for (unsigned o = order; o <= MAX_ORDER && !p; o++) {
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &z->free[o]) {
            struct page *b = deck_entry(pos, struct page, node);
            if ((uint64_t)(b - mem_map) + (1ULL << order) <= limit_pfn) {
                p = take_block_locked(z, b, o, order);
                break;
            }
        }
    }
    spin_unlock_irqrestore(&z->lock, f);
    return p;
}

struct page *alloc_pages(unsigned order, unsigned gfp)
{
    BUG_ON(order > MAX_ORDER);
    struct page *p = NULL;
    if (!(gfp & GFP_DMA32)) p = alloc_from_zone(&zones[ZONE_NORMAL], order);
    if (!p) p = alloc_from_zone(&zones[ZONE_DMA32], order);
    if (p && (gfp & GFP_ZERO)) memset(page_address(p), 0, PAGE_SIZE << order);
    return p;
}

struct page *alloc_pages_below(unsigned order, unsigned gfp, paddr_t limit)
{
    BUG_ON(order > MAX_ORDER);
    uint64_t limit_pfn = limit >> PAGE_SHIFT;
    if (limit_pfn >= mem_map_pages) return alloc_pages(order, gfp);
    struct page *p = NULL;
    if (limit > DMA32_LIMIT) {
        /* Normal memory may be low enough; else any DMA32 block is. */
        p = alloc_from_zone_below(&zones[ZONE_NORMAL], order, limit_pfn);
        if (!p) p = alloc_from_zone(&zones[ZONE_DMA32], order);
    } else {
        p = alloc_from_zone_below(&zones[ZONE_DMA32], order, limit_pfn);
    }
    if (p && (gfp & GFP_ZERO)) memset(page_address(p), 0, PAGE_SIZE << order);
    return p;
}

void free_pages(struct page *p, unsigned order)
{
    if (!p) return;
    BUG_ON(p->flags & (PG_FREE | PG_RESERVED));
    struct zone *z = &zones[p->zone];
    uint64_t f = spin_lock_irqsave(&z->lock);
    z->free_pages += 1ULL << order;
    free_block_locked(z, (uint64_t)(p - mem_map), order, true);
    spin_unlock_irqrestore(&z->lock, f);
}

paddr_t alloc_page_phys(unsigned gfp)
{
    struct page *p = alloc_pages(0, gfp);
    return p ? page_to_phys(p) : 0;
}

void free_page_phys(paddr_t pa)
{
    free_pages(phys_to_page(pa), 0);
}

void page_get(struct page *p)
{
    __atomic_fetch_add(&p->refcount, 1, __ATOMIC_RELAXED);
}

void page_put(struct page *p)
{
    int32_t left = __atomic_sub_fetch(&p->refcount, 1, __ATOMIC_ACQ_REL);
    BUG_ON(left < 0);
    if (left == 0) {
        p->flags &= ~PG_USER;
        free_pages(p, p->order);
    }
}

void page_pin(struct page *p)
{
    page_get(p);
    __atomic_fetch_add(&p->pins, 1, __ATOMIC_RELEASE);
}

void page_unpin(struct page *p)
{
    uint32_t was = __atomic_fetch_sub(&p->pins, 1, __ATOMIC_ACQ_REL);
    BUG_ON(was == 0);
    page_put(p);
}

void pmm_get_stats(struct pmm_stats *s)
{
    memset(s, 0, sizeof *s);
    s->total_pages = mem_map_pages;
    s->reserved_pages = reserved_pages;
    for (int zi = 0; zi < NR_ZONES; zi++) {
        struct zone *z = &zones[zi];
        uint64_t f = spin_lock_irqsave(&z->lock);
        s->free_pages += z->free_pages;
        for (int o = 0; o <= MAX_ORDER; o++) s->free_by_order[o] += deck_count(&z->free[o]);
        spin_unlock_irqrestore(&z->lock, f);
    }
}

void pmm_dump(void)
{
    for (int zi = 0; zi < NR_ZONES; zi++) {
        struct zone *z = &zones[zi];
        if (!z->total_pages) continue;
        printk("  zone %-6s %6lu/%6lu pages free, blocks:", z->name, z->free_pages, z->total_pages);
        for (int o = 0; o <= MAX_ORDER; o++) printk(" %zu", deck_count(&z->free[o]));
        printk("\n");
    }
}
