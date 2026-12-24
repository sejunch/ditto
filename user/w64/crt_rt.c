/*
 * crt_rt.c: the runtime part of the Windows C runtime: errno, starting
 * and ending a program, the heap, signals, threads, the locale, the
 * environment, system() and _spawn, setjmp and longjmp.
 *
 * A Visual C++ program's own startup code (mainCRTStartup, linked into
 * the .exe) calls _initterm, _configure_narrow_argv, __p___argc and the
 * rest; a MinGW program's calls __getmainargs and _initterm.  Both end
 * in exit(), which runs atexit functions, flushes the streams and calls
 * ExitProcess.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <malloc.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "crt.h"

/* set when the program imports msvcrt.dll: the old runtime, which
 * returns errors where the new one calls the invalid parameter handler */
int crt_msvcrt;

/* ---- errno ---- */

static __thread int werrno;
static __thread DWORD doserrno;

int *crt_errno_ptr(void) { return &werrno; }
void crt_set_errno(int e) { werrno = e; }

int crt_errno_from_unix(int e)
{
    switch (e) {
    case 0: return 0;
    case EDEADLK: return W_EDEADLK;
    case ENAMETOOLONG: return W_ENAMETOOLONG;
    case ENOLCK: return W_ENOLCK;
    case ENOSYS: return W_ENOSYS;
    case ENOTEMPTY: return W_ENOTEMPTY;
    case EILSEQ: return W_EILSEQ;
    case ELOOP: return 114;
    case ENOTSUP: return 129;
    case EOVERFLOW: return 132;
    case ETIMEDOUT: return 138;
    case ETXTBSY: return 139;
    case EADDRINUSE: return 100;
    case EADDRNOTAVAIL: return 101;
    case EAFNOSUPPORT: return 102;
    case EALREADY: return 103;
    case ECANCELED: return 105;
    case ECONNABORTED: return 106;
    case ECONNREFUSED: return 107;
    case ECONNRESET: return 108;
    case EHOSTUNREACH: return 110;
    case EINPROGRESS: return 112;
    case EISCONN: return 113;
    case EMSGSIZE: return 115;
    case ENETDOWN: return 116;
    case ENETUNREACH: return 118;
    case ENOBUFS: return 119;
    case ENOTCONN: return 126;
    case ENOTSOCK: return 128;
    case EPROTO: return 134;
    case ENOTBLK: return W_EINVAL;
    case ETIME: return 137;
    }
    if (e > 0 && e <= 34) return e;     /* the old numbers are the same everywhere */
    return W_EINVAL;
}

void crt_set_errno_unix(int e) { werrno = crt_errno_from_unix(e); }

void crt_dosmaperr(DWORD w)
{
    int e;
    doserrno = w;
    switch (w) {
    case 2: case 3: case 15: case 18: case 53: case 67: case 161: case 206:
        e = W_ENOENT; break;
    case 4: e = W_EMFILE; break;
    case 5: case 16: case 65: case 82: case 83: case 108: case 132: case 158: case 167:
        e = W_EACCES; break;
    case 6: case 114: case 130: e = W_EBADF; break;
    case 7: case 8: case 9: case 1816: e = W_ENOMEM; break;
    case 10: e = W_E2BIG; break;
    case 11: e = W_ENOEXEC; break;
    case 17: e = W_EXDEV; break;
    case 80: case 183: e = W_EEXIST; break;
    case 109: e = W_EPIPE; break;
    case 112: e = W_ENOSPC; break;
    case 128: case 129: e = W_ECHILD; break;
    case 145: e = W_ENOTEMPTY; break;
    case 89: case 164: case 215: e = W_EAGAIN; break;
    default:
        if (w >= 19 && w <= 36) e = W_EACCES;
        else if (w >= 188 && w <= 202) e = W_ENOEXEC;
        else e = W_EINVAL;
    }
    werrno = e;
}

WINAPI int *crt__errno(void) { return &werrno; }
WINAPI DWORD *crt___doserrno(void) { return &doserrno; }
WINAPI int crt__get_errno(int *e)
{
    if (!e) return crt_inval(W_EINVAL);
    *e = werrno;
    return 0;
}
WINAPI int crt__set_errno(int e)
{
    werrno = e;
    return 0;
}
WINAPI int crt__get_doserrno(DWORD *e)
{
    if (!e) return crt_inval(W_EINVAL);
    *e = doserrno;
    return 0;
}
WINAPI int crt__set_doserrno(DWORD e)
{
    doserrno = e;
    return 0;
}

int crt_korean(void)
{
    const char *l = getenv("LANG");
    return !(l && !strncmp(l, "en", 2));
}

#define NERR 43
static const char *const err_en[NERR + 1] = {
    "No error", "Operation not permitted", "No such file or directory", "No such process",
    "Interrupted function call", "Input/output error", "No such device or address", "Arg list too long",
    "Exec format error", "Bad file descriptor", "No child processes", "Resource temporarily unavailable",
    "Not enough space", "Permission denied", "Bad address", "Unknown error", "Resource device",
    "File exists", "Improper link", "No such device", "Not a directory", "Is a directory",
    "Invalid argument", "Too many open files in system", "Too many open files",
    "Inappropriate I/O control operation", "Unknown error", "File too large", "No space left on device",
    "Invalid seek", "Read-only file system", "Too many links", "Broken pipe", "Domain error",
    "Result too large", "Unknown error", "Resource deadlock avoided", "Unknown error",
    "Filename too long", "No locks available", "Function not implemented", "Directory not empty",
    "Illegal byte sequence", "Unknown error",
};
static const char *const err_ko[NERR + 1] = {
    "오류 없음", "허용되지 않는 작업", "그런 파일이나 디렉터리가 없습니다", "그런 프로세스가 없습니다",
    "함수 호출이 중단되었습니다", "입출력 오류", "그런 장치나 주소가 없습니다", "인수 목록이 너무 깁니다",
    "실행 파일 형식 오류", "잘못된 파일 디스크립터", "자식 프로세스가 없습니다", "자원을 잠시 쓸 수 없습니다",
    "메모리가 부족합니다", "권한이 없습니다", "잘못된 주소", "알 수 없는 오류", "장치나 자원이 사용 중입니다",
    "파일이 이미 있습니다", "다른 장치 사이의 링크", "그런 장치가 없습니다", "디렉터리가 아닙니다",
    "디렉터리입니다", "잘못된 인수", "시스템에 열린 파일이 너무 많습니다", "열린 파일이 너무 많습니다",
    "장치에 맞지 않는 입출력 제어", "알 수 없는 오류", "파일이 너무 큽니다", "장치에 남은 공간이 없습니다",
    "잘못된 탐색", "읽기 전용 파일 시스템", "링크가 너무 많습니다", "파이프가 끊어졌습니다", "정의역 오류",
    "결과가 너무 큽니다", "알 수 없는 오류", "자원 교착 상태를 피했습니다", "알 수 없는 오류",
    "파일 이름이 너무 깁니다", "쓸 수 있는 잠금이 없습니다", "구현되지 않은 함수",
    "디렉터리가 비어 있지 않습니다", "잘못된 바이트 순서", "알 수 없는 오류",
};

W64_DATA const char *crt__sys_errlist[NERR + 1];
W64_DATA int crt__sys_nerr = NERR;

__attribute__((constructor)) static void errlist_init(void)
{
    const char *const *t = crt_korean() ? err_ko : err_en;
    for (int i = 0; i <= NERR; i++) crt__sys_errlist[i] = t[i];
}

const char *crt_errmsg(int e)
{
    return e >= 0 && e < NERR ? crt__sys_errlist[e] : crt__sys_errlist[NERR];
}

WINAPI const char **crt___sys_errlist(void) { return crt__sys_errlist; }
WINAPI int *crt___sys_nerr(void) { return &crt__sys_nerr; }

static __thread char err_buf[512];
static __thread WCHAR werr_buf[512];

WINAPI char *crt_strerror(int e)
{
    snprintf(err_buf, sizeof err_buf, "%s", crt_errmsg(e));
    return err_buf;
}

WINAPI int crt_strerror_s(char *buf, size_t n, int e)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    snprintf(buf, n, "%s", crt_errmsg(e));
    return 0;
}

/* _strerror: "prefix: message of errno\n" */
WINAPI char *crt__strerror(const char *prefix)
{
    if (prefix && *prefix)
        snprintf(err_buf, sizeof err_buf, "%s: %s\n", prefix, crt_errmsg(werrno));
    else
        snprintf(err_buf, sizeof err_buf, "%s\n", crt_errmsg(werrno));
    return err_buf;
}

WINAPI int crt__strerror_s(char *buf, size_t n, const char *prefix)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    snprintf(buf, n, "%s", crt__strerror(prefix));
    return 0;
}

static WCHAR *widen_into(const char *s, WCHAR *buf, size_t cap)
{
    size_t k = utf8_to_utf16(s, strlen(s), buf, cap - 1, NULL);
    buf[k] = 0;
    return buf;
}

WINAPI WCHAR *crt__wcserror(int e)
{
    return widen_into(crt_errmsg(e), werr_buf, 512);
}

WINAPI int crt__wcserror_s(WCHAR *buf, size_t n, int e)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    widen_into(crt_errmsg(e), buf, n);
    return 0;
}

WINAPI WCHAR *crt___wcserror(const WCHAR *prefix)
{
    char *p = prefix ? crt_utf8_dup(prefix) : NULL;
    widen_into(crt__strerror(p), werr_buf, 512);
    free(p);
    return werr_buf;
}

WINAPI int crt___wcserror_s(WCHAR *buf, size_t n, const WCHAR *prefix)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    char *p = prefix ? crt_utf8_dup(prefix) : NULL;
    widen_into(crt__strerror(p), buf, n);
    free(p);
    return 0;
}

/* ---- the invalid parameter handler ---- */

typedef void(WINAPI *inval_fn)(const WCHAR *, const WCHAR *, const WCHAR *, unsigned, uintptr_t);
static inval_fn inval_handler;
static __thread inval_fn inval_thread;

static void say(const char *ko, const char *en)
{
    crt_flush_all();
    const char *m = crt_korean() ? ko : en;
    if (write(2, m, strlen(m)) < 0) {
    }
}

void crt_invalid_param(void)
{
    inval_fn h = inval_thread ? inval_thread : inval_handler;
    if (h) {
        h(NULL, NULL, NULL, 0, 0);
        return;
    }
    if (crt_msvcrt) return;     /* msvcrt.dll only reports the error */
    say("\n프로그램이 C 런타임 함수에 잘못된 인수를 넘겨서 끝냅니다.\n",
        "\nThe program passed an invalid argument to a C runtime function and was ended.\n");
    k32_ExitProcess(0xC0000417);
}

int crt_inval(int e)
{
    werrno = e;
    crt_invalid_param();
    return e;
}

WINAPI inval_fn crt__set_invalid_parameter_handler(inval_fn h)
{
    inval_fn old = inval_handler;
    inval_handler = h;
    return old;
}

WINAPI inval_fn crt__get_invalid_parameter_handler(void) { return inval_handler; }

WINAPI inval_fn crt__set_thread_local_invalid_parameter_handler(inval_fn h)
{
    inval_fn old = inval_thread;
    inval_thread = h;
    return old;
}

WINAPI inval_fn crt__get_thread_local_invalid_parameter_handler(void) { return inval_thread; }

WINAPI void crt__invalid_parameter(const WCHAR *expr, const WCHAR *fn, const WCHAR *file, unsigned line,
                                   uintptr_t r)
{
    crt_invalid_param();
}

WINAPI void crt__invalid_parameter_noinfo(void) { crt_invalid_param(); }

WINAPI _Noreturn void crt__invalid_parameter_noinfo_noreturn(void)
{
    crt_invalid_param();
    k32_ExitProcess(0xC0000417);
}

WINAPI _Noreturn void crt__invoke_watson(const WCHAR *expr, const WCHAR *fn, const WCHAR *file, unsigned line,
                                         uintptr_t r)
{
    say("\n프로그램이 C 런타임 함수에 잘못된 인수를 넘겨서 끝냅니다.\n",
        "\nThe program passed an invalid argument to a C runtime function and was ended.\n");
    k32_ExitProcess(0xC0000417);
}

/* ---- the command line and the environment ---- */

WINAPI char *k32_GetCommandLineA(void);
WINAPI WCHAR *k32_GetCommandLineW(void);
WINAPI DWORD k32_GetModuleFileNameW(HMODULE m, WCHAR *buf, DWORD n);

W64_DATA int crt___argc;
W64_DATA char **crt___argv;
W64_DATA WCHAR **crt___wargv;
W64_DATA char **crt__environ;
W64_DATA WCHAR **crt__wenviron;
W64_DATA char **crt___initenv;
W64_DATA WCHAR **crt___winitenv;
W64_DATA char *crt__acmdln;
W64_DATA WCHAR *crt__wcmdln;
W64_DATA char *crt__pgmptr;
W64_DATA WCHAR *crt__wpgmptr;
W64_DATA int crt__commode;

static pthread_mutex_t env_lock = CRT_RECURSIVE_MUTEX;
static pthread_once_t args_once = PTHREAD_ONCE_INIT;
static size_t env_n, env_cap;

extern char **environ;

static WCHAR *crt__wcsdup_internal(const WCHAR *s);

static void build_wenv(void)
{
    WCHAR **w = calloc(env_n + 1, sizeof *w);
    if (!w) return;
    for (size_t i = 0; i < env_n; i++) w[i] = crt_wcsdup_utf8(crt__environ[i]);
    /* the old array stays: a program may hold a pointer into it */
    crt__wenviron = w;
}

static void args_init(void)
{
    crt__acmdln = k32_GetCommandLineA();
    crt__wcmdln = k32_GetCommandLineW();
    crt___argv = w64_split_cmdline(crt__acmdln, &crt___argc);
    crt___wargv = calloc(crt___argc + 1, sizeof *crt___wargv);
    for (int i = 0; i < crt___argc; i++) crt___wargv[i] = crt_wcsdup_utf8(crt___argv[i]);

    for (env_n = 0; environ[env_n]; env_n++) {
    }
    env_cap = env_n + 16;
    crt__environ = calloc(env_cap + 1, sizeof *crt__environ);
    for (size_t i = 0; i < env_n; i++) crt__environ[i] = strdup(environ[i]);
    crt___initenv = crt__environ;
    build_wenv();
    crt___winitenv = crt__wenviron;

    WCHAR path[1024];
    DWORD n = k32_GetModuleFileNameW(NULL, path, 1023);
    path[n] = 0;
    crt__wpgmptr = crt__wcsdup_internal(path);
    crt__pgmptr = crt_utf8_dup(path);
    crt__commode = 0;
}

static void args(void)
{
    pthread_once(&args_once, args_init);
}

static WCHAR *crt__wcsdup_internal(const WCHAR *s)
{
    size_t n = crt_wlen(s) + 1;
    WCHAR *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

struct startupinfo_crt {
    int newmode;
};

WINAPI int crt___getmainargs(int *argc, char ***argv, char ***env, int expand, struct startupinfo_crt *si)
{
    args();
    *argc = crt___argc;
    *argv = crt___argv;
    *env = crt__environ;
    return 0;
}

WINAPI int crt___wgetmainargs(int *argc, WCHAR ***argv, WCHAR ***env, int expand, struct startupinfo_crt *si)
{
    args();
    *argc = crt___argc;
    *argv = crt___wargv;
    *env = crt__wenviron;
    return 0;
}

WINAPI int crt__configure_narrow_argv(int mode) { args(); return 0; }
WINAPI int crt__configure_wide_argv(int mode) { args(); return 0; }
WINAPI int crt__initialize_narrow_environment(void) { args(); return 0; }
WINAPI int crt__initialize_wide_environment(void) { args(); return 0; }
WINAPI char **crt__get_initial_narrow_environment(void) { args(); return crt___initenv; }
WINAPI WCHAR **crt__get_initial_wide_environment(void) { args(); return crt___winitenv; }
WINAPI int *crt___p___argc(void) { args(); return &crt___argc; }
WINAPI char ***crt___p___argv(void) { args(); return &crt___argv; }
WINAPI WCHAR ***crt___p___wargv(void) { args(); return &crt___wargv; }
WINAPI char ***crt___p__environ(void) { args(); return &crt__environ; }
WINAPI WCHAR ***crt___p__wenviron(void) { args(); return &crt__wenviron; }
WINAPI char ***crt___p___initenv(void) { args(); return &crt___initenv; }
WINAPI WCHAR ***crt___p___winitenv(void) { args(); return &crt___winitenv; }
WINAPI char **crt___p__acmdln(void) { args(); return &crt__acmdln; }
WINAPI WCHAR **crt___p__wcmdln(void) { args(); return &crt__wcmdln; }
WINAPI char **crt___p__pgmptr(void) { args(); return &crt__pgmptr; }
WINAPI WCHAR **crt___p__wpgmptr(void) { args(); return &crt__wpgmptr; }
WINAPI int *crt___p__commode(void) { return &crt__commode; }

WINAPI int crt__get_pgmptr(char **p)
{
    args();
    if (!p) return crt_inval(W_EINVAL);
    *p = crt__pgmptr;
    return 0;
}

WINAPI int crt__get_wpgmptr(WCHAR **p)
{
    args();
    if (!p) return crt_inval(W_EINVAL);
    *p = crt__wpgmptr;
    return 0;
}

/* WinMain's command line: what follows the program's name */
static const char *skip_name(const char *s)
{
    int q = 0;
    for (; *s; s++) {
        if (*s == '"') q = !q;
        else if (!q && (*s == ' ' || *s == '\t')) break;
    }
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

WINAPI char *crt__get_narrow_winmain_command_line(void)
{
    args();
    return (char *)skip_name(crt__acmdln);
}

WINAPI WCHAR *crt__get_wide_winmain_command_line(void)
{
    args();
    const WCHAR *s = crt__wcmdln;
    int q = 0;
    for (; *s; s++) {
        if (*s == '"') q = !q;
        else if (!q && (*s == ' ' || *s == '\t')) break;
    }
    while (*s == ' ' || *s == '\t') s++;
    return (WCHAR *)s;
}

/* environment entries are matched without regard to case, as on Windows */
static long env_index(const char *name, size_t n)
{
    for (size_t i = 0; i < env_n; i++)
        if (!strncasecmp(crt__environ[i], name, n) && crt__environ[i][n] == '=') return i;
    return -1;
}

static char *env_lookup(const char *name)
{
    args();
    pthread_mutex_lock(&env_lock);
    long i = env_index(name, strlen(name));
    char *r = i < 0 ? NULL : crt__environ[i] + strlen(name) + 1;
    pthread_mutex_unlock(&env_lock);
    return r;
}

/* NAME=value sets, NAME= removes; the process's own environment follows */
static int env_put(const char *assign)
{
    const char *eq = strchr(assign, '=');
    if (!eq || eq == assign) return crt_inval(W_EINVAL), -1;
    args();
    size_t n = eq - assign;
    char *name = strndup(assign, n);
    pthread_mutex_lock(&env_lock);
    long i = env_index(assign, n);
    if (!eq[1]) {
        if (i >= 0) {
            memmove(crt__environ + i, crt__environ + i + 1, (env_n - i) * sizeof *crt__environ);
            env_n--;
        }
        w64_env_set(name, NULL);
    } else {
        char *copy = strdup(assign);
        if (i >= 0) {
            crt__environ[i] = copy;
        } else {
            if (env_n + 1 > env_cap) {
                /* a new array: __initenv keeps pointing at the old one, as on Windows */
                char **bigger = calloc(env_cap * 2 + 1, sizeof *bigger);
                memcpy(bigger, crt__environ, env_n * sizeof *bigger);
                env_cap *= 2;
                crt__environ = bigger;
            }
            crt__environ[env_n++] = copy;
            crt__environ[env_n] = NULL;
        }
        w64_env_set(name, eq + 1);
    }
    build_wenv();
    pthread_mutex_unlock(&env_lock);
    free(name);
    return 0;
}

void crt_environ_changed(void)
{
}

WINAPI char *crt_getenv(const char *name)
{
    if (!name) return crt_inval(W_EINVAL), NULL;
    return env_lookup(name);
}

WINAPI WCHAR *crt__wgetenv(const WCHAR *name)
{
    if (!name) return crt_inval(W_EINVAL), NULL;
    args();
    char *n = crt_utf8_dup(name);
    pthread_mutex_lock(&env_lock);
    size_t len = strlen(n);
    WCHAR *r = NULL;
    long i = env_index(n, len);
    if (i >= 0 && crt__wenviron[i]) {
        WCHAR *e = crt__wenviron[i];
        while (*e && *e != '=') e++;
        r = *e ? e + 1 : e;
    }
    pthread_mutex_unlock(&env_lock);
    free(n);
    return r;
}

WINAPI int crt_getenv_s(size_t *ret, char *buf, size_t n, const char *name)
{
    if (!ret || !name || (!buf && n)) return crt_inval(W_EINVAL);
    const char *v = env_lookup(name);
    if (!v) {
        *ret = 0;
        if (buf && n) buf[0] = 0;
        return 0;
    }
    *ret = strlen(v) + 1;
    if (!buf) return 0;
    if (*ret > n) return crt_inval(W_ERANGE);
    memcpy(buf, v, *ret);
    return 0;
}

WINAPI int crt__wgetenv_s(size_t *ret, WCHAR *buf, size_t n, const WCHAR *name)
{
    if (!ret || !name || (!buf && n)) return crt_inval(W_EINVAL);
    const WCHAR *v = crt__wgetenv(name);
    if (!v) {
        *ret = 0;
        if (buf && n) buf[0] = 0;
        return 0;
    }
    *ret = crt_wlen(v) + 1;
    if (!buf) return 0;
    if (*ret > n) return crt_inval(W_ERANGE);
    memcpy(buf, v, *ret * sizeof *buf);
    return 0;
}

WINAPI int crt__dupenv_s(char **out, size_t *n, const char *name)
{
    if (!out || !name) return crt_inval(W_EINVAL);
    const char *v = env_lookup(name);
    *out = v ? strdup(v) : NULL;
    if (n) *n = v ? strlen(v) + 1 : 0;
    return 0;
}

WINAPI int crt__wdupenv_s(WCHAR **out, size_t *n, const WCHAR *name)
{
    if (!out || !name) return crt_inval(W_EINVAL);
    const WCHAR *v = crt__wgetenv(name);
    *out = v ? crt__wcsdup_internal(v) : NULL;
    if (n) *n = v ? crt_wlen(v) + 1 : 0;
    return 0;
}

WINAPI int crt__putenv(const char *s)
{
    if (!s) return crt_inval(W_EINVAL), -1;
    return env_put(s);
}

WINAPI int crt__wputenv(const WCHAR *s)
{
    if (!s) return crt_inval(W_EINVAL), -1;
    char *u = crt_utf8_dup(s);
    int r = env_put(u);
    free(u);
    return r;
}

WINAPI int crt__putenv_s(const char *name, const char *val)
{
    if (!name || !val) return crt_inval(W_EINVAL);
    char *a;
    if (asprintf(&a, "%s=%s", name, val) < 0) return W_ENOMEM;
    int r = env_put(a);
    free(a);
    return r ? werrno : 0;
}

WINAPI int crt__wputenv_s(const WCHAR *name, const WCHAR *val)
{
    if (!name || !val) return crt_inval(W_EINVAL);
    char *n = crt_utf8_dup(name), *v = crt_utf8_dup(val), *a;
    int r = asprintf(&a, "%s=%s", n, v) < 0 ? -1 : env_put(a);
    if (r >= 0) free(a);
    free(n);
    free(v);
    return r ? werrno : 0;
}

/* _searchenv: look for a file in the current directory, then in a list of directories */
WINAPI int crt__access(const char *path, int mode);
WINAPI char *crt__fullpath(char *out, const char *path, size_t n);

WINAPI void crt__searchenv(const char *file, const char *var, char *out)
{
    out[0] = 0;
    if (!crt__access(file, 0)) {
        crt__fullpath(out, file, 260);
        return;
    }
    const char *list = env_lookup(var);
    if (!list) {
        werrno = W_ENOENT;
        return;
    }
    char *copy = strdup(list), *save = NULL;
    for (char *d = strtok_r(copy, ";", &save); d; d = strtok_r(NULL, ";", &save)) {
        char buf[1024];
        size_t k = strlen(d);
        snprintf(buf, sizeof buf, "%s%s%s", d, k && (d[k - 1] == '\\' || d[k - 1] == '/') ? "" : "\\", file);
        if (!crt__access(buf, 0)) {
            size_t k = strlen(buf);
            if (k > 259) k = 259;
            memcpy(out, buf, k);
            out[k] = 0;
            free(copy);
            return;
        }
    }
    free(copy);
    werrno = W_ENOENT;
}

WINAPI int crt__searchenv_s(const char *file, const char *var, char *out, size_t n)
{
    char buf[260];
    if (!file || !var || !out || !n) return crt_inval(W_EINVAL);
    crt__searchenv(file, var, buf);
    if (!buf[0]) {
        out[0] = 0;
        return werrno;
    }
    if (strlen(buf) >= n) return out[0] = 0, crt_inval(W_ERANGE);
    strcpy(out, buf);
    return 0;
}

WINAPI void crt__wsearchenv(const WCHAR *file, const WCHAR *var, WCHAR *out)
{
    char *f = crt_utf8_dup(file), *v = crt_utf8_dup(var), buf[260];
    crt__searchenv(f, v, buf);
    widen_into(buf, out, 260);
    free(f);
    free(v);
}

WINAPI int crt__wsearchenv_s(const WCHAR *file, const WCHAR *var, WCHAR *out, size_t n)
{
    if (!file || !var || !out || !n) return crt_inval(W_EINVAL);
    WCHAR buf[260];
    crt__wsearchenv(file, var, buf);
    if (!buf[0]) {
        out[0] = 0;
        return werrno;
    }
    if (crt_wlen(buf) >= n) return out[0] = 0, crt_inval(W_ERANGE);
    memcpy(out, buf, (crt_wlen(buf) + 1) * sizeof *out);
    return 0;
}

/* ---- running the program's initialisers and finalisers ---- */

typedef void(WINAPI *vfn)(void);
typedef int(WINAPI *ifn)(void);

WINAPI void crt__initterm(vfn *start, vfn *end)
{
    for (; start < end; start++)
        if (*start) (*start)();
}

WINAPI int crt__initterm_e(ifn *start, ifn *end)
{
    for (; start < end; start++)
        if (*start) {
            int r = (*start)();
            if (r) return r;
        }
    return 0;
}

/* an onexit table: msvcrt's three pointers */
struct onexit_table {
    vfn *first, *last, *end;
};

static pthread_mutex_t exit_lock = CRT_RECURSIVE_MUTEX;
static struct onexit_table atexit_table, quick_table;

static int table_add(struct onexit_table *t, vfn fn)
{
    pthread_mutex_lock(&exit_lock);
    if (t->last == t->end) {
        size_t n = t->end - t->first, cap = n ? n * 2 : 32;
        vfn *p = realloc(t->first, cap * sizeof *p);
        if (!p) {
            pthread_mutex_unlock(&exit_lock);
            return -1;
        }
        t->first = p;
        t->last = p + n;
        t->end = p + cap;
    }
    *t->last++ = fn;
    pthread_mutex_unlock(&exit_lock);
    return 0;
}

static void table_run(struct onexit_table *t)
{
    /* last in, first out; a function may add others while this runs */
    for (;;) {
        pthread_mutex_lock(&exit_lock);
        if (!t->first || t->last == t->first) {
            pthread_mutex_unlock(&exit_lock);
            break;
        }
        vfn fn = *--t->last;
        pthread_mutex_unlock(&exit_lock);
        if (fn) fn();
    }
}

WINAPI int crt__initialize_onexit_table(struct onexit_table *t)
{
    if (!t) return -1;
    if (t->first == t->last) t->first = t->last = t->end = NULL;
    return 0;
}

WINAPI int crt__register_onexit_function(struct onexit_table *t, vfn fn)
{
    if (!t) return -1;
    return table_add(t, fn);
}

WINAPI int crt__execute_onexit_table(struct onexit_table *t)
{
    if (!t) return -1;
    table_run(t);
    free(t->first);
    t->first = t->last = t->end = NULL;
    return 0;
}

WINAPI int crt__crt_atexit(vfn fn) { return table_add(&atexit_table, fn); }
WINAPI int crt_atexit(vfn fn) { return table_add(&atexit_table, fn); }
WINAPI vfn crt__onexit(vfn fn) { return table_add(&atexit_table, fn) ? NULL : fn; }
WINAPI int crt__crt_at_quick_exit(vfn fn) { return table_add(&quick_table, fn); }
WINAPI int crt_at_quick_exit(vfn fn) { return table_add(&quick_table, fn); }

/* a DLL's own table, kept by msvcrt in the DLL's variables */
WINAPI vfn crt___dllonexit(vfn fn, vfn **begin, vfn **end)
{
    if (!begin || !end) return NULL;
    size_t n = *end - *begin;
    vfn *p = realloc(*begin, (n + 1) * sizeof *p);
    if (!p) return NULL;
    p[n] = fn;
    *begin = p;
    *end = p + n + 1;
    return fn;
}

typedef void(WINAPI *tls_cb)(void *, DWORD, void *);
static tls_cb exe_tls_cb;

WINAPI void crt__register_thread_local_exe_atexit_callback(tls_cb fn) { exe_tls_cb = fn; }

static int exiting;

static void run_exit(int quick)
{
    if (__atomic_exchange_n(&exiting, 1, __ATOMIC_SEQ_CST)) return;
    if (quick) {
        table_run(&quick_table);
        return;
    }
    if (exe_tls_cb) exe_tls_cb(NULL, 0, NULL);
    table_run(&atexit_table);
    crt_flush_all();
}

WINAPI _Noreturn void crt_exit(int code)
{
    run_exit(0);
    k32_ExitProcess(code);
}

WINAPI _Noreturn void crt__exit(int code) { k32_ExitProcess(code); }
WINAPI _Noreturn void crt__Exit(int code) { k32_ExitProcess(code); }

WINAPI _Noreturn void crt_quick_exit(int code)
{
    run_exit(1);
    k32_ExitProcess(code);
}

WINAPI void crt__cexit(void) { run_exit(0); }
WINAPI void crt__c_exit(void) { }

WINAPI _Noreturn void crt__amsg_exit(int err)
{
    char m[160];
    if (crt_korean())
        snprintf(m, sizeof m, "\nC 런타임 오류 R60%02d\n", err);
    else
        snprintf(m, sizeof m, "\nruntime error R60%02d\n", err);
    if (write(2, m, strlen(m)) < 0) {
    }
    k32_ExitProcess(255);
}

/* ---- startup odds and ends ---- */

static int app_type, new_mode;
static void *new_handler;

WINAPI void crt__set_app_type(int t) { app_type = t; }
WINAPI void crt___set_app_type(int t) { app_type = t; }
WINAPI int crt___p__app_type(void) { return app_type; }
WINAPI int crt__set_new_mode(int m)
{
    int old = new_mode;
    new_mode = m;
    return old;
}
WINAPI int crt__query_new_mode(void) { return new_mode; }
WINAPI int *crt___p___mb_cur_max(void);

typedef int(WINAPI *new_fn)(size_t);
WINAPI void *crt__set_new_handler(void *fn)
{
    void *old = new_handler;
    new_handler = fn;
    return old;
}
WINAPI void *crt__query_new_handler(void) { return new_handler; }

WINAPI int crt__callnewh(size_t n)
{
    new_fn h = new_handler;
    return h && h(n);
}

WINAPI int crt___lconv_init(void) { return 0; }
WINAPI int crt__set_error_mode(int m)
{
    static int mode;
    int old = mode;
    if (m != 3) mode = m;
    return old;
}

static unsigned abort_behavior = 1 | 2;
WINAPI unsigned crt__set_abort_behavior(unsigned flags, unsigned mask)
{
    unsigned old = abort_behavior;
    abort_behavior = (abort_behavior & ~mask) | (flags & mask);
    return old;
}

WINAPI int crt__getpid(void) { return k32_GetCurrentProcessId(); }
WINAPI unsigned long crt___threadid(void) { return k32_GetCurrentThreadId(); }

WINAPI void k32_Sleep(DWORD ms);
WINAPI void crt__sleep(DWORD ms) { k32_Sleep(ms); }

/* ---- the heap: musl's malloc ---- */

static void *after_failure(size_t n)
{
    werrno = W_ENOMEM;
    return NULL;
}

static void *alloc_retry(size_t n)
{
    void *p;
    while (!(p = malloc(n ? n : 1))) {
        if (!new_mode || !crt__callnewh(n)) return after_failure(n);
    }
    return p;
}

WINAPI void *crt_malloc(size_t n) { return alloc_retry(n); }
WINAPI void *crt__malloc_base(size_t n) { return alloc_retry(n); }

WINAPI void *crt_calloc(size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size) return after_failure(0);
    void *p = calloc(n ? n : 1, size ? size : 1);
    return p ? p : after_failure(n * size);
}

WINAPI void *crt__calloc_base(size_t n, size_t size) { return crt_calloc(n, size); }

WINAPI void *crt_realloc(void *p, size_t n)
{
    if (!p) return alloc_retry(n);
    if (!n) {
        free(p);
        return NULL;
    }
    void *q = realloc(p, n);
    return q ? q : after_failure(n);
}

WINAPI void *crt__realloc_base(void *p, size_t n) { return crt_realloc(p, n); }
WINAPI void crt_free(void *p) { free(p); }
WINAPI void crt__free_base(void *p) { free(p); }

WINAPI size_t crt__msize(void *p)
{
    if (!p) return crt_inval(W_EINVAL), (size_t)-1;
    return malloc_usable_size(p);
}

WINAPI size_t crt__msize_base(void *p) { return crt__msize(p); }

WINAPI void *crt__expand(void *p, size_t n)
{
    if (!p) return crt_inval(W_EINVAL), NULL;
    return n <= malloc_usable_size(p) ? p : (werrno = W_ENOMEM, NULL);
}

WINAPI void *crt__recalloc(void *p, size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size) return after_failure(0);
    size_t old = p ? malloc_usable_size(p) : 0, want = n * size;
    void *q = crt_realloc(p, want);
    if (q && want > old) memset((char *)q + old, 0, want - old);
    return q;
}

/* the aligned heap: the block malloc gave sits just before the pointer */
struct aligned_head {
    void *block;
    size_t size;
};

WINAPI void *crt__aligned_offset_malloc(size_t n, size_t align, size_t offset)
{
    if (!align || (align & (align - 1)) || (offset && offset >= n)) return crt_inval(W_EINVAL), NULL;
    if (align < sizeof(void *)) align = sizeof(void *);
    size_t total = n + align + sizeof(struct aligned_head) + offset;
    char *block = malloc(total);
    if (!block) return after_failure(n);
    uintptr_t p = (uintptr_t)block + sizeof(struct aligned_head) + offset;
    p = ((p + align - 1) & ~(uintptr_t)(align - 1)) - offset;
    struct aligned_head *h = (struct aligned_head *)(p & ~(uintptr_t)7) - 1;
    h->block = block;
    h->size = n;
    return (void *)p;
}

WINAPI void *crt__aligned_malloc(size_t n, size_t align) { return crt__aligned_offset_malloc(n, align, 0); }

static struct aligned_head *head_of(void *p)
{
    return (struct aligned_head *)((uintptr_t)p & ~(uintptr_t)7) - 1;
}

WINAPI void crt__aligned_free(void *p)
{
    if (p) free(head_of(p)->block);
}

WINAPI size_t crt__aligned_msize(void *p, size_t align, size_t offset)
{
    if (!p) return crt_inval(W_EINVAL), (size_t)-1;
    return head_of(p)->size;
}

WINAPI void *crt__aligned_offset_realloc(void *p, size_t n, size_t align, size_t offset)
{
    if (!p) return crt__aligned_offset_malloc(n, align, offset);
    if (!n) {
        crt__aligned_free(p);
        return NULL;
    }
    void *q = crt__aligned_offset_malloc(n, align, offset);
    if (!q) return NULL;
    size_t old = head_of(p)->size;
    memcpy(q, p, old < n ? old : n);
    crt__aligned_free(p);
    return q;
}

WINAPI void *crt__aligned_realloc(void *p, size_t n, size_t align) { return crt__aligned_offset_realloc(p, n, align, 0); }

WINAPI void *crt__aligned_offset_recalloc(void *p, size_t cnt, size_t size, size_t align, size_t offset)
{
    if (size && cnt > SIZE_MAX / size) return after_failure(0);
    size_t old = p ? head_of(p)->size : 0, n = cnt * size;
    void *q = crt__aligned_offset_realloc(p, n, align, offset);
    if (q && n > old) memset((char *)q + old, 0, n - old);
    return q;
}

WINAPI void *crt__aligned_recalloc(void *p, size_t cnt, size_t size, size_t align)
{
    return crt__aligned_offset_recalloc(p, cnt, size, align, 0);
}

WINAPI HANDLE k32_GetProcessHeap(void);
WINAPI HANDLE crt__get_heap_handle(void) { return k32_GetProcessHeap(); }
WINAPI int crt__heapchk(void) { return -2; }        /* _HEAPOK */
WINAPI int crt__heapmin(void) { return 0; }
WINAPI int crt__heapset(unsigned fill) { return -2; }
WINAPI int crt__heapwalk(void *entry) { return -5; }       /* _HEAPEND */

/* ---- abort, assert, terminate ---- */

typedef void(WINAPI *sig_fn)(int);
#define W_SIG_DFL ((sig_fn)0)
#define W_SIG_IGN ((sig_fn)1)
#define W_SIG_ERR ((sig_fn)-1)
#define W_SIGINT 2
#define W_SIGILL 4
#define W_SIGFPE 8
#define W_SIGSEGV 11
#define W_SIGTERM 15
#define W_SIGBREAK 21
#define W_SIGABRT 22
#define W_SIGABRT_COMPAT 6

static sig_fn handlers[23];
static pthread_mutex_t sig_lock = PTHREAD_MUTEX_INITIALIZER;

WINAPI int crt_raise(int sig);

WINAPI _Noreturn void crt_abort(void)
{
    if (handlers[W_SIGABRT] != W_SIG_DFL) crt_raise(W_SIGABRT);
    if (abort_behavior & 1)
        say("\n프로그램이 abort()를 불러서 끝났습니다.\n", "\nabort() has been called\n");
    k32_ExitProcess(3);
}

static void assert_fail(const char *msg, const char *file, unsigned line)
{
    char *m;
    if (asprintf(&m, crt_korean() ? "단정 실패: %s, 파일 %s, %u번째 줄\n" : "Assertion failed: %s, file %s, line %u\n",
                 msg, file, line) >= 0) {
        crt_flush_all();
        if (write(2, m, strlen(m)) < 0) {
        }
        free(m);
    }
    crt_abort();
}

WINAPI void crt__assert(const char *msg, const char *file, unsigned line)
{
    assert_fail(msg ? msg : "", file ? file : "", line);
}

WINAPI void crt__wassert(const WCHAR *msg, const WCHAR *file, unsigned line)
{
    char *m = msg ? crt_utf8_dup(msg) : strdup(""), *f = file ? crt_utf8_dup(file) : strdup("");
    assert_fail(m, f, line);
}

typedef void(WINAPI *term_fn)(void);
static term_fn terminate_fn, unexpected_fn;

WINAPI term_fn crt_set_terminate(term_fn f)
{
    term_fn old = terminate_fn;
    terminate_fn = f;
    return old;
}
WINAPI term_fn crt__get_terminate(void) { return terminate_fn; }
WINAPI term_fn crt_set_unexpected(term_fn f)
{
    term_fn old = unexpected_fn;
    unexpected_fn = f;
    return old;
}
WINAPI term_fn crt__get_unexpected(void) { return unexpected_fn; }

WINAPI _Noreturn void crt_terminate(void)
{
    if (terminate_fn) terminate_fn();
    crt_abort();
}

WINAPI _Noreturn void crt_unexpected(void)
{
    if (unexpected_fn) unexpected_fn();
    crt_terminate();
}

static term_fn purecall_fn;
WINAPI term_fn crt__set_purecall_handler(term_fn f)
{
    term_fn old = purecall_fn;
    purecall_fn = f;
    return old;
}
WINAPI term_fn crt__get_purecall_handler(void) { return purecall_fn; }

WINAPI int crt__purecall(void)
{
    if (purecall_fn) purecall_fn();
    say("\n순수 가상 함수가 불렸습니다 (R6025).\n", "\nR6025 - pure virtual function call\n");
    crt_abort();
}

/* vcruntime's record of the exception being handled */
static __thread void *cur_exception, *cur_context;
static __thread int processing_throw;
WINAPI void **crt___current_exception(void) { return &cur_exception; }
WINAPI void **crt___current_exception_context(void) { return &cur_context; }
WINAPI int *crt___processing_throw(void) { return &processing_throw; }

/* ---- signals ---- */

static int sig_index(int sig)
{
    if (sig == W_SIGABRT_COMPAT) sig = W_SIGABRT;
    switch (sig) {
    case W_SIGINT: case W_SIGILL: case W_SIGFPE: case W_SIGSEGV: case W_SIGTERM: case W_SIGBREAK: case W_SIGABRT:
        return sig;
    }
    return -1;
}

typedef BOOL(WINAPI *ctrl_fn)(DWORD);
WINAPI BOOL k32_SetConsoleCtrlHandler(ctrl_fn fn, BOOL add);

/* Ctrl+C and Ctrl+Break reach a program's signal handler the way ucrt
 * does it: through a console control handler, on its own thread */
static WINAPI BOOL ctrl_to_signal(DWORD type)
{
    int sig = type == 0 ? W_SIGINT : type == 1 ? W_SIGBREAK : 0;
    if (!sig) return FALSE;
    pthread_mutex_lock(&sig_lock);
    sig_fn h = handlers[sig];
    if (h != W_SIG_DFL && h != W_SIG_IGN) handlers[sig] = W_SIG_DFL;
    pthread_mutex_unlock(&sig_lock);
    if (h == W_SIG_DFL) return FALSE;
    if (h != W_SIG_IGN) h(sig);
    return TRUE;
}

WINAPI sig_fn crt_signal(int sig, sig_fn fn)
{
    int i = sig_index(sig);
    if (i < 0 || fn == (sig_fn)2 || fn == (sig_fn)3 || fn == (sig_fn)4) {
        crt_inval(W_EINVAL);
        return W_SIG_ERR;
    }
    static int ctrl_installed;
    if ((i == W_SIGINT || i == W_SIGBREAK) && fn != W_SIG_DFL &&
        !__atomic_exchange_n(&ctrl_installed, 1, __ATOMIC_SEQ_CST))
        k32_SetConsoleCtrlHandler(ctrl_to_signal, TRUE);
    pthread_mutex_lock(&sig_lock);
    sig_fn old = handlers[i];
    handlers[i] = fn;
    pthread_mutex_unlock(&sig_lock);
    return old;
}

static __thread int fpecode;
static __thread void *pxcptinfoptrs;
WINAPI int *crt___fpecode(void) { return &fpecode; }
WINAPI void **crt___pxcptinfoptrs(void) { return &pxcptinfoptrs; }

typedef void(WINAPI *fpe_fn)(int, int);

WINAPI int crt_raise(int sig)
{
    int i = sig_index(sig);
    if (i < 0) return crt_inval(W_EINVAL), -1;
    pthread_mutex_lock(&sig_lock);
    sig_fn h = handlers[i];
    if (h != W_SIG_IGN && h != W_SIG_DFL) handlers[i] = W_SIG_DFL;
    pthread_mutex_unlock(&sig_lock);
    if (h == W_SIG_IGN) return 0;
    if (h == W_SIG_DFL) {
        if (i == W_SIGABRT && (abort_behavior & 1))
            say("\n프로그램이 abort()를 불러서 끝났습니다.\n", "\nabort() has been called\n");
        k32_ExitProcess(3);
    }
    if (i == W_SIGFPE) ((fpe_fn)(void (*)(void))h)(sig, fpecode ? fpecode : 0x8c);     /* _FPE_EXPLICITGEN */
    else h(sig);
    return 0;
}

/* The filter around main(): an exception the program set a signal
 * handler for goes to that handler.  1: run the program's __except
 * block; 0: keep looking; -1: carry on where it happened. */
struct exc_rec {
    DWORD code;
};
struct exc_ptrs {
    struct exc_rec *rec;
    void *ctx;
};

WINAPI int crt__XcptFilter(DWORD code, struct exc_ptrs *ep)
{
    int sig = 0, fpe = 0;
    switch (code) {
    case 0xC0000005: sig = W_SIGSEGV; break;
    case 0xC000001D: case 0xC0000096: sig = W_SIGILL; break;
    case 0xC000008D: fpe = 0x82; break;     /* denormal */
    case 0xC000008E: fpe = 0x83; break;     /* divide by zero */
    case 0xC000008F: fpe = 0x86; break;     /* inexact */
    case 0xC0000090: fpe = 0x81; break;     /* invalid */
    case 0xC0000091: fpe = 0x84; break;     /* overflow */
    case 0xC0000092: fpe = 0x8a; break;     /* stack check */
    case 0xC0000093: fpe = 0x85; break;     /* underflow */
    case 0xC0000094: case 0xC0000095: fpe = 0x8d; break;
    default: return 0;
    }
    if (fpe) sig = W_SIGFPE;
    pthread_mutex_lock(&sig_lock);
    sig_fn h = handlers[sig];
    if (h != W_SIG_DFL && h != W_SIG_IGN) handlers[sig] = W_SIG_DFL;
    pthread_mutex_unlock(&sig_lock);
    if (h == W_SIG_DFL) return 0;
    if (h == W_SIG_IGN) return -1;
    void *old_ptrs = pxcptinfoptrs;
    pxcptinfoptrs = ep;
    if (sig == W_SIGFPE) {
        int old = fpecode;
        fpecode = fpe;
        ((fpe_fn)(void (*)(void))h)(sig, fpe);
        fpecode = old;
    } else {
        h(sig);
    }
    pxcptinfoptrs = old_ptrs;
    return -1;
}

WINAPI int crt__seh_filter_exe(DWORD code, struct exc_ptrs *ep) { return crt__XcptFilter(code, ep); }
WINAPI int crt__seh_filter_dll(DWORD code, struct exc_ptrs *ep) { return 0; }

/* ---- threads ---- */

typedef void(WINAPI *thread_fn)(void *);
typedef unsigned(WINAPI *thread_fn_ex)(void *);

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD(WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);
WINAPI DWORD k32_ResumeThread(HANDLE h);
WINAPI _Noreturn void k32_ExitThread(DWORD code);

struct thread_start {
    thread_fn fn;
    void *arg;
    HANDLE self;
};

static __thread HANDLE own_handle;     /* _beginthread's, closed when the thread ends */

static _Noreturn void end_thread(DWORD code)
{
    if (own_handle) {
        k32_CloseHandle(own_handle);
        own_handle = NULL;
    }
    k32_ExitThread(code);
}

static WINAPI DWORD thread_start(void *p)
{
    struct thread_start t = *(struct thread_start *)p;
    free(p);
    own_handle = t.self;
    t.fn(t.arg);
    end_thread(0);
}

WINAPI uintptr_t crt__beginthread(thread_fn fn, unsigned stack, void *arg)
{
    if (!fn) return crt_inval(W_EINVAL), (uintptr_t)-1;
    struct thread_start *t = malloc(sizeof *t);
    if (!t) return werrno = W_EAGAIN, (uintptr_t)-1;
    t->fn = fn;
    t->arg = arg;
    HANDLE h = k32_CreateThread(NULL, stack, thread_start, t, 4 /* CREATE_SUSPENDED */, NULL);
    if (!h) {
        free(t);
        crt_dosmaperr(k32_GetLastError());
        return (uintptr_t)-1;
    }
    t->self = h;
    k32_ResumeThread(h);
    return (uintptr_t)h;
}

WINAPI uintptr_t crt__beginthreadex(void *sa, unsigned stack, thread_fn_ex fn, void *arg, unsigned flags,
                                    unsigned *tid)
{
    if (!fn) return crt_inval(W_EINVAL), 0;
    DWORD id;
    HANDLE h = k32_CreateThread(sa, stack, (DWORD(WINAPI *)(void *))fn, arg, flags, &id);
    if (!h) {
        crt_dosmaperr(k32_GetLastError());
        return 0;
    }
    if (tid) *tid = id;
    return (uintptr_t)h;
}

WINAPI _Noreturn void crt__endthread(void) { end_thread(0); }
WINAPI _Noreturn void crt__endthreadex(unsigned code) { k32_ExitThread(code); }

/* _lock and _unlock: msvcrt's numbered locks, which MinGW's startup code uses */
static pthread_mutex_t crt_locks[64];
static pthread_once_t locks_once = PTHREAD_ONCE_INIT;

static void locks_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    for (int i = 0; i < 64; i++) pthread_mutex_init(&crt_locks[i], &a);
}

WINAPI void crt__lock(int n)
{
    pthread_once(&locks_once, locks_init);
    pthread_mutex_lock(&crt_locks[n & 63]);
}

WINAPI void crt__unlock(int n)
{
    pthread_once(&locks_once, locks_init);
    pthread_mutex_unlock(&crt_locks[n & 63]);
}

WINAPI void crt__lock_locales(void) { crt__lock(12); }
WINAPI void crt__unlock_locales(void) { crt__unlock(12); }

/* ---- the locale: text is UTF-8 whatever's asked ---- */

static char locale_name[128] = "C";
static WCHAR wlocale_name[128] = {'C', 0};
static int thread_locale_mode = 2;

static const char *default_locale(void)
{
    return crt_korean() ? "Korean_Korea.utf8" : "English_United States.utf8";
}

WINAPI char *crt_setlocale(int cat, const char *name)
{
    if (cat < 0 || cat > 5) return crt_inval(W_EINVAL), NULL;
    if (!name) return locale_name;
    if (!*name) name = default_locale();
    snprintf(locale_name, sizeof locale_name, "%s", name);
    widen_into(locale_name, wlocale_name, 128);
    return locale_name;
}

WINAPI WCHAR *crt__wsetlocale(int cat, const WCHAR *name)
{
    char *n = name ? crt_utf8_dup(name) : NULL;
    char *r = crt_setlocale(cat, n);
    free(n);
    return r ? wlocale_name : NULL;
}

/* Windows' struct lconv, with its wide members */
struct w_lconv {
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol, *mon_decimal_point,
        *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space,
        p_sign_posn, n_sign_posn;
    WCHAR *w_decimal_point, *w_thousands_sep, *w_int_curr_symbol, *w_currency_symbol, *w_mon_decimal_point,
        *w_mon_thousands_sep, *w_positive_sign, *w_negative_sign;
};

static WCHAR w_dot[] = {'.', 0}, w_empty[] = {0};
static struct w_lconv c_lconv = {
    ".", "", "", "", "", "", "", "", "", "", 127, 127, 127, 127, 127, 127, 127, 127,
    w_dot, w_empty, w_empty, w_empty, w_empty, w_empty, w_empty, w_empty,
};

WINAPI struct w_lconv *crt_localeconv(void) { return &c_lconv; }

WINAPI int crt__configthreadlocale(int mode)
{
    int old = thread_locale_mode;
    if (mode == 1 || mode == 2) thread_locale_mode = mode;
    else if (mode != 0 && mode != -1) return crt_inval(W_EINVAL), -1;
    return old;
}

/* a locale object: one shape for every locale */
static struct {
    void *locinfo, *mbcinfo;
} the_locale;

WINAPI void *crt__get_current_locale(void) { return &the_locale; }
WINAPI void *crt__create_locale(int cat, const char *name) { return &the_locale; }
WINAPI void *crt__wcreate_locale(int cat, const WCHAR *name) { return &the_locale; }
WINAPI void crt__free_locale(void *l) { }
WINAPI unsigned crt____lc_codepage_func(void) { return 65001; }
W64_DATA unsigned crt___lc_codepage = 65001;
W64_DATA unsigned crt___lc_collate_cp = 65001;
static unsigned lc_handles[6];
static WCHAR *lc_names[6];
WINAPI unsigned *crt____lc_handle_func(void) { return lc_handles; }
WINAPI WCHAR **crt____lc_locale_name_func(void) { return lc_names; }
WINAPI unsigned crt____lc_collate_cp_func(void) { return 65001; }
WINAPI int crt__getmbcp(void);

/* ---- system() ---- */

WINAPI int crt__getch(void);
WINAPI int crt_system(const char *cmd);

static int is_word(const char *s, const char *w)
{
    size_t n = strlen(w);
    return !strncasecmp(s, w, n) && (!s[n] || s[n] == ' ' || s[n] == '\t');
}

/* The commands Windows programs ask cmd.exe for most often are cmd.exe's
 * own; Ditto does them here, and gives anything else to its shell. */
static int builtin(const char *cmd, int *status)
{
    while (*cmd == ' ' || *cmd == '\t' || *cmd == '@') cmd++;
    const char *arg = cmd;
    while (*arg && *arg != ' ' && *arg != '\t') arg++;
    while (*arg == ' ' || *arg == '\t') arg++;
    struct crt_file *out = crt_stdstream(1);
    if (is_word(cmd, "cls")) {
        crt_flush_all();
        if (write(1, "\033[H\033[2J\033[3J", 11) < 0) {
        }
        *status = 0;
        return 1;
    }
    if (is_word(cmd, "pause")) {
        const char *m = crt_korean() ? "계속하려면 아무 키나 누르십시오 . . . " : "Press any key to continue . . . ";
        crt_lock_file(out);
        crt_fwrite_nolock(m, 1, strlen(m), out);
        crt_unlock_file(out);
        crt_flush_all();
        crt__getch();
        crt_lock_file(out);
        crt_fwrite_nolock("\n", 1, 1, out);
        crt_unlock_file(out);
        crt_flush_all();
        *status = 0;
        return 1;
    }
    if (is_word(cmd, "chcp")) {
        char m[80];
        snprintf(m, sizeof m, crt_korean() ? "활성 코드 페이지: 65001\n" : "Active code page: 65001\n");
        crt_lock_file(out);
        crt_fwrite_nolock(m, 1, strlen(m), out);
        crt_unlock_file(out);
        crt_flush_all();
        *status = 0;
        return 1;
    }
    if (is_word(cmd, "color") || is_word(cmd, "mode")) {
        *status = 0;
        return 1;
    }
    if (is_word(cmd, "title")) {
        crt_flush_all();
        char *t;
        if (asprintf(&t, "\033]0;%s\007", arg) >= 0) {
            if (write(1, t, strlen(t)) < 0) {
            }
            free(t);
        }
        *status = 0;
        return 1;
    }
    return 0;
}

WINAPI int crt_system(const char *cmd)
{
    if (!cmd) return 1;     /* there is a command processor */
    int status;
    if (builtin(cmd, &status)) return status;
    crt_flush_all();
    pid_t pid;
    char *argv[] = {"sh", "-c", (char *)cmd, NULL};
    int e = posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ);
    if (e) {
        crt_set_errno_unix(e);
        return -1;
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return crt_set_errno_unix(errno), -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

WINAPI int crt__wsystem(const WCHAR *cmd)
{
    if (!cmd) return 1;
    char *c = crt_utf8_dup(cmd);
    int r = crt_system(c);
    free(c);
    return r;
}

/* ---- _spawn and _exec ---- */

struct proc_info {
    HANDLE process, thread;
    DWORD pid, tid;
};

WINAPI BOOL k32_CreateProcessW(const WCHAR *app, WCHAR *cmd, void *psa, void *tsa, BOOL inherit, DWORD flags,
                               void *env, const WCHAR *dir, void *si, struct proc_info *pi);
WINAPI DWORD k32_WaitForSingleObject(HANDLE h, DWORD ms);
WINAPI BOOL k32_GetExitCodeProcess(HANDLE h, DWORD *code);

#define P_WAIT 0
#define P_NOWAIT 1
#define P_OVERLAY 2
#define P_NOWAITO 3
#define P_DETACH 4

/* Windows joins the arguments with spaces and quotes nothing */
static char *join_args(const char *const *argv)
{
    size_t n = 1;
    for (int i = 0; argv[i]; i++) n += strlen(argv[i]) + 1;
    char *s = malloc(n), *p = s;
    if (!s) return NULL;
    *p = 0;
    for (int i = 0; argv[i]; i++) {
        if (i) *p++ = ' ';
        p = stpcpy(p, argv[i]);
    }
    return s;
}

/* "NAME=v" strings -> a Windows environment block */
static WCHAR *env_block(const char *const *envp)
{
    size_t n = 1;
    for (int i = 0; envp[i]; i++) n += strlen(envp[i]) + 1;
    WCHAR *b = malloc(n * sizeof *b), *p = b;
    if (!b) return NULL;
    for (int i = 0; envp[i]; i++) {
        size_t k = utf8_to_utf16(envp[i], strlen(envp[i]), p, n - (p - b), NULL);
        p += k;
        *p++ = 0;
    }
    *p = 0;
    return b;
}

static int has_ext(const char *path)
{
    const char *base = path;
    for (const char *q = path; *q; q++)
        if (*q == '\\' || *q == '/') base = q + 1;
    return strchr(base, '.') != NULL;
}

static intptr_t spawn_any(int mode, const char *path, const char *const *argv, const char *const *envp, int search)
{
    if (!path || !argv || !argv[0]) return crt_inval(W_EINVAL), -1;
    if (mode < 0 || mode > P_DETACH) return crt_inval(W_EINVAL), -1;
    args();
    char *cmd = join_args(argv);
    WCHAR *wcmd = crt_wcsdup_utf8(cmd);
    WCHAR *env = envp ? env_block(envp) : NULL;
    WCHAR *app = NULL;
    /* without a search, the program is the path, with .com, .exe, .bat or .cmd tried after it */
    if (!search || strchr(path, '\\') || strchr(path, '/')) {
        static const char *const exts[] = {"", ".com", ".exe", ".bat", ".cmd"};
        for (size_t i = 0; i < 5; i++) {
            if (i && has_ext(path)) break;
            char *t;
            if (asprintf(&t, "%s%s", path, exts[i]) < 0) break;
            if (!crt__access(t, 0)) {
                app = crt_wcsdup_utf8(t);
                free(t);
                break;
            }
            free(t);
        }
        if (!app) {
            free(cmd);
            free(wcmd);
            free(env);
            werrno = W_ENOENT;
            return -1;
        }
    }
    crt_flush_all();
    struct {
        DWORD cb;
        char rest[100];
    } si = {104, {0}};
    struct proc_info pi;
    BOOL ok = k32_CreateProcessW(app, wcmd, NULL, NULL, TRUE, env ? 0x400 /* CREATE_UNICODE_ENVIRONMENT */ : 0,
                                 env, NULL, &si, &pi);
    DWORD err = k32_GetLastError();
    free(cmd);
    free(wcmd);
    free(env);
    free(app);
    if (!ok) {
        crt_dosmaperr(err);
        return -1;
    }
    k32_CloseHandle(pi.thread);
    DWORD code = 0;
    switch (mode) {
    case P_WAIT:
    case P_OVERLAY:
        k32_WaitForSingleObject(pi.process, 0xffffffff);
        k32_GetExitCodeProcess(pi.process, &code);
        k32_CloseHandle(pi.process);
        if (mode == P_OVERLAY) crt_exit(code);
        return (int)code;
    case P_DETACH:
    case P_NOWAITO:
        k32_CloseHandle(pi.process);
        return 0;
    default:
        return (intptr_t)pi.process;
    }
}

/* the l forms: the arguments are listed in the call, ending with NULL */
#define MAX_LARGS 256

static const char **gather(const char *a0, char **ap, int with_env, const char *const **envp)
{
    const char **v = malloc(MAX_LARGS * sizeof *v);
    int n = 0;
    v[n++] = a0;
    while (n < MAX_LARGS - 1) {
        const char *a = VA_PTR(ap);
        if (!a) break;
        v[n++] = a;
    }
    v[n] = NULL;
    if (with_env) *envp = VA_PTR(ap);
    return v;
}

static WCHAR **wgather(const WCHAR *a0, char **ap, int with_env, const WCHAR *const **envp)
{
    WCHAR **v = malloc(MAX_LARGS * sizeof *v);
    int n = 0;
    v[n++] = (WCHAR *)a0;
    while (n < MAX_LARGS - 1) {
        WCHAR *a = VA_PTR(ap);
        if (!a) break;
        v[n++] = a;
    }
    v[n] = NULL;
    if (with_env) *envp = VA_PTR(ap);
    return v;
}

static char **narrow_list(const WCHAR *const *w)
{
    if (!w) return NULL;
    int n = 0;
    while (w[n]) n++;
    char **v = calloc(n + 1, sizeof *v);
    for (int i = 0; i < n; i++) v[i] = crt_utf8_dup(w[i]);
    return v;
}

static void free_list(char **v)
{
    if (!v) return;
    for (int i = 0; v[i]; i++) free(v[i]);
    free(v);
}

static intptr_t wspawn_any(int mode, const WCHAR *path, const WCHAR *const *argv, const WCHAR *const *envp,
                           int search)
{
    if (!path || !argv) return crt_inval(W_EINVAL), -1;
    char *p = crt_utf8_dup(path), **a = narrow_list(argv), **e = narrow_list(envp);
    intptr_t r = spawn_any(mode, p, (const char *const *)a, (const char *const *)e, search);
    free(p);
    free_list(a);
    free_list(e);
    return r;
}

WINAPI intptr_t crt__spawnv(int m, const char *p, const char *const *a) { return spawn_any(m, p, a, NULL, 0); }
WINAPI intptr_t crt__spawnve(int m, const char *p, const char *const *a, const char *const *e) { return spawn_any(m, p, a, e, 0); }
WINAPI intptr_t crt__spawnvp(int m, const char *p, const char *const *a) { return spawn_any(m, p, a, NULL, 1); }
WINAPI intptr_t crt__spawnvpe(int m, const char *p, const char *const *a, const char *const *e) { return spawn_any(m, p, a, e, 1); }
WINAPI intptr_t crt__wspawnv(int m, const WCHAR *p, const WCHAR *const *a) { return wspawn_any(m, p, a, NULL, 0); }
WINAPI intptr_t crt__wspawnve(int m, const WCHAR *p, const WCHAR *const *a, const WCHAR *const *e) { return wspawn_any(m, p, a, e, 0); }
WINAPI intptr_t crt__wspawnvp(int m, const WCHAR *p, const WCHAR *const *a) { return wspawn_any(m, p, a, NULL, 1); }
WINAPI intptr_t crt__wspawnvpe(int m, const WCHAR *p, const WCHAR *const *a, const WCHAR *const *e) { return wspawn_any(m, p, a, e, 1); }
WINAPI intptr_t crt__execv(const char *p, const char *const *a) { return spawn_any(P_OVERLAY, p, a, NULL, 0); }
WINAPI intptr_t crt__execve(const char *p, const char *const *a, const char *const *e) { return spawn_any(P_OVERLAY, p, a, e, 0); }
WINAPI intptr_t crt__execvp(const char *p, const char *const *a) { return spawn_any(P_OVERLAY, p, a, NULL, 1); }
WINAPI intptr_t crt__execvpe(const char *p, const char *const *a, const char *const *e) { return spawn_any(P_OVERLAY, p, a, e, 1); }
WINAPI intptr_t crt__wexecv(const WCHAR *p, const WCHAR *const *a) { return wspawn_any(P_OVERLAY, p, a, NULL, 0); }
WINAPI intptr_t crt__wexecve(const WCHAR *p, const WCHAR *const *a, const WCHAR *const *e) { return wspawn_any(P_OVERLAY, p, a, e, 0); }
WINAPI intptr_t crt__wexecvp(const WCHAR *p, const WCHAR *const *a) { return wspawn_any(P_OVERLAY, p, a, NULL, 1); }
WINAPI intptr_t crt__wexecvpe(const WCHAR *p, const WCHAR *const *a, const WCHAR *const *e) { return wspawn_any(P_OVERLAY, p, a, e, 1); }

#define SPAWN_L(name, mode, search, env)                                       \
    WINAPI intptr_t name(int m, const char *p, const char *a0, ...)            \
    {                                                                          \
        MS_VA_START(ap, a0);                                                   \
        const char *const *e = NULL;                                           \
        const char **v = gather(a0, &ap, env, &e);                             \
        MS_VA_END(ap);                                                         \
        intptr_t r = spawn_any(m, p, v, e, search);                            \
        free(v);                                                               \
        return r;                                                              \
    }
#define EXEC_L(name, search, env)                                              \
    WINAPI intptr_t name(const char *p, const char *a0, ...)                   \
    {                                                                          \
        MS_VA_START(ap, a0);                                                   \
        const char *const *e = NULL;                                           \
        const char **v = gather(a0, &ap, env, &e);                             \
        MS_VA_END(ap);                                                         \
        intptr_t r = spawn_any(P_OVERLAY, p, v, e, search);                    \
        free(v);                                                               \
        return r;                                                              \
    }
#define WSPAWN_L(name, search, env)                                            \
    WINAPI intptr_t name(int m, const WCHAR *p, const WCHAR *a0, ...)          \
    {                                                                          \
        MS_VA_START(ap, a0);                                                   \
        const WCHAR *const *e = NULL;                                          \
        WCHAR **v = wgather(a0, &ap, env, &e);                                 \
        MS_VA_END(ap);                                                         \
        intptr_t r = wspawn_any(m, p, (const WCHAR *const *)v, e, search);     \
        free(v);                                                               \
        return r;                                                              \
    }
#define WEXEC_L(name, search, env)                                             \
    WINAPI intptr_t name(const WCHAR *p, const WCHAR *a0, ...)                 \
    {                                                                          \
        MS_VA_START(ap, a0);                                                   \
        const WCHAR *const *e = NULL;                                          \
        WCHAR **v = wgather(a0, &ap, env, &e);                                 \
        MS_VA_END(ap);                                                         \
        intptr_t r = wspawn_any(P_OVERLAY, p, (const WCHAR *const *)v, e, search); \
        free(v);                                                               \
        return r;                                                              \
    }

SPAWN_L(crt__spawnl, 0, 0, 0)
SPAWN_L(crt__spawnle, 0, 0, 1)
SPAWN_L(crt__spawnlp, 0, 1, 0)
SPAWN_L(crt__spawnlpe, 0, 1, 1)
EXEC_L(crt__execl, 0, 0)
EXEC_L(crt__execle, 0, 1)
EXEC_L(crt__execlp, 1, 0)
EXEC_L(crt__execlpe, 1, 1)
WSPAWN_L(crt__wspawnl, 0, 0)
WSPAWN_L(crt__wspawnle, 0, 1)
WSPAWN_L(crt__wspawnlp, 1, 0)
WSPAWN_L(crt__wspawnlpe, 1, 1)
WEXEC_L(crt__wexecl, 0, 0)
WEXEC_L(crt__wexecle, 0, 1)
WEXEC_L(crt__wexeclp, 1, 0)
WEXEC_L(crt__wexeclpe, 1, 1)

WINAPI intptr_t crt__cwait(int *status, intptr_t h, int action)
{
    if (k32_WaitForSingleObject((HANDLE)h, 0xffffffff) != 0) {
        crt_dosmaperr(k32_GetLastError());
        return -1;
    }
    DWORD code = 0;
    k32_GetExitCodeProcess((HANDLE)h, &code);
    if (status) *status = (int)code;
    k32_CloseHandle((HANDLE)h);
    return h;
}

/* ---- setjmp and longjmp ---- */

/* _setjmp(buf, frame): Windows' _JUMP_BUFFER.  A non-zero frame asks
 * longjmp to unwind the stack properly, running __finally blocks and
 * C++ destructors on the way, as Windows does. */
__asm__(".text\n"
        ".globl crt__setjmp\n"
        ".globl crt__setjmpex\n"
        "crt__setjmp:\n"
        "crt__setjmpex:\n"
        ".globl vcr___intrinsic_setjmp\n"
        ".globl vcr___intrinsic_setjmpex\n"
        "vcr___intrinsic_setjmp:\n"
        "vcr___intrinsic_setjmpex:\n"
        ".globl crt___intrinsic_setjmpex\n"  /* api-ms-win-crt-private's */
        "crt___intrinsic_setjmpex:\n"
        "    mov %rdx, 0(%rcx)\n"
        "    mov %rbx, 8(%rcx)\n"
        "    lea 8(%rsp), %rax\n"
        "    mov %rax, 16(%rcx)\n"
        "    mov %rbp, 24(%rcx)\n"
        "    mov %rsi, 32(%rcx)\n"
        "    mov %rdi, 40(%rcx)\n"
        "    mov %r12, 48(%rcx)\n"
        "    mov %r13, 56(%rcx)\n"
        "    mov %r14, 64(%rcx)\n"
        "    mov %r15, 72(%rcx)\n"
        "    mov (%rsp), %rax\n"
        "    mov %rax, 80(%rcx)\n"
        "    stmxcsr 88(%rcx)\n"
        "    fnstcw 92(%rcx)\n"
        "    movdqu %xmm6, 96(%rcx)\n"
        "    movdqu %xmm7, 112(%rcx)\n"
        "    movdqu %xmm8, 128(%rcx)\n"
        "    movdqu %xmm9, 144(%rcx)\n"
        "    movdqu %xmm10, 160(%rcx)\n"
        "    movdqu %xmm11, 176(%rcx)\n"
        "    movdqu %xmm12, 192(%rcx)\n"
        "    movdqu %xmm13, 208(%rcx)\n"
        "    movdqu %xmm14, 224(%rcx)\n"
        "    movdqu %xmm15, 240(%rcx)\n"
        "    xor %eax, %eax\n"
        "    ret\n"
        /* crt_jump(buf, val), System V: back to where setjmp was called */
        ".globl crt_jump\n"
        "crt_jump:\n"
        "    mov %rsi, %rax\n"
        "    mov 8(%rdi), %rbx\n"
        "    mov 24(%rdi), %rbp\n"
        "    mov 32(%rdi), %rsi\n"
        "    mov 48(%rdi), %r12\n"
        "    mov 56(%rdi), %r13\n"
        "    mov 64(%rdi), %r14\n"
        "    mov 72(%rdi), %r15\n"
        "    ldmxcsr 88(%rdi)\n"
        "    fnclex\n"
        "    fldcw 92(%rdi)\n"
        "    movdqu 96(%rdi), %xmm6\n"
        "    movdqu 112(%rdi), %xmm7\n"
        "    movdqu 128(%rdi), %xmm8\n"
        "    movdqu 144(%rdi), %xmm9\n"
        "    movdqu 160(%rdi), %xmm10\n"
        "    movdqu 176(%rdi), %xmm11\n"
        "    movdqu 192(%rdi), %xmm12\n"
        "    movdqu 208(%rdi), %xmm13\n"
        "    movdqu 224(%rdi), %xmm14\n"
        "    movdqu 240(%rdi), %xmm15\n"
        "    mov 16(%rdi), %rsp\n"
        "    mov 80(%rdi), %rdx\n"
        "    mov 40(%rdi), %rdi\n"
        "    jmp *%rdx\n");

_Noreturn void crt_jump(void *buf, int64_t val);

struct w_exc_record {
    DWORD code, flags;
    void *record, *address;
    DWORD nparams, pad;
    ULONG_PTR info[15];
};

WINAPI void nt_RtlUnwind(void *frame, void *ip, struct w_exc_record *rec, void *retval);

WINAPI _Noreturn void crt_longjmp(uint64_t *buf, int val)
{
    if (!val) val = 1;
    if (buf[0]) {
        struct w_exc_record rec = {0};
        rec.code = 0x80000026;      /* STATUS_LONGJUMP */
        rec.nparams = 1;
        rec.info[0] = (ULONG_PTR)buf;
        nt_RtlUnwind((void *)buf[0], (void *)buf[10], &rec, (void *)(intptr_t)val);
    }
    crt_jump(buf, val);
}

WINAPI int crt__setjmp(void *buf, void *frame);
