/*
 * msvcp.c: the C++ standard library's DLL (msvcp140.dll, and msvcp100,
 * msvcp110 and msvcp120 before it): the part of it a program reaches
 * through functions rather than through the templates in its headers.
 *
 * Since Visual C++ 2010 the templates (std::string, std::vector, ...) are
 * compiled into the program itself; what it still imports is the
 * machinery under std::mutex, std::condition_variable and std::thread
 * (_Mtx_*, _Cnd_*, _Thrd_*), clocks (_Query_perf_counter, _Xtime_*), the
 * library's locks (std::_Lockit), the functions that throw its
 * exceptions (std::_Xlength_error and kin), and the maps behind
 * std::error_code.  This file has them for 64-bit programs, and the core
 * of each for 32-bit ones (msvcp32.c), which hand over their own
 * pointers: the objects are laid out to fit both.
 *
 * A mutex or condition variable lives in the program's own memory: 80 or
 * 72 bytes on x64, 32 or more on x86, which recent headers fill in
 * themselves (all zero but the type), so every field here starts at
 * zero.  After the first pointer-sized slot (once a vtable pointer):
 *
 *   mutex  int lock (0 free, 1 held, 2 held and waited for), the owner's
 *          thread id (0: none), the depth of a recursive lock
 *   cond   int sequence, bumped by each signal; waiters sleep on it
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "msvcp.h"
#include "seh.h"
#include "w64.h"

WINAPI DWORD k32_GetCurrentThreadId(void);
WINAPI BOOL k32_QueryPerformanceCounter(int64_t *c);
WINAPI BOOL k32_QueryPerformanceFrequency(int64_t *f);
WINAPI void k32_Sleep(DWORD ms);
WINAPI DWORD k32_WaitForSingleObject(HANDLE h, DWORD ms);
WINAPI BOOL k32_GetExitCodeThread(HANDLE h, DWORD *code);
WINAPI BOOL k32_CloseHandle(HANDLE h);

#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129

static long futex(int *addr, int op, int val, const struct timespec *ts)
{
    return syscall(SYS_futex, addr, op, val, ts, NULL, 0);
}

#define MTX_RECURSIVE 0x100

static int *mtx_lock_word(uint8_t *m, int ps) { return (int *)(m + ps); }
static uint32_t *mtx_owner(uint8_t *m, int ps) { return (uint32_t *)(m + ps + 4); }
static int *mtx_depth(uint8_t *m, int ps) { return (int *)(m + ps + 8); }

void msvcp_mtx_init(uint8_t *m, int type, int ps)
{
    memset(m, 0, (size_t)ps + 12);
    *(int *)m = type;
}

/* ms < 0: wait for ever; ms 0: only try; else up to ms */
static int mtx_acquire(uint8_t *m, int ps, long ms)
{
    uint32_t me = k32_GetCurrentThreadId();
    int *w = mtx_lock_word(m, ps);
    if (__atomic_load_n(mtx_owner(m, ps), __ATOMIC_RELAXED) == me) {
        if (*(int *)m & MTX_RECURSIVE) {
            ++*mtx_depth(m, ps);
            return MSVCP_THRD_SUCCESS;
        }
        if (!ms) return MSVCP_THRD_BUSY;
    }
    int c = 0;
    if (!__atomic_compare_exchange_n(w, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (!ms) return MSVCP_THRD_BUSY;
        struct timespec until = { 0, 0 }, left;
        if (ms > 0) {
            clock_gettime(CLOCK_MONOTONIC, &until);
            until.tv_sec += ms / 1000;
            until.tv_nsec += (ms % 1000) * 1000000;
            if (until.tv_nsec >= 1000000000) until.tv_sec++, until.tv_nsec -= 1000000000;
        }
        if (c != 2) c = __atomic_exchange_n(w, 2, __ATOMIC_ACQUIRE);
        while (c) {
            if (ms > 0) {
                struct timespec now;
                clock_gettime(CLOCK_MONOTONIC, &now);
                left.tv_sec = until.tv_sec - now.tv_sec;
                left.tv_nsec = until.tv_nsec - now.tv_nsec;
                if (left.tv_nsec < 0) left.tv_sec--, left.tv_nsec += 1000000000;
                if (left.tv_sec < 0) return MSVCP_THRD_TIMEDOUT;
            }
            futex(w, FUTEX_WAIT_PRIVATE, 2, ms > 0 ? &left : NULL);
            c = __atomic_exchange_n(w, 2, __ATOMIC_ACQUIRE);
        }
    }
    __atomic_store_n(mtx_owner(m, ps), me, __ATOMIC_RELAXED);
    *mtx_depth(m, ps) = 1;
    return MSVCP_THRD_SUCCESS;
}

int msvcp_mtx_lock(uint8_t *m, int ps) { return mtx_acquire(m, ps, -1); }
int msvcp_mtx_trylock(uint8_t *m, int ps) { return mtx_acquire(m, ps, 0); }
int msvcp_mtx_timedlock(uint8_t *m, int ps, long ms) { return mtx_acquire(m, ps, ms < 0 ? 0 : ms); }   /* 0: try */

void msvcp_mtx_set_owner(uint8_t *m, int ps, int mine)
{
    *mtx_owner(m, ps) = mine ? k32_GetCurrentThreadId() : 0;
    *mtx_depth(m, ps) = mine;
}

int msvcp_mtx_unlock(uint8_t *m, int ps)
{
    if (--*mtx_depth(m, ps) > 0) return MSVCP_THRD_SUCCESS;
    *mtx_depth(m, ps) = 0;
    __atomic_store_n(mtx_owner(m, ps), 0, __ATOMIC_RELAXED);
    int *w = mtx_lock_word(m, ps);
    if (__atomic_exchange_n(w, 0, __ATOMIC_RELEASE) == 2) futex(w, FUTEX_WAKE_PRIVATE, 1, NULL);
    return MSVCP_THRD_SUCCESS;
}

int msvcp_mtx_current_owns(uint8_t *m, int ps)
{
    return __atomic_load_n(mtx_lock_word(m, ps), __ATOMIC_RELAXED) &&
           __atomic_load_n(mtx_owner(m, ps), __ATOMIC_RELAXED) == k32_GetCurrentThreadId();
}

/* a wait gives the mutex up entirely (and the depth back after) */
int msvcp_cnd_wait(uint8_t *c, uint8_t *m, int ps, long ms)
{
    int *seq = (int *)(c + ps), s = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
    int depth = *mtx_depth(m, ps);
    *mtx_depth(m, ps) = 1;
    msvcp_mtx_unlock(m, ps);
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000 };
    long r = futex(seq, FUTEX_WAIT_PRIVATE, s, ms >= 0 ? &ts : NULL);
    int timed_out = r < 0 && errno == ETIMEDOUT;
    msvcp_mtx_lock(m, ps);
    *mtx_depth(m, ps) = depth;
    return timed_out ? MSVCP_THRD_TIMEDOUT : MSVCP_THRD_SUCCESS;
}

int msvcp_cnd_wake(uint8_t *c, int ps, int all)
{
    int *seq = (int *)(c + ps);
    __atomic_add_fetch(seq, 1, __ATOMIC_RELEASE);
    futex(seq, FUTEX_WAKE_PRIVATE, all ? INT_MAX : 1, NULL);
    return MSVCP_THRD_SUCCESS;
}

/* ---- clocks ---- */

/* 100-nanosecond ticks since 1970, as _Xtime_get_ticks */
int64_t msvcp_xtime_ticks(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 10000000 + ts.tv_nsec / 100;
}

/* an xtime ({ int64_t sec; long nsec }) from now, in milliseconds (0 if past) */
long msvcp_xtime_ms_from_now(const void *xt)
{
    int64_t sec;
    int32_t nsec;
    memcpy(&sec, xt, 8);
    memcpy(&nsec, (const uint8_t *)xt + 8, 4);
    int64_t want = sec * 1000 + nsec / 1000000, now = msvcp_xtime_ticks() / 10000;
    return want <= now ? 0 : want - now > LONG_MAX ? LONG_MAX : (long)(want - now);
}

long msvcp_xtime_diff_ms(const void *a, const void *b)
{
    int64_t sa, sb;
    int32_t na, nb;
    memcpy(&sa, a, 8), memcpy(&na, (const uint8_t *)a + 8, 4);
    memcpy(&sb, b, 8), memcpy(&nb, (const uint8_t *)b + 8, 4);
    int64_t d = (sb - sa) * 1000 + (nb - na) / 1000000;
    return d < 0 ? 0 : (long)d;
}

int msvcp_xtime_fill(void *xt, int base)
{
    if (base != 1) return 0;                    /* TIME_UTC */
    int64_t t = msvcp_xtime_ticks(), sec = t / 10000000;
    int32_t nsec = (int32_t)(t % 10000000) * 100;
    memcpy(xt, &sec, 8);
    memcpy((uint8_t *)xt + 8, &nsec, 4);
    return base;
}

int64_t msvcp_perf_counter(void)
{
    int64_t c = 0;
    k32_QueryPerformanceCounter(&c);
    return c;
}

int64_t msvcp_perf_frequency(void)
{
    int64_t f = 0;
    k32_QueryPerformanceFrequency(&f);
    return f;
}

void msvcp_sleep_ms(long ms) { k32_Sleep(ms < 0 ? 0 : (DWORD)ms); }
void msvcp_yield(void) { sched_yield(); }

unsigned msvcp_hardware_concurrency(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1;
}

int msvcp_thrd_join(HANDLE h, int *res)
{
    if (k32_WaitForSingleObject(h, 0xffffffffu)) return MSVCP_THRD_ERROR;
    DWORD code = 0;
    if (res) {
        k32_GetExitCodeThread(h, &code);
        *res = (int)code;
    }
    return k32_CloseHandle(h) ? MSVCP_THRD_SUCCESS : MSVCP_THRD_ERROR;
}

int msvcp_thrd_detach(HANDLE h) { return k32_CloseHandle(h) ? MSVCP_THRD_SUCCESS : MSVCP_THRD_ERROR; }

/* ---- std::_Lockit: the library's own locks, one a kind ---- */

#define NLOCKIT 8
static pthread_mutex_t lockits[NLOCKIT];
static pthread_once_t lockit_once = PTHREAD_ONCE_INIT;

static void lockit_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    for (int i = 0; i < NLOCKIT; i++) pthread_mutex_init(&lockits[i], &a);
}

void msvcp_lockit(int kind, int on)
{
    pthread_once(&lockit_once, lockit_init);
    pthread_mutex_t *l = &lockits[(unsigned)kind < NLOCKIT ? kind : 0];
    if (on) pthread_mutex_lock(l);
    else pthread_mutex_unlock(l);
}

/* ---- std::error_code's maps ---- */

/* a Windows error as the errno std::generic_category knows */
int msvcp_winerror_map(int e)
{
    static const struct { int win, err; } map[] = {
        { 1, ENOSYS }, { 2, ENOENT }, { 3, ENOENT }, { 4, EMFILE }, { 5, EACCES }, { 6, EINVAL },
        { 8, ENOMEM }, { 13, EINVAL }, { 14, ENOMEM }, { 15, ENOENT }, { 16, EACCES }, { 17, EXDEV },
        { 18, ENOENT }, { 19, EACCES }, { 21, EAGAIN }, { 32, EACCES }, { 33, EACCES }, { 39, ENOSPC },
        { 53, ENOENT }, { 80, EEXIST }, { 82, EACCES }, { 87, EINVAL }, { 109, EPIPE }, { 112, ENOSPC },
        { 145, ENOTEMPTY }, { 183, EEXIST }, { 206, ENAMETOOLONG }, { 232, EPIPE }, { 267, ENOTDIR },
        { 995, ECANCELED }, { 1450, ENOMEM }, { 10004, EINTR }, { 10013, EACCES }, { 10022, EINVAL },
        { 10035, EWOULDBLOCK }, { 10048, EADDRINUSE }, { 10054, ECONNRESET }, { 10060, ETIMEDOUT },
        { 10061, ECONNREFUSED },
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (map[i].win == e) return map[i].err;
    return 0;
}

/* the message of an errno (the C runtime's words, as std::generic_category's) */
const char *msvcp_syserror_map(int e)
{
    static const struct { int err; const char *msg; } msgs[] = {
        { 0, "success" }, { EPERM, "operation not permitted" }, { ENOENT, "no such file or directory" },
        { EINTR, "interrupted" }, { EIO, "io error" }, { EBADF, "bad file descriptor" },
        { EAGAIN, "resource unavailable try again" }, { ENOMEM, "not enough memory" },
        { EACCES, "permission denied" }, { EBUSY, "device or resource busy" }, { EEXIST, "file exists" },
        { ENOTDIR, "not a directory" }, { EISDIR, "is a directory" }, { EINVAL, "invalid argument" },
        { ENOSPC, "no space on device" }, { EPIPE, "broken pipe" }, { EDEADLK, "resource deadlock would occur" },
        { ENAMETOOLONG, "filename too long" }, { ENOSYS, "function not supported" },
        { ENOTEMPTY, "directory not empty" }, { ETIMEDOUT, "timed out" }, { ECANCELED, "operation canceled" },
        { ECONNREFUSED, "connection refused" }, { ECONNRESET, "connection reset" },
        { EADDRINUSE, "address in use" }, { EOPNOTSUPP, "operation not supported" },
    };
    for (size_t i = 0; i < sizeof msgs / sizeof *msgs; i++)
        if (msgs[i].err == e) return msgs[i].msg;
    return "unknown error";
}

/* the words of std::_Throw_Cpp_error's codes (std::system_error) */
const char *msvcp_cpp_error(int code)
{
    static const char *const words[] = { "broken promise", "future already retrieved", "promise already satisfied",
        "no state", "resource deadlock would occur", "no such process", "device or resource busy",
        "invalid argument", "resource unavailable try again", "operation not permitted" };
    return (unsigned)code < sizeof words / sizeof *words ? words[code] : "unknown error";
}

unsigned msvcp_random_device(void)
{
    unsigned v = 0;
    if (syscall(SYS_getrandom, &v, sizeof v, 0) != (long)sizeof v) v = (unsigned)msvcp_xtime_ticks() * 2654435761u;
    return v;
}

/* ---- msvcp140.dll for x64 ---- */

#define PS 8

WINAPI int msvcp__Mtx_init_in_situ(void *m, int type) { msvcp_mtx_init(m, type, PS); return 0; }
WINAPI void msvcp__Mtx_destroy_in_situ(void *m) { (void)m; }

WINAPI int msvcp__Mtx_init(void **out, int type)
{
    uint8_t *m = calloc(1, 80);
    *out = m;
    if (!m) return MSVCP_THRD_NOMEM;
    msvcp_mtx_init(m, type, PS);
    return MSVCP_THRD_SUCCESS;
}

WINAPI void msvcp__Mtx_destroy(void *m) { free(m); }
WINAPI int msvcp__Mtx_lock(void *m) { return msvcp_mtx_lock(m, PS); }
WINAPI int msvcp__Mtx_trylock(void *m) { return msvcp_mtx_trylock(m, PS); }
WINAPI int msvcp__Mtx_timedlock(void *m, const void *xt) { return msvcp_mtx_timedlock(m, PS, msvcp_xtime_ms_from_now(xt)); }
WINAPI int msvcp__Mtx_unlock(void *m) { return msvcp_mtx_unlock(m, PS); }
WINAPI int msvcp__Mtx_current_owns(void *m) { return msvcp_mtx_current_owns(m, PS); }
WINAPI void msvcp__Mtx_clear_owner(void *m) { msvcp_mtx_set_owner(m, PS, 0); }
WINAPI void msvcp__Mtx_reset_owner(void *m) { msvcp_mtx_set_owner(m, PS, 1); }

WINAPI void msvcp__Cnd_init_in_situ(void *c) { memset(c, 0, PS + 4); }
WINAPI void msvcp__Cnd_destroy_in_situ(void *c) { (void)c; }

WINAPI int msvcp__Cnd_init(void **out)
{
    *out = calloc(1, 72);
    return *out ? MSVCP_THRD_SUCCESS : MSVCP_THRD_NOMEM;
}

WINAPI void msvcp__Cnd_destroy(void *c) { free(c); }
WINAPI int msvcp__Cnd_wait(void *c, void *m) { return msvcp_cnd_wait(c, m, PS, -1); }
WINAPI int msvcp__Cnd_timedwait(void *c, void *m, const void *xt) { return msvcp_cnd_wait(c, m, PS, msvcp_xtime_ms_from_now(xt)); }
WINAPI int msvcp__Cnd_timedwait_for(void *c, void *m, unsigned ms) { return msvcp_cnd_wait(c, m, PS, ms); }
WINAPI int msvcp__Cnd_signal(void *c) { return msvcp_cnd_wake(c, PS, 0); }
WINAPI int msvcp__Cnd_broadcast(void *c) { return msvcp_cnd_wake(c, PS, 1); }
WINAPI void msvcp__Cnd_register_at_thread_exit(void *c, void *m, int *res) { (void)c, (void)m, (void)res; }
WINAPI void msvcp__Cnd_unregister_at_thread_exit(void *m) { (void)m; }
WINAPI void msvcp__Cnd_do_broadcast_at_thread_exit(void) {}

/* _Thrd_t is { HANDLE, id }: 16 bytes, by reference on x64 */
WINAPI int msvcp__Thrd_join(const HANDLE *t, int *res) { return msvcp_thrd_join(t[0], res); }
WINAPI int msvcp__Thrd_detach(const HANDLE *t) { return msvcp_thrd_detach(t[0]); }
WINAPI DWORD msvcp__Thrd_id(void) { return k32_GetCurrentThreadId(); }
WINAPI void msvcp__Thrd_yield(void) { msvcp_yield(); }
WINAPI void msvcp__Thrd_sleep(const void *xt) { msvcp_sleep_ms(msvcp_xtime_ms_from_now(xt)); }
WINAPI void msvcp__Thrd_sleep_for(unsigned long ms) { msvcp_sleep_ms((long)ms); }
WINAPI unsigned msvcp__Thrd_hardware_concurrency(void) { return msvcp_hardware_concurrency(); }

WINAPI int64_t msvcp__Query_perf_counter(void) { return msvcp_perf_counter(); }
WINAPI int64_t msvcp__Query_perf_frequency(void) { return msvcp_perf_frequency(); }
WINAPI int64_t msvcp__Xtime_get_ticks(void) { return msvcp_xtime_ticks(); }
WINAPI long msvcp__Xtime_diff_to_millis(const void *xt) { return msvcp_xtime_ms_from_now(xt); }
WINAPI long msvcp__Xtime_diff_to_millis2(const void *a, const void *b) { return msvcp_xtime_diff_ms(a, b); }
WINAPI int msvcp_xtime_get(void *xt, int base) { return msvcp_xtime_fill(xt, base); }
WINAPI int msvcp__Xtime_get(void *xt, int base) { return msvcp_xtime_fill(xt, base); }

/* std::_Lockit (exports.c maps the C++ names here) */
WINAPI void *msvcp__Lockit_ctor_this(int *self, int kind)
{
    *self = kind;
    msvcp_lockit(kind, 1);
    return self;
}
WINAPI void *msvcp__Lockit_ctor_this0(int *self) { return msvcp__Lockit_ctor_this(self, 0); }
WINAPI void msvcp__Lockit_dtor_this(int *self) { msvcp_lockit(*self, 0); }
WINAPI void msvcp__Lockit_ctor_kind(int kind) { msvcp_lockit(kind, 1); }
WINAPI void msvcp__Lockit_dtor_kind(int kind) { msvcp_lockit(kind, 0); }
WINAPI void msvcp__Lockit_ctor_at(int *self, int kind) { msvcp__Lockit_ctor_this(self, kind); }
WINAPI void msvcp__Lockit_dtor_at(int *self) { msvcp_lockit(*self, 0); }

WINAPI int msvcp__uncaught_exception(void) { return 0; }
WINAPI int msvcp__uncaught_exceptions(void) { return 0; }
WINAPI int msvcp__Winerror_map(int e) { return msvcp_winerror_map(e); }
WINAPI const char *msvcp__Syserror_map(int e) { return msvcp_syserror_map(e); }
WINAPI unsigned msvcp__Random_device(void) { return msvcp_random_device(); }

/* ---- the throwers: std::length_error and kin, raised from the caller's
 * registers (cxx.c) ---- */

static void throw_c(struct context *c, int kind, const char *what, int code)
{
    w64_cxx_throw_std(c, kind, what, code);
}

void msvcp_x_bad_alloc_c(struct context *c, uint64_t *a);
void msvcp_x_bad_alloc_c(struct context *c, uint64_t *a) { throw_c(c, CXX_BAD_ALLOC, "bad allocation", 0); }
void msvcp_x_length_c(struct context *c, uint64_t *a);
void msvcp_x_length_c(struct context *c, uint64_t *a) { throw_c(c, CXX_LENGTH, (const char *)a[0], 0); }
void msvcp_x_range_c(struct context *c, uint64_t *a);
void msvcp_x_range_c(struct context *c, uint64_t *a) { throw_c(c, CXX_OUT_OF_RANGE, (const char *)a[0], 0); }
void msvcp_x_invarg_c(struct context *c, uint64_t *a);
void msvcp_x_invarg_c(struct context *c, uint64_t *a) { throw_c(c, CXX_INVALID_ARG, (const char *)a[0], 0); }
void msvcp_x_overflow_c(struct context *c, uint64_t *a);
void msvcp_x_overflow_c(struct context *c, uint64_t *a) { throw_c(c, CXX_OVERFLOW, (const char *)a[0], 0); }
void msvcp_x_runtime_c(struct context *c, uint64_t *a);
void msvcp_x_runtime_c(struct context *c, uint64_t *a) { throw_c(c, CXX_RUNTIME, (const char *)a[0], 0); }
void msvcp_x_bad_function_call_c(struct context *c, uint64_t *a);
void msvcp_x_bad_function_call_c(struct context *c, uint64_t *a)
{
    throw_c(c, CXX_BAD_FUNCTION_CALL, "bad function call", 0);
}
void msvcp_x_regex_c(struct context *c, uint64_t *a);
void msvcp_x_regex_c(struct context *c, uint64_t *a) { throw_c(c, CXX_REGEX, "regex_error", (int)a[0]); }
void msvcp_x_cpp_error_c(struct context *c, uint64_t *a);
void msvcp_x_cpp_error_c(struct context *c, uint64_t *a)
{
    throw_c(c, CXX_SYSTEM, msvcp_cpp_error((int)a[0]), (int)a[0]);
}
/* _Throw_C_error: a _Thrd_result as std::system_error */
void msvcp_x_c_error_c(struct context *c, uint64_t *a);
void msvcp_x_c_error_c(struct context *c, uint64_t *a)
{
    int r = (int)a[0], code = r == MSVCP_THRD_NOMEM || r == MSVCP_THRD_TIMEDOUT ? 8 : r == MSVCP_THRD_BUSY ? 6 : 7;
    throw_c(c, CXX_SYSTEM, msvcp_cpp_error(code), code);
}
/* Visual C++ 2005 and 2008's string helpers (msvcp80, msvcp90) */
void msvcp_x_string_too_long_c(struct context *c, uint64_t *a);
void msvcp_x_string_too_long_c(struct context *c, uint64_t *a) { throw_c(c, CXX_LENGTH, "string too long", 0); }
void msvcp_x_bad_position_c(struct context *c, uint64_t *a);
void msvcp_x_bad_position_c(struct context *c, uint64_t *a)
{
    throw_c(c, CXX_OUT_OF_RANGE, "invalid string position", 0);
}
void msvcp_x_invalid_string_c(struct context *c, uint64_t *a);
void msvcp_x_invalid_string_c(struct context *c, uint64_t *a)
{
    throw_c(c, CXX_INVALID_ARG, "invalid string argument", 0);
}

CAPTURE_STUB(msvcp__Xbad_alloc, msvcp_x_bad_alloc_c);
CAPTURE_STUB(msvcp__Xlength_error, msvcp_x_length_c);
CAPTURE_STUB(msvcp__Xout_of_range, msvcp_x_range_c);
CAPTURE_STUB(msvcp__Xinvalid_argument, msvcp_x_invarg_c);
CAPTURE_STUB(msvcp__Xoverflow_error, msvcp_x_overflow_c);
CAPTURE_STUB(msvcp__Xruntime_error, msvcp_x_runtime_c);
CAPTURE_STUB(msvcp__Xbad_function_call, msvcp_x_bad_function_call_c);
CAPTURE_STUB(msvcp__Xregex_error, msvcp_x_regex_c);
CAPTURE_STUB(msvcp__Throw_Cpp_error, msvcp_x_cpp_error_c);
CAPTURE_STUB(msvcp__Throw_C_error, msvcp_x_c_error_c);
CAPTURE_STUB(msvcp__String_Xlen, msvcp_x_string_too_long_c);
CAPTURE_STUB(msvcp__String_Xran, msvcp_x_bad_position_c);
CAPTURE_STUB(msvcp__String_Xinvarg, msvcp_x_invalid_string_c);
