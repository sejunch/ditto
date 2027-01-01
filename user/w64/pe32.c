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
 * stops the program with a message when it is called (its stdcall
 * arguments can't be popped without it), one winrun lacks but whose
 * signature is known fails (0, ERROR_CALL_NOT_IMPLEMENTED).  Functions
 * whose arguments are structures with pointer-sized fields need their own
 * conversions, added as programs need them.
 *
 *   winrun setup.exe              run it
 *   winrun --info32 setup.exe     the whole report, a line per DLL
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#ifdef __GLIBC__
#include <dlfcn.h>
#endif
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <ucontext.h>
#include "pe.h"
#include "w64.h"
#include "gui.h"
#include "shlink.h"
#include "pe32.h"
#include "rsrc.h"
#include "crash.h"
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
                    if (sig_of(name) || done_here(name)) r.ready++;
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
 * -1 in both widths), m a module (the program's own is winrun's main one),
 * s a SECURITY_ATTRIBUTES (widened), o a pointer to a handle or another
 * pointer-sized value the function writes (widened in, narrowed back), O
 * an OVERLAPPED (widened in; Internal and InternalHigh narrowed back), q a
 * 64-bit value by value (two stack slots: LARGE_INTEGER, ULONGLONG), and V
 * alone for varargs (the arguments' address).  R and a number (vulkan32.c's
 * Vulkan commands): the function gets the arguments' address and converts
 * them itself; the number is how many 4-byte slots stdcall pops.  The result goes back in
 * eax, its high half in edx (for the functions that return 64 bits).
 *
 * The C runtime's (crt32.c) add: d a double (two slots) and f a float, both
 * passed in an xmm register as ms_abi wants; S a FILE (the 32-bit stand-in,
 * winrun's own FILE passed); P a pointer to a pointer the function reads and
 * may move (char **: zero-extended in, narrowed back).  And a result other
 * than eax, written first as '>' and a letter: d or f, a floating-point
 * value, which 32-bit code gets in the x87's st(0); z or w, a string (char,
 * WCHAR) the function keeps in its own memory above 4 GiB, which the program
 * gets as a copy below it, one per thread and function, overwritten by the
 * next call (as strerror's buffer is); Z or W, a string the function
 * allocated, moved to the 32-bit heap (the program frees it); S, a FILE; T,
 * a struct tm (36 bytes) kept per thread like z. */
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
static uint64_t W nt_alldiv(uint64_t a, uint64_t b);
static uint64_t W nt_aulldiv(uint64_t a, uint64_t b);
static uint64_t W nt_allrem(uint64_t a, uint64_t b);
static uint64_t W nt_aullrem(uint64_t a, uint64_t b);
static uint64_t W nt_allmul(uint64_t a, uint64_t b);
static uint32_t W crt_p_fmode(void);
static uint32_t W crt_p_commode(void);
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
static uint32_t W sh32_SHParseDisplayName(uint64_t name, uint64_t bc, uint64_t out, uint64_t want, uint64_t attrs);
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
static uint32_t W u32_SendMessageW(uint64_t h, uint64_t msg, uint64_t wp, uint64_t lp);
static uint32_t W u32_SendMessageA(uint64_t h, uint64_t msg, uint64_t wp, uint64_t lp);
static uint32_t W u32_SendDlgItemMessageW(uint64_t d, uint64_t id, uint64_t msg, uint64_t wp, uint64_t lp);
static uint32_t W u32_SendDlgItemMessageA(uint64_t d, uint64_t id, uint64_t msg, uint64_t wp, uint64_t lp);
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
static uint32_t W k32_EnumResourceTypesW32(uint64_t m, uint64_t fn, uint64_t lp);
static uint32_t W k32_EnumResourceTypesA32(uint64_t m, uint64_t fn, uint64_t lp);
static uint32_t W k32_EnumResourceTypesExW32(uint64_t m, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang);
static uint32_t W k32_EnumResourceTypesExA32(uint64_t m, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang);
static uint32_t W k32_EnumResourceNamesW32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp);
static uint32_t W k32_EnumResourceNamesA32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp);
static uint32_t W k32_EnumResourceNamesExW32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang);
static uint32_t W k32_EnumResourceNamesExA32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang);
static uint32_t W k32_EnumResourceLanguagesW32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp);
static uint32_t W k32_EnumResourceLanguagesA32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp);
static uint32_t W k32_EnumResourceLanguagesExW32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp, uint64_t fl,
                                                 uint64_t lang);
static uint32_t W k32_EnumResourceLanguagesExA32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp, uint64_t fl,
                                                 uint64_t lang);
static int dll32_image(uint32_t base, const uint8_t **img, uint32_t *size);
static uint32_t dll32_base_at(uint32_t a);
static uint32_t W u32_LoadStringW(uint64_t m, uint64_t id, uint64_t buf, uint64_t cap);
static uint32_t W u32_LoadStringA(uint64_t m, uint64_t id, uint64_t buf, uint64_t cap);
static void command_line(void);

/* the second sweep's own (see sigs) */
static uint32_t W k32_AcquireSRWLockExclusive32(uint64_t l);
static uint32_t W k32_AcquireSRWLockShared32(uint64_t l);
static uint32_t W k32_EnumProcessModules32(uint64_t h, uint64_t mods_out, uint64_t cb, uint64_t needed);
static uint32_t W k32_FormatMessage32A(uint64_t flags, uint64_t src, uint64_t id, uint64_t lang, uint64_t buf, uint64_t size, uint64_t args);
static uint32_t W k32_GetCurrentThreadStackLimits32(uint64_t low_out, uint64_t high_out);
static uint32_t W k32_GetLogicalProcessorInformation32(uint64_t buf, uint64_t len);
static uint32_t W k32_GetModuleBaseNameW32(uint64_t h, uint64_t m, uint64_t buf, uint64_t cap);
static uint32_t W k32_GetModuleFileNameExW32(uint64_t h, uint64_t m, uint64_t buf, uint64_t cap);
static uint32_t W k32_GetModuleHandleExA32(uint64_t flags, uint64_t name, uint64_t out);
static uint32_t W k32_GetModuleHandleExW32(uint64_t flags, uint64_t name, uint64_t out);
static uint32_t W k32_GetProcessHeaps32(uint64_t n, uint64_t out);
static uint32_t W k32_GetProcessMemoryInfo32(uint64_t h, uint64_t pmc, uint64_t cb);
static uint32_t W k32_GetSystemWow64DirectoryA32(uint64_t buf, uint64_t cap);
static uint32_t W k32_GetSystemWow64DirectoryW32(uint64_t buf, uint64_t cap);
static uint32_t W k32_HeapCompact32(uint64_t h, uint64_t flags);
static uint32_t W k32_HeapQueryInformation32(uint64_t h, uint64_t cls, uint64_t buf, uint64_t len, uint64_t ret);
static uint32_t W k32_InitOnceBeginInitialize32(uint64_t once, uint64_t flags, uint64_t pending, uint64_t ctx);
static uint32_t W k32_InitOnceComplete32(uint64_t once, uint64_t flags, uint64_t ctx);
static uint32_t W k32_InitOnceExecuteOnce32(uint64_t once, uint64_t fn, uint64_t param, uint64_t ctx);
static uint32_t W k32_InitOnceInitialize32(uint64_t once);
static uint32_t W k32_InitializeConditionVariable32(uint64_t cv);
static uint32_t W k32_InitializeSRWLock32(uint64_t l);
static uint32_t W k32_Module32First32(uint64_t h, uint64_t e);
static uint32_t W k32_Module32FirstW32(uint64_t h, uint64_t e);
static uint32_t W k32_Module32Next32(uint64_t h, uint64_t e);
static uint32_t W k32_Module32NextW32(uint64_t h, uint64_t e);
static uint32_t W k32_Process32First32(uint64_t h, uint64_t e);
static uint32_t W k32_Process32FirstW32(uint64_t h, uint64_t e);
static uint32_t W k32_Process32Next32(uint64_t h, uint64_t e);
static uint32_t W k32_Process32NextW32(uint64_t h, uint64_t e);
static uint32_t W k32_QueryFullProcessImageNameA32(uint64_t h, uint64_t flags, uint64_t buf, uint64_t size);
static uint32_t W k32_QueryFullProcessImageNameW32(uint64_t h, uint64_t flags, uint64_t buf, uint64_t size);
static uint32_t W k32_ReleaseSRWLockExclusive32(uint64_t l);
static uint32_t W k32_ReleaseSRWLockShared32(uint64_t l);
static uint32_t W k32_SetConsoleCtrlHandler32(uint64_t fn, uint64_t add);
static uint32_t W k32_SetFileInformationByHandle32(uint64_t h, uint64_t cls, uint64_t buf, uint64_t size);
static uint32_t W k32_SetInformationJobObject32(uint64_t h, uint64_t cls, uint64_t buf, uint64_t len);
static uint32_t W k32_SetUnhandledExceptionFilter32(uint64_t f);
static uint32_t W k32_SetWaitableTimer32(uint64_t h, uint64_t due, uint64_t period, uint64_t fn, uint64_t arg, uint64_t resume);
static uint32_t W k32_SleepConditionVariableCS32(uint64_t cv, uint64_t cs, uint64_t ms);
static uint32_t W k32_SleepConditionVariableSRW32(uint64_t cv, uint64_t l, uint64_t ms, uint64_t flags);
static uint32_t W k32_TryAcquireSRWLockExclusive32(uint64_t l);
static uint32_t W k32_TryAcquireSRWLockShared32(uint64_t l);
static uint32_t W k32_UnhandledExceptionFilter32(uint64_t ep);
static uint32_t W k32_AddVectoredExceptionHandler32(uint64_t first, uint64_t fn);
static uint32_t W k32_RemoveVectoredExceptionHandler32(uint64_t h);
static uint32_t W k32_RaiseException32(uint64_t code, uint64_t flags, uint64_t n, uint64_t args);
static uint32_t W nt_RtlUnwind32(uint64_t target, uint64_t ip, uint64_t rec, uint64_t retval);
static uint32_t W crt_except_handler3(uint64_t rec, uint64_t frame, uint64_t ctx, uint64_t dc);
static uint32_t W crt_except_handler4_common(uint64_t cookie, uint64_t check, uint64_t rec, uint64_t frame,
                                             uint64_t ctx, uint64_t dc);
static uint32_t W crt_global_unwind2(uint64_t frame);
static uint32_t W crt_local_unwind2(uint64_t frame, uint64_t level);
static uint32_t W crt_local_unwind4(uint64_t cookie, uint64_t frame, uint64_t level);
static uint32_t W crt_XcptFilter(uint64_t code, uint64_t ep);
static uint32_t W crt_CxxThrowException32(uint64_t obj, uint64_t ti);
static uint32_t W crt_setjmp32(uint64_t args);
static uint32_t W crt_setjmp3_32(uint64_t args);
static uint32_t W crt_longjmp32(uint64_t jb, uint64_t val);
static uint32_t W k32_GetThreadContext32(uint64_t h, uint64_t ctx);
static uint32_t W k32_SetThreadContext32(uint64_t h, uint64_t ctx);
static uint32_t W u32_common_vfprintf(uint64_t opts, uint64_t f, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_common_vfwprintf(uint64_t opts, uint64_t f, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_common_vsprintf(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_common_vsprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_common_vsnprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t count, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_common_vswprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_common_vswprintf(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va);
static uint32_t W u32_printf(uint64_t args);
static uint32_t W u32_wprintf(uint64_t args);
static uint32_t W u32_fprintf(uint64_t args);
static uint32_t W u32_fwprintf(uint64_t args);
static uint32_t W u32_sprintf(uint64_t args);
static uint32_t W u32_snprintf_ms(uint64_t args);
static uint32_t W u32_snprintf(uint64_t args);
static uint32_t W u32_swprintf(uint64_t args);
static uint32_t W u32_vfprintf(uint64_t f, uint64_t fmt, uint64_t va);
static uint32_t W u32_vprintf(uint64_t fmt, uint64_t va);
static uint32_t W u32_vsprintf(uint64_t buf, uint64_t fmt, uint64_t va);
static uint32_t W u32_vsnprintf_ms(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va);
static uint32_t W u32_vsnprintf(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va);
static uint32_t W u32_vsnwprintf(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va);
static uint32_t W u32_configure_argv(uint64_t mode);
static uint32_t W u32_p_argc(void);
static uint32_t W u32_p_argv(void);
static uint32_t W u32_p_wargv(void);
static uint32_t W u32_p_environ(void);
static uint32_t W u32_p_wenviron(void);
static uint32_t W u32_initial_env(void);
static uint32_t W u32_initial_wenv(void);
static uint32_t W u32_getenv(uint64_t name);
static uint32_t W u32_wgetenv(uint64_t name);
static uint32_t W u32_initialize_onexit_table(uint64_t t);
static uint32_t W u32_register_onexit_function(uint64_t t, uint64_t fn);
static uint32_t W u32_execute_onexit_table(uint64_t t);
static uint32_t W u32_atexit(uint64_t fn);
static uint32_t W u32_onexit(uint64_t fn);
static uint32_t W u32_cexit(void);
static uint32_t W u32_exit(uint64_t code);
static uint32_t W u32_seh_filter_exe(uint64_t code, uint64_t ep);
static uint32_t W u32_zero(void);
static uint32_t W u32_invalid_parameter_noreturn(void);
static uint32_t W u32_purecall(void);
static uint32_t W u32_std_terminate(void);
static uint32_t W u32_std_exception_copy(uint64_t src, uint64_t dst);
static uint32_t W u32_std_exception_destroy(uint64_t p);
static uint32_t W u32_current_exception(void);
static uint32_t W u32_current_exception_context(void);
static uint32_t W k32_VirtualAllocEx32(uint64_t h, uint64_t a, uint64_t n, uint64_t type, uint64_t prot);
static uint32_t W k32_VirtualFreeEx32(uint64_t h, uint64_t a, uint64_t n, uint64_t type);
static uint32_t W k32_VirtualProtectEx32(uint64_t h, uint64_t a, uint64_t n, uint64_t prot, uint64_t old);
static uint32_t W k32_VirtualQuery32(uint64_t addr, uint64_t out, uint64_t len);
static uint32_t W k32_VirtualQueryEx32(uint64_t h, uint64_t addr, uint64_t out, uint64_t len);
static uint32_t W k32_WaitForMultipleObjectsEx32(uint64_t n, uint64_t hs, uint64_t all, uint64_t ms, uint64_t alertable);
static uint32_t W k32_Wow64DisableWow64FsRedirection32(uint64_t old);
static uint32_t W ole32_StringFromCLSID32(uint64_t id, uint64_t out);
static uint32_t W sh32_CommandLineToArgvW(uint64_t line, uint64_t argc_out);
static uint32_t W sh32_NoObject3(uint64_t a, uint64_t b, uint64_t out);
static uint32_t W sh32_SHGetKnownFolderPath(uint64_t id, uint64_t flags, uint64_t token, uint64_t out);
static uint32_t W sw32_StrDupA(uint64_t s);
static uint32_t W sw32_StrDupW(uint64_t s);
static uint32_t W u32_ChildWindowFromPoint(uint64_t parent, uint64_t x, uint64_t y);
static uint32_t W u32_EnumChildWindows(uint64_t parent, uint64_t fn, uint64_t lp);
static uint32_t W u32_EnumDisplayMonitors(uint64_t dc, uint64_t clip, uint64_t fn, uint64_t lp);
static uint32_t W u32_EnumThreadWindows(uint64_t tid, uint64_t fn, uint64_t lp);
static uint32_t W u32_EnumWindows(uint64_t fn, uint64_t lp);
static uint32_t W u32_GetIconInfo(uint64_t icon, uint64_t out);
static uint32_t W u32_MonitorFromPoint(uint64_t x, uint64_t y, uint64_t flags);
static uint32_t W u32_MsgWaitForMultipleObjectsEx(uint64_t n, uint64_t hs, uint64_t ms, uint64_t mask, uint64_t flags);
static uint32_t W u32_TrackMouseEvent(uint64_t t);
static uint32_t W u32_WindowFromPoint(uint64_t x, uint64_t y);
static uint32_t W u32_wvsprintfW(uint64_t out, uint64_t fmt, uint64_t ap);
static uint32_t W u32_wvsprintfA(uint64_t out, uint64_t fmt, uint64_t ap);
static uint32_t W rpc32_UuidToStringA(uint64_t id, uint64_t out);
static uint32_t W rpc32_UuidToStringW(uint64_t id, uint64_t out);
static uint32_t W rpc32_RpcStringFree(uint64_t s);
static uint32_t W ws32_WSAStartup(uint64_t want, uint64_t d);
static uint32_t W ws32_select(uint64_t nfds, uint64_t rd, uint64_t wr, uint64_t ex, uint64_t tv);
static uint32_t W ws32_WSAFDIsSet(uint64_t s, uint64_t set);
static uint32_t W ws32_WSAPoll(uint64_t fds, uint64_t n, uint64_t timeout);
static uint32_t W ws32_inet_ntoa(uint64_t addr);
static uint32_t W ws32_gethostbyname(uint64_t name);
static uint32_t W ws32_gethostbyaddr(uint64_t addr, uint64_t len, uint64_t type);
static uint32_t W ws32_getaddrinfo(uint64_t node, uint64_t service, uint64_t hints, uint64_t res);
static uint32_t W ws32_freeaddrinfo(uint64_t ai);
static uint32_t W k32_InitializeSListHead32(uint64_t h);
static uint32_t W k32_InterlockedPushEntrySList32(uint64_t h, uint64_t e);
static uint32_t W k32_InterlockedPopEntrySList32(uint64_t h);
static uint32_t W k32_InterlockedFlushSList32(uint64_t h);
static uint32_t W k32_QueryDepthSList32(uint64_t h);
static uint32_t W sw32_SHStrDupW(uint64_t s, uint64_t out);
static uint32_t link32_create(uint64_t iid, uint64_t out);
static uint32_t W g32_CreateBitmapIndirect(uint64_t bm);
static uint32_t W g32_ExtCreatePen(uint64_t style, uint64_t width, uint64_t lb, uint64_t n, uint64_t dashes);
static uint32_t W g32_EnumFontFamiliesExW(uint64_t dc, uint64_t lf, uint64_t fn, uint64_t lp, uint64_t flags);
static uint32_t W a32_InitializeSecurityDescriptor(uint64_t sd, uint64_t rev);
static uint32_t W a32_IsValidSecurityDescriptor(uint64_t sd);
static uint32_t W a32_GetSecurityDescriptorLength(uint64_t sd);
static uint32_t W a32_MakeSelfRelativeSD(uint64_t sd, uint64_t out, uint64_t len);
static uint32_t W a32_GetSecurityDescriptorControl(uint64_t sd, uint64_t control, uint64_t rev);
static uint32_t W a32_SetSecurityDescriptorControl(uint64_t sd, uint64_t mask, uint64_t bits);
static uint32_t W a32_GetSecurityDescriptorOwner(uint64_t sd, uint64_t sid, uint64_t def);
static uint32_t W a32_GetSecurityDescriptorGroup(uint64_t sd, uint64_t sid, uint64_t def);
static uint32_t W a32_GetSecurityDescriptorDacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def);
static uint32_t W a32_GetSecurityDescriptorSacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def);
static uint32_t W a32_SetSecurityDescriptorOwner(uint64_t sd, uint64_t sid, uint64_t def);
static uint32_t W a32_SetSecurityDescriptorGroup(uint64_t sd, uint64_t sid, uint64_t def);
static uint32_t W a32_SetSecurityDescriptorDacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def);
static uint32_t W a32_SetSecurityDescriptorSacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def);

/* the thread pool, timer queues and APCs (run32_here) */
static uint32_t W k32_TrySubmitThreadpoolCallback32(uint64_t fn, uint64_t ctx, uint64_t env);
static uint32_t W k32_QueueUserWorkItem32(uint64_t fn, uint64_t ctx, uint64_t flags);
static uint32_t W k32_CreateThreadpoolWork32(uint64_t fn, uint64_t ctx, uint64_t env);
static uint32_t W k32_SubmitThreadpoolWork32(uint64_t w);
static uint32_t W k32_WaitForThreadpoolWorkCallbacks32(uint64_t w, uint64_t cancel);
static uint32_t W k32_CloseThreadpoolWork32(uint64_t w);
static uint32_t W k32_CreateThreadpoolTimer32(uint64_t fn, uint64_t ctx, uint64_t env);
static uint32_t W k32_SetThreadpoolTimer32(uint64_t t, uint64_t due, uint64_t period, uint64_t window);
static uint32_t W k32_SetThreadpoolTimerEx32(uint64_t t, uint64_t due, uint64_t period, uint64_t window);
static uint32_t W k32_IsThreadpoolTimerSet32(uint64_t t);
static uint32_t W k32_WaitForThreadpoolTimerCallbacks32(uint64_t t, uint64_t cancel);
static uint32_t W k32_CloseThreadpoolTimer32(uint64_t t);
static uint32_t W k32_CreateThreadpoolWait32(uint64_t fn, uint64_t ctx, uint64_t env);
static uint32_t W k32_SetThreadpoolWait32(uint64_t w, uint64_t h, uint64_t timeout);
static uint32_t W k32_SetThreadpoolWaitEx32(uint64_t w, uint64_t h, uint64_t timeout, uint64_t reserved);
static uint32_t W k32_WaitForThreadpoolWaitCallbacks32(uint64_t w, uint64_t cancel);
static uint32_t W k32_CloseThreadpoolWait32(uint64_t w);
static uint32_t W k32_RegisterWaitForSingleObject32(uint64_t out, uint64_t h, uint64_t fn, uint64_t ctx, uint64_t ms, uint64_t flags);
static uint32_t W k32_UnregisterWaitEx32(uint64_t w, uint64_t done);
static uint32_t W k32_UnregisterWait32(uint64_t w);
static uint32_t W k32_CreateTimerQueueTimer32(uint64_t out, uint64_t queue, uint64_t fn, uint64_t ctx, uint64_t due, uint64_t period, uint64_t flags);
static uint32_t W k32_ChangeTimerQueueTimer32(uint64_t queue, uint64_t t, uint64_t due, uint64_t period);
static uint32_t W k32_DeleteTimerQueueTimer32(uint64_t queue, uint64_t t, uint64_t done);
static uint32_t W k32_SetEventWhenCallbackReturns32(uint64_t in, uint64_t h);
static uint32_t W k32_ReleaseSemaphoreWhenCallbackReturns32(uint64_t in, uint64_t h, uint64_t n);
static uint32_t W k32_ReleaseMutexWhenCallbackReturns32(uint64_t in, uint64_t h);
static uint32_t W k32_LeaveCriticalSectionWhenCallbackReturns32(uint64_t in, uint64_t cs);
static uint32_t W k32_CallbackMayRunLong32(uint64_t in);
static uint32_t W k32_QueueUserAPC32(uint64_t fn, uint64_t thread, uint64_t arg);
static uint32_t W k32_ReadFileEx32(uint64_t h, uint64_t buf, uint64_t n, uint64_t ov, uint64_t fn);
static uint32_t W k32_WriteFileEx32(uint64_t h, uint64_t buf, uint64_t n, uint64_t ov, uint64_t fn);

/* Functions done here rather than by winrun's 64-bit ones: they deal in
 * 32-bit addresses (memory below 4 GiB, callable 32-bit stubs). */
static const struct { const char *name, *sig; void *fn; } sigs[] = {
    { "_setjmp", "V", (void *)crt_setjmp32 },
    { "_setjmp3", "V", (void *)crt_setjmp3_32 },
    { "longjmp", "pi", (void *)crt_longjmp32 },
    { "GetThreadContext", "hp", (void *)k32_GetThreadContext32 },
    { "SetThreadContext", "hp", (void *)k32_SetThreadContext32 },
    /* the UCRT and vcruntime140 for 32-bit programs (see u32_common_vfprintf);
     * first here, so they are found before the plain entries below */
    { "__stdio_common_vfprintf", "qpppp", (void *)u32_common_vfprintf },
    { "__stdio_common_vfprintf_s", "qpppp", (void *)u32_common_vfprintf },
    { "__stdio_common_vfprintf_p", "qpppp", (void *)u32_common_vfprintf },
    { "__stdio_common_vfwprintf", "qpppp", (void *)u32_common_vfwprintf },
    { "__stdio_common_vfwprintf_s", "qpppp", (void *)u32_common_vfwprintf },
    { "__stdio_common_vsprintf", "qpuppp", (void *)u32_common_vsprintf },
    { "__stdio_common_vsprintf_p", "qpuppp", (void *)u32_common_vsprintf },
    { "__stdio_common_vsprintf_s", "qpuppp", (void *)u32_common_vsprintf_s },
    { "__stdio_common_vsnprintf_s", "qpuuppp", (void *)u32_common_vsnprintf_s },
    { "__stdio_common_vswprintf", "qpuppp", (void *)u32_common_vswprintf },
    { "__stdio_common_vswprintf_s", "qpuppp", (void *)u32_common_vswprintf_s },
    { "printf", "V", (void *)u32_printf },
    { "puts", "p", NULL },
    { "wprintf", "V", (void *)u32_wprintf },
    { "fprintf", "V", (void *)u32_fprintf },
    { "fwprintf", "V", (void *)u32_fwprintf },
    { "sprintf", "V", (void *)u32_sprintf },
    { "_snprintf", "V", (void *)u32_snprintf_ms },
    { "snprintf", "V", (void *)u32_snprintf },
    { "swprintf", "V", (void *)u32_swprintf },
    { "_snwprintf", "V", (void *)u32_swprintf },
    { "vfprintf", "ppp", (void *)u32_vfprintf },
    { "vprintf", "pp", (void *)u32_vprintf },
    { "vsprintf", "ppp", (void *)u32_vsprintf },
    { "_vsnprintf", "pupp", (void *)u32_vsnprintf_ms },
    { "vsnprintf", "pupp", (void *)u32_vsnprintf },
    { "_vsnwprintf", "pupp", (void *)u32_vsnwprintf },
    { "_configure_narrow_argv", "u", (void *)u32_configure_argv },
    { "_configure_wide_argv", "u", (void *)u32_configure_argv },
    { "_initialize_narrow_environment", "", (void *)u32_zero },
    { "_initialize_wide_environment", "", (void *)u32_zero },
    { "__p___argc", "", (void *)u32_p_argc },
    { "__p___argv", "", (void *)u32_p_argv },
    { "__p___wargv", "", (void *)u32_p_wargv },
    { "__p__environ", "", (void *)u32_p_environ },
    { "__p__wenviron", "", (void *)u32_p_wenviron },
    { "_get_initial_narrow_environment", "", (void *)u32_initial_env },
    { "_get_initial_wide_environment", "", (void *)u32_initial_wenv },
    { "_set_app_type", "u", (void *)u32_zero },
    { "_set_fmode", "i", (void *)u32_zero },
    { "_configthreadlocale", "i", (void *)u32_zero },
    { "_set_new_mode", "i", (void *)u32_zero },
    { "_query_new_mode", "", (void *)u32_zero },
    { "_initialize_onexit_table", "p", (void *)u32_initialize_onexit_table },
    { "_register_onexit_function", "pp", (void *)u32_register_onexit_function },
    { "_execute_onexit_table", "p", (void *)u32_execute_onexit_table },
    { "_crt_atexit", "p", (void *)u32_atexit },
    { "atexit", "p", (void *)u32_atexit },
    { "_onexit", "p", (void *)u32_onexit },
    { "_crt_at_quick_exit", "p", (void *)u32_zero },
    { "_register_thread_local_exe_atexit_callback", "p", (void *)u32_zero },
    { "_cexit", "", (void *)u32_cexit },
    { "_c_exit", "", (void *)u32_zero },
    { "exit", "i", (void *)u32_exit },
    { "_seh_filter_exe", "up", (void *)u32_seh_filter_exe },
    { "_seh_filter_dll", "up", (void *)u32_seh_filter_exe },
    { "_invalid_parameter_noinfo", "", (void *)u32_zero },
    { "_invalid_parameter_noinfo_noreturn", "", (void *)u32_invalid_parameter_noreturn },
    { "_purecall", "", (void *)u32_purecall },
    { "__std_terminate", "", (void *)u32_std_terminate },
    { "terminate", "", (void *)u32_std_terminate },
    { "?terminate@@YAXXZ", "", (void *)u32_std_terminate },
    { "__std_type_info_destroy_list", "p", (void *)u32_zero },
    { "__std_exception_copy", "pp", (void *)u32_std_exception_copy },
    { "__std_exception_destroy", "p", (void *)u32_std_exception_destroy },
    { "__current_exception", "", (void *)u32_current_exception },
    { "__current_exception_context", "", (void *)u32_current_exception_context },
    { "getenv", "p", (void *)u32_getenv },
    { "_wgetenv", "p", (void *)u32_wgetenv },
    { "remove", "p", NULL },
    { "_unlink", "p", NULL },
    { "rename", "pp", NULL },
    { "strtol", "poi", NULL },
    { "strtoul", "poi", NULL },
    { "wcstol", "poi", NULL },
    { "wcstoul", "poi", NULL },
    { "_strtoi64", "poi", NULL },
    { "_strtoui64", "poi", NULL },
    { "strncat", "ppu", NULL },
    { "_strdup", "p", (void *)crt_strdup },
    { "isalpha", "i", NULL }, { "isdigit", "i", NULL }, { "isspace", "i", NULL }, { "isalnum", "i", NULL },
    { "isupper", "i", NULL }, { "islower", "i", NULL }, { "isxdigit", "i", NULL }, { "iswspace", "u", NULL },
    { "iswalpha", "u", NULL }, { "iswdigit", "u", NULL },
    { "_wcsdup", "p", (void *)crt_wcsdup },
    { "_strnicmp", "ppu", NULL }, { "_wcsnicmp", "ppu", NULL }, { "wcsncat", "ppu", NULL },
    { "abs", "i", NULL }, { "labs", "i", NULL },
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
    { "CryptReleaseContext", "uu", NULL },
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
    { "SHParseDisplayName", "ppupp", (void *)sh32_SHParseDisplayName },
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
    { "VerifyVersionInfoW", "puq", NULL },
    { "VerSetConditionMask", "quu", NULL },
    { "ShellExecuteExW", "p", (void *)sh_ShellExecuteExW },
    { "MessageBoxIndirectW", "p", (void *)u32_MessageBoxIndirectW },
    { "LoadImageW", "mpuiiu", NULL },
    { "LoadImageA", "mpuiiu", NULL },
    { "LoadBitmapW", "mp", NULL },
    { "LoadBitmapA", "mp", NULL },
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
    { "SearchPathW", "pppupo", NULL },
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
    { "SendDlgItemMessageW", "hiuuu", (void *)u32_SendDlgItemMessageW },
    { "SendDlgItemMessageA", "hiuuu", (void *)u32_SendDlgItemMessageA },
    { "CheckDlgButton", "hiu", NULL },
    { "IsDlgButtonChecked", "hi", NULL },
    { "SendMessageW", "huuu", (void *)u32_SendMessageW },
    { "SendMessageA", "huuu", (void *)u32_SendMessageA },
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
    { "FreeResource", "p", NULL },
    { "EnumResourceTypesW", "upp", (void *)k32_EnumResourceTypesW32 },
    { "EnumResourceTypesA", "upp", (void *)k32_EnumResourceTypesA32 },
    { "EnumResourceTypesExW", "uppuu", (void *)k32_EnumResourceTypesExW32 },
    { "EnumResourceTypesExA", "uppuu", (void *)k32_EnumResourceTypesExA32 },
    { "EnumResourceNamesW", "uppp", (void *)k32_EnumResourceNamesW32 },
    { "EnumResourceNamesA", "uppp", (void *)k32_EnumResourceNamesA32 },
    { "EnumResourceNamesExW", "upppuu", (void *)k32_EnumResourceNamesExW32 },
    { "EnumResourceNamesExA", "upppuu", (void *)k32_EnumResourceNamesExA32 },
    { "EnumResourceLanguagesW", "upppp", (void *)k32_EnumResourceLanguagesW32 },
    { "EnumResourceLanguagesA", "upppp", (void *)k32_EnumResourceLanguagesA32 },
    { "EnumResourceLanguagesExW", "uppppuu", (void *)k32_EnumResourceLanguagesExW32 },
    { "EnumResourceLanguagesExA", "uppppuu", (void *)k32_EnumResourceLanguagesExA32 },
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
    { "__getmainargs", "ppppp", (void *)crt_getmainargs },
    { "__wgetmainargs", "ppppp", (void *)crt_wgetmainargs },
    /* 64-bit arithmetic for 32-bit code (ntdll, msvcrt): the callee pops its arguments */
    { "_alldiv", "qq", (void *)nt_alldiv }, { "_aulldiv", "qq", (void *)nt_aulldiv },
    { "_allrem", "qq", (void *)nt_allrem }, { "_aullrem", "qq", (void *)nt_aullrem },
    { "_allmul", "qq", (void *)nt_allmul },
    /* there for the exception machinery; stop the program if called */
    { "_except_handler3", "pppp", (void *)crt_except_handler3 },
    { "_except_handler4_common", "pppppp", (void *)crt_except_handler4_common },
    { "_global_unwind2", "p", (void *)crt_global_unwind2 },
    { "_local_unwind2", "pu", (void *)crt_local_unwind2 },
    { "_local_unwind4", "ppu", (void *)crt_local_unwind4 },
    { "__CxxFrameHandler", NULL, (void *)stop_here },
    { "__CxxFrameHandler3", NULL, (void *)stop_here },
    { "_CxxThrowException", "pp", (void *)crt_CxxThrowException32 },
    { "_XcptFilter", "up", (void *)crt_XcptFilter },
    { "?terminate@@YAXXZ", NULL, (void *)stop_here },
    { "_purecall", NULL, (void *)stop_here },
    { "RaiseException", "uuup", (void *)k32_RaiseException32 },
    { "RtlUnwind", "pppu", (void *)nt_RtlUnwind32 },
    { "AddVectoredExceptionHandler", "up", (void *)k32_AddVectoredExceptionHandler32 },
    { "RemoveVectoredExceptionHandler", "p", (void *)k32_RemoveVectoredExceptionHandler32 },
    /* winrun's own: arguments as they are (handles, values, pointers to
     * structures that look the same in 32 and 64 bits) */
    { "AreFileApisANSI", "", NULL },
    { "GlobalMemoryStatusEx", "p", NULL },
    { "GetTickCount64", "", NULL },
    { "GetDiskFreeSpaceExW", "pppp", NULL },
    { "GetDiskFreeSpaceExA", "pppp", NULL },
    { "GetFileSizeEx", "hp", NULL },
    { "SetFilePointerEx", "hqpu", NULL },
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
    { "ReadFile", "hpupO", NULL },
    { "SetLastError", "u", NULL },
    { "Sleep", "u", NULL },
    { "WriteConsoleA", "hpupp", NULL },
    { "WriteFile", "hpupO", NULL },
    { "lstrlenA", "p", NULL },
    /* ---- the second sweep: what installers (NSIS and its plugins) and
     * the programs they install reach for, kernel32 first ---- */
    { "CreateMutexA", "sup", NULL },
    { "CreateMutexW", "sup", NULL },
    { "CreateMutexExW", "spuu", NULL },
    { "OpenMutexA", "uup", NULL },
    { "OpenMutexW", "uup", NULL },
    { "ReleaseMutex", "h", NULL },
    { "CreateSemaphoreA", "siip", NULL },
    { "CreateSemaphoreW", "siip", NULL },
    { "CreateSemaphoreExW", "siipuu", NULL },
    { "OpenSemaphoreA", "uup", NULL },
    { "OpenSemaphoreW", "uup", NULL },
    { "ReleaseSemaphore", "hip", NULL },
    { "CreateEventExW", "spuu", NULL },
    { "OpenEventA", "uup", NULL },
    { "OpenEventW", "uup", NULL },
    { "PulseEvent", "h", NULL },
    { "CreateWaitableTimerW", "sup", NULL },
    { "CreateWaitableTimerExW", "spuu", NULL },
    { "CreateWaitableTimerExA", "spuu", NULL },
    { "SetWaitableTimer", "hpippu", (void *)k32_SetWaitableTimer32 },
    { "CancelWaitableTimer", "h", NULL },
    { "SignalObjectAndWait", "hhuu", NULL },
    { "WaitForSingleObjectEx", "huu", NULL },
    { "WaitForMultipleObjectsEx", "upuuu", (void *)k32_WaitForMultipleObjectsEx32 },
    { "SleepEx", "uu", NULL },
    { "TrySubmitThreadpoolCallback", "uuu", (void *)k32_TrySubmitThreadpoolCallback32 },
    { "QueueUserWorkItem", "uuu", (void *)k32_QueueUserWorkItem32 },
    { "CreateThreadpoolWork", "uuu", (void *)k32_CreateThreadpoolWork32 },
    { "SubmitThreadpoolWork", "u", (void *)k32_SubmitThreadpoolWork32 },
    { "WaitForThreadpoolWorkCallbacks", "uu", (void *)k32_WaitForThreadpoolWorkCallbacks32 },
    { "CloseThreadpoolWork", "u", (void *)k32_CloseThreadpoolWork32 },
    { "CreateThreadpoolTimer", "uuu", (void *)k32_CreateThreadpoolTimer32 },
    { "SetThreadpoolTimer", "uuuu", (void *)k32_SetThreadpoolTimer32 },
    { "SetThreadpoolTimerEx", "uuuu", (void *)k32_SetThreadpoolTimerEx32 },
    { "IsThreadpoolTimerSet", "u", (void *)k32_IsThreadpoolTimerSet32 },
    { "WaitForThreadpoolTimerCallbacks", "uu", (void *)k32_WaitForThreadpoolTimerCallbacks32 },
    { "CloseThreadpoolTimer", "u", (void *)k32_CloseThreadpoolTimer32 },
    { "CreateThreadpoolWait", "uuu", (void *)k32_CreateThreadpoolWait32 },
    { "SetThreadpoolWait", "uuu", (void *)k32_SetThreadpoolWait32 },
    { "SetThreadpoolWaitEx", "uuuu", (void *)k32_SetThreadpoolWaitEx32 },
    { "WaitForThreadpoolWaitCallbacks", "uu", (void *)k32_WaitForThreadpoolWaitCallbacks32 },
    { "CloseThreadpoolWait", "u", (void *)k32_CloseThreadpoolWait32 },
    { "RegisterWaitForSingleObject", "uuuuuu", (void *)k32_RegisterWaitForSingleObject32 },
    { "UnregisterWaitEx", "uu", (void *)k32_UnregisterWaitEx32 },
    { "UnregisterWait", "u", (void *)k32_UnregisterWait32 },
    { "CreateTimerQueueTimer", "uuuuuuu", (void *)k32_CreateTimerQueueTimer32 },
    { "ChangeTimerQueueTimer", "uuuu", (void *)k32_ChangeTimerQueueTimer32 },
    { "DeleteTimerQueueTimer", "uuu", (void *)k32_DeleteTimerQueueTimer32 },
    { "SetEventWhenCallbackReturns", "uu", (void *)k32_SetEventWhenCallbackReturns32 },
    { "ReleaseSemaphoreWhenCallbackReturns", "uuu", (void *)k32_ReleaseSemaphoreWhenCallbackReturns32 },
    { "ReleaseMutexWhenCallbackReturns", "uu", (void *)k32_ReleaseMutexWhenCallbackReturns32 },
    { "LeaveCriticalSectionWhenCallbackReturns", "uu", (void *)k32_LeaveCriticalSectionWhenCallbackReturns32 },
    { "CallbackMayRunLong", "u", (void *)k32_CallbackMayRunLong32 },
    { "QueueUserAPC", "uuu", (void *)k32_QueueUserAPC32 },
    { "ReadFileEx", "uuuuu", (void *)k32_ReadFileEx32 },
    { "WriteFileEx", "uuuuu", (void *)k32_WriteFileEx32 },
    { "CreateTimerQueue", "", NULL },
    { "DeleteTimerQueue", "h", NULL },
    { "DeleteTimerQueueEx", "hh", NULL },
    { "CreateThreadpool", "p", NULL },
    { "CloseThreadpool", "p", NULL },
    { "SetThreadpoolThreadMaximum", "pu", NULL },
    { "SetThreadpoolThreadMinimum", "pu", NULL },
    { "DisassociateCurrentThreadFromCallback", "p", NULL },
    { "SwitchToThread", "", NULL },
    { "InitializeSRWLock", "p", (void *)k32_InitializeSRWLock32 },
    { "AcquireSRWLockExclusive", "p", (void *)k32_AcquireSRWLockExclusive32 },
    { "AcquireSRWLockShared", "p", (void *)k32_AcquireSRWLockShared32 },
    { "TryAcquireSRWLockExclusive", "p", (void *)k32_TryAcquireSRWLockExclusive32 },
    { "TryAcquireSRWLockShared", "p", (void *)k32_TryAcquireSRWLockShared32 },
    { "ReleaseSRWLockExclusive", "p", (void *)k32_ReleaseSRWLockExclusive32 },
    { "ReleaseSRWLockShared", "p", (void *)k32_ReleaseSRWLockShared32 },
    { "InitializeConditionVariable", "p", (void *)k32_InitializeConditionVariable32 },
    { "WakeConditionVariable", "p", NULL },
    { "WakeAllConditionVariable", "p", NULL },
    { "SleepConditionVariableSRW", "ppuu", (void *)k32_SleepConditionVariableSRW32 },
    { "SleepConditionVariableCS", "ppu", (void *)k32_SleepConditionVariableCS32 },
    { "InitOnceInitialize", "p", (void *)k32_InitOnceInitialize32 },
    { "InitOnceExecuteOnce", "pppp", (void *)k32_InitOnceExecuteOnce32 },
    { "InitOnceBeginInitialize", "pupp", (void *)k32_InitOnceBeginInitialize32 },
    { "InitOnceComplete", "pup", (void *)k32_InitOnceComplete32 },
    { "CreateToolhelp32Snapshot", "uu", NULL },
    { "Process32FirstW", "hp", (void *)k32_Process32FirstW32 },
    { "Process32NextW", "hp", (void *)k32_Process32NextW32 },
    { "Process32First", "hp", (void *)k32_Process32First32 },
    { "Process32Next", "hp", (void *)k32_Process32Next32 },
    { "Thread32First", "hp", NULL },
    { "Thread32Next", "hp", NULL },
    { "Module32FirstW", "hp", (void *)k32_Module32FirstW32 },
    { "Module32NextW", "hp", (void *)k32_Module32NextW32 },
    { "Module32First", "hp", (void *)k32_Module32First32 },
    { "Module32Next", "hp", (void *)k32_Module32Next32 },
    { "Wow64DisableWow64FsRedirection", "p", (void *)k32_Wow64DisableWow64FsRedirection32 },
    { "Wow64RevertWow64FsRedirection", "p", (void *)k32_true1 },
    { "Wow64EnableWow64FsRedirection", "u", (void *)k32_true1 },
    { "GetSystemWow64DirectoryW", "pu", (void *)k32_GetSystemWow64DirectoryW32 },
    { "GetSystemWow64DirectoryA", "pu", (void *)k32_GetSystemWow64DirectoryA32 },
    { "GetModuleHandleExW", "upp", (void *)k32_GetModuleHandleExW32 },
    { "GetModuleHandleExA", "upp", (void *)k32_GetModuleHandleExA32 },
    { "VirtualQuery", "ppu", (void *)k32_VirtualQuery32 },
    { "VirtualQueryEx", "hppu", (void *)k32_VirtualQueryEx32 },
    { "VirtualAllocEx", "huuuu", (void *)k32_VirtualAllocEx32 },
    { "VirtualFreeEx", "huuu", (void *)k32_VirtualFreeEx32 },
    { "VirtualProtectEx", "huuup", (void *)k32_VirtualProtectEx32 },
    { "ReadProcessMemory", "hppuo", NULL },
    { "WriteProcessMemory", "hppuo", NULL },
    { "FlushInstructionCache", "hpu", NULL },
    { "FlushProcessWriteBuffers", "", NULL },
    { "IsBadReadPtr", "pu", NULL },
    { "IsBadWritePtr", "pu", NULL },
    { "IsBadCodePtr", "p", NULL },
    { "SetUnhandledExceptionFilter", "p", (void *)k32_SetUnhandledExceptionFilter32 },
    { "UnhandledExceptionFilter", "p", (void *)k32_UnhandledExceptionFilter32 },
    { "GetCurrentThreadStackLimits", "pp", (void *)k32_GetCurrentThreadStackLimits32 },
    { "GetLogicalProcessorInformation", "pp", (void *)k32_GetLogicalProcessorInformation32 },
    { "GetProcessMemoryInfo", "hpu", (void *)k32_GetProcessMemoryInfo32 },
    { "K32GetProcessMemoryInfo", "hpu", (void *)k32_GetProcessMemoryInfo32 },
    { "GetProcessHeaps", "up", (void *)k32_GetProcessHeaps32 },
    { "HeapValidate", "uup", (void *)k32_true1 },
    { "HeapCompact", "uu", (void *)k32_HeapCompact32 },
    { "HeapLock", "u", (void *)k32_true1 },
    { "HeapUnlock", "u", (void *)k32_true1 },
    { "HeapSetInformation", "uipu", (void *)k32_true1 },
    { "HeapQueryInformation", "uipup", (void *)k32_HeapQueryInformation32 },
    { "GetComputerNameA", "pp", NULL },
    { "GetComputerNameW", "pp", NULL },
    { "GetComputerNameExA", "ipp", NULL },
    { "GetComputerNameExW", "ipp", NULL },
    { "GetDriveTypeA", "p", NULL },
    { "GetDriveTypeW", "p", NULL },
    { "GetLogicalDrives", "", NULL },
    { "GetLogicalDriveStringsW", "up", NULL },
    { "GetVolumeInformationA", "ppuppppu", NULL },
    { "GetVolumeInformationW", "ppuppppu", NULL },
    { "GetVolumePathNameW", "ppu", NULL },
    { "GetFileAttributesExA", "pip", NULL },
    { "GetFileAttributesExW", "pip", NULL },
    { "GetFileInformationByHandleEx", "hipu", NULL },
    { "SetFileInformationByHandle", "hipu", (void *)k32_SetFileInformationByHandle32 },
    { "GetFinalPathNameByHandleA", "hpuu", NULL },
    { "GetFinalPathNameByHandleW", "hpuu", NULL },
    { "GetHandleInformation", "hp", NULL },
    { "SetHandleInformation", "huu", NULL },
    { "MoveFileA", "pp", NULL },
    { "MoveFileExA", "ppu", NULL },
    { "CopyFileExW", "pppppu", NULL },             /* the progress routine is never called */
    { "ReplaceFileW", "pppupp", NULL },
    { "ReplaceFileA", "pppupp", NULL },
    { "SearchPathA", "pppupo", NULL },
    { "CreateHardLinkW", "pps", NULL },
    { "CreateSymbolicLinkW", "ppu", NULL },
    { "CreatePipe", "oosu", NULL },
    { "CreateNamedPipeA", "puuuuuus", NULL },
    { "CreateNamedPipeW", "puuuuuus", NULL },
    { "ConnectNamedPipe", "hO", NULL },
    { "DisconnectNamedPipe", "h", NULL },
    { "PeekNamedPipe", "hpuppp", NULL },
    { "SetNamedPipeHandleState", "hppp", NULL },
    { "WaitNamedPipeW", "pu", NULL },
    { "GetOverlappedResult", "hOpu", NULL },
    { "CancelIo", "h", NULL },
    { "CancelSynchronousIo", "h", NULL },
    { "LockFile", "huuuu", NULL },
    { "UnlockFile", "huuuu", NULL },
    { "LockFileEx", "huuuuO", NULL },
    { "UnlockFileEx", "huuuO", NULL },
    { "GetPriorityClass", "h", NULL },
    { "SetPriorityClass", "hu", NULL },
    { "GetThreadPriority", "h", NULL },
    { "SetThreadPriority", "hi", NULL },
    { "SetThreadPriorityBoost", "hi", NULL },
    { "GetThreadPriorityBoost", "hp", NULL },
    { "GetProcessId", "h", NULL },
    { "GetThreadId", "h", NULL },
    { "GetProcessIdOfThread", "h", NULL },
    { "OpenThread", "uuu", NULL },
    { "SuspendThread", "h", NULL },
    { "TerminateThread", "hu", NULL },
    { "SetThreadAffinityMask", "hu", NULL },
    { "SetThreadIdealProcessor", "hu", NULL },
    { "SetThreadDescription", "hp", NULL },
    { "SetThreadExecutionState", "u", NULL },
    { "SetThreadStackGuarantee", "p", NULL },
    { "GetProcessTimes", "hpppp", NULL },
    { "GetThreadTimes", "hpppp", NULL },
    { "GetProcessHandleCount", "hp", NULL },
    { "ProcessIdToSessionId", "up", NULL },
    { "WTSGetActiveConsoleSessionId", "", NULL },
    { "QueryFullProcessImageNameA", "hupp", (void *)k32_QueryFullProcessImageNameA32 },
    { "QueryFullProcessImageNameW", "hupp", (void *)k32_QueryFullProcessImageNameW32 },
    { "K32GetModuleFileNameExW", "hmpu", (void *)k32_GetModuleFileNameExW32 },
    { "GetModuleFileNameExW", "hmpu", (void *)k32_GetModuleFileNameExW32 },
    { "K32GetModuleBaseNameW", "hmpu", (void *)k32_GetModuleBaseNameW32 },
    { "GetModuleBaseNameW", "hmpu", (void *)k32_GetModuleBaseNameW32 },
    { "K32EnumProcesses", "pup", NULL },
    { "EnumProcesses", "pup", NULL },
    { "K32EnumProcessModules", "hpup", (void *)k32_EnumProcessModules32 },
    { "EnumProcessModules", "hpup", (void *)k32_EnumProcessModules32 },
    { "GetProductInfo", "uuuup", NULL },
    { "GetSystemPowerStatus", "p", NULL },
    { "GetActiveProcessorCount", "u", NULL },
    { "GetMaximumProcessorCount", "u", NULL },
    { "GetActiveProcessorGroupCount", "", NULL },
    { "GetMaximumProcessorGroupCount", "", NULL },
    { "GetCurrentProcessorNumber", "", NULL },
    { "GetSystemTimePreciseAsFileTime", "p", NULL },
    { "GetTimeZoneInformation", "p", NULL },
    { "GetDynamicTimeZoneInformation", "p", NULL },
    { "SystemTimeToTzSpecificLocalTime", "ppp", NULL },
    { "QueryUnbiasedInterruptTime", "p", NULL },
    { "QueryInterruptTime", "p", NULL },
    { "QueryProcessCycleTime", "hp", NULL },
    { "QueryThreadCycleTime", "hp", NULL },
    { "QueryIdleProcessorCycleTime", "pp", NULL },
    { "GetUserDefaultLangID", "", NULL },
    { "GetSystemDefaultUILanguage", "", NULL },
    { "GetThreadLocale", "", NULL },
    { "GetUserDefaultLocaleName", "pi", NULL },
    { "GetSystemDefaultLocaleName", "pi", NULL },
    { "GetLocaleInfoW", "uupi", NULL },
    { "GetLocaleInfoEx", "pupi", NULL },
    { "LCIDToLocaleName", "upiu", NULL },
    { "LocaleNameToLCID", "pu", NULL },
    { "IsValidLocale", "uu", NULL },
    { "IsValidLocaleName", "p", NULL },
    { "IsValidCodePage", "u", NULL },
    { "GetUserGeoID", "i", NULL },
    { "GetGeoInfoW", "iipiu", NULL },
    { "GetDateFormatA", "uupppi", NULL },
    { "GetDateFormatW", "uupppi", NULL },
    { "GetDateFormatEx", "pupppip", NULL },
    { "GetTimeFormatA", "uupppi", NULL },
    { "GetTimeFormatW", "uupppi", NULL },
    { "GetTimeFormatEx", "pupppi", NULL },
    { "CompareStringW", "uupipi", NULL },
    { "CompareStringOrdinal", "pipiu", NULL },
    { "CompareStringEx", "pupipippi", NULL },
    { "LCMapStringEx", "pupipippi", NULL },
    { "GetStringTypeExW", "uupip", NULL },
    { "FormatMessageA", "upuupup", (void *)k32_FormatMessage32A },
    { "OutputDebugStringW", "p", NULL },
    { "IsDebuggerPresent", "", NULL },
    { "DebugBreak", "", NULL },
    { "GetErrorMode", "", NULL },
    { "GetThreadErrorMode", "", NULL },
    { "SetThreadErrorMode", "up", NULL },
    { "GetSystemWindowsDirectoryW", "pu", NULL },
    { "GetTempPath2W", "up", NULL },
    { "SetEnvironmentVariableA", "pp", NULL },
    { "SetFileApisToANSI", "", NULL },
    { "SetFileApisToOEM", "", NULL },
    { "VerifyVersionInfoA", "puq", NULL },
    { "Beep", "uu", NULL },
    { "AllocConsole", "", NULL },
    { "FreeConsole", "", NULL },
    { "AttachConsole", "u", NULL },
    { "GetConsoleWindow", "", NULL },
    { "GetConsoleCP", "", NULL },
    { "GetConsoleOutputCP", "", NULL },
    { "SetConsoleCP", "u", NULL },
    { "SetConsoleOutputCP", "u", NULL },
    { "GetConsoleMode", "hp", NULL },
    { "SetConsoleMode", "hu", NULL },
    { "SetConsoleTitleW", "p", NULL },
    { "SetConsoleTextAttribute", "hu", NULL },
    { "SetConsoleCtrlHandler", "pu", (void *)k32_SetConsoleCtrlHandler32 },
    { "GetConsoleScreenBufferInfo", "hp", NULL },
    { "SetConsoleScreenBufferSize", "hu", NULL },
    { "SetConsoleWindowInfo", "hup", NULL },
    { "GetLargestConsoleWindowSize", "h", NULL },
    { "WriteConsoleW", "hpupp", NULL },
    { "ReadConsoleA", "hpupp", NULL },
    { "ReadConsoleW", "hpupp", NULL },
    { "FlushConsoleInputBuffer", "h", NULL },
    { "GetNumberOfConsoleInputEvents", "hp", NULL },
    { "ReadConsoleInputA", "hpup", NULL },
    { "ReadConsoleInputW", "hpup", NULL },
    { "PeekConsoleInputA", "hpup", NULL },
    { "PeekConsoleInputW", "hpup", NULL },
    { "WriteConsoleInputA", "hpup", NULL },
    { "WriteConsoleInputW", "hpup", NULL },
    { "ReadConsoleOutputCharacterA", "hpuup", NULL },
    { "ReadConsoleOutputCharacterW", "hpuup", NULL },
    { "GenerateConsoleCtrlEvent", "uu", NULL },
    { "CreateJobObjectA", "sp", NULL },
    { "CreateJobObjectW", "sp", NULL },
    { "AssignProcessToJobObject", "hh", NULL },
    { "TerminateJobObject", "hu", NULL },
    { "IsProcessInJob", "hhp", NULL },
    { "SetInformationJobObject", "hipu", (void *)k32_SetInformationJobObject32 },
    { "AddDllDirectory", "p", NULL },
    { "RemoveDllDirectory", "p", NULL },
    { "DisableThreadLibraryCalls", "m", NULL },
    { "RegisterApplicationRestart", "pu", NULL },
    { "UnregisterApplicationRestart", "", NULL },
    { "SetProcessShutdownParameters", "uu", NULL },
    { "GetProcessShutdownParameters", "pp", NULL },
    { "SetProcessMitigationPolicy", "ipu", NULL },
    { "PowerCreateRequest", "p", NULL },
    { "PowerSetRequest", "hi", NULL },
    { "PowerClearRequest", "hi", NULL },
    { "WerSetFlags", "u", NULL },
    { "WerRegisterMemoryBlock", "pu", NULL },
    /* shell32 */
    { "SHGetSpecialFolderPathW", "hpiu", NULL },
    { "SHGetSpecialFolderPathA", "hpiu", NULL },
    { "SHGetFolderPathW", "hihup", NULL },
    { "SHGetFolderPathA", "hihup", NULL },
    { "SHGetKnownFolderPath", "puhp", (void *)sh32_SHGetKnownFolderPath },
    { "SHChangeNotify", "iupp", NULL },
    { "SHAddToRecentDocs", "up", NULL },
    { "SHQueryUserNotificationState", "p", NULL },
    { "SHGetPropertyStoreForWindow", "hpp", (void *)sh32_NoObject3 },
    { "SetCurrentProcessExplicitAppUserModelID", "p", NULL },
    { "Shell_NotifyIconW", "up", NULL },           /* refused without reading the structure */
    { "DragAcceptFiles", "hu", NULL },
    { "DragQueryFileW", "hupu", NULL },
    { "DragFinish", "h", NULL },
    { "CommandLineToArgvW", "pp", (void *)sh32_CommandLineToArgvW },
    /* shlwapi: strings and paths (what they return points into what they were given) */
    { "PathAddBackslashA", "p", NULL },
    { "PathAddBackslashW", "p", NULL },
    { "PathAddExtensionW", "pp", NULL },
    { "PathAppendA", "pp", NULL },
    { "PathAppendW", "pp", NULL },
    { "PathCanonicalizeW", "pp", NULL },
    { "PathCombineA", "ppp", NULL },
    { "PathCombineW", "ppp", NULL },
    { "PathFileExistsA", "p", NULL },
    { "PathFileExistsW", "p", NULL },
    { "PathFindExtensionA", "p", NULL },
    { "PathFindExtensionW", "p", NULL },
    { "PathFindFileNameA", "p", NULL },
    { "PathFindFileNameW", "p", NULL },
    { "PathIsDirectoryA", "p", NULL },
    { "PathIsDirectoryW", "p", NULL },
    { "PathIsNetworkPathW", "p", NULL },
    { "PathIsRelativeA", "p", NULL },
    { "PathIsRelativeW", "p", NULL },
    { "PathIsRootW", "p", NULL },
    { "PathIsUNCW", "p", NULL },
    { "PathMatchSpecW", "pp", NULL },
    { "PathQuoteSpacesW", "p", NULL },
    { "PathRemoveBackslashW", "p", NULL },
    { "PathRemoveExtensionA", "p", NULL },
    { "PathRemoveExtensionW", "p", NULL },
    { "PathRemoveFileSpecA", "p", NULL },
    { "PathRemoveFileSpecW", "p", NULL },
    { "PathRenameExtensionW", "pp", NULL },
    { "PathStripPathW", "p", NULL },
    { "PathUnExpandEnvStringsW", "ppu", NULL },
    { "PathUnquoteSpacesW", "p", NULL },
    { "StrCatBuffW", "ppi", NULL },
    { "StrCatW", "pp", NULL },
    { "StrChrA", "pu", NULL },
    { "StrChrIW", "pu", NULL },
    { "StrChrW", "pu", NULL },
    { "StrCmpIA", "pp", NULL },
    { "StrCmpIW", "pp", NULL },
    { "StrCmpLogicalW", "pp", NULL },
    { "StrCmpNA", "ppi", NULL },
    { "StrCmpNIA", "ppi", NULL },
    { "StrCmpNIW", "ppi", NULL },
    { "StrCmpNW", "ppi", NULL },
    { "StrCmpW", "pp", NULL },
    { "StrCpyNW", "ppi", NULL },
    { "StrCpyW", "pp", NULL },
    { "StrDupA", "p", (void *)sw32_StrDupA },
    { "StrDupW", "p", (void *)sw32_StrDupW },
    { "StrRChrA", "ppu", NULL },
    { "StrRChrW", "ppu", NULL },
    { "StrStrA", "pp", NULL },
    { "StrStrIA", "pp", NULL },
    { "StrStrIW", "pp", NULL },
    { "StrStrW", "pp", NULL },
    { "StrToIntA", "p", NULL },
    { "StrToIntW", "p", NULL },
    { "StrToIntExW", "pup", NULL },
    { "StrTrimW", "pp", NULL },
    /* advapi32 */
    { "CopySid", "upp", NULL },
    { "CreateWellKnownSid", "ippp", NULL },
    { "IsWellKnownSid", "pi", NULL },
    { "EqualPrefixSid", "pp", NULL },
    { "GetSidLengthRequired", "u", NULL },
    { "InitializeSid", "ppu", NULL },
    { "GetSidIdentifierAuthority", "p", NULL },
    { "InitializeAcl", "puu", NULL },
    { "IsValidAcl", "p", NULL },
    { "AddAccessAllowedAce", "puup", NULL },
    { "AddAccessAllowedAceEx", "puuup", NULL },
    { "AddAccessDeniedAce", "puup", NULL },
    { "AddAccessDeniedAceEx", "puuup", NULL },
    { "AddMandatoryAce", "puuup", NULL },
    { "DeleteAce", "pu", NULL },
    { "GetAce", "puo", NULL },
    { "GetAclInformation", "ppui", NULL },
    { "CryptAcquireContextA", "oppuu", NULL },
    { "CryptGenRandom", "uup", NULL },
    { "CryptCreateHash", "uuuuo", NULL },
    { "CryptHashData", "upuu", NULL },
    { "CryptGetHashParam", "uuppu", NULL },
    { "CryptSetHashParam", "uupu", NULL },
    { "CryptDestroyHash", "u", NULL },
    { "CryptDuplicateHash", "upuo", NULL },
    { "SystemFunction036", "pu", NULL },           /* RtlGenRandom */
    { "RegisterEventSourceA", "pp", NULL },
    { "RegisterEventSourceW", "pp", NULL },
    { "DeregisterEventSource", "h", NULL },
    { "RevertToSelf", "", NULL },
    { "ImpersonateLoggedOnUser", "h", NULL },
    { "DuplicateToken", "hio", NULL },
    { "DuplicateTokenEx", "husiio", NULL },
    { "SetTokenInformation", "hipu", NULL },
    { "SetThreadToken", "oh", NULL },
    { "EventRegister", "pppp", NULL },             /* the callback is never called */
    { "EventUnregister", "q", NULL },
    { "EventEnabled", "qp", NULL },
    { "EventProviderEnabled", "quq", NULL },
    { "EventWrite", "qpup", NULL },
    { "EventWriteString", "quqp", NULL },
    { "EventSetInformation", "qipu", NULL },
    /* ole32 */
    { "CoGetApartmentType", "pp", NULL },
    { "CoInitializeSecurity", "pippuupup", NULL },
    { "StringFromCLSID", "pp", (void *)ole32_StringFromCLSID32 },
    { "StringFromIID", "pp", (void *)ole32_StringFromCLSID32 },
    { "CoAllowSetForegroundWindow", "pp", NULL },
    /* user32 */
    { "AdjustWindowRect", "puu", NULL },
    { "AdjustWindowRectEx", "puuu", NULL },
    { "AdjustWindowRectExForDpi", "puuuu", NULL },
    { "AnimateWindow", "huu", NULL },
    { "CharLowerW", "p", NULL },
    { "CharLowerBuffW", "pu", NULL },
    { "CharUpperBuffW", "pu", NULL },
    { "ClipCursor", "p", NULL },
    { "GetClipCursor", "p", NULL },
    { "CopyRect", "pp", NULL },
    { "EqualRect", "pp", NULL },
    { "InflateRect", "pii", NULL },
    { "IntersectRect", "ppp", NULL },
    { "IsRectEmpty", "p", NULL },
    { "OffsetRect", "pii", NULL },
    { "SetRect", "piiii", NULL },
    { "SetRectEmpty", "p", NULL },
    { "SubtractRect", "ppp", NULL },
    { "UnionRect", "ppp", NULL },
    { "CountClipboardFormats", "", NULL },
    { "EnumClipboardFormats", "u", NULL },
    { "GetClipboardFormatNameW", "upi", NULL },
    { "GetClipboardOwner", "", NULL },
    { "GetClipboardSequenceNumber", "", NULL },
    { "GetOpenClipboardWindow", "", NULL },
    { "RegisterClipboardFormatA", "p", NULL },
    { "RegisterClipboardFormatW", "p", NULL },
    { "CreateCaret", "hhii", NULL },
    { "DestroyCaret", "", NULL },
    { "GetCaretBlinkTime", "", NULL },
    { "SetCaretBlinkTime", "u", NULL },
    { "GetCaretPos", "p", NULL },
    { "SetCaretPos", "ii", NULL },
    { "HideCaret", "h", NULL },
    { "ShowCaret", "h", NULL },
    { "DrawEdge", "hpuu", NULL },
    { "DrawTextExW", "hpipup", NULL },
    { "InvertRect", "hp", NULL },
    { "FlashWindow", "hu", NULL },
    { "FlashWindowEx", "p", NULL },               /* answered without reading the structure */
    { "GetAncestor", "hu", NULL },
    { "GetWindow", "hu", NULL },
    { "GetNextWindow", "hu", NULL },
    { "GetTopWindow", "h", NULL },
    { "IsChild", "hh", NULL },
    { "SetParent", "hh", NULL },
    { "IsZoomed", "h", NULL },
    { "GetWindowDC", "h", NULL },
    { "GetDCEx", "hhu", NULL },
    { "WindowFromDC", "h", NULL },
    { "GetUpdateRect", "hpu", NULL },
    { "InvalidateRgn", "hhu", NULL },
    { "ValidateRect", "hp", NULL },
    { "ValidateRgn", "hh", NULL },
    { "GetWindowRgn", "hh", NULL },
    { "GetWindowRgnBox", "hp", NULL },
    { "GetWindowPlacement", "hp", NULL },
    { "SetWindowPlacement", "hp", NULL },
    { "GetWindowTextLengthA", "h", NULL },
    { "GetWindowTextLengthW", "h", NULL },
    { "ShowWindowAsync", "hi", NULL },
    { "PrintWindow", "hhu", NULL },
    { "GetLayeredWindowAttributes", "hppp", NULL },
    { "SetLayeredWindowAttributes", "huuu", NULL },
    { "UpdateLayeredWindow", "hhpphpupu", NULL },
    { "GetPropA", "hp", NULL },
    { "GetPropW", "hp", NULL },
    { "SetPropA", "hph", NULL },
    { "SetPropW", "hph", NULL },
    { "RemovePropA", "hp", NULL },
    { "RemovePropW", "hp", NULL },
    { "GetCapture", "", NULL },
    { "SetCapture", "h", NULL },
    { "ReleaseCapture", "", NULL },
    { "GetFocus", "", NULL },
    { "GetCursor", "", NULL },
    { "GetCursorPos", "p", NULL },
    { "GetPhysicalCursorPos", "p", NULL },
    { "SetCursorPos", "ii", NULL },
    { "ShowCursor", "u", NULL },
    { "GetAsyncKeyState", "i", NULL },
    { "GetKeyState", "i", NULL },
    { "GetKeyboardState", "p", NULL },
    { "SetKeyboardState", "p", NULL },
    { "GetKeyboardLayout", "u", NULL },
    { "GetKeyboardLayoutNameA", "p", NULL },
    { "GetKeyboardLayoutNameW", "p", NULL },
    { "ActivateKeyboardLayout", "hu", NULL },
    { "LoadKeyboardLayoutA", "pu", NULL },
    { "LoadKeyboardLayoutW", "pu", NULL },
    { "UnloadKeyboardLayout", "h", NULL },
    { "MapVirtualKeyA", "uu", NULL },
    { "MapVirtualKeyW", "uu", NULL },
    { "MapVirtualKeyExA", "uuh", NULL },
    { "MapVirtualKeyExW", "uuh", NULL },
    { "VkKeyScanW", "u", NULL },
    { "VkKeyScanExW", "uh", NULL },
    { "ToUnicode", "uuppiu", NULL },
    { "ToUnicodeEx", "uuppiuh", NULL },
    { "keybd_event", "uuuu", NULL },
    { "mouse_event", "uuuuu", NULL },
    { "GetLastInputInfo", "p", NULL },
    { "GetDoubleClickTime", "", NULL },
    { "GetInputState", "", NULL },
    { "GetQueueStatus", "u", NULL },
    { "WaitMessage", "", NULL },
    { "GetMessageExtraInfo", "", NULL },
    { "InSendMessage", "", NULL },
    { "InSendMessageEx", "p", NULL },
    { "ReplyMessage", "i", NULL },
    { "SendNotifyMessageW", "huui", NULL },
    { "PostThreadMessageA", "uuui", NULL },
    { "PostThreadMessageW", "uuui", NULL },
    { "BroadcastSystemMessageW", "upuui", NULL },
    { "RegisterWindowMessageA", "p", NULL },
    { "RegisterWindowMessageW", "p", NULL },
    { "MsgWaitForMultipleObjectsEx", "upuuu", (void *)u32_MsgWaitForMultipleObjectsEx },
    { "MessageBoxExA", "hppuu", NULL },
    { "MessageBoxExW", "hppuu", NULL },
    { "TranslateAcceleratorW", "hhp", NULL },      /* no accelerator tables: nothing is translated */
    { "LoadAcceleratorsW", "mp", NULL },
    { "GetMenu", "h", NULL },
    { "SetMenu", "hh", NULL },
    { "GetMenuItemCount", "h", NULL },
    { "TrackMouseEvent", "p", (void *)u32_TrackMouseEvent },
    { "GetIconInfo", "hp", (void *)u32_GetIconInfo },
    { "CreateIconIndirect", "p", NULL },            /* only told apart from NULL */
    { "GetMenuItemInfoW", "hupp", NULL },          /* no menus: refused without reading */
    { "SetMenuItemInfoW", "hupp", NULL },
    { "WindowFromPoint", "ii", (void *)u32_WindowFromPoint },
    { "ChildWindowFromPoint", "hii", (void *)u32_ChildWindowFromPoint },
    { "MonitorFromPoint", "iiu", (void *)u32_MonitorFromPoint },
    { "MonitorFromRect", "pu", NULL },
    { "MonitorFromWindow", "hu", NULL },
    { "GetMonitorInfoA", "hp", NULL },
    { "GetMonitorInfoW", "hp", NULL },
    { "EnumWindows", "pi", (void *)u32_EnumWindows },
    { "EnumChildWindows", "hpi", (void *)u32_EnumChildWindows },
    { "EnumThreadWindows", "upi", (void *)u32_EnumThreadWindows },
    { "EnumDisplayMonitors", "hppi", (void *)u32_EnumDisplayMonitors },
    { "EnumDisplaySettingsA", "pup", NULL },
    { "EnumDisplaySettingsW", "pup", NULL },
    { "EnumDisplaySettingsExW", "pupu", NULL },
    { "EnumDisplayDevicesW", "pupu", NULL },
    { "EnumDisplayDevicesA", "pupu", NULL },
    { "IsWindowUnicode", "h", NULL },
    { "DisplayConfigGetDeviceInfo", "p", NULL },
    /* what DXVK reaches for besides */
    { "AllocateLocallyUniqueId", "p", NULL },
    { "RtlDllShutdownInProgress", "", NULL },
    { "SetProcessAffinityMask", "hu", NULL },
    { "DeviceIoControl", "hupupupO", NULL },
    { "SetupDiGetClassDevsW", "pphu", NULL },
    { "SetupDiGetClassDevsExW", "pphuhpp", NULL },
    { "SetupDiDestroyDeviceInfoList", "h", NULL },
    { "SetupDiEnumDeviceInfo", "hup", NULL },
    { "SetupDiEnumDeviceInterfaces", "hppup", NULL },
    { "SetupDiGetDeviceInterfaceDetailW", "hppupp", NULL },
    { "SetupDiGetDeviceRegistryPropertyW", "hpuppup", NULL },
    { "SetupDiOpenDevRegKey", "hpuuuu", NULL },
    { "ChangeDisplaySettingsA", "pu", NULL },
    { "ChangeDisplaySettingsW", "pu", NULL },
    { "ChangeDisplaySettingsExA", "pphup", NULL },
    { "ChangeDisplaySettingsExW", "pphup", NULL },
    { "GetDisplayConfigBufferSizes", "upp", NULL },
    { "QueryDisplayConfig", "uppppp", NULL },
    { "GetDpiForSystem", "", NULL },
    { "GetDpiForWindow", "h", NULL },
    { "GetSystemMetricsForDpi", "iu", NULL },
    { "IsProcessDPIAware", "", NULL },
    { "SetProcessDPIAware", "", NULL },
    { "SetProcessDpiAwarenessContext", "h", NULL },
    { "SetThreadDpiAwarenessContext", "h", NULL },
    { "GetThreadDpiAwarenessContext", "", NULL },
    { "GetWindowDpiAwarenessContext", "h", NULL },
    { "AreDpiAwarenessContextsEqual", "hh", NULL },
    { "GetAwarenessFromDpiAwarenessContext", "h", NULL },
    { "IsValidDpiAwarenessContext", "h", NULL },
    { "SetSysColors", "ipp", NULL },
    { "SystemParametersInfoA", "uupu", NULL },
    { "IsGUIThread", "u", NULL },
    { "NotifyWinEvent", "uhii", NULL },
    { "GetProcessWindowStation", "", NULL },
    { "GetThreadDesktop", "u", NULL },
    { "OpenWindowStationW", "puu", NULL },
    { "CloseWindowStation", "h", NULL },
    { "OpenDesktopW", "puuu", NULL },
    { "OpenInputDesktop", "uuu", NULL },
    { "CloseDesktop", "h", NULL },
    { "SetThreadDesktop", "h", NULL },
    { "SetProcessWindowStation", "h", NULL },
    { "GetUserObjectInformationW", "hipup", NULL },
    { "SetUserObjectInformationW", "hipu", NULL },
    { "RegisterRawInputDevices", "puu", NULL },    /* taken without reading */
    { "RegisterDeviceNotificationW", "hpu", NULL },
    { "UnregisterDeviceNotification", "h", NULL },
    { "RegisterPowerSettingNotification", "hpu", NULL },
    { "UnregisterPowerSettingNotification", "h", NULL },
    { "RegisterSuspendResumeNotification", "hu", NULL },
    { "UnregisterSuspendResumeNotification", "h", NULL },
    { "RegisterTouchWindow", "hu", NULL },
    { "UnregisterTouchWindow", "h", NULL },
    { "GetAutoRotationState", "p", NULL },
    { "wvsprintfA", "ppp", (void *)u32_wvsprintfA },
    { "wvsprintfW", "ppp", (void *)u32_wvsprintfW },
    { "InitializeSecurityDescriptor", "pu", (void *)a32_InitializeSecurityDescriptor },
    { "IsValidSecurityDescriptor", "p", (void *)a32_IsValidSecurityDescriptor },
    { "GetSecurityDescriptorLength", "p", (void *)a32_GetSecurityDescriptorLength },
    { "MakeSelfRelativeSD", "ppp", (void *)a32_MakeSelfRelativeSD },
    { "GetSecurityDescriptorControl", "ppp", (void *)a32_GetSecurityDescriptorControl },
    { "SetSecurityDescriptorControl", "puu", (void *)a32_SetSecurityDescriptorControl },
    { "GetSecurityDescriptorOwner", "ppp", (void *)a32_GetSecurityDescriptorOwner },
    { "GetSecurityDescriptorGroup", "ppp", (void *)a32_GetSecurityDescriptorGroup },
    { "GetSecurityDescriptorDacl", "pppp", (void *)a32_GetSecurityDescriptorDacl },
    { "GetSecurityDescriptorSacl", "pppp", (void *)a32_GetSecurityDescriptorSacl },
    { "SetSecurityDescriptorOwner", "ppu", (void *)a32_SetSecurityDescriptorOwner },
    { "SetSecurityDescriptorGroup", "ppu", (void *)a32_SetSecurityDescriptorGroup },
    { "SetSecurityDescriptorDacl", "pupu", (void *)a32_SetSecurityDescriptorDacl },
    { "SetSecurityDescriptorSacl", "pupu", (void *)a32_SetSecurityDescriptorSacl },
    { "SetKernelObjectSecurity", "hup", NULL },     /* taken, nothing to keep (see above) */
    { "GetKernelObjectSecurity", "hupup", NULL },   /* self-relative: the same in both */
    { "GetSecurityInfo", "hiuppppp", (void *)a32_GetNamedSecurityInfoW },
    { "SetSecurityInfo", "hiupppp", (void *)a32_SetNamedSecurityInfoW },
    { "IsTextUnicode", "pip", NULL },
    { "ControlService", "hup", NULL },
    { "IsDBCSLeadByte", "u", NULL },
    { "IsDBCSLeadByteEx", "uu", NULL },
    { "CharNextExA", "upu", NULL },
    { "CharPrevA", "pp", NULL },
    { "SHGetDesktopFolder", "o", NULL },
    /* rpcrt4, uxtheme, dwmapi, shcore, imm32, wtsapi32 */
    { "UuidCreate", "p", NULL },
    { "UuidCreateSequential", "p", NULL },
    { "UuidFromStringA", "pp", NULL },
    { "UuidFromStringW", "pp", NULL },
    { "UuidToStringA", "pp", (void *)rpc32_UuidToStringA },
    { "UuidToStringW", "pp", (void *)rpc32_UuidToStringW },
    { "RpcStringFreeA", "p", (void *)rpc32_RpcStringFree },
    { "RpcStringFreeW", "p", (void *)rpc32_RpcStringFree },
    { "IsThemeActive", "", NULL },
    { "IsAppThemed", "", NULL },
    { "IsCompositionActive", "", NULL },
    { "OpenThemeData", "hp", NULL },
    { "OpenThemeDataForDpi", "hpu", NULL },
    { "CloseThemeData", "h", NULL },
    { "GetThemeColor", "hiiip", NULL },
    { "SetWindowTheme", "hpp", NULL },
    { "GetThemeAppProperties", "", NULL },
    { "SetThemeAppProperties", "u", NULL },
    { "GetDpiForMonitor", "hipp", NULL },
    { "GetScaleFactorForMonitor", "hp", NULL },
    { "SetProcessDpiAwareness", "i", NULL },
    { "GetProcessDpiAwareness", "hp", NULL },
    { "DwmIsCompositionEnabled", "p", NULL },
    { "DwmFlush", "", NULL },
    { "DwmExtendFrameIntoClientArea", "hp", NULL },
    { "DwmSetWindowAttribute", "hupu", NULL },
    { "DwmGetWindowAttribute", "hupu", NULL },
    { "DwmEnableBlurBehindWindow", "hp", NULL },
    { "DwmGetColorizationColor", "pp", NULL },
    { "ImmGetContext", "h", NULL },
    { "ImmReleaseContext", "hh", NULL },
    { "ImmAssociateContext", "hh", NULL },
    { "ImmAssociateContextEx", "hhu", NULL },
    { "ImmGetDefaultIMEWnd", "h", NULL },
    { "ImmIsIME", "h", NULL },
    { "ImmGetOpenStatus", "h", NULL },
    { "ImmSetOpenStatus", "hu", NULL },
    { "ImmGetConversionStatus", "hpp", NULL },
    { "ImmSetConversionStatus", "huu", NULL },
    { "ImmGetCompositionStringW", "hupu", NULL },
    { "ImmGetCompositionStringA", "hupu", NULL },
    { "ImmSetCompositionWindow", "hp", NULL },
    { "ImmSetCandidateWindow", "hp", NULL },
    { "ImmNotifyIME", "huuu", NULL },
    { "ImmDisableIME", "u", NULL },
    { "WTSRegisterSessionNotification", "hu", NULL },
    { "WTSUnRegisterSessionNotification", "h", NULL },
    /* ws2_32 and wsock32 */
    { "WSAStartup", "up", (void *)ws32_WSAStartup },
    { "WSACleanup", "", NULL },
    { "WSAGetLastError", "", NULL },
    { "WSASetLastError", "i", NULL },
    { "WSAIsBlocking", "", NULL },
    { "socket", "iii", NULL },
    { "WSASocketA", "iiipuu", NULL },
    { "WSASocketW", "iiipuu", NULL },
    { "closesocket", "h", NULL },
    { "bind", "hpi", NULL },
    { "connect", "hpi", NULL },
    { "listen", "hi", NULL },
    { "accept", "hpp", NULL },
    { "send", "hpii", NULL },
    { "recv", "hpii", NULL },
    { "sendto", "hpiipi", NULL },
    { "recvfrom", "hpiipp", NULL },
    { "shutdown", "hi", NULL },
    { "getsockname", "hpp", NULL },
    { "getpeername", "hpp", NULL },
    { "setsockopt", "hiipi", NULL },
    { "getsockopt", "hiipp", NULL },
    { "ioctlsocket", "hip", NULL },
    { "select", "ipppp", (void *)ws32_select },
    { "__WSAFDIsSet", "hp", (void *)ws32_WSAFDIsSet },
    { "WSAPoll", "pui", (void *)ws32_WSAPoll },
    { "htons", "u", NULL },
    { "ntohs", "u", NULL },
    { "htonl", "u", NULL },
    { "ntohl", "u", NULL },
    { "inet_addr", "p", NULL },
    { "inet_ntoa", "u", (void *)ws32_inet_ntoa },
    { "inet_pton", "ipp", NULL },
    { "inet_ntop", "ippu", NULL },
    { "gethostname", "pi", NULL },
    { "gethostbyname", "p", (void *)ws32_gethostbyname },
    { "gethostbyaddr", "pii", (void *)ws32_gethostbyaddr },
    { "getaddrinfo", "pppp", (void *)ws32_getaddrinfo },
    { "freeaddrinfo", "p", (void *)ws32_freeaddrinfo },
    { "getnameinfo", "pipupui", NULL },
    /* the static Visual C++ runtime's startup and its fallbacks */
    { "InitializeSListHead", "p", (void *)k32_InitializeSListHead32 },
    { "InterlockedPushEntrySList", "pp", (void *)k32_InterlockedPushEntrySList32 },
    { "InterlockedPopEntrySList", "p", (void *)k32_InterlockedPopEntrySList32 },
    { "InterlockedFlushSList", "p", (void *)k32_InterlockedFlushSList32 },
    { "QueryDepthSList", "p", (void *)k32_QueryDepthSList32 },
    { "RtlInitializeSListHead", "p", (void *)k32_InitializeSListHead32 },
    { "RtlInterlockedPushEntrySList", "pp", (void *)k32_InterlockedPushEntrySList32 },
    { "RtlInterlockedPopEntrySList", "p", (void *)k32_InterlockedPopEntrySList32 },
    { "RtlInterlockedFlushSList", "p", (void *)k32_InterlockedFlushSList32 },
    { "RtlQueryDepthSList", "p", (void *)k32_QueryDepthSList32 },
    { "GetCurrentPackageId", "pp", NULL },
    { "GetCurrentPackageFullName", "pp", NULL },
    { "GetCurrentPackageFamilyName", "pp", NULL },
    { "GetCurrentPackagePath", "pp", NULL },
    { "AppPolicyGetProcessTerminationMethod", "hp", NULL },
    { "AppPolicyGetThreadInitializationType", "hp", NULL },
    { "GetUserPreferredUILanguages", "uppp", NULL },
    { "GetSystemPreferredUILanguages", "uppp", NULL },
    { "GetThreadPreferredUILanguages", "uppp", NULL },
    { "GetProcessPreferredUILanguages", "uppp", NULL },
    { "SetThreadPreferredUILanguages", "upp", NULL },
    { "SetProcessPreferredUILanguages", "upp", NULL },
    { "ResolveLocaleName", "ppi", NULL },
    { "GetUserDefaultGeoName", "pi", NULL },
    { "RtlGetLastWin32Error", "", NULL },
    { "RtlSetLastWin32Error", "u", NULL },
    { "RtlNtStatusToDosError", "u", NULL },
    { "NtClose", "h", NULL },
    { "RtlCompareMemory", "ppu", NULL },
    { "NtGetCurrentProcessorNumber", "", NULL },
    { "GetLocaleInfoA", "uupi", NULL },
    { "SHStrDupW", "pp", (void *)sw32_SHStrDupW },
    { "SHCreateItemFromParsingName", "pppp", (void *)sh32_NoPropertyStore },
    /* gdi32 */
    { "AbortDoc", "h", NULL },
    { "AbortPath", "h", NULL },
    { "AddFontResourceExW", "pup", NULL },
    { "AlphaBlend", "hiiiihiiiiu", NULL },         /* BLENDFUNCTION by value: 4 bytes either way */
    { "BeginPath", "h", NULL },
    { "ChoosePixelFormat", "hp", NULL },
    { "CloseFigure", "h", NULL },
    { "CreateBitmap", "iiuup", NULL },
    { "CreateBitmapIndirect", "p", (void *)g32_CreateBitmapIndirect },
    { "CreateDCA", "pppp", NULL },
    { "CreateDCW", "pppp", NULL },
    { "CreateICA", "pppp", NULL },
    { "CreateICW", "pppp", NULL },
    { "CreateDIBSection", "hpuohu", NULL },        /* its pixels are below 4 GiB for a 32-bit program */
    { "CreateDiscardableBitmap", "hii", NULL },
    { "CreateFontA", "iiiiiuuuuuuuup", NULL },
    { "CreateFontIndirectA", "p", NULL },
    { "CreateHatchBrush", "iu", NULL },
    { "CreatePalette", "p", NULL },
    { "CreatePatternBrush", "h", NULL },
    { "CreatePenIndirect", "p", NULL },
    { "CreateRectRgnIndirect", "p", NULL },
    { "DescribePixelFormat", "hiup", NULL },
    { "Ellipse", "hiiii", NULL },
    { "EndDoc", "h", NULL },
    { "EndPage", "h", NULL },
    { "EndPath", "h", NULL },
    { "EnumFontFamiliesExW", "hppiu", (void *)g32_EnumFontFamiliesExW },
    { "Escape", "hiipp", NULL },
    { "ExcludeClipRect", "hiiii", NULL },
    { "ExtCreatePen", "uupup", (void *)g32_ExtCreatePen },
    { "ExtCreateRegion", "pup", NULL },
    { "ExtEscape", "hiipip", NULL },
    { "ExtSelectClipRgn", "hhi", NULL },
    { "ExtTextOutA", "hiiuppup", NULL },
    { "FillPath", "h", NULL },
    { "FillRgn", "hhh", NULL },
    { "GdiFlush", "", NULL },
    { "GdiSetBatchLimit", "u", NULL },
    { "GetBitmapBits", "hip", NULL },
    { "GetBitmapDimensionEx", "hp", NULL },
    { "GetBkColor", "h", NULL },
    { "GetBkMode", "h", NULL },
    { "GetCharWidth32A", "huup", NULL },
    { "GetCharWidth32W", "huup", NULL },
    { "GetCharWidthW", "huup", NULL },
    { "GetClipBox", "hp", NULL },
    { "GetClipRgn", "hh", NULL },
    { "GetCurrentObject", "hu", NULL },
    { "GetCurrentPositionEx", "hp", NULL },
    { "GetDCBrushColor", "h", NULL },
    { "GetDCOrgEx", "hp", NULL },
    { "GetDCPenColor", "h", NULL },
    { "GetFontData", "huupu", NULL },
    { "GetFontUnicodeRanges", "hp", NULL },
    { "GetGlyphIndicesW", "hpipu", NULL },
    { "GetGlyphOutlineW", "huupupp", NULL },
    { "GetGraphicsMode", "h", NULL },
    { "GetICMProfileW", "hpp", NULL },
    { "GetMapMode", "h", NULL },
    { "GetObjectType", "h", NULL },
    { "GetOutlineTextMetricsW", "hup", NULL },     /* none: nothing is written */
    { "GetPixel", "hii", NULL },
    { "GetPixelFormat", "h", NULL },
    { "GetPolyFillMode", "h", NULL },
    { "GetROP2", "h", NULL },
    { "GetRandomRgn", "hhi", NULL },
    { "GetRegionData", "hup", NULL },
    { "GetRgnBox", "hp", NULL },
    { "GetStretchBltMode", "h", NULL },
    { "GetTextAlign", "h", NULL },
    { "GetTextCharacterExtra", "h", NULL },
    { "GetTextColor", "h", NULL },
    { "GetTextExtentExPointW", "hpiippp", NULL },
    { "GetTextExtentPoint32A", "hpip", NULL },
    { "GetTextExtentPointA", "hpip", NULL },
    { "GetTextFaceW", "hip", NULL },
    { "GetTextMetricsA", "hp", NULL },
    { "GetViewportOrgEx", "hp", NULL },
    { "GetWindowOrgEx", "hp", NULL },
    { "GetWorldTransform", "hp", NULL },
    { "IntersectClipRect", "hiiii", NULL },
    { "LineTo", "hii", NULL },
    { "ModifyWorldTransform", "hpu", NULL },
    { "MoveToEx", "hiip", NULL },
    { "OffsetRgn", "hii", NULL },
    { "OffsetViewportOrgEx", "hiip", NULL },
    { "PatBlt", "hiiiiu", NULL },
    { "PolyBezierTo", "hpu", NULL },
    { "PolyDraw", "hppi", NULL },
    { "PolyPolygon", "hppi", NULL },
    { "Polygon", "hpi", NULL },
    { "Polyline", "hpi", NULL },
    { "PolylineTo", "hpu", NULL },
    { "PtInRegion", "hii", NULL },
    { "RealizePalette", "h", NULL },
    { "RestoreDC", "hi", NULL },
    { "RoundRect", "hiiiiii", NULL },
    { "SaveDC", "h", NULL },
    { "SelectClipPath", "hi", NULL },
    { "SelectClipRgn", "hh", NULL },
    { "SelectPalette", "hhu", NULL },
    { "SetArcDirection", "hi", NULL },
    { "SetBitmapBits", "hup", NULL },
    { "SetBrushOrgEx", "hiip", NULL },
    { "SetDCBrushColor", "hu", NULL },
    { "SetDCPenColor", "hu", NULL },
    { "SetGraphicsMode", "hi", NULL },
    { "SetICMMode", "hi", NULL },
    { "SetMapMode", "hi", NULL },
    { "SetPixel", "hiiu", NULL },
    { "SetPixelFormat", "hip", NULL },
    { "SetPixelV", "hiiu", NULL },
    { "SetPolyFillMode", "hi", NULL },
    { "SetROP2", "hi", NULL },
    { "SetRectRgn", "hiiii", NULL },
    { "SetTextAlign", "hu", NULL },
    { "SetTextCharacterExtra", "hi", NULL },
    { "SetViewportOrgEx", "hiip", NULL },
    { "SetWindowOrgEx", "hiip", NULL },
    { "SetWorldTransform", "hp", NULL },
    { "StartDocA", "hp", NULL },                   /* no printers: refused without reading */
    { "StartDocW", "hp", NULL },
    { "StartPage", "h", NULL },
    { "StrokeAndFillPath", "h", NULL },
    { "StrokePath", "h", NULL },
    { "SwapBuffers", "h", NULL },
    { "TextOutA", "hiipi", NULL },
    { "TransparentBlt", "hiiiihiiiiu", NULL },
    { "WidenPath", "h", NULL },
    /* and a few more of kernel32, user32 and shell32 */
    { "GetSystemDefaultLangID", "", NULL },
    { "GetShortPathNameA", "ppu", NULL },
    { "GetLongPathNameA", "ppu", NULL },
    { "CreateDirectoryExW", "pps", NULL },
    { "CharUpperA", "p", NULL },
    { "CharLowerA", "p", NULL },
    { "IsCharAlphaW", "u", NULL },
    { "IsCharAlphaNumericW", "u", NULL },
    { "IsUserAnAdmin", "", NULL },
    { "SHAutoComplete", "hu", NULL },
};

#define MAX_IMPORTS 4096
struct import32 { const char *dll, *name; void *fn; const char *sig; int cdecl; };
static struct import32 imports[MAX_IMPORTS];
static uint32_t batch[MAX_IMPORTS];   /* non-zero: import i's stub keeps its calls in the ring (stub_batch) */
static int nimports;
static pthread_mutex_t imports_lock = PTHREAD_MUTEX_INITIALIZER;   /* GetProcAddress from threads */
static int seh_idx = -1;      /* the import KiUserExceptionDispatcher calls */
static uint32_t W seh32_dispatch_import(uint64_t rec, uint64_t ctx);
static void build_seh32(uint32_t stub);
static void seh32_signals(void);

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
#define V_EDX     112       /* edx to return (the high half of a 64-bit result) */
#define V_EBX     92        /* the program's ebx, esi, edi and ebp at its call (exceptions' contexts) */
#define V_ESI     116
#define V_EDI     120
#define V_EBP     124
#define V_FRET    0x80      /* non-zero: load V_FVAL into st(0) on the way back */
#define V_FVAL    0x88      /* (a double: what a C runtime function returns in st(0)) */
#define V_RING    0x90      /* the thread's ring of calls kept for later (ring_flush), or 0 */
#define V_JUMPCTX 0x800     /* a CONTEXT to go on from (seh32_jump) */
#define G_CBLAND  48        /* (in the low page's own variables: LOW_CBLAND's far pointer) */
#define TB_VARS 0x1000     /* in a thread's block: its TEB, then these variables */
#define TB_SIZE 0x2000
#define LOW_STUB 0x0300     /* 16 bytes each */
#define LOW_BATCH 0x1f000   /* stub_batch's shared code (past the last stub) */
static uint8_t *low;
static uint32_t image32;      /* the program's base: GetModuleHandleA(NULL) */
static uint32_t res_rva, res_size;   /* its resources */
static const char *exe_path;         /* and its file */

/* The C runtime's functions are cdecl (the caller pops the arguments);
 * the system DLLs' are stdcall, but for X3DAudio's. */
static int is_cdecl(const char *dll, const char *name)
{
    char b[64];
    w64_dll_base(dll, b, sizeof b);
    if (name && !strncmp(name, "X3DAudio", 8)) return 1;
    if (name && (!strncmp(name, "_all", 4) || !strncmp(name, "_aull", 5))) return 0;   /* _alldiv and kin: stdcall anywhere */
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

static uint8_t *sehnat;      /* the exception helpers (below) */

static void build_native(void)
{
    native = h32_alloc(256, 1);
    sehnat = h32_alloc(512, 1);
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

static uint32_t cxxfh_thunk(void);

static uint32_t native_of(const char *dll, const char *name)
{
    uint32_t c = crt32_native(name, 1);                /* the C runtime's variables and x87 helpers */
    if (c) return c;
    if ((c = msvcp32_native(dll, name, low && sehnat))) return c;   /* member functions, type_info's vtable */
    if (!strcmp(name, "__CxxFrameHandler3") || !strcmp(name, "__CxxFrameHandler") || !strcmp(name, "__CxxFrameHandler2"))
        return cxxfh_thunk();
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
    if (!strcmp(b, "comctl32")) {                       /* the numbers comctl32.lib imports by */
        static const char *const cc[] = { NULL, NULL, "MenuHelp", "ShowHideMenuCtl", "GetEffectiveClientRect",
            "DrawStatusTextA", "CreateStatusWindowA", "CreateToolbar", "CreateMappedBitmap", "DPA_LoadStream",
            "DPA_SaveStream", "DPA_Merge", NULL, "MakeDragList", "LBItemFromPt", "DrawInsert", "CreateUpDownControl",
            "InitCommonControls" };
        if (ord < sizeof cc / sizeof *cc) return cc[ord];
        switch (ord) {
        case 410: return "SetWindowSubclass";
        case 411: return "GetWindowSubclass";
        case 412: return "RemoveWindowSubclass";
        case 413: return "DefSubclassProc";
        }
        return NULL;
    }
    if (!strcmp(b, "dsound")) {                         /* dsound.lib imports these by number */
        static const char *const ds[] = { NULL, "DirectSoundCreate", "DirectSoundEnumerateA", "DirectSoundEnumerateW",
            "DllCanUnloadNow", "DllGetClassObject", "DirectSoundCaptureCreate", "DirectSoundCaptureEnumerateA",
            "DirectSoundCaptureEnumerateW", "GetDeviceID", "DirectSoundFullDuplexCreate", "DirectSoundCreate8",
            "DirectSoundCaptureCreate8" };
        return ord < sizeof ds / sizeof *ds ? ds[ord] : NULL;
    }
    if (!strcmp(b, "shlwapi")) return ord == 437 ? "IsOS" : NULL;
    if (!strcmp(b, "ws2_32") || !strcmp(b, "wsock32")) {      /* WinSock 1.1's numbers, kept by both */
        static const char *const ws[] = { NULL, "accept", "bind", "closesocket", "connect", "getpeername",
            "getsockname", "getsockopt", "htonl", "htons", "ioctlsocket", "inet_addr", "inet_ntoa", "listen", "ntohl",
            "ntohs", "recv", "recvfrom", "select", "send", "sendto", "setsockopt", "shutdown", "socket" };
        if (ord < sizeof ws / sizeof *ws) return ws[ord];
        switch (ord) {
        case 51: return "gethostbyaddr";
        case 52: return "gethostbyname";
        case 53: return "getprotobyname";
        case 54: return "getprotobynumber";
        case 55: return "getservbyname";
        case 56: return "getservbyport";
        case 57: return "gethostname";
        case 101: return "WSAAsyncSelect";
        case 102: return "WSAAsyncGetHostByAddr";
        case 103: return "WSAAsyncGetHostByName";
        case 104: return "WSAAsyncGetProtoByNumber";
        case 105: return "WSAAsyncGetProtoByName";
        case 106: return "WSAAsyncGetServByPort";
        case 107: return "WSAAsyncGetServByName";
        case 108: return "WSACancelAsyncRequest";
        case 109: return "WSASetBlockingHook";
        case 110: return "WSAUnhookBlockingHook";
        case 111: return "WSAGetLastError";
        case 112: return "WSASetLastError";
        case 113: return "WSACancelBlockingCall";
        case 114: return "WSAIsBlocking";
        case 115: return "WSAStartup";
        case 116: return "WSACleanup";
        case 151: return "__WSAFDIsSet";
        case 1107: return strcmp(b, "wsock32") ? NULL : "WSARecvEx";
        }
        return NULL;
    }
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

/* vulkan32.c: vulkan-1.dll for 32-bit code, its functions called with the
 * arguments' address ("R" and the number of 4-byte slots) */
void *vk32_fn(const char *name);
const char *vk32_sig(const char *name);

static const char *sig_of(const char *name)
{
    const char *c = crt32_sig(name);                   /* the C runtime's (crt32.c) first */
    if (c) return c;
    if ((c = gio32_sig(name, NULL))) return c;           /* game sound and input (gameio32.c) */
    if ((c = gl32_sig(name, NULL))) return c;            /* OpenGL (gl32.c) */
    if ((c = msvcp32_sig(NULL, name, NULL))) return c;         /* the C++ runtime (msvcp32.c) */
    if (name[0] == 'v' && name[1] == 'k') {
        const char *s = vk32_sig(name);
        if (s) return s;
    }
    int i = sig_at(name);
    return i < 0 ? NULL : sigs[i].sig;
}

static int done_here(const char *name)
{
    if (crt32_native(name, 0)) return 1;
    if (gio32_sig(name, NULL) || gl32_sig(name, NULL) || msvcp32_sig(NULL, name, NULL)) return 1;
    if (crt32_sig(name)) return crt32_fn(NULL, name) != NULL;
    int i = sig_at(name);
    return (i >= 0 && sigs[i].fn) || native_of(NULL, name) || !strcmp(name, "_initterm") || !strcmp(name, "_EH_prolog") ||
           !strcmp(name, "_acmdln") || !strcmp(name, "_adjust_fdiv") || !strcmp(name, "_fmode") ||
           !strcmp(name, "_commode") || !strcmp(name, "_initterm_e") || !strcmp(name, "_wcmdln");
}


/* For winrun --missing (missing.c): 2 when a 32-bit program's import can
 * be called, 1 when winrun has the function but not yet its 32-bit
 * signature, 0 when winrun lacks it.  name NULL: by ordinal ord. */
int pe32_import_state(const char *dll, const char *name, uint32_t ord)
{
    if (!name) name = by_ordinal(dll, ord);
    if (!name) return 0;
    if (!w64_has_export(dll, name) && !done_here(name)) return 0;
    return sig_of(name) || done_here(name) ? 2 : 1;
}
/* The function a 32-bit import calls: this file's own, or winrun's. */
static void *fn_of(const char *dll, const char *name)
{
    char base[64];
    w64_dll_base(dll, base, sizeof base);
    if (!strcmp(base, "vulkan-1")) return vk32_fn(name);
    void *g;
    if (gio32_sig(name, &g) && g) return g;     /* else winrun's 64-bit one, as for sigs */
    if (gl32_sig(name, &g) && g) return g;
    if (msvcp32_sig(dll, name, &g) && g) return g;
    if (crt32_sig(name)) return crt32_fn(dll, name);
    int i = sig_at(name);
    if (i >= 0 && sigs[i].fn) return sigs[i].fn;
    return w64_export_fn(dll, name);
}

typedef uint64_t (__attribute__((ms_abi)) *fn12)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t);     /* up to 14 arguments (CreateFont) */

/* An ms_abi call with floating point among the arguments or as the result:
 * each of the first four arguments goes in both its integer and its xmm
 * register (the callee reads the one its type says, as for varargs), the
 * rest on the stack as they are; xmm0 comes back in *x0.  System V. */
uint64_t pe32_callms(void *fn, const uint64_t *a, uint64_t *x0);
__asm__(".text\n"
        ".globl pe32_callms\n"
        ".type pe32_callms, @function\n"
        "pe32_callms:\n\t"
        "push %rbp\n\t"
        "mov %rsp, %rbp\n\t"
        "push %rbx\n\t"
        "mov %rdx, %rbx\n\t"
        "mov %rdi, %r11\n\t"
        "mov %rsi, %r10\n\t"
        "sub $120, %rsp\n\t"                /* 32 bytes of home space, ten arguments, 16-byte aligned */
        "xor %eax, %eax\n"
        "1:\n\t"
        "mov 32(%r10,%rax,8), %rcx\n\t"
        "mov %rcx, 32(%rsp,%rax,8)\n\t"
        "inc %eax\n\t"
        "cmp $10, %eax\n\t"
        "jb 1b\n\t"
        "mov (%r10), %rcx\n\t"
        "mov 8(%r10), %rdx\n\t"
        "mov 16(%r10), %r8\n\t"
        "mov 24(%r10), %r9\n\t"
        "movq %rcx, %xmm0\n\t"
        "movq %rdx, %xmm1\n\t"
        "movq %r8, %xmm2\n\t"
        "movq %r9, %xmm3\n\t"
        "call *%r11\n\t"
        "movq %xmm0, (%rbx)\n\t"
        "add $120, %rsp\n\t"
        "pop %rbx\n\t"
        "pop %rbp\n\t"
        "ret\n\t"
        ".size pe32_callms, .-pe32_callms\n");

WINAPI int *crt__errno(void);

static void ring_new(uint8_t *vars);       /* the ring of calls kept for later (below) */
static void ring_flush(uint8_t *vars);
static void ring_free(uint8_t *vars);
static void build_batch(void);

void pe32_dispatch(uint32_t idx, uint64_t esp32, uint8_t *vars);
static __thread uint8_t *cur_vars;   /* the calling thread's variables, for callbacks */
static __thread uint16_t *cur_fcw;   /* the program's x87 control word, saved on the dispatcher's stack */
static uint16_t fcw_none = 0x27f;    /* (outside any call: Windows' default, 53-bit precision) */

uint16_t *pe32_fcw(void) { return cur_fcw ? cur_fcw : &fcw_none; }
static uint32_t lazy_import(struct import32 *im);
static int beside(const char *dll);
static int own_cpp(const char *dll);

/* The callbacks (call32) going on in this thread, innermost last.  A
 * 32-bit exception handler may never return to its callback: it goes on
 * in the program's own frame (an __except block, a catch) further up the
 * 32-bit stack.  The next call into winrun from above a callback's floor
 * shows that, and the callback's 64-bit stack is given back. */
#define NCB 64
static __thread struct cbrec {
    uint32_t floor;                     /* the 32-bit esp of the call that made the callback */
    uint64_t stack64, rsp, cont;
} cbstack[NCB];
static __thread int ncb;

static void abandoned_callbacks(uint8_t *vars, uint32_t esp32)
{
    while (ncb > 0 && esp32 >= cbstack[ncb - 1].floor) {
        struct cbrec *r = &cbstack[--ncb];
        *(uint64_t *)(vars + V_STACK64) = r->stack64;
        *(uint64_t *)(vars + V_CBRSP) = r->rsp;
        *(uint64_t *)(vars + V_CBCONT) = r->cont;
    }
}

/* a function winrun lacks whose arguments are known: it fails (see exports.c) */
static uint64_t W missing32(void)
{
    set_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

struct rec32;
static void crash_file32(const char *msg, struct rec32 *rec, uint8_t *ctx);

void pe32_dispatch(uint32_t idx, uint64_t esp32, uint8_t *vars)
{
    uint32_t *teb = (uint32_t *)(vars - TB_VARS);
    if (ncb) abandoned_callbacks(vars, (uint32_t)esp32);
    uint8_t *outer_vars = cur_vars;
    uint32_t outer_cur = *(uint32_t *)(vars + V_CUR);
    cur_vars = vars;
    uint16_t *outer_fcw = cur_fcw;
    cur_fcw = (uint16_t *)(uintptr_t)(*(uint64_t *)(vars + V_STACK64) - 32);   /* the dispatcher saved it there */
    *(uint32_t *)(vars + V_CUR) = (uint32_t)esp32;      /* a callback's frame goes below this call's */
    w64_teb()->last_error = teb[0x34 / 4];   /* the program may set it itself (fs:[0x34]) */
    const uint32_t *st = (const uint32_t *)(uintptr_t)esp32;
    if (idx >= (uint32_t)__atomic_load_n(&nimports, __ATOMIC_ACQUIRE)) w64_die("32비트 호출 번호가 잘못됐습니다", "a bad 32-bit call number");
    struct import32 *im = &imports[idx];
    w64_ring_note(im->name);                            /* for the crash report (crash.c) */
    ring_flush(vars);                                  /* the calls kept for later first, in order */
    if (batch[idx] && !*(uint32_t *)(vars + V_RING)) ring_new(vars);   /* this thread's next ones wait */
    if (im->sig && im->sig[0] == 'L') {                /* a DLL beside the program: load it now, then into it */
        uint32_t to = lazy_import(im);
        cur_vars = outer_vars;
        cur_fcw = outer_fcw;
        *(uint32_t *)(vars + V_CUR) = outer_cur;
        *(uint32_t *)(vars + V_ESP) = (uint32_t)esp32;         /* the call as it was made: its return address on top */
        *(uint32_t *)(vars + V_BACK) = to;
        return;
    }
    if (!im->fn && im->sig) {                          /* winrun lacks it, but its arguments are known */
        char what[200];
        snprintf(what, sizeof what, "%s!%s", im->dll, im->name);
        if (w64_note_called_missing(what))
            fprintf(stderr, "winrun: 프로그램이 부른 %s는 Ditto에 아직 없습니다 (실패로 돌려줍니다)\n", what);
        im->fn = (void *)missing32;
    }
    if (!im->fn || !im->sig) {
        /* Without its signature the stack can't be put right after the
         * call (stdcall pops its own arguments): it can't fail quietly. */
        char msg[400];
        snprintf(msg, sizeof msg, "winrun: 32비트 프로그램이 %s!%s를 불렀는데, %s\n", im->dll, im->name,
                 im->fn ? "32비트로 넘기는 법을 아직 모릅니다" : "winrun에 없는 함수입니다");
        fputs(msg, stderr);
        crash_file32(msg, NULL, NULL);
        exit(127);
    }
    uint64_t a[14] = { 0 };
    struct { uint32_t len; uint32_t pad; uint64_t sd; uint32_t inherit; uint32_t pad2; } sa64[2];
    uint64_t out64[4] = { 0 };                          /* 'o': a HANDLE written back, 8 bytes in 64 bits, 4 in 32 */
    uint32_t *out32[4] = { 0 };
    uint64_t pp64[4] = { 0 };                           /* 'P': a char ** read and moved */
    uint32_t *pp32[4] = { 0 };
    uint32_t files[2] = { 0 };                          /* 'S': the stand-ins, their flags after */
    struct { uint64_t internal, internal_high; uint32_t offset, offset_high; uint64_t event; } ov64;
    uint32_t *ov32 = NULL;                              /* 'O': the program's OVERLAPPED, 20 bytes in 32 bits */
    const char *sig = im->sig;
    char rk = 0;                                        /* '>': what the result is */
    if (sig[0] == '>') {
        rk = sig[1];
        sig += 2;
    }
    int fp = rk == 'd' || rk == 'f';                    /* floating point in or out: pe32_callms */
    int n = (int)strlen(sig), nsa = 0, nout = 0, npp = 0, nfiles = 0, slot = 0;
    if (sig[0] == 'V') {                                /* varargs: the argument list itself */
        a[0] = (uint64_t)(uintptr_t)(st + 1);
        n = 0;
    }
    int raw = sig[0] == 'R';                           /* vulkan32.c: the arguments' address, and their slots */
    if (raw) {
        n = 0;
        slot = atoi(sig + 1);
    }
    for (int k = 0; k < n && k < 14; k++) {
        uint32_t v = st[1 + slot++];
        switch (sig[k]) {
        case 'i': case 'h': a[k] = (uint64_t)(int64_t)(int32_t)v; break;
        case 'q': a[k] = v | (uint64_t)st[1 + slot++] << 32; break;   /* 64 bits by value: two slots */
        case 'd': a[k] = v | (uint64_t)st[1 + slot++] << 32; fp = 1; break;   /* a double's bits */
        case 'f': a[k] = v; fp = 1; break;                             /* a float's, in the low half */
        case 'S':
            a[k] = (uint64_t)(uintptr_t)crt32_file64(v);
            if (nfiles < 2) files[nfiles++] = v;
            break;
        case 'P':
            if (v && npp < 4) {
                pp32[npp] = (uint32_t *)(uintptr_t)v;
                pp64[npp] = *pp32[npp];
                a[k] = (uint64_t)(uintptr_t)&pp64[npp++];
            } else a[k] = v;
            break;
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
        case 'O':                                           /* Internal, InternalHigh, Offset, OffsetHigh, hEvent */
            if (v && !ov32) {
                ov32 = (uint32_t *)(uintptr_t)v;
                ov64 = (typeof(ov64)){ ov32[0], ov32[1], ov32[2], ov32[3], (uint64_t)(int64_t)(int32_t)ov32[4] };
                a[k] = (uint64_t)(uintptr_t)&ov64;
            } else a[k] = 0;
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
    /* the C runtime's errno: the program's copy is the one that counts (it may set it itself) */
    uint32_t *errno32 = im->cdecl ? crt32_errno_cell() : NULL;
    if (errno32) *crt__errno() = (int)*errno32;
    uint64_t xmm0 = 0, r = raw ? ((uint64_t (*)(const uint32_t *))im->fn)(st + 1) :
        fp ? pe32_callms(im->fn, a, &xmm0) :
        ((fn12)im->fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
    if (errno32) *errno32 = (uint32_t)*crt__errno();
    for (int k = 0; k < nout; k++) *out32[k] = (uint32_t)out64[k];
    for (int k = 0; k < npp; k++) *pp32[k] = (uint32_t)pp64[k];
    for (int k = 0; k < nfiles; k++) crt32_file_sync(files[k]);
    switch (rk) {
    case 'd': case 'f': {                               /* to st(0), by the dispatcher on the way back */
        double d;
        if (rk == 'f') {
            float f;
            memcpy(&f, &xmm0, 4);
            d = f;
        } else memcpy(&d, &xmm0, 8);
        memcpy(vars + V_FVAL, &d, 8);
        vars[V_FRET] = 1;
        break;
    }
    case 'z': case 'w': case 'T':                       /* kept by the function: a copy below 4 GiB */
        if (r >> 32) {
            size_t len = rk == 'T' ? 36 : rk == 'z' ? strlen((const char *)(uintptr_t)r) + 1 :
                         2 * (wlen((const WCHAR *)(uintptr_t)r) + 1);
            r = crt32_low_copy(im->fn, (const void *)(uintptr_t)r, len);
        }
        break;
    case 'Z': case 'W':                                 /* allocated by the function: to the 32-bit heap */
        if (r >> 32) {
            void *p = (void *)(uintptr_t)r;
            size_t len = rk == 'Z' ? strlen(p) + 1 : 2 * (wlen(p) + 1);
            void *c = h32_alloc(len, 0);
            if (c) memcpy(c, p, len);
            ((void (WINAPI *)(void *))w64_export_fn("ucrtbase", "free"))(p);   /* winrun's 64-bit free */
            r = (uint32_t)(uintptr_t)c;
        }
        break;
    case 'S': r = crt32_file32((void *)(uintptr_t)r); break;
    }
    if (ov32) {
        ov32[0] = (uint32_t)ov64.internal;
        ov32[1] = (uint32_t)ov64.internal_high;
    }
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
    cur_fcw = outer_fcw;
    *(uint32_t *)(vars + V_CUR) = outer_cur;
    *(uint32_t *)(vars + V_EAX) = (uint32_t)r;
    *(uint32_t *)(vars + V_EDX) = (uint32_t)(r >> 32);   /* edx:eax for a 64-bit result; scratch otherwise */
    /* past the return address, and for stdcall the arguments */
    *(uint32_t *)(vars + V_ESP) = (uint32_t)(esp32 + 4 + (im->cdecl ? 0 : 4u * (uint32_t)slot));
    *(uint32_t *)(vars + V_BACK) = st[0];                                     /* back to the caller */
}

static uint8_t *emit32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static uint32_t stub(int i);
static void batch_of(int i);
static uint32_t stub_batch(int i);
#define STUB_FLOATS (1u << 24)  /* (in batch) its arguments are floats alone, at most four */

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
        0x41, 0x89, 0x5e, V_EBX, 0x41, 0x89, 0x76, V_ESI,               /* mov [r14+ebx],ebx; [r14+esi],esi */
        0x41, 0x89, 0x7e, V_EDI, 0x41, 0x89, 0x6e, V_EBP,               /* mov [r14+edi],edi; [r14+ebp],ebp */
        0x49, 0x8b, 0x66, V_STACK64,                                    /* mov rsp,[r14+stack64] */
        0x57, 0x56,                                                     /* push rdi; push rsi */
        /* the program's x87 control word at [stack64-32] (a 32-bit program
         * may lower the precision, as Direct3D 9 does); winrun's own code
         * runs with Linux's, 64-bit precision for long double */
        0x48, 0x83, 0xec, 0x10,                                         /* sub rsp,16 */
        0xd9, 0x3c, 0x24,                                               /* fnstcw [rsp] */
        0x66, 0xc7, 0x44, 0x24, 0x02, 0x7f, 0x03,                       /* mov word [rsp+2],0x37f */
        0xd9, 0x6c, 0x24, 0x02,                                         /* fldcw [rsp+2] */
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
        /* the result in st(0) first, loaded at full precision (an emulator
         * may round a load to the precision the control word says) */
        0x41, 0x80, 0xbe, V_FRET, 0, 0, 0, 0,                           /* cmp byte [r14+fret],0 */
        0x74, 0x0f,                                                     /* je past the next two */
        0x41, 0xdd, 0x86, V_FVAL, 0, 0, 0,                              /* fld qword [r14+fval]: st(0) */
        0x41, 0xc6, 0x86, V_FRET, 0, 0, 0, 0,                           /* mov byte [r14+fret],0 */
        0xd9, 0x2c, 0x24,                                               /* fldcw [rsp]: the program's */
        0x48, 0x83, 0xc4, 0x10,                                         /* add rsp,16 */
        0x5e, 0x5f,                                                     /* pop rsi; pop rdi */
        0x41, 0x8b, 0x46, V_EAX,                                        /* mov eax,[r14+eax] */
        0x41, 0x8b, 0x56, V_EDX,                                        /* mov edx,[r14+edx] */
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
    if (nimports < MAX_IMPORTS) {
        /* what KiUserExceptionDispatcher calls (pe32_fault_c) */
        imports[nimports] = (struct import32){ "ntdll.dll", "KiUserExceptionDispatcher", (void *)seh32_dispatch_import,
                                               "pp", 0 };
        seh_idx = nimports++;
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
    build_batch();
    for (int i = 0; i < nimports; i++)
        stub(i);
}

/* import i's stub: mov eax, i; jmp far [dispatcher] (or stub_batch's) */
static uint32_t stub(int i)
{
    batch_of(i);
    if (batch[i]) return stub_batch(i);
    uint8_t *p = low + LOW_STUB + 16 * i;
    *p++ = 0xb8; p = emit32(p, (uint32_t)i);
    *p++ = 0xff; *p++ = 0x2d; emit32(p, (uint32_t)(uintptr_t)low + LOW_VARS + V_DISP);
    return (uint32_t)(uintptr_t)(low + LOW_STUB + 16 * i);
}

/* ---- calls kept for later: the ring ----
 *
 * Each crossing into winrun costs two mode switches and the call layer's
 * work, around a hundred nanoseconds, which an OpenGL game in immediate
 * mode pays three or four times a vertex.  So a call gl32_batch says may
 * wait does not cross: its stub (stub_batch) is 32-bit code that copies
 * the import's number and its arguments (and the array a vector call
 * points to) into the thread's ring and returns.  Every call that does
 * cross, from any DLL, first makes the calls in the ring, in their order
 * (ring_flush), and so does the return from a callback; a full ring
 * crosses with the call that did not fit.  A thread's ring is made at its
 * first such call that crosses, below 4 GiB on pages of its own: three
 * words (where the next call goes, the end, the start), then the calls,
 * each its number and its argument words. */
#define RING_BYTES 0x10000
#define RING_MAP (RING_BYTES + 0x1000)  /* the three words, the calls and the slack, in whole pages */

static void ring_new(uint8_t *vars)
{
    /* pages of its own: not beside 32-bit code (the helpers in the 32-bit
     * heap), which writes so near would make the CPU, or QEMU, throw away
     * what it made of that code; and 16 bytes more, which ring_flush
     * reads of a float call */
    uint32_t *r = (uint32_t *)map_low(0x58000000, RING_MAP);
    if (!r) return;                                     /* the calls just cross */
    uint32_t start = (uint32_t)(uintptr_t)(r + 3);
    r[0] = start, r[1] = start + RING_BYTES, r[2] = start;
    *(uint32_t *)(vars + V_RING) = (uint32_t)(uintptr_t)r;
}

static void ring_free(uint8_t *vars)
{
    uint32_t r = *(uint32_t *)(vars + V_RING);
    *(uint32_t *)(vars + V_RING) = 0;
    if (r) munmap((void *)(uintptr_t)r, RING_MAP);
}

typedef void (__attribute__((ms_abi)) *fn4f)(float, float, float, float);

static void ring_flush(uint8_t *vars)
{
    uint32_t *r = (uint32_t *)(uintptr_t)*(uint32_t *)(vars + V_RING);
    if (!r || r[0] == r[2]) return;
    const uint8_t *p = (const uint8_t *)(uintptr_t)r[2], *e = (const uint8_t *)(uintptr_t)r[0];
    r[0] = r[2];            /* nothing the calls do runs 32-bit code: nothing is added while they are made */
    while (p < e) {
        uint32_t idx = *(const uint32_t *)p, b = batch[idx];
        const struct import32 *im = &imports[idx];
        const uint32_t *w = (const uint32_t *)(p + 4);
        p += 4 + (b >> 8 & 0xff);
        const char *sig = im->sig;
        if (b & STUB_FLOATS) {                  /* floats only, at most four: glVertex3f, glColor4f... */
            float f[4];
            memcpy(f, w, 16);                           /* (what follows the call's words is the ring's) */
            ((fn4f)im->fn)(f[0], f[1], f[2], f[3]);
            continue;
        }
        uint64_t a[14] = { 0 };
        int fp = 0, s = 0;
        for (int k = 0; sig[k] && k < 14; k++) {
            uint32_t v = w[s++];
            switch (sig[k]) {
            case 'i': a[k] = (uint64_t)(int64_t)(int32_t)v; break;
            case 'f': a[k] = v; fp = 1; break;
            case 'd': a[k] = v | (uint64_t)w[s++] << 32; fp = 1; break;
            case 'p': a[k] = (uint64_t)(uintptr_t)(w + (b & 0xff)); break;   /* the array's copy */
            default: a[k] = v; break;
            }
        }
        uint64_t x0;
        if (fp) pe32_callms(im->fn, a, &x0);
        else ((fn12)im->fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
    }
}

/* The entry of the stubs of a call whose array's size its pname gives
 * (glLightfv, glTexParameteriv, glTexGendv...: gl32_batch), at p, past
 * build_batch's code, and the tables it looks in (gl32_pnames), after it.
 * Entered as build_batch's code is, with ecx's top bits the table: the
 * pname (the argument before the array, the last) is looked for in it;
 * found, its bytes go into ecx as a fixed size's would and on into
 * build_batch's code; not found (a wrong pname), the call crosses, so
 * that its error comes in its place. */
static uint8_t *batch_pname;

static uint8_t *build_batch_pname(uint8_t *p)
{
    uint8_t *tables = (uint8_t *)(((uintptr_t)p + 96 + 3) & ~(uintptr_t)3);   /* past the code below */
    uint32_t *where = (uint32_t *)(uintptr_t)tables, *t = where + GL32_PNAME_TABLES;
    uint32_t *end = (uint32_t *)(uintptr_t)(low + LOW_SIZE);
    where[0] = 0;
    for (unsigned k = 1; k < GL32_PNAME_TABLES; k++) {
        where[k] = (uint32_t)(uintptr_t)t;
        t += gl32_pnames(k, t, (int)(end - t));         /* (an empty one, just its 0, past the last) */
    }
    batch_pname = p;
    uint8_t *jz_miss, *je_hit, *loop;
    static const uint8_t c1[] = {
        0x0f, 0xb6, 0xd1,                       /* movzx edx,cl: the argument words */
        0x8b, 0x54, 0x94, 0xfc,                 /* mov edx,[esp+edx*4-4]: the pname, before the array */
        0x56,                                   /* push esi */
        0x89, 0xce,                             /* mov esi,ecx */
        0xc1, 0xee, GL32_PNAME_SHIFT,           /* shr esi,25: the table */
        0x8b, 0x34, 0xb5,                       /* mov esi,[esi*4+where] */
    };
    memcpy(p, c1, sizeof c1); p += sizeof c1;
    p = emit32(p, (uint32_t)(uintptr_t)where);
    loop = p;
    *p++ = 0x83; *p++ = 0x3e; *p++ = 0x00;                                 /* cmp dword [esi],0: the end? */
    *p++ = 0x74; jz_miss = p++;                                            /* je miss */
    *p++ = 0x3b; *p++ = 0x16;                                              /* cmp edx,[esi] */
    *p++ = 0x74; je_hit = p++;                                             /* je hit */
    *p++ = 0x83; *p++ = 0xc6; *p++ = 0x08;                                 /* add esi,8 */
    *p++ = 0xeb; *p = (uint8_t)(loop - (p + 1)); p++;                      /* jmp loop */
    *je_hit = (uint8_t)(p - je_hit - 1);
    static const uint8_t c2[] = {
        0x8b, 0x56, 0x04,                       /* hit: mov edx,[esi+4]: the array's bytes */
        0xc1, 0xe2, 0x10,                       /* shl edx,16 */
        0x81, 0xe1, 0xff, 0xff, 0x00, 0x00,     /* and ecx,0xffff: the words and the room, no table */
        0x09, 0xd1,                             /* or ecx,edx */
        0x5e,                                   /* pop esi */
        0xe9,                                   /* jmp build_batch's code */
    };
    memcpy(p, c2, sizeof c2); p += sizeof c2;
    p = emit32(p, (uint32_t)((low + LOW_BATCH) - (p + 4)));
    *jz_miss = (uint8_t)(p - jz_miss - 1);
    *p++ = 0x5e;                                                           /* miss: pop esi */
    *p++ = 0xff; *p++ = 0x2d; p = emit32(p, (uint32_t)(uintptr_t)low + LOW_VARS + V_DISP);   /* jmp far [dispatcher] */
    if (p > tables || (uint8_t *)t > low + LOW_SIZE)
        w64_die("32비트 전환 코드가 너무 깁니다", "the 32-bit batching code is too long");
    return (uint8_t *)t;
}

/* The code the batched stubs share (at LOW_BATCH), entered with eax the
 * import's number, ecx how its call is kept (gl32_batch: the argument
 * words, the bytes it takes in the ring, the array's bytes) and the
 * program's stack as at the call.  Without a ring, or with no room in it,
 * it goes on as an ordinary stub does: into the dispatcher. */
static void build_batch(void)
{
    uint8_t *p = low + LOW_BATCH, *jz_slow, *ja_full, *jecxz;
    *p++ = 0x64; *p++ = 0x8b; *p++ = 0x15; p = emit32(p, 0x18);            /* mov edx,fs:[0x18]: the TEB */
    *p++ = 0x8b; *p++ = 0x92; p = emit32(p, TB_VARS + V_RING);              /* mov edx,[edx+vars+ring] */
    *p++ = 0x85; *p++ = 0xd2;                                              /* test edx,edx */
    *p++ = 0x74; jz_slow = p++;                                            /* jz slow */
    static const uint8_t b1[] = {
        0x56, 0x57, 0x51,                       /* push esi; push edi; push ecx */
        0x8b, 0x3a,                             /* mov edi,[edx]: where the call goes */
        0x0f, 0xb6, 0xf5,                       /* movzx esi,ch: its bytes */
        0x8d, 0x74, 0x37, 0x04,                 /* lea esi,[edi+esi+4]: where the next one would */
        0x3b, 0x72, 0x04,                       /* cmp esi,[edx+4]: past the end? */
    };
    memcpy(p, b1, sizeof b1); p += sizeof b1;
    *p++ = 0x77; ja_full = p++;                                            /* ja full */
    static const uint8_t b2[] = {
        0xab,                                   /* stosd: the number */
        0x56,                                   /* push esi */
        0x8d, 0x74, 0x24, 0x14,                 /* lea esi,[esp+20]: the arguments */
        0x0f, 0xb6, 0xc9,                       /* movzx ecx,cl */
        0xf3, 0xa5,                             /* rep movsd: their words */
        0x8b, 0x4c, 0x24, 0x04,                 /* mov ecx,[esp+4] */
        0xc1, 0xe9, 0x10,                       /* shr ecx,16: the array's bytes */
    };
    memcpy(p, b2, sizeof b2); p += sizeof b2;
    *p++ = 0xe3; jecxz = p++;                                              /* jecxz kept */
    static const uint8_t b3[] = {
        0x8b, 0x76, 0xfc,                       /* mov esi,[esi-4]: the last argument, the array */
        0xf3, 0xa4,                             /* rep movsb */
    };
    memcpy(p, b3, sizeof b3); p += sizeof b3;
    *jecxz = (uint8_t)(p - jecxz - 1);
    static const uint8_t b4[] = {
        0x58, 0x89, 0x02,                       /* kept: pop eax; mov [edx],eax */
        0x59, 0x5f, 0x5e,                       /* pop ecx; pop edi; pop esi */
        0x0f, 0xb6, 0xc9,                       /* movzx ecx,cl */
        0x5a,                                   /* pop edx: the return address */
        0x8d, 0x24, 0x8c,                       /* lea esp,[esp+ecx*4]: past the arguments (stdcall) */
        0xff, 0xe2,                             /* jmp edx */
    };
    memcpy(p, b4, sizeof b4); p += sizeof b4;
    *ja_full = (uint8_t)(p - ja_full - 1);
    *p++ = 0x59; *p++ = 0x5f; *p++ = 0x5e;                                 /* full: pop ecx; pop edi; pop esi */
    *jz_slow = (uint8_t)(p - jz_slow - 1);
    *p++ = 0xff; *p++ = 0x2d; p = emit32(p, (uint32_t)(uintptr_t)low + LOW_VARS + V_DISP);   /* slow: jmp far [dispatcher] */
    p = build_batch_pname(p);
    if (p > low + LOW_SIZE) w64_die("32비트 전환 코드가 너무 깁니다", "the 32-bit batching code is too long");
}

/* import i's stub when its calls may wait: mov eax,i; mov ecx,how; jmp
 * build_batch's code (or build_batch_pname's, for a pname's table) */
static uint32_t stub_batch(int i)
{
    uint8_t *p = low + LOW_STUB + 16 * i;
    uint32_t how = batch[i] & ~STUB_FLOATS;
    *p++ = 0xb8; p = emit32(p, (uint32_t)i);
    *p++ = 0xb9; p = emit32(p, how);
    *p++ = 0xe9; emit32(p, (uint32_t)((how >> GL32_PNAME_SHIFT ? batch_pname : low + LOW_BATCH) - (p + 4)));
    return (uint32_t)(uintptr_t)(low + LOW_STUB + 16 * i);
}

/* whether import i's calls may wait (gl32_batch), and whether they are
 * floats alone, made by ring_flush without the signature */
static void batch_of(int i)
{
    const struct import32 *im = &imports[i];
    static int off = -1;                /* WINRUN_GL32_NOBATCH=1: every call crosses (to compare) */
    if (off < 0) off = getenv("WINRUN_GL32_NOBATCH") != NULL;
    batch[i] = im->fn && im->sig && !off ? gl32_batch(im->name, im->sig) : 0;
    if (batch[i] && strlen(im->sig) <= 4 && !im->sig[strspn(im->sig, "f")]) batch[i] |= STUB_FLOATS;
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
/* back in winrun's own code for good (a 32-bit thread has ended): Linux's x87 control word */
static void reset_fcw(void)
{
    static const uint16_t cw64 = 0x37f;
    __asm__ volatile("fldcw %0" : : "m"(cw64));
}

static _Noreturn void enter32(uint8_t *vars)
{
    void *pv = vars;
    static const uint16_t cw32 = 0x27f;                /* Windows' x87 default: 53-bit precision */
    __asm__ volatile("fldcw %0" : : "m"(cw32));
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
    int rec = ncb < NCB ? ncb++ : -1;
    if (rec >= 0) cbstack[rec] = (struct cbrec){ cur, old_stack64, old_rsp, old_cont };
    uint32_t *teb = (uint32_t *)(vars - TB_VARS);
    teb[0x34 / 4] = w64_teb()->last_error;
    *(uint32_t *)(vars + V_CUR) = esp;
    *(uint32_t *)(vars + V_CBGO) = fn;
    *(uint64_t *)(vars + V_CBESP) = esp;
    uint32_t r;
    void *pv = vars;
    /* the callback runs with the program's x87 control word, and what it
     * sets stays the program's */
    uint16_t *fcw = pe32_fcw(), cw64 = 0x37f;
    __asm__ volatile("fldcw %0" : : "m"(*fcw));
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
    __asm__ volatile("fnstcw %0\n\tfldcw %1" : "=m"(*fcw) : "m"(cw64));
    vars = pv;
    w64_teb()->last_error = teb[0x34 / 4];
    if (rec >= 0) ncb = rec;
    *(uint64_t *)(vars + V_STACK64) = old_stack64;
    *(uint64_t *)(vars + V_CBRSP) = old_rsp;
    *(uint64_t *)(vars + V_CBCONT) = old_cont;
    *(uint32_t *)(vars + V_CUR) = cur;
    ring_flush(vars);                   /* what the callback kept for later: before winrun goes on */
    return r;
}

/* ---- structured exceptions (32-bit) ----
 *
 * A 32-bit Windows program's exception handlers are a chain of frames
 * on its stack that fs:[0] heads (each: the next frame, the handler).
 * An exception, raised with RaiseException or a fault of the CPU, goes
 * first to the vectored handlers, then to each frame's handler, innermost
 * first, until one handles it (and goes on in its own frame, never
 * coming back) or says to go on where it happened.
 *
 * A fault arrives as a signal while the CPU runs 32-bit code.  The
 * signal handler (pe32_fault_entry, below) puts the exception record and
 * the 32-bit CONTEXT on the program's stack and returns into
 * KiUserExceptionDispatcher, a 32-bit stub that calls into winrun like
 * any import; the walk of the chain is done there, outside the signal,
 * and calls the handlers with call32.  To go on where the context says,
 * the stub's other half loads the context's registers and jumps.
 *
 * The C runtime's handlers for __try (_except_handler3, and
 * _except_handler4_common of Visual C++ 2005 and later) are winrun's:
 * they run the program's filters and __finally blocks with ebp set to
 * the function's frame, as the compiler expects, and jump to the
 * __except block with the frame's own esp. */

struct rec32 {
    uint32_t code, flags, record, address, nparams, info[15];
};

#define CTX32_SIZE 0x2cc
#define C32_EDI 0x9c
#define C32_ESI 0xa0
#define C32_EBX 0xa4
#define C32_EDX 0xa8
#define C32_ECX 0xac
#define C32_EAX 0xb0
#define C32_EBP 0xb4
#define C32_EIP 0xb8
#define C32_CS 0xbc
#define C32_EFL 0xc0
#define C32_ESP 0xc4
#define C32_SS 0xc8
#define C32_EXT 0xcc

#define EH_NONCONTINUABLE 1
#define EH_UNWINDING 2
#define EH_EXIT_UNWIND 4
#define EH_STACK_INVALID 8

WINAPI _Noreturn void k32_ExitProcess(UINT code);
void w64_console_restore(void);

static uint8_t *sehnat;         /* the 32-bit helpers */
#define SN_KIUED 0x00           /* KiUserExceptionDispatcher: [esp+4] the record, [esp+8] the context */
#define SN_RESTORE 0x40         /* go on from the context at [esp+4] */
#define SN_CALLEBP 0xa0         /* call [esp+4] with ebp = [esp+8], keeping the other registers */
#define SN_CXXFH 0x100          /* __CxxFrameHandler3 (cxxfh_thunk) */
#define SN_THIS0 0x120          /* call [esp+4] with ecx = [esp+8] */
#define SN_THIS1 0x130          /* the same with one argument, [esp+12] */
#define SN_TPCALL 0x180         /* a thread pool callback: [esp+4] the block (run32_here) */

uint16_t pe32_sel32;            /* for the signal handler's entry */
uint8_t pe32_fsgsbase;

static uint32_t *u32(uint64_t a) { return (uint32_t *)(uintptr_t)(uint32_t)a; }
static uint32_t p32a(const void *p) { return (uint32_t)(uintptr_t)p; }

/* room on the program's stack below what is in use, for the length of this call into winrun */
static void *stack32_alloc(uint32_t n)
{
    uint8_t *vars = cur_vars;
    uint32_t cur = *(uint32_t *)(vars + V_CUR);
    cur = (cur - n) & ~15u;
    *(uint32_t *)(vars + V_CUR) = cur;
    memset((void *)(uintptr_t)cur, 0, n);
    return (void *)(uintptr_t)cur;
}

static void ctx32_set(uint8_t *ctx, int off, uint32_t v) { memcpy(ctx + off, &v, 4); }
static uint32_t ctx32_get(const uint8_t *ctx, int off) { uint32_t v; memcpy(&v, ctx + off, 4); return v; }

/* The context of the program at its call into winrun: going on means
 * returning from the call (pop: the stdcall arguments' bytes). */
static uint8_t *ctx32_of_call(uint32_t pop)
{
    uint8_t *vars = cur_vars;
    uint32_t esp32 = *(uint32_t *)(vars + V_CUR);
    uint8_t *ctx = stack32_alloc(CTX32_SIZE);
    ctx32_set(ctx, 0, 0x1003f);                          /* CONTEXT_i386 | everything */
    ctx32_set(ctx, C32_EBX, *(uint32_t *)(vars + V_EBX));
    ctx32_set(ctx, C32_ESI, *(uint32_t *)(vars + V_ESI));
    ctx32_set(ctx, C32_EDI, *(uint32_t *)(vars + V_EDI));
    ctx32_set(ctx, C32_EBP, *(uint32_t *)(vars + V_EBP));
    ctx32_set(ctx, C32_EIP, *u32(esp32));
    ctx32_set(ctx, C32_ESP, esp32 + 4 + pop);
    ctx32_set(ctx, C32_CS, sel32);
    ctx32_set(ctx, C32_EFL, 0x202);
    return ctx;
}

/* Go on in 32-bit code from a context; never returns.  The callbacks
 * whose 32-bit frames lie below the context's esp are over: their
 * 64-bit stack is given back now, and the next call into winrun starts
 * where the outermost of them was called from. */
static _Noreturn void seh32_jump(const uint8_t *ctx)
{
    uint8_t *vars = cur_vars;
    uint8_t *jc = vars + V_JUMPCTX;
    if (ctx != jc) memcpy(jc, ctx, CTX32_SIZE);
    uint32_t target = ctx32_get(jc, C32_ESP);
    abandoned_callbacks(vars, target);
    /* the restore stub's argument, below everything in use */
    uint32_t cur = *(uint32_t *)(vars + V_CUR);
    if (target < cur) cur = target;
    uint32_t esp = ((cur - 64) & ~15u) - 8;
    uint32_t *st = (uint32_t *)(uintptr_t)esp;
    st[0] = 0;
    st[1] = p32a(jc);
    *(uint32_t *)(vars + V_CBGO) = p32a(sehnat + SN_RESTORE);
    *(uint64_t *)(vars + V_CBESP) = esp;
    uint32_t *teb = (uint32_t *)(vars - TB_VARS);
    teb[0x34 / 4] = w64_teb()->last_error;
    __asm__ volatile("fldcw %0" : : "m"(*pe32_fcw()));  /* the program's x87 control word */
    void *pv = vars;
    if (fsgsbase)
        __asm__ volatile(
            "mov 64(%%rdi), %%rax\n\t"
            "wrfsbase %%rax\n\t"
            "mov 104(%%rdi), %%rsp\n\t"
            ".byte 0xff, 0x6f, 0x60\n\t"            /* jmp far [rdi+96] */
            : "+D"(pv) : : "rax", "memory");
    else
        __asm__ volatile(
            "mov %%rdi, %%r12\n\t"
            "mov $158, %%eax\n\t"
            "mov $0x1002, %%edi\n\t"
            "mov 64(%%r12), %%rsi\n\t"
            "syscall\n\t"
            "mov 104(%%r12), %%rsp\n\t"
            ".byte 0x41, 0xff, 0x6c, 0x24, 0x60\n\t"  /* jmp far [r12+96] */
            : "+D"(pv) : : "rax", "rcx", "rsi", "r11", "r12", "memory");
    __builtin_unreachable();
}

static uint32_t call_ebp(uint32_t fn, uint32_t ebp)
{
    uint32_t args[2] = { fn, ebp };
    return call32(p32a(sehnat + SN_CALLEBP), args, 2);
}

/* the vectored handlers and the unhandled-exception filter of 32-bit code */
static uint32_t vec32[32];
static int nvec32;
static pthread_mutex_t vec32_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t filter32;

static uint32_t W k32_AddVectoredExceptionHandler32(uint64_t first, uint64_t fn)
{
    pthread_mutex_lock(&vec32_lock);
    uint32_t r = 0;
    if (nvec32 < 32) {
        if (first) {
            memmove(vec32 + 1, vec32, sizeof vec32[0] * (size_t)nvec32);
            vec32[0] = (uint32_t)fn;
        } else vec32[nvec32] = (uint32_t)fn;
        nvec32++;
        r = (uint32_t)fn;               /* the handle: the function itself */
    }
    pthread_mutex_unlock(&vec32_lock);
    return r;
}

static uint32_t W k32_RemoveVectoredExceptionHandler32(uint64_t h)
{
    pthread_mutex_lock(&vec32_lock);
    int found = 0;
    for (int i = 0; i < nvec32 && !found; i++) {
        if (vec32[i] == (uint32_t)h) {
            memmove(vec32 + i, vec32 + i + 1, sizeof vec32[0] * (size_t)(nvec32 - i - 1));
            nvec32--;
            found = 1;
        }
    }
    pthread_mutex_unlock(&vec32_lock);
    return (uint32_t)found;
}

static uint32_t W k32_SetUnhandledExceptionFilter32(uint64_t f)
{
    return __atomic_exchange_n(&filter32, (uint32_t)f, __ATOMIC_SEQ_CST);
}

static uint32_t W k32_UnhandledExceptionFilter32(uint64_t ep) { return 0; }      /* EXCEPTION_CONTINUE_SEARCH */

static const char *exception_name32(uint32_t code)
{
    switch (code) {
    case 0xC0000005: return "접근 위반";
    case 0xC0000094: return "정수를 0으로 나눔";
    case 0xC0000095: return "정수 넘침";
    case 0xC000001D: return "잘못된 명령";
    case 0xC00000FD: return "스택 넘침";
    case 0x80000003: return "중단점";
    case 0xE06D7363: return "C++ 예외";
    case 0xC0000025: return "계속할 수 없는 예외";
    default: return (code & 0xC0000000u) == 0xC0000000u ? "오류" : "예외";
    }
}

/* nothing handled it: the filter, then the report, and the end */
static void unhandled32(struct rec32 *rec, uint8_t *ctx)
{
    uint32_t f = __atomic_load_n(&filter32, __ATOMIC_SEQ_CST);
    if (f) {
        uint32_t *ep = stack32_alloc(8);
        ep[0] = p32a(rec);
        ep[1] = p32a(ctx);
        uint32_t arg = p32a(ep);
        int32_t r = (int32_t)call32(f, &arg, 1);
        if (r == -1) return;            /* EXCEPTION_CONTINUE_EXECUTION */
        if (r == 1) k32_ExitProcess(rec->code);
    }
    char at[64];
    if (rec->address >= image32 && rec->address - image32 < 0x10000000u)
        snprintf(at, sizeof at, "%s+0x%x", strrchr(exe_path, '/') ? strrchr(exe_path, '/') + 1 : exe_path,
                 rec->address - image32);
    else
        snprintf(at, sizeof at, "0x%08x", rec->address);
    char msg[300];
    if (rec->code == 0xC0000005 && rec->nparams >= 2)
        snprintf(msg, sizeof msg, "winrun: 처리되지 않은 예외 0x%08X (%s: 0x%x %s) 위치 %s\n", rec->code,
                 exception_name32(rec->code), rec->info[1], rec->info[0] == 1 ? "쓰기" : rec->info[0] == 8 ? "실행" : "읽기", at);
    else
        snprintf(msg, sizeof msg, "winrun: 처리되지 않은 예외 0x%08X (%s) 위치 %s\n", rec->code, exception_name32(rec->code), at);
    fputs(msg, stderr);
    fflush(stderr);
    crash_file32(msg, rec, ctx);
    if (getenv("WINRUN_VERBOSE"))
        fprintf(stderr, "  eax=%x ebx=%x ecx=%x edx=%x esi=%x edi=%x ebp=%x esp=%x eip=%x\n", ctx32_get(ctx, C32_EAX),
                ctx32_get(ctx, C32_EBX), ctx32_get(ctx, C32_ECX), ctx32_get(ctx, C32_EDX), ctx32_get(ctx, C32_ESI),
                ctx32_get(ctx, C32_EDI), ctx32_get(ctx, C32_EBP), ctx32_get(ctx, C32_ESP), ctx32_get(ctx, C32_EIP));
    fflush(stderr);
    w64_console_restore();
    _exit(rec->code == 0xE06D7363 ? 3 : rec->code & 0xff ? (int)(rec->code & 0xff) : 1);
}

/* is a frame of the chain where a frame may be: on the thread's stack, aligned */
static int frame_ok(uint32_t frame)
{
    uint32_t *teb = (uint32_t *)(cur_vars - TB_VARS);
    return frame >= teb[2] && frame + 8 <= teb[1] && !(frame & 3);
}

/* the dispatch: returns when the exception was dismissed (go on from ctx) */
static void seh32_dispatch(struct rec32 *rec, uint8_t *ctx)
{
    uint32_t *ep = stack32_alloc(8);
    ep[0] = p32a(rec);
    ep[1] = p32a(ctx);
    uint32_t v[32];
    pthread_mutex_lock(&vec32_lock);
    int nv = nvec32;
    memcpy(v, vec32, sizeof v);
    pthread_mutex_unlock(&vec32_lock);
    for (int i = 0; i < nv; i++) {
        uint32_t arg = p32a(ep);
        if ((int32_t)call32(v[i], &arg, 1) == -1) return;  /* EXCEPTION_CONTINUE_EXECUTION */
    }
    uint32_t *teb = (uint32_t *)(cur_vars - TB_VARS);
    uint32_t *dc = stack32_alloc(16);
    for (uint32_t frame = teb[0]; frame != 0xffffffffu;) {
        if (!frame_ok(frame)) {
            rec->flags |= EH_STACK_INVALID;
            break;
        }
        uint32_t *fr = u32(frame);
        uint32_t args[4] = { p32a(rec), frame, p32a(ctx), p32a(dc) };
        uint32_t r = call32(fr[1], args, 4);
        if (r == 0) {                                       /* ExceptionContinueExecution */
            if (!(rec->flags & EH_NONCONTINUABLE)) return;
            struct rec32 *nr = stack32_alloc(sizeof *nr);
            nr->code = 0xC0000025;                         /* STATUS_NONCONTINUABLE_EXCEPTION */
            nr->flags = EH_NONCONTINUABLE;
            nr->record = p32a(rec);
            nr->address = rec->address;
            rec = nr;
            ep[0] = p32a(rec);
        }
        frame = fr[0];
    }
    unhandled32(rec, ctx);
}

/* the imported name of the dispatch, which KiUserExceptionDispatcher calls (stdcall) */
static uint32_t W seh32_dispatch_import(uint64_t rec, uint64_t ctx)
{
    seh32_dispatch((struct rec32 *)(uintptr_t)(uint32_t)rec, (uint8_t *)(uintptr_t)(uint32_t)ctx);
    return 0;
}

/* Unwind the frames above `target` (all, when it is 0): each handler is
 * called with EH_UNWINDING to run its __finally blocks and destructors,
 * and the frame leaves the chain. */
static void unwind32(uint32_t target, struct rec32 *rec, uint8_t *ctx)
{
    uint32_t *teb = (uint32_t *)(cur_vars - TB_VARS);
    if (!rec) {
        rec = stack32_alloc(sizeof *rec);
        rec->code = 0xC0000027;                            /* STATUS_UNWIND */
    }
    rec->flags |= EH_UNWINDING | (target ? 0 : EH_EXIT_UNWIND);
    if (!ctx) ctx = ctx32_of_call(0);
    uint32_t *dc = stack32_alloc(16);
    for (uint32_t frame = teb[0]; frame != 0xffffffffu && frame != target;) {
        if (!frame_ok(frame)) break;
        uint32_t *fr = u32(frame);
        uint32_t args[4] = { p32a(rec), frame, p32a(ctx), p32a(dc) };
        call32(fr[1], args, 4);
        teb[0] = fr[0];
        frame = fr[0];
    }
}

static uint32_t W k32_RaiseException32(uint64_t code, uint64_t flags, uint64_t n, uint64_t args)
{
    uint8_t *ctx = ctx32_of_call(16);
    struct rec32 *rec = stack32_alloc(sizeof *rec);
    rec->code = (uint32_t)code;
    rec->flags = (uint32_t)flags & EH_NONCONTINUABLE;
    rec->address = ctx32_get(ctx, C32_EIP);
    rec->nparams = n > 15 ? 15 : (uint32_t)n;
    for (uint32_t i = 0; args && i < rec->nparams; i++) rec->info[i] = u32(args)[i];
    uint32_t eip = ctx32_get(ctx, C32_EIP), esp = ctx32_get(ctx, C32_ESP);
    seh32_dispatch(rec, ctx);
    /* dismissed: back to the caller, or where the handler moved the context */
    if (ctx32_get(ctx, C32_EIP) != eip || ctx32_get(ctx, C32_ESP) != esp) seh32_jump(ctx);
    return ctx32_get(ctx, C32_EAX);
}

static uint32_t W nt_RtlUnwind32(uint64_t target, uint64_t ip, uint64_t rec, uint64_t retval)
{
    uint8_t *ctx = ctx32_of_call(16);
    unwind32((uint32_t)target, rec ? (struct rec32 *)u32(rec) : NULL, ctx);
    if (ip && (uint32_t)ip != ctx32_get(ctx, C32_EIP)) {
        ctx32_set(ctx, C32_EIP, (uint32_t)ip);
        ctx32_set(ctx, C32_EAX, (uint32_t)retval);
        seh32_jump(ctx);
    }
    return (uint32_t)retval;
}

/* ---- the C runtime's handlers for __try ----
 * The frame the function registers: [ebp-0x18] its esp, [ebp-0x14] the
 * EXCEPTION_POINTERS for its filters, [ebp-0x10] the next frame, [ebp-0xc]
 * the handler, [ebp-8] the scope table, [ebp-4] the try level.  Each
 * scope: the enclosing level, the filter (none: a __finally), the
 * handler. */

static uint32_t *scope32(uint32_t table, int eh4, uint32_t level)
{
    return u32(table + (eh4 ? 16 : 0) + 12 * level);
}

/* run the __finally blocks from the frame's level out to `stop` */
static void local_unwind32(uint32_t *fr, uint32_t table, int eh4, uint32_t stop)
{
    uint32_t end = eh4 ? 0xfffffffeu : 0xffffffffu, ebp = p32a(fr) + 16;
    while (fr[3] != end && fr[3] != stop && fr[3] != 0xffffffffu) {
        uint32_t *e = scope32(table, eh4, fr[3]);
        fr[3] = e[0];
        if (!e[1]) call_ebp(e[2], ebp);
    }
}

static uint32_t except_handler32(struct rec32 *rec, uint32_t frame, uint8_t *ctx, uint32_t table, int eh4)
{
    uint32_t *fr = u32(frame);
    uint32_t ebp = frame + 16, end = eh4 ? 0xfffffffeu : 0xffffffffu;
    if (rec->flags & (EH_UNWINDING | EH_EXIT_UNWIND)) {
        local_unwind32(fr, table, eh4, end);
        return 1;                                           /* ExceptionContinueSearch */
    }
    uint32_t *xp = stack32_alloc(8);
    xp[0] = p32a(rec);
    xp[1] = p32a(ctx);
    fr[-1] = p32a(xp);                                       /* [ebp-0x14]: GetExceptionInformation */
    for (uint32_t level = fr[3]; level != end && level != 0xffffffffu;) {
        uint32_t *e = scope32(table, eh4, level);
        if (e[1]) {
            int32_t r = (int32_t)call_ebp(e[1], ebp);
            if (r < 0) return 0;                            /* EXCEPTION_CONTINUE_EXECUTION */
            if (r > 0) {
                /* EXCEPTION_EXECUTE_HANDLER: the frames inside unwind, then this
                 * one's levels inside the handler's, and on to the __except block */
                unwind32(frame, NULL, NULL);
                local_unwind32(fr, table, eh4, level);
                fr[3] = e[0];
                uint8_t *jc = cur_vars + V_JUMPCTX;
                memset(jc, 0, CTX32_SIZE);
                ctx32_set(jc, 0, 0x10007);
                ctx32_set(jc, C32_EBP, ebp);
                ctx32_set(jc, C32_ESP, fr[-2]);             /* [ebp-0x18] */
                ctx32_set(jc, C32_EIP, e[2]);
                ctx32_set(jc, C32_EFL, 0x202);
                seh32_jump(jc);
            }
        }
        level = e[0];
    }
    return 1;
}

static uint32_t W crt_except_handler3(uint64_t rec, uint64_t frame, uint64_t ctx, uint64_t dc)
{
    return except_handler32((struct rec32 *)u32(rec), (uint32_t)frame, (uint8_t *)u32(ctx), u32(frame)[2], 0);
}

/* the scope table is kept XORed with the security cookie */
static uint32_t W crt_except_handler4_common(uint64_t cookie, uint64_t check, uint64_t rec, uint64_t frame,
                                             uint64_t ctx, uint64_t dc)
{
    uint32_t table = u32(frame)[2] ^ (cookie ? *u32(cookie) : 0);
    return except_handler32((struct rec32 *)u32(rec), (uint32_t)frame, (uint8_t *)u32(ctx), table, 1);
}

static uint32_t W crt_global_unwind2(uint64_t frame)
{
    unwind32((uint32_t)frame, NULL, NULL);
    return 0;
}

static uint32_t W crt_local_unwind2(uint64_t frame, uint64_t level)
{
    local_unwind32(u32(frame), u32(frame)[2], 0, (uint32_t)level);
    return 0;
}

static uint32_t W crt_local_unwind4(uint64_t cookie, uint64_t frame, uint64_t level)
{
    local_unwind32(u32(frame), u32(frame)[2] ^ (cookie ? *u32(cookie) : 0), 1, (uint32_t)level);
    return 0;
}

static uint32_t W crt_XcptFilter(uint64_t code, uint64_t ep) { return 0; }  /* EXCEPTION_CONTINUE_SEARCH */

/* ---- setjmp and longjmp (32-bit) ----
 * Visual C++'s x86 jmp_buf (_JUMP_BUFFER): ebp, ebx, edi, esi, esp and
 * eip at the call, the SEH frame fs:[0] then pointed to (Registration)
 * and its try level, a cookie ("VC20") and the function longjmp calls to
 * unwind that frame (the compiler hands it to _setjmp3, with data for it).
 * setjmp runs here: the dispatcher kept the program's registers at its
 * call.  longjmp unwinds the SEH frames above the saved one (their
 * __finally blocks and C++ destructors run), then the saved frame itself
 * down to the saved try level, and goes on after the setjmp call with eax
 * the value (1 for 0). */
#define JB_REG 6
#define JB_LEVEL 7
#define JB_COOKIE 8
#define JB_UNWIND 9
#define JB_DATA 10
#define JB_MAGIC 0x56433230u            /* "VC20" */

static void jb_save(uint32_t *jb, uint32_t esp32)
{
    jb[0] = *(uint32_t *)(cur_vars + V_EBP);
    jb[1] = *(uint32_t *)(cur_vars + V_EBX);
    jb[2] = *(uint32_t *)(cur_vars + V_EDI);
    jb[3] = *(uint32_t *)(cur_vars + V_ESI);
    jb[4] = esp32;                                       /* at the return address, as Visual C++'s own */
    jb[5] = *u32(esp32);
    jb[JB_REG] = ((uint32_t *)(cur_vars - TB_VARS))[0];
    jb[JB_COOKIE] = jb[JB_UNWIND] = 0;
}

/* _setjmp(jmp_buf) */
static uint32_t W crt_setjmp32(uint64_t args)
{
    uint32_t *jb = u32(u32(args)[0]);
    if (!jb) return 0;
    jb_save(jb, (uint32_t)args - 4);
    jb[JB_LEVEL] = jb[JB_REG] == 0xffffffffu ? 0xffffffffu : u32(jb[JB_REG])[3];
    return 0;
}

/* _setjmp3(jmp_buf, count, [unwind function, try level, data...]) */
static uint32_t W crt_setjmp3_32(uint64_t args)
{
    const uint32_t *ap = u32(args);
    uint32_t *jb = u32(ap[0]);
    if (!jb) return 0;
    jb_save(jb, (uint32_t)args - 4);
    jb[JB_COOKIE] = JB_MAGIC;
    int n = (int)ap[1];
    if (jb[JB_REG] == 0xffffffffu) jb[JB_LEVEL] = 0xffffffffu;
    else {
        if (n > 0) jb[JB_UNWIND] = ap[2];
        jb[JB_LEVEL] = n > 1 ? ap[3] : u32(jb[JB_REG])[3];
        for (int i = 0; i < 6 && i < n - 2; i++) jb[JB_DATA + i] = ap[4 + i];
    }
    return 0;
}

static uint32_t W crt_longjmp32(uint64_t jb_, uint64_t val)
{
    uint32_t *jb = u32(jb_), *teb = (uint32_t *)(cur_vars - TB_VARS);
    if (!jb) return 0;
    if (jb[JB_REG]) {
        if (teb[0] != jb[JB_REG]) unwind32(jb[JB_REG], NULL, NULL);
        if (jb[JB_REG] != 0xffffffffu && frame_ok(jb[JB_REG])) {
            if (jb[JB_COOKIE] == JB_MAGIC && jb[JB_UNWIND]) {
                uint32_t arg = p32a(jb);
                call32(jb[JB_UNWIND], &arg, 1);          /* __stdcall (the jmp_buf) */
            } else
                local_unwind32(u32(jb[JB_REG]), u32(jb[JB_REG])[2], 0, jb[JB_LEVEL]);
        }
    }
    uint8_t *jc = cur_vars + V_JUMPCTX;
    memset(jc, 0, CTX32_SIZE);
    ctx32_set(jc, 0, 0x10007);
    ctx32_set(jc, C32_EBP, jb[0]);
    ctx32_set(jc, C32_EBX, jb[1]);
    ctx32_set(jc, C32_EDI, jb[2]);
    ctx32_set(jc, C32_ESI, jb[3]);
    ctx32_set(jc, C32_ESP, jb[4] + 4);                  /* past setjmp's return address */
    ctx32_set(jc, C32_EIP, jb[5]);
    ctx32_set(jc, C32_EAX, (uint32_t)val ? (uint32_t)val : 1);
    ctx32_set(jc, C32_EFL, 0x202);
    seh32_jump(jc);
}

/* GetThreadContext: the calling thread's registers at the call (another
 * thread's are not to be had: it would have to be stopped in 32-bit code) */
WINAPI DWORD k32_GetThreadId(HANDLE h);
WINAPI DWORD k32_GetCurrentThreadId(void);

static uint32_t W k32_GetThreadContext32(uint64_t h, uint64_t ctx_)
{
    uint8_t *ctx = (uint8_t *)u32(ctx_);
    if (!ctx) {
        set_error(87);                                  /* ERROR_INVALID_PARAMETER */
        return 0;
    }
    if ((int32_t)h != -2 && k32_GetThreadId(h32(h)) != k32_GetCurrentThreadId()) {
        set_error(50);                                  /* ERROR_NOT_SUPPORTED */
        return 0;
    }
    uint32_t flags = ctx32_get(ctx, 0);
    uint8_t *now = ctx32_of_call(8);
    memcpy(ctx + 4, now + 4, CTX32_SIZE - 4);
    ctx32_set(ctx, 0, flags);
    return 1;
}

static uint32_t W k32_SetThreadContext32(uint64_t h, uint64_t ctx)
{
    set_error(50);                                      /* ERROR_NOT_SUPPORTED */
    return 0;
}

/* for crt32.c (pe32.h) */
uint32_t pe32_call32(uint32_t fn, const uint32_t *args, int n) { return call32(fn, args, n); }

uint32_t pe32_vars_reg(int which)
{
    static const int off[] = { V_EBX, V_ESI, V_EDI, V_EBP };
    return cur_vars && which >= 0 && which < 4 ? *(uint32_t *)(cur_vars + off[which]) : 0;
}

/* A stub for winrun's function, as for an import (a new entry, or the one made before). */
uint32_t pe32_import_stub(const char *dll, const char *name)
{
    pthread_mutex_lock(&imports_lock);
    for (int k = 0; k < nimports; k++)
        if (!strcmp(imports[k].dll, dll) && !strcmp(imports[k].name, name)) {
            pthread_mutex_unlock(&imports_lock);
            return stub(k);
        }
    void *fn = fn_of(dll, name);
    if (!fn || !low || nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_BATCH - LOW_STUB) / 16) - 1) {
        pthread_mutex_unlock(&imports_lock);
        return 0;
    }
    imports[nimports] = (struct import32){ dll, name, fn, sig_of(name), is_cdecl(dll, name) };
    uint32_t at = stub(nimports);
    __atomic_store_n(&nimports, nimports + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&imports_lock);
    return at;
}

/* ---- C++ exceptions (32-bit) ----
 * Visual C++'s x86 way: _CxxThrowException raises 0xE06D7363 with the
 * object and its ThrowInfo (its destructor, and the types it can be
 * caught as).  Each function with try blocks or destructors registers a
 * frame on the fs:[0] chain whose handler jumps to __CxxFrameHandler3
 * with the function's FuncInfo in eax (the "state" of the function,
 * kept at [frame+8], says where in it the exception happened).  The
 * handler looks for a try block around the state with a catch of a
 * matching type; it copies the object into the catch's variable,
 * unwinds the frames inside and its own function to the try block (each
 * state's unwind action destroys a local), calls the catch block (with
 * ebp the function's, frame + 12) and goes on at the address the catch
 * block returns, with the function's own esp ([frame-4]). */

#define CXX_EXCEPTION 0xE06D7363u
#define CXX_MAGIC 0x19930520u

struct funcinfo32 { uint32_t magic, max_state, unwind_map, ntry, try_map, nip, ip_map; };
struct unwind32e { int32_t to; uint32_t action; };
struct tryblock32 { int32_t low, high, catch_high, ncatch; uint32_t handlers; };
struct handler32 { uint32_t adjectives, type; int32_t disp; uint32_t addr; };
struct catchable32 { uint32_t props, type; int32_t mdisp, pdisp, vdisp; uint32_t size, copy; };
struct throwinfo32 { uint32_t attrs, unwind, fwd, types; };

static __thread uint32_t cxx_obj, cxx_ti;       /* the exception whose catch runs: what throw; throws */

/* a member function (thiscall: this in ecx), with no argument or one */
static uint32_t call_this(uint32_t fn, uint32_t self, int nargs, uint32_t arg)
{
    uint32_t args[3] = { fn, self, arg };
    return call32(p32a(sehnat + (nargs ? SN_THIS1 : SN_THIS0)), args, nargs ? 3 : 2);
}

static _Noreturn void cxx_terminate32(const char *why)
{
    fprintf(stderr, "winrun: 32비트 프로그램의 C++ 예외: %s (terminate)\n", why);
    w64_console_restore();
    _exit(3);
}

static uint32_t W crt_CxxThrowException32(uint64_t obj, uint64_t ti)
{
    if (!obj && !ti) {
        obj = cxx_obj;                  /* throw; */
        ti = cxx_ti;
        if (!ti) cxx_terminate32("다시 던질 예외가 없습니다");
    }
    uint8_t *ctx = ctx32_of_call(8);
    struct rec32 *rec = stack32_alloc(sizeof *rec);
    rec->code = CXX_EXCEPTION;
    rec->flags = EH_NONCONTINUABLE;
    rec->address = ctx32_get(ctx, C32_EIP);
    rec->nparams = 3;
    rec->info[0] = CXX_MAGIC;
    rec->info[1] = (uint32_t)obj;
    rec->info[2] = (uint32_t)ti;
    seh32_dispatch(rec, ctx);
    unhandled32(rec, ctx);
    return 0;
}

/* for msvcp32.c (pe32.h): its own exceptions, thrown as from the program's call */
_Noreturn void pe32_cxx_throw(uint32_t obj, uint32_t ti)
{
    crt_CxxThrowException32(obj, ti);
    cxx_terminate32("C++ 예외를 던지지 못했습니다");
}

/* run the unwind actions from the function's state out to `target` */
static void cxx_unwind_to(uint32_t frame, const struct funcinfo32 *fi, int32_t target)
{
    uint32_t *fr = u32(frame);
    int32_t cur = (int32_t)fr[2];
    const struct unwind32e *map = (const struct unwind32e *)u32(fi->unwind_map);
    while (cur > target && cur >= 0 && (uint32_t)cur < fi->max_state) {
        int32_t next = map[cur].to;
        fr[2] = (uint32_t)next;
        if (map[cur].action) call_ebp(map[cur].action, frame + 12);
        cur = next;
    }
    fr[2] = (uint32_t)target;
}

static const char *type_name32(uint32_t td) { return td ? (const char *)u32(td + 8) : ""; }

static int cxx_type_match(const struct handler32 *h, const struct catchable32 *c, const struct throwinfo32 *ti)
{
    const char *hn = type_name32(h->type);
    if (!*hn) return 1;                                 /* catch (...) */
    if (h->type != c->type && strcmp(hn, type_name32(c->type))) return 0;
    if ((c->props & 2) && !(h->adjectives & 8)) return 0;   /* only by reference */
    if ((ti->attrs & 1) && !(h->adjectives & 1)) return 0;  /* a const object to a non-const catch */
    if ((ti->attrs & 2) && !(h->adjectives & 2)) return 0;
    return 1;
}

/* the object as the catch's type sees it: base class offsets, virtual bases */
static uint32_t cxx_adjust(uint32_t p, const struct catchable32 *c)
{
    uint32_t r = p + (uint32_t)c->mdisp;
    if (c->pdisp >= 0) {
        uint32_t vbt = *u32(p + (uint32_t)c->pdisp);
        r += (uint32_t)*(const int32_t *)u32(vbt + (uint32_t)c->vdisp) + (uint32_t)c->pdisp;
    }
    return r;
}

static void cxx_build_catch(const struct handler32 *h, const struct catchable32 *c, uint32_t frame, uint32_t obj)
{
    if (!*type_name32(h->type) || !h->disp) return;    /* catch (...), or a catch without a variable */
    uint32_t dst = frame + 12 + (uint32_t)h->disp;
    if (h->adjectives & 8) {                            /* a reference: the object itself */
        *u32(dst) = cxx_adjust(obj, c);
        return;
    }
    if (c->props & 1) {                                 /* a simple type: its bytes; a pointer, adjusted */
        memcpy(u32(dst), u32(obj), c->size);
        if (c->size == 4 && type_name32(c->type)[0] == '.' && type_name32(c->type)[1] == 'P' && *u32(dst))
            *u32(dst) = cxx_adjust(*u32(dst), c);
        return;
    }
    uint32_t src = cxx_adjust(obj, c);
    if (c->copy) call_this(c->copy, dst, 1, src);       /* the copy constructor */
    else memcpy(u32(dst), u32(src), c->size);
}

static _Noreturn void cxx_catch(uint32_t frame, const struct funcinfo32 *fi, const struct tryblock32 *tb,
                                const struct handler32 *h, const struct catchable32 *c, uint32_t obj,
                                const struct throwinfo32 *ti)
{
    cxx_build_catch(h, c, frame, obj);
    unwind32(frame, NULL, NULL);                        /* the frames inside this one */
    cxx_unwind_to(frame, fi, tb->low);                  /* this function, to the try block */
    u32(frame)[2] = (uint32_t)(tb->high + 1);
    uint32_t outer_obj = cxx_obj, outer_ti = cxx_ti;
    cxx_obj = obj;
    cxx_ti = p32a(ti);
    /* a catch block keeps its own esp in [frame-4] (for throws inside it): the function's goes back after */
    uint32_t esp = u32(frame)[-1];
    uint32_t cont = call_ebp(h->addr, frame + 12);
    u32(frame)[-1] = esp;
    cxx_obj = outer_obj;
    cxx_ti = outer_ti;
    if (ti->unwind) call_this(ti->unwind, obj, 0, 0);  /* the catch is over: the object's end */
    uint8_t *jc = cur_vars + V_JUMPCTX;
    memset(jc, 0, CTX32_SIZE);
    ctx32_set(jc, 0, 0x10007);
    ctx32_set(jc, C32_EBP, frame + 12);
    ctx32_set(jc, C32_ESP, esp);                        /* the function's esp, as [frame-4] had it */
    ctx32_set(jc, C32_EIP, cont);
    ctx32_set(jc, C32_EFL, 0x202);
    seh32_jump(jc);
}

/* __CxxFrameHandler3, with the FuncInfo the thunk took from eax */
static uint32_t W crt_cxx_frame_handler(uint64_t fi_, uint64_t rec_, uint64_t frame_, uint64_t ctx_, uint64_t dc)
{
    const struct funcinfo32 *fi = (const struct funcinfo32 *)u32(fi_);
    struct rec32 *rec = (struct rec32 *)u32(rec_);
    uint32_t frame = (uint32_t)frame_;
    if (!fi || fi->magic - CXX_MAGIC > 2) return 1;
    if (rec->flags & (EH_UNWINDING | EH_EXIT_UNWIND)) {
        if (fi->max_state) cxx_unwind_to(frame, fi, -1);
        return 1;                                       /* ExceptionContinueSearch */
    }
    /* a structured exception passes C++ frames (catch (...) takes them only with /EHa) */
    if (rec->code != CXX_EXCEPTION || rec->nparams < 3 || rec->info[0] - CXX_MAGIC > 2 || !rec->info[2]) return 1;
    uint32_t obj = rec->info[1];
    const struct throwinfo32 *ti = (const struct throwinfo32 *)u32(rec->info[2]);
    const uint32_t *types = u32(ti->types);
    int32_t state = (int32_t)u32(frame)[2];
    const struct tryblock32 *tb = (const struct tryblock32 *)u32(fi->try_map);
    for (uint32_t i = 0; i < fi->ntry; i++) {
        if (state < tb[i].low || state > tb[i].high) continue;
        const struct handler32 *hs = (const struct handler32 *)u32(tb[i].handlers);
        for (int32_t k = 0; k < tb[i].ncatch; k++)
            for (uint32_t t = 0; t < types[0]; t++) {
                const struct catchable32 *c = (const struct catchable32 *)u32(types[1 + t]);
                if (cxx_type_match(&hs[k], c, ti)) cxx_catch(frame, fi, &tb[i], &hs[k], c, obj, ti);
            }
    }
    return 1;
}

/* the 32-bit thunk that __CxxFrameHandler3's importers call (with eax the FuncInfo) */
static uint32_t cxxfh_thunk(void)
{
    static uint32_t thunk;
    if (thunk) return thunk;
    if (!low || !sehnat) return 1;                    /* --info32: only whether it is there */
    if (nimports >= MAX_IMPORTS - 1) return 0;
    int idx = nimports++;
    imports[idx] = (struct import32){ "vcruntime140.dll", "__CxxFrameHandler3", (void *)crt_cxx_frame_handler,
                                      "ppppp", 0 };
    uint32_t stub_at = (uint32_t)(uintptr_t)(low + LOW_STUB + 16 * idx);
    uint8_t *p = sehnat + SN_CXXFH;
    for (int i = 0; i < 4; i++) *p++ = 0xff, *p++ = 0x74, *p++ = 0x24, *p++ = 0x10;    /* push [esp+16], 4 times */
    *p++ = 0x50;                                        /* push eax: the FuncInfo */
    *p++ = 0xb8;                                        /* mov eax, the import's stub */
    p = emit32(p, stub_at);
    *p++ = 0xff, *p++ = 0xd0;                           /* call eax (stdcall: it pops the five) */
    *p++ = 0xc3;                                        /* ret: cdecl to the caller */
    return thunk = p32a(sehnat + SN_CXXFH);
}

/* ---- faults: from the signal to KiUserExceptionDispatcher ---- */

void pe32_fault_c(int sig, siginfo_t *si, ucontext_t *uc, uint8_t *vars);
void pe32_fault_c64(int sig, siginfo_t *si, ucontext_t *uc);
void pe32_fault_entry(int sig, siginfo_t *si, void *uc);

/* rdi, rsi, rdx: the signal's; from 32-bit code FS is the program's TEB:
 * winrun's own FS for the C code, and the program's again after */
__asm__(".text\n"
        ".globl pe32_fault_entry\n"
        "pe32_fault_entry:\n\t"
        "movzwl 0xb8(%rdx), %eax\n\t"               /* uc_mcontext.gregs[REG_CSGSFS]: cs */
        "cmpw pe32_sel32(%rip), %ax\n\t"
        "jne pe32_fault_c64\n\t"
        "push %rbx\n\tpush %r12\n\tpush %r13\n\tpush %r14\n\t"
        "sub $8, %rsp\n\t"
        "mov %edi, %r12d\n\tmov %rsi, %r13\n\tmov %rdx, %r14\n\t"
        "mov %fs:0x18, %ebx\n\t"                    /* the 32-bit TEB's self pointer */
        "lea 0x1000(%rbx), %rbx\n\t"                /* its variables (TB_VARS) */
        "cmpb $0, pe32_fsgsbase(%rip)\n\t"
        "je 1f\n\t"
        "mov 56(%rbx), %rax\n\twrfsbase %rax\n\tjmp 2f\n"
        "1:\n\tmov $158, %eax\n\tmov $0x1002, %edi\n\tmov 56(%rbx), %rsi\n\tsyscall\n"
        "2:\n\tmov %r12d, %edi\n\tmov %r13, %rsi\n\tmov %r14, %rdx\n\tmov %rbx, %rcx\n\t"
        "call pe32_fault_c\n\t"
        "cmpb $0, pe32_fsgsbase(%rip)\n\t"
        "je 3f\n\t"
        "mov 64(%rbx), %rax\n\twrfsbase %rax\n\tjmp 4f\n"
        "3:\n\tmov $158, %eax\n\tmov $0x1002, %edi\n\tmov 64(%rbx), %rsi\n\tsyscall\n"
        "4:\n\tadd $8, %rsp\n\t"
        "pop %r14\n\tpop %r13\n\tpop %r12\n\tpop %rbx\n\t"
        "ret\n");

/* a fault in winrun's own (64-bit) code: a bug in winrun, or in a Linux
   library it called (winrun-linux: the file and the offset in it) */
void pe32_fault_c64(int sig, siginfo_t *si, ucontext_t *uc)
{
    char m[512];
    void *rip = (void *)uc->uc_mcontext.gregs[REG_RIP];
    int n = snprintf(m, sizeof m, "winrun: %s at %p (address %p), inside winrun (a bug in Ditto's Windows layer)\n",
                     strsignal(sig), rip, si->si_addr);
#ifdef __GLIBC__
    Dl_info di;
    if (n > 0 && (size_t)n < sizeof m && dladdr(rip, &di) && di.dli_fname)
        snprintf(m + n, sizeof m - n, "winrun: in %s+%#lx (%s)\n", di.dli_fname,
                 (unsigned long)((char *)rip - (char *)di.dli_fbase), di.dli_sname ? di.dli_sname : "?");
#else
    (void)n;
#endif
    {
        /* the instruction, and the stack it ran on */
        size_t k = strlen(m);
        const unsigned char *b = rip;
        k += snprintf(m + k, sizeof m - k, "winrun: rsp %#llx, bytes", (unsigned long long)uc->uc_mcontext.gregs[REG_RSP]);
        for (int i = 0; i < 12 && k < sizeof m - 8 && si->si_addr != rip; i++) k += snprintf(m + k, sizeof m - k, " %02x", b[i]);
        if (k < sizeof m - 2) m[k++] = '\n', m[k] = 0;
    }
    if (write(2, m, strlen(m)) < 0) {
    }
    signal(sig, SIG_DFL);       /* fault again, this time fatally */
}

void pe32_fault_c(int sig, siginfo_t *si, ucontext_t *uc, uint8_t *vars)
{
    greg_t *g = uc->uc_mcontext.gregs;
    uint32_t eip = (uint32_t)g[REG_RIP], esp = (uint32_t)g[REG_RSP];
    struct rec32 rec;
    memset(&rec, 0, sizeof rec);
    switch (sig) {
    case SIGSEGV:
    case SIGBUS:
        rec.code = 0xC0000005;
        rec.nparams = 2;
        rec.info[0] = g[REG_ERR] & 0x10 ? 8 : g[REG_ERR] & 2 ? 1 : 0;   /* execute, write, read */
        rec.info[1] = (uint32_t)(uintptr_t)si->si_addr;
        if (esp - (uint32_t)(uintptr_t)si->si_addr < 0x10000u && (uint32_t)(uintptr_t)si->si_addr <= esp)
            rec.code = 0xC00000FD;                         /* STATUS_STACK_OVERFLOW */
        break;
    case SIGFPE:
        rec.code = si->si_code == FPE_INTDIV ? 0xC0000094 : si->si_code == FPE_INTOVF ? 0xC0000095 :
                   si->si_code == FPE_FLTDIV ? 0xC000008E : si->si_code == FPE_FLTOVF ? 0xC0000091 :
                   si->si_code == FPE_FLTUND ? 0xC0000093 : si->si_code == FPE_FLTRES ? 0xC000008F : 0xC0000090;
        break;
    case SIGILL:
        rec.code = 0xC000001D;
        break;
    case SIGTRAP:
        if (eip && ((const uint8_t *)(uintptr_t)eip)[-1] == 0xcc) {
            rec.code = 0x80000003;                         /* int3: eip at the instruction, as Windows says */
            eip--;
        } else rec.code = 0x80000004;                      /* a single step */
        break;
    default:
        rec.code = 0xC0000005;
    }
    rec.address = eip;
    /* the record and the context below the program's esp, then the stub's arguments */
    uint32_t sp = (esp - 64) & ~15u;
    sp -= CTX32_SIZE;
    uint8_t *ctx = (uint8_t *)(uintptr_t)sp;
    sp -= sizeof rec;
    memcpy((void *)(uintptr_t)sp, &rec, sizeof rec);
    uint32_t rp = sp;
    sp -= 12;
    memset(ctx, 0, CTX32_SIZE);
    ctx32_set(ctx, 0, 0x1003f);
    ctx32_set(ctx, C32_EAX, (uint32_t)g[REG_RAX]);
    ctx32_set(ctx, C32_EBX, (uint32_t)g[REG_RBX]);
    ctx32_set(ctx, C32_ECX, (uint32_t)g[REG_RCX]);
    ctx32_set(ctx, C32_EDX, (uint32_t)g[REG_RDX]);
    ctx32_set(ctx, C32_ESI, (uint32_t)g[REG_RSI]);
    ctx32_set(ctx, C32_EDI, (uint32_t)g[REG_RDI]);
    ctx32_set(ctx, C32_EBP, (uint32_t)g[REG_RBP]);
    ctx32_set(ctx, C32_EIP, eip);
    ctx32_set(ctx, C32_ESP, esp);
    ctx32_set(ctx, C32_EFL, (uint32_t)g[REG_EFL]);
    ctx32_set(ctx, C32_CS, sel32);
    uint16_t ss;
    __asm__("mov %%ss, %0" : "=r"(ss));
    ctx32_set(ctx, C32_SS, ss);
    if (uc->uc_mcontext.fpregs) memcpy(ctx + C32_EXT, uc->uc_mcontext.fpregs, 512);
    uint32_t *st = (uint32_t *)(uintptr_t)sp;
    st[0] = 0;
    st[1] = rp;
    st[2] = p32a(ctx);
    g[REG_RIP] = (greg_t)(uintptr_t)(sehnat + SN_KIUED);
    g[REG_RSP] = sp;
    (void)vars;
}

/* the 32-bit helpers; stub: the dispatch import's stub */
static void build_seh32(uint32_t stub)
{
    if (!sehnat) sehnat = h32_alloc(512, 1);
    if (!sehnat) w64_die("32비트 예외 처리에 쓸 메모리가 없습니다", "no memory for 32-bit exception handling");
    uint8_t *p = sehnat + SN_KIUED;
    static const uint8_t k1[] = {
        0x8b, 0x5c, 0x24, 0x08,                     /* mov ebx,[esp+8]: the context */
        0x53,                                       /* push ebx */
        0xff, 0x74, 0x24, 0x08,                     /* push dword [esp+8]: the record */
        0xb8,                                       /* mov eax, the dispatch's stub */
    };
    memcpy(p, k1, sizeof k1);
    p += sizeof k1;
    p = emit32(p, stub);
    static const uint8_t k2[] = {
        0xff, 0xd0,                                 /* call eax: back when dismissed */
        0x53, 0x6a, 0x00,                           /* push ebx; push 0 */
        0xb8,                                       /* mov eax, restore */
    };
    memcpy(p, k2, sizeof k2);
    p += sizeof k2;
    p = emit32(p, p32a(sehnat + SN_RESTORE));
    *p++ = 0xff, *p++ = 0xe0;                       /* jmp eax */
    static const uint8_t r[] = {
        0x8b, 0x4c, 0x24, 0x04,                     /* mov ecx,[esp+4] */
        0x8b, 0xa1, 0xc4, 0, 0, 0,                  /* mov esp,[ecx+Esp] */
        0xff, 0xb1, 0xb8, 0, 0, 0,                  /* push [ecx+Eip] */
        0xff, 0xb1, 0xc0, 0, 0, 0,                  /* push [ecx+EFlags] */
        0x8b, 0xb9, 0x9c, 0, 0, 0,                  /* mov edi,[ecx+Edi] */
        0x8b, 0xb1, 0xa0, 0, 0, 0,                  /* mov esi,[ecx+Esi] */
        0x8b, 0x99, 0xa4, 0, 0, 0,                  /* mov ebx,[ecx+Ebx] */
        0x8b, 0x91, 0xa8, 0, 0, 0,                  /* mov edx,[ecx+Edx] */
        0x8b, 0x81, 0xb0, 0, 0, 0,                  /* mov eax,[ecx+Eax] */
        0x8b, 0xa9, 0xb4, 0, 0, 0,                  /* mov ebp,[ecx+Ebp] */
        0x8b, 0x89, 0xac, 0, 0, 0,                  /* mov ecx,[ecx+Ecx] */
        0x9d, 0xc3,                                 /* popfd; ret */
    };
    memcpy(sehnat + SN_RESTORE, r, sizeof r);
    static const uint8_t ce[] = {
        0x55, 0x53, 0x56, 0x57,                     /* push ebp, ebx, esi, edi */
        0x8b, 0x44, 0x24, 0x14,                     /* mov eax,[esp+20]: the function */
        0x8b, 0x6c, 0x24, 0x18,                     /* mov ebp,[esp+24] */
        0xff, 0xd0,                                 /* call eax */
        0x5f, 0x5e, 0x5b, 0x5d, 0xc3,               /* pop edi, esi, ebx, ebp; ret */
    };
    memcpy(sehnat + SN_CALLEBP, ce, sizeof ce);
    static const uint8_t t0[] = {
        0x8b, 0x44, 0x24, 0x04, 0x8b, 0x4c, 0x24, 0x08,     /* mov eax,[esp+4]; mov ecx,[esp+8] */
        0xff, 0xd0, 0xc3,                                   /* call eax; ret */
    };
    static const uint8_t t1[] = {
        0x8b, 0x44, 0x24, 0x04, 0x8b, 0x4c, 0x24, 0x08,     /* mov eax,[esp+4]; mov ecx,[esp+8] */
        0xff, 0x74, 0x24, 0x0c, 0xff, 0xd0, 0xc3,           /* push [esp+12]; call eax (it pops it); ret */
    };
    memcpy(sehnat + SN_THIS0, t0, sizeof t0);
    memcpy(sehnat + SN_THIS1, t1, sizeof t1);
    static const uint8_t tp[] = {
        0x53, 0x56, 0x8b, 0x5c, 0x24, 0x0c,                 /* push ebx; push esi; mov ebx,[esp+12] */
        0x89, 0xe6,                                         /* mov esi,esp */
        0xff, 0x73, 0x18, 0xff, 0x73, 0x14,                 /* push [ebx+24]; push [ebx+20] */
        0xff, 0x73, 0x10, 0xff, 0x73, 0x0c,                 /* push [ebx+16]; push [ebx+12] */
        0xff, 0x73, 0x08, 0xff, 0x73, 0x04,                 /* push [ebx+8]; push [ebx+4] */
        0xff, 0x13,                                         /* call [ebx] */
        0x89, 0xf4, 0x5e, 0x5b, 0xc2, 0x04, 0x00,           /* mov esp,esi; pop esi; pop ebx; ret 4 */
    };
    memcpy(sehnat + SN_TPCALL, tp, sizeof tp);
}

static void seh32_signals(void)
{
    pe32_sel32 = sel32;
    pe32_fsgsbase = (uint8_t)fsgsbase;
    void w64_altstack(void);
    w64_altstack();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = pe32_fault_entry;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL);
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

static HANDLE res_bitmap32(HANDLE inst, const WCHAR *name, int cx, int cy);

int pe32_run(const char *path, const uint8_t *f, size_t fsize)
{
    uint32_t size;
    const struct pe32_opt *o;
    uint8_t *img = map_image32(path, f, fsize, &size, &o);
    if (!img) return 1;
    const struct pe_dirent nodir = { 0, 0 };
    const struct pe_dirent *dimp = o->number_of_rva_and_sizes > 1 ? &o->dir[1] : &nodir;
    image32 = (uint32_t)(uintptr_t)img;
    gui_res_bitmap = res_bitmap32;                     /* LoadImage and SS_BITMAP from its resources */
    exe_path = path;
    w64_brings_dll = beside;                          /* its own msvcp*.dll, if it brings one (own_cpp) */
    w64_low_dibs = 1;                                   /* the program sees DIB sections' pixels */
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
    /* Vulkan and Direct3D need the Linux libraries: winrun-linux (vulkan.c),
     * for a program that imports them or has those DLLs beside it */
    w64_linux_switch_dir(path);
    if (dimp->rva && in_image(size, dimp->rva, 20))
        for (const struct pe_import *im = (const void *)(img + dimp->rva);
             (const uint8_t *)(im + 1) <= img + size && (im->name || im->first_thunk) && in_image(size, im->name, 1); im++) {
            char base[64];
            w64_dll_base((const char *)(img + im->name), base, sizeof base);
            w64_linux_switch(base);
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
                if (nimports >= (int)((LOW_BATCH - LOW_STUB) / 16) - 1 || nimports >= MAX_IMPORTS - 1) {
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
                int theirs = own_cpp(dll);                /* the program's own C++ library, not winrun's */
                uint32_t nat = (v & 0x80000000u) || theirs ? 0 : native_of(dll, name);
                if (nat) {
                    *(uint32_t *)(img + im->first_thunk + 4 * k) = nat;
                    continue;
                }
                imports[nimports] = (struct import32){ dll, name, (v & 0x80000000u) || theirs ? NULL : fn_of(dll, name),
                                                       sig_of(name), is_cdecl(dll, name) || (sig_of(name) && sig_of(name)[0] == 'V') };
                if (!imports[nimports].fn && !(v & 0x80000000u) && beside(dll)) imports[nimports].sig = "L";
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
    if (seh_idx >= 0) build_seh32(stub(seh_idx));
    seh32_signals();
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
static __thread uint8_t *pool_stk, *pool_tb;    /* this thread's stack for callbacks from outside 32-bit code */
static __thread void *pool_mem;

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
    reset_fcw();
    /* back from ExitThread, in 64-bit mode with winrun's FS (the dispatcher's doing) */
    cur_thread32 = NULL;
    DWORD code = t->code;
    munmap(stk, stack_reserve);
    ring_free(vars);
    h32_free(tbmem);
    if (pool_tb) {                      /* it ran an APC before its start routine */
        munmap(pool_stk, stack_reserve);
        ring_free(pool_tb + TB_VARS);
        h32_free(pool_mem);
        pool_tb = NULL;
    }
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

/* ---- the thread pool, timer queues and APCs for 32-bit programs ----
 * winrun's own pool (threadpool.c) runs the callbacks on its 64-bit
 * worker threads: each worker that runs one of a 32-bit program's gets a
 * 32-bit stack and thread block of its own (kept for its next callbacks),
 * and enters 32-bit mode at a trampoline that calls the function with up
 * to four arguments and returns to ExitThread, which comes back here.
 * The program's PTP_WORK, PTP_TIMER, PTP_WAIT and wait or timer HANDLE
 * is a cell below 4 GiB holding winrun's object, freed with it. */

WINAPI BOOL k32_TrySubmitThreadpoolCallback(void *fn, void *ctx, void *env);
WINAPI BOOL k32_QueueUserWorkItem(void *fn, void *ctx, ULONG flags);
WINAPI void *k32_CreateThreadpoolWork(void *fn, void *ctx, void *env);
WINAPI void k32_SubmitThreadpoolWork(void *w);
WINAPI void k32_WaitForThreadpoolWorkCallbacks(void *w, BOOL cancel);
WINAPI void k32_CloseThreadpoolWork(void *w);
WINAPI void *k32_CreateThreadpoolTimer(void *fn, void *ctx, void *env);
WINAPI void k32_SetThreadpoolTimer(void *t, const int64_t *due, DWORD period, DWORD window);
WINAPI BOOL k32_SetThreadpoolTimerEx(void *t, const int64_t *due, DWORD period, DWORD window);
WINAPI BOOL k32_IsThreadpoolTimerSet(void *t);
WINAPI void k32_WaitForThreadpoolTimerCallbacks(void *t, BOOL cancel);
WINAPI void k32_CloseThreadpoolTimer(void *t);
WINAPI void *k32_CreateThreadpoolWait(void *fn, void *ctx, void *env);
WINAPI void k32_SetThreadpoolWait(void *w, HANDLE h, const int64_t *timeout);
WINAPI BOOL k32_SetThreadpoolWaitEx(void *w, HANDLE h, const int64_t *timeout, void *reserved);
WINAPI void k32_WaitForThreadpoolWaitCallbacks(void *w, BOOL cancel);
WINAPI void k32_CloseThreadpoolWait(void *w);
WINAPI BOOL k32_RegisterWaitForSingleObject(void **out, HANDLE h, void *fn, void *ctx, ULONG ms, ULONG flags);
WINAPI BOOL k32_UnregisterWaitEx(void *o, HANDLE done);
WINAPI BOOL k32_CreateTimerQueueTimer(void **out, HANDLE queue, void *fn, void *ctx, DWORD due, DWORD period,
                                      ULONG flags);
WINAPI BOOL k32_ChangeTimerQueueTimer(HANDLE queue, void *t, ULONG due, ULONG period);
WINAPI BOOL k32_DeleteTimerQueueTimer(HANDLE queue, void *t, HANDLE done);
WINAPI void k32_SetEventWhenCallbackReturns(void *in, HANDLE ev);
WINAPI void k32_ReleaseSemaphoreWhenCallbackReturns(void *in, HANDLE s, DWORD n);
WINAPI void k32_ReleaseMutexWhenCallbackReturns(void *in, HANDLE m);
WINAPI void k32_LeaveCriticalSectionWhenCallbackReturns(void *in, void *cs);
WINAPI DWORD k32_QueueUserAPC(void (WINAPI *fn)(ULONG_PTR), HANDLE thread, ULONG_PTR arg);
WINAPI BOOL k32_SetWaitableTimer(HANDLE h, const int64_t *due, LONG period, void *fn, void *arg, BOOL resume);
void w64_tp_on_free(void *o, void (*fn)(void *ctx));

/* Runs 32-bit fn with n (at most 6) arguments on this thread and returns
 * its eax.  inst: a callback's instance, whose cell below 4 GiB replaces
 * args[0]. */
static uint32_t run32_here(uint32_t fn, const uint32_t *args, int n, void *inst)
{
    if (cur_vars && !inst) return call32(fn, args, n);    /* during one of the program's calls */
    if (!pool_tb) {
        pool_stk = map_low(0x50000000, stack_reserve);
        pool_tb = pool_stk ? thread_block(pool_stk, stack_reserve, &pool_mem) : NULL;
        if (!pool_tb) w64_die("32비트 콜백에 쓸 메모리가 없습니다", "no memory for a 32-bit callback");
    }
    uint32_t *blk = (uint32_t *)(pool_stk + stack_reserve - 64);    /* fn, a0..a5, the instance */
    blk[0] = fn;
    for (int i = 0; i < 6; i++) blk[1 + i] = i < n ? args[i] : 0;
    if (inst) {
        memcpy(blk + 7, &inst, 8);
        blk[1] = p32a(blk + 7);
    }
    uint32_t *top = blk - 4;
    top[0] = p32a(low + LOW_TEXIT);
    top[1] = p32a(blk);
    *(uint32_t *)pool_tb = 0xffffffffu;                 /* an empty SEH chain */
    uint8_t *vars = pool_tb + TB_VARS;
    *(uint32_t *)(vars + V_START) = p32a(sehnat + SN_TPCALL);
    *(uint64_t *)(vars + V_STACK32) = (uint64_t)(uintptr_t)top;
    *(uint32_t *)(vars + V_CUR) = p32a(top);
    struct thread32 t = { 0 };
    struct thread32 *volatile tp = &t;
    struct thread32 *outer = cur_thread32;
    uint8_t *outer_vars = cur_vars;
    int outer_ncb = ncb;
    cur_thread32 = &t;
    if (!setjmp(t.back)) enter32(vars);
    reset_fcw();
    /* back from ExitThread (the trampoline's return, or the callback's own call) */
    cur_thread32 = outer;
    cur_vars = outer_vars;
    ncb = outer_ncb;
    return tp->code;
}

struct tp32 {
    uint64_t obj;           /* winrun's object */
    uint32_t fn, ctx;       /* the program's callback and its context */
};

static struct tp32 *tp32_new(uint64_t fn, uint64_t ctx)
{
    struct tp32 *c = h32_alloc(sizeof *c, 1);
    if (!c) {
        set_error(8);
        return NULL;
    }
    c->fn = (uint32_t)fn;
    c->ctx = (uint32_t)ctx;
    return c;
}

static void tp32_free(void *c) { h32_free(c); }

static void *tp32_obj(uint64_t c) { return (uint32_t)c ? (void *)(uintptr_t)((struct tp32 *)(uintptr_t)(uint32_t)c)->obj : NULL; }

/* the callbacks winrun's pool calls (instance, context = the cell, object) */
static WINAPI void tp32_simple(void *in, void *ctx)
{
    struct tp32 *c = ctx;
    uint32_t a[2] = { 0, c->ctx };
    run32_here(c->fn, a, 2, in);
    h32_free(c);
}

static WINAPI void tp32_object(void *in, void *ctx, void *obj)
{
    struct tp32 *c = ctx;
    uint32_t a[3] = { 0, c->ctx, p32a(c) };
    (void)obj;
    run32_here(c->fn, a, 3, in);
}

static WINAPI void tp32_wait(void *in, void *ctx, void *obj, ULONG result)
{
    struct tp32 *c = ctx;
    uint32_t a[4] = { 0, c->ctx, p32a(c), (uint32_t)result };
    (void)obj;
    run32_here(c->fn, a, 4, in);
}

static WINAPI DWORD tp32_legacy_work(void *ctx)
{
    struct tp32 *c = ctx;
    uint32_t a[1] = { c->ctx };
    uint32_t r = run32_here(c->fn, a, 1, NULL);
    h32_free(c);
    return r;
}

static WINAPI void tp32_legacy_wait(void *ctx, BYTE timed_out)
{
    struct tp32 *c = ctx;
    uint32_t a[2] = { c->ctx, timed_out };
    run32_here(c->fn, a, 2, NULL);
}

static uint32_t W k32_TrySubmitThreadpoolCallback32(uint64_t fn, uint64_t ctx, uint64_t env)
{
    struct tp32 *c = tp32_new(fn, ctx);
    (void)env;
    if (!c) return 0;
    if (k32_TrySubmitThreadpoolCallback((void *)tp32_simple, c, NULL)) return 1;
    h32_free(c);
    return 0;
}

static uint32_t W k32_QueueUserWorkItem32(uint64_t fn, uint64_t ctx, uint64_t flags)
{
    struct tp32 *c = tp32_new(fn, ctx);
    if (!c) return 0;
    if (k32_QueueUserWorkItem((void *)tp32_legacy_work, c, (ULONG)flags)) return 1;
    h32_free(c);
    return 0;
}

/* a work, timer or wait object: its cell is the program's handle */
static uint32_t tp32_made(struct tp32 *c, void *obj)
{
    if (!obj) {
        h32_free(c);
        return 0;
    }
    c->obj = (uint64_t)(uintptr_t)obj;
    w64_tp_on_free(obj, tp32_free);
    return p32a(c);
}

static uint32_t W k32_CreateThreadpoolWork32(uint64_t fn, uint64_t ctx, uint64_t env)
{
    struct tp32 *c = tp32_new(fn, ctx);
    (void)env;
    return c ? tp32_made(c, k32_CreateThreadpoolWork((void *)tp32_object, c, NULL)) : 0;
}

static uint32_t W k32_SubmitThreadpoolWork32(uint64_t w) { k32_SubmitThreadpoolWork(tp32_obj(w)); return 0; }
static uint32_t W k32_WaitForThreadpoolWorkCallbacks32(uint64_t w, uint64_t cancel)
{
    k32_WaitForThreadpoolWorkCallbacks(tp32_obj(w), (BOOL)(uint32_t)cancel);
    return 0;
}
static uint32_t W k32_CloseThreadpoolWork32(uint64_t w) { k32_CloseThreadpoolWork(tp32_obj(w)); return 0; }

static uint32_t W k32_CreateThreadpoolTimer32(uint64_t fn, uint64_t ctx, uint64_t env)
{
    struct tp32 *c = tp32_new(fn, ctx);
    (void)env;
    return c ? tp32_made(c, k32_CreateThreadpoolTimer((void *)tp32_object, c, NULL)) : 0;
}

static uint32_t W k32_SetThreadpoolTimer32(uint64_t t, uint64_t due, uint64_t period, uint64_t window)
{
    k32_SetThreadpoolTimer(tp32_obj(t), (const int64_t *)(uintptr_t)(uint32_t)due, (DWORD)period, (DWORD)window);
    return 0;
}

static uint32_t W k32_SetThreadpoolTimerEx32(uint64_t t, uint64_t due, uint64_t period, uint64_t window)
{
    return k32_SetThreadpoolTimerEx(tp32_obj(t), (const int64_t *)(uintptr_t)(uint32_t)due, (DWORD)period,
                                    (DWORD)window);
}

static uint32_t W k32_IsThreadpoolTimerSet32(uint64_t t) { return k32_IsThreadpoolTimerSet(tp32_obj(t)); }
static uint32_t W k32_WaitForThreadpoolTimerCallbacks32(uint64_t t, uint64_t cancel)
{
    k32_WaitForThreadpoolTimerCallbacks(tp32_obj(t), (BOOL)(uint32_t)cancel);
    return 0;
}
static uint32_t W k32_CloseThreadpoolTimer32(uint64_t t) { k32_CloseThreadpoolTimer(tp32_obj(t)); return 0; }

static uint32_t W k32_CreateThreadpoolWait32(uint64_t fn, uint64_t ctx, uint64_t env)
{
    struct tp32 *c = tp32_new(fn, ctx);
    (void)env;
    return c ? tp32_made(c, k32_CreateThreadpoolWait((void *)tp32_wait, c, NULL)) : 0;
}

static uint32_t W k32_SetThreadpoolWait32(uint64_t w, uint64_t h, uint64_t timeout)
{
    k32_SetThreadpoolWait(tp32_obj(w), (uint32_t)h ? h32(h) : NULL, (const int64_t *)(uintptr_t)(uint32_t)timeout);
    return 0;
}

static uint32_t W k32_SetThreadpoolWaitEx32(uint64_t w, uint64_t h, uint64_t timeout, uint64_t reserved)
{
    (void)reserved;
    return k32_SetThreadpoolWaitEx(tp32_obj(w), (uint32_t)h ? h32(h) : NULL,
                                   (const int64_t *)(uintptr_t)(uint32_t)timeout, NULL);
}

static uint32_t W k32_WaitForThreadpoolWaitCallbacks32(uint64_t w, uint64_t cancel)
{
    k32_WaitForThreadpoolWaitCallbacks(tp32_obj(w), (BOOL)(uint32_t)cancel);
    return 0;
}
static uint32_t W k32_CloseThreadpoolWait32(uint64_t w) { k32_CloseThreadpoolWait(tp32_obj(w)); return 0; }

static uint32_t W k32_RegisterWaitForSingleObject32(uint64_t out, uint64_t h, uint64_t fn, uint64_t ctx, uint64_t ms,
                                                    uint64_t flags)
{
    struct tp32 *c = tp32_new(fn, ctx);
    void *obj = NULL;
    if (!c) return 0;
    if (!k32_RegisterWaitForSingleObject(&obj, h32(h), (void *)tp32_legacy_wait, c, (ULONG)ms, (ULONG)flags)) {
        h32_free(c);
        return 0;
    }
    *u32(out) = tp32_made(c, obj);
    return 1;
}

static uint32_t W k32_UnregisterWaitEx32(uint64_t w, uint64_t done)
{
    return k32_UnregisterWaitEx(tp32_obj(w), (uint32_t)done ? h32(done) : NULL);
}
static uint32_t W k32_UnregisterWait32(uint64_t w) { return k32_UnregisterWaitEx(tp32_obj(w), NULL); }

static uint32_t W k32_CreateTimerQueueTimer32(uint64_t out, uint64_t queue, uint64_t fn, uint64_t ctx, uint64_t due,
                                              uint64_t period, uint64_t flags)
{
    struct tp32 *c = tp32_new(fn, ctx);
    void *obj = NULL;
    if (!c) return 0;
    if (!k32_CreateTimerQueueTimer(&obj, h32(queue), (void *)tp32_legacy_wait, c, (DWORD)due, (DWORD)period,
                                   (ULONG)flags)) {
        h32_free(c);
        return 0;
    }
    *u32(out) = tp32_made(c, obj);
    return 1;
}

static uint32_t W k32_ChangeTimerQueueTimer32(uint64_t queue, uint64_t t, uint64_t due, uint64_t period)
{
    return k32_ChangeTimerQueueTimer(h32(queue), tp32_obj(t), (ULONG)due, (ULONG)period);
}

static uint32_t W k32_DeleteTimerQueueTimer32(uint64_t queue, uint64_t t, uint64_t done)
{
    return k32_DeleteTimerQueueTimer(h32(queue), tp32_obj(t), (uint32_t)done ? h32(done) : NULL);
}

/* a callback's instance: its cell holds winrun's (run32_here) */
static void *inst32(uint64_t in) { return (uint32_t)in ? *(void **)(uintptr_t)(uint32_t)in : NULL; }

static uint32_t W k32_SetEventWhenCallbackReturns32(uint64_t in, uint64_t h)
{
    if (inst32(in)) k32_SetEventWhenCallbackReturns(inst32(in), h32(h));
    return 0;
}

static uint32_t W k32_ReleaseSemaphoreWhenCallbackReturns32(uint64_t in, uint64_t h, uint64_t n)
{
    if (inst32(in)) k32_ReleaseSemaphoreWhenCallbackReturns(inst32(in), h32(h), (DWORD)n);
    return 0;
}

static uint32_t W k32_ReleaseMutexWhenCallbackReturns32(uint64_t in, uint64_t h)
{
    if (inst32(in)) k32_ReleaseMutexWhenCallbackReturns(inst32(in), h32(h));
    return 0;
}

static uint32_t W k32_LeaveCriticalSectionWhenCallbackReturns32(uint64_t in, uint64_t cs)
{
    if (inst32(in)) k32_LeaveCriticalSectionWhenCallbackReturns(inst32(in), (void *)(uintptr_t)(uint32_t)cs);
    return 0;
}

static uint32_t W k32_CallbackMayRunLong32(uint64_t in) { (void)in; return 1; }

/* An APC's function and argument, both 32-bit, go in its one 64-bit
 * argument.  It runs during an alertable wait the thread makes from
 * 32-bit code (call32), or before a suspended thread's start routine. */
static WINAPI void apc32(ULONG_PTR v)
{
    uint32_t a[1] = { (uint32_t)v };
    run32_here((uint32_t)(v >> 32), a, 1, NULL);
}

static uint32_t W k32_QueueUserAPC32(uint64_t fn, uint64_t thread, uint64_t arg)
{
    if (!(uint32_t)fn) {
        set_error(87);
        return 0;
    }
    return k32_QueueUserAPC(apc32, h32(thread), (ULONG_PTR)(uint32_t)fn << 32 | (uint32_t)arg);
}

/* a waitable timer's completion routine (arg, time low, time high) */
static WINAPI void timer_apc32(void *v, DWORD low, DWORD high)
{
    uint64_t x = (uint64_t)(uintptr_t)v;
    uint32_t a[3] = { (uint32_t)x, low, high };
    run32_here((uint32_t)(x >> 32), a, 3, NULL);
}

static uint32_t W k32_SetWaitableTimer32(uint64_t h, uint64_t due, uint64_t period, uint64_t fn, uint64_t arg,
                                         uint64_t resume)
{
    return k32_SetWaitableTimer(h32(h), (const int64_t *)(uintptr_t)(uint32_t)due, (LONG)(int32_t)period,
                                (uint32_t)fn ? (void *)timer_apc32 : NULL,
                                (void *)(uintptr_t)((uint64_t)(uint32_t)fn << 32 | (uint32_t)arg),
                                (BOOL)(uint32_t)resume);
}

/* ReadFileEx and WriteFileEx: the transfer happens at once, then the
 * completion routine (error, count, the program's OVERLAPPED) is queued */
typedef void (WINAPI *completion64)(DWORD err, DWORD n, void *ov);
void w64_queue_apc_io(completion64 fn, DWORD err, DWORD n, void *ov);
WINAPI BOOL k32_ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, void *ov);
WINAPI BOOL k32_WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *put, void *ov);

struct io32 {
    uint32_t fn, ov;
};

static WINAPI void io_done32(DWORD err, DWORD n, void *p)
{
    struct io32 c = *(struct io32 *)p;
    free(p);
    uint32_t a[3] = { err, n, c.ov };
    run32_here(c.fn, a, 3, NULL);
}

static uint32_t io_ex32(uint64_t h, uint64_t buf, uint64_t n, uint64_t ov, uint64_t fn, int write)
{
    uint32_t *o = u32(ov);
    if (!o || !(uint32_t)fn) {
        set_error(87);
        return 0;
    }
    struct { uint64_t internal, internal_high; uint32_t offset, offset_high; uint64_t event; } ov64 =
        { 0, 0, o[2], o[3], 0 };
    struct io32 *c = malloc(sizeof *c);
    if (!c) {
        set_error(8);
        return 0;
    }
    DWORD got = 0;
    void *b = (void *)(uintptr_t)(uint32_t)buf;
    BOOL ok = write ? k32_WriteFile(h32(h), b, (DWORD)n, &got, &ov64) : k32_ReadFile(h32(h), b, (DWORD)n, &got, &ov64);
    DWORD err = ok ? 0 : w64_teb()->last_error;
    if (!ok && (write || (err != 109 /* ERROR_BROKEN_PIPE */ && err != 38 /* ERROR_HANDLE_EOF */))) {
        free(c);
        return 0;
    }
    o[0] = err == 38 ? 0xC0000011u : err ? 0xC000014Bu : 0;     /* STATUS_END_OF_FILE, STATUS_PIPE_BROKEN */
    o[1] = got;
    *c = (struct io32){ (uint32_t)fn, (uint32_t)ov };
    w64_queue_apc_io(io_done32, err, got, c);
    set_error(0);
    return 1;
}

static uint32_t W k32_ReadFileEx32(uint64_t h, uint64_t buf, uint64_t n, uint64_t ov, uint64_t fn)
{
    return io_ex32(h, buf, n, ov, fn, 0);
}

static uint32_t W k32_WriteFileEx32(uint64_t h, uint64_t buf, uint64_t n, uint64_t ov, uint64_t fn)
{
    return io_ex32(h, buf, n, ov, fn, 1);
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
    uint32_t nat = native_of(dll, fname);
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
    /* A function winrun has but cannot pass 32-bit arguments to yet still
     * gets a stub (stopping the program if it is called): packed programs
     * (UPX) look up every import this way and give up on a NULL. */
    void *fn = fn_of(dll, fname);
    if (!fn) {
        pthread_mutex_unlock(&imports_lock);
        set_error(127);
        return 0;
    }
    if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_BATCH - LOW_STUB) / 16) - 1) {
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
    imports[nimports] = (struct import32){ dll, keep, fn, sig_of(fname), is_cdecl(dll, fname) || (sig_of(fname) && sig_of(fname)[0] == 'V') };
    uint32_t at = stub(nimports);
    __atomic_store_n(&nimports, nimports + 1, __ATOMIC_RELEASE);   /* the entry first, then the count */
    pthread_mutex_unlock(&imports_lock);
    return at;
}

/* vulkan32.c: vkGetInstanceProcAddr's answer, a stub for vulkan-1.dll's name */
uint32_t pe32_vk_stub(const char *name)
{
    return k32_GetProcAddress(mod_handle("vulkan-1", 1), (uint64_t)(uintptr_t)name);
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

/* _alldiv and kin: what the compiler calls for 64-bit division and
 * multiplication in 32-bit code (a divisor of 0 faults, as there) */
static uint64_t W nt_alldiv(uint64_t a, uint64_t b) { return (uint64_t)((int64_t)a / (int64_t)b); }
static uint64_t W nt_aulldiv(uint64_t a, uint64_t b) { return a / b; }
static uint64_t W nt_allrem(uint64_t a, uint64_t b) { return (uint64_t)((int64_t)a % (int64_t)b); }
static uint64_t W nt_aullrem(uint64_t a, uint64_t b) { return a % b; }
static uint64_t W nt_allmul(uint64_t a, uint64_t b) { return a * b; }
static uint32_t W crt_p_fmode(void) { return (uint32_t)(uintptr_t)(native + NAT_FMODE); }
static uint32_t W crt_p_commode(void) { return (uint32_t)(uintptr_t)(native + NAT_COMMODE); }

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

static void *u32p(uint64_t a) { return (void *)(uintptr_t)(uint32_t)a; }

struct crt_file;

/* ---- the C runtime of 32-bit programs: the UCRT and vcruntime140 ----
 * A Visual C++ 2015 and later program imports the C runtime from the
 * api-ms-win-crt-* DLLs (ucrtbase) and vcruntime140.dll.  Its startup
 * code (linked into the program) calls _configure_narrow_argv,
 * __p___argc and the like, and _initialize_onexit_table and
 * _register_onexit_function for its atexit list; printf and its kin all
 * go through __stdio_common_vfprintf and friends, with the arguments as
 * a 32-bit va_list.  Those are here: the arguments are widened to what
 * winrun's 64-bit formatter reads (each one 8 bytes; a double stays a
 * double, an int is sign- or zero-extended by its conversion), and FILE
 * pointers are 32-bit stand-ins for winrun's own FILEs.  Functions that
 * take and return plain values and pointers go to winrun's 64-bit ones
 * by their signatures. */

WINAPI int crt___stdio_common_vfprintf(uint64_t opts, struct crt_file *f, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vfwprintf(uint64_t opts, struct crt_file *f, const WCHAR *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsprintf(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsprintf_s(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsnprintf_s(uint64_t opts, char *buf, size_t n, size_t count, const char *fmt,
                                          void *locale, char *ap);
WINAPI int crt___stdio_common_vswprintf(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vswprintf_s(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale,
                                          char *ap);
WINAPI int crt_vfprintf(struct crt_file *f, const char *fmt, char *ap);
WINAPI int crt_vfwprintf(struct crt_file *f, const WCHAR *fmt, char *ap);
WINAPI int crt_vsprintf(char *buf, const char *fmt, char *ap);
WINAPI int crt__vsnprintf(char *buf, size_t n, const char *fmt, char *ap);
WINAPI int crt_vsnprintf(char *buf, size_t n, const char *fmt, char *ap);
WINAPI int crt__vsnwprintf(WCHAR *buf, size_t n, const WCHAR *fmt, char *ap);
WINAPI int crt_vswprintf(WCHAR *buf, const WCHAR *fmt, char *ap);
WINAPI struct crt_file *crt_fopen(const char *path, const char *mode);
WINAPI struct crt_file *crt__wfopen(const WCHAR *path, const WCHAR *mode);
WINAPI int crt_fclose(struct crt_file *f);
WINAPI int crt_fflush(struct crt_file *f);
WINAPI size_t crt_fwrite(const void *p, size_t size, size_t n, struct crt_file *f);
WINAPI size_t crt_fread(void *p, size_t size, size_t n, struct crt_file *f);
WINAPI int crt_fputs(const char *s, struct crt_file *f);
WINAPI char *crt_fgets(char *buf, int n, struct crt_file *f);
WINAPI int crt_fputc(int c, struct crt_file *f);
WINAPI int crt_fgetc(struct crt_file *f);
WINAPI int crt_feof(struct crt_file *f);
WINAPI int crt_ferror(struct crt_file *f);
WINAPI int crt_fseek(struct crt_file *f, long off, int whence);
WINAPI long crt_ftell(struct crt_file *f);
WINAPI int *crt__errno(void);
struct crt_file *crt_stdstream(int i);

/* ---- printf: the 32-bit arguments, widened ---- */

/* The arguments `fmt` reads from the 32-bit va_list ap, as winrun's
 * formatter reads them (8 bytes each). */
static void widen32(const void *fmt, int wide, const uint32_t *ap, uint64_t *out, int max)
{
    int n = 0;
#define FC(i) (wide ? ((const WCHAR *)fmt)[i] : (WCHAR)((const unsigned char *)fmt)[i])
    for (int i = 0; fmt && FC(i) && n < max; i++) {
        if (FC(i) != '%') continue;
        i++;
        if (FC(i) == '%') continue;
        while (FC(i) && strchr("-+ #0'", (char)FC(i)) && FC(i) < 128) i++;      /* flags */
        if (FC(i) == '*') {
            out[n++] = (uint64_t)(int64_t)(int32_t)*ap++;
            i++;
        } else
            while (FC(i) >= '0' && FC(i) <= '9') i++;
        if (FC(i) == '.') {
            i++;
            if (FC(i) == '*') {
                out[n++] = (uint64_t)(int64_t)(int32_t)*ap++;
                i++;
            } else
                while (FC(i) >= '0' && FC(i) <= '9') i++;
        }
        int big = 0;                    /* an 8-byte integer: ll, I64, j */
        for (;; i++) {
            WCHAR c = FC(i);
            if (c == 'l' && FC(i + 1) == 'l') big = 1, i++;
            else if (c == 'I' && FC(i + 1) == '6' && FC(i + 2) == '4') big = 1, i += 2;
            else if (c == 'I' && FC(i + 1) == '3' && FC(i + 2) == '2') i += 2;
            else if (c == 'j') big = 1;
            else if (c == 'h' || c == 'l' || c == 'L' || c == 'w' || c == 'z' || c == 't' || c == 'I' || c == 'N' ||
                     c == 'F')
                ;
            else break;
        }
        WCHAR c = FC(i);
        if (!c) break;
        if (c == 'f' || c == 'F' || c == 'e' || c == 'E' || c == 'g' || c == 'G' || c == 'a' || c == 'A') {
            memcpy(&out[n++], ap, 8);   /* a double: two slots */
            ap += 2;
        } else if (big) {
            out[n++] = ap[0] | (uint64_t)ap[1] << 32;
            ap += 2;
        } else if (c == 'd' || c == 'i') {
            out[n++] = (uint64_t)(int64_t)(int32_t)*ap++;
        } else {
            out[n++] = *ap++;           /* unsigned, a character, a pointer (%s, %p, %n) */
        }
    }
#undef FC
    while (n < max) out[n++] = 0;
}

#define WIDEN(fmt, wide, va) uint64_t wa[64]; widen32(u32p(fmt), wide, (const uint32_t *)u32p(va), wa, 64)

static uint32_t W u32_common_vfprintf(uint64_t opts, uint64_t f, uint64_t fmt, uint64_t loc, uint64_t va)
{
    struct crt_file *c = crt32_file64((uint32_t)f);
    if (!c) return (uint32_t)-1;
    WIDEN(fmt, 0, va);
    return (uint32_t)crt___stdio_common_vfprintf(opts, c, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W u32_common_vfwprintf(uint64_t opts, uint64_t f, uint64_t fmt, uint64_t loc, uint64_t va)
{
    struct crt_file *c = crt32_file64((uint32_t)f);
    if (!c) return (uint32_t)-1;
    WIDEN(fmt, 1, va);
    return (uint32_t)crt___stdio_common_vfwprintf(opts, c, (const WCHAR *)u32p(fmt), NULL, (char *)wa);
}
static uint32_t W u32_common_vsprintf(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va)
{
    WIDEN(fmt, 0, va);
    size_t cap = (uint32_t)n == 0xffffffffu ? (size_t)-1 : (uint32_t)n;
    return (uint32_t)crt___stdio_common_vsprintf(opts, u32p(buf), cap, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W u32_common_vsprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc,
                                        uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt___stdio_common_vsprintf_s(opts, u32p(buf), (uint32_t)n, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W u32_common_vsnprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t count, uint64_t fmt,
                                         uint64_t loc, uint64_t va)
{
    WIDEN(fmt, 0, va);
    size_t cnt = (uint32_t)count == 0xffffffffu ? (size_t)-1 : (uint32_t)count;
    return (uint32_t)crt___stdio_common_vsnprintf_s(opts, u32p(buf), (uint32_t)n, cnt, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W u32_common_vswprintf(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va)
{
    WIDEN(fmt, 1, va);
    size_t cap = (uint32_t)n == 0xffffffffu ? (size_t)-1 : (uint32_t)n;
    return (uint32_t)crt___stdio_common_vswprintf(opts, (WCHAR *)u32p(buf), cap, (const WCHAR *)u32p(fmt), NULL,
                                                  (char *)wa);
}
static uint32_t W u32_common_vswprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t fmt, uint64_t loc,
                                         uint64_t va)
{
    WIDEN(fmt, 1, va);
    return (uint32_t)crt___stdio_common_vswprintf_s(opts, (WCHAR *)u32p(buf), (uint32_t)n, (const WCHAR *)u32p(fmt),
                                                    NULL, (char *)wa);
}

/* msvcrt's: printf(fmt, ...) and the v forms (cdecl varargs: the argument list itself) */
static uint32_t W u32_printf(uint64_t args)
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    WIDEN(a[0], 0, args + 4);
    return (uint32_t)crt_vfprintf(crt_stdstream(1), u32p(a[0]), (char *)wa);
}
static uint32_t W u32_wprintf(uint64_t args)
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    WIDEN(a[0], 1, args + 4);
    return (uint32_t)crt_vfwprintf(crt_stdstream(1), (const WCHAR *)u32p(a[0]), (char *)wa);
}
static uint32_t W u32_fprintf(uint64_t args)
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    struct crt_file *c = crt32_file64((uint32_t)a[0]);
    if (!c) return (uint32_t)-1;
    WIDEN(a[1], 0, args + 8);
    return (uint32_t)crt_vfprintf(c, u32p(a[1]), (char *)wa);
}
static uint32_t W u32_fwprintf(uint64_t args)
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    struct crt_file *c = crt32_file64((uint32_t)a[0]);
    if (!c) return (uint32_t)-1;
    WIDEN(a[1], 1, args + 8);
    return (uint32_t)crt_vfwprintf(c, (const WCHAR *)u32p(a[1]), (char *)wa);
}
static uint32_t W u32_sprintf(uint64_t args)
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    WIDEN(a[1], 0, args + 8);
    return (uint32_t)crt_vsprintf(u32p(a[0]), u32p(a[1]), (char *)wa);
}
static uint32_t W u32_snprintf_ms(uint64_t args)       /* _snprintf: no NUL when it fills the buffer */
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    WIDEN(a[2], 0, args + 12);
    return (uint32_t)crt__vsnprintf(u32p(a[0]), a[1], u32p(a[2]), (char *)wa);
}
static uint32_t W u32_snprintf(uint64_t args)
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    WIDEN(a[2], 0, args + 12);
    return (uint32_t)crt_vsnprintf(u32p(a[0]), a[1], u32p(a[2]), (char *)wa);
}
static uint32_t W u32_swprintf(uint64_t args)          /* swprintf(buf, n, fmt, ...), as in msvcrt since 2005 */
{
    const uint32_t *a = (const uint32_t *)u32p(args);
    WIDEN(a[2], 1, args + 12);
    return (uint32_t)crt__vsnwprintf((WCHAR *)u32p(a[0]), a[1], (const WCHAR *)u32p(a[2]), (char *)wa);
}
static uint32_t W u32_vfprintf(uint64_t f, uint64_t fmt, uint64_t va)
{
    struct crt_file *c = crt32_file64((uint32_t)f);
    if (!c) return (uint32_t)-1;
    WIDEN(fmt, 0, va);
    return (uint32_t)crt_vfprintf(c, u32p(fmt), (char *)wa);
}
static uint32_t W u32_vprintf(uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt_vfprintf(crt_stdstream(1), u32p(fmt), (char *)wa);
}
static uint32_t W u32_vsprintf(uint64_t buf, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt_vsprintf(u32p(buf), u32p(fmt), (char *)wa);
}
static uint32_t W u32_vsnprintf_ms(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt__vsnprintf(u32p(buf), (uint32_t)n, u32p(fmt), (char *)wa);
}
static uint32_t W u32_vsnprintf(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt_vsnprintf(u32p(buf), (uint32_t)n, u32p(fmt), (char *)wa);
}
static uint32_t W u32_vsnwprintf(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 1, va);
    return (uint32_t)crt__vsnwprintf((WCHAR *)u32p(buf), (uint32_t)n, (const WCHAR *)u32p(fmt), (char *)wa);
}

/* ---- the start and the end ---- */

static uint32_t *argc32, *argv32, *wargv32, *env32, *wenv32;   /* cells: a value, or a 32-bit array */

static void args32_init(void)
{
    if (argc32) return;
    extern char **environ;
    int ne = 0;
    while (environ[ne]) ne++;
    uint32_t *cells = h32_alloc(32, 1);
    if (!cells) return;
    cells[0] = (uint32_t)g_argc;
    cells[1] = p32a(strings32(g_argv, g_argc, 0));
    cells[2] = p32a(strings32(g_argv, g_argc, 1));
    cells[3] = p32a(strings32(environ, ne, 0));
    cells[4] = p32a(strings32(environ, ne, 1));
    argv32 = &cells[1], wargv32 = &cells[2], env32 = &cells[3], wenv32 = &cells[4];
    argc32 = &cells[0];
}

static pthread_mutex_t args32_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t *arg_cell(int which)
{
    pthread_mutex_lock(&args32_lock);
    args32_init();
    pthread_mutex_unlock(&args32_lock);
    uint32_t *c[] = { argc32, argv32, wargv32, env32, wenv32 };
    return c[which];
}

static uint32_t W u32_configure_argv(uint64_t mode) { return arg_cell(0) ? 0 : 12; }   /* ENOMEM */
static uint32_t W u32_p_argc(void) { return p32a(arg_cell(0)); }
static uint32_t W u32_p_argv(void) { return p32a(arg_cell(1)); }
static uint32_t W u32_p_wargv(void) { return p32a(arg_cell(2)); }
static uint32_t W u32_p_environ(void) { return p32a(arg_cell(3)); }
static uint32_t W u32_p_wenviron(void) { return p32a(arg_cell(4)); }
static uint32_t W u32_initial_env(void) { return *arg_cell(3); }
static uint32_t W u32_initial_wenv(void) { return *arg_cell(4); }

/* getenv: in the environment the program started with (the C runtime's own copy) */
static uint32_t W u32_getenv(uint64_t name)
{
    const char *n = u32p(name);
    size_t len = n ? strlen(n) : 0;
    const uint32_t *env = (const uint32_t *)u32p(*arg_cell(3));
    for (int i = 0; len && env && env[i]; i++) {
        const char *e = u32p(env[i]);
        if (!strncasecmp(e, n, len) && e[len] == '=') return env[i] + (uint32_t)len + 1;
    }
    return 0;
}

static uint32_t W u32_wgetenv(uint64_t name)
{
    const WCHAR *n = (const WCHAR *)u32p(name);
    size_t len = n ? wlen(n) : 0;
    const uint32_t *env = (const uint32_t *)u32p(*arg_cell(4));
    for (int i = 0; len && env && env[i]; i++) {
        const WCHAR *e = (const WCHAR *)u32p(env[i]);
        size_t k = 0;
        while (k < len && e[k] && wupper(e[k]) == wupper(n[k])) k++;
        if (k == len && e[len] == '=') return env[i] + 2 * ((uint32_t)len + 1);
    }
    return 0;
}


/* atexit and the onexit tables ({first, last, end}: 32-bit pointers) */
static uint32_t atexit32[3];
static pthread_mutex_t atexit32_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t W u32_initialize_onexit_table(uint64_t t)
{
    if (!(uint32_t)t) return (uint32_t)-1;
    memset(u32p(t), 0, 12);
    return 0;
}

static uint32_t onexit_add(uint32_t *t, uint32_t fn)
{
    uint32_t n = t[0] ? (t[1] - t[0]) / 4 : 0, cap = t[0] ? (t[2] - t[0]) / 4 : 0;
    if (n == cap) {
        uint32_t ncap = cap ? cap * 2 : 32;
        uint32_t *a = h32_alloc(ncap * 4, 1);
        if (!a) return (uint32_t)-1;
        if (n) memcpy(a, u32p(t[0]), n * 4);
        t[0] = p32a(a);
        t[2] = t[0] + ncap * 4;
    }
    *(uint32_t *)u32p(t[0] + n * 4) = fn;
    t[1] = t[0] + (n + 1) * 4;
    return 0;
}

static uint32_t W u32_register_onexit_function(uint64_t t, uint64_t fn)
{
    pthread_mutex_lock(&atexit32_lock);
    uint32_t r = (uint32_t)t ? onexit_add((uint32_t *)u32p(t), (uint32_t)fn) : (uint32_t)-1;
    pthread_mutex_unlock(&atexit32_lock);
    return r;
}

/* the functions, last registered first; the table is empty after */
static void onexit_run(uint32_t *t)
{
    for (;;) {
        pthread_mutex_lock(&atexit32_lock);
        uint32_t fn = 0;
        if (t[0] && t[1] > t[0]) {
            t[1] -= 4;
            fn = *(uint32_t *)u32p(t[1]);
        }
        pthread_mutex_unlock(&atexit32_lock);
        if (!fn) break;
        call32(fn, NULL, 0);
    }
}

static uint32_t W u32_execute_onexit_table(uint64_t t)
{
    if ((uint32_t)t) onexit_run((uint32_t *)u32p(t));
    return 0;
}

static uint32_t W u32_atexit(uint64_t fn)
{
    pthread_mutex_lock(&atexit32_lock);
    uint32_t r = onexit_add(atexit32, (uint32_t)fn);
    pthread_mutex_unlock(&atexit32_lock);
    return r;
}

static uint32_t W u32_onexit(uint64_t fn) { return u32_atexit(fn) ? 0 : (uint32_t)fn; }

static uint32_t W u32_cexit(void)
{
    onexit_run(atexit32);
    crt_fflush(NULL);
    return 0;
}

static uint32_t W u32_exit(uint64_t code)
{
    u32_cexit();
    k32_ExitProcess((UINT)code);
}


static uint32_t W u32_seh_filter_exe(uint64_t code, uint64_t ep) { return 0; }    /* EXCEPTION_CONTINUE_SEARCH */
static uint32_t W u32_zero(void) { return 0; }

static uint32_t W u32_invalid_parameter_noreturn(void)
{
    fprintf(stderr, "winrun: 32비트 프로그램이 C 런타임 함수에 잘못된 인자를 주었습니다\n");
    k32_ExitProcess(0xC0000417);       /* STATUS_INVALID_CRUNTIME_PARAMETER */
}

static uint32_t W u32_purecall(void) { cxx_terminate32("순수 가상 함수를 불렀습니다 (_purecall)"); }
static uint32_t W u32_std_terminate(void) { cxx_terminate32("std::terminate"); }

/* vcruntime140's std::exception helpers: {what, own} */
static uint32_t W u32_std_exception_copy(uint64_t src, uint64_t dst)
{
    const uint32_t *s = (const uint32_t *)u32p(src);
    uint32_t *d = (uint32_t *)u32p(dst);
    if (!d) return 0;
    d[0] = d[1] = 0;
    if (!s || !s[0]) return 0;
    if (s[1]) {
        size_t n = strlen(u32p(s[0])) + 1;
        char *c = h32_alloc(n, 0);
        if (!c) return 0;
        memcpy(c, u32p(s[0]), n);
        d[0] = p32a(c);
        d[1] = 1;
    } else d[0] = s[0];
    return 0;
}

static uint32_t W u32_std_exception_destroy(uint64_t p)
{
    uint32_t *d = (uint32_t *)u32p(p);
    if (!d) return 0;
    if (d[1] && d[0]) h32_free(u32p(d[0]));
    d[0] = d[1] = 0;
    return 0;
}

/* __current_exception, __current_exception_context: cells the C++ runtime keeps */
static uint32_t W u32_current_exception(void)
{
    static __thread uint32_t *cells;
    if (!cells) cells = h32_alloc(16, 1);
    return p32a(cells);
}

static uint32_t W u32_current_exception_context(void) { return u32_current_exception() + 4; }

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

/* A 32-bit module's resources (rsrc.c reads them): 0 or the program's
 * base is the program, any other value one of its DLLs (dll32s). */
static int rsrc32(uint32_t m, struct w64_rsrc *r)
{
    r->root = NULL;
    r->size = 0;
    if (!m || m == image32) {
        if (!res_size) return 0;
        r->root = (const uint8_t *)(uintptr_t)(image32 + res_rva);
        r->size = res_size;
        return 1;
    }
    const uint8_t *img;
    uint32_t size;
    if (!dll32_image(m, &img, &size)) return 0;
    return w64_rsrc_at(img, size, r);
}

/* name and type as the program passed them: below 0x10000 a number */
static uint32_t find_resource(uint32_t m, uint32_t name, uint32_t type, uint32_t lang, int wide)
{
    struct w64_rsrc r;
    rsrc32(m, &r);
    return (uint32_t)(uintptr_t)w64_rsrc_find(&r, (const void *)(uintptr_t)type, (const void *)(uintptr_t)name,
                                              (WORD)lang, wide);    /* the data entry: the HRSRC */
}

static uint32_t W k32_FindResourceA(uint64_t m, uint64_t name, uint64_t type)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, 0, 0);
}

static uint32_t W k32_FindResourceW(uint64_t m, uint64_t name, uint64_t type)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, 0, 1);
}

static uint32_t W k32_FindResourceExA(uint64_t m, uint64_t type, uint64_t name, uint64_t lang)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, (uint32_t)lang, 0);
}

static uint32_t W k32_FindResourceExW(uint64_t m, uint64_t type, uint64_t name, uint64_t lang)
{
    return find_resource((uint32_t)m, (uint32_t)name, (uint32_t)type, (uint32_t)lang, 1);
}

/* the data's address: from the base of the module the entry lies in */
static uint32_t W k32_LoadResource(uint64_t m, uint64_t r)
{
    uint32_t e = (uint32_t)r;
    if (!e) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    uint32_t base = dll32_base_at(e);
    if (!base) base = image32;
    return base + *(const uint32_t *)(uintptr_t)e;
}

static uint32_t W k32_LockResource(uint64_t h) { return (uint32_t)h; }

static uint32_t W k32_SizeofResource(uint64_t m, uint64_t r)
{
    if (!(uint32_t)r) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return ((const uint32_t *)(uintptr_t)(uint32_t)r)[1];
}

/* The enumerations, calling the program's 32-bit function back (stdcall):
 * a string it is given is a copy below 4 GiB, in UTF-8 for an A one. */
struct enumres32 {
    uint32_t m, type, name, fn, lp;
    int level, wide;
};

static int visit32(void *ctx, const WCHAR *s, uint32_t id, WORD lang)
{
    const struct enumres32 *e = ctx;
    uint32_t key = id;
    void *copy = NULL;
    if (s) {
        if (e->wide) {
            size_t n = wlen(s);
            copy = h32_alloc(2 * n + 2, 0);
            if (copy) memcpy(copy, s, 2 * n + 2);
        } else {
            char *u = w2u(s, -1);
            size_t n = u ? strlen(u) : 0;
            copy = u ? h32_alloc(n + 1, 0) : NULL;
            if (copy) memcpy(copy, u, n + 1);
            free(u);
        }
        if (!copy) return 0;
        key = (uint32_t)(uintptr_t)copy;
    }
    uint32_t args[5] = { e->m, 0, 0, 0, e->lp };
    int n;
    if (e->level == 0) args[1] = key, args[2] = e->lp, n = 3;
    else if (e->level == 1) args[1] = e->type, args[2] = key, args[3] = e->lp, n = 4;
    else args[1] = e->type, args[2] = e->name, args[3] = lang, n = 5;
    int go = call32(e->fn, args, n) != 0;
    if (copy) h32_free(copy);
    return go;
}

static uint32_t enumres32(int level, int wide, uint64_t m, uint64_t type, uint64_t name, uint64_t fn, uint64_t lp,
                          uint64_t flags, uint64_t lang)
{
    if (!(uint32_t)fn) {
        set_error(ERROR_NOACCESS);
        return 0;
    }
    struct w64_rsrc r;
    rsrc32((uint32_t)m, &r);
    struct enumres32 e = { (uint32_t)m, (uint32_t)type, (uint32_t)name, (uint32_t)fn, (uint32_t)lp, level, wide };
    return (uint32_t)w64_rsrc_enum(&r, level, (const void *)(uintptr_t)(uint32_t)type,
                                   (const void *)(uintptr_t)(uint32_t)name, wide, (DWORD)flags, (WORD)lang, visit32, &e);
}

static uint32_t W k32_EnumResourceTypesW32(uint64_t m, uint64_t fn, uint64_t lp) { return enumres32(0, 1, m, 0, 0, fn, lp, 0, 0); }
static uint32_t W k32_EnumResourceTypesA32(uint64_t m, uint64_t fn, uint64_t lp) { return enumres32(0, 0, m, 0, 0, fn, lp, 0, 0); }
static uint32_t W k32_EnumResourceTypesExW32(uint64_t m, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang)
{
    return enumres32(0, 1, m, 0, 0, fn, lp, fl, lang);
}
static uint32_t W k32_EnumResourceTypesExA32(uint64_t m, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang)
{
    return enumres32(0, 0, m, 0, 0, fn, lp, fl, lang);
}
static uint32_t W k32_EnumResourceNamesW32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp)
{
    return enumres32(1, 1, m, t, 0, fn, lp, 0, 0);
}
static uint32_t W k32_EnumResourceNamesA32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp)
{
    return enumres32(1, 0, m, t, 0, fn, lp, 0, 0);
}
static uint32_t W k32_EnumResourceNamesExW32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang)
{
    return enumres32(1, 1, m, t, 0, fn, lp, fl, lang);
}
static uint32_t W k32_EnumResourceNamesExA32(uint64_t m, uint64_t t, uint64_t fn, uint64_t lp, uint64_t fl, uint64_t lang)
{
    return enumres32(1, 0, m, t, 0, fn, lp, fl, lang);
}
static uint32_t W k32_EnumResourceLanguagesW32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp)
{
    return enumres32(2, 1, m, t, n, fn, lp, 0, 0);
}
static uint32_t W k32_EnumResourceLanguagesA32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp)
{
    return enumres32(2, 0, m, t, n, fn, lp, 0, 0);
}
static uint32_t W k32_EnumResourceLanguagesExW32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp,
                                                 uint64_t fl, uint64_t lang)
{
    return enumres32(2, 1, m, t, n, fn, lp, fl, lang);
}
static uint32_t W k32_EnumResourceLanguagesExA32(uint64_t m, uint64_t t, uint64_t n, uint64_t fn, uint64_t lp,
                                                 uint64_t fl, uint64_t lang)
{
    return enumres32(2, 0, m, t, n, fn, lp, fl, lang);
}

/* gui.c's gui_res_bitmap: a BITMAP resource of the program (inst NULL or
 * its own base), a packed DIB, made a bitmap of cx x cy (0: its size) */
static HANDLE res_bitmap32(HANDLE inst, const WCHAR *name, int cx, int cy)
{
    uint32_t m = (uint32_t)(uintptr_t)inst;
    if ((m && m != image32) || !res_size) {
        set_error(1812);                                /* ERROR_RESOURCE_DATA_NOT_FOUND */
        return NULL;
    }
    uintptr_t n = (uintptr_t)name;
    uint32_t t = rsrc_find(0, 2, NULL, NULL);           /* RT_BITMAP */
    uint32_t e = (t & 0x80000000u) ? rsrc_find(t & 0x7fffffffu, n < 0x10000 ? (uint32_t)n : 0, NULL,
                                               n < 0x10000 ? NULL : name) : 0;
    uint32_t l = (e & 0x80000000u) ? rsrc_find(e & 0x7fffffffu, ~0u, NULL, NULL) : 0;
    if (!l || (l & 0x80000000u) || l + 16 > res_size) {
        set_error(1814);                                /* ERROR_RESOURCE_NAME_NOT_FOUND */
        return NULL;
    }
    const uint32_t *de = (const uint32_t *)(uintptr_t)(image32 + res_rva + l);
    return gdi_bitmap_from_dib((const void *)(uintptr_t)(image32 + de[0]), de[1], NULL, cx, cy);
}

/* RT_STRING: blocks of 16 strings, each a length and that many WCHARs */
static const uint16_t *string_res(uint32_t m, uint32_t id, uint32_t *len)
{
    uint32_t r = find_resource(m, id / 16 + 1, 6, 0, 1);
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
static uint32_t *notify32(const uint8_t *n);

static intptr_t call_dlgproc32(void *proc, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if ((uint64_t)(uintptr_t)hwnd >> 32 || (uint64_t)wp >> 32) return 0;
    uint32_t *nm = NULL;
    if (msg == 0x004E && (uint64_t)lp >> 32 && lp > 0) {          /* WM_NOTIFY from winrun's controls */
        if (!(nm = notify32((const uint8_t *)(uintptr_t)lp))) return 0;
        lp = (LPARAM)(uintptr_t)nm;
    }
    if ((int64_t)lp > 0xffffffffll || (int64_t)lp < -0x80000000ll) return 0;
    uint32_t args[4] = { (uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, (uint32_t)lp };
    intptr_t r = (intptr_t)(int32_t)call32((uint32_t)(uintptr_t)proc, args, 4);
    if (nm) h32_free(nm);
    return r;
}

static const void *dialog_template(uint32_t m, uint32_t name, int wide)
{
    uint32_t r = find_resource(m, name, 5, 0, wide);       /* RT_DIALOG */
    return r ? (const void *)(uintptr_t)k32_LoadResource(m, r) : NULL;
}

static uint32_t dialog_box32(uint64_t m, const void *tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    if (!tmpl) return 0xffffffffu;
    return (uint32_t)gui_dialog_box((HANDLE)(uintptr_t)(uint32_t)m, tmpl, (HANDLE)(uintptr_t)(uint32_t)parent, (void *)(uintptr_t)(uint32_t)proc,
                                    (LPARAM)(uint32_t)lp, call_dlgproc32);
}

static uint32_t create_dialog32(uint64_t m, const void *tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    if (!tmpl) return 0;
    return (uint32_t)(uintptr_t)gui_create_dialog((HANDLE)(uintptr_t)(uint32_t)m, tmpl, (HANDLE)(uintptr_t)(uint32_t)parent,
                                                   (void *)(uintptr_t)(uint32_t)proc, (LPARAM)(uint32_t)lp,
                                                   call_dlgproc32);
}

static uint32_t W u32_DialogBoxParamW(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return dialog_box32(m, dialog_template((uint32_t)m, (uint32_t)name, 1), parent, proc, lp);
}

static uint32_t W u32_DialogBoxParamA(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return dialog_box32(m, dialog_template((uint32_t)m, (uint32_t)name, 0), parent, proc, lp);
}

static uint32_t W u32_DialogBoxIndirectParam(uint64_t m, uint64_t tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return dialog_box32(m, (const void *)(uintptr_t)(uint32_t)tmpl, parent, proc, lp);
}

static uint32_t W u32_CreateDialogParamW(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return create_dialog32(m, dialog_template((uint32_t)m, (uint32_t)name, 1), parent, proc, lp);
}

static uint32_t W u32_CreateDialogParamA(uint64_t m, uint64_t name, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return create_dialog32(m, dialog_template((uint32_t)m, (uint32_t)name, 0), parent, proc, lp);
}

static uint32_t W u32_CreateDialogIndirectParam(uint64_t m, uint64_t tmpl, uint64_t parent, uint64_t proc, uint64_t lp)
{
    return create_dialog32(m, (const void *)(uintptr_t)(uint32_t)tmpl, parent, proc, lp);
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
static uint32_t wsprintf32_ap(void *out, const void *fmt, const uint32_t *ap, int wide)
{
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

static uint32_t wsprintf32(const uint32_t *args, int wide)
{
    return wsprintf32_ap((void *)(uintptr_t)args[0], (const void *)(uintptr_t)args[1], args + 2, wide);
}

static uint32_t W u32_wsprintfW(uint64_t args) { return wsprintf32((const uint32_t *)(uintptr_t)args, 1); }
static uint32_t W u32_wsprintfA(uint64_t args) { return wsprintf32((const uint32_t *)(uintptr_t)args, 0); }

/* wvsprintf: the arguments are a 32-bit va_list, a pointer to them */
static uint32_t W u32_wvsprintfW(uint64_t out, uint64_t fmt, uint64_t ap)
{
    return wsprintf32_ap((void *)(uintptr_t)(uint32_t)out, (const void *)(uintptr_t)(uint32_t)fmt,
                         (const uint32_t *)(uintptr_t)(uint32_t)ap, 1);
}

static uint32_t W u32_wvsprintfA(uint64_t out, uint64_t fmt, uint64_t ap)
{
    return wsprintf32_ap((void *)(uintptr_t)(uint32_t)out, (const void *)(uintptr_t)(uint32_t)fmt,
                         (const uint32_t *)(uintptr_t)(uint32_t)ap, 0);
}

static uint32_t W ole_CoTaskMemRealloc(uint64_t p, uint64_t n)
{
    return (uint32_t)(uintptr_t)h32_realloc((void *)(uintptr_t)(uint32_t)p, (uint32_t)n ? (uint32_t)n : 1);
}

/* the shell's ShellLink is the one class there is (link32_create, below) */
static uint32_t W ole_CoCreateInstance(uint64_t clsid, uint64_t outer, uint64_t ctx, uint64_t iid, uint64_t out)
{
    if ((uint32_t)out) *(uint32_t *)(uintptr_t)(uint32_t)out = 0;
    if ((uint32_t)clsid && (uint32_t)iid && (uint32_t)out && !(uint32_t)outer &&
        !memcmp((const void *)(uintptr_t)(uint32_t)clsid, shlink_clsid, 16))
        return link32_create(iid, out);
    if ((uint32_t)clsid && (uint32_t)iid && (uint32_t)out && !(uint32_t)outer) return gio32_create(clsid, iid, out);
    return 0x80040154u;                                 /* REGDB_E_CLASSNOTREG */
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

static int dll32_image(uint32_t base, const uint8_t **img, uint32_t *size)
{
    struct dll32 *d = dll32_of(base);
    if (!d) return 0;
    *img = d->img;
    *size = d->size;
    return 1;
}

/* the base of the DLL an address lies in, or 0 */
static uint32_t dll32_base_at(uint32_t a)
{
    for (int i = 0; i < ndll32; i++)
        if (a - (uint32_t)(uintptr_t)dll32s[i].img < dll32s[i].size) return (uint32_t)(uintptr_t)dll32s[i].img;
    return 0;
}

static const char *dll32_path(uint32_t base)
{
    struct dll32 *d = base ? dll32_of(base) : NULL;
    return d ? d->path : NULL;
}

/* ---- the crash report (crash.c) for a 32-bit program ---- */

/* the 32-bit module an address lies in: its image, size and name */
static const uint8_t *mod32_at(uint32_t a, uint32_t *size, const char **name)
{
    if (image32 && a - image32 < 0x10000000u) {
        const uint8_t *pe = (const uint8_t *)(uintptr_t)(image32 + *(const uint32_t *)(uintptr_t)(image32 + 0x3c));
        uint32_t sz = ((const struct pe32_opt *)(pe + 24))->size_of_image;
        if (a - image32 < sz) {
            *size = sz;
            *name = strrchr(exe_path, '/') ? strrchr(exe_path, '/') + 1 : exe_path;
            return (const uint8_t *)(uintptr_t)image32;
        }
    }
    uint32_t b = dll32_base_at(a);
    struct dll32 *d = b ? dll32_of(b) : NULL;
    if (!d) return NULL;
    *size = d->size;
    *name = strrchr(d->path, '\\') ? strrchr(d->path, '\\') + 1 : d->path;
    return d->img;
}

/* a 32-bit address as module+offset (export+offset) */
static void addr32_name(char *buf, size_t n, uint32_t a)
{
    uint32_t size = 0;
    const char *name = NULL;
    const uint8_t *img = mod32_at(a, &size, &name);
    if (!img) {
        if (low && a - (uint32_t)(uintptr_t)low < LOW_SIZE) snprintf(buf, n, "0x%08x (winrun's 32-bit call layer)", a);
        else snprintf(buf, n, "0x%08x", a);
        return;
    }
    uint32_t off = 0, rva = a - (uint32_t)(uintptr_t)img;
    const char *ex = w64_export_before(img, size, rva, &off);
    if (ex) snprintf(buf, n, "%s+0x%x (%s+0x%x)", name, rva, ex, off);
    else snprintf(buf, n, "%s+0x%x", name, rva);
}

static void crash_more32(FILE *f)
{
    fprintf(f, "\n32-bit modules:\n");
    if (image32) fprintf(f, "  %08x  %s\n", image32, exe_path);
    for (int i = 0; i < ndll32; i++) fprintf(f, "  %08x  %s\n", (uint32_t)(uintptr_t)dll32s[i].img, dll32s[i].path);
    fprintf(f, "\n32-bit imports winrun doesn't have or can't pass: ");
    int any = 0, n = __atomic_load_n(&nimports, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if ((!imports[i].sig || imports[i].fn == (void *)missing32) && !(imports[i].sig && imports[i].sig[0] == 'L')) {
            fprintf(f, "%s%s!%s", any ? ", " : "", imports[i].dll, imports[i].name);
            any = 1;
        }
    fprintf(f, "%s\n", any ? "" : "(none)");
}

/* rec and ctx may be NULL (a call winrun can't make: no exception) */
static void crash_file32(const char *msg, struct rec32 *rec, uint8_t *ctx)
{
    char path[1200], a[300];
    w64_crash_more = crash_more32;
    FILE *f = w64_crash_open(exe_path, path, sizeof path);
    if (!f) return;
    fprintf(f, "%s", msg);
    uint32_t eip = ctx ? ctx32_get(ctx, C32_EIP) : 0;
    if (rec) {
        addr32_name(a, sizeof a, rec->address);
        fprintf(f, "\nexception 0x%08X at %s (32-bit)\n", rec->code, a);
        for (uint32_t i = 0; i < rec->nparams && i < 4; i++) fprintf(f, "  parameter %u: 0x%x\n", i, rec->info[i]);
    }
    uint32_t *teb = cur_vars ? (uint32_t *)(cur_vars - TB_VARS) : NULL;
    uint32_t lo = ctx ? ctx32_get(ctx, C32_ESP) : cur_vars ? *(uint32_t *)(cur_vars + V_CUR) : 0;
    if (ctx)
        fprintf(f, "\nregisters:\n  eax=%08x ebx=%08x ecx=%08x edx=%08x\n  esi=%08x edi=%08x ebp=%08x esp=%08x\n  eip=%08x\n",
                ctx32_get(ctx, C32_EAX), ctx32_get(ctx, C32_EBX), ctx32_get(ctx, C32_ECX), ctx32_get(ctx, C32_EDX),
                ctx32_get(ctx, C32_ESI), ctx32_get(ctx, C32_EDI), ctx32_get(ctx, C32_EBP), lo, eip);
    uint32_t hi = teb ? teb[1] : 0, lim = teb ? teb[2] : 0;
    if (!hi || lo < lim || lo >= hi || (lo & 3)) {
        fprintf(f, "\nstack: esp is outside the thread's stack (%08x-%08x)\n", lim, hi);
    } else {
        if (hi - lo > 256 * 1024) hi = lo + 256 * 1024;
        fprintf(f, "\nstack at esp:\n");
        for (int i = 0; i < 16 && lo + 4u * (uint32_t)(i + 1) <= hi; i++)
            fprintf(f, "  esp+%02x: %08x\n", 4 * i, ((const uint32_t *)(uintptr_t)lo)[i]);
        fprintf(f, "\nreturn addresses on the stack (innermost first):\n");
        int n = 0;
        for (uint32_t p = lo; p + 4 <= hi && n < 48; p += 4) {
            uint32_t v = *(const uint32_t *)(uintptr_t)p, size;
            const char *name;
            const uint8_t *img = mod32_at(v, &size, &name);
            if (!img || v - (uint32_t)(uintptr_t)img < 0x1000) continue;
            if (!w64_after_call((const uint8_t *)(uintptr_t)v)) continue;
            addr32_name(a, sizeof a, v);
            fprintf(f, "  esp+%05x: %s\n", p - lo, a);
            n++;
        }
        if (!n) fprintf(f, "  (none found)\n");
    }
    w64_crash_tail(f);
    w64_crash_done(f, path);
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

/* whether the DLL is one of the program's own, in its folder */
static int beside(const char *dll)
{
    char *f = dll32_file(dll);
    int ok = f && !access(f, R_OK);
    free(f);
    return ok;
}

/* The C++ library (msvcp32.c) stands in only for a copy the program does
 * not bring (w64_known_dll asks too, for LoadLibrary) */
static int own_cpp(const char *dll)
{
    char b[64];
    w64_dll_base(dll, b, sizeof b);
    return !strncmp(b, "msvcp", 5) && beside(b);
}

/* The program's import from one of its own DLLs, bound at its first call
 * (signature "L"): the DLL is loaded then and its DllMain run, which calls
 * into 32-bit code and so waits until the program runs, and the call goes
 * on into the DLL's function. */
static uint32_t lazy_import(struct import32 *im)
{
    uint32_t base = dll32_load(im->dll);
    uint32_t to = base ? dll32_export(base, im->name, 0) : 0;
    if (!to) {
        fprintf(stderr, "winrun: 32비트 프로그램의 %s에서 %s를 찾지 못했습니다\n", im->dll, im->name);
        exit(127);
    }
    return to;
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
                uint32_t nat = strcmp(fname, "(번호)") ? native_of(dll, fname) : 0;
                if (nat) {
                    *slot = nat;
                    continue;
                }
                pthread_mutex_lock(&imports_lock);
                if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_BATCH - LOW_STUB) / 16) - 1) {
                    pthread_mutex_unlock(&imports_lock);
                    *slot = 0;
                    continue;
                }
                int named = strcmp(fname, "(번호)") != 0;
                imports[nimports] = (struct import32){ dll, fname, named ? fn_of(dll, fname) : NULL, sig_of(fname),
                                                       is_cdecl(dll, fname) || (sig_of(fname) && sig_of(fname)[0] == 'V') };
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


WINAPI int user32_GetClassNameW(HANDLE hwnd, WCHAR *buf, int n);
WINAPI LRESULT user32_SendMessageW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp);
WINAPI LRESULT user32_SendMessageA(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp);
WINAPI HANDLE user32_GetDlgItem(HANDLE dlg, int id);
/* ---- messages with structures, from a 32-bit program to winrun's controls ----
 *
 * The common controls (comctl.c) read and write their structures in the
 * 64-bit layout, where a pointer or a handle takes 8 bytes and makes the
 * fields after it move.  A 32-bit program sends them in the 32-bit
 * layout: the structure is copied to its 64-bit form for the control and
 * what the control writes is copied back.  Text buffers stay where the
 * program has them (a 32-bit address is a valid 64-bit one).  Tree items'
 * handles are below 4 GiB for a 32-bit program (comctl.c), so they pass
 * as they are; TVI_ROOT, TVI_FIRST and the like are sign-extended. */

struct lvitem64 { UINT mask; int item, sub; UINT state, mask_state; uint64_t text; int cap, image; int64_t param; int indent; };
struct lvcol64 { UINT mask; int fmt, cx; uint64_t text; int cap, sub; };
struct tvitem64 { UINT mask; uint64_t item; UINT state, mask_state; uint64_t text; int cap, image, sel_image, children;
                  int64_t param; int integral; UINT state_ex; uint64_t hwnd; int expanded_image, reserved; };
struct tcitem64 { UINT mask, state, mask_state; uint64_t text; int cap, image; int64_t param; };

static uint64_t item64(uint32_t h) { return h >= 0xffff0000u ? (uint64_t)(int64_t)(int32_t)h : h; }

/* LVITEM: mask item sub state statemask text cap image lparam indent (40 bytes of the 32-bit one) */
static void lvitem_in(const uint32_t *s, struct lvitem64 *d)
{
    *d = (struct lvitem64){ s[0], (int)s[1], (int)s[2], s[3], s[4], s[5], (int)s[6], (int)s[7], (int32_t)s[8], (int)s[9] };
}

static void lvitem_out(const struct lvitem64 *d, uint32_t *s)
{
    s[3] = d->state;
    s[6] = (uint32_t)d->cap;
    s[7] = (uint32_t)d->image;
    s[8] = (uint32_t)d->param;
    if (s[0] & 0x10) s[9] = (uint32_t)d->indent;             /* LVIF_INDENT */
}

/* TVITEM(EX): mask item state statemask text cap image selimage children lparam [integral stateex hwnd expimage reserved] */
static void tvitem_in(const uint32_t *s, struct tvitem64 *d, int ex)
{
    *d = (struct tvitem64){ s[0], item64(s[1]), s[2], s[3], s[4], (int)s[5], (int)s[6], (int)s[7], (int)s[8],
                            (int32_t)s[9], ex ? (int)s[10] : 0, ex ? s[11] : 0, ex ? s[12] : 0, ex ? (int)s[13] : 0, 0 };
}

static void tvitem_out(const struct tvitem64 *d, uint32_t *s)
{
    s[2] = d->state;
    s[6] = (uint32_t)d->image;
    s[7] = (uint32_t)d->sel_image;
    s[8] = (uint32_t)d->children;
    s[9] = (uint32_t)d->param;
}

static int class_is(HANDLE hwnd, const char *name)
{
    WCHAR c[64];
    int n = user32_GetClassNameW(hwnd, c, 64);
    for (int i = 0; i < n; i++)
        if (!name[i] || toupper(c[i] < 128 ? c[i] : 0) != toupper((unsigned char)name[i])) return 0;
    return n > 0 && !name[n];
}

static uint32_t send32(HANDLE hwnd, UINT msg, uint32_t wp, uint32_t lp, int wide)
{
    uint32_t *s = (uint32_t *)(uintptr_t)lp;
    LRESULT r;
    if (msg >= 0x1000 && msg < 0x1400 && lp && wide) {
        if (msg >= 0x1000 && msg < 0x1100 && class_is(hwnd, "SysListView32")) {
            switch (msg) {
            case 0x104d: case 0x104c: case 0x104b: case 0x1074: case 0x1073: case 0x102b: {
                /* LVM_INSERTITEMW, SETITEMW, GETITEMW, SETITEMTEXTW, GETITEMTEXTW, SETITEMSTATE */
                struct lvitem64 d;
                lvitem_in(s, &d);
                r = user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
                if (msg == 0x104b || msg == 0x1073) lvitem_out(&d, s);
                return (uint32_t)r;
            }
            case 0x1061: case 0x1060: case 0x105f: {         /* LVM_INSERTCOLUMNW, SETCOLUMNW, GETCOLUMNW */
                struct lvcol64 d = { s[0], (int)s[1], (int)s[2], s[3], (int)s[4], (int)s[5] };
                r = user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
                if (msg == 0x105f) {
                    s[1] = (uint32_t)d.fmt;
                    s[2] = (uint32_t)d.cx;
                    s[5] = (uint32_t)d.sub;
                }
                return (uint32_t)r;
            }
            case 0x1053: {                                   /* LVM_FINDITEMW: LVFINDINFOW */
                struct { UINT flags; uint64_t psz; int64_t param; POINT pt; UINT dir; } d =
                    { s[0], s[1], (int32_t)s[2], { (LONG)s[3], (LONG)s[4] }, s[5] };
                return (uint32_t)user32_SendMessageW(hwnd, msg, (WPARAM)(int32_t)wp, (LPARAM)(uintptr_t)&d);
            }
            }
        } else if (msg >= 0x1100 && msg < 0x1200 && class_is(hwnd, "SysTreeView32")) {
            switch (msg) {
            case 0x1132: {                                   /* TVM_INSERTITEMW: parent, after, TVITEMEXW */
                struct { uint64_t parent, after; struct tvitem64 it; } d = { item64(s[0]), item64(s[1]), { 0 } };
                tvitem_in(s + 2, &d.it, 1);
                return (uint32_t)user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
            }
            case 0x113e: case 0x113f: {                      /* TVM_GETITEMW, TVM_SETITEMW */
                struct tvitem64 d;
                tvitem_in(s, &d, 0);
                r = user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
                if (msg == 0x113e) tvitem_out(&d, s);
                return (uint32_t)r;
            }
            case 0x1111: {                                   /* TVM_HITTEST: point, flags, item */
                struct { POINT pt; UINT flags; uint64_t item; } d = { { (LONG)s[0], (LONG)s[1] }, s[2], 0 };
                r = user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
                s[2] = d.flags;
                s[3] = (uint32_t)d.item;
                return (uint32_t)r;
            }
            case 0x1104: {                                   /* TVM_GETITEMRECT: the item in, the RECT out */
                RECT d;
                uint64_t it = item64(s[0]);
                memcpy(&d, &it, sizeof it);
                r = user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
                memcpy(s, &d, sizeof d);
                return (uint32_t)r;
            }
            }
        } else if (msg >= 0x1300 && msg < 0x1400 && class_is(hwnd, "SysTabControl32")) {
            if (msg == 0x133e || msg == 0x133d || msg == 0x133c) {   /* TCM_INSERTITEMW, SETITEMW, GETITEMW */
                struct tcitem64 d = { s[0], s[1], s[2], s[3], (int)s[4], (int)s[5], (int32_t)s[6] };
                r = user32_SendMessageW(hwnd, msg, (WPARAM)wp, (LPARAM)(uintptr_t)&d);
                if (msg == 0x133c) {
                    s[1] = d.state;
                    s[5] = (uint32_t)d.image;
                    s[6] = (uint32_t)d.param;
                }
                return (uint32_t)r;
            }
        }
    }
    /* a tree item or TVI_ROOT in lParam (TVM_EXPAND, TVM_GETNEXTITEM, TVM_SELECTITEM, TVM_DELETEITEM...) */
    LPARAM l = (LPARAM)lp;
    if (msg >= 0x1100 && msg < 0x1200 && lp >= 0xffff0000u && class_is(hwnd, "SysTreeView32")) l = (LPARAM)(int64_t)(int32_t)lp;
    return (uint32_t)(wide ? user32_SendMessageW(hwnd, msg, (WPARAM)wp, l) : user32_SendMessageA(hwnd, msg, (WPARAM)wp, l));
}

static uint32_t W u32_SendMessageW(uint64_t h, uint64_t msg, uint64_t wp, uint64_t lp)
{
    return send32(h32(h), (UINT)msg, (uint32_t)wp, (uint32_t)lp, 1);
}

static uint32_t W u32_SendMessageA(uint64_t h, uint64_t msg, uint64_t wp, uint64_t lp)
{
    return send32(h32(h), (UINT)msg, (uint32_t)wp, (uint32_t)lp, 0);
}

static uint32_t W u32_SendDlgItemMessageW(uint64_t d, uint64_t id, uint64_t msg, uint64_t wp, uint64_t lp)
{
    HANDLE c = user32_GetDlgItem(h32(d), (int)(int32_t)id);
    return c ? send32(c, (UINT)msg, (uint32_t)wp, (uint32_t)lp, 1) : 0;
}

static uint32_t W u32_SendDlgItemMessageA(uint64_t d, uint64_t id, uint64_t msg, uint64_t wp, uint64_t lp)
{
    HANDLE c = user32_GetDlgItem(h32(d), (int)(int32_t)id);
    return c ? send32(c, (UINT)msg, (uint32_t)wp, (uint32_t)lp, 0) : 0;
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


/* WM_NOTIFY from winrun's controls, for a 32-bit procedure: the NMHDR
 * (hwndFrom, idFrom, code: 24 bytes in 64 bits, 12 in 32) and what
 * follows it in the 32-bit layout, below 4 GiB.  NMTREEVIEW's two items
 * are converted field by field; after another header the fields are
 * 4-byte values in the same order (an LPARAM at the end is cut to 4
 * bytes).  The caller frees it with h32_free. */
static uint32_t *notify32(const uint8_t *n)
{
    uint32_t *o = h32_alloc(128, 1);
    if (!o) return NULL;
    o[0] = (uint32_t)*(const uint64_t *)n;
    o[1] = (uint32_t)*(const uint64_t *)(n + 8);
    o[2] = *(const uint32_t *)(n + 16);
    int code = (int)o[2];
    if (code <= -450 && code >= -458) {                 /* TVN_SELCHANGINGW...TVN_DELETEITEMW: NMTREEVIEWW */
        o[3] = *(const uint32_t *)(n + 24);             /* action */
        for (int k = 0; k < 2; k++) {
            const uint8_t *it = n + 32 + 56 * k;        /* TVITEMW64: mask item state statemask text cap image sel children param */
            uint32_t *d = o + 4 + 10 * k;
            d[0] = *(const uint32_t *)it;
            d[1] = (uint32_t)*(const uint64_t *)(it + 8);
            d[2] = *(const uint32_t *)(it + 16);
            d[3] = *(const uint32_t *)(it + 20);
            d[4] = (uint32_t)*(const uint64_t *)(it + 24);
            memcpy(d + 5, it + 32, 16);                 /* cap image sel children */
            d[9] = (uint32_t)*(const uint64_t *)(it + 48);
        }
        memcpy(o + 24, n + 144, 8);                     /* ptDrag */
    } else {
        memcpy(o + 3, n + 24, 64);
    }
    return o;
}
static intptr_t W wndproc32_bridge(uint64_t p, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if ((uint64_t)(uintptr_t)hwnd >> 32) return user32_DefWindowProcW(hwnd, msg, wp, lp);
    uint32_t args[4] = { (uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, (uint32_t)lp };
    uint32_t *cs = NULL, *nm = NULL;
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
    } else if (msg == 0x004E && high && !((uint64_t)wp >> 32)) {     /* WM_NOTIFY */
        nm = notify32(c64);
        if (!nm) return 0;
        args[3] = (uint32_t)(uintptr_t)nm;
    } else if ((uint64_t)wp >> 32 || (int64_t)lp > 0xffffffffll || (int64_t)lp < -0x80000000ll) {
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    intptr_t r = (intptr_t)(int32_t)call32((uint32_t)p, args, 4);
    if (nm) h32_free(nm);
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
    if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_BATCH - LOW_STUB) / 16) - 1) {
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

static uint32_t W sh32_SHParseDisplayName(uint64_t name, uint64_t bc, uint64_t out, uint64_t want, uint64_t attrs)
{
    const WCHAR *n = (const WCHAR *)(uintptr_t)(uint32_t)name;
    uint32_t *o = (uint32_t *)(uintptr_t)(uint32_t)out, *a = (uint32_t *)(uintptr_t)(uint32_t)attrs;
    if (!n || !o) return 0x80070057u;                   /* E_INVALIDARG */
    if (a) *a = 0;
    *o = make_pidl(n);
    return *o ? 0 : 0x8007000eu;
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

WINAPI DWORD k32_GetProcessId(HANDLE h);
WINAPI DWORD k32_WaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, BOOL all, DWORD ms, BOOL alertable);
WINAPI DWORD user32_MsgWaitForMultipleObjectsEx(DWORD n, const HANDLE *h, DWORD ms, DWORD mask, DWORD flags);
WINAPI BOOL k32_SetWaitableTimer(HANDLE h, const int64_t *due, LONG period, void *fn, void *arg, BOOL resume);
WINAPI BOOL k32_Process32FirstW(HANDLE h, void *e);
WINAPI BOOL k32_Process32NextW(HANDLE h, void *e);
WINAPI BOOL k32_Process32First(HANDLE h, void *e);
WINAPI BOOL k32_Process32Next(HANDLE h, void *e);
WINAPI DWORD k32_K32GetModuleFileNameExW(HANDLE h, HMODULE m, WCHAR *buf, DWORD cap);
WINAPI DWORD k32_K32GetModuleBaseNameW(HANDLE h, HMODULE m, WCHAR *buf, DWORD cap);
WINAPI BOOL k32_QueryFullProcessImageNameW(HANDLE h, DWORD flags, WCHAR *buf, DWORD *size);
WINAPI BOOL k32_QueryFullProcessImageNameA(HANDLE h, DWORD flags, char *buf, DWORD *size);
WINAPI SIZE_T k32_VirtualQuery(const void *addr, void *m, SIZE_T len);
WINAPI BOOL k32_GetLogicalProcessorInformation(uint8_t *buf, DWORD *len);
WINAPI BOOL k32_GetProcessMemoryInfo(HANDLE h, void *pmc, DWORD cb);
WINAPI BOOL k32_SetFileInformationByHandle(HANDLE h, int cls, void *buf, DWORD size);
WINAPI BOOL k32_SetInformationJobObject(HANDLE h, int cls, void *info, DWORD len);
WINAPI BOOL k32_SetConsoleCtrlHandler(void *fn, BOOL add);
WINAPI DWORD k32_FormatMessageA(DWORD flags, const void *src, DWORD id, DWORD lang, char *buf, DWORD size, void *args);
WINAPI LONG shell32_SHGetKnownFolderPath(const void *id, DWORD flags, HANDLE token, WCHAR **out);
WINAPI void ole32_CoTaskMemFree(void *p);
WINAPI WCHAR **shell32_CommandLineToArgvW(const WCHAR *line, int *argc);
WINAPI int ole32_StringFromGUID2(const void *guid, WCHAR *buf, int cap);
WINAPI BOOL user32_TrackMouseEvent(void *t);
WINAPI BOOL user32_GetIconInfo(HANDLE icon, void *ii);
WINAPI HANDLE user32_WindowFromPoint(POINT p);
WINAPI HANDLE user32_ChildWindowFromPoint(HANDLE parent, POINT p);
WINAPI HANDLE user32_MonitorFromPoint(POINT p, DWORD flags);
typedef BOOL(WINAPI *enum_window_fn)(HANDLE, LPARAM);
typedef BOOL(WINAPI *enum_monitor_fn)(HANDLE, HANDLE, RECT *, LPARAM);
WINAPI BOOL user32_EnumWindows(enum_window_fn fn, LPARAM lp);
WINAPI BOOL user32_EnumChildWindows(HANDLE parent, enum_window_fn fn, LPARAM lp);
WINAPI BOOL user32_EnumThreadWindows(DWORD tid, enum_window_fn fn, LPARAM lp);
WINAPI BOOL user32_EnumDisplayMonitors(HANDLE dc, const RECT *clip, enum_monitor_fn fn, LPARAM data);

/* ---- the second sweep's conversions ----
 *
 * Structures that hold pointers or handles have other layouts in 32 bits,
 * so these functions convert them; the rest of the sweep's functions go
 * straight through by their signatures. */

static uint32_t *p32(uint64_t p) { return (uint32_t *)(uintptr_t)(uint32_t)p; }
static int self_process(uint64_t h)
{
    return (int32_t)h == -1 || k32_GetProcessId(h32(h)) == (DWORD)getpid();
}

#define FUTEX32_WAIT 128        /* FUTEX_WAIT | FUTEX_PRIVATE_FLAG */
#define FUTEX32_WAKE 129
static long futex32(uint32_t *a, int op, uint32_t v, const struct timespec *ts)
{
    return syscall(SYS_futex, a, op, v, ts, NULL, 0);
}

static struct timespec *ms_ts(uint32_t ms, struct timespec *ts)
{
    if (ms == 0xffffffffu) return NULL;
    ts->tv_sec = ms / 1000;
    ts->tv_nsec = (long)(ms % 1000) * 1000000;
    return ts;
}

/* Slim reader/writer locks are one pointer, 4 bytes here: the writer bit,
 * a bit that says someone sleeps on the lock, and the readers' count. */
#define SRW32_W 0x80000000u
#define SRW32_SLEEP 0x40000000u
#define SRW32_READERS 0x3fffffffu

static uint32_t W k32_InitializeSRWLock32(uint64_t l) { *p32(l) = 0; return 0; }

static uint32_t W k32_TryAcquireSRWLockExclusive32(uint64_t l)
{
    uint32_t *w = p32(l), v = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!(v & (SRW32_W | SRW32_READERS)))
        if (__atomic_compare_exchange_n(w, &v, v | SRW32_W, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    return 0;
}

static uint32_t W k32_TryAcquireSRWLockShared32(uint64_t l)
{
    uint32_t *w = p32(l), v = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!(v & SRW32_W))
        if (__atomic_compare_exchange_n(w, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    return 0;
}

/* sleep until the word changes from v (with the sleep bit set first) */
static void srw32_sleep(uint32_t *w, uint32_t v)
{
    if (!(v & SRW32_SLEEP) &&
        !__atomic_compare_exchange_n(w, &v, v | SRW32_SLEEP, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;
    futex32(w, FUTEX32_WAIT, v | SRW32_SLEEP, NULL);
}

static uint32_t W k32_AcquireSRWLockExclusive32(uint64_t l)
{
    uint32_t *w = p32(l);
    for (;;) {
        uint32_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (!(v & (SRW32_W | SRW32_READERS))) {
            if (__atomic_compare_exchange_n(w, &v, v | SRW32_W, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
            continue;
        }
        srw32_sleep(w, v);
    }
}

static uint32_t W k32_AcquireSRWLockShared32(uint64_t l)
{
    uint32_t *w = p32(l);
    for (;;) {
        uint32_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (!(v & SRW32_W)) {
            if (__atomic_compare_exchange_n(w, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
            continue;
        }
        srw32_sleep(w, v);
    }
}

/* the last one out clears the sleep bit and wakes every sleeper, who try again */
static uint32_t W k32_ReleaseSRWLockExclusive32(uint64_t l)
{
    uint32_t *w = p32(l);
    if (__atomic_exchange_n(w, 0, __ATOMIC_RELEASE) & SRW32_SLEEP) futex32(w, FUTEX32_WAKE, INT32_MAX, NULL);
    return 0;
}

static uint32_t W k32_ReleaseSRWLockShared32(uint64_t l)
{
    uint32_t *w = p32(l), v = __atomic_sub_fetch(w, 1, __ATOMIC_RELEASE);
    if (v == SRW32_SLEEP && __atomic_compare_exchange_n(w, &v, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        futex32(w, FUTEX32_WAKE, INT32_MAX, NULL);
    return 0;
}

/* Condition variables: 4 bytes, a sequence number (winrun's Wake functions
 * use only the first 4 bytes, so they serve as they are). */
static uint32_t W k32_InitializeConditionVariable32(uint64_t cv) { *p32(cv) = 0; return 0; }

static uint32_t cv32_seq(uint32_t *cv) { return __atomic_load_n(cv, __ATOMIC_ACQUIRE); }

static uint32_t cv32_sleep(uint32_t *cv, uint32_t seq, uint32_t ms)
{
    struct timespec ts;
    long r = futex32(cv, FUTEX32_WAIT, seq, ms_ts(ms, &ts));
    if (r < 0 && errno == ETIMEDOUT) {
        set_error(1460);                                /* ERROR_TIMEOUT */
        return 0;
    }
    return 1;
}

static uint32_t W k32_SleepConditionVariableSRW32(uint64_t cv, uint64_t l, uint64_t ms, uint64_t flags)
{
    uint32_t seq = cv32_seq(p32(cv));
    int shared = (uint32_t)flags & 1;                   /* CONDITION_VARIABLE_LOCKMODE_SHARED */
    if (shared) k32_ReleaseSRWLockShared32(l);
    else k32_ReleaseSRWLockExclusive32(l);
    uint32_t r = cv32_sleep(p32(cv), seq, (uint32_t)ms);
    if (shared) k32_AcquireSRWLockShared32(l);
    else k32_AcquireSRWLockExclusive32(l);
    return r;
}

/* a critical section held more than once is let go of entirely, then taken back as often */
static uint32_t W k32_SleepConditionVariableCS32(uint64_t cv, uint64_t cs, uint64_t ms)
{
    uint32_t seq = cv32_seq(p32(cv)), rec = p32(cs)[2];
    for (uint32_t i = 0; i < rec; i++) k32_LeaveCriticalSection(cs);
    uint32_t r = cv32_sleep(p32(cv), seq, (uint32_t)ms);
    for (uint32_t i = 0; i < rec; i++) k32_EnterCriticalSection(cs);
    return r;
}

/* One-time initialization: INIT_ONCE is 4 bytes, 0 new, 1 running, or
 * the context (its low two bits clear) with 2 when done. */
static uint32_t W k32_InitOnceInitialize32(uint64_t once) { *p32(once) = 0; return 0; }

static uint32_t once32_begin(uint32_t *w, int check_only, int *pending, uint32_t *ctx)
{
    for (;;) {
        uint32_t v = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        if ((v & 3) == 2) {
            *pending = 0;
            *ctx = v & ~3u;
            return 1;
        }
        if (check_only) {
            set_error(31);                              /* ERROR_GEN_FAILURE: not done yet */
            return 0;
        }
        if (v == 0 && __atomic_compare_exchange_n(w, &v, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            *pending = 1;
            return 1;
        }
        if (v == 1) futex32(w, FUTEX32_WAIT, 1, NULL);
    }
}

static void once32_end(uint32_t *w, int ok, uint32_t ctx)
{
    __atomic_store_n(w, ok ? (ctx & ~3u) | 2 : 0, __ATOMIC_RELEASE);
    futex32(w, FUTEX32_WAKE, INT32_MAX, NULL);
}

static uint32_t W k32_InitOnceBeginInitialize32(uint64_t once, uint64_t flags, uint64_t pending, uint64_t ctx)
{
    int pend = 0;
    uint32_t c = 0;
    if (!once32_begin(p32(once), (uint32_t)flags & 1 /* INIT_ONCE_CHECK_ONLY */, &pend, &c)) return 0;
    if ((uint32_t)pending) *p32(pending) = (uint32_t)pend;
    if ((uint32_t)ctx && !pend) *p32(ctx) = c;
    return 1;
}

static uint32_t W k32_InitOnceComplete32(uint64_t once, uint64_t flags, uint64_t ctx)
{
    once32_end(p32(once), !((uint32_t)flags & 4) /* INIT_ONCE_INIT_FAILED */, (uint32_t)ctx);
    return 1;
}

/* the function is the program's: BOOL CALLBACK fn(PINIT_ONCE, PVOID param, PVOID *ctx) */
static uint32_t W k32_InitOnceExecuteOnce32(uint64_t once, uint64_t fn, uint64_t param, uint64_t ctx)
{
    int pend = 0;
    uint32_t c = 0;
    if (!once32_begin(p32(once), 0, &pend, &c)) return 0;
    if (pend) {
        uint32_t *slot = h32_alloc(4, 1);               /* *ctx as the program sees it */
        if (!slot) {
            once32_end(p32(once), 0, 0);
            set_error(8);
            return 0;
        }
        uint32_t args[3] = { (uint32_t)once, (uint32_t)param, (uint32_t)(uintptr_t)slot };
        uint32_t ok = call32((uint32_t)fn, args, 3);
        c = *slot;
        h32_free(slot);
        once32_end(p32(once), ok != 0, c);
        if (!ok) return 0;
    }
    if ((uint32_t)ctx) *p32(ctx) = c;
    return 1;
}

static uint32_t W k32_WaitForMultipleObjectsEx32(uint64_t n, uint64_t hs, uint64_t all, uint64_t ms, uint64_t alertable)
{
    HANDLE h64[64];
    uint32_t c = (uint32_t)n;
    if (c > 64) {
        set_error(87);
        return 0xffffffffu;
    }
    for (uint32_t i = 0; i < c; i++) h64[i] = h32(p32(hs)[i]);
    return k32_WaitForMultipleObjectsEx(c, h64, (BOOL)(uint32_t)all, (DWORD)ms, (BOOL)(uint32_t)alertable);
}

static uint32_t W u32_MsgWaitForMultipleObjectsEx(uint64_t n, uint64_t hs, uint64_t ms, uint64_t mask, uint64_t flags)
{
    HANDLE h[64];
    uint32_t c = (uint32_t)n;
    if (c > 64) { set_error(87); return 0xffffffffu; }
    for (uint32_t i = 0; i < c; i++) h[i] = h32(p32(hs)[i]);
    return user32_MsgWaitForMultipleObjectsEx(c, h, (DWORD)ms, (DWORD)mask, (DWORD)flags);
}

/* ---- Toolhelp in 32-bit layouts ----
 * PROCESSENTRY32W: dwSize, cntUsage, th32ProcessID, th32DefaultHeapID
 * (4 bytes here), th32ModuleID, cntThreads, th32ParentProcessID,
 * pcPriClassBase, dwFlags, then the name at 36 (W: 260 WCHARs, 556 bytes
 * in all; A: 260 bytes, 296). */
struct proc64 {
    uint32_t size, usage, pid, pad;
    uint64_t heap;
    uint32_t module, threads, ppid;
    int32_t pri;
    uint32_t flags;
    uint8_t exe[520];
};

static uint32_t proc32(uint64_t h, uint64_t e, int first, int wide)
{
    uint8_t *o = (uint8_t *)p32(e);
    uint32_t need = wide ? 556 : 296;
    if (!o || *(uint32_t *)o < need) {
        set_error(24);                                  /* ERROR_BAD_LENGTH */
        return 0;
    }
    struct proc64 p;
    memset(&p, 0, sizeof p);
    p.size = wide ? 568 : 304;
    BOOL ok = wide ? (first ? k32_Process32FirstW : k32_Process32NextW)(h32(h), (void *)&p)
                   : (first ? k32_Process32First : k32_Process32Next)(h32(h), (void *)&p);
    if (!ok) return 0;
    uint32_t f[8] = { p.usage, p.pid, (uint32_t)p.heap, p.module, p.threads, p.ppid, (uint32_t)p.pri, p.flags };
    memcpy(o + 4, f, sizeof f);
    memcpy(o + 36, p.exe, wide ? 520 : 260);
    return 1;
}

static uint32_t W k32_Process32FirstW32(uint64_t h, uint64_t e) { return proc32(h, e, 1, 1); }
static uint32_t W k32_Process32NextW32(uint64_t h, uint64_t e) { return proc32(h, e, 0, 1); }
static uint32_t W k32_Process32First32(uint64_t h, uint64_t e) { return proc32(h, e, 1, 0); }
static uint32_t W k32_Process32Next32(uint64_t h, uint64_t e) { return proc32(h, e, 0, 0); }

/* The modules of a 32-bit program: its .exe, then its own DLLs (the
 * system DLLs are winrun's and have no image).  MODULEENTRY32W: dwSize,
 * th32ModuleID, th32ProcessID, GlblcntUsage, ProccntUsage, modBaseAddr,
 * modBaseSize, hModule, szModule[256], szExePath[260] (1064 bytes; the A
 * form 548).  Where a snapshot is in its list goes by its handle. */
static struct { uint32_t h, next; } mod_walk[16];
static pthread_mutex_t mod_walk_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t image32_size(void)
{
    const uint8_t *img = (const uint8_t *)(uintptr_t)image32;
    const struct pe32_opt *o = (const void *)(img + *(const uint32_t *)(img + 0x3c) + 4 + 20);
    return o->size_of_image;
}

static uint32_t mod32(uint64_t h, uint64_t e, int first, int wide)
{
    uint8_t *o = (uint8_t *)p32(e);
    if (!o || *(uint32_t *)o < (wide ? 1064u : 548u)) {
        set_error(24);
        return 0;
    }
    uint32_t hh = (uint32_t)h, i = 0;
    pthread_mutex_lock(&mod_walk_lock);
    int slot = -1;
    for (int k = 0; k < 16 && slot < 0; k++)
        if (mod_walk[k].h == hh) slot = k;
    for (int k = 0; k < 16 && slot < 0; k++)
        if (!mod_walk[k].h || first) slot = k;
    if (slot < 0) slot = 0;
    mod_walk[slot].h = hh;
    if (first) mod_walk[slot].next = 0;
    i = mod_walk[slot].next++;
    pthread_mutex_unlock(&mod_walk_lock);
    if (i > (uint32_t)ndll32) {
        set_error(18);                                  /* ERROR_NO_MORE_FILES */
        return 0;
    }
    uint32_t base = i ? (uint32_t)(uintptr_t)dll32s[i - 1].img : image32;
    uint32_t size = i ? dll32s[i - 1].size : image32_size();
    uint32_t f[7] = { 1, (uint32_t)getpid(), 1, 1, base, size, base };
    memcpy(o + 4, f, sizeof f);
    char *path = module_path(base);
    const char *name = path ? path : "";
    for (const char *c = name; *c; c++)
        if (*c == '\\' || *c == '/') name = c + 1;
    if (wide) {
        size_t n = 0;
        WCHAR *w = u2w(name, -1, &n);
        WCHAR *dst = (WCHAR *)(o + 32);
        if (n > 255) n = 255;
        if (w) memcpy(dst, w, n * 2);
        dst[w ? n : 0] = 0;
        free(w);
        w = u2w(path ? path : "", -1, &n);
        dst = (WCHAR *)(o + 544);
        if (n > 259) n = 259;
        if (w) memcpy(dst, w, n * 2);
        dst[w ? n : 0] = 0;
        free(w);
    } else {
        snprintf((char *)o + 32, 256, "%s", name);
        snprintf((char *)o + 288, 260, "%s", path ? path : "");
    }
    free(path);
    return 1;
}

static uint32_t W k32_Module32FirstW32(uint64_t h, uint64_t e) { return mod32(h, e, 1, 1); }
static uint32_t W k32_Module32NextW32(uint64_t h, uint64_t e) { return mod32(h, e, 0, 1); }
static uint32_t W k32_Module32First32(uint64_t h, uint64_t e) { return mod32(h, e, 1, 0); }
static uint32_t W k32_Module32Next32(uint64_t h, uint64_t e) { return mod32(h, e, 0, 0); }

/* the module whose image holds the address: the program's or one of its DLLs */
static uint32_t module_at(uint32_t a)
{
    if (a >= image32 && a - image32 < image32_size()) return image32;
    for (int i = 0; i < ndll32; i++) {
        uint32_t b = (uint32_t)(uintptr_t)dll32s[i].img;
        if (a >= b && a - b < dll32s[i].size) return b;
    }
    return 0;
}

/* GetModuleHandleEx: FROM_ADDRESS (4) takes an address in the module */
static uint32_t W k32_GetModuleHandleExW32(uint64_t flags, uint64_t name, uint64_t out)
{
    uint32_t m = (uint32_t)flags & 4 ? module_at((uint32_t)name) : k32_GetModuleHandleW(name);
    if ((uint32_t)out) *p32(out) = m;
    if (!m) set_error(126);
    return m != 0;
}

static uint32_t W k32_GetModuleHandleExA32(uint64_t flags, uint64_t name, uint64_t out)
{
    uint32_t m = (uint32_t)flags & 4 ? module_at((uint32_t)name) : k32_GetModuleHandleA(name);
    if ((uint32_t)out) *p32(out) = m;
    if (!m) set_error(126);
    return m != 0;
}

/* The file of a module of this process; another process's goes to winrun's. */
static uint32_t W k32_GetModuleFileNameExW32(uint64_t h, uint64_t m, uint64_t buf, uint64_t cap)
{
    if (!self_process(h))
        return k32_K32GetModuleFileNameExW(h32(h), (HMODULE)(uintptr_t)(uint32_t)m, (WCHAR *)p32(buf), (DWORD)cap);
    return k32_GetModuleFileNameW((uint32_t)m ? m : image32, buf, cap);
}

static uint32_t W k32_GetModuleBaseNameW32(uint64_t h, uint64_t m, uint64_t buf, uint64_t cap)
{
    if (!self_process(h))
        return k32_K32GetModuleBaseNameW(h32(h), (HMODULE)(uintptr_t)(uint32_t)m, (WCHAR *)p32(buf), (DWORD)cap);
    char *path = module_path((uint32_t)m ? (uint32_t)m : image32);
    if (!path) {
        set_error(126);
        return 0;
    }
    const char *b = path;
    for (const char *c = path; *c; c++)
        if (*c == '\\' || *c == '/') b = c + 1;
    size_t n = 0;
    WCHAR *w = u2w(b, -1, &n);
    free(path);
    uint32_t len = (uint32_t)n, c = (uint32_t)cap;
    if (!w || !c) {
        free(w);
        return 0;
    }
    if (len >= c) len = c - 1;
    memcpy(p32(buf), w, 2 * len);
    ((WCHAR *)p32(buf))[len] = 0;
    free(w);
    return len;
}

static uint32_t W k32_QueryFullProcessImageNameW32(uint64_t h, uint64_t flags, uint64_t buf, uint64_t size)
{
    if (!self_process(h))
        return k32_QueryFullProcessImageNameW(h32(h), (DWORD)flags, (WCHAR *)p32(buf), (DWORD *)p32(size));
    uint32_t cap = *p32(size), n = k32_GetModuleFileNameW(image32, buf, cap);
    if (!n || n >= cap) {
        set_error(122);
        return 0;
    }
    *p32(size) = n;
    return 1;
}

static uint32_t W k32_QueryFullProcessImageNameA32(uint64_t h, uint64_t flags, uint64_t buf, uint64_t size)
{
    if (!self_process(h))
        return k32_QueryFullProcessImageNameA(h32(h), (DWORD)flags, (char *)p32(buf), (DWORD *)p32(size));
    uint32_t cap = *p32(size), n = k32_GetModuleFileNameA(image32, buf, cap);
    if (!n || n >= cap) {
        set_error(122);
        return 0;
    }
    *p32(size) = n;
    return 1;
}

/* EnumProcessModules: 32-bit handles, the .exe first */
static uint32_t W k32_EnumProcessModules32(uint64_t h, uint64_t mods_out, uint64_t cb, uint64_t needed)
{
    if (!self_process(h)) {
        set_error(299);                                 /* ERROR_PARTIAL_COPY, as a 32-bit caller gets for a 64-bit process */
        return 0;
    }
    uint32_t n = 1 + (uint32_t)ndll32, room = (uint32_t)cb / 4;
    for (uint32_t i = 0; i < n && i < room; i++)
        p32(mods_out)[i] = i ? (uint32_t)(uintptr_t)dll32s[i - 1].img : image32;
    if ((uint32_t)needed) *p32(needed) = 4 * n;
    return 1;
}

/* No WoW64 file system redirection here: System32 is the only one. */
static uint32_t W k32_Wow64DisableWow64FsRedirection32(uint64_t old)
{
    if ((uint32_t)old) *p32(old) = 0;
    return 1;
}

static uint32_t W k32_GetSystemWow64DirectoryW32(uint64_t buf, uint64_t cap)
{
    static const char dir[] = "C:\\Windows\\SysWOW64";
    uint32_t n = sizeof dir - 1;
    if ((uint32_t)cap <= n) return n + 1;
    for (uint32_t i = 0; i <= n; i++) ((WCHAR *)p32(buf))[i] = (WCHAR)dir[i];
    return n;
}

static uint32_t W k32_GetSystemWow64DirectoryA32(uint64_t buf, uint64_t cap)
{
    static const char dir[] = "C:\\Windows\\SysWOW64";
    uint32_t n = sizeof dir - 1;
    if ((uint32_t)cap <= n) return n + 1;
    memcpy(p32(buf), dir, n + 1);
    return n;
}

/* MEMORY_BASIC_INFORMATION, 28 bytes here: BaseAddress, AllocationBase,
 * AllocationProtect, RegionSize, State, Protect, Type */
struct mbi64 {
    uint64_t base, alloc_base;
    uint32_t alloc_protect, pad;
    uint64_t size;
    uint32_t state, protect, type, pad2;
};

static uint32_t W k32_VirtualQuery32(uint64_t addr, uint64_t out, uint64_t len)
{
    struct mbi64 m;
    if ((uint32_t)len < 28) {
        set_error(24);
        return 0;
    }
    if (!k32_VirtualQuery((const void *)(uintptr_t)(uint32_t)addr, (void *)&m, sizeof m)) return 0;
    if (m.base + m.size > 0x100000000ull) m.size = 0x100000000ull - m.base;
    uint32_t v[7] = { (uint32_t)m.base, (uint32_t)m.alloc_base, m.alloc_protect, (uint32_t)m.size, m.state, m.protect,
                      m.type };
    memcpy(p32(out), v, sizeof v);
    return 28;
}

static uint32_t W k32_VirtualQueryEx32(uint64_t h, uint64_t addr, uint64_t out, uint64_t len)
{
    if (!self_process(h)) {
        set_error(5);                                   /* ERROR_ACCESS_DENIED */
        return 0;
    }
    return k32_VirtualQuery32(addr, out, len);
}

/* another process's memory: no */
static uint32_t W k32_VirtualAllocEx32(uint64_t h, uint64_t a, uint64_t n, uint64_t type, uint64_t prot)
{
    if (self_process(h)) return k32_VirtualAlloc(a, n, type, prot);
    set_error(5);
    return 0;
}

static uint32_t W k32_VirtualFreeEx32(uint64_t h, uint64_t a, uint64_t n, uint64_t type)
{
    if (self_process(h)) return k32_VirtualFree(a, n, type);
    set_error(5);
    return 0;
}

static uint32_t W k32_VirtualProtectEx32(uint64_t h, uint64_t a, uint64_t n, uint64_t prot, uint64_t old)
{
    if (self_process(h)) return k32_VirtualProtect(a, n, prot, old);
    set_error(5);
    return 0;
}


/* the calling 32-bit thread's stack, from its thread block */
static uint32_t W k32_GetCurrentThreadStackLimits32(uint64_t low_out, uint64_t high_out)
{
    const uint32_t *teb = cur_vars ? (const uint32_t *)(cur_vars - TB_VARS) : NULL;
    if ((uint32_t)low_out) *p32(low_out) = teb ? teb[2] : 0;
    if ((uint32_t)high_out) *p32(high_out) = teb ? teb[1] : 0;
    return 0;
}

/* SYSTEM_LOGICAL_PROCESSOR_INFORMATION: a 4-byte ProcessorMask here, 24 bytes each */
static uint32_t W k32_GetLogicalProcessorInformation32(uint64_t buf, uint64_t len)
{
    if (!(uint32_t)len) {
        set_error(87);
        return 0;
    }
    DWORD n64 = 0;
    k32_GetLogicalProcessorInformation(NULL, &n64);
    uint8_t *t = n64 ? malloc(n64) : NULL;
    if (!t || !k32_GetLogicalProcessorInformation(t, &n64)) {
        free(t);
        set_error(8);
        return 0;
    }
    uint32_t count = n64 / 32, need = 24 * count;
    if (!(uint32_t)buf || *p32(len) < need) {
        free(t);
        *p32(len) = need;
        set_error(122);
        return 0;
    }
    uint8_t *o = (uint8_t *)p32(buf);
    for (uint32_t i = 0; i < count; i++) {
        memcpy(o + 24 * i, t + 32 * i, 4);              /* the mask's low half */
        memcpy(o + 24 * i + 4, t + 32 * i + 8, 4);      /* the relation */
        memcpy(o + 24 * i + 8, t + 32 * i + 16, 16);    /* and its union, 8-aligned in both */
    }
    free(t);
    *p32(len) = need;
    return 1;
}

/* PROCESS_MEMORY_COUNTERS(_EX): cb, PageFaultCount, then SIZE_Ts (4 bytes here) */
static uint32_t W k32_GetProcessMemoryInfo32(uint64_t h, uint64_t pmc, uint64_t cb)
{
    uint32_t c = (uint32_t)cb;
    if (c < 40) {
        set_error(24);
        return 0;
    }
    uint64_t m[10] = { 0 };
    uint32_t *m32 = (uint32_t *)m;
    m32[0] = 80;
    if (!k32_GetProcessMemoryInfo(h32(h), m, 80)) return 0;
    uint32_t *o = p32(pmc);
    o[1] = m32[1];
    uint32_t fields = c >= 44 ? 9 : 8;
    for (uint32_t i = 0; i < fields; i++) o[2 + i] = m[1 + i] > 0xffffffffu ? 0xffffffffu : (uint32_t)m[1 + i];
    return 1;
}

static uint32_t W k32_GetProcessHeaps32(uint64_t n, uint64_t out)
{
    if ((uint32_t)n && (uint32_t)out) *p32(out) = HEAP32;
    return 1;
}

static uint32_t W k32_HeapCompact32(uint64_t h, uint64_t flags) { return 1u << 20; }

/* HeapCompatibilityInformation (0): 2, the low-fragmentation heap */
static uint32_t W k32_HeapQueryInformation32(uint64_t h, uint64_t cls, uint64_t buf, uint64_t len, uint64_t ret)
{
    if ((uint32_t)ret) *p32(ret) = 4;
    if ((uint32_t)cls != 0 || (uint32_t)len < 4) {
        set_error((uint32_t)cls ? 87 : 24);
        return 0;
    }
    *p32(buf) = 2;
    return 1;
}

/* FILE_RENAME_INFO (classes 3 and 22) holds a handle: ReplaceIfExists or
 * Flags at 0, RootDirectory at 4, FileNameLength at 8, FileName at 12 */
static uint32_t W k32_SetFileInformationByHandle32(uint64_t h, uint64_t cls, uint64_t buf, uint64_t size)
{
    uint32_t c = (uint32_t)cls;
    if (c != 3 && c != 22)
        return k32_SetFileInformationByHandle(h32(h), (int)c, p32(buf), (DWORD)size);
    const uint8_t *in = (const uint8_t *)p32(buf);
    uint32_t len;
    memcpy(&len, in + 8, 4);
    if ((uint32_t)size < 12 || len > (uint32_t)size - 12) {
        set_error(87);
        return 0;
    }
    uint8_t *t = calloc(1, 24 + len);
    if (!t) {
        set_error(8);
        return 0;
    }
    memcpy(t, in, 4);
    uint64_t root = (uint64_t)(int64_t)*(const int32_t *)(in + 4);
    memcpy(t + 8, &root, 8);
    memcpy(t + 16, &len, 4);
    memcpy(t + 20, in + 12, len);
    BOOL r = k32_SetFileInformationByHandle(h32(h), (int)c, t, 24 + len);
    free(t);
    return (uint32_t)r;
}

/* JOBOBJECT_(EXTENDED_)LIMIT_INFORMATION: only LimitFlags (at 16 in
 * either layout) is used here, so that is what is passed on */
static uint32_t W k32_SetInformationJobObject32(uint64_t h, uint64_t cls, uint64_t buf, uint64_t len)
{
    uint32_t c = (uint32_t)cls;
    if (c != 2 && c != 9) return 1;                     /* others are taken and change nothing */
    if ((uint32_t)len < 20) {
        set_error(24);
        return 0;
    }
    uint8_t t[144] = { 0 };
    memcpy(t + 16, (const uint8_t *)p32(buf) + 16, 4);
    return k32_SetInformationJobObject(h32(h), (int)c, t, c == 9 ? 144 : 64);
}

/* A Ctrl+C handler would be a 32-bit function: kept out, as if added
 * (Ctrl+C ends the program); NULL asks to ignore Ctrl+C, and does. */
static uint32_t W k32_SetConsoleCtrlHandler32(uint64_t fn, uint64_t add)
{
    if (!(uint32_t)fn) return k32_SetConsoleCtrlHandler(NULL, (BOOL)(uint32_t)add);
    return 1;
}

/* FormatMessageA, as the W form above: inserts are not filled in */
static uint32_t W k32_FormatMessage32A(uint64_t flags, uint64_t src, uint64_t id, uint64_t lang, uint64_t buf,
                                       uint64_t size, uint64_t args)
{
    DWORD f = (DWORD)flags | 0x200;
    if (!(f & 0x100))
        return k32_FormatMessageA(f, (const void *)(uintptr_t)(uint32_t)src, (DWORD)id, (DWORD)lang,
                                  (char *)p32(buf), (DWORD)size, NULL);
    char *t = NULL;
    DWORD n = k32_FormatMessageA(f, (const void *)(uintptr_t)(uint32_t)src, (DWORD)id, (DWORD)lang, (char *)&t,
                                 (DWORD)size, NULL);
    if (!n || !t || !(uint32_t)buf) return 0;
    char *low32 = h32_alloc((size_t)n + 1, 0);
    if (!low32) { set_error(8); return 0; }
    memcpy(low32, t, (size_t)n + 1);
    void *lf = w64_export_fn("kernel32", "LocalFree");
    if (lf) ((uint64_t (W *)(uint64_t))lf)((uint64_t)(uintptr_t)t);
    *p32(buf) = (uint32_t)(uintptr_t)low32;
    return n;
}

/* ---- shell32, shlwapi and ole32 answers allocated below 4 GiB ---- */

/* SHGetKnownFolderPath: the path in CoTaskMemAlloc's memory (below 4 GiB here) */
static uint32_t W sh32_SHGetKnownFolderPath(uint64_t id, uint64_t flags, uint64_t token, uint64_t out)
{
    if (!(uint32_t)out) return 0x80070057u;
    *p32(out) = 0;
    WCHAR *w = NULL;
    LONG r = shell32_SHGetKnownFolderPath((const void *)(uintptr_t)(uint32_t)id, (DWORD)flags, h32(token), &w);
    if (r < 0 || !w) return (uint32_t)r;
    size_t n = 0;
    while (w[n]) n++;
    WCHAR *low32 = h32_alloc(2 * (n + 1), 0);
    if (low32) memcpy(low32, w, 2 * (n + 1));
    ole32_CoTaskMemFree(w);
    if (!low32) return 0x8007000eu;                     /* E_OUTOFMEMORY */
    *p32(out) = (uint32_t)(uintptr_t)low32;
    return 0;
}

/* an interface there is no object for (three arguments, the last the out pointer) */
static uint32_t W sh32_NoObject3(uint64_t a, uint64_t b, uint64_t out)
{
    if ((uint32_t)out) *p32(out) = 0;
    return 0x80004001u;                                 /* E_NOTIMPL */
}

/* CommandLineToArgvW: one LocalAlloc block below 4 GiB, the pointers then the strings */
static uint32_t W sh32_CommandLineToArgvW(uint64_t line, uint64_t argc_out)
{
    int argc = 0;
    WCHAR **v = shell32_CommandLineToArgvW((const WCHAR *)p32(line), &argc);
    if (!v) return 0;
    size_t total = 4 * ((size_t)argc + 1);
    for (int i = 0; i < argc; i++) {
        size_t n = 0;
        while (v[i][n]) n++;
        total += 2 * (n + 1);
    }
    uint8_t *b = h32_alloc(total, 0);
    if (b) {
        uint32_t *ptrs = (uint32_t *)b;
        uint8_t *s = b + 4 * ((size_t)argc + 1);
        for (int i = 0; i < argc; i++) {
            size_t n = 0;
            while (v[i][n]) n++;
            memcpy(s, v[i], 2 * (n + 1));
            ptrs[i] = (uint32_t)(uintptr_t)s;
            s += 2 * (n + 1);
        }
        ptrs[argc] = 0;
    } else set_error(8);
    void *lf = w64_export_fn("kernel32", "LocalFree");  /* the 64-bit one's block */
    if (lf) ((uint64_t (W *)(uint64_t))lf)((uint64_t)(uintptr_t)v);
    if (!b) return 0;
    if ((uint32_t)argc_out) *p32(argc_out) = (uint32_t)argc;
    return (uint32_t)(uintptr_t)b;
}

/* StrDup: LocalAlloc's memory, as Windows does */
static uint32_t W sw32_StrDupA(uint64_t s)
{
    const char *in = (const char *)p32(s);
    if (!in) return 0;
    size_t n = strlen(in) + 1;
    char *o = h32_alloc(n, 0);
    if (o) memcpy(o, in, n);
    return (uint32_t)(uintptr_t)o;
}

static uint32_t W sw32_StrDupW(uint64_t s)
{
    const WCHAR *in = (const WCHAR *)p32(s);
    if (!in) return 0;
    size_t n = 0;
    while (in[n]) n++;
    WCHAR *o = h32_alloc(2 * (n + 1), 0);
    if (o) memcpy(o, in, 2 * (n + 1));
    return (uint32_t)(uintptr_t)o;
}

/* StringFromCLSID and StringFromIID: "{...}" in CoTaskMemAlloc's memory */
static uint32_t W ole32_StringFromCLSID32(uint64_t id, uint64_t out)
{
    if (!(uint32_t)out) return 0x80070057u;
    WCHAR *w = h32_alloc(2 * 39, 0);
    if (!w) return 0x8007000eu;
    if (ole32_StringFromGUID2((const void *)(uintptr_t)(uint32_t)id, w, 39) != 39) {
        h32_free(w);
        return 0x80070057u;
    }
    *p32(out) = (uint32_t)(uintptr_t)w;
    return 0;
}

/* ---- user32: structures with handles, POINTs by value, callbacks ---- */

/* TRACKMOUSEEVENT: cbSize, dwFlags, hwndTrack, dwHoverTime (16 bytes here) */
static uint32_t W u32_TrackMouseEvent(uint64_t t)
{
    uint32_t *in = p32(t);
    if (!in || in[0] < 16) {
        set_error(87);
        return 0;
    }
    struct { DWORD cb, flags; HANDLE hwnd; DWORD hover; } e = { 24, in[1], h32(in[2]), in[3] };
    return (uint32_t)user32_TrackMouseEvent((void *)&e);
}

/* ICONINFO: fIcon, xHotspot, yHotspot, hbmMask, hbmColor (20 bytes here) */
static uint32_t W u32_GetIconInfo(uint64_t icon, uint64_t out)
{
    struct { BOOL icon; DWORD x, y; HANDLE mask, color; } ii;
    BOOL r = user32_GetIconInfo(h32(icon), (void *)&ii);
    uint32_t *o = p32(out);
    if (o) {
        o[0] = (uint32_t)ii.icon;
        o[1] = ii.x;
        o[2] = ii.y;
        o[3] = (uint32_t)(uintptr_t)ii.mask;
        o[4] = (uint32_t)(uintptr_t)ii.color;
    }
    return (uint32_t)r;
}

/* a POINT by value is two stack slots here, one register in 64 bits */
static uint32_t W u32_WindowFromPoint(uint64_t x, uint64_t y)
{
    return (uint32_t)(uintptr_t)user32_WindowFromPoint((POINT){ (LONG)(int32_t)x, (LONG)(int32_t)y });
}

static uint32_t W u32_ChildWindowFromPoint(uint64_t parent, uint64_t x, uint64_t y)
{
    return (uint32_t)(uintptr_t)user32_ChildWindowFromPoint(h32(parent), (POINT){ (LONG)(int32_t)x, (LONG)(int32_t)y });
}

static uint32_t W u32_MonitorFromPoint(uint64_t x, uint64_t y, uint64_t flags)
{
    return (uint32_t)(uintptr_t)user32_MonitorFromPoint((POINT){ (LONG)(int32_t)x, (LONG)(int32_t)y }, (DWORD)flags);
}

/* Enumerations call the program's 32-bit function for each window (or
 * monitor) through call32. */
struct enum32 { uint32_t fn, lp; };

static WINAPI BOOL enum_window32(HANDLE hwnd, LPARAM lp)
{
    const struct enum32 *e = (const struct enum32 *)lp;
    uint32_t args[2] = { (uint32_t)(uintptr_t)hwnd, e->lp };
    return call32(e->fn, args, 2) != 0;
}

static uint32_t W u32_EnumWindows(uint64_t fn, uint64_t lp)
{
    struct enum32 e = { (uint32_t)fn, (uint32_t)lp };
    return (uint32_t)user32_EnumWindows(enum_window32, (LPARAM)&e);
}

static uint32_t W u32_EnumChildWindows(uint64_t parent, uint64_t fn, uint64_t lp)
{
    struct enum32 e = { (uint32_t)fn, (uint32_t)lp };
    return (uint32_t)user32_EnumChildWindows(h32(parent), enum_window32, (LPARAM)&e);
}

static uint32_t W u32_EnumThreadWindows(uint64_t tid, uint64_t fn, uint64_t lp)
{
    struct enum32 e = { (uint32_t)fn, (uint32_t)lp };
    return (uint32_t)user32_EnumThreadWindows((DWORD)tid, enum_window32, (LPARAM)&e);
}

/* MONITORENUMPROC(hmon, hdc, RECT *, lp): the rectangle copied below 4 GiB */
static WINAPI BOOL enum_monitor32(HANDLE mon, HANDLE dc, RECT *r, LPARAM lp)
{
    const struct enum32 *e = (const struct enum32 *)lp;
    RECT *low32 = h32_alloc(sizeof *low32, 1);
    if (low32 && r) *low32 = *r;
    uint32_t args[4] = { (uint32_t)(uintptr_t)mon, (uint32_t)(uintptr_t)dc, (uint32_t)(uintptr_t)low32, e->lp };
    BOOL go = call32(e->fn, args, 4) != 0;
    h32_free(low32);
    return go;
}

static uint32_t W u32_EnumDisplayMonitors(uint64_t dc, uint64_t clip, uint64_t fn, uint64_t lp)
{
    struct enum32 e = { (uint32_t)fn, (uint32_t)lp };
    return (uint32_t)user32_EnumDisplayMonitors(h32(dc), (const RECT *)p32(clip), enum_monitor32, (LPARAM)&e);
}

/* ---- security descriptors in their 32-bit absolute form ----
 * Absolute: Revision, Sbz1, Control, then Owner, Group, Sacl and Dacl as
 * 4-byte pointers (20 bytes; 40 in 64 bits).  The self-relative form
 * (Control has SE_SELF_RELATIVE, 0x8000) holds offsets and is the same in
 * both, so winrun's functions take it as it is; an absolute one is
 * widened for them, and what they set narrowed back. */
struct sd64 {
    uint8_t revision, sbz1;
    uint16_t control;
    uint32_t pad;
    uint64_t owner, group, sacl, dacl;
};

WINAPI BOOL advapi32_IsValidSecurityDescriptor(const void *sd);
WINAPI DWORD advapi32_GetSecurityDescriptorLength(const void *sd);
WINAPI BOOL advapi32_MakeSelfRelativeSD(const void *sd, uint8_t *out, DWORD *len);
WINAPI BOOL advapi32_GetSecurityDescriptorControl(const void *sd, WORD *control, DWORD *rev);
WINAPI BOOL advapi32_SetSecurityDescriptorControl(void *sd, WORD mask, WORD bits);
WINAPI BOOL advapi32_GetSecurityDescriptorOwner(const void *sd, uint8_t **sid, BOOL *def);
WINAPI BOOL advapi32_GetSecurityDescriptorGroup(const void *sd, uint8_t **sid, BOOL *def);
WINAPI BOOL advapi32_GetSecurityDescriptorDacl(const void *sd, BOOL *present, uint8_t **acl, BOOL *def);
WINAPI BOOL advapi32_GetSecurityDescriptorSacl(const void *sd, BOOL *present, uint8_t **acl, BOOL *def);
WINAPI BOOL advapi32_SetSecurityDescriptorOwner(void *sd, uint8_t *sid, BOOL def);
WINAPI BOOL advapi32_SetSecurityDescriptorGroup(void *sd, uint8_t *sid, BOOL def);
WINAPI BOOL advapi32_SetSecurityDescriptorDacl(void *sd, BOOL present, uint8_t *acl, BOOL def);
WINAPI BOOL advapi32_SetSecurityDescriptorSacl(void *sd, BOOL present, uint8_t *acl, BOOL def);

/* the descriptor to hand winrun: the program's own if self-relative, else t widened from it */
static void *sd_in(uint64_t p, struct sd64 *t)
{
    uint8_t *s = (uint8_t *)p32(p);
    if (!s || (*(uint16_t *)(s + 2) & 0x8000)) return s;
    const uint32_t *q = (const uint32_t *)s;
    *t = (struct sd64){ s[0], s[1], *(uint16_t *)(s + 2), 0, q[1], q[2], q[3], q[4] };
    return t;
}

static void sd_out(uint64_t p, const struct sd64 *t, const void *passed)
{
    uint8_t *s = (uint8_t *)p32(p);
    if (passed != t) return;
    s[0] = t->revision;
    s[1] = t->sbz1;
    memcpy(s + 2, &t->control, 2);
    uint32_t q[4] = { (uint32_t)t->owner, (uint32_t)t->group, (uint32_t)t->sacl, (uint32_t)t->dacl };
    memcpy(s + 4, q, sizeof q);
}

static uint32_t W a32_InitializeSecurityDescriptor(uint64_t sd, uint64_t rev)
{
    if ((uint32_t)rev != 1) {
        set_error(1305);                                /* ERROR_UNKNOWN_REVISION */
        return 0;
    }
    memset(p32(sd), 0, 20);
    *(uint8_t *)p32(sd) = 1;
    return 1;
}

static uint32_t W a32_IsValidSecurityDescriptor(uint64_t sd)
{
    struct sd64 t;
    return (uint32_t)advapi32_IsValidSecurityDescriptor(sd_in(sd, &t));
}

static uint32_t W a32_GetSecurityDescriptorLength(uint64_t sd)
{
    struct sd64 t;
    void *s = sd_in(sd, &t);
    uint32_t n = advapi32_GetSecurityDescriptorLength(s);
    return s == &t ? n : n;                             /* the self-relative size: the same in both */
}

static uint32_t W a32_MakeSelfRelativeSD(uint64_t sd, uint64_t out, uint64_t len)
{
    struct sd64 t;
    return (uint32_t)advapi32_MakeSelfRelativeSD(sd_in(sd, &t), (uint8_t *)p32(out), (DWORD *)p32(len));
}

static uint32_t W a32_GetSecurityDescriptorControl(uint64_t sd, uint64_t control, uint64_t rev)
{
    struct sd64 t;
    return (uint32_t)advapi32_GetSecurityDescriptorControl(sd_in(sd, &t), (WORD *)p32(control), (DWORD *)p32(rev));
}

static uint32_t W a32_SetSecurityDescriptorControl(uint64_t sd, uint64_t mask, uint64_t bits)
{
    struct sd64 t;
    void *s = sd_in(sd, &t);
    BOOL r = advapi32_SetSecurityDescriptorControl(s, (WORD)mask, (WORD)bits);
    sd_out(sd, &t, s);
    return (uint32_t)r;
}

/* the owner or group: which 0 or 1; the SID comes back as a 4-byte pointer */
static uint32_t sd_get_sid(uint64_t sd, uint64_t sid, uint64_t def, int which)
{
    struct sd64 t;
    uint8_t *p = NULL;
    BOOL r = (which ? advapi32_GetSecurityDescriptorGroup : advapi32_GetSecurityDescriptorOwner)(
        sd_in(sd, &t), &p, (BOOL *)p32(def));
    if ((uint32_t)sid) *p32(sid) = (uint32_t)(uintptr_t)p;
    return (uint32_t)r;
}

static uint32_t W a32_GetSecurityDescriptorOwner(uint64_t sd, uint64_t sid, uint64_t def) { return sd_get_sid(sd, sid, def, 0); }
static uint32_t W a32_GetSecurityDescriptorGroup(uint64_t sd, uint64_t sid, uint64_t def) { return sd_get_sid(sd, sid, def, 1); }

static uint32_t sd_get_acl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def, int sacl)
{
    struct sd64 t;
    uint8_t *p = NULL;
    BOOL r = (sacl ? advapi32_GetSecurityDescriptorSacl : advapi32_GetSecurityDescriptorDacl)(
        sd_in(sd, &t), (BOOL *)p32(present), &p, (BOOL *)p32(def));
    if ((uint32_t)acl) *p32(acl) = (uint32_t)(uintptr_t)p;
    return (uint32_t)r;
}

static uint32_t W a32_GetSecurityDescriptorDacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def)
{
    return sd_get_acl(sd, present, acl, def, 0);
}

static uint32_t W a32_GetSecurityDescriptorSacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def)
{
    return sd_get_acl(sd, present, acl, def, 1);
}

static uint32_t W a32_SetSecurityDescriptorOwner(uint64_t sd, uint64_t sid, uint64_t def)
{
    struct sd64 t;
    void *s = sd_in(sd, &t);
    BOOL r = advapi32_SetSecurityDescriptorOwner(s, (uint8_t *)p32(sid), (BOOL)(uint32_t)def);
    sd_out(sd, &t, s);
    return (uint32_t)r;
}

static uint32_t W a32_SetSecurityDescriptorGroup(uint64_t sd, uint64_t sid, uint64_t def)
{
    struct sd64 t;
    void *s = sd_in(sd, &t);
    BOOL r = advapi32_SetSecurityDescriptorGroup(s, (uint8_t *)p32(sid), (BOOL)(uint32_t)def);
    sd_out(sd, &t, s);
    return (uint32_t)r;
}

static uint32_t W a32_SetSecurityDescriptorDacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def)
{
    struct sd64 t;
    void *s = sd_in(sd, &t);
    BOOL r = advapi32_SetSecurityDescriptorDacl(s, (BOOL)(uint32_t)present, (uint8_t *)p32(acl), (BOOL)(uint32_t)def);
    sd_out(sd, &t, s);
    return (uint32_t)r;
}

static uint32_t W a32_SetSecurityDescriptorSacl(uint64_t sd, uint64_t present, uint64_t acl, uint64_t def)
{
    struct sd64 t;
    void *s = sd_in(sd, &t);
    BOOL r = advapi32_SetSecurityDescriptorSacl(s, (BOOL)(uint32_t)present, (uint8_t *)p32(acl), (BOOL)(uint32_t)def);
    sd_out(sd, &t, s);
    return (uint32_t)r;
}

/* ---- rpcrt4's strings, below 4 GiB (RpcStringFree frees them) ---- */
WINAPI LONG rpcrt4_UuidToStringA(const void *u, char **out);
WINAPI LONG rpcrt4_RpcStringFreeA(char **s);

static uint32_t uuid_string32(uint64_t id, uint64_t out, int wide)
{
    char *t = NULL;
    LONG r = rpcrt4_UuidToStringA((const void *)(uintptr_t)(uint32_t)id, &t);
    if (r) return (uint32_t)r;
    uint8_t *o = h32_alloc(wide ? 2 * 37 : 37, 0);
    if (o)
        for (int i = 0; i < 37; i++) {
            if (wide) ((WCHAR *)o)[i] = (unsigned char)t[i];
            else o[i] = (uint8_t)t[i];
        }
    rpcrt4_RpcStringFreeA(&t);
    if (!o) return 14;                                  /* RPC_S_OUT_OF_MEMORY */
    *p32(out) = (uint32_t)(uintptr_t)o;
    return 0;
}

static uint32_t W rpc32_UuidToStringA(uint64_t id, uint64_t out) { return uuid_string32(id, out, 0); }
static uint32_t W rpc32_UuidToStringW(uint64_t id, uint64_t out) { return uuid_string32(id, out, 1); }

static uint32_t W rpc32_RpcStringFree(uint64_t s)
{
    if ((uint32_t)s) {
        h32_free((void *)(uintptr_t)*p32(s));
        *p32(s) = 0;
    }
    return 0;
}

/* ---- Windows Sockets for 32-bit programs ----
 * A SOCKET is a handle (4 bytes here), so the calls on one go straight
 * through; what holds SOCKETs or pointers is converted: WSADATA, fd_set
 * (a count and 4-byte SOCKETs), WSAPOLLFD, hostent and addrinfo (made
 * below 4 GiB), and inet_ntoa's buffer. */

WINAPI int ws2_WSAStartup(WORD want, void *d);
WINAPI int ws2_select(int nfds, void *rd, void *wr, void *ex, const void *tv);
WINAPI int ws2_WSAPoll(void *fds, ULONG n, int timeout);
WINAPI char *ws2_inet_ntoa(ULONG addr);
WINAPI void *ws2_gethostbyname(const char *name);
WINAPI void *ws2_gethostbyaddr(const char *addr, int len, int type);
WINAPI int ws2_getaddrinfo(const char *node, const char *service, const void *hints, void **res);
WINAPI void ws2_freeaddrinfo(void *ai);

/* WSADATA here: wVersion, wHighVersion, szDescription[257], szSystemStatus[129],
 * iMaxSockets, iMaxUdpDg, lpVendorInfo (400 bytes) */
static uint32_t W ws32_WSAStartup(uint64_t want, uint64_t d)
{
    struct { WORD version, high; uint16_t max_sockets, max_udp; char *vendor; char desc[257], status[129]; } w;
    int r = ws2_WSAStartup((WORD)want, &w);
    uint8_t *o = (uint8_t *)p32(d);
    if (!o) return (uint32_t)r;
    memset(o, 0, 400);
    memcpy(o, &w.version, 2);
    memcpy(o + 2, &w.high, 2);
    memcpy(o + 4, w.desc, 257);
    memcpy(o + 261, w.status, 129);
    memcpy(o + 390, &w.max_sockets, 2);
    memcpy(o + 392, &w.max_udp, 2);
    return (uint32_t)r;
}

/* fd_set: winrun's holds 64 SOCKETs of 8 bytes */
struct fdset64 { uint32_t count, pad; uint64_t fds[64]; };

static struct fdset64 *fdset_in(uint64_t p, struct fdset64 *t)
{
    const uint32_t *s = p32(p);
    if (!s) return NULL;
    t->count = s[0] > 64 ? 64 : s[0];
    for (uint32_t i = 0; i < t->count; i++) t->fds[i] = (uint64_t)(int64_t)(int32_t)s[1 + i];
    return t;
}

static void fdset_out(uint64_t p, const struct fdset64 *t)
{
    uint32_t *s = p32(p);
    if (!s) return;
    s[0] = t->count;
    for (uint32_t i = 0; i < t->count; i++) s[1 + i] = (uint32_t)t->fds[i];
}

static uint32_t W ws32_select(uint64_t nfds, uint64_t rd, uint64_t wr, uint64_t ex, uint64_t tv)
{
    struct fdset64 r, w, e;
    int n = ws2_select((int)nfds, fdset_in(rd, &r), fdset_in(wr, &w), fdset_in(ex, &e), p32(tv));
    if (n >= 0) {
        fdset_out(rd, &r);
        fdset_out(wr, &w);
        fdset_out(ex, &e);
    }
    return (uint32_t)n;
}

static uint32_t W ws32_WSAFDIsSet(uint64_t s, uint64_t set)
{
    const uint32_t *f = p32(set);
    for (uint32_t i = 0; f && i < f[0] && i < 64; i++)
        if (f[1 + i] == (uint32_t)s) return 1;
    return 0;
}

/* WSAPOLLFD here: SOCKET, events, revents (8 bytes) */
static uint32_t W ws32_WSAPoll(uint64_t fds, uint64_t n, uint64_t timeout)
{
    uint32_t c = (uint32_t)n;
    struct { uint64_t fd; int16_t events, revents; uint32_t pad; } *t = calloc(c ? c : 1, sizeof *t);
    if (!t) {
        set_error(10055);                               /* WSAENOBUFS */
        return 0xffffffffu;
    }
    uint8_t *in = (uint8_t *)p32(fds);
    for (uint32_t i = 0; i < c; i++) {
        t[i].fd = (uint64_t)(int64_t)*(int32_t *)(in + 8 * i);
        memcpy(&t[i].events, in + 8 * i + 4, 2);
    }
    int r = ws2_WSAPoll(t, c, (int)timeout);
    for (uint32_t i = 0; i < c && r >= 0; i++) memcpy(in + 8 * i + 6, &t[i].revents, 2);
    free(t);
    return (uint32_t)r;
}

static __thread char *ntoa32;
static uint32_t W ws32_inet_ntoa(uint64_t addr)
{
    if (!ntoa32 && !(ntoa32 = h32_alloc(16, 0))) return 0;
    snprintf(ntoa32, 16, "%s", ws2_inet_ntoa((ULONG)addr));
    return (uint32_t)(uintptr_t)ntoa32;
}

/* hostent here: h_name, h_aliases, h_addrtype, h_length (shorts), h_addr_list;
 * one buffer a thread, as Windows has */
struct hostent64 { char *name; char **aliases; int16_t addrtype, length; char **addr_list; };
static __thread uint8_t *host32;

static uint32_t hostent32(const struct hostent64 *h)
{
    if (!h) return 0;
    if (!host32 && !(host32 = h32_alloc(1024, 1))) {
        set_error(10055);
        return 0;
    }
    uint8_t *o = host32;
    uint32_t *f = (uint32_t *)o, *list = (uint32_t *)(o + 16), *alias = (uint32_t *)(o + 88);
    char *name = (char *)(o + 96), *data = (char *)(o + 352);
    int n = 0, len = h->length > 16 ? 16 : h->length;
    for (; h->addr_list && h->addr_list[n] && n < 16; n++) {
        memcpy(data + 16 * n, h->addr_list[n], (size_t)len);
        list[n] = (uint32_t)(uintptr_t)(data + 16 * n);
    }
    list[n] = 0;
    alias[0] = 0;
    snprintf(name, 256, "%s", h->name ? h->name : "");
    f[0] = (uint32_t)(uintptr_t)name;
    f[1] = (uint32_t)(uintptr_t)alias;
    memcpy(o + 8, &h->addrtype, 2);
    memcpy(o + 10, &h->length, 2);
    f[3] = (uint32_t)(uintptr_t)list;
    return (uint32_t)(uintptr_t)o;
}

static uint32_t W ws32_gethostbyname(uint64_t name) { return hostent32(ws2_gethostbyname((const char *)p32(name))); }

static uint32_t W ws32_gethostbyaddr(uint64_t addr, uint64_t len, uint64_t type)
{
    return hostent32(ws2_gethostbyaddr((const char *)p32(addr), (int)len, (int)type));
}

/* addrinfo here: ai_flags, ai_family, ai_socktype, ai_protocol, ai_addrlen,
 * ai_canonname, ai_addr, ai_next (32 bytes), each node one block below
 * 4 GiB with its address and name after it */
struct addrinfo64 { int flags, family, socktype, protocol; uint64_t addrlen; char *canonname; void *addr;
                    struct addrinfo64 *next; };

static uint32_t W ws32_freeaddrinfo(uint64_t ai)
{
    uint32_t p = (uint32_t)ai;
    while (p) {
        uint32_t next = ((uint32_t *)(uintptr_t)p)[7];
        h32_free((void *)(uintptr_t)p);
        p = next;
    }
    return 0;
}

static uint32_t W ws32_getaddrinfo(uint64_t node, uint64_t service, uint64_t hints, uint64_t res)
{
    if (!(uint32_t)res) return 10022;
    *p32(res) = 0;
    struct addrinfo64 h, *got = NULL;
    const int32_t *hi = (const int32_t *)p32(hints);
    if (hi) h = (struct addrinfo64){ hi[0], hi[1], hi[2], hi[3], 0, NULL, NULL, NULL };
    int r = ws2_getaddrinfo((const char *)p32(node), (const char *)p32(service), hi ? &h : NULL, (void **)&got);
    if (r) return (uint32_t)r;
    uint32_t *tail = p32(res);
    for (struct addrinfo64 *a = got; a; a = a->next) {
        size_t cn = a->canonname ? strlen(a->canonname) + 1 : 0;
        uint8_t *o = h32_alloc(32 + a->addrlen + cn, 1);
        if (!o) {
            ws32_freeaddrinfo(*p32(res));
            *p32(res) = 0;
            ws2_freeaddrinfo(got);
            set_error(8);
            return 8;
        }
        int32_t f[5] = { a->flags, a->family, a->socktype, a->protocol, (int32_t)a->addrlen };
        memcpy(o, f, sizeof f);
        memcpy(o + 32, a->addr, a->addrlen);
        ((uint32_t *)o)[6] = (uint32_t)(uintptr_t)(o + 32);
        if (cn) {
            memcpy(o + 32 + a->addrlen, a->canonname, cn);
            ((uint32_t *)o)[5] = (uint32_t)(uintptr_t)(o + 32 + a->addrlen);
        }
        *tail = (uint32_t)(uintptr_t)o;
        tail = (uint32_t *)o + 7;
    }
    ws2_freeaddrinfo(got);
    return 0;
}

/* ---- interlocked singly linked lists, 32-bit form ----
 * SLIST_HEADER is 8 bytes here: the first entry (4 bytes), the depth and
 * a sequence number (2 each), changed together with one 8-byte compare
 * and exchange; an entry starts with its Next pointer (4 bytes).  The
 * static C runtime of Visual C++ starts one at startup. */
static uint32_t W k32_InitializeSListHead32(uint64_t h)
{
    __atomic_store_n((uint64_t *)(uintptr_t)(uint32_t)h, 0, __ATOMIC_RELEASE);
    return 0;
}

static uint64_t slist_make(uint32_t first, uint64_t old, int ddepth)
{
    uint64_t depth = ((old >> 32) + (uint64_t)(int64_t)ddepth) & 0xffff, seq = ((old >> 48) + 1) & 0xffff;
    return first | depth << 32 | seq << 48;
}

static uint32_t W k32_InterlockedPushEntrySList32(uint64_t h, uint64_t e)
{
    uint64_t *hp = (uint64_t *)(uintptr_t)(uint32_t)h, old = __atomic_load_n(hp, __ATOMIC_ACQUIRE);
    do *p32(e) = (uint32_t)old;
    while (!__atomic_compare_exchange_n(hp, &old, slist_make((uint32_t)e, old, 1), 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE));
    return (uint32_t)old;
}

static uint32_t W k32_InterlockedPopEntrySList32(uint64_t h)
{
    uint64_t *hp = (uint64_t *)(uintptr_t)(uint32_t)h, old = __atomic_load_n(hp, __ATOMIC_ACQUIRE);
    for (;;) {
        uint32_t first = (uint32_t)old;
        if (!first) return 0;
        uint32_t next = *(volatile uint32_t *)(uintptr_t)first;
        if (__atomic_compare_exchange_n(hp, &old, slist_make(next, old, -1), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return first;
    }
}

static uint32_t W k32_InterlockedFlushSList32(uint64_t h)
{
    uint64_t *hp = (uint64_t *)(uintptr_t)(uint32_t)h, old = __atomic_load_n(hp, __ATOMIC_ACQUIRE);
    while (!__atomic_compare_exchange_n(hp, &old, (((old >> 48) + 1) & 0xffff) << 48, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
        ;
    return (uint32_t)old;
}

static uint32_t W k32_QueryDepthSList32(uint64_t h)
{
    return (uint32_t)(__atomic_load_n((uint64_t *)(uintptr_t)(uint32_t)h, __ATOMIC_ACQUIRE) >> 32) & 0xffff;
}

/* SHStrDupW: the copy in CoTaskMemAlloc's memory (below 4 GiB here) */
static uint32_t W sw32_SHStrDupW(uint64_t s, uint64_t out)
{
    if (!(uint32_t)s || !(uint32_t)out) return 0x80070057u;
    *p32(out) = sw32_StrDupW(s);
    return *p32(out) ? 0 : 0x8007000eu;
}

/* ---- gdi32 structures with pointers ---- */

WINAPI HANDLE gdi32_CreateBitmapIndirect(const void *bm);
WINAPI HANDLE gdi32_ExtCreatePen(DWORD style, DWORD width, const void *lb, DWORD n, const DWORD *dashes);
typedef int(WINAPI *font_enum_fn)(const void *lf, const void *tm, DWORD type, LPARAM lp);
WINAPI int gdi32_EnumFontFamiliesExW(HANDLE dc, void *lf, font_enum_fn fn, LPARAM lp, DWORD flags);

/* BITMAP here: bmType, bmWidth, bmHeight, bmWidthBytes, bmPlanes and
 * bmBitsPixel (two WORDs), bmBits (24 bytes) */
static uint32_t W g32_CreateBitmapIndirect(uint64_t bm)
{
    const uint32_t *in = p32(bm);
    if (!in) {
        set_error(87);
        return 0;
    }
    struct { LONG type, w, h, wbytes; WORD planes, bpp; uint32_t pad; void *bits; } b = {
        (LONG)in[0], (LONG)in[1], (LONG)in[2], (LONG)in[3], (WORD)in[4], (WORD)(in[4] >> 16), 0,
        (void *)(uintptr_t)in[5] };
    return (uint32_t)(uintptr_t)gdi32_CreateBitmapIndirect(&b);
}

/* LOGBRUSH here: lbStyle, lbColor, lbHatch (a ULONG_PTR; 12 bytes) */
static uint32_t W g32_ExtCreatePen(uint64_t style, uint64_t width, uint64_t lb, uint64_t n, uint64_t dashes)
{
    const uint32_t *in = p32(lb);
    if (!in) {
        set_error(87);
        return 0;
    }
    struct { UINT style; DWORD color; uint64_t hatch; } b = { in[0], in[1], in[2] };
    return (uint32_t)(uintptr_t)gdi32_ExtCreatePen((DWORD)style, (DWORD)width, &b, (DWORD)n,
                                                   (const DWORD *)p32(dashes));
}

/* The fonts, to the program's 32-bit function: an ENUMLOGFONTEXW (348
 * bytes, its LOGFONTW first) and a NEWTEXTMETRICEXW (100, its TEXTMETRICW
 * first) below 4 GiB.  The LOGFONT asked for has no pointers. */
struct fontenum32 { uint32_t fn, lp; uint8_t *lf, *tm; };

static WINAPI int font_enum32(const void *lf, const void *tm, DWORD type, LPARAM lp)
{
    struct fontenum32 *e = (struct fontenum32 *)lp;
    memset(e->lf, 0, 348);
    memset(e->tm, 0, 100);
    memcpy(e->lf, lf, 92);                              /* LOGFONTW */
    memcpy(e->tm, tm, 60);                              /* TEXTMETRICW */
    uint32_t args[4] = { (uint32_t)(uintptr_t)e->lf, (uint32_t)(uintptr_t)e->tm, type, e->lp };
    return (int)call32(e->fn, args, 4);
}

static uint32_t W g32_EnumFontFamiliesExW(uint64_t dc, uint64_t lf, uint64_t fn, uint64_t lp, uint64_t flags)
{
    uint8_t *mem = h32_alloc(448, 1);
    if (!mem) {
        set_error(8);
        return 0;
    }
    struct fontenum32 e = { (uint32_t)fn, (uint32_t)lp, mem, mem + 348 };
    int r = gdi32_EnumFontFamiliesExW(h32(dc), p32(lf), font_enum32, (LPARAM)&e, (DWORD)flags);
    h32_free(mem);
    return (uint32_t)r;
}

/* ---- ShellLink for 32-bit programs (the shortcut itself is shlink.c's) ----
 * The object is below 4 GiB: three vtable pointers (IShellLinkW,
 * IPersistFile, IShellLinkA), the count of references, and the struct
 * shlink.  Each method is a 32-bit stub into the functions below, made
 * like an import's. */
struct link32 {
    uint32_t vt_w, vt_file, vt_a;
    int32_t refs;
    struct shlink *s;
};

#define L32_W(t) ((struct link32 *)(uintptr_t)(uint32_t)(t))
#define L32_FILE(t) ((struct link32 *)(uintptr_t)((uint32_t)(t) - 4))
#define L32_A(t) ((struct link32 *)(uintptr_t)((uint32_t)(t) - 8))

static uint32_t stub_for(const char *name, const char *sig, void *fn)
{
    pthread_mutex_lock(&imports_lock);
    if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_BATCH - LOW_STUB) / 16) - 1) {
        pthread_mutex_unlock(&imports_lock);
        return 0;
    }
    imports[nimports] = (struct import32){ "shell32.dll", name, fn, sig, 0 };
    uint32_t at = stub(nimports);
    __atomic_store_n(&nimports, nimports + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&imports_lock);
    return at;
}

static uint32_t l32_query(struct link32 *o, uint64_t iid, uint64_t out)
{
    const uint8_t *id = (const uint8_t *)p32(iid);
    if (!(uint32_t)out) return 0x80004003u;
    uint32_t base = (uint32_t)(uintptr_t)o, r;
    if (!memcmp(id, shlink_iid_unknown, 16) || !memcmp(id, shlink_iid_w, 16)) r = base;
    else if (!memcmp(id, shlink_iid_file, 16) || !memcmp(id, shlink_iid_persist, 16)) r = base + 4;
    else if (!memcmp(id, shlink_iid_a, 16)) r = base + 8;
    else {
        *p32(out) = 0;
        return 0x80004002u;                             /* E_NOINTERFACE */
    }
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    *p32(out) = r;
    return 0;
}

static uint32_t l32_addref(struct link32 *o) { return (uint32_t)__atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST); }

static uint32_t l32_release(struct link32 *o)
{
    int32_t r = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    if (!r) {
        free(o->s);
        h32_free(o);
    }
    return (uint32_t)r;
}

static uint32_t W l32w_qi(uint64_t t, uint64_t iid, uint64_t out) { return l32_query(L32_W(t), iid, out); }
static uint32_t W l32w_addref(uint64_t t) { return l32_addref(L32_W(t)); }
static uint32_t W l32w_release(uint64_t t) { return l32_release(L32_W(t)); }
static uint32_t W l32f_qi(uint64_t t, uint64_t iid, uint64_t out) { return l32_query(L32_FILE(t), iid, out); }
static uint32_t W l32f_addref(uint64_t t) { return l32_addref(L32_FILE(t)); }
static uint32_t W l32f_release(uint64_t t) { return l32_release(L32_FILE(t)); }
static uint32_t W l32a_qi(uint64_t t, uint64_t iid, uint64_t out) { return l32_query(L32_A(t), iid, out); }
static uint32_t W l32a_addref(uint64_t t) { return l32_addref(L32_A(t)); }
static uint32_t W l32a_release(uint64_t t) { return l32_release(L32_A(t)); }

static uint32_t W l32_notimpl(uint64_t t, uint64_t out)
{
    if ((uint32_t)out) *p32(out) = 0;
    return 0x80004001u;
}

static uint32_t W l32w_getpath(uint64_t t, uint64_t buf, uint64_t cap, uint64_t fd, uint64_t flags)
{
    struct shlink *s = L32_W(t)->s;
    shlink_get(s, SHLINK_PATH, (WCHAR *)p32(buf), (int)cap);
    if ((uint32_t)fd) shlink_find_data(s, p32(fd));
    return s->text[SHLINK_PATH][0] ? 0 : 1;
}

static uint32_t W l32a_getpath(uint64_t t, uint64_t buf, uint64_t cap, uint64_t fd, uint64_t flags)
{
    struct shlink *s = L32_A(t)->s;
    shlink_get_a(s, SHLINK_PATH, (char *)p32(buf), (int)cap);
    if ((uint32_t)fd) memset(p32(fd), 0, 320);
    return s->text[SHLINK_PATH][0] ? 0 : 1;
}

/* the string fields: get(this, buf, cap) and set(this, text) for each, W and A */
#define L32_FIELD(name, field)                                                                               \
    static uint32_t W l32w_get##name(uint64_t t, uint64_t buf, uint64_t cap)                              \
    {                                                                                                        \
        shlink_get(L32_W(t)->s, field, (WCHAR *)p32(buf), (int)cap);                                        \
        return 0;                                                                                            \
    }                                                                                                        \
    static uint32_t W l32w_set##name(uint64_t t, uint64_t v)                                                \
    {                                                                                                        \
        shlink_set(L32_W(t)->s, field, (const WCHAR *)p32(v));                                              \
        return 0;                                                                                            \
    }                                                                                                        \
    static uint32_t W l32a_get##name(uint64_t t, uint64_t buf, uint64_t cap)                              \
    {                                                                                                        \
        shlink_get_a(L32_A(t)->s, field, (char *)p32(buf), (int)cap);                                       \
        return 0;                                                                                            \
    }                                                                                                        \
    static uint32_t W l32a_set##name(uint64_t t, uint64_t v)                                                \
    {                                                                                                        \
        shlink_set_a(L32_A(t)->s, field, (const char *)p32(v));                                             \
        return 0;                                                                                            \
    }
L32_FIELD(desc, SHLINK_DESC)
L32_FIELD(dir, SHLINK_DIR)
L32_FIELD(args, SHLINK_ARGS)

static uint32_t W l32w_setpath(uint64_t t, uint64_t v) { shlink_set(L32_W(t)->s, SHLINK_PATH, (const WCHAR *)p32(v)); return 0; }
static uint32_t W l32a_setpath(uint64_t t, uint64_t v) { shlink_set_a(L32_A(t)->s, SHLINK_PATH, (const char *)p32(v)); return 0; }
static uint32_t W l32w_setrel(uint64_t t, uint64_t v, uint64_t r) { shlink_set(L32_W(t)->s, SHLINK_RELPATH, (const WCHAR *)p32(v)); return 0; }
static uint32_t W l32a_setrel(uint64_t t, uint64_t v, uint64_t r) { shlink_set_a(L32_A(t)->s, SHLINK_RELPATH, (const char *)p32(v)); return 0; }

/* hot key, show command and icon index: the same in W and A, so by the object */
static uint32_t l32_gethotkey(struct link32 *o, uint64_t k) { if ((uint32_t)k) *(WORD *)p32(k) = o->s->hotkey; return 0; }
static uint32_t l32_getshow(struct link32 *o, uint64_t v) { if ((uint32_t)v) *p32(v) = (uint32_t)(o->s->show ? o->s->show : 1); return 0; }
static uint32_t W l32w_gethotkey(uint64_t t, uint64_t k) { return l32_gethotkey(L32_W(t), k); }
static uint32_t W l32a_gethotkey(uint64_t t, uint64_t k) { return l32_gethotkey(L32_A(t), k); }
static uint32_t W l32w_sethotkey(uint64_t t, uint64_t k) { L32_W(t)->s->hotkey = (WORD)k; return 0; }
static uint32_t W l32a_sethotkey(uint64_t t, uint64_t k) { L32_A(t)->s->hotkey = (WORD)k; return 0; }
static uint32_t W l32w_getshow(uint64_t t, uint64_t v) { return l32_getshow(L32_W(t), v); }
static uint32_t W l32a_getshow(uint64_t t, uint64_t v) { return l32_getshow(L32_A(t), v); }
static uint32_t W l32w_setshow(uint64_t t, uint64_t v) { L32_W(t)->s->show = (int)v; return 0; }
static uint32_t W l32a_setshow(uint64_t t, uint64_t v) { L32_A(t)->s->show = (int)v; return 0; }

static uint32_t W l32w_geticon(uint64_t t, uint64_t buf, uint64_t cap, uint64_t i)
{
    shlink_get(L32_W(t)->s, SHLINK_ICON, (WCHAR *)p32(buf), (int)cap);
    if ((uint32_t)i) *p32(i) = (uint32_t)L32_W(t)->s->icon_index;
    return 0;
}

static uint32_t W l32a_geticon(uint64_t t, uint64_t buf, uint64_t cap, uint64_t i)
{
    shlink_get_a(L32_A(t)->s, SHLINK_ICON, (char *)p32(buf), (int)cap);
    if ((uint32_t)i) *p32(i) = (uint32_t)L32_A(t)->s->icon_index;
    return 0;
}

static uint32_t W l32w_seticon(uint64_t t, uint64_t v, uint64_t i)
{
    shlink_set(L32_W(t)->s, SHLINK_ICON, (const WCHAR *)p32(v));
    L32_W(t)->s->icon_index = (int)i;
    return 0;
}

static uint32_t W l32a_seticon(uint64_t t, uint64_t v, uint64_t i)
{
    shlink_set_a(L32_A(t)->s, SHLINK_ICON, (const char *)p32(v));
    L32_A(t)->s->icon_index = (int)i;
    return 0;
}

static uint32_t W l32_resolve(uint64_t t, uint64_t hwnd, uint64_t flags) { return 0; }

static uint32_t W l32f_classid(uint64_t t, uint64_t id)
{
    if ((uint32_t)id) memcpy(p32(id), shlink_clsid, 16);
    return 0;
}
static uint32_t W l32f_isdirty(uint64_t t) { return 0; }
static uint32_t W l32f_load(uint64_t t, uint64_t file, uint64_t mode) { return (uint32_t)shlink_load(L32_FILE(t)->s, (const WCHAR *)p32(file)); }
static uint32_t W l32f_save(uint64_t t, uint64_t file, uint64_t remember) { return (uint32_t)shlink_save(L32_FILE(t)->s, (const WCHAR *)p32(file)); }
static uint32_t W l32f_savecompleted(uint64_t t, uint64_t file) { return 0; }

/* the vtables, made once */
static uint32_t *link32_vt;
static pthread_mutex_t link32_lock = PTHREAD_MUTEX_INITIALIZER;

static int link32_vtables(void)
{
    static const struct { const char *name, *sig; void *fn; } m[] = {
        { "IShellLinkW::QueryInterface", "ppp", (void *)l32w_qi }, { "IShellLinkW::AddRef", "p", (void *)l32w_addref },
        { "IShellLinkW::Release", "p", (void *)l32w_release }, { "IShellLinkW::GetPath", "ppipu", (void *)l32w_getpath },
        { "IShellLinkW::GetIDList", "pp", (void *)l32_notimpl }, { "IShellLinkW::SetIDList", "pp", (void *)l32_notimpl },
        { "IShellLinkW::GetDescription", "ppi", (void *)l32w_getdesc }, { "IShellLinkW::SetDescription", "pp", (void *)l32w_setdesc },
        { "IShellLinkW::GetWorkingDirectory", "ppi", (void *)l32w_getdir }, { "IShellLinkW::SetWorkingDirectory", "pp", (void *)l32w_setdir },
        { "IShellLinkW::GetArguments", "ppi", (void *)l32w_getargs }, { "IShellLinkW::SetArguments", "pp", (void *)l32w_setargs },
        { "IShellLinkW::GetHotkey", "pp", (void *)l32w_gethotkey }, { "IShellLinkW::SetHotkey", "pu", (void *)l32w_sethotkey },
        { "IShellLinkW::GetShowCmd", "pp", (void *)l32w_getshow }, { "IShellLinkW::SetShowCmd", "pi", (void *)l32w_setshow },
        { "IShellLinkW::GetIconLocation", "ppip", (void *)l32w_geticon }, { "IShellLinkW::SetIconLocation", "ppi", (void *)l32w_seticon },
        { "IShellLinkW::SetRelativePath", "ppu", (void *)l32w_setrel }, { "IShellLinkW::Resolve", "phu", (void *)l32_resolve },
        { "IShellLinkW::SetPath", "pp", (void *)l32w_setpath },
        { "IPersistFile::QueryInterface", "ppp", (void *)l32f_qi }, { "IPersistFile::AddRef", "p", (void *)l32f_addref },
        { "IPersistFile::Release", "p", (void *)l32f_release }, { "IPersistFile::GetClassID", "pp", (void *)l32f_classid },
        { "IPersistFile::IsDirty", "p", (void *)l32f_isdirty }, { "IPersistFile::Load", "ppu", (void *)l32f_load },
        { "IPersistFile::Save", "ppu", (void *)l32f_save }, { "IPersistFile::SaveCompleted", "pp", (void *)l32f_savecompleted },
        { "IPersistFile::GetCurFile", "pp", (void *)l32_notimpl },
        { "IShellLinkA::QueryInterface", "ppp", (void *)l32a_qi }, { "IShellLinkA::AddRef", "p", (void *)l32a_addref },
        { "IShellLinkA::Release", "p", (void *)l32a_release }, { "IShellLinkA::GetPath", "ppipu", (void *)l32a_getpath },
        { "IShellLinkA::GetIDList", "pp", (void *)l32_notimpl }, { "IShellLinkA::SetIDList", "pp", (void *)l32_notimpl },
        { "IShellLinkA::GetDescription", "ppi", (void *)l32a_getdesc }, { "IShellLinkA::SetDescription", "pp", (void *)l32a_setdesc },
        { "IShellLinkA::GetWorkingDirectory", "ppi", (void *)l32a_getdir }, { "IShellLinkA::SetWorkingDirectory", "pp", (void *)l32a_setdir },
        { "IShellLinkA::GetArguments", "ppi", (void *)l32a_getargs }, { "IShellLinkA::SetArguments", "pp", (void *)l32a_setargs },
        { "IShellLinkA::GetHotkey", "pp", (void *)l32a_gethotkey }, { "IShellLinkA::SetHotkey", "pu", (void *)l32a_sethotkey },
        { "IShellLinkA::GetShowCmd", "pp", (void *)l32a_getshow }, { "IShellLinkA::SetShowCmd", "pi", (void *)l32a_setshow },
        { "IShellLinkA::GetIconLocation", "ppip", (void *)l32a_geticon }, { "IShellLinkA::SetIconLocation", "ppi", (void *)l32a_seticon },
        { "IShellLinkA::SetRelativePath", "ppu", (void *)l32a_setrel }, { "IShellLinkA::Resolve", "phu", (void *)l32_resolve },
        { "IShellLinkA::SetPath", "pp", (void *)l32a_setpath },
    };
    pthread_mutex_lock(&link32_lock);
    if (!link32_vt) {
        uint32_t *vt = h32_alloc(sizeof m / sizeof *m * 4, 1);
        int ok = vt != NULL;
        for (size_t i = 0; ok && i < sizeof m / sizeof *m; i++) ok = (vt[i] = stub_for(m[i].name, m[i].sig, m[i].fn)) != 0;
        if (ok) link32_vt = vt;
        else h32_free(vt);
    }
    pthread_mutex_unlock(&link32_lock);
    return link32_vt != NULL;
}

static uint32_t link32_create(uint64_t iid, uint64_t out)
{
    if (!link32_vtables()) return 0x8007000eu;
    struct link32 *o = h32_alloc(sizeof *o, 1);
    struct shlink *s = calloc(1, sizeof *s);
    if (!o || !s) {
        h32_free(o);
        free(s);
        return 0x8007000eu;
    }
    uint32_t vt = (uint32_t)(uintptr_t)link32_vt;
    o->vt_w = vt;
    o->vt_file = vt + 4 * 21;
    o->vt_a = vt + 4 * 30;
    o->s = s;
    uint32_t r = l32_query(o, iid, out);
    if (r) {
        free(s);
        h32_free(o);
    }
    return r;
}

/* for crt32.c (pe32.h): the startup cells (argc, argv, wargv, environ,
 * wenviron) and printf's widening of a 32-bit va_list */
uint32_t *pe32_arg_cell(int which) { return arg_cell(which); }

void pe32_widen(const void *fmt, int wide, const uint32_t *ap, uint64_t *out, int max)
{
    widen32(fmt, wide, ap, out, max);
}

/* for the game sound and input layer (gameio32.c, pe32.h): callbacks from
 * any thread, and 32-bit stubs for COM methods */
uint32_t pe32_run32(uint32_t fn, const uint32_t *args, int n) { return run32_here(fn, args, n > 6 ? 6 : n, NULL); }

uint32_t pe32_stub(const char *name, const char *sig, void *fn) { return stub_for(name, sig, fn); }
