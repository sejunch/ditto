/*
 * devfs.c: /dev and the memory devices (major 1, the same numbers Linux
 * uses so static binaries that stat them are not surprised).
 *
 *   /dev/null     reads end at once, writes vanish
 *   /dev/zero     reads give zeros
 *   /dev/full     reads give zeros, writes fail with ENOSPC
 *   /dev/random   ChaCha20 output (never blocks once seeded)
 *   /dev/urandom  the same
 *
 * /dev itself is a tmpfs mount; drivers add nodes with devfs_add().
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/random.h>
#include <kernel/sched.h>
#include <kernel/uaccess.h>
#include <lib/format.h>
#include <lib/string.h>

#define MEM_MAJOR 1

static int64_t null_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return 0;
}

static int64_t null_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return (int64_t)len;
}

static int64_t zero_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    if (!user) { memset(buf, 0, len); return (int64_t)len; }
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = MIN(len - done, 65536);
        if (clear_user((char *)buf + done, n)) return done ? (int64_t)done : -EFAULT;
        done += n;
        cond_resched();
    }
    return (int64_t)done;
}

static int64_t full_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return len ? -ENOSPC : 0;
}

static int64_t random_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    uint8_t chunk[256];
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = MIN(len - done, sizeof chunk);
        get_random_bytes(chunk, n);
        int r = vfs_copy_out((char *)buf + done, chunk, n, user);
        if (r) { memset(chunk, 0, sizeof chunk); return done ? (int64_t)done : r; }
        done += n;
        if (signal_pending(current)) break;
        cond_resched();
    }
    memset(chunk, 0, sizeof chunk);
    return (int64_t)done;
}

static int64_t random_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    uint8_t chunk[256];
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = MIN(len - done, sizeof chunk);
        int r = vfs_copy_in(chunk, (const char *)buf + done, n, user);
        if (r) return done ? (int64_t)done : r;
        random_mix(chunk, n);
        done += n;
    }
    return (int64_t)done;
}

static int64_t mem_lseek(struct file *f, int64_t off, int whence)
{
    f->pos = 0;     /* character devices without a position: always 0 */
    return 0;
}

static uint32_t mem_poll(struct file *f, struct poll_table *pt)
{
    return POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM;
}

static const struct file_ops null_fops = {
    .read = null_read, .write = null_write, .lseek = mem_lseek, .poll = mem_poll,
};
static const struct file_ops zero_fops = {
    .read = zero_read, .write = null_write, .lseek = mem_lseek, .poll = mem_poll,
};
static const struct file_ops full_fops = {
    .read = zero_read, .write = full_write, .lseek = mem_lseek, .poll = mem_poll,
};
static const struct file_ops random_fops = {
    .read = random_read, .write = random_write, .lseek = mem_lseek, .poll = mem_poll,
};

/* Major 1 dispatches on the minor number. */
static int mem_open(struct inode *ino, struct file *f)
{
    switch (MINOR(ino->rdev)) {
    case 3: f->fops = &null_fops; break;
    case 5: f->fops = &zero_fops; break;
    case 7: f->fops = &full_fops; break;
    case 8: case 9: f->fops = &random_fops; break;
    default: return -ENXIO;
    }
    return 0;
}

static const struct file_ops mem_fops = { .open = mem_open };

int devfs_add(const char *name, uint32_t mode, uint64_t rdev)
{
    char path[NAME_MAX + 8];
    snprintf(path, sizeof path, "/dev/%s", name);
    return vfs_mknod_exact(path, mode, rdev);
}

/* Take /dev/NAME away again, for the kernel (whoever's close caused it);
 * with `only`, only while the name is still that node. */
int devfs_remove(const char *name, const struct inode *only)
{
    char path[NAME_MAX + 8];
    snprintf(path, sizeof path, "/dev/%s", name);
    return vfs_unlink_exact(path, only);
}

/* Give /dev/NAME a mode (permission bits) and a group, as udev would. */
void devfs_set_owner(const char *name, uint32_t perm, uint32_t gid)
{
    char path[NAME_MAX + 8];
    snprintf(path, sizeof path, "dev/%s", name);      /* from the first root */
    struct dentry *d;
    if (vfs_lookup_at(vfs_root(), path, LOOKUP_NOPERM, &d, NULL)) return;
    d->inode->mode = (d->inode->mode & S_IFMT) | (perm & 07777);
    d->inode->gid = gid;
    dput(d);
}

void devfs_init(void)
{
    int r = vfs_mkdir_at(vfs_root(), "/dev", 0755);
    if (r && r != -EEXIST) panic("devfs: mkdir /dev: %d", r);
    r = vfs_mount("devtmpfs", "/dev", "tmpfs", 0, NULL);
    if (r) panic("devfs: mount /dev: %d", r);
    chrdev_register(MEM_MAJOR, "mem", &mem_fops);
    static const struct { const char *name; uint32_t minor; uint32_t perm; } nodes[] = {
        { "null", 3, 0666 }, { "zero", 5, 0666 }, { "full", 7, 0666 },
        { "random", 8, 0666 }, { "urandom", 9, 0666 },
    };
    for (size_t i = 0; i < ARRAY_SIZE(nodes); i++)
        devfs_add(nodes[i].name, S_IFCHR | nodes[i].perm, MKDEV(MEM_MAJOR, nodes[i].minor));
    vfs_symlink_at(vfs_root(), "/proc/self/fd", "/dev/fd");
    vfs_mkdir_at(vfs_root(), "/dev/shm", 01777);
    devfs_set_owner("shm", 01777, 0);        /* mkdir took the umask off */
}
