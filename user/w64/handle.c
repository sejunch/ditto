/*
 * handle.c: Windows handles, and errors.
 *
 * A handle is an index into one table, times four, as on Windows (so
 * the low two bits are free).  Each entry says what it is: a file (a
 * Linux fd), a directory search, a thread, a mutex, an event, a file
 * mapping and so on.  The standard handles are files on fds 0, 1 and 2.
 *
 * The last error is per thread, in the TEB, where Windows keeps it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#include "w64.h"
#include "handle.h"

#define NHANDLES 4096

static struct handle table[NHANDLES];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static HANDLE std_handles[3];

HANDLE h_new(enum h_kind kind, void *obj, int fd)
{
    pthread_mutex_lock(&lock);
    for (int i = 1; i < NHANDLES; i++) {
        if (table[i].kind == H_FREE) {
            table[i].kind = kind;
            table[i].obj = obj;
            table[i].fd = fd;
            table[i].refs = 1;
            table[i].flags = 0;
            pthread_mutex_unlock(&lock);
            return (HANDLE)(uintptr_t)(i * 4);
        }
    }
    pthread_mutex_unlock(&lock);
    set_error(ERROR_TOO_MANY_OPEN_FILES);
    return NULL;
}

static int index_of(HANDLE h)
{
    uintptr_t v = (uintptr_t)h;
    if (v & 3 || v / 4 >= NHANDLES || v == 0) return -1;
    return v / 4;
}

HANDLE h_install(HANDLE at, enum h_kind kind, void *obj, int fd, int flags)
{
    if (!at) {
        HANDLE h = h_new(kind, obj, fd);
        if (h) h_get(h, H_FREE)->flags = flags;
        return h;
    }
    int i = index_of(at);
    pthread_mutex_lock(&lock);
    if (i < 0 || table[i].kind != H_FREE) {
        pthread_mutex_unlock(&lock);
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    table[i].kind = kind;
    table[i].obj = obj;
    table[i].fd = fd;
    table[i].refs = 1;
    table[i].flags = flags;
    pthread_mutex_unlock(&lock);
    return at;
}

int h_inheritable(HANDLE *out, int max)
{
    int n = 0;
    pthread_mutex_lock(&lock);
    for (int i = 1; i < NHANDLES && n < max; i++)
        if (table[i].kind != H_FREE && (table[i].flags & HF_INHERIT)) out[n++] = (HANDLE)(uintptr_t)(i * 4);
    pthread_mutex_unlock(&lock);
    return n;
}

/* SECURITY_ATTRIBUTES: nLength, lpSecurityDescriptor, bInheritHandle at 16 */
void h_inherit_sa(HANDLE h, const void *sa)
{
    struct handle *e = h_get(h, H_FREE);
    if (e && sa && *(const int32_t *)((const uint8_t *)sa + 16)) e->flags |= HF_INHERIT;
}

struct handle *h_get(HANDLE h, enum h_kind kind)
{
    int i = index_of(h);
    if (i < 0 || table[i].kind == H_FREE || (kind != H_FREE && table[i].kind != kind)) return NULL;
    return &table[i];
}

int h_fd(HANDLE h)
{
    struct handle *e = h_get(h, H_FILE);
    return e ? e->fd : -1;
}

void *h_obj(HANDLE h, enum h_kind kind)
{
    struct handle *e = h_get(h, kind);
    return e ? e->obj : NULL;
}

void h_release_obj(struct handle *e);
void h_ref_obj(struct handle *e);

BOOL h_close(HANDLE h)
{
    if (h == PSEUDO_PROCESS || h == PSEUDO_THREAD) return TRUE;
    pthread_mutex_lock(&lock);
    int i = index_of(h);
    if (i < 0 || table[i].kind == H_FREE) {
        pthread_mutex_unlock(&lock);
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (table[i].flags & HF_PROTECT) {
        pthread_mutex_unlock(&lock);
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct handle e = table[i];
    table[i].kind = H_FREE;
    table[i].flags = 0;
    for (int s = 0; s < 3; s++)
        if (std_handles[s] == h) std_handles[s] = NULL;
    pthread_mutex_unlock(&lock);
    if (e.kind == H_FILE) {
        void w64_io_forget(HANDLE h);       /* iocp.c: its pending reads end */
        w64_io_forget(h);
        void w64_pipe_closed(HANDLE h);     /* file.c: a named pipe instance ends */
        if (e.fd >= 0) w64_pipe_closed(h);
    }
    if (e.kind == H_FILE && e.fd >= 0) close(e.fd);
    h_release_obj(&e);
    return TRUE;
}

HANDLE h_dup(HANDLE h)
{
    struct handle *e = h_get(h, H_FREE);
    if (!e) {
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    int fd = -1;
    if (e->kind == H_FILE && (fd = fcntl(e->fd, F_DUPFD_CLOEXEC, 3)) < 0) {
        fail_errno();
        return NULL;
    }
    h_ref_obj(e);
    HANDLE n = h_new(e->kind, e->obj, fd);
    if (n) {
        struct handle *ne = h_get(n, H_FREE);
        ne->flags = e->flags & ~(HF_INHERIT | HF_PROTECT);
    }
    return n;
}

static pthread_once_t std_once = PTHREAD_ONCE_INIT;

static void std_init(void)
{
    for (int i = 0; i < 3; i++)
        std_handles[i] = fcntl(i, F_GETFD) >= 0 ? h_new(H_FILE, NULL, i) : NULL;
}

HANDLE h_std(int which)
{
    pthread_once(&std_once, std_init);
    return std_handles[which];
}

void h_set_std(int which, HANDLE h)
{
    h_std(0);
    std_handles[which] = h;
}

/* ---- errors ---- */

void set_error(DWORD e)
{
    w64_teb()->last_error = e;
}

DWORD get_error(void)
{
    return w64_teb()->last_error;
}

DWORD errno_to_win(int e)
{
    switch (e) {
    case 0: return ERROR_SUCCESS;
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EISDIR: return ERROR_ACCESS_DENIED;
    case EROFS: return ERROR_WRITE_PROTECT;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case EBADF: return ERROR_INVALID_HANDLE;
    case ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case EINVAL: return ERROR_INVALID_PARAMETER;
    case ENOSPC: return ERROR_DISK_FULL;
    case EMFILE: case ENFILE: return ERROR_TOO_MANY_OPEN_FILES;
    case ENAMETOOLONG: return ERROR_FILENAME_EXCED_RANGE;
    case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
    case EPIPE: return ERROR_BROKEN_PIPE;
    case ENOSYS: return ERROR_CALL_NOT_IMPLEMENTED;
    case ETIMEDOUT: return ERROR_TIMEOUT;
    case EBUSY: return ERROR_SHARING_VIOLATION;
    case ELOOP: return ERROR_CANT_RESOLVE_FILENAME;
    case EAGAIN: return ERROR_NO_DATA;
    default: return ERROR_INVALID_FUNCTION;
    }
}

NTSTATUS errno_to_status(int e)
{
    switch (e) {
    case EBADF: return STATUS_INVALID_HANDLE;
    case EACCES: case EPERM: return STATUS_ACCESS_DENIED;
    case EPIPE: return STATUS_PIPE_BROKEN;
    case ENOSPC: return STATUS_DISK_FULL;
    case EINVAL: return STATUS_INVALID_PARAMETER;
    default: return (NTSTATUS)0xC0000185;    /* STATUS_IO_DEVICE_ERROR */
    }
}

DWORD status_to_win(NTSTATUS s)
{
    switch ((uint32_t)s) {
    case 0: return 0;
    case 0xC0000008: return ERROR_INVALID_HANDLE;
    case 0xC0000022: return ERROR_ACCESS_DENIED;
    case 0xC000014B: return ERROR_BROKEN_PIPE;
    case 0xC00000B1: return ERROR_NO_DATA;
    case 0xC0000011: return ERROR_HANDLE_EOF;
    case 0xC000007F: return ERROR_DISK_FULL;
    case 0xC000000D: return ERROR_INVALID_PARAMETER;
    case 0xC0000034: return ERROR_FILE_NOT_FOUND;
    case 0xC0000002: return ERROR_CALL_NOT_IMPLEMENTED;
    case 0x102: return ERROR_TIMEOUT;
    default: return 317;    /* ERROR_MR_MID_NOT_FOUND, as Windows answers for unknown ones */
    }
}

BOOL fail_errno(void)
{
    set_error(errno_to_win(errno));
    return FALSE;
}

void h_ref_obj(struct handle *e)
{
    struct wobj *o = e->obj;
    if (o) __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
}

void h_release_obj(struct handle *e)
{
    struct wobj *o = e->obj;
    if (o && !__atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST) && o->destroy) o->destroy(o);
}
