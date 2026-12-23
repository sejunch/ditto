/*
 * iocp.c: I/O that finishes later.  A read on a handle opened for
 * overlapped I/O (FILE_FLAG_OVERLAPPED) from a pipe that has nothing to
 * read yet doesn't wait: ReadFile says ERROR_IO_PENDING, and the read is
 * done here when data comes, by one thread of winrun's that watches
 * every such pipe with poll().  When an operation ends, as soon as it
 * is started or later, it ends the Windows way: the OVERLAPPED gets its
 * status and length, its event is set, and if the handle is tied to an
 * I/O completion port a packet is queued there for
 * GetQueuedCompletionStatus.
 *
 * Completion ports are also queues of their own: anything posted with
 * PostQueuedCompletionStatus comes out of them in order.  Programs that
 * run their I/O on a few threads (Chromium's and Firefox's IPC, for
 * one) wait on a port this way.
 *
 * Writes and reads of disk files finish at once, as before.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "handle.h"
#include "w64.h"

#define STATUS_CANCELLED ((NTSTATUS)0xC0000120)
#define INFINITE 0xFFFFFFFFu
#define WAIT_IO_COMPLETION 0xC0
#define WAIT_TIMEOUT_ERROR 258        /* WAIT_TIMEOUT, as a last error */

struct overlapped {
    uint64_t internal, internal_high;
    uint32_t offset, offset_high;
    HANDLE event;
};

void w64_event_set(HANDLE ev);
int w64_run_apcs(void);

/* ---- completion ports ---- */

struct packet {
    struct packet *next;
    ULONG_PTR key;
    struct overlapped *ov;
    DWORD bytes;
    NTSTATUS status;
};

struct port {
    struct wobj o;
    struct packet *head, *tail;
};

/* One lock and one condition for every port and every pending
 * operation: there are few, and a waiter for an operation's end (in
 * GetOverlappedResult) sleeps on the same condition. */
static pthread_mutex_t io_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t io_cond = PTHREAD_COND_INITIALIZER;

static void port_destroy(struct wobj *o)
{
    struct port *p = (struct port *)o;
    pthread_mutex_lock(&io_lock);
    while (p->head) {
        struct packet *k = p->head;
        p->head = k->next;
        free(k);
    }
    pthread_mutex_unlock(&io_lock);
    free(p);
}

/* which handle is tied to which port, with what key */
#define NBOUND 256
static struct {
    HANDLE h;
    struct port *port;
    ULONG_PTR key;
    int skip_on_success;        /* FILE_SKIP_COMPLETION_PORT_ON_SUCCESS */
} bound[NBOUND];

static int bound_index(HANDLE h)
{
    for (int i = 0; i < NBOUND; i++)
        if (bound[i].h == h && bound[i].port) return i;
    return -1;
}

static void post(struct port *p, ULONG_PTR key, struct overlapped *ov, DWORD bytes, NTSTATUS status)
{
    struct packet *k = calloc(1, sizeof *k);
    if (!k) return;
    k->key = key;
    k->ov = ov;
    k->bytes = bytes;
    k->status = status;
    if (p->tail) p->tail->next = k;
    else p->head = k;
    p->tail = k;
    pthread_cond_broadcast(&io_cond);
}

#define INVALID_HANDLE ((HANDLE)(intptr_t)-1)

WINAPI HANDLE k32_CreateIoCompletionPort(HANDLE file, HANDLE existing, ULONG_PTR key, DWORD threads)
{
    struct port *p;
    HANDLE ret = existing;
    if (existing) {
        p = h_obj(existing, H_PORT);
        if (!p) {
            set_error(ERROR_INVALID_PARAMETER);
            return NULL;
        }
    } else {
        p = calloc(1, sizeof *p);
        if (!p) {
            set_error(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        p->o.refs = 1;
        p->o.destroy = port_destroy;
        ret = h_new(H_PORT, p, -1);
        if (!ret) {
            free(p);
            set_error(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
    }
    if (file == INVALID_HANDLE) return ret;
    if (!h_get(file, H_FILE)) {
        if (!existing) h_close(ret);
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    pthread_mutex_lock(&io_lock);
    int slot = bound_index(file);
    if (slot >= 0) {
        /* a handle is tied to one port for its life */
        pthread_mutex_unlock(&io_lock);
        if (!existing) h_close(ret);
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    for (int i = 0; i < NBOUND && slot < 0; i++)
        if (!bound[i].port) slot = i;
    if (slot < 0) {
        pthread_mutex_unlock(&io_lock);
        if (!existing) h_close(ret);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    __atomic_add_fetch(&p->o.refs, 1, __ATOMIC_SEQ_CST);
    bound[slot].h = file;
    bound[slot].port = p;
    bound[slot].key = key;
    bound[slot].skip_on_success = 0;
    pthread_mutex_unlock(&io_lock);
    return ret;
}

#define FILE_SKIP_COMPLETION_PORT_ON_SUCCESS 1
#define FILE_SKIP_SET_EVENT_ON_HANDLE 2

WINAPI BOOL k32_SetFileCompletionNotificationModes(HANDLE h, BYTE flags)
{
    pthread_mutex_lock(&io_lock);
    int i = bound_index(h);
    if (i >= 0) bound[i].skip_on_success = (flags & FILE_SKIP_COMPLETION_PORT_ON_SUCCESS) != 0;
    pthread_mutex_unlock(&io_lock);
    return TRUE;
}

WINAPI BOOL k32_PostQueuedCompletionStatus(HANDLE h, DWORD bytes, ULONG_PTR key, struct overlapped *ov)
{
    struct port *p = h_obj(h, H_PORT);
    if (!p) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&io_lock);
    post(p, key, ov, bytes, STATUS_SUCCESS);
    pthread_mutex_unlock(&io_lock);
    return TRUE;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* sleep on io_cond (held) until deadline (0: for ever); 0 when it passed */
static int io_wait(uint64_t deadline)
{
    if (!deadline) {
        pthread_cond_wait(&io_cond, &io_lock);
        return 1;
    }
    uint64_t now = now_ns();
    if (now >= deadline) return 0;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t at = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec + (deadline - now);
    ts.tv_sec = at / 1000000000ULL;
    ts.tv_nsec = at % 1000000000ULL;
    pthread_cond_timedwait(&io_cond, &io_lock, &ts);
    return 1;
}

/* take up to max packets; 0 when none came in time (or an APC ran) */
static int take(struct port *p, struct packet **out, int max, DWORD ms, BOOL alertable, int *apc)
{
    uint64_t deadline = ms == INFINITE ? 0 : now_ns() + (uint64_t)ms * 1000000ULL;
    *apc = 0;
    pthread_mutex_lock(&io_lock);
    for (;;) {
        if (p->head) {
            int n = 0;
            while (n < max && p->head) {
                struct packet *k = p->head;
                p->head = k->next;
                if (!p->head) p->tail = NULL;
                out[n++] = k;
            }
            pthread_mutex_unlock(&io_lock);
            return n;
        }
        if (alertable) {
            pthread_mutex_unlock(&io_lock);
            if (w64_run_apcs()) {
                *apc = 1;
                return 0;
            }
            pthread_mutex_lock(&io_lock);
            if (p->head) continue;
        }
        uint64_t until = deadline;
        if (alertable) {
            /* look for APCs again now and then */
            uint64_t soon = now_ns() + 20000000ULL;
            if (!until || soon < until) until = soon;
        }
        io_wait(until);
        if (deadline && !p->head && now_ns() >= deadline) break;
    }
    pthread_mutex_unlock(&io_lock);
    return 0;
}

WINAPI BOOL k32_GetQueuedCompletionStatus(HANDLE h, DWORD *bytes, ULONG_PTR *key, struct overlapped **ov, DWORD ms)
{
    struct port *p = h_obj(h, H_PORT);
    if (!p) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct packet *k;
    int apc;
    if (!take(p, &k, 1, ms, FALSE, &apc)) {
        *ov = NULL;
        set_error(WAIT_TIMEOUT_ERROR);
        return FALSE;
    }
    *bytes = k->bytes;
    *key = k->key;
    *ov = k->ov;
    NTSTATUS s = k->status;
    free(k);
    if (s != STATUS_SUCCESS) {
        set_error(status_to_win(s));
        return FALSE;
    }
    return TRUE;
}

/* OVERLAPPED_ENTRY */
struct ov_entry {
    ULONG_PTR key;
    struct overlapped *ov;
    ULONG_PTR internal;
    DWORD bytes;
};

WINAPI BOOL k32_GetQueuedCompletionStatusEx(HANDLE h, struct ov_entry *e, ULONG n, ULONG *got, DWORD ms,
                                            BOOL alertable)
{
    struct port *p = h_obj(h, H_PORT);
    if (!p || !n) {
        set_error(p ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return FALSE;
    }
    struct packet *ks[64];
    int apc;
    int k = take(p, ks, n > 64 ? 64 : (int)n, ms, alertable, &apc);
    *got = (ULONG)k;
    if (!k) {
        set_error(apc ? WAIT_IO_COMPLETION : WAIT_TIMEOUT_ERROR);
        return FALSE;
    }
    for (int i = 0; i < k; i++) {
        e[i].key = ks[i]->key;
        e[i].ov = ks[i]->ov;
        e[i].internal = (ULONG_PTR)(uint32_t)ks[i]->status;
        e[i].bytes = ks[i]->bytes;
        free(ks[i]);
    }
    return TRUE;
}

/* ---- the end of an operation ---- */

/* An operation on h has ended (sync: in the call that started it).  The
 * low bit of the OVERLAPPED's event says not to queue a packet. */
static void complete_locked(HANDLE h, struct overlapped *ov, NTSTATUS status, DWORD n, int sync)
{
    ov->internal_high = n;
    __atomic_store_n(&ov->internal, (uint64_t)(uint32_t)status, __ATOMIC_RELEASE);
    HANDLE ev = (HANDLE)((uintptr_t)ov->event & ~(uintptr_t)1);
    int no_packet = ((uintptr_t)ov->event & 1) != 0;
    if (ev) w64_event_set(ev);
    int i = bound_index(h);
    if (i >= 0 && !no_packet && !(sync && status == STATUS_SUCCESS && bound[i].skip_on_success))
        post(bound[i].port, bound[i].key, ov, n, status);
    pthread_cond_broadcast(&io_cond);
}

void w64_io_complete(HANDLE h, void *ov, NTSTATUS status, DWORD n)
{
    pthread_mutex_lock(&io_lock);
    complete_locked(h, ov, status, n, 1);
    pthread_mutex_unlock(&io_lock);
}

/* ---- operations that wait ----
 * A read of an overlapped pipe, or any operation another part of winrun
 * leaves here (w64_io_later: a socket's receive, send, accept or
 * connect), waits until poll() says its descriptor is ready; then it is
 * tried again, and ends when it doesn't say "not yet". */

struct pending {
    struct pending *next;
    HANDLE h;
    int fd;
    const int *fdp;             /* or the descriptor here (it may change: an accept, then a receive) */
    short events;               /* what to poll for */
    void *buf;                  /* a read of buf, n (when act is NULL) */
    DWORD n;
    struct overlapped *ov;
    int (*act)(void *ctx, NTSTATUS *st, DWORD *n);  /* try it: 1 when it has ended */
    void *ctx;                  /* act's, freed with the operation */
    void (*ended)(void *ctx, NTSTATUS st, DWORD n); /* called as it ends (its completion routine), or NULL */
};

/* an operation is over: its OVERLAPPED, port and routine (io_lock held) */
static void finish_locked(struct pending *p, NTSTATUS st, DWORD n)
{
    complete_locked(p->h, p->ov, st, n, 0);
    if (p->ended) p->ended(p->ctx, st, n);
    free(p->ctx);
    free(p);
}

static struct pending *pendings;
static int wake_fds[2] = {-1, -1};
static pthread_once_t engine_once = PTHREAD_ONCE_INIT;

static void wake_engine(void)
{
    char c = 1;
    if (wake_fds[1] >= 0 && write(wake_fds[1], &c, 1) < 0) {
    }
}

static void *engine(void *arg)
{
    struct pollfd fds[257];
    struct pending *who[257];
    for (;;) {
        pthread_mutex_lock(&io_lock);
        int n = 1;
        fds[0].fd = wake_fds[0];
        fds[0].events = POLLIN;
        for (struct pending *p = pendings; p && n < 257; p = p->next) {
            fds[n].fd = p->fdp ? *p->fdp : p->fd;
            fds[n].events = p->events;
            fds[n].revents = 0;
            who[n++] = p;
        }
        pthread_mutex_unlock(&io_lock);
        fds[0].revents = 0;
        int r = poll(fds, (nfds_t)n, -1);
        if (r < 0) continue;
        if (fds[0].revents) {
            char buf[64];
            while (read(wake_fds[0], buf, sizeof buf) == (ssize_t)sizeof buf) {
            }
        }
        pthread_mutex_lock(&io_lock);
        for (int i = 1; i < n; i++) {
            if (!fds[i].revents) continue;
            /* still pending (not cancelled since the poll)? */
            struct pending **pp = &pendings;
            while (*pp && *pp != who[i]) pp = &(*pp)->next;
            if (!*pp) continue;
            struct pending *p = *pp;
            if (p->act) {
                NTSTATUS st = STATUS_SUCCESS;
                DWORD done = 0;
                if (!p->act(p->ctx, &st, &done)) continue;
                *pp = p->next;
                finish_locked(p, st, done);
                continue;
            }
            long got;
            do got = read(p->fd, p->buf, p->n);
            while (got < 0 && errno == EINTR);
            if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            *pp = p->next;
            NTSTATUS st = STATUS_SUCCESS;
            if (got < 0) st = errno == EPIPE || errno == ECONNRESET ? STATUS_PIPE_BROKEN : errno_to_status(errno);
            else if (got == 0 && p->n) st = STATUS_PIPE_BROKEN;      /* the writer has gone */
            finish_locked(p, st, got > 0 ? (DWORD)got : 0);
        }
        pthread_mutex_unlock(&io_lock);
    }
    return NULL;
}

static void engine_start(void)
{
    if (pipe2(wake_fds, O_CLOEXEC | O_NONBLOCK) < 0) return;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 64 << 10);
    if (pthread_create(&t, &a, engine, NULL)) {
        close(wake_fds[0]);
        close(wake_fds[1]);
        wake_fds[0] = wake_fds[1] = -1;
    }
    pthread_attr_destroy(&a);
}

/* ReadFile on an overlapped pipe with nothing to read yet: 1 when the
 * read is left pending here (ov says STATUS_PENDING), 0 when it should be
 * done now (there is data, or the other end has gone) */
int w64_io_read_later(HANDLE h, int fd, void *buf, DWORD n, void *ovp)
{
    struct pollfd pf = {fd, POLLIN, 0};
    if (poll(&pf, 1, 0) != 0) return 0;
    pthread_once(&engine_once, engine_start);
    if (wake_fds[0] < 0) return 0;
    struct pending *p = calloc(1, sizeof *p);
    if (!p) return 0;
    struct overlapped *ov = ovp;
    p->h = h;
    p->fd = fd;
    p->events = POLLIN;
    p->buf = buf;
    p->n = n;
    p->ov = ov;
    ov->internal_high = 0;
    __atomic_store_n(&ov->internal, (uint64_t)STATUS_PENDING, __ATOMIC_RELEASE);
    HANDLE ev = (HANDLE)((uintptr_t)ov->event & ~(uintptr_t)1);
    if (ev) {
        WINAPI BOOL k32_ResetEvent(HANDLE e);
        k32_ResetEvent(ev);
    }
    pthread_mutex_lock(&io_lock);
    p->next = pendings;
    pendings = p;
    pthread_mutex_unlock(&io_lock);
    wake_engine();
    return 1;
}

/* Leave an operation on h to finish when *fdp is ready for events: act is
 * tried then (under winrun's I/O lock: it must not wait) and ends it by
 * returning 1 with its status and length.  ctx (malloc'd) is act's and
 * ended's, freed after.  0 if it can't wait here (nothing is taken). */
int w64_io_later(HANDLE h, const int *fdp, short events, void *ovp, int (*act)(void *ctx, NTSTATUS *st, DWORD *n),
                 void *ctx, void (*ended)(void *ctx, NTSTATUS st, DWORD n))
{
    pthread_once(&engine_once, engine_start);
    if (wake_fds[0] < 0) return 0;
    struct pending *p = calloc(1, sizeof *p);
    if (!p) return 0;
    struct overlapped *ov = ovp;
    p->h = h;
    p->fdp = fdp;
    p->events = events;
    p->ov = ov;
    p->act = act;
    p->ctx = ctx;
    p->ended = ended;
    ov->internal_high = 0;
    __atomic_store_n(&ov->internal, (uint64_t)STATUS_PENDING, __ATOMIC_RELEASE);
    HANDLE ev = (HANDLE)((uintptr_t)ov->event & ~(uintptr_t)1);
    if (ev) {
        WINAPI BOOL k32_ResetEvent(HANDLE e);
        k32_ResetEvent(ev);
    }
    pthread_mutex_lock(&io_lock);
    p->next = pendings;
    pendings = p;
    pthread_mutex_unlock(&io_lock);
    wake_engine();
    return 1;
}

/* end the pending operations on h (ov NULL: all of them) as cancelled */
static int cancel(HANDLE h, struct overlapped *ov)
{
    int n = 0;
    pthread_mutex_lock(&io_lock);
    for (struct pending **pp = &pendings; *pp;) {
        struct pending *p = *pp;
        if (p->h == h && (!ov || p->ov == ov)) {
            *pp = p->next;
            finish_locked(p, STATUS_CANCELLED, 0);
            n++;
        } else {
            pp = &p->next;
        }
    }
    pthread_mutex_unlock(&io_lock);
    if (n) wake_engine();
    return n;
}

WINAPI BOOL k32_CancelIo(HANDLE h)
{
    cancel(h, NULL);
    return TRUE;
}

WINAPI BOOL k32_CancelIoEx(HANDLE h, struct overlapped *ov)
{
    if (cancel(h, ov)) return TRUE;
    set_error(1168);                    /* ERROR_NOT_FOUND: nothing of that is pending */
    return FALSE;
}

WINAPI BOOL k32_CancelSynchronousIo(HANDLE thread)
{
    set_error(1168);
    return FALSE;
}

/* the handle is closing: its reads end, and it leaves its port */
void w64_io_forget(HANDLE h)
{
    cancel(h, NULL);
    pthread_mutex_lock(&io_lock);
    int i = bound_index(h);
    struct port *p = NULL;
    if (i >= 0) {
        p = bound[i].port;
        bound[i].port = NULL;
        bound[i].h = NULL;
    }
    pthread_mutex_unlock(&io_lock);
    if (p && !__atomic_sub_fetch(&p->o.refs, 1, __ATOMIC_SEQ_CST)) port_destroy(&p->o);
}

/* whether ov's operation is still going on */
static int is_pending(struct overlapped *ov)
{
    return (NTSTATUS)__atomic_load_n(&ov->internal, __ATOMIC_ACQUIRE) == STATUS_PENDING;
}

WINAPI BOOL k32_GetOverlappedResultEx(HANDLE h, struct overlapped *ov, DWORD *n, DWORD ms, BOOL alertable)
{
    if (is_pending(ov)) {
        if (!ms) {
            set_error(996);             /* ERROR_IO_INCOMPLETE */
            return FALSE;
        }
        uint64_t deadline = ms == INFINITE ? 0 : now_ns() + (uint64_t)ms * 1000000ULL;
        pthread_mutex_lock(&io_lock);
        while (is_pending(ov)) {
            if (alertable) {
                pthread_mutex_unlock(&io_lock);
                if (w64_run_apcs()) {
                    set_error(WAIT_IO_COMPLETION);
                    return FALSE;
                }
                pthread_mutex_lock(&io_lock);
            }
            uint64_t until = deadline;
            if (alertable && (!until || until > now_ns() + 20000000ULL)) until = now_ns() + 20000000ULL;
            if (!io_wait(until) && deadline && now_ns() >= deadline) break;
        }
        pthread_mutex_unlock(&io_lock);
        if (is_pending(ov)) {
            set_error(WAIT_TIMEOUT_ERROR);
            return FALSE;
        }
    }
    if (n) *n = (DWORD)ov->internal_high;
    if ((NTSTATUS)ov->internal != STATUS_SUCCESS) {
        set_error(status_to_win((NTSTATUS)ov->internal));
        return FALSE;
    }
    return TRUE;
}

WINAPI BOOL k32_GetOverlappedResult(HANDLE h, struct overlapped *ov, DWORD *n, BOOL wait)
{
    return k32_GetOverlappedResultEx(h, ov, n, wait ? INFINITE : 0, FALSE);
}

/* an operation that was pending ends (a ConnectNamedPipe's client came) */
void w64_io_complete_later(HANDLE h, void *ov, NTSTATUS status, DWORD n)
{
    pthread_mutex_lock(&io_lock);
    complete_locked(h, ov, status, n, 0);
    pthread_mutex_unlock(&io_lock);
}
