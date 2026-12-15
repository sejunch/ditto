/*
 * alloc.c: the block and inode bitmaps.
 *
 * Blocks are searched for from a goal (the previous block of the same
 * file, or the end of the last allocation), a bitmap block at a time,
 * so files grow contiguously when they can.  The bitmaps cover the
 * metadata areas too, marked in use by mkfs, so a bit is simply "this
 * block is taken".
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"

#include <kernel/errno.h>
#include <lib/string.h>

static int find_zero(const uint8_t *map, uint32_t from, uint32_t limit)
{
    for (uint32_t i = from; i < limit; ) {
        if ((i & 63) == 0 && i + 64 <= limit) {
            uint64_t w;
            memcpy(&w, map + i / 8, 8);
            if (w == ~0ull) { i += 64; continue; }
        }
        if (!(map[i / 8] & (1u << (i % 8)))) return (int)i;
        i++;
    }
    return -1;
}

int dfs_alloc_block(struct dfs_fs *fs, uint64_t goal, uint64_t *out)
{
    struct dfs_super *ds = &fs->ds;
    if (ds->free_blocks == 0) return -ENOSPC;
    if (goal < ds->data_start || goal >= ds->block_count) goal = fs->bhint;
    if (goal < ds->data_start || goal >= ds->block_count) goal = ds->data_start;
    uint64_t nbm = ds->bbitmap_blocks;
    uint64_t first = goal / DFS_BITS_PER_BLOCK;
    /* Every bitmap block once, starting at the goal's; the goal's block is
     * looked at again from its start at the end. */
    for (uint64_t k = 0; k <= nbm; k++) {
        uint64_t bm = (first + k) % nbm;
        uint64_t base = bm * DFS_BITS_PER_BLOCK;
        uint32_t limit = DFS_BITS_PER_BLOCK;
        if (base + limit > ds->block_count) limit = (uint32_t)(ds->block_count - base);
        uint32_t from = (k == 0) ? (uint32_t)(goal - base) : 0;
        struct buf *b = bread(fs->bd, ds->bbitmap_start + bm);
        if (IS_ERR(b)) return -EIO;
        for (;;) {
            int bit = find_zero(b->data, from, limit);
            if (bit < 0) break;
            uint64_t blk = base + (uint64_t)bit;
            if (blk < ds->data_start || dfs_block_pending(fs, blk)) {
                from = (uint32_t)bit + 1;
                continue;
            }
            b->data[bit / 8] |= (uint8_t)(1u << (bit % 8));
            dfs_meta(fs, b);
            brelse(b);
            ds->free_blocks--;
            fs->bhint = blk + 1;
            *out = blk;
            return 0;
        }
        brelse(b);
    }
    /* Everything left is waiting for the running transaction to commit. */
    if (fs->npending) {
        int r = dfs_commit(fs);
        if (r) return r;
        return dfs_alloc_block(fs, goal, out);
    }
    return -ENOSPC;
}

int dfs_free_block(struct dfs_fs *fs, uint64_t blk)
{
    struct dfs_super *ds = &fs->ds;
    if (blk < ds->data_start || blk >= ds->block_count) {
        dfs_error(fs, "freeing a block outside the data area", blk);
        return -EIO;
    }
    struct buf *b = bread(fs->bd, ds->bbitmap_start + blk / DFS_BITS_PER_BLOCK);
    if (IS_ERR(b)) return -EIO;
    uint32_t bit = (uint32_t)(blk % DFS_BITS_PER_BLOCK);
    if (!(b->data[bit / 8] & (1u << (bit % 8)))) {
        brelse(b);
        dfs_error(fs, "freeing a free block", blk);
        return -EIO;
    }
    b->data[bit / 8] &= (uint8_t)~(1u << (bit % 8));
    dfs_meta(fs, b);
    brelse(b);
    ds->free_blocks++;
    dfs_block_freed(fs, blk);
    return 0;
}

int dfs_alloc_inode(struct dfs_fs *fs, bool dir, uint32_t *out)
{
    struct dfs_super *ds = &fs->ds;
    if (ds->free_inodes == 0) return -ENOSPC;
    (void)dir;
    uint32_t start = fs->ihint;
    if (start < DFS_FIRST_INO || start > ds->inode_count) start = DFS_FIRST_INO;
    /* Inode n is bit n-1. */
    for (int pass = 0; pass < 2; pass++) {
        uint64_t from = pass == 0 ? start - 1 : 0;
        uint64_t to = pass == 0 ? ds->inode_count : start - 1;
        for (uint64_t bm = from / DFS_BITS_PER_BLOCK; bm * DFS_BITS_PER_BLOCK < to; bm++) {
            uint64_t base = bm * DFS_BITS_PER_BLOCK;
            uint32_t lo = from > base ? (uint32_t)(from - base) : 0;
            uint32_t hi = to - base < DFS_BITS_PER_BLOCK ? (uint32_t)(to - base) : DFS_BITS_PER_BLOCK;
            struct buf *b = bread(fs->bd, ds->ibitmap_start + bm);
            if (IS_ERR(b)) return -EIO;
            int bit = find_zero(b->data, lo, hi);
            if (bit >= 0) {
                b->data[bit / 8] |= (uint8_t)(1u << (bit % 8));
                dfs_meta(fs, b);
                brelse(b);
                ds->free_inodes--;
                *out = (uint32_t)(base + (uint64_t)bit + 1);
                fs->ihint = *out + 1;
                return 0;
            }
            brelse(b);
        }
    }
    return -ENOSPC;
}

int dfs_free_inode(struct dfs_fs *fs, uint32_t ino)
{
    struct dfs_super *ds = &fs->ds;
    if (ino < DFS_FIRST_INO || ino > ds->inode_count) {
        dfs_error(fs, "freeing a bad inode number", ino);
        return -EIO;
    }
    uint64_t bit = ino - 1;
    struct buf *b = bread(fs->bd, ds->ibitmap_start + bit / DFS_BITS_PER_BLOCK);
    if (IS_ERR(b)) return -EIO;
    uint32_t k = (uint32_t)(bit % DFS_BITS_PER_BLOCK);
    if (!(b->data[k / 8] & (1u << (k % 8)))) {
        brelse(b);
        dfs_error(fs, "freeing a free inode", ino);
        return -EIO;
    }
    b->data[k / 8] &= (uint8_t)~(1u << (k % 8));
    dfs_meta(fs, b);
    brelse(b);
    ds->free_inodes++;
    if (ino < fs->ihint) fs->ihint = ino;
    return 0;
}

/* Count the bitmaps' zero bits (mount checks the superblock's counts). */
int dfs_count_free(struct dfs_fs *fs, uint64_t *blocks, uint32_t *inodes)
{
    struct dfs_super *ds = &fs->ds;
    uint64_t fb = 0, fi = 0;
    for (uint64_t bm = 0; bm < ds->bbitmap_blocks; bm++) {
        struct buf *b = bread(fs->bd, ds->bbitmap_start + bm);
        if (IS_ERR(b)) return -EIO;
        uint64_t base = bm * DFS_BITS_PER_BLOCK;
        for (uint32_t i = 0; i < DFS_BITS_PER_BLOCK && base + i < ds->block_count; i++)
            if (!(b->data[i / 8] & (1u << (i % 8)))) fb++;
        brelse(b);
    }
    for (uint64_t bm = 0; bm < ds->ibitmap_blocks; bm++) {
        struct buf *b = bread(fs->bd, ds->ibitmap_start + bm);
        if (IS_ERR(b)) return -EIO;
        uint64_t base = bm * DFS_BITS_PER_BLOCK;
        for (uint32_t i = 0; i < DFS_BITS_PER_BLOCK && base + i < ds->inode_count; i++)
            if (!(b->data[i / 8] & (1u << (i % 8)))) fi++;
        brelse(b);
    }
    *blocks = fb;
    *inodes = (uint32_t)fi;
    return 0;
}
