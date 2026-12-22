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
#include "pe.h"
#include "w64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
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

/* Functions done here rather than by winrun's 64-bit ones: they deal in
 * 32-bit addresses (memory below 4 GiB, callable 32-bit stubs). */
static const struct { const char *name, *sig; void *fn; } sigs[] = {
    { "CloseHandle", "h", NULL },
    { "GetModuleHandleA", "p", (void *)k32_GetModuleHandleA },
    { "GetProcAddress", "pp", (void *)k32_GetProcAddress },
    { "LoadLibraryA", "p", (void *)k32_LoadLibraryA },
    { "VirtualAlloc", "uuuu", (void *)k32_VirtualAlloc },
    { "VirtualFree", "uuu", (void *)k32_VirtualFree },
    { "VirtualProtect", "uuup", (void *)k32_VirtualProtect },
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
struct import32 { const char *dll, *name; void *fn; const char *sig; };
static struct import32 imports[MAX_IMPORTS];
static int nimports;

/* the low page: stubs, the dispatcher and its variables */
#define LOW_SIZE 0x20000
#define LOW_DISP 0x0000
#define LOW_VARS 0x0100     /* the dispatcher's variables, below */
#define LOW_EXIT 0x0180     /* where the program's entry returns to */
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
#define LOW_STUB 0x0200     /* 16 bytes each */
static uint8_t *low;
static uint32_t image32;      /* the program's base: GetModuleHandleA(NULL) */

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
    return i >= 0 && sigs[i].fn;
}

/* The function a 32-bit import calls: this file's own, or winrun's. */
static void *fn_of(const char *dll, const char *name)
{
    int i = sig_at(name);
    if (i >= 0 && sigs[i].fn) return sigs[i].fn;
    return w64_export_fn(dll, name);
}

typedef uint64_t (__attribute__((ms_abi)) *fn12)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

void pe32_dispatch(uint32_t idx, uint64_t esp32);
void pe32_dispatch(uint32_t idx, uint64_t esp32)
{
    uint8_t *vars = low + LOW_VARS;
    uint32_t *teb = (uint32_t *)(uintptr_t)*(uint64_t *)(vars + V_TEB32);
    w64_teb()->last_error = teb[0x34 / 4];   /* the program may set it itself (fs:[0x34]) */
    const uint32_t *st = (const uint32_t *)(uintptr_t)esp32;
    if (idx >= (uint32_t)nimports) w64_die("32비트 호출 번호가 잘못됐습니다", "a bad 32-bit call number");
    struct import32 *im = &imports[idx];
    if (!im->fn || !im->sig) {
        fprintf(stderr, "winrun: 32비트 프로그램이 %s!%s를 불렀는데, %s\n", im->dll, im->name,
                im->fn ? "32비트로 넘기는 법을 아직 모릅니다" : "winrun에 없는 함수입니다");
        exit(127);
    }
    uint64_t a[12] = { 0 };
    int n = (int)strlen(im->sig);
    for (int k = 0; k < n && k < 12; k++) {
        uint32_t v = st[1 + k];
        switch (im->sig[k]) {
        case 'i': case 'h': a[k] = (uint64_t)(int64_t)(int32_t)v; break;
        default: a[k] = v; break;
        }
    }
    if (w64_trace)
        fprintf(stderr, "[32] %s!%s(%x %x %x %x)\n", im->dll, im->name, n > 0 ? st[1] : 0, n > 1 ? st[2] : 0,
                n > 2 ? st[3] : 0, n > 3 ? st[4] : 0);
    uint64_t r = ((fn12)im->fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
    if (w64_trace) {
        if (im->fn == (void *)k32_GetProcAddress || im->fn == (void *)k32_LoadLibraryA)
            fprintf(stderr, "[32]   %s -> %x\n", st[1 + (im->fn == (void *)k32_GetProcAddress)] >= 0x10000 ?
                    (const char *)(uintptr_t)st[1 + (im->fn == (void *)k32_GetProcAddress)] : "(번호)", (uint32_t)r);
        else
            fprintf(stderr, "[32]   -> %x\n", (uint32_t)r);
    }
    teb[0x34 / 4] = w64_teb()->last_error;
    *(uint32_t *)(vars + V_EAX) = (uint32_t)r;
    *(uint32_t *)(vars + V_ESP) = (uint32_t)(esp32 + 4 + 4u * (uint32_t)n);   /* past the return address and arguments */
    *(uint32_t *)(vars + V_BACK) = st[0];                                     /* back to the caller */
}

static uint8_t *emit32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static uint32_t stub(int i);

static int fsgsbase;     /* user code may set the FS base itself (wrfsbase) */

/* FS base := the variable at off: wrfsbase, or arch_prctl(ARCH_SET_FS)
 * where the CPU or kernel does not allow it (clobbers rax, rcx, rdi, rsi, r11). */
static uint8_t *emit_fs(uint8_t *p, int off)
{
#define RIPV(off) emit32(p, (uint32_t)((int32_t)((low + LOW_VARS + (off)) - (p + 4))))
    if (fsgsbase) {
        *p++ = 0x48; *p++ = 0x8b; *p++ = 0x05; p = RIPV(off);              /* mov rax,[var] */
        static const uint8_t w[] = { 0xf3, 0x48, 0x0f, 0xae, 0xd0 };        /* wrfsbase rax */
        memcpy(p, w, sizeof w);
        return p + sizeof w;
    }
    *p++ = 0xb8; p = emit32(p, 158);                                       /* mov eax, SYS_arch_prctl */
    *p++ = 0xbf; p = emit32(p, 0x1002);                                    /* mov edi, ARCH_SET_FS */
    *p++ = 0x48; *p++ = 0x8b; *p++ = 0x35; p = RIPV(off);                  /* mov rsi,[var] */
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
    static const uint8_t a1[] = { 0x41, 0x89, 0xe4, 0x41, 0x89, 0xc5 };   /* mov r12d,esp; mov r13d,eax */
    memcpy(p, a1, sizeof a1); p += sizeof a1;
    *p++ = 0x48; *p++ = 0x8b; *p++ = 0x25; p = RIPV(V_STACK64);            /* mov rsp,[stack64] */
    *p++ = 0x57; *p++ = 0x56;                                              /* push rdi; push rsi */
    p = emit_fs(p, V_TLS64);                                               /* winrun's FS */
    static const uint8_t a2[] = { 0x44, 0x89, 0xef, 0x4c, 0x89, 0xe6 };   /* mov edi,r13d; mov rsi,r12 */
    memcpy(p, a2, sizeof a2); p += sizeof a2;
    *p++ = 0xff; *p++ = 0x15; p = RIPV(V_ENTRY);                           /* call [pe32_dispatch] */
    p = emit_fs(p, V_TEB32);                                               /* the program's FS */
    *p++ = 0x5e; *p++ = 0x5f;                                              /* pop rsi; pop rdi */
    *p++ = 0x8b; *p++ = 0x05; p = RIPV(V_EAX);                             /* mov eax,[eax] */
    *p++ = 0x44; *p++ = 0x8b; *p++ = 0x25; p = RIPV(V_ESP);                /* mov r12d,[esp] */
    *p++ = 0x4c; *p++ = 0x89; *p++ = 0xe4;                                 /* mov rsp,r12 */
    *p++ = 0xff; *p++ = 0x2d; p = RIPV(V_BACK);                            /* jmp far [eip:cs32] */
#undef RIPV
    if (p > low + LOW_VARS) w64_die("32비트 전환 코드가 너무 깁니다", "the 32-bit dispatcher is too long");
    *(uint64_t *)(v + V_ENTRY) = (uint64_t)(uintptr_t)pe32_dispatch;
    v[V_BACK + 4] = (uint8_t)cs32;
    v[V_BACK + 5] = (uint8_t)(cs32 >> 8);
    emit32(v + V_DISP, base + LOW_DISP);
    v[V_DISP + 4] = (uint8_t)cs64;
    v[V_DISP + 5] = (uint8_t)(cs64 >> 8);
    v[V_START + 4] = (uint8_t)cs32;
    v[V_START + 5] = (uint8_t)(cs32 >> 8);
    /* the return from the entry: ExitProcess(eax) */
    int exit_idx = -1;
    for (int i = 0; i < nimports; i++)
        if (!strcmp(imports[i].name, "ExitProcess") && imports[i].fn) exit_idx = i;
    if (exit_idx < 0 && nimports < MAX_IMPORTS) {
        imports[nimports] = (struct import32){ "kernel32.dll", "ExitProcess",
                                               w64_export_fn("kernel32", "ExitProcess"), "u" };
        exit_idx = nimports++;
    }
    p = low + LOW_EXIT;
    *p++ = 0x50; *p++ = 0x6a; *p++ = 0x00;                                 /* push eax; push 0 */
    *p++ = 0xb8; p = emit32(p, (uint32_t)exit_idx);                        /* mov eax, idx */
    *p++ = 0xff; *p++ = 0x2d; emit32(p, base + LOW_VARS + V_DISP);         /* jmp far [ptr] */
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

int pe32_run(const char *path, const uint8_t *f, size_t fsize)
{
    uint32_t pe = *(const uint32_t *)(f + 0x3c);
    const struct pe_file *fh = (const void *)(f + pe + 4);
    const struct pe32_opt *o = (const void *)(fh + 1);
    const struct pe_section *sec = (const void *)((const uint8_t *)o + fh->size_of_optional_header);
    if ((const uint8_t *)o + sizeof *o > f + fsize || o->magic != 0x10b ||
        (const uint8_t *)(sec + fh->number_of_sections) > f + fsize || o->size_of_headers > fsize) {
        fprintf(stderr, "%s: PE32 이미지가 아닙니다\n", path);
        return 1;
    }
    uint32_t size = (o->size_of_image + 0xfff) & ~0xfffu;
    uint8_t *img = map_low(o->image_base, size);
    if (!img) {
        fprintf(stderr, "%s: 4GiB 아래에 자리가 없습니다\n", path);
        return 1;
    }
    memcpy(img, f, o->size_of_headers);
    for (int i = 0; i < fh->number_of_sections; i++) {
        const struct pe_section *s = &sec[i];
        uint32_t n = s->size_of_raw_data < s->virtual_size || !s->virtual_size ? s->size_of_raw_data : s->virtual_size;
        if (!n) continue;
        if (!in_image(size, s->virtual_address, n) || s->pointer_to_raw_data > fsize ||
            n > fsize - s->pointer_to_raw_data) {
            fprintf(stderr, "%s: 섹션 %d이 이미지나 파일 밖에 있습니다\n", path, i);
            return 1;
        }
        memcpy(img + s->virtual_address, f + s->pointer_to_raw_data, n);
    }
    uint32_t delta = (uint32_t)(uintptr_t)img - o->image_base;
    const struct pe_dirent nodir = { 0, 0 };
    const struct pe_dirent *dreloc = o->number_of_rva_and_sizes > 5 ? &o->dir[5] : &nodir;
    const struct pe_dirent *dimp = o->number_of_rva_and_sizes > 1 ? &o->dir[1] : &nodir;
    if ((delta && !dreloc->size) || relocate32(img, size, dreloc, delta) < 0) {
        fprintf(stderr, "%s: 0x%x에 놓을 수 없고 재배치도 할 수 없습니다\n", path, o->image_base);
        return 1;
    }
    image32 = (uint32_t)(uintptr_t)img;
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
                imports[nimports] = (struct import32){ dll, name, (v & 0x80000000u) ? NULL : fn_of(dll, name),
                                                       sig_of(name) };
                *(uint32_t *)(img + im->first_thunk + 4 * k) = (uint32_t)(uintptr_t)(low + LOW_STUB + 16 * nimports);
                nimports++;
            }
        }
    }
    uint16_t cs64;
    __asm__("mov %%cs, %0" : "=r"(cs64));
    fsgsbase = (getauxval(AT_HWCAP2) & 2) != 0;       /* HWCAP2_FSGSBASE */
    build_low(cs64, (uint16_t)(cs64 - 0x10));
    /* sections' protections: code executable; the low page runs too */
    mprotect(img, size, PROT_READ | PROT_WRITE | PROT_EXEC);
    mprotect(low, LOW_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC);
    /* the 32-bit stack, its top holding the return to ExitProcess */
    uint32_t ssize = o->size_of_stack_reserve > (1u << 20) ? o->size_of_stack_reserve : (1u << 20);
    if (ssize > (64u << 20)) ssize = 64u << 20;
    uint8_t *stk = map_low(0x60000000, ssize);
    uint8_t *tb = map_low(0x7ffd0000, 0x3000);
    if (!stk || !tb) {
        fprintf(stderr, "winrun: 32비트 스택에 쓸 메모리가 없습니다\n");
        return 1;
    }
    uint32_t *top = (uint32_t *)(stk + ssize - 16);
    top[0] = (uint32_t)(uintptr_t)(low + LOW_EXIT);
    /* The 32-bit thread block (TEB) and process block (PEB), at the
     * offsets 32-bit Windows code reads through fs: */
    uint32_t teb = (uint32_t)(uintptr_t)tb, peb = teb + 0x1000;
    uint32_t *t32 = (uint32_t *)tb, *p32 = (uint32_t *)(tb + 0x1000);
    t32[0x00 / 4] = 0xffffffffu;                        /* ExceptionList: the end of the SEH chain */
    t32[0x04 / 4] = (uint32_t)(uintptr_t)(stk + ssize); /* StackBase */
    t32[0x08 / 4] = (uint32_t)(uintptr_t)stk;           /* StackLimit */
    t32[0x18 / 4] = teb;                                /* Self */
    t32[0x20 / 4] = (uint32_t)w64_teb()->client_pid;      /* ClientId */
    t32[0x24 / 4] = (uint32_t)w64_teb()->client_tid;
    t32[0x2c / 4] = teb + 0xe10;                        /* ThreadLocalStoragePointer: the TLS slots for now */
    t32[0x30 / 4] = peb;
    p32[0x08 / 4] = image32;                            /* ImageBaseAddress */
    p32[0x18 / 4] = 0;                                  /* ProcessHeap: none of its own yet */
    p32[0xa4 / 4] = 10;                                 /* OSMajorVersion */
    p32[0xa8 / 4] = 0;
    p32[0xac / 4] = 19045;                              /* OSBuildNumber */
    p32[0xb0 / 4] = 2;                                  /* OSPlatformId: NT */
    uint8_t *vars = low + LOW_VARS;
    uint64_t tls64 = 0;
    syscall(SYS_arch_prctl, 0x1003 /* ARCH_GET_FS */, &tls64);
    *(uint64_t *)(vars + V_TLS64) = tls64;
    *(uint64_t *)(vars + V_TEB32) = teb;
    *(uint32_t *)(vars + V_START) = image32 + o->address_of_entry_point;
    *(uint64_t *)(vars + V_STACK32) = (uint64_t)(uintptr_t)top;
    /* Into 32-bit mode: DS, ES and FS the user data selector (a null one
     * faults there); FS's base the thread block.  From the selector load
     * on, winrun's own thread-local storage is out of reach: no C code. */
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

static uint32_t W k32_LoadLibraryA(uint64_t name)
{
    const char *n = str32(name);
    uint32_t h = n ? mod_handle(n, 1) : 0;
    if (!h) set_error(126);                 /* ERROR_MOD_NOT_FOUND */
    return h;
}

static uint32_t W k32_GetModuleHandleA(uint64_t name)
{
    if (!(uint32_t)name) return image32;
    uint32_t h = mod_handle(str32(name), 0);
    if (!h) {
        /* kernel32 and ntdll are loaded in every process */
        char base[64];
        w64_dll_base(str32(name), base, sizeof base);
        if (!strcmp(base, "kernel32") || !strcmp(base, "ntdll") || !strcmp(base, "kernelbase"))
            h = mod_handle(str32(name), 1);
    }
    if (!h) set_error(126);
    return h;
}

/* A stub for the function: a new import entry, or the one already made. */
static uint32_t W k32_GetProcAddress(uint64_t module, uint64_t name)
{
    uint32_t m = (uint32_t)module, n = (uint32_t)name;
    uint32_t i = (m - MOD_BASE) / 0x10000u;
    if (m < MOD_BASE || (m - MOD_BASE) % 0x10000u || i >= (uint32_t)nmods || n < 0x10000) {
        set_error(127);                     /* ERROR_PROC_NOT_FOUND (own exports, ordinals: not yet) */
        return 0;
    }
    const char *dll = mods[i], *fname = str32(name);
    for (int k = 0; k < nimports; k++) {
        char base[64];
        w64_dll_base(imports[k].dll, base, sizeof base);
        if (!strcmp(base, dll) && !strcmp(imports[k].name, fname)) return stub(k);
    }
    void *fn = fn_of(dll, fname);
    if (!fn) {
        set_error(127);
        return 0;
    }
    if (nimports >= MAX_IMPORTS - 1 || nimports >= (int)((LOW_SIZE - LOW_STUB) / 16) - 1) {
        set_error(8);                       /* ERROR_NOT_ENOUGH_MEMORY */
        return 0;
    }
    char *keep = strdup(fname);
    if (!keep) {
        set_error(8);
        return 0;
    }
    imports[nimports] = (struct import32){ dll, keep, fn, sig_of(fname) };
    return stub(nimports++);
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
