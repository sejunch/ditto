/*
 * proc.c: the process: its command line and environment, starting and
 * ending processes, modules and GetProcAddress, the clock, the system's
 * description, random numbers, code pages and string comparison, and
 * error messages.
 *
 * Code pages: Ditto speaks UTF-8, so the ANSI and OEM code pages are both
 * 65001 (UTF-8), as on a Windows set to "Use Unicode UTF-8 for worldwide
 * language support".  A program that converts with CP_ACP gets UTF-8.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

#include "w64.h"
#include "handle.h"
#include "xproc.h"

extern char **environ;
void w64_console_restore(void);

/* ---- the command line ---- */

static WCHAR *cmdline_w;
static char *cmdline_a;

/* Quote one argument the way CommandLineToArgvW reads it back. */
static void quote_arg(char **buf, size_t *len, size_t *cap, const char *a)
{
    size_t need = *len + strlen(a) * 2 + 4;
    if (need > *cap) {
        *cap = need * 2;
        *buf = realloc(*buf, *cap);
    }
    char *o = *buf + *len;
    if (*len) *o++ = ' ';
    int q = !*a || strpbrk(a, " \t\n\v\"") != NULL;
    if (q) *o++ = '"';
    for (const char *p = a;; p++) {
        size_t bs = 0;
        while (*p == '\\') {
            bs++;
            p++;
        }
        if (!*p) {
            /* backslashes before the closing quote are doubled */
            for (size_t i = 0; i < (q ? bs * 2 : bs); i++) *o++ = '\\';
            break;
        }
        if (*p == '"') {
            for (size_t i = 0; i < bs * 2 + 1; i++) *o++ = '\\';
            *o++ = '"';
        } else {
            for (size_t i = 0; i < bs; i++) *o++ = '\\';
            *o++ = *p;
        }
    }
    if (q) *o++ = '"';
    *o = 0;
    *len = o - *buf;
}

/* CommandLineToArgvW's rules, on UTF-8.  The first word is the program
 * name, which ends at the first space (or closing quote) with no
 * backslash rules. */
char **w64_split_cmdline(const char *s, int *argc_out)
{
    size_t cap = 8, n = 0;
    char **v = malloc(cap * sizeof *v);
    char *word = malloc(strlen(s) + 1);
    const char *p = s;
    /* the program name */
    size_t k = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') word[k++] = *p++;
        if (*p) p++;
    } else {
        while (*p && *p != ' ' && *p != '\t') word[k++] = *p++;
    }
    word[k] = 0;
    v[n++] = strdup(word);
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        k = 0;
        int inq = 0;
        while (*p && (inq || (*p != ' ' && *p != '\t'))) {
            size_t bs = 0;
            while (*p == '\\') {
                bs++;
                p++;
            }
            if (*p == '"') {
                for (size_t i = 0; i < bs / 2; i++) word[k++] = '\\';
                if (bs % 2) {
                    word[k++] = '"';
                    p++;
                } else if (inq && p[1] == '"') {
                    word[k++] = '"';        /* "" inside quotes */
                    p += 2;
                } else {
                    inq = !inq;
                    p++;
                }
            } else {
                for (size_t i = 0; i < bs; i++) word[k++] = '\\';
                if (*p && (inq || (*p != ' ' && *p != '\t'))) word[k++] = *p++;
            }
        }
        word[k] = 0;
        if (n + 2 > cap) v = realloc(v, (cap *= 2) * sizeof *v);
        v[n++] = strdup(word);
    }
    v[n] = NULL;
    free(word);
    *argc_out = n;
    return v;
}

WINAPI WCHAR *k32_GetCommandLineW(void)
{
    return cmdline_w;
}

WINAPI char *k32_GetCommandLineA(void)
{
    return cmdline_a;
}

WINAPI WCHAR **shell32_CommandLineToArgvW(const WCHAR *line, int *argc)
{
    char *u = w2u(line, -1);
    int n;
    char **v = w64_split_cmdline(u, &n);
    free(u);
    /* one block: the pointers, then the strings */
    size_t total = (n + 1) * sizeof(WCHAR *);
    WCHAR **ws = malloc((n + 1) * sizeof *ws);
    size_t *lens = malloc(n * sizeof *lens);
    for (int i = 0; i < n; i++) {
        ws[i] = u2w(v[i], -1, &lens[i]);
        total += (lens[i] + 1) * 2;
    }
    WCHAR **out = malloc(total);
    WCHAR *s = (WCHAR *)(out + n + 1);
    for (int i = 0; i < n; i++) {
        out[i] = s;
        memcpy(s, ws[i], (lens[i] + 1) * 2);
        s += lens[i] + 1;
        free(ws[i]);
        free(v[i]);
    }
    out[n] = NULL;
    free(ws);
    free(lens);
    free(v);
    *argc = n;
    return out;
}

/* ---- the environment: Windows names are case-insensitive ---- */

static char **env_find(const char *name)
{
    size_t n = strlen(name);
    for (char **e = environ; *e; e++)
        if (!strncasecmp(*e, name, n) && (*e)[n] == '=') return e;
    return NULL;
}

static const char *env_get(const char *name)
{
    char **e = env_find(name);
    return e ? *e + strlen(name) + 1 : NULL;
}

static void env_set(const char *name, const char *val)
{
    char **e;
    while ((e = env_find(name))) {
        char *eq = strchr(*e, '=');
        char *old = strndup(*e, eq - *e);
        unsetenv(old);
        free(old);
    }
    if (val) setenv(name, val, 1);
}

const char *w64_env_get(const char *name) { return env_get(name); }
void w64_env_set(const char *name, const char *val) { env_set(name, val); }

/* "/bin:/usr/bin" -> "C:\bin;C:\usr\bin", and back */
static char *path_list_to_win(const char *s)
{
    size_t cap = strlen(s) * 2 + 16, len = 0;
    char *out = malloc(cap);
    out[0] = 0;
    char *copy = strdup(s), *save = NULL;
    for (char *t = strtok_r(copy, ":", &save); t; t = strtok_r(NULL, ":", &save)) {
        char *w = unix_to_win(t);
        size_t wl = strlen(w);
        if (len + wl + 2 > cap) out = realloc(out, cap = (len + wl + 2) * 2);
        if (len) out[len++] = ';';
        memcpy(out + len, w, wl + 1);
        len += wl;
        free(w);
    }
    free(copy);
    return out;
}

static char *path_list_to_unix(const char *s)
{
    size_t cap = strlen(s) * 2 + 16, len = 0;
    char *out = malloc(cap);
    out[0] = 0;
    char *copy = strdup(s), *save = NULL;
    for (char *t = strtok_r(copy, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
        char *u = win_to_unix(t);
        size_t ul = strlen(u);
        if (len + ul + 2 > cap) out = realloc(out, cap = (len + ul + 2) * 2);
        if (len) out[len++] = ':';
        memcpy(out + len, u, ul + 1);
        len += ul;
        free(u);
    }
    free(copy);
    return out;
}

static int looks_unix_path_list(const char *s)
{
    return s[0] == '/' && !strchr(s, ';');
}

/* What a Windows program expects to find in its environment. */
static void env_windows(void)
{
    const char *p = env_get("PATH");
    if (p && looks_unix_path_list(p)) {
        char *w = path_list_to_win(p);
        env_set("PATH", w);
        free(w);
    }
    const char *home = getenv("HOME");
    if (!home) home = "/";
    char *whome = unix_to_win(home);
    char buf[4200];
    if (!env_get("USERPROFILE")) env_set("USERPROFILE", whome);
    if (!env_get("HOMEDRIVE")) env_set("HOMEDRIVE", "C:");
    if (!env_get("HOMEPATH")) env_set("HOMEPATH", whome + 2);
    if (!env_get("APPDATA")) {
        snprintf(buf, sizeof buf, "%s\\AppData\\Roaming", whome);
        env_set("APPDATA", buf);
    }
    if (!env_get("LOCALAPPDATA")) {
        snprintf(buf, sizeof buf, "%s\\AppData\\Local", whome);
        env_set("LOCALAPPDATA", buf);
    }
    free(whome);
    const char *tmp = getenv("TMPDIR");
    char *wtmp = unix_to_win(tmp ? tmp : "/tmp");
    if (!env_get("TEMP")) env_set("TEMP", wtmp);
    if (!env_get("TMP")) env_set("TMP", wtmp);
    free(wtmp);
    if (!env_get("SystemRoot")) env_set("SystemRoot", "C:\\Windows");
    if (!env_get("windir")) env_set("windir", "C:\\Windows");
    if (!env_get("SystemDrive")) env_set("SystemDrive", "C:");
    if (!env_get("OS")) env_set("OS", "Windows_NT");
    if (!env_get("PATHEXT")) env_set("PATHEXT", ".COM;.EXE;.BAT;.CMD");
    if (!env_get("ComSpec")) env_set("ComSpec", "C:\\bin\\sh");
    if (!env_get("PROCESSOR_ARCHITECTURE")) env_set("PROCESSOR_ARCHITECTURE", "AMD64");
    if (!env_get("NUMBER_OF_PROCESSORS")) {
        snprintf(buf, sizeof buf, "%ld", sysconf(_SC_NPROCESSORS_ONLN));
        env_set("NUMBER_OF_PROCESSORS", buf);
    }
    const char *user = getenv("USER");
    if (!env_get("USERNAME")) env_set("USERNAME", user ? user : "user");
    if (!env_get("COMPUTERNAME") && gethostname(buf, 256) == 0) {
        for (char *c = buf; *c; c++) *c = toupper((unsigned char)*c);
        env_set("COMPUTERNAME", buf);
    }
}

WINAPI DWORD k32_GetEnvironmentVariableW(const WCHAR *name, WCHAR *buf, DWORD cap)
{
    char *n = w2u(name, -1);
    const char *v = env_get(n);
    free(n);
    if (!v) {
        set_error(ERROR_ENVVAR_NOT_FOUND);
        return 0;
    }
    size_t len;
    WCHAR *w = u2w(v, -1, &len);
    if (len + 1 > cap) {
        free(w);
        return len + 1;
    }
    memcpy(buf, w, (len + 1) * 2);
    free(w);
    set_error(0);
    return len;
}

WINAPI DWORD k32_GetEnvironmentVariableA(const char *name, char *buf, DWORD cap)
{
    const char *v = env_get(name);
    if (!v) {
        set_error(ERROR_ENVVAR_NOT_FOUND);
        return 0;
    }
    size_t len = strlen(v);
    if (len + 1 > cap) return len + 1;
    memcpy(buf, v, len + 1);
    return len;
}

WINAPI BOOL k32_SetEnvironmentVariableW(const WCHAR *name, const WCHAR *val)
{
    char *n = w2u(name, -1);
    if (!*n || strchr(n, '=')) {
        free(n);
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char *v = val ? w2u(val, -1) : NULL;
    env_set(n, v);
    free(n);
    free(v);
    return TRUE;
}

WINAPI BOOL k32_SetEnvironmentVariableA(const char *name, const char *val)
{
    if (!*name || strchr(name, '=')) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    env_set(name, val);
    return TRUE;
}

/* "NAME=value\0NAME=value\0\0", in one block the caller gives back */
WINAPI WCHAR *k32_GetEnvironmentStringsW(void)
{
    size_t total = 1;
    for (char **e = environ; *e; e++) total += utf8_to_utf16(*e, strlen(*e), NULL, 0, NULL) + 1;
    WCHAR *out = malloc(total * 2), *o = out;
    for (char **e = environ; *e; e++) {
        size_t n = utf8_to_utf16(*e, strlen(*e), o, total, NULL);
        o[n] = 0;
        o += n + 1;
    }
    *o = 0;
    return out;
}

WINAPI char *k32_GetEnvironmentStringsA(void)
{
    size_t total = 1;
    for (char **e = environ; *e; e++) total += strlen(*e) + 1;
    char *out = malloc(total), *o = out;
    for (char **e = environ; *e; e++) o = stpcpy(o, *e) + 1;
    *o = 0;
    return out;
}

WINAPI BOOL k32_FreeEnvironmentStringsW(void *p)
{
    free(p);
    return TRUE;
}

WINAPI DWORD k32_ExpandEnvironmentStringsW(const WCHAR *src, WCHAR *dst, DWORD cap)
{
    char *s = w2u(src, -1);
    size_t olen = 0, ocap = strlen(s) + 64;
    char *o = malloc(ocap);
    for (char *p = s; *p;) {
        char *end;
        const char *v = NULL;
        size_t vlen = 1;
        if (*p == '%' && (end = strchr(p + 1, '%')) && end > p + 1) {
            *end = 0;
            v = env_get(p + 1);
            *end = '%';
            if (v) {
                vlen = strlen(v);
                p = end + 1;
            } else {
                v = p;
                vlen = end + 1 - p;
                p = end + 1;
            }
        } else {
            v = p++;
        }
        if (olen + vlen + 1 > ocap) o = realloc(o, ocap = (olen + vlen + 1) * 2);
        memcpy(o + olen, v, vlen);
        olen += vlen;
    }
    o[olen] = 0;
    size_t wl;
    WCHAR *w = u2w(o, -1, &wl);
    if (dst && cap >= wl + 1) memcpy(dst, w, (wl + 1) * 2);
    free(w);
    free(o);
    free(s);
    return wl + 1;
}

/* ---- starting up ---- */

static char *self_exe;

/* RTL_USER_PROCESS_PARAMETERS, which PEB->ProcessParameters points at.
 * Programs read it directly: the Rust standard library looks at its
 * flags and standard handles, and some C runtimes take the command line
 * and the current directory from it.  The layout is the x64 one. */
struct ustr {
    uint16_t len, max;      /* in bytes */
    uint32_t pad;
    WCHAR *buf;
};

struct process_parameters {
    uint32_t max_len, len;                  /* 0x00 */
    uint32_t flags, debug_flags;            /* 0x08 */
    HANDLE console;                         /* 0x10 */
    uint32_t console_flags, pad0;           /* 0x18 */
    HANDLE std_in, std_out, std_err;        /* 0x20 */
    struct ustr cur_dir;                    /* 0x38 */
    HANDLE cur_dir_handle;                  /* 0x48 */
    struct ustr dll_path;                   /* 0x50 */
    struct ustr image_path;                 /* 0x60 */
    struct ustr command_line;               /* 0x70 */
    WCHAR *environment;                     /* 0x80 */
    uint32_t x, y, xsize, ysize, xchars, ychars, fill, window_flags;  /* 0x88 */
    uint32_t show_window, pad1;             /* 0xa8 */
    struct ustr window_title;               /* 0xb0 */
    struct ustr desktop;                    /* 0xc0 */
    struct ustr shell_info;                 /* 0xd0 */
    struct ustr runtime_data;               /* 0xe0 */
    uint8_t dlcurrent_directory[0x3f0 - 0xf0];
    uint64_t environment_size;              /* 0x3f0 */
    uint64_t environment_version;           /* 0x3f8 */
    uint8_t rest[0x440 - 0x400];
};
_Static_assert(offsetof(struct process_parameters, environment) == 0x80, "RTL_USER_PROCESS_PARAMETERS layout");
_Static_assert(offsetof(struct process_parameters, environment_size) == 0x3f0, "RTL_USER_PROCESS_PARAMETERS layout");

static void set_ustr(struct ustr *u, WCHAR *s)
{
    size_t n = s ? wlen(s) : 0;
    if (n > 32766) n = 32766;
    u->buf = s;
    u->len = n * 2;
    u->max = s ? n * 2 + 2 : 0;
}

WINAPI DWORD k32_GetCurrentDirectoryW(DWORD cap, WCHAR *buf);
WINAPI WCHAR *k32_GetEnvironmentStringsW(void);
WINAPI HANDLE k32_GetProcessHeap(void);

static void make_process_parameters(const char *exe)
{
    struct process_parameters *p = calloc(1, sizeof *p);
    if (!p) w64_die("프로세스 매개변수에 쓸 메모리가 없습니다", "no memory for the process parameters");
    p->max_len = p->len = sizeof *p;
    p->flags = 1;               /* RTL_USER_PROC_PARAMS_NORMALIZED */
    p->std_in = h_std(0);
    p->std_out = h_std(1);
    p->std_err = h_std(2);
    WCHAR *cd = calloc(32768, sizeof *cd);
    if (cd) {
        DWORD n = k32_GetCurrentDirectoryW(32767, cd);
        /* the current directory ends in a backslash here */
        if (n && n < 32766 && cd[n - 1] != '\\') cd[n] = '\\', cd[n + 1] = 0;
    }
    set_ustr(&p->cur_dir, cd);
    char *wexe = unix_to_win(exe);
    size_t wl;
    set_ustr(&p->image_path, wexe ? u2w(wexe, -1, &wl) : NULL);
    free(wexe);
    set_ustr(&p->command_line, cmdline_w);
    WCHAR *env = k32_GetEnvironmentStringsW();
    p->environment = env;
    if (env) {
        const WCHAR *e = env;
        while (*e) e += wlen(e) + 1;
        p->environment_size = (e + 1 - env) * sizeof(WCHAR);
    }
    w64_peb.process_parameters = p;
    w64_peb.process_heap = k32_GetProcessHeap();
}

void w64_init_process(int argc, char **argv, const char *exe)
{
    self_exe = strdup(exe);
    env_windows();
    /* the command line: the program as a Windows path, then the arguments */
    size_t len = 0, cap = 256;
    char *buf = malloc(cap);
    buf[0] = 0;
    char *wexe = unix_to_win(exe);
    /* a program started by a Windows program keeps the name it was
     * started with; WINRUN_ARGV0 carries it */
    const char *a0 = getenv("WINRUN_ARGV0");
    quote_arg(&buf, &len, &cap, a0 ? a0 : wexe);
    free(wexe);
    if (a0) unsetenv("WINRUN_ARGV0");
    const char *raw = getenv("WINRUN_CMDLINE");
    if (raw) {
        /* the exact command line a Windows parent asked for */
        free(buf);
        buf = strdup(raw);
        unsetenv("WINRUN_CMDLINE");
    } else {
        for (int i = 1; i < argc; i++) quote_arg(&buf, &len, &cap, argv[i]);
    }
    cmdline_a = buf;
    size_t wl;
    cmdline_w = u2w(buf, -1, &wl);
    make_process_parameters(exe);
}

struct startupinfo {
    DWORD cb;
    WCHAR *reserved, *desktop, *title;
    DWORD x, y, xsize, ysize, xchars, ychars, fill, flags;
    WORD show, reserved2_size;
    BYTE *reserved2;
    HANDLE in, out, err;
};

WINAPI void k32_GetStartupInfoW(struct startupinfo *si)
{
    memset(si, 0, sizeof *si);
    si->cb = sizeof *si;
    si->flags = 0x100;      /* STARTF_USESTDHANDLES */
    si->in = h_std(0);
    si->out = h_std(1);
    si->err = h_std(2);
}

WINAPI void k32_GetStartupInfoA(struct startupinfo *si)
{
    k32_GetStartupInfoW(si);
}

/* ---- ending ---- */

typedef void (WINAPI *atexit_fn)(void);

static _Noreturn void exit_now(UINT code)
{
    crt_flush_all();
    w64_console_restore();
    w64_xproc_exit();
    fflush(NULL);
    /* Windows' exit codes are 32 bits; Ditto's are 8 */
    _exit(code > 255 ? (code & 0xff ? code & 0xff : 1) : code);
}

/* the DLLs hear of it (DLL_PROCESS_DETACH), then the process ends */
WINAPI _Noreturn void k32_ExitProcess(UINT code)
{
    w64_process_detach();
    exit_now(code);
}

/* ---- other processes ---- */

struct proc {
    struct wobj o;
    pid_t pid;
    int done;
    DWORD code;
    int foreign;        /* opened with OpenProcess: not our child, so not ours to wait for */
};

/* Has the child ended?  (called under sync.c's lock, or alone) */
int w64_proc_done(void *obj)
{
    struct proc *p = obj;
    if (!p) return 0;
    if (p->done) return 1;
    if (p->foreign) {
        /* gone, or a zombie its parent hasn't collected */
        char path[48], buf[256];
        snprintf(path, sizeof path, "/proc/%d/stat", (int)p->pid);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return p->done = 1;
        ssize_t n = read(fd, buf, sizeof buf - 1);
        close(fd);
        if (n > 0) {
            buf[n] = 0;
            char *r = strrchr(buf, ')');
            if (r && r[1] == ' ' && r[2] == 'Z') return p->done = 1;
        }
        return 0;
    }
    int st;
    pid_t r = waitpid(p->pid, &st, WNOHANG);
    if (r == p->pid) {
        p->done = 1;
        p->code = WIFEXITED(st) ? WEXITSTATUS(st) : 0xC000013Au;   /* killed: as if by Ctrl+C */
        if (WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV) p->code = STATUS_ACCESS_VIOLATION;
        return 1;
    }
    if (r < 0 && errno == ECHILD) {
        p->done = 1;
        return 1;
    }
    return 0;
}

WINAPI HANDLE k32_GetCurrentProcess(void)
{
    return PSEUDO_PROCESS;
}

WINAPI DWORD k32_GetCurrentProcessId(void)
{
    return getpid();
}

WINAPI DWORD k32_GetProcessId(HANDLE h)
{
    if (h == PSEUDO_PROCESS) return getpid();
    struct proc *p = h_obj(h, H_PROCESS);
    return p ? (DWORD)p->pid : 0;
}

/* The program file a process runs, as Ditto knows it: a Windows program
 * is run by winrun, whose first argument that isn't an option is the
 * program. */
static char *process_image(DWORD pid)
{
    char path[64], buf[4096];
    if (pid == (DWORD)getpid()) return strdup(w64_image.path);
    snprintf(path, sizeof path, "/proc/%u/exe", pid);
    ssize_t n = readlink(path, buf, sizeof buf - 1);
    if (n <= 0) return NULL;
    buf[n] = 0;
    const char *b = strrchr(buf, '/');
    if (strcmp(b ? b + 1 : buf, "winrun")) return strdup(buf);
    snprintf(path, sizeof path, "/proc/%u/cmdline", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return NULL;
    buf[n] = 0;
    for (char *a = buf + strlen(buf) + 1; a < buf + n; a += strlen(a) + 1) {
        if (a[0] == '-') continue;
        char *r = realpath(a, NULL);
        return r ? r : strdup(a);
    }
    return NULL;
}

#define PROCESS_NAME_NATIVE 1

WINAPI BOOL k32_QueryFullProcessImageNameW(HANDLE h, DWORD flags, WCHAR *buf, DWORD *size)
{
    DWORD pid = k32_GetProcessId(h);
    char *u = pid ? process_image(pid) : NULL;
    if (!u) {
        set_error(pid ? ERROR_ACCESS_DENIED : ERROR_INVALID_HANDLE);
        return FALSE;
    }
    char *win = unix_to_win(u);
    free(u);
    if (!win) return fail_errno();
    char *name = win;
    char *native = NULL;
    if ((flags & PROCESS_NAME_NATIVE) && win[0] && win[1] == ':') {
        if (asprintf(&native, "\\Device\\HarddiskVolume1%s", win + 2) < 0) native = NULL;
        if (native) name = native;
    }
    size_t n;
    WCHAR *w = u2w(name, -1, &n);
    free(win);
    free(native);
    if (!w) return fail_errno();
    if (n + 1 > *size) {
        free(w);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, w, (n + 1) * 2);
    *size = (DWORD)n;
    free(w);
    return TRUE;
}

WINAPI BOOL k32_QueryFullProcessImageNameA(HANDLE h, DWORD flags, char *buf, DWORD *size)
{
    WCHAR w[1024];
    DWORD n = 1024;
    if (!k32_QueryFullProcessImageNameW(h, flags, w, &n)) return FALSE;
    char *u = w2u(w, n);
    if (!u) return fail_errno();
    size_t l = strlen(u);
    if (l + 1 > *size) {
        free(u);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, u, l + 1);
    *size = (DWORD)l;
    free(u);
    return TRUE;
}

#define STILL_ACTIVE 259

WINAPI BOOL k32_GetExitCodeProcess(HANDLE h, DWORD *code)
{
    if (h == PSEUDO_PROCESS) {
        *code = STILL_ACTIVE;
        return TRUE;
    }
    struct proc *p = h_obj(h, H_PROCESS);
    if (!p) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    *code = w64_proc_done(p) ? p->code : STILL_ACTIVE;
    return TRUE;
}

WINAPI BOOL k32_TerminateProcess(HANDLE h, UINT code)
{
    if (h == PSEUDO_PROCESS) exit_now(code);       /* no DLL_PROCESS_DETACH, as on Windows */
    struct proc *p = h_obj(h, H_PROCESS);
    if (!p) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (!w64_proc_done(p)) {
        kill(p->pid, SIGKILL);
        int st;
        waitpid(p->pid, &st, 0);
        p->done = 1;
        p->code = code;
    }
    return TRUE;
}

/* Is the file a Windows program? */
static int is_pe(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char mz[2];
    int r = read(fd, mz, 2) == 2 && mz[0] == 'M' && mz[1] == 'Z';
    close(fd);
    return r;
}

static int runnable(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && (is_pe(p) || access(p, X_OK) == 0);
}

/* Find a program the way CreateProcess does: as given, then with .exe,
 * and, for a bare name, in the program's directory, the current one,
 * the system directory and PATH. */
static char *find_program(const char *win)
{
    char *u = win_to_unix(win);
    int bare = !strpbrk(win, "\\/:");
    char cand[4200];
    const char *exts[] = {"", ".exe", ".EXE", NULL};
    /* "python3.exe" finds Ditto's own python3 when there's no .exe of
     * that name: Windows programs name every program with .exe */
    size_t ul = strlen(u);
    char *stem = ul > 4 && !strcasecmp(u + ul - 4, ".exe") ? strndup(u, ul - 4) : NULL;
    if (!bare) {
        char *found = NULL;
        for (int i = 0; exts[i] && !found; i++) {
            snprintf(cand, sizeof cand, "%s%s", u, exts[i]);
            if (runnable(cand)) found = strdup(cand);
        }
        if (!found && stem && runnable(stem)) found = strdup(stem);
        free(stem);
        free(u);
        return found;
    }
    /* the directories to look in */
    char *dirs = malloc(8192);
    char *me = strdup(self_exe), *slash = strrchr(me, '/');
    if (slash) *slash = 0;
    snprintf(dirs, 8192, "%s:.:/bin:", slash ? me : ".");
    free(me);
    const char *path = env_get("PATH");
    if (path) {
        char *up = looks_unix_path_list(path) ? strdup(path) : path_list_to_unix(path);
        strncat(dirs, up, 8192 - strlen(dirs) - 1);
        free(up);
    }
    char *save = NULL;
    char *found = NULL;
    for (char *d = strtok_r(dirs, ":", &save); d && !found; d = strtok_r(NULL, ":", &save)) {
        for (int i = 0; exts[i]; i++) {
            snprintf(cand, sizeof cand, "%s/%s%s", d, u, exts[i]);
            if (runnable(cand)) {
                found = strdup(cand);
                break;
            }
        }
        if (!found && stem) {
            snprintf(cand, sizeof cand, "%s/%s", d, stem);
            if (runnable(cand)) found = strdup(cand);
        }
    }
    free(dirs);
    free(stem);
    free(u);
    return found;
}

struct proc_info {
    HANDLE process, thread;
    DWORD pid, tid;
};

#define CREATE_UNICODE_ENVIRONMENT 0x400
#define EXTENDED_STARTUPINFO_PRESENT 0x80000
#define PROC_THREAD_ATTRIBUTE_HANDLE_LIST 0x20002

/* our layout of a PROC_THREAD_ATTRIBUTE_LIST */
struct attr_list {
    DWORD count, used;
    struct {
        ULONG_PTR attr;
        void *val;
        SIZE_T size;
    } a[];
};

static pid_t getppid_of(pid_t pid)
{
    char path[48], buf[256];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    char *r = strrchr(buf, ')');
    return r && r[1] ? (pid_t)strtol(r + 4, NULL, 10) : -1;
}

static void proc_destroy(struct wobj *o)
{
    struct proc *p = (struct proc *)o;
    w64_proc_done(p);       /* reap it if it has ended */
    free(p);
}

/* "C:\\x", "c:/x", "\\\\?\\C:\\x": an absolute path with a drive */
static int win_abs_path(const char *a)
{
    if ((a[0] == '\\' || a[0] == '/') && (a[1] == '\\' || a[1] == '/') && a[2] == '?' && (a[3] == '\\' || a[3] == '/'))
        a += 4;
    return ((a[0] >= 'A' && a[0] <= 'Z') || (a[0] >= 'a' && a[0] <= 'z')) && a[1] == ':' &&
           (a[2] == '\\' || a[2] == '/');
}

WINAPI BOOL k32_CreateProcessW(const WCHAR *app, WCHAR *cmd, void *psa, void *tsa, BOOL inherit, DWORD flags,
                               void *env, const WCHAR *dir, struct startupinfo *si, struct proc_info *pi)
{
    char *ucmd = cmd ? w2u(cmd, -1) : NULL;
    char *uapp = app ? w2u(app, -1) : NULL;
    int argc;
    char **argv = w64_split_cmdline(ucmd ? ucmd : uapp ? uapp : "", &argc);
    char *prog = find_program(uapp ? uapp : argv[0]);
    if (!prog) {
        set_error(ERROR_FILE_NOT_FOUND);
        free(ucmd);
        free(uapp);
        for (int i = 0; i < argc; i++) free(argv[i]);
        free(argv);
        return FALSE;
    }
    char *udir = dir ? wwin_to_unix(dir) : NULL;
    /* the child's environment */
    char **envp = NULL;
    if (env) {
        size_t n = 0, cap = 32;
        envp = malloc(cap * sizeof *envp);
        if (flags & CREATE_UNICODE_ENVIRONMENT) {
            for (const WCHAR *w = env; *w; w += wlen(w) + 1) {
                if (n + 2 > cap) envp = realloc(envp, (cap *= 2) * sizeof *envp);
                envp[n++] = w2u(w, -1);
            }
        } else {
            for (const char *a = env; *a; a += strlen(a) + 1) {
                if (n + 2 > cap) envp = realloc(envp, (cap *= 2) * sizeof *envp);
                envp[n++] = strdup(a);
            }
        }
        envp[n] = NULL;
    }
    int pe = is_pe(prog);
    int fds[3] = {-1, -1, -1};
    if (si && (si->flags & 0x100)) {
        HANDLE hs[3] = {si->in, si->out, si->err};
        for (int i = 0; i < 3; i++) fds[i] = hs[i] ? h_fd(hs[i]) : -1;
    }
    /* The handles the child inherits: with bInheritHandles, the inheritable
     * ones, or those of PROC_THREAD_ATTRIBUTE_HANDLE_LIST.  A Windows child
     * gets them under the same values (xproc.c). */
    struct xp_inh *inh = NULL;
    int ninh = 0;
    char *inh_buf = NULL, std_buf[64] = "";
    if (inherit && pe) {
        const HANDLE *only = NULL;
        int nonly = 0;
        if ((flags & EXTENDED_STARTUPINFO_PRESENT) && si) {
            struct attr_list *al = *(struct attr_list **)((uint8_t *)si + 104);
            for (DWORD i = 0; al && i < al->used; i++) {
                if (al->a[i].attr == PROC_THREAD_ATTRIBUTE_HANDLE_LIST) {
                    only = al->a[i].val;
                    nonly = (int)(al->a[i].size / sizeof(HANDLE));
                }
            }
        }
        ninh = xp_inherit_prepare(only, nonly, &inh);
        inh_buf = malloc(64 * (size_t)ninh + 16);
        if (si && (si->flags & 0x100)) {
            /* standard handles that are inherited keep their values */
            HANDLE hs[3] = {si->in, si->out, si->err};
            uintptr_t v[3] = {0, 0, 0};
            for (int i = 0; i < 3; i++)
                for (int k = 0; k < ninh; k++)
                    if (inh[k].h == hs[i]) v[i] = (uintptr_t)hs[i];
            if (v[0] || v[1] || v[2]) snprintf(std_buf, sizeof std_buf, "%lu,%lu,%lu", v[0], v[1], v[2]);
        }
    }
    int errpipe[2], gopipe[2] = {-1, -1};
    if (pipe2(errpipe, O_CLOEXEC) < 0) return fail_errno();
    if (ninh && pipe2(gopipe, O_CLOEXEC) < 0) gopipe[0] = gopipe[1] = -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(errpipe[0]);
        close(errpipe[1]);
        if (gopipe[0] >= 0) close(gopipe[0]), close(gopipe[1]);
        xp_inherit_free(inh, ninh);
        free(inh_buf);
        return fail_errno();
    }
    if (pid == 0) {
        close(errpipe[0]);
        if (gopipe[0] >= 0) {
            /* wait until the parent has entered us in the registry */
            char c;
            close(gopipe[1]);
            while (read(gopipe[0], &c, 1) < 0 && errno == EINTR)
                ;
        }
        if (ninh) xp_inherit_child(inh, ninh, inh_buf, 64 * (size_t)ninh + 16);
        /* the standard handles: dup the chosen ones to 0, 1 and 2 */
        int tmp[3];
        for (int i = 0; i < 3; i++) tmp[i] = fds[i] >= 0 ? fcntl(fds[i], F_DUPFD_CLOEXEC, 10) : -1;
        for (int i = 0; i < 3; i++) {
            if (tmp[i] >= 0) dup2(tmp[i], i);
            else if (si && (si->flags & 0x100)) {
                int nul = open("/dev/null", O_RDWR);
                if (nul >= 0 && nul != i) {
                    dup2(nul, i);
                    close(nul);
                }
            }
        }
        if (udir && chdir(udir) < 0) goto fail;
        if (envp) environ = envp;
        if (pe) {
            /* the Windows program sees exactly the command line asked for */
            setenv("WINRUN_CMDLINE", ucmd ? ucmd : uapp, 1);
            if (ninh) setenv("WINRUN_HANDLES", inh_buf, 1);
            if (std_buf[0]) setenv("WINRUN_STD", std_buf, 1);
            char *wn[argc + 4];
            wn[0] = "winrun";
            wn[1] = "--";
            wn[2] = prog;
            for (int i = 1; i < argc; i++) wn[i + 2] = argv[i];
            wn[argc + 2] = NULL;
            execv(w64_self, wn);
        } else {
            /* a Ditto program: PATH goes back to Ditto's form */
            const char *p = env_get("PATH");
            if (p && !looks_unix_path_list(p)) {
                char *u = path_list_to_unix(p);
                setenv("PATH", u, 1);
            }
            /* A Windows program names files with Windows paths; a Ditto
             * program wouldn't find C:\a\b, so a whole argument
             * that is an absolute Windows path is given in Ditto's form */
            for (int i = 1; i < argc; i++)
                if (win_abs_path(argv[i])) argv[i] = win_to_unix(argv[i]);
            argv[0] = prog;
            execv(prog, argv);
        }
    fail:;
        int e = errno;
        if (write(errpipe[1], &e, sizeof e) < 0) _exit(127);
        _exit(127);
    }
    close(errpipe[1]);
    if (gopipe[0] >= 0) {
        close(gopipe[0]);
        xp_inherit_parent(pid, inh, ninh);
        if (write(gopipe[1], "", 1) < 0) {
        }
        close(gopipe[1]);
    }
    int e = 0;
    ssize_t r = read(errpipe[0], &e, sizeof e);
    close(errpipe[0]);
    xp_inherit_free(inh, ninh);
    free(inh_buf);
    free(ucmd);
    free(uapp);
    free(udir);
    free(prog);
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    if (envp) {
        for (char **x = envp; *x; x++) free(*x);
        free(envp);
    }
    if (r == sizeof e) {
        int st;
        waitpid(pid, &st, 0);
        set_error(errno_to_win(e));
        return FALSE;
    }
    struct proc *p = calloc(1, sizeof *p);
    p->o.refs = 1;
    p->o.destroy = proc_destroy;
    p->pid = pid;
    HANDLE hp = h_new(H_PROCESS, p, -1);
    /* the thread handle: Ditto shows a process's first thread as the
     * process itself */
    void h_ref_obj(struct handle *e);
    struct handle *he = h_get(hp, H_PROCESS);
    h_ref_obj(he);
    HANDLE ht = h_new(H_PROCESS, p, -1);
    pi->process = hp;
    pi->thread = ht;
    pi->pid = pid;
    pi->tid = pid;
    return TRUE;
}

/* Another process by its id.  Ditto can wait for it, read its id and
 * end it; its exit code is known only for processes this one started. */
WINAPI HANDLE k32_OpenProcess(DWORD access, BOOL inherit, DWORD pid)
{
    if (!pid || (kill((pid_t)pid, 0) < 0 && errno == ESRCH)) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    struct wobj *o = w64_proc_import((pid_t)pid);
    if (!o) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    HANDLE h = h_new(H_PROCESS, o, -1);
    if (!h) proc_destroy(o);
    else if (inherit) h_get(h, H_FREE)->flags |= HF_INHERIT;
    return h;
}

pid_t w64_proc_pid(void *obj)
{
    return ((struct proc *)obj)->pid;
}

/* a process: opened by its id, or passed from another process */
struct wobj *w64_proc_import(pid_t pid)
{
    struct proc *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->o.refs = 1;
    p->o.destroy = proc_destroy;
    p->pid = pid;
    /* a child of ours can be waited for properly; anything else is watched in /proc */
    p->foreign = pid == getpid() || getppid_of(pid) != getpid();
    return &p->o;
}

WINAPI BOOL k32_CreateProcessA(const char *app, char *cmd, void *psa, void *tsa, BOOL inherit, DWORD flags,
                               void *env, const char *dir, struct startupinfo *si, struct proc_info *pi)
{
    size_t l;
    WCHAR *wa = app ? u2w(app, -1, &l) : NULL, *wc = cmd ? u2w(cmd, -1, &l) : NULL,
          *wd = dir ? u2w(dir, -1, &l) : NULL;
    BOOL r = k32_CreateProcessW(wa, wc, psa, tsa, inherit, flags, env, wd, si, pi);
    free(wa);
    free(wc);
    free(wd);
    return r;
}

/* The attribute lists CreateProcess takes with EXTENDED_STARTUPINFO.
 * PROC_THREAD_ATTRIBUTE_HANDLE_LIST is used (the handles the child
 * inherits); the others are kept and ignored. */
WINAPI BOOL k32_InitializeProcThreadAttributeList(void *list, DWORD count, DWORD flags, SIZE_T *size)
{
    SIZE_T need = sizeof(struct attr_list) + count * sizeof(((struct attr_list *)0)->a[0]);
    if (!list || *size < need) {
        *size = need;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memset(list, 0, need);
    ((struct attr_list *)list)->count = count;
    return TRUE;
}

WINAPI BOOL k32_UpdateProcThreadAttribute(void *list, DWORD flags, ULONG_PTR attr, void *val, SIZE_T size,
                                          void *prev, SIZE_T *ret)
{
    struct attr_list *al = list;
    if (!al) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD i = 0;
    while (i < al->used && al->a[i].attr != attr) i++;
    if (i == al->used) {
        if (al->used >= al->count) {
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        al->used++;
    }
    al->a[i].attr = attr;
    al->a[i].val = val;
    al->a[i].size = size;
    return TRUE;
}

WINAPI void k32_DeleteProcThreadAttributeList(void *list)
{
}

/* ---- modules ---- */

/* Each system DLL a program asks for by name gets a stand-in image: an
 * MZ and PE header, one section, and an export directory naming the
 * functions winrun has for that DLL, so code that reads a module's
 * headers or walks its exports itself finds something sensible.  Each
 * export's address is a jump in the image to winrun's function (an
 * export's address must be within the image's 4 GB). */
struct fake_module {
    char name[64];
    uint8_t *base;
    size_t size;
};
static struct fake_module fakes[64];
static int nfakes;
static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;

struct fake_exports {
    int n, cap;
    size_t names;               /* bytes of the names, NULs included */
    struct fake_export {
        const char *name;
        void *fn;
    } *e;
};

static void fake_add(void *ctx, const char *name, void *fn)
{
    struct fake_exports *x = ctx;
    if (x->n == x->cap) {
        int cap = x->cap ? x->cap * 2 : 256;
        struct fake_export *e = realloc(x->e, (size_t)cap * sizeof *e);
        if (!e) return;
        x->e = e;
        x->cap = cap;
    }
    char *copy = strdup(name);     /* the caller's name may be its own buffer */
    if (!copy) return;
    x->e[x->n++] = (struct fake_export){copy, fn};
    x->names += strlen(name) + 1;
}

static int fake_cmp(const void *a, const void *b)
{
    return strcmp(((const struct fake_export *)a)->name, ((const struct fake_export *)b)->name);
}

static HMODULE fake_module(const char *key)
{
    pthread_mutex_lock(&fake_lock);
    for (int i = 0; i < nfakes; i++) {
        if (!strcmp(fakes[i].name, key)) {
            pthread_mutex_unlock(&fake_lock);
            return fakes[i].base;
        }
    }
    if (nfakes == 64) {
        pthread_mutex_unlock(&fake_lock);
        return NULL;
    }
    struct fake_exports x = {0};
    w64_dll_exports(key, fake_add, &x);
    if (x.n) qsort(x.e, (size_t)x.n, sizeof *x.e, fake_cmp);
    /* the layout: headers, then at 0x1000 the export directory, its
     * three tables, the names, and the jumps */
    char dllname[72];
    snprintf(dllname, sizeof dllname, "%s.dll", key);
    size_t dir = 0x1000, funcs = dir + 40, names = funcs + 4 * (size_t)x.n, ords = names + 4 * (size_t)x.n;
    size_t strs = ords + 2 * (size_t)x.n, jumps = (strs + strlen(dllname) + 1 + x.names + 15) & ~(size_t)15;
    size_t size = (jumps + 16 * (size_t)x.n + 0xfff) & ~(size_t)0xfff;
    uint8_t *b = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED) {
        for (int i = 0; i < x.n; i++) free((char *)x.e[i].name);
        free(x.e);
        pthread_mutex_unlock(&fake_lock);
        return NULL;
    }
    b[0] = 'M';
    b[1] = 'Z';
    *(uint32_t *)(b + 0x3c) = 0x80;
    memcpy(b + 0x80, "PE\0\0", 4);
    *(uint16_t *)(b + 0x84) = 0x8664;           /* machine */
    *(uint16_t *)(b + 0x86) = 1;                /* one section */
    *(uint16_t *)(b + 0x94) = 240;              /* optional header size */
    *(uint16_t *)(b + 0x96) = 0x2022;           /* a DLL */
    uint8_t *opt = b + 0x98;
    *(uint16_t *)opt = 0x20b;                   /* PE32+ */
    *(uint32_t *)(opt + 20) = 0x1000;           /* base of code */
    *(uint64_t *)(opt + 24) = (uint64_t)b;      /* image base */
    *(uint32_t *)(opt + 32) = 0x1000;           /* section alignment */
    *(uint32_t *)(opt + 36) = 0x1000;           /* file alignment */
    *(uint16_t *)(opt + 40) = 10;               /* OS version 10.0 */
    *(uint16_t *)(opt + 48) = 10;               /* subsystem version 10.0 */
    *(uint32_t *)(opt + 56) = (uint32_t)size;   /* size of image */
    *(uint32_t *)(opt + 60) = 0x1000;           /* size of headers */
    *(uint16_t *)(opt + 68) = 3;                /* console subsystem, as ntdll's */
    *(uint32_t *)(opt + 108) = 16;              /* data directories */
    if (x.n) {
        *(uint32_t *)(opt + 112) = (uint32_t)dir;               /* the export directory */
        *(uint32_t *)(opt + 116) = (uint32_t)(jumps - dir);
    }
    uint8_t *sec = opt + 240;
    memcpy(sec, ".text", 5);
    *(uint32_t *)(sec + 8) = (uint32_t)(size - 0x1000);         /* virtual size */
    *(uint32_t *)(sec + 12) = 0x1000;                           /* virtual address */
    *(uint32_t *)(sec + 16) = (uint32_t)(size - 0x1000);        /* raw size */
    *(uint32_t *)(sec + 20) = 0x1000;                           /* raw pointer */
    *(uint32_t *)(sec + 36) = 0x60000020;                       /* code, readable, executable */
    if (x.n) {
        uint8_t *d = b + dir;
        size_t s = strs;
        memcpy(b + s, dllname, strlen(dllname) + 1);
        *(uint32_t *)(d + 12) = (uint32_t)s;                    /* the DLL's name */
        s += strlen(dllname) + 1;
        *(uint32_t *)(d + 16) = 1;                              /* ordinal base */
        *(uint32_t *)(d + 20) = (uint32_t)x.n;                  /* functions */
        *(uint32_t *)(d + 24) = (uint32_t)x.n;                  /* names */
        *(uint32_t *)(d + 28) = (uint32_t)funcs;
        *(uint32_t *)(d + 32) = (uint32_t)names;
        *(uint32_t *)(d + 36) = (uint32_t)ords;
        for (int i = 0; i < x.n; i++) {
            size_t l = strlen(x.e[i].name) + 1;
            memcpy(b + s, x.e[i].name, l);
            ((uint32_t *)(b + names))[i] = (uint32_t)s;
            s += l;
            ((uint16_t *)(b + ords))[i] = (uint16_t)i;
            uint8_t *j = b + jumps + 16 * (size_t)i;
            /* jmp [rip+0]; the address */
            j[0] = 0xff;
            j[1] = 0x25;
            memset(j + 2, 0, 4);
            uint64_t to = (uint64_t)x.e[i].fn;
            memcpy(j + 6, &to, 8);
            ((uint32_t *)(b + funcs))[i] = (uint32_t)(jumps + 16 * (size_t)i);
        }
    }
    for (int i = 0; i < x.n; i++) free((char *)x.e[i].name);
    free(x.e);
    snprintf(fakes[nfakes].name, sizeof fakes[nfakes].name, "%s", key);
    fakes[nfakes].base = b;
    fakes[nfakes++].size = size;
    pthread_mutex_unlock(&fake_lock);
    return b;
}

static const char *fake_name(HMODULE m)
{
    for (int i = 0; i < nfakes; i++)
        if (fakes[i].base == m) return fakes[i].name;
    return NULL;
}

/* a module already loaded: one of Ditto's system DLLs, the program
 * itself or a DLL it brought (by file name; "x" is "x.dll") */
static HMODULE module_by_name(const char *name)
{
    char key[64];
    w64_dll_base(name, key, sizeof key);
    if (w64_known_dll(key)) return fake_module(key);
    struct pe_image *im = w64_module_by_key(key);
    if (!im && !strchr(key, '.')) {
        char k2[72];
        snprintf(k2, sizeof k2, "%s.exe", key);
        im = w64_module_by_key(k2);
    }
    if (im && !im->failed) return im->base;
    set_error(ERROR_MOD_NOT_FOUND);
    return NULL;
}

/* the module an address is in, including Ditto's own code (as kernel32) */
HMODULE w64_module_of(const void *addr)
{
    struct pe_image *im = w64_module_at(addr);
    if (im) return im->base;
    for (int i = 0; i < nfakes; i++)
        if ((const uint8_t *)addr >= fakes[i].base && (const uint8_t *)addr < fakes[i].base + fakes[i].size) return fakes[i].base;
    extern char __executable_start[], etext[];
    if ((const char *)addr >= __executable_start && (const char *)addr < etext) return fake_module("kernel32");
    return NULL;
}

/* the system DLL a fake module stands for, or NULL */
const char *w64_fake_module_name(HMODULE m)
{
    return fake_name(m);
}

WINAPI HMODULE k32_GetModuleHandleA(const char *name)
{
    if (!name) return w64_image.base;
    return module_by_name(name);
}

WINAPI HMODULE k32_GetModuleHandleW(const WCHAR *name)
{
    if (!name) return w64_image.base;
    char *u = w2u(name, -1);
    HMODULE m = module_by_name(u);
    free(u);
    return m;
}

#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4

WINAPI BOOL k32_GetModuleHandleExW(DWORD flags, const WCHAR *name, HMODULE *out)
{
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
        *out = w64_module_of(name);
        if (*out) return TRUE;
        set_error(ERROR_MOD_NOT_FOUND);
        return FALSE;
    }
    *out = k32_GetModuleHandleW(name);
    return *out != NULL;
}

WINAPI BOOL k32_GetModuleHandleExA(DWORD flags, const char *name, HMODULE *out)
{
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) return k32_GetModuleHandleExW(flags, (const WCHAR *)name, out);
    *out = k32_GetModuleHandleA(name);
    return *out != NULL;
}

WINAPI HMODULE k32_LoadLibraryA(const char *name)
{
    if (!name) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    char key[64];
    w64_dll_base(name, key, sizeof key);
    if (w64_known_dll(key)) return fake_module(key);
    struct pe_image *im = w64_load_library(name);
    if (!im) {
        set_error(ERROR_MOD_NOT_FOUND);
        if (getenv("WINRUN_VERBOSE")) fprintf(stderr, "winrun: LoadLibrary(%s): %s\n", name, w64_load_error());
        return NULL;
    }
    return im->base;
}

WINAPI HMODULE k32_LoadLibraryW(const WCHAR *name)
{
    char *u = w2u(name, -1);
    HMODULE m = k32_LoadLibraryA(u);
    free(u);
    return m;
}

WINAPI HMODULE k32_LoadLibraryExW(const WCHAR *name, HANDLE file, DWORD flags)
{
    return k32_LoadLibraryW(name);
}

WINAPI HMODULE k32_LoadLibraryExA(const char *name, HANDLE file, DWORD flags)
{
    return k32_LoadLibraryA(name);
}

int w64_dll_dir(int slot, const char *upath);   /* module.c */

WINAPI BOOL k32_SetDllDirectoryW(const WCHAR *path)
{
    if (!path || !*path) return w64_dll_dir(0, NULL);
    char *u = wwin_to_unix(path);
    BOOL r = u && w64_dll_dir(0, u);
    free(u);
    return r;
}

WINAPI BOOL k32_SetDllDirectoryA(const char *path)
{
    if (!path || !*path) return w64_dll_dir(0, NULL);
    char *u = win_to_unix(path);
    BOOL r = u && w64_dll_dir(0, u);
    free(u);
    return r;
}

/* LOAD_LIBRARY_SEARCH_* for later loads: the folders are searched in
 * winrun's one order whatever is asked */
WINAPI BOOL k32_SetDefaultDllDirectories(DWORD flags)
{
    return TRUE;
}

WINAPI void *k32_AddDllDirectory(const WCHAR *path)
{
    char *u = path ? wwin_to_unix(path) : NULL;
    int cookie = u ? w64_dll_dir(-1, u) : 0;
    free(u);
    if (!cookie) set_error(ERROR_INVALID_PARAMETER);
    return (void *)(uintptr_t)cookie;
}

WINAPI BOOL k32_RemoveDllDirectory(void *cookie)
{
    if (w64_dll_dir((int)(uintptr_t)cookie, NULL)) return TRUE;
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI BOOL k32_FreeLibrary(HMODULE m)
{
    struct pe_image *im = w64_module_at(m);
    if (im && im->base == m) return w64_free_library(im);
    if (fake_name(m)) return TRUE;
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}

WINAPI void *k32_GetProcAddress(HMODULE m, const char *name)
{
    struct pe_image *im = w64_module_at(m ? m : w64_image.base);
    if (im && im->base == (m ? m : w64_image.base)) {
        void *f = w64_module_export(im, name);
        if (!f) set_error(ERROR_PROC_NOT_FOUND);
        return f;
    }
    const char *dll = fake_name(m);
    if (!dll) {
        set_error(ERROR_PROC_NOT_FOUND);
        return NULL;
    }
    char num[16];
    if ((uintptr_t)name < 0x10000) {            /* by number */
        snprintf(num, sizeof num, "#%u", (unsigned)(uintptr_t)name);
        name = num;
    }
    void *f = w64_lookup(dll, name);
    if (!f) {
        /* the same function may be in another of the DLLs */
        static const char *also[] = {"kernel32", "kernelbase", "ntdll", NULL};
        for (int i = 0; also[i] && !f; i++)
            if (!strcmp(dll, "kernelbase") || !strncmp(dll, "api-ms-win-", 11)) f = w64_lookup(also[i], name);
    }
    if (!f) {
        set_error(ERROR_PROC_NOT_FOUND);
        if (getenv("WINRUN_VERBOSE")) fprintf(stderr, "winrun: GetProcAddress(%s, %s): not provided\n", dll, name);
    }
    return f;
}

WINAPI BOOL k32_DisableThreadLibraryCalls(HMODULE m)
{
    struct pe_image *im = w64_module_at(m);
    if (im && im->base == m) im->thread_calls = 0;
    return TRUE;
}

/* ---- the system ---- */

struct system_info {
    WORD arch, reserved;
    DWORD page_size;
    void *min_addr, *max_addr;
    uint64_t active_mask;
    DWORD ncpu, cpu_type, granularity;
    WORD level, revision;
};

WINAPI void k32_GetSystemInfo(struct system_info *si)
{
    memset(si, 0, sizeof *si);
    si->arch = 9;           /* AMD64 */
    si->page_size = 4096;
    si->min_addr = (void *)0x10000;
    si->max_addr = (void *)0x7FFFFFFEFFFFull;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    si->ncpu = n;
    si->active_mask = n == 64 ? ~0ull : (1ull << n) - 1;
    si->cpu_type = 8664;
    si->granularity = 65536;
    si->level = 6;
}

WINAPI void k32_GetNativeSystemInfo(struct system_info *si)
{
    k32_GetSystemInfo(si);
}

WINAPI DWORD k32_GetActiveProcessorCount(WORD group)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? n : 1;
}

WINAPI BOOL k32_GetProcessAffinityMask(HANDLE h, uint64_t *proc, uint64_t *sys)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    if (n > 63) n = 63;
    *proc = *sys = (1ull << n) - 1;
    return TRUE;
}

/* Kept to: the program runs on every processor (DXVK pins none, a few games do). */
WINAPI BOOL k32_SetProcessAffinityMask(HANDLE h, uint64_t mask)
{
    return mask != 0;
}

/* A number unique while the system runs (a LUID; DXVK names its adapter by one). */
WINAPI BOOL advapi32_AllocateLocallyUniqueId(uint64_t *luid)
{
    static uint64_t next = 0x1000;
    *luid = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
    return TRUE;
}

/* No driver takes requests from programs here. */
WINAPI BOOL k32_DeviceIoControl(HANDLE h, DWORD code, void *in, DWORD nin, void *out, DWORD nout, DWORD *got, void *ov)
{
    if (got) *got = 0;
    set_error(1);                       /* ERROR_INVALID_FUNCTION */
    return FALSE;
}

struct os_version {
    DWORD size, major, minor, build, platform;
    WCHAR csd[128];
};

WINAPI BOOL k32_GetVersionExW(struct os_version *v)
{
    v->major = 10;
    v->minor = 0;
    v->build = 19045;
    v->platform = 2;
    v->csd[0] = 0;
    if (v->size >= 284) {               /* OSVERSIONINFOEXW: service pack 0, a workstation */
        BYTE *x = (BYTE *)v + 276;
        memset(x, 0, 8);
        x[6] = 1;                       /* VER_NT_WORKSTATION */
    }
    return TRUE;
}

WINAPI BOOL k32_GetVersionExA(BYTE *v)
{
    /* OSVERSIONINFOA: five DWORDs and 128 chars; the Ex form adds 8 bytes */
    DWORD size;
    memcpy(&size, v, 4);
    if (size != 148 && size != 156) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    DWORD f[4] = {10, 0, 19045, 2};
    memcpy(v + 4, f, 16);
    memset(v + 20, 0, 128);
    if (size == 156) {
        memset(v + 148, 0, 8);
        v[154] = 1;
    }
    return TRUE;
}

WINAPI NTSTATUS nt_RtlGetVersion(struct os_version *v)
{
    k32_GetVersionExW(v);
    return 0;
}

WINAPI DWORD k32_GetVersion(void)
{
    return (19045u << 16) | 10;
}

WINAPI BOOL k32_IsWow64Process(HANDLE h, BOOL *wow)
{
    *wow = FALSE;
    return TRUE;
}

/* every process is x64 on an x64 machine (32-bit programs run as their own
 * x64 winrun, not under WoW64) */
WINAPI BOOL k32_IsWow64Process2(HANDLE h, WORD *machine, WORD *native)
{
    if (machine) *machine = 0;          /* IMAGE_FILE_MACHINE_UNKNOWN: not WoW64 */
    if (native) *native = 0x8664;       /* IMAGE_FILE_MACHINE_AMD64 */
    return TRUE;
}

static DWORD put_wstr(const char *s, WCHAR *buf, DWORD *size, DWORD err_short)
{
    size_t len;
    WCHAR *w = u2w(s, -1, &len);
    if (!buf || *size < len + 1) {
        *size = len + 1;
        free(w);
        set_error(err_short);
        return FALSE;
    }
    memcpy(buf, w, (len + 1) * 2);
    *size = len;
    free(w);
    return TRUE;
}

WINAPI BOOL k32_GetComputerNameExW(int format, WCHAR *buf, DWORD *size)
{
    char h[256];
    if (gethostname(h, sizeof h) < 0) strcpy(h, "ditto");
    h[sizeof h - 1] = 0;
    if (format == 0 || format == 3 || format == 5) {        /* NetBIOS names are upper case */
        char *dot = strchr(h, '.');
        if (dot) *dot = 0;
        for (char *c = h; *c; c++) *c = toupper((unsigned char)*c);
    }
    return put_wstr(h, buf, size, ERROR_MORE_DATA);
}

WINAPI BOOL k32_GetComputerNameW(WCHAR *buf, DWORD *size)
{
    return k32_GetComputerNameExW(0, buf, size);
}

WINAPI BOOL userenv_GetUserProfileDirectoryW(HANDLE token, WCHAR *buf, DWORD *size)
{
    const char *home = getenv("HOME");
    char *w = unix_to_win(home ? home : "/");
    DWORD want = *size;
    BOOL r = put_wstr(w, buf, size, ERROR_INSUFFICIENT_BUFFER);
    if (r) *size += 1;      /* this one counts the NUL */
    (void)want;
    free(w);
    return r;
}

WINAPI BOOL advapi32_GetUserNameW(WCHAR *buf, DWORD *size)
{
    const char *u = getenv("USER");
    BOOL r = put_wstr(u ? u : "user", buf, size, ERROR_INSUFFICIENT_BUFFER);
    if (r) *size += 1;
    return r;
}

/* secur32's GetUserNameEx.  A Ditto user is a local account, as on a
   Windows machine in no domain: the SAM form is COMPUTER\user and the
   display form the user name; the domain forms are not there. */
enum { NAME_SAM_COMPATIBLE = 2, NAME_DISPLAY = 3 };

static int user_name_ex(int format, char *out, size_t n)
{
    const char *u = getenv("USER");
    if (!u || !*u) u = "user";
    if (format == NAME_DISPLAY) {
        snprintf(out, n, "%s", u);
        return 1;
    }
    if (format == NAME_SAM_COMPATIBLE) {
        char h[256];
        if (gethostname(h, sizeof h) < 0) strcpy(h, "ditto");
        h[sizeof h - 1] = 0;
        char *dot = strchr(h, '.');
        if (dot) *dot = 0;
        for (char *c = h; *c; c++) *c = toupper((unsigned char)*c);
        snprintf(out, n, "%s\\%s", h, u);
        return 1;
    }
    set_error(1332);                                    /* ERROR_NONE_MAPPED */
    return 0;
}

WINAPI BOOL secur32_GetUserNameExW(int format, WCHAR *buf, DWORD *size)
{
    char name[600];
    if (!size) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!user_name_ex(format, name, sizeof name)) return FALSE;
    return put_wstr(name, buf, size, ERROR_MORE_DATA);
}

WINAPI BOOL secur32_GetUserNameExA(int format, char *buf, DWORD *size)
{
    char name[600];
    if (!size) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!user_name_ex(format, name, sizeof name)) return FALSE;
    size_t len = strlen(name);
    if (!buf || *size < len + 1) {
        *size = len + 1;
        set_error(ERROR_MORE_DATA);
        return FALSE;
    }
    memcpy(buf, name, len + 1);
    *size = len;
    return TRUE;
}

WINAPI BOOL advapi32_GetUserNameA(char *buf, DWORD *size)
{
    const char *u = getenv("USER");
    if (!u) u = "user";
    size_t len = strlen(u);
    if (!buf || *size < len + 1) {
        *size = len + 1;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, u, len + 1);
    *size = len + 1;
    return TRUE;
}


/* shell32: the folders programs keep their files in, from the
   environment winrun sets up (APPDATA and the rest) */
WINAPI LONG shell32_SHGetFolderPathA(HANDLE hwnd, int csidl, HANDLE token, DWORD flags, char *out)
{
    const char *v = NULL;
    switch (csidl & 0xff) {
    case 0x1a: v = env_get("APPDATA"); break;           /* CSIDL_APPDATA */
    case 0x1c: v = env_get("LOCALAPPDATA"); break;      /* CSIDL_LOCAL_APPDATA */
    case 0x05: case 0x28: v = env_get("USERPROFILE"); break;    /* Documents, profile */
    case 0x26: case 0x2a: v = "C:\\Program Files"; break;
    case 0x24: v = "C:\\Windows"; break;
    }
    if (!v) return (LONG)0x80070057;                    /* E_INVALIDARG */
    snprintf(out, 260, "%s", v);
    if (csidl & 0x8000) {                               /* CSIDL_FLAG_CREATE */
        char *u = win_to_unix(out);
        for (char *c = u + 1; *c; c++)
            if (*c == '/') { *c = 0; mkdir(u, 0755); *c = '/'; }
        mkdir(u, 0755);
        free(u);
    }
    return 0;
}

/* ShellExecute opens a document or web page with its program; Ditto has
   no file associations, so it says the file has no program (SE_ERR_NOASSOC) */
WINAPI HANDLE shell32_ShellExecuteA(HANDLE hwnd, const char *op, const char *file, const char *params, const char *dir, int show)
{
    return (HANDLE)(intptr_t)31;
}

WINAPI HANDLE shell32_ShellExecuteW(HANDLE hwnd, const WCHAR *op, const WCHAR *file, const WCHAR *params, const WCHAR *dir, int show)
{
    return (HANDLE)(intptr_t)31;
}

/* EnumProcesses: the process ids in /proc */
WINAPI BOOL k32_K32EnumProcesses(DWORD *ids, DWORD cb, DWORD *needed)
{
    DIR *d = opendir("/proc");
    DWORD n = 0, max = cb / sizeof(DWORD);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            char *end;
            long pid = strtol(e->d_name, &end, 10);
            if (*end || pid <= 0) continue;
            if (n < max) ids[n] = (DWORD)pid;
            n++;
        }
        closedir(d);
    } else if (max) {
        ids[0] = getpid();
        n = 1;
    }
    if (n > max) n = max;
    if (needed) *needed = n * sizeof(DWORD);
    return TRUE;
}

WINAPI BOOL psapi_EnumProcesses(DWORD *ids, DWORD cb, DWORD *needed)
{
    return k32_K32EnumProcesses(ids, cb, needed);
}

/* The service manager: Ditto runs no Windows services, so it opens and
   finds none (as on a Windows with the service not installed). */
#define SC_MANAGER_HANDLE ((HANDLE)(intptr_t)0x5c00)

WINAPI HANDLE advapi32_OpenSCManagerW(const WCHAR *machine, const WCHAR *db, DWORD access) { return SC_MANAGER_HANDLE; }
WINAPI HANDLE advapi32_OpenSCManagerA(const char *machine, const char *db, DWORD access) { return SC_MANAGER_HANDLE; }

WINAPI HANDLE advapi32_OpenServiceW(HANDLE scm, const WCHAR *name, DWORD access)
{
    set_error(scm == SC_MANAGER_HANDLE ? 1060 : 6);    /* ERROR_SERVICE_DOES_NOT_EXIST, ERROR_INVALID_HANDLE */
    return NULL;
}

WINAPI HANDLE advapi32_OpenServiceA(HANDLE scm, const char *name, DWORD access)
{
    return advapi32_OpenServiceW(scm, NULL, access);
}

WINAPI BOOL advapi32_CloseServiceHandle(HANDLE h) { return h == SC_MANAGER_HANDLE; }

WINAPI BOOL advapi32_QueryServiceStatus(HANDLE h, void *status)
{
    set_error(6);
    return FALSE;
}

/* there are no services, so no handle to one to control */
WINAPI BOOL advapi32_ControlService(HANDLE h, DWORD control, void *status)
{
    set_error(6);
    return FALSE;
}

/* ---- time ---- */

static uint64_t ft_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return unix_to_filetime(ts.tv_sec, ts.tv_nsec);
}

WINAPI void k32_GetSystemTimeAsFileTime(uint64_t *ft)
{
    *ft = ft_now();
}

WINAPI void k32_GetSystemTimePreciseAsFileTime(uint64_t *ft)
{
    *ft = ft_now();
}

struct systemtime {
    WORD year, month, dow, day, hour, minute, second, ms;
};

static void ft_to_st(uint64_t ft, struct systemtime *st)
{
    int64_t t = (int64_t)(ft - FILETIME_UNIX_DIFF) / 10000000;
    struct tm tm;
    gmtime_r((time_t *)&t, &tm);
    st->year = tm.tm_year + 1900;
    st->month = tm.tm_mon + 1;
    st->dow = tm.tm_wday;
    st->day = tm.tm_mday;
    st->hour = tm.tm_hour;
    st->minute = tm.tm_min;
    st->second = tm.tm_sec;
    st->ms = (ft / 10000) % 1000;
}

WINAPI void k32_GetSystemTime(struct systemtime *st)
{
    ft_to_st(ft_now(), st);
}

/* Ditto keeps time in UTC and has no time zones yet: local time is UTC */
WINAPI void k32_GetLocalTime(struct systemtime *st)
{
    ft_to_st(ft_now(), st);
}

WINAPI BOOL k32_FileTimeToSystemTime(const uint64_t *ft, struct systemtime *st)
{
    ft_to_st(*ft, st);
    return TRUE;
}

WINAPI BOOL k32_SystemTimeToFileTime(const struct systemtime *st, uint64_t *ft)
{
    struct tm tm = {0};
    tm.tm_year = st->year - 1900;
    tm.tm_mon = st->month - 1;
    tm.tm_mday = st->day;
    tm.tm_hour = st->hour;
    tm.tm_min = st->minute;
    tm.tm_sec = st->second;
    time_t t = timegm(&tm);
    *ft = unix_to_filetime(t, st->ms * 1000000L);
    return TRUE;
}

WINAPI BOOL k32_FileTimeToLocalFileTime(const uint64_t *in, uint64_t *out)
{
    *out = *in;
    return TRUE;
}

WINAPI BOOL k32_LocalFileTimeToFileTime(const uint64_t *in, uint64_t *out)
{
    *out = *in;
    return TRUE;
}

WINAPI BOOL k32_SystemTimeToTzSpecificLocalTime(void *tz, const struct systemtime *in, struct systemtime *out)
{
    *out = *in;
    return TRUE;
}

WINAPI DWORD k32_GetTimeZoneInformation(void *tzi)
{
    memset(tzi, 0, 172);
    return 0;       /* TIME_ZONE_ID_UNKNOWN: UTC */
}

WINAPI DWORD k32_GetDynamicTimeZoneInformation(void *tzi)
{
    memset(tzi, 0, 432);
    return 0;
}

static uint64_t mono_100ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 10000000ULL + ts.tv_nsec / 100;
}

WINAPI BOOL k32_QueryPerformanceCounter(int64_t *c)
{
    *c = mono_100ns();
    return TRUE;
}

WINAPI BOOL k32_QueryPerformanceFrequency(int64_t *f)
{
    *f = 10000000;
    return TRUE;
}

WINAPI uint64_t k32_GetTickCount64(void)
{
    return mono_100ns() / 10000;
}

WINAPI DWORD k32_GetTickCount(void)
{
    return (DWORD)(mono_100ns() / 10000);
}

WINAPI BOOL k32_QueryUnbiasedInterruptTime(uint64_t *t)
{
    *t = mono_100ns();
    return TRUE;
}

WINAPI void k32_QueryUnbiasedInterruptTimePrecise(uint64_t *t)
{
    *t = mono_100ns();
}

WINAPI void k32_QueryInterruptTime(uint64_t *t)
{
    *t = mono_100ns();
}

WINAPI void k32_QueryInterruptTimePrecise(uint64_t *t)
{
    *t = mono_100ns();
}

WINAPI BOOL k32_GetProcessTimes(HANDLE h, uint64_t *c, uint64_t *e, uint64_t *k, uint64_t *u)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    *c = *e = *k = 0;
    *u = (uint64_t)ts.tv_sec * 10000000ULL + ts.tv_nsec / 100;
    return TRUE;
}

/* ---- random numbers ---- */

static void fill_random(void *buf, size_t n)
{
    uint8_t *p = buf;
    while (n) {
        ssize_t r = getrandom(p, n, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
            if (fd < 0 || read(fd, p, n) != (ssize_t)n) w64_die("난수를 얻을 곳이 없습니다", "no source of random numbers");
            close(fd);
            return;
        }
        p += r;
        n -= r;
    }
}

WINAPI BOOL bcp_ProcessPrng(void *buf, SIZE_T n)
{
    fill_random(buf, n);
    return TRUE;
}

WINAPI BOOL advapi32_SystemFunction036(void *buf, ULONG n)
{
    fill_random(buf, n);
    return TRUE;
}

/* CryptoAPI, as far as programs use it to seed random numbers */
WINAPI BOOL advapi32_CryptAcquireContextA(ULONG_PTR *prov, const char *cont, const char *name, DWORD type, DWORD flags)
{
    *prov = 1;
    return TRUE;
}

WINAPI BOOL advapi32_CryptAcquireContextW(ULONG_PTR *prov, const WCHAR *cont, const WCHAR *name, DWORD type, DWORD flags)
{
    *prov = 1;
    return TRUE;
}

WINAPI BOOL advapi32_CryptGenRandom(ULONG_PTR prov, DWORD n, BYTE *buf)
{
    fill_random(buf, n);
    return TRUE;
}

WINAPI BOOL advapi32_CryptReleaseContext(ULONG_PTR prov, DWORD flags)
{
    return TRUE;
}

WINAPI NTSTATUS bcrypt_BCryptGenRandom(void *alg, void *buf, ULONG n, ULONG flags)
{
    fill_random(buf, n);
    return 0;
}

/* ---- code pages ---- */

#define CP_ACP 0
#define CP_OEMCP 1
#define CP_THREAD_ACP 3
#define CP_UTF8 65001
#define MB_ERR_INVALID_CHARS 8
#define WC_ERR_INVALID_CHARS 0x80

static int cp_utf8(UINT cp)
{
    return cp == CP_ACP || cp == CP_OEMCP || cp == CP_THREAD_ACP || cp == CP_UTF8 || cp == 2 /* CP_MACCP */;
}

static int cp_latin1(UINT cp)
{
    return cp == 28591 || cp == 1252 || cp == 20127 || cp == 437;
}

WINAPI UINT k32_GetACP(void)
{
    return CP_UTF8;
}

WINAPI UINT k32_GetOEMCP(void)
{
    return CP_UTF8;
}

WINAPI BOOL k32_IsValidCodePage(UINT cp)
{
    return cp == CP_UTF8 || cp_latin1(cp) || cp == 1200 || cp == 1201;
}

struct cpinfo {
    UINT max_char_size;
    BYTE default_char[2];
    BYTE lead_byte[12];
};

WINAPI BOOL k32_GetCPInfo(UINT cp, struct cpinfo *ci)
{
    memset(ci, 0, sizeof *ci);
    ci->default_char[0] = '?';
    if (cp_utf8(cp)) ci->max_char_size = 4;
    else if (cp_latin1(cp)) ci->max_char_size = 1;
    else {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

WINAPI int k32_MultiByteToWideChar(UINT cp, DWORD flags, const char *s, int n, WCHAR *out, int cap)
{
    if (!s || n == 0 || cap < 0) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    size_t len = n < 0 ? strlen(s) + 1 : (size_t)n;
    if (cp_latin1(cp)) {
        if (!cap) return len;
        if ((size_t)cap < len) {
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        for (size_t i = 0; i < len; i++) out[i] = (uint8_t)s[i];
        return len;
    }
    if (!cp_utf8(cp)) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    int bad = 0;
    size_t need = utf8_to_utf16(s, len, NULL, 0, &bad);
    if (bad && (flags & MB_ERR_INVALID_CHARS)) {
        set_error(ERROR_NO_UNICODE_TRANSLATION);
        return 0;
    }
    if (!cap) return need;
    if ((size_t)cap < need) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    return utf8_to_utf16(s, len, out, cap, NULL);
}

WINAPI int k32_WideCharToMultiByte(UINT cp, DWORD flags, const WCHAR *s, int n, char *out, int cap,
                                   const char *defchar, BOOL *used_default)
{
    if (!s || n == 0 || cap < 0) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    size_t len = n < 0 ? wlen(s) + 1 : (size_t)n;
    if (used_default) *used_default = FALSE;
    if (cp_latin1(cp)) {
        if (!cap) return len;
        if ((size_t)cap < len) {
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        for (size_t i = 0; i < len; i++) {
            int big = s[i] > (cp == 20127 ? 0x7f : 0xff);
            out[i] = big ? (defchar ? *defchar : '?') : s[i];
            if (big && used_default) *used_default = TRUE;
        }
        return len;
    }
    if (!cp_utf8(cp)) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    int bad = 0;
    size_t need = utf16_to_utf8(s, len, NULL, 0, &bad);
    if (bad && (flags & WC_ERR_INVALID_CHARS)) {
        set_error(ERROR_NO_UNICODE_TRANSLATION);
        return 0;
    }
    if (!cap) return need;
    if ((size_t)cap < need) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    return utf16_to_utf8(s, len, out, cap, NULL);
}

/* ---- strings ---- */

WINAPI int k32_lstrlenW(const WCHAR *s)
{
    return s ? wlen(s) : 0;
}

WINAPI int k32_lstrlenA(const char *s)
{
    return s ? strlen(s) : 0;
}

/* The old copy and append functions: no bounds, as on Windows (lstrcpyn takes a count). */
WINAPI WCHAR *k32_lstrcpyW(WCHAR *d, const WCHAR *s)
{
    if (!d || !s) return NULL;
    memcpy(d, s, (wlen(s) + 1) * sizeof(WCHAR));
    return d;
}

WINAPI char *k32_lstrcpyA(char *d, const char *s)
{
    return d && s ? strcpy(d, s) : NULL;
}

WINAPI WCHAR *k32_lstrcatW(WCHAR *d, const WCHAR *s)
{
    if (!d || !s) return NULL;
    k32_lstrcpyW(d + wlen(d), s);
    return d;
}

WINAPI char *k32_lstrcatA(char *d, const char *s)
{
    return d && s ? strcat(d, s) : NULL;
}

WINAPI WCHAR *k32_lstrcpynW(WCHAR *d, const WCHAR *s, int n)
{
    if (!d || !s || n <= 0) return n == 0 ? d : NULL;
    int i = 0;
    for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}

WINAPI char *k32_lstrcpynA(char *d, const char *s, int n)
{
    if (!d || !s || n <= 0) return n == 0 ? d : NULL;
    int i = 0;
    for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}

static WCHAR wlower(WCHAR c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 0x80) return c;
    wint_t l = towlower(c);
    return l <= 0xffff ? l : c;
}

static WCHAR wup(WCHAR c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0x80) return c;
    wint_t u = towupper(c);
    return u <= 0xffff ? u : wupper(c);
}

#define LCMAP_LOWERCASE 0x100
#define LCMAP_UPPERCASE 0x200

WINAPI int k32_LCMapStringW(DWORD lcid, DWORD flags, const WCHAR *s, int n, WCHAR *out, int cap)
{
    if (!s || !n || cap < 0 || (cap && !out)) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    size_t len = n < 0 ? wlen(s) + 1 : (size_t)n;
    if (!cap) return len;
    if ((size_t)cap < len) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (size_t i = 0; i < len; i++)
        out[i] = flags & LCMAP_LOWERCASE ? wlower(s[i]) : flags & LCMAP_UPPERCASE ? wup(s[i]) : s[i];
    return len;
}

WINAPI int k32_LCMapStringEx(const WCHAR *locale, DWORD flags, const WCHAR *s, int n, WCHAR *out, int cap,
                             void *ver, void *res, LONG_PTR sort)
{
    return k32_LCMapStringW(0, flags, s, n, out, cap);
}

static int wcmp(const WCHAR *a, int na, const WCHAR *b, int nb, int fold)
{
    size_t la = na < 0 ? wlen(a) : (size_t)na, lb = nb < 0 ? wlen(b) : (size_t)nb;
    for (size_t i = 0; i < la && i < lb; i++) {
        WCHAR x = fold ? wup(a[i]) : a[i], y = fold ? wup(b[i]) : b[i];
        if (x != y) return x < y ? 1 : 3;
    }
    return la == lb ? 2 : la < lb ? 1 : 3;
}

#define NORM_IGNORECASE 1
#define LINGUISTIC_IGNORECASE 0x10

WINAPI int k32_CompareStringW(DWORD lcid, DWORD flags, const WCHAR *a, int na, const WCHAR *b, int nb)
{
    if (!a || !b) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return wcmp(a, na, b, nb, flags & (NORM_IGNORECASE | LINGUISTIC_IGNORECASE));
}

WINAPI int k32_CompareStringEx(const WCHAR *loc, DWORD flags, const WCHAR *a, int na, const WCHAR *b, int nb,
                               void *v, void *r, LONG_PTR p)
{
    return k32_CompareStringW(0, flags, a, na, b, nb);
}

WINAPI int k32_CompareStringOrdinal(const WCHAR *a, int na, const WCHAR *b, int nb, BOOL ignore_case)
{
    if (!a || !b) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return wcmp(a, na, b, nb, ignore_case);
}

/* lstrcmp: a NULL string is less than any other (and equal to NULL). */
WINAPI int k32_lstrcmpW(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b) return a == b ? 0 : a ? 1 : -1;
    return wcmp(a, -1, b, -1, 0) - 2;
}

WINAPI int k32_lstrcmpiW(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b) return a == b ? 0 : a ? 1 : -1;
    return wcmp(a, -1, b, -1, 1) - 2;
}

#define CT_CTYPE1 1
#define CT_CTYPE2 2
#define CT_CTYPE3 4

WINAPI BOOL k32_GetStringTypeW(DWORD type, const WCHAR *s, int n, WORD *out)
{
    if (!s || !out) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    size_t len = n < 0 ? wlen(s) + 1 : (size_t)n;
    for (size_t i = 0; i < len; i++) {
        WORD f = 0;
        wint_t c = s[i];
        if (type == CT_CTYPE1) {
            if (iswupper(c)) f |= 1;
            if (iswlower(c)) f |= 2;
            if (iswdigit(c)) f |= 4;
            if (iswspace(c)) f |= 8;
            if (iswpunct(c)) f |= 0x10;
            if (iswcntrl(c)) f |= 0x20;
            if (c == ' ' || c == '\t') f |= 0x40;
            if (iswxdigit(c)) f |= 0x80;
            if (iswalpha(c) || (c >= 0xac00 && c <= 0xd7a3) || (c >= 0x4e00 && c <= 0x9fff)) f |= 0x100;
            f |= 0x200;     /* C1_DEFINED */
        } else if (type == CT_CTYPE2) {
            f = c < 0x80 ? (iswalnum(c) ? 1 : iswspace(c) ? 10 : 0) : 1;
        } else if (type == CT_CTYPE3) {
            if (c >= 0x1100 && (c <= 0x115f || (c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7a3) ||
                                (c >= 0xff00 && c <= 0xff60)))
                f |= 0x80;      /* C3_FULLWIDTH */
            if (iswalpha(c)) f |= 0x8000;   /* C3_ALPHA */
        }
        out[i] = f;
    }
    return TRUE;
}

WINAPI BOOL k32_GetStringTypeExW(DWORD lcid, DWORD type, const WCHAR *s, int n, WORD *out)
{
    return k32_GetStringTypeW(type, s, n, out);
}

/* ---- locale: Korean ---- */

static int english(void)
{
    const char *l = getenv("LANG");
    return l && !strncmp(l, "en", 2);
}

WINAPI DWORD k32_GetUserDefaultLCID(void)
{
    return english() ? 0x409 : 0x412;
}

WINAPI DWORD k32_GetSystemDefaultLCID(void)
{
    return k32_GetUserDefaultLCID();
}

WINAPI WORD k32_GetUserDefaultLangID(void)
{
    return k32_GetUserDefaultLCID();
}

WINAPI WORD k32_GetSystemDefaultLangID(void) { return k32_GetUserDefaultLangID(); }

WINAPI WORD k32_GetUserDefaultUILanguage(void)
{
    return k32_GetUserDefaultLCID();
}

WINAPI WORD k32_GetSystemDefaultUILanguage(void)
{
    return k32_GetUserDefaultLCID();
}

WINAPI DWORD k32_GetThreadLocale(void)
{
    return k32_GetUserDefaultLCID();
}

WINAPI int k32_GetUserDefaultLocaleName(WCHAR *buf, int cap)
{
    const char *n = english() ? "en-US" : "ko-KR";
    if (cap < 6) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    for (int i = 0; i < 6; i++) buf[i] = n[i];
    return 6;
}

WINAPI int k32_GetSystemDefaultLocaleName(WCHAR *buf, int cap)
{
    return k32_GetUserDefaultLocaleName(buf, cap);
}

WINAPI BOOL k32_IsValidLocale(DWORD lcid, DWORD flags)
{
    return lcid == 0x412 || lcid == 0x409 || lcid == 0x400 || lcid == 0x800;
}

WINAPI BOOL k32_IsValidLocaleName(const WCHAR *name)
{
    return TRUE;
}

WINAPI int k32_GetLocaleInfoEx(const WCHAR *loc, DWORD type, WCHAR *buf, int cap)
{
    const char *v = "";
    int kor = !english();
    switch (type & 0xffff) {
    case 0x1004: v = "65001"; break;    /* LOCALE_IDEFAULTANSICODEPAGE */
    case 0x000B: v = "65001"; break;    /* LOCALE_IDEFAULTCODEPAGE (OEM) */
    case 0x000E: v = "."; break;        /* LOCALE_SDECIMAL */
    case 0x000F: v = ","; break;        /* LOCALE_STHOUSAND */
    case 0x0010: v = "3;0"; break;      /* LOCALE_SGROUPING */
    case 0x0014: v = kor ? "₩" : "$"; break;
    case 0x005c: v = kor ? "ko-KR" : "en-US"; break;   /* LOCALE_SNAME */
    case 0x0059: v = kor ? "ko" : "en"; break;         /* LOCALE_SISO639LANGNAME */
    case 0x005a: v = kor ? "KR" : "US"; break;         /* LOCALE_SISO3166CTRYNAME */
    case 0x0002: v = kor ? "한국어(대한민국)" : "English (United States)"; break;
    case 0x0001: v = kor ? "0412" : "0409"; break;     /* LOCALE_ILANGUAGE */
    case 0x001F: v = "yyyy-MM-dd"; break;              /* LOCALE_SSHORTDATE */
    case 0x1003: v = kor ? "HH:mm:ss" : "h:mm:ss tt"; break;
    case 0x0003: v = kor ? "KOR" : "ENU"; break;       /* LOCALE_SABBREVLANGNAME */
    default: v = ""; break;
    }
    if (type & 0x20000000) {        /* LOCALE_RETURN_NUMBER */
        if (cap < 2) return 2;
        *(DWORD *)buf = strtoul(v, NULL, 10);
        return 2;
    }
    size_t len;
    WCHAR *w = u2w(v, -1, &len);
    if (!cap) {
        free(w);
        return len + 1;
    }
    if ((size_t)cap < len + 1) {
        free(w);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(buf, w, (len + 1) * 2);
    free(w);
    return len + 1;
}

WINAPI int k32_GetLocaleInfoW(DWORD lcid, DWORD type, WCHAR *buf, int cap)
{
    return k32_GetLocaleInfoEx(NULL, type, buf, cap);
}

/* the A form: the text in UTF-8 (the ANSI code page); the size in bytes */
WINAPI int k32_GetLocaleInfoA(DWORD lcid, DWORD type, char *buf, int cap)
{
    if (type & 0x20000000) {                        /* LOCALE_RETURN_NUMBER: a DWORD */
        DWORD v = 0;
        if (!k32_GetLocaleInfoW(lcid, type, (WCHAR *)&v, 2)) return 0;
        if (cap && (!buf || cap < 4)) {
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        if (cap) memcpy(buf, &v, 4);
        return 4;
    }
    WCHAR w[256];
    int n = k32_GetLocaleInfoW(lcid, type, w, 256);
    if (n <= 0) return 0;
    char *u = w2u(w, -1);
    if (!u) return 0;
    int len = (int)strlen(u) + 1;
    if (cap && (!buf || cap < len)) {
        free(u);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (cap) memcpy(buf, u, (size_t)len);
    free(u);
    return len;
}

WINAPI int k32_LCIDToLocaleName(DWORD lcid, WCHAR *buf, int cap, DWORD flags)
{
    return k32_GetUserDefaultLocaleName(buf, cap);
}

WINAPI DWORD k32_LocaleNameToLCID(const WCHAR *name, DWORD flags)
{
    return k32_GetUserDefaultLCID();
}

typedef BOOL (WINAPI *locale_enum_fn)(WCHAR *, DWORD, LONG_PTR);

WINAPI BOOL k32_EnumSystemLocalesEx(locale_enum_fn fn, DWORD flags, LONG_PTR p, void *r)
{
    static const WCHAR ko[] = {'k', 'o', '-', 'K', 'R', 0}, en[] = {'e', 'n', '-', 'U', 'S', 0};
    if (fn((WCHAR *)ko, 0, p)) fn((WCHAR *)en, 0, p);
    return TRUE;
}

/* ---- error messages, in Korean unless LANG says English ---- */

struct message {
    DWORD code;
    const char *ko, *en;
};

static const struct message messages[] = {
    {0, "작업을 완료했습니다.", "The operation completed successfully."},
    {1, "함수가 올바르지 않습니다.", "Incorrect function."},
    {2, "지정된 파일을 찾을 수 없습니다.", "The system cannot find the file specified."},
    {3, "지정된 경로를 찾을 수 없습니다.", "The system cannot find the path specified."},
    {4, "파일을 열 수 없습니다.", "The system cannot open the file."},
    {5, "액세스가 거부되었습니다.", "Access is denied."},
    {6, "핸들이 잘못되었습니다.", "The handle is invalid."},
    {8, "이 명령을 처리할 수 있는 저장 공간이 부족합니다.", "Not enough memory resources are available to process this command."},
    {13, "데이터가 잘못되었습니다.", "The data is invalid."},
    {14, "이 작업을 완료할 수 있는 저장 공간이 부족합니다.", "Not enough memory resources are available to complete this operation."},
    {18, "파일이 더 이상 없습니다.", "There are no more files."},
    {19, "미디어가 쓰기 금지되어 있습니다.", "The media is write protected."},
    {32, "다른 프로세스가 파일을 사용 중이기 때문에 프로세스가 액세스 할 수 없습니다.",
     "The process cannot access the file because it is being used by another process."},
    {38, "파일의 끝에 도달했습니다.", "Reached the end of the file."},
    {50, "요청이 지원되지 않습니다.", "The request is not supported."},
    {80, "파일이 있습니다.", "The file exists."},
    {87, "매개 변수가 틀립니다.", "The parameter is incorrect."},
    {109, "파이프가 끝났습니다.", "The pipe has been ended."},
    {112, "디스크 공간이 부족합니다.", "There is not enough space on the disk."},
    {120, "이 시스템에서는 이 함수가 지원되지 않습니다.", "This function is not supported on this system."},
    {122, "시스템 호출에 전달된 데이터 영역이 너무 작습니다.", "The data area passed to a system call is too small."},
    {123, "파일 이름, 디렉터리 이름 또는 볼륨 레이블 구문이 잘못되었습니다.",
     "The filename, directory name, or volume label syntax is incorrect."},
    {126, "지정된 모듈을 찾을 수 없습니다.", "The specified module could not be found."},
    {127, "지정된 프로시저를 찾을 수 없습니다.", "The specified procedure could not be found."},
    {145, "디렉터리가 비어 있지 않습니다.", "The directory is not empty."},
    {183, "파일이 이미 있으므로 만들 수 없습니다.", "Cannot create a file when that file already exists."},
    {203, "환경 옵션을 찾을 수 없습니다.", "The system could not find the environment option that was entered."},
    {206, "파일 이름이나 확장명이 너무 깁니다.", "The filename or extension is too long."},
    {232, "파이프를 닫는 중입니다.", "The pipe is being closed."},
    {234, "데이터가 더 있습니다.", "More data is available."},
    {267, "디렉터리 이름이 올바르지 않습니다.", "The directory name is invalid."},
    {288, "호출자가 소유하지 않은 뮤텍스를 해제하려고 했습니다.",
     "Attempt to release mutex not owned by caller."},
    {995, "스레드 종료 또는 응용 프로그램 요청 때문에 I/O 작업을 취소했습니다.",
     "The I/O operation has been aborted because of either a thread exit or an application request."},
    {997, "중첩된 I/O 작업을 진행하고 있습니다.", "Overlapped I/O operation is in progress."},
    {1113, "대상 다중 바이트 코드 페이지에 유니코드 문자의 매핑이 없습니다.",
     "No mapping for the Unicode character exists in the target multi-byte code page."},
    {1460, "제한 시간이 만료되었으므로 이 작업이 반환되었습니다.",
     "This operation returned because the timeout period expired."},
    {4390, "파일이나 디렉터리가 재분석 지점이 아닙니다.", "The file or directory is not a reparse point."},
};

#define FORMAT_MESSAGE_ALLOCATE_BUFFER 0x100
#define FORMAT_MESSAGE_IGNORE_INSERTS 0x200
#define FORMAT_MESSAGE_FROM_STRING 0x400
#define FORMAT_MESSAGE_FROM_HMODULE 0x800
#define FORMAT_MESSAGE_FROM_SYSTEM 0x1000

static char *message_text(DWORD flags, const void *src, DWORD id, int wide)
{
    if (flags & FORMAT_MESSAGE_FROM_STRING) {
        char *s = wide ? w2u(src, -1) : strdup(src);
        return s;
    }
    if (!(flags & FORMAT_MESSAGE_FROM_SYSTEM)) return NULL;
    for (size_t i = 0; i < sizeof messages / sizeof *messages; i++) {
        if (messages[i].code == id) {
            char *s;
            if (asprintf(&s, "%s\r\n", english() ? messages[i].en : messages[i].ko) < 0) return NULL;
            return s;
        }
    }
    return NULL;
}

WINAPI DWORD k32_FormatMessageW(DWORD flags, const void *src, DWORD id, DWORD lang, WCHAR *buf, DWORD size,
                                va_list *args)
{
    char *s = message_text(flags, src, id, 1);
    if (!s) {
        set_error(317);         /* ERROR_MR_MID_NOT_FOUND */
        return 0;
    }
    size_t len;
    WCHAR *w = u2w(s, -1, &len);
    free(s);
    if (flags & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
        WINAPI void *k32_LocalAlloc(UINT, SIZE_T);
        WCHAR *out = k32_LocalAlloc(0, (len + 1 < size ? size : len + 1) * 2);
        memcpy(out, w, (len + 1) * 2);
        *(WCHAR **)buf = out;
    } else {
        if (size < len + 1) {
            free(w);
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(buf, w, (len + 1) * 2);
    }
    free(w);
    return len;
}

WINAPI DWORD k32_FormatMessageA(DWORD flags, const void *src, DWORD id, DWORD lang, char *buf, DWORD size,
                                va_list *args)
{
    char *s = message_text(flags, src, id, 0);
    if (!s) {
        set_error(317);
        return 0;
    }
    size_t len = strlen(s);
    if (flags & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
        WINAPI void *k32_LocalAlloc(UINT, SIZE_T);
        char *out = k32_LocalAlloc(0, len + 1 < size ? size : len + 1);
        memcpy(out, s, len + 1);
        *(char **)buf = out;
    } else {
        if (size < len + 1) {
            free(s);
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(buf, s, len + 1);
    }
    free(s);
    return len;
}

/* ---- odds and ends ---- */

WINAPI DWORD k32_GetLastError(void)
{
    return get_error();
}

WINAPI void k32_SetLastError(DWORD e)
{
    set_error(e);
}

WINAPI DWORD nt_RtlNtStatusToDosError(NTSTATUS s)
{
    return status_to_win(s);
}

WINAPI DWORD nt_RtlGetLastWin32Error(void)
{
    return get_error();
}

WINAPI BOOL k32_IsDebuggerPresent(void)
{
    return FALSE;
}

WINAPI void k32_OutputDebugStringA(const char *s)
{
    if (getenv("WINRUN_DEBUG")) fprintf(stderr, "[debug] %s", s);
}

WINAPI void k32_OutputDebugStringW(const WCHAR *s)
{
    if (getenv("WINRUN_DEBUG")) {
        char *u = w2u(s, -1);
        fprintf(stderr, "[debug] %s", u);
        free(u);
    }
}

WINAPI BOOL k32_IsProcessorFeaturePresent(DWORD f)
{
    __builtin_cpu_init();
    switch (f) {
    case 3: return !!__builtin_cpu_supports("mmx");
    case 6: return !!__builtin_cpu_supports("sse");
    case 10: return !!__builtin_cpu_supports("sse2");
    case 12: return TRUE;       /* NX */
    case 13: return !!__builtin_cpu_supports("sse3");
    case 14: return TRUE;       /* CMPXCHG16B */
    case 17: return TRUE;       /* XSAVE */
    case 23: return TRUE;       /* __fastfail */
    case 36: return !!__builtin_cpu_supports("ssse3");
    case 37: return !!__builtin_cpu_supports("sse4.1");
    case 38: return !!__builtin_cpu_supports("sse4.2");
    case 39: return !!__builtin_cpu_supports("avx");
    case 40: return !!__builtin_cpu_supports("avx2");
    case 41: return !!__builtin_cpu_supports("avx512f");
    default: return FALSE;
    }
}

WINAPI void *k32_EncodePointer(void *p)
{
    return p;
}

WINAPI void *k32_DecodePointer(void *p)
{
    return p;
}

WINAPI UINT k32_SetErrorMode(UINT m)
{
    return 0;
}

WINAPI UINT k32_GetErrorMode(void)
{
    return 0;
}

WINAPI BOOL k32_Beep(DWORD freq, DWORD ms)
{
    return TRUE;
}

/* PROCESS_MEMORY_COUNTERS(_EX): cb, PageFaultCount, then SIZE_Ts: the peak
 * and current working set, four pool quotas (none here), the page file
 * use and its peak, and (EX) the private bytes.  This process's from
 * /proc/self/statm and getrusage; another's reads as zeros. */
WINAPI BOOL k32_GetProcessMemoryInfo(HANDLE h, void *pmc, DWORD cb)
{
    if (cb < 72) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    uint8_t *o = pmc;
    memset(o + 4, 0, cb - 4);
    if (k32_GetProcessId(h) != (DWORD)getpid()) return TRUE;
    struct rusage ru;
    uint64_t size = 0, rss = 0, peak = 0;
    FILE *f = fopen("/proc/self/statm", "re");
    if (f) {
        unsigned long long s, r;
        if (fscanf(f, "%llu %llu", &s, &r) == 2) {
            size = s * 4096;
            rss = r * 4096;
        }
        fclose(f);
    }
    if (!getrusage(RUSAGE_SELF, &ru)) {
        DWORD faults = (DWORD)(ru.ru_minflt + ru.ru_majflt);
        memcpy(o + 4, &faults, 4);
        peak = (uint64_t)ru.ru_maxrss * 1024;
    }
    if (peak < rss) peak = rss;
    uint64_t v[9] = { peak, rss, 0, 0, 0, 0, size, size, size };
    memcpy(o + 8, v, cb >= 80 ? 72 : 64);
    return TRUE;
}

/* ntdll's own string helpers */
struct unicode_string {
    WORD length, max_length;
    WCHAR *buffer;
};

WINAPI void nt_RtlInitUnicodeString(struct unicode_string *u, const WCHAR *s)
{
    u->buffer = (WCHAR *)s;
    u->length = s ? wlen(s) * 2 : 0;
    u->max_length = s ? u->length + 2 : 0;
}

/* AppPolicy*: a desktop program, which ends with ExitProcess. */
WINAPI LONG k32_AppPolicyGetProcessTerminationMethod(HANDLE token, int *policy)
{
    (void)token;
    if (policy) *policy = 0;        /* AppPolicyProcessTerminationMethod_ExitProcess */
    return 0;
}

WINAPI LONG k32_AppPolicyGetThreadInitializationType(HANDLE token, int *policy)
{
    (void)token;
    if (policy) *policy = 0;        /* AppPolicyThreadInitializationType_None */
    return 0;
}
