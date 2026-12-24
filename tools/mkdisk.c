/*
 * mkdisk: build a bootable Ditto disk image (BIOS and UEFI, MBR).
 *
 *   mkdisk --mbr mbr.bin --loader loader.bin --kernel ditto.bin
 *          --initrd ditto-initramfs.cpio [--cmdline "..."] [--timeout 3]
 *          [--efi BOOTX64.EFI] [--data data.img] -o ditto.img
 *
 * The image:
 *
 *   LBA 0         boot/mbr.S, with the partition table
 *   LBA 1..64     boot/loader.S, its header (the boot menu, here with one
 *                 kernel) filled in; sector 0 names this copy
 *   LBA 65..128   the same again: the copy `ditto update` writes next
 *   1 MiB         partition 1 (type 0xDA, "non-file-system data", marked
 *                 active): the kernel's bytes, then the initramfs on the
 *                 next 4 KiB boundary, and room for three more of them (at
 *                 least 128 MiB in all), where updates go; see
 *                 boot/bootfmt.h and user/sbin/ditto.c
 *   after it      partition 3 (type 0xEF), only with --efi: the EFI system
 *                 partition, FAT32, with \EFI\BOOT\BOOTX64.EFI (boot/efi.c)
 *                 and \DITTO\ holding the kernel, the initramfs and
 *                 DITTO.CFG (the command line and the countdown);
 *                 tools/fat32.c writes it
 *   after that    partition 2 (type 0x83), only with --data: a file system
 *                 image to carry along, such as DittoFS
 *
 * The EFI partition takes slot 3 so that the data partition keeps its
 * number (/dev/vda2 and the like) with or without it.
 *
 * The kernel's own Multiboot header (the "a.out kludge" kind, which
 * boot/loader.S relies on) says where its bytes go and where to jump;
 * this program reads it so that the loader only has to copy.
 *
 * Write the image to a USB stick with dd and a PC boots it, with a BIOS
 * through partition 1 and with UEFI through partition 3; QEMU boots it
 * with -drive file=ditto.img, and with OVMF as its firmware the UEFI way.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../boot/bootfmt.h"
#include "fat32.h"
#include "tool.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SECTOR DITTO_SECTOR
#define LOADER_SECTORS DITTO_LOADER_SECTORS
#define PART1_LBA DITTO_FIRST_PART_LBA  /* 1 MiB, where partitioners put the first one */
#define BOOT_PART_MIN (128u << 11)      /* sectors: 128 MiB */

/* CRC-32 (zlib's), which the boot menu keeps for each kernel */
static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    uint32_t c = ~0u;
    while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}
#define MB_MAGIC 0x1BADB002u
#define MB_AOUT (1u << 16)

struct mb {
    size_t start, size;
    uint32_t load_addr, bss_end, entry;
};

/* Find the Multiboot header in the first 8 KiB; return its fields. */
static struct mb multiboot_header(const uint8_t *k, size_t len)
{
    long lim = (long)(len < 8192 ? len : 8192) - 32;
    for (long off = 0; off < lim; off += 4) {
        uint32_t magic = get32(k + off), flags = get32(k + off + 4), check = get32(k + off + 8);
        if (magic != MB_MAGIC || (uint32_t)(magic + flags + check) != 0) continue;
        if (!(flags & MB_AOUT)) die("the kernel's Multiboot header has no load addresses (flag 16)");
        uint32_t header_addr = get32(k + off + 12), load_addr = get32(k + off + 16), load_end = get32(k + off + 20);
        uint32_t bss_end = get32(k + off + 24), entry = get32(k + off + 28);
        long start = off - ((long)header_addr - (long)load_addr);
        if (start < 0) die("the kernel's Multiboot header puts its load address before the file");
        size_t size = load_end ? (size_t)(load_end - load_addr) : len - start;
        if (start + size > len) die("the kernel file is shorter than its Multiboot header says");
        uint32_t end = load_addr + size;
        return (struct mb){start, size, load_addr, bss_end > end ? bss_end : end, entry};
    }
    die("no Multiboot header in the kernel's first 8 KiB");
}

static uint64_t sectors(uint64_t n) { return (n + SECTOR - 1) / SECTOR; }

/* the old cylinder/head/sector form, saturated as everyone does */
static void chs(uint64_t lba, uint8_t out[3])
{
    uint64_t heads = 255, spt = 63, c = lba / (heads * spt);
    if (c > 1023) {
        out[0] = 254, out[1] = 255, out[2] = 255;
        return;
    }
    out[0] = (lba / spt) % heads;
    out[1] = ((c >> 2) & 0xC0) | (lba % spt + 1);
    out[2] = c & 0xFF;
}

static void part_entry(uint8_t *e, int active, uint8_t type, uint64_t lba, uint64_t count)
{
    e[0] = active ? 0x80 : 0;
    chs(lba, e + 1);
    e[4] = type;
    chs(lba + count - 1, e + 5);
    put32(e + 8, lba);
    put32(e + 12, count);
}

static void usage(void)
{
    fprintf(stderr, "usage: mkdisk --mbr MBR --loader LOADER --kernel KERNEL [--initrd CPIO] [--cmdline TEXT]\n"
                    "              [--timeout N] [--label NAME] [--data IMAGE] [--efi BOOTX64.EFI] -o OUT\n");
    exit(2);
}

static void write_all(int fd, const void *p, size_t n, const char *path)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            die_errno("%s", path);
        }
        b += w, n -= w;
    }
}

int main(int argc, char **argv)
{
    tool_name = "mkdisk";
    const char *mbr_path = NULL, *loader_path = NULL, *kernel_path = NULL, *initrd_path = NULL, *cmdline = "";
    const char *data_path = NULL, *efi_path = NULL, *out_path = NULL, *label = "Ditto";
    long timeout = 3;
    for (int i = 1; i < argc; i++) {
        static const char *const names[] = {"--mbr", "--loader", "--kernel", "--initrd", "--cmdline",
                                            "--timeout", "--data", "--efi", "--output", "-o", "--label"};
        const char **dst[] = {&mbr_path, &loader_path, &kernel_path, &initrd_path, &cmdline,
                              NULL, &data_path, &efi_path, &out_path, &out_path, &label};
        const char *val = NULL;
        size_t k;
        for (k = 0; k < sizeof names / sizeof names[0]; k++) {
            size_t n = strlen(names[k]);
            if (!strcmp(argv[i], names[k])) {
                if (++i >= argc) usage();
                val = argv[i];
                break;
            }
            if (!strncmp(argv[i], names[k], n) && argv[i][n] == '=' && names[k][1] == '-') {
                val = argv[i] + n + 1;
                break;
            }
        }
        if (!val) usage();
        if (dst[k]) {
            *dst[k] = val;
        } else {
            char *end;
            timeout = strtol(val, &end, 10);
            if (!*val || *end) die("--timeout: not a number: %s", val);
        }
    }
    if (!mbr_path || !loader_path || !kernel_path || !out_path) usage();

    size_t mbr_len, loader_len, klen, initrd_len = 0, efi_len = 0;
    uint8_t *mbr = read_file(mbr_path, &mbr_len);
    uint8_t *loader = read_file(loader_path, &loader_len);
    uint8_t *kernel = read_file(kernel_path, &klen);
    uint8_t *initrd = initrd_path && *initrd_path ? read_file(initrd_path, &initrd_len) : NULL;
    uint64_t data_size = 0;         /* copied in pieces below, holes kept */
    if (data_path && *data_path) {
        struct stat st;
        if (stat(data_path, &st)) die_errno("%s", data_path);
        data_size = st.st_size;
    }

    if (mbr_len > 446) die("the MBR code is %zu bytes; it must fit in 446", mbr_len);
    if (loader_len > LOADER_SECTORS * SECTOR)
        die("the loader is %zu bytes; it must fit in %d", loader_len, LOADER_SECTORS * SECTOR);
    if (loader_len < 16 || memcmp(loader + DITTO_HDR_MAGIC, "DTOLDR02", 8)) die("the loader has no DTOLDR02 header at offset 8");
    if (mbr_len < DITTO_MBR_MAGIC + 4 || memcmp(mbr + DITTO_MBR_MAGIC, "DTMB", 4))
        die("the MBR code is not the kind that reads one of two loader copies (DTMB)");
    if (strlen(label) >= DITTO_E_NAME_MAX) die("the label is longer than %d bytes", DITTO_E_NAME_MAX - 1);
    size_t cmdlen = strlen(cmdline);
    if (cmdlen > 255) die("the command line is longer than 255 bytes");

    struct mb mb = multiboot_header(kernel, klen);
    uint64_t kernel_lba = PART1_LBA;
    uint64_t initrd_lba = kernel_lba + (sectors(mb.size) + 7) / 8 * 8;
    /* room for three more kernels and initramfs images of this size */
    uint64_t set = initrd_lba + (sectors(initrd_len) + 7) / 8 * 8 - kernel_lba;
    uint64_t part1_end = kernel_lba + (4 * set > BOOT_PART_MIN ? 4 * set : BOOT_PART_MIN);
    part1_end = (part1_end + 2047) / 2048 * 2048;
    uint64_t part1_len = part1_end - PART1_LBA;

    size_t hdr_end = DITTO_HDR_ENTRIES + DITTO_ENTRY_SIZE * DITTO_MAX_ENTRIES;
    if (loader_len < hdr_end) {
        loader = xrealloc(loader, hdr_end);
        loader_len = hdr_end;
    }
    /* the menu: this one kernel, serial number 1 */
    memset(loader + DITTO_HDR_TIMEOUT, 0, hdr_end - DITTO_HDR_TIMEOUT);
    put32(loader + DITTO_HDR_TIMEOUT, timeout);
    put32(loader + DITTO_HDR_COUNT, 1);
    put32(loader + DITTO_HDR_DEFAULT, 0);
    uint8_t *e = loader + DITTO_HDR_ENTRIES;
    put64(e + DITTO_E_KERNEL_LBA, kernel_lba), put32(e + DITTO_E_KERNEL_BYTES, mb.size);
    put32(e + DITTO_E_LOAD_ADDR, mb.load_addr), put32(e + DITTO_E_BSS_END, mb.bss_end);
    put32(e + DITTO_E_ENTRY, mb.entry);
    put64(e + DITTO_E_INITRD_LBA, initrd_len ? initrd_lba : 0), put32(e + DITTO_E_INITRD_BYTES, initrd_len);
    put32(e + DITTO_E_KERNEL_CRC, crc32_of(kernel + mb.start, mb.size));
    put32(e + DITTO_E_INITRD_CRC, initrd_len ? crc32_of(initrd, initrd_len) : 0);
    put32(e + DITTO_E_SERIAL, 1);
    memcpy(e + DITTO_E_NAME, label, strlen(label));
    memcpy(e + DITTO_E_CMDLINE, cmdline, cmdlen);

    uint8_t table[64] = {0};
    part_entry(table, 1, 0xDA, PART1_LBA, part1_len);
    uint64_t total = part1_end, esp_lba = 0, data_lba = 0;
    uint8_t *esp = NULL;
    size_t esp_size = 0;
    if (efi_path && *efi_path) {
        esp_lba = total;
        char *cfg = xasprintf("# Ditto's UEFI boot loader reads this (boot/efi.c)\ncmdline=%s\ntimeout=%ld\n", cmdline,
                              timeout);
        uint8_t *efi = read_file(efi_path, &efi_len);
        struct fat32_file files[] = {
            {"EFI/BOOT/BOOTX64.EFI", efi, efi_len},
            {"DITTO/DITTO.BIN", kernel, klen},
            {"DITTO/INITRD.CPI", initrd, initrd_len},
            {"DITTO/DITTO.CFG", (const uint8_t *)cfg, strlen(cfg)},
        };
        uint64_t need = efi_len + klen + initrd_len + strlen(cfg);
        uint64_t esp_mib = (need * 5 / 4 >> 20) + 2;
        if (esp_mib < 34) esp_mib = 34;
        esp_size = esp_mib << 20;
        esp = make_fat32(esp_size, files, 4, "DITTO EFI", esp_lba, 0x44545430);
        part_entry(table + 32, 0, 0xEF, esp_lba, esp_size / SECTOR);
        total = esp_lba + esp_size / SECTOR;
    }
    if (data_size) {
        data_lba = total;
        uint64_t data_len = (sectors(data_size) + 2047) / 2048 * 2048;
        part_entry(table + 16, 0, 0x83, data_lba, data_len);
        total = data_lba + data_len;
    }

    uint64_t head = data_size ? data_lba : total;
    uint8_t *img = xcalloc(head * SECTOR, 1);
    memcpy(img, mbr, mbr_len);
    put32(img + 440, 0x44545430);       /* disk signature "0TTD" */
    memcpy(img + 446, table, 64);
    img[510] = 0x55, img[511] = 0xAA;
    memcpy(img + DITTO_LOADER_A * SECTOR, loader, loader_len);
    memcpy(img + DITTO_LOADER_B * SECTOR, loader, loader_len);
    memcpy(img + kernel_lba * SECTOR, kernel + mb.start, mb.size);
    if (initrd_len) memcpy(img + initrd_lba * SECTOR, initrd, initrd_len);
    if (esp) memcpy(img + esp_lba * SECTOR, esp, esp_size);

    int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) die_errno("%s", out_path);
    /* the boot partition is mostly room for updates: holes */
    for (uint64_t off = 0, step = 1 << 20; off < head * SECTOR; off += step) {
        uint64_t n = head * SECTOR - off < step ? head * SECTOR - off : step;
        bool zero = true;
        for (uint64_t i = 0; i < n && zero; i++) zero = !img[off + i];
        if (zero) {
            if (lseek(fd, (off_t)n, SEEK_CUR) < 0) die_errno("%s", out_path);
        } else {
            write_all(fd, img + off, n, out_path);
        }
    }
    if (data_size) {
        /* A big file system (the Linux programs' one is gigabytes, mostly
           empty): a mebibyte at a time, and runs of zeros left as holes. */
        int in = open(data_path, O_RDONLY);
        if (in < 0) die_errno("%s", data_path);
        static uint8_t chunk[1 << 20], zero[1 << 20];
        for (;;) {
            size_t got = 0;
            while (got < sizeof chunk) {
                ssize_t n = read(in, chunk + got, sizeof chunk - got);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    die_errno("%s", data_path);
                }
                if (n == 0) break;
                got += n;
            }
            if (!got) break;
            if (!memcmp(chunk, zero, got)) {
                if (lseek(fd, got, SEEK_CUR) < 0) die_errno("%s", out_path);
            } else {
                write_all(fd, chunk, got, out_path);
            }
            if (got < sizeof chunk) break;
        }
        close(in);
    }
    if (ftruncate(fd, total * SECTOR) || close(fd)) die_errno("%s", out_path);

    printf("mkdisk: %s: %llu MiB, kernel %zu KiB at 0x%x, initramfs %zu KiB", out_path,
           (unsigned long long)(total * SECTOR / (1024 * 1024)), mb.size / 1024, mb.load_addr, initrd_len / 1024);
    if (esp) printf(", EFI partition %zu MiB", esp_size >> 20);
    if (data_size) printf(", data %llu KiB", (unsigned long long)(data_size / 1024));
    printf("\n");
    return 0;
}
