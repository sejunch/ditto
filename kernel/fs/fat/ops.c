/*
 * ops.c: FAT as the VFS sees it.
 *
 * FAT has regular files and directories only: no owners, no permission
 * bits beyond "read-only", no hard or symbolic links, no device files.
 * Everything is owned by root with mode 0755 (0555 when read-only), as
 * Linux shows a FAT volume by default.  Files hold at most 4 GiB - 1.
 *
 * FAT has no sparse files: writing past the end fills the gap with
 * zeros, so the clusters always hold what reads return.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat.h"

#include <kernel/errno.h>
#include <kernel/slab.h>
#include <lib/string.h>

#define FAT_MAX_FILE 0xFFFFFFFFull

static void touch(struct inode *ino)
{
    uint16_t d, t;
    uint8_t cs;
    fat_time_now(&d, &t, &cs);
    ino->mtime = fat_time_decode(d, t, 0, NULL);
    ino->mtime_ns = 0;
    ino->ctime = ino->mtime;
    ino->ctime_ns = 0;
    if (FII(ino) && !S_ISDIR(ino->mode)) FII(ino)->attr |= ATTR_ARCH;
}

static struct inode *f_lookup(struct inode *dir, const char *name, int *err)
{
    struct fat_fs *fs = FFS(dir);
    fat_lock(fs);
    struct fat_slot s;
    struct inode *ino = NULL;
    int r = fat_dir_lookup(fs, dir, name, &s);
    if (r) *err = r;
    else ino = fat_iget(fs, s.ipos, &s.de, err);
    fat_unlock(fs);
    return ino;
}

static void new_dirent(struct fat_dirent *de, uint8_t attr, uint32_t start, struct fat_fs *fs)
{
    memset(de, 0, sizeof *de);
    de->attr = attr;
    uint16_t d, t;
    uint8_t cs;
    fat_time_now(&d, &t, &cs);
    de->cdate = d;
    de->ctime = t;
    de->ctime_cs = cs;
    de->date = de->cdate;
    de->time = de->ctime;
    de->adate = de->cdate;
    de->start_lo = (uint16_t)start;
    de->start_hi = fs->bits == 32 ? (uint16_t)(start >> 16) : 0;
}

static int dir_changed(struct fat_fs *fs, struct inode *dir)
{
    touch(dir);
    return fat_write_inode(fs, dir);
}

static int check_new(struct fat_fs *fs, struct inode *dir, const char *name)
{
    if (fs->readonly) return -EROFS;
    size_t len;
    int r = fat_name_check(name, &len);
    if (r) return r;
    struct fat_slot s;
    r = fat_dir_lookup(fs, dir, name, &s);
    if (r == 0) return -EEXIST;
    return r == -ENOENT ? 0 : r;
}

static int f_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev, struct inode **out)
{
    (void)rdev;
    if (!S_ISREG(mode)) return -EPERM;          /* no device files, FIFOs or sockets on FAT */
    struct fat_fs *fs = FFS(dir);
    fat_lock(fs);
    int r = check_new(fs, dir, name);
    struct fat_dirent de;
    uint64_t ipos;
    if (!r) {
        new_dirent(&de, ATTR_ARCH | ((mode & 0222) ? 0 : ATTR_RO), 0, fs);
        r = fat_dir_add(fs, dir, name, &de, &ipos);
    }
    if (!r) {
        *out = fat_iget(fs, ipos, &de, &r);
        if (*out) r = dir_changed(fs, dir);
    }
    fat_unlock(fs);
    return r;
}

static int f_mkdir(struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    (void)mode;
    struct fat_fs *fs = FFS(dir);
    fat_lock(fs);
    int r = check_new(fs, dir, name);
    uint32_t clu = 0;
    if (!r) r = fat_alloc(fs, 0, true, &clu);
    if (r) goto out;
    /* "." and ".." first; ".." of a directory in the root says 0. */
    struct fat_dirent de;
    struct buf *b;
    uint64_t pos = fat_cluster_pos(fs, clu);
    struct fat_dirent *d = (struct fat_dirent *)fat_map(fs, pos, true, &b);
    if (!d) { r = -EIO; goto undo; }
    new_dirent(&d[0], ATTR_DIR, clu, fs);
    memset(d[0].name, ' ', 11);
    d[0].name[0] = '.';
    uint32_t parent = FII(dir)->ipos ? FII(dir)->start : 0;
    new_dirent(&d[1], ATTR_DIR, parent, fs);
    memset(d[1].name, ' ', 11);
    d[1].name[0] = d[1].name[1] = '.';
    fat_dirty(fs, b, d, 64);
    brelse(b);
    new_dirent(&de, ATTR_DIR, clu, fs);
    uint64_t ipos;
    if ((r = fat_dir_add(fs, dir, name, &de, &ipos))) goto undo;
    *out = fat_iget(fs, ipos, &de, &r);
    if (!*out) goto out;
    dir->nlink++;
    r = dir_changed(fs, dir);
    goto out;
undo:
    fat_free_chain(fs, clu);
out:
    fat_unlock(fs);
    return r;
}

static int f_symlink(struct inode *dir, const char *name, const char *target, struct inode **out)
{
    (void)dir; (void)name; (void)target; (void)out;
    return -EPERM;
}

static int f_link(struct inode *dir, const char *name, struct inode *target)
{
    (void)dir; (void)name; (void)target;
    return -EPERM;
}

/* The name is gone: the inode lives on, unnamed, until its last user. */
static void detach(struct fat_fs *fs, struct inode *victim)
{
    fat_rehash(fs, victim, 0);
    victim->nlink = 0;
}

static int remove_name(struct inode *dir, const char *name, struct inode *victim, bool isdir)
{
    struct fat_fs *fs = FFS(dir);
    fat_lock(fs);
    struct fat_slot s;
    int r = fs->readonly ? -EROFS : fat_dir_lookup(fs, dir, name, &s);
    if (!r && isdir) {
        int e = fat_dir_empty(fs, victim);
        r = e < 0 ? e : e ? 0 : -ENOTEMPTY;
    }
    if (!r) r = fat_dir_remove(fs, dir, &s);
    if (!r) {
        detach(fs, victim);
        if (isdir && dir->nlink > 2) dir->nlink--;
        r = dir_changed(fs, dir);
    }
    fat_unlock(fs);
    return r;
}

static int f_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    return remove_name(dir, name, victim, false);
}

static int f_rmdir(struct inode *dir, const char *name, struct inode *victim)
{
    return remove_name(dir, name, victim, true);
}

static int f_rename(struct inode *odir, const char *oname, struct inode *ndir, const char *nname, struct inode *victim)
{
    struct fat_fs *fs = FFS(odir);
    fat_lock(fs);
    struct fat_slot s, vs;
    struct inode *src = NULL;
    size_t len;
    int r = fs->readonly ? -EROFS : fat_name_check(nname, &len);
    if (!r) r = fat_dir_lookup(fs, odir, oname, &s);
    if (!r && !(src = fat_iget(fs, s.ipos, &s.de, &r))) goto out;
    if (r) goto out;
    if (victim == src) victim = NULL;
    bool isdir = S_ISDIR(src->mode);
    if (victim) {
        if (S_ISDIR(victim->mode)) {
            int e = fat_dir_empty(fs, victim);
            if (e <= 0) { r = e < 0 ? e : -ENOTEMPTY; goto out; }
        }
        if ((r = fat_dir_lookup(fs, ndir, nname, &vs))) goto out;
        if ((r = fat_dir_remove(fs, ndir, &vs))) goto out;
        if (S_ISDIR(victim->mode) && ndir->nlink > 2) ndir->nlink--;
        detach(fs, victim);
    }
    struct fat_dirent de;
    memcpy(de.name, s.de.name, 11);
    fat_fill_dirent(fs, src, &de);
    uint64_t ipos;
    if ((r = fat_dir_add(fs, ndir, nname, &de, &ipos))) goto out;
    if ((r = fat_dir_remove(fs, odir, &s))) goto out;
    fat_rehash(fs, src, ipos);
    FII(src)->lcase = de.lcase;
    if (isdir && odir != ndir) {
        r = fat_dir_set_parent(fs, src, FII(ndir)->ipos ? FII(ndir)->start : 0);
        if (odir->nlink > 2) odir->nlink--;
        ndir->nlink++;
    }
    if (!r) r = dir_changed(fs, odir);
    if (!r && ndir != odir) r = dir_changed(fs, ndir);
out:
    fat_unlock(fs);
    if (src) inode_put(src);
    return r;
}

/* ---- file data ---- */

/* Copies len bytes from buf (zeros if NULL) into the file at pos,
 * allocating clusters as needed.  With the lock held. */
static int64_t put_data(struct fat_fs *fs, struct inode *ino, uint64_t pos, const uint8_t *buf, uint64_t len)
{
    uint32_t cs = fs->cluster_size;
    uint64_t done = 0;
    while (done < len) {
        uint32_t clu;
        bool fresh;
        int r = fat_bmap(fs, ino, (uint32_t)(pos / cs), true, &clu, &fresh);
        if (r) return done ? (int64_t)done : r;
        uint64_t off = pos % cs, dpos = fat_cluster_pos(fs, clu) + off;
        uint64_t n = MIN(MIN(cs - off, BC_SIZE - dpos % BC_SIZE), len - done);
        struct buf *b;
        uint8_t *d = fat_map(fs, dpos, !(dpos % BC_SIZE == 0 && n == BC_SIZE), &b);
        if (!d) return done ? (int64_t)done : -EIO;
        if (buf) memcpy(d, buf + done, n);
        else memset(d, 0, n);
        fat_dirty(fs, b, d, (uint32_t)n);
        brelse(b);
        done += n;
        pos += n;
        if (pos > ino->size) ino->size = pos;
    }
    return (int64_t)done;
}

static void set_blocks(struct fat_fs *fs, struct inode *ino)
{
    uint64_t cs = fs->cluster_size;
    ino->blocks = (ino->size + cs - 1) / cs * cs / 512;
}

/* Zeros from the end of the file up to `to`, so a gap reads as zeros. */
static int fill_gap(struct fat_fs *fs, struct inode *ino, uint64_t to)
{
    if (to <= ino->size) return 0;
    int64_t r = put_data(fs, ino, ino->size, NULL, to - ino->size);
    return r < 0 ? (int)r : 0;
}

static int f_truncate(struct inode *ino, uint64_t size)
{
    struct fat_fs *fs = FFS(ino);
    if (size > FAT_MAX_FILE) return -EFBIG;
    fat_lock(fs);
    int r = fs->readonly ? -EROFS : 0;
    if (!r && size < ino->size) {
        r = fat_truncate_clusters(fs, ino, size);
        if (!r) ino->size = size;
    } else if (!r) {
        r = fill_gap(fs, ino, size);
    }
    if (!r) {
        set_blocks(fs, ino);
        touch(ino);
        r = fat_write_inode(fs, ino);
    }
    fat_unlock(fs);
    return r;
}

static int f_sync_inode(struct inode *ino)
{
    struct fat_fs *fs = FFS(ino);
    if (!FII(ino)) return 0;
    fat_lock(fs);
    int r = fs->readonly ? 0 : fat_write_inode(fs, ino);
    fat_unlock(fs);
    return r;
}

static int64_t f_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct fat_fs *fs = FFS(ino);
    uint32_t cs = fs->cluster_size;
    uint8_t *kb = kmalloc(BC_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        fat_lock(fs);
        if (*pos >= ino->size) { fat_unlock(fs); break; }
        uint32_t clu;
        int r = fat_bmap(fs, ino, (uint32_t)(*pos / cs), false, &clu, NULL);
        uint64_t n = 0;
        if (!r && !clu) {
            fat_error(fs, "file is shorter than its size, at byte", *pos);
            r = -EIO;
        }
        if (!r) {
            uint64_t off = *pos % cs, dpos = fat_cluster_pos(fs, clu) + off;
            n = MIN(MIN(MIN(cs - off, BC_SIZE - dpos % BC_SIZE), len - done), ino->size - *pos);
            struct buf *b;
            uint8_t *d = fat_map(fs, dpos, true, &b);
            if (!d) r = -EIO;
            else {
                memcpy(kb, d, n);
                brelse(b);
            }
        }
        fat_unlock(fs);
        if (r) { err = r; break; }
        if (vfs_copy_out((uint8_t *)buf + done, kb, n, user)) { err = -EFAULT; break; }
        done += n;
        *pos += n;
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int64_t f_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct fat_fs *fs = FFS(ino);
    if (fs->readonly) return -EROFS;
    if (*pos >= FAT_MAX_FILE) return -EFBIG;
    if (len > FAT_MAX_FILE - *pos) len = FAT_MAX_FILE - *pos;
    uint8_t *kb = kmalloc(BC_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        uint64_t n = MIN((uint64_t)BC_SIZE, len - done);
        if (vfs_copy_in(kb, (const uint8_t *)buf + done, n, user)) { err = -EFAULT; break; }
        fat_lock(fs);
        int r = fill_gap(fs, ino, *pos);
        int64_t w = r ? r : put_data(fs, ino, *pos, kb, n);
        if (w > 0) {
            *pos += (uint64_t)w;
            done += (uint64_t)w;
            set_blocks(fs, ino);
            touch(ino);
            r = fat_write_inode(fs, ino);
        }
        fat_unlock(fs);
        if (w < 0) { err = w; break; }
        if (r) { err = r; break; }
        if ((uint64_t)w < n) { err = -ENOSPC; break; }
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int f_fsync(struct file *f)
{
    struct fat_fs *fs = FFS(f->inode);
    fat_lock(fs);
    int r = fs->readonly ? 0 : fat_flush(fs);
    fat_unlock(fs);
    return r;
}

static int64_t f_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct fat_fs *fs = FFS(f->inode);
    fat_lock(fs);
    int64_t r = fat_dir_getdents(fs, f->inode, &f->pos, kbuf, len);
    fat_unlock(fs);
    return r;
}

const struct inode_ops fat_dir_iops = {
    .lookup = f_lookup,
    .create = f_create,
    .mkdir = f_mkdir,
    .symlink = f_symlink,
    .link = f_link,
    .unlink = f_unlink,
    .rmdir = f_rmdir,
    .rename = f_rename,
    .sync_inode = f_sync_inode,
};

const struct inode_ops fat_file_iops = {
    .truncate = f_truncate,
    .sync_inode = f_sync_inode,
};

const struct file_ops fat_dir_fops = {
    .getdents = f_getdents,
    .fsync = f_fsync,
};

const struct file_ops fat_file_fops = {
    .read = f_read,
    .write = f_write,
    .fsync = f_fsync,
};
