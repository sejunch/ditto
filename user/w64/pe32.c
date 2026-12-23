/*
 * pe32.c: 32-bit Windows programs (PE32, machine i386).
 *
 * Nearly every installer (NSIS, Inno Setup; even Firefox's 64-bit one)
 * and Steam are 32-bit programs.  Running one takes three things: the
 * image mapped below 4 GiB with its relocations applied, a layer that
 * passes each 32-bit Windows call (stdcall, 32-bit structures) to
 * winrun's 64-bit functions, and the switch of the CPU to 32-bit
 * compatibility mode and back (the kernel's side: user/tests/compat32.c).
 * This file does all three.  The call layer converts a function's
 * arguments by its signature in the table below; a function without one
 * (or one winrun lacks) stops the program with a message when it is
 * called.  Functions whose arguments are structures with pointer-sized
 * fields need their own conversions, added as programs need them.
 *
 *   winrun setup.exe              run it
 *   winrun --info32 setup.exe     the whole report, a line per DLL
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <setjmp.h>
#include "pe.h"
#include "w64.h"
#include "gui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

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
    int sections, relocs, dlls, funcs, have, by_ordinal, ready;
};

static const char *sig_of(const char *name);
static int done_here(const char *name);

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
    struct pe32_report r = { (uint32_t)(uintptr_t)img, size, o->address_of_entry_point, fh->number_of_sections, 0, 0, 0, 0, 0, 0 };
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
                if (w64_has_export(dll, name) || done_here(name)) {
                    nh++;
                    if (sig_of(name)) r.ready++;
                    else if (verbose > 1) printf("    %s!%s: 32비트로 넘기는 법을 아직 모름\n", dll, name);
                }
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
    printf("  실행: 32비트에서 부를 수 있는 함수 %d개 (%d%%), 나머지는 부르는 순간 멈춥니다\n", r.ready,
           r.funcs ? r.ready * 100 / r.funcs : 100);
    munmap(img, size);
    return 0;
}

/* ---- running: 32-bit calls into winrun's 64-bit functions ----
 *
 * Each imported function's slot in the program's import table points to
 * a stub in low memory (32-bit code): it puts the function's number in eax
 * and far-jumps to the dispatcher, 64-bit code in the same page, which
 * moves onto a 64-bit stack and calls pe32_dispatch().  That reads the
 * stdcall arguments off the 32-bit stack by the function's signature
 * below, calls the 64-bit function (ms_abi), and the dispatcher returns to
 * the caller in 32-bit mode with the arguments popped (stdcall), eax
 * holding the result.  A function winrun lacks, or one not yet given a
 * signature here (its arguments may hold pointer-sized fields), ends the
 * program with a message when it is called, not before, as winrun does
 * for 64-bit programs.
 */

/* Arguments: u a 32-bit value zero-extended, i sign-extended, p a pointer
 * (below 4 GiB, as is), h a handle (sign-extended: INVALID_HANDLE_VALUE is
 * -1 in both widths). */
#define W __attribute__((ms_abi))
static uint32_t W k32_LoadLibraryA(uint64_t name);
static uint32_t W k32_GetModuleHandleA(uint64_t name);
static uint32_t W k32_GetProcAddress(uint64_t module, uint64_t name);
static uint32_t W k32_VirtualAlloc(uint64_t addr, uint64_t size, uint64_t type, uint64_t prot);
static uint32_t W k32_VirtualFree(uint64_t addr, uint64_t size, uint64_t type);
static uint32_t W k32_VirtualProtect(uint64_t addr, uint64_t size, uint64_t prot, uint64_t old);
static uint32_t W k32_LoadLibraryW(uint64_t name);
static uint32_t W k32_GetModuleHandleW(uint64_t name);
static uint32_t W k32_FreeLibrary(uint64_t m);
static uint32_t W p32_GetCommandLineA(void);
static uint32_t W p32_GetCommandLineW(void);
static uint32_t W k32_GetSystemInfo(uint64_t p);
static uint32_t W k32_GlobalMemoryStatus(uint64_t p);
static uint32_t W k32_GetProcessAffinityMask(uint64_t h, uint64_t proc, uint64_t sys);
static uint32_t W k32_GetStartupInfoA(uint64_t p);
static uint32_t W k32_InterlockedExchange(uint64_t p, uint64_t v);
static uint32_t W k32_InterlockedIncrement(uint64_t p);
static uint32_t W k32_InterlockedDecrement(uint64_t p);
static uint32_t W k32_InterlockedExchangeAdd(uint64_t p, uint64_t v);
static uint32_t W k32_InterlockedCompareExchange(uint64_t p, uint64_t v, uint64_t cmp);
static uint32_t W k32_InitializeCriticalSection(uint64_t cs);
static uint32_t W k32_InitializeCriticalSectionAndSpinCount(uint64_t cs, uint64_t spin);
static uint32_t W k32_EnterCriticalSection(uint64_t cs);
static uint32_t W k32_TryEnterCriticalSection(uint64_t cs);
static uint32_t W k32_LeaveCriticalSection(uint64_t cs);
static uint32_t W k32_DeleteCriticalSection(uint64_t cs);
static uint32_t W k32_GetProcessHeap(void);
static uint32_t W k32_HeapCreate(uint64_t opts, uint64_t initial, uint64_t max);
static uint32_t W k32_HeapDestroy(uint64_t h);
static uint32_t W k32_HeapAlloc(uint64_t h, uint64_t flags, uint64_t n);
static uint32_t W k32_HeapFree(uint64_t h, uint64_t flags, uint64_t p);
static uint32_t W k32_HeapReAlloc(uint64_t h, uint64_t flags, uint64_t p, uint64_t n);
static uint32_t W k32_HeapSize(uint64_t h, uint64_t flags, uint64_t p);
static uint32_t W k32_LocalAlloc(uint64_t flags, uint64_t n);
static uint32_t W k32_LocalFree(uint64_t p);
static uint32_t W k32_LocalReAlloc(uint64_t p, uint64_t n, uint64_t flags);
static uint32_t W k32_LocalSize(uint64_t p);
static uint32_t W k32_LocalLock(uint64_t p);
static uint32_t W k32_LocalUnlock(uint64_t p);
static uint32_t W crt_malloc(uint64_t n);
static uint32_t W crt_calloc(uint64_t n, uint64_t m);
static uint32_t W crt_realloc(uint64_t p, uint64_t n);
static uint32_t W crt_free(uint64_t p);
static uint32_t W crt_msize(uint64_t p);
static uint32_t W crt_strdup(uint64_t p);
static uint32_t W crt_wcsdup(uint64_t p);
static uint32_t W crt_nothing(void);
static uint32_t W crt_p_fmode(void);
static uint32_t W crt_p_commode(void);
static uint32_t W crt_controlfp(uint64_t v, uint64_t mask);
static uint32_t W crt_getmainargs(uint64_t argc, uint64_t argv, uint64_t envp, uint64_t glob, uint64_t si);
static uint32_t W crt_wgetmainargs(uint64_t argc, uint64_t argv, uint64_t envp, uint64_t glob, uint64_t si);
static uint32_t W stop_here(void);
static uint32_t W sw32_IsOS(uint64_t id);
static uint32_t W sh32_NoPropertyStore(uint64_t a, uint64_t b, uint64_t c, uint64_t out);
static uint32_t W ver32_VerQueryValueW(uint64_t b, uint64_t s, uint64_t out, uint64_t len);
static uint32_t W ver32_VerQueryValueA(uint64_t b, uint64_t s, uint64_t out, uint64_t len);
static uint32_t W a32_ConvertStringSidToSidW(uint64_t str, uint64_t out);
static uint32_t W a32_ConvertSidToStringSidW(uint64_t sidp, uint64_t out);
static uint32_t W a32_GetSidSubAuthority(uint64_t sid, uint64_t n);
static uint32_t W a32_GetSidSubAuthorityCount(uint64_t sid);
static uint32_t W a32_LookupAccount(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g);
static uint32_t W a32_GetNamedSecurityInfoW(uint64_t name, uint64_t type, uint64_t info, uint64_t owner,
                                            uint64_t group, uint64_t dacl, uint64_t sacl, uint64_t sd);
static uint32_t W a32_SetNamedSecurityInfoW(uint64_t name, uint64_t type, uint64_t info, uint64_t owner,
                                            uint64_t group, uint64_t dacl, uint64_t sacl);
static uint32_t W a32_SetEntriesInAclW(uint64_t n, uint64_t entries, uint64_t old, uint64_t out);
static uint32_t W a32_BuildExplicitAccessWithNameW(uint64_t ea, uint64_t name, uint64_t perms, uint64_t mode,
                                                   uint64_t inherit);
static uint32_t W sh32_SHFileOperationW(uint64_t op);
static uint32_t W k32_GetEnvironmentStrings32W(void);
static uint32_t W k32_GetEnvironmentStrings32A(void);
static uint32_t W k32_FreeEnvironmentStrings32(uint64_t p);
static uint32_t W k32_LCMapString32A(uint64_t lcid, uint64_t flags, uint64_t src, uint64_t n, uint64_t out, uint64_t cap);
static uint32_t W k32_GetStringType32A(uint64_t lcid, uint64_t type, uint64_t src, uint64_t n, uint64_t out);
static uint32_t W k32_FlsAlloc32(uint64_t cb);
static uint32_t W u32_PtInRect(uint64_t r, uint64_t x, uint64_t y);
static uint32_t W u32_MsgWaitForMultipleObjects(uint64_t n, uint64_t hs, uint64_t all, uint64_t ms, uint64_t mask);
static uint32_t W k32_FormatMessage32W(uint64_t flags, uint64_t src, uint64_t id, uint64_t lang, uint64_t buf,
                                       uint64_t size, uint64_t args);
static uint32_t W sh32_SHGetSpecialFolderLocation(uint64_t hwnd, uint64_t csidl, uint64_t out);
static uint32_t W sh32_SHGetPathFromIDListW(uint64_t pidl, uint64_t buf);
static uint32_t W sh32_ILFree(uint64_t pidl);
static uint32_t W sh32_SHBrowseForFolder(uint64_t bi);
static uint32_t W cd32_GetFileName(uint64_t ofn);
static uint32_t W cd32_CommDlgExtendedError(void);
static uint32_t W cc32_ImageList_Create(uint64_t cx, uint64_t cy, uint64_t flags, uint64_t n, uint64_t grow);
static uint32_t W cc32_ImageList_Destroy(uint64_t h);
static uint32_t W cc32_ImageList_Add(uint64_t h, uint64_t bmp, uint64_t mask);
static uint32_t W u32_SetWindowRgn(uint64_t hwnd, uint64_t rgn, uint64_t redraw);
static uint32_t W g32_GetObject(uint64_t h, uint64_t cb, uint64_t out);
static uint32_t W u32_RegisterClassW(uint64_t w);
static uint32_t W u32_RegisterClassA(uint64_t w);
static uint32_t W u32_RegisterClassExW(uint64_t w);
static uint32_t W u32_RegisterClassExA(uint64_t w);
static uint32_t W u32_GetClassInfoW(uint64_t i, uint64_t n, uint64_t o);
static uint32_t W u32_GetClassInfoA(uint64_t i, uint64_t n, uint64_t o);
static uint32_t W u32_GetClassInfoExW(uint64_t i, uint64_t n, uint64_t o);
static uint32_t W u32_GetClassInfoExA(uint64_t i, uint64_t n, uint64_t o);
static uint32_t W u32_CallWindowProc(uint64_t proc, uint64_t h, uint64_t msg, uint64_t wp, uint64_t lp);
static uint32_t W u32_GetMessage(uint64_t m, uint64_t h, uint64_t lo, uint64_t hi);
static uint32_t W u32_PeekMessage(uint64_t m, uint64_t h, uint64_t lo, uint64_t hi, uint64_t flags);
static uint32_t W u32_DispatchMessage(uint64_t m);
static uint32_t W u32_TranslateMessage(uint64_t m);
static uint32_t W u32_IsDialogMessage(uint64_t d, uint64_t m);
static uint32_t W u32_BeginPaint(uint64_t h, uint64_t ps);
static uint32_t W u32_EndPaint(uint64_t h, uint64_t ps);
static void *wp_to64(uint32_t p);
static HANDLE h32(uint64_t h) { return (HANDLE)(intptr_t)(int32_t)h; }
static uint32_t wp_to32(void *f);
static uint32_t W a32_AllocateAndInitializeSid(uint64_t auth, uint64_t n, uint64_t s0, uint64_t s1, uint64_t s2,
                                              uint64_t s3, uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7,
                                              uint64_t out);
static uint32_t W a32_FreeSid(uint64_t sid);
static uint32_t W k32_IsWow64Process32(uint64_t h, uint64_t p);
static uint32_t W k32_IsWow64Process2_32(uint64_t h, uint64_t proc, uint64_t native);
static uint32_t W k32_GetNativeSystemInfo32(uint64_t p);
static uint32_t W s_lstrcpyW(uint64_t d, uint64_t a);
static uint32_t W k32_LoadLibraryExW(uint64_t name, uint64_t file, uint64_t flags);
static uint32_t W k32_LoadLibraryExA(uint64_t name, uint64_t file, uint64_t flags);
static uint32_t W sh_ShellExecuteExW(uint64_t p);
static uint32_t W u32_MessageBoxIndirectW(uint64_t p);
static uint32_t W adv_LookupPrivilegeValue(uint64_t sys, uint64_t name, uint64_t luid);
static uint32_t W s_lstrcatW(uint64_t d, uint64_t a);
static uint32_t W s_lstrcpyA(uint64_t d, uint64_t a);
static uint32_t W s_lstrcmpiA(uint64_t a, uint64_t b);
static uint32_t W s_MulDiv(uint64_t a, uint64_t b, uint64_t c);
static uint32_t W s_CompareFileTime(uint64_t a, uint64_t b);
static uint32_t W s_CharNextW(uint64_t p);
static uint32_t W s_CharNextA(uint64_t p);
static uint32_t W s_CharPrevW(uint64_t start, uint64_t p);
static uint32_t W k32_lstrcpynW32(uint64_t d, uint64_t s, uint64_t n);
static uint32_t W k32_lstrcpynA32(uint64_t d, uint64_t s, uint64_t n);
static uint32_t W sh_SHGetFileInfo(uint64_t path, uint64_t attrs, uint64_t info, uint64_t size, uint64_t flags);
static uint32_t W ole_CoTaskMemRealloc(uint64_t p, uint64_t n);
static uint32_t W ole_CoCreateInstance(uint64_t clsid, uint64_t outer, uint64_t ctx, uint64_t iid, uint64_t out);
static uint32_t W u32_wsprintfW(uint64_t args);
static uint32_t W u32_wsprintfA(uint64_t args);
static uint32_t W k32_LoadLibraryExW(uint64_t name, uint64_t file, uint64_t flags);
static uint32_t W k32_LoadLibraryExA(uint64_t name, uint64_t file, uint64_t flags);
static uint32_t W k32_GetFullPathNameW32(uint64_t name, uint64_t cap, uint64_t buf, uint64_t part);
static uint32_t W k32_GetFullPathNameA32(uint64_t name, uint64_t cap, uint64_t buf, uint64_t part);
static uint32_t W k32_CreateProcess32A(uint64_t app, uint64_t cmd, uint64_t psa, uint64_t tsa, uint64_t inherit,
                                       uint64_t flags, uint64_t env, uint64_t dir, uint64_t si, uint64_t pi);
static uint32_t W k32_CreateProcess32W(uint64_t app, uint64_t cmd, uint64_t psa, uint64_t tsa, uint64_t inherit,
                                       uint64_t flags, uint64_t env, uint64_t dir, uint64_t si, uint64_t pi);
static uint32_t W k32_MapViewOfFile32(uint64_t h, uint64_t access, uint64_t hi, uint64_t lo, uint64_t n);
static uint32_t W k32_MapViewOfFileEx32(uint64_t h, uint64_t access, uint64_t hi, uint64_t lo, uint64_t n, uint64_t base);
static uint32_t W oa_SysAllocStringLen(uint64_t s, uint64_t n);
static uint32_t W oa_SysAllocString(uint64_t s);
static uint32_t W oa_SysAllocStringByteLen(uint64_t s, uint64_t n);
static uint32_t W oa_SysFreeString(uint64_t b);
static uint32_t W oa_SysStringLen(uint64_t b);
static uint32_t W oa_SysStringByteLen(uint64_t b);
static uint32_t W oa_SysReAllocStringLen(uint64_t pb, uint64_t s, uint64_t n);
static uint32_t W oa_SysReAllocString(uint64_t pb, uint64_t s);
static uint32_t W oa_VariantInit(uint64_t v);
static uint32_t W oa_VariantClear(uint64_t v);
static uint32_t W oa_VariantCopy(uint64_t d, uint64_t s);
static uint32_t W u32_SetTimer(uint64_t h, uint64_t id, uint64_t ms, uint64_t proc);
static uint32_t W u32_SetWindowLong(uint64_t h, uint64_t i, uint64_t v);
static uint32_t W u32_GetWindowLong(uint64_t h, uint64_t i);
static uint32_t W u32_DialogBoxParamW(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp);
static uint32_t W u32_DialogBoxParamA(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp);
static uint32_t W u32_DialogBoxIndirectParam(uint64_t m, uint64_t tmpl, uint64_t parent, uint64_t proc, uint64_t lp);
static uint32_t W u32_CreateDialogParamW(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp);
static uint32_t W u32_CreateDialogParamA(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp);
static uint32_t W u32_CreateDialogIndirectParam(uint64_t m, uint64_t tmpl, uint64_t parent, uint64_t proc, uint64_t lp);
static uint32_t W crt_qsort(uint64_t base, uint64_t n, uint64_t size, uint64_t cmp);
static uint32_t W k32_ExitThread32(uint64_t code);
static uint32_t W k32_EndThread32(void);
static uint32_t W k32_CreateThread32(uint64_t sa, uint64_t stack, uint64_t start, uint64_t arg, uint64_t flags,
                                     uint64_t tidp);
static uint32_t W crt_beginthread(uint64_t start, uint64_t stack, uint64_t arg);
static uint32_t W k32_WaitForMultipleObjects32(uint64_t n, uint64_t hs, uint64_t all, uint64_t ms);
#define HEAP32 0x6d000000u
static uint32_t W k32_GetModuleFileNameW(uint64_t m, uint64_t buf, uint64_t cap);
static uint32_t W k32_GetModuleFileNameA(uint64_t m, uint64_t buf, uint64_t cap);
static uint32_t W k32_true1(uint64_t a);
static uint32_t W k32_same(uint64_t a);
static uint32_t W k32_FindFirstStreamW(uint64_t name, uint64_t level, uint64_t data, uint64_t flags);
static uint32_t W k32_FindNextStreamW(uint64_t h, uint64_t data);
static uint32_t W k32_FindResourceA(uint64_t m, uint64_t name, uint64_t type);
static uint32_t W k32_FindResourceW(uint64_t m, uint64_t name, uint64_t type);
static uint32_t W k32_FindResourceExW(uint64_t m, uint64_t type, uint64_t name, uint64_t lang);
static uint32_t W k32_FindResourceExA(uint64_t m, uint64_t type, uint64_t name, uint64_t lang);
static uint32_t W k32_LoadResource(uint64_t m, uint64_t r);
static uint32_t W k32_LockResource(uint64_t h);
static uint32_t W k32_SizeofResource(uint64_t m, uint64_t r);
static uint32_t W u32_LoadStringW(uint64_t m, uint64_t id, uint64_t buf, uint64_t cap);
static uint32_t W u32_LoadStringA(uint64_t m, uint64_t id, uint64_t buf, uint64_t cap);
static void command_line(void);

/* Functions done here rather than by winrun's 64-bit ones: they deal in
 * 32-bit addresses (memory below 4 GiB, callable 32-bit stubs). */
static const struct { const char *name, *sig; void *fn; } sigs[] = {
    { "IsOS", "u", (void *)sw32_IsOS },
    { "RegOpenKeyExW", "hpuuo", NULL },
    { "RegOpenKeyExA", "hpuuo", NULL },
    { "RegOpenKeyW", "hpo", NULL },
    { "RegOpenKeyA", "hpo", NULL },
    { "RegOpenCurrentUser", "uo", NULL },
    { "RegCreateKeyExW", "hpupuusop", NULL },
    { "RegCreateKeyExA", "hpupuusop", NULL },
    { "RegCreateKeyW", "hpo", NULL },
    { "RegCreateKeyA", "hpo", NULL },
    { "RegCloseKey", "h", NULL },
    { "RegFlushKey", "h", NULL },
    { "RegSetValueExW", "hpuupu", NULL },
    { "RegSetValueExA", "hpuupu", NULL },
    { "RegSetKeyValueW", "hppupu", NULL },
    { "RegQueryValueExW", "hppppp", NULL },
    { "RegQueryValueExA", "hppppp", NULL },
    { "RegQueryValueW", "hppp", NULL },
    { "RegGetValueW", "hppuppp", NULL },
    { "RegGetValueA", "hppuppp", NULL },
    { "RegDeleteValueW", "hp", NULL },
    { "RegDeleteValueA", "hp", NULL },
    { "RegDeleteKeyW", "hp", NULL },
    { "RegDeleteKeyA", "hp", NULL },
    { "RegDeleteKeyExW", "hpuu", NULL },
    { "RegDeleteKeyExA", "hpuu", NULL },
    { "RegDeleteTreeW", "hp", NULL },
    { "RegDeleteTreeA", "hp", NULL },
    { "RegEnumKeyExW", "hupppppp", NULL },
    { "RegEnumKeyExA", "hupppppp", NULL },
    { "RegEnumKeyW", "hupu", NULL },
    { "RegEnumKeyA", "hupu", NULL },
    { "RegEnumValueW", "hupppppp", NULL },
    { "RegEnumValueA", "hupppppp", NULL },
    { "RegQueryInfoKeyW", "hppppppppppp", NULL },
    { "RegQueryInfoKeyA", "hppppppppppp", NULL },
    { "RegNotifyChangeKeyValue", "huuhu", NULL },
    { "InternetOpenW", "puppu", NULL },
    { "InternetOpenA", "puppu", NULL },
    { "InternetCloseHandle", "h", NULL },
    { "InternetGetConnectedState", "pu", NULL },
    { "SHGetPropertyStoreFromParsingName", "pppp", (void *)sh32_NoPropertyStore },
    { "EncodePointer", "p", (void *)k32_same },
    { "DecodePointer", "p", (void *)k32_same },
    { "EncodeSystemPointer", "p", (void *)k32_same },
    { "DecodeSystemPointer", "p", (void *)k32_same },
    { "GetFileVersionInfoSizeW", "pp", NULL },
    { "GetFileVersionInfoSizeA", "pp", NULL },
    { "GetFileVersionInfoW", "puup", NULL },
    { "GetFileVersionInfoA", "puup", NULL },
    { "GetFileVersionInfoSizeExW", "upp", NULL },
    { "GetFileVersionInfoExW", "upuup", NULL },
    { "VerQueryValueW", "pppp", (void *)ver32_VerQueryValueW },
    { "VerQueryValueA", "pppp", (void *)ver32_VerQueryValueA },
    { "ConvertStringSidToSidW", "pp", (void *)a32_ConvertStringSidToSidW },
    { "ConvertSidToStringSidW", "pp", (void *)a32_ConvertSidToStringSidW },
    { "GetSidSubAuthority", "pu", (void *)a32_GetSidSubAuthority },
    { "GetSidSubAuthorityCount", "p", (void *)a32_GetSidSubAuthorityCount },
    { "LookupAccountNameW", "ppppppp", (void *)a32_LookupAccount },
    { "LookupAccountSidW", "ppppppp", (void *)a32_LookupAccount },
    { "GetNamedSecurityInfoW", "piuppppp", (void *)a32_GetNamedSecurityInfoW },
    { "SetNamedSecurityInfoW", "piupppp", (void *)a32_SetNamedSecurityInfoW },
    { "SetEntriesInAclW", "uppp", (void *)a32_SetEntriesInAclW },
    { "BuildExplicitAccessWithNameW", "ppuuu", (void *)a32_BuildExplicitAccessWithNameW },
    { "SHFileOperationW", "p", (void *)sh32_SHFileOperationW },
    { "GetEnvironmentStringsW", "", (void *)k32_GetEnvironmentStrings32W },
    { "GetEnvironmentStrings", "", (void *)k32_GetEnvironmentStrings32A },
    { "GetEnvironmentStringsA", "", (void *)k32_GetEnvironmentStrings32A },
    { "FreeEnvironmentStringsW", "p", (void *)k32_FreeEnvironmentStrings32 },
    { "FreeEnvironmentStringsA", "p", (void *)k32_FreeEnvironmentStrings32 },
    { "GetCPInfo", "up", NULL },
    { "GetEnvironmentVariableA", "ppu", NULL },
    { "GetStringTypeW", "upip", NULL },
    { "GetStringTypeA", "uupip", (void *)k32_GetStringType32A },
    { "LCMapStringW", "uupipi", NULL },
    { "LCMapStringA", "uupipi", (void *)k32_LCMapString32A },
    { "SetHandleCount", "u", NULL },
    { "SetStdHandle", "uh", NULL },
    { "TlsAlloc", "", NULL },
    { "TlsFree", "u", NULL },
    { "TlsGetValue", "u", NULL },
    { "TlsSetValue", "uu", NULL },
    { "FlsAlloc", "p", (void *)k32_FlsAlloc32 },
    { "FlsFree", "u", NULL },
    { "FlsGetValue", "u", NULL },
    { "FlsSetValue", "uu", NULL },
    { "CryptAcquireContextW", "oppuu", NULL },
    { "CryptReleaseContext", "hu", NULL },
    { "GetUserNameW", "pp", NULL },
    { "GetUserNameA", "pp", NULL },
    { "CombineRgn", "hhhi", NULL },
    { "CreateRectRgn", "iiii", NULL },
    { "DuplicateHandle", "hhhouuu", NULL },
    { "FormatMessageW", "upuupup", (void *)k32_FormatMessage32W },
    { "OpenProcess", "uuu", NULL },
    { "_wcslwr", "p", NULL },
    { "_wcsupr", "p", NULL },
    { "OpenClipboard", "h", NULL },
    { "CloseClipboard", "", NULL },
    { "EmptyClipboard", "", NULL },
    { "GetClipboardData", "u", NULL },
    { "SetClipboardData", "uh", NULL },
    { "IsClipboardFormatAvailable", "u", NULL },
    { "DrawFocusRect", "hp", NULL },
    { "GetClassNameW", "hpi", NULL },
    { "GetClassNameA", "hpi", NULL },
    { "MapWindowPoints", "hhpu", NULL },
    { "ScreenToClient", "hp", NULL },
    { "ClientToScreen", "hp", NULL },
    { "GetMessagePos", "", NULL },
    { "GetMessageTime", "", NULL },
    { "IsWindowEnabled", "h", NULL },
    { "SystemParametersInfoW", "uupu", NULL },
    { "SendMessageTimeoutW", "huuiuuo", NULL },
    { "WaitForInputIdle", "hu", NULL },
    { "PtInRect", "pii", (void *)u32_PtInRect },
    { "MsgWaitForMultipleObjects", "upuuu", (void *)u32_MsgWaitForMultipleObjects },
    { "SHGetSpecialFolderLocation", "hip", (void *)sh32_SHGetSpecialFolderLocation },
    { "SHGetPathFromIDListW", "pp", (void *)sh32_SHGetPathFromIDListW },
    { "ILFree", "p", (void *)sh32_ILFree },
    { "SHBrowseForFolderW", "p", (void *)sh32_SHBrowseForFolder },
    { "SHBrowseForFolderA", "p", (void *)sh32_SHBrowseForFolder },
    { "GetOpenFileNameW", "p", (void *)cd32_GetFileName },
    { "GetSaveFileNameW", "p", (void *)cd32_GetFileName },
    { "GetOpenFileNameA", "p", (void *)cd32_GetFileName },
    { "GetSaveFileNameA", "p", (void *)cd32_GetFileName },
    { "CommDlgExtendedError", "", (void *)cd32_CommDlgExtendedError },
    { "ImageList_Create", "iiuii", (void *)cc32_ImageList_Create },
    { "ImageList_Destroy", "h", (void *)cc32_ImageList_Destroy },
    { "ImageList_AddMasked", "hhu", (void *)cc32_ImageList_Add },
    { "ImageList_Add", "hhh", (void *)cc32_ImageList_Add },
    { "SetWindowRgn", "hhu", (void *)u32_SetWindowRgn },
    { "OpenSCManagerW", "ppu", NULL },
    { "OpenSCManagerA", "ppu", NULL },
    { "OpenServiceW", "hpu", NULL },
    { "OpenServiceA", "hpu", NULL },
    { "CloseServiceHandle", "h", NULL },
    { "QueryServiceStatus", "hp", NULL },
    { "GetDIBits", "hhuuppu", NULL },
    { "SetDIBits", "hhuuppu", NULL },
    { "StretchDIBits", "hiiiiiiiippuu", NULL },
    { "SetDIBitsToDevice", "hiiuuiiuuppu", NULL },
    { "CreateDIBitmap", "hpuppu", NULL },
    { "CreateCompatibleDC", "h", NULL },
    { "CreateCompatibleBitmap", "hii", NULL },
    { "DeleteDC", "h", NULL },
    { "BitBlt", "hiiiihiiu", NULL },
    { "StretchBlt", "hiiiihiiiiu", NULL },
    { "SetStretchBltMode", "hi", NULL },
    { "CreateFontW", "iiiiiuuuuuuuup", NULL },
    { "CreateSolidBrush", "u", NULL },
    { "CreatePen", "iiu", NULL },
    { "Rectangle", "hiiii", NULL },
    { "FillRect", "hph", NULL },
    { "FrameRect", "hph", NULL },
    { "GetStockObject", "i", NULL },
    { "TextOutW", "hiipi", NULL },
    { "ExtTextOutW", "hiiuppup", NULL },
    { "DrawTextW", "hpipu", NULL },
    { "DrawTextA", "hpipu", NULL },
    { "GetTextExtentPoint32W", "hpip", NULL },
    { "GetTextExtentPointW", "hpip", NULL },
    { "GetTextMetricsW", "hp", NULL },
    { "GetObjectW", "hip", (void *)g32_GetObject },
    { "GetObjectA", "hip", (void *)g32_GetObject },
    { "DestroyIcon", "h", NULL },
    { "DestroyCursor", "h", NULL },
    { "CLSIDFromString", "pp", NULL },
    { "IIDFromString", "pp", NULL },
    { "StringFromGUID2", "ppi", NULL },
    { "SetClassLongW", "hii", NULL },
    { "SetClassLongA", "hii", NULL },
    { "GetClassLongW", "hi", NULL },
    { "GetClassLongA", "hi", NULL },
    { "FindWindowExW", "hhpp", NULL },
    { "FindWindowExA", "hhpp", NULL },
    { "FindWindowW", "pp", NULL },
    { "FindWindowA", "pp", NULL },
    { "GetLastActivePopup", "h", NULL },
    { "CreatePopupMenu", "", NULL },
    { "CreateMenu", "", NULL },
    { "DestroyMenu", "h", NULL },
    { "AppendMenuW", "huup", NULL },
    { "AppendMenuA", "huup", NULL },
    { "TrackPopupMenu", "huiiihp", NULL },
    { "TrackPopupMenuEx", "huiihp", NULL },
    { "GetSystemMenu", "hu", NULL },
    { "EnableMenuItem", "huu", NULL },
    { "DeleteMenu", "huu", NULL },
    { "RemoveMenu", "huu", NULL },
    { "SetWindowsHookExW", "ipmu", NULL },
    { "SetWindowsHookExA", "ipmu", NULL },
    { "UnhookWindowsHookEx", "h", NULL },
    { "CallNextHookEx", "hiui", NULL },
    { "ExitWindowsEx", "uu", NULL },
    { "RegisterClassW", "p", (void *)u32_RegisterClassW },
    { "RegisterClassA", "p", (void *)u32_RegisterClassA },
    { "RegisterClassExW", "p", (void *)u32_RegisterClassExW },
    { "RegisterClassExA", "p", (void *)u32_RegisterClassExA },
    { "GetClassInfoW", "hpp", (void *)u32_GetClassInfoW },
    { "GetClassInfoA", "hpp", (void *)u32_GetClassInfoA },
    { "GetClassInfoExW", "hpp", (void *)u32_GetClassInfoExW },
    { "GetClassInfoExA", "hpp", (void *)u32_GetClassInfoExA },
    { "UnregisterClassW", "pm", NULL },
    { "UnregisterClassA", "pm", NULL },
    { "CallWindowProcW", "uhuui", (void *)u32_CallWindowProc },
    { "CallWindowProcA", "uhuui", (void *)u32_CallWindowProc },
    { "DefWindowProcW", "huui", NULL },
    { "DefWindowProcA", "huui", NULL },
    { "DefDlgProcW", "huui", NULL },
    { "DefDlgProcA", "huui", NULL },
    { "CreateWindowExW", "uppuiiiihhmp", NULL },
    { "CreateWindowExA", "uppuiiiihhmp", NULL },
    { "GetMessageW", "phuu", (void *)u32_GetMessage },
    { "GetMessageA", "phuu", (void *)u32_GetMessage },
    { "PeekMessageW", "phuuu", (void *)u32_PeekMessage },
    { "PeekMessageA", "phuuu", (void *)u32_PeekMessage },
    { "DispatchMessageW", "p", (void *)u32_DispatchMessage },
    { "DispatchMessageA", "p", (void *)u32_DispatchMessage },
    { "TranslateMessage", "p", (void *)u32_TranslateMessage },
    { "IsDialogMessageW", "hp", (void *)u32_IsDialogMessage },
    { "IsDialogMessageA", "hp", (void *)u32_IsDialogMessage },
    { "IsDialogMessage", "hp", (void *)u32_IsDialogMessage },
    { "BeginPaint", "hp", (void *)u32_BeginPaint },
    { "EndPaint", "hp", (void *)u32_EndPaint },
    { "OpenThreadToken", "huuo", NULL },
    { "GetTokenInformation", "hipup", NULL },
    { "EqualSid", "pp", NULL },
    { "GetLengthSid", "p", NULL },
    { "IsValidSid", "p", NULL },
    { "CheckTokenMembership", "hpp", NULL },
    { "AllocateAndInitializeSid", "puuuuuuuuup", (void *)a32_AllocateAndInitializeSid },
    { "FreeSid", "p", (void *)a32_FreeSid },
    { "AllowSetForegroundWindow", "u", NULL },
    { "LockSetForegroundWindow", "u", NULL },
    { "GetWindowThreadProcessId", "hp", NULL },
    { "GetUserNameExW", "ipp", NULL },
    { "GetUserNameExA", "ipp", NULL },
    { "CloseHandle", "h", NULL },
    { "GetModuleHandleA", "p", (void *)k32_GetModuleHandleA },
    { "GetProcAddress", "pp", (void *)k32_GetProcAddress },
    { "LoadLibraryA", "p", (void *)k32_LoadLibraryA },
    { "VirtualAlloc", "uuuu", (void *)k32_VirtualAlloc },
    { "VirtualFree", "uuu", (void *)k32_VirtualFree },
    { "VirtualProtect", "uuup", (void *)k32_VirtualProtect },
    { "LoadLibraryW", "p", (void *)k32_LoadLibraryW },
    { "wsprintfW", "V", (void *)u32_wsprintfW },        /* cdecl varargs: the caller pops */
    { "wsprintfA", "V", (void *)u32_wsprintfA },
    { "LoadLibraryExW", "phu", (void *)k32_LoadLibraryExW },
    { "LoadLibraryExA", "phu", (void *)k32_LoadLibraryExA },
    { "GetFullPathNameW", "pupp", (void *)k32_GetFullPathNameW32 },
    { "GetFullPathNameA", "pupp", (void *)k32_GetFullPathNameA32 },
    { "SetErrorMode", "u", NULL },
    { "IsProcessorFeaturePresent", "u", NULL },
    { "IsWow64Process", "hp", (void *)k32_IsWow64Process32 },
    { "IsWow64Process2", "hpp", (void *)k32_IsWow64Process2_32 },
    { "VerifyVersionInfoW", "puuu", NULL },
    { "VerSetConditionMask", "uuuu", NULL },
    { "ShellExecuteExW", "p", (void *)sh_ShellExecuteExW },
    { "MessageBoxIndirectW", "p", (void *)u32_MessageBoxIndirectW },
    { "LoadImageW", "mpuiiu", NULL },
    { "LoadImageA", "mpuiiu", NULL },
    { "GetDC", "h", NULL },
    { "ReleaseDC", "hh", NULL },
    { "GetDeviceCaps", "hi", NULL },
    { "CreateFontIndirectW", "p", NULL },
    { "SelectObject", "hh", NULL },
    { "DeleteObject", "h", NULL },
    { "CreateBrushIndirect", "p", NULL },
    { "SetBkMode", "hi", NULL },
    { "SetBkColor", "hu", NULL },
    { "SetTextColor", "hu", NULL },
    { "GetWindowLongPtrW", "hi", NULL },
    /* the registry: winrun has none to read or write yet (every key is absent, writes refused) */
    { "AdjustTokenPrivileges", "huppp" "p", (void *)k32_true1 },
    { "LookupPrivilegeValueW", "ppp", (void *)adv_LookupPrivilegeValue },
    { "SetFileSecurityW", "pup", (void *)k32_true1 },
    { "OpenProcessToken", "huo", NULL },
    { "GetTempFileNameW", "ppup", NULL },
    { "GetTempFileNameA", "ppup", NULL },
    { "lstrcatW", "pp", (void *)s_lstrcatW },
    { "lstrcpyW", "pp", (void *)s_lstrcpyW },
    { "lstrcpyA", "pp", (void *)s_lstrcpyA },
    { "lstrcmpiA", "pp", (void *)s_lstrcmpiA },
    { "MulDiv", "iii", (void *)s_MulDiv },
    { "CompareFileTime", "pp", (void *)s_CompareFileTime },
    { "CharNextW", "p", (void *)s_CharNextW },
    { "CharNextA", "p", (void *)s_CharNextA },
    { "CharPrevW", "pp", (void *)s_CharPrevW },
    { "SHGetFileInfoW", "puppu", (void *)sh_SHGetFileInfo },
    { "SHGetFileInfoA", "puppu", (void *)sh_SHGetFileInfo },
    { "ShellExecuteW", "hppppi", NULL },
    { "ShellExecuteA", "hppppi", NULL },
    { "CoInitialize", "p", NULL },
    { "CoInitializeEx", "pu", NULL },
    { "CoUninitialize", "", NULL },
    { "OleInitialize", "p", NULL },
    { "OleUninitialize", "", NULL },
    { "CoTaskMemAlloc", "u", (void *)crt_malloc },
    { "CoTaskMemFree", "p", (void *)crt_free },
    { "CoTaskMemRealloc", "pu", (void *)ole_CoTaskMemRealloc },
    { "CoCreateInstance", "ppupp", (void *)ole_CoCreateInstance },
    { "InitCommonControls", "", NULL },
    { "InitCommonControlsEx", "p", NULL },
    { "lstrcpynW", "ppi", (void *)k32_lstrcpynW32 },
    { "lstrcpynA", "ppi", (void *)k32_lstrcpynA32 },
    { "lstrcatA", "pp", NULL },
    { "lstrcmpW", "pp", NULL },
    { "lstrcmpA", "pp", NULL },
    { "SearchPathW", "pppupp", NULL },
    { "GetShortPathNameW", "ppu", NULL },
    { "GetLongPathNameW", "ppu", NULL },
    { "GetDiskFreeSpaceW", "ppppp", NULL },
    { "GetDiskFreeSpaceA", "ppppp", NULL },
    { "GetPrivateProfileStringW", "ppppup", NULL },
    { "GetPrivateProfileIntW", "ppip", NULL },
    { "GetPrivateProfileIntA", "ppip", NULL },
    { "WritePrivateProfileStringW", "pppp", NULL },
    { "GetFileTime", "hppp", NULL },
    { "SetFileAttributesW", "pu", NULL },
    { "CreateProcessA", "ppssuuppp" "p", (void *)k32_CreateProcess32A },
    { "CreateProcessW", "ppssuuppp" "p", (void *)k32_CreateProcess32W },
    { "GetExitCodeProcess", "hp", NULL },
    { "TerminateProcess", "hu", NULL },
    { "MapViewOfFile", "huuuu", (void *)k32_MapViewOfFile32 },
    { "MapViewOfFileEx", "huuuup", (void *)k32_MapViewOfFileEx32 },
    { "UnmapViewOfFile", "p", NULL },
    { "FlushViewOfFile", "pu", NULL },
    { "CreateFileMappingA", "hsuuup", NULL },
    { "CreateFileMappingW", "hsuuup", NULL },
    { "OpenFileMappingW", "uup", NULL },
    /* oleaut32: strings and variants in 32-bit memory */
    { "SysAllocStringLen", "pu", (void *)oa_SysAllocStringLen },
    { "SysAllocString", "p", (void *)oa_SysAllocString },
    { "SysAllocStringByteLen", "pu", (void *)oa_SysAllocStringByteLen },
    { "SysFreeString", "p", (void *)oa_SysFreeString },
    { "SysStringLen", "p", (void *)oa_SysStringLen },
    { "SysStringByteLen", "p", (void *)oa_SysStringByteLen },
    { "SysReAllocStringLen", "ppu", (void *)oa_SysReAllocStringLen },
    { "SysReAllocString", "pp", (void *)oa_SysReAllocString },
    { "VariantInit", "p", (void *)oa_VariantInit },
    { "VariantClear", "p", (void *)oa_VariantClear },
    { "VariantCopy", "pp", (void *)oa_VariantCopy },
    { "DialogBoxParamW", "mpupu", (void *)u32_DialogBoxParamW },
    { "DialogBoxParamA", "mpupu", (void *)u32_DialogBoxParamA },
    { "DialogBoxIndirectParamW", "mpupu", (void *)u32_DialogBoxIndirectParam },
    { "DialogBoxIndirectParamA", "mpupu", (void *)u32_DialogBoxIndirectParam },
    { "CreateDialogParamW", "mpupu", (void *)u32_CreateDialogParamW },
    { "CreateDialogParamA", "mpupu", (void *)u32_CreateDialogParamA },
    { "CreateDialogIndirectParamW", "mpupu", (void *)u32_CreateDialogIndirectParam },
    { "CreateDialogIndirectParamA", "mpupu", (void *)u32_CreateDialogIndirectParam },
    /* user32: handles and 32-bit values as they are */
    { "EndDialog", "hi", NULL },
    { "SetTimer", "huup", (void *)u32_SetTimer },
    { "LoadIconA", "mp", NULL },
    { "LoadIconW", "mp", NULL },
    { "LoadCursorA", "mp", NULL },
    { "LoadCursorW", "mp", NULL },
    { "SetCursor", "h", NULL },
    { "IsIconic", "h", NULL },
    { "GetSysColor", "i", NULL },
    { "GetSysColorBrush", "i", NULL },
    { "GetDesktopWindow", "", NULL },
    { "GetForegroundWindow", "", NULL },
    { "GetActiveWindow", "", NULL },
    { "SetActiveWindow", "h", NULL },
    { "BringWindowToTop", "h", NULL },
    { "RedrawWindow", "hppu", NULL },
    { "SetDlgItemInt", "hiui", NULL },
    { "GetDlgItemInt", "hipi", NULL },
    { "SetWindowLongA", "hiu", (void *)u32_SetWindowLong },
    { "SetWindowLongW", "hiu", (void *)u32_SetWindowLong },
    { "GetWindowLongA", "hi", (void *)u32_GetWindowLong },
    { "GetWindowLongW", "hi", (void *)u32_GetWindowLong },
    { "GetDlgItem", "hi", NULL },
    { "GetDlgCtrlID", "h", NULL },
    { "SetDlgItemTextW", "hip", NULL },
    { "SetDlgItemTextA", "hip", NULL },
    { "GetDlgItemTextW", "hipi", NULL },
    { "GetDlgItemTextA", "hipi", NULL },
    { "SendDlgItemMessageW", "hiuuu", NULL },
    { "SendDlgItemMessageA", "hiuuu", NULL },
    { "CheckDlgButton", "hiu", NULL },
    { "IsDlgButtonChecked", "hi", NULL },
    { "SendMessageW", "huuu", NULL },
    { "SendMessageA", "huuu", NULL },
    { "PostMessageW", "huuu", NULL },
    { "PostMessageA", "huuu", NULL },
    { "SetWindowTextW", "hp", NULL },
    { "SetWindowTextA", "hp", NULL },
    { "GetWindowTextW", "hpi", NULL },
    { "GetWindowTextA", "hpi", NULL },
    { "ShowWindow", "hi", NULL },
    { "EnableWindow", "hu", NULL },
    { "IsWindow", "h", NULL },
    { "IsWindowVisible", "h", NULL },
    { "DestroyWindow", "h", NULL },
    { "SetFocus", "h", NULL },
    { "GetParent", "h", NULL },
    { "SetForegroundWindow", "h", NULL },
    { "UpdateWindow", "h", NULL },
    { "InvalidateRect", "hpu", NULL },
    { "GetClientRect", "hp", NULL },
    { "GetWindowRect", "hp", NULL },
    { "MoveWindow", "hiiiiu", NULL },
    { "SetWindowPos", "hhiiiiu", NULL },
    { "GetSystemMetrics", "i", NULL },
    { "MapDialogRect", "hp", NULL },
    { "GetDialogBaseUnits", "", NULL },
    { "KillTimer", "hu", NULL },
    { "PostQuitMessage", "i", NULL },
    { "MessageBeep", "u", NULL },
    { "CreateThread", "suppup", (void *)k32_CreateThread32 },
    { "ExitThread", "u", (void *)k32_ExitThread32 },
    { "WaitForMultipleObjects", "upuu", (void *)k32_WaitForMultipleObjects32 },
    { "_beginthreadex", "suppup", (void *)k32_CreateThread32 },
    { "_beginthread", "pup", (void *)crt_beginthread },
    { "_endthreadex", "u", (void *)k32_ExitThread32 },
    { "_endthread", "", (void *)k32_EndThread32 },
    { "GetExitCodeThread", "hp", NULL },
    { "ResumeThread", "h", NULL },
    { "GetModuleFileNameA", "upu", (void *)k32_GetModuleFileNameA },
    { "GetModuleFileNameW", "upu", (void *)k32_GetModuleFileNameW },
    { "SetDefaultDllDirectories", "u", (void *)k32_true1 },     /* where DLLs load from: winrun's own */
    { "SetDllDirectoryA", "p", (void *)k32_true1 },
    { "SetDllDirectoryW", "p", (void *)k32_true1 },
    { "FindFirstStreamW", "pupu", (void *)k32_FindFirstStreamW },
    { "FindNextStreamW", "hp", (void *)k32_FindNextStreamW },
    { "FindResourceA", "mpp", (void *)k32_FindResourceA },
    { "FindResourceW", "mpp", (void *)k32_FindResourceW },
    { "FindResourceExA", "mppu", (void *)k32_FindResourceExA },
    { "FindResourceExW", "mppu", (void *)k32_FindResourceExW },
    { "LoadResource", "mp", (void *)k32_LoadResource },
    { "LockResource", "p", (void *)k32_LockResource },
    { "SizeofResource", "mp", (void *)k32_SizeofResource },
    { "LoadStringA", "mupi", (void *)u32_LoadStringA },
    { "LoadStringW", "mupi", (void *)u32_LoadStringW },
    { "GetModuleHandleW", "p", (void *)k32_GetModuleHandleW },
    { "FreeLibrary", "p", (void *)k32_FreeLibrary },
    { "GetCommandLineA", "", (void *)p32_GetCommandLineA },
    { "GetCommandLineW", "", (void *)p32_GetCommandLineW },
    { "GetSystemInfo", "p", (void *)k32_GetSystemInfo },
    { "GetNativeSystemInfo", "p", (void *)k32_GetNativeSystemInfo32 },
    { "GlobalMemoryStatus", "p", (void *)k32_GlobalMemoryStatus },
    { "GetProcessAffinityMask", "hpp", (void *)k32_GetProcessAffinityMask },
    { "GetStartupInfoA", "p", (void *)k32_GetStartupInfoA },
    { "GetStartupInfoW", "p", (void *)k32_GetStartupInfoA },
    { "InterlockedExchange", "pu", (void *)k32_InterlockedExchange },
    { "InterlockedIncrement", "p", (void *)k32_InterlockedIncrement },
    { "InterlockedDecrement", "p", (void *)k32_InterlockedDecrement },
    { "InterlockedExchangeAdd", "pu", (void *)k32_InterlockedExchangeAdd },
    { "InterlockedCompareExchange", "puu", (void *)k32_InterlockedCompareExchange },
    { "InitializeCriticalSection", "p", (void *)k32_InitializeCriticalSection },
    { "InitializeCriticalSectionAndSpinCount", "pu", (void *)k32_InitializeCriticalSectionAndSpinCount },
    { "InitializeCriticalSectionEx", "puu", (void *)k32_InitializeCriticalSectionAndSpinCount },
    { "EnterCriticalSection", "p", (void *)k32_EnterCriticalSection },
    { "TryEnterCriticalSection", "p", (void *)k32_TryEnterCriticalSection },
    { "LeaveCriticalSection", "p", (void *)k32_LeaveCriticalSection },
    { "DeleteCriticalSection", "p", (void *)k32_DeleteCriticalSection },
    { "GetProcessHeap", "", (void *)k32_GetProcessHeap },
    { "HeapCreate", "uuu", (void *)k32_HeapCreate },
    { "HeapDestroy", "u", (void *)k32_HeapDestroy },
    { "HeapAlloc", "uuu", (void *)k32_HeapAlloc },
    { "HeapFree", "uup", (void *)k32_HeapFree },
    { "HeapReAlloc", "uupu", (void *)k32_HeapReAlloc },
    { "HeapSize", "uup", (void *)k32_HeapSize },
    { "LocalAlloc", "uu", (void *)k32_LocalAlloc },
    { "LocalFree", "p", (void *)k32_LocalFree },
    { "LocalReAlloc", "puu", (void *)k32_LocalReAlloc },
    { "LocalSize", "p", (void *)k32_LocalSize },
    { "LocalLock", "p", (void *)k32_LocalLock },
    { "LocalUnlock", "p", (void *)k32_LocalUnlock },
    { "GlobalAlloc", "uu", (void *)k32_LocalAlloc },
    { "GlobalFree", "p", (void *)k32_LocalFree },
    { "GlobalReAlloc", "puu", (void *)k32_LocalReAlloc },
    { "GlobalSize", "p", (void *)k32_LocalSize },
    { "GlobalLock", "p", (void *)k32_LocalLock },
    { "GlobalUnlock", "p", (void *)k32_LocalUnlock },
    /* the C runtime (msvcrt and its kin: cdecl, see is_cdecl) */
    { "malloc", "u", (void *)crt_malloc },
    { "qsort", "puup", (void *)crt_qsort },
    { "calloc", "uu", (void *)crt_calloc },
    { "realloc", "pu", (void *)crt_realloc },
    { "free", "p", (void *)crt_free },
    { "_msize", "p", (void *)crt_msize },
    { "_strdup", "p", (void *)crt_strdup },
    { "_wcsdup", "p", (void *)crt_wcsdup },
    { "??2@YAPAXI@Z", "u", (void *)crt_malloc },         /* operator new */
    { "??3@YAXPAX@Z", "p", (void *)crt_free },           /* operator delete */
    { "??_U@YAPAXI@Z", "u", (void *)crt_malloc },        /* new[] */
    { "??_V@YAXPAX@Z", "p", (void *)crt_free },          /* delete[] */
    { "__set_app_type", "i", (void *)crt_nothing },
    { "__setusermatherr", "p", (void *)crt_nothing },
    { "__p__fmode", "", (void *)crt_p_fmode },
    { "__p__commode", "", (void *)crt_p_commode },
    { "_controlfp", "uu", (void *)crt_controlfp },
    { "__getmainargs", "ppppp", (void *)crt_getmainargs },
    { "__wgetmainargs", "ppppp", (void *)crt_wgetmainargs },
    /* there for the exception machinery; stop the program if called */
    { "_except_handler3", NULL, (void *)stop_here },
    { "_except_handler4_common", NULL, (void *)stop_here },
    { "__CxxFrameHandler", NULL, (void *)stop_here },
    { "__CxxFrameHandler3", NULL, (void *)stop_here },
    { "_CxxThrowException", NULL, (void *)stop_here },
    { "_XcptFilter", NULL, (void *)stop_here },
    { "?terminate@@YAXXZ", NULL, (void *)stop_here },
    { "??1type_info@@UAE@XZ", NULL, (void *)stop_here },
    { "_purecall", NULL, (void *)stop_here },
    { "RaiseException", NULL, (void *)stop_here },
    /* winrun's own: arguments as they are (handles, values, pointers to
     * structures that look the same in 32 and 64 bits) */
    { "AreFileApisANSI", "", NULL },
    { "GlobalMemoryStatusEx", "p", NULL },
    { "GetTickCount64", "", NULL },
    { "GetDiskFreeSpaceExW", "pppp", NULL },
    { "GetDiskFreeSpaceExA", "pppp", NULL },
    { "GetFileSizeEx", "hp", NULL },
    { "SetFilePointerEx", "hiipu", NULL },
    { "MoveFileW", "pp", NULL },
    { "MoveFileExW", "ppu", NULL },
    { "CopyFileW", "ppu", NULL },
    { "GetLocalTime", "p", NULL },
    { "GetSystemTime", "p", NULL },
    { "FileTimeToSystemTime", "pp", NULL },
    { "SystemTimeToFileTime", "pp", NULL },
    { "FileTimeToLocalFileTime", "pp", NULL },
    { "LocalFileTimeToFileTime", "pp", NULL },
    { "GetUserDefaultLCID", "", NULL },
    { "GetUserDefaultUILanguage", "", NULL },
    { "GetSystemDefaultLCID", "", NULL },
    { "GetEnvironmentVariableW", "ppu", NULL },
    { "SetEnvironmentVariableW", "pp", NULL },
    { "ExpandEnvironmentStringsW", "ppu", NULL },
    { "lstrlenW", "p", NULL },
    { "lstrcmpiW", "pp", NULL },
    { "CharUpperW", "p", NULL },
    { "MessageBoxA", "hppu", NULL },
    { "MessageBoxW", "hppu", NULL },
    { "CreateDirectoryA", "ps", NULL },
    { "CreateDirectoryW", "ps", NULL },
    { "CreateEventA", "suup", NULL },
    { "CreateEventW", "suup", NULL },
    { "CreateFileA", "puusuuh", NULL },
    { "CreateFileW", "puusuuh", NULL },
    { "DeleteFileA", "p", NULL },
    { "DeleteFileW", "p", NULL },
    { "FindClose", "h", NULL },
    { "FindFirstFileA", "pp", NULL },
    { "FindFirstFileW", "pp", NULL },
    { "FindNextFileA", "hp", NULL },
    { "FindNextFileW", "hp", NULL },
    { "FlushFileBuffers", "h", NULL },
    { "GetACP", "", NULL },
    { "GetCurrentDirectoryA", "up", NULL },
    { "GetCurrentDirectoryW", "up", NULL },
    { "GetCurrentProcess", "", NULL },
    { "GetCurrentThread", "", NULL },
    { "GetFileAttributesA", "p", NULL },
    { "GetFileAttributesW", "p", NULL },
    { "GetFileInformationByHandle", "hp", NULL },
    { "GetFileSize", "hp", NULL },
    { "GetFileType", "h", NULL },
    { "GetOEMCP", "", NULL },
    { "GetSystemDirectoryA", "pu", NULL },
    { "GetSystemDirectoryW", "pu", NULL },
    { "GetSystemTimeAsFileTime", "p", NULL },
    { "GetTempPathA", "up", NULL },
    { "GetTempPathW", "up", NULL },
    { "GetVersion", "", NULL },
    { "GetVersionExA", "p", NULL },
    { "GetVersionExW", "p", NULL },
    { "GetWindowsDirectoryA", "pu", NULL },
    { "GetWindowsDirectoryW", "pu", NULL },
    { "MultiByteToWideChar", "uupipi", NULL },
    { "QueryPerformanceCounter", "p", NULL },
    { "QueryPerformanceFrequency", "p", NULL },
    { "RemoveDirectoryA", "p", NULL },
    { "RemoveDirectoryW", "p", NULL },
    { "ResetEvent", "h", NULL },
    { "SetCurrentDirectoryA", "p", NULL },
    { "SetCurrentDirectoryW", "p", NULL },
    { "SetEndOfFile", "h", NULL },
    { "SetEvent", "h", NULL },
    { "SetFileAttributesA", "pu", NULL },
    { "SetFileAttributesW", "pu", NULL },
    { "SetFilePointer", "hipu", NULL },
    { "SetFileTime", "hppp", NULL },
    { "WaitForSingleObject", "hu", NULL },
    { "WideCharToMultiByte", "uupipipp", NULL },
    { "_exit", "i", NULL },
    { "exit", "i", NULL },
    { "abort", "", NULL },
    { "memcmp", "ppu", NULL },
    { "memcpy", "ppu", NULL },
    { "memmove", "ppu", NULL },
    { "memset", "piu", NULL },
    { "strcat", "pp", NULL },
    { "strchr", "pi", NULL },
    { "strcmp", "pp", NULL },
    { "strcpy", "pp", NULL },
    { "strlen", "p", NULL },
    { "strncmp", "ppu", NULL },
    { "strncpy", "ppu", NULL },
    { "strrchr", "pi", NULL },
    { "strstr", "pp", NULL },
    { "_stricmp", "pp", NULL },
    { "_wcsicmp", "pp", NULL },
    { "wcscat", "pp", NULL },
    { "wcschr", "pi", NULL },
    { "wcscmp", "pp", NULL },
    { "wcscpy", "pp", NULL },
    { "wcslen", "p", NULL },
    { "wcsncmp", "ppu", NULL },
    { "wcsncpy", "ppu", NULL },
    { "wcsrchr", "pi", NULL },
    { "wcsstr", "pp", NULL },
    { "tolower", "i", NULL },
    { "toupper", "i", NULL },
    { "towlower", "u", NULL },
    { "towupper", "u", NULL },
    { "atoi", "p", NULL },
    { "ExitProcess", "u", NULL },
    { "GetCurrentProcessId", "", NULL },
    { "GetCurrentThreadId", "", NULL },
    { "GetLastError", "", NULL },
    { "GetStdHandle", "u", NULL },
    { "GetTickCount", "", NULL },
    { "OutputDebugStringA", "p", NULL },
    { "ReadFile", "hpupp", NULL },
    { "SetLastError", "u", NULL },
    { "Sleep", "u", NULL },
    { "WriteConsoleA", "hpupp", NULL },
    { "WriteFile", "hpupp", NULL },
    { "lstrlenA", "p", NULL },
};

#define MAX_IMPORTS 2048
struct import32 { const char *dll, *name; void *fn; const char *sig; int cdecl; };
static struct import32 imports[MAX_IMPORTS];
static int nimports;
static pthread_mutex_t imports_lock = PTHREAD_MUTEX_INITIALIZER;   /* GetProcAddress from threads */

/* the low page: stubs, the dispatcher and its variables */
#define LOW_SIZE 0x20000
#define LOW_DISP 0x0000
#define LOW_VARS 0x0100     /* the dispatcher's variables, below */
#define LOW_EXIT 0x0180     /* where the program's entry returns to */
#define LOW_TEXIT 0x01a0    /* and a thread's start routine */
#define LOW_CBRET 0x01c0    /* 32-bit: where a callback returns to (call32) */
#define LOW_CBLAND 0x01d0   /* 64-bit: and on into call32 again */
/* +0 the 64-bit stack, +8 pe32_dispatch, +16 eax to return, +20 esp to
 * return to, +24 eip and +28 the 32-bit selector (the far pointer back),
 * +32 the dispatcher's far pointer (offset, 64-bit selector), +40 the
 * program's entry and +44 the 32-bit selector, +48 its stack, +56 the FS
 * base of winrun's own code (its thread-local storage), +64 the 32-bit
 * thread block's (what fs: means to the program). */
#define V_STACK64 0
#define V_ENTRY   8
#define V_EAX     16
#define V_ESP     20
#define V_BACK    24
#define V_DISP    32
#define V_START   40
#define V_STACK32 48
#define V_TLS64   56
#define V_TEB32   64
#define V_CBRSP   72        /* call32: its 64-bit stack, */
#define V_CBCONT  80        /* where it goes on, */
#define V_CUR     88        /* the lowest 32-bit esp in use (a callback's frame goes below), */
#define V_CBGO    96        /* the 32-bit function and selector, */
#define V_CBESP   104       /* and the esp to call it with */
#define G_CBLAND  48        /* (in the low page's own variables: LOW_CBLAND's far pointer) */
#define TB_VARS 0x1000     /* in a thread's block: its TEB, then these variables */
#define TB_SIZE 0x2000
#define LOW_STUB 0x0300     /* 16 bytes each */
static uint8_t *low;
static uint32_t image32;      /* the program's base: GetModuleHandleA(NULL) */
static uint32_t res_rva, res_size;   /* its resources */
static const char *exe_path;         /* and its file */

/* The C runtime's functions are cdecl (the caller pops the arguments);
 * the system DLLs' are stdcall. */
static int is_cdecl(const char *dll)
{
    char b[64];
    w64_dll_base(dll, b, sizeof b);
    return !strncmp(b, "msvcr", 5) || !strncmp(b, "msvcp", 5) || !strcmp(b, "ucrtbase") ||
           !strncmp(b, "vcruntime", 9) || !strncmp(b, "api-ms-win-crt-", 15);
}

/* Imports that are not calls into winrun: the C runtime's variables and
 * a few helpers that must run as 32-bit code (they call the program's own
 * functions, or set up its frames).  Their addresses go in the import
 * table as they are. */
static uint8_t *native;      /* low memory: the helpers' code, then the variables */
#define NAT_INITTERM   0x00
#define NAT_INITTERM_E 0x20
#define NAT_EH_PROLOG  0x50
#define NAT_ACMDLN     0x80
#define NAT_WCMDLN     0x84
#define NAT_FMODE      0x88
#define NAT_COMMODE    0x8c
#define NAT_ADJUST     0x90

static void build_native(void)
{
    native = h32_alloc(256, 1);
    if (!native) w64_die("32비트 도우미에 쓸 메모리가 없습니다", "no memory for the 32-bit helpers");
    /* _initterm(begin, end): call each non-null function pointer */
    static const uint8_t initterm[] = {
        0x56, 0x57, 0x8b, 0x74, 0x24, 0x0c, 0x8b, 0x7c, 0x24, 0x10,     /* push esi; push edi; esi,edi = args */
        0x39, 0xfe, 0x73, 0x0d,                                         /* cmp esi,edi; jae done */
        0x8b, 0x06, 0x85, 0xc0, 0x74, 0x02, 0xff, 0xd0,                 /* mov eax,[esi]; test; jz; call eax */
        0x83, 0xc6, 0x04, 0xeb, 0xef,                                   /* add esi,4; jmp loop */
        0x5f, 0x5e, 0xc3,                                               /* pop edi; pop esi; ret */
    };
    /* _initterm_e: the same, stopping at a function that returns non-zero */
    static const uint8_t initterm_e[] = {
        0x56, 0x57, 0x8b, 0x74, 0x24, 0x0c, 0x8b, 0x7c, 0x24, 0x10,
        0x31, 0xc0,                                                     /* xor eax,eax */
        0x39, 0xfe, 0x73, 0x11,                                         /* cmp esi,edi; jae done */
        0x8b, 0x06, 0x85, 0xc0, 0x74, 0x06, 0xff, 0xd0,                 /* mov eax,[esi]; test; jz next; call */
        0x85, 0xc0, 0x75, 0x05,                                         /* test eax,eax; jnz done */
        0x83, 0xc6, 0x04, 0xeb, 0xeb,                                   /* next: add esi,4; jmp loop */
        0x5f, 0x5e, 0xc3,
    };
    /* _EH_prolog: eax the handler; sets up the C++ exception frame */
    static const uint8_t eh_prolog[] = {
        0x6a, 0xff, 0x50,                                               /* push -1; push eax */
        0x64, 0xa1, 0, 0, 0, 0, 0x50,                                   /* mov eax,fs:[0]; push eax */
        0x8b, 0x44, 0x24, 0x0c,                                         /* mov eax,[esp+12] */
        0x64, 0x89, 0x25, 0, 0, 0, 0,                                   /* mov fs:[0],esp */
        0x89, 0x6c, 0x24, 0x0c, 0x8d, 0x6c, 0x24, 0x0c,                 /* mov [esp+12],ebp; lea ebp,[esp+12] */
        0x50, 0xc3,                                                     /* push eax; ret */
    };
    memcpy(native + NAT_INITTERM, initterm, sizeof initterm);
    memcpy(native + NAT_INITTERM_E, initterm_e, sizeof initterm_e);
    memcpy(native + NAT_EH_PROLOG, eh_prolog, sizeof eh_prolog);
}

static uint32_t native_of(const char *name)
{
    static const struct { const char *name; int off; } t[] = {
        { "_initterm", NAT_INITTERM }, { "_initterm_e", NAT_INITTERM_E }, { "_EH_prolog", NAT_EH_PROLOG },
        { "_acmdln", NAT_ACMDLN }, { "_wcmdln", NAT_WCMDLN }, { "_fmode", NAT_FMODE },
        { "_commode", NAT_COMMODE }, { "_adjust_fdiv", NAT_ADJUST },
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (!strcmp(t[i].name, name)) return (uint32_t)(uintptr_t)(native + t[i].off);
    return 0;
}

/* Functions some DLLs are imported from by number (oleaut32's always are) */
static const char *by_ordinal(const char *dll, uint32_t ord)
{
    char b[64];
    w64_dll_base(dll, b, sizeof b);
    if (!strcmp(b, "comctl32")) return ord == 17 ? "InitCommonControls" : NULL;
    if (!strcmp(b, "shlwapi")) return ord == 437 ? "IsOS" : NULL;
    if (strcmp(b, "oleaut32")) return NULL;
    switch (ord) {
    case 2: return "SysAllocString";
    case 3: return "SysReAllocString";
    case 4: return "SysAllocStringLen";
    case 5: return "SysReAllocStringLen";
    case 6: return "SysFreeString";
    case 7: return "SysStringLen";
    case 8: return "VariantInit";
    case 9: return "VariantClear";
    case 10: return "VariantCopy";
    case 149: return "SysStringByteLen";
    case 150: return "SysAllocStringByteLen";
    }
    return NULL;
}

static int sig_at(const char *name)
{
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++)
        if (!strcmp(sigs[i].name, name)) return (int)i;
    return -1;
}

static const char *sig_of(const char *name)
{
    int i = sig_at(name);
    return i < 0 ? NULL : sigs[i].sig;
}

static int done_here(const char *name)
{
    int i = sig_at(name);
    return (i >= 0 && sigs[i].fn) || native_of(name) || !strcmp(name, "_initterm") || !strcmp(name, "_EH_prolog") ||
           !strcmp(name, "_acmdln") || !strcmp(name, "_adjust_fdiv") || !strcmp(name, "_fmode") ||
           !strcmp(name, "_commode") || !strcmp(name, "_initterm_e") || !strcmp(name, "_wcmdln");
}

/* The function a 32-bit import calls: this file's own, or winrun's. */
static void *fn_of(const char *dll, const char *name)
{
    int i = sig_at(name);
    if (i >= 0 && sigs[i].fn) return sigs[i].fn;
    return w64_export_fn(dll, name);
}

typedef uint64_t (__attribute__((ms_abi)) *fn12)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t);     /* up to 14 arguments (CreateFont) */

void pe32_dispatch(uint32_t idx, uint64_t esp32, uint8_t *vars);
static __thread uint8_t *cur_vars;   /* the calling thread's variables, for callbacks */

void pe32_dispatch(uint32_t idx, uint64_t esp32, uint8_t *vars)
{
    uint32_t *teb = (uint32_t *)(vars - TB_VARS);
    uint8_t *outer_vars = cur_vars;
    uint32_t outer_cur = *(uint32_t *)(vars + V_CUR);
    cur_vars = vars;
    *(uint32_t *)(vars + V_CUR) = (uint32_t)esp32;      /* a callback's frame goes below this call's */
    w64_teb()->last_error = teb[0x34 / 4];   /* the program may set it itself (fs:[0x34]) */
    const uint32_t *st = (const uint32_t *)(uintptr_t)esp32;
    if (idx >= (uint32_t)__atomic_load_n(&nimports, __ATOMIC_ACQUIRE)) w64_die("32비트 호출 번호가 잘못됐습니다", "a bad 32-bit call number");
    struct import32 *im = &imports[idx];
    if (!im->fn || !im->sig) {
        fprintf(stderr, "winrun: 32비트 프로그램이 %s!%s를 불렀는데, %s\n", im->dll, im->name,
                im->fn ? "32비트로 넘기는 법을 아직 모릅니다" : "winrun에 없는 함수입니다");
        exit(127);
    }
    uint64_t a[14] = { 0 };
    struct { uint32_t len; uint32_t pad; uint64_t sd; uint32_t inherit; uint32_t pad2; } sa64[2];
    uint64_t out64[4] = { 0 };                          /* 'o': a HANDLE written back, 8 bytes in 64 bits, 4 in 32 */
    uint32_t *out32[4] = { 0 };
    int n = (int)strlen(im->sig), nsa = 0, nout = 0;
    if (im->sig[0] == 'V') {                            /* varargs: the argument list itself */
        a[0] = (uint64_t)(uintptr_t)(st + 1);
        n = 0;
    }
    for (int k = 0; k < n && k < 14; k++) {
        uint32_t v = st[1 + k];
        switch (im->sig[k]) {
        case 'i': case 'h': a[k] = (uint64_t)(int64_t)(int32_t)v; break;
        case 'm': a[k] = v == image32 ? 0 : v; break;      /* a module: the program's own is winrun's main one */
        case 's':                                           /* SECURITY_ATTRIBUTES: 12 bytes in 32 bits, 24 in 64 */
            if (v && nsa < 2) {
                const uint32_t *sa = (const uint32_t *)(uintptr_t)v;
                sa64[nsa] = (typeof(sa64[0])){ 24, 0, sa[1], sa[2], 0 };
                a[k] = (uint64_t)(uintptr_t)&sa64[nsa++];
            } else a[k] = 0;
            break;
        case 'o':
            if (v && nout < 4) {
                out32[nout] = (uint32_t *)(uintptr_t)v;
                out64[nout] = *out32[nout] ? (uint64_t)(int64_t)(int32_t)*out32[nout] : 0;
                a[k] = (uint64_t)(uintptr_t)&out64[nout++];
            } else a[k] = v;
            break;
        default: a[k] = v; break;
        }
    }
    if (w64_trace && st[1] > 0x10000 && (!strcmp(im->name, "FindFirstFileW") || !strcmp(im->name, "CreateFileW") ||
                                         !strcmp(im->name, "GetFileAttributesW") || !strcmp(im->name, "CreateProcessW"))) {
        char *x = w2u((const WCHAR *)(uintptr_t)st[1], -1);
        fprintf(stderr, "[32]   \"%s\"\n", x ? x : "");
        free(x);
    }
    if (w64_trace && !strcmp(im->name, "WriteFile") && st[2] > 0x10000 && st[3] > 4) {
        char *x = w2u((const WCHAR *)(uintptr_t)st[2], st[3] / 2 > 60 ? 60 : st[3] / 2);
        fprintf(stderr, "[32]   writes \"%s\"\n", x ? x : "");
        free(x);
    }
    if (w64_trace && (!strcmp(im->name, "lstrcmpiW") || !strcmp(im->name, "lstrcmpW")) && st[1] && st[2]) {
        char *x = w2u((const WCHAR *)(uintptr_t)st[1], -1), *y = w2u((const WCHAR *)(uintptr_t)st[2], -1);
        fprintf(stderr, "[32]   \"%s\" vs \"%s\"\n", x ? x : "", y ? y : "");
        free(x);
        free(y);
    }
    if (w64_trace)
        fprintf(stderr, "[32] %s!%s(%x %x %x %x)\n", im->dll, im->name, n > 0 ? st[1] : 0, n > 1 ? st[2] : 0,
                n > 2 ? st[3] : 0, n > 3 ? st[4] : 0);
    uint64_t r = ((fn12)im->fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
    for (int k = 0; k < nout; k++) *out32[k] = (uint32_t)out64[k];
    if (w64_trace) {
        if (im->fn == (void *)k32_GetProcAddress || im->fn == (void *)k32_LoadLibraryA)
            fprintf(stderr, "[32]   %s -> %x\n", st[1 + (im->fn == (void *)k32_GetProcAddress)] >= 0x10000 ?
                    (const char *)(uintptr_t)st[1 + (im->fn == (void *)k32_GetProcAddress)] : "(번호)", (uint32_t)r);
        else if ((im->fn == (void *)k32_LoadLibraryExW || im->fn == (void *)k32_LoadLibraryW ||
                  im->fn == (void *)k32_GetModuleHandleW) && st[1]) {
            char *u = w2u((const WCHAR *)(uintptr_t)st[1], -1);
            fprintf(stderr, "[32]   %s -> %x\n", u ? u : "", (uint32_t)r);
            free(u);
        } else if ((im->fn == (void *)k32_GetModuleHandleA || im->fn == (void *)k32_LoadLibraryExA) && st[1])
            fprintf(stderr, "[32]   %s -> %x\n", (const char *)(uintptr_t)st[1], (uint32_t)r);
        else
            fprintf(stderr, "[32]   -> %x\n", (uint32_t)r);
    }
    teb[0x34 / 4] = w64_teb()->last_error;
    cur_vars = outer_vars;
    *(uint32_t *)(vars + V_CUR) = outer_cur;
    *(uint32_t *)(vars + V_EAX) = (uint32_t)r;
    /* past the return address, and for stdcall the arguments */
    *(uint32_t *)(vars + V_ESP) = (uint32_t)(esp32 + 4 + (im->cdecl ? 0 : 4u * (uint32_t)n));
    *(uint32_t *)(vars + V_BACK) = st[0];                                     /* back to the caller */
}

static uint8_t *emit32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static uint32_t stub(int i);

static int fsgsbase;     /* user code may set the FS base itself (wrfsbase) */
static uint16_t sel32;   /* the 32-bit code selector */
static uint32_t peb32;   /* the process block, shared by the threads */
static uint32_t stack_reserve;

/* Each thread's block, below 4 GiB: its TEB (what fs: means to 32-bit
 * code), then a page of the dispatcher's variables for that thread (V_*;
 * the dispatcher finds them through the TEB's self pointer, fs:[0x18]). */

/* FS base := the thread's variable at off (r14 holds the variables):
 * wrfsbase, or arch_prctl(ARCH_SET_FS) where the CPU or kernel does not
 * allow it (clobbers rax, rcx, rdi, rsi, r11). */
static uint8_t *emit_fs(uint8_t *p, int off)
{
    if (fsgsbase) {
        *p++ = 0x49; *p++ = 0x8b; *p++ = 0x46; *p++ = (uint8_t)off;       /* mov rax,[r14+off] */
        static const uint8_t w[] = { 0xf3, 0x48, 0x0f, 0xae, 0xd0 };        /* wrfsbase rax */
        memcpy(p, w, sizeof w);
        return p + sizeof w;
    }
    *p++ = 0xb8; p = emit32(p, 158);                                       /* mov eax, SYS_arch_prctl */
    *p++ = 0xbf; p = emit32(p, 0x1002);                                    /* mov edi, ARCH_SET_FS */
    *p++ = 0x49; *p++ = 0x8b; *p++ = 0x76; *p++ = (uint8_t)off;           /* mov rsi,[r14+off] */
    *p++ = 0x0f; *p++ = 0x05;                                              /* syscall */
    return p;
}

/* The dispatcher, 64-bit code entered by the stubs' far jump with eax the
 * import's number and esp the 32-bit stack (return address, arguments).
 * The way back is a far jump too: a far return (lret) reads the stack in
 * a way some emulators (QEMU with SMAP) get wrong. */
static void build_low(uint16_t cs64, uint16_t cs32)
{
    uint32_t base = (uint32_t)(uintptr_t)low;
    uint8_t *p = low + LOW_DISP, *v = low + LOW_VARS;
    static const uint8_t a1[] = {
        0x41, 0x89, 0xe4, 0x41, 0x89, 0xc5,                             /* mov r12d,esp; mov r13d,eax */
        0x64, 0x8b, 0x04, 0x25, 0x18, 0, 0, 0,                          /* mov eax,fs:[0x18]: the TEB */
        0x4c, 0x8d, 0xb0, 0x00, 0x10, 0, 0,                             /* lea r14,[rax+TB_VARS] */
        0x49, 0x8b, 0x66, V_STACK64,                                    /* mov rsp,[r14+stack64] */
        0x57, 0x56,                                                     /* push rdi; push rsi */
    };
    memcpy(p, a1, sizeof a1); p += sizeof a1;
    p = emit_fs(p, V_TLS64);                                               /* winrun's FS */
    static const uint8_t a2[] = {
        0x44, 0x89, 0xef, 0x4c, 0x89, 0xe6, 0x4c, 0x89, 0xf2,           /* edi = number, rsi = esp, rdx = vars */
        0x41, 0xff, 0x56, V_ENTRY,                                      /* call [r14+entry]: pe32_dispatch */
    };
    memcpy(p, a2, sizeof a2); p += sizeof a2;
    p = emit_fs(p, V_TEB32);                                               /* the program's FS */
    static const uint8_t a3[] = {
        0x5e, 0x5f,                                                     /* pop rsi; pop rdi */
        0x41, 0x8b, 0x46, V_EAX,                                        /* mov eax,[r14+eax] */
        0x45, 0x8b, 0x66, V_ESP,                                        /* mov r12d,[r14+esp] */
        0x4c, 0x89, 0xe4,                                               /* mov rsp,r12 */
        0x41, 0xff, 0x6e, V_BACK,                                       /* jmp far [r14+back]: eip, cs32 */
    };
    memcpy(p, a3, sizeof a3); p += sizeof a3;
    if (p > low + LOW_VARS) w64_die("32비트 전환 코드가 너무 깁니다", "the 32-bit dispatcher is too long");
    emit32(v + V_DISP, base + LOW_DISP);                                   /* the stubs' far pointer */
    v[V_DISP + 4] = (uint8_t)cs64;
    v[V_DISP + 5] = (uint8_t)(cs64 >> 8);
    /* the returns from the entry and from a thread's start routine:
     * ExitProcess(eax), ExitThread(eax) */
    int exit_idx = -1, texit_idx = -1;
    for (int i = 0; i < nimports; i++)
        if (!strcmp(imports[i].name, "ExitProcess") && imports[i].fn) exit_idx = i;
    if (exit_idx < 0 && nimports < MAX_IMPORTS) {
        imports[nimports] = (struct import32){ "kernel32.dll", "ExitProcess",
                                               w64_export_fn("kernel32", "ExitProcess"), "u", 0 };
        exit_idx = nimports++;
    }
    if (nimports < MAX_IMPORTS) {
        imports[nimports] = (struct import32){ "kernel32.dll", "ExitThread", fn_of("kernel32", "ExitThread"), "u", 0 };
        texit_idx = nimports++;
    }
    for (int k = 0; k < 2; k++) {
        p = low + (k ? LOW_TEXIT : LOW_EXIT);
        *p++ = 0x50; *p++ = 0x6a; *p++ = 0x00;                             /* push eax; push 0 */
        *p++ = 0xb8; p = emit32(p, (uint32_t)(k ? texit_idx : exit_idx));  /* mov eax, number */
        *p++ = 0xff; *p++ = 0x2d; emit32(p, base + LOW_VARS + V_DISP);     /* jmp far [dispatcher] */
    }
    /* a callback's return: far to LOW_CBLAND, which restores call32's
     * stack and FS and jumps back into it, eax the result */
    p = low + LOW_CBRET;
    *p++ = 0xff; *p++ = 0x2d; emit32(p, base + LOW_VARS + G_CBLAND);       /* jmp far [land] */
    emit32(v + G_CBLAND, base + LOW_CBLAND);
    v[G_CBLAND + 4] = (uint8_t)cs64;
    v[G_CBLAND + 5] = (uint8_t)(cs64 >> 8);
    p = low + LOW_CBLAND;
    static const uint8_t l1[] = {
        0x41, 0x89, 0xc5,                                               /* mov r13d,eax */
        0x64, 0x8b, 0x04, 0x25, 0x18, 0, 0, 0,                          /* mov eax,fs:[0x18] */
        0x4c, 0x8d, 0xb0, 0x00, 0x10, 0, 0,                             /* lea r14,[rax+TB_VARS] */
        0x49, 0x8b, 0x66, V_CBRSP,                                      /* mov rsp,[r14+cbrsp] */
    };
    memcpy(p, l1, sizeof l1); p += sizeof l1;
    p = emit_fs(p, V_TLS64);
    static const uint8_t l2[] = {
        0x4c, 0x89, 0xf7,                                               /* mov rdi,r14 */
        0x44, 0x89, 0xe8,                                               /* mov eax,r13d */
        0x41, 0xff, 0x66, V_CBCONT,                                     /* jmp [r14+cbcont] */
    };
    memcpy(p, l2, sizeof l2); p += sizeof l2;
    if (p > low + LOW_STUB) w64_die("32비트 전환 코드가 너무 깁니다", "the 32-bit dispatcher is too long");
    for (int i = 0; i < nimports; i++)
        stub(i);
}

/* import i's stub: mov eax, i; jmp far [dispatcher] */
static uint32_t stub(int i)
{
    uint8_t *p = low + LOW_STUB + 16 * i;
    *p++ = 0xb8; p = emit32(p, (uint32_t)i);
    *p++ = 0xff; *p++ = 0x2d; emit32(p, (uint32_t)(uintptr_t)low + LOW_VARS + V_DISP);
    return (uint32_t)(uintptr_t)(low + LOW_STUB + 16 * i);
}

/* A thread's block for a 32-bit stack [stk, stk+ssize); NULL if no memory. */
static uint8_t *thread_block(uint8_t *stk, uint32_t ssize, void **mem)
{
    uint8_t *m = h32_alloc(TB_SIZE + 0x1000, 1);
    if (!m) return NULL;
    *mem = m;
    uint8_t *tb = (uint8_t *)(((uintptr_t)m + 0xfff) & ~(uintptr_t)0xfff);
    uint32_t teb = (uint32_t)(uintptr_t)tb, *t32 = (uint32_t *)tb;
    t32[0x00 / 4] = 0xffffffffu;                        /* ExceptionList: the end of the SEH chain */
    t32[0x04 / 4] = (uint32_t)(uintptr_t)(stk + ssize); /* StackBase */
    t32[0x08 / 4] = (uint32_t)(uintptr_t)stk;           /* StackLimit */
    t32[0x18 / 4] = teb;                                /* Self */
    t32[0x20 / 4] = (uint32_t)w64_teb()->client_pid;    /* ClientId */
    t32[0x24 / 4] = (uint32_t)w64_teb()->client_tid;
    t32[0x2c / 4] = teb + 0xe10;                        /* ThreadLocalStoragePointer: the TLS slots for now */
    t32[0x30 / 4] = peb32;
    uint8_t *vars = tb + TB_VARS;
    uint64_t tls64 = 0;
    syscall(SYS_arch_prctl, 0x1003 /* ARCH_GET_FS */, &tls64);
    *(uint64_t *)(vars + V_ENTRY) = (uint64_t)(uintptr_t)pe32_dispatch;
    *(uint64_t *)(vars + V_TLS64) = tls64;
    *(uint64_t *)(vars + V_TEB32) = teb;
    vars[V_BACK + 4] = (uint8_t)sel32;
    vars[V_BACK + 5] = (uint8_t)(sel32 >> 8);
    vars[V_START + 4] = (uint8_t)sel32;
    vars[V_START + 5] = (uint8_t)(sel32 >> 8);
    vars[V_CBGO + 4] = (uint8_t)sel32;
    vars[V_CBGO + 5] = (uint8_t)(sel32 >> 8);
    *(uint32_t *)(vars + V_CUR) = (uint32_t)(uintptr_t)(stk + ssize - 64);
    return tb;
}

/* Into 32-bit mode at the thread's V_START with esp V_STACK32: DS, ES and
 * FS the user data selector (a null one faults there), FS's base the
 * thread's TEB.  From the selector load on, winrun's own thread-local
 * storage is out of reach: no C code. */
static _Noreturn void enter32(uint8_t *vars)
{
    void *pv = vars;
    if (fsgsbase)
        __asm__ volatile(
            "mov %%rsp, %%rax\n\t"
            "and $-16, %%rax\n\t"
            "sub $256, %%rax\n\t"
            "mov %%rax, (%%rdi)\n\t"        /* the dispatcher's 64-bit stack: below this frame */
            "mov %%ss, %%eax\n\t"
            "mov %%eax, %%ds\n\t"
            "mov %%eax, %%es\n\t"
            "mov %%eax, %%fs\n\t"
            "mov 64(%%rdi), %%rax\n\t"
            "wrfsbase %%rax\n\t"
            "mov 48(%%rdi), %%rsp\n\t"
            ".byte 0xff, 0x6f, 0x28\n\t"     /* jmp far [rdi+40]: entry, 32-bit selector */
            : "+D"(pv)
            :
            : "rax", "memory");
    else
        __asm__ volatile(
            "mov %%rsp, %%rax\n\t"
            "and $-16, %%rax\n\t"
            "sub $256, %%rax\n\t"
            "mov %%rax, (%%rdi)\n\t"
            "mov %%rdi, %%r12\n\t"
            "mov %%ss, %%eax\n\t"
            "mov %%eax, %%ds\n\t"
            "mov %%eax, %%es\n\t"
            "mov %%eax, %%fs\n\t"
            "mov $158, %%eax\n\t"             /* arch_prctl(ARCH_SET_FS, teb) */
            "mov $0x1002, %%edi\n\t"
            "mov 64(%%r12), %%rsi\n\t"
            "syscall\n\t"
            "mov 48(%%r12), %%rsp\n\t"
            ".byte 0x41, 0xff, 0x6c, 0x24, 0x28\n\t"   /* jmp far [r12+40] */
            : "+D"(pv)
            :
            : "rax", "rcx", "rsi", "r11", "r12", "memory");
    __builtin_unreachable();
}

/* Calls a 32-bit function of the program (stdcall or cdecl: either way
 * its arguments go below the lowest 32-bit stack in use) from winrun's
 * 64-bit code during one of the program's calls, and returns its eax.
 * Nested calls back into winrun run on a 64-bit stack below this one. */
static uint32_t call32(uint32_t fn, const uint32_t *args, int n)
{
    uint8_t *vars = cur_vars;
    if (!vars) w64_die("32비트 콜백을 부를 스레드가 아닙니다", "a 32-bit callback outside a 32-bit call");
    uint32_t cur = *(uint32_t *)(vars + V_CUR);
    uint32_t esp = ((cur - 32) & ~15u) - 4u * (uint32_t)n - 4;
    uint32_t *st = (uint32_t *)(uintptr_t)esp;
    st[0] = (uint32_t)(uintptr_t)(low + LOW_CBRET);
    memcpy(st + 1, args, 4u * (uint32_t)n);
    uint64_t old_stack64 = *(uint64_t *)(vars + V_STACK64), old_rsp = *(uint64_t *)(vars + V_CBRSP),
             old_cont = *(uint64_t *)(vars + V_CBCONT);
    uint32_t *teb = (uint32_t *)(vars - TB_VARS);
    teb[0x34 / 4] = w64_teb()->last_error;
    *(uint32_t *)(vars + V_CUR) = esp;
    *(uint32_t *)(vars + V_CBGO) = fn;
    *(uint64_t *)(vars + V_CBESP) = esp;
    uint32_t r;
    void *pv = vars;
    if (fsgsbase)
        __asm__ volatile(
            "sub $128, %%rsp\n\t"               /* past the red zone */
            "push %%rbp\n\tpush %%rbx\n\tpush %%r12\n\tpush %%r13\n\tpush %%r14\n\tpush %%r15\n\t"
            "lea 1f(%%rip), %%rax\n\t"
            "mov %%rax, 80(%%rdi)\n\t"           /* V_CBCONT */
            "mov %%rsp, 72(%%rdi)\n\t"           /* V_CBRSP */
            "lea -256(%%rsp), %%rax\n\t"
            "and $-16, %%rax\n\t"
            "mov %%rax, (%%rdi)\n\t"             /* V_STACK64: nested calls below this frame */
            "mov 64(%%rdi), %%rax\n\t"
            "wrfsbase %%rax\n\t"
            "mov 104(%%rdi), %%rsp\n\t"
            ".byte 0xff, 0x6f, 0x60\n"            /* jmp far [rdi+96] */
            "1:\n\t"
            "pop %%r15\n\tpop %%r14\n\tpop %%r13\n\tpop %%r12\n\tpop %%rbx\n\tpop %%rbp\n\t"
            "add $128, %%rsp\n\t"
            : "=a"(r), "+D"(pv)
            :
            : "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "memory", "cc");
    else
        __asm__ volatile(
            "sub $128, %%rsp\n\t"
            "push %%rbp\n\tpush %%rbx\n\tpush %%r12\n\tpush %%r13\n\tpush %%r14\n\tpush %%r15\n\t"
            "lea 1f(%%rip), %%rax\n\t"
            "mov %%rax, 80(%%rdi)\n\t"
            "mov %%rsp, 72(%%rdi)\n\t"
            "lea -256(%%rsp), %%rax\n\t"
            "and $-16, %%rax\n\t"
            "mov %%rax, (%%rdi)\n\t"
            "mov %%rdi, %%r12\n\t"
            "mov $158, %%eax\n\t"
            "mov $0x1002, %%edi\n\t"
            "mov 64(%%r12), %%rsi\n\t"
            "syscall\n\t"
            "mov %%r12, %%rdi\n\t"
            "mov 104(%%rdi), %%rsp\n\t"
            ".byte 0xff, 0x6f, 0x60\n"
            "1:\n\t"
            "pop %%r15\n\tpop %%r14\n\tpop %%r13\n\tpop %%r12\n\tpop %%rbx\n\tpop %%rbp\n\t"
            "add $128, %%rsp\n\t"
            : "=a"(r), "+D"(pv)
            :
            : "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "memory", "cc");
    vars = pv;
    w64_teb()->last_error = teb[0x34 / 4];
    *(uint64_t *)(vars + V_STACK64) = old_stack64;
    *(uint64_t *)(vars + V_CBRSP) = old_rsp;
    *(uint64_t *)(vars + V_CBCONT) = old_cont;
    *(uint32_t *)(vars + V_CUR) = cur;
    return r;
}

/* Maps a PE32 image below 4 GiB (at its base, or elsewhere relocated): the image, or NULL with a message. */
static uint8_t *map_image32(const char *path, const uint8_t *f, size_t fsize, uint32_t *size_out,
                            const struct pe32_opt **o_out)
{
    if (fsize < 0x40 || *(const uint32_t *)(f + 0x3c) > fsize - 24) {
        fprintf(stderr, "%s: PE32 이미지가 아닙니다\n", path);
        return NULL;
    }
    uint32_t pe = *(const uint32_t *)(f + 0x3c);
    const struct pe_file *fh = (const void *)(f + pe + 4);
    const struct pe32_opt *o = (const void *)(fh + 1);
    const struct pe_section *sec = (const void *)((const uint8_t *)o + fh->size_of_optional_header);
    if ((const uint8_t *)o + sizeof *o > f + fsize || o->magic != 0x10b ||
        (const uint8_t *)(sec + fh->number_of_sections) > f + fsize || o->size_of_headers > fsize) {
        fprintf(stderr, "%s: PE32 이미지가 아닙니다\n", path);
        return NULL;
    }
    uint32_t size = (o->size_of_image + 0xfff) & ~0xfffu;
    uint8_t *img = map_low(o->image_base, size);
    if (!img) {
        fprintf(stderr, "%s: 4GiB 아래에 자리가 없습니다\n", path);
        return NULL;
    }
    memcpy(img, f, o->size_of_headers);
    for (int i = 0; i < fh->number_of_sections; i++) {
        const struct pe_section *s = &sec[i];
        uint32_t n = s->size_of_raw_data < s->virtual_size || !s->virtual_size ? s->size_of_raw_data : s->virtual_size;
        if (!n) continue;
        if (!in_image(size, s->virtual_address, n) || s->pointer_to_raw_data > fsize ||
            n > fsize - s->pointer_to_raw_data) {
            fprintf(stderr, "%s: 섹션 %d이 이미지나 파일 밖에 있습니다\n", path, i);
            munmap(img, size);
            return NULL;
        }
        memcpy(img + s->virtual_address, f + s->pointer_to_raw_data, n);
    }
    uint32_t delta = (uint32_t)(uintptr_t)img - o->image_base;
    const struct pe_dirent nodir = { 0, 0 };
    const struct pe_dirent *dreloc = o->number_of_rva_and_sizes > 5 ? &o->dir[5] : &nodir;
    if ((delta && !dreloc->size) || relocate32(img, size, dreloc, delta) < 0) {
        fprintf(stderr, "%s: 0x%x에 놓을 수 없고 재배치도 할 수 없습니다\n", path, o->image_base);
        munmap(img, size);
        return NULL;
    }
    mprotect(img, size, PROT_READ | PROT_WRITE | PROT_EXEC);
    *size_out = size;
    *o_out = (const struct pe32_opt *)(img + ((const uint8_t *)o - f));   /* the mapped copy */
    return img;
}

int pe32_run(const char *path, const uint8_t *f, size_t fsize)
{
    uint32_t size;
    const struct pe32_opt *o;
    uint8_t *img = map_image32(path, f, fsize, &size, &o);
    if (!img) return 1;
    const struct pe_dirent nodir = { 0, 0 };
    const struct pe_dirent *dimp = o->number_of_rva_and_sizes > 1 ? &o->dir[1] : &nodir;
    image32 = (uint32_t)(uintptr_t)img;
    exe_path = path;
    if (o->number_of_rva_and_sizes > 2 && in_image(size, o->dir[2].rva, o->dir[2].size)) {
        res_rva = o->dir[2].rva;
        res_size = o->dir[2].size;
    }
    build_native();
    command_line();                                    /* _acmdln, _wcmdln */
    low = map_low(0x6f000000, LOW_SIZE);
    if (!low) {
        fprintf(stderr, "winrun: 32비트 호출 층에 쓸 4GiB 아래 메모리가 없습니다\n");
        return 1;
    }
    /* bind: every import's slot gets its stub */
    if (dimp->rva && in_image(size, dimp->rva, 20)) {
        for (const struct pe_import *im = (const void *)(img + dimp->rva);
             (const uint8_t *)(im + 1) <= img + size && (im->name || im->first_thunk); im++) {
            if (!in_image(size, im->name, 1)) break;
            const char *dll = (const char *)(img + im->name);
            uint32_t t = im->original_first_thunk ? im->original_first_thunk : im->first_thunk;
            for (uint32_t k = 0; in_image(size, t, 4) && in_image(size, im->first_thunk + 4 * k, 4); t += 4, k++) {
                uint32_t v = *(uint32_t *)(img + t);
                if (!v) break;
                if (nimports >= (int)((LOW_SIZE - LOW_STUB) / 16) - 1 || nimports >= MAX_IMPORTS - 1) {
                    fprintf(stderr, "%s: 가져오는 함수가 너무 많습니다\n", path);
                    return 1;
                }
                const char *name = (v & 0x80000000u) || !in_image(size, v + 2, 1) ? "(번호)" : (const char *)(img + v + 2);
                if (v & 0x80000000u) {
                    const char *on = by_ordinal(dll, v & 0xffff);
                    if (on) {
                        name = on;
                        v = 0;                          /* bound by its name from here on */
                    }
                }
                uint32_t nat = (v & 0x80000000u) ? 0 : native_of(name);
                if (nat) {
                    *(uint32_t *)(img + im->first_thunk + 4 * k) = nat;
                    continue;
                }
                imports[nimports] = (struct import32){ dll, name, (v & 0x80000000u) ? NULL : fn_of(dll, name),
                                                       sig_of(name), is_cdecl(dll) || (sig_of(name) && sig_of(name)[0] == 'V') };
                *(uint32_t *)(img + im->first_thunk + 4 * k) = (uint32_t)(uintptr_t)(low + LOW_STUB + 16 * nimports);
                nimports++;
            }
        }
    }
    uint16_t cs64;
    __asm__("mov %%cs, %0" : "=r"(cs64));
    fsgsbase = (getauxval(AT_HWCAP2) & 2) != 0;       /* HWCAP2_FSGSBASE */
    sel32 = (uint16_t)(cs64 - 0x10);
    build_low(cs64, sel32);
    /* sections' protections: code executable; the low page runs too */
    mprotect(img, size, PROT_READ | PROT_WRITE | PROT_EXEC);
    mprotect(low, LOW_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC);
    /* The process block (PEB), at the offsets 32-bit Windows code reads */
    uint32_t *p32 = h32_alloc(0x1000, 1);
    stack_reserve = o->size_of_stack_reserve > (1u << 20) ? o->size_of_stack_reserve : (1u << 20);
    if (stack_reserve > (64u << 20)) stack_reserve = 64u << 20;
    uint8_t *stk = map_low(0x60000000, stack_reserve);
    void *tbmem;
    uint8_t *tb = stk && p32 ? (peb32 = (uint32_t)(uintptr_t)p32, thread_block(stk, stack_reserve, &tbmem)) : NULL;
    if (!tb) {
        fprintf(stderr, "winrun: 32비트 스택에 쓸 메모리가 없습니다\n");
        return 1;
    }
    p32[0x08 / 4] = image32;                            /* ImageBaseAddress */
    p32[0x18 / 4] = HEAP32;                             /* ProcessHeap */
    p32[0xa4 / 4] = 10;                                 /* OSMajorVersion */
    p32[0xa8 / 4] = 0;
    p32[0xac / 4] = 19045;                              /* OSBuildNumber */
    p32[0xb0 / 4] = 2;                                  /* OSPlatformId: NT */
    /* the stack's top: the return from the entry, to ExitProcess */
    uint32_t *top = (uint32_t *)(stk + stack_reserve - 16);
    top[0] = (uint32_t)(uintptr_t)(low + LOW_EXIT);
    uint8_t *vars = tb + TB_VARS;
    *(uint32_t *)(vars + V_START) = image32 + o->address_of_entry_point;
    *(uint64_t *)(vars + V_STACK32) = (uint64_t)(uintptr_t)top;
    enter32(vars);
}

/* ---- threads ---- */

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);
WINAPI _Noreturn void k32_ExitThread(DWORD code);

struct thread32 {
    uint32_t start, arg, code;
    jmp_buf back;           /* ExitThread from 32-bit code: back to thread32_main */
};
static __thread struct thread32 *cur_thread32;

/* A thread of winrun's (its handle, its 64-bit TEB) that runs the
 * program's start routine in 32-bit mode on a stack of its own. */
static WINAPI DWORD thread32_main(void *p)
{
    struct thread32 *volatile t = p;
    uint8_t *stk = map_low(0x50000000, stack_reserve);
    void *tbmem = NULL;
    uint8_t *tb = stk ? thread_block(stk, stack_reserve, &tbmem) : NULL;
    if (!tb) w64_die("32비트 스레드에 쓸 메모리가 없습니다", "no memory for a 32-bit thread");
    uint32_t *top = (uint32_t *)(stk + stack_reserve - 16);
    top[0] = (uint32_t)(uintptr_t)(low + LOW_TEXIT);   /* the start routine returns to ExitThread(eax) */
    top[1] = t->arg;
    uint8_t *vars = tb + TB_VARS;
    *(uint32_t *)(vars + V_START) = t->start;
    *(uint64_t *)(vars + V_STACK32) = (uint64_t)(uintptr_t)top;
    cur_thread32 = t;
    if (!setjmp(t->back)) enter32(vars);
    /* back from ExitThread, in 64-bit mode with winrun's FS (the dispatcher's doing) */
    cur_thread32 = NULL;
    DWORD code = t->code;
    munmap(stk, stack_reserve);
    h32_free(tbmem);
    free(t);
    return code;
}

static uint32_t W k32_ExitThread32(uint64_t code)
{
    struct thread32 *t = cur_thread32;
    if (!t) k32_ExitThread((DWORD)code);                /* the program's first thread */
    t->code = (uint32_t)code;
    longjmp(t->back, 1);
}

static uint32_t W k32_EndThread32(void) { return k32_ExitThread32(0); }

static uint32_t W k32_CreateThread32(uint64_t sa, uint64_t stack, uint64_t start, uint64_t arg, uint64_t flags,
                                     uint64_t tidp)
{
    struct thread32 *t = calloc(1, sizeof *t);
    if (!t) {
        set_error(8);
        return 0;
    }
    t->start = (uint32_t)start;
    t->arg = (uint32_t)arg;
    DWORD tid = 0;
    HANDLE h = k32_CreateThread(NULL, 0, thread32_main, t, (DWORD)flags & 4 /* CREATE_SUSPENDED */, &tid);
    if (!h) {
        free(t);
        return 0;
    }
    if ((uint32_t)tidp) *(uint32_t *)(uintptr_t)(uint32_t)tidp = tid;
    return (uint32_t)(uintptr_t)h;
}

static uint32_t W crt_beginthread(uint64_t start, uint64_t stack, uint64_t arg)
{
    uint32_t h = k32_CreateThread32(0, stack, start, arg, 0, 0);
    return h ? h : 0xffffffffu;
}

WINAPI DWORD k32_WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms);

static uint32_t W k32_WaitForMultipleObjects32(uint64_t n, uint64_t hs, uint64_t all, uint64_t ms)
{
    HANDLE h64[64];
    uint32_t c = (uint32_t)n;
    if (c > 64) {
        set_error(87);
        return 0xffffffffu;
    }
    const uint32_t *h32 = (const uint32_t *)(uintptr_t)(uint32_t)hs;
    for (uint32_t i = 0; i < c; i++) h64[i] = (HANDLE)(intptr_t)(int32_t)h32[i];
    return k32_WaitForMultipleObjects(c, h64, (BOOL)(uint32_t)all, (DWORD)ms);
}

/* ---- the functions done here (see sigs) ---- */

static const char *str32(uint64_t p) { return (const char *)(uintptr_t)(uint32_t)p; }

/* A loaded DLL's handle: a made-up address, distinct per DLL, never mapped
 * (winrun's DLLs are its own 64-bit code).  GetProcAddress turns it back
 * into the name. */
#define MOD_BASE 0x6e000000u
#define MAX_MODS 64
static char mods[MAX_MODS][64];
static int nmods;

static uint32_t mod_handle(const char *name, int load)
{
    char base[64];
    w64_dll_base(name, base, sizeof base);
    for (int i = 0; i < nmods; i++)
        if (!strcmp(mods[i], base)) return MOD_BASE + 0x10000u * (uint32_t)i;
    if (!load || !w64_known_dll(base) || nmods >= MAX_MODS) return 0;
    snprintf(mods[nmods], sizeof mods[nmods], "%s", base);
    return MOD_BASE + 0x10000u * (uint32_t)nmods++;
}

static uint32_t dll32_load(const char *name);
static uint32_t dll32_find(const char *name);
static uint32_t dll32_export(uint32_t base, const char *name, uint32_t ord);
static const char *dll32_path(uint32_t base);

static uint32_t load_library(const char *n)
{
    uint32_t h = n ? mod_handle(n, 1) : 0;
    if (!h && n) h = dll32_load(n);                 /* one of the program's own 32-bit DLLs */
    if (!h) set_error(126);                 /* ERROR_MOD_NOT_FOUND */
    return h;
}

static uint32_t module_handle(const char *n)
{
    uint32_t h = mod_handle(n, 0);
    if (!h) h = dll32_find(n);
    if (!h) {
        /* kernel32 and ntdll are loaded in every process */
        char base[64];
        w64_dll_base(n, base, sizeof base);
        int loaded = !strcmp(base, "kernel32") || !strcmp(base, "ntdll") || !strcmp(base, "kernelbase");
        /* a DLL the program (or one of its DLLs) imports from is loaded too */
        pthread_mutex_lock(&imports_lock);
        for (int i = 0; !loaded && i < nimports; i++) {
            char b[64];
            w64_dll_base(imports[i].dll, b, sizeof b);
            loaded = !strcmp(b, base);
        }
        pthread_mutex_unlock(&imports_lock);
        if (loaded) h = mod_handle(n, 1);
    }
    if (!h) set_error(126);
    return h;
}

static uint32_t W k32_LoadLibraryA(uint64_t name) { return load_library(str32(name)); }

static uint32_t W k32_GetModuleHandleA(uint64_t name)
{
    return (uint32_t)name ? module_handle(str32(name)) : image32;
}

/* A stub for the function: a new import entry, or the one already made. */
static uint32_t W k32_GetProcAddress(uint64_t module, uint64_t name)
{
    uint32_t m = (uint32_t)module, n = (uint32_t)name;
    if (dll32_path(m)) {                                /* a real 32-bit DLL: its own exports */
        uint32_t a = n < 0x10000 ? dll32_export(m, NULL, n) : dll32_export(m, str32(name), 0);
        if (!a) set_error(127);
        return a;
    }
    uint32_t i = (m - MOD_BASE) / 0x10000u;
    if (n < 0x10000 && m >= MOD_BASE && !((m - MOD_BASE) % 0x10000u) && i < (uint32_t)nmods) {
        const char *on = by_ordinal(mods[i], n);
        if (on) {
            name = (uint64_t)(uintptr_t)on;             /* winrun's own string: above 4 GiB is fine here */
            n = 0x10000;
        }
    }
    if (m < MOD_BASE || (m - MOD_BASE) % 0x10000u || i >= (uint32_t)nmods || n < 0x10000) {
        set_error(127);                     /* ERROR_PROC_NOT_FOUND (own exports, ordinals: not yet) */
        return 0;
    }
    const char *dll = mods[i], *fname = name >> 32 ? (const char *)(uintptr_t)name : str32(name);
    uint32_t nat = native_of(fname);
    if (nat) return nat;
    pthread_mutex_lock(&imports_lock);
    for (int k = 0; k < nimports; k++) {
        char base[64];
        w64_dll_base(imports[k].dll, base, sizeof base);
        if (!strcmp(base, dll) && !strcmp(imports[k].name, fname)) {
            pthread_mutex_unlock(&imports_lock);
            return stub(k);
        }
    }
    void *fn = fn_of(dll, fname);
    if (!fn) {
        pthread_mutex_unlock(&imports_lock);
        set_error(127);
        return 0;
    }
    if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_SIZE - LOW_STUB) / 16) - 1) {
        pthread_mutex_unlock(&imports_lock);
        set_error(8);                       /* ERROR_NOT_ENOUGH_MEMORY */
        return 0;
    }
    char *keep = strdup(fname);
    if (!keep) {
        pthread_mutex_unlock(&imports_lock);
        set_error(8);
        return 0;
    }
    imports[nimports] = (struct import32){ dll, keep, fn, sig_of(fname), is_cdecl(dll) || (sig_of(fname) && sig_of(fname)[0] == 'V') };
    uint32_t at = stub(nimports);
    __atomic_store_n(&nimports, nimports + 1, __ATOMIC_RELEASE);   /* the entry first, then the count */
    pthread_mutex_unlock(&imports_lock);
    return at;
}

static int prot_of(uint32_t p)
{
    switch (p & 0xff) {
    case 0x01: return PROT_NONE;                                /* PAGE_NOACCESS */
    case 0x02: return PROT_READ;                                /* PAGE_READONLY */
    case 0x04: case 0x08: return PROT_READ | PROT_WRITE;        /* READWRITE, WRITECOPY */
    case 0x10: return PROT_EXEC;                                /* EXECUTE */
    case 0x20: return PROT_READ | PROT_EXEC;                    /* EXECUTE_READ */
    default: return PROT_READ | PROT_WRITE | PROT_EXEC;         /* EXECUTE_READWRITE and others */
    }
}

/* Reservations, so VirtualFree(MEM_RELEASE) knows the size and a commit
 * inside one knows it is there. */
#define MAX_RES 1024
static struct { uint32_t base, size; } res[MAX_RES];

static int res_find(uint32_t a)
{
    for (int i = 0; i < MAX_RES; i++)
        if (res[i].size && a >= res[i].base && a - res[i].base < res[i].size) return i;
    return -1;
}

static uint32_t W k32_VirtualAlloc(uint64_t addr, uint64_t size, uint64_t type, uint64_t prot)
{
    uint32_t a = (uint32_t)addr & ~0xfffu, t = (uint32_t)type;
    uint32_t n = (uint32_t)(((uint32_t)addr - a + (uint32_t)size + 0xfff) & ~0xfffu);
    if (!n || !(t & 0x3000)) {
        set_error(87);                      /* ERROR_INVALID_PARAMETER */
        return 0;
    }
    if (a && res_find(a) >= 0) {            /* committing inside a reservation */
        if (mprotect((void *)(uintptr_t)a, n, prot_of((uint32_t)prot)) < 0) {
            set_error(487);                 /* ERROR_INVALID_ADDRESS */
            return 0;
        }
        return a;
    }
    int slot = -1;
    for (int i = 0; i < MAX_RES && slot < 0; i++)
        if (!res[i].size) slot = i;
    if (slot < 0) {
        set_error(8);
        return 0;
    }
    /* Windows hands out 64 KiB-aligned regions */
    uint32_t want = a ? a & ~0xffffu : 0x20000000u;
    uint8_t *p = NULL;
    if (a) {
        void *q = mmap((void *)(uintptr_t)a, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (q != MAP_FAILED && (uintptr_t)q == a) p = q;
        else if (q != MAP_FAILED) munmap(q, n);
        if (!p) {
            set_error(487);
            return 0;
        }
    } else {
        for (uintptr_t b = want; !p && b + n < 0xf0000000u; b += 0x10000) {
            void *q = mmap((void *)b, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (q != MAP_FAILED && (uintptr_t)q == b) p = q;
            else if (q != MAP_FAILED) munmap(q, n);
            else if (b + 0x01000000 < 0xf0000000u) b += 0x00ff0000;   /* taken: skip ahead */
        }
    }
    if (!p) {
        set_error(8);
        return 0;
    }
    mprotect(p, n, (t & 0x1000) ? prot_of((uint32_t)prot) : PROT_NONE);   /* reserve only: no access yet */
    res[slot].base = (uint32_t)(uintptr_t)p;
    res[slot].size = n;
    return res[slot].base;
}

static uint32_t W k32_VirtualFree(uint64_t addr, uint64_t size, uint64_t type)
{
    uint32_t a = (uint32_t)addr, t = (uint32_t)type;
    int i = res_find(a);
    if (i < 0) {
        set_error(487);
        return 0;
    }
    if (t & 0x8000) {                       /* MEM_RELEASE: the whole region, size 0 */
        if ((uint32_t)size || a != res[i].base) {
            set_error(87);
            return 0;
        }
        munmap((void *)(uintptr_t)a, res[i].size);
        res[i].size = 0;
        return 1;
    }
    if (t & 0x4000) {                       /* MEM_DECOMMIT: drop the pages, keep the range */
        uint32_t s = a & ~0xfffu;
        uint32_t n = (uint32_t)size ? ((a - s + (uint32_t)size + 0xfff) & ~0xfffu) : res[i].base + res[i].size - s;
        mmap((void *)(uintptr_t)s, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        return 1;
    }
    set_error(87);
    return 0;
}

static uint32_t W k32_VirtualProtect(uint64_t addr, uint64_t size, uint64_t prot, uint64_t old)
{
    uint32_t a = (uint32_t)addr & ~0xfffu;
    uint32_t n = (uint32_t)(((uint32_t)addr - a + (uint32_t)size + 0xfff) & ~0xfffu);
    if (!(uint32_t)old) {
        set_error(998);                     /* ERROR_NOACCESS */
        return 0;
    }
    if (mprotect((void *)(uintptr_t)a, n, prot_of((uint32_t)prot)) < 0) {
        set_error(487);
        return 0;
    }
    /* the old protection is not tracked; the image and its allocations are
     * read-write-execute by default */
    *(uint32_t *)(uintptr_t)(uint32_t)old = 0x40;
    return 1;
}

/* ---- more of them: modules, the command line, structures that differ ---- */

WINAPI WCHAR *k32_GetCommandLineW(void);
WINAPI char *k32_GetCommandLineA(void);

static uint32_t W k32_LoadLibraryW(uint64_t name)
{
    char *u = w2u((const WCHAR *)(uintptr_t)(uint32_t)name, -1);
    uint32_t h = u ? load_library(u) : 0;
    free(u);
    return h;
}

static uint32_t W k32_GetModuleHandleW(uint64_t name)
{
    if (!(uint32_t)name) return image32;
    char *u = w2u((const WCHAR *)(uintptr_t)(uint32_t)name, -1);
    uint32_t h = u ? module_handle(u) : 0;
    free(u);
    return h;
}

static uint32_t W k32_FreeLibrary(uint64_t m)
{
    return 1;                               /* every DLL stays loaded */
}

static char *cmd_a;
static WCHAR *cmd_w;

static void command_line(void)
{
    if (cmd_a) return;
    const char *a = k32_GetCommandLineA();
    const WCHAR *w = k32_GetCommandLineW();
    size_t na = strlen(a) + 1, nw = 0;
    while (w[nw]) nw++;
    nw++;
    cmd_a = h32_alloc(na, 0);
    cmd_w = h32_alloc(nw * sizeof(WCHAR), 0);
    if (!cmd_a || !cmd_w) w64_die("명령줄에 쓸 메모리가 없습니다", "no memory for the command line");
    memcpy(cmd_a, a, na);
    memcpy(cmd_w, w, nw * sizeof(WCHAR));
    *(uint32_t *)(native + NAT_ACMDLN) = (uint32_t)(uintptr_t)cmd_a;
    *(uint32_t *)(native + NAT_WCMDLN) = (uint32_t)(uintptr_t)cmd_w;
}

static uint32_t W p32_GetCommandLineA(void)
{
    command_line();
    return (uint32_t)(uintptr_t)cmd_a;
}

static uint32_t W p32_GetCommandLineW(void)
{
    command_line();
    return (uint32_t)(uintptr_t)cmd_w;
}

static uint32_t W k32_GetSystemInfo(uint64_t p)
{
    uint8_t *si = (uint8_t *)(uintptr_t)(uint32_t)p;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    if (n > 32) n = 32;
    memset(si, 0, 36);
    *(uint16_t *)(si + 0) = 0;                          /* PROCESSOR_ARCHITECTURE_INTEL */
    *(uint32_t *)(si + 4) = 4096;                       /* dwPageSize */
    *(uint32_t *)(si + 8) = 0x10000;                    /* lpMinimumApplicationAddress */
    *(uint32_t *)(si + 12) = 0x7ffeffff;                /* lpMaximumApplicationAddress */
    *(uint32_t *)(si + 16) = (uint32_t)((1ull << n) - 1);
    *(uint32_t *)(si + 20) = (uint32_t)n;
    *(uint32_t *)(si + 24) = 586;                       /* PROCESSOR_INTEL_PENTIUM */
    *(uint32_t *)(si + 28) = 0x10000;                   /* dwAllocationGranularity */
    *(uint16_t *)(si + 32) = 6;                         /* wProcessorLevel */
    return 0;
}

static uint32_t W k32_GlobalMemoryStatus(uint64_t p)
{
    uint32_t *ms = (uint32_t *)(uintptr_t)(uint32_t)p;
    struct sysinfo info;
    uint64_t total = 1ull << 30, avail = 1ull << 29;
    if (!sysinfo(&info)) {
        total = (uint64_t)info.totalram * info.mem_unit;
        avail = (uint64_t)info.freeram * info.mem_unit;
    }
    uint32_t cap = 0x7fffffff;                          /* MEMORYSTATUS caps every figure at 2 GiB */
    ms[0] = 32;
    ms[1] = total ? (uint32_t)(100 - avail * 100 / total) : 0;
    ms[2] = total > cap ? cap : (uint32_t)total;
    ms[3] = avail > cap ? cap : (uint32_t)avail;
    ms[4] = ms[2];
    ms[5] = ms[3];
    ms[6] = 0x7ffe0000;                                 /* the user address space */
    ms[7] = 0x70000000;
    return 0;
}

static uint32_t W k32_GetProcessAffinityMask(uint64_t h, uint64_t proc, uint64_t sys)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    if (n > 32) n = 32;
    uint32_t m = (uint32_t)((1ull << n) - 1);
    if ((uint32_t)proc) *(uint32_t *)(uintptr_t)(uint32_t)proc = m;
    if ((uint32_t)sys) *(uint32_t *)(uintptr_t)(uint32_t)sys = m;
    return 1;
}

static uint32_t W k32_GetStartupInfoA(uint64_t p)
{
    uint32_t *si = (uint32_t *)(uintptr_t)(uint32_t)p;
    memset(si, 0, 68);
    si[0] = 68;                                         /* cb; no flags, no window settings, no handles */
    return 0;
}

static uint32_t W k32_InterlockedExchange(uint64_t p, uint64_t v)
{
    return __atomic_exchange_n((uint32_t *)(uintptr_t)(uint32_t)p, (uint32_t)v, __ATOMIC_SEQ_CST);
}

static uint32_t W k32_InterlockedIncrement(uint64_t p)
{
    return __atomic_add_fetch((uint32_t *)(uintptr_t)(uint32_t)p, 1, __ATOMIC_SEQ_CST);
}

static uint32_t W k32_InterlockedDecrement(uint64_t p)
{
    return __atomic_sub_fetch((uint32_t *)(uintptr_t)(uint32_t)p, 1, __ATOMIC_SEQ_CST);
}

static uint32_t W k32_InterlockedExchangeAdd(uint64_t p, uint64_t v)
{
    return __atomic_fetch_add((uint32_t *)(uintptr_t)(uint32_t)p, (uint32_t)v, __ATOMIC_SEQ_CST);
}

static uint32_t W k32_InterlockedCompareExchange(uint64_t p, uint64_t v, uint64_t cmp)
{
    uint32_t want = (uint32_t)cmp;
    __atomic_compare_exchange_n((uint32_t *)(uintptr_t)(uint32_t)p, &want, (uint32_t)v, 0, __ATOMIC_SEQ_CST,
                                __ATOMIC_SEQ_CST);
    return want;                                        /* the value it held */
}

/* CRITICAL_SECTION, 24 bytes in 32 bits: DebugInfo, LockCount,
 * RecursionCount, OwningThread, LockSemaphore, SpinCount.  The lock is
 * one of winrun's mutexes; LockSemaphore holds its number (plus one). */
#define MAX_CS 4096
static pthread_mutex_t *cs_mutex[MAX_CS];
static pthread_mutex_t cs_table_lock = PTHREAD_MUTEX_INITIALIZER;

static pthread_mutex_t *cs_get(uint32_t *cs, int create)
{
    uint32_t k = __atomic_load_n(&cs[4], __ATOMIC_ACQUIRE);
    if (k && k <= MAX_CS) return cs_mutex[k - 1];
    if (!create) return NULL;
    pthread_mutex_lock(&cs_table_lock);
    pthread_mutex_t *m = NULL;
    k = cs[4];
    if (k && k <= MAX_CS) m = cs_mutex[k - 1];          /* another thread got here first */
    for (uint32_t i = 0; !m && i < MAX_CS; i++)
        if (!cs_mutex[i]) {
            m = malloc(sizeof *m);
            if (!m) break;
            pthread_mutexattr_t at;
            pthread_mutexattr_init(&at);
            pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
            pthread_mutex_init(m, &at);
            pthread_mutexattr_destroy(&at);
            cs_mutex[i] = m;
            __atomic_store_n(&cs[4], i + 1, __ATOMIC_RELEASE);
        }
    pthread_mutex_unlock(&cs_table_lock);
    if (!m) w64_die("임계 구역이 너무 많습니다", "too many critical sections");
    return m;
}

static uint32_t W k32_InitializeCriticalSection(uint64_t p)
{
    uint32_t *cs = (uint32_t *)(uintptr_t)(uint32_t)p;
    memset(cs, 0, 24);
    cs[1] = 0xffffffffu;                                /* LockCount -1: free */
    cs_get(cs, 1);
    return 0;
}

static uint32_t W k32_InitializeCriticalSectionAndSpinCount(uint64_t p, uint64_t spin)
{
    k32_InitializeCriticalSection(p);
    ((uint32_t *)(uintptr_t)(uint32_t)p)[5] = (uint32_t)spin;
    return 1;
}

static uint32_t W k32_EnterCriticalSection(uint64_t p)
{
    uint32_t *cs = (uint32_t *)(uintptr_t)(uint32_t)p;
    pthread_mutex_lock(cs_get(cs, 1));
    cs[2]++;
    cs[3] = (uint32_t)w64_teb()->client_tid;
    return 0;
}

static uint32_t W k32_TryEnterCriticalSection(uint64_t p)
{
    uint32_t *cs = (uint32_t *)(uintptr_t)(uint32_t)p;
    if (pthread_mutex_trylock(cs_get(cs, 1))) return 0;
    cs[2]++;
    cs[3] = (uint32_t)w64_teb()->client_tid;
    return 1;
}

static uint32_t W k32_LeaveCriticalSection(uint64_t p)
{
    uint32_t *cs = (uint32_t *)(uintptr_t)(uint32_t)p;
    pthread_mutex_t *m = cs_get(cs, 0);
    if (!m) return 0;
    if (cs[2] && !--cs[2]) cs[3] = 0;
    pthread_mutex_unlock(m);
    return 0;
}

static uint32_t W k32_DeleteCriticalSection(uint64_t p)
{
    uint32_t *cs = (uint32_t *)(uintptr_t)(uint32_t)p;
    pthread_mutex_lock(&cs_table_lock);
    uint32_t k = cs[4];
    if (k && k <= MAX_CS && cs_mutex[k - 1]) {
        pthread_mutex_destroy(cs_mutex[k - 1]);
        free(cs_mutex[k - 1]);
        cs_mutex[k - 1] = NULL;
    }
    cs[4] = 0;
    pthread_mutex_unlock(&cs_table_lock);
    return 0;
}

/* Heaps: one allocator below 4 GiB (heap32.c) behind every handle. */

static uint32_t W k32_GetProcessHeap(void) { return HEAP32; }
static uint32_t W k32_HeapCreate(uint64_t opts, uint64_t initial, uint64_t max) { return HEAP32 + 0x10; }
static uint32_t W k32_HeapDestroy(uint64_t h) { return 1; }

static uint32_t a32(void *p, uint32_t fail_error)
{
    if (!p) set_error(fail_error);
    return (uint32_t)(uintptr_t)p;
}

static uint32_t W k32_HeapAlloc(uint64_t h, uint64_t flags, uint64_t n)
{
    return a32(h32_alloc((uint32_t)n, (flags & 8) != 0), 8);   /* HEAP_ZERO_MEMORY */
}

static uint32_t W k32_HeapFree(uint64_t h, uint64_t flags, uint64_t p)
{
    h32_free((void *)(uintptr_t)(uint32_t)p);
    return 1;
}

static uint32_t W k32_HeapReAlloc(uint64_t h, uint64_t flags, uint64_t p, uint64_t n)
{
    void *old = (void *)(uintptr_t)(uint32_t)p;
    size_t was = h32_size(old);
    if ((flags & 0x10) && (uint32_t)n > was) {          /* HEAP_REALLOC_IN_PLACE_ONLY */
        set_error(8);
        return 0;
    }
    uint8_t *q = h32_realloc(old, (uint32_t)n);
    if (q && (flags & 8) && (uint32_t)n > was) memset(q + was, 0, (uint32_t)n - was);
    return a32(q, 8);
}

static uint32_t W k32_HeapSize(uint64_t h, uint64_t flags, uint64_t p)
{
    return (uint32_t)h32_size((void *)(uintptr_t)(uint32_t)p);
}

/* LocalAlloc and GlobalAlloc: fixed blocks (LMEM_ZEROINIT 0x40) */
static uint32_t W k32_LocalAlloc(uint64_t flags, uint64_t n)
{
    return a32(h32_alloc((uint32_t)n, (flags & 0x40) != 0), 8);
}

static uint32_t W k32_LocalFree(uint64_t p)
{
    h32_free((void *)(uintptr_t)(uint32_t)p);
    return 0;
}

static uint32_t W k32_LocalReAlloc(uint64_t p, uint64_t n, uint64_t flags)
{
    return k32_HeapReAlloc(HEAP32, (flags & 0x40) ? 8 : 0, p, n);
}

static uint32_t W k32_LocalSize(uint64_t p) { return (uint32_t)h32_size((void *)(uintptr_t)(uint32_t)p); }
static uint32_t W k32_LocalLock(uint64_t p) { return (uint32_t)p; }
static uint32_t W k32_LocalUnlock(uint64_t p) { return 1; }

static uint32_t W crt_malloc(uint64_t n) { return (uint32_t)(uintptr_t)h32_alloc((uint32_t)n, 0); }
static uint32_t W crt_free(uint64_t p) { h32_free((void *)(uintptr_t)(uint32_t)p); return 0; }
static uint32_t W crt_msize(uint64_t p) { return (uint32_t)h32_size((void *)(uintptr_t)(uint32_t)p); }

static uint32_t W crt_calloc(uint64_t n, uint64_t m)
{
    uint64_t t = (uint64_t)(uint32_t)n * (uint32_t)m;
    return t > 0x7fff0000u ? 0 : (uint32_t)(uintptr_t)h32_alloc((size_t)t, 1);
}

static uint32_t W crt_realloc(uint64_t p, uint64_t n)
{
    if (!(uint32_t)n && (uint32_t)p) {
        h32_free((void *)(uintptr_t)(uint32_t)p);
        return 0;
    }
    return (uint32_t)(uintptr_t)h32_realloc((void *)(uintptr_t)(uint32_t)p, (uint32_t)n);
}

static uint32_t W crt_strdup(uint64_t p)
{
    const char *s = str32(p);
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    char *d = h32_alloc(n, 0);
    if (d) memcpy(d, s, n);
    return (uint32_t)(uintptr_t)d;
}

static uint32_t W crt_wcsdup(uint64_t p)
{
    const WCHAR *s = (const WCHAR *)(uintptr_t)(uint32_t)p;
    if (!s) return 0;
    size_t n = 0;
    while (s[n]) n++;
    WCHAR *d = h32_alloc((n + 1) * sizeof(WCHAR), 0);
    if (d) memcpy(d, s, (n + 1) * sizeof(WCHAR));
    return (uint32_t)(uintptr_t)d;
}

static uint32_t W crt_nothing(void) { return 0; }
static uint32_t W crt_p_fmode(void) { return (uint32_t)(uintptr_t)(native + NAT_FMODE); }
static uint32_t W crt_p_commode(void) { return (uint32_t)(uintptr_t)(native + NAT_COMMODE); }

static uint32_t W crt_controlfp(uint64_t v, uint64_t mask)
{
    return 0x0009001f;                                  /* the x87 defaults: all masked, 53-bit, nearest */
}

/* __getmainargs: argc and argv (and the environment) as 32-bit arrays */
static int g_argc;
static char **g_argv;

void pe32_args(int argc, char **argv)
{
    g_argc = argc;
    g_argv = argv;
}

static uint32_t *strings32(char **v, int n, int wide)
{
    uint32_t *a = h32_alloc(((size_t)n + 1) * 4, 1);
    if (!a) return NULL;
    for (int i = 0; i < n; i++) {
        if (wide) {
            size_t len;
            WCHAR *w = u2w(v[i], -1, &len);
            WCHAR *d = w ? h32_alloc((len + 1) * sizeof(WCHAR), 1) : NULL;
            if (d) memcpy(d, w, len * sizeof(WCHAR));
            free(w);
            a[i] = (uint32_t)(uintptr_t)d;
        } else {
            size_t len = strlen(v[i]) + 1;
            char *d = h32_alloc(len, 0);
            if (d) memcpy(d, v[i], len);
            a[i] = (uint32_t)(uintptr_t)d;
        }
    }
    return a;
}

static uint32_t mainargs(uint64_t argc, uint64_t argv, uint64_t envp, int wide)
{
    extern char **environ;
    int ne = 0;
    while (environ[ne]) ne++;
    uint32_t *av = strings32(g_argv, g_argc, wide), *ev = strings32(environ, ne, wide);
    if (!av || !ev) return (uint32_t)-1;
    if ((uint32_t)argc) *(uint32_t *)(uintptr_t)(uint32_t)argc = (uint32_t)g_argc;
    if ((uint32_t)argv) *(uint32_t *)(uintptr_t)(uint32_t)argv = (uint32_t)(uintptr_t)av;
    if ((uint32_t)envp) *(uint32_t *)(uintptr_t)(uint32_t)envp = (uint32_t)(uintptr_t)ev;
    return 0;
}

static uint32_t W crt_getmainargs(uint64_t argc, uint64_t argv, uint64_t envp, uint64_t glob, uint64_t si)
{
    return mainargs(argc, argv, envp, 0);
}

static uint32_t W crt_wgetmainargs(uint64_t argc, uint64_t argv, uint64_t envp, uint64_t glob, uint64_t si)
{
    return mainargs(argc, argv, envp, 1);
}

static uint32_t W stop_here(void) { return 0; }        /* never called: no signature, so the call stops first */

/* ---- resources: the program's own (the resource tree is the same in PE32) ---- */

/* a name or a type: a number below 0x10000, "#123", or a string */
static int res_match(const uint8_t *root, uint32_t key, const char *a, const WCHAR *w)
{
    if (!(key & 0x80000000u)) {
        if (a) return a[0] == '#' && (uint32_t)atoi(a + 1) == key;
        if (w) {
            if (w[0] != '#') return 0;
            uint32_t v = 0;
            for (const WCHAR *p = w + 1; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
            return v == key;
        }
        return 0;
    }
    if ((key & 0x7fffffffu) + 2 > res_size) return 0;
    const uint16_t *s = (const uint16_t *)(root + (key & 0x7fffffffu));
    uint16_t len = s[0];
    if ((key & 0x7fffffffu) + 2 + 2u * len > res_size) return 0;
    for (uint16_t i = 0; i < len; i++) {
        uint32_t c = a ? (uint8_t)a[i] : w ? w[i] : 0;
        if (!c) return 0;
        uint32_t d = s[1 + i];
        if (c < 128) c = (uint32_t)toupper((int)c);
        if (d < 128) d = (uint32_t)toupper((int)d);
        if (c != d) return 0;
    }
    return a ? !a[len] : !w[len];
}

/* the entry of one directory for id (or the first one if id is ~0); 0 if none */
static uint32_t rsrc_find(uint32_t dir, uint32_t id, const char *a, const WCHAR *w)
{
    const uint8_t *root = (const uint8_t *)(uintptr_t)(image32 + res_rva);
    if (dir + 16 > res_size) return 0;
    const uint16_t *h = (const uint16_t *)(root + dir);
    uint32_t n = (uint32_t)h[6] + h[7];
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = dir + 16 + 8 * i;
        if (e + 8 > res_size) return 0;
        uint32_t key = *(const uint32_t *)(root + e), off = *(const uint32_t *)(root + e + 4);
        int hit = id == ~0u ? 1 : (a || w) ? res_match(root, key, a, w) : (!(key & 0x80000000u) && key == id);
        if (hit) return off;
    }
    return 0;
}

/* name and type as the program passed them: below 0x10000 a number */
static uint32_t find_resource(uint32_t m, uint32_t name, uint32_t type, int wide)
{
    if ((m && m != image32) || !res_size) {
        set_error(1812);                                /* ERROR_RESOURCE_DATA_NOT_FOUND */
        return 0;
    }
#define KEY(v) ((v) < 0x10000 ? (v) : 0), ((v) < 0x10000 || wide ? NULL : (const char *)(uintptr_t)(v)), \
               ((v) < 0x10000 || !wide ? NULL : (const WCHAR *)(uintptr_t)(v))
    uint32_t t = rsrc_find(0, KEY(type));
    if (!(t & 0x80000000u)) { set_error(1813); return 0; }       /* ERROR_RESOURCE_TYPE_NOT_FOUND */
    uint32_t nm = rsrc_find(t & 0x7fffffffu, KEY(name));
    if (!(nm & 0x80000000u)) { set_error(1814); return 0; }      /* ERROR_RESOURCE_NAME_NOT_FOUND */
#undef KEY
    uint32_t l = rsrc_find(nm & 0x7fffffffu, ~0u, NULL, NULL);    /* the first language */
    if (!l || (l & 0x80000000u) || l + 16 > res_size) { set_error(1815); return 0; }
    return image32 + res_rva + l;                                /* the data entry: the HRSRC */
}

static uint32_t W k32_FindResourceA(uint64_t m, uint64_t name, uint64_t type)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, 0);
}

static uint32_t W k32_FindResourceW(uint64_t m, uint64_t name, uint64_t type)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, 1);
}

static uint32_t W k32_FindResourceExA(uint64_t m, uint64_t type, uint64_t name, uint64_t lang)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, 0);
}

static uint32_t W k32_FindResourceExW(uint64_t m, uint64_t type, uint64_t name, uint64_t lang)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, 1);
}

static uint32_t W k32_LoadResource(uint64_t m, uint64_t r)
{
    if (!(uint32_t)r) return 0;
    return image32 + *(const uint32_t *)(uintptr_t)(uint32_t)r;
}

static uint32_t W k32_LockResource(uint64_t h) { return (uint32_t)h; }

static uint32_t W k32_SizeofResource(uint64_t m, uint64_t r)
{
    return (uint32_t)r ? ((const uint32_t *)(uintptr_t)(uint32_t)r)[1] : 0;
}

/* RT_STRING: blocks of 16 strings, each a length and that many WCHARs */
static const uint16_t *string_res(uint32_t m, uint32_t id, uint32_t *len)
{
    uint32_t r = find_resource(m, id / 16 + 1, 6, 1);
    if (!r) return NULL;
    const uint16_t *p = (const uint16_t *)(uintptr_t)k32_LoadResource(m, r);
    const uint16_t *end = (const uint16_t *)((const uint8_t *)p + k32_SizeofResource(m, r));
    for (uint32_t i = 0; i < id % 16 && p < end; i++) p += 1 + *p;
    if (p >= end || p + 1 + *p > end) return NULL;
    *len = *p;
    return p + 1;
}

static uint32_t W u32_LoadStringW(uint64_t m, uint64_t id, uint64_t buf, uint64_t cap)
{
    uint32_t len = 0;
    const uint16_t *s = string_res((uint32_t)m, (uint32_t)id, &len);
    WCHAR *b = (WCHAR *)(uintptr_t)(uint32_t)buf;
    int c = (int)(uint32_t)cap;
    if (!b) return 0;
    if (c == 0) {                                       /* a pointer to the string itself */
        *(uint32_t *)b = s ? (uint32_t)(uintptr_t)s : 0;
        return s ? len : 0;
    }
    if (!s || !len) {
        b[0] = 0;
        return 0;
    }
    uint32_t n = len < (uint32_t)c - 1 ? len : (uint32_t)c - 1;
    memcpy(b, s, n * sizeof(WCHAR));
    b[n] = 0;
    return n;
}

static uint32_t W u32_LoadStringA(uint64_t m, uint64_t id, uint64_t buf, uint64_t cap)
{
    uint32_t len = 0;
    const uint16_t *s = string_res((uint32_t)m, (uint32_t)id, &len);
    char *b = (char *)(uintptr_t)(uint32_t)buf;
    int c = (int)(uint32_t)cap;
    if (!b || c <= 0) return 0;
    if (!s || !len) {
        b[0] = 0;
        return 0;
    }
    char *u = w2u(s, (long)len);
    if (!u) return 0;
    snprintf(b, (size_t)c, "%s", u);
    uint32_t n = (uint32_t)strlen(b);
    free(u);
    return n;
}

static uint32_t W k32_true1(uint64_t a) { return 1; }
/* EncodePointer and its kin: kept as they are (no secret to mix in yet) */
static uint32_t W k32_same(uint64_t a) { return (uint32_t)a; }

/* Alternate data streams: files here have none (beyond their contents,
 * which FindFirstStreamW would list as ::$DATA; programs use it to look
 * for others, such as the Zone.Identifier mark of a download). */
static uint32_t W k32_FindFirstStreamW(uint64_t name, uint64_t level, uint64_t data, uint64_t flags)
{
    set_error(38);                                      /* ERROR_HANDLE_EOF */
    return 0xffffffffu;
}

static uint32_t W k32_FindNextStreamW(uint64_t h, uint64_t data)
{
    set_error(38);
    return 0;
}

/* The program's own file, or where Windows keeps a system DLL. */
static char *module_path(uint32_t m)
{
    const char *dp = m && m != image32 ? dll32_path(m) : NULL;
    if (dp) return strdup(dp);
    if (!m || m == image32) {
        char real[4096];
        if (!realpath(exe_path, real)) snprintf(real, sizeof real, "%s", exe_path);
        return unix_to_win(real);
    }
    uint32_t i = (m - MOD_BASE) / 0x10000u;
    if (m < MOD_BASE || (m - MOD_BASE) % 0x10000u || i >= (uint32_t)nmods) return NULL;
    char p[128];
    snprintf(p, sizeof p, "C:\\Windows\\System32\\%s.dll", mods[i]);
    return strdup(p);
}

/* Both truncate to cap and return cap when it does (with the error), as Windows does. */
static uint32_t W k32_GetModuleFileNameW(uint64_t m, uint64_t buf, uint64_t cap)
{
    char *u = module_path((uint32_t)m);
    if (!u) {
        set_error(126);
        return 0;
    }
    size_t n;
    WCHAR *w = u2w(u, -1, &n);
    free(u);
    WCHAR *b = (WCHAR *)(uintptr_t)(uint32_t)buf;
    uint32_t c = (uint32_t)cap;
    if (!w || !c) {
        free(w);
        set_error(122);                                 /* ERROR_INSUFFICIENT_BUFFER */
        return 0;
    }
    uint32_t r = (uint32_t)n < c ? (uint32_t)n : c - 1;
    memcpy(b, w, r * sizeof(WCHAR));
    b[r] = 0;
    free(w);
    if ((uint32_t)n >= c) {
        set_error(122);
        return c;
    }
    return r;
}

static uint32_t W k32_GetModuleFileNameA(uint64_t m, uint64_t buf, uint64_t cap)
{
    char *u = module_path((uint32_t)m);
    if (!u) {
        set_error(126);
        return 0;
    }
    char *b = (char *)(uintptr_t)(uint32_t)buf;
    uint32_t c = (uint32_t)cap, n = (uint32_t)strlen(u);
    if (!c) {
        free(u);
        set_error(122);
        return 0;
    }
    uint32_t r = n < c ? n : c - 1;
    memcpy(b, u, r);
    b[r] = 0;
    free(u);
    if (n >= c) {
        set_error(122);
        return c;
    }
    return r;
}

/* qsort with the program's comparator (a 32-bit cdecl function) */
static int qsort_cmp(const void *a, const void *b, void *fn)
{
    uint32_t args[2] = { (uint32_t)(uintptr_t)a, (uint32_t)(uintptr_t)b };
    return (int)call32((uint32_t)(uintptr_t)fn, args, 2);
}

static uint32_t W crt_qsort(uint64_t base, uint64_t n, uint64_t size, uint64_t cmp)
{
    qsort_r((void *)(uintptr_t)(uint32_t)base, (uint32_t)n, (uint32_t)size, qsort_cmp,
            (void *)(uintptr_t)(uint32_t)cmp);
    return 0;
}

/* ---- dialogs (gui.c) with the program's 32-bit dialog procedure ---- */

/* Messages whose parameters are 64-bit pointers (structures winrun made)
 * are not passed to a 32-bit procedure: it gets the default handling. */
static intptr_t call_dlgproc32(void *proc, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if ((uint64_t)wp >> 32 || (int64_t)lp > 0xffffffffll || (int64_t)lp < -0x80000000ll) return 0;
    if ((uint64_t)(uintptr_t)hwnd >> 32) return 0;
    uint32_t args[4] = { (uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, (uint32_t)lp };
    return (intptr_t)(int32_t)call32((uint32_t)(uintptr_t)proc, args, 4);
}

static const void *dialog_template(uint32_t m, uint32_t name, int wide)
{
    uint32_t r = find_resource(m, name, 5, wide);       /* RT_DIALOG */
    return r ? (const void *)(uintptr_t)k32_LoadResource(m, r) : NULL;
}

static uint32_t dialog_box32(const void *tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    if (!tmpl) return 0xffffffffu;
    return (uint32_t)gui_dialog_box(tmpl, (HANDLE)(uintptr_t)(uint32_t)parent, (void *)(uintptr_t)(uint32_t)proc,
                                    (LPARAM)(uint32_t)lp, call_dlgproc32);
}

static uint32_t create_dialog32(const void *tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    if (!tmpl) return 0;
    return (uint32_t)(uintptr_t)gui_create_dialog(tmpl, (HANDLE)(uintptr_t)(uint32_t)parent,
                                                   (void *)(uintptr_t)(uint32_t)proc, (LPARAM)(uint32_t)lp,
                                                   call_dlgproc32);
}

static uint32_t W u32_DialogBoxParamW(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return dialog_box32(dialog_template((uint32_t)m, (uint32_t)name, 1), parent, proc, lp);
}

static uint32_t W u32_DialogBoxParamA(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return dialog_box32(dialog_template((uint32_t)m, (uint32_t)name, 0), parent, proc, lp);
}

static uint32_t W u32_DialogBoxIndirectParam(uint64_t m, uint64_t tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return dialog_box32((const void *)(uintptr_t)(uint32_t)tmpl, parent, proc, lp);
}

static uint32_t W u32_CreateDialogParamW(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return create_dialog32(dialog_template((uint32_t)m, (uint32_t)name, 1), parent, proc, lp);
}

static uint32_t W u32_CreateDialogParamA(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return create_dialog32(dialog_template((uint32_t)m, (uint32_t)name, 0), parent, proc, lp);
}

static uint32_t W u32_CreateDialogIndirectParam(uint64_t m, uint64_t tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return create_dialog32((const void *)(uintptr_t)(uint32_t)tmpl, parent, proc, lp);
}

WINAPI LONG_PTR user32_SetWindowLongPtrW(HANDLE hwnd, int i, LONG_PTR v);
WINAPI LONG_PTR user32_GetWindowLongPtrW(HANDLE hwnd, int i);

/* Window longs: the 32-bit values as they are.  A window or dialog
 * procedure (GWL_WNDPROC -4, DWL_DLGPROC 4 on a dialog) is 32-bit code
 * winrun cannot call as a window procedure yet: refused. */
static uint32_t W u32_SetWindowLong(uint64_t h, uint64_t i, uint64_t v)
{
    int idx = (int)(uint32_t)i;
    if (idx == -4)                                      /* GWL_WNDPROC: subclassing */
        return wp_to32((void *)user32_SetWindowLongPtrW(h32(h), -4, (LONG_PTR)wp_to64((uint32_t)v)));
    LONG_PTR dv = (LONG_PTR)(int32_t)v;
    if (idx >= 0 && gui_dialog_long((HANDLE)(intptr_t)(int32_t)h, idx, 1, &dv, 1)) return (uint32_t)dv;
    return (uint32_t)user32_SetWindowLongPtrW((HANDLE)(intptr_t)(int32_t)h, idx, (LONG_PTR)(int32_t)v);
}

static uint32_t W u32_GetWindowLong(uint64_t h, uint64_t i)
{
    LONG_PTR dv = 0;
    if ((int)(uint32_t)i == -4) return wp_to32((void *)user32_GetWindowLongPtrW(h32(h), -4));
    if ((int)(uint32_t)i >= 0 && gui_dialog_long((HANDLE)(intptr_t)(int32_t)h, (int)(uint32_t)i, 1, &dv, 0))
        return (uint32_t)dv;
    return (uint32_t)user32_GetWindowLongPtrW((HANDLE)(intptr_t)(int32_t)h, (int)(uint32_t)i);
}

WINAPI uintptr_t user32_SetTimer(HANDLE hwnd, uintptr_t id, UINT ms, void *proc);

/* A 32-bit TIMERPROC cannot be called from the message loop yet: the
 * timer posts WM_TIMER to the window instead, which dialogs handle too. */
static uint32_t W u32_SetTimer(uint64_t h, uint64_t id, uint64_t ms, uint64_t proc)
{
    return (uint32_t)user32_SetTimer((HANDLE)(intptr_t)(int32_t)h, (uint32_t)id, (UINT)ms, NULL);
}

/* ---- oleaut32 for 32-bit programs: BSTRs in 32-bit memory ---- */

static uint32_t W oa_SysAllocStringLen(uint64_t s, uint64_t n)
{
    uint32_t c = (uint32_t)n;
    if (c > 0x3fff0000u) return 0;
    uint8_t *m = h32_alloc(4 + (size_t)c * 2 + 2, 0);
    if (!m) return 0;
    *(uint32_t *)m = c * 2;
    WCHAR *b = (WCHAR *)(m + 4);
    if ((uint32_t)s) memcpy(b, (const void *)(uintptr_t)(uint32_t)s, (size_t)c * 2);
    else memset(b, 0, (size_t)c * 2);
    b[c] = 0;
    return (uint32_t)(uintptr_t)b;
}

static uint32_t W oa_SysAllocString(uint64_t s)
{
    const WCHAR *w = (const WCHAR *)(uintptr_t)(uint32_t)s;
    if (!w) return 0;
    uint32_t n = 0;
    while (w[n]) n++;
    return oa_SysAllocStringLen(s, n);
}

static uint32_t W oa_SysAllocStringByteLen(uint64_t s, uint64_t n)
{
    uint32_t c = (uint32_t)n;
    if (c > 0x7fff0000u) return 0;
    uint8_t *m = h32_alloc(4 + (size_t)c + 2, 0);
    if (!m) return 0;
    *(uint32_t *)m = c;
    if ((uint32_t)s) memcpy(m + 4, (const void *)(uintptr_t)(uint32_t)s, c);
    else memset(m + 4, 0, c);
    m[4 + c] = m[5 + c] = 0;
    return (uint32_t)(uintptr_t)(m + 4);
}

static uint32_t W oa_SysFreeString(uint64_t b)
{
    if ((uint32_t)b) h32_free((uint8_t *)(uintptr_t)(uint32_t)b - 4);
    return 0;
}

static uint32_t W oa_SysStringByteLen(uint64_t b)
{
    return (uint32_t)b ? ((const uint32_t *)(uintptr_t)(uint32_t)b)[-1] : 0;
}

static uint32_t W oa_SysStringLen(uint64_t b) { return oa_SysStringByteLen(b) / 2; }

static uint32_t W oa_SysReAllocStringLen(uint64_t pb, uint64_t s, uint64_t n)
{
    uint32_t nb = oa_SysAllocStringLen(s, n);
    if (!nb) return 0;
    uint32_t *slot = (uint32_t *)(uintptr_t)(uint32_t)pb;
    oa_SysFreeString(*slot);
    *slot = nb;
    return 1;
}

static uint32_t W oa_SysReAllocString(uint64_t pb, uint64_t s)
{
    uint32_t nb = oa_SysAllocString(s);
    if ((uint32_t)s && !nb) return 0;
    uint32_t *slot = (uint32_t *)(uintptr_t)(uint32_t)pb;
    oa_SysFreeString(*slot);
    *slot = nb;
    return 1;
}

/* VARIANT in 32 bits: 16 bytes, vt at 0, the value at 8 */
static uint32_t W oa_VariantInit(uint64_t v)
{
    *(uint16_t *)(uintptr_t)(uint32_t)v = 0;
    return 0;
}

static uint32_t W oa_VariantClear(uint64_t v)
{
    uint16_t *p = (uint16_t *)(uintptr_t)(uint32_t)v;
    if (p[0] == 8) oa_SysFreeString(*(uint32_t *)(p + 4));       /* VT_BSTR */
    p[0] = 0;
    return 0;
}

static uint32_t W oa_VariantCopy(uint64_t d, uint64_t s)
{
    uint16_t *dst = (uint16_t *)(uintptr_t)(uint32_t)d;
    const uint16_t *src = (const uint16_t *)(uintptr_t)(uint32_t)s;
    if (dst == src) return 0;
    oa_VariantClear(d);
    memcpy(dst, src, 16);
    if (src[0] == 8) {
        uint32_t b = *(const uint32_t *)(src + 4);
        uint32_t c = b ? oa_SysAllocStringLen(b, oa_SysStringLen(b)) : 0;
        if (b && !c) {
            dst[0] = 0;
            return 0x8007000eu;                         /* E_OUTOFMEMORY */
        }
        *(uint32_t *)(dst + 4) = c;
    }
    return 0;
}

static uint32_t W k32_MapViewOfFile32(uint64_t h, uint64_t access, uint64_t hi, uint64_t lo, uint64_t n)
{
    return (uint32_t)(uintptr_t)w64_map_view_low((HANDLE)(intptr_t)(int32_t)h, (DWORD)access, (DWORD)hi, (DWORD)lo,
                                                 (uint32_t)n);
}

static uint32_t W k32_MapViewOfFileEx32(uint64_t h, uint64_t access, uint64_t hi, uint64_t lo, uint64_t n,
                                        uint64_t base)
{
    if ((uint32_t)base) {
        set_error(487);                                 /* ERROR_INVALID_ADDRESS: no chosen addresses yet */
        return 0;
    }
    return k32_MapViewOfFile32(h, access, hi, lo, n);
}

/* ---- CreateProcess: STARTUPINFO and PROCESS_INFORMATION in their 32-bit layouts ---- */

struct si64 {
    DWORD cb;
    void *reserved, *desktop, *title;
    DWORD x, y, xsize, ysize, xchars, ychars, fill, flags;
    uint16_t show, reserved2_size;
    void *reserved2;
    HANDLE in, out, err;
};
struct pi64 { HANDLE process, thread; DWORD pid, tid; };

WINAPI BOOL k32_CreateProcessW(const WCHAR *app, WCHAR *cmd, void *psa, void *tsa, BOOL inherit, DWORD flags,
                               void *env, const WCHAR *dir, void *si, void *pi);
WINAPI BOOL k32_CreateProcessA(const char *app, char *cmd, void *psa, void *tsa, BOOL inherit, DWORD flags,
                               void *env, const char *dir, void *si, void *pi);

static uint32_t create_process32(int wide, uint64_t app, uint64_t cmd, uint64_t psa, uint64_t tsa, uint64_t inherit,
                                 uint64_t flags, uint64_t env, uint64_t dir, uint64_t si, uint64_t pi)
{
    const uint32_t *s32 = (const uint32_t *)(uintptr_t)(uint32_t)si;
    struct si64 s = { 0 };
    s.cb = sizeof s;
    if (s32) {
        const uint16_t *w = (const uint16_t *)(s32 + 12);
        s.x = s32[4], s.y = s32[5], s.xsize = s32[6], s.ysize = s32[7];
        s.xchars = s32[8], s.ychars = s32[9], s.fill = s32[10], s.flags = s32[11];
        s.show = w[0];
        s.desktop = (void *)(uintptr_t)s32[2];
        s.title = (void *)(uintptr_t)s32[3];
        s.in = (HANDLE)(intptr_t)(int32_t)s32[14];
        s.out = (HANDLE)(intptr_t)(int32_t)s32[15];
        s.err = (HANDLE)(intptr_t)(int32_t)s32[16];
    }
    struct pi64 p = { 0 };
    void *a = (void *)(uintptr_t)(uint32_t)app, *c = (void *)(uintptr_t)(uint32_t)cmd,
         *e = (void *)(uintptr_t)(uint32_t)env, *d = (void *)(uintptr_t)(uint32_t)dir;
    BOOL ok = wide ? k32_CreateProcessW(a, c, (void *)psa, (void *)tsa, (BOOL)inherit, (DWORD)flags, e, d, &s, &p)
                   : k32_CreateProcessA(a, c, (void *)psa, (void *)tsa, (BOOL)inherit, (DWORD)flags, e, d, &s, &p);
    uint32_t *p32 = (uint32_t *)(uintptr_t)(uint32_t)pi;
    if (ok && p32) {
        p32[0] = (uint32_t)(uintptr_t)p.process;
        p32[1] = (uint32_t)(uintptr_t)p.thread;
        p32[2] = p.pid;
        p32[3] = p.tid;
    }
    return (uint32_t)ok;
}

static uint32_t W k32_CreateProcess32A(uint64_t app, uint64_t cmd, uint64_t psa, uint64_t tsa, uint64_t inherit,
                                       uint64_t flags, uint64_t env, uint64_t dir, uint64_t si, uint64_t pi)
{
    return create_process32(0, app, cmd, psa, tsa, inherit, flags, env, dir, si, pi);
}

static uint32_t W k32_CreateProcess32W(uint64_t app, uint64_t cmd, uint64_t psa, uint64_t tsa, uint64_t inherit,
                                       uint64_t flags, uint64_t env, uint64_t dir, uint64_t si, uint64_t pi)
{
    return create_process32(1, app, cmd, psa, tsa, inherit, flags, env, dir, si, pi);
}

static uint32_t W k32_LoadLibraryExW(uint64_t name, uint64_t file, uint64_t flags) { return k32_LoadLibraryW(name); }
static uint32_t W k32_LoadLibraryExA(uint64_t name, uint64_t file, uint64_t flags) { return k32_LoadLibraryA(name); }

WINAPI DWORD k32_GetFullPathNameW(const WCHAR *name, DWORD cap, WCHAR *buf, WCHAR **part);
WINAPI DWORD k32_GetFullPathNameA(const char *name, DWORD cap, char *buf, char **part);

/* the file part comes back as a 64-bit pointer into buf: stored as a 32-bit one */
static uint32_t W k32_GetFullPathNameW32(uint64_t name, uint64_t cap, uint64_t buf, uint64_t part)
{
    WCHAR *fp = NULL;
    DWORD r = k32_GetFullPathNameW((const WCHAR *)(uintptr_t)(uint32_t)name, (DWORD)cap,
                                   (WCHAR *)(uintptr_t)(uint32_t)buf, (uint32_t)part ? &fp : NULL);
    if ((uint32_t)part) *(uint32_t *)(uintptr_t)(uint32_t)part = (uint32_t)(uintptr_t)fp;
    return r;
}

static uint32_t W k32_GetFullPathNameA32(uint64_t name, uint64_t cap, uint64_t buf, uint64_t part)
{
    char *fp = NULL;
    DWORD r = k32_GetFullPathNameA((const char *)(uintptr_t)(uint32_t)name, (DWORD)cap,
                                   (char *)(uintptr_t)(uint32_t)buf, (uint32_t)part ? &fp : NULL);
    if ((uint32_t)part) *(uint32_t *)(uintptr_t)(uint32_t)part = (uint32_t)(uintptr_t)fp;
    return r;
}

/* wsprintf: the subset of printf user32 has (%s %S %c %C %d %i %u %x %X %p, flags, width,
 * precision, l and h sizes), from a 32-bit argument list, at most 1024 characters. */
static uint32_t wsprintf32(const uint32_t *args, int wide)
{
    void *out = (void *)(uintptr_t)args[0];
    const void *fmt = (const void *)(uintptr_t)args[1];
    const uint32_t *ap = args + 2;
    WCHAR w[1025];
    int o = 0;
#define FCH(i) (wide ? ((const WCHAR *)fmt)[i] : (WCHAR)((const unsigned char *)fmt)[i])
#define PUT(c) do { if (o < 1024) w[o++] = (WCHAR)(c); } while (0)
    for (int i = 0; FCH(i); i++) {
        WCHAR c = FCH(i);
        if (c != '%') { PUT(c); continue; }
        c = FCH(++i);
        if (c == '%') { PUT('%'); continue; }
        int left = 0, zero = 0, width = 0, prec = -1, size = 0, alt = 0;
        for (;; c = FCH(++i)) {
            if (c == '-') left = 1;
            else if (c == '0') zero = 1;
            else if (c == '#') alt = 1;
            else break;
        }
        while (c >= '0' && c <= '9') { width = width * 10 + (c - '0'); c = FCH(++i); }
        if (c == '.') {
            prec = 0;
            c = FCH(++i);
            while (c >= '0' && c <= '9') { prec = prec * 10 + (c - '0'); c = FCH(++i); }
        }
        if (c == 'l') { size = 1; c = FCH(++i); }
        else if (c == 'h') { size = -1; c = FCH(++i); }
        if (c == 'I' && FCH(i + 1) == '6' && FCH(i + 2) == '4') { size = 2; i += 3; c = FCH(i); }
        WCHAR tmp[64];
        int tn = 0;
        const void *str = NULL;
        int str_wide = 0;
        switch (c) {
        case 's': case 'S': {
            str = (const void *)(uintptr_t)*ap++;
            str_wide = c == 's' ? (size == 1 || (wide && size != -1)) : !(size == -1 || (wide && size != 1));
            static const WCHAR wnull[] = { '(', 'n', 'u', 'l', 'l', ')', 0 };
            if (!str) str = str_wide ? (const void *)wnull : (const void *)"(null)";
            break;
        }
        case 'c': case 'C': tmp[tn++] = (WCHAR)*ap++; break;
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': {
            uint64_t v = *ap++;
            if (size == 2) v |= (uint64_t)*ap++ << 32;
            int neg = 0;
            if ((c == 'd' || c == 'i') && (size == 2 ? (int64_t)v < 0 : (int32_t)v < 0)) {
                neg = 1;
                v = size == 2 ? (uint64_t)-(int64_t)v : (uint64_t)-(int64_t)(int32_t)v;
            }
            int base = (c == 'x' || c == 'X' || c == 'p') ? 16 : 10;
            if (c == 'p') { width = 8; zero = 1; }
            char d[24];
            int dn = 0;
            do { d[dn++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
            while (prec > dn) d[dn++] = '0', prec--;
            if (alt && base == 16) { d[dn++] = c == 'X' ? 'X' : 'x'; d[dn++] = '0'; }
            if (neg) d[dn++] = '-';
            while (dn) {
                char ch = d[--dn];
                tmp[tn++] = (WCHAR)(c == 'X' && ch >= 'a' ? ch - 32 : ch);
            }
            break;
        }
        default: PUT('%'); PUT(c); continue;
        }
        int len = tn;
        if (str) {
            len = 0;
            if (str_wide) while (((const WCHAR *)str)[len] && (prec < 0 || len < prec)) len++;
            else while (((const char *)str)[len] && (prec < 0 || len < prec)) len++;
        }
        int pad = width > len ? width - len : 0;
        if (!left) while (pad-- > 0) PUT(zero && !str ? '0' : ' ');
        for (int k = 0; k < len; k++)
            PUT(str ? (str_wide ? ((const WCHAR *)str)[k] : (WCHAR)((const unsigned char *)str)[k]) : tmp[k]);
        if (left) while (pad-- > 0) PUT(' ');
    }
#undef FCH
#undef PUT
    w[o] = 0;
    if (wide) {
        memcpy(out, w, (size_t)(o + 1) * sizeof(WCHAR));
        return (uint32_t)o;
    }
    char *u = w2u(w, o);
    size_t n = u ? strlen(u) : 0;
    if (n > 1024) n = 1024;
    memcpy(out, u ? u : "", n);
    ((char *)out)[n] = 0;
    free(u);
    return (uint32_t)n;
}

static uint32_t W u32_wsprintfW(uint64_t args) { return wsprintf32((const uint32_t *)(uintptr_t)args, 1); }
static uint32_t W u32_wsprintfA(uint64_t args) { return wsprintf32((const uint32_t *)(uintptr_t)args, 0); }

static uint32_t W ole_CoTaskMemRealloc(uint64_t p, uint64_t n)
{
    return (uint32_t)(uintptr_t)h32_realloc((void *)(uintptr_t)(uint32_t)p, (uint32_t)n ? (uint32_t)n : 1);
}

static uint32_t W ole_CoCreateInstance(uint64_t clsid, uint64_t outer, uint64_t ctx, uint64_t iid, uint64_t out)
{
    if ((uint32_t)out) *(uint32_t *)(uintptr_t)(uint32_t)out = 0;
    return 0x80040154u;                                 /* REGDB_E_CLASSNOTREG: no COM classes yet */
}

/* No shell icons or type names yet: an empty answer, as for a file the shell knows nothing of */
static uint32_t W sh_SHGetFileInfo(uint64_t path, uint64_t attrs, uint64_t info, uint64_t size, uint64_t flags)
{
    if ((uint32_t)info && (uint32_t)size) memset((void *)(uintptr_t)(uint32_t)info, 0, (uint32_t)size);
    return 0;
}

/* lstrcpyn: at most n-1 characters and a zero; the destination */
static uint32_t W k32_lstrcpynW32(uint64_t d, uint64_t s, uint64_t n)
{
    WCHAR *dst = (WCHAR *)(uintptr_t)(uint32_t)d;
    const WCHAR *src = (const WCHAR *)(uintptr_t)(uint32_t)s;
    int c = (int)(uint32_t)n;
    if (!dst || c <= 0) return 0;
    int i = 0;
    for (; src && i < c - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
    return (uint32_t)d;
}

static uint32_t W k32_lstrcpynA32(uint64_t d, uint64_t s, uint64_t n)
{
    char *dst = (char *)(uintptr_t)(uint32_t)d;
    const char *src = (const char *)(uintptr_t)(uint32_t)s;
    int c = (int)(uint32_t)n;
    if (!dst || c <= 0) return 0;
    int i = 0;
    for (; src && i < c - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
    return (uint32_t)d;
}

/* ---- small string and number helpers 32-bit programs import from kernel32 and user32 ---- */

static uint32_t W s_lstrcatW(uint64_t d, uint64_t a)
{
    WCHAR *dst = (WCHAR *)(uintptr_t)(uint32_t)d;
    const WCHAR *src = (const WCHAR *)(uintptr_t)(uint32_t)a;
    if (!dst) return 0;
    while (*dst) dst++;
    while (src && *src) *dst++ = *src++;
    *dst = 0;
    return (uint32_t)d;
}

static uint32_t W s_lstrcpyA(uint64_t d, uint64_t a)
{
    char *dst = (char *)(uintptr_t)(uint32_t)d;
    const char *src = str32(a);
    if (!dst) return 0;
    strcpy(dst, src ? src : "");
    return (uint32_t)d;
}

static uint32_t W s_lstrcmpiA(uint64_t a, uint64_t b)
{
    const char *x = str32(a) ? str32(a) : "", *y = str32(b) ? str32(b) : "";
    int r = strcasecmp(x, y);
    return (uint32_t)(r < 0 ? -1 : r > 0);
}

static uint32_t W s_MulDiv(uint64_t a, uint64_t b, uint64_t c)
{
    int64_t den = (int32_t)c;
    if (!den) return (uint32_t)-1;
    int64_t num = (int64_t)(int32_t)a * (int32_t)b;
    /* rounded half away from zero, as Windows does */
    int64_t q = ((num < 0) != (den < 0) ? num - den / 2 : num + den / 2) / den;
    if (q > 0x7fffffff || q < -0x7fffffffll - 1) return (uint32_t)-1;
    return (uint32_t)(int32_t)q;
}

static uint32_t W s_CompareFileTime(uint64_t a, uint64_t b)
{
    const uint32_t *x = (const uint32_t *)(uintptr_t)(uint32_t)a, *y = (const uint32_t *)(uintptr_t)(uint32_t)b;
    uint64_t u = (uint64_t)x[1] << 32 | x[0], v = (uint64_t)y[1] << 32 | y[0];
    return (uint32_t)(u < v ? -1 : u > v);
}

static uint32_t W s_CharNextW(uint64_t p)
{
    const WCHAR *w = (const WCHAR *)(uintptr_t)(uint32_t)p;
    if (!w || !*w) return (uint32_t)p;
    w++;
    if (*w >= 0xdc00 && *w < 0xe000 && w[-1] >= 0xd800 && w[-1] < 0xdc00) w++;   /* a surrogate pair */
    return (uint32_t)(uintptr_t)w;
}

static uint32_t W s_CharNextA(uint64_t p)
{
    const unsigned char *c = (const unsigned char *)(uintptr_t)(uint32_t)p;
    if (!c || !*c) return (uint32_t)p;
    c++;
    while ((*c & 0xc0) == 0x80) c++;                    /* UTF-8, winrun's ANSI code page */
    return (uint32_t)(uintptr_t)c;
}

static uint32_t W s_CharPrevW(uint64_t start, uint64_t p)
{
    const WCHAR *s0 = (const WCHAR *)(uintptr_t)(uint32_t)start, *w = (const WCHAR *)(uintptr_t)(uint32_t)p;
    if (!w || w <= s0) return (uint32_t)start;
    w--;
    if (w > s0 && *w >= 0xdc00 && *w < 0xe000 && w[-1] >= 0xd800 && w[-1] < 0xdc00) w--;
    return (uint32_t)(uintptr_t)w;
}


static uint32_t W adv_LookupPrivilegeValue(uint64_t sys, uint64_t name, uint64_t luid)
{
    if ((uint32_t)luid) memset((void *)(uintptr_t)(uint32_t)luid, 0, 8);
    return 1;
}

WINAPI int user32_MessageBoxW(HANDLE owner, const WCHAR *text, const WCHAR *caption, UINT type);

/* MSGBOXPARAMSW, 32-bit: cbSize, hwndOwner, hInstance, lpszText, lpszCaption, dwStyle, ... */
static uint32_t W u32_MessageBoxIndirectW(uint64_t p)
{
    const uint32_t *m = (const uint32_t *)(uintptr_t)(uint32_t)p;
    if (!m) return 0;
    if (w64_trace) {
        char *t = m[3] ? w2u((const WCHAR *)(uintptr_t)m[3], -1) : NULL;
        fprintf(stderr, "[32]   MessageBoxIndirectW cb=%u text=\"%s\"\n", m[0], t ? t : "(null)");
        free(t);
    }
    return (uint32_t)user32_MessageBoxW((HANDLE)(intptr_t)(int32_t)m[1], (const WCHAR *)(uintptr_t)m[3],
                                        (const WCHAR *)(uintptr_t)m[4], m[5] & 0xfffff);
}

WINAPI BOOL k32_CloseHandle(HANDLE h);

/* ShellExecuteEx, SHELLEXECUTEINFOW 32-bit: cbSize, fMask, hwnd, lpVerb, lpFile, lpParameters,
 * lpDirectory, nShow, hInstApp (32), ..., hProcess (56).  A program (.exe, .com, .bat) runs as
 * CreateProcess would run it, for "open" and "runas" alike (no elevation here); for other files
 * there are no associations yet. */
static uint32_t W sh_ShellExecuteExW(uint64_t p)
{
    uint32_t *e = (uint32_t *)(uintptr_t)(uint32_t)p;
    if (!e || e[0] < 60) {
        set_error(87);
        return 0;
    }
    const WCHAR *file = (const WCHAR *)(uintptr_t)e[4], *params = (const WCHAR *)(uintptr_t)e[5],
                *dir = (const WCHAR *)(uintptr_t)e[6];
    if (w64_trace) {
        char *f = file ? w2u(file, -1) : NULL, *a = params ? w2u(params, -1) : NULL;
        fprintf(stderr, "[32]   ShellExecuteExW \"%s\" %s\n", f ? f : "", a ? a : "");
        free(f);
        free(a);
    }
    size_t fl = 0;
    while (file && file[fl]) fl++;
    int program = 0;
    if (fl > 4) {
        WCHAR x[5];
        for (int i = 0; i < 4; i++) x[i] = (WCHAR)(file[fl - 4 + i] | (file[fl - 4 + i] >= 'A' && file[fl - 4 + i] <= 'Z' ? 32 : 0));
        x[4] = 0;
        program = (x[0] == '.' && ((x[1] == 'e' && x[2] == 'x' && x[3] == 'e') || (x[1] == 'c' && x[2] == 'o' && x[3] == 'm') ||
                                   (x[1] == 'b' && x[2] == 'a' && x[3] == 't')));
    }
    if (!program) {
        e[8] = 31;                                      /* SE_ERR_NOASSOC */
        set_error(1155);                                /* ERROR_NO_ASSOCIATION */
        return 0;
    }
    size_t pl = 0;
    while (params && params[pl]) pl++;
    WCHAR *cmd = h32_alloc((fl + pl + 4) * sizeof(WCHAR), 0);
    if (!cmd) {
        set_error(8);
        return 0;
    }
    size_t k = 0;
    cmd[k++] = '"';
    for (size_t i = 0; i < fl; i++) cmd[k++] = file[i];
    cmd[k++] = '"';
    if (pl) {
        cmd[k++] = ' ';
        for (size_t i = 0; i < pl; i++) cmd[k++] = params[i];
    }
    cmd[k] = 0;
    uint32_t si[17] = { 68 }, pi[4] = { 0 };
    si[11] = 1;                                         /* STARTF_USESHOWWINDOW */
    ((uint16_t *)(si + 12))[0] = (uint16_t)e[7];
    uint32_t ok = create_process32(1, (uint64_t)(uintptr_t)file, (uint64_t)(uintptr_t)cmd, 0, 0, 0, 0, 0,
                                   (uint64_t)(uintptr_t)dir, (uint64_t)(uintptr_t)si, (uint64_t)(uintptr_t)pi);
    h32_free(cmd);
    if (!ok) {
        e[8] = 2;                                       /* SE_ERR_FNF */
        return 0;
    }
    e[8] = 42;                                          /* hInstApp: above 32 means it worked */
    if (e[1] & 0x40) e[14] = pi[0];                     /* SEE_MASK_NOCLOSEPROCESS: the caller's to close */
    else k32_CloseHandle((HANDLE)(uintptr_t)pi[0]);
    k32_CloseHandle((HANDLE)(uintptr_t)pi[1]);
    return 1;
}

/* ---- the program's own 32-bit DLLs (plugins and the like) ----
 *
 * Mapped below 4 GiB like the program, relocated, their imports bound
 * (to winrun's functions through stubs, or to another of these DLLs),
 * DllMain called once.  They stay loaded. */

#define MAX_DLL32 64
static struct dll32 {
    char path[512];             /* as Windows names it */
    char base[64];
    uint8_t *img;
    uint32_t size, exp_rva, exp_size;
} dll32s[MAX_DLL32];
static int ndll32;
static pthread_mutex_t dll32_lock = PTHREAD_MUTEX_INITIALIZER;

static struct dll32 *dll32_of(uint32_t base)
{
    for (int i = 0; i < ndll32; i++)
        if ((uint32_t)(uintptr_t)dll32s[i].img == base) return &dll32s[i];
    return NULL;
}

static const char *dll32_path(uint32_t base)
{
    struct dll32 *d = base ? dll32_of(base) : NULL;
    return d ? d->path : NULL;
}

static uint32_t dll32_find(const char *name)
{
    char b[64];
    w64_dll_base(name, b, sizeof b);
    for (int i = 0; i < ndll32; i++)
        if (!strcmp(dll32s[i].base, b)) return (uint32_t)(uintptr_t)dll32s[i].img;
    return 0;
}

static uint32_t dll32_export(uint32_t base, const char *name, uint32_t ord)
{
    struct dll32 *d = dll32_of(base);
    if (!d || !d->exp_rva || d->exp_size < 40) return 0;
    const uint8_t *img = d->img;
    const uint32_t *e = (const uint32_t *)(img + d->exp_rva);
    uint32_t obase = e[4], nfn = e[5], nnames = e[6], afn = e[7], anames = e[8], aords = e[9];
    if (!in_image(d->size, afn, nfn * 4) || !in_image(d->size, anames, nnames * 4) ||
        !in_image(d->size, aords, nnames * 2))
        return 0;
    uint32_t idx = ~0u;
    if (name) {
        for (uint32_t i = 0; i < nnames; i++) {
            uint32_t r = ((const uint32_t *)(img + anames))[i];
            if (in_image(d->size, r, 1) && !strcmp((const char *)(img + r), name)) {
                idx = ((const uint16_t *)(img + aords))[i];
                break;
            }
        }
    } else if (ord >= obase)
        idx = ord - obase;
    if (idx >= nfn) return 0;
    uint32_t rva = ((const uint32_t *)(img + afn))[idx];
    if (!rva || (rva >= d->exp_rva && rva < d->exp_rva + d->exp_size)) return 0;   /* none, or forwarded */
    return base + rva;
}

/* the file for a DLL's name: as given if it has a directory, else next to the program */
static char *dll32_file(const char *name)
{
    char *u = NULL;
    if (strchr(name, '\\') || strchr(name, '/') || strchr(name, ':')) u = win_to_unix(name);
    else {
        char *dir = strdup(exe_path ? exe_path : ".");
        char *slash = dir ? strrchr(dir, '/') : NULL;
        if (slash) *slash = 0;
        size_t n = strlen(dir ? dir : ".") + strlen(name) + 8;
        u = malloc(n);
        if (u) snprintf(u, n, "%s/%s", slash ? dir : ".", name);
        free(dir);
    }
    if (u && access(u, R_OK) && !strchr(name, '.')) {     /* "plugin" means plugin.dll */
        size_t n = strlen(u) + 5;
        char *v = malloc(n);
        if (v) snprintf(v, n, "%s.dll", u);
        free(u);
        u = v;
    }
    return u;
}

static uint32_t dll32_load(const char *name)
{
    uint32_t have = dll32_find(name);
    if (have) return have;
    char *file = dll32_file(name);
    int fd = file ? open(file, O_RDONLY | O_CLOEXEC) : -1;
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0 || st.st_size < 0x200) {
        if (fd >= 0) close(fd);
        free(file);
        set_error(126);
        return 0;
    }
    uint8_t *f = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) {
        free(file);
        set_error(126);
        return 0;
    }
    uint32_t size;
    const struct pe32_opt *o;
    uint8_t *img = map_image32(file, f, (size_t)st.st_size, &size, &o);
    munmap(f, (size_t)st.st_size);
    if (!img) {
        free(file);
        set_error(193);                                 /* ERROR_BAD_EXE_FORMAT */
        return 0;
    }
    pthread_mutex_lock(&dll32_lock);
    if (ndll32 >= MAX_DLL32) {
        pthread_mutex_unlock(&dll32_lock);
        free(file);
        set_error(8);
        return 0;
    }
    struct dll32 *d = &dll32s[ndll32];
    memset(d, 0, sizeof *d);
    char *wp = unix_to_win(file);
    snprintf(d->path, sizeof d->path, "%s", wp ? wp : name);
    free(wp);
    free(file);
    w64_dll_base(name, d->base, sizeof d->base);
    d->img = img;
    d->size = size;
    if (o->number_of_rva_and_sizes > 0 && in_image(size, o->dir[0].rva, o->dir[0].size)) {
        d->exp_rva = o->dir[0].rva;
        d->exp_size = o->dir[0].size;
    }
    ndll32++;                                           /* findable before DllMain, as on Windows */
    pthread_mutex_unlock(&dll32_lock);
    uint32_t base = (uint32_t)(uintptr_t)img;
    /* its imports */
    const struct pe_dirent *dimp = o->number_of_rva_and_sizes > 1 ? &o->dir[1] : NULL;
    if (dimp && dimp->rva && in_image(size, dimp->rva, 20)) {
        for (const struct pe_import *im = (const void *)(img + dimp->rva);
             (const uint8_t *)(im + 1) <= img + size && (im->name || im->first_thunk); im++) {
            if (!in_image(size, im->name, 1)) break;
            const char *dll = (const char *)(img + im->name);
            char b[64];
            w64_dll_base(dll, b, sizeof b);
            uint32_t own = w64_known_dll(b) ? 0 : dll32_load(dll);   /* another DLL of the program's */
            uint32_t t = im->original_first_thunk ? im->original_first_thunk : im->first_thunk;
            for (uint32_t k = 0; in_image(size, t, 4) && in_image(size, im->first_thunk + 4 * k, 4); t += 4, k++) {
                uint32_t v = *(uint32_t *)(img + t);
                if (!v) break;
                uint32_t *slot = (uint32_t *)(img + im->first_thunk + 4 * k);
                if (own) {
                    *slot = v & 0x80000000u ? dll32_export(own, NULL, v & 0xffff)
                                            : in_image(size, v + 2, 1) ? dll32_export(own, (const char *)(img + v + 2), 0) : 0;
                    continue;
                }
                const char *fname = (v & 0x80000000u) ? by_ordinal(dll, v & 0xffff) :
                                    in_image(size, v + 2, 1) ? (const char *)(img + v + 2) : NULL;
                if (!fname) fname = "(번호)";
                uint32_t nat = strcmp(fname, "(번호)") ? native_of(fname) : 0;
                if (nat) {
                    *slot = nat;
                    continue;
                }
                pthread_mutex_lock(&imports_lock);
                if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_SIZE - LOW_STUB) / 16) - 1) {
                    pthread_mutex_unlock(&imports_lock);
                    *slot = 0;
                    continue;
                }
                int named = strcmp(fname, "(번호)") != 0;
                imports[nimports] = (struct import32){ dll, fname, named ? fn_of(dll, fname) : NULL, sig_of(fname),
                                                       is_cdecl(dll) || (sig_of(fname) && sig_of(fname)[0] == 'V') };
                *slot = stub(nimports);
                __atomic_store_n(&nimports, nimports + 1, __ATOMIC_RELEASE);
                pthread_mutex_unlock(&imports_lock);
            }
        }
    }
    /* DllMain(instance, DLL_PROCESS_ATTACH, NULL) */
    if (o->address_of_entry_point && cur_vars) {
        uint32_t args[3] = { base, 1, 0 };
        if (w64_trace) fprintf(stderr, "[32]   DllMain of %s\n", d->path);
        if (!call32(base + o->address_of_entry_point, args, 3)) {
            set_error(1114);                            /* ERROR_DLL_INIT_FAILED */
            return 0;
        }
    }
    return base;
}

static uint32_t W s_lstrcpyW(uint64_t d, uint64_t a)
{
    WCHAR *dst = (WCHAR *)(uintptr_t)(uint32_t)d;
    const WCHAR *src = (const WCHAR *)(uintptr_t)(uint32_t)a;
    if (!dst) return 0;
    while (src && *src) *dst++ = *src++;
    *dst = 0;
    return (uint32_t)d;
}

/* A 32-bit program here runs as under WoW64 on 64-bit Windows: it is told so,
 * and the native system is x64. */
static uint32_t W k32_IsWow64Process32(uint64_t h, uint64_t p)
{
    if ((uint32_t)p) *(uint32_t *)(uintptr_t)(uint32_t)p = 1;
    return 1;
}

static uint32_t W k32_IsWow64Process2_32(uint64_t h, uint64_t proc, uint64_t native)
{
    if ((uint32_t)proc) *(uint16_t *)(uintptr_t)(uint32_t)proc = 0x014c;      /* IMAGE_FILE_MACHINE_I386 */
    if ((uint32_t)native) *(uint16_t *)(uintptr_t)(uint32_t)native = 0x8664;  /* IMAGE_FILE_MACHINE_AMD64 */
    return 1;
}

static uint32_t W k32_GetNativeSystemInfo32(uint64_t p)
{
    k32_GetSystemInfo(p);
    uint8_t *si = (uint8_t *)(uintptr_t)(uint32_t)p;
    *(uint16_t *)si = 9;                                /* PROCESSOR_ARCHITECTURE_AMD64 */
    *(uint32_t *)(si + 24) = 8664;                      /* PROCESSOR_AMD_X8664 */
    return 0;
}

/* A SID the program frees with FreeSid: made below 4 GiB, where it can
 * read it. */
static uint32_t W a32_AllocateAndInitializeSid(uint64_t auth, uint64_t n, uint64_t s0, uint64_t s1, uint64_t s2,
                                              uint64_t s3, uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7,
                                              uint64_t out)
{
    uint32_t *o = (uint32_t *)(uintptr_t)(uint32_t)out;
    const uint8_t *a = (const uint8_t *)(uintptr_t)(uint32_t)auth;
    if (!o || !a || (uint8_t)n > 8) {
        set_error(87);                                  /* ERROR_INVALID_PARAMETER */
        return 0;
    }
    uint8_t *sid = h32_alloc(8 + 4 * (uint8_t)n, 1);
    if (!sid) { set_error(8); return 0; }
    sid[0] = 1;
    sid[1] = (uint8_t)n;
    memcpy(sid + 2, a, 6);
    const uint64_t sub[8] = { s0, s1, s2, s3, s4, s5, s6, s7 };
    for (int k = 0; k < (uint8_t)n; k++) {
        uint32_t v = (uint32_t)sub[k];
        memcpy(sid + 8 + 4 * k, &v, 4);
    }
    *o = (uint32_t)(uintptr_t)sid;
    return 1;
}

static uint32_t W a32_FreeSid(uint64_t sid)
{
    h32_free((void *)(uintptr_t)(uint32_t)sid);
    return 0;
}

/* ---- 32-bit window procedures ----
 *
 * winrun's window code calls a window procedure as a 64-bit function.  A
 * 32-bit program's procedure gets a small 64-bit thunk that calls it with
 * call32 (wndproc32_bridge); a 64-bit procedure handed to the program
 * (GetClassInfo, GetWindowLong) gets a 32-bit stub that calls it, so the
 * program can call it or give it back.  Messages whose parameters are
 * structures winrun made above 4 GiB are converted (CREATESTRUCT) or get
 * the default handling. */

WINAPI LRESULT user32_DefWindowProcW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp);
WINAPI LRESULT user32_CallWindowProcW(void *proc, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp);
WINAPI uint16_t user32_RegisterClassExW(const void *wc);
WINAPI uint16_t user32_RegisterClassExA(const void *wc);
WINAPI BOOL user32_GetClassInfoExW(HANDLE inst, const WCHAR *name, void *out);
WINAPI BOOL user32_GetClassInfoExA(HANDLE inst, const char *name, void *out);
WINAPI LONG_PTR user32_SetWindowLongPtrW(HANDLE hwnd, int i, LONG_PTR v);
WINAPI BOOL user32_GetMessageW(MSG *m, HANDLE hwnd, UINT lo, UINT hi);
WINAPI BOOL user32_PeekMessageW(MSG *m, HANDLE hwnd, UINT lo, UINT hi, UINT flags);
WINAPI LRESULT user32_DispatchMessageW(const MSG *m);
WINAPI BOOL user32_TranslateMessage(const MSG *m);
WINAPI BOOL user32_IsDialogMessageW(HANDLE dlg, MSG *m);
WINAPI HANDLE user32_BeginPaint(HANDLE hwnd, PAINTSTRUCT *ps);
WINAPI BOOL user32_EndPaint(HANDLE hwnd, const PAINTSTRUCT *ps);

struct wcx64 {                          /* WNDCLASSEXW as winrun's window code has it */
    UINT cbSize, style;
    void *proc;
    int cls_extra, wnd_extra;
    HANDLE inst, icon, cursor, brush;
    const void *menu, *name;
    HANDLE icon_sm;
};

#define MAX_WP32 256
#define WP32_THUNK 64
static struct { uint32_t p32; uint8_t *thunk; } wp32[MAX_WP32];
static int nwp32;
static uint8_t *wp32_code;
static pthread_mutex_t wp32_lock = PTHREAD_MUTEX_INITIALIZER;
static const char wp64_name[] = "(창 함수)";     /* the import entry of a 64-bit procedure's stub */

static intptr_t W wndproc32_bridge(uint64_t p, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp);

static WCHAR *low_wstr(const WCHAR *s)
{
    if (!s || (uintptr_t)s < 0x10000 || !((uintptr_t)s >> 32)) return (WCHAR *)s;
    size_t n = 0;
    while (s[n]) n++;
    WCHAR *d = h32_alloc(2 * (n + 1), 0);
    if (d) memcpy(d, s, 2 * (n + 1));
    return d;
}

static void free_low(const void *orig, void *copy)
{
    if (copy && copy != orig) h32_free(copy);
}

static intptr_t W wndproc32_bridge(uint64_t p, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if ((uint64_t)(uintptr_t)hwnd >> 32) return user32_DefWindowProcW(hwnd, msg, wp, lp);
    uint32_t args[4] = { (uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, (uint32_t)lp };
    uint32_t *cs = NULL;
    WCHAR *name = NULL, *cls = NULL;
    const uint8_t *c64 = (const uint8_t *)(uintptr_t)lp;
    int high = (uint64_t)lp >> 32 && (int64_t)lp > 0;
    if ((msg == 0x0001 || msg == 0x0081) && high) {    /* WM_CREATE, WM_NCCREATE: CREATESTRUCTW */
        cs = h32_alloc(48, 1);
        if (!cs) return msg == 0x0081 ? 0 : -1;
        const WCHAR *n64 = *(const WCHAR *const *)(c64 + 56), *k64 = *(const WCHAR *const *)(c64 + 64);
        name = low_wstr(n64);
        cls = low_wstr(k64);
        cs[0] = (uint32_t)*(const uint64_t *)c64;                 /* lpCreateParams */
        cs[1] = (uint32_t)*(const uint64_t *)(c64 + 8);           /* hInstance */
        cs[2] = (uint32_t)*(const uint64_t *)(c64 + 16);          /* hMenu */
        cs[3] = (uint32_t)*(const uint64_t *)(c64 + 24);          /* hwndParent */
        memcpy(cs + 4, c64 + 32, 20);                             /* cy, cx, y, x, style */
        cs[9] = (uint32_t)(uintptr_t)name;
        cs[10] = (uint32_t)(uintptr_t)cls;
        cs[11] = *(const uint32_t *)(c64 + 72);                   /* dwExStyle */
        args[3] = (uint32_t)(uintptr_t)cs;
    } else if ((uint64_t)wp >> 32 || (int64_t)lp > 0xffffffffll || (int64_t)lp < -0x80000000ll) {
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    intptr_t r = (intptr_t)(int32_t)call32((uint32_t)p, args, 4);
    if (cs) {
        free_low(*(const WCHAR *const *)(c64 + 56), name);
        free_low(*(const WCHAR *const *)(c64 + 64), cls);
        h32_free(cs);
    }
    return r;
}

/* The 64-bit procedure for a 32-bit one: its thunk, made once.
 *   sub rsp,56; mov [rsp+32],r9; mov r9,r8; mov r8,rdx; mov rdx,rcx;
 *   mov rcx,p; mov rax,bridge; call rax; add rsp,56; ret */
static void *wp_to64(uint32_t p)
{
    if (!p) return NULL;
    uint32_t s = p - (uint32_t)(uintptr_t)(low + LOW_STUB);
    if (p >= (uint32_t)(uintptr_t)(low + LOW_STUB) && !(s % 16)) {
        int i = (int)(s / 16);
        pthread_mutex_lock(&imports_lock);
        void *fn = i < nimports && imports[i].name == wp64_name ? imports[i].fn : NULL;
        pthread_mutex_unlock(&imports_lock);
        if (fn) return fn;
    }
    pthread_mutex_lock(&wp32_lock);
    for (int i = 0; i < nwp32; i++)
        if (wp32[i].p32 == p) {
            pthread_mutex_unlock(&wp32_lock);
            return wp32[i].thunk;
        }
    if (!wp32_code) {
        void *m = mmap(NULL, MAX_WP32 * WP32_THUNK, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        wp32_code = m == MAP_FAILED ? NULL : m;
    }
    if (!wp32_code || nwp32 >= MAX_WP32) {
        pthread_mutex_unlock(&wp32_lock);
        w64_die("32비트 창 함수가 너무 많습니다", "too many 32-bit window procedures");
    }
    uint8_t *t = wp32_code + WP32_THUNK * nwp32, *q = t;
    static const uint8_t head[] = { 0x48, 0x83, 0xec, 0x38, 0x4c, 0x89, 0x4c, 0x24, 0x20, 0x4d, 0x89, 0xc1,
                                    0x49, 0x89, 0xd0, 0x48, 0x89, 0xca, 0x48, 0xb9 };
    memcpy(q, head, sizeof head);
    q += sizeof head;
    uint64_t v = p;
    memcpy(q, &v, 8);
    q += 8;
    *q++ = 0x48;
    *q++ = 0xb8;
    v = (uint64_t)(uintptr_t)wndproc32_bridge;
    memcpy(q, &v, 8);
    q += 8;
    static const uint8_t tail[] = { 0xff, 0xd0, 0x48, 0x83, 0xc4, 0x38, 0xc3 };
    memcpy(q, tail, sizeof tail);
    wp32[nwp32].p32 = p;
    wp32[nwp32].thunk = t;
    __atomic_store_n(&nwp32, nwp32 + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&wp32_lock);
    return t;
}

/* The 32-bit procedure for a 64-bit one: the program's own back, or a stub */
static uint32_t wp_to32(void *f)
{
    if (!f) return 0;
    int n = __atomic_load_n(&nwp32, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (wp32[i].thunk == f) return wp32[i].p32;
    pthread_mutex_lock(&imports_lock);
    for (int i = 0; i < nimports; i++)
        if (imports[i].name == wp64_name && imports[i].fn == f) {
            pthread_mutex_unlock(&imports_lock);
            return stub(i);
        }
    if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_SIZE - LOW_STUB) / 16) - 1) {
        pthread_mutex_unlock(&imports_lock);
        return 0;
    }
    imports[nimports] = (struct import32){ "user32.dll", wp64_name, f, "huui", 0 };
    uint32_t at = stub(nimports);
    __atomic_store_n(&nimports, nimports + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&imports_lock);
    return at;
}


/* WNDCLASS(EX) in 32 bits: [cbSize,] style, proc, extra, extra, inst, icon, cursor, brush, menu, name[, icon_sm] */
static uint32_t register_class32(const uint32_t *w, int ex, int wide)
{
    if (!w) { set_error(87); return 0; }
    const uint32_t *f = ex ? w + 1 : w;
    struct wcx64 c = { sizeof c, f[0], wp_to64(f[1]), (int)f[2], (int)f[3], h32(f[4] == image32 ? 0 : f[4]),
                       h32(f[5]), h32(f[6]), h32(f[7]), (const void *)(uintptr_t)f[8], (const void *)(uintptr_t)f[9],
                       ex ? h32(f[10]) : NULL };
    return wide ? user32_RegisterClassExW(&c) : user32_RegisterClassExA(&c);
}

static uint32_t W u32_RegisterClassW(uint64_t w) { return register_class32((const uint32_t *)(uintptr_t)(uint32_t)w, 0, 1); }
static uint32_t W u32_RegisterClassA(uint64_t w) { return register_class32((const uint32_t *)(uintptr_t)(uint32_t)w, 0, 0); }
static uint32_t W u32_RegisterClassExW(uint64_t w) { return register_class32((const uint32_t *)(uintptr_t)(uint32_t)w, 1, 1); }
static uint32_t W u32_RegisterClassExA(uint64_t w) { return register_class32((const uint32_t *)(uintptr_t)(uint32_t)w, 1, 0); }

static uint32_t class_info32(uint64_t inst, uint64_t name, uint64_t out, int ex, int wide)
{
    struct wcx64 c;
    memset(&c, 0, sizeof c);
    c.cbSize = sizeof c;
    BOOL ok = wide ? user32_GetClassInfoExW(h32(inst), (const WCHAR *)(uintptr_t)(uint32_t)name, &c)
                   : user32_GetClassInfoExA(h32(inst), (const char *)(uintptr_t)(uint32_t)name, &c);
    uint32_t *w = (uint32_t *)(uintptr_t)(uint32_t)out;
    if (!ok || !w) return 0;
    uint32_t *f = ex ? w + 1 : w;
    f[0] = c.style;
    f[1] = wp_to32(c.proc);
    f[2] = (uint32_t)c.cls_extra;
    f[3] = (uint32_t)c.wnd_extra;
    f[4] = c.inst ? (uint32_t)(uintptr_t)c.inst : (uint32_t)inst;
    f[5] = (uint32_t)(uintptr_t)c.icon;
    f[6] = (uint32_t)(uintptr_t)c.cursor;
    f[7] = (uint32_t)(uintptr_t)c.brush;
    f[8] = 0;                                           /* menu name */
    f[9] = (uint32_t)name;                              /* the name asked for */
    if (ex) f[10] = (uint32_t)(uintptr_t)c.icon_sm;
    return 1;
}

static uint32_t W u32_GetClassInfoW(uint64_t i, uint64_t n, uint64_t o) { return class_info32(i, n, o, 0, 1); }
static uint32_t W u32_GetClassInfoA(uint64_t i, uint64_t n, uint64_t o) { return class_info32(i, n, o, 0, 0); }
static uint32_t W u32_GetClassInfoExW(uint64_t i, uint64_t n, uint64_t o) { return class_info32(i, n, o, 1, 1); }
static uint32_t W u32_GetClassInfoExA(uint64_t i, uint64_t n, uint64_t o) { return class_info32(i, n, o, 1, 0); }

static uint32_t W u32_CallWindowProc(uint64_t proc, uint64_t h, uint64_t msg, uint64_t wp, uint64_t lp)
{
    void *f = wp_to64((uint32_t)proc);
    if (!f) return 0;
    return (uint32_t)user32_CallWindowProcW(f, h32(h), (UINT)msg, (WPARAM)(uint32_t)wp, (LPARAM)(int32_t)lp);
}

/* MSG in 32 bits: hwnd, message, wParam, lParam, time, pt (28 bytes) */
static void msg_to32(const MSG *m, uint32_t *o)
{
    o[0] = (uint32_t)(uintptr_t)m->hwnd;
    o[1] = m->message;
    o[2] = (uint32_t)m->wParam;
    o[3] = (uint32_t)m->lParam;
    o[4] = m->time;
    o[5] = (uint32_t)m->pt.x;
    o[6] = (uint32_t)m->pt.y;
}

static void msg_to64(const uint32_t *o, MSG *m)
{
    memset(m, 0, sizeof *m);
    m->hwnd = h32(o[0]);
    m->message = o[1];
    m->wParam = o[2];
    m->lParam = (LPARAM)(int32_t)o[3];
    m->time = o[4];
    m->pt.x = (int32_t)o[5];
    m->pt.y = (int32_t)o[6];
}

static uint32_t W u32_GetMessage(uint64_t m, uint64_t h, uint64_t lo, uint64_t hi)
{
    MSG x;
    BOOL r = user32_GetMessageW(&x, h32(h), (UINT)lo, (UINT)hi);
    if (r != -1 && (uint32_t)m) msg_to32(&x, (uint32_t *)(uintptr_t)(uint32_t)m);
    return (uint32_t)r;
}

static uint32_t W u32_PeekMessage(uint64_t m, uint64_t h, uint64_t lo, uint64_t hi, uint64_t flags)
{
    MSG x;
    BOOL r = user32_PeekMessageW(&x, h32(h), (UINT)lo, (UINT)hi, (UINT)flags);
    if (r && (uint32_t)m) msg_to32(&x, (uint32_t *)(uintptr_t)(uint32_t)m);
    return (uint32_t)r;
}

static uint32_t W u32_DispatchMessage(uint64_t m)
{
    if (!(uint32_t)m) return 0;
    MSG x;
    msg_to64((const uint32_t *)(uintptr_t)(uint32_t)m, &x);
    return (uint32_t)user32_DispatchMessageW(&x);
}

static uint32_t W u32_TranslateMessage(uint64_t m)
{
    if (!(uint32_t)m) return 0;
    MSG x;
    msg_to64((const uint32_t *)(uintptr_t)(uint32_t)m, &x);
    return (uint32_t)user32_TranslateMessage(&x);
}

static uint32_t W u32_IsDialogMessage(uint64_t d, uint64_t m)
{
    if (!(uint32_t)m) return 0;
    MSG x;
    msg_to64((const uint32_t *)(uintptr_t)(uint32_t)m, &x);
    return (uint32_t)user32_IsDialogMessageW(h32(d), &x);
}

/* PAINTSTRUCT in 32 bits: hdc, fErase, rcPaint, fRestore, fIncUpdate, reserved (64 bytes) */
static uint32_t W u32_BeginPaint(uint64_t h, uint64_t ps)
{
    PAINTSTRUCT p;
    memset(&p, 0, sizeof p);
    HANDLE dc = user32_BeginPaint(h32(h), &p);
    uint32_t *o = (uint32_t *)(uintptr_t)(uint32_t)ps;
    if (o) {
        memset(o, 0, 64);
        o[0] = (uint32_t)(uintptr_t)p.hdc;
        o[1] = (uint32_t)p.fErase;
        memcpy(o + 2, &p.rcPaint, 16);
        o[6] = (uint32_t)p.fRestore;
        o[7] = (uint32_t)p.fIncUpdate;
    }
    return (uint32_t)(uintptr_t)dc;
}

static uint32_t W u32_EndPaint(uint64_t h, uint64_t ps)
{
    const uint32_t *o = (const uint32_t *)(uintptr_t)(uint32_t)ps;
    PAINTSTRUCT p;
    memset(&p, 0, sizeof p);
    if (o) {
        p.hdc = h32(o[0]);
        p.fErase = (BOOL)o[1];
        memcpy(&p.rcPaint, o + 2, 16);
    }
    return (uint32_t)user32_EndPaint(h32(h), &p);
}

WINAPI int gdi32_GetObjectW(HANDLE h, int size, void *out);

/* GetObject: a BITMAP holds a pointer (bmBits), so it is 24 bytes in 32
 * bits and 32 in 64; the other objects (LOGFONT, LOGPEN, LOGBRUSH) are
 * the same in both. */
static uint32_t W g32_GetObject(uint64_t h, uint64_t cb, uint64_t out)
{
    uint8_t tmp[128];
    int n = gdi32_GetObjectW(h32(h), sizeof tmp, tmp);
    if (n <= 0) return 0;
    int bitmap = n == 32;
    int want = bitmap ? 24 : n;
    uint8_t *o = (uint8_t *)(uintptr_t)(uint32_t)out;
    if (!o) return (uint32_t)want;
    if (bitmap) {
        uint32_t bits = (uint32_t)*(uint64_t *)(tmp + 24);
        memmove(tmp + 20, &bits, 4);
    }
    int c = (int)(uint32_t)cb < want ? (int)(uint32_t)cb : want;
    memcpy(o, tmp, (size_t)c);
    return (uint32_t)c;
}

/* ---- more user32, kernel32 and shell32 for 32-bit programs ---- */

WINAPI BOOL user32_PtInRect(const RECT *r, POINT p);
WINAPI DWORD user32_MsgWaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms, DWORD mask);
WINAPI DWORD k32_FormatMessageW(DWORD flags, const void *src, DWORD id, DWORD lang, WCHAR *buf, DWORD size, void *args);
WINAPI LONG shell32_SHGetFolderPathA(HANDLE hwnd, int csidl, HANDLE token, DWORD flags, char *out);

/* PtInRect takes the POINT by value: two 32-bit words on the stack */
static uint32_t W u32_PtInRect(uint64_t r, uint64_t x, uint64_t y)
{
    if (!(uint32_t)r) return 0;
    POINT p = { (LONG)(int32_t)x, (LONG)(int32_t)y };
    return (uint32_t)user32_PtInRect((const RECT *)(uintptr_t)(uint32_t)r, p);
}

/* handles arrays: 32-bit handles widened */
static uint32_t W u32_MsgWaitForMultipleObjects(uint64_t n, uint64_t hs, uint64_t all, uint64_t ms, uint64_t mask)
{
    HANDLE h[64];
    uint32_t c = (uint32_t)n;
    if (c > 64) { set_error(87); return 0xffffffffu; }
    const uint32_t *in = (const uint32_t *)(uintptr_t)(uint32_t)hs;
    for (uint32_t i = 0; i < c; i++) h[i] = h32(in[i]);
    return user32_MsgWaitForMultipleObjects(c, h, (BOOL)all, (DWORD)ms, (DWORD)mask);
}

/* FormatMessage: with FORMAT_MESSAGE_ALLOCATE_BUFFER the text goes in
 * memory below 4 GiB, which LocalFree frees */
static uint32_t W k32_FormatMessage32W(uint64_t flags, uint64_t src, uint64_t id, uint64_t lang, uint64_t buf,
                                       uint64_t size, uint64_t args)
{
    DWORD f = (DWORD)flags | 0x200;                     /* inserts are not filled in (32-bit va_list) */
    if (!(f & 0x100))
        return k32_FormatMessageW(f, (const void *)(uintptr_t)(uint32_t)src, (DWORD)id, (DWORD)lang,
                                  (WCHAR *)(uintptr_t)(uint32_t)buf, (DWORD)size, NULL);
    WCHAR *t = NULL;
    DWORD n = k32_FormatMessageW(f, (const void *)(uintptr_t)(uint32_t)src, (DWORD)id, (DWORD)lang, (WCHAR *)&t,
                                 (DWORD)size, NULL);
    uint32_t *out = (uint32_t *)(uintptr_t)(uint32_t)buf;
    if (!n || !t || !out) return 0;
    WCHAR *low32 = h32_alloc(2 * ((size_t)n + 1), 0);
    if (!low32) { set_error(8); return 0; }
    memcpy(low32, t, 2 * ((size_t)n + 1));
    void *lf = w64_export_fn("kernel32", "LocalFree");  /* the 64-bit LocalAlloc's text */
    if (lf) ((uint64_t (W *)(uint64_t))lf)((uint64_t)(uintptr_t)t);
    *out = (uint32_t)(uintptr_t)low32;
    return n;
}

/* Item lists (PIDLs) for folders: one item holding the folder's path
 * ("Ditto" then UTF-16), then the empty item that ends a list. */
static const uint8_t pidl_tag[6] = { 'D', 'i', 't', 't', 'o', 0 };

static uint32_t make_pidl(const WCHAR *path)
{
    size_t n = 0;
    while (path[n]) n++;
    size_t cb = 2 + sizeof pidl_tag + 2 * (n + 1);
    if (cb > 0xfff0) return 0;
    uint8_t *p = h32_alloc(cb + 2, 1);
    if (!p) return 0;
    uint16_t c = (uint16_t)cb;
    memcpy(p, &c, 2);
    memcpy(p + 2, pidl_tag, sizeof pidl_tag);
    memcpy(p + 2 + sizeof pidl_tag, path, 2 * (n + 1));
    return (uint32_t)(uintptr_t)p;                      /* the zero terminator item follows */
}

static uint32_t W sh32_SHGetSpecialFolderLocation(uint64_t hwnd, uint64_t csidl, uint64_t out)
{
    uint32_t *o = (uint32_t *)(uintptr_t)(uint32_t)out;
    if (!o) return 0x80070057u;
    *o = 0;
    char path[300];
    WCHAR w[300];
    if (shell32_SHGetFolderPathA(NULL, (int)(uint32_t)csidl & 0xff, NULL, 0, path)) return 0x80070057u;
    size_t i = 0;
    for (; path[i] && i < 299; i++) w[i] = (WCHAR)(unsigned char)path[i];
    w[i] = 0;
    *o = make_pidl(w);
    return *o ? 0 : 0x8007000eu;                         /* E_OUTOFMEMORY */
}

static uint32_t W sh32_SHGetPathFromIDListW(uint64_t pidl, uint64_t buf)
{
    const uint8_t *p = (const uint8_t *)(uintptr_t)(uint32_t)pidl;
    WCHAR *b = (WCHAR *)(uintptr_t)(uint32_t)buf;
    if (!p || !b) return 0;
    uint16_t cb;
    memcpy(&cb, p, 2);
    if (cb < 2 + sizeof pidl_tag + 2 || memcmp(p + 2, pidl_tag, sizeof pidl_tag)) {
        b[0] = 0;
        return 0;
    }
    size_t n = (cb - 2 - sizeof pidl_tag) / 2;
    if (n > 260) n = 260;
    memcpy(b, p + 2 + sizeof pidl_tag, 2 * n);
    b[n - 1] = 0;
    return 1;
}

static uint32_t W sh32_ILFree(uint64_t pidl)
{
    h32_free((void *)(uintptr_t)(uint32_t)pidl);
    return 0;
}

/* Choosing a folder or file in a box of the shell's own: there is none
 * yet, so the user is taken to have cancelled, and the program keeps
 * the folder it proposed. */
static uint32_t W sh32_SHBrowseForFolder(uint64_t bi) { return 0; }
static uint32_t W cd32_GetFileName(uint64_t ofn) { return 0; }
static uint32_t W cd32_CommDlgExtendedError(void) { return 0; }

/* Image lists: handles that take images and draw nothing yet */
static uint32_t image_list_next = 0x7500;
static uint32_t W cc32_ImageList_Create(uint64_t cx, uint64_t cy, uint64_t flags, uint64_t n, uint64_t grow)
{
    return __atomic_fetch_add(&image_list_next, 1, __ATOMIC_RELAXED);
}
static uint32_t W cc32_ImageList_Destroy(uint64_t h) { return h != 0; }
static uint32_t W cc32_ImageList_Add(uint64_t h, uint64_t bmp, uint64_t mask) { return 0; }

/* A window's shape: windows here are rectangles; the region is the system's now, so it is deleted */
WINAPI BOOL gdi32_DeleteObject(HANDLE h);
static uint32_t W u32_SetWindowRgn(uint64_t hwnd, uint64_t rgn, uint64_t redraw)
{
    if ((uint32_t)rgn) gdi32_DeleteObject(h32(rgn));
    return 1;
}

/* FlsAlloc's callback would be a 32-bit function called by winrun's
 * thread exit: the slot is made without it (fiber data is freed with
 * the process). */
WINAPI DWORD k32_FlsAlloc(void *cb);
static uint32_t W k32_FlsAlloc32(uint64_t cb) { return k32_FlsAlloc(NULL); }

/* The environment block, copied below 4 GiB: "NAME=value" strings, each
 * ended by a zero, and a zero after the last.  The A form is UTF-8
 * (winrun's ANSI code page). */
WINAPI WCHAR *k32_GetEnvironmentStringsW(void);
WINAPI BOOL k32_FreeEnvironmentStringsW(void *p);
WINAPI int k32_LCMapStringW(DWORD lcid, DWORD flags, const WCHAR *s, int n, WCHAR *out, int cap);
WINAPI BOOL k32_GetStringTypeW(DWORD type, const WCHAR *s, int n, WORD *out);

static uint32_t W k32_GetEnvironmentStrings32W(void)
{
    WCHAR *e = k32_GetEnvironmentStringsW();
    if (!e) return 0;
    size_t n = 0;
    while (e[n] || e[n + 1]) n++;
    n += 2;
    WCHAR *d = h32_alloc(2 * n, 0);
    if (d) memcpy(d, e, 2 * n);
    k32_FreeEnvironmentStringsW(e);
    return (uint32_t)(uintptr_t)d;
}

static uint32_t W k32_GetEnvironmentStrings32A(void)
{
    WCHAR *e = k32_GetEnvironmentStringsW();
    if (!e) return 0;
    size_t cap = 4096, len = 0;
    char *d = h32_alloc(cap, 0);
    for (const WCHAR *p = e; d && *p;) {
        size_t k = 0;
        while (p[k]) k++;
        char *u = w2u(p, (int)k);
        size_t ul = u ? strlen(u) : 0;
        if (len + ul + 2 > cap) {
            while (len + ul + 2 > cap) cap *= 2;
            char *g = h32_realloc(d, cap);
            if (!g) { h32_free(d); d = NULL; free(u); break; }
            d = g;
        }
        if (u) memcpy(d + len, u, ul);
        len += ul;
        d[len++] = 0;
        free(u);
        p += k + 1;
    }
    if (d) d[len] = 0;
    k32_FreeEnvironmentStringsW(e);
    return (uint32_t)(uintptr_t)d;
}

static uint32_t W k32_FreeEnvironmentStrings32(uint64_t p)
{
    h32_free((void *)(uintptr_t)(uint32_t)p);
    return 1;
}

/* LCMapStringA, GetStringTypeA: byte by byte through the W forms */
static uint32_t W k32_LCMapString32A(uint64_t lcid, uint64_t flags, uint64_t src, uint64_t n, uint64_t out, uint64_t cap)
{
    const unsigned char *s = (const unsigned char *)(uintptr_t)(uint32_t)src;
    int c = (int)(int32_t)n;
    if (!s) return 0;
    if (c < 0) c = (int)strlen((const char *)s) + 1;
    WCHAR *w = malloc(2 * (size_t)(c + 1)), *o = malloc(2 * (size_t)(2 * c + 2));
    if (!w || !o) { free(w); free(o); return 0; }
    for (int i = 0; i < c; i++) w[i] = s[i];
    int r = k32_LCMapStringW((DWORD)lcid, (DWORD)flags, w, c, o, 2 * c + 2);
    char *d = (char *)(uintptr_t)(uint32_t)out;
    int k = (int)(int32_t)cap;
    if (r > 0 && d && k) {
        if (r > k) { free(w); free(o); set_error(122); return 0; }
        for (int i = 0; i < r; i++) d[i] = (char)(o[i] < 0x100 ? o[i] : '?');
    }
    free(w);
    free(o);
    return (uint32_t)r;
}

static uint32_t W k32_GetStringType32A(uint64_t lcid, uint64_t type, uint64_t src, uint64_t n, uint64_t out)
{
    const unsigned char *s = (const unsigned char *)(uintptr_t)(uint32_t)src;
    int c = (int)(int32_t)n;
    if (!s || !(uint32_t)out) return 0;
    if (c < 0) c = (int)strlen((const char *)s) + 1;
    WCHAR *w = malloc(2 * (size_t)(c + 1));
    if (!w) return 0;
    for (int i = 0; i < c; i++) w[i] = s[i];
    BOOL r = k32_GetStringTypeW((DWORD)type, w, c, (WORD *)(uintptr_t)(uint32_t)out);
    free(w);
    return (uint32_t)r;
}

/* ---- security descriptors and access lists for 32-bit programs ----
 *
 * Ditto keeps no access lists on files: every file is the user's.  So
 * the security of a file reads as empty (no owner, no access list, which
 * Windows takes as access for everyone) and setting it changes nothing
 * and succeeds.  SIDs as text are real, made below 4 GiB with LocalAlloc's
 * allocator so LocalFree frees them. */

static const struct { const char *abbr; const char *sid; } sid_abbr[] = {
    { "WD", "S-1-1-0" }, { "CO", "S-1-3-0" }, { "SY", "S-1-5-18" }, { "LS", "S-1-5-19" }, { "NS", "S-1-5-20" },
    { "BA", "S-1-5-32-544" }, { "BU", "S-1-5-32-545" }, { "BG", "S-1-5-32-546" }, { "PU", "S-1-5-32-547" },
    { "AU", "S-1-5-11" }, { "IU", "S-1-5-4" }, { "AC", "S-1-15-2-1" },
};

static uint8_t *sid_parse(const WCHAR *w)
{
    char s[200];
    size_t i = 0;
    for (; w[i] && i < sizeof s - 1; i++) s[i] = w[i] < 0x80 ? (char)w[i] : '?';
    s[i] = 0;
    for (size_t k = 0; k < sizeof sid_abbr / sizeof *sid_abbr; k++)
        if (!strcmp(s, sid_abbr[k].abbr)) snprintf(s, sizeof s, "%s", sid_abbr[k].sid);
    if ((s[0] != 'S' && s[0] != 's') || s[1] != '-') return NULL;
    char *p = s + 2, *e;
    unsigned long rev = strtoul(p, &e, 10);
    if (e == p || *e != '-' || rev != 1) return NULL;
    p = e + 1;
    unsigned long long auth = strtoull(p, &e, 10);
    if (e == p || auth >> 48) return NULL;
    uint32_t sub[15];
    int n = 0;
    while (*e == '-' && n < 15) {
        p = e + 1;
        unsigned long long v = strtoull(p, &e, 10);
        if (e == p || v > 0xffffffffull) return NULL;
        sub[n++] = (uint32_t)v;
    }
    if (*e || !n) return NULL;
    uint8_t *sid = h32_alloc(8 + 4 * (size_t)n, 1);
    if (!sid) return NULL;
    sid[0] = 1;
    sid[1] = (uint8_t)n;
    for (int k = 0; k < 6; k++) sid[2 + k] = (uint8_t)(auth >> (8 * (5 - k)));
    memcpy(sid + 8, sub, 4 * (size_t)n);
    return sid;
}

static uint32_t W a32_ConvertStringSidToSidW(uint64_t str, uint64_t out)
{
    uint32_t *o = (uint32_t *)(uintptr_t)(uint32_t)out;
    const WCHAR *w = (const WCHAR *)(uintptr_t)(uint32_t)str;
    if (!o || !w) { set_error(87); return 0; }
    uint8_t *sid = sid_parse(w);
    if (!sid) { set_error(1337); return 0; }             /* ERROR_INVALID_SID */
    *o = (uint32_t)(uintptr_t)sid;
    return 1;
}

static uint32_t W a32_ConvertSidToStringSidW(uint64_t sidp, uint64_t out)
{
    const uint8_t *sid = (const uint8_t *)(uintptr_t)(uint32_t)sidp;
    uint32_t *o = (uint32_t *)(uintptr_t)(uint32_t)out;
    if (!sid || !o || sid[0] != 1 || sid[1] > 15) { set_error(1337); return 0; }
    char t[200];
    uint64_t auth = 0;
    for (int k = 0; k < 6; k++) auth = auth << 8 | sid[2 + k];
    int len = snprintf(t, sizeof t, "S-1-%llu", (unsigned long long)auth);
    for (int k = 0; k < sid[1]; k++) {
        uint32_t v;
        memcpy(&v, sid + 8 + 4 * k, 4);
        len += snprintf(t + len, sizeof t - (size_t)len, "-%u", v);
    }
    WCHAR *w = h32_alloc(2 * ((size_t)len + 1), 0);
    if (!w) { set_error(8); return 0; }
    for (int k = 0; k <= len; k++) w[k] = (WCHAR)(unsigned char)t[k];
    *o = (uint32_t)(uintptr_t)w;
    return 1;
}

static uint32_t W a32_GetSidSubAuthority(uint64_t sid, uint64_t n)
{
    return (uint32_t)sid + 8 + 4 * (uint32_t)n;
}

static uint32_t W a32_GetSidSubAuthorityCount(uint64_t sid) { return (uint32_t)sid + 1; }

static uint32_t W a32_LookupAccount(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g)
{
    set_error(1332);                                    /* ERROR_NONE_MAPPED */
    return 0;
}

/* GetNamedSecurityInfo: every output empty, so there is nothing to free */
static uint32_t W a32_GetNamedSecurityInfoW(uint64_t name, uint64_t type, uint64_t info, uint64_t owner,
                                            uint64_t group, uint64_t dacl, uint64_t sacl, uint64_t sd)
{
    const uint64_t outs[5] = { owner, group, dacl, sacl, sd };
    for (int k = 0; k < 5; k++)
        if ((uint32_t)outs[k]) *(uint32_t *)(uintptr_t)(uint32_t)outs[k] = 0;
    return 0;                                           /* ERROR_SUCCESS */
}

static uint32_t W a32_SetNamedSecurityInfoW(uint64_t name, uint64_t type, uint64_t info, uint64_t owner,
                                            uint64_t group, uint64_t dacl, uint64_t sacl)
{
    return 0;
}

static uint32_t W a32_SetEntriesInAclW(uint64_t n, uint64_t entries, uint64_t old, uint64_t out)
{
    if ((uint32_t)out) *(uint32_t *)(uintptr_t)(uint32_t)out = 0;
    return 0;
}

static uint32_t W a32_BuildExplicitAccessWithNameW(uint64_t ea, uint64_t name, uint64_t perms, uint64_t mode,
                                                   uint64_t inherit)
{
    return 0;
}

/* ---- SHFileOperationW for 32-bit programs ----
 * SHFILEOPSTRUCTW, packed in 32 bits: hwnd 0, wFunc 4, pFrom 8, pTo 12,
 * fFlags 16 (2 bytes), fAnyOperationsAborted 18, hNameMappings 22,
 * lpszProgressTitle 26.  pFrom and pTo are lists of paths, each ended by
 * a zero and the list by another.  Names with * or ? in their last part
 * stand for every file that matches. */
WINAPI BOOL k32_CopyFileW(const WCHAR *from, const WCHAR *to, BOOL fail);
WINAPI BOOL k32_MoveFileExW(const WCHAR *from, const WCHAR *to, DWORD flags);
WINAPI BOOL k32_DeleteFileW(const WCHAR *p);
WINAPI BOOL k32_RemoveDirectoryW(const WCHAR *p);
WINAPI BOOL k32_CreateDirectoryW(const WCHAR *p, void *sa);
WINAPI DWORD k32_GetFileAttributesW(const WCHAR *p);
WINAPI HANDLE k32_FindFirstFileW(const WCHAR *p, void *fd);
WINAPI BOOL k32_FindNextFileW(HANDLE h, void *fd);
WINAPI BOOL k32_FindClose(HANDLE h);

#define FO_MOVE 1
#define FO_COPY 2
#define FO_DELETE 3
#define FO_RENAME 4

static size_t fo_wlen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

static WCHAR *wjoin(const WCHAR *dir, size_t dn, const WCHAR *name)
{
    size_t nn = fo_wlen(name);
    WCHAR *r = malloc(2 * (dn + nn + 2));
    if (!r) return NULL;
    memcpy(r, dir, 2 * dn);
    size_t k = dn;
    if (k && r[k - 1] != '\\' && r[k - 1] != '/') r[k++] = '\\';
    memcpy(r + k, name, 2 * (nn + 1));
    return r;
}

static int fileop_one(int func, const WCHAR *from, const WCHAR *to);

/* a directory's contents, copied or deleted, then the directory itself */
static int fileop_tree(int func, const WCHAR *from, const WCHAR *to)
{
    if (func == FO_COPY && !k32_CreateDirectoryW(to, NULL) && k32_GetFileAttributesW(to) == 0xffffffffu) return 0;
    WCHAR *pat = wjoin(from, fo_wlen(from), (const WCHAR[]){ '*', 0 });
    if (!pat) return 0;
    uint8_t fd[592];                                    /* WIN32_FIND_DATAW */
    HANDLE h = k32_FindFirstFileW(pat, fd);
    free(pat);
    int ok = 1;
    if (h != (HANDLE)(intptr_t)-1) {
        do {
            const WCHAR *n = (const WCHAR *)(fd + 44);
            if (n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2]))) continue;
            WCHAR *f = wjoin(from, fo_wlen(from), n), *t = to ? wjoin(to, fo_wlen(to), n) : NULL;
            if (!f || (to && !t) || !fileop_one(func, f, t)) ok = 0;
            free(f);
            free(t);
        } while (k32_FindNextFileW(h, fd));
        k32_FindClose(h);
    }
    if (func == FO_DELETE && ok) ok = k32_RemoveDirectoryW(from);
    return ok;
}

static int fileop_one(int func, const WCHAR *from, const WCHAR *to)
{
    DWORD a = k32_GetFileAttributesW(from);
    if (a == 0xffffffffu) return 0;
    int dir = (a & 0x10) != 0;                          /* FILE_ATTRIBUTE_DIRECTORY */
    switch (func) {
    case FO_DELETE: return dir ? fileop_tree(FO_DELETE, from, NULL) : k32_DeleteFileW(from);
    case FO_COPY: return dir ? fileop_tree(FO_COPY, from, to) : k32_CopyFileW(from, to, FALSE);
    case FO_MOVE: case FO_RENAME:
        if (k32_MoveFileExW(from, to, 3)) return 1;     /* REPLACE_EXISTING | COPY_ALLOWED */
        return dir && fileop_tree(FO_COPY, from, to) && fileop_tree(FO_DELETE, from, NULL);
    }
    return 0;
}

/* from may end in a pattern; to is the folder the files go in (or, for
 * one source, the new name, unless that is an existing folder) */
static int fileop_entry(int func, const WCHAR *from, const WCHAR *to, int many)
{
    size_t n = fo_wlen(from), slash = 0;
    for (size_t k = 0; k < n; k++)
        if (from[k] == '\\' || from[k] == '/') slash = k + 1;
    int wild = 0;
    for (size_t k = slash; k < n; k++)
        if (from[k] == '*' || from[k] == '?') wild = 1;
    if (!wild) {
        if (func == FO_DELETE) return fileop_one(func, from, NULL);
        DWORD ta = k32_GetFileAttributesW(to);
        if (many || (ta != 0xffffffffu && (ta & 0x10) && func != FO_RENAME)) {
            WCHAR *t = wjoin(to, fo_wlen(to), from + slash);
            int ok = t && fileop_one(func, from, t);
            free(t);
            return ok;
        }
        return fileop_one(func, from, to);
    }
    if (func != FO_DELETE && !k32_CreateDirectoryW(to, NULL) && k32_GetFileAttributesW(to) == 0xffffffffu) return 0;
    uint8_t fd[592];
    HANDLE h = k32_FindFirstFileW(from, fd);
    if (h == (HANDLE)(intptr_t)-1) return 1;            /* nothing matches: nothing to do */
    int ok = 1;
    do {
        const WCHAR *nm = (const WCHAR *)(fd + 44);
        if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2]))) continue;
        WCHAR *f = wjoin(from, slash, nm), *t = func == FO_DELETE ? NULL : wjoin(to, fo_wlen(to), nm);
        if (!f || (func != FO_DELETE && !t) || !fileop_one(func, f, t)) ok = 0;
        free(f);
        free(t);
    } while (k32_FindNextFileW(h, fd));
    k32_FindClose(h);
    return ok;
}

static uint32_t W sh32_SHFileOperationW(uint64_t op)
{
    uint8_t *s = (uint8_t *)(uintptr_t)(uint32_t)op;
    if (!s) return 0x57;                                /* ERROR_INVALID_PARAMETER */
    uint32_t func, from32, to32;
    memcpy(&func, s + 4, 4);
    memcpy(&from32, s + 8, 4);
    memcpy(&to32, s + 12, 4);
    const WCHAR *from = (const WCHAR *)(uintptr_t)from32, *to = (const WCHAR *)(uintptr_t)to32;
    if (!from || func < FO_MOVE || func > FO_RENAME || (func != FO_DELETE && !to)) return 0x57;
    int count = 0;
    for (const WCHAR *f = from; *f; f += fo_wlen(f) + 1) count++;
    int ok = 1;
    const WCHAR *t = to;
    for (const WCHAR *f = from; *f; f += fo_wlen(f) + 1) {
        if (!fileop_entry((int)func, f, t, count > 1)) ok = 0;
        if (t && t[fo_wlen(t) + 1] && count > 1 && (s[16] & 1)) t += fo_wlen(t) + 1;   /* FOF_MULTIDESTFILES */
    }
    uint32_t aborted = 0;
    memcpy(s + 18, &aborted, 4);
    return ok ? 0 : 0x7c;                               /* DE_INVALIDFILES-like: some item failed */
}

/* VerQueryValue: the pointer it gives is into the caller's block (below
 * 4 GiB), written back in 4 bytes */
WINAPI BOOL version_VerQueryValueW(const void *block, const WCHAR *sub, void **out, UINT *len);
WINAPI BOOL version_VerQueryValueA(const void *block, const char *sub, void **out, UINT *len);

static uint32_t W ver32_VerQueryValueW(uint64_t b, uint64_t s, uint64_t out, uint64_t len)
{
    void *p = NULL;
    BOOL r = version_VerQueryValueW((const void *)(uintptr_t)(uint32_t)b, (const WCHAR *)(uintptr_t)(uint32_t)s, &p,
                                    (UINT *)(uintptr_t)(uint32_t)len);
    if ((uint32_t)out) *(uint32_t *)(uintptr_t)(uint32_t)out = (uint32_t)(uintptr_t)p;
    return (uint32_t)r;
}

static uint32_t W ver32_VerQueryValueA(uint64_t b, uint64_t s, uint64_t out, uint64_t len)
{
    void *p = NULL;
    BOOL r = version_VerQueryValueA((const void *)(uintptr_t)(uint32_t)b, (const char *)(uintptr_t)(uint32_t)s, &p,
                                    (UINT *)(uintptr_t)(uint32_t)len);
    if ((uint32_t)out) *(uint32_t *)(uintptr_t)(uint32_t)out = (uint32_t)(uintptr_t)p;
    return (uint32_t)r;
}

/* A file's property store (COM): not there yet; the caller goes without
 * (ApplicationID sets taskbar ids on shortcuts with it) */
static uint32_t W sh32_NoPropertyStore(uint64_t a, uint64_t b, uint64_t c, uint64_t out)
{
    if ((uint32_t)out) *(uint32_t *)(uintptr_t)(uint32_t)out = 0;
    return 0x80004001u;                                 /* E_NOTIMPL */
}

/* IsOS for a 32-bit program: as the 64-bit answer, and OS_WOW6432 (30)
 * is true, a 32-bit program on 64-bit Windows */
WINAPI BOOL shlwapi_IsOS(DWORD id);
static uint32_t W sw32_IsOS(uint64_t id) { return (uint32_t)id == 30 ? 1 : (uint32_t)shlwapi_IsOS((DWORD)id); }
