/*
 * super.c: mounting NTFS volumes: the boot sector (or its backup), the
 * MFT's own run list (or its mirror, when record 0 is damaged), $Volume,
 * $UpCase, and free space from $Bitmap.
 *
 * Mounts are always read-only: Ditto doesn't replay or write $LogFile,
 * so writing could leave a volume Windows would have to repair.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/format.h>
#include <lib/string.h>

#include <stdarg.h>

void ntfs_error(struct ntfs_fs *fs, const char *fmt, ...)
{
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    printk("ntfs: %s: error: %s; run chkdsk on Windows\n", fs->bd->name, msg);
}

int ntfs_read_bytes(struct ntfs_fs *fs, uint64_t pos, void *dst, uint32_t len)
{
    uint8_t *out = dst;
    while (len) {
        uint64_t blk = pos / BC_SIZE;
        uint32_t off = (uint32_t)(pos % BC_SIZE);
        uint32_t n = MIN(len, BC_SIZE - off);
        if ((pos + n + SECTOR_SIZE - 1) / SECTOR_SIZE > fs->bd->nsectors) {
            ntfs_error(fs, "a read at byte %lu runs past the end of the device", (unsigned long)pos);
            return -EIO;
        }
        struct buf *b = bread(fs->bd, blk);
        if (IS_ERR(b)) return (int)PTR_ERR(b);
        memcpy(out, b->data + off, n);
        brelse(b);
        out += n;
        pos += n;
        len -= n;
    }
    return 0;
}

/* 100-nanosecond intervals since 1601 to Unix time. */
int64_t ntfs_time(uint64_t t, uint32_t *ns)
{
    int64_t s = (int64_t)(t / 10000000) - 11644473600ll;
    if (ns) *ns = (uint32_t)(t % 10000000) * 100;
    return s;
}

/* ---- super operations ---- */

static int add_unnamed_data(struct ntfs_fs *fs, const uint8_t *a, uint32_t len, void *ctx)
{
    struct ntfs_stream *s = ctx;
    if (!ntfs_attr_is(a, AT_DATA, "")) return 0;
    return ntfs_stream_add(fs, s, a, len, 0);
}

static int ntfs_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                       uint64_t *ffree, uint32_t *bsize)
{
    struct ntfs_fs *fs = sb->priv;
    mutex_lock(&fs->lock);
    if (!fs->free_known) {
        struct ntfs_stream bm = { 0 };
        uint8_t *buf = kmalloc(BC_SIZE);
        int r = buf ? ntfs_each_attr(fs, 6, add_unnamed_data, &bm, NULL) : -ENOMEM;
        uint64_t used = 0;
        for (uint64_t pos = 0; !r && pos * 8 < fs->clusters; pos += BC_SIZE) {
            uint32_t n = (uint32_t)MIN((uint64_t)BC_SIZE, (fs->clusters + 7) / 8 - pos);
            if ((r = ntfs_stream_read(fs, &bm, pos, buf, n))) break;
            for (uint32_t i = 0; i < n; i++) {
                uint8_t v = buf[i];
                uint64_t first = (pos + i) * 8;
                if (first + 8 > fs->clusters) v &= (uint8_t)((1u << (fs->clusters - first)) - 1);
                used += (uint64_t)__builtin_popcount(v);
            }
        }
        if (!r) {
            fs->free = fs->clusters - MIN(used, fs->clusters);
            fs->free_known = true;
        }
        ntfs_stream_free(&bm);
        kfree(buf);
    }
    mutex_unlock(&fs->lock);
    *blocks = fs->clusters;
    *bfree = fs->free_known ? fs->free : 0;
    *files = fs->nrecords;
    *ffree = 0;
    *bsize = fs->cs;
    return 0;
}

static struct mutex mounted_lock = MUTEX_INIT(mounted_lock);
static struct ntfs_fs *mounted[16];

static void ntfs_put_super(struct super *sb)
{
    struct ntfs_fs *fs = sb->priv;
    mutex_lock(&mounted_lock);
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++)
        if (mounted[i] == fs) mounted[i] = NULL;
    mutex_unlock(&mounted_lock);
    printk("ntfs: %s: unmounted\n", fs->bd->name);
}

static const struct super_ops ntfs_sops = {
    .statfs = ntfs_statfs,
    .put_super = ntfs_put_super,
};

/* ---- the boot sector ---- */

static int log2_exact(uint64_t v)
{
    if (!v || (v & (v - 1))) return -1;
    return __builtin_ctzll(v);
}

/* Sizes given as clusters when positive, as a power of two when negative. */
static uint64_t size_field(int8_t f, uint32_t cs)
{
    if (f > 0) return (uint64_t)f * cs;
    if (f < -31 || f == 0) return 0;
    return 1ull << -f;
}

static int parse_boot(struct ntfs_fs *fs, const uint8_t *b, bool quiet)
{
    const char *why = NULL;
    if (memcmp(b + 3, "NTFS    ", 8) != 0) why = "no NTFS signature";
    else if (b[510] != 0x55 || b[511] != 0xAA) why = "no boot signature";
    else {
        fs->bps = nt16(b + 11);
        uint32_t spc = b[13];
        if (spc > 0x80) spc = spc >= 256 - 31 ? 1u << (256 - spc) : 0;
        if (log2_exact(fs->bps) < 9 || fs->bps > 4096) why = "bad sector size";
        else if (log2_exact(spc) < 0) why = "bad cluster size";
        else {
            fs->cs = fs->bps * spc;
            uint64_t sectors = nt64(b + 40);
            fs->clusters = sectors / spc;
            fs->mft_lcn = nt64(b + 48);
            fs->mirr_lcn = nt64(b + 56);
            uint64_t rec = size_field((int8_t)b[64], fs->cs);
            uint64_t idx = size_field((int8_t)b[68], fs->cs);
            if (fs->cs > 2 * 1024 * 1024) why = "clusters bigger than 2 MiB";
            else if (log2_exact(rec) < 9 || rec > 4096 || rec < fs->bps) why = "bad MFT record size";
            else if (log2_exact(idx) < 9 || idx > 65536) why = "bad index block size";
            else if (!fs->clusters || fs->mft_lcn >= fs->clusters || fs->mirr_lcn >= fs->clusters)
                why = "the MFT lies outside the volume";
            else {
                fs->rec_size = (uint32_t)rec;
                fs->idx_size = (uint32_t)idx;
            }
        }
    }
    if (why && !quiet) printk("ntfs: %s: %s\n", fs->bd->name, why);
    return why ? -EINVAL : 0;
}

static int read_boot(struct ntfs_fs *fs)
{
    uint8_t *b = kmalloc(512);
    if (!b) return -ENOMEM;
    int r = ntfs_read_bytes(fs, 0, b, 512);
    if (!r) r = parse_boot(fs, b, false);
    if (r == -EINVAL && memcmp(b + 3, "NTFS    ", 8) == 0 && fs->bd->nsectors > 1) {
        /* The backup lies in the volume's last sector, past its clusters. */
        if (ntfs_read_bytes(fs, (fs->bd->nsectors - 1) * SECTOR_SIZE, b, 512) == 0 &&
            parse_boot(fs, b, true) == 0) {
            printk("ntfs: %s: the boot sector is damaged; using its backup\n", fs->bd->name);
            r = 0;
        }
    }
    kfree(b);
    return r;
}

/* ---- the MFT ---- */

/* Take $MFT's $DATA from a copy of record 0 at byte pos. */
static int mft_from(struct ntfs_fs *fs, uint64_t pos, const char *where)
{
    uint8_t *b = kmalloc(fs->rec_size);
    if (!b) return -ENOMEM;
    int r = ntfs_read_bytes(fs, pos, b, fs->rec_size);
    if (!r) r = ntfs_fixup(fs, b, fs->rec_size, "FILE", where, 0);
    uint32_t off = 0, len;
    const uint8_t *a;
    bool has_list = false;
    if (!r) {
        uint32_t used = nt32(b + 24), first = nt16(b + 20);
        if (used > fs->rec_size || first < 42 || first + 8 > used) r = -EIO;
    }
    while (!r && (a = ntfs_attr_next(fs, b, &off, &len, &r))) {
        if (nt32(a) == AT_ATTRIBUTE_LIST) has_list = true;
        if (ntfs_attr_is(a, AT_DATA, "") && a[8] && nt64(a + 16) == 0)
            r = ntfs_stream_add(fs, &fs->mft, a, len, 0);
    }
    kfree(b);
    if (!r && !fs->mft.present) r = -EIO;
    if (r) {
        ntfs_stream_free(&fs->mft);
        return r;
    }
    fs->nrecords = fs->mft.size / fs->rec_size;
    if (has_list) {
        /* $MFT is so fragmented its runs spill into extension records:
         * read them through the runs found so far. */
        struct ntfs_stream full = { 0 };
        r = ntfs_each_attr(fs, 0, add_unnamed_data, &full, NULL);
        if (r) {
            ntfs_stream_free(&full);
            return r;
        }
        ntfs_stream_free(&fs->mft);
        fs->mft = full;
        fs->nrecords = fs->mft.size / fs->rec_size;
    }
    return 0;
}

static int load_mft(struct ntfs_fs *fs)
{
    int r = mft_from(fs, fs->mft_lcn * fs->cs, "MFT record");
    if (r == 0) return 0;
    printk("ntfs: %s: the MFT's first record is damaged; trying $MFTMirr\n", fs->bd->name);
    r = mft_from(fs, fs->mirr_lcn * fs->cs, "$MFTMirr record");
    if (r) printk("ntfs: %s: $MFTMirr is damaged too\n", fs->bd->name);
    return r;
}

/* ---- $Volume and $UpCase ---- */

struct volinfo {
    struct ntfs_fs *fs;
};

static int volume_attr(struct ntfs_fs *fs, const uint8_t *a, uint32_t len, void *ctx)
{
    (void)len;
    (void)ctx;
    if (a[8]) return 0;
    const uint8_t *v = a + nt16(a + 20);
    uint32_t vlen = nt32(a + 16);
    if (nt32(a) == AT_VOLUME_NAME)
        ntfs_name_utf8(v, (int)MIN(vlen / 2, 128u), fs->label, sizeof fs->label);
    else if (nt32(a) == AT_VOLUME_INFORMATION && vlen >= 12) {
        fs->major = v[8];
        fs->minor = v[9];
        fs->vflags = nt16(v + 10);
    }
    return 0;
}

static void load_upcase(struct ntfs_fs *fs)
{
    struct ntfs_stream s = { 0 };
    int r = ntfs_each_attr(fs, 10, add_unnamed_data, &s, NULL);
    if (!r && s.present && s.size >= 256 && s.size <= 131072 && !(s.size & 1)) {
        fs->upcase = kmalloc(s.size);
        if (fs->upcase && ntfs_stream_read(fs, &s, 0, fs->upcase, (uint32_t)s.size) == 0) {
            fs->upcase_len = (uint32_t)(s.size / 2);
            for (uint32_t i = 0; i < fs->upcase_len; i++)
                fs->upcase[i] = nt16((uint8_t *)&fs->upcase[i]);
        } else {
            kfree(fs->upcase);
            fs->upcase = NULL;
        }
    }
    if (!fs->upcase)
        printk("ntfs: %s: $UpCase can't be read; names match without regard to ASCII case only\n",
               fs->bd->name);
    ntfs_stream_free(&s);
}

static int ntfs_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    (void)data;
    (void)flags;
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
    struct ntfs_fs *fs = kzalloc(sizeof *fs);
    if (!fs) { mutex_unlock(&mounted_lock); return -ENOMEM; }
    fs->bd = bd;
    mutex_init(&fs->lock);
    for (int i = 0; i < NTFS_IHASH; i++) deck_init(&fs->ihash[i]);
    bcache_forget_dev(bd);
    struct super *sb = NULL;
    if ((r = read_boot(fs))) goto fail;
    if ((uint64_t)fs->clusters * fs->cs / SECTOR_SIZE > bd->nsectors)
        printk("ntfs: %s: the volume says it is %lu MB but the device holds %lu MB; "
               "reads past the end will fail\n", bd->name,
               (unsigned long)(fs->clusters * fs->cs >> 20),
               (unsigned long)(bd->nsectors * SECTOR_SIZE >> 20));
    mutex_lock(&fs->lock);
    r = load_mft(fs);
    if (!r) {
        r = ntfs_each_attr(fs, 3, volume_attr, NULL, NULL);
        if (r) printk("ntfs: %s: $Volume can't be read\n", bd->name);
        r = 0;
        load_upcase(fs);
    }
    mutex_unlock(&fs->lock);
    if (r) goto fail;

    sb = super_new("ntfs");
    if (!sb) { r = -ENOMEM; goto fail; }
    sb->priv = fs;
    sb->ops = &ntfs_sops;
    sb->dev = bd->dev;
    sb->readonly = true;
    sb->exact_blocks = true;
    sb->fold_case = true;
    sb->no_owners = true;           /* everyone is the owner (perm.c) */
    fs->sb = sb;
    mutex_lock(&fs->lock);
    int err = 0;
    struct inode *root = ntfs_iget(fs, NTFS_ROOT, NTFS_ROOT, &err);
    mutex_unlock(&fs->lock);
    if (!root || !S_ISDIR(root->mode)) {
        printk("ntfs: %s: the root directory can't be read\n", bd->name);
        r = err ? err : -EIO;
        goto fail;
    }
    sb->root = root;
    mounted[slot] = fs;
    mutex_unlock(&mounted_lock);
    printk("ntfs: %s: mounted%s%s%s read-only, NTFS %u.%u, %u-byte clusters, %lu MB\n", bd->name,
           fs->label[0] ? " \"" : "", fs->label, fs->label[0] ? "\"" : "", fs->major, fs->minor,
           fs->cs, (unsigned long)(fs->clusters * fs->cs >> 20));
    if (fs->vflags & 0x0001)
        printk("ntfs: %s: Windows didn't shut this volume down cleanly (Fast Startup or "
               "hibernation?); showing it as it is on disk, recent changes may be missing\n",
               bd->name);
    *out = sb;
    return 0;

fail:
    mutex_unlock(&mounted_lock);
    /* Inodes made before a failure stay with the super, never freed (as
     * other drivers do); the rest goes. */
    if (!sb) {
        ntfs_stream_free(&fs->mft);
        kfree(fs->upcase);
        kfree(fs);
    }
    return r;
}

static struct fs_type ntfs_type = { .name = "ntfs", .mount = ntfs_mount, .needs_device = true };
static struct fs_type ntfs3_type = { .name = "ntfs3", .mount = ntfs_mount, .needs_device = true };

void ntfs_register(void);
void ntfs_register(void)
{
    fs_register(&ntfs_type);
    fs_register(&ntfs3_type);
}
