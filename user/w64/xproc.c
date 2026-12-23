/*
 * xproc.c: Windows objects that more than one winrun process sees.
 *
 * Each Windows program is a winrun process of its own, with its own
 * handle table.  Windows programs that start each other (a browser and
 * its content processes, an installer and its helpers) pass objects from
 * one to the other in three ways, all of which are here:
 *
 *   - inheritance: CreateProcess with bInheritHandles gives the child
 *     every inheritable handle (or those in the PROC_THREAD_ATTRIBUTE_
 *     HANDLE_LIST), under the same values.  The child's winrun gets the
 *     fds over exec and the list in WINRUN_HANDLES, and installs them
 *     before the program starts.
 *   - DuplicateHandle into or out of another process.  Every winrun
 *     process runs an agent, a thread that listens on a Unix socket named
 *     after its pid; another process asks it to give a handle's object
 *     (the fd comes with SCM_RIGHTS) or to take one and answer the new
 *     handle's value.
 *   - names: events, mutexes, semaphores and file mappings made with a
 *     name, and named pipes, can be opened by name from any process.
 *
 * The registry is a file every winrun process maps (WINRUN_OBJDIR, or
 * /tmp/winrun-UID/objects).  It lists the processes, the objects and
 * their names.  An event, mutex or semaphore that another process may
 * see keeps its state there, changed under one lock that all processes
 * share; a change rings the "bell" (a shared futex) of every other
 * process that uses the object, whose watcher thread then wakes its
 * waiting threads to look again.  Objects with an fd (files, pipes,
 * mappings) don't need the registry: their fd is the object, and passing
 * it passes the object.  The registry only names them, and says which
 * processes hold them, to ask for the fd.
 *
 * A process that ends without saying so is found by the next process
 * that attaches (or by a watcher, now and then): its slot is cleared and
 * the objects only it used are freed.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "w64.h"
#include "handle.h"
#include "xproc.h"

#define XS_MAGIC 0x31505857u        /* "WXP1": this layout */
#define XS_PROCS 256
#define XS_OBJS 4096
#define XS_NAMES 1024
#define XS_NAMELEN 260

struct xs_proc {
    int32_t pid;            /* 0 for a free slot */
    uint32_t bell;          /* a futex: rung when an object it uses changes */
    uint64_t start;         /* its start time (/proc/PID/stat), to tell a pid used again */
    uint32_t pad[4];
};

struct xs_name {
    uint32_t obj;           /* the object's slot + 1; 0 for a free entry */
    uint16_t cls, len;
    WCHAR s[XS_NAMELEN];
};

struct xs_file {
    uint32_t magic, lock, lock_pid, waiters;
    uint32_t pad[1020];
    struct xs_proc procs[XS_PROCS];
    struct xs_obj objs[XS_OBJS];
    struct xs_name names[XS_NAMES];
};

static struct xs_file *F;
static int me = -1;                 /* this process's slot */
static uint16_t luse[XS_OBJS];      /* how many of this process's objects use each slot */
static char dir[80];          /* short enough for a socket path in it */
static pthread_once_t attach_once = PTHREAD_ONCE_INIT;
static void (*poke)(void);

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1

/* not FUTEX_PRIVATE_FLAG: the words are in memory shared between processes */
static long sfutex(uint32_t *a, int op, uint32_t v, const struct timespec *ts)
{
    return syscall(SYS_futex, a, op, v, ts, NULL, 0);
}

static int objdir(void)
{
    if (dir[0]) return 1;
    const char *d = getenv("WINRUN_OBJDIR");
    char buf[sizeof dir];
    if (d && *d) snprintf(buf, sizeof buf, "%s", d);
    else snprintf(buf, sizeof buf, "/tmp/winrun-%u", (unsigned)getuid());
    if (mkdir(buf, 0700) < 0 && errno != EEXIST) return 0;
    struct stat st;
    if (stat(buf, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) return 0;
    memcpy(dir, buf, sizeof dir);
    return 1;
}

/* a process's start time, field 22 of /proc/PID/stat; 0 if unknown */
static uint64_t proc_start(pid_t pid)
{
    char path[48], buf[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    char *p = strrchr(buf, ')');
    if (!p) return 0;
    /* field 3 follows ") "; the start time is field 22 */
    p += 2;
    for (int f = 3; f < 22 && p; f++) {
        p = strchr(p, ' ');
        if (p) p++;
    }
    return p ? strtoull(p, NULL, 10) : 0;
}

static int alive(const struct xs_proc *p)
{
    if (!p->pid) return 0;
    if (kill(p->pid, 0) < 0 && errno == ESRCH) return 0;
    if (p->start) {
        uint64_t s = proc_start(p->pid);
        if (s && s != p->start) return 0;       /* another process under the same pid */
    }
    return 1;
}

/* ---- the lock ---- */

void xs_lock(void)
{
    uint32_t tid = (uint32_t)syscall(SYS_gettid);
    struct timespec ts = {0, 2000000};
    for (int n = 0;; n++) {
        uint32_t cur = 0;
        if (__atomic_compare_exchange_n(&F->lock, &cur, tid, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            F->lock_pid = (uint32_t)getpid();
            return;
        }
        if (n < 64) {
            sched_yield();
            continue;
        }
        if (n % 256 == 0) {
            /* a process that died holding it: take it over */
            uint32_t pid = __atomic_load_n(&F->lock_pid, __ATOMIC_RELAXED);
            if (pid && kill((pid_t)pid, 0) < 0 && errno == ESRCH &&
                __atomic_compare_exchange_n(&F->lock, &cur, tid, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                F->lock_pid = (uint32_t)getpid();
                return;
            }
        }
        __atomic_add_fetch(&F->waiters, 1, __ATOMIC_SEQ_CST);
        sfutex(&F->lock, FUTEX_WAIT, cur, &ts);
        __atomic_sub_fetch(&F->waiters, 1, __ATOMIC_SEQ_CST);
    }
}

void xs_unlock(void)
{
    F->lock_pid = 0;
    __atomic_store_n(&F->lock, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&F->waiters, __ATOMIC_SEQ_CST)) sfutex(&F->lock, FUTEX_WAKE, 1, NULL);
}

struct xs_obj *xs_obj(int slot)
{
    return &F->objs[slot];
}

/* ---- objects and names (with the lock held) ---- */

static int bit(const uint64_t *m, int i) { return (m[i / 64] >> (i % 64)) & 1; }
static void bit_set(uint64_t *m, int i) { m[i / 64] |= 1ull << (i % 64); }
static void bit_clear(uint64_t *m, int i) { m[i / 64] &= ~(1ull << (i % 64)); }
static int bits_none(const uint64_t *m) { return !(m[0] | m[1] | m[2] | m[3]); }

static void obj_free_locked(int slot)
{
    struct xs_obj *o = &F->objs[slot];
    if (o->name) memset(&F->names[o->name - 1], 0, sizeof F->names[0]);
    uint32_t gen = o->gen;
    memset(o, 0, sizeof *o);
    o->gen = gen + 1;
}

static void drop_locked(int slot, int proc)
{
    struct xs_obj *o = &F->objs[slot];
    bit_clear(o->users, proc);
    if (o->kind && bits_none(o->users)) obj_free_locked(slot);
}

static void unlink_agent(pid_t pid)
{
    char p[sizeof dir + 24];
    snprintf(p, sizeof p, "%s/a%d", dir, (int)pid);
    unlink(p);
}

/* forget the processes that have ended */
static void cleanup_locked(void)
{
    for (int i = 0; i < XS_PROCS; i++) {
        struct xs_proc *p = &F->procs[i];
        if (!p->pid || i == me || alive(p)) continue;
        for (int s = 0; s < XS_OBJS; s++)
            if (F->objs[s].kind && bit(F->objs[s].users, i)) drop_locked(s, i);
        unlink_agent(p->pid);
        memset(p, 0, sizeof *p);
    }
}

/* the agents' sockets of processes that ended without removing theirs */
static void sweep_agents(void)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] != 'a' || de->d_name[1] < '1' || de->d_name[1] > '9') continue;
        char *end;
        long pid = strtol(de->d_name + 1, &end, 10);
        if (*end || pid <= 0) continue;
        if (kill((pid_t)pid, 0) < 0 && errno == ESRCH) unlink_agent((pid_t)pid);
    }
    closedir(d);
}

static int name_eq(const struct xs_name *n, int cls, const WCHAR *s, size_t len)
{
    return n->obj && n->cls == cls && n->len == len && !memcmp(n->s, s, len * sizeof(WCHAR));
}

static int find_locked(int cls, const WCHAR *name)
{
    size_t len = wlen(name);
    if (len >= XS_NAMELEN) return -1;
    for (int i = 0; i < XS_NAMES; i++)
        if (name_eq(&F->names[i], cls, name, len)) return (int)F->names[i].obj - 1;
    return -1;
}

static void use_locked(int slot)
{
    if (!luse[slot]++) bit_set(F->objs[slot].users, me);
}

/* ---- attaching ---- */

static void *watcher(void *arg);

static void attach(void)
{
    if (!objdir()) return;
    char path[sizeof dir + 16];
    snprintf(path, sizeof path, "%s/objects", dir);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) < 0 || ((size_t)st.st_size < sizeof *F && ftruncate(fd, sizeof *F) < 0)) {
        close(fd);
        return;
    }
    struct xs_file *f = mmap(NULL, sizeof *f, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (f == MAP_FAILED) return;
    uint32_t zero = 0;
    __atomic_compare_exchange_n(&f->magic, &zero, XS_MAGIC, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    if (f->magic != XS_MAGIC) {
        munmap(f, sizeof *f);       /* another layout: no sharing */
        return;
    }
    F = f;
    pid_t pid = getpid();
    uint64_t start = proc_start(pid);
    xs_lock();
    /* a parent may have made our slot already (xs_preregister) */
    for (int i = 0; i < XS_PROCS && me < 0; i++)
        if (F->procs[i].pid == pid) me = i;
    if (me < 0) {
        cleanup_locked();
        for (int i = 0; i < XS_PROCS && me < 0; i++)
            if (!F->procs[i].pid) me = i;
        if (me >= 0) memset(&F->procs[me], 0, sizeof F->procs[me]);
    }
    if (me >= 0) {
        F->procs[me].pid = pid;
        F->procs[me].start = start;
    }
    xs_unlock();
    if (me < 0) {
        F = NULL;
        munmap(f, sizeof *f);
        return;
    }
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 64 << 10);
    pthread_create(&t, &a, watcher, NULL);
    pthread_attr_destroy(&a);
}

int xs_ready(void)
{
    pthread_once(&attach_once, attach);
    return F != NULL;
}

void xs_set_poke(void (*fn)(void))
{
    poke = fn;
}

/* Wait for the bell; wake this process's waiters when it rings.  Now
 * and then, look for processes that have ended. */
static void *watcher(void *arg)
{
    uint32_t *bell = &F->procs[me].bell;
    uint32_t last = __atomic_load_n(bell, __ATOMIC_ACQUIRE);
    int quiet = 0;
    for (;;) {
        struct timespec ts = {2, 0};
        sfutex(bell, FUTEX_WAIT, last, &ts);
        uint32_t v = __atomic_load_n(bell, __ATOMIC_ACQUIRE);
        if (v != last) {
            last = v;
            if (poke) poke();
            quiet = 0;
        } else if (++quiet % 8 == 0) {
            xs_lock();
            cleanup_locked();
            xs_unlock();
            sweep_agents();
        }
    }
    return NULL;
}

/* ---- objects ---- */

/* "Local\\x" is "x": this session's name space is the only one */
static const WCHAR *local_name(int cls, const WCHAR *n)
{
    static const char pre[] = "Local\\";
    if (!n || cls != XS_CLS_OBJECT) return n;
    for (int i = 0; pre[i]; i++)
        if (n[i] != (WCHAR)pre[i]) return n;
    return n + sizeof pre - 1;
}

int xs_create(uint32_t kind, int cls, const WCHAR *name, int *existed, uint32_t *gen, const int32_t *init)
{
    *existed = 0;
    name = local_name(cls, name);
    if (!xs_ready()) return -1;
    if (name && !*name) name = NULL;
    if (name && wlen(name) >= XS_NAMELEN) return -1;
    xs_lock();
    int slot = -1;
    if (name && (slot = find_locked(cls, name)) >= 0) {
        if (F->objs[slot].kind != kind) {
            xs_unlock();
            return -2;
        }
        *existed = 1;
    } else {
        int ni = -1;
        if (name) {
            for (int i = 0; i < XS_NAMES && ni < 0; i++)
                if (!F->names[i].obj) ni = i;
            if (ni < 0) {
                cleanup_locked();
                for (int i = 0; i < XS_NAMES && ni < 0; i++)
                    if (!F->names[i].obj) ni = i;
            }
        }
        for (int i = 0; i < XS_OBJS && slot < 0; i++)
            if (!F->objs[i].kind) slot = i;
        if (slot < 0 || (name && ni < 0)) {
            xs_unlock();
            return -1;
        }
        struct xs_obj *o = &F->objs[slot];
        uint32_t g = o->gen;
        memset(o, 0, sizeof *o);
        o->gen = g + 1;
        o->kind = kind;
        if (init) memcpy(o->v, init, sizeof o->v);
        if (name) {
            struct xs_name *n = &F->names[ni];
            n->cls = (uint16_t)cls;
            n->len = (uint16_t)wlen(name);
            memcpy(n->s, name, n->len * sizeof(WCHAR));
            n->obj = slot + 1;
            o->name = ni + 1;
        }
        luse[slot] = 0;
    }
    use_locked(slot);
    *gen = F->objs[slot].gen;
    xs_unlock();
    return slot;
}

int xs_open(uint32_t kind, int cls, const WCHAR *name, uint32_t *gen)
{
    name = local_name(cls, name);
    if (!name || !*name || !xs_ready()) return -1;
    xs_lock();
    int slot = find_locked(cls, name);
    if (slot >= 0 && kind && F->objs[slot].kind != kind) slot = -2;
    if (slot >= 0) {
        use_locked(slot);
        *gen = F->objs[slot].gen;
    }
    xs_unlock();
    return slot;
}

int xs_find(int cls, const WCHAR *name)
{
    name = local_name(cls, name);
    if (!name || !*name || !xs_ready()) return -1;
    xs_lock();
    int slot = find_locked(cls, name);
    xs_unlock();
    return slot;
}

int xs_use(int slot, uint32_t gen)
{
    if (slot < 0 || slot >= XS_OBJS || !xs_ready()) return -1;
    xs_lock();
    int ok = F->objs[slot].kind && F->objs[slot].gen == gen;
    if (ok) use_locked(slot);
    xs_unlock();
    return ok ? 0 : -1;
}

void xs_unuse(int slot)
{
    if (!F || slot < 0 || slot >= XS_OBJS) return;
    xs_lock();
    if (luse[slot] && !--luse[slot]) drop_locked(slot, me);
    xs_unlock();
}

void xs_ring_locked(int slot)
{
    const uint64_t *u = F->objs[slot].users;
    for (int i = 0; i < XS_PROCS; i++) {
        if (i == me || !bit(u, i)) continue;
        __atomic_add_fetch(&F->procs[i].bell, 1, __ATOMIC_RELEASE);
        sfutex(&F->procs[i].bell, FUTEX_WAKE, 0x7fffffff, NULL);
    }
}

int xs_holders(int slot, pid_t *pids, int max)
{
    if (!xs_ready()) return 0;
    int n = 0;
    xs_lock();
    for (int i = 0; i < XS_PROCS && n < max; i++)
        if (i != me && bit(F->objs[slot].users, i) && F->procs[i].pid) pids[n++] = F->procs[i].pid;
    xs_unlock();
    return n;
}

void xs_preregister(pid_t pid, const int *slots, const uint32_t *gens, int n)
{
    if (!n || !xs_ready()) return;
    xs_lock();
    int p = -1;
    for (int i = 0; i < XS_PROCS && p < 0; i++)
        if (F->procs[i].pid == pid) p = i;
    if (p < 0) {
        for (int i = 0; i < XS_PROCS && p < 0; i++)
            if (!F->procs[i].pid) p = i;
        if (p >= 0) {
            memset(&F->procs[p], 0, sizeof F->procs[p]);
            F->procs[p].pid = pid;
            F->procs[p].start = proc_start(pid);
        }
    }
    for (int k = 0; p >= 0 && k < n; k++) {
        struct xs_obj *o = &F->objs[slots[k]];
        if (o->kind && o->gen == gens[k]) bit_set(o->users, p);
    }
    xs_unlock();
}

/* ---- handles, described for another process ----
 *
 *   H_FILE      the fd; hflags
 *   H_MAPPING   the fd; a = size, b = protection (mem.c)
 *   H_EVENT, H_MUTEX, H_SEMAPHORE
 *               a = registry slot, b = its generation (sync.c)
 *   H_PROCESS   a = pid
 */

int xp_export(HANDLE h, struct xfer *x, int *fd)
{
    *fd = -1;
    memset(x, 0, sizeof *x);
    if (h == PSEUDO_PROCESS) {
        x->kind = H_PROCESS;
        x->a = getpid();
        return 0;
    }
    struct handle *e = h_get(h, H_FREE);
    if (!e) return ERROR_INVALID_HANDLE;
    x->kind = e->kind;
    x->hflags = e->flags & ~(HF_INHERIT | HF_PROTECT);
    switch (e->kind) {
    case H_FILE:
        if (e->fd < 0) return ERROR_NOT_SUPPORTED;
        *fd = fcntl(e->fd, F_DUPFD_CLOEXEC, 3);
        return *fd < 0 ? errno_to_win(errno) : 0;
    case H_MAPPING:
        return w64_mapping_export(e->obj, x, fd);
    case H_EVENT:
    case H_MUTEX:
    case H_SEMAPHORE:
        return w64_sync_export(e, x);
    case H_PROCESS:
        x->a = w64_proc_pid(e->obj);
        return 0;
    default:
        return ERROR_NOT_SUPPORTED;
    }
}

HANDLE xp_import(const struct xfer *x, int fd, HANDLE at, int inherit)
{
    void *obj = NULL;
    int hfd = -1;
    switch (x->kind) {
    case H_FILE:
        if (fd < 0) return NULL;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        hfd = fd;
        break;
    case H_MAPPING:
        if (fd < 0) return NULL;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        obj = w64_mapping_import(x, fd);
        if (!obj) return NULL;
        break;
    case H_EVENT:
    case H_MUTEX:
    case H_SEMAPHORE:
        if (fd >= 0) close(fd);
        obj = w64_sync_import(x);
        if (!obj) return NULL;
        break;
    case H_PROCESS:
        if (fd >= 0) close(fd);
        obj = w64_proc_import((pid_t)x->a);
        if (!obj) return NULL;
        break;
    default:
        if (fd >= 0) close(fd);
        return NULL;
    }
    int flags = (int)x->hflags | (inherit ? HF_INHERIT : 0);
    HANDLE h = h_install(at, (enum h_kind)x->kind, obj, hfd, flags);
    if (!h) {
        if (hfd >= 0) close(hfd);
        struct wobj *o = obj;
        if (o && !__atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST) && o->destroy) o->destroy(o);
    }
    return h;
}

/* ---- inheritance ---- */

int xp_inherit_prepare(const HANDLE *only, int nonly, struct xp_inh **out)
{
    HANDLE all[1024];
    int n = h_inheritable(all, 1024);
    struct xp_inh *v = calloc(n ? n : 1, sizeof *v);
    int k = 0;
    for (int i = 0; v && i < n; i++) {
        if (only) {
            int listed = 0;
            for (int j = 0; j < nonly && !listed; j++) listed = only[j] == all[i];
            if (!listed) continue;
        }
        v[k].h = all[i];
        if (xp_export(all[i], &v[k].x, &v[k].fd)) continue;
        k++;
    }
    *out = v;
    return k;
}

/* After fork, in the child: the fds where exec keeps them, and the list
 * for the child's winrun.  No malloc here. */
void xp_inherit_child(struct xp_inh *v, int n, char *buf, size_t cap)
{
    size_t len = 0;
    buf[0] = 0;
    for (int i = 0; i < n; i++) {
        int fd = -1;
        if (v[i].fd >= 0 && (fd = fcntl(v[i].fd, F_DUPFD, 3)) < 0) continue;
        int w = snprintf(buf + len, cap - len, "%lu:%u:%u:%d:%lld:%lld:%lld;", (unsigned long)(uintptr_t)v[i].h,
                         v[i].x.kind, v[i].x.hflags, fd, (long long)v[i].x.a, (long long)v[i].x.b,
                         (long long)v[i].x.c);
        if (w < 0 || (size_t)w >= cap - len) break;
        len += w;
    }
}

void xp_inherit_parent(pid_t pid, struct xp_inh *v, int n)
{
    int slots[n ? n : 1];
    uint32_t gens[n ? n : 1];
    int k = 0;
    for (int i = 0; i < n; i++) {
        uint32_t kd = v[i].x.kind;
        if (kd == H_EVENT || kd == H_MUTEX || kd == H_SEMAPHORE) {
            slots[k] = (int)v[i].x.a;
            gens[k++] = (uint32_t)v[i].x.b;
        }
    }
    xs_preregister(pid, slots, gens, k);
}

void xp_inherit_free(struct xp_inh *v, int n)
{
    for (int i = 0; i < n; i++)
        if (v[i].fd >= 0) close(v[i].fd);
    free(v);
}

/* ---- the agent ---- */

enum { OP_PULL = 1, OP_PUSH, OP_PIPE, OP_OBJECT };

struct xa_req {
    uint32_t op, handle, close, inherit;
    int32_t slot;
    uint32_t gen;
    struct xfer x;
    uint32_t namelen;
    WCHAR name[XS_NAMELEN];
};

struct xa_rep {
    uint32_t err, handle;
    struct xfer x;
};

static int send_with_fd(int s, const void *buf, size_t n, int fd)
{
    struct iovec io = {(void *)buf, n};
    union {
        char b[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } c;
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1};
    if (fd >= 0) {
        memset(&c, 0, sizeof c);
        m.msg_control = c.b;
        m.msg_controllen = sizeof c.b;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &fd, sizeof fd);
    }
    ssize_t r;
    do r = sendmsg(s, &m, MSG_NOSIGNAL);
    while (r < 0 && errno == EINTR);
    return r == (ssize_t)n ? 0 : -1;
}

/* the whole message, and the fd that came with it (or -1) */
static int recv_with_fd(int s, void *buf, size_t n, int *fd)
{
    *fd = -1;
    size_t got = 0;
    while (got < n) {
        struct iovec io = {(char *)buf + got, n - got};
        union {
            char b[CMSG_SPACE(sizeof(int) * 4)];
            struct cmsghdr align;
        } c;
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = c.b, .msg_controllen = sizeof c.b};
        ssize_t r = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
            if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
            int nfd = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < nfd; i++) {
                int f;
                memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
                if (*fd < 0) *fd = f;
                else close(f);
            }
        }
        got += (size_t)r;
    }
    return 0;
}

static int agent_fd = -1;
static pid_t agent_pid;

static void serve(int c)
{
    struct xa_req q;
    int fd;
    if (recv_with_fd(c, &q, sizeof q, &fd) < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    struct xa_rep r;
    memset(&r, 0, sizeof r);
    int out = -1;
    switch (q.op) {
    case OP_PULL: {
        HANDLE h = (HANDLE)(uintptr_t)q.handle;
        r.err = xp_export(h, &r.x, &out);
        if (!r.err && q.close) h_close(h);
        break;
    }
    case OP_PUSH: {
        HANDLE h = xp_import(&q.x, fd, NULL, q.inherit);
        fd = -1;
        if (h) r.handle = (uint32_t)(uintptr_t)h;
        else r.err = ERROR_INVALID_HANDLE;
        break;
    }
    case OP_PIPE:
        q.name[q.namelen < XS_NAMELEN ? q.namelen : XS_NAMELEN - 1] = 0;
        r.err = w64_pipe_take(q.name, &out, &r.x.hflags);
        break;
    case OP_OBJECT:
        r.err = xs_use(q.slot, q.gen) ? ERROR_FILE_NOT_FOUND : (uint32_t)w64_mapping_by_slot(q.slot, &r.x, &out);
        if (r.err != ERROR_FILE_NOT_FOUND) xs_unuse(q.slot);
        break;
    default:
        r.err = ERROR_INVALID_FUNCTION;
    }
    if (fd >= 0) close(fd);
    send_with_fd(c, &r, sizeof r, out);
    if (out >= 0) close(out);
}

static void *agent(void *arg)
{
    /* the agent calls winrun's functions, which keep the last error in the TEB */
    struct teb *t = w64_new_teb(NULL, NULL);
    if (t) w64_set_gs(t);
    for (;;) {
        int c = accept4(agent_fd, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            break;
        }
        struct timeval tv = {5, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        serve(c);
        close(c);
    }
    return NULL;
}

static void agent_start(void)
{
    if (!objdir()) return;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if ((size_t)snprintf(a.sun_path, sizeof a.sun_path, "%s/a%d", dir, (int)getpid()) >= sizeof a.sun_path) return;
    sweep_agents();
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    unlink(a.sun_path);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 16) < 0) {
        close(s);
        return;
    }
    agent_fd = s;
    agent_pid = getpid();
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256 << 10);
    if (pthread_create(&t, &at, agent, NULL)) {
        close(s);
        agent_fd = -1;
        unlink(a.sun_path);
    }
    pthread_attr_destroy(&at);
}

/* Is the process alive and a winrun (its program is named winrun), or
 * can't that be told? */
static int starting_winrun(pid_t pid)
{
    if (kill(pid, 0) < 0 && errno == ESRCH) return 0;
    char path[48], buf[256];
    snprintf(path, sizeof path, "/proc/%d/cmdline", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 1;
    buf[n] = 0;
    const char *base = strrchr(buf, '/');
    base = base ? base + 1 : buf;
    return !strcmp(base, "winrun");
}

/* one request to another process's agent */
static int ask(pid_t pid, struct xa_req *q, int fd, struct xa_rep *r, int *rfd)
{
    *rfd = -1;
    if (pid == getpid()) return ERROR_INVALID_PARAMETER;
    if (!objdir()) return ERROR_ACCESS_DENIED;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s/a%d", dir, (int)pid);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return errno_to_win(errno);
    struct timeval tv = {10, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int err = 0;
    /* A child that is still starting has no agent yet: wait for it, as
     * long as it is a winrun (up to 10 s) */
    int cr;
    for (int tries = 0; (cr = connect(s, (struct sockaddr *)&a, sizeof a)) < 0 && tries < 1000; tries++) {
        if ((errno != ENOENT && errno != ECONNREFUSED) || !starting_winrun(pid)) break;
        if (errno == ECONNREFUSED) {
            /* a socket file left by an earlier process with the same pid, or the
             * agent between bind and listen: a fresh socket for the next try */
            close(s);
            if ((s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0) return errno_to_win(errno);
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        }
        struct timespec ts = {0, 10000000};
        nanosleep(&ts, NULL);
    }
    if (cr < 0) err = ERROR_ACCESS_DENIED;    /* not a winrun, or gone */
    else if (send_with_fd(s, q, sizeof *q, fd) < 0 || recv_with_fd(s, r, sizeof *r, rfd) < 0) err = ERROR_ACCESS_DENIED;
    else err = (int)r->err;
    close(s);
    if (err && *rfd >= 0) {
        close(*rfd);
        *rfd = -1;
    }
    return err;
}

int xa_pull(pid_t pid, HANDLE h, int close_source, struct xfer *x, int *fd)
{
    struct xa_req q;
    memset(&q, 0, sizeof q);
    q.op = OP_PULL;
    q.handle = (uint32_t)(uintptr_t)h;
    q.close = close_source;
    struct xa_rep r;
    int err = ask(pid, &q, -1, &r, fd);
    if (!err) *x = r.x;
    return err;
}

int xa_push(pid_t pid, const struct xfer *x, int fd, int inherit, HANDLE *out)
{
    struct xa_req q;
    memset(&q, 0, sizeof q);
    q.op = OP_PUSH;
    q.x = *x;
    q.inherit = inherit;
    struct xa_rep r;
    int rfd;
    int err = ask(pid, &q, fd, &r, &rfd);
    if (rfd >= 0) close(rfd);
    if (!err) *out = (HANDLE)(uintptr_t)r.handle;
    return err;
}

int xa_pipe(pid_t pid, const WCHAR *key, int *fd, uint32_t *hflags)
{
    struct xa_req q;
    memset(&q, 0, sizeof q);
    q.op = OP_PIPE;
    size_t n = wlen(key);
    if (n >= XS_NAMELEN) return ERROR_INVALID_NAME;
    memcpy(q.name, key, n * sizeof(WCHAR));
    q.namelen = (uint32_t)n;
    struct xa_rep r;
    int err = ask(pid, &q, -1, &r, fd);
    if (!err && *fd < 0) err = ERROR_PIPE_BUSY;
    if (!err) *hflags = r.x.hflags;
    return err;
}

int xa_object(pid_t pid, int slot, uint32_t gen, struct xfer *x, int *fd)
{
    struct xa_req q;
    memset(&q, 0, sizeof q);
    q.op = OP_OBJECT;
    q.slot = slot;
    q.gen = gen;
    struct xa_rep r;
    int err = ask(pid, &q, -1, &r, fd);
    if (!err) *x = r.x;
    return err;
}

/* ---- the start and the end of a winrun process ---- */

void w64_xproc_init(void)
{
    const char *s = getenv("WINRUN_HANDLES");
    if (s) {
        char *copy = strdup(s);
        unsetenv("WINRUN_HANDLES");
        for (char *p = copy, *e; p && *p; p = e) {
            e = strchr(p, ';');
            if (e) *e++ = 0;
            unsigned long v;
            unsigned kind, hflags;
            int fd;
            long long a, b, c;
            if (sscanf(p, "%lu:%u:%u:%d:%lld:%lld:%lld", &v, &kind, &hflags, &fd, &a, &b, &c) != 7) continue;
            struct xfer x = {kind, hflags, a, b, c};
            if (!xp_import(&x, fd, (HANDLE)(uintptr_t)v, 1) && fd >= 0) close(fd);
        }
        free(copy);
    }
    const char *std = getenv("WINRUN_STD");
    if (std) {
        unsigned long v[3];
        if (sscanf(std, "%lu,%lu,%lu", &v[0], &v[1], &v[2]) == 3)
            for (int i = 0; i < 3; i++)
                if (v[i] && h_get((HANDLE)(uintptr_t)v[i], H_FREE)) h_set_std(i, (HANDLE)(uintptr_t)v[i]);
        unsetenv("WINRUN_STD");
    }
    agent_start();
}

void w64_xproc_exit(void)
{
    if (agent_fd >= 0 && agent_pid == getpid()) unlink_agent(agent_pid);
    if (F && me >= 0) {
        xs_lock();
        for (int s = 0; s < XS_OBJS; s++)
            if (F->objs[s].kind && bit(F->objs[s].users, me)) drop_locked(s, me);
        memset(&F->procs[me], 0, sizeof F->procs[me]);
        xs_unlock();
    }
}
