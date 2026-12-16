/*
 * crt_io.c: the C runtime's file descriptors (_open, _read, _write ...)
 * and its file system functions (_stat, _findfirst, _mkdir, _getcwd ...).
 *
 * A descriptor stands for a Windows handle, as on Windows, and the work
 * is done through this layer's own kernel32 functions, so paths follow
 * the same rules (C:\ is Ditto's root, D:\ is /mnt/d).  A descriptor in
 * text mode, the default, writes "\n" as "\r\n" and reads "\r\n" as
 * "\n", and a Ctrl+Z ends a file; _O_U16TEXT and _O_U8TEXT descriptors
 * take UTF-16 from the program.  The console is UTF-8 on Ditto, so
 * wide text for a console goes out as UTF-8.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "crt.h"
#include "handle.h"

/* kernel32 */
struct find_data {
    DWORD attrs;
    uint32_t ctime[2], atime[2], mtime[2];
    DWORD size_high, size_low, reserved0, reserved1;
    WCHAR name[260];
    WCHAR alt[14];
    DWORD file_type, creator_type;
    WORD finder_flags;
};
WINAPI BOOL k32_SetFilePointerEx(HANDLE h, int64_t dist, int64_t *newpos, DWORD method);
WINAPI BOOL k32_GetFileSizeEx(HANDLE h, int64_t *size);
WINAPI BOOL k32_SetEndOfFile(HANDLE h);
WINAPI BOOL k32_FlushFileBuffers(HANDLE h);
WINAPI BOOL k32_DuplicateHandle(HANDLE sp, HANDLE src, HANDLE dp, HANDLE *dst, DWORD access, BOOL inherit, DWORD opts);
WINAPI BOOL k32_CreatePipe(HANDLE *rd, HANDLE *wr, void *sa, DWORD size);
WINAPI BOOL k32_SetStdHandle(DWORD which, HANDLE h);
WINAPI DWORD k32_GetFileAttributesW(const WCHAR *name);
WINAPI BOOL k32_GetFileAttributesExW(const WCHAR *name, int level, void *buf);
WINAPI BOOL k32_SetFileAttributesW(const WCHAR *name, DWORD attrs);
WINAPI HANDLE k32_FindFirstFileW(const WCHAR *pattern, struct find_data *d);
WINAPI BOOL k32_FindNextFileW(HANDLE h, struct find_data *d);
WINAPI BOOL k32_FindClose(HANDLE h);
WINAPI BOOL k32_CreateDirectoryW(const WCHAR *name, void *sa);
WINAPI BOOL k32_RemoveDirectoryW(const WCHAR *name);
WINAPI BOOL k32_DeleteFileW(const WCHAR *name);
WINAPI BOOL k32_MoveFileExW(const WCHAR *from, const WCHAR *to, DWORD flags);
WINAPI DWORD k32_GetCurrentDirectoryW(DWORD cap, WCHAR *buf);
WINAPI BOOL k32_SetCurrentDirectoryW(const WCHAR *name);
WINAPI DWORD k32_GetFullPathNameW(const WCHAR *name, DWORD cap, WCHAR *buf, WCHAR **file_part);
WINAPI DWORD k32_GetTempPathW(DWORD cap, WCHAR *buf);
WINAPI BOOL k32_SetFileTime(HANDLE h, const int64_t *c, const int64_t *a, const int64_t *m);

#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_ATTRIBUTE_READONLY 0x1
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_FLAG_DELETE_ON_CLOSE 0x04000000
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000
#define INVALID_ATTRS 0xffffffffu

/* ---- the descriptor table ---- */

#define NFD 2048
#define F_OPEN 1
#define F_TEXT 2
#define F_APPEND 4
#define F_DEV 8
#define F_PIPE 16
#define F_EOF 32            /* a Ctrl+Z was read in text mode */

struct fdent {
    HANDLE h;
    int flags;
    int enc;                /* 0, W_O_U16TEXT, W_O_U8TEXT or W_O_WTEXT */
    int peek;               /* a byte read ahead after a CR, or -1 */
    unsigned char carry[4]; /* the start of a UTF-8 character cut off by a read */
    int ncarry;
};

static struct fdent fds[NFD];
static pthread_mutex_t fd_lock = CRT_RECURSIVE_MUTEX;
static int fd_ready;
W64_DATA int crt__fmode;          /* _fmode */
int crt_fmode;
static int umask_val = 0;

static void kind_of(struct fdent *e)
{
    DWORD t = k32_GetFileType(e->h);
    e->flags &= ~(F_DEV | F_PIPE);
    if (t == 2) e->flags |= F_DEV;
    else if (t == 3) e->flags |= F_PIPE;
}

static void fd_init(void)
{
    if (fd_ready) return;
    pthread_mutex_lock(&fd_lock);
    if (!fd_ready) {
        for (int i = 0; i < 3; i++) {
            HANDLE h = h_std(i);
            if (!h) continue;
            fds[i] = (struct fdent){.h = h, .flags = F_OPEN | F_TEXT, .peek = -1};
            kind_of(&fds[i]);
        }
        fd_ready = 1;
    }
    pthread_mutex_unlock(&fd_lock);
}

static struct fdent *ent(int fd)
{
    fd_init();
    if (fd < 0 || fd >= NFD || !(fds[fd].flags & F_OPEN)) {
        crt_set_errno(W_EBADF);
        return NULL;
    }
    return &fds[fd];
}

static int text_default(void)
{
    return !((crt_fmode | crt__fmode) & W_O_BINARY);
}

int crt_fd_open_handle(HANDLE h, int oflag)
{
    fd_init();
    pthread_mutex_lock(&fd_lock);
    int fd = -1;
    for (int i = 3; i < NFD; i++)
        if (!(fds[i].flags & F_OPEN)) {
            fd = i;
            break;
        }
    if (fd < 0) {
        pthread_mutex_unlock(&fd_lock);
        crt_set_errno(W_EMFILE);
        return -1;
    }
    struct fdent *e = &fds[fd];
    *e = (struct fdent){.h = h, .flags = F_OPEN, .peek = -1};
    if (oflag & W_O_APPEND) e->flags |= F_APPEND;
    if (oflag & (W_O_U16TEXT | W_O_U8TEXT | W_O_WTEXT)) {
        e->flags |= F_TEXT;
        e->enc = oflag & (W_O_U16TEXT | W_O_U8TEXT | W_O_WTEXT);
    } else if (oflag & W_O_TEXT || (!(oflag & W_O_BINARY) && text_default())) {
        e->flags |= F_TEXT;
    }
    kind_of(e);
    pthread_mutex_unlock(&fd_lock);
    return fd;
}

HANDLE crt_fd_handle(int fd)
{
    struct fdent *e = ent(fd);
    return e ? e->h : INVALID_HANDLE_VALUE;
}

int crt_fd_is_device(int fd)
{
    struct fdent *e = ent(fd);
    return e && (e->flags & F_DEV);
}

int crt_fd_is_text(int fd)
{
    struct fdent *e = ent(fd);
    return e && (e->flags & F_TEXT);
}

int crt_fd_wide(int fd)
{
    struct fdent *e = ent(fd);
    return e ? e->enc : 0;
}

/* ---- reading ---- */

static long raw_read(struct fdent *e, void *buf, size_t n)
{
    if (e->peek >= 0 && n) {
        *(char *)buf = e->peek;
        e->peek = -1;
        return 1;
    }
    DWORD got = 0;
    if (!k32_ReadFile(e->h, buf, n, &got, NULL)) {
        DWORD err = k32_GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_HANDLE_EOF) return 0;
        crt_dosmaperr(err);
        return -1;
    }
    return got;
}

/* CR LF -> LF on bytes; a lone CR at the end looks one byte ahead */
static long crlf_bytes(struct fdent *e, char *buf, long n)
{
    long o = 0;
    for (long i = 0; i < n; i++) {
        char c = buf[i];
        if (c == 0x1a && !(e->flags & F_DEV)) {
            e->flags |= F_EOF;
            break;
        }
        if (c == '\r') {
            if (i + 1 < n) {
                if (buf[i + 1] == '\n') continue;
            } else {
                char next;
                long r = raw_read(e, &next, 1);
                if (r == 1) {
                    if (next == '\n') c = '\n';
                    else e->peek = (unsigned char)next;
                }
            }
        }
        buf[o++] = c;
    }
    return o;
}

static long crlf_units(WCHAR *w, long n)
{
    long o = 0;
    for (long i = 0; i < n; i++) {
        if (w[i] == '\r' && i + 1 < n && w[i + 1] == '\n') continue;
        w[o++] = w[i];
    }
    return o;
}

int crt_read(int fd, void *buf, unsigned n)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    if (!buf && n) return crt_inval(W_EINVAL), -1;
    if (!n) return 0;
    if (!(e->flags & F_TEXT)) {
        long r = raw_read(e, buf, n);
        return (int)r;
    }
    if (e->flags & F_EOF) return 0;
    if (e->enc && (e->enc == W_O_U8TEXT || (e->flags & F_DEV))) {
        /* UTF-8 underneath, UTF-16 for the program */
        if (n < 2) return crt_inval(W_EINVAL), -1;
        size_t want = n / 2;
        char *tmp = malloc(want + 4);
        memcpy(tmp, e->carry, e->ncarry);
        long r;
        long total;
        WCHAR *w = buf;
        long units = 0;
        do {
            r = raw_read(e, tmp + e->ncarry, want - (want > 4 ? 4 : 0) ? want - (want > 4 ? 4 : 0) : 1);
            if (r < 0) {
                free(tmp);
                return -1;
            }
            total = e->ncarry + r;
            /* hold back a cut-off character */
            long keep = 0;
            for (long k = total - 1; k >= 0 && k >= total - 3; k--) {
                unsigned char c = tmp[k];
                if ((c & 0xc0) == 0x80) continue;
                int need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
                if (total - k < need) keep = total - k;
                break;
            }
            if (r == 0) keep = 0;
            units = utf8_to_utf16(tmp, total - keep, w, want, NULL);
            memcpy(e->carry, tmp + total - keep, keep);
            e->ncarry = keep;
        } while (units == 0 && r > 0);
        free(tmp);
        units = crlf_units(w, units);
        return (int)(units * 2);
    }
    if (e->enc) {
        long r = raw_read(e, buf, n & ~1u);
        if (r <= 0) return (int)r;
        return (int)(crlf_units(buf, r / 2) * 2);
    }
    for (;;) {
        long r = raw_read(e, buf, n);
        if (r <= 0) return (int)r;
        long o = crlf_bytes(e, buf, r);
        if (o > 0 || (e->flags & F_EOF)) return (int)o;
    }
}

/* ---- writing ---- */

static int raw_write(struct fdent *e, const void *buf, size_t n)
{
    if (e->flags & F_APPEND) k32_SetFilePointerEx(e->h, 0, NULL, 2);
    const char *p = buf;
    while (n) {
        DWORD put = 0;
        DWORD chunk = n > 0x40000000 ? 0x40000000 : n;
        if (!k32_WriteFile(e->h, p, chunk, &put, NULL)) {
            DWORD err = k32_GetLastError();
            if (err == ERROR_NO_DATA || err == ERROR_BROKEN_PIPE) crt_set_errno(W_EPIPE);
            else crt_dosmaperr(err);
            return -1;
        }
        if (!put) {
            crt_set_errno(W_ENOSPC);
            return -1;
        }
        p += put;
        n -= put;
    }
    return 0;
}

int crt_write(int fd, const void *buf, unsigned n)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    if (!n) return 0;
    if (!buf) return crt_inval(W_EINVAL), -1;
    if (!(e->flags & F_TEXT)) return raw_write(e, buf, n) < 0 ? -1 : (int)n;
    if (e->enc) {
        if (n & 1) return crt_inval(W_EINVAL), -1;
        const WCHAR *w = buf;
        size_t units = n / 2;
        if (e->enc == W_O_U8TEXT || (e->flags & F_DEV)) {
            /* to UTF-8, LF -> CR LF */
            size_t cap = units * 4 + units + 4;
            char *out = malloc(cap), *o = out;
            size_t start = 0;
            for (size_t i = 0; i <= units; i++) {
                if (i == units || w[i] == '\n') {
                    o += utf16_to_utf8(w + start, i - start, o, cap - (o - out), NULL);
                    if (i < units) {
                        *o++ = '\r';
                        *o++ = '\n';
                    }
                    start = i + 1;
                }
            }
            int r = raw_write(e, out, o - out);
            free(out);
            return r < 0 ? -1 : (int)n;
        }
        WCHAR *out = malloc(units * 4 + 2), *o = out;
        for (size_t i = 0; i < units; i++) {
            if (w[i] == '\n') *o++ = '\r';
            *o++ = w[i];
        }
        int r = raw_write(e, out, (o - out) * 2);
        free(out);
        return r < 0 ? -1 : (int)n;
    }
    /* LF -> CR LF, in pieces */
    const char *p = buf;
    char tmp[4096];
    size_t k = 0;
    for (unsigned i = 0; i < n; i++) {
        if (k + 2 > sizeof tmp) {
            if (raw_write(e, tmp, k) < 0) return -1;
            k = 0;
        }
        if (p[i] == '\n') tmp[k++] = '\r';
        tmp[k++] = p[i];
    }
    if (k && raw_write(e, tmp, k) < 0) return -1;
    return (int)n;
}

int64_t crt_lseek64(int fd, int64_t off, int whence)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    if (whence < 0 || whence > 2) return crt_inval(W_EINVAL), -1;
    if (e->flags & (F_DEV | F_PIPE)) {
        crt_set_errno(W_ESPIPE);
        return -1;
    }
    if (whence == 1 && e->peek >= 0) off -= 1;
    int64_t pos;
    if (!k32_SetFilePointerEx(e->h, off, &pos, whence)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    e->peek = -1;
    e->flags &= ~F_EOF;
    e->ncarry = 0;
    return pos;
}

int crt_close(int fd)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    pthread_mutex_lock(&fd_lock);
    HANDLE h = e->h;
    e->flags = 0;
    e->h = NULL;
    pthread_mutex_unlock(&fd_lock);
    if (!k32_CloseHandle(h)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    return 0;
}

/* ---- opening ---- */

static int open_w(const WCHAR *path, int oflag, int shflag, int pmode)
{
    if (!path) return crt_inval(W_EINVAL), -1;
    DWORD access;
    switch (oflag & 3) {
    case W_O_RDONLY: access = GENERIC_READ; break;
    case W_O_WRONLY: access = GENERIC_WRITE; break;
    case W_O_RDWR: access = GENERIC_READ | GENERIC_WRITE; break;
    default: return crt_inval(W_EINVAL), -1;
    }
    DWORD disp;
    if (oflag & W_O_CREAT) {
        if (oflag & W_O_EXCL) disp = 1;             /* CREATE_NEW */
        else if (oflag & W_O_TRUNC) disp = 2;       /* CREATE_ALWAYS */
        else disp = 4;                              /* OPEN_ALWAYS */
    } else {
        disp = oflag & W_O_TRUNC ? 5 : 3;           /* TRUNCATE_EXISTING, OPEN_EXISTING */
    }
    DWORD attrs = FILE_ATTRIBUTE_NORMAL;
    if ((oflag & W_O_CREAT) && !((pmode & ~umask_val) & 0x80)) attrs = FILE_ATTRIBUTE_READONLY;
    if (oflag & W_O_TEMPORARY) attrs |= FILE_FLAG_DELETE_ON_CLOSE;
    DWORD share = 3;        /* read | write, whatever _SH_ says: Ditto doesn't lock */
    (void)shflag;
    HANDLE h = k32_CreateFileW(path, access, share, NULL, disp, attrs, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    int fd = crt_fd_open_handle(h, oflag);
    if (fd < 0) {
        k32_CloseHandle(h);
        return -1;
    }
    /* a file opened for reading in a Unicode mode skips its byte order mark */
    struct fdent *e = &fds[fd];
    if (e->enc && !(oflag & 3) && !(e->flags & (F_DEV | F_PIPE))) {
        unsigned char bom[3];
        long r = raw_read(e, bom, e->enc == W_O_U8TEXT ? 3 : 2);
        int skip = e->enc == W_O_U8TEXT ? (r == 3 && bom[0] == 0xef && bom[1] == 0xbb && bom[2] == 0xbf)
                                        : (r == 2 && bom[0] == 0xff && bom[1] == 0xfe);
        if (!skip) crt_lseek64(fd, 0, 0);
        else if (e->enc == W_O_WTEXT) e->enc = W_O_U16TEXT;
    }
    return fd;
}

int crt_open_utf8(const char *path, int oflag, int pmode)
{
    if (!path) return crt_inval(W_EINVAL), -1;
    WCHAR *w = crt_wcsdup_utf8(path);
    int fd = open_w(w, oflag, 0, pmode);
    free(w);
    return fd;
}

WINAPI int crt__open(const char *path, int oflag, ...)
{
    MS_VA_START(ap, oflag);
    int pmode = oflag & W_O_CREAT ? (int)va_u64(&ap) : 0;
    MS_VA_END(ap);
    return crt_open_utf8(path, oflag, pmode);
}

WINAPI int crt__wopen(const WCHAR *path, int oflag, ...)
{
    MS_VA_START(ap, oflag);
    int pmode = oflag & W_O_CREAT ? (int)va_u64(&ap) : 0;
    MS_VA_END(ap);
    return open_w(path, oflag, 0, pmode);
}

WINAPI int crt__sopen(const char *path, int oflag, int shflag, ...)
{
    MS_VA_START(ap, shflag);
    int pmode = oflag & W_O_CREAT ? (int)va_u64(&ap) : 0;
    MS_VA_END(ap);
    return crt_open_utf8(path, oflag, pmode);
}

WINAPI int crt__wsopen(const WCHAR *path, int oflag, int shflag, ...)
{
    MS_VA_START(ap, shflag);
    int pmode = oflag & W_O_CREAT ? (int)va_u64(&ap) : 0;
    MS_VA_END(ap);
    return open_w(path, oflag, shflag, pmode);
}

WINAPI int crt__sopen_s(int *pfd, const char *path, int oflag, int shflag, int pmode)
{
    if (!pfd) return crt_inval(W_EINVAL);
    *pfd = crt_open_utf8(path, oflag, pmode);
    return *pfd < 0 ? *crt_errno_ptr() : 0;
}

WINAPI int crt__wsopen_s(int *pfd, const WCHAR *path, int oflag, int shflag, int pmode)
{
    if (!pfd) return crt_inval(W_EINVAL);
    *pfd = open_w(path, oflag, shflag, pmode);
    return *pfd < 0 ? *crt_errno_ptr() : 0;
}

WINAPI int crt__sopen_dispatch(const char *path, int oflag, int shflag, int pmode, int *pfd, int secure)
{
    return crt__sopen_s(pfd, path, oflag, shflag, pmode);
}

WINAPI int crt__wsopen_dispatch(const WCHAR *path, int oflag, int shflag, int pmode, int *pfd, int secure)
{
    return crt__wsopen_s(pfd, path, oflag, shflag, pmode);
}

WINAPI int crt__creat(const char *path, int pmode)
{
    return crt_open_utf8(path, W_O_CREAT | W_O_TRUNC | W_O_RDWR, pmode);
}

WINAPI int crt__wcreat(const WCHAR *path, int pmode)
{
    return open_w(path, W_O_CREAT | W_O_TRUNC | W_O_RDWR, 0, pmode);
}

WINAPI int crt__read(int fd, void *buf, unsigned n)
{
    return crt_read(fd, buf, n);
}

WINAPI int crt__write(int fd, const void *buf, unsigned n)
{
    return crt_write(fd, buf, n);
}

WINAPI int crt__close(int fd)
{
    return crt_close(fd);
}

WINAPI long crt__lseek(int fd, long off, int whence)
{
    int64_t r = crt_lseek64(fd, off, whence);
    if (r > 0x7fffffff) {
        crt_set_errno(W_EINVAL);
        return -1;
    }
    return (long)r;
}

WINAPI int64_t crt__lseeki64(int fd, int64_t off, int whence)
{
    return crt_lseek64(fd, off, whence);
}

WINAPI long crt__tell(int fd)
{
    return crt__lseek(fd, 0, 1);
}

WINAPI int64_t crt__telli64(int fd)
{
    return crt_lseek64(fd, 0, 1);
}

WINAPI int64_t crt__filelengthi64(int fd)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    int64_t size;
    if (!k32_GetFileSizeEx(e->h, &size)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    return size;
}

WINAPI long crt__filelength(int fd)
{
    int64_t s = crt__filelengthi64(fd);
    return s > 0x7fffffff ? -1 : (long)s;
}

WINAPI int crt__eof(int fd)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    if (e->peek >= 0) return 0;
    int64_t pos = crt_lseek64(fd, 0, 1), len = crt__filelengthi64(fd);
    if (pos < 0 || len < 0) return -1;
    return pos >= len;
}

WINAPI int crt__chsize_s(int fd, int64_t size)
{
    struct fdent *e = ent(fd);
    if (!e) return W_EBADF;
    int64_t pos;
    if (!k32_SetFilePointerEx(e->h, 0, &pos, 1) || !k32_SetFilePointerEx(e->h, size, NULL, 0) ||
        !k32_SetEndOfFile(e->h)) {
        crt_dosmaperr(k32_GetLastError());
        return *crt_errno_ptr();
    }
    k32_SetFilePointerEx(e->h, pos, NULL, 0);
    return 0;
}

WINAPI int crt__chsize(int fd, long size)
{
    return crt__chsize_s(fd, size) ? -1 : 0;
}

WINAPI int crt__commit(int fd)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    if (!k32_FlushFileBuffers(e->h) && !(e->flags & (F_DEV | F_PIPE))) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    return 0;
}

WINAPI int crt__locking(int fd, int mode, long n)
{
    return ent(fd) ? 0 : -1;        /* Ditto doesn't lock ranges of files */
}

WINAPI int crt__isatty(int fd)
{
    return crt_fd_is_device(fd) ? 1 : 0;
}

WINAPI intptr_t crt__get_osfhandle(int fd)
{
    struct fdent *e = ent(fd);
    return e ? (intptr_t)e->h : -1;
}

WINAPI int crt__open_osfhandle(intptr_t h, int flags)
{
    if (!h || h == -1) {
        crt_set_errno(W_EBADF);
        return -1;
    }
    return crt_fd_open_handle((HANDLE)h, flags);
}

WINAPI int crt__setmode(int fd, int mode)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    int old = !(e->flags & F_TEXT) ? W_O_BINARY : e->enc ? e->enc : W_O_TEXT;
    switch (mode) {
    case W_O_BINARY:
        e->flags &= ~F_TEXT;
        e->enc = 0;
        break;
    case W_O_TEXT:
        e->flags |= F_TEXT;
        e->enc = 0;
        break;
    case W_O_U16TEXT: case W_O_U8TEXT: case W_O_WTEXT:
        e->flags |= F_TEXT;
        e->enc = mode;
        break;
    default:
        return crt_inval(W_EINVAL), -1;
    }
    return old;
}

static int dup_into(int fd, int target)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    HANDLE h;
    if (!k32_DuplicateHandle(PSEUDO_PROCESS, e->h, PSEUDO_PROCESS, &h, 0, TRUE, 2 /* DUPLICATE_SAME_ACCESS */)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    if (target < 0) {
        int n = crt_fd_open_handle(h, W_O_BINARY);
        if (n < 0) {
            k32_CloseHandle(h);
            return -1;
        }
        fds[n].flags = (fds[n].flags & ~F_TEXT) | (e->flags & (F_TEXT | F_APPEND));
        fds[n].enc = e->enc;
        return n;
    }
    pthread_mutex_lock(&fd_lock);
    struct fdent saved = *e;
    if (fds[target].flags & F_OPEN) k32_CloseHandle(fds[target].h);
    if (target <= 2) {
        /* the standard descriptors are the process's: a program it starts gets them */
        int ufd = h_fd(h);
        if (ufd >= 0 && ufd != target && dup2(ufd, target) == target) {
            k32_CloseHandle(h);
            h = h_std(target) ? h_std(target) : h;
            if (!h_std(target)) h_set_std(target, h);
        }
        k32_SetStdHandle(target == 0 ? (DWORD)-10 : target == 1 ? (DWORD)-11 : (DWORD)-12, h);
    }
    fds[target] = saved;
    fds[target].h = h;
    fds[target].peek = -1;
    fds[target].ncarry = 0;
    kind_of(&fds[target]);
    pthread_mutex_unlock(&fd_lock);
    return 0;
}

WINAPI int crt__dup(int fd)
{
    return dup_into(fd, -1);
}

WINAPI int crt__dup2(int fd, int target)
{
    if (target < 0 || target >= NFD) {
        crt_set_errno(W_EBADF);
        return -1;
    }
    if (fd == target) return ent(fd) ? 0 : -1;
    return dup_into(fd, target);
}

WINAPI int crt__pipe(int *pfds, unsigned size, int mode)
{
    if (!pfds) return crt_inval(W_EINVAL), -1;
    HANDLE r, w;
    if (!k32_CreatePipe(&r, &w, NULL, size)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    pfds[0] = crt_fd_open_handle(r, mode);
    pfds[1] = crt_fd_open_handle(w, mode);
    return 0;
}

WINAPI int crt__umask(int mask)
{
    int old = umask_val;
    umask_val = mask;
    return old;
}

WINAPI int crt__umask_s(int mask, int *old)
{
    if (!old) return crt_inval(W_EINVAL);
    *old = crt__umask(mask);
    return 0;
}

WINAPI int *crt___p__fmode(void)
{
    return &crt__fmode;
}

WINAPI int crt__set_fmode(int mode)
{
    if (mode != W_O_TEXT && mode != W_O_BINARY && mode != W_O_WTEXT) return crt_inval(W_EINVAL);
    crt__fmode = crt_fmode = mode;
    return 0;
}

WINAPI int crt__get_fmode(int *mode)
{
    if (!mode) return crt_inval(W_EINVAL);
    *mode = crt__fmode ? crt__fmode : crt_fmode;
    return 0;
}

/* ---- the console (conio.h) ---- */

static int con_raw(int on)
{
    static struct termios saved;
    static int have;
    if (on) {
        if (tcgetattr(0, &saved) < 0) return -1;
        have = 1;
        struct termios t = saved;
        t.c_lflag &= ~(ICANON | ECHO);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        return tcsetattr(0, TCSANOW, &t);
    }
    if (have) tcsetattr(0, TCSANOW, &saved);
    return 0;
}

static int ungot_key = -1;

/* one key, without echo; arrows and the like come as 0xE0 then a code */
static int pending_ext = -1;

static int read_key(void)
{
    if (ungot_key >= 0) {
        int k = ungot_key;
        ungot_key = -1;
        return k;
    }
    if (pending_ext >= 0) {
        int k = pending_ext;
        pending_ext = -1;
        return k;
    }
    con_raw(1);
    unsigned char c = 0;
    long r = read(0, &c, 1);
    if (r == 1 && c == 0x1b) {
        struct pollfd p = {.fd = 0, .events = POLLIN};
        unsigned char s[3];
        if (poll(&p, 1, 30) > 0 && read(0, s, 1) == 1 && s[0] == '[' && read(0, s + 1, 1) == 1) {
            int code = -1;
            switch (s[1]) {
            case 'A': code = 0x48; break;   /* up */
            case 'B': code = 0x50; break;   /* down */
            case 'C': code = 0x4d; break;   /* right */
            case 'D': code = 0x4b; break;   /* left */
            case 'H': code = 0x47; break;   /* home */
            case 'F': code = 0x4f; break;   /* end */
            default:
                if (s[1] >= '1' && s[1] <= '6' && read(0, s + 2, 1) == 1 && s[2] == '~')
                    code = (int[]){0, 0x47, 0x52, 0x53, 0x4f, 0x49, 0x51}[s[1] - '0'];
            }
            if (code >= 0) {
                pending_ext = code;
                con_raw(0);
                return 0xe0;
            }
        }
    }
    con_raw(0);
    if (r != 1) return -1;
    if (c == '\n') c = '\r';        /* Enter is CR on Windows' console */
    if (c == 0x7f) c = 8;           /* Backspace */
    return c;
}

WINAPI int crt__getch(void)
{
    return read_key();
}

WINAPI int crt__getch_nolock(void)
{
    return read_key();
}

WINAPI int crt__getwch(void)
{
    int c = read_key();
    if (c < 0x80 || c == 0xe0) return c;
    /* the rest of a UTF-8 character */
    unsigned char b[4] = {c};
    int need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
    con_raw(1);
    for (int i = 1; i < need; i++)
        if (read(0, b + i, 1) != 1) break;
    con_raw(0);
    WCHAR w[2];
    return utf8_to_utf16((char *)b, need, w, 2, NULL) ? w[0] : 0xfffd;
}

WINAPI int crt__putch(int c)
{
    char ch = c;
    return write(1, &ch, 1) == 1 ? (c & 0xff) : -1;
}

WINAPI int crt__putch_nolock(int c)
{
    return crt__putch(c);
}

WINAPI int crt__getche(void)
{
    int c = read_key();
    if (c >= 0 && c != 0xe0) crt__putch(c);
    return c;
}

WINAPI WCHAR crt__putwch(WCHAR c)
{
    char b[4];
    size_t n = utf16_to_utf8(&c, 1, b, 4, NULL);
    return write(1, b, n) == (long)n ? c : 0xffff;
}

WINAPI int crt__ungetch(int c)
{
    if (ungot_key >= 0) return -1;
    ungot_key = c;
    return c;
}

WINAPI int crt__kbhit(void)
{
    if (ungot_key >= 0 || pending_ext >= 0) return 1;
    con_raw(1);
    struct pollfd p = {.fd = 0, .events = POLLIN};
    int r = poll(&p, 1, 0) > 0;
    con_raw(0);
    return r;
}

WINAPI int crt__cputs(const char *s)
{
    size_t n = strlen(s);
    return write(1, s, n) == (long)n ? 0 : -1;
}

WINAPI int crt__cputws(const WCHAR *s)
{
    char *u = crt_utf8_dup(s);
    int r = crt__cputs(u);
    free(u);
    return r;
}

WINAPI int crt__cprintf(const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    struct obuf o = {0};
    long r = crt_format(&o, fmt, &ap, PF_MSVCRT);
    MS_VA_END(ap);
    if (r > 0 && write(1, o.data, r) != r) r = -1;
    obuf_free(&o);
    return (int)r;
}

/* ---- names of files ---- */

static WCHAR *wdup_or_inval(const char *s)
{
    if (!s) {
        crt_inval(W_EINVAL);
        return NULL;
    }
    return crt_wcsdup_utf8(s);
}

/* run a wide-path function on a UTF-8 path */
#define VIA_W(fn, path, ...)                \
    ({                                      \
        WCHAR *w_ = wdup_or_inval(path);    \
        int r_ = w_ ? fn(w_, ##__VA_ARGS__) : -1; \
        free(w_);                           \
        r_;                                 \
    })

WINAPI int crt__waccess(const WCHAR *path, int mode)
{
    if (!path || (mode & ~6)) return crt_inval(W_EINVAL), -1;
    DWORD a = k32_GetFileAttributesW(path);
    if (a == INVALID_ATTRS) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY) && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        crt_set_errno(W_EACCES);
        return -1;
    }
    return 0;
}

WINAPI int crt__access(const char *path, int mode)
{
    return VIA_W(crt__waccess, path, mode);
}

WINAPI int crt__access_s(const char *path, int mode)
{
    return crt__access(path, mode) ? *crt_errno_ptr() : 0;
}

WINAPI int crt__waccess_s(const WCHAR *path, int mode)
{
    return crt__waccess(path, mode) ? *crt_errno_ptr() : 0;
}

WINAPI int crt__wchmod(const WCHAR *path, int mode)
{
    DWORD a = k32_GetFileAttributesW(path);
    if (a == INVALID_ATTRS) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    a = mode & 0x80 ? a & ~FILE_ATTRIBUTE_READONLY : a | FILE_ATTRIBUTE_READONLY;
    if (!k32_SetFileAttributesW(path, a)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    return 0;
}

WINAPI int crt__chmod(const char *path, int mode)
{
    return VIA_W(crt__wchmod, path, mode);
}

static int ok_or_errno(BOOL ok)
{
    if (ok) return 0;
    crt_dosmaperr(k32_GetLastError());
    return -1;
}

WINAPI int crt__wmkdir(const WCHAR *path)
{
    return ok_or_errno(k32_CreateDirectoryW(path, NULL));
}

WINAPI int crt__mkdir(const char *path)
{
    return VIA_W(crt__wmkdir, path);
}

WINAPI int crt__wrmdir(const WCHAR *path)
{
    return ok_or_errno(k32_RemoveDirectoryW(path));
}

WINAPI int crt__rmdir(const char *path)
{
    return VIA_W(crt__wrmdir, path);
}

WINAPI int crt__wunlink(const WCHAR *path)
{
    return ok_or_errno(k32_DeleteFileW(path));
}

WINAPI int crt__unlink(const char *path)
{
    return VIA_W(crt__wunlink, path);
}

WINAPI int crt_remove(const char *path)
{
    return crt__unlink(path);
}

WINAPI int crt__wremove(const WCHAR *path)
{
    return crt__wunlink(path);
}

WINAPI int crt__wrename(const WCHAR *from, const WCHAR *to)
{
    if (!from || !to) return crt_inval(W_EINVAL), -1;
    /* Windows' rename doesn't replace an existing file */
    return ok_or_errno(k32_MoveFileExW(from, to, 2 /* MOVEFILE_COPY_ALLOWED */));
}

WINAPI int crt_rename(const char *from, const char *to)
{
    if (!from || !to) return crt_inval(W_EINVAL), -1;
    WCHAR *a = crt_wcsdup_utf8(from), *b = crt_wcsdup_utf8(to);
    int r = crt__wrename(a, b);
    free(a);
    free(b);
    return r;
}

WINAPI int crt__wchdir(const WCHAR *path)
{
    if (!path) return crt_inval(W_EINVAL), -1;
    return ok_or_errno(k32_SetCurrentDirectoryW(path));
}

WINAPI int crt__chdir(const char *path)
{
    return VIA_W(crt__wchdir, path);
}

WINAPI WCHAR *crt__wgetcwd(WCHAR *buf, int n)
{
    DWORD need = k32_GetCurrentDirectoryW(0, NULL);
    if (!need) {
        crt_dosmaperr(k32_GetLastError());
        return NULL;
    }
    if (!buf) {
        if (n < (int)need) n = need;
        buf = malloc(n * 2);
        if (!buf) {
            crt_set_errno(W_ENOMEM);
            return NULL;
        }
    } else if (n < (int)need) {
        crt_set_errno(W_ERANGE);
        return NULL;
    }
    k32_GetCurrentDirectoryW(n, buf);
    return buf;
}

WINAPI char *crt__getcwd(char *buf, int n)
{
    WCHAR *w = crt__wgetcwd(NULL, 0);
    if (!w) return NULL;
    char *u = crt_utf8_dup(w);
    free(w);
    size_t len = strlen(u) + 1;
    if (!buf) {
        if ((size_t)n < len) return u;
        buf = malloc(n);
        memcpy(buf, u, len);
        free(u);
        return buf;
    }
    if ((size_t)n < len) {
        free(u);
        crt_set_errno(W_ERANGE);
        return NULL;
    }
    memcpy(buf, u, len);
    free(u);
    return buf;
}

WINAPI char *crt__getdcwd(int drive, char *buf, int n)
{
    return crt__getcwd(buf, n);
}

WINAPI WCHAR *crt__wgetdcwd(int drive, WCHAR *buf, int n)
{
    return crt__wgetcwd(buf, n);
}

WINAPI int crt__getdrive(void)
{
    WCHAR b[4096];
    if (!k32_GetCurrentDirectoryW(4096, b)) return 0;
    WCHAR c = b[0] & ~0x20;
    return c >= 'A' && c <= 'Z' && b[1] == ':' ? c - 'A' + 1 : 0;
}

WINAPI int crt__chdrive(int drive)
{
    if (drive < 1 || drive > 26) return crt_inval(W_EACCES), -1;
    WCHAR p[4] = {(WCHAR)('A' + drive - 1), ':', '\\', 0};
    return crt__wchdir(p);
}

WINAPI unsigned long crt__getdrives(void)
{
    unsigned long m = 1 << 2;       /* C: */
    for (int d = 3; d < 26; d++) {
        char path[16];
        snprintf(path, sizeof path, "/mnt/%c", 'a' + d);
        if (access(path, F_OK) == 0) m |= 1ul << d;
    }
    return m;
}

WINAPI WCHAR *crt__wfullpath(WCHAR *buf, const WCHAR *rel, size_t n)
{
    if (!rel || !*rel) return crt__wgetcwd(buf, (int)n);
    DWORD need = k32_GetFullPathNameW(rel, 0, NULL, NULL);
    if (!need) {
        crt_dosmaperr(k32_GetLastError());
        return NULL;
    }
    if (!buf) {
        buf = malloc(need * 2);
        n = need;
    } else if (n < need) {
        crt_set_errno(W_ERANGE);
        return NULL;
    }
    k32_GetFullPathNameW(rel, n, buf, NULL);
    return buf;
}

WINAPI char *crt__fullpath(char *buf, const char *rel, size_t n)
{
    WCHAR *wr = rel ? crt_wcsdup_utf8(rel) : NULL;
    WCHAR *w = crt__wfullpath(NULL, wr, 0);
    free(wr);
    if (!w) return NULL;
    char *u = crt_utf8_dup(w);
    free(w);
    if (!buf) return u;
    if (strlen(u) + 1 > n) {
        free(u);
        crt_set_errno(W_ERANGE);
        return NULL;
    }
    strcpy(buf, u);
    free(u);
    return buf;
}

/* _splitpath: drive, directory, name and extension, by Windows' rules */
#define SPLIT_IMPL(T, NAME, LEN)                                                                \
    static int NAME(const T *path, T *drive, size_t dn, T *dir, size_t dirn, T *fname, size_t fn, \
                    T *ext, size_t en)                                                          \
    {                                                                                           \
        if (!path) return W_EINVAL;                                                             \
        const T *p = path;                                                                      \
        size_t len = LEN(path);                                                                 \
        const T *dstart = p;                                                                    \
        if (len >= 2 && p[1] == ':') {                                                          \
            if (drive) {                                                                        \
                if (dn < 3) return W_ERANGE;                                                    \
                drive[0] = p[0], drive[1] = ':', drive[2] = 0;                                  \
            }                                                                                   \
            dstart = p + 2;                                                                     \
        } else if (drive) {                                                                     \
            if (!dn) return W_ERANGE;                                                           \
            drive[0] = 0;                                                                       \
        }                                                                                       \
        const T *last = NULL, *dot = NULL, *q;                                                  \
        for (q = dstart; *q; q++) {                                                             \
            if (*q == '\\' || *q == '/') last = q, dot = NULL;                                  \
            else if (*q == '.') dot = q;                                                        \
        }                                                                                       \
        const T *nstart = last ? last + 1 : dstart;                                             \
        if (!dot) dot = q;                                                                      \
        size_t k;                                                                               \
        if (dir) {                                                                              \
            k = nstart - dstart;                                                                \
            if (k + 1 > dirn) return W_ERANGE;                                                  \
            for (size_t i = 0; i < k; i++) dir[i] = dstart[i];                                  \
            dir[k] = 0;                                                                         \
        }                                                                                       \
        if (fname) {                                                                            \
            k = dot - nstart;                                                                   \
            if (k + 1 > fn) return W_ERANGE;                                                    \
            for (size_t i = 0; i < k; i++) fname[i] = nstart[i];                                \
            fname[k] = 0;                                                                       \
        }                                                                                       \
        if (ext) {                                                                              \
            k = q - dot;                                                                        \
            if (k + 1 > en) return W_ERANGE;                                                    \
            for (size_t i = 0; i < k; i++) ext[i] = dot[i];                                     \
            ext[k] = 0;                                                                         \
        }                                                                                       \
        return 0;                                                                               \
    }
SPLIT_IMPL(char, split_a, strlen)
SPLIT_IMPL(WCHAR, split_w, crt_wlen)

WINAPI void crt__splitpath(const char *p, char *d, char *dir, char *f, char *e)
{
    if (split_a(p, d, 3, dir, 256, f, 256, e, 256)) crt_inval(W_EINVAL);
}

WINAPI int crt__splitpath_s(const char *p, char *d, size_t dn, char *dir, size_t dirn, char *f, size_t fn, char *e,
                            size_t en)
{
    int r = split_a(p, d, dn, dir, dirn, f, fn, e, en);
    return r ? crt_inval(r) : 0;
}

WINAPI void crt__wsplitpath(const WCHAR *p, WCHAR *d, WCHAR *dir, WCHAR *f, WCHAR *e)
{
    if (split_w(p, d, 3, dir, 256, f, 256, e, 256)) crt_inval(W_EINVAL);
}

WINAPI int crt__wsplitpath_s(const WCHAR *p, WCHAR *d, size_t dn, WCHAR *dir, size_t dirn, WCHAR *f, size_t fn,
                             WCHAR *e, size_t en)
{
    int r = split_w(p, d, dn, dir, dirn, f, fn, e, en);
    return r ? crt_inval(r) : 0;
}

#define MAKE_IMPL(T, NAME, LEN)                                                                 \
    static int NAME(T *out, size_t cap, const T *drive, const T *dir, const T *fname, const T *ext) \
    {                                                                                           \
        size_t k = 0;                                                                           \
        _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Waddress\"")           \
        if (!out) return W_EINVAL;                                                              \
        _Pragma("GCC diagnostic pop")                                                           \
        T tmp[4096];                                                                            \
        if (drive && *drive) {                                                                  \
            tmp[k++] = drive[0];                                                                \
            tmp[k++] = ':';                                                                     \
        }                                                                                       \
        if (dir && *dir) {                                                                      \
            for (const T *q = dir; *q && k < 4000; q++) tmp[k++] = *q;                          \
            if (tmp[k - 1] != '\\' && tmp[k - 1] != '/') tmp[k++] = '\\';                       \
        }                                                                                       \
        if (fname)                                                                              \
            for (const T *q = fname; *q && k < 4000; q++) tmp[k++] = *q;                        \
        if (ext && *ext) {                                                                      \
            if (*ext != '.') tmp[k++] = '.';                                                    \
            for (const T *q = ext; *q && k < 4090; q++) tmp[k++] = *q;                          \
        }                                                                                       \
        if (k + 1 > cap) {                                                                      \
            if (cap) out[0] = 0;                                                                \
            return W_ERANGE;                                                                    \
        }                                                                                       \
        for (size_t i = 0; i < k; i++) out[i] = tmp[i];                                         \
        out[k] = 0;                                                                             \
        return 0;                                                                               \
    }
MAKE_IMPL(char, make_a, strlen)
MAKE_IMPL(WCHAR, make_w, crt_wlen)

WINAPI void crt__makepath(char *out, const char *d, const char *dir, const char *f, const char *e)
{
    make_a(out, 260, d, dir, f, e);
}

WINAPI int crt__makepath_s(char *out, size_t cap, const char *d, const char *dir, const char *f, const char *e)
{
    int r = make_a(out, cap, d, dir, f, e);
    return r ? crt_inval(r) : 0;
}

WINAPI void crt__wmakepath(WCHAR *out, const WCHAR *d, const WCHAR *dir, const WCHAR *f, const WCHAR *e)
{
    make_w(out, 260, d, dir, f, e);
}

WINAPI int crt__wmakepath_s(WCHAR *out, size_t cap, const WCHAR *d, const WCHAR *dir, const WCHAR *f, const WCHAR *e)
{
    int r = make_w(out, cap, d, dir, f, e);
    return r ? crt_inval(r) : 0;
}

/* ---- _stat ---- */

static int64_t ft_to_time(const uint32_t ft[2])
{
    uint64_t v = (uint64_t)ft[1] << 32 | ft[0];
    if (v < FILETIME_UNIX_DIFF) return 0;
    return (int64_t)((v - FILETIME_UNIX_DIFF) / 10000000);
}

struct st_info {
    unsigned mode;
    int64_t size, atime, mtime, ctime;
    unsigned dev;
};

static int has_exe_ext(const WCHAR *p)
{
    size_t n = crt_wlen(p);
    if (n < 4 || p[n - 4] != '.') return 0;
    char e[4];
    for (int i = 0; i < 3; i++) e[i] = (char)(p[n - 3 + i] | 0x20);
    e[3] = 0;
    return !strcmp(e, "exe") || !strcmp(e, "com") || !strcmp(e, "bat") || !strcmp(e, "cmd");
}

static unsigned mode_of(DWORD attrs, int exe)
{
    unsigned m;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) m = 0x4000 | 0x100 | 0x80 | 0x40;
    else m = 0x8000 | 0x100 | (attrs & FILE_ATTRIBUTE_READONLY ? 0 : 0x80) | (exe ? 0x40 : 0);
    m |= (m & 0x1c0) >> 3 | (m & 0x1c0) >> 6;
    return m;
}

static int stat_w(const WCHAR *path, struct st_info *st)
{
    if (!path) return crt_inval(W_EINVAL), -1;
    size_t n = crt_wlen(path);
    for (size_t i = 0; i < n; i++)
        if (path[i] == '*' || path[i] == '?') {
            crt_set_errno(W_ENOENT);
            return -1;
        }
    uint8_t data[36];
    if (!k32_GetFileAttributesExW(path, 0, data)) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    DWORD attrs = *(DWORD *)data;
    /* "file\" is no file */
    if (n && (path[n - 1] == '\\' || path[n - 1] == '/') && !(attrs & FILE_ATTRIBUTE_DIRECTORY) &&
        !(n == 3 && path[1] == ':')) {
        crt_set_errno(W_ENOENT);
        return -1;
    }
    uint32_t ft[3][2];
    memcpy(ft, data + 4, 24);
    st->mode = mode_of(attrs, has_exe_ext(path));
    st->size = attrs & FILE_ATTRIBUTE_DIRECTORY ? 0 : (int64_t)(*(DWORD *)(data + 28)) << 32 | *(DWORD *)(data + 32);
    st->ctime = ft_to_time(ft[0]);
    st->atime = ft_to_time(ft[1]);
    st->mtime = ft_to_time(ft[2]);
    WCHAR d = n >= 2 && path[1] == ':' ? (path[0] & ~0x20) : 'A' + crt__getdrive() - 1;
    st->dev = d >= 'A' && d <= 'Z' ? d - 'A' : 2;
    return 0;
}

static int fstat_fd(int fd, struct st_info *st)
{
    struct fdent *e = ent(fd);
    if (!e) return -1;
    memset(st, 0, sizeof *st);
    int ufd = h_fd(e->h);
    struct stat s;
    if (ufd < 0 || fstat(ufd, &s) < 0) {
        st->mode = 0x2000 | 0x1b6;
        st->dev = fd;
        return 0;
    }
    if (S_ISCHR(s.st_mode)) {
        st->mode = 0x2000 | 0x1b6;
        st->dev = fd;
    } else if (S_ISFIFO(s.st_mode) || S_ISSOCK(s.st_mode)) {
        st->mode = 0x1000 | 0x1b6;
        st->dev = fd;
        st->size = 0;
    } else {
        st->mode = mode_of(S_ISDIR(s.st_mode) ? FILE_ATTRIBUTE_DIRECTORY
                                              : (s.st_mode & 0222) ? 0 : FILE_ATTRIBUTE_READONLY, 0);
        st->size = s.st_size;
        st->dev = 2;
    }
    st->atime = s.st_atime;
    st->mtime = s.st_mtime;
    st->ctime = s.st_ctime;
    return 0;
}

/* the four layouts of struct _stat */
enum { ST32, ST32I64, ST64I32, ST64 };

static void put_stat(void *out, int layout, const struct st_info *st)
{
    uint8_t *b = out;
    size_t sz = layout == ST32 ? 36 : layout == ST64 ? 56 : 48;
    memset(b, 0, sz);
    *(uint32_t *)b = st->dev;               /* st_dev */
    *(uint16_t *)(b + 6) = st->mode;        /* st_mode (st_ino, at 4, is 0) */
    *(int16_t *)(b + 8) = 1;                /* st_nlink */
    *(uint32_t *)(b + 16) = st->dev;        /* st_rdev */
    switch (layout) {
    case ST32:
        *(int32_t *)(b + 20) = (int32_t)st->size;
        *(int32_t *)(b + 24) = (int32_t)st->atime;
        *(int32_t *)(b + 28) = (int32_t)st->mtime;
        *(int32_t *)(b + 32) = (int32_t)st->ctime;
        break;
    case ST32I64:
        *(int64_t *)(b + 24) = st->size;
        *(int32_t *)(b + 32) = (int32_t)st->atime;
        *(int32_t *)(b + 36) = (int32_t)st->mtime;
        *(int32_t *)(b + 40) = (int32_t)st->ctime;
        break;
    case ST64I32:
        *(int32_t *)(b + 20) = (int32_t)st->size;
        *(int64_t *)(b + 24) = st->atime;
        *(int64_t *)(b + 32) = st->mtime;
        *(int64_t *)(b + 40) = st->ctime;
        break;
    case ST64:
        *(int64_t *)(b + 24) = st->size;
        *(int64_t *)(b + 32) = st->atime;
        *(int64_t *)(b + 40) = st->mtime;
        *(int64_t *)(b + 48) = st->ctime;
        break;
    }
}

static int wstat_any(const WCHAR *p, void *out, int layout)
{
    struct st_info st;
    if (!out) return crt_inval(W_EINVAL), -1;
    if (stat_w(p, &st) < 0) return -1;
    if ((layout == ST32 || layout == ST64I32) && st.size > 0x7fffffff) {
        crt_set_errno(75);      /* EOVERFLOW */
        return -1;
    }
    put_stat(out, layout, &st);
    return 0;
}

static int stat_any(const char *p, void *out, int layout)
{
    WCHAR *w = wdup_or_inval(p);
    if (!w) return -1;
    int r = wstat_any(w, out, layout);
    free(w);
    return r;
}

static int fstat_any(int fd, void *out, int layout)
{
    struct st_info st;
    if (!out) return crt_inval(W_EINVAL), -1;
    if (fstat_fd(fd, &st) < 0) return -1;
    put_stat(out, layout, &st);
    return 0;
}

/* ucrt's names, and msvcrt's (whose time_t is 64 bits on x64) */
WINAPI int crt__stat32(const char *p, void *s) { return stat_any(p, s, ST32); }
WINAPI int crt__stat32i64(const char *p, void *s) { return stat_any(p, s, ST32I64); }
WINAPI int crt__stat64i32(const char *p, void *s) { return stat_any(p, s, ST64I32); }
WINAPI int crt__stat64(const char *p, void *s) { return stat_any(p, s, ST64); }
WINAPI int crt__stat(const char *p, void *s) { return stat_any(p, s, ST64I32); }
WINAPI int crt__stati64(const char *p, void *s) { return stat_any(p, s, ST64); }
WINAPI int crt_stat(const char *p, void *s) { return stat_any(p, s, ST64I32); }
WINAPI int crt__wstat32(const WCHAR *p, void *s) { return wstat_any(p, s, ST32); }
WINAPI int crt__wstat32i64(const WCHAR *p, void *s) { return wstat_any(p, s, ST32I64); }
WINAPI int crt__wstat64i32(const WCHAR *p, void *s) { return wstat_any(p, s, ST64I32); }
WINAPI int crt__wstat64(const WCHAR *p, void *s) { return wstat_any(p, s, ST64); }
WINAPI int crt__wstat(const WCHAR *p, void *s) { return wstat_any(p, s, ST64I32); }
WINAPI int crt__wstati64(const WCHAR *p, void *s) { return wstat_any(p, s, ST64); }
WINAPI int crt__fstat32(int fd, void *s) { return fstat_any(fd, s, ST32); }
WINAPI int crt__fstat32i64(int fd, void *s) { return fstat_any(fd, s, ST32I64); }
WINAPI int crt__fstat64i32(int fd, void *s) { return fstat_any(fd, s, ST64I32); }
WINAPI int crt__fstat64(int fd, void *s) { return fstat_any(fd, s, ST64); }
WINAPI int crt__fstat(int fd, void *s) { return fstat_any(fd, s, ST64I32); }
WINAPI int crt__fstati64(int fd, void *s) { return fstat_any(fd, s, ST64); }
WINAPI int crt_fstat(int fd, void *s) { return fstat_any(fd, s, ST64I32); }

/* ---- _findfirst ---- */

enum { FD32, FD32I64, FD64I32, FD64 };

static void put_find(void *out, int layout, int wide, const struct find_data *d)
{
    uint8_t *b = out;
    int64_t c = ft_to_time(d->ctime), a = ft_to_time(d->atime), m = ft_to_time(d->mtime);
    int64_t size = (int64_t)d->size_high << 32 | d->size_low;
    size_t name_off;
    *(uint32_t *)b = d->attrs & 0x37;   /* the attributes _A_ knows */
    switch (layout) {
    case FD32:
        *(int32_t *)(b + 4) = (int32_t)c;
        *(int32_t *)(b + 8) = (int32_t)a;
        *(int32_t *)(b + 12) = (int32_t)m;
        *(uint32_t *)(b + 16) = (uint32_t)size;
        name_off = 20;
        break;
    case FD32I64:
        *(int32_t *)(b + 4) = (int32_t)c;
        *(int32_t *)(b + 8) = (int32_t)a;
        *(int32_t *)(b + 12) = (int32_t)m;
        *(int64_t *)(b + 16) = size;
        name_off = 24;
        break;
    case FD64I32:
        *(int64_t *)(b + 8) = c;
        *(int64_t *)(b + 16) = a;
        *(int64_t *)(b + 24) = m;
        *(uint32_t *)(b + 32) = (uint32_t)size;
        name_off = 36;
        break;
    default:
        *(int64_t *)(b + 8) = c;
        *(int64_t *)(b + 16) = a;
        *(int64_t *)(b + 24) = m;
        *(int64_t *)(b + 32) = size;
        name_off = 40;
        break;
    }
    if (wide) {
        memcpy(b + name_off, d->name, sizeof d->name);
    } else {
        size_t k = utf16_to_utf8(d->name, crt_wlen(d->name), (char *)b + name_off, 259, NULL);
        b[name_off + k] = 0;
    }
}

static intptr_t findfirst_w(const WCHAR *pat, void *out, int layout, int wide)
{
    if (!pat || !out) return crt_inval(W_EINVAL), -1;
    struct find_data d;
    HANDLE h = k32_FindFirstFileW(pat, &d);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = k32_GetLastError();
        crt_set_errno(e == ERROR_NOT_ENOUGH_MEMORY ? W_ENOMEM : e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ||
                                                                 e == ERROR_NO_MORE_FILES
                                                                     ? W_ENOENT
                                                                     : W_EINVAL);
        return -1;
    }
    put_find(out, layout, wide, &d);
    return (intptr_t)h;
}

static intptr_t findfirst_a(const char *pat, void *out, int layout)
{
    WCHAR *w = wdup_or_inval(pat);
    if (!w) return -1;
    intptr_t r = findfirst_w(w, out, layout, 0);
    free(w);
    return r;
}

static int findnext_any(intptr_t h, void *out, int layout, int wide)
{
    if (!out) return crt_inval(W_EINVAL), -1;
    struct find_data d;
    if (!k32_FindNextFileW((HANDLE)h, &d)) {
        crt_set_errno(W_ENOENT);
        return -1;
    }
    put_find(out, layout, wide, &d);
    return 0;
}

WINAPI intptr_t crt__findfirst32(const char *p, void *d) { return findfirst_a(p, d, FD32); }
WINAPI intptr_t crt__findfirst32i64(const char *p, void *d) { return findfirst_a(p, d, FD32I64); }
WINAPI intptr_t crt__findfirst64i32(const char *p, void *d) { return findfirst_a(p, d, FD64I32); }
WINAPI intptr_t crt__findfirst64(const char *p, void *d) { return findfirst_a(p, d, FD64); }
WINAPI intptr_t crt__findfirst(const char *p, void *d) { return findfirst_a(p, d, FD64I32); }
WINAPI intptr_t crt__findfirsti64(const char *p, void *d) { return findfirst_a(p, d, FD64); }
WINAPI intptr_t crt__wfindfirst32(const WCHAR *p, void *d) { return findfirst_w(p, d, FD32, 1); }
WINAPI intptr_t crt__wfindfirst32i64(const WCHAR *p, void *d) { return findfirst_w(p, d, FD32I64, 1); }
WINAPI intptr_t crt__wfindfirst64i32(const WCHAR *p, void *d) { return findfirst_w(p, d, FD64I32, 1); }
WINAPI intptr_t crt__wfindfirst64(const WCHAR *p, void *d) { return findfirst_w(p, d, FD64, 1); }
WINAPI intptr_t crt__wfindfirst(const WCHAR *p, void *d) { return findfirst_w(p, d, FD64I32, 1); }
WINAPI intptr_t crt__wfindfirsti64(const WCHAR *p, void *d) { return findfirst_w(p, d, FD64, 1); }
WINAPI int crt__findnext32(intptr_t h, void *d) { return findnext_any(h, d, FD32, 0); }
WINAPI int crt__findnext32i64(intptr_t h, void *d) { return findnext_any(h, d, FD32I64, 0); }
WINAPI int crt__findnext64i32(intptr_t h, void *d) { return findnext_any(h, d, FD64I32, 0); }
WINAPI int crt__findnext64(intptr_t h, void *d) { return findnext_any(h, d, FD64, 0); }
WINAPI int crt__findnext(intptr_t h, void *d) { return findnext_any(h, d, FD64I32, 0); }
WINAPI int crt__findnexti64(intptr_t h, void *d) { return findnext_any(h, d, FD64, 0); }
WINAPI int crt__wfindnext32(intptr_t h, void *d) { return findnext_any(h, d, FD32, 1); }
WINAPI int crt__wfindnext32i64(intptr_t h, void *d) { return findnext_any(h, d, FD32I64, 1); }
WINAPI int crt__wfindnext64i32(intptr_t h, void *d) { return findnext_any(h, d, FD64I32, 1); }
WINAPI int crt__wfindnext64(intptr_t h, void *d) { return findnext_any(h, d, FD64, 1); }
WINAPI int crt__wfindnext(intptr_t h, void *d) { return findnext_any(h, d, FD64I32, 1); }
WINAPI int crt__wfindnexti64(intptr_t h, void *d) { return findnext_any(h, d, FD64, 1); }

WINAPI int crt__findclose(intptr_t h)
{
    if (!k32_FindClose((HANDLE)h)) {
        crt_set_errno(W_ENOENT);
        return -1;
    }
    return 0;
}

/* ---- times of files ---- */

static int utime_w(const WCHAR *path, const int64_t *times /* access, modification, or NULL */)
{
    HANDLE h = k32_CreateFileW(path, GENERIC_WRITE, 3, NULL, 3, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    int64_t now = time(NULL);
    int64_t a = times ? times[0] : now, m = times ? times[1] : now;
    int64_t fa = a * 10000000 + FILETIME_UNIX_DIFF, fm = m * 10000000 + FILETIME_UNIX_DIFF;
    BOOL ok = k32_SetFileTime(h, NULL, &fa, &fm);
    k32_CloseHandle(h);
    return ok_or_errno(ok);
}

WINAPI int crt__wutime64(const WCHAR *p, const int64_t *t) { return utime_w(p, t); }
WINAPI int crt__utime64(const char *p, const int64_t *t) { return VIA_W(utime_w, p, t); }
WINAPI int crt__utime(const char *p, const int64_t *t) { return VIA_W(utime_w, p, t); }
WINAPI int crt__wutime(const WCHAR *p, const int64_t *t) { return utime_w(p, t); }

static int utime32_w(const WCHAR *p, const int32_t *t)
{
    int64_t t64[2];
    if (t) t64[0] = t[0], t64[1] = t[1];
    return utime_w(p, t ? t64 : NULL);
}
WINAPI int crt__wutime32(const WCHAR *p, const int32_t *t) { return utime32_w(p, t); }
WINAPI int crt__utime32(const char *p, const int32_t *t) { return VIA_W(utime32_w, p, t); }

/* ---- temporary names ---- */

static char *temp_dir(void)
{
    WCHAR w[1024];
    DWORD n = k32_GetTempPathW(1024, w);
    if (!n || n >= 1024) return strdup("C:\\tmp\\");
    return crt_utf8_dup(w);
}

static unsigned tmp_counter;

WINAPI char *crt__tempnam(const char *dir, const char *prefix)
{
    char *d = dir && *dir ? strdup(dir) : temp_dir();
    const char *tmp = w64_env_get("TMP");
    if (tmp && *tmp) {
        free(d);
        d = strdup(tmp);
    }
    for (int tries = 0; tries < 10000; tries++) {
        char *name;
        size_t dl = strlen(d);
        int sep = dl && (d[dl - 1] == '\\' || d[dl - 1] == '/');
        if (asprintf(&name, "%s%s%s%x", d, sep ? "" : "\\", prefix ? prefix : "",
                     (unsigned)(getpid() * 31 + ++tmp_counter)) < 0)
            break;
        WCHAR *w = crt_wcsdup_utf8(name);
        DWORD a = k32_GetFileAttributesW(w);
        free(w);
        if (a == INVALID_ATTRS) {
            free(d);
            return name;
        }
        free(name);
    }
    free(d);
    crt_set_errno(W_EEXIST);
    return NULL;
}

WINAPI WCHAR *crt__wtempnam(const WCHAR *dir, const WCHAR *prefix)
{
    char *d = dir ? crt_utf8_dup(dir) : NULL, *p = prefix ? crt_utf8_dup(prefix) : NULL;
    char *r = crt__tempnam(d, p);
    free(d);
    free(p);
    if (!r) return NULL;
    WCHAR *w = crt_wcsdup_utf8(r);
    free(r);
    return w;
}

static char tmpnam_buf[260];

WINAPI char *crt_tmpnam(char *buf)
{
    char *t = crt__tempnam(NULL, "s");
    if (!t) return NULL;
    char *out = buf ? buf : tmpnam_buf;
    snprintf(out, 260, "%s", t);
    free(t);
    return out;
}

WINAPI int crt_tmpnam_s(char *buf, size_t n)
{
    if (!buf) return crt_inval(W_EINVAL);
    char *t = crt__tempnam(NULL, "s");
    if (!t) return *crt_errno_ptr();
    if (strlen(t) + 1 > n) {
        free(t);
        return crt_inval(W_ERANGE);
    }
    strcpy(buf, t);
    free(t);
    return 0;
}

WINAPI WCHAR *crt__wtmpnam(WCHAR *buf)
{
    static WCHAR wbuf[260];
    char *t = crt__tempnam(NULL, "s");
    if (!t) return NULL;
    WCHAR *out = buf ? buf : wbuf;
    size_t k = utf8_to_utf16(t, strlen(t), out, 259, NULL);
    out[k] = 0;
    free(t);
    return out;
}

/* _mktemp: XXXXXX -> a letter and the process id */
static char *mktemp_impl(char *tmpl)
{
    size_t n = strlen(tmpl);
    if (n < 6 || strcmp(tmpl + n - 6, "XXXXXX")) {
        crt_set_errno(W_EINVAL);
        return NULL;
    }
    unsigned pid = getpid() % 100000;
    char *x = tmpl + n - 6;
    for (char c = 'a'; c <= 'z'; c++) {
        snprintf(x, 7, "%c%05u", c, pid);
        WCHAR *w = crt_wcsdup_utf8(tmpl);
        DWORD a = k32_GetFileAttributesW(w);
        free(w);
        if (a == INVALID_ATTRS) return tmpl;
    }
    crt_set_errno(W_EEXIST);
    return NULL;
}

WINAPI char *crt__mktemp(char *t)
{
    if (!t) return crt_inval(W_EINVAL), NULL;
    return mktemp_impl(t);
}

WINAPI int crt__mktemp_s(char *t, size_t n)
{
    if (!t || strnlen(t, n) >= n) return crt_inval(W_EINVAL);
    return mktemp_impl(t) ? 0 : *crt_errno_ptr();
}

WINAPI WCHAR *crt__wmktemp(WCHAR *t)
{
    if (!t) return crt_inval(W_EINVAL), NULL;
    char *u = crt_utf8_dup(t);
    char *r = mktemp_impl(u);
    if (r) {
        size_t k = utf8_to_utf16(u, strlen(u), t, crt_wlen(t), NULL);
        t[k] = 0;
    }
    free(u);
    return r ? t : NULL;
}
