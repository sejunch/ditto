/*
 * inode.c: ext4 inodes and where their data lives.
 *
 * A file's blocks are found through its extent tree (ext4) or through
 * direct and indirect block pointers (ext2, ext3, and old files on
 * ext4).  Both kinds grow here when a file is written past its blocks,
 * and shrink when it is truncated.
 *
 * Extent tree nodes hold 12-byte entries whose first word is the first
 * file block they cover, in leaves (extents) as in index nodes, so one
 * set of node routines serves both.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ext4.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <lib/string.h>

/* ---- the cache of inodes by number ---- */

static void ihash_add(struct ext4_fs *fs, struct inode *ino)
{
    deck_push_back(&fs->ihash[ino->ino % EXT4_IHASH], &EII(ino)->hash);
}

static struct inode *ihash_find(struct ext4_fs *fs, uint32_t n)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &fs->ihash[n % EXT4_IHASH]) {
        struct ext4_ii *ii = deck_entry(pos, struct ext4_ii, hash);
        if (ii->vfs->ino == n) return ii->vfs;
    }
    return NULL;
}

/* ---- the inode table ---- */

static int islot(struct ext4_fs *fs, uint32_t n, struct buf **bp, struct ext4_inode **raw)
{
    if (n < 1 || n > fs->es.inodes_count) return -EINVAL;
    uint32_t g = (n - 1) / fs->ipg, idx = (n - 1) % fs->ipg;
    uint64_t byte = (uint64_t)idx * fs->inode_size;
    uint8_t *d;
    struct buf *b = ext4_bread(fs, ext4_gd_inode_table(fs, ext4_gd(fs, g)) + byte / fs->block_size, &d);
    if (IS_ERR(b)) return -EIO;
    *bp = b;
    *raw = (struct ext4_inode *)(d + byte % fs->block_size);
    return 0;
}

static bool fits(const struct ext4_fs *fs, const struct ext4_inode *raw, size_t extra_end)
{
    return fs->inode_size > EXT4_GOOD_OLD_INODE_SIZE && raw->extra_isize >= extra_end;
}

static uint32_t inode_seed(struct ext4_fs *fs, uint32_t n, uint32_t gen)
{
    uint32_t c = ext4_csum(fs->csum_seed, &n, 4);
    return ext4_csum(c, &gen, 4);
}

static uint32_t inode_csum(struct ext4_fs *fs, uint32_t seed, const struct ext4_inode *raw)
{
    const uint8_t *p = (const uint8_t *)raw;
    uint16_t zero = 0;
    size_t off = __builtin_offsetof(struct ext4_inode, checksum_lo);
    uint32_t c = ext4_csum(seed, p, off);
    c = ext4_csum(c, &zero, 2);
    off += 2;
    c = ext4_csum(c, p + off, EXT4_GOOD_OLD_INODE_SIZE - off);
    if (fs->inode_size > EXT4_GOOD_OLD_INODE_SIZE) {
        off = __builtin_offsetof(struct ext4_inode, checksum_hi);
        c = ext4_csum(c, p + EXT4_GOOD_OLD_INODE_SIZE, off - EXT4_GOOD_OLD_INODE_SIZE);
        if (fits(fs, raw, EXT4_INODE_EXTRA(checksum_hi))) {
            c = ext4_csum(c, &zero, 2);
            off += 2;
        }
        c = ext4_csum(c, p + off, fs->inode_size - off);
    }
    return c;
}

static void set_csum(struct ext4_fs *fs, uint32_t seed, struct ext4_inode *raw)
{
    if (!fs->has_csum) return;
    uint32_t c = inode_csum(fs, seed, raw);
    raw->checksum_lo = (uint16_t)c;
    if (fits(fs, raw, EXT4_INODE_EXTRA(checksum_hi))) raw->checksum_hi = (uint16_t)(c >> 16);
}

static bool csum_ok(struct ext4_fs *fs, uint32_t seed, const struct ext4_inode *raw)
{
    if (!fs->has_csum) return true;
    uint32_t c = inode_csum(fs, seed, raw);
    uint32_t have = raw->checksum_lo;
    if (fits(fs, raw, EXT4_INODE_EXTRA(checksum_hi))) have |= (uint32_t)raw->checksum_hi << 16;
    else c &= 0xFFFF;
    return c == have;
}

/* Times: seconds with two more epoch bits and nanoseconds in the extra word. */
static int64_t get_time(const struct ext4_fs *fs, const struct ext4_inode *raw, uint32_t sec,
                        uint32_t extra, size_t extra_end, uint32_t *ns)
{
    int64_t t = (int32_t)sec;
    *ns = 0;
    if (fits(fs, raw, extra_end)) {
        t += (int64_t)(extra & 3) << 32;
        *ns = extra >> 2;
    }
    return t;
}

static uint32_t time_extra(int64_t t, uint32_t ns)
{
    return (uint32_t)(((t - (int32_t)(uint32_t)t) >> 32) & 3) | (ns << 2);
}

#define PUT_TIME(fs, raw, f, t, ns) do { \
        (raw)->f = (uint32_t)(t); \
        if (fits(fs, raw, EXT4_INODE_EXTRA(f##_extra))) (raw)->f##_extra = time_extra(t, ns); \
    } while (0)

static uint64_t decode_rdev(const uint32_t *blk)
{
    uint32_t major, minor;
    if (blk[0]) {
        major = (blk[0] >> 8) & 0xFF;
        minor = blk[0] & 0xFF;
    } else {
        major = (blk[1] & 0xFFF00) >> 8;
        minor = (blk[1] & 0xFF) | ((blk[1] >> 12) & 0xFFF00);
    }
    return MKDEV(major, minor & 0xFF);
}

static void encode_rdev(uint32_t *blk, uint64_t dev)
{
    uint32_t major = MAJOR(dev), minor = MINOR(dev);
    blk[0] = 0;
    blk[1] = (minor & 0xFF) | (major << 8) | ((minor & ~0xFFu) << 12);
}

bool ext4_fast_symlink(struct inode *ino)
{
    struct ext4_ii *ii = EII(ino);
    if (!S_ISLNK(ino->mode) || (ii->flags & (EXT4_EXTENTS_FL | EXT4_INLINE_DATA_FL))) return false;
    uint64_t acl = ii->file_acl ? EFS(ino)->block_size / 512 : 0;
    return ino->blocks <= acl;
}

void ext4_set_ops(struct inode *ino)
{
    if (S_ISDIR(ino->mode)) {
        ino->iops = &ext4_dir_iops;
        ino->fops = &ext4_dir_fops;
    } else if (S_ISREG(ino->mode)) {
        ino->iops = &ext4_file_iops;
        ino->fops = &ext4_file_fops;
    } else if (S_ISLNK(ino->mode)) {
        ino->iops = &ext4_link_iops;
        ino->fops = NULL;
    } else {
        ino->iops = &ext4_special_iops;
        ino->fops = NULL;
    }
}

struct inode *ext4_iget(struct ext4_fs *fs, uint32_t n, int *err)
{
    struct inode *ino = ihash_find(fs, n);
    if (ino) return inode_get(ino);
    struct buf *b;
    struct ext4_inode *raw;
    if (n < EXT4_ROOT_INO || n > fs->es.inodes_count || islot(fs, n, &b, &raw)) {
        ext4_error(fs, "a directory names a bad inode number", n);
        *err = -EIO;
        return NULL;
    }
    uint8_t copy[sizeof(struct ext4_inode)];
    memset(copy, 0, sizeof copy);
    memcpy(copy, raw, MIN(fs->inode_size, sizeof copy));
    uint32_t seed = fs->has_csum ? inode_seed(fs, n, raw->generation) : 0;
    bool ok = csum_ok(fs, seed, raw);
    brelse(b);
    raw = (struct ext4_inode *)copy;
    if (fs->inode_size <= EXT4_GOOD_OLD_INODE_SIZE) raw->extra_isize = 0;
    if (!ok) {
        printk("ext4: %s: inode %u checksum mismatch\n", fs->bd->name, n);
        *err = -EIO;
        return NULL;
    }
    if (raw->links_count == 0 && raw->mode == 0) {
        ext4_error(fs, "a directory names a free inode", n);
        *err = -EIO;
        return NULL;
    }
    struct ext4_ii *ii = kzalloc(sizeof *ii);
    ino = ii ? inode_new(fs->sb, raw->mode) : NULL;
    if (!ino) {
        kfree(ii);
        *err = -ENOMEM;
        return NULL;
    }
    ino->ino = n;
    ino->nlink = raw->links_count;
    ino->uid = raw->uid | (uint32_t)raw->uid_high << 16;
    ino->gid = raw->gid | (uint32_t)raw->gid_high << 16;
    ino->size = raw->size_lo | (uint64_t)raw->size_high << 32;
    uint64_t blocks = raw->blocks_lo;
    if (fs->es.feature_ro_compat & RO_COMPAT_HUGE_FILE) {
        blocks |= (uint64_t)raw->blocks_high << 32;
        if (raw->flags & EXT4_HUGE_FILE_FL) blocks *= fs->block_size / 512;
    }
    ino->blocks = blocks;
    ino->atime = get_time(fs, raw, raw->atime, raw->atime_extra, EXT4_INODE_EXTRA(atime_extra), &ino->atime_ns);
    ino->mtime = get_time(fs, raw, raw->mtime, raw->mtime_extra, EXT4_INODE_EXTRA(mtime_extra), &ino->mtime_ns);
    ino->ctime = get_time(fs, raw, raw->ctime, raw->ctime_extra, EXT4_INODE_EXTRA(ctime_extra), &ino->ctime_ns);
    ii->fs = fs;
    ii->vfs = ino;
    memcpy(ii->block, raw->block, sizeof ii->block);
    ii->flags = raw->flags;
    ii->generation = raw->generation;
    ii->file_acl = raw->file_acl_lo | (uint64_t)raw->file_acl_high << 32;
    ii->dtime = raw->dtime;
    ii->extra_isize = raw->extra_isize;
    if (fits(fs, raw, EXT4_INODE_EXTRA(crtime_extra))) { ii->crtime = raw->crtime; ii->crtime_extra = raw->crtime_extra; }
    if (fits(fs, raw, EXT4_INODE_EXTRA(projid))) ii->projid = raw->projid;
    ii->csum_seed = seed;
    if (S_ISCHR(ino->mode) || S_ISBLK(ino->mode)) ino->rdev = decode_rdev(raw->block);
    deck_node_init(&ii->hash);
    ino->priv = ii;
    ext4_set_ops(ino);
    ihash_add(fs, ino);
    return ino;
}

int ext4_write_inode(struct ext4_fs *fs, struct inode *ino)
{
    struct ext4_ii *ii = EII(ino);
    if (!ii) return 0;
    if (fs->readonly) return -EROFS;
    struct buf *b;
    struct ext4_inode *raw;
    if (islot(fs, (uint32_t)ino->ino, &b, &raw)) return -EIO;
    raw->mode = (uint16_t)ino->mode;
    raw->uid = (uint16_t)ino->uid;
    raw->uid_high = (uint16_t)(ino->uid >> 16);
    raw->gid = (uint16_t)ino->gid;
    raw->gid_high = (uint16_t)(ino->gid >> 16);
    raw->size_lo = (uint32_t)ino->size;
    raw->size_high = (uint32_t)(ino->size >> 32);
    raw->links_count = (uint16_t)ino->nlink;
    uint64_t blocks = ino->blocks;
    if (ii->flags & EXT4_HUGE_FILE_FL) blocks /= fs->block_size / 512;
    raw->blocks_lo = (uint32_t)blocks;
    if (fs->es.feature_ro_compat & RO_COMPAT_HUGE_FILE) raw->blocks_high = (uint16_t)(blocks >> 32);
    raw->flags = ii->flags;
    raw->generation = ii->generation;
    raw->dtime = ii->dtime;
    raw->file_acl_lo = (uint32_t)ii->file_acl;
    raw->file_acl_high = (uint16_t)(ii->file_acl >> 32);
    if (fs->inode_size > EXT4_GOOD_OLD_INODE_SIZE) raw->extra_isize = ii->extra_isize;
    PUT_TIME(fs, raw, atime, ino->atime, ino->atime_ns);
    PUT_TIME(fs, raw, mtime, ino->mtime, ino->mtime_ns);
    PUT_TIME(fs, raw, ctime, ino->ctime, ino->ctime_ns);
    if (fits(fs, raw, EXT4_INODE_EXTRA(crtime_extra))) { raw->crtime = ii->crtime; raw->crtime_extra = ii->crtime_extra; }
    if (fits(fs, raw, EXT4_INODE_EXTRA(projid))) raw->projid = ii->projid;
    if (S_ISCHR(ino->mode) || S_ISBLK(ino->mode)) encode_rdev(ii->block, ino->rdev);
    memcpy(raw->block, ii->block, sizeof raw->block);
    set_csum(fs, ii->csum_seed, raw);
    ext4_dirty(fs, b, true);
    brelse(b);
    return 0;
}

struct inode *ext4_new_inode(struct ext4_fs *fs, struct inode *dir, uint32_t mode, int *err)
{
    uint32_t n;
    int r = ext4_alloc_inode(fs, (uint32_t)dir->ino, S_ISDIR(mode), &n);
    if (r) { *err = r; return NULL; }
    struct buf *b;
    struct ext4_inode *raw;
    if (islot(fs, n, &b, &raw)) { *err = -EIO; return NULL; }
    uint32_t gen = raw->generation + 1;     /* a new generation for the slot */
    memset(raw, 0, fs->inode_size);
    raw->generation = gen;
    if (fs->inode_size > EXT4_GOOD_OLD_INODE_SIZE)
        raw->extra_isize = (uint16_t)MIN(sizeof(struct ext4_inode) - EXT4_GOOD_OLD_INODE_SIZE,
                                         fs->inode_size - EXT4_GOOD_OLD_INODE_SIZE);
    uint16_t extra = raw->extra_isize;
    ext4_dirty(fs, b, true);
    brelse(b);

    struct ext4_ii *ii = kzalloc(sizeof *ii);
    struct inode *ino = ii ? inode_new(fs->sb, mode) : NULL;
    if (!ino) {
        kfree(ii);
        ext4_free_inode(fs, n, S_ISDIR(mode));
        *err = -ENOMEM;
        return NULL;
    }
    ino->ino = n;
    ino->nlink = 1;
    struct cred *c = &current->group->cred;
    ino->uid = c->fsuid;
    ino->gid = (dir->mode & S_ISGID) ? dir->gid : c->fsgid;
    if (S_ISDIR(mode) && (dir->mode & S_ISGID)) ino->mode |= S_ISGID;
    uint32_t ns;
    int64_t t = ext4_now(&ns);
    ino->atime = ino->mtime = ino->ctime = t;
    ino->atime_ns = ino->mtime_ns = ino->ctime_ns = ns;
    ii->fs = fs;
    ii->vfs = ino;
    ii->generation = gen;
    ii->extra_isize = extra;
    ii->crtime = (uint32_t)t;
    ii->crtime_extra = ns << 2;
    ii->csum_seed = fs->has_csum ? inode_seed(fs, n, gen) : 0;
    if (fs->has_extents && (S_ISREG(mode) || S_ISDIR(mode) || S_ISLNK(mode))) {
        /* Symlinks short enough for the inode get their bytes there instead
         * (ops.c clears this then). */
        ii->flags |= EXT4_EXTENTS_FL;
        struct ext4_extent_header *eh = (struct ext4_extent_header *)ii->block;
        eh->magic = EXT4_EXT_MAGIC;
        eh->max = 4;
    }
    deck_node_init(&ii->hash);
    ino->priv = ii;
    ext4_set_ops(ino);
    ihash_add(fs, ino);
    r = ext4_write_inode(fs, ino);
    if (r) { *err = r; ino->nlink = 0; inode_put(ino); return NULL; }
    return ino;
}

void ext4_add_blocks(struct ext4_fs *fs, struct inode *ino, int64_t n)
{
    int64_t sectors = n * (int64_t)(fs->block_size / 512);
    if (sectors < 0 && (uint64_t)-sectors > ino->blocks) ino->blocks = 0;
    else ino->blocks += (uint64_t)sectors;
}

static int new_block(struct ext4_fs *fs, struct inode *ino, uint64_t goal, uint64_t *out)
{
    if (!goal) {
        uint32_t g = (uint32_t)((ino->ino - 1) / fs->ipg);
        goal = fs->es.first_data_block + (uint64_t)g * fs->bpg;
    }
    int r = ext4_alloc_block(fs, goal, out);
    if (!r) ext4_add_blocks(fs, ino, 1);
    return r;
}

static void drop_block(struct ext4_fs *fs, struct inode *ino, uint64_t blk, uint64_t n)
{
    ext4_free_blocks(fs, blk, n);
    ext4_add_blocks(fs, ino, -(int64_t)n);
}

/* ---- extent trees ---- */

#define ENTRY(eh, i) ((uint8_t *)((eh) + 1) + 12 * (size_t)(i))
#define KEY(eh, i) (*(uint32_t *)ENTRY(eh, i))

static uint64_t ext_start(const struct ext4_extent *e) { return e->start_lo | (uint64_t)e->start_hi << 32; }
static uint32_t ext_len(const struct ext4_extent *e) { return e->len > EXT4_EXT_INIT_MAX ? e->len - EXT4_EXT_INIT_MAX : e->len; }
static bool ext_unwritten(const struct ext4_extent *e) { return e->len > EXT4_EXT_INIT_MAX; }
static uint64_t idx_leaf(const struct ext4_extent_idx *x) { return x->leaf_lo | (uint64_t)x->leaf_hi << 32; }

void ext4_extent_csum(struct ext4_fs *fs, struct inode *ino, struct ext4_extent_header *eh)
{
    if (!fs->has_csum) return;
    size_t off = sizeof *eh + 12 * (size_t)eh->max;
    uint32_t c = ext4_csum(EII(ino)->csum_seed, eh, off);
    memcpy((uint8_t *)eh + off, &c, 4);
}

struct node {
    struct buf *b;                  /* NULL for the root in the inode */
    struct ext4_extent_header *eh;
    int pos;                        /* the entry followed to the next level */
};

static void node_dirty(struct ext4_fs *fs, struct inode *ino, struct node *n)
{
    if (n->b) {
        ext4_extent_csum(fs, ino, n->eh);
        ext4_dirty(fs, n->b, true);
    }
}

static bool header_ok(struct ext4_extent_header *eh, int depth, uint16_t max)
{
    return eh->magic == EXT4_EXT_MAGIC && eh->entries <= eh->max && eh->max <= max &&
           (depth < 0 || eh->depth == depth);
}

static void path_release(struct node *path, int n)
{
    for (int i = 0; i < n; i++)
        if (path[i].b) brelse(path[i].b);
}

/* Walk from the root to the leaf that would hold lblk.  Returns the
 * number of levels (leaf at path[n-1]). */
static int find_path(struct ext4_fs *fs, struct inode *ino, uint32_t lblk, struct node *path)
{
    struct ext4_extent_header *eh = (struct ext4_extent_header *)EII(ino)->block;
    if (!header_ok(eh, -1, 4) || eh->depth > EXT4_EXT_MAX_DEPTH) {
        ext4_error(fs, "bad extent tree root in inode", ino->ino);
        return -EIO;
    }
    int depth = eh->depth, n = 0;
    path[n++] = (struct node){ NULL, eh, 0 };
    for (int level = depth; level > 0; level--) {
        int i = 0;
        while (i + 1 < eh->entries && KEY(eh, i + 1) <= lblk) i++;
        path[n - 1].pos = i;
        if (!eh->entries) break;
        uint8_t *d;
        struct buf *b = ext4_bread(fs, idx_leaf((struct ext4_extent_idx *)ENTRY(eh, i)), &d);
        if (IS_ERR(b)) { path_release(path, n); return -EIO; }
        eh = (struct ext4_extent_header *)d;
        if (!header_ok(eh, level - 1, (uint16_t)((fs->block_size - 12) / 12))) {
            brelse(b);
            path_release(path, n);
            ext4_error(fs, "bad extent tree node in inode", ino->ino);
            return -EIO;
        }
        path[n++] = (struct node){ b, eh, 0 };
    }
    return n;
}

/* The extent in a leaf that holds lblk, or NULL. */
static struct ext4_extent *leaf_find(struct ext4_extent_header *eh, uint32_t lblk, int *before)
{
    int i = 0;
    *before = -1;
    for (; i < eh->entries; i++) {
        struct ext4_extent *e = (struct ext4_extent *)ENTRY(eh, i);
        if (e->block > lblk) break;
        if (lblk < e->block + ext_len(e)) return e;
        *before = i;
    }
    return NULL;
}

static void fix_keys(struct ext4_fs *fs, struct inode *ino, struct node *path, int lvl)
{
    /* path[lvl] got a new first entry: carry the smaller key upwards. */
    while (lvl > 0 && path[lvl - 1].pos == 0 && KEY(path[lvl - 1].eh, 0) > KEY(path[lvl].eh, 0)) {
        KEY(path[lvl - 1].eh, 0) = KEY(path[lvl].eh, 0);
        node_dirty(fs, ino, &path[lvl - 1]);
        lvl--;
    }
    if (lvl > 0 && KEY(path[lvl - 1].eh, path[lvl - 1].pos) > KEY(path[lvl].eh, 0)) {
        KEY(path[lvl - 1].eh, path[lvl - 1].pos) = KEY(path[lvl].eh, 0);
        node_dirty(fs, ino, &path[lvl - 1]);
    }
}

static void node_put_entry(struct ext4_extent_header *eh, const uint8_t *entry)
{
    uint32_t key = *(const uint32_t *)entry;
    int pos = 0;
    while (pos < eh->entries && KEY(eh, pos) < key) pos++;
    memmove(ENTRY(eh, pos + 1), ENTRY(eh, pos), 12 * (size_t)(eh->entries - pos));
    memcpy(ENTRY(eh, pos), entry, 12);
    eh->entries++;
}

/* Insert a 12-byte entry at level lvl of the path, splitting full nodes
 * and growing the tree at the root as needed.  *n is the path length. */
static int insert_entry(struct ext4_fs *fs, struct inode *ino, struct node *path, int *n, int lvl, const uint8_t *entry)
{
    struct node *nd = &path[lvl];
    struct ext4_extent_header *eh = nd->eh;
    if (eh->entries < eh->max) {
        node_put_entry(eh, entry);
        node_dirty(fs, ino, nd);
        fix_keys(fs, ino, path, lvl);
        return 0;
    }
    uint64_t nb;
    int r = new_block(fs, ino, 0, &nb);
    if (r) return r;
    uint8_t *d;
    struct buf *b = ext4_bget(fs, nb, &d);
    if (IS_ERR(b)) { drop_block(fs, ino, nb, 1); return -EIO; }
    memset(d, 0, fs->block_size);
    struct ext4_extent_header *neh = (struct ext4_extent_header *)d;
    neh->magic = EXT4_EXT_MAGIC;
    neh->max = (uint16_t)((fs->block_size - 12) / 12);
    neh->depth = eh->depth;
    if (lvl == 0) {
        /* The root is full: its entries move down into the new block and
         * the root becomes an index with that one child. */
        if (*n > EXT4_EXT_MAX_DEPTH) { brelse(b); drop_block(fs, ino, nb, 1); return -EFBIG; }
        memcpy(ENTRY(neh, 0), ENTRY(eh, 0), 12 * (size_t)eh->entries);
        neh->entries = eh->entries;
        eh->depth++;
        eh->entries = 1;
        struct ext4_extent_idx *x = (struct ext4_extent_idx *)ENTRY(eh, 0);
        x->block = KEY(neh, 0);
        x->leaf_lo = (uint32_t)nb;
        x->leaf_hi = (uint16_t)(nb >> 32);
        x->unused = 0;
        memmove(&path[2], &path[1], sizeof path[0] * (size_t)(*n - 1));
        path[1] = (struct node){ b, neh, path[0].pos };
        path[0].pos = 0;
        (*n)++;
        node_dirty(fs, ino, &path[1]);
        return insert_entry(fs, ino, path, n, 1, entry);
    }
    /* Split: the upper half goes to the new node.  A file growing at its
     * end appends: then the full node stays full and the new one starts
     * with the new entry alone, so trees of appended files stay dense. */
    uint32_t key = *(const uint32_t *)entry;
    int half = key > KEY(eh, eh->entries - 1) ? eh->entries : eh->entries / 2;
    neh->entries = (uint16_t)(eh->entries - half);
    memcpy(ENTRY(neh, 0), ENTRY(eh, half), 12 * (size_t)neh->entries);
    eh->entries = (uint16_t)half;
    if (!neh->entries || key >= KEY(neh, 0)) node_put_entry(neh, entry);
    else {
        node_put_entry(eh, entry);
        fix_keys(fs, ino, path, lvl);
    }
    node_dirty(fs, ino, nd);
    struct node newnode = { b, neh, 0 };
    node_dirty(fs, ino, &newnode);
    uint8_t idx[12];
    struct ext4_extent_idx *x = (struct ext4_extent_idx *)idx;
    x->block = KEY(neh, 0);
    x->leaf_lo = (uint32_t)nb;
    x->leaf_hi = (uint16_t)(nb >> 32);
    x->unused = 0;
    brelse(b);
    return insert_entry(fs, ino, path, n, lvl - 1, idx);
}

/* Zero the blocks of an unwritten extent and make it a written one. */
static int ext_make_written(struct ext4_fs *fs, struct ext4_extent *e)
{
    uint64_t s = ext_start(e);
    uint32_t len = ext_len(e);
    for (uint32_t i = 0; i < len; i++) {
        uint8_t *d;
        struct buf *b = ext4_bget(fs, s + i, &d);
        if (IS_ERR(b)) return -EIO;
        memset(d, 0, fs->block_size);
        b->flags |= B_VALID;
        ext4_dirty(fs, b, false);
        brelse(b);
    }
    e->len = (uint16_t)len;
    return 0;
}

static int extent_map(struct ext4_fs *fs, struct inode *ino, uint32_t lblk, bool create, uint64_t *out, bool *fresh)
{
    struct node path[EXT4_EXT_MAX_DEPTH + 2];
    int n = find_path(fs, ino, lblk, path);
    if (n < 0) return n;
    struct ext4_extent_header *leaf = path[n - 1].eh;
    int before;
    struct ext4_extent *e = leaf_find(leaf, lblk, &before);
    int r = 0;
    if (e) {
        if (ext_unwritten(e)) {
            if (!create) { *out = 0; goto done; }
            r = ext_make_written(fs, e);
            if (r) goto done;
            node_dirty(fs, ino, &path[n - 1]);
            if (!path[n - 1].b) r = ext4_write_inode(fs, ino);
        }
        *out = ext_start(e) + (lblk - e->block);
        goto done;
    }
    *out = 0;
    if (!create) goto done;
    struct ext4_extent *prev = before >= 0 ? (struct ext4_extent *)ENTRY(leaf, before) : NULL;
    uint64_t goal = prev ? ext_start(prev) + (lblk - prev->block) : 0;
    uint64_t nb;
    if ((r = new_block(fs, ino, goal, &nb))) goto done;
    *fresh = true;
    *out = nb;
    if (prev && !ext_unwritten(prev) && prev->block + prev->len == lblk &&
        ext_start(prev) + prev->len == nb && prev->len < EXT4_EXT_INIT_MAX) {
        prev->len++;
        node_dirty(fs, ino, &path[n - 1]);
    } else {
        struct ext4_extent ne = { lblk, 1, (uint16_t)(nb >> 32), (uint32_t)nb };
        r = insert_entry(fs, ino, path, &n, n - 1, (const uint8_t *)&ne);
        if (r) { drop_block(fs, ino, nb, 1); *out = 0; *fresh = false; }
    }
    if (!r) r = ext4_write_inode(fs, ino);
done:
    path_release(path, n);
    return r;
}

/* Free everything of the subtree at node from file block `from` on.
 * Returns 1 if the node is left empty. */
static int extent_trim(struct ext4_fs *fs, struct inode *ino, struct ext4_extent_header *eh, struct buf *b, uint32_t from, int depth)
{
    if (depth == 0) {
        int i = 0;
        while (i < eh->entries) {
            struct ext4_extent *e = (struct ext4_extent *)ENTRY(eh, i);
            uint32_t len = ext_len(e);
            if (e->block >= from) {
                drop_block(fs, ino, ext_start(e), len);
                memmove(ENTRY(eh, i), ENTRY(eh, i + 1), 12 * (size_t)(eh->entries - i - 1));
                eh->entries--;
                continue;
            }
            if (e->block + len > from) {
                uint32_t keep = from - e->block;
                drop_block(fs, ino, ext_start(e) + keep, len - keep);
                e->len = (uint16_t)(ext_unwritten(e) ? keep + EXT4_EXT_INIT_MAX : keep);
            }
            i++;
        }
    } else {
        int i = 0;
        while (i < eh->entries) {
            struct ext4_extent_idx *x = (struct ext4_extent_idx *)ENTRY(eh, i);
            uint32_t next = i + 1 < eh->entries ? KEY(eh, i + 1) : UINT32_MAX;
            if (next <= from && next != UINT32_MAX) { i++; continue; }
            uint8_t *d;
            uint64_t cb = idx_leaf(x);
            struct buf *c = ext4_bread(fs, cb, &d);
            if (IS_ERR(c)) return -EIO;
            struct ext4_extent_header *ceh = (struct ext4_extent_header *)d;
            if (!header_ok(ceh, depth - 1, (uint16_t)((fs->block_size - 12) / 12))) {
                brelse(c);
                ext4_error(fs, "bad extent tree node in inode", ino->ino);
                return -EIO;
            }
            int r = extent_trim(fs, ino, ceh, c, x->block >= from ? 0 : from, depth - 1);
            if (r < 0) { brelse(c); return r; }
            if (r == 1 || x->block >= from) {
                brelse(c);
                drop_block(fs, ino, cb, 1);
                memmove(ENTRY(eh, i), ENTRY(eh, i + 1), 12 * (size_t)(eh->entries - i - 1));
                eh->entries--;
                continue;
            }
            ext4_extent_csum(fs, ino, ceh);
            ext4_dirty(fs, c, true);
            brelse(c);
            i++;
        }
    }
    if (b) {
        ext4_extent_csum(fs, ino, eh);
        ext4_dirty(fs, b, true);
    }
    return eh->entries == 0;
}

/* ---- direct and indirect blocks (ext2/ext3) ---- */

static int ind_read(struct ext4_fs *fs, uint64_t blk, uint32_t idx, uint32_t *out)
{
    uint8_t *d;
    struct buf *b = ext4_bread(fs, blk, &d);
    if (IS_ERR(b)) return -EIO;
    *out = ((uint32_t *)d)[idx];
    brelse(b);
    return 0;
}

/* A pointer slot: in the inode, or in an indirect block (allocated, and
 * zeroed, on the way when create). */
static int ind_map(struct ext4_fs *fs, struct inode *ino, uint64_t lblk, bool create, uint64_t *out, bool *fresh)
{
    struct ext4_ii *ii = EII(ino);
    uint32_t per = fs->block_size / 4;
    uint32_t offs[4];
    int levels;
    if (lblk < 12) { offs[0] = (uint32_t)lblk; levels = 1; }
    else if ((lblk -= 12) < per) { offs[0] = EXT4_IND_BLOCK; offs[1] = (uint32_t)lblk; levels = 2; }
    else if ((lblk -= per) < (uint64_t)per * per) {
        offs[0] = EXT4_DIND_BLOCK; offs[1] = (uint32_t)(lblk / per); offs[2] = (uint32_t)(lblk % per); levels = 3;
    } else if ((lblk -= (uint64_t)per * per) < (uint64_t)per * per * per) {
        offs[0] = EXT4_TIND_BLOCK; offs[1] = (uint32_t)(lblk / per / per); offs[2] = (uint32_t)(lblk / per % per);
        offs[3] = (uint32_t)(lblk % per); levels = 4;
    } else return -EFBIG;
    uint32_t cur = ii->block[offs[0]];
    uint64_t parent = 0;                    /* 0: the slot is in the inode */
    for (int l = 0; l < levels; l++) {
        if (l > 0) {
            int r = ind_read(fs, parent, offs[l], &cur);
            if (r) return r;
        }
        if (!cur) {
            if (!create) { *out = 0; return 0; }
            uint64_t nb;
            int r = new_block(fs, ino, parent ? parent : 0, &nb);
            if (r) return r;
            if ((uint64_t)nb >> 32) { drop_block(fs, ino, nb, 1); return -ENOSPC; }
            bool last = l == levels - 1;
            if (!last) {
                uint8_t *d;
                struct buf *b = ext4_bget(fs, nb, &d);
                if (IS_ERR(b)) return -EIO;
                memset(d, 0, fs->block_size);
                b->flags |= B_VALID;
                ext4_dirty(fs, b, true);
                brelse(b);
            } else {
                *fresh = true;
            }
            if (parent) {
                uint8_t *d;
                struct buf *b = ext4_bread(fs, parent, &d);
                if (IS_ERR(b)) return -EIO;
                ((uint32_t *)d)[offs[l]] = (uint32_t)nb;
                ext4_dirty(fs, b, true);
                brelse(b);
            } else {
                ii->block[offs[0]] = (uint32_t)nb;
            }
            ext4_write_inode(fs, ino);
            cur = (uint32_t)nb;
        }
        parent = cur;
    }
    *out = cur;
    return 0;
}

/* Free the subtree under an indirect block whose first file block is
 * `base`, from file block `from` on; returns 1 if it is left empty. */
static int ind_trim(struct ext4_fs *fs, struct inode *ino, uint64_t blk, int level, uint64_t base, uint64_t from)
{
    uint32_t per = fs->block_size / 4;
    uint64_t span = 1;
    for (int l = 1; l < level; l++) span *= per;
    uint8_t *d;
    struct buf *b = ext4_bread(fs, blk, &d);
    if (IS_ERR(b)) return -EIO;
    uint32_t *p = (uint32_t *)d;
    bool any = false;
    for (uint32_t i = 0; i < per; i++) {
        if (!p[i]) continue;
        uint64_t first = base + i * span;
        if (first + span <= from) { any = true; continue; }
        if (level == 1) {
            drop_block(fs, ino, p[i], 1);
            p[i] = 0;
        } else {
            int r = ind_trim(fs, ino, p[i], level - 1, first, from);
            if (r < 0) { brelse(b); return r; }
            if (r) { drop_block(fs, ino, p[i], 1); p[i] = 0; }
            else any = true;
        }
    }
    ext4_dirty(fs, b, true);
    brelse(b);
    return any ? 0 : 1;
}

static int ind_truncate(struct ext4_fs *fs, struct inode *ino, uint64_t from)
{
    struct ext4_ii *ii = EII(ino);
    uint32_t per = fs->block_size / 4;
    for (uint64_t i = from; i < 12; i++)
        if (ii->block[i]) { drop_block(fs, ino, ii->block[i], 1); ii->block[i] = 0; }
    uint64_t base = 12;
    uint64_t span = per;
    for (int l = 1; l <= 3; l++) {
        uint32_t *slot = &ii->block[EXT4_IND_BLOCK + l - 1];
        if (*slot && from < base + span) {
            int r = ind_trim(fs, ino, *slot, l, base, from > base ? from : base);
            if (r < 0) return r;
            if (r) { drop_block(fs, ino, *slot, 1); *slot = 0; }
        }
        base += span;
        span *= per;
    }
    return 0;
}

/* ---- the interface ---- */

int ext4_bmap(struct ext4_fs *fs, struct inode *ino, uint64_t lblk, bool create, uint64_t *out, bool *fresh)
{
    struct ext4_ii *ii = EII(ino);
    bool f = false;
    if (create && fs->readonly) return -EROFS;
    if (ii->flags & EXT4_INLINE_DATA_FL) return -EIO;   /* data kept in the inode: not read here */
    int r;
    if (ii->flags & EXT4_EXTENTS_FL) {
        if (lblk >= UINT32_MAX) return -EFBIG;
        r = extent_map(fs, ino, (uint32_t)lblk, create, out, &f);
    } else {
        r = ind_map(fs, ino, lblk, create, out, &f);
    }
    if (fresh) *fresh = f;
    return r;
}

int ext4_truncate_blocks(struct ext4_fs *fs, struct inode *ino, uint64_t size)
{
    struct ext4_ii *ii = EII(ino);
    uint64_t from = (size + fs->block_size - 1) / fs->block_size;
    int r;
    if (ii->flags & EXT4_EXTENTS_FL) {
        struct ext4_extent_header *eh = (struct ext4_extent_header *)ii->block;
        if (!header_ok(eh, -1, 4)) { ext4_error(fs, "bad extent tree root in inode", ino->ino); return -EIO; }
        r = extent_trim(fs, ino, eh, NULL, from > UINT32_MAX ? UINT32_MAX : (uint32_t)from, eh->depth);
        if (r > 0 || (r == 0 && eh->entries == 0)) {
            eh->depth = 0;
            eh->max = 4;
            r = 0;
        }
    } else {
        r = ind_truncate(fs, ino, from);
    }
    if (r < 0) return r;
    /* Zero the tail of the last block, so growing the file later shows zeros. */
    if (size % fs->block_size && size < ino->size) {
        uint64_t blk;
        if (!ext4_bmap(fs, ino, size / fs->block_size, false, &blk, NULL) && blk) {
            uint8_t *d;
            struct buf *b = ext4_bread(fs, blk, &d);
            if (!IS_ERR(b)) {
                memset(d + size % fs->block_size, 0, fs->block_size - size % fs->block_size);
                ext4_dirty(fs, b, false);
                brelse(b);
            }
        }
    }
    return 0;
}

/* An extended attribute block shared by reference count. */
static void drop_xattr_block(struct ext4_fs *fs, struct inode *ino)
{
    struct ext4_ii *ii = EII(ino);
    if (!ii->file_acl) return;
    uint8_t *d;
    struct buf *b = ext4_bread(fs, ii->file_acl, &d);
    if (IS_ERR(b)) return;
    uint32_t *h = (uint32_t *)d;
    if (h[0] == 0xEA020000 && h[1] > 1) {
        h[1]--;
        if (fs->has_csum) {
            uint64_t bn = ii->file_acl;
            h[4] = 0;
            uint32_t c = ext4_csum(fs->csum_seed, &bn, 8);
            h[4] = ext4_csum(c, d, fs->block_size);
        }
        ext4_dirty(fs, b, true);
        brelse(b);
    } else {
        brelse(b);
        drop_block(fs, ino, ii->file_acl, 1);
    }
    ii->file_acl = 0;
}

void ext4_evict(struct inode *ino)
{
    struct ext4_fs *fs = EFS(ino);
    struct ext4_ii *ii = EII(ino);
    if (!ii) return;
    bool locked = !(fs->lock.locked && fs->lock.owner == current);
    if (locked) ext4_lock(fs);
    if (ino->nlink == 0 && !fs->readonly) {
        if (!ext4_fast_symlink(ino) && !S_ISCHR(ino->mode) && !S_ISBLK(ino->mode) &&
            !S_ISFIFO(ino->mode) && !S_ISSOCK(ino->mode))
            ext4_truncate_blocks(fs, ino, 0);
        drop_xattr_block(fs, ino);
        ino->size = 0;
        ii->dtime = (uint32_t)ext4_now(NULL);
        ext4_write_inode(fs, ino);
        ext4_free_inode(fs, (uint32_t)ino->ino, S_ISDIR(ino->mode));
    }
    if (deck_node_linked(&ii->hash)) deck_remove(&fs->ihash[ino->ino % EXT4_IHASH], &ii->hash);
    ino->priv = NULL;
    kfree(ii);
    if (locked) ext4_unlock(fs);
}
