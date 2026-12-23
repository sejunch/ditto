/*
 * ntdll.c: the native layer's functions that programs call directly,
 * beside kernel32: Nt* system calls on handles, memory and the
 * process, and the Rtl* run-time helpers (heaps, locks, strings, the
 * version check).  Most are the kernel32 function underneath under
 * their native name, with NTSTATUS for the error.
 *
 * Firefox's mozglue calls these to look at its own process (which DLL
 * an address is in, under what file name) and to load and map DLLs
 * itself.  Only the current process can be read or changed through a
 * handle: another process is another winrun, out of reach.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "w64.h"
#include "handle.h"

#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define STATUS_INVALID_INFO_CLASS ((NTSTATUS)0xC0000003)
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004)
#define STATUS_NO_MEMORY ((NTSTATUS)0xC0000017)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034)
#define STATUS_PORT_NOT_SET ((NTSTATUS)0xC0000353)
#define STATUS_PARTIAL_COPY ((NTSTATUS)0x8000000D)
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005)
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059)
#define STATUS_INVALID_ADDRESS ((NTSTATUS)0xC0000141)

#define CURRENT_PROCESS ((HANDLE)(intptr_t)-1)

struct unicode_string {
    WORD length, max_length;
    WCHAR *buffer;
};

struct ansi_string {
    WORD length, max_length;
    char *buffer;
};

WINAPI BOOL k32_CloseHandle(HANDLE h);
WINAPI BOOL k32_DuplicateHandle(HANDLE sp, HANDLE src, HANDLE dp, HANDLE *dst, DWORD access, BOOL inherit, DWORD opts);
WINAPI DWORD k32_GetProcessId(HANDLE h);
WINAPI void *k32_HeapAlloc(HANDLE heap, DWORD flags, SIZE_T n);
WINAPI BOOL k32_HeapFree(HANDLE heap, DWORD flags, void *p);
WINAPI void *k32_HeapReAlloc(HANDLE heap, DWORD flags, void *p, SIZE_T n);
WINAPI HANDLE k32_GetProcessHeap(void);
WINAPI SIZE_T k32_VirtualQuery(const void *addr, void *m, SIZE_T len);
WINAPI void *k32_MapViewOfFile(HANDLE hm, DWORD access, DWORD hi, DWORD lo, SIZE_T n);
WINAPI BOOL k32_UnmapViewOfFile(const void *p);
WINAPI HANDLE k32_CreateFileW(const WCHAR *name, DWORD access, DWORD share, void *sa, DWORD disp, DWORD flags,
                              HANDLE tmpl);
WINAPI BOOL k32_QueryPerformanceCounter(int64_t *c);

static int is_self(HANDLE process)
{
    return process == CURRENT_PROCESS || k32_GetProcessId(process) == (DWORD)getpid();
}

/* ---- handles ---- */

WINAPI NTSTATUS nt_NtClose(HANDLE h)
{
    return k32_CloseHandle(h) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

#define DUPLICATE_CLOSE_SOURCE 1

WINAPI NTSTATUS nt_NtDuplicateObject(HANDLE sp, HANDLE src, HANDLE dp, HANDLE *dst, DWORD access, ULONG attrs,
                                     ULONG opts)
{
    HANDLE out = NULL;
    if (!k32_DuplicateHandle(sp, src, dp, dst ? dst : &out, access, (attrs & 2) != 0, opts))
        return get_error() == ERROR_INVALID_HANDLE ? STATUS_INVALID_HANDLE : STATUS_ACCESS_DENIED;
    if (!dst && out && (opts & DUPLICATE_CLOSE_SOURCE) == 0) k32_CloseHandle(out);
    return STATUS_SUCCESS;
}

/* NtQueryObject: a handle's basic information, an empty name, and its
 * object type's name, which programs check before passing a handle on
 * (Chromium's IPC passes only sections, files, events and the like). */
static const char *type_name(HANDLE h)
{
    if (h == PSEUDO_PROCESS) return "Process";
    if (h == PSEUDO_THREAD) return "Thread";
    struct handle *e = h_get(h, H_FREE);
    if (!e) return NULL;
    switch (e->kind) {
    case H_FILE: case H_DIR_SEARCH: return "File";
    case H_THREAD: return "Thread";
    case H_PROCESS: return "Process";
    case H_MUTEX: return "Mutant";
    case H_EVENT: return "Event";
    case H_SEMAPHORE: return "Semaphore";
    case H_MAPPING: return "Section";
    case H_TIMER: return "Timer";
    case H_JOB: return "Job";
    case H_REGKEY: return "Key";
    case H_TOKEN: return "Token";
    case H_PORT: return "IoCompletion";
    default: return "Unknown";
    }
}

WINAPI NTSTATUS nt_NtQueryObject(HANDLE h, int cls, void *buf, ULONG len, ULONG *ret)
{
    if (ret) *ret = 0;
    const char *type = type_name(h);
    if (!type) return STATUS_INVALID_HANDLE;
    switch (cls) {
    case 0: {       /* ObjectBasicInformation */
        struct {
            ULONG attributes, access, handles, pointers, paged, nonpaged, reserved[3], name_size, type_size,
                sd_size;
            int64_t created;
        } b;
        if (ret) *ret = sizeof b;
        if (len < sizeof b) return STATUS_INFO_LENGTH_MISMATCH;
        memset(&b, 0, sizeof b);
        struct handle *e = h_get(h, H_FREE);
        b.attributes = e && (e->flags & HF_INHERIT) ? 2 : 0;       /* OBJ_INHERIT */
        b.access = 0x1f0003;                                        /* all of it */
        b.handles = b.pointers = 1;
        memcpy(buf, &b, sizeof b);
        return 0;
    }
    case 1: {       /* ObjectNameInformation: no name */
        struct unicode_string *u = buf;
        ULONG need = sizeof *u + 2;
        if (ret) *ret = need;
        if (len < need) return STATUS_INFO_LENGTH_MISMATCH;
        u->length = 0;
        u->max_length = 2;
        u->buffer = (WCHAR *)(u + 1);
        u->buffer[0] = 0;
        return 0;
    }
    case 2: {       /* ObjectTypeInformation: OBJECT_TYPE_INFORMATION, then the name */
        size_t n = strlen(type);
        ULONG head = 0x68, need = head + (ULONG)(n + 1) * 2;
        if (ret) *ret = need;
        if (len < need) return STATUS_INFO_LENGTH_MISMATCH;
        memset(buf, 0, head);
        struct unicode_string *u = buf;
        WCHAR *s = (WCHAR *)((uint8_t *)buf + head);
        for (size_t i = 0; i <= n; i++) s[i] = (WCHAR)type[i];
        u->length = (WORD)(n * 2);
        u->max_length = (WORD)((n + 1) * 2);
        u->buffer = s;
        return 0;
    }
    default:
        return STATUS_INVALID_INFO_CLASS;
    }
}

/* ---- files ---- */

struct object_attributes {
    ULONG length;
    HANDLE root;
    struct unicode_string *name;
    ULONG attributes;
    void *security, *qos;
};

struct io_status {
    union {
        NTSTATUS status;
        void *pointer;
    };
    ULONG_PTR information;
};

/* "\??\C:\x", "\DosDevices\C:\x" or "\Device\HarddiskVolume1\x" to "C:\x" */
static WCHAR *nt_to_dos(const struct unicode_string *u)
{
    size_t n = u->length / 2;
    WCHAR *w = malloc((n + 4) * sizeof *w);
    if (!w) return NULL;
    memcpy(w, u->buffer, n * 2);
    w[n] = 0;
    static const char *const pre[] = {"\\??\\", "\\DosDevices\\", "\\Device\\HarddiskVolume1", "\\\\?\\"};
    for (size_t i = 0; i < sizeof pre / sizeof *pre; i++) {
        size_t k = strlen(pre[i]), j = 0;
        while (j < k && j < n && w[j] == (WCHAR)pre[i][j]) j++;
        if (j < k) continue;
        if (i == 2) {               /* the volume is C: */
            memmove(w + 2, w + k, (n - k + 1) * 2);
            w[0] = 'C';
            w[1] = ':';
        } else {
            memmove(w, w + k, (n - k + 1) * 2);
        }
        break;
    }
    return w;
}

#define FILE_DIRECTORY_FILE 1
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000

/* NtOpenFile: an existing file or folder, by its native name */
WINAPI NTSTATUS nt_NtOpenFile(HANDLE *out, DWORD access, struct object_attributes *oa, struct io_status *iosb,
                              ULONG share, ULONG options)
{
    if (!out || !oa || !oa->name || oa->root) return STATUS_INVALID_PARAMETER;
    WCHAR *path = nt_to_dos(oa->name);
    if (!path) return STATUS_NO_MEMORY;
    HANDLE h = k32_CreateFileW(path, access, share, NULL, 3 /* OPEN_EXISTING */,
                               (options & FILE_DIRECTORY_FILE) ? FILE_FLAG_BACKUP_SEMANTICS : 0, NULL);
    free(path);
    if (h == (HANDLE)(intptr_t)-1) {
        DWORD e = get_error();
        NTSTATUS s = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? STATUS_OBJECT_NAME_NOT_FOUND
                                                                          : STATUS_ACCESS_DENIED;
        if (iosb) iosb->status = s;
        return s;
    }
    *out = h;
    if (iosb) {
        iosb->status = STATUS_SUCCESS;
        iosb->information = 1;      /* FILE_OPENED */
    }
    return STATUS_SUCCESS;
}

/* ---- memory ---- */

/* The native name of the file a module was loaded from, as
 * MemoryMappedFilenameInformation gives it: a UNICODE_STRING followed by
 * its characters. */
static NTSTATUS module_file_name(struct pe_image *im, void *buf, ULONG len, SIZE_T *ret)
{
    char *win = unix_to_win(im->path);         /* C:\... */
    if (!win) return STATUS_NO_MEMORY;
    size_t wn;
    WCHAR *w = u2w(win, -1, &wn);
    free(win);
    if (!w) return STATUS_NO_MEMORY;
    static const char dev[] = "\\Device\\HarddiskVolume1";
    size_t dn = sizeof dev - 1, skip = wn >= 2 && w[1] == ':' ? 2 : 0;
    size_t chars = dn + wn - skip;
    SIZE_T need = sizeof(struct unicode_string) + (chars + 1) * 2;
    if (ret) *ret = need;
    if (len < need) {
        free(w);
        return STATUS_BUFFER_OVERFLOW;
    }
    struct unicode_string *u = buf;
    WCHAR *s = (WCHAR *)(u + 1);
    for (size_t i = 0; i < dn; i++) s[i] = (WCHAR)dev[i];
    memcpy(s + dn, w + skip, (wn - skip) * 2);
    s[chars] = 0;
    u->buffer = s;
    u->length = (WORD)(chars * 2);
    u->max_length = (WORD)(chars * 2 + 2);
    free(w);
    return STATUS_SUCCESS;
}

enum { MEMORY_BASIC_INFORMATION = 0, MEMORY_MAPPED_FILENAME_INFORMATION = 2 };

WINAPI NTSTATUS nt_NtQueryVirtualMemory(HANDLE process, const void *addr, int cls, void *buf, SIZE_T len,
                                        SIZE_T *ret)
{
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    switch (cls) {
    case MEMORY_BASIC_INFORMATION: {
        SIZE_T n = k32_VirtualQuery(addr, buf, len);
        if (!n) return STATUS_INFO_LENGTH_MISMATCH;
        if (ret) *ret = n;
        return STATUS_SUCCESS;
    }
    case MEMORY_MAPPED_FILENAME_INFORMATION: {
        struct pe_image *im = w64_module_at(addr);
        if (!im) return STATUS_INVALID_ADDRESS;
        return module_file_name(im, buf, (ULONG)len, ret);
    }
    }
    return STATUS_INVALID_INFO_CLASS;
}

WINAPI NTSTATUS nt_NtReadVirtualMemory(HANDLE process, const void *addr, void *buf, SIZE_T n, SIZE_T *done)
{
    if (done) *done = 0;
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    /* each page must be there to be read */
    struct {
        void *base, *alloc_base;
        DWORD alloc_protect;
        WORD partition, pad;
        SIZE_T size;
        DWORD state, protect, type, pad2;
    } m;
    for (uintptr_t p = (uintptr_t)addr & ~0xfffull; p < (uintptr_t)addr + n; p += 0x1000) {
        if (!k32_VirtualQuery((void *)p, &m, sizeof m) || (!m.state && !w64_module_at((void *)p)) ||
            (m.state && (m.protect & 0x101)))
            return STATUS_PARTIAL_COPY;
    }
    memcpy(buf, addr, n);
    if (done) *done = n;
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS nt_NtMapViewOfSection(HANDLE section, HANDLE process, void **base, ULONG_PTR zero_bits,
                                      SIZE_T commit, const int64_t *offset, SIZE_T *view_size, int inherit,
                                      ULONG type, ULONG protect)
{
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    if (!base || *base) return STATUS_INVALID_PARAMETER;
    uint64_t off = offset ? (uint64_t)*offset : 0;
    DWORD access = (protect & 0xcc) ? 6 /* FILE_MAP_READ | FILE_MAP_WRITE */ : 4 /* FILE_MAP_READ */;
    if (protect & 0x08 /* PAGE_WRITECOPY */) access = 1;      /* FILE_MAP_COPY */
    void *p = k32_MapViewOfFile(section, access, (DWORD)(off >> 32), (DWORD)off, view_size ? *view_size : 0);
    if (!p) return get_error() == ERROR_INVALID_HANDLE ? STATUS_INVALID_HANDLE : STATUS_NO_MEMORY;
    *base = p;
    if (view_size && !*view_size) {
        uint8_t m[48];
        if (k32_VirtualQuery(p, m, sizeof m)) memcpy(view_size, m + 24, 8);
    }
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS nt_NtUnmapViewOfSection(HANDLE process, void *base)
{
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    return k32_UnmapViewOfFile(base) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* ---- the process ---- */

struct process_basic_information {
    NTSTATUS exit_status;
    void *peb;
    ULONG_PTR affinity;
    LONG base_priority;
    ULONG_PTR pid;
    ULONG_PTR parent_pid;
};

enum {
    PROCESS_BASIC_INFORMATION = 0, PROCESS_DEBUG_PORT = 7, PROCESS_WOW64_INFORMATION = 26,
    PROCESS_IMAGE_FILE_NAME = 27, PROCESS_DEBUG_OBJECT_HANDLE = 30, PROCESS_DEBUG_FLAGS = 31,
    PROCESS_IMAGE_FILE_NAME_WIN32 = 43,
};

WINAPI NTSTATUS nt_NtQueryInformationProcess(HANDLE process, int cls, void *buf, ULONG len, ULONG *ret)
{
    int self = is_self(process);
    switch (cls) {
    case PROCESS_BASIC_INFORMATION: {
        struct process_basic_information pbi = {0};
        if (self) {
            pbi.peb = &w64_peb;
            pbi.pid = (ULONG_PTR)getpid();
            pbi.parent_pid = (ULONG_PTR)getppid();
        } else {
            DWORD pid = k32_GetProcessId(process);
            if (!pid) return STATUS_INVALID_HANDLE;
            pbi.pid = pid;
        }
        pbi.exit_status = STATUS_PENDING;
        pbi.affinity = 1;
        pbi.base_priority = 8;
        if (ret) *ret = sizeof pbi;
        if (len < sizeof pbi) return STATUS_INFO_LENGTH_MISMATCH;
        memcpy(buf, &pbi, sizeof pbi);
        return STATUS_SUCCESS;
    }
    case PROCESS_DEBUG_PORT:
    case PROCESS_WOW64_INFORMATION:
        if (ret) *ret = sizeof(ULONG_PTR);
        if (len < sizeof(ULONG_PTR)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG_PTR *)buf = 0;
        return STATUS_SUCCESS;
    case PROCESS_DEBUG_FLAGS:
        if (ret) *ret = 4;
        if (len < 4) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)buf = 1;          /* no debugger */
        return STATUS_SUCCESS;
    case PROCESS_DEBUG_OBJECT_HANDLE:
        return STATUS_PORT_NOT_SET;
    case PROCESS_IMAGE_FILE_NAME:
    case PROCESS_IMAGE_FILE_NAME_WIN32: {
        if (!self) return STATUS_ACCESS_DENIED;
        SIZE_T need = 0;
        NTSTATUS s;
        if (cls == PROCESS_IMAGE_FILE_NAME) {
            s = module_file_name(&w64_image, buf, len, &need);
        } else {
            char *win = unix_to_win(w64_image.path);
            size_t wn = 0;
            WCHAR *w = win ? u2w(win, -1, &wn) : NULL;
            free(win);
            if (!w) return STATUS_NO_MEMORY;
            need = sizeof(struct unicode_string) + (wn + 1) * 2;
            s = STATUS_INFO_LENGTH_MISMATCH;
            if (len >= need) {
                struct unicode_string *u = buf;
                u->buffer = (WCHAR *)(u + 1);
                memcpy(u->buffer, w, (wn + 1) * 2);
                u->length = (WORD)(wn * 2);
                u->max_length = (WORD)(wn * 2 + 2);
                s = STATUS_SUCCESS;
            }
            free(w);
        }
        if (ret) *ret = (ULONG)need;
        return s == STATUS_BUFFER_OVERFLOW ? STATUS_INFO_LENGTH_MISMATCH : s;
    }
    }
    if (ret) *ret = 0;
    return STATUS_INVALID_INFO_CLASS;
}

/* ---- the Rtl helpers ---- */

WINAPI void *nt_RtlAllocateHeap(HANDLE heap, ULONG flags, SIZE_T n)
{
    return k32_HeapAlloc(heap, flags, n);
}

WINAPI BYTE nt_RtlFreeHeap(HANDLE heap, ULONG flags, void *p)
{
    return k32_HeapFree(heap, flags, p) ? 1 : 0;
}

WINAPI void *nt_RtlReAllocateHeap(HANDLE heap, ULONG flags, void *p, SIZE_T n)
{
    return k32_HeapReAlloc(heap, flags, p, n);
}

WINAPI void nt_RtlSetLastWin32Error(DWORD e)
{
    set_error(e);
}

WINAPI BYTE nt_RtlQueryPerformanceCounter(int64_t *c)
{
    return k32_QueryPerformanceCounter(c) ? 1 : 0;
}

/* the number of bytes from the start that are the same */
WINAPI SIZE_T nt_RtlCompareMemory(const void *a, const void *b, SIZE_T n)
{
    const uint8_t *x = a, *y = b;
    SIZE_T i = 0;
    while (i < n && x[i] == y[i]) i++;
    return i;
}

/* locks and run-once: kernel32's under their native names */
WINAPI void k32_AcquireSRWLockExclusive(void *l);
WINAPI void k32_AcquireSRWLockShared(void *l);
WINAPI void k32_ReleaseSRWLockExclusive(void *l);
WINAPI void k32_ReleaseSRWLockShared(void *l);
WINAPI BOOL k32_SleepConditionVariableSRW(void *cv, void *l, DWORD ms, ULONG flags);
WINAPI void k32_WakeAllConditionVariable(void *cv);
WINAPI void k32_WakeConditionVariable(void *cv);
WINAPI void k32_InitializeSRWLock(void *l);
WINAPI void k32_InitializeConditionVariable(void *cv);
typedef BOOL(WINAPI *init_once_fn)(void *once, void *param, void **ctx);
WINAPI BOOL k32_InitOnceExecuteOnce(uint64_t *once, init_once_fn fn, void *param, void **ctx);

WINAPI void nt_RtlInitializeSRWLock(void *l) { k32_InitializeSRWLock(l); }
WINAPI void nt_RtlAcquireSRWLockExclusive(void *l) { k32_AcquireSRWLockExclusive(l); }
WINAPI void nt_RtlAcquireSRWLockShared(void *l) { k32_AcquireSRWLockShared(l); }
WINAPI void nt_RtlReleaseSRWLockExclusive(void *l) { k32_ReleaseSRWLockExclusive(l); }
WINAPI void nt_RtlReleaseSRWLockShared(void *l) { k32_ReleaseSRWLockShared(l); }
WINAPI void nt_RtlInitializeConditionVariable(void *cv) { k32_InitializeConditionVariable(cv); }
WINAPI void nt_RtlWakeAllConditionVariable(void *cv) { k32_WakeAllConditionVariable(cv); }
WINAPI void nt_RtlWakeConditionVariable(void *cv) { k32_WakeConditionVariable(cv); }

/* the time to wait is NULL (for ever) or a relative time in negative
 * units of 100 ns */
WINAPI NTSTATUS nt_RtlSleepConditionVariableSRW(void *cv, void *l, const int64_t *timeout, ULONG flags)
{
    DWORD ms = 0xffffffff;
    if (timeout) ms = *timeout < 0 ? (DWORD)((-*timeout + 9999) / 10000) : 0;
    if (k32_SleepConditionVariableSRW(cv, l, ms, flags)) return STATUS_SUCCESS;
    return STATUS_TIMEOUT;
}

WINAPI void nt_RtlRunOnceInitialize(uint64_t *once)
{
    *once = 0;
}

WINAPI NTSTATUS nt_RtlRunOnceExecuteOnce(uint64_t *once, init_once_fn fn, void *param, void **ctx)
{
    return k32_InitOnceExecuteOnce(once, fn, param, ctx) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

/* ---- counted strings ---- */

WINAPI void nt_RtlInitAnsiString(struct ansi_string *a, const char *s)
{
    a->buffer = (char *)s;
    a->length = s ? (WORD)strlen(s) : 0;
    a->max_length = s ? a->length + 1 : 0;
}

WINAPI void nt_RtlFreeUnicodeString(struct unicode_string *u)
{
    if (!u) return;
    if (u->buffer) k32_HeapFree(k32_GetProcessHeap(), 0, u->buffer);
    u->buffer = NULL;
    u->length = u->max_length = 0;
}

WINAPI NTSTATUS nt_RtlAnsiStringToUnicodeString(struct unicode_string *dst, const struct ansi_string *src, BYTE alloc)
{
    size_t n;
    WCHAR *w = u2w(src->buffer ? src->buffer : "", src->length, &n);
    if (!w) return STATUS_NO_MEMORY;
    if (n * 2 + 2 > 0xffff) {
        free(w);
        return STATUS_INVALID_PARAMETER;
    }
    if (alloc) {
        dst->buffer = k32_HeapAlloc(k32_GetProcessHeap(), 0, n * 2 + 2);
        if (!dst->buffer) {
            free(w);
            return STATUS_NO_MEMORY;
        }
        dst->max_length = (WORD)(n * 2 + 2);
    } else if (dst->max_length < n * 2) {
        free(w);
        return STATUS_BUFFER_OVERFLOW;
    }
    memcpy(dst->buffer, w, n * 2);
    if (dst->max_length >= n * 2 + 2) dst->buffer[n] = 0;
    dst->length = (WORD)(n * 2);
    free(w);
    return STATUS_SUCCESS;
}

#define RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE 1
#define RTL_DUPLICATE_UNICODE_STRING_ALLOCATE_NULL_STRING 2

WINAPI NTSTATUS nt_RtlDuplicateUnicodeString(ULONG flags, const struct unicode_string *src, struct unicode_string *dst)
{
    if (!src || !dst || flags > 3) return STATUS_INVALID_PARAMETER;
    WORD n = src->length;
    int nul = flags & RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE;
    if (!n && !(flags & RTL_DUPLICATE_UNICODE_STRING_ALLOCATE_NULL_STRING)) {
        dst->buffer = NULL;
        dst->length = dst->max_length = 0;
        return STATUS_SUCCESS;
    }
    dst->buffer = k32_HeapAlloc(k32_GetProcessHeap(), 0, n + (nul ? 2 : 0) + 2);
    if (!dst->buffer) return STATUS_NO_MEMORY;
    if (n) memcpy(dst->buffer, src->buffer, n);
    if (nul || !n) dst->buffer[n / 2] = 0;
    dst->length = n;
    dst->max_length = n + (nul ? 2 : 0);
    return STATUS_SUCCESS;
}

WINAPI LONG nt_RtlCompareUnicodeString(const struct unicode_string *a, const struct unicode_string *b, BYTE ci)
{
    size_t na = a->length / 2, nb = b->length / 2;
    for (size_t i = 0; i < na && i < nb; i++) {
        WCHAR x = a->buffer[i], y = b->buffer[i];
        if (ci) {
            x = wupper(x);
            y = wupper(y);
        }
        if (x != y) return (LONG)x - (LONG)y;
    }
    return (LONG)na - (LONG)nb;
}

WINAPI BYTE nt_RtlEqualUnicodeString(const struct unicode_string *a, const struct unicode_string *b, BYTE ci)
{
    return a->length == b->length && !nt_RtlCompareUnicodeString(a, b, ci);
}

/* ---- the version check ---- */

#define VER_MINORVERSION 0x01
#define VER_MAJORVERSION 0x02
#define VER_BUILDNUMBER 0x04
#define VER_PLATFORMID 0x08
#define VER_SERVICEPACKMINOR 0x10
#define VER_SERVICEPACKMAJOR 0x20
#define VER_PRODUCT_TYPE 0x80

/* three bits of condition for each of the eight kinds of field */
WINAPI ULONGLONG k32_VerSetConditionMask(ULONGLONG mask, DWORD type, BYTE cond)
{
    if (!type || !cond) return mask;
    cond &= 7;
    for (int i = 0; i < 8; i++)
        if (type & (1u << i)) mask = (mask & ~(7ull << (3 * i))) | ((ULONGLONG)cond << (3 * i));
    return mask;
}

WINAPI ULONGLONG nt_VerSetConditionMask(ULONGLONG mask, DWORD type, BYTE cond)
{
    return k32_VerSetConditionMask(mask, type, cond);
}

struct os_version_ex {
    DWORD size, major, minor, build, platform;
    WCHAR csd[128];
    WORD sp_major, sp_minor, suite;
    BYTE product_type, reserved;
};

/* this system: Windows 10 22H2 (10.0.19045), a workstation, no service pack */
static int ver_cmp(uint64_t have, uint64_t want, int cond)
{
    switch (cond) {
    case 1: return have == want;            /* VER_EQUAL */
    case 2: return have > want;             /* VER_GREATER */
    case 3: return have >= want;            /* VER_GREATER_EQUAL */
    case 4: return have < want;             /* VER_LESS */
    case 5: return have <= want;            /* VER_LESS_EQUAL */
    }
    return 1;
}

WINAPI NTSTATUS nt_RtlVerifyVersionInfo(const struct os_version_ex *v, DWORD type, ULONGLONG mask)
{
    if (!type) return STATUS_INVALID_PARAMETER;
    int cond_of[8];
    for (int i = 0; i < 8; i++) cond_of[i] = (int)((mask >> (3 * i)) & 7);
    /* major, minor and the service pack compare as one number, by the
     * condition of the most significant of them that is asked about */
    if (type & (VER_MAJORVERSION | VER_MINORVERSION | VER_SERVICEPACKMAJOR | VER_SERVICEPACKMINOR)) {
        int cond = type & VER_MAJORVERSION ? cond_of[1] : type & VER_MINORVERSION ? cond_of[0]
                 : type & VER_SERVICEPACKMAJOR ? cond_of[5] : cond_of[4];
        uint64_t have = 0, want = 0;
        if (type & VER_MAJORVERSION) { have = 10; want = v->major; }
        if (type & VER_MINORVERSION) { have = have << 16; want = (want << 16) | v->minor; }
        if (type & VER_SERVICEPACKMAJOR) { have <<= 16; want = (want << 16) | v->sp_major; }
        if (type & VER_SERVICEPACKMINOR) { have <<= 16; want = (want << 16) | v->sp_minor; }
        if (!ver_cmp(have, want, cond)) return STATUS_REVISION_MISMATCH;
    }
    if ((type & VER_BUILDNUMBER) && !ver_cmp(19045, v->build, cond_of[2])) return STATUS_REVISION_MISMATCH;
    if ((type & VER_PLATFORMID) && !ver_cmp(2, v->platform, cond_of[3])) return STATUS_REVISION_MISMATCH;
    if ((type & VER_PRODUCT_TYPE) && !ver_cmp(1, v->product_type, cond_of[7])) return STATUS_REVISION_MISMATCH;
    return STATUS_SUCCESS;
}

#define ERROR_OLD_WIN_VERSION 1150

WINAPI BOOL k32_VerifyVersionInfoW(const struct os_version_ex *v, DWORD type, ULONGLONG mask)
{
    NTSTATUS s = nt_RtlVerifyVersionInfo(v, type, mask);
    if (!s) return TRUE;
    set_error(s == STATUS_REVISION_MISMATCH ? ERROR_OLD_WIN_VERSION : ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* the A form differs only in the service pack text, which is not compared */
WINAPI BOOL k32_VerifyVersionInfoA(const void *v, DWORD type, ULONGLONG mask)
{
    const uint8_t *a = v;
    struct os_version_ex w;
    memset(&w, 0, sizeof w);
    memcpy(&w, a, 20);
    memcpy(&w.sp_major, a + 20 + 128, 8);
    return k32_VerifyVersionInfoW(&w, type, mask);
}

/* ---- the processor ---- */

WINAPI DWORD k32_GetCurrentProcessorNumber(void)
{
    int c = sched_getcpu();
    return c < 0 ? 0 : (DWORD)c;
}

WINAPI DWORD nt_NtGetCurrentProcessorNumber(void)
{
    return k32_GetCurrentProcessorNumber();
}

/* Every other thread of the process sees this one's writes: changing a
 * page's protection makes the kernel interrupt each CPU the process runs
 * on (to flush its TLB), which serializes it, as Windows' own does. */
WINAPI void k32_FlushProcessWriteBuffers(void)
{
    static uint8_t *page;
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    if (!page) {
        page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page == MAP_FAILED) page = NULL;
    }
    if (page) {
        mprotect(page, 4096, PROT_READ | PROT_WRITE);
        __atomic_add_fetch(page, 1, __ATOMIC_SEQ_CST);
        mprotect(page, 4096, PROT_READ);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&m);
}

/* ---- more of the native calls, as the sandbox and the DLL blocklist
 * of a browser look them up ---- */

#define STATUS_NO_TOKEN ((NTSTATUS)0xC000007C)
#define STATUS_SECTION_NOT_IMAGE ((NTSTATUS)0xC0000049)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xC0000018)

WINAPI void *k32_VirtualAlloc(void *addr, SIZE_T size, DWORD type, DWORD protect);
WINAPI BOOL k32_VirtualFree(void *addr, SIZE_T size, DWORD type);
WINAPI BOOL k32_VirtualProtect(void *addr, SIZE_T size, DWORD protect, DWORD *old);
WINAPI HANDLE k32_OpenProcess(DWORD access, BOOL inherit, DWORD pid);
WINAPI BOOL advapi32_OpenProcessToken(HANDLE p, DWORD access, HANDLE *out);
WINAPI DWORD k32_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable);
WINAPI BOOL k32_SetEvent(HANDLE h);
WINAPI BOOL k32_ReleaseMutex(HANDLE h);
WINAPI BOOL k32_ReleaseSemaphore(HANDLE h, LONG n, LONG *prev);
WINAPI HANDLE k32_HeapCreate(DWORD opts, SIZE_T initial, SIZE_T max);
WINAPI BOOL k32_HeapDestroy(HANDLE h);
int w64_mapping_size(HANDLE h, uint64_t *size);         /* mem.c */

WINAPI NTSTATUS nt_NtAllocateVirtualMemory(HANDLE process, void **base, ULONG_PTR zero_bits, SIZE_T *size,
                                           ULONG type, ULONG protect)
{
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    if (!base || !size) return STATUS_INVALID_PARAMETER;
    void *p = k32_VirtualAlloc(*base, *size, type, protect);
    if (!p) return *base ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
    if (!*base) *base = p;
    *size = (*size + 0xfff) & ~(SIZE_T)0xfff;
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS nt_NtFreeVirtualMemory(HANDLE process, void **base, SIZE_T *size, ULONG type)
{
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    if (!base || !size) return STATUS_INVALID_PARAMETER;
    return k32_VirtualFree(*base, *size, type) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

WINAPI NTSTATUS nt_NtProtectVirtualMemory(HANDLE process, void **base, SIZE_T *size, ULONG protect, ULONG *old)
{
    if (!is_self(process)) return STATUS_ACCESS_DENIED;
    if (!base || !size) return STATUS_INVALID_PARAMETER;
    uintptr_t start = (uintptr_t)*base & ~(uintptr_t)0xfff;
    uintptr_t end = ((uintptr_t)*base + *size + 0xfff) & ~(uintptr_t)0xfff;
    DWORD o = 0;
    if (!k32_VirtualProtect((void *)start, end - start, protect, &o)) return STATUS_INVALID_PARAMETER;
    if (old) *old = o;
    *base = (void *)start;
    *size = end - start;
    return STATUS_SUCCESS;
}

struct client_id {
    ULONG_PTR pid, tid;
};

WINAPI NTSTATUS nt_NtOpenProcess(HANDLE *out, DWORD access, struct object_attributes *oa, struct client_id *id)
{
    if (!out || !id) return STATUS_INVALID_PARAMETER;
    HANDLE h = k32_OpenProcess(access, FALSE, (DWORD)id->pid);
    if (!h) return STATUS_INVALID_PARAMETER;       /* STATUS_INVALID_CID would be more exact */
    *out = h;
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS nt_NtOpenProcessToken(HANDLE process, DWORD access, HANDLE *out)
{
    return advapi32_OpenProcessToken(process, access, out) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

WINAPI NTSTATUS nt_NtOpenProcessTokenEx(HANDLE process, DWORD access, ULONG attrs, HANDLE *out)
{
    return nt_NtOpenProcessToken(process, access, out);
}

WINAPI NTSTATUS nt_NtOpenThreadToken(HANDLE thread, DWORD access, BYTE self, HANDLE *out)
{
    if (out) *out = NULL;
    return STATUS_NO_TOKEN;
}

WINAPI NTSTATUS nt_NtOpenThreadTokenEx(HANDLE thread, DWORD access, BYTE self, ULONG attrs, HANDLE *out)
{
    if (out) *out = NULL;
    return STATUS_NO_TOKEN;
}

WINAPI NTSTATUS nt_NtImpersonateAnonymousToken(HANDLE thread)
{
    return STATUS_SUCCESS;          /* no impersonation is kept: there is the one user */
}

/* ThreadHideFromDebugger, ThreadImpersonationToken and the rest: taken */
WINAPI NTSTATUS nt_NtSetInformationThread(HANDLE thread, int cls, const void *buf, ULONG len)
{
    return STATUS_SUCCESS;
}

/* a native time-out: NULL for ever, negative relative in 100 ns units,
 * positive an absolute FILETIME */
static DWORD timeout_ms(const int64_t *t)
{
    if (!t) return 0xffffffffu;
    if (*t >= 0) {
        uint64_t now;
        WINAPI void k32_GetSystemTimeAsFileTime(uint64_t *ft);
        k32_GetSystemTimeAsFileTime(&now);
        return (uint64_t)*t > now ? (DWORD)(((uint64_t)*t - now) / 10000) : 0;
    }
    return (DWORD)((-*t + 9999) / 10000);
}

/* WAIT_* and STATUS_* have the same numbers */
WINAPI NTSTATUS nt_NtWaitForSingleObject(HANDLE h, BYTE alertable, const int64_t *timeout)
{
    DWORD r = k32_WaitForSingleObjectEx(h, timeout_ms(timeout), alertable);
    return r == 0xffffffffu ? STATUS_INVALID_HANDLE : (NTSTATUS)r;
}

WINAPI NTSTATUS nt_NtSignalAndWaitForSingleObject(HANDLE sig, HANDLE wait, BYTE alertable, const int64_t *timeout)
{
    if (!k32_SetEvent(sig) && !k32_ReleaseMutex(sig) && !k32_ReleaseSemaphore(sig, 1, NULL))
        return STATUS_INVALID_HANDLE;
    return nt_NtWaitForSingleObject(wait, alertable, timeout);
}

/* SectionBasicInformation: base, attributes, size */
WINAPI NTSTATUS nt_NtQuerySection(HANDLE h, int cls, void *buf, SIZE_T len, SIZE_T *ret)
{
    uint64_t size;
    if (!w64_mapping_size(h, &size)) return STATUS_INVALID_HANDLE;
    if (cls == 1) return STATUS_SECTION_NOT_IMAGE;  /* SectionImageInformation */
    if (cls != 0) return STATUS_INVALID_INFO_CLASS;
    if (ret) *ret = 24;
    if (len < 24) return STATUS_INFO_LENGTH_MISMATCH;
    uint8_t *p = buf;
    memset(p, 0, 24);
    ULONG attrs = 0x8000000;                        /* SEC_COMMIT */
    memcpy(p + 8, &attrs, 4);
    memcpy(p + 16, &size, 8);
    return STATUS_SUCCESS;
}

/* sections by name aren't kept */
WINAPI NTSTATUS nt_NtOpenSection(HANDLE *out, DWORD access, struct object_attributes *oa)
{
    if (out) *out = NULL;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

WINAPI HANDLE nt_RtlCreateHeap(ULONG flags, void *base, SIZE_T reserve, SIZE_T commit, void *lock, void *params)
{
    if (base) return NULL;                          /* a heap at the caller's memory: not made */
    return k32_HeapCreate(flags & 0x5, commit, reserve);
}

WINAPI HANDLE nt_RtlDestroyHeap(HANDLE heap)
{
    return k32_HeapDestroy(heap) ? NULL : heap;
}
