/*
 * pe32.c: 32-bit Windows programs (PE32, machine i386), first part.
 *
 * Nearly every installer (NSIS, Inno Setup; even Firefox's 64-bit one)
 * and Steam are 32-bit programs.  Running one takes three things: the
 * image mapped below 4 GiB with its relocations applied, a layer that
 * passes each 32-bit Windows call (stdcall, 32-bit structures) to
 * winrun's 64-bit functions, and the switch of the CPU to 32-bit
 * compatibility mode and back (the kernel's side is in place, see
 * user/tests/compat32.c).  This file does the first: it reads the
 * image, maps its sections at its base (or another address below 4 GiB,
 * relocating), and goes through its imports, counting which functions
 * winrun already has.  It does not run the program yet; it reports what
 * running it will need.
 *
 *   winrun --info32 setup.exe     the whole report, a line per DLL
 *
 * SPDX-License-Identifier: MIT
 */
#include "pe.h"
#include "w64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

struct pe32_opt {
    uint16_t magic;                     /* 0x10b */
    uint8_t major_linker, minor_linker;
    uint32_t size_of_code, size_of_initialized_data, size_of_uninitialized_data;
    uint32_t address_of_entry_point, base_of_code, base_of_data;
    uint32_t image_base;
    uint32_t section_alignment, file_alignment;
    uint16_t major_os, minor_os, major_image, minor_image, major_subsystem, minor_subsystem;
    uint32_t win32_version, size_of_image, size_of_headers, checksum;
    uint16_t subsystem, dll_characteristics;
    uint32_t size_of_stack_reserve, size_of_stack_commit, size_of_heap_reserve, size_of_heap_commit;
    uint32_t loader_flags, number_of_rva_and_sizes;
    struct pe_dirent dir[16];
};

struct pe32_report {
    uint32_t base, size, entry;
    int sections, relocs, dlls, funcs, have, by_ordinal;
};

static int in_image(uint32_t size, uint32_t r, uint32_t n) { return r < size && n <= size - r; }

/* Map at the image's own base, or anywhere below 4 GiB and relocate. */
static uint8_t *map_low(uint32_t want, uint32_t size)
{
    if (getenv("WINRUN_PE32_MOVE")) want = 0x7f000000;  /* tests: not at its own base */
    void *p = mmap((void *)(uintptr_t)want, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS |
                   MAP_FIXED_NOREPLACE, -1, 0);
    if (p != MAP_FAILED && (uintptr_t)p == want) return p;
    if (p != MAP_FAILED) munmap(p, size);
    for (uintptr_t a = 0x10000000; a + size < 0xf0000000u; a += 0x01000000) {
        p = mmap((void *)a, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != MAP_FAILED && (uintptr_t)p == a) return p;
        if (p != MAP_FAILED) munmap(p, size);
    }
    return NULL;
}

/* Base relocations: HIGHLOW (3) adds the move to a 32-bit word; ABSOLUTE
 * (0) pads.  Returns how many were applied, or -1 on a broken table. */
static int reloc_inside;     /* relocated words that point into the image */

static int relocate32(uint8_t *img, uint32_t size, const struct pe_dirent *d, uint32_t delta)
{
    if (!d->rva || !d->size) return 0;
    if (!in_image(size, d->rva, d->size)) return -1;
    int n = 0;
    for (uint32_t off = 0; off + 8 <= d->size;) {
        uint32_t page = *(uint32_t *)(img + d->rva + off), len = *(uint32_t *)(img + d->rva + off + 4);
        if (len < 8 || off + len > d->size) return -1;
        const uint16_t *e = (const uint16_t *)(img + d->rva + off + 8);
        for (uint32_t i = 0; i < (len - 8) / 2; i++) {
            uint32_t type = e[i] >> 12, at = page + (e[i] & 0xfff);
            if (type == 0) continue;
            if (type != 3 || !in_image(size, at, 4)) return -1;
            if (delta) *(uint32_t *)(img + at) += delta;
            uint32_t v = *(uint32_t *)(img + at);
            if (v >= (uint32_t)(uintptr_t)img && v - (uint32_t)(uintptr_t)img < size) reloc_inside++;
            n++;
        }
        off += len;
    }
    return n;
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

int pe32_report(const char *path, const uint8_t *f, size_t fsize, int verbose)
{
    uint32_t pe = *(const uint32_t *)(f + 0x3c);
    const struct pe_file *fh = (const void *)(f + pe + 4);
    const struct pe32_opt *o = (const void *)(fh + 1);
    if ((const uint8_t *)o + sizeof *o > f + fsize || o->magic != 0x10b) {
        fprintf(stderr, "%s: PE32 이미지가 아닙니다\n", path);
        return 1;
    }
    const struct pe_section *sec = (const void *)((const uint8_t *)o + fh->size_of_optional_header);
    if ((const uint8_t *)(sec + fh->number_of_sections) > f + fsize || o->size_of_headers > fsize) {
        fprintf(stderr, "%s: 섹션 표가 파일 밖에 있습니다\n", path);
        return 1;
    }
    uint32_t size = (o->size_of_image + 0xfff) & ~0xfffu;
    uint8_t *img = map_low(o->image_base, size);
    if (!img) {
        fprintf(stderr, "%s: 4GiB 아래에 %u바이트 자리가 없습니다\n", path, size);
        return 1;
    }
    struct pe32_report r = { (uint32_t)(uintptr_t)img, size, o->address_of_entry_point, fh->number_of_sections, 0, 0, 0, 0, 0 };
    memcpy(img, f, o->size_of_headers);
    for (int i = 0; i < fh->number_of_sections; i++) {
        const struct pe_section *s = &sec[i];
        uint32_t n = s->size_of_raw_data < s->virtual_size || !s->virtual_size ? s->size_of_raw_data : s->virtual_size;
        if (!n) continue;
        if (!in_image(size, s->virtual_address, n) || s->pointer_to_raw_data > fsize ||
            n > fsize - s->pointer_to_raw_data) {
            fprintf(stderr, "%s: 섹션 %d이 이미지나 파일 밖에 있습니다\n", path, i);
            munmap(img, size);
            return 1;
        }
        memcpy(img + s->virtual_address, f + s->pointer_to_raw_data, n);
    }
    uint32_t delta = (uint32_t)(uintptr_t)img - o->image_base;
    const struct pe_dirent nodir = { 0, 0 };
    const struct pe_dirent *dreloc = o->number_of_rva_and_sizes > 5 ? &o->dir[5] : &nodir;
    const struct pe_dirent *dimp = o->number_of_rva_and_sizes > 1 ? &o->dir[1] : &nodir;
    r.relocs = relocate32(img, size, dreloc, delta);
    if (r.relocs < 0) {
        fprintf(stderr, "%s: 재배치 표가 깨졌습니다\n", path);
        munmap(img, size);
        return 1;
    }
    if (delta && !dreloc->size) {
        fprintf(stderr, "%s: 0x%x에 놓을 수 없고 재배치 정보도 없습니다\n", path, o->image_base);
        munmap(img, size);
        return 1;
    }
    /* imports: 20-byte entries up to a zero one; each a list of 32-bit
     * thunks (a name's RVA, or an ordinal with the top bit set) */
    if (dimp->rva && in_image(size, dimp->rva, 20)) {
        for (const struct pe_import *im = (const void *)(img + dimp->rva);
             (const uint8_t *)(im + 1) <= img + size && (im->name || im->first_thunk); im++) {
            if (!in_image(size, im->name, 1)) break;
            char dll[128];
            snprintf(dll, sizeof dll, "%s", (const char *)(img + im->name));
            lower(dll);
            uint32_t t = im->original_first_thunk ? im->original_first_thunk : im->first_thunk;
            int nf = 0, nh = 0;
            char missing[400] = "";
            size_t ml = 0;
            for (; in_image(size, t, 4); t += 4) {
                uint32_t v = *(uint32_t *)(img + t);
                if (!v) break;
                nf++;
                if (v & 0x80000000u) { r.by_ordinal++; continue; }
                if (!in_image(size, v + 2, 1)) break;
                const char *name = (const char *)(img + v + 2);
                if (w64_has_export(dll, name)) nh++;
                else if (ml + strlen(name) + 3 < sizeof missing)
                    ml += (size_t)snprintf(missing + ml, sizeof missing - ml, "%s%s", ml ? ", " : "", name);
            }
            r.dlls++;
            r.funcs += nf;
            r.have += nh;
            if (verbose)
                printf("  %-16s 함수 %3d개, winrun에 있음 %3d개%s%s\n", dll, nf, nh, *missing ? "  없음: " : "",
                       missing);
        }
    }
    printf("%s: 32비트 윈도우 프로그램\n", path);
    printf("  불러오기: 0x%08x에 %u KiB, 섹션 %d개, 재배치 %d개%s, 그중 이미지 안을 가리키는 것 %d개\n", r.base,
           r.size / 1024, r.sections, r.relocs, delta ? " (옮겨서 적용)" : "", reloc_inside);
    printf("  가져오는 함수: DLL %d개, 함수 %d개, 그중 winrun에 있는 것 %d개 (%d%%)%s\n", r.dlls, r.funcs, r.have,
           r.funcs ? r.have * 100 / r.funcs : 100, r.by_ordinal ? ", 번호로 가져오는 것은 따로 셈" : "");
    printf("  실행: 아직입니다. 32비트 호출을 64비트 함수로 넘기는 층이 다음 작업입니다.\n");
    munmap(img, size);
    return 0;
}
