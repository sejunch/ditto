/*
 * index.c: inodes, directories (B-trees of $FILE_NAME keys in $INDEX_ROOT
 * and INDX blocks), file data and links.
 *
 * Lookups go down the B-tree, comparing names as Windows does: each
 * UTF-16 unit through $UpCase, so "README.TXT" finds "readme.txt".  An
 * exact match wins over one that differs in case.  Listings walk the root
 * and then every INDX block in use, in disk order, as Linux's drivers do,
 * so directory offsets stay valid without holding the tree.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>
#include <lib/utf8.h>

#define REF_MASK 0xFFFFFFFFFFFFull

/* ---- names ---- */

int ntfs_name_utf8(const uint8_t *u16, int n, char *out, size_t cap)
{
    size_t j = 0;
    for (int i = 0; i < n; i++) {
        uint32_t cp = nt16(u16 + 2 * i);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n) {
            uint32_t lo = nt16(u16 + 2 * (i + 1));
            if (lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;   /* a lone surrogate */
        if (cp == '/' || cp == 0) cp = 0xFFFD;
        char tmp[4];
        int k = utf8_encode(cp, tmp);
        if (j + (size_t)k + 1 > cap) return -ENAMETOOLONG;
        memcpy(out + j, tmp, (size_t)k);
        j += (size_t)k;
    }
    out[j] = 0;
    return 0;
}

static int name_utf16(const char *name, uint16_t *out, int *len)
{
    size_t n = strlen(name);
    int k = 0;
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        i += (size_t)utf8_decode((const uint8_t *)name + i, n - i, &cp);
        if (cp >= 0x10000) {
            if (k + 2 > NTFS_NAME_MAX) return -ENAMETOOLONG;
            cp -= 0x10000;
            out[k++] = (uint16_t)(0xD800 + (cp >> 10));
            out[k++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else {
            if (k + 1 > NTFS_NAME_MAX) return -ENAMETOOLONG;
            out[k++] = (uint16_t)cp;
        }
    }
    *len = k;
    return 0;
}

static uint16_t up(struct ntfs_fs *fs, uint16_t c)
{
    if (fs->upcase) return c < fs->upcase_len ? fs->upcase[c] : c;
    return c >= 'a' && c <= 'z' ? (uint16_t)(c - 32) : c;
}

/* Windows' order for file names; *exact tells whether the units match too. */
static int collate(struct ntfs_fs *fs, const uint16_t *a, int la, const uint8_t *b, int lb,
                   bool *exact)
{
    int n = MIN(la, lb);
    *exact = la == lb;
    for (int i = 0; i < n; i++) {
        uint16_t x = a[i], y = nt16(b + 2 * i);
        if (x != y) *exact = false;
        uint16_t ux = up(fs, x), uy = up(fs, y);
        if (ux != uy) return ux < uy ? -1 : 1;
    }
    return la < lb ? -1 : la > lb ? 1 : 0;
}

/* ---- index entries ---- */

struct ie {
    const uint8_t *e;
    uint32_t len;
    uint16_t flags;
    uint64_t ref;
    const uint8_t *key;         /* the $FILE_NAME value; NULL for the last entry */
    const uint8_t *name;
    int nlen;
    uint8_t ns;
    uint64_t subnode;
};

struct ie_pos {
    const uint8_t *b;
    uint32_t off, end;
    uint64_t recno;
};

static int ie_next(struct ntfs_fs *fs, struct ie_pos *p, struct ie *out)
{
    if (p->off + 16 > p->end) goto bad;
    const uint8_t *e = p->b + p->off;
    uint32_t len = nt16(e + 8), klen = nt16(e + 10);
    uint16_t flags = nt16(e + 12);
    if (len < 16 || (len & 7) || p->off + len > p->end) goto bad;
    if ((flags & IE_SUBNODE) && len < 24) goto bad;
    out->e = e;
    out->len = len;
    out->flags = flags;
    out->ref = nt64(e);
    out->subnode = flags & IE_SUBNODE ? nt64(e + len - 8) : 0;
    out->key = NULL;
    if (!(flags & IE_LAST)) {
        uint32_t room = len - 16 - (flags & IE_SUBNODE ? 8 : 0);
        if (klen < 66 || klen > room) goto bad;
        const uint8_t *k = e + 16;
        if (66u + 2u * k[64] > klen) goto bad;
        out->key = k;
        out->nlen = k[64];
        out->ns = k[65];
        out->name = k + 66;
    }
    p->off += len;
    return 0;
bad:
    ntfs_error(fs, "directory %lu: a damaged index entry", (unsigned long)p->recno);
    return -EIO;
}

/* The entries of the index root. */
static void root_pos(struct ntfs_ii *ii, struct ie_pos *p)
{
    const uint8_t *h = ii->iroot + 16;
    p->b = h;
    p->off = nt32(h);
    p->end = nt32(h + 4);
    p->recno = ii->recno;
}

/* INDX block at vcn into buf (iblock bytes); its entries in *p. */
static int read_block(struct ntfs_fs *fs, struct ntfs_ii *ii, uint64_t vcn, uint8_t *buf,
                      struct ie_pos *p)
{
    uint64_t pos = vcn * ii->ivcn;
    if (!ii->ialloc.present || pos / ii->ivcn != vcn || pos + ii->iblock > ii->ialloc.size) {
        ntfs_error(fs, "directory %lu: an index entry points to block %lu, past the index",
                   (unsigned long)ii->recno, (unsigned long)vcn);
        return -EIO;
    }
    int r = ntfs_stream_read(fs, &ii->ialloc, pos, buf, ii->iblock);
    if (r) return r;
    if ((r = ntfs_fixup(fs, buf, ii->iblock, "INDX", "index block of directory", ii->recno)))
        return r;
    if (nt64(buf + 16) != vcn) {
        ntfs_error(fs, "directory %lu: index block at %lu says it is block %lu",
                   (unsigned long)ii->recno, (unsigned long)vcn, (unsigned long)nt64(buf + 16));
        return -EIO;
    }
    uint32_t eoff = nt32(buf + 24), total = nt32(buf + 28);
    if (eoff < 16 || eoff > total || 24 + total > ii->iblock) {
        ntfs_error(fs, "directory %lu: index block %lu has a bad header", (unsigned long)ii->recno,
                   (unsigned long)vcn);
        return -EIO;
    }
    p->b = buf + 24;
    p->off = eoff;
    p->end = total;
    p->recno = ii->recno;
    return 0;
}

/* ---- inodes ---- */

static struct deck *bucket(struct ntfs_fs *fs, uint64_t recno) { return &fs->ihash[recno % NTFS_IHASH]; }

static struct inode *find(struct ntfs_fs *fs, uint64_t recno)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, bucket(fs, recno)) {
        struct ntfs_ii *ii = deck_entry(pos, struct ntfs_ii, hash);
        if (ii->recno == recno) return inode_get(ii->vfs);
    }
    return NULL;
}

struct gather {
    struct ntfs_ii *ii;
    uint64_t recno;
    bool have_si;
    uint64_t mtime, atime, ctime;
    uint32_t names;
    bool have_parent;
    uint64_t parent;
    struct ntfs_stream bitmap, reparse;
};

static int gather_attr(struct ntfs_fs *fs, const uint8_t *a, uint32_t len, void *ctx)
{
    struct gather *g = ctx;
    struct ntfs_ii *ii = g->ii;
    uint32_t type = nt32(a);
    const uint8_t *v = a[8] ? NULL : a + nt16(a + 20);
    uint32_t vlen = a[8] ? 0 : nt32(a + 16);
    switch (type) {
    case AT_STANDARD_INFORMATION:
        if (v && vlen >= 48 && !g->have_si) {
            g->have_si = true;
            g->mtime = nt64(v + 8);
            g->ctime = nt64(v + 16);
            g->atime = nt64(v + 24);
            ii->fa = nt32(v + 32);
        }
        return 0;
    case AT_FILE_NAME:
        if (v && vlen >= 66 && 66u + 2u * v[64] <= vlen) {
            if (v[65] != NS_DOS) g->names++;
            if (!g->have_parent) {
                g->have_parent = true;
                g->parent = nt64(v) & REF_MASK;
            }
        }
        return 0;
    case AT_DATA:
        if (ntfs_attr_is(a, AT_DATA, "")) return ntfs_stream_add(fs, &ii->data, a, len, g->recno);
        return 0;
    case AT_INDEX_ROOT:
        if (ntfs_attr_is(a, AT_INDEX_ROOT, "$I30") && v && !ii->iroot) {
            ii->iroot = kmalloc(vlen ? vlen : 1);
            if (!ii->iroot) return -ENOMEM;
            memcpy(ii->iroot, v, vlen);
            ii->iroot_len = vlen;
        }
        return 0;
    case AT_INDEX_ALLOCATION:
        if (ntfs_attr_is(a, AT_INDEX_ALLOCATION, "$I30"))
            return ntfs_stream_add(fs, &ii->ialloc, a, len, g->recno);
        return 0;
    case AT_BITMAP:
        if (ntfs_attr_is(a, AT_BITMAP, "$I30")) return ntfs_stream_add(fs, &g->bitmap, a, len, g->recno);
        return 0;
    case AT_REPARSE_POINT:
        return ntfs_stream_add(fs, &g->reparse, a, len, g->recno);
    default:
        return 0;
    }
}

/* The first long name's parent of record recno. */
static int parent_of(struct ntfs_fs *fs, uint64_t recno, uint64_t *parent)
{
    struct gather g = { 0 };
    struct ntfs_ii tmp = { 0 };
    g.ii = &tmp;
    g.recno = recno;
    int r = ntfs_each_attr(fs, recno, gather_attr, &g, NULL);
    ntfs_stream_free(&tmp.data);
    ntfs_stream_free(&tmp.ialloc);
    ntfs_stream_free(&g.bitmap);
    ntfs_stream_free(&g.reparse);
    kfree(tmp.iroot);
    if (r) return r;
    if (!g.have_parent) return -EIO;
    *parent = g.parent;
    return 0;
}

/* A reparse point's target as a Linux path; NULL if it isn't a link. */
static char *link_target(struct ntfs_fs *fs, const uint8_t *rp, uint32_t rlen, uint64_t dir)
{
    if (rlen < 8) return NULL;
    uint32_t tag = nt32(rp), dlen = nt16(rp + 4);
    if (8 + dlen > rlen) return NULL;
    char *out = kmalloc(4096);
    if (!out) return NULL;
    if (tag == TAG_LX_SYMLINK) {
        if (dlen < 4 || dlen - 4 >= 4096) goto no;
        memcpy(out, rp + 12, dlen - 4);
        out[dlen - 4] = 0;
        return out;
    }
    if (tag != TAG_SYMLINK && tag != TAG_MOUNT_POINT) goto no;
    uint32_t base = tag == TAG_SYMLINK ? 20 : 16;
    if (base > 8 + dlen) goto no;
    uint32_t so = nt16(rp + 8), sl = nt16(rp + 10), po = nt16(rp + 12), pl = nt16(rp + 14);
    bool relative = tag == TAG_SYMLINK && (nt32(rp + 16) & 1);
    const uint8_t *name = rp + base + so;
    uint32_t nlen = sl;
    if (!sl) { name = rp + base + po; nlen = pl; }
    if ((uint32_t)(name - rp) + nlen > 8 + dlen || (nlen & 1)) goto no;
    char *raw = kmalloc(4096);
    if (!raw) goto no;
    if (ntfs_name_utf8(name, (int)(nlen / 2), raw, 4096)) { kfree(raw); goto no; }
    for (char *c = raw; *c; c++)
        if (*c == '\\') *c = '/';
    const char *path = raw;
    bool absolute = false;
    if (!relative) {
        if (!strncmp(path, "/?" "?/", 4)) path += 4;
        if (((path[0] | 0x20) >= 'a' && (path[0] | 0x20) <= 'z') && path[1] == ':' &&
            (path[2] == '/' || !path[2])) {
            path += path[2] ? 3 : 2;
            absolute = true;
        }
    }
    if (!absolute) {
        strlcpy(out, path, 4096);
        kfree(raw);
        return out;
    }
    /* "C:\Users" on this volume: as many ".." as the link is deep, then
     * the path, so it works wherever the volume is mounted. */
    size_t j = 0;
    uint64_t p = dir;
    for (int depth = 0; p != NTFS_ROOT && depth < 64; depth++) {
        if (j + 3 >= 4096) break;
        memcpy(out + j, "../", 3);
        j += 3;
        if (parent_of(fs, p, &p)) break;
    }
    strlcpy(out + j, path, 4096 - j);
    if (!out[0]) strlcpy(out, ".", 4096);
    size_t n = strlen(out);
    if (n > 1 && out[n - 1] == '/') out[n - 1] = 0;
    kfree(raw);
    return out;
no:
    kfree(out);
    return NULL;
}

static bool check_root(struct ntfs_fs *fs, struct ntfs_ii *ii)
{
    const uint8_t *v = ii->iroot;
    if (ii->iroot_len < 32 || nt32(v) != AT_FILE_NAME) goto bad;
    ii->iblock = nt32(v + 8);
    if (ii->iblock < 512 || ii->iblock > 65536 || (ii->iblock & (ii->iblock - 1))) goto bad;
    ii->ivcn = ii->iblock >= fs->cs ? fs->cs : 512;
    uint32_t eoff = nt32(v + 16), total = nt32(v + 20);
    if (eoff < 16 || eoff > total || 16 + total > ii->iroot_len) goto bad;
    if ((v[28] & 1) && !ii->ialloc.present) goto bad;
    return true;
bad:
    ntfs_error(fs, "directory %lu: bad index root", (unsigned long)ii->recno);
    return false;
}

struct inode *ntfs_iget(struct ntfs_fs *fs, uint64_t ref, uint64_t parent, int *err)
{
    uint64_t recno = ref & REF_MASK;
    uint16_t want_seq = (uint16_t)(ref >> 48);
    struct inode *ino = find(fs, recno);
    if (ino) return ino;
    struct ntfs_ii *ii = kzalloc(sizeof *ii);
    uint8_t *hdr = kmalloc(fs->rec_size);
    struct gather g = { 0 };
    if (!ii || !hdr) { *err = -ENOMEM; goto fail; }
    ii->fs = fs;
    ii->recno = recno;
    g.ii = ii;
    g.recno = recno;
    int r = ntfs_each_attr(fs, recno, gather_attr, &g, hdr);
    if (r) { *err = r; goto fail; }
    ii->seq = nt16(hdr + 16);
    if (want_seq && ii->seq && want_seq != ii->seq) {
        ntfs_error(fs, "a directory entry for record %lu is stale (sequence %u, the record has %u)",
                   (unsigned long)recno, want_seq, ii->seq);
        *err = -EIO;
        goto fail;
    }
    ii->parent = recno == NTFS_ROOT ? NTFS_ROOT : g.have_parent ? g.parent : parent;
    if (g.bitmap.present) {
        if (g.bitmap.size > 1024 * 1024) { *err = -EIO; goto fail; }
        ii->ibitmap_len = (uint32_t)g.bitmap.size;
        ii->ibitmap = kmalloc(ii->ibitmap_len ? ii->ibitmap_len : 1);
        if (!ii->ibitmap) { *err = -ENOMEM; goto fail; }
        if ((r = ntfs_stream_read(fs, &g.bitmap, 0, ii->ibitmap, ii->ibitmap_len))) {
            *err = r;
            goto fail;
        }
    }
    uint32_t mode;
    if (g.reparse.present && (ii->fa & FA_REPARSE || g.reparse.size)) {
        uint8_t *rp = NULL;
        uint32_t rlen = (uint32_t)MIN(g.reparse.size, 16384ull);
        rp = kmalloc(rlen ? rlen : 1);
        if (rp && ntfs_stream_read(fs, &g.reparse, 0, rp, rlen) == 0)
            ii->link = link_target(fs, rp, rlen, ii->parent);
        kfree(rp);
    }
    if (ii->link) mode = S_IFLNK | 0777;
    else if ((nt16(hdr + 22) & MFT_IS_DIR) && ii->iroot) {
        if (!check_root(fs, ii)) { *err = -EIO; goto fail; }
        mode = S_IFDIR | 0755;
    } else mode = S_IFREG | ((ii->fa & FA_READONLY) ? 0555 : 0755);

    ino = inode_new(fs->sb, mode);
    if (!ino) { *err = -ENOMEM; goto fail; }
    ino->ino = recno;
    ino->priv = ii;
    ii->vfs = ino;
    uint32_t ns;
    ino->mtime = ntfs_time(g.mtime, &ns);
    ino->mtime_ns = ns;
    ino->atime = ntfs_time(g.atime, &ns);
    ino->atime_ns = ns;
    ino->ctime = ntfs_time(g.ctime, &ns);
    ino->ctime_ns = ns;
    ino->uid = ino->gid = 0;
    if (S_ISDIR(mode)) {
        ino->nlink = 1;         /* as Linux's NTFS drivers: find(1) mustn't count on 2 + subdirectories */
        ino->size = ii->ialloc.present ? ii->ialloc.size : ii->iroot_len;
        ino->blocks = ii->ialloc.present ? ii->ialloc.alloc / 512 : 0;
        ino->iops = &ntfs_dir_iops;
        ino->fops = &ntfs_dir_fops;
    } else if (S_ISLNK(mode)) {
        ino->nlink = g.names ? g.names : 1;
        ino->size = strlen(ii->link);
        ino->blocks = 0;
        ino->iops = &ntfs_link_iops;
    } else {
        ino->nlink = g.names ? g.names : 1;
        ino->size = ii->data.present ? ii->data.size : 0;
        if (!ii->data.present || ii->data.resident) ino->blocks = 0;
        else if (ii->data.flags & (ATTR_COMPRESSED | ATTR_SPARSE)) ino->blocks = ii->data.comp / 512;
        else ino->blocks = ii->data.alloc / 512;
        ino->iops = &ntfs_file_iops;
        ino->fops = &ntfs_file_fops;
    }
    deck_node_init(&ii->hash);
    deck_push_back(bucket(fs, recno), &ii->hash);
    ntfs_stream_free(&g.bitmap);
    ntfs_stream_free(&g.reparse);
    kfree(hdr);
    return ino;

fail:
    if (ii) {
        ntfs_stream_free(&ii->data);
        ntfs_stream_free(&ii->ialloc);
        kfree(ii->iroot);
        kfree(ii->ibitmap);
        kfree(ii->link);
        kfree(ii);
    }
    ntfs_stream_free(&g.bitmap);
    ntfs_stream_free(&g.reparse);
    kfree(hdr);
    return NULL;
}

/* ---- directories ---- */

static struct inode *n_lookup(struct inode *dir, const char *name, int *err)
{
    struct ntfs_fs *fs = NFS(dir);
    struct ntfs_ii *di = NII(dir);
    uint16_t *want = kmalloc(sizeof(uint16_t) * NTFS_NAME_MAX);
    uint8_t *blk = kmalloc(di->iblock);
    struct inode *ino = NULL;
    *err = -ENOENT;
    if (!want || !blk) { *err = -ENOMEM; goto out; }
    int wlen;
    if ((*err = name_utf16(name, want, &wlen))) goto out;
    *err = -ENOENT;
    mutex_lock(&fs->lock);
    struct ie_pos p;
    root_pos(di, &p);
    uint64_t found = 0;
    int depth = 0;
    for (;;) {
        struct ie e;
        uint64_t next = ~0ull;
        bool done = false;
        while (!done) {
            int r = ie_next(fs, &p, &e);
            if (r) { *err = r; goto unlock; }
            if (e.flags & IE_LAST) {
                if (e.flags & IE_SUBNODE && !found) next = e.subnode;
                done = true;
                break;
            }
            bool exact;
            int c = collate(fs, want, wlen, e.name, e.nlen, &exact);
            if (c == 0) {
                if (exact) { found = e.ref; goto have; }
                if (!found) found = e.ref;
                continue;
            }
            if (c < 0) {
                if (e.flags & IE_SUBNODE && !found) next = e.subnode;
                done = true;
            }
        }
        if (found || next == ~0ull) break;
        if (++depth > NTFS_MAX_DEPTH) {
            ntfs_error(fs, "directory %lu: its index is deeper than %d levels (a loop?)",
                       (unsigned long)di->recno, NTFS_MAX_DEPTH);
            *err = -EIO;
            goto unlock;
        }
        int r = read_block(fs, di, next, blk, &p);
        if (r) { *err = r; goto unlock; }
    }
have:
    if (found && (found & REF_MASK) != di->recno) {
        *err = 0;
        ino = ntfs_iget(fs, found, di->recno, err);
    }
unlock:
    mutex_unlock(&fs->lock);
out:
    kfree(want);
    kfree(blk);
    return ino;
}

static uint8_t entry_dtype(const struct ie *e)
{
    uint32_t fa = nt32(e->key + 56);
    if (fa & FA_REPARSE) {
        uint32_t tag = nt32(e->key + 60);
        if (tag == TAG_SYMLINK || tag == TAG_MOUNT_POINT || tag == TAG_LX_SYMLINK) return DT_LNK;
    }
    return fa & FA_DIR_INDEX ? DT_DIR : DT_REG;
}

/* f->pos: 0 ".", 1 "..", then 2 + (block << 20 | entry), block 0 being
 * the index root and block k + 1 the k-th INDX block. */
static int64_t n_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct inode *dir = f->inode;
    struct ntfs_fs *fs = NFS(dir);
    struct ntfs_ii *di = NII(dir);
    uint8_t *out = kbuf;
    uint64_t used = 0;
    uint8_t *blk = kmalloc(di->iblock);
    char *name = kmalloc(NAME_MAX * 4 + 1);
    if (!blk || !name) { kfree(blk); kfree(name); return -ENOMEM; }
    mutex_lock(&fs->lock);
    if (f->pos == 0) {
        size_t n = dirent_emit(out, len, di->recno, 1, DT_DIR, ".");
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
    uint64_t nblocks = di->ialloc.present ? di->ialloc.size / di->iblock : 0;
    for (;;) {
        uint64_t b = (uint64_t)(f->pos - 2) >> 20;
        uint32_t skip = (uint32_t)((f->pos - 2) & 0xFFFFF);
        if (b > nblocks) break;
        struct ie_pos p;
        if (b == 0) root_pos(di, &p);
        else {
            uint64_t k = b - 1;
            if (di->ibitmap && (k / 8 >= di->ibitmap_len || !(di->ibitmap[k / 8] >> (k % 8) & 1))) {
                f->pos = 2 + ((b + 1) << 20);
                continue;
            }
            int r = read_block(fs, di, k * di->iblock / di->ivcn, blk, &p);
            if (r) {
                if (!used) used = (uint64_t)(int64_t)r;
                break;
            }
        }
        uint32_t i = 0;
        bool full = false;
        for (;; i++) {
            struct ie e;
            int r = ie_next(fs, &p, &e);
            if (r) {
                if (!used) used = (uint64_t)(int64_t)r;
                goto done;
            }
            if (e.flags & IE_LAST) break;
            if (i < skip) continue;
            uint64_t rn = e.ref & REF_MASK;
            bool hide = e.ns == NS_DOS || rn == di->recno ||
                        (di->recno == NTFS_ROOT && rn < NTFS_FIRST_USER);
            if (!hide && ntfs_name_utf8(e.name, e.nlen, name, NAME_MAX + 1) == 0) {
                size_t n = dirent_emit(out + used, len - used, rn, 2 + (b << 20 | (i + 1)),
                                       entry_dtype(&e), name);
                if (!n) { full = true; break; }
                used += n;
            }
            f->pos = 2 + (b << 20 | (i + 1));
        }
        if (full) break;
        f->pos = 2 + ((b + 1) << 20);
    }
done:
    mutex_unlock(&fs->lock);
    kfree(blk);
    kfree(name);
    return (int64_t)used;
}

/* ---- file data ---- */

/* Compression unit u of ii's data into ii->cbuf. */
static int load_unit(struct ntfs_fs *fs, struct ntfs_ii *ii, uint64_t u)
{
    uint32_t k = 1u << ii->data.cu;
    uint32_t ub = k * fs->cs;
    if (ii->cvalid && ii->cunit == u) return 0;
    if (!ii->cbuf && !(ii->cbuf = kmalloc(ub))) return -ENOMEM;
    uint8_t *comp = kmalloc(ub);
    if (!comp) return -ENOMEM;
    uint32_t have = 0;
    bool hole = false;
    int r = 0;
    for (uint32_t c = 0; c < k; c++) {
        int64_t lcn = ntfs_vcn_to_lcn(&ii->data, u * k + c);
        if (lcn == -2) lcn = -1;        /* past the runs: the last unit's tail */
        if (lcn < 0) { hole = true; continue; }
        if ((r = ntfs_read_bytes(fs, (uint64_t)lcn * fs->cs, comp + have, fs->cs))) goto out;
        have += fs->cs;
    }
    if (!have) memset(ii->cbuf, 0, ub);
    else if (!hole) memcpy(ii->cbuf, comp, ub);
    else if (ntfs_lznt1(comp, have, ii->cbuf, ub)) {
        ntfs_error(fs, "record %lu: compressed data can't be decompressed (unit %lu)",
                   (unsigned long)ii->recno, (unsigned long)u);
        r = -EIO;
        goto out;
    }
    ii->cunit = u;
    ii->cvalid = true;
out:
    kfree(comp);
    return r;
}

static int64_t n_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct ntfs_fs *fs = NFS(ino);
    struct ntfs_ii *ii = NII(ino);
    struct ntfs_stream *s = &ii->data;
    if (!s->present || *pos >= ino->size) return 0;
    if (s->flags & ATTR_ENCRYPTED) {
        if (!fs->warned_efs) {
            printk("ntfs: %s: files encrypted with EFS can't be read without the owner's "
                   "Windows key\n", fs->bd->name);
            fs->warned_efs = true;
        }
        return -EACCES;
    }
    bool compressed = !s->resident && (s->flags & ATTR_COMPRESSED);
    if (compressed && (s->cu > 8 || ((uint64_t)fs->cs << s->cu) > 256 * 1024 || !s->cu)) {
        ntfs_error(fs, "record %lu: compression unit of %u clusters isn't supported",
                   (unsigned long)ii->recno, 1u << s->cu);
        return -EIO;
    }
    uint8_t *kb = kmalloc(BC_SIZE);
    if (!kb) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len && *pos < ino->size) {
        uint64_t n = MIN(MIN((uint64_t)BC_SIZE, len - done), ino->size - *pos);
        mutex_lock(&fs->lock);
        int r = 0;
        if (compressed) {
            uint64_t ub = (uint64_t)fs->cs << s->cu;
            uint64_t u = *pos / ub, in = *pos % ub;
            n = MIN(n, ub - in);
            if (*pos >= s->init) memset(kb, 0, n);
            else if (!(r = load_unit(fs, ii, u))) {
                memcpy(kb, ii->cbuf + in, n);
                if (*pos + n > s->init) memset(kb + (s->init - *pos), 0, *pos + n - s->init);
            }
        } else {
            r = ntfs_stream_read(fs, s, *pos, kb, (uint32_t)n);
        }
        mutex_unlock(&fs->lock);
        if (r) { err = r; break; }
        if ((r = vfs_copy_out((uint8_t *)buf + done, kb, n, user))) { err = r; break; }
        done += n;
        *pos += n;
    }
    kfree(kb);
    return done ? (int64_t)done : err;
}

static int64_t n_readlink(struct inode *ino, char *buf, uint64_t len)
{
    struct ntfs_ii *ii = NII(ino);
    if (!ii->link) return -EIO;
    uint64_t n = MIN(len, strlen(ii->link));
    memcpy(buf, ii->link, n);
    return (int64_t)n;
}

const struct inode_ops ntfs_dir_iops = { .lookup = n_lookup };
const struct inode_ops ntfs_file_iops = { 0 };
const struct inode_ops ntfs_link_iops = { .readlink = n_readlink };
const struct file_ops ntfs_dir_fops = { .getdents = n_getdents };
const struct file_ops ntfs_file_fops = { .read = n_read };
