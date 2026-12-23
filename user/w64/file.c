/*
 * file.c: kernel32's files, directories and the console, and ntdll's
 * NtReadFile and NtWriteFile.
 *
 * A file handle is a Linux fd plus the path it was opened by (Windows
 * can ask a handle for its name, and delete a file through it).  Reads
 * and writes go straight through; the console is the terminal, written
 * in UTF-8, so WriteConsoleW turns the program's UTF-16 into UTF-8 and
 * SetConsoleTextAttribute into ANSI colour codes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "w64.h"
#include "handle.h"
#include "xproc.h"

#define FILE_ATTRIBUTE_READONLY 0x1
#define FILE_ATTRIBUTE_HIDDEN 0x2
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_ARCHIVE 0x20
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400
#define IO_REPARSE_TAG_SYMLINK 0xA000000Cu
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu

#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define GENERIC_ALL 0x10000000u
#define FILE_READ_DATA 0x1
#define FILE_WRITE_DATA 0x2
#define FILE_APPEND_DATA 0x4
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000
#define FILE_FLAG_DELETE_ON_CLOSE 0x04000000
#define FILE_FLAG_OPEN_REPARSE_POINT 0x00200000
#define FILE_FLAG_OVERLAPPED 0x40000000

struct fileobj {
    struct wobj o;
    char *path;         /* Ditto's path, as opened */
    int link;           /* the handle is the symbolic link itself (fd is -1) */
    int delete;         /* delete when the last handle closes */
    int dir;
};

static void file_destroy(struct wobj *o)
{
    struct fileobj *f = (struct fileobj *)o;
    if (f->delete && f->path) {
        if (f->dir) rmdir(f->path);
        else unlink(f->path);
    }
    free(f->path);
    free(f);
}

static struct fileobj *file_obj(HANDLE h)
{
    struct handle *e = h_get(h, H_FILE);
    return e ? e->obj : NULL;
}

/* fstat, or lstat for a handle on a symbolic link */
static int hstat(HANDLE h, struct stat *st)
{
    struct handle *e = h_get(h, H_FILE);
    if (!e) {
        errno = EBADF;
        return -1;
    }
    struct fileobj *f = e->obj;
    if (f && f->link) return lstat(f->path, st);
    return fstat(e->fd, st);
}

uint64_t unix_to_filetime(int64_t sec, long nsec)
{
    return (uint64_t)sec * 10000000ULL + nsec / 100 + FILETIME_UNIX_DIFF;
}

static uint64_t ft_of(struct timespec ts)
{
    return unix_to_filetime(ts.tv_sec, ts.tv_nsec);
}

static DWORD attrs_of(const struct stat *st, int link_to_dir)
{
    DWORD a = 0;
    if (S_ISDIR(st->st_mode) || link_to_dir) a |= FILE_ATTRIBUTE_DIRECTORY;
    if (S_ISLNK(st->st_mode)) a |= FILE_ATTRIBUTE_REPARSE_POINT;
    if (!(st->st_mode & 0222) && !S_ISLNK(st->st_mode)) a |= FILE_ATTRIBUTE_READONLY;
    if (!a) a = S_ISREG(st->st_mode) ? FILE_ATTRIBUTE_ARCHIVE : FILE_ATTRIBUTE_NORMAL;
    return a;
}

static int link_to_dir(const char *path, const struct stat *lst)
{
    struct stat st;
    return S_ISLNK(lst->st_mode) && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static DWORD open_error(const char *path)
{
    int e = errno;
    if (e == ENOENT) {
        /* Windows tells a missing file from a missing directory */
        char *d = strdup(path), *s = strrchr(d, '/');
        DWORD r = ERROR_FILE_NOT_FOUND;
        if (s && s != d) {
            *s = 0;
            struct stat st;
            if (stat(d, &st) < 0) r = ERROR_PATH_NOT_FOUND;
        }
        free(d);
        return r;
    }
    if (e == ENOTDIR) return ERROR_PATH_NOT_FOUND;
    if (e == EEXIST) return ERROR_FILE_EXISTS;
    return errno_to_win(e);
}

struct overlapped {
    uint64_t internal, internal_high;
    uint32_t offset, offset_high;
    HANDLE event;
};

void w64_event_set(HANDLE ev);

/* ---- named pipes ----
 *
 * A named pipe instance is a Linux pipe (or a socket pair, for a duplex
 * one) made by CreateNamedPipe: the server keeps one end, and the other
 * waits in a table under the pipe's name until a client opens the name.
 * A server may make several instances of a name; each takes one client.
 * ConnectNamedPipe waits for that client (or, overlapped, ends when it
 * comes); DisconnectNamedPipe gives the instance a new pipe for the
 * next one.
 *
 * Programs use named pipes mostly as anonymous pipes with a name (the
 * Rust standard library makes \\.\pipe\__rust_anonymous_pipe1__... and
 * opens the other end at once), but servers in one process and clients
 * in another are common too: the name is entered in the registry
 * (xproc.c), and a client in another process asks the server's process
 * for its end. */

#define NPIPES 128
static struct pinst {
    WCHAR *name;            /* lower-case, without \\.\pipe\; NULL for a free entry */
    HANDLE server;
    int dir;                /* PIPE_ACCESS_INBOUND 1, OUTBOUND 2, DUPLEX 3 */
    int client_fd;          /* the end waiting for a client; -1 once a client took it */
    struct overlapped *wait_ov;     /* an overlapped ConnectNamedPipe waiting for it */
    int sh;                 /* its name's registry slot + 1 */
} pipes[NPIPES];
static pthread_mutex_t pipes_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pipes_cond = PTHREAD_COND_INITIALIZER;

void w64_io_complete_later(HANDLE h, void *ov, NTSTATUS status, DWORD n);
WINAPI BOOL k32_ResetEvent(HANDLE h);
#define ERROR_SEM_TIMEOUT 121

static const WCHAR *pipe_name(const WCHAR *n)
{
    static const char pre[] = "\\\\.\\pipe\\";
    for (int i = 0; pre[i]; i++) {
        WCHAR c = n[i] == '/' ? '\\' : n[i];
        if ((c | (c >= 'A' && c <= 'Z' ? 0x20 : 0)) != (WCHAR)pre[i]) return NULL;
    }
    return n + sizeof pre - 1;
}

static WCHAR *wlower_dup(const WCHAR *s)
{
    size_t n = wlen(s);
    WCHAR *d = malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    for (size_t i = 0; i <= n; i++) d[i] = s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i];
    return d;
}

static int wsame(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* a new pipe for an instance: *server and *client */
static int pipe_pair(int dir, int *server, int *client)
{
    int fds[2];
    if (dir == 3 || dir == 0) {
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) < 0) return -1;
        *server = fds[0], *client = fds[1];
    } else {
        if (pipe2(fds, O_CLOEXEC) < 0) return -1;
        /* inbound: the server reads what the client writes */
        *server = dir == 1 ? fds[0] : fds[1];
        *client = dir == 1 ? fds[1] : fds[0];
    }
    return 0;
}

/* under pipes_lock: the entry ends */
static void pipe_forget(int i)
{
    free(pipes[i].name);
    pipes[i].name = NULL;
    if (pipes[i].client_fd >= 0) close(pipes[i].client_fd);
    pipes[i].client_fd = -1;
    pipes[i].server = NULL;
    if (pipes[i].wait_ov) w64_io_complete_later(NULL, pipes[i].wait_ov, (NTSTATUS)0xC0000120, 0);  /* STATUS_CANCELLED */
    pipes[i].wait_ov = NULL;
    if (pipes[i].sh) xs_unuse(pipes[i].sh - 1);
    pipes[i].sh = 0;
}

static int instance_of(HANDLE server)
{
    for (int i = 0; i < NPIPES; i++)
        if (pipes[i].name && pipes[i].server == server) return i;
    return -1;
}

/* the server's handle closes: its instance ends */
void w64_pipe_closed(HANDLE h)
{
    pthread_mutex_lock(&pipes_lock);
    int i = instance_of(h);
    if (i >= 0) pipe_forget(i);
    pthread_mutex_unlock(&pipes_lock);
}

WINAPI HANDLE k32_CreateNamedPipeW(const WCHAR *name, DWORD open_mode, DWORD pipe_mode, DWORD max_inst,
                                   DWORD out_size, DWORD in_size, DWORD timeout, void *sa)
{
    (void)pipe_mode, (void)max_inst, (void)out_size, (void)in_size, (void)timeout;
    const WCHAR *pn = name ? pipe_name(name) : NULL;
    if (!pn || !*pn) {
        set_error(ERROR_INVALID_NAME);
        return INVALID_HANDLE_VALUE;
    }
    WCHAR *key = wlower_dup(pn);
    if (!key) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    int server, client, dir = open_mode & 3;
    if (pipe_pair(dir, &server, &client) < 0) {
        free(key);
        fail_errno();
        return INVALID_HANDLE_VALUE;
    }
    /* the name in the registry, for clients in other processes */
    int existed = 0, sh = 0;
    uint32_t gen;
    int slot = xs_create(XK_PIPE, XS_CLS_PIPE, key, &existed, &gen, NULL);
    if (slot >= 0) sh = slot + 1;
    pthread_mutex_lock(&pipes_lock);
    int here = 0, free_slot = -1;
    for (int i = 0; i < NPIPES; i++) {
        if (pipes[i].name && wsame(pipes[i].name, key)) here = 1;
        if (!pipes[i].name && free_slot < 0) free_slot = i;
    }
    if ((open_mode & 0x80000) && (here || existed)) {      /* FILE_FLAG_FIRST_PIPE_INSTANCE */
        pthread_mutex_unlock(&pipes_lock);
        close(server), close(client), free(key);
        if (sh) xs_unuse(sh - 1);
        set_error(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    if (free_slot < 0) {
        pthread_mutex_unlock(&pipes_lock);
        close(server), close(client), free(key);
        if (sh) xs_unuse(sh - 1);
        set_error(ERROR_PIPE_BUSY);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = h_new(H_FILE, NULL, server);
    if (!h) {
        pthread_mutex_unlock(&pipes_lock);
        close(server), close(client), free(key);
        if (sh) xs_unuse(sh - 1);
        return INVALID_HANDLE_VALUE;
    }
    struct pinst *p = &pipes[free_slot];
    p->name = key;
    p->server = h;
    p->dir = dir;
    p->client_fd = client;
    p->wait_ov = NULL;
    p->sh = sh;
    pthread_mutex_unlock(&pipes_lock);
    if (open_mode & FILE_FLAG_OVERLAPPED) h_get(h, H_FILE)->flags |= HF_OVERLAPPED;
    h_inherit_sa(h, sa);
    return h;
}

WINAPI HANDLE k32_CreateNamedPipeA(const char *name, DWORD open_mode, DWORD pipe_mode, DWORD max_inst,
                                   DWORD out_size, DWORD in_size, DWORD timeout, void *sa)
{
    size_t n;
    WCHAR *w = name ? u2w(name, -1, &n) : NULL;
    HANDLE h = k32_CreateNamedPipeW(w, open_mode, pipe_mode, max_inst, out_size, in_size, timeout, sa);
    free(w);
    return h;
}

/* A client takes an instance of this name in this process: 0 and its
 * end, ERROR_PIPE_BUSY when every instance has a client, or
 * ERROR_FILE_NOT_FOUND.  The server's ConnectNamedPipe ends. */
int w64_pipe_take(const WCHAR *key, int *fd, uint32_t *hflags)
{
    int known = 0;
    *fd = -1;
    *hflags = 0;
    pthread_mutex_lock(&pipes_lock);
    for (int i = 0; i < NPIPES; i++) {
        struct pinst *p = &pipes[i];
        if (!p->name || !wsame(p->name, key)) continue;
        known = 1;
        if (p->client_fd < 0) continue;
        *fd = p->client_fd;
        p->client_fd = -1;
        if (p->wait_ov) {
            w64_io_complete_later(p->server, p->wait_ov, STATUS_SUCCESS, 0);
            p->wait_ov = NULL;
        }
        pthread_cond_broadcast(&pipes_cond);
        break;
    }
    pthread_mutex_unlock(&pipes_lock);
    if (*fd >= 0) return 0;
    return known ? ERROR_PIPE_BUSY : ERROR_FILE_NOT_FOUND;
}

/* the instances of a name in other processes, through the registry */
static int pipe_remote(const WCHAR *key, int *fd, uint32_t *hflags)
{
    int slot = xs_find(XS_CLS_PIPE, key);
    if (slot < 0) return ERROR_FILE_NOT_FOUND;
    pid_t pids[16];
    int n = xs_holders(slot, pids, 16), err = ERROR_FILE_NOT_FOUND;
    for (int i = 0; i < n; i++) {
        int e = xa_pipe(pids[i], key, fd, hflags);
        if (!e) return 0;
        if (e == ERROR_PIPE_BUSY) err = e;
    }
    return err;
}

static HANDLE pipe_client(const WCHAR *pn, DWORD flags, void *sa)
{
    WCHAR *key = wlower_dup(pn);
    if (!key) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    int fd;
    uint32_t hf;
    int err = w64_pipe_take(key, &fd, &hf);
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PIPE_BUSY) {
        int e2 = pipe_remote(key, &fd, &hf);
        if (!e2 || err == ERROR_FILE_NOT_FOUND) err = e2;
    }
    free(key);
    if (err) {
        set_error(err);
        return INVALID_HANDLE_VALUE;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    HANDLE h = h_new(H_FILE, NULL, fd);
    if (!h) close(fd);
    else if (flags & FILE_FLAG_OVERLAPPED) h_get(h, H_FILE)->flags |= HF_OVERLAPPED;
    h_inherit_sa(h, sa);
    return h ? h : INVALID_HANDLE_VALUE;
}

static int overlapped_handle(HANDLE h);

/* Wait for the instance's client.  One that came already: ERROR_PIPE_CONNECTED. */
WINAPI BOOL k32_ConnectNamedPipe(HANDLE h, struct overlapped *ov)
{
    pthread_mutex_lock(&pipes_lock);
    int i = instance_of(h);
    if (i < 0 || pipes[i].client_fd < 0) {
        /* taken already, or not a pipe made here: connected */
        pthread_mutex_unlock(&pipes_lock);
        if (ov) {
            ov->internal = 0;
            ov->internal_high = 0;
        }
        set_error(ERROR_PIPE_CONNECTED);
        return FALSE;
    }
    if (ov && overlapped_handle(h)) {
        ov->internal = STATUS_PENDING;
        ov->internal_high = 0;
        pipes[i].wait_ov = ov;
        pthread_mutex_unlock(&pipes_lock);
        HANDLE ev = (HANDLE)((uintptr_t)ov->event & ~(uintptr_t)1);
        if (ev) k32_ResetEvent(ev);
        set_error(ERROR_IO_PENDING);
        return FALSE;
    }
    while ((i = instance_of(h)) >= 0 && pipes[i].client_fd >= 0) pthread_cond_wait(&pipes_cond, &pipes_lock);
    pthread_mutex_unlock(&pipes_lock);
    if (i < 0) {
        set_error(ERROR_BROKEN_PIPE);
        return FALSE;
    }
    return TRUE;
}

/* The client is cut off; the instance gets a new pipe for the next one
 * under the same handle. */
WINAPI BOOL k32_DisconnectNamedPipe(HANDLE h)
{
    pthread_mutex_lock(&pipes_lock);
    int i = instance_of(h);
    if (i >= 0 && pipes[i].client_fd < 0) {
        int server, client, fd = h_fd(h);
        if (fd >= 0 && pipe_pair(pipes[i].dir, &server, &client) == 0) {
            dup3(server, fd, O_CLOEXEC);
            close(server);
            pipes[i].client_fd = client;
        }
    }
    pthread_mutex_unlock(&pipes_lock);
    return TRUE;
}

WINAPI BOOL k32_WaitNamedPipeW(const WCHAR *name, DWORD timeout)
{
    const WCHAR *pn = name ? pipe_name(name) : NULL;
    if (!pn) {
        set_error(ERROR_INVALID_NAME);
        return FALSE;
    }
    WCHAR *key = wlower_dup(pn);
    int ok = 0, known = 0;
    pthread_mutex_lock(&pipes_lock);
    for (int i = 0; key && i < NPIPES; i++) {
        if (pipes[i].name && wsame(pipes[i].name, key)) {
            known = 1;
            if (pipes[i].client_fd >= 0) ok = 1;
        }
    }
    pthread_mutex_unlock(&pipes_lock);
    /* in another process: there, as far as this one can tell, it is free */
    if (!ok && key && xs_find(XS_CLS_PIPE, key) >= 0) ok = known = 1;
    free(key);
    if (!ok) set_error(known ? ERROR_SEM_TIMEOUT : ERROR_FILE_NOT_FOUND);
    return ok;
}

WINAPI BOOL k32_SetNamedPipeHandleState(HANDLE h, DWORD *mode, DWORD *max_count, DWORD *timeout)
{
    (void)h, (void)mode, (void)max_count, (void)timeout;
    return TRUE;
}

WINAPI BOOL k32_CreatePipe(HANDLE *rd, HANDLE *wr, void *sa, DWORD size)
{
    (void)size;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) return fail_errno();
    *rd = h_new(H_FILE, NULL, fds[0]);
    *wr = h_new(H_FILE, NULL, fds[1]);
    if (!*rd || !*wr) {
        if (*rd) h_close(*rd); else close(fds[0]);
        if (*wr) h_close(*wr); else close(fds[1]);
        return FALSE;
    }
    h_inherit_sa(*rd, sa);
    h_inherit_sa(*wr, sa);
    return TRUE;
}

WINAPI BOOL k32_PeekNamedPipe(HANDLE h, void *buf, DWORD size, DWORD *got, DWORD *avail, DWORD *left)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    int n = 0;
    if (ioctl(fd, FIONREAD, &n) < 0) n = 0;
    DWORD g = 0;
    if (buf && size && n > 0) {
        ssize_t r = recv(fd, buf, size, MSG_PEEK | MSG_DONTWAIT);
        if (r > 0) g = r;
    }
    if (got) *got = g;
    if (avail) *avail = n;
    if (left) *left = 0;
    if (n == 0) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, 0) == 1 && (p.revents & POLLHUP)) {
            set_error(ERROR_BROKEN_PIPE);
            return FALSE;
        }
    }
    return TRUE;
}

/* ---- handles ---- */

HANDLE w64_current_thread_handle(void);
WINAPI DWORD k32_GetProcessId(HANDLE h);

WINAPI BOOL k32_DuplicateHandle(HANDLE src_proc, HANDLE src, HANDLE dst_proc, HANDLE *dst, DWORD access,
                                BOOL inherit, DWORD options)
{
    (void)access;
    DWORD me = getpid();
    DWORD sp = src_proc == PSEUDO_PROCESS ? me : k32_GetProcessId(src_proc);
    DWORD dp = !dst_proc ? me : dst_proc == PSEUDO_PROCESS ? me : k32_GetProcessId(dst_proc);
    if (!sp || (dst_proc && !dp)) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (sp != me || dp != me) {
        /* Another process's handle: its winrun's agent gives the object
         * (and closes its handle, with DUPLICATE_CLOSE_SOURCE), or takes
         * it and answers the handle's value there (xproc.c). */
        struct xfer x;
        int fd = -1, err;
        if (sp != me) {
            err = xa_pull((pid_t)sp, src, options & 1, &x, &fd);
        } else {
            HANDLE s = src == PSEUDO_THREAD ? NULL : src;
            err = s ? xp_export(s, &x, &fd) : ERROR_NOT_SUPPORTED;
        }
        if (err) {
            set_error(err);
            return FALSE;
        }
        HANDLE n = NULL;
        if (!dst_proc && !dst) {
            /* only closing the source */
            if (fd >= 0) close(fd);
            return TRUE;
        }
        if (dp == me) {
            n = xp_import(&x, fd, NULL, inherit);
            if (!n) {
                set_error(ERROR_INVALID_HANDLE);
                return FALSE;
            }
        } else {
            err = xa_push((pid_t)dp, &x, fd, inherit, &n);
            if (fd >= 0) close(fd);
            if (err) {
                set_error(err);
                return FALSE;
            }
        }
        if (sp == me && (options & 1)) h_close(src);        /* DUPLICATE_CLOSE_SOURCE */
        if (dst) *dst = n;
        return TRUE;
    }
    HANDLE n;
    if (src == PSEUDO_PROCESS) {
        n = PSEUDO_PROCESS;     /* closing it does nothing, as a real one would */
    } else if (src == PSEUDO_THREAD) {
        n = w64_current_thread_handle();
    } else {
        n = h_dup(src);
        if (n && (options & 1)) h_close(src);       /* DUPLICATE_CLOSE_SOURCE */
        if (n && inherit) h_get(n, H_FREE)->flags |= HF_INHERIT;
    }
    if (!n) return FALSE;
    if (dst) *dst = n;
    else if (n != PSEUDO_PROCESS) h_close(n);
    return TRUE;
}

WINAPI BOOL k32_AreFileApisANSI(void)
{
    return TRUE;
}

WINAPI void k32_SetFileApisToANSI(void)
{
}

WINAPI void k32_SetFileApisToOEM(void)
{
}

WINAPI HANDLE k32_CreateFileW(const WCHAR *name, DWORD access, DWORD share, void *sa, DWORD disp,
                              DWORD flags, HANDLE templ)
{
    if (name) {
        const WCHAR *pn = pipe_name(name);
        if (pn) return pipe_client(pn, flags, sa);
    }
    if (!name) {
        set_error(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    char *path = wwin_to_unix(name);
    if (!path) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    int rd = (access & (GENERIC_READ | GENERIC_ALL | FILE_READ_DATA)) != 0;
    int wr = (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
    int append = (access & FILE_APPEND_DATA) && !(access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA));
    int oflags = O_CLOEXEC | (wr ? (rd ? O_RDWR : O_WRONLY) : O_RDONLY);
    if (append) oflags |= O_APPEND;
    struct stat st;
    int exists = lstat(path, &st) == 0;
    int was_dir = exists && S_ISDIR(st.st_mode);
    struct fileobj *f = calloc(1, sizeof *f);
    f->o.refs = 1;
    f->o.destroy = file_destroy;
    f->path = path;
    int fd = -1;

    if (exists && S_ISLNK(st.st_mode) && (flags & FILE_FLAG_OPEN_REPARSE_POINT)) {
        if (disp == 1) {    /* CREATE_NEW */
            set_error(ERROR_FILE_EXISTS);
            goto fail;
        }
        f->link = 1;
        goto done;
    }
    switch (disp) {
    case 1: oflags |= O_CREAT | O_EXCL; break;                /* CREATE_NEW */
    case 2: oflags |= O_CREAT | O_TRUNC; break;               /* CREATE_ALWAYS */
    case 3: break;                                            /* OPEN_EXISTING */
    case 4: oflags |= O_CREAT; break;                         /* OPEN_ALWAYS */
    case 5: oflags |= O_TRUNC; break;                         /* TRUNCATE_EXISTING */
    default:
        set_error(ERROR_INVALID_PARAMETER);
        goto fail;
    }
    if (was_dir || (exists && S_ISLNK(st.st_mode) && link_to_dir(path, &st))) {
        if (!(flags & FILE_FLAG_BACKUP_SEMANTICS) || disp == 1 || disp == 2) {
            set_error(ERROR_ACCESS_DENIED);
            goto fail;
        }
        oflags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
        f->dir = 1;
    } else if ((oflags & O_TRUNC) && !wr) {
        oflags = (oflags & ~O_ACCMODE) | O_WRONLY;
    }
    fd = open(path, oflags, 0666);
    if (fd < 0) {
        set_error(open_error(path));
        goto fail;
    }
done:
    if (flags & FILE_FLAG_DELETE_ON_CLOSE) f->delete = 1;
    HANDLE h = h_new(H_FILE, f, fd);
    if (!h) {
        if (fd >= 0) close(fd);
        goto fail;
    }
    h_inherit_sa(h, sa);
    struct handle *e = h_get(h, H_FILE);
    if (append) e->flags |= HF_APPEND;
    if (flags & FILE_FLAG_OVERLAPPED) e->flags |= HF_OVERLAPPED;
    if (f->dir) e->flags |= HF_DIR;
    /* CREATE_ALWAYS and OPEN_ALWAYS say whether the file was there */
    set_error(exists && (disp == 2 || disp == 4) ? ERROR_ALREADY_EXISTS : 0);
    return h;
fail:
    free(f->path);
    free(f);
    return INVALID_HANDLE_VALUE;
}

WINAPI HANDLE k32_CreateFileA(const char *name, DWORD access, DWORD share, void *sa, DWORD disp,
                              DWORD flags, HANDLE templ)
{
    WCHAR *w = u2w(name, -1, NULL);
    HANDLE h = k32_CreateFileW(w, access, share, sa, disp, flags, templ);
    free(w);
    return h;
}

WINAPI BOOL k32_CloseHandle(HANDLE h)
{
    return h_close(h);
}

WINAPI DWORD k32_GetFileType(HANDLE h)
{
    struct stat st;
    if (hstat(h, &st) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    set_error(0);
    if (S_ISCHR(st.st_mode)) return 2;          /* FILE_TYPE_CHAR */
    if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) return 3;     /* FILE_TYPE_PIPE */
    return 1;                                   /* FILE_TYPE_DISK */
}

WINAPI HANDLE k32_GetStdHandle(DWORD which)
{
    int i = which == (DWORD)-10 ? 0 : which == (DWORD)-11 ? 1 : which == (DWORD)-12 ? 2 : -1;
    if (i < 0) {
        set_error(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    return h_std(i);
}

WINAPI BOOL k32_SetStdHandle(DWORD which, HANDLE h)
{
    int i = which == (DWORD)-10 ? 0 : which == (DWORD)-11 ? 1 : which == (DWORD)-12 ? 2 : -1;
    if (i < 0) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    h_set_std(i, h);
    return TRUE;
}

/* ---- reading and writing ---- */

static int is_pipe(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode));
}

static long do_read(int fd, void *buf, size_t n, int64_t *off)
{
    long r;
    do r = off ? pread(fd, buf, n, *off) : read(fd, buf, n);
    while (r < 0 && errno == EINTR);
    return r;
}

static long do_write(int fd, const void *buf, size_t n, int64_t *off)
{
    size_t done = 0;
    while (done < n) {
        long r = off ? pwrite(fd, (const char *)buf + done, n - done, *off + done)
                     : write(fd, (const char *)buf + done, n - done);
        if (r < 0) {
            if (errno == EINTR) continue;
            return done ? (long)done : -1;
        }
        done += r;
    }
    return done;
}

void w64_io_complete(HANDLE h, void *ov, NTSTATUS status, DWORD n);          /* iocp.c */
int w64_io_read_later(HANDLE h, int fd, void *buf, DWORD n, void *ov);

static int overlapped_handle(HANDLE h)
{
    struct handle *e = h_get(h, H_FILE);
    return e && (e->flags & HF_OVERLAPPED);
}

static BOOL read_file(HANDLE h, void *buf, DWORD n, DWORD *got, struct overlapped *ov, int later)
{
    int fd = h_fd(h);
    if (got) *got = 0;
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    int64_t off, *po = NULL;
    int pipe = is_pipe(fd);
    if (ov) {
        off = (int64_t)ov->offset | (int64_t)ov->offset_high << 32;
        if (!pipe && !isatty(fd)) po = &off;
        /* an overlapped pipe with nothing in it: the read ends later */
        if (later && pipe && n && overlapped_handle(h) && w64_io_read_later(h, fd, buf, n, ov)) {
            set_error(ERROR_IO_PENDING);
            return FALSE;
        }
    }
    long r = do_read(fd, buf, n, po);
    if (r < 0) {
        if (errno == EPIPE || errno == ECONNRESET) set_error(ERROR_BROKEN_PIPE);
        else fail_errno();
        if (ov) ov->internal = (uint64_t)errno_to_status(errno);
        return FALSE;
    }
    if (got) *got = r;
    if (r == 0 && n && pipe) {
        set_error(ERROR_BROKEN_PIPE);      /* the writer has gone: EOF on a pipe */
        if (ov) ov->internal = (uint64_t)STATUS_PIPE_BROKEN;
        return FALSE;
    }
    if (r == 0 && ov && n) {
        set_error(ERROR_HANDLE_EOF);
        ov->internal = (uint64_t)STATUS_END_OF_FILE;
        return FALSE;
    }
    if (ov) w64_io_complete(h, ov, STATUS_SUCCESS, (DWORD)r);
    return TRUE;
}

WINAPI BOOL k32_ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, struct overlapped *ov)
{
    return read_file(h, buf, n, got, ov, 1);
}

WINAPI BOOL k32_WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *put, struct overlapped *ov)
{
    int fd = h_fd(h);
    if (put) *put = 0;
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    int64_t off, *po = NULL;
    if (ov && !is_pipe(fd) && !isatty(fd)) {
        off = (int64_t)ov->offset | (int64_t)ov->offset_high << 32;
        if (off != -1) po = &off;   /* 0xFFFFFFFF/0xFFFFFFFF: write at the end */
        else lseek(fd, 0, SEEK_END);
    }
    long r = do_write(fd, buf, n, po);
    if (r < 0) {
        if (errno == EPIPE) set_error(ERROR_NO_DATA);   /* the pipe is being closed */
        else fail_errno();
        return FALSE;
    }
    if (put) *put = r;
    if (ov) w64_io_complete(h, ov, STATUS_SUCCESS, (DWORD)r);
    return TRUE;
}

typedef void (WINAPI *completion_fn)(DWORD err, DWORD n, struct overlapped *ov);

/* Our reads and writes finish at once, so the completion routine runs at
 * the next alertable wait; we run it here, before returning, which is
 * what an immediately alertable caller sees. */
WINAPI BOOL k32_ReadFileEx(HANDLE h, void *buf, DWORD n, struct overlapped *ov, completion_fn done)
{
    DWORD got = 0;
    BOOL ok = read_file(h, buf, n, &got, ov, 0);
    DWORD err = ok ? 0 : get_error();
    if (!ok && err != ERROR_BROKEN_PIPE && err != ERROR_HANDLE_EOF) return FALSE;
    void w64_queue_apc_io(completion_fn fn, DWORD err, DWORD n, void *ov);
    w64_queue_apc_io(done, err, got, ov);
    set_error(0);
    return TRUE;
}

WINAPI BOOL k32_WriteFileEx(HANDLE h, const void *buf, DWORD n, struct overlapped *ov, completion_fn done)
{
    DWORD put = 0;
    BOOL ok = k32_WriteFile(h, buf, n, &put, ov);
    if (!ok) return FALSE;
    void w64_queue_apc_io(completion_fn fn, DWORD err, DWORD n, void *ov);
    w64_queue_apc_io(done, 0, put, ov);
    return TRUE;
}

struct io_status {
    uint64_t status;
    uint64_t information;
};

typedef void (WINAPI *apc_fn)(void *ctx, struct io_status *io, ULONG reserved);

WINAPI NTSTATUS nt_NtReadFile(HANDLE h, HANDLE event, apc_fn apc, void *apc_ctx, struct io_status *io,
                              void *buf, ULONG n, int64_t *offset, ULONG *key)
{
    int fd = h_fd(h);
    if (fd < 0) return STATUS_INVALID_HANDLE;
    int64_t off, *po = NULL;
    if (offset && *offset >= 0) {
        off = *offset;
        po = &off;
    }
    long r = do_read(fd, buf, n, po);
    NTSTATUS st;
    if (r < 0) {
        st = errno == EPIPE ? STATUS_PIPE_BROKEN : errno_to_status(errno);
        r = 0;
    } else if (r == 0 && n) {
        st = is_pipe(fd) ? STATUS_PIPE_BROKEN : isatty(fd) ? STATUS_SUCCESS : STATUS_END_OF_FILE;
    } else {
        st = STATUS_SUCCESS;
    }
    io->status = (uint64_t)(int64_t)st;
    io->information = r;
    if (event) w64_event_set(event);
    return st;
}

WINAPI NTSTATUS nt_NtWriteFile(HANDLE h, HANDLE event, apc_fn apc, void *apc_ctx, struct io_status *io,
                               const void *buf, ULONG n, int64_t *offset, ULONG *key)
{
    int fd = h_fd(h);
    if (fd < 0) return STATUS_INVALID_HANDLE;
    int64_t off, *po = NULL;
    if (offset && *offset >= 0) {
        off = *offset;
        po = &off;
    } else if (offset && *offset == -1) {
        lseek(fd, 0, SEEK_END);
    }
    long r = do_write(fd, buf, n, po);
    NTSTATUS st = r < 0 ? (errno == EPIPE ? STATUS_PIPE_CLOSING : errno_to_status(errno)) : STATUS_SUCCESS;
    io->status = (uint64_t)(int64_t)st;
    io->information = r < 0 ? 0 : r;
    if (event) w64_event_set(event);
    return st;
}

WINAPI BOOL k32_FlushFileBuffers(HANDLE h)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (fsync(fd) < 0 && errno != EINVAL && errno != EROFS) return fail_errno();
    return TRUE;
}

WINAPI BOOL k32_SetFilePointerEx(HANDLE h, int64_t dist, int64_t *newpos, DWORD method)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (method > 2) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    off_t r = lseek(fd, dist, method);    /* FILE_BEGIN/CURRENT/END are SEEK_SET/CUR/END */
    if (r < 0) {
        set_error(errno == EINVAL ? 131 /* ERROR_NEGATIVE_SEEK */ : errno_to_win(errno));
        return FALSE;
    }
    if (newpos) *newpos = r;
    return TRUE;
}

WINAPI DWORD k32_SetFilePointer(HANDLE h, LONG dist, LONG *high, DWORD method)
{
    int64_t d = high ? ((int64_t)*high << 32 | (uint32_t)dist) : dist;
    int64_t pos;
    if (!k32_SetFilePointerEx(h, d, &pos, method)) return 0xFFFFFFFF;
    if (high) *high = pos >> 32;
    set_error(0);
    return (DWORD)pos;
}

WINAPI BOOL k32_GetFileSizeEx(HANDLE h, int64_t *size)
{
    struct stat st;
    if (hstat(h, &st) < 0) return fail_errno();
    *size = st.st_size;
    return TRUE;
}

WINAPI DWORD k32_GetFileSize(HANDLE h, DWORD *high)
{
    struct stat st;
    if (hstat(h, &st) < 0) {
        fail_errno();
        return 0xFFFFFFFF;
    }
    if (high) *high = (uint64_t)st.st_size >> 32;
    set_error(0);
    return (DWORD)st.st_size;
}

WINAPI BOOL k32_SetEndOfFile(HANDLE h)
{
    int fd = h_fd(h);
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0 || ftruncate(fd, pos) < 0) return fail_errno();
    return TRUE;
}

/* ---- file information ---- */

struct by_handle_info {
    DWORD attrs;
    uint64_t ctime, atime, mtime;   /* FILETIME, 4-byte aligned in the real struct */
    DWORD serial, size_high, size_low, links, index_high, index_low;
} __attribute__((packed));

static void put_ft(void *at, uint64_t ft)
{
    memcpy(at, &ft, 8);
}

WINAPI BOOL k32_GetFileInformationByHandle(HANDLE h, struct by_handle_info *info)
{
    struct stat st;
    if (hstat(h, &st) < 0) return fail_errno();
    struct fileobj *f = file_obj(h);
    memset(info, 0, sizeof *info);
    info->attrs = attrs_of(&st, f && f->link && link_to_dir(f->path, &st));
    put_ft(&info->ctime, ft_of(st.st_ctim));
    put_ft(&info->atime, ft_of(st.st_atim));
    put_ft(&info->mtime, ft_of(st.st_mtim));
    info->serial = (DWORD)st.st_dev;
    info->size_high = (uint64_t)st.st_size >> 32;
    info->size_low = (DWORD)st.st_size;
    info->links = st.st_nlink;
    info->index_high = (uint64_t)st.st_ino >> 32;
    info->index_low = (DWORD)st.st_ino;
    return TRUE;
}

static void path_tail_w(const char *upath, WCHAR *out, DWORD cap, DWORD *len)
{
    char *w = unix_to_win(upath);
    const char *p = w[1] == ':' ? w + 2 : w;
    size_t n;
    WCHAR *ws = u2w(p, -1, &n);
    *len = n * 2;
    memcpy(out, ws, (n < cap ? n : cap) * 2);
    free(ws);
    free(w);
}

WINAPI BOOL k32_GetFileInformationByHandleEx(HANDLE h, int cls, void *buf, DWORD size)
{
    struct stat st;
    if (hstat(h, &st) < 0) return fail_errno();
    struct fileobj *f = file_obj(h);
    uint8_t *b = buf;
    switch (cls) {
    case 0:     /* FileBasicInfo */
        if (size < 40) goto small;
        memset(b, 0, 40);
        put_ft(b, ft_of(st.st_ctim));
        put_ft(b + 8, ft_of(st.st_atim));
        put_ft(b + 16, ft_of(st.st_mtim));
        put_ft(b + 24, ft_of(st.st_ctim));
        *(DWORD *)(b + 32) = attrs_of(&st, f && f->link && link_to_dir(f->path, &st));
        return TRUE;
    case 1:     /* FileStandardInfo */
        if (size < 24) goto small;
        memset(b, 0, 24);
        *(int64_t *)b = (int64_t)st.st_blocks * 512;
        *(int64_t *)(b + 8) = st.st_size;
        *(DWORD *)(b + 16) = st.st_nlink;
        b[20] = f && f->delete;
        b[21] = S_ISDIR(st.st_mode);
        return TRUE;
    case 2: {   /* FileNameInfo */
        if (size < 4 || !f) goto small;
        DWORD len;
        path_tail_w(f->path, (WCHAR *)(b + 4), (size - 4) / 2, &len);
        *(DWORD *)b = len;
        if (len > size - 4) {
            set_error(ERROR_MORE_DATA);
            return FALSE;
        }
        return TRUE;
    }
    case 9:     /* FileAttributeTagInfo */
        if (size < 8) goto small;
        *(DWORD *)b = attrs_of(&st, f && f->link && link_to_dir(f->path, &st));
        *(DWORD *)(b + 4) = S_ISLNK(st.st_mode) ? IO_REPARSE_TAG_SYMLINK : 0;
        return TRUE;
    case 18:    /* FileIdInfo */
        if (size < 24) goto small;
        memset(b, 0, 24);
        *(uint64_t *)b = st.st_dev;
        *(uint64_t *)(b + 8) = st.st_ino;
        return TRUE;
    default:
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
small:
    set_error(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
}

static struct timespec ts_of_ft(int64_t ft)
{
    struct timespec t;
    if (ft == 0) {
        t.tv_sec = 0;
        t.tv_nsec = UTIME_OMIT;
        return t;
    }
    uint64_t u = ft - FILETIME_UNIX_DIFF;
    t.tv_sec = u / 10000000;
    t.tv_nsec = u % 10000000 * 100;
    return t;
}

int w64_rename(const char *from, const WCHAR *to, size_t tolen, int replace);

WINAPI BOOL k32_SetFileInformationByHandle(HANDLE h, int cls, void *buf, DWORD size)
{
    struct handle *e = h_get(h, H_FILE);
    if (!e) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct fileobj *f = e->obj;
    uint8_t *b = buf;
    switch (cls) {
    case 0: {   /* FileBasicInfo: times and attributes */
        struct timespec ts[2] = {ts_of_ft(*(int64_t *)(b + 8)), ts_of_ft(*(int64_t *)(b + 16))};
        if (e->fd >= 0 ? futimens(e->fd, ts) < 0 : utimensat(AT_FDCWD, f->path, ts, AT_SYMLINK_NOFOLLOW) < 0)
            return fail_errno();
        DWORD a = *(DWORD *)(b + 32);
        if (a && a != FILE_ATTRIBUTE_NORMAL && e->fd >= 0) {
            struct stat st;
            fstat(e->fd, &st);
            mode_t m = a & FILE_ATTRIBUTE_READONLY ? st.st_mode & ~0222 : st.st_mode | 0200;
            fchmod(e->fd, m & 07777);
        }
        return TRUE;
    }
    case 4:     /* FileDispositionInfo */
    case 21:    /* FileDispositionInfoEx: flags, 1 = delete, 2 = POSIX semantics */
        if (!f) {
            set_error(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        f->delete = cls == 4 ? b[0] != 0 : (*(DWORD *)b & 1);
        if (f->delete && cls == 21 && (*(DWORD *)b & 2)) {
            /* POSIX semantics: the name goes now */
            if ((f->dir ? rmdir(f->path) : unlink(f->path)) < 0) {
                f->delete = 0;
                return fail_errno();
            }
            f->delete = 0;
        } else if (f->delete && f->dir) {
            DIR *d = opendir(f->path);
            struct dirent *de;
            int empty = 1;
            while (d && (de = readdir(d)))
                if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) empty = 0;
            if (d) closedir(d);
            if (!empty) {
                f->delete = 0;
                set_error(ERROR_DIR_NOT_EMPTY);
                return FALSE;
            }
        }
        return TRUE;
    case 3: {   /* FileRenameInfo: BOOLEAN replace (or flags), HANDLE root, DWORD len, WCHAR name[] */
        if (!f) {
            set_error(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        int replace = b[0] != 0;
        DWORD len = *(DWORD *)(b + 16);
        return w64_rename(f->path, (WCHAR *)(b + 20), len / 2, replace) ? TRUE : FALSE;
    }
    case 6:     /* FileEndOfFileInfo */
    case 5:     /* FileAllocationInfo */
        if (cls == 5) return TRUE;
        if (ftruncate(e->fd, *(int64_t *)b) < 0) return fail_errno();
        return TRUE;
    default:
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
}

WINAPI BOOL k32_SetFileTime(HANDLE h, const int64_t *c, const int64_t *a, const int64_t *m)
{
    int fd = h_fd(h);
    struct timespec ts[2] = {ts_of_ft(a ? *a : 0), ts_of_ft(m ? *m : 0)};
    if (futimens(fd, ts) < 0) return fail_errno();
    return TRUE;
}

WINAPI BOOL k32_GetFileTime(HANDLE h, uint64_t *c, uint64_t *a, uint64_t *m)
{
    struct stat st;
    if (hstat(h, &st) < 0) return fail_errno();
    if (c) *c = ft_of(st.st_ctim);
    if (a) *a = ft_of(st.st_atim);
    if (m) *m = ft_of(st.st_mtim);
    return TRUE;
}

/* ---- names ---- */

static DWORD put_w(const char *s, WCHAR *buf, DWORD cap)
{
    size_t n;
    WCHAR *w = u2w(s, -1, &n);
    if (!w) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    if (n + 1 > cap) {
        free(w);
        return n + 1;           /* the size needed, with the NUL */
    }
    memcpy(buf, w, (n + 1) * 2);
    free(w);
    return n;                   /* the length, without */
}

/* "C:\a\.\b\..\c" -> "C:\a\c" */
static char *normalize_win(const char *in)
{
    size_t n = strlen(in);
    char *out = malloc(n + 4);
    char *o = out;
    const char *p = in;
    size_t root;
    if (in[0] && in[1] == ':') {
        out[0] = in[0] >= 'a' && in[0] <= 'z' ? in[0] - 32 : in[0];
        out[1] = ':';
        out[2] = '\\';
        o = out + 3;
        p = in + 2;
    } else if (in[0] == '\\' && in[1] == '\\') {
        memcpy(out, "\\\\", 2);
        o = out + 2;
        p = in + 2;
    }
    root = o - out;
    while (*p) {
        while (*p == '\\' || *p == '/') p++;
        const char *s = p;
        while (*p && *p != '\\' && *p != '/') p++;
        size_t len = p - s;
        if (!len || (len == 1 && s[0] == '.')) continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            while (o > out + root && o[-1] != '\\') o--;
            if (o > out + root) o--;
            continue;
        }
        if (o > out + root) *o++ = '\\';
        /* Windows drops trailing dots and spaces from a name */
        while (len > 1 && (s[len - 1] == '.' || s[len - 1] == ' ')) len--;
        memcpy(o, s, len);
        o += len;
    }
    size_t l = strlen(in);
    if (l && (in[l - 1] == '\\' || in[l - 1] == '/') && o > out + root) *o++ = '\\';
    *o = 0;
    return out;
}

static char *cwd_win(void)
{
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof buf)) strcpy(buf, "/");
    return unix_to_win(buf);
}

WINAPI DWORD k32_GetCurrentDirectoryW(DWORD cap, WCHAR *buf)
{
    char *w = cwd_win();
    DWORD r = put_w(w, buf, cap);
    free(w);
    return r;
}

WINAPI DWORD k32_GetCurrentDirectoryA(DWORD cap, char *buf)
{
    char *w = cwd_win();
    size_t n = strlen(w);
    if (n + 1 > cap) {
        free(w);
        return n + 1;
    }
    memcpy(buf, w, n + 1);
    free(w);
    return n;
}

WINAPI BOOL k32_SetCurrentDirectoryW(const WCHAR *dir)
{
    char *p = wwin_to_unix(dir);
    int r = chdir(p);
    free(p);
    if (r < 0) {
        set_error(errno == ENOENT ? ERROR_FILE_NOT_FOUND : errno == ENOTDIR ? ERROR_DIRECTORY : errno_to_win(errno));
        return FALSE;
    }
    return TRUE;
}

static char *full_path(const char *u8)
{
    const char *p = u8;
    if ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/') && (p[2] == '?' || p[2] == '.') &&
        (p[3] == '\\' || p[3] == '/')) {
        if (p[2] == '.') return strdup(u8);   /* a device: as it is */
        p += 4;
    }
    char *abs;
    if (p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) {
        abs = strdup(p);
    } else if (p[0] == '\\' || p[0] == '/') {
        abs = malloc(strlen(p) + 3);
        sprintf(abs, "C:%s", p);
    } else {
        char *cwd = cwd_win();
        if (p[0] && p[1] == ':') p += 2;    /* "C:foo": relative to C:'s current directory */
        abs = malloc(strlen(cwd) + strlen(p) + 2);
        sprintf(abs, "%s\\%s", cwd, p);
        free(cwd);
    }
    char *n = normalize_win(abs);
    free(abs);
    return n;
}

WINAPI DWORD k32_GetFullPathNameW(const WCHAR *name, DWORD cap, WCHAR *buf, WCHAR **file_part)
{
    char *u = w2u(name, -1);
    char *full = full_path(u);
    free(u);
    DWORD r = put_w(full, buf, cap);
    if (file_part && r < cap) {
        WCHAR *last = NULL;
        for (WCHAR *q = buf; *q; q++)
            if (*q == '\\') last = q;
        *file_part = last && last[1] ? last + 1 : NULL;
    }
    free(full);
    return r;
}

WINAPI DWORD k32_GetFullPathNameA(const char *name, DWORD cap, char *buf, char **file_part)
{
    char *full = full_path(name);
    size_t n = strlen(full);
    if (n + 1 > cap) {
        free(full);
        return n + 1;
    }
    memcpy(buf, full, n + 1);
    if (file_part) {
        char *s = strrchr(buf, '\\');
        *file_part = s && s[1] ? s + 1 : NULL;
    }
    free(full);
    return n;
}

WINAPI DWORD k32_GetFinalPathNameByHandleW(HANDLE h, WCHAR *buf, DWORD cap, DWORD flags)
{
    struct fileobj *f = file_obj(h);
    if (!f || !f->path) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    char real[PATH_MAX];
    if (!(f->link ? realpath(f->path, real) || (strcpy(real, f->path), 1) : realpath(f->path, real) != NULL))
        return fail_errno(), 0;
    char *w = unix_to_win(real);
    char *out = malloc(strlen(w) + 8);
    if (flags & 4)      /* VOLUME_NAME_NONE */
        strcpy(out, w + 2);
    else
        sprintf(out, "\\\\?\\%s", w);
    DWORD r = put_w(out, buf, cap);
    free(out);
    free(w);
    return r;
}

WINAPI DWORD k32_GetTempPathW(DWORD cap, WCHAR *buf)
{
    const char *t = getenv("TMPDIR");
    char *w = unix_to_win(t && *t ? t : "/tmp");
    char *s = malloc(strlen(w) + 2);
    sprintf(s, "%s%s", w, w[strlen(w) - 1] == '\\' ? "" : "\\");
    DWORD r = put_w(s, buf, cap);
    free(s);
    free(w);
    return r;
}

WINAPI DWORD k32_GetTempPath2W(DWORD cap, WCHAR *buf)
{
    return k32_GetTempPathW(cap, buf);
}

WINAPI UINT k32_GetSystemDirectoryW(WCHAR *buf, UINT cap)
{
    return put_w("C:\\Windows\\System32", buf, cap);
}

WINAPI UINT k32_GetWindowsDirectoryW(WCHAR *buf, UINT cap)
{
    return put_w("C:\\Windows", buf, cap);
}

WINAPI UINT k32_GetSystemWindowsDirectoryW(WCHAR *buf, UINT cap)
{
    return put_w("C:\\Windows", buf, cap);
}

WINAPI DWORD k32_GetModuleFileNameW(HMODULE m, WCHAR *buf, DWORD cap)
{
    char real[PATH_MAX];
    struct pe_image *im = w64_module_at(m ? (void *)m : (void *)w64_image.base);
    char *w;
    if (im && (m == NULL || im->base == m)) {
        if (!realpath(im->path, real)) snprintf(real, sizeof real, "%s", im->path);
        w = unix_to_win(real);
    } else {
        /* one of Ditto's system DLLs: where Windows keeps it */
        extern const char *w64_fake_module_name(HMODULE m);
        const char *n = w64_fake_module_name(m);
        if (!n) {
            set_error(ERROR_MOD_NOT_FOUND);
            return 0;
        }
        snprintf(real, sizeof real, "C:\\Windows\\System32\\%s.dll", n);
        w = strdup(real);
    }
    size_t n;
    WCHAR *ws = u2w(w, -1, &n);
    free(w);
    if (!cap) {
        free(ws);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (n + 1 > cap) {
        memcpy(buf, ws, (cap - 1) * 2);
        buf[cap - 1] = 0;
        free(ws);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return cap;
    }
    memcpy(buf, ws, (n + 1) * 2);
    free(ws);
    set_error(0);
    return n;
}

WINAPI DWORD k32_GetModuleFileNameA(HMODULE m, char *buf, DWORD cap)
{
    WCHAR w[1024];
    DWORD n = k32_GetModuleFileNameW(m, w, 1024);
    char *u = w2u(w, n);
    size_t l = strlen(u);
    if (l + 1 > cap) {
        if (cap) {
            memcpy(buf, u, cap - 1);
            buf[cap - 1] = 0;
        }
        free(u);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return cap;
    }
    memcpy(buf, u, l + 1);
    free(u);
    return l;
}

/* ---- attributes, directories, deleting and renaming ---- */

static DWORD path_attrs(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) {
        set_error(open_error(path));
        return INVALID_FILE_ATTRIBUTES;
    }
    return attrs_of(&st, link_to_dir(path, &st));
}

WINAPI DWORD k32_GetFileAttributesW(const WCHAR *name)
{
    char *p = wwin_to_unix(name);
    DWORD a = path_attrs(p);
    free(p);
    return a;
}

WINAPI DWORD k32_GetFileAttributesA(const char *name)
{
    char *p = win_to_unix(name);
    DWORD a = path_attrs(p);
    free(p);
    return a;
}

WINAPI BOOL k32_GetFileAttributesExW(const WCHAR *name, int level, void *buf)
{
    char *p = wwin_to_unix(name);
    struct stat st;
    int r = lstat(p, &st);
    if (r < 0) {
        set_error(open_error(p));
        free(p);
        return FALSE;
    }
    uint8_t *b = buf;
    *(DWORD *)b = attrs_of(&st, link_to_dir(p, &st));
    put_ft(b + 4, ft_of(st.st_ctim));
    put_ft(b + 12, ft_of(st.st_atim));
    put_ft(b + 20, ft_of(st.st_mtim));
    *(DWORD *)(b + 28) = (uint64_t)st.st_size >> 32;
    *(DWORD *)(b + 32) = (DWORD)st.st_size;
    free(p);
    return TRUE;
}

WINAPI BOOL k32_SetFileAttributesW(const WCHAR *name, DWORD a)
{
    char *p = wwin_to_unix(name);
    struct stat st;
    if (stat(p, &st) < 0) {
        set_error(open_error(p));
        free(p);
        return FALSE;
    }
    mode_t m = a & FILE_ATTRIBUTE_READONLY ? st.st_mode & ~0222 : st.st_mode | 0200;
    int r = chmod(p, m & 07777);
    free(p);
    return r < 0 ? fail_errno() : TRUE;
}

WINAPI BOOL k32_CreateDirectoryW(const WCHAR *name, void *sa)
{
    char *p = wwin_to_unix(name);
    int r = mkdir(p, 0777);
    if (r < 0) set_error(errno == EEXIST ? ERROR_ALREADY_EXISTS : open_error(p));
    free(p);
    return r == 0;
}

WINAPI BOOL k32_CreateDirectoryA(const char *name, void *sa)
{
    WCHAR *w = u2w(name, -1, NULL);
    BOOL r = k32_CreateDirectoryW(w, sa);
    free(w);
    return r;
}

WINAPI BOOL k32_RemoveDirectoryW(const WCHAR *name)
{
    char *p = wwin_to_unix(name);
    struct stat st;
    int r;
    if (lstat(p, &st) == 0 && S_ISLNK(st.st_mode)) r = unlink(p);   /* a directory symlink */
    else r = rmdir(p);
    if (r < 0) set_error(errno == ENOTEMPTY || errno == EEXIST ? ERROR_DIR_NOT_EMPTY :
                         errno == ENOTDIR ? ERROR_DIRECTORY : open_error(p));
    free(p);
    return r == 0;
}

WINAPI BOOL k32_DeleteFileW(const WCHAR *name)
{
    char *p = wwin_to_unix(name);
    struct stat st;
    int r;
    if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
        errno = EACCES;
        r = -1;
    } else {
        r = unlink(p);
    }
    if (r < 0) set_error(open_error(p));
    free(p);
    return r == 0;
}

WINAPI BOOL k32_DeleteFileA(const char *name)
{
    WCHAR *w = u2w(name, -1, NULL);
    BOOL r = k32_DeleteFileW(w);
    free(w);
    return r;
}

int w64_rename(const char *from, const WCHAR *to, size_t tolen, int replace)
{
    char *t8 = w2u(to, tolen);
    char *t = win_to_unix(t8);
    free(t8);
    struct stat st;
    int r;
    if (!replace && lstat(t, &st) == 0) {
        set_error(ERROR_ALREADY_EXISTS);
        r = -1;
    } else {
        r = rename(from, t);
        if (r < 0) set_error(errno == EXDEV ? 17 /* ERROR_NOT_SAME_DEVICE */ : open_error(from));
    }
    free(t);
    return r == 0;
}

WINAPI BOOL k32_MoveFileExW(const WCHAR *from, const WCHAR *to, DWORD flags)
{
    if (!to) {      /* MOVEFILE_DELAY_UNTIL_REBOOT with no target: delete later */
        set_error(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    char *f = wwin_to_unix(from);
    BOOL r = w64_rename(f, to, wlen(to), flags & 1);
    free(f);
    return r;
}

WINAPI BOOL k32_MoveFileW(const WCHAR *from, const WCHAR *to)
{
    return k32_MoveFileExW(from, to, 0);
}

WINAPI BOOL k32_CopyFileW(const WCHAR *from, const WCHAR *to, BOOL fail_if_exists)
{
    char *f = wwin_to_unix(from), *t = wwin_to_unix(to);
    int in = open(f, O_RDONLY | O_CLOEXEC), out = -1;
    BOOL ok = FALSE;
    struct stat st;
    if (in < 0 || fstat(in, &st) < 0) {
        set_error(open_error(f));
        goto done;
    }
    out = open(t, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | (fail_if_exists ? O_EXCL : 0), st.st_mode & 0777);
    if (out < 0) {
        set_error(errno == EEXIST ? ERROR_FILE_EXISTS : open_error(t));
        goto done;
    }
    char buf[65536];
    long n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (do_write(out, buf, n, NULL) != n) break;
    if (n != 0) {
        fail_errno();
        goto done;
    }
    struct timespec ts[2] = {st.st_atim, st.st_mtim};
    futimens(out, ts);
    ok = TRUE;
done:
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    free(f);
    free(t);
    return ok;
}

typedef DWORD (WINAPI *progress_fn)(int64_t, int64_t, int64_t, int64_t, DWORD, DWORD, HANDLE, HANDLE, void *);

WINAPI BOOL k32_CopyFileExW(const WCHAR *from, const WCHAR *to, progress_fn progress, void *data,
                            BOOL *cancel, DWORD flags)
{
    return k32_CopyFileW(from, to, flags & 1);
}

WINAPI BOOL k32_CreateHardLinkW(const WCHAR *name, const WCHAR *existing, void *sa)
{
    char *n = wwin_to_unix(name), *e = wwin_to_unix(existing);
    int r = link(e, n);
    if (r < 0) set_error(errno == EEXIST ? ERROR_ALREADY_EXISTS : open_error(e));
    free(n);
    free(e);
    return r == 0;
}

WINAPI BOOL k32_CreateSymbolicLinkW(const WCHAR *name, const WCHAR *target, DWORD flags)
{
    char *n = wwin_to_unix(name);
    char *t8 = w2u(target, -1);
    char *t = win_to_unix(t8);
    int r = symlink(t, n);
    if (r < 0) set_error(errno == EEXIST ? ERROR_ALREADY_EXISTS : open_error(n));
    free(n);
    free(t8);
    free(t);
    return r == 0;
}

/* ---- finding files ---- */

struct find {
    struct wobj o;
    DIR *dir;
    char *dirpath;      /* Ditto's directory */
    char *mask;         /* the pattern's last part, UTF-8 */
    int single;         /* the pattern named one file: already returned */
    int basic;          /* FindExInfoBasic: no 8.3 name */
    int dirs_only;
    int dots;           /* "." and ".." given so far; a drive's root has neither (2) */
};

static void find_destroy(struct wobj *o)
{
    struct find *f = (struct find *)o;
    if (f->dir) closedir(f->dir);
    free(f->dirpath);
    free(f->mask);
    free(f);
}

/* Windows wildcards: * and ?, without regard to case; "*.*" is everything,
 * and "*." matches names with no dot. */
static int wild(const char *mask, const char *name)
{
    if (!strcmp(mask, "*") || !strcmp(mask, "*.*")) return 1;
    size_t ml = strlen(mask);
    if (ml >= 2 && mask[ml - 1] == '.' && mask[ml - 2] == '*' && !strchr(name, '.')) {
        char *m = strndup(mask, ml - 1);
        int r = fnmatch(m, name, FNM_CASEFOLD) == 0;
        free(m);
        return r;
    }
    return fnmatch(mask, name, FNM_CASEFOLD | FNM_NOESCAPE) == 0;
}

struct find_data {
    DWORD attrs;
    uint32_t ctime[2], atime[2], mtime[2];
    DWORD size_high, size_low, reserved0, reserved1;
    WCHAR name[260];
    WCHAR alt[14];
    DWORD file_type, creator_type;
    WORD finder_flags;
};

static int fill_find(struct find *f, const char *name, struct find_data *d)
{
    char *full = malloc(strlen(f->dirpath) + strlen(name) + 2);
    sprintf(full, "%s/%s", f->dirpath, name);
    struct stat st;
    int r = lstat(full, &st);
    if (r < 0) {
        free(full);
        return -1;
    }
    memset(d, 0, offsetof(struct find_data, name) + sizeof d->name + sizeof d->alt);
    int ltd = link_to_dir(full, &st);
    free(full);
    if (f->dirs_only && !S_ISDIR(st.st_mode) && !ltd) return 1;
    d->attrs = attrs_of(&st, ltd);
    put_ft(d->ctime, ft_of(st.st_ctim));
    put_ft(d->atime, ft_of(st.st_atim));
    put_ft(d->mtime, ft_of(st.st_mtim));
    d->size_high = (uint64_t)st.st_size >> 32;
    d->size_low = (DWORD)st.st_size;
    if (S_ISLNK(st.st_mode)) {
        d->reserved0 = IO_REPARSE_TAG_SYMLINK;
        d->size_high = d->size_low = 0;
    }
    size_t n = utf8_to_utf16(name, strlen(name), d->name, 259, NULL);
    d->name[n] = 0;
    return 0;
}

static int find_next(struct find *f, struct find_data *d)
{
    if (!f->dir) return -1;
    /* Windows lists "." and ".." first, and programs walking folders
       count on it; then the rest in the directory's order */
    while (f->dots < 2) {
        const char *n = f->dots++ ? ".." : ".";
        if (wild(f->mask, n) && fill_find(f, n, d) == 0) return 0;
    }
    struct dirent *de;
    while ((de = readdir(f->dir))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (!wild(f->mask, de->d_name)) continue;
        if (fill_find(f, de->d_name, d) == 0) return 0;
    }
    return -1;
}

WINAPI HANDLE k32_FindFirstFileExW(const WCHAR *pattern, int level, struct find_data *d, int search_op,
                                   void *filter, DWORD flags)
{
    char *u = w2u(pattern, -1);
    /* split "dir\mask" */
    char *sep = NULL;
    for (char *q = u; *q; q++)
        if (*q == '\\' || *q == '/') sep = q;
    char *dirw, *mask;
    int root = 0;
    if (sep) {
        mask = strdup(sep + 1);
        if (sep == u || (sep == u + 2 && u[1] == ':')) {
            sep[1] = 0;
            root = 1;
        } else *sep = 0;
        dirw = strdup(u);
    } else if (u[0] && u[1] == ':') {
        mask = strdup(u + 2);
        dirw = strdup("C:");
    } else {
        mask = strdup(u);
        dirw = strdup(".");
    }
    free(u);
    struct find *f = calloc(1, sizeof *f);
    f->o.refs = 1;
    f->o.destroy = find_destroy;
    f->dirpath = win_to_unix(*dirw ? dirw : ".");
    f->mask = mask;
    f->basic = level == 1;
    f->dirs_only = search_op == 1;
    f->dots = root ? 2 : 0;
    free(dirw);
    if (!*mask) {
        set_error(ERROR_FILE_NOT_FOUND);
        goto fail;
    }
    if (!strpbrk(mask, "*?")) {
        /* one name */
        if (fill_find(f, mask, d) != 0) {
            char *full = malloc(strlen(f->dirpath) + strlen(mask) + 2);
            sprintf(full, "%s/%s", f->dirpath, mask);
            set_error(open_error(full));
            free(full);
            goto fail;
        }
        f->single = 1;
    } else {
        f->dir = opendir(f->dirpath);
        if (!f->dir) {
            set_error(errno == ENOENT || errno == ENOTDIR ? ERROR_PATH_NOT_FOUND : errno_to_win(errno));
            goto fail;
        }
        if (find_next(f, d) < 0) {
            set_error(ERROR_FILE_NOT_FOUND);
            goto fail;
        }
    }
    HANDLE h = h_new(H_DIR_SEARCH, f, -1);
    if (!h) goto fail;
    set_error(0);
    return h;
fail:
    find_destroy(&f->o);
    return INVALID_HANDLE_VALUE;
}

WINAPI HANDLE k32_FindFirstFileW(const WCHAR *pattern, struct find_data *d)
{
    return k32_FindFirstFileExW(pattern, 0, d, 0, NULL, 0);
}

WINAPI BOOL k32_FindNextFileW(HANDLE h, struct find_data *d)
{
    struct find *f = h_obj(h, H_DIR_SEARCH);
    if (!f) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (f->single || find_next(f, d) < 0) {
        set_error(ERROR_NO_MORE_FILES);
        return FALSE;
    }
    return TRUE;
}

/* The ANSI forms (UTF-8 here, as everywhere in winrun): WIN32_FIND_DATAA
 * is the wide one with byte names, 260 and 14 long. */
struct find_data_a {
    DWORD attrs;
    uint32_t ctime[2], atime[2], mtime[2];
    DWORD size_high, size_low, reserved0, reserved1;
    char name[260];
    char alt[14];
};

static void find_to_a(const struct find_data *w, struct find_data_a *a)
{
    memcpy(a, w, offsetof(struct find_data, name));
    char *n = w2u(w->name, -1), *alt = w2u(w->alt, -1);
    snprintf(a->name, sizeof a->name, "%s", n ? n : "");
    snprintf(a->alt, sizeof a->alt, "%s", alt ? alt : "");
    free(n);
    free(alt);
}

WINAPI HANDLE k32_FindFirstFileA(const char *pattern, struct find_data_a *d)
{
    WCHAR *w = u2w(pattern, -1, NULL);
    struct find_data fd;
    HANDLE h = k32_FindFirstFileW(w, &fd);
    free(w);
    if (h != INVALID_HANDLE_VALUE) find_to_a(&fd, d);
    return h;
}

WINAPI BOOL k32_FindNextFileA(HANDLE h, struct find_data_a *d)
{
    struct find_data fd;
    if (!k32_FindNextFileW(h, &fd)) return FALSE;
    find_to_a(&fd, d);
    return TRUE;
}

WINAPI BOOL k32_SetFileAttributesA(const char *name, DWORD a)
{
    WCHAR *w = u2w(name, -1, NULL);
    BOOL r = k32_SetFileAttributesW(w, a);
    free(w);
    return r;
}

WINAPI BOOL k32_RemoveDirectoryA(const char *name)
{
    WCHAR *w = u2w(name, -1, NULL);
    BOOL r = k32_RemoveDirectoryW(w);
    free(w);
    return r;
}

WINAPI BOOL k32_SetCurrentDirectoryA(const char *name)
{
    WCHAR *w = u2w(name, -1, NULL);
    BOOL r = k32_SetCurrentDirectoryW(w);
    free(w);
    return r;
}

WINAPI DWORD k32_GetTempPathA(DWORD cap, char *buf)
{
    WCHAR w[260 + 1];
    DWORD n = k32_GetTempPathW(260 + 1, w);
    if (!n || n > 260) return 0;
    char *u = w2u(w, (long)n);
    if (!u) return 0;
    size_t len = strlen(u);
    if (len + 1 > cap) {
        free(u);
        return (DWORD)len + 1;
    }
    memcpy(buf, u, len + 1);
    free(u);
    return (DWORD)len;
}

WINAPI BOOL k32_FindClose(HANDLE h)
{
    if (!h_get(h, H_DIR_SEARCH)) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return h_close(h);
}

/* ---- the console ---- */

static DWORD in_mode = 0x1f7, out_mode = 0x7;   /* processed, line, echo... ; processed, wrap, VT */
static struct termios saved_tio;
static int saved_tio_ok;

static int console_fd(HANDLE h)
{
    int fd = h_fd(h);
    return fd >= 0 && isatty(fd) ? fd : -1;
}

WINAPI BOOL k32_GetConsoleMode(HANDLE h, DWORD *mode)
{
    int fd = console_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct handle *e = h_get(h, H_FILE);
    int input = e->fd == 0 || (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY;
    *mode = input ? in_mode : out_mode;
    return TRUE;
}

WINAPI BOOL k32_SetConsoleMode(HANDLE h, DWORD mode)
{
    int fd = console_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct handle *e = h_get(h, H_FILE);
    int input = e->fd == 0 || (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY;
    if (!input) {
        out_mode = mode;
        return TRUE;
    }
    in_mode = mode;
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        if (!saved_tio_ok) {
            saved_tio = t;
            saved_tio_ok = 1;
        }
        if (mode & 2) t.c_lflag |= ICANON; else t.c_lflag &= ~ICANON;   /* ENABLE_LINE_INPUT */
        if (mode & 4) t.c_lflag |= ECHO; else t.c_lflag &= ~ECHO;       /* ENABLE_ECHO_INPUT */
        if (mode & 1) t.c_lflag |= ISIG; else t.c_lflag &= ~ISIG;       /* ENABLE_PROCESSED_INPUT */
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &t);
    }
    return TRUE;
}

void w64_console_restore(void)
{
    if (saved_tio_ok) tcsetattr(0, TCSANOW, &saved_tio);
}

WINAPI BOOL k32_WriteConsoleW(HANDLE h, const WCHAR *buf, DWORD n, DWORD *put, void *reserved)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    size_t m = utf16_to_utf8(buf, n, NULL, 0, NULL);
    char *u = malloc(m + 1);
    utf16_to_utf8(buf, n, u, m, NULL);
    long r = do_write(fd, u, m, NULL);
    free(u);
    if (r < 0) return fail_errno();
    if (put) *put = n;
    return TRUE;
}

WINAPI BOOL k32_WriteConsoleA(HANDLE h, const char *buf, DWORD n, DWORD *put, void *reserved)
{
    int fd = h_fd(h);
    long r = do_write(fd, buf, n, NULL);
    if (r < 0) return fail_errno();
    if (put) *put = r;
    return TRUE;
}

/* A console read gives a line with "\r\n", as Windows' does. */
WINAPI BOOL k32_ReadConsoleW(HANDLE h, WCHAR *buf, DWORD n, DWORD *got, void *control)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    static char pending[8];
    static int npending;
    char raw[4096 + 8];
    size_t cap = n / 2;
    if (cap > 4096) cap = 4096;
    if (cap < 4) cap = 4;
    memcpy(raw, pending, npending);
    long r = read(fd, raw + npending, cap - npending);
    if (r < 0) return fail_errno();
    r += npending;
    npending = 0;
    /* keep an incomplete UTF-8 character for next time */
    long end = r;
    for (int k = 1; k <= 3 && k <= end; k++) {
        uint8_t c = raw[end - k];
        if ((c & 0xc0) == 0x80) continue;
        int need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
        if (need > k) {
            npending = k;
            memcpy(pending, raw + end - k, k);
            end -= k;
        }
        break;
    }
    WCHAR *w = malloc((end * 2 + 2) * sizeof(WCHAR));
    size_t k = 0;
    for (long i = 0; i < end;) {
        long j = i;
        while (j < end && raw[j] != '\n') j++;
        k += utf8_to_utf16(raw + i, j - i, w + k, end * 2 - k, NULL);
        if (j < end) {
            if (in_mode & 2) w[k++] = '\r';
            w[k++] = '\n';
            j++;
        }
        i = j;
    }
    if (k > n) k = n;
    memcpy(buf, w, k * 2);
    free(w);
    if (got) *got = k;
    return TRUE;
}

WINAPI BOOL k32_ReadConsoleA(HANDLE h, char *buf, DWORD n, DWORD *got, void *control)
{
    int fd = h_fd(h);
    long r = read(fd, buf, n);
    if (r < 0) return fail_errno();
    if (got) *got = r;
    return TRUE;
}

struct csbi {
    int16_t size_x, size_y, cursor_x, cursor_y;
    WORD attrs;
    int16_t left, top, right, bottom;
    int16_t max_x, max_y;
};

static WORD cur_attr = 7;

WINAPI BOOL k32_GetConsoleScreenBufferInfo(HANDLE h, struct csbi *info)
{
    int fd = console_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct winsize ws = {0};
    if (ioctl(fd, TIOCGWINSZ, &ws) < 0 || !ws.ws_col) {
        ws.ws_col = 80;
        ws.ws_row = 25;
    }
    memset(info, 0, sizeof *info);
    info->size_x = ws.ws_col;
    info->size_y = ws.ws_row;
    info->attrs = cur_attr;
    info->right = ws.ws_col - 1;
    info->bottom = ws.ws_row - 1;
    info->max_x = ws.ws_col;
    info->max_y = ws.ws_row;
    return TRUE;
}

/* Windows colours (1 blue, 2 green, 4 red, 8 bright) as ANSI codes */
WINAPI BOOL k32_SetConsoleTextAttribute(HANDLE h, WORD attr)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    static const int ansi[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    int fg = attr & 15, bg = (attr >> 4) & 15;
    char s[48];
    int n = snprintf(s, sizeof s, "\033[0;%d;%dm", (fg & 8 ? 90 : 30) + ansi[fg & 7], (bg & 8 ? 100 : 40) + ansi[bg & 7]);
    if (attr == 7) n = snprintf(s, sizeof s, "\033[0m");
    if (write(fd, s, n) < 0) return fail_errno();
    cur_attr = attr;
    return TRUE;
}

WINAPI UINT k32_GetConsoleOutputCP(void)
{
    return 65001;
}

WINAPI UINT k32_GetConsoleCP(void)
{
    return 65001;
}

WINAPI BOOL k32_SetConsoleOutputCP(UINT cp)
{
    return TRUE;
}

WINAPI BOOL k32_SetConsoleCP(UINT cp)
{
    return TRUE;
}

typedef BOOL (WINAPI *ctrl_handler)(DWORD type);
ctrl_handler w64_ctrl_handlers[16];
int w64_ctrl_ignore;

WINAPI BOOL k32_SetConsoleCtrlHandler(ctrl_handler fn, BOOL add)
{
    if (!fn) {
        w64_ctrl_ignore = add;      /* NULL: ignore Ctrl+C, or stop ignoring it */
        return TRUE;
    }
    for (int i = 0; i < 16; i++) {
        if (add && !w64_ctrl_handlers[i]) {
            void w64_ctrl_start(void);
            w64_ctrl_start();
            w64_ctrl_handlers[i] = fn;
            return TRUE;
        }
        if (!add && w64_ctrl_handlers[i] == fn) {
            w64_ctrl_handlers[i] = NULL;
            return TRUE;
        }
    }
    return add ? FALSE : TRUE;
}

WINAPI BOOL k32_SetConsoleTitleW(const WCHAR *t)
{
    return TRUE;
}

WINAPI HANDLE k32_GetConsoleWindow(void)
{
    return NULL;
}

void w64_console_input_flush(void);

WINAPI BOOL k32_FlushConsoleInputBuffer(HANDLE h)
{
    int fd = console_fd(h);
    if (fd >= 0) tcflush(fd, TCIFLUSH);
    w64_console_input_flush();
    return TRUE;
}

/* ---- temporary file names, free space, short names, INI files ---- */

#include <sys/statvfs.h>

/* dir\PPPXXXX.tmp; with unique 0 a new, empty file of a free number */
WINAPI UINT k32_GetTempFileNameW(const WCHAR *dir, const WCHAR *prefix, UINT unique, WCHAR *buf)
{
    char *d = w2u(dir, -1), *p = prefix ? w2u(prefix, -1) : strdup("");
    if (!d || !p) {
        free(d);
        free(p);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    p[strlen(p) > 3 ? 3 : strlen(p)] = 0;
    size_t dl = strlen(d);
    const char *sep = dl && (d[dl - 1] == '\\' || d[dl - 1] == '/') ? "" : "\\";
    UINT n = unique & 0xffff, start = n ? n : (UINT)((uint32_t)time(NULL) ^ (uint32_t)getpid()) & 0xffff;
    UINT result = 0;
    for (UINT k = 0; k < 0x10000; k++) {
        n = unique ? unique & 0xffff : ((start + k) & 0xffff ? (start + k) & 0xffff : 1);
        char name[PATH_MAX];
        snprintf(name, sizeof name, "%s%s%s%X.tmp", d, sep, p, n);
        if (unique) {
            result = unique;
        } else {
            char *u = win_to_unix(name);
            int fd = u ? open(u, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644) : -1;
            int e = errno;
            free(u);
            if (fd < 0) {
                if (e == EEXIST) continue;
                errno = e;
                fail_errno();
                break;
            }
            close(fd);
            result = n;
        }
        size_t wl;
        WCHAR *w = u2w(name, -1, &wl);
        if (w) {
            memcpy(buf, w, (wl + 1) * sizeof(WCHAR));
            free(w);
        }
        break;
    }
    free(d);
    free(p);
    return result;
}

WINAPI UINT k32_GetTempFileNameA(const char *dir, const char *prefix, UINT unique, char *buf)
{
    WCHAR *wd = u2w(dir, -1, NULL), *wp = prefix ? u2w(prefix, -1, NULL) : NULL, wb[PATH_MAX];
    UINT r = k32_GetTempFileNameW(wd, wp, unique, wb);
    free(wd);
    free(wp);
    if (r) {
        char *u = w2u(wb, -1);
        strcpy(buf, u ? u : "");
        free(u);
    }
    return r;
}

static int free_space(const WCHAR *root, uint64_t *avail, uint64_t *total, uint64_t *freeb)
{
    char *u = root ? wwin_to_unix(root) : strdup(".");
    struct statvfs v;
    int r = u ? statvfs(u, &v) : -1;
    free(u);
    if (r < 0) return fail_errno(), 0;
    *avail = (uint64_t)v.f_bavail * v.f_frsize;
    *total = (uint64_t)v.f_blocks * v.f_frsize;
    *freeb = (uint64_t)v.f_bfree * v.f_frsize;
    return 1;
}

WINAPI BOOL k32_GetDiskFreeSpaceExW(const WCHAR *root, uint64_t *avail, uint64_t *total, uint64_t *freeb)
{
    uint64_t a, t, f;
    if (!free_space(root, &a, &t, &f)) return FALSE;
    if (avail) *avail = a;
    if (total) *total = t;
    if (freeb) *freeb = f;
    return TRUE;
}

WINAPI BOOL k32_GetDiskFreeSpaceExA(const char *root, uint64_t *avail, uint64_t *total, uint64_t *freeb)
{
    WCHAR *w = root ? u2w(root, -1, NULL) : NULL;
    BOOL r = k32_GetDiskFreeSpaceExW(w, avail, total, freeb);
    free(w);
    return r;
}

/* 4 KiB clusters of 8 sectors; the counts capped at 32 bits, as Windows does */
WINAPI BOOL k32_GetDiskFreeSpaceW(const WCHAR *root, DWORD *spc, DWORD *bps, DWORD *freec, DWORD *totalc)
{
    uint64_t a, t, f;
    if (!free_space(root, &a, &t, &f)) return FALSE;
    if (spc) *spc = 8;
    if (bps) *bps = 512;
    if (freec) *freec = a / 4096 > 0xffffffffu ? 0xffffffffu : (DWORD)(a / 4096);
    if (totalc) *totalc = t / 4096 > 0xffffffffu ? 0xffffffffu : (DWORD)(t / 4096);
    return TRUE;
}

WINAPI BOOL k32_GetDiskFreeSpaceA(const char *root, DWORD *spc, DWORD *bps, DWORD *freec, DWORD *totalc)
{
    WCHAR *w = root ? u2w(root, -1, NULL) : NULL;
    BOOL r = k32_GetDiskFreeSpaceW(w, spc, bps, freec, totalc);
    free(w);
    return r;
}

/* No 8.3 names here: the short and long forms of a path are the path */
static DWORD same_path(const WCHAR *in, WCHAR *out, DWORD cap)
{
    if (!in) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char *u = wwin_to_unix(in);
    struct stat st;
    int ok = u && stat(u, &st) == 0;
    free(u);
    if (!ok) {
        set_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    DWORD n = 0;
    while (in[n]) n++;
    if (n + 1 > cap) return n + 1;
    if (out != in) memmove(out, in, (n + 1) * sizeof(WCHAR));
    return n;
}

WINAPI DWORD k32_GetShortPathNameW(const WCHAR *in, WCHAR *out, DWORD cap) { return same_path(in, out, cap); }
WINAPI DWORD k32_GetLongPathNameW(const WCHAR *in, WCHAR *out, DWORD cap) { return same_path(in, out, cap); }

/* the A forms: paths are already long and short at once here */
static DWORD same_path_a(const char *in, char *out, DWORD cap)
{
    if (!in) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    DWORD n = (DWORD)strlen(in);
    if (n + 1 > cap) return n + 1;
    if (out != in) memmove(out, in, n + 1);
    return n;
}

WINAPI DWORD k32_GetShortPathNameA(const char *in, char *out, DWORD cap) { return same_path_a(in, out, cap); }
WINAPI DWORD k32_GetLongPathNameA(const char *in, char *out, DWORD cap) { return same_path_a(in, out, cap); }

/* CreateDirectoryEx: no attributes to copy from the template (Ditto keeps none of Windows's) */
WINAPI BOOL k32_CreateDirectoryExW(const WCHAR *templ, const WCHAR *name, void *sa)
{
    return k32_CreateDirectoryW(name, sa);
}

/* INI files, as UTF-8 text: [section] lines and key=value lines */
static char *ini_read(const WCHAR *file)
{
    char *u = wwin_to_unix(file);
    FILE *f = u ? fopen(u, "rb") : NULL;
    free(u);
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (s) s[fread(s, 1, (size_t)n, f)] = 0;
    fclose(f);
    if (s && (unsigned char)s[0] == 0xef && (unsigned char)s[1] == 0xbb && (unsigned char)s[2] == 0xbf)
        memmove(s, s + 3, strlen(s + 3) + 1);       /* a UTF-8 byte order mark */
    return s;
}

static char *trim(char *a, char *b)
{
    while (a < b && (*a == ' ' || *a == '\t')) a++;
    while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r')) b--;
    *b = 0;
    return a;
}

WINAPI DWORD k32_GetPrivateProfileStringW(const WCHAR *sec, const WCHAR *key, const WCHAR *def, WCHAR *out, DWORD cap,
                                          const WCHAR *file)
{
    if (!out || !cap) return 0;
    char *s = file ? ini_read(file) : NULL, *usec = sec ? w2u(sec, -1) : NULL, *ukey = key ? w2u(key, -1) : NULL;
    char *found = NULL;
    if (s && usec && ukey) {
        int in = 0;
        for (char *line = s; *line;) {
            char *end = strchr(line, '\n'), *next = end ? end + 1 : line + strlen(line);
            if (!end) end = line + strlen(line);
            char *t = trim(line, end);
            if (*t == '[') {
                char *close = strchr(t, ']');
                if (close) *close = 0;
                in = !strcasecmp(t + 1, usec);
            } else if (in && *t != ';') {
                char *eq = strchr(t, '=');
                if (eq) {
                    char *k = trim(t, eq), *v = trim(eq + 1, eq + 1 + strlen(eq + 1));
                    if (!strcasecmp(k, ukey)) {
                        found = v;
                        break;
                    }
                }
            }
            line = next;
        }
    }
    const WCHAR *src = NULL;
    WCHAR *conv = NULL;
    if (found) src = conv = u2w(found, -1, NULL);
    else src = def;
    DWORD n = 0;
    if (src) while (src[n] && n + 1 < cap) { out[n] = src[n]; n++; }
    out[n] = 0;
    free(conv);
    free(s);
    free(usec);
    free(ukey);
    return n;
}

WINAPI BOOL k32_WritePrivateProfileStringW(const WCHAR *sec, const WCHAR *key, const WCHAR *val, const WCHAR *file)
{
    if (!sec || !file) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char *s = ini_read(file), *usec = w2u(sec, -1), *ukey = key ? w2u(key, -1) : NULL, *uval = val ? w2u(val, -1) : NULL;
    size_t cap = (s ? strlen(s) : 0) + strlen(usec) + (ukey ? strlen(ukey) : 0) + (uval ? strlen(uval) : 0) + 16;
    char *o = malloc(cap);
    size_t on = 0;
    int in = 0, done = !ukey || !uval;              /* a deletion is done once it is skipped */
    int seen = 0;
    for (char *line = s; line && *line;) {
        char *end = strchr(line, '\n'), *next = end ? end + 1 : line + strlen(line);
        if (!end) end = line + strlen(line);
        size_t len = (size_t)(end - line);
        char copy[1024];
        snprintf(copy, sizeof copy, "%.*s", (int)len, line);
        char *t = trim(copy, copy + strlen(copy));
        int keep = 1;
        if (*t == '[') {
            if (in && !done) {                      /* the key was not in the section: add it at its end */
                on += (size_t)sprintf(o + on, "%s=%s\r\n", ukey, uval);
                done = 1;
            }
            char *close = strchr(t, ']');
            if (close) *close = 0;
            in = !strcasecmp(t + 1, usec);
            if (in) {
                seen = 1;
                if (!ukey) keep = 0;                /* the whole section goes */
            }
        } else if (in) {
            char *eq = strchr(t, '=');
            if (!ukey) keep = 0;
            else if (eq && !strcasecmp(trim(t, eq), ukey)) {
                keep = 0;
                if (uval && !done) on += (size_t)sprintf(o + on, "%s=%s\r\n", ukey, uval);
                done = 1;
            }
        }
        if (keep) {
            memcpy(o + on, line, (size_t)(next - line));
            on += (size_t)(next - line);
        }
        line = next;
    }
    if (!done) {
        if (!seen) on += (size_t)sprintf(o + on, "[%s]\r\n", usec);
        on += (size_t)sprintf(o + on, "%s=%s\r\n", ukey, uval);
    }
    char *u = wwin_to_unix(file);
    FILE *f = u ? fopen(u, "wb") : NULL;
    BOOL ok = f && fwrite(o, 1, on, f) == on;
    if (f) fclose(f);
    free(u);
    free(o);
    free(s);
    free(usec);
    free(ukey);
    free(uval);
    if (!ok) set_error(ERROR_ACCESS_DENIED);
    return ok;
}

/* An integer from an INI file: its leading digits (a minus sign first,
   or 0x and hex digits, as Windows reads them), or def when the key is
   not there. */
WINAPI UINT k32_GetPrivateProfileIntW(const WCHAR *sec, const WCHAR *key, int def, const WCHAR *file)
{
    WCHAR buf[64];
    static const WCHAR none[] = { 0 };
    if (!k32_GetPrivateProfileStringW(sec, key, none, buf, 64, file) || !buf[0]) return (UINT)def;
    const WCHAR *p = buf;
    while (*p == ' ' || *p == '\t') p++;
    int neg = *p == '-';
    if (neg) p++;
    unsigned long v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        for (p += 2;; p++) {
            int d = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 :
                    *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
            if (d < 0) break;
            v = v * 16 + (unsigned)d;
        }
    } else {
        for (; *p >= '0' && *p <= '9'; p++) v = v * 10 + (unsigned)(*p - '0');
    }
    return (UINT)(neg ? -(long)v : (long)v);
}

WINAPI UINT k32_GetPrivateProfileIntA(const char *sec, const char *key, int def, const char *file)
{
    WCHAR *s = sec ? u2w(sec, -1, NULL) : NULL, *k = key ? u2w(key, -1, NULL) : NULL, *f = file ? u2w(file, -1, NULL) : NULL;
    UINT r = k32_GetPrivateProfileIntW(s, k, def, f);
    free(s);
    free(k);
    free(f);
    return r;
}

/* CreateFile2: CreateFileW with its attributes and flags in a struct */
struct createfile2_params {
    DWORD size, attributes, flags, qos;
    void *sa;
    HANDLE tmpl;
};

WINAPI HANDLE k32_CreateFile2(const WCHAR *name, DWORD access, DWORD share, DWORD disp,
                              const struct createfile2_params *p)
{
    DWORD flags = p ? p->attributes | p->flags | p->qos : 0;
    return k32_CreateFileW(name, access, share, p ? p->sa : NULL, disp, flags, p ? p->tmpl : NULL);
}

struct copyfile2_params {
    DWORD size, flags;
    BOOL *cancel;
    void *progress, *ctx;
};

#define COPY_FILE_FAIL_IF_EXISTS 1

/* CopyFile2: an HRESULT; the progress callback is not called */
WINAPI LONG k32_CopyFile2(const WCHAR *from, const WCHAR *to, const struct copyfile2_params *p)
{
    if (k32_CopyFileW(from, to, p && (p->flags & COPY_FILE_FAIL_IF_EXISTS))) return 0;
    DWORD e = get_error();
    return e ? (LONG)(0x80070000u | (e & 0xffff)) : (LONG)0x80004005;
}

/* ---- volumes ----
 * Ditto's whole tree is drive C:, one fixed disk. */

static int is_c_root(const WCHAR *root)
{
    if (!root) return 1;            /* the current directory's drive */
    if (root[0] == '\\' || root[0] == '/') return 1;
    return (root[0] == 'C' || root[0] == 'c') && root[1] == ':';
}

WINAPI UINT k32_GetDriveTypeW(const WCHAR *root)
{
    return is_c_root(root) ? 3 : 1;     /* DRIVE_FIXED, DRIVE_NO_ROOT_DIR */
}

WINAPI UINT k32_GetDriveTypeA(const char *root)
{
    WCHAR w[4] = {0};
    for (int i = 0; root && i < 3 && root[i]; i++) w[i] = (unsigned char)root[i];
    return k32_GetDriveTypeW(root ? w : NULL);
}

WINAPI DWORD k32_GetLogicalDrives(void)
{
    return 1u << 2;
}

WINAPI DWORD k32_GetLogicalDriveStringsW(DWORD cap, WCHAR *buf)
{
    static const WCHAR drives[] = {'C', ':', '\\', 0, 0};
    if (cap < 5) return 5;
    memcpy(buf, drives, sizeof drives);
    return 4;
}

static BOOL put_name(const char *s, WCHAR *buf, DWORD cap)
{
    size_t n = strlen(s);
    if (!buf) return TRUE;
    if (cap < n + 1) {
        set_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }
    for (size_t i = 0; i <= n; i++) buf[i] = (unsigned char)s[i];
    return TRUE;
}

WINAPI BOOL k32_GetVolumePathNameW(const WCHAR *path, WCHAR *buf, DWORD cap)
{
    if (!path) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return put_name("C:\\", buf, cap);
}

#define FILE_CASE_SENSITIVE_SEARCH 0x1
#define FILE_CASE_PRESERVED_NAMES 0x2
#define FILE_UNICODE_ON_DISK 0x4
#define FILE_SUPPORTS_HARD_LINKS 0x400000

WINAPI BOOL k32_GetVolumeInformationW(const WCHAR *root, WCHAR *name, DWORD name_cap, DWORD *serial, DWORD *max_comp,
                                      DWORD *flags, WCHAR *fs, DWORD fs_cap)
{
    if (!is_c_root(root)) {
        set_error(ERROR_PATH_NOT_FOUND);
        return FALSE;
    }
    if (name && !put_name("Ditto", name, name_cap)) return FALSE;
    if (fs && !put_name("NTFS", fs, fs_cap)) return FALSE;
    if (serial) *serial = 0x44697474;   /* "Ditt" */
    if (max_comp) *max_comp = 255;
    if (flags) *flags = FILE_CASE_SENSITIVE_SEARCH | FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK |
                        FILE_SUPPORTS_HARD_LINKS;
    return TRUE;
}

WINAPI BOOL k32_GetVolumeInformationByHandleW(HANDLE h, WCHAR *name, DWORD name_cap, DWORD *serial,
                                              DWORD *max_comp, DWORD *flags, WCHAR *fs, DWORD fs_cap)
{
    return k32_GetVolumeInformationW(NULL, name, name_cap, serial, max_comp, flags, fs, fs_cap);
}

/* the native name of drive C: */
WINAPI DWORD k32_QueryDosDeviceW(const WCHAR *dev, WCHAR *buf, DWORD cap)
{
    static const char target[] = "\\Device\\HarddiskVolume1";
    if (dev && !is_c_root(dev)) {
        set_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    const char *s = dev ? target : "C:";
    size_t n = strlen(s);
    if (cap < n + 2) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (size_t i = 0; i <= n; i++) buf[i] = (unsigned char)s[i];
    buf[n + 1] = 0;                 /* a list: two zeros end it */
    return (DWORD)n + 2;
}

WINAPI BOOL k32_GetVolumeNameForVolumeMountPointW(const WCHAR *mount, WCHAR *buf, DWORD cap)
{
    if (!is_c_root(mount)) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return put_name("\\\\?\\Volume{44697474-6f00-0000-0000-000000000001}\\", buf, cap);
}

/* ---- byte-range locks ----
 * POSIX record locks: a range one process locks is locked against the
 * others (not, as on Windows, against this process's other handles).
 * Where the kernel keeps no such locks, a lock is always granted. */

#define LOCKFILE_FAIL_IMMEDIATELY 1
#define LOCKFILE_EXCLUSIVE_LOCK 2
#define ERROR_LOCK_VIOLATION 33
#define ERROR_NOT_LOCKED 158

static BOOL range_lock(HANDLE h, uint64_t off, uint64_t len, int type, int wait)
{
    int fd = h_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct flock fl = {0};
    fl.l_type = (short)type;
    fl.l_whence = SEEK_SET;
    fl.l_start = (off_t)off;
    fl.l_len = len > (uint64_t)INT64_MAX ? 0 : (off_t)len;     /* 0: to the end */
    int r;
    do r = fcntl(fd, wait ? F_SETLKW : F_SETLK, &fl);
    while (r < 0 && errno == EINTR);
    if (r == 0) return TRUE;
    if (errno == ENOSYS || errno == EINVAL || errno == ENOLCK || errno == EOPNOTSUPP) return TRUE;
    if (errno == EAGAIN || errno == EACCES || errno == EDEADLK) {
        set_error(type == F_UNLCK ? ERROR_NOT_LOCKED : ERROR_LOCK_VIOLATION);
        return FALSE;
    }
    return fail_errno();
}

WINAPI BOOL k32_LockFileEx(HANDLE h, DWORD flags, DWORD reserved, DWORD len_lo, DWORD len_hi, struct overlapped *ov)
{
    uint64_t off = ov ? ((uint64_t)ov->offset_high << 32 | ov->offset) : 0;
    uint64_t len = (uint64_t)len_hi << 32 | len_lo;
    BOOL ok = range_lock(h, off, len, (flags & LOCKFILE_EXCLUSIVE_LOCK) ? F_WRLCK : F_RDLCK,
                         !(flags & LOCKFILE_FAIL_IMMEDIATELY));
    if (ok && ov) w64_io_complete(h, ov, STATUS_SUCCESS, 0);
    return ok;
}

WINAPI BOOL k32_UnlockFileEx(HANDLE h, DWORD reserved, DWORD len_lo, DWORD len_hi, struct overlapped *ov)
{
    uint64_t off = ov ? ((uint64_t)ov->offset_high << 32 | ov->offset) : 0;
    return range_lock(h, off, (uint64_t)len_hi << 32 | len_lo, F_UNLCK, 0);
}

WINAPI BOOL k32_LockFile(HANDLE h, DWORD off_lo, DWORD off_hi, DWORD len_lo, DWORD len_hi)
{
    return range_lock(h, (uint64_t)off_hi << 32 | off_lo, (uint64_t)len_hi << 32 | len_lo, F_WRLCK, 0);
}

WINAPI BOOL k32_UnlockFile(HANDLE h, DWORD off_lo, DWORD off_hi, DWORD len_lo, DWORD len_hi)
{
    return range_lock(h, (uint64_t)off_hi << 32 | off_lo, (uint64_t)len_hi << 32 | len_lo, F_UNLCK, 0);
}
