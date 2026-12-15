/*
 * dittofs: DittoFS on a real disk.  It runs only when the disk test
 * (tools/disktest.py) boots with a DittoFS disk mounted at DITTOFS_DIR;
 * otherwise every case passes without doing anything.
 *
 * DITTOFS_MODE says which boot this is:
 *   check   the first boot: the file system's behaviour, then files left
 *           in keep/ for the next boot
 *   verify  the second boot: keep/ survived the reboot intact, and
 *           deleting everything gives back every block and inode
 *   crash   writes until the machine is switched off under it
 *   recover after the crash: every file the crash test finished is whole,
 *           and every file it was writing holds a correct prefix
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>

static const char *root, *mode;
static char path_buf[2048];

static const char *P(const char *rel)
{
    if (snprintf(path_buf, sizeof path_buf, "%s/%s", root, rel) >= (int)sizeof path_buf) path_buf[0] = 0;
    return path_buf;
}

static bool is(const char *m) { return root && mode && strcmp(mode, m) == 0; }

/* The byte at offset i of test file `seed`. */
static uint8_t pat(unsigned seed, uint64_t i) { return (uint8_t)(((i + seed) * 2654435761u) >> 13); }

static void fill(uint8_t *buf, size_t n, unsigned seed, uint64_t off)
{
    for (size_t i = 0; i < n; i++) buf[i] = pat(seed, off + i);
}

static bool write_pattern(const char *path, unsigned seed, uint64_t size, bool sync)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    static uint8_t buf[65536];
    for (uint64_t off = 0; off < size;) {
        size_t n = size - off < sizeof buf ? (size_t)(size - off) : sizeof buf;
        fill(buf, n, seed, off);
        if (write(fd, buf, n) != (ssize_t)n) { close(fd); return false; }
        off += n;
    }
    if (sync && fsync(fd) < 0) { close(fd); return false; }
    return close(fd) == 0;
}

/* -1: unreadable; else the length of the correct prefix (== size if all). */
static long long check_pattern(const char *path, unsigned seed)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    static uint8_t buf[65536];
    uint64_t off = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) { close(fd); return -1; }
        if (n == 0) break;
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] != pat(seed, off + (uint64_t)i)) { close(fd); return (long long)(off + (uint64_t)i); }
        off += (uint64_t)n;
    }
    close(fd);
    return (long long)off;
}

static void counts(unsigned long long *blocks, unsigned long long *inodes)
{
    struct statvfs v;
    CHECK_EQ(statvfs(root, &v), 0);
    *blocks = v.f_bfree;
    *inodes = v.f_ffree;
}

static int count_entries(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d);
    return n;
}

static void rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            char child[1024];
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                snprintf(child, sizeof child, "%s/%s", path, e->d_name);
                rm_rf(child);
            }
            closedir(d);
        }
        CHECK_EQ(rmdir(path), 0);
    } else {
        CHECK_EQ(unlink(path), 0);
    }
}

/* ---- the first boot ---- */

T(setup)
{
    root = getenv("DITTOFS_DIR");
    mode = getenv("DITTOFS_MODE");
    if (!root || !mode) { root = NULL; printf("    (디스크 없음: 건너뜀)\n"); return; }
    if (!is("check")) return;
    /* The free counts with nothing but this file: verify compares. */
    int fd = open(P("free0"), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    char line[64];
    memset(line, ' ', sizeof line);
    CHECK_EQ(write(fd, line, sizeof line), (long)sizeof line);
    unsigned long long b, i;
    counts(&b, &i);
    int n = snprintf(line, sizeof line, "%llu %llu", b, i);
    CHECK_EQ(pwrite(fd, line, (size_t)n, 0), n);
    CHECK_EQ(close(fd), 0);
    CHECK_EQ(mkdir(P("t"), 0755), 0);
    CHECK_EQ(chdir(P("t")), 0);
}

T(big_file_through_indirect_blocks)
{
    if (!is("check")) return;
    unsigned long long b0, i0;
    counts(&b0, &i0);
    uint64_t size = 6 * 1024 * 1024 + 123;
    CHECK(write_pattern("big", 1, size, false));
    CHECK_EQ(check_pattern("big", 1), (long long)size);
    struct stat st;
    CHECK_EQ(stat("big", &st), 0);
    CHECK_EQ(st.st_size, (long long)size);
    uint64_t data = (size + 4095) / 4096;
    uint64_t ind = 1 + 1 + (data - 12 - 1024 + 1023) / 1024;   /* single, double, its leaves */
    CHECK_EQ(st.st_blocks, (long long)((data + ind) * 8));
    unsigned long long b1, i1;
    counts(&b1, &i1);
    CHECK_EQ(b0 - b1, data + ind);
    CHECK_EQ(i0 - i1, 1);
    /* Overwrite in the middle, across a block boundary. */
    int fd = open("big", O_RDWR);
    uint8_t buf[10000];
    fill(buf, sizeof buf, 1, 3 * 1024 * 1024 - 5000);
    for (size_t k = 0; k < sizeof buf; k++) buf[k] = (uint8_t)~buf[k];
    CHECK_EQ(pwrite(fd, buf, sizeof buf, 3 * 1024 * 1024 - 5000), (long)sizeof buf);
    uint8_t back[10000];
    CHECK_EQ(pread(fd, back, sizeof back, 3 * 1024 * 1024 - 5000), (long)sizeof back);
    CHECK(memcmp(buf, back, sizeof buf) == 0);
    close(fd);
    CHECK_EQ(unlink("big"), 0);
    counts(&b1, &i1);
    CHECK_EQ(b1, b0);
    CHECK_EQ(i1, i0);
}

T(sparse_file_through_triple_indirect)
{
    if (!is("check")) return;
    unsigned long long b0, i0;
    counts(&b0, &i0);
    int fd = open("sparse", O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    long long far = 5LL << 30;                     /* 5 GiB: past the double indirect range */
    CHECK_EQ(pwrite(fd, "A", 1, 0), 1);
    CHECK_EQ(pwrite(fd, "Z", 1, far), 1);
    struct stat st;
    CHECK_EQ(fstat(fd, &st), 0);
    CHECK_EQ(st.st_size, far + 1);
    CHECK_EQ(st.st_blocks, (2 + 3) * 8);           /* two data blocks, three indirect */
    char buf[4096];
    CHECK_EQ(pread(fd, buf, sizeof buf, 1LL << 30), (long)sizeof buf);
    bool zero = true;
    for (size_t k = 0; k < sizeof buf; k++) zero = zero && buf[k] == 0;
    CHECK(zero);
    CHECK_EQ(pread(fd, buf, 1, far), 1);
    CHECK_EQ(buf[0], 'Z');
    CHECK_EQ(lseek(fd, 0, SEEK_END), far + 1);
    CHECK_EQ(ftruncate(fd, 1), 0);
    CHECK_EQ(fstat(fd, &st), 0);
    CHECK_EQ(st.st_blocks, 8);
    close(fd);
    CHECK_EQ(unlink("sparse"), 0);
    unsigned long long b1, i1;
    counts(&b1, &i1);
    CHECK_EQ(b1, b0);
}

T(truncate_zeroes_the_tail)
{
    if (!is("check")) return;
    CHECK(write_pattern("tr", 2, 10000, false));
    CHECK_EQ(truncate("tr", 5000), 0);
    CHECK_EQ(truncate("tr", 9000), 0);
    char buf[9000];
    int fd = open("tr", O_RDONLY);
    CHECK_EQ(read(fd, buf, sizeof buf), 9000);
    close(fd);
    uint8_t want[5000];
    fill(want, sizeof want, 2, 0);
    CHECK(memcmp(buf, want, 5000) == 0);
    bool zero = true;
    for (int k = 5000; k < 9000; k++) zero = zero && buf[k] == 0;
    CHECK(zero);
    CHECK_EQ(unlink("tr"), 0);
}

T(many_files_in_one_directory)
{
    if (!is("check")) return;
    CHECK_EQ(mkdir("many", 0755), 0);
    char name[128];
    for (int i = 0; i < 400; i++) {
        snprintf(name, sizeof name, "many/a-rather-long-file-name-number-%04d", i);
        int fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0644);
        CHECK(fd >= 0);
        CHECK_EQ(write(fd, name, strlen(name)), (long)strlen(name));
        close(fd);
    }
    CHECK_EQ(count_entries("many"), 400);
    for (int i = 0; i < 400; i += 2) {
        snprintf(name, sizeof name, "many/a-rather-long-file-name-number-%04d", i);
        CHECK_EQ(unlink(name), 0);
    }
    CHECK_EQ(count_entries("many"), 200);
    struct stat st;
    CHECK_EQ(stat("many", &st), 0);
    off_t size = st.st_size;
    for (int i = 0; i < 400; i += 2) {                /* the freed slots are reused */
        snprintf(name, sizeof name, "many/a-rather-long-file-name-number-%04d", i);
        int fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0644);
        CHECK(fd >= 0);
        close(fd);
    }
    CHECK_EQ(stat("many", &st), 0);
    CHECK_EQ(st.st_size, size);
    char buf[128];
    int fd = open("many/a-rather-long-file-name-number-0399", O_RDONLY);
    CHECK_EQ(read(fd, buf, sizeof buf), 40);
    close(fd);
    CHECK_ERR(rmdir("many"), ENOTEMPTY);
}

T(rename)
{
    if (!is("check")) return;
    unsigned long long b0, i0;
    counts(&b0, &i0);
    CHECK(write_pattern("old", 3, 50000, false));
    CHECK(write_pattern("new", 4, 70000, false));
    CHECK_EQ(rename("new", "old"), 0);               /* replaces; the old file's space comes back */
    CHECK_EQ(check_pattern("old", 4), 70000);
    CHECK_ERR(access("new", F_OK), ENOENT);
    unsigned long long b1, i1;
    counts(&b1, &i1);
    CHECK_EQ(i0 - i1, 1);
    CHECK_EQ(b0 - b1, 18 + 1);                       /* 18 data blocks and an indirect one */
    CHECK_EQ(mkdir("d1", 0755), 0);
    CHECK_EQ(mkdir("d2", 0755), 0);
    CHECK_EQ(mkdir("d1/sub", 0755), 0);
    struct stat a, b;
    CHECK_EQ(stat("d1", &a), 0);
    CHECK_EQ(a.st_nlink, 3);
    CHECK_EQ(rename("d1/sub", "d2/moved"), 0);
    CHECK_EQ(stat("d1", &a), 0);
    CHECK_EQ(a.st_nlink, 2);
    CHECK_EQ(stat("d2", &a), 0);
    CHECK_EQ(a.st_nlink, 3);
    CHECK_EQ(stat("d2/moved/..", &b), 0);
    CHECK_EQ(b.st_ino, a.st_ino);                    /* ".." follows the move */
    CHECK_EQ(mkdir("d1/empty", 0755), 0);
    CHECK_EQ(rename("d2/moved", "d1/empty"), 0);     /* over an empty directory */
    CHECK_EQ(mkdir("d2/full", 0755), 0);
    CHECK_EQ(mkdir("d2/full/x", 0755), 0);
    CHECK_ERR(rename("d1/empty", "d2/full"), ENOTEMPTY);
    CHECK_ERR(rename("d2", "d2/full/x/inside"), EINVAL);
    CHECK_ERR(rename("old", "d2"), EISDIR);
    CHECK_EQ(rename("old", "old"), 0);
}

T(hard_links_and_unlinked_open_files)
{
    if (!is("check")) return;
    unsigned long long b0, i0;
    counts(&b0, &i0);
    CHECK(write_pattern("l1", 5, 20000, false));
    CHECK_EQ(link("l1", "l2"), 0);
    struct stat st;
    CHECK_EQ(stat("l2", &st), 0);
    CHECK_EQ(st.st_nlink, 2);
    CHECK_EQ(unlink("l1"), 0);
    CHECK_EQ(stat("l2", &st), 0);
    CHECK_EQ(st.st_nlink, 1);
    int fd = open("l2", O_RDWR);
    CHECK_EQ(unlink("l2"), 0);                       /* open but nameless: an orphan */
    CHECK_EQ(fstat(fd, &st), 0);
    CHECK_EQ(st.st_nlink, 0);
    CHECK_EQ(pwrite(fd, "more", 4, 20000), 4);
    char buf[4];
    CHECK_EQ(pread(fd, buf, 4, 20000), 4);
    CHECK(memcmp(buf, "more", 4) == 0);
    unsigned long long b1, i1;
    counts(&b1, &i1);
    CHECK(b1 < b0);
    CHECK_EQ(close(fd), 0);                          /* now the space comes back */
    counts(&b1, &i1);
    CHECK_EQ(b1, b0);
    CHECK_EQ(i1, i0);
}

T(symlinks_short_and_long)
{
    if (!is("check")) return;
    char longer[300];
    memset(longer, 'q', 200);
    longer[200] = 0;
    CHECK_EQ(symlink("short/target", "s1"), 0);
    CHECK_EQ(symlink(longer, "s2"), 0);
    char buf[300];
    CHECK_EQ(readlink("s1", buf, sizeof buf), 12);
    CHECK(memcmp(buf, "short/target", 12) == 0);
    CHECK_EQ(readlink("s2", buf, sizeof buf), 200);
    CHECK(memcmp(buf, longer, 200) == 0);
    struct stat st;
    CHECK_EQ(lstat("s1", &st), 0);
    CHECK_EQ(st.st_blocks, 0);
    CHECK_EQ(lstat("s2", &st), 0);
    CHECK_EQ(st.st_blocks, 8);
}

T(filling_the_disk)
{
    if (!is("check")) return;
    unsigned long long b0, i0;
    counts(&b0, &i0);
    int fd = open("fill", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    static char buf[65536];
    memset(buf, 'F', sizeof buf);
    long long total = 0;
    ssize_t n;
    errno = 0;
    while ((n = write(fd, buf, sizeof buf)) > 0) total += n;
    CHECK_EQ(n, -1);
    CHECK_EQ(errno, ENOSPC);
    errno = 0;
    CHECK(total > 4 * 1024 * 1024);
    unsigned long long b1, i1;
    counts(&b1, &i1);
    CHECK(b1 < 16);
    CHECK_EQ(close(fd), 0);
    CHECK_EQ(unlink("fill"), 0);
    counts(&b1, &i1);
    CHECK_EQ(b1, b0);
}

T(leave_files_for_the_next_boot)
{
    if (!is("check")) return;
    CHECK_EQ(mkdir(P("keep"), 0755), 0);
    CHECK_EQ(chdir(P("keep")), 0);
    CHECK(write_pattern("pattern", 7, 3 * 1024 * 1024 + 7, true));
    CHECK_EQ(mkdir("sub", 0750), 0);
    for (int i = 0; i < 50; i++) {
        char name[64];
        snprintf(name, sizeof name, "sub/f%02d", i);
        CHECK(write_pattern(name, 100 + (unsigned)i, (uint64_t)i * 1000, false));
    }
    CHECK_EQ(symlink("sub/f10", "link"), 0);
    CHECK_EQ(link("pattern", "hard"), 0);
    CHECK_EQ(chmod("pattern", 0640), 0);
    CHECK_EQ(chown("sub/f01", 1234, 5678), 0);
    struct timespec ts[2] = { { 1000000000, 123456789 }, { 1234567890, 987654321 } };
    CHECK_EQ(utimensat(AT_FDCWD, "sub/f02", ts, 0), 0);
    int fd = open("한글 이름.txt", O_WRONLY | O_CREAT, 0644);
    CHECK_EQ(write(fd, "안녕하세요\n", 16), 16);
    close(fd);
    sync();
}

/* ---- the second boot ---- */

T(files_survive_a_reboot)
{
    if (!is("verify")) return;
    CHECK_EQ(chdir(P("keep")), 0);
    CHECK_EQ(check_pattern("pattern", 7), 3 * 1024 * 1024 + 7);
    struct stat st, st2;
    CHECK_EQ(stat("pattern", &st), 0);
    CHECK_EQ(st.st_mode & 07777, 0640);
    CHECK_EQ(st.st_nlink, 2);
    CHECK_EQ(stat("hard", &st2), 0);
    CHECK_EQ(st.st_ino, st2.st_ino);
    for (int i = 0; i < 50; i++) {
        char name[64];
        snprintf(name, sizeof name, "sub/f%02d", i);
        CHECK_EQ(check_pattern(name, 100 + (unsigned)i), i * 1000);
    }
    CHECK_EQ(stat("sub/f01", &st), 0);
    CHECK_EQ(st.st_uid, 1234);
    CHECK_EQ(st.st_gid, 5678);
    CHECK_EQ(stat("sub/f02", &st), 0);
    CHECK_EQ(st.st_atim.tv_sec, 1000000000);
    CHECK_EQ(st.st_atim.tv_nsec, 123456789);
    CHECK_EQ(st.st_mtim.tv_sec, 1234567890);
    CHECK_EQ(st.st_mtim.tv_nsec, 987654321);
    CHECK_EQ(stat("sub", &st), 0);
    CHECK_EQ(st.st_mode & 07777, 0750);
    char buf[64];
    CHECK_EQ(readlink("link", buf, sizeof buf), 7);
    CHECK_EQ(check_pattern("link", 110), 10000);
    int fd = open("한글 이름.txt", O_RDONLY);
    CHECK_EQ(read(fd, buf, sizeof buf), 16);
    close(fd);
    CHECK(memcmp(buf, "안녕하세요\n", 16) == 0);
    CHECK_EQ(count_entries(P("t/many")), 400);
}

T(deleting_everything_gives_every_block_back)
{
    if (!is("verify")) return;
    CHECK_EQ(chdir(root), 0);
    DIR *d = opendir(root);
    CHECK(d != NULL);
    struct dirent *e;
    char victims[16][256];
    int nv = 0;
    while (d && (e = readdir(d)) && nv < 16)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && strcmp(e->d_name, "free0") &&
            strcmp(e->d_name, "lost+found"))
            snprintf(victims[nv++], sizeof victims[0], "%s", e->d_name);
    if (d) closedir(d);
    CHECK(nv >= 3);                                  /* keep, t, files-test */
    for (int k = 0; k < nv; k++) rm_rf(P(victims[k]));
    char line[65] = { 0 };
    int fd = open(P("free0"), O_RDONLY);
    CHECK_EQ(read(fd, line, 64), 64);
    close(fd);
    unsigned long long b0 = 0, i0 = 0, b1, i1;
    CHECK_EQ(sscanf(line, "%llu %llu", &b0, &i0), 2);
    counts(&b1, &i1);
    CHECK_EQ(b1, b0);
    CHECK_EQ(i1, i0);
}

/* ---- the crash test ---- */

T(write_until_switched_off)
{
    if (!is("crash")) return;
    CHECK_EQ(mkdir(P("crash"), 0755), 0);
    CHECK_EQ(chdir(P("crash")), 0);
    int hold = open("orphan", O_RDWR | O_CREAT, 0644);   /* left open and nameless */
    CHECK(write_pattern("orphan", 9, 300000, false));
    unlink("orphan");
    printf("    crash: 쓰기 시작\n");
    char name[64], tmp[64];
    for (unsigned i = 0;; i++) {
        /* Finished files: written, synced, then renamed into place. */
        snprintf(tmp, sizeof tmp, "tmp%u", i % 7);
        snprintf(name, sizeof name, "done%u", i % 40);
        uint64_t size = 1000 + (uint64_t)(i * 7919) % 200000;
        if (!write_pattern(tmp, i, size, true) || rename(tmp, name) < 0) break;
        int s = open("sizes", O_WRONLY | O_CREAT | O_APPEND, 0644);
        char line[64];
        int n = snprintf(line, sizeof line, "%s %u %llu\n", name, i, (unsigned long long)size);
        if (s < 0 || write(s, line, (size_t)n) != n || fsync(s) < 0) break;
        close(s);
        /* An unfinished file, never synced. */
        snprintf(name, sizeof name, "partial%u", i % 5);
        write_pattern(name, 1000 + i % 5, 100000, false);
        if (i % 13 == 0) {
            snprintf(name, sizeof name, "partial%u", (i / 13) % 5);
            unlink(name);
        }
        if (i % 25 == 0) printf("    crash: %u\n", i);
    }
    close(hold);
    CHECK(!"the crash test should be switched off, not finish");
}

T(after_the_crash)
{
    if (!is("recover")) return;
    CHECK_EQ(chdir(P("crash")), 0);
    CHECK_ERR(access("orphan", F_OK), ENOENT);
    /* The last line of sizes for each name is its contents now. */
    FILE *f = fopen("sizes", "r");
    CHECK(f != NULL);
    if (!f) return;
    static struct { unsigned seed; unsigned long long size; bool have; } want[40];
    char name[64];
    unsigned seed;
    unsigned long long size;
    int lines = 0;
    while (fscanf(f, "%63s %u %llu", name, &seed, &size) == 3) {
        int k = atoi(name + 4);
        if (k >= 0 && k < 40) want[k] = (typeof(want[0])){ seed, size, true };
        lines++;
    }
    fclose(f);
    printf("    %d개의 완료 기록\n", lines);
    CHECK(lines > 0);
    for (int k = 0; k < 40; k++) {
        if (!want[k].have) continue;
        snprintf(name, sizeof name, "done%d", k);
        /* The rename after the sizes line can be lost, never the file:
         * done<k> is the recorded version or, if a newer one was renamed
         * in after the record, that newer one (which was synced). */
        long long got = check_pattern(name, want[k].seed);
        struct stat st;
        CHECK_EQ(stat(name, &st), 0);
        if (got != (long long)want[k].size) {
            /* Must then be a complete newer version: some seed > recorded. */
            bool ok = false;
            for (unsigned s2 = want[k].seed + 40; s2 < want[k].seed + 40 * 4 && !ok; s2 += 40)
                ok = check_pattern(name, s2) == st.st_size && st.st_size == (off_t)(1000 + (uint64_t)(s2 * 7919) % 200000);
            if (!ok) printf("    %s: %lld of %llu bytes right\n", name, got, want[k].size);
            CHECK(ok);
        }
    }
    for (int k = 0; k < 5; k++) {
        snprintf(name, sizeof name, "partial%d", k);
        struct stat st;
        if (stat(name, &st) < 0) continue;
        long long got = check_pattern(name, 1000 + (unsigned)k);
        if (got != st.st_size) printf("    %s: %lld of %lld bytes right\n", name, got, (long long)st.st_size);
        CHECK_EQ(got, st.st_size);                    /* a prefix, never garbage */
    }
}

T_MAIN("dittofs",
       TCASE(setup),
       TCASE(big_file_through_indirect_blocks),
       TCASE(sparse_file_through_triple_indirect),
       TCASE(truncate_zeroes_the_tail),
       TCASE(many_files_in_one_directory),
       TCASE(rename),
       TCASE(hard_links_and_unlinked_open_files),
       TCASE(symlinks_short_and_long),
       TCASE(filling_the_disk),
       TCASE(leave_files_for_the_next_boot),
       TCASE(files_survive_a_reboot),
       TCASE(deleting_everything_gives_every_block_back),
       TCASE(write_until_switched_off),
       TCASE(after_the_crash))
