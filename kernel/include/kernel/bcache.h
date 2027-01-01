/*
 * bcache.h: the buffer cache, 4 KiB blocks of block devices kept in memory.
 *
 * A buffer is found by (device, block number).  bread() returns it filled
 * from the disk; bget() returns it without reading, for callers about to
 * overwrite all of it.  Every bread/bget is paired with one brelse.
 *
 * Buffers carry no lock of their own: the file system serializes its
 * users (DittoFS holds one mutex per mounted file system).  The cache
 * only makes sure two readers of the same block do one read.
 *
 * Dirty buffers belong to whoever dirtied them: the cache never writes
 * one back by itself, because a journaling file system decides when each
 * may reach the disk.  Clean, unused buffers are reused least recently
 * used first.  When everything is dirty the cache grows past its target
 * rather than fail; bcache_pressure() tells file systems to commit.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_BCACHE_H
#define KERNEL_BCACHE_H

#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/wait.h>

#define BC_SIZE 4096u
#define BC_SECTORS (BC_SIZE / SECTOR_SIZE)

#define B_VALID  1u        /* data matches the disk or is newer */
#define B_DIRTY  2u        /* newer than the disk */
#define B_META   4u        /* part of a journal transaction: written home only after commit */
#define B_DATA   8u        /* ordered file data of a transaction: written before its commit */

struct buf {
    struct blkdev *bd;
    uint64_t blockno;               /* in 4 KiB blocks from the start of bd */
    uint8_t *data;
    uint32_t flags;
    uint8_t dmask;                  /* dirty 512-byte sectors (bdirty_range); 0 with B_DIRTY: all */
    int refs;
    struct mutex io;                /* held while the block is read in */
    struct deck_node hash, lru;
    struct deck_node tx;            /* a journal's list of the buffers it holds */
    void *owner;                    /* that journal */
};

struct buf *bread(struct blkdev *bd, uint64_t blockno);    /* ERR_PTR(-EIO/-ENOMEM) */
struct buf *bget(struct blkdev *bd, uint64_t blockno);
void brelse(struct buf *b);
struct buf *bhold(struct buf *b);   /* one more reference */
/* The cached buffer for the block, with a reference, or NULL if none. */
struct buf *bpeek(struct blkdev *bd, uint64_t blockno);
/* Read-ahead: blocks [first, first + n) that are not cached yet, read with
 * as few commands as the run allows (up to BC_RA_MAX blocks) and cached
 * clean.  Only for blocks that are never written around the cache (file
 * data); a failure is ignored (bread reads the block again). */
#define BC_RA_MAX 32u
void bcache_readahead(struct blkdev *bd, uint64_t first, uint32_t n);
bool bcache_has(struct blkdev *bd, uint64_t blockno);
void bdirty(struct buf *b);         /* the data changed (also marks it valid) */
/* Only bytes [off, off+len) changed: bwrite writes just the sectors that
 * hold them (so a FAT update does not rewrite the boot sector beside it). */
void bdirty_range(struct buf *b, uint32_t off, uint32_t len);
int bwrite(struct buf *b);          /* write it now; clears B_DIRTY */
/* Write a run of buffers for consecutive blocks with as few requests as
 * the device allows; clears B_DIRTY on each.  Order of bs[] is kept. */
int bwrite_many(struct buf **bs, int n);
/* The block was freed: its contents no longer matter. */
void bforget(struct buf *b);

/* Dirty buffers count against this many; above it, commit. */
bool bcache_pressure(void);
void bcache_stats(uint64_t *buffers, uint64_t *dirty, uint64_t *target);

/* Raw access to a device: write out what is not held by a journal, and
 * drop clean copies so later reads see the disk. */
int bcache_sync_dev(struct blkdev *bd);
void bcache_forget_dev(struct blkdev *bd);

#endif
