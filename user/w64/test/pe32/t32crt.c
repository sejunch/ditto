/* t32crt: a 32-bit program on the C runtime's startup functions and winrun's 32-bit memory
 * (tools/petest.py).  It prints "crt <its first argument> <the checks that passed>": m malloc,
 * realloc and free (cdecl, below 4 GiB, the copy kept), h HeapAlloc, i _initterm calling the
 * program's own functions, c a critical section entered twice and left, s GetSystemInfo, t two
 * threads (_beginthreadex: one returns 42, one ends itself with _endthreadex(7)), q qsort calling
 * the program's comparator (which itself calls into kernel32).
 * SPDX-License-Identifier: MIT */
typedef void(__cdecl *initfn)(void);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) void *__stdcall GetProcessHeap(void);
__declspec(dllimport) void *__stdcall HeapAlloc(void *, unsigned, unsigned long);
__declspec(dllimport) int __stdcall HeapFree(void *, unsigned, void *);
__declspec(dllimport) void __stdcall InitializeCriticalSection(void *);
__declspec(dllimport) void __stdcall EnterCriticalSection(void *);
__declspec(dllimport) void __stdcall LeaveCriticalSection(void *);
__declspec(dllimport) void __stdcall DeleteCriticalSection(void *);
__declspec(dllimport) long __stdcall InterlockedIncrement(long volatile *);
__declspec(dllimport) void __stdcall GetSystemInfo(void *);
__declspec(dllimport) unsigned __stdcall WaitForSingleObject(void *, unsigned);
__declspec(dllimport) int __stdcall GetExitCodeThread(void *, unsigned *);
__declspec(dllimport) int __stdcall CloseHandle(void *);
__declspec(dllimport) unsigned long __cdecl _beginthreadex(void *, unsigned, unsigned(__stdcall *)(void *), void *,
                                                        unsigned, unsigned *);
__declspec(dllimport) void __cdecl _endthreadex(unsigned);
__declspec(dllimport) void __cdecl qsort(void *, unsigned, unsigned, int(__cdecl *)(const void *, const void *));
__declspec(dllimport) int __cdecl __getmainargs(int *, char ***, char ***, int, void *);
__declspec(dllimport) void __cdecl _initterm(initfn *, initfn *);
__declspec(dllimport) void *__cdecl malloc(unsigned);
__declspec(dllimport) void *__cdecl realloc(void *, unsigned);
__declspec(dllimport) void __cdecl free(void *);
__declspec(dllimport) unsigned __cdecl strlen(const char *);
__declspec(dllimport) char *__cdecl strcpy(char *, const char *);
__declspec(dllimport) char *__cdecl strcat(char *, const char *);
__declspec(dllimport) void *__cdecl memset(void *, int, unsigned);

static long inits;
static void __cdecl first(void) { InterlockedIncrement(&inits); }
static void __cdecl second(void) { inits += 10; }
static initfn table[] = { first, 0, second };

static long compares;
static int __cdecl by_value(const void *a, const void *b)
{
    InterlockedIncrement(&compares);
    return *(const int *)a - *(const int *)b;
}

static unsigned __stdcall worker(void *arg)
{
    InterlockedIncrement((long volatile *)arg);
    return 42;
}

static unsigned __stdcall quitter(void *arg)
{
    InterlockedIncrement((long volatile *)arg);
    _endthreadex(7);
    return 1;
}

void __stdcall start(void)
{
    int argc = 0, info = 0;
    char **argv = 0, **envp = 0;
    __getmainargs(&argc, &argv, &envp, 0, &info);
    char *out = malloc(64);
    strcpy(out, "crt ");
    strcat(out, argc > 1 ? argv[1] : "-");
    strcat(out, " ");
    char *big = malloc(100000);
    if (out && big && (unsigned long)big + 100000 > (unsigned long)big) {
        memset(big, 'x', 99999);
        big[99999] = 0;
        big = realloc(big, 300000);
        if (big && strlen(big) == 99999) strcat(out, "m");
        free(big);
    }
    void *h = HeapAlloc(GetProcessHeap(), 8, 1000);
    if (h && ((unsigned char *)h)[999] == 0 && HeapFree(GetProcessHeap(), 0, h)) strcat(out, "h");
    _initterm(table, table + 3);
    if (inits == 11) strcat(out, "i");
    unsigned cs[6];
    InitializeCriticalSection(cs);
    EnterCriticalSection(cs);
    EnterCriticalSection(cs);
    if (cs[2] == 2) {
        LeaveCriticalSection(cs);
        LeaveCriticalSection(cs);
        if (cs[2] == 0) strcat(out, "c");
    }
    DeleteCriticalSection(cs);
    unsigned si[9];
    GetSystemInfo(si);
    if (si[1] == 4096 && si[5] >= 1) strcat(out, "s");
    long ran = 0;
    unsigned tid = 0, c1 = 0, c2 = 0;
    void *t1 = (void *)_beginthreadex(0, 0, worker, (void *)&ran, 0, &tid);
    void *t2 = (void *)_beginthreadex(0, 0, quitter, (void *)&ran, 0, 0);
    if (t1 && t2 && tid && WaitForSingleObject(t1, 20000) == 0 && WaitForSingleObject(t2, 20000) == 0 &&
        GetExitCodeThread(t1, &c1) && GetExitCodeThread(t2, &c2) && c1 == 42 && c2 == 7 && ran == 2)
        strcat(out, "t");
    CloseHandle(t1);
    CloseHandle(t2);
    int v[9] = { 5, 3, 9, 1, 7, 2, 8, 6, 4 };
    qsort(v, 9, sizeof *v, by_value);
    int sorted = compares > 0;
    for (int i = 0; i < 9; i++) sorted &= v[i] == i + 1;
    if (sorted) strcat(out, "q");
    unsigned n;
    WriteFile(GetStdHandle(-11), out, strlen(out), &n, 0);
    free(out);
    ExitProcess(0);
}
