/*
 * signal.c: sending, queueing and delivering signals.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/rr.h>
#include <kernel/ptrace.h>
#include <kernel/signal.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/userns.h>
#include <kernel/pidns.h>

#include <kernel/syscall.h>
#include <kernel/uaccess.h>
#include <kernel/vm.h>
#include <kernel/wait.h>
#include <arch/cpu.h>
#include <arch/fpu.h>
#include <arch/layout.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <lib/string.h>

/* ---- default actions ---- */

enum { ACT_TERM, ACT_CORE, ACT_IGN, ACT_STOP, ACT_CONT };

/* signalfd readers and pollers: woken whenever any signal is queued. */
struct wait_queue signalfd_wait = WAIT_QUEUE_INIT(signalfd_wait);

static int default_action(int sig)
{
    switch (sig) {
    case SIGCHLD: case SIGURG: case SIGWINCH: return ACT_IGN;
    case SIGCONT: return ACT_CONT;
    case SIGSTOP: case SIGTSTP: case SIGTTIN: case SIGTTOU: return ACT_STOP;
    case SIGQUIT: case SIGILL: case SIGTRAP: case SIGABRT: case SIGBUS: case SIGFPE:
    case SIGSEGV: case SIGXCPU: case SIGXFSZ: case SIGSYS: return ACT_CORE;
    default: return ACT_TERM;
    }
}

#define STOP_SIGNALS (SIGBIT(SIGSTOP) | SIGBIT(SIGTSTP) | SIGBIT(SIGTTIN) | SIGBIT(SIGTTOU))
/* Faults first: they describe the instruction that just ran. */
#define SYNC_SIGNALS (SIGBIT(SIGSEGV) | SIGBIT(SIGBUS) | SIGBIT(SIGILL) | SIGBIT(SIGTRAP) | \
                      SIGBIT(SIGFPE) | SIGBIT(SIGSYS))

/* ---- pending sets ---- */

void sigpending_init(struct sigpending *p)
{
    p->set = 0;
    deck_init(&p->queue);
}

void sigpending_flush(struct sigpending *p)
{
    while (!deck_empty(&p->queue)) {
        struct sigqueue *q = deck_entry(deck_pop_front(&p->queue), struct sigqueue, node);
        kfree(q);
    }
    p->set = 0;
}

static void flush_signal(struct sigpending *p, int sig)
{
    if (!(p->set & SIGBIT(sig))) return;
    p->set &= ~SIGBIT(sig);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &p->queue) {
        struct sigqueue *q = deck_entry(pos, struct sigqueue, node);
        if (q->info.si_signo == sig) {
            deck_remove(&p->queue, &q->node);
            kfree(q);
        }
    }
}

/* Take one instance of sig out of p; fill info. */
static void take_signal(struct sigpending *p, int sig, struct ksiginfo *info)
{
    bool found = false, more = false;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &p->queue) {
        struct sigqueue *q = deck_entry(pos, struct sigqueue, node);
        if (q->info.si_signo != sig) continue;
        if (!found) {
            *info = q->info;
            deck_remove(&p->queue, &q->node);
            kfree(q);
            found = true;
        } else {
            more = true;
            break;
        }
    }
    if (!found) {
        memset(info, 0, sizeof *info);
        info->si_signo = sig;
        info->si_code = SI_KERNEL;
    }
    if (!more) p->set &= ~SIGBIT(sig);
}

static int pick_signal(sigset_t s)
{
    if (!s) return 0;
    sigset_t sync = s & SYNC_SIGNALS;
    return __builtin_ctzll(sync ? sync : s) + 1;
}

/* ---- handler tables ---- */

struct sighand *sighand_new(void)
{
    struct sighand *h = kzalloc(sizeof *h);
    if (!h) return NULL;
    h->refs = 1;
    h->lock = (spinlock_t)SPINLOCK_INIT("sighand");
    return h;
}

struct sighand *sighand_dup(struct sighand *h)
{
    struct sighand *n = sighand_new();
    if (!n) return NULL;
    uint64_t f = spin_lock_irqsave(&h->lock);
    memcpy(n->action, h->action, sizeof n->action);
    spin_unlock_irqrestore(&h->lock, f);
    return n;
}

void sighand_put(struct sighand *h)
{
    if (h && __atomic_sub_fetch(&h->refs, 1, __ATOMIC_ACQ_REL) == 0) kfree(h);
}

void sighand_reset_for_exec(struct sighand *h)
{
    uint64_t f = spin_lock_irqsave(&h->lock);
    for (int i = 0; i < NSIG; i++) {
        struct k_sigaction *a = &h->action[i];
        if (a->handler != SIG_IGN) a->handler = SIG_DFL;
        a->flags = 0;
        a->restorer = 0;
        a->mask = 0;
    }
    spin_unlock_irqrestore(&h->lock, f);
}

/* ---- sending ---- */

static bool sig_ignored(struct task *t, int sig)
{
    if (t->blocked & SIGBIT(sig)) return false;     /* may be unblocked later */
    uint64_t h = t->sighand->action[sig - 1].handler;
    if (h == SIG_IGN) return true;
    if (h == SIG_DFL) {
        if (default_action(sig) == ACT_IGN) return true;
        /* PID 1 only gets the signals it has handlers for; it cannot be
         * killed or stopped by accident. */
        if (init_task && t->group == init_task->group) return true;
        /* The init of a pid namespace likewise, except for SIGKILL and
         * SIGSTOP from outside its namespace (Linux's SIGNAL_UNKILLABLE). */
        if (pidns_is_child_init(t)) {
            bool outside = current && current->group && !task_pid_nr_ns(current, task_pidns(t));
            if (!(outside && (sig == SIGKILL || sig == SIGSTOP))) return true;
        }
    }
    return false;
}

static void signal_wake(struct task *t, bool fatal)
{
    unsigned states = WAKE_SLEEPING | (fatal ? WAKE_STOPPED : 0);
    wake_up_state(t, states);
}

static bool wants(struct task *t, int sig)
{
    return !(t->blocked & SIGBIT(sig)) && t->state != TASK_DEAD && t->state != TASK_ZOMBIE;
}

/* A signal sent to the whole process is taken by the thread that
 * complete_signal woke for it, as on Linux, where only that thread is
 * told: the others carry on (a thread that sends its own process
 * SIGTERM, as a FUSE daemon's keep-alive thread does, must not take it
 * from the main thread blocked in read()).  Called with the sighand lock
 * held, or racily from signal_pending. */
static void own_shared(struct tgroup *g, int sig, const struct task *owner)
{
    g->shared_owner[sig - 1] = owner ? owner->tid : 0;
    if (owner) g->shared_owned |= SIGBIT(sig);
    else g->shared_owned &= ~SIGBIT(sig);
}

/* The shared signals t may take: those with no owner, and its own. */
static sigset_t shared_for(const struct task *t)
{
    const struct tgroup *g = t->group;
    sigset_t s = g->shared_pending.set, owned = s & g->shared_owned;
    while (owned) {
        int b = __builtin_ctzll(owned);
        owned &= owned - 1;
        if (g->shared_owner[b] != t->tid) s &= ~(1ULL << b);
    }
    return s;
}

/* The owner can no longer take sig (it blocked it, or it is leaving):
 * another thread that can is woken for it, or anyone may take it. */
static void retarget_shared(struct task *from, int sig)
{
    struct tgroup *g = from->group;
    own_shared(g, sig, NULL);
    if (!(g->shared_pending.set & SIGBIT(sig))) return;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &g->threads) {
        struct task *th = deck_entry(pos, struct task, thread_node);
        if (th != from && wants(th, sig)) {
            own_shared(g, sig, th);
            signal_wake(th, false);
            return;
        }
    }
}

/* A thread leaves: what it owned goes to another (sighand lock held). */
void signal_thread_exit(struct task *t)
{
    struct tgroup *g = t->group;
    if (!g) return;
    for (int s = 1; s <= NSIG; s++)
        if ((g->shared_owned & SIGBIT(s)) && g->shared_owner[s - 1] == t->tid) retarget_shared(t, s);
}

/* Called with the sighand lock held: start or end a group stop, kill the
 * group for fatal signals, and pick a thread to wake. */
static void complete_signal(struct task *t, int sig, bool group)
{
    struct tgroup *g = t->group;
    struct task *target = t;
    if (group && !wants(t, sig)) {
        target = NULL;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &g->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            if (wants(th, sig)) { target = th; break; }
        }
        if (!target) { own_shared(g, sig, NULL); return; }    /* everyone blocks it: stays pending */
    }
    if (group) own_shared(g, sig, target);

    uint64_t handler = t->sighand->action[sig - 1].handler;
    bool fatal = sig == SIGKILL ||
                 (handler == SIG_DFL && !((target->blocked | target->sigwait_set) & SIGBIT(sig)) &&
                  (default_action(sig) == ACT_TERM || default_action(sig) == ACT_CORE));
    /* A traced process stops for its debugger first, which may swallow the
     * signal; only SIGKILL takes the fast path (Linux does the same). */
    if (g->ptraced && sig != SIGKILL) fatal = false;
    if (fatal && !g->exiting && !(init_task && g == init_task->group)) {
        /* The whole process dies: every thread takes SIGKILL. */
        g->exiting = true;
        g->exit_status = sig | (default_action(sig) == ACT_CORE ? WCOREFLAG : 0);
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &g->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            th->pending.set |= SIGBIT(SIGKILL);
            signal_wake(th, true);
        }
        return;
    }
    signal_wake(target, sig == SIGKILL);
}

static int send_locked(struct task *t, int sig, const struct ksiginfo *info, bool group)
{
    struct tgroup *g = t->group;
    if (!g || !t->sighand) return -ESRCH;           /* kernel thread */
    if (g->exiting && sig != SIGKILL) return 0;
    if (t->rr && !rr_accept_signal(t, sig)) return 0;      /* replay: from the trace only */

    /* Stop and continue cancel each other. */
    if (SIGBIT(sig) & STOP_SIGNALS) {
        flush_signal(&g->shared_pending, SIGCONT);
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &g->threads)
            flush_signal(&deck_entry(pos, struct task, thread_node)->pending, SIGCONT);
    } else if (sig == SIGCONT) {
        sigset_t stops = STOP_SIGNALS;
        for (int s = 1; s <= NSIG; s++) if (stops & SIGBIT(s)) flush_signal(&g->shared_pending, s);
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &g->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            for (int s = 1; s <= NSIG; s++) if (stops & SIGBIT(s)) flush_signal(&th->pending, s);
            th->stop_pending = false;
            wake_up_state(th, WAKE_STOPPED);
        }
        if (g->stop_signal || g->stop_count) {
            g->stop_signal = 0;
            g->stop_count = 0;
            g->stop_unreported = false;
            g->cont_unreported = true;
            /* The parent is told by the continued process itself (in
             * signal_deliver): here we hold its sighand lock and not the
             * tasklist lock that guards the parent pointer. */
            g->cld_continued = true;
        }
    }

    if (sig_ignored(t, sig)) return 0;
    struct sigpending *p = group ? &g->shared_pending : &t->pending;
    if (sig < SIGRTMIN && (p->set & SIGBIT(sig))) return 0;    /* not queued twice */

    struct sigqueue *q = kmalloc(sizeof *q);
    if (q) {
        if (info) q->info = *info;
        else {
            memset(&q->info, 0, sizeof q->info);
            q->info.si_signo = sig;
            q->info.si_code = SI_KERNEL;
        }
        q->info.si_signo = sig;
        deck_node_init(&q->node);
        deck_push_back(&p->queue, &q->node);
    } else if (sig >= SIGRTMIN && info && info->si_code != SI_KERNEL) {
        return -EAGAIN;
    }
    p->set |= SIGBIT(sig);
    complete_signal(t, sig, group);
    wake_up(&signalfd_wait);
    return 0;
}

int send_signal_task(struct task *t, int sig, const struct ksiginfo *info)
{
    if (sig < 1 || sig > NSIG) return -EINVAL;
    if (!t->sighand) return -ESRCH;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    int r = send_locked(t, sig, info, false);
    spin_unlock_irqrestore(&t->sighand->lock, f);
    return r;
}

int send_signal_group(struct task *t, int sig, const struct ksiginfo *info)
{
    if (sig < 1 || sig > NSIG) return -EINVAL;
    if (!t->sighand) return -ESRCH;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    int r = send_locked(t, sig, info, true);
    spin_unlock_irqrestore(&t->sighand->lock, f);
    return r;
}

/* Linux's rule for who may signal whom: a process whose real or saved
 * user id is the sender's real or effective one, anyone with CAP_KILL
 * over the target's user namespace, and for SIGCONT anyone in the same
 * session. */
bool may_signal(struct task *t, int sig)
{
    struct tgroup *me = current ? current->group : NULL;
    if (!me || !t->group || me == t->group) return true;
    const struct cred *a = &me->cred, *b = &t->group->cred;
    if (a->euid == b->uid || a->euid == b->suid || a->uid == b->uid || a->uid == b->suid) return true;
    if (cred_ns_capable(a, b->user_ns ? b->user_ns : &init_user_ns, CAP_KILL)) return true;

    return sig == SIGCONT && t->group->sid == me->sid;
}

struct pgrp_kill { int pgid, sig, sent, err; const struct ksiginfo *info; };

static void kill_one_in_pgrp(struct task *t, void *arg)
{
    struct pgrp_kill *k = arg;
    if (!t->group || !task_is_leader(t) || t->group->pgid != k->pgid) return;
    if (t->state == TASK_ZOMBIE || t->state == TASK_DEAD) return;
    /* the kernel's own signals (the terminal's) come without info */
    if (k->info && !may_signal(t, k->sig)) { k->err = -EPERM; return; }
    int r = send_signal_group(t, k->sig, k->info);
    if (r == 0) k->sent++;
    else k->err = r;
}

int kill_pgrp(int pgid, int sig, const struct ksiginfo *info)
{
    struct pgrp_kill k = { pgid, sig, 0, -ESRCH, info };
    for_each_task(kill_one_in_pgrp, &k);
    return k.sent ? 0 : k.err;
}

void force_sig_fault(int sig, int code, uint64_t addr)
{
    struct ksiginfo info;
    memset(&info, 0, sizeof info);
    info.si_signo = sig;
    info.si_code = code;
    info.fault.addr = addr;
    if (syscall_trace_all) syscall_trace_fault(sig, code, addr);
    force_sig_info(&info);
}

void force_sig_info(const struct ksiginfo *info)
{
    struct task *t = current;
    int sig = info->si_signo;
    if (t->rr) rr_note_sync(t, sig);
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    /* A fault while the signal is blocked or ignored cannot be survived:
     * reset to the default action so it kills (Linux does the same). */
    struct k_sigaction *a = &t->sighand->action[sig - 1];
    if ((t->blocked & SIGBIT(sig)) || a->handler == SIG_IGN) {
        a->handler = SIG_DFL;
        t->blocked &= ~SIGBIT(sig);
    }
    send_locked(t, sig, info, false);
    spin_unlock_irqrestore(&t->sighand->lock, f);
}

bool signal_pending(struct task *t)
{
    if (!t->group) return false;
    if (t->group->exiting || t->stop_pending) return true;
    return ((t->pending.set | shared_for(t)) & ~t->blocked) != 0;
}

void set_blocked(sigset_t mask)
{
    struct task *t = current;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    sigset_t newly = mask & ~SIG_UNBLOCKABLE & ~t->blocked;
    t->blocked = mask & ~SIG_UNBLOCKABLE;
    /* a shared signal it was to take goes to another thread */
    if (t->group && (newly & t->group->shared_owned))
        for (int s = 1; s <= NSIG; s++)
            if ((newly & t->group->shared_owned & SIGBIT(s)) && t->group->shared_owner[s - 1] == t->tid)
                retarget_shared(t, s);
    spin_unlock_irqrestore(&t->sighand->lock, f);
}

/* ---- job control stops ---- */

void do_signal_stop(int sig)
{
    struct task *t = current;
    struct tgroup *g = t->group;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    spin_lock(&t->sighand->lock);
    if (!g->stop_signal && !t->stop_pending) {
        /* First thread to see it: ask every thread to stop. */
        g->stop_signal = sig;
        g->stop_count = 0;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &g->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            if (th->state == TASK_DEAD || th->state == TASK_ZOMBIE) continue;
            g->stop_count++;
            if (th != t) {
                th->stop_pending = true;
                signal_wake(th, false);
            }
        }
    }
    t->stop_pending = false;
    if (--g->stop_count <= 0) {
        g->stop_count = 0;
        g->stop_unreported = true;
        g->cont_unreported = false;
        notify_parent_stop(g->leader, CLD_STOPPED, g->stop_signal);
    }
    t->state = TASK_STOPPED;
    spin_unlock(&t->sighand->lock);
    spin_unlock_irqrestore(&tasklist_lock, f);
    schedule();
}

/* ---- delivery ---- */

/* Linux's x86-64 signal frame. */
struct ksigcontext {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate;
    uint64_t reserved1[8];
};
_Static_assert(sizeof(struct ksigcontext) == 256, "sigcontext");

struct kstack_t { uint64_t ss_sp; int32_t ss_flags; int32_t pad; uint64_t ss_size; };

struct kucontext {
    uint64_t uc_flags;
    uint64_t uc_link;
    struct kstack_t uc_stack;
    struct ksigcontext uc_mcontext;
    sigset_t uc_sigmask;
};

struct rt_sigframe {
    uint64_t pretcode;
    struct kucontext uc;
    struct ksiginfo info;
};

#define UC_FP_XSTATE 1
#define UC_SIGCONTEXT_SS 2
#define UC_STRICT_RESTORE_SS 4
#define FP_XSTATE_MAGIC1 0x46505853u
#define FP_XSTATE_MAGIC2 0x46505845u

/* The 48 bytes at offset 464 of the FXSAVE image that software may use. */
struct fpx_sw_bytes {
    uint32_t magic1, extended_size;
    uint64_t xfeatures;
    uint32_t xstate_size, padding[7];
};

static bool on_altstack(struct task *t, uint64_t sp)
{
    return t->altstack_size && sp > t->altstack_sp && sp - t->altstack_sp <= t->altstack_size;
}

static void *fpu_buffer(void)
{
    size_t n = fpu_state_size();
    /* 1 KiB slabs are 64-byte aligned.  Zeroed: XSAVE leaves the rest of
     * the header alone, and it must read as zeros (and not leak). */
    void *b = kzalloc(n < 1024 ? 1024 : n);
    if (b && ((uint64_t)b & 63)) panic("fpu buffer misaligned");
    return b;
}

static bool setup_frame(int sig, struct ksiginfo *info, struct k_sigaction *ka,
                        struct trap_frame *f, sigset_t oldmask)
{
    struct task *t = current;
    uint64_t sp = f->rsp;
    if ((ka->flags & SA_ONSTACK) && t->altstack_size && !(t->altstack_flags & SS_DISABLE) &&
        !on_altstack(t, sp))
        sp = t->altstack_sp + t->altstack_size;
    else
        sp -= 128;                                  /* the red zone below rsp */

    bool xsave = fpu_xcr0() != 0;
    size_t fpsize = fpu_state_size();
    size_t fpspace = fpsize + (xsave ? 4 : 0);      /* MAGIC2 after the area */
    sp = (sp - fpspace) & ~63ULL;
    uint64_t fpaddr = sp;
    sp = ((sp - sizeof(struct rt_sigframe)) & ~15ULL) - 8;     /* (sp + 8) % 16 == 0 */
    struct rt_sigframe *uf = (struct rt_sigframe *)sp;

    void *fpbuf = fpu_buffer();
    if (!fpbuf) return false;
    fpu_save(fpbuf);
    if (xsave) {
        struct fpx_sw_bytes *sw = (struct fpx_sw_bytes *)((uint8_t *)fpbuf + 464);
        memset(sw, 0, sizeof *sw);
        sw->magic1 = FP_XSTATE_MAGIC1;
        sw->extended_size = (uint32_t)fpspace;
        sw->xfeatures = fpu_xcr0();
        sw->xstate_size = (uint32_t)fpsize;
        /* x87 and SSE marked in use, as Linux does: XSAVE wrote them to the
         * legacy area whatever their state, and a handler that changes
         * them there (winrun's exception handling copies a CONTEXT back)
         * must not have the change dropped by XRSTOR because their bits
         * said "initial" when the signal came (CPUs with the init
         * optimization, Zen 4 among them; QEMU always says "in use"). */
        *(uint64_t *)((uint8_t *)fpbuf + 512) |= 3;
    }

    struct rt_sigframe *k = kzalloc(sizeof *k);
    if (!k) { kfree(fpbuf); return false; }
    k->pretcode = ka->restorer;
    k->uc.uc_flags = UC_SIGCONTEXT_SS | UC_STRICT_RESTORE_SS | (xsave ? UC_FP_XSTATE : 0);
    k->uc.uc_stack.ss_sp = t->altstack_sp;
    k->uc.uc_stack.ss_size = t->altstack_size;
    k->uc.uc_stack.ss_flags = t->altstack_size ? (on_altstack(t, f->rsp) ? SS_ONSTACK : 0)
                                               : SS_DISABLE;
    struct ksigcontext *sc = &k->uc.uc_mcontext;
    sc->r8 = f->r8; sc->r9 = f->r9; sc->r10 = f->r10; sc->r11 = f->r11;
    sc->r12 = f->r12; sc->r13 = f->r13; sc->r14 = f->r14; sc->r15 = f->r15;
    sc->rdi = f->rdi; sc->rsi = f->rsi; sc->rbp = f->rbp; sc->rbx = f->rbx;
    sc->rdx = f->rdx; sc->rax = f->rax; sc->rcx = f->rcx; sc->rsp = f->rsp;
    sc->rip = f->rip; sc->eflags = f->rflags;
    sc->cs = (uint16_t)f->cs; sc->ss = (uint16_t)f->ss;
    bool syscall_frame = (int64_t)f->error < 0;
    sc->err = syscall_frame ? 0 : f->error;
    sc->trapno = syscall_frame ? 0 : f->vector;
    sc->oldmask = oldmask;
    sc->cr2 = (sig == SIGSEGV || sig == SIGBUS) ? info->fault.addr : 0;
    sc->fpstate = fpaddr;
    k->uc.uc_sigmask = oldmask;
    k->info = *info;

    bool ok = copy_to_user(uf, k, sizeof *k) == 0 && copy_to_user((void *)fpaddr, fpbuf, fpsize) == 0;
    if (ok && xsave) {
        uint32_t m2 = FP_XSTATE_MAGIC2;
        ok = copy_to_user((uint8_t *)fpaddr + fpsize, &m2, 4) == 0;
    }
    kfree(k);
    kfree(fpbuf);
    if (!ok) return false;

    f->rdi = (uint64_t)sig;
    f->rsi = (uint64_t)&uf->info;
    f->rdx = (uint64_t)&uf->uc;
    f->rax = 0;
    f->rsp = sp;
    f->rip = ka->handler;
    f->cs = SEL_UCODE;
    f->ss = SEL_UDATA;
    f->rflags &= ~(RFLAGS_TF | RFLAGS_DF | RFLAGS_RF | RFLAGS_AC);
    f->error = 0;                                   /* no longer a syscall frame */

    /* The handler starts with a clean FPU, as on Linux. */
    void *clean = fpu_buffer();
    if (clean) { fpu_state_init(clean); fpu_restore(clean); kfree(clean); }
    return true;
}

/* Decide what an interrupted system call returns, now that we know
 * whether a handler runs (ka) or not (NULL). */
static bool setup_frame32(int sig, struct ksiginfo *info, struct k_sigaction *ka,
                          struct trap_frame *f, sigset_t oldmask);

static void syscall_restart(struct trap_frame *f, struct k_sigaction *ka)
{
    if ((int64_t)f->error != -1) return;            /* not a syscall frame, or done */
    int64_t r = (int64_t)f->rax;
    bool restart = false;
    switch (r) {
    case -ERESTARTNOHAND:
    case -ERESTART_RESTARTBLOCK:
        if (ka) f->rax = (uint64_t)-EINTR;
        else restart = true;
        break;
    case -ERESTARTSYS:
        if (ka && !(ka->flags & SA_RESTART)) f->rax = (uint64_t)-EINTR;
        else restart = true;
        break;
    case -ERESTARTNOINTR:
        restart = true;
        break;
    default:
        return;
    }
    if (restart) {
        /* i386 programs restart through number 0 */
        f->rax = r == -ERESTART_RESTARTBLOCK ? (f->cs == SEL_UCODE32 ? 0 : SYS_restart_syscall) : f->vector;
        f->rip -= 2;                                /* back onto SYSCALL (or int $0x80) */
    }
    f->error = (uint64_t)-2;                        /* handled */
}

void signal_deliver(struct trap_frame *f)
{
    struct task *t = current;
    if (!t->group) return;
    for (;;) {
        struct sighand *h = t->sighand;
        uint64_t fl = spin_lock_irqsave(&h->lock);
        if (t->group->exiting) {
            int st = t->group->exit_status;
            spin_unlock_irqrestore(&h->lock, fl);
            do_exit(st);
        }
        if (t->group->cld_continued) {
            t->group->cld_continued = false;
            spin_unlock_irqrestore(&h->lock, fl);
            uint64_t tf = spin_lock_irqsave(&tasklist_lock);
            if (t->group->leader) notify_parent_stop(t->group->leader, CLD_CONTINUED, SIGCONT);
            spin_unlock_irqrestore(&tasklist_lock, tf);
            continue;
        }
        if (t->stop_pending) {
            spin_unlock_irqrestore(&h->lock, fl);
            do_signal_stop(t->group->stop_signal ? t->group->stop_signal : SIGSTOP);
            continue;
        }
        sigset_t ready = (t->pending.set | shared_for(t)) & ~t->blocked;
        /* A recorded program gets signals only where the recording can say
         * when; a replayed one gets the recorded signals at the same places. */
        if (t->rr) ready &= rr_signal_allowed(t);
        int sig = pick_signal(ready);
        struct ksiginfo info;
        bool injected = false;
        if (!sig && t->rr && (sig = rr_signal_inject(t, &info))) injected = true;
        if (!sig) {
            spin_unlock_irqrestore(&h->lock, fl);
            break;
        }
        if (injected) { /* not queued: it comes from the trace */ }
        else if (t->pending.set & ~t->blocked & SIGBIT(sig)) take_signal(&t->pending, sig, &info);
        else { take_signal(&t->group->shared_pending, sig, &info); own_shared(t->group, sig, NULL); }
        if (t->group->ptraced && sig != SIGKILL && !injected) {
            /* The debugger sees it first, and may swallow or change it. */
            spin_unlock_irqrestore(&h->lock, fl);
            int ns = ptrace_stop(sig, &info);
            fl = spin_lock_irqsave(&h->lock);
            if (!ns) { spin_unlock_irqrestore(&h->lock, fl); continue; }
            if (ns != sig) {
                info.si_signo = ns;
                info.si_code = SI_USER;
                sig = ns;
            }
        }
        if (t->rr) {
            spin_unlock_irqrestore(&h->lock, fl);
            rr_signal_taken(t, sig, &info, injected);
            fl = spin_lock_irqsave(&h->lock);
        }
        struct k_sigaction ka = h->action[sig - 1];

        if (ka.handler == SIG_IGN) { spin_unlock_irqrestore(&h->lock, fl); continue; }
        if (ka.handler == SIG_DFL) {
            int act = default_action(sig);
            /* init only gets signals it handles, but a real fault (si_code > 0
             * on a synchronous signal) still ends it: returning would fault
             * again forever.  Linux does the same. */
            bool forced = (SYNC_SIGNALS & SIGBIT(sig)) && info.si_code > 0;
            bool is_init = (init_task && t->group == init_task->group) || pidns_is_child_init(t);
            spin_unlock_irqrestore(&h->lock, fl);
            if (act == ACT_IGN || act == ACT_CONT) continue;
            if (is_init && sig != SIGKILL && !forced) continue;
            if (act == ACT_STOP) {
                if (sig != SIGSTOP && pgrp_is_orphaned(t->group->pgid)) continue;
                if (rr_replaying(t)) continue;      /* a replay does not stop */
                do_signal_stop(sig);
                continue;
            }
            do_group_exit(sig | (act == ACT_CORE ? WCOREFLAG : 0));
        }

        /* A handler runs. */
        sigset_t old = t->restore_mask ? t->saved_mask : t->blocked;
        t->restore_mask = false;
        if (ka.flags & SA_RESETHAND) h->action[sig - 1].handler = SIG_DFL;
        sigset_t nb = t->blocked | ka.mask;
        if (!(ka.flags & SA_NODEFER)) nb |= SIGBIT(sig);
        spin_unlock_irqrestore(&h->lock, fl);

        syscall_restart(f, &ka);
        bool framed = t->mm && t->mm->ia32 ? setup_frame32(sig, &info, &ka, f, old)
                                         : (ka.flags & SA_RESTORER) && setup_frame(sig, &info, &ka, f, old);
        if (!framed) {
            force_sig_fault(SIGSEGV, SI_KERNEL, 0);
            continue;
        }
        set_blocked(nb);
    }
    syscall_restart(f, NULL);
    if (t->restore_mask) {
        t->restore_mask = false;
        set_blocked(t->saved_mask);
    }
}

#define FIX_EFLAGS (RFLAGS_AC | (1u << 11) | RFLAGS_DF | RFLAGS_TF | (1u << 7) | (1u << 6) | \
                    (1u << 4) | (1u << 2) | RFLAGS_CF | RFLAGS_RF)

int64_t sys_rt_sigreturn(struct trap_frame *f)
{
    struct rt_sigframe *uf = (struct rt_sigframe *)(f->rsp - 8);
    struct kucontext *uc = kmalloc(sizeof *uc);
    if (!uc) goto bad;
    if (copy_from_user(uc, &uf->uc, sizeof *uc)) goto bad;
    struct ksigcontext *sc = &uc->uc_mcontext;
    if (sc->rip >= USER_TOP || sc->rsp > USER_TOP) goto bad;   /* iretq would fault */

    f->r8 = sc->r8; f->r9 = sc->r9; f->r10 = sc->r10; f->r11 = sc->r11;
    f->r12 = sc->r12; f->r13 = sc->r13; f->r14 = sc->r14; f->r15 = sc->r15;
    f->rdi = sc->rdi; f->rsi = sc->rsi; f->rbp = sc->rbp; f->rbx = sc->rbx;
    f->rdx = sc->rdx; f->rax = sc->rax; f->rcx = sc->rcx; f->rsp = sc->rsp;
    f->rip = sc->rip;
    f->rflags = (f->rflags & ~FIX_EFLAGS) | (sc->eflags & FIX_EFLAGS) | RFLAGS_IF;
    /* Back to 64-bit code, or to the 32-bit code a signal interrupted
     * (compatibility mode, as WoW64 and i386 programs run): the two user
     * code segments, nothing else. */
    f->cs = sc->cs == SEL_UCODE32 ? SEL_UCODE32 : SEL_UCODE;
    f->ss = SEL_UDATA;
    f->error = (uint64_t)-2;                        /* never restart this frame */

    /* Floating-point state: accept only what the CPU can load. */
    if (sc->fpstate) {
        void *buf = fpu_buffer();
        if (!buf) goto bad;
        size_t n = fpu_state_size();
        if (copy_from_user(buf, (void *)sc->fpstate, n)) { kfree(buf); goto bad; }
        uint32_t *mxcsr = (uint32_t *)((uint8_t *)buf + 24);
        *mxcsr &= 0xFFFF;                           /* reserved MXCSR bits fault */
        if (fpu_xcr0()) {
            uint64_t *hdr = (uint64_t *)((uint8_t *)buf + 512);
            hdr[0] &= fpu_xcr0();                   /* XSTATE_BV */
            for (int i = 1; i < 8; i++) hdr[i] = 0; /* XCOMP_BV and reserved */
            struct fpx_sw_bytes *sw = (struct fpx_sw_bytes *)((uint8_t *)buf + 464);
            if (sw->magic1 != FP_XSTATE_MAGIC1) hdr[0] = 3;    /* the legacy area only, all of it */
        }
        fpu_restore(buf);
        kfree(buf);
    }
    set_blocked(uc->uc_sigmask);
    kfree(uc);
    return (int64_t)f->rax;
bad:
    kfree(uc);
    force_sig_fault(SIGSEGV, SI_KERNEL, 0);
    return 0;
}

/* ---- helpers for the system calls ---- */

/* Take one pending signal in `mask` (thread queue first); 0 if none. */
int signal_dequeue(sigset_t mask, struct ksiginfo *info)
{
    struct task *t = current;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    int sig = pick_signal(t->pending.set & mask);
    if (sig) take_signal(&t->pending, sig, info);
    else if ((sig = pick_signal(t->group->shared_pending.set & mask))) {
        take_signal(&t->group->shared_pending, sig, info);
        own_shared(t->group, sig, NULL);
    }
    spin_unlock_irqrestore(&t->sighand->lock, f);
    return sig;
}

/* rt_sigaction: install `act` (if non-NULL), return the old one in `old`. */
int signal_set_action(int sig, const struct k_sigaction *act, struct k_sigaction *old)
{
    struct task *t = current;
    if (sig < 1 || sig > NSIG) return -EINVAL;
    if (act && (sig == SIGKILL || sig == SIGSTOP)) return -EINVAL;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    struct k_sigaction *a = &t->sighand->action[sig - 1];
    if (old) *old = *a;
    if (act) {
        *a = *act;
        a->mask &= ~SIG_UNBLOCKABLE;
        /* POSIX: ignoring a signal discards it if pending, in every thread. */
        if (a->handler == SIG_IGN || (a->handler == SIG_DFL && default_action(sig) == ACT_IGN)) {
            flush_signal(&t->group->shared_pending, sig);
            struct deck_node *pos, *tmp;
            deck_for_each(pos, tmp, &t->group->threads)
                flush_signal(&deck_entry(pos, struct task, thread_node)->pending, sig);
        }
    }
    spin_unlock_irqrestore(&t->sighand->lock, f);
    return 0;
}

/* Every signal pending for the current thread, blocked or not. */
sigset_t signal_pending_all(void)
{
    struct task *t = current;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    sigset_t s = t->pending.set | t->group->shared_pending.set;
    spin_unlock_irqrestore(&t->sighand->lock, f);
    return s;
}

sigset_t signal_pending_set(void)
{
    struct task *t = current;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    sigset_t s = (t->pending.set | t->group->shared_pending.set) & t->blocked;
    spin_unlock_irqrestore(&t->sighand->lock, f);
    return s;
}

/* ---- i386 programs' signal frames ----
 * Linux's ia32 frames: a handler gets the signal number (and with
 * SA_SIGINFO the siginfo and ucontext) on the stack, returns into the
 * restorer (glibc's, or the two instructions kept in the frame) which
 * calls sigreturn (119) or rt_sigreturn (173).  The FPU state follows the
 * frame: Linux's 112-byte i387 header, then the FXSAVE/XSAVE image. */

struct sigcontext32 {
    uint16_t gs, gsh, fs, fsh, es, esh, ds, dsh;
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t trapno, err, eip;
    uint16_t cs, csh;
    uint32_t eflags, esp_at_signal;
    uint16_t ss, ssh;
    uint32_t fpstate, oldmask, cr2;
};
_Static_assert(sizeof(struct sigcontext32) == 88, "sigcontext32");

struct ucontext32 {
    uint32_t uc_flags, uc_link;
    uint32_t ss_sp;
    int32_t ss_flags;
    uint32_t ss_size;
    struct sigcontext32 uc_mcontext;
    uint32_t uc_sigmask[2];
};

struct rt_sigframe32 {
    uint32_t pretcode;
    int32_t sig;
    uint32_t pinfo, puc;
    uint8_t info[128];
    struct ucontext32 uc;
    uint8_t retcode[8];
};

struct sigframe32 {
    uint32_t pretcode;
    int32_t sig;
    struct sigcontext32 sc;
    uint8_t fpstate_unused[112];        /* where the old i387 state went */
    uint32_t extramask;
    uint8_t retcode[8];
};

#define FPSTATE32_HEADER 112

/* siginfo in the i386 layout: the same 3 ints, then 32-bit fields. */
void siginfo_to32(const struct ksiginfo *k, uint8_t out[128])
{
    memset(out, 0, 128);
    int32_t h[3] = { k->si_signo, k->si_errno, k->si_code };
    memcpy(out, h, 12);
    int sig = k->si_signo;
    uint32_t v[5] = { 0 };
    int n = 0;
    if (sig == SIGCHLD) {
        v[0] = (uint32_t)k->chld.pid; v[1] = k->chld.uid; v[2] = (uint32_t)k->chld.status;
        v[3] = (uint32_t)k->chld.utime; v[4] = (uint32_t)k->chld.stime;
        n = 5;
    } else if (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE || sig == SIGTRAP) {
        v[0] = (uint32_t)k->fault.addr;
        n = 1;
    } else if (sig == SIGSYS && k->si_code == 1 /* SYS_SECCOMP */) {
        v[0] = (uint32_t)k->sys.call_addr; v[1] = (uint32_t)k->sys.syscall; v[2] = k->sys.arch;
        n = 3;
    } else if (sig == SIGIO) {
        v[0] = (uint32_t)k->poll.band; v[1] = (uint32_t)k->poll.fd;
        n = 2;
    } else {
        v[0] = (uint32_t)k->kill.pid; v[1] = k->kill.uid; v[2] = (uint32_t)k->kill.value;
        n = 3;
    }
    memcpy(out + 12, v, (size_t)n * 4);
}

static bool fill_sc32(struct sigcontext32 *sc, const struct trap_frame *f, sigset_t oldmask,
                      int sig, const struct ksiginfo *info, uint32_t fpaddr)
{
    struct task *t = current;
    uint16_t ds, es, fs, gs;
    __asm__ volatile("movw %%ds, %0\n\tmovw %%es, %1\n\tmovw %%fs, %2\n\tmovw %%gs, %3"
                     : "=r"(ds), "=r"(es), "=r"(fs), "=r"(gs));
    (void)t;
    sc->gs = gs; sc->fs = fs; sc->es = es; sc->ds = ds;
    sc->edi = (uint32_t)f->rdi; sc->esi = (uint32_t)f->rsi; sc->ebp = (uint32_t)f->rbp;
    sc->esp = (uint32_t)f->rsp; sc->ebx = (uint32_t)f->rbx; sc->edx = (uint32_t)f->rdx;
    sc->ecx = (uint32_t)f->rcx; sc->eax = (uint32_t)f->rax;
    bool syscall_frame = (int64_t)f->error < 0;
    sc->trapno = syscall_frame ? 0 : (uint32_t)f->vector;
    sc->err = syscall_frame ? 0 : (uint32_t)f->error;
    sc->eip = (uint32_t)f->rip;
    sc->cs = (uint16_t)f->cs;
    sc->eflags = (uint32_t)f->rflags;
    sc->esp_at_signal = (uint32_t)f->rsp;
    sc->ss = (uint16_t)f->ss;
    sc->fpstate = fpaddr;
    sc->oldmask = (uint32_t)oldmask;
    sc->cr2 = (sig == SIGSEGV || sig == SIGBUS) ? (uint32_t)info->fault.addr : 0;
    return true;
}

static bool setup_frame32(int sig, struct ksiginfo *info, struct k_sigaction *ka,
                   struct trap_frame *f, sigset_t oldmask)
{
    struct task *t = current;
    uint64_t sp = (uint32_t)f->rsp;
    if ((ka->flags & SA_ONSTACK) && t->altstack_size && !(t->altstack_flags & SS_DISABLE) &&
        !on_altstack(t, sp))
        sp = t->altstack_sp + t->altstack_size;
    bool rt = ka->flags & SA_SIGINFO;
    /* the FPU state: header, then the image 64-byte aligned */
    size_t fpsize = fpu_state_size();
    bool xsave = fpu_xcr0() != 0;
    size_t fpspace = fpsize + (xsave ? 4 : 0);
    sp = (sp - fpspace) & ~63ULL;
    uint64_t fximage = sp;
    uint64_t fpaddr = sp - FPSTATE32_HEADER;
    size_t fsize = rt ? sizeof(struct rt_sigframe32) : sizeof(struct sigframe32);
    sp = ((fpaddr - fsize) & ~15ULL) - 4;          /* as after a call: (sp + 4) % 16 == 0 */
    if (sp < 0x1000) return false;

    void *fpbuf = fpu_buffer();
    if (!fpbuf) return false;
    fpu_save(fpbuf);
    if (xsave) {
        struct fpx_sw_bytes *sw = (struct fpx_sw_bytes *)((uint8_t *)fpbuf + 464);
        memset(sw, 0, sizeof *sw);
        sw->magic1 = FP_XSTATE_MAGIC1;
        sw->extended_size = (uint32_t)fpspace;
        sw->xfeatures = fpu_xcr0();
        sw->xstate_size = (uint32_t)fpsize;
        *(uint64_t *)((uint8_t *)fpbuf + 512) |= 3;     /* x87, SSE in use: see setup_frame */
    }
    uint8_t header[FPSTATE32_HEADER] = { 0 };       /* the i387 part: magic 0 says FXSR follows */
    /* restorer: glibc's, or "mov $nr, %eax; int $0x80" in the frame */
    uint8_t code_rt[8] = { 0xb8, 173, 0, 0, 0, 0xcd, 0x80, 0 };
    uint8_t code[8] = { 0x58, 0xb8, 119, 0, 0, 0, 0xcd, 0x80 };     /* pop %eax first */
    bool ok;
    if (rt) {
        struct rt_sigframe32 *k = kzalloc(sizeof *k);
        if (!k) { kfree(fpbuf); return false; }
        k->sig = sig;
        k->pinfo = (uint32_t)(sp + offsetof(struct rt_sigframe32, info));
        k->puc = (uint32_t)(sp + offsetof(struct rt_sigframe32, uc));
        siginfo_to32(info, k->info);
        k->uc.uc_flags = xsave ? UC_FP_XSTATE : 0;
        k->uc.ss_sp = (uint32_t)t->altstack_sp;
        k->uc.ss_size = (uint32_t)t->altstack_size;
        k->uc.ss_flags = t->altstack_size ? (on_altstack(t, f->rsp) ? SS_ONSTACK : 0) : SS_DISABLE;
        fill_sc32(&k->uc.uc_mcontext, f, oldmask, sig, info, (uint32_t)fpaddr);
        memcpy(k->uc.uc_sigmask, &oldmask, 8);
        memcpy(k->retcode, code_rt, 8);
        k->pretcode = (ka->flags & SA_RESTORER) ? (uint32_t)ka->restorer
                                                : (uint32_t)(sp + offsetof(struct rt_sigframe32, retcode));
        ok = copy_to_user((void *)sp, k, sizeof *k) == 0;
        kfree(k);
    } else {
        struct sigframe32 *k = kzalloc(sizeof *k);
        if (!k) { kfree(fpbuf); return false; }
        k->sig = sig;
        fill_sc32(&k->sc, f, oldmask, sig, info, (uint32_t)fpaddr);
        k->extramask = (uint32_t)(oldmask >> 32);
        memcpy(k->retcode, code, 8);
        k->pretcode = (ka->flags & SA_RESTORER) ? (uint32_t)ka->restorer
                                                : (uint32_t)(sp + offsetof(struct sigframe32, retcode));
        ok = copy_to_user((void *)sp, k, sizeof *k) == 0;
        kfree(k);
    }
    ok = ok && copy_to_user((void *)fpaddr, header, sizeof header) == 0 &&
         copy_to_user((void *)fximage, fpbuf, fpsize) == 0;
    if (ok && xsave) {
        uint32_t m2 = FP_XSTATE_MAGIC2;
        ok = copy_to_user((uint8_t *)fximage + fpsize, &m2, 4) == 0;
    }
    kfree(fpbuf);
    if (!ok) return false;

    f->rsp = sp;
    f->rip = (uint32_t)ka->handler;
    /* regparm(3) handlers find the arguments in eax, edx, ecx too (Linux) */
    f->rax = (uint64_t)sig;
    f->rdx = rt ? sp + offsetof(struct rt_sigframe32, info) : 0;
    f->rcx = rt ? sp + offsetof(struct rt_sigframe32, uc) : 0;
    f->cs = SEL_UCODE32;
    f->ss = SEL_UDATA;
    f->rflags &= ~(RFLAGS_TF | RFLAGS_DF | RFLAGS_RF | RFLAGS_AC);
    f->error = 0;
    __asm__ volatile("movw %w0, %%ds\n\tmovw %w0, %%es" :: "r"(SEL_UDATA));
    void *clean = fpu_buffer();
    if (clean) { fpu_state_init(clean); fpu_restore(clean); kfree(clean); }
    return true;
}

static bool restore_sc32(struct trap_frame *f, const struct sigcontext32 *sc)
{
    f->rdi = sc->edi; f->rsi = sc->esi; f->rbp = sc->ebp; f->rsp = sc->esp;
    f->rbx = sc->ebx; f->rdx = sc->edx; f->rcx = sc->ecx; f->rax = sc->eax;
    f->rip = sc->eip;
    f->rflags = (f->rflags & ~FIX_EFLAGS) | (sc->eflags & FIX_EFLAGS) | RFLAGS_IF;
    f->cs = SEL_UCODE32;
    f->ss = SEL_UDATA;
    f->error = (uint64_t)-2;
    /* GS and FS as the handler left them: TLS selectors, or none */
    struct task *t = current;
    uint16_t gs = sc->gs, fs = sc->fs;
    if (gs && ((gs & 3) != 3 || tls_base(t, gs) == 0) && gs != SEL_UDATA) gs = t->user_gs;
    if (gs != t->user_gs) {
        set_user_gs(t, gs);
        wrmsr(MSR_KERNEL_GS_BASE, gs ? tls_base(t, gs) : 0);
    }
    if (fs == 0 || fs == SEL_UDATA || ((fs & 3) == 3 && tls_base(t, fs))) {
        t->user_fs = fs;
        __asm__ volatile("movw %w0, %%fs" :: "r"(fs));
    }
    if (sc->fpstate) {
        void *buf = fpu_buffer();
        if (!buf) return false;
        size_t n = fpu_state_size();
        if (copy_from_user(buf, (void *)((uint64_t)sc->fpstate + FPSTATE32_HEADER), n)) { kfree(buf); return false; }
        uint32_t *mxcsr = (uint32_t *)((uint8_t *)buf + 24);
        *mxcsr &= 0xFFFF;
        if (fpu_xcr0()) {
            uint64_t *hdr = (uint64_t *)((uint8_t *)buf + 512);
            hdr[0] &= fpu_xcr0();
            for (int i = 1; i < 8; i++) hdr[i] = 0;
            struct fpx_sw_bytes *sw = (struct fpx_sw_bytes *)((uint8_t *)buf + 464);
            if (sw->magic1 != FP_XSTATE_MAGIC1) hdr[0] = 3;
        }
        fpu_restore(buf);
        kfree(buf);
    }
    return true;
}

int64_t sys_ia32_rt_sigreturn(struct trap_frame *f)
{
    uint64_t at = (uint32_t)f->rsp - 4;             /* the handler's ret took the return address */
    struct rt_sigframe32 *k = kmalloc(sizeof *k);
    if (!k || copy_from_user(k, (void *)at, sizeof *k) || !restore_sc32(f, &k->uc.uc_mcontext)) {
        kfree(k);
        force_sig_fault(SIGSEGV, SI_KERNEL, 0);
        return 0;
    }
    sigset_t m;
    memcpy(&m, k->uc.uc_sigmask, 8);
    set_blocked(m);
    kfree(k);
    return (int64_t)f->rax;
}

int64_t sys_ia32_sigreturn(struct trap_frame *f)
{
    uint64_t at = (uint32_t)f->rsp - 8;             /* ret, and the restorer's pop of the number */
    struct sigframe32 *k = kmalloc(sizeof *k);
    if (!k || copy_from_user(k, (void *)at, sizeof *k) || !restore_sc32(f, &k->sc)) {
        kfree(k);
        force_sig_fault(SIGSEGV, SI_KERNEL, 0);
        return 0;
    }
    set_blocked((sigset_t)k->sc.oldmask | (sigset_t)k->extramask << 32);
    kfree(k);
    return (int64_t)f->rax;
}
