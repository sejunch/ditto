/*
 * ditto: Ditto's own system commands.
 *
 *   ditto update [--disk DEV] [SOURCE]   put a new Ditto (kernel and
 *                                        initramfs) on the disk Ditto boots
 *   ditto update --list [--disk DEV]     the boot loader's menu
 *   ditto update --check SOURCE          read and verify SOURCE only
 *
 * SOURCE is one of
 *
 *   - an update file, ditto-update.img (tools/mkupdate.c, made by
 *     make update-image and tools/mkdist.sh): the kernel, the initramfs
 *     and the boot loaders, each with its SHA-256, behind a header that
 *     boot/bootfmt.h describes.  A file, or a disk that is one (QEMU's
 *     -drive file=ditto-update.img, as tools/dist/run.sh attaches it);
 *   - a folder with ditto.bin and ditto-initramfs.cpio, and the boot
 *     loaders (mbr.bin, loader.bin, BOOTX64.EFI) beside them or in boot/,
 *     as a build output (build/) has them.  A SHA256SUMS file there, as
 *     sha256sum writes it, is checked too.
 *
 * Without SOURCE, a new Ditto is looked for: an update file attached as a
 * disk, a signed bundle on a USB stick or at an update server (bundle.h).
 *
 * The disk is the one the root is on (/run/ditto/root), laid out as
 * boot/bootfmt.h says: two copies of the BIOS loader in the gap before
 * partition 1, each with a menu of up to four kernels, and sector 0
 * naming the copy in use.  An update
 *
 *   1. reads SOURCE and checks every SHA-256,
 *   2. writes the kernel and the initramfs to free room in the boot
 *      partitions (type 0xDA: partition 1, and a partition 4 made in free
 *      room at the end of the disk when partition 1 is full), never over
 *      the bytes of an entry the menu has, and reads them back,
 *   3. puts the new UEFI loader on the EFI partition (written beside the
 *      old one, then renamed over it),
 *   4. writes the copy of the BIOS loader that is not in use, with the new
 *      menu: the new kernel first and default, the one running now (or
 *      the old default) second, as the way back,
 *   5. switches by rewriting sector 0 alone, the one write that matters:
 *      before it the disk boots as before, after it the new kernel.
 *
 * Power lost anywhere leaves a disk that boots; running ditto update again
 * finishes the job.  A disk from before this layout (one loader, one
 * kernel) is moved to it by the same steps, its kernel becoming the way
 * back.
 *
 * A GPT disk that ditto install put Ditto on (install.h) is updated the
 * same way inside Ditto's boot partition, found by its GPT type (and,
 * with more than one, by the bootpart= of \EFI\Ditto\DITTO.CFG): the
 * partition's first sector plays sector 0, the loader copies are its
 * sectors 1..64 and 65..128, the kernels go to free room from 1 MiB in.
 * Every write is checked to fall inside that partition before it is
 * made; the GPT, sector 0 and every other partition are only read.  On
 * the ESP only \EFI\Ditto\ changes: the new loader is written as
 * dittox64.new and read back, the loader in use is copied to
 * dittox64.old.efi (a way back for the firmware's boot-from-file menu),
 * and dittox64.new is renamed over dittox64.efi, so that a dittox64.efi
 * is there at every moment.  No partition is ever added on such a disk:
 * the boot partition (512 MiB) has room for the two kernels the menu
 * keeps and a third.
 *
 * For tests, DITTO_UPDATE_STOP=data, =efi or =loader stops after that
 * step and waits, so that power can be cut there (tools/updatetest.c,
 * tools/installtest.c).
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../boot/bootfmt.h"
#include "gpt.h"
#include "../lib/ko.h"
#include "../tls/crypto.h"

#define TR(ko, en) (lang_is_korean() ? (ko) : (en))
#define SECTOR DITTO_SECTOR
#ifndef BLKGETSIZE64
#define BLKGETSIZE64 0x80081272
#endif

static const char *prog = "ditto update";

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static void status_fail(const char *msg);     /* bundle.h */

static __attribute__((noreturn, format(printf, 1, 2))) void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char msg[2048];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fflush(stdout);
    fprintf(stderr, "%s: %s\n", prog, msg);
    status_fail(msg);
    exit(1);
}

static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }

static uint32_t crc32(const uint8_t *p, size_t n)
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

static void sha256(const uint8_t *p, size_t n, uint8_t out[32])
{
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, p, n);
    sha256_final(&c, out);
}

static void hex(const uint8_t *h, char out[65])
{
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) fail("%s", TR("메모리가 모자랍니다", "out of memory"));
    return p;
}

/* ---- reading and writing whole ranges ---- */

static void pread_all(int fd, void *buf, size_t n, uint64_t off, const char *what)
{
    uint8_t *b = buf;
    while (n) {
        ssize_t r = pread(fd, b, n > (1 << 20) ? 1 << 20 : n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) fail(TR("%s를 읽지 못했습니다: %s", "cannot read %s: %s"), what, r < 0 ? ko_strerror(errno) : "EOF");
        b += r, n -= (size_t)r, off += (uint64_t)r;
    }
}

static void pwrite_all(int fd, const void *buf, size_t n, uint64_t off, const char *what)
{
    const uint8_t *b = buf;
    while (n) {
        ssize_t r = pwrite(fd, b, n > (1 << 20) ? 1 << 20 : n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) fail(TR("%s를 쓰지 못했습니다: %s", "cannot write %s: %s"), what, r < 0 ? ko_strerror(errno) : "?");
        b += r, n -= (size_t)r, off += (uint64_t)r;
    }
}

static uint8_t *read_path(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return NULL;
    }
    uint8_t *b = xmalloc((size_t)st.st_size);
    pread_all(fd, b, (size_t)st.st_size, 0, path);
    close(fd);
    *len = (size_t)st.st_size;
    return b;
}

/* ---- what to install ---- */

enum { IT_KERNEL, IT_INITRD, IT_MBR, IT_LOADER, IT_EFI, IT_COUNT };
static const char *const item_names[IT_COUNT] = { "kernel", "initrd", "mbr", "loader", "efi" };

struct item {
    uint8_t *data;
    size_t size;
    uint8_t sha[32];
};

struct source {
    char where[256];
    char label[DITTO_E_NAME_MAX];
    struct item it[IT_COUNT];
};

/* The kernel's Multiboot header (the a.out kind): which bytes to load,
 * where, and where to jump, as tools/mkdisk.c reads it. */
struct kernel_info {
    size_t start, size;
    uint32_t load_addr, bss_end, entry;
};

static bool multiboot(const uint8_t *k, size_t len, struct kernel_info *ki)
{
    long lim = (long)(len < 8192 ? len : 8192) - 32;
    for (long off = 0; off < lim; off += 4) {
        uint32_t magic = get32(k + off), flags = get32(k + off + 4), check = get32(k + off + 8);
        if (magic != 0x1BADB002u || (uint32_t)(magic + flags + check) != 0) continue;
        if (!(flags & (1u << 16))) return false;
        uint32_t header_addr = get32(k + off + 12), load_addr = get32(k + off + 16), load_end = get32(k + off + 20);
        uint32_t bss_end = get32(k + off + 24), entry = get32(k + off + 28);
        long start = off - ((long)header_addr - (long)load_addr);
        if (start < 0) return false;
        size_t size = load_end ? (size_t)(load_end - load_addr) : len - (size_t)start;
        if ((size_t)start + size > len) return false;
        uint32_t end = load_addr + (uint32_t)size;
        *ki = (struct kernel_info){ (size_t)start, size, load_addr, bss_end > end ? bss_end : end, entry };
        return true;
    }
    return false;
}

/* An update file's header, from a file or a disk. */
static bool read_update_file(int fd, struct source *s, bool quiet)
{
    uint8_t h[SECTOR];
    if (pread(fd, h, SECTOR, 0) != SECTOR || memcmp(h, DITTO_UPD_MAGIC, 8)) return false;
    if (get32(h + DITTO_UPD_CRC) != crc32(h, DITTO_UPD_CRC)) {
        if (!quiet) fail(TR("%s: 업데이트 파일의 머리가 망가졌습니다 (CRC)", "%s: the update file's header is damaged (CRC)"), s->where);
        return false;
    }
    if (get32(h + DITTO_UPD_VERSION) != 1)
        fail(TR("%s: 이 Ditto가 모르는 업데이트 파일 형식입니다 (%u)", "%s: unknown update file version %u"), s->where,
             get32(h + DITTO_UPD_VERSION));
    memcpy(s->label, h + DITTO_UPD_LABEL, DITTO_E_NAME_MAX);
    s->label[DITTO_E_NAME_MAX - 1] = 0;
    uint32_t n = get32(h + DITTO_UPD_COUNT);
    if (n > DITTO_UPD_MAX_ITEMS) n = DITTO_UPD_MAX_ITEMS;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = h + DITTO_UPD_ITEMS + i * DITTO_UPD_ITEM_SIZE;
        char name[17];
        memcpy(name, e, 16);
        name[16] = 0;
        int k;
        for (k = 0; k < IT_COUNT && strcmp(name, item_names[k]); k++) {}
        if (k == IT_COUNT) continue;
        uint64_t off = get64(e + DITTO_UPD_I_OFFSET), size = get64(e + DITTO_UPD_I_SIZE);
        if (size > (512u << 20)) fail(TR("%s: %s가 너무 큽니다", "%s: %s is too big"), s->where, name);
        struct item *it = &s->it[k];
        it->data = xmalloc(size);
        it->size = size;
        pread_all(fd, it->data, size, off, s->where);
        sha256(it->data, size, it->sha);
        if (memcmp(it->sha, e + DITTO_UPD_I_SHA256, 32))
            fail(TR("%s: %s의 SHA-256이 맞지 않습니다. 파일이 망가졌거나 덜 받아졌습니다",
                    "%s: the SHA-256 of %s does not match; the file is damaged or incomplete"),
                 s->where, name);
    }
    return true;
}

/* A folder: the build output's or a dist folder's file names. */
static bool read_folder(const char *dir, struct source *s)
{
    static const char *const names[IT_COUNT][3] = {
        { "ditto.bin", NULL, NULL },
        { "ditto-initramfs.cpio", NULL, NULL },
        { "mbr.bin", "boot/mbr.bin", NULL },
        { "loader.bin", "boot/loader.bin", NULL },
        { "BOOTX64.EFI", "boot/BOOTX64.EFI", NULL },
    };
    char *sums = NULL;
    {
        char p[4096];
        snprintf(p, sizeof p, "%s/SHA256SUMS", dir);
        size_t n;
        uint8_t *b = read_path(p, &n);
        if (b) {
            sums = realloc(b, n + 1);
            sums[n] = 0;
        }
    }
    for (int k = 0; k < IT_COUNT; k++) {
        for (int j = 0; j < 3 && names[k][j]; j++) {
            char p[4096];
            snprintf(p, sizeof p, "%s/%s", dir, names[k][j]);
            struct item *it = &s->it[k];
            if (!(it->data = read_path(p, &it->size))) continue;
            sha256(it->data, it->size, it->sha);
            /* SHA256SUMS: "hex  name" (or "hex *name") lines */
            for (char *l = sums; l && *l;) {
                char *end = strchr(l, '\n');
                size_t ll = end ? (size_t)(end - l) : strlen(l);
                if (ll > 66 && (l[64] == ' ') && (l[65] == ' ' || l[65] == '*') &&
                    ll - 66 == strlen(names[k][j]) && !strncmp(l + 66, names[k][j], ll - 66)) {
                    char h[65];
                    hex(it->sha, h);
                    if (strncasecmp(l, h, 64))
                        fail(TR("%s: SHA256SUMS와 맞지 않습니다", "%s: does not match SHA256SUMS"), p);
                }
                l = end ? end + 1 : l + ll;
            }
            break;
        }
    }
    free(sums);
    if (!s->it[IT_KERNEL].data || !s->it[IT_INITRD].data) return false;
    snprintf(s->label, sizeof s->label, "Ditto");
    return true;
}

/* Is this a whole disk (vdb, sda, nvme0n1), not a partition? */
static bool whole_disk(const char *name)
{
    size_t n = strlen(name);
    if (!strncmp(name, "nvme", 4)) return !strchr(name + 4, 'p');
    if ((!strncmp(name, "vd", 2) || !strncmp(name, "sd", 2)) && n == 3) return true;
    return false;
}

static void check_source(struct source *s);

/* An update file attached as a whole disk (not skip_disk): QEMU's
   -drive file=ditto-update.img.  Checked whole when found. */
static bool attached_update(const char *skip_disk, struct source *s)
{
    memset(s, 0, sizeof *s);
    DIR *d = opendir("/dev");
    struct dirent *e;
    bool found = false;
    char names[64][32];
    int nn = 0;
    while (d && (e = readdir(d)) && nn < 64)
        if (whole_disk(e->d_name) && strlen(e->d_name) < 32) memcpy(names[nn++], e->d_name, strlen(e->d_name) + 1);
    if (d) closedir(d);
    for (int i = 0; i < nn && !found; i++) {
        char p[64];
        snprintf(p, sizeof p, "/dev/%.31s", names[i]);
        if (skip_disk && !strcmp(p, skip_disk)) continue;
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        snprintf(s->where, sizeof s->where, "%s", p);
        found = read_update_file(fd, s, true);
        close(fd);
    }
    if (found) check_source(s);
    return found;
}

static void load_source(const char *arg, const char *skip_disk, struct source *s)
{
    memset(s, 0, sizeof *s);
    if (arg) {
        snprintf(s->where, sizeof s->where, "%s", arg);
        struct stat st;
        if (stat(arg, &st) < 0) fail("%s: %s", arg, ko_strerror(errno));
        if (S_ISDIR(st.st_mode)) {
            if (!read_folder(arg, s))
                fail(TR("%s: 폴더에 ditto.bin과 ditto-initramfs.cpio가 있어야 합니다",
                        "%s: the folder needs ditto.bin and ditto-initramfs.cpio"), arg);
        } else {
            int fd = open(arg, O_RDONLY | O_CLOEXEC);
            if (fd < 0) fail("%s: %s", arg, ko_strerror(errno));
            if (!read_update_file(fd, s, false))
                fail(TR("%s: Ditto 업데이트 파일이 아닙니다", "%s: not a Ditto update file"), arg);
            close(fd);
        }
    } else {
        if (attached_update(skip_disk, s)) return;
        fail("%s", TR("업데이트 파일을 찾지 못했습니다. 파일이나 폴더를 알려 주세요: ditto update 경로\n"
                          "  (QEMU라면 run.sh 옆에 ditto-update.img를 두고 sh run.sh update)",
                          "no update file found; name a file or folder: ditto update PATH\n"
                          "  (in QEMU, put ditto-update.img beside run.sh and run sh run.sh update)"));
    }
    check_source(s);
}

/* The parts make sense: a Multiboot kernel, a cpio, loaders of this layout. */
static void check_source(struct source *s)
{
    struct kernel_info ki;
    if (!multiboot(s->it[IT_KERNEL].data, s->it[IT_KERNEL].size, &ki))
        fail(TR("%s: 커널에 Multiboot 머리가 없습니다", "%s: the kernel has no Multiboot header"), s->where);
    if (s->it[IT_INITRD].size < 6 || memcmp(s->it[IT_INITRD].data, "070701", 6))
        fail(TR("%s: initramfs가 cpio가 아닙니다", "%s: the initramfs is not a cpio archive"), s->where);
    if (s->it[IT_LOADER].data &&
        (s->it[IT_LOADER].size > DITTO_LOADER_SECTORS * SECTOR || s->it[IT_LOADER].size < DITTO_HDR_ENTRIES ||
         memcmp(s->it[IT_LOADER].data + DITTO_HDR_MAGIC, "DTOLDR02", 8)))
        fail(TR("%s: 부트로더(loader.bin)가 이 형식이 아닙니다", "%s: loader.bin is not of this format"), s->where);
    if (s->it[IT_MBR].data && (s->it[IT_MBR].size < DITTO_MBR_MAGIC + 4 || memcmp(s->it[IT_MBR].data + DITTO_MBR_MAGIC, "DTMB", 4)))
        fail(TR("%s: mbr.bin이 이 형식이 아닙니다", "%s: mbr.bin is not of this format"), s->where);
    if (s->it[IT_MBR].data)
        s->it[IT_MBR].size = DITTO_MBR_DAP;     /* only its code; the rest is the disk's */
    for (char *c = s->label; *c; c++)
        if (*c < ' ' || *c > '~') *c = '?';     /* the boot menus show ASCII */
}

/* ---- the disk ---- */

struct entry {
    uint64_t kernel_lba, initrd_lba;
    uint32_t kernel_bytes, load_addr, bss_end, entry, initrd_bytes, kernel_crc, initrd_crc, serial;
    char name[DITTO_E_NAME_MAX], cmdline[DITTO_E_CMDLINE_MAX];
};

struct disk {
    char dev[64];
    int fd;
    uint64_t sectors;
    uint8_t mbr[SECTOR];
    bool v2;                    /* this layout already */
    uint64_t active;            /* the loader copy sector 0 names */
    uint8_t loader[DITTO_LOADER_SECTORS * SECTOR];  /* its 64 sectors */
    uint32_t timeout, def, n;
    struct entry e[DITTO_MAX_ENTRIES];
    struct { uint8_t type; uint64_t lba, len; } part[4];
    /* a GPT disk (ditto install): the menu is in Ditto's boot partition, mbr
       above is that partition's first sector and part[] is empty */
    bool gpt;
    uint64_t base, base_len;    /* the boot partition: first sector, length */
    int boot_no;                /* its GPT entry number */
    int esp_no[4], n_esp;       /* the EFI system partitions */
    struct gpt_part esp[4];     /* and their GPT entries */
};

static void entry_from(struct entry *e, const uint8_t *p)
{
    e->kernel_lba = get64(p + DITTO_E_KERNEL_LBA);
    e->kernel_bytes = get32(p + DITTO_E_KERNEL_BYTES);
    e->load_addr = get32(p + DITTO_E_LOAD_ADDR);
    e->bss_end = get32(p + DITTO_E_BSS_END);
    e->entry = get32(p + DITTO_E_ENTRY);
    e->initrd_lba = get64(p + DITTO_E_INITRD_LBA);
    e->initrd_bytes = get32(p + DITTO_E_INITRD_BYTES);
    e->kernel_crc = get32(p + DITTO_E_KERNEL_CRC);
    e->initrd_crc = get32(p + DITTO_E_INITRD_CRC);
    e->serial = get32(p + DITTO_E_SERIAL);
    memcpy(e->name, p + DITTO_E_NAME, DITTO_E_NAME_MAX);
    e->name[DITTO_E_NAME_MAX - 1] = 0;
    memcpy(e->cmdline, p + DITTO_E_CMDLINE, DITTO_E_CMDLINE_MAX);
    e->cmdline[DITTO_E_CMDLINE_MAX - 1] = 0;
}

static void entry_to(const struct entry *e, uint8_t *p)
{
    memset(p, 0, DITTO_ENTRY_SIZE);
    put64(p + DITTO_E_KERNEL_LBA, e->kernel_lba);
    put32(p + DITTO_E_KERNEL_BYTES, e->kernel_bytes);
    put32(p + DITTO_E_LOAD_ADDR, e->load_addr);
    put32(p + DITTO_E_BSS_END, e->bss_end);
    put32(p + DITTO_E_ENTRY, e->entry);
    put64(p + DITTO_E_INITRD_LBA, e->initrd_lba);
    put32(p + DITTO_E_INITRD_BYTES, e->initrd_bytes);
    put32(p + DITTO_E_KERNEL_CRC, e->kernel_crc);
    put32(p + DITTO_E_INITRD_CRC, e->initrd_crc);
    put32(p + DITTO_E_SERIAL, e->serial);
    memcpy(p + DITTO_E_NAME, e->name, strnlen(e->name, DITTO_E_NAME_MAX - 1));
    memcpy(p + DITTO_E_CMDLINE, e->cmdline, strnlen(e->cmdline, DITTO_E_CMDLINE_MAX - 1));
}

/* The disk the root is on: /dev/vda2 -> /dev/vda, /dev/nvme0n1p2 -> /dev/nvme0n1. */
static void root_disk(char *out, size_t len)
{
    char dev[64] = "";
    FILE *f = fopen("/run/ditto/root", "r");
    if (f) {
        if (!fgets(dev, sizeof dev, f)) dev[0] = 0;
        fclose(f);
    }
    dev[strcspn(dev, "\n")] = 0;
    if (!dev[0])
        fail("%s", TR("Ditto가 디스크에서 켜지지 않았습니다 (루트가 메모리). 디스크를 알려 주세요: --disk /dev/vda",
                      "Ditto is not running from a disk (the root is in memory); name it: --disk /dev/vda"));
    size_t n = strlen(dev);
    while (n && dev[n - 1] >= '0' && dev[n - 1] <= '9') n--;
    if (!strncmp(dev, "/dev/nvme", 9) && n && dev[n - 1] == 'p') n--;
    dev[n] = 0;
    snprintf(out, len, "%s", dev);
}

static char *part_dev(const struct disk *d, int no)
{
    static char p[80];
    size_t n = strlen(d->dev);
    bool digit = n && d->dev[n - 1] >= '0' && d->dev[n - 1] <= '9';
    snprintf(p, sizeof p, "%s%s%d", d->dev, digit ? "p" : "", no);
    return p;
}

#define ALIGN 8                 /* sectors: 4 KiB */
static uint64_t up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
static uint64_t sectors_of(uint64_t bytes) { return (bytes + SECTOR - 1) / SECTOR; }

/* ---- a GPT disk: Ditto installed with ditto install ---- */

#define ESP_DIR "/run/ditto/esp"

/* Where dev is mounted already, from /proc/mounts. */
static bool mounted_dir(const char *dev, char *dir, size_t len)
{
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return false;
    char line[1024];
    bool hit = false;
    while (!hit && fgets(line, sizeof line, f)) {
        char src[256], at[512];
        if (sscanf(line, "%255s %511s", src, at) == 2 && !strcmp(src, dev)) {
            snprintf(dir, len, "%s", at);
            hit = true;
        }
    }
    fclose(f);
    return hit;
}

/* An EFI partition's files: where it is mounted, or mounted at ESP_DIR
 * (then *ours, to unmount it after). */
static bool esp_open(const char *dev, bool rw, char *dir, size_t len, bool *ours)
{
    *ours = false;
    if (mounted_dir(dev, dir, len)) return true;
    mkdir("/run/ditto", 0755);
    mkdir(ESP_DIR, 0700);
    if (mount(dev, ESP_DIR, "vfat", rw ? 0 : MS_RDONLY, NULL) < 0) return false;
    snprintf(dir, len, "%s", ESP_DIR);
    *ours = true;
    return true;
}

static void esp_close(const char *dir, bool ours)
{
    if (ours && umount(dir) < 0) say("  umount %s: %s\n", dir, ko_strerror(errno));
}

/* bootpart= of \EFI\Ditto\DITTO.CFG on one of the disk's EFI partitions. */
static bool cfg_bootpart(const struct disk *d, uint8_t guid[16])
{
    for (int i = 0; i < d->n_esp; i++) {
        char dir[512], p[640];
        bool ours;
        if (!esp_open(part_dev(d, d->esp_no[i]), false, dir, sizeof dir, &ours)) continue;
        snprintf(p, sizeof p, "%s/EFI/Ditto/DITTO.CFG", dir);
        size_t n;
        uint8_t *b = read_path(p, &n);
        esp_close(dir, ours);
        if (!b) continue;
        char *t = realloc(b, n + 1);
        t[n] = 0;
        bool ok = false;
        for (char *l = t; l && *l && !ok; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
            if (!strncmp(l, "bootpart=", 9) && strcspn(l + 9, "\r\n") >= 36) {
                char g[37];
                memcpy(g, l + 9, 36);
                g[36] = 0;
                ok = gpt_guid_parse(g, guid);
            }
        free(t);
        if (ok) return true;
    }
    return false;
}

/* Sector 0 is a protective MBR: read the GPT, find Ditto's boot partition
 * and its first sector (into d->mbr).  Nothing is written here or later
 * outside that partition and \EFI\Ditto\. */
static void open_gpt(struct disk *d)
{
    struct gpt g;
    char why[256];
    int st = gpt_read(d->fd, d->sectors, &g, why, sizeof why);
    if (st)
        fail(TR("%s: GPT를 읽을 수 없어 아무것도 바꾸지 않습니다: %s", "%s: cannot read the GPT, so nothing is changed: %s"),
             d->dev, why);
    d->gpt = true;
    int boots[GPT_MAX_ENTRIES], nb = 0;
    for (int i = 0; i < g.n; i++) {
        const struct gpt_type_name *t = gpt_type_of(g.part[i].type);
        if (t && t->kind == GK_DITTO_BOOT) boots[nb++] = i;
        if (t && t->kind == GK_ESP && d->n_esp < 4) d->esp[d->n_esp] = g.part[i], d->esp_no[d->n_esp++] = g.part[i].no;
    }
    if (!nb)
        fail(TR("%s: GPT 디스크에 Ditto 부트 파티션이 없습니다 (ditto install로 설치한 디스크가 아님)",
                "%s: the GPT disk has no Ditto boot partition (not a disk ditto install wrote)"),
             d->dev);
    int pick = boots[0];
    if (nb > 1) {
        uint8_t want[16];
        pick = -1;
        if (cfg_bootpart(d, want))
            for (int k = 0; k < nb; k++)
                if (!memcmp(g.part[boots[k]].uuid, want, 16)) pick = boots[k];
        if (pick < 0)
            fail(TR("%s: Ditto 부트 파티션이 %d개인데 \\EFI\\Ditto\\DITTO.CFG의 bootpart=로 고르지 못했습니다",
                    "%s: %d Ditto boot partitions and \\EFI\\Ditto\\DITTO.CFG's bootpart= names none of them"),
                 d->dev, nb);
    }
    const struct gpt_part *p = &g.part[pick];
    d->boot_no = p->no;
    d->base = p->first;
    d->base_len = p->last - p->first + 1;
    free(g.raw);
    if (d->base_len < DITTO_FIRST_PART_LBA * 2)
        fail(TR("%s: Ditto 부트 파티션(%d번)이 너무 작습니다", "%s: Ditto's boot partition (%d) is too small"), d->dev,
             d->boot_no);
    pread_all(d->fd, d->mbr, SECTOR, d->base * SECTOR, d->dev);
    if (d->mbr[510] != 0x55 || d->mbr[511] != 0xAA || memcmp(d->mbr + DITTO_MBR_MAGIC, "DTMB", 4))
        fail(TR("%s: Ditto 부트 파티션(%s)의 첫 섹터에 부트 메뉴가 없습니다", "%s: the first sector of Ditto's boot partition (%s) has no boot menu"),
             d->dev, part_dev(d, d->boot_no));
}

/* Every write on a GPT disk falls inside the boot partition. */
static void check_inside(const struct disk *d, uint64_t lba, uint64_t bytes, const char *what)
{
    if (!d->gpt) return;
    uint64_t end = lba + sectors_of(bytes);
    if (lba < d->base || end > d->base + d->base_len || end < lba)
        fail(TR("%s: 부트 파티션 밖(섹터 %llu)에 쓰려 했습니다. 아무것도 쓰지 않고 멈춥니다",
                "%s: would write outside the boot partition (sector %llu); stopping without writing"),
             what, (unsigned long long)lba);
}

static void open_disk(struct disk *d, const char *dev, bool write)
{
    memset(d, 0, sizeof *d);
    snprintf(d->dev, sizeof d->dev, "%s", dev);
    d->fd = open(dev, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (d->fd < 0) fail("%s: %s", dev, ko_strerror(errno));
    uint64_t bytes = 0;
    if (ioctl(d->fd, BLKGETSIZE64, &bytes) < 0) {
        struct stat st;
        if (fstat(d->fd, &st) == 0 && S_ISREG(st.st_mode)) bytes = (uint64_t)st.st_size;
    }
    d->sectors = bytes / SECTOR;
    pread_all(d->fd, d->mbr, SECTOR, 0, dev);
    /* a protective MBR (an 0xEE entry), not Ditto's own: a GPT disk */
    bool protective = false;
    for (int i = 0; i < 4; i++) protective |= d->mbr[DITTO_PART_TABLE + 16 * i + 4] == 0xEE;
    protective = protective && d->mbr[510] == 0x55 && d->mbr[511] == 0xAA && d->mbr[DITTO_PART_TABLE + 4] != DITTO_PART_BOOT;
    if (protective) {
        open_gpt(d);
    } else {
        if (d->mbr[510] != 0x55 || d->mbr[511] != 0xAA || d->mbr[DITTO_PART_TABLE + 4] != DITTO_PART_BOOT)
            fail(TR("%s: Ditto 디스크가 아닙니다 (1번 파티션이 0xDA가 아니고 Ditto를 설치한 GPT도 아님)",
                    "%s: not a Ditto disk (partition 1 is not 0xDA, and no GPT with Ditto installed)"),
                 dev);
        for (int i = 0; i < 4; i++) {
            const uint8_t *p = d->mbr + DITTO_PART_TABLE + 16 * i;
            d->part[i].type = p[4];
            d->part[i].lba = get32(p + 8);
            d->part[i].len = get32(p + 12);
        }
    }
    d->v2 = !memcmp(d->mbr + DITTO_MBR_MAGIC, "DTMB", 4);
    d->active = d->v2 ? get64(d->mbr + DITTO_MBR_LOADER_LBA) : DITTO_LOADER_A;
    if (d->active != d->base + DITTO_LOADER_A && d->active != d->base + DITTO_LOADER_B)
        fail(TR("%s: 0번 섹터가 가리키는 부트로더 자리가 이상합니다 (%llu)", "%s: sector 0 names an odd loader place (%llu)"),
             dev, (unsigned long long)d->active);
    pread_all(d->fd, d->loader, sizeof d->loader, d->active * SECTOR, dev);
    const uint8_t *h = d->loader;
    if (d->v2) {
        if (memcmp(h + DITTO_HDR_MAGIC, "DTOLDR02", 8))
            fail(TR("%s: 쓰고 있는 부트로더에 메뉴가 없습니다", "%s: the loader in use has no menu"), dev);
        d->timeout = get32(h + DITTO_HDR_TIMEOUT);
        d->n = get32(h + DITTO_HDR_COUNT);
        if (d->n > DITTO_MAX_ENTRIES) d->n = DITTO_MAX_ENTRIES;
        d->def = get32(h + DITTO_HDR_DEFAULT);
        if (d->def >= d->n) d->def = 0;
        for (uint32_t i = 0; i < d->n; i++) entry_from(&d->e[i], h + DITTO_HDR_ENTRIES + i * DITTO_ENTRY_SIZE);
    } else {
        if (memcmp(h + DITTO_HDR_MAGIC, "DTOLDR01", 8))
            fail(TR("%s: Ditto 부트로더를 찾지 못했습니다", "%s: no Ditto boot loader found"), dev);
        /* the old header: one kernel */
        struct entry *e = &d->e[0];
        e->kernel_lba = get64(h + DITTO_V1_KERNEL_LBA);
        e->kernel_bytes = get32(h + DITTO_V1_KERNEL_BYTES);
        e->load_addr = get32(h + DITTO_V1_LOAD_ADDR);
        e->bss_end = get32(h + DITTO_V1_BSS_END);
        e->entry = get32(h + DITTO_V1_ENTRY);
        e->initrd_lba = get64(h + DITTO_V1_INITRD_LBA);
        e->initrd_bytes = get32(h + DITTO_V1_INITRD_BYTES);
        e->serial = 1;
        snprintf(e->name, sizeof e->name, "Ditto (before the update)");
        memcpy(e->cmdline, h + DITTO_V1_CMDLINE, DITTO_E_CMDLINE_MAX);
        e->cmdline[DITTO_E_CMDLINE_MAX - 1] = 0;
        d->timeout = get32(h + DITTO_V1_TIMEOUT);
        d->n = 1;
        d->def = 0;
        /* its CRCs, from the bytes on the disk */
        uint8_t *b = xmalloc(e->kernel_bytes > e->initrd_bytes ? e->kernel_bytes : e->initrd_bytes);
        pread_all(d->fd, b, e->kernel_bytes, e->kernel_lba * SECTOR, dev);
        e->kernel_crc = crc32(b, e->kernel_bytes);
        if (e->initrd_bytes) {
            pread_all(d->fd, b, e->initrd_bytes, e->initrd_lba * SECTOR, dev);
            e->initrd_crc = crc32(b, e->initrd_bytes);
        }
        free(b);
    }
}

/* Which entry was booted: the loaders add ditto.boot=SERIAL. */
static uint32_t booted_serial(void)
{
    char buf[2048] = "";
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n > 0) buf[n] = 0;
        close(fd);
    }
    for (char *p = buf; (p = strstr(p, "ditto.boot=")); p++)
        if (p == buf || p[-1] == ' ') return (uint32_t)strtoul(p + 11, NULL, 10);
    return 0;
}

static void list(const struct disk *d)
{
    uint32_t running = booted_serial();
    say(TR("%s의 부트 메뉴 (%s, 기다리는 시간 %u초):\n", "boot menu on %s (%s, waits %u s):\n"), d->dev,
        d->v2 ? TR("새 형식", "current layout") : TR("옛 형식: ditto update로 바꿉니다", "old layout: ditto update moves it"),
        d->timeout);
    if (d->gpt)
        say(TR("  (GPT 디스크: Ditto 부트 파티션 %s, 섹터 %llu부터 %llu MiB)\n",
               "  (a GPT disk: Ditto's boot partition %s, from sector %llu, %llu MiB)\n"),
            part_dev(d, d->boot_no), (unsigned long long)d->base, (unsigned long long)(d->base_len / 2048));
    for (uint32_t i = 0; i < d->n; i++) {
        const struct entry *e = &d->e[i];
        say("  %u. %s%s%s\n", i + 1, e->name, i == d->def ? TR("   [기본]", "   [default]") : "",
            running && e->serial == running ? TR("   [지금 켠 것]", "   [running]") : "");
        say(TR("     커널 %u KiB (섹터 %llu), initramfs %u KiB (섹터 %llu)%s%s\n",
               "     kernel %u KiB (sector %llu), initramfs %u KiB (sector %llu)%s%s\n"),
            e->kernel_bytes / 1024, (unsigned long long)e->kernel_lba, e->initrd_bytes / 1024,
            (unsigned long long)e->initrd_lba, e->cmdline[0] ? TR(", 명령줄: ", ", command line: ") : "", e->cmdline);
    }
}

/* ---- room ---- */

struct range { uint64_t a, b; };    /* sectors [a, b) */

/* The first place of `need` sectors in [lo, hi) outside every used range. */
static bool find_room(uint64_t lo, uint64_t hi, const struct range *used, int nu, uint64_t need, uint64_t *at)
{
    uint64_t p = up(lo, ALIGN);
    for (;;) {
        if (p + need > hi) return false;
        bool clash = false;
        for (int i = 0; i < nu; i++)
            if (p < used[i].b && used[i].a < p + need) {
                p = up(used[i].b, ALIGN);
                clash = true;
            }
        if (!clash) {
            *at = p;
            return true;
        }
    }
}

/* ---- the EFI partition's loader ---- */

static bool same_file(const char *path, const struct item *it)
{
    size_t n;
    uint8_t *b = read_path(path, &n);
    bool same = b && n == it->size && !memcmp(b, it->data, n);
    free(b);
    return same;
}

static void write_file_checked(const char *path, const uint8_t *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0) fail("%s: %s", path, ko_strerror(errno));
    pwrite_all(fd, data, n, 0, path);
    if (fsync(fd) < 0 || close(fd) < 0) fail("%s: %s", path, ko_strerror(errno));
    struct item it = { (uint8_t *)data, n, { 0 } };
    if (!same_file(path, &it)) fail(TR("%s: 다시 읽은 것이 다릅니다", "%s: reads back differently"), path);
}

static off_t file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) ? st.st_size : 0;
}

#define OLD_ENTRY_DESC "Ditto (이전)"
static void old_loader_entry(const struct gpt_part *esp, bool have_old);     /* install.h */

/* The firmware entry for dittox64.old.efi follows the file: there while
   it is, gone when it is not (install.h). */
static void sync_old_entry(const struct disk *d, int ei, const char *old)
{
    struct stat st;
    old_loader_entry(&d->esp[ei], stat(old, &st) == 0 && S_ISREG(st.st_mode));
}

/* A GPT disk: \EFI\Ditto\dittox64.efi on the EFI partition that has
 * \EFI\Ditto\, and nothing else there or anywhere on the ESP. */
static void update_efi_gpt(struct disk *d, const struct item *efi)
{
    if (!efi->data) {
        say("%s", TR("  업데이트에 UEFI 로더가 없어 \\EFI\\Ditto\\dittox64.efi는 그대로 둡니다\n",
                     "  the update brings no UEFI loader; \\EFI\\Ditto\\dittox64.efi stays as it was\n"));
        return;
    }
    char dir[512] = "";
    bool ours = false, found = false;
    const char *dev = "";
    int ei = -1;
    for (int i = 0; i < d->n_esp && !found; i++) {
        dev = part_dev(d, d->esp_no[i]);
        ei = i;
        if (!esp_open(dev, true, dir, sizeof dir, &ours)) continue;
        char p[640];
        struct stat st;
        snprintf(p, sizeof p, "%s/EFI/Ditto", dir);
        found = stat(p, &st) == 0 && S_ISDIR(st.st_mode);
        if (!found) esp_close(dir, ours);
    }
    if (!found) {
        say("%s", TR("  EFI 파티션에서 \\EFI\\Ditto\\를 찾지 못해 UEFI 로더는 그대로 둡니다\n",
                     "  no EFI partition with \\EFI\\Ditto\\; the UEFI loader stays as it was\n"));
        return;
    }
    char cur[640], tmp[640], old[640];
    snprintf(cur, sizeof cur, "%s/EFI/Ditto/dittox64.efi", dir);
    snprintf(tmp, sizeof tmp, "%s/EFI/Ditto/dittox64.new", dir);
    snprintf(old, sizeof old, "%s/EFI/Ditto/dittox64.old.efi", dir);
    if (same_file(cur, efi)) {
        unlink(tmp);            /* only ever ours: left by an update cut short */
        say("%s", TR("  UEFI 로더(\\EFI\\Ditto\\dittox64.efi)는 이미 새 것입니다\n",
                     "  the UEFI loader (\\EFI\\Ditto\\dittox64.efi) is already the new one\n"));
        sync_old_entry(d, ei, old);
        esp_close(dir, ours);
        return;
    }
    /* room for both files first, so that nothing is half done for want of it */
    size_t cn = 0;
    uint8_t *cb = read_path(cur, &cn);
    struct statvfs sv;
    uint64_t need = efi->size + cn + (64 << 10), have_back = (uint64_t)file_size(tmp) + (uint64_t)file_size(old);
    if (statvfs(dir, &sv) == 0 && (uint64_t)sv.f_bavail * sv.f_frsize + have_back < need) {
        esp_close(dir, ours);
        fail(TR("EFI 파티션 %s에 자리가 모자랍니다 (%llu KiB 필요). 부팅은 그대로입니다",
                "the EFI partition %s is short of room (%llu KiB needed); booting is unchanged"),
             dev, (unsigned long long)(need >> 10));
    }
    write_file_checked(tmp, efi->data, efi->size);
    if (cb) write_file_checked(old, cb, cn);
    free(cb);
    sync();
    if (rename(tmp, cur) < 0) fail("%s: %s", cur, ko_strerror(errno));
    sync();
    if (!same_file(cur, efi)) fail(TR("%s: 다시 읽은 것이 다릅니다", "%s: reads back differently"), cur);
    say(TR("  %s: \\EFI\\Ditto\\dittox64.efi를 바꿨습니다 (전 것은 dittox64.old.efi)\n",
           "  %s: replaced \\EFI\\Ditto\\dittox64.efi (the one before is dittox64.old.efi)\n"),
        dev);
    sync_old_entry(d, ei, old);
    esp_close(dir, ours);
}

static void update_efi(struct disk *d, const struct item *efi)
{
    if (d->gpt) {
        update_efi_gpt(d, efi);
        return;
    }
    int no = 0;
    for (int i = 0; i < 4; i++)
        if (d->part[i].type == DITTO_PART_ESP) no = i + 1;
    if (!no || !efi->data) return;
    const char *dev = part_dev(d, no);
    const char *dir = "/run/ditto/esp";
    mkdir(dir, 0700);
    if (mount(dev, dir, "vfat", 0, NULL) < 0) {
        say(TR("  EFI 파티션(%s)을 열지 못해 UEFI 로더는 그대로 둡니다: %s\n",
               "  cannot mount the EFI partition (%s); its loader stays as it was: %s\n"),
            dev, ko_strerror(errno));
        return;
    }
    char cur[128], tmp[128];
    snprintf(cur, sizeof cur, "%s/EFI/BOOT/BOOTX64.EFI", dir);
    snprintf(tmp, sizeof tmp, "%s/EFI/BOOT/BOOTX64.NEW", dir);
    if (same_file(cur, efi)) {
        say("%s", TR("  UEFI 로더는 이미 새 것입니다\n", "  the UEFI loader is already the new one\n"));
    } else {
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
        if (fd < 0) fail("%s: %s", tmp, ko_strerror(errno));
        pwrite_all(fd, efi->data, efi->size, 0, tmp);
        if (fsync(fd) < 0 || close(fd) < 0) fail("%s: %s", tmp, ko_strerror(errno));
        if (!same_file(tmp, efi)) fail(TR("%s: 다시 읽은 것이 다릅니다", "%s: reads back differently"), tmp);
        if (rename(tmp, cur) < 0) fail("%s: %s", cur, ko_strerror(errno));
        sync();
        say(TR("  UEFI 로더를 바꿨습니다 (%s)\n", "  replaced the UEFI loader (%s)\n"), dev);
    }
    if (umount(dir) < 0) say("  umount %s: %s\n", dir, ko_strerror(errno));
}

/* ---- the update ---- */

static void stop_here(const char *step)
{
    const char *want = getenv("DITTO_UPDATE_STOP");
    if (!want || strcmp(want, step)) return;
    say("ditto-update: stopped after %s\n", step);
    for (;;) pause();
}

static void write_verified(struct disk *d, const uint8_t *data, size_t n, uint64_t lba, const char *what)
{
    pwrite_all(d->fd, data, n, lba * SECTOR, what);
    if (fsync(d->fd) < 0) fail("fsync %s: %s", d->dev, ko_strerror(errno));
    uint8_t *back = xmalloc(n);
    pread_all(d->fd, back, n, lba * SECTOR, what);
    if (memcmp(back, data, n))
        fail(TR("%s: 디스크에서 다시 읽은 것이 다릅니다. 디스크를 확인하세요 (부팅은 그대로입니다)",
                "%s: reads back differently from the disk; check the disk (booting is unchanged)"),
             what);
    free(back);
}

static int update(struct disk *d, const struct source *s)
{
    const struct item *k = &s->it[IT_KERNEL], *ird = &s->it[IT_INITRD];
    struct kernel_info ki;
    multiboot(k->data, k->size, &ki);
    const uint8_t *kbytes = k->data + ki.start;
    uint32_t kcrc = crc32(kbytes, ki.size), icrc = crc32(ird->data, ird->size);

    /* already the default? */
    const struct entry *def = &d->e[d->def];
    if (d->v2 && def->kernel_bytes == ki.size && def->kernel_crc == kcrc && def->initrd_bytes == ird->size &&
        def->initrd_crc == icrc) {
        say(TR("%s: 이미 이 Ditto로 켜집니다 (%s). 바꿀 것이 없습니다\n",
               "%s: already boots this Ditto (%s); nothing to do\n"),
            d->dev, def->name);
        update_efi(d, &s->it[IT_EFI]);
        return 3;
    }
    if (!d->v2 && !s->it[IT_MBR].data)
        fail("%s", TR("이 디스크는 옛 형식이라 새 MBR 코드(mbr.bin)가 있는 업데이트가 필요합니다",
                      "this disk has the old layout; the update must bring the new MBR code (mbr.bin)"));
    if (!d->v2 && !s->it[IT_LOADER].data)
        fail("%s", TR("이 디스크는 옛 형식이라 새 부트로더(loader.bin)가 있는 업데이트가 필요합니다",
                      "this disk has the old layout; the update must bring the new loader (loader.bin)"));

    /* what stays: the one running (if the menu has it), else the default */
    uint32_t running = booted_serial();
    int keep = (int)d->def;
    for (uint32_t i = 0; i < d->n; i++)
        if (running && d->e[i].serial == running) keep = (int)i;

    /* room: every byte the menu points at is off limits */
    struct range used[2 * DITTO_MAX_ENTRIES + 8];
    int nu = 0;
    for (uint32_t i = 0; i < d->n; i++) {
        const struct entry *e = &d->e[i];
        used[nu++] = (struct range){ e->kernel_lba, e->kernel_lba + sectors_of(e->kernel_bytes) };
        if (e->initrd_bytes) used[nu++] = (struct range){ e->initrd_lba, e->initrd_lba + sectors_of(e->initrd_bytes) };
    }
    uint64_t need = up(sectors_of(ki.size), ALIGN) + up(sectors_of(ird->size), ALIGN);
    uint64_t at = 0;
    bool room = false;
    int new_part = 0;
    for (int i = 0; i < 4 && !room; i++)
        if (d->part[i].type == DITTO_PART_BOOT && d->part[i].len)
            room = find_room(d->part[i].lba, d->part[i].lba + d->part[i].len, used, nu, need, &at);
    if (d->gpt) {
        /* the boot partition from 1 MiB in, and nothing more: another
           partition is never made or moved on a disk shared with others */
        room = find_room(d->base + DITTO_FIRST_PART_LBA, d->base + d->base_len, used, nu, need, &at);
        if (!room)
            fail(TR("%s: Ditto 부트 파티션(%s)에 새 커널(%llu MiB)을 둘 자리가 없습니다. 아무것도 바꾸지 않았습니다",
                    "%s: Ditto's boot partition (%s) has no room for the new kernel (%llu MiB); nothing was changed"),
                 d->dev, part_dev(d, d->boot_no), (unsigned long long)(need / 2048 + 1));
    }
    uint8_t mbr[SECTOR];
    memcpy(mbr, d->mbr, SECTOR);
    if (!room) {
        /* a boot partition 4 in the free room at the end of the disk */
        uint64_t end = DITTO_FIRST_PART_LBA;
        for (int i = 0; i < 4; i++)
            if (d->part[i].type && d->part[i].lba + d->part[i].len > end) end = d->part[i].lba + d->part[i].len;
        uint64_t start = up(end, 2048), want = up(need * 3 > 262144 ? need * 3 : 262144, 2048);
        uint64_t free_room = d->sectors > start ? d->sectors - start : 0;
        if (d->part[3].type || free_room < need || start + (free_room < want ? free_room : want) > 0xFFFFFFFFull) {
            fail(TR("%s: 부트 파티션에 새 커널(%llu MiB)을 둘 자리가 없습니다.\n"
                    "  디스크 끝에 빈 자리를 만들어 주세요. QEMU 디스크라면 끈 뒤에: qemu-img resize ditto.qcow2 +256M\n"
                    "  (sh run.sh update가 알아서 합니다)",
                    "%s: no room for the new kernel (%llu MiB) in the boot partitions.\n"
                    "  Make free room at the end of the disk; for a QEMU disk, powered off: qemu-img resize ditto.qcow2 +256M\n"
                    "  (sh run.sh update does it)"),
                 d->dev, (unsigned long long)(need / 2048 + 1));
        }
        uint64_t len = free_room < want ? free_room : want;
        len = len / 2048 * 2048;
        if (len < need) len = free_room;
        uint8_t *p = mbr + DITTO_PART_TABLE + 48;
        memset(p, 0, 16);
        p[1] = 0xFE, p[2] = 0xFF, p[3] = 0xFF, p[5] = 0xFE, p[6] = 0xFF, p[7] = 0xFF;   /* CHS: past the end */
        p[4] = DITTO_PART_BOOT;
        put32(p + 8, (uint32_t)start);
        put32(p + 12, (uint32_t)len);
        at = start;
        new_part = 4;
    }
    uint64_t klba = at, ilba = at + up(sectors_of(ki.size), ALIGN);
    check_inside(d, klba, ki.size, TR("커널", "the kernel"));
    check_inside(d, ilba, ird->size, "initramfs");

    say(TR("%s 를 %s 에 넣습니다\n", "installing %s on %s\n"), s->label, d->dev);
    say(TR("  1. 커널 %zu KiB, initramfs %zu KiB를 섹터 %llu에 씁니다%s\n",
           "  1. writing the kernel (%zu KiB) and initramfs (%zu KiB) at sector %llu%s\n"),
        ki.size / 1024, ird->size / 1024, (unsigned long long)at,
        new_part ? TR(" (디스크 끝의 새 부트 파티션 4)", " (a new boot partition 4 at the end of the disk)") : "");
    write_verified(d, kbytes, ki.size, klba, TR("커널", "the kernel"));
    write_verified(d, ird->data, ird->size, ilba, "initramfs");
    stop_here("data");

    say("%s", TR("  2. UEFI 로더\n", "  2. the UEFI loader\n"));
    update_efi(d, &s->it[IT_EFI]);
    stop_here("efi");

    /* the new menu: the new kernel, then the way back */
    struct entry ne = { 0 };
    ne.kernel_lba = klba;
    ne.kernel_bytes = (uint32_t)ki.size;
    ne.load_addr = ki.load_addr;
    ne.bss_end = ki.bss_end;
    ne.entry = ki.entry;
    ne.initrd_lba = ilba;
    ne.initrd_bytes = (uint32_t)ird->size;
    ne.kernel_crc = kcrc;
    ne.initrd_crc = icrc;
    for (uint32_t i = 0; i < d->n; i++)
        if (d->e[i].serial >= ne.serial) ne.serial = d->e[i].serial + 1;
    if (!ne.serial) ne.serial = 1;
    snprintf(ne.name, sizeof ne.name, "%s", s->label[0] ? s->label : "Ditto");
    snprintf(ne.cmdline, sizeof ne.cmdline, "%s", d->e[d->def].cmdline);
    struct entry back = d->e[keep];

    uint8_t loader[DITTO_LOADER_SECTORS * SECTOR];
    memset(loader, 0, sizeof loader);
    if (s->it[IT_LOADER].data) memcpy(loader, s->it[IT_LOADER].data, s->it[IT_LOADER].size);
    else memcpy(loader, d->loader, sizeof loader);
    memset(loader + DITTO_HDR_TIMEOUT, 0, DITTO_HDR_ENTRIES + DITTO_ENTRY_SIZE * DITTO_MAX_ENTRIES - DITTO_HDR_TIMEOUT);
    put32(loader + DITTO_HDR_TIMEOUT, d->timeout ? d->timeout : 3);
    put32(loader + DITTO_HDR_COUNT, 2);
    put32(loader + DITTO_HDR_DEFAULT, 0);
    entry_to(&ne, loader + DITTO_HDR_ENTRIES);
    entry_to(&back, loader + DITTO_HDR_ENTRIES + DITTO_ENTRY_SIZE);
    uint64_t other = d->base + (d->v2 && d->active == d->base + DITTO_LOADER_B ? DITTO_LOADER_A : DITTO_LOADER_B);
    check_inside(d, other, sizeof loader, TR("부트로더", "the loader"));
    check_inside(d, d->base, SECTOR, TR("부트 파티션의 첫 섹터", "the boot partition's first sector"));
    say(TR("  3. 부트로더의 다른 벌(섹터 %llu)에 새 메뉴를 씁니다: 1. %s  2. %s\n",
           "  3. writing the new menu into the other loader copy (sector %llu): 1. %s  2. %s\n"),
        (unsigned long long)other, ne.name, back.name);
    write_verified(d, loader, sizeof loader, other, TR("부트로더", "the loader"));
    stop_here("loader");

    /* the switch: sector 0, one write */
    if (s->it[IT_MBR].data) {
        memset(mbr, 0, DITTO_MBR_DAP);
        memcpy(mbr, s->it[IT_MBR].data, s->it[IT_MBR].size);
    }
    uint8_t *dap = mbr + DITTO_MBR_DAP;
    memset(dap, 0, DITTO_MBR_CODE_END - DITTO_MBR_DAP);
    dap[0] = 16;
    dap[2] = DITTO_LOADER_SECTORS;
    dap[4] = 0x00, dap[5] = 0x80;       /* offset 0x8000, segment 0 */
    put64(mbr + DITTO_MBR_LOADER_LBA, other);
    memcpy(mbr + DITTO_MBR_MAGIC, "DTMB", 4);
    if (d->gpt) {
        say(TR("  4. 부트 파티션의 첫 섹터(%llu)를 바꿔 새 메뉴로 넘어갑니다\n",
               "  4. switching the boot partition's first sector (%llu) to the new menu\n"),
            (unsigned long long)d->base);
        write_verified(d, mbr, SECTOR, d->base, TR("부트 파티션의 첫 섹터", "the boot partition's first sector"));
    } else {
        say("%s", TR("  4. 0번 섹터를 바꿔 새 메뉴로 넘어갑니다\n", "  4. switching sector 0 to the new menu\n"));
        write_verified(d, mbr, SECTOR, 0, TR("0번 섹터", "sector 0"));
    }
    sync();
    say(TR("끝났습니다. 다음에 켜면 %s 로 켜집니다. 안 되면 부트 메뉴에서 2를 누르면 %s 로 켜집니다\n",
           "done: the next boot starts %s; if it fails, press 2 in the boot menu for %s\n"),
        ne.name, back.name);
    return 0;
}

#include "install.h"
#include "bundle.h"

static void usage(void)
{
    fprintf(stderr, "%s", TR("쓰는 법: sudo ditto update [--later|--reboot] [--force]   새 판을 찾아(USB, 업데이트 서버) 넣기\n"
                             "         ditto update --find                  찾아서 확인만\n"
                             "         ditto update [--disk 장치] [파일|폴더]\n"
                             "         ditto update --list [--disk 장치]\n"
                             "         ditto update --check 파일|폴더\n",
                             "usage: sudo ditto update [--later|--reboot] [--force]   find a new Ditto (USB, update server) and install it\n"
                             "       ditto update --find                  find and check only\n"
                             "       ditto update [--disk DEV] [FILE|FOLDER]\n"
                             "       ditto update --list [--disk DEV]\n"
                             "       ditto update --check FILE|FOLDER\n"));
    exit(2);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 2 && !strcmp(argv[1], "install")) return install_main(argc, argv);
    if (argc < 2 || strcmp(argv[1], "update")) {
        if (argc >= 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) usage();
        fprintf(stderr, "%s", TR("ditto: 명령: update, install (ditto update --help)\n", "ditto: commands: update, install (ditto update --help)\n"));
        return 2;
    }
    const char *dev = NULL, *src = NULL;
    bool do_list = false, check = false, find = false, force = false;
    int then = ASK;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--disk") && i + 1 < argc) dev = argv[++i];
        else if (!strcmp(argv[i], "--find")) find = true;
        else if (!strcmp(argv[i], "--force")) force = true;
        else if (!strcmp(argv[i], "--later")) then = LATER;
        else if (!strcmp(argv[i], "--reboot")) then = REBOOT;
        else if (!strcmp(argv[i], "--list")) do_list = true;
        else if (!strcmp(argv[i], "--check")) check = true;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) usage();
        else if (argv[i][0] == '-') usage();
        else if (!src) src = argv[i];
        else usage();
    }
    char disk[64];
    if (check) {
        if (!src) usage();
        struct source s;
        load_source(src, NULL, &s);
        say(TR("%s: %s, 모두 맞습니다\n", "%s: %s, all checks pass\n"), src, s.label);
        for (int k = 0; k < IT_COUNT; k++)
            if (s.it[k].data) {
                char h[65];
                hex(s.it[k].sha, h);
                say("  %-7s %8zu KiB  %s\n", item_names[k], s.it[k].size / 1024, h);
            }
        return 0;
    }
    /* finding one: what goes wrong from here on is kept for Settings too */
    if (!src && !do_list && geteuid() == 0) st.on = true;
    if (dev) snprintf(disk, sizeof disk, "%s", dev);
    else root_disk(disk, sizeof disk);
    struct disk d;
    if (do_list) {
        open_disk(&d, disk, false);
        list(&d);
        return 0;
    }
    if (!src) {
        if (geteuid() != 0) fail("%s", TR("관리자만 할 수 있습니다: sudo ditto update", "must be root: sudo ditto update"));
        return update_find(disk, find, force, then);
    }
    if (geteuid() != 0) fail("%s", TR("관리자만 할 수 있습니다: sudo ditto update", "must be root: sudo ditto update"));
    struct source s;
    load_source(src, disk, &s);
    say(TR("%s: %s (SHA-256 모두 맞음)\n", "%s: %s (every SHA-256 matches)\n"), s.where, s.label);
    open_disk(&d, disk, true);
    update(&d, &s);
    return 0;
}
