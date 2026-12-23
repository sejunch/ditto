/*
 * fat32.h: write a small FAT32 file system image, for the EFI system
 * partition of a Ditto disk (tools/mkdisk.c --efi), and read one back.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_FAT32_H
#define DITTO_FAT32_H

#include <stddef.h>
#include <stdint.h>

struct fat32_file {
    const char *path;       /* "EFI/BOOT/BOOTX64.EFI": upper-case 8.3 names */
    const uint8_t *data;
    size_t size;
};

/* An image of `size` bytes holding the files; dies when they do not fit
   or a name is not 8.3. */
uint8_t *make_fat32(size_t size, const struct fat32_file *files, size_t nfiles, const char *label, uint32_t hidden,
                    uint32_t volume_id);

/* Every file in an image made by make_fat32 (paths allocated). */
struct fat32_file *read_fat32(const uint8_t *img, size_t *nfiles);

#endif
