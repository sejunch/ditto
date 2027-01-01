/*
 * ops.c: DittoFS as the VFS sees it.
 *
 * Each operation takes the file system's lock, opens room in the running
 * transaction, and changes buffers and inodes; the VFS updates its
 * dentries afterwards.  File reads and writes go a block at a time and
 * copy to and from user memory outside the lock.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"

#include <kernel/errno.h>
#include <kernel/pmm.h>
#include <kernel/slab.h>
#include <lib/string.h>

/* Credits: blocks an operation may dirty at most (inodes, directory
 * blocks, bitmaps, indirect blocks, the superblock). */
#define CREDITS_NAME   32
#define CREDITS_RENAME 48
#define CREDITS_BLOCK  12

static void touch(struct inode *ino, bool m, bool c)
{
    uint32_t ns;
    int64_t t = dfs_now_ns(&ns);
    if (m) { ino->mtime = t; ino->mtime_ns = ns; }
    if (m || c) { ino->ctime = t; ino->ctime_ns = ns; }
}

static bool fast_symlink(struct inode *ino)
{
    return S_ISLNK(ino->mode) && ino->blocks == 0;
}

static struct inode *dfs_lookup(struct inode *dir, const char *name, int *err)
{
    if (strlen(name) > DFS_NAME_MAX) { *err = -ENAMETOOLONG; return NULL; }
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    uint32_t n;
    struct inode *ino = NULL;
    int r = dfs_dir_lookup(fs, dir, name, &n);
    if (r) *err = r;
    else ino = dfs_iget(fs, n, err);
    dfs_unlock(fs);
    return ino;
}

/* A new inode named `name` in dir; with the lock held and a transaction open. */
static int make(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t mode,
                struct inode **out)
{
    if (strlen(name) > DFS_NAME_MAX) return -ENAMETOOLONG;
    uint32_t existing;
    int r = dfs_dir_lookup(fs, dir, name, &existing);
    if (r == 0) return -EEXIST;
    if (r != -ENOENT) return r;
    int err = 0;
    struct inode *ino = dfs_new_inode(fs, dir, mode, &err);
    if (!ino) return err;
    *out = ino;
    return 0;
}

/* Undo make() after a later step failed: the last reference frees it. */
static void unmake(struct inode *ino)
{
    ino->nlink = 0;
    inode_put(ino);
}

static int link_in(struct dfs_fs *fs, struct inode *dir, const char *name, struct inode *ino)
{
    int r = dfs_dir_add(fs, dir, name, (uint32_t)ino->ino, mode_to_dtype(ino->mode));
    if (r) return r;
    touch(dir, true, true);
    return dfs_write_inode(fs, dir);
}

static int dfs_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev,
                      struct inode **out)
{
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    struct inode *ino = NULL;
    int r = dfs_tx_begin(fs, CREDITS_NAME);
    if (!r) r = make(fs, dir, name, mode, &ino);
    if (!r) {
        ino->rdev = rdev;
        dfs_write_inode(fs, ino);
        r = link_in(fs, dir, name, ino);
        if (r) { unmake(ino); ino = NULL; }
    }
    dfs_unlock(fs);
    if (!r) *out = ino;
    return r;
}

static int dfs_mkdir(struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    struct inode *ino = NULL;
    int r = dfs_tx_begin(fs, CREDITS_NAME);
    if (!r) r = make(fs, dir, name, mode, &ino);
    if (!r) {
        ino->nlink = 2;
        r = dfs_dir_init(fs, ino, (uint32_t)dir->ino);
        if (!r) {
            dir->nlink++;
            r = link_in(fs, dir, name, ino);
            if (r) dir->nlink--;
        }
        if (r) { unmake(ino); ino = NULL; }
    }
    dfs_unlock(fs);
    if (!r) *out = ino;
    return r;
}

static int dfs_symlink(struct inode *dir, const char *name, const char *target, struct inode **out)
{
    size_t len = strlen(target);
    if (len == 0) return -ENOENT;
    if (len >= DFS_BLOCK_SIZE) return -ENAMETOOLONG;
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    struct inode *ino = NULL;
    int r = dfs_tx_begin(fs, CREDITS_NAME);
    if (!r) r = make(fs, dir, name, S_IFLNK | 0777, &ino);
    if (!r) {
        if (len < DFS_FAST_SYMLINK) {
            memcpy(II(ino)->block, target, len);
            ino->size = len;
            r = dfs_write_inode(fs, ino);
        } else {
            /* A block of its own.  dfs_bmap needs blocks != 0 to see a
             * slow symlink, so map it as a plain file first. */
            uint32_t mode = ino->mode;
            ino->mode = S_IFREG | 0777;
            uint64_t blk;
            r = dfs_bmap(fs, ino, 0, true, &blk, NULL);
            ino->mode = mode;
            if (!r) {
                struct buf *b = bget(fs->bd, blk);
                if (IS_ERR(b)) r = -ENOMEM;
                else {
                    memset(b->data, 0, DFS_BLOCK_SIZE);
                    memcpy(b->data, target, len);
                    dfs_meta(fs, b);
                    brelse(b);
                    ino->size = len;
                    r = dfs_write_inode(fs, ino);
                }
            }
        }
        if (!r) r = link_in(fs, dir, name, ino);
        if (r) { unmake(ino); ino = NULL; }
    }
    dfs_unlock(fs);
    if (!r) *out = ino;
    return r;
}

static int dfs_link(struct inode *dir, const char *name, struct inode *target)
{
    if (strlen(name) > DFS_NAME_MAX) return -ENAMETOOLONG;
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    int r = dfs_tx_begin(fs, CREDITS_NAME);
    uint32_t existing;
    if (!r && dfs_dir_lookup(fs, dir, name, &existing) == 0) r = -EEXIST;
    if (!r && target->nlink >= 65000) r = -EMLINK;
    if (!r) r = link_in(fs, dir, name, target);
    if (!r) {
        target->nlink++;
        touch(target, false, true);
        r = dfs_write_inode(fs, target);
    }
    dfs_unlock(fs);
    return r;
}

/* One name fewer for ino; at none it goes on the orphan list until its
 * last reference is dropped. */
static int drop_link(struct dfs_fs *fs, struct inode *ino)
{
    if (ino->nlink > 0) ino->nlink--;
    touch(ino, false, true);
    if (ino->nlink == 0) return dfs_orphan_add(fs, ino);
    return dfs_write_inode(fs, ino);
}

static int dfs_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    int r = dfs_tx_begin(fs, CREDITS_NAME);
    if (!r) r = dfs_dir_remove(fs, dir, name);
    if (!r) {
        touch(dir, true, true);
        dfs_write_inode(fs, dir);
        r = drop_link(fs, victim);
    }
    dfs_unlock(fs);
    return r;
}

static int dfs_rmdir(struct inode *dir, const char *name, struct inode *victim)
{
    struct dfs_fs *fs = FS(dir);
    dfs_lock(fs);
    bool empty = false;
    int r = dfs_tx_begin(fs, CREDITS_NAME);
    if (!r) r = dfs_dir_empty(fs, victim, &empty);
    if (!r && !empty) r = -ENOTEMPTY;
    if (!r) r = dfs_dir_remove(fs, dir, name);
    if (!r) {
        if (dir->nlink > 2) dir->nlink--;
        touch(dir, true, true);
        dfs_write_inode(fs, dir);
        victim->nlink = 1;
        r = drop_link(fs, victim);
    }
    dfs_unlock(fs);
    return r;
}

static int dfs_rename(struct inode *odir, const char *oname, struct inode *ndir,
                      const char *nname, struct inode *victim)
{
    if (strlen(nname) > DFS_NAME_MAX) return -ENAMETOOLONG;
    struct dfs_fs *fs = FS(odir);
    dfs_lock(fs);
    uint32_t sn;
    int err = 0;
    struct inode *src = NULL;
    int r = dfs_tx_begin(fs, CREDITS_RENAME);
    if (!r) r = dfs_dir_lookup(fs, odir, oname, &sn);
    if (!r && !(src = dfs_iget(fs, sn, &err))) r = err;
    if (r) goto out;
    if (victim && victim->ino == src->ino) goto out;     /* two names of one file: nothing to do */
    bool isdir = S_ISDIR(src->mode);
    if (victim && S_ISDIR(victim->mode)) {
        bool empty;
        if ((r = dfs_dir_empty(fs, victim, &empty))) goto out;
        if (!empty) { r = -ENOTEMPTY; goto out; }
    }
    if (victim) r = dfs_dir_retarget(fs, ndir, nname, sn, mode_to_dtype(src->mode));
    else r = dfs_dir_add(fs, ndir, nname, sn, mode_to_dtype(src->mode));
    if (r) goto out;
    if ((r = dfs_dir_remove(fs, odir, oname))) goto out;
    if (isdir && odir != ndir) {
        if ((r = dfs_dir_retarget(fs, src, "..", (uint32_t)ndir->ino, DT_DIR))) goto out;
        odir->nlink--;
        ndir->nlink++;
    }
    if (victim) {
        if (S_ISDIR(victim->mode)) {
            ndir->nlink--;              /* its ".." */
            victim->nlink = 1;
        }
        if ((r = drop_link(fs, victim))) goto out;
    }
    touch(src, false, true);
    touch(odir, true, true);
    touch(ndir, true, true);
    dfs_write_inode(fs, src);
    dfs_write_inode(fs, odir);
    if (ndir != odir) dfs_write_inode(fs, ndir);
out:
    if (src) inode_put(src);
    dfs_unlock(fs);
    return r;
}

static int64_t dfs_readlink(struct inode *ino, char *buf, uint64_t len)
{
    struct dfs_fs *fs = FS(ino);
    uint64_t n = MIN(len, ino->size);
    dfs_lock(fs);
    int64_t r = (int64_t)n;
    if (fast_symlink(ino)) {
        memcpy(buf, II(ino)->block, n);
    } else {
        uint32_t blk = II(ino)->block[0];
        struct buf *b = blk ? bread(fs->bd, blk) : ERR_PTR(-EIO);
        if (IS_ERR(b)) r = -EIO;
        else {
            memcpy(buf, b->data, n);
            brelse(b);
        }
    }
    dfs_unlock(fs);
    return r;
}

static int dfs_truncate(struct inode *ino, uint64_t size)
{
    struct dfs_fs *fs = FS(ino);
    dfs_lock(fs);
    int r = dfs_truncate_locked(fs, ino, size);
    if (!r) {
        touch(ino, true, true);
        r = dfs_write_inode(fs, ino);
    }
    dfs_unlock(fs);
    return r;
}

static int dfs_sync_inode(struct inode *ino)
{
    struct dfs_fs *fs = FS(ino);
    if (!II(ino)) return 0;
    dfs_lock(fs);
    int r = fs->readonly ? 0 : dfs_tx_begin(fs, 4);
    if (!r && !fs->readonly) r = dfs_write_inode(fs, ino);
    dfs_unlock(fs);
    return r;
}

/* ---- files ---- */

static int64_t dfs_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct dfs_fs *fs = FS(ino);
    uint8_t *kb = kmalloc(DFS_BLOCK_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        dfs_lock(fs);
        if (*pos >= ino->size) { dfs_unlock(fs); break; }
        uint64_t off = *pos % DFS_BLOCK_SIZE;
        uint64_t n = MIN(MIN(DFS_BLOCK_SIZE - off, len - done), ino->size - *pos);
        uint64_t blk;
        int r = dfs_bmap(fs, ino, *pos / DFS_BLOCK_SIZE, false, &blk, NULL);
        if (!r && blk) {
            if (!bcache_has(fs->bd, blk)) {
                /* Not read yet: read the file's next blocks with it while
                 * they lie one after another on the disk. */
                uint64_t idx = *pos / DFS_BLOCK_SIZE, nblk = (ino->size + DFS_BLOCK_SIZE - 1) / DFS_BLOCK_SIZE;
                uint32_t run = 1;
                for (uint64_t nb; run < BC_RA_MAX && idx + run < nblk; run++)
                    if (dfs_bmap(fs, ino, idx + run, false, &nb, NULL) || nb != blk + run) break;
                bcache_readahead(fs->bd, blk, run);
            }
            struct buf *b = bread(fs->bd, blk);
            if (IS_ERR(b)) r = -EIO;
            else {
                memcpy(kb, b->data + off, n);
                brelse(b);
            }
        } else if (!r) {
            memset(kb, 0, n);
        }
        dfs_unlock(fs);
        if (r) { err = r; break; }
        if (vfs_copy_out((uint8_t *)buf + done, kb, n, user)) { err = -EFAULT; break; }
        done += n;
        *pos += n;
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int64_t dfs_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct dfs_fs *fs = FS(ino);
    uint8_t *kb = kmalloc(DFS_BLOCK_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        uint64_t off = *pos % DFS_BLOCK_SIZE;
        uint64_t n = MIN(DFS_BLOCK_SIZE - off, len - done);
        if (vfs_copy_in(kb, (const uint8_t *)buf + done, n, user)) { err = -EFAULT; break; }
        dfs_lock(fs);
        int r = dfs_tx_begin(fs, CREDITS_BLOCK);
        uint64_t blk = 0;
        bool fresh = false;
        if (!r) r = dfs_bmap(fs, ino, *pos / DFS_BLOCK_SIZE, true, &blk, &fresh);
        if (!r) {
            struct buf *b = (fresh || n == DFS_BLOCK_SIZE) ? bget(fs->bd, blk) : bread(fs->bd, blk);
            if (IS_ERR(b)) r = -EIO;
            else {
                if (fresh && n != DFS_BLOCK_SIZE) memset(b->data, 0, DFS_BLOCK_SIZE);
                memcpy(b->data + off, kb, n);
                dfs_data(fs, b);
                brelse(b);
                *pos += n;
                done += n;
                if (*pos > ino->size) ino->size = *pos;
                touch(ino, true, true);
                r = dfs_write_inode(fs, ino);
            }
        }
        dfs_unlock(fs);
        if (r) { err = r; break; }
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int dfs_fsync(struct file *f)
{
    struct dfs_fs *fs = FS(f->inode);
    dfs_lock(fs);
    int r = dfs_commit(fs);
    dfs_unlock(fs);
    return r;
}

static int64_t dfs_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct dfs_fs *fs = FS(f->inode);
    dfs_lock(fs);
    int64_t r = dfs_dir_getdents(fs, f->inode, &f->pos, kbuf, len);
    dfs_unlock(fs);
    return r;
}

const struct inode_ops dfs_dir_iops = {
    .lookup = dfs_lookup,
    .create = dfs_create,
    .mkdir = dfs_mkdir,
    .symlink = dfs_symlink,
    .link = dfs_link,
    .unlink = dfs_unlink,
    .rmdir = dfs_rmdir,
    .rename = dfs_rename,
    .sync_inode = dfs_sync_inode,
};

const struct inode_ops dfs_file_iops = {
    .truncate = dfs_truncate,
    .sync_inode = dfs_sync_inode,
};

const struct inode_ops dfs_link_iops = {
    .readlink = dfs_readlink,
    .sync_inode = dfs_sync_inode,
};

const struct inode_ops dfs_special_iops = {
    .sync_inode = dfs_sync_inode,
};

const struct file_ops dfs_file_fops = {
    .read = dfs_read,
    .write = dfs_write,
    .fsync = dfs_fsync,
};

const struct file_ops dfs_dir_fops = {
    .getdents = dfs_getdents,
    .fsync = dfs_fsync,
};
