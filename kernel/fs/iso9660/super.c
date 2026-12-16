/*
 * super.c: mounting ISO 9660 volumes: the volume descriptors, the choice
 * between Rock Ridge, Joliet and plain names, and reading bytes.
 *
 * The volume is read-only: a read-write mount comes back read-only, as
 * on Linux.  Only the first session of a multi-session disc is read.
 *
 * SPDX-License-Identifier: MIT
 */
#include "iso.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>

/* ---- bytes ---- */

int iso_read(struct iso_fs *fs, uint64_t pos, void *dst, uint32_t len)
{
    uint8_t *out = dst;
    while (len) {
        uint64_t blk = pos / BC_SIZE;
        uint32_t off = (uint32_t)(pos % BC_SIZE);
        uint32_t n = MIN(len, BC_SIZE - off);
        if ((pos + n + SECTOR_SIZE - 1) / SECTOR_SIZE > fs->bd->nsectors) return -EIO;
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

static int64_t civil(int64_t y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s,
                     int8_t gmtoff)
{
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    int64_t t = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
    if (gmtoff >= -48 && gmtoff <= 52) t -= (int64_t)gmtoff * 15 * 60;
    return t;
}

/* Directory records: years since 1900, month, day, hour, minute, second,
 * offset from UTC in 15-minute steps. */
int64_t iso_time7(const uint8_t *t)
{
    return civil(1900 + t[0], t[1], t[2], t[3], t[4], t[5], (int8_t)t[6]);
}

static unsigned digits(const uint8_t *p, int n)
{
    unsigned v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return 0;
        v = v * 10 + (p[i] - '0');
    }
    return v;
}

/* Volume descriptors and Rock Ridge long form: "YYYYMMDDHHMMSScc" + offset. */
int64_t iso_time17(const uint8_t *t)
{
    unsigned y = digits(t, 4);
    if (!y) return 0;
    return civil(y, digits(t + 4, 2), digits(t + 6, 2), digits(t + 8, 2), digits(t + 10, 2),
                 digits(t + 12, 2), (int8_t)t[16]);
}

/* ---- super operations ---- */

static int iso_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                      uint64_t *ffree, uint32_t *bsize)
{
    struct iso_fs *fs = sb->priv;
    *blocks = fs->blocks;
    *bfree = 0;
    *files = 0;
    *ffree = 0;
    *bsize = fs->lbs;
    return 0;
}

static struct mutex mounted_lock = MUTEX_INIT(mounted_lock);
static struct iso_fs *mounted[16];

static void iso_put_super(struct super *sb)
{
    struct iso_fs *fs = sb->priv;
    mutex_lock(&mounted_lock);
    for (size_t i = 0; i < ARRAY_SIZE(mounted); i++)
        if (mounted[i] == fs) mounted[i] = NULL;
    mutex_unlock(&mounted_lock);
    printk("iso9660: %s: unmounted\n", fs->bd->name);
}

static const struct super_ops iso_sops = {
    .statfs = iso_statfs,
    .put_super = iso_put_super,
};

/* ---- volume descriptors ---- */

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void label_ascii(char *out, size_t cap, const uint8_t *in, int n)
{
    int len = n;
    while (len && (in[len - 1] == ' ' || in[len - 1] == 0)) len--;
    int j = 0;
    for (int i = 0; i < len && (size_t)j + 1 < cap; i++)
        out[j++] = (char)(in[i] >= 0x20 && in[i] < 0x7F ? in[i] : '_');
    out[j] = 0;
}

static void label_ucs2(char *out, size_t cap, const uint8_t *in, int n)
{
    size_t j = 0;
    for (int i = 0; i + 1 < n; i += 2) {
        uint32_t c = (uint32_t)in[i] << 8 | in[i + 1];
        if (!c) break;
        char tmp[4];
        size_t k = 0;
        if (c < 0x80) tmp[k++] = (char)c;
        else if (c < 0x800) { tmp[k++] = (char)(0xC0 | c >> 6); tmp[k++] = (char)(0x80 | (c & 63)); }
        else {
            tmp[k++] = (char)(0xE0 | c >> 12);
            tmp[k++] = (char)(0x80 | ((c >> 6) & 63));
            tmp[k++] = (char)(0x80 | (c & 63));
        }
        if (j + k + 1 > cap) break;
        memcpy(out + j, tmp, k);
        j += k;
    }
    while (j && out[j - 1] == ' ') j--;
    out[j] = 0;
}

static int read_descriptors(struct iso_fs *fs)
{
    uint8_t *vd = kmalloc(2048);
    if (!vd) return -ENOMEM;
    bool have_pvd = false;
    uint32_t pvd_root = 0, pvd_rsize = 0, svd_root = 0, svd_rsize = 0;
    char pvd_label[64] = "", svd_label[64] = "";
    int r = -EINVAL;
    for (uint32_t i = 16; i < 16 + 64; i++) {
        if (iso_read(fs, (uint64_t)i * 2048, vd, 2048)) { r = -EIO; break; }
        if (memcmp(vd + 1, "CD001", 5) != 0) break;
        if (vd[0] == 255) break;
        if (vd[0] == 1 && !have_pvd) {
            have_pvd = true;
            fs->blocks = le32(vd + 80);
            fs->lbs = le16(vd + 128);
            pvd_root = le32(vd + 156 + 2);
            pvd_rsize = le32(vd + 156 + 10);
            label_ascii(pvd_label, sizeof pvd_label, vd + 40, 32);
        } else if (vd[0] == 2 && vd[88] == '%' && vd[89] == '/' &&
                   (vd[90] == '@' || vd[90] == 'C' || vd[90] == 'E')) {
            svd_root = le32(vd + 156 + 2);
            svd_rsize = le32(vd + 156 + 10);
            label_ucs2(svd_label, sizeof svd_label, vd + 40, 32);
        }
    }
    if (have_pvd) {
        if (fs->lbs != 512 && fs->lbs != 1024 && fs->lbs != 2048) {
            printk("iso9660: %s: logical block size %u is not supported\n", fs->bd->name, fs->lbs);
        } else if (!pvd_root || !pvd_rsize) {
            printk("iso9660: %s: the root directory is missing\n", fs->bd->name);
        } else {
            r = 0;
            /* Rock Ridge shows in the system use area of the root's "." record. */
            uint8_t *rec = vd;
            if (iso_read(fs, (uint64_t)pvd_root * fs->lbs, rec, 255) == 0 && rec[0] >= 34 &&
                iso_has_susp(rec, rec[0], &fs->susp_skip))
                fs->rock = true;
            if (!fs->rock && svd_root && svd_rsize) {
                fs->joliet = true;
                fs->root_extent = svd_root;
                fs->root_size = svd_rsize;
                memcpy(fs->label, svd_label, sizeof fs->label);
            } else {
                fs->root_extent = pvd_root;
                fs->root_size = pvd_rsize;
                /* The Joliet label can hold any language; the primary one only A-Z 0-9 _ */
                memcpy(fs->label, svd_label[0] ? svd_label : pvd_label, sizeof fs->label);
            }
        }
    }
    kfree(vd);
    return r;
}

static int iso_mount(const char *source, const void *data, uint32_t flags, struct super **out)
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
    struct iso_fs *fs = kzalloc(sizeof *fs);
    if (!fs) { mutex_unlock(&mounted_lock); return -ENOMEM; }
    fs->bd = bd;
    mutex_init(&fs->lock);
    for (int i = 0; i < ISO_IHASH; i++) deck_init(&fs->ihash[i]);
    bcache_forget_dev(bd);
    r = read_descriptors(fs);
    if (r) goto fail;

    struct super *sb = super_new("iso9660");
    if (!sb) { r = -ENOMEM; goto fail; }
    sb->priv = fs;
    sb->ops = &iso_sops;
    sb->dev = bd->dev;
    sb->readonly = true;
    sb->exact_blocks = true;
    sb->fold_case = !fs->rock;
    fs->sb = sb;
    mutex_lock(&fs->lock);
    int err = 0;
    struct inode *root = iso_root(fs, &err);
    mutex_unlock(&fs->lock);
    if (!root) { r = err ? err : -EIO; goto fail; }
    sb->root = root;
    mounted[slot] = fs;
    mutex_unlock(&mounted_lock);
    printk("iso9660: %s: mounted%s%s%s read-only, %s names, %lu MB\n", bd->name,
           fs->label[0] ? " \"" : "", fs->label, fs->label[0] ? "\"" : "",
           fs->rock ? "Rock Ridge" : fs->joliet ? "Joliet" : "ISO 9660",
           (unsigned long)(fs->blocks * fs->lbs >> 20));
    *out = sb;
    return 0;

fail:
    mutex_unlock(&mounted_lock);
    kfree(fs);
    return r;
}

static struct fs_type iso_type = { .name = "iso9660", .mount = iso_mount, .needs_device = true };

void iso9660_register(void);
void iso9660_register(void)
{
    fs_register(&iso_type);
}
