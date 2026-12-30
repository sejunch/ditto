/*
 * sync.c: threads, thread-local and fiber-local storage, and the ways
 * Windows threads wait for each other: critical sections, slim
 * reader/writer locks, condition variables, WaitOnAddress, and the
 * kernel objects (events, mutexes, semaphores, threads, waitable timers)
 * that WaitForSingleObject and WaitForMultipleObjects wait on.
 *
 * The lock-shaped ones (critical sections, SRW locks, condition
 * variables, WaitOnAddress) live in the program's own memory and are
 * built on futexes.  The kernel objects share one mutex and one
 * condition variable: any change to any of them wakes every waiter,
 * which then looks again.  That is simple and correct, if not fast with
 * many threads.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "w64.h"
#include "handle.h"
#include "xproc.h"

#define WAIT_OBJECT_0 0
#define WAIT_ABANDONED 0x80
#define WAIT_IO_COMPLETION 0xC0
#define WAIT_TIMEOUT 0x102
#define WAIT_FAILED 0xFFFFFFFFu
#define INFINITE 0xFFFFFFFFu

/* our own fields at the end of each TEB */
struct teb_private {
    void **fls;                     /* fiber-local values, by index */
    struct thread *thread;
    struct apc *apcs;
};
#define TP(t) ((struct teb_private *)((uint8_t *)(t) + TEB_SIZE - 64))

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_PRIVATE_FLAG 128

static long futex(void *addr, int op, int val, const struct timespec *ts)
{
    return syscall(SYS_futex, addr, op | FUTEX_PRIVATE_FLAG, val, ts, NULL, 0);
}

static struct timespec *rel_ts(DWORD ms, struct timespec *ts)
{
    if (ms == INFINITE) return NULL;
    ts->tv_sec = ms / 1000;
    ts->tv_nsec = (ms % 1000) * 1000000L;
    return ts;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* ---- thread-local storage ---- */

#define TLS_SLOTS (TLS_MINIMUM_AVAILABLE + TLS_EXPANSION_SLOTS)
/* Slot 0 starts taken: on Windows the system DLLs always hold the first
 * slots, so programs never get index 0, and some (Rust's std among them)
 * use 0 to mean "not allocated yet" and stop if TlsAlloc returns it. */
static uint8_t tls_used[TLS_SLOTS] = { [0] = 1 };
static pthread_mutex_t tls_lock = PTHREAD_MUTEX_INITIALIZER;

WINAPI DWORD k32_TlsAlloc(void)
{
    pthread_mutex_lock(&tls_lock);
    for (int i = 0; i < TLS_SLOTS; i++) {
        if (!tls_used[i]) {
            tls_used[i] = 1;
            pthread_mutex_unlock(&tls_lock);
            return i;
        }
    }
    pthread_mutex_unlock(&tls_lock);
    set_error(ERROR_NO_MORE_ITEMS);
    return 0xFFFFFFFF;
}

static void **tls_slot(DWORD i, int create)
{
    struct teb *t = w64_teb();
    if (i < TLS_MINIMUM_AVAILABLE) return &t->tls_slots[i];
    if (i >= TLS_SLOTS) return NULL;
    if (!t->tls_expansion_slots) {
        if (!create) return NULL;
        t->tls_expansion_slots = calloc(TLS_EXPANSION_SLOTS, sizeof(void *));
    }
    return &t->tls_expansion_slots[i - TLS_MINIMUM_AVAILABLE];
}

WINAPI BOOL k32_TlsFree(DWORD i)
{
    if (i >= TLS_SLOTS || !tls_used[i]) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    tls_used[i] = 0;
    void **s = tls_slot(i, 0);
    if (s) *s = NULL;
    return TRUE;
}

WINAPI void *k32_TlsGetValue(DWORD i)
{
    if (i >= TLS_SLOTS) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    void **s = tls_slot(i, 0);
    set_error(0);
    return s ? *s : NULL;
}

WINAPI BOOL k32_TlsSetValue(DWORD i, void *v)
{
    void **s = tls_slot(i, 1);
    if (!s) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *s = v;
    return TRUE;
}

/* fiber-local storage: TLS with a destructor per index */
typedef void (WINAPI *fls_callback)(void *);
#define FLS_SLOTS 128
static fls_callback fls_cb[FLS_SLOTS];
static uint8_t fls_used[FLS_SLOTS];

WINAPI DWORD k32_FlsAlloc(fls_callback cb)
{
    pthread_mutex_lock(&tls_lock);
    for (int i = 0; i < FLS_SLOTS; i++) {
        if (!fls_used[i]) {
            fls_used[i] = 1;
            fls_cb[i] = cb;
            pthread_mutex_unlock(&tls_lock);
            return i;
        }
    }
    pthread_mutex_unlock(&tls_lock);
    set_error(ERROR_NO_MORE_ITEMS);
    return 0xFFFFFFFF;
}

static void **fls_values(int create)
{
    struct teb_private *p = TP(w64_teb());
    if (!p->fls && create) p->fls = calloc(FLS_SLOTS, sizeof(void *));
    return p->fls;
}

WINAPI void *k32_FlsGetValue(DWORD i)
{
    if (i >= FLS_SLOTS) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    void **v = fls_values(0);
    set_error(0);
    return v ? v[i] : NULL;
}

WINAPI BOOL k32_FlsSetValue(DWORD i, void *val)
{
    if (i >= FLS_SLOTS || !fls_used[i]) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    fls_values(1)[i] = val;
    return TRUE;
}

WINAPI BOOL k32_FlsFree(DWORD i)
{
    if (i >= FLS_SLOTS || !fls_used[i]) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    void **v = fls_values(0);
    if (v && v[i] && fls_cb[i]) fls_cb[i](v[i]);
    if (v) v[i] = NULL;
    fls_used[i] = 0;
    return TRUE;
}

void fls_thread_exit(struct teb *t)
{
    void **v = TP(t)->fls;
    if (!v) return;
    for (int i = 0; i < FLS_SLOTS; i++) {
        if (v[i] && fls_cb[i]) {
            void *x = v[i];
            v[i] = NULL;
            fls_cb[i](x);
        }
    }
}

/* ---- kernel objects ---- */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void g_init(void)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cond, &a);
}

struct event {
    struct wobj o;
    int manual, signaled;
    int sh;         /* shared with other processes: its registry slot + 1 (its state is there) */
};

struct mutex {
    struct wobj o;
    long owner;     /* thread id, 0 when free */
    int count;
    int abandoned;
    int sh;
};

struct semaphore {
    struct wobj o;
    long count, max;
    int sh;
};

struct thread {
    struct wobj o;
    pthread_t pt;
    long tid;
    int done;
    DWORD code;
    int suspended;
    DWORD (WINAPI *fn)(void *);
    void *arg;
    size_t stack;
    struct teb *teb;
    struct thread *live_next;   /* the threads OpenThread can find */
    int prio_rel, prio_boost;   /* SetThreadPriority's value; MMCSS (see "priorities") */
    int prio_fix;               /* it must not keep its creator's Linux priority */
};

static struct thread *live_threads;     /* under g_lock */

struct timer {
    struct wobj o;
    int manual, signaled;
    uint64_t due;           /* CLOCK_MONOTONIC ns; 0 when not set */
    uint64_t period;        /* ns */
    /* a completion routine, queued to the thread that set the timer */
    void *apc_fn, *apc_arg;
    struct teb *apc_teb;
    uint64_t apc_due;       /* 0: none to come */
    int apc_linked;
    struct timer *apc_next; /* apc_timers */
};
static void apc_timer_unlink(struct timer *t);
static int apc_waiting(struct teb *self, uint64_t *next);
static struct timer *apc_timers;          /* the timers with a completion routine (below) */

static void plain_destroy(struct wobj *o)
{
    free(o);
}

static void changed(void)
{
    pthread_cond_broadcast(&g_cond);
}

static HANDLE new_obj(enum h_kind k, struct wobj *o)
{
    pthread_once(&g_once, g_init);
    o->refs = 1;
    if (!o->destroy) o->destroy = plain_destroy;
    HANDLE h = h_new(k, o, -1);
    if (!h) free(o);
    return h;
}


/* ---- objects other processes see ----
 * An event, mutex or semaphore made with a name, or passed to another
 * process (inherited by a child, duplicated into another process),
 * keeps its state in the registry that every winrun process maps
 * (xproc.c), where `sh` (slot + 1) finds it.  Changing it takes the
 * registry's lock inside g_lock, and rings the other processes that use
 * it; their watcher threads wake their waiters, who look again.  When
 * the registry can't be used, a name is known in this process only. */

static void sync_poke(void)
{
    pthread_once(&g_once, g_init);
    pthread_mutex_lock(&g_lock);
    changed();
    pthread_mutex_unlock(&g_lock);
}

static int shared_ok(void)
{
    if (!xs_ready()) return 0;
    xs_set_poke(sync_poke);
    return 1;
}

static int *sh_of(struct handle *e)
{
    switch (e->kind) {
    case H_EVENT: return &((struct event *)e->obj)->sh;
    case H_MUTEX: return &((struct mutex *)e->obj)->sh;
    case H_SEMAPHORE: return &((struct semaphore *)e->obj)->sh;
    default: return NULL;
    }
}

static void event_destroy(struct wobj *o)
{
    struct event *e = (struct event *)o;
    if (e->sh) xs_unuse(e->sh - 1);
    free(e);
}

static void mutex_destroy(struct wobj *o)
{
    struct mutex *m = (struct mutex *)o;
    if (m->sh) xs_unuse(m->sh - 1);
    free(m);
}

static void semaphore_destroy(struct wobj *o)
{
    struct semaphore *s = (struct semaphore *)o;
    if (s->sh) xs_unuse(s->sh - 1);
    free(s);
}

/* this process's object for a registry slot it uses already */
static struct wobj *shared_obj(enum h_kind k, int slot)
{
    struct wobj *o = NULL;
    if (k == H_EVENT) {
        struct event *e = calloc(1, sizeof *e);
        if (e) e->sh = slot + 1, e->o.destroy = event_destroy, o = &e->o;
    } else if (k == H_MUTEX) {
        struct mutex *m = calloc(1, sizeof *m);
        if (m) m->sh = slot + 1, m->o.destroy = mutex_destroy, o = &m->o;
    } else if (k == H_SEMAPHORE) {
        struct semaphore *s = calloc(1, sizeof *s);
        if (s) s->sh = slot + 1, s->o.destroy = semaphore_destroy, o = &s->o;
    }
    if (o) o->refs = 1;
    else xs_unuse(slot);
    return o;
}

static HANDLE shared_handle(enum h_kind k, int slot)
{
    struct wobj *o = shared_obj(k, slot);
    if (!o) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    pthread_once(&g_once, g_init);
    HANDLE h = h_new(k, o, -1);
    if (!h) o->destroy(o);
    return h;
}

/* Create*: 1 when the registry answered (*h is the handle, or NULL with
 * the error set), 0 to make the object in this process only */
static int create_shared(enum h_kind k, const WCHAR *name, const int32_t *init, void *sa, HANDLE *h)
{
    if (!name || !*name || !shared_ok()) return 0;
    int existed;
    uint32_t gen;
    int slot = xs_create(k, XS_CLS_OBJECT, name, &existed, &gen, init);
    if (slot == -1) return 0;
    if (slot == -2) {
        *h = NULL;
        set_error(ERROR_INVALID_HANDLE);    /* the name is another kind's */
        return 1;
    }
    *h = shared_handle(k, slot);
    if (*h) {
        h_inherit_sa(*h, sa);
        set_error(existed ? ERROR_ALREADY_EXISTS : 0);
    }
    return 1;
}

/* the object passed to another process: its state moves to the registry */
int w64_sync_export(struct handle *e, struct xfer *x)
{
    pthread_once(&g_once, g_init);
    if (!shared_ok()) return ERROR_NOT_SUPPORTED;
    pthread_mutex_lock(&g_lock);
    int *sh = sh_of(e);
    if (!sh) {
        pthread_mutex_unlock(&g_lock);
        return ERROR_INVALID_HANDLE;
    }
    if (!*sh) {
        int32_t init[4] = {0};
        if (e->kind == H_EVENT) {
            struct event *ev = e->obj;
            init[0] = ev->manual, init[1] = ev->signaled;
        } else if (e->kind == H_MUTEX) {
            struct mutex *m = e->obj;
            if (m->owner) init[0] = m->count, init[1] = (int32_t)m->owner, init[2] = getpid();
        } else {
            struct semaphore *s = e->obj;
            init[0] = (int32_t)s->count, init[1] = (int32_t)s->max;
        }
        int existed;
        uint32_t gen;
        int slot = xs_create(e->kind, 0, NULL, &existed, &gen, init);
        if (slot < 0) {
            pthread_mutex_unlock(&g_lock);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        *sh = slot + 1;
    }
    x->a = *sh - 1;
    xs_lock();
    x->b = xs_obj(*sh - 1)->gen;
    xs_unlock();
    pthread_mutex_unlock(&g_lock);
    return 0;
}

struct wobj *w64_sync_import(const struct xfer *x)
{
    pthread_once(&g_once, g_init);
    if (!shared_ok() || xs_use((int)x->a, (uint32_t)x->b)) return NULL;
    return shared_obj((enum h_kind)x->kind, (int)x->a);
}

/* Is the thread that holds a shared mutex still there? */
static int thread_alive(pid_t pid, long tid)
{
    return syscall(SYS_tgkill, pid, tid, 0) == 0 || errno != ESRCH;
}

/* ---- named objects in this process only ----
 * Without the registry, an event, mutex or semaphore made with a name can
 * be opened again by that name by this process. */

#define NNAMED 256
static struct {
    WCHAR *name;
    enum h_kind kind;
    struct wobj *obj;
} named[NNAMED];

static int wsame_name(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* a new handle to the object of that name, or NULL; *other: the name is
 * taken by an object of another kind (call with g_lock held) */
static HANDLE named_open(enum h_kind k, const WCHAR *name, int *other)
{
    if (other) *other = 0;
    if (!name || !*name) return NULL;
    for (int i = 0; i < NNAMED; i++) {
        if (!named[i].name || !wsame_name(named[i].name, name)) continue;
        if (named[i].kind != k) {
            if (other) *other = 1;
            return NULL;
        }
        __atomic_add_fetch(&named[i].obj->refs, 1, __ATOMIC_SEQ_CST);
        HANDLE h = h_new(k, named[i].obj, -1);
        if (!h) __atomic_sub_fetch(&named[i].obj->refs, 1, __ATOMIC_SEQ_CST);
        return h;
    }
    return NULL;
}

static void named_keep(enum h_kind k, const WCHAR *name, HANDLE h)
{
    if (!name || !*name || !h) return;
    struct wobj *o = h_obj(h, k);
    size_t n = wlen(name);
    for (int i = 0; i < NNAMED && o; i++) {
        if (named[i].name) continue;
        named[i].name = malloc((n + 1) * sizeof(WCHAR));
        if (!named[i].name) return;
        memcpy(named[i].name, name, (n + 1) * sizeof(WCHAR));
        named[i].kind = k;
        named[i].obj = o;
        __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
        return;
    }
}

static pthread_mutex_t named_lock = PTHREAD_MUTEX_INITIALIZER;

/* Create*: the existing object of that name with ERROR_ALREADY_EXISTS,
 * or NULL (and *bad set when the name is another kind's) */
static HANDLE named_existing(enum h_kind k, const WCHAR *name, int *bad)
{
    int other;
    HANDLE h = named_open(k, name, &other);
    *bad = other;
    if (other) set_error(ERROR_INVALID_HANDLE);
    if (h) set_error(ERROR_ALREADY_EXISTS);
    return h;
}

static HANDLE open_named(enum h_kind k, const WCHAR *name, BOOL inherit)
{
    if (name && *name && shared_ok()) {
        uint32_t gen;
        int slot = xs_open(k, XS_CLS_OBJECT, name, &gen);
        if (slot == -2) {
            set_error(ERROR_INVALID_HANDLE);
            return NULL;
        }
        if (slot >= 0) {
            HANDLE h = shared_handle(k, slot);
            if (h && inherit) h_get(h, H_FREE)->flags |= HF_INHERIT;
            return h;
        }
    }
    pthread_mutex_lock(&named_lock);
    int other;
    HANDLE h = named_open(k, name, &other);
    pthread_mutex_unlock(&named_lock);
    if (!h) set_error(other ? ERROR_INVALID_HANDLE : ERROR_FILE_NOT_FOUND);
    else if (inherit) h_get(h, H_FREE)->flags |= HF_INHERIT;
    return h;
}

static HANDLE open_named_a(enum h_kind k, const char *name, BOOL inherit)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = open_named(k, w, inherit);
    free(w);
    return h;
}

WINAPI HANDLE k32_OpenEventW(DWORD access, BOOL inherit, const WCHAR *name) { return open_named(H_EVENT, name, inherit); }
WINAPI HANDLE k32_OpenEventA(DWORD access, BOOL inherit, const char *name) { return open_named_a(H_EVENT, name, inherit); }
WINAPI HANDLE k32_OpenMutexW(DWORD access, BOOL inherit, const WCHAR *name) { return open_named(H_MUTEX, name, inherit); }
WINAPI HANDLE k32_OpenMutexA(DWORD access, BOOL inherit, const char *name) { return open_named_a(H_MUTEX, name, inherit); }
WINAPI HANDLE k32_OpenSemaphoreW(DWORD access, BOOL inherit, const WCHAR *name)
{
    return open_named(H_SEMAPHORE, name, inherit);
}
WINAPI HANDLE k32_OpenSemaphoreA(DWORD access, BOOL inherit, const char *name)
{
    return open_named_a(H_SEMAPHORE, name, inherit);
}

WINAPI HANDLE k32_CreateEventW(void *sa, BOOL manual, BOOL initial, const WCHAR *name)
{
    HANDLE h;
    int32_t init[4] = {manual != 0, initial != 0};
    if (create_shared(H_EVENT, name, init, sa, &h)) return h;
    int bad;
    pthread_mutex_lock(&named_lock);
    h = named_existing(H_EVENT, name, &bad);
    if (!h && !bad) {
        struct event *e = calloc(1, sizeof *e);
        e->manual = manual;
        e->signaled = initial;
        e->o.destroy = event_destroy;
        h = new_obj(H_EVENT, &e->o);
        named_keep(H_EVENT, name, h);
        set_error(0);
    }
    pthread_mutex_unlock(&named_lock);
    h_inherit_sa(h, sa);
    return h;
}

WINAPI HANDLE k32_CreateEventA(void *sa, BOOL manual, BOOL initial, const char *name)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = k32_CreateEventW(sa, manual, initial, w);
    free(w);
    return h;
}

WINAPI HANDLE k32_CreateEventExW(void *sa, const WCHAR *name, DWORD flags, DWORD access)
{
    return k32_CreateEventW(sa, flags & 1, flags & 2, name);
}

static BOOL event_op(HANDLE h, int v)
{
    struct event *e = h_obj(h, H_EVENT);
    if (!e) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&g_lock);
    if (e->sh) {
        xs_lock();
        xs_obj(e->sh - 1)->v[1] = v;
        if (v) xs_ring_locked(e->sh - 1);
        xs_unlock();
    } else {
        e->signaled = v;
    }
    changed();
    pthread_mutex_unlock(&g_lock);
    return TRUE;
}

void w64_event_set(HANDLE h)
{
    if (h_get(h, H_EVENT)) event_op(h, 1);
}

WINAPI BOOL k32_SetEvent(HANDLE h)
{
    return event_op(h, 1);
}

WINAPI BOOL k32_ResetEvent(HANDLE h)
{
    return event_op(h, 0);
}

/* PulseEvent: set, let the waiters run, reset.  Windows itself says a
 * waiter can miss a pulse (it is kept for old programs), and so it can here. */
WINAPI BOOL k32_PulseEvent(HANDLE h)
{
    if (!event_op(h, 1)) return FALSE;
    sched_yield();
    return event_op(h, 0);
}

WINAPI HANDLE k32_CreateMutexW(void *sa, BOOL owned, const WCHAR *name)
{
    HANDLE h;
    int32_t init[4] = {0};
    if (owned) init[0] = 1, init[1] = (int32_t)syscall(SYS_gettid), init[2] = getpid();
    if (create_shared(H_MUTEX, name, init, sa, &h)) {
        /* an existing mutex is not taken, as on Windows */
        return h;
    }
    int bad;
    pthread_mutex_lock(&named_lock);
    h = named_existing(H_MUTEX, name, &bad);
    if (!h && !bad) {
        struct mutex *m = calloc(1, sizeof *m);
        if (owned) {
            m->owner = syscall(SYS_gettid);
            m->count = 1;
        }
        m->o.destroy = mutex_destroy;
        h = new_obj(H_MUTEX, &m->o);
        named_keep(H_MUTEX, name, h);
        set_error(0);
    }
    pthread_mutex_unlock(&named_lock);
    h_inherit_sa(h, sa);
    return h;
}

WINAPI HANDLE k32_CreateMutexA(void *sa, BOOL owned, const char *name)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = k32_CreateMutexW(sa, owned, w);
    free(w);
    return h;
}

WINAPI HANDLE k32_CreateMutexExW(void *sa, const WCHAR *name, DWORD flags, DWORD access)
{
    return k32_CreateMutexW(sa, flags & 1, name);   /* CREATE_MUTEX_INITIAL_OWNER */
}

WINAPI BOOL k32_ReleaseMutex(HANDLE h)
{
    struct mutex *m = h_obj(h, H_MUTEX);
    if (!m) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    long me = syscall(SYS_gettid);
    pthread_mutex_lock(&g_lock);
    if (m->sh) {
        xs_lock();
        struct xs_obj *s = xs_obj(m->sh - 1);
        int mine = s->v[1] == me && s->v[2] == getpid();
        if (mine && !--s->v[0]) {
            s->v[1] = s->v[2] = 0;
            xs_ring_locked(m->sh - 1);
        }
        xs_unlock();
        if (!mine) {
            pthread_mutex_unlock(&g_lock);
            set_error(ERROR_NOT_OWNER);
            return FALSE;
        }
    } else {
        if (m->owner != me) {
            pthread_mutex_unlock(&g_lock);
            set_error(ERROR_NOT_OWNER);
            return FALSE;
        }
        if (!--m->count) m->owner = 0;
    }
    changed();
    pthread_mutex_unlock(&g_lock);
    return TRUE;
}

WINAPI HANDLE k32_CreateSemaphoreW(void *sa, LONG initial, LONG max, const WCHAR *name)
{
    if (max <= 0 || initial < 0 || initial > max) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    HANDLE h;
    int32_t init[4] = {initial, max};
    if (create_shared(H_SEMAPHORE, name, init, sa, &h)) return h;
    int bad;
    pthread_mutex_lock(&named_lock);
    h = named_existing(H_SEMAPHORE, name, &bad);
    if (!h && !bad) {
        struct semaphore *s = calloc(1, sizeof *s);
        s->count = initial;
        s->max = max;
        s->o.destroy = semaphore_destroy;
        h = new_obj(H_SEMAPHORE, &s->o);
        named_keep(H_SEMAPHORE, name, h);
        set_error(0);
    }
    pthread_mutex_unlock(&named_lock);
    h_inherit_sa(h, sa);
    return h;
}

WINAPI HANDLE k32_CreateSemaphoreA(void *sa, LONG initial, LONG max, const char *name)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = k32_CreateSemaphoreW(sa, initial, max, w);
    free(w);
    return h;
}

WINAPI HANDLE k32_CreateSemaphoreExW(void *sa, LONG initial, LONG max, const WCHAR *name, DWORD f, DWORD a)
{
    return k32_CreateSemaphoreW(sa, initial, max, name);
}

WINAPI BOOL k32_ReleaseSemaphore(HANDLE h, LONG n, LONG *prev)
{
    struct semaphore *s = h_obj(h, H_SEMAPHORE);
    if (!s) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&g_lock);
    if (s->sh) {
        xs_lock();
        struct xs_obj *o = xs_obj(s->sh - 1);
        int ok = n > 0 && (long)o->v[0] + n <= o->v[1];
        if (ok) {
            if (prev) *prev = o->v[0];
            o->v[0] += n;
            xs_ring_locked(s->sh - 1);
        }
        xs_unlock();
        if (!ok) {
            pthread_mutex_unlock(&g_lock);
            set_error(298);     /* ERROR_TOO_MANY_POSTS */
            return FALSE;
        }
    } else {
        if (n <= 0 || s->count + n > s->max) {
            pthread_mutex_unlock(&g_lock);
            set_error(298);     /* ERROR_TOO_MANY_POSTS */
            return FALSE;
        }
        if (prev) *prev = s->count;
        s->count += n;
    }
    changed();
    pthread_mutex_unlock(&g_lock);
    return TRUE;
}

static void timer_destroy(struct wobj *o)
{
    struct timer *t = (struct timer *)o;
    pthread_mutex_lock(&g_lock);
    if (t->apc_linked) apc_timer_unlink(t);
    pthread_mutex_unlock(&g_lock);
    free(t);
}

WINAPI HANDLE k32_CreateWaitableTimerExW(void *sa, const WCHAR *name, DWORD flags, DWORD access)
{
    struct timer *t = calloc(1, sizeof *t);
    if (!t) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    t->manual = flags & 1;
    t->o.destroy = timer_destroy;
    set_error(0);
    return new_obj(H_TIMER, &t->o);
}

WINAPI HANDLE k32_CreateWaitableTimerW(void *sa, BOOL manual, const WCHAR *name)
{
    return k32_CreateWaitableTimerExW(sa, name, manual ? 1 : 0, 0);
}

WINAPI BOOL k32_SetWaitableTimer(HANDLE h, const int64_t *due, LONG period, void *fn, void *arg, BOOL resume)
{
    struct timer *t = h_obj(h, H_TIMER);
    if (!t) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_once(&g_once, g_init);
    uint64_t when;
    if (*due < 0) {
        when = now_ns() + (uint64_t)(-*due) * 100;
    } else {
        struct timespec rt;
        clock_gettime(CLOCK_REALTIME, &rt);
        int64_t now_ft = unix_to_filetime(rt.tv_sec, rt.tv_nsec);
        int64_t d = *due - now_ft;
        when = now_ns() + (d > 0 ? (uint64_t)d * 100 : 0);
    }
    pthread_mutex_lock(&g_lock);
    t->due = when ? when : 1;
    t->period = period > 0 ? (uint64_t)period * 1000000 : 0;
    t->signaled = 0;
    if (fn) {
        t->apc_fn = fn;
        t->apc_arg = arg;
        t->apc_teb = w64_teb();
        t->apc_due = t->due;
        if (!t->apc_linked) {
            t->apc_next = apc_timers;
            apc_timers = t;
            t->apc_linked = 1;
        }
    } else if (t->apc_linked) {
        apc_timer_unlink(t);
    }
    changed();
    pthread_mutex_unlock(&g_lock);
    return TRUE;
}

WINAPI BOOL k32_SetWaitableTimerEx(HANDLE h, const int64_t *due, LONG period, void *fn, void *arg, void *ctx,
                                   ULONG delay)
{
    return k32_SetWaitableTimer(h, due, period, fn, arg, FALSE);
}

WINAPI BOOL k32_CancelWaitableTimer(HANDLE h)
{
    struct timer *t = h_obj(h, H_TIMER);
    if (!t) return FALSE;
    pthread_mutex_lock(&g_lock);
    t->due = 0;
    if (t->apc_linked) apc_timer_unlink(t);
    pthread_mutex_unlock(&g_lock);
    return TRUE;
}

/* Under g_lock: is it signaled?  Consume it if so (auto-reset events,
 * mutexes, semaphores, auto timers).  *wake_at gets the next time a
 * timer goes off. */
static int try_take(struct handle *e, int take, uint64_t *wake_at, int *abandoned)
{
    switch (e->kind) {
    case H_EVENT: {
        struct event *ev = e->obj;
        if (ev->sh) {
            struct xs_obj *s = xs_obj(ev->sh - 1);
            if (!s->v[1]) return 0;
            if (take && !s->v[0]) s->v[1] = 0;
            return 1;
        }
        if (!ev->signaled) return 0;
        if (take && !ev->manual) ev->signaled = 0;
        return 1;
    }
    case H_MUTEX: {
        struct mutex *m = e->obj;
        long me = syscall(SYS_gettid);
        if (m->sh) {
            struct xs_obj *s = xs_obj(m->sh - 1);
            if (s->v[1] && !(s->v[1] == me && s->v[2] == getpid())) {
                if (thread_alive(s->v[2], s->v[1])) return 0;
                if (abandoned) *abandoned = 1;
                s->v[0] = s->v[1] = s->v[2] = 0;
            }
            if (take) {
                s->v[0]++;
                s->v[1] = (int32_t)me;
                s->v[2] = getpid();
            }
            return 1;
        }
        if (m->owner && m->owner != me) {
            /* a thread that ended while holding it abandons it */
            if (syscall(SYS_tgkill, getpid(), m->owner, 0) == 0 || errno != ESRCH) return 0;
            if (abandoned) *abandoned = 1;
            m->owner = 0;
            m->count = 0;
        }
        if (take) {
            m->owner = me;
            m->count++;
        }
        return 1;
    }
    case H_SEMAPHORE: {
        struct semaphore *s = e->obj;
        if (s->sh) {
            struct xs_obj *o = xs_obj(s->sh - 1);
            if (!o->v[0]) return 0;
            if (take) o->v[0]--;
            return 1;
        }
        if (!s->count) return 0;
        if (take) s->count--;
        return 1;
    }
    case H_THREAD:
        return ((struct thread *)e->obj)->done;
    case H_TIMER: {
        struct timer *t = e->obj;
        if (t->signaled) {
            if (take && !t->manual) t->signaled = 0;
            return 1;
        }
        if (!t->due) return 0;
        uint64_t now = now_ns();
        if (now >= t->due) {
            t->due = t->period ? t->due + t->period : 0;
            if (t->manual || !take) t->signaled = 1;
            return 1;
        }
        if (!*wake_at || t->due < *wake_at) *wake_at = t->due;
        return 0;
    }
    case H_PROCESS: {
        int w64_proc_done(void *obj);
        return w64_proc_done(e->obj);
    }
    case H_FILE:
        return 1;       /* file handles are signaled when no I/O is pending: always, here */
    default:
        return -1;
    }
}

int w64_run_apcs(void);

static DWORD wait_many(DWORD n, const HANDLE *hs, BOOL all, DWORD ms, BOOL alertable)
{
    pthread_once(&g_once, g_init);
    if (n == 0 || n > 64) {
        set_error(ERROR_INVALID_PARAMETER);
        return WAIT_FAILED;
    }
    struct handle *e[64];
    struct handle self_thread;
    int shared = 0;         /* some are in the registry: look at them under its lock */
    for (DWORD i = 0; i < n; i++) {
        if (hs[i] == PSEUDO_THREAD || hs[i] == PSEUDO_PROCESS) {
            /* waiting on oneself never ends */
            self_thread.kind = H_PROCESS;
            e[i] = &self_thread;
            continue;
        }
        e[i] = h_get(hs[i], H_FREE);
        if (!e[i]) {
            set_error(ERROR_INVALID_HANDLE);
            return WAIT_FAILED;
        }
        int *sh = sh_of(e[i]);
        if (sh && *sh) shared = 1;
    }
    uint64_t deadline = ms == INFINITE ? 0 : now_ns() + (uint64_t)ms * 1000000;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        if (alertable) {
            pthread_mutex_unlock(&g_lock);
            if (w64_run_apcs()) return WAIT_IO_COMPLETION;
            pthread_mutex_lock(&g_lock);
        }
        if (!shared) {
            /* one may have become shared since (passed to another process) */
            for (DWORD i = 0; i < n && !shared; i++) {
                int *sh = e[i] != &self_thread ? sh_of(e[i]) : NULL;
                if (sh && *sh) shared = 1;
            }
        }
        if (shared) xs_lock();
        uint64_t wake_at = 0;
        int abandoned = 0;
        if (all) {
            DWORD ready = 0;
            for (DWORD i = 0; i < n; i++) {
                int r = try_take(e[i], 0, &wake_at, &abandoned);
                if (r < 0) goto bad;
                ready += r;
            }
            if (ready == n) {
                for (DWORD i = 0; i < n; i++) try_take(e[i], 1, &wake_at, &abandoned);
                if (shared) xs_unlock();
                changed();
                pthread_mutex_unlock(&g_lock);
                return abandoned ? WAIT_ABANDONED : WAIT_OBJECT_0;
            }
        } else {
            for (DWORD i = 0; i < n; i++) {
                int r = try_take(e[i], 1, &wake_at, &abandoned);
                if (r < 0) goto bad;
                if (r) {
                    if (shared) xs_unlock();
                    pthread_mutex_unlock(&g_lock);
                    return (abandoned ? WAIT_ABANDONED : WAIT_OBJECT_0) + i;
                }
            }
        }
        if (shared) xs_unlock();
        uint64_t now = now_ns();
        if (deadline && now >= deadline) {
            pthread_mutex_unlock(&g_lock);
            return WAIT_TIMEOUT;
        }
        uint64_t until = deadline;
        if (wake_at && (!until || wake_at < until)) until = wake_at;
        /* look again now and then: a thread holding a mutex may have died,
         * and an APC may have been queued */
        uint64_t poll = now + (alertable ? 20000000ULL : 200000000ULL);
        if (!until || poll < until) until = poll;
        if (alertable) {
            uint64_t next;
            if (apc_waiting(w64_teb(), &next)) continue;        /* queued since it looked */
            if (next && next < until) until = next;
        }
        struct timespec ts = {until / 1000000000ULL, until % 1000000000ULL};
        pthread_cond_timedwait(&g_cond, &g_lock, &ts);
    }
bad:
    if (shared) xs_unlock();
    pthread_mutex_unlock(&g_lock);
    set_error(ERROR_INVALID_HANDLE);
    return WAIT_FAILED;
}

WINAPI DWORD k32_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable)
{
    return wait_many(1, &h, FALSE, ms, alertable);
}

WINAPI DWORD k32_WaitForSingleObject(HANDLE h, DWORD ms)
{
    return wait_many(1, &h, FALSE, ms, FALSE);
}

WINAPI DWORD k32_WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms)
{
    return wait_many(n, hs, all, ms, FALSE);
}

WINAPI DWORD k32_WaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, BOOL all, DWORD ms, BOOL alertable)
{
    return wait_many(n, hs, all, ms, alertable);
}

/* ---- APCs ----
 * Each thread's queue (in its TEB, under g_lock) holds the completion
 * routines of ReadFileEx and WriteFileEx, the functions QueueUserAPC
 * gives it, and a waitable timer's routine once that timer has gone off.
 * They run when the thread waits alertably; a wait going on is woken
 * (g_cond) when one is queued. */

typedef void (WINAPI *completion_fn)(DWORD err, DWORD n, void *ov);
typedef void (WINAPI *papcfunc)(ULONG_PTR);
typedef void (WINAPI *timer_apc_fn)(void *arg, DWORD low, DWORD high);

struct apc {
    completion_fn io;
    papcfunc user;
    timer_apc_fn timer;
    DWORD err, n;           /* timer: the time it went off, low and high */
    void *ov;
    ULONG_PTR arg;
    struct apc *next;
};

static void apc_append(struct teb *t, struct apc *a)       /* g_lock held */
{
    struct apc **pp = &TP(t)->apcs;
    while (*pp) pp = &(*pp)->next;
    *pp = a;
    changed();
}

/* The timers with a completion routine, under g_lock: the routine is
 * queued to the thread that set the timer when it looks for its APCs
 * after the time has come. */
static void apc_timer_unlink(struct timer *t)               /* g_lock held */
{
    for (struct timer **pp = &apc_timers; *pp; pp = &(*pp)->apc_next)
        if (*pp == t) {
            *pp = t->apc_next;
            break;
        }
    t->apc_due = 0;
    t->apc_linked = 0;
}

/* g_lock held: queue the routines of self's timers that have gone off;
 * the time the next one goes off comes back (0: none) */
static uint64_t apc_timers_due(struct teb *self)
{
    uint64_t now = now_ns(), next = 0;
    for (struct timer *t = apc_timers, *n; t; t = n) {
        n = t->apc_next;
        if (t->apc_teb != self || !t->apc_due) continue;
        if (t->apc_due <= now) {
            struct apc *a = calloc(1, sizeof *a);
            if (a) {
                struct timespec rt;
                clock_gettime(CLOCK_REALTIME, &rt);
                uint64_t ft = (uint64_t)unix_to_filetime(rt.tv_sec, rt.tv_nsec);
                a->timer = t->apc_fn;
                a->ov = t->apc_arg;
                a->err = (DWORD)ft;
                a->n = (DWORD)(ft >> 32);
                apc_append(self, a);
            }
            if (t->period) t->apc_due = now + t->period;
            else {
                apc_timer_unlink(t);
                continue;
            }
        }
        if (!next || t->apc_due < next) next = t->apc_due;
    }
    return next;
}

static int apc_waiting(struct teb *self, uint64_t *next)    /* g_lock held */
{
    uint64_t n = apc_timers_due(self);
    if (next) *next = n;
    return TP(self)->apcs != NULL;
}

void w64_queue_apc_io(completion_fn fn, DWORD err, DWORD n, void *ov)
{
    if (!fn) return;
    struct apc *a = calloc(1, sizeof *a);
    if (!a) return;
    a->io = fn;
    a->err = err;
    a->n = n;
    a->ov = ov;
    pthread_once(&g_once, g_init);
    pthread_mutex_lock(&g_lock);
    apc_append(w64_teb(), a);
    pthread_mutex_unlock(&g_lock);
}

int w64_run_apcs(void)
{
    struct teb *self = w64_teb();
    struct teb_private *p = TP(self);
    int ran = 0;
    pthread_once(&g_once, g_init);
    pthread_mutex_lock(&g_lock);
    apc_timers_due(self);
    while (p->apcs) {
        struct apc *a = p->apcs;
        p->apcs = a->next;
        pthread_mutex_unlock(&g_lock);
        if (a->io) a->io(a->err, a->n, a->ov);
        else if (a->timer) a->timer(a->ov, a->err, a->n);
        else a->user(a->arg);
        free(a);
        ran = 1;
        pthread_mutex_lock(&g_lock);
    }
    pthread_mutex_unlock(&g_lock);
    return ran;
}

/* To this thread or another of the process's; a thread made suspended
 * runs its APCs before its start routine, as on Windows. */
WINAPI DWORD k32_QueueUserAPC(papcfunc fn, HANDLE thread, ULONG_PTR arg)
{
    struct thread *th = NULL;
    if (thread != PSEUDO_THREAD && !(th = h_obj(thread, H_THREAD))) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    if (!fn) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    struct apc *a = calloc(1, sizeof *a);
    if (!a) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    a->user = fn;
    a->arg = arg;
    pthread_once(&g_once, g_init);
    pthread_mutex_lock(&g_lock);
    struct teb *t = th ? th->teb : w64_teb();
    if (!t || (th && th->done)) {
        pthread_mutex_unlock(&g_lock);
        free(a);
        set_error(31);                  /* ERROR_GEN_FAILURE: the thread has ended */
        return 0;
    }
    apc_append(t, a);
    pthread_mutex_unlock(&g_lock);
    return 1;
}

/* ---- sleeping ---- */

WINAPI void k32_Sleep(DWORD ms)
{
    if (!ms) {
        sched_yield();
        return;
    }
    struct timespec ts, rem;
    rel_ts(ms, &ts);
    if (ms == INFINITE) {
        for (;;) pause();
    }
    while (nanosleep(&ts, &rem) < 0 && errno == EINTR) ts = rem;
}

WINAPI DWORD k32_SleepEx(DWORD ms, BOOL alertable)
{
    if (!alertable) {
        k32_Sleep(ms);
        return 0;
    }
    pthread_once(&g_once, g_init);
    uint64_t deadline = ms == INFINITE ? 0 : now_ns() + (uint64_t)ms * 1000000ULL;
    if (!ms) sched_yield();
    for (;;) {
        if (w64_run_apcs()) return WAIT_IO_COMPLETION;
        uint64_t now = now_ns();
        if (deadline && now >= deadline) return 0;
        pthread_mutex_lock(&g_lock);
        uint64_t next, until = deadline, poll = now + 200000000ULL;
        if (!apc_waiting(w64_teb(), &next)) {
            if (next && (!until || next < until)) until = next;
            if (!until || poll < until) until = poll;
            struct timespec ts = {until / 1000000000ULL, until % 1000000000ULL};
            pthread_cond_timedwait(&g_cond, &g_lock, &ts);
        }
        pthread_mutex_unlock(&g_lock);
    }
}

WINAPI BOOL k32_SwitchToThread(void)
{
    sched_yield();
    return TRUE;
}

/* ---- critical sections (40 bytes: debug info, lock word, recursion,
 * owner, semaphore, spin count) ---- */

struct critsec {
    void *debug;
    int32_t lock;       /* 0 free, 1 held, 2 held with waiters */
    int32_t recursion;
    uint64_t owner;
    void *sem;
    uint64_t spin;
};

WINAPI void k32_InitializeCriticalSection(struct critsec *c)
{
    memset(c, 0, sizeof *c);
}

WINAPI BOOL k32_InitializeCriticalSectionAndSpinCount(struct critsec *c, DWORD spin)
{
    memset(c, 0, sizeof *c);
    c->spin = spin;
    return TRUE;
}

WINAPI BOOL k32_InitializeCriticalSectionEx(struct critsec *c, DWORD spin, DWORD flags)
{
    return k32_InitializeCriticalSectionAndSpinCount(c, spin);
}

WINAPI void k32_DeleteCriticalSection(struct critsec *c)
{
}

static long my_tid(void)
{
    return (long)w64_teb()->client_tid;
}

WINAPI void k32_EnterCriticalSection(struct critsec *c)
{
    long me = my_tid();
    if (c->owner == (uint64_t)me) {
        c->recursion++;
        return;
    }
    int v = 0;
    if (!__atomic_compare_exchange_n(&c->lock, &v, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (v != 2) v = __atomic_exchange_n(&c->lock, 2, __ATOMIC_ACQUIRE);
        while (v) {
            futex(&c->lock, FUTEX_WAIT, 2, NULL);
            v = __atomic_exchange_n(&c->lock, 2, __ATOMIC_ACQUIRE);
        }
    }
    c->owner = me;
    c->recursion = 1;
}

WINAPI BOOL k32_TryEnterCriticalSection(struct critsec *c)
{
    long me = my_tid();
    if (c->owner == (uint64_t)me) {
        c->recursion++;
        return TRUE;
    }
    int v = 0;
    if (!__atomic_compare_exchange_n(&c->lock, &v, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return FALSE;
    c->owner = me;
    c->recursion = 1;
    return TRUE;
}

WINAPI void k32_LeaveCriticalSection(struct critsec *c)
{
    if (--c->recursion > 0) return;
    c->owner = 0;
    if (__atomic_exchange_n(&c->lock, 0, __ATOMIC_RELEASE) == 2) futex(&c->lock, FUTEX_WAKE, 1, NULL);
}

/* ---- slim reader/writer locks (one pointer: a 32-bit word is enough) ---- */

#define SRW_WRITER 0x80000000u

WINAPI void k32_InitializeSRWLock(uint32_t *l)
{
    l[0] = l[1] = 0;
}

WINAPI void k32_AcquireSRWLockExclusive(uint32_t *l)
{
    for (;;) {
        uint32_t v = 0;
        if (__atomic_compare_exchange_n(l, &v, SRW_WRITER, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        /* l[1] counts waiters so a release knows to wake */
        __atomic_add_fetch(&l[1], 1, __ATOMIC_SEQ_CST);
        v = __atomic_load_n(l, __ATOMIC_RELAXED);
        if (v) futex(l, FUTEX_WAIT, v, NULL);
        __atomic_sub_fetch(&l[1], 1, __ATOMIC_SEQ_CST);
    }
}

WINAPI BOOL k32_TryAcquireSRWLockExclusive(uint32_t *l)
{
    uint32_t v = 0;
    return __atomic_compare_exchange_n(l, &v, SRW_WRITER, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

WINAPI void k32_ReleaseSRWLockExclusive(uint32_t *l)
{
    __atomic_store_n(l, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&l[1], __ATOMIC_SEQ_CST)) futex(l, FUTEX_WAKE, INT_MAX, NULL);
}

WINAPI void k32_AcquireSRWLockShared(uint32_t *l)
{
    for (;;) {
        uint32_t v = __atomic_load_n(l, __ATOMIC_RELAXED);
        if (!(v & SRW_WRITER)) {
            if (__atomic_compare_exchange_n(l, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
            continue;
        }
        __atomic_add_fetch(&l[1], 1, __ATOMIC_SEQ_CST);
        v = __atomic_load_n(l, __ATOMIC_RELAXED);
        if (v & SRW_WRITER) futex(l, FUTEX_WAIT, v, NULL);
        __atomic_sub_fetch(&l[1], 1, __ATOMIC_SEQ_CST);
    }
}

WINAPI BOOL k32_TryAcquireSRWLockShared(uint32_t *l)
{
    uint32_t v = __atomic_load_n(l, __ATOMIC_RELAXED);
    while (!(v & SRW_WRITER))
        if (__atomic_compare_exchange_n(l, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return TRUE;
    return FALSE;
}

WINAPI void k32_ReleaseSRWLockShared(uint32_t *l)
{
    if (__atomic_sub_fetch(l, 1, __ATOMIC_RELEASE) == 0 && __atomic_load_n(&l[1], __ATOMIC_SEQ_CST))
        futex(l, FUTEX_WAKE, INT_MAX, NULL);
}

/* ---- condition variables (a sequence number) ---- */

WINAPI void k32_InitializeConditionVariable(uint32_t *cv)
{
    cv[0] = cv[1] = 0;
}

static BOOL cv_wait(uint32_t *cv, DWORD ms, void (*unlock)(void *), void (*relock)(void *), void *lock)
{
    uint32_t seq = __atomic_load_n(cv, __ATOMIC_ACQUIRE);
    unlock(lock);
    struct timespec ts;
    long r = futex(cv, FUTEX_WAIT, seq, rel_ts(ms, &ts));
    int timed_out = r < 0 && errno == ETIMEDOUT;
    relock(lock);
    if (timed_out) {
        set_error(ERROR_TIMEOUT);
        return FALSE;
    }
    return TRUE;
}

static void srw_ux(void *l) { k32_ReleaseSRWLockExclusive(l); }
static void srw_lx(void *l) { k32_AcquireSRWLockExclusive(l); }
static void srw_us(void *l) { k32_ReleaseSRWLockShared(l); }
static void srw_ls(void *l) { k32_AcquireSRWLockShared(l); }
static void cs_u(void *c) { k32_LeaveCriticalSection(c); }
static void cs_l(void *c) { k32_EnterCriticalSection(c); }

WINAPI BOOL k32_SleepConditionVariableSRW(uint32_t *cv, uint32_t *l, DWORD ms, ULONG flags)
{
    return flags & 1 ? cv_wait(cv, ms, srw_us, srw_ls, l) : cv_wait(cv, ms, srw_ux, srw_lx, l);
}

WINAPI BOOL k32_SleepConditionVariableCS(uint32_t *cv, struct critsec *c, DWORD ms)
{
    /* a recursively held section is let go of entirely, then taken back */
    int rec = c->recursion;
    c->recursion = 1;
    BOOL r = cv_wait(cv, ms, cs_u, cs_l, c);
    c->recursion = rec;
    return r;
}

WINAPI void k32_WakeConditionVariable(uint32_t *cv)
{
    __atomic_add_fetch(cv, 1, __ATOMIC_RELEASE);
    futex(cv, FUTEX_WAKE, 1, NULL);
}

WINAPI void k32_WakeAllConditionVariable(uint32_t *cv)
{
    __atomic_add_fetch(cv, 1, __ATOMIC_RELEASE);
    futex(cv, FUTEX_WAKE, INT_MAX, NULL);
}

/* ---- WaitOnAddress: 64 buckets of sequence numbers ---- */

static uint32_t buckets[64];

static uint32_t *bucket(const void *addr)
{
    uintptr_t a = (uintptr_t)addr;
    return &buckets[(a >> 3 ^ a >> 9) & 63];
}

WINAPI BOOL k32_WaitOnAddress(volatile void *addr, const void *cmp, SIZE_T size, DWORD ms)
{
    uint32_t *b = bucket((const void *)addr);
    uint32_t seq = __atomic_load_n(b, __ATOMIC_ACQUIRE);
    if (memcmp((const void *)addr, cmp, size)) return TRUE;
    struct timespec ts;
    long r = futex(b, FUTEX_WAIT, seq, rel_ts(ms, &ts));
    if (r < 0 && errno == ETIMEDOUT) {
        set_error(ERROR_TIMEOUT);
        return FALSE;
    }
    return TRUE;
}

WINAPI void k32_WakeByAddressAll(void *addr)
{
    uint32_t *b = bucket(addr);
    __atomic_add_fetch(b, 1, __ATOMIC_RELEASE);
    futex(b, FUTEX_WAKE, INT_MAX, NULL);
}

WINAPI void k32_WakeByAddressSingle(void *addr)
{
    /* others in the same bucket may wait on other addresses: wake all */
    k32_WakeByAddressAll(addr);
}

/* ---- one-time initialization ---- */

typedef BOOL (WINAPI *init_once_fn)(void *once, void *param, void **ctx);

WINAPI BOOL k32_InitOnceExecuteOnce(uint64_t *once, init_once_fn fn, void *param, void **ctx)
{
    /* 0 not started, 1 running, 2 done (the context is kept above bit 2) */
    for (;;) {
        uint64_t v = __atomic_load_n(once, __ATOMIC_ACQUIRE);
        if ((v & 3) == 2) {
            if (ctx) *ctx = (void *)(v & ~3ull);
            return TRUE;
        }
        if (v == 0 && __atomic_compare_exchange_n(once, &v, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            void *c = NULL;
            BOOL ok = fn(once, param, &c);
            __atomic_store_n(once, ok ? ((uint64_t)c & ~3ull) | 2 : 0, __ATOMIC_RELEASE);
            futex(once, FUTEX_WAKE, INT_MAX, NULL);
            if (ctx) *ctx = c;
            return ok;
        }
        futex(once, FUTEX_WAIT, 1, NULL);
    }
}

WINAPI void k32_InitOnceInitialize(uint64_t *once)
{
    *once = 0;
}

#define INIT_ONCE_CHECK_ONLY 1
#define INIT_ONCE_ASYNC 2
#define INIT_ONCE_INIT_FAILED 4

/* The two halves of InitOnceExecuteOnce, for a caller that runs the
 * initialization itself.  State 3: an asynchronous initialization that
 * any number of threads may be racing to finish. */
WINAPI BOOL k32_InitOnceBeginInitialize(uint64_t *once, DWORD flags, BOOL *pending, void **ctx)
{
    for (;;) {
        uint64_t v = __atomic_load_n(once, __ATOMIC_ACQUIRE);
        if ((v & 3) == 2) {
            *pending = FALSE;
            if (ctx) *ctx = (void *)(v & ~3ull);
            return TRUE;
        }
        if (flags & INIT_ONCE_CHECK_ONLY) {
            set_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        if (flags & INIT_ONCE_ASYNC) {
            if (v == 1) {               /* a synchronous one is running */
                set_error(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            if (v == 3 || __atomic_compare_exchange_n(once, &v, 3, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                *pending = TRUE;
                return TRUE;
            }
            continue;
        }
        if (v == 3) {
            set_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        if (v == 0 && __atomic_compare_exchange_n(once, &v, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            *pending = TRUE;
            return TRUE;
        }
        futex(once, FUTEX_WAIT, 1, NULL);
    }
}

WINAPI BOOL k32_InitOnceComplete(uint64_t *once, DWORD flags, void *ctx)
{
    if ((uintptr_t)ctx & 3) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int failed = (flags & INIT_ONCE_INIT_FAILED) != 0;
    uint64_t v = __atomic_load_n(once, __ATOMIC_ACQUIRE);
    if (flags & INIT_ONCE_ASYNC) {
        if (v != 3 || failed) {
            set_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        uint64_t done = ((uint64_t)ctx & ~3ull) | 2;
        if (!__atomic_compare_exchange_n(once, &v, done, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            set_error(1307);        /* another thread finished it first */
            return FALSE;
        }
        return TRUE;
    }
    if (v != 1) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    __atomic_store_n(once, failed ? 0 : ((uint64_t)ctx & ~3ull) | 2, __ATOMIC_RELEASE);
    futex(once, FUTEX_WAKE, INT_MAX, NULL);
    return TRUE;
}

/* ---- threads ---- */

/* ---- priorities ----
 *
 * A Windows thread's priority is its process's class (a base level) and
 * its own place relative to it; together a level from 1 to 31, where
 * 16..31 is the realtime class.  Here a level becomes a Linux nice value
 * for the thread (setpriority on its tid): level 8, a normal thread of a
 * normal process, is nice 0, and each level up or down is two or three
 * nice steps.  THREAD_PRIORITY_TIME_CRITICAL in any class but realtime is
 * level 15, as on Windows still a dynamic level and not a realtime one:
 * it is the best nice RLIMIT_NICE allows (-15 at most), so a game's
 * spinning time-critical thread shares a CPU with the desktop by weight
 * instead of taking 95% of it.  The realtime class, and a thread that asks
 * MMCSS for "Pro Audio" or "Audio" (mmdev.c), become SCHED_RR at a low
 * real-time priority (1..17, below winrun's own sound mixer at 20,
 * audio.c) when the user may have one: root, or a user whose
 * RLIMIT_RTPRIO allows it (Ditto's /etc/security/limits.d/audio.conf
 * gives the audio group 95); otherwise the best nice.  Other MMCSS tasks
 * ("Games", "Playback" ...) are level 15 too.  The kernel's RT throttle
 * keeps a runaway real-time loop from taking more than 95% of a CPU.  The
 * priorities are SCHED_RESET_ON_FORK: programs the game starts begin
 * normal. */

#define T_PRIO_IDLE (-15)
#define T_PRIO_TIME_CRITICAL 15
#define T_MODE_BACKGROUND_BEGIN 0x10000
#define T_MODE_BACKGROUND_END 0x20000
#define P_IDLE 0x40
#define P_BELOW_NORMAL 0x4000
#define P_NORMAL 0x20
#define P_ABOVE_NORMAL 0x8000
#define P_HIGH 0x80
#define P_REALTIME 0x100
#define P_MODE_BACKGROUND_BEGIN 0x100000
#define P_MODE_BACKGROUND_END 0x200000

static DWORD prio_class = P_NORMAL;
static int prio_background;             /* PROCESS_MODE_BACKGROUND_BEGIN */
static int main_rel, main_boost;        /* the first thread's (it has no struct thread) */

static int class_base(DWORD c)
{
    switch (c) {
    case P_IDLE: return 4;
    case P_BELOW_NORMAL: return 6;
    case P_ABOVE_NORMAL: return 10;
    case P_HIGH: return 13;
    case P_REALTIME: return 24;
    default: return 8;
    }
}

/* nice for levels 1..15 */
static const signed char level_nice[16] = { 19, 19, 15, 12, 10, 7, 5, 2, 0, -2, -4, -6, -8, -10, -12, -15 };

static void set_nice_best(long tid, int nice)
{
    if (setpriority(PRIO_PROCESS, (id_t)tid, nice) == 0 || errno != EACCES) return;
    /* not allowed that good: the best RLIMIT_NICE allows (20 - limit),
     * if that is better than what it has now */
    struct rlimit rl;
    if (getrlimit(RLIMIT_NICE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        int best = 20 - (int)(rl.rlim_cur > 40 ? 40 : rl.rlim_cur);
        errno = 0;
        int now = getpriority(PRIO_PROCESS, (id_t)tid);
        if (best > nice && best < 20 && !(now == -1 && errno) && best < now)
            setpriority(PRIO_PROCESS, (id_t)tid, best);
    }
}

/* Give thread tid the Linux priority of (class, relative); boost is
 * MMCSS: 1 a task at level 15, 2 an audio task, real time. */
static void prio_apply(long tid, int rel, int boost)
{
    int level;
    int rt = prio_class == P_REALTIME;
    if (rel == T_PRIO_IDLE) level = rt ? 16 : 1;
    else if (rel == T_PRIO_TIME_CRITICAL) level = rt ? 31 : 15;
    else {
        level = class_base(prio_class) + rel;
        int lo = rt ? 16 : 1, hi = rt ? 31 : 15;
        level = level < lo ? lo : level > hi ? hi : level;
    }
    if (boost && level < 15) level = 15;
    int sched_prio = level >= 15 && (rt || boost == 2) ? level - 14 : 0;
    if (sched_prio && !prio_background) {
        int p = sched_prio;
        if (syscall(SYS_sched_setscheduler, tid, SCHED_RR | SCHED_RESET_ON_FORK, &p) == 0) return;
        level = 15;                     /* not allowed: the best nice instead */
    }
    int p0 = 0;
    syscall(SYS_sched_setscheduler, tid, SCHED_OTHER | SCHED_RESET_ON_FORK, &p0);
    set_nice_best(tid, prio_background ? 19 : level_nice[level > 15 ? 15 : level]);
}

static struct thread *thread_of(HANDLE h, int *is_main)
{
    *is_main = 0;
    if (h == PSEUDO_THREAD) {
        struct thread *th = TP(w64_teb())->thread;
        if (!th) *is_main = 1;
        return th;
    }
    return h_obj(h, H_THREAD);
}

/* Whether the calling thread has the normal priority of its class.  By
 * its tid, not its TEB: winrun's own threads have none. */
static int creator_prio_normal(void)
{
    long tid = syscall(SYS_gettid);
    if (tid == getpid()) return !main_rel && !main_boost;
    int normal = 1;
    pthread_mutex_lock(&g_lock);
    for (struct thread *th = live_threads; th; th = th->live_next)
        if (th->tid == tid) normal = !th->prio_rel && !th->prio_boost;
    pthread_mutex_unlock(&g_lock);
    return normal;
}

static void prio_reapply_all(void)
{
    prio_apply(getpid(), main_rel, main_boost);
    pthread_mutex_lock(&g_lock);
    for (struct thread *th = live_threads; th; th = th->live_next)
        if (!th->done && th->tid) prio_apply(th->tid, th->prio_rel, th->prio_boost);
    pthread_mutex_unlock(&g_lock);
}

WINAPI BOOL k32_SetThreadPriority(HANDLE h, int p)
{
    int is_main;
    struct thread *th = thread_of(h, &is_main);
    if (!th && !is_main) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    int *rel = is_main ? &main_rel : &th->prio_rel, boost = is_main ? main_boost : th->prio_boost;
    long tid = is_main ? getpid() : th->tid;
    if (p == T_MODE_BACKGROUND_BEGIN || p == T_MODE_BACKGROUND_END) {
        if (h != PSEUDO_THREAD) {
            set_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        if (p == T_MODE_BACKGROUND_BEGIN) set_nice_best(tid, 19);
        else prio_apply(tid, *rel, boost);
        return TRUE;
    }
    if (p != T_PRIO_IDLE && p != T_PRIO_TIME_CRITICAL && (p < -2 || p > 2)) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *rel = p;
    prio_apply(tid, p, boost);
    return TRUE;
}

WINAPI int k32_GetThreadPriority(HANDLE h)
{
    int is_main;
    struct thread *th = thread_of(h, &is_main);
    if (!th && !is_main) {
        set_error(ERROR_INVALID_HANDLE);
        return 0x7fffffff;              /* THREAD_PRIORITY_ERROR_RETURN */
    }
    return is_main ? main_rel : th->prio_rel;
}

WINAPI BOOL k32_SetThreadPriorityBoost(HANDLE h, BOOL off) { return TRUE; }

WINAPI BOOL k32_GetThreadPriorityBoost(HANDLE h, BOOL *off)
{
    if (off) *off = FALSE;
    return TRUE;
}

/* MMCSS (avrt.dll): the calling thread as a time-critical one (on 1),
 * real time for an audio task (on 2), and back (0). */
void w64_thread_boost(int on)
{
    struct thread *th = TP(w64_teb())->thread;
    int *b = th ? &th->prio_boost : &main_boost;
    *b = on;
    prio_apply(syscall(SYS_gettid), th ? th->prio_rel : main_rel, on);
}

WINAPI DWORD k32_GetPriorityClass(HANDLE h)
{
    return prio_class;
}

WINAPI BOOL k32_SetPriorityClass(HANDLE h, DWORD c)
{
    if (c == P_MODE_BACKGROUND_BEGIN || c == P_MODE_BACKGROUND_END) {
        prio_background = c == P_MODE_BACKGROUND_BEGIN;
    } else if (c == P_IDLE || c == P_BELOW_NORMAL || c == P_NORMAL || c == P_ABOVE_NORMAL || c == P_HIGH ||
               c == P_REALTIME) {
        if (h != PSEUDO_PROCESS) return TRUE;      /* another process keeps its own */
        prio_class = c;
    } else {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    prio_reapply_all();
    return TRUE;
}
static void thread_destroy(struct wobj *o)
{
    free(o);
}

static void *thread_main(void *p)
{
    struct thread *th = p;
    pthread_attr_t a;
    void *lo = NULL;
    size_t sz = 0;
    if (pthread_getattr_np(pthread_self(), &a) == 0) {
        pthread_attr_getstack(&a, &lo, &sz);
        pthread_attr_destroy(&a);
    }
    if (th->prio_fix) prio_apply(syscall(SYS_gettid), 0, 0);   /* a normal thread of its class */
    struct teb *t = w64_new_teb(lo, (uint8_t *)lo + sz);
    if (!t) w64_die("스레드 환경 블록(TEB)에 쓸 메모리가 없습니다", "no memory for a thread's environment block");
    th->teb = t;
    TP(t)->thread = th;
    pthread_mutex_lock(&g_lock);
    th->live_next = live_threads;      /* findable before CreateThread returns its id */
    live_threads = th;
    __atomic_store_n(&th->tid, t->client_tid, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    w64_set_gs(t);
    void w64_altstack(void);
    w64_altstack();
    pthread_mutex_lock(&g_lock);
    while (th->suspended) pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);
    w64_thread_attach(t);
    if (TP(t)->apcs) w64_run_apcs();    /* queued before it started */
    DWORD code = th->fn(th->arg);
    WINAPI void k32_ExitThread(DWORD);
    k32_ExitThread(code);
    return NULL;
}

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid)
{
    pthread_once(&g_once, g_init);
    struct thread *th = calloc(1, sizeof *th);
    th->o.refs = 2;         /* the handle and the thread itself */
    th->o.destroy = thread_destroy;
    th->fn = fn;
    th->arg = arg;
    th->suspended = flags & 4;      /* CREATE_SUSPENDED */
    th->prio_fix = prio_class != P_NORMAL || prio_background || !creator_prio_normal();
    size_t ss = stack ? stack : w64_image.stack_reserve ? w64_image.stack_reserve : (1u << 20);
    if (ss < (256u << 10)) ss = 256u << 10;
    ss = (ss + 0xffff) & ~0xffffull;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, ss);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    HANDLE h = h_new(H_THREAD, th, -1);
    if (!h) {
        free(th);
        return NULL;
    }
    int r = pthread_create(&th->pt, &a, thread_main, th);
    pthread_attr_destroy(&a);
    if (r) {
        h_close(h);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    /* the thread id: wait for the thread to report it */
    while (!__atomic_load_n(&th->tid, __ATOMIC_ACQUIRE)) sched_yield();
    if (tid) *tid = th->tid;
    return h;
}

WINAPI HANDLE k32_CreateRemoteThreadEx(HANDLE proc, void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *),
                                       void *arg, DWORD flags, void *attrs, DWORD *tid)
{
    if (proc != PSEUDO_PROCESS) {
        set_error(ERROR_ACCESS_DENIED);
        return NULL;
    }
    return k32_CreateThread(sa, stack, fn, arg, flags, tid);
}

WINAPI DWORD k32_ResumeThread(HANDLE h)
{
    struct thread *th = h_obj(h, H_THREAD);
    if (!th) {
        set_error(ERROR_INVALID_HANDLE);
        return (DWORD)-1;
    }
    pthread_mutex_lock(&g_lock);
    DWORD prev = th->suspended ? 1 : 0;
    th->suspended = 0;
    changed();
    pthread_mutex_unlock(&g_lock);
    return prev;
}

WINAPI DWORD k32_SuspendThread(HANDLE h)
{
    set_error(ERROR_NOT_SUPPORTED);
    return (DWORD)-1;
}

WINAPI _Noreturn void k32_ExitThread(DWORD code)
{
    struct teb *t = w64_teb();
    struct thread *th = TP(t)->thread;
    w64_thread_detach(t);
    if (!th) {
        /* the main thread: Windows lets the others go on; Ditto's process
         * would end with its first thread's exit, so wait for them */
        pthread_exit(NULL);
    }
    pthread_mutex_lock(&g_lock);
    th->code = code;
    th->done = 1;
    for (struct thread **p = &live_threads; *p; p = &(*p)->live_next)
        if (*p == th) {
            *p = th->live_next;
            break;
        }
    changed();
    pthread_mutex_unlock(&g_lock);
    struct handle fake = {.kind = H_THREAD, .obj = th};
    void h_release_obj(struct handle *e);
    h_release_obj(&fake);
    pthread_exit(NULL);
}

WINAPI BOOL k32_GetExitCodeThread(HANDLE h, DWORD *code)
{
    struct thread *th = h_obj(h, H_THREAD);
    if (!th) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&g_lock);
    *code = th->done ? th->code : STATUS_PENDING;
    pthread_mutex_unlock(&g_lock);
    return TRUE;
}

WINAPI DWORD k32_GetCurrentThreadId(void)
{
    return (DWORD)w64_teb()->client_tid;
}

WINAPI HANDLE k32_GetCurrentThread(void)
{
    return PSEUDO_THREAD;
}

WINAPI DWORD k32_GetThreadId(HANDLE h)
{
    if (h == PSEUDO_THREAD) return k32_GetCurrentThreadId();
    struct thread *th = h_obj(h, H_THREAD);
    return th ? th->tid : 0;
}

WINAPI BOOL k32_SetThreadStackGuarantee(ULONG *size)
{
    if (size) *size = 0;
    return TRUE;
}

WINAPI NTSTATUS k32_SetThreadDescription(HANDLE h, const WCHAR *d)
{
    if (h == PSEUDO_THREAD && d) {
        char *u = w2u(d, -1);
        pthread_setname_np(pthread_self(), u);
        free(u);
    }
    return 0;
}

WINAPI uint64_t k32_SetThreadAffinityMask(HANDLE h, uint64_t mask)
{
    return 1;
}

WINAPI BOOL k32_GetThreadTimes(HANDLE h, uint64_t *c, uint64_t *e, uint64_t *k, uint64_t *u)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    *c = *e = *k = 0;
    *u = (uint64_t)ts.tv_sec * 10000000ULL + ts.tv_nsec / 100;
    return TRUE;
}

/* ---- interlocked singly-linked lists (SLIST_HEADER: 16 bytes) ---- */

struct slist_entry {
    struct slist_entry *next;
};

static pthread_mutex_t slist_lock = PTHREAD_MUTEX_INITIALIZER;

WINAPI void k32_InitializeSListHead(uint64_t *head)
{
    head[0] = head[1] = 0;
}

WINAPI struct slist_entry *k32_InterlockedPushEntrySList(uint64_t *head, struct slist_entry *e)
{
    pthread_mutex_lock(&slist_lock);
    struct slist_entry *old = (struct slist_entry *)head[1];
    e->next = old;
    head[1] = (uint64_t)e;
    head[0] = ((head[0] & 0xffff) + 1) | (head[0] & ~0xffffull);   /* depth */
    pthread_mutex_unlock(&slist_lock);
    return old;
}

WINAPI struct slist_entry *k32_InterlockedPopEntrySList(uint64_t *head)
{
    pthread_mutex_lock(&slist_lock);
    struct slist_entry *e = (struct slist_entry *)head[1];
    if (e) {
        head[1] = (uint64_t)e->next;
        head[0] = ((head[0] & 0xffff) - 1) | (head[0] & ~0xffffull);
    }
    pthread_mutex_unlock(&slist_lock);
    return e;
}

WINAPI struct slist_entry *k32_InterlockedFlushSList(uint64_t *head)
{
    pthread_mutex_lock(&slist_lock);
    struct slist_entry *e = (struct slist_entry *)head[1];
    head[1] = 0;
    head[0] &= ~0xffffull;
    pthread_mutex_unlock(&slist_lock);
    return e;
}

WINAPI WORD k32_QueryDepthSList(uint64_t *head)
{
    return head[0] & 0xffff;
}

/* A real handle for the calling thread, for DuplicateHandle(GetCurrentThread()).
 * Threads made by CreateThread have an object already; the first thread
 * gets one the first time it is asked for. */
static struct thread *self_thread(void)
{
    pthread_once(&g_once, g_init);
    struct teb *t = w64_teb();
    struct thread *th = TP(t)->thread;
    if (!th) {
        th = calloc(1, sizeof *th);
        if (!th) {
            set_error(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        th->o.refs = 1;     /* the thread itself */
        th->o.destroy = thread_destroy;
        th->pt = pthread_self();
        th->tid = t->client_tid;
        th->teb = t;
        TP(t)->thread = th;
        pthread_mutex_lock(&g_lock);
        th->live_next = live_threads;
        live_threads = th;
        pthread_mutex_unlock(&g_lock);
    }
    return th;
}

/* For an APC to the calling thread from another one later (an I/O
 * operation's completion routine): its id, and the queueing by it.
 * 0 when the thread has ended. */
long w64_apc_tid(void)
{
    struct thread *th = self_thread();
    return th ? th->tid : 0;
}

int w64_queue_apc_tid(long tid, void (WINAPI *fn)(ULONG_PTR), ULONG_PTR arg)
{
    struct apc *a = calloc(1, sizeof *a);
    if (!a) return 0;
    a->user = fn;
    a->arg = arg;
    pthread_mutex_lock(&g_lock);
    struct thread *th = live_threads;
    while (th && (th->tid != tid || th->done)) th = th->live_next;
    int ok = th && th->teb;
    if (ok) apc_append(th->teb, a);
    pthread_mutex_unlock(&g_lock);
    if (!ok) free(a);
    return ok;
}

HANDLE w64_current_thread_handle(void)
{
    struct thread *th = self_thread();
    if (!th) return NULL;
    __atomic_add_fetch(&th->o.refs, 1, __ATOMIC_SEQ_CST);
    HANDLE h = h_new(H_THREAD, th, -1);
    if (!h) __atomic_sub_fetch(&th->o.refs, 1, __ATOMIC_SEQ_CST);
    return h;
}

WINAPI HANDLE k32_CreateWaitableTimerExA(void *sa, const char *name, DWORD flags, DWORD access)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = k32_CreateWaitableTimerExW(sa, w, flags, access);
    free(w);
    return h;
}

/* the thread's whole stack, as its TEB gives it (the guard pages
 * included in the low end, as on Windows) */
WINAPI void k32_GetCurrentThreadStackLimits(ULONG_PTR *low, ULONG_PTR *high)
{
    struct teb *t = w64_teb();
    *low = (ULONG_PTR)t->stack_limit;
    *high = (ULONG_PTR)t->stack_base;
}

/* ---- NtQueryInformationThread ---- */

struct thread_basic_information {
    NTSTATUS exit_status;
    void *teb;
    ULONG_PTR pid, tid;         /* CLIENT_ID */
    ULONG_PTR affinity;
    LONG priority, base_priority;
};

#define STATUS_INVALID_INFO_CLASS_ ((NTSTATUS)0xC0000003)
#define STATUS_INFO_LENGTH_MISMATCH_ ((NTSTATUS)0xC0000004)

WINAPI NTSTATUS nt_NtQueryInformationThread(HANDLE h, int cls, void *buf, ULONG len, ULONG *ret)
{
    struct teb *teb = NULL;
    long tid = 0;
    int done = 0;
    DWORD code = 0;
    void *start = NULL;
    if (h == PSEUDO_THREAD) {
        teb = w64_teb();
        tid = syscall(SYS_gettid);
        struct thread *self = TP(teb)->thread;
        if (self) start = (void *)self->fn;
    } else {
        struct thread *th = h_obj(h, H_THREAD);
        if (!th) return STATUS_INVALID_HANDLE;
        teb = th->teb;
        tid = th->tid;
        done = th->done;
        code = th->code;
        start = (void *)th->fn;
    }
    switch (cls) {
    case 0: {                   /* ThreadBasicInformation */
        struct thread_basic_information t = {0};
        t.exit_status = done ? (NTSTATUS)code : STATUS_PENDING;
        t.teb = teb;
        t.pid = (ULONG_PTR)getpid();
        t.tid = (ULONG_PTR)tid;
        t.affinity = 1;
        t.priority = t.base_priority = 8;
        if (ret) *ret = sizeof t;
        if (len < sizeof t) return STATUS_INFO_LENGTH_MISMATCH_;
        memcpy(buf, &t, sizeof t);
        return STATUS_SUCCESS;
    }
    case 9:                     /* ThreadQuerySetWin32StartAddress */
        if (ret) *ret = sizeof start;
        if (len < sizeof start) return STATUS_INFO_LENGTH_MISMATCH_;
        memcpy(buf, &start, sizeof start);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_INFO_CLASS_;
}

WINAPI DWORD k32_GetProcessIdOfThread(HANDLE h)
{
    if (h == PSEUDO_THREAD || h_obj(h, H_THREAD)) return getpid();
    set_error(ERROR_INVALID_HANDLE);
    return 0;
}

/* OpenThread: a new handle to a thread of this process, found by its id */
WINAPI HANDLE k32_OpenThread(DWORD access, BOOL inherit, DWORD tid)
{
    pthread_once(&g_once, g_init);
    if (tid == (DWORD)w64_teb()->client_tid) return w64_current_thread_handle();
    pthread_mutex_lock(&g_lock);
    struct thread *th = live_threads;
    while (th && (DWORD)th->tid != tid) th = th->live_next;
    if (th) __atomic_add_fetch(&th->o.refs, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_lock);
    if (!th) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    HANDLE h = h_new(H_THREAD, th, -1);
    if (!h) {
        struct handle fake = {.kind = H_THREAD, .obj = th};
        void h_release_obj(struct handle *e);
        h_release_obj(&fake);
    }
    return h;
}

WINAPI HANDLE k32_CreateRemoteThread(HANDLE proc, void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg,
                                     DWORD flags, DWORD *tid)
{
    return k32_CreateRemoteThreadEx(proc, sa, stack, fn, arg, flags, NULL, tid);
}

/* TerminateThread: a thread can't be stopped from outside here; one
 * ending itself is ExitThread */
WINAPI BOOL k32_TerminateThread(HANDLE h, DWORD code)
{
    if (h == PSEUDO_THREAD) k32_ExitThread(code);
    struct thread *th = h_obj(h, H_THREAD);
    if (th && th->teb == w64_teb()) k32_ExitThread(code);
    set_error(ERROR_ACCESS_DENIED);
    return FALSE;
}

WINAPI DWORD k32_SetThreadIdealProcessor(HANDLE h, DWORD cpu)
{
    if (cpu > 63) {
        set_error(ERROR_INVALID_PARAMETER);
        return (DWORD)-1;
    }
    return 0;                   /* the previous one: no preference was set */
}

WINAPI DWORD k32_SignalObjectAndWait(HANDLE sig, HANDLE wait, DWORD ms, BOOL alertable)
{
    if (!k32_SetEvent(sig) && !k32_ReleaseMutex(sig) && !k32_ReleaseSemaphore(sig, 1, NULL)) return WAIT_FAILED;
    return k32_WaitForSingleObjectEx(wait, ms, alertable);
}
