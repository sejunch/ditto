/*
 * crt32.c: the C runtime of 32-bit programs (msvcrt, the UCRT's
 * api-ms-win-crt-* DLLs) on top of winrun's 64-bit one.
 *
 * Most C runtime functions take and return plain values and pointers to
 * memory the program gave them, and go to winrun's 64-bit function as they
 * are, by their signatures (pe32.c's letters, below).  What differs in
 * 32 bits, and is done here:
 *
 *  - floating point: a double argument takes two stack slots and goes in
 *    an xmm register; the result comes back in the x87's st(0) ('d', 'f').
 *    The program's x87 control word (Direct3D 9 lowers the precision) is
 *    kept by pe32.c's dispatcher while winrun's code runs, and _controlfp
 *    and its kin read and set it there; the MXCSR is shared as it is.
 *    Old compilers' helpers that take their arguments in st(0) and st(1)
 *    (_CIpow, _CIsqrt...) and _ftol are 32-bit code made here.
 *  - memory the function keeps (strerror's buffer, setlocale's name,
 *    localeconv's structure, localtime's struct tm) lives above 4 GiB:
 *    the program gets a copy below, per thread and function, overwritten
 *    by the next call as the C runtime's own buffer would be.
 *  - FILE: 32-byte stand-ins below 4 GiB in msvcrt's layout (the _iob
 *    array, stdin first), each tied to winrun's FILE.  _file and the
 *    end-of-file and error bits of _flag are kept up to date, and _cnt is
 *    0, so the old inline getc and putc call _filbuf and _flsbuf.
 *  - time_t: msvcrt's time, localtime, _stat, _findfirst... are the
 *    32-bit ones (_time32, _localtime32, _stat32, _findfirst32).
 *  - functions the program passes its own functions to (bsearch, signal,
 *    __dllonexit) call them as 32-bit code.
 *  - scanf's arguments (pointers) widened to 8 bytes each.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "w64.h"
#include "pe32.h"

#define W __attribute__((ms_abi))

static void *u32p(uint64_t a) { return (void *)(uintptr_t)(uint32_t)a; }
static uint32_t p32a(const void *p) { return (uint32_t)(uintptr_t)p; }

/* winrun's 64-bit C runtime */
struct crt_file;
WINAPI int *crt__errno(void);
WINAPI void crt_free(void *p);
struct crt_file *crt_stdstream(int i);
WINAPI int crt_fclose(struct crt_file *f);
WINAPI int crt__pclose(struct crt_file *f);
WINAPI int crt_feof(struct crt_file *f);
WINAPI int crt_ferror(struct crt_file *f);
WINAPI int crt__fileno(struct crt_file *f);
WINAPI int crt_fopen_s(struct crt_file **pf, const char *path, const char *mode);
WINAPI int crt__wfopen_s(struct crt_file **pf, const WCHAR *path, const WCHAR *mode);
WINAPI struct crt_file *crt_freopen(const char *path, const char *mode, struct crt_file *f);
WINAPI struct crt_file *crt__wfreopen(const WCHAR *path, const WCHAR *mode, struct crt_file *f);
WINAPI int crt_tmpfile_s(struct crt_file **pf);
WINAPI int crt___stdio_common_vfprintf(uint64_t opts, struct crt_file *f, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vfwprintf(uint64_t opts, struct crt_file *f, const WCHAR *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsprintf(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsprintf_s(uint64_t opts, char *buf, size_t n, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsnprintf_s(uint64_t opts, char *buf, size_t n, size_t count, const char *fmt,
                                          void *locale, char *ap);
WINAPI int crt___stdio_common_vswprintf(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vswprintf_s(uint64_t opts, WCHAR *buf, size_t n, const WCHAR *fmt, void *locale,
                                          char *ap);
WINAPI int crt___stdio_common_vsnwprintf_s(uint64_t opts, WCHAR *buf, size_t n, size_t count, const WCHAR *fmt,
                                           void *locale, char *ap);
WINAPI int crt___stdio_common_vfscanf(uint64_t opts, struct crt_file *f, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vfwscanf(uint64_t opts, struct crt_file *f, const WCHAR *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vsscanf(uint64_t opts, const char *s, size_t n, const char *fmt, void *locale, char *ap);
WINAPI int crt___stdio_common_vswscanf(uint64_t opts, const WCHAR *s, size_t n, const WCHAR *fmt, void *locale,
                                       char *ap);
WINAPI char *crt_setlocale(int cat, const char *name);
WINAPI char *crt_getenv(const char *name);
WINAPI int crt__putenv(const char *s);
WINAPI int crt__wputenv(const WCHAR *s);
WINAPI int crt__putenv_s(const char *name, const char *value);
WINAPI int crt__wputenv_s(const WCHAR *name, const WCHAR *value);
WINAPI WCHAR *crt__wgetenv(const WCHAR *name);
WINAPI const unsigned short *crt___pctype_func(void);
WINAPI const unsigned short *crt___pwctype_func(void);
WINAPI void crt__tzset(void);
WINAPI int crt__get_timezone(int32_t *v);
WINAPI int crt__get_daylight(int *v);
WINAPI int crt__get_dstbias(int32_t *v);
WINAPI char **crt___tzname(void);
WINAPI char *crt_strerror(int e);
WINAPI int crt_raise(int sig);
WINAPI int32_t crt__time32(int32_t *t);
WINAPI void *crt__localtime32(const int32_t *t);
WINAPI void *crt__localtime64(const int64_t *t);
WINAPI WCHAR *crt__wctime64(const int64_t *t);
WINAPI int crt__vscprintf(const char *fmt, char *ap);
WINAPI int crt__vscwprintf(const WCHAR *fmt, char *ap);
WINAPI char **crt___p__pgmptr(void);
WINAPI WCHAR **crt___p__wpgmptr(void);
WINAPI const char **crt___sys_errlist(void);
WINAPI int *crt___sys_nerr(void);
WINAPI int crt__dupenv_s(char **out, size_t *n, const char *name);
WINAPI int crt__wdupenv_s(WCHAR **out, size_t *n, const WCHAR *name);

/* ---- per-thread copies below 4 GiB ---- */

#define NLOW 24
static __thread struct lowbuf {
    const void *key;
    void *p;
    size_t cap;
} lowbufs[NLOW];
static __thread int lowbuf_next;

uint32_t crt32_low_copy(const void *key, const void *p, size_t n)
{
    if (!p) return 0;
    struct lowbuf *b = NULL;
    for (int i = 0; i < NLOW && !b; i++)
        if (lowbufs[i].key == key) b = &lowbufs[i];
    for (int i = 0; i < NLOW && !b; i++)
        if (!lowbufs[i].key) b = &lowbufs[i];
    if (!b) b = &lowbufs[lowbuf_next++ % NLOW];        /* more functions than slots: the oldest */
    if (b->cap < n) {
        void *q = h32_alloc(n < 64 ? 64 : n, 0);
        if (!q) return 0;
        h32_free(b->p);
        b->p = q;
        b->cap = n < 64 ? 64 : n;
    }
    b->key = key;
    memmove(b->p, p, n);
    return p32a(b->p);
}

/* errno: a cell below 4 GiB per thread, made the first time the program
 * asks for it; pe32.c's dispatcher keeps it and winrun's errno the same
 * across each C runtime call */
static __thread uint32_t *errno_cell, *doserrno_cell;

uint32_t *crt32_errno_cell(void) { return errno_cell; }

static uint32_t W c32_errno(void)
{
    if (!errno_cell) {
        errno_cell = h32_alloc(4, 1);
        if (errno_cell) *errno_cell = (uint32_t)*crt__errno();
    }
    return p32a(errno_cell);
}

static uint32_t W c32_doserrno(void)
{
    if (!doserrno_cell) doserrno_cell = h32_alloc(4, 1);
    return p32a(doserrno_cell);
}

/* ---- FILE ---- */

#define NF32 512                       /* _getmaxstdio's default */
#define F_PTR 0                        /* msvcrt's FILE: _ptr, _cnt, _base, _flag, _file, _charbuf, _bufsiz, _tmpfname */
#define F_CNT 1
#define F_FLAG 3
#define F_FILE 4
#define IOEOF 0x10
#define IOERR 0x20
static uint32_t *iob32;                /* NF32 stand-ins of 8 words */
static struct crt_file *files64[NF32];
static pthread_mutex_t files_lock = PTHREAD_MUTEX_INITIALIZER;

static void sync_locked(int i)
{
    uint32_t *s = iob32 + 8 * i;
    struct crt_file *f = files64[i];
    s[F_PTR] = s[2] = 0;
    s[F_CNT] = 0;                                       /* the inline getc and putc call _filbuf, _flsbuf */
    if (!f) return;
    s[F_FLAG] = (s[F_FLAG] & ~(uint32_t)(IOEOF | IOERR)) | (crt_feof(f) ? IOEOF : 0) | (crt_ferror(f) ? IOERR : 0);
    s[F_FILE] = (uint32_t)crt__fileno(f);
}

static void files_init(void)
{
    if (iob32) return;
    iob32 = h32_alloc(NF32 * 32, 1);
    if (!iob32) w64_die("32비트 FILE에 쓸 메모리가 없습니다", "no memory for 32-bit FILEs");
    for (int i = 0; i < 3; i++) {
        files64[i] = crt_stdstream(i);
        iob32[8 * i + F_FLAG] = i ? 0x2 : 0x1;          /* _IOWRT, _IOREAD */
        sync_locked(i);
    }
}

static int slot_of(uint32_t f)
{
    uint32_t base = p32a(iob32);
    if (!iob32 || f < base || f >= base + NF32 * 32 || (f - base) % 32) return -1;
    return (int)((f - base) / 32);
}

void *crt32_file64(uint32_t f)
{
    pthread_mutex_lock(&files_lock);
    files_init();
    int i = slot_of(f);
    struct crt_file *r = i >= 0 ? files64[i] : NULL;
    pthread_mutex_unlock(&files_lock);
    return r;
}

uint32_t crt32_file32(void *f)
{
    if (!f) return 0;
    pthread_mutex_lock(&files_lock);
    files_init();
    int at = -1;
    for (int i = 0; i < NF32 && at < 0; i++)
        if (files64[i] == f) at = i;                    /* freopen: the same stream */
    for (int i = 3; i < NF32 && at < 0; i++)
        if (!files64[i]) {
            at = i;
            files64[i] = f;
            memset(iob32 + 8 * i, 0, 32);
            iob32[8 * i + F_FLAG] = 0x80;               /* _IORW */
        }
    if (at >= 0) sync_locked(at);
    pthread_mutex_unlock(&files_lock);
    if (at < 0) {
        crt_fclose(f);
        *crt__errno() = 24;                             /* EMFILE */
        return 0;
    }
    return p32a(iob32 + 8 * at);
}

void crt32_file_sync(uint32_t f)
{
    pthread_mutex_lock(&files_lock);
    int i = slot_of(f);
    if (i >= 0) sync_locked(i);
    pthread_mutex_unlock(&files_lock);
}

/* the stand-in goes with the stream (stdin, stdout and stderr keep theirs) */
static struct crt_file *file_release(uint32_t f)
{
    pthread_mutex_lock(&files_lock);
    files_init();
    int i = slot_of(f);
    struct crt_file *c = i >= 0 ? files64[i] : NULL;
    if (i >= 3) files64[i] = NULL;
    pthread_mutex_unlock(&files_lock);
    return c;
}

static uint32_t W c32_fclose(uint64_t f)
{
    struct crt_file *c = file_release((uint32_t)f);
    if (!c) {
        *crt__errno() = 22;                             /* EINVAL */
        return (uint32_t)-1;
    }
    return (uint32_t)crt_fclose(c);
}

static uint32_t W c32_pclose(uint64_t f)
{
    struct crt_file *c = file_release((uint32_t)f);
    return c ? (uint32_t)crt__pclose(c) : (uint32_t)-1;
}

static uint32_t W c32_fcloseall(void)
{
    int n = 0;
    for (int i = 3; i < NF32; i++) {
        pthread_mutex_lock(&files_lock);
        struct crt_file *c = iob32 ? files64[i] : NULL;
        if (c) files64[i] = NULL;
        pthread_mutex_unlock(&files_lock);
        if (c && !crt_fclose(c)) n++;
    }
    return (uint32_t)n;
}

static uint32_t reopened(uint32_t old, struct crt_file *f)
{
    if (f) return crt32_file32(f);
    file_release(old);                                  /* failed: the stream is closed */
    return 0;
}

static uint32_t W c32_freopen(uint64_t path, uint64_t mode, uint64_t f)
{
    return reopened((uint32_t)f, crt_freopen(u32p(path), u32p(mode), crt32_file64((uint32_t)f)));
}

static uint32_t W c32_wfreopen(uint64_t path, uint64_t mode, uint64_t f)
{
    return reopened((uint32_t)f, crt__wfreopen(u32p(path), u32p(mode), crt32_file64((uint32_t)f)));
}

static uint32_t W c32_freopen_s(uint64_t out, uint64_t path, uint64_t mode, uint64_t f)
{
    uint32_t r = c32_freopen(path, mode, f);
    if ((uint32_t)out) *(uint32_t *)u32p(out) = r;
    return r ? 0 : (uint32_t)*crt__errno();
}

static uint32_t opened_s(uint64_t out, int e, struct crt_file *f)
{
    uint32_t r = e ? 0 : crt32_file32(f);
    if ((uint32_t)out) *(uint32_t *)u32p(out) = r;
    return e ? (uint32_t)e : r ? 0 : 24;
}

static uint32_t W c32_fopen_s(uint64_t out, uint64_t path, uint64_t mode)
{
    struct crt_file *f = NULL;
    int e = crt_fopen_s(&f, u32p(path), u32p(mode));
    return opened_s(out, e, f);
}

static uint32_t W c32_wfopen_s(uint64_t out, uint64_t path, uint64_t mode)
{
    struct crt_file *f = NULL;
    int e = crt__wfopen_s(&f, u32p(path), u32p(mode));
    return opened_s(out, e, f);
}

static uint32_t W c32_tmpfile_s(uint64_t out)
{
    struct crt_file *f = NULL;
    int e = crt_tmpfile_s(&f);
    return opened_s(out, e, f);
}

static uint32_t W c32_acrt_iob_func(uint64_t i)
{
    pthread_mutex_lock(&files_lock);
    files_init();
    pthread_mutex_unlock(&files_lock);
    return (uint32_t)i < 3 ? p32a(iob32 + 8 * (uint32_t)i) : 0;
}

static uint32_t W c32_iob_func(void) { return c32_acrt_iob_func(0); }

/* the UCRT's _get_stream_buffer_pointers (basic_filebuf reads and writes in place
 * through them): cells of the stand-in's own, which the inline paths see empty */
static uint32_t W c32_get_stream_buffer_pointers(uint64_t f, uint64_t base, uint64_t p, uint64_t cnt)
{
    static uint32_t *cells;
    pthread_mutex_lock(&files_lock);
    files_init();
    if (!cells) cells = h32_alloc(NF32 * 12, 1);
    int i = slot_of((uint32_t)f);
    pthread_mutex_unlock(&files_lock);
    if (i < 0 || !cells) return 22;                    /* EINVAL */
    uint32_t *c = cells + 3 * i;
    if ((uint32_t)base) *(uint32_t *)u32p(base) = p32a(c);
    if ((uint32_t)p) *(uint32_t *)u32p(p) = p32a(c + 1);
    if ((uint32_t)cnt) *(uint32_t *)u32p(cnt) = p32a(c + 2);
    return 0;
}

/* ---- printf and scanf: the forms pe32.c doesn't have ---- */

#define WIDEN(fmt, wide, va) uint64_t wa[64]; pe32_widen(u32p(fmt), wide, (const uint32_t *)u32p(va), wa, 64)

static uint32_t W c32_vfwprintf(uint64_t f, uint64_t fmt, uint64_t va)
{
    struct crt_file *c = crt32_file64((uint32_t)f);
    if (!c) return (uint32_t)-1;
    WIDEN(fmt, 1, va);
    return (uint32_t)crt___stdio_common_vfwprintf(4, c, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vwprintf(uint64_t fmt, uint64_t va) { return c32_vfwprintf(c32_acrt_iob_func(1), fmt, va); }
static uint32_t W c32_vswprintf(uint64_t buf, uint64_t fmt, uint64_t va)   /* msvcrt's: no count */
{
    WIDEN(fmt, 1, va);
    return (uint32_t)crt___stdio_common_vswprintf(4, u32p(buf), (size_t)-1, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vswprintf_c(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va)   /* C99's */
{
    WIDEN(fmt, 1, va);
    return (uint32_t)crt___stdio_common_vswprintf(4, u32p(buf), (uint32_t)n, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vsprintf_s(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt___stdio_common_vsprintf_s(0, u32p(buf), (uint32_t)n, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vswprintf_s(uint64_t buf, uint64_t n, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 1, va);
    return (uint32_t)crt___stdio_common_vswprintf_s(4, u32p(buf), (uint32_t)n, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vsnprintf_s(uint64_t buf, uint64_t n, uint64_t count, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    size_t cnt = (uint32_t)count == 0xffffffffu ? (size_t)-1 : (uint32_t)count;
    return (uint32_t)crt___stdio_common_vsnprintf_s(0, u32p(buf), (uint32_t)n, cnt, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vsnwprintf_s(uint64_t buf, uint64_t n, uint64_t count, uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 1, va);
    size_t cnt = (uint32_t)count == 0xffffffffu ? (size_t)-1 : (uint32_t)count;
    return (uint32_t)crt___stdio_common_vsnwprintf_s(4, u32p(buf), (uint32_t)n, cnt, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_vscprintf(uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 0, va);
    return (uint32_t)crt__vscprintf(u32p(fmt), (char *)wa);
}
static uint32_t W c32_vscwprintf(uint64_t fmt, uint64_t va)
{
    WIDEN(fmt, 1, va);
    return (uint32_t)crt__vscwprintf(u32p(fmt), (char *)wa);
}
static uint32_t W c32_common_vsnwprintf_s(uint64_t opts, uint64_t buf, uint64_t n, uint64_t count, uint64_t fmt,
                                          uint64_t loc, uint64_t va)
{
    WIDEN(fmt, 1, va);
    size_t cnt = (uint32_t)count == 0xffffffffu ? (size_t)-1 : (uint32_t)count;
    return (uint32_t)crt___stdio_common_vsnwprintf_s(opts, u32p(buf), (uint32_t)n, cnt, u32p(fmt), NULL, (char *)wa);
}

/* the varargs forms: the argument list itself (pe32.c's 'V') */
static uint32_t W c32_sprintf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_vsprintf_s(a[0], a[1], a[2], args + 12);
}
static uint32_t W c32_swprintf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_vswprintf_s(a[0], a[1], a[2], args + 12);
}
static uint32_t W c32_snprintf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_vsnprintf_s(a[0], a[1], a[2], a[3], args + 16);
}
static uint32_t W c32_snwprintf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_vsnwprintf_s(a[0], a[1], a[2], a[3], args + 16);
}
static uint32_t W c32_scprintf(uint64_t args) { return c32_vscprintf(*(uint32_t *)u32p(args), args + 4); }
static uint32_t W c32_scwprintf(uint64_t args) { return c32_vscwprintf(*(uint32_t *)u32p(args), args + 4); }
static uint32_t W c32_fwprintf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_vfwprintf(a[0], a[1], args + 8);
}
static uint32_t W c32_wprintf_s(uint64_t args) { return c32_vwprintf(*(uint32_t *)u32p(args), args + 4); }
static uint32_t W c32_printf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    WIDEN(a[0], 0, args + 4);
    return (uint32_t)crt___stdio_common_vfprintf(0, crt_stdstream(1), u32p(a[0]), NULL, (char *)wa);
}
static uint32_t W c32_fprintf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    struct crt_file *c = crt32_file64(a[0]);
    if (!c) return (uint32_t)-1;
    WIDEN(a[1], 0, args + 8);
    return (uint32_t)crt___stdio_common_vfprintf(0, c, u32p(a[1]), NULL, (char *)wa);
}
static uint32_t W c32_swprintf_c(uint64_t args)        /* the UCRT's swprintf(buf, n, fmt, ...) */
{
    const uint32_t *a = u32p(args);
    return c32_vswprintf_c(a[0], a[1], a[2], args + 12);
}

/* scanf: every argument a pointer (and a size after each %s, %c and %[ of
 * the _s forms), each widened to 8 bytes; how many the format reads */
#define SCANF_SECURE 1
static int scanf_slots(const void *fmt, int wide, int secure)
{
    int n = 0;
#define FC(i) (wide ? ((const WCHAR *)fmt)[i] : (WCHAR)((const unsigned char *)fmt)[i])
    for (int i = 0; fmt && FC(i); i++) {
        if (FC(i) != '%') continue;
        i++;
        if (FC(i) == '%') continue;
        int skip = FC(i) == '*';
        if (skip) i++;
        while (FC(i) && (FC(i) < 128 && strchr("0123456789hlLwIzjt", (char)FC(i)))) i++;
        WCHAR c = FC(i);
        if (!c) break;
        if (c == '[') {                                 /* a set: up to its ']' (one first is part of it) */
            i++;
            if (FC(i) == '^') i++;
            if (FC(i) == ']') i++;
            while (FC(i) && FC(i) != ']') i++;
            if (!FC(i)) break;
        }
        if (skip) continue;
        n++;
        if (secure && (c == 's' || c == 'S' || c == 'c' || c == 'C' || c == '[')) n++;
    }
#undef FC
    return n;
}

static void widen_ptrs(const uint32_t *ap, int n, uint64_t *out, int max)
{
    for (int i = 0; i < max; i++) out[i] = i < n ? ap[i] : 0;
}

#define WIDENP(fmt, wide, opts, va) \
    uint64_t wa[64]; \
    widen_ptrs((const uint32_t *)u32p(va), scanf_slots(u32p(fmt), wide, (opts) & SCANF_SECURE), wa, 64)

static uint32_t W c32_common_vsscanf(uint64_t opts, uint64_t s, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va)
{
    WIDENP(fmt, 0, opts, va);
    size_t len = (uint32_t)n == 0xffffffffu ? (size_t)-1 : (uint32_t)n;
    return (uint32_t)crt___stdio_common_vsscanf(opts, u32p(s), len, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_common_vswscanf(uint64_t opts, uint64_t s, uint64_t n, uint64_t fmt, uint64_t loc, uint64_t va)
{
    WIDENP(fmt, 1, opts, va);
    size_t len = (uint32_t)n == 0xffffffffu ? (size_t)-1 : (uint32_t)n;
    return (uint32_t)crt___stdio_common_vswscanf(opts, u32p(s), len, u32p(fmt), NULL, (char *)wa);
}
static uint32_t W c32_common_vfscanf(uint64_t opts, uint64_t f, uint64_t fmt, uint64_t loc, uint64_t va)
{
    struct crt_file *c = crt32_file64((uint32_t)f);
    if (!c) return (uint32_t)-1;
    WIDENP(fmt, 0, opts, va);
    uint32_t r = (uint32_t)crt___stdio_common_vfscanf(opts, c, u32p(fmt), NULL, (char *)wa);
    crt32_file_sync((uint32_t)f);
    return r;
}
static uint32_t W c32_common_vfwscanf(uint64_t opts, uint64_t f, uint64_t fmt, uint64_t loc, uint64_t va)
{
    struct crt_file *c = crt32_file64((uint32_t)f);
    if (!c) return (uint32_t)-1;
    WIDENP(fmt, 1, opts, va);
    uint32_t r = (uint32_t)crt___stdio_common_vfwscanf(opts, c, u32p(fmt), NULL, (char *)wa);
    crt32_file_sync((uint32_t)f);
    return r;
}

/* msvcrt's: wide %s is a wide string (legacy wide specifiers) */
#define LEGACY_WIDE 2
static uint32_t W c32_vsscanf(uint64_t s, uint64_t fmt, uint64_t va) { return c32_common_vsscanf(0, s, -1, fmt, 0, va); }
static uint32_t W c32_vswscanf(uint64_t s, uint64_t fmt, uint64_t va)
{
    return c32_common_vswscanf(LEGACY_WIDE, s, -1, fmt, 0, va);
}
static uint32_t W c32_vfscanf(uint64_t f, uint64_t fmt, uint64_t va) { return c32_common_vfscanf(0, f, fmt, 0, va); }
static uint32_t W c32_vscanf(uint64_t fmt, uint64_t va) { return c32_common_vfscanf(0, c32_acrt_iob_func(0), fmt, 0, va); }
static uint32_t W c32_sscanf(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vsscanf(0, a[0], -1, a[1], 0, args + 8);
}
static uint32_t W c32_sscanf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vsscanf(SCANF_SECURE, a[0], -1, a[1], 0, args + 8);
}
static uint32_t W c32_snscanf(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vsscanf(0, a[0], a[1], a[2], 0, args + 12);
}
static uint32_t W c32_swscanf(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vswscanf(LEGACY_WIDE, a[0], -1, a[1], 0, args + 8);
}
static uint32_t W c32_swscanf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vswscanf(LEGACY_WIDE | SCANF_SECURE, a[0], -1, a[1], 0, args + 8);
}
static uint32_t W c32_fscanf(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vfscanf(0, a[0], a[1], 0, args + 8);
}
static uint32_t W c32_fscanf_s(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vfscanf(SCANF_SECURE, a[0], a[1], 0, args + 8);
}
static uint32_t W c32_fwscanf(uint64_t args)
{
    const uint32_t *a = u32p(args);
    return c32_common_vfwscanf(LEGACY_WIDE, a[0], a[1], 0, args + 8);
}
static uint32_t W c32_scanf(uint64_t args)
{
    return c32_common_vfscanf(0, c32_acrt_iob_func(0), *(uint32_t *)u32p(args), 0, args + 4);
}
static uint32_t W c32_scanf_s(uint64_t args)
{
    return c32_common_vfscanf(SCANF_SECURE, c32_acrt_iob_func(0), *(uint32_t *)u32p(args), 0, args + 4);
}
static uint32_t W c32_wscanf(uint64_t args)
{
    return c32_common_vfwscanf(LEGACY_WIDE, c32_acrt_iob_func(0), *(uint32_t *)u32p(args), 0, args + 4);
}

/* ---- the floating-point control word ----
 * _controlfp's word is Windows' own abstraction of both the x87's control
 * word and SSE's MXCSR (on 32-bit Windows a program has both).  The x87's
 * is the program's, kept by pe32.c while winrun's code runs; the MXCSR is
 * the CPU's as it is. */
#define EM_INEXACT 0x1
#define EM_UNDERFLOW 0x2
#define EM_OVERFLOW 0x4
#define EM_ZERODIVIDE 0x8
#define EM_INVALID 0x10
#define EM_DENORMAL 0x80000
#define EM_AMBIGUOUS 0x80000000u
#define MCW_EM 0x8001f
#define RC_DOWN 0x100
#define RC_UP 0x200
#define MCW_RC 0x300
#define PC_24 0x20000
#define PC_53 0x10000
#define MCW_PC 0x30000
#define IC_AFFINE 0x40000
#define MCW_IC 0x40000
#define MCW_DN 0x03000000
#define DN_FLUSH 0x01000000
#define DN_FLUSH_OPERANDS 0x02000000           /* _DN_FLUSH_OPERANDS_SAVE_RESULTS: DAZ */
#define DN_FLUSH_RESULTS 0x03000000            /* _DN_SAVE_OPERANDS_FLUSH_RESULTS: FZ */

/* the six exception bits in the x87's order (invalid, denormal, zero divide, overflow, underflow, inexact) */
static const uint32_t em_bits[6] = { EM_INVALID, EM_DENORMAL, EM_ZERODIVIDE, EM_OVERFLOW, EM_UNDERFLOW, EM_INEXACT };

static uint32_t mxcsr_get(void)
{
    uint32_t m;
    __asm__ volatile("stmxcsr %0" : "=m"(m));
    return m;
}

static void mxcsr_set(uint32_t m) { __asm__ volatile("ldmxcsr %0" : : "m"(m)); }

static uint32_t rc_of(uint32_t two) { return two == 3 ? MCW_RC : two == 2 ? RC_UP : two == 1 ? RC_DOWN : 0; }
static uint32_t rc_bits(uint32_t a) { a &= MCW_RC; return a == MCW_RC ? 3 : a == RC_UP ? 2 : a == RC_DOWN ? 1 : 0; }

static uint32_t x87_word(uint16_t cw)
{
    uint32_t a = 0;
    for (int i = 0; i < 6; i++)
        if (cw & (1u << i)) a |= em_bits[i];
    a |= rc_of((cw >> 10) & 3);
    uint32_t pc = (cw >> 8) & 3;
    a |= pc == 0 ? PC_24 : pc == 2 ? PC_53 : 0;
    if (cw & 0x1000) a |= IC_AFFINE;
    return a;
}

static uint16_t x87_cw(uint32_t a, uint16_t cw)
{
    cw &= ~0x1f3fu;
    for (int i = 0; i < 6; i++)
        if (a & em_bits[i]) cw |= (uint16_t)(1u << i);
    cw |= (uint16_t)(rc_bits(a) << 10);
    cw |= (a & MCW_PC) == PC_24 ? 0 : (a & MCW_PC) == PC_53 ? 0x200 : 0x300;
    if (a & IC_AFFINE) cw |= 0x1000;
    return cw;
}

static uint32_t sse_word(uint32_t m)
{
    uint32_t a = 0;
    for (int i = 0; i < 6; i++)
        if (m & (0x80u << i)) a |= em_bits[i];
    a |= rc_of((m >> 13) & 3);
    uint32_t dn = m & 0x8040;
    a |= dn == 0x8040 ? DN_FLUSH : dn == 0x40 ? DN_FLUSH_OPERANDS : dn == 0x8000 ? DN_FLUSH_RESULTS : 0;
    return a;
}

static uint32_t sse_mxcsr(uint32_t a, uint32_t m)
{
    m &= ~0xffc0u;
    for (int i = 0; i < 6; i++)
        if (a & em_bits[i]) m |= 0x80u << i;
    m |= rc_bits(a) << 13;
    uint32_t dn = a & MCW_DN;
    m |= dn == DN_FLUSH ? 0x8040 : dn == DN_FLUSH_OPERANDS ? 0x40 : dn == DN_FLUSH_RESULTS ? 0x8000 : 0;
    return m;
}

static uint32_t W c32_control87_2(uint64_t v, uint64_t mask, uint64_t x87p, uint64_t ssep)
{
    uint32_t nv = (uint32_t)v, mk = (uint32_t)mask;
    if ((uint32_t)x87p) {
        uint16_t *cw = pe32_fcw();
        uint32_t a = (x87_word(*cw) & ~mk) | (nv & mk);
        *cw = x87_cw(a, *cw);
        *(uint32_t *)u32p(x87p) = x87_word(*cw);
    }
    if ((uint32_t)ssep) {
        uint32_t a = (sse_word(mxcsr_get()) & ~mk) | (nv & mk);
        mxcsr_set(sse_mxcsr(a, mxcsr_get()));
        *(uint32_t *)u32p(ssep) = sse_word(mxcsr_get());
    }
    return 1;
}

static uint32_t control87(uint32_t v, uint32_t mask)
{
    uint32_t x = 0, s = 0;
    uint32_t xc = 0, sc = 0;
    /* (the cells: below 4 GiB is not needed, c32_control87_2 is called from here) */
    uint16_t *cw = pe32_fcw();
    x = (x87_word(*cw) & ~mask) | (v & mask);
    *cw = x87_cw(x, *cw);
    xc = x87_word(*cw);
    s = (sse_word(mxcsr_get()) & ~mask) | (v & mask);
    mxcsr_set(sse_mxcsr(s, mxcsr_get()));
    sc = sse_word(mxcsr_get());
    uint32_t r = xc | sc;
    if ((xc ^ sc) & (MCW_EM | MCW_RC)) r |= EM_AMBIGUOUS;
    return r;
}

static uint32_t W c32_control87(uint64_t v, uint64_t mask) { return control87((uint32_t)v, (uint32_t)mask); }
static uint32_t W c32_controlfp(uint64_t v, uint64_t mask)
{
    return control87((uint32_t)v, (uint32_t)mask & ~(uint32_t)EM_DENORMAL);
}

static uint32_t W c32_controlfp_s(uint64_t cur, uint64_t v, uint64_t mask)
{
    const uint32_t all = MCW_EM | MCW_IC | MCW_RC | MCW_PC | MCW_DN;
    if ((uint32_t)v & (uint32_t)mask & ~all) {
        if ((uint32_t)cur) *(uint32_t *)u32p(cur) = c32_controlfp(0, 0);
        *crt__errno() = 22;
        return 22;                                      /* EINVAL */
    }
    uint32_t r = c32_controlfp(v, mask);
    if ((uint32_t)cur) *(uint32_t *)u32p(cur) = r;
    return 0;
}

static uint32_t W c32_set_sse2_enable(uint64_t on) { return 1; }

/* the status: the x87's (shared with winrun's code, which rarely uses the x87) and SSE's */
static uint32_t status_bits(uint32_t sw)
{
    uint32_t r = 0;
    static const uint32_t sw_bits[6] = { 0x10, 0x80000, 0x8, 0x4, 0x2, 0x1 };   /* _SW_INVALID... _SW_INEXACT */
    for (int i = 0; i < 6; i++)
        if (sw & (1u << i)) r |= sw_bits[i];
    return r;
}

static uint32_t W c32_statusfp(void)
{
    uint16_t sw;
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    return status_bits(sw) | status_bits(mxcsr_get());
}

static uint32_t W c32_statusfp2(uint64_t x87p, uint64_t ssep)
{
    uint16_t sw;
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    if ((uint32_t)x87p) *(uint32_t *)u32p(x87p) = status_bits(sw);
    if ((uint32_t)ssep) *(uint32_t *)u32p(ssep) = status_bits(mxcsr_get());
    return 0;
}

static uint32_t W c32_clearfp(void)
{
    uint32_t r = c32_statusfp();
    __asm__ volatile("fnclex");
    mxcsr_set(mxcsr_get() & ~0x3fu);
    return r;
}

static uint32_t W c32_fpreset(void)
{
    __asm__ volatile("fnclex");
    *pe32_fcw() = 0x27f;
    mxcsr_set(0x1f80);
    return 0;
}

static __thread uint32_t *fpecode_cell;
static uint32_t W c32_fpecode(void)
{
    if (!fpecode_cell) fpecode_cell = h32_alloc(4, 1);
    return p32a(fpecode_cell);
}

/* <fenv.h>: Windows' FE_ values are the _RC_ and _SW_ bits; fenv_t is {control, status} */
#define FE_ALL 0x1f
static uint32_t W c32_fegetround(void) { return x87_word(*pe32_fcw()) & MCW_RC; }
static uint32_t W c32_fesetround(uint64_t r)
{
    if ((uint32_t)r & ~(uint32_t)MCW_RC) return 1;
    control87((uint32_t)r, MCW_RC);
    return 0;
}
static uint32_t W c32_fegetenv(uint64_t env)
{
    uint32_t *e = u32p(env);
    e[0] = c32_controlfp(0, 0) & (MCW_EM | MCW_RC);
    e[1] = c32_statusfp() & FE_ALL;
    return 0;
}
static void raise_bits(uint32_t fe)                     /* the flags, set in SSE's status */
{
    uint32_t m = mxcsr_get();
    static const uint32_t sse[5] = { 0x20, 0x10, 0x8, 0x4, 0x1 };   /* inexact, underflow, overflow, zero divide, invalid */
    for (int i = 0; i < 5; i++)
        if (fe & (1u << i)) m |= sse[i];
    mxcsr_set(m);
}
static uint32_t W c32_fesetenv(uint64_t env)
{
    const uint32_t *e = u32p(env);
    control87(e[0], MCW_EM | MCW_RC);
    c32_clearfp();
    raise_bits(e[1]);
    return 0;
}
static uint32_t W c32_feholdexcept(uint64_t env)
{
    c32_fegetenv(env);
    c32_clearfp();
    control87(MCW_EM, MCW_EM);
    return 0;
}
static uint32_t W c32_feupdateenv(uint64_t env)
{
    uint32_t now = c32_statusfp() & FE_ALL;
    c32_fesetenv(env);
    raise_bits(now);
    return 0;
}
static uint32_t W c32_feclearexcept(uint64_t fe)
{
    uint32_t m = mxcsr_get();
    static const uint32_t sse[5] = { 0x20, 0x10, 0x8, 0x4, 0x1 };
    for (int i = 0; i < 5; i++)
        if ((uint32_t)fe & (1u << i)) m &= ~sse[i];
    mxcsr_set(m);
    if ((uint32_t)fe & FE_ALL) __asm__ volatile("fnclex");
    return 0;
}
static uint32_t W c32_fetestexcept(uint64_t fe) { return c32_statusfp() & (uint32_t)fe & FE_ALL; }
static uint32_t W c32_feraiseexcept(uint64_t fe) { raise_bits((uint32_t)fe & FE_ALL); return 0; }
static uint32_t W c32_fegetexceptflag(uint64_t p, uint64_t fe)
{
    *(uint32_t *)u32p(p) = c32_statusfp() & (uint32_t)fe & FE_ALL;
    return 0;
}
static uint32_t W c32_fesetexceptflag(uint64_t p, uint64_t fe)
{
    c32_feclearexcept(fe);
    raise_bits(*(uint32_t *)u32p(p) & (uint32_t)fe);
    return 0;
}

/* ---- 32-bit helpers: arguments in st(0) and st(1), and _ftol ----
 * Visual C++ before 2012 calls _CIsqrt, _CIpow and their kin with the
 * argument (or x in st(1) and y in st(0)) on the x87 stack; each is a few
 * bytes of 32-bit code here that stores them as a cdecl call's arguments
 * and calls the function as an import.  _ftol (and _ftol2, _ftol2_sse)
 * truncate st(0) to a 64-bit integer in edx:eax. */
static uint8_t *x87code;
static uint32_t x87used;
static pthread_mutex_t natives_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t x87_emit(const uint8_t *code, uint32_t n, int call_at, uint32_t target)
{
    if (!x87code) x87code = h32_alloc(4096, 1);
    if (!x87code || x87used + n > 4096) return 0;
    uint8_t *p = x87code + x87used;
    memcpy(p, code, n);
    if (call_at >= 0) {
        uint32_t rel = target - (p32a(p) + (uint32_t)call_at + 4);
        memcpy(p + call_at, &rel, 4);
    }
    x87used += (n + 15) & ~15u;
    return p32a(p);
}

static uint32_t ci_helper(const char *fn, int two)
{
    uint32_t t = pe32_import_stub("msvcrt.dll", fn);
    if (!t) return 0;
    static const uint8_t one[] = {
        0x83, 0xec, 0x08,                       /* sub esp,8 */
        0xdd, 0x1c, 0x24,                       /* fstp qword [esp] */
        0xe8, 0, 0, 0, 0,                       /* call the function */
        0x83, 0xc4, 0x08,                       /* add esp,8 */
        0xc3,
    };
    static const uint8_t pair[] = {
        0x83, 0xec, 0x10,                       /* sub esp,16 */
        0xdd, 0x5c, 0x24, 0x08,                 /* fstp qword [esp+8]: y, st(0) */
        0xdd, 0x1c, 0x24,                       /* fstp qword [esp]: x, st(1) */
        0xe8, 0, 0, 0, 0,
        0x83, 0xc4, 0x10,                       /* add esp,16 */
        0xc3,
    };
    return two ? x87_emit(pair, sizeof pair, 11, t) : x87_emit(one, sizeof one, 7, t);
}

static uint32_t ftol_helper(void)
{
    static const uint8_t c[] = {
        0x83, 0xec, 0x0c,                       /* sub esp,12 */
        0xd9, 0x7c, 0x24, 0x08,                 /* fnstcw [esp+8] */
        0x0f, 0xb7, 0x44, 0x24, 0x08,           /* movzx eax,word [esp+8] */
        0x80, 0xcc, 0x0c,                       /* or ah,0xc: round toward zero */
        0x66, 0x89, 0x44, 0x24, 0x0a,           /* mov [esp+10],ax */
        0xd9, 0x6c, 0x24, 0x0a,                 /* fldcw [esp+10] */
        0xdf, 0x3c, 0x24,                       /* fistp qword [esp] */
        0xd9, 0x6c, 0x24, 0x08,                 /* fldcw [esp+8] */
        0x8b, 0x04, 0x24,                       /* mov eax,[esp] */
        0x8b, 0x54, 0x24, 0x04,                 /* mov edx,[esp+4] */
        0x83, 0xc4, 0x0c,                       /* add esp,12 */
        0xc3,
    };
    return x87_emit(c, sizeof c, -1, 0);
}

/* ---- the C runtime's variables, below 4 GiB ---- */

static uint32_t *cell_new(uint32_t n) { return h32_alloc(n, 1); }

static char *low_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = h32_alloc(n, 0);
    if (d) memcpy(d, s, n);
    return d;
}

static WCHAR *low_wstr(const WCHAR *s)
{
    size_t n = 2 * (wlen(s) + 1);
    WCHAR *d = h32_alloc(n, 0);
    if (d) memcpy(d, s, n);
    return d;
}

/* ctype's tables: _pctype's 257 entries, pointed to past the first (EOF), and _pwctype's 256 */
static uint32_t ctype_table(const unsigned short *t, int eof)
{
    unsigned short *d = h32_alloc(257 * 2, 0);
    if (!d || !t) return 0;
    memcpy(d, t - eof, (256u + (unsigned)eof) * 2);
    return p32a(d + eof);
}

static uint32_t *pctype_var, *pwctype_var, *mbcurmax_var, *huge_var, *tz_vars, *tzname_var, *errlist_var,
    *pgm_vars, *ver_vars, *codepage_var;

static uint32_t *pctype_cell(void)
{
    if (!pctype_var && (pctype_var = cell_new(4))) *pctype_var = ctype_table(crt___pctype_func(), 1);
    return pctype_var;
}

static uint32_t *pwctype_cell(void)
{
    if (!pwctype_var && (pwctype_var = cell_new(4))) *pwctype_var = ctype_table(crt___pwctype_func(), 0);
    return pwctype_var;
}

/* _timezone, _daylight, _dstbias, then _tzname's two strings */
static uint32_t *tz_cells(void)
{
    if (tz_vars) return tz_vars;
    uint32_t *c = cell_new(16);
    uint32_t *n = cell_new(8);
    if (!c || !n) return NULL;
    crt__tzset();
    int32_t tz = 0, bias = 0;
    int dl = 0;
    crt__get_timezone(&tz);
    crt__get_daylight(&dl);
    crt__get_dstbias(&bias);
    c[0] = (uint32_t)tz, c[1] = (uint32_t)dl, c[2] = (uint32_t)bias;
    char **names = crt___tzname();
    n[0] = p32a(low_str(names && names[0] ? names[0] : ""));
    n[1] = p32a(low_str(names && names[1] ? names[1] : ""));
    tzname_var = n;
    return tz_vars = c;
}

static uint32_t *errlist_cells(void)   /* _sys_nerr, then _sys_errlist's array */
{
    if (errlist_var) return errlist_var;
    int n = *crt___sys_nerr();
    const char **l = crt___sys_errlist();
    uint32_t *c = cell_new(4u * (uint32_t)(n + 2));
    if (!c) return NULL;
    c[0] = (uint32_t)n;
    for (int i = 0; i < n; i++) c[1 + i] = p32a(low_str(l[i] ? l[i] : ""));
    return errlist_var = c;
}

static uint32_t *pgm_cells(void)       /* _pgmptr, _wpgmptr */
{
    if (pgm_vars) return pgm_vars;
    uint32_t *c = cell_new(8);
    if (!c) return NULL;
    char **a = crt___p__pgmptr();
    WCHAR **w = crt___p__wpgmptr();
    c[0] = p32a(low_str(a && *a ? *a : ""));
    if (w && *w) c[1] = p32a(low_wstr(*w));
    return pgm_vars = c;
}

WINAPI DWORD k32_GetVersion(void);
static uint32_t *ver_cells(void)       /* _osver, _winver, _winmajor, _winminor */
{
    if (ver_vars) return ver_vars;
    uint32_t *c = cell_new(16);
    if (!c) return NULL;
    DWORD v = k32_GetVersion();
    c[0] = (v >> 16) & 0x7fff;
    c[2] = v & 0xff;
    c[3] = (v >> 8) & 0xff;
    c[1] = (c[2] << 8) | c[3];
    return ver_vars = c;
}

WINAPI int *crt___p___mb_cur_max(void);
WINAPI unsigned crt____lc_codepage_func(void);
static uint32_t W c32_p_mb_cur_max(void)
{
    if (!mbcurmax_var && (mbcurmax_var = cell_new(4))) *mbcurmax_var = (uint32_t)*crt___p___mb_cur_max();
    return p32a(mbcurmax_var);
}
static uint32_t W c32_p_pctype(void) { pthread_mutex_lock(&natives_lock); uint32_t r = p32a(pctype_cell()); pthread_mutex_unlock(&natives_lock); return r; }
static uint32_t W c32_p_pwctype(void) { pthread_mutex_lock(&natives_lock); uint32_t r = p32a(pwctype_cell()); pthread_mutex_unlock(&natives_lock); return r; }
static uint32_t W c32_pctype_func(void) { uint32_t *c = u32p(c32_p_pctype()); return c ? *c : 0; }
static uint32_t W c32_pwctype_func(void) { uint32_t *c = u32p(c32_p_pwctype()); return c ? *c : 0; }
static uint32_t tz_at(int i)
{
    pthread_mutex_lock(&natives_lock);
    uint32_t *c = tz_cells();
    pthread_mutex_unlock(&natives_lock);
    return c ? i < 3 ? p32a(c + i) : p32a(tzname_var) : 0;
}
static uint32_t W c32_p_timezone(void) { return tz_at(0); }
static uint32_t W c32_p_daylight(void) { return tz_at(1); }
static uint32_t W c32_p_dstbias(void) { return tz_at(2); }
static uint32_t W c32_p_tzname(void) { return tz_at(3); }
static uint32_t W c32_sys_errlist(void)
{
    pthread_mutex_lock(&natives_lock);
    uint32_t *c = errlist_cells();
    pthread_mutex_unlock(&natives_lock);
    return c ? p32a(c + 1) : 0;
}
static uint32_t W c32_sys_nerr(void)
{
    pthread_mutex_lock(&natives_lock);
    uint32_t *c = errlist_cells();
    pthread_mutex_unlock(&natives_lock);
    return p32a(c);
}
static uint32_t W c32_p_pgmptr(void)
{
    pthread_mutex_lock(&natives_lock);
    uint32_t *c = pgm_cells();
    pthread_mutex_unlock(&natives_lock);
    return p32a(c);
}
static uint32_t W c32_p_wpgmptr(void) { uint32_t c = c32_p_pgmptr(); return c ? c + 4 : 0; }
static uint32_t W c32_get_pgmptr(uint64_t out)
{
    if (!(uint32_t)out) return 22;
    *(uint32_t *)u32p(out) = *(uint32_t *)u32p(c32_p_pgmptr());
    return 0;
}
static uint32_t W c32_get_wpgmptr(uint64_t out)
{
    if (!(uint32_t)out) return 22;
    *(uint32_t *)u32p(out) = *(uint32_t *)u32p(c32_p_wpgmptr());
    return 0;
}
static uint32_t W c32_p_initenv(void) { return p32a(pe32_arg_cell(3)); }
static uint32_t W c32_p_winitenv(void) { return p32a(pe32_arg_cell(4)); }

/* The variables and helpers by name: their addresses (make 0: only whether there is one) */
uint32_t crt32_native(const char *name, int make)
{
    static const char *const names[] = {
        "_iob", "__argc", "__argv", "__wargv", "_environ", "_wenviron", "__initenv", "__winitenv",
        "__mb_cur_max", "_pctype", "_pwctype", "_HUGE", "_timezone", "_daylight", "_dstbias", "_tzname",
        "_sys_nerr", "_sys_errlist", "_pgmptr", "_wpgmptr", "_osver", "_winver", "_winmajor", "_winminor",
        "__lc_codepage",
        "_ftol", "_ftol2", "_ftol2_sse",
        "_CIsin", "_CIcos", "_CItan", "_CIasin", "_CIacos", "_CIatan", "_CIsinh", "_CIcosh", "_CItanh",
        "_CIexp", "_CIlog", "_CIlog10", "_CIsqrt", "_CIpow", "_CIatan2", "_CIfmod",
    };
    int k = -1;
    for (int i = 0; i < (int)(sizeof names / sizeof *names) && k < 0; i++)
        if (!strcmp(names[i], name)) k = i;
    if (k < 0) return 0;
    if (!make) return 1;
    if (!strncmp(name, "_CI", 3)) {
        pthread_mutex_lock(&natives_lock);
        int two = !strcmp(name, "_CIpow") || !strcmp(name, "_CIatan2") || !strcmp(name, "_CIfmod");
        uint32_t r = ci_helper(name + 3, two);
        pthread_mutex_unlock(&natives_lock);
        return r;
    }
    if (!strncmp(name, "_ftol", 5)) {
        static uint32_t ftol;
        pthread_mutex_lock(&natives_lock);
        if (!ftol) ftol = ftol_helper();
        pthread_mutex_unlock(&natives_lock);
        return ftol;
    }
    if (!strcmp(name, "_iob")) return c32_iob_func();
    static const char *const args[] = { "__argc", "__argv", "__wargv", "_environ", "_wenviron" };
    for (int i = 0; i < 5; i++)
        if (!strcmp(name, args[i])) return p32a(pe32_arg_cell(i));
    if (!strcmp(name, "__initenv")) return c32_p_initenv();
    if (!strcmp(name, "__winitenv")) return c32_p_winitenv();
    if (!strcmp(name, "__mb_cur_max")) return c32_p_mb_cur_max();
    if (!strcmp(name, "_pctype")) return c32_p_pctype();
    if (!strcmp(name, "_pwctype")) return c32_p_pwctype();
    if (!strcmp(name, "_timezone")) return c32_p_timezone();
    if (!strcmp(name, "_daylight")) return c32_p_daylight();
    if (!strcmp(name, "_dstbias")) return c32_p_dstbias();
    if (!strcmp(name, "_tzname")) return c32_p_tzname();
    if (!strcmp(name, "_sys_nerr")) return c32_sys_nerr();
    if (!strcmp(name, "_sys_errlist")) return c32_sys_errlist();
    if (!strcmp(name, "_pgmptr")) return c32_p_pgmptr();
    if (!strcmp(name, "_wpgmptr")) return c32_p_wpgmptr();
    pthread_mutex_lock(&natives_lock);
    uint32_t r = 0;
    if (!strcmp(name, "_HUGE")) {
        if (!huge_var && (huge_var = cell_new(8))) {
            double inf = __builtin_inf();
            memcpy(huge_var, &inf, 8);
        }
        r = p32a(huge_var);
    } else if (!strcmp(name, "__lc_codepage")) {
        if (!codepage_var && (codepage_var = cell_new(4))) *codepage_var = crt____lc_codepage_func();
        r = p32a(codepage_var);
    } else {
        uint32_t *c = ver_cells();
        if (c) r = p32a(c + (!strcmp(name, "_osver") ? 0 : !strcmp(name, "_winver") ? 1 :
                             !strcmp(name, "_winmajor") ? 2 : 3));
    }
    pthread_mutex_unlock(&natives_lock);
    return r;
}

/* ---- what the functions keep: localeconv, the environment ---- */

struct w_lconv {                        /* winrun's (crt_rt.c) */
    char *s[10];
    char c[8];
    WCHAR *w[8];
};
WINAPI struct w_lconv *crt_localeconv(void);

/* struct lconv in 32 bits: ten char pointers, eight chars, eight WCHAR pointers (80 bytes), then the strings */
static uint32_t W c32_localeconv(void)
{
    const struct w_lconv *l = crt_localeconv();
    uint8_t buf[2048];
    uint32_t off[18], at = 80;
    memset(buf, 0, 80);
    for (int i = 0; i < 10; i++) {
        size_t n = strlen(l->s[i] ? l->s[i] : "") + 1;
        if (at + n > sizeof buf) n = 1, buf[at] = 0;
        else memcpy(buf + at, l->s[i] ? l->s[i] : "", n);
        off[i] = at;
        at += (uint32_t)n;
    }
    memcpy(buf + 40, l->c, 8);
    at = (at + 1) & ~1u;
    for (int i = 0; i < 8; i++) {
        size_t n = 2 * (wlen(l->w[i] ? l->w[i] : (const WCHAR *)u"") + 1);
        if (at + n > sizeof buf) {
            n = 2;
            buf[at] = buf[at + 1] = 0;
        } else memcpy(buf + at, l->w[i] ? l->w[i] : (const WCHAR *)u"", n);
        off[10 + i] = at;
        at += (uint32_t)n;
    }
    uint32_t lc = crt32_low_copy((const void *)c32_localeconv, buf, at);
    if (!lc) return 0;
    uint32_t *p = u32p(lc);
    for (int i = 0; i < 10; i++) p[i] = lc + off[i];
    for (int i = 0; i < 8; i++) p[12 + i] = lc + off[10 + i];
    return lc;
}

/* _putenv: winrun's environment changes, and the program's copy (getenv's, environ) is made again */
WINAPI char ***crt___p__environ(void);
WINAPI WCHAR ***crt___p__wenviron(void);

static void env_again(void)
{
    char **e = *crt___p__environ();
    WCHAR **w = *crt___p__wenviron();
    int n = 0, nw = 0;
    while (e && e[n]) n++;
    while (w && w[nw]) nw++;
    uint32_t *a = h32_alloc(4u * (uint32_t)(n + 1), 1), *b = h32_alloc(4u * (uint32_t)(nw + 1), 1);
    if (!a || !b) return;
    for (int i = 0; i < n; i++) a[i] = p32a(low_str(e[i]));
    for (int i = 0; i < nw; i++) b[i] = p32a(low_wstr(w[i]));
    *pe32_arg_cell(3) = p32a(a);                        /* the old arrays stay: a pointer may be held */
    *pe32_arg_cell(4) = p32a(b);
}

static uint32_t W c32_putenv(uint64_t s)
{
    int r = crt__putenv(u32p(s));
    if (!r) env_again();
    return (uint32_t)r;
}
static uint32_t W c32_wputenv(uint64_t s)
{
    int r = crt__wputenv(u32p(s));
    if (!r) env_again();
    return (uint32_t)r;
}
static uint32_t W c32_putenv_s(uint64_t n, uint64_t v)
{
    int r = crt__putenv_s(u32p(n), u32p(v));
    if (!r) env_again();
    return (uint32_t)r;
}
static uint32_t W c32_wputenv_s(uint64_t n, uint64_t v)
{
    int r = crt__wputenv_s(u32p(n), u32p(v));
    if (!r) env_again();
    return (uint32_t)r;
}

/* _dupenv_s: the copy is the program's to free */
static uint32_t dup_out(uint64_t out, uint64_t len, void *p, size_t n, int e)
{
    void *c = NULL;
    if (p) {
        c = h32_alloc(n, 0);
        if (c) memcpy(c, p, n);
        else e = 12;                                    /* ENOMEM */
        crt_free(p);
    }
    if ((uint32_t)out) *(uint32_t *)u32p(out) = p32a(c);
    if ((uint32_t)len) *(uint32_t *)u32p(len) = c ? (uint32_t)n : 0;
    return (uint32_t)e;
}
static uint32_t W c32_dupenv_s(uint64_t out, uint64_t len, uint64_t name)
{
    char *p = NULL;
    size_t n = 0;
    int e = crt__dupenv_s(&p, &n, u32p(name));
    return dup_out(out, len, p, p ? strlen(p) + 1 : 0, e);
}
static uint32_t W c32_wdupenv_s(uint64_t out, uint64_t len, uint64_t name)
{
    WCHAR *p = NULL;
    size_t n = 0;
    int e = crt__wdupenv_s(&p, &n, u32p(name));
    uint32_t r = dup_out(out, 0, p, p ? 2 * (wlen(p) + 1) : 0, e);
    if ((uint32_t)len) *(uint32_t *)u32p(len) = (uint32_t)n;
    return r;
}

/* ---- the heap: the 32-bit one (heap32.c), as malloc's ---- */

static uint32_t enomem(void)
{
    *crt__errno() = 12;
    return 0;
}

static uint32_t W c32_malloc(uint64_t n)
{
    void *p = h32_alloc((uint32_t)n ? (uint32_t)n : 1, 0);
    return p ? p32a(p) : enomem();
}
static uint32_t W c32_calloc(uint64_t n, uint64_t m)
{
    uint64_t t = (uint64_t)(uint32_t)n * (uint32_t)m;
    if (t > 0xffffffffu) return enomem();
    void *p = h32_alloc(t ? (size_t)t : 1, 1);
    return p ? p32a(p) : enomem();
}
static uint32_t W c32_realloc(uint64_t p, uint64_t n)
{
    if (!(uint32_t)n && (uint32_t)p) {
        h32_free(u32p(p));
        return 0;
    }
    void *q = h32_realloc(u32p(p), (uint32_t)n);
    return q ? p32a(q) : enomem();
}
static uint32_t W c32_free(uint64_t p)
{
    if ((uint32_t)p) h32_free(u32p(p));
    return 0;
}
static uint32_t W c32_msize(uint64_t p) { return (uint32_t)p ? (uint32_t)h32_size(u32p(p)) : (uint32_t)-1; }
static uint32_t W c32_recalloc(uint64_t p, uint64_t n, uint64_t size)
{
    uint64_t t = (uint64_t)(uint32_t)n * (uint32_t)size;
    if (t > 0xffffffffu) return enomem();
    size_t old = (uint32_t)p ? h32_size(u32p(p)) : 0;
    void *q = h32_realloc(u32p(p), t ? (size_t)t : 1);
    if (!q) return enomem();
    if (t > old) memset((uint8_t *)q + old, 0, (size_t)t - old);
    return p32a(q);
}
static uint32_t W c32_expand(uint64_t p, uint64_t n)    /* in place, or not at all */
{
    if (!(uint32_t)p) return 0;
    return (uint32_t)n <= h32_size(u32p(p)) ? (uint32_t)p : enomem();
}

/* _aligned_malloc: the block from malloc is kept just below the aligned address */
static uint32_t aligned(uint32_t size, uint32_t align, uint32_t offset)
{
    if (!align || (align & (align - 1)) || (offset && offset >= size)) {
        *crt__errno() = 22;
        return 0;
    }
    if (align < 4) align = 4;
    uint64_t want = (uint64_t)size + align + offset + 4;
    if (want > 0x7fff0000u) return enomem();
    uint8_t *raw = h32_alloc((size_t)want, 0);
    if (!raw) return enomem();
    uint32_t p = ((p32a(raw) + 4 + offset + align - 1) & ~(align - 1)) - offset;
    *(uint32_t *)u32p(p - 4) = p32a(raw);
    return p;
}
static uint32_t aligned_raw(uint32_t p) { return *(uint32_t *)u32p((p & ~3u) - 4); }
static uint32_t aligned_size(uint32_t p) { return (uint32_t)h32_size(u32p(aligned_raw(p))) - (p - aligned_raw(p)); }

static uint32_t W c32_aligned_malloc(uint64_t size, uint64_t align) { return aligned((uint32_t)size, (uint32_t)align, 0); }
static uint32_t W c32_aligned_offset_malloc(uint64_t size, uint64_t align, uint64_t offset)
{
    return aligned((uint32_t)size, (uint32_t)align, (uint32_t)offset);
}
static uint32_t W c32_aligned_free(uint64_t p)
{
    if ((uint32_t)p) h32_free(u32p(aligned_raw((uint32_t)p)));
    return 0;
}
static uint32_t W c32_aligned_msize(uint64_t p, uint64_t align, uint64_t offset)
{
    return (uint32_t)p ? aligned_size((uint32_t)p) : (uint32_t)-1;
}
static uint32_t re_aligned(uint32_t p, uint32_t size, uint32_t align, uint32_t offset, int zero)
{
    if (!p) {
        uint32_t q = aligned(size, align, offset);
        if (q && zero) memset(u32p(q), 0, size);
        return q;
    }
    if (!size) {
        c32_aligned_free(p);
        return 0;
    }
    uint32_t old = aligned_size(p), q = aligned(size, align, offset);
    if (!q) return 0;
    memcpy(u32p(q), u32p(p), old < size ? old : size);
    if (zero && size > old) memset((uint8_t *)u32p(q) + old, 0, size - old);
    c32_aligned_free(p);
    return q;
}
static uint32_t W c32_aligned_realloc(uint64_t p, uint64_t size, uint64_t align)
{
    return re_aligned((uint32_t)p, (uint32_t)size, (uint32_t)align, 0, 0);
}
static uint32_t W c32_aligned_recalloc(uint64_t p, uint64_t n, uint64_t size, uint64_t align)
{
    uint64_t t = (uint64_t)(uint32_t)n * (uint32_t)size;
    return t > 0xffffffffu ? enomem() : re_aligned((uint32_t)p, (uint32_t)t, (uint32_t)align, 0, 1);
}
static uint32_t W c32_aligned_offset_realloc(uint64_t p, uint64_t size, uint64_t align, uint64_t offset)
{
    return re_aligned((uint32_t)p, (uint32_t)size, (uint32_t)align, (uint32_t)offset, 0);
}
static uint32_t W c32_heapchk(void) { return (uint32_t)-2; }      /* _HEAPOK */

/* ---- functions that call the program's ---- */

static int cmp32(uint32_t fn, uint32_t ctx, int with_ctx, uint32_t a, uint32_t b)
{
    uint32_t args[3] = { ctx, a, b };
    return (int)pe32_call32(fn, with_ctx ? args : args + 1, with_ctx ? 3 : 2);
}

static uint32_t search(uint32_t key, uint32_t base, uint32_t n, uint32_t size, uint32_t fn, uint32_t ctx, int with_ctx)
{
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2, at = base + mid * size;
        int c = cmp32(fn, ctx, with_ctx, key, at);
        if (!c) return at;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return 0;
}
static uint32_t W c32_bsearch(uint64_t key, uint64_t base, uint64_t n, uint64_t size, uint64_t fn)
{
    return search((uint32_t)key, (uint32_t)base, (uint32_t)n, (uint32_t)size, (uint32_t)fn, 0, 0);
}
static uint32_t W c32_bsearch_s(uint64_t key, uint64_t base, uint64_t n, uint64_t size, uint64_t fn, uint64_t ctx)
{
    return search((uint32_t)key, (uint32_t)base, (uint32_t)n, (uint32_t)size, (uint32_t)fn, (uint32_t)ctx, 1);
}
static uint32_t W c32_lfind(uint64_t key, uint64_t base, uint64_t num, uint64_t size, uint64_t fn)
{
    uint32_t n = (uint32_t)num ? *(uint32_t *)u32p(num) : 0;
    for (uint32_t i = 0; i < n; i++)
        if (!cmp32((uint32_t)fn, 0, 0, (uint32_t)key, (uint32_t)base + i * (uint32_t)size))
            return (uint32_t)base + i * (uint32_t)size;
    return 0;
}
static uint32_t W c32_lsearch(uint64_t key, uint64_t base, uint64_t num, uint64_t size, uint64_t fn)
{
    uint32_t r = c32_lfind(key, base, num, size, fn);
    if (r || !(uint32_t)num) return r;
    uint32_t *n = u32p(num), at = (uint32_t)base + *n * (uint32_t)size;
    memcpy(u32p(at), u32p(key), (uint32_t)size);
    (*n)++;
    return at;
}

/* qsort_s: a merge sort (the comparator takes the context first) */
static void msort(uint8_t *a, uint8_t *tmp, uint32_t n, uint32_t size, uint32_t fn, uint32_t ctx)
{
    if (n < 2) return;
    uint32_t h = n / 2;
    msort(a, tmp, h, size, fn, ctx);
    msort(a + h * size, tmp, n - h, size, fn, ctx);
    uint32_t i = 0, j = h, k = 0;
    while (i < h && j < n) {
        if (cmp32(fn, ctx, 1, p32a(a + j * size), p32a(a + i * size)) < 0) memcpy(tmp + k++ * size, a + j++ * size, size);
        else memcpy(tmp + k++ * size, a + i++ * size, size);
    }
    while (i < h) memcpy(tmp + k++ * size, a + i++ * size, size);
    while (j < n) memcpy(tmp + k++ * size, a + j++ * size, size);
    memcpy(a, tmp, (size_t)n * size);
}
static uint32_t W c32_qsort_s(uint64_t base, uint64_t n, uint64_t size, uint64_t fn, uint64_t ctx)
{
    uint8_t *tmp = malloc((size_t)(uint32_t)n * (uint32_t)size + 1);
    if (!tmp) return 0;
    msort(u32p(base), tmp, (uint32_t)n, (uint32_t)size, (uint32_t)fn, (uint32_t)ctx);
    free(tmp);
    return 0;
}

/* signal and raise: the program's handlers are 32-bit functions, called by
 * raise (and abort); a signal winrun itself gets keeps winrun's handling */
#define NSIG32 23
static uint32_t handlers32[NSIG32];
static pthread_mutex_t signal_lock = PTHREAD_MUTEX_INITIALIZER;

static int sig_ok(int s) { return s == 2 || s == 4 || s == 6 || s == 8 || s == 11 || s == 15 || s == 21 || s == 22; }

static uint32_t W c32_signal(uint64_t sig, uint64_t fn)
{
    int s = (int)sig;
    if (s == 6) s = 22;                                 /* SIGABRT_COMPAT */
    if (!sig_ok(s) || (uint32_t)fn == 4) {              /* SIG_ACK */
        *crt__errno() = 22;
        return (uint32_t)-1;                            /* SIG_ERR */
    }
    pthread_mutex_lock(&signal_lock);
    uint32_t old = handlers32[s];
    handlers32[s] = (uint32_t)fn;
    pthread_mutex_unlock(&signal_lock);
    return old;
}

static uint32_t W c32_raise(uint64_t sig)
{
    int s = (int)sig;
    if (s == 6) s = 22;
    if (!sig_ok(s)) {
        *crt__errno() = 22;
        return (uint32_t)-1;
    }
    pthread_mutex_lock(&signal_lock);
    uint32_t h = handlers32[s];
    if (h > 1 && s != 8) handlers32[s] = 0;             /* reset before the call (SIGFPE's stays) */
    pthread_mutex_unlock(&signal_lock);
    if (h == 1) return 0;                               /* SIG_IGN */
    if (!h) return (uint32_t)crt_raise(s);             /* SIG_DFL: winrun's (the process ends) */
    uint32_t args[2] = { (uint32_t)s, 0x8c };           /* SIGFPE's second: _FPE_EXPLICITGEN */
    pe32_call32(h, args, s == 8 ? 2 : 1);
    return 0;
}

WINAPI _Noreturn void crt_abort(void);
static uint32_t W c32_abort(void)
{
    pthread_mutex_lock(&signal_lock);
    uint32_t h = handlers32[22];
    pthread_mutex_unlock(&signal_lock);
    if (h > 1) c32_raise(22);
    crt_abort();
}

/* __dllonexit: a DLL's own atexit table ({begin, end} pointers the DLL keeps), one entry longer */
static uint32_t W c32_dllonexit(uint64_t fn, uint64_t pbegin, uint64_t pend)
{
    uint32_t *b = u32p(pbegin), *e = u32p(pend);
    if (!b || !e || !*b || !*e || *e < *b) return 0;
    uint32_t n = (*e - *b) / 4 + 1;
    uint32_t *t = h32_realloc(u32p(*b), 4u * n);
    if (!t) return 0;
    t[n - 1] = (uint32_t)fn;
    *b = p32a(t);
    *e = p32a(t + n);
    return (uint32_t)fn;
}

/* handlers the program sets and nothing in winrun calls: kept, and given back */
static uint32_t invalid_handler, purecall_handler, terminate_handler, unexpected_handler, new_handler;
static __thread uint32_t thread_invalid_handler;
static uint32_t swap_handler(uint32_t *h, uint64_t fn) { return __atomic_exchange_n(h, (uint32_t)fn, __ATOMIC_SEQ_CST); }
static uint32_t W c32_set_invalid_parameter_handler(uint64_t fn) { return swap_handler(&invalid_handler, fn); }
static uint32_t W c32_get_invalid_parameter_handler(void) { return invalid_handler; }
static uint32_t W c32_set_thread_invalid_parameter_handler(uint64_t fn)
{
    uint32_t old = thread_invalid_handler;
    thread_invalid_handler = (uint32_t)fn;
    return old;
}
static uint32_t W c32_get_thread_invalid_parameter_handler(void) { return thread_invalid_handler; }
static uint32_t W c32_set_purecall_handler(uint64_t fn) { return swap_handler(&purecall_handler, fn); }
static uint32_t W c32_get_purecall_handler(void) { return purecall_handler; }
static uint32_t W c32_set_terminate(uint64_t fn) { return swap_handler(&terminate_handler, fn); }
static uint32_t W c32_get_terminate(void) { return terminate_handler; }
static uint32_t W c32_set_unexpected(uint64_t fn) { return swap_handler(&unexpected_handler, fn); }
static uint32_t W c32_get_unexpected(void) { return unexpected_handler; }
static uint32_t W c32_set_new_handler(uint64_t fn) { return swap_handler(&new_handler, fn); }
static uint32_t W c32_query_new_handler(void) { return new_handler; }
static uint32_t W c32_callnewh(uint64_t n)
{
    uint32_t h = new_handler, a = (uint32_t)n;
    return h ? (pe32_call32(h, &a, 1) ? 1 : 0) : 0;
}
static uint32_t W c32_nothing(void) { return 0; }

/* wcstok: msvcrt's keeps its place itself, the UCRT's in the third argument */
static uint32_t wtok(uint32_t s, uint32_t delim, uint32_t *ctx)
{
    WCHAR *p = s ? u32p(s) : u32p(*ctx);
    const WCHAR *d = u32p(delim);
    if (!p) return 0;
    for (; *p; p++) {                                   /* past the delimiters */
        const WCHAR *q = d;
        while (*q && *q != *p) q++;
        if (!*q) break;
    }
    if (!*p) {
        *ctx = 0;
        return 0;
    }
    WCHAR *tok = p;
    for (; *p; p++) {
        const WCHAR *q = d;
        while (*q && *q != *p) q++;
        if (*q) {
            *p = 0;
            *ctx = p32a(p + 1);
            return p32a(tok);
        }
    }
    *ctx = p32a(p);
    return p32a(tok);
}
static __thread uint32_t wtok_place;
static uint32_t W c32_wcstok_ms(uint64_t s, uint64_t delim) { return wtok((uint32_t)s, (uint32_t)delim, &wtok_place); }
static uint32_t W c32_wcstok(uint64_t s, uint64_t delim, uint64_t ctx)
{
    uint32_t *c = (uint32_t)ctx ? u32p(ctx) : &wtok_place;
    return wtok((uint32_t)s, (uint32_t)delim, c);
}

/* _cabs: a struct _complex (two doubles) by value */
WINAPI double crt__hypot(double x, double y);
static W double c32_cabs(double x, double y) { return crt__hypot(x, y); }

/* ---- the functions ----
 * Each: its name, its signature (pe32.c's letters), this file's function or
 * NULL for winrun's 64-bit one of the same name or of `as` (the 32-bit
 * time_t forms msvcrt's plain names are). */
static const struct c32 {
    const char *name, *sig;
    void *fn;
    const char *as;
} c32[] = {
    /* errno and the floating-point control word */
    { "_errno", "", (void *)c32_errno, NULL },
    { "__doserrno", "", (void *)c32_doserrno, NULL },
    { "_get_errno", "p", NULL, NULL },
    { "_set_errno", "i", NULL, NULL },
    { "_get_doserrno", "p", NULL, NULL },
    { "_set_doserrno", "u", NULL, NULL },
    { "_controlfp", "uu", (void *)c32_controlfp, NULL },
    { "_control87", "uu", (void *)c32_control87, NULL },
    { "__control87_2", "uupp", (void *)c32_control87_2, NULL },
    { "_controlfp_s", "puu", (void *)c32_controlfp_s, NULL },
    { "_statusfp", "", (void *)c32_statusfp, NULL },
    { "_statusfp2", "pp", (void *)c32_statusfp2, NULL },
    { "_clearfp", "", (void *)c32_clearfp, NULL },
    { "_fpreset", "", (void *)c32_fpreset, NULL },
    { "__fpecode", "", (void *)c32_fpecode, NULL },
    { "_set_SSE2_enable", "i", (void *)c32_set_sse2_enable, NULL },
    { "_set_FMA3_enable", "i", NULL, NULL },
    { "_get_FMA3_enable", "", NULL, NULL },
    { "fegetround", "", (void *)c32_fegetround, NULL },
    { "fesetround", "i", (void *)c32_fesetround, NULL },
    { "fegetenv", "p", (void *)c32_fegetenv, NULL },
    { "fesetenv", "p", (void *)c32_fesetenv, NULL },
    { "feholdexcept", "p", (void *)c32_feholdexcept, NULL },
    { "feupdateenv", "p", (void *)c32_feupdateenv, NULL },
    { "feclearexcept", "i", (void *)c32_feclearexcept, NULL },
    { "fetestexcept", "i", (void *)c32_fetestexcept, NULL },
    { "feraiseexcept", "i", (void *)c32_feraiseexcept, NULL },
    { "fegetexceptflag", "pi", (void *)c32_fegetexceptflag, NULL },
    { "fesetexceptflag", "pi", (void *)c32_fesetexceptflag, NULL },

    /* mathematics: doubles in, st(0) out */
    { "sin", ">dd", NULL, NULL }, { "cos", ">dd", NULL, NULL }, { "tan", ">dd", NULL, NULL },
    { "asin", ">dd", NULL, NULL }, { "acos", ">dd", NULL, NULL }, { "atan", ">dd", NULL, NULL },
    { "atan2", ">ddd", NULL, NULL }, { "sinh", ">dd", NULL, NULL }, { "cosh", ">dd", NULL, NULL },
    { "tanh", ">dd", NULL, NULL }, { "asinh", ">dd", NULL, NULL }, { "acosh", ">dd", NULL, NULL },
    { "atanh", ">dd", NULL, NULL }, { "exp", ">dd", NULL, NULL }, { "exp2", ">dd", NULL, NULL },
    { "expm1", ">dd", NULL, NULL }, { "log", ">dd", NULL, NULL }, { "log10", ">dd", NULL, NULL },
    { "log2", ">dd", NULL, NULL }, { "log1p", ">dd", NULL, NULL }, { "logb", ">dd", NULL, NULL },
    { "_logb", ">dd", NULL, NULL }, { "pow", ">ddd", NULL, NULL }, { "sqrt", ">dd", NULL, NULL },
    { "cbrt", ">dd", NULL, NULL }, { "hypot", ">ddd", NULL, NULL }, { "_hypot", ">ddd", NULL, NULL },
    { "floor", ">dd", NULL, NULL }, { "ceil", ">dd", NULL, NULL }, { "fabs", ">dd", NULL, NULL },
    { "fmod", ">ddd", NULL, NULL }, { "remainder", ">ddd", NULL, NULL }, { "round", ">dd", NULL, NULL },
    { "trunc", ">dd", NULL, NULL }, { "rint", ">dd", NULL, NULL }, { "nearbyint", ">dd", NULL, NULL },
    { "fmax", ">ddd", NULL, NULL }, { "fmin", ">ddd", NULL, NULL }, { "fdim", ">ddd", NULL, NULL },
    { "copysign", ">ddd", NULL, NULL }, { "_copysign", ">ddd", NULL, NULL }, { "nextafter", ">ddd", NULL, NULL },
    { "_nextafter", ">ddd", NULL, NULL }, { "erf", ">dd", NULL, NULL }, { "erfc", ">dd", NULL, NULL },
    { "tgamma", ">dd", NULL, NULL }, { "lgamma", ">dd", NULL, NULL }, { "_chgsign", ">dd", NULL, NULL },
    { "fma", ">dddd", NULL, NULL }, { "modf", ">ddp", NULL, NULL }, { "frexp", ">ddp", NULL, NULL },
    { "ldexp", ">ddi", NULL, NULL }, { "scalbn", ">ddi", NULL, NULL }, { "scalbln", ">ddi", NULL, NULL },
    { "_scalb", ">ddi", NULL, NULL }, { "remquo", ">dddp", NULL, NULL }, { "nan", ">dp", NULL, NULL },
    { "_j0", ">dd", NULL, NULL }, { "_j1", ">dd", NULL, NULL }, { "_jn", ">did", NULL, NULL },
    { "_y0", ">dd", NULL, NULL }, { "_y1", ">dd", NULL, NULL }, { "_yn", ">did", NULL, NULL },
    { "_cabs", ">ddd", (void *)c32_cabs, NULL },
    { "nexttoward", ">ddd", NULL, NULL },
    /* long double is double */
    { "sinl", ">dd", NULL, NULL }, { "cosl", ">dd", NULL, NULL }, { "tanl", ">dd", NULL, NULL },
    { "sqrtl", ">dd", NULL, NULL }, { "powl", ">ddd", NULL, NULL }, { "fabsl", ">dd", NULL, NULL },
    { "floorl", ">dd", NULL, NULL }, { "ceill", ">dd", NULL, NULL }, { "expl", ">dd", NULL, NULL },
    { "logl", ">dd", NULL, NULL }, { "log10l", ">dd", NULL, NULL }, { "atan2l", ">ddd", NULL, NULL },
    { "atanl", ">dd", NULL, NULL }, { "asinl", ">dd", NULL, NULL }, { "acosl", ">dd", NULL, NULL },
    { "fmodl", ">ddd", NULL, NULL }, { "modfl", ">ddp", NULL, NULL }, { "frexpl", ">ddp", NULL, NULL },
    { "ldexpl", ">ddi", NULL, NULL }, { "_hypotl", ">ddd", NULL, NULL }, { "_chgsignl", ">dd", NULL, NULL },
    { "roundl", ">dd", NULL, NULL }, { "truncl", ">dd", NULL, NULL },
    /* float: one slot in, st(0) out */
    { "sinf", ">ff", NULL, NULL }, { "cosf", ">ff", NULL, NULL }, { "tanf", ">ff", NULL, NULL },
    { "asinf", ">ff", NULL, NULL }, { "acosf", ">ff", NULL, NULL }, { "atanf", ">ff", NULL, NULL },
    { "atan2f", ">fff", NULL, NULL }, { "sinhf", ">ff", NULL, NULL }, { "coshf", ">ff", NULL, NULL },
    { "tanhf", ">ff", NULL, NULL }, { "asinhf", ">ff", NULL, NULL }, { "acoshf", ">ff", NULL, NULL },
    { "atanhf", ">ff", NULL, NULL }, { "expf", ">ff", NULL, NULL }, { "exp2f", ">ff", NULL, NULL },
    { "expm1f", ">ff", NULL, NULL }, { "logf", ">ff", NULL, NULL }, { "log10f", ">ff", NULL, NULL },
    { "log2f", ">ff", NULL, NULL }, { "log1pf", ">ff", NULL, NULL }, { "logbf", ">ff", NULL, NULL },
    { "_logbf", ">ff", NULL, NULL }, { "powf", ">fff", NULL, NULL }, { "sqrtf", ">ff", NULL, NULL },
    { "cbrtf", ">ff", NULL, NULL }, { "hypotf", ">fff", NULL, NULL }, { "_hypotf", ">fff", NULL, NULL },
    { "floorf", ">ff", NULL, NULL }, { "ceilf", ">ff", NULL, NULL }, { "fabsf", ">ff", NULL, NULL },
    { "fmodf", ">fff", NULL, NULL }, { "remainderf", ">fff", NULL, NULL }, { "roundf", ">ff", NULL, NULL },
    { "truncf", ">ff", NULL, NULL }, { "rintf", ">ff", NULL, NULL }, { "nearbyintf", ">ff", NULL, NULL },
    { "fmaxf", ">fff", NULL, NULL }, { "fminf", ">fff", NULL, NULL }, { "fdimf", ">fff", NULL, NULL },
    { "copysignf", ">fff", NULL, NULL }, { "_copysignf", ">fff", NULL, NULL }, { "nextafterf", ">fff", NULL, NULL },
    { "_nextafterf", ">fff", NULL, NULL }, { "erff", ">ff", NULL, NULL }, { "erfcf", ">ff", NULL, NULL },
    { "tgammaf", ">ff", NULL, NULL }, { "lgammaf", ">ff", NULL, NULL }, { "_chgsignf", ">ff", NULL, NULL },
    { "fmaf", ">ffff", NULL, NULL }, { "modff", ">ffp", NULL, NULL }, { "frexpf", ">ffp", NULL, NULL },
    { "ldexpf", ">ffi", NULL, NULL }, { "scalbnf", ">ffi", NULL, NULL }, { "scalblnf", ">ffi", NULL, NULL },
    { "_scalbf", ">ffi", NULL, NULL }, { "remquof", ">fffp", NULL, NULL }, { "nanf", ">fp", NULL, NULL },
    { "nexttowardf", ">ffd", NULL, NULL },
    /* integers from floating point, and the tests */
    { "lround", "d", NULL, NULL }, { "lroundf", "f", NULL, NULL }, { "llround", "d", NULL, NULL },
    { "llroundf", "f", NULL, NULL }, { "lrint", "d", NULL, NULL }, { "lrintf", "f", NULL, NULL },
    { "llrint", "d", NULL, NULL }, { "llrintf", "f", NULL, NULL }, { "ilogb", "d", NULL, NULL },
    { "ilogbf", "f", NULL, NULL }, { "_isnan", "d", NULL, NULL }, { "_isnanf", "f", NULL, NULL },
    { "_finite", "d", NULL, NULL }, { "_finitef", "f", NULL, NULL }, { "_fpclass", "d", NULL, NULL },
    { "_fpclassf", "f", NULL, NULL }, { "_dclass", "d", NULL, NULL }, { "_fdclass", "f", NULL, NULL },
    { "_ldclass", "d", NULL, NULL }, { "_dsign", "d", NULL, NULL }, { "_fdsign", "f", NULL, NULL },
    { "_ldsign", "d", NULL, NULL }, { "_dtest", "p", NULL, NULL }, { "_fdtest", "p", NULL, NULL },
    { "_ldtest", "p", NULL, NULL }, { "_dpcomp", "dd", NULL, NULL }, { "_fdpcomp", "ff", NULL, NULL },
    { "_ldpcomp", "dd", NULL, NULL },
    /* integers */
    { "llabs", "q", NULL, NULL }, { "_abs64", "q", NULL, NULL }, { "imaxabs", "q", NULL, NULL },
    { "div", "ii", NULL, NULL }, { "ldiv", "ii", NULL, NULL }, { "lldiv", "pqq", NULL, NULL },
    { "imaxdiv", "pqq", NULL, NULL }, { "_rotl", "ui", NULL, NULL }, { "_rotr", "ui", NULL, NULL },
    { "_lrotl", "ui", NULL, NULL }, { "_lrotr", "ui", NULL, NULL }, { "_rotl64", "qi", NULL, NULL },
    { "_rotr64", "qi", NULL, NULL }, { "_byteswap_ushort", "u", NULL, NULL },
    { "_byteswap_ulong", "u", NULL, NULL }, { "_byteswap_uint64", "q", NULL, NULL },
    { "_swab", "ppi", NULL, NULL }, { "rand", "", NULL, NULL }, { "srand", "u", NULL, NULL },
    { "rand_s", "p", NULL, NULL },

    /* numbers to and from text */
    { "atof", ">dp", NULL, NULL }, { "_atof_l", ">dpp", NULL, NULL }, { "strtod", ">dpo", NULL, NULL },
    { "_strtod_l", ">dpop", NULL, NULL }, { "strtof", ">fpo", NULL, NULL }, { "_strtof_l", ">fpop", NULL, NULL },
    { "strtold", ">dpo", NULL, NULL }, { "wcstod", ">dpo", NULL, NULL }, { "_wcstod_l", ">dpop", NULL, NULL },
    { "wcstof", ">fpo", NULL, NULL }, { "wcstold", ">dpo", NULL, NULL }, { "_wtof", ">dp", NULL, NULL },
    { "_wtof_l", ">dpp", NULL, NULL }, { "_atodbl", "pp", NULL, NULL }, { "_atoflt", "pp", NULL, NULL },
    { "atol", "p", NULL, NULL }, { "atoll", "p", NULL, NULL }, { "_atoi64", "p", NULL, NULL },
    { "_atoi_l", "pp", NULL, NULL }, { "_atol_l", "pp", NULL, NULL }, { "_wtoi", "p", NULL, NULL },
    { "_wtol", "p", NULL, NULL }, { "_wtoll", "p", NULL, NULL }, { "_wtoi64", "p", NULL, NULL },
    { "strtoll", "poi", NULL, NULL }, { "strtoull", "poi", NULL, NULL }, { "strtoimax", "poi", NULL, NULL },
    { "strtoumax", "poi", NULL, NULL }, { "wcstoll", "poi", NULL, NULL }, { "wcstoull", "poi", NULL, NULL },
    { "_wcstoi64", "poi", NULL, NULL }, { "_wcstoui64", "poi", NULL, NULL }, { "_strtol_l", "poip", NULL, NULL },
    { "_strtoul_l", "poip", NULL, NULL }, { "_strtoi64_l", "poip", NULL, NULL },
    { "_strtoui64_l", "poip", NULL, NULL },
    { "_itoa", "ipi", NULL, NULL }, { "_ltoa", "ipi", NULL, NULL }, { "_ultoa", "upi", NULL, NULL },
    { "_i64toa", "qpi", NULL, NULL }, { "_ui64toa", "qpi", NULL, NULL }, { "_itow", "ipi", NULL, NULL },
    { "_ltow", "ipi", NULL, NULL }, { "_ultow", "upi", NULL, NULL }, { "_i64tow", "qpi", NULL, NULL },
    { "_ui64tow", "qpi", NULL, NULL }, { "_itoa_s", "ipui", NULL, NULL }, { "_ltoa_s", "ipui", NULL, NULL },
    { "_ultoa_s", "upui", NULL, NULL }, { "_i64toa_s", "qpui", NULL, NULL }, { "_ui64toa_s", "qpui", NULL, NULL },
    { "_itow_s", "ipui", NULL, NULL }, { "_ltow_s", "ipui", NULL, NULL }, { "_ultow_s", "upui", NULL, NULL },
    { "_i64tow_s", "qpui", NULL, NULL }, { "_ui64tow_s", "qpui", NULL, NULL },
    { "_ecvt", ">zdipp", NULL, NULL }, { "_fcvt", ">zdipp", NULL, NULL }, { "_gcvt", "dip", NULL, NULL },
    { "_ecvt_s", "pudipp", NULL, NULL }, { "_fcvt_s", "pudipp", NULL, NULL }, { "_gcvt_s", "pudi", NULL, NULL },

    /* multibyte and wide characters */
    { "mbstowcs", "ppu", NULL, NULL }, { "wcstombs", "ppu", NULL, NULL }, { "mbtowc", "ppu", NULL, NULL },
    { "wctomb", "pu", NULL, NULL }, { "mblen", "pu", NULL, NULL }, { "mbrtowc", "ppup", NULL, NULL },
    { "mbrlen", "pup", NULL, NULL }, { "wcrtomb", "pup", NULL, NULL }, { "mbsinit", "p", NULL, NULL },
    { "btowc", "i", NULL, NULL }, { "wctob", "u", NULL, NULL }, { "mbsrtowcs", "pPup", NULL, NULL },
    { "wcsrtombs", "pPup", NULL, NULL }, { "mbstowcs_s", "ppupu", NULL, NULL },
    { "wcstombs_s", "ppupu", NULL, NULL }, { "wcrtomb_s", "ppuup", NULL, NULL }, { "wctomb_s", "ppuu", NULL, NULL },
    { "_mbstowcs_l", "ppup", NULL, NULL }, { "_wcstombs_l", "ppup", NULL, NULL }, { "_mbtowc_l", "ppup", NULL, NULL },

    /* strings */
    { "memchr", "piu", NULL, NULL }, { "strnlen", "pu", NULL, NULL }, { "wcsnlen", "pu", NULL, NULL },
    { "strnlen_s", "pu", NULL, NULL }, { "wcsnlen_s", "pu", NULL, NULL }, { "strcoll", "pp", NULL, NULL },
    { "_strcoll_l", "ppp", NULL, NULL }, { "strxfrm", "ppu", NULL, NULL }, { "wcscoll", "pp", NULL, NULL },
    { "_wcscoll_l", "ppp", NULL, NULL }, { "wcsxfrm", "ppu", NULL, NULL }, { "_stricoll", "pp", NULL, NULL },
    { "_strnicoll", "ppu", NULL, NULL }, { "_strncoll", "ppu", NULL, NULL }, { "_wcsicoll", "pp", NULL, NULL },
    { "_wcsnicoll", "ppu", NULL, NULL }, { "_wcsncoll", "ppu", NULL, NULL }, { "strspn", "pp", NULL, NULL },
    { "strcspn", "pp", NULL, NULL }, { "strpbrk", "pp", NULL, NULL }, { "wcsspn", "pp", NULL, NULL },
    { "wcscspn", "pp", NULL, NULL }, { "wcspbrk", "pp", NULL, NULL }, { "strtok", "pp", NULL, NULL },
    { "strtok_s", "ppP", NULL, NULL }, { "wcstok_s", "ppP", NULL, NULL }, { "_mbstok", "pp", NULL, NULL },
    { "wcstok", "ppp", (void *)c32_wcstok, NULL },
    { "_strlwr", "p", NULL, NULL }, { "_strupr", "p", NULL, NULL }, { "_strlwr_s", "pu", NULL, NULL },
    { "_strupr_s", "pu", NULL, NULL }, { "_strrev", "p", NULL, NULL }, { "_strset", "pi", NULL, NULL },
    { "_strnset", "piu", NULL, NULL }, { "_wcsrev", "p", NULL, NULL }, { "_wcsset", "pu", NULL, NULL },
    { "_wcsnset", "puu", NULL, NULL }, { "_wcslwr_s", "pu", NULL, NULL }, { "_wcsupr_s", "pu", NULL, NULL },
    { "strcpy_s", "pup", NULL, NULL }, { "strcat_s", "pup", NULL, NULL }, { "strncpy_s", "pupu", NULL, NULL },
    { "strncat_s", "pupu", NULL, NULL }, { "wcscpy_s", "pup", NULL, NULL }, { "wcscat_s", "pup", NULL, NULL },
    { "wcsncpy_s", "pupu", NULL, NULL }, { "wcsncat_s", "pupu", NULL, NULL }, { "memcpy_s", "pupu", NULL, NULL },
    { "memmove_s", "pupu", NULL, NULL }, { "wmemcpy", "ppu", NULL, NULL }, { "wmemmove", "ppu", NULL, NULL },
    { "wmemset", "puu", NULL, NULL }, { "wmemcmp", "ppu", NULL, NULL }, { "wmemchr", "puu", NULL, NULL },
    { "wmemcpy_s", "pupu", NULL, NULL }, { "wmemmove_s", "pupu", NULL, NULL }, { "_memccpy", "ppiu", NULL, NULL },
    { "_memicmp", "ppu", NULL, NULL }, { "_strcmpi", "pp", NULL, NULL }, { "wcsncat", "ppu", NULL, NULL },
    { "_wcsnicmp", "ppu", NULL, NULL }, { "_stricmp_l", "ppp", NULL, NULL }, { "_strnicmp_l", "ppup", NULL, NULL },
    { "_wcsicmp_l", "ppp", NULL, NULL }, { "_wcsnicmp_l", "ppup", NULL, NULL },
    { "strerror", ">zi", NULL, NULL }, { "_strerror", ">zp", NULL, NULL }, { "strerror_s", "pui", NULL, NULL },
    { "_strerror_s", "pup", NULL, NULL }, { "_wcserror", ">wi", NULL, NULL }, { "__wcserror", ">wp", NULL, NULL },
    { "_wcserror_s", "pui", NULL, NULL }, { "__wcserror_s", "pup", NULL, NULL },
    { "__sys_errlist", "", (void *)c32_sys_errlist, NULL }, { "__sys_nerr", "", (void *)c32_sys_nerr, NULL },
    { "_mbsdup", ">Zp", NULL, NULL },
    /* character classes */
    { "iscntrl", "i", NULL, NULL }, { "ispunct", "i", NULL, NULL }, { "isprint", "i", NULL, NULL },
    { "isgraph", "i", NULL, NULL }, { "isblank", "i", NULL, NULL }, { "__isascii", "i", NULL, NULL },
    { "isascii", "i", NULL, "__isascii" }, { "__toascii", "i", NULL, NULL }, { "toascii", "i", NULL, "__toascii" },
    { "_isctype", "ii", NULL, NULL }, { "_isctype_l", "iip", NULL, NULL }, { "_tolower", "i", NULL, NULL },
    { "_toupper", "i", NULL, NULL }, { "_tolower_l", "ip", NULL, NULL }, { "_toupper_l", "ip", NULL, NULL },
    { "iswupper", "u", NULL, NULL }, { "iswlower", "u", NULL, NULL }, { "iswalnum", "u", NULL, NULL },
    { "iswpunct", "u", NULL, NULL }, { "iswprint", "u", NULL, NULL }, { "iswgraph", "u", NULL, NULL },
    { "iswcntrl", "u", NULL, NULL }, { "iswxdigit", "u", NULL, NULL }, { "iswblank", "u", NULL, NULL },
    { "iswascii", "u", NULL, NULL }, { "iswctype", "uu", NULL, NULL }, { "is_wctype", "uu", NULL, NULL },
    { "_iswctype_l", "uup", NULL, NULL }, { "wctype", "p", NULL, NULL }, { "isleadbyte", "i", NULL, NULL },
    { "__iscsym", "i", NULL, NULL }, { "__iscsymf", "i", NULL, NULL }, { "__iswcsym", "u", NULL, NULL },
    { "__iswcsymf", "u", NULL, NULL }, { "_towlower_l", "up", NULL, NULL }, { "_towupper_l", "up", NULL, NULL },
    { "___mb_cur_max_func", "", NULL, NULL }, { "__p___mb_cur_max", "", (void *)c32_p_mb_cur_max, NULL },
    { "___lc_codepage_func", "", NULL, NULL }, { "___lc_collate_cp_func", "", NULL, NULL },
    { "__pctype_func", "", (void *)c32_pctype_func, NULL }, { "__pwctype_func", "", (void *)c32_pwctype_func, NULL },
    { "__p__pctype", "", (void *)c32_p_pctype, NULL }, { "__p__pwctype", "", (void *)c32_p_pwctype, NULL },
    { "_getmbcp", "", NULL, NULL }, { "_setmbcp", "i", NULL, NULL },
    { "_mbslen", "p", NULL, NULL }, { "_mbstrlen", "p", NULL, NULL }, { "_mbclen", "p", NULL, NULL },
    { "_mbsinc", "p", NULL, NULL }, { "_mbsdec", "pp", NULL, NULL }, { "_mbsnextc", "p", NULL, NULL },
    { "_mbschr", "pu", NULL, NULL }, { "_mbsrchr", "pu", NULL, NULL }, { "_mbsstr", "pp", NULL, NULL },
    { "_mbscmp", "pp", NULL, NULL }, { "_mbsicmp", "pp", NULL, NULL }, { "_mbsncmp", "ppu", NULL, NULL },
    { "_mbsnbcmp", "ppu", NULL, NULL }, { "_mbsnbicmp", "ppu", NULL, NULL }, { "_mbscpy", "pp", NULL, NULL },
    { "_mbscat", "pp", NULL, NULL }, { "_mbsspn", "pp", NULL, NULL }, { "_mbscspn", "pp", NULL, NULL },
    { "_mbspbrk", "pp", NULL, NULL }, { "_mbslwr", "p", NULL, NULL }, { "_mbsupr", "p", NULL, NULL },
    { "_mbsncpy", "ppu", NULL, NULL }, { "_mbsnbcpy", "ppu", NULL, NULL }, { "_ismbblead", "u", NULL, NULL },
    { "_ismbbtrail", "u", NULL, NULL }, { "_ismbslead", "pp", NULL, NULL }, { "_ismbstrail", "pp", NULL, NULL },
    { "_mbctolower", "u", NULL, NULL }, { "_mbctoupper", "u", NULL, NULL }, { "_ismbcdigit", "u", NULL, NULL },
    { "_ismbcspace", "u", NULL, NULL }, { "_ismbcalpha", "u", NULL, NULL }, { "__strncnt", "pu", NULL, NULL },

    /* locales */
    { "setlocale", ">zip", NULL, NULL }, { "_wsetlocale", ">wip", NULL, NULL },
    { "localeconv", "", (void *)c32_localeconv, NULL }, { "__lconv_init", "", NULL, NULL },
    { "_lock_locales", "", NULL, NULL }, { "_unlock_locales", "", NULL, NULL },

    /* FILE */
    { "__acrt_iob_func", "u", (void *)c32_acrt_iob_func, NULL }, { "__iob_func", "", (void *)c32_iob_func, NULL },
    { "__p__iob", "", (void *)c32_iob_func, NULL },
    { "_get_stream_buffer_pointers", "pppp", (void *)c32_get_stream_buffer_pointers, NULL },
    { "fopen", ">Spp", NULL, NULL }, { "_wfopen", ">Spp", NULL, NULL }, { "_fsopen", ">Sppi", NULL, NULL },
    { "_wfsopen", ">Sppi", NULL, NULL }, { "fopen_s", "ppp", (void *)c32_fopen_s, NULL },
    { "_wfopen_s", "ppp", (void *)c32_wfopen_s, NULL }, { "_fdopen", ">Sip", NULL, NULL },
    { "_wfdopen", ">Sip", NULL, NULL }, { "freopen", "ppp", (void *)c32_freopen, NULL },
    { "_wfreopen", "ppp", (void *)c32_wfreopen, NULL }, { "freopen_s", "pppp", (void *)c32_freopen_s, NULL },
    { "tmpfile", ">S", NULL, NULL }, { "tmpfile_s", "p", (void *)c32_tmpfile_s, NULL },
    { "_popen", ">Spp", NULL, NULL }, { "_wpopen", ">Spp", NULL, NULL },
    { "fclose", "p", (void *)c32_fclose, NULL }, { "_fclose_nolock", "p", (void *)c32_fclose, NULL },
    { "_pclose", "p", (void *)c32_pclose, NULL }, { "_fcloseall", "", (void *)c32_fcloseall, NULL },
    { "fflush", "S", NULL, NULL }, { "_fflush_nolock", "S", NULL, NULL }, { "_flushall", "", NULL, NULL },
    { "fgetc", "S", NULL, NULL }, { "getc", "S", NULL, NULL }, { "_fgetc_nolock", "S", NULL, NULL },
    { "_getc_nolock", "S", NULL, NULL }, { "getchar", "", NULL, NULL }, { "_fgetchar", "", NULL, NULL },
    { "_getchar_nolock", "", NULL, NULL }, { "_filbuf", "S", NULL, NULL }, { "_flsbuf", "iS", NULL, NULL },
    { "fputc", "iS", NULL, NULL }, { "putc", "iS", NULL, NULL }, { "_fputc_nolock", "iS", NULL, NULL },
    { "_putc_nolock", "iS", NULL, NULL }, { "putchar", "i", NULL, NULL }, { "_fputchar", "i", NULL, NULL },
    { "_putchar_nolock", "i", NULL, NULL }, { "ungetc", "iS", NULL, NULL }, { "_ungetc_nolock", "iS", NULL, NULL },
    { "fwrite", "puuS", NULL, NULL }, { "_fwrite_nolock", "puuS", NULL, NULL }, { "fread", "puuS", NULL, NULL },
    { "_fread_nolock", "puuS", NULL, NULL }, { "fread_s", "puuuS", NULL, NULL },
    { "_fread_nolock_s", "puuuS", NULL, NULL }, { "fgets", "piS", NULL, NULL }, { "fputs", "pS", NULL, NULL },
    { "gets_s", "pu", NULL, NULL }, { "puts", "p", NULL, NULL },
    { "fgetwc", "S", NULL, NULL }, { "getwc", "S", NULL, NULL }, { "_fgetwc_nolock", "S", NULL, NULL },
    { "getwchar", "", NULL, NULL }, { "_fgetwchar", "", NULL, NULL }, { "fputwc", "uS", NULL, NULL },
    { "putwc", "uS", NULL, NULL }, { "_fputwc_nolock", "uS", NULL, NULL }, { "putwchar", "u", NULL, NULL },
    { "_fputwchar", "u", NULL, NULL }, { "ungetwc", "uS", NULL, NULL }, { "fgetws", "piS", NULL, NULL },
    { "fputws", "pS", NULL, NULL }, { "_getws", "p", NULL, NULL }, { "_putws", "p", NULL, NULL },
    { "_getw", "S", NULL, NULL }, { "_putw", "iS", NULL, NULL },
    { "fseek", "Sii", NULL, NULL }, { "_fseek_nolock", "Sii", NULL, NULL }, { "_fseeki64", "Sqi", NULL, NULL },
    { "_fseeki64_nolock", "Sqi", NULL, NULL }, { "ftell", "S", NULL, NULL }, { "_ftell_nolock", "S", NULL, NULL },
    { "_ftelli64", "S", NULL, NULL }, { "_ftelli64_nolock", "S", NULL, NULL }, { "rewind", "S", NULL, NULL },
    { "fgetpos", "Sp", NULL, NULL }, { "fsetpos", "Sp", NULL, NULL }, { "feof", "S", NULL, NULL },
    { "ferror", "S", NULL, NULL }, { "clearerr", "S", NULL, NULL }, { "clearerr_s", "S", NULL, NULL },
    { "_fileno", "S", NULL, NULL }, { "fileno", "S", NULL, NULL }, { "setvbuf", "Spiu", NULL, NULL },
    { "setbuf", "Sp", NULL, NULL }, { "_lock_file", "S", NULL, NULL }, { "_unlock_file", "S", NULL, NULL },
    { "_getmaxstdio", "", NULL, NULL }, { "_setmaxstdio", "i", NULL, NULL }, { "perror", "p", NULL, NULL },
    { "_wperror", "p", NULL, NULL },
    /* printf's other forms (pe32.c has the rest) */
    { "vfwprintf", "ppp", (void *)c32_vfwprintf, NULL }, { "vwprintf", "pp", (void *)c32_vwprintf, NULL },
    { "vswprintf", "ppp", (void *)c32_vswprintf, NULL }, { "_vswprintf", "ppp", (void *)c32_vswprintf, NULL },
    { "vsprintf_s", "pupp", (void *)c32_vsprintf_s, NULL }, { "vswprintf_s", "pupp", (void *)c32_vswprintf_s, NULL },
    { "_vsnprintf_s", "puupp", (void *)c32_vsnprintf_s, NULL },
    { "_vsnwprintf_s", "puupp", (void *)c32_vsnwprintf_s, NULL },
    { "_vscprintf", "pp", (void *)c32_vscprintf, NULL }, { "_vscwprintf", "pp", (void *)c32_vscwprintf, NULL },
    { "sprintf_s", "V", (void *)c32_sprintf_s, NULL }, { "swprintf_s", "V", (void *)c32_swprintf_s, NULL },
    { "_snprintf_s", "V", (void *)c32_snprintf_s, NULL }, { "_snwprintf_s", "V", (void *)c32_snwprintf_s, NULL },
    { "_scprintf", "V", (void *)c32_scprintf, NULL }, { "_scwprintf", "V", (void *)c32_scwprintf, NULL },
    { "printf_s", "V", (void *)c32_printf_s, NULL }, { "fprintf_s", "V", (void *)c32_fprintf_s, NULL },
    { "wprintf_s", "V", (void *)c32_wprintf_s, NULL }, { "fwprintf_s", "V", (void *)c32_fwprintf_s, NULL },
    { "_swprintf", "V", (void *)c32_swprintf_c, NULL },
    { "__stdio_common_vsnwprintf_s", "qpuuppp", (void *)c32_common_vsnwprintf_s, NULL },
    /* scanf */
    { "__stdio_common_vsscanf", "qpuppp", (void *)c32_common_vsscanf, NULL },
    { "__stdio_common_vswscanf", "qpuppp", (void *)c32_common_vswscanf, NULL },
    { "__stdio_common_vfscanf", "qpppp", (void *)c32_common_vfscanf, NULL },
    { "__stdio_common_vfwscanf", "qpppp", (void *)c32_common_vfwscanf, NULL },
    { "vsscanf", "ppp", (void *)c32_vsscanf, NULL }, { "vswscanf", "ppp", (void *)c32_vswscanf, NULL },
    { "vfscanf", "ppp", (void *)c32_vfscanf, NULL }, { "vscanf", "pp", (void *)c32_vscanf, NULL },
    { "sscanf", "V", (void *)c32_sscanf, NULL }, { "sscanf_s", "V", (void *)c32_sscanf_s, NULL },
    { "_snscanf", "V", (void *)c32_snscanf, NULL }, { "swscanf", "V", (void *)c32_swscanf, NULL },
    { "swscanf_s", "V", (void *)c32_swscanf_s, NULL }, { "fscanf", "V", (void *)c32_fscanf, NULL },
    { "fscanf_s", "V", (void *)c32_fscanf_s, NULL }, { "fwscanf", "V", (void *)c32_fwscanf, NULL },
    { "scanf", "V", (void *)c32_scanf, NULL }, { "scanf_s", "V", (void *)c32_scanf_s, NULL },
    { "wscanf", "V", (void *)c32_wscanf, NULL },

    /* files by name and descriptor */
    { "remove", "p", NULL, NULL }, { "rename", "pp", NULL, NULL }, { "_wremove", "p", NULL, NULL },
    { "_wrename", "pp", NULL, NULL }, { "_unlink", "p", NULL, NULL }, { "_wunlink", "p", NULL, NULL },
    { "tmpnam", ">zp", NULL, NULL }, { "_wtmpnam", ">wp", NULL, NULL }, { "tmpnam_s", "pu", NULL, NULL },
    { "_tempnam", ">Zpp", NULL, NULL }, { "_wtempnam", ">Wpp", NULL, NULL }, { "_mktemp", "p", NULL, NULL },
    { "_mktemp_s", "pu", NULL, NULL }, { "_wmktemp", "p", NULL, NULL },
    { "_open", "pii", NULL, NULL }, { "_wopen", "pii", NULL, NULL }, { "_sopen", "piii", NULL, NULL },
    { "_wsopen", "piii", NULL, NULL }, { "_sopen_s", "ppiii", NULL, NULL }, { "_wsopen_s", "ppiii", NULL, NULL },
    { "_creat", "pi", NULL, NULL }, { "_wcreat", "pi", NULL, NULL }, { "_read", "ipu", NULL, NULL },
    { "_write", "ipu", NULL, NULL }, { "_close", "i", NULL, NULL }, { "_lseek", "iii", NULL, NULL },
    { "_lseeki64", "iqi", NULL, NULL }, { "_tell", "i", NULL, NULL }, { "_telli64", "i", NULL, NULL },
    { "_filelength", "i", NULL, NULL }, { "_filelengthi64", "i", NULL, NULL }, { "_eof", "i", NULL, NULL },
    { "_chsize", "ii", NULL, NULL }, { "_chsize_s", "iq", NULL, NULL }, { "_commit", "i", NULL, NULL },
    { "_locking", "iii", NULL, NULL }, { "_isatty", "i", NULL, NULL }, { "_get_osfhandle", "i", NULL, NULL },
    { "_open_osfhandle", "hi", NULL, NULL }, { "_setmode", "ii", NULL, NULL }, { "_dup", "i", NULL, NULL },
    { "_dup2", "ii", NULL, NULL }, { "_pipe", "pui", NULL, NULL }, { "_umask", "i", NULL, NULL },
    { "_umask_s", "ip", NULL, NULL }, { "_access", "pi", NULL, NULL }, { "_waccess", "pi", NULL, NULL },
    { "_access_s", "pi", NULL, NULL }, { "_waccess_s", "pi", NULL, NULL }, { "_chmod", "pi", NULL, NULL },
    { "_wchmod", "pi", NULL, NULL }, { "_mkdir", "p", NULL, NULL }, { "_wmkdir", "p", NULL, NULL },
    { "_rmdir", "p", NULL, NULL }, { "_wrmdir", "p", NULL, NULL }, { "_chdir", "p", NULL, NULL },
    { "_wchdir", "p", NULL, NULL }, { "_getcwd", ">Zpi", NULL, NULL }, { "_wgetcwd", ">Wpi", NULL, NULL },
    { "_getdcwd", ">Zipi", NULL, NULL }, { "_wgetdcwd", ">Wipi", NULL, NULL }, { "_getdrive", "", NULL, NULL },
    { "_chdrive", "i", NULL, NULL }, { "_getdrives", "", NULL, NULL }, { "_fullpath", ">Zppu", NULL, NULL },
    { "_wfullpath", ">Wppu", NULL, NULL }, { "_splitpath", "ppppp", NULL, NULL },
    { "_splitpath_s", "ppupupupu", NULL, NULL }, { "_wsplitpath", "ppppp", NULL, NULL },
    { "_wsplitpath_s", "ppupupupu", NULL, NULL }, { "_makepath", "ppppp", NULL, NULL },
    { "_makepath_s", "pupppp", NULL, NULL }, { "_wmakepath", "ppppp", NULL, NULL },
    { "_wmakepath_s", "pupppp", NULL, NULL }, { "_searchenv", "ppp", NULL, NULL },
    { "_wsearchenv", "ppp", NULL, NULL }, { "_searchenv_s", "pppu", NULL, NULL },
    /* stat and findfirst: no pointers in their structures; the plain names are the 32-bit time_t forms */
    { "_stat32", "pp", NULL, NULL }, { "_stat32i64", "pp", NULL, NULL }, { "_stat64i32", "pp", NULL, NULL },
    { "_stat64", "pp", NULL, NULL }, { "_wstat32", "pp", NULL, NULL }, { "_wstat32i64", "pp", NULL, NULL },
    { "_wstat64i32", "pp", NULL, NULL }, { "_wstat64", "pp", NULL, NULL }, { "_fstat32", "ip", NULL, NULL },
    { "_fstat32i64", "ip", NULL, NULL }, { "_fstat64i32", "ip", NULL, NULL }, { "_fstat64", "ip", NULL, NULL },
    { "_stat", "pp", NULL, "_stat32" }, { "_wstat", "pp", NULL, "_wstat32" }, { "_fstat", "ip", NULL, "_fstat32" },
    { "_stati64", "pp", NULL, "_stat32i64" }, { "_wstati64", "pp", NULL, "_wstat32i64" },
    { "_fstati64", "ip", NULL, "_fstat32i64" },
    { "_findfirst32", "pp", NULL, NULL }, { "_findfirst32i64", "pp", NULL, NULL },
    { "_findfirst64i32", "pp", NULL, NULL }, { "_findfirst64", "pp", NULL, NULL },
    { "_wfindfirst32", "pp", NULL, NULL }, { "_wfindfirst32i64", "pp", NULL, NULL },
    { "_wfindfirst64i32", "pp", NULL, NULL }, { "_wfindfirst64", "pp", NULL, NULL },
    { "_findnext32", "ip", NULL, NULL }, { "_findnext32i64", "ip", NULL, NULL },
    { "_findnext64i32", "ip", NULL, NULL }, { "_findnext64", "ip", NULL, NULL },
    { "_wfindnext32", "ip", NULL, NULL }, { "_wfindnext32i64", "ip", NULL, NULL },
    { "_wfindnext64i32", "ip", NULL, NULL }, { "_wfindnext64", "ip", NULL, NULL }, { "_findclose", "i", NULL, NULL },
    { "_findfirst", "pp", NULL, "_findfirst32" }, { "_findnext", "ip", NULL, "_findnext32" },
    { "_wfindfirst", "pp", NULL, "_wfindfirst32" }, { "_wfindnext", "ip", NULL, "_wfindnext32" },
    { "_findfirsti64", "pp", NULL, "_findfirst32i64" }, { "_findnexti64", "ip", NULL, "_findnext32i64" },
    { "_wfindfirsti64", "pp", NULL, "_wfindfirst32i64" }, { "_wfindnexti64", "ip", NULL, "_wfindnext32i64" },
    { "_utime32", "pp", NULL, NULL }, { "_utime64", "pp", NULL, NULL }, { "_wutime32", "pp", NULL, NULL },
    { "_wutime64", "pp", NULL, NULL }, { "_utime", "pp", NULL, "_utime32" }, { "_wutime", "pp", NULL, "_wutime32" },
    /* the console */
    { "_getch", "", NULL, NULL }, { "_getche", "", NULL, NULL }, { "_getwch", "", NULL, NULL },
    { "_putch", "i", NULL, NULL }, { "_putwch", "u", NULL, NULL }, { "_ungetch", "i", NULL, NULL },
    { "_kbhit", "", NULL, NULL }, { "_cputs", "p", NULL, NULL }, { "_cputws", "p", NULL, NULL },

    /* time: msvcrt's plain names have a 32-bit time_t */
    { "_time32", "p", NULL, NULL }, { "_time64", "p", NULL, NULL }, { "time", "p", NULL, "_time32" },
    { "_localtime32", ">Tp", NULL, NULL }, { "_localtime64", ">Tp", NULL, NULL },
    { "localtime", ">Tp", NULL, "_localtime32" }, { "_gmtime32", ">Tp", NULL, NULL },
    { "_gmtime64", ">Tp", NULL, NULL }, { "gmtime", ">Tp", NULL, "_gmtime32" },
    { "_localtime32_s", "pp", NULL, NULL }, { "_localtime64_s", "pp", NULL, NULL },
    { "_gmtime32_s", "pp", NULL, NULL }, { "_gmtime64_s", "pp", NULL, NULL },
    { "_mktime32", "p", NULL, NULL }, { "_mktime64", "p", NULL, NULL }, { "mktime", "p", NULL, "_mktime32" },
    { "_mkgmtime32", "p", NULL, NULL }, { "_mkgmtime64", "p", NULL, NULL }, { "_mkgmtime", "p", NULL, "_mkgmtime32" },
    { "_difftime32", ">dii", NULL, NULL }, { "_difftime64", ">dqq", NULL, NULL },
    { "difftime", ">dii", NULL, "_difftime32" },
    { "_ctime32", ">zp", NULL, NULL }, { "_ctime64", ">zp", NULL, NULL }, { "ctime", ">zp", NULL, "_ctime32" },
    { "_wctime32", ">wp", NULL, NULL }, { "_wctime64", ">wp", NULL, NULL }, { "_wctime", ">wp", NULL, "_wctime32" },
    { "_ctime32_s", "pup", NULL, NULL }, { "_ctime64_s", "pup", NULL, NULL },
    { "asctime", ">zp", NULL, NULL }, { "_wasctime", ">wp", NULL, NULL }, { "asctime_s", "pup", NULL, NULL },
    { "_wasctime_s", "pup", NULL, NULL }, { "clock", "", NULL, NULL }, { "strftime", "pupp", NULL, NULL },
    { "wcsftime", "pupp", NULL, NULL }, { "_strftime_l", "puppp", NULL, NULL }, { "_wcsftime_l", "puppp", NULL, NULL },
    { "_strdate", "p", NULL, NULL }, { "_strtime", "p", NULL, NULL }, { "_strdate_s", "pu", NULL, NULL },
    { "_strtime_s", "pu", NULL, NULL }, { "_wstrdate", "p", NULL, NULL }, { "_wstrtime", "p", NULL, NULL },
    { "_wstrdate_s", "pu", NULL, NULL }, { "_wstrtime_s", "pu", NULL, NULL }, { "_tzset", "", NULL, NULL },
    { "_get_timezone", "p", NULL, NULL }, { "_get_daylight", "p", NULL, NULL }, { "_get_dstbias", "p", NULL, NULL },
    { "_get_tzname", "ppui", NULL, NULL }, { "__p__timezone", "", (void *)c32_p_timezone, NULL },
    { "__p__daylight", "", (void *)c32_p_daylight, NULL }, { "__p__dstbias", "", (void *)c32_p_dstbias, NULL },
    { "__p__tzname", "", (void *)c32_p_tzname, NULL }, { "__timezone", "", (void *)c32_p_timezone, NULL },
    { "__daylight", "", (void *)c32_p_daylight, NULL }, { "__dstbias", "", (void *)c32_p_dstbias, NULL },
    { "__tzname", "", (void *)c32_p_tzname, NULL },
    { "_ftime32", "p", NULL, NULL }, { "_ftime64", "p", NULL, NULL }, { "_ftime", "p", NULL, "_ftime32" },
    { "_ftime32_s", "p", NULL, NULL }, { "_ftime64_s", "p", NULL, NULL }, { "_ftime_s", "p", NULL, "_ftime32_s" },
    { "_timespec32_get", "pi", NULL, NULL }, { "_timespec64_get", "pi", NULL, NULL },

    /* the heap: below 4 GiB */
    { "_malloc_base", "u", (void *)c32_malloc, NULL }, { "_calloc_base", "uu", (void *)c32_calloc, NULL },
    { "_realloc_base", "pu", (void *)c32_realloc, NULL }, { "_free_base", "p", (void *)c32_free, NULL },
    { "_msize_base", "p", (void *)c32_msize, NULL }, { "_recalloc", "puu", (void *)c32_recalloc, NULL },
    { "_recalloc_base", "puu", (void *)c32_recalloc, NULL }, { "_expand", "pu", (void *)c32_expand, NULL },
    { "_aligned_malloc", "uu", (void *)c32_aligned_malloc, NULL },
    { "_aligned_offset_malloc", "uuu", (void *)c32_aligned_offset_malloc, NULL },
    { "_aligned_free", "p", (void *)c32_aligned_free, NULL },
    { "_aligned_realloc", "puu", (void *)c32_aligned_realloc, NULL },
    { "_aligned_recalloc", "puuu", (void *)c32_aligned_recalloc, NULL },
    { "_aligned_offset_realloc", "puuu", (void *)c32_aligned_offset_realloc, NULL },
    { "_aligned_msize", "puu", (void *)c32_aligned_msize, NULL },
    { "_heapchk", "", (void *)c32_heapchk, NULL }, { "_heapmin", "", (void *)c32_nothing, NULL },
    { "_set_new_handler", "p", (void *)c32_set_new_handler, NULL },
    { "?_set_new_handler@@YAP6AHI@ZP6AHI@Z@Z", "p", (void *)c32_set_new_handler, NULL },
    { "_query_new_handler", "", (void *)c32_query_new_handler, NULL },
    { "?_query_new_handler@@YAP6AHI@ZXZ", "", (void *)c32_query_new_handler, NULL },
    { "_callnewh", "u", (void *)c32_callnewh, NULL },

    /* the environment and the process */
    { "_putenv", "p", (void *)c32_putenv, NULL }, { "_wputenv", "p", (void *)c32_wputenv, NULL },
    { "_putenv_s", "pp", (void *)c32_putenv_s, NULL }, { "_wputenv_s", "pp", (void *)c32_wputenv_s, NULL },
    { "getenv_s", "ppup", NULL, NULL }, { "_wgetenv_s", "ppup", NULL, NULL },
    { "_dupenv_s", "ppp", (void *)c32_dupenv_s, NULL }, { "_wdupenv_s", "ppp", (void *)c32_wdupenv_s, NULL },
    { "__p___initenv", "", (void *)c32_p_initenv, NULL }, { "__p___winitenv", "", (void *)c32_p_winitenv, NULL },
    { "__p__pgmptr", "", (void *)c32_p_pgmptr, NULL }, { "__p__wpgmptr", "", (void *)c32_p_wpgmptr, NULL },
    { "_get_pgmptr", "p", (void *)c32_get_pgmptr, NULL }, { "_get_wpgmptr", "p", (void *)c32_get_wpgmptr, NULL },
    { "system", "p", NULL, NULL }, { "_wsystem", "p", NULL, NULL }, { "_getpid", "", NULL, NULL },
    { "_sleep", "u", NULL, NULL }, { "quick_exit", "i", NULL, NULL }, { "_Exit", "i", NULL, NULL },
    { "abort", "", (void *)c32_abort, NULL }, { "signal", "ip", (void *)c32_signal, NULL },
    { "raise", "i", (void *)c32_raise, NULL }, { "_assert", "ppu", NULL, NULL }, { "_wassert", "ppu", NULL, NULL },
    { "_set_error_mode", "i", NULL, NULL }, { "_set_abort_behavior", "uu", NULL, NULL },
    { "_amsg_exit", "i", NULL, NULL }, { "__dllonexit", "ppp", (void *)c32_dllonexit, NULL },
    { "_lock", "i", NULL, NULL }, { "_unlock", "i", NULL, NULL },
    { "__crtGetShowWindowMode", "", (void *)c32_nothing, NULL }, { "_crt_debugger_hook", "i", (void *)c32_nothing, NULL },
    { "__crt_debugger_hook", "i", (void *)c32_nothing, NULL },
    { "_invalid_parameter", "pppuu", NULL, NULL }, { "_invoke_watson", "pppuu", NULL, NULL },
    { "_set_invalid_parameter_handler", "p", (void *)c32_set_invalid_parameter_handler, NULL },
    { "_get_invalid_parameter_handler", "", (void *)c32_get_invalid_parameter_handler, NULL },
    { "_set_thread_local_invalid_parameter_handler", "p", (void *)c32_set_thread_invalid_parameter_handler, NULL },
    { "_get_thread_local_invalid_parameter_handler", "", (void *)c32_get_thread_invalid_parameter_handler, NULL },
    { "_set_purecall_handler", "p", (void *)c32_set_purecall_handler, NULL },
    { "_get_purecall_handler", "", (void *)c32_get_purecall_handler, NULL },
    { "set_terminate", "p", (void *)c32_set_terminate, NULL },
    { "?set_terminate@@YAP6AXXZP6AXXZ@Z", "p", (void *)c32_set_terminate, NULL },
    { "_get_terminate", "", (void *)c32_get_terminate, NULL },
    { "set_unexpected", "p", (void *)c32_set_unexpected, NULL },
    { "?set_unexpected@@YAP6AXXZP6AXXZ@Z", "p", (void *)c32_set_unexpected, NULL },
    { "_get_unexpected", "", (void *)c32_get_unexpected, NULL },

    /* searching with the program's comparator */
    { "bsearch", "ppuup", (void *)c32_bsearch, NULL }, { "bsearch_s", "ppuupp", (void *)c32_bsearch_s, NULL },
    { "_lfind", "ppppp", (void *)c32_lfind, NULL }, { "_lsearch", "ppppp", (void *)c32_lsearch, NULL },
    { "qsort_s", "puupp", (void *)c32_qsort_s, NULL },
};

static const struct c32 *c32_at(const char *name)
{
    for (size_t i = 0; i < sizeof c32 / sizeof *c32; i++)
        if (!strcmp(c32[i].name, name)) return &c32[i];
    return NULL;
}

const char *crt32_sig(const char *name)
{
    const struct c32 *c = c32_at(name);
    return c ? c->sig : NULL;
}

void *crt32_fn(const char *dll, const char *name)
{
    const struct c32 *c = c32_at(name);
    if (!c) return NULL;
    if (c->fn) {
        if (c->fn == (void *)c32_wcstok && dll) {      /* msvcrt's has two arguments */
            char b[64];
            w64_dll_base(dll, b, sizeof b);
            if (!strncmp(b, "msvcr", 5) && strcmp(b, "msvcr80") && strcmp(b, "msvcr90") && strcmp(b, "msvcr100") &&
                strcmp(b, "msvcr110") && strcmp(b, "msvcr120"))
                return (void *)c32_wcstok_ms;
        }
        return c->fn;
    }
    return w64_export_fn(dll ? dll : "ucrtbase", c->as ? c->as : name);
}
