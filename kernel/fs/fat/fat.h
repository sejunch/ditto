/*
 * fat.h: FAT12, FAT16 and FAT32 (with VFAT long names), as written by
 * DOS, Windows, cameras, phones and every USB stick.
 *
 * On disk: a boot sector with the BIOS parameter block, one or more
 * copies of the file allocation table (a linked list of clusters per
 * file), the root directory (a fixed area on FAT12/16, a cluster chain
 * on FAT32), then the data clusters.  A directory is a file of 32-byte
 * entries; a long name is kept in extra entries just before the short
 * (8.3) one, 13 UTF-16 characters each.
 *
 * In memory: FAT has no inodes, so each file is known by where its short
 * entry lies on the disk ("ipos", a byte offset); that is also its inode
 * number, so it stays the same while the file is not moved.  The root
 * directory is inode 1.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_FAT_H
#define FS_FAT_H

#include <kernel/bcache.h>
#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

struct fat_bpb {
    uint8_t jump[3];
    char oem[8];
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t fats;
    uint16_t root_entries;
    uint16_t total_sectors16;
    uint8_t media;
    uint16_t fat_size16;
    uint16_t sectors_per_track;
    uint16_t heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors32;
    union {
        struct {                    /* FAT12/16 */
            uint8_t drive;
            uint8_t reserved1;
            uint8_t boot_sig;       /* 0x29: the next three fields are there */
            uint32_t serial;
            char label[11];
            char fs_type[8];
        } __attribute__((packed)) f16;
        struct {                    /* FAT32 */
            uint32_t fat_size32;
            uint16_t ext_flags;     /* bit 7: only FAT number (bits 0-3) is used */
            uint16_t version;
            uint32_t root_cluster;
            uint16_t fsinfo_sector;
            uint16_t backup_boot;
            uint8_t reserved[12];
            uint8_t drive;
            uint8_t reserved1;
            uint8_t boot_sig;
            uint32_t serial;
            char label[11];
            char fs_type[8];
        } __attribute__((packed)) f32;
    };
} __attribute__((packed));

struct fat_fsinfo {
    uint32_t lead_sig;              /* 0x41615252 */
    uint8_t reserved1[480];
    uint32_t struct_sig;            /* 0x61417272 */
    uint32_t free_count;            /* 0xFFFFFFFF: unknown */
    uint32_t next_free;
    uint8_t reserved2[12];
    uint32_t trail_sig;             /* 0xAA550000 */
} __attribute__((packed));

#define FSINFO_LEAD  0x41615252u
#define FSINFO_STRUC 0x61417272u
#define FSINFO_TRAIL 0xAA550000u

struct fat_dirent {
    uint8_t name[11];
    uint8_t attr;
    uint8_t lcase;                  /* Windows NT: 0x08 name, 0x10 extension in lower case */
    uint8_t ctime_cs;               /* creation time, 10 ms units (0-199) */
    uint16_t ctime;
    uint16_t cdate;
    uint16_t adate;
    uint16_t start_hi;              /* FAT32 only */
    uint16_t time;
    uint16_t date;
    uint16_t start_lo;
    uint32_t size;
} __attribute__((packed));

struct fat_lfn {
    uint8_t ord;                    /* sequence number; 0x40 on the last (first stored) */
    uint16_t name1[5];
    uint8_t attr;                   /* 0x0F */
    uint8_t type;                   /* 0 */
    uint8_t checksum;               /* of the short name */
    uint16_t name2[6];
    uint16_t start;                 /* 0 */
    uint16_t name3[2];
} __attribute__((packed));

#define ATTR_RO     0x01
#define ATTR_HIDDEN 0x02
#define ATTR_SYSTEM 0x04
#define ATTR_VOLUME 0x08
#define ATTR_DIR    0x10
#define ATTR_ARCH   0x20
#define ATTR_LFN    0x0F

#define DIR_FREE    0xE5
#define DIR_END     0x00
#define LCASE_BASE  0x08
#define LCASE_EXT   0x10
#define LFN_LAST    0x40
#define LFN_CHARS   13
#define FAT_NAME_MAX 255            /* UTF-16 units */
#define FAT_ROOT_INO 1
#define FAT_IHASH   64

struct fat_fs {
    struct blkdev *bd;
    struct super *sb;
    struct mutex lock;
    int bits;                       /* 12, 16 or 32 */
    uint32_t bps;                   /* bytes per sector */
    uint32_t cluster_size;
    uint64_t fat_start;             /* byte offset of the first FAT */
    uint64_t fat_bytes;             /* size of one FAT */
    uint32_t fats;
    uint32_t active_fat;            /* FAT32 with mirroring off: the one in use */
    bool mirror;
    uint64_t root_start;            /* FAT12/16: byte offset of the root directory */
    uint32_t root_entries;
    uint32_t root_cluster;          /* FAT32 */
    uint64_t data_start;            /* byte offset of cluster 2 */
    uint32_t clusters;              /* data clusters: valid numbers are 2..clusters+1 */
    uint64_t fsinfo_pos;            /* 0: none */
    uint32_t free_count;            /* UINT32_MAX: not counted yet */
    uint32_t next_free;
    bool fsinfo_dirty;
    bool readonly;
    bool was_clean;                 /* FAT[1]'s clean-shutdown bit was set at mount */
    bool stopping, flusher_done;
    uint32_t serial;
    char label[12];
    struct task *flusher;
    struct wait_queue flush_wq;
    struct deck dirty;              /* buffers changed since the last flush */
    struct deck ihash[FAT_IHASH];
};

struct fat_ii {
    struct fat_fs *fs;
    struct inode *vfs;
    struct deck_node hash;
    uint64_t ipos;                  /* byte offset of the short entry; 0: root or no name any more */
    uint32_t start;                 /* first cluster, 0 if none */
    uint8_t attr, lcase, ctime_cs;
    uint16_t ctime, cdate;
    uint32_t cache_idx, cache_clu;  /* last cluster looked up in the chain */
};

#define FFS(ino) ((struct fat_fs *)(ino)->sb->priv)
#define FII(ino) ((struct fat_ii *)(ino)->priv)

/* super.c */
void fat_lock(struct fat_fs *fs);
void fat_unlock(struct fat_fs *fs);
void fat_error(struct fat_fs *fs, const char *what, uint64_t n);
/* A pointer to byte `pos` of the device, inside a cached 4 KiB block; the
 * caller reads or writes at most up to the end of that block. */
uint8_t *fat_map(struct fat_fs *fs, uint64_t pos, bool read, struct buf **b);
void fat_dirty(struct fat_fs *fs, struct buf *b, const void *p, uint32_t len);
int fat_flush(struct fat_fs *fs);
void fat_time_now(uint16_t *date, uint16_t *time, uint8_t *cs);
int64_t fat_time_decode(uint16_t date, uint16_t time, uint8_t cs, uint32_t *ns);
void fat_time_encode(int64_t t, uint32_t ns, uint16_t *date, uint16_t *time, uint8_t *cs);

/* table.c: the allocation table */
int fat_get(struct fat_fs *fs, uint32_t c, uint32_t *next);
int fat_set(struct fat_fs *fs, uint32_t c, uint32_t v);
bool fat_is_eoc(struct fat_fs *fs, uint32_t v);
uint32_t fat_eoc(struct fat_fs *fs);
bool fat_valid(struct fat_fs *fs, uint32_t c);
uint64_t fat_cluster_pos(struct fat_fs *fs, uint32_t c);
int fat_alloc(struct fat_fs *fs, uint32_t prev, bool zero, uint32_t *out);
int fat_free_chain(struct fat_fs *fs, uint32_t c);
int fat_count_free(struct fat_fs *fs);
int fat_set_clean(struct fat_fs *fs, bool clean);

/* inode.c */
struct inode *fat_iget(struct fat_fs *fs, uint64_t ipos, const struct fat_dirent *de, int *err);
struct inode *fat_root(struct fat_fs *fs, int *err);
void fat_rehash(struct fat_fs *fs, struct inode *ino, uint64_t ipos);
int fat_write_inode(struct fat_fs *fs, struct inode *ino);
void fat_fill_dirent(struct fat_fs *fs, struct inode *ino, struct fat_dirent *de);
/* Cluster number `idx` of the file (creating it, and those before it, if
 * `create`); *out = 0 past the end when not creating. */
int fat_bmap(struct fat_fs *fs, struct inode *ino, uint32_t idx, bool create, uint32_t *out, bool *fresh);
int fat_truncate_clusters(struct fat_fs *fs, struct inode *ino, uint64_t size);
uint32_t fat_count_clusters(struct fat_fs *fs, uint32_t start);
void fat_evict(struct inode *ino);
extern const struct inode_ops fat_dir_iops, fat_file_iops;
extern const struct file_ops fat_dir_fops, fat_file_fops;

/* dir.c */
struct fat_slot {
    uint32_t first;                 /* index of its first entry (long name parts included) */
    uint32_t index;                 /* index of the short entry */
    uint64_t ipos;                  /* byte offset of the short entry */
    struct fat_dirent de;
};
int fat_dir_lookup(struct fat_fs *fs, struct inode *dir, const char *name, struct fat_slot *out);
int fat_dir_add(struct fat_fs *fs, struct inode *dir, const char *name, struct fat_dirent *de, uint64_t *ipos);
int fat_dir_remove(struct fat_fs *fs, struct inode *dir, const struct fat_slot *s);
int fat_dir_empty(struct fat_fs *fs, struct inode *dir);   /* 1 empty, 0 not, or -errno */
int fat_dir_count_subdirs(struct fat_fs *fs, struct inode *dir);
int fat_dir_set_parent(struct fat_fs *fs, struct inode *dir, uint32_t parent_start);
int64_t fat_dir_getdents(struct fat_fs *fs, struct inode *dir, uint64_t *pos, void *buf, uint64_t len);
int fat_name_check(const char *name, size_t *len);

#endif
