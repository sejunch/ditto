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
    int fd = h_fd(h);
    if (fd < 0) return TRUE;       /* not a file: Ditto keeps nothing else to inherit */
    if (mask & HANDLE_FLAG_INHERIT) {
        int f = fcntl(fd, F_GETFD);
        if (f < 0) return fail_errno();
        f = flags & HANDLE_FLAG_INHERIT ? f & ~FD_CLOEXEC : f | FD_CLOEXEC;
        if (fcntl(fd, F_SETFD, f) < 0) return fail_errno();
    }
    return TRUE;
}

WINAPI BOOL k32_GetHandleInformation(HANDLE h, DWORD *flags)
{
    if (!flags) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int fd = h_fd(h);
    *flags = 0;
    if (fd >= 0) {
        int f = fcntl(fd, F_GETFD);
        if (f < 0) return fail_errno();
        if (!(f & FD_CLOEXEC)) *flags |= HANDLE_FLAG_INHERIT;
    }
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
