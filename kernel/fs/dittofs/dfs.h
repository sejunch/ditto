/*
 * dfs.h: DittoFS inside the kernel.  The disk format is in <fs/dittofs.h>.
 *
 *   super.c    mount, unmount, statfs, sync, the commit thread
 *   journal.c  transactions, commit, replay
 *   alloc.c    block and inode bitmaps
 *   inode.c    inodes, block maps, truncation, the orphan list
 *   dir.c      directory records
 *   ops.c      the VFS operations
 *
 * Locking: one mutex per mounted file system (fs->lock) covers all of
 * its state, its buffers and the inodes' private parts.  Operations hold
 * it from start to end; reads and writes take it per block and copy to
 * or from user memory outside it, so a page fault never waits on it.
 *
 * Transactions: an operation calls dfs_tx_begin(fs, credits) first, which
 * commits the running transaction if the journal could not take `credits`
 * more blocks.  Every metadata buffer it changes goes through dfs_meta(),
 * every file data buffer through dfs_data().  An operation never commits
 * half-way, except loops that leave the file system consistent at each
 * step (writing a file block by block, freeing a file's blocks).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DFS_INTERNAL_H
#define DFS_INTERNAL_H

#include <fs/dittofs.h>
#include <kernel/bcache.h>
#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#define DFS_IHASH 256

struct dfs_fs {
    struct super *sb;
    struct blkdev *bd;
    struct dfs_super ds;            /* the superblock as it will next be written */
    struct mutex lock;
    bool readonly;

    /* the running transaction */
    struct deck tx_meta;            /* buffers with B_META, through buf->tx */
    struct deck tx_data;            /* buffers with B_DATA */
    uint64_t tx_nmeta;
    uint64_t jseq;                  /* number of the next transaction */
    uint64_t jcap;                  /* metadata blocks one transaction may hold */
    uint8_t *jbuf;                  /* a block of scratch for journal blocks */
    uint8_t *pending;               /* blocks freed by the running transaction */
    uint64_t npending;
    bool sb_dirty;                  /* commit the superblock even with nothing else */
    struct buf **chunk;             /* scratch: one descriptor's buffers */

    /* the commit thread */
    struct task *flusher;
    struct wait_queue flush_wq;
    volatile bool stopping;
    volatile bool flusher_done;
    uint64_t last_commit;           /* jiffies */

    struct deck ihash[DFS_IHASH];   /* cached inodes by number */
    uint64_t bhint;                 /* where block allocation looks first */
    uint32_t ihint;

    /* statistics, shown in /proc/ditto/dittofs */
    uint64_t commits, journal_writes, replayed, orphans_done;
    bool errors;
};

struct dfs_ii {
    struct dfs_fs *fs;
    uint32_t block[DFS_NPTRS];
    uint32_t flags;
    uint32_t generation;
    uint32_t orphan_next;
    int64_t btime;
    uint32_t btime_ns;
    struct deck_node hash;
    struct inode *vfs;
};

static inline struct dfs_fs *FS(struct inode *ino) { return ino->sb->priv; }
static inline struct dfs_ii *II(struct inode *ino) { return ino->priv; }

/* super.c */
void dfs_error(struct dfs_fs *fs, const char *what, uint64_t n);
void dfs_lock(struct dfs_fs *fs);
void dfs_unlock(struct dfs_fs *fs);
bool dfs_lock_unless_held(struct dfs_fs *fs);  /* true if it took the lock */
int64_t dfs_now(void);
int64_t dfs_now_ns(uint32_t *ns);       /* seconds, and the nanoseconds in *ns */

/* journal.c */
int dfs_journal_load(struct dfs_fs *fs);        /* checks, replays */
int dfs_tx_begin(struct dfs_fs *fs, uint64_t credits);
void dfs_meta(struct dfs_fs *fs, struct buf *b);
void dfs_data(struct dfs_fs *fs, struct buf *b);
void dfs_sb_dirty(struct dfs_fs *fs);
int dfs_commit(struct dfs_fs *fs);
/* A freed block: drop its dirty data and keep it from reuse until commit. */
void dfs_block_freed(struct dfs_fs *fs, uint64_t blk);
bool dfs_block_pending(struct dfs_fs *fs, uint64_t blk);

/* alloc.c */
int dfs_alloc_block(struct dfs_fs *fs, uint64_t goal, uint64_t *out);
int dfs_free_block(struct dfs_fs *fs, uint64_t blk);
int dfs_alloc_inode(struct dfs_fs *fs, bool dir, uint32_t *out);
int dfs_free_inode(struct dfs_fs *fs, uint32_t ino);
int dfs_count_free(struct dfs_fs *fs, uint64_t *blocks, uint32_t *inodes);

/* inode.c */
struct inode *dfs_iget(struct dfs_fs *fs, uint32_t ino, int *err);
struct inode *dfs_new_inode(struct dfs_fs *fs, struct inode *dir, uint32_t mode, int *err);
int dfs_write_inode(struct dfs_fs *fs, struct inode *ino);
/* The disk block of a file's block number; 0 for a hole unless alloc.
 * *fresh is set when the block was just allocated (contents undefined). */
int dfs_bmap(struct dfs_fs *fs, struct inode *ino, uint64_t idx, bool alloc,
             uint64_t *out, bool *fresh);
/* Free blocks from file block `first` on, as many as the running
 * transaction takes; *more when some remain. */
int dfs_free_tail(struct dfs_fs *fs, struct inode *ino, uint64_t first, bool *more);
int dfs_truncate_locked(struct dfs_fs *fs, struct inode *ino, uint64_t size);
int dfs_orphan_add(struct dfs_fs *fs, struct inode *ino);
int dfs_orphan_remove(struct dfs_fs *fs, struct inode *ino);
int dfs_orphans_process(struct dfs_fs *fs);
void dfs_ihash_add(struct dfs_fs *fs, struct inode *ino);
void dfs_ihash_remove(struct dfs_fs *fs, struct inode *ino);
void dfs_evict(struct inode *ino);
void dfs_set_ops(struct inode *ino);
uint64_t dfs_blocks_of(uint64_t size);

/* dir.c */
int dfs_dir_lookup(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t *ino);
int dfs_dir_add(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint8_t type);
int dfs_dir_remove(struct dfs_fs *fs, struct inode *dir, const char *name);
int dfs_dir_retarget(struct dfs_fs *fs, struct inode *dir, const char *name, uint32_t ino, uint8_t type);
int dfs_dir_init(struct dfs_fs *fs, struct inode *dir, uint32_t parent);
int dfs_dir_empty(struct dfs_fs *fs, struct inode *dir, bool *empty);
int64_t dfs_dir_getdents(struct dfs_fs *fs, struct inode *dir, uint64_t *pos, void *kbuf, uint64_t len);

/* ops.c */
extern const struct inode_ops dfs_dir_iops, dfs_file_iops, dfs_link_iops, dfs_special_iops;
extern const struct file_ops dfs_dir_fops, dfs_file_fops;

#endif
