/*
 * process.c: creating, ending and waiting for processes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/rr.h>
#include <kernel/ptrace.h>
#include <kernel/proc.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/power.h>
#include <kernel/sched.h>
#include <kernel/seccomp.h>
#include <kernel/landlock.h>
#include <kernel/nsproxy.h>
#include <kernel/pidns.h>

#include <kernel/slab.h>
#include <kernel/userns.h>
#include <kernel/time.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <arch/cpu.h>
#include <arch/fpu.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <lib/string.h>

spinlock_t tasklist_lock = SPINLOCK_INIT("tasklist");
struct task *init_task;

/* Hooks filled in by other parts of the kernel. */
__attribute__((weak)) void tty_session_exit(struct tgroup *g) { (void)g; }

/* ---- thread groups ---- */

static void itimer_real_fire(struct ktimer *tm);

struct tgroup *tgroup_new(void)
{
    struct tgroup *g = kzalloc(sizeof *g);
    if (!g) return NULL;
    g->refs = 1;
    deck_init(&g->threads);
    sigpending_init(&g->shared_pending);
    wait_queue_init(&g->child_wait);
    wait_queue_init(&g->thread_exit_wait);
    wait_queue_init(&g->pt_wait);
    ktimer_init(&g->real_timer, itimer_real_fire, g);
    for (int i = 0; i < RLIM_NLIMITS; i++) g->rlim[i] = (struct rlimit64){ RLIM_INFINITY, RLIM_INFINITY };
    g->rlim[RLIMIT_STACK] = (struct rlimit64){ USER_STACK_SIZE, RLIM_INFINITY };
    g->rlim[RLIMIT_NOFILE] = (struct rlimit64){ FD_MAX, FD_MAX };
    g->rlim[RLIMIT_CORE] = (struct rlimit64){ 0, RLIM_INFINITY };
    g->rlim[RLIMIT_NPROC] = (struct rlimit64){ 4096, 4096 };
    g->rlim[RLIMIT_SIGPENDING] = (struct rlimit64){ 4096, 4096 };
    g->rlim[RLIMIT_MEMLOCK] = (struct rlimit64){ 8 << 20, 8 << 20 };
    /* as Linux: no better nice value and no real-time policy without
     * CAP_SYS_NICE, until a login gives a user some (pam_limits) */
    g->rlim[RLIMIT_NICE] = (struct rlimit64){ 0, 0 };
    g->rlim[RLIMIT_RTPRIO] = (struct rlimit64){ 0, 0 };
    g->loginuid = g->sessionid = ~0u;
    return g;
}

void tgroup_put(struct tgroup *g)
{
    if (!g || __atomic_sub_fetch(&g->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    ktimer_cancel(&g->real_timer);
    ptimers_delete_all(g);
    sigpending_flush(&g->shared_pending);
    userns_put(g->cred.user_ns);
    kfree(g);
}

uint64_t rlimit_cur(int which)
{
    return current->group ? current->group->rlim[which].cur : RLIM_INFINITY;
}

static void itimer_real_fire(struct ktimer *tm)
{
    struct tgroup *g = tm->data;
    if (g->leader) send_signal_group(g->leader, SIGALRM, NULL);
    if (g->real_interval_ns) {
        uint64_t ticks = (g->real_interval_ns * HZ + 999999999ULL) / 1000000000ULL;
        ktimer_arm(&g->real_timer, ticks ? ticks : 1);
    }
}

/* ---- process groups ---- */

struct pgrp_scan { int pgid, sid; bool found; bool orphaned; bool zombies; };

static void scan_pgrp(struct task *t, void *arg)
{
    struct pgrp_scan *s = arg;
    if (!t->group || !task_is_leader(t) || t->state == TASK_DEAD) return;
    bool zombie = t->state == TASK_ZOMBIE && t->group->nr_threads == 0;
    if (zombie && !s->zombies) return;
    if (s->pgid && t->group->pgid != s->pgid) return;
    if (s->sid && t->group->sid != s->sid) return;
    s->found = true;
    if (zombie) return;
    /* A group is orphaned if no member has a parent in a different group
     * of the same session (POSIX 2.2.2.52). */
    struct task *p = t->parent;
    if (p && p->group && p->group->pgid != t->group->pgid && p->group->sid == t->group->sid)
        s->orphaned = false;
}

/* As on Linux, a process group lasts until its last member is reaped: a
 * shell puts the second command of a pipeline into the group of the first
 * even when the first has already exited (and is a zombie). */
bool pgrp_exists_in_session(int pgid, int sid)
{
    struct pgrp_scan s = { pgid, sid, false, true, true };
    for_each_task(scan_pgrp, &s);
    return s.found;
}

int pgrp_is_orphaned(int pgid)
{
    struct pgrp_scan s = { pgid, 0, false, true, false };
    for_each_task(scan_pgrp, &s);
    return s.found && s.orphaned;
}

int proc_pgid(int pid)
{
    struct task *t = task_by_tid(pid);
    if (!t || !t->group) return -ESRCH;
    return t->group->pgid;
}

struct stopped_scan { int pgid; bool stopped; };

static void scan_stopped(struct task *t, void *arg)
{
    struct stopped_scan *s = arg;
    if (t->group && task_is_leader(t) && t->group->pgid == s->pgid && t->group->stop_signal)
        s->stopped = true;
}

/* POSIX: when a process group becomes orphaned and has a stopped member,
 * every member gets SIGHUP then SIGCONT so it does not stay stopped forever. */
static void check_orphaned_pgrp(int pgid)
{
    if (!pgid || !pgrp_is_orphaned(pgid)) return;
    struct stopped_scan s = { pgid, false };
    for_each_task(scan_stopped, &s);
    if (!s.stopped) return;
    kill_pgrp(pgid, SIGHUP, NULL);
    kill_pgrp(pgid, SIGCONT, NULL);
}

/* ---- notifying the parent ---- */

static bool parent_wants_no_zombies(struct task *parent)
{
    if (!parent || !parent->sighand) return false;
    struct k_sigaction *a = &parent->sighand->action[SIGCHLD - 1];
    return a->handler == SIG_IGN || (a->flags & SA_NOCLDWAIT);
}

/* Kernel ticks to the clock ticks (USER_HZ, 100 a second) siginfo carries. */
static int64_t clock_ticks(uint64_t ticks) { return (int64_t)(ticks * 100 / HZ); }

static void fill_chld_info(struct ksiginfo *info, struct task *leader, int code, int status)
{
    memset(info, 0, sizeof *info);
    info->si_signo = SIGCHLD;
    info->si_code = code;
    /* as the parent's namespaces name the child */
    struct task *to = leader->parent;
    info->chld.pid = to ? task_tgid_nr_ns(leader, task_pidns(to)) : leader->tgid;
    info->chld.status = status;
    struct user_ns *uns = to && to->group && to->group->cred.user_ns ? to->group->cred.user_ns : &init_user_ns;
    info->chld.uid = from_kuid_munged(uns, leader->group->cred.uid);
    info->chld.utime = clock_ticks(leader->group->dead_utime);   /* siginfo uses USER_HZ */
    info->chld.stime = clock_ticks(leader->group->dead_stime);
}

void notify_parent_stop(struct task *leader, int why, int sig)
{
    struct task *parent = leader->parent;
    if (!parent || !parent->group) return;
    struct k_sigaction *a = &parent->sighand->action[SIGCHLD - 1];
    if (!(a->flags & SA_NOCLDSTOP)) {
        struct ksiginfo info;
        fill_chld_info(&info, leader, why, sig);
        send_signal_group(parent, SIGCHLD, &info);
    }
    wake_up(&parent->group->child_wait);
}

/* ---- creation ---- */

static void *alloc_fpu_area(void)
{
    size_t n = fpu_state_size();
    /* Zeroed: XSAVE writes only XSTATE_BV of the header, and XRSTOR
     * faults on anything but zeros in XCOMP_BV and the reserved bytes
     * (CPUs with compacted saves, Zen 4 among them, check them). */
    void *a = kzalloc(n < 1024 ? 1024 : n);
    if (a && ((uint64_t)a & 63)) panic("fpu area misaligned");
    return a;
}

static void fork_child_start(void *arg)
{
    struct trap_frame *f = arg;
    struct task *t = current;
    if (t->set_child_tid) {
        int tid = task_pid_vnr(t);
        copy_to_user((void *)t->set_child_tid, &tid, sizeof tid);
    }
    if (t->rr) rr_child_start(f);
    trap_exit_to_user(f);
    if (t->rr) rr_child_started();
    enter_user(f);
}

static void release_task(struct task *t);

int64_t do_clone(uint64_t flags, uint64_t newsp, uint64_t ptid, uint64_t ctid,
                 uint64_t tls, struct trap_frame *f)
{
    struct task *cur = current;
    if ((flags & CLONE_THREAD) && !(flags & CLONE_SIGHAND)) return -EINVAL;
    if ((flags & CLONE_SIGHAND) && !(flags & CLONE_VM)) return -EINVAL;
    int err = ns_clone_check(flags);
    if (err) return err;
    if (cur->group->exiting) return -EINTR;
    /* A chrooted process may not make a user namespace (Linux). */
    if ((flags & CLONE_NEWUSER) && fs_chrooted(cur->fs, task_nsproxy(cur)->mnt)) return -EPERM;

    struct task *t = task_alloc(cur->name);
    if (!t) return -ENOMEM;
    t->fpu = alloc_fpu_area();
    if (!t->fpu) { task_free(t); return -ENOMEM; }
    fpu_save(t->fpu);           /* the child starts with our live FPU registers */

    err = -ENOMEM;
    /* address space */
    if (flags & CLONE_VM) {
        mm_get(cur->mm);
        t->mm = cur->mm;
    } else {
        mutex_lock(&cur->mm->lock);
        t->mm = mm_dup(cur->mm);
        mutex_unlock(&cur->mm->lock);
        if (!t->mm) goto fail;
    }
    /* files and cwd */
    if (flags & CLONE_FILES) { __atomic_add_fetch(&cur->files->refs, 1, __ATOMIC_RELAXED); t->files = cur->files; }
    else if (!(t->files = files_dup(cur->files))) goto fail;
    if (flags & CLONE_FS) { __atomic_add_fetch(&cur->fs->refs, 1, __ATOMIC_RELAXED); t->fs = cur->fs; }
    else if (!(t->fs = fs_ctx_dup(cur->fs))) goto fail;
    /* signal handlers */
    if (flags & CLONE_SIGHAND) { __atomic_add_fetch(&cur->sighand->refs, 1, __ATOMIC_RELAXED); t->sighand = cur->sighand; }
    else if (!(t->sighand = sighand_dup(cur->sighand))) goto fail;
    sigpending_init(&t->pending);
    t->blocked = cur->blocked;
    if (!(flags & CLONE_VM) || (flags & CLONE_VFORK)) {
        t->altstack_sp = cur->altstack_sp;
        t->altstack_size = cur->altstack_size;
        t->altstack_flags = cur->altstack_flags;
    }

    /* thread group */
    if (flags & CLONE_THREAD) {
        __atomic_add_fetch(&cur->group->refs, 1, __ATOMIC_RELAXED);
        t->group = cur->group;
    } else {
        struct tgroup *g = tgroup_new();
        if (!g) goto fail;
        struct tgroup *pg = cur->group;
        g->pgid = pg->pgid;
        g->sid = pg->sid;
        g->tty = pg->tty;
        g->loginuid = pg->loginuid;
        g->sessionid = pg->sessionid;
        g->cred = pg->cred;
        userns_get(g->cred.user_ns);
        g->undumpable = pg->undumpable;
        memcpy(g->rlim, pg->rlim, sizeof g->rlim);
        g->leader = t;
        t->group = g;
    }

    /* An i386 program's CLONE_SETTLS names a TLS descriptor, not a base. */
    sched_fork(t, cur);
    seccomp_fork(t, cur);
    landlock_fork(t, cur);
    memcpy(t->tls, cur->tls, sizeof t->tls);
    bool settls32 = (flags & CLONE_SETTLS) && cur->mm->ia32;
    if (settls32 && (err = ia32_clone_tls(t, tls)) < 0) goto fail;

    /* Namespaces: a new user namespace for the child's credentials first,
     * then the others (owned by it), then its numbers in its pid namespace. */
    if ((flags & CLONE_NEWUSER) && (err = userns_create(&t->group->cred))) goto fail;
    if ((err = ns_clone(t, cur, flags, &t->group->cred))) goto fail;
    struct pid_ns *pns = (flags & CLONE_THREAD) ? task_pidns(cur) : task_nsproxy(t)->pid_for_children;
    err = task_register(t);
    if (err < 0) goto fail;
    if ((err = pidns_attach(t, pns))) goto fail;
    /* The first process of a new pid namespace is its init. */
    if (pns != &init_pid_ns && !(flags & CLONE_THREAD) && !pns->reaper) pns->reaper = t;
    t->tgid = (flags & CLONE_THREAD) ? cur->tgid : t->tid;
    if (!(flags & CLONE_THREAD)) __atomic_add_fetch(&total_forks, 1, __ATOMIC_RELAXED);
    t->exit_signal = (flags & CLONE_THREAD) ? 0 : (int)(flags & CSIGNAL);
    task_sync_user_state(cur);
    t->user_ds = cur->user_ds;
    t->user_es = cur->user_es;
    t->user_fs = cur->user_fs;
    t->user_gs = cur->user_gs;
    t->fs_base = (flags & CLONE_SETTLS) && !settls32 ? tls : cur->fs_base;
    t->ia32_scratch = (flags & CLONE_VM) ? 0 : cur->ia32_scratch;
    t->user_gs_base = cur->user_gs_base;
    t->start_ns = clock_monotonic_ns();
    if (flags & CLONE_CHILD_SETTID) t->set_child_tid = ctid;
    if (flags & CLONE_CHILD_CLEARTID) t->clear_child_tid = ctid;

    /* The child's user registers: ours, returning 0. */
    t->uregs = (struct trap_frame *)(t->kstack_top - TRAP_FRAME_SIZE);
    *t->uregs = *f;
    t->uregs->rax = 0;
    t->uregs->error = (uint64_t)-2;
    if (newsp) t->uregs->rsp = newsp;
    task_prepare_stack(t, fork_child_start, t->uregs);

    struct completion vfork;
    if (flags & CLONE_VFORK) {
        completion_init(&vfork);
        t->vfork_done = &vfork;
    }

    /* The parent sees the child's number in its own pid namespace. */
    int tid = task_pid_nr_ns(t, task_pidns(cur));
    if (flags & CLONE_PARENT_SETTID) copy_to_user((void *)ptid, &tid, sizeof tid);

    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    struct tgroup *g = t->group;
    deck_push_back(&g->threads, &t->thread_node);
    g->nr_threads++;
    if (flags & CLONE_THREAD) {
        t->parent = cur->parent;
    } else {
        t->parent = (flags & CLONE_PARENT) ? cur->group->leader->parent : cur->group->leader;
        if (!t->parent) t->parent = cur->group->leader;
        deck_push_back(&t->parent->children, &t->sibling);
    }
    spin_unlock_irqrestore(&tasklist_lock, fl);

    if (cur->rr) rr_clone(cur, t, flags);
    wake_up_new(t);

    if (flags & CLONE_VFORK) {
        /* The child borrows our memory until it execs or exits. */
        wait_event(&vfork.wq, vfork.done);
    }
    return tid;

fail:
    if (t->mm) mm_put(t->mm);
    if (t->files) files_put(t->files);
    if (t->fs) fs_ctx_put(t->fs);
    t->mm = NULL;
    t->files = NULL;
    t->fs = NULL;
    /* task_free lets go of the group, the handlers, the namespaces and
     * the pid (process_free, ns_exit). */
    if (!t->sighand || !t->group) {
        if (t->sighand) sighand_put(t->sighand);
        if (t->group) tgroup_put(t->group);
        t->sighand = NULL;
        t->group = NULL;
    }
    task_free(t);
    return err;

}

/* ---- exit ---- */

/* Who adopts the orphans of `leader`: the nearest ancestor that asked to
 * (PR_SET_CHILD_SUBREAPER) within its pid namespace, else the init of
 * that namespace, else PID 1.  Tasklist locked. */
static struct task *find_reaper(struct task *leader)
{
    struct pid_ns *ns = task_pidns(leader);
    struct task *nsinit = ns == &init_pid_ns ? init_task : ns->reaper;
    for (struct task *p = leader->parent; p && p != nsinit; p = p->parent) {
        if (!p->group || p->group->exiting || p->state == TASK_ZOMBIE || p->state == TASK_DEAD) continue;
        if (p->group->subreaper && task_pidns(p) == ns) return p;
        if (p->parent == p) break;
    }
    if (nsinit && nsinit != leader && nsinit->state != TASK_DEAD) return nsinit;
    /* the namespace's init itself: its orphans go up a namespace */
    struct task *up = pidns_reaper_for(leader);
    if (up) return up;
    return init_task == leader ? NULL : init_task;
}

/* Give the children of `leader` to their new reaper. */
static void reparent_children(struct task *leader)
{
    /* init itself is exiting (the system stops next): nobody adopts. */
    struct task *reaper = find_reaper(leader);

    bool zombies = false;
    while (!deck_empty(&leader->children)) {
        struct task *c = deck_entry(deck_pop_front(&leader->children), struct task, sibling);
        ptrace_tracer_gone(c);
        c->parent = reaper;
        /* Threads of the child keep pointing at the old parent; fix them. */
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &c->group->threads)
            deck_entry(pos, struct task, thread_node)->parent = reaper;
        if (reaper) deck_push_back(&reaper->children, &c->sibling);
        if (c->state == TASK_ZOMBIE && c->group->nr_threads == 0) zombies = true;
    }
    if (zombies && reaper) {
        send_signal_group(reaper, SIGCHLD, NULL);
        wake_up(&reaper->group->child_wait);
    }
}

/* The last thread of a process is gone: tell the parent (tasklist locked). */
static void exit_notify(struct task *leader)
{
    struct tgroup *g = leader->group;
    /* The init of a pid namespace takes the namespace with it. */
    if (pidns_is_child_init(leader)) pidns_init_exiting(leader);
    reparent_children(leader);

    struct task *parent = leader->parent;
    int status = g->exit_status;
    if (parent && (leader->rr_reap || (leader->exit_signal == SIGCHLD && parent_wants_no_zombies(parent)))) {
        /* Nobody will wait: reap at once. */
        deck_remove(&parent->children, &leader->sibling);
        leader->parent = NULL;
        if (leader == current) leader->state = TASK_DEAD;
        else release_task(leader);
        wake_up(&parent->group->child_wait);
        return;
    }
    if (parent && leader->exit_signal) {
        struct ksiginfo info;
        int code = (status & 0x7f) ? ((status & WCOREFLAG) ? CLD_DUMPED : CLD_KILLED) : CLD_EXITED;
        fill_chld_info(&info, leader, code, (status & 0x7f) ? (status & 0x7f) : (status >> 8) & 0xff);
        send_signal_group(parent, leader->exit_signal, &info);
    }
    if (parent) wake_up(&parent->group->child_wait);
}

/*
 * PID 1 has nothing to hand its children to, so its end is the system's end.
 * Linux panics here; we do too, except in automated runs (`panic=exit`),
 * where init's exit status becomes QEMU's: 0 -> 1 (success), else 3.
 */
static __noreturn void init_exited(int status)
{
    if (panic_exits_qemu) {
        printk("init: exited with status 0x%x, leaving QEMU\n", status);
        qemu_exit(status == 0 ? 0 : 1);
    }
    if (status & 0x7F)
        panic("init was killed by signal %d", status & 0x7F);
    panic("init exited with status %d", (status >> 8) & 0xFF);
}

__noreturn void do_exit(int status)
{
    struct task *t = current;
    if (!t->group) task_exit(status);

    futex_exit_robust_list(t);
    /* the last thread of its process: SEM_UNDO is taken back now, while it
       may still sleep (a race of two last threads at once misses it) */
    if (__atomic_load_n(&t->group->nr_threads, __ATOMIC_RELAXED) == 1) sem_exit(t->tgid);
    if (t->clear_child_tid && t->mm && t->mm->users > 1) {
        int zero = 0;
        copy_to_user((void *)t->clear_child_tid, &zero, sizeof zero);
        futex_wake(t->clear_child_tid, 1);
    }
    if (t->vfork_done) { complete(t->vfork_done); t->vfork_done = NULL; }
    /* After the writes above: a recorded thread still holds its turn while
     * it clears its tid, so other threads see the write at the same point
     * in a replay. */
    if (t->rr) rr_task_exit(t, status);

    ia32_scratch_free(t, t->mm);
    task_lock(t);
    struct mm *mm = t->mm;
    struct files *files = t->files;
    struct fs_ctx *fs = t->fs;
    t->mm = NULL;
    t->files = NULL;
    t->fs = NULL;
    task_unlock(t);
    mm_activate(NULL);
    if (mm) mm_put(mm);
    files_put(files);
    fs_ctx_put(fs);
    /* Its namespaces go now (a mount namespace's end may sleep); the pid
     * stays in its pid namespace until the zombie is reaped. */
    task_lock(t);
    struct nsproxy *nsp = t->nsproxy;
    t->nsproxy = NULL;
    task_unlock(t);
    nsproxy_put(nsp);
    landlock_exit(t);


    struct tgroup *g = t->group;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    spin_lock(&t->sighand->lock);
    if (!g->exiting && g->nr_threads == 1) g->exit_status = status;
    g->dead_utime += t->utime_ticks;
    g->dead_stime += t->stime_ticks;
    sigpending_flush(&t->pending);
    signal_thread_exit(t);          /* shared signals it was to take go to another thread */
    /* Leaving during a group stop must not leave the stop waiting for us. */
    if (t->stop_pending && g->stop_count > 0) g->stop_count--;
    t->stop_pending = false;
    spin_unlock(&t->sighand->lock);
    g->nr_threads--;
    bool last = g->nr_threads == 0;
    bool was_session_leader = last && g->sid == t->tgid;
    int pgid = g->pgid;

    if (!task_is_leader(t)) {
        deck_remove(&g->threads, &t->thread_node);
        t->state = TASK_DEAD;                       /* threads reap themselves */
        if (last && g->leader->state == TASK_ZOMBIE) exit_notify(g->leader);
    } else {
        t->state = TASK_ZOMBIE;
        if (last) exit_notify(t);
    }
    wake_up(&g->thread_exit_wait);
    spin_unlock_irqrestore(&tasklist_lock, fl);

    if (last && t->tgid == 1) init_exited(g->exit_status);
    if (last) {
        ktimer_cancel(&g->real_timer);
        ptimers_delete_all(g);
        if (was_session_leader) tty_session_exit(g);
        check_orphaned_pgrp(pgid);
    }
    cli();
    schedule();
    panic("do_exit: task %d ran again", t->tid);
}

__noreturn void do_group_exit(int status)
{
    struct task *t = current;
    struct tgroup *g = t->group;
    uint64_t fl = spin_lock_irqsave(&t->sighand->lock);
    if (g->execing) {
        /* Another thread is in execve and killed us: only this thread ends. */
        spin_unlock_irqrestore(&t->sighand->lock, fl);
        do_exit(status);
    }
    if (!g->exiting) {
        g->exiting = true;
        g->exit_status = status;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &g->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            if (th == t) continue;
            th->pending.set |= SIGBIT(SIGKILL);
            wake_up_state(th, WAKE_SLEEPING | WAKE_STOPPED);
        }
    }
    status = g->exit_status;
    spin_unlock_irqrestore(&t->sighand->lock, fl);
    do_exit(status);
}

/* Free a reaped zombie (tasklist locked, or the task is unreachable). */
static void release_task(struct task *t)
{
    /* A zombie may still be switching away on another CPU. */
    while (__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE)) cpu_relax();
    struct tgroup *g = t->group;
    if (g) {
        if (deck_node_linked(&t->thread_node)) deck_remove(&g->threads, &t->thread_node);
        g->leader = NULL;
    }
    t->state = TASK_DEAD;
    task_lock(t);
    struct sighand *sh = t->sighand;
    t->sighand = NULL;
    t->group = NULL;
    task_unlock(t);
    sighand_put(sh);
    if (g) tgroup_put(g);
    task_free(t);
}

/* Called by the scheduler for a DEAD task that was a user thread. */
void process_free(struct task *t)
{
    if (t->group) {
        task_lock(t);
        struct sighand *sh = t->sighand;
        struct tgroup *g = t->group;
        t->sighand = NULL;
        t->group = NULL;
        task_unlock(t);
        sighand_put(sh);
        tgroup_put(g);
    }
}

/* ---- wait4 ---- */

struct rusage_k {
    int64_t utime_sec, utime_usec, stime_sec, stime_usec;
    int64_t rest[14];
};

static void ticks_to_tv(uint64_t ticks, int64_t *sec, int64_t *usec)
{
    *sec = (int64_t)(ticks / HZ);
    *usec = (int64_t)((ticks % HZ) * (1000000 / HZ));
}

/* pid is the caller's pid namespace's number. */
static bool wait_matches(struct task *c, int pid, struct tgroup *me)
{
    if (pid > 0) return task_tgid_vnr(c) == pid;
    if (pid == -1) return true;
    if (pid == 0) return c->group->pgid == me->pgid;
    return c->group->pgid == pid_global_of_vnr(-pid);
}


/*
 * The engine behind wait4 and waitid.  `pid` selects children as wait4
 * does (>0 one process, -1 any, 0 my process group, <-1 group -pid);
 * `options` are waitid's (WEXITED, WSTOPPED, WCONTINUED, WNOHANG,
 * WNOWAIT, __WALL, __WCLONE).  Returns the child's pid, 0 for WNOHANG with
 * nothing to report, or -ECHILD / -ERESTARTSYS.
 */
static int64_t do_wait(int pid, int options, struct wait_result *res)
{
    struct task *me = current->group->leader;
    struct tgroup *mg = current->group;
    for (;;) {
        prepare_to_wait(&mg->child_wait, TASK_SLEEPING);
        uint64_t fl = spin_lock_irqsave(&tasklist_lock);
        bool any = false;
        struct wait_result r = { 0 };
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &me->children) {
            struct task *c = deck_entry(pos, struct task, sibling);
            if (!wait_matches(c, pid, mg)) continue;
            /* Children with a non-SIGCHLD exit signal count only with __WALL/__WCLONE. */
            if ((c->exit_signal != SIGCHLD) != !!(options & __WCLONE) && !(options & __WALL)) continue;
            any = true;
            struct tgroup *g = c->group;
            if ((options & WEXITED) && c->state == TASK_ZOMBIE && g->nr_threads == 0) {
                r.status = g->exit_status;
                r.pid = task_tgid_vnr(c);
                r.uid = from_kuid_munged(current_user_ns(), g->cred.uid);
                r.why = WAIT_EXITED;
                r.cu = g->dead_utime + g->child_utime;
                r.cs = g->dead_stime + g->child_stime;
                if (!(options & WNOWAIT)) {
                    mg->child_utime += r.cu;
                    mg->child_stime += r.cs;
                    deck_remove(&me->children, &c->sibling);
                    release_task(c);
                }
                break;
            }
            int pst;
            if (ptrace_wait_report(c, &pst)) {
                /* A debugger stop: reported whatever the options. */
                r.status = pst;
                r.pid = task_tgid_vnr(c);
                r.uid = from_kuid_munged(current_user_ns(), g->cred.uid);
                r.why = WAIT_STOPPED;
                if (!(options & WNOWAIT)) ptrace_wait_reported(c);
                break;
            }
            if ((options & WSTOPPED) && g->stop_unreported && g->stop_signal) {
                r.status = W_STOPCODE(g->stop_signal);
                r.pid = task_tgid_vnr(c);
                r.uid = from_kuid_munged(current_user_ns(), g->cred.uid);
                r.why = WAIT_STOPPED;
                if (!(options & WNOWAIT)) g->stop_unreported = false;
                break;
            }
            if ((options & WCONTINUED) && g->cont_unreported) {
                r.status = W_CONTINUED;
                r.pid = task_tgid_vnr(c);
                r.uid = from_kuid_munged(current_user_ns(), g->cred.uid);
                r.why = WAIT_CONTINUED;
                if (!(options & WNOWAIT)) g->cont_unreported = false;
                break;
            }
        }
        spin_unlock_irqrestore(&tasklist_lock, fl);
        if (r.pid || !any || (options & WNOHANG) || signal_pending(current)) {
            finish_wait(&mg->child_wait);
            *res = r;
            if (r.pid) return r.pid;
            if (!any) return -ECHILD;
            if (options & WNOHANG) return 0;
            return -ERESTARTSYS;
        }
        schedule();
    }
}

static int put_rusage(void *urusage, const struct wait_result *r)
{
    if (!urusage) return 0;
    struct rusage_k ru;
    memset(&ru, 0, sizeof ru);
    ticks_to_tv(r->cu, &ru.utime_sec, &ru.utime_usec);
    ticks_to_tv(r->cs, &ru.stime_sec, &ru.stime_usec);
    return copy_to_user(urusage, &ru, sizeof ru) ? -EFAULT : 0;
}

int64_t do_wait4(int pid, int *ustatus, int options, void *urusage)
{
    if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | WNOWAIT | __WALL | __WCLONE | __WNOTHREAD))
        return -EINVAL;
    struct wait_result r;
    int64_t got = do_wait(pid, options | WEXITED, &r);
    if (got <= 0) return got;
    if (ustatus && copy_to_user(ustatus, &r.status, sizeof r.status)) return -EFAULT;
    if (put_rusage(urusage, &r)) return -EFAULT;
    return got;
}

#define P_ALL  0
#define P_PID  1
#define P_PGID 2

/*
 * waitid: as wait4, but the caller says which state changes it wants
 * (WEXITED, WSTOPPED, WCONTINUED) and gets a siginfo instead of a status
 * word.  Returns 0; with WNOHANG and nothing to report, the siginfo is
 * zeroed (si_pid 0), as Linux does.
 */
int64_t do_waitid(int idtype, int id, struct ksiginfo *uinfo, int options, void *urusage)
{
    if (options & ~(WNOHANG | WEXITED | WSTOPPED | WCONTINUED | WNOWAIT | __WALL | __WCLONE | __WNOTHREAD))
        return -EINVAL;
    if (!(options & (WEXITED | WSTOPPED | WCONTINUED))) return -EINVAL;
    int pid;
    switch (idtype) {
    case P_ALL:  pid = -1; break;
    case P_PID:  if (id <= 0) return -EINVAL; pid = id; break;
    case P_PGID: if (id < 0) return -EINVAL; pid = id ? -id : 0; break;
    default:     return -EINVAL;   /* P_PIDFD: no pidfds yet */
    }
    struct wait_result r;
    int64_t got = do_wait(pid, options, &r);
    if (got < 0) return got;
    struct ksiginfo info;
    memset(&info, 0, sizeof info);
    if (got > 0) {
        info.si_signo = SIGCHLD;
        info.chld.pid = r.pid;
        info.chld.uid = r.uid;
        if (r.why == WAIT_STOPPED) {
            info.si_code = CLD_STOPPED;
            info.chld.status = (r.status >> 8) & 0xff;
        } else if (r.why == WAIT_CONTINUED) {
            info.si_code = CLD_CONTINUED;
            info.chld.status = SIGCONT;
        } else if ((r.status & 0x7f) == 0) {
            info.si_code = CLD_EXITED;
            info.chld.status = (r.status >> 8) & 0xff;
        } else {
            info.si_code = (r.status & WCOREFLAG) ? CLD_DUMPED : CLD_KILLED;
            info.chld.status = r.status & 0x7f;
        }
        info.chld.utime = clock_ticks(r.cu);
        info.chld.stime = clock_ticks(r.cs);
    }
    if (uinfo && copy_to_user(uinfo, &info, sizeof info)) return -EFAULT;
    if (got > 0 && put_rusage(urusage, &r)) return -EFAULT;
    return 0;
}

/* ---- PID 1 ---- */

void proc_start_init(const char *path, char *const argv[], char *const envp[])
{
    struct task *t = current;
    struct tgroup *g = tgroup_new();
    t->sighand = sighand_new();
    t->files = files_new();
    t->fs = fs_ctx_new();
    t->fpu = alloc_fpu_area();
    if (!g || !t->sighand || !t->files || !t->fs || !t->fpu) panic("init: out of memory");
    fpu_state_init(t->fpu);
    fpu_restore(t->fpu);
    sigpending_init(&t->pending);
    g->leader = t;
    g->pgid = g->sid = t->tid;
    cred_init_root(&g->cred);          /* every capability, in the first user namespace */
    g->nr_threads = 1;
    deck_push_back(&g->threads, &t->thread_node);
    t->group = g;
    t->tgid = t->tid;
    t->flags &= ~TF_KTHREAD;
    t->exit_signal = SIGCHLD;
    t->start_ns = clock_monotonic_ns();
    init_task = t;

    /* stdin/stdout/stderr on the console */
    struct file *con;
    if (vfs_open("/dev/console", O_RDWR, 0, &con) == 0) {
        fd_install(t->files, con, 0, false);
        fd_install(t->files, file_get(con), 1, false);
        fd_install(t->files, file_get(con), 2, false);
    } else {
        printk("init: no /dev/console\n");
    }

    struct trap_frame f;
    memset(&f, 0, sizeof f);
    int r = do_execve(path, argv, envp, false, &f);
    if (r) panic("init: cannot run %s: error %d", path, r);
    printk("init: started %s as PID %d\n", path, t->tid);
    cli();
    enter_user(&f);
}
