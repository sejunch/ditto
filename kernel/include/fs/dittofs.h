/*
 * dittofs.h: the on-disk format of DittoFS, Ditto's own file system.
 * The kernel, mkfs.dittofs and fsck.dittofs all build from this header.
 *
 * Everything is little-endian, in 4 KiB blocks:
 *
 *   block 0                  superblock
 *   journal_start ...        the journal (its own superblock first)
 *   ibitmap_start ...        one bit per inode, 1 = in use
 *   bbitmap_start ...        one bit per block, 1 = in use (metadata areas included)
 *   itable_start ...         inodes, 256 bytes each, 16 to a block
 *   data_start ...           directories, file data, indirect blocks
 *
 * Inode numbers start at 1; inode 1 is reserved, 2 is the root.
 *
 * Files map their blocks like ext2: 12 direct pointers, then single,
 * double and triple indirect blocks of 1024 pointers each.  A pointer of
 * 0 is a hole.  Symlinks of up to 59 bytes keep their target in the
 * pointer array ("fast" symlinks).
 *
 * Directories are lists of variable-length records that never cross a
 * block boundary; "." and ".." are real records at the start.
 *
 * Crash safety: every metadata change goes through the journal (see
 * below) and file data is written before the metadata that points to it
 * commits ("ordered" mode).  After a crash, mounting replays the last
 * committed transaction; nothing half-written is ever visible.  Files
 * that are open but unlinked, and truncations in progress, are kept on an
 * orphan list so that a crash cannot leak their blocks.
 *
 * Checksums are CRC-32C: the superblock, each inode, the journal's own
 * blocks and every block copied into the journal.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_DITTOFS_H
#define FS_DITTOFS_H

#include <stddef.h>
#include <stdint.h>

#define DFS_MAGIC          "DITTOFS1"
#define DFS_VERSION        1
#define DFS_BLOCK_SIZE     4096u
#define DFS_INODE_SIZE     256u
#define DFS_INODES_PER_BLOCK (DFS_BLOCK_SIZE / DFS_INODE_SIZE)
#define DFS_BITS_PER_BLOCK (DFS_BLOCK_SIZE * 8u)
#define DFS_PTRS_PER_BLOCK (DFS_BLOCK_SIZE / 4u)
#define DFS_NDIRECT        12
#define DFS_IND            12
#define DFS_DIND           13
#define DFS_TIND           14
#define DFS_NPTRS          15
#define DFS_FAST_SYMLINK   (DFS_NPTRS * 4u)     /* longest target kept inline, plus NUL */
#define DFS_ROOT_INO       2
#define DFS_FIRST_INO      3
#define DFS_NAME_MAX       255
#define DFS_MAX_BLOCKS     0xFFFFFFFFull        /* pointers are 32-bit */

/* superblock state */
#define DFS_STATE_CLEAN    1        /* unmounted cleanly */
#define DFS_STATE_ERRORS   2        /* the kernel found damage: run fsck */

struct dfs_super {
    char magic[8];                  /* "DITTOFS1" */
    uint32_t version;
    uint32_t block_size;
    uint64_t block_count;
    uint32_t inode_count;
    uint32_t free_inodes;
    uint64_t free_blocks;
    uint64_t journal_start, journal_blocks;
    uint64_t ibitmap_start, ibitmap_blocks;
    uint64_t bbitmap_start, bbitmap_blocks;
    uint64_t itable_start, itable_blocks;
    uint64_t data_start;
    uint32_t root_ino;
    uint32_t state;
    uint32_t orphan_head;           /* first inode on the orphan list, 0 if none */
    uint32_t mount_count;
    int64_t mkfs_time, mount_time, write_time;
    uint8_t uuid[16];
    char label[32];
    char creator[32];               /* what made it, e.g. "mkfs.dittofs 1" */
    uint8_t reserved[DFS_BLOCK_SIZE - 232 - 4];
    uint32_t crc;                   /* CRC-32C of everything before it */
};

/* inode flags */
#define DFS_IF_ORPHAN     1u        /* on the orphan list: free blocks past size, or all if nlink 0 */

struct dfs_inode {
    uint32_t mode;                  /* Linux S_IF* | permissions; 0 = free */
    uint32_t nlink;
    uint32_t uid, gid;
    uint64_t size;
    uint64_t blocks;                /* 512-byte units allocated, indirect blocks included */
    int64_t atime, mtime, ctime, btime;
    uint32_t atime_ns, mtime_ns, ctime_ns, btime_ns;
    uint32_t flags;
    uint32_t generation;
    uint64_t rdev;
    uint32_t block[DFS_NPTRS];      /* or a fast symlink's target */
    uint32_t orphan_next;           /* next inode on the orphan list */
    uint8_t reserved[DFS_INODE_SIZE - 160 - 4];
    uint32_t crc;                   /* CRC-32C of the inode before this field, seeded with its number */
};

/* directory records */
#define DFS_DIRENT_HEADER 8u
struct dfs_dirent {
    uint32_t ino;                   /* 0: unused space */
    uint16_t rec_len;               /* to the next record, a multiple of 4 */
    uint8_t name_len;
    uint8_t type;                   /* DT_* */
    char name[];
};
#define DFS_REC_LEN(namelen) (((DFS_DIRENT_HEADER + (namelen)) + 3u) & ~3u)

/*
 * The journal.  Its first block is the journal superblock; transactions
 * are written from the second block on, one at a time:
 *
 *   descriptor  (tags naming the home blocks of the copies that follow)
 *   copies ...
 *   [descriptor, copies ...]       when one descriptor is not enough
 *   commit
 *
 * A transaction counts only if its commit block carries the journal's
 * current sequence number and every copy's checksum matches its tag.
 * Replay writes the copies home.  After a transaction is written home
 * the sequence number goes up, which retires it; so the journal holds at
 * most one transaction and never wraps.
 *
 * A copy that happens to begin with DFS_JMAGIC is stored with those four
 * bytes zeroed and the tag marked ESCAPED, so it cannot pass for a
 * journal block.
 */
#define DFS_JMAGIC        0x314A4644u   /* "DFJ1" */
#define DFS_JT_SUPER      1u
#define DFS_JT_DESC       2u
#define DFS_JT_COMMIT     3u
#define DFS_TAG_ESCAPED   1u
#define DFS_TAG_LAST      2u            /* last tag of its descriptor */

struct dfs_jheader {
    uint32_t magic;
    uint32_t type;
    uint64_t seq;
};

struct dfs_jsuper {
    struct dfs_jheader h;           /* seq: the next transaction's number */
    uint64_t blocks;                /* journal length, this block included */
    uint64_t replayed;              /* transactions replayed at mount, for curiosity */
    uint8_t reserved[DFS_BLOCK_SIZE - 16 - 16 - 4];
    uint32_t crc;
};

struct dfs_jtag {
    uint64_t home;                  /* block number on the file system */
    uint32_t flags;
    uint32_t crc;                   /* CRC-32C of the block's true contents */
};

#define DFS_TAGS_PER_DESC ((DFS_BLOCK_SIZE - sizeof(struct dfs_jheader) - 8u) / sizeof(struct dfs_jtag))

struct dfs_jdesc {
    struct dfs_jheader h;
    uint32_t count;
    uint32_t crc;                   /* of the tags */
    struct dfs_jtag tags[DFS_TAGS_PER_DESC];
};

struct dfs_jcommit {
    struct dfs_jheader h;
    uint64_t nblocks;               /* copies in the whole transaction */
    int64_t time;
    uint8_t reserved[DFS_BLOCK_SIZE - 16 - 16 - 4];
    uint32_t crc;
};

_Static_assert(sizeof(struct dfs_super) == DFS_BLOCK_SIZE, "superblock size");
_Static_assert(sizeof(struct dfs_inode) == DFS_INODE_SIZE, "inode size");
_Static_assert(sizeof(struct dfs_jsuper) == DFS_BLOCK_SIZE, "journal superblock size");
_Static_assert(sizeof(struct dfs_jdesc) <= DFS_BLOCK_SIZE, "descriptor size");
_Static_assert(sizeof(struct dfs_jcommit) == DFS_BLOCK_SIZE, "commit size");
_Static_assert(offsetof(struct dfs_inode, crc) == DFS_INODE_SIZE - 4, "inode crc");
_Static_assert(offsetof(struct dfs_super, crc) == DFS_BLOCK_SIZE - 4, "super crc");

#endif
