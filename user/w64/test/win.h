/*
 * win.h: the few Windows declarations the test programs use.  There is no
 * Windows SDK on the build machine, so they are written out here, from
 * Microsoft's documentation; the .def files beside this one list the
 * functions for llvm-dlltool to make import libraries from.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef WIN_H
#define WIN_H

typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef unsigned int DWORD, UINT, ULONG;
typedef int BOOL, LONG, INT;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG, DWORD64;
#ifdef _WIN64
typedef long long LONG_PTR;
typedef unsigned long long ULONG_PTR, SIZE_T;
#else
typedef long LONG_PTR;     /* 32-bit programs (vkcheck.c built for i686) */
typedef unsigned long ULONG_PTR, SIZE_T;
#endif
typedef void *HANDLE, *HMODULE, *PVOID, *LPVOID;
typedef unsigned short WCHAR;
typedef const WCHAR *LPCWSTR;
typedef WCHAR *LPWSTR;
typedef long NTSTATUS;

unsigned long __cdecl _exception_code(void);
#define GetExceptionCode _exception_code
#define WINAPI __stdcall
#define IMP __declspec(dllimport)
#define TRUE 1
#define FALSE 0
#ifndef NULL
#define NULL ((void *)0)
#endif
#define INVALID_HANDLE_VALUE ((HANDLE)(LONG_PTR)-1)
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_SHARE_DELETE 4
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_BEGIN 0
#define FILE_END 2
#define MOVEFILE_REPLACE_EXISTING 1
#define INFINITE 0xffffffffu
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define CP_UTF8 65001
#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_RELEASE 0x8000
#define PAGE_READWRITE 4
#define PAGE_READONLY 2
#define PAGE_EXECUTE_READWRITE 0x40
#define STARTF_USESTDHANDLES 0x100
#define HANDLE_FLAG_INHERIT 1
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ALREADY_EXISTS 183
#define ERROR_FILE_EXISTS 80
#define ERROR_NO_MORE_FILES 18
#define ERROR_BROKEN_PIPE 109
#define EXCEPTION_ACCESS_VIOLATION 0xC0000005u
#define EXCEPTION_INT_DIVIDE_BY_ZERO 0xC0000094u
#define EXCEPTION_BREAKPOINT 0x80000003u
#define EXCEPTION_ILLEGAL_INSTRUCTION 0xC000001Du
#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
#define FORMAT_MESSAGE_FROM_SYSTEM 0x1000
#define FORMAT_MESSAGE_IGNORE_INSERTS 0x200

typedef struct { DWORD low, high; } FILETIME;
typedef struct {
    DWORD attrs;
    FILETIME ctime, atime, wtime;
    DWORD size_high, size_low, reserved0, reserved1;
    WCHAR name[260];
    WCHAR alt_name[14];
    DWORD obsolete[2];
} WIN32_FIND_DATAW;

typedef struct {
    DWORD code, flags;
    void *record;
    void *address;
    DWORD nparams;
    ULONG_PTR info[15];
} EXCEPTION_RECORD;

typedef struct {
    EXCEPTION_RECORD *record;
    void *context;      /* CONTEXT; the tests read only rip, at 0xf8 */
} EXCEPTION_POINTERS;

typedef struct { void *debug; LONG lock; LONG recursion; HANDLE owner, sem; ULONG_PTR spin; } CRITICAL_SECTION;
typedef struct { void *p; } SRWLOCK, CONDITION_VARIABLE;

typedef struct {
    DWORD cb;
    LPWSTR reserved, desktop, title;
    DWORD x, y, xsize, ysize, xchars, ychars, fill, flags;
    WORD show, reserved2_size;
    BYTE *reserved2;
    HANDLE in, out, err;
} STARTUPINFOW;

typedef struct { HANDLE process, thread; DWORD pid, tid; } PROCESS_INFORMATION;

typedef struct { DWORD length; void *sd; BOOL inherit; } SECURITY_ATTRIBUTES;

typedef struct {
    WORD arch, reserved;
    DWORD page_size;
    void *min_addr, *max_addr;
    ULONG_PTR mask;
    DWORD ncpu, type, granularity;
    WORD level, revision;
} SYSTEM_INFO;

typedef DWORD (WINAPI *THREAD_FN)(void *);
typedef LONG (WINAPI *VEH_FN)(EXCEPTION_POINTERS *);

IMP HANDLE WINAPI GetStdHandle(DWORD);
IMP BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
IMP BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
IMP BOOL WINAPI WriteConsoleW(HANDLE, const WCHAR *, DWORD, DWORD *, void *);
IMP BOOL WINAPI GetConsoleMode(HANDLE, DWORD *);
IMP UINT WINAPI GetConsoleOutputCP(void);
IMP int WINAPI WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, char *, int, const char *, BOOL *);
IMP int WINAPI MultiByteToWideChar(UINT, DWORD, const char *, int, LPWSTR, int);
IMP void WINAPI ExitProcess(UINT);
IMP DWORD WINAPI GetLastError(void);
IMP void WINAPI SetLastError(DWORD);
IMP LPWSTR WINAPI GetCommandLineW(void);
IMP HANDLE WINAPI CreateFileW(LPCWSTR, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
IMP BOOL WINAPI CloseHandle(HANDLE);
IMP BOOL WINAPI SetFilePointerEx(HANDLE, LONGLONG, LONGLONG *, DWORD);
IMP BOOL WINAPI GetFileSizeEx(HANDLE, LONGLONG *);
IMP BOOL WINAPI SetEndOfFile(HANDLE);
IMP BOOL WINAPI DeleteFileW(LPCWSTR);
IMP BOOL WINAPI CreateDirectoryW(LPCWSTR, void *);
IMP BOOL WINAPI RemoveDirectoryW(LPCWSTR);
IMP BOOL WINAPI MoveFileExW(LPCWSTR, LPCWSTR, DWORD);
IMP BOOL WINAPI CopyFileW(LPCWSTR, LPCWSTR, BOOL);
IMP DWORD WINAPI GetFileAttributesW(LPCWSTR);
IMP HANDLE WINAPI FindFirstFileW(LPCWSTR, WIN32_FIND_DATAW *);
IMP BOOL WINAPI FindNextFileW(HANDLE, WIN32_FIND_DATAW *);
IMP BOOL WINAPI FindClose(HANDLE);
IMP DWORD WINAPI GetCurrentDirectoryW(DWORD, LPWSTR);
IMP BOOL WINAPI SetCurrentDirectoryW(LPCWSTR);
IMP DWORD WINAPI GetFullPathNameW(LPCWSTR, DWORD, LPWSTR, LPWSTR *);
IMP DWORD WINAPI GetTempPathW(DWORD, LPWSTR);
IMP DWORD WINAPI GetModuleFileNameW(HMODULE, LPWSTR, DWORD);
IMP HMODULE WINAPI GetModuleHandleW(LPCWSTR);
IMP void *WINAPI GetProcAddress(HMODULE, const char *);
IMP DWORD WINAPI FormatMessageW(DWORD, const void *, DWORD, DWORD, LPWSTR, DWORD, void *);
IMP DWORD WINAPI GetEnvironmentVariableW(LPCWSTR, LPWSTR, DWORD);
IMP BOOL WINAPI SetEnvironmentVariableW(LPCWSTR, LPCWSTR);
IMP HANDLE WINAPI CreateThread(void *, SIZE_T, THREAD_FN, void *, DWORD, DWORD *);
IMP DWORD WINAPI WaitForSingleObject(HANDLE, DWORD);
IMP DWORD WINAPI WaitForMultipleObjects(DWORD, const HANDLE *, BOOL, DWORD);
IMP BOOL WINAPI GetExitCodeThread(HANDLE, DWORD *);
IMP DWORD WINAPI GetCurrentThreadId(void);
IMP HANDLE WINAPI CreateEventW(void *, BOOL, BOOL, LPCWSTR);
IMP BOOL WINAPI ResetEvent(HANDLE);
IMP BOOL WINAPI SetEvent(HANDLE);
IMP HANDLE WINAPI CreateMutexW(void *, BOOL, LPCWSTR);
IMP BOOL WINAPI ReleaseMutex(HANDLE);
IMP HANDLE WINAPI CreateSemaphoreW(void *, LONG, LONG, LPCWSTR);
IMP BOOL WINAPI ReleaseSemaphore(HANDLE, LONG, LONG *);
IMP void WINAPI InitializeCriticalSection(CRITICAL_SECTION *);
IMP void WINAPI EnterCriticalSection(CRITICAL_SECTION *);
IMP void WINAPI LeaveCriticalSection(CRITICAL_SECTION *);
IMP void WINAPI DeleteCriticalSection(CRITICAL_SECTION *);
IMP void WINAPI AcquireSRWLockExclusive(SRWLOCK *);
IMP void WINAPI ReleaseSRWLockExclusive(SRWLOCK *);
IMP BOOL WINAPI SleepConditionVariableSRW(CONDITION_VARIABLE *, SRWLOCK *, DWORD, ULONG);
IMP void WINAPI WakeAllConditionVariable(CONDITION_VARIABLE *);
IMP DWORD WINAPI TlsAlloc(void);
IMP BOOL WINAPI TlsSetValue(DWORD, void *);
IMP void *WINAPI TlsGetValue(DWORD);
IMP void WINAPI Sleep(DWORD);
IMP DWORD WINAPI SleepEx(DWORD, BOOL);
IMP DWORD WINAPI QueueUserAPC(void (WINAPI *)(ULONG_PTR), HANDLE, ULONG_PTR);
IMP DWORD WINAPI ResumeThread(HANDLE);
IMP DWORD WINAPI WaitForSingleObjectEx(HANDLE, DWORD, BOOL);
IMP HANDLE WINAPI CreateWaitableTimerW(void *, BOOL, LPCWSTR);
IMP BOOL WINAPI SetWaitableTimer(HANDLE, const LONGLONG *, LONG, void (WINAPI *)(void *, DWORD, DWORD), void *, BOOL);
IMP BOOL WINAPI CancelWaitableTimer(HANDLE);
typedef struct tp_instance *PTP_CALLBACK_INSTANCE;
typedef struct tp_obj *PTP_WORK, *PTP_TIMER, *PTP_WAIT;
IMP BOOL WINAPI QueueUserWorkItem(DWORD (WINAPI *)(void *), void *, ULONG);
IMP BOOL WINAPI TrySubmitThreadpoolCallback(void (WINAPI *)(PTP_CALLBACK_INSTANCE, void *), void *, void *);
IMP PTP_WORK WINAPI CreateThreadpoolWork(void (WINAPI *)(PTP_CALLBACK_INSTANCE, void *, PTP_WORK), void *, void *);
IMP void WINAPI SubmitThreadpoolWork(PTP_WORK);
IMP void WINAPI WaitForThreadpoolWorkCallbacks(PTP_WORK, BOOL);
IMP void WINAPI CloseThreadpoolWork(PTP_WORK);
IMP PTP_TIMER WINAPI CreateThreadpoolTimer(void (WINAPI *)(PTP_CALLBACK_INSTANCE, void *, PTP_TIMER), void *, void *);
IMP void WINAPI SetThreadpoolTimer(PTP_TIMER, const LONGLONG *, DWORD, DWORD);
IMP void WINAPI WaitForThreadpoolTimerCallbacks(PTP_TIMER, BOOL);
IMP void WINAPI CloseThreadpoolTimer(PTP_TIMER);
IMP PTP_WAIT WINAPI CreateThreadpoolWait(void (WINAPI *)(PTP_CALLBACK_INSTANCE, void *, PTP_WAIT, DWORD), void *, void *);
IMP void WINAPI SetThreadpoolWait(PTP_WAIT, HANDLE, const LONGLONG *);
IMP void WINAPI WaitForThreadpoolWaitCallbacks(PTP_WAIT, BOOL);
IMP void WINAPI CloseThreadpoolWait(PTP_WAIT);
IMP void WINAPI SetEventWhenCallbackReturns(PTP_CALLBACK_INSTANCE, HANDLE);
IMP BOOL WINAPI RegisterWaitForSingleObject(HANDLE *, HANDLE, void (WINAPI *)(void *, BYTE), void *, ULONG, ULONG);
IMP BOOL WINAPI UnregisterWaitEx(HANDLE, HANDLE);
IMP HANDLE WINAPI CreateTimerQueue(void);
IMP BOOL WINAPI CreateTimerQueueTimer(HANDLE *, HANDLE, void (WINAPI *)(void *, BYTE), void *, DWORD, DWORD, ULONG);
IMP BOOL WINAPI DeleteTimerQueueTimer(HANDLE, HANDLE, HANDLE);
IMP BOOL WINAPI DeleteTimerQueueEx(HANDLE, HANDLE);
IMP HANDLE WINAPI GetCurrentThread(void);
IMP BOOL WINAPI SetThreadPriority(HANDLE, int);
IMP int WINAPI GetThreadPriority(HANDLE);
IMP BOOL WINAPI SetPriorityClass(HANDLE, DWORD);
IMP DWORD WINAPI GetPriorityClass(HANDLE);
IMP BOOL WINAPI DuplicateHandle(HANDLE, HANDLE, HANDLE, HANDLE *, DWORD, BOOL, DWORD);
IMP HANDLE WINAPI GetCurrentProcess(void);
IMP void *WINAPI VirtualAlloc(void *, SIZE_T, DWORD, DWORD);
IMP BOOL WINAPI VirtualFree(void *, SIZE_T, DWORD);
IMP BOOL WINAPI VirtualProtect(void *, SIZE_T, DWORD, DWORD *);
IMP HANDLE WINAPI GetProcessHeap(void);
IMP void *WINAPI HeapAlloc(HANDLE, DWORD, SIZE_T);
IMP void *WINAPI HeapReAlloc(HANDLE, DWORD, void *, SIZE_T);
IMP BOOL WINAPI HeapFree(HANDLE, DWORD, void *);
IMP SIZE_T WINAPI HeapSize(HANDLE, DWORD, const void *);
IMP void WINAPI GetSystemInfo(SYSTEM_INFO *);
IMP BOOL WINAPI QueryPerformanceCounter(LONGLONG *);
IMP BOOL WINAPI QueryPerformanceFrequency(LONGLONG *);
IMP ULONGLONG WINAPI GetTickCount64(void);
IMP DWORD WINAPI GetTickCount(void);
IMP void *WINAPI AddVectoredExceptionHandler(ULONG, VEH_FN);
IMP ULONG WINAPI RemoveVectoredExceptionHandler(void *);
IMP void WINAPI RaiseException(DWORD, DWORD, DWORD, const ULONG_PTR *);
IMP BOOL WINAPI CreateProcessW(LPCWSTR, LPWSTR, void *, void *, BOOL, DWORD, void *, LPCWSTR,
                               STARTUPINFOW *, PROCESS_INFORMATION *);
IMP BOOL WINAPI GetExitCodeProcess(HANDLE, DWORD *);
IMP BOOL WINAPI CreatePipe(HANDLE *, HANDLE *, SECURITY_ATTRIBUTES *, DWORD);
IMP HANDLE WINAPI CreateNamedPipeW(LPCWSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, void *);
IMP HANDLE WINAPI CreateFileMappingW(HANDLE, void *, DWORD, DWORD, DWORD, LPCWSTR);
IMP void *WINAPI MapViewOfFile(HANDLE, DWORD, DWORD, DWORD, SIZE_T);
IMP BOOL WINAPI UnmapViewOfFile(const void *);
IMP int WINAPI lstrlenW(LPCWSTR);
IMP LPWSTR WINAPI lstrcatW(LPWSTR, LPCWSTR);
IMP int WINAPI CompareStringOrdinal(LPCWSTR, int, LPCWSTR, int, BOOL);
IMP int WINAPI lstrcmpW(LPCWSTR, LPCWSTR);
IMP LPWSTR WINAPI lstrcpyW(LPWSTR, LPCWSTR);
IMP int WINAPI CompareStringW(DWORD, DWORD, LPCWSTR, int, LPCWSTR, int);
IMP int WINAPI LCMapStringW(DWORD, DWORD, LPCWSTR, int, LPWSTR, int);
IMP BOOL WINAPI GetStringTypeW(DWORD, LPCWSTR, int, WORD *);
IMP LPWSTR *WINAPI CommandLineToArgvW(LPCWSTR, int *);
IMP void *WINAPI LocalFree(void *);
IMP UINT WINAPI GetACP(void);
IMP void WINAPI RtlCaptureContext(void *);
IMP NTSTATUS WINAPI RtlGetVersion(void *);
IMP WORD WINAPI RtlCaptureStackBackTrace(DWORD, DWORD, void **, DWORD *);
IMP DWORD WINAPI GetCurrentProcessId(void);
/* advapi32, shell32 and psapi: the user, the registry, random numbers,
   known folders and the process list */
IMP BOOL WINAPI GetUserNameA(char *, DWORD *);
IMP long WINAPI RegOpenKeyExA(HANDLE, const char *, DWORD, DWORD, HANDLE *);
IMP long WINAPI RegCloseKey(HANDLE);
IMP BOOL WINAPI CryptAcquireContextA(ULONG_PTR *, const char *, const char *, DWORD, DWORD);
IMP BOOL WINAPI CryptGenRandom(ULONG_PTR, DWORD, BYTE *);
IMP BOOL WINAPI CryptReleaseContext(ULONG_PTR, DWORD);
IMP long WINAPI SHGetFolderPathA(HANDLE, int, HANDLE, DWORD, char *);
IMP BOOL WINAPI EnumProcesses(DWORD *, DWORD, DWORD *);

/* what a large program asks of Windows once it runs: digests, streams in
   memory, completion ports, named events, threads by id, SIDs as text */
IMP HANDLE WINAPI OpenThread(DWORD, BOOL, DWORD);
IMP DWORD WINAPI GetThreadId(HANDLE);
IMP HANDLE WINAPI CreateIoCompletionPort(HANDLE, HANDLE, ULONG_PTR, DWORD);
IMP BOOL WINAPI PostQueuedCompletionStatus(HANDLE, DWORD, ULONG_PTR, void *);
IMP BOOL WINAPI GetQueuedCompletionStatus(HANDLE, DWORD *, ULONG_PTR *, void **, DWORD);
IMP HANDLE WINAPI OpenEventW(DWORD, BOOL, LPCWSTR);
IMP BOOL WINAPI CryptCreateHash(ULONG_PTR, unsigned, ULONG_PTR, DWORD, ULONG_PTR *);
IMP BOOL WINAPI CryptHashData(ULONG_PTR, const BYTE *, DWORD, DWORD);
IMP BOOL WINAPI CryptGetHashParam(ULONG_PTR, DWORD, BYTE *, DWORD *, DWORD);
IMP BOOL WINAPI CryptDestroyHash(ULONG_PTR);
IMP BOOL WINAPI ConvertStringSidToSidW(LPCWSTR, void **);
IMP BOOL WINAPI ConvertSidToStringSidW(void *, LPWSTR *);
IMP NTSTATUS WINAPI BCryptOpenAlgorithmProvider(void **, LPCWSTR, LPCWSTR, ULONG);
IMP NTSTATUS WINAPI BCryptCreateHash(void *, void **, BYTE *, ULONG, const BYTE *, ULONG, ULONG);
IMP NTSTATUS WINAPI BCryptHashData(void *, const BYTE *, ULONG, ULONG);
IMP NTSTATUS WINAPI BCryptFinishHash(void *, BYTE *, ULONG, ULONG);
IMP NTSTATUS WINAPI BCryptDestroyHash(void *);
IMP NTSTATUS WINAPI BCryptCloseAlgorithmProvider(void *, ULONG);
IMP long WINAPI CreateStreamOnHGlobal(void *, BOOL, void **);
IMP long WINAPI StringFromCLSID(const void *, LPWSTR *);
IMP long WINAPI CoCreateInstance(const void *, void *, DWORD, const void *, void **);
IMP void WINAPI CoTaskMemFree(void *);

#endif
