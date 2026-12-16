/*
 * crt_stdio.c: FILE streams for Windows programs (fopen, fread, fgets,
 * fputwc, ...), on the descriptors of crt_io.c.
 *
 * A program sees msvcrt's 48-byte FILE.  stdin, stdout and stderr are
 * the first three of the array msvcrt exports as _iob (MinGW's programs
 * use it directly; Visual C++'s ask __acrt_iob_func).  Our own state for
 * a stream hangs off its _base.
 *
 * Buffering is Windows': stdout and stderr on a console are written out
 * at the end of every call (printf, fputs ...), stdout to a file or a
 * pipe is fully buffered, and _IOLBF means full buffering, as on
 * Windows.  Wide functions on a stream in text mode convert UTF-16 to
 * UTF-8 and back; on a stream in _O_U16TEXT or _O_U8TEXT mode they pass
 * UTF-16 to the descriptor.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "crt.h"

#define _IOREAD 0x0001
#define _IOWRT 0x0002
#define _IOMYBUF 0x0008
#define _IOEOF 0x0010
#define _IOERR 0x0020
#define _IOSTRG 0x0040
#define _IORW 0x0080

#define BUFSZ 4096

struct stm {
    struct crt_file *pub;
    pthread_mutex_t lock;
    int fd;
    int rd, wr;                 /* may read, may write */
    int eof, err;
    int last;                   /* 1 after a read, 2 after a write */
    int nobuf;                  /* _IONBF */
    int autoflush;              /* a console stream: write out after each call */
    unsigned char *buf;
    size_t size;
    int ownbuf;
    size_t rpos, rend;          /* buffered input */
    size_t wlen;                /* buffered output */
    unsigned char ub[16];       /* ungetc's pushback, last pushed at the end */
    int nub;
    WCHAR hi;                   /* fputwc: a high surrogate waiting for its partner */
    int wpend;                  /* fgetwc: a low surrogate to hand out next, or -1 */
    char *tmpname;              /* removed at fclose (tmpfile) */
    pid_t pid;                  /* _popen's child */
    struct stm *next;
    int inuse;
};

W64_DATA struct crt_file crt__iob[20];
static struct stm std_stm[3];
static struct stm *streams;     /* every stream that's open, besides the three */
static pthread_mutex_t list_lock = CRT_RECURSIVE_MUTEX;
static pthread_once_t std_once = PTHREAD_ONCE_INIT;

static void sync_flags(struct stm *s)
{
    int f = s->pub->_flag & (_IOMYBUF | _IOSTRG);
    if (s->rd && s->wr) f |= _IORW;
    else if (s->rd) f |= _IOREAD;
    else if (s->wr) f |= _IOWRT;
    if (s->eof) f |= _IOEOF;
    if (s->err) f |= _IOERR;
    s->pub->_flag = f;
    s->pub->_file = s->fd;
}

static void stm_init(struct stm *s, struct crt_file *pub, int fd, int rd, int wr)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    memset(s, 0, sizeof *s);
    pthread_mutex_init(&s->lock, &a);
    s->pub = pub;
    s->fd = fd;
    s->rd = rd;
    s->wr = wr;
    s->wpend = -1;
    s->inuse = 1;
    memset(pub, 0, sizeof *pub);
    pub->_base = (char *)s;
    pub->_charbuf = 0;
    sync_flags(s);
}

static void std_init(void)
{
    for (int i = 0; i < 3; i++) {
        stm_init(&std_stm[i], &crt__iob[i], i, i == 0, i != 0);
        if (i == 2 || (i == 1 && crt_fd_is_device(1))) std_stm[i].autoflush = 1;
    }
}

struct crt_file *crt_stdstream(int i)
{
    pthread_once(&std_once, std_init);
    return &crt__iob[i];
}

static struct stm *S(struct crt_file *f)
{
    pthread_once(&std_once, std_init);
    if (!f) return NULL;
    struct stm *s = (struct stm *)f->_base;
    if (f >= crt__iob && f < crt__iob + 3) return &std_stm[f - crt__iob];
    return s && s->pub == f ? s : NULL;
}

void crt_lock_file(struct crt_file *f)
{
    struct stm *s = S(f);
    if (s) pthread_mutex_lock(&s->lock);
}

void crt_unlock_file(struct crt_file *f)
{
    struct stm *s = S(f);
    if (s) pthread_mutex_unlock(&s->lock);
}

static int get_buf(struct stm *s)
{
    if (s->buf || s->nobuf) return 0;
    s->buf = malloc(BUFSZ);
    if (!s->buf) {
        s->nobuf = 1;
        return -1;
    }
    s->size = BUFSZ;
    s->ownbuf = 1;
    s->pub->_flag |= _IOMYBUF;
    s->pub->_bufsiz = BUFSZ;
    return 0;
}

/* write out what's buffered */
static int flush_out(struct stm *s)
{
    if (!s->wlen) return 0;
    size_t n = s->wlen;
    s->wlen = 0;
    if (crt_write(s->fd, s->buf, n) != (int)n) {
        s->err = 1;
        sync_flags(s);
        return -1;
    }
    return 0;
}

/* the position the program believes the stream is at, for ftell */
static int64_t stream_pos(struct stm *s)
{
    int64_t pos = crt_lseek64(s->fd, 0, 1);
    if (pos < 0) return -1;
    int text = crt_fd_is_text(s->fd) && !crt_fd_wide(s->fd);
    if (s->last == 2) {
        pos += s->wlen;
        if (text)
            for (size_t i = 0; i < s->wlen; i++)
                if (s->buf[i] == '\n') pos++;
    } else if (s->last == 1) {
        pos -= (int64_t)(s->rend - s->rpos) + s->nub;
        if (text)
            for (size_t i = s->rpos; i < s->rend; i++)
                if (s->buf[i] == '\n') pos--;
    }
    return pos < 0 ? 0 : pos;
}

/* going from reading to writing or back: drop the read-ahead */
static int to_write(struct stm *s)
{
    if (!s->wr) {
        s->err = 1;
        sync_flags(s);
        crt_set_errno(W_EBADF);
        return -1;
    }
    if (s->last == 1) {
        if (s->rend > s->rpos || s->nub) {
            int64_t pos = stream_pos(s);
            if (pos >= 0) crt_lseek64(s->fd, pos, 0);
        }
        s->rpos = s->rend = 0;
        s->nub = 0;
        s->eof = 0;
    }
    s->last = 2;
    return 0;
}

static int to_read(struct stm *s)
{
    if (!s->rd) {
        s->err = 1;
        sync_flags(s);
        crt_set_errno(W_EBADF);
        return -1;
    }
    if (s->last == 2 && flush_out(s) < 0) return -1;
    /* reading stdin writes out what's waiting on stdout first, so a prompt shows */
    if (s == &std_stm[0]) {
        struct stm *o = &std_stm[1];
        pthread_mutex_lock(&o->lock);
        if (o->wlen && crt_fd_is_device(1)) flush_out(o);
        pthread_mutex_unlock(&o->lock);
    }
    s->last = 1;
    return 0;
}

static int put_bytes(struct stm *s, const void *p, size_t n)
{
    if (to_write(s) < 0) return -1;
    get_buf(s);
    if (s->nobuf) {
        if (crt_write(s->fd, p, n) != (int)n) {
            s->err = 1;
            sync_flags(s);
            return -1;
        }
        return 0;
    }
    const unsigned char *b = p;
    while (n) {
        if (s->wlen == s->size && flush_out(s) < 0) return -1;
        if (!s->wlen && n >= s->size) {
            /* big writes go straight out */
            size_t k = n - n % s->size;
            if (crt_write(s->fd, b, k) != (int)k) {
                s->err = 1;
                sync_flags(s);
                return -1;
            }
            b += k;
            n -= k;
            continue;
        }
        size_t k = s->size - s->wlen;
        if (k > n) k = n;
        memcpy(s->buf + s->wlen, b, k);
        s->wlen += k;
        b += k;
        n -= k;
    }
    return 0;
}

static int fill(struct stm *s)
{
    if (s->eof) return -1;
    get_buf(s);
    unsigned char one;
    unsigned char *dst = s->nobuf ? &one : s->buf;
    size_t want = s->nobuf ? 1 : s->size;
    if (crt_fd_wide(s->fd) && want < 2) want = 2;
    int r = crt_read(s->fd, dst, want);
    if (r < 0) {
        s->err = 1;
        sync_flags(s);
        return -1;
    }
    if (r == 0) {
        s->eof = 1;
        sync_flags(s);
        return -1;
    }
    if (s->nobuf) {
        /* keep the byte as pushback */
        memcpy(s->ub, dst, r);
        s->nub = r;
        /* pushback is taken from the end: reverse it */
        for (int i = 0; i < r / 2; i++) {
            unsigned char t = s->ub[i];
            s->ub[i] = s->ub[r - 1 - i];
            s->ub[r - 1 - i] = t;
        }
        return 0;
    }
    s->rpos = 0;
    s->rend = r;
    return 0;
}

static int get_byte(struct stm *s)
{
    if (s->nub) return s->ub[--s->nub];
    if (s->rpos == s->rend && fill(s) < 0) return CRT_EOF;
    if (s->nub) return s->ub[--s->nub];
    return s->buf[s->rpos++];
}

void crt_stream_done(struct crt_file *f)
{
    struct stm *s = S(f);
    if (s && s->autoflush && s->wlen) flush_out(s);
}

/* ---- narrow characters ---- */

int crt_fgetc_nolock(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), CRT_EOF;
    if (s->last != 1 && to_read(s) < 0) return CRT_EOF;
    return get_byte(s);
}

int crt_ungetc_nolock(int c, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s || c == CRT_EOF) return CRT_EOF;
    if (s->last == 2 && flush_out(s) < 0) return CRT_EOF;
    s->last = 1;
    if (s->nub >= (int)sizeof s->ub) return CRT_EOF;
    s->ub[s->nub++] = (unsigned char)c;
    s->eof = 0;
    sync_flags(s);
    return (unsigned char)c;
}

static int putc_nolock(int c, struct stm *s)
{
    unsigned char b = (unsigned char)c;
    if (crt_fd_wide(s->fd)) {
        /* a narrow character on a Unicode stream: as UTF-16 */
        WCHAR w = b;
        return put_bytes(s, &w, 2) < 0 ? CRT_EOF : b;
    }
    return put_bytes(s, &b, 1) < 0 ? CRT_EOF : b;
}

size_t crt_fwrite_nolock(const void *p, size_t size, size_t n, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s || (!p && size && n)) return crt_inval(W_EINVAL), 0;
    size_t total = size * n;
    if (!total) return 0;
    if (crt_fd_wide(s->fd)) {
        /* bytes on a Unicode stream are taken as UTF-8 */
        WCHAR *w = malloc(total * 2 + 2);
        size_t k = utf8_to_utf16(p, total, w, total, NULL);
        int r = put_bytes(s, w, k * 2);
        free(w);
        return r < 0 ? 0 : n;
    }
    if (put_bytes(s, p, total) < 0) return 0;
    return n;
}

static size_t fread_nolock(void *p, size_t size, size_t n, struct stm *s)
{
    size_t total = size * n, got = 0;
    if (!total) return 0;
    if (!p) return crt_inval(W_EINVAL), 0;
    if (s->last != 1 && to_read(s) < 0) return 0;
    unsigned char *d = p;
    while (got < total && s->nub) d[got++] = s->ub[--s->nub];
    while (got < total) {
        if (s->rpos < s->rend) {
            size_t k = s->rend - s->rpos;
            if (k > total - got) k = total - got;
            memcpy(d + got, s->buf + s->rpos, k);
            s->rpos += k;
            got += k;
            continue;
        }
        if (s->eof) break;
        get_buf(s);
        if (!s->nobuf && total - got >= s->size) {
            /* read big blocks straight into the caller's buffer */
            int r = crt_read(s->fd, d + got, total - got > 0x7fffffff ? 0x7fffffff : total - got);
            if (r < 0) {
                s->err = 1;
                break;
            }
            if (r == 0) {
                s->eof = 1;
                break;
            }
            got += r;
            continue;
        }
        if (fill(s) < 0) break;
        while (got < total && s->nub) d[got++] = s->ub[--s->nub];
    }
    sync_flags(s);
    return got / size;
}

/* ---- wide characters ---- */

int crt_fputwc_nolock(WCHAR c, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), (int)CRT_WEOF;
    if (crt_fd_wide(s->fd)) return put_bytes(s, &c, 2) < 0 ? (int)CRT_WEOF : c;
    /* to UTF-8, a surrogate pair at a time */
    WCHAR pair[2];
    size_t n = 1;
    if (c >= 0xd800 && c < 0xdc00) {
        s->hi = c;
        return c;
    }
    if (c >= 0xdc00 && c < 0xe000 && s->hi) {
        pair[0] = s->hi;
        pair[1] = c;
        n = 2;
    } else {
        pair[0] = c;
    }
    s->hi = 0;
    char b[8];
    size_t k = utf16_to_utf8(pair, n, b, sizeof b, NULL);
    return put_bytes(s, b, k) < 0 ? (int)CRT_WEOF : c;
}

int crt_fgetwc_nolock(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), (int)CRT_WEOF;
    if (s->wpend >= 0) {
        int w = s->wpend;
        s->wpend = -1;
        return w;
    }
    if (s->last != 1 && to_read(s) < 0) return (int)CRT_WEOF;
    if (crt_fd_wide(s->fd)) {
        int a = get_byte(s);
        if (a == CRT_EOF) return (int)CRT_WEOF;
        int b = get_byte(s);
        if (b == CRT_EOF) return (int)CRT_WEOF;
        return a | b << 8;
    }
    int c = get_byte(s);
    if (c == CRT_EOF) return (int)CRT_WEOF;
    if (c < 0x80) return c;
    unsigned char u[4] = {(unsigned char)c};
    int need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
    int k = 1;
    for (; k < need; k++) {
        int d = get_byte(s);
        if (d == CRT_EOF) break;
        if ((d & 0xc0) != 0x80) {
            crt_ungetc_nolock(d, f);
            break;
        }
        u[k] = d;
    }
    WCHAR w[2];
    size_t n = utf8_to_utf16((char *)u, k, w, 2, NULL);
    if (n == 2) s->wpend = w[1];
    if (n == 0) {
        crt_set_errno(W_EILSEQ);
        return 0xfffd;
    }
    return w[0];
}

int crt_ungetwc_nolock(int c, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s || c == (int)CRT_WEOF) return (int)CRT_WEOF;
    if (crt_fd_wide(s->fd)) {
        if (s->nub + 2 > (int)sizeof s->ub) return (int)CRT_WEOF;
        crt_ungetc_nolock(c >> 8, f);
        crt_ungetc_nolock(c & 0xff, f);
        return c;
    }
    if (c >= 0xdc00 && c < 0xe000) {
        s->wpend = c;
        return c;
    }
    char b[4];
    WCHAR w = c;
    size_t n = utf16_to_utf8(&w, 1, b, 4, NULL);
    if (s->nub + (int)n > (int)sizeof s->ub) return (int)CRT_WEOF;
    for (size_t i = n; i-- > 0;) crt_ungetc_nolock((unsigned char)b[i], f);
    return c;
}

/* ---- opening and closing ---- */

static int parse_mode(const char *mode, int *oflag, int *rd, int *wr)
{
    int f;
    *rd = *wr = 0;
    switch (*mode++) {
    case 'r': f = W_O_RDONLY; *rd = 1; break;
    case 'w': f = W_O_WRONLY | W_O_CREAT | W_O_TRUNC; *wr = 1; break;
    case 'a': f = W_O_WRONLY | W_O_CREAT | W_O_APPEND; *wr = 1; break;
    default: return -1;
    }
    for (; *mode; mode++) {
        switch (*mode) {
        case '+': f = (f & ~3) | W_O_RDWR; *rd = *wr = 1; break;
        case 'b': f |= W_O_BINARY; break;
        case 't': f |= W_O_TEXT; break;
        case 'x': f |= W_O_EXCL; break;
        case 'D': f |= W_O_TEMPORARY; break;
        case 'N': f |= W_O_NOINHERIT; break;
        case 'c': case 'n': case 'S': case 'R': case 'T': case ' ': break;
        case ',': {
            /* ",ccs=UTF-8" and friends */
            const char *c = mode + 1;
            while (*c == ' ') c++;
            if (strncmp(c, "ccs=", 4)) return -1;
            c += 4;
            if (!strncasecmp(c, "UTF-8", 5)) f |= W_O_U8TEXT;
            else if (!strncasecmp(c, "UTF-16LE", 8)) f |= W_O_U16TEXT;
            else if (!strncasecmp(c, "UNICODE", 7)) f |= W_O_WTEXT;
            else return -1;
            mode += strlen(mode) - 1;
            break;
        }
        default:
            return -1;
        }
    }
    *oflag = f;
    return 0;
}

static struct crt_file *new_stream(int fd, int rd, int wr)
{
    struct {
        struct crt_file pub;
        struct stm s;
    } *b = calloc(1, sizeof *b);
    if (!b) {
        crt_set_errno(W_ENOMEM);
        return NULL;
    }
    stm_init(&b->s, &b->pub, fd, rd, wr);
    pthread_mutex_lock(&list_lock);
    b->s.next = streams;
    streams = &b->s;
    pthread_mutex_unlock(&list_lock);
    return &b->pub;
}

static struct crt_file *open_stream(const char *path, const char *mode)
{
    if (!path || !mode || !*path) return crt_inval(W_EINVAL), NULL;
    int oflag, rd, wr;
    if (parse_mode(mode, &oflag, &rd, &wr) < 0) return crt_inval(W_EINVAL), NULL;
    int fd = crt_open_utf8(path, oflag, 0x180);
    if (fd < 0) return NULL;
    struct crt_file *f = new_stream(fd, rd, wr);
    if (!f) crt_close(fd);
    return f;
}

static WINAPI int fclose_impl(struct crt_file *f);

WINAPI struct crt_file *crt_fopen(const char *path, const char *mode)
{
    return open_stream(path, mode);
}

WINAPI int crt_fopen_s(struct crt_file **pf, const char *path, const char *mode)
{
    if (!pf) return crt_inval(W_EINVAL);
    *pf = open_stream(path, mode);
    return *pf ? 0 : *crt_errno_ptr();
}

WINAPI struct crt_file *crt__fsopen(const char *path, const char *mode, int sh)
{
    return open_stream(path, mode);
}

WINAPI struct crt_file *crt__wfopen(const WCHAR *path, const WCHAR *mode)
{
    if (!path || !mode) return crt_inval(W_EINVAL), NULL;
    char *p = crt_utf8_dup(path), *m = crt_utf8_dup(mode);
    struct crt_file *f = open_stream(p, m);
    free(p);
    free(m);
    return f;
}

WINAPI int crt__wfopen_s(struct crt_file **pf, const WCHAR *path, const WCHAR *mode)
{
    if (!pf) return crt_inval(W_EINVAL);
    *pf = crt__wfopen(path, mode);
    return *pf ? 0 : *crt_errno_ptr();
}

WINAPI struct crt_file *crt__wfsopen(const WCHAR *path, const WCHAR *mode, int sh)
{
    return crt__wfopen(path, mode);
}

WINAPI struct crt_file *crt__fdopen(int fd, const char *mode)
{
    int oflag, rd, wr;
    if (!mode || parse_mode(mode, &oflag, &rd, &wr) < 0) return crt_inval(W_EINVAL), NULL;
    if (crt_fd_handle(fd) == INVALID_HANDLE_VALUE) return NULL;
    return new_stream(fd, rd, wr);
}

WINAPI struct crt_file *crt__wfdopen(int fd, const WCHAR *mode)
{
    char *m = mode ? crt_utf8_dup(mode) : NULL;
    struct crt_file *f = crt__fdopen(fd, m);
    free(m);
    return f;
}

static int close_stream(struct stm *s, int free_it)
{
    int r = 0;
    if (s->wlen && flush_out(s) < 0) r = -1;
    if (s->fd >= 0 && crt_close(s->fd) < 0) r = -1;
    if (s->pid > 0) {
        int st;
        while (waitpid(s->pid, &st, 0) < 0 && errno == EINTR) {
        }
        r = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }
    if (s->tmpname) {
        WINAPI int crt__unlink(const char *path);
        crt__unlink(s->tmpname);
        free(s->tmpname);
        s->tmpname = NULL;
    }
    if (s->ownbuf) free(s->buf);
    s->buf = NULL;
    s->ownbuf = 0;
    s->wlen = s->rpos = s->rend = 0;
    s->nub = 0;
    s->fd = -1;
    s->inuse = 0;
    if (free_it) {
        pthread_mutex_lock(&list_lock);
        for (struct stm **pp = &streams; *pp; pp = &(*pp)->next)
            if (*pp == s) {
                *pp = s->next;
                break;
            }
        pthread_mutex_unlock(&list_lock);
        pthread_mutex_unlock(&s->lock);
        free(s->pub);       /* pub and s are one block */
        return r;
    }
    pthread_mutex_unlock(&s->lock);
    return r;
}

static WINAPI int fclose_impl(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s || !s->inuse) return crt_inval(W_EINVAL), CRT_EOF;
    pthread_mutex_lock(&s->lock);
    int is_std = s >= std_stm && s < std_stm + 3;
    int r = close_stream(s, !is_std);
    return r < 0 ? CRT_EOF : 0;
}

WINAPI int crt_fclose(struct crt_file *f)
{
    return fclose_impl(f);
}

WINAPI int crt__fclose_nolock(struct crt_file *f)
{
    return fclose_impl(f);
}

WINAPI int crt__fcloseall(void)
{
    int n = 0;
    for (;;) {
        pthread_mutex_lock(&list_lock);
        struct stm *s = streams;
        pthread_mutex_unlock(&list_lock);
        if (!s) break;
        fclose_impl(s->pub);
        n++;
    }
    return n;
}

WINAPI struct crt_file *crt_freopen(const char *path, const char *mode, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s || !mode) return crt_inval(W_EINVAL), NULL;
    int oflag, rd, wr;
    if (parse_mode(mode, &oflag, &rd, &wr) < 0) return crt_inval(W_EINVAL), NULL;
    pthread_mutex_lock(&s->lock);
    int oldfd = s->fd;
    if (s->wlen) flush_out(s);
    if (!path) {
        /* only the mode changes */
        WINAPI int crt__setmode(int fd, int mode);
        crt__setmode(oldfd, oflag & W_O_BINARY ? W_O_BINARY : W_O_TEXT);
        s->rd = rd;
        s->wr = wr;
        sync_flags(s);
        pthread_mutex_unlock(&s->lock);
        return f;
    }
    int fd = crt_open_utf8(path, oflag, 0x180);
    if (fd < 0) {
        pthread_mutex_unlock(&s->lock);
        return NULL;
    }
    if (oldfd >= 0 && oldfd <= 2) {
        /* stdout to a file: the descriptor stays 1, for this process and the ones it starts */
        WINAPI int crt__dup2(int fd, int target);
        crt__dup2(fd, oldfd);
        crt_close(fd);
        fd = oldfd;
    } else if (oldfd >= 0) {
        crt_close(oldfd);
    }
    unsigned char *buf = s->ownbuf ? s->buf : NULL;
    s->fd = fd;
    s->rd = rd;
    s->wr = wr;
    s->eof = s->err = 0;
    s->last = 0;
    s->rpos = s->rend = s->wlen = 0;
    s->nub = 0;
    s->autoflush = (fd == 2) || (fd == 1 && crt_fd_is_device(1));
    s->buf = buf;
    sync_flags(s);
    pthread_mutex_unlock(&s->lock);
    return f;
}

WINAPI int crt_freopen_s(struct crt_file **pf, const char *path, const char *mode, struct crt_file *f)
{
    if (!pf) return crt_inval(W_EINVAL);
    *pf = crt_freopen(path, mode, f);
    return *pf ? 0 : *crt_errno_ptr();
}

WINAPI struct crt_file *crt__wfreopen(const WCHAR *path, const WCHAR *mode, struct crt_file *f)
{
    char *p = path ? crt_utf8_dup(path) : NULL, *m = mode ? crt_utf8_dup(mode) : NULL;
    struct crt_file *r = crt_freopen(p, m, f);
    free(p);
    free(m);
    return r;
}

WINAPI int crt__wfreopen_s(struct crt_file **pf, const WCHAR *path, const WCHAR *mode, struct crt_file *f)
{
    if (!pf) return crt_inval(W_EINVAL);
    *pf = crt__wfreopen(path, mode, f);
    return *pf ? 0 : *crt_errno_ptr();
}

WINAPI struct crt_file *crt_tmpfile(void)
{
    WINAPI char *crt__tempnam(const char *dir, const char *prefix);
    char *name = crt__tempnam(NULL, "t");
    if (!name) return NULL;
    struct crt_file *f = open_stream(name, "w+b");
    if (!f) {
        free(name);
        return NULL;
    }
    S(f)->tmpname = name;
    return f;
}

WINAPI int crt_tmpfile_s(struct crt_file **pf)
{
    if (!pf) return crt_inval(W_EINVAL);
    *pf = crt_tmpfile();
    return *pf ? 0 : *crt_errno_ptr();
}

WINAPI int crt__rmtmp(void)
{
    int n = 0;
    pthread_mutex_lock(&list_lock);
    for (struct stm *s = streams, *next; s; s = next) {
        next = s->next;
        if (s->tmpname) {
            pthread_mutex_unlock(&list_lock);
            fclose_impl(s->pub);
            pthread_mutex_lock(&list_lock);
            n++;
            next = streams;
        }
    }
    pthread_mutex_unlock(&list_lock);
    return n;
}

/* ---- _popen: through Ditto's shell (Windows runs cmd.exe /c) ---- */

extern char **environ;

WINAPI struct crt_file *crt__popen(const char *cmd, const char *mode)
{
    if (!cmd || !mode) return crt_inval(W_EINVAL), NULL;
    int reading = mode[0] == 'r';
    if (!reading && mode[0] != 'w') return crt_inval(W_EINVAL), NULL;
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) {
        crt_set_errno_unix(errno);
        return NULL;
    }
    crt_flush_all();
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, reading ? p[1] : p[0], reading ? 1 : 0);
    pid_t pid;
    char *argv[] = {"sh", "-c", (char *)cmd, NULL};
    int e = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(reading ? p[1] : p[0]);
    int mine = reading ? p[0] : p[1];
    if (e) {
        close(mine);
        crt_set_errno_unix(e);
        return NULL;
    }
    HANDLE h = h_new(H_FILE, NULL, mine);
    int fd = crt_fd_open_handle(h, strchr(mode, 'b') ? W_O_BINARY : strchr(mode, 't') ? W_O_TEXT : 0);
    struct crt_file *f = fd >= 0 ? new_stream(fd, reading, !reading) : NULL;
    if (f) S(f)->pid = pid;
    return f;
}

WINAPI struct crt_file *crt__wpopen(const WCHAR *cmd, const WCHAR *mode)
{
    char *c = cmd ? crt_utf8_dup(cmd) : NULL, *m = mode ? crt_utf8_dup(mode) : NULL;
    struct crt_file *f = crt__popen(c, m);
    free(c);
    free(m);
    return f;
}

WINAPI int crt__pclose(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s || s->pid <= 0) return crt_inval(W_EINVAL), -1;
    pthread_mutex_lock(&s->lock);
    return close_stream(s, 1);
}

/* ---- flushing ---- */

static int flush_one(struct stm *s)
{
    pthread_mutex_lock(&s->lock);
    int r = 0;
    if (s->last == 2) r = flush_out(s);
    else if (s->last == 1 && (s->rend > s->rpos || s->nub) && !(s - std_stm == 0)) {
        /* fflush on an input stream drops what's buffered */
        int64_t pos = stream_pos(s);
        if (pos >= 0) crt_lseek64(s->fd, pos, 0);
        s->rpos = s->rend = 0;
        s->nub = 0;
    }
    pthread_mutex_unlock(&s->lock);
    return r;
}

void crt_flush_all(void)
{
    pthread_once(&std_once, std_init);
    for (int i = 1; i < 3; i++) flush_one(&std_stm[i]);
    pthread_mutex_lock(&list_lock);
    for (struct stm *s = streams; s; s = s->next) flush_one(s);
    pthread_mutex_unlock(&list_lock);
}

WINAPI int crt_fflush(struct crt_file *f)
{
    if (!f) {
        crt_flush_all();
        return 0;
    }
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), CRT_EOF;
    return flush_one(s) < 0 ? CRT_EOF : 0;
}

WINAPI int crt__fflush_nolock(struct crt_file *f)
{
    return crt_fflush(f);
}

WINAPI int crt__flushall(void)
{
    crt_flush_all();
    int n = 3;
    pthread_mutex_lock(&list_lock);
    for (struct stm *s = streams; s; s = s->next) n++;
    pthread_mutex_unlock(&list_lock);
    return n;
}

/* ---- the exported functions ---- */

#define LOCKED(f, expr)                 \
    ({                                  \
        crt_lock_file(f);               \
        __typeof__(expr) r_ = (expr);   \
        crt_stream_done(f);             \
        crt_unlock_file(f);             \
        r_;                             \
    })

WINAPI struct crt_file *crt___iob_func(void)
{
    pthread_once(&std_once, std_init);
    return crt__iob;
}

WINAPI struct crt_file *crt___acrt_iob_func(unsigned i)
{
    pthread_once(&std_once, std_init);
    return i < 3 ? &crt__iob[i] : NULL;
}

WINAPI struct crt_file *crt___p__iob(void)
{
    return crt___iob_func();
}

WINAPI void crt__lock_file(struct crt_file *f) { crt_lock_file(f); }
WINAPI void crt__unlock_file(struct crt_file *f) { crt_unlock_file(f); }

WINAPI int crt_fgetc(struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), CRT_EOF;
    return LOCKED(f, crt_fgetc_nolock(f));
}

WINAPI int crt_getc(struct crt_file *f) { return crt_fgetc(f); }
WINAPI int crt__fgetc_nolock(struct crt_file *f) { return crt_fgetc_nolock(f); }
WINAPI int crt__getc_nolock(struct crt_file *f) { return crt_fgetc_nolock(f); }
WINAPI int crt_getchar(void) { return crt_fgetc(crt_stdstream(0)); }
WINAPI int crt__fgetchar(void) { return crt_getchar(); }
WINAPI int crt__getchar_nolock(void) { return crt_fgetc_nolock(crt_stdstream(0)); }

WINAPI int crt__filbuf(struct crt_file *f)
{
    return crt_fgetc(f);
}

WINAPI int crt_fputc(int c, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), CRT_EOF;
    return LOCKED(f, putc_nolock(c, s));
}

WINAPI int crt_putc(int c, struct crt_file *f) { return crt_fputc(c, f); }
WINAPI int crt_putchar(int c) { return crt_fputc(c, crt_stdstream(1)); }
WINAPI int crt__fputchar(int c) { return crt_putchar(c); }
WINAPI int crt__flsbuf(int c, struct crt_file *f) { return crt_fputc(c, f); }

WINAPI int crt__fputc_nolock(int c, struct crt_file *f)
{
    struct stm *s = S(f);
    return s ? putc_nolock(c, s) : CRT_EOF;
}

WINAPI int crt__putc_nolock(int c, struct crt_file *f) { return crt__fputc_nolock(c, f); }
WINAPI int crt__putchar_nolock(int c) { return crt__fputc_nolock(c, crt_stdstream(1)); }

WINAPI int crt_ungetc(int c, struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), CRT_EOF;
    return LOCKED(f, crt_ungetc_nolock(c, f));
}

WINAPI int crt__ungetc_nolock(int c, struct crt_file *f) { return crt_ungetc_nolock(c, f); }

WINAPI size_t crt_fwrite(const void *p, size_t size, size_t n, struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), 0;
    return LOCKED(f, crt_fwrite_nolock(p, size, n, f));
}

WINAPI size_t crt__fwrite_nolock(const void *p, size_t size, size_t n, struct crt_file *f)
{
    return crt_fwrite_nolock(p, size, n, f);
}

WINAPI size_t crt_fread(void *p, size_t size, size_t n, struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), 0;
    return LOCKED(f, fread_nolock(p, size, n, s));
}

WINAPI size_t crt__fread_nolock(void *p, size_t size, size_t n, struct crt_file *f)
{
    struct stm *s = S(f);
    return s ? fread_nolock(p, size, n, s) : 0;
}

WINAPI size_t crt_fread_s(void *p, size_t cap, size_t size, size_t n, struct crt_file *f)
{
    if (size && n > cap / size) return crt_inval(W_ERANGE), 0;
    return crt_fread(p, size, n, f);
}

WINAPI size_t crt__fread_nolock_s(void *p, size_t cap, size_t size, size_t n, struct crt_file *f)
{
    return crt_fread_s(p, cap, size, n, f);
}

static char *fgets_nolock(char *buf, int n, struct crt_file *f)
{
    if (!buf || n <= 0) return crt_inval(W_EINVAL), NULL;
    int k = 0;
    while (k < n - 1) {
        int c = crt_fgetc_nolock(f);
        if (c == CRT_EOF) break;
        buf[k++] = c;
        if (c == '\n') break;
    }
    if (!k) return NULL;
    buf[k] = 0;
    return buf;
}

WINAPI char *crt_fgets(char *buf, int n, struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), NULL;
    return LOCKED(f, fgets_nolock(buf, n, f));
}

WINAPI char *crt_gets_s(char *buf, size_t n)
{
    struct crt_file *f = crt_stdstream(0);
    if (!buf || !n) return crt_inval(W_EINVAL), NULL;
    crt_lock_file(f);
    size_t k = 0;
    int c, got = 0;
    while ((c = crt_fgetc_nolock(f)) != CRT_EOF) {
        got = 1;
        if (c == '\n') break;
        if (k + 1 < n) buf[k++] = c;
        else {
            /* too long: an invalid argument, as on Windows */
            while ((c = crt_fgetc_nolock(f)) != CRT_EOF && c != '\n') {
            }
            buf[0] = 0;
            crt_unlock_file(f);
            crt_inval(W_ERANGE);
            return NULL;
        }
    }
    crt_unlock_file(f);
    if (!got) return NULL;
    buf[k] = 0;
    return buf;
}

WINAPI char *crt_gets(char *buf)
{
    struct crt_file *f = crt_stdstream(0);
    crt_lock_file(f);
    size_t k = 0;
    int c, got = 0;
    while ((c = crt_fgetc_nolock(f)) != CRT_EOF) {
        got = 1;
        if (c == '\n') break;
        buf[k++] = c;
    }
    crt_unlock_file(f);
    if (!got) return NULL;
    buf[k] = 0;
    return buf;
}

WINAPI int crt_fputs(const char *str, struct crt_file *f)
{
    if (!str || !S(f)) return crt_inval(W_EINVAL), CRT_EOF;
    size_t n = strlen(str);
    return LOCKED(f, (n && crt_fwrite_nolock(str, 1, n, f) != n) ? CRT_EOF : 0);
}

WINAPI int crt_puts(const char *str)
{
    struct crt_file *f = crt_stdstream(1);
    if (!str) return crt_inval(W_EINVAL), CRT_EOF;
    size_t n = strlen(str);
    crt_lock_file(f);
    int r = 0;
    if ((n && crt_fwrite_nolock(str, 1, n, f) != n) || putc_nolock('\n', S(f)) == CRT_EOF) r = CRT_EOF;
    crt_stream_done(f);
    crt_unlock_file(f);
    return r;
}

/* wide */
WINAPI WCHAR crt_fgetwc(struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), CRT_WEOF;
    return (WCHAR)LOCKED(f, crt_fgetwc_nolock(f));
}

WINAPI WCHAR crt_getwc(struct crt_file *f) { return crt_fgetwc(f); }
WINAPI WCHAR crt_getwchar(void) { return crt_fgetwc(crt_stdstream(0)); }
WINAPI WCHAR crt__fgetwchar(void) { return crt_getwchar(); }
WINAPI WCHAR crt__fgetwc_nolock(struct crt_file *f) { return (WCHAR)crt_fgetwc_nolock(f); }
WINAPI WCHAR crt__getwc_nolock(struct crt_file *f) { return (WCHAR)crt_fgetwc_nolock(f); }

WINAPI WCHAR crt_fputwc(WCHAR c, struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), CRT_WEOF;
    return (WCHAR)LOCKED(f, crt_fputwc_nolock(c, f));
}

WINAPI WCHAR crt_putwc(WCHAR c, struct crt_file *f) { return crt_fputwc(c, f); }
WINAPI WCHAR crt_putwchar(WCHAR c) { return crt_fputwc(c, crt_stdstream(1)); }
WINAPI WCHAR crt__fputwchar(WCHAR c) { return crt_putwchar(c); }
WINAPI WCHAR crt__fputwc_nolock(WCHAR c, struct crt_file *f) { return (WCHAR)crt_fputwc_nolock(c, f); }
WINAPI WCHAR crt__putwc_nolock(WCHAR c, struct crt_file *f) { return (WCHAR)crt_fputwc_nolock(c, f); }

WINAPI WCHAR crt_ungetwc(WCHAR c, struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL), CRT_WEOF;
    return (WCHAR)LOCKED(f, crt_ungetwc_nolock(c, f));
}

WINAPI WCHAR crt__ungetwc_nolock(WCHAR c, struct crt_file *f) { return (WCHAR)crt_ungetwc_nolock(c, f); }

WINAPI WCHAR *crt_fgetws(WCHAR *buf, int n, struct crt_file *f)
{
    if (!buf || n <= 0 || !S(f)) return crt_inval(W_EINVAL), NULL;
    crt_lock_file(f);
    int k = 0;
    while (k < n - 1) {
        int c = crt_fgetwc_nolock(f);
        if (c == (int)CRT_WEOF) break;
        buf[k++] = c;
        if (c == '\n') break;
    }
    crt_unlock_file(f);
    if (!k) return NULL;
    buf[k] = 0;
    return buf;
}

WINAPI WCHAR *crt__getws(WCHAR *buf)
{
    struct crt_file *f = crt_stdstream(0);
    crt_lock_file(f);
    size_t k = 0;
    int c, got = 0;
    while ((c = crt_fgetwc_nolock(f)) != (int)CRT_WEOF) {
        got = 1;
        if (c == '\n') break;
        buf[k++] = c;
    }
    crt_unlock_file(f);
    if (!got) return NULL;
    buf[k] = 0;
    return buf;
}

WINAPI WCHAR *crt__getws_s(WCHAR *buf, size_t n)
{
    if (!buf || !n) return crt_inval(W_EINVAL), NULL;
    struct crt_file *f = crt_stdstream(0);
    crt_lock_file(f);
    size_t k = 0;
    int c, got = 0;
    while ((c = crt_fgetwc_nolock(f)) != (int)CRT_WEOF) {
        got = 1;
        if (c == '\n') break;
        if (k + 1 < n) buf[k++] = c;
    }
    crt_unlock_file(f);
    if (!got) return NULL;
    buf[k] = 0;
    return buf;
}

WINAPI int crt_fputws(const WCHAR *s, struct crt_file *f)
{
    if (!s || !S(f)) return crt_inval(W_EINVAL), CRT_EOF;
    crt_lock_file(f);
    int r = 0;
    for (; *s; s++)
        if (crt_fputwc_nolock(*s, f) == (int)CRT_WEOF) {
            r = CRT_EOF;
            break;
        }
    crt_stream_done(f);
    crt_unlock_file(f);
    return r;
}

WINAPI int crt__putws(const WCHAR *s)
{
    struct crt_file *f = crt_stdstream(1);
    if (!s) return crt_inval(W_EINVAL), CRT_EOF;
    crt_lock_file(f);
    int r = 0;
    for (; *s; s++)
        if (crt_fputwc_nolock(*s, f) == (int)CRT_WEOF) r = CRT_EOF;
    if (crt_fputwc_nolock('\n', f) == (int)CRT_WEOF) r = CRT_EOF;
    crt_stream_done(f);
    crt_unlock_file(f);
    return r;
}

/* _getw / _putw: an int, in binary */
WINAPI int crt__getw(struct crt_file *f)
{
    int v;
    return crt_fread(&v, sizeof v, 1, f) == 1 ? v : CRT_EOF;
}

WINAPI int crt__putw(int v, struct crt_file *f)
{
    return crt_fwrite(&v, sizeof v, 1, f) == 1 ? v : CRT_EOF;
}

/* ---- position ---- */

static int seek_nolock(struct stm *s, int64_t off, int whence)
{
    if (whence < 0 || whence > 2) return crt_inval(W_EINVAL), -1;
    if (whence == 1) {
        int64_t pos = stream_pos(s);
        if (pos < 0) return -1;
        off += pos;
        whence = 0;
    }
    if (s->wlen && flush_out(s) < 0) return -1;
    s->rpos = s->rend = 0;
    s->nub = 0;
    s->wpend = -1;
    s->eof = 0;
    s->last = 0;
    sync_flags(s);
    return crt_lseek64(s->fd, off, whence) < 0 ? -1 : 0;
}

WINAPI int crt__fseeki64(struct crt_file *f, int64_t off, int whence)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), -1;
    return LOCKED(f, seek_nolock(s, off, whence));
}

WINAPI int crt_fseek(struct crt_file *f, long off, int whence)
{
    return crt__fseeki64(f, off, whence);
}

WINAPI int crt__fseek_nolock(struct crt_file *f, long off, int whence)
{
    struct stm *s = S(f);
    return s ? seek_nolock(s, off, whence) : -1;
}

WINAPI int crt__fseeki64_nolock(struct crt_file *f, int64_t off, int whence)
{
    struct stm *s = S(f);
    return s ? seek_nolock(s, off, whence) : -1;
}

WINAPI int64_t crt__ftelli64(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), -1;
    return LOCKED(f, stream_pos(s));
}

WINAPI int64_t crt__ftelli64_nolock(struct crt_file *f)
{
    struct stm *s = S(f);
    return s ? stream_pos(s) : -1;
}

WINAPI long crt_ftell(struct crt_file *f)
{
    int64_t p = crt__ftelli64(f);
    if (p > 0x7fffffff) {
        crt_set_errno(W_EINVAL);
        return -1;
    }
    return (long)p;
}

WINAPI long crt__ftell_nolock(struct crt_file *f)
{
    return (long)crt__ftelli64_nolock(f);
}

WINAPI void crt_rewind(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return;
    crt_lock_file(f);
    seek_nolock(s, 0, 0);
    s->err = 0;
    sync_flags(s);
    crt_unlock_file(f);
}

WINAPI int crt_fgetpos(struct crt_file *f, int64_t *pos)
{
    if (!pos) return crt_inval(W_EINVAL), -1;
    *pos = crt__ftelli64(f);
    return *pos < 0 ? -1 : 0;
}

WINAPI int crt_fsetpos(struct crt_file *f, const int64_t *pos)
{
    if (!pos) return crt_inval(W_EINVAL), -1;
    return crt__fseeki64(f, *pos, 0);
}

/* ---- state ---- */

WINAPI int crt_feof(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), 0;
    return s->eof ? 0x10 : 0;
}

WINAPI int crt_ferror(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), 0;
    return s->err ? 0x20 : 0;
}

WINAPI void crt_clearerr(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) {
        crt_inval(W_EINVAL);
        return;
    }
    s->eof = s->err = 0;
    sync_flags(s);
}

WINAPI int crt_clearerr_s(struct crt_file *f)
{
    if (!S(f)) return crt_inval(W_EINVAL);
    crt_clearerr(f);
    return 0;
}

WINAPI int crt__fileno(struct crt_file *f)
{
    struct stm *s = S(f);
    if (!s) return crt_inval(W_EINVAL), -1;
    return s->fd;
}

WINAPI int crt_fileno(struct crt_file *f)
{
    return crt__fileno(f);
}

WINAPI int crt_setvbuf(struct crt_file *f, char *buf, int mode, size_t size)
{
    struct stm *s = S(f);
    if (!s || (mode != 0 && mode != 4 && mode != 0x40)) return crt_inval(W_EINVAL), -1;
    if (mode != 4 && (size < 2 || size > 0x7fffffff)) return crt_inval(W_EINVAL), -1;
    crt_lock_file(f);
    if (s->wlen) flush_out(s);
    if (s->ownbuf) free(s->buf);
    s->buf = NULL;
    s->ownbuf = 0;
    s->rpos = s->rend = 0;
    if (mode == 4) {            /* _IONBF */
        s->nobuf = 1;
        s->autoflush = 0;
    } else {                    /* _IOFBF, and _IOLBF, which Windows takes as _IOFBF */
        s->nobuf = 0;
        s->autoflush = 0;
        size &= ~(size_t)1;
        if (buf) {
            s->buf = (unsigned char *)buf;
            s->size = size;
        } else {
            s->buf = malloc(size);
            s->size = size;
            s->ownbuf = 1;
        }
        s->pub->_bufsiz = size;
    }
    crt_unlock_file(f);
    return 0;
}

WINAPI void crt_setbuf(struct crt_file *f, char *buf)
{
    if (buf) crt_setvbuf(f, buf, 0, 512);
    else crt_setvbuf(f, NULL, 4, 0);
}

WINAPI int crt__get_stream_buffer_pointers(struct crt_file *f, char ***base, char ***ptr, int **cnt)
{
    if (!f) return crt_inval(W_EINVAL);
    if (base) *base = &f->_tmpfname;     /* a pointer that's always NULL: nothing to read inline */
    if (ptr) *ptr = &f->_ptr;
    if (cnt) *cnt = &f->_cnt;
    return 0;
}

static int max_stdio = 512;

WINAPI int crt__getmaxstdio(void)
{
    return max_stdio;
}

WINAPI int crt__setmaxstdio(int n)
{
    if (n < 20 || n > 8192) return -1;
    return max_stdio = n;
}

WINAPI int crt__set_output_format(int f)
{
    return 0;
}

WINAPI int crt__get_output_format(void)
{
    return 0;
}

/* perror: "prefix: message" on stderr */
WINAPI void crt_perror(const char *prefix)
{
    struct crt_file *f = crt_stdstream(2);
    crt_lock_file(f);
    if (prefix && *prefix) {
        crt_fwrite_nolock(prefix, 1, strlen(prefix), f);
        crt_fwrite_nolock(": ", 1, 2, f);
    }
    const char *m = crt_errmsg(*crt_errno_ptr());
    crt_fwrite_nolock(m, 1, strlen(m), f);
    crt_fwrite_nolock("\n", 1, 1, f);
    crt_stream_done(f);
    crt_unlock_file(f);
}

WINAPI void crt__wperror(const WCHAR *prefix)
{
    char *p = prefix ? crt_utf8_dup(prefix) : NULL;
    crt_perror(p);
    free(p);
}
