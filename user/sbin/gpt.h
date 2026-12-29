/*
 * gpt.h: the GUID partition table, as `ditto install` reads and writes it
 * and as its test (tools/installtest.c) checks it on the host.  Static
 * functions only, on a file descriptor, so both sides include it.
 *
 *   LBA 0                  the protective MBR (one entry, type 0xEE)
 *   LBA 1                  the primary header ("EFI PART")
 *   header's entries LBA   the entry array (usually LBA 2, 128 entries of
 *                          128 bytes: 32 sectors)
 *   ...                    partitions, between first and last usable LBA
 *   last LBA - 32 .. -1    the backup entry array
 *   last LBA               the backup header
 *
 * Both headers carry a CRC-32 of themselves (that field taken as 0) and
 * of the entry array.  Entries are kept as the raw bytes read from the
 * disk, so a write changes only the entries it means to: every other
 * entry, its name and attributes included, goes back byte for byte.
 *
 * Sectors are 512 bytes; a disk with 4096-byte logical blocks keeps its
 * GPT at byte 4096, and is refused here (gpt_read says so).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_GPT_H
#define DITTO_GPT_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GPT_SECTOR 512
#define GPT_ALIGN 2048                  /* sectors: 1 MiB, as every partitioner aligns */
#define GPT_MAX_ENTRIES 128
#define GPT_MAX_ENTRY_SIZE 512

/* each side uses some of these */
#define GPT_FN static __attribute__((unused))

GPT_FN uint32_t gpt_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
GPT_FN uint64_t gpt_le64(const uint8_t *p) { return gpt_le32(p) | (uint64_t)gpt_le32(p + 4) << 32; }
GPT_FN void gpt_put32(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }
GPT_FN void gpt_put64(uint8_t *p, uint64_t v) { gpt_put32(p, (uint32_t)v), gpt_put32(p + 4, (uint32_t)(v >> 32)); }

GPT_FN uint32_t gpt_crc32(const uint8_t *p, size_t n)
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

/* ---- GUIDs: the text form is mixed-endian (the first three groups are
 * little-endian on the disk) ---- */

GPT_FN int gpt_hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

GPT_FN bool gpt_guid_parse(const char *s, uint8_t out[16])
{
    /* the bytes of the text in order, then the first three groups swapped */
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    uint8_t b[16];
    int n = 0;
    for (int i = 0; s[i] && n < 16; i++) {
        if (s[i] == '-') {
            if (i != 8 && i != 13 && i != 18 && i != 23) return false;
            continue;
        }
        int h = gpt_hexval(s[i]), l = gpt_hexval(s[i + 1]);
        if (h < 0 || l < 0) return false;
        b[n++] = (uint8_t)(h << 4 | l);
        i++;
    }
    if (n != 16 || strlen(s) != 36) return false;
    for (int i = 0; i < 16; i++) out[order[i]] = b[i];
    return true;
}

GPT_FN void gpt_guid_format(const uint8_t g[16], char out[37])
{
    snprintf(out, 37, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", g[3], g[2], g[1], g[0],
             g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

GPT_FN bool gpt_guid_zero(const uint8_t g[16])
{
    for (int i = 0; i < 16; i++)
        if (g[i]) return false;
    return true;
}

/* A random (version 4) GUID; false when there is no randomness to be had. */
GPT_FN bool gpt_guid_random(uint8_t g[16])
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = read(fd, g, 16) == 16;
    close(fd);
    g[7] = (uint8_t)((g[7] & 0x0F) | 0x40);         /* version 4 (byte 7: the third group's high byte) */
    g[8] = (uint8_t)((g[8] & 0x3F) | 0x80);         /* variant 1 */
    return ok && !gpt_guid_zero(g);
}

/* ---- partition types ---- */

enum gpt_kind {
    GK_OTHER,
    GK_ESP,             /* the EFI system partition: never offered */
    GK_WINDOWS,         /* Microsoft reserved, recovery, LDM */
    GK_MSDATA,          /* Microsoft basic data: Windows when NTFS, or a shared FAT/exFAT drive */
    GK_LINUX,           /* every Linux type: never offered */
    GK_DITTO_BOOT,
    GK_DITTO_ROOT,
    GK_BIOS_BOOT,       /* GRUB's core image on a GPT disk booted by a BIOS: Linux's too */
};

/* Ditto's own types.  The root holds DittoFS; the boot partition holds the
 * boot menu and the kernels as raw bytes (boot/bootfmt.h). */
#define GPT_TYPE_DITTO_BOOT "D1770B00-7DA0-4C0F-9E5A-0B0071D0DA01"
#define GPT_TYPE_DITTO_ROOT "D1770B00-7DA0-4C0F-9E5A-0B0071D0DA02"
#define GPT_TYPE_ESP        "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
#define GPT_TYPE_MSDATA     "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"
#define GPT_TYPE_LINUX      "0FC63DAF-8483-4772-8E79-3D69D8477DE4"

struct gpt_type_name {
    const char *guid, *name;
    enum gpt_kind kind;
};

static const struct gpt_type_name gpt_types[] = {
    { GPT_TYPE_ESP, "EFI 시스템", GK_ESP },
    { "E3C9E316-0B5C-4DB8-817D-F92DF00215AE", "마이크로소프트 예약", GK_WINDOWS },
    { GPT_TYPE_MSDATA, "마이크로소프트 기본 데이터", GK_MSDATA },
    { "DE94BBA4-06D1-4D40-A16A-BFD50179D6AC", "윈도우 복구 환경", GK_WINDOWS },
    { "5808C8AA-7E8F-42E0-85D2-E1E90434CFB3", "윈도우 LDM 메타데이터", GK_WINDOWS },
    { "AF9B60A0-1431-4F62-BC68-3311714A69AD", "윈도우 LDM 데이터", GK_WINDOWS },
    { "E75CAF8F-F680-4CEE-AFA3-B001E56EFC2D", "윈도우 저장소 공간", GK_WINDOWS },
    { GPT_TYPE_LINUX, "리눅스 파일 시스템", GK_LINUX },
    { "4F68BCE3-E8CD-4DB1-96E7-FBCAF984B709", "리눅스 루트 (x86-64)", GK_LINUX },
    { "44479540-F297-41B2-9AF7-D131D5F0458A", "리눅스 루트 (x86)", GK_LINUX },
    { "933AC7E1-2EB4-4F13-B844-0E14E2AEF915", "리눅스 /home", GK_LINUX },
    { "3B8F8425-20E0-4F3B-907F-1A25A76F98E8", "리눅스 /srv", GK_LINUX },
    { "4D21B016-B534-45C2-A9FB-5C16E091FD2D", "리눅스 /var", GK_LINUX },
    { "7EC6F557-3BC5-4ACA-B293-16EF5DF639D1", "리눅스 /var/tmp", GK_LINUX },
    { "8484680C-9521-48C6-9C11-B0720656F69E", "리눅스 /usr (x86-64)", GK_LINUX },
    { "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F", "리눅스 스왑", GK_LINUX },
    { "CA7D7CCB-63ED-4C53-861C-1742536059CC", "리눅스 LUKS", GK_LINUX },
    { "E6D6D379-F507-44C2-A23C-238F2A3DF928", "리눅스 LVM", GK_LINUX },
    { "A19D880F-05FC-4D3B-A006-743F0F84911E", "리눅스 RAID", GK_LINUX },
    { "BC13C2FF-59E6-4262-A352-B275FD6F7172", "리눅스 확장 부트 (XBOOTLDR)", GK_LINUX },
    { "8DA63339-0007-60C0-C436-083AC8230908", "리눅스 예약", GK_LINUX },
    { "21686148-6449-6E6F-744E-656564454649", "BIOS 부트 (GRUB)", GK_BIOS_BOOT },
    { GPT_TYPE_DITTO_BOOT, "Ditto 부트", GK_DITTO_BOOT },
    { GPT_TYPE_DITTO_ROOT, "Ditto 루트", GK_DITTO_ROOT },
};

static const struct gpt_type_name *gpt_type_of(const uint8_t type[16])
{
    for (size_t i = 0; i < sizeof gpt_types / sizeof gpt_types[0]; i++) {
        uint8_t g[16];
        if (gpt_guid_parse(gpt_types[i].guid, g) && !memcmp(g, type, 16)) return &gpt_types[i];
    }
    return NULL;
}

/* ---- what a partition holds, from its first bytes ---- */

enum gpt_fs {
    FS_NONE, FS_EXT, FS_BTRFS, FS_XFS, FS_NTFS, FS_NTFS_LOCKED, FS_FAT, FS_EXFAT, FS_SWAP, FS_LUKS, FS_DITTOFS,
    FS_LVM, FS_ZFS, FS_F2FS, FS_DITTO_BOOT,
};

struct gpt_fsinfo {
    enum gpt_fs fs;
    const char *name;
    char label[64];
    bool linuxish;      /* a Linux file system, swap, LUKS or LVM: never offered */
};

#define GPT_PROBE_BYTES (68 * 1024)     /* btrfs keeps its superblock at 64 KiB */

GPT_FN void gpt_copy_label(char *out, size_t size, const uint8_t *p, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && p[i] && k + 1 < size; i++) out[k++] = (char)(p[i] < 0x20 ? '?' : p[i]);
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
}

GPT_FN void gpt_probe_buf(const uint8_t *b, size_t n, struct gpt_fsinfo *fi)
{
    memset(fi, 0, sizeof *fi);
    fi->name = "";
    if (n >= 2048 && b[1080] == 0x53 && b[1081] == 0xEF) {
        uint32_t incompat = gpt_le32(b + 1024 + 96), compat = gpt_le32(b + 1024 + 92);
        fi->fs = FS_EXT;
        fi->name = incompat & 0x40 ? "ext4" : compat & 4 ? "ext3" : "ext2";
        gpt_copy_label(fi->label, sizeof fi->label, b + 1024 + 120, 16);
        fi->linuxish = true;
    } else if (n >= 0x10000 + 0x200 && !memcmp(b + 0x10040, "_BHRfS_M", 8)) {
        fi->fs = FS_BTRFS, fi->name = "btrfs", fi->linuxish = true;
        gpt_copy_label(fi->label, sizeof fi->label, b + 0x10000 + 0x12B, 63);
    } else if (n >= 512 && !memcmp(b, "XFSB", 4)) {
        fi->fs = FS_XFS, fi->name = "xfs", fi->linuxish = true;
        gpt_copy_label(fi->label, sizeof fi->label, b + 108, 12);
    } else if (n >= 512 && !memcmp(b, "LUKS\xBA\xBE", 6)) {
        fi->fs = FS_LUKS, fi->name = "LUKS", fi->linuxish = true;
        if (b[7] == 2) gpt_copy_label(fi->label, sizeof fi->label, b + 24, 48);
    } else if (n >= 4096 && (!memcmp(b + 4086, "SWAPSPACE2", 10) || !memcmp(b + 4086, "SWAP-SPACE", 10))) {
        fi->fs = FS_SWAP, fi->name = "swap", fi->linuxish = true;
        gpt_copy_label(fi->label, sizeof fi->label, b + 1024 + 28, 16);
    } else if (n >= 1024 && !memcmp(b + 512 + 24, "LVM2 001", 8)) {
        fi->fs = FS_LVM, fi->name = "LVM", fi->linuxish = true;
    } else if (n >= 1024 + 8 && gpt_le32(b + 1024) == 0xF2F52010) {
        fi->fs = FS_F2FS, fi->name = "f2fs", fi->linuxish = true;
    } else if (n >= 512 && !memcmp(b, "DITTOFS1", 8)) {
        fi->fs = FS_DITTOFS, fi->name = "DittoFS";
    } else if (n >= 512 && !memcmp(b + 432, "DTMB", 4) && b[510] == 0x55 && b[511] == 0xAA) {
        fi->fs = FS_DITTO_BOOT, fi->name = "Ditto 부트 메뉴";
    } else if (n >= 512 && !memcmp(b + 3, "NTFS    ", 8)) {
        fi->fs = FS_NTFS, fi->name = "NTFS";
    } else if (n >= 512 && !memcmp(b + 3, "-FVE-FS-", 8)) {
        fi->fs = FS_NTFS_LOCKED, fi->name = "암호화된 NTFS";
    } else if (n >= 512 && !memcmp(b + 3, "EXFAT   ", 8)) {
        fi->fs = FS_EXFAT, fi->name = "exFAT";
    } else if (n >= 512 && b[510] == 0x55 && b[511] == 0xAA && !memcmp(b + 82, "FAT32   ", 8)) {
        fi->fs = FS_FAT, fi->name = "FAT32";
        gpt_copy_label(fi->label, sizeof fi->label, b + 71, 11);
    } else if (n >= 512 && b[510] == 0x55 && b[511] == 0xAA && !memcmp(b + 54, "FAT1", 4)) {
        fi->fs = FS_FAT, fi->name = !memcmp(b + 54, "FAT12", 5) ? "FAT12" : "FAT16";
        gpt_copy_label(fi->label, sizeof fi->label, b + 43, 11);
    }
    if (!strcmp(fi->label, "NO NAME")) fi->label[0] = 0;
}

/* Probe the partition at sector lba of fd. */
GPT_FN void gpt_probe(int fd, uint64_t lba, uint64_t len, struct gpt_fsinfo *fi)
{
    static uint8_t b[GPT_PROBE_BYTES];
    size_t want = len * GPT_SECTOR < sizeof b ? (size_t)(len * GPT_SECTOR) : sizeof b;
    ssize_t got = pread(fd, b, want, (off_t)(lba * GPT_SECTOR));
    gpt_probe_buf(b, got > 0 ? (size_t)got : 0, fi);
}

/* ---- the table ---- */

struct gpt_part {
    int no;                         /* the entry's place, from 1: nvme0n1p<no> */
    uint8_t type[16], uuid[16];
    uint64_t first, last;           /* sectors, inclusive */
    uint64_t attrs;
    char name[110];                 /* UTF-8 of the entry's UTF-16LE name */
};

struct gpt {
    uint64_t sectors;               /* the disk's size */
    uint8_t disk_guid[16];
    uint64_t first_usable, last_usable;
    uint64_t entries_lba, backup_lba, backup_entries_lba;
    uint32_t count, esize;
    uint8_t *raw;                   /* count * esize bytes: the entries as on the disk */
    uint8_t mbr[GPT_SECTOR];        /* sector 0 as read */
    bool primary_ok, backup_ok;
    int n;
    struct gpt_part part[GPT_MAX_ENTRIES];  /* the used entries, in their order */
};

GPT_FN uint64_t gpt_entry_sectors(const struct gpt *g)
{
    return ((uint64_t)g->count * g->esize + GPT_SECTOR - 1) / GPT_SECTOR;
}

GPT_FN void gpt_utf16_to_utf8(const uint8_t *p, int chars, char *out, size_t size)
{
    size_t k = 0;
    for (int i = 0; i < chars; i++) {
        uint32_t c = p[2 * i] | p[2 * i + 1] << 8;
        if (!c) break;
        if (c >= 0xD800 && c < 0xE000) c = '?';     /* no surrogate pairs in partition names, in practice */
        char t[4];
        int m;
        if (c < 0x80) t[0] = (char)c, m = 1;
        else if (c < 0x800) t[0] = (char)(0xC0 | c >> 6), t[1] = (char)(0x80 | (c & 0x3F)), m = 2;
        else t[0] = (char)(0xE0 | c >> 12), t[1] = (char)(0x80 | (c >> 6 & 0x3F)), t[2] = (char)(0x80 | (c & 0x3F)), m = 3;
        if (k + (size_t)m + 1 > size) break;
        memcpy(out + k, t, (size_t)m);
        k += (size_t)m;
    }
    out[k] = 0;
}

/* ASCII only, for the names Ditto gives its own partitions. */
GPT_FN void gpt_set_name(uint8_t *entry, const char *name)
{
    memset(entry + 56, 0, 72);
    for (int i = 0; i < 36 && name[i]; i++) entry[56 + 2 * i] = (uint8_t)name[i];
}

GPT_FN bool gpt_pread(int fd, void *buf, size_t n, uint64_t lba)
{
    ssize_t r = pread(fd, buf, n, (off_t)(lba * GPT_SECTOR));
    return r == (ssize_t)n;
}

/* One header (at lba) and its entries: false, with why, when it is not a
 * good one.  On success the fields go into g. */
GPT_FN bool gpt_read_one(int fd, uint64_t lba, struct gpt *g, uint8_t **raw, char *why, size_t wlen)
{
    uint8_t h[GPT_SECTOR];
    if (!gpt_pread(fd, h, sizeof h, lba)) return snprintf(why, wlen, "섹터 %llu를 읽지 못함", (unsigned long long)lba), false;
    if (memcmp(h, "EFI PART", 8)) return snprintf(why, wlen, "섹터 %llu에 GPT 머리가 없음", (unsigned long long)lba), false;
    uint32_t hsize = gpt_le32(h + 12);
    if (hsize < 92 || hsize > GPT_SECTOR) return snprintf(why, wlen, "머리 크기가 이상함 (%u)", hsize), false;
    uint32_t want = gpt_le32(h + 16);
    gpt_put32(h + 16, 0);
    if (gpt_crc32(h, hsize) != want) return snprintf(why, wlen, "섹터 %llu의 머리 CRC가 틀림", (unsigned long long)lba), false;
    if (gpt_le64(h + 24) != lba) return snprintf(why, wlen, "머리가 자기 자리를 다르게 적음"), false;
    uint32_t count = gpt_le32(h + 80), esize = gpt_le32(h + 84);
    if (esize < 128 || esize > GPT_MAX_ENTRY_SIZE || esize % 8 || count == 0 || count > 1024 ||
        (uint64_t)count * esize > 256 * 1024)
        return snprintf(why, wlen, "항목 표의 모양이 이상함 (%u x %u)", count, esize), false;
    size_t bytes = (size_t)count * esize, sectors = (bytes + GPT_SECTOR - 1) / GPT_SECTOR;
    uint8_t *r = calloc(1, sectors * GPT_SECTOR);
    if (!r) return snprintf(why, wlen, "메모리 부족"), false;
    uint64_t elba = gpt_le64(h + 72);
    if (!gpt_pread(fd, r, sectors * GPT_SECTOR, elba)) {
        free(r);
        return snprintf(why, wlen, "항목 표(섹터 %llu)를 읽지 못함", (unsigned long long)elba), false;
    }
    if (gpt_crc32(r, bytes) != gpt_le32(h + 88)) {
        free(r);
        return snprintf(why, wlen, "섹터 %llu의 항목 표 CRC가 틀림", (unsigned long long)elba), false;
    }
    memcpy(g->disk_guid, h + 56, 16);
    g->first_usable = gpt_le64(h + 40);
    g->last_usable = gpt_le64(h + 48);
    g->count = count;
    g->esize = esize;
    if (lba == 1) {
        g->entries_lba = elba;
        g->backup_lba = gpt_le64(h + 32);
    } else {
        g->backup_entries_lba = elba;
    }
    *raw = r;
    return true;
}

GPT_FN void gpt_parse_entries(struct gpt *g)
{
    g->n = 0;
    for (uint32_t i = 0; i < g->count && g->n < GPT_MAX_ENTRIES; i++) {
        const uint8_t *e = g->raw + (size_t)i * g->esize;
        if (gpt_guid_zero(e)) continue;
        struct gpt_part *p = &g->part[g->n++];
        p->no = (int)i + 1;
        memcpy(p->type, e, 16);
        memcpy(p->uuid, e + 16, 16);
        p->first = gpt_le64(e + 32);
        p->last = gpt_le64(e + 40);
        p->attrs = gpt_le64(e + 48);
        gpt_utf16_to_utf8(e + 56, (int)(g->esize - 56) / 2 > 36 ? 36 : (int)(g->esize - 56) / 2, p->name, sizeof p->name);
    }
}

/* Read the GPT of a disk of `sectors` sectors.  Returns 0 when there is
 * one that can be written back safely (both copies good and agreeing),
 * 1 when the disk has no GPT at all (an MBR or nothing), -1 when it has
 * one with a problem; why says what. */
GPT_FN int gpt_read(int fd, uint64_t sectors, struct gpt *g, char *why, size_t wlen)
{
    memset(g, 0, sizeof *g);
    g->sectors = sectors;
    why[0] = 0;
    if (sectors < 2048 * 4) return snprintf(why, wlen, "디스크가 너무 작음"), -1;
    if (!gpt_pread(fd, g->mbr, GPT_SECTOR, 0)) return snprintf(why, wlen, "0번 섹터를 읽지 못함"), -1;
    bool protective = false, any = false;
    for (int i = 0; i < 4; i++) {
        uint8_t t = g->mbr[446 + 16 * i + 4];
        if (t == 0xEE) protective = true;
        if (t) any = true;
    }
    if (g->mbr[510] != 0x55 || g->mbr[511] != 0xAA) any = protective = false;
    char w1[160] = "", w2[160] = "";
    uint8_t *r1 = NULL, *r2 = NULL;
    struct gpt b = *g;
    g->primary_ok = gpt_read_one(fd, 1, g, &r1, w1, sizeof w1);
    uint64_t alt = g->primary_ok ? g->backup_lba : sectors - 1;
    g->backup_ok = gpt_read_one(fd, alt, &b, &r2, w2, sizeof w2);
    if (!g->primary_ok && !g->backup_ok) {
        free(r1), free(r2);
        uint8_t h[GPT_SECTOR];
        bool sig = gpt_pread(fd, h, sizeof h, 1) && !memcmp(h, "EFI PART", 8);
        if (!protective && !sig) return any ? snprintf(why, wlen, "MBR 디스크 (GPT 아님)") : snprintf(why, wlen, "파티션 표 없음"), 1;
        return snprintf(why, wlen, "GPT가 망가짐: %s; 예비: %s", w1, w2), -1;
    }
    if (!protective) {
        free(r1), free(r2);
        return snprintf(why, wlen, "GPT가 있지만 0번 섹터가 보호 MBR이 아님 (혼합 MBR?)"), -1;
    }
    if (!g->primary_ok || !g->backup_ok) {
        free(r1), free(r2);
        return snprintf(why, wlen, "GPT의 %s 사본이 망가짐 (%s). 리눅스에서 gdisk로 고친 뒤 다시 하세요",
                        g->primary_ok ? "예비" : "주", g->primary_ok ? w2 : w1), -1;
    }
    if (g->backup_lba != sectors - 1) {
        free(r1), free(r2);
        return snprintf(why, wlen, "예비 GPT가 디스크 끝에 있지 않음 (디스크 크기가 바뀜?)"), -1;
    }
    g->backup_entries_lba = b.backup_entries_lba;
    if (b.count != g->count || b.esize != g->esize || memcmp(r1, r2, (size_t)g->count * g->esize) ||
        b.first_usable != g->first_usable || b.last_usable != g->last_usable ||
        memcmp(b.disk_guid, g->disk_guid, 16)) {
        free(r1), free(r2);
        return snprintf(why, wlen, "주 GPT와 예비 GPT가 서로 다름"), -1;
    }
    free(r2);
    g->raw = r1;
    if (g->last_usable >= sectors || g->first_usable > g->last_usable ||
        g->entries_lba + gpt_entry_sectors(g) > g->first_usable ||
        g->backup_entries_lba + gpt_entry_sectors(g) > g->backup_lba || g->backup_entries_lba <= g->last_usable)
        return snprintf(why, wlen, "GPT의 영역 경계가 이상함"), -1;
    gpt_parse_entries(g);
    for (int i = 0; i < g->n; i++) {
        const struct gpt_part *p = &g->part[i];
        if (p->first < g->first_usable || p->last > g->last_usable || p->last < p->first)
            return snprintf(why, wlen, "%d번 파티션이 쓸 수 있는 영역 밖에 있음", p->no), -1;
        for (int k = 0; k < i; k++)
            if (p->first <= g->part[k].last && g->part[k].first <= p->last)
                return snprintf(why, wlen, "%d번과 %d번 파티션이 겹침", g->part[k].no, p->no), -1;
    }
    return 0;
}

/* A fresh, empty table for the whole disk (mode c): 128 entries. */
GPT_FN bool gpt_fresh(struct gpt *g, uint64_t sectors)
{
    free(g->raw);
    memset(g, 0, sizeof *g);
    g->sectors = sectors;
    g->count = 128;
    g->esize = 128;
    g->raw = calloc(1, (size_t)g->count * g->esize);
    if (!g->raw || !gpt_guid_random(g->disk_guid)) return false;
    g->entries_lba = 2;
    g->first_usable = 2 + gpt_entry_sectors(g);
    g->backup_lba = sectors - 1;
    g->backup_entries_lba = sectors - 1 - gpt_entry_sectors(g);
    g->last_usable = g->backup_entries_lba - 1;
    g->primary_ok = g->backup_ok = true;
    return true;
}

/* Remove entry no (its bytes become zero). */
GPT_FN void gpt_remove(struct gpt *g, int no)
{
    memset(g->raw + (size_t)(no - 1) * g->esize, 0, g->esize);
    gpt_parse_entries(g);
}

/* The lowest free entry place, at most max (Ditto names partitions 1..15). */
GPT_FN int gpt_free_slot(const struct gpt *g, int max)
{
    for (int no = 1; no <= max && (uint32_t)no <= g->count; no++)
        if (gpt_guid_zero(g->raw + (size_t)(no - 1) * g->esize)) return no;
    return 0;
}

GPT_FN bool gpt_add(struct gpt *g, int no, const char *type, uint64_t first, uint64_t last, const char *name,
                    uint8_t uuid_out[16])
{
    uint8_t *e = g->raw + (size_t)(no - 1) * g->esize;
    memset(e, 0, g->esize);
    if (!gpt_guid_parse(type, e) || !gpt_guid_random(e + 16)) return false;
    gpt_put64(e + 32, first);
    gpt_put64(e + 40, last);
    gpt_set_name(e, name);
    if (uuid_out) memcpy(uuid_out, e + 16, 16);
    gpt_parse_entries(g);
    return true;
}

/* Free ranges [first, last] in usable space, each trimmed to 1 MiB
 * boundaries; at most max of them, at least min sectors each. */
struct gpt_range { uint64_t first, last; };

GPT_FN int gpt_free_ranges(const struct gpt *g, struct gpt_range *out, int max, uint64_t min)
{
    int k = 0;
    uint64_t at = g->first_usable;
    for (;;) {
        /* the partition starting nearest at or after `at` */
        uint64_t next = g->last_usable + 1, after = 0;
        for (int i = 0; i < g->n; i++) {
            const struct gpt_part *p = &g->part[i];
            if (p->last < at) continue;
            if (p->first <= at) {           /* at is inside it */
                next = at, after = p->last + 1;
                break;
            }
            if (p->first < next) next = p->first, after = p->last + 1;
        }
        if (next > at) {
            uint64_t a = (at + GPT_ALIGN - 1) / GPT_ALIGN * GPT_ALIGN, b = next / GPT_ALIGN * GPT_ALIGN;
            if (b > a && b - a >= min && k < max) out[k++] = (struct gpt_range){ a, b - 1 };
        }
        if (next > g->last_usable) break;
        at = after;
    }
    return k;
}

/* A protective MBR for a disk of `sectors` (mode c; otherwise sector 0 is
 * left as it is). */
GPT_FN void gpt_protective_mbr(uint8_t mbr[GPT_SECTOR], uint64_t sectors)
{
    memset(mbr, 0, GPT_SECTOR);
    uint8_t *e = mbr + 446;
    e[1] = 0x00, e[2] = 0x02, e[3] = 0x00;          /* CHS 0/0/2 */
    e[4] = 0xEE;
    e[5] = 0xFF, e[6] = 0xFF, e[7] = 0xFF;
    gpt_put32(e + 8, 1);
    gpt_put32(e + 12, sectors - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(sectors - 1));
    mbr[510] = 0x55, mbr[511] = 0xAA;
}

GPT_FN void gpt_header(const struct gpt *g, bool primary, uint8_t h[GPT_SECTOR], uint32_t entries_crc)
{
    memset(h, 0, GPT_SECTOR);
    memcpy(h, "EFI PART", 8);
    gpt_put32(h + 8, 0x00010000);
    gpt_put32(h + 12, 92);
    gpt_put64(h + 24, primary ? 1 : g->backup_lba);
    gpt_put64(h + 32, primary ? g->backup_lba : 1);
    gpt_put64(h + 40, g->first_usable);
    gpt_put64(h + 48, g->last_usable);
    memcpy(h + 56, g->disk_guid, 16);
    gpt_put64(h + 72, primary ? g->entries_lba : g->backup_entries_lba);
    gpt_put32(h + 80, g->count);
    gpt_put32(h + 84, g->esize);
    gpt_put32(h + 88, entries_crc);
    gpt_put32(h + 16, gpt_crc32(h, 92));
}

GPT_FN bool gpt_pwrite(int fd, const void *buf, size_t n, uint64_t lba)
{
    const uint8_t *p = buf;
    off_t off = (off_t)(lba * GPT_SECTOR);
    while (n) {
        ssize_t w = pwrite(fd, p, n, off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w, n -= (size_t)w, off += w;
    }
    return true;
}

/* Write both copies: the backup first, so that a write cut short leaves
 * the primary (what everyone reads first) as it was; then sync.  mbr, when
 * not NULL, goes to sector 0 last. */
GPT_FN bool gpt_write(int fd, const struct gpt *g, const uint8_t *mbr)
{
    size_t bytes = (size_t)g->count * g->esize, sectors = (size_t)gpt_entry_sectors(g);
    uint8_t *arr = calloc(1, sectors * GPT_SECTOR);
    if (!arr) return false;
    memcpy(arr, g->raw, bytes);
    uint32_t crc = gpt_crc32(arr, bytes);
    uint8_t h[GPT_SECTOR];
    bool ok = gpt_pwrite(fd, arr, sectors * GPT_SECTOR, g->backup_entries_lba);
    gpt_header(g, false, h, crc);
    ok = ok && gpt_pwrite(fd, h, sizeof h, g->backup_lba) && fsync(fd) == 0;
    ok = ok && gpt_pwrite(fd, arr, sectors * GPT_SECTOR, g->entries_lba);
    gpt_header(g, true, h, crc);
    ok = ok && gpt_pwrite(fd, h, sizeof h, 1);
    if (mbr) ok = ok && gpt_pwrite(fd, mbr, GPT_SECTOR, 0);
    ok = ok && fsync(fd) == 0;
    free(arr);
    return ok;
}

#endif
