/*
 * fat32test: check tools/fat32.c: build an image of random files and read
 * them back through its own small reader.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat32.h"
#include "tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint8_t *random_bytes(size_t n)
{
    uint8_t *p = xmalloc(n);
    for (size_t i = 0; i < n; i++) p[i] = rand();
    return p;
}

int main(void)
{
    tool_name = "fat32";
    srand(time(NULL));
    static const char cfg[] = "cmdline=quiet\ntimeout=3\n";
    struct fat32_file want[] = {
        {"EFI/BOOT/BOOTX64.EFI", random_bytes(16384), 16384},
        {"DITTO/DITTO.BIN", random_bytes(700001), 700001},
        {"DITTO/INITRD.CPI", random_bytes(3000000), 3000000},
        {"DITTO/DITTO.CFG", (const uint8_t *)cfg, sizeof cfg - 1},
        {"README.TXT", NULL, 0},
    };
    size_t nwant = sizeof want / sizeof want[0], ngot;
    uint8_t *img = make_fat32(40 << 20, want, nwant, "DITTO EFI", 2048, 0x44545430);
    struct fat32_file *got = read_fat32(img, &ngot);
    int bad = ngot != nwant;
    for (size_t i = 0; i < nwant; i++) {
        size_t j = 0;
        while (j < ngot && strcmp(got[j].path, want[i].path)) j++;
        if (j == ngot || got[j].size != want[i].size || (want[i].size && memcmp(got[j].data, want[i].data, want[i].size))) {
            printf("fat32: self-check FAILED: %s\n", want[i].path);
            bad = 1;
        }
    }
    if (bad) {
        printf("fat32: self-check FAILED (%zu files read back)\n", ngot);
        return 1;
    }
    printf("fat32: self-check ok (%zu files in %d MiB)\n", nwant, 40);
    return 0;
}
