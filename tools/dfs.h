/*
 * dfs.h: a small reader and writer for DittoFS images, written apart from
 * the kernel's and mkfs's C code (from the format, field by field) so that
 * the tests check the format, not only agree with it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_TOOLS_DFS_H
#define DITTO_TOOLS_DFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DFS_BS 4096
#define DFS_ISZ 256
#define DFS_NDIRECT 12
#define DFS_IND 12
#define DFS_DIND 13
#define DFS_TIND 14
#define DFS_PER (DFS_BS / 4)
#define DFS_JMAGIC 0x314A4644u

/* the superblock's fields */
struct dfs_sb {
    uint8_t magic[8];
    uint32_t version, block_size;
    uint64_t block_count;
    uint32_t inode_count, free_inodes;
    uint64_t free_blocks, journal_start, journal_blocks, ibitmap_start, ibitmap_blocks, bbitmap_start,
        bbitmap_blocks, itable_start, itable_blocks, data_start;
    uint32_t root_ino, state, orphan_head, mount_count;
    int64_t mkfs_time, mount_time, write_time;
    uint8_t uuid[16], label[32], creator[32];
    uint32_t crc;
    bool crc_ok;
};

struct dfs_inode {
    uint32_t mode, nlink, uid, gid;
    uint64_t size, blocks;
    int64_t atime, mtime, ctime, btime;
    uint32_t atime_ns, mtime_ns, ctime_ns, btime_ns, flags, generation;
    uint64_t rdev;
    uint32_t block[15];
    uint32_t orphan_next;
    uint32_t crc;
    bool crc_ok;
};

/* one directory record */
struct dfs_ent {
    uint64_t blk;
    uint32_t off, ino, rec, type;
    char *name;
};

struct dfs {
    int fd;
    struct dfs_sb sb;
};

uint32_t crc32c(const void *data, size_t n, uint32_t crc);

/* Open an image to read and write; false when it cannot be opened. */
bool dfs_open(struct dfs *d, const char *path);
void dfs_close(struct dfs *d);
/* Block n (4096 bytes, zeros past the end of the file); the caller frees it. */
uint8_t *dfs_block(struct dfs *d, uint64_t n);
void dfs_write_block(struct dfs *d, uint64_t n, const uint8_t *data);
/* Read the superblock again into d->sb. */
void dfs_read_super(struct dfs *d);
/* Write d->sb back with a fresh checksum. */
void dfs_put_super(struct dfs *d);
struct dfs_inode dfs_inode(struct dfs *d, uint32_t n);
/* Write inode n, with a fresh checksum when fix_crc. */
void dfs_put_inode(struct dfs *d, uint32_t n, const struct dfs_inode *ino, bool fix_crc);
uint32_t dfs_bmap(struct dfs *d, const struct dfs_inode *ino, uint64_t idx);
/* A file's bytes (a short symlink's target from its block list). */
uint8_t *dfs_data(struct dfs *d, uint32_t n, size_t *len);
/* Every record of directory n. */
struct dfs_ent *dfs_entries(struct dfs *d, uint32_t n, size_t *count);
/* The inode a name in directory n has (the last record of that name), 0
   when there is none. */
uint32_t dfs_find(struct dfs *d, uint32_t dir, const char *name);
/* The inode of a path from the root, 0 when a part is missing. */
uint32_t dfs_lookup(struct dfs *d, const char *path);
/* The bytes of the file at path (NULL when missing). */
uint8_t *dfs_read(struct dfs *d, const char *path, size_t *len);
/* Bit i of the inode ('i') or block ('b') bitmap. */
int dfs_bit(struct dfs *d, char which, uint64_t i);
void dfs_set_bit(struct dfs *d, char which, uint64_t i, int v);
/* Leave a committed transaction in the journal, as a crash right after
   the commit block would: n home blocks and their new 4096 bytes. */
void dfs_journal_commit(struct dfs *d, const uint64_t *homes, uint8_t *const *data, size_t n);

#endif
