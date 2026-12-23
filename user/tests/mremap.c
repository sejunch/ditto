/*
 * mremap: growing and moving mappings.
 *
 * apt builds its package cache in a mapping it grows with
 * mremap(MREMAP_MAYMOVE), 1 MiB at a time, to well over 100 MiB for the
 * full archive; the mapping is MAP_SHARED and anonymous.  When the pages
 * above it are taken the kernel has to move it, and a shared mapping has
 * to stay shared (with forked children) and keep its contents when it
 * moves.  These tests grow and move anonymous and file mappings, private
 * and shared, large ones included, and check contents and sharing.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <fcntl.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define MB (1024UL * 1024UL)
#define PGSZ 4096UL

/* Mark every page with its number (and a salt). */
static void fill(uint8_t *p, size_t len, uint32_t salt)
{
    for (size_t o = 0; o < len; o += PGSZ) *(uint32_t *)(p + o) = (uint32_t)(o / PGSZ) ^ salt;
}

static size_t bad_pages(const uint8_t *p, size_t len, uint32_t salt)
{
    size_t bad = 0;
    for (size_t o = 0; o < len; o += PGSZ)
        if (*(const uint32_t *)(p + o) != ((uint32_t)(o / PGSZ) ^ salt)) bad++;
    return bad;
}

/* A page right after [p, p + len), so the mapping cannot grow in place. */
static void *block_after(void *p, size_t len)
{
    void *b = mmap((uint8_t *)p + len, PGSZ, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    return b == MAP_FAILED ? NULL : b;
}

static bool zero(const uint8_t *p, size_t len)
{
    for (size_t i = 0; i < len; i += 512)
        if (p[i]) return false;
    return true;
}

T(anon_private_move)
{
    size_t len = 64 * MB;
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED) return;
    fill(p, len, 0x1234);
    void *b = block_after(p, len);
    CHECK(b != NULL);
    uint8_t *q = mremap(p, len, 2 * len, MREMAP_MAYMOVE);
    CHECK(q != MAP_FAILED);
    if (q == MAP_FAILED) return;
    CHECK(q != p);
    CHECK_EQ(bad_pages(q, len, 0x1234), 0);
    CHECK(zero(q + len, len));
    q[2 * len - 1] = 7;
    CHECK_EQ(q[2 * len - 1], 7);
    /* the old place is gone */
    CHECK(mmap(p, PGSZ, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == p);
    munmap(p, PGSZ);
    munmap(q, 2 * len);
    if (b) munmap(b, PGSZ);
}

/* What apt does: start at 24 MiB, grow by 1 MiB a time, with something
 * mapped after the cache each time, to 120 MiB. */
T(apt_like_growth)
{
    size_t len = 24 * MB;
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED) return;
    fill(p, len, 0xa9);
    void *blocks[200];
    int nb = 0;
    int moves = 0;
    while (len < 120 * MB) {
        void *b = block_after(p, len);
        if (b && nb < 200) blocks[nb++] = b;
        uint8_t *q = mremap(p, len, len + MB, MREMAP_MAYMOVE);
        CHECK(q != MAP_FAILED);
        if (q == MAP_FAILED) break;
        if (q != p) moves++;
        for (size_t o = len; o < len + MB; o += PGSZ) *(uint32_t *)(q + o) = (uint32_t)(o / PGSZ) ^ 0xa9;
        p = q;
        len += MB;
    }
    CHECK_EQ(len, 120 * MB);
    CHECK(moves > 50);
    CHECK_EQ(bad_pages(p, len, 0xa9), 0);
    munmap(p, len);
    for (int i = 0; i < nb; i++) munmap(blocks[i], PGSZ);
}

/* A MAP_SHARED anonymous mapping moved by the parent is still the memory
 * the child sees. */
T(anon_shared_stays_shared)
{
    size_t len = 16 * MB;
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED) return;
    fill(p, len, 0x55);
    int go[2], back[2];
    CHECK(pipe(go) == 0 && pipe(back) == 0);
    pid_t pid = fork();
    if (pid == 0) {
        char c;
        if (read(go[0], &c, 1) != 1) _exit(10);
        /* the parent wrote these after moving its mapping */
        if (*(volatile uint32_t *)(p + 5 * MB) != 0xfeedface) _exit(11);
        if (bad_pages(p, 4 * MB, 0x55)) _exit(12);
        *(volatile uint32_t *)(p + 7 * MB) = 0xc0ffee;
        if (write(back[1], "x", 1) != 1) _exit(13);
        _exit(0);
    }
    CHECK(pid > 0);
    void *b = block_after(p, len);
    uint8_t *q = mremap(p, len, 2 * len, MREMAP_MAYMOVE);
    CHECK(q != MAP_FAILED && q != p);
    if (q == MAP_FAILED) q = p;
    *(volatile uint32_t *)(q + 5 * MB) = 0xfeedface;
    CHECK(write(go[1], "x", 1) == 1);
    char c;
    CHECK(read(back[0], &c, 1) == 1);
    CHECK_EQ(*(volatile uint32_t *)(q + 7 * MB), 0xc0ffee);
    int st = -1;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
    munmap(q, q == p ? len : 2 * len);
    if (b) munmap(b, PGSZ);
    close(go[0]); close(go[1]); close(back[0]); close(back[1]);
}

/* A private file mapping: the pages changed in memory move with it, the
 * rest still reads the file. */
T(file_private_move)
{
    const char *path = "/tmp/mremap-file";
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd < 0) return;
    size_t len = 8 * MB;
    uint8_t *page = malloc(PGSZ);
    for (size_t o = 0; o < 2 * len; o += PGSZ) {
        memset(page, 0, PGSZ);
        *(uint32_t *)page = (uint32_t)(o / PGSZ) ^ 0x77;
        CHECK(pwrite(fd, page, PGSZ, (off_t)o) == (ssize_t)PGSZ);
    }
    free(page);
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED) { close(fd); return; }
    CHECK_EQ(bad_pages(p, len, 0x77), 0);
    p[100] = 42;                               /* a private copy of page 0 */
    void *b = block_after(p, len);
    uint8_t *q = mremap(p, len, 2 * len, MREMAP_MAYMOVE);
    CHECK(q != MAP_FAILED && q != p);
    if (q != MAP_FAILED) {
        CHECK_EQ(q[100], 42);
        CHECK_EQ(bad_pages(q, 2 * len, 0x77), 0);  /* the grown part comes from the file too */
        munmap(q, 2 * len);
    }
    uint8_t c = 0;
    CHECK(pread(fd, &c, 1, 100) == 1);
    CHECK_EQ(c, 0);                            /* private: the file is unchanged */
    if (b) munmap(b, PGSZ);
    close(fd);
    unlink(path);
}

/* A shared mapping of a memfd: writes through the moved mapping reach the file. */
T(file_shared_move)
{
    int fd = memfd_create("mremap", 0);
    CHECK(fd >= 0);
    if (fd < 0) return;
    size_t len = 8 * MB;
    CHECK(ftruncate(fd, (off_t)(2 * len)) == 0);
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED) { close(fd); return; }
    fill(p, len, 0x31);
    void *b = block_after(p, len);
    uint8_t *q = mremap(p, len, 2 * len, MREMAP_MAYMOVE);
    CHECK(q != MAP_FAILED && q != p);
    if (q != MAP_FAILED) {
        CHECK_EQ(bad_pages(q, len, 0x31), 0);
        *(uint32_t *)(q + len + PGSZ) = 0xabcdef;
        uint32_t v = 0;
        CHECK(pread(fd, &v, 4, (off_t)(len + PGSZ)) == 4);
        CHECK_EQ(v, 0xabcdef);
        CHECK(pread(fd, &v, 4, (off_t)(3 * PGSZ)) == 4);
        CHECK_EQ(v, 3 ^ 0x31);
        munmap(q, 2 * len);
    }
    if (b) munmap(b, PGSZ);
    close(fd);
}

T(fixed_and_shrink)
{
    size_t len = 4 * MB;
    uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *spot = mmap(NULL, 2 * len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED && spot != MAP_FAILED);
    if (p == MAP_FAILED || spot == MAP_FAILED) return;
    fill(p, len, 9);
    /* MREMAP_FIXED replaces what is there */
    uint8_t *q = mremap(p, len, len / 2, MREMAP_MAYMOVE | MREMAP_FIXED, spot);
    CHECK(q == spot);
    CHECK_EQ(bad_pages(q, len / 2, 9), 0);
    /* overlapping the old range is refused */
    CHECK_ERR((long)mremap(q, len / 2, len / 2, MREMAP_MAYMOVE | MREMAP_FIXED, q + PGSZ), EINVAL);
    /* shrinking in place */
    uint8_t *r = mremap(q, len / 2, PGSZ, 0);
    CHECK(r == q);
    CHECK_EQ(bad_pages(r, PGSZ, 9), 0);
    /* growing without MAYMOVE into what is still mapped: ENOMEM */
    CHECK_ERR((long)mremap(r, PGSZ, len, 0), ENOMEM);
    munmap(spot, 2 * len);
}

T_MAIN("mremap",
       TCASE(anon_private_move),
       TCASE(apt_like_growth),
       TCASE(anon_shared_stays_shared),
       TCASE(file_private_move),
       TCASE(file_shared_move),
       TCASE(fixed_and_shrink))
