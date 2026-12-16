/*
 * exfat.h: exFAT, the file system of SD cards and large USB sticks,
 * read and write, after Microsoft's exFAT specification (2019).
 *
 * Layout: a boot region (sector 0, a backup at sector 12), a FAT, and the
 * cluster heap.  Which clusters are in use is kept in the allocation
 * bitmap, a file in the heap; the FAT only links the clusters of files
 * that are not contiguous (a contiguous file says "no FAT chain").
 *
 * A file is an entry set in its directory: a File entry (attributes,
 * times), a Stream Extension (sizes, first cluster) and 1-17 File Name
 * entries of 15 UTF-16 units each, protected by a checksum.  Names
 * compare through the volume's up-case table.  Directories have no "."
 * or ".." entries.
 *
 * Ditto writes files with FAT chains, keeps a file's valid data length
 * equal to its size (gaps are written as zeros), stores times in UTC
 * with a zero UTC offset, and sets the "volume dirty" flag while
 * mounted read-write, as Windows does.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_EXFAT_H
#define FS_EXFAT_H

#include <kernel/bcache.h>
#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

/* entry types */
#define EX_END       0x00
#define EX_BITMAP    0x81
#define EX_UPCASE    0x82
#define EX_LABEL     0x83
#define EX_FILE      0x85
#define EX_GUID      0xA0
#define EX_STREAM    0xC0
#define EX_NAME      0xC1
#define EX_INUSE     0x80

/* file attributes */
#define EX_ATTR_RO   0x01
#define EX_ATTR_HID  0x02
#define EX_ATTR_SYS  0x04
#define EX_ATTR_DIR  0x10
#define EX_ATTR_ARCH 0x20

/* stream flags */
#define EX_ALLOC_POSSIBLE 0x01
#define EX_NO_FAT_CHAIN   0x02

#define EX_EOC 0xFFFFFFFFu
#define EX_BAD 0xFFFFFFF7u
#define EX_NAME_MAX 255             /* UTF-16 units */
#define EX_SET_MAX 19               /* file + stream + 17 names */
#define EX_IHASH 64

struct ex_file {                    /* 0x85 */
    uint8_t type;
    uint8_t secondary;
    uint16_t checksum;
    uint16_t attr;
    uint16_t reserved1;
    uint32_t ctime, mtime, atime;
    uint8_t ctime_10ms, mtime_10ms;
    uint8_t ctime_off, mtime_off, atime_off;
    uint8_t reserved2[7];
} __attribute__((packed));

struct ex_stream {                  /* 0xC0 */
    uint8_t type;
    uint8_t flags;
    uint8_t reserved1;
    uint8_t name_len;
    uint16_t name_hash;
    uint16_t reserved2;
    uint64_t valid;
    uint32_t reserved3;
    uint32_t start;
    uint64_t size;
} __attribute__((packed));

struct ex_name {                    /* 0xC1 */
    uint8_t type;
    uint8_t flags;
    uint16_t name[15];
} __attribute__((packed));

struct exfat_fs {
    struct blkdev *bd;
    struct super *sb;
    struct mutex lock;
    uint32_t sector_size, cluster_size;
    uint64_t fat_start;             /* bytes */
    uint64_t heap_start;            /* byte offset of cluster 2 */
    uint32_t clusters;              /* valid clusters: 2..clusters+1 */
    uint32_t root_cluster;
    uint32_t *bitmap;               /* clusters of the allocation bitmap file */
    uint32_t bitmap_n;
    uint16_t *upcase;               /* 65536 entries */
    uint32_t free_count, next_free;
    uint16_t vol_flags;             /* at mount */
    bool readonly, was_clean;
    bool stopping, flusher_done;
    struct task *flusher;
    struct wait_queue flush_wq;
    struct deck dirty;
    struct deck ihash[EX_IHASH];
    char label[48];
};

struct exfat_ii {
    struct exfat_fs *fs;
    struct inode *vfs;
    struct deck_node hash;
    uint64_t key;                   /* byte position of the File entry; 0: root or unlinked */
    uint64_t set[EX_SET_MAX];       /* byte positions of the set's entries */
    uint8_t nset;
    uint16_t attr;
    uint8_t flags;                  /* stream flags */
    uint32_t start;
    uint64_t valid;                 /* valid data length */
    uint32_t ctime;
    uint8_t ctime_10ms, ctime_off;
    uint64_t parent;                /* the parent's inode number, for ".." */
    uint32_t cache_idx, cache_clu;
};

#define EXFS(ino) ((struct exfat_fs *)(ino)->sb->priv)
#define EXII(ino) ((struct exfat_ii *)(ino)->priv)

/* A file's entry set as read from its directory. */
struct ex_set {
    uint32_t index;                 /* of the File entry in the directory */
    uint8_t n;                      /* entries */
    uint64_t pos[EX_SET_MAX];
    struct ex_file file;
    struct ex_stream stream;
    uint16_t name[EX_NAME_MAX + 1];
};

/* super.c */
void ex_lock(struct exfat_fs *fs);
void ex_unlock(struct exfat_fs *fs);
void ex_error(struct exfat_fs *fs, const char *what, uint64_t n);
uint8_t *ex_map(struct exfat_fs *fs, uint64_t pos, bool read, struct buf **b);
void ex_dirty(struct exfat_fs *fs, struct buf *b, const void *p, uint32_t len);
int ex_flush(struct exfat_fs *fs);
int64_t ex_time_decode(uint32_t ts, uint8_t ms10, uint8_t off, uint32_t *ns);
void ex_time_encode(int64_t t, uint32_t ns, uint32_t *ts, uint8_t *ms10, uint8_t *off);
void ex_time_now(uint32_t *ts, uint8_t *ms10, uint8_t *off);

/* alloc.c: FAT and bitmap */
bool ex_valid(struct exfat_fs *fs, uint32_t c);
uint64_t ex_cluster_pos(struct exfat_fs *fs, uint32_t c);
int ex_fat_get(struct exfat_fs *fs, uint32_t c, uint32_t *next);
int ex_fat_set(struct exfat_fs *fs, uint32_t c, uint32_t v);
int ex_bit_get(struct exfat_fs *fs, uint32_t c, bool *used);
int ex_bit_set(struct exfat_fs *fs, uint32_t c, bool used);
int ex_count_free(struct exfat_fs *fs);
/* A free cluster, marked used, zeroed if asked; linked after prev (FAT chain) when prev != 0. */
int ex_alloc(struct exfat_fs *fs, uint32_t prev, bool zero, uint32_t *out);
/* Free n clusters from start: contiguous, or following the FAT chain. */
int ex_free(struct exfat_fs *fs, uint32_t start, bool contig, uint64_t n);

/* inode.c */
struct inode *ex_iget(struct exfat_fs *fs, const struct ex_set *s, uint64_t parent, int *err);
struct inode *ex_root(struct exfat_fs *fs, int *err);
void ex_rehash(struct exfat_fs *fs, struct inode *ino, uint64_t key);
int ex_write_inode(struct exfat_fs *fs, struct inode *ino);
int ex_bmap(struct exfat_fs *fs, struct inode *ino, uint32_t idx, bool create, uint32_t *out);
int ex_truncate_clusters(struct exfat_fs *fs, struct inode *ino, uint64_t size);
uint64_t ex_alloc_size(struct exfat_fs *fs, struct inode *ino);
void ex_evict(struct inode *ino);
extern const struct inode_ops ex_dir_iops, ex_file_iops;
extern const struct file_ops ex_dir_fops, ex_file_fops;

/* dir.c */
uint16_t ex_upcase(struct exfat_fs *fs, uint16_t c);
uint16_t ex_name_hash(struct exfat_fs *fs, const uint16_t *name, int len);
uint16_t ex_set_checksum(const uint8_t *entries, int n);
int ex_name_to_utf16(const char *name, uint16_t *out, int *len);
int ex_dir_lookup(struct exfat_fs *fs, struct inode *dir, const char *name, struct ex_set *out);
/* Write a new entry set for name; fills in s (positions, checksum). */
int ex_dir_add(struct exfat_fs *fs, struct inode *dir, const char *name, struct ex_set *s);
int ex_dir_remove(struct exfat_fs *fs, const uint64_t *pos, int n);
int ex_dir_empty(struct exfat_fs *fs, struct inode *dir);
int ex_dir_count_subdirs(struct exfat_fs *fs, struct inode *dir);
int64_t ex_dir_getdents(struct exfat_fs *fs, struct inode *dir, uint64_t *pos, void *buf, uint64_t len);
int ex_dir_scan_root(struct exfat_fs *fs);    /* bitmap, up-case table, label */
/* Byte position of directory entry idx (growing the directory if asked). */
int ex_dir_entry_pos(struct exfat_fs *fs, struct inode *dir, uint32_t idx, bool grow, uint64_t *pos);

#endif
