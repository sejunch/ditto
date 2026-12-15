/*
 * dir.c: DittoFS directories, lists of records in whole blocks.
 *
 * A record is {inode, rec_len, name_len, type, name}; rec_len reaches to
 * the next record, so the records of a block cover it exactly.  Adding a
 * name takes the slack at the end of a record (or an unused one); removing
 * one gives its space to the record before it.  getdents positions are
 * byte offsets into the directory.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"

#include <kernel/errno.h>
#include <lib/string.h>

struct dscan {
    struct buf *b;                  /* the block holding the record (a reference) */
    struct dfs_dirent *d, *prev;
    uint64_t pos;                   /* byte offset of d in the directory */
};

static bool rec_ok(const struct dfs_dirent *d, uint32_t off)
{
    return d->rec_len >= DFS_DIRENT_HEADER && (d->rec_len & 3) == 0 &&
           off + d->rec_len <= DFS_BLOCK_SIZE && DFS_DIRENT_HEADER + d->name_len <= d->rec_len;
}

static int dir_block(struct dfs_fs *fs, struct inode *dir, uint64_t i, struct buf **out)
{
    uint64_t blk;
    int r = dfs_bmap(fs, dir, i, false, &blk, NULL);
    if (r) return r;
    if (!blk) {
        dfs_error(fs, "a directory has a hole", dir->ino);
        return -EIO;
    }
    struct buf *b = bread(fs->bd, blk);
    if (IS_ERR(b)) return -EIO;
    *out = b;
    return 0;
}

/* Find name; on success s->b holds a reference the caller releases. */
static int find(struct dfs_fs *fs, struct inode *dir, const char *name, struct dscan *s)
{
    size_t len = strlen(name);
    uint64_t nblocks = dir->size / DFS_BLOCK_SIZE;
    for (uint64_t i = 0; i < nblocks; i++) {
        struct buf *b;
        int r = dir_block(fs, dir, i, &b);
        if (r) return r;
        struct dfs_dirent *prev = NULL;
        for (uint32_t off = 0; off < DFS_BLOCK_SIZE; ) {
            struct dfs_dirent *d = (struct dfs_dirent *)(b->data + off);
            if (!rec_ok(d, off)) {
                brelse(b);
                dfs_error(fs, "a directory record is damaged in inode", dir->ino);
                return -EIO;
            }
            if (d->ino && d->name_len == len && memcmp(d->name, name, len) == 0) {
                s->b = b;
                s->d = d;
                s->prev = prev;
                s->pos = i * DFS_BLOCK_SIZE + off;
                return 0;
            }
            prev = d;
            off += d->rec_len;
        }
        brelse(b);
    }
    return -ENOENT;
}

int dfs_dir_lookup(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t *ino)
{
    struct dscan s;
    int r = find(fs, dir, name, &s);
    if (r) return r;
    *ino = s.d->ino;
    brelse(s.b);
    return 0;
}

static void put_rec(struct dfs_dirent *d, uint16_t rec_len, const char *name, uint32_t ino, uint8_t type)
{
    size_t len = strlen(name);
    d->ino = ino;
    d->rec_len = rec_len;
    d->name_len = (uint8_t)len;
    d->type = type;
    memcpy(d->name, name, len);
}

int dfs_dir_add(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint8_t type)
{
    size_t len = strlen(name);
    if (len == 0) return -ENOENT;
    if (len > DFS_NAME_MAX) return -ENAMETOOLONG;
    uint32_t need = DFS_REC_LEN(len);
    uint64_t nblocks = dir->size / DFS_BLOCK_SIZE;
    for (uint64_t i = 0; i < nblocks; i++) {
        struct buf *b;
        int r = dir_block(fs, dir, i, &b);
        if (r) return r;
        for (uint32_t off = 0; off < DFS_BLOCK_SIZE; ) {
            struct dfs_dirent *d = (struct dfs_dirent *)(b->data + off);
            if (!rec_ok(d, off)) {
                brelse(b);
                dfs_error(fs, "a directory record is damaged in inode", dir->ino);
                return -EIO;
            }
            uint32_t used = d->ino ? DFS_REC_LEN(d->name_len) : 0;
            if (d->rec_len - used >= need) {
                if (d->ino) {
                    struct dfs_dirent *n = (struct dfs_dirent *)(b->data + off + used);
                    put_rec(n, (uint16_t)(d->rec_len - used), name, ino, type);
                    d->rec_len = (uint16_t)used;
                } else {
                    put_rec(d, d->rec_len, name, ino, type);
                }
                dfs_meta(fs, b);
                brelse(b);
                return 0;
            }
            off += d->rec_len;
        }
        brelse(b);
    }
    /* No room: a new block. */
    uint64_t blk;
    int r = dfs_bmap(fs, dir, nblocks, true, &blk, NULL);
    if (r) return r;
    struct buf *b = bget(fs->bd, blk);
    if (IS_ERR(b)) return -ENOMEM;
    memset(b->data, 0, DFS_BLOCK_SIZE);
    put_rec((struct dfs_dirent *)b->data, DFS_BLOCK_SIZE, name, ino, type);
    dfs_meta(fs, b);
    brelse(b);
    dir->size += DFS_BLOCK_SIZE;
    return dfs_write_inode(fs, dir);
}

int dfs_dir_remove(struct dfs_fs *fs, struct inode *dir, const char *name)
{
    struct dscan s;
    int r = find(fs, dir, name, &s);
    if (r) return r;
    if (s.prev) s.prev->rec_len = (uint16_t)(s.prev->rec_len + s.d->rec_len);
    else s.d->ino = 0;
    dfs_meta(fs, s.b);
    brelse(s.b);
    return 0;
}

int dfs_dir_retarget(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint8_t type)
{
    struct dscan s;
    int r = find(fs, dir, name, &s);
    if (r) return r;
    s.d->ino = ino;
    s.d->type = type;
    dfs_meta(fs, s.b);
    brelse(s.b);
    return 0;
}

int dfs_dir_init(struct dfs_fs *fs, struct inode *dir, uint32_t parent)
{
    uint64_t blk;
    int r = dfs_bmap(fs, dir, 0, true, &blk, NULL);
    if (r) return r;
    struct buf *b = bget(fs->bd, blk);
    if (IS_ERR(b)) return -ENOMEM;
    memset(b->data, 0, DFS_BLOCK_SIZE);
    struct dfs_dirent *dot = (struct dfs_dirent *)b->data;
    put_rec(dot, 12, ".", (uint32_t)dir->ino, DT_DIR);
    put_rec((struct dfs_dirent *)(b->data + 12), DFS_BLOCK_SIZE - 12, "..", parent, DT_DIR);
    dfs_meta(fs, b);
    brelse(b);
    dir->size = DFS_BLOCK_SIZE;
    return dfs_write_inode(fs, dir);
}

int dfs_dir_empty(struct dfs_fs *fs, struct inode *dir, bool *empty)
{
    *empty = true;
    uint64_t nblocks = dir->size / DFS_BLOCK_SIZE;
    for (uint64_t i = 0; i < nblocks && *empty; i++) {
        struct buf *b;
        int r = dir_block(fs, dir, i, &b);
        if (r) return r;
        for (uint32_t off = 0; off < DFS_BLOCK_SIZE; ) {
            struct dfs_dirent *d = (struct dfs_dirent *)(b->data + off);
            if (!rec_ok(d, off)) { brelse(b); return -EIO; }
            bool dots = (d->name_len == 1 && d->name[0] == '.') ||
                        (d->name_len == 2 && d->name[0] == '.' && d->name[1] == '.');
            if (d->ino && !dots) { *empty = false; break; }
            off += d->rec_len;
        }
        brelse(b);
    }
    return 0;
}

int64_t dfs_dir_getdents(struct dfs_fs *fs, struct inode *dir, uint64_t *pos, void *kbuf, uint64_t len)
{
    uint64_t done = 0;
    while (*pos < dir->size) {
        uint64_t i = *pos / DFS_BLOCK_SIZE;
        uint32_t off = (uint32_t)(*pos % DFS_BLOCK_SIZE);
        struct buf *b;
        int r = dir_block(fs, dir, i, &b);
        if (r) return done ? (int64_t)done : r;
        bool full = false;
        while (off < DFS_BLOCK_SIZE) {
            struct dfs_dirent *d = (struct dfs_dirent *)(b->data + off);
            if (!rec_ok(d, off)) {
                /* A position that is not a record (or damage): next block. */
                off = DFS_BLOCK_SIZE;
                break;
            }
            uint64_t next = i * DFS_BLOCK_SIZE + off + d->rec_len;
            if (d->ino) {
                char name[DFS_NAME_MAX + 1];
                memcpy(name, d->name, d->name_len);
                name[d->name_len] = 0;
                size_t n = dirent_emit((uint8_t *)kbuf + done, len - done, d->ino,
                                       (int64_t)next, d->type, name);
                if (!n) { full = true; break; }
                done += n;
            }
            off += d->rec_len;
            *pos = next;
        }
        brelse(b);
        if (full) break;
        *pos = (i + 1) * DFS_BLOCK_SIZE;
    }
    return (int64_t)done;
}
