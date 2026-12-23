/* t32tp: a 32-bit program on callbacks winrun runs for it on other threads and in
 * alertable waits (tools/petest.c): QueueUserAPC to its own thread, to another one
 * that waits in SleepEx, and to a thread made suspended; a waitable timer's completion
 * routine; ReadFileEx and WriteFileEx completion routines; QueueUserWorkItem,
 * TrySubmitThreadpoolCallback with SetEventWhenCallbackReturns, thread pool work,
 * timers and waits (their objects reach the callbacks), RegisterWaitForSingleObject and
 * a timer queue timer.  Built with clang for i686-pc-windows-msvc.  It prints a line per
 * check and "t32tp: N passed, M failed".
 * SPDX-License-Identifier: MIT */
typedef unsigned long DWORD;
typedef void *HANDLE;
typedef struct tp_instance *PTP_CALLBACK_INSTANCE;
typedef struct tp_obj *PTP_WORK, *PTP_TIMER, *PTP_WAIT;
typedef struct {
    unsigned long internal, internal_high, offset, offset_high;
    HANDLE event;
} OVERLAPPED;
#define API __declspec(dllimport)
#define WINAPI __stdcall

API void WINAPI ExitProcess(unsigned);
API HANDLE WINAPI GetStdHandle(unsigned);
API int WINAPI WriteFile(HANDLE, const void *, unsigned, unsigned *, void *);
API HANDLE WINAPI CreateThread(void *, unsigned, DWORD(WINAPI *)(void *), void *, DWORD, DWORD *);
API DWORD WINAPI WaitForSingleObject(HANDLE, DWORD);
API int WINAPI GetExitCodeThread(HANDLE, DWORD *);
API int WINAPI CloseHandle(HANDLE);
API void WINAPI Sleep(DWORD);
API DWORD WINAPI SleepEx(DWORD, int);
API DWORD WINAPI QueueUserAPC(void(WINAPI *)(unsigned long), HANDLE, unsigned long);
API DWORD WINAPI ResumeThread(HANDLE);
API DWORD WINAPI GetCurrentThreadId(void);
API HANDLE WINAPI CreateEventW(void *, int, int, const unsigned short *);
API int WINAPI SetEvent(HANDLE);
API int WINAPI ResetEvent(HANDLE);
API HANDLE WINAPI CreateWaitableTimerW(void *, int, const unsigned short *);
API int WINAPI SetWaitableTimer(HANDLE, const long long *, long, void(WINAPI *)(void *, DWORD, DWORD), void *, int);
API int WINAPI CancelWaitableTimer(HANDLE);
API HANDLE WINAPI CreateFileW(const unsigned short *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
API int WINAPI DeleteFileW(const unsigned short *);
API int WINAPI ReadFileEx(HANDLE, void *, DWORD, OVERLAPPED *, void(WINAPI *)(DWORD, DWORD, OVERLAPPED *));
API int WINAPI WriteFileEx(HANDLE, const void *, DWORD, OVERLAPPED *, void(WINAPI *)(DWORD, DWORD, OVERLAPPED *));
API int WINAPI QueueUserWorkItem(DWORD(WINAPI *)(void *), void *, unsigned long);
API int WINAPI TrySubmitThreadpoolCallback(void(WINAPI *)(PTP_CALLBACK_INSTANCE, void *), void *, void *);
API PTP_WORK WINAPI CreateThreadpoolWork(void(WINAPI *)(PTP_CALLBACK_INSTANCE, void *, PTP_WORK), void *, void *);
API void WINAPI SubmitThreadpoolWork(PTP_WORK);
API void WINAPI WaitForThreadpoolWorkCallbacks(PTP_WORK, int);
API void WINAPI CloseThreadpoolWork(PTP_WORK);
API PTP_TIMER WINAPI CreateThreadpoolTimer(void(WINAPI *)(PTP_CALLBACK_INSTANCE, void *, PTP_TIMER), void *, void *);
API void WINAPI SetThreadpoolTimer(PTP_TIMER, const long long *, DWORD, DWORD);
API void WINAPI WaitForThreadpoolTimerCallbacks(PTP_TIMER, int);
API void WINAPI CloseThreadpoolTimer(PTP_TIMER);
API PTP_WAIT WINAPI CreateThreadpoolWait(void(WINAPI *)(PTP_CALLBACK_INSTANCE, void *, PTP_WAIT, DWORD), void *,
                                         void *);
API void WINAPI SetThreadpoolWait(PTP_WAIT, HANDLE, const long long *);
API void WINAPI WaitForThreadpoolWaitCallbacks(PTP_WAIT, int);
API void WINAPI CloseThreadpoolWait(PTP_WAIT);
API void WINAPI SetEventWhenCallbackReturns(PTP_CALLBACK_INSTANCE, HANDLE);
API int WINAPI RegisterWaitForSingleObject(HANDLE *, HANDLE, void(WINAPI *)(void *, unsigned char), void *,
                                           unsigned long, unsigned long);
API int WINAPI UnregisterWaitEx(HANDLE, HANDLE);
API HANDLE WINAPI CreateTimerQueue(void);
API int WINAPI CreateTimerQueueTimer(HANDLE *, HANDLE, void(WINAPI *)(void *, unsigned char), void *, DWORD, DWORD,
                                     unsigned long);
API int WINAPI DeleteTimerQueueTimer(HANDLE, HANDLE, HANDLE);
API int WINAPI DeleteTimerQueueEx(HANDLE, HANDLE);
API long WINAPI InterlockedIncrement(volatile long *);

static int passed, failed;

static void put(const char *s)
{
    unsigned n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((unsigned)-11), s, n, &w, 0);
}

static void putn(unsigned long v)
{
    char b[12];
    int i = 11;
    b[i] = 0;
    do b[--i] = (char)('0' + v % 10); while (v /= 10);
    put(b + i);
}

static void check(int ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    put("\n");
}

/* ---- APCs ---- */

static volatile long apc_value;
static volatile DWORD apc_thread;

static void WINAPI apc(unsigned long v)
{
    apc_value = (long)v;
    apc_thread = GetCurrentThreadId();
}

static DWORD WINAPI sleeper(void *arg)
{
    (void)arg;
    return SleepEx(0xffffffff, 1);
}

static DWORD WINAPI report(void *arg)
{
    (void)arg;
    return (DWORD)apc_value;
}

static volatile long timer_runs, timer_ok = 1;
static void WINAPI timer_routine(void *arg, DWORD low, DWORD high)
{
    if (arg != (void *)&timer_runs || !high) timer_ok = 0;
    (void)low;
    timer_runs++;
}

static volatile DWORD io_err = 99, io_n, io_calls;
static OVERLAPPED *volatile io_ov;
static void WINAPI io_done(DWORD err, DWORD n, OVERLAPPED *ov)
{
    io_err = err;
    io_n = n;
    io_ov = ov;
    io_calls++;
}

/* ---- the thread pool ---- */

static volatile long sum, legacy_timeouts;
static volatile DWORD wait_result = 99;
static volatile void *seen_object;

static DWORD WINAPI legacy_work(void *ev)
{
    sum = 1;
    SetEvent(ev);
    return 0;
}

static void WINAPI simple_work(PTP_CALLBACK_INSTANCE in, void *ev)
{
    sum += 2;
    SetEventWhenCallbackReturns(in, ev);
}

static void WINAPI object_work(PTP_CALLBACK_INSTANCE in, void *ctx, PTP_WORK w)
{
    (void)in;
    (void)ctx;
    seen_object = w;
    for (int i = 0; i < 10; i++) InterlockedIncrement(&sum);
}

static void WINAPI timer_work(PTP_CALLBACK_INSTANCE in, void *ev, PTP_TIMER t)
{
    (void)in;
    seen_object = t;
    SetEvent(ev);
}

static void WINAPI wait_work(PTP_CALLBACK_INSTANCE in, void *ev, PTP_WAIT w, DWORD result)
{
    (void)in;
    seen_object = w;
    wait_result = result;
    SetEvent(ev);
}

static void WINAPI legacy_wait(void *ev, unsigned char timed_out)
{
    if (timed_out && !legacy_timeouts++) SetEvent(ev);
}

static const unsigned short tmpname[] = {'t', '3', '2', 't', 'p', '.', 't', 'm', 'p', 0};

void __stdcall start(void)
{
    DWORD code = 0;
    check(QueueUserAPC(apc, (HANDLE)-2, 5) && apc_value == 0 && SleepEx(0, 1) == 0xC0 && apc_value == 5 &&
          apc_thread == GetCurrentThreadId(), "QueueUserAPC to its own thread runs in SleepEx(0, TRUE)");

    HANDLE t = CreateThread(0, 0, sleeper, 0, 0, 0);
    Sleep(50);
    check(t && QueueUserAPC(apc, t, 6) && WaitForSingleObject(t, 5000) == 0 && GetExitCodeThread(t, &code) &&
          code == 0xC0 && apc_value == 6 && apc_thread != GetCurrentThreadId(),
          "an APC from another thread wakes SleepEx(INFINITE, TRUE)");
    if (t) CloseHandle(t);
    apc_value = 0;
    t = CreateThread(0, 0, report, 0, 4 /* CREATE_SUSPENDED */, 0);
    check(t && QueueUserAPC(apc, t, 7) && ResumeThread(t) == 1 && WaitForSingleObject(t, 5000) == 0 &&
          GetExitCodeThread(t, &code) && code == 7, "a suspended thread runs its APC before its start routine");
    if (t) CloseHandle(t);

    HANDLE tm = CreateWaitableTimerW(0, 0, 0);
    long long due = -200000;
    int woke = 0;
    if (tm && SetWaitableTimer(tm, &due, 10, timer_routine, (void *)&timer_runs, 0))
        for (int i = 0; i < 50 && timer_runs < 3; i++) woke += SleepEx(1000, 1) == 0xC0;
    check(timer_runs >= 3 && woke && timer_ok, "a waitable timer's completion routine, three times");
    if (tm) {
        CancelWaitableTimer(tm);
        CloseHandle(tm);
    }

    HANDLE f = CreateFileW(tmpname, 0xC0000000u, 0, 0, 2 /* CREATE_ALWAYS */, 0x40000000u /* OVERLAPPED */, 0);
    OVERLAPPED ov = {0};
    char buf[16] = {0};
    int wr = f != (HANDLE)-1 && WriteFileEx(f, "hello 32", 8, &ov, io_done);
    int w1 = wr && io_calls == 0 && SleepEx(0, 1) == 0xC0 && io_calls == 1 && io_err == 0 && io_n == 8 && io_ov == &ov;
    ov.offset = 6;
    int rd = f != (HANDLE)-1 && ReadFileEx(f, buf, 16, &ov, io_done);
    int r1 = rd && SleepEx(0, 1) == 0xC0 && io_calls == 2 && io_n == 2 && buf[0] == '3' && buf[1] == '2' &&
             io_ov == &ov && ov.internal_high == 2;
    check(w1 && r1, "WriteFileEx and ReadFileEx completion routines get the program's OVERLAPPED");
    if (f != (HANDLE)-1) CloseHandle(f);
    DeleteFileW(tmpname);

    HANDLE done = CreateEventW(0, 0, 0, 0);
    check(QueueUserWorkItem(legacy_work, done, 0) && WaitForSingleObject(done, 5000) == 0 && sum == 1,
          "QueueUserWorkItem");
    check(TrySubmitThreadpoolCallback(simple_work, done, 0) && WaitForSingleObject(done, 5000) == 0 && sum == 3,
          "TrySubmitThreadpoolCallback and SetEventWhenCallbackReturns");
    PTP_WORK w = CreateThreadpoolWork(object_work, 0, 0);
    if (w) {
        for (int i = 0; i < 5; i++) SubmitThreadpoolWork(w);
        WaitForThreadpoolWorkCallbacks(w, 0);
    }
    check(w && sum == 53 && seen_object == w, "thread pool work, five times, and its object reaches the callback");
    if (w) CloseThreadpoolWork(w);
    PTP_TIMER pt = CreateThreadpoolTimer(timer_work, done, 0);
    long long soon = -100000;
    if (pt) SetThreadpoolTimer(pt, &soon, 0, 0);
    check(pt && WaitForSingleObject(done, 5000) == 0 && seen_object == pt, "a thread pool timer");
    if (pt) {
        SetThreadpoolTimer(pt, 0, 0, 0);
        WaitForThreadpoolTimerCallbacks(pt, 1);
        CloseThreadpoolTimer(pt);
    }
    HANDLE go = CreateEventW(0, 1, 0, 0);
    PTP_WAIT pw = CreateThreadpoolWait(wait_work, done, 0);
    if (pw) SetThreadpoolWait(pw, go, 0);
    Sleep(20);
    SetEvent(go);
    check(pw && WaitForSingleObject(done, 5000) == 0 && wait_result == 0 && seen_object == pw,
          "a thread pool wait on an event");
    if (pw) {
        WaitForThreadpoolWaitCallbacks(pw, 0);
        CloseThreadpoolWait(pw);
    }
    ResetEvent(go);
    HANDLE rw = 0;
    check(RegisterWaitForSingleObject(&rw, go, legacy_wait, done, 10, 0) && WaitForSingleObject(done, 5000) == 0 &&
          legacy_timeouts > 0 && UnregisterWaitEx(rw, (HANDLE)-1), "RegisterWaitForSingleObject, timing out");
    HANDLE q = CreateTimerQueue(), qt = 0;
    legacy_timeouts = 0;
    check(q && CreateTimerQueueTimer(&qt, q, legacy_wait, done, 10, 0, 0) && WaitForSingleObject(done, 5000) == 0 &&
          legacy_timeouts == 1 && DeleteTimerQueueTimer(q, qt, (HANDLE)-1) && DeleteTimerQueueEx(q, 0),
          "a timer queue timer");
    CloseHandle(go);
    CloseHandle(done);

    put("t32tp: ");
    putn((unsigned long)passed);
    put(" passed, ");
    putn((unsigned long)failed);
    put(" failed\n");
    ExitProcess((unsigned)failed);
}
