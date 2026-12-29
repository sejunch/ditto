/*
 * efi.c: Ditto's UEFI boot loader, BOOTX64.EFI.
 *
 * PCs made since about 2020 often boot only through UEFI, with no BIOS
 * ("CSM") left for boot/mbr.S and boot/loader.S.  This program is what
 * such a PC starts from the disk's EFI system partition, and it ends the
 * same way loader.S does: the kernel at its Multiboot address, entered
 * in 32-bit protected mode with a Multiboot information block, so the
 * kernel cannot tell which loader started it.
 *
 * From the partition it was loaded from it reads
 *
 *   \DITTO\DITTO.CFG     cmdline=... and timeout=... lines
 *   \DITTO\DITTO.BIN     the kernel
 *   \DITTO\INITRD.CPI    the initramfs
 *
 * (on a GPT disk Ditto was installed on, \EFI\Ditto\DITTO.CFG, whose
 * bootpart= names the partition with the boot menu; see bootfmt.h)
 * then waits a moment for a key (E edits the command line, Enter boots at
 * once), picks a graphics mode through the Graphics Output Protocol
 * (fb=WxH on the command line, 1024x768 if the screen has it, else what
 * it shows now), tells the kernel where the ACPI tables are
 * (acpi_rsdp=, since there is no BIOS area to search), where the runtime
 * services are (efi_rt=, a page of runtime memory naming the system table
 * and the runtime regions, for the firmware's variables in
 * kernel/core/efi.c), turns UEFI's
 * memory map into a Multiboot one, leaves boot services, and jumps
 * through boot/efitramp.S, which drops from long mode to protected mode.
 *
 * The kernel wants its bytes at 1 MiB.  Where the firmware already uses
 * that memory for its own boot-time data, which is free again once boot
 * services end, the kernel waits in a buffer and the trampoline copies
 * it into place on the way out.
 *
 * Built with clang for the Windows target (UEFI programs are PE files
 * with the Microsoft calling convention) and linked by lld-link; no EDK
 * or gnu-efi headers, only the few tables this needs, below.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "bootfmt.h"

/* ---- the parts of UEFI this uses ---- */

typedef uint64_t efi_status;
typedef void *efi_handle;
typedef uint16_t char16;
#define EFIAPI __attribute__((ms_abi))
#define EFI_ERROR(s) ((int64_t)(s) < 0)
#define EFI_SUCCESS 0
#define EFI_BUFFER_TOO_SMALL (0x8000000000000005ull)

typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } efi_guid;

struct table_header { uint64_t signature; uint32_t revision, size, crc, reserved; };

struct input_key { uint16_t scan; char16 ch; };
struct text_in {
    efi_status (EFIAPI *reset)(struct text_in *, bool);
    efi_status (EFIAPI *read_key)(struct text_in *, struct input_key *);
    void *wait_for_key;
};
struct text_out {
    efi_status (EFIAPI *reset)(struct text_out *, bool);
    efi_status (EFIAPI *output_string)(struct text_out *, const char16 *);
    void *test_string, *query_mode, *set_mode, *set_attribute;
    efi_status (EFIAPI *clear_screen)(struct text_out *);
    void *set_cursor, *enable_cursor, *mode;
};

struct memory_descriptor {
    uint32_t type, pad;
    uint64_t phys, virt, pages, attr;
};
enum {
    ALLOC_ANY = 0, ALLOC_MAX = 1, ALLOC_AT = 2,
    MEM_RESERVED = 0, MEM_LOADER_CODE, MEM_LOADER_DATA, MEM_BS_CODE, MEM_BS_DATA,
    MEM_RT_CODE, MEM_RT_DATA, MEM_CONVENTIONAL, MEM_UNUSABLE, MEM_ACPI_RECLAIM,
    MEM_ACPI_NVS, MEM_MMIO, MEM_MMIO_PORT, MEM_PAL, MEM_PERSISTENT,
};

struct boot_services {
    struct table_header hdr;
    void *raise_tpl, *restore_tpl;
    efi_status (EFIAPI *allocate_pages)(int type, int mem, uint64_t pages, uint64_t *addr);
    efi_status (EFIAPI *free_pages)(uint64_t addr, uint64_t pages);
    efi_status (EFIAPI *get_memory_map)(uint64_t *size, struct memory_descriptor *map, uint64_t *key,
                                        uint64_t *desc_size, uint32_t *desc_version);
    efi_status (EFIAPI *allocate_pool)(int mem, uint64_t size, void **buf);
    efi_status (EFIAPI *free_pool)(void *buf);
    void *create_event, *set_timer, *wait_for_event, *signal_event, *close_event, *check_event;
    void *install_protocol, *reinstall_protocol, *uninstall_protocol;
    efi_status (EFIAPI *handle_protocol)(efi_handle, const efi_guid *, void **);
    void *reserved, *register_protocol_notify, *locate_handle, *locate_device_path,
         *install_configuration_table;
    void *load_image, *start_image, *exit, *unload_image;
    efi_status (EFIAPI *exit_boot_services)(efi_handle, uint64_t key);
    void *get_next_monotonic_count;
    efi_status (EFIAPI *stall)(uint64_t us);
    efi_status (EFIAPI *set_watchdog_timer)(uint64_t timeout, uint64_t code, uint64_t size, char16 *data);
    void *connect_controller, *disconnect_controller;
    void *open_protocol, *close_protocol, *open_protocol_information;
    void *protocols_per_handle;
    efi_status (EFIAPI *locate_handle_buffer)(int type, const efi_guid *, void *key, uint64_t *n, efi_handle **buf);
    efi_status (EFIAPI *locate_protocol)(const efi_guid *, void *registration, void **);
};

struct config_table { efi_guid guid; void *table; };

struct system_table {
    struct table_header hdr;
    char16 *vendor;
    uint32_t revision;
    efi_handle con_in_handle;
    struct text_in *con_in;
    efi_handle con_out_handle;
    struct text_out *con_out;
    efi_handle stderr_handle;
    struct text_out *stderr;
    void *runtime;
    struct boot_services *boot;
    uint64_t n_tables;
    struct config_table *tables;
};

struct loaded_image {
    uint32_t revision;
    efi_handle parent;
    struct system_table *system;
    efi_handle device;
    void *file_path, *reserved;
    uint32_t options_size;
    void *options;
    void *base;
    uint64_t size;
};

struct file {
    uint64_t revision;
    efi_status (EFIAPI *open)(struct file *, struct file **, const char16 *name, uint64_t mode, uint64_t attr);
    efi_status (EFIAPI *close)(struct file *);
    void *del;
    efi_status (EFIAPI *read)(struct file *, uint64_t *size, void *buf);
    void *write;
    efi_status (EFIAPI *get_position)(struct file *, uint64_t *pos);
    efi_status (EFIAPI *set_position)(struct file *, uint64_t pos);
};
struct simple_fs {
    uint64_t revision;
    efi_status (EFIAPI *open_volume)(struct simple_fs *, struct file **root);
};

struct gop_mode_info {
    uint32_t version, width, height, pixel_format;
    uint32_t mask_red, mask_green, mask_blue, mask_reserved;
    uint32_t pixels_per_line;
};
struct gop_mode {
    uint32_t max_mode, mode;
    struct gop_mode_info *info;
    uint64_t info_size;
    uint64_t fb_base, fb_size;
};
struct gop {
    efi_status (EFIAPI *query_mode)(struct gop *, uint32_t mode, uint64_t *size, struct gop_mode_info **info);
    efi_status (EFIAPI *set_mode)(struct gop *, uint32_t mode);
    void *blt;
    struct gop_mode *mode;
};
enum { PIXEL_RGBX, PIXEL_BGRX, PIXEL_MASK, PIXEL_BLT_ONLY };

struct block_media {
    uint32_t media_id;
    uint8_t removable, present, logical_partition, read_only, write_caching;
    uint32_t block_size, io_align;
    uint64_t last_block;
};
struct block_io {
    uint64_t revision;
    struct block_media *media;
    void *reset;
    efi_status (EFIAPI *read_blocks)(struct block_io *, uint32_t media_id, uint64_t lba, uint64_t size, void *buf);
    void *write_blocks, *flush_blocks;
};
struct device_path { uint8_t type, subtype, len[2]; };

static const efi_guid LOADED_IMAGE_GUID = { 0x5B1B31A1, 0x9562, 0x11d2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const efi_guid SIMPLE_FS_GUID = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const efi_guid GOP_GUID = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static const efi_guid ACPI2_GUID = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
static const efi_guid ACPI1_GUID = { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
static const efi_guid BLOCK_IO_GUID = { 0x964e5b21, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const efi_guid DEVICE_PATH_GUID = { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };

/* ---- Multiboot, as the kernel reads it (kernel/include/kernel/multiboot.h) ---- */

struct mb_info {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline, mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr, drives_length, drives_addr, config_table;
    uint32_t boot_loader_name, apm_table, vbe_control_info, vbe_mode_info;
    uint16_t vbe_mode, vbe_seg, vbe_off, vbe_len;
    uint64_t fb_addr;
    uint32_t fb_pitch, fb_width, fb_height;
    uint8_t fb_bpp, fb_type;
    uint8_t red_pos, red_size, green_pos, green_size, blue_pos, blue_size;
} __attribute__((packed));
struct mb_mmap { uint32_t size; uint64_t addr, len; uint32_t type; } __attribute__((packed));
struct mb_module { uint32_t start, end, cmdline, reserved; };

#define MB_HEADER_MAGIC 0x1BADB002
#define MB_BOOT_MAGIC   0x2BADB002
#define MB_AOUT         (1u << 16)
#define MBI_MEMORY      (1u << 0)
#define MBI_CMDLINE     (1u << 2)
#define MBI_MODS        (1u << 3)
#define MBI_MMAP        (1u << 6)
#define MBI_LOADER_NAME (1u << 9)
#define MBI_FB          (1u << 12)
#define MAX_MMAP        64

/* What efitramp.S needs, at the start of its page. */
struct tramp_args {
    uint64_t src, dst, len, zero_len;
    uint32_t mbi, entry;
    uint64_t gdt[3];
};
extern const char efi_tramp_start[], efi_tramp_end[];

/* ---- small helpers ---- */

static struct system_table *ST;
static struct boot_services *BS;

void *memset(void *d, int c, size_t n)
{
    uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *p = d;
    const uint8_t *q = s;
    while (n--) *p++ = *q++;
    return d;
}

static size_t slen(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static bool starts(const char *s, const char *p)
{
    while (*p)
        if (*s++ != *p++) return false;
    return true;
}

static bool guid_eq(const efi_guid *a, const efi_guid *b)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (int i = 0; i < 16; i++)
        if (x[i] != y[i]) return false;
    return true;
}

/* Print ASCII (the firmware's font rarely has Hangul). */
static void print(const char *s)
{
    char16 buf[128];
    size_t n = 0;
    for (; *s; s++) {
        if (*s == '\n') buf[n++] = '\r';
        buf[n++] = (uint8_t)*s;
        if (n >= 120) {
            buf[n] = 0;
            ST->con_out->output_string(ST->con_out, buf);
            n = 0;
        }
    }
    buf[n] = 0;
    ST->con_out->output_string(ST->con_out, buf);
}

static char *fmt_u(char *p, uint64_t v, int base)
{
    char t[24];
    int n = 0;
    do {
        t[n++] = "0123456789abcdef"[v % (uint64_t)base];
        v /= (uint64_t)base;
    } while (v);
    while (n) *p++ = t[--n];
    *p = 0;
    return p;
}

static void print_u(uint64_t v)
{
    char b[24];
    fmt_u(b, v, 10);
    print(b);
}

static void print_hex(uint64_t v)
{
    char b[24] = "0x";
    fmt_u(b + 2, v, 16);
    print(b);
}

static void fail(const char *what, efi_status st)
{
    print("\nDitto: ");
    print(what);
    if (st) {
        print(" (EFI status ");
        print_hex(st);
        print(")");
    }
    print("\nPress a key to return to the firmware.\n");
    struct input_key k;
    while (ST->con_in->read_key(ST->con_in, &k) != EFI_SUCCESS) BS->stall(10000);
}

/* Pages below 1 GiB: the kernel takes 32-bit addresses, and until it has
 * built its own page tables it can see only the first gigabyte. */
static void *low_pages_typed(uint64_t bytes, int type)
{
    uint64_t addr = 0x3FFFFFFFull;
    uint64_t pages = (bytes + 4095) / 4096;
    if (EFI_ERROR(BS->allocate_pages(ALLOC_MAX, type, pages, &addr))) return NULL;
    memset((void *)addr, 0, pages * 4096);
    return (void *)addr;
}

static void *low_pages(uint64_t bytes)
{
    return low_pages_typed(bytes, MEM_LOADER_DATA);
}

/* ---- files ---- */

static struct file *root;

/* The first bytes of a file, for its header. */
static bool read_head(const char16 *name, void *buf, uint64_t *size)
{
    struct file *f;
    if (EFI_ERROR(root->open(root, &f, name, 1, 0))) return false;
    efi_status st = f->read(f, size, buf);
    f->close(f);
    return !EFI_ERROR(st);
}

/* Read a whole file into pages below 1 GiB. */
static void *read_file(const char16 *name, uint64_t *size)
{
    struct file *f;
    efi_status st = root->open(root, &f, name, 1 /* read */, 0);
    if (EFI_ERROR(st)) return NULL;
    uint64_t len = 0;
    f->set_position(f, ~0ull);
    f->get_position(f, &len);
    f->set_position(f, 0);
    void *buf = low_pages(len + 1);
    if (buf) {
        uint64_t got = len;
        st = f->read(f, &got, buf);
        if (EFI_ERROR(st) || got != len) buf = NULL;
    }
    f->close(f);
    *size = len;
    return buf;
}

/* ---- the configuration and the command line ---- */

#define CMDLINE_MAX 512
static char cmdline[CMDLINE_MAX];
static int timeout = 3;

static bool hexval(char c, uint8_t *v)
{
    if (c >= '0' && c <= '9') *v = (uint8_t)(c - '0');
    else if (c >= 'a' && c <= 'f') *v = (uint8_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') *v = (uint8_t)(c - 'A' + 10);
    else return false;
    return true;
}

/* A GUID's text (8-4-4-4-12) as its 16 bytes on the disk: the first three
 * groups are little-endian. */
static bool parse_guid(const char *s, uint8_t out[16])
{
    static const uint8_t order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    int n = 0;
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return false;
            continue;
        }
        uint8_t h, l;
        if (!hexval(s[i], &h) || !hexval(s[i + 1], &l)) return false;
        out[order[n++]] = (uint8_t)(h << 4 | l);
        i++;
    }
    return n == 16;
}

static uint8_t bootpart[16];        /* DITTO.CFG's bootpart=: the GPT partition with the menu */
static bool have_bootpart;

/* \EFI\Ditto\DITTO.CFG on a disk Ditto was installed on (ditto install),
 * \DITTO\DITTO.CFG on Ditto's own disk image. */
static void read_config(void)
{
    uint64_t n;
    char *cfg = read_file(u"\\EFI\\Ditto\\DITTO.CFG", &n);
    if (!cfg) cfg = read_file(u"\\DITTO\\DITTO.CFG", &n);
    if (!cfg) return;
    cfg[n] = 0;
    for (char *line = cfg; *line;) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char save = *end;
        *end = 0;
        if (starts(line, "cmdline=")) {
            size_t k = slen(line + 8);
            if (k >= CMDLINE_MAX) k = CMDLINE_MAX - 1;
            memcpy(cmdline, line + 8, k);
            cmdline[k] = 0;
        } else if (starts(line, "timeout=")) {
            timeout = 0;
            for (char *p = line + 8; *p >= '0' && *p <= '9'; p++) timeout = timeout * 10 + (*p - '0');
        } else if (starts(line, "bootpart=")) {
            have_bootpart = parse_guid(line + 9, bootpart);
        }
        line = save ? end + 1 : end;
    }
}

/* ---- the boot menu on the disk (boot/bootfmt.h) ----
 * The BIOS loader's header: sector 0 names the loader copy in use, whose
 * header lists the kernels with where they lie on the disk.  Read through
 * the firmware's block access to the whole disk the EFI partition is on,
 * so that `ditto update` changes what both loaders boot with one write.
 * Without it (a disk from before, or a firmware that will not tell)
 * the files in \DITTO\ are booted, as before. */

struct menu_entry {
    uint64_t kernel_lba, initrd_lba;
    uint32_t kernel_bytes, load, bss_end, entry, initrd_bytes, kernel_crc, initrd_crc, serial;
    char name[DITTO_E_NAME_MAX];
    char cmdline[DITTO_E_CMDLINE_MAX];
};
static struct block_io *disk;
static struct menu_entry menu[DITTO_MAX_ENTRIES];
static int n_menu, chosen = -1;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static uint32_t crc32(const uint8_t *p, uint64_t n)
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

static uint64_t path_len(const struct device_path *p)
{
    const uint8_t *b = (const uint8_t *)p;
    uint64_t n = 0;
    for (int i = 0; i < 64; i++) {
        const struct device_path *d = (const struct device_path *)(b + n);
        uint16_t l = (uint16_t)(d->len[0] | d->len[1] << 8);
        if (d->type == 0x7F && d->subtype == 0xFF) return n;
        if (l < 4) return 0;
        n += l;
    }
    return 0;
}

/* The whole disk that holds the partition: the block device whose path
 * is the partition's up to its hard-drive node. */
static struct block_io *parent_disk(efi_handle part)
{
    struct device_path *pp;
    if (EFI_ERROR(BS->handle_protocol(part, &DEVICE_PATH_GUID, (void **)&pp))) return NULL;
    const uint8_t *b = (const uint8_t *)pp;
    uint64_t prefix = 0, total = path_len(pp);
    for (uint64_t n = 0; n < total;) {
        const struct device_path *d = (const struct device_path *)(b + n);
        if (d->type == 4 && d->subtype == 1) {
            prefix = n;
            break;
        }
        n += (uint16_t)(d->len[0] | d->len[1] << 8);
    }
    if (!prefix) return NULL;
    efi_handle *hs;
    uint64_t nh;
    if (EFI_ERROR(BS->locate_handle_buffer(2 /* by protocol */, &BLOCK_IO_GUID, NULL, &nh, &hs))) return NULL;
    struct block_io *found = NULL;
    for (uint64_t i = 0; i < nh && !found; i++) {
        struct block_io *bio;
        struct device_path *dp;
        if (EFI_ERROR(BS->handle_protocol(hs[i], &BLOCK_IO_GUID, (void **)&bio))) continue;
        if (bio->media->logical_partition || !bio->media->present || bio->media->block_size != DITTO_SECTOR) continue;
        if (EFI_ERROR(BS->handle_protocol(hs[i], &DEVICE_PATH_GUID, (void **)&dp))) continue;
        if (path_len(dp) != prefix) continue;
        const uint8_t *q = (const uint8_t *)dp;
        bool same = true;
        for (uint64_t k = 0; k < prefix && same; k++) same = q[k] == b[k];
        if (same) found = bio;
    }
    BS->free_pool(hs);
    return found;
}

/* `bytes` from sector `lba` into buf (whole sectors, a mebibyte at a time). */
static bool disk_read(uint64_t lba, uint64_t bytes, void *buf)
{
    uint64_t n = (bytes + DITTO_SECTOR - 1) / DITTO_SECTOR * DITTO_SECTOR;
    for (uint64_t off = 0; off < n;) {
        uint64_t step = n - off > (1u << 20) ? 1u << 20 : n - off;
        if (EFI_ERROR(disk->read_blocks(disk, disk->media->media_id, lba + off / DITTO_SECTOR, step, (uint8_t *)buf + off)))
            return false;
        off += step;
    }
    return true;
}

/* On a GPT disk (Ditto installed beside other systems by ditto install)
 * the same sector 0, loader copies and kernels sit at the start of Ditto's
 * boot partition: the one DITTO.CFG names, else the first of Ditto's boot
 * type.  That partition's first sector goes into b, its LBA into *base. */
static bool find_gpt_menu(uint8_t *b, uint64_t *base)
{
    /* D1770B00-7DA0-4C0F-9E5A-0B0071D0DA01 (user/sbin/gpt.h) */
    static const uint8_t ditto_boot[16] = { 0x00, 0x0B, 0x77, 0xD1, 0xA0, 0x7D, 0x0F, 0x4C,
                                            0x9E, 0x5A, 0x0B, 0x00, 0x71, 0xD0, 0xDA, 0x01 };
    bool protective = false;
    for (int i = 0; i < 4; i++)
        if (b[DITTO_PART_TABLE + 16 * i + 4] == 0xEE) protective = true;
    if (!protective || !disk_read(1, DITTO_SECTOR, b) || !starts((const char *)b, "EFI PART")) return false;
    uint32_t hsize = rd32(b + 12), want = rd32(b + 16);
    if (hsize < 92 || hsize > DITTO_SECTOR) return false;
    b[16] = b[17] = b[18] = b[19] = 0;
    if (crc32(b, hsize) != want) return false;
    uint64_t table = rd64(b + 72);
    uint32_t count = rd32(b + 80), esize = rd32(b + 84);
    if (esize < 128 || esize > DITTO_SECTOR || DITTO_SECTOR % esize || count > 1024) return false;
    uint32_t per = DITTO_SECTOR / esize;
    for (uint32_t i = 0; i < count; i += per) {
        if (!disk_read(table + i / per, DITTO_SECTOR, b)) return false;
        for (uint32_t k = 0; k < per && i + k < count; k++) {
            const uint8_t *e = b + k * esize;
            bool type = true, uuid = true;
            for (int j = 0; j < 16; j++) {
                type = type && e[j] == ditto_boot[j];
                uuid = uuid && e[16 + j] == bootpart[j];
            }
            if (have_bootpart ? !uuid : !type) continue;
            *base = rd64(e + 32);
            return disk_read(*base, DITTO_SECTOR, b);
        }
    }
    return false;
}

static bool read_menu(efi_handle part)
{
    if (!(disk = parent_disk(part))) return false;
    uint8_t *b = low_pages(DITTO_LOADER_SECTORS * DITTO_SECTOR);
    if (!b || !disk_read(0, DITTO_SECTOR, b)) return false;
    uint64_t base = 0;
    if (b[510] != 0x55 || b[511] != 0xAA) return false;
    if (!starts((const char *)b + DITTO_MBR_MAGIC, "DTMB") && !find_gpt_menu(b, &base)) return false;
    if (b[510] != 0x55 || b[511] != 0xAA || !starts((const char *)b + DITTO_MBR_MAGIC, "DTMB")) return false;
    uint64_t lba = rd64(b + DITTO_MBR_LOADER_LBA);
    if (lba != base + DITTO_LOADER_A && lba != base + DITTO_LOADER_B) return false;
    if (!disk_read(lba, DITTO_LOADER_SECTORS * DITTO_SECTOR, b)) return false;
    if (!starts((const char *)b + DITTO_HDR_MAGIC, "DTOLDR02")) return false;
    uint32_t n = rd32(b + DITTO_HDR_COUNT), def = rd32(b + DITTO_HDR_DEFAULT);
    if (n > DITTO_MAX_ENTRIES) n = DITTO_MAX_ENTRIES;
    if (def >= n) def = 0;
    timeout = (int)rd32(b + DITTO_HDR_TIMEOUT);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = b + DITTO_HDR_ENTRIES + i * DITTO_ENTRY_SIZE;
        struct menu_entry *m = &menu[i];
        m->kernel_lba = rd64(e + DITTO_E_KERNEL_LBA);
        m->kernel_bytes = rd32(e + DITTO_E_KERNEL_BYTES);
        m->load = rd32(e + DITTO_E_LOAD_ADDR);
        m->bss_end = rd32(e + DITTO_E_BSS_END);
        m->entry = rd32(e + DITTO_E_ENTRY);
        m->initrd_lba = rd64(e + DITTO_E_INITRD_LBA);
        m->initrd_bytes = rd32(e + DITTO_E_INITRD_BYTES);
        m->kernel_crc = rd32(e + DITTO_E_KERNEL_CRC);
        m->initrd_crc = rd32(e + DITTO_E_INITRD_CRC);
        m->serial = rd32(e + DITTO_E_SERIAL);
        memcpy(m->name, e + DITTO_E_NAME, DITTO_E_NAME_MAX);
        m->name[DITTO_E_NAME_MAX - 1] = 0;
        memcpy(m->cmdline, e + DITTO_E_CMDLINE, DITTO_E_CMDLINE_MAX);
        m->cmdline[DITTO_E_CMDLINE_MAX - 1] = 0;
    }
    n_menu = (int)n;
    if (!n_menu) return false;
    chosen = (int)def;
    return true;
}

static void choose_entry(int i)
{
    chosen = i;
    size_t k = slen(menu[i].cmdline);
    memcpy(cmdline, menu[i].cmdline, k + 1);
}

/* Wait up to timeout seconds; E edits the line, a digit boots that kernel
 * of the menu, any other key boots. */
static void maybe_edit(void)
{
    struct input_key k;
    bool edit = false;
    if (n_menu) {
        choose_entry(chosen);
        for (int i = 0; i < n_menu; i++) {
            char num[4] = { ' ', ' ', (char)('1' + i), 0 };
            print(num);
            print(". ");
            print(menu[i].name);
            if (i == chosen) print("   (default)");
            print("\n");
        }
    }
    for (int t = timeout * 100; t > 0; t--) {
        if (t % 100 == 0) {
            if (n_menu > 1) {
                char last[2] = { (char)('0' + n_menu), 0 };
                print("\rPress 1-");
                print(last);
                print(" to choose, E to edit the command line, Enter to boot: ");
            } else {
                print("\rPress E to edit the command line, Enter to boot: ");
            }
            print_u((uint64_t)t / 100);
            print(" ");
        }
        if (ST->con_in->read_key(ST->con_in, &k) == EFI_SUCCESS) {
            edit = k.ch == 'e' || k.ch == 'E';
            if (k.ch >= '1' && k.ch < '1' + n_menu) {
                choose_entry(k.ch - '1');
                print("\nBooting entry ");
                print_u((uint64_t)chosen + 1);
            }
            break;
        }
        BS->stall(10000);
    }
    print("\n");
    if (!edit) return;
    print("Command line (Enter boots, Backspace erases):\n> ");
    print(cmdline);
    size_t n = slen(cmdline);
    for (;;) {
        if (ST->con_in->read_key(ST->con_in, &k) != EFI_SUCCESS) {
            BS->stall(10000);
            continue;
        }
        if (k.ch == '\r' || k.ch == '\n') break;
        if (k.ch == 8 || k.ch == 127) {
            if (n) {
                cmdline[--n] = 0;
                print("\b \b");
            }
        } else if (k.ch >= 32 && k.ch < 127 && n + 1 < CMDLINE_MAX) {
            cmdline[n++] = (char)k.ch;
            cmdline[n] = 0;
            char s[2] = { (char)k.ch, 0 };
            print(s);
        }
    }
    print("\n");
}

static void append(const char *s)
{
    size_t n = slen(cmdline);
    if (!n) s++;                /* no leading space on an empty line */
    size_t k = slen(s);
    if (n + k + 1 >= CMDLINE_MAX) return;
    memcpy(cmdline + n, s, k + 1);
}

/* fb=WxH in the command line; false if absent. */
static bool fb_wanted(uint32_t *w, uint32_t *h)
{
    for (const char *p = cmdline; *p; p++) {
        if ((p == cmdline || p[-1] == ' ') && starts(p, "fb=")) {
            uint32_t a = 0, b = 0;
            p += 3;
            while (*p >= '0' && *p <= '9') a = a * 10 + (uint32_t)(*p++ - '0');
            if (*p++ != 'x') return false;
            while (*p >= '0' && *p <= '9') b = b * 10 + (uint32_t)(*p++ - '0');
            *w = a;
            *h = b;
            return a && b;
        }
    }
    return false;
}

/* ---- the screen ---- */

static int mask_pos(uint32_t m)
{
    int p = 0;
    if (!m) return 0;
    while (!(m & 1)) { m >>= 1; p++; }
    return p;
}

static int mask_size(uint32_t m)
{
    int n = 0;
    while (m) { n += (int)(m & 1); m >>= 1; }
    return n;
}

static void setup_screen(struct mb_info *mbi)
{
    struct gop *g;
    if (EFI_ERROR(BS->locate_protocol(&GOP_GUID, NULL, (void **)&g)) || !g->mode) {
        print("No graphics output: the kernel will have only the serial console.\n");
        return;
    }
    uint32_t w = 1024, h = 768;
    bool asked = fb_wanted(&w, &h);
    int pick = -1;
    for (uint32_t m = 0; m < g->mode->max_mode; m++) {
        uint64_t sz;
        struct gop_mode_info *info;
        if (EFI_ERROR(g->query_mode(g, m, &sz, &info))) continue;
        if (info->pixel_format == PIXEL_BLT_ONLY) continue;
        if (info->width == w && info->height == h) { pick = (int)m; break; }
    }
    if (pick >= 0 && (uint32_t)pick != g->mode->mode) {
        if (EFI_ERROR(g->set_mode(g, (uint32_t)pick))) pick = -1;
    } else if (pick < 0 && asked) {
        print("fb=");
        print_u(w);
        print("x");
        print_u(h);
        print(": no such mode, keeping the current one.\n");
    }
    struct gop_mode_info *info = g->mode->info;
    if (info->pixel_format == PIXEL_BLT_ONLY) {
        print("The screen has no framebuffer: the kernel will have only the serial console.\n");
        return;
    }
    mbi->flags |= MBI_FB;
    mbi->fb_addr = g->mode->fb_base;
    mbi->fb_width = info->width;
    mbi->fb_height = info->height;
    mbi->fb_pitch = info->pixels_per_line * 4;
    mbi->fb_bpp = 32;
    mbi->fb_type = 1;
    uint32_t r = 0x000000FF, gr = 0x0000FF00, b = 0x00FF0000;
    if (info->pixel_format == PIXEL_BGRX) { r = 0x00FF0000; b = 0x000000FF; }
    if (info->pixel_format == PIXEL_MASK) { r = info->mask_red; gr = info->mask_green; b = info->mask_blue; }
    mbi->red_pos = (uint8_t)mask_pos(r);
    mbi->red_size = (uint8_t)mask_size(r);
    mbi->green_pos = (uint8_t)mask_pos(gr);
    mbi->green_size = (uint8_t)mask_size(gr);
    mbi->blue_pos = (uint8_t)mask_pos(b);
    mbi->blue_size = (uint8_t)mask_size(b);
}

/* ---- the memory map ---- */

static uint32_t mb_type(uint32_t t)
{
    switch (t) {
    case MEM_LOADER_CODE: case MEM_LOADER_DATA: case MEM_BS_CODE: case MEM_BS_DATA:
    case MEM_CONVENTIONAL:
        return 1;
    case MEM_ACPI_RECLAIM: return 3;
    case MEM_ACPI_NVS: return 4;
    case MEM_UNUSABLE: return 5;
    default: return 2;
    }
}

/* The page the kernel finds through efi_rt=: "DTEFIRT1", the system
 * table, the descriptor size and count, then every descriptor of a
 * region runtime services use (EFI_MEMORY_RUNTIME).  Writing it does not
 * change the memory map. */
static void runtime_page(uint8_t *p, const uint8_t *map, uint64_t size, uint64_t dsz)
{
    memcpy(p, "DTEFIRT1", 8);
    *(uint64_t *)(p + 8) = (uint64_t)ST;
    *(uint32_t *)(p + 16) = (uint32_t)dsz;
    uint32_t n = 0;
    for (uint64_t off = 0; off < size && 24 + (n + 1) * dsz <= 4096; off += dsz) {
        const struct memory_descriptor *d = (const void *)(map + off);
        if (!(d->attr & (1ull << 63))) continue;
        memcpy(p + 24 + n * dsz, d, dsz);
        n++;
    }
    *(uint32_t *)(p + 20) = n;
}

/* Is [a, b) free once boot services are gone? */
static bool free_after_exit(const uint8_t *map, uint64_t size, uint64_t dsz, uint64_t a, uint64_t b)
{
    uint64_t covered = 0;
    for (uint64_t off = 0; off < size; off += dsz) {
        const struct memory_descriptor *d = (const void *)(map + off);
        uint64_t s = d->phys, e = d->phys + d->pages * 4096;
        if (e <= a || s >= b) continue;
        if (mb_type(d->type) != 1) return false;
        covered += (e < b ? e : b) - (s > a ? s : a);
    }
    return covered == b - a;
}

/* UEFI's map, sorted and merged into Multiboot entries.  No firmware calls:
 * this runs after ExitBootServices. */
static uint32_t build_mmap(const uint8_t *map, uint64_t size, uint64_t dsz, struct mb_mmap *out,
                           uint32_t *lower, uint32_t *upper)
{
    int n = 0;
    /* the firmware's map is nearly always sorted; insertion keeps it so */
    for (uint64_t off = 0; off < size; off += dsz) {
        const struct memory_descriptor *d = (const void *)(map + off);
        uint64_t a = d->phys, len = d->pages * 4096;
        uint32_t t = mb_type(d->type);
        if (!len) continue;
        int i = n;
        while (i > 0 && out[i - 1].addr > a) i--;
        if (i > 0 && out[i - 1].type == t && out[i - 1].addr + out[i - 1].len == a) {
            out[i - 1].len += len;
            continue;
        }
        if (n >= MAX_MMAP) continue;    /* the kernel keeps no more */
        for (int k = n; k > i; k--) out[k] = out[k - 1];
        out[i] = (struct mb_mmap){ 20, a, len, t };
        n++;
    }
    /* merge neighbours that met after sorting */
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && out[m - 1].type == out[i].type && out[m - 1].addr + out[m - 1].len == out[i].addr)
            out[m - 1].len += out[i].len;
        else
            out[m++] = out[i];
    }
    *lower = *upper = 0;
    for (int i = 0; i < m; i++) {
        if (out[i].type != 1) continue;
        if (out[i].addr == 0) *lower = (uint32_t)((out[i].len > 0xA0000 ? 0xA0000 : out[i].len) / 1024);
        if (out[i].addr <= 0x100000 && out[i].addr + out[i].len > 0x100000) {
            uint64_t up = out[i].addr + out[i].len - 0x100000;
            if (up > 0xFFFFFFFFull) up = 0xFFFFFFFFull;
            *upper = (uint32_t)(up / 1024);
        }
    }
    return (uint32_t)m;
}

/* ---- the kernel ---- */

struct kernel {
    uint32_t load, load_end, bss_end, entry;
    uint64_t start;             /* where load_addr's byte is in the file */
};

/* The Multiboot header in the file's first 8 KiB; load_end 0 means "to
 * the end of the file", which the caller settles once it knows the size. */
static bool parse_kernel(const uint8_t *f, uint64_t size, struct kernel *k)
{
    for (uint64_t off = 0; off + 32 <= size && off < 8192; off += 4) {
        const uint32_t *h = (const uint32_t *)(f + off);
        if (h[0] != MB_HEADER_MAGIC || h[0] + h[1] + h[2] != 0) continue;
        if (!(h[1] & MB_AOUT)) return false;
        uint32_t header_addr = h[3];
        if (header_addr < h[4] || header_addr - h[4] > off) return false;
        k->load = h[4];
        k->load_end = h[5];
        k->bss_end = h[6];
        k->entry = h[7];
        k->start = off - (header_addr - h[4]);
        return true;
    }
    return false;
}

/* Take the kernel's place before anything else can land there: all of it
 * at once if the firmware has nothing there, else every free page of it,
 * so that no buffer of ours sits where the kernel will be copied.  False
 * when part of it is the firmware's: the copy then waits for the way out. */
static bool claim(uint64_t at, uint64_t pages)
{
    uint64_t a = at;
    if (!EFI_ERROR(BS->allocate_pages(ALLOC_AT, MEM_LOADER_DATA, pages, &a))) return true;
    for (uint64_t i = 0; i < pages; i++) {
        a = at + i * 4096;
        BS->allocate_pages(ALLOC_AT, MEM_LOADER_DATA, 1, &a);
    }
    return false;
}

/* ---- the program ---- */

efi_status EFIAPI efi_main(efi_handle image, struct system_table *st)
{
    ST = st;
    BS = st->boot;
    BS->set_watchdog_timer(0, 0, 0, NULL);
    print("\nDitto UEFI boot loader\n");

    struct loaded_image *li;
    struct simple_fs *fs;
    efi_status s = BS->handle_protocol(image, &LOADED_IMAGE_GUID, (void **)&li);
    if (EFI_ERROR(s)) { fail("cannot find where this program was loaded from", s); return s; }
    s = BS->handle_protocol(li->device, &SIMPLE_FS_GUID, (void **)&fs);
    if (EFI_ERROR(s)) { fail("cannot read the boot partition", s); return s; }
    s = fs->open_volume(fs, &root);
    if (EFI_ERROR(s)) { fail("cannot open the boot partition", s); return s; }

    read_config();
    bool have_menu = read_menu(li->device);
    maybe_edit();

    struct kernel k;
    uint8_t *kfile = NULL;
    void *initrd = NULL;
    uint64_t ksize = 0, isize = 0, at = 0, end = 0, pages = 0;
    bool later = false, claimed = false;

    /* the chosen kernel of the disk's menu; if its bytes are damaged, the
       others in turn, and last the files in \DITTO\ */
    for (int tries = 0; have_menu && tries < n_menu && !kfile; tries++) {
        int i = (chosen + tries) % n_menu;
        const struct menu_entry *m = &menu[i];
        if (tries) choose_entry(i);
        print("Loading entry ");
        print_u((uint64_t)i + 1);
        print(" (");
        print(m->name);
        print("): the kernel ... ");
        k.load = m->load;
        k.load_end = m->load + m->kernel_bytes;
        k.bss_end = m->bss_end > k.load_end ? m->bss_end : k.load_end;
        k.entry = m->entry;
        k.start = 0;
        if (!claimed) {
            at = k.load & ~0xFFFull;
            end = k.bss_end;
            pages = (end - at + 4095) / 4096;
            later = !claim(at, pages);
            claimed = true;
        } else if ((k.load & ~0xFFFull) != at || k.bss_end > end) {
            at = k.load & ~0xFFFull;
            end = k.bss_end;
            pages = (end - at + 4095) / 4096;
            later = true;
        }
        uint8_t *kb = low_pages(m->kernel_bytes + DITTO_SECTOR);
        uint8_t *ib = m->initrd_bytes ? low_pages(m->initrd_bytes + DITTO_SECTOR) : NULL;
        if (!kb || (m->initrd_bytes && !ib)) { fail("out of memory", 0); return 1; }
        if (!disk_read(m->kernel_lba, m->kernel_bytes, kb) || crc32(kb, m->kernel_bytes) != m->kernel_crc) {
            print("damaged (its CRC-32 does not match)\n");
            continue;
        }
        print_u(m->kernel_bytes / 1024);
        print(" KiB, the initramfs ... ");
        if (ib && (!disk_read(m->initrd_lba, m->initrd_bytes, ib) || crc32(ib, m->initrd_bytes) != m->initrd_crc)) {
            print("damaged (its CRC-32 does not match)\n");
            continue;
        }
        print_u(m->initrd_bytes / 1024);
        print(" KiB\n");
        kfile = kb;
        ksize = m->kernel_bytes;
        initrd = ib;
        isize = m->initrd_bytes;
        char b[32] = " ditto.boot=";
        fmt_u(b + 12, m->serial, 10);
        append(b);
    }

    if (!kfile) {
        if (have_menu) print("No kernel of the disk's menu could be read; booting \\DITTO\\ instead\n");
        /* the kernel's header first, so its place is ours before any buffer */
        static uint8_t head[8192];
        uint64_t hsize = sizeof head;
        if (!read_head(u"\\DITTO\\DITTO.BIN", head, &hsize)) { fail("\\DITTO\\DITTO.BIN is missing", 0); return 1; }
        if (!parse_kernel(head, hsize, &k)) { fail("DITTO.BIN has no Multiboot header Ditto's loaders know", 0); return 1; }
        if (!claimed) {
            at = k.load & ~0xFFFull;
            end = (k.bss_end > k.load_end ? k.bss_end : k.load_end);
            pages = (end - at + 4095) / 4096;
            later = k.load_end && !claim(at, pages);
        } else {
            later = true;
        }
        print("Loading \\DITTO\\DITTO.BIN ... ");
        kfile = read_file(u"\\DITTO\\DITTO.BIN", &ksize);
        if (!kfile) { fail("\\DITTO\\DITTO.BIN is unreadable", 0); return 1; }
        print_u(ksize / 1024);
        print(" KiB\nLoading \\DITTO\\INITRD.CPI ... ");
        initrd = read_file(u"\\DITTO\\INITRD.CPI", &isize);
        if (!initrd) { fail("\\DITTO\\INITRD.CPI is missing", 0); return 1; }
        print_u(isize / 1024);
        print(" KiB\n");
        if (!k.load_end) k.load_end = k.load + (uint32_t)(ksize - k.start);
        if (k.bss_end < k.load_end) k.bss_end = k.load_end;
        if (k.start + (k.load_end - k.load) > ksize) { fail("DITTO.BIN is shorter than its header says", 0); return 1; }
        if (k.bss_end > end) { fail("DITTO.BIN has no end address in its header", 0); return 1; }
    }
#ifdef EFI_TEST_COPY
    later = true;   /* the copy on the way out, for the test (make check-boot-uefi) */
#endif

    /* the ACPI tables: there is no BIOS area for the kernel to search */
    void *rsdp = NULL;
    for (uint64_t i = 0; i < st->n_tables; i++)
        if (guid_eq(&st->tables[i].guid, &ACPI2_GUID)) rsdp = st->tables[i].table;
    for (uint64_t i = 0; !rsdp && i < st->n_tables; i++)
        if (guid_eq(&st->tables[i].guid, &ACPI1_GUID)) rsdp = st->tables[i].table;
    if (rsdp) {
        char b[48] = " acpi_rsdp=0x";
        fmt_u(b + 13, (uint64_t)rsdp, 16);
        append(b);
    }

    /* a page of the firmware's runtime memory, which the kernel keeps: the
       system table and the regions runtime services need (filled in with
       the last memory map below; kernel/core/efi.c reads it) */
    uint8_t *rtinfo = low_pages_typed(4096, MEM_RT_DATA);
    if (rtinfo) {
        char b[48] = " efi_rt=0x";
        fmt_u(b + 10, (uint64_t)rtinfo, 16);
        append(b);
    }

    /* everything the kernel reads lives in two low pages */
    uint8_t *info = low_pages(8192);
    struct tramp_args *ta = low_pages_typed(4096, MEM_LOADER_CODE);
    if (!info || !ta) { fail("out of memory", 0); return 1; }
    struct mb_info *mbi = (struct mb_info *)info;
    struct mb_module *mod = (struct mb_module *)(info + 256);
    char *loader_name = (char *)(info + 512);
    char *mod_name = (char *)(info + 512 + 32);
    char *line = (char *)(info + 1024);
    struct mb_mmap *mmap = (struct mb_mmap *)(info + 2048);  /* 64 entries of 24 bytes */
    memcpy(loader_name, "Ditto UEFI", 11);
    memcpy(mod_name, "initrd", 7);
    memcpy(line, cmdline, slen(cmdline) + 1);
    mbi->flags = MBI_CMDLINE | MBI_MODS | MBI_LOADER_NAME | MBI_MMAP | MBI_MEMORY;
    mbi->cmdline = (uint32_t)(uint64_t)line;
    mbi->boot_loader_name = (uint32_t)(uint64_t)loader_name;
    mod->start = (uint32_t)(uint64_t)initrd;
    mod->end = (uint32_t)((uint64_t)initrd + isize);
    mod->cmdline = (uint32_t)(uint64_t)mod_name;
    mbi->mods_count = 1;
    mbi->mods_addr = (uint32_t)(uint64_t)mod;

    /* the kernel at 1 MiB now, or on the way out */
    const uint8_t *kbytes = kfile + k.start;
    if (!later) {
        memcpy((void *)(uint64_t)k.load, kbytes, k.load_end - k.load);
        memset((void *)(uint64_t)k.load_end, 0, k.bss_end - k.load_end);
        ta->src = ta->dst = ta->len = ta->zero_len = 0;
    } else {
        ta->src = (uint64_t)kbytes;
        ta->dst = k.load;
        ta->len = k.load_end - k.load;
        ta->zero_len = k.bss_end - k.load_end;
    }
    ta->entry = k.entry;
    ta->mbi = (uint32_t)(uint64_t)mbi;
    ta->gdt[0] = 0;
    ta->gdt[1] = 0x00CF9A000000FFFFull;     /* 32-bit code, flat */
    ta->gdt[2] = 0x00CF92000000FFFFull;     /* 32-bit data, flat */
    size_t tsz = (size_t)(efi_tramp_end - efi_tramp_start);
    memcpy((uint8_t *)ta + 256, efi_tramp_start, tsz);

    setup_screen(mbi);
    print("Starting Ditto");
    if (later) print(" (the kernel moves to 1 MiB on the way)");
    print(": ");
    print(cmdline);
    print("\n");

    /* the memory map, then out of boot services */
    uint64_t msize = 0, key, dsz;
    uint32_t dver;
    uint8_t *map = NULL;
    BS->get_memory_map(&msize, NULL, &key, &dsz, &dver);
    msize += 64 * 64;
    map = low_pages(msize);
    if (!map) { fail("out of memory", 0); return 1; }
    uint64_t cap = (msize + 4095) / 4096 * 4096;
    for (int tries = 0;; tries++) {
        msize = cap;
        s = BS->get_memory_map(&msize, (struct memory_descriptor *)map, &key, &dsz, &dver);
        if (EFI_ERROR(s)) { fail("cannot read the memory map", s); return s; }
        if (later && tries == 0 && !free_after_exit(map, msize, dsz, at, at + pages * 4096)) {
            fail("the firmware keeps memory at 1 MiB, where the kernel must go", 0);
            return 1;
        }
        if (rtinfo) runtime_page(rtinfo, map, msize, dsz);
        s = BS->exit_boot_services(image, key);
        if (!EFI_ERROR(s)) break;
        if (tries >= 3) { fail("the firmware would not let go", s); return s; }
    }

    /* From here on there is no firmware to call. */
    uint32_t lower, upper;
    mbi->mmap_length = build_mmap(map, msize, dsz, mmap, &lower, &upper) * (uint32_t)sizeof(struct mb_mmap);
    mbi->mem_lower = lower;
    mbi->mem_upper = upper;
    mbi->mmap_addr = (uint32_t)(uint64_t)mmap;

    void (*go)(struct tramp_args *) = (void (*)(struct tramp_args *))((uint8_t *)ta + 256);
    go(ta);
    for (;;) __asm__ volatile("hlt");
}
