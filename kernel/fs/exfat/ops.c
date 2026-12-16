/*
 * ops.c: exFAT as the VFS sees it.
 *
 * Like FAT, exFAT has regular files and directories only, with no owners
 * and no permission bits beyond "read-only": everything is owned by root
 * with mode 0755 (0555 when read-only).  Files may be far larger than
 * FAT's 4 GiB.
 *
 * A file may say that only its first "valid data length" bytes were ever
 * written; the rest reads as zeros.  Before Ditto writes to such a file it
 * writes those zeros out, so that afterwards the valid length is the size
 * again, and writing past the end fills the gap with zeros the same way.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <kernel/errno.h>
#include <kernel/slab.h>
#include <lib/string.h>

#define EX_MAX_FILE (1ull << 44)

static void stamp(struct inode *ino)
{
    uint32_t ts;
    uint8_t ms, off;
    ex_time_now(&ts, &ms, &off);
    ino->mtime = ex_time_decode(ts, ms, off, &ino->mtime_ns);
    ino->ctime = ino->mtime;
    ino->ctime_ns = ino->mtime_ns;
}

static void touch(struct inode *ino)
{
    stamp(ino);
    if (EXII(ino) && !S_ISDIR(ino->mode)) EXII(ino)->attr |= EX_ATTR_ARCH;
}

static struct inode *x_lookup(struct inode *dir, const char *name, int *err)
{
    struct exfat_fs *fs = EXFS(dir);
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) { *err = -ENOMEM; return NULL; }
    ex_lock(fs);
    struct inode *ino = NULL;
    int r = ex_dir_lookup(fs, dir, name, s);
    if (r) *err = r;
    else ino = ex_iget(fs, s, dir->ino, err);
    ex_unlock(fs);
    kfree(s);
    return ino;
}

static void new_set(struct ex_set *s, uint16_t attr, uint32_t start, uint64_t size)
{
    memset(&s->file, 0, sizeof s->file);
    memset(&s->stream, 0, sizeof s->stream);
    s->file.attr = attr;
    uint32_t ts;
    uint8_t ms, off;
    ex_time_now(&ts, &ms, &off);
    s->file.ctime = s->file.mtime = s->file.atime = ts;
    s->file.ctime_10ms = s->file.mtime_10ms = ms;
    s->file.ctime_off = s->file.mtime_off = s->file.atime_off = off;
    s->stream.flags = EX_ALLOC_POSSIBLE;
    s->stream.start = start;
    s->stream.size = s->stream.valid = size;
}

static int dir_changed(struct exfat_fs *fs, struct inode *dir)
{
    touch(dir);
    return ex_write_inode(fs, dir);
}

static int check_new(struct exfat_fs *fs, struct inode *dir, const char *name, struct ex_set *s)
{
    if (fs->readonly) return -EROFS;
    uint16_t tmp[EX_NAME_MAX + 1];
    int len, r = ex_name_to_utf16(name, tmp, &len);
    if (r) return r;
    r = ex_dir_lookup(fs, dir, name, s);
    if (r == 0) return -EEXIST;
    return r == -ENOENT ? 0 : r;
}

static int x_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev, struct inode **out)
{
    (void)rdev;
    if (!S_ISREG(mode)) return -EPERM;
    struct exfat_fs *fs = EXFS(dir);
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) return -ENOMEM;
    ex_lock(fs);
    int r = check_new(fs, dir, name, s);
    if (!r) {
        new_set(s, EX_ATTR_ARCH | ((mode & 0222) ? 0 : EX_ATTR_RO), 0, 0);
        r = ex_dir_add(fs, dir, name, s);
    }
    if (!r) {
        *out = ex_iget(fs, s, dir->ino, &r);
        if (*out) r = dir_changed(fs, dir);
    }
    ex_unlock(fs);
    kfree(s);
    return r;
}

static int x_mkdir(struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    (void)mode;
    struct exfat_fs *fs = EXFS(dir);
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) return -ENOMEM;
    ex_lock(fs);
    int r = check_new(fs, dir, name, s);
    uint32_t clu = 0;
    if (!r) r = ex_alloc(fs, 0, true, &clu);
    if (r) goto out;
    new_set(s, EX_ATTR_DIR, clu, fs->cluster_size);
    if ((r = ex_dir_add(fs, dir, name, s))) {
        ex_free(fs, clu, false, 1);
        goto out;
    }
    *out = ex_iget(fs, s, dir->ino, &r);
    if (!*out) goto out;
    dir->nlink++;
    r = dir_changed(fs, dir);
out:
    ex_unlock(fs);
    kfree(s);
    return r;
}

static int x_symlink(struct inode *dir, const char *name, const char *target, struct inode **out)
{
    (void)dir; (void)name; (void)target; (void)out;
    return -EPERM;
}

static int x_link(struct inode *dir, const char *name, struct inode *target)
{
    (void)dir; (void)name; (void)target;
    return -EPERM;
}

static void detach(struct exfat_fs *fs, struct inode *victim)
{
    ex_rehash(fs, victim, 0);
    victim->nlink = 0;
}

static int remove_name(struct inode *dir, const char *name, struct inode *victim, bool isdir)
{
    struct exfat_fs *fs = EXFS(dir);
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) return -ENOMEM;
    ex_lock(fs);
    int r = fs->readonly ? -EROFS : ex_dir_lookup(fs, dir, name, s);
    if (!r && isdir) {
        int e = ex_dir_empty(fs, victim);
        r = e < 0 ? e : e ? 0 : -ENOTEMPTY;
    }
    if (!r) r = ex_dir_remove(fs, s->pos, s->n);
    if (!r) {
        detach(fs, victim);
        if (isdir && dir->nlink > 2) dir->nlink--;
        r = dir_changed(fs, dir);
    }
    ex_unlock(fs);
    kfree(s);
    return r;
}

static int x_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    return remove_name(dir, name, victim, false);
}

static int x_rmdir(struct inode *dir, const char *name, struct inode *victim)
{
    return remove_name(dir, name, victim, true);
}

static int x_rename(struct inode *odir, const char *oname, struct inode *ndir, const char *nname, struct inode *victim)
{
    struct exfat_fs *fs = EXFS(odir);
    struct ex_set *s = kmalloc(sizeof *s * 2);
    if (!s) return -ENOMEM;
    struct ex_set *ns = s + 1;
    ex_lock(fs);
    struct inode *src = NULL;
    uint16_t tmp[EX_NAME_MAX + 1];
    int len;
    int r = fs->readonly ? -EROFS : ex_name_to_utf16(nname, tmp, &len);
    if (!r) r = ex_dir_lookup(fs, odir, oname, s);
    if (r) goto out;
    if (!(src = ex_iget(fs, s, odir->ino, &r))) goto out;
    if (victim == src) victim = NULL;
    bool isdir = S_ISDIR(src->mode);
    if (victim) {
        if (S_ISDIR(victim->mode)) {
            int e = ex_dir_empty(fs, victim);
            if (e <= 0) { r = e < 0 ? e : -ENOTEMPTY; goto out; }
        }
        if ((r = ex_dir_lookup(fs, ndir, nname, ns))) goto out;
        if ((r = ex_dir_remove(fs, ns->pos, ns->n))) goto out;
        if (S_ISDIR(victim->mode) && ndir->nlink > 2) ndir->nlink--;
        detach(fs, victim);
    }
    /* The same file and stream entries under the new name; the inode's
     * current state is written into them right after. */
    ns->file = s->file;
    ns->stream = s->stream;
    if ((r = ex_dir_add(fs, ndir, nname, ns))) goto out;
    if ((r = ex_dir_remove(fs, s->pos, s->n))) goto out;
    struct exfat_ii *ii = EXII(src);
    memcpy(ii->set, ns->pos, sizeof ii->set);
    ii->nset = ns->n;
    ex_rehash(fs, src, ns->pos[0]);
    ii->parent = ndir->ino;
    if (isdir && odir != ndir) {
        if (odir->nlink > 2) odir->nlink--;
        ndir->nlink++;
    }
    r = ex_write_inode(fs, src);
    if (!r) r = dir_changed(fs, odir);
    if (!r && ndir != odir) r = dir_changed(fs, ndir);
out:
    ex_unlock(fs);
    if (src) inode_put(src);
    kfree(s);
    return r;
}

/* ---- file data ---- */

/* Copies len bytes from buf (zeros if NULL) into the file at pos,
 * allocating clusters as needed.  With the lock held. */
static int64_t put_data(struct exfat_fs *fs, struct inode *ino, uint64_t pos, const uint8_t *buf, uint64_t len)
{
    struct exfat_ii *ii = EXII(ino);
    uint32_t cs = fs->cluster_size;
    uint64_t done = 0;
    while (done < len) {
        uint32_t clu;
        int r = ex_bmap(fs, ino, (uint32_t)(pos / cs), true, &clu);
        if (r) return done ? (int64_t)done : r;
        uint64_t off = pos % cs, dpos = ex_cluster_pos(fs, clu) + off;
        uint64_t n = MIN(MIN(cs - off, BC_SIZE - dpos % BC_SIZE), len - done);
        struct buf *b;
        uint8_t *d = ex_map(fs, dpos, !(dpos % BC_SIZE == 0 && n == BC_SIZE), &b);
        if (!d) return done ? (int64_t)done : -EIO;
        if (buf) memcpy(d, buf + done, n);
        else memset(d, 0, n);
        ex_dirty(fs, b, d, (uint32_t)n);
        brelse(b);
        done += n;
        pos += n;
        if (pos > ino->size) ino->size = pos;
        if (pos > ii->valid) ii->valid = pos;
    }
    return (int64_t)done;
}

static void set_blocks(struct exfat_fs *fs, struct inode *ino)
{
    ino->blocks = ex_alloc_size(fs, ino) / 512;
}

/* Zeros from the end of the written data up to `to` (at least the size),
 * so that the valid length is the size again. */
static int fill_to(struct exfat_fs *fs, struct inode *ino, uint64_t to)
{
    struct exfat_ii *ii = EXII(ino);
    if (to < ino->size) to = ino->size;
    if (ii->valid >= to) return 0;
    int64_t r = put_data(fs, ino, ii->valid, NULL, to - ii->valid);
    return r < 0 ? (int)r : 0;
}

static int x_truncate(struct inode *ino, uint64_t size)
{
    struct exfat_fs *fs = EXFS(ino);
    struct exfat_ii *ii = EXII(ino);
    if (size > EX_MAX_FILE) return -EFBIG;
    ex_lock(fs);
    int r = fs->readonly ? -EROFS : 0;
    if (!r && size < ino->size) {
        r = ex_truncate_clusters(fs, ino, size);
        if (!r) {
            ino->size = size;
            if (ii->valid > size) ii->valid = size;
        }
    } else if (!r) {
        r = fill_to(fs, ino, size);
    }
    if (!r) {
        set_blocks(fs, ino);
        touch(ino);
        r = ex_write_inode(fs, ino);
    }
    ex_unlock(fs);
    return r;
}

static int x_sync_inode(struct inode *ino)
{
    struct exfat_fs *fs = EXFS(ino);
    if (!EXII(ino)) return 0;
    ex_lock(fs);
    int r = fs->readonly ? 0 : ex_write_inode(fs, ino);
    ex_unlock(fs);
    return r;
}

static int64_t x_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct exfat_fs *fs = EXFS(ino);
    struct exfat_ii *ii = EXII(ino);
    uint32_t cs = fs->cluster_size;
    uint8_t *kb = kmalloc(BC_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        ex_lock(fs);
        if (*pos >= ino->size) { ex_unlock(fs); break; }
        uint64_t n = 0;
        int r = 0;
        if (*pos >= ii->valid) {
            /* never written: zeros, without looking at the clusters */
            n = MIN(MIN((uint64_t)BC_SIZE, len - done), ino->size - *pos);
            memset(kb, 0, n);
        } else {
            uint32_t clu;
            r = ex_bmap(fs, ino, (uint32_t)(*pos / cs), false, &clu);
            if (!r && !clu) {
                ex_error(fs, "file is shorter than its size, at byte", *pos);
                r = -EIO;
            }
            if (!r) {
                uint64_t off = *pos % cs, dpos = ex_cluster_pos(fs, clu) + off;
                n = MIN(MIN(MIN(cs - off, BC_SIZE - dpos % BC_SIZE), len - done), ii->valid - *pos);
                struct buf *b;
                uint8_t *d = ex_map(fs, dpos, true, &b);
                if (!d) r = -EIO;
                else {
                    memcpy(kb, d, n);
                    brelse(b);
                }
            }
        }
        ex_unlock(fs);
        if (r) { err = r; break; }
        if (vfs_copy_out((uint8_t *)buf + done, kb, n, user)) { err = -EFAULT; break; }
        done += n;
        *pos += n;
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int64_t x_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct exfat_fs *fs = EXFS(ino);
    if (fs->readonly) return -EROFS;
    if (*pos >= EX_MAX_FILE) return -EFBIG;
    if (len > EX_MAX_FILE - *pos) len = EX_MAX_FILE - *pos;
    uint8_t *kb = kmalloc(BC_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        uint64_t n = MIN((uint64_t)BC_SIZE, len - done);
        if (vfs_copy_in(kb, (const uint8_t *)buf + done, n, user)) { err = -EFAULT; break; }
        ex_lock(fs);
        int r = fill_to(fs, ino, *pos);
        int64_t w = r ? r : put_data(fs, ino, *pos, kb, n);
        if (w > 0) {
            *pos += (uint64_t)w;
            done += (uint64_t)w;
            set_blocks(fs, ino);
            touch(ino);
            r = ex_write_inode(fs, ino);
        }
        ex_unlock(fs);
        if (w < 0) { err = w; break; }
        if (r) { err = r; break; }
        if ((uint64_t)w < n) { err = -ENOSPC; break; }
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int x_fsync(struct file *f)
{
    struct exfat_fs *fs = EXFS(f->inode);
    ex_lock(fs);
    int r = fs->readonly ? 0 : ex_flush(fs);
    ex_unlock(fs);
    return r;
}

static int64_t x_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct exfat_fs *fs = EXFS(f->inode);
    ex_lock(fs);
    int64_t r = ex_dir_getdents(fs, f->inode, &f->pos, kbuf, len);
    ex_unlock(fs);
    return r;
}

const struct inode_ops ex_dir_iops = {
    .lookup = x_lookup,
    .create = x_create,
    .mkdir = x_mkdir,
    .symlink = x_symlink,
    .link = x_link,
    .unlink = x_unlink,
    .rmdir = x_rmdir,
    .rename = x_rename,
    .sync_inode = x_sync_inode,
};

const struct inode_ops ex_file_iops = {
    .truncate = x_truncate,
    .sync_inode = x_sync_inode,
};

const struct file_ops ex_dir_fops = {
    .getdents = x_getdents,
    .fsync = x_fsync,
};

const struct file_ops ex_file_fops = {
    .read = x_read,
    .write = x_write,
    .fsync = x_fsync,
};
