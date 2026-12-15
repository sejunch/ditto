/*
 * dir.c: ext4 directories as lists of records in whole blocks.
 *
 * A record is {inode, rec_len, name_len, file_type, name}; the records
 * of a block cover it exactly.  With metadata_csum each block ends in a
 * 12-byte record that holds its checksum instead of a name.
 *
 * Large directories may also carry a hashed index (htree): its blocks
 * look like empty blocks to a plain scan, so reading works the same way.
 * Before changing such a directory Ditto drops the index, turning the
 * index blocks into ordinary empty blocks; the directory stays valid
 * and e2fsck -D can index it again.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ext4.h"

#include <kernel/errno.h>
#include <lib/string.h>

#define REC_LEN(n) ((8u + (uint32_t)(n) + 3u) & ~3u)

struct escan {
    struct buf *b;
    uint8_t *data;                  /* start of the directory block */
    struct ext4_dirent *d, *prev;
    uint64_t index;                 /* block number in the directory */
};

static bool has_type(struct ext4_fs *fs) { return fs->es.feature_incompat & INCOMPAT_FILETYPE; }

static uint8_t ft_of_mode(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: return 1;
    case S_IFDIR: return 2;
    case S_IFCHR: return 3;
    case S_IFBLK: return 4;
    case S_IFIFO: return 5;
    case S_IFSOCK: return 6;
    case S_IFLNK: return 7;
    }
    return 0;
}

static uint8_t dtype_of_ft(uint8_t ft)
{
    static const uint8_t t[8] = { DT_UNKNOWN, DT_REG, DT_DIR, DT_CHR, DT_BLK, DT_FIFO, DT_SOCK, DT_LNK };
    return ft < 8 ? t[ft] : DT_UNKNOWN;
}

static bool is_tail(const struct ext4_dirent *d)
{
    return d->inode == 0 && d->rec_len == EXT4_DIR_TAIL && d->name_len == 0 && d->file_type == EXT4_FT_DIR_CSUM;
}

static bool rec_ok(struct ext4_fs *fs, const struct ext4_dirent *d, uint32_t off)
{
    return d->rec_len >= 8 && (d->rec_len & 3) == 0 && off + d->rec_len <= fs->block_size &&
           8u + d->name_len <= d->rec_len;
}

static uint32_t tail_size(struct ext4_fs *fs) { return fs->has_csum ? EXT4_DIR_TAIL : 0; }

static void put_tail(struct ext4_fs *fs, uint8_t *data)
{
    if (!fs->has_csum) return;
    struct ext4_dirent *t = (struct ext4_dirent *)(data + fs->block_size - EXT4_DIR_TAIL);
    memset(t, 0, EXT4_DIR_TAIL);
    t->rec_len = EXT4_DIR_TAIL;
    t->file_type = EXT4_FT_DIR_CSUM;
}

/* Recompute the block's checksum, if it has a place for one, and queue it. */
static void block_done(struct ext4_fs *fs, struct inode *dir, struct buf *b, uint8_t *data)
{
    if (fs->has_csum) {
        struct ext4_dirent *t = (struct ext4_dirent *)(data + fs->block_size - EXT4_DIR_TAIL);
        if (is_tail(t)) {
            uint32_t c = ext4_csum(EII(dir)->csum_seed, data, fs->block_size - EXT4_DIR_TAIL);
            memcpy(data + fs->block_size - 4, &c, 4);
        }
    }
    ext4_dirty(fs, b, true);
}

static int dir_block(struct ext4_fs *fs, struct inode *dir, uint64_t i, struct buf **bp, uint8_t **data)
{
    uint64_t blk;
    int r = ext4_bmap(fs, dir, i, false, &blk, NULL);
    if (r) return r;
    if (!blk) {
        ext4_error(fs, "a directory has a hole in inode", dir->ino);
        return -EIO;
    }
    struct buf *b = ext4_bread(fs, blk, data);
    if (IS_ERR(b)) return -EIO;
    *bp = b;
    return 0;
}

static uint64_t nblocks(struct ext4_fs *fs, struct inode *dir) { return dir->size >> fs->log_bs; }

static int find(struct ext4_fs *fs, struct inode *dir, const char *name, struct escan *s)
{
    size_t len = strlen(name);
    for (uint64_t i = 0; i < nblocks(fs, dir); i++) {
        struct buf *b;
        uint8_t *data;
        int r = dir_block(fs, dir, i, &b, &data);
        if (r) return r;
        struct ext4_dirent *prev = NULL;
        for (uint32_t off = 0; off < fs->block_size; ) {
            struct ext4_dirent *d = (struct ext4_dirent *)(data + off);
            if (!rec_ok(fs, d, off)) {
                brelse(b);
                ext4_error(fs, "a directory record is damaged in inode", dir->ino);
                return -EIO;
            }
            if (is_tail(d)) break;
            if (d->inode && d->name_len == len && memcmp(d->name, name, len) == 0) {
                *s = (struct escan){ b, data, d, prev, i };
                return 0;
            }
            prev = d;
            off += d->rec_len;
        }
        brelse(b);
    }
    return -ENOENT;
}

int ext4_dir_lookup(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t *ino)
{
    if (EII(dir)->flags & EXT4_INLINE_DATA_FL) return -EIO;
    struct escan s;
    int r = find(fs, dir, name, &s);
    if (r) return r;
    *ino = s.d->inode;
    brelse(s.b);
    return 0;
}

/* Drop a hashed index before changing the directory: index blocks become
 * empty blocks that a plain scan reads (and that carry a checksum tail). */
static int drop_index(struct ext4_fs *fs, struct inode *dir)
{
    struct ext4_ii *ii = EII(dir);
    if (!(ii->flags & EXT4_INDEX_FL)) return 0;
    uint32_t bs = fs->block_size, tail = tail_size(fs);
    for (uint64_t i = 0; i < nblocks(fs, dir); i++) {
        struct buf *b;
        uint8_t *data;
        int r = dir_block(fs, dir, i, &b, &data);
        if (r) return r;
        struct ext4_dirent *d = (struct ext4_dirent *)data;
        if (i == 0) {
            /* "." (12 bytes), then ".." whose record covers the index root. */
            struct ext4_dirent *dd = (struct ext4_dirent *)(data + 12);
            if (d->rec_len != 12 || dd->name_len != 2 || 12u + dd->rec_len != bs) {
                brelse(b);
                ext4_error(fs, "a hashed directory has a bad root in inode", dir->ino);
                return -EIO;
            }
            memset(data + 24, 0, bs - 24);
            dd->rec_len = (uint16_t)(bs - 12 - tail);
            put_tail(fs, data);
            block_done(fs, dir, b, data);
        } else if (d->inode == 0 && d->rec_len == bs) {
            memset(data, 0, bs);
            d->rec_len = (uint16_t)(bs - tail);
            put_tail(fs, data);
            block_done(fs, dir, b, data);
        }
        brelse(b);
    }
    ii->flags &= ~EXT4_INDEX_FL;
    return ext4_write_inode(fs, dir);
}

static void put_rec(struct ext4_fs *fs, struct ext4_dirent *d, uint16_t rec_len, const char *name, uint32_t ino, uint32_t mode)
{
    size_t len = strlen(name);
    d->inode = ino;
    d->rec_len = rec_len;
    d->name_len = (uint8_t)len;
    d->file_type = has_type(fs) ? ft_of_mode(mode) : 0;
    memcpy(d->name, name, len);
}

int ext4_dir_add(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint32_t mode)
{
    size_t len = strlen(name);
    if (len == 0) return -ENOENT;
    if (len > EXT4_NAME_LEN) return -ENAMETOOLONG;
    int r = drop_index(fs, dir);
    if (r) return r;
    uint32_t need = REC_LEN(len);
    uint64_t n = nblocks(fs, dir);
    for (uint64_t i = 0; i < n; i++) {
        struct buf *b;
        uint8_t *data;
        if ((r = dir_block(fs, dir, i, &b, &data))) return r;
        for (uint32_t off = 0; off < fs->block_size; ) {
            struct ext4_dirent *d = (struct ext4_dirent *)(data + off);
            if (!rec_ok(fs, d, off)) {
                brelse(b);
                ext4_error(fs, "a directory record is damaged in inode", dir->ino);
                return -EIO;
            }
            if (is_tail(d)) break;
            uint32_t used = d->inode ? REC_LEN(d->name_len) : 0;
            if (d->rec_len - used >= need) {
                if (d->inode) {
                    struct ext4_dirent *nd = (struct ext4_dirent *)(data + off + used);
                    put_rec(fs, nd, (uint16_t)(d->rec_len - used), name, ino, mode);
                    d->rec_len = (uint16_t)used;
                } else {
                    put_rec(fs, d, d->rec_len, name, ino, mode);
                }
                block_done(fs, dir, b, data);
                brelse(b);
                return 0;
            }
            off += d->rec_len;
        }
        brelse(b);
    }
    /* No room: a new block at the end. */
    uint64_t blk;
    bool fresh;
    if ((r = ext4_bmap(fs, dir, n, true, &blk, &fresh))) return r;
    uint8_t *data;
    struct buf *b = ext4_bget(fs, blk, &data);
    if (IS_ERR(b)) return -EIO;
    memset(data, 0, fs->block_size);
    put_rec(fs, (struct ext4_dirent *)data, (uint16_t)(fs->block_size - tail_size(fs)), name, ino, mode);
    put_tail(fs, data);
    block_done(fs, dir, b, data);
    brelse(b);
    dir->size += fs->block_size;
    return ext4_write_inode(fs, dir);
}

int ext4_dir_remove(struct ext4_fs *fs, struct inode *dir, const char *name)
{
    int r = drop_index(fs, dir);
    if (r) return r;
    struct escan s;
    if ((r = find(fs, dir, name, &s))) return r;
    if (s.prev) s.prev->rec_len = (uint16_t)(s.prev->rec_len + s.d->rec_len);
    else s.d->inode = 0;
    block_done(fs, dir, s.b, s.data);
    brelse(s.b);
    return 0;
}

int ext4_dir_set(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint32_t mode)
{
    int r = drop_index(fs, dir);
    if (r) return r;
    struct escan s;
    if ((r = find(fs, dir, name, &s))) return r;
    s.d->inode = ino;
    s.d->file_type = has_type(fs) ? ft_of_mode(mode) : 0;
    block_done(fs, dir, s.b, s.data);
    brelse(s.b);
    return 0;
}

int ext4_dir_init(struct ext4_fs *fs, struct inode *dir, uint32_t parent)
{
    uint64_t blk;
    bool fresh;
    int r = ext4_bmap(fs, dir, 0, true, &blk, &fresh);
    if (r) return r;
    uint8_t *data;
    struct buf *b = ext4_bget(fs, blk, &data);
    if (IS_ERR(b)) return -EIO;
    memset(data, 0, fs->block_size);
    put_rec(fs, (struct ext4_dirent *)data, 12, ".", (uint32_t)dir->ino, S_IFDIR);
    put_rec(fs, (struct ext4_dirent *)(data + 12), (uint16_t)(fs->block_size - 12 - tail_size(fs)), "..", parent, S_IFDIR);
    put_tail(fs, data);
    block_done(fs, dir, b, data);
    brelse(b);
    dir->size = fs->block_size;
    return ext4_write_inode(fs, dir);
}

/* 1 if only "." and ".." are left, 0 if not, or -errno. */
int ext4_dir_empty(struct ext4_fs *fs, struct inode *dir)
{
    if (EII(dir)->flags & EXT4_INLINE_DATA_FL) return -EIO;
    for (uint64_t i = 0; i < nblocks(fs, dir); i++) {
        struct buf *b;
        uint8_t *data;
        int r = dir_block(fs, dir, i, &b, &data);
        if (r) return r;
        for (uint32_t off = 0; off < fs->block_size; ) {
            struct ext4_dirent *d = (struct ext4_dirent *)(data + off);
            if (!rec_ok(fs, d, off)) { brelse(b); return -EIO; }
            if (is_tail(d)) break;
            bool dots = (d->name_len == 1 && d->name[0] == '.') ||
                        (d->name_len == 2 && d->name[0] == '.' && d->name[1] == '.');
            if (d->inode && !dots) { brelse(b); return 0; }
            off += d->rec_len;
        }
        brelse(b);
    }
    return 1;
}

int64_t ext4_dir_getdents(struct ext4_fs *fs, struct inode *dir, uint64_t *pos, void *kbuf, uint64_t len)
{
    if (EII(dir)->flags & EXT4_INLINE_DATA_FL) return -EIO;
    uint64_t done = 0;
    uint32_t bs = fs->block_size;
    while (*pos < dir->size) {
        uint64_t i = *pos >> fs->log_bs;
        uint32_t off = (uint32_t)(*pos & (bs - 1));
        struct buf *b;
        uint8_t *data;
        int r = dir_block(fs, dir, i, &b, &data);
        if (r) return done ? (int64_t)done : r;
        bool full = false;
        while (off < bs) {
            struct ext4_dirent *d = (struct ext4_dirent *)(data + off);
            if (!rec_ok(fs, d, off) || is_tail(d)) break;
            uint64_t next = (i << fs->log_bs) + off + d->rec_len;
            if (d->inode) {
                char name[EXT4_NAME_LEN + 1];
                memcpy(name, d->name, d->name_len);
                name[d->name_len] = 0;
                uint8_t t = has_type(fs) ? dtype_of_ft(d->file_type) : DT_UNKNOWN;
                size_t n = dirent_emit((uint8_t *)kbuf + done, len - done, d->inode, (int64_t)next, t, name);
                if (!n) { full = true; break; }
                done += n;
            }
            off += d->rec_len;
            *pos = next;
        }
        brelse(b);
        if (full) break;
        *pos = (i + 1) << fs->log_bs;
    }
    return (int64_t)done;
}
