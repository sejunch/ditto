/* multiboot.h: Multiboot (version 1) information structures.
 * SPDX-License-Identifier: MIT */
#ifndef KERNEL_MULTIBOOT_H
#define KERNEL_MULTIBOOT_H

#include <kernel/types.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002

#define MBI_MEMORY      (1u << 0)
#define MBI_BOOTDEV     (1u << 1)
#define MBI_CMDLINE     (1u << 2)
#define MBI_MODS        (1u << 3)
#define MBI_MMAP        (1u << 6)
#define MBI_LOADER_NAME (1u << 9)
#define MBI_VBE         (1u << 11)
#define MBI_FRAMEBUFFER (1u << 12)

struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower, mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr;
    uint32_t drives_length, drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info, vbe_mode_info;
    uint16_t vbe_mode, vbe_interface_seg, vbe_interface_off, vbe_interface_len;
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch, framebuffer_width, framebuffer_height;
    uint8_t framebuffer_bpp, framebuffer_type;
    /* RGB layout, valid when framebuffer_type == 1 */
    uint8_t red_pos, red_size, green_pos, green_size, blue_pos, blue_size;
} __packed;

#define MB_FB_INDEXED 0
#define MB_FB_RGB     1
#define MB_FB_TEXT    2

struct multiboot_mmap_entry {
    uint32_t size;      /* size of the rest of the entry */
    uint64_t addr, len;
    uint32_t type;
} __packed;

#define MB_MEM_AVAILABLE 1
#define MB_MEM_RESERVED  2
#define MB_MEM_ACPI      3
#define MB_MEM_NVS       4
#define MB_MEM_BAD       5

struct multiboot_module {
    uint32_t start, end;
    uint32_t cmdline;
    uint32_t reserved;
} __packed;

/* What the rest of the kernel needs from the boot information, copied
 * out early so the loader's memory can be reused. */
#define BOOT_MAX_MMAP 64
#define BOOT_MAX_MODS 8

struct boot_mem_region {
    paddr_t base, len;
    uint32_t type;
};

struct boot_module {
    paddr_t start, end;
    char name[64];
};

struct boot_info {
    char cmdline[256];
    char loader[64];
    struct boot_mem_region mmap[BOOT_MAX_MMAP];
    int mmap_count;
    struct boot_module mods[BOOT_MAX_MODS];
    int mod_count;
    bool has_fb;
    paddr_t fb_addr;
    uint32_t fb_pitch, fb_width, fb_height;
    uint8_t fb_bpp;
    uint8_t fb_red_pos, fb_green_pos, fb_blue_pos;
};

extern struct boot_info boot_info;
void multiboot_parse(uint32_t magic, paddr_t info);
const char *boot_cmdline_get(const char *key);  /* "key=value" lookup, or NULL */
bool boot_cmdline_has(const char *flag);

#endif
