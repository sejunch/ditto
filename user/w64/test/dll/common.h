/*
 * common.h: what the test DLLs and dlltest.exe share: output, the TLS
 * directory the C library would normally supply, and a DllMain that
 * counts what it hears.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../win.h"

#define DLL_PROCESS_DETACH 0
#define DLL_PROCESS_ATTACH 1
#define DLL_THREAD_ATTACH 2
#define DLL_THREAD_DETACH 3
#define EXPORT __declspec(dllexport)

IMP HMODULE WINAPI LoadLibraryA(const char *);
IMP HMODULE WINAPI GetModuleHandleA(const char *);
IMP BOOL WINAPI GetModuleHandleExW(DWORD, LPCWSTR, HMODULE *);
IMP BOOL WINAPI FreeLibrary(HMODULE);
IMP BOOL WINAPI DisableThreadLibraryCalls(HMODULE);
IMP HANDLE WINAPI CreateToolhelp32Snapshot(DWORD, DWORD);
IMP DWORD WINAPI GetTickCount(void);

int _fltused;

static inline void out(const char *s)
{
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

/* static TLS: the TLS directory, written out (see pecheck.c) */
ULONG _tls_index;
#pragma section(".tls", read, write)
#pragma section(".tls$ZZZ", read, write)
__declspec(allocate(".tls")) char _tls_start = 0;
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;
typedef void (WINAPI *TLS_CB)(void *, DWORD, void *);
#pragma section(".CRT$XLA", read)
#pragma section(".CRT$XLZ", read)
__declspec(allocate(".CRT$XLA")) const TLS_CB __xl_a = 0;
__declspec(allocate(".CRT$XLZ")) const TLS_CB __xl_z = 0;
const struct {
    ULONGLONG start, end, index, callbacks;
    DWORD zero_fill, characteristics;
} _tls_used = {
    (ULONGLONG)&_tls_start, (ULONGLONG)&_tls_end, (ULONGLONG)&_tls_index, (ULONGLONG)(&__xl_a + 1), 0, 0
};
