/*
 * dfslib.h: what mkfs.dittofs and fsck.dittofs share: the device, the
 * checksums, the layout arithmetic and journal replay.  The tools build
 * for Ditto (musl) and for the build machine alike.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DFSLIB_H
#define DFSLIB_H

#include <fs/dittofs.h>
#include <lib/crc32c.h>
#include <stdbool.h>
#include <stdint.h>

struct dev {
    int fd;
    const char *path;
    uint64_t blocks;                /* 4 KiB blocks on the device */
};

extern bool ko;                     /* Korean messages (lang_is_korean) */
extern const char *prog;

/* Message in Korean or English, to stderr with the program name. */
void say(const char *k, const char *e, ...);
void die(const char *k, const char *e, ...) __attribute__((noreturn));

int dev_open(struct dev *d, const char *path, bool write);
int dev_read(struct dev *d, uint64_t blk, void *buf);
int dev_write(struct dev *d, uint64_t blk, const void *buf);
int dev_sync(struct dev *d);
void dev_close(struct dev *d);

uint32_t inode_crc(uint32_t n, const struct dfs_inode *di);
void super_seal(struct dfs_super *s);
bool super_ok(const struct dfs_super *s, uint64_t dev_blocks, const char **why);

/* Replay a committed transaction left in the journal.  Returns the number
 * of blocks replayed (0 if none), or -1 on an I/O error.  With dry, only
 * says what it would do. */
long journal_replay(struct dev *d, const struct dfs_super *s, bool dry);

static inline bool bit_get(const uint8_t *m, uint64_t i) { return m[i / 8] & (1u << (i % 8)); }
static inline void bit_set(uint8_t *m, uint64_t i) { m[i / 8] |= (uint8_t)(1u << (i % 8)); }
static inline void bit_clear(uint8_t *m, uint64_t i) { m[i / 8] &= (uint8_t)~(1u << (i % 8)); }

#endif
