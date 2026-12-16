/*
 * dlltest.exe: a Windows program that brings DLLs of its own, as most do.
 *
 *   dlla.dll   imported normally; it imports dllb.dll in turn
 *   dllb.dll   also imported by this program with /delayload
 *   dllc.dll   loaded at run time with LoadLibrary
 *
 * Checks that the loader finds them beside the program, maps the two that
 * want the same base, binds imports by name, by ordinal and through
 * forwarders, runs DllMain in the right order, gives the DLL its own
 * static TLS in every thread, unwinds an exception raised in a DLL into
 * the program, and answers GetModuleHandle, GetProcAddress,
 * GetModuleFileName, LoadLibrary and the toolhelp module list.  When the
 * program ends the DLLs hear DLL_PROCESS_DETACH, dlla before dllb.
 *
 * SPDX-License-Identifier: MIT
 */
#include "common.h"

IMP int add(int, int);
IMP int square_plus(int);
IMP int tls_value(void);
IMP int fwd_mul(int, int);
IMP int attach_seq;
IMP int counts[4];
IMP int mul(int, int);              /* from dllb.dll, delay-loaded */
IMP void raise_it(void);

/* the delay-load helper the linker wants; Ditto binds delay-loaded
 * imports when the program loads, so it is never called */
void *__delayLoadHelper2(const void *desc, void **slot)
{
    return 0;
}

typedef struct {
    DWORD size, module_id, pid, usage, proc_usage;
    BYTE *base;
    DWORD base_size;
    HMODULE module;
    WCHAR name[256];
    WCHAR path[260];
} MODULEENTRY32W;
IMP BOOL WINAPI Module32FirstW(HANDLE, MODULEENTRY32W *);
IMP BOOL WINAPI Module32NextW(HANDLE, MODULEENTRY32W *);

static int failures, checks;

static void putn(long long v)
{
    char b[24];
    int i = 23, neg = v < 0;
    unsigned long long u = neg ? -(unsigned long long)v : (unsigned long long)v;
    b[i] = 0;
    do b[--i] = '0' + u % 10; while (u /= 10);
    if (neg) b[--i] = '-';
    out(b + i);
}

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    out(ok ? "통과: " : "실패: ");
    out(what);
    out("\n");
}

static int wends(const WCHAR *s, const char *tail)
{
    int n = lstrlenW(s), m = 0;
    while (tail[m]) m++;
    if (n < m) return 0;
    for (int i = 0; i < m; i++) {
        WCHAR c = s[n - m + i], t = (WCHAR)tail[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != t) return 0;
    }
    return 1;
}

static int seq(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static DWORD WINAPI worker(void *arg)
{
    /* a new thread starts with the DLL's TLS initial value */
    int a = tls_value(), b = tls_value();
    return a == 7 && b == 8;
}

typedef int (*int_fn)(void);
typedef int (*int2_fn)(int, int);

int start(void)
{
    /* importing, by name and through another DLL */
    check(add(2, 3) == 5, "dlla.dll의 함수를 이름으로 가져옴");
    check(square_plus(6) == 37, "dlla.dll이 dllb.dll에서 가져온 함수를 부름");
    check(fwd_mul(6, 7) == 42, "dlla.dll의 전달 내보내기(fwd_mul → dllb.mul)를 가져옴");
    check(mul(5, 5) == 25, "지연 로드한 dllb.dll의 함수");
    check(attach_seq == 100, "dllb.dll의 DllMain이 dlla.dll보다 먼저 불림");
    check(counts[DLL_PROCESS_ATTACH] == 1, "dlla.dll의 DllMain이 프로세스 시작을 한 번 들음");

    HMODULE a = GetModuleHandleA("DLLA"), b = GetModuleHandleA("dllb.dll");
    check(a && b && a != b, "GetModuleHandle이 두 DLL을 대소문자와 .dll 없이도 찾음");
    check((ULONG_PTR)a != 0x180000000ull || (ULONG_PTR)b != 0x180000000ull, "같은 기준 주소를 원하는 두 DLL 중 하나가 옮겨짐");
    const char *const *greeting = (const char *const *)GetProcAddress(b, "dllb_greeting");
    check(greeting && seq(*greeting, "dllb의 문자열"), "옮겨진 DLL의 포인터가 재배치됨");

    int_fn sec = (int_fn)GetProcAddress(a, (const char *)5);
    check(sec && sec() == 55, "GetProcAddress로 서수(5)만 있는 내보내기를 찾음");
    int2_fn fm = (int2_fn)GetProcAddress(a, "fwd_mul");
    check(fm && fm(3, 4) == 12, "GetProcAddress가 다른 DLL로의 전달을 따라감");
    check(GetProcAddress(a, "fwd_tick") == GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetTickCount"),
          "시스템 DLL로의 전달(kernel32.GetTickCount)");
    SetLastError(0);
    check(!GetProcAddress(a, "nothing") && GetLastError() == 127, "없는 함수는 NULL, 오류 127");

    WCHAR path[260];
    DWORD n = GetModuleFileNameW(a, path, 260);
    check(n && wends(path, "\\dlla.dll"), "GetModuleFileName이 DLL의 경로를 줌");
    n = GetModuleFileNameW(NULL, path, 260);
    check(n && wends(path, "\\dlltest.exe"), "GetModuleFileName(NULL)은 프로그램의 경로");
    HMODULE from = NULL;
    check(GetModuleHandleExW(4, (LPCWSTR)(void *)add, &from) && from == a, "주소로 모듈 찾기(GetModuleHandleEx)");

    /* static TLS in a DLL, in this thread and a new one */
    int t1 = tls_value(), t2 = tls_value();
    check(t1 == 7 && t2 == 8, "DLL의 정적 TLS 변수");
    int before = counts[DLL_THREAD_ATTACH];
    HANDLE th = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    DWORD code = 0;
    WaitForSingleObject(th, INFINITE);
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    check(code == 1, "새 스레드는 DLL의 TLS를 처음 값으로 받음");
    check(counts[DLL_THREAD_ATTACH] == before + 1 && counts[DLL_THREAD_DETACH] >= 1, "DllMain이 스레드 시작과 끝을 들음");
    check(tls_value() == 9, "다른 스레드가 이 스레드의 TLS를 건드리지 않음");

    /* an exception raised inside a DLL, caught here */
    int caught = 0;
    __try {
        raise_it();
    } __except (GetExceptionCode() == 0xE0004321 ? 1 : 0) {
        caught = 1;
    }
    check(caught, "DLL에서 일어난 예외를 프로그램의 __except가 잡음");

    /* LoadLibrary */
    HMODULE c = LoadLibraryA("dllc.dll");
    check(c != NULL, "LoadLibrary로 dllc.dll을 불러옴");
    int_fn hello = c ? (int_fn)GetProcAddress(c, "hello") : NULL;
    int_fn three = c ? (int_fn)GetProcAddress(c, (const char *)3) : NULL;
    check(hello && hello() == 42 && three && three() == 3, "불러온 DLL의 함수를 이름과 서수로 찾음");
    int (*dc)(int) = c ? (int (*)(int))GetProcAddress(c, "dllc_calls") : NULL;
    check(dc && dc(DLL_PROCESS_ATTACH) == 1, "불러올 때 DllMain이 불림");
    th = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    check(dc && dc(DLL_THREAD_ATTACH) == 0, "DisableThreadLibraryCalls 뒤로는 스레드 소식을 듣지 않음");
    check(LoadLibraryA("DLLC") == c && GetModuleHandleA("dllc") == c, "다시 불러오면 같은 모듈");
    check(FreeLibrary(c) && FreeLibrary(c), "FreeLibrary");
    SetLastError(0);
    check(LoadLibraryA("nothere.dll") == NULL && GetLastError() == 126, "없는 DLL은 NULL, 오류 126");
    check(LoadLibraryA("kernel32.dll") == GetModuleHandleA("KERNEL32"), "시스템 DLL은 Ditto가 제공");

    /* the toolhelp module list */
    HANDLE snap = CreateToolhelp32Snapshot(8 /* TH32CS_SNAPMODULE */, 0);
    MODULEENTRY32W e;
    e.size = sizeof e;
    int seen = 0, total = 0;
    for (BOOL ok = Module32FirstW(snap, &e); ok; ok = Module32NextW(snap, &e)) {
        total++;
        if (wends(e.name, "dlla.dll") && e.module == a) seen |= 1;
        if (wends(e.name, "dllb.dll") && e.module == b) seen |= 2;
        if (wends(e.name, "dllc.dll") && e.module == c) seen |= 4;
        if (wends(e.name, "dlltest.exe")) seen |= 8;
    }
    CloseHandle(snap);
    check(seen == 15 && total == 4, "toolhelp 모듈 목록에 프로그램과 DLL 셋");

    out("통과 ");
    putn(checks - failures);
    out("개, 실패 ");
    putn(failures);
    out("개\n");
    ExitProcess(failures);
    return failures;
}
