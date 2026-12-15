/*
 * inode.c: DittoFS inodes, block maps, truncation and the orphan list.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <lib/crc32c.h>
#include <lib/string.h>

#define PER DFS_PTRS_PER_BLOCK

/* ---- the cache of inodes by number ---- */

void dfs_ihash_add(struct dfs_fs *fs, struct inode *ino)
{
    deck_push_back(&fs->ihash[ino->ino % DFS_IHASH], &II(ino)->hash);
}

void dfs_ihash_remove(struct dfs_fs *fs, struct inode *ino)
{
    struct dfs_ii *ii = II(ino);
    if (deck_node_linked(&ii->hash)) deck_remove(&fs->ihash[ino->ino % DFS_IHASH], &ii->hash);
}

static struct inode *ihash_find(struct dfs_fs *fs, uint32_t n)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &fs->ihash[n % DFS_IHASH]) {
        struct dfs_ii *ii = deck_entry(pos, struct dfs_ii, hash);
        if (ii->vfs->ino == n) return ii->vfs;
    }
    return NULL;
}

/* ---- reading and writing inodes ---- */

static uint32_t inode_crc(uint32_t n, const struct dfs_inode *di)
{
    uint32_t c = crc32c(0, &n, sizeof n);
    return crc32c(c, di, offsetof(struct dfs_inode, crc));
}

static int itable_slot(struct dfs_fs *fs, uint32_t n, struct buf **bp, struct dfs_inode **dip)
{
    if (n < 1 || n > fs->ds.inode_count) return -EINVAL;
    struct buf *b = bread(fs->bd, fs->ds.itable_start + (n - 1) / DFS_INODES_PER_BLOCK);
    if (IS_ERR(b)) return -EIO;
    *bp = b;
    *dip = (struct dfs_inode *)(b->data + ((n - 1) % DFS_INODES_PER_BLOCK) * DFS_INODE_SIZE);
    return 0;
}

static bool fast_symlink(struct inode *ino)
{
    return S_ISLNK(ino->mode) && ino->blocks == 0;
}

void dfs_set_ops(struct inode *ino)
{
    if (S_ISDIR(ino->mode)) {
        ino->iops = &dfs_dir_iops;
        ino->fops = &dfs_dir_fops;
    } else if (S_ISREG(ino->mode)) {
        ino->iops = &dfs_file_iops;
        ino->fops = &dfs_file_fops;
    } else if (S_ISLNK(ino->mode)) {
        ino->iops = &dfs_link_iops;
        ino->fops = NULL;
    } else {
        ino->iops = &dfs_special_iops;
        ino->fops = NULL;
    }
}

static struct inode *make_vfs_inode(struct dfs_fs *fs, uint32_t n, const struct dfs_inode *di, int *err)
{
    struct dfs_ii *ii = kzalloc(sizeof *ii);
    struct inode *ino = ii ? inode_new(fs->sb, di->mode) : NULL;
    if (!ino) {
        kfree(ii);
        *err = -ENOMEM;
        return NULL;
    }
    ino->ino = n;
    ino->nlink = di->nlink;
    ino->uid = di->uid;
    ino->gid = di->gid;
    ino->size = di->size;
    ino->blocks = di->blocks;
    ino->rdev = di->rdev;
    ino->atime = di->atime;
    ino->mtime = di->mtime;
    ino->ctime = di->ctime;
    ino->atime_ns = di->atime_ns;
    ino->mtime_ns = di->mtime_ns;
    ino->ctime_ns = di->ctime_ns;
    ii->btime_ns = di->btime_ns;
    ii->fs = fs;
    ii->vfs = ino;
    memcpy(ii->block, di->block, sizeof ii->block);
    ii->flags = di->flags;
    ii->generation = di->generation;
    ii->orphan_next = di->orphan_next;
    ii->btime = di->btime;
    deck_node_init(&ii->hash);
    ino->priv = ii;
    dfs_set_ops(ino);
    dfs_ihash_add(fs, ino);
    return ino;
}

struct inode *dfs_iget(struct dfs_fs *fs, uint32_t n, int *err)
{
    struct inode *ino = ihash_find(fs, n);
    if (ino) return inode_get(ino);
    struct buf *b;
    struct dfs_inode *slot, di;
    if (n < DFS_ROOT_INO || itable_slot(fs, n, &b, &slot)) {
        dfs_error(fs, "a directory names a bad inode number", n);
        *err = -EIO;
        return NULL;
    }
    di = *slot;
    brelse(b);
    if (di.crc != inode_crc(n, &di)) {
        dfs_error(fs, "inode checksum mismatch", n);
        *err = -EIO;
        return NULL;
    }
    if (di.mode == 0) {
        dfs_error(fs, "a directory names a free inode", n);
        *err = -EIO;
        return NULL;
    }
    return make_vfs_inode(fs, n, &di, err);
}

static void fill_dinode(struct inode *ino, struct dfs_inode *di)
{
    struct dfs_ii *ii = II(ino);
    memset(di, 0, sizeof *di);
    di->mode = ino->mode;
    di->nlink = ino->nlink;
    di->uid = ino->uid;
    di->gid = ino->gid;
    di->size = ino->size;
    di->blocks = ino->blocks;
    di->atime = ino->atime;
    di->mtime = ino->mtime;
    di->ctime = ino->ctime;
    di->btime = ii->btime;
    di->atime_ns = ino->atime_ns;
    di->mtime_ns = ino->mtime_ns;
    di->ctime_ns = ino->ctime_ns;
    di->btime_ns = ii->btime_ns;
    di->flags = ii->flags;
    di->generation = ii->generation;
    di->rdev = ino->rdev;
    memcpy(di->block, ii->block, sizeof di->block);
    di->orphan_next = ii->orphan_next;
}

int dfs_write_inode(struct dfs_fs *fs, struct inode *ino)
{
    struct buf *b;
    struct dfs_inode *slot;
    if (itable_slot(fs, (uint32_t)ino->ino, &b, &slot)) return -EIO;
    fill_dinode(ino, slot);
    slot->crc = inode_crc((uint32_t)ino->ino, slot);
    dfs_meta(fs, b);
    brelse(b);
    return 0;
}

/* A free inode on disk: mode 0, keeping the generation for the next user. */
static int clear_dinode(struct dfs_fs *fs, uint32_t n, uint32_t generation)
{
    struct buf *b;
    struct dfs_inode *slot;
    if (itable_slot(fs, n, &b, &slot)) return -EIO;
    memset(slot, 0, sizeof *slot);
    slot->generation = generation;
    slot->crc = inode_crc(n, slot);
    dfs_meta(fs, b);
    brelse(b);
    return 0;
}

struct inode *dfs_new_inode(struct dfs_fs *fs, struct inode *dir, uint32_t mode, int *err)
{
    uint32_t n;
    int r = dfs_alloc_inode(fs, S_ISDIR(mode), &n);
    if (r) { *err = r; return NULL; }
    struct buf *b;
    struct dfs_inode *slot;
    if (itable_slot(fs, n, &b, &slot)) { dfs_free_inode(fs, n); *err = -EIO; return NULL; }
    struct dfs_inode di;
    memset(&di, 0, sizeof di);
    di.generation = slot->generation + 1;
    brelse(b);

    struct cred *c = &current->group->cred;
    uint32_t ns;
    int64_t now = dfs_now_ns(&ns);
    di.mode = mode;
    di.nlink = 1;
    di.uid = c->fsuid;
    di.gid = c->fsgid;
    if (dir && (dir->mode & S_ISGID)) {
        di.gid = dir->gid;
        if (S_ISDIR(mode)) di.mode |= S_ISGID;
    }
    di.atime = di.mtime = di.ctime = di.btime = now;
    di.atime_ns = di.mtime_ns = di.ctime_ns = di.btime_ns = ns;
    struct inode *ino = make_vfs_inode(fs, n, &di, err);
    if (!ino) { dfs_free_inode(fs, n); return NULL; }
    dfs_write_inode(fs, ino);
    return ino;
}

/* ---- block maps ---- */

static bool bad_block(struct dfs_fs *fs, uint32_t blk)
{
    if (blk >= fs->ds.data_start && blk < fs->ds.block_count) return false;
    dfs_error(fs, "a block pointer is out of range", blk);
    return true;
}

static int new_block(struct dfs_fs *fs, struct dfs_ii *ii, uint64_t *out)
{
    uint64_t goal = 0;
    /* Near the file's other blocks: after its first direct block's run. */
    for (int i = DFS_NDIRECT - 1; i >= 0 && !goal; i--)
        if (ii->block[i]) goal = (uint64_t)ii->block[i] + 1;
    if (!goal) goal = fs->bhint;
    return dfs_alloc_block(fs, goal, out);
}

int dfs_bmap(struct dfs_fs *fs, struct inode *ino, uint64_t idx, bool alloc,
             uint64_t *out, bool *fresh)
{
    struct dfs_ii *ii = II(ino);
    if (fresh) *fresh = false;
    *out = 0;
    if (fast_symlink(ino)) return -EINVAL;
    int level, root;
    if (idx < DFS_NDIRECT) {
        level = 0;
        root = (int)idx;
    } else if ((idx -= DFS_NDIRECT) < PER) {
        level = 1;
        root = DFS_IND;
    } else if ((idx -= PER) < (uint64_t)PER * PER) {
        level = 2;
        root = DFS_DIND;
    } else if ((idx -= (uint64_t)PER * PER) < (uint64_t)PER * PER * PER) {
        level = 3;
        root = DFS_TIND;
    } else {
        return -EFBIG;
    }
    uint32_t *slot = &ii->block[root];
    struct buf *holder = NULL;
    bool inode_changed = false;
    int r = 0;
    for (int l = level; ; l--) {
        if (*slot == 0) {
            if (!alloc) goto out;
            uint64_t nb;
            if ((r = new_block(fs, ii, &nb))) goto out;
            if (l > 0) {
                struct buf *z = bget(fs->bd, nb);
                if (IS_ERR(z)) { dfs_free_block(fs, nb); r = -ENOMEM; goto out; }
                memset(z->data, 0, DFS_BLOCK_SIZE);
                dfs_meta(fs, z);
                brelse(z);
            } else if (fresh) {
                *fresh = true;
            }
            *slot = (uint32_t)nb;
            ino->blocks += DFS_BLOCK_SIZE / 512;
            inode_changed = true;
            if (holder) dfs_meta(fs, holder);
        } else if (bad_block(fs, *slot)) {
            r = -EIO;
            goto out;
        }
        if (l == 0) {
            *out = *slot;
            break;
        }
        struct buf *b = bread(fs->bd, *slot);
        if (IS_ERR(b)) { r = -EIO; goto out; }
        if (holder) brelse(holder);
        holder = b;
        uint64_t shift = 10ull * (uint64_t)(l - 1);
        slot = &((uint32_t *)b->data)[(idx >> shift) & (PER - 1)];
    }
out:
    if (holder) brelse(holder);
    if (inode_changed) dfs_write_inode(fs, ino);
    return r;
}

/* ---- freeing blocks ---- */

static bool budget_left(struct dfs_fs *fs)
{
    return fs->tx_nmeta + 8 <= fs->jcap;
}

static uint64_t span_of(int level)
{
    uint64_t s = 1;
    while (level-- > 0) s *= PER;
    return s;
}

static int free_tree(struct dfs_fs *fs, struct inode *ino, uint32_t *slot, int level,
                     uint64_t base, uint64_t first, struct buf *holder, bool *stop)
{
    if (*slot == 0) return 0;
    uint64_t span = span_of(level);
    if (base + span <= first) return 0;
    if (bad_block(fs, *slot)) return -EIO;
    int r = 0;
    if (level > 0) {
        struct buf *b = bread(fs->bd, *slot);
        if (IS_ERR(b)) return -EIO;
        uint32_t *p = (uint32_t *)b->data;
        uint64_t child = span / PER;
        for (int i = PER - 1; i >= 0; i--) {
            uint64_t cb = base + (uint64_t)i * child;
            if (cb + child <= first) break;
            if ((r = free_tree(fs, ino, &p[i], level - 1, cb, first, b, stop)) || *stop) break;
        }
        brelse(b);
        if (r || *stop || base < first) return r;
    }
    /* A data block past `first`, or an indirect block now empty. */
    if (!budget_left(fs)) {
        *stop = true;
        return 0;
    }
    if ((r = dfs_free_block(fs, *slot))) return r;
    *slot = 0;
    ino->blocks -= DFS_BLOCK_SIZE / 512;
    if (holder) dfs_meta(fs, holder);
    return 0;
}

int dfs_free_tail(struct dfs_fs *fs, struct inode *ino, uint64_t first, bool *more)
{
    struct dfs_ii *ii = II(ino);
    *more = false;
    if (fast_symlink(ino)) return 0;
    bool stop = false;
    int r = 0;
    const uint64_t base1 = DFS_NDIRECT, base2 = base1 + PER, base3 = base2 + (uint64_t)PER * PER;
    if (!r && !stop) r = free_tree(fs, ino, &ii->block[DFS_TIND], 3, base3, first, NULL, &stop);
    if (!r && !stop) r = free_tree(fs, ino, &ii->block[DFS_DIND], 2, base2, first, NULL, &stop);
    if (!r && !stop) r = free_tree(fs, ino, &ii->block[DFS_IND], 1, base1, first, NULL, &stop);
    for (int i = DFS_NDIRECT - 1; i >= 0 && !r && !stop; i--)
        r = free_tree(fs, ino, &ii->block[i], 0, (uint64_t)i, first, NULL, &stop);
    dfs_write_inode(fs, ino);
    *more = stop;
    return r;
}

/* Free everything from block `first` on, committing as the journal fills. */
static int free_all_from(struct dfs_fs *fs, struct inode *ino, uint64_t first)
{
    for (;;) {
        bool more;
        int r = dfs_free_tail(fs, ino, first, &more);
        if (r || !more) return r;
        if ((r = dfs_commit(fs))) return r;
    }
}

int dfs_truncate_locked(struct dfs_fs *fs, struct inode *ino, uint64_t size)
{
    int r = dfs_tx_begin(fs, 16);
    if (r) return r;
    if (size >= ino->size) {
        ino->size = size;
        return dfs_write_inode(fs, ino);
    }
    /* Zero the rest of the last block kept, so growing the file again
     * shows zeros rather than old bytes. */
    if (size % DFS_BLOCK_SIZE) {
        uint64_t blk;
        if (!dfs_bmap(fs, ino, size / DFS_BLOCK_SIZE, false, &blk, NULL) && blk) {
            struct buf *b = bread(fs->bd, blk);
            if (!IS_ERR(b)) {
                uint64_t off = size % DFS_BLOCK_SIZE;
                memset(b->data + off, 0, DFS_BLOCK_SIZE - off);
                dfs_data(fs, b);
                brelse(b);
            }
        }
    }
    bool was_orphan = II(ino)->flags & DFS_IF_ORPHAN;
    ino->size = size;
    if ((r = dfs_orphan_add(fs, ino))) return r;
    r = free_all_from(fs, ino, DIV_ROUND_UP(size, DFS_BLOCK_SIZE));
    if (!r && !was_orphan) r = dfs_orphan_remove(fs, ino);
    return r;
}

/* ---- the orphan list ---- */

int dfs_orphan_add(struct dfs_fs *fs, struct inode *ino)
{
    struct dfs_ii *ii = II(ino);
    if (ii->flags & DFS_IF_ORPHAN) return dfs_write_inode(fs, ino);
    ii->orphan_next = fs->ds.orphan_head;
    ii->flags |= DFS_IF_ORPHAN;
    fs->ds.orphan_head = (uint32_t)ino->ino;
    dfs_sb_dirty(fs);
    return dfs_write_inode(fs, ino);
}

static int get_orphan_next(struct dfs_fs *fs, uint32_t n, uint32_t *next)
{
    struct inode *c = ihash_find(fs, n);
    if (c) { *next = II(c)->orphan_next; return 0; }
    struct buf *b;
    struct dfs_inode *slot;
    if (itable_slot(fs, n, &b, &slot)) return -EIO;
    *next = slot->orphan_next;
    brelse(b);
    return 0;
}

static int set_orphan_next(struct dfs_fs *fs, uint32_t n, uint32_t next)
{
    struct inode *c = ihash_find(fs, n);
    if (c) {
        II(c)->orphan_next = next;
        return dfs_write_inode(fs, c);
    }
    struct buf *b;
    struct dfs_inode *slot;
    if (itable_slot(fs, n, &b, &slot)) return -EIO;
    slot->orphan_next = next;
    slot->crc = inode_crc(n, slot);
    dfs_meta(fs, b);
    brelse(b);
    return 0;
}

int dfs_orphan_remove(struct dfs_fs *fs, struct inode *ino)
{
    struct dfs_ii *ii = II(ino);
    if (!(ii->flags & DFS_IF_ORPHAN)) return 0;
    uint32_t me = (uint32_t)ino->ino;
    int r = 0;
    if (fs->ds.orphan_head == me) {
        fs->ds.orphan_head = ii->orphan_next;
        dfs_sb_dirty(fs);
    } else {
        uint32_t prev = fs->ds.orphan_head;
        for (uint32_t steps = 0; prev && steps < fs->ds.inode_count; steps++) {
            uint32_t next;
            if ((r = get_orphan_next(fs, prev, &next))) break;
            if (next == me) {
                r = set_orphan_next(fs, prev, ii->orphan_next);
                break;
            }
            prev = next;
        }
    }
    ii->flags &= ~DFS_IF_ORPHAN;
    ii->orphan_next = 0;
    int w = dfs_write_inode(fs, ino);
    return r ? r : w;
}

/* At mount: finish what crashes interrupted. */
int dfs_orphans_process(struct dfs_fs *fs)
{
    uint32_t guard = 0;
    while (fs->ds.orphan_head && guard++ <= fs->ds.inode_count) {
        uint32_t n = fs->ds.orphan_head;
        int err = 0;
        struct inode *ino = dfs_iget(fs, n, &err);
        if (!ino) {
            printk("dittofs: %s: orphan list is damaged at inode %u; run fsck.dittofs\n",
                   fs->bd->name, n);
            fs->ds.orphan_head = 0;
            dfs_sb_dirty(fs);
            break;
        }
        int r = dfs_tx_begin(fs, 16);
        if (!r) {
            if (ino->nlink == 0) {
                /* Deleted while open: the last reference frees it (dfs_evict). */
            } else {
                r = free_all_from(fs, ino, DIV_ROUND_UP(ino->size, DFS_BLOCK_SIZE));
                if (!r) r = dfs_orphan_remove(fs, ino);
            }
        }
        fs->orphans_done++;
        inode_put(ino);
        if (r) return r;
        if (fs->ds.orphan_head == n) {
            /* Not removed (an error freeing it): stop rather than loop. */
            break;
        }
    }
    if (fs->orphans_done)
        printk("dittofs: %s: cleaned up %lu orphaned inode%s\n", fs->bd->name,
               (unsigned long)fs->orphans_done, fs->orphans_done == 1 ? "" : "s");
    return dfs_commit(fs);
}

/* ---- the last reference ---- */

void dfs_evict(struct inode *ino)
{
    struct dfs_fs *fs = FS(ino);
    struct dfs_ii *ii = II(ino);
    if (!ii) return;
    bool locked = dfs_lock_unless_held(fs);
    if (ino->nlink == 0 && !fs->readonly && dfs_tx_begin(fs, 16) == 0) {
        int r = 0;
        if (fast_symlink(ino)) memset(ii->block, 0, sizeof ii->block);
        else r = free_all_from(fs, ino, 0);
        if (!r) r = dfs_orphan_remove(fs, ino);
        if (!r) r = clear_dinode(fs, (uint32_t)ino->ino, ii->generation);
        if (!r) dfs_free_inode(fs, (uint32_t)ino->ino);
        /* On an error the inode stays on the orphan list for the next mount. */
    }
    dfs_ihash_remove(fs, ino);
    ino->priv = NULL;
    kfree(ii);
    if (locked) dfs_unlock(fs);
}
