/*
 * fsstress: exercises a file system through plain POSIX calls and checks
 * every byte it reads back.  It is built for Linux (static, with musl)
 * and runs unmodified on Ditto, which is part of the point.
 *
 *     fsstress write DIR     make the files below in DIR, checking as it goes
 *     fsstress verify DIR    check the state `write` left (after a remount)
 *
 * File contents follow pattern(), which tools/ext4test.py mirrors to check
 * the same files from the host with debugfs.
 *
 * What it does, and why:
 *   frag_a, frag_b   written a block at a time, in turn, so each file is
 *                    in hundreds of pieces: extent trees grow past the
 *                    inode, split leaves and gain levels (ext2/3: indirect
 *                    and double indirect blocks)
 *   sparse           a block at 0 and one past 64 MiB: holes read as zeros
 *   trunc            1 MiB, cut to 100003 bytes, grown to 300000: the cut
 *                    tail of the last block reads as zeros
 *   many/            500 names added to a directory that may be hashed,
 *                    300 removed, 100 renamed
 *   tree/            nested directories made and removed, link counts
 *   links            short and long symlinks, hard links
 *   frag_b is then deleted, giving back its blocks and tree nodes
 *
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BS 4096
#define FRAG_BLOCKS 1500
#define SPARSE_FAR (64ll << 20)

static int failures;
static char dir[512];

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("fsstress: FAIL: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    failures++;
}

static const char *P(const char *fmt, ...)
{
    static char bufs[4][1024];
    static int n;
    char *b = bufs[n++ & 3];
    int k = snprintf(b, 1024, "%s/", dir);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b + k, 1024 - k, fmt, ap);
    va_end(ap);
    return b;
}

/* Byte o of a file with this seed (tools/ext4test.py has the same). */
static uint8_t pattern(uint32_t seed, uint64_t o)
{
    uint64_t x = (o >> 12) * 2654435761u + seed * 40503u;
    return (uint8_t)(x >> 7) ^ (uint8_t)(o * 13);
}

static void fill(uint8_t *b, uint32_t seed, uint64_t off, size_t n)
{
    for (size_t i = 0; i < n; i++) b[i] = pattern(seed, off + i);
}

static int must(int r, const char *what)
{
    if (r < 0) fail("%s: %s", what, strerror(errno));
    return r;
}

static void check_range(const char *name, uint32_t seed, uint64_t from, uint64_t n, bool zero)
{
    int fd = open(name, O_RDONLY);
    if (fd < 0) { fail("open %s: %s", name, strerror(errno)); return; }
    static uint8_t got[BS], want[BS];
    for (uint64_t done = 0; done < n; ) {
        size_t k = n - done < BS ? n - done : BS;
        ssize_t r = pread(fd, got, k, (off_t)(from + done));
        if (r != (ssize_t)k) { fail("read %s at %llu: %zd", name, (unsigned long long)(from + done), r); break; }
        if (zero) memset(want, 0, k);
        else fill(want, seed, from + done, k);
        if (memcmp(got, want, k)) {
            size_t i = 0;
            while (got[i] == want[i]) i++;
            fail("%s: byte %llu is %u, not %u", name, (unsigned long long)(from + done + i), got[i], want[i]);
            break;
        }
        done += k;
    }
    close(fd);
}

static void check_size(const char *name, long long size)
{
    struct stat st;
    if (stat(name, &st) < 0) { fail("stat %s: %s", name, strerror(errno)); return; }
    if (st.st_size != size) fail("%s: size %lld, not %lld", name, (long long)st.st_size, size);
}

static int count_entries(const char *name, const char *prefix)
{
    DIR *d = opendir(name);
    if (!d) { fail("opendir %s: %s", name, strerror(errno)); return -1; }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, prefix, strlen(prefix))) n++;
    closedir(d);
    return n;
}

static void write_frag(void)
{
    int a = must(open(P("frag_a"), O_WRONLY | O_CREAT | O_TRUNC, 0644), "create frag_a");
    int b = must(open(P("frag_b"), O_WRONLY | O_CREAT | O_TRUNC, 0644), "create frag_b");
    static uint8_t buf[BS];
    for (int i = 0; i < FRAG_BLOCKS; i++) {
        fill(buf, 1, (uint64_t)i * BS, BS);
        if (write(a, buf, BS) != BS) { fail("write frag_a block %d", i); break; }
        fill(buf, 2, (uint64_t)i * BS, BS);
        if (write(b, buf, BS) != BS) { fail("write frag_b block %d", i); break; }
    }
    close(a);
    close(b);
    check_range(P("frag_a"), 1, 0, (uint64_t)FRAG_BLOCKS * BS, false);
    check_range(P("frag_b"), 2, 0, (uint64_t)FRAG_BLOCKS * BS, false);
}

static void write_sparse(void)
{
    int fd = must(open(P("sparse"), O_RDWR | O_CREAT | O_TRUNC, 0644), "create sparse");
    static uint8_t buf[BS];
    fill(buf, 3, 0, BS);
    pwrite(fd, buf, BS, 0);
    fill(buf, 3, SPARSE_FAR, BS);
    pwrite(fd, buf, BS, SPARSE_FAR);
    close(fd);
}

static void check_sparse(void)
{
    check_size(P("sparse"), SPARSE_FAR + BS);
    check_range(P("sparse"), 3, 0, BS, false);
    check_range(P("sparse"), 3, BS, 1 << 20, true);
    check_range(P("sparse"), 3, SPARSE_FAR - BS, BS, true);
    check_range(P("sparse"), 3, SPARSE_FAR, BS, false);
    struct stat st;
    if (!stat(P("sparse"), &st) && st.st_blocks > 64) fail("sparse: %lld blocks allocated", (long long)st.st_blocks);
}

static void write_trunc(void)
{
    int fd = must(open(P("trunc"), O_RDWR | O_CREAT | O_TRUNC, 0644), "create trunc");
    static uint8_t buf[BS];
    for (int i = 0; i < 256; i++) {
        fill(buf, 4, (uint64_t)i * BS, BS);
        write(fd, buf, BS);
    }
    must(ftruncate(fd, 100003), "ftruncate down");
    must(ftruncate(fd, 300000), "ftruncate up");
    close(fd);
}

static void check_trunc(void)
{
    check_size(P("trunc"), 300000);
    check_range(P("trunc"), 4, 0, 100003, false);
    check_range(P("trunc"), 4, 100003, 300000 - 100003, true);
}

static void write_many(void)
{
    mkdir(P("many"), 0755);
    for (int i = 0; i < 500; i++) {
        int fd = open(P("many/new-%04d-with-a-longer-name", i), O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0) { fail("create many/new-%d: %s", i, strerror(errno)); break; }
        dprintf(fd, "%d\n", i);
        close(fd);
    }
    for (int i = 0; i < 300; i++)
        if (unlink(P("many/new-%04d-with-a-longer-name", i))) fail("unlink many/new-%d: %s", i, strerror(errno));
    for (int i = 300; i < 400; i++)
        if (rename(P("many/new-%04d-with-a-longer-name", i), P("many/moved-%04d", i)))
            fail("rename many/new-%d: %s", i, strerror(errno));
}

static void check_many(void)
{
    if (count_entries(P("many"), "new-") != 100) fail("many: %d new- names, not 100", count_entries(P("many"), "new-"));
    if (count_entries(P("many"), "moved-") != 100) fail("many: wrong number of moved- names");
    char got[32];
    for (int i = 300; i < 500; i += 37) {
        const char *n = i < 400 ? P("many/moved-%04d", i) : P("many/new-%04d-with-a-longer-name", i);
        int fd = open(n, O_RDONLY);
        if (fd < 0) { fail("open %s: %s", n, strerror(errno)); continue; }
        ssize_t r = read(fd, got, sizeof got - 1);
        close(fd);
        got[r > 0 ? r : 0] = 0;
        if (atoi(got) != i) fail("%s holds %s", n, got);
    }
}

static void write_tree(void)
{
    must(mkdir(P("tree"), 0755), "mkdir tree");
    for (int i = 0; i < 20; i++) {
        must(mkdir(P("tree/d%d", i), 0755), "mkdir tree/d");
        must(mkdir(P("tree/d%d/inner", i), 0700), "mkdir inner");
    }
    for (int i = 0; i < 10; i++) {
        must(rmdir(P("tree/d%d/inner", i)), "rmdir inner");
        must(rmdir(P("tree/d%d", i)), "rmdir d");
    }
    must(rename(P("tree/d19"), P("tree/d10/moved")), "rename dir across");
    if (rmdir(P("tree/d10")) == 0 || errno != ENOTEMPTY) fail("rmdir of a full directory did not say ENOTEMPTY");
}

static void check_tree(void)
{
    struct stat st;
    if (stat(P("tree"), &st)) { fail("stat tree"); return; }
    if (st.st_nlink != 2 + 9) fail("tree: %lu links, not 11", (unsigned long)st.st_nlink);
    if (stat(P("tree/d10"), &st) || st.st_nlink != 4) fail("tree/d10: wrong link count");
    if (stat(P("tree/d10/moved/inner"), &st) || !S_ISDIR(st.st_mode) || (st.st_mode & 0777) != 0700)
        fail("tree/d10/moved/inner is wrong");
    int fd = open(P("tree/d10/moved/.."), O_RDONLY | O_DIRECTORY);
    if (fd < 0) fail("tree/d10/moved/.. does not open");
    else close(fd);
}

static void write_links(void)
{
    char longt[200];
    memset(longt, 'L', sizeof longt - 1);
    longt[sizeof longt - 1] = 0;
    must(symlink("frag_a", P("short_link")), "symlink short");
    must(symlink(longt, P("long_link")), "symlink long");
    must(link(P("trunc"), P("trunc_again")), "link");
}

static void check_links(void)
{
    char got[256];
    ssize_t n = readlink(P("short_link"), got, sizeof got);
    if (n != 6 || memcmp(got, "frag_a", 6)) fail("short_link reads wrong");
    n = readlink(P("long_link"), got, sizeof got);
    if (n != 199 || got[0] != 'L' || got[198] != 'L') fail("long_link reads wrong (%zd)", n);
    struct stat a, b;
    if (stat(P("trunc"), &a) || stat(P("trunc_again"), &b) || a.st_ino != b.st_ino || a.st_nlink != 2)
        fail("trunc_again is not a second name of trunc");
    check_range(P("short_link"), 1, 0, BS, false);
}

int main(int argc, char **argv)
{
    if (argc != 3 || (strcmp(argv[1], "write") && strcmp(argv[1], "verify"))) {
        fprintf(stderr, "usage: fsstress write|verify DIR\n");
        return 2;
    }
    snprintf(dir, sizeof dir, "%s", argv[2]);
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!strcmp(argv[1], "write")) {
        write_frag();
        write_sparse();
        check_sparse();
        write_trunc();
        check_trunc();
        write_many();
        check_many();
        write_tree();
        check_tree();
        write_links();
        check_links();
        must(unlink(P("frag_b")), "unlink frag_b");
        sync();
    } else {
        check_range(P("frag_a"), 1, 0, (uint64_t)FRAG_BLOCKS * BS, false);
        if (access(P("frag_b"), F_OK) == 0) fail("frag_b is still there");
        check_sparse();
        check_trunc();
        check_many();
        check_tree();
        check_links();
    }
    printf("fsstress: %s %s: %s\n", argv[1], dir, failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
