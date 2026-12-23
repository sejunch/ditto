/*
 * sys_proc.c: processes, signals, identity and system information.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/vfs.h>
#include <kernel/uts.h>
#include <kernel/pmm.h>
#include <kernel/power.h>
#include <kernel/printk.h>
#include <kernel/random.h>
#include <kernel/time.h>
#include <kernel/slab.h>
#include <arch/cpu.h>
#include <arch/percpu.h>
#include <lib/string.h>

/* ---- creating and ending ---- */

int64_t sys_exit(int code) { do_exit((code & 0xff) << 8); }
int64_t sys_exit_group(int code) { do_group_exit((code & 0xff) << 8); }

int64_t sys_fork(void) { return do_clone(SIGCHLD, 0, 0, 0, 0, sys_frame()); }
int64_t sys_vfork(void) { return do_clone(CLONE_VM | CLONE_VFORK | SIGCHLD, 0, 0, 0, 0, sys_frame()); }

int64_t sys_clone(uint64_t flags, uint64_t newsp, uint64_t ptid, uint64_t ctid, uint64_t tls)
{
    return do_clone(flags, newsp, ptid, ctid, tls, sys_frame());
}

struct clone_args_k {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls;
    uint64_t set_tid, set_tid_size, cgroup;
};

int64_t sys_clone3(const struct clone_args_k *uargs, uint64_t size)
{
    struct clone_args_k a;
    memset(&a, 0, sizeof a);
    if (size < 64 || size > 4096) return -EINVAL;
    if (copy_from_user(&a, uargs, size < sizeof a ? size : sizeof a)) return -EFAULT;
    if (a.flags & (CSIGNAL | CLONE_PIDFD | CLONE_DETACHED)) return -EINVAL;
    if (a.exit_signal > NSIG || a.set_tid_size) return -EINVAL;
    if ((a.stack == 0) != (a.stack_size == 0)) return -EINVAL;
    uint64_t sp = a.stack ? a.stack + a.stack_size : 0;
    return do_clone(a.flags | a.exit_signal, sp, a.parent_tid, a.child_tid, a.tls, sys_frame());
}

int64_t sys_execve(const char *path, char *const *argv, char *const *envp)
{
    return do_execve(path, argv, envp, true, sys_frame());
}

int64_t sys_execveat(int dirfd, const char *upath, char *const *argv, char *const *envp, int flags)
{
    /* Only the forms that name a path the usual way. */
    char p[2];
    if (flags) return -EINVAL;
    if (dirfd != AT_FDCWD) {
        if (copy_from_user(p, upath, 1)) return -EFAULT;
        if (p[0] != '/') return -ENOSYS;
    }
    return do_execve(upath, argv, envp, true, sys_frame());
}

int64_t sys_wait4(int pid, int *status, int options, void *rusage)
{
    return do_wait4(pid, status, options, rusage);
}

/* ---- ids ---- */

int64_t sys_getpid(void) { return current->tgid; }
int64_t sys_gettid(void) { return current->tid; }

int64_t sys_getppid(void)
{
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct task *leader = current->group->leader;
    int r = leader && leader->parent ? leader->parent->tgid : 0;
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

static struct cred *cred(void) { return &current->group->cred; }

int64_t sys_getuid(void) { return cred()->uid; }
int64_t sys_geteuid(void) { return cred()->euid; }
int64_t sys_getgid(void) { return cred()->gid; }
int64_t sys_getegid(void) { return cred()->egid; }

/* Everyone starts as root; dropping privileges works as on Linux, but
 * nothing checks permissions yet, so it is bookkeeping only. */
int64_t sys_setresuid(uint32_t r, uint32_t e, uint32_t s)
{
    struct cred *c = cred();
    if (c->euid != 0) {
        uint32_t ok[3] = { c->uid, c->euid, c->suid };
        uint32_t want[3] = { r, e, s };
        for (int i = 0; i < 3; i++) {
            if (want[i] == (uint32_t)-1) continue;
            if (want[i] != ok[0] && want[i] != ok[1] && want[i] != ok[2]) return -EPERM;
        }
    }
    if (r != (uint32_t)-1) c->uid = r;
    if (e != (uint32_t)-1) c->euid = c->fsuid = e;
    if (s != (uint32_t)-1) c->suid = s;
    return 0;
}

int64_t sys_setresgid(uint32_t r, uint32_t e, uint32_t s)
{
    struct cred *c = cred();
    if (c->euid != 0) {
        uint32_t ok[3] = { c->gid, c->egid, c->sgid };
        uint32_t want[3] = { r, e, s };
        for (int i = 0; i < 3; i++) {
            if (want[i] == (uint32_t)-1) continue;
            if (want[i] != ok[0] && want[i] != ok[1] && want[i] != ok[2]) return -EPERM;
        }
    }
    if (r != (uint32_t)-1) c->gid = r;
    if (e != (uint32_t)-1) c->egid = c->fsgid = e;
    if (s != (uint32_t)-1) c->sgid = s;
    return 0;
}

int64_t sys_setuid(uint32_t u)
{
    return cred()->euid == 0 ? sys_setresuid(u, u, u) : sys_setresuid((uint32_t)-1, u, (uint32_t)-1);
}

int64_t sys_setgid(uint32_t g)
{
    return cred()->euid == 0 ? sys_setresgid(g, g, g) : sys_setresgid((uint32_t)-1, g, (uint32_t)-1);
}

int64_t sys_setreuid(uint32_t r, uint32_t e) { return sys_setresuid(r, e, (uint32_t)-1); }
int64_t sys_setregid(uint32_t r, uint32_t e) { return sys_setresgid(r, e, (uint32_t)-1); }

int64_t sys_getresuid(uint32_t *r, uint32_t *e, uint32_t *s)
{
    struct cred *c = cred();
    if (put_user(c->uid, r) || put_user(c->euid, e) || put_user(c->suid, s)) return -EFAULT;
    return 0;
}

int64_t sys_getresgid(uint32_t *r, uint32_t *e, uint32_t *s)
{
    struct cred *c = cred();
    if (put_user(c->gid, r) || put_user(c->egid, e) || put_user(c->sgid, s)) return -EFAULT;
    return 0;
}

int64_t sys_getgroups(int size, uint32_t *list)
{
    struct cred *c = cred();
    if (size < 0) return -EINVAL;
    if (size == 0) return c->ngroups;
    if (size < c->ngroups) return -EINVAL;
    if (copy_to_user(list, c->groups, (size_t)c->ngroups * 4)) return -EFAULT;
    return c->ngroups;
}

int64_t sys_setgroups(int size, const uint32_t *list)
{
    struct cred *c = cred();
    if (c->euid != 0) return -EPERM;
    if (size < 0 || size > 16) return -EINVAL;
    uint32_t g[16];
    if (copy_from_user(g, list, (size_t)size * 4)) return -EFAULT;
    memcpy(c->groups, g, (size_t)size * 4);
    c->ngroups = size;
    return 0;
}

int64_t sys_setfsuid(uint32_t u) { uint32_t o = cred()->fsuid; if (u != (uint32_t)-1) cred()->fsuid = u; return o; }
int64_t sys_setfsgid(uint32_t g) { uint32_t o = cred()->fsgid; if (g != (uint32_t)-1) cred()->fsgid = g; return o; }

/* ---- process groups and sessions ---- */

int64_t sys_setpgid(int pid, int pgid)
{
    struct task *me = current->group->leader;
    if (pid == 0) pid = me->tgid;
    if (pgid == 0) pgid = pid;
    if (pgid < 0) return -EINVAL;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    int r = 0;
    struct task *t = task_by_tid(pid);
    if (!t || !t->group || t->tgid != pid) { r = -ESRCH; goto out; }
    t = t->group->leader;
    if (t != me && t->parent != me) { r = -ESRCH; goto out; }
    if (t->group->sid != me->group->sid) { r = -EPERM; goto out; }
    if (t->group->sid == t->tgid) { r = -EPERM; goto out; }      /* a session leader */
    if (pgid != pid && !pgrp_exists_in_session(pgid, me->group->sid)) { r = -EPERM; goto out; }
    t->group->pgid = pgid;
out:
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

int64_t sys_getpgid(int pid)
{
    if (pid == 0) return current->group->pgid;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    int r = proc_pgid(pid);
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

int64_t sys_getpgrp(void) { return current->group->pgid; }

int64_t sys_setsid(void)
{
    struct tgroup *g = current->group;
    int pid = current->tgid;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    int r;
    if (g->pgid == pid || pgrp_exists_in_session(pid, 0)) r = -EPERM;
    else {
        g->sid = g->pgid = pid;
        g->tty = NULL;
        r = pid;
    }
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

int64_t sys_getsid(int pid)
{
    if (pid == 0) return current->group->sid;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct task *t = task_by_tid(pid);
    int r = t && t->group ? t->group->sid : -ESRCH;
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

/* ---- signals ---- */

static void user_siginfo(struct ksiginfo *info, int sig, int code)
{
    memset(info, 0, sizeof *info);
    info->si_signo = sig;
    info->si_code = code;
    info->kill.pid = current->tgid;
    info->kill.uid = current->group->cred.uid;
}

struct kill_all { int sig, sent, self; const struct ksiginfo *info; };

static void kill_one(struct task *t, void *arg)
{
    struct kill_all *k = arg;
    if (!t->group || !task_is_leader(t) || t->tgid == 1 || t->tgid == k->self) return;
    if (t->state == TASK_ZOMBIE || t->state == TASK_DEAD) return;
    if (!may_signal(t, k->sig)) return;
    if (k->sig == 0 || send_signal_group(t, k->sig, k->info) == 0) k->sent++;
}

int64_t sys_kill(int pid, int sig)
{
    if (sig < 0 || sig > NSIG) return -EINVAL;
    struct ksiginfo info;
    user_siginfo(&info, sig, SI_USER);
    if (pid > 0) {
        uint64_t f = spin_lock_irqsave(&tasklist_lock);
        struct task *t = task_by_tid(pid);
        int r;
        if (!t || !t->group || t->state == TASK_DEAD) r = -ESRCH;
        else if (!may_signal(t, sig)) r = -EPERM;
        else if (sig == 0) r = 0;
        else r = send_signal_group(t, sig, &info);
        spin_unlock_irqrestore(&tasklist_lock, f);
        return r;
    }
    if (pid == -1) {
        struct kill_all k = { sig, 0, current->tgid, &info };
        for_each_task(kill_one, &k);
        return k.sent ? 0 : -ESRCH;
    }
    int pgid = pid == 0 ? current->group->pgid : -pid;
    if (sig == 0) return pgrp_exists_in_session(pgid, 0) ? 0 : -ESRCH;
    return kill_pgrp(pgid, sig, &info);
}

/* sigqueue(3): a signal with a value.  As on Linux, a process may only
 * forge negative si_code values (other than SI_TKILL) for others. */
static int queueinfo_from_user(int target, int sig, const struct ksiginfo *uinfo, struct ksiginfo *info)
{
    if (sig < 0 || sig > NSIG) return -EINVAL;
    if (copy_from_user(info, uinfo, sizeof *info)) return -EFAULT;
    if ((info->si_code >= 0 || info->si_code == SI_TKILL) && target != current->tgid) return -EPERM;
    info->si_signo = sig;
    return 0;
}

int64_t sys_rt_sigqueueinfo(int tgid, int sig, const struct ksiginfo *uinfo)
{
    struct ksiginfo info;
    int r = queueinfo_from_user(tgid, sig, uinfo, &info);
    if (r) return r;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct task *t = task_by_tid(tgid);
    if (!t || !t->group || t->state == TASK_DEAD) r = -ESRCH;
    else if (!may_signal(t, sig)) r = -EPERM;
    else r = sig ? send_signal_group(t, sig, &info) : 0;
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

int64_t sys_rt_tgsigqueueinfo(int tgid, int tid, int sig, const struct ksiginfo *uinfo)
{
    if (tgid <= 0 || tid <= 0) return -EINVAL;
    struct ksiginfo info;
    int r = queueinfo_from_user(tgid, sig, uinfo, &info);
    if (r) return r;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct task *t = task_by_tid(tid);
    if (!t || !t->group || t->state == TASK_DEAD || t->tgid != tgid) r = -ESRCH;
    else if (!may_signal(t, sig)) r = -EPERM;
    else r = sig ? send_signal_task(t, sig, &info) : 0;
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

/* ---- capabilities ----
 * Ditto has users but no fine-grained privileges: root holds every
 * capability and other users none, which is what programs that ask
 * (ping, systemd tools, scripting languages' os modules) expect to see. */

#define CAP_V1 0x19980330
#define CAP_V2 0x20071026
#define CAP_V3 0x20080522
struct cap_header { uint32_t version; int32_t pid; };
struct cap_data { uint32_t effective, permitted, inheritable; };

int64_t sys_capget(struct cap_header *uhdr, struct cap_data *udata)
{
    struct cap_header h;
    if (copy_from_user(&h, uhdr, sizeof h)) return -EFAULT;
    int words = h.version == CAP_V1 ? 1 : h.version == CAP_V2 || h.version == CAP_V3 ? 2 : 0;
    if (!words) {
        h.version = CAP_V3;
        return copy_to_user(uhdr, &h, sizeof h) ? -EFAULT : -EINVAL;
    }
    if (h.pid < 0) return -EINVAL;
    uint32_t uid = current->group->cred.euid;
    if (h.pid && h.pid != current->tgid) {
        uint64_t f = spin_lock_irqsave(&tasklist_lock);
        struct task *t = task_by_tid(h.pid);
        bool found = t && t->group && t->state != TASK_DEAD;
        if (found) uid = t->group->cred.euid;
        spin_unlock_irqrestore(&tasklist_lock, f);
        if (!found) return -ESRCH;
    }
    if (!udata) return 0;
    struct cap_data d[2];
    memset(d, 0, sizeof d);
    if (uid == 0) {
        d[0].effective = d[0].permitted = 0xffffffff;
        d[1].effective = d[1].permitted = 0x1ff;      /* capabilities 32..40 */
    }
    return copy_to_user(udata, d, (size_t)words * sizeof d[0]) ? -EFAULT : 0;
}

int64_t sys_capset(struct cap_header *uhdr, const struct cap_data *udata)
{
    struct cap_header h;
    if (copy_from_user(&h, uhdr, sizeof h)) return -EFAULT;
    if (h.version != CAP_V1 && h.version != CAP_V2 && h.version != CAP_V3) {
        h.version = CAP_V3;
        return copy_to_user(uhdr, &h, sizeof h) ? -EFAULT : -EINVAL;
    }
    if (h.pid && h.pid != current->tgid) return -EPERM;
    struct cap_data d[2];
    if (copy_from_user(d, udata, (h.version == CAP_V1 ? 1 : 2) * sizeof d[0])) return -EFAULT;
    /* Dropping capabilities is allowed (and changes nothing here);
     * gaining them needs root. */
    if (current->group->cred.euid != 0 && (d[0].effective | d[0].permitted)) return -EPERM;
    return 0;
}

/* membarrier: not offered.  QUERY reports no commands, so callers (liburcu,
 * JITs) take their portable path instead of trusting a barrier that would
 * not reach the other CPUs. */
int64_t sys_membarrier(int cmd, uint32_t flags, int cpu)
{
    (void)cpu;
    if (flags & ~1u) return -EINVAL;
    return cmd == 0 ? 0 : -EINVAL;
}

int64_t sys_tgkill(int tgid, int tid, int sig)
{
    if (tid <= 0 || sig < 0 || sig > NSIG) return -EINVAL;
    struct ksiginfo info;
    user_siginfo(&info, sig, SI_TKILL);
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct task *t = task_by_tid(tid);
    int r;
    if (!t || !t->group || t->state == TASK_DEAD || (tgid > 0 && t->tgid != tgid)) r = -ESRCH;
    else if (!may_signal(t, sig)) r = -EPERM;
    else r = sig ? send_signal_task(t, sig, &info) : 0;
    spin_unlock_irqrestore(&tasklist_lock, f);
    return r;
}

int64_t sys_tkill(int tid, int sig) { return sys_tgkill(-1, tid, sig); }

int64_t sys_rt_sigaction(int sig, const struct k_sigaction *uact, struct k_sigaction *uold,
                         uint64_t setsize)
{
    if (setsize != sizeof(sigset_t)) return -EINVAL;
    struct k_sigaction act, old;
    if (uact && copy_from_user(&act, uact, sizeof act)) return -EFAULT;
    int r = signal_set_action(sig, uact ? &act : NULL, &old);
    if (r) return r;
    if (uold && copy_to_user(uold, &old, sizeof old)) return -EFAULT;
    return 0;
}

int64_t sys_rt_sigprocmask(int how, const sigset_t *uset, sigset_t *uold, uint64_t setsize)
{
    if (setsize != sizeof(sigset_t)) return -EINVAL;
    sigset_t old = current->blocked, set;
    if (uset) {
        if (copy_from_user(&set, uset, sizeof set)) return -EFAULT;
        switch (how) {
        case SIG_BLOCK: set_blocked(old | set); break;
        case SIG_UNBLOCK: set_blocked(old & ~set); break;
        case SIG_SETMASK: set_blocked(set); break;
        default: return -EINVAL;
        }
    }
    if (uold && copy_to_user(uold, &old, sizeof old)) return -EFAULT;
    return 0;
}

int64_t sys_rt_sigpending(sigset_t *uset, uint64_t setsize)
{
    if (setsize != sizeof(sigset_t)) return -EINVAL;
    sigset_t s = signal_pending_set();
    return copy_to_user(uset, &s, sizeof s) ? -EFAULT : 0;
}

/* Sleep until a signal is delivered. */
static void sleep_until_signal(void)
{
    struct task *t = current;
    for (;;) {
        cli();
        t->state = TASK_SLEEPING;
        if (signal_pending(t)) { t->state = TASK_RUNNING; sti(); return; }
        schedule();
        sti();
    }
}

int64_t sys_pause(void)
{
    sleep_until_signal();
    return -ERESTARTNOHAND;
}

int64_t sys_rt_sigsuspend(const sigset_t *umask, uint64_t setsize)
{
    if (setsize != sizeof(sigset_t)) return -EINVAL;
    sigset_t mask;
    if (copy_from_user(&mask, umask, sizeof mask)) return -EFAULT;
    struct task *t = current;
    t->saved_mask = t->blocked;
    t->restore_mask = true;             /* the old mask comes back after the handler */
    set_blocked(mask);
    sleep_until_signal();
    return -ERESTARTNOHAND;
}

int64_t sys_rt_sigtimedwait(const sigset_t *uset, struct ksiginfo *uinfo,
                            const struct timespec_k *uts, uint64_t setsize)
{
    if (setsize != sizeof(sigset_t)) return -EINVAL;
    sigset_t set;
    if (copy_from_user(&set, uset, sizeof set)) return -EFAULT;
    set &= ~SIG_UNBLOCKABLE;
    uint64_t timeout_ns = UINT64_MAX;
    if (uts) {
        struct timespec_k ts;
        if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) return -EINVAL;
        timeout_ns = (uint64_t)ts.sec * NSEC_PER_SEC + (uint64_t)ts.nsec;
    }
    struct task *t = current;
    /* Wait with the set unblocked so the signals wake us, but take them
     * here instead of running handlers. */
    sigset_t old = t->blocked;
    uint64_t deadline = timeout_ns == UINT64_MAX ? UINT64_MAX : clock_monotonic_ns() + timeout_ns;
    struct ksiginfo info;
    int sig;
    t->sigwait_set = set;               /* a signal waited for here does not kill the process */
    for (;;) {
        sig = signal_dequeue(set, &info);
        if (sig) break;
        uint64_t now = clock_monotonic_ns();
        if (now >= deadline) { t->sigwait_set = 0; set_blocked(old); return -EAGAIN; }
        set_blocked(old & ~set);
        cli();
        t->state = TASK_SLEEPING;
        if (signal_pending(t)) {
            t->state = TASK_RUNNING;
            sti();
            set_blocked(old);
            /* Pending but outside the set: a handler must run first. */
            if (!(signal_pending_set() & set) && !((t->pending.set | t->group->shared_pending.set) & set)) {
                t->sigwait_set = 0;
                return -EINTR;
            }
            continue;
        }
        if (deadline == UINT64_MAX) schedule();
        else schedule_until_ns(deadline);
        sti();
        set_blocked(old);
    }
    set_blocked(old);
    t->sigwait_set = 0;
    if (uinfo && copy_to_user(uinfo, &info, sizeof info)) return -EFAULT;
    return sig;
}

struct stack_k { uint64_t sp; int32_t flags; int32_t pad; uint64_t size; };

int64_t sys_sigaltstack(const struct stack_k *uss, struct stack_k *uoss)
{
    struct task *t = current;
    struct trap_frame *f = sys_frame();
    bool on = t->altstack_size && f->rsp - t->altstack_sp <= t->altstack_size;
    if (uoss) {
        struct stack_k o = { t->altstack_sp, t->altstack_size ? (on ? SS_ONSTACK : 0) : SS_DISABLE,
                             0, t->altstack_size };
        if (copy_to_user(uoss, &o, sizeof o)) return -EFAULT;
    }
    if (uss) {
        struct stack_k s;
        if (copy_from_user(&s, uss, sizeof s)) return -EFAULT;
        if (on) return -EPERM;
        if (s.flags & ~(SS_DISABLE | (int32_t)0x80000000 /* SS_AUTODISARM */)) return -EINVAL;
        if (s.flags & SS_DISABLE) {
            t->altstack_sp = t->altstack_size = 0;
            t->altstack_flags = SS_DISABLE;
        } else {
            if (s.size < MINSIGSTKSZ) return -ENOMEM;
            t->altstack_sp = s.sp;
            t->altstack_size = s.size;
            t->altstack_flags = (uint32_t)s.flags;
        }
    }
    return 0;
}

/* ---- limits and usage ---- */

int64_t sys_prlimit64(int pid, int res, const struct rlimit64 *unew, struct rlimit64 *uold)
{
    if (res < 0 || res >= RLIM_NLIMITS) return -EINVAL;
    if (pid != 0 && pid != current->tgid) return -EPERM;     /* only our own, for now */
    struct tgroup *g = current->group;
    struct rlimit64 nw;
    if (unew) {
        if (copy_from_user(&nw, unew, sizeof nw)) return -EFAULT;
        if (nw.cur > nw.max) return -EINVAL;
        if (nw.max > g->rlim[res].max && g->cred.euid != 0) return -EPERM;
        if (res == RLIMIT_NOFILE && nw.max > FD_MAX) return -EPERM;
    }
    struct rlimit64 old = g->rlim[res];
    if (unew) g->rlim[res] = nw;
    if (uold && copy_to_user(uold, &old, sizeof old)) return -EFAULT;
    return 0;
}

int64_t sys_getrlimit(int res, struct rlimit64 *old) { return sys_prlimit64(0, res, NULL, old); }
int64_t sys_setrlimit(int res, const struct rlimit64 *nw) { return sys_prlimit64(0, res, nw, NULL); }

struct timeval_k { int64_t sec, usec; };
struct rusage_k2 { struct timeval_k utime, stime; int64_t rest[14]; };

static struct timeval_k ticks_tv(uint64_t ticks)
{
    return (struct timeval_k){ (int64_t)(ticks / HZ), (int64_t)((ticks % HZ) * (1000000 / HZ)) };
}

static void group_times(struct tgroup *g, uint64_t *u, uint64_t *s)
{
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    *u = g->dead_utime;
    *s = g->dead_stime;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &g->threads) {
        struct task *t = deck_entry(pos, struct task, thread_node);
        *u += t->utime_ticks;
        *s += t->stime_ticks;
    }
    spin_unlock_irqrestore(&tasklist_lock, f);
}

int64_t sys_getrusage(int who, struct rusage_k2 *uru)
{
    struct rusage_k2 ru;
    memset(&ru, 0, sizeof ru);
    uint64_t u, s;
    struct tgroup *g = current->group;
    switch (who) {
    case 0: group_times(g, &u, &s); break;                           /* RUSAGE_SELF */
    case -1: u = g->child_utime; s = g->child_stime; break;          /* RUSAGE_CHILDREN */
    case 1: u = current->utime_ticks; s = current->stime_ticks; break; /* RUSAGE_THREAD */
    default: return -EINVAL;
    }
    ru.utime = ticks_tv(u);
    ru.stime = ticks_tv(s);
    return copy_to_user(uru, &ru, sizeof ru) ? -EFAULT : 0;
}

struct tms_k { int64_t utime, stime, cutime, cstime; };
#define USER_HZ 100

int64_t sys_times(struct tms_k *ubuf)
{
    if (ubuf) {
        struct tms_k t;
        uint64_t u, s;
        struct tgroup *g = current->group;
        group_times(g, &u, &s);
        t.utime = (int64_t)(u * USER_HZ / HZ);
        t.stime = (int64_t)(s * USER_HZ / HZ);
        t.cutime = (int64_t)(g->child_utime * USER_HZ / HZ);
        t.cstime = (int64_t)(g->child_stime * USER_HZ / HZ);
        if (copy_to_user(ubuf, &t, sizeof t)) return -EFAULT;
    }
    return (int64_t)(clock_monotonic_ns() / (NSEC_PER_SEC / USER_HZ));
}

/* ---- thread state ---- */

#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004

int64_t sys_arch_prctl(int code, uint64_t addr)
{
    struct task *t = current;
    switch (code) {
    case ARCH_SET_FS:
        if (addr >= USER_TOP) return -EPERM;
        t->fs_base = addr;
        wrmsr(MSR_FS_BASE, addr);
        return 0;
    case ARCH_SET_GS:
        if (addr >= USER_TOP) return -EPERM;
        t->user_gs_base = addr;
        wrmsr(MSR_KERNEL_GS_BASE, addr);    /* swapgs makes it the user's GS */
        return 0;
    case ARCH_GET_FS:
        task_sync_user_state(t);
        return put_user(t->fs_base, (uint64_t *)addr) ? -EFAULT : 0;
    case ARCH_GET_GS:
        task_sync_user_state(t);
        return put_user(t->user_gs_base, (uint64_t *)addr) ? -EFAULT : 0;
    default: return -EINVAL;
    }
}

int64_t sys_set_tid_address(uint64_t tidptr)
{
    current->clear_child_tid = tidptr;
    return current->tid;
}

int64_t sys_set_robust_list(uint64_t head, uint64_t len)
{
    if (len != 24) return -EINVAL;
    current->robust_list = head;
    return 0;
}

/*
 * get_robust_list(tid, &head, &len).  musl calls it with tid 0 once, to
 * find out whether the kernel handles robust mutexes at all.  Another
 * thread's list is visible only inside the same thread group or to root.
 */
int64_t sys_get_robust_list(int tid, uint64_t *head_out, uint64_t *len_out)
{
    uint64_t head;
    if (tid < 0) return -EINVAL;
    if (tid == 0) {
        head = current->robust_list;
    } else {
        uint64_t f = spin_lock_irqsave(&tasklist_lock);
        struct task *t = task_by_tid(tid);
        if (!t) { spin_unlock_irqrestore(&tasklist_lock, f); return -ESRCH; }
        bool same_group = t->group && t->group == current->group;
        if (!same_group && current->group->cred.euid != 0) {
            spin_unlock_irqrestore(&tasklist_lock, f);
            return -EPERM;
        }
        head = t->robust_list;
        spin_unlock_irqrestore(&tasklist_lock, f);
    }
    uint64_t len = 24;
    if (copy_to_user(head_out, &head, sizeof head)) return -EFAULT;
    if (copy_to_user(len_out, &len, sizeof len)) return -EFAULT;
    return 0;
}

#define PR_SET_PDEATHSIG 1
#define PR_GET_PDEATHSIG 2
#define PR_GET_DUMPABLE 3
#define PR_SET_DUMPABLE 4
#define PR_SET_NAME 15
#define PR_GET_NAME 16
#define PR_SET_NO_NEW_PRIVS 38
#define PR_GET_NO_NEW_PRIVS 39

int64_t sys_prctl(int op, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    struct task *t = current;
    switch (op) {
    case PR_SET_NAME: {
        char name[16];
        long n = strncpy_from_user(name, (const char *)a2, sizeof name);
        if (n < 0) return n;
        name[15] = 0;
        task_lock(t);
        strlcpy(t->name, name, sizeof t->name < 16 ? sizeof t->name : 16);
        task_unlock(t);
        return 0;
    }
    case PR_GET_NAME: {
        char name[16];
        memset(name, 0, sizeof name);
        strlcpy(name, t->name, sizeof name);
        return copy_to_user((void *)a2, name, sizeof name) ? -EFAULT : 0;
    }
    case PR_SET_PDEATHSIG:
        if (a2 > NSIG) return -EINVAL;
        t->pdeath_signal = (int)a2;
        return 0;
    case PR_GET_PDEATHSIG: return put_user(t->pdeath_signal, (int *)a2) ? -EFAULT : 0;
    case PR_GET_DUMPABLE: return 1;
    case PR_SET_DUMPABLE: return a2 <= 1 ? 0 : -EINVAL;
    case PR_SET_NO_NEW_PRIVS: return a2 == 1 ? 0 : -EINVAL;
    case PR_GET_NO_NEW_PRIVS: return 1;
    default: return -EINVAL;
    }
}

/* ---- scheduling ---- */

int64_t sys_sched_yield(void)
{
    yield();
    return 0;
}

int64_t sys_sched_getaffinity(int pid, uint64_t len, uint64_t *umask)
{
    if (len < 8 || (len & 7)) return -EINVAL;
    struct task *t = pid ? get_task_by_tid(pid) : get_task(current);
    if (!t) return -ESRCH;
    uint64_t mask = sched_get_affinity(t);
    put_task(t);
    if (put_user(mask, umask)) return -EFAULT;
    return 8;
}

/* A recorded program keeps its mask but stays on CPU 0 (sched.c). */
int64_t sys_sched_setaffinity(int pid, uint64_t len, const uint64_t *umask)
{
    if (!len) return -EINVAL;
    uint64_t mask = 0;
    if (copy_from_user(&mask, umask, len < 8 ? len : 8)) return -EFAULT;
    uint64_t all = cpu_count >= 64 ? ~0ULL : (1ULL << cpu_count) - 1;
    if (!(mask & all)) return -EINVAL;
    struct task *t = pid ? get_task_by_tid(pid) : get_task(current);
    if (!t) return -ESRCH;
    sched_set_affinity(t, mask);
    put_task(t);
    return 0;
}
int64_t sys_sched_getscheduler(int pid) { return 0; }                /* SCHED_OTHER */
int64_t sys_sched_getparam(int pid, int *p) { return put_user(0, p) ? -EFAULT : 0; }
int64_t sys_sched_setscheduler(int pid, int pol, const int *p) { return pol == 0 ? 0 : -EPERM; }
int64_t sys_sched_get_priority_max(int pol) { return pol == 1 || pol == 2 ? 99 : 0; }
int64_t sys_sched_get_priority_min(int pol) { return pol == 1 || pol == 2 ? 1 : 0; }
int64_t sys_getpriority(int which, int who) { return 20; }   /* nice 0, as Linux encodes it */
int64_t sys_setpriority(int which, int who, int prio) { return 0; }

int64_t sys_sched_setparam(int pid, const int *p)
{
    int prio;
    if (!p || pid < 0) return -EINVAL;
    if (get_user(prio, p)) return -EFAULT;
    return prio == 0 ? 0 : -EINVAL;     /* SCHED_OTHER takes priority 0 only */
}

int64_t sys_sched_rr_get_interval(int pid, struct timespec_k *uts)
{
    if (pid < 0) return -EINVAL;
    struct timespec_k ts = { 0, 10000000 };    /* one 10 ms time slice */
    return copy_to_user(uts, &ts, sizeof ts) ? -EFAULT : 0;
}

int64_t sys_getcpu(uint32_t *cpu, uint32_t *node, void *unused)
{
    uint32_t c = this_cpu()->id, n = 0;
    if (cpu && put_user(c, cpu)) return -EFAULT;
    if (node && put_user(n, node)) return -EFAULT;
    return 0;
}

/* ---- the system ---- */

static char hostname[UTS_LEN + 1] = "ditto";
static char domainname[UTS_LEN + 1] = "(none)";
static spinlock_t uts_lock = SPINLOCK_INIT("uts");

static void uts_copy(char *out, const char *src)
{
    uint64_t f = spin_lock_irqsave(&uts_lock);
    strlcpy(out, src, UTS_LEN + 1);
    spin_unlock_irqrestore(&uts_lock, f);
}

static void uts_store(char *dst, const char *k)
{
    uint64_t f = spin_lock_irqsave(&uts_lock);
    strlcpy(dst, k, UTS_LEN + 1);
    spin_unlock_irqrestore(&uts_lock, f);
}

void uts_get_hostname(char out[UTS_LEN + 1]) { uts_copy(out, hostname); }
void uts_get_domainname(char out[UTS_LEN + 1]) { uts_copy(out, domainname); }

int uts_set_name(bool domain, const char *k, size_t len)
{
    if (cred()->euid != 0) return -EPERM;
    if (len > UTS_LEN) return -EINVAL;
    char tmp[UTS_LEN + 1];
    memcpy(tmp, k, len);
    tmp[len] = 0;
    uts_store(domain ? domainname : hostname, tmp);
    return 0;
}

struct utsname_k { char sysname[65], nodename[65], release[65], version[65], machine[65], domain[65]; };

int64_t sys_uname(struct utsname_k *ubuf)
{
    struct utsname_k u;
    memset(&u, 0, sizeof u);
    strlcpy(u.sysname, UTS_SYSNAME, 65);
    uts_get_hostname(u.nodename);
    /* Programs compare this with Linux versions to pick features; we
     * report the Linux ABI level the system calls follow. */
    strlcpy(u.release, UTS_RELEASE, 65);
    strlcpy(u.version, UTS_VERSION, 65);
    strlcpy(u.machine, UTS_MACHINE, 65);
    uts_get_domainname(u.domain);
    return copy_to_user(ubuf, &u, sizeof u) ? -EFAULT : 0;
}

static int64_t set_name(bool domain, const char *usrc, int len)
{
    if (current->group->cred.euid != 0) return -EPERM;
    if (len < 0 || len > UTS_LEN) return -EINVAL;
    char k[UTS_LEN + 1];
    if (copy_from_user(k, usrc, (size_t)len)) return -EFAULT;
    return uts_set_name(domain, k, (size_t)len);
}

int64_t sys_sethostname(const char *name, int len) { return set_name(false, name, len); }
int64_t sys_setdomainname(const char *name, int len) { return set_name(true, name, len); }

struct sysinfo_k {
    int64_t uptime;
    uint64_t loads[3];
    uint64_t totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    uint16_t procs, pad;
    uint32_t pad2;
    uint64_t totalhigh, freehigh;
    uint32_t mem_unit;
    char reserved[4];
};

int64_t sys_sysinfo(struct sysinfo_k *ubuf)
{
    struct sysinfo_k s;
    memset(&s, 0, sizeof s);
    struct pmm_stats ps;
    pmm_get_stats(&ps);
    s.uptime = (int64_t)(clock_monotonic_ns() / NSEC_PER_SEC);
    s.totalram = ps.total_pages;
    s.freeram = ps.free_pages;
    s.procs = (uint16_t)task_count();
    uint64_t avg[3];
    get_loadavg(avg);
    for (int i = 0; i < 3; i++) s.loads[i] = avg[i] << (16 - FSHIFT);   /* SI_LOAD_SHIFT */
    s.mem_unit = 4096;
    return copy_to_user(ubuf, &s, sizeof s) ? -EFAULT : 0;
}

#define GRND_NONBLOCK 1
#define GRND_RANDOM 2
#define GRND_INSECURE 4

int64_t sys_getrandom(void *ubuf, uint64_t len, uint32_t flags)
{
    if (flags & ~(GRND_NONBLOCK | GRND_RANDOM | GRND_INSECURE)) return -EINVAL;
    if ((flags & GRND_INSECURE) && (flags & GRND_RANDOM)) return -EINVAL;
    if (len > (32u << 20)) len = 32u << 20;
    uint8_t chunk[256];
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = len - done < sizeof chunk ? len - done : sizeof chunk;
        get_random_bytes(chunk, n);
        if (copy_to_user((uint8_t *)ubuf + done, chunk, n)) {
            memset(chunk, 0, sizeof chunk);
            return done ? (int64_t)done : -EFAULT;
        }
        done += n;
        if (done < len && signal_pending(current)) break;
    }
    memset(chunk, 0, sizeof chunk);
    return (int64_t)done;
}

int64_t sys_personality(uint32_t p) { return 0; }   /* PER_LINUX, the only one */

int64_t sys_reboot(int magic1, int magic2, uint32_t cmd, void *arg)
{
    if (cred()->euid != 0) return -EPERM;
    if (magic1 != (int)0xfee1dead) return -EINVAL;
    /* Ditto writes the disks out before the power goes, whoever forgot to. */
    if (cmd == 0x01234567 || cmd == 0x4321FEDC || cmd == 0xCDEF0123) {
        vfs_sync_all();
        power_shutdown_devices();
    }
    switch (cmd) {
    case 0x01234567:                    /* RESTART */
        printk("reboot: restarting\n");
        machine_reboot();
    case 0x4321FEDC:                    /* POWER_OFF */
    case 0xCDEF0123:                    /* HALT */
        printk("reboot: power off\n");
        machine_poweroff();
    case 0x89ABCDEF: case 0: return 0;  /* CAD on/off */
    default: return -EINVAL;
    }
}

/* syslog(2), the part dmesg needs: read the kernel log ring.  Reading
 * never consumes it here, so READ (2) behaves like READ_ALL (3). */
int64_t sys_syslog(int type, char *ubuf, int len)
{
    switch (type) {
    case 0: case 1: case 6: case 7: case 8: return 0;   /* open, close, console level */
    case 9: return 0;                                   /* SIZE_UNREAD */
    case 10: return LOG_BUF_SIZE;                       /* SIZE_BUFFER */
    case 5: return cred()->euid == 0 ? 0 : -EPERM;      /* CLEAR: kept, as on a read-only ring */
    case 2: case 3: case 4: {
        if (len < 0) return -EINVAL;
        if (len == 0) return 0;
        size_t n = (size_t)len < LOG_BUF_SIZE ? (size_t)len : LOG_BUF_SIZE;
        char *k = kmalloc(n);
        if (!k) return -ENOMEM;
        n = log_read(k, n);
        int r = copy_to_user(ubuf, k, n);
        kfree(k);
        return r ? -EFAULT : (int64_t)n;
    }
    default: return -EINVAL;
    }
}

int64_t sys_waitid(int idtype, int id, struct ksiginfo *uinfo, int options, void *urusage)
{
    return do_waitid(idtype, id, uinfo, options, urusage);
}

/* Restartable sequences: not provided.  C libraries check for ENOSYS and
 * carry on without them, so this answers quietly instead of logging. */
int64_t sys_rseq(void *rseq, uint32_t len, int flags, uint32_t sig)
{
    (void)rseq; (void)len; (void)flags; (void)sig;
    return -ENOSYS;
}
