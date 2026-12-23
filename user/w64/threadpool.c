/*
 * threadpool.c: the process's thread pool, in both of Windows' forms:
 * the old one (QueueUserWorkItem, RegisterWaitForSingleObject, timer
 * queues) and Vista's (TP_WORK, TP_WAIT and TP_TIMER objects).
 *
 * Callbacks run on worker threads made with CreateThread, so they are
 * Windows threads like any other (each DLL hears of them).  Workers are
 * made as the queue needs them, up to 16, and stay.  Each wait has a
 * thread of its own that waits on the object (or until its time runs
 * out, or until the wait is stopped) and then queues the callback; the
 * timers share one thread that queues each callback when its time
 * comes.
 *
 * The "when the callback returns" functions (SetEventWhenCallbackReturns
 * and the rest) are kept with the running callback and done after it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "w64.h"

#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 0x102

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD(WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);
WINAPI BOOL k32_CloseHandle(HANDLE h);
WINAPI HANDLE k32_CreateEventW(void *sa, BOOL manual, BOOL initial, const WCHAR *name);
WINAPI BOOL k32_SetEvent(HANDLE h);
WINAPI DWORD k32_WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms);
WINAPI DWORD k32_WaitForSingleObject(HANDLE h, DWORD ms);
WINAPI BOOL k32_ReleaseSemaphore(HANDLE h, LONG n, LONG *prev);
WINAPI BOOL k32_ReleaseMutex(HANDLE h);
WINAPI void k32_LeaveCriticalSection(void *cs);
WINAPI BOOL k32_FreeLibrary(HMODULE m);
WINAPI BOOL k32_DuplicateHandle(HANDLE sp, HANDLE src, HANDLE dp, HANDLE *dst, DWORD access, BOOL inherit, DWORD opts);

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* the time a FILETIME-style due time means, in CLOCK_MONOTONIC ns:
 * negative is relative (units of 100 ns), positive is absolute UTC */
static uint64_t due_ns(int64_t due)
{
    if (due < 0) return now_ns() + (uint64_t)(-due) * 100;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t unix_100ns = due - (int64_t)FILETIME_UNIX_DIFF;
    int64_t now_100ns = (int64_t)ts.tv_sec * 10000000 + ts.tv_nsec / 100;
    int64_t d = unix_100ns - now_100ns;
    return now_ns() + (d > 0 ? (uint64_t)d * 100 : 0);
}

/* ---- the queue and its workers ---- */

/* what a callback's instance asks to be done when it returns */
struct instance {
    HANDLE event, sem, mutex;
    LONG sem_count;
    void *cs;
    HMODULE lib;
};

enum job_kind { J_SIMPLE, J_WORK, J_WAIT, J_TIMER, J_LEGACY_WORK, J_LEGACY_WAIT };

struct tp_object;

struct job {
    struct job *next;
    enum job_kind kind;
    struct tp_object *obj;      /* J_WORK, J_WAIT, J_TIMER, J_LEGACY_WAIT */
    void *fn, *ctx;
    ULONG result;               /* a wait's result, or whether a legacy wait timed out */
};

/* TP_WORK, TP_WAIT, TP_TIMER (and a RegisterWaitForSingleObject wait) */
struct tp_object {
    enum job_kind kind;
    void *fn, *ctx;
    int queued, running;        /* callbacks waiting in the queue, and running */
    int closed;
    /* waits */
    HANDLE stop;                /* set to stop the current wait */
    int armed;                  /* a wait is going on */
    int refs;                   /* the owner and each waiter */
    /* timers */
    uint64_t due, period_ns;    /* due 0: not set */
    struct tp_object *tnext;    /* the timer list */
    void (*dtor)(void *ctx);    /* called as it is freed (w64_tp_on_free) */
};

static pthread_mutex_t tp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tp_work = PTHREAD_COND_INITIALIZER;     /* the queue has a job */
static pthread_cond_t tp_done = PTHREAD_COND_INITIALIZER;     /* a callback ended */
static struct job *q_head, *q_tail;
static int workers, idle;
#define MAX_WORKERS 16

typedef void(WINAPI *simple_cb)(struct instance *, void *);
typedef void(WINAPI *work_cb)(struct instance *, void *, struct tp_object *);
typedef void(WINAPI *wait_cb)(struct instance *, void *, struct tp_object *, ULONG);
typedef DWORD(WINAPI *legacy_work_cb)(void *);
typedef void(WINAPI *legacy_wait_cb)(void *, BYTE);

static void obj_unref(struct tp_object *o)          /* tp_lock held */
{
    if (--o->refs) return;
    if (o->dtor) o->dtor(o->ctx);
    free(o);
}

static void after(struct instance *in)
{
    if (in->cs) k32_LeaveCriticalSection(in->cs);
    if (in->mutex) k32_ReleaseMutex(in->mutex);
    if (in->sem) k32_ReleaseSemaphore(in->sem, in->sem_count, NULL);
    if (in->event) k32_SetEvent(in->event);
    if (in->lib) k32_FreeLibrary(in->lib);
}

static DWORD WINAPI worker(void *arg)
{
    pthread_mutex_lock(&tp_lock);
    for (;;) {
        while (!q_head) {
            idle++;
            pthread_cond_wait(&tp_work, &tp_lock);
            idle--;
        }
        struct job *j = q_head;
        q_head = j->next;
        if (!q_head) q_tail = NULL;
        if (j->obj) {
            j->obj->queued--;
            j->obj->running++;
        }
        pthread_mutex_unlock(&tp_lock);
        struct instance in;
        memset(&in, 0, sizeof in);
        switch (j->kind) {
        case J_SIMPLE: ((simple_cb)j->fn)(&in, j->ctx); break;
        case J_WORK:
        case J_TIMER: ((work_cb)j->fn)(&in, j->ctx, j->obj); break;
        case J_WAIT: ((wait_cb)j->fn)(&in, j->ctx, j->obj, j->result); break;
        case J_LEGACY_WORK: ((legacy_work_cb)j->fn)(j->ctx); break;
        case J_LEGACY_WAIT: ((legacy_wait_cb)j->fn)(j->ctx, (BYTE)j->result); break;
        }
        after(&in);
        pthread_mutex_lock(&tp_lock);
        if (j->obj) {
            j->obj->running--;
            obj_unref(j->obj);
        }
        free(j);
        pthread_cond_broadcast(&tp_done);
    }
    return 0;
}

/* queue a callback (tp_lock held) */
static int enqueue(enum job_kind kind, struct tp_object *obj, void *fn, void *ctx, ULONG result)
{
    struct job *j = calloc(1, sizeof *j);
    if (!j) return 0;
    j->kind = kind;
    j->obj = obj;
    j->fn = fn;
    j->ctx = ctx;
    j->result = result;
    if (obj) {
        obj->queued++;
        obj->refs++;
    }
    if (q_tail) q_tail->next = j;
    else q_head = j;
    q_tail = j;
    if (!idle && workers < MAX_WORKERS) {
        HANDLE t = k32_CreateThread(NULL, 0, worker, NULL, 0, NULL);
        if (t) {
            workers++;
            k32_CloseHandle(t);
        }
    }
    pthread_cond_signal(&tp_work);
    return 1;
}

/* until obj has no callbacks queued (cancel: take them off) or running */
static void wait_callbacks(struct tp_object *obj, BOOL cancel)
{
    pthread_mutex_lock(&tp_lock);
    if (cancel) {
        for (struct job **pp = &q_head; *pp;) {
            struct job *j = *pp;
            if (j->obj == obj) {
                *pp = j->next;
                obj->queued--;
                obj->refs--;           /* the caller holds one still */
                free(j);
            } else {
                pp = &j->next;
            }
        }
        q_tail = NULL;
        for (struct job *j = q_head; j; j = j->next) q_tail = j;
    }
    while (obj->queued || obj->running) pthread_cond_wait(&tp_done, &tp_lock);
    pthread_mutex_unlock(&tp_lock);
}

/* ---- the callback's instance ---- */

WINAPI void k32_SetEventWhenCallbackReturns(struct instance *in, HANDLE ev) { in->event = ev; }
WINAPI void k32_ReleaseSemaphoreWhenCallbackReturns(struct instance *in, HANDLE s, DWORD n)
{
    in->sem = s;
    in->sem_count = (LONG)n;
}
WINAPI void k32_ReleaseMutexWhenCallbackReturns(struct instance *in, HANDLE m) { in->mutex = m; }
WINAPI void k32_LeaveCriticalSectionWhenCallbackReturns(struct instance *in, void *cs) { in->cs = cs; }
WINAPI void k32_FreeLibraryWhenCallbackReturns(struct instance *in, HMODULE m) { in->lib = m; }
WINAPI BOOL k32_CallbackMayRunLong(struct instance *in) { return TRUE; }
WINAPI void k32_DisassociateCurrentThreadFromCallback(struct instance *in) {}

/* ---- pools and environments: there is the one pool ---- */

#define DEFAULT_POOL ((void *)(uintptr_t)0x7000)

WINAPI void *k32_CreateThreadpool(void *reserved) { return DEFAULT_POOL; }
WINAPI void k32_CloseThreadpool(void *pool) {}
WINAPI void k32_SetThreadpoolThreadMaximum(void *pool, DWORD n) {}
WINAPI BOOL k32_SetThreadpoolThreadMinimum(void *pool, DWORD n) { return TRUE; }
WINAPI BOOL k32_SetThreadpoolStackInformation(void *pool, void *info) { return TRUE; }

/* ---- work ---- */

WINAPI BOOL k32_TrySubmitThreadpoolCallback(simple_cb fn, void *ctx, void *env)
{
    pthread_mutex_lock(&tp_lock);
    int ok = enqueue(J_SIMPLE, NULL, (void *)fn, ctx, 0);
    pthread_mutex_unlock(&tp_lock);
    if (!ok) set_error(ERROR_NOT_ENOUGH_MEMORY);
    return ok;
}

static struct tp_object *new_object(enum job_kind kind, void *fn, void *ctx)
{
    struct tp_object *o = calloc(1, sizeof *o);
    if (!o) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    o->kind = kind;
    o->fn = fn;
    o->ctx = ctx;
    o->refs = 1;
    return o;
}

/* for winrun's 32-bit programs: fn gets the context when the object is
 * freed, when no callback can run any more */
void w64_tp_on_free(struct tp_object *o, void (*fn)(void *ctx))
{
    if (o) o->dtor = fn;
}

WINAPI struct tp_object *k32_CreateThreadpoolWork(work_cb fn, void *ctx, void *env)
{
    return new_object(J_WORK, (void *)fn, ctx);
}

WINAPI void k32_SubmitThreadpoolWork(struct tp_object *w)
{
    pthread_mutex_lock(&tp_lock);
    enqueue(J_WORK, w, w->fn, w->ctx, 0);
    pthread_mutex_unlock(&tp_lock);
}

WINAPI void k32_WaitForThreadpoolWorkCallbacks(struct tp_object *w, BOOL cancel)
{
    wait_callbacks(w, cancel);
}

WINAPI void k32_CloseThreadpoolWork(struct tp_object *w)
{
    if (!w) return;
    wait_callbacks(w, FALSE);
    pthread_mutex_lock(&tp_lock);
    obj_unref(w);
    pthread_mutex_unlock(&tp_lock);
}

WINAPI BOOL k32_QueueUserWorkItem(legacy_work_cb fn, void *ctx, ULONG flags)
{
    pthread_mutex_lock(&tp_lock);
    int ok = enqueue(J_LEGACY_WORK, NULL, (void *)fn, ctx, 0);
    pthread_mutex_unlock(&tp_lock);
    if (!ok) set_error(ERROR_NOT_ENOUGH_MEMORY);
    return ok;
}

/* ---- waits ----
 * Each wait (SetThreadpoolWait, RegisterWaitForSingleObject) has a
 * waiter thread with handles of its own: a duplicate of the object and
 * an event that stops it.  The waiter closes them when it ends, and the
 * wait object is freed when neither its owner nor a waiter holds it. */

struct waiter_arg {
    struct tp_object *o;
    HANDLE object, stop;
    uint64_t until, period;     /* the first time limit (0: none), and the next ones */
    int once, legacy;
};

static DWORD WINAPI waiter(void *arg)
{
    struct waiter_arg *wa = arg;
    struct tp_object *o = wa->o;
    uint64_t until = wa->until;
    for (;;) {
        HANDLE hs[2] = {wa->stop, wa->object};
        DWORD ms = INFINITE;
        if (until) {
            uint64_t now = now_ns();
            ms = until > now ? (DWORD)((until - now + 999999) / 1000000) : 0;
        }
        DWORD r = k32_WaitForMultipleObjects(2, hs, FALSE, ms);
        if (r != WAIT_OBJECT_0 + 1 && r != WAIT_TIMEOUT) break;      /* stopped, or it can't be waited on */
        pthread_mutex_lock(&tp_lock);
        if (k32_WaitForSingleObject(wa->stop, 0) == WAIT_OBJECT_0) {
            pthread_mutex_unlock(&tp_lock);
            break;
        }
        int timed_out = r == WAIT_TIMEOUT;
        if (wa->legacy) enqueue(J_LEGACY_WAIT, o, o->fn, o->ctx, timed_out);
        else enqueue(J_WAIT, o, o->fn, o->ctx, timed_out ? WAIT_TIMEOUT : WAIT_OBJECT_0);
        pthread_mutex_unlock(&tp_lock);
        if (wa->once) break;
        until = wa->period ? now_ns() + wa->period : 0;
    }
    pthread_mutex_lock(&tp_lock);
    if (o->stop == wa->stop) {
        o->stop = NULL;
        o->armed = 0;
    }
    obj_unref(o);
    pthread_cond_broadcast(&tp_done);
    pthread_mutex_unlock(&tp_lock);
    k32_CloseHandle(wa->object);
    k32_CloseHandle(wa->stop);
    free(wa);
    return 0;
}

/* start waiting on h for o (tp_lock held) */
static int start_waiter(struct tp_object *o, HANDLE h, uint64_t until, uint64_t period, int once, int legacy)
{
    struct waiter_arg *wa = calloc(1, sizeof *wa);
    if (!wa) return 0;
    wa->o = o;
    wa->until = until;
    wa->period = period;
    wa->once = once;
    wa->legacy = legacy;
    if (!k32_DuplicateHandle(PSEUDO_PROCESS, h, PSEUDO_PROCESS, &wa->object, 0, FALSE, 2 /* SAME_ACCESS */)) {
        free(wa);
        return 0;
    }
    wa->stop = k32_CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE t = wa->stop ? k32_CreateThread(NULL, 64 << 10, waiter, wa, 0, NULL) : NULL;
    if (!t) {
        k32_CloseHandle(wa->object);
        if (wa->stop) k32_CloseHandle(wa->stop);
        free(wa);
        return 0;
    }
    o->refs++;
    o->stop = wa->stop;
    o->armed = 1;
    k32_CloseHandle(t);
    return 1;
}

/* stop o's wait, if it has one (tp_lock held); its waiter ends by itself */
static void stop_wait(struct tp_object *o)
{
    if (o->stop) k32_SetEvent(o->stop);
    o->stop = NULL;
    o->armed = 0;
}

WINAPI struct tp_object *k32_CreateThreadpoolWait(wait_cb fn, void *ctx, void *env)
{
    struct tp_object *o = new_object(J_WAIT, (void *)fn, ctx);
    return o;
}

WINAPI void k32_SetThreadpoolWait(struct tp_object *w, HANDLE h, const int64_t *timeout)
{
    pthread_mutex_lock(&tp_lock);
    stop_wait(w);
    if (h) start_waiter(w, h, timeout ? due_ns(*timeout) : 0, 0, 1, 0);
    pthread_mutex_unlock(&tp_lock);
}

WINAPI BOOL k32_SetThreadpoolWaitEx(struct tp_object *w, HANDLE h, const int64_t *timeout, void *reserved)
{
    pthread_mutex_lock(&tp_lock);
    int was = w->armed;
    pthread_mutex_unlock(&tp_lock);
    k32_SetThreadpoolWait(w, h, timeout);
    return was;
}

WINAPI void k32_WaitForThreadpoolWaitCallbacks(struct tp_object *w, BOOL cancel)
{
    wait_callbacks(w, cancel);
}

WINAPI void k32_CloseThreadpoolWait(struct tp_object *w)
{
    if (!w) return;
    pthread_mutex_lock(&tp_lock);
    stop_wait(w);
    pthread_mutex_unlock(&tp_lock);
    wait_callbacks(w, FALSE);
    pthread_mutex_lock(&tp_lock);
    obj_unref(w);
    pthread_mutex_unlock(&tp_lock);
}

#define WT_EXECUTEONLYONCE 8

WINAPI BOOL k32_RegisterWaitForSingleObject(struct tp_object **out, HANDLE h, legacy_wait_cb fn, void *ctx, ULONG ms,
                                            ULONG flags)
{
    struct tp_object *o = new_object(J_LEGACY_WAIT, (void *)fn, ctx);
    if (!o) return FALSE;
    uint64_t period = ms == INFINITE ? 0 : (uint64_t)ms * 1000000ULL;
    pthread_mutex_lock(&tp_lock);
    int ok = start_waiter(o, h, period ? now_ns() + period : 0, period, (flags & WT_EXECUTEONLYONCE) != 0, 1);
    pthread_mutex_unlock(&tp_lock);
    if (!ok) {
        free(o);
        return FALSE;
    }
    *out = o;
    return TRUE;
}

#define INVALID_HANDLE ((HANDLE)(intptr_t)-1)

/* done: INVALID_HANDLE_VALUE waits for the callbacks to end, an event is
 * set when they have, NULL waits for nothing */
WINAPI BOOL k32_UnregisterWaitEx(struct tp_object *o, HANDLE done)
{
    if (!o) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&tp_lock);
    stop_wait(o);
    pthread_mutex_unlock(&tp_lock);
    if (done) {
        wait_callbacks(o, FALSE);
        if (done != INVALID_HANDLE) k32_SetEvent(done);
    }
    pthread_mutex_lock(&tp_lock);
    obj_unref(o);
    pthread_mutex_unlock(&tp_lock);
    return TRUE;
}

WINAPI BOOL k32_UnregisterWait(struct tp_object *o)
{
    return k32_UnregisterWaitEx(o, NULL);
}

/* ---- timers ---- */

static struct tp_object *timers;
static pthread_cond_t timer_cond = PTHREAD_COND_INITIALIZER;
static int timer_thread;

static DWORD WINAPI timer_main(void *arg)
{
    pthread_mutex_lock(&tp_lock);
    for (;;) {
        uint64_t now = now_ns(), next = 0;
        for (struct tp_object *t = timers; t; t = t->tnext) {
            if (!t->due) continue;
            if (t->due <= now) {
                enqueue(t->kind == J_LEGACY_WAIT ? J_LEGACY_WAIT : J_TIMER, t, t->fn, t->ctx, 1);
                t->due = t->period_ns ? now + t->period_ns : 0;
            }
            if (t->due && (!next || t->due < next)) next = t->due;
        }
        if (!next) {
            pthread_cond_wait(&timer_cond, &tp_lock);
            continue;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t at = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec + (next - now);
        ts.tv_sec = at / 1000000000ULL;
        ts.tv_nsec = at % 1000000000ULL;
        pthread_cond_timedwait(&timer_cond, &tp_lock, &ts);
    }
    return 0;
}

/* set or clear a timer (tp_lock held) */
static void timer_set(struct tp_object *t, uint64_t due, uint64_t period)
{
    t->due = due;
    t->period_ns = period;
    if (!timer_thread) {
        HANDLE h = k32_CreateThread(NULL, 64 << 10, timer_main, NULL, 0, NULL);
        if (h) {
            timer_thread = 1;
            k32_CloseHandle(h);
        }
    }
    pthread_cond_broadcast(&timer_cond);
}

WINAPI struct tp_object *k32_CreateThreadpoolTimer(work_cb fn, void *ctx, void *env)
{
    struct tp_object *t = new_object(J_TIMER, (void *)fn, ctx);
    if (!t) return NULL;
    pthread_mutex_lock(&tp_lock);
    t->tnext = timers;
    timers = t;
    pthread_mutex_unlock(&tp_lock);
    return t;
}

WINAPI void k32_SetThreadpoolTimer(struct tp_object *t, const int64_t *due, DWORD period_ms, DWORD window)
{
    pthread_mutex_lock(&tp_lock);
    if (!due) timer_set(t, 0, 0);
    else timer_set(t, *due == 0 ? now_ns() : due_ns(*due), (uint64_t)period_ms * 1000000ULL);
    pthread_mutex_unlock(&tp_lock);
}

WINAPI BOOL k32_SetThreadpoolTimerEx(struct tp_object *t, const int64_t *due, DWORD period_ms, DWORD window)
{
    pthread_mutex_lock(&tp_lock);
    int was = t->due != 0;
    pthread_mutex_unlock(&tp_lock);
    k32_SetThreadpoolTimer(t, due, period_ms, window);
    return was;
}

WINAPI BOOL k32_IsThreadpoolTimerSet(struct tp_object *t)
{
    pthread_mutex_lock(&tp_lock);
    int set = t->due != 0;
    pthread_mutex_unlock(&tp_lock);
    return set;
}

WINAPI void k32_WaitForThreadpoolTimerCallbacks(struct tp_object *t, BOOL cancel)
{
    wait_callbacks(t, cancel);
}

static void timer_unlink(struct tp_object *t)
{
    pthread_mutex_lock(&tp_lock);
    t->due = 0;
    for (struct tp_object **pp = &timers; *pp; pp = &(*pp)->tnext)
        if (*pp == t) {
            *pp = t->tnext;
            break;
        }
    pthread_mutex_unlock(&tp_lock);
}

WINAPI void k32_CloseThreadpoolTimer(struct tp_object *t)
{
    if (!t) return;
    timer_unlink(t);
    wait_callbacks(t, FALSE);
    pthread_mutex_lock(&tp_lock);
    obj_unref(t);
    pthread_mutex_unlock(&tp_lock);
}

/* Timer queues: one queue in all, the timers' own list */
#define DEFAULT_TIMER_QUEUE ((HANDLE)(uintptr_t)0x7004)

WINAPI HANDLE k32_CreateTimerQueue(void)
{
    return DEFAULT_TIMER_QUEUE;
}

WINAPI BOOL k32_CreateTimerQueueTimer(struct tp_object **out, HANDLE queue, legacy_wait_cb fn, void *ctx, DWORD due,
                                      DWORD period, ULONG flags)
{
    struct tp_object *t = new_object(J_LEGACY_WAIT, (void *)fn, ctx);
    if (!t) return FALSE;
    pthread_mutex_lock(&tp_lock);
    t->tnext = timers;
    timers = t;
    timer_set(t, now_ns() + (uint64_t)due * 1000000ULL, (uint64_t)period * 1000000ULL);
    pthread_mutex_unlock(&tp_lock);
    *out = t;
    return TRUE;
}

WINAPI BOOL k32_ChangeTimerQueueTimer(HANDLE queue, struct tp_object *t, ULONG due, ULONG period)
{
    pthread_mutex_lock(&tp_lock);
    timer_set(t, now_ns() + (uint64_t)due * 1000000ULL, (uint64_t)period * 1000000ULL);
    pthread_mutex_unlock(&tp_lock);
    return TRUE;
}

WINAPI BOOL k32_DeleteTimerQueueTimer(HANDLE queue, struct tp_object *t, HANDLE done)
{
    if (!t) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    timer_unlink(t);
    if (done == INVALID_HANDLE) wait_callbacks(t, FALSE);
    else if (done) {
        wait_callbacks(t, FALSE);
        k32_SetEvent(done);
    }
    pthread_mutex_lock(&tp_lock);
    obj_unref(t);
    pthread_mutex_unlock(&tp_lock);
    return TRUE;
}

WINAPI BOOL k32_DeleteTimerQueueEx(HANDLE queue, HANDLE done)
{
    if (done && done != INVALID_HANDLE) k32_SetEvent(done);
    return TRUE;
}

WINAPI BOOL k32_DeleteTimerQueue(HANDLE queue)
{
    return TRUE;
}
