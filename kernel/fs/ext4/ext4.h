/*
 * ext4.h: the ext2/ext3/ext4 file system, as Linux lays it out on disk,
 * and Ditto's in-memory state for a mounted one.
 *
 * One driver reads all three: ext2 and ext3 map file blocks through
 * direct and indirect block pointers, ext4 through extent trees, and a
 * file system may hold both kinds of file.  Writing is supported for the
 * features mke2fs turns on by default (extents, flex_bg, 64bit,
 * metadata_csum, huge_file, dir_nlink, extra_isize); a file system with
 * anything else, or with a journal that needs replaying, is mounted
 * read-only.  Ditto does not write the journal: changes go straight to
 * their places, and the file system is marked "not clean" while mounted
 * read-write so that e2fsck looks it over after a crash.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_FS_EXT4_H
#define KERNEL_FS_EXT4_H

#include <kernel/bcache.h>
#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/spinlock.h>
#include <kernel/vfs.h>

#define EXT4_SUPER_MAGIC 0xEF53
#define EXT4_SUPER_OFFSET 1024

/* ---- the superblock (1024 bytes at byte 1024) ---- */
struct ext4_super {
    uint32_t inodes_count, blocks_count_lo, r_blocks_count_lo, free_blocks_count_lo;
    uint32_t free_inodes_count, first_data_block, log_block_size, log_cluster_size;
    uint32_t blocks_per_group, clusters_per_group, inodes_per_group, mtime;
    uint32_t wtime;
    uint16_t mnt_count, max_mnt_count, magic, state, errors, minor_rev_level;
    uint32_t lastcheck, checkinterval, creator_os, rev_level;
    uint16_t def_resuid, def_resgid;
    /* EXT4_DYNAMIC_REV */
    uint32_t first_ino;
    uint16_t inode_size, block_group_nr;
    uint32_t feature_compat, feature_incompat, feature_ro_compat;
    uint8_t uuid[16];
    char volume_name[16];
    char last_mounted[64];
    uint32_t algorithm_usage_bitmap;
    uint8_t prealloc_blocks, prealloc_dir_blocks;
    uint16_t reserved_gdt_blocks;
    uint8_t journal_uuid[16];
    uint32_t journal_inum, journal_dev, last_orphan;
    uint32_t hash_seed[4];
    uint8_t def_hash_version, jnl_backup_type;
    uint16_t desc_size;
    uint32_t default_mount_opts, first_meta_bg, mkfs_time;
    uint32_t jnl_blocks[17];
    /* 64bit */
    uint32_t blocks_count_hi, r_blocks_count_hi, free_blocks_count_hi;
    uint16_t min_extra_isize, want_extra_isize;
    uint32_t flags;
    uint16_t raid_stride, mmp_update_interval;
    uint64_t mmp_block;
    uint32_t raid_stripe_width;
    uint8_t log_groups_per_flex, checksum_type;
    uint8_t encryption_level, reserved_pad;
    uint64_t kbytes_written;
    uint32_t snapshot_inum, snapshot_id;
    uint64_t snapshot_r_blocks_count;
    uint32_t snapshot_list, error_count, first_error_time, first_error_ino;
    uint64_t first_error_block;
    uint8_t first_error_func[32];
    uint32_t first_error_line, last_error_time, last_error_ino, last_error_line;
    uint64_t last_error_block;
    uint8_t last_error_func[32];
    uint8_t mount_opts[64];
    uint32_t usr_quota_inum, grp_quota_inum, overhead_clusters;
    uint32_t backup_bgs[2];
    uint8_t encrypt_algos[4];
    uint8_t encrypt_pw_salt[16];
    uint32_t lpf_ino, prj_quota_inum, checksum_seed;
    uint8_t wtime_hi, mtime_hi, mkfs_time_hi, lastcheck_hi;
    uint8_t first_error_time_hi, last_error_time_hi;
    uint8_t first_error_errcode, last_error_errcode;
    uint16_t encoding, encoding_flags;
    uint32_t orphan_file_inum;
    uint32_t reserved[94];
    uint32_t checksum;
} __attribute__((packed));
_Static_assert(sizeof(struct ext4_super) == 1024, "ext4 superblock is 1024 bytes");

#define EXT4_STATE_VALID  0x0001        /* cleanly unmounted */
#define EXT4_STATE_ERRORS 0x0002

#define COMPAT_HAS_JOURNAL   0x0004
#define COMPAT_EXT_ATTR      0x0008
#define COMPAT_RESIZE_INODE  0x0010
#define COMPAT_DIR_INDEX     0x0020
#define COMPAT_SPARSE_SUPER2 0x0200

#define INCOMPAT_COMPRESSION 0x0001
#define INCOMPAT_FILETYPE    0x0002
#define INCOMPAT_RECOVER     0x0004
#define INCOMPAT_JOURNAL_DEV 0x0008
#define INCOMPAT_META_BG     0x0010
#define INCOMPAT_EXTENTS     0x0040
#define INCOMPAT_64BIT       0x0080
#define INCOMPAT_MMP         0x0100
#define INCOMPAT_FLEX_BG     0x0200
#define INCOMPAT_EA_INODE    0x0400
#define INCOMPAT_DIRDATA     0x1000
#define INCOMPAT_CSUM_SEED   0x2000
#define INCOMPAT_LARGEDIR    0x4000
#define INCOMPAT_INLINE_DATA 0x8000
#define INCOMPAT_ENCRYPT     0x10000
#define INCOMPAT_CASEFOLD    0x20000

#define RO_COMPAT_SPARSE_SUPER  0x0001
#define RO_COMPAT_LARGE_FILE    0x0002
#define RO_COMPAT_BTREE_DIR     0x0004
#define RO_COMPAT_HUGE_FILE     0x0008
#define RO_COMPAT_GDT_CSUM      0x0010
#define RO_COMPAT_DIR_NLINK     0x0020
#define RO_COMPAT_EXTRA_ISIZE   0x0040
#define RO_COMPAT_QUOTA         0x0100
#define RO_COMPAT_BIGALLOC      0x0200
#define RO_COMPAT_METADATA_CSUM 0x0400
#define RO_COMPAT_READONLY      0x1000
#define RO_COMPAT_PROJECT       0x2000
#define RO_COMPAT_VERITY        0x8000
#define RO_COMPAT_ORPHAN_PRESENT 0x10000

/* What this driver can read at all, and what it can also write. */
#define INCOMPAT_READ  (INCOMPAT_FILETYPE | INCOMPAT_RECOVER | INCOMPAT_META_BG | INCOMPAT_EXTENTS | \
                        INCOMPAT_64BIT | INCOMPAT_MMP | INCOMPAT_FLEX_BG | INCOMPAT_EA_INODE | \
                        INCOMPAT_CSUM_SEED | INCOMPAT_LARGEDIR | INCOMPAT_INLINE_DATA)
#define INCOMPAT_WRITE (INCOMPAT_FILETYPE | INCOMPAT_EXTENTS | INCOMPAT_64BIT | INCOMPAT_FLEX_BG | \
                        INCOMPAT_CSUM_SEED | INCOMPAT_LARGEDIR)
#define RO_COMPAT_WRITE (RO_COMPAT_SPARSE_SUPER | RO_COMPAT_LARGE_FILE | RO_COMPAT_BTREE_DIR | \
                         RO_COMPAT_HUGE_FILE | RO_COMPAT_GDT_CSUM | RO_COMPAT_DIR_NLINK | \
                         RO_COMPAT_EXTRA_ISIZE | RO_COMPAT_METADATA_CSUM | RO_COMPAT_PROJECT)

/* ---- group descriptors (32 bytes, or desc_size with 64bit) ---- */
struct ext4_group_desc {
    uint32_t block_bitmap_lo, inode_bitmap_lo, inode_table_lo;
    uint16_t free_blocks_count_lo, free_inodes_count_lo, used_dirs_count_lo, flags;
    uint32_t exclude_bitmap_lo;
    uint16_t block_bitmap_csum_lo, inode_bitmap_csum_lo, itable_unused_lo, checksum;
    /* 64bit */
    uint32_t block_bitmap_hi, inode_bitmap_hi, inode_table_hi;
    uint16_t free_blocks_count_hi, free_inodes_count_hi, used_dirs_count_hi, itable_unused_hi;
    uint32_t exclude_bitmap_hi;
    uint16_t block_bitmap_csum_hi, inode_bitmap_csum_hi;
    uint32_t reserved;
} __attribute__((packed));
_Static_assert(sizeof(struct ext4_group_desc) == 64, "64-byte group descriptor");

#define BG_INODE_UNINIT 0x0001
#define BG_BLOCK_UNINIT 0x0002
#define BG_INODE_ZEROED 0x0004

/* ---- inodes (128 bytes, plus extra_isize in larger slots) ---- */
struct ext4_inode {
    uint16_t mode, uid;
    uint32_t size_lo, atime, ctime, mtime, dtime;
    uint16_t gid, links_count;
    uint32_t blocks_lo, flags, version;
    uint32_t block[15];
    uint32_t generation, file_acl_lo, size_high, obso_faddr;
    uint16_t blocks_high, file_acl_high, uid_high, gid_high, checksum_lo, reserved;
    /* extra (inode_size > 128) */
    uint16_t extra_isize, checksum_hi;
    uint32_t ctime_extra, mtime_extra, atime_extra, crtime, crtime_extra, version_hi, projid;
} __attribute__((packed));
_Static_assert(sizeof(struct ext4_inode) == 160, "ext4 inode with the extra fields");
#define EXT4_GOOD_OLD_INODE_SIZE 128
#define EXT4_INODE_EXTRA(field) (__builtin_offsetof(struct ext4_inode, field) + sizeof(((struct ext4_inode *)0)->field) - EXT4_GOOD_OLD_INODE_SIZE)

#define EXT4_N_BLOCKS 15
#define EXT4_IND_BLOCK 12
#define EXT4_DIND_BLOCK 13
#define EXT4_TIND_BLOCK 14

#define EXT4_INDEX_FL     0x00001000    /* hashed directory */
#define EXT4_HUGE_FILE_FL 0x00040000    /* blocks counted in file system blocks */
#define EXT4_EXTENTS_FL   0x00080000
#define EXT4_EA_INODE_FL  0x00200000
#define EXT4_INLINE_DATA_FL 0x10000000

#define EXT4_ROOT_INO 2

/* ---- extent trees ---- */
struct ext4_extent_header { uint16_t magic, entries, max, depth; uint32_t generation; };
struct ext4_extent { uint32_t block; uint16_t len, start_hi; uint32_t start_lo; };
struct ext4_extent_idx { uint32_t block, leaf_lo; uint16_t leaf_hi, unused; };
#define EXT4_EXT_MAGIC 0xF30A
#define EXT4_EXT_INIT_MAX 32768         /* longer: an unwritten (preallocated) extent */
#define EXT4_EXT_MAX_DEPTH 5

/* ---- directories ---- */
struct ext4_dirent {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t name_len, file_type;
    char name[];
};
#define EXT4_NAME_LEN 255
#define EXT4_FT_UNKNOWN 0
#define EXT4_FT_DIR_CSUM 0xDE           /* the checksum record at a block's end */
#define EXT4_DIR_TAIL 12

/* ---- in memory ---- */

#define EXT4_IHASH 64

struct ext4_fs {
    struct blkdev *bd;
    struct super *sb;
    struct mutex lock;
    struct ext4_super es;               /* the superblock as read, kept up to date */
    uint32_t block_size, log_bs;        /* bytes, log2 */
    uint64_t blocks_count;
    uint32_t groups;
    uint32_t inode_size, desc_size;
    uint32_t ipg, bpg;                  /* inodes, blocks per group */
    uint8_t *gdt;                       /* groups * desc_size bytes */
    uint8_t *gd_dirty;                  /* per group: needs writing */
    bool sb_dirty;
    bool readonly, ro_forced, has_csum, has_gdt_csum, has_64bit, has_extents;
    uint32_t csum_seed;
    struct deck dirty_meta, dirty_data; /* buffers changed and not yet written */
    struct deck ihash[EXT4_IHASH];
    uint64_t alloc_hint;                /* where the last block went */
    struct task *flusher;
    struct wait_queue flush_wq;
    bool stopping, flusher_done;
    uint64_t writes;                    /* flushes, for /proc */
};

/* Per-inode state behind inode->priv. */
struct ext4_ii {
    struct ext4_fs *fs;
    struct inode *vfs;
    struct deck_node hash;
    uint32_t block[EXT4_N_BLOCKS];      /* extent root or block pointers */
    uint32_t flags, generation;
    uint64_t file_acl;
    uint32_t dtime, crtime, crtime_extra, projid;
    uint32_t csum_seed;                 /* metadata_csum: of this inode */
    uint16_t extra_isize;
};

#define EFS(ino) ((struct ext4_fs *)(ino)->sb->priv)
#define EII(ino) ((struct ext4_ii *)(ino)->priv)

/* super.c */
void ext4_lock(struct ext4_fs *fs);
void ext4_unlock(struct ext4_fs *fs);
uint32_t ext4_csum(uint32_t crc, const void *p, size_t n);
struct ext4_group_desc *ext4_gd(struct ext4_fs *fs, uint32_t g);
uint64_t ext4_gd_block_bitmap(struct ext4_fs *fs, struct ext4_group_desc *gd);
uint64_t ext4_gd_inode_bitmap(struct ext4_fs *fs, struct ext4_group_desc *gd);
uint64_t ext4_gd_inode_table(struct ext4_fs *fs, struct ext4_group_desc *gd);
uint32_t ext4_gd_get(struct ext4_fs *fs, struct ext4_group_desc *gd, int which);
void ext4_gd_set(struct ext4_fs *fs, struct ext4_group_desc *gd, int which, uint32_t v);
enum { GD_FREE_BLOCKS, GD_FREE_INODES, GD_USED_DIRS, GD_ITABLE_UNUSED };
void ext4_gd_mark(struct ext4_fs *fs, uint32_t g);
void ext4_error(struct ext4_fs *fs, const char *what, uint64_t n);
int64_t ext4_now(uint32_t *ns);
/* Block I/O in file system blocks (any size from 1 to 64 KiB). */
struct buf *ext4_bread(struct ext4_fs *fs, uint64_t blk, uint8_t **data);
struct buf *ext4_bget(struct ext4_fs *fs, uint64_t blk, uint8_t **data);
void ext4_dirty(struct ext4_fs *fs, struct buf *b, bool meta);
int ext4_flush(struct ext4_fs *fs);

/* alloc.c */
int ext4_alloc_block(struct ext4_fs *fs, uint64_t goal, uint64_t *out);
int ext4_free_blocks(struct ext4_fs *fs, uint64_t blk, uint64_t count);
int ext4_alloc_inode(struct ext4_fs *fs, uint32_t parent, bool dir, uint32_t *out);
int ext4_free_inode(struct ext4_fs *fs, uint32_t n, bool dir);
bool ext4_group_has_super(struct ext4_fs *fs, uint32_t g);
void ext4_bitmap_csum(struct ext4_fs *fs, uint32_t g, const uint8_t *bitmap, bool inode);

/* inode.c */
struct inode *ext4_iget(struct ext4_fs *fs, uint32_t n, int *err);
struct inode *ext4_new_inode(struct ext4_fs *fs, struct inode *dir, uint32_t mode, int *err);
int ext4_write_inode(struct ext4_fs *fs, struct inode *ino);
/* File block -> disk block (0 for a hole); allocate one when create. */
int ext4_bmap(struct ext4_fs *fs, struct inode *ino, uint64_t lblk, bool create, uint64_t *out, bool *fresh);
int ext4_truncate_blocks(struct ext4_fs *fs, struct inode *ino, uint64_t size);
void ext4_evict(struct inode *ino);
void ext4_add_blocks(struct ext4_fs *fs, struct inode *ino, int64_t n);
bool ext4_fast_symlink(struct inode *ino);
void ext4_set_ops(struct inode *ino);
void ext4_extent_csum(struct ext4_fs *fs, struct inode *ino, struct ext4_extent_header *eh);

/* dir.c */
int ext4_dir_lookup(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t *ino);
int64_t ext4_dir_getdents(struct ext4_fs *fs, struct inode *dir, uint64_t *pos, void *kbuf, uint64_t len);
int ext4_dir_add(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint32_t mode);
int ext4_dir_remove(struct ext4_fs *fs, struct inode *dir, const char *name);
int ext4_dir_set(struct ext4_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint32_t mode);
int ext4_dir_init(struct ext4_fs *fs, struct inode *dir, uint32_t parent);
int ext4_dir_empty(struct ext4_fs *fs, struct inode *dir);

/* ops.c */
extern const struct inode_ops ext4_dir_iops, ext4_file_iops, ext4_link_iops, ext4_special_iops;
extern const struct file_ops ext4_file_fops, ext4_dir_fops;

#endif
