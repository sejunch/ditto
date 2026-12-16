/*
 * rr.c: deterministic record and replay of user processes.
 *
 * Recording writes down every input a process gets from outside its own
 * memory and registers; replay feeds the same inputs back, so the program
 * computes exactly what it computed before, instruction for instruction.
 * The inputs of a Ditto process are few:
 *
 *   system calls     the result, and every byte the kernel wrote into user
 *                    memory (copy_to_user and friends report them here)
 *   signals          delivered only where a system call returns, so the
 *                    point of delivery is a position in the event stream
 *   RDTSC/RDTSCP     CR4.TSD makes them fault; the #GP handler emulates
 *                    them (kernel/proc/uexc.c) and the value is an event
 *   AT_RANDOM        the 16 random bytes execve puts on the stack
 *   threads          only one recorded thread runs user code at a time;
 *                    the order in which they take turns is the event order
 *
 * Load addresses are fixed (exec.c), there is no vDSO, and RDRAND cannot
 * be intercepted (programs built against musl do not use it).
 *
 * Replay re-executes the program for real.  Most system calls are not
 * executed at all: their recorded result and memory writes are applied.
 * The ones that change the process image itself run for real (memory
 * maps, signal handlers and masks, thread creation, exit, execve) and
 * their results must come out the same.  The first difference stops the
 * replay with a message saying where.
 *
 * Threads take turns.  In a recording, the thread that holds the "token"
 * is the only one running user code; a thread gives it up when it enters
 * a system call that may block and takes it back before the call writes
 * to user memory or returns.  In a replay a thread waits at the "gate"
 * until the next event in the trace is its own.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/rr.h>
#include <uapi/ditto/rr.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/syscall.h>
#include <kernel/task.h>
#include <kernel/time.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <arch/cpu.h>
#include <arch/trap.h>
#include <lib/format.h>
#include <lib/string.h>
#include <stdarg.h>

#define RR_OUTBUF       (256u << 10)        /* recording: events gathered before a write */
#define RR_EVENT_MAX    (256u << 20)        /* largest single event */
#define RR_TRACE_MAX    (256u << 20)        /* largest trace a replay loads */

enum rr_state {
    RR_ARMED_RECORD = 1,    /* records from the next successful execve */
    RR_RECORDING,
    RR_ARMED_REPLAY,        /* replays from the next successful execve */
    RR_REPLAYING,
};

struct rr_session {
    bool replay;
    uint32_t flags;             /* DRR_REPLAY_* */
    spinlock_t lock;            /* holder, refs, the replay position */
    struct wait_queue wq;       /* threads waiting for the token or the gate */
    struct rr_task *holder;     /* thread allowed to run user code */
    int refs;                   /* threads attached */
    uint64_t events;            /* events written or replayed so far */

    /* recording */
    struct file *out;
    struct mutex io;
    uint8_t *buf;
    size_t len;
    int err;                    /* first write error: the trace is incomplete */
    struct file *std[2];        /* the program's first stdout and stderr */
    int status;                 /* wait status of the first process */
    bool root_natural;          /* it ended by an event (exit, a signal) */
    uint32_t root_pid;          /* its pid in the recording */

    /* replay */
    uint8_t *trace;
    size_t trace_len;
    size_t pos;                 /* offset of the next event */
    bool diverged;
    uint64_t stop_at;           /* debugger: stop once this many events are replayed */
    uint64_t watch, watch_len;  /* debugger: replayed writes to watch */
    uint64_t echo_from;         /* debugger: echo output from this event on */
    struct file *echo[2];       /* where the replay shows recorded output */
};

struct rr_task {
    struct rr_session *s;
    struct task *task;
    int state;
    uint32_t rec_tid;           /* this thread's id in the recording */
    uint32_t rec_pid;           /* its process's id in the recording */
    uint32_t parent_rec;        /* the thread that cloned it */
    bool real_wait;             /* replay: a vfork running for real */
    uint32_t last_type;         /* recording: its last event */
    uint64_t last_nr;
    bool in_sys;                /* recording a system call's memory writes */
    bool at_exit;               /* returning from a system call: signals allowed */
    sigset_t sync;              /* faults raised by the program itself */
    uint64_t nr, args[6];       /* the system call in progress */

    /* recording: the event being built */
    uint8_t *ev;
    size_t ev_len, ev_cap;
    uint32_t nwrites;
    size_t last_write;          /* offset of the last drr_write, for merging */
    uint8_t rnd[16];            /* AT_RANDOM of the first execve */
};

/* Text describing how the last replay ended, for DRR_OP_RESULT. */
static spinlock_t result_lock = SPINLOCK_INIT("rr result");
static char result[512];

static void set_result(const char *fmt, ...) __printf(1, 2);
static void set_result(const char *fmt, ...)
{
    char tmp[sizeof result];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    uint64_t f = spin_lock_irqsave(&result_lock);
    strlcpy(result, tmp, sizeof result);
    spin_unlock_irqrestore(&result_lock, f);
}

static inline uint64_t align8(uint64_t n) { return (n + 7) & ~7ull; }

static bool dying(struct task *t)
{
    return (t->group && t->group->exiting) || (t->pending.set & SIGBIT(SIGKILL));
}

static struct rr_task *me(void)
{
    return current->rr;
}

bool rr_replaying(struct task *t)
{
    return t->rr && t->rr->s->replay;
}

/* ---- sessions ---- */

static struct rr_session *session_new(bool replay)
{
    struct rr_session *s = kzalloc(sizeof *s);
    if (!s) return NULL;
    s->replay = replay;
    s->lock = (spinlock_t)SPINLOCK_INIT("rr session");
    wait_queue_init(&s->wq);
    mutex_init(&s->io);
    return s;
}

static struct rr_task *rr_task_new(struct rr_session *s, struct task *t, int state, uint32_t tid)
{
    struct rr_task *rt = kzalloc(sizeof *rt);
    if (!rt) return NULL;
    rt->s = s;
    rt->task = t;
    rt->state = state;
    rt->rec_tid = tid;
    uint64_t f = spin_lock_irqsave(&s->lock);
    s->refs++;
    spin_unlock_irqrestore(&s->lock, f);
    return rt;
}

/* ---- recording: writing the trace ---- */

static void out_write(struct rr_session *s, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len && !s->err) {
        int64_t n = vfs_write(s->out, p, len, false);
        if (n <= 0) { s->err = n < 0 ? (int)n : -EIO; break; }
        p += n;
        len -= (size_t)n;
    }
}

static void out_flush(struct rr_session *s)
{
    if (s->len) out_write(s, s->buf, s->len);
    s->len = 0;
}

/* Append one finished event.  Only the thread holding the token calls this,
 * so events reach the file in the order they happened. */
static void emit(struct rr_session *s, const void *ev, size_t size)
{
    mutex_lock(&s->io);
    if (!s->err) {
        /* a big event goes straight to the file, but only after the
         * events gathered before it, or the trace would be out of order */
        if (s->len + size > RR_OUTBUF || size > RR_OUTBUF / 2) out_flush(s);
        if (size > RR_OUTBUF / 2) out_write(s, ev, size);
        else {
            memcpy(s->buf + s->len, ev, size);
            s->len += size;
        }
        s->events++;
    }
    mutex_unlock(&s->io);
}

static void emit_small(struct rr_task *rt, uint32_t type, void *ev, size_t size, uint32_t flags)
{
    struct drr_event *h = ev;
    h->type = type;
    h->tid = rt->rec_tid;
    h->size = (uint32_t)size;
    h->flags = flags;
    rt->last_type = type;
    emit(rt->s, ev, size);
}

static int ev_reserve(struct rr_task *rt, size_t more)
{
    if (rt->ev_len + more <= rt->ev_cap) return 0;
    size_t cap = rt->ev_cap ? rt->ev_cap : 16384;
    while (cap < rt->ev_len + more) cap *= 2;
    if (cap > RR_EVENT_MAX) return -E2BIG;
    uint8_t *n = vmalloc(cap);
    if (!n) return -ENOMEM;
    if (rt->ev) {
        memcpy(n, rt->ev, rt->ev_len);
        vfree(rt->ev);
    }
    rt->ev = n;
    rt->ev_cap = cap;
    return 0;
}

static void ev_begin_syscall(struct rr_task *rt)
{
    rt->ev_len = 0;
    rt->nwrites = 0;
    rt->last_write = 0;
    if (ev_reserve(rt, sizeof(struct drr_syscall))) {
        rt->s->err = -ENOMEM;
        return;
    }
    struct drr_syscall *e = (struct drr_syscall *)rt->ev;
    memset(e, 0, sizeof *e);
    e->nr = rt->nr;
    memcpy(e->args, rt->args, sizeof e->args);
    rt->ev_len = sizeof *e;
}

static void ev_add_write(struct rr_task *rt, uint64_t addr, const void *src, size_t n)
{
    if (!n || rt->s->err || !rt->ev_len) return;
    /* A write continuing the previous one extends it (clear_user, big reads). */
    if (rt->last_write) {
        struct drr_write *w = (struct drr_write *)(rt->ev + rt->last_write);
        if (w->addr + w->len == addr && (uint64_t)w->len + n < (1ull << 31)) {
            size_t end = rt->last_write + sizeof *w + w->len;
            rt->ev_len = end;
            if (ev_reserve(rt, n + 8)) { rt->s->err = -ENOMEM; return; }
            w = (struct drr_write *)(rt->ev + rt->last_write);
            memcpy(rt->ev + end, src, n);
            w->len += (uint32_t)n;
            size_t padded = align8(end + n);
            memset(rt->ev + end + n, 0, padded - (end + n));
            rt->ev_len = padded;
            return;
        }
    }
    while (n) {
        size_t chunk = n > (1u << 30) ? (1u << 30) : n;
        if (ev_reserve(rt, sizeof(struct drr_write) + chunk + 8)) { rt->s->err = -ENOMEM; return; }
        struct drr_write *w = (struct drr_write *)(rt->ev + rt->ev_len);
        w->addr = addr;
        w->len = (uint32_t)chunk;
        w->pad = 0;
        rt->last_write = rt->ev_len;
        uint8_t *d = rt->ev + rt->ev_len + sizeof *w;
        memcpy(d, src, chunk);
        size_t padded = align8(chunk);
        memset(d + chunk, 0, padded - chunk);
        rt->ev_len += sizeof *w + padded;
        rt->nwrites++;
        addr += chunk;
        src = (const uint8_t *)src + chunk;
        n -= chunk;
    }
}

/* Did this call write to the program's own standard output or error? */
static uint32_t out_flags(struct rr_task *rt, int64_t ret)
{
    switch (rt->nr) {
    case SYS_write: case SYS_writev: case SYS_pwrite64: case SYS_pwritev:
        break;
    default:
        return 0;
    }
    if (ret <= 0) return 0;
    struct file *f = fd_get((int)rt->args[0]);
    if (!f) return 0;
    uint32_t fl = f == rt->s->std[0] ? DRR_SYS_OUT : f == rt->s->std[1] ? DRR_SYS_ERR : 0;
    file_put(f);
    return fl;
}

static void ev_commit_syscall(struct rr_task *rt, int64_t ret)
{
    if (!rt->ev_len || rt->s->err) return;
    struct drr_syscall *e = (struct drr_syscall *)rt->ev;
    e->h.type = DRR_SYSCALL;
    e->h.tid = rt->rec_tid;
    e->h.size = (uint32_t)rt->ev_len;
    e->h.flags = out_flags(rt, ret);
    e->ret = ret;
    e->nwrites = rt->nwrites;
    rt->last_type = DRR_SYSCALL;
    rt->last_nr = e->nr;
    emit(rt->s, rt->ev, rt->ev_len);
    rt->ev_len = 0;
}

/* ---- recording: the token ---- */

/* Take the token: false if the process is being killed meanwhile. */
static bool token_take(struct rr_task *rt)
{
    struct rr_session *s = rt->s;
    bool got;
    for (;;) {
        prepare_to_wait(&s->wq, TASK_SLEEPING);
        uint64_t f = spin_lock_irqsave(&s->lock);
        got = !s->holder || s->holder == rt;
        if (got) s->holder = rt;
        spin_unlock_irqrestore(&s->lock, f);
        if (got || dying(current)) break;
        schedule();
    }
    finish_wait(&s->wq);
    return got;
}

static void token_give(struct rr_task *rt)
{
    struct rr_session *s = rt->s;
    uint64_t f = spin_lock_irqsave(&s->lock);
    bool had = s->holder == rt;
    if (had) s->holder = NULL;
    spin_unlock_irqrestore(&s->lock, f);
    if (had) wake_up(&s->wq);
}

static uint64_t clone3_flags(uint64_t uargs)
{
    uint64_t fl = 0;
    if (copy_from_user(&fl, (void *)uargs, sizeof fl)) return 0;
    return fl;
}

/* System calls that can wait for another thread of the same process: the
 * caller lets the others run meanwhile. */
static bool may_block(uint64_t nr, const uint64_t *a)
{
    switch (nr) {
    case SYS_read: case SYS_write: case SYS_readv: case SYS_writev:
    case SYS_pread64: case SYS_pwrite64: case SYS_preadv: case SYS_pwritev:
    case SYS_open: case SYS_openat: case SYS_creat: case SYS_ioctl:
    case SYS_poll: case SYS_select: case SYS_pselect6: case SYS_ppoll:
    case SYS_epoll_wait: case SYS_epoll_pwait: case SYS_epoll_pwait2:
    case SYS_futex: case SYS_nanosleep: case SYS_clock_nanosleep: case SYS_pause:
    case SYS_rt_sigsuspend: case SYS_rt_sigtimedwait: case SYS_wait4: case SYS_waitid:
    case SYS_sched_yield: case SYS_vfork: case SYS_sendfile: case SYS_copy_file_range:
    case SYS_fsync: case SYS_fdatasync: case SYS_sync: case SYS_syncfs: case SYS_msync:
    case SYS_accept: case SYS_accept4: case SYS_connect: case SYS_sendto: case SYS_recvfrom:
    case SYS_sendmsg: case SYS_recvmsg:
        return true;
    case SYS_clone:
        return a[0] & CLONE_VFORK;
    case SYS_clone3:
        return clone3_flags(a[0]) & CLONE_VFORK;
    }
    return false;
}

/* ---- replay: reading the trace ---- */

static struct drr_event *cur(struct rr_session *s)
{
    return s->pos < s->trace_len ? (struct drr_event *)(s->trace + s->pos) : NULL;
}

static void advance(struct rr_session *s)
{
    struct drr_event *e = cur(s);
    if (e) {
        s->pos += e->size;
        s->events++;
    }
    if (s->stop_at && s->events >= s->stop_at) {
        /* The debugger asked to stop here: the thread that replayed the
         * event stops before running any more of the program. */
        s->stop_at = 0;
        force_sig_fault(SIGTRAP, DRR_TRAP_EVENT, s->events);
    }
}

static const char *type_name(uint32_t t)
{
    switch (t) {
    case DRR_BEGIN: return "BEGIN";
    case DRR_SYSCALL: return "SYSCALL";
    case DRR_SIGNAL: return "SIGNAL";
    case DRR_RDTSC: return "RDTSC";
    case DRR_RANDOM: return "RANDOM";
    case DRR_START: return "START";
    case DRR_END: return "END";
    }
    return "?";
}

/* A system call's name, or its number when it has none. */
static const char *call_name(uint64_t nr, char *buf, size_t len)
{
    const char *n = syscall_name(nr);
    if (n[0] != '?') return n;
    snprintf(buf, len, "%lu번", nr);
    return buf;
}

static void describe(const struct drr_event *e, char *buf, size_t len)
{
    if (!e) { snprintf(buf, len, "녹화의 끝"); return; }
    if (e->type == DRR_SYSCALL)
    {
        char nb[24];
        snprintf(buf, len, "%u번 스레드의 시스템 호출(%s)", e->tid,
                 call_name(((const struct drr_syscall *)e)->nr, nb, sizeof nb));
    }
    else if (e->type == DRR_SIGNAL)
        snprintf(buf, len, "%u번 스레드의 시그널(%u)", e->tid, ((const struct drr_signal *)e)->sig);
    else
        snprintf(buf, len, "%u번 스레드의 %s", e->tid, type_name(e->type));
}

/* The program did something the recording did not: stop the replay. */
static __noreturn void diverge(struct rr_task *rt, const char *fmt, ...) __printf(2, 3);
static __noreturn void diverge(struct rr_task *rt, const char *fmt, ...)
{
    struct rr_session *s = rt->s;
    char what[200], had[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    describe(cur(s), had, sizeof had);
    s->diverged = true;
    set_result("불일치: 사건 #%lu에서 %s (녹화에는 %s)", s->events, what, had);
    printk("rr: 재생이 녹화와 달라졌습니다: 사건 #%lu에서 %s (녹화에는 %s)\n",
           s->events, what, had);
    do_group_exit(DRR_DIVERGED_EXIT << 8);
}

/* The next event, which must be ours and of this type. */
static struct drr_event *expect(struct rr_task *rt, uint32_t type, const char *doing)
{
    struct drr_event *e = cur(rt->s);
    if (!e || e->tid != rt->rec_tid || e->type != type)
        diverge(rt, "%u번 스레드가 %s", rt->rec_tid, doing);
    return e;
}

/* Wait until the next event is ours and no other thread is running.
 * NULL when the process is being killed. */
static struct drr_event *gate(struct rr_task *rt)
{
    struct rr_session *s = rt->s;
    struct drr_event *e = NULL;
    bool ok;
    for (;;) {
        prepare_to_wait(&s->wq, TASK_SLEEPING);
        uint64_t f = spin_lock_irqsave(&s->lock);
        e = cur(s);
        ok = (!s->holder || s->holder == rt) &&
             (!e || e->tid == rt->rec_tid || e->type == DRR_END);
        if (ok) s->holder = rt;
        spin_unlock_irqrestore(&s->lock, f);
        if (ok || dying(current)) break;
        schedule();
    }
    finish_wait(&s->wq);
    if (!ok) return NULL;
    if (!e || e->type == DRR_END) {
        /* The recording stops here: end the way the recorded process did. */
        int st = e ? ((struct drr_end *)e)->status : SIGKILL;
        if (e && ((struct drr_end *)e)->how == DRR_END_KILLED) st = SIGKILL;
        do_group_exit(st);
    }
    return e;
}

static void gate_leave(struct rr_task *rt)
{
    token_give(rt);
}

static void apply_writes(struct rr_task *rt, const struct drr_syscall *e)
{
    const uint8_t *p = (const uint8_t *)(e + 1);
    for (uint32_t i = 0; i < e->nwrites; i++) {
        const struct drr_write *w = (const struct drr_write *)p;
        const uint8_t *data = p + sizeof *w;
        size_t done = mm_write_remote(current->mm, w->addr, data, w->len, true);
        if (done != w->len)
            diverge(rt, "%s의 결과를 %#lx에 쓸 수 없음", syscall_name(e->nr), w->addr + done);
        struct rr_session *s = rt->s;
        if (s->watch_len && w->addr < s->watch + s->watch_len && s->watch < w->addr + w->len) {
            uint64_t at = w->addr > s->watch ? w->addr : s->watch;
            force_sig_fault(SIGTRAP, DRR_TRAP_WRITE, at);
        }
        p += sizeof *w + align8(w->len);
    }
}

/* ---- system calls ---- */

static void save_args(struct rr_task *rt, const struct trap_frame *f)
{
    rt->nr = f->vector;
    rt->args[0] = f->rdi; rt->args[1] = f->rsi; rt->args[2] = f->rdx;
    rt->args[3] = f->r10; rt->args[4] = f->r8; rt->args[5] = f->r9;
}

static void check_call(struct rr_task *rt, const struct drr_syscall *e)
{
    char nb[24];
    if (e->nr != rt->nr)
        diverge(rt, "%u번 스레드가 시스템 호출(%s)을 부름", rt->rec_tid, call_name(rt->nr, nb, sizeof nb));
    for (int i = 0; i < 6; i++)
        if (e->args[i] != rt->args[i])
            diverge(rt, "%s의 %d번째 인자가 %#lx (녹화: %#lx)", syscall_name(rt->nr), i + 1,
                    rt->args[i], e->args[i]);
}

/* Does replay execute this call for real?  Only calls that change the
 * process image, and only when they succeeded in the recording. */
static bool runs_real(struct rr_task *rt, const struct drr_syscall *e)
{
    switch (e->nr) {
    case SYS_exit: case SYS_exit_group: case SYS_rt_sigreturn: case SYS_brk:
        return true;
    case SYS_mprotect: case SYS_munmap: case SYS_mremap: case SYS_madvise:
    case SYS_rt_sigaction: case SYS_rt_sigprocmask: case SYS_sigaltstack:
    case SYS_arch_prctl: case SYS_set_tid_address: case SYS_set_robust_list:
        return e->ret >= 0;
    case SYS_clone: case SYS_clone3: case SYS_fork: case SYS_vfork:
        return e->ret > 0;          /* the new thread or process is replayed too */
    }
    return false;
}

static bool is_vfork(const struct rr_task *rt)
{
    switch (rt->nr) {
    case SYS_vfork: return true;
    case SYS_clone: return rt->args[0] & CLONE_VFORK;
    case SYS_clone3: return clone3_flags(rt->args[0]) & CLONE_VFORK;
    }
    return false;
}

/* vfork in a replay: the child's events come before the parent's own
 * (the parent waited for it), so wait for the child's start instead. */
static bool gate_for_child(struct rr_task *rt)
{
    struct rr_session *s = rt->s;
    bool ok;
    for (;;) {
        prepare_to_wait(&s->wq, TASK_SLEEPING);
        uint64_t f = spin_lock_irqsave(&s->lock);
        struct drr_event *e = cur(s);
        ok = !s->holder && e && e->type == DRR_START &&
             ((struct drr_start *)e)->parent_tid == rt->rec_tid;
        spin_unlock_irqrestore(&s->lock, f);
        if (ok || dying(current)) break;
        if (!e || e->tid == rt->rec_tid) break;     /* it will never come */
        schedule();
    }
    finish_wait(&s->wq);
    return ok;
}

static bool is_err(int64_t r) { return r < 0 && r >= -4095; }

/* mmap in a replay: the same range, anonymous, then the recorded contents. */
static int64_t replay_mmap(struct rr_task *rt, const struct drr_syscall *e)
{
    uint32_t flags = (uint32_t)rt->args[3];
    uint32_t type = (flags & 0x03) == MAP_SHARED ? MAP_SHARED : MAP_PRIVATE;
    uint32_t mf = type | MAP_FIXED | MAP_ANONYMOUS | (flags & (MAP_GROWSDOWN | MAP_STACK));
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    int64_t r = mm_map(mm, (uint64_t)e->ret, rt->args[1], (uint32_t)rt->args[2] & 7, mf, NULL, 0);
    mutex_unlock(&mm->lock);
    if (r != e->ret) diverge(rt, "mmap을 %#lx에 다시 만들 수 없음 (%ld)", (uint64_t)e->ret, r);
    return r;
}

/* Signal-mask side effects of calls that wait with a temporary mask. */
static void replay_temp_mask(struct rr_task *rt, const struct drr_syscall *e)
{
    uint64_t umask = 0, size = 0;
    switch (e->nr) {
    case SYS_rt_sigsuspend: umask = rt->args[0]; size = rt->args[1]; break;
    case SYS_ppoll: umask = rt->args[3]; size = rt->args[4]; break;
    case SYS_epoll_pwait: case SYS_epoll_pwait2: umask = rt->args[4]; size = rt->args[5]; break;
    case SYS_pselect6: {
        struct { uint64_t p, n; } d;
        if (!rt->args[5] || copy_from_user(&d, (void *)rt->args[5], sizeof d)) return;
        umask = d.p; size = d.n;
        break;
    }
    default: return;
    }
    if (!umask || size != sizeof(sigset_t)) return;
    if (e->ret != -EINTR && e->ret != -ERESTARTNOHAND) return;
    sigset_t m;
    if (copy_from_user(&m, (void *)umask, sizeof m)) return;
    struct task *t = current;
    t->saved_mask = t->blocked;
    t->restore_mask = true;
    set_blocked(m);
}

/* Show the program's output while replaying, if asked. */
static void echo(struct rr_task *rt, const struct drr_syscall *e)
{
    if (!(rt->s->flags & DRR_REPLAY_ECHO) || e->ret <= 0 || rt->s->events < rt->s->echo_from)
        return;
    struct file *f = (e->h.flags & DRR_SYS_OUT) ? rt->s->echo[0] :
                     (e->h.flags & DRR_SYS_ERR) ? rt->s->echo[1] : NULL;
    if (!f) return;
    uint64_t left = (uint64_t)e->ret;
    if (e->nr == SYS_write || e->nr == SYS_pwrite64) {
        vfs_write(f, (const void *)rt->args[1], left, true);
    } else if (e->nr == SYS_writev || e->nr == SYS_pwritev) {
        struct { uint64_t base, len; } iov;
        for (uint64_t i = 0; i < rt->args[2] && left; i++) {
            if (copy_from_user(&iov, (const char *)rt->args[1] + i * sizeof iov, sizeof iov)) break;
            uint64_t n = iov.len < left ? iov.len : left;
            vfs_write(f, (const void *)iov.base, n, true);
            left -= n;
        }
    }
}

bool rr_syscall_enter(struct trap_frame *f, int64_t *ret)
{
    struct rr_task *rt = me();
    save_args(rt, f);
    if (rt->state == RR_RECORDING) {
        if (rt->s->err) return false;
        if (rt->nr == SYS_exit || rt->nr == SYS_exit_group) {
            /* These never return: the event is written now. */
            ev_begin_syscall(rt);
            ev_commit_syscall(rt, 0);
            return false;
        }
        if (may_block(rt->nr, rt->args)) token_give(rt);
        ev_begin_syscall(rt);
        rt->in_sys = rt->nr != SYS_execve && rt->nr != SYS_execveat;
        return false;
    }
    if (rt->state != RR_REPLAYING) return false;

    gate_leave(rt);
    if (is_vfork(rt)) {
        if (gate_for_child(rt)) {
            rt->real_wait = true;
            return false;
        }
        if (dying(current)) { *ret = -EINTR; return true; }
        /* No child in the recording: the call failed there; replay it below. */
    }
    struct drr_event *ev = gate(rt);
    if (!ev) { *ret = -EINTR; return true; }       /* being killed */
    if (ev->type == DRR_RANDOM && (rt->nr == SYS_execve || rt->nr == SYS_execveat))
        return false;                               /* execve runs; it takes the bytes */
    struct drr_syscall *e = (struct drr_syscall *)expect(rt, DRR_SYSCALL,
                                                         "시스템 호출을 부름");
    check_call(rt, e);
    if (rt->nr == SYS_mmap && !is_err(e->ret)) {
        replay_mmap(rt, e);
        apply_writes(rt, e);
        advance(rt->s);
        *ret = e->ret;
        return true;
    }
    if (runs_real(rt, e)) {
        if (rt->nr == SYS_exit || rt->nr == SYS_exit_group) advance(rt->s);
        return false;
    }
    apply_writes(rt, e);
    replay_temp_mask(rt, e);
    echo(rt, e);
    advance(rt->s);
    *ret = e->ret;
    return true;
}

/* Recording: the contents of a file mapping, as writes (zero pages skipped). */
static void record_mmap(struct rr_task *rt, uint64_t addr)
{
    uint32_t flags = (uint32_t)rt->args[3];
    if (flags & MAP_ANONYMOUS) return;
    struct file *f = fd_get((int)rt->args[4]);
    if (!f) return;
    uint64_t off = rt->args[5], len = rt->args[1];
    uint64_t size = f->inode->size;
    uint64_t n = off < size ? size - off : 0;
    if (n > len) n = len;
    uint8_t *page = kmalloc(PAGE_SIZE);
    if (page) {
        for (uint64_t d = 0; d < n; d += PAGE_SIZE) {
            uint64_t want = n - d < PAGE_SIZE ? n - d : PAGE_SIZE;
            int64_t got = file_read_at(f, page, want, off + d);
            if (got <= 0) break;
            bool zero = true;
            for (int64_t i = 0; i < got && zero; i++) zero = page[i] == 0;
            if (!zero) ev_add_write(rt, addr + d, page, (size_t)got);
        }
        kfree(page);
    }
    file_put(f);
}

int64_t rr_syscall_exit(struct trap_frame *f, int64_t ret)
{
    struct rr_task *rt = me();
    struct rr_session *s = rt->s;
    switch (rt->state) {
    case RR_ARMED_RECORD:
        if ((rt->nr == SYS_execve || rt->nr == SYS_execveat) && ret == 0) {
            rt->state = RR_RECORDING;
            rt->rec_tid = rt->rec_pid = s->root_pid = (uint32_t)current->tid;
            token_take(rt);
            struct drr_begin b = { .tsc_hz = tsc_hz() };
            emit_small(rt, DRR_BEGIN, &b, sizeof b, 0);
            struct drr_random r;
            memcpy(r.bytes, rt->rnd, sizeof r.bytes);
            emit_small(rt, DRR_RANDOM, &r, sizeof r, 0);
        }
        return ret;
    case RR_ARMED_REPLAY:
        if ((rt->nr == SYS_execve || rt->nr == SYS_execveat) && ret == 0) {
            rt->state = RR_REPLAYING;
            rt->rec_pid = s->root_pid = rt->rec_tid;
            uint64_t fl = spin_lock_irqsave(&s->lock);
            s->holder = rt;
            spin_unlock_irqrestore(&s->lock, fl);
        }
        return ret;
    case RR_RECORDING:
        rt->in_sys = false;
        if (s->err || !rt->ev_len) return ret;
        if (!token_take(rt)) return ret;            /* being killed: no event */
        if (rt->nr == SYS_mmap && !is_err(ret)) record_mmap(rt, (uint64_t)ret);
        ev_commit_syscall(rt, ret);
        return ret;
    case RR_REPLAYING: {
        if (rt->real_wait) {
            rt->real_wait = false;
            if (!gate(rt)) return ret;
        }
        /* A call that ran for real: its event comes after it. */
        struct drr_syscall *e = (struct drr_syscall *)expect(rt, DRR_SYSCALL,
                                                             "시스템 호출을 마침");
        check_call(rt, e);
        bool own_id = rt->nr == SYS_clone || rt->nr == SYS_clone3 || rt->nr == SYS_fork ||
                      rt->nr == SYS_vfork || rt->nr == SYS_set_tid_address;
        if (!own_id && ret != e->ret)
            diverge(rt, "%s의 결과가 %ld (녹화: %ld)", syscall_name(rt->nr), ret, e->ret);
        apply_writes(rt, e);
        advance(s);
        return e->ret;
    }
    }
    return ret;
}

void rr_exit_point(struct task *t, bool on)
{
    if (t->rr) t->rr->at_exit = on;
}

/* ---- memory writes ---- */

void rr_before_copy_to_user(void)
{
    struct rr_task *rt = current->rr;
    if (!rt || rt->state != RR_RECORDING || !rt->in_sys) return;
    /* A blocked call writing its results: other threads must not be
     * running while it does, or they could see half of it. */
    if (rt->s->holder != rt) token_take(rt);
}

void rr_note_copy_to_user(void *udst, const void *src, size_t n)
{
    struct rr_task *rt = current->rr;
    if (!rt || rt->state != RR_RECORDING || !rt->in_sys) return;
    ev_add_write(rt, (uint64_t)udst, src, n);
}

/* ---- execve ---- */

void rr_exec_random(uint8_t bytes[16])
{
    struct rr_task *rt = me();
    if (!rt) return;
    switch (rt->state) {
    case RR_ARMED_RECORD:
        memcpy(rt->rnd, bytes, 16);
        break;
    case RR_RECORDING: {
        struct drr_random r;
        memcpy(r.bytes, bytes, 16);
        emit_small(rt, DRR_RANDOM, &r, sizeof r, 0);
        break;
    }
    case RR_ARMED_REPLAY:
    case RR_REPLAYING: {
        struct drr_event *e = cur(rt->s);
        if (e && e->type == DRR_RANDOM && e->tid == rt->rec_tid) {
            memcpy(bytes, ((struct drr_random *)e)->bytes, 16);
            advance(rt->s);
        } else if (rt->state == RR_REPLAYING) {
            diverge(rt, "execve가 난수를 요청함");
        }
        break;
    }
    }
}

/* ---- threads ---- */

void rr_clone(struct task *parent, struct task *child, uint64_t flags)
{
    struct rr_task *prt = parent->rr;
    if (!prt) return;
    bool thread = flags & CLONE_THREAD;
    struct rr_task *rt;
    if (prt->state == RR_RECORDING) {
        rt = rr_task_new(prt->s, child, RR_RECORDING, (uint32_t)child->tid);
        if (!rt) {
            prt->s->err = -ENOMEM;  /* the trace would miss a thread */
            return;
        }
    } else if (prt->state == RR_REPLAYING) {
        /* The child's id in the recording: the parent's result, or for a
         * vfork the next event, which is the child starting. */
        struct drr_event *e = cur(prt->s);
        uint32_t tid = 0;
        if (e && e->type == DRR_SYSCALL) tid = (uint32_t)((struct drr_syscall *)e)->ret;
        else if (e && e->type == DRR_START) tid = e->tid;
        rt = rr_task_new(prt->s, child, RR_REPLAYING, tid);
        if (!rt) return;
        /* Its parent's wait is replayed, not real: nobody reaps it. */
        if (!thread) child->rr_reap = true;
    } else {
        return;
    }
    rt->rec_pid = thread ? prt->rec_pid : rt->rec_tid;
    rt->parent_rec = prt->rec_tid;
    child->rr = rt;
}

void rr_child_start(struct trap_frame *f)
{
    struct task *t = current;
    struct rr_task *rt = t->rr;
    if (!rt) return;
    rt->at_exit = true;
    if (rt->state == RR_RECORDING) {
        if (!token_take(rt)) return;
        struct drr_start st = { .parent_tid = rt->parent_rec };
        emit_small(rt, DRR_START, &st, sizeof st, rt->rec_pid == rt->rec_tid ? DRR_START_PROC : 0);
    } else if (rt->state == RR_REPLAYING) {
        if (!gate(rt)) return;
        expect(rt, DRR_START, "시작함");
        advance(rt->s);
        if (t->set_child_tid) {
            uint32_t tid = rt->rec_tid;
            mm_write_remote(t->mm, t->set_child_tid, &tid, sizeof tid, false);
        }
    }
}

void rr_child_started(void)
{
    struct rr_task *rt = current->rr;
    if (rt) rt->at_exit = false;
}

static void session_end(struct rr_session *s)
{
    if (!s->replay) {
        if (s->out) {
            mutex_lock(&s->io);
            if (!s->err) {
                struct drr_end e = {
                    .h = { DRR_END, 0, sizeof e, 0 },
                    .status = s->status,
                    .events = s->events,
                };
                e.how = s->root_natural ? DRR_END_EXITED : DRR_END_KILLED;
                if (s->len + sizeof e > RR_OUTBUF) out_flush(s);
                memcpy(s->buf + s->len, &e, sizeof e);
                s->len += sizeof e;
            }
            out_flush(s);
            if (s->err) printk("rr: 녹화를 끝까지 쓰지 못했습니다 (%d)\n", s->err);
            mutex_unlock(&s->io);
            file_put(s->out);
        }
        for (int i = 0; i < 2; i++) if (s->std[i]) file_put(s->std[i]);
        vfree(s->buf);
    } else {
        if (!s->diverged) {
            struct drr_event *e = cur(s);
            if (!e || e->type == DRR_END)
                set_result("일치: 사건 %lu개를 녹화대로 재생함", s->events);
            else
                set_result("녹화가 남음: 사건 #%lu부터 재생되지 않음", s->events);
        }
        vfree(s->trace);
        for (int i = 0; i < 2; i++) if (s->echo[i]) file_put(s->echo[i]);
    }
    kfree(s);
}

void rr_task_exit(struct task *t, int status)
{
    struct rr_task *rt = t->rr;
    if (!rt) return;
    struct rr_session *s = rt->s;
    token_give(rt);
    t->rr = NULL;
    uint64_t f = spin_lock_irqsave(&s->lock);
    if (rt->rec_pid == s->root_pid) {
        s->status = status;
        if (rt->last_type == DRR_SIGNAL ||
            (rt->last_type == DRR_SYSCALL && (rt->last_nr == SYS_exit_group || rt->last_nr == SYS_exit)))
            s->root_natural = true;
    }
    bool last = --s->refs == 0;
    spin_unlock_irqrestore(&s->lock, f);
    if (rt->ev) vfree(rt->ev);
    kfree(rt);
    if (last) session_end(s);
}

/* ---- signals ---- */

/* The debugger's own SIGTRAPs (breakpoints, steps, stops) on a traced
 * replay: they never reach the program, so the trace need not say when. */
static bool debug_trap(struct task *t, int sig)
{
    return sig == SIGTRAP && t->group && t->group->ptraced;
}

bool rr_accept_signal(struct task *t, int sig)
{
    struct rr_task *rt = t->rr;
    if (!rt->s->replay || rt->state != RR_REPLAYING) return true;
    /* A replay gets its signals from the trace; only its own faults and
     * SIGKILL are real. */
    return sig == SIGKILL || (rt->sync & SIGBIT(sig)) || debug_trap(t, sig);
}

void rr_note_sync(struct task *t, int sig)
{
    if (debug_trap(t, sig)) return;     /* the debugger's, not the program's */
    t->rr->sync |= SIGBIT(sig);
}

sigset_t rr_signal_allowed(struct task *t)
{
    struct rr_task *rt = t->rr;
    sigset_t kill = SIGBIT(SIGKILL);
    if (rt->state == RR_RECORDING)
        return rt->at_exit ? ~0ull : (rt->sync | kill);
    if (rt->state != RR_REPLAYING) return ~0ull;
    if (debug_trap(t, SIGTRAP)) kill |= SIGBIT(SIGTRAP);
    if (!rt->at_exit) return rt->sync | kill;
    /* After a system call the trace says which signal comes next. */
    struct drr_event *e = cur(rt->s);
    if (e && e->type == DRR_SIGNAL && e->tid == rt->rec_tid && (e->flags & DRR_SIG_SYNC))
        return SIGBIT(((struct drr_signal *)e)->sig) | kill;
    return kill;
}

/* Is a recorded asynchronous signal due here?  It is not queued, so
 * nothing else would make the exit path look for it. */
bool rr_signal_due(struct task *t)
{
    struct rr_task *rt = t->rr;
    if (rt->state != RR_REPLAYING || !rt->at_exit) return false;
    struct drr_event *e = cur(rt->s);
    return e && e->type == DRR_SIGNAL && e->tid == rt->rec_tid && !(e->flags & DRR_SIG_SYNC);
}

int rr_signal_inject(struct task *t, struct ksiginfo *info)
{
    struct rr_task *rt = t->rr;
    if (rt->state != RR_REPLAYING || !rt->at_exit) return 0;
    struct drr_event *e = cur(rt->s);
    if (!e || e->type != DRR_SIGNAL || e->tid != rt->rec_tid || (e->flags & DRR_SIG_SYNC)) return 0;
    struct drr_signal *ds = (struct drr_signal *)e;
    memcpy(info, ds->info, sizeof *info);
    return (int)ds->sig;
}

void rr_signal_taken(struct task *t, int sig, const struct ksiginfo *info, bool injected)
{
    struct rr_task *rt = t->rr;
    if (!rt) return;
    bool sync = (rt->sync & SIGBIT(sig)) != 0;
    rt->sync &= ~SIGBIT(sig);
    if (rt->state == RR_RECORDING) {
        if (rt->s->err || sig == SIGKILL) return;
        struct drr_signal ds = { .sig = (uint32_t)sig };
        memcpy(ds.info, info, sizeof ds.info);
        emit_small(rt, DRR_SIGNAL, &ds, sizeof ds, sync ? DRR_SIG_SYNC : 0);
    } else if (rt->state == RR_REPLAYING) {
        if (sig == SIGKILL) return;
        struct drr_signal *ds = (struct drr_signal *)expect(rt, DRR_SIGNAL, "시그널을 받음");
        if (ds->sig != (uint32_t)sig || (!injected && !(ds->h.flags & DRR_SIG_SYNC)))
            diverge(rt, "시그널(%d)을 받음", sig);
        advance(rt->s);
    }
}

/* ---- RDTSC and RDTSCP ---- */

/* User-mode time-stamp reads fault (CR4.TSD, see arch/x86_64/cpu.c).  For
 * every process this emulates them; for a recorded one the value is an
 * event, and a replay takes it from the trace. */
bool rr_emulate_gp(struct trap_frame *f)
{
    uint8_t insn[3] = { 0 };
    sti();
    if (copy_from_user(insn, (void *)f->rip, 2)) { cli(); return false; }
    unsigned len;
    bool p = false;
    if (insn[0] == 0x0F && insn[1] == 0x31) {
        len = 2;
    } else if (insn[0] == 0x0F && insn[1] == 0x01 &&
               !copy_from_user(insn, (void *)f->rip, 3) && insn[2] == 0xF9) {
        len = 3;
        p = true;
    } else {
        cli();
        return false;
    }
    struct rr_task *rt = current->rr;
    uint64_t v;
    if (rt && rt->state == RR_REPLAYING) {
        struct drr_rdtsc *e = (struct drr_rdtsc *)expect(rt, DRR_RDTSC, "RDTSC를 실행함");
        if (e->rip != f->rip) diverge(rt, "RDTSC를 %#lx에서 실행함", f->rip);
        v = e->value;
        advance(rt->s);
    } else {
        v = rdtsc();
        if (rt && rt->state == RR_RECORDING && !rt->s->err) {
            struct drr_rdtsc e = { .value = v, .rip = f->rip };
            emit_small(rt, DRR_RDTSC, &e, sizeof e, p ? DRR_TSC_P : 0);
        }
    }
    f->rax = (uint32_t)v;
    f->rdx = v >> 32;
    if (p) f->rcx = 0;                  /* IA32_TSC_AUX: CPU 0 */
    f->rip += len;
    cli();
    return true;
}

/* ---- arming: ditto_rr(2) ---- */

static int arm_record(int fd)
{
    struct task *t = current;
    if (t->rr) return -EBUSY;
    if (t->group->nr_threads != 1) return -EBUSY;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_RDONLY) { file_put(f); return -EBADF; }
    struct rr_session *s = session_new(false);
    if (!s) { file_put(f); return -ENOMEM; }
    s->buf = vmalloc(RR_OUTBUF);
    struct rr_task *rt = s->buf ? rr_task_new(s, t, RR_ARMED_RECORD, (uint32_t)t->tid) : NULL;
    if (!rt) {
        vfree(s->buf);
        kfree(s);
        file_put(f);
        return -ENOMEM;
    }
    s->out = f;
    s->std[0] = fd_get(1);
    s->std[1] = fd_get(2);
    t->rr = rt;
    return 0;
}

/* Check that every event lies inside the trace, so replay can trust it. */
static int validate(const uint8_t *p, size_t len)
{
    size_t pos = 0;
    bool first = true;
    while (pos < len) {
        if (len - pos < sizeof(struct drr_event)) return -EINVAL;
        const struct drr_event *e = (const void *)(p + pos);
        if (e->size < sizeof *e || (e->size & 7) || e->size > len - pos) return -EINVAL;
        if (first && e->type != DRR_BEGIN) return -EINVAL;
        first = false;
        size_t need;
        switch (e->type) {
        case DRR_BEGIN: need = sizeof(struct drr_begin); break;
        case DRR_SYSCALL: need = sizeof(struct drr_syscall); break;
        case DRR_SIGNAL: need = sizeof(struct drr_signal); break;
        case DRR_RDTSC: need = sizeof(struct drr_rdtsc); break;
        case DRR_RANDOM: need = sizeof(struct drr_random); break;
        case DRR_START: need = sizeof(struct drr_start); break;
        case DRR_END: need = sizeof(struct drr_end); break;
        default: return -EINVAL;
        }
        if (e->size < need) return -EINVAL;
        if (e->type == DRR_SYSCALL) {
            const struct drr_syscall *sc = (const void *)e;
            size_t off = sizeof *sc;
            for (uint32_t i = 0; i < sc->nwrites; i++) {
                if (e->size - off < sizeof(struct drr_write)) return -EINVAL;
                const struct drr_write *w = (const void *)((const uint8_t *)e + off);
                off += sizeof *w;
                if (e->size - off < align8(w->len)) return -EINVAL;
                off += align8(w->len);
            }
            if (off != e->size) return -EINVAL;
        }
        if (e->type == DRR_END && pos + e->size != len) return -EINVAL;
        pos += e->size;
    }
    return first ? -EINVAL : 0;
}

static int arm_replay(int fd, uint32_t flags)
{
    struct task *t = current;
    if (t->rr) return -EBUSY;
    if (t->group->nr_threads != 1) return -EBUSY;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    uint64_t size = f->inode->size, pos = f->pos;
    int r = -EINVAL;
    if (pos >= size) goto out;
    r = -EFBIG;
    if (size - pos > RR_TRACE_MAX) goto out;
    r = -ENOMEM;
    size_t len = size - pos;
    uint8_t *buf = vmalloc(len);
    if (!buf) goto out;
    size_t got = 0;
    while (got < len) {
        int64_t n = vfs_read(f, buf + got, len - got, false);
        if (n <= 0) break;
        got += (size_t)n;
    }
    r = got == len ? validate(buf, len) : -EIO;
    if (r) { vfree(buf); goto out; }
    struct rr_session *s = session_new(true);
    if (!s) { vfree(buf); r = -ENOMEM; goto out; }
    s->flags = flags;
    s->echo[0] = fd_get(1);
    s->echo[1] = fd_get(2);
    s->trace = buf;
    s->trace_len = len;
    struct drr_event *b = (struct drr_event *)buf;
    struct rr_task *rt = rr_task_new(s, t, RR_ARMED_REPLAY, b->tid);
    if (!rt) { vfree(buf); kfree(s); r = -ENOMEM; goto out; }
    s->pos = b->size;                   /* past DRR_BEGIN */
    s->events = 1;
    t->rr = rt;
    set_result("재생 중");
    r = 0;
out:
    file_put(f);
    return r;
}

int64_t sys_ditto_rr(uint64_t op, uint64_t a1, uint64_t a2, uint64_t a3)
{
    (void)a3;
    switch (op) {
    case DRR_OP_RECORD:
        return arm_record((int)a1);
    case DRR_OP_REPLAY:
        return arm_replay((int)a1, (uint32_t)a2);
    case DRR_OP_RESULT: {
        char tmp[sizeof result];
        uint64_t f = spin_lock_irqsave(&result_lock);
        strlcpy(tmp, result, sizeof tmp);
        spin_unlock_irqrestore(&result_lock, f);
        size_t n = strlen(tmp) + 1;
        if (n > a2) return -ERANGE;
        return copy_to_user((void *)a1, tmp, n) ? -EFAULT : (int64_t)n;
    }
    case DRR_OP_TSC_HZ:
        return (int64_t)tsc_hz();
    }
    return -EINVAL;
}

/* ---- the debugger ---- */

static struct rr_task *replaying(struct task *t)
{
    struct rr_task *rt = t->rr;
    return rt && rt->state == RR_REPLAYING ? rt : NULL;
}

int rr_debug_where(struct task *t, uint64_t *event, uint32_t *tid)
{
    struct rr_task *rt = replaying(t);
    if (!rt) return -EINVAL;
    *event = rt->s->events;
    *tid = rt->rec_tid;
    return 0;
}

int rr_debug_stop_at(struct task *t, uint64_t event)
{
    struct rr_task *rt = replaying(t);
    if (!rt) return -EINVAL;
    if (event && event <= rt->s->events) return -EINVAL;   /* already past it */
    rt->s->stop_at = event;
    return 0;
}

int rr_debug_echo(struct task *t, uint64_t from)
{
    struct rr_task *rt = replaying(t);
    if (!rt) return -EINVAL;
    rt->s->flags |= DRR_REPLAY_ECHO;
    rt->s->echo_from = from;
    return 0;
}

int rr_debug_watch(struct task *t, uint64_t addr, uint64_t len)
{
    struct rr_task *rt = replaying(t);
    if (!rt) return -EINVAL;
    rt->s->watch = addr;
    rt->s->watch_len = len;
    return 0;
}
