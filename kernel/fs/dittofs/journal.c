/*
 * journal.c: DittoFS transactions.
 *
 * One transaction runs at a time and collects every metadata buffer the
 * operations change.  Committing it:
 *
 *   1. writes the file data the transaction's metadata points to (ordered mode)
 *   2. writes descriptors and copies of the metadata into the journal
 *   3. flushes, writes the commit block, flushes again
 *   4. writes the metadata to its home blocks and flushes ("checkpoint")
 *   5. raises the journal's sequence number, which retires the transaction
 *
 * A crash before 3 finishes leaves the old state everywhere: nothing has
 * reached a home block yet.  A crash after it is repaired at mount by
 * replaying the journal (dfs_journal_load), which writes the same copies
 * home again.
 *
 * Blocks freed by the running transaction stay unused until it commits;
 * otherwise new file data could overwrite a block that the committed
 * state on disk still points to.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/vmm.h>
#include <lib/crc32c.h>
#include <lib/string.h>

#define JBLOCK(fs, i) ((fs)->ds.journal_start + (i))

static int jwrite(struct dfs_fs *fs, uint64_t blk, const void *data)
{
    fs->journal_writes++;
    return blk_rw(fs->bd, blk * BC_SECTORS, BC_SECTORS, (void *)data, true);
}

static int jread(struct dfs_fs *fs, uint64_t blk, void *data)
{
    return blk_rw(fs->bd, blk * BC_SECTORS, BC_SECTORS, data, false);
}

static int write_jsuper(struct dfs_fs *fs, uint64_t replayed)
{
    struct dfs_jsuper *js = (struct dfs_jsuper *)fs->jbuf;
    memset(js, 0, DFS_BLOCK_SIZE);
    js->h.magic = DFS_JMAGIC;
    js->h.type = DFS_JT_SUPER;
    js->h.seq = fs->jseq;
    js->blocks = fs->ds.journal_blocks;
    js->replayed = replayed;
    js->crc = crc32c(0, js, offsetof(struct dfs_jsuper, crc));
    return jwrite(fs, JBLOCK(fs, 0), js);
}

/* ---- transactions ---- */

int dfs_tx_begin(struct dfs_fs *fs, uint64_t credits)
{
    if (fs->readonly) return -EROFS;
    if (fs->tx_nmeta + credits + 1 > fs->jcap || bcache_pressure()) {
        int r = dfs_commit(fs);
        if (r) return r;
    }
    return fs->readonly ? -EROFS : 0;
}

void dfs_meta(struct dfs_fs *fs, struct buf *b)
{
    bdirty(b);
    if (b->flags & B_META) return;
    if (b->flags & B_DATA) {
        /* It was file data and is metadata now (a block freed and reused). */
        b->flags &= ~B_DATA;
        deck_remove(&fs->tx_data, &b->tx);
    } else {
        bhold(b);
    }
    b->flags |= B_META;
    b->owner = fs;
    deck_push_back(&fs->tx_meta, &b->tx);
    fs->tx_nmeta++;
}

void dfs_data(struct dfs_fs *fs, struct buf *b)
{
    bdirty(b);
    if (b->flags & (B_DATA | B_META)) return;
    b->flags |= B_DATA;
    b->owner = fs;
    bhold(b);
    deck_push_back(&fs->tx_data, &b->tx);
}

void dfs_sb_dirty(struct dfs_fs *fs)
{
    fs->sb_dirty = true;
}

void dfs_block_freed(struct dfs_fs *fs, uint64_t blk)
{
    if (fs->pending && !(fs->pending[blk / 8] & (1u << (blk % 8)))) {
        fs->pending[blk / 8] |= (uint8_t)(1u << (blk % 8));
        fs->npending++;
    }
    struct buf *b = bpeek(fs->bd, blk);
    if (!b) return;
    if (b->flags & B_DATA) {
        b->flags &= ~B_DATA;
        deck_remove(&fs->tx_data, &b->tx);
        bforget(b);
        brelse(b);                  /* the transaction's reference */
    } else if (!(b->flags & B_META)) {
        bforget(b);
    }
    /* A freed metadata block stays in the transaction: writing it home
     * is harmless, and the journal copy must match what replay writes. */
    brelse(b);
}

bool dfs_block_pending(struct dfs_fs *fs, uint64_t blk)
{
    return fs->npending && (fs->pending[blk / 8] & (1u << (blk % 8)));
}

static void release_all(struct dfs_fs *fs)
{
    struct deck_node *n;
    while ((n = deck_pop_front(&fs->tx_data))) {
        struct buf *b = deck_entry(n, struct buf, tx);
        b->flags &= ~B_DATA;
        brelse(b);
    }
    while ((n = deck_pop_front(&fs->tx_meta))) {
        struct buf *b = deck_entry(n, struct buf, tx);
        b->flags &= ~B_META;
        brelse(b);
    }
    fs->tx_nmeta = 0;
}

int dfs_commit(struct dfs_fs *fs)
{
    /* After an error the running transaction may be half an operation:
     * it never reaches the disk. */
    if (fs->errors) return -EIO;
    if (!fs->tx_nmeta && deck_empty(&fs->tx_data) && !fs->sb_dirty) return 0;
    int err = 0;

    /* The superblock rides along with every transaction. */
    struct buf *sbb = bread(fs->bd, 0);
    if (IS_ERR(sbb)) { err = -EIO; goto fail; }
    fs->ds.write_time = dfs_now();
    fs->ds.crc = crc32c(0, &fs->ds, offsetof(struct dfs_super, crc));
    memcpy(sbb->data, &fs->ds, DFS_BLOCK_SIZE);
    dfs_meta(fs, sbb);
    brelse(sbb);

    /* 1. ordered data */
    struct deck_node *n;
    while ((n = deck_pop_front(&fs->tx_data))) {
        struct buf *b = deck_entry(n, struct buf, tx);
        if ((b->flags & B_DIRTY) && bwrite(b) && !err) err = -EIO;
        b->flags &= ~B_DATA;
        brelse(b);
    }
    if (err) goto fail;

    /* 2. descriptors and copies */
    uint64_t j = 1, total = 0;
    struct deck_node *pos = fs->tx_meta.head.next;
    while (pos != &fs->tx_meta.head) {
        int count = 0;
        while (pos != &fs->tx_meta.head && count < (int)DFS_TAGS_PER_DESC) {
            fs->chunk[count++] = deck_entry(pos, struct buf, tx);
            pos = pos->next;
        }
        struct dfs_jdesc *d = (struct dfs_jdesc *)fs->jbuf;
        memset(d, 0, DFS_BLOCK_SIZE);
        d->h.magic = DFS_JMAGIC;
        d->h.type = DFS_JT_DESC;
        d->h.seq = fs->jseq;
        d->count = (uint32_t)count;
        for (int i = 0; i < count; i++) {
            struct buf *b = fs->chunk[i];
            d->tags[i].home = b->blockno;
            d->tags[i].crc = crc32c(0, b->data, DFS_BLOCK_SIZE);
            uint32_t first;
            memcpy(&first, b->data, 4);
            if (first == DFS_JMAGIC) d->tags[i].flags |= DFS_TAG_ESCAPED;
        }
        d->tags[count - 1].flags |= DFS_TAG_LAST;
        d->crc = crc32c(0, d->tags, (size_t)count * sizeof(struct dfs_jtag));
        bool escaped[DFS_TAGS_PER_DESC];
        for (int i = 0; i < count; i++) escaped[i] = d->tags[i].flags & DFS_TAG_ESCAPED;
        if (jwrite(fs, JBLOCK(fs, j++), d)) { err = -EIO; goto fail; }
        for (int i = 0; i < count; i++) {
            const void *src = fs->chunk[i]->data;
            if (escaped[i]) {
                memcpy(fs->jbuf, src, DFS_BLOCK_SIZE);
                memset(fs->jbuf, 0, 4);
                src = fs->jbuf;
            }
            if (jwrite(fs, JBLOCK(fs, j++), src)) { err = -EIO; goto fail; }
        }
        total += (uint64_t)count;
    }

    /* 3. commit */
    if (blk_flush(fs->bd)) { err = -EIO; goto fail; }
    struct dfs_jcommit *c = (struct dfs_jcommit *)fs->jbuf;
    memset(c, 0, DFS_BLOCK_SIZE);
    c->h.magic = DFS_JMAGIC;
    c->h.type = DFS_JT_COMMIT;
    c->h.seq = fs->jseq;
    c->nblocks = total;
    c->time = dfs_now();
    c->crc = crc32c(0, c, offsetof(struct dfs_jcommit, crc));
    if (jwrite(fs, JBLOCK(fs, j), c) || blk_flush(fs->bd)) { err = -EIO; goto fail; }

    /* 4. checkpoint */
    while ((n = deck_pop_front(&fs->tx_meta))) {
        struct buf *b = deck_entry(n, struct buf, tx);
        if (bwrite(b) && !err) err = -EIO;
        b->flags &= ~B_META;
        brelse(b);
    }
    fs->tx_nmeta = 0;
    if (!err && blk_flush(fs->bd)) err = -EIO;
    if (err) {
        /* The journal holds the transaction; the next mount replays it. */
        dfs_error(fs, "checkpoint failed; the journal still has transaction", fs->jseq);
        return err;
    }

    /* 5. retire it */
    fs->jseq++;
    if (write_jsuper(fs, fs->replayed)) {
        dfs_error(fs, "cannot update the journal superblock", 0);
        return -EIO;
    }
    if (fs->npending) {
        memset(fs->pending, 0, (fs->ds.block_count + 7) / 8);
        fs->npending = 0;
    }
    fs->sb_dirty = false;
    fs->commits++;
    fs->last_commit = jiffies;
    return 0;

fail:
    release_all(fs);
    dfs_error(fs, "commit failed, transaction", fs->jseq);
    return err ? err : -EIO;
}

/* ---- mount: check and replay ---- */

struct rtag {
    uint64_t home, at;
    uint32_t flags, crc;
};

static bool header_ok(const struct dfs_jheader *h, uint32_t type, uint64_t seq)
{
    return h->magic == DFS_JMAGIC && h->type == type && h->seq == seq;
}

/* Read a copy as it was before escaping. */
static int read_copy(struct dfs_fs *fs, const struct rtag *t, uint8_t *buf)
{
    if (jread(fs, JBLOCK(fs, t->at), buf)) return -EIO;
    if (t->flags & DFS_TAG_ESCAPED) {
        uint32_t m = DFS_JMAGIC;
        memcpy(buf, &m, 4);
    }
    return 0;
}

static int replay(struct dfs_fs *fs, const char *dev)
{
    uint64_t maxtags = fs->ds.journal_blocks;
    struct rtag *tags = vmalloc(maxtags * sizeof *tags);
    if (!tags) return -ENOMEM;
    uint64_t ntags = 0, j = 1;
    int r = 0;
    bool complete = false;
    while (j < fs->ds.journal_blocks) {
        if (jread(fs, JBLOCK(fs, j), fs->jbuf)) { r = -EIO; goto out; }
        struct dfs_jheader *h = (struct dfs_jheader *)fs->jbuf;
        if (header_ok(h, DFS_JT_COMMIT, fs->jseq)) {
            struct dfs_jcommit *c = (struct dfs_jcommit *)fs->jbuf;
            complete = c->crc == crc32c(0, c, offsetof(struct dfs_jcommit, crc)) && c->nblocks == ntags;
            break;
        }
        if (!header_ok(h, DFS_JT_DESC, fs->jseq)) break;
        struct dfs_jdesc *d = (struct dfs_jdesc *)fs->jbuf;
        if (d->count == 0 || d->count > DFS_TAGS_PER_DESC ||
            d->crc != crc32c(0, d->tags, d->count * sizeof(struct dfs_jtag)) ||
            j + 1 + d->count >= fs->ds.journal_blocks)
            break;
        for (uint32_t i = 0; i < d->count; i++) {
            if (ntags >= maxtags || d->tags[i].home >= fs->ds.block_count) goto out;
            tags[ntags++] = (struct rtag){ d->tags[i].home, j + 1 + i, d->tags[i].flags, d->tags[i].crc };
        }
        j += 1 + d->count;
    }
    if (!complete) {
        if (ntags) printk("dittofs: %s: an unfinished transaction (%lu blocks) is ignored\n",
                          dev, (unsigned long)ntags);
        goto out;
    }
    /* Every copy must be intact before any of them goes home. */
    for (uint64_t i = 0; i < ntags; i++) {
        if (read_copy(fs, &tags[i], fs->jbuf)) { r = -EIO; goto out; }
        if (crc32c(0, fs->jbuf, DFS_BLOCK_SIZE) != tags[i].crc) {
            printk("dittofs: %s: journal copy %lu is damaged; transaction %lu not replayed\n",
                   dev, (unsigned long)i, (unsigned long)fs->jseq);
            goto out;
        }
    }
    for (uint64_t i = 0; i < ntags; i++) {
        if (read_copy(fs, &tags[i], fs->jbuf) ||
            blk_rw(fs->bd, tags[i].home * BC_SECTORS, BC_SECTORS, fs->jbuf, true)) {
            r = -EIO;
            goto out;
        }
    }
    if (blk_flush(fs->bd)) { r = -EIO; goto out; }
    printk("dittofs: %s: replayed transaction %lu (%lu blocks)\n", dev,
           (unsigned long)fs->jseq, (unsigned long)ntags);
    fs->replayed++;
    fs->jseq++;
    if (write_jsuper(fs, fs->replayed) || blk_flush(fs->bd)) r = -EIO;
out:
    vfree(tags);
    return r;
}

int dfs_journal_load(struct dfs_fs *fs)
{
    if (fs->ds.journal_blocks < 64 || fs->ds.journal_start + fs->ds.journal_blocks > fs->ds.block_count)
        return -EINVAL;
    if (jread(fs, JBLOCK(fs, 0), fs->jbuf)) return -EIO;
    struct dfs_jsuper *js = (struct dfs_jsuper *)fs->jbuf;
    if (js->h.magic != DFS_JMAGIC || js->h.type != DFS_JT_SUPER ||
        js->crc != crc32c(0, js, offsetof(struct dfs_jsuper, crc)) ||
        js->blocks != fs->ds.journal_blocks) {
        printk("dittofs: %s: the journal superblock is damaged\n", fs->bd->name);
        return -EINVAL;
    }
    fs->jseq = js->h.seq;
    fs->replayed = js->replayed;
    uint64_t avail = fs->ds.journal_blocks - 2;
    uint64_t ndesc = DIV_ROUND_UP(avail, DFS_TAGS_PER_DESC + 1);
    fs->jcap = avail - ndesc - 1;
    if (fs->bd->readonly) return 0;     /* cannot write: mount sees the state before the journal */
    return replay(fs, fs->bd->name);
}
