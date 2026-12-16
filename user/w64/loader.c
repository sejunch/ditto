/*
 * loader.c: winrun, which runs a 64-bit Windows console program.
 *
 *     winrun [--trace] PROGRAM.exe [ARGUMENT...]
 *
 * Ditto's kernel starts winrun by itself for a file that begins with
 * "MZ", so `rg.exe pattern` works from the shell like any program.
 *
 * Loading, as Windows' own loader does it for an .exe:
 *   1. map the image (SizeOfImage) at its preferred base, or anywhere
 *      and apply its base relocations;
 *   2. copy the headers and each section;
 *   3. bind every import, by name or ordinal, to this layer's functions
 *      (delay-load imports too, at once);
 *   4. set each section's protection;
 *   5. make the PEB and the main thread's TEB (GS points at it), give
 *      the thread its static TLS block and run the TLS callbacks;
 *   6. switch to a stack of SizeOfStackReserve and call the entry point.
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

/* Give a thread its copy of the program's static TLS, then run the TLS
 * callbacks with the reason (1 process attach, 2 thread attach). */
static void tls_setup(struct teb *t)
{
    struct pe_image *im = &w64_image;
    if (!im->tls_index) return;
    size_t n = im->tls_data_size + im->tls_zero_size;
    uint8_t *blk = calloc(1, n + 16);
    void **arr = calloc(*im->tls_index + 1, sizeof(void *));
    if (!blk || !arr) w64_die("스레드 지역 저장소에 쓸 메모리가 부족합니다", "out of memory for thread-local storage");
    memcpy(blk, im->tls_start, im->tls_data_size);
    arr[*im->tls_index] = blk;
    t->thread_local_storage = arr;
}

typedef void (WINAPI *tls_callback)(void *module, DWORD reason, void *reserved);

static void tls_callbacks(DWORD reason)
{
    if (!w64_image.tls_callbacks) return;
    for (void **cb = w64_image.tls_callbacks; *cb; cb++)
        ((tls_callback)*cb)(w64_image.base, reason, NULL);
}

void w64_thread_attach(struct teb *t)
{
    tls_setup(t);
    tls_callbacks(2);       /* DLL_THREAD_ATTACH */
}

void fls_thread_exit(struct teb *t);

void w64_thread_detach(struct teb *t)
{
    tls_callbacks(3);       /* DLL_THREAD_DETACH */
    fls_thread_exit(t);
}

/* ---- loading ---- */

static void *rva(uint32_t r)
{
    return w64_image.base + r;
}

static int load_file(const char *path, uint8_t **data, size_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return -errno; }
    uint8_t *p = mmap(NULL, st.st_size ? st.st_size : 1, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return -ENOMEM;
    *data = p;
    *size = st.st_size;
    return 0;
}

static void relocate(const struct pe_dirent *d, int64_t delta)
{
    uint8_t *p = rva(d->rva), *end = p + d->size;
    while (p + 8 <= end) {
        uint32_t page = *(uint32_t *)p, bsize = *(uint32_t *)(p + 4);
        if (bsize < 8 || p + bsize > end) w64_die("재배치 정보가 손상되었습니다", "damaged base relocations");
        for (uint16_t *e = (uint16_t *)(p + 8); (uint8_t *)e < p + bsize; e++) {
            int type = *e >> 12, off = *e & 0xfff;
            uint8_t *at = rva(page + off);
            if (at < w64_image.base || at + 8 > w64_image.base + w64_image.size) {
                if (type) w64_die("재배치 위치가 이미지 밖에 있습니다", "a base relocation lies outside the image");
                continue;
            }
            switch (type) {
            case 0: break;                                   /* padding */
            case 3: *(uint32_t *)at += (uint32_t)delta; break;   /* HIGHLOW */
            case 10: *(uint64_t *)at += delta; break;            /* DIR64 */
            default: w64_die("재배치 종류 %d는 지원하지 않습니다", "base relocation type %d isn't supported", type);
            }
        }
        p += bsize;
    }
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s += 32;
}

/* "KERNEL32.dll" -> "kernel32" */
static void dll_key(const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s", name);
    lower(out);
    size_t l = strlen(out);
    if (l > 4 && !strcmp(out + l - 4, ".dll")) out[l - 4] = 0;
}

static int missing_count;
static char missing_list[2048];

static void *bind(const char *dll, const struct pe_image *im, uint64_t thunk)
{
    char key[128];
    dll_key(dll, key, sizeof key);
    char name[256];
    if (thunk >> 63)
        snprintf(name, sizeof name, "#%u", (unsigned)(thunk & 0xffff));
    else
        snprintf(name, sizeof name, "%s", (char *)(im->base + (uint32_t)thunk + 2));
    void *fn = w64_lookup(key, name);
    if (fn) return fn;
    if (!w64_known_dll(key) && !getenv("WINRUN_LAX"))
        w64_die("%s에 필요한 %s를 Ditto가 제공하지 않습니다 (함수 %s)", "%s needs %s, which Ditto doesn't provide (function %s)", im->path, dll, name);
    missing_count++;
    size_t l = strlen(missing_list);
    if (l < sizeof missing_list - 80)
        snprintf(missing_list + l, sizeof missing_list - l, "%s%s!%s", l ? ", " : "", key, name);
    return w64_missing_stub(key, name);
}

static void imports(void)
{
    struct pe_image *im = &w64_image;
    const struct pe_dirent *d = &im_dir(im, PE_DIR_IMPORT);
    if (d->size) {
        for (struct pe_import *imp = rva(d->rva); imp->name; imp++) {
            const char *dll = rva(imp->name);
            uint64_t *names = rva(imp->original_first_thunk ? imp->original_first_thunk : imp->first_thunk);
            uint64_t *iat = rva(imp->first_thunk);
            for (size_t i = 0; names[i]; i++)
                iat[i] = (uint64_t)bind(dll, im, names[i]);
        }
    }
    d = &im_dir(im, PE_DIR_DELAY_IMPORT);
    if (d->size) {
        for (struct pe_delay *dl = rva(d->rva); dl->dll_name; dl++) {
            const char *dll = rva(dl->dll_name);
            uint64_t *names = rva(dl->import_name_table);
            uint64_t *iat = rva(dl->import_address_table);
            for (size_t i = 0; names[i]; i++)
                iat[i] = (uint64_t)bind(dll, im, names[i]);
            if (dl->module_handle) *(void **)rva(dl->module_handle) = im->base;
        }
    }
    if (missing_count && getenv("WINRUN_VERBOSE"))
        dprintf(2, "winrun: %d imported functions aren't in Ditto yet (they stop the program if called): %s\n",
                missing_count, missing_list);
}

static void protect(const struct pe_section *s, int nsec)
{
    for (int i = 0; i < nsec; i++) {
        uint32_t c = s[i].characteristics;
        int prot = 0;
        if (c & 0x40000000) prot |= PROT_READ;
        if (c & 0x80000000) prot |= PROT_WRITE | PROT_READ;
        if (c & 0x20000000) prot |= PROT_EXEC | PROT_READ;
        uint64_t start = s[i].virtual_address & ~0xfffull;
        uint64_t len = ((uint64_t)s[i].virtual_address + (s[i].virtual_size ? s[i].virtual_size : s[i].size_of_raw_data) + 0xfff) & ~0xfffull;
        if (len > start) mprotect(w64_image.base + start, len - start, prot);
    }
    mprotect(w64_image.base, 0x1000, PROT_READ);
}

const struct pe_opt *w64_opt;

static void load(const char *path)
{
    struct pe_image *im = &w64_image;
    uint8_t *f = NULL;
    size_t fsize = 0;
    int r = load_file(path, &f, &fsize);
    if (r) w64_die("%s: %s", "%s: %s", path, strerror(-r));
    snprintf(im->path, sizeof im->path, "%s", path);
    if (fsize < 0x40 || f[0] != 'M' || f[1] != 'Z') w64_die("%s는 윈도우 프로그램이 아닙니다 (MZ 머리가 없음)", "%s isn't a Windows program (no MZ header)", path);
    uint32_t pe = *(uint32_t *)(f + 0x3c);
    if (pe > fsize - 24 || memcmp(f + pe, "PE\0\0", 4)) w64_die("%s는 MS-DOS 프로그램입니다. 64비트 윈도우 프로그램만 실행됩니다", "%s is an MS-DOS program; only 64-bit Windows programs run", path);
    const struct pe_file *fh = (void *)(f + pe + 4);
    if (fh->machine == 0x14c) w64_die("%s는 32비트 윈도우 프로그램입니다. Ditto는 64비트(x64) 프로그램을 실행합니다", "%s is a 32-bit Windows program; Ditto runs 64-bit (x64) ones", path);
    if (fh->machine == 0xaa64) w64_die("%s는 ARM64 윈도우용입니다. Ditto는 x64 프로그램을 실행합니다", "%s is for ARM64 Windows; Ditto runs x64 ones", path);
    if (fh->machine != 0x8664) w64_die("%s: 기계 종류 0x%x는 x64가 아닙니다", "%s: machine type 0x%x isn't x64", path, fh->machine);
    const struct pe_opt *o = (void *)(fh + 1);
    if (o->magic != 0x20b) w64_die("%s: PE32+ 이미지가 아닙니다", "%s: not a PE32+ image", path);
    if (fh->characteristics & 0x2000) w64_die("%s는 DLL이지 프로그램이 아닙니다", "%s is a DLL, not a program", path);
    if (o->subsystem != 3 && o->subsystem != 2)
        w64_die("%s: 하위 시스템 %u는 윈도우 프로그램이 아닙니다", "%s: subsystem %u isn't a Windows program", path, o->subsystem);
    const struct pe_section *sec = (void *)((uint8_t *)o + fh->size_of_optional_header);
    if ((uint8_t *)(sec + fh->number_of_sections) > f + fsize) w64_die("%s: 섹션 표가 손상되었습니다", "%s: damaged section table", path);

    im->size = (o->size_of_image + 0xfff) & ~0xfffull;
    uint8_t *want = (uint8_t *)o->image_base;
    uint8_t *base = mmap(want, im->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) w64_die("%s: %lu KB를 올릴 자리가 없습니다", "%s: no room for %lu KB", path, (unsigned long)(im->size >> 10));
    im->base = base;
    memcpy(base, f, o->size_of_headers < fsize ? o->size_of_headers : fsize);
    for (int i = 0; i < fh->number_of_sections; i++) {
        const struct pe_section *s = &sec[i];
        uint32_t n = s->size_of_raw_data;
        if (s->virtual_size && n > s->virtual_size) n = s->virtual_size;
        if (!n) continue;
        if ((uint64_t)s->pointer_to_raw_data + n > fsize || (uint64_t)s->virtual_address + n > im->size)
            w64_die("%s: 섹션 %.8s가 파일이나 이미지 밖에 있습니다", "%s: section %.8s lies outside the file or the image", path, s->name);
        memcpy(base + s->virtual_address, f + s->pointer_to_raw_data, n);
    }
    /* From here on, read the headers from the mapped copy. */
    fh = (void *)(base + pe + 4);
    o = (void *)(fh + 1);
    w64_opt = o;
    sec = (void *)((uint8_t *)o + fh->size_of_optional_header);
    if (base != want) {
        if (!im_dir(im, PE_DIR_BASERELOC).size || (fh->characteristics & 1))
            w64_die("%s는 %p에 실려야 하는데 그 자리가 이미 쓰이고 있고, 재배치 정보도 없습니다", "%s must load at %p, which is taken, and has no relocations", path, want);
        relocate(&im_dir(im, PE_DIR_BASERELOC), base - want);
        ((struct pe_opt *)o)->image_base = (uint64_t)base;
    }
    im->entry = o->address_of_entry_point;
    im->stack_reserve = o->size_of_stack_reserve;
    im->stack_commit = o->size_of_stack_commit;
    im->subsystem = o->subsystem;
    imports();

    const struct pe_dirent *t = &im_dir(im, PE_DIR_TLS);
    if (t->size) {
        const struct pe_tls *tls = rva(t->rva);
        im->tls_start = (uint8_t *)tls->start_address_of_raw_data;
        im->tls_data_size = tls->end_address_of_raw_data - tls->start_address_of_raw_data;
        im->tls_zero_size = tls->size_of_zero_fill;
        im->tls_index = (uint32_t *)tls->address_of_index;
        im->tls_callbacks = (void **)tls->address_of_callbacks;
        if (im->tls_index) *im->tls_index = 0;
    }
    const struct pe_dirent *x = &im_dir(im, PE_DIR_EXCEPTION);
    if (x->size) {
        im->pdata = rva(x->rva);
        im->pdata_count = x->size / 12;
    }
    protect(sec, fh->number_of_sections);
    munmap(f, fsize ? fsize : 1);
}

/* ---- starting ---- */

void w64_init_process(int argc, char **argv, const char *exe);
void w64_signals(void);

typedef DWORD (WINAPI *entry_fn)(void *peb);
WINAPI void k32_ExitProcess(UINT code);

/* Call entry(peb) on a fresh stack, with the 32-byte home area Windows
 * code expects above its return address. */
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
                   "Runs a 64-bit Windows console program on Ditto.\n");
    else
        dprintf(2, "사용법: winrun [--trace] 프로그램.exe [인자...]\n"
                   "64비트 윈도우 콘솔 프로그램을 Ditto에서 실행합니다.\n");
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

int main(int argc, char **argv)
{
    find_self(argv[0]);
    const char *lang = getenv("LANG");
    quiet_ko = lang && !strncmp(lang, "en", 2);
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--trace")) w64_trace = 1;
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) usage();
        else break;
    }
    if (i >= argc) usage();
    if (getenv("WINRUN_TRACE")) w64_trace = 1;
    const char *exe = argv[i];
    load(exe);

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
    tls_setup(t);
    tls_callbacks(1);           /* DLL_PROCESS_ATTACH */
    start_on(stk + 0x1000 + ssize, (entry_fn)(w64_image.base + w64_image.entry));
}
