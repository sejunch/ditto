/*
 * dfslib.c: see dfslib.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfslib.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLKGETSIZE64 0x80081272

bool ko;
const char *prog = "dittofs";

static void vsay(const char *k, const char *e, va_list ap)
{
    fprintf(stderr, "%s: ", prog);
    vfprintf(stderr, ko ? k : e, ap);
    fputc('\n', stderr);
}

void say(const char *k, const char *e, ...)
{
    va_list ap;
    va_start(ap, e);
    vsay(k, e, ap);
    va_end(ap);
}

void die(const char *k, const char *e, ...)
{
    va_list ap;
    va_start(ap, e);
    vsay(k, e, ap);
    va_end(ap);
    exit(8);
}

int dev_open(struct dev *d, const char *path, bool write)
{
    d->path = path;
    d->fd = open(path, write ? O_RDWR : O_RDONLY);
    if (d->fd < 0) return -errno;
    struct stat st;
    if (fstat(d->fd, &st) < 0) return -errno;
    uint64_t bytes = 0;
    if (S_ISBLK(st.st_mode)) {
        if (ioctl(d->fd, BLKGETSIZE64, &bytes) < 0) return -errno;
    } else if (S_ISREG(st.st_mode)) {
        bytes = (uint64_t)st.st_size;
    } else {
        return -ENOTBLK;
    }
    d->blocks = bytes / DFS_BLOCK_SIZE;
    return 0;
}

int dev_read(struct dev *d, uint64_t blk, void *buf)
{
    ssize_t n = pread(d->fd, buf, DFS_BLOCK_SIZE, (off_t)(blk * DFS_BLOCK_SIZE));
    if (n == DFS_BLOCK_SIZE) return 0;
    if (n >= 0) {
        /* Past the end of a regular file: zeros. */
        memset((char *)buf + n, 0, DFS_BLOCK_SIZE - (size_t)n);
        return 0;
    }
    return -errno;
}

int dev_write(struct dev *d, uint64_t blk, const void *buf)
{
    ssize_t n = pwrite(d->fd, buf, DFS_BLOCK_SIZE, (off_t)(blk * DFS_BLOCK_SIZE));
    return n == DFS_BLOCK_SIZE ? 0 : n < 0 ? -errno : -EIO;
}

int dev_sync(struct dev *d)
{
    return fsync(d->fd) < 0 ? -errno : 0;
}

void dev_close(struct dev *d)
{
    close(d->fd);
}

uint32_t inode_crc(uint32_t n, const struct dfs_inode *di)
{
    uint32_t c = crc32c(0, &n, sizeof n);
    return crc32c(c, di, offsetof(struct dfs_inode, crc));
}

void super_seal(struct dfs_super *s)
{
    s->crc = crc32c(0, s, offsetof(struct dfs_super, crc));
}

bool super_ok(const struct dfs_super *s, uint64_t dev_blocks, const char **why)
{
#define BAD(k, e) do { *why = ko ? (k) : (e); return false; } while (0)
    if (memcmp(s->magic, DFS_MAGIC, 8)) BAD("DittoFS가 아닙니다", "not a DittoFS file system");
    if (s->version != DFS_VERSION) BAD("모르는 판입니다", "unknown version");
    if (s->block_size != DFS_BLOCK_SIZE) BAD("블록 크기가 다릅니다", "unsupported block size");
    if (s->crc != crc32c(0, s, offsetof(struct dfs_super, crc))) BAD("슈퍼블록 체크섬이 틀립니다", "superblock checksum mismatch");
    if (s->block_count > dev_blocks) BAD("장치보다 큽니다", "larger than the device");
    if (s->journal_start != 1 || s->ibitmap_start != s->journal_start + s->journal_blocks ||
        s->bbitmap_start != s->ibitmap_start + s->ibitmap_blocks ||
        s->itable_start != s->bbitmap_start + s->bbitmap_blocks ||
        s->data_start != s->itable_start + s->itable_blocks || s->data_start >= s->block_count)
        BAD("영역 배치가 잘못되었습니다", "bad layout");
    if (s->ibitmap_blocks * DFS_BITS_PER_BLOCK < s->inode_count ||
        s->bbitmap_blocks * DFS_BITS_PER_BLOCK < s->block_count ||
        (uint64_t)s->inode_count > s->itable_blocks * DFS_INODES_PER_BLOCK)
        BAD("비트맵이나 아이노드 표가 작습니다", "bitmaps or inode table too small");
    if (s->root_ino != DFS_ROOT_INO) BAD("루트 아이노드 번호가 다릅니다", "bad root inode number");
    return true;
#undef BAD
}

struct rtag { uint64_t home, at; uint32_t flags, crc; };

static bool hdr(const void *b, uint32_t type, uint64_t seq)
{
    const struct dfs_jheader *h = b;
    return h->magic == DFS_JMAGIC && h->type == type && h->seq == seq;
}

static int read_copy(struct dev *d, const struct dfs_super *s, const struct rtag *t, uint8_t *buf)
{
    if (dev_read(d, s->journal_start + t->at, buf)) return -1;
    if (t->flags & DFS_TAG_ESCAPED) {
        uint32_t m = DFS_JMAGIC;
        memcpy(buf, &m, 4);
    }
    return 0;
}

long journal_replay(struct dev *d, const struct dfs_super *s, bool dry)
{
    static uint8_t buf[DFS_BLOCK_SIZE];
    if (dev_read(d, s->journal_start, buf)) return -1;
    struct dfs_jsuper js;
    memcpy(&js, buf, sizeof js);
    if (js.h.magic != DFS_JMAGIC || js.h.type != DFS_JT_SUPER ||
        js.crc != crc32c(0, &js, offsetof(struct dfs_jsuper, crc)) || js.blocks != s->journal_blocks) {
        say("저널 슈퍼블록이 망가졌습니다", "the journal superblock is damaged");
        return -2;
    }
    uint64_t seq = js.h.seq;
    struct rtag *tags = calloc(s->journal_blocks, sizeof *tags);
    if (!tags) return -1;
    uint64_t n = 0, j = 1;
    bool complete = false;
    while (j < s->journal_blocks) {
        if (dev_read(d, s->journal_start + j, buf)) { free(tags); return -1; }
        if (hdr(buf, DFS_JT_COMMIT, seq)) {
            struct dfs_jcommit *c = (struct dfs_jcommit *)buf;
            complete = c->crc == crc32c(0, c, offsetof(struct dfs_jcommit, crc)) && c->nblocks == n;
            break;
        }
        if (!hdr(buf, DFS_JT_DESC, seq)) break;
        struct dfs_jdesc *dd = (struct dfs_jdesc *)buf;
        if (dd->count == 0 || dd->count > DFS_TAGS_PER_DESC ||
            dd->crc != crc32c(0, dd->tags, dd->count * sizeof(struct dfs_jtag)) ||
            j + 1 + dd->count >= s->journal_blocks)
            break;
        for (uint32_t i = 0; i < dd->count; i++) {
            if (dd->tags[i].home >= s->block_count) { free(tags); return 0; }
            tags[n++] = (struct rtag){ dd->tags[i].home, j + 1 + i, dd->tags[i].flags, dd->tags[i].crc };
        }
        j += 1 + dd->count;
    }
    long result = 0;
    if (!complete) goto out;
    for (uint64_t i = 0; i < n; i++) {
        if (read_copy(d, s, &tags[i], buf)) { result = -1; goto out; }
        if (crc32c(0, buf, DFS_BLOCK_SIZE) != tags[i].crc) {
            say("저널의 트랜잭션 %llu이 망가져서 버립니다", "journal transaction %llu is damaged; discarding it",
                (unsigned long long)seq);
            goto out;
        }
    }
    result = (long)n;
    if (dry) goto out;
    for (uint64_t i = 0; i < n; i++) {
        if (read_copy(d, s, &tags[i], buf) || dev_write(d, tags[i].home, buf)) { result = -1; goto out; }
    }
    if (dev_sync(d)) { result = -1; goto out; }
    js.h.seq = seq + 1;
    js.replayed++;
    js.crc = crc32c(0, &js, offsetof(struct dfs_jsuper, crc));
    memset(buf, 0, sizeof buf);
    memcpy(buf, &js, sizeof js);
    if (dev_write(d, s->journal_start, buf) || dev_sync(d)) result = -1;
out:
    free(tags);
    return result;
}
