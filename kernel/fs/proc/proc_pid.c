/*
 * proc_pid.c: the files of /proc/<pid> and /proc/<pid>/task/<tid>.
 *
 * Formats follow Linux's, field for field, so ps, top, pgrep and the C
 * library read them unchanged.  A process directory (/proc/<pid>) speaks
 * for the whole process: times and thread counts add up every thread.  A
 * thread directory (task/<tid>) speaks for one thread.
 *
 * SPDX-License-Identifier: MIT
 */
#include "procfs.h"
#include <kernel/seccomp.h>
#include <kernel/userns.h>
#include <kernel/pidns.h>
#include <arch/trap.h>
#include <kernel/eventpoll.h>

#include <kernel/errno.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <arch/percpu.h>
#include <lib/format.h>
#include <lib/string.h>

#define PG ((uint64_t)4096)

/* Linux task flags that user space looks at. */
#define PF_EXITING  0x00000004
#define PF_KTHREAD  0x00200000

/* ---- one consistent look at a thread and its process ---- */

struct pinfo {
    int pid, tid, ppid, pgrp, sid, tty_nr, tpgid;
    char state;
    char name[TASK_NAME_LEN];
    uint32_t flags;
    uint64_t utime, stime, cutime, cstime;     /* scheduler ticks */
    int threads;
    uint64_t start_ns;
    sigset_t pending, shared_pending, blocked, ignored, caught;
    int queued;                                /* signals waiting in queues */
    int exit_signal, cpu, exit_code;
    int nice, rt_priority, policy;
    bool has_group;
    struct cred cred;
    uint64_t rsslim, sigpending_lim;
    uint32_t umask;
    int fd_slots;
};

static char state_char(int state)
{
    switch (state) {
    case TASK_RUNNING: return 'R';
    case TASK_SLEEPING: return 'S';
    case TASK_UNINTERRUPTIBLE: return 'D';
    case TASK_STOPPED: return 'T';
    case TASK_ZOMBIE: return 'Z';
    default: return 'X';
    }
}

static const char *state_name(char c)
{
    switch (c) {
    case 'R': return "R (running)";
    case 'S': return "S (sleeping)";
    case 'D': return "D (disk sleep)";
    case 'T': return "T (stopped)";
    case 'Z': return "Z (zombie)";
    default: return "X (dead)";
    }
}

static int count_queue(struct sigpending *p)
{
    return (int)deck_count(&p->queue);
}

/* Process numbers as the pid namespace `ns` (the /proc's) names them. */
static void collect(struct task *t, bool whole, struct pinfo *pi, struct pid_ns *ns)
{
    memset(pi, 0, sizeof *pi);
    pi->pid = task_tgid_nr_ns(t, ns);
    pi->tid = task_pid_nr_ns(t, ns);
    pi->state = state_char(t->state);
    proc_task_name(t, pi->name);
    pi->flags = (t->flags & TF_KTHREAD) ? PF_KTHREAD : 0;
    if (t->state == TASK_ZOMBIE) pi->flags |= PF_EXITING;
    pi->start_ns = t->start_ns;
    pi->cpu = t->cpu;
    pi->nice = t->nice;
    pi->rt_priority = t->rt_priority;
    pi->policy = t->policy;
    pi->utime = t->utime_ticks;
    pi->stime = t->stime_ticks;
    pi->threads = 1;
    pi->rsslim = RLIM_INFINITY;
    pi->sigpending_lim = RLIM_INFINITY;

    struct tgroup *g = proc_task_group(t);
    if (g) {
        pi->has_group = true;
        uint64_t f = spin_lock_irqsave(&tasklist_lock);
        struct task *ld = g->leader ? g->leader : t;
        pi->ppid = ld->parent ? task_tgid_nr_ns(ld->parent, ns) : 0;
        pi->exit_signal = ld->exit_signal;
        pi->exit_code = ld->state == TASK_ZOMBIE ? ld->exit_code : 0;
        pi->pgrp = pid_nr_ns_of_global(g->pgid, ns);
        pi->sid = pid_nr_ns_of_global(g->sid, ns);
        pi->tpgid = -1;
        if (g->tty) {
            pi->tty_nr = (int)g->tty->dev;
            pi->tpgid = g->tty->pgrp > 0 ? pid_nr_ns_of_global(g->tty->pgrp, ns) : -1;
        }

        pi->threads = g->nr_threads;
        if (whole) {
            pi->utime = g->dead_utime;
            pi->stime = g->dead_stime;
            struct deck_node *pos, *tmp;
            deck_for_each(pos, tmp, &g->threads) {
                struct task *th = deck_entry(pos, struct task, thread_node);
                pi->utime += th->utime_ticks;
                pi->stime += th->stime_ticks;
            }
        }
        pi->cutime = g->child_utime;
        pi->cstime = g->child_stime;
        pi->cred = g->cred;
        pi->rsslim = g->rlim[RLIMIT_RSS].cur;
        pi->sigpending_lim = g->rlim[RLIMIT_SIGPENDING].cur;
        spin_unlock_irqrestore(&tasklist_lock, f);

        struct sighand *h = proc_task_sighand(t);
        if (h) {
            f = spin_lock_irqsave(&h->lock);
            pi->pending = t->pending.set;
            pi->shared_pending = g->shared_pending.set;
            pi->blocked = t->blocked;
            pi->queued = count_queue(&t->pending) + count_queue(&g->shared_pending);
            for (int sig = 1; sig <= NSIG; sig++) {
                uint64_t hd = h->action[sig - 1].handler;
                if (hd == (uint64_t)SIG_IGN) pi->ignored |= 1ULL << (sig - 1);
                else if (hd != (uint64_t)SIG_DFL) pi->caught |= 1ULL << (sig - 1);
            }
            spin_unlock_irqrestore(&h->lock, f);
            sighand_put(h);
        }
        tgroup_put(g);
    }

    struct fs_ctx *c = proc_task_fs(t);
    if (c) { pi->umask = c->umask; fs_ctx_put(c); }
    struct files *fs = proc_task_files(t);
    if (fs) { pi->fd_slots = fs->count; files_put(fs); }
}

/* ---- memory figures ---- */

struct vmstat {
    uint64_t total, rss, peak, hwm;            /* pages */
    uint64_t data, stack, exec, text;
    uint64_t start_code, end_code, start_data, end_data, start_stack, start_brk;
    uint64_t arg_start, arg_end, env_start, env_end;
};

static bool vm_collect(struct task *t, struct vmstat *v)
{
    memset(v, 0, sizeof *v);
    struct mm *mm = proc_task_mm(t);
    if (!mm) return false;
    mutex_lock(&mm->lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *a = deck_entry(pos, struct vma, node);
        uint64_t pages = (a->end - a->start) / PG;
        v->total += pages;
        bool main_stack = mm->start_stack && a->start <= mm->start_stack && mm->start_stack < a->end;
        if (main_stack) v->stack += pages;
        else if ((a->prot & PROT_WRITE) && !(a->flags & VM_MAYSHARE)) v->data += pages;
        if ((a->prot & PROT_EXEC) && !(a->prot & PROT_WRITE)) v->exec += pages;
    }
    v->rss = mm->rss_pages;
    v->peak = MAX(mm->hiwater_vm, v->total);
    v->hwm = MAX(mm->hiwater_rss, v->rss);
    v->start_code = mm->start_code;
    v->end_code = mm->end_code;
    v->start_data = mm->start_data;
    v->end_data = mm->end_data;
    v->start_stack = mm->start_stack;
    v->start_brk = mm->brk_start;
    v->arg_start = mm->arg_start;
    v->arg_end = mm->arg_end;
    v->env_start = mm->env_start;
    v->env_end = mm->env_end;
    mutex_unlock(&mm->lock);
    mm_put(mm);
    v->text = (ALIGN_UP(v->end_code, PG) - ALIGN_DOWN(v->start_code, PG)) / PG;
    if (v->end_code <= v->start_code) v->text = 0;
    return true;
}

static bool whole_process(struct pctx *c) { return !c->n->in_task; }

/* ---- stat ---- */

static int show_stat(struct pctx *c, struct sbuf *s)
{
    struct pinfo pi;
    struct vmstat v;
    collect(c->t, whole_process(c), &pi, c->ns);
    vm_collect(c->t, &v);
    /* Addresses only for those who may look inside (as Linux). */
    if (!proc_may_inspect(c->t)) {
        v.start_code = v.end_code = v.start_stack = 0;
        v.start_data = v.end_data = v.start_brk = 0;
        v.arg_start = v.arg_end = v.env_start = v.env_end = 0;
        pi.exit_code = 0;
    }
    sigset_t sig = pi.pending | (whole_process(c) ? pi.shared_pending : 0);
    sb_printf(s, "%d (%s) %c %d %d %d %d %d %u ", pi.tid, pi.name, pi.state, pi.ppid, pi.pgrp,
              pi.sid, pi.tty_nr, pi.tpgid, pi.flags);
    sb_printf(s, "0 0 0 0 %lu %lu %lu %lu ", proc_ticks_to_clock(pi.utime),
              proc_ticks_to_clock(pi.stime), proc_ticks_to_clock(pi.cutime),
              proc_ticks_to_clock(pi.cstime));
    /* priority as Linux shows it: 20 + nice, or -1 - rt_priority */
    sb_printf(s, "%d %d %d 0 %lu %lu %lu %lu ", pi.rt_priority ? -1 - pi.rt_priority : 20 + pi.nice, pi.nice, pi.threads, proc_ns_to_clock(pi.start_ns),
              v.total * PG, v.rss, pi.rsslim);
    sb_printf(s, "%lu %lu %lu 0 0 ", v.start_code, v.end_code, v.start_stack);
    sb_printf(s, "%lu %lu %lu %lu 0 0 0 %d %d %d %d 0 0 0 ", sig, pi.blocked, pi.ignored,
              pi.caught, pi.exit_signal, pi.cpu, pi.rt_priority, pi.policy);
    sb_printf(s, "%lu %lu %lu %lu %lu %lu %lu %d\n", v.start_data, v.end_data, v.start_brk,
              v.arg_start, v.arg_end, v.env_start, v.env_end, pi.exit_code);
    return 0;
}

static int show_statm(struct pctx *c, struct sbuf *s)
{
    struct vmstat v;
    vm_collect(c->t, &v);
    sb_printf(s, "%lu %lu 0 %lu 0 %lu 0\n", v.total, v.rss, v.text, v.data + v.stack);
    return 0;
}

/* ---- status ---- */

static void put_kb(struct sbuf *s, const char *label, uint64_t pages)
{
    sb_printf(s, "%s:\t%8lu kB\n", label, pages * (PG / 1024));
}

static int show_status(struct pctx *c, struct sbuf *s)
{
    struct pinfo pi;
    collect(c->t, whole_process(c), &pi, c->ns);
    sb_printf(s, "Name:\t%s\n", pi.name);
    if (pi.has_group) sb_printf(s, "Umask:\t%04o\n", pi.umask);
    sb_printf(s, "State:\t%s\n", state_name(pi.state));
    sb_printf(s, "Tgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\nTracerPid:\t0\n", pi.pid, pi.tid,
              pi.ppid);
    /* ids as the reader's user namespace names them */
    const struct cred *cr = &pi.cred;
    struct user_ns *ns = current_user_ns();
    sb_printf(s, "Uid:\t%u\t%u\t%u\t%u\n", from_kuid_munged(ns, cr->uid), from_kuid_munged(ns, cr->euid),
              from_kuid_munged(ns, cr->suid), from_kuid_munged(ns, cr->fsuid));
    sb_printf(s, "Gid:\t%u\t%u\t%u\t%u\n", from_kgid_munged(ns, cr->gid), from_kgid_munged(ns, cr->egid),
              from_kgid_munged(ns, cr->sgid), from_kgid_munged(ns, cr->fsgid));
    sb_printf(s, "FDSize:\t%d\nGroups:\t", pi.fd_slots);
    for (int i = 0; i < cr->ngroups && i < 16; i++) sb_printf(s, "%u ", from_kgid_munged(ns, cr->groups[i]));
    /* its numbers from this /proc's namespace down to its own */
    sb_printf(s, "\nNStgid:");
    struct pid_ns *own = task_pidns(c->t);
    for (int lv = c->ns->level; lv <= own->level; lv++) {
        struct pid_ns *p = own;
        while (p->level > lv) p = p->parent;
        sb_printf(s, "\t%d", task_tgid_nr_ns(c->t, p));
    }
    sb_printf(s, "\nNSpid:");
    for (int lv = c->ns->level; lv <= own->level; lv++) {
        struct pid_ns *p = own;
        while (p->level > lv) p = p->parent;
        sb_printf(s, "\t%d", task_pid_nr_ns(c->t, p));
    }
    sb_printf(s, "\nNSpgid:\t%d\nNSsid:\t%d\n", pi.pgrp, pi.sid);
    struct vmstat v;
    if (vm_collect(c->t, &v)) {
        put_kb(s, "VmPeak", v.peak);
        put_kb(s, "VmSize", v.total);
        put_kb(s, "VmLck", 0);
        put_kb(s, "VmPin", 0);
        put_kb(s, "VmHWM", v.hwm);
        put_kb(s, "VmRSS", v.rss);
        put_kb(s, "VmData", v.data);
        put_kb(s, "VmStk", v.stack);
        put_kb(s, "VmExe", v.text);
        put_kb(s, "VmLib", v.exec > v.text ? v.exec - v.text : 0);
        put_kb(s, "VmSwap", 0);
    }
    sb_printf(s, "Threads:\t%d\n", pi.threads);
    if (pi.sigpending_lim == RLIM_INFINITY) sb_printf(s, "SigQ:\t%d/unlimited\n", pi.queued);
    else sb_printf(s, "SigQ:\t%d/%lu\n", pi.queued, pi.sigpending_lim);
    sb_printf(s, "SigPnd:\t%016lx\nShdPnd:\t%016lx\nSigBlk:\t%016lx\nSigIgn:\t%016lx\nSigCgt:\t%016lx\n",
              pi.pending, pi.shared_pending, pi.blocked, pi.ignored, pi.caught);
    sb_printf(s, "CapInh:\t%016lx\nCapPrm:\t%016lx\nCapEff:\t%016lx\nCapBnd:\t%016lx\nCapAmb:\t%016lx\n",
              cr->cap_inheritable, cr->cap_permitted, cr->cap_effective, cr->cap_bset, cr->cap_ambient);
    sb_printf(s, "NoNewPrivs:\t%d\nSeccomp:\t%d\nSeccomp_filters:\t%d\n", c->t->no_new_privs,
              c->t->seccomp_mode, seccomp_filter_count(c->t));
    uint64_t mask = cpu_count >= 64 ? ~0ULL : (1ULL << cpu_count) - 1;
    sb_printf(s, "Cpus_allowed:\t%lx\n", mask);
    if (cpu_count > 1) sb_printf(s, "Cpus_allowed_list:\t0-%d\n", cpu_count - 1);
    else sb_printf(s, "Cpus_allowed_list:\t0\n");
    return 0;
}

/* ---- command line and environment ---- */

#define ARGS_MAX (256 * 1024)

static int read_area(struct pctx *c, struct sbuf *s, bool env)
{
    struct mm *mm = proc_task_mm(c->t);
    if (!mm) return 0;                  /* kernel threads and zombies: empty */
    mutex_lock(&mm->lock);
    uint64_t start = env ? mm->env_start : mm->arg_start;
    uint64_t end = env ? mm->env_end : mm->arg_end;
    uint64_t env_start = mm->env_start, env_end = mm->env_end;
    mutex_unlock(&mm->lock);
    if (end <= start) { mm_put(mm); return 0; }
    size_t len = MIN(end - start, (uint64_t)ARGS_MAX);
    char *buf = kmalloc(len);
    if (!buf) { mm_put(mm); return -ENOMEM; }
    size_t got = mm_read_remote(mm, start, buf, len);
    sb_put(s, buf, got);
    /* A program that rewrote its argv (setproctitle) may have run past the
     * end into the environment; then the title ends at the first NUL. */
    if (!env && got == len && got && buf[got - 1] != 0 && env_end > env_start) {
        size_t more = MIN(env_end - env_start, (uint64_t)ARGS_MAX);
        char *eb = kmalloc(more);
        if (eb) {
            size_t g2 = mm_read_remote(mm, env_start, eb, more);
            size_t n = strnlen(eb, g2);
            sb_put(s, eb, n);
            kfree(eb);
        }
    }
    kfree(buf);
    mm_put(mm);
    return 0;
}

static int show_cmdline(struct pctx *c, struct sbuf *s) { return read_area(c, s, false); }
static int show_environ(struct pctx *c, struct sbuf *s) { return read_area(c, s, true); }

/* ---- comm ---- */

static int show_comm(struct pctx *c, struct sbuf *s)
{
    char name[TASK_NAME_LEN];
    proc_task_name(c->t, name);
    sb_printf(s, "%s\n", name);
    return 0;
}

static int64_t write_comm(struct pctx *c, const char *buf, size_t len)
{
    /* Only threads of one's own process may be renamed (as Linux). */
    if (c->t->tgid != current->tgid) return -EINVAL;
    char name[TASK_NAME_LEN] = {0};
    size_t n = MIN(len, (size_t)TASK_NAME_LEN - 1);
    memcpy(name, buf, n);
    char *nl = strchr(name, '\n');
    if (nl) *nl = 0;
    task_lock(c->t);
    memcpy(c->t->name, name, TASK_NAME_LEN);
    task_unlock(c->t);
    return (int64_t)len;
}

/* ---- loginuid, sessionid ---- */

/* The audit login, as Linux keeps it: the uid a login (pam_loginuid, at
 * login, sudo -i, su -l...) set for this process and everything it starts,
 * 4294967295 while none has, and the session that the setting began.
 * Written as a number by the process itself: by root at any time, by
 * anyone while it is unset.  Both print without a newline, as Linux. */
static uint32_t login_sessions;

static int show_loginuid(struct pctx *c, struct sbuf *s)
{
    sb_printf(s, "%u", __atomic_load_n(&c->t->group->loginuid, __ATOMIC_RELAXED));
    return 0;
}

static int show_sessionid(struct pctx *c, struct sbuf *s)
{
    sb_printf(s, "%u", __atomic_load_n(&c->t->group->sessionid, __ATOMIC_RELAXED));
    return 0;
}

static int64_t write_loginuid(struct pctx *c, const char *buf, size_t len)
{
    if (c->t->group != current->group) return -EPERM;
    uint64_t v = 0;
    size_t i = 0;
    while (i < len && buf[i] == ' ') i++;
    size_t start = i;
    for (; i < len && buf[i] >= '0' && buf[i] <= '9'; i++) {
        v = v * 10 + (uint64_t)(buf[i] - '0');
        if (v > 0xFFFFFFFFull) return -EINVAL;
    }
    if (i == start) return -EINVAL;
    while (i < len && (buf[i] == '\n' || buf[i] == ' ' || buf[i] == 0)) i++;
    if (i != len) return -EINVAL;
    struct tgroup *g = current->group;
    if (!capable() && g->loginuid != ~0u) return -EPERM;
    uint32_t uid = (uint32_t)v;
    g->sessionid = uid == ~0u ? ~0u : __atomic_add_fetch(&login_sessions, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g->loginuid, uid, __ATOMIC_RELAXED);
    return (int64_t)len;
}

/* ---- maps ---- */

struct map_snap {
    uint64_t start, end, pgoff;
    uint32_t prot, flags;
    struct file *file;
    bool heap, stack;
};

static int show_maps(struct pctx *c, struct sbuf *s)
{
    struct mm *mm = proc_task_mm(c->t);
    if (!mm) return 0;
    /* Copy the areas under the lock, then format without it: naming a file
     * walks dentries and may sleep. */
    mutex_lock(&mm->lock);
    size_t n = deck_count(&mm->vmas), i = 0;
    struct map_snap *snap = kmalloc((n ? n : 1) * sizeof *snap);
    if (!snap) { mutex_unlock(&mm->lock); mm_put(mm); return -ENOMEM; }
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        /* an i386 program's system calls convert in areas above 4 GiB
         * that are the kernel's (sys_ia32.c) */
        if (mm->ia32 && v->start >= 0x100000000ULL) continue;
        struct map_snap *m = &snap[i++];
        m->start = v->start;
        m->end = v->end;
        m->pgoff = v->file ? v->pgoff : 0;
        m->prot = v->prot;
        m->flags = v->flags;
        m->file = v->file ? file_get(v->file) : NULL;
        m->heap = (v->flags & VM_HEAP) != 0;
        m->stack = !v->file && mm->start_stack && v->start <= mm->start_stack &&
                   mm->start_stack < v->end;
    }
    mutex_unlock(&mm->lock);
    mm_put(mm);

    char *path = kmalloc(PATH_MAX);
    for (size_t k = 0; k < i; k++) {
        struct map_snap *m = &snap[k];
        uint32_t dmaj = 0, dmin = 0;
        uint64_t ino = 0;
        if (m->file) {
            struct inode *fi = m->file->inode;
            dmaj = MAJOR(fi->sb ? fi->sb->dev : 0);
            dmin = MINOR(fi->sb ? fi->sb->dev : 0);
            ino = fi->ino;
        }
        size_t line = s->len;
        sb_printf(s, "%08lx-%08lx %c%c%c%c %08lx %02x:%02x %lu ", m->start, m->end,
                  m->prot & PROT_READ ? 'r' : '-', m->prot & PROT_WRITE ? 'w' : '-',
                  m->prot & PROT_EXEC ? 'x' : '-', m->flags & VM_MAYSHARE ? 's' : 'p', m->pgoff,
                  dmaj, dmin, ino);
        const char *name = NULL;
        if (m->file && path) { proc_describe_file(m->file, path, PATH_MAX); name = path; }
        else if (m->heap) name = "[heap]";
        else if (m->stack) name = "[stack]";
        else if (m->flags & VM_MAYSHARE) name = "/dev/zero (deleted)";
        if (name) {
            sb_pad_to(s, line, 72);
            sb_printf(s, " %s", name);
        }
        sb_put(s, "\n", 1);
        if (m->file) file_put(m->file);
    }
    kfree(path);
    kfree(snap);
    return 0;
}

/* ---- limits ---- */

static const struct { const char *name, *unit; } limit_names[RLIM_NLIMITS] = {
    [RLIMIT_CPU] = { "Max cpu time", "seconds" },
    [RLIMIT_FSIZE] = { "Max file size", "bytes" },
    [RLIMIT_DATA] = { "Max data size", "bytes" },
    [RLIMIT_STACK] = { "Max stack size", "bytes" },
    [RLIMIT_CORE] = { "Max core file size", "bytes" },
    [RLIMIT_RSS] = { "Max resident set", "bytes" },
    [RLIMIT_NPROC] = { "Max processes", "processes" },
    [RLIMIT_NOFILE] = { "Max open files", "files" },
    [RLIMIT_MEMLOCK] = { "Max locked memory", "bytes" },
    [RLIMIT_AS] = { "Max address space", "bytes" },
    [RLIMIT_LOCKS] = { "Max file locks", "locks" },
    [RLIMIT_SIGPENDING] = { "Max pending signals", "signals" },
    [RLIMIT_MSGQUEUE] = { "Max msgqueue size", "bytes" },
    [RLIMIT_NICE] = { "Max nice priority", NULL },
    [RLIMIT_RTPRIO] = { "Max realtime priority", NULL },
    [RLIMIT_RTTIME] = { "Max realtime timeout", "us" },
};

static void put_limit(struct sbuf *s, uint64_t v)
{
    if (v == RLIM_INFINITY) sb_printf(s, "%-20s ", "unlimited");
    else sb_printf(s, "%-20lu ", v);
}

static int show_limits(struct pctx *c, struct sbuf *s)
{
    struct tgroup *g = proc_task_group(c->t);
    if (!g) return 0;
    struct rlimit64 rl[RLIM_NLIMITS];
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    memcpy(rl, g->rlim, sizeof rl);
    spin_unlock_irqrestore(&tasklist_lock, f);
    tgroup_put(g);
    sb_printf(s, "%-25s %-20s %-20s %-10s\n", "Limit", "Soft Limit", "Hard Limit", "Units");
    for (int i = 0; i < RLIM_NLIMITS; i++) {
        sb_printf(s, "%-25s ", limit_names[i].name);
        put_limit(s, rl[i].cur);
        put_limit(s, rl[i].max);
        if (limit_names[i].unit) sb_printf(s, "%-10s\n", limit_names[i].unit);
        else sb_put(s, "\n", 1);
    }
    return 0;
}

/* ---- mounts and mountinfo: the process's mount namespace, as seen from
 * its root (mounts outside a chroot are left out, as on Linux) ---- */

static int show_mounts_of(struct pctx *c, struct sbuf *s, bool info)
{
    struct fs_ctx *fc = proc_task_fs(c->t);
    if (!fc) return 0;                  /* exited */
    struct dentry *root = fs_ctx_dir(fc, true);
    fs_ctx_put(fc);
    struct mnt_ns *ns = task_mntns_get(c->t);
    int r = -EAGAIN;
    size_t want = vfs_describe_mounts(ns, root, info, NULL, 0);
    for (int tries = 0; tries < 4; tries++) {
        char *buf = kmalloc(want + 256);
        if (!buf) { r = -ENOMEM; break; }
        size_t got = vfs_describe_mounts(ns, root, info, buf, want + 256);
        if (got < want + 256) {
            sb_put(s, buf, got);
            kfree(buf);
            r = 0;
            break;
        }
        kfree(buf);
        want = got;                     /* mounted meanwhile: try again */
    }
    mntns_put(ns);
    dput(root);
    return r;
}

int proc_show_mounts(struct pctx *c, struct sbuf *s) { return show_mounts_of(c, s, false); }
static int show_mountinfo(struct pctx *c, struct sbuf *s) { return show_mounts_of(c, s, true); }


/* ---- fdinfo ---- */

int proc_show_fdinfo(struct pctx *c, struct sbuf *s)
{
    bool cloexec = false;
    struct file *f = proc_task_fd(c->t, c->n->fd, &cloexec);
    if (!f) return -ENOENT;
    uint32_t flags = f->flags | (cloexec ? O_CLOEXEC : 0);
    sb_printf(s, "pos:\t%lu\nflags:\t0%o\nmnt_id:\t0\nino:\t%lu\n", f->pos, flags, f->inode->ino);
    uint64_t count;
    if (eventfd_count(f, &count)) sb_printf(s, "eventfd-count: %16lx\n", count);
    size_t need = eventpoll_fdinfo(f, NULL, 0);
    if (need) {
        char *buf = kmalloc(need + 1);
        if (buf) {
            size_t got = eventpoll_fdinfo(f, buf, need + 1);
            sb_put(s, buf, got < need ? got : need);
            kfree(buf);
        }
    }
    file_put(f);
    return 0;
}

/* As Linux: "running", or the call a thread waits in with its six
 * arguments, the stack pointer and the instruction after the call. */
static int show_syscall(struct pctx *c, struct sbuf *s)
{
    struct task *t = c->t;
    int32_t nr = __atomic_load_n(&t->sysno, __ATOMIC_RELAXED);
    const struct trap_frame *f = t->uregs;
    if (nr < 0 || !f || t == current) { sb_printf(s, "running\n"); return 0; }
    sb_printf(s, "%d %#lx %#lx %#lx %#lx %#lx %#lx %#lx %#lx\n", nr, f->rdi, f->rsi, f->rdx, f->r10,
              f->r8, f->r9, f->rsp, f->rip);
    return 0;
}

static int show_wchan(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_put(s, "0", 1);
    return 0;
}

/* ---- user namespaces (kernel/proc/userns.c) ---- */

static int show_map(struct pctx *c, struct sbuf *s, int which)
{
    char buf[1024];
    int n = userns_read_map(c->t, which, buf, sizeof buf);
    if (n > 0) sb_put(s, buf, (size_t)n);
    return 0;
}

static int show_uid_map(struct pctx *c, struct sbuf *s) { return show_map(c, s, 0); }
static int show_gid_map(struct pctx *c, struct sbuf *s) { return show_map(c, s, 1); }
static int64_t write_uid_map(struct pctx *c, const char *buf, size_t len) { return userns_write_map(c->t, 0, buf, len); }
static int64_t write_gid_map(struct pctx *c, const char *buf, size_t len) { return userns_write_map(c->t, 1, buf, len); }

static int show_setgroups(struct pctx *c, struct sbuf *s)
{
    char buf[8];
    int n = userns_read_setgroups(c->t, buf, sizeof buf);
    if (n > 0) sb_put(s, buf, (size_t)n);
    return 0;
}

static int64_t write_setgroups(struct pctx *c, const char *buf, size_t len)
{
    return userns_write_setgroups(c->t, buf, len);
}

const struct proc_pid_entry proc_pid_entries[] = {

    { "task",    PK_TASK_DIR,   0555, PE_PID_ONLY, NULL, NULL, PL_NONE },
    { "fd",      PK_FD_DIR,     0500, PE_PRIVATE,  NULL, NULL, PL_NONE },
    { "fdinfo",  PK_FDINFO_DIR, 0500, PE_PRIVATE,  NULL, NULL, PL_NONE },
    { "environ", PK_FILE,       0400, PE_PRIVATE,  show_environ, NULL, PL_NONE },
    { "limits",  PK_FILE,       0444, 0,           show_limits, NULL, PL_NONE },
    { "comm",    PK_FILE,       0644, 0,           show_comm, write_comm, PL_NONE },
    { "cmdline", PK_FILE,       0444, 0,           show_cmdline, NULL, PL_NONE },
    { "loginuid", PK_FILE,      0644, 0,           show_loginuid, write_loginuid, PL_NONE },
    { "sessionid", PK_FILE,     0444, 0,           show_sessionid, NULL, PL_NONE },
    { "stat",    PK_FILE,       0444, 0,           show_stat, NULL, PL_NONE },
    { "statm",   PK_FILE,       0444, 0,           show_statm, NULL, PL_NONE },
    { "status",  PK_FILE,       0444, 0,           show_status, NULL, PL_NONE },
    { "maps",    PK_FILE,       0444, PE_PRIVATE,  show_maps, NULL, PL_NONE },
    { "mounts",  PK_FILE,       0444, 0,           proc_show_mounts, NULL, PL_NONE },
    { "mountinfo", PK_FILE,     0444, 0,           show_mountinfo, NULL, PL_NONE },
    { "wchan",   PK_FILE,       0444, 0,           show_wchan, NULL, PL_NONE },
    { "syscall", PK_FILE,       0400, PE_PRIVATE,  show_syscall, NULL, PL_NONE },
    { "cwd",     PK_LINK,       0777, PE_PRIVATE,  NULL, NULL, PL_CWD },
    { "root",    PK_LINK,       0777, PE_PRIVATE,  NULL, NULL, PL_ROOT },
    { "exe",     PK_LINK,       0777, PE_PRIVATE,  NULL, NULL, PL_EXE },
    { "uid_map", PK_FILE,       0644, 0,           show_uid_map, write_uid_map, PL_NONE },
    { "gid_map", PK_FILE,       0644, 0,           show_gid_map, write_gid_map, PL_NONE },
    { "setgroups", PK_FILE,     0644, 0,           show_setgroups, write_setgroups, PL_NONE },
    { "ns",      PK_NS_DIR,     0511, 0,           NULL, NULL, PL_NONE },

};
const int proc_pid_entry_count = (int)(sizeof proc_pid_entries / sizeof proc_pid_entries[0]);
