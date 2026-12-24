/*
 * file.c: files on a FUSE file system: open and release, reading through
 * a page cache, writing, seeking, fsync.
 *
 * Reads go through a cache of whole pages kept per inode, filled by READs
 * of up to 128 KiB at a time (read ahead), so a program loading its
 * libraries a page at a time (page faults) costs one request per 32
 * pages, not one per page.  The cache is shared by all FUSE file systems,
 * holds at most an eighth of memory (16 MiB to 256 MiB), drops the least
 * recently used pages first, and forgets a file when its size or
 * modification time changes, when it is opened without FOPEN_KEEP_CACHE,
 * when it is written, and when the connection ends.  FOPEN_DIRECT_IO
 * files bypass it.  Writes go straight to the daemon.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fuse_i.h"

#include <kernel/errno.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <lib/string.h>

#define PG 4096u
#define CACHE_HASH 4096

struct cpage {
    struct deck_node lru, inode_node;
    struct cpage *hnext;
    struct fuse_inode *fi;
    uint64_t index;
    struct page *pg;
    uint32_t valid;                 /* bytes of the page that are the file's */
};

static spinlock_t cache_lock = SPINLOCK_INIT("fuse cache");
static struct cpage *chash[CACHE_HASH];
static struct deck lru = DECK_INIT(lru);
static uint64_t ncached, cache_limit;

static unsigned slot(const struct fuse_inode *fi, uint64_t index)
{
    uint64_t h = ((uint64_t)(uintptr_t)fi >> 6) ^ (index * 0x9E3779B97F4A7C15ULL);
    return (unsigned)((h >> 20) % CACHE_HASH);
}

static uint64_t limit(void)
{
    if (!cache_limit) {
        struct pmm_stats s;
        pmm_get_stats(&s);
        uint64_t l = s.total_pages / 8;
        if (l < 4096) l = 4096;
        if (l > 65536) l = 65536;
        cache_limit = l;
    }
    return cache_limit;
}

/* cache_lock held */
static void unhash(struct cpage *c)
{
    struct cpage **pp = &chash[slot(c->fi, c->index)];
    while (*pp && *pp != c) pp = &(*pp)->hnext;
    if (*pp) *pp = c->hnext;
    deck_remove(&lru, &c->lru);
    deck_remove(&c->fi->pages, &c->inode_node);
    c->fi->npages--;
    ncached--;
}

/* A referenced page of the cache, or NULL. */
static struct page *cache_get(struct fuse_inode *fi, uint64_t index, uint32_t *valid)
{
    spin_lock(&cache_lock);
    for (struct cpage *c = chash[slot(fi, index)]; c; c = c->hnext)
        if (c->fi == fi && c->index == index) {
            page_get(c->pg);
            *valid = c->valid;
            deck_remove(&lru, &c->lru);
            deck_push_back(&lru, &c->lru);
            spin_unlock(&cache_lock);
            return c->pg;
        }
    spin_unlock(&cache_lock);
    return NULL;
}

static void cache_put_pages(struct deck *gone)
{
    while (!deck_empty(gone)) {
        struct cpage *c = deck_entry(deck_front(gone), struct cpage, lru);
        deck_remove(gone, &c->lru);
        page_put(c->pg);
        kfree(c);
    }
}

/* Add a page (the cache takes over the reference to pg). */
static void cache_add(struct fuse_inode *fi, uint64_t index, struct page *pg, uint32_t valid)
{
    struct cpage *c = kzalloc(sizeof *c);
    if (!c) { page_put(pg); return; }
    c->fi = fi;
    c->index = index;
    c->pg = pg;
    c->valid = valid;
    deck_node_init(&c->lru);
    deck_node_init(&c->inode_node);
    struct deck gone = DECK_INIT(gone);
    uint64_t max = limit();
    spin_lock(&cache_lock);
    for (struct cpage *o = chash[slot(fi, index)]; o; o = o->hnext)
        if (o->fi == fi && o->index == index) {
            spin_unlock(&cache_lock);
            page_put(pg);
            kfree(c);
            return;
        }
    unsigned s = slot(fi, index);
    c->hnext = chash[s];
    chash[s] = c;
    deck_push_back(&lru, &c->lru);
    deck_push_back(&fi->pages, &c->inode_node);
    fi->npages++;
    ncached++;
    while (ncached > max) {
        struct cpage *old = deck_entry(deck_front(&lru), struct cpage, lru);
        unhash(old);
        deck_push_back(&gone, &old->lru);
    }
    spin_unlock(&cache_lock);
    cache_put_pages(&gone);
}

void fuse_cache_drop(struct fuse_inode *fi)
{
    if (!fi) return;
    struct deck gone = DECK_INIT(gone);
    spin_lock(&cache_lock);
    while (!deck_empty(&fi->pages)) {
        struct cpage *c = deck_entry(deck_front(&fi->pages), struct cpage, inode_node);
        unhash(c);
        deck_push_back(&gone, &c->lru);
    }
    spin_unlock(&cache_lock);
    cache_put_pages(&gone);
}

void fuse_cache_drop_conn(struct fuse_conn *fc)
{
    struct deck gone = DECK_INIT(gone);
    spin_lock(&cache_lock);
    struct deck_node *p, *t;
    deck_for_each(p, t, &lru) {
        struct cpage *c = deck_entry(p, struct cpage, lru);
        if (c->fi->fc != fc) continue;
        unhash(c);
        deck_push_back(&gone, &c->lru);
    }
    spin_unlock(&cache_lock);
    cache_put_pages(&gone);
}

/* ---- open and release ---- */

int fuse_open_common(struct inode *ino, struct file *f, bool dir)
{
    struct fuse_inode *fi = FI(ino);
    if (!fi) return -EIO;
    struct fuse_conn *fc = fi->fc;
    struct fuse_file *ff = kzalloc(sizeof *ff);
    if (!ff) return -ENOMEM;
    ff->dir = dir;
    ff->fc = fc;
    ff->nodeid = fi->nodeid;
    ff->flags = f->flags;
    /* the handle CREATE just opened for this open (fuse_create_open) */
    bool have = false;
    if (!dir) {
        spin_lock(&fc->lock);
        if (fi->stashed && current && fi->stash_tid == current->tid &&
            (fi->stash_flags & O_ACCMODE) == (f->flags & O_ACCMODE)) {
            fi->stashed = false;
            ff->fh = fi->stash_fh;
            ff->open_flags = fi->stash_open_flags;
            have = true;
        }
        bool stale = !have && fi->stashed && current && fi->stash_tid == current->tid;
        spin_unlock(&fc->lock);
        if (stale) fuse_drop_stash(fi);     /* its own, not taken (O_PATH): let it go */
    }
    if (have) {
        /* counted in open_files when it was made */
        f->priv = ff;
        return 0;
    }
    if (!(dir ? fc->no_opendir : fc->no_open)) {
        struct fuse_open_in in = { f->flags & ~(uint32_t)(O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC), 0 };
        struct fuse_open_out out = { 0 };
        int r = fuse_simple(fc, dir ? FUSE_OPENDIR : FUSE_OPEN, fi->nodeid, &in, sizeof in, &out, sizeof out);
        if (r == -ENOSYS) {
            /* FUSE_NO_OPEN_SUPPORT: no handles needed */
            if (dir) fc->no_opendir = true;
            else fc->no_open = true;
        } else if (r < 0) {
            kfree(ff);
            return r;
        } else if (r < (int)sizeof out) {
            kfree(ff);
            return -EIO;
        } else {
            ff->fh = out.fh;
            ff->open_flags = out.open_flags;
        }
    }
    if (!dir && !(ff->open_flags & FOPEN_KEEP_CACHE)) fuse_cache_drop(fi);
    spin_lock(&fc->lock);
    fc->open_files++;
    spin_unlock(&fc->lock);
    f->priv = ff;
    return 0;
}

int fuse_release_common(struct inode *ino, struct file *f)
{
    struct fuse_file *ff = f->priv;
    if (!ff) return 0;
    f->priv = NULL;
    struct fuse_conn *fc = ff->fc;
    bool handles = !(ff->dir ? fc->no_opendir : fc->no_open);
    struct fuse_req *rel = NULL;
    if (handles) {
        struct fuse_release_in in = { ff->fh, ff->flags, 0, 0 };
        rel = fuse_req_new(fc, ff->dir ? FUSE_RELEASEDIR : FUSE_RELEASE, ff->nodeid, &in, sizeof in, 0);
    }
    struct fuse_req *flush = NULL;
    if (!ff->dir && !fc->no_flush && (ff->flags & O_ACCMODE) != O_RDONLY && handles && rel) {
        /* close(): what was written is the daemon's to settle (no answer
         * awaited).  The RELEASE goes only once the FLUSH is answered, as
         * on Linux, where close() waits for it: a daemon serving requests
         * on several threads (libfuse) must never see the handle released
         * while it still flushes it. */
        struct fuse_flush_in fl = { ff->fh, 0, 0, 0 };
        flush = fuse_req_new(fc, FUSE_FLUSH, ff->nodeid, &fl, sizeof fl, 0);
        if (flush) flush->after = rel;
    }
    kfree(ff);
    (void)ino;
    if (flush) fuse_send_bg(flush);         /* then the RELEASE, whose answer calls fuse_file_gone() */
    else if (rel) fuse_send_bg(rel);
    else fuse_file_gone(fc);
    return 0;
}

static void release_handle(struct fuse_conn *fc, uint64_t nodeid, uint64_t fh, uint32_t flags)
{
    struct fuse_release_in in = { fh, flags, 0, 0 };
    struct fuse_req *rel = fuse_req_new(fc, FUSE_RELEASE, nodeid, &in, sizeof in, 0);
    if (rel) fuse_send_bg(rel);     /* its answer calls fuse_file_gone() */
    else fuse_file_gone(fc);
}

void fuse_stash_handle(struct fuse_inode *fi, uint64_t fh, uint32_t open_flags, uint32_t flags)
{
    struct fuse_conn *fc = fi->fc;
    spin_lock(&fc->lock);
    bool old = fi->stashed;
    uint64_t ofh = fi->stash_fh;
    uint32_t ofl = fi->stash_flags;
    fi->stashed = true;
    fi->stash_tid = current ? current->tid : 0;
    fi->stash_fh = fh;
    fi->stash_open_flags = open_flags;
    fi->stash_flags = flags;
    spin_unlock(&fc->lock);
    if (old) release_handle(fc, fi->nodeid, ofh, ofl);     /* one nobody took */
}

void fuse_drop_stash(struct fuse_inode *fi)
{
    struct fuse_conn *fc = fi->fc;
    spin_lock(&fc->lock);
    bool had = fi->stashed;
    uint64_t fh = fi->stash_fh;
    uint32_t fl = fi->stash_flags;
    fi->stashed = false;
    spin_unlock(&fc->lock);
    if (had) release_handle(fc, fi->nodeid, fh, fl);
}

static int file_open(struct inode *ino, struct file *f)
{
    return fuse_open_common(ino, f, false);
}

static int file_release(struct inode *ino, struct file *f)
{
    return fuse_release_common(ino, f);
}

/* ---- reading ---- */

/* READ size bytes at off into req->out; the bytes read or -errno. */
static int do_read(struct fuse_file *ff, uint64_t off, uint32_t size, struct fuse_req **out, bool killable)
{
    struct fuse_read_in in = { 0 };
    in.fh = ff->fh;
    in.offset = off;
    in.size = size;
    in.flags = ff->flags;
    struct fuse_req *req = fuse_req_new(ff->fc, FUSE_READ, ff->nodeid, &in, sizeof in, size);
    if (!req) return -ENOMEM;
    req->killable_only = killable;
    int r = fuse_send(req);
    if (r < 0) { fuse_req_put(req); return r; }
    *out = req;
    return r;
}

/* Fill the cache from page index on (read ahead up to max_read). */
static int fill(struct fuse_file *ff, struct fuse_inode *fi, uint64_t index, uint64_t size, bool killable)
{
    uint64_t start = index * PG;
    if (start >= size) return 0;
    uint64_t want = MIN((uint64_t)ff->fc->max_read, size - start);
    want = ALIGN_UP(want, PG);
    struct fuse_req *req = NULL;
    int r = do_read(ff, start, (uint32_t)want, &req, killable);
    if (r < 0) return r;
    for (uint32_t at = 0; at < (uint32_t)r; at += PG) {
        uint32_t n = MIN(PG, (uint32_t)r - at);
        struct page *pg = alloc_pages(0, 0);
        if (!pg) break;
        void *dst = page_address(pg);
        memcpy(dst, (uint8_t *)req->out + at, n);
        if (n < PG) memset((uint8_t *)dst + n, 0, PG - n);
        cache_add(fi, index + at / PG, pg, n);
    }
    fuse_req_put(req);
    return r;
}

static int64_t file_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct fuse_file *ff = f->priv;
    struct inode *ino = f->inode;
    struct fuse_inode *fi = FI(ino);
    if (!ff || !fi) return -EBADF;
    if (!len) return 0;
    struct fuse_conn *fc = ff->fc;
    bool killable = !user;      /* page faults and exec: only a fatal signal stops them */
    if (ff->open_flags & FOPEN_DIRECT_IO) {
        uint64_t done = 0;
        while (done < len) {
            uint32_t chunk = (uint32_t)MIN(len - done, (uint64_t)fc->max_read);
            struct fuse_req *req = NULL;
            int r = do_read(ff, *pos, chunk, &req, killable);
            if (r < 0) return done ? (int64_t)done : r;
            if ((uint32_t)r > chunk) r = (int)chunk;
            if (r && vfs_copy_out((uint8_t *)buf + done, req->out, (uint64_t)r, user)) {
                fuse_req_put(req);
                return done ? (int64_t)done : -EFAULT;
            }
            fuse_req_put(req);
            done += (uint64_t)r;
            *pos += (uint64_t)r;
            if ((uint32_t)r < chunk) break;
        }
        return (int64_t)done;
    }
    int r = fuse_refresh_attr(ino, false);
    if (r) return r;
    uint64_t size = ino->size;
    if (*pos >= size) return 0;
    if (len > size - *pos) len = size - *pos;
    fi->cache_mtime = ino->mtime;
    fi->cache_mtime_ns = ino->mtime_ns;
    fi->cache_size = size;
    uint64_t done = 0;
    while (done < len) {
        uint64_t index = *pos / PG;
        uint32_t off = (uint32_t)(*pos % PG), valid = 0;
        struct page *pg = cache_get(fi, index, &valid);
        if (!pg) {
            r = fill(ff, fi, index, size, killable);
            if (r < 0) return done ? (int64_t)done : r;
            pg = cache_get(fi, index, &valid);
            if (!pg) break;                         /* end of the file, as the daemon sees it */
        }
        if (off >= valid) { page_put(pg); break; }
        uint64_t n = MIN((uint64_t)(valid - off), len - done);
        int c = vfs_copy_out((uint8_t *)buf + done, (uint8_t *)page_address(pg) + off, n, user);
        page_put(pg);
        if (c) return done ? (int64_t)done : -EFAULT;
        done += n;
        *pos += n;
        if (valid < PG && off + n >= valid) break;  /* a short page: the end */
    }
    return (int64_t)done;
}

/* ---- writing ---- */

static int64_t file_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct fuse_file *ff = f->priv;
    struct inode *ino = f->inode;
    struct fuse_inode *fi = FI(ino);
    if (!ff || !fi) return -EBADF;
    struct fuse_conn *fc = ff->fc;
    if (f->flags & O_APPEND) {
        int r = fuse_refresh_attr(ino, true);
        if (r) return r;
        *pos = ino->size;
    }
    uint64_t done = 0;
    while (done < len) {
        uint32_t chunk = (uint32_t)MIN(len - done, (uint64_t)fc->max_write);
        struct fuse_write_in in = { 0 };
        in.fh = ff->fh;
        in.offset = *pos;
        in.size = chunk;
        in.flags = ff->flags;
        uint32_t hl = fc->minor >= 9 ? sizeof in : FUSE_COMPAT_WRITE_IN_SIZE;
        struct fuse_req *req = fuse_req_new2(fc, FUSE_WRITE, ff->nodeid, &in, hl, NULL, 0, NULL, 0,
                                             sizeof(struct fuse_write_out));
        if (!req) return done ? (int64_t)done : -ENOMEM;
        /* the data after the header */
        void *data = kmalloc(hl + chunk);
        if (!data) { fuse_req_put(req); return done ? (int64_t)done : -ENOMEM; }
        memcpy(data, req->in, hl);
        if (vfs_copy_in((uint8_t *)data + hl, (const uint8_t *)buf + done, chunk, user)) {
            kfree(data);
            fuse_req_put(req);
            return done ? (int64_t)done : -EFAULT;
        }
        kfree(req->in);
        req->in = data;
        req->in_len = hl + chunk;
        int r = fuse_send(req);
        uint32_t wrote = 0;
        if (r >= (int)sizeof(struct fuse_write_out)) wrote = ((struct fuse_write_out *)req->out)->size;
        fuse_req_put(req);
        fuse_cache_drop(fi);
        fi->attr_expire = 0;
        if (r < 0) return done ? (int64_t)done : r;
        if (wrote > chunk) wrote = chunk;
        done += wrote;
        *pos += wrote;
        if (*pos > ino->size) ino->size = *pos;
        if (wrote < chunk) break;
    }
    return (int64_t)done;
}

/* ---- the rest ---- */

static int64_t file_lseek(struct file *f, int64_t off, int whence)
{
    struct fuse_file *ff = f->priv;
    struct inode *ino = f->inode;
    if (!ff) return -EBADF;
    struct fuse_conn *fc = ff->fc;
    if (whence == SEEK_END || whence == 3 || whence == 4) {
        int r = fuse_refresh_attr(ino, true);
        if (r) return r;
    }
    int64_t np;
    if (whence == 3 || whence == 4) {              /* SEEK_DATA, SEEK_HOLE */
        np = -1;
        if (!fc->no_lseek) {
            struct fuse_lseek_in in = { ff->fh, (uint64_t)off, (uint32_t)whence, 0 };
            struct fuse_lseek_out out;
            int r = fuse_simple(fc, FUSE_LSEEK, ff->nodeid, &in, sizeof in, &out, sizeof out);
            if (r == -ENOSYS) fc->no_lseek = true;
            else if (r < 0) return r;
            else if (r >= (int)sizeof out) np = (int64_t)out.offset;
        }
        if (np < 0) {
            /* no holes known: all of it is data */
            if (off < 0 || (uint64_t)off >= ino->size) return -ENXIO;
            np = whence == 3 ? off : (int64_t)ino->size;
        }
    } else {
        int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)f->pos
                     : whence == SEEK_END ? (int64_t)ino->size : -1;
        if (base < 0 && whence != SEEK_CUR) return -EINVAL;
        np = base + off;
        if (np < 0) return -EINVAL;
    }
    mutex_lock(&f->pos_lock);
    f->pos = (uint64_t)np;
    mutex_unlock(&f->pos_lock);
    return np;
}

static int file_fsync(struct file *f)
{
    struct fuse_file *ff = f->priv;
    if (!ff || ff->fc->no_fsync) return 0;
    struct fuse_fsync_in in = { ff->fh, 0, 0 };
    int r = fuse_simple(ff->fc, FUSE_FSYNC, ff->nodeid, &in, sizeof in, NULL, 0);
    if (r == -ENOSYS) { ff->fc->no_fsync = true; r = 0; }
    return r < 0 ? r : 0;
}

const struct file_ops fuse_file_fops = {
    .open = file_open,
    .release = file_release,
    .read = file_read,
    .write = file_write,
    .lseek = file_lseek,
    .fsync = file_fsync,
};
