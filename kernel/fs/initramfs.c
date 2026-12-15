/*
 * initramfs.c: unpack a cpio archive ("newc" format, the one
 * `cpio -H newc` and Linux's initramfs use) into the root ramfs.
 *
 * Each entry: a 110-byte ASCII header ("070701" + 13 eight-digit hex
 * fields), the name (NUL-terminated, padded to 4 bytes), then the data
 * (padded to 4 bytes).  The archive ends with the name "TRAILER!!!".
 * Hard links in newc share an inode number; the data comes with the last
 * one, so we remember earlier names by (ino) and link to them.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>

struct cpio_hdr {
    uint32_t ino, mode, uid, gid, nlink, mtime, filesize, devmajor, devminor,
             rdevmajor, rdevminor, namesize, check;
};

static bool parse_hex8(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) {
        char c = s[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
        else return false;
        v = v << 4 | d;
    }
    *out = v;
    return true;
}

struct link_rec {
    uint32_t ino;
    char *path;
    struct link_rec *next;
};

/* Create every missing parent of path (cpio archives made with find
 * usually list directories first, but not always). */
static void make_parents(char *path)
{
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        vfs_mkdir_at(vfs_root(), path, 0755);
        *p = '/';
    }
}

static int write_file(const char *path, uint32_t mode, const uint8_t *data, uint32_t size)
{
    struct file *f;
    int r = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, mode & 07777, &f);
    if (r) return r;
    int64_t n = vfs_write(f, data, size, false);
    file_put(f);
    if (n < 0) return (int)n;
    return n == size ? 0 : -EIO;
}

int initramfs_unpack(const void *data, uint64_t len)
{
    const uint8_t *p = data, *end = p + len;
    struct link_rec *links = NULL;
    int files = 0, err = 0;
    char *path = kmalloc(PATH_MAX);
    if (!path) return -ENOMEM;

    while (p + 110 <= end) {
        if (memcmp(p, "070701", 6) != 0 && memcmp(p, "070702", 6) != 0) {
            /* Zero padding after the trailer is common; anything else is corrupt. */
            if (*p == 0) break;
            err = -EINVAL;
            break;
        }
        uint32_t f[13];
        bool ok = true;
        for (int i = 0; i < 13; i++) ok &= parse_hex8((const char *)p + 6 + 8 * i, &f[i]);
        if (!ok) { err = -EINVAL; break; }
        struct cpio_hdr h = { f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9],
                              f[10], f[11], f[12] };
        const char *name = (const char *)p + 110;
        if (h.namesize == 0 || h.namesize > PATH_MAX - 2 ||
            (const uint8_t *)name + h.namesize > end || name[h.namesize - 1] != 0) {
            err = -EINVAL;
            break;
        }
        const uint8_t *body = p + ALIGN_UP(110 + h.namesize, 4);
        if (body + h.filesize > end) { err = -EINVAL; break; }
        p = body + ALIGN_UP(h.filesize, 4);

        if (strcmp(name, "TRAILER!!!") == 0) break;
        /* Normalise "./a/b" and "a/b" to "/a/b"; skip "." itself. */
        while (name[0] == '.' && name[1] == '/') name += 2;
        if (strcmp(name, ".") == 0 || name[0] == 0) continue;
        path[0] = '/';
        strlcpy(path + 1, name[0] == '/' ? name + 1 : name, PATH_MAX - 1);
        make_parents(path);

        int r = 0;
        uint32_t type = h.mode & S_IFMT;
        if (type == S_IFDIR) {
            r = vfs_mkdir_at(vfs_root(), path, h.mode & 07777);
            if (r == -EEXIST) r = 0;
        } else if (type == S_IFLNK) {
            char *target = kmalloc(h.filesize + 1);
            if (!target) { err = -ENOMEM; break; }
            memcpy(target, body, h.filesize);
            target[h.filesize] = 0;
            vfs_unlink_at(vfs_root(), path, false);
            r = vfs_symlink_at(vfs_root(), target, path);
            kfree(target);
        } else if (type == S_IFREG) {
            struct link_rec *l = NULL;
            if (h.nlink > 1)
                for (l = links; l && l->ino != h.ino; l = l->next) { }
            if (l) {
                /* Every earlier name already shares the first inode; the data,
                 * which newc puts on the last name, goes into that inode. */
                if (h.filesize) r = write_file(l->path, h.mode, body, h.filesize);
                if (r == 0) r = vfs_link_at(vfs_root(), l->path, vfs_root(), path, 0);
            } else {
                r = write_file(path, h.mode, body, h.filesize);
            }
            if (r == 0 && h.nlink > 1 && !l) {
                l = kmalloc(sizeof *l);
                if (l) {
                    l->ino = h.ino;
                    l->path = kstrdup(path);
                    l->next = links;
                    links = l;
                }
            }
        } else if (type == S_IFCHR || type == S_IFBLK || type == S_IFIFO || type == S_IFSOCK) {
            r = vfs_mknod_at(vfs_root(), path, h.mode, MKDEV(h.rdevmajor, h.rdevminor));
            if (r == -EEXIST) r = 0;
        }
        if (r) printk("initramfs: %s: error %d\n", path, r);
        else files++;
    }

    while (links) {
        struct link_rec *n = links->next;
        kfree(links->path);
        kfree(links);
        links = n;
    }
    kfree(path);
    if (err) printk("initramfs: archive is corrupt after %d entries\n", files);
    else printk("initramfs: unpacked %d entries\n", files);
    return err;
}
