/*
 * loader.c: winrun, which runs a 64-bit Windows console program.
 *
 *     winrun [--trace] PROGRAM.exe [ARGUMENT...]
 *     winrun --missing PROGRAM.exe     what it needs that winrun lacks (missing.c)
 *
 * Ditto's kernel starts winrun by itself for a file that begins with
 * "MZ", so `rg.exe pattern` works from the shell like any program.
 *
 * Starting, as Windows does it for an .exe:
 *   1. load the program and the DLLs it brings (module.c), binding
 *      their imports to this layer's functions and to each other;
 *   2. make the PEB and the main thread's TEB (GS points at it);
 *   3. switch to a stack of SizeOfStackReserve; there give the thread
 *      its static TLS blocks, tell each DLL (DllMain) and the program's
 *      TLS callbacks that the process is starting, and call the entry
 *      point.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "w64.h"
#include "pe.h"

struct pe_image w64_image;
struct peb w64_peb;
int w64_trace;
static int quiet_ko;

int w64_english(void)
{
    const char *l = getenv("LANG");
    return l && !strncmp(l, "en", 2);
}

/* the message in Korean, or in English when LANG starts with "en";
 * both formats take the same arguments */
_Noreturn void w64_die(const char *ko, const char *en, ...)
{
    char buf[1024];
    const char *fmt = w64_english() ? en : ko;
    va_list ap;
    va_start(ap, en);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    dprintf(2, "winrun: %s\n", buf);
    _exit(127);
}

void w64_set_gs(struct teb *t)
{
    syscall(SYS_arch_prctl, 0x1001 /* ARCH_SET_GS */, (unsigned long)t);
}

struct teb *w64_teb(void)
{
    struct teb *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return t;
}

struct teb *w64_new_teb(void *stack_low, void *stack_high)
{
    struct teb *t = mmap(NULL, TEB_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) return NULL;
    memset(t, 0, sizeof *t);
    t->self = t;
    t->peb = &w64_peb;
    t->stack_base = stack_high;
    t->stack_limit = stack_low;
    t->client_pid = getpid();
    t->client_tid = syscall(SYS_gettid);
    return t;
}

const struct pe_opt *w64_opt;

/* ---- starting ---- */

void w64_init_process(int argc, char **argv, const char *exe);
void w64_signals(void);

typedef DWORD (WINAPI *entry_fn)(void *peb);
WINAPI void k32_ExitProcess(UINT code);

/* Call entry(peb) on a fresh stack, with the 32-byte home area Windows
 * code expects above its return address. */
static entry_fn program_entry;

/* the first Windows-convention code on the program's stack: the DLLs'
 * DllMain and TLS callbacks run here, then the program */
static DWORD WINAPI boot(void *peb)
{
    w64_process_attach(w64_teb());
    return program_entry(peb);
}

static _Noreturn void start_on(void *stack_top, entry_fn entry)
{
    __asm__ volatile(
        "mov %0, %%rsp\n\t"
        "and $-16, %%rsp\n\t"
        "sub $0x20, %%rsp\n\t"
        "mov %2, %%rcx\n\t"
        "call *%1\n\t"
        "mov %%eax, %%ecx\n\t"
        "call *%3\n\t"
        "ud2\n\t"
        :
        : "r"(stack_top), "r"(entry), "r"(&w64_peb), "r"(k32_ExitProcess)
        : "memory");
    __builtin_unreachable();
}

static void usage(void)
{
    if (quiet_ko)
        dprintf(2, "usage: winrun [--trace] PROGRAM.exe [ARGUMENT...]\n"
                   "       winrun --missing PROGRAM.exe   what it needs that Ditto lacks, its DLLs too\n"
                   "Runs a Windows program (64- or 32-bit) on Ditto.\n");
    else
        dprintf(2, "사용법: winrun [--trace] 프로그램.exe [인자...]\n"
                   "       winrun --missing 프로그램.exe   Ditto에 없어서 못 쓰는 것 (프로그램의 DLL까지)\n"
                   "윈도우 프로그램(64비트, 32비트)을 Ditto에서 실행합니다.\n");
    exit(2);
}

/* winrun's own file, to start Windows children with */
const char *w64_self = "/bin/winrun";

static void find_self(const char *argv0)
{
    static char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = 0;
        w64_self = buf;
    } else if (argv0 && strchr(argv0, '/') && realpath(argv0, buf)) {
        w64_self = buf;
    }
}

static int is_pe32(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint8_t h[0x200];
    ssize_t n = read(fd, h, sizeof h);
    close(fd);
    if (n < 0x40 || h[0] != 'M' || h[1] != 'Z') return 0;
    uint32_t pe = *(uint32_t *)(h + 0x3c);
    if (pe + 6 > (uint32_t)n || memcmp(h + pe, "PE\0\0", 4)) return 0;
    return *(uint16_t *)(h + pe + 4) == 0x14c;
}

static int run_pe32(const char *path, int verbose, int argc, char **argv)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0) {
        perror(path);
        return 1;
    }
    uint8_t *f = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) {
        perror(path);
        return 1;
    }
    if (verbose) {
        int r = pe32_report(path, f, (size_t)st.st_size, verbose);
        munmap(f, (size_t)st.st_size);
        return r;
    }
    /* Running: the process and a 64-bit thread block for winrun's own
     * functions (they run on this stack), then the program in 32-bit mode. */
    size_t ssize = 1u << 20;
    uint8_t *stk = mmap(NULL, ssize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    struct teb *t = stk == MAP_FAILED ? NULL : w64_new_teb(stk, stk + ssize);
    if (!t) w64_die("스레드 환경 블록(TEB)에 쓸 메모리가 없습니다", "no memory for the thread environment block");
    w64_peb.os_major = 10;
    w64_peb.os_minor = 0;
    w64_peb.os_build = 19045;
    w64_peb.os_platform = 2;
    w64_init_process(argc, argv, path);
    w64_set_gs(t);
    pe32_args(argc, argv);
    return pe32_run(path, f, (size_t)st.st_size);
}

int main(int argc, char **argv)
{
    int info32 = 0;
    find_self(argv[0]);
    const char *lang = getenv("LANG");
    quiet_ko = lang && !strncmp(lang, "en", 2);
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--trace")) w64_trace = 1;
        else if (!strcmp(argv[i], "--info32")) info32 = 1;
        else if (!strcmp(argv[i], "--info32-all")) info32 = 2;      /* also each function with no 32-bit signature */
        else if (!strcmp(argv[i], "--missing")) return w64_missing_main(argc - i - 1, argv + i + 1);
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) usage();
        else break;
    }
    if (i >= argc) usage();
    if (getenv("WINRUN_TRACE")) w64_trace = 1;
    const char *exe = argv[i];
    /* the handles a Windows parent passed, before anything else takes a handle */
    void w64_xproc_init(void);
    if (!info32) w64_xproc_init();
    /* A 32-bit program: map it and say what running it will take (pe32.c). */
    if (is_pe32(exe)) return run_pe32(exe, info32, argc - i, argv + i);
    if (info32) {
        dprintf(2, "%s: 32비트 윈도우 프로그램이 아닙니다\n", exe);
        return 1;
    }
    w64_load_main(exe);

    /* The main thread's stack: SizeOfStackReserve, at least 8 MB, below a
     * guard page. */
    size_t ssize = w64_image.stack_reserve;
    if (ssize < (8u << 20)) ssize = 8u << 20;
    ssize = (ssize + 0xffff) & ~0xffffull;
    uint8_t *stk = mmap(NULL, ssize + 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stk == MAP_FAILED) w64_die("주 스레드의 스택에 쓸 메모리가 없습니다", "no memory for the main thread's stack");
    mprotect(stk, 0x1000, PROT_NONE);
    struct teb *t = w64_new_teb(stk + 0x1000, stk + 0x1000 + ssize);
    if (!t) w64_die("스레드 환경 블록(TEB)에 쓸 메모리가 없습니다", "no memory for the thread environment block");
    w64_peb.image_base = w64_image.base;
    w64_peb.os_major = 10;
    w64_peb.os_minor = 0;
    w64_peb.os_build = 19045;
    w64_peb.os_platform = 2;
    w64_init_process(argc - i, argv + i, exe);
    w64_set_gs(t);
    w64_signals();
    program_entry = (entry_fn)(w64_image.base + w64_image.entry);
    start_on(stk + 0x1000 + ssize, boot);
}
