/*
 * alloc.c: the FAT and the allocation bitmap.
 *
 * In exFAT the bitmap says which clusters are in use; the FAT only says
 * which cluster follows which in a file that keeps a chain.  Entries of
 * the FAT for clusters of contiguous ("no FAT chain") files, and for free
 * clusters, mean nothing.  Ditto writes 0 into the FAT for the clusters
 * it frees, which other implementations ignore.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <kernel/errno.h>
#include <lib/string.h>

bool ex_valid(struct exfat_fs *fs, uint32_t c) { return c >= 2 && c - 2 < fs->clusters; }

uint64_t ex_cluster_pos(struct exfat_fs *fs, uint32_t c)
{
    return fs->heap_start + (uint64_t)(c - 2) * fs->cluster_size;
}

int ex_fat_get(struct exfat_fs *fs, uint32_t c, uint32_t *next)
{
    if (!ex_valid(fs, c)) {
        ex_error(fs, "cluster number out of range", c);
        return -EIO;
    }
    struct buf *b;
    uint8_t *p = ex_map(fs, fs->fat_start + (uint64_t)c * 4, true, &b);
    if (!p) return -EIO;
    *next = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    brelse(b);
    return 0;
}

int ex_fat_set(struct exfat_fs *fs, uint32_t c, uint32_t v)
{
    if (!ex_valid(fs, c)) {
        ex_error(fs, "cluster number out of range", c);
        return -EIO;
    }
    if (fs->readonly) return -EROFS;
    struct buf *b;
    uint8_t *p = ex_map(fs, fs->fat_start + (uint64_t)c * 4, true, &b);
    if (!p) return -EIO;
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
    ex_dirty(fs, b, p, 4);
    brelse(b);
    return 0;
}

/* Byte `i` of the bitmap. */
static uint8_t *bit_byte(struct exfat_fs *fs, uint32_t i, struct buf **b)
{
    uint32_t k = i / fs->cluster_size;
    if (!fs->bitmap || k >= fs->bitmap_n) {
        ex_error(fs, "the allocation bitmap is too short for cluster", (uint64_t)i * 8 + 2);
        return NULL;
    }
    return ex_map(fs, ex_cluster_pos(fs, fs->bitmap[k]) + i % fs->cluster_size, true, b);
}

int ex_bit_get(struct exfat_fs *fs, uint32_t c, bool *used)
{
    if (!ex_valid(fs, c)) return -EIO;
    struct buf *b;
    uint8_t *p = bit_byte(fs, (c - 2) / 8, &b);
    if (!p) return -EIO;
    *used = (*p >> ((c - 2) % 8)) & 1;
    brelse(b);
    return 0;
}

int ex_bit_set(struct exfat_fs *fs, uint32_t c, bool used)
{
    if (!ex_valid(fs, c)) {
        ex_error(fs, "cluster number out of range", c);
        return -EIO;
    }
    if (fs->readonly) return -EROFS;
    struct buf *b;
    uint8_t *p = bit_byte(fs, (c - 2) / 8, &b);
    if (!p) return -EIO;
    uint8_t m = (uint8_t)(1u << ((c - 2) % 8));
    bool was = *p & m;
    if (was == used) {
        brelse(b);
        ex_error(fs, used ? "allocating a cluster already in use:" : "freeing a free cluster:", c);
        return -EIO;
    }
    *p = used ? *p | m : *p & (uint8_t)~m;
    ex_dirty(fs, b, p, 1);
    brelse(b);
    if (used) fs->free_count--;
    else fs->free_count++;
    return 0;
}

int ex_count_free(struct exfat_fs *fs)
{
    uint32_t used = 0, first = 0, nbytes = (fs->clusters + 7) / 8;
    for (uint32_t i = 0; i < nbytes;) {
        struct buf *b;
        uint8_t *p = bit_byte(fs, i, &b);
        if (!p) return -EIO;
        /* to the end of this cached block, this bitmap cluster or the bitmap */
        uint64_t dpos = ex_cluster_pos(fs, fs->bitmap[i / fs->cluster_size]) + i % fs->cluster_size;
        uint32_t n = (uint32_t)MIN(MIN((uint64_t)BC_SIZE - dpos % BC_SIZE, fs->cluster_size - i % fs->cluster_size),
                                   (uint64_t)nbytes - i);
        for (uint32_t k = 0; k < n; k++) {
            uint8_t v = p[k];
            uint32_t idx = i + k;
            if (idx == nbytes - 1 && fs->clusters % 8) v &= (uint8_t)((1u << (fs->clusters % 8)) - 1);
            used += (uint32_t)__builtin_popcount(v);
            if (!first && v != 0xFF) {
                for (int bit = 0; bit < 8; bit++)
                    if (!(v >> bit & 1) && idx * 8 + (uint32_t)bit < fs->clusters) {
                        first = idx * 8 + (uint32_t)bit + 2;
                        break;
                    }
            }
        }
        brelse(b);
        i += n;
    }
    fs->free_count = fs->clusters - used;
    fs->next_free = first ? first : 2;
    return 0;
}

static int zero_cluster(struct exfat_fs *fs, uint32_t c)
{
    uint64_t pos = ex_cluster_pos(fs, c), end = pos + fs->cluster_size;
    while (pos < end) {
        uint64_t n = MIN(end - pos, BC_SIZE - pos % BC_SIZE);
        struct buf *b;
        uint8_t *p = ex_map(fs, pos, !(pos % BC_SIZE == 0 && n == BC_SIZE), &b);
        if (!p) return -EIO;
        memset(p, 0, n);
        ex_dirty(fs, b, p, (uint32_t)n);
        brelse(b);
        pos += n;
    }
    return 0;
}

int ex_alloc(struct exfat_fs *fs, uint32_t prev, bool zero, uint32_t *out)
{
    if (fs->readonly) return -EROFS;
    if (fs->free_count == 0) return -ENOSPC;
    uint32_t c = ex_valid(fs, fs->next_free) ? fs->next_free : 2;
    for (uint32_t tried = 0; tried < fs->clusters + 8;) {
        if (!ex_valid(fs, c)) c = 2;
        struct buf *b;
        uint8_t *p = bit_byte(fs, (c - 2) / 8, &b);
        if (!p) return -EIO;
        uint8_t v = *p;
        brelse(b);
        uint32_t bit = (c - 2) % 8;
        if (v == 0xFF && bit == 0) {
            /* a whole byte in use: skip it */
            tried += 8;
            c += 8;
        } else if (v >> bit & 1) {
            tried++;
            c++;
        } else {
            if (ex_bit_set(fs, c, true)) return -EIO;
            if (ex_fat_set(fs, c, EX_EOC)) return -EIO;
            if (zero && zero_cluster(fs, c)) return -EIO;
            if (prev && ex_fat_set(fs, prev, c)) return -EIO;
            fs->next_free = ex_valid(fs, c + 1) ? c + 1 : 2;
            *out = c;
            return 0;
        }
    }
    fs->free_count = 0;
    return -ENOSPC;
}

int ex_free(struct exfat_fs *fs, uint32_t start, bool contig, uint64_t n)
{
    if (fs->readonly) return -EROFS;
    uint32_t c = start;
    for (uint64_t i = 0; i < n; i++) {
        if (!ex_valid(fs, c)) {
            ex_error(fs, "freeing a cluster out of range:", c);
            return -EIO;
        }
        uint32_t next = c + 1;
        if (!contig) {
            if (ex_fat_get(fs, c, &next)) return -EIO;
            if (ex_fat_set(fs, c, 0)) return -EIO;
        }
        if (ex_bit_set(fs, c, false)) return -EIO;
        if (!contig && next == EX_EOC) break;
        if (!contig && i + 1 > fs->clusters) {
            ex_error(fs, "chain has a loop, at cluster", c);
            return -EIO;
        }
        c = next;
    }
    return 0;
}
