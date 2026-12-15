/* Unit tests: VFS paths, ramfs, devices, initramfs, random.
 * SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/random.h>
#include <kernel/slab.h>
#include <kernel/vfs.h>
#include <lib/format.h>
#include <lib/string.h>

static int write_str(const char *path, const char *s)
{
    struct file *f;
    int r = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644, &f);
    if (r) return r;
    int64_t n = vfs_write(f, s, strlen(s), false);
    file_put(f);
    return n == (int64_t)strlen(s) ? 0 : -EIO;
}

static int64_t read_str(const char *path, char *buf, size_t len)
{
    struct file *f;
    int r = vfs_open(path, O_RDONLY, 0, &f);
    if (r) return r;
    int64_t n = vfs_read(f, buf, len - 1, false);
    file_put(f);
    buf[n > 0 ? n : 0] = 0;
    return n;
}

static bool exists(const char *path)
{
    struct dentry *d;
    if (vfs_lookup(path, 0, &d)) return false;
    dput(d);
    return true;
}

KTEST(fs_create_write_read)
{
    char buf[64];
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/t1", 0755), 0);
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/t1", 0755), -EEXIST);
    KEXPECT_EQ(write_str("/tmp/t1/hello.txt", "안녕, 세상"), 0);
    KEXPECT(read_str("/tmp/t1/hello.txt", buf, sizeof buf) > 0);
    KEXPECT_STREQ(buf, "안녕, 세상");
    KEXPECT_EQ(read_str("/tmp/t1/missing", buf, sizeof buf), -ENOENT);
    KEXPECT_EQ(read_str("/tmp/t1/hello.txt/x", buf, sizeof buf), -ENOTDIR);
    struct file *f;
    KEXPECT_EQ(vfs_open("/tmp/t1/hello.txt", O_WRONLY | O_CREAT | O_EXCL, 0644, &f), -EEXIST);
    KEXPECT_EQ(vfs_unlink_at(vfs_root(), "/tmp/t1/hello.txt", false), 0);
    KEXPECT_EQ(vfs_unlink_at(vfs_root(), "/tmp/t1", true), 0);
    KEXPECT(!exists("/tmp/t1"));
}

KTEST(fs_dot_dot_and_symlinks)
{
    char buf[64];
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/a", 0755), 0);
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/a/b", 0755), 0);
    KEXPECT_EQ(write_str("/tmp/a/b/f", "deep"), 0);
    KEXPECT(read_str("/tmp/a/b/../b/./f", buf, sizeof buf) == 4);
    KEXPECT(read_str("/../../tmp/a/b/f", buf, sizeof buf) == 4);   /* ".." at the root stays */
    KEXPECT_EQ(vfs_symlink_at(vfs_root(), "b/f", "/tmp/a/rel"), 0);
    KEXPECT_EQ(vfs_symlink_at(vfs_root(), "/tmp/a/b", "/tmp/a/abs"), 0);
    KEXPECT(read_str("/tmp/a/rel", buf, sizeof buf) == 4);
    KEXPECT(read_str("/tmp/a/abs/f", buf, sizeof buf) == 4);
    KEXPECT_EQ(vfs_readlink_at(vfs_root(), "/tmp/a/rel", buf, sizeof buf), 3);
    /* A loop ends in ELOOP, not a hang. */
    KEXPECT_EQ(vfs_symlink_at(vfs_root(), "/tmp/a/loop", "/tmp/a/loop"), 0);
    KEXPECT_EQ(read_str("/tmp/a/loop", buf, sizeof buf), -ELOOP);
    struct file *f;
    KEXPECT_EQ(vfs_open("/tmp/a/rel", O_RDONLY | O_NOFOLLOW, 0, &f), -ELOOP);
    char path[64];
    struct dentry *d;
    KEXPECT_EQ(vfs_lookup("/tmp/a/abs/f", LOOKUP_FOLLOW, &d), 0);
    KEXPECT_EQ(vfs_path_of(d, path, sizeof path), 10);
    KEXPECT_STREQ(path, "/tmp/a/b/f");
    dput(d);
    KEXPECT_EQ(vfs_unlink_at(vfs_root(), "/tmp/a/b", true), -ENOTEMPTY);
}

KTEST(fs_rename_and_hard_links)
{
    char buf[32];
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/r", 0755), 0);
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/r/d1", 0755), 0);
    KEXPECT_EQ(write_str("/tmp/r/x", "one"), 0);
    KEXPECT_EQ(write_str("/tmp/r/y", "two"), 0);
    KEXPECT_EQ(vfs_rename_at(vfs_root(), "/tmp/r/x", vfs_root(), "/tmp/r/y"), 0);   /* replaces y */
    KEXPECT(!exists("/tmp/r/x"));
    read_str("/tmp/r/y", buf, sizeof buf);
    KEXPECT_STREQ(buf, "one");
    KEXPECT_EQ(vfs_rename_at(vfs_root(), "/tmp/r/y", vfs_root(), "/tmp/r/d1/z"), 0);
    KEXPECT(exists("/tmp/r/d1/z"));
    /* A directory cannot move into itself. */
    KEXPECT_EQ(vfs_rename_at(vfs_root(), "/tmp/r/d1", vfs_root(), "/tmp/r/d1/inner"), -EINVAL);

    KEXPECT_EQ(vfs_link_at(vfs_root(), "/tmp/r/d1/z", vfs_root(), "/tmp/r/hard", 0), 0);
    struct dentry *d;
    KEXPECT_EQ(vfs_lookup("/tmp/r/hard", 0, &d), 0);
    KEXPECT_EQ(d->inode->nlink, 2);
    dput(d);
    KEXPECT_EQ(vfs_unlink_at(vfs_root(), "/tmp/r/d1/z", false), 0);
    read_str("/tmp/r/hard", buf, sizeof buf);
    KEXPECT_STREQ(buf, "one");
}

KTEST(fs_sparse_file_and_truncate)
{
    struct file *f;
    KEXPECT_EQ(vfs_open("/tmp/sparse", O_RDWR | O_CREAT | O_TRUNC, 0644, &f), 0);
    KEXPECT_EQ(vfs_pwrite(f, "end", 3, 3 * PAGE_SIZE + 5, false), 3);
    struct linux_stat st;
    vfs_fill_stat(f->inode, &st);
    KEXPECT_EQ(st.st_size, 3 * PAGE_SIZE + 8);
    char buf[8] = { 1, 1, 1, 1 };
    KEXPECT_EQ(vfs_pread(f, buf, 4, PAGE_SIZE, false), 4);
    KEXPECT(buf[0] == 0 && buf[3] == 0);                         /* hole reads as zeros */
    KEXPECT_EQ(vfs_truncate(f->inode, 2), 0);
    KEXPECT_EQ(vfs_truncate(f->inode, 100), 0);
    KEXPECT_EQ(vfs_pread(f, buf, 4, 0, false), 4);
    KEXPECT(buf[0] == 0 && buf[2] == 0);
    KEXPECT_EQ(vfs_lseek(f, 0, 2 /* SEEK_END */), 100);
    file_put(f);
    vfs_unlink_at(vfs_root(), "/tmp/sparse", false);
}

KTEST(fs_getdents_lists_entries)
{
    vfs_mkdir_at(vfs_root(), "/tmp/ls", 0755);
    write_str("/tmp/ls/one", "1");
    write_str("/tmp/ls/two", "2");
    vfs_mkdir_at(vfs_root(), "/tmp/ls/sub", 0755);
    struct file *f;
    KEXPECT_EQ(vfs_open("/tmp/ls", O_RDONLY | O_DIRECTORY, 0, &f), 0);
    char *buf = kmalloc(512);
    int64_t n = vfs_getdents(f, buf, 512, false);
    KEXPECT(n > 0);
    char names[128] = "";
    for (int64_t off = 0; off < n;) {
        struct linux_dirent64 *d = (void *)(buf + off);
        strlcat(names, d->d_name, sizeof names);
        strlcat(names, d->d_type == DT_DIR ? "/ " : " ", sizeof names);
        off += d->d_reclen;
    }
    KEXPECT_STREQ(names, "./ ../ one two sub/ ");
    KEXPECT_EQ(vfs_getdents(f, buf, 512, false), 0);             /* end */
    KEXPECT_EQ(vfs_lseek(f, 0, 0), 0);                          /* rewinddir */
    KEXPECT_EQ(vfs_getdents(f, buf, 20, false), -EINVAL);       /* too small for one */
    KEXPECT(vfs_getdents(f, buf, 24, false) > 0);               /* "." fits in 24 */
    kfree(buf);
    file_put(f);
}

KTEST(fs_mounts_and_devices)
{
    struct file *f;
    char buf[16];
    KEXPECT_EQ(vfs_open("/dev/null", O_RDWR, 0, &f), 0);
    KEXPECT_EQ(vfs_write(f, "gone", 4, false), 4);
    KEXPECT_EQ(vfs_read(f, buf, sizeof buf, false), 0);
    file_put(f);
    KEXPECT_EQ(vfs_open("/dev/zero", O_RDONLY, 0, &f), 0);
    memset(buf, 7, sizeof buf);
    KEXPECT_EQ(vfs_read(f, buf, sizeof buf, false), 16);
    KEXPECT(buf[0] == 0 && buf[15] == 0);
    file_put(f);
    KEXPECT_EQ(vfs_open("/dev/full", O_WRONLY, 0, &f), 0);
    KEXPECT_EQ(vfs_write(f, "x", 1, false), -ENOSPC);
    file_put(f);
    KEXPECT_EQ(vfs_open("/dev/urandom", O_RDONLY, 0, &f), 0);
    uint64_t r1 = 0, r2 = 0;
    vfs_read(f, &r1, 8, false);
    vfs_read(f, &r2, 8, false);
    KEXPECT(r1 != r2);
    file_put(f);
    /* /dev is its own file system: hard links across it fail. */
    write_str("/tmp/across", "x");
    KEXPECT_EQ(vfs_link_at(vfs_root(), "/tmp/across", vfs_root(), "/dev/across", 0), -EXDEV);
    struct dentry *d;
    KEXPECT_EQ(vfs_lookup("/dev/../tmp/across", 0, &d), 0);    /* ".." leaves the mount */
    dput(d);
}

/* Build a tiny newc archive in memory. */
static size_t cpio_add(char *out, uint32_t ino, uint32_t mode, uint32_t nlink, const char *name,
                       const char *data, size_t dlen)
{
    size_t nlen = strlen(name) + 1;
    size_t n = (size_t)snprintf(out, 111, "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
                                ino, mode, 0, 0, nlink, 0, (uint32_t)dlen, 0, 0, 0, 0,
                                (uint32_t)nlen, 0);
    memcpy(out + n, name, nlen);
    n = ALIGN_UP(n + nlen, 4);          /* the buffer starts zeroed: padding is free */
    memcpy(out + n, data, dlen);
    return ALIGN_UP(n + dlen, 4);
}

KTEST(initramfs_unpacks_newc)
{
    char *a = kzalloc(4096);
    size_t n = 0;
    n += cpio_add(a + n, 1, S_IFDIR | 0755, 2, "./irt", "", 0);
    n += cpio_add(a + n, 2, S_IFREG | 0644, 1, "./irt/sub/file", "contents", 8);   /* parent missing */
    n += cpio_add(a + n, 3, S_IFLNK | 0777, 1, "irt/link", "sub/file", 8);
    n += cpio_add(a + n, 4, S_IFREG | 0644, 2, "irt/h1", "", 0);                    /* hard link pair */
    n += cpio_add(a + n, 4, S_IFREG | 0644, 2, "irt/h2", "shared", 6);
    n += cpio_add(a + n, 0, 0, 1, "TRAILER!!!", "", 0);
    KEXPECT_EQ(initramfs_unpack(a, n + 512), 0);                                 /* zero padding ok */
    char buf[16];
    read_str("/irt/link", buf, sizeof buf);
    KEXPECT_STREQ(buf, "contents");
    read_str("/irt/h1", buf, sizeof buf);
    KEXPECT_STREQ(buf, "shared");
    a[0] = 'X';
    KEXPECT_EQ(initramfs_unpack(a, n), -EINVAL);
    kfree(a);
}

KTEST(chacha20_rfc8439_vector)
{
    /* RFC 8439 section 2.3.2 */
    uint32_t key[8], nonce[3] = { 0x09000000, 0x4a000000, 0x00000000 };
    for (int i = 0; i < 8; i++)
        key[i] = (uint32_t)(4 * i) | (uint32_t)(4 * i + 1) << 8 | (uint32_t)(4 * i + 2) << 16 |
                 (uint32_t)(4 * i + 3) << 24;
    uint8_t out[64];
    chacha20_block(key, 1, nonce, out);
    static const uint8_t expect[16] = { 0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15,
                                        0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4 };
    KEXPECT(memcmp(out, expect, 16) == 0);
    KEXPECT_EQ(out[63], 0x4e);
}
