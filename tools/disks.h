/*
 * disks.h: what the disk controller tests (AHCI, NVMe, USB) share: their
 * checks, cksum on the host and in Ditto, and disks of random bytes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_TOOLS_DISKS_H
#define DITTO_TOOLS_DISKS_H

#include "vm.h"

extern int disk_passed, disk_failed;

/* "  ok   name", or "  FAIL name" and the detail indented (1500 bytes at most) */
void disk_check(const char *name, bool ok, const char *detail);

/* The first two fields cksum prints (the CRC and the length) for len
   bytes of a file from start (len -1: to its end). */
char *host_cksum(const char *path, uint64_t start, int64_t len);
char *host_cksum_bytes(const void *data, size_t len);
/* The same from cksum DEV in Ditto (the first line that starts with two
   numbers when any_line, else the first two words); "error ..." when it fails. */
char *ditto_cksum(struct vm *vm, const char *dev, bool any_line);

/* n random bytes, the same for the same seed */
uint8_t *random_bytes(uint64_t seed, size_t n);
/* A disk of mib MiB random bytes with an MBR and one partition from
   sector 2048; the partition's byte offset and length. */
void make_partitioned(const char *path, int mib, uint64_t seed, uint64_t *start, uint64_t *len);

/* Power off and return what Ditto printed on the way down (what was not
   yet read, and the rest until QEMU ended); "" when it did not end. */
char *poweroff_log(struct vm *vm);

/* Whether the white-space separated words of text include word. */
bool has_word(const char *text, const char *word);

#endif
