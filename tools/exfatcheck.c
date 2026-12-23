/*
 * exfatcheck: checks an exFAT volume, written from Microsoft's exFAT
 * specification (2019), and copies its files out.
 *
 *   exfatcheck check IMAGE [--allow-dirty]
 *   exfatcheck ls IMAGE
 *   exfatcheck extract IMAGE DIR
 *
 * It checks the main and backup boot regions (checksums, signatures,
 * sizes), the allocation bitmap and up-case table entries and their
 * checksums, and then every directory: entry set checksums, name entries
 * and name hashes, duplicate names (compared through the volume's up-case
 * table), sizes, valid data lengths, and every file's clusters, contiguous
 * or chained.  Every cluster in use must be marked in the bitmap, and every
 * marked cluster must be in use (lost clusters); no cluster may belong to
 * two files.  The VolumeDirty flag must be clear unless --allow-dirty is
 * given.  (The checks are in tools/exfat.c.)
 *
 * extract honours the valid data length: bytes past it come out as zeros.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    tool_name = "exfatcheck";
    if (argc < 3 || (strcmp(argv[1], "check") && strcmp(argv[1], "ls") && strcmp(argv[1], "extract")) ||
        (!strcmp(argv[1], "extract") && argc < 4)) {
        fprintf(stderr, "usage: exfatcheck check IMAGE [--allow-dirty]\n"
                        "       exfatcheck ls IMAGE\n"
                        "       exfatcheck extract IMAGE DIR\n");
        return 2;
    }
    const char *cmd = argv[1], *img = argv[2];
    struct exfat v;
    char *err;
    if (!exfat_open(&v, img, &err)) {
        printf("exfatcheck: %s: %s\n", img, err);
        return 1;
    }
    bool dirty = false;
    for (int i = 3; i < argc; i++) dirty |= !strcmp(argv[i], "--allow-dirty");
    struct exfat_check ck;
    exfat_check(&ck, &v, dirty);
    if (!strcmp(cmd, "ls")) {
        for (size_t i = 0; i < ck.nfiles; i++) {
            const struct exfat_file *f = &ck.files[i];
            printf("%c %10llu %-6s %s\n", f->attr & 0x10 ? 'd' : '-', (unsigned long long)f->size,
                   f->nofat ? "contig" : "chain", f->path);
        }
    } else if (!strcmp(cmd, "extract")) {
        exfat_extract(&ck, argv[3]);
    }
    if (ck.free >= 0)
        printf("exfatcheck: %u clusters of %u bytes, %ld free, %zu files and directories\n", v.count, v.cs, ck.free,
               ck.nfiles);
    else
        printf("exfatcheck: %u clusters of %u bytes, ? free, %zu files and directories\n", v.count, v.cs, ck.nfiles);
    if (ck.nproblems) {
        for (size_t i = 0; i < ck.nproblems && i < 60; i++) printf("  %s\n", ck.problems[i]);
        if (ck.nproblems > 60) printf("  ... and %zu more\n", ck.nproblems - 60);
        return 1;
    }
    printf("exfatcheck: clean\n");
    return 0;
}
