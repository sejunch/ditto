/*
 * block.c: the disk registry, partition tables, and /dev/vd* files.
 *
 * Partitions come from a GPT if the protective MBR says there is one,
 * otherwise from the four MBR entries (extended partitions are not
 * followed).  Reads and writes through /dev/vdX are bounds-checked and
 * may start and end anywhere; partial sectors are read, merged and
 * written back.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/block.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/userns.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

#include "../fs/proc/procfs.h"

static struct deck devices = DECK_INIT(devices);
static struct mutex reg_lock = MUTEX_INIT(reg_lock);
static int ndisks;

/* the buffer cache's, when it is linked in (weak defaults below) */
int bcache_sync_dev(struct blkdev *bd);
void bcache_forget_dev(struct blkdev *bd);

struct blkdev *blk_by_dev(uint64_t dev)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct blkdev *b = deck_entry(pos, struct blkdev, node);
        if (b->dev == dev) return b;
    }
    return NULL;
}

struct blkdev *blk_by_name(const char *name)
{
    if (strncmp(name, "/dev/", 5) == 0) name += 5;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct blkdev *b = deck_entry(pos, struct blkdev, node);
        if (strcmp(b->name, name) == 0) return b;
    }
    return NULL;
}

int blk_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write)
{
    if (sector > bd->nsectors || count > bd->nsectors - sector) return -EIO;
    if (write && bd->readonly) return -EROFS;
    if (!count) return 0;
    struct blkdev *disk = bd->disk;
    int r = disk->ops->rw(disk, bd->start + sector, count, buf, write);
    if (!r) {
        if (write) bd->writes += count; else bd->reads += count;
        if (bd != disk) { if (write) disk->writes += count; else disk->reads += count; }
    }
    return r;
}

int blk_flush(struct blkdev *bd)
{
    struct blkdev *disk = bd->disk;
    return disk->ops->flush ? disk->ops->flush(disk) : 0;
}

/* ---- partition tables ---- */

struct pslot { uint64_t start, len; };     /* [no - 1]; len 0: no partition */
#define MAX_PARTS 15                        /* minor = disk * 16 + number */

/* Make partition `no` cover [start, start + len), or drop it (len 0).  A
 * partition's blkdev is kept for good once made (open files point at it);
 * a rescan only changes its place. */
static void set_partition(struct blkdev *disk, int no, uint64_t start, uint64_t len, struct blkdev *have)
{
    if (len && start >= disk->nsectors) len = 0;
    if (len > disk->nsectors - start) len = disk->nsectors - start;
    if (have) {
        if (!len) {
            if (!have->gone) printk("block: %s: gone from the partition table\n", have->name);
            have->gone = true;
            have->nsectors = 0;
            bcache_forget_dev(have);
            return;
        }
        if (!have->gone && have->start == start && have->nsectors == len) return;
        bcache_forget_dev(have);
        have->start = start;
        have->nsectors = len;
        have->gone = false;
        printk("block: %s: sectors %lu-%lu (%lu MiB)\n", have->name, (unsigned long)start,
               (unsigned long)(start + len - 1), (unsigned long)(len / 2048));
        return;
    }
    if (!len) return;
    struct blkdev *p = kzalloc(sizeof *p);
    if (!p) return;
    /* nvme0n1 -> nvme0n1p1, as Linux names them: a digit then a digit reads badly */
    size_t dl = strlen(disk->name);
    bool digit = dl && disk->name[dl - 1] >= '0' && disk->name[dl - 1] <= '9';
    snprintf(p->name, sizeof p->name, digit ? "%sp%d" : "%s%d", disk->name, no);
    p->dev = disk->dev + (uint64_t)no;
    p->start = start;
    p->nsectors = len;
    p->disk = disk;
    p->partno = no;
    p->readonly = disk->readonly;
    deck_node_init(&p->node);
    mutex_lock(&reg_lock);
    deck_push_back(&devices, &p->node);
    mutex_unlock(&reg_lock);
    devfs_add(p->name, S_IFBLK | 0660, p->dev);
    devfs_set_owner(p->name, 0660, GID_DISK);
    printk("block: %s: sectors %lu-%lu (%lu MiB)\n", p->name, (unsigned long)start,
           (unsigned long)(start + len - 1), (unsigned long)(len / 2048));
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

static void scan_gpt(struct blkdev *disk, uint8_t *buf, struct pslot *t)
{
    /* header at LBA 1 */
    if (blk_rw(disk, 1, 1, buf, false) || memcmp(buf, "EFI PART", 8) != 0) return;
    uint64_t table = le64(buf + 72);
    uint32_t count = le32(buf + 80), esize = le32(buf + 84);
    if (esize < 128 || esize > SECTOR_SIZE || SECTOR_SIZE % esize || count > 128) return;
    int per = SECTOR_SIZE / (int)esize, no = 0;
    for (uint32_t i = 0; i < count; i += (uint32_t)per) {
        if (blk_rw(disk, table + i / (uint32_t)per, 1, buf, false)) return;
        for (int k = 0; k < per && i + (uint32_t)k < count; k++) {
            const uint8_t *e = buf + k * (int)esize;
            no++;
            static const uint8_t zero[16];
            if (memcmp(e, zero, 16) == 0) continue;     /* unused entry */
            uint64_t first = le64(e + 32), last = le64(e + 40);
            if (last < first) continue;
            if (no > MAX_PARTS) {
                printk("block: %s: GPT entry %d is past the %d partitions Ditto names; not used\n", disk->name, no,
                       MAX_PARTS);
                continue;
            }
            t[no - 1] = (struct pslot){ first, last - first + 1 };
        }
    }
}

static void read_table(struct blkdev *disk, struct pslot *t)
{
    memset(t, 0, sizeof(struct pslot) * MAX_PARTS);
    uint8_t *buf = kmalloc(SECTOR_SIZE);
    if (!buf) return;
    if (blk_rw(disk, 0, 1, buf, false) == 0 && buf[510] == 0x55 && buf[511] == 0xAA) {
        bool gpt = false;
        for (int i = 0; i < 4; i++)
            if (buf[446 + 16 * i + 4] == 0xEE) gpt = true;
        if (gpt) {
            scan_gpt(disk, buf, t);
        } else {
            /* a file system can start at sector 0 and end in 55 AA by chance:
             * accept only entries that lie inside the disk */
            uint8_t ents[64];
            memcpy(ents, buf + 446, 64);
            for (int i = 0; i < 4; i++) {
                const uint8_t *e = ents + 16 * i;
                uint8_t type = e[4];
                uint64_t start = le32(e + 8), len = le32(e + 12);
                if (!type || type == 0x05 || type == 0x0F || type == 0x85) continue;
                if (e[0] != 0 && e[0] != 0x80) continue;
                if (start == 0 || start + len > disk->nsectors) continue;
                t[i] = (struct pslot){ start, len };
            }
        }
    }
    kfree(buf);
}

static void scan_partitions(struct blkdev *disk)
{
    struct pslot t[MAX_PARTS];
    read_table(disk, t);
    for (int no = 1; no <= MAX_PARTS; no++) set_partition(disk, no, t[no - 1].start, t[no - 1].len, NULL);
}

/* BLKRRPART: partitions that keep their place are left alone (a mounted
 * one among them); the caller makes sure nothing it moves or drops is in
 * use, as `ditto install` does before it writes a table. */
int blk_rescan(struct blkdev *disk)
{
    if (disk->disk != disk) return -EINVAL;
    static struct mutex scan_lock = MUTEX_INIT(scan_lock);
    mutex_lock(&scan_lock);
    bcache_sync_dev(disk);
    struct pslot t[MAX_PARTS];
    read_table(disk, t);
    for (int no = 1; no <= MAX_PARTS; no++)
        set_partition(disk, no, t[no - 1].start, t[no - 1].len, blk_by_dev(disk->dev + (uint64_t)no));
    mutex_unlock(&scan_lock);
    printk("block: %s: partition table read again\n", disk->name);
    return 0;
}

void blk_sd_name(char *out, size_t size)
{
    static int next;
    int i = __atomic_fetch_add(&next, 1, __ATOMIC_SEQ_CST);
    if (i < 26) snprintf(out, size, "sd%c", 'a' + i);
    else snprintf(out, size, "sd%c%c", 'a' + i / 26 - 1, 'a' + i % 26);
}

int blk_register_disk(struct blkdev *disk)
{
    mutex_lock(&reg_lock);
    if (ndisks >= 16) {
        mutex_unlock(&reg_lock);
        return -ENOSPC;
    }
    disk->dev = MKDEV(BLOCK_MAJOR, ndisks * 16);
    ndisks++;
    disk->disk = disk;
    disk->start = 0;
    disk->partno = 0;
    deck_node_init(&disk->node);
    deck_push_back(&devices, &disk->node);
    mutex_unlock(&reg_lock);
    devfs_add(disk->name, S_IFBLK | 0660, disk->dev);
    devfs_set_owner(disk->name, 0660, GID_DISK);
    printk("block: %s: %lu sectors (%lu MiB)%s\n", disk->name, (unsigned long)disk->nsectors,
           (unsigned long)(disk->nsectors / 2048), disk->readonly ? ", read-only" : "");
    scan_partitions(disk);
    return 0;
}

/* /proc/ditto/disks: one line a disk, for ditto install:
 *   name sectors block-size transport model */
void blk_describe_disks(struct sbuf *s)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct blkdev *b = deck_entry(pos, struct blkdev, node);
        if (b->disk != b) continue;
        sb_printf(s, "%s %lu %u %s %s%s\n", b->name, (unsigned long)b->nsectors, b->block_size ? b->block_size : SECTOR_SIZE,
                  b->transport ? b->transport : "-", b->model[0] ? b->model : "-", b->readonly ? " (ro)" : "");
    }
}

void blk_describe_partitions(struct sbuf *s)
{
    sb_printf(s, "major minor  #blocks  name\n\n");
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct blkdev *b = deck_entry(pos, struct blkdev, node);
        if (b->gone) continue;
        sb_printf(s, "%5u %5u %10lu %s\n", MAJOR(b->dev), MINOR(b->dev), (unsigned long)(b->nsectors / 2), b->name);
    }
}

/* ---- /dev/vdX ---- */

/* The file system's buffer cache keeps written blocks for a while; raw
 * access writes them out first, so reads see what the file system wrote. */
__attribute__((weak)) int bcache_sync_dev(struct blkdev *bd) { (void)bd; return 0; }
__attribute__((weak)) void bcache_forget_dev(struct blkdev *bd) { (void)bd; }

static struct blkdev *file_bdev(struct file *f) { return f->priv; }

static int bd_open(struct inode *ino, struct file *f)
{
    struct blkdev *bd = blk_by_dev(ino->rdev);
    if (!bd || bd->gone) return -ENXIO;
    if ((f->flags & O_ACCMODE) != O_RDONLY && bd->readonly) return -EROFS;
    f->priv = bd;
    return 0;
}

#define CHUNK (64 * 1024)

static int64_t bd_io(struct file *f, void *ubuf, uint64_t len, uint64_t *pos, bool user, bool write)
{
    struct blkdev *bd = file_bdev(f);
    uint64_t size = bd->nsectors * SECTOR_SIZE;
    if (*pos >= size) return write ? -ENOSPC : 0;
    if (len > size - *pos) len = size - *pos;
    bcache_sync_dev(bd);
    uint8_t *k = kmalloc(CHUNK);
    if (!k) return -ENOMEM;
    uint64_t done = 0;
    int r = 0;
    while (done < len) {
        uint64_t off = *pos + done;
        uint64_t first = off / SECTOR_SIZE, skip = off % SECTOR_SIZE;
        uint64_t n = len - done;
        if (n > CHUNK - skip) n = CHUNK - skip;
        uint32_t sectors = (uint32_t)((skip + n + SECTOR_SIZE - 1) / SECTOR_SIZE);
        if (write) {
            /* partial sectors at either end: read them first */
            if (skip || (skip + n) % SECTOR_SIZE) {
                if ((r = blk_rw(bd, first, sectors, k, false))) break;
            }
            if ((r = vfs_copy_in(k + skip, (uint8_t *)ubuf + done, n, user))) break;
            if ((r = blk_rw(bd, first, sectors, k, true))) break;
        } else {
            if ((r = blk_rw(bd, first, sectors, k, false))) break;
            if ((r = vfs_copy_out((uint8_t *)ubuf + done, k + skip, n, user))) break;
        }
        done += n;
    }
    kfree(k);
    if (write && done) bcache_forget_dev(bd);
    *pos += done;
    return done ? (int64_t)done : r;
}

static int64_t bd_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return bd_io(f, buf, len, pos, user, false);
}

static int64_t bd_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return bd_io(f, (void *)buf, len, pos, user, true);
}

static int64_t bd_lseek(struct file *f, int64_t off, int whence)
{
    struct blkdev *bd = file_bdev(f);
    int64_t size = (int64_t)(bd->nsectors * SECTOR_SIZE), base;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = (int64_t)f->pos; break;
    case SEEK_END: base = size; break;
    default: return -EINVAL;
    }
    if (base + off < 0) return -EINVAL;
    f->pos = (uint64_t)(base + off);
    return (int64_t)f->pos;
}

#define BLKROSET     0x125D
#define BLKROGET     0x125E
#define BLKRRPART    0x125F
#define BLKGETSIZE   0x1260
#define BLKFLSBUF    0x1261
#define BLKSSZGET    0x1268
#define BLKBSZGET    0x80081270
#define BLKGETSIZE64 0x80081272

static int64_t bd_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    struct blkdev *bd = file_bdev(f);
    uint64_t v;
    switch (cmd) {
    case BLKGETSIZE64: v = bd->nsectors * SECTOR_SIZE; break;
    case BLKGETSIZE: v = bd->nsectors; break;
    case BLKSSZGET: { int s = SECTOR_SIZE; return vfs_copy_out((void *)arg, &s, sizeof s, true) ? -EFAULT : 0; }
    case BLKBSZGET: v = 4096; break;
    case BLKROGET: { int ro = bd->readonly; return vfs_copy_out((void *)arg, &ro, sizeof ro, true) ? -EFAULT : 0; }
    case BLKFLSBUF: bcache_sync_dev(bd); return blk_flush(bd);
    case BLKRRPART:
        if (bd->disk != bd) return -EINVAL;
        if (!capable_cap(CAP_SYS_ADMIN)) return -EACCES;
        return blk_rescan(bd);
    default: return -ENOTTY;
    }
    return vfs_copy_out((void *)arg, &v, sizeof v, true) ? -EFAULT : 0;
}

static int bd_fsync(struct file *f)
{
    struct blkdev *bd = file_bdev(f);
    bcache_sync_dev(bd);
    return blk_flush(bd);
}

static const struct file_ops bd_fops = {
    .open = bd_open,
    .read = bd_read,
    .write = bd_write,
    .lseek = bd_lseek,
    .ioctl = bd_ioctl,
    .fsync = bd_fsync,
};

const struct file_ops *blkdev_fops(uint64_t rdev)
{
    return MAJOR(rdev) == BLOCK_MAJOR ? &bd_fops : NULL;
}
