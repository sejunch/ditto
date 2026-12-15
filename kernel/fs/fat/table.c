/*
 * table.c: the file allocation table.
 *
 * Entry c of the table holds the number of the cluster after c in its
 * file, an end-of-chain mark, 0 for a free cluster or a "bad cluster"
 * mark.  FAT12 packs two entries into three bytes (an entry may straddle
 * a sector, and so a cached block); FAT16 and FAT32 entries are 2 and 4
 * bytes, and FAT32 keeps the top 4 bits of each entry as they were.
 * Every copy of the table is written alike unless a FAT32 volume has
 * turned mirroring off, in which case only the active copy is used.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <lib/string.h>

#define FAT16_CLEAN 0x8000u
#define FAT32_CLEAN 0x08000000u

bool fat_valid(struct fat_fs *fs, uint32_t c) { return c >= 2 && c <= fs->clusters + 1; }

uint32_t fat_eoc(struct fat_fs *fs)
{
    return fs->bits == 12 ? 0xFFF : fs->bits == 16 ? 0xFFFF : 0x0FFFFFFF;
}

bool fat_is_eoc(struct fat_fs *fs, uint32_t v)
{
    return fs->bits == 12 ? v >= 0xFF8 : fs->bits == 16 ? v >= 0xFFF8 : v >= 0x0FFFFFF8;
}

uint64_t fat_cluster_pos(struct fat_fs *fs, uint32_t c)
{
    return fs->data_start + (uint64_t)(c - 2) * fs->cluster_size;
}

static uint64_t copy_start(struct fat_fs *fs, uint32_t copy)
{
    return fs->fat_start + (uint64_t)copy * fs->fat_bytes;
}

static int byte_rw(struct fat_fs *fs, uint64_t pos, uint8_t *v, bool write)
{
    struct buf *b;
    uint8_t *p = fat_map(fs, pos, true, &b);
    if (!p) return -EIO;
    if (write) {
        *p = *v;
        fat_dirty(fs, b, p, 1);
    } else {
        *v = *p;
    }
    brelse(b);
    return 0;
}

/* Entry c of one copy of the table (raw: FAT32 keeps its top bits). */
static int raw_get(struct fat_fs *fs, uint32_t copy, uint32_t c, uint32_t *v)
{
    uint64_t base = copy_start(fs, copy);
    if (fs->bits == 12) {
        uint64_t off = base + c + c / 2;
        uint8_t lo, hi;
        if (byte_rw(fs, off, &lo, false) || byte_rw(fs, off + 1, &hi, false)) return -EIO;
        uint32_t w = lo | (uint32_t)hi << 8;
        *v = (c & 1) ? w >> 4 : w & 0xFFF;
        return 0;
    }
    uint32_t sz = fs->bits / 8;
    struct buf *b;
    uint8_t *p = fat_map(fs, base + (uint64_t)c * sz, true, &b);
    if (!p) return -EIO;
    *v = sz == 2 ? (uint32_t)(p[0] | p[1] << 8) : (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
    brelse(b);
    return 0;
}

static int raw_set(struct fat_fs *fs, uint32_t copy, uint32_t c, uint32_t v)
{
    uint64_t base = copy_start(fs, copy);
    if (fs->bits == 12) {
        uint64_t off = base + c + c / 2;
        uint8_t lo, hi;
        if (byte_rw(fs, off, &lo, false) || byte_rw(fs, off + 1, &hi, false)) return -EIO;
        uint32_t w = lo | (uint32_t)hi << 8;
        w = (c & 1) ? (w & 0x000F) | (v & 0xFFF) << 4 : (w & 0xF000) | (v & 0xFFF);
        lo = (uint8_t)w;
        hi = (uint8_t)(w >> 8);
        if (byte_rw(fs, off, &lo, true) || byte_rw(fs, off + 1, &hi, true)) return -EIO;
        return 0;
    }
    uint32_t sz = fs->bits / 8;
    struct buf *b;
    uint8_t *p = fat_map(fs, base + (uint64_t)c * sz, true, &b);
    if (!p) return -EIO;
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    if (sz == 4) {
        p[2] = (uint8_t)(v >> 16);
        p[3] = (uint8_t)((p[3] & 0xF0) | ((v >> 24) & 0x0F));
    }
    fat_dirty(fs, b, p, sz);
    brelse(b);
    return 0;
}

int fat_get(struct fat_fs *fs, uint32_t c, uint32_t *next)
{
    if (!fat_valid(fs, c)) {
        fat_error(fs, "cluster number out of range", c);
        return -EIO;
    }
    int r = raw_get(fs, fs->mirror ? 0 : fs->active_fat, c, next);
    if (!r && fs->bits == 32) *next &= 0x0FFFFFFF;
    return r;
}

int fat_set(struct fat_fs *fs, uint32_t c, uint32_t v)
{
    if (!fat_valid(fs, c)) {
        fat_error(fs, "cluster number out of range", c);
        return -EIO;
    }
    if (fs->readonly) return -EROFS;
    if (!fs->mirror) return raw_set(fs, fs->active_fat, c, v);
    for (uint32_t i = 0; i < fs->fats; i++)
        if (raw_set(fs, i, c, v)) return -EIO;
    return 0;
}

/* The clean-shutdown bit Windows keeps in entry 1 (FAT16 and FAT32). */
int fat_set_clean(struct fat_fs *fs, bool clean)
{
    if (fs->bits == 12) return 0;
    uint32_t bit = fs->bits == 16 ? FAT16_CLEAN : FAT32_CLEAN;
    for (uint32_t i = 0; i < fs->fats; i++) {
        if (!fs->mirror && i != fs->active_fat) continue;
        uint32_t v;
        if (raw_get(fs, i, 1, &v)) return -EIO;
        v = clean ? v | bit : v & ~bit;
        if (fs->bits == 32) {
            /* raw_set keeps the top nibble: write the bit through byte 3 */
            struct buf *b;
            uint8_t *p = fat_map(fs, copy_start(fs, i) + 4, true, &b);
            if (!p) return -EIO;
            p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
            fat_dirty(fs, b, p, 4);
            brelse(b);
        } else if (raw_set(fs, i, 1, v)) {
            return -EIO;
        }
    }
    return 0;
}

bool fat_clean_bit(struct fat_fs *fs);
bool fat_clean_bit(struct fat_fs *fs)
{
    if (fs->bits == 12) return true;
    uint32_t v;
    if (raw_get(fs, fs->mirror ? 0 : fs->active_fat, 1, &v)) return false;
    return v & (fs->bits == 16 ? FAT16_CLEAN : FAT32_CLEAN);
}

int fat_count_free(struct fat_fs *fs)
{
    uint32_t n = 0, first = 0;
    for (uint32_t c = 2; c <= fs->clusters + 1; c++) {
        uint32_t v;
        if (fat_get(fs, c, &v)) return -EIO;
        if (v == 0) {
            n++;
            if (!first) first = c;
        }
    }
    fs->free_count = n;
    fs->next_free = first ? first : 2;
    return 0;
}

static int zero_cluster(struct fat_fs *fs, uint32_t c)
{
    uint64_t pos = fat_cluster_pos(fs, c), end = pos + fs->cluster_size;
    while (pos < end) {
        uint64_t n = MIN(end - pos, BC_SIZE - pos % BC_SIZE);
        struct buf *b;
        uint8_t *p = fat_map(fs, pos, !(pos % BC_SIZE == 0 && n == BC_SIZE), &b);
        if (!p) return -EIO;
        memset(p, 0, n);
        fat_dirty(fs, b, p, (uint32_t)n);
        brelse(b);
        pos += n;
    }
    return 0;
}

/* A free cluster, marked as the end of its chain and linked after prev
 * (if prev is not 0); zero-filled if asked. */
int fat_alloc(struct fat_fs *fs, uint32_t prev, bool zero, uint32_t *out)
{
    if (fs->readonly) return -EROFS;
    if (fs->free_count == 0) return -ENOSPC;
    uint32_t total = fs->clusters, c = fs->next_free;
    if (!fat_valid(fs, c)) c = 2;
    for (uint32_t tried = 0; tried < total; tried++, c++) {
        if (c > fs->clusters + 1) c = 2;
        uint32_t v;
        if (fat_get(fs, c, &v)) return -EIO;
        if (v) continue;
        if (fat_set(fs, c, fat_eoc(fs))) return -EIO;
        if (zero && zero_cluster(fs, c)) return -EIO;
        if (prev && fat_set(fs, prev, c)) return -EIO;
        if (fs->free_count != UINT32_MAX) fs->free_count--;
        fs->next_free = c + 1 > fs->clusters + 1 ? 2 : c + 1;
        fs->fsinfo_dirty = true;
        *out = c;
        return 0;
    }
    fs->free_count = 0;
    fs->fsinfo_dirty = true;
    return -ENOSPC;
}

int fat_free_chain(struct fat_fs *fs, uint32_t c)
{
    uint32_t steps = 0;
    while (fat_valid(fs, c)) {
        uint32_t next;
        if (fat_get(fs, c, &next)) return -EIO;
        if (next == 0) {
            fat_error(fs, "chain runs into a free cluster", c);
            return -EIO;
        }
        if (fat_set(fs, c, 0)) return -EIO;
        if (fs->free_count != UINT32_MAX) fs->free_count++;
        fs->fsinfo_dirty = true;
        if (fat_is_eoc(fs, next)) break;
        if (++steps > fs->clusters) {
            fat_error(fs, "chain has a loop", c);
            return -EIO;
        }
        c = next;
    }
    return 0;
}
