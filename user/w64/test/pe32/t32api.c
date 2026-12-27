/* t32api: a 32-bit Windows program for winrun (make check-pe32, tools/pe32test.c) that calls the
 * functions installers and the programs they install reach for, each found with GetProcAddress
 * as NSIS's System plugin finds them: mutexes, semaphores, events and waits, slim locks,
 * condition variables and one-time initialization in their 4-byte 32-bit forms, Toolhelp,
 * WoW64, module handles, memory queries, 64-bit arguments and results (edx:eax), OVERLAPPED,
 * shell folders, the command line split, window enumeration with a 32-bit callback, security
 * descriptors in their 20-byte form, UUIDs, and more.  Each check prints "ok" or "FAIL" and
 * its name; the last line counts them, and the exit status is the number that failed.
 * SPDX-License-Identifier: MIT */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;
typedef unsigned short wchar;
#define API __stdcall

__declspec(dllimport) void API ExitProcess(unsigned);
__declspec(dllimport) void *API GetStdHandle(unsigned);
__declspec(dllimport) int API WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) void *API LoadLibraryA(const char *);
__declspec(dllimport) void *API GetProcAddress(void *, const char *);
__declspec(dllimport) unsigned API GetLastError(void);
__declspec(dllimport) void API SetLastError(unsigned);

/* clang may call these for structure copies and zeroing */
void *memset(void *d, int c, unsigned n)
{
    u8 *p = d;
    while (n--) *p++ = (u8)c;
    return d;
}

void *memcpy(void *d, const void *s, unsigned n)
{
    u8 *p = d;
    const u8 *q = s;
    while (n--) *p++ = *q++;
    return d;
}

static void *out;
static int passed, failed;

static unsigned slen(const char *s)
{
    unsigned n = 0;
    while (s[n]) n++;
    return n;
}

static unsigned wlen(const wchar *s)
{
    unsigned n = 0;
    while (s[n]) n++;
    return n;
}

static int wsame(const wchar *a, const char *b)
{
    while (*a && *a == (u8)*b) a++, b++;
    return *a == (u8)*b;
}

static int wends(const wchar *a, const char *b)
{
    unsigned n = wlen(a), m = slen(b);
    return n >= m && wsame(a + n - m, b);
}

static void say(const char *s)
{
    unsigned n;
    WriteFile(out, s, slen(s), &n, 0);
}

static void check(const char *name, int ok)
{
    say(ok ? "ok   " : "FAIL ");
    say(name);
    say("\n");
    if (ok) passed++;
    else failed++;
}

static void *k32, *adv, *sh32, *user, *shlw, *ole, *rpc;

/* a function by name; a missing one fails its check and is a stub that returns 0 */
static int API none(void) { return 0; }
static void *fn(void *mod, const char *name)
{
    void *p = GetProcAddress(mod, name);
    if (!p) {
        say("FAIL GetProcAddress ");
        say(name);
        say("\n");
        failed++;
        return (void *)none;
    }
    return p;
}

#define CALL(mod, ret, name, proto, ...) ((ret(API *) proto)fn(mod, #name))(__VA_ARGS__)
#define K(ret, name, proto, ...) CALL(k32, ret, name, proto, __VA_ARGS__)
#define CURPROC ((void *)-1)

static void mutexes(void)
{
    static const wchar name[] = L"ditto-t32api-mutex";
    u32 sa[3] = { 12, 0, 1 };                           /* SECURITY_ATTRIBUTES, 12 bytes here */
    SetLastError(0);
    void *a = K(void *, CreateMutexW, (void *, int, const wchar *), sa, 1, name);
    check("CreateMutexW makes a named mutex", a && GetLastError() == 0);
    void *b = K(void *, CreateMutexW, (void *, int, const wchar *), 0, 0, name);
    check("CreateMutexW again says ERROR_ALREADY_EXISTS", b && GetLastError() == 183);
    void *c = K(void *, OpenMutexW, (u32, int, const wchar *), 0x100000, 0, name);
    check("OpenMutexW opens it", c != 0);
    void *d = K(void *, CreateMutexA, (void *, int, const char *), 0, 0, "ditto-t32api-mutex");
    check("CreateMutexA finds the same name", d && GetLastError() == 183);
    check("ReleaseMutex by its owner", K(int, ReleaseMutex, (void *), a));
    check("the released mutex can be taken", K(u32, WaitForSingleObject, (void *, u32), c, 0) == 0);
    check("and released through another handle", K(int, ReleaseMutex, (void *), c));
    void *ex = K(void *, CreateMutexExW, (void *, const wchar *, u32, u32), 0, 0, 1 /* INITIAL_OWNER */, 0x1f0001);
    check("CreateMutexExW owned", ex && K(int, ReleaseMutex, (void *), ex));
    void *h[] = { a, b, c, d, ex };
    for (int i = 0; i < 5; i++) K(int, CloseHandle, (void *), h[i]);
}

static void semaphores_and_events(void)
{
    void *s = K(void *, CreateSemaphoreW, (void *, int, int, const wchar *), 0, 1, 2, L"ditto-t32api-sem");
    check("CreateSemaphoreW", s != 0);
    check("a count of one is taken once", K(u32, WaitForSingleObject, (void *, u32), s, 0) == 0 &&
                                             K(u32, WaitForSingleObject, (void *, u32), s, 0) == 0x102);
    int prev = 7;
    check("ReleaseSemaphore gives the count before", K(int, ReleaseSemaphore, (void *, int, int *), s, 1, &prev) && prev == 0);
    void *s2 = K(void *, OpenSemaphoreW, (u32, int, const wchar *), 0x1f0003, 0, L"ditto-t32api-sem");
    check("OpenSemaphoreW", s2 && K(u32, WaitForSingleObject, (void *, u32), s2, 0) == 0);
    void *e = K(void *, CreateEventExW, (void *, const wchar *, u32, u32), 0, L"ditto-t32api-ev", 1, 0x1f0003);
    void *e2 = K(void *, OpenEventW, (u32, int, const wchar *), 0x1f0003, 0, L"ditto-t32api-ev");
    check("CreateEventExW and OpenEventW", e && e2);
    K(int, SetEvent, (void *), e2);
    check("an event set through one handle is seen through the other",
          K(u32, WaitForSingleObjectEx, (void *, u32, int), e, 0, 0) == 0);
    void *both[2] = { s, e };
    check("WaitForMultipleObjectsEx with 32-bit handles",
          K(u32, WaitForMultipleObjectsEx, (u32, void **, int, u32, int), 2, both, 0, 0, 0) == 1);
    check("PulseEvent", K(int, PulseEvent, (void *), e));
    void *t = K(void *, CreateWaitableTimerW, (void *, int, const wchar *), 0, 1, 0);
    long long due = -10000;                             /* 1 ms from now */
    check("a waitable timer", t && K(int, SetWaitableTimer, (void *, long long *, int, void *, void *, int), t, &due, 0, 0, 0, 0) &&
                                  K(u32, WaitForSingleObject, (void *, u32), t, 2000) == 0);
    void *h[] = { s, s2, e, e2, t };
    for (int i = 0; i < 5; i++) K(int, CloseHandle, (void *), h[i]);
}

/* slim locks, condition variables, one-time initialization: one pointer each here, with guards */
static struct { u32 before, lock, after; } srw = { 0x11111111, 0, 0x22222222 };
static struct { u32 before, cv, after; } cv = { 0x33333333, 0, 0x44444444 };
static struct { u32 before, once, after; } once = { 0x55555555, 0, 0x66666666 };
static volatile u32 counter, ready;

static u32 API adder(void *arg)
{
    for (int i = 0; i < 20000; i++) {
        K(void, AcquireSRWLockExclusive, (void *), &srw.lock);
        counter++;
        K(void, ReleaseSRWLockExclusive, (void *), &srw.lock);
    }
    return 0;
}

static u32 API waker(void *arg)
{
    K(void, Sleep, (u32), 20);
    K(void, AcquireSRWLockExclusive, (void *), &srw.lock);
    ready = 1;
    K(void, ReleaseSRWLockExclusive, (void *), &srw.lock);
    K(void, WakeAllConditionVariable, (void *), &cv.cv);
    return 0;
}

static int once_calls;
static int API once_fn(void *o, void *param, void **ctx)
{
    once_calls++;
    *ctx = (void *)((u32)param + 0x1230);
    return 1;
}

static void locks(void)
{
    K(void, InitializeSRWLock, (void *), &srw.lock);
    K(void, AcquireSRWLockShared, (void *), &srw.lock);
    check("a shared lock lets another reader in", K(u8, TryAcquireSRWLockShared, (void *), &srw.lock));
    check("and keeps a writer out", !K(u8, TryAcquireSRWLockExclusive, (void *), &srw.lock));
    K(void, ReleaseSRWLockShared, (void *), &srw.lock);
    K(void, ReleaseSRWLockShared, (void *), &srw.lock);
    check("a free lock takes a writer", K(u8, TryAcquireSRWLockExclusive, (void *), &srw.lock));
    K(void, ReleaseSRWLockExclusive, (void *), &srw.lock);
    void *t[2];
    for (int i = 0; i < 2; i++)
        t[i] = K(void *, CreateThread, (void *, u32, void *, void *, u32, u32 *), 0, 0, (void *)adder, 0, 0, 0);
    K(u32, WaitForMultipleObjects, (u32, void **, int, u32), 2, t, 1, 30000);
    check("two threads count under an exclusive lock", counter == 40000);
    check("the lock is 4 bytes", srw.before == 0x11111111 && srw.after == 0x22222222 && srw.lock == 0);
    K(int, CloseHandle, (void *), t[0]);
    K(int, CloseHandle, (void *), t[1]);

    K(void, InitializeConditionVariable, (void *), &cv.cv);
    K(void, AcquireSRWLockExclusive, (void *), &srw.lock);
    SetLastError(0);
    int r = K(int, SleepConditionVariableSRW, (void *, void *, u32, u32), &cv.cv, &srw.lock, 10, 0);
    check("SleepConditionVariableSRW times out", !r && GetLastError() == 1460);
    void *w = K(void *, CreateThread, (void *, u32, void *, void *, u32, u32 *), 0, 0, (void *)waker, 0, 0, 0);
    while (!ready)
        if (!K(int, SleepConditionVariableSRW, (void *, void *, u32, u32), &cv.cv, &srw.lock, 5000, 0)) break;
    K(void, ReleaseSRWLockExclusive, (void *), &srw.lock);
    check("and wakes when another thread wakes it", ready == 1);
    K(u32, WaitForSingleObject, (void *, u32), w, 5000);
    K(int, CloseHandle, (void *), w);
    check("the condition variable is 4 bytes", cv.before == 0x33333333 && cv.after == 0x44444444);
    u32 cs[6];
    K(void, InitializeCriticalSection, (void *), cs);
    K(void, EnterCriticalSection, (void *), cs);
    SetLastError(0);
    r = K(int, SleepConditionVariableCS, (void *, void *, u32), &cv.cv, cs, 10);
    check("SleepConditionVariableCS times out and holds the section again", !r && GetLastError() == 1460 && cs[2] == 1);
    K(void, LeaveCriticalSection, (void *), cs);
    K(void, DeleteCriticalSection, (void *), cs);

    void *ctx = 0;
    K(void, InitOnceInitialize, (void *), &once.once);
    int a = K(int, InitOnceExecuteOnce, (void *, void *, void *, void **), &once.once, (void *)once_fn, (void *)4, &ctx);
    void *ctx2 = 0;
    int b = K(int, InitOnceExecuteOnce, (void *, void *, void *, void **), &once.once, (void *)once_fn, (void *)8, &ctx2);
    check("InitOnceExecuteOnce calls the 32-bit function once", a && b && once_calls == 1 && (u32)ctx == 0x1234 &&
                                                                    (u32)ctx2 == 0x1234);
    check("INIT_ONCE is 4 bytes", once.before == 0x55555555 && once.after == 0x66666666);
    u32 o2 = 0;
    int pending = 0;
    a = K(int, InitOnceBeginInitialize, (void *, u32, int *, void **), &o2, 0, &pending, &ctx);
    b = K(int, InitOnceComplete, (void *, u32, void *), &o2, 0, (void *)0x5670);
    int pending2 = 1;
    int c = K(int, InitOnceBeginInitialize, (void *, u32, int *, void **), &o2, 1, &pending2, &ctx);
    check("InitOnceBeginInitialize and InitOnceComplete", a && pending && b && c && !pending2 && (u32)ctx == 0x5670);
}

/* PROCESSENTRY32W (556 bytes) and MODULEENTRY32W (1064) in their 32-bit layouts */
static u32 pe_buf[556 / 4], me_buf[1064 / 4];

/* SLIST_HEADER: 8 bytes here, 8-aligned; entries begin with a 4-byte Next */
static struct { u64 head; u32 after; } __attribute__((aligned(8))) sl = { 0, 0x88888888 };
static u32 entries[3][2];

static void slists(void)
{
    K(void, InitializeSListHead, (void *), &sl.head);
    for (int i = 0; i < 3; i++) K(void *, InterlockedPushEntrySList, (void *, void *), &sl.head, entries[i]);
    check("InterlockedPushEntrySList: depth 3", K(u16, QueryDepthSList, (void *), &sl.head) == 3);
    check("InterlockedPopEntrySList: the last pushed", K(void *, InterlockedPopEntrySList, (void *), &sl.head) == entries[2]);
    u32 *rest = K(u32 *, InterlockedFlushSList, (void *), &sl.head);
    check("InterlockedFlushSList: the rest, linked", rest == entries[1] && rest[0] == (u32)entries[0] && !entries[0][0] &&
                                                   K(u16, QueryDepthSList, (void *), &sl.head) == 0);
    check("SLIST_HEADER is 8 bytes", sl.after == 0x88888888 && (u32)sl.head == 0);
}

static void toolhelp(void)
{
    u32 me = K(u32, GetCurrentProcessId, (void));
    void *snap = K(void *, CreateToolhelp32Snapshot, (u32, u32), 2, 0);
    pe_buf[0] = 556;
    int found = 0, ok = K(int, Process32FirstW, (void *, void *), snap, pe_buf);
    for (; ok; ok = K(int, Process32NextW, (void *, void *), snap, pe_buf))
        if (pe_buf[2] == me && wends((wchar *)((u8 *)pe_buf + 36), "t32api.exe")) found = 1;
    check("Process32FirstW and NextW find this process by its id and name", found);
    K(int, CloseHandle, (void *), snap);
    snap = K(void *, CreateToolhelp32Snapshot, (u32, u32), 8, 0);
    me_buf[0] = 1064;
    ok = K(int, Module32FirstW, (void *, void *), snap, me_buf);
    void *self = K(void *, GetModuleHandleW, (const wchar *), 0);
    check("Module32FirstW: the .exe at its base", ok && me_buf[7] == (u32)self && me_buf[5] == (u32)self &&
                                                  wends((wchar *)((u8 *)me_buf + 32), "t32api.exe"));
    K(int, CloseHandle, (void *), snap);
    void *mods[8];
    u32 need = 0;
    check("EnumProcessModules: the .exe first", K(int, K32EnumProcessModules, (void *, void **, u32, u32 *), CURPROC,
                                                  mods, sizeof mods, &need) && need >= 4 && mods[0] == self);
}

static int marker(void) { return 1; }

static void wow64_and_modules(void)
{
    int wow = 0;
    check("IsWow64Process: yes", K(int, IsWow64Process, (void *, int *), CURPROC, &wow) && wow);
    void *old = (void *)1;
    check("Wow64DisableWow64FsRedirection and Revert", K(int, Wow64DisableWow64FsRedirection, (void **), &old) &&
                                                        K(int, Wow64RevertWow64FsRedirection, (void *), old));
    static wchar buf[260];
    u32 n = K(u32, GetSystemWow64DirectoryW, (wchar *, u32), buf, 260);
    check("GetSystemWow64DirectoryW", n == wlen(buf) && wends(buf, "SysWOW64"));
    u16 si[18];
    K(void, GetNativeSystemInfo, (void *), si);
    check("GetNativeSystemInfo: an x64 machine", si[0] == 9);
    void *m = 0, *self = K(void *, GetModuleHandleW, (const wchar *), 0);
    check("GetModuleHandleExW from an address in the .exe",
          K(int, GetModuleHandleExW, (u32, const void *, void **), 6, (const void *)marker, &m) && m == self);
    m = (void *)1;
    check("GetModuleHandleExA by name", K(int, GetModuleHandleExA, (u32, const char *, void **), 0, "kernel32.dll", &m) && m != 0 &&
                                         m == K(void *, GetModuleHandleA, (const char *), "kernel32.dll"));
    n = 260;
    check("QueryFullProcessImageNameW: this program",
          K(int, QueryFullProcessImageNameW, (void *, u32, wchar *, u32 *), CURPROC, 0, buf, &n) && wends(buf, "t32api.exe") &&
              n == wlen(buf));
    check("GetModuleBaseNameW", K(u32, K32GetModuleBaseNameW, (void *, void *, wchar *, u32), CURPROC, 0, buf, 260) == 10 &&
                                     wsame(buf, "t32api.exe"));
}

static void memory(void)
{
    u32 mbi[8];
    int local = 0;
    mbi[7] = 0xabcdabcd;
    u32 n = K(u32, VirtualQuery, (const void *, void *, u32), &local, mbi, 28);
    check("VirtualQuery: 28 bytes, the stack page committed and readable",
          n == 28 && mbi[0] <= (u32)&local && (u32)&local - mbi[0] < mbi[3] && mbi[4] == 0x1000 && mbi[7] == 0xabcdabcd);
    u32 lo = 0, hi = 0;
    K(void, GetCurrentThreadStackLimits, (u32 *, u32 *), &lo, &hi);
    check("GetCurrentThreadStackLimits: this 32-bit stack", lo < (u32)&local && (u32)&local < hi);
    u32 pmc[10];
    pmc[0] = 40;
    check("GetProcessMemoryInfo, 40 bytes", K(int, K32GetProcessMemoryInfo, (void *, void *, u32), CURPROC, pmc, 40) &&
                                                pmc[3] > 0);
    static u8 lpi[24 * 80];
    u32 len = 0;
    int r = K(int, GetLogicalProcessorInformation, (void *, u32 *), 0, &len);
    int e = GetLastError();
    check("GetLogicalProcessorInformation asks for 24 bytes an entry", !r && e == 122 && len && len % 24 == 0);
    check("and fills them", len <= sizeof lpi && K(int, GetLogicalProcessorInformation, (void *, u32 *), lpi, &len) &&
                                lpi[0] == 1 && *(u32 *)(lpi + 4) <= 7);
    u32 heaps[2] = { 0, 0 };
    check("GetProcessHeaps: the process heap",
          K(u32, GetProcessHeaps, (u32, void **), 2, (void **)heaps) == 1 && heaps[0] == (u32)K(void *, GetProcessHeap, (void)));
}

static void files_and_64_bits(void)
{
    static wchar dir[260], path[260];
    K(u32, GetTempPathW, (u32, wchar *), 260, dir);
    K(u32, GetTempFileNameW, (const wchar *, const wchar *, u32, wchar *), dir, L"t32", 0, path);
    void *f = K(void *, CreateFileW, (const wchar *, u32, u32, void *, u32, u32, void *), path, 0xc0000000, 0, 0, 2, 0x80, 0);
    static u8 data[100];
    for (int i = 0; i < 100; i++) data[i] = (u8)i;
    unsigned n = 0;
    K(int, WriteFile, (void *, const void *, u32, u32 *, void *), f, data, 100, &n, 0);
    long long pos = -1;
    check("SetFilePointerEx: a LARGE_INTEGER by value",
          K(int, SetFilePointerEx, (void *, long long, long long *, u32), f, 10, &pos, 0) && pos == 10);
    check("SetFilePointerEx past 4 GiB", K(int, SetFilePointerEx, (void *, long long, long long *, u32), f, 0x100000005ll, &pos, 0) &&
                                           pos == 0x100000005ll);
    u32 ov[5] = { 0, 0, 20, 0, 0 };                     /* OVERLAPPED: read at offset 20 */
    u8 b = 0;
    n = 0;
    check("ReadFile at an OVERLAPPED offset", K(int, ReadFile, (void *, void *, u32, u32 *, void *), f, &b, 1, &n, ov) &&
                                                n == 1 && b == 20 && ov[1] == 1);
    K(int, CloseHandle, (void *), f);
    u32 attrs[9];
    check("GetFileAttributesExW", K(int, GetFileAttributesExW, (const wchar *, int, void *), path, 0, attrs) && attrs[8] == 100);
    K(int, DeleteFileW, (const wchar *), path);
    u64 mask = K(u64, VerSetConditionMask, (u64, u32, u8), 0x1234567800000000ull, 2 /* MAJOR */, 3 /* >= */);
    check("VerSetConditionMask: 64 bits in and back in edx:eax", mask == 0x1234567800000018ull);
    u32 vi[71];
    memset(vi, 0, sizeof vi);
    vi[0] = 284;
    vi[1] = 6;
    mask = K(u64, VerSetConditionMask, (u64, u32, u8), 0, 2, 3);
    check("VerifyVersionInfoW: Windows 6 or later", K(int, VerifyVersionInfoW, (void *, u32, u64), vi, 2, mask));
    long long ft = 0;
    K(void, GetSystemTimePreciseAsFileTime, (long long *), &ft);
    check("GetSystemTimePreciseAsFileTime", ft > 0x01d0000000000000ll);
    void *rd = 0, *wr = 0;
    check("CreatePipe", K(int, CreatePipe, (void **, void **, void *, u32), &rd, &wr, 0, 0) && rd && wr);
    n = 0;
    K(int, WriteFile, (void *, const void *, u32, u32 *, void *), wr, "pipe", 4, &n, 0);
    static char got[8];
    u32 avail = 0;
    check("PeekNamedPipe and ReadFile through it", K(int, PeekNamedPipe, (void *, void *, u32, u32 *, u32 *, u32 *), rd, 0, 0, 0,
                                                       &avail, 0) && avail == 4 &&
                                                       K(int, ReadFile, (void *, void *, u32, u32 *, void *), rd, got, 8, &n, 0) &&
                                                       n == 4 && got[0] == 'p' && got[3] == 'e');
    K(int, CloseHandle, (void *), rd);
    K(int, CloseHandle, (void *), wr);
}

static int API count_window(void *hwnd, u32 lp)
{
    (*(u32 *)lp)++;
    return 1;
}

static void shell_and_strings(void)
{
    static wchar buf[260];
    check("SHGetSpecialFolderPathW: the roaming AppData",
          CALL(sh32, int, SHGetSpecialFolderPathW, (void *, wchar *, int, int), 0, buf, 0x1a, 0) && wends(buf, "Roaming"));
    check("SHGetFolderPathW: Program Files (x86)",
          CALL(sh32, int, SHGetFolderPathW, (void *, int, void *, u32, wchar *), 0, 0x2a, 0, 0, buf) == 0 && wlen(buf) > 3);
    static const u8 local_appdata[16] = { 0x85, 0x27, 0xb3, 0xf1, 0xba, 0x6f, 0xcf, 0x4f,
                                          0x9d, 0x55, 0x7b, 0x8e, 0x7f, 0x15, 0x70, 0x91 };
    wchar *kp = 0;
    check("SHGetKnownFolderPath: below 4 GiB, freed with CoTaskMemFree",
          CALL(sh32, int, SHGetKnownFolderPath, (const void *, u32, void *, wchar **), local_appdata, 0, 0, &kp) == 0 && kp &&
              wends(kp, "Local"));
    CALL(ole, void, CoTaskMemFree, (void *), kp);
    int argc = 0;
    wchar **argv = CALL(sh32, wchar **, CommandLineToArgvW, (const wchar *, int *), L"a \"b c\" d", &argc);
    check("CommandLineToArgvW", argv && argc == 3 && wsame(argv[1], "b c") && wsame(argv[2], "d") && !argv[3]);
    K(void *, LocalFree, (void *), argv);
    wchar *dup = CALL(shlw, wchar *, StrDupW, (const wchar *), L"dup");
    check("StrDupW", dup && wsame(dup, "dup"));
    K(void *, LocalFree, (void *), dup);
    wchar *file = CALL(shlw, wchar *, PathFindFileNameW, (const wchar *), L"C:\\a\\b.txt");
    check("PathFindFileNameW points into its argument", file && wsame(file, "b.txt"));
    check("CompareStringOrdinal ignoring case", K(int, CompareStringOrdinal, (const wchar *, int, const wchar *, int, int),
                                                  L"abc", -1, L"ABC", -1, 1) == 2);
    check("IsDBCSLeadByteEx: Korean (949) yes, UTF-8 no", K(int, IsDBCSLeadByteEx, (u32, u8), 949, 0xb0) &&
                                                             !K(int, IsDBCSLeadByteEx, (u32, u8), 65001, 0xb0));
    const char *han = "\xed\x95\x9c" "a";
    check("CharNextExA over a UTF-8 character", CALL(user, const char *, CharNextExA, (u16, const char *, u32), 65001, han, 0) ==
                                                    han + 3);
    char *msg = 0;
    u32 n = K(u32, FormatMessageA, (u32, const void *, u32, u32, char **, u32, void *), 0x1100, 0, 2, 0, &msg, 0, 0);
    check("FormatMessageA with ALLOCATE_BUFFER", n && msg && slen(msg) == n);
    K(void *, LocalFree, (void *), msg);
    void *wnd = CALL(user, void *, CreateWindowExW, (u32, const wchar *, const wchar *, u32, int, int, int, int, void *, void *,
                                                     void *, void *), 0, L"STATIC", L"t32api", 0, 0, 0, 10, 10, 0, 0, 0, 0);
    u32 windows = 0;
    CALL(user, int, EnumWindows, (void *, u32), (void *)count_window, (u32)&windows);
    check("EnumWindows calls the 32-bit function for each window", wnd && windows >= 1);
    CALL(user, int, DestroyWindow, (void *), wnd);
    static u8 guid[16];
    wchar *s = 0;
    check("UuidCreate and UuidToStringW", CALL(rpc, int, UuidCreate, (void *), guid) == 0 &&
                                              CALL(rpc, int, UuidToStringW, (const void *, wchar **), guid, &s) == 0 && s &&
                                              wlen(s) == 36 && s[8] == '-');
    CALL(rpc, int, RpcStringFreeW, (wchar **), &s);
    check("RpcStringFreeW", s == 0);
}

static void security(void)
{
    static struct { u8 sd[20]; u32 guard; } d = { { 0 }, 0x77777777 };
    check("InitializeSecurityDescriptor: 20 bytes",
          CALL(adv, int, InitializeSecurityDescriptor, (void *, u32), d.sd, 1) && d.guard == 0x77777777 && d.sd[0] == 1);
    check("SetSecurityDescriptorDacl", CALL(adv, int, SetSecurityDescriptorDacl, (void *, int, void *, int), d.sd, 1, 0, 0) &&
                                           d.guard == 0x77777777);
    int present = 0, def = 1;
    void *acl = (void *)1;
    check("GetSecurityDescriptorDacl", CALL(adv, int, GetSecurityDescriptorDacl, (void *, int *, void **, int *), d.sd, &present,
                                            &acl, &def) && present && !acl && !def);
    check("IsValidSecurityDescriptor", CALL(adv, int, IsValidSecurityDescriptor, (void *), d.sd));
    check("GetSecurityDescriptorLength", CALL(adv, u32, GetSecurityDescriptorLength, (void *), d.sd) == 20);
    static u8 rnd[16];
    check("RtlGenRandom (SystemFunction036)", CALL(adv, int, SystemFunction036, (void *, u32), rnd, 16));
    void *prev = K(void *, SetUnhandledExceptionFilter, (void *), (void *)marker);
    check("SetUnhandledExceptionFilter gives back the one before",
          K(void *, SetUnhandledExceptionFilter, (void *), prev) == (void *)marker);
}

static char *put(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

static char *num(char *p, u32 v)
{
    char d[12];
    int n = 0;
    do d[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) *p++ = d[--n];
    return p;
}

static void *ws2;
#define WS(ret, name, proto, ...) CALL(ws2, ret, name, proto, __VA_ARGS__)

static void sockets(void)
{
    static u8 wsa[400];
    check("WSAStartup: a 400-byte WSADATA", WS(int, WSAStartup, (u16, void *), 0x202, wsa) == 0 && *(u16 *)wsa == 0x202 &&
                                             wsa[4] == 'W' && wsa[261] == 'R');
    check("ws2_32 by number: 23 is socket", GetProcAddress(ws2, (const char *)23) == GetProcAddress(ws2, "socket"));
    void *wsk = LoadLibraryA("wsock32.dll"), *cc = LoadLibraryA("comctl32.dll"), *ds = LoadLibraryA("dsound.dll");
    check("by number: wsock32 115 is WSAStartup, comctl32 17 InitCommonControls, dsound 1 DirectSoundCreate",
          wsk && cc && ds && GetProcAddress(wsk, (const char *)115) == GetProcAddress(wsk, "WSAStartup") &&
          GetProcAddress(wsk, (const char *)57) == GetProcAddress(wsk, "gethostname") &&
          GetProcAddress(cc, (const char *)17) == GetProcAddress(cc, "InitCommonControls") &&
          GetProcAddress(ds, (const char *)1) == GetProcAddress(ds, "DirectSoundCreate") &&
          GetProcAddress(ds, (const char *)1) != 0);
    u32 l = WS(u32, socket, (int, int, int), 2, 1, 6);
    u8 sa[16];
    memset(sa, 0, 16);
    sa[0] = 2;                                          /* AF_INET, port 0, 127.0.0.1 */
    *(u32 *)(sa + 4) = WS(u32, inet_addr, (const char *), "127.0.0.1");
    int len = 16;
    check("socket, bind, listen, getsockname", l != ~0u && WS(int, bind, (u32, void *, int), l, sa, 16) == 0 &&
                                                   WS(int, listen, (u32, int), l, 1) == 0 &&
                                                   WS(int, getsockname, (u32, void *, int *), l, sa, &len) == 0 && sa[2] | sa[3]);
    u32 c = WS(u32, socket, (int, int, int), 2, 1, 6);
    check("connect", WS(int, connect, (u32, void *, int), c, sa, 16) == 0);
    u32 set[65] = { 1, l };
    u32 tv[2] = { 5, 0 };
    check("select with a 32-bit fd_set", WS(int, select, (int, void *, void *, void *, void *), 0, set, 0, 0, tv) == 1 &&
                                         set[0] == 1 && WS(int, __WSAFDIsSet, (u32, void *), l, set));
    u32 a = WS(u32, accept, (u32, void *, int *), l, 0, 0);
    static char buf[8];
    check("accept, send, recv", a != ~0u && WS(int, send, (u32, const char *, int, int), c, "ping", 4, 0) == 4 &&
                                    WS(int, recv, (u32, char *, int, int), a, buf, 8, 0) == 4 && buf[0] == 'p' && buf[3] == 'g');
    u32 pfd[2] = { a, 0x100 };                          /* WSAPOLLFD: the socket, events POLLRDNORM, revents */
    WS(int, send, (u32, const char *, int, int), c, "x", 1, 0);
    check("WSAPoll with an 8-byte WSAPOLLFD", WS(int, WSAPoll, (void *, u32, int), pfd, 1, 5000) == 1 && (pfd[1] >> 16) & 0x100);
    WS(int, closesocket, (u32), a);
    WS(int, closesocket, (u32), c);
    WS(int, closesocket, (u32), l);
    const char *t = WS(const char *, inet_ntoa, (u32), 0x0100007f);
    check("inet_ntoa below 4 GiB", t && t[0] == '1' && slen(t) == 9);
    u32 hints[8] = { 4, 2, 1, 0 };                      /* AI_NUMERICHOST, AF_INET, SOCK_STREAM */
    u32 *ai = 0;
    check("getaddrinfo: a 32-byte addrinfo", WS(int, getaddrinfo, (const char *, const char *, void *, void *), "127.0.0.1",
                                                 "80", hints, &ai) == 0 && ai && ai[1] == 2 && ai[4] == 16 &&
                                                 ((u8 *)ai[6])[3] == 80 && ((u8 *)ai[6])[4] == 127);
    WS(void, freeaddrinfo, (void *), ai);
    u32 *h = WS(u32 *, gethostbyname, (const char *), "localhost");
    check("gethostbyname: a 32-bit hostent", h && (h[2] >> 16) == 4 && h[3] && ((u8 **)h[3])[0][0] == 127);
}

static void *gdi;
static int fonts_seen;
static int API font_cb(const u16 *lf, const void *tm, u32 type, u32 lp)
{
    if (lp == 0x1234 && wlen(lf + 14) && lf[0]) fonts_seen++;   /* lfFaceName at 28, lfHeight first */
    return 1;
}

static void drawing_and_more(void)
{
    u32 bmi[10];
    memset(bmi, 0, sizeof bmi);
    bmi[0] = 40;
    bmi[1] = 8;
    bmi[2] = (u32)-8;                                   /* top-down */
    bmi[3] = 1 | 32 << 16;
    u32 *bits = 0;
    void *dib = CALL(gdi, void *, CreateDIBSection, (void *, void *, u32, u32 **, void *, u32), 0, bmi, 0, &bits, 0, 0);
    check("CreateDIBSection: its pixels below 4 GiB, writable", dib && bits && (bits[9] = 0x00112233, 1));
    void *dc = CALL(gdi, void *, CreateCompatibleDC, (void *), 0);
    CALL(gdi, void *, SelectObject, (void *, void *), dc, dib);
    check("and drawn on through a DC", CALL(gdi, u32, GetPixel, (void *, int, int), dc, 1, 1) == 0x00332211 &&
                                         CALL(gdi, int, PatBlt, (void *, int, int, int, int, u32), dc, 0, 0, 8, 8, 0x00ff0062) &&
                                         bits[0] == 0xffffff);
    CALL(gdi, int, DeleteDC, (void *), dc);
    CALL(gdi, int, DeleteObject, (void *), dib);
    static u32 px[4] = { 1, 2, 3, 4 };
    u32 bm[6] = { 0, 2, 2, 8, 1 | 32 << 16, (u32)px };
    void *b = CALL(gdi, void *, CreateBitmapIndirect, (void *), bm);
    check("CreateBitmapIndirect: a 24-byte BITMAP", b != 0);
    CALL(gdi, int, DeleteObject, (void *), b);
    u32 lb[3] = { 0, 0x0000ff, 0 };                     /* LOGBRUSH, 12 bytes */
    void *pen = CALL(gdi, void *, ExtCreatePen, (u32, u32, void *, u32, void *), 0x10000, 2, lb, 0, 0);
    check("ExtCreatePen: a 12-byte LOGBRUSH", pen != 0);
    CALL(gdi, int, DeleteObject, (void *), pen);
    static u8 want[92];
    want[23] = 1;                                       /* DEFAULT_CHARSET */
    void *sdc = CALL(user, void *, GetDC, (void *), 0);
    CALL(gdi, int, EnumFontFamiliesExW, (void *, void *, void *, u32, u32), sdc, want, (void *)font_cb, 0x1234, 0);
    check("EnumFontFamiliesExW calls the 32-bit function with a font", fonts_seen >= 1);
    CALL(user, int, ReleaseDC, (void *, void *), 0, sdc);
    static char up[] = "abc";
    check("CharUpperA", CALL(user, char *, CharUpperA, (char *), up) == up && up[0] == 'A' && up[2] == 'C');
    static char sp[64];
    check("GetShortPathNameA", K(u32, GetShortPathNameA, (const char *, char *, u32), "C:\\x\\y.txt", sp, 64) == 10);
    check("IsUserAnAdmin: yes (as Ditto runs things)", CALL(sh32, int, IsUserAnAdmin, (void)));
    static char loc[16];
    check("GetLocaleInfoA", K(int, GetLocaleInfoA, (u32, u32, char *, int), 0x400, 0x59 /* SISO639LANGNAME */, loc, 16) >= 3 &&
                                loc[0]);
    wchar *d = 0;
    check("SHStrDupW", CALL(shlw, int, SHStrDupW, (const wchar *, wchar **), L"x", &d) == 0 && d && d[0] == 'x');
    CALL(ole, void, CoTaskMemFree, (void *), d);
    check("GetSystemDefaultLangID", K(u16, GetSystemDefaultLangID, (void)) != 0);
}

/* a shortcut through the shell's ShellLink: IShellLinkW, then IPersistFile, saved and read back */
typedef struct { void **vt; } com;
#define METHOD(o, i, ret, proto, ...) ((ret(API *) proto)(o)->vt[i])(__VA_ARGS__)

static void shortcuts(void)
{
    static const u8 clsid[16] = { 0x01, 0x14, 0x02, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
    static const u8 iid_w[16] = { 0xf9, 0x14, 0x02, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
    static const u8 iid_file[16] = { 0x0b, 0x01, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46 };
    CALL(ole, int, CoInitialize, (void *), 0);
    com *link = 0, *file = 0;
    int r = CALL(ole, int, CoCreateInstance, (const void *, void *, u32, const void *, com **), clsid, 0, 1, iid_w, &link);
    check("CoCreateInstance(CLSID_ShellLink): an IShellLinkW", r == 0 && link);
    if (!link) return;
    METHOD(link, 20, int, (com *, const wchar *), link, L"C:\\Program Files\\T32\\t32.exe");          /* SetPath */
    METHOD(link, 11, int, (com *, const wchar *), link, L"--hello");                                  /* SetArguments */
    METHOD(link, 7, int, (com *, const wchar *), link, L"\xd55c\xae00 shortcut");                      /* SetDescription */
    METHOD(link, 17, int, (com *, const wchar *, int), link, L"C:\\t32.ico", 3);                         /* SetIconLocation */
    r = METHOD(link, 0, int, (com *, const void *, com **), link, iid_file, &file);
    static wchar dir[260], path[260];
    K(u32, GetTempPathW, (u32, wchar *), 260, dir);
    unsigned n = wlen(dir);
    const char *name = "t32api link.lnk";
    for (unsigned i = 0; name[i]; i++) dir[n + i] = (u8)name[i];
    dir[n + slen(name)] = 0;
    check("IPersistFile::Save", r == 0 && file && METHOD(file, 6, int, (com *, const wchar *, int), file, dir, 1) == 0);
    METHOD(file, 2, u32, (com *), file);
    METHOD(link, 2, u32, (com *), link);
    link = 0;
    file = 0;
    CALL(ole, int, CoCreateInstance, (const void *, void *, u32, const void *, com **), clsid, 0, 1, iid_file, &file);
    r = file ? METHOD(file, 5, int, (com *, const wchar *, u32), file, dir, 0) : -1;   /* Load */
    if (file) METHOD(file, 0, int, (com *, const void *, com **), file, iid_w, &link);
    int icon = -1;
    if (link) {
        METHOD(link, 3, int, (com *, wchar *, int, void *, u32), link, path, 260, 0, 0);   /* GetPath */
        check("IPersistFile::Load and GetPath give the target back", r == 0 && wsame(path, "C:\\Program Files\\T32\\t32.exe"));
        METHOD(link, 10, int, (com *, wchar *, int), link, path, 260);                   /* GetArguments */
        check("and its arguments", wsame(path, "--hello"));
        METHOD(link, 6, int, (com *, wchar *, int), link, path, 260);                    /* GetDescription */
        METHOD(link, 16, int, (com *, wchar *, int, int *), link, path + 100, 100, &icon); /* GetIconLocation */
        check("its description and icon", path[0] == 0xd55c && path[1] == 0xae00 && icon == 3 && wsame(path + 100, "C:\\t32.ico"));
        METHOD(link, 2, u32, (com *), link);
    } else check("IPersistFile::Load and QueryInterface(IShellLinkW)", 0);
    if (file) METHOD(file, 2, u32, (com *), file);
    K(int, DeleteFileW, (const wchar *), dir);
}

unsigned API start(void)
{
    out = GetStdHandle(-11);
    k32 = LoadLibraryA("kernel32.dll");
    adv = LoadLibraryA("advapi32.dll");
    sh32 = LoadLibraryA("shell32.dll");
    user = LoadLibraryA("user32.dll");
    shlw = LoadLibraryA("shlwapi.dll");
    ole = LoadLibraryA("ole32.dll");
    rpc = LoadLibraryA("rpcrt4.dll");
    ws2 = LoadLibraryA("ws2_32.dll");
    gdi = LoadLibraryA("gdi32.dll");
    check("the system DLLs load", k32 && adv && sh32 && user && shlw && ole && rpc);
    check("a function winrun has gets a stub even without a 32-bit form (packers look up every import)",
          GetProcAddress(k32, "RaiseException") != 0);
    mutexes();
    semaphores_and_events();
    locks();
    slists();
    toolhelp();
    wow64_and_modules();
    memory();
    files_and_64_bits();
    shell_and_strings();
    security();
    sockets();
    drawing_and_more();
    shortcuts();
    static char line[64];
    char *p = line;
    p = put(p, "t32api: ");
    p = num(p, (u32)passed);
    p = put(p, " passed, ");
    p = num(p, (u32)failed);
    p = put(p, " failed\n");
    *p = 0;
    say(line);
    ExitProcess((unsigned)failed);
    return 0;
}
