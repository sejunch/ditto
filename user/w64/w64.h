/*
 * w64.h: Ditto's Windows layer.  winrun loads a 64-bit Windows program
 * (a PE32+ .exe) into its own process and answers the program's calls
 * into kernel32.dll, ntdll.dll and the other system DLLs with functions
 * of its own, written here against Ditto's Linux system calls.
 *
 * No Windows code is used: every DLL function a program imports is
 * looked up in a table of functions in this directory (exports.c) when
 * the program is loaded.  A program that imports something missing
 * still loads; calling the missing function fails as a Windows function
 * does (0, ERROR_CALL_NOT_IMPLEMENTED) and names it once.  A crash nobody
 * handles leaves a report in ~/ditto-crash (crash.c).
 *
 * The functions use Windows' calling convention (ms_abi).  Windows code
 * reaches its thread's TEB through GS; Ditto's C library uses FS, so the
 * two live side by side.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_H
#define W64_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define WINAPI __attribute__((ms_abi))

typedef uint16_t WCHAR;
typedef int32_t BOOL;
typedef uint32_t DWORD;
typedef uint32_t UINT;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef uint16_t WORD;
typedef uint8_t BYTE;
typedef void *HANDLE;
typedef void *HMODULE;
typedef int32_t NTSTATUS;
typedef uint64_t ULONG_PTR;
typedef uint64_t SIZE_T;
typedef int64_t LONG_PTR;

#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define PSEUDO_PROCESS ((HANDLE)(intptr_t)-1)
#define PSEUDO_THREAD ((HANDLE)(intptr_t)-2)

/* ---- errors (winerror.h) ---- */
#define ERROR_SUCCESS 0
#define ERROR_INVALID_FUNCTION 1
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_TOO_MANY_OPEN_FILES 4
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_DATA 13
#define ERROR_OUTOFMEMORY 14
#define ERROR_NO_MORE_FILES 18
#define ERROR_WRITE_PROTECT 19
#define ERROR_NOT_READY 21
#define ERROR_BAD_LENGTH 24
#define ERROR_SHARING_VIOLATION 32
#define ERROR_HANDLE_EOF 38
#define ERROR_NOT_SUPPORTED 50
#define ERROR_FILE_EXISTS 80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_BROKEN_PIPE 109
#define ERROR_DISK_FULL 112
#define ERROR_CALL_NOT_IMPLEMENTED 120
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_INVALID_NAME 123
#define ERROR_PIPE_BUSY 231
#define ERROR_PIPE_CONNECTED 535
#define ERROR_MOD_NOT_FOUND 126
#define ERROR_PROC_NOT_FOUND 127
#define ERROR_DIR_NOT_EMPTY 145
#define ERROR_BAD_PATHNAME 161
#define ERROR_ALREADY_EXISTS 183
#define ERROR_ENVVAR_NOT_FOUND 203
#define ERROR_FILENAME_EXCED_RANGE 206
#define ERROR_NO_DATA 232
#define ERROR_MORE_DATA 234
#define ERROR_DIRECTORY 267
#define ERROR_NOT_OWNER 288
#define ERROR_TIMEOUT 1460
#define ERROR_INVALID_ADDRESS 487
#define ERROR_MAPPED_ALIGNMENT 1132
#define ERROR_NO_MORE_ITEMS 259
#define ERROR_OPERATION_ABORTED 995
#define ERROR_IO_PENDING 997
#define ERROR_NOACCESS 998
#define ERROR_RESOURCE_DATA_NOT_FOUND 1812
#define ERROR_RESOURCE_TYPE_NOT_FOUND 1813
#define ERROR_RESOURCE_NAME_NOT_FOUND 1814
#define ERROR_RESOURCE_LANG_NOT_FOUND 1815
#define ERROR_MUI_FILE_NOT_FOUND 15100
#define ERROR_RESOURCE_ENUM_USER_STOP 15106
#define ERROR_CANT_RESOLVE_FILENAME 1921
#define ERROR_NOT_A_REPARSE_POINT 4390
#define ERROR_NO_UNICODE_TRANSLATION 1113

/* ---- NTSTATUS ---- */
#define STATUS_SUCCESS 0
#define STATUS_PENDING 0x103
#define STATUS_TIMEOUT 0x102
#define STATUS_END_OF_FILE ((NTSTATUS)0xC0000011)
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022)
#define STATUS_PIPE_BROKEN ((NTSTATUS)0xC000014B)
#define STATUS_PIPE_CLOSING ((NTSTATUS)0xC00000B1)
#define STATUS_DISK_FULL ((NTSTATUS)0xC000007F)
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002)
#define STATUS_ACCESS_VIOLATION 0xC0000005u
#define STATUS_ILLEGAL_INSTRUCTION 0xC000001Du
#define STATUS_INTEGER_DIVIDE_BY_ZERO 0xC0000094u
#define STATUS_STACK_OVERFLOW 0xC00000FDu
#define STATUS_BREAKPOINT 0x80000003u
#define STATUS_STACK_BUFFER_OVERRUN 0xC0000409u
#define STATUS_DLL_NOT_FOUND 0xC0000135u
#define STATUS_ENTRYPOINT_NOT_FOUND 0xC0000139u

/* ---- the thread and process environment blocks (only what is used) ---- */
#define TEB_SIZE 0x2000
#define TLS_MINIMUM_AVAILABLE 64
#define TLS_EXPANSION_SLOTS 1024

struct teb {
    /* NT_TIB */
    void *exception_list;           /* 0x000 */
    void *stack_base;               /* 0x008 */
    void *stack_limit;              /* 0x010 */
    void *sub_system_tib;           /* 0x018 */
    void *fiber_data;               /* 0x020 */
    void *arbitrary_user_pointer;   /* 0x028 */
    struct teb *self;               /* 0x030 */
    void *environment_pointer;      /* 0x038 */
    uint64_t client_pid;            /* 0x040 */
    uint64_t client_tid;            /* 0x048 */
    void *active_rpc_handle;        /* 0x050 */
    void **thread_local_storage;    /* 0x058: the static TLS blocks, by index */
    struct peb *peb;                /* 0x060 */
    uint32_t last_error;            /* 0x068 */
    uint8_t pad1[0x1480 - 0x6c];
    void *tls_slots[TLS_MINIMUM_AVAILABLE];        /* 0x1480 */
    uint8_t pad2[0x1780 - 0x1680];
    void **tls_expansion_slots;                    /* 0x1780 */
    uint8_t pad3[TEB_SIZE - 0x1788];
};

struct peb {
    uint8_t inherited_address_space;    /* 0x000 */
    uint8_t read_image_file_exec_options;
    uint8_t being_debugged;             /* 0x002 */
    uint8_t bit_field;
    uint8_t pad0[4];
    void *mutant;                       /* 0x008 */
    void *image_base;                   /* 0x010 */
    void *ldr;                          /* 0x018 */
    void *process_parameters;           /* 0x020 */
    void *sub_system_data;              /* 0x028 */
    void *process_heap;                 /* 0x030 */
    uint8_t pad1[0x118 - 0x38];
    uint32_t os_major;                  /* 0x118 */
    uint32_t os_minor;                  /* 0x11c */
    uint16_t os_build;                  /* 0x120 */
    uint16_t os_csd;
    uint32_t os_platform;               /* 0x124 */
    uint8_t pad2[0x7c8 - 0x128];
};

/* ---- the loaded program and its DLLs (module.c) ---- */
struct pe_opt;
struct pe_file;
struct pe_section;
#define W64_MAX_MODULES 64

struct pe_image {
    uint8_t *base;
    uint64_t size;
    uint64_t entry;                 /* RVA */
    uint64_t stack_reserve, stack_commit;
    uint32_t subsystem;
    /* the static TLS template (IMAGE_TLS_DIRECTORY) */
    uint8_t *tls_start;
    uint64_t tls_data_size, tls_zero_size;
    uint32_t *tls_index;
    void **tls_callbacks;
    /* .pdata: the function table for unwinding */
    const void *pdata;
    uint32_t pdata_count;
    char path[4096];                /* where it was loaded from, as a Ditto path */
    /* the mapped headers */
    const struct pe_opt *opt;
    const struct pe_file *file;
    const struct pe_section *sections;
    char key[64];                   /* "mylib" for MyLib.dll, "app.exe" for the program */
    int is_dll;
    int refs;                       /* LoadLibrary calls not yet freed */
    int thread_calls;               /* DllMain hears of threads (DisableThreadLibraryCalls clears) */
    int attached;                   /* DLL_PROCESS_ATTACH done */
    int failed;                     /* its imports or DllMain failed: unusable */
    uint32_t tls_slot;
};

extern struct pe_image w64_image;
extern struct peb w64_peb;
extern int w64_trace;
int w64_has_export(const char *dll, const char *name);   /* exports.c */
void w64_dll_exports(const char *dll, void (*cb)(void *ctx, const char *name, void *fn), void *ctx);
int pe32_report(const char *path, const uint8_t *f, size_t fsize, int verbose);   /* pe32.c */
int pe32_run(const char *path, const uint8_t *f, size_t fsize);                  /* pe32.c */
void pe32_args(int argc, char **argv);
void *w64_map_view_low(HANDLE hm, DWORD access, DWORD off_high, DWORD off_low, SIZE_T n);   /* mem.c */
void *h32_alloc(size_t n, int zero);                                              /* heap32.c: below 4 GiB */
void h32_free(void *p);
extern int w64_low_dibs;                 /* a 32-bit program: DIB section pixels and objects whose
                                            handle is their address (tree items, hashes) below 4 GiB */
void *h32_realloc(void *p, size_t n);
size_t h32_size(void *p);
int h32_owns(const void *p);
void *w64_export_fn(const char *dll, const char *name);                           /* exports.c */
int w64_provides(const char *dll, const char *name);                              /* exports.c: as w64_lookup finds */
int w64_missing_main(int argc, char **argv);                                      /* missing.c: winrun --missing */
extern const char *w64_self;            /* the winrun program itself */               /* WINRUN_TRACE=1: log every call by name */

extern struct pe_image *w64_modules[W64_MAX_MODULES];   /* [0] is the program */
extern int w64_nmodules;

/* module.c */
void w64_load_main(const char *path);
struct pe_image *w64_load_module(const char *name, struct pe_image *importer);
struct pe_image *w64_load_library(const char *name);   /* LoadLibrary: also runs DllMain */
int w64_free_library(struct pe_image *im);
const char *w64_load_error(void);
struct pe_image *w64_module_at(const void *addr);
struct pe_image *w64_module_by_key(const char *key);
void *w64_module_export(struct pe_image *im, const char *name);
void w64_process_attach(struct teb *t);
void w64_process_detach(void);
void w64_thread_attach(struct teb *t);
void w64_thread_detach(struct teb *t);

/* loader.c */
struct teb *w64_new_teb(void *stack_low, void *stack_high);
struct teb *w64_teb(void);
void w64_set_gs(struct teb *t);
int w64_english(void);
_Noreturn void w64_die(const char *ko, const char *en, ...) __attribute__((format(printf, 2, 3)));

/* exports.c: the system DLLs' functions, by name */
struct w64_export {
    const char *dll;                /* "kernel32", lower case, no ".dll" */
    const char *name;
    void *fn;
    int data;                       /* a variable, not a function: never wrapped by --trace */
};
void *w64_lookup(const char *dll, const char *name);
void *w64_missing_stub(const char *dll, const char *name);
int w64_known_dll(const char *dll);
extern int (*w64_brings_dll)(const char *key);   /* the program has its own copy of a DLL (by key) */
/* vulkan.c: for a DLL that needs the Linux libraries (Vulkan, Direct3D), the
   plain winrun starts winrun-linux in its place, before the program runs */
void w64_linux_switch(const char *key);
/* the same when one of those DLLs is in the folder of the program at path */
void w64_linux_switch_dir(const char *path);
void w64_dll_base(const char *dll, char *out, size_t n);
/* dlls.c: the functions of the DLLs listed there by hand, in any order */
extern const struct w64_export w64_more_exports[];
extern const size_t w64_nmore_exports;

/* handles (handle.c) */
enum h_kind {
    H_FREE, H_FILE, H_DIR_SEARCH, H_THREAD, H_PROCESS, H_MUTEX, H_EVENT, H_SEMAPHORE,
    H_MAPPING, H_TIMER, H_MODULE, H_SNAPSHOT, H_JOB, H_REGKEY, H_TOKEN, H_PORT
};
struct handle;
HANDLE h_new(enum h_kind kind, void *obj, int fd);
struct handle *h_get(HANDLE h, enum h_kind kind);
int h_fd(HANDLE h);                 /* the Linux fd behind a file handle, or -1 */
void *h_obj(HANDLE h, enum h_kind kind);
BOOL h_close(HANDLE h);
HANDLE h_std(int which);            /* 0 in, 1 out, 2 err */
HANDLE h_dup(HANDLE h);

/* errors (handle.c) */
void set_error(DWORD e);
DWORD get_error(void);
DWORD errno_to_win(int e);
NTSTATUS errno_to_status(int e);
DWORD status_to_win(NTSTATUS s);
BOOL fail_errno(void);              /* set_error(errno_to_win(errno)), return FALSE */

/* text (text.c) */
size_t wlen(const WCHAR *s);
/* UTF-16 to UTF-8, NUL-terminated, malloc'd; n == -1 for NUL-terminated input */
char *w2u(const WCHAR *s, long n);
/* UTF-8 to UTF-16 in a malloc'd, NUL-terminated buffer; *outlen gets units without the NUL */
WCHAR *u2w(const char *s, long n, size_t *outlen);
size_t utf8_to_utf16(const char *s, size_t n, WCHAR *out, size_t cap, int *bad);
size_t utf16_to_utf8(const WCHAR *s, size_t n, char *out, size_t cap, int *bad);
WCHAR wupper(WCHAR c);

/* paths (text.c): Windows names and Ditto's */
char *win_to_unix(const char *win);         /* "C:\a\b" -> "/a/b"; malloc'd */
char *wwin_to_unix(const WCHAR *win);
char *unix_to_win(const char *upath);        /* "/a/b" -> "C:\a\b"; malloc'd */

/* time (file.c) */
#define FILETIME_UNIX_DIFF 116444736000000000ULL
uint64_t unix_to_filetime(int64_t sec, long nsec);

/* the C runtime (crt_*.c), as the rest of winrun sees it */
void crt_flush_all(void);
extern int crt_msvcrt;

#endif
