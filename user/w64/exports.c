/*
 * exports.c: the system DLLs' functions by name, for the loader and for
 * GetProcAddress.
 *
 * The table itself is made at build time from the other files here (see
 * tools/w64exports.c).  Windows keeps one function in several DLLs:
 * kernel32 forwards many of its exports to ntdll and kernelbase, and the
 * "API sets" (api-ms-win-core-synch-l1-2-0.dll and the like) are names
 * for groups of kernelbase's functions.  So a lookup in kernel32,
 * kernelbase or an API set tries kernel32, then ntdll, then advapi32.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "msvcp.h"
#include "w64.h"
#include "exports.inc"
#include "crash.h"

#define NEXPORTS (sizeof w64_exports / sizeof *w64_exports)

/* "C:\Windows\System32\KERNEL32.dll" -> "kernel32" */
void w64_dll_base(const char *dll, char *out, size_t n)
{
    const char *s = dll;
    for (const char *p = dll; *p; p++)
        if (*p == '\\' || *p == '/') s = p + 1;
    size_t k = 0;
    for (; s[k] && k + 1 < n; k++) out[k] = tolower((unsigned char)s[k]);
    out[k] = 0;
    if (k > 4 && !strcmp(out + k - 4, ".dll")) out[k - 4] = 0;
}

#define GROUP_MAX 10        /* a DLL and the places its functions are looked for */

static const char *const groups[][GROUP_MAX] = {
    {"kernel32", "kernel32", "ntdll", "advapi32"},
    {"kernelbase", "kernel32", "ntdll", "advapi32"},
    {"ntdll", "ntdll", "kernel32", "crt"},
    {"advapi32", "advapi32", "kernel32", NULL},
    {"bcryptprimitives", "bcryptprimitives", NULL, NULL},
    {"bcrypt", "bcrypt", NULL, NULL},
    {"userenv", "userenv", NULL, NULL},
    {"shell32", "shell32", NULL, NULL},
    {"shfolder", "shell32", NULL, NULL},
    {"user32", "user32", NULL, NULL},
    {"gdi32", "gdi32", NULL, NULL},
    {"msimg32", "gdi32", NULL, NULL},
    {"opengl32", "opengl32", "gdi32", NULL},
    {"glu32", "glu32", NULL, NULL},
    {"ws2_32", "ws2_32", NULL, NULL},
    {"wsock32", "ws2_32", NULL, NULL},
    {"mswsock", "ws2_32", NULL, NULL},
    {"winmm", "winmm", NULL, NULL},
    {"comctl32", "comctl32", NULL, NULL},
    {"comdlg32", "comdlg32", NULL, NULL},
    {"ole32", "ole32", NULL, NULL},
    {"combase", "ole32", NULL, NULL},
    {"oleaut32", "oleaut32", NULL, NULL},
    {"shlwapi", "shlwapi", NULL, NULL},
    {"psapi", "psapi", "kernel32", NULL},
    {"secur32", "secur32", NULL, NULL},
    {"version", "version", NULL, NULL},
    {"wininet", "wininet", NULL, NULL},
    {"winhttp", "winhttp", NULL, NULL},
    {"gdiplus", "gdiplus", NULL, NULL},
    {"vulkan-1", "vulkan-1", NULL, NULL},
    {"dsound", "dsound", NULL, NULL},
    {"xaudio2_9", "xaudio2", "x3daudio", "xapofx"},
    {"xaudio2_9redist", "xaudio2", "x3daudio", "xapofx"},
    {"xaudio2_8", "xaudio2", "x3daudio", "xapofx"},
    {"x3daudio1_7", "x3daudio", NULL, NULL},
    {"x3daudio1_6", "x3daudio", NULL, NULL},
    {"x3daudio1_5", "x3daudio", NULL, NULL},
    {"xapofx1_5", "xapofx", NULL, NULL},
    {"xapofx1_4", "xapofx", NULL, NULL},
    {"xapofx1_3", "xapofx", NULL, NULL},
    {"avrt", "avrt", NULL, NULL},
    {"xinput1_4", "xinput", NULL, NULL},
    {"xinput1_3", "xinput", NULL, NULL},
    {"xinput1_2", "xinput", NULL, NULL},
    {"xinput1_1", "xinput", NULL, NULL},
    {"xinput9_1_0", "xinput", NULL, NULL},
    {"dinput8", "dinput8", NULL, NULL},
    {"dinput", "dinput", NULL, NULL},
    {"sspicli", "secur32", NULL, NULL},
    /* listed by hand in dlls.c */
    {"dbghelp", "dbghelp"},
    {"cfgmgr32", "cfgmgr32"},
    {"iphlpapi", "iphlpapi"},
    {"uxtheme", "uxtheme"},
    {"shcore", "shcore"},
    {"setupapi", "setupapi"},
    {"dwmapi", "dwmapi"},
    {"dwrite", "dwrite"},
    {"crypt32", "crypt32"},
    {"wtsapi32", "wtsapi32"},
    {"imm32", "imm32"},
    {"ktmw32", "ktmw32"},
    {"propsys", "propsys"},
    {"rpcrt4", "rpcrt4"},
    {"windowscodecs", "windowscodecs"},
    {"msvcp140", "msvcp", NULL, NULL},
    {"msvcp120", "msvcp", NULL, NULL},
    {"msvcp110", "msvcp", NULL, NULL},
    {"msvcp100", "msvcp", NULL, NULL},
    {"msvcp90", "msvcp", NULL, NULL},
    {"msvcp80", "msvcp", NULL, NULL},
    {"msvcp71", "msvcp", NULL, NULL},
    {"vcruntime140", "vcruntime140", "crt", "ntdll"},
    {"vcruntime140_1", "vcruntime140", "crt", "ntdll"},
    {"msvcrt", "mscrt", "crt", "ntdll", "vcruntime140"},
    {"ucrtbase", "crt", "ntdll", NULL},
    {"ucrtbased", "crt", "ntdll", NULL},
    {"msvcr100", "mscrt", "crt", "ntdll", "vcruntime140"},
    {"msvcr110", "mscrt", "crt", "ntdll", "vcruntime140"},
    {"msvcr120", "mscrt", "crt", "ntdll", "vcruntime140"},
    {"msvcr90", "mscrt", "crt", "ntdll", "vcruntime140"},
    {"msvcr80", "mscrt", "crt", "ntdll", "vcruntime140"},
    {"msvcr71", "mscrt", "crt", "ntdll", "vcruntime140"},
};

static const char *const *group(const char *dll)
{
    static const char *const api_set[GROUP_MAX] = {"api-ms", "kernel32", "ntdll", "advapi32", "version",
                                                   "user32", "ole32", "shell32", "shcore"};
    static const char *const crt[GROUP_MAX] = {"api-ms-win-crt", "crt", "ntdll"};
    if (!strncmp(dll, "api-ms-win-crt-", 15)) return crt;
    if (!strncmp(dll, "api-ms-win-", 11) || !strncmp(dll, "ext-ms-win-", 11)) return api_set;
    for (size_t i = 0; i < sizeof groups / sizeof *groups; i++)
        if (!strcmp(groups[i][0], dll)) return groups[i];
    return NULL;
}

/* The C++ library (msvcp.c) stands in only for a copy the program does not
 * bring: the loader (module.c, pe32.c) says whether it brings one. */
int (*w64_brings_dll)(const char *key);

int w64_known_dll(const char *dll)
{
    if (!strncmp(dll, "msvcp", 5) && w64_brings_dll && w64_brings_dll(dll)) return 0;
    return group(dll) != NULL;
}

static const struct w64_export *find_in(const struct w64_export *t, long n, const char *dll, const char *name)
{
    long lo = 0, hi = n - 1;
    while (lo <= hi) {
        long mid = (lo + hi) / 2;
        int c = strcmp(t[mid].dll, dll);
        if (!c) c = strcmp(t[mid].name, name);
        if (!c) return &t[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

/* The DLLs whose functions are listed by hand in dlls.c, sorted here
 * once like the made table. */
static struct w64_export *more;
static long nmore;
static pthread_once_t more_once = PTHREAD_ONCE_INIT;

static int export_cmp(const void *a, const void *b)
{
    const struct w64_export *x = a, *y = b;
    int c = strcmp(x->dll, y->dll);
    return c ? c : strcmp(x->name, y->name);
}

static void sort_more(void)
{
    more = malloc(w64_nmore_exports * sizeof *more);
    if (!more) return;
    memcpy(more, w64_more_exports, w64_nmore_exports * sizeof *more);
    qsort(more, w64_nmore_exports, sizeof *more, export_cmp);
    nmore = (long)w64_nmore_exports;
}

static const struct w64_export *find(const char *dll, const char *name)
{
    const struct w64_export *e = find_in(w64_exports, NEXPORTS, dll, name);
    if (e) return e;
    pthread_once(&more_once, sort_more);
    return find_in(more, nmore, dll, name);
}

/* ---- small pieces of machine code, made at load time ---- */

static uint8_t *code_page, *code_next;
static pthread_mutex_t code_lock = PTHREAD_MUTEX_INITIALIZER;

static uint8_t *code_alloc(size_t n)
{
    pthread_mutex_lock(&code_lock);
    if (!code_page || code_next + n > code_page + 65536) {
        code_page = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (code_page == MAP_FAILED) w64_die("호출 연결부를 만들 메모리가 없습니다", "no memory for call stubs");
        code_next = code_page;
    }
    uint8_t *p = code_next;
    code_next += (n + 15) & ~15;
    pthread_mutex_unlock(&code_lock);
    return p;
}

static uint8_t *emit(uint8_t *p, const void *bytes, size_t n)
{
    memcpy(p, bytes, n);
    return p + n;
}

static uint8_t *emit_imm64(uint8_t *p, const uint8_t op[2], uint64_t v)
{
    p = emit(p, op, 2);
    memcpy(p, &v, 8);
    return p + 8;
}

static const uint8_t MOV_RDI[2] = {0x48, 0xbf}, MOV_RAX[2] = {0x48, 0xb8}, MOV_R11[2] = {0x49, 0xbb};

/* A function the program imports that winrun lacks: called, it fails as
 * a Windows function does, returning 0 (FALSE, NULL) with the error
 * ERROR_CALL_NOT_IMPLEMENTED, and says so once.  The program may check
 * and go on; a crash after it is in the crash report, with this call in
 * the list of missing ones it made. */
static WINAPI uint64_t missing_called(const char *what)
{
    if (w64_note_called_missing(what)) {
        const char *l = getenv("LANG");
        if (l && !strncmp(l, "en", 2))
            dprintf(2, "winrun: the program called %s, which Ditto doesn't provide yet (it fails)\n", what);
        else
            dprintf(2, "winrun: 프로그램이 부른 %s는 Ditto에 아직 없습니다 (실패로 돌려줍니다)\n", what);
    }
    w64_ring_note(what);
    set_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

/* mov $what,%rcx; mov $missing_called,%rax; jmp *%rax: the program's
 * arguments and stack are left alone, missing_called returns for it */
void *w64_missing_stub(const char *dll, const char *name)
{
    char *what;
    if (asprintf(&what, "%s.dll!%s", dll, name) < 0) w64_die("메모리가 부족합니다", "out of memory");
    uint8_t *code = code_alloc(32), *p = code;
    static const uint8_t MOV_RCX[2] = {0x48, 0xb9};
    p = emit_imm64(p, MOV_RCX, (uint64_t)what);
    p = emit_imm64(p, MOV_RAX, (uint64_t)missing_called);
    p = emit(p, "\xff\xe0", 2);             /* jmp *%rax */
    return code;
}

/* --trace: log each call's name, then go on to the function */
static void trace_call(const char *name)
{
    static __thread int depth;
    if (depth) return;
    depth = 1;
    char buf[200];
    int n = snprintf(buf, sizeof buf, "[winrun] %s\n", name);
    if (write(2, buf, n) < 0) {
    }
    depth = 0;
}

/* movdqu between each xmm register and its slot at 16*N(%rsp) */
static uint8_t *xmm_all(uint8_t *p, uint8_t op)
{
    for (int i = 0; i < 16; i++) {
        *p++ = 0xf3;
        if (i >= 8) *p++ = 0x44;
        *p++ = 0x0f;
        *p++ = op;
        *p++ = 0x84 | ((i & 7) << 3);
        *p++ = 0x24;
        uint32_t d = 16 * i;
        memcpy(p, &d, 4);
        p += 4;
    }
    return p;
}

static void *trace_stub(const char *dll, const char *name, void *fn)
{
    char *what;
    if (asprintf(&what, "%s!%s", dll, name) < 0) w64_die("메모리가 부족합니다", "out of memory");
    uint8_t *code = code_alloc(384), *p = code;
    /* save the argument registers, rax, rsi, rdi and every xmm register */
    static const uint8_t save[] = {
        0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x50, 0x56, 0x57,     /* push rcx rdx r8 r9 rax rsi rdi */
        0x48, 0x81, 0xec, 0x00, 0x01, 0x00, 0x00,                   /* sub $0x100,%rsp */
    };
    p = emit(p, save, sizeof save);
    p = xmm_all(p, 0x7f);      /* movdqu %xmmN,16N(%rsp) */
    p = emit_imm64(p, MOV_RDI, (uint64_t)what);
    p = emit_imm64(p, MOV_RAX, (uint64_t)trace_call);
    p = emit(p, "\xff\xd0", 2);
    p = xmm_all(p, 0x6f);      /* movdqu 16N(%rsp),%xmmN */
    static const uint8_t restore[] = {
        0x48, 0x81, 0xc4, 0x00, 0x01, 0x00, 0x00,                   /* add $0x100,%rsp */
        0x5f, 0x5e, 0x58, 0x41, 0x59, 0x41, 0x58, 0x5a, 0x59,     /* pop rdi rsi rax r9 r8 rdx rcx */
    };
    p = emit(p, restore, sizeof restore);
    p = emit_imm64(p, MOV_R11, (uint64_t)fn);
    p = emit(p, "\x41\xff\xe3", 3);         /* jmp *%r11 */
    if (p > code + 384) w64_die("추적 연결부가 너무 깁니다", "trace stub too long");
    return code;
}

/* C++ names (vcruntime's type_info members and the like), and the C
 * names of the functions that stand for them */
static const char *const cxx_names[][2] = {
    {"??_7type_info@@6B@", "_type_info_vftable"},
    {"??1type_info@@UEAA@XZ", "_type_info_dtor"},
    {"?name@type_info@@QEBAPEBDPEAU__type_info_node@@@Z", "_type_info_name_node"},
    {"?raw_name@type_info@@QEBAPEBDXZ", "_type_info_raw_name"},
    {"?before@type_info@@QEBA_NAEBV1@@Z", "_type_info_before"},
    {"?before@type_info@@QEBAHAEBV1@@Z", "_type_info_before"},
    {"??8type_info@@QEBA_NAEBV0@@Z", "_type_info_eq"},
    {"??8type_info@@QEBAHAEBV0@@Z", "_type_info_eq"},
    {"??9type_info@@QEBA_NAEBV0@@Z", "_type_info_ne"},
    {"??9type_info@@QEBAHAEBV0@@Z", "_type_info_ne"},
    {"?_is_exception_typeof@@YAHAEBVtype_info@@PEAU_EXCEPTION_POINTERS@@@Z", "_is_exception_typeof"},
    {"?terminate@@YAXXZ", "terminate"},
    {"?unexpected@@YAXXZ", "unexpected"},
    {"?set_terminate@@YAP6AXXZP6AXXZ@Z", "set_terminate"},
    {"?set_unexpected@@YAP6AXXZP6AXXZ@Z", "set_unexpected"},
    {"?_set_se_translator@@YAP6AXIPEAU_EXCEPTION_POINTERS@@@ZP6AXI0@Z@Z", "_set_se_translator"},
    {"??2@YAPEAX_K@Z", "_cxx_new"},
    {"??_U@YAPEAX_K@Z", "_cxx_new"},
    {"??3@YAXPEAX@Z", "free"},
    {"??_V@YAXPEAX@Z", "free"},
    {"??3@YAXPEAX_K@Z", "free"},
    {"??_V@YAXPEAX_K@Z", "free"},
    /* msvcp140 (msvcp.c) */
    {"??0_Lockit@std@@QEAA@H@Z", "_Lockit_ctor_this"},
    {"??0_Lockit@std@@QEAA@XZ", "_Lockit_ctor_this0"},
    {"??1_Lockit@std@@QEAA@XZ", "_Lockit_dtor_this"},
    {"?_Lockit_ctor@_Lockit@std@@SAXH@Z", "_Lockit_ctor_kind"},
    {"?_Lockit_dtor@_Lockit@std@@SAXH@Z", "_Lockit_dtor_kind"},
    {"?_Lockit_ctor@_Lockit@std@@CAXPEAV12@H@Z", "_Lockit_ctor_at"},
    {"?_Lockit_ctor@_Lockit@std@@SAXPEAV12@H@Z", "_Lockit_ctor_at"},
    {"?_Lockit_dtor@_Lockit@std@@CAXPEAV12@@Z", "_Lockit_dtor_at"},
    {"?_Lockit_dtor@_Lockit@std@@SAXPEAV12@@Z", "_Lockit_dtor_at"},
    {"?uncaught_exception@std@@YA_NXZ", "_uncaught_exception"},
    {"?uncaught_exceptions@std@@YAHXZ", "_uncaught_exceptions"},
    {"?_Winerror_map@std@@YAHH@Z", "_Winerror_map"},
    {"?_Syserror_map@std@@YAPEBDH@Z", "_Syserror_map"},
    {"?_Random_device@std@@YAIXZ", "_Random_device"},
    {"?_Xbad_alloc@std@@YAXXZ", "_Xbad_alloc"},
    {"?_Xlength_error@std@@YAXPEBD@Z", "_Xlength_error"},
    {"?_Xout_of_range@std@@YAXPEBD@Z", "_Xout_of_range"},
    {"?_Xinvalid_argument@std@@YAXPEBD@Z", "_Xinvalid_argument"},
    {"?_Xoverflow_error@std@@YAXPEBD@Z", "_Xoverflow_error"},
    {"?_Xruntime_error@std@@YAXPEBD@Z", "_Xruntime_error"},
    {"?_Xbad_function_call@std@@YAXXZ", "_Xbad_function_call"},
    {"?_Xregex_error@std@@YAXW4error_type@regex_constants@1@@Z", "_Xregex_error"},
    {"?_Throw_C_error@std@@YAXH@Z", "_Throw_C_error"},
    {"?_Throw_Cpp_error@std@@YAXH@Z", "_Throw_Cpp_error"},
    /* Visual C++ 2005 and 2008's string helpers (msvcp80, msvcp90) */
    {"?_Xlen@_String_base@std@@SAXXZ", "_String_Xlen"},
    {"?_Xran@_String_base@std@@SAXXZ", "_String_Xran"},
    {"?_Xinvarg@_String_base@std@@SAXXZ", "_String_Xinvarg"},
};

/* Functions a program imports by number, not by name: the numbers the
 * system DLLs have kept since they were first given out. */
static const struct {
    const char *dll;
    unsigned ordinal;
    const char *name;
} ordinals[] = {
    {"oleaut32", 2, "SysAllocString"}, {"oleaut32", 3, "SysReAllocString"},
    {"oleaut32", 4, "SysAllocStringLen"}, {"oleaut32", 5, "SysReAllocStringLen"},
    {"oleaut32", 6, "SysFreeString"}, {"oleaut32", 7, "SysStringLen"},
    {"oleaut32", 8, "VariantInit"}, {"oleaut32", 9, "VariantClear"},
    {"oleaut32", 10, "VariantCopy"}, {"oleaut32", 149, "SysStringByteLen"},
    {"oleaut32", 150, "SysAllocStringByteLen"}, {"oleaut32", 327, "SetOaNoCache"},
    {"ws2_32", 1, "accept"}, {"ws2_32", 2, "bind"}, {"ws2_32", 3, "closesocket"},
    {"ws2_32", 4, "connect"}, {"ws2_32", 5, "getpeername"}, {"ws2_32", 6, "getsockname"},
    {"ws2_32", 7, "getsockopt"}, {"ws2_32", 8, "htonl"}, {"ws2_32", 9, "htons"},
    {"ws2_32", 10, "ioctlsocket"}, {"ws2_32", 11, "inet_addr"}, {"ws2_32", 12, "inet_ntoa"},
    {"ws2_32", 13, "listen"}, {"ws2_32", 14, "ntohl"}, {"ws2_32", 15, "ntohs"},
    {"ws2_32", 16, "recv"}, {"ws2_32", 17, "recvfrom"}, {"ws2_32", 18, "select"},
    {"ws2_32", 19, "send"}, {"ws2_32", 20, "sendto"}, {"ws2_32", 21, "setsockopt"},
    {"ws2_32", 22, "shutdown"}, {"ws2_32", 23, "socket"}, {"ws2_32", 51, "gethostbyaddr"},
    {"ws2_32", 52, "gethostbyname"}, {"ws2_32", 57, "gethostname"}, {"ws2_32", 111, "WSAGetLastError"},
    {"ws2_32", 112, "WSASetLastError"}, {"ws2_32", 115, "WSAStartup"}, {"ws2_32", 116, "WSACleanup"},
    {"ws2_32", 151, "__WSAFDIsSet"},
    {"xinput1_3", 100, "XInputGetStateEx"}, {"xinput1_3", 101, "XInputWaitForGuideButton"},
    {"xinput1_3", 102, "XInputCancelGuideButtonWait"}, {"xinput1_3", 103, "XInputPowerOffController"},
    {"xinput1_4", 100, "XInputGetStateEx"}, {"xinput1_4", 101, "XInputWaitForGuideButton"},
    {"xinput1_4", 102, "XInputCancelGuideButtonWait"}, {"xinput1_4", 103, "XInputPowerOffController"},
    {"xinput1_4", 108, "XInputGetCapabilitiesEx"},
};

/* "#N" for a DLL with numbered functions: the function's name */
static const char *by_ordinal(const char *dll, const char *name)
{
    if (name[0] != '#') return name;
    unsigned n = (unsigned)strtoul(name + 1, NULL, 10);
    const char *d = !strcmp(dll, "wsock32") ? "ws2_32" : dll;
    for (size_t i = 0; i < sizeof ordinals / sizeof *ordinals; i++)
        if (ordinals[i].ordinal == n && !strcmp(ordinals[i].dll, d)) return ordinals[i].name;
    return name;
}

void *w64_lookup(const char *dll, const char *name)
{
    name = by_ordinal(dll, name);
    if (!strncmp(dll, "msvcp", 5)) {                     /* iostreams and the locale (msvcpio.c) */
        void *io = msvcpio_lookup64(dll, name);
        if (io) return io;
    }
    if (name[0] == '?') {
        for (size_t i = 0; i < sizeof cxx_names / sizeof *cxx_names; i++)
            if (!strcmp(name, cxx_names[i][0])) {
                name = cxx_names[i][1];
                break;
            }
    }
    const char *const *g = group(dll);
    if (!g) return NULL;
    if (!strcmp(g[1], "mscrt")) crt_msvcrt = 1;
    const struct w64_export *e = NULL;
    const char *where = NULL;
    for (int i = 1; i < GROUP_MAX && g[i] && !e; i++) {
        e = find(g[i], name);
        where = g[i];
    }
    if (!e) return NULL;
    if (e->data) return e->fn;
    if (w64_trace) return trace_stub(where, name, e->fn);
    return w64_ring_stub(where, e->name, e->fn);         /* noted for the crash report (crash.c) */
}

/* Whether winrun has a function of that name for that DLL (its group of
 * DLLs, as the loader looks), without making anything. */
int w64_has_export(const char *dll, const char *name)
{
    char base[64];
    w64_dll_base(dll, base, sizeof base);
    const char *const *g = group(base);
    if (!g) return 0;
    for (int i = 1; i < GROUP_MAX && g[i]; i++)
        if (find(g[i], name)) return 1;
    return 0;
}

/* The function itself (no trace wrapper), for the 32-bit call layer (pe32.c). */
void *w64_export_fn(const char *dll, const char *name)
{
    char base[64];
    w64_dll_base(dll, base, sizeof base);
    const char *const *g = group(base);
    if (!g) return NULL;
    for (int i = 1; i < GROUP_MAX && g[i]; i++) {
        const struct w64_export *e = find(g[i], name);
        if (e) return e->data ? NULL : e->fn;
    }
    return NULL;
}


/* ---- the export directory of a system DLL's stand-in module ---- */

/* the C library functions Windows' ntdll exports too */
static const char *const ntdll_crt[] = {
    "_snprintf", "_snwprintf", "_stricmp", "_strnicmp", "_vsnprintf", "_vsnwprintf", "_wcsicmp", "_wcsnicmp",
    "_wtoi", "abs", "atoi", "bsearch", "isalpha", "isdigit", "isspace", "iswalpha", "iswdigit", "iswspace",
    "labs", "memchr", "memcmp", "memcpy", "memmove", "memset", "qsort", "sprintf", "strchr", "strcmp", "strcpy_s",
    "strlen", "strncmp", "strrchr", "strstr", "strtoul", "swprintf_s", "tolower", "toupper", "towlower",
    "towupper", "wcscat_s", "wcschr", "wcscmp", "wcscpy_s", "wcslen", "wcsncmp", "wcsrchr", "wcsstr", "wcstoul",
};

/* the prefixes of ntdll's own functions that winrun keeps with kernel32's */
static int ntdll_name(const char *n)
{
    static const char *const pre[] = {"Rtl", "Nt", "Zw", "Ldr", "Etw", "Tp", "Dbg", "Ver", "Wer", "Csr"};
    for (size_t i = 0; i < sizeof pre / sizeof *pre; i++)
        if (!strncmp(n, pre[i], strlen(pre[i])) && n[strlen(pre[i])] >= 'A' && n[strlen(pre[i])] <= 'Z') return 1;
    return 0;
}

/* Every function winrun has under a system DLL's own name, for the
 * export directory of the module that stands for that DLL (proc.c), so
 * a program that reads a DLL's exports itself, as Chromium's sandbox
 * does with ntdll's, finds them.  cb gets each name once.  ntdll also
 * gets its functions that live with kernel32's here, their Zw names, and
 * the C library functions it has on Windows. */
void w64_dll_exports(const char *dll, void (*cb)(void *ctx, const char *name, void *fn), void *ctx)
{
    const char *const *g = group(dll);
    if (!g || !strncmp(dll, "api-ms", 6) || !strncmp(dll, "ext-ms", 6)) return;
    pthread_once(&more_once, sort_more);
    const char *own = g[1];
    int nt = !strcmp(own, "ntdll");
    const struct w64_export *tables[2] = {w64_exports, more};
    long counts[2] = {(long)NEXPORTS, nmore};
    for (int t = 0; t < 2; t++)
        for (long i = 0; i < counts[t]; i++) {
            const struct w64_export *e = &tables[t][i];
            if (e->data) continue;
            if (!strcmp(e->dll, own)) {
                if (t == 1 && find_in(w64_exports, NEXPORTS, own, e->name)) continue;
                cb(ctx, e->name, e->fn);
            } else if (nt && !strcmp(e->dll, "kernel32") && ntdll_name(e->name) &&
                       !find_in(w64_exports, NEXPORTS, "ntdll", e->name) && !find_in(more, nmore, "ntdll", e->name)) {
                cb(ctx, e->name, e->fn);
            }
        }
    if (!nt) return;
    /* ZwX for each NtX */
    for (int t = 0; t < 2; t++)
        for (long i = 0; i < counts[t]; i++) {
            const struct w64_export *e = &tables[t][i];
            if (e->data || strncmp(e->name, "Nt", 2) || (strcmp(e->dll, "ntdll") && strcmp(e->dll, "kernel32"))) continue;
            if (!strcmp(e->dll, "kernel32") && (find_in(w64_exports, NEXPORTS, "ntdll", e->name) ||
                                                 find_in(more, nmore, "ntdll", e->name)))
                continue;
            if (t == 1 && find_in(w64_exports, NEXPORTS, e->dll, e->name)) continue;
            char zw[128];
            snprintf(zw, sizeof zw, "Zw%s", e->name + 2);
            if (find("ntdll", zw) || find("kernel32", zw)) continue;
            cb(ctx, zw, e->fn);
        }
    for (size_t i = 0; i < sizeof ntdll_crt / sizeof *ntdll_crt; i++) {
        if (find("ntdll", ntdll_crt[i])) continue;
        const struct w64_export *e = find("crt", ntdll_crt[i]);
        if (e && !e->data) cb(ctx, ntdll_crt[i], e->fn);
    }
}

/* For the crash report: winrun's function for a Windows DLL at or below
 * addr, the nearest one (crash.c says it is only near) */
int w64_export_near(const void *addr, const char **dll, const char **name, uint64_t *fn)
{
    uint64_t a = (uint64_t)(uintptr_t)addr, best = 0;
    const struct w64_export *b = NULL;
    for (size_t i = 0; i < NEXPORTS + w64_nmore_exports; i++) {
        const struct w64_export *e = i < NEXPORTS ? &w64_exports[i] : &w64_more_exports[i - NEXPORTS];
        uint64_t f = (uint64_t)(uintptr_t)e->fn;
        if (e->data || f > a || f < best) continue;
        best = f;
        b = e;
    }
    if (!b) return 0;
    *dll = b->dll;
    *name = b->name;
    *fn = best;
    return 1;
}

/* Whether winrun provides a function of a DLL, as w64_lookup would find
 * it (name may be "#N", an ordinal), for winrun --missing (missing.c) */
int w64_provides(const char *dll, const char *name)
{
    name = by_ordinal(dll, name);
    if (!strncmp(dll, "msvcp", 5) && msvcpio_lookup64(dll, name)) return 1;
    if (name[0] == '?')
        for (size_t i = 0; i < sizeof cxx_names / sizeof *cxx_names; i++)
            if (!strcmp(name, cxx_names[i][0])) {
                name = cxx_names[i][1];
                break;
            }
    const char *const *g = group(dll);
    if (!g) return 0;
    for (int i = 1; i < GROUP_MAX && g[i]; i++)
        if (find(g[i], name)) return 1;
    return 0;
}
