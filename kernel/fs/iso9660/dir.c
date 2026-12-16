/*
 * dir.c: ISO 9660 directories and files: walking directory records,
 * names, inodes, lookup, readdir, read and readlink.
 *
 * SPDX-License-Identifier: MIT
 */
#include "iso.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- names ---- */

static size_t put_utf8(char *out, size_t j, uint32_t c)
{
    if (c < 0x80) out[j++] = (char)c;
    else if (c < 0x800) {
        out[j++] = (char)(0xC0 | c >> 6);
        out[j++] = (char)(0x80 | (c & 63));
    } else if (c < 0x10000) {
        out[j++] = (char)(0xE0 | c >> 12);
        out[j++] = (char)(0x80 | ((c >> 6) & 63));
        out[j++] = (char)(0x80 | (c & 63));
    } else {
        out[j++] = (char)(0xF0 | c >> 18);
        out[j++] = (char)(0x80 | ((c >> 12) & 63));
        out[j++] = (char)(0x80 | ((c >> 6) & 63));
        out[j++] = (char)(0x80 | (c & 63));
    }
    return j;
}

/* Strip ";1" and, from "NAME.", the dot left by an empty extension. */
static size_t strip_version(char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] == ';') { n = i; break; }
    if (n > 1 && s[n - 1] == '.') n--;
    s[n] = 0;
    return n;
}

static void joliet_name(const uint8_t *p, uint32_t n, char *out)
{
    size_t j = 0;
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        uint32_t c = (uint32_t)p[i] << 8 | p[i + 1];
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
            uint32_t lo = (uint32_t)p[i + 2] << 8 | p[i + 3];
            if (lo >= 0xDC00 && lo < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (c == '/' || c == 0) c = '_';
        if (j + 4 > NAME_MAX) break;
        j = put_utf8(out, j, c);
    }
    out[j] = 0;
    strip_version(out, j);
}

static void plain_name(const uint8_t *p, uint32_t n, char *out)
{
    size_t j = 0;
    for (uint32_t i = 0; i < n && j < NAME_MAX; i++) {
        uint8_t c = p[i];
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c - 'A' + 'a');
        if (c == '/' || c == 0 || c >= 0x80) c = '_';
        out[j++] = (char)c;
    }
    out[j] = 0;
    strip_version(out, j);
}

/* ---- directory records ---- */

void iso_rec_free(struct iso_rec *r)
{
    kfree(r->link);
    r->link = NULL;
}

int iso_next(struct iso_fs *fs, struct iso_dirpos *p, struct iso_rec *r)
{
    uint8_t rec[256];
    for (;;) {
        if (p->off >= p->size) return 0;
        uint64_t pos = (uint64_t)p->extent * fs->lbs + p->off;
        uint32_t room = fs->lbs - p->off % fs->lbs;
        int e = iso_read(fs, pos, rec, 1);
        if (e) return e;
        uint8_t len = rec[0];
        if (len == 0) {                         /* the rest of this block is padding */
            p->off += room;
            continue;
        }
        if (len < 34 || len > room) {
            printk("iso9660: %s: bad directory record at byte %lu\n", fs->bd->name,
                   (unsigned long)pos);
            return -EIO;
        }
        if ((e = iso_read(fs, pos, rec, len))) return e;
        p->off += len;
        uint8_t nlen = rec[32];
        if (33u + nlen > len) return -EIO;
        memset(r, 0, sizeof *r);
        r->pos = pos;
        r->extent = le32(rec + 2);
        r->size = le32(rec + 10);
        r->flags = rec[25];
        r->time = iso_time7(rec + 18);
        r->mtime = r->atime = r->ctime = r->time;
        r->dot = nlen == 1 && rec[33] == 0;
        r->dotdot = nlen == 1 && rec[33] == 1;
        if (r->dot) strlcpy(r->name, ".", sizeof r->name);
        else if (r->dotdot) strlcpy(r->name, "..", sizeof r->name);
        else if (fs->joliet) joliet_name(rec + 33, nlen, r->name);
        else plain_name(rec + 33, nlen, r->name);
        if (fs->rock) iso_rock(fs, rec, len, r);
        if (!r->name[0]) strlcpy(r->name, "_", sizeof r->name);
        return 1;
    }
}

/* ---- inodes ---- */

static struct deck *bucket(struct iso_fs *fs, uint64_t key) { return &fs->ihash[(key >> 5) % ISO_IHASH]; }

static struct inode *find(struct iso_fs *fs, uint64_t key)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, bucket(fs, key)) {
        struct iso_ii *ii = deck_entry(pos, struct iso_ii, hash);
        if (ii->key == key) return inode_get(ii->vfs);
    }
    return NULL;
}

static bool is_dir(const struct iso_rec *r)
{
    if (r->cl) return true;
    if (r->px) return S_ISDIR(r->mode);
    return r->flags & ISO_DIR;
}

/* The key of a record: a directory's "." position, else the record's. */
static uint64_t key_of(struct iso_fs *fs, const struct iso_rec *r)
{
    if (r->cl) return (uint64_t)r->cl * fs->lbs;
    if (is_dir(r)) return (uint64_t)r->extent * fs->lbs;
    return r->pos;
}

/* A relocated directory: its own "." record holds its real extent and size. */
static int read_dot(struct iso_fs *fs, uint32_t extent, struct iso_rec *out)
{
    struct iso_dirpos p = { .extent = extent, .size = fs->lbs, .off = 0 };
    int r = iso_next(fs, &p, out);
    if (r < 0) return r;
    if (r == 0 || !out->dot) { iso_rec_free(out); return -EIO; }
    return 0;
}

static struct inode *make_inode(struct iso_fs *fs, uint64_t key, struct iso_rec *r,
                                struct iso_extent *ext, uint32_t next, uint64_t parent, int *err)
{
    uint32_t mode;
    bool dir = is_dir(r);
    if (r->px) {
        mode = r->mode & (S_IFMT | 07777);
        if (!(mode & S_IFMT)) mode |= dir ? S_IFDIR : S_IFREG;
        if (dir) mode = (mode & ~S_IFMT) | S_IFDIR;
    } else mode = dir ? (S_IFDIR | 0555) : (S_IFREG | 0555);
    struct inode *ino = inode_new(fs->sb, mode);
    struct iso_ii *ii = kzalloc(sizeof *ii);
    if (!ino || !ii) {
        kfree(ino);
        kfree(ii);
        kfree(ext);
        *err = -ENOMEM;
        return NULL;
    }
    ino->ino = key;
    ino->priv = ii;
    ii->fs = fs;
    ii->vfs = ino;
    ii->key = key;
    ii->ext = ext;
    ii->next = next;
    ii->parent = parent;
    ii->zf = r->zf;
    deck_node_init(&ii->hash);
    deck_push_back(bucket(fs, key), &ii->hash);
    uint64_t size = 0;
    for (uint32_t i = 0; i < next; i++) size += ext[i].len;
    ino->size = size;
    ino->blocks = (size + 511) / 512;
    ino->uid = r->px ? r->uid : 0;
    ino->gid = r->px ? r->gid : 0;
    ino->nlink = r->px && r->nlink ? r->nlink : 1;
    ino->mtime = r->mtime;
    ino->atime = r->atime;
    ino->ctime = r->ctime;
    ino->mtime_ns = ino->atime_ns = ino->ctime_ns = 0;
    if (r->pn && (S_ISCHR(mode) || S_ISBLK(mode))) ino->rdev = r->rdev;
    if (S_ISLNK(mode)) {
        ii->link = r->link;
        r->link = NULL;
        ino->size = ii->link ? strlen(ii->link) : 0;
        ino->blocks = 0;
    }
    if (S_ISDIR(mode)) {
        ino->iops = &iso_dir_iops;
        ino->fops = &iso_dir_fops;
    } else if (S_ISLNK(mode)) {
        ino->iops = &iso_link_iops;
    } else if (S_ISREG(mode)) {
        ino->iops = &iso_file_iops;
        ino->fops = &iso_file_fops;
    } else {
        ino->iops = &iso_file_iops;     /* devices, FIFOs, sockets: the VFS gives them their ops */
    }
    return ino;
}

/* The inode for record r, read from directory position p (just past r).
 * A file split into several extents continues in the next records. */
struct inode *iso_iget(struct iso_fs *fs, struct iso_dirpos *p, struct iso_rec *r,
                       uint64_t parent, int *err)
{
    uint64_t key = key_of(fs, r);
    struct inode *ino = find(fs, key);
    if (ino) return ino;
    struct iso_rec real;
    struct iso_rec *src = r;
    if (r->cl) {
        if ((*err = read_dot(fs, r->cl, &real))) return NULL;
        real.px = r->px; real.mode = r->mode; real.nlink = r->nlink;
        real.uid = r->uid; real.gid = r->gid;
        real.mtime = r->mtime; real.atime = r->atime; real.ctime = r->ctime;
        src = &real;
    }
    uint32_t cap = 1, n = 0;
    struct iso_extent *ext = kmalloc(sizeof *ext);
    if (!ext) { *err = -ENOMEM; return NULL; }
    ext[n++] = (struct iso_extent){ src->extent, src->size };
    if (!is_dir(src) && (src->flags & ISO_MULTI) && p) {
        struct iso_dirpos q = *p;
        struct iso_rec more;
        while (n < 4096) {
            int e = iso_next(fs, &q, &more);
            if (e <= 0) break;
            iso_rec_free(&more);
            if (n == cap) {
                struct iso_extent *bigger = kmalloc(sizeof *ext * cap * 2);
                if (!bigger) break;
                memcpy(bigger, ext, sizeof *ext * n);
                kfree(ext);
                ext = bigger;
                cap *= 2;
            }
            ext[n++] = (struct iso_extent){ more.extent, more.size };
            if (!(more.flags & ISO_MULTI)) break;
        }
    }
    ino = make_inode(fs, key, src, ext, n, parent, err);
    if (src == &real) iso_rec_free(&real);
    return ino;
}

struct inode *iso_root(struct iso_fs *fs, int *err)
{
    struct iso_dirpos p = { .extent = fs->root_extent, .size = fs->root_size, .off = 0 };
    struct iso_rec r;
    int e = iso_next(fs, &p, &r);
    if (e <= 0 || !r.dot) {
        if (e > 0) iso_rec_free(&r);
        *err = e < 0 ? e : -EIO;
        return NULL;
    }
    r.flags |= ISO_DIR;
    if (r.px) r.mode = (r.mode & 07777) | S_IFDIR;
    uint64_t key = (uint64_t)fs->root_extent * fs->lbs;
    struct iso_extent *ext = kmalloc(sizeof *ext);
    if (!ext) { iso_rec_free(&r); *err = -ENOMEM; return NULL; }
    ext[0] = (struct iso_extent){ fs->root_extent, fs->root_size };
    r.extent = fs->root_extent;
    struct inode *ino = make_inode(fs, key, &r, ext, 1, key, err);
    iso_rec_free(&r);
    return ino;
}

/* Directory records hidden from listings and lookups. */
static bool hidden(const struct iso_rec *r)
{
    return r->dot || r->dotdot || r->re || (r->flags & ISO_ASSOCIATED);
}

/* Following entries of a multi-extent file are not names of their own. */
static void skip_continuations(struct iso_fs *fs, struct iso_dirpos *p, const struct iso_rec *r)
{
    if (is_dir(r) || !(r->flags & ISO_MULTI)) return;
    struct iso_rec more;
    for (int i = 0; i < 4096; i++) {
        struct iso_dirpos save = *p;
        int e = iso_next(fs, p, &more);
        if (e <= 0) { *p = save; return; }
        iso_rec_free(&more);
        if (!(more.flags & ISO_MULTI)) return;
    }
}

static bool name_eq(struct iso_fs *fs, const char *a, const char *b)
{
    if (fs->rock) return strcmp(a, b) == 0;
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
        if (!x) return true;
    }
}

static struct inode *i_lookup(struct inode *dir, const char *name, int *err)
{
    struct iso_fs *fs = IFS(dir);
    struct iso_ii *di = III(dir);
    mutex_lock(&fs->lock);
    struct iso_dirpos p = { .extent = di->ext[0].lba, .size = di->ext[0].len, .off = 0 };
    struct inode *ino = NULL;
    *err = -ENOENT;
    struct iso_rec r;
    int e;
    while ((e = iso_next(fs, &p, &r)) > 0) {
        if (!hidden(&r) && name_eq(fs, r.name, name)) {
            *err = 0;
            ino = iso_iget(fs, &p, &r, di->key, err);
            iso_rec_free(&r);
            break;
        }
        skip_continuations(fs, &p, &r);
        iso_rec_free(&r);
    }
    if (e < 0) *err = e;
    mutex_unlock(&fs->lock);
    return ino;
}

/* f->pos: 0 ".", 1 "..", then 2 + byte offset of the next record. */
static int64_t i_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct inode *dir = f->inode;
    struct iso_fs *fs = IFS(dir);
    struct iso_ii *di = III(dir);
    uint8_t *out = kbuf;
    uint64_t used = 0;
    mutex_lock(&fs->lock);
    if (f->pos == 0) {
        size_t n = dirent_emit(out, len, di->key, 1, DT_DIR, ".");
        if (!n) goto done;
        used += n;
        f->pos = 1;
    }
    if (f->pos == 1) {
        size_t n = dirent_emit(out + used, len - used, di->parent, 2, DT_DIR, "..");
        if (!n) goto done;
        used += n;
        f->pos = 2;
    }
    struct iso_dirpos p = { .extent = di->ext[0].lba, .size = di->ext[0].len,
                            .off = (uint32_t)(f->pos - 2) };
    struct iso_rec r;
    for (;;) {
        int e = iso_next(fs, &p, &r);
        if (e < 0) { if (!used) used = (uint64_t)e; break; }
        if (e == 0) { f->pos = 2 + (uint64_t)p.size; break; }
        if (hidden(&r)) {
            iso_rec_free(&r);
            f->pos = 2 + p.off;
            continue;
        }
        int err = 0;
        uint64_t key = key_of(fs, &r);
        uint32_t mode = is_dir(&r) ? S_IFDIR : r.px ? r.mode : S_IFREG;
        struct iso_dirpos after = p;
        skip_continuations(fs, &after, &r);
        size_t n = dirent_emit(out + used, len - used, key, 2 + after.off, mode_to_dtype(mode), r.name);
        (void)err;
        iso_rec_free(&r);
        if (!n) break;
        used += n;
        p = after;
        f->pos = 2 + p.off;
    }
done:
    mutex_unlock(&fs->lock);
    return (int64_t)used;
}

static int64_t i_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct iso_fs *fs = IFS(ino);
    struct iso_ii *ii = III(ino);
    if (ii->zf) {
        if (!fs->warned_zf) {
            printk("iso9660: %s: zisofs-compressed files can't be read yet\n", fs->bd->name);
            fs->warned_zf = true;
        }
        return -EIO;
    }
    uint8_t *kb = kmalloc(BC_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len && *pos < ino->size) {
        uint64_t at = *pos, base = 0;
        uint32_t i = 0;
        while (i < ii->next && at >= base + ii->ext[i].len) base += ii->ext[i++].len;
        if (i == ii->next) break;
        uint64_t in = at - base;
        uint64_t n = MIN(MIN((uint64_t)BC_SIZE, len - done), ii->ext[i].len - in);
        mutex_lock(&fs->lock);
        int r = iso_read(fs, (uint64_t)ii->ext[i].lba * fs->lbs + in, kb, (uint32_t)n);
        mutex_unlock(&fs->lock);
        if (r) { err = r; break; }
        if ((r = vfs_copy_out((uint8_t *)buf + done, kb, n, user))) { err = r; break; }
        done += n;
        *pos += n;
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int64_t i_readlink(struct inode *ino, char *buf, uint64_t len)
{
    struct iso_ii *ii = III(ino);
    if (!ii->link) return -EIO;
    uint64_t n = MIN(len, strlen(ii->link));
    memcpy(buf, ii->link, n);
    return (int64_t)n;
}

const struct inode_ops iso_dir_iops = { .lookup = i_lookup };
const struct inode_ops iso_file_iops = { 0 };
const struct inode_ops iso_link_iops = { .readlink = i_readlink };
const struct file_ops iso_dir_fops = { .getdents = i_getdents };
const struct file_ops iso_file_fops = { .read = i_read };
