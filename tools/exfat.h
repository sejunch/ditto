/*
 * exfat.h: exFAT for the tools that make and check volumes (mkexfat.c,
 * exfatcheck.c, exfattest.c), written from Microsoft's exFAT
 * specification (2019), independently of the kernel's driver.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_TOOLS_EXFAT_H
#define DITTO_TOOLS_EXFAT_H

#include "tool.h"

#define EXFAT_EOC 0xFFFFFFFFu

/* The entry set checksum (bytes 2 and 3 left out), and the 32-bit one of
   the boot region and the up-case table (the bytes at skip[] left out). */
uint16_t exfat_csum16(const uint8_t *data, size_t n);
uint32_t exfat_csum32(const uint8_t *data, size_t n, const size_t *skip, size_t nskip);

/* UTF-8 to UTF-16 units (at most max); the count.  UTF-16 to UTF-8, a
   lone surrogate read as U+FFFD; a new string. */
size_t utf8_to_utf16(const char *s, uint16_t *out, size_t max);
char *utf16_to_utf8(const uint16_t *u, size_t n);

/* ---- a volume, read whole ---- */

struct exfat {
    uint8_t *data;
    size_t len;
    uint64_t part_off, vol_len;
    uint32_t fat_off, fat_len, heap_off, count, root, serial;
    uint16_t rev, flags;
    uint8_t sshift, cshift, nfats, drive, percent;
    uint32_t ss, cs;
    uint64_t fat_base;
};

/* false (with why in *err) when it is no exFAT volume */
bool exfat_open(struct exfat *v, const char *path, char **err);
uint32_t exfat_fat(const struct exfat *v, uint32_t c);
uint64_t exfat_cpos(const struct exfat *v, uint32_t c);
static inline bool exfat_valid(const struct exfat *v, uint32_t c) { return c >= 2 && c < v->count + 2; }

/* ---- the checker ---- */

struct exfat_file {
    char *path;
    uint16_t attr;
    uint64_t size, valid;
    uint32_t first;
    bool nofat;
    uint32_t *cl;
    size_t ncl;
};

struct exfat_check {
    struct exfat *v;
    bool allow_dirty;
    char **problems;
    size_t nproblems;
    const char **owner;             /* by cluster */
    struct exfat_file *files;
    size_t nfiles;
    uint16_t up[65536];
    long free;                      /* -1: not known */
    char *label;
};

/* Check the whole volume: problems[] says what is wrong, files[] what is
   on it (in the order the directories hold them). */
void exfat_check(struct exfat_check *ck, struct exfat *v, bool allow_dirty);
/* The bytes of clusters, length of them at most. */
uint8_t *exfat_read(const struct exfat *v, const uint32_t *cl, size_t n, uint64_t length, size_t *got);
/* Copy the files out into a host directory (zeros past the valid length). */
void exfat_extract(const struct exfat_check *ck, const char *out);

#endif
