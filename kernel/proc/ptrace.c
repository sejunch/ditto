/*
 * ptrace.c: a parent debugging its child, the way Linux's ptrace does it,
 * enough for Ditto's own rewind debugger (ditto-rr debug) and for simple
 * Linux tools.
 *
 * The model is deliberately small:
 *
 *   - Only PTRACE_TRACEME: the tracer is the parent, which follows the
 *     child's stops with waitpid() like any Linux debugger.
 *   - The whole process is traced.  When a thread takes a signal it stops
 *     ("debugger stop") and the parent's wait reports the process as
 *     stopped by that signal.  One thread at a time is stopped; others
 *     that reach a stop meanwhile wait their turn.  Requests act on the
 *     stopped thread.
 *   - The parent resumes it with PTRACE_CONT or PTRACE_SINGLESTEP, passing
 *     the signal on or (data 0) swallowing it.  A successful execve stops
 *     the child with SIGTRAP first.
 *   - Hardware watchpoints (DR0-DR3, DR7 through PTRACE_POKEUSER at
 *     Linux's u_debugreg offsets) apply to every thread of the process.
 *   - If the tracer exits, its traced children are killed: Ditto's
 *     debugger traces replays, which mean nothing on their own.
 *
 * Ditto adds three requests for record/replay (see uapi/ditto/rr.h):
 * where a replay is (its event count), stop at a given event, and a hash
 * of the whole user state, which names a moment of a replay exactly.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/ptrace.h>
#include <kernel/landlock.h>
#include <kernel/rr.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>
#include <kernel/task.h>
#include <kernel/uaccess.h>
#include <kernel/vm.h>
#include <arch/cpu.h>
#include <arch/fpu.h>
#include <arch/paging.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <lib/string.h>
#include <uapi/ditto/rr.h>

#define PTRACE_TRACEME     0
#define PTRACE_PEEKTEXT    1
#define PTRACE_PEEKDATA    2
#define PTRACE_PEEKUSER    3
#define PTRACE_POKETEXT    4
#define PTRACE_POKEDATA    5
#define PTRACE_POKEUSER    6
#define PTRACE_CONT        7
#define PTRACE_KILL        8
#define PTRACE_SINGLESTEP  9
#define PTRACE_GETREGS     12
#define PTRACE_SETREGS     13
#define PTRACE_DETACH      17
#define PTRACE_SETOPTIONS  0x4200
#define PTRACE_GETEVENTMSG 0x4201
#define PTRACE_GETSIGINFO  0x4202

/* Linux's struct user_regs_struct. */
struct user_regs {
    uint64_t r15, r14, r13, r12, rbp, rbx, r11, r10, r9, r8;
    uint64_t rax, rcx, rdx, rsi, rdi, orig_rax, rip, cs, eflags, rsp, ss;
    uint64_t fs_base, gs_base, ds, es, fs, gs;
};
_Static_assert(sizeof(struct user_regs) == 27 * 8, "user_regs_struct");

/* offsetof(struct user, u_debugreg) on x86-64 Linux. */
#define USER_DEBUGREG 848

/* Flags a debugger may change. */
#define USER_FLAGS (RFLAGS_CF | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 7) | RFLAGS_TF | \
                    RFLAGS_DF | (1u << 11) | RFLAGS_AC | RFLAGS_RF)

/* ---- the stopped side ---- */

static struct task *tracer_of(struct tgroup *g)
{
    return g->leader ? g->leader->parent : NULL;
}

int ptrace_stop(int sig, struct ksiginfo *info)
{
    struct task *t = current;
    struct tgroup *g = t->group;
    for (;;) {
        prepare_to_wait(&g->pt_wait, TASK_SLEEPING);
        uint64_t fl = spin_lock_irqsave(&tasklist_lock);
        struct task *tracer = tracer_of(g);
        if (!g->ptraced || !tracer || g->exiting || t->pending.set & SIGBIT(SIGKILL)) {
            spin_unlock_irqrestore(&tasklist_lock, fl);
            finish_wait(&g->pt_wait);
            return sig;
        }
        if (!g->pt_stopped) {
            finish_wait(&g->pt_wait);
            g->pt_stopped = t;
            g->pt_sig = sig;
            g->pt_info = *info;
            g->pt_resume = -1;
            g->pt_unreported = true;
            t->state = TASK_STOPPED;
            if (tracer->group) wake_up(&tracer->group->child_wait);
            spin_unlock_irqrestore(&tasklist_lock, fl);
            schedule();

            fl = spin_lock_irqsave(&tasklist_lock);
            int resume = g->pt_resume;
            g->pt_stopped = NULL;
            g->pt_unreported = false;
            spin_unlock_irqrestore(&tasklist_lock, fl);
            wake_up(&g->pt_wait);
            /* Woken without a resume: SIGKILL; the caller sees the exit. */
            return resume < 0 ? 0 : resume;
        }
        spin_unlock_irqrestore(&tasklist_lock, fl);
        if (signal_pending(t) && (t->pending.set & SIGBIT(SIGKILL))) {
            finish_wait(&g->pt_wait);
            return sig;
        }
        schedule();
    }
}

void ptrace_exec_trap(void)
{
    if (current->group->ptraced) force_sig_fault(SIGTRAP, SI_USER, 0);
}

bool ptrace_wait_report(struct task *c, int *status)
{
    struct tgroup *g = c->group;
    if (!g || !g->ptraced || !g->pt_stopped || !g->pt_unreported) return false;
    *status = W_STOPCODE(g->pt_sig);
    return true;
}

void ptrace_wait_reported(struct task *c)
{
    c->group->pt_unreported = false;
}

void ptrace_tracer_gone(struct task *child)
{
    if (child->group && child->group->ptraced) send_signal_group(child, SIGKILL, NULL);
}

/* #DB from user mode: the si_code and address for SIGTRAP. */
int ptrace_debug_trap(struct trap_frame *f, uint64_t *addr)
{
    uint64_t dr6;
    __asm__ volatile("mov %%db6, %0" : "=r"(dr6));
    __asm__ volatile("mov %0, %%db6" :: "r"(0xffff0ff0ull));
    current->dr6 = dr6;
    struct tgroup *g = current->group;
    for (int i = 0; i < 4; i++) {
        if (dr6 & (1ull << i)) {
            *addr = g ? g->dr[i] : 0;
            return TRAP_HWBKPT;
        }
    }
    *addr = f->rip;
    return TRAP_TRACE;
}

void ptrace_load_debugregs(struct task *next)
{
    static bool live[64];                /* per CPU: DR7 enables something */
    uint32_t cpu = this_cpu()->id;
    struct tgroup *g = next->group;
    uint64_t dr7 = g && next->mm ? g->dr7 : 0;
    if (!dr7 && !live[cpu & 63]) return;
    if (dr7) {
        __asm__ volatile("mov %0, %%db0" :: "r"(g->dr[0]));
        __asm__ volatile("mov %0, %%db1" :: "r"(g->dr[1]));
        __asm__ volatile("mov %0, %%db2" :: "r"(g->dr[2]));
        __asm__ volatile("mov %0, %%db3" :: "r"(g->dr[3]));
    }
    __asm__ volatile("mov %0, %%db7" :: "r"(dr7));
    live[cpu & 63] = dr7 != 0;
}

/* ---- registers ---- */

static void get_regs(struct task *t, struct user_regs *r)
{
    const struct trap_frame *f = t->uregs;
    memset(r, 0, sizeof *r);
    r->r15 = f->r15; r->r14 = f->r14; r->r13 = f->r13; r->r12 = f->r12;
    r->rbp = f->rbp; r->rbx = f->rbx; r->r11 = f->r11; r->r10 = f->r10;
    r->r9 = f->r9; r->r8 = f->r8; r->rax = f->rax; r->rcx = f->rcx;
    r->rdx = f->rdx; r->rsi = f->rsi; r->rdi = f->rdi;
    r->orig_rax = (int64_t)f->error == -1 ? f->vector : (uint64_t)-1;
    r->rip = f->rip; r->cs = f->cs; r->eflags = f->rflags; r->rsp = f->rsp; r->ss = f->ss;
    r->fs_base = t->fs_base;
    r->gs_base = t->user_gs_base;
}

static int set_regs(struct task *t, const struct user_regs *r)
{
    if (r->rip >= USER_STACK_TOP + (1ull << 24) || r->fs_base >> 47 || r->gs_base >> 47) return -EIO;
    struct trap_frame *f = t->uregs;
    f->r15 = r->r15; f->r14 = r->r14; f->r13 = r->r13; f->r12 = r->r12;
    f->rbp = r->rbp; f->rbx = r->rbx; f->r11 = r->r11; f->r10 = r->r10;
    f->r9 = r->r9; f->r8 = r->r8; f->rax = r->rax; f->rcx = r->rcx;
    f->rdx = r->rdx; f->rsi = r->rsi; f->rdi = r->rdi;
    f->rip = r->rip; f->rsp = r->rsp;
    f->rflags = (f->rflags & ~(uint64_t)USER_FLAGS) | (r->eflags & USER_FLAGS);
    t->fs_base = r->fs_base;
    t->user_gs_base = r->gs_base;
    return 0;
}

/* DR7: only local enables and the condition/length fields. */
#define DR7_ALLOWED 0xffff0055ull

static int peek_user(struct task *t, uint64_t off, uint64_t *val)
{
    if (off & 7) return -EIO;
    if (off < sizeof(struct user_regs)) {
        struct user_regs r;
        get_regs(t, &r);
        *val = ((uint64_t *)&r)[off / 8];
        return 0;
    }
    if (off >= USER_DEBUGREG && off < USER_DEBUGREG + 8 * 8) {
        int i = (int)(off - USER_DEBUGREG) / 8;
        struct tgroup *g = t->group;
        *val = i < 4 ? g->dr[i] : i == 6 ? t->dr6 : i == 7 ? g->dr7 : 0;
        return 0;
    }
    *val = 0;
    return 0;
}

static int poke_user(struct task *t, uint64_t off, uint64_t val)
{
    if (off & 7) return -EIO;
    if (off < sizeof(struct user_regs)) {
        struct user_regs r;
        get_regs(t, &r);
        ((uint64_t *)&r)[off / 8] = val;
        return set_regs(t, &r);
    }
    if (off >= USER_DEBUGREG && off < USER_DEBUGREG + 8 * 8) {
        int i = (int)(off - USER_DEBUGREG) / 8;
        struct tgroup *g = t->group;
        if (i < 4) {
            if (val >= USER_STACK_TOP + (1ull << 24)) return -EIO;
            g->dr[i] = val;
        } else if (i == 6) {
            t->dr6 = val;
        } else if (i == 7) {
            if (val & ~DR7_ALLOWED) return -EIO;
            /* No instruction breakpoints with a length (Intel: RW 00 needs LEN 00). */
            for (int k = 0; k < 4; k++) {
                uint64_t rw = (val >> (16 + 4 * k)) & 3, len = (val >> (18 + 4 * k)) & 3;
                if (rw == 2 || (rw == 0 && len)) return -EIO;
            }
            g->dr7 = val;
        } else {
            return -EIO;
        }
        return 0;
    }
    return -EIO;
}

/* ---- the state hash ---- */

static uint64_t mix(uint64_t h, const void *p, size_t n)
{
    /* FNV-1a over 8 bytes at a time, then a final avalanche. */
    const uint8_t *c = p;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, c + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++) h = (h ^ c[i]) * 0x100000001b3ull;
    return h;
}

/* Everything the program can see of itself: registers, FPU and vector
 * state, and every byte of its private writable memory.  Two moments of a
 * replay between the same pair of events with the same hash are the same
 * moment: a program that came back to exactly the same state would loop
 * there forever and never reach the next event. */
static uint64_t state_hash(struct task *t)
{
    uint64_t h = 0xcbf29ce484222325ull;
    struct user_regs r;
    get_regs(t, &r);
    r.orig_rax = 0;
    r.eflags &= ~(uint64_t)(RFLAGS_TF | RFLAGS_RF);
    h = mix(h, &r, sizeof r);
    if (t->fpu) h = mix(h, t->fpu, 512);    /* the legacy FXSAVE part: x87 and SSE */

    struct mm *mm = t->mm;
    if (!mm) return h;
    mutex_lock(&mm->lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (!(v->prot & PROT_WRITE) || (v->flags & VM_MAYSHARE)) continue;
        for (uint64_t va = v->start; va < v->end; va += PAGE_SIZE) {
            paddr_t pa = pt_translate(mm->root, va);
            if (pa == (paddr_t)-1) continue;        /* never touched: still zero */
            /* A page of zeros counts as never touched: a debugger that
             * merely reads a variable (PEEKDATA) maps its page in, and
             * that must not make the moment a different one. */
            const uint64_t *w = phys_to_virt(pa & ~(paddr_t)(PAGE_SIZE - 1));
            size_t i = 0;
            while (i < PAGE_SIZE / 8 && !w[i]) i++;
            if (i == PAGE_SIZE / 8) continue;
            h = mix(h, &va, sizeof va);
            h = mix(h, w, PAGE_SIZE);
        }
    }
    mutex_unlock(&mm->lock);
    return h;
}

/* ---- the tracer side ---- */

/* The traced child `pid` of the caller, stopped (and not yet resumed)
 * unless any_state. */
static int find_tracee(int pid, bool any_state, struct task **out)
{
    struct task *me = current->group->leader;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    struct task *c = task_by_tid(pid);
    int r = -ESRCH;
    if (c && c->group && c->group->leader == c && c->parent == me && c->group->ptraced &&
        (any_state || (c->group->pt_stopped && c->group->pt_resume < 0))) {
        *out = get_task(c);
        r = 0;
    }
    spin_unlock_irqrestore(&tasklist_lock, fl);
    return r;
}

static int resume(struct tgroup *g, struct task *st, int64_t req, uint64_t data)
{
    if (data > NSIG) return -EIO;
    if (req == PTRACE_SINGLESTEP) st->uregs->rflags |= RFLAGS_TF;
    else st->uregs->rflags &= ~(uint64_t)RFLAGS_TF;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    if (req == PTRACE_DETACH) {
        g->ptraced = false;
        g->dr7 = 0;
    }
    g->pt_resume = (int)data;
    g->pt_unreported = false;
    spin_unlock_irqrestore(&tasklist_lock, fl);
    wake_up_state(st, WAKE_STOPPED);
    return 0;
}

int64_t sys_ptrace(int64_t req, int64_t pid, uint64_t addr, uint64_t data)
{
    if (req == PTRACE_TRACEME) {
        /* Landlock: a tracer in a domain traces only what is in it */
        uint64_t lf = spin_lock_irqsave(&tasklist_lock);
        struct task *tracer = get_task(current->parent);
        spin_unlock_irqrestore(&tasklist_lock, lf);
        bool scoped = !tracer || landlock_may_ptrace(tracer, current);
        put_task(tracer);
        if (!scoped) return -EPERM;
        struct tgroup *g = current->group;
        uint64_t fl = spin_lock_irqsave(&tasklist_lock);
        int r = g->ptraced || !current->parent ? -EPERM : 0;
        if (!r) g->ptraced = true;
        spin_unlock_irqrestore(&tasklist_lock, fl);
        return r;
    }

    struct task *c;
    int r = find_tracee((int)pid, req == PTRACE_KILL, &c);
    if (r) return r;
    struct tgroup *g = c->group;
    struct task *st = g->pt_stopped;    /* stays: only we resume it */
    int64_t ret = 0;
    /* Stopped, it may still be leaving its CPU on another one; its FS and
     * GS bases (which user code may set itself, FSGSBASE) are read back
     * from the CPU on the way out.  Registers are read and set after that. */
    if (st) while (__atomic_load_n(&st->on_cpu, __ATOMIC_ACQUIRE)) cpu_relax();
    switch (req) {
    case PTRACE_KILL:
        send_signal_group(c, SIGKILL, NULL);
        break;
    case PTRACE_PEEKTEXT:
    case PTRACE_PEEKDATA: {
        uint64_t w;
        if (mm_read_remote(st->mm, addr, &w, 8) != 8) ret = -EIO;
        else if (copy_to_user((void *)data, &w, 8)) ret = -EFAULT;
        break;
    }
    case PTRACE_POKETEXT:
    case PTRACE_POKEDATA:
        if (mm_write_remote(st->mm, addr, &data, 8, true) != 8) ret = -EIO;
        break;
    case PTRACE_PEEKUSER: {
        uint64_t w;
        ret = peek_user(st, addr, &w);
        if (!ret && copy_to_user((void *)data, &w, 8)) ret = -EFAULT;
        break;
    }
    case PTRACE_POKEUSER:
        ret = poke_user(st, addr, data);
        break;
    case PTRACE_GETREGS: {
        struct user_regs r2;
        get_regs(st, &r2);
        if (copy_to_user((void *)data, &r2, sizeof r2)) ret = -EFAULT;
        break;
    }
    case PTRACE_SETREGS: {
        struct user_regs r2;
        if (copy_from_user(&r2, (const void *)data, sizeof r2)) ret = -EFAULT;
        else ret = set_regs(st, &r2);
        break;
    }
    case PTRACE_GETSIGINFO:
        if (copy_to_user((void *)data, &g->pt_info, sizeof g->pt_info)) ret = -EFAULT;
        break;
    case PTRACE_SETOPTIONS:
        ret = data ? -EINVAL : 0;           /* no options yet */
        break;
    case PTRACE_GETEVENTMSG: {
        uint64_t z = 0;
        if (copy_to_user((void *)data, &z, 8)) ret = -EFAULT;
        break;
    }
    case PTRACE_CONT:
    case PTRACE_SINGLESTEP:
    case PTRACE_DETACH:
        ret = resume(g, st, req, data);
        break;
    case PTRACE_DITTO_STATE: {
        struct drr_state s = { 0 };
        if (addr != DRR_STATE_NOHASH) s.hash = state_hash(st);
        rr_debug_where(st, &s.event, &s.tid);
        if (copy_to_user((void *)data, &s, sizeof s)) ret = -EFAULT;
        break;
    }
    case PTRACE_DITTO_ECHO:
        ret = rr_debug_echo(st, data);
        break;
    case PTRACE_DITTO_STOPAT:
        ret = rr_debug_stop_at(st, data);
        break;
    case PTRACE_DITTO_WATCH:
        ret = rr_debug_watch(st, addr, data);
        break;
    default:
        ret = -EIO;
        break;
    }
    put_task(c);
    return ret;
}
