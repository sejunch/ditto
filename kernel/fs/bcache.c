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

struct buf *bread(struct blkdev *bd, uint64_t blockno)
{
    struct buf *b = bget(bd, blockno);
    if (IS_ERR(b)) return b;
    if (b->flags & B_VALID) return b;
    mutex_lock(&b->io);
    int r = 0;
    if (!(b->flags & B_VALID)) {
        r = blk_rw(bd, blockno * BC_SECTORS, BC_SECTORS, b->data, false);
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
    if (b->flags & B_DIRTY) {
        b->flags &= ~B_DIRTY;
        __atomic_sub_fetch(&ndirty, 1, __ATOMIC_RELAXED);
    }
}

void bdirty(struct buf *b)
{
    if (!(b->flags & B_DIRTY)) {
        b->flags |= B_DIRTY;
        __atomic_add_fetch(&ndirty, 1, __ATOMIC_RELAXED);
    }
    b->flags |= B_VALID;
}

int bwrite(struct buf *b)
{
    int r = blk_rw(b->bd, b->blockno * BC_SECTORS, BC_SECTORS, b->data, true);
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
