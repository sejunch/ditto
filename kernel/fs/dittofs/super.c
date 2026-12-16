/*
 * super.c: mounting DittoFS, and what keeps it on disk.
 *
 * Mount reads and checks the superblock, replays the journal if a crash
 * left a committed transaction behind, finishes what the orphan list
 * says was interrupted, and marks the file system in use.  A kernel
 * thread commits the running transaction every five seconds; sync(2),
 * fsync(2) and unmount commit at once.  Unmounting cleanly marks the
 * superblock clean again.
 *
 * On damage the file system turns read-only, records the error in the
 * superblock and asks for fsck.dittofs; what the journal already holds
 * stays consistent.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>
#include <lib/crc32c.h>
#include <lib/string.h>

#include "../proc/procfs.h"

#define COMMIT_INTERVAL_MS 5000

static struct mutex mounted_lock = MUTEX_INIT(mounted_lock);
static struct dfs_fs *mounted[16];

int64_t dfs_now(void)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    return ts.sec;
}

int64_t dfs_now_ns(uint32_t *ns)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    *ns = (uint32_t)ts.nsec;
    return ts.sec;
}

void dfs_lock(struct dfs_fs *fs) { mutex_lock(&fs->lock); }
void dfs_unlock(struct dfs_fs *fs) { mutex_unlock(&fs->lock); }

bool dfs_lock_unless_held(struct dfs_fs *fs)
{
    if (fs->lock.locked && fs->lock.owner == current) return false;
    mutex_lock(&fs->lock);
    return true;
}

void dfs_error(struct dfs_fs *fs, const char *what, uint64_t n)
{
    printk("dittofs: %s: error: %s %lu; now read-only, run fsck.dittofs\n",
           fs->bd->name, what, (unsigned long)n);
    if (fs->errors) return;
    fs->errors = true;
    fs->readonly = true;
    if (fs->sb) fs->sb->readonly = true;
    /* Record it in the superblock on disk, which still describes the
     * last committed state; only its state field changes. */
    struct dfs_super *s = kmalloc(DFS_BLOCK_SIZE);
    if (!s) return;
    if (!blk_rw(fs->bd, 0, BC_SECTORS, s, false) && memcmp(s->magic, DFS_MAGIC, 8) == 0) {
        s->state = (s->state & ~(uint32_t)DFS_STATE_CLEAN) | DFS_STATE_ERRORS;
        s->crc = crc32c(0, s, offsetof(struct dfs_super, crc));
        blk_rw(fs->bd, 0, BC_SECTORS, s, true);
        blk_flush(fs->bd);
    }
    kfree(s);
}

/* ---- the commit thread ---- */

static void flusher(void *arg)
{
    struct dfs_fs *fs = arg;
    while (!fs->stopping) {
        prepare_to_wait(&fs->flush_wq, TASK_UNINTERRUPTIBLE);
        if (!fs->stopping) schedule_timeout(ms_to_ticks(1000));
        finish_wait(&fs->flush_wq);
        if (fs->stopping) break;
        if (jiffies - fs->last_commit < ms_to_ticks(COMMIT_INTERVAL_MS)) continue;
        dfs_lock(fs);
        if (!fs->readonly) dfs_commit(fs);
        fs->last_commit = jiffies;
        dfs_unlock(fs);
    }
    fs->flusher_done = true;
    task_exit(0);
}

/* ---- super operations ---- */

static int dfs_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                      uint64_t *ffree, uint32_t *bsize)
{
    struct dfs_fs *fs = sb->priv;
    dfs_lock(fs);
    *blocks = fs->ds.block_count;
    *bfree = fs->ds.free_blocks;
    *files = fs->ds.inode_count;
    *ffree = fs->ds.free_inodes;
    *bsize = DFS_BLOCK_SIZE;
    dfs_unlock(fs);
    return 0;
}

static int dfs_sync(struct super *sb)
{
    struct dfs_fs *fs = sb->priv;
    dfs_lock(fs);
    int r = fs->readonly ? 0 : dfs_commit(fs);
    dfs_unlock(fs);
    return r;
}

static void dfs_put_super(struct super *sb)
{
    struct dfs_fs *fs = sb->priv;
    if (fs->flusher) {
        fs->stopping = true;
        wake_up(&fs->flush_wq);
        while (!fs->flusher_done) msleep(1);    /* sleeping: the flusher may run on another CPU */
    }
    dfs_lock(fs);
    if (!fs->readonly) {
        dfs_commit(fs);
        if (!fs->errors) {
            fs->ds.state |= DFS_STATE_CLEAN;
            dfs_sb_dirty(fs);
            dfs_commit(fs);
        }
    }
    blk_flush(fs->bd);
    fs->readonly = true;            /* inodes still cached write nothing more */
    sb->readonly = true;
    dfs_unlock(fs);
    mutex_lock(&mounted_lock);
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++)
        if (mounted[i] == fs) mounted[i] = NULL;
    mutex_unlock(&mounted_lock);
    printk("dittofs: %s: unmounted\n", fs->bd->name);
}

static const struct super_ops dfs_sops = {
    .evict = dfs_evict,
    .sync = dfs_sync,
    .statfs = dfs_statfs,
    .put_super = dfs_put_super,
};

/* ---- mount ---- */

static bool layout_ok(const struct dfs_super *s, uint64_t dev_blocks)
{
    if (memcmp(s->magic, DFS_MAGIC, 8) || s->version != DFS_VERSION || s->block_size != DFS_BLOCK_SIZE)
        return false;
    if (s->crc != crc32c(0, s, offsetof(struct dfs_super, crc))) return false;
    if (s->block_count > dev_blocks || s->block_count > DFS_MAX_BLOCKS || s->block_count < 64) return false;
    if (s->journal_start != 1) return false;
    if (s->ibitmap_start != s->journal_start + s->journal_blocks) return false;
    if (s->bbitmap_start != s->ibitmap_start + s->ibitmap_blocks) return false;
    if (s->itable_start != s->bbitmap_start + s->bbitmap_blocks) return false;
    if (s->data_start != s->itable_start + s->itable_blocks) return false;
    if (s->data_start >= s->block_count) return false;
    if (s->ibitmap_blocks * DFS_BITS_PER_BLOCK < s->inode_count) return false;
    if (s->bbitmap_blocks * DFS_BITS_PER_BLOCK < s->block_count) return false;
    if ((uint64_t)s->inode_count > s->itable_blocks * DFS_INODES_PER_BLOCK) return false;
    if (s->root_ino != DFS_ROOT_INO || s->inode_count < DFS_FIRST_INO) return false;
    if (s->free_blocks > s->block_count || s->free_inodes > s->inode_count) return false;
    return true;
}

static int read_super(struct dfs_fs *fs)
{
    if (blk_rw(fs->bd, 0, BC_SECTORS, &fs->ds, false)) return -EIO;
    if (!layout_ok(&fs->ds, fs->bd->nsectors / BC_SECTORS)) return -EINVAL;
    return 0;
}

static void free_fs(struct dfs_fs *fs)
{
    kfree(fs->jbuf);
    kfree(fs->chunk);
    if (fs->pending) vfree(fs->pending);
    kfree(fs);
}

static int dfs_mount(const char *source, const void *data, uint32_t flags, struct super **out)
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
        if (mounted[i] && (mounted[i]->bd == bd)) { mutex_unlock(&mounted_lock); return -EBUSY; }
        if (!mounted[i] && slot < 0) slot = (int)i;
    }
    if (slot < 0) { mutex_unlock(&mounted_lock); return -EMFILE; }

    struct dfs_fs *fs = kzalloc(sizeof *fs);
    if (!fs) { mutex_unlock(&mounted_lock); return -ENOMEM; }
    fs->bd = bd;
    fs->readonly = (flags & 1) || bd->readonly;
    mutex_init(&fs->lock);
    deck_init(&fs->tx_meta);
    deck_init(&fs->tx_data);
    wait_queue_init(&fs->flush_wq);
    for (int i = 0; i < DFS_IHASH; i++) deck_init(&fs->ihash[i]);
    fs->jbuf = kmalloc(DFS_BLOCK_SIZE);
    fs->chunk = kmalloc(DFS_TAGS_PER_DESC * sizeof(struct buf *));
    if (!fs->jbuf || !fs->chunk) { r = -ENOMEM; goto fail; }

    bcache_forget_dev(bd);          /* nothing cached from before may survive */
    if ((r = read_super(fs))) {
        if (r == -EINVAL) printk("dittofs: %s: no DittoFS here (or a damaged superblock)\n", bd->name);
        goto fail;
    }
    fs->pending = vmalloc((fs->ds.block_count + 7) / 8);
    if (!fs->pending) { r = -ENOMEM; goto fail; }
    memset(fs->pending, 0, (fs->ds.block_count + 7) / 8);
    if ((r = dfs_journal_load(fs))) goto fail;
    bcache_forget_dev(bd);
    if ((r = read_super(fs))) goto fail;        /* replay may have rewritten it */
    if (fs->ds.state & DFS_STATE_ERRORS)
        printk("dittofs: %s: has errors from before; run fsck.dittofs\n", bd->name);

    struct super *sb = super_new("dittofs");
    if (!sb) { r = -ENOMEM; goto fail; }
    sb->priv = fs;
    sb->ops = &dfs_sops;
    sb->dev = bd->dev;
    sb->readonly = fs->readonly;
    sb->exact_blocks = true;
    fs->sb = sb;
    fs->bhint = fs->ds.data_start;
    fs->ihint = DFS_FIRST_INO;
    fs->last_commit = jiffies;

    dfs_lock(fs);
    int err = 0;
    struct inode *root = dfs_iget(fs, DFS_ROOT_INO, &err);
    if (!root || !S_ISDIR(root->mode)) {
        dfs_unlock(fs);
        printk("dittofs: %s: the root directory is damaged\n", bd->name);
        r = root ? -EINVAL : err;
        goto fail;
    }
    sb->root = root;
    bool was_clean = fs->ds.state & DFS_STATE_CLEAN;
    if (!fs->readonly) {
        r = dfs_orphans_process(fs);
        fs->ds.state &= ~(uint32_t)DFS_STATE_CLEAN;
        fs->ds.mount_count++;
        fs->ds.mount_time = dfs_now();
        dfs_sb_dirty(fs);
        if (!r) r = dfs_commit(fs);
    }
    dfs_unlock(fs);
    if (r) goto fail;
    if (!fs->readonly) fs->flusher = kthread_run(flusher, fs, "dittofs");
    mounted[slot] = fs;
    mutex_unlock(&mounted_lock);
    printk("dittofs: %s: mounted%s%s: %lu of %lu blocks free, %u of %u inodes free\n",
           bd->name, fs->readonly ? " read-only" : "", was_clean ? "" : " (not cleanly unmounted)",
           (unsigned long)fs->ds.free_blocks, (unsigned long)fs->ds.block_count,
           fs->ds.free_inodes, fs->ds.inode_count);
    *out = sb;
    return 0;

fail:
    mutex_unlock(&mounted_lock);
    free_fs(fs);                    /* a failed mount leaks its super and root inode, if any */
    return r;
}

/* /proc/ditto/dittofs */
void dfs_describe(struct sbuf *s);
void dfs_describe(struct sbuf *s)
{
    mutex_lock(&mounted_lock);
    sb_printf(s, "device  blocks     free       inodes   ifree    journal  commits  replayed  state\n");
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++) {
        struct dfs_fs *fs = mounted[i];
        if (!fs) continue;
        sb_printf(s, "%-7s %-10lu %-10lu %-8u %-8u %-8lu %-8lu %-9lu %s%s\n", fs->bd->name,
                  (unsigned long)fs->ds.block_count, (unsigned long)fs->ds.free_blocks,
                  fs->ds.inode_count, fs->ds.free_inodes, (unsigned long)fs->ds.journal_blocks,
                  (unsigned long)fs->commits, (unsigned long)fs->replayed,
                  fs->readonly ? "ro" : "rw", fs->errors ? ",errors" : "");
    }
    mutex_unlock(&mounted_lock);
}

static struct fs_type dfs_type = { .name = "dittofs", .mount = dfs_mount, .needs_device = true };

void dittofs_register(void);
void dittofs_register(void)
{
    fs_register(&dfs_type);
}
