/*
 * ntfs.h: NTFS for the tools that make and read test volumes (mkntfs.c,
 * ntfsls.c, ntfstest.c), written from the published descriptions of the
 * format (the Linux-NTFS project's documentation, as ntfs-3g and Linux's
 * ntfs3 read it), independently of the kernel's driver.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_TOOLS_NTFS_H
#define DITTO_TOOLS_NTFS_H

#include "tool.h"

#include <setjmp.h>
#include <stdio.h>

#define NTFS_SECTOR 512

/* ---- the update sequence (fixup) array of FILE and INDX blocks ---- */

/* Write it in place (the blocks of a new volume carry usn 1). */
void ntfs_fixup_write(uint8_t *block, uint16_t usn);

/* ---- LZNT1 ---- */

/* A compression unit (at most 64 KiB) -> its compressed bytes, chunks with
   their headers. */
void lznt1_compress(const uint8_t *unit, size_t n, struct buf *out);
/* The reference decoder: size bytes (zeros past what the chunks hold). */
uint8_t *lznt1_decompress(const uint8_t *comp, size_t n, size_t size);

/* ---- a Mersenne Twister (MT19937 seeded by init_by_array, integers in
   a range drawn by rejection on the fewest bits), so that a seed gives
   the volumes it always gave ---- */

struct mt {
    uint32_t s[624];
    int i;
};

void mt_seed(struct mt *m, uint32_t seed);
uint32_t mt_next(struct mt *m);
/* k random bits (k <= 64) */
uint64_t mt_bits(struct mt *m, int k);
/* a <= x <= b */
int64_t mt_randint(struct mt *m, int64_t a, int64_t b);

/* ---- reading a volume ---- */

struct ntfs_run {
    int64_t lcn;                    /* -1: sparse */
    uint64_t n;
};

struct ntfs_attr {
    uint32_t type;
    char *name;
    uint16_t flags, id;
    bool resident;
    uint8_t *value;                 /* resident */
    size_t vlen;
    int64_t start, last;            /* non-resident */
    uint8_t cu;
    int64_t alloc, size, init;
    struct ntfs_run *runs;
    size_t nruns;
};

struct ntfs_attrs {
    struct ntfs_attr *v;
    size_t n;
};

struct ntfs_entry {
    char *name;
    uint8_t ns;
    uint64_t ref;
    uint8_t *key;
    size_t klen;
};

struct ntfs {
    FILE *f;
    uint64_t cs, rec, idx;
    int64_t mft_lcn;
    struct ntfs_run *mft_runs;
    size_t mft_nruns;
    uint16_t *upcase;
    size_t nupcase;
    jmp_buf *on_error;              /* where an error goes */
    char error[256];
};

/* Open a volume; false with the reason in v->error. */
bool ntfs_open(struct ntfs *v, const char *path);
void ntfs_close(struct ntfs *v);
/* Every call below that can fail does so by longjmp to *v->on_error,
   with the reason in v->error; ntfs_try() sets that up.  Inside it, call
   the functions directly; NTFS_TRY returns false when one failed. */
#define NTFS_TRY(v, ok, ...)                                                                                          \
    do {                                                                                                               \
        jmp_buf ntfs_jb_, *ntfs_prev_ = (v)->on_error;                                                                 \
        (v)->on_error = &ntfs_jb_;                                                                                     \
        if (!setjmp(ntfs_jb_)) {                                                                                       \
            __VA_ARGS__;                                                                                               \
            (ok) = true;                                                                                               \
        } else {                                                                                                       \
            (ok) = false;                                                                                              \
        }                                                                                                              \
        (v)->on_error = ntfs_prev_;                                                                                    \
    } while (0)

/* Undo a block's fixups in place (error: a torn block). */
void ntfs_fixup_read(struct ntfs *v, uint8_t *b, size_t n);
/* The byte position of MFT record n in the image. */
uint64_t ntfs_record_pos(struct ntfs *v, uint64_t n);
/* MFT record n, fixups undone (v->rec bytes). */
uint8_t *ntfs_record(struct ntfs *v, uint64_t n);
/* The attributes in a record, and all of a file's (through its attribute list). */
struct ntfs_attrs ntfs_attrs_in(struct ntfs *v, const uint8_t *rec);
struct ntfs_attrs ntfs_all_attrs(struct ntfs *v, uint64_t n);
/* A stream's bytes: NULL when the file has no such attribute. */
uint8_t *ntfs_stream(struct ntfs *v, uint64_t n, uint32_t type, const char *name, size_t *len);
/* The entries of directory n's index, in B-tree order. */
struct ntfs_entry *ntfs_entries(struct ntfs *v, uint64_t n, size_t *count);
/* A reparse point's tag, substitute name and flags; false when it has none. */
bool ntfs_reparse(struct ntfs *v, uint64_t n, uint32_t *tag, char **sub, uint32_t *flags);

/* Walk the tree from the root: for each thing, kind ("dir", "file",
   "link"), its path, and for a file its record, for a link its target
   (Windows paths made relative to the mount, as ntfsls has it). */
struct ntfs_item {
    const char *kind;
    char *path;
    uint64_t recno;
    char *target;
};
struct ntfs_item *ntfs_walk(struct ntfs *v, size_t *count);

#endif
