/*
 * crash.c: what winrun keeps for the day a Windows program crashes, and
 * the report it writes then.
 *
 * When nothing in the program handles an exception (an access
 * violation, a C++ exception nobody caught...), seh.c (64-bit) or pe32.c
 * (32-bit) prints one line and the program ends.  One line seldom says
 * why, so winrun also writes a file the user can send as it is:
 *
 *   ~/ditto-crash/winrun-PROGRAM-YYYYmmdd-HHMMSS.txt
 *
 * with the registers, where it happened (module+offset, and the nearest
 * export before it), the return addresses found on the stack resolved the
 * same way, the last 64 Windows functions winrun was asked for, the
 * loaded modules with their bases, and the functions the program wanted
 * that winrun doesn't have.
 *
 * The last calls come from a ring of 64 names.  A 32-bit program's calls
 * all pass pe32.c's dispatcher, which notes each one.  A 64-bit program
 * calls winrun's functions directly, so each function it imports is
 * given a stub of a few instructions that stores the name in the ring
 * and jumps on (rax, r10 and r11 are free at a call in Windows' calling
 * convention; the stack and every argument are left as they are).  The
 * C library, the C++ library and OpenGL/Vulkan are left out: they are
 * called too often to be worth it and say little about a crash.  The
 * ring is shared by the threads without a lock: a name may be lost when
 * two threads store at once, which a report can live with.
 * WINRUN_NORING=1 turns the stubs off.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "pe.h"
#include "w64.h"
#include "crash.h"

/* ---- the ring of recent calls ---- */

#define RING 64
static struct {
    uint32_t pos;
    uint32_t pad;
    const char *name[RING];
} ring;

void w64_ring_note(const char *name) { ring.name[ring.pos++ & (RING - 1)] = name; }

static int ring_off = -1;

static int ring_wanted(const char *dll, const char *name)
{
    if (ring_off < 0) ring_off = getenv("WINRUN_NORING") != NULL;
    if (ring_off || name[0] == '_' || name[0] == '?') return 0;
    static const char *const hot[] = { "crt", "msvcp", "vcruntime140", "opengl32", "glu32", "vulkan-1" };
    for (size_t i = 0; i < sizeof hot / sizeof *hot; i++)
        if (!strcmp(dll, hot[i])) return 0;
    return 1;
}

/* the stubs, one per function, in pages of their own */
static uint8_t *stub_page, *stub_next;
#define STUB_SIZE 48
#define NCACHE 8192
static struct { void *fn; void *stub; } cache[NCACHE];
static pthread_mutex_t stub_lock = PTHREAD_MUTEX_INITIALIZER;

void *w64_ring_stub(const char *dll, const char *name, void *fn)
{
    if (!fn || !ring_wanted(dll, name)) return fn;
    pthread_mutex_lock(&stub_lock);
    size_t h = ((uintptr_t)fn >> 4) % NCACHE;
    for (size_t k = 0; k < NCACHE; k++, h = (h + 1) % NCACHE) {
        if (cache[h].fn == fn) {
            void *s = cache[h].stub;
            pthread_mutex_unlock(&stub_lock);
            return s;
        }
        if (!cache[h].fn) break;
    }
    if (cache[h].fn) {                      /* full: no stub */
        pthread_mutex_unlock(&stub_lock);
        return fn;
    }
    if (!stub_page || stub_next + STUB_SIZE > stub_page + 65536) {
        void *p = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            pthread_mutex_unlock(&stub_lock);
            return fn;
        }
        stub_page = stub_next = p;
    }
    uint8_t *s = stub_next, *p = s;
    stub_next += STUB_SIZE;
    uint64_t r = (uint64_t)(uintptr_t)&ring, nm = (uint64_t)(uintptr_t)name, f = (uint64_t)(uintptr_t)fn;
    *p++ = 0x49, *p++ = 0xba, memcpy(p, &r, 8), p += 8;            /* mov $ring,%r10 */
    *p++ = 0x41, *p++ = 0x8b, *p++ = 0x02;                          /* mov (%r10),%eax */
    *p++ = 0x41, *p++ = 0x83, *p++ = 0x02, *p++ = 0x01;             /* addl $1,(%r10) */
    *p++ = 0x83, *p++ = 0xe0, *p++ = RING - 1;                      /* and $63,%eax */
    *p++ = 0x49, *p++ = 0xbb, memcpy(p, &nm, 8), p += 8;           /* mov $name,%r11 */
    *p++ = 0x4d, *p++ = 0x89, *p++ = 0x5c, *p++ = 0xc2, *p++ = 0x08; /* mov %r11,8(%r10,%rax,8) */
    *p++ = 0x48, *p++ = 0xb8, memcpy(p, &f, 8), p += 8;            /* mov $fn,%rax */
    *p++ = 0xff, *p++ = 0xe0;                                       /* jmp *%rax */
    cache[h].fn = fn;
    cache[h].stub = s;
    pthread_mutex_unlock(&stub_lock);
    return s;
}

/* ---- missing functions the program called ---- */

static char called_missing[2048];
static pthread_mutex_t missing_lock = PTHREAD_MUTEX_INITIALIZER;

int w64_note_called_missing(const char *what)
{
    static char seen[8192];         /* every one, to say each once: "\nwhat\n..." */
    char key[300];
    snprintf(key, sizeof key, "\n%s\n", what);
    pthread_mutex_lock(&missing_lock);
    int fresh = !strstr(seen, key);
    if (fresh) {
        size_t s = strlen(seen);
        if (s + strlen(key) < sizeof seen) memcpy(seen + s, key, strlen(key) + 1);
        size_t l = strlen(called_missing);
        if (l + strlen(what) + 3 < sizeof called_missing)
            snprintf(called_missing + l, sizeof called_missing - l, "%s%s", l ? ", " : "", what);
    }
    pthread_mutex_unlock(&missing_lock);
    return fresh;
}

/* ---- addresses by module and export ---- */

/* the named export at or before rva in an image mapped at base (PE32 or
 * PE32+): its name, and its distance in *off */
const char *w64_export_before(const uint8_t *base, uint64_t size, uint32_t rva, uint32_t *off)
{
    if (!base || size < 0x200 || base[0] != 'M' || base[1] != 'Z') return NULL;
    uint32_t pe = *(const uint32_t *)(base + 0x3c);
    if (pe > size - 24 - 112 - 16 * 8 || memcmp(base + pe, "PE\0\0", 4)) return NULL;
    const uint8_t *o = base + pe + 24;
    uint16_t magic = *(const uint16_t *)o;
    uint32_t at = magic == 0x10b ? 96 : magic == 0x20b ? 112 : 0;
    if (!at || *(const uint32_t *)(o + at - 4) < 1) return NULL;
    uint32_t er = *(const uint32_t *)(o + at), es = *(const uint32_t *)(o + at + 4);
    if (!er || es < 40 || er >= size || es > size - er) return NULL;
    const uint32_t *e = (const uint32_t *)(base + er);
    uint32_t nfn = e[5], nnames = e[6], afn = e[7], anames = e[8], aords = e[9];
    if (afn >= size || nfn > (size - afn) / 4 || anames >= size || nnames > (size - anames) / 4 || aords >= size ||
        nnames > (size - aords) / 2)
        return NULL;
    const char *best = NULL;
    uint32_t best_rva = 0;
    for (uint32_t i = 0; i < nnames; i++) {
        uint16_t ord = ((const uint16_t *)(base + aords))[i];
        if (ord >= nfn) continue;
        uint32_t f = ((const uint32_t *)(base + afn))[ord];
        uint32_t nr = ((const uint32_t *)(base + anames))[i];
        if (f > rva || f < best_rva || (f >= er && f < er + es) || nr >= size) continue;
        best = (const char *)(base + nr);
        best_rva = f;
    }
    if (best) *off = rva - best_rva;
    return best;
}

/* An address in winrun itself: the winrun function of a Windows DLL's
 * nearest below it (only a guess: winrun's own functions lie between) */
static int in_winrun(uint64_t a, char *buf, size_t n)
{
    extern char __executable_start[], etext[];
    if (a < (uint64_t)(uintptr_t)__executable_start || a >= (uint64_t)(uintptr_t)etext) return 0;
    const char *dll, *name;
    uint64_t fn;
    if (w64_export_near((const void *)(uintptr_t)a, &dll, &name, &fn) && a - fn < 0x4000)
        snprintf(buf, n, "winrun+0x%lx (near %s!%s+0x%lx)", (unsigned long)(a - (uint64_t)(uintptr_t)__executable_start),
                 dll, name, (unsigned long)(a - fn));
    else
        snprintf(buf, n, "winrun+0x%lx", (unsigned long)(a - (uint64_t)(uintptr_t)__executable_start));
    return 1;
}

int w64_addr_name(char *buf, size_t n, uint64_t a)
{
    struct pe_image *im = w64_module_at((const void *)(uintptr_t)a);
    if (im) {
        const char *me = strrchr(im->path, '/');
        uint32_t rva = (uint32_t)(a - (uint64_t)(uintptr_t)im->base), off = 0;
        const char *ex = w64_export_before(im->base, im->size, rva, &off);
        if (ex)
            snprintf(buf, n, "%s+0x%x (%s+0x%x)", me ? me + 1 : im->path, rva, ex, off);
        else
            snprintf(buf, n, "%s+0x%x", me ? me + 1 : im->path, rva);
        return 1;
    }
    if (in_winrun(a, buf, n)) return 1;
    snprintf(buf, n, "0x%lx", (unsigned long)a);
    return 0;
}

/* whether the bytes before a look like a call's: e8 rel32, ff /2 */
int w64_after_call(const uint8_t *a)
{
    if (a[-5] == 0xe8) return 1;
    if (a[-2] == 0xff && (a[-1] & 0x38) == 0x10) return 1;                 /* call *%reg */
    if (a[-3] == 0xff && (a[-2] & 0x38) == 0x10) return 1;                 /* call *d8(%reg), rex */
    if (a[-6] == 0xff && (a[-5] & 0x38) == 0x10) return 1;                 /* call *d32(%reg), *rip */
    if (a[-7] == 0xff && (a[-6] & 0x38) == 0x10) return 1;                 /* with a SIB byte */
    return 0;
}

/* ---- the report ---- */

void (*w64_crash_more)(FILE *f);       /* pe32.c: its modules and missing functions */

static int mkdirs(const char *dir)
{
    return mkdir(dir, 0755) == 0 || errno == EEXIST;
}

FILE *w64_crash_open(const char *exe, char *path, size_t n)
{
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/root";
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/ditto-crash", home);
    if (!mkdirs(dir)) {
        snprintf(dir, sizeof dir, "/tmp/ditto-crash");
        if (!mkdirs(dir)) return NULL;
    }
    const char *b = strrchr(exe, '/');
    b = b ? b + 1 : exe;
    char name[96];
    size_t k = 0;
    for (; b[k] && k + 1 < sizeof name; k++) name[k] = b[k] == ' ' || b[k] == '\\' ? '_' : b[k];
    name[k] = 0;
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    FILE *f = NULL;
    for (int i = 0; i < 100 && !f; i++) {
        if (i) snprintf(path, n, "%s/winrun-%s-%s-%d.txt", dir, name, stamp, i);
        else snprintf(path, n, "%s/winrun-%s-%s.txt", dir, name, stamp);
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0) f = fdopen(fd, "w");
        else if (errno != EEXIST) return NULL;
    }
    if (!f) return NULL;
    char when[64];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S %z", &tm);
    char build[128] = "";
    FILE *bf = fopen("/lib/ditto/build", "r");
    if (bf) {
        size_t r = fread(build, 1, sizeof build - 1, bf);
        build[r] = 0;
        for (char *p = build; *p; p++)
            if (*p == '\n') *p = ' ';
        fclose(bf);
    }
    fprintf(f, "winrun crash report\nprogram: %s\ntime: %s\nditto build: %s\npid: %d\n\n", exe, when,
            *build ? build : "(unknown)", (int)getpid());
    return f;
}

void w64_crash_tail(FILE *f)
{
    fprintf(f, "\nlast Windows functions called (oldest first):\n");
    uint32_t pos = ring.pos;
    int any = 0;
    for (uint32_t i = pos > RING ? pos - RING : 0; i < pos; i++) {
        const char *nm = ring.name[i & (RING - 1)];
        if (nm) fprintf(f, "  %s\n", nm), any = 1;
    }
    if (!any) fprintf(f, "  (none noted)\n");
    if (w64_nmodules) fprintf(f, "\nmodules:\n");
    for (int i = 0; i < w64_nmodules; i++) {
        struct pe_image *im = w64_modules[i];
        if (im) fprintf(f, "  %016lx %8lx  %s\n", (unsigned long)(uintptr_t)im->base, (unsigned long)im->size, im->path);
    }
    if (w64_crash_more) w64_crash_more(f);
    const char *m = w64_missing_imports();
    fprintf(f, "\nimported but missing in winrun: %s\n", m && *m ? m : "(none)");
    fprintf(f, "missing and called: %s\n", *called_missing ? called_missing : "(none)");
}

void w64_crash_done(FILE *f, const char *path)
{
    fclose(f);
    const char *l = getenv("LANG");
    char msg[1200];
    int k = l && !strncmp(l, "en", 2)
                ? snprintf(msg, sizeof msg, "winrun: crash report saved to %s\n", path)
                : snprintf(msg, sizeof msg, "winrun: 오류 보고서를 %s에 저장했습니다\n", path);
    if (write(2, msg, (size_t)k) < 0) return;
}
