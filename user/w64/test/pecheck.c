/*
 * pecheck.exe: a Windows program that tests Ditto's Windows layer.
 *
 * Built on the build machine with clang for x86_64-pc-windows-msvc and
 * lld-link, with no C library at all: everything it does goes through
 * kernel32, ntdll and shell32 as a Windows program's would.  It prints a
 * line per check ("통과" or "실패") and exits with the number of
 * failures.  It is linked at 0x400000, where winrun itself lives, so the
 * loader has to move it and apply its relocations.
 *
 *   pecheck.exe              run every check
 *   pecheck.exe child ...    (used by the process check) echo arguments
 *   pecheck.exe crash        touch address 0 with no handler
 *
 * SPDX-License-Identifier: MIT
 */
#include "win.h"

int _fltused;

/* clang may call these for struct copies and zeroing */
void *memset(void *d, int c, SIZE_T n)
{
    volatile unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}

void *memcpy(void *d, const void *s, SIZE_T n)
{
    volatile unsigned char *p = d;
    const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}

/* ---- output ---- */

static HANDLE out;

static void put(const char *s)
{
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(out, s, n, &w, NULL);
}

static void putw(const WCHAR *s)
{
    char buf[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, sizeof buf, NULL, NULL);
    if (n > 0) put(buf);
}

static void putn(long long v)
{
    char b[24];
    int i = 23;
    int neg = v < 0;
    unsigned long long u = neg ? -(unsigned long long)v : (unsigned long long)v;
    b[i] = 0;
    do b[--i] = '0' + u % 10; while (u /= 10);
    if (neg) b[--i] = '-';
    put(b + i);
}

static void puthex(unsigned long long v)
{
    char b[20];
    int i = 19;
    b[i] = 0;
    do b[--i] = "0123456789abcdef"[v & 15]; while (v >>= 4);
    put("0x");
    put(b + i);
}

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    if (!ok) {
        put(" (마지막 오류 ");
        putn(GetLastError());
        put(")");
    }
    put("\n");
}

static int weq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static int wends(const WCHAR *s, const WCHAR *tail)
{
    int n = lstrlenW(s), m = lstrlenW(tail);
    return n >= m && weq(s + n - m, tail);
}

static int ceq(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* ---- static thread-local storage, with a TLS callback ----
 *
 * The C library normally supplies _tls_used, the TLS directory; here it
 * is written out.  The linker sorts .tls$ and .CRT$XL? sections by name. */
ULONG _tls_index;
#pragma section(".tls", read, write)
#pragma section(".tls$ZZZ", read, write)
__declspec(allocate(".tls")) char _tls_start = 0;
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;

typedef void (WINAPI *TLS_CB)(void *, DWORD, void *);
static volatile long attach_calls, thread_attach_calls;
static void WINAPI tls_cb(void *mod, DWORD why, void *res)
{
    (void)mod, (void)res;
    if (why == 1) attach_calls++;
    if (why == 2) _InterlockedIncrement(&thread_attach_calls);
}
#pragma section(".CRT$XLA", read)
#pragma section(".CRT$XLB", read)
#pragma section(".CRT$XLZ", read)
__declspec(allocate(".CRT$XLA")) const TLS_CB __xl_a = 0;
__declspec(allocate(".CRT$XLB")) const TLS_CB __xl_b = tls_cb;
__declspec(allocate(".CRT$XLZ")) const TLS_CB __xl_z = 0;

#pragma section(".rdata$T", read)
__declspec(allocate(".rdata$T")) const struct {
    ULONGLONG start, end, index, callbacks;
    DWORD zero_fill, characteristics;
} _tls_used = {
    (ULONGLONG)&_tls_start, (ULONGLONG)&_tls_end, (ULONGLONG)&_tls_index, (ULONGLONG)(&__xl_a + 1), 0, 0
};

static __declspec(thread) int tls_counter = 42;
static __declspec(thread) char tls_zero[64];

/* ---- checks ---- */

static void check_basics(void)
{
    check(attach_calls == 1, "TLS 콜백이 프로세스 시작 때 한 번 불림");
    check(tls_counter == 42 && tls_zero[63] == 0, "정적 TLS 변수의 초기값");
    /* relocations: the address of a function, taken from data */
    static void (*const fp)(const char *) = put;
    check((ULONG_PTR)fp == (ULONG_PTR)&put, "재배치된 함수 포인터");
    HMODULE self = GetModuleHandleW(NULL);
    /* linked to want winrun's own address, so it has to move */
    check(self != NULL && (ULONG_PTR)self != 0x7e0000000000ULL, "winrun 자리(0x7e0000000000)를 피해 옮겨 실림");
    WCHAR path[512];
    DWORD n = GetModuleFileNameW(NULL, path, 512);
    check(n > 0 && wends(path, L"pecheck.exe"), "GetModuleFileNameW");
    check(GetACP() == 65001, "ANSI 코드 페이지는 UTF-8");
    struct { DWORD size, major, minor, build, platform; WCHAR csd[128]; } v = {sizeof v};
    check(RtlGetVersion(&v) == 0 && v.major == 10, "RtlGetVersion은 윈도우 10");
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    check(si.page_size == 4096 && si.granularity == 65536 && si.ncpu >= 1, "GetSystemInfo");
    LONGLONG f = 0, a = 0, b = 0;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    Sleep(20);
    QueryPerformanceCounter(&b);
    check(f > 0 && (b - a) * 1000 / f >= 15, "QueryPerformanceCounter와 Sleep");
    void *k = GetModuleHandleW(L"kernel32.dll");
    check(k && GetProcAddress(k, "CreateFileW") != NULL && GetProcAddress(k, "NoSuchFunction") == NULL,
          "GetProcAddress");
}

static void check_console(void)
{
    DWORD mode, w = 0;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetConsoleMode(h, &mode)) {
        BOOL ok = WriteConsoleW(h, L"콘솔에 한글: 가나다 ✓\n", 15, &w, NULL);
        check(ok && w == 15, "WriteConsoleW로 한글 출력");
    } else {
        put("콘솔에 한글: 가나다 ✓ (콘솔이 아님)\n");
    }
    check(GetConsoleOutputCP() == 65001, "콘솔 코드 페이지는 UTF-8");
    char u8[64];
    int n = WideCharToMultiByte(CP_UTF8, 0, L"한국어", -1, u8, sizeof u8, NULL, NULL);
    WCHAR back[16];
    int m = MultiByteToWideChar(CP_UTF8, 0, u8, -1, back, 16);
    check(n == 10 && m == 4 && weq(back, L"한국어"), "UTF-8과 UTF-16 변환");
}

static void check_files(void)
{
    WCHAR tmp[300];
    check(GetTempPathW(300, tmp) > 0, "GetTempPathW");
    SetCurrentDirectoryW(tmp);
    CreateDirectoryW(L"pe_시험", NULL);
    check(SetCurrentDirectoryW(L"pe_시험"), "한글 이름 디렉터리를 만들고 들어감");
    HANDLE h = CreateFileW(L"자료.txt", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    check(h != INVALID_HANDLE_VALUE, "CreateFileW로 파일을 만듦");
    DWORD w = 0, r = 0;
    const char text[] = "첫 줄\r\n둘째 줄\r\n";
    check(WriteFile(h, text, sizeof text - 1, &w, NULL) && w == sizeof text - 1, "WriteFile");
    LONGLONG pos = -1, size = -1;
    check(SetFilePointerEx(h, 4, &pos, FILE_BEGIN) && pos == 4, "SetFilePointerEx");
    char buf[64] = {0};
    check(ReadFile(h, buf, 3, &r, NULL) && r == 3 && ceq(buf, "줄"), "ReadFile은 옮긴 위치부터 읽음");
    check(GetFileSizeEx(h, &size) && size == (LONGLONG)sizeof text - 1, "GetFileSizeEx");
    SetFilePointerEx(h, 0, NULL, FILE_END);
    r = 99;
    check(ReadFile(h, buf, 10, &r, NULL) && r == 0, "파일 끝에서 ReadFile은 0바이트");
    SetFilePointerEx(h, 5, NULL, FILE_BEGIN);
    check(SetEndOfFile(h) && GetFileSizeEx(h, &size) && size == 5, "SetEndOfFile");
    CloseHandle(h);

    check(CreateFileW(L"자료.txt", GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL) == INVALID_HANDLE_VALUE &&
          GetLastError() == ERROR_FILE_EXISTS, "CREATE_NEW는 있는 파일에 ERROR_FILE_EXISTS");
    check(CreateFileW(L"없는파일", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) == INVALID_HANDLE_VALUE &&
          GetLastError() == ERROR_FILE_NOT_FOUND, "없는 파일은 ERROR_FILE_NOT_FOUND");
    check(CreateFileW(L"없는곳\\x", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL) == INVALID_HANDLE_VALUE &&
          GetLastError() == ERROR_PATH_NOT_FOUND, "없는 디렉터리는 ERROR_PATH_NOT_FOUND");
    WCHAR msg[256];
    DWORD ml = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, 2, 0, msg, 256, NULL);
    check(ml > 0 && msg[0] == L'지', "FormatMessageW는 한국어 오류 문장");
    if (ml) {
        put("  오류 2: ");
        putw(msg);
    }

    check(CopyFileW(L"자료.txt", L"사본.txt", TRUE), "CopyFileW");
    check(MoveFileExW(L"사본.txt", L"옮김.txt", MOVEFILE_REPLACE_EXISTING), "MoveFileExW");
    check(GetFileAttributesW(L"사본.txt") == INVALID_FILE_ATTRIBUTES, "옮긴 뒤 옛 이름은 없음");
    CreateDirectoryW(L"속", NULL);
    check(GetFileAttributesW(L"속") & FILE_ATTRIBUTE_DIRECTORY, "GetFileAttributesW: 디렉터리");

    WIN32_FIND_DATAW fd;
    HANDLE s = FindFirstFileW(L"*.txt", &fd);
    int found = 0, both = 0;
    if (s != INVALID_HANDLE_VALUE) {
        do {
            found++;
            if (weq(fd.name, L"자료.txt") || weq(fd.name, L"옮김.txt")) both++;
        } while (FindNextFileW(s, &fd));
        check(GetLastError() == ERROR_NO_MORE_FILES, "FindNextFileW는 ERROR_NO_MORE_FILES로 끝남");
        FindClose(s);
    }
    check(found == 2 && both == 2, "FindFirstFileW(*.txt)는 두 파일을 찾음");

    WCHAR full[300];
    check(GetFullPathNameW(L"..\\pe_시험\\자료.txt", 300, full, NULL) > 0 && wends(full, L"\\pe_시험\\자료.txt") &&
          full[1] == L':', "GetFullPathNameW는 드라이브 문자가 붙은 경로");

    /* a file mapping sees what the file holds */
    h = CreateFileW(L"자료.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE map = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    const char *view = map ? MapViewOfFile(map, 4 /* FILE_MAP_READ */, 0, 0, 0) : NULL;
    check(view && view[0] == text[0] && view[4] == text[4], "CreateFileMappingW와 MapViewOfFile");
    if (view) UnmapViewOfFile(view);
    if (map) CloseHandle(map);
    CloseHandle(h);

    check(DeleteFileW(L"자료.txt") && DeleteFileW(L"옮김.txt") && RemoveDirectoryW(L"속"), "DeleteFileW와 RemoveDirectoryW");
    SetCurrentDirectoryW(L"..");
    check(RemoveDirectoryW(L"pe_시험"), "빈 디렉터리 지우기");
}

static void check_memory(void)
{
    char *p = VirtualAlloc(NULL, 1 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check(p && ((ULONG_PTR)p & 0xffff) == 0, "VirtualAlloc은 64K 경계의 주소");
    if (p) {
        p[0] = 1, p[(1 << 20) - 1] = 2;
        DWORD old;
        check(VirtualProtect(p, 4096, PAGE_READONLY, &old) && old == PAGE_READWRITE, "VirtualProtect");
        check(VirtualFree(p, 0, MEM_RELEASE), "VirtualFree");
    }
    HANDLE heap = GetProcessHeap();
    char *a = HeapAlloc(heap, 8 /* HEAP_ZERO_MEMORY */, 100);
    int zero = a != NULL;
    for (int i = 0; a && i < 100; i++) zero &= a[i] == 0;
    check(zero, "HeapAlloc(HEAP_ZERO_MEMORY)");
    a[99] = 7;
    a = HeapReAlloc(heap, 0, a, 100000);
    check(a && a[99] == 7 && HeapSize(heap, 0, a) >= 100000, "HeapReAlloc과 HeapSize");
    check(HeapFree(heap, 0, a), "HeapFree");
}

/* ---- threads ---- */

static CRITICAL_SECTION cs;
static long shared_count;
static SRWLOCK srw;
static CONDITION_VARIABLE cv;
static int ready;
static DWORD tls_slot;

static DWORD WINAPI worker(void *arg)
{
    int id = (int)(ULONG_PTR)arg;
    TlsSetValue(tls_slot, (void *)(ULONG_PTR)(id + 100));
    tls_counter = id;   /* each thread has its own copy */
    for (int i = 0; i < 20000; i++) {
        EnterCriticalSection(&cs);
        shared_count++;
        LeaveCriticalSection(&cs);
    }
    AcquireSRWLockExclusive(&srw);
    while (!ready) SleepConditionVariableSRW(&cv, &srw, INFINITE, 0);
    ReleaseSRWLockExclusive(&srw);
    int ok = tls_counter == id && (ULONG_PTR)TlsGetValue(tls_slot) == (ULONG_PTR)id + 100;
    return ok ? (DWORD)id : 1000;
}

static volatile LONG apc_ran;
static void WINAPI apc(ULONG_PTR v)
{
    apc_ran = (LONG)v;
}

static DWORD WINAPI alert_sleeper(void *arg)
{
    (void)arg;
    return SleepEx(INFINITE, TRUE);
}

static DWORD WINAPI report_apc(void *arg)
{
    (void)arg;
    return (DWORD)apc_ran;          /* set by an APC queued while it was suspended */
}

static volatile LONG timer_runs;
static volatile int timer_arg_ok = 1;
static void WINAPI timer_apc(void *arg, DWORD low, DWORD high)
{
    (void)low;
    if (arg != (void *)&timer_runs || !high) timer_arg_ok = 0;
    timer_runs++;
}

static volatile LONG pool_sum, legacy_timeouts;
static volatile DWORD wait_result;

static DWORD WINAPI legacy_work(void *ev)
{
    pool_sum = 1;
    SetEvent(ev);
    return 0;
}

static void WINAPI simple_work(PTP_CALLBACK_INSTANCE in, void *ev)
{
    pool_sum += 2;
    SetEventWhenCallbackReturns(in, ev);
}

static void WINAPI object_work(PTP_CALLBACK_INSTANCE in, void *sum, PTP_WORK w)
{
    (void)in, (void)w;
    __atomic_add_fetch((volatile LONG *)sum, 10, __ATOMIC_SEQ_CST);
}

static void WINAPI timer_work(PTP_CALLBACK_INSTANCE in, void *ev, PTP_TIMER t)
{
    (void)in, (void)t;
    SetEvent(ev);
}

static void WINAPI wait_work(PTP_CALLBACK_INSTANCE in, void *ev, PTP_WAIT w, DWORD result)
{
    (void)in, (void)w;
    wait_result = result;
    SetEvent(ev);
}

static void WINAPI legacy_wait(void *ev, BYTE timed_out)
{
    if (timed_out && !legacy_timeouts++) SetEvent(ev);
}

static void check_threads(void)
{
    InitializeCriticalSection(&cs);
    tls_slot = TlsAlloc();
    HANDLE t[4];
    for (int i = 0; i < 4; i++) t[i] = CreateThread(NULL, 0, worker, (void *)(ULONG_PTR)(i + 1), 0, NULL);
    Sleep(50);
    AcquireSRWLockExclusive(&srw);
    ready = 1;
    WakeAllConditionVariable(&cv);
    ReleaseSRWLockExclusive(&srw);
    DWORD wr = WaitForMultipleObjects(4, t, TRUE, 20000);
    check(wr == WAIT_OBJECT_0, "WaitForMultipleObjects로 스레드 네 개를 기다림");
    int codes = 1;
    for (int i = 0; i < 4; i++) {
        DWORD c = 0;
        GetExitCodeThread(t[i], &c);
        codes &= c == (DWORD)i + 1;
        CloseHandle(t[i]);
    }
    check(codes, "스레드마다 자기 TLS 값 (TlsAlloc과 __declspec(thread))");
    check(shared_count == 80000, "임계 구역으로 지킨 카운터");
    check(tls_counter == 42, "주 스레드의 TLS 변수는 그대로");
    check(thread_attach_calls >= 4, "스레드가 생길 때 TLS 콜백");
    DeleteCriticalSection(&cs);

    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    check(WaitForSingleObject(ev, 30) == WAIT_TIMEOUT, "신호 없는 이벤트는 시간 초과");
    SetEvent(ev);
    check(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0, "SetEvent 뒤에는 바로 통과");
    CloseHandle(ev);
    HANDLE sem = CreateSemaphoreW(NULL, 0, 2, NULL);
    LONG prev = -1;
    check(ReleaseSemaphore(sem, 2, &prev) && prev == 0 && WaitForSingleObject(sem, 0) == 0 &&
          WaitForSingleObject(sem, 0) == 0 && WaitForSingleObject(sem, 0) == WAIT_TIMEOUT, "세마포어");
    CloseHandle(sem);
    HANDLE mx = CreateMutexW(NULL, TRUE, NULL);
    check(WaitForSingleObject(mx, 0) == 0 && ReleaseMutex(mx) && ReleaseMutex(mx) && !ReleaseMutex(mx),
          "뮤텍스는 재진입하고 소유자만 놓음");
    CloseHandle(mx);

    HANDLE me = NULL;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me, 0, FALSE, 2);
    check(me != NULL && QueueUserAPC(apc, me, 7) && SleepEx(0, TRUE) == 0xC0 /* WAIT_IO_COMPLETION */ &&
          apc_ran == 7, "QueueUserAPC와 SleepEx(경보 가능)");
    if (me) CloseHandle(me);

    DWORD code = 0;
    /* an APC from another thread wakes an alertable wait; one queued to a
     * thread made suspended runs before its start routine */
    apc_ran = 0;
    HANDLE sleeper = CreateThread(NULL, 0, alert_sleeper, NULL, 0, NULL);
    Sleep(50);
    check(sleeper && QueueUserAPC(apc, sleeper, 11) && WaitForSingleObject(sleeper, 5000) == 0 &&
          GetExitCodeThread(sleeper, &code) && code == 0xC0 && apc_ran == 11,
          "다른 스레드가 넣은 APC가 SleepEx(INFINITE, TRUE)를 깨움");
    if (sleeper) CloseHandle(sleeper);
    apc_ran = 0;
    HANDLE late = CreateThread(NULL, 0, report_apc, NULL, 4 /* CREATE_SUSPENDED */, NULL);
    check(late && QueueUserAPC(apc, late, 12) && ResumeThread(late) == 1 && WaitForSingleObject(late, 5000) == 0 &&
          GetExitCodeThread(late, &code) && code == 12, "멈춘 채 만든 스레드의 APC는 시작 함수보다 먼저");
    if (late) CloseHandle(late);

    /* a waitable timer's completion routine: an APC of the thread that set it */
    HANDLE tm = CreateWaitableTimerW(NULL, FALSE, NULL);
    LONGLONG due = -200000;                     /* 20 ms */
    timer_runs = 0;
    int woke = 0;
    if (tm && SetWaitableTimer(tm, &due, 10, timer_apc, (void *)&timer_runs, FALSE))
        for (int i = 0; i < 50 && timer_runs < 3; i++) woke += SleepEx(1000, TRUE) == 0xC0;
    check(timer_runs >= 3 && woke >= 1 && timer_arg_ok, "대기 타이머의 완료 루틴 (주기 10ms, 세 번)");
    if (tm) {
        CancelWaitableTimer(tm);
        LONG runs = timer_runs;
        SleepEx(50, TRUE);
        check(timer_runs == runs, "CancelWaitableTimer 뒤로는 완료 루틴이 없음");
        CloseHandle(tm);
    }

    /* the thread pool */
    HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
    pool_sum = 0;
    check(QueueUserWorkItem(legacy_work, (void *)done, 0) && WaitForSingleObject(done, 5000) == 0 && pool_sum == 1,
          "QueueUserWorkItem");
    check(TrySubmitThreadpoolCallback(simple_work, (void *)done, NULL) && WaitForSingleObject(done, 5000) == 0 &&
          pool_sum == 3, "TrySubmitThreadpoolCallback과 SetEventWhenCallbackReturns");
    PTP_WORK w = CreateThreadpoolWork(object_work, (void *)&pool_sum, NULL);
    if (w) {
        for (int i = 0; i < 5; i++) SubmitThreadpoolWork(w);
        WaitForThreadpoolWorkCallbacks(w, FALSE);
        CloseThreadpoolWork(w);
    }
    check(w && pool_sum == 3 + 5 * 10, "CreateThreadpoolWork를 다섯 번 내고 다 기다림");
    PTP_TIMER pt = CreateThreadpoolTimer(timer_work, (void *)done, NULL);
    LONGLONG soon = -100000;                    /* 10 ms */
    if (pt) SetThreadpoolTimer(pt, &soon, 0, 0);
    check(pt && WaitForSingleObject(done, 5000) == 0, "스레드 풀 타이머");
    if (pt) {
        SetThreadpoolTimer(pt, NULL, 0, 0);
        WaitForThreadpoolTimerCallbacks(pt, TRUE);
        CloseThreadpoolTimer(pt);
    }
    HANDLE go = CreateEventW(NULL, TRUE, FALSE, NULL);
    wait_result = 99;
    PTP_WAIT pw = CreateThreadpoolWait(wait_work, (void *)done, NULL);
    if (pw) SetThreadpoolWait(pw, go, NULL);
    Sleep(20);
    SetEvent(go);
    check(pw && WaitForSingleObject(done, 5000) == 0 && wait_result == 0, "스레드 풀 대기 (이벤트에 신호)");
    if (pw) {
        WaitForThreadpoolWaitCallbacks(pw, FALSE);
        CloseThreadpoolWait(pw);
    }
    ResetEvent(go);
    HANDLE rw = NULL;
    legacy_timeouts = 0;
    check(RegisterWaitForSingleObject(&rw, go, legacy_wait, (void *)done, 10, 0) &&
          WaitForSingleObject(done, 5000) == 0 && legacy_timeouts > 0 && UnregisterWaitEx(rw, (HANDLE)-1),
          "RegisterWaitForSingleObject (시간 초과로 부름)");
    HANDLE q = CreateTimerQueue(), qt = NULL;
    legacy_timeouts = 0;
    check(q && CreateTimerQueueTimer(&qt, q, legacy_wait, (void *)done, 10, 0, 0) &&
          WaitForSingleObject(done, 5000) == 0 && legacy_timeouts == 1 && DeleteTimerQueueTimer(q, qt, (HANDLE)-1) &&
          DeleteTimerQueueEx(q, NULL), "타이머 큐 타이머");
    CloseHandle(go);
    CloseHandle(done);
}

/* ---- structured exception handling ---- */

static volatile int finally_ran;
static volatile int zero;

static int filter(DWORD code, DWORD want)
{
    return code == want ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static __declspec(noinline) void inner_raise(void)
{
    __try {
        RaiseException(0xE0001234, 0, 0, NULL);
    } __finally {
        finally_ran++;
    }
}

/* clang's __try sees exceptions only from calls (as MSVC without /EHa),
 * so the faults happen in functions of their own */
static __declspec(noinline) void write_null(void)
{
    *(volatile int *)0 = 1;
}

static __declspec(noinline) int divide(int a, int b)
{
    return a / b;
}

static __declspec(noinline) int deep(int n)
{
    if (n == 0) {
        volatile int *p = (int *)(ULONG_PTR)0x10;
        return *p;
    }
    return deep(n - 1) + 1;
}

static volatile LONG veh_calls;
static LONG WINAPI veh(EXCEPTION_POINTERS *ep)
{
    if (ep->record->code == EXCEPTION_BREAKPOINT) {
        veh_calls++;
        /* step over int3 and carry on */
        *(DWORD64 *)((char *)ep->context + 0xf8) += 1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void check_seh(void)
{
    int caught = 0;
    DWORD code = 0;
    __try {
        write_null();
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        caught = 1;
    }
    check(caught && code == EXCEPTION_ACCESS_VIOLATION, "__try/__except로 잘못된 메모리 접근을 잡음");

    caught = 0;
    __try {
        caught = divide(10, zero);
    } __except (filter(GetExceptionCode(), EXCEPTION_INT_DIVIDE_BY_ZERO)) {
        caught = -1;
    }
    check(caught == -1, "0으로 나누기를 잡음");

    caught = 0;
    finally_ran = 0;
    __try {
        inner_raise();
    } __except (filter(GetExceptionCode(), 0xE0001234)) {
        caught = 1;
    }
    check(caught && finally_ran == 1, "RaiseException과, 되감으며 도는 __finally");

    caught = 0;
    __try {
        __try {
            deep(20);
        } __except (filter(GetExceptionCode(), 0xE0000000)) {
            caught = 2;     /* not this one */
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        caught = 1;
    }
    check(caught == 1, "스무 겹 깊은 곳의 예외를 바깥 처리기가 잡음");

    void *h = AddVectoredExceptionHandler(1, veh);
    __debugbreak();
    __debugbreak();
    RemoveVectoredExceptionHandler(h);
    check(veh_calls == 2, "벡터 예외 처리기가 int3를 넘기고 계속함");

    void *frames[16];
    WORD nf = RtlCaptureStackBackTrace(0, 16, frames, NULL);
    check(nf >= 2, "RtlCaptureStackBackTrace");
}

/* ---- the user, the registry, random numbers, folders, processes ---- */

#define ERROR_INSUFFICIENT_BUFFER 122

static int cstrlen(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void check_system(void)
{
    char name[64];
    DWORD size = 1;
    check(!GetUserNameA(name, &size) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && size > 1,
          "GetUserNameA는 버퍼가 작으면 필요한 크기를 알려 줌");
    size = sizeof name;
    check(GetUserNameA(name, &size) && name[0] && size == (DWORD)cstrlen(name) + 1, "GetUserNameA");

    HANDLE key = (HANDLE)1;
    long r = RegOpenKeyExA((HANDLE)(ULONG_PTR)0x80000002u, "SOFTWARE\\Ditto\\없는 키", 0, 0x20019, &key);
    check(r == 2, "없는 레지스트리 키는 ERROR_FILE_NOT_FOUND");
    check(!key && RegCloseKey(key) == 6, "실패한 열기는 키를 주지 않고, 그 NULL은 닫을 수 없음 (ERROR_INVALID_HANDLE)");

    ULONG_PTR prov = 0;
    check(CryptAcquireContextA(&prov, NULL, NULL, 1, 0xF0000000u) && prov, "CryptAcquireContextA");
    BYTE a[32] = {0}, b[32] = {0};
    check(CryptGenRandom(prov, sizeof a, a) && CryptGenRandom(prov, sizeof b, b), "CryptGenRandom");
    int same = 0, zero = 0;
    for (unsigned i = 0; i < sizeof a; i++) same += a[i] == b[i], zero += a[i] == 0;
    check(same < 8 && zero < 8, "CryptGenRandom이 매번 다른 바이트를 줌");
    check(CryptReleaseContext(prov, 0), "CryptReleaseContext");

    char dir[260];
    WCHAR wenv[260];
    char env[260];
    check(SHGetFolderPathA(NULL, 0x1a, NULL, 0, dir) == 0, "SHGetFolderPathA(CSIDL_APPDATA)");
    DWORD n = GetEnvironmentVariableW(L"APPDATA", wenv, 260);
    env[0] = 0;
    if (n) WideCharToMultiByte(65001, 0, wenv, -1, env, sizeof env, NULL, NULL);
    check(n && ceq(dir, env), "CSIDL_APPDATA는 APPDATA 환경 변수와 같음");
    check(SHGetFolderPathA(NULL, 0x7f, NULL, 0, dir) != 0, "모르는 폴더 번호는 오류");

    DWORD ids[1024], needed = 0, me = GetCurrentProcessId();
    BOOL ok = EnumProcesses(ids, sizeof ids, &needed);
    int found = 0;
    for (DWORD i = 0; ok && i < needed / sizeof(DWORD); i++) found |= ids[i] == me;
    check(ok && needed >= sizeof(DWORD) && found, "EnumProcesses가 자기 프로세스를 찾음");
}

/* ---- optional strings ----
 *
 * Programs hand NULL for a string that is optional, or to the string
 * functions that take it: what Windows does, not a crash in winrun. */

static void check_null_strings(void)
{
    WCHAR buf[8] = { 'x', 0 }, out[8];
    WORD types[4];
    check(lstrlenW(NULL) == 0, "lstrlenW(NULL)은 0");
    check(lstrcpyW(buf, NULL) == NULL && buf[0] == 'x', "lstrcpyW에 NULL을 주면 NULL, 버퍼는 그대로");
    check(lstrcatW(buf, NULL) == NULL && buf[0] == 'x', "lstrcatW에 NULL을 주면 NULL");
    check(lstrcmpW(NULL, NULL) == 0 && lstrcmpW(NULL, L"") < 0 && lstrcmpW(L"", NULL) > 0,
          "lstrcmpW: NULL은 어떤 문자열보다 작고 NULL과는 같음");
    SetLastError(0);
    check(CompareStringW(0, 0, NULL, -1, L"a", -1) == 0 && GetLastError() == 87,
          "CompareStringW에 NULL은 ERROR_INVALID_PARAMETER");
    SetLastError(0);
    check(CompareStringOrdinal(L"a", -1, NULL, -1, 0) == 0 && GetLastError() == 87,
          "CompareStringOrdinal에 NULL은 ERROR_INVALID_PARAMETER");
    SetLastError(0);
    check(LCMapStringW(0, 0x200, NULL, -1, out, 8) == 0 && GetLastError() == 87,
          "LCMapStringW에 NULL은 ERROR_INVALID_PARAMETER");
    SetLastError(0);
    check(!GetStringTypeW(1, NULL, -1, types) && GetLastError() == 87,
          "GetStringTypeW에 NULL은 ERROR_INVALID_PARAMETER");
    check(LCMapStringW(0, 0x200, L"ab", -1, out, 8) == 3 && out[0] == 'A' && out[1] == 'B' && !out[2],
          "LCMapStringW는 여전히 대문자로 바꿈");
}

/* ---- processes and pipes ---- */

static void check_process(const WCHAR *self)
{
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    check(CreatePipe(&rd, &wr, &sa, 0), "CreatePipe");
    WCHAR cmd[600];
    int n = 0;
    cmd[n++] = '"';
    for (const WCHAR *p = self; *p; p++) cmd[n++] = *p;
    /* three backslashes and a quote: one backslash and a quote */
    const WCHAR *rest = L"\" child \"두 단어\" a\\\\\\\"b";
    for (const WCHAR *p = rest; *p; p++) cmd[n++] = *p;
    cmd[n] = 0;
    STARTUPINFOW si = {sizeof si};
    si.flags = STARTF_USESTDHANDLES;
    si.in = GetStdHandle(STD_INPUT_HANDLE);
    si.out = wr;
    si.err = wr;
    PROCESS_INFORMATION pi;
    SetEnvironmentVariableW(L"PECHECK_VALUE", L"환경 변수 값");
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    check(ok, "CreateProcessW로 자기 자신을 실행");
    CloseHandle(wr);
    char buf[512];
    DWORD got = 0, r;
    while (got < sizeof buf - 1 && ReadFile(rd, buf + got, sizeof buf - 1 - got, &r, NULL) && r) got += r;
    buf[got] = 0;
    check(GetLastError() == ERROR_BROKEN_PIPE || got > 0, "파이프는 끝에서 ERROR_BROKEN_PIPE");
    CloseHandle(rd);
    if (ok) {
        check(WaitForSingleObject(pi.process, 20000) == 0, "자식 프로세스를 기다림");
        DWORD code = 0;
        GetExitCodeProcess(pi.process, &code);
        check(code == 3, "자식의 종료 코드");
        CloseHandle(pi.process);
        CloseHandle(pi.thread);
    }
    check(ceq(buf, "인자 3개|두 단어|a\\\"b|환경 변수 값\n"), "자식이 받은 인자와 환경 변수");
    if (!ceq(buf, "인자 3개|두 단어|a\\\"b|환경 변수 값\n")) {
        put("  받은 것: ");
        put(buf);
    }
}

/* a digest as lower-case hex, to compare with the published values */
static int hex_is(const BYTE *d, DWORD n, const char *want)
{
    for (DWORD i = 0; i < n; i++) {
        if (want[2 * i] != "0123456789abcdef"[d[i] >> 4] || want[2 * i + 1] != "0123456789abcdef"[d[i] & 15])
            return 0;
    }
    return want[2 * n] == 0;
}

typedef long(WINAPI *stream_rw)(void *, void *, ULONG, ULONG *);
typedef long(WINAPI *stream_seek)(void *, LONGLONG, DWORD, ULONGLONG *);
typedef ULONG(WINAPI *com_rel)(void *);

static DWORD WINAPI sleeper(void *p)
{
    WaitForSingleObject(p, 10000);
    return 0;
}

static void check_newer(void)
{
    /* CryptoAPI's digests of "abc" (FIPS 180 and RFC 1321) */
    static const struct {
        unsigned alg;
        DWORD len;
        const char *hex;
    } want[] = {
        {0x8003, 16, "900150983cd24fb0d6963f7d28e17f72"},
        {0x8004, 20, "a9993e364706816aba3e25717850c26c9cd0d89d"},
        {0x800c, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
    };
    ULONG_PTR prov = 0;
    CryptAcquireContextA(&prov, NULL, NULL, 1, 0xF0000000);
    int all = 1;
    for (int i = 0; i < 3; i++) {
        ULONG_PTR h = 0;
        BYTE d[64];
        DWORD n = sizeof d;
        int ok = CryptCreateHash(prov, want[i].alg, 0, 0, &h) && CryptHashData(h, (const BYTE *)"abc", 3, 0) &&
                 CryptGetHashParam(h, 2, d, &n, 0) && n == want[i].len && hex_is(d, n, want[i].hex);
        if (h) CryptDestroyHash(h);
        all &= ok;
    }
    check(all, "CryptCreateHash: MD5, SHA-1, SHA-256");
    CryptReleaseContext(prov, 0);

    /* CNG's HMAC-SHA-256, RFC 4231 test case 2 */
    void *alg = NULL, *hh = NULL;
    BYTE mac[32];
    int ok = BCryptOpenAlgorithmProvider(&alg, L"SHA256", NULL, 8) == 0 &&
             BCryptCreateHash(alg, &hh, NULL, 0, (const BYTE *)"Jefe", 4, 0) == 0 &&
             BCryptHashData(hh, (const BYTE *)"what do ya want for nothing?", 28, 0) == 0 &&
             BCryptFinishHash(hh, mac, 32, 0) == 0 &&
             hex_is(mac, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    check(ok, "BCryptCreateHash: HMAC-SHA-256");

    /* a stream in memory: write, go back, read */
    void *s = NULL;
    char back[8] = {0};
    ULONG got = 0;
    ok = CreateStreamOnHGlobal(NULL, TRUE, &s) == 0;
    if (ok) {
        void **vt = *(void ***)s;
        ok = ((stream_rw)vt[4])(s, "stream", 6, &got) == 0 && got == 6 &&
             ((stream_seek)vt[5])(s, 1, 0, NULL) == 0 && ((stream_rw)vt[3])(s, back, 5, &got) == 0 && got == 5 &&
             ceq(back, "tream");
        ((com_rel)vt[2])(s);
    }
    check(ok, "CreateStreamOnHGlobal: 쓰고 되돌아가 읽음");

    static const BYTE iid_unknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    LPWSTR gs = NULL;
    check(StringFromCLSID(iid_unknown, &gs) == 0 && gs && weq(gs, L"{00000000-0000-0000-C000-000000000046}"),
          "StringFromCLSID");
    if (gs) CoTaskMemFree(gs);

    /* a shortcut: the shell's ShellLink, saved as a .lnk and read back */
    static const BYTE clsid_link[16] = {0x01, 0x14, 0x02, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    static const BYTE iid_link[16] = {0xF9, 0x14, 0x02, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    static const BYTE iid_file[16] = {0x0B, 0x01, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    typedef long(WINAPI * set_s)(void *, LPCWSTR);
    typedef long(WINAPI * get_s)(void *, LPWSTR, int);
    typedef long(WINAPI * qi_f)(void *, const void *, void **);
    typedef long(WINAPI * file_f)(void *, LPCWSTR, DWORD);
    WCHAR lnk[300], got_path[300];
    GetTempPathW(260, lnk);
    lstrcatW(lnk, L"pecheck.lnk");
    void *link = NULL, *pf = NULL;
    ok = CoCreateInstance(clsid_link, NULL, 1, iid_link, &link) == 0 && link;
    if (ok) {
        void **vt = *(void ***)link;
        ok = ((set_s)vt[20])(link, L"C:\\Windows\\notepad.exe") == 0 && ((set_s)vt[11])(link, L"a.txt") == 0 &&
             ((qi_f)vt[0])(link, iid_file, &pf) == 0 && pf && ((file_f)(*(void ***)pf)[6])(pf, lnk, 1) == 0;
        if (pf) ((com_rel)(*(void ***)pf)[2])(pf);
        ((com_rel)vt[2])(link);
    }
    link = pf = NULL;
    if (ok) ok = CoCreateInstance(clsid_link, NULL, 1, iid_file, &pf) == 0 && pf &&
                 ((file_f)(*(void ***)pf)[5])(pf, lnk, 0) == 0 && ((qi_f)(*(void ***)pf)[0])(pf, iid_link, &link) == 0;
    if (ok) {
        void **vt = *(void ***)link;
        typedef long(WINAPI * path_f)(void *, LPWSTR, int, void *, DWORD);
        ok = ((path_f)vt[3])(link, got_path, 300, NULL, 0) == 0 && weq(got_path, L"C:\\Windows\\notepad.exe") &&
             ((get_s)vt[10])(link, got_path, 300) == 0 && weq(got_path, L"a.txt");
    }
    if (link) ((com_rel)(*(void ***)link)[2])(link);
    if (pf) ((com_rel)(*(void ***)pf)[2])(pf);
    DeleteFileW(lnk);
    check(ok, "CoCreateInstance(CLSID_ShellLink): .lnk로 저장하고 다시 읽음");

    /* a completion port: a posted packet comes back as it went */
    HANDLE port = CreateIoCompletionPort((HANDLE)(LONG_PTR)-1, NULL, 0, 1);
    DWORD n = 0;
    ULONG_PTR key = 0;
    void *ov = NULL;
    check(port && PostQueuedCompletionStatus(port, 42, 7, (void *)0x1234) &&
              GetQueuedCompletionStatus(port, &n, &key, &ov, 1000) && n == 42 && key == 7 && ov == (void *)0x1234,
          "PostQueuedCompletionStatus와 GetQueuedCompletionStatus");
    check(!GetQueuedCompletionStatus(port, &n, &key, &ov, 10) && GetLastError() == 258 /* WAIT_TIMEOUT */,
          "빈 완료 포트는 시간이 다 되면 끝남");
    CloseHandle(port);

    /* a named event, opened again by its name */
    HANDLE e = CreateEventW(NULL, TRUE, FALSE, L"pecheck-이름있는-이벤트");
    HANDLE e2 = OpenEventW(0x1F0003, FALSE, L"pecheck-이름있는-이벤트");
    check(e && e2 && SetEvent(e2) && WaitForSingleObject(e, 0) == 0, "이름 있는 이벤트를 OpenEventW로 다시 엶");

    /* a thread, opened again by its id */
    DWORD tid = 0;
    HANDLE go = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, sleeper, go, 0, &tid);
    HANDLE t2 = OpenThread(0x1F03FF, FALSE, tid);
    SetEvent(go);
    check(t2 && GetThreadId(t2) == tid && WaitForSingleObject(t2, 10000) == 0, "OpenThread는 스레드를 id로 찾음");
    CloseHandle(go);
    CloseHandle(t2);
    CloseHandle(t);
    CloseHandle(e2);
    CloseHandle(e);

    /* a SID as text, and back */
    void *sid = NULL;
    LPWSTR text = NULL;
    check(ConvertStringSidToSidW(L"S-1-5-32-544", &sid) && ConvertSidToStringSidW(sid, &text) &&
              weq(text, L"S-1-5-32-544"),
          "ConvertStringSidToSidW와 ConvertSidToStringSidW");
    if (sid) LocalFree(sid);
    if (text) LocalFree(text);
}


/* a function found the way Chromium's sandbox finds ntdll's: by walking
 * the module's export directory, not through GetProcAddress */
static void *export_by_walk(HMODULE m, const char *want)
{
    const BYTE *b = (const BYTE *)m;
    const BYTE *nt = b + *(const DWORD *)(b + 0x3c);
    DWORD rva = *(const DWORD *)(nt + 24 + 112);
    if (!rva) return NULL;
    const DWORD *d = (const DWORD *)(b + rva);
    DWORD n = d[6];
    const DWORD *names = (const DWORD *)(b + d[8]), *funcs = (const DWORD *)(b + d[7]);
    const WORD *ords = (const WORD *)(b + d[9]);
    for (DWORD i = 0; i < n; i++)
        if (ceq((const char *)(b + names[i]), want)) return (void *)(b + funcs[ords[i]]);
    return NULL;
}

typedef NTSTATUS(WINAPI *nt_close_fn)(HANDLE);

static void check_exports(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    nt_close_fn close = (nt_close_fn)export_by_walk(nt, "NtClose");
    HANDLE e = CreateEventW(NULL, TRUE, FALSE, NULL);
    check(close && close(e) == 0, "ntdll의 내보내기 표를 직접 읽어 찾은 NtClose");
    check(export_by_walk(nt, "RtlGetVersion") && export_by_walk(nt, "ZwClose") && export_by_walk(nt, "memcpy"),
          "ntdll의 내보내기 표에 Rtl, Zw, C 라이브러리 함수");
}

static int child(void)
{
    int argc;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    char num[2] = {(char)('0' + argc - 1), 0};
    put("인자 ");
    put(num);
    put("개");
    for (int i = 2; i < argc; i++) {
        put("|");
        putw(argv[i]);
    }
    WCHAR v[64];
    put("|");
    if (GetEnvironmentVariableW(L"PECHECK_VALUE", v, 64)) putw(v);
    put("\n");
    LocalFree(argv);
    return argc - 1;
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    int argc;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 2 && weq(argv[1], L"child")) ExitProcess(child());
    if (argc >= 2 && weq(argv[1], L"crash")) {
        put("이제 0번지를 씁니다\n");
        *(volatile int *)0 = 1;
        ExitProcess(0);
    }
    put("pecheck: Ditto의 윈도우 호환 층 검사\n");
    check_basics();
    check_console();
    check_files();
    check_memory();
    check_threads();
    check_seh();
    check_system();
    check_null_strings();
    check_process(argv[0]);
    check_newer();
    check_exports();
    put("검사 ");
    putn(checks);
    put("개 중 실패 ");
    putn(failures);
    put("개\n");
    (void)puthex;
    ExitProcess(failures);
}
