/*
 * bootinfo.c: copy what we need out of the Multiboot information.
 *
 * The loader's structures sit in memory the physical allocator will hand
 * out, so everything (command line, memory map, module list, framebuffer)
 * is copied into `boot_info` before memory management starts.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/multiboot.h>
#include <kernel/mm.h>
#include <kernel/printk.h>
#include <lib/string.h>

struct boot_info boot_info;

static void copy_str(char *dst, size_t size, uint32_t pa)
{
    if (!pa) { dst[0] = 0; return; }
    strlcpy(dst, phys_to_virt(pa), size);
}

void multiboot_parse(uint32_t magic, paddr_t info_pa)
{
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC)
        panic("bad Multiboot magic %#x", magic);
    const struct multiboot_info *mbi = phys_to_virt(info_pa);

    if (mbi->flags & MBI_CMDLINE) copy_str(boot_info.cmdline, sizeof boot_info.cmdline, mbi->cmdline);
    if (mbi->flags & MBI_LOADER_NAME) copy_str(boot_info.loader, sizeof boot_info.loader, mbi->boot_loader_name);

    if (mbi->flags & MBI_MMAP) {
        uint64_t p = mbi->mmap_addr, end = p + mbi->mmap_length;
        while (p < end && boot_info.mmap_count < BOOT_MAX_MMAP) {
            const struct multiboot_mmap_entry *e = phys_to_virt(p);
            struct boot_mem_region *r = &boot_info.mmap[boot_info.mmap_count++];
            r->base = e->addr;
            r->len = e->len;
            r->type = e->type;
            p += e->size + sizeof e->size;
        }
    } else if (mbi->flags & MBI_MEMORY) {
        /* Old loaders: only "lower" and "upper" memory sizes, in KiB. */
        boot_info.mmap[0] = (struct boot_mem_region){ 0, (paddr_t)mbi->mem_lower * 1024, MB_MEM_AVAILABLE };
        boot_info.mmap[1] = (struct boot_mem_region){ 0x100000, (paddr_t)mbi->mem_upper * 1024, MB_MEM_AVAILABLE };
        boot_info.mmap_count = 2;
    } else {
        panic("the boot loader gave no memory map");
    }

    if (mbi->flags & MBI_MODS) {
        const struct multiboot_module *m = phys_to_virt(mbi->mods_addr);
        for (uint32_t i = 0; i < mbi->mods_count && boot_info.mod_count < BOOT_MAX_MODS; i++) {
            struct boot_module *b = &boot_info.mods[boot_info.mod_count++];
            b->start = m[i].start;
            b->end = m[i].end;
            copy_str(b->name, sizeof b->name, m[i].cmdline);
        }
    }

    if ((mbi->flags & MBI_FRAMEBUFFER) && mbi->framebuffer_type == MB_FB_RGB &&
        (mbi->framebuffer_bpp == 32 || mbi->framebuffer_bpp == 24)) {
        boot_info.has_fb = true;
        boot_info.fb_addr = mbi->framebuffer_addr;
        boot_info.fb_pitch = mbi->framebuffer_pitch;
        boot_info.fb_width = mbi->framebuffer_width;
        boot_info.fb_height = mbi->framebuffer_height;
        boot_info.fb_bpp = mbi->framebuffer_bpp;
        boot_info.fb_red_pos = mbi->red_pos;
        boot_info.fb_green_pos = mbi->green_pos;
        boot_info.fb_blue_pos = mbi->blue_pos;
    }
}

/* The command line is "key=value key2 flag ...". */
static const char *find_word(const char *key, size_t klen)
{
    const char *s = boot_info.cmdline;
    while (*s) {
        while (*s == ' ') s++;
        const char *w = s;
        while (*s && *s != ' ') s++;
        if ((size_t)(s - w) >= klen && !strncmp(w, key, klen) &&
            (w[klen] == '=' || w[klen] == ' ' || w[klen] == 0))
            return w;
    }
    return NULL;
}

const char *boot_cmdline_get(const char *key)
{
    static char value[128];
    size_t klen = strlen(key);
    const char *w = find_word(key, klen);
    if (!w || w[klen] != '=') return NULL;
    w += klen + 1;
    size_t n = 0;
    while (w[n] && w[n] != ' ' && n < sizeof value - 1) n++;
    memcpy(value, w, n);
    value[n] = 0;
    return value;
}

bool boot_cmdline_has(const char *flag)
{
    return find_word(flag, strlen(flag)) != NULL;
}
