/*
 * ops.c: ext2/ext3/ext4 as the VFS sees it.
 *
 * Each operation takes the file system's lock and changes buffers and
 * inodes; the VFS updates its dentries afterwards.  File reads and
 * writes go a block at a time and copy to and from user memory outside
 * the lock.  Changed buffers wait on the file system's lists until the
 * next flush (every few seconds, sync, fsync or unmount).
 *
 * A file whose last name goes away keeps its blocks until its last user
 * closes it; there is no orphan list, so a crash in between leaves it
 * for e2fsck to collect (the file system is marked not clean while it
 * is mounted read-write).
 *
 * SPDX-License-Identifier: MIT
 */
#include "ext4.h"

#include <kernel/errno.h>
#include <kernel/slab.h>
#include <lib/string.h>

#define EXT4_LINK_MAX 65000
#define EXT4_FAST_SYMLINK 60            /* bytes that fit in the block map */

static void touch(struct inode *ino, bool m, bool c)
{
    uint32_t ns;
    int64_t t = ext4_now(&ns);
    if (m) { ino->mtime = t; ino->mtime_ns = ns; }
    if (m || c) { ino->ctime = t; ino->ctime_ns = ns; }
}

static struct inode *e4_lookup(struct inode *dir, const char *name, int *err)
{
    if (strlen(name) > EXT4_NAME_LEN) { *err = -ENAMETOOLONG; return NULL; }
    struct ext4_fs *fs = EFS(dir);
    ext4_lock(fs);
    uint32_t n;
    struct inode *ino = NULL;
    int r = ext4_dir_lookup(fs, dir, name, &n);
    if (r) *err = r;
    else ino = ext4_iget(fs, n, err);
    ext4_unlock(fs);
    return ino;
}

static int make(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    if (fs->readonly) return -EROFS;
    if (strlen(name) > EXT4_NAME_LEN) return -ENAMETOOLONG;
    uint32_t existing;
    int r = ext4_dir_lookup(fs, dir, name, &existing);
    if (r == 0) return -EEXIST;
    if (r != -ENOENT) return r;
    int err = 0;
    struct inode *ino = ext4_new_inode(fs, dir, mode, &err);
    if (!ino) return err;
    *out = ino;
    return 0;
}

static void unmake(struct inode *ino)
{
    ino->nlink = 0;
    inode_put(ino);
}

static int link_in(struct ext4_fs *fs, struct inode *dir, const char *name, struct inode *ino)
{
    int r = ext4_dir_add(fs, dir, name, (uint32_t)ino->ino, ino->mode);
    if (r) return r;
    touch(dir, true, true);
    return ext4_write_inode(fs, dir);
}

static int e4_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev, struct inode **out)
{
    struct ext4_fs *fs = EFS(dir);
    ext4_lock(fs);
    struct inode *ino = NULL;
    int r = make(fs, dir, name, mode, &ino);
    if (!r) {
        ino->rdev = rdev;
        ext4_write_inode(fs, ino);
        r = link_in(fs, dir, name, ino);
        if (r) {
            ext4_unlock(fs);
            unmake(ino);
            return r;
        }
    }
    ext4_unlock(fs);
    if (!r) *out = ino;
    return r;
}

/* One more subdirectory's ".." in dir.  Past the link limit, dir_nlink
 * lets the count stick at 1 ("many"). */
static int dir_link_more(struct ext4_fs *fs, struct inode *dir)
{
    if (dir->nlink == 1) return 0;
    if (dir->nlink + 1 >= EXT4_LINK_MAX) {
        if (!(fs->es.feature_ro_compat & RO_COMPAT_DIR_NLINK)) return -EMLINK;
        dir->nlink = 1;
        return 0;
    }
    dir->nlink++;
    return 0;
}

static void dir_link_less(struct inode *dir)
{
    if (dir->nlink > 2) dir->nlink--;
}

static int e4_mkdir(struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    struct ext4_fs *fs = EFS(dir);
    ext4_lock(fs);
    struct inode *ino = NULL;
    uint32_t saved = dir->nlink;
    int r = make(fs, dir, name, S_IFDIR | (mode & 07777), &ino);
    if (!r) {
        ino->nlink = 2;
        r = ext4_dir_init(fs, ino, (uint32_t)dir->ino);
        if (!r) r = dir_link_more(fs, dir);
        if (!r) r = link_in(fs, dir, name, ino);
        if (r) {
            dir->nlink = saved;
            ext4_unlock(fs);
            unmake(ino);
            return r;
        }
    }
    ext4_unlock(fs);
    if (!r) *out = ino;
    return r;
}

static int e4_symlink(struct inode *dir, const char *name, const char *target, struct inode **out)
{
    size_t len = strlen(target);
    if (len == 0) return -ENOENT;
    struct ext4_fs *fs = EFS(dir);
    if (len >= fs->block_size) return -ENAMETOOLONG;
    ext4_lock(fs);
    struct inode *ino = NULL;
    int r = make(fs, dir, name, S_IFLNK | 0777, &ino);
    if (!r) {
        struct ext4_ii *ii = EII(ino);
        if (len < EXT4_FAST_SYMLINK) {
            ii->flags &= ~EXT4_EXTENTS_FL;
            memset(ii->block, 0, sizeof ii->block);
            memcpy(ii->block, target, len);
            ino->size = len;
            r = ext4_write_inode(fs, ino);
        } else {
            uint64_t blk;
            bool fresh;
            r = ext4_bmap(fs, ino, 0, true, &blk, &fresh);
            if (!r) {
                uint8_t *d;
                struct buf *b = ext4_bget(fs, blk, &d);
                if (IS_ERR(b)) r = -EIO;
                else {
                    memset(d, 0, fs->block_size);
                    memcpy(d, target, len);
                    ext4_dirty(fs, b, true);
                    brelse(b);
                    ino->size = len;
                    r = ext4_write_inode(fs, ino);
                }
            }
        }
        if (!r) r = link_in(fs, dir, name, ino);
        if (r) {
            ext4_unlock(fs);
            unmake(ino);
            return r;
        }
    }
    ext4_unlock(fs);
    if (!r) *out = ino;
    return r;
}

static int e4_link(struct inode *dir, const char *name, struct inode *target)
{
    if (strlen(name) > EXT4_NAME_LEN) return -ENAMETOOLONG;
    struct ext4_fs *fs = EFS(dir);
    ext4_lock(fs);
    int r = fs->readonly ? -EROFS : 0;
    uint32_t existing;
    if (!r && ext4_dir_lookup(fs, dir, name, &existing) == 0) r = -EEXIST;
    if (!r && target->nlink >= EXT4_LINK_MAX) r = -EMLINK;
    if (!r) r = link_in(fs, dir, name, target);
    if (!r) {
        target->nlink++;
        touch(target, false, true);
        r = ext4_write_inode(fs, target);
    }
    ext4_unlock(fs);
    return r;
}

static int drop_link(struct ext4_fs *fs, struct inode *ino)
{
    if (ino->nlink > 0) ino->nlink--;
    touch(ino, false, true);
    return ext4_write_inode(fs, ino);
}

static int e4_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    struct ext4_fs *fs = EFS(dir);
    ext4_lock(fs);
    int r = fs->readonly ? -EROFS : ext4_dir_remove(fs, dir, name);
    if (!r) {
        touch(dir, true, true);
        ext4_write_inode(fs, dir);
        r = drop_link(fs, victim);
    }
    ext4_unlock(fs);
    return r;
}

static int e4_rmdir(struct inode *dir, const char *name, struct inode *victim)
{
    struct ext4_fs *fs = EFS(dir);
    ext4_lock(fs);
    int r = fs->readonly ? -EROFS : ext4_dir_empty(fs, victim);
    if (r == 0) r = -ENOTEMPTY;
    else if (r == 1) r = ext4_dir_remove(fs, dir, name);
    if (!r) {
        dir_link_less(dir);
        touch(dir, true, true);
        ext4_write_inode(fs, dir);
        victim->nlink = 1;
        r = drop_link(fs, victim);
    }
    ext4_unlock(fs);
    return r;
}

static int e4_rename(struct inode *odir, const char *oname, struct inode *ndir, const char *nname, struct inode *victim)
{
    if (strlen(nname) > EXT4_NAME_LEN) return -ENAMETOOLONG;
    struct ext4_fs *fs = EFS(odir);
    ext4_lock(fs);
    uint32_t sn;
    int err = 0;
    struct inode *src = NULL;
    int r = fs->readonly ? -EROFS : ext4_dir_lookup(fs, odir, oname, &sn);
    if (!r && !(src = ext4_iget(fs, sn, &err))) r = err;
    if (r) goto out;
    if (victim && victim->ino == src->ino) goto out;
    bool isdir = S_ISDIR(src->mode);
    if (victim && S_ISDIR(victim->mode)) {
        int e = ext4_dir_empty(fs, victim);
        if (e < 0) { r = e; goto out; }
        if (!e) { r = -ENOTEMPTY; goto out; }
    }
    if (isdir && odir != ndir && !victim && (r = dir_link_more(fs, ndir))) goto out;
    if (victim) r = ext4_dir_set(fs, ndir, nname, sn, src->mode);
    else r = ext4_dir_add(fs, ndir, nname, sn, src->mode);
    if (r) goto out;
    if ((r = ext4_dir_remove(fs, odir, oname))) goto out;
    if (isdir && odir != ndir) {
        if ((r = ext4_dir_set(fs, src, "..", (uint32_t)ndir->ino, S_IFDIR))) goto out;
        dir_link_less(odir);
    }
    if (victim) {
        if (S_ISDIR(victim->mode)) {
            if (odir == ndir || !isdir) dir_link_less(ndir);   /* its ".." goes */
            victim->nlink = 1;
        }
        if ((r = drop_link(fs, victim))) goto out;
    }
    touch(src, false, true);
    touch(odir, true, true);
    touch(ndir, true, true);
    ext4_write_inode(fs, src);
    ext4_write_inode(fs, odir);
    if (ndir != odir) ext4_write_inode(fs, ndir);
out:
    ext4_unlock(fs);
    if (src) inode_put(src);
    return r;
}

static int64_t e4_readlink(struct inode *ino, char *buf, uint64_t len)
{
    struct ext4_fs *fs = EFS(ino);
    uint64_t n = MIN(len, ino->size);
    ext4_lock(fs);
    int64_t r = (int64_t)n;
    if (ext4_fast_symlink(ino)) {
        memcpy(buf, EII(ino)->block, MIN(n, sizeof EII(ino)->block));
    } else if (EII(ino)->flags & EXT4_INLINE_DATA_FL) {
        memcpy(buf, EII(ino)->block, MIN(n, sizeof EII(ino)->block));
    } else {
        uint64_t blk;
        int e = ext4_bmap(fs, ino, 0, false, &blk, NULL);
        if (e || !blk || n > fs->block_size) r = -EIO;
        else {
            uint8_t *d;
            struct buf *b = ext4_bread(fs, blk, &d);
            if (IS_ERR(b)) r = -EIO;
            else {
                memcpy(buf, d, n);
                brelse(b);
            }
        }
    }
    ext4_unlock(fs);
    return r;
}

static int e4_truncate(struct inode *ino, uint64_t size)
{
    struct ext4_fs *fs = EFS(ino);
    ext4_lock(fs);
    int r = fs->readonly ? -EROFS : 0;
    if (!r && (EII(ino)->flags & EXT4_INLINE_DATA_FL)) r = -EOPNOTSUPP;
    if (!r && !(EII(ino)->flags & EXT4_EXTENTS_FL) && (size >> fs->log_bs) > 12 + (1ull << 30)) r = -EFBIG;
    if (!r && (EII(ino)->flags & EXT4_EXTENTS_FL) && (size >> fs->log_bs) >= UINT32_MAX) r = -EFBIG;
    if (!r && size < ino->size) r = ext4_truncate_blocks(fs, ino, size);
    if (!r) {
        ino->size = size;
        touch(ino, true, true);
        r = ext4_write_inode(fs, ino);
    }
    ext4_unlock(fs);
    return r;
}

static int e4_sync_inode(struct inode *ino)
{
    struct ext4_fs *fs = EFS(ino);
    if (!EII(ino)) return 0;
    ext4_lock(fs);
    int r = fs->readonly ? 0 : ext4_write_inode(fs, ino);
    ext4_unlock(fs);
    return r;
}

/* ---- files ---- */

static int64_t e4_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct ext4_fs *fs = EFS(ino);
    uint32_t bs = fs->block_size;
    uint8_t *kb = kmalloc(bs);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        ext4_lock(fs);
        if (*pos >= ino->size) { ext4_unlock(fs); break; }
        uint64_t off = *pos & (bs - 1);
        uint64_t n = MIN(MIN(bs - off, len - done), ino->size - *pos);
        int r = 0;
        if (EII(ino)->flags & EXT4_INLINE_DATA_FL) {
            /* Data in the inode itself: the first 60 bytes are there; more
             * would sit in an extended attribute, which Ditto does not read. */
            if (*pos + n > sizeof EII(ino)->block) r = -EIO;
            else memcpy(kb, (uint8_t *)EII(ino)->block + *pos, n);
        } else {
            uint64_t blk;
            r = ext4_bmap(fs, ino, *pos >> fs->log_bs, false, &blk, NULL);
            if (!r && blk) {
                uint8_t *d;
                struct buf *b = ext4_bread(fs, blk, &d);
                if (IS_ERR(b)) r = -EIO;
                else {
                    memcpy(kb, d + off, n);
                    brelse(b);
                }
            } else if (!r) {
                memset(kb, 0, n);
            }
        }
        ext4_unlock(fs);
        if (r) { err = r; break; }
        if (vfs_copy_out((uint8_t *)buf + done, kb, n, user)) { err = -EFAULT; break; }
        done += n;
        *pos += n;
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int64_t e4_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct ext4_fs *fs = EFS(ino);
    uint32_t bs = fs->block_size;
    if (fs->readonly) return -EROFS;
    if (EII(ino)->flags & EXT4_INLINE_DATA_FL) return -EOPNOTSUPP;
    uint8_t *kb = kmalloc(bs);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        uint64_t off = *pos & (bs - 1);
        uint64_t n = MIN(bs - off, len - done);
        if (vfs_copy_in(kb, (const uint8_t *)buf + done, n, user)) { err = -EFAULT; break; }
        ext4_lock(fs);
        uint64_t blk = 0;
        bool fresh = false;
        int r = ext4_bmap(fs, ino, *pos >> fs->log_bs, true, &blk, &fresh);
        if (!r) {
            uint8_t *d;
            struct buf *b = (fresh || n == bs) ? ext4_bget(fs, blk, &d) : ext4_bread(fs, blk, &d);
            if (IS_ERR(b)) r = -EIO;
            else {
                if (fresh && n != bs) memset(d, 0, bs);
                memcpy(d + off, kb, n);
                ext4_dirty(fs, b, false);
                brelse(b);
                *pos += n;
                done += n;
                if (*pos > ino->size) {
                    ino->size = *pos;
                    if (ino->size > 0x7FFFFFFFull && !(fs->es.feature_ro_compat & RO_COMPAT_LARGE_FILE)) {
                        fs->es.feature_ro_compat |= RO_COMPAT_LARGE_FILE;
                        fs->sb_dirty = true;
                    }
                }
                touch(ino, true, true);
                r = ext4_write_inode(fs, ino);
            }
        }
        ext4_unlock(fs);
        if (r) { err = r; break; }
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int e4_fsync(struct file *f)
{
    struct ext4_fs *fs = EFS(f->inode);
    ext4_lock(fs);
    int r = fs->readonly ? 0 : ext4_flush(fs);
    ext4_unlock(fs);
    return r;
}

static int64_t e4_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct ext4_fs *fs = EFS(f->inode);
    ext4_lock(fs);
    int64_t r = ext4_dir_getdents(fs, f->inode, &f->pos, kbuf, len);
    ext4_unlock(fs);
    return r;
}

const struct inode_ops ext4_dir_iops = {
    .lookup = e4_lookup,
    .create = e4_create,
    .mkdir = e4_mkdir,
    .symlink = e4_symlink,
    .link = e4_link,
    .unlink = e4_unlink,
    .rmdir = e4_rmdir,
    .rename = e4_rename,
    .sync_inode = e4_sync_inode,
};

const struct inode_ops ext4_file_iops = {
    .truncate = e4_truncate,
    .sync_inode = e4_sync_inode,
};

const struct inode_ops ext4_link_iops = {
    .readlink = e4_readlink,
    .sync_inode = e4_sync_inode,
};

const struct inode_ops ext4_special_iops = {
    .sync_inode = e4_sync_inode,
};

const struct file_ops ext4_file_fops = {
    .read = e4_read,
    .write = e4_write,
    .fsync = e4_fsync,
};

const struct file_ops ext4_dir_fops = {
    .getdents = e4_getdents,
    .fsync = e4_fsync,
};
