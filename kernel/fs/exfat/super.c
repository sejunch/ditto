/*
 * super.c: mounting exFAT volumes, times, and writing changed blocks
 * back.
 *
 * The boot sector is checked against the boot region's checksum before
 * anything else is believed.  Changed blocks wait on a list and a kernel
 * thread writes them out every two seconds (exFAT lives on cards and
 * sticks that get pulled out), and at sync(2), fsync(2) and unmount.
 * While the volume is mounted read-write its VolumeDirty flag is set,
 * and PercentInUse is brought up to date at unmount; both are fields the
 * boot checksum leaves out, so only sector 0 changes.
 *
 * Times are kept as local time plus a UTC offset; Ditto writes UTC with
 * an offset of zero and reads any offset it finds.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <lib/string.h>

#define FLUSH_INTERVAL_MS 2000
#define VOL_DIRTY 0x0002
#define EX_ROOT_INO 1

void ex_lock(struct exfat_fs *fs) { mutex_lock(&fs->lock); }
void ex_unlock(struct exfat_fs *fs) { mutex_unlock(&fs->lock); }

void ex_error(struct exfat_fs *fs, const char *what, uint64_t n)
{
    printk("exfat: %s: error: %s %lu%s\n", fs->bd->name, what, (unsigned long)n,
           fs->readonly ? "" : "; now read-only, run fsck.exfat or chkdsk");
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

/* Bits 0-4 two-second units, 5-10 minutes, 11-15 hours, 16-20 day,
 * 21-24 month, 25-31 years since 1980 (FAT's date and time together). */
int64_t ex_time_decode(uint32_t ts, uint8_t ms10, uint8_t off, uint32_t *ns)
{
    unsigned y = 1980 + (ts >> 25), m = (ts >> 21) & 15, d = (ts >> 16) & 31;
    unsigned hh = (ts >> 11) & 31, mm = (ts >> 5) & 63, ss = (ts & 31) * 2;
    if (m < 1 || m > 12) m = 1;
    if (d < 1) d = 1;
    if (hh > 23) hh = 23;
    if (mm > 59) mm = 59;
    if (ss > 59) ss = 58;
    if (ms10 > 199) ms10 = 0;
    int64_t t = days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss + ms10 / 100;
    if (off & 0x80) {
        int q = off & 0x7F;
        if (q & 0x40) q -= 0x80;            /* seven-bit two's complement, in 15-minute steps */
        t -= (int64_t)q * 15 * 60;
    }
    if (ns) *ns = (uint32_t)(ms10 % 100) * 10000000u;
    return t;
}

void ex_time_encode(int64_t t, uint32_t ns, uint32_t *ts, uint8_t *ms10, uint8_t *off)
{
    int64_t lo = days_from_civil(1980, 1, 1) * 86400, hi = days_from_civil(2107, 12, 31) * 86400 + 86399;
    if (t < lo) { t = lo; ns = 0; }
    if (t > hi) { t = hi; ns = 0; }
    int64_t days = t / 86400, secs = t % 86400, y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    *ts = (uint32_t)(y - 1980) << 25 | m << 21 | d << 16 | (uint32_t)(secs / 3600) << 11 |
          (uint32_t)((secs / 60) % 60) << 5 | (uint32_t)((secs % 60) / 2);
    if (ms10) *ms10 = (uint8_t)((secs % 2) * 100 + ns / 10000000u);
    if (off) *off = 0x80;                    /* valid, UTC+0 */
}

void ex_time_now(uint32_t *ts, uint8_t *ms10, uint8_t *off)
{
    struct timespec_k now;
    clock_realtime(&now);
    ex_time_encode(now.sec, (uint32_t)now.nsec, ts, ms10, off);
}

/* ---- blocks ---- */

uint8_t *ex_map(struct exfat_fs *fs, uint64_t pos, bool read, struct buf **b)
{
    if (pos >= fs->bd->nsectors * SECTOR_SIZE) {
        ex_error(fs, "position past the end of the device", pos);
        return NULL;
    }
    *b = read ? bread(fs->bd, pos / BC_SIZE) : bget(fs->bd, pos / BC_SIZE);
    if (IS_ERR(*b)) return NULL;
    return (*b)->data + pos % BC_SIZE;
}

void ex_dirty(struct exfat_fs *fs, struct buf *b, const void *p, uint32_t len)
{
    bdirty_range(b, (uint32_t)((const uint8_t *)p - b->data), len);
    if (b->owner == fs) return;
    b->owner = fs;
    bhold(b);
    deck_push_back(&fs->dirty, &b->tx);
}

int ex_flush(struct exfat_fs *fs)
{
    int r = 0;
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
    struct exfat_fs *fs = arg;
    uint64_t last = jiffies;
    while (!fs->stopping) {
        prepare_to_wait(&fs->flush_wq, TASK_UNINTERRUPTIBLE);
        if (!fs->stopping) schedule_timeout(ms_to_ticks(500));
        finish_wait(&fs->flush_wq);
        if (fs->stopping) break;
        if (jiffies - last < ms_to_ticks(FLUSH_INTERVAL_MS) && !bcache_pressure()) continue;
        last = jiffies;
        ex_lock(fs);
        if (!deck_empty(&fs->dirty)) ex_flush(fs);
        ex_unlock(fs);
    }
    fs->flusher_done = true;
    task_exit(0);
}

/* VolumeFlags and PercentInUse in the main boot sector (the backup keeps
 * the values it was made with, as the specification allows). */
static int set_vol_state(struct exfat_fs *fs, bool dirty)
{
    struct buf *b;
    uint8_t *p = ex_map(fs, 0, true, &b);
    if (!p) return -EIO;
    uint16_t fl = (uint16_t)(p[106] | p[107] << 8);
    fl = dirty ? fl | VOL_DIRTY : fl & ~VOL_DIRTY;
    p[106] = (uint8_t)fl;
    p[107] = (uint8_t)(fl >> 8);
    ex_dirty(fs, b, p + 106, 2);
    if (!dirty && fs->clusters) {
        p[112] = (uint8_t)((uint64_t)(fs->clusters - fs->free_count) * 100 / fs->clusters);
        ex_dirty(fs, b, p + 112, 1);
    }
    brelse(b);
    return 0;
}

/* ---- super operations ---- */

static int ex_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files, uint64_t *ffree,
                     uint32_t *bsize)
{
    struct exfat_fs *fs = sb->priv;
    ex_lock(fs);
    *blocks = fs->clusters;
    *bfree = fs->free_count;
    *files = 0;
    *ffree = 0;
    *bsize = fs->cluster_size;
    ex_unlock(fs);
    return 0;
}

static int ex_sync(struct super *sb)
{
    struct exfat_fs *fs = sb->priv;
    ex_lock(fs);
    int r = ex_flush(fs);
    ex_unlock(fs);
    return r;
}

static struct mutex mounted_lock = MUTEX_INIT(mounted_lock);
static struct exfat_fs *mounted[16];

static void free_fs(struct exfat_fs *fs)
{
    while (!deck_empty(&fs->dirty)) {
        struct buf *b = deck_entry(deck_pop_front(&fs->dirty), struct buf, tx);
        b->owner = NULL;
        brelse(b);
    }
    kfree(fs->bitmap);
    kfree(fs->upcase);
    kfree(fs);
}

static void ex_put_super(struct super *sb)
{
    struct exfat_fs *fs = sb->priv;
    if (fs->flusher) {
        fs->stopping = true;
        wake_up(&fs->flush_wq);
        while (!fs->flusher_done) msleep(1);    /* sleeping: the flusher may run on another CPU */
    }
    ex_lock(fs);
    if (!fs->readonly && fs->was_clean) set_vol_state(fs, false);
    ex_flush(fs);
    fs->readonly = true;
    sb->readonly = true;
    /* Nothing writes any more, and names compare by ASCII without the table. */
    kfree(fs->bitmap);
    kfree(fs->upcase);
    fs->bitmap = NULL;
    fs->upcase = NULL;
    ex_unlock(fs);
    mutex_lock(&mounted_lock);
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++)
        if (mounted[i] == fs) mounted[i] = NULL;
    mutex_unlock(&mounted_lock);
    printk("exfat: %s: unmounted\n", fs->bd->name);
}

static const struct super_ops ex_sops = {
    .evict = ex_evict,
    .sync = ex_sync,
    .statfs = ex_statfs,
    .put_super = ex_put_super,
};

/* ---- mounting ---- */

static uint32_t boot_checksum(const uint8_t *region, uint32_t bytes)
{
    uint32_t c = 0;
    for (uint32_t i = 0; i < bytes; i++) {
        if (i == 106 || i == 107 || i == 112) continue;
        c = ((c & 1) ? 0x80000000u : 0) + (c >> 1) + region[i];
    }
    return c;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

/* The boot region (12 sectors) starting at sector `first`: checked, and
 * its boot sector copied to bs. */
static int check_region(struct exfat_fs *fs, uint32_t first, uint32_t shift, uint8_t *bs)
{
    uint32_t ss = 1u << shift;
    uint8_t *region = kmalloc(12 * ss);
    if (!region) return -ENOMEM;
    int r = 0;
    for (uint32_t i = 0; i < 12 * ss && !r; i += 512) {
        uint64_t pos = (uint64_t)first * ss + i;
        struct buf *b = bread(fs->bd, pos / BC_SIZE);
        if (IS_ERR(b)) { r = -EIO; break; }
        memcpy(region + i, b->data + pos % BC_SIZE, 512);
        brelse(b);
    }
    if (!r) {
        uint32_t sum = boot_checksum(region, 11 * ss);
        for (uint32_t i = 0; i < ss / 4; i++)
            if (rd32(region + 11 * ss + i * 4) != sum) { r = -EINVAL; break; }
    }
    if (!r) memcpy(bs, region, 512);
    kfree(region);
    return r;
}

static int read_boot(struct exfat_fs *fs)
{
    const char *dev = fs->bd->name;
    struct buf *b = bread(fs->bd, 0);
    if (IS_ERR(b)) return -EIO;
    uint8_t bs[512];
    memcpy(bs, b->data, 512);
    brelse(b);
    if (memcmp(bs + 3, "EXFAT   ", 8)) {
        printk("exfat: %s: no exFAT file system here\n", dev);
        return -EINVAL;
    }
    for (int i = 11; i < 64; i++)
        if (bs[i]) {
            printk("exfat: %s: bytes that must be zero are not (a FAT boot sector?)\n", dev);
            return -EINVAL;
        }
    uint32_t sshift = bs[108], cshift = bs[109];
    if (sshift < 9 || sshift > 12 || cshift > 25 - sshift) {
        printk("exfat: %s: sector or cluster size out of range\n", dev);
        return -EINVAL;
    }
    int r = check_region(fs, 0, sshift, bs);
    if (r == -EINVAL) {
        printk("exfat: %s: the boot region's checksum is wrong; trying the backup\n", dev);
        r = check_region(fs, 12, sshift, bs);
        if (r == -EINVAL) printk("exfat: %s: the backup boot region's checksum is wrong too\n", dev);
        if (!r) fs->readonly = true;        /* let fsck repair the main copy */
    }
    if (r) return r;
    uint64_t vol_len = rd64(bs + 72);
    uint32_t fat_off = rd32(bs + 80), fat_len = rd32(bs + 84), heap_off = rd32(bs + 88);
    uint32_t count = rd32(bs + 92), root = rd32(bs + 96);
    uint32_t nfats = bs[110];
    fs->vol_flags = (uint16_t)(bs[106] | bs[107] << 8);
    fs->sector_size = 1u << sshift;
    fs->cluster_size = 1u << (sshift + cshift);
    fs->fat_start = (uint64_t)fat_off << sshift;
    fs->heap_start = (uint64_t)heap_off << sshift;
    fs->clusters = count;
    fs->root_cluster = root;
    if (nfats < 1 || nfats > 2 || fat_off < 24 || heap_off < fat_off + (uint64_t)fat_len * nfats ||
        (uint64_t)fat_len << sshift < ((uint64_t)count + 2) * 4 || count < 1 || count > 0xFFFFFFF5u ||
        heap_off + ((uint64_t)count << cshift) > vol_len) {
        printk("exfat: %s: the boot sector's sizes do not add up\n", dev);
        return -EINVAL;
    }
    if ((vol_len << sshift) > fs->bd->nsectors * SECTOR_SIZE) {
        printk("exfat: %s: the file system is larger than the device\n", dev);
        return -EINVAL;
    }
    if (nfats == 2 && (fs->vol_flags & 1)) fs->fat_start += (uint64_t)fat_len << sshift;
    if (!ex_valid(fs, root)) {
        printk("exfat: %s: the root directory's cluster is out of range\n", dev);
        return -EINVAL;
    }
    return 0;
}

static int ex_mount(const char *source, const void *data, uint32_t flags, struct super **out)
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
    struct exfat_fs *fs = kzalloc(sizeof *fs);
    if (!fs) { mutex_unlock(&mounted_lock); return -ENOMEM; }
    fs->bd = bd;
    mutex_init(&fs->lock);
    deck_init(&fs->dirty);
    wait_queue_init(&fs->flush_wq);
    for (int i = 0; i < EX_IHASH; i++) deck_init(&fs->ihash[i]);
    bool ro = (flags & 1) || bd->readonly;
    bcache_forget_dev(bd);
    r = read_boot(fs);
    if (r) goto fail;
    bool forced_ro = fs->readonly;
    fs->readonly = true;            /* until the rest is known to be sound */

    struct super *sb = super_new("exfat");
    if (!sb) { r = -ENOMEM; goto fail; }
    sb->priv = fs;
    sb->ops = &ex_sops;
    sb->dev = bd->dev;
    sb->readonly = true;
    sb->exact_blocks = true;
    sb->fold_case = true;
    sb->no_owners = true;           /* everyone is the owner (perm.c) */
    fs->sb = sb;

    ex_lock(fs);
    int err = 0;
    struct inode *root = ex_root(fs, &err);
    if (!root) { ex_unlock(fs); r = err; goto fail_sb; }
    sb->root = root;
    if ((r = ex_dir_scan_root(fs)) || (r = ex_count_free(fs))) { ex_unlock(fs); goto fail_sb; }
    fs->was_clean = !(fs->vol_flags & VOL_DIRTY);
    if (forced_ro) ro = true;
    fs->readonly = ro;
    sb->readonly = ro;
    if (!ro) {
        set_vol_state(fs, true);
        r = ex_flush(fs);
    }
    ex_unlock(fs);
    if (r) goto fail_sb;
    if (!ro) fs->flusher = kthread_run(flusher, fs, "exfat");
    mounted[slot] = fs;
    mutex_unlock(&mounted_lock);
    printk("exfat: %s: mounted%s%s%s%s: %u-byte clusters, %u of %u free\n", bd->name,
           fs->label[0] ? " \"" : "", fs->label, fs->label[0] ? "\"" : "",
           ro ? " read-only" : fs->was_clean ? "" : " (not cleanly unmounted)", fs->cluster_size,
           fs->free_count, fs->clusters);
    *out = sb;
    return 0;

fail_sb:
    fs->readonly = true;
    if (sb->root) {
        struct inode *ri = sb->root;
        sb->root = NULL;
        ri->nlink = 0;              /* so that inode_put frees it */
        inode_put(ri);
    }
    kfree(sb);
fail:
    mutex_unlock(&mounted_lock);
    free_fs(fs);
    return r;
}

static struct fs_type exfat_type = { .name = "exfat", .mount = ex_mount, .needs_device = true };

void exfat_register(void);
void exfat_register(void) { fs_register(&exfat_type); }
