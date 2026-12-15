/*
 * alloc.c: ext4 block and inode bitmaps.
 *
 * mke2fs leaves the bitmaps of unused groups unwritten (BLOCK_UNINIT,
 * INODE_UNINIT); such a bitmap is worked out in memory the way Linux does
 * it, and written for real the first time something in the group is
 * taken.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ext4.h"

#include <kernel/errno.h>
#include <kernel/slab.h>
#include <lib/string.h>

static bool is_power_of(uint32_t n, uint32_t base)
{
    while (n > 1 && n % base == 0) n /= base;
    return n == 1;
}

bool ext4_group_has_super(struct ext4_fs *fs, uint32_t g)
{
    if (g == 0) return true;
    if (fs->es.feature_compat & COMPAT_SPARSE_SUPER2) return g == fs->es.backup_bgs[0] || g == fs->es.backup_bgs[1];
    if (!(fs->es.feature_ro_compat & RO_COMPAT_SPARSE_SUPER)) return true;
    return is_power_of(g, 3) || is_power_of(g, 5) || is_power_of(g, 7);
}

static inline bool test_bit(const uint8_t *m, uint32_t i) { return m[i / 8] & (1u << (i % 8)); }
static inline void set_bit(uint8_t *m, uint32_t i) { m[i / 8] |= (uint8_t)(1u << (i % 8)); }
static inline void clear_bit(uint8_t *m, uint32_t i) { m[i / 8] &= (uint8_t)~(1u << (i % 8)); }

static uint64_t group_first(struct ext4_fs *fs, uint32_t g)
{
    return fs->es.first_data_block + (uint64_t)g * fs->bpg;
}

static uint32_t group_blocks(struct ext4_fs *fs, uint32_t g)
{
    uint64_t left = fs->blocks_count - group_first(fs, g);
    return left < fs->bpg ? (uint32_t)left : fs->bpg;
}

void ext4_bitmap_csum(struct ext4_fs *fs, uint32_t g, const uint8_t *bitmap, bool inode)
{
    if (!fs->has_csum) return;
    struct ext4_group_desc *gd = ext4_gd(fs, g);
    uint32_t c = ext4_csum(fs->csum_seed, bitmap, (inode ? fs->ipg : fs->bpg) / 8);
    bool big = fs->desc_size >= 64;
    if (inode) {
        gd->inode_bitmap_csum_lo = (uint16_t)c;
        if (big) gd->inode_bitmap_csum_hi = (uint16_t)(c >> 16);
    } else {
        gd->block_bitmap_csum_lo = (uint16_t)c;
        if (big) gd->block_bitmap_csum_hi = (uint16_t)(c >> 16);
    }
}

static void mark_range(uint8_t *map, uint64_t first, uint32_t count, uint64_t blk, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
        if (blk + i >= first && blk + i < first + count) set_bit(map, (uint32_t)(blk + i - first));
}

/* What Linux's ext4_init_block_bitmap computes for an uninitialized group. */
static void init_block_bitmap(struct ext4_fs *fs, uint32_t g, uint8_t *map)
{
    memset(map, 0, fs->block_size);
    uint64_t first = group_first(fs, g);
    uint32_t count = group_blocks(fs, g);
    if (ext4_group_has_super(fs, g)) {
        uint32_t per = fs->block_size / fs->desc_size;
        uint64_t gdt = (fs->groups + per - 1) / per;
        mark_range(map, first, count, first, 1 + gdt + fs->es.reserved_gdt_blocks);
    }
    uint64_t itable_blocks = ((uint64_t)fs->ipg * fs->inode_size + fs->block_size - 1) / fs->block_size;
    for (uint32_t o = 0; o < fs->groups; o++) {
        struct ext4_group_desc *gd = ext4_gd(fs, o);
        mark_range(map, first, count, ext4_gd_block_bitmap(fs, gd), 1);
        mark_range(map, first, count, ext4_gd_inode_bitmap(fs, gd), 1);
        mark_range(map, first, count, ext4_gd_inode_table(fs, gd), itable_blocks);
    }
    for (uint32_t i = count; i < fs->block_size * 8; i++) set_bit(map, i);
}

/* The group's bitmap, read or worked out; held in a buffer. */
static struct buf *load_bitmap(struct ext4_fs *fs, uint32_t g, bool inode, uint8_t **map)
{
    struct ext4_group_desc *gd = ext4_gd(fs, g);
    uint64_t blk = inode ? ext4_gd_inode_bitmap(fs, gd) : ext4_gd_block_bitmap(fs, gd);
    uint16_t uninit = inode ? BG_INODE_UNINIT : BG_BLOCK_UNINIT;
    bool csummed = fs->has_csum || fs->has_gdt_csum;
    struct buf *b;
    if (csummed && (gd->flags & uninit)) {
        b = ext4_bget(fs, blk, map);
        if (IS_ERR(b)) return b;
        if (inode) {
            memset(*map, 0, fs->block_size);
            for (uint32_t i = fs->ipg; i < fs->block_size * 8; i++) set_bit(*map, i);
        } else {
            init_block_bitmap(fs, g, *map);
        }
        b->flags |= B_VALID;
    } else {
        b = ext4_bread(fs, blk, map);
    }
    return b;
}

/* After a change: the bitmap is real now, and its checksum and the
 * descriptor follow. */
static void bitmap_changed(struct ext4_fs *fs, uint32_t g, struct buf *b, uint8_t *map, bool inode)
{
    struct ext4_group_desc *gd = ext4_gd(fs, g);
    gd->flags &= (uint16_t)~(inode ? BG_INODE_UNINIT : BG_BLOCK_UNINIT);
    ext4_bitmap_csum(fs, g, map, inode);
    ext4_dirty(fs, b, true);
    ext4_gd_mark(fs, g);
}

static int64_t find_zero(const uint8_t *map, uint32_t from, uint32_t limit)
{
    for (uint32_t i = from; i < limit; i++) {
        if ((i % 8) == 0 && i + 8 <= limit && map[i / 8] == 0xFF) { i += 7; continue; }
        if (!test_bit(map, i)) return i;
    }
    return -1;
}

int ext4_alloc_block(struct ext4_fs *fs, uint64_t goal, uint64_t *out)
{
    if (fs->readonly) return -EROFS;
    if (goal < fs->es.first_data_block || goal >= fs->blocks_count) goal = fs->alloc_hint;
    if (goal < fs->es.first_data_block || goal >= fs->blocks_count) goal = fs->es.first_data_block;
    uint32_t g0 = (uint32_t)((goal - fs->es.first_data_block) / fs->bpg);
    for (uint32_t k = 0; k <= fs->groups; k++) {
        uint32_t g = (g0 + k) % fs->groups;
        struct ext4_group_desc *gd = ext4_gd(fs, g);
        uint32_t free = ext4_gd_get(fs, gd, GD_FREE_BLOCKS);
        if (!free) continue;
        uint8_t *map;
        struct buf *b = load_bitmap(fs, g, false, &map);
        if (IS_ERR(b)) return -EIO;
        uint32_t limit = group_blocks(fs, g);
        uint32_t start = (k == 0) ? (uint32_t)(goal - group_first(fs, g)) : 0;
        int64_t bit = find_zero(map, start, limit);
        if (bit < 0 && start) bit = find_zero(map, 0, start);
        if (bit < 0) {
            /* The descriptor counted free blocks the bitmap lacks. */
            brelse(b);
            ext4_error(fs, "group's free count does not match its bitmap", g);
            return -EIO;
        }
        set_bit(map, (uint32_t)bit);
        ext4_gd_set(fs, gd, GD_FREE_BLOCKS, free - 1);
        bitmap_changed(fs, g, b, map, false);
        brelse(b);
        *out = group_first(fs, g) + (uint64_t)bit;
        fs->alloc_hint = *out + 1;
        return 0;
    }
    return -ENOSPC;
}

int ext4_free_blocks(struct ext4_fs *fs, uint64_t blk, uint64_t count)
{
    while (count) {
        if (blk < fs->es.first_data_block || blk >= fs->blocks_count) {
            ext4_error(fs, "freeing a block out of range", blk);
            return -EIO;
        }
        uint32_t g = (uint32_t)((blk - fs->es.first_data_block) / fs->bpg);
        uint32_t bit = (uint32_t)(blk - group_first(fs, g));
        uint8_t *map;
        struct buf *b = load_bitmap(fs, g, false, &map);
        if (IS_ERR(b)) return -EIO;
        struct ext4_group_desc *gd = ext4_gd(fs, g);
        uint32_t free = ext4_gd_get(fs, gd, GD_FREE_BLOCKS);
        while (count && bit < group_blocks(fs, g)) {
            if (!test_bit(map, bit)) ext4_error(fs, "freeing a free block", blk);
            else { clear_bit(map, bit); free++; }
            bit++; blk++; count--;
        }
        ext4_gd_set(fs, gd, GD_FREE_BLOCKS, free);
        bitmap_changed(fs, g, b, map, false);
        brelse(b);
    }
    return 0;
}

int ext4_alloc_inode(struct ext4_fs *fs, uint32_t parent, bool dir, uint32_t *out)
{
    if (fs->readonly) return -EROFS;
    uint32_t g0 = parent ? (parent - 1) / fs->ipg : 0;
    if (dir) {
        /* Spread directories: the next group with room for files too. */
        uint64_t avg = 0;
        for (uint32_t g = 0; g < fs->groups; g++) avg += ext4_gd_get(fs, ext4_gd(fs, g), GD_FREE_INODES);
        avg /= fs->groups;
        for (uint32_t k = 1; k <= fs->groups; k++) {
            uint32_t g = (g0 + k) % fs->groups;
            struct ext4_group_desc *gd = ext4_gd(fs, g);
            if (ext4_gd_get(fs, gd, GD_FREE_INODES) >= avg && ext4_gd_get(fs, gd, GD_FREE_BLOCKS) > fs->bpg / 8) {
                g0 = g;
                break;
            }
        }
    }
    for (uint32_t k = 0; k < fs->groups; k++) {
        uint32_t g = (g0 + k) % fs->groups;
        struct ext4_group_desc *gd = ext4_gd(fs, g);
        uint32_t free = ext4_gd_get(fs, gd, GD_FREE_INODES);
        if (!free) continue;
        uint8_t *map;
        struct buf *b = load_bitmap(fs, g, true, &map);
        if (IS_ERR(b)) return -EIO;
        uint32_t from = 0;
        if (g == 0 && fs->es.first_ino > 1) from = fs->es.first_ino - 1;
        int64_t bit = find_zero(map, from, fs->ipg);
        if (bit < 0) {
            brelse(b);
            ext4_error(fs, "group's free inode count does not match its bitmap", g);
            return -EIO;
        }
        set_bit(map, (uint32_t)bit);
        ext4_gd_set(fs, gd, GD_FREE_INODES, free - 1);
        if (dir) ext4_gd_set(fs, gd, GD_USED_DIRS, ext4_gd_get(fs, gd, GD_USED_DIRS) + 1);
        if (fs->has_csum || fs->has_gdt_csum) {
            uint32_t unused = ext4_gd_get(fs, gd, GD_ITABLE_UNUSED);
            if ((uint32_t)bit >= fs->ipg - unused) ext4_gd_set(fs, gd, GD_ITABLE_UNUSED, fs->ipg - (uint32_t)bit - 1);
        }
        bitmap_changed(fs, g, b, map, true);
        brelse(b);
        *out = g * fs->ipg + (uint32_t)bit + 1;
        return 0;
    }
    return -ENOSPC;
}

int ext4_free_inode(struct ext4_fs *fs, uint32_t n, bool dir)
{
    if (n < 1 || n > fs->es.inodes_count) return -EINVAL;
    uint32_t g = (n - 1) / fs->ipg, bit = (n - 1) % fs->ipg;
    uint8_t *map;
    struct buf *b = load_bitmap(fs, g, true, &map);
    if (IS_ERR(b)) return -EIO;
    struct ext4_group_desc *gd = ext4_gd(fs, g);
    if (!test_bit(map, bit)) {
        ext4_error(fs, "freeing a free inode", n);
    } else {
        clear_bit(map, bit);
        ext4_gd_set(fs, gd, GD_FREE_INODES, ext4_gd_get(fs, gd, GD_FREE_INODES) + 1);
        if (dir) ext4_gd_set(fs, gd, GD_USED_DIRS, ext4_gd_get(fs, gd, GD_USED_DIRS) - 1);
    }
    bitmap_changed(fs, g, b, map, true);
    brelse(b);
    return 0;
}
