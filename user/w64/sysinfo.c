/*
 * sysinfo.c: the rest of kernel32 that real console programs ask for:
 * the process list (Toolhelp), job objects, SearchPath, handle flags,
 * console control events and the locale list.
 *
 * Toolhelp reads Ditto's /proc.  A job object keeps the processes put
 * in it; with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE they end when the last
 * handle to the job closes, which is what launchers like distlib's rely
 * on to take their child down with them.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "handle.h"
#include "w64.h"

WINAPI DWORD k32_GetFinalPathNameByHandleW(HANDLE h, WCHAR *buf, DWORD cap, DWORD flags);
WINAPI DWORD k32_GetFileAttributesW(const WCHAR *name);
WINAPI DWORD k32_GetFullPathNameW(const WCHAR *name, DWORD cap, WCHAR *buf, WCHAR **file_part);
WINAPI DWORD k32_GetModuleFileNameW(HMODULE m, WCHAR *buf, DWORD n);
WINAPI DWORD k32_GetCurrentDirectoryW(DWORD cap, WCHAR *buf);
WINAPI DWORD k32_GetEnvironmentVariableW(const WCHAR *name, WCHAR *buf, DWORD cap);

/* An "A" function's answer from its "W" one: the length without the
 * NUL when it fits, the size needed with the NUL when it doesn't. */
static DWORD a_from_w(const WCHAR *w, DWORD wlen_, char *buf, DWORD cap)
{
    char *u = w2u(w, wlen_);
    if (!u) return 0;
    DWORD n = strlen(u);
    if (n + 1 > cap) {
        free(u);
        return n + 1;
    }
    memcpy(buf, u, n + 1);
    free(u);
    return n;
}

WINAPI DWORD k32_GetFinalPathNameByHandleA(HANDLE h, char *buf, DWORD cap, DWORD flags)
{
    WCHAR w[4096];
    DWORD n = k32_GetFinalPathNameByHandleW(h, w, 4096, flags);
    if (!n || n >= 4096) return n;
    return a_from_w(w, n, buf, cap);
}

/* ---- console control events ---- */

WINAPI BOOL k32_GenerateConsoleCtrlEvent(DWORD event, DWORD group)
{
    int sig = event == 0 ? SIGINT : event == 1 ? SIGQUIT : 0;
    if (!sig) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    /* group 0 is every process on the console: Ditto's process group */
    if (kill(group ? -(pid_t)group : 0, sig) < 0) return fail_errno();
    return TRUE;
}

/* ---- handle flags ---- */

#define HANDLE_FLAG_INHERIT 1
#define HANDLE_FLAG_PROTECT_FROM_CLOSE 2

WINAPI BOOL k32_SetHandleInformation(HANDLE h, DWORD mask, DWORD flags)
{
    struct handle *e = h_get(h, H_FREE);
    if (!e) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    /* a child made with bInheritHandles gets it (proc.c, xproc.c) */
    if (mask & HANDLE_FLAG_INHERIT) e->flags = (e->flags & ~HF_INHERIT) | (flags & HANDLE_FLAG_INHERIT ? HF_INHERIT : 0);
    if (mask & HANDLE_FLAG_PROTECT_FROM_CLOSE)
        e->flags = (e->flags & ~HF_PROTECT) | (flags & HANDLE_FLAG_PROTECT_FROM_CLOSE ? HF_PROTECT : 0);
    return TRUE;
}

WINAPI BOOL k32_GetHandleInformation(HANDLE h, DWORD *flags)
{
    if (!flags) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    struct handle *e = h_get(h, H_FREE);
    if (!e) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    *flags = (e->flags & HF_INHERIT ? HANDLE_FLAG_INHERIT : 0) | (e->flags & HF_PROTECT ? HANDLE_FLAG_PROTECT_FROM_CLOSE : 0);
    return TRUE;
}

WINAPI UINT k32_SetHandleCount(UINT n) { return n; }

/* ---- SearchPath ---- */

static int is_file(const WCHAR *p)
{
    DWORD a = k32_GetFileAttributesW(p);
    return a != 0xffffffff && !(a & 0x10);
}

static WCHAR *wjoin(const WCHAR *dir, size_t dlen, const WCHAR *file, const WCHAR *ext)
{
    size_t fl = wlen(file), el = ext ? wlen(ext) : 0;
    WCHAR *r = malloc((dlen + fl + el + 3) * sizeof *r), *p = r;
    if (!r) return NULL;
    memcpy(p, dir, dlen * sizeof *p);
    p += dlen;
    if (dlen && p[-1] != '\\' && p[-1] != '/') *p++ = '\\';
    memcpy(p, file, fl * sizeof *p);
    p += fl;
    if (el) {
        memcpy(p, ext, el * sizeof *p);
        p += el;
    }
    *p = 0;
    return r;
}

static int has_dot_ext(const WCHAR *f)
{
    const WCHAR *dot = NULL;
    for (; *f; f++) {
        if (*f == '\\' || *f == '/') dot = NULL;
        else if (*f == '.') dot = f;
    }
    return dot != NULL;
}

/* full path of candidate into buf, Windows' way of reporting sizes */
static DWORD found(const WCHAR *cand, DWORD cap, WCHAR *buf, WCHAR **part)
{
    return k32_GetFullPathNameW(cand, cap, buf, part);
}

WINAPI DWORD k32_SearchPathW(const WCHAR *path, const WCHAR *file, const WCHAR *ext, DWORD cap, WCHAR *buf,
                             WCHAR **part)
{
    if (!file || !*file) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (ext && has_dot_ext(file)) ext = NULL;
    /* a name with a directory in it is looked up as it is */
    int has_dir = 0;
    for (const WCHAR *f = file; *f; f++)
        if (*f == '\\' || *f == '/' || *f == ':') has_dir = 1;
    if (has_dir) {
        WCHAR *c = wjoin(file, 0, file, ext);
        DWORD r = 0;
        if (c && is_file(c)) r = found(c, cap, buf, part);
        free(c);
        if (!r) set_error(ERROR_FILE_NOT_FOUND);
        return r;
    }
    /* the program's directory, the current directory, then PATH */
    WCHAR *list = NULL;
    if (path) {
        list = malloc((wlen(path) + 1) * sizeof *list);
        memcpy(list, path, (wlen(path) + 1) * sizeof *list);
    } else {
        WCHAR exe[1024], cwd[1024];
        DWORD n = k32_GetModuleFileNameW(NULL, exe, 1023);
        exe[n] = 0;
        for (DWORD i = n; i > 0; i--)
            if (exe[i - 1] == '\\') {
                exe[i - 1] = 0;
                break;
            }
        DWORD c = k32_GetCurrentDirectoryW(1024, cwd);
        if (c >= 1024) cwd[0] = 0;
        static const WCHAR pathname[] = {'P', 'A', 'T', 'H', 0};
        DWORD pl = k32_GetEnvironmentVariableW(pathname, NULL, 0);
        size_t total = wlen(exe) + wlen(cwd) + pl + 4;
        list = malloc(total * sizeof *list);
        WCHAR *p = list;
        memcpy(p, exe, wlen(exe) * sizeof *p);
        p += wlen(exe);
        *p++ = ';';
        memcpy(p, cwd, wlen(cwd) * sizeof *p);
        p += wlen(cwd);
        *p++ = ';';
        *p = 0;
        if (pl) k32_GetEnvironmentVariableW(pathname, p, pl);
    }
    DWORD r = 0;
    for (WCHAR *s = list; s && *s && !r;) {
        WCHAR *e = s;
        while (*e && *e != ';') e++;
        if (e > s) {
            WCHAR *c = wjoin(s, e - s, file, ext);
            if (c && is_file(c)) r = found(c, cap, buf, part);
            free(c);
        }
        s = *e ? e + 1 : e;
    }
    free(list);
    if (!r) set_error(ERROR_FILE_NOT_FOUND);
    return r;
}

WINAPI DWORD k32_SearchPathA(const char *path, const char *file, const char *ext, DWORD cap, char *buf, char **part)
{
    size_t l;
    WCHAR *wp = path ? u2w(path, -1, &l) : NULL, *wf = file ? u2w(file, -1, &l) : NULL,
          *we = ext ? u2w(ext, -1, &l) : NULL, out[4096];
    DWORD n = k32_SearchPathW(wp, wf, we, 4096, out, NULL);
    free(wp);
    free(wf);
    free(we);
    if (!n || n >= 4096) return n;
    DWORD r = a_from_w(out, n, buf, cap);
    if (r < cap && part) {
        char *slash = strrchr(buf, '\\');
        *part = slash ? slash + 1 : buf;
    }
    return r;
}

/* ---- the locale list ---- */

typedef BOOL(WINAPI *locale_enum_w)(WCHAR *);
typedef BOOL(WINAPI *locale_enum_a)(char *);

/* Ditto speaks Korean and English */
static const char *const locales[] = {"00000412", "00000409"};

WINAPI BOOL k32_EnumSystemLocalesW(locale_enum_w fn, DWORD flags)
{
    for (size_t i = 0; i < 2; i++) {
        WCHAR w[16];
        size_t l = utf8_to_utf16(locales[i], 8, w, 15, NULL);
        w[l] = 0;
        if (!fn(w)) break;
    }
    return TRUE;
}

WINAPI BOOL k32_EnumSystemLocalesA(locale_enum_a fn, DWORD flags)
{
    for (size_t i = 0; i < 2; i++) {
        char a[16];
        strcpy(a, locales[i]);
        if (!fn(a)) break;
    }
    return TRUE;
}

/* ---- Toolhelp: a snapshot of /proc ---- */

#define TH32CS_SNAPHEAPLIST 1
#define TH32CS_SNAPPROCESS 2
#define TH32CS_SNAPTHREAD 4
#define TH32CS_SNAPMODULE 8
#define TH32CS_SNAPMODULE32 16

struct th_proc {
    DWORD pid, ppid, threads;
    char name[260];
};

struct th_thread {
    DWORD tid, pid;
};

struct snapshot {
    struct wobj o;
    struct th_proc *procs;
    size_t nprocs, pi;
    struct th_thread *threads;
    size_t nthreads, ti;
    int module_done;
    DWORD module_pid;
};

static void snapshot_destroy(struct wobj *o)
{
    struct snapshot *s = (struct snapshot *)o;
    free(s->procs);
    free(s->threads);
    free(s);
}

static int numeric(const char *s)
{
    if (!*s) return 0;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

/* /proc/<pid>/stat: "pid (name) S ppid ... num_threads(20th) ..." */
static int read_stat(const char *pid, struct th_proc *p)
{
    char path[64], buf[1024];
    if (strlen(pid) > 20) return -1;
    snprintf(path, sizeof path, "/proc/%.20s/stat", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    char *l = strchr(buf, '('), *r = strrchr(buf, ')');
    if (!l || !r || r < l) return -1;
    p->pid = strtoul(buf, NULL, 10);
    size_t nl = r - l - 1;
    if (nl > 250) nl = 250;
    memcpy(p->name, l + 1, nl);
    p->name[nl] = 0;
    /* fields after ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt
     * utime stime cutime cstime priority nice num_threads */
    char *f = r + 2;
    int field = 3;
    p->ppid = 0;
    p->threads = 1;
    char *save = NULL;
    for (char *tok = strtok_r(f, " ", &save); tok; tok = strtok_r(NULL, " ", &save), field++) {
        if (field == 4) p->ppid = strtoul(tok, NULL, 10);
        if (field == 20) {
            p->threads = strtoul(tok, NULL, 10);
            break;
        }
    }
    if (!p->threads) p->threads = 1;
    /* Windows shows the program's file name; a Windows program under
     * winrun is named after its .exe, not after winrun */
    snprintf(path, sizeof path, "/proc/%.20s/cmdline", pid);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        n = read(fd, buf, sizeof buf - 1);
        close(fd);
        if (n > 0) {
            buf[n] = 0;
            const char *arg0 = buf, *prog = buf;
            size_t first = strlen(buf);
            const char *base = strrchr(arg0, '/');
            base = base ? base + 1 : arg0;
            if (!strcmp(base, "winrun") && (size_t)n > first + 1) prog = buf + first + 1;
            const char *pb = strrchr(prog, '/');
            pb = pb ? pb + 1 : prog;
            const char *pb2 = strrchr(pb, '\\');
            pb = pb2 ? pb2 + 1 : pb;
            if (*pb) snprintf(p->name, sizeof p->name, "%.259s", pb);
        }
    }
    return 0;
}

static void add_threads(struct snapshot *s, DWORD pid, size_t *cap)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%u/task", (unsigned)pid);
    DIR *d = opendir(path);
    if (!d) {
        /* no task directory: the process's one thread has its id */
        if (s->nthreads == *cap) {
            *cap = *cap ? *cap * 2 : 64;
            s->threads = realloc(s->threads, *cap * sizeof *s->threads);
        }
        s->threads[s->nthreads++] = (struct th_thread){pid, pid};
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!numeric(e->d_name)) continue;
        if (s->nthreads == *cap) {
            *cap = *cap ? *cap * 2 : 64;
            s->threads = realloc(s->threads, *cap * sizeof *s->threads);
        }
        s->threads[s->nthreads++] = (struct th_thread){strtoul(e->d_name, NULL, 10), pid};
    }
    closedir(d);
}

WINAPI HANDLE k32_CreateToolhelp32Snapshot(DWORD flags, DWORD pid)
{
    struct snapshot *s = calloc(1, sizeof *s);
    if (!s) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    s->o.refs = 1;
    s->o.destroy = snapshot_destroy;
    s->module_pid = pid ? pid : (DWORD)getpid();
    if (flags & (TH32CS_SNAPPROCESS | TH32CS_SNAPTHREAD)) {
        DIR *d = opendir("/proc");
        size_t cap = 0, tcap = 0;
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!numeric(e->d_name)) continue;
                struct th_proc p;
                if (read_stat(e->d_name, &p) < 0) continue;
                if (flags & TH32CS_SNAPPROCESS) {
                    if (s->nprocs == cap) {
                        cap = cap ? cap * 2 : 64;
                        s->procs = realloc(s->procs, cap * sizeof *s->procs);
                    }
                    s->procs[s->nprocs++] = p;
                }
                if (flags & TH32CS_SNAPTHREAD) add_threads(s, p.pid, &tcap);
            }
            closedir(d);
        }
        /* Windows lists the System Idle Process (0) first */
        if (flags & TH32CS_SNAPPROCESS) {
            s->procs = realloc(s->procs, (s->nprocs + 1) * sizeof *s->procs);
            memmove(s->procs + 1, s->procs, s->nprocs * sizeof *s->procs);
            s->procs[0] = (struct th_proc){0, 0, 1, "[System Process]"};
            s->nprocs++;
        }
    }
    HANDLE h = h_new(H_SNAPSHOT, s, -1);
    if (!h) {
        snapshot_destroy(&s->o);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

struct processentry32w {
    DWORD size, usage, pid;
    ULONG_PTR heap;
    DWORD module, threads, ppid;
    LONG pri;
    DWORD flags;
    WCHAR exe[260];
};

struct processentry32a {
    DWORD size, usage, pid;
    ULONG_PTR heap;
    DWORD module, threads, ppid;
    LONG pri;
    DWORD flags;
    char exe[260];
};

static struct th_proc *next_proc(HANDLE h, int first)
{
    struct snapshot *s = h_obj(h, H_SNAPSHOT);
    if (!s) {
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    if (first) s->pi = 0;
    if (s->pi >= s->nprocs) {
        set_error(ERROR_NO_MORE_FILES);
        return NULL;
    }
    return &s->procs[s->pi++];
}

static BOOL proc_w(HANDLE h, struct processentry32w *e, int first)
{
    if (!e || e->size < sizeof *e) {
        set_error(ERROR_BAD_LENGTH);
        return FALSE;
    }
    struct th_proc *p = next_proc(h, first);
    if (!p) return FALSE;
    e->usage = 0;
    e->pid = p->pid;
    e->heap = 0;
    e->module = 0;
    e->threads = p->threads;
    e->ppid = p->ppid;
    e->pri = 8;
    e->flags = 0;
    size_t l = utf8_to_utf16(p->name, strlen(p->name), e->exe, 259, NULL);
    e->exe[l] = 0;
    return TRUE;
}

static BOOL proc_a(HANDLE h, struct processentry32a *e, int first)
{
    if (!e || e->size < sizeof *e) {
        set_error(ERROR_BAD_LENGTH);
        return FALSE;
    }
    struct th_proc *p = next_proc(h, first);
    if (!p) return FALSE;
    e->usage = 0;
    e->pid = p->pid;
    e->heap = 0;
    e->module = 0;
    e->threads = p->threads;
    e->ppid = p->ppid;
    e->pri = 8;
    e->flags = 0;
    snprintf(e->exe, sizeof e->exe, "%s", p->name);
    return TRUE;
}

WINAPI BOOL k32_Process32FirstW(HANDLE h, struct processentry32w *e) { return proc_w(h, e, 1); }
WINAPI BOOL k32_Process32NextW(HANDLE h, struct processentry32w *e) { return proc_w(h, e, 0); }
WINAPI BOOL k32_Process32First(HANDLE h, struct processentry32a *e) { return proc_a(h, e, 1); }
WINAPI BOOL k32_Process32Next(HANDLE h, struct processentry32a *e) { return proc_a(h, e, 0); }

struct threadentry32 {
    DWORD size, usage, tid, owner;
    LONG base_pri, delta_pri;
    DWORD flags;
};

static BOOL thread_next(HANDLE h, struct threadentry32 *e, int first)
{
    struct snapshot *s = h_obj(h, H_SNAPSHOT);
    if (!s) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (!e || e->size < sizeof *e) {
        set_error(ERROR_BAD_LENGTH);
        return FALSE;
    }
    if (first) s->ti = 0;
    if (s->ti >= s->nthreads) {
        set_error(ERROR_NO_MORE_FILES);
        return FALSE;
    }
    struct th_thread *t = &s->threads[s->ti++];
    e->usage = 0;
    e->tid = t->tid;
    e->owner = t->pid;
    e->base_pri = 8;
    e->delta_pri = 0;
    e->flags = 0;
    return TRUE;
}

WINAPI BOOL k32_Thread32First(HANDLE h, struct threadentry32 *e) { return thread_next(h, e, 1); }
WINAPI BOOL k32_Thread32Next(HANDLE h, struct threadentry32 *e) { return thread_next(h, e, 0); }

/* modules: a Windows program under Ditto has one module of its own, its .exe */
struct moduleentry32w {
    DWORD size, module_id, pid, usage, proc_usage;
    BYTE *base;
    DWORD base_size;
    HMODULE module;
    WCHAR name[256];
    WCHAR path[260];
};

/* the next of the program's modules: the program, then its DLLs */
static BOOL next_module(HANDLE h, struct moduleentry32w *e, int first)
{
    struct snapshot *s = h_obj(h, H_SNAPSHOT);
    if (!s) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (!e || e->size < sizeof *e) {
        set_error(ERROR_BAD_LENGTH);
        return FALSE;
    }
    if (first) s->module_done = 0;
    if (s->module_pid != (DWORD)getpid() || s->module_done >= w64_nmodules) {
        set_error(ERROR_NO_MORE_FILES);
        return FALSE;
    }
    struct pe_image *im = w64_modules[s->module_done++];
    memset(&e->module_id, 0, sizeof *e - sizeof e->size);
    e->module_id = 1;
    e->pid = getpid();
    e->usage = e->proc_usage = 1;
    e->base = im->base;
    e->base_size = im->size;
    e->module = (HMODULE)im->base;
    DWORD n = k32_GetModuleFileNameW(im->base, e->path, 259);
    e->path[n] = 0;
    const WCHAR *b = e->path;
    for (const WCHAR *p = e->path; *p; p++)
        if (*p == '\\') b = p + 1;
    size_t bl = wlen(b);
    if (bl > 255) bl = 255;
    memcpy(e->name, b, bl * sizeof *b);
    e->name[bl] = 0;
    return TRUE;
}

WINAPI BOOL k32_Module32FirstW(HANDLE h, struct moduleentry32w *e)
{
    return next_module(h, e, 1);
}

WINAPI BOOL k32_Module32NextW(HANDLE h, struct moduleentry32w *e)
{
    return next_module(h, e, 0);
}

/* ---- job objects ---- */

#define JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE 0x2000

struct job {
    struct wobj o;
    pid_t *pids;
    size_t n;
    DWORD limit_flags;
    char info[160];         /* the last JOBOBJECT_EXTENDED_LIMIT_INFORMATION set */
};

static void job_destroy(struct wobj *o)
{
    struct job *j = (struct job *)o;
    if (j->limit_flags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE)
        for (size_t i = 0; i < j->n; i++) kill(j->pids[i], SIGKILL);
    free(j->pids);
    free(j);
}

WINAPI HANDLE k32_CreateJobObjectW(void *sa, const WCHAR *name)
{
    struct job *j = calloc(1, sizeof *j);
    if (!j) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    j->o.refs = 1;
    j->o.destroy = job_destroy;
    return h_new(H_JOB, j, -1);
}

WINAPI HANDLE k32_CreateJobObjectA(void *sa, const char *name) { return k32_CreateJobObjectW(sa, NULL); }

#define JobObjectBasicLimitInformation 2
#define JobObjectExtendedLimitInformation 9

WINAPI BOOL k32_SetInformationJobObject(HANDLE h, int cls, void *info, DWORD len)
{
    struct job *j = h_obj(h, H_JOB);
    if (!j) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    /* LimitFlags sits at offset 16 in both the basic and extended structures */
    if ((cls == JobObjectBasicLimitInformation || cls == JobObjectExtendedLimitInformation) && info && len >= 20) {
        memcpy(&j->limit_flags, (char *)info + 16, 4);
        memcpy(j->info, info, len < sizeof j->info ? len : sizeof j->info);
    }
    return TRUE;
}

WINAPI BOOL k32_QueryInformationJobObject(HANDLE h, int cls, void *info, DWORD len, DWORD *ret)
{
    struct job *j = h ? h_obj(h, H_JOB) : NULL;
    if (h && !j) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (!info) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    memset(info, 0, len);
    if (j && (cls == JobObjectBasicLimitInformation || cls == JobObjectExtendedLimitInformation))
        memcpy(info, j->info, len < sizeof j->info ? len : sizeof j->info);
    if (ret) *ret = len;
    return TRUE;
}

WINAPI BOOL k32_AssignProcessToJobObject(HANDLE hj, HANDLE hp)
{
    struct job *j = h_obj(hj, H_JOB);
    if (!j) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    WINAPI DWORD k32_GetProcessId(HANDLE h);
    pid_t pid = k32_GetProcessId(hp);
    if (!pid) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pid_t *n = realloc(j->pids, (j->n + 1) * sizeof *n);
    if (!n) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    j->pids = n;
    j->pids[j->n++] = pid;
    return TRUE;
}

WINAPI BOOL k32_IsProcessInJob(HANDLE hp, HANDLE hj, BOOL *result)
{
    *result = FALSE;
    if (!hj) return TRUE;
    struct job *j = h_obj(hj, H_JOB);
    if (!j) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    WINAPI DWORD k32_GetProcessId(HANDLE h);
    pid_t pid = k32_GetProcessId(hp);
    for (size_t i = 0; i < j->n; i++)
        if (j->pids[i] == pid) *result = TRUE;
    return TRUE;
}

WINAPI BOOL k32_TerminateJobObject(HANDLE hj, UINT code)
{
    struct job *j = h_obj(hj, H_JOB);
    if (!j) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    for (size_t i = 0; i < j->n; i++) kill(j->pids[i], SIGKILL);
    return TRUE;
}

/* ---- what a large program asks of the system as it starts ---- */

#define PRODUCT_PROFESSIONAL 0x30

/* Windows 10 Pro */
WINAPI BOOL k32_GetProductInfo(DWORD major, DWORD minor, DWORD sp_major, DWORD sp_minor, DWORD *type)
{
    if (!type) return FALSE;
    *type = PRODUCT_PROFESSIONAL;
    return TRUE;
}

/* Process mitigation policies (no dynamic code, signed DLLs only and
 * the rest) aren't enforced by Ditto: each reads as off, and setting one
 * says it isn't supported, so a program doesn't count on it. */
WINAPI BOOL k32_GetProcessMitigationPolicy(HANDLE h, int policy, void *buf, SIZE_T len)
{
    if (!buf || len < 4 || len > 64) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    memset(buf, 0, len);
    return TRUE;
}

WINAPI BOOL k32_SetProcessMitigationPolicy(int policy, const void *buf, SIZE_T len)
{
    set_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

/* thread hints (memory priority, power throttling) are taken and kept
 * as the scheduler's business */
WINAPI BOOL k32_SetThreadInformation(HANDLE h, int cls, const void *buf, DWORD len)
{
    return TRUE;
}

WINAPI BOOL k32_GetThreadInformation(HANDLE h, int cls, void *buf, DWORD len)
{
    if (buf && len) memset(buf, 0, len);
    return TRUE;
}

WINAPI BOOL k32_SetProcessInformation(HANDLE h, int cls, const void *buf, DWORD len)
{
    return TRUE;
}

WINAPI BOOL k32_GetProcessHandleCount(HANDLE h, DWORD *count)
{
    if (!count) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DIR *d = opendir("/proc/self/fd");
    DWORD n = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) n += e->d_name[0] != '.';
        closedir(d);
    }
    *count = n;
    return TRUE;
}

/* Programs not installed from a package (MSIX) have no package name. */
#define APPMODEL_ERROR_NO_PACKAGE 15700

WINAPI LONG k32_GetCurrentPackageFullName(UINT *len, WCHAR *name)
{
    if (len) *len = 0;
    return APPMODEL_ERROR_NO_PACKAGE;
}

WINAPI LONG k32_GetCurrentPackageId(UINT *len, BYTE *buf)
{
    if (len) *len = 0;
    return APPMODEL_ERROR_NO_PACKAGE;
}

WINAPI LONG k32_GetCurrentPackageFamilyName(UINT *len, WCHAR *name)
{
    if (len) *len = 0;
    return APPMODEL_ERROR_NO_PACKAGE;
}

WINAPI LONG k32_GetCurrentPackagePath(UINT *len, WCHAR *path)
{
    if (len) *len = 0;
    return APPMODEL_ERROR_NO_PACKAGE;
}

WINAPI LONG k32_GetPackageFamilyName(HANDLE process, UINT *len, WCHAR *name)
{
    if (len) *len = 0;
    return APPMODEL_ERROR_NO_PACKAGE;
}

/* Windows Error Reporting's hooks: there is no reporting service to
 * tell, so the module is noted as registered and nothing calls it. */
WINAPI LONG k32_WerRegisterRuntimeExceptionModule(const WCHAR *dll, void *ctx)
{
    return 0;
}

WINAPI LONG k32_WerUnregisterRuntimeExceptionModule(const WCHAR *dll, void *ctx)
{
    return 0;
}

WINAPI LONG k32_WerSetFlags(DWORD flags)
{
    return 0;
}

WINAPI LONG k32_WerRegisterMemoryBlock(void *p, DWORD n)
{
    return 0;
}

WINAPI LONG k32_WerRegisterAppLocalDump(const WCHAR *dir)
{
    return 0;
}

/* IsBadReadPtr: whether any byte of the range can't be read */
WINAPI BOOL k32_IsBadReadPtr(const void *p, ULONG_PTR n)
{
    if (!n) return FALSE;
    if (!p) return TRUE;
    WINAPI SIZE_T k32_VirtualQuery(const void *addr, void *m, SIZE_T len);
    struct {
        void *base, *alloc_base;
        DWORD alloc_protect;
        WORD partition, pad;
        SIZE_T size;
        DWORD state, protect, type, pad2;
    } m;
    for (uintptr_t a = (uintptr_t)p & ~0xfffull; a < (uintptr_t)p + n; a += 0x1000) {
        if (!k32_VirtualQuery((void *)a, &m, sizeof m)) return TRUE;
        if (m.state && (m.protect & 0x101)) return TRUE;        /* PAGE_NOACCESS, PAGE_GUARD */
        if (!m.state && !w64_module_at((void *)a)) {
            /* not one of winrun's regions: ask the kernel whether it's mapped */
            unsigned char v;
            if (mincore((void *)a, 0x1000, &v) < 0) return TRUE;
        }
    }
    return FALSE;
}

WINAPI BOOL k32_IsBadWritePtr(void *p, ULONG_PTR n)
{
    return k32_IsBadReadPtr(p, n);
}

WINAPI BOOL k32_IsBadCodePtr(const void *p)
{
    return k32_IsBadReadPtr(p, 1);
}

/* The processors, as GetLogicalProcessorInformationEx lists them: each a
 * core of its own in one package, one NUMA node, one group. */
enum { REL_CORE = 0, REL_NUMA = 1, REL_CACHE = 2, REL_PACKAGE = 3, REL_GROUP = 4, REL_ALL = 0xffff };

static uint8_t *lpi_head(uint8_t *p, DWORD rel, DWORD size)
{
    memset(p, 0, size);
    memcpy(p, &rel, 4);
    memcpy(p + 4, &size, 4);
    return p + 8;
}

/* one GROUP_AFFINITY: mask, group 0 */
static void group_affinity(uint8_t *p, uint64_t mask)
{
    memcpy(p, &mask, 8);
}

WINAPI BOOL k32_GetLogicalProcessorInformationEx(DWORD rel, uint8_t *buf, DWORD *len)
{
    if (!len) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > 64) ncpu = 64;
    uint64_t all = ncpu == 64 ? ~0ull : (1ull << ncpu) - 1;
    int core = rel == REL_ALL || rel == REL_CORE, numa = rel == REL_ALL || rel == REL_NUMA;
    int pkg = rel == REL_ALL || rel == REL_PACKAGE, grp = rel == REL_ALL || rel == REL_GROUP;
    int cache = rel == REL_ALL || rel == REL_CACHE;
    DWORD need = (core ? 48 * (DWORD)ncpu : 0) + (numa ? 48 : 0) + (pkg ? 48 : 0) + (grp ? 80 : 0) +
                 (cache ? 56 * (3 * (DWORD)ncpu + 1) : 0);
    if (!buf || *len < need) {
        *len = need;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    uint8_t *p = buf;
    if (core)
        for (long i = 0; i < ncpu; i++) {
            uint8_t *r = lpi_head(p, REL_CORE, 48);
            r[22] = 1;                          /* GroupCount (Flags 0: one thread per core) */
            group_affinity(r + 24, 1ull << i);
            p += 48;
        }
    if (cache) {
        /* L1 data and instructions and L2 per core, L3 shared */
        static const struct { BYTE level; WORD line; DWORD size; DWORD type; } kinds[] = {
            {1, 64, 32 << 10, 2}, {1, 64, 32 << 10, 1}, {2, 64, 512 << 10, 0}, {3, 64, 16 << 20, 0}};
        for (long i = 0; i <= 3 * ncpu; i++) {
            int k = i == 3 * ncpu ? 3 : (int)(i % 3);
            uint8_t *r = lpi_head(p, REL_CACHE, 56);
            r[0] = kinds[k].level;
            r[1] = 8;                           /* Associativity */
            memcpy(r + 2, &kinds[k].line, 2);
            memcpy(r + 4, &kinds[k].size, 4);
            memcpy(r + 8, &kinds[k].type, 4);   /* CacheUnified 0, Instruction 1, Data 2 */
            r[30] = 1;                          /* GroupCount */
            group_affinity(r + 32, k == 3 ? all : 1ull << (i / 3));
            p += 56;
        }
    }
    if (pkg) {
        uint8_t *r = lpi_head(p, REL_PACKAGE, 48);
        r[22] = 1;
        group_affinity(r + 24, all);
        p += 48;
    }
    if (numa) {
        uint8_t *r = lpi_head(p, REL_NUMA, 48);
        r[22] = 1;                              /* node 0, GroupCount */
        group_affinity(r + 24, all);
        p += 48;
    }
    if (grp) {
        uint8_t *r = lpi_head(p, REL_GROUP, 80);
        r[0] = 1;                               /* MaximumGroupCount */
        r[2] = 1;                               /* ActiveGroupCount */
        r[24] = (BYTE)ncpu;                     /* MaximumProcessorCount */
        r[25] = (BYTE)ncpu;                     /* ActiveProcessorCount */
        memcpy(r + 24 + 40, &all, 8);           /* ActiveProcessorMask */
        p += 80;
    }
    *len = need;
    return TRUE;
}

/* CPU sets: one per processor, all in group 0, node 0, one cache */
WINAPI BOOL k32_GetSystemCpuSetInformation(uint8_t *buf, ULONG len, ULONG *ret, HANDLE process, ULONG flags)
{
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > 64) ncpu = 64;
    ULONG need = 32 * (ULONG)ncpu;
    if (ret) *ret = need;
    if (!buf || len < need) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memset(buf, 0, need);
    for (long i = 0; i < ncpu; i++) {
        uint8_t *e = buf + 32 * i;
        DWORD size = 32, id = 0x100 + (DWORD)i;
        memcpy(e, &size, 4);            /* Size; Type 0: CpuSetInformation */
        memcpy(e + 8, &id, 4);
        e[14] = (uint8_t)i;             /* LogicalProcessorIndex */
        e[15] = (uint8_t)i;             /* CoreIndex */
    }
    return TRUE;
}

WINAPI BOOL k32_GetProcessDefaultCpuSets(HANDLE process, ULONG *ids, ULONG n, ULONG *count)
{
    if (count) *count = 0;              /* none chosen: every CPU */
    return TRUE;
}

WINAPI BOOL k32_SetProcessDefaultCpuSets(HANDLE process, const ULONG *ids, ULONG n) { return TRUE; }
WINAPI BOOL k32_SetThreadSelectedCpuSets(HANDLE thread, const ULONG *ids, ULONG n) { return TRUE; }

/* the old form: cores, the package and the NUMA node */
WINAPI BOOL k32_GetLogicalProcessorInformation(uint8_t *buf, DWORD *len)
{
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > 64) ncpu = 64;
    uint64_t all = ncpu == 64 ? ~0ull : (1ull << ncpu) - 1;
    DWORD need = 32 * ((DWORD)ncpu + 2);
    if (!len) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!buf || *len < need) {
        *len = need;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memset(buf, 0, need);
    for (long i = 0; i <= ncpu + 1; i++) {
        uint8_t *e = buf + 32 * i;
        uint64_t mask = i < ncpu ? 1ull << i : all;
        DWORD rel = i < ncpu ? REL_CORE : i == ncpu ? REL_PACKAGE : REL_NUMA;
        memcpy(e, &mask, 8);
        memcpy(e + 8, &rel, 4);
    }
    *len = need;
    return TRUE;
}
