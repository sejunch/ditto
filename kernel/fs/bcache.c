/*
 * bcache.c: the buffer cache.  See kernel/bcache.h for the rules.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/bcache.h>
#include <kernel/errno.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>

#define NHASH 1024

static struct mutex bc_lock = MUTEX_INIT(bc_lock);
static struct deck hash[NHASH];
static struct deck lru = DECK_INIT(lru);        /* unused buffers, least recent first */
static uint64_t nbufs, ndirty, target;
static bool ready;

static void bc_init(void)
{
    for (int i = 0; i < NHASH; i++) deck_init(&hash[i]);
    struct pmm_stats st;
    pmm_get_stats(&st);
    target = st.total_pages / 4;                /* a quarter of memory */
    if (target < 256) target = 256;
    ready = true;
}

static unsigned hash_of(struct blkdev *bd, uint64_t blockno)
{
    uint64_t h = (uintptr_t)bd ^ (blockno * 0x9E3779B97F4A7C15ull);
    return (unsigned)(h >> 32) % NHASH;
}

static struct buf *find(struct blkdev *bd, uint64_t blockno)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &hash[hash_of(bd, blockno)]) {
        struct buf *b = deck_entry(pos, struct buf, hash);
        if (b->bd == bd && b->blockno == blockno) return b;
    }
    return NULL;
}

/* A buffer for (bd, blockno) with one reference.  Called with bc_lock. */
static struct buf *lookup_or_make(struct blkdev *bd, uint64_t blockno)
{
    struct buf *b = find(bd, blockno);
    if (b) {
        if (b->refs++ == 0 && deck_node_linked(&b->lru)) deck_remove(&lru, &b->lru);
        return b;
    }
    if (nbufs >= target) {
        /* Reuse the least recently used clean buffer. */
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &lru) {
            struct buf *v = deck_entry(pos, struct buf, lru);
            if (v->flags & B_DIRTY) continue;
            deck_remove(&lru, &v->lru);
            deck_remove(&hash[hash_of(v->bd, v->blockno)], &v->hash);
            b = v;
            break;
        }
    }
    if (!b) {
        b = kzalloc(sizeof *b);
        struct page *p = b ? alloc_pages(0, 0) : NULL;
        if (!p) { kfree(b); return NULL; }
        b->data = page_address(p);
        mutex_init(&b->io);
        deck_node_init(&b->hash);
        deck_node_init(&b->lru);
        deck_node_init(&b->tx);
        nbufs++;
    }
    b->bd = bd;
    b->blockno = blockno;
    b->flags = 0;
    b->refs = 1;
    b->owner = NULL;
    deck_push_back(&hash[hash_of(bd, blockno)], &b->hash);
    return b;
}

struct buf *bget(struct blkdev *bd, uint64_t blockno)
{
    mutex_lock(&bc_lock);
    if (!ready) bc_init();
    struct buf *b = lookup_or_make(bd, blockno);
    mutex_unlock(&bc_lock);
    return b ? b : ERR_PTR(-ENOMEM);
}

static uint32_t avail(struct blkdev *bd, uint64_t blockno)
{
    uint64_t first = blockno * BC_SECTORS;
    if (first >= bd->nsectors) return 0;
    uint64_t left = bd->nsectors - first;
    return left < BC_SECTORS ? (uint32_t)left : BC_SECTORS;
}

struct buf *bread(struct blkdev *bd, uint64_t blockno)
{
    struct buf *b = bget(bd, blockno);
    if (IS_ERR(b)) return b;
    if (b->flags & B_VALID) return b;
    mutex_lock(&b->io);
    int r = 0;
    if (!(b->flags & B_VALID)) {
        /* The last block of a device whose size is not a multiple of
         * 4 KiB: read what there is, the rest reads as zeros. */
        uint32_t n = avail(bd, blockno);
        r = n ? blk_rw(bd, blockno * BC_SECTORS, n, b->data, false) : -EIO;
        if (!r && n < BC_SECTORS) memset(b->data + n * SECTOR_SIZE, 0, (BC_SECTORS - n) * SECTOR_SIZE);
        if (!r) b->flags |= B_VALID;
    }
    mutex_unlock(&b->io);
    if (r) {
        brelse(b);
        return ERR_PTR(-EIO);
    }
    return b;
}

struct buf *bhold(struct buf *b)
{
    mutex_lock(&bc_lock);
    if (b->refs++ == 0 && deck_node_linked(&b->lru)) deck_remove(&lru, &b->lru);
    mutex_unlock(&bc_lock);
    return b;
}

struct buf *bpeek(struct blkdev *bd, uint64_t blockno)
{
    if (!ready) return NULL;
    mutex_lock(&bc_lock);
    struct buf *b = find(bd, blockno);
    if (b && b->refs++ == 0 && deck_node_linked(&b->lru)) deck_remove(&lru, &b->lru);
    mutex_unlock(&bc_lock);
    return b;
}

void brelse(struct buf *b)
{
    if (!b || IS_ERR(b)) return;
    mutex_lock(&bc_lock);
    if (--b->refs == 0) {
        /* A buffer that was never filled (a failed read) is reused first. */
        if (b->flags & B_VALID) deck_push_back(&lru, &b->lru);
        else deck_push_front(&lru, &b->lru);
    }
    mutex_unlock(&bc_lock);
}

static void mark_clean(struct buf *b)
{
    b->dmask = 0;
    if (b->flags & B_DIRTY) {
        b->flags &= ~B_DIRTY;
        __atomic_sub_fetch(&ndirty, 1, __ATOMIC_RELAXED);
    }
}

void bdirty(struct buf *b)
{
    b->dmask = 0xFF;
    if (!(b->flags & B_DIRTY)) {
        b->flags |= B_DIRTY;
        __atomic_add_fetch(&ndirty, 1, __ATOMIC_RELAXED);
    }
    b->flags |= B_VALID;
}

void bdirty_range(struct buf *b, uint32_t off, uint32_t len)
{
    if (!len) return;
    uint32_t first = off / SECTOR_SIZE, last = (off + len - 1) / SECTOR_SIZE;
    if (last >= BC_SECTORS) last = BC_SECTORS - 1;
    uint8_t m = (b->flags & B_DIRTY) ? b->dmask : 0;
    for (uint32_t i = first; i <= last; i++) m |= (uint8_t)(1u << i);
    bdirty(b);
    b->dmask = m;
}

int bwrite(struct buf *b)
{
    uint32_t n = avail(b->bd, b->blockno);
    uint8_t m = b->dmask ? b->dmask : 0xFF;
    int r = n ? 0 : -EIO;
    if (m == 0xFF && n == BC_SECTORS) {
        r = blk_rw(b->bd, b->blockno * BC_SECTORS, BC_SECTORS, b->data, true);
    } else {
        /* Only the changed sectors, a run at a time. */
        for (uint32_t i = 0; i < n && !r;) {
            if (!(m & (1u << i))) { i++; continue; }
            uint32_t j = i;
            while (j < n && (m & (1u << j))) j++;
            r = blk_rw(b->bd, b->blockno * BC_SECTORS + i, j - i, b->data + i * SECTOR_SIZE, true);
            i = j;
        }
    }
    if (!r) {
        b->flags |= B_VALID;
        mark_clean(b);
    }
    return r;
}

int bwrite_many(struct buf **bs, int n)
{
    int err = 0;
    for (int i = 0; i < n; i++) {
        int r = bwrite(bs[i]);
        if (r && !err) err = r;
    }
    return err;
}

void bforget(struct buf *b)
{
    mark_clean(b);
    b->flags &= ~(B_META | B_DATA);
}

bool bcache_pressure(void)
{
    return ready && ndirty > target / 2;
}

void bcache_stats(uint64_t *buffers, uint64_t *dirty, uint64_t *tgt)
{
    *buffers = nbufs;
    *dirty = ndirty;
    *tgt = target;
}

int bcache_sync_dev(struct blkdev *bd)
{
    if (!ready) return 0;
    int err = 0;
    for (;;) {
        struct buf *w = NULL;
        mutex_lock(&bc_lock);
        for (int i = 0; i < NHASH && !w; i++) {
            struct deck_node *pos, *tmp;
            deck_for_each(pos, tmp, &hash[i]) {
                struct buf *b = deck_entry(pos, struct buf, hash);
                if (b->bd == bd && (b->flags & B_DIRTY) && !(b->flags & B_META)) {
                    w = b;
                    if (w->refs++ == 0 && deck_node_linked(&w->lru)) deck_remove(&lru, &w->lru);
                    break;
                }
            }
        }
        mutex_unlock(&bc_lock);
        if (!w) break;
        int r = bwrite(w);
        if (r) { mark_clean(w); if (!err) err = r; }
        brelse(w);
    }
    return err;
}

void bcache_forget_dev(struct blkdev *bd)
{
    if (!ready) return;
    mutex_lock(&bc_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &lru) {
        struct buf *b = deck_entry(pos, struct buf, lru);
        if (b->bd == bd && !(b->flags & B_DIRTY)) b->flags &= ~B_VALID;
    }
    mutex_unlock(&bc_lock);
}

bool bcache_has(struct blkdev *bd, uint64_t blockno)
{
    if (!ready) return false;
    mutex_lock(&bc_lock);
    struct buf *b = find(bd, blockno);
    bool have = b && (b->flags & (B_VALID | B_DIRTY));
    mutex_unlock(&bc_lock);
    return have;
}

/* One command for the run instead of one per block: on a USB stick every
 * command costs about what 64 KiB of data does, so reading a file block by
 * block ran at a few MB/s. */
void bcache_readahead(struct blkdev *bd, uint64_t first, uint32_t n)
{
    if (n > BC_RA_MAX) n = BC_RA_MAX;
    if (n < 2) return;
    mutex_lock(&bc_lock);
    if (!ready) bc_init();
    uint32_t k = 0;
    while (k < n && !find(bd, first + k) && avail(bd, first + k) == BC_SECTORS) k++;
    mutex_unlock(&bc_lock);
    if (k < 2) return;
    int order = 0;
    while ((BC_SIZE << order) < k * BC_SIZE) order++;
    struct page *p = alloc_pages(order, 0);
    if (!p) return;
    uint8_t *data = page_address(p);
    if (blk_rw(bd, first * BC_SECTORS, k * BC_SECTORS, data, false) == 0) {
        /* Only buffers made here and now, under the lock: one that someone
         * else made meanwhile (a reader, or a writer about to fill it) is
         * theirs. */
        mutex_lock(&bc_lock);
        for (uint32_t i = 0; i < k; i++) {
            if (find(bd, first + i)) continue;
            struct buf *b = lookup_or_make(bd, first + i);
            if (!b) break;
            memcpy(b->data, data + (uint64_t)i * BC_SIZE, BC_SIZE);
            b->flags |= B_VALID;
            if (--b->refs == 0) deck_push_back(&lru, &b->lru);
        }
        mutex_unlock(&bc_lock);
    }
    free_pages(p, order);
}
