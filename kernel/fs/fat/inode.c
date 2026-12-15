/*
 * inode.c: FAT files as inodes: reading and writing their directory
 * entries, and walking and changing their cluster chains.
 *
 * Inode numbers are handed out as files are first seen and stay the same
 * while the volume is mounted; in-memory inodes are found again by the
 * position of their directory entry.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat.h"

#include <kernel/errno.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <lib/string.h>

static struct deck *bucket(struct fat_fs *fs, uint64_t ipos) { return &fs->ihash[(ipos >> 5) % FAT_IHASH]; }

static struct inode *ihash_find(struct fat_fs *fs, uint64_t ipos)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, bucket(fs, ipos)) {
        struct fat_ii *ii = deck_entry(pos, struct fat_ii, hash);
        if (ii->ipos == ipos) return ii->vfs;
    }
    return NULL;
}

void fat_rehash(struct fat_fs *fs, struct inode *ino, uint64_t ipos)
{
    struct fat_ii *ii = FII(ino);
    if (deck_node_linked(&ii->hash)) deck_remove(bucket(fs, ii->ipos), &ii->hash);
    ii->ipos = ipos;
    if (ipos) deck_push_back(bucket(fs, ipos), &ii->hash);
}

static uint32_t mode_of(uint8_t attr)
{
    if (attr & ATTR_DIR) return S_IFDIR | 0755;
    return S_IFREG | ((attr & ATTR_RO) ? 0555 : 0755);
}

uint32_t fat_count_clusters(struct fat_fs *fs, uint32_t c)
{
    uint32_t n = 0;
    while (fat_valid(fs, c) && n <= fs->clusters) {
        n++;
        uint32_t next;
        if (fat_get(fs, c, &next) || fat_is_eoc(fs, next)) break;
        c = next;
    }
    return n;
}

static struct fat_ii *new_ii(struct fat_fs *fs, struct inode *ino)
{
    struct fat_ii *ii = kzalloc(sizeof *ii);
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
    ino->iops = dir ? &fat_dir_iops : &fat_file_iops;
    ino->fops = dir ? &fat_dir_fops : &fat_file_fops;
}

static void dir_size(struct fat_fs *fs, struct inode *ino)
{
    struct fat_ii *ii = FII(ino);
    if (!ii->ipos && fs->bits != 32) ino->size = (uint64_t)fs->root_entries * 32;
    else ino->size = (uint64_t)fat_count_clusters(fs, ii->start) * fs->cluster_size;
    ino->blocks = ino->size / 512;
}

struct inode *fat_iget(struct fat_fs *fs, uint64_t ipos, const struct fat_dirent *de, int *err)
{
    struct inode *ino = ihash_find(fs, ipos);
    if (ino) return inode_get(ino);
    ino = inode_new(fs->sb, mode_of(de->attr));
    if (!ino) { *err = -ENOMEM; return NULL; }
    struct fat_ii *ii = new_ii(fs, ino);
    if (!ii) { kfree(ino); *err = -ENOMEM; return NULL; }
    ii->attr = de->attr;
    ii->lcase = de->lcase;
    ii->ctime = de->ctime;
    ii->cdate = de->cdate;
    ii->ctime_cs = de->ctime_cs;
    ii->start = de->start_lo | (fs->bits == 32 ? (uint32_t)de->start_hi << 16 : 0);
    if (ii->start && !fat_valid(fs, ii->start)) ii->start = 0;    /* a damaged entry reads as empty */
    ii->cache_clu = ii->start;
    fat_rehash(fs, ino, ipos);
    ino->mtime = fat_time_decode(de->date, de->time, 0, &ino->mtime_ns);
    ino->mtime_ns = 0;
    ino->ctime = ino->mtime;
    ino->atime = fat_time_decode(de->adate ? de->adate : de->date, 0, 0, NULL);
    ino->ctime_ns = ino->atime_ns = 0;
    ino->uid = ino->gid = 0;
    if (S_ISDIR(ino->mode)) {
        dir_size(fs, ino);
        int sub = fat_dir_count_subdirs(fs, ino);
        ino->nlink = 2 + (sub > 0 ? (uint32_t)sub : 0);
    } else {
        ino->size = de->size;
        uint64_t cs = fs->cluster_size;
        ino->blocks = (ino->size + cs - 1) / cs * cs / 512;
    }
    set_ops(ino);
    return ino;
}

struct inode *fat_root(struct fat_fs *fs, int *err)
{
    struct inode *ino = inode_new(fs->sb, S_IFDIR | 0755);
    if (!ino) { *err = -ENOMEM; return NULL; }
    struct fat_ii *ii = new_ii(fs, ino);
    if (!ii) { kfree(ino); *err = -ENOMEM; return NULL; }
    ino->ino = FAT_ROOT_INO;
    ii->attr = ATTR_DIR;
    ii->start = fs->bits == 32 ? fs->root_cluster : 0;
    ii->cache_clu = ii->start;
    ino->mtime = ino->ctime = ino->atime = fat_time_decode(0x21, 0, 0, NULL);   /* 1980-01-01 */
    ino->mtime_ns = ino->ctime_ns = ino->atime_ns = 0;
    dir_size(fs, ino);
    int sub = fat_dir_count_subdirs(fs, ino);
    if (sub < 0) {
        *err = sub;
        ino->priv = NULL;
        kfree(ii);
        ino->nlink = 0;
        inode_put(ino);
        return NULL;
    }
    ino->nlink = 2 + (uint32_t)sub;
    set_ops(ino);
    return ino;
}

void fat_fill_dirent(struct fat_fs *fs, struct inode *ino, struct fat_dirent *de)
{
    struct fat_ii *ii = FII(ino);
    de->attr = ii->attr;
    de->lcase = ii->lcase;
    de->ctime_cs = ii->ctime_cs;
    de->ctime = ii->ctime;
    de->cdate = ii->cdate;
    de->start_lo = (uint16_t)ii->start;
    de->start_hi = fs->bits == 32 ? (uint16_t)(ii->start >> 16) : 0;
    de->size = S_ISDIR(ino->mode) ? 0 : (uint32_t)ino->size;
    uint16_t d, t;
    fat_time_encode(ino->mtime, ino->mtime_ns, &d, &t, NULL);
    de->date = d;
    de->time = t;
    fat_time_encode(ino->atime, 0, &d, &t, NULL);
    de->adate = d;
}

int fat_write_inode(struct fat_fs *fs, struct inode *ino)
{
    struct fat_ii *ii = FII(ino);
    if (!ii || !ii->ipos) return 0;
    if (fs->readonly) return -EROFS;
    /* The VFS changes mode bits directly: write permission is the read-only attribute. */
    if (!S_ISDIR(ino->mode)) {
        if (ino->mode & 0222) ii->attr &= (uint8_t)~ATTR_RO;
        else ii->attr |= ATTR_RO;
        ino->mode = (ino->mode & S_IFMT) | ((ii->attr & ATTR_RO) ? 0555 : 0755);
    } else {
        ino->mode = S_IFDIR | 0755;
    }
    ino->uid = ino->gid = 0;
    struct buf *b;
    struct fat_dirent *de = (struct fat_dirent *)fat_map(fs, ii->ipos, true, &b);
    if (!de) return -EIO;
    fat_fill_dirent(fs, ino, de);
    fat_dirty(fs, b, de, 32);
    brelse(b);
    return 0;
}

int fat_bmap(struct fat_fs *fs, struct inode *ino, uint32_t idx, bool create, uint32_t *out, bool *fresh)
{
    struct fat_ii *ii = FII(ino);
    if (fresh) *fresh = false;
    if (!ii->start) {
        if (!create) { *out = 0; return 0; }
        uint32_t c;
        int r = fat_alloc(fs, 0, idx > 0 || S_ISDIR(ino->mode), &c);
        if (r) return r;
        ii->start = c;
        ii->cache_idx = 0;
        ii->cache_clu = c;
        if (idx == 0 && fresh) *fresh = true;
    }
    uint32_t cur = ii->start, i = 0;
    if (ii->cache_clu && ii->cache_idx <= idx && fat_valid(fs, ii->cache_clu)) {
        cur = ii->cache_clu;
        i = ii->cache_idx;
    }
    while (i < idx) {
        uint32_t next;
        if (fat_get(fs, cur, &next)) return -EIO;
        if (fat_is_eoc(fs, next)) {
            if (!create) { *out = 0; return 0; }
            bool last = i + 1 == idx;
            int r = fat_alloc(fs, cur, !last || S_ISDIR(ino->mode), &next);
            if (r) return r;
            if (last && fresh) *fresh = true;
        } else if (!fat_valid(fs, next)) {
            fat_error(fs, "chain points outside the volume, at cluster", cur);
            return -EIO;
        }
        cur = next;
        if (++i > fs->clusters) {
            fat_error(fs, "chain has a loop, at cluster", cur);
            return -EIO;
        }
    }
    ii->cache_idx = i;
    ii->cache_clu = cur;
    *out = cur;
    return 0;
}

int fat_truncate_clusters(struct fat_fs *fs, struct inode *ino, uint64_t size)
{
    struct fat_ii *ii = FII(ino);
    uint64_t keep = (size + fs->cluster_size - 1) / fs->cluster_size;
    ii->cache_idx = 0;
    ii->cache_clu = ii->start;
    if (!ii->start) return 0;
    if (keep == 0) {
        uint32_t s = ii->start;
        ii->start = 0;
        ii->cache_clu = 0;
        return fat_free_chain(fs, s);
    }
    uint32_t last;
    int r = fat_bmap(fs, ino, (uint32_t)(keep - 1), false, &last, NULL);
    if (r || !last) return r;
    uint32_t next;
    if (fat_get(fs, last, &next)) return -EIO;
    if (fat_is_eoc(fs, next)) return 0;
    if (fat_set(fs, last, fat_eoc(fs))) return -EIO;
    ii->cache_idx = 0;
    ii->cache_clu = ii->start;
    return fat_valid(fs, next) ? fat_free_chain(fs, next) : 0;
}

void fat_evict(struct inode *ino)
{
    struct fat_fs *fs = FFS(ino);
    struct fat_ii *ii = FII(ino);
    if (!ii) return;
    bool locked = !(fs->lock.locked && fs->lock.owner == current);
    if (locked) fat_lock(fs);
    if (ino->nlink == 0 && !fs->readonly && ii->start) fat_free_chain(fs, ii->start);
    if (deck_node_linked(&ii->hash)) deck_remove(bucket(fs, ii->ipos), &ii->hash);
    ino->priv = NULL;
    kfree(ii);
    if (locked) fat_unlock(fs);
}
