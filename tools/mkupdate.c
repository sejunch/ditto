/*
 * mkupdate: build a Ditto update file, ditto-update.img.
 *
 *   mkupdate --kernel ditto.bin --initrd ditto-initramfs.cpio
 *            [--mbr mbr.bin] [--loader loader.bin] [--efi BOOTX64.EFI]
 *            [--label TEXT] -o ditto-update.img
 *
 * What `ditto update` (user/sbin/ditto.c) installs on a Ditto disk: a
 * 512-byte header (boot/bootfmt.h, DITTO_UPD_*) listing each part with
 * its place, size and SHA-256, then the parts, each from a 4 KiB
 * boundary.  It is a file to copy or download, and a raw disk image too:
 * QEMU attaches it as a drive (tools/dist/run.sh), and Ditto finds it
 * there by its first sector.
 *
 * The label is what the boot menu shows for the new kernel (ASCII, up to
 * 63 characters); without --label it is "Ditto".
 *
 * SPDX-License-Identifier: MIT
 */
#include "../boot/bootfmt.h"
#include "../user/tls/crypto.h"
#include "tool.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    uint32_t c = ~0u;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

static void usage(void)
{
    fprintf(stderr, "usage: mkupdate --kernel KERNEL --initrd CPIO [--mbr MBR] [--loader LOADER] [--efi EFI]\n"
                    "                [--label TEXT] -o OUT\n");
    exit(2);
}

int main(int argc, char **argv)
{
    tool_name = "mkupdate";
    static const char *const names[] = { "kernel", "initrd", "mbr", "loader", "efi" };
    const char *paths[5] = { 0 }, *label = "Ditto", *out = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (i + 1 >= argc) usage();
        if (!strcmp(a, "-o") || !strcmp(a, "--output")) out = argv[++i];
        else if (!strcmp(a, "--label")) label = argv[++i];
        else {
            int k;
            for (k = 0; k < 5; k++)
                if (a[0] == '-' && a[1] == '-' && !strcmp(a + 2, names[k])) break;
            if (k == 5) usage();
            paths[k] = argv[++i];
        }
    }
    if (!paths[0] || !paths[1] || !out) usage();
    if (strlen(label) >= DITTO_E_NAME_MAX) die("the label is longer than %d characters", DITTO_E_NAME_MAX - 1);
    for (const char *c = label; *c; c++)
        if (*c < ' ' || *c > '~') die("the label must be printable ASCII (the boot menus show it)");

    uint8_t head[DITTO_SECTOR] = { 0 };
    memcpy(head, DITTO_UPD_MAGIC, 8);
    put32(head + DITTO_UPD_VERSION, 1);
    memcpy(head + DITTO_UPD_LABEL, label, strlen(label));
    int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) die_errno("%s", out);
    uint64_t at = 4096;
    uint32_t n = 0;
    for (int k = 0; k < 5; k++) {
        if (!paths[k]) continue;
        size_t len;
        uint8_t *data = read_file(paths[k], &len);
        uint8_t *e = head + DITTO_UPD_ITEMS + n * DITTO_UPD_ITEM_SIZE;
        memcpy(e, names[k], strlen(names[k]));
        put64(e + DITTO_UPD_I_OFFSET, at);
        put64(e + DITTO_UPD_I_SIZE, len);
        sha256_ctx c;
        sha256_init(&c);
        sha256_update(&c, data, len);
        sha256_final(&c, e + DITTO_UPD_I_SHA256);
        if (pwrite(fd, data, len, (off_t)at) != (ssize_t)len) die_errno("%s", out);
        at = (at + len + 4095) / 4096 * 4096;
        free(data);
        n++;
    }
    put32(head + DITTO_UPD_COUNT, n);
    put32(head + DITTO_UPD_CRC, crc32_of(head, DITTO_UPD_CRC));
    if (pwrite(fd, head, sizeof head, 0) != (ssize_t)sizeof head) die_errno("%s", out);
    /* whole sectors, so that it is a disk too */
    if (ftruncate(fd, (off_t)at) || close(fd)) die_errno("%s", out);
    printf("mkupdate: %s: %s, %u parts, %llu KiB\n", out, label, n, (unsigned long long)(at / 1024));
    return 0;
}
