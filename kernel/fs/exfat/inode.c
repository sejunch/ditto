/*
 * inode.c: exFAT files as inodes: their entry sets, and their clusters,
 * whether in a FAT chain or contiguous.
 *
 * An in-memory inode is found again by the position of its File entry.
 * A contiguous ("no FAT chain") file that has to grow is first given a
 * chain through the clusters it already has, then grows like any other;
 * one that shrinks stays contiguous.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <kernel/errno.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <lib/string.h>

#define EX_ROOT_INO 1

static struct deck *bucket(struct exfat_fs *fs, uint64_t key) { return &fs->ihash[(key >> 5) % EX_IHASH]; }

static struct inode *ihash_find(struct exfat_fs *fs, uint64_t key)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, bucket(fs, key)) {
        struct exfat_ii *ii = deck_entry(pos, struct exfat_ii, hash);
        if (ii->key == key) return ii->vfs;
    }
    return NULL;
}

void ex_rehash(struct exfat_fs *fs, struct inode *ino, uint64_t key)
{
    struct exfat_ii *ii = EXII(ino);
    if (deck_node_linked(&ii->hash)) deck_remove(bucket(fs, ii->key), &ii->hash);
    ii->key = key;
    if (key) deck_push_back(bucket(fs, key), &ii->hash);
}

static uint32_t mode_of(uint16_t attr)
{
    if (attr & EX_ATTR_DIR) return S_IFDIR | 0755;
    return S_IFREG | ((attr & EX_ATTR_RO) ? 0555 : 0755);
}

static uint64_t nclusters(struct exfat_fs *fs, uint64_t size)
{
    return (size + fs->cluster_size - 1) / fs->cluster_size;
}

uint64_t ex_alloc_size(struct exfat_fs *fs, struct inode *ino)
{
    return nclusters(fs, ino->size) * fs->cluster_size;
}

/* Clusters a contiguous file holds: what its size needs, and at least one. */
static uint64_t contig_count(struct exfat_fs *fs, struct inode *ino)
{
    uint64_t n = nclusters(fs, ino->size);
    return n ? n : 1;
}

static struct exfat_ii *new_ii(struct exfat_fs *fs, struct inode *ino)
{
    struct exfat_ii *ii = kzalloc(sizeof *ii);
    if (!ii) return NULL;
    ii->fs = fs;
    ii->vfs = ino;
    deck_node_init(&ii->hash);
    ino->priv = ii;
    return ii;
}

static void set_ops(struct inode *ino)
{
    bool dir = S_ISDIR(ino->mode);
    ino->iops = dir ? &ex_dir_iops : &ex_file_iops;
    ino->fops = dir ? &ex_dir_fops : &ex_file_fops;
}

static void set_blocks(struct exfat_fs *fs, struct inode *ino)
{
    ino->blocks = ex_alloc_size(fs, ino) / 512;
}

static void drop(struct inode *ino)
{
    kfree(ino->priv);
    ino->priv = NULL;
    ino->nlink = 0;
    inode_put(ino);
}

struct inode *ex_iget(struct exfat_fs *fs, const struct ex_set *s, uint64_t parent, int *err)
{
    struct inode *ino = ihash_find(fs, s->pos[0]);
    if (ino) return inode_get(ino);
    ino = inode_new(fs->sb, mode_of(s->file.attr));
    if (!ino) { *err = -ENOMEM; return NULL; }
    struct exfat_ii *ii = new_ii(fs, ino);
    if (!ii) { kfree(ino); *err = -ENOMEM; return NULL; }
    memcpy(ii->set, s->pos, sizeof ii->set);
    ii->nset = s->n;
    ii->attr = s->file.attr;
    ii->flags = s->stream.flags;
    ii->start = s->stream.start;
    ii->valid = s->stream.valid;
    ii->ctime = s->file.ctime;
    ii->ctime_10ms = s->file.ctime_10ms;
    ii->ctime_off = s->file.ctime_off;
    ii->parent = parent;
    ino->size = s->stream.size;
    if (ii->valid > ino->size) ii->valid = ino->size;
    if (ii->start && !ex_valid(fs, ii->start)) {
        ex_error(fs, "a file's first cluster is out of range:", ii->start);
        ii->start = 0;
        ino->size = ii->valid = 0;
    }
    if (!ii->start && ino->size) {
        ex_error(fs, "a file has a size but no clusters, size", ino->size);
        ino->size = ii->valid = 0;
    }
    if ((ii->flags & EX_NO_FAT_CHAIN) && ii->start && ii->start - 2 + contig_count(fs, ino) > fs->clusters) {
        ex_error(fs, "a contiguous file runs past the end of the volume, at cluster", ii->start);
        ino->size = ii->valid = 0;
    }
    ii->cache_clu = ii->start;
    ex_rehash(fs, ino, s->pos[0]);
    ino->mtime = ex_time_decode(s->file.mtime, s->file.mtime_10ms, s->file.mtime_off, &ino->mtime_ns);
    ino->ctime = ino->mtime;
    ino->ctime_ns = ino->mtime_ns;
    ino->atime = ex_time_decode(s->file.atime, 0, s->file.atime_off, &ino->atime_ns);
    ino->uid = ino->gid = 0;
    set_blocks(fs, ino);
    if (S_ISDIR(ino->mode)) {
        if (ino->size % fs->cluster_size || !ino->size) {
            ex_error(fs, "a directory's size is not a whole number of clusters:", ino->size);
            ino->size = ii->start ? fs->cluster_size : 0;
        }
        int sub = ex_dir_count_subdirs(fs, ino);
        if (sub < 0) { *err = sub; ex_rehash(fs, ino, 0); drop(ino); return NULL; }
        ino->nlink = 2 + (uint32_t)sub;
    }
    set_ops(ino);
    return ino;
}

struct inode *ex_root(struct exfat_fs *fs, int *err)
{
    struct inode *ino = inode_new(fs->sb, S_IFDIR | 0755);
    if (!ino) { *err = -ENOMEM; return NULL; }
    struct exfat_ii *ii = new_ii(fs, ino);
    if (!ii) { kfree(ino); *err = -ENOMEM; return NULL; }
    ino->ino = EX_ROOT_INO;
    ii->attr = EX_ATTR_DIR;
    ii->flags = EX_ALLOC_POSSIBLE;
    ii->start = fs->root_cluster;
    ii->cache_clu = ii->start;
    ii->parent = EX_ROOT_INO;
    /* The root's size is the length of its chain. */
    uint32_t c = fs->root_cluster, n = 0;
    for (;;) {
        n++;
        uint32_t next;
        if (ex_fat_get(fs, c, &next)) { *err = -EIO; drop(ino); return NULL; }
        if (next == EX_EOC) break;
        if (!ex_valid(fs, next) || n > fs->clusters) {
            ex_error(fs, "the root directory's chain is broken, at cluster", c);
            *err = -EIO;
            drop(ino);
            return NULL;
        }
        c = next;
    }
    ino->size = (uint64_t)n * fs->cluster_size;
    ii->valid = ino->size;
    set_blocks(fs, ino);
    ino->mtime = ino->ctime = ino->atime = ex_time_decode(0x00210000, 0, 0, NULL);  /* 1980-01-01 */
    ino->mtime_ns = ino->ctime_ns = ino->atime_ns = 0;
    int sub = ex_dir_count_subdirs(fs, ino);
    if (sub < 0) { *err = sub; drop(ino); return NULL; }
    ino->nlink = 2 + (uint32_t)sub;
    set_ops(ino);
    return ino;
}

/* ---- writing the entry set back ---- */

static int rw_set(struct exfat_fs *fs, struct exfat_ii *ii, uint8_t *raw, bool write)
{
    for (int i = 0; i < ii->nset; i++) {
        struct buf *b;
        uint8_t *p = ex_map(fs, ii->set[i], true, &b);
        if (!p) return -EIO;
        if (write) {
            memcpy(p, raw + i * 32, 32);
            ex_dirty(fs, b, p, 32);
        } else {
            memcpy(raw + i * 32, p, 32);
        }
        brelse(b);
    }
    return 0;
}

int ex_write_inode(struct exfat_fs *fs, struct inode *ino)
{
    struct exfat_ii *ii = EXII(ino);
    if (!ii || !ii->key) return 0;
    if (fs->readonly) return -EROFS;
    /* The VFS changes mode bits directly: write permission is the read-only attribute. */
    if (!S_ISDIR(ino->mode)) {
        if (ino->mode & 0222) ii->attr &= (uint16_t)~EX_ATTR_RO;
        else ii->attr |= EX_ATTR_RO;
    }
    ino->mode = mode_of(ii->attr);
    ino->uid = ino->gid = 0;
    uint8_t raw[EX_SET_MAX * 32];
    int r = rw_set(fs, ii, raw, false);
    if (r) return r;
    struct ex_file *f = (struct ex_file *)raw;
    struct ex_stream *st = (struct ex_stream *)(raw + 32);
    if (f->type != EX_FILE || st->type != EX_STREAM) {
        ex_error(fs, "a file's entries changed under it, at byte", ii->set[0]);
        return -EIO;
    }
    f->attr = ii->attr;
    f->ctime = ii->ctime;
    f->ctime_10ms = ii->ctime_10ms;
    f->ctime_off = ii->ctime_off;
    uint32_t ts;
    uint8_t ms, off;
    ex_time_encode(ino->mtime, ino->mtime_ns, &ts, &ms, &off);
    f->mtime = ts;
    f->mtime_10ms = ms;
    f->mtime_off = off;
    ex_time_encode(ino->atime, 0, &ts, NULL, &off);
    f->atime = ts;
    f->atime_off = off;
    st->flags = ii->flags;
    st->start = ii->start;
    st->size = ino->size;
    st->valid = S_ISDIR(ino->mode) ? ino->size : ii->valid;
    uint16_t sum = ex_set_checksum(raw, ii->nset);
    f->checksum = sum;
    return rw_set(fs, ii, raw, true);
}

/* ---- clusters ---- */

static int to_chain(struct exfat_fs *fs, struct inode *ino)
{
    struct exfat_ii *ii = EXII(ino);
    uint64_t n = contig_count(fs, ino);
    for (uint64_t i = 0; i < n; i++)
        if (ex_fat_set(fs, ii->start + (uint32_t)i, i + 1 < n ? ii->start + (uint32_t)i + 1 : EX_EOC)) return -EIO;
    ii->flags &= (uint8_t)~EX_NO_FAT_CHAIN;
    ii->cache_idx = (uint32_t)(n - 1);
    ii->cache_clu = ii->start + (uint32_t)(n - 1);
    return 0;
}

int ex_bmap(struct exfat_fs *fs, struct inode *ino, uint32_t idx, bool create, uint32_t *out)
{
    struct exfat_ii *ii = EXII(ino);
    if (!ii->start) {
        if (!create) { *out = 0; return 0; }
        uint32_t c;
        int r = ex_alloc(fs, 0, idx > 0 || S_ISDIR(ino->mode), &c);
        if (r) return r;
        ii->start = c;
        ii->flags = (uint8_t)((ii->flags | EX_ALLOC_POSSIBLE) & ~EX_NO_FAT_CHAIN);
        ii->cache_idx = 0;
        ii->cache_clu = c;
    }
    if (ii->flags & EX_NO_FAT_CHAIN) {
        uint64_t n = contig_count(fs, ino);
        if (idx < n) {
            *out = ii->start + idx;
            return 0;
        }
        if (!create) { *out = 0; return 0; }
        int r = to_chain(fs, ino);
        if (r) return r;
    }
    uint32_t cur = ii->start, i = 0;
    if (ii->cache_clu && ii->cache_idx <= idx && ex_valid(fs, ii->cache_clu)) {
        cur = ii->cache_clu;
        i = ii->cache_idx;
    }
    while (i < idx) {
        uint32_t next;
        if (ex_fat_get(fs, cur, &next)) return -EIO;
        if (next == EX_EOC) {
            if (!create) { *out = 0; return 0; }
            bool last = i + 1 == idx;
            int r = ex_alloc(fs, cur, !last || S_ISDIR(ino->mode), &next);
            if (r) return r;
        } else if (!ex_valid(fs, next)) {
            ex_error(fs, "chain points outside the volume, at cluster", cur);
            return -EIO;
        }
        cur = next;
        if (++i > fs->clusters) {
            ex_error(fs, "chain has a loop, at cluster", cur);
            return -EIO;
        }
    }
    ii->cache_idx = i;
    ii->cache_clu = cur;
    *out = cur;
    return 0;
}

int ex_truncate_clusters(struct exfat_fs *fs, struct inode *ino, uint64_t size)
{
    struct exfat_ii *ii = EXII(ino);
    uint64_t keep = nclusters(fs, size);
    ii->cache_idx = 0;
    ii->cache_clu = ii->start;
    if (!ii->start) return 0;
    bool contig = ii->flags & EX_NO_FAT_CHAIN;
    if (keep == 0) {
        uint32_t s = ii->start;
        uint64_t n = contig ? contig_count(fs, ino) : UINT64_MAX;
        ii->start = 0;
        ii->cache_clu = 0;
        ii->flags &= (uint8_t)~EX_NO_FAT_CHAIN;
        return ex_free(fs, s, contig, n);
    }
    if (contig) {
        uint64_t old = contig_count(fs, ino);
        return keep < old ? ex_free(fs, ii->start + (uint32_t)keep, true, old - keep) : 0;
    }
    uint32_t last;
    int r = ex_bmap(fs, ino, (uint32_t)(keep - 1), false, &last);
    if (r || !last) return r;
    uint32_t next;
    if (ex_fat_get(fs, last, &next)) return -EIO;
    if (next == EX_EOC) return 0;
    if (ex_fat_set(fs, last, EX_EOC)) return -EIO;
    ii->cache_idx = 0;
    ii->cache_clu = ii->start;
    if (!ex_valid(fs, next)) {
        ex_error(fs, "chain points outside the volume, at cluster", last);
        return -EIO;
    }
    return ex_free(fs, next, false, UINT64_MAX);
}

void ex_evict(struct inode *ino)
{
    struct exfat_fs *fs = EXFS(ino);
    struct exfat_ii *ii = EXII(ino);
    if (!ii) return;
    bool locked = !(fs->lock.locked && fs->lock.owner == current);
    if (locked) ex_lock(fs);
    if (ino->nlink == 0 && !fs->readonly && ii->start) {
        bool contig = ii->flags & EX_NO_FAT_CHAIN;
        ex_free(fs, ii->start, contig, contig ? contig_count(fs, ino) : UINT64_MAX);
    }
    if (deck_node_linked(&ii->hash)) deck_remove(bucket(fs, ii->key), &ii->hash);
    ino->priv = NULL;
    kfree(ii);
    if (locked) ex_unlock(fs);
}
