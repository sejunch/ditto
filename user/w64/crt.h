/*
 * crt.h: winrun's C runtime, the functions a Windows program imports from
 * msvcrt.dll (MinGW's programs), ucrtbase.dll and its "API sets"
 * api-ms-win-crt-*.dll (Visual C++'s), and vcruntime140.dll.
 *
 * All of these are one set of functions here, named crt_<Name>; the
 * loader finds a function by its name whichever of those DLLs the
 * program names.  They keep Windows' rules where those differ from
 * Ditto's C library: long is 32 bits, wchar_t is 16 (UTF-16), file
 * descriptors stand for Windows handles and open in text mode (CR LF on
 * disk, LF in the program), errno has Windows' numbers, and printf reads
 * Windows' va_list.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef CRT_H
#define CRT_H
#include <pthread.h>
#include <stdarg.h>

#include "w64.h"

/* a recursive mutex, statically initialised (musl keeps the type in the
   first word; glibc has an initialiser of its own, for winrun-vk) */
#ifdef __GLIBC__
#define CRT_RECURSIVE_MUTEX PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
#else
#define CRT_RECURSIVE_MUTEX { { { PTHREAD_MUTEX_RECURSIVE } } }
#endif

/* marks a variable the table of exports lists (tools/w64exports.c) */
#define W64_DATA

/* ---- errno (crt_rt.c) ---- */
#define W_EPERM 1
#define W_ENOENT 2
#define W_ESRCH 3
#define W_EINTR 4
#define W_EIO 5
#define W_ENXIO 6
#define W_E2BIG 7
#define W_ENOEXEC 8
#define W_EBADF 9
#define W_ECHILD 10
#define W_EAGAIN 11
#define W_ENOMEM 12
#define W_EACCES 13
#define W_EFAULT 14
#define W_EBUSY 16
#define W_EEXIST 17
#define W_EXDEV 18
#define W_ENODEV 19
#define W_ENOTDIR 20
#define W_EISDIR 21
#define W_EINVAL 22
#define W_ENFILE 23
#define W_EMFILE 24
#define W_ENOTTY 25
#define W_EFBIG 27
#define W_ENOSPC 28
#define W_ESPIPE 29
#define W_EROFS 30
#define W_EMLINK 31
#define W_EPIPE 32
#define W_EDOM 33
#define W_ERANGE 34
#define W_EDEADLK 36
#define W_ENAMETOOLONG 38
#define W_ENOLCK 39
#define W_ENOSYS 40
#define W_ENOTEMPTY 41
#define W_EILSEQ 42
#define W_STRUNCATE 80

int *crt_errno_ptr(void);
void crt_set_errno(int e);
int crt_errno_from_unix(int e);         /* Ditto's errno -> Windows' */
void crt_set_errno_unix(int e);
void crt_dosmaperr(DWORD win_error);    /* GetLastError's code -> errno and _doserrno */
/* an invalid argument: the program's handler, or the end of the program */
void crt_invalid_param(void);
/* errno = e and crt_invalid_param(); returns e, for "return crt_inval(EINVAL)" */
int crt_inval(int e);
const char *crt_errmsg(int e);
int crt_korean(void);                   /* messages in Korean (LANG doesn't start "en") */

/* ---- low-level I/O: Windows file descriptors (crt_io.c) ---- */
#define W_O_RDONLY 0x0000
#define W_O_WRONLY 0x0001
#define W_O_RDWR 0x0002
#define W_O_APPEND 0x0008
#define W_O_CREAT 0x0100
#define W_O_TRUNC 0x0200
#define W_O_EXCL 0x0400
#define W_O_TEXT 0x4000
#define W_O_BINARY 0x8000
#define W_O_WTEXT 0x10000
#define W_O_U16TEXT 0x20000
#define W_O_U8TEXT 0x40000
#define W_O_NOINHERIT 0x0080
#define W_O_TEMPORARY 0x0040

extern int crt_fmode;                   /* _fmode: the default text or binary mode */
int crt_fd_open_handle(HANDLE h, int oflag);    /* a new fd for h, or -1 */
HANDLE crt_fd_handle(int fd);           /* INVALID_HANDLE_VALUE if fd isn't open */
int crt_fd_is_device(int fd);           /* a console or other character device */
int crt_fd_is_text(int fd);
int crt_fd_wide(int fd);                /* 0, or W_O_U16TEXT/W_O_U8TEXT/W_O_WTEXT */
int crt_read(int fd, void *buf, unsigned n);
int crt_write(int fd, const void *buf, unsigned n);
int64_t crt_lseek64(int fd, int64_t off, int whence);
int crt_close(int fd);
int crt_open_utf8(const char *path, int oflag, int pmode);

/* ---- streams (crt_stdio.c) ---- */
/* what a program sees of a stream: msvcrt's FILE, 48 bytes, the same as
 * the start of ucrt's; _cnt stays 0 so old inline getc/putc call _filbuf
 * and _flsbuf, and _base points at our own state */
struct crt_file {
    char *_ptr;
    int _cnt;
    char *_base;
    int _flag;
    int _file;
    int _charbuf;
    int _bufsiz;
    char *_tmpfname;
};
_Static_assert(sizeof(struct crt_file) == 48, "msvcrt's FILE");

#define CRT_EOF (-1)
#define CRT_WEOF 0xffff

void crt_lock_file(struct crt_file *f);
void crt_unlock_file(struct crt_file *f);
size_t crt_fwrite_nolock(const void *p, size_t size, size_t n, struct crt_file *f);
int crt_fgetc_nolock(struct crt_file *f);
int crt_ungetc_nolock(int c, struct crt_file *f);
int crt_fputwc_nolock(WCHAR c, struct crt_file *f);
int crt_fgetwc_nolock(struct crt_file *f);
int crt_ungetwc_nolock(int c, struct crt_file *f);
void crt_stream_done(struct crt_file *f);       /* the end of one API call: flush a console stream */
void crt_flush_all(void);
struct crt_file *crt_stdstream(int i);

/* ---- formatting (crt_fmt.c) ---- */
/* ucrt's option bits for __stdio_common_v*printf */
#define PF_LEGACY_VSPRINTF_NULL 0x1
#define PF_STANDARD_SNPRINTF 0x2
#define PF_LEGACY_WIDE 0x4
#define PF_LEGACY_MSVCRT 0x8
#define PF_LEGACY_3DIGIT_EXP 0x10
#define PF_STANDARD_ROUNDING 0x20
#define PF_MSVCRT (PF_LEGACY_WIDE | PF_LEGACY_MSVCRT | PF_LEGACY_3DIGIT_EXP | PF_ALLOW_N)
#define PF_ALLOW_N 0x10000      /* ours: %n stores (msvcrt does; ucrt doesn't by default) */
/* and for __stdio_common_v*scanf */
#define SF_SECURE 0x1
#define SF_LEGACY_WIDE 0x2
#define SF_LEGACY_MSVCRT 0x4

/* an output buffer of code units, char or WCHAR */
struct obuf {
    void *data;
    size_t len, cap;
    int wide;
    int oom;
};
void obuf_free(struct obuf *o);
/* Format fmt (char * or WCHAR *, by o->wide) with Windows' arguments,
 * a va_list read as 8-byte slots.  Returns the code units added, or -1
 * for a format Windows rejects. */
long crt_format(struct obuf *o, const void *fmt, char **ap, unsigned long opts);
/* the same, into a buffer of size n with ucrt's rules (see crt_fmt.c) */
int crt_sprintf_core(unsigned long opts, void *buf, size_t n, int wide, const void *fmt, char **ap);
int crt_fprintf_core(unsigned long opts, struct crt_file *f, int wide, const void *fmt, char **ap);
/* scanf: from a string (n units at most, or -1) or a stream */
int crt_sscanf_core(unsigned long opts, const void *s, long n, int wide, const void *fmt, char **ap);
int crt_fscanf_core(unsigned long opts, struct crt_file *f, int wide, const void *fmt, char **ap);

/* a Windows va_list, read as 8-byte slots */
static inline uint64_t va_u64(char **ap)
{
    uint64_t v;
    __builtin_memcpy(&v, *ap, 8);
    *ap += 8;
    return v;
}
static inline double va_dbl(char **ap)
{
    double v;
    __builtin_memcpy(&v, *ap, 8);
    *ap += 8;
    return v;
}
#define VA_PTR(ap) ((void *)(uintptr_t)va_u64(ap))

/* the start of a Windows-convention variadic function's own arguments */
#define MS_VA_START(ap, last) __builtin_ms_va_list ap##_ms; __builtin_ms_va_start(ap##_ms, last); char *ap = (char *)ap##_ms
#define MS_VA_END(ap) __builtin_ms_va_end(ap##_ms)

/* ---- strings (crt_str.c) ---- */
size_t crt_wlen(const WCHAR *s);
WCHAR *crt_wcsdup_utf8(const char *s);          /* UTF-8 -> new UTF-16 string */
char *crt_utf8_dup(const WCHAR *s);             /* UTF-16 -> new UTF-8 string */

/* ---- the environment and the command line (crt_rt.c) ---- */
const char *w64_env_get(const char *name);
void w64_env_set(const char *name, const char *val);
char **w64_split_cmdline(const char *s, int *argc_out);
void crt_environ_changed(void);

/* Windows functions the runtime is built on (ms_abi, so declared here) */
WINAPI HANDLE k32_CreateFileW(const WCHAR *name, DWORD access, DWORD share, void *sa, DWORD disp,
                              DWORD flags, HANDLE templ);
WINAPI BOOL k32_CloseHandle(HANDLE h);
WINAPI BOOL k32_ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, void *ov);
WINAPI BOOL k32_WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *put, void *ov);
WINAPI DWORD k32_GetFileType(HANDLE h);
WINAPI HANDLE k32_GetStdHandle(DWORD which);
WINAPI DWORD k32_GetLastError(void);
WINAPI _Noreturn void k32_ExitProcess(UINT code);
WINAPI DWORD k32_GetCurrentThreadId(void);
WINAPI DWORD k32_GetCurrentProcessId(void);

#endif
