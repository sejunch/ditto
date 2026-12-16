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
 *     fsstress write|verify DIR fat
 *
 * is the same for FAT, which has no links, holes, owners or modes: the
 * links are left out, the sparse file must read as zeros where nothing
 * was written (FAT fills the gap), and names/ checks long names (Korean,
 * an emoji, 200 characters), case-insensitive lookups and 8.3 names.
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
#define SPARSE_FAR (fat ? (8ll << 20) : (64ll << 20))

static int failures;
static char dir[512];
static bool fat;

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
    if (!fat && !stat(P("sparse"), &st) && st.st_blocks > 64) fail("sparse: %lld blocks allocated", (long long)st.st_blocks);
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
    if (stat(P("tree/d10/moved/inner"), &st) || !S_ISDIR(st.st_mode) || (!fat && (st.st_mode & 0777) != 0700))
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

/* FAT: long and short names, case. */
static const char *const names[] = {
    "한글 이름 테스트.txt", "MixedCase.Name", "UPPER.TXT", "lower.txt", "name with   spaces",
    "\xF0\x9F\x98\x80 smile.txt", "dots.in.the.name.tar.gz", ".hidden-start", "x",
};

static void long200(char *out)
{
    for (int i = 0; i < 200; i++) out[i] = (char)('a' + i % 26);
    out[200] = 0;
}

static void put_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) { fail("create %s: %s", path, strerror(errno)); return; }
    if (write(fd, text, strlen(text)) != (ssize_t)strlen(text)) fail("write %s", path);
    close(fd);
}

static void check_text(const char *path, const char *text)
{
    char got[512];
    int fd = open(path, O_RDONLY);
    if (fd < 0) { fail("open %s: %s", path, strerror(errno)); return; }
    ssize_t n = read(fd, got, sizeof got - 1);
    close(fd);
    got[n > 0 ? n : 0] = 0;
    if (strcmp(got, text)) fail("%s holds \"%s\"", path, got);
}

static void write_names(void)
{
    must(mkdir(P("names"), 0755), "mkdir names");
    char l[256];
    long200(l);
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) put_text(P("names/%s", names[i]), names[i]);
    put_text(P("names/%s", l), "long");
    /* Another case of an existing name is the same name. */
    int fd = open(P("names/MIXEDCASE.NAME"), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd >= 0 || errno != EEXIST) fail("creating MIXEDCASE.NAME beside MixedCase.Name did not say EEXIST");
    if (fd >= 0) close(fd);
    must(rename(P("names/lower.txt"), P("names/Renamed Lower.txt")), "rename lower.txt");
    /* Names a FAT volume cannot hold. */
    if (open(P("names/a:b"), O_WRONLY | O_CREAT, 0644) >= 0 || errno != EINVAL) fail("a:b was accepted");
}

static void check_names(void)
{
    char l[256];
    long200(l);
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        if (!strcmp(names[i], "lower.txt")) continue;
        check_text(P("names/%s", names[i]), names[i]);
    }
    check_text(P("names/%s", l), "long");
    check_text(P("names/Renamed Lower.txt"), "lower.txt");
    check_text(P("names/upper.txt"), "UPPER.TXT");
    check_text(P("names/mixedcase.NAME"), "MixedCase.Name");
    if (access(P("names/lower.txt"), F_OK) == 0) fail("lower.txt is still there after the rename");
    /* readdir gives the names exactly as they were made. */
    int found = 0;
    DIR *d = opendir(P("names"));
    struct dirent *e;
    while (d && (e = readdir(d)))
        for (size_t i = 0; i < sizeof names / sizeof *names; i++)
            if (!strcmp(e->d_name, names[i]) || !strcmp(e->d_name, l) || !strcmp(e->d_name, "Renamed Lower.txt")) {
                found++;
                break;
            }
    if (d) closedir(d);
    if (found != (int)(sizeof names / sizeof *names) + 1) fail("names: readdir shows %d of the names", found);
}

/* sum DIR: one line per file, "crc32 size path", in readdir order, then
 * per directory sorted by the caller. CRC-32 is zlib's, so the host can
 * compute the same with zlib.crc32. */
static uint32_t crc_table[256];

static uint32_t crc32_buf(uint32_t c, const unsigned char *p, size_t n)
{
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            crc_table[i] = v;
        }
    c = ~c;
    while (n--) c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

static bool sum_full;          /* also modes, link counts, owners, symlink targets */

static void sum_tree(const char *path, const char *rel)
{
    DIR *d = opendir(path);
    if (!d) { fail("opendir %s: %s", path, strerror(errno)); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[4096], r[4096];
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        snprintf(r, sizeof r, "%s/%s", rel, e->d_name);
        struct stat st;
        if (lstat(full, &st)) { fail("stat %s: %s", full, strerror(errno)); continue; }
        if (S_ISLNK(st.st_mode)) {
            char t[4096];
            ssize_t n = readlink(full, t, sizeof t - 1);
            if (n < 0) { fail("readlink %s: %s", full, strerror(errno)); continue; }
            t[n] = 0;
            printf("link %s -> %s\n", r, t);
            continue;
        }
        if (sum_full)
            printf("meta %s %o %lu %u %u\n", r, (unsigned)st.st_mode & 07777,
                   (unsigned long)st.st_nlink, (unsigned)st.st_uid, (unsigned)st.st_gid);
        if (S_ISDIR(st.st_mode)) {
            printf("dir %s\n", r);
            sum_tree(full, r);
            continue;
        }
        int fd = open(full, O_RDONLY);
        if (fd < 0) { fail("open %s: %s", full, strerror(errno)); continue; }
        static unsigned char buf[65536];
        uint32_t c = 0;
        uint64_t total = 0;
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0) { c = crc32_buf(c, buf, n); total += n; }
        if (n < 0) fail("read %s: %s", full, strerror(errno));
        close(fd);
        if (total != (uint64_t)st.st_size)
            fail("%s: read %llu bytes, size says %llu", full,
                 (unsigned long long)total, (unsigned long long)st.st_size);
        printf("%08x %llu %s\n", c, (unsigned long long)total, r);
    }
    closedir(d);
}

int main(int argc, char **argv)
{
    if ((argc == 3 || (argc == 4 && !strcmp(argv[3], "full"))) && !strcmp(argv[1], "sum")) {
        sum_full = argc == 4;
        setvbuf(stdout, NULL, _IOFBF, 1 << 16);
        sum_tree(argv[2], "");
        printf("fsstress: sum %s: %s\n", argv[2], failures ? "FAILED" : "ok");
        return failures ? 1 : 0;
    }
    fat = argc == 4 && !strcmp(argv[3], "fat");
    if ((argc != 3 && !fat) || (strcmp(argv[1], "write") && strcmp(argv[1], "verify"))) {
        fprintf(stderr, "usage: fsstress write|verify DIR [fat] | fsstress sum DIR [full]\n");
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
        if (fat) {
            write_names();
            check_names();
        } else {
            write_links();
            check_links();
        }
        must(unlink(P("frag_b")), "unlink frag_b");
        sync();
    } else {
        check_range(P("frag_a"), 1, 0, (uint64_t)FRAG_BLOCKS * BS, false);
        if (access(P("frag_b"), F_OK) == 0) fail("frag_b is still there");
        check_sparse();
        check_trunc();
        check_many();
        check_tree();
        if (fat) check_names();
        else check_links();
    }
    printf("fsstress: %s %s: %s\n", argv[1], dir, failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
