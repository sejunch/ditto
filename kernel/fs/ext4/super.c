/*
 * super.c: mounting ext2/ext3/ext4, the group descriptors, checksums,
 * and writing changed blocks back.
 *
 * Changed blocks are not written at once: each is kept on one of two
 * lists (file data, and everything else) and a kernel thread writes them
 * out every five seconds, data first; sync(2), fsync(2) and unmount do
 * it at once.  There is no journal, so the file system is marked "not
 * cleanly unmounted" for as long as it is mounted read-write.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ext4.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <lib/crc32c.h>
#include <lib/string.h>

#define FLUSH_INTERVAL_MS 5000

void ext4_lock(struct ext4_fs *fs) { mutex_lock(&fs->lock); }
void ext4_unlock(struct ext4_fs *fs) { mutex_unlock(&fs->lock); }

int64_t ext4_now(uint32_t *ns)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    if (ns) *ns = (uint32_t)ts.nsec;
    return ts.sec;
}

/* Linux's ext4_chksum: CRC-32C without the final inversion. */
uint32_t ext4_csum(uint32_t crc, const void *p, size_t n)
{
    return ~crc32c(~crc, p, n);
}

/* CRC-16 (ANSI, reflected 0xA001), for group descriptors under gdt_csum. */
static uint16_t crc16(uint16_t crc, const void *p, size_t n)
{
    const uint8_t *s = p;
    while (n--) {
        crc ^= *s++;
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

void ext4_error(struct ext4_fs *fs, const char *what, uint64_t n)
{
    printk("ext4: %s: error: %s %lu%s\n", fs->bd->name, what, (unsigned long)n,
           fs->readonly ? "" : "; now read-only, run e2fsck");
    if (fs->readonly) return;
    fs->readonly = true;
    fs->ro_forced = true;
    if (fs->sb) fs->sb->readonly = true;
    fs->es.state |= EXT4_STATE_ERRORS;
    fs->sb_dirty = true;
}

/* ---- blocks ---- */

static struct buf *ext4_buf(struct ext4_fs *fs, uint64_t blk, uint8_t **data, bool read)
{
    if (blk >= fs->blocks_count) {
        ext4_error(fs, "block number out of range", blk);
        return ERR_PTR(-EIO);
    }
    uint64_t byte = blk << fs->log_bs;
    struct buf *b = read || fs->block_size < BC_SIZE ? bread(fs->bd, byte / BC_SIZE) : bget(fs->bd, byte / BC_SIZE);
    if (!IS_ERR(b)) *data = b->data + (byte % BC_SIZE);
    return b;
}

struct buf *ext4_bread(struct ext4_fs *fs, uint64_t blk, uint8_t **data) { return ext4_buf(fs, blk, data, true); }
struct buf *ext4_bget(struct ext4_fs *fs, uint64_t blk, uint8_t **data) { return ext4_buf(fs, blk, data, false); }

void ext4_dirty(struct ext4_fs *fs, struct buf *b, bool meta)
{
    bdirty(b);
    if (b->owner == fs) return;
    b->owner = fs;
    bhold(b);
    deck_push_back(meta ? &fs->dirty_meta : &fs->dirty_data, &b->tx);
}

/* ---- group descriptors ---- */

struct ext4_group_desc *ext4_gd(struct ext4_fs *fs, uint32_t g)
{
    return (struct ext4_group_desc *)(fs->gdt + (size_t)g * fs->desc_size);
}

static bool big_desc(struct ext4_fs *fs) { return fs->has_64bit && fs->desc_size >= 64; }

uint64_t ext4_gd_block_bitmap(struct ext4_fs *fs, struct ext4_group_desc *gd)
{
    return gd->block_bitmap_lo | (big_desc(fs) ? (uint64_t)gd->block_bitmap_hi << 32 : 0);
}
uint64_t ext4_gd_inode_bitmap(struct ext4_fs *fs, struct ext4_group_desc *gd)
{
    return gd->inode_bitmap_lo | (big_desc(fs) ? (uint64_t)gd->inode_bitmap_hi << 32 : 0);
}
uint64_t ext4_gd_inode_table(struct ext4_fs *fs, struct ext4_group_desc *gd)
{
    return gd->inode_table_lo | (big_desc(fs) ? (uint64_t)gd->inode_table_hi << 32 : 0);
}

uint32_t ext4_gd_get(struct ext4_fs *fs, struct ext4_group_desc *gd, int which)
{
    bool big = big_desc(fs);
    switch (which) {
    case GD_FREE_BLOCKS: return gd->free_blocks_count_lo | (big ? (uint32_t)gd->free_blocks_count_hi << 16 : 0);
    case GD_FREE_INODES: return gd->free_inodes_count_lo | (big ? (uint32_t)gd->free_inodes_count_hi << 16 : 0);
    case GD_USED_DIRS:   return gd->used_dirs_count_lo | (big ? (uint32_t)gd->used_dirs_count_hi << 16 : 0);
    default:             return gd->itable_unused_lo | (big ? (uint32_t)gd->itable_unused_hi << 16 : 0);
    }
}

void ext4_gd_set(struct ext4_fs *fs, struct ext4_group_desc *gd, int which, uint32_t v)
{
    bool big = big_desc(fs);
    switch (which) {
    case GD_FREE_BLOCKS: gd->free_blocks_count_lo = (uint16_t)v; if (big) gd->free_blocks_count_hi = (uint16_t)(v >> 16); break;
    case GD_FREE_INODES: gd->free_inodes_count_lo = (uint16_t)v; if (big) gd->free_inodes_count_hi = (uint16_t)(v >> 16); break;
    case GD_USED_DIRS:   gd->used_dirs_count_lo = (uint16_t)v; if (big) gd->used_dirs_count_hi = (uint16_t)(v >> 16); break;
    default:             gd->itable_unused_lo = (uint16_t)v; if (big) gd->itable_unused_hi = (uint16_t)(v >> 16); break;
    }
}

static uint16_t gd_csum(struct ext4_fs *fs, uint32_t g, struct ext4_group_desc *gd)
{
    uint32_t le = g;
    size_t off = __builtin_offsetof(struct ext4_group_desc, checksum);
    if (fs->has_csum) {
        uint16_t zero = 0;
        uint32_t c = ext4_csum(fs->csum_seed, &le, 4);
        c = ext4_csum(c, gd, off);
        c = ext4_csum(c, &zero, 2);
        if (fs->desc_size > off + 2) c = ext4_csum(c, (uint8_t *)gd + off + 2, fs->desc_size - off - 2);
        return (uint16_t)c;
    }
    uint16_t c = crc16(0xFFFF, fs->es.uuid, 16);
    c = crc16(c, &le, 4);
    c = crc16(c, gd, off);
    if (big_desc(fs) && fs->desc_size > off + 2) c = crc16(c, (uint8_t *)gd + off + 2, fs->desc_size - off - 2);
    return c;
}

void ext4_gd_mark(struct ext4_fs *fs, uint32_t g)
{
    struct ext4_group_desc *gd = ext4_gd(fs, g);
    if (fs->has_csum || fs->has_gdt_csum) gd->checksum = gd_csum(fs, g, gd);
    fs->gd_dirty[g] = 1;
    fs->sb_dirty = true;            /* the free counts there changed too */
}

/* Where the descriptor of group g is kept on disk. */
static uint64_t gd_location(struct ext4_fs *fs, uint32_t g, uint32_t *off)
{
    uint32_t per = fs->block_size / fs->desc_size;
    uint64_t first = fs->es.first_data_block;
    *off = (g % per) * fs->desc_size;
    if (!(fs->es.feature_incompat & INCOMPAT_META_BG) || g / per < fs->es.first_meta_bg)
        return first + 1 + g / per;
    /* meta_bg: the descriptors of each run of `per` groups sit in that
     * run's first group (copies in its second and last). */
    uint64_t mg = g / per;
    uint64_t grp = mg * per;
    return first + grp * fs->bpg + (ext4_group_has_super(fs, (uint32_t)grp) ? 1 : 0);
}

/* ---- the superblock ---- */

static void sb_csum(struct ext4_fs *fs, struct ext4_super *s)
{
    if (fs->has_csum) s->checksum = ext4_csum(~0u, s, __builtin_offsetof(struct ext4_super, checksum));
}

static int write_super_and_gdt(struct ext4_fs *fs)
{
    if (fs->sb_dirty) {
        uint64_t sum_blocks = 0, sum_inodes = 0;
        for (uint32_t g = 0; g < fs->groups; g++) {
            sum_blocks += ext4_gd_get(fs, ext4_gd(fs, g), GD_FREE_BLOCKS);
            sum_inodes += ext4_gd_get(fs, ext4_gd(fs, g), GD_FREE_INODES);
        }
        fs->es.free_blocks_count_lo = (uint32_t)sum_blocks;
        if (fs->has_64bit) fs->es.free_blocks_count_hi = (uint32_t)(sum_blocks >> 32);
        fs->es.free_inodes_count = (uint32_t)sum_inodes;
        fs->es.wtime = (uint32_t)ext4_now(NULL);
        sb_csum(fs, &fs->es);
        struct buf *b = bread(fs->bd, 0);
        if (IS_ERR(b)) return -EIO;
        memcpy(b->data + EXT4_SUPER_OFFSET, &fs->es, sizeof fs->es);
        ext4_dirty(fs, b, true);
        brelse(b);
        fs->sb_dirty = false;
    }
    for (uint32_t g = 0; g < fs->groups; g++) {
        if (!fs->gd_dirty[g]) continue;
        uint32_t off;
        uint64_t blk = gd_location(fs, g, &off);
        uint8_t *d;
        struct buf *b = ext4_bread(fs, blk, &d);
        if (IS_ERR(b)) return -EIO;
        memcpy(d + off, ext4_gd(fs, g), fs->desc_size);
        ext4_dirty(fs, b, true);
        brelse(b);
        fs->gd_dirty[g] = 0;
    }
    return 0;
}

static int write_list(struct deck *list)
{
    int err = 0;
    while (!deck_empty(list)) {
        struct buf *b = deck_entry(deck_pop_front(list), struct buf, tx);
        if ((b->flags & B_DIRTY) && bwrite(b)) err = -EIO;
        b->owner = NULL;
        brelse(b);
    }
    return err;
}

/* Write out everything changed so far.  With the lock held. */
int ext4_flush(struct ext4_fs *fs)
{
    if (fs->readonly && deck_empty(&fs->dirty_meta) && deck_empty(&fs->dirty_data) && !fs->sb_dirty) return 0;
    int r = write_super_and_gdt(fs);
    int r2 = write_list(&fs->dirty_data);
    int r3 = write_list(&fs->dirty_meta);
    if (!r) r = r2 ? r2 : r3;
    if (blk_flush(fs->bd) && !r) r = -EIO;
    fs->writes++;
    return r;
}

static void flusher(void *arg)
{
    struct ext4_fs *fs = arg;
    uint64_t last = jiffies;
    while (!fs->stopping) {
        prepare_to_wait(&fs->flush_wq, TASK_UNINTERRUPTIBLE);
        if (!fs->stopping) schedule_timeout(ms_to_ticks(1000));
        finish_wait(&fs->flush_wq);
        if (fs->stopping) break;
        if (jiffies - last < ms_to_ticks(FLUSH_INTERVAL_MS) && !bcache_pressure()) continue;
        last = jiffies;
        ext4_lock(fs);
        if (!deck_empty(&fs->dirty_meta) || !deck_empty(&fs->dirty_data) || fs->sb_dirty) ext4_flush(fs);
        ext4_unlock(fs);
    }
    fs->flusher_done = true;
    task_exit(0);
}

/* ---- super operations ---- */

static int ext4_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                       uint64_t *ffree, uint32_t *bsize)
{
    struct ext4_fs *fs = sb->priv;
    ext4_lock(fs);
    uint64_t fb = 0, fi = 0;
    for (uint32_t g = 0; g < fs->groups; g++) {
        fb += ext4_gd_get(fs, ext4_gd(fs, g), GD_FREE_BLOCKS);
        fi += ext4_gd_get(fs, ext4_gd(fs, g), GD_FREE_INODES);
    }
    *blocks = fs->blocks_count;
    *bfree = fb;
    *files = fs->es.inodes_count;
    *ffree = fi;
    *bsize = fs->block_size;
    ext4_unlock(fs);
    return 0;
}

static int ext4_sync(struct super *sb)
{
    struct ext4_fs *fs = sb->priv;
    ext4_lock(fs);
    int r = ext4_flush(fs);
    ext4_unlock(fs);
    return r;
}

static struct mutex mounted_lock = MUTEX_INIT(mounted_lock);
static struct ext4_fs *mounted[16];

static void ext4_put_super(struct super *sb)
{
    struct ext4_fs *fs = sb->priv;
    if (fs->flusher) {
        fs->stopping = true;
        wake_up(&fs->flush_wq);
        while (!fs->flusher_done) msleep(1);    /* sleeping: the flusher may run on another CPU */
    }
    ext4_lock(fs);
    bool was_rw = !sb->readonly;
    if (was_rw && !(fs->es.state & EXT4_STATE_ERRORS)) {
        fs->es.state |= EXT4_STATE_VALID;
        fs->sb_dirty = true;
    }
    ext4_flush(fs);
    fs->readonly = true;
    sb->readonly = true;
    ext4_unlock(fs);
    mutex_lock(&mounted_lock);
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++)
        if (mounted[i] == fs) mounted[i] = NULL;
    mutex_unlock(&mounted_lock);
    printk("ext4: %s: unmounted\n", fs->bd->name);
}

/* mount -o remount,ro: written out and marked cleanly unmounted, as at
 * umount (the root is never unmounted: shutdown remounts it read-only);
 * remount,rw: in use again, unless the driver chose read-only itself. */
static int ext4_remount(struct super *sb, bool readonly)
{
    struct ext4_fs *fs = sb->priv;
    int r = 0;
    ext4_lock(fs);
    if (readonly && !fs->readonly) {
        if (!(fs->es.state & EXT4_STATE_ERRORS)) fs->es.state |= EXT4_STATE_VALID;
        fs->sb_dirty = true;
        r = ext4_flush(fs);
        fs->readonly = true;
    } else if (!readonly && fs->readonly) {
        if (fs->ro_forced || fs->bd->readonly) {
            r = -EROFS;
        } else {
            fs->readonly = false;
            fs->es.state &= ~(uint16_t)EXT4_STATE_VALID;
            fs->es.mnt_count++;
            fs->sb_dirty = true;
            r = ext4_flush(fs);
            if (!fs->flusher) fs->flusher = kthread_run(flusher, fs, "ext4");
        }
    }
    ext4_unlock(fs);
    return r;
}

static const struct super_ops ext4_sops = {
    .evict = ext4_evict,
    .sync = ext4_sync,
    .statfs = ext4_statfs,
    .put_super = ext4_put_super,
    .remount = ext4_remount,
};

/* ---- mounting ---- */

static const char *kind_of(const struct ext4_super *s)
{
    if (s->feature_incompat & (INCOMPAT_EXTENTS | INCOMPAT_64BIT | INCOMPAT_FLEX_BG) ||
        s->feature_ro_compat & (RO_COMPAT_HUGE_FILE | RO_COMPAT_METADATA_CSUM | RO_COMPAT_GDT_CSUM))
        return "ext4";
    return s->feature_compat & COMPAT_HAS_JOURNAL ? "ext3" : "ext2";
}

static int read_super(struct ext4_fs *fs, bool *want_ro)
{
    struct buf *b = bread(fs->bd, 0);
    if (IS_ERR(b)) return -EIO;
    memcpy(&fs->es, b->data + EXT4_SUPER_OFFSET, sizeof fs->es);
    brelse(b);
    struct ext4_super *s = &fs->es;
    if (s->magic != EXT4_SUPER_MAGIC) return -EINVAL;
    fs->has_csum = s->feature_ro_compat & RO_COMPAT_METADATA_CSUM;
    if (fs->has_csum && s->checksum_type == 1 &&
        s->checksum != ext4_csum(~0u, s, __builtin_offsetof(struct ext4_super, checksum))) {
        printk("ext4: %s: superblock checksum mismatch\n", fs->bd->name);
        return -EINVAL;
    }
    if (s->log_block_size > 2) {
        printk("ext4: %s: %u-byte blocks are not supported (at most 4096)\n", fs->bd->name, 1024u << s->log_block_size);
        return -EINVAL;
    }
    uint32_t bad = s->rev_level ? s->feature_incompat & ~(uint32_t)INCOMPAT_READ : 0;
    if (bad) {
        printk("ext4: %s: needs features this driver lacks (incompat %#x)\n", fs->bd->name, bad);
        return -EINVAL;
    }
    fs->log_bs = 10 + s->log_block_size;
    fs->block_size = 1u << fs->log_bs;
    fs->has_64bit = s->feature_incompat & INCOMPAT_64BIT;
    fs->has_gdt_csum = !fs->has_csum && (s->feature_ro_compat & RO_COMPAT_GDT_CSUM);
    fs->has_extents = s->feature_incompat & INCOMPAT_EXTENTS;
    fs->blocks_count = s->blocks_count_lo | (fs->has_64bit ? (uint64_t)s->blocks_count_hi << 32 : 0);
    fs->inode_size = s->rev_level ? s->inode_size : 128;
    fs->desc_size = fs->has_64bit && s->desc_size >= 32 ? s->desc_size : 32;
    fs->ipg = s->inodes_per_group;
    fs->bpg = s->blocks_per_group;
    if (!fs->ipg || !fs->bpg || fs->inode_size < 128 || fs->inode_size > fs->block_size ||
        (fs->inode_size & (fs->inode_size - 1)) || fs->desc_size > 1024 || fs->blocks_count <= s->first_data_block)
        return -EINVAL;
    if ((fs->blocks_count << fs->log_bs) > fs->bd->nsectors * SECTOR_SIZE) {
        printk("ext4: %s: the file system is larger than the device\n", fs->bd->name);
        return -EINVAL;
    }
    fs->groups = (uint32_t)((fs->blocks_count - s->first_data_block + fs->bpg - 1) / fs->bpg);
    if (fs->has_csum)
        fs->csum_seed = (s->feature_incompat & INCOMPAT_CSUM_SEED) ? s->checksum_seed : ext4_csum(~0u, s->uuid, 16);

    /* What keeps it from being written. */
    const char *why = NULL;
    if (s->rev_level && (s->feature_incompat & ~(uint32_t)INCOMPAT_WRITE)) why = "it uses features Ditto only reads";
    else if (s->rev_level && (s->feature_ro_compat & ~(uint32_t)RO_COMPAT_WRITE)) why = "it uses features Ditto only reads";
    else if (s->feature_incompat & INCOMPAT_RECOVER) why = "its journal needs replaying (run e2fsck)";
    else if (s->state & EXT4_STATE_ERRORS) why = "it has errors (run e2fsck)";
    else if (s->feature_compat & COMPAT_HAS_JOURNAL && s->journal_inum == 0) why = "it keeps its journal on another device";
    if (why) {
        fs->ro_forced = true;
        if (!*want_ro) printk("ext4: %s: mounting read-only: %s\n", fs->bd->name, why);
        *want_ro = true;
    }
    return 0;
}

static int read_gdt(struct ext4_fs *fs)
{
    fs->gdt = kmalloc((size_t)fs->groups * fs->desc_size);
    fs->gd_dirty = kzalloc(fs->groups);
    if (!fs->gdt || !fs->gd_dirty) return -ENOMEM;
    for (uint32_t g = 0; g < fs->groups; g++) {
        uint32_t off;
        uint64_t blk = gd_location(fs, g, &off);
        uint8_t *d;
        struct buf *b = ext4_bread(fs, blk, &d);
        if (IS_ERR(b)) return -EIO;
        memcpy(ext4_gd(fs, g), d + off, fs->desc_size);
        brelse(b);
        struct ext4_group_desc *gd = ext4_gd(fs, g);
        if ((fs->has_csum || fs->has_gdt_csum) && gd->checksum != gd_csum(fs, g, gd)) {
            printk("ext4: %s: group %u descriptor checksum mismatch\n", fs->bd->name, g);
            return -EINVAL;
        }
        uint64_t it = ext4_gd_inode_table(fs, gd);
        if (it < fs->es.first_data_block || it >= fs->blocks_count) {
            printk("ext4: %s: group %u has its inode table out of range\n", fs->bd->name, g);
            return -EINVAL;
        }
    }
    return 0;
}

static void free_fs(struct ext4_fs *fs)
{
    kfree(fs->gdt);
    kfree(fs->gd_dirty);
    kfree(fs);
}

static int ext4_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    (void)data;
    if (!source) return -ENOTBLK;
    struct dentry *d;
    int r = vfs_lookup(source, LOOKUP_FOLLOW, &d);
    if (r) return r;
    uint64_t rdev = d->inode->rdev;
    bool isblk = S_ISBLK(d->inode->mode);
    dput(d);
    if (!isblk) return -ENOTBLK;
    struct blkdev *bd = blk_by_dev(rdev);
    if (!bd) return -ENXIO;

    mutex_lock(&mounted_lock);
    int slot = -1;
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++) {
        if (mounted[i] && mounted[i]->bd == bd) { mutex_unlock(&mounted_lock); return -EBUSY; }
        if (!mounted[i] && slot < 0) slot = (int)i;
    }
    if (slot < 0) { mutex_unlock(&mounted_lock); return -EMFILE; }
    struct ext4_fs *fs = kzalloc(sizeof *fs);
    if (!fs) { mutex_unlock(&mounted_lock); return -ENOMEM; }
    fs->bd = bd;
    mutex_init(&fs->lock);
    deck_init(&fs->dirty_meta);
    deck_init(&fs->dirty_data);
    wait_queue_init(&fs->flush_wq);
    for (int i = 0; i < EXT4_IHASH; i++) deck_init(&fs->ihash[i]);
    bool ro = (flags & 1) || bd->readonly;
    bcache_forget_dev(bd);
    r = read_super(fs, &ro);
    if (r == -EINVAL && fs->es.magic != EXT4_SUPER_MAGIC)
        printk("ext4: %s: no ext2/ext3/ext4 file system here\n", bd->name);
    if (!r) r = read_gdt(fs);
    if (r) goto fail;
    fs->readonly = ro;

    struct super *sb = super_new(kind_of(&fs->es));
    if (!sb) { r = -ENOMEM; goto fail; }
    sb->priv = fs;
    sb->ops = &ext4_sops;
    sb->dev = bd->dev;
    sb->readonly = ro;
    sb->exact_blocks = true;
    fs->sb = sb;
    fs->alloc_hint = fs->es.first_data_block;

    ext4_lock(fs);
    int err = 0;
    struct inode *root = ext4_iget(fs, EXT4_ROOT_INO, &err);
    if (!root || !S_ISDIR(root->mode)) {
        ext4_unlock(fs);
        printk("ext4: %s: the root directory is damaged\n", bd->name);
        r = root ? -EINVAL : err;
        goto fail;
    }
    sb->root = root;
    bool was_clean = fs->es.state & EXT4_STATE_VALID;
    if (!ro) {
        fs->es.state &= ~(uint16_t)EXT4_STATE_VALID;
        fs->es.mnt_count++;
        fs->es.mtime = (uint32_t)ext4_now(NULL);
        fs->sb_dirty = true;
        r = ext4_flush(fs);
    }
    ext4_unlock(fs);
    if (r) goto fail;
    if (!ro) fs->flusher = kthread_run(flusher, fs, "ext4");
    mounted[slot] = fs;
    mutex_unlock(&mounted_lock);
    uint64_t fb = 0;
    for (uint32_t g = 0; g < fs->groups; g++) fb += ext4_gd_get(fs, ext4_gd(fs, g), GD_FREE_BLOCKS);
    printk("ext4: %s: mounted %s%s%s: %lu-byte blocks, %lu of %lu free\n", bd->name, sb->type,
           ro ? " read-only" : "", was_clean ? "" : " (not cleanly unmounted)",
           (unsigned long)fs->block_size, (unsigned long)fb, (unsigned long)fs->blocks_count);
    *out = sb;
    return 0;

fail:
    mutex_unlock(&mounted_lock);
    free_fs(fs);
    return r;
}

/* One driver answers to all three names, as on Linux. */
static struct fs_type ext4_type = { .name = "ext4", .mount = ext4_mount, .needs_device = true };
static struct fs_type ext3_type = { .name = "ext3", .mount = ext4_mount, .needs_device = true };
static struct fs_type ext2_type = { .name = "ext2", .mount = ext4_mount, .needs_device = true };

void ext4_register(void);
void ext4_register(void)
{
    fs_register(&ext4_type);
    fs_register(&ext3_type);
    fs_register(&ext2_type);
}
