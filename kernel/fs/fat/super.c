/*
 * super.c: mounting FAT12/16/32 volumes, times, and writing changed
 * blocks back.
 *
 * Changed blocks wait on a list and a kernel thread writes them out
 * every two seconds (FAT is often on a stick that gets pulled out), and
 * at sync(2), fsync(2) and unmount.  While a FAT16 or FAT32 volume is
 * mounted read-write its "cleanly unmounted" bit is cleared, as Windows
 * does, so a crash shows up in chkdsk or fsck.fat.
 *
 * FAT keeps local times with no zone.  Ditto writes and reads them as
 * UTC, like Linux's default (tz=UTC).
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <lib/string.h>

#define FLUSH_INTERVAL_MS 2000

bool fat_clean_bit(struct fat_fs *fs);

void fat_lock(struct fat_fs *fs) { mutex_lock(&fs->lock); }
void fat_unlock(struct fat_fs *fs) { mutex_unlock(&fs->lock); }

void fat_error(struct fat_fs *fs, const char *what, uint64_t n)
{
    printk("fat: %s: error: %s %lu%s\n", fs->bd->name, what, (unsigned long)n,
           fs->readonly ? "" : "; now read-only, run fsck.fat or chkdsk");
    fs->readonly = true;
    if (fs->sb) fs->sb->readonly = true;
}

/* ---- times ---- */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int64_t)yoe + era * 400 + (*m <= 2);
}

int64_t fat_time_decode(uint16_t date, uint16_t time, uint8_t cs, uint32_t *ns)
{
    unsigned y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
    if (m < 1 || m > 12) m = 1;
    if (d < 1) d = 1;
    unsigned hh = time >> 11, mm = (time >> 5) & 63, ss = (time & 31) * 2;
    if (cs > 199) cs = 0;
    int64_t t = days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss + cs / 100;
    if (ns) *ns = (uint32_t)(cs % 100) * 10000000u;
    return t;
}

void fat_time_encode(int64_t t, uint32_t ns, uint16_t *date, uint16_t *time, uint8_t *cs)
{
    int64_t lo = days_from_civil(1980, 1, 1) * 86400, hi = days_from_civil(2107, 12, 31) * 86400 + 86399;
    if (t < lo) { t = lo; ns = 0; }
    if (t > hi) { t = hi; ns = 0; }
    int64_t days = t / 86400, secs = t % 86400, y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    *date = (uint16_t)((y - 1980) << 9 | m << 5 | d);
    *time = (uint16_t)((secs / 3600) << 11 | ((secs / 60) % 60) << 5 | (secs % 60) / 2);
    if (cs) *cs = (uint8_t)((secs % 2) * 100 + ns / 10000000u);
}

void fat_time_now(uint16_t *date, uint16_t *time, uint8_t *cs)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    fat_time_encode(ts.sec, (uint32_t)ts.nsec, date, time, cs);
}

/* ---- blocks ---- */

uint8_t *fat_map(struct fat_fs *fs, uint64_t pos, bool read, struct buf **b)
{
    if (pos >= fs->bd->nsectors * SECTOR_SIZE) {
        fat_error(fs, "position past the end of the device", pos);
        return NULL;
    }
    *b = read ? bread(fs->bd, pos / BC_SIZE) : bget(fs->bd, pos / BC_SIZE);
    if (IS_ERR(*b)) return NULL;
    return (*b)->data + pos % BC_SIZE;
}

void fat_dirty(struct fat_fs *fs, struct buf *b, const void *p, uint32_t len)
{
    bdirty_range(b, (uint32_t)((const uint8_t *)p - b->data), len);
    if (b->owner == fs) return;
    b->owner = fs;
    bhold(b);
    deck_push_back(&fs->dirty, &b->tx);
}

static int write_fsinfo(struct fat_fs *fs)
{
    if (!fs->fsinfo_dirty || !fs->fsinfo_pos) {
        fs->fsinfo_dirty = false;
        return 0;
    }
    struct buf *b;
    struct fat_fsinfo *fi = (struct fat_fsinfo *)fat_map(fs, fs->fsinfo_pos, true, &b);
    if (!fi) return -EIO;
    if (fi->lead_sig == FSINFO_LEAD && fi->struct_sig == FSINFO_STRUC) {
        fi->free_count = fs->free_count;
        fi->next_free = fs->next_free;
        fat_dirty(fs, b, fi, sizeof *fi);
    }
    brelse(b);
    fs->fsinfo_dirty = false;
    return 0;
}

int fat_flush(struct fat_fs *fs)
{
    int r = write_fsinfo(fs);
    while (!deck_empty(&fs->dirty)) {
        struct buf *b = deck_entry(deck_pop_front(&fs->dirty), struct buf, tx);
        if ((b->flags & B_DIRTY) && bwrite(b) && !r) r = -EIO;
        b->owner = NULL;
        brelse(b);
    }
    if (blk_flush(fs->bd) && !r) r = -EIO;
    return r;
}

static void flusher(void *arg)
{
    struct fat_fs *fs = arg;
    uint64_t last = jiffies;
    while (!fs->stopping) {
        prepare_to_wait(&fs->flush_wq, TASK_UNINTERRUPTIBLE);
        if (!fs->stopping) schedule_timeout(ms_to_ticks(500));
        finish_wait(&fs->flush_wq);
        if (fs->stopping) break;
        if (jiffies - last < ms_to_ticks(FLUSH_INTERVAL_MS) && !bcache_pressure()) continue;
        last = jiffies;
        fat_lock(fs);
        if (!deck_empty(&fs->dirty) || fs->fsinfo_dirty) fat_flush(fs);
        fat_unlock(fs);
    }
    fs->flusher_done = true;
    task_exit(0);
}

/* ---- super operations ---- */

static int fat_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                      uint64_t *ffree, uint32_t *bsize)
{
    struct fat_fs *fs = sb->priv;
    fat_lock(fs);
    if (fs->free_count == UINT32_MAX) fat_count_free(fs);
    *blocks = fs->clusters;
    *bfree = fs->free_count == UINT32_MAX ? 0 : fs->free_count;
    *files = 0;
    *ffree = 0;
    *bsize = fs->cluster_size;
    fat_unlock(fs);
    return 0;
}

static int fat_sync(struct super *sb)
{
    struct fat_fs *fs = sb->priv;
    fat_lock(fs);
    int r = fat_flush(fs);
    fat_unlock(fs);
    return r;
}

static struct mutex mounted_lock = MUTEX_INIT(mounted_lock);
static struct fat_fs *mounted[16];

static void fat_put_super(struct super *sb)
{
    struct fat_fs *fs = sb->priv;
    if (fs->flusher) {
        fs->stopping = true;
        wake_up(&fs->flush_wq);
        while (!fs->flusher_done) msleep(1);    /* sleeping: the flusher may run on another CPU */
    }
    fat_lock(fs);
    if (!fs->readonly && fs->was_clean) fat_set_clean(fs, true);
    fat_flush(fs);
    fs->readonly = true;
    sb->readonly = true;
    fat_unlock(fs);
    mutex_lock(&mounted_lock);
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++)
        if (mounted[i] == fs) mounted[i] = NULL;
    mutex_unlock(&mounted_lock);
    printk("fat: %s: unmounted\n", fs->bd->name);
}

static const struct super_ops fat_sops = {
    .evict = fat_evict,
    .sync = fat_sync,
    .statfs = fat_statfs,
    .put_super = fat_put_super,
};

/* ---- mounting ---- */

static bool pow2(uint32_t v) { return v && !(v & (v - 1)); }

static void copy_label(char out[12], const char in[11])
{
    memcpy(out, in, 11);
    out[11] = 0;
    for (int i = 10; i >= 0 && (out[i] == ' ' || out[i] == 0); i--) out[i] = 0;
    if (!strcmp(out, "NO NAME")) out[0] = 0;
}

static int read_bpb(struct fat_fs *fs, bool quiet)
{
    struct buf *b = bread(fs->bd, 0);
    if (IS_ERR(b)) return -EIO;
    struct fat_bpb bpb;
    memcpy(&bpb, b->data, sizeof bpb);
    bool sig = b->data[510] == 0x55 && b->data[511] == 0xAA;
    brelse(b);
    uint32_t bps = bpb.bytes_per_sector, spc = bpb.sectors_per_cluster;
    if (!(bpb.jump[0] == 0xEB || bpb.jump[0] == 0xE9 || sig) || !pow2(bps) || bps < 512 || bps > 4096 ||
        !pow2(spc) || bps * spc > 65536 * 2 || !bpb.reserved_sectors || !bpb.fats || bpb.fats > 4 ||
        (bpb.media != 0xF0 && bpb.media < 0xF8)) {
        if (!quiet) printk("fat: %s: no FAT file system here\n", fs->bd->name);
        return -EINVAL;
    }
    uint32_t fat_size = bpb.fat_size16 ? bpb.fat_size16 : bpb.f32.fat_size32;
    uint64_t total = bpb.total_sectors16 ? bpb.total_sectors16 : bpb.total_sectors32;
    uint32_t root_sectors = ((uint32_t)bpb.root_entries * 32 + bps - 1) / bps;
    uint64_t data_sector = bpb.reserved_sectors + (uint64_t)bpb.fats * fat_size + root_sectors;
    if (!fat_size || total <= data_sector) {
        if (!quiet) printk("fat: %s: the boot sector's sizes do not add up\n", fs->bd->name);
        return -EINVAL;
    }
    if (total * bps > fs->bd->nsectors * SECTOR_SIZE) {
        printk("fat: %s: the file system is larger than the device\n", fs->bd->name);
        return -EINVAL;
    }
    fs->bps = bps;
    fs->cluster_size = bps * spc;
    fs->fats = bpb.fats;
    fs->fat_start = (uint64_t)bpb.reserved_sectors * bps;
    fs->fat_bytes = (uint64_t)fat_size * bps;
    fs->root_start = fs->fat_start + fs->fat_bytes * bpb.fats;
    fs->root_entries = bpb.root_entries;
    fs->data_start = data_sector * bps;
    uint64_t clusters = (total - data_sector) / spc;
    fs->mirror = true;
    if (bpb.fat_size16 == 0) {
        if (bpb.root_entries) return -EINVAL;
        fs->bits = 32;
        fs->root_cluster = bpb.f32.root_cluster;
        if (bpb.f32.ext_flags & 0x80) {
            fs->mirror = false;
            fs->active_fat = bpb.f32.ext_flags & 0x0F;
            if (fs->active_fat >= fs->fats) return -EINVAL;
        }
        if (bpb.f32.fsinfo_sector && bpb.f32.fsinfo_sector != 0xFFFF &&
            bpb.f32.fsinfo_sector < bpb.reserved_sectors)
            fs->fsinfo_pos = (uint64_t)bpb.f32.fsinfo_sector * bps;
        fs->serial = bpb.f32.boot_sig == 0x29 ? bpb.f32.serial : 0;
        if (bpb.f32.boot_sig == 0x29) copy_label(fs->label, bpb.f32.label);
    } else {
        fs->bits = clusters < 4085 ? 12 : 16;
        fs->serial = bpb.f16.boot_sig == 0x29 ? bpb.f16.serial : 0;
        if (bpb.f16.boot_sig == 0x29) copy_label(fs->label, bpb.f16.label);
    }
    /* The table may be shorter than the data area needs: then the clusters it can't name are unused. */
    uint64_t fit = fs->bits == 12 ? fs->fat_bytes * 2 / 3 : fs->fat_bytes * 8 / fs->bits;
    if (fit < 2) return -EINVAL;
    if (clusters > fit - 2) clusters = fit - 2;
    if (clusters > (fs->bits == 32 ? 0x0FFFFFF5u : fs->bits == 16 ? 0xFFF5u : 0xFF5u)) return -EINVAL;
    fs->clusters = (uint32_t)clusters;
    if (fs->bits == 32 && !fat_valid(fs, fs->root_cluster)) {
        printk("fat: %s: the root directory's cluster is out of range\n", fs->bd->name);
        return -EINVAL;
    }
    fs->free_count = UINT32_MAX;
    fs->next_free = 2;
    if (fs->fsinfo_pos) {
        struct fat_fsinfo *fi = (struct fat_fsinfo *)fat_map(fs, fs->fsinfo_pos, true, &b);
        if (!fi) return -EIO;
        if (fi->lead_sig == FSINFO_LEAD && fi->struct_sig == FSINFO_STRUC) {
            if (fi->free_count <= fs->clusters) fs->free_count = fi->free_count;
            if (fat_valid(fs, fi->next_free)) fs->next_free = fi->next_free;
        } else {
            fs->fsinfo_pos = 0;
        }
        brelse(b);
    }
    return 0;
}

static void free_fs(struct fat_fs *fs)
{
    while (!deck_empty(&fs->dirty)) {
        struct buf *b = deck_entry(deck_pop_front(&fs->dirty), struct buf, tx);
        b->owner = NULL;
        brelse(b);
    }
    kfree(fs);
}

static int fat_mount(const char *source, const void *data, uint32_t flags, struct super **out)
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
    struct fat_fs *fs = kzalloc(sizeof *fs);
    if (!fs) { mutex_unlock(&mounted_lock); return -ENOMEM; }
    fs->bd = bd;
    mutex_init(&fs->lock);
    deck_init(&fs->dirty);
    wait_queue_init(&fs->flush_wq);
    for (int i = 0; i < FAT_IHASH; i++) deck_init(&fs->ihash[i]);
    bool ro = (flags & 1) || bd->readonly;
    bcache_forget_dev(bd);
    fs->readonly = true;            /* until it is known to be sound */
    r = read_bpb(fs, false);
    if (r) goto fail;
    if (fs->bits != 32 || fs->free_count == UINT32_MAX) {
        if ((r = fat_count_free(fs))) goto fail;
    }
    fs->was_clean = fat_clean_bit(fs);
    fs->readonly = ro;

    struct super *sb = super_new("vfat");
    if (!sb) { r = -ENOMEM; goto fail; }
    sb->priv = fs;
    sb->ops = &fat_sops;
    sb->dev = bd->dev;
    sb->readonly = ro;
    sb->exact_blocks = true;
    sb->fold_case = true;
    sb->no_owners = true;           /* everyone is the owner (perm.c) */
    fs->sb = sb;

    fat_lock(fs);
    int err = 0;
    struct inode *root = fat_root(fs, &err);
    if (!root) {
        fat_unlock(fs);
        r = err;
        goto fail;
    }
    sb->root = root;
    if (!ro) {
        fat_set_clean(fs, false);
        r = fat_flush(fs);
    }
    fat_unlock(fs);
    if (r) goto fail;
    if (!ro) fs->flusher = kthread_run(flusher, fs, "fat");
    mounted[slot] = fs;
    mutex_unlock(&mounted_lock);
    printk("fat: %s: mounted FAT%d%s%s%s%s: %u-byte clusters, %u of %u free\n", bd->name, fs->bits,
           fs->label[0] ? " \"" : "", fs->label, fs->label[0] ? "\"" : "",
           ro ? " read-only" : fs->was_clean ? "" : " (not cleanly unmounted)",
           fs->cluster_size, fs->free_count, fs->clusters);
    *out = sb;
    return 0;

fail:
    mutex_unlock(&mounted_lock);
    free_fs(fs);
    return r;
}

/* "vfat" is the usual name; "msdos" and "fat" answer too (always with
 * long names, which only matters for names an old DOS can't hold). */
static struct fs_type vfat_type = { .name = "vfat", .mount = fat_mount, .needs_device = true };
static struct fs_type msdos_type = { .name = "msdos", .mount = fat_mount, .needs_device = true };
static struct fs_type fat_type = { .name = "fat", .mount = fat_mount, .needs_device = true };

void fat_register(void);
void fat_register(void)
{
    fs_register(&vfat_type);
    fs_register(&msdos_type);
    fs_register(&fat_type);
}
