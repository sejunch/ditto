/*
 * seccomp.c: Linux's secure computing mode.
 *
 * Sandboxes (Firefox's and Chromium's content processes, bubblewrap,
 * pacman's downloader, Flatpak) describe the system calls a process may
 * make as classic BPF programs.  This is Linux's interface and behaviour,
 * checked the same way:
 *
 *   - Strict mode (1): only read, write, exit and (rt_)sigreturn; any other
 *     call kills the thread with SIGKILL.
 *   - Filter mode (2): every filter of the thread's chain runs over a
 *     struct seccomp_data; the action of highest precedence wins (kill the
 *     process, kill the thread, trap with SIGSYS, fail with an errno,
 *     trace, log, allow), the newest filter winning ties.
 *   - A program is checked before it is accepted: the instructions seccomp
 *     allows, no jump past the end, a return at the end, no division or
 *     shift by an impossible constant, and no scratch memory read before
 *     every path to it has written it.
 *   - Installing a filter needs no_new_privs or CAP_SYS_ADMIN; filters are
 *     never removed; children inherit them and execve keeps them.
 *   - SECCOMP_FILTER_FLAG_TSYNC puts the new chain on every thread of the
 *     process, or fails naming a thread whose chain is not an ancestor.
 *
 * A trapped call is not made: the registers say the system call number in
 * RAX again (as Linux's syscall_rollback leaves them), and SIGSYS carries
 * si_code SYS_SECCOMP with the call's address, number and architecture,
 * so a handler can emulate the call and return its result in RAX.
 *
 * SECCOMP_RET_TRACE without a tracer that asked for seccomp stops (Ditto's
 * ptrace has no such option) fails the call with ENOSYS, as Linux does.
 * User notification (SECCOMP_RET_USER_NOTIF, SECCOMP_FILTER_FLAG_NEW_LISTENER)
 * is not offered: the flag is refused and GET_ACTION_AVAIL says so, which
 * is what a kernel without it answers, and libraries fall back.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/seccomp.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/syscall.h>
#include <kernel/task.h>
#include <kernel/uaccess.h>
#include <kernel/userns.h>
#include <arch/trap.h>
#include <lib/string.h>

/* ---- Linux's ABI ---- */

#define SECCOMP_SET_MODE_STRICT  0
#define SECCOMP_SET_MODE_FILTER  1
#define SECCOMP_GET_ACTION_AVAIL 2
#define SECCOMP_GET_NOTIF_SIZES  3

#define SECCOMP_FILTER_FLAG_TSYNC        (1u << 0)
#define SECCOMP_FILTER_FLAG_LOG          (1u << 1)
#define SECCOMP_FILTER_FLAG_SPEC_ALLOW   (1u << 2)
#define SECCOMP_FILTER_FLAG_NEW_LISTENER (1u << 3)
#define SECCOMP_FILTER_FLAG_TSYNC_ESRCH  (1u << 4)

#define SECCOMP_RET_KILL_PROCESS 0x80000000u
#define SECCOMP_RET_KILL_THREAD  0x00000000u
#define SECCOMP_RET_TRAP         0x00030000u
#define SECCOMP_RET_ERRNO        0x00050000u
#define SECCOMP_RET_USER_NOTIF   0x7fc00000u
#define SECCOMP_RET_TRACE        0x7ff00000u
#define SECCOMP_RET_LOG          0x7ffc0000u
#define SECCOMP_RET_ALLOW        0x7fff0000u
#define SECCOMP_RET_ACTION_FULL  0xffff0000u
#define SECCOMP_RET_DATA         0x0000ffffu

#define SYS_SECCOMP 1                   /* SIGSYS si_code */
#define MAX_ERRNO 4095

struct seccomp_data {
    int32_t nr;
    uint32_t arch;
    uint64_t instruction_pointer;
    uint64_t args[6];
};
_Static_assert(sizeof(struct seccomp_data) == 64, "seccomp_data is 64 bytes");

struct sock_filter { uint16_t code; uint8_t jt, jf; uint32_t k; };
struct sock_fprog { uint16_t len; uint16_t pad[3]; uint64_t filter; };

/* classic BPF */
#define BPF_CLASS(c) ((c) & 0x07)
#define BPF_LD   0x00
#define BPF_LDX  0x01
#define BPF_ST   0x02
#define BPF_STX  0x03
#define BPF_ALU  0x04
#define BPF_JMP  0x05
#define BPF_RET  0x06
#define BPF_MISC 0x07
#define BPF_W    0x00
#define BPF_IMM  0x00
#define BPF_ABS  0x20
#define BPF_MEM  0x60
#define BPF_LEN  0x80
#define BPF_ADD  0x00
#define BPF_SUB  0x10
#define BPF_MUL  0x20
#define BPF_DIV  0x30
#define BPF_OR   0x40
#define BPF_AND  0x50
#define BPF_LSH  0x60
#define BPF_RSH  0x70
#define BPF_NEG  0x80
#define BPF_MOD  0x90
#define BPF_XOR  0xa0
#define BPF_JA   0x00
#define BPF_JEQ  0x10
#define BPF_JGT  0x20
#define BPF_JGE  0x30
#define BPF_JSET 0x40
#define BPF_K    0x00
#define BPF_X    0x08
#define BPF_A    0x10
#define BPF_TAX  0x00
#define BPF_TXA  0x80
#define BPF_MEMWORDS 16
#define BPF_MAXINSNS 4096
#define MAX_INSNS_PER_PATH 32768        /* all filters of a chain together (Linux) */

struct seccomp_filter {
    int refs;
    struct seccomp_filter *prev;    /* older filter; each holds a reference to it */
    bool log;                       /* SECCOMP_FILTER_FLAG_LOG */
    uint16_t len;
    struct sock_filter insns[];
};

/* ---- filters' lifetime ---- */

static struct seccomp_filter *filter_get(struct seccomp_filter *f)
{
    if (f) __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
    return f;
}

static void filter_put(struct seccomp_filter *f)
{
    while (f && __atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        struct seccomp_filter *prev = f->prev;
        kfree(f);
        f = prev;
    }
}

void seccomp_fork(struct task *child, struct task *parent)
{
    child->seccomp_mode = parent->seccomp_mode;
    child->seccomp_filter = filter_get(parent->seccomp_filter);
    child->no_new_privs = parent->no_new_privs;
}

void seccomp_release(struct task *t)
{
    filter_put(t->seccomp_filter);
    t->seccomp_filter = NULL;
}

int seccomp_filter_count(struct task *t)
{
    int n = 0;
    for (struct seccomp_filter *f = t->seccomp_filter; f; f = f->prev) n++;
    return n;
}

/* ---- checking a program (Linux's bpf_check_classic and seccomp_check_filter) ---- */

static int check_filter(struct sock_filter *p, unsigned len)
{
    if (len == 0 || len > BPF_MAXINSNS) return -EINVAL;
    for (unsigned pc = 0; pc < len; pc++) {
        struct sock_filter *in = &p[pc];
        uint16_t code = in->code;
        uint32_t k = in->k;
        switch (code) {
        case BPF_LD | BPF_W | BPF_ABS:
            /* whole, aligned words of seccomp_data only */
            if ((k & 3) || k >= sizeof(struct seccomp_data)) return -EINVAL;
            break;
        case BPF_LD | BPF_W | BPF_LEN:
        case BPF_LDX | BPF_W | BPF_LEN:
        case BPF_LD | BPF_IMM:
        case BPF_LDX | BPF_IMM:
        case BPF_MISC | BPF_TAX:
        case BPF_MISC | BPF_TXA:
        case BPF_RET | BPF_K:
        case BPF_RET | BPF_A:
        case BPF_ALU | BPF_ADD | BPF_K: case BPF_ALU | BPF_ADD | BPF_X:
        case BPF_ALU | BPF_SUB | BPF_K: case BPF_ALU | BPF_SUB | BPF_X:
        case BPF_ALU | BPF_MUL | BPF_K: case BPF_ALU | BPF_MUL | BPF_X:
        case BPF_ALU | BPF_DIV | BPF_X: case BPF_ALU | BPF_MOD | BPF_X:
        case BPF_ALU | BPF_AND | BPF_K: case BPF_ALU | BPF_AND | BPF_X:
        case BPF_ALU | BPF_OR | BPF_K: case BPF_ALU | BPF_OR | BPF_X:
        case BPF_ALU | BPF_XOR | BPF_K: case BPF_ALU | BPF_XOR | BPF_X:
        case BPF_ALU | BPF_LSH | BPF_X: case BPF_ALU | BPF_RSH | BPF_X:
        case BPF_ALU | BPF_NEG:
            break;
        case BPF_ALU | BPF_DIV | BPF_K:
        case BPF_ALU | BPF_MOD | BPF_K:
            if (k == 0) return -EINVAL;
            break;
        case BPF_ALU | BPF_LSH | BPF_K:
        case BPF_ALU | BPF_RSH | BPF_K:
            if (k >= 32) return -EINVAL;
            break;
        case BPF_LD | BPF_MEM:
        case BPF_LDX | BPF_MEM:
        case BPF_ST:
        case BPF_STX:
            if (k >= BPF_MEMWORDS) return -EINVAL;
            break;
        case BPF_JMP | BPF_JA:
            if (k >= len - pc - 1) return -EINVAL;
            break;
        case BPF_JMP | BPF_JEQ | BPF_K: case BPF_JMP | BPF_JEQ | BPF_X:
        case BPF_JMP | BPF_JGE | BPF_K: case BPF_JMP | BPF_JGE | BPF_X:
        case BPF_JMP | BPF_JGT | BPF_K: case BPF_JMP | BPF_JGT | BPF_X:
        case BPF_JMP | BPF_JSET | BPF_K: case BPF_JMP | BPF_JSET | BPF_X:
            if (pc + in->jt + 1 >= len || pc + in->jf + 1 >= len) return -EINVAL;
            break;
        default:
            return -EINVAL;
        }
    }
    if (BPF_CLASS(p[len - 1].code) != BPF_RET) return -EINVAL;

    /* Scratch memory: every path to a load must have stored that word.
     * Jumps only go forward, so one pass carries what is known along. */
    uint16_t *masks = kmalloc(len * sizeof *masks);
    if (!masks) return -ENOMEM;
    memset(masks, 0xff, len * sizeof *masks);
    uint16_t valid = 0;
    int r = 0;
    for (unsigned pc = 0; pc < len; pc++) {
        struct sock_filter *in = &p[pc];
        valid &= masks[pc];
        switch (in->code) {
        case BPF_ST:
        case BPF_STX:
            valid |= (uint16_t)(1u << in->k);
            break;
        case BPF_LD | BPF_MEM:
        case BPF_LDX | BPF_MEM:
            if (!(valid & (1u << in->k))) { r = -EINVAL; goto out; }
            break;
        case BPF_JMP | BPF_JA:
            masks[pc + 1 + in->k] &= valid;
            valid = 0xffff;
            break;
        case BPF_RET | BPF_K:
        case BPF_RET | BPF_A:
            valid = 0xffff;         /* what follows is reached by jumps only */
            break;
        default:
            if (BPF_CLASS(in->code) == BPF_JMP) {
                masks[pc + 1 + in->jt] &= valid;
                masks[pc + 1 + in->jf] &= valid;
                valid = 0xffff;
            }
        }
    }
out:
    kfree(masks);
    return r;
}

/* ---- running one ---- */

static uint32_t run_filter(const struct seccomp_filter *flt, const struct seccomp_data *sd)
{
    const struct sock_filter *p = flt->insns;
    uint32_t A = 0, X = 0, M[BPF_MEMWORDS];
    memset(M, 0, sizeof M);
    for (unsigned pc = 0; pc < flt->len; pc++) {
        const struct sock_filter *in = &p[pc];
        uint32_t k = in->k;
        switch (in->code) {
        case BPF_LD | BPF_W | BPF_ABS: {
            uint32_t w;
            memcpy(&w, (const uint8_t *)sd + k, 4);
            A = w;
            break;
        }
        case BPF_LD | BPF_W | BPF_LEN: A = sizeof *sd; break;
        case BPF_LDX | BPF_W | BPF_LEN: X = sizeof *sd; break;
        case BPF_LD | BPF_IMM: A = k; break;
        case BPF_LDX | BPF_IMM: X = k; break;
        case BPF_LD | BPF_MEM: A = M[k]; break;
        case BPF_LDX | BPF_MEM: X = M[k]; break;
        case BPF_ST: M[k] = A; break;
        case BPF_STX: M[k] = X; break;
        case BPF_MISC | BPF_TAX: X = A; break;
        case BPF_MISC | BPF_TXA: A = X; break;
        case BPF_ALU | BPF_ADD | BPF_K: A += k; break;
        case BPF_ALU | BPF_ADD | BPF_X: A += X; break;
        case BPF_ALU | BPF_SUB | BPF_K: A -= k; break;
        case BPF_ALU | BPF_SUB | BPF_X: A -= X; break;
        case BPF_ALU | BPF_MUL | BPF_K: A *= k; break;
        case BPF_ALU | BPF_MUL | BPF_X: A *= X; break;
        case BPF_ALU | BPF_DIV | BPF_K: A /= k; break;
        case BPF_ALU | BPF_MOD | BPF_K: A %= k; break;
        case BPF_ALU | BPF_DIV | BPF_X: if (!X) return 0; A /= X; break;     /* as Linux: returns 0 */
        case BPF_ALU | BPF_MOD | BPF_X: if (!X) return 0; A %= X; break;
        case BPF_ALU | BPF_AND | BPF_K: A &= k; break;
        case BPF_ALU | BPF_AND | BPF_X: A &= X; break;
        case BPF_ALU | BPF_OR | BPF_K: A |= k; break;
        case BPF_ALU | BPF_OR | BPF_X: A |= X; break;
        case BPF_ALU | BPF_XOR | BPF_K: A ^= k; break;
        case BPF_ALU | BPF_XOR | BPF_X: A ^= X; break;
        case BPF_ALU | BPF_LSH | BPF_K: A <<= k; break;
        case BPF_ALU | BPF_RSH | BPF_K: A >>= k; break;
        /* a shift by 32 or more gives 0 (eBPF's 32-bit shifts do the same on x86) */
        case BPF_ALU | BPF_LSH | BPF_X: A = X < 32 ? A << X : 0; break;
        case BPF_ALU | BPF_RSH | BPF_X: A = X < 32 ? A >> X : 0; break;
        case BPF_ALU | BPF_NEG: A = -A; break;
        case BPF_JMP | BPF_JA: pc += k; break;
        case BPF_JMP | BPF_JEQ | BPF_K: pc += A == k ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JEQ | BPF_X: pc += A == X ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JGT | BPF_K: pc += A > k ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JGT | BPF_X: pc += A > X ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JGE | BPF_K: pc += A >= k ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JGE | BPF_X: pc += A >= X ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JSET | BPF_K: pc += (A & k) ? in->jt : in->jf; break;
        case BPF_JMP | BPF_JSET | BPF_X: pc += (A & X) ? in->jt : in->jf; break;
        case BPF_RET | BPF_K: return k;
        case BPF_RET | BPF_A: return A;
        default: return SECCOMP_RET_KILL_PROCESS;     /* checked away; never reached */
        }
    }
    return SECCOMP_RET_KILL_PROCESS;
}

/* Every filter of the chain; the most restrictive action wins, the newest
 * filter on a tie.  *log: the deciding filter asked for logging. */
static uint32_t run_chain(struct task *t, const struct seccomp_data *sd, bool *log)
{
    uint32_t ret = SECCOMP_RET_ALLOW;
    *log = false;
    for (struct seccomp_filter *f = t->seccomp_filter; f; f = f->prev) {
        uint32_t cur = run_filter(f, sd);
        if ((int32_t)(cur & SECCOMP_RET_ACTION_FULL) < (int32_t)(ret & SECCOMP_RET_ACTION_FULL)) {
            ret = cur;
            *log = f->log;
        }
    }
    return ret;
}

/* ---- at each system call ---- */

static bool strict_allowed(uint64_t nr, bool ia32)
{
    if (ia32) return nr == 3 || nr == 4 || nr == 1 || nr == 119 || nr == 173;
    return nr == SYS_read || nr == SYS_write || nr == SYS_exit || nr == SYS_rt_sigreturn;
}

static __noreturn void kill_for(uint32_t action)
{
    struct task *t = current;
    if (action == SECCOMP_RET_KILL_THREAD && __atomic_load_n(&t->group->nr_threads, __ATOMIC_RELAXED) > 1)
        do_exit(SIGSYS);
    /* the whole process, as if SIGSYS's default action had run */
    do_group_exit(SIGSYS | WCOREFLAG);
}

static void log_action(const char *what, uint64_t nr, uint32_t arch, uint64_t ip)
{
    struct task *t = current;
    printk("seccomp: %s pid %d (%s) syscall %lu arch %#x ip %#lx\n", what, t->tgid, t->name,
           nr, arch, ip);
}

bool seccomp_syscall_enter(struct trap_frame *f, uint64_t nr, const uint64_t a[6], bool ia32,
                           int64_t *ret)
{
    struct task *t = current;
    if (t->seccomp_mode == SECCOMP_MODE_STRICT) {
        if (strict_allowed(nr, ia32)) return false;
        log_action("strict mode killed", nr, ia32 ? AUDIT_ARCH_I386 : AUDIT_ARCH_X86_64, f->rip);
        do_exit(SIGKILL);
    }
    struct seccomp_data sd;
    sd.nr = (int32_t)nr;
    sd.arch = ia32 ? AUDIT_ARCH_I386 : AUDIT_ARCH_X86_64;
    sd.instruction_pointer = f->rip;
    for (int i = 0; i < 6; i++) sd.args[i] = a[i];
    bool log;
    uint32_t r = run_chain(t, &sd, &log);
    uint32_t data = r & SECCOMP_RET_DATA;
    switch (r & SECCOMP_RET_ACTION_FULL) {
    case SECCOMP_RET_ALLOW:
        return false;
    case SECCOMP_RET_LOG:
        log_action("logged", nr, sd.arch, sd.instruction_pointer);
        return false;
    case SECCOMP_RET_ERRNO:
        if (log) log_action("errno", nr, sd.arch, sd.instruction_pointer);
        *ret = -(int64_t)(data > MAX_ERRNO ? MAX_ERRNO : data);
        f->error = (uint64_t)-2;            /* not restarted */
        return true;
    case SECCOMP_RET_TRAP: {
        if (log) log_action("trapped", nr, sd.arch, sd.instruction_pointer);
        struct ksiginfo info;
        memset(&info, 0, sizeof info);
        info.si_signo = SIGSYS;
        info.si_code = SYS_SECCOMP;
        info.si_errno = (int32_t)data;
        /* the address of the instruction after the call, as Linux gives it */
        info.sys.call_addr = f->rip;
        info.sys.syscall = (int32_t)nr;
        info.sys.arch = sd.arch;
        force_sig_info(&info);
        *ret = (int64_t)nr;                 /* RAX as at entry: the handler sees the number */
        f->error = (uint64_t)-2;
        return true;
    }
    case SECCOMP_RET_TRACE:
        /* No tracer has asked for seccomp stops (Ditto's ptrace offers no
         * PTRACE_O_TRACESECCOMP): the call fails, as on Linux. */
        *ret = -ENOSYS;
        f->error = (uint64_t)-2;
        return true;
    case SECCOMP_RET_USER_NOTIF:
        /* No listener can exist (NEW_LISTENER is refused): ENOSYS, as Linux. */
        *ret = -ENOSYS;
        f->error = (uint64_t)-2;
        return true;
    case SECCOMP_RET_KILL_THREAD:
    case SECCOMP_RET_KILL_PROCESS:
    default:
        log_action("killed", nr, sd.arch, sd.instruction_pointer);
        kill_for(r & SECCOMP_RET_ACTION_FULL);
    }
}

/* ---- installing ---- */

static int set_strict(void)
{
    struct task *t = current;
    if (t->seccomp_mode && t->seccomp_mode != SECCOMP_MODE_STRICT) return -EINVAL;
    t->seccomp_mode = SECCOMP_MODE_STRICT;
    return 0;
}

/* Is `anc` the chain `f` or one of its older parts? */
static bool chain_has(struct seccomp_filter *f, struct seccomp_filter *anc)
{
    if (!anc) return true;
    for (; f; f = f->prev) if (f == anc) return true;
    return false;
}

static int set_filter(uint32_t flags, const void *uprog)
{
    struct task *t = current;
    const uint32_t known = SECCOMP_FILTER_FLAG_TSYNC | SECCOMP_FILTER_FLAG_LOG |
                           SECCOMP_FILTER_FLAG_SPEC_ALLOW | SECCOMP_FILTER_FLAG_TSYNC_ESRCH;
    if (flags & ~known) return -EINVAL;

    struct sock_fprog fp;
    if (copy_from_user(&fp, uprog, sizeof fp)) return -EFAULT;
    if (fp.len == 0 || fp.len > BPF_MAXINSNS) return -EINVAL;
    /* A filter could make a set-user-id program misbehave: only a thread
     * that cannot gain privileges, or that already has them, may set one. */
    if (!t->no_new_privs && !ns_capable(current_user_ns(), CAP_SYS_ADMIN)) return -EACCES;

    struct seccomp_filter *nf = kmalloc(sizeof *nf + fp.len * sizeof(struct sock_filter));
    if (!nf) return -ENOMEM;
    if (copy_from_user(nf->insns, (const void *)fp.filter, fp.len * sizeof(struct sock_filter))) {
        kfree(nf);
        return -EFAULT;
    }
    nf->len = fp.len;
    int r = check_filter(nf->insns, fp.len);
    if (r) { kfree(nf); return r; }
    nf->refs = 1;
    nf->log = flags & SECCOMP_FILTER_FLAG_LOG;

    if (t->seccomp_mode && t->seccomp_mode != SECCOMP_MODE_FILTER) { kfree(nf); return -EINVAL; }
    /* the whole chain stays within Linux's limit */
    unsigned total = fp.len;
    for (struct seccomp_filter *w = t->seccomp_filter; w; w = w->prev) total += w->len + 4;
    if (total > MAX_INSNS_PER_PATH) { kfree(nf); return -ENOMEM; }

    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    if (flags & SECCOMP_FILTER_FLAG_TSYNC) {
        /* Every other thread must be one the new chain can replace. */
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &t->group->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            if (th == t || th->state == TASK_DEAD || th->state == TASK_ZOMBIE) continue;
            if (th->seccomp_mode == SECCOMP_MODE_DISABLED ||
                (th->seccomp_mode == SECCOMP_MODE_FILTER && chain_has(t->seccomp_filter, th->seccomp_filter)))
                continue;
            spin_unlock_irqrestore(&tasklist_lock, fl);
            kfree(nf);
            return (flags & SECCOMP_FILTER_FLAG_TSYNC_ESRCH) ? -ESRCH : th->tid;
        }
    }
    nf->prev = t->seccomp_filter;           /* takes over our reference */
    t->seccomp_filter = nf;
    t->seccomp_mode = SECCOMP_MODE_FILTER;
    if (flags & SECCOMP_FILTER_FLAG_TSYNC) {
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &t->group->threads) {
            struct task *th = deck_entry(pos, struct task, thread_node);
            if (th == t || th->state == TASK_DEAD || th->state == TASK_ZOMBIE) continue;
            struct seccomp_filter *old = th->seccomp_filter;
            th->seccomp_filter = filter_get(nf);
            th->seccomp_mode = SECCOMP_MODE_FILTER;
            if (t->no_new_privs) th->no_new_privs = true;
            filter_put(old);
        }
    }
    spin_unlock_irqrestore(&tasklist_lock, fl);
    return 0;
}

static int action_avail(const uint32_t *uaction)
{
    uint32_t a;
    if (copy_from_user(&a, uaction, sizeof a)) return -EFAULT;
    switch (a) {
    case SECCOMP_RET_KILL_PROCESS:
    case SECCOMP_RET_KILL_THREAD:
    case SECCOMP_RET_TRAP:
    case SECCOMP_RET_ERRNO:
    case SECCOMP_RET_TRACE:
    case SECCOMP_RET_LOG:
    case SECCOMP_RET_ALLOW:
        return 0;
    default:
        return -EOPNOTSUPP;
    }
}

int64_t sys_seccomp(uint32_t op, uint32_t flags, void *uargs)
{
    switch (op) {
    case SECCOMP_SET_MODE_STRICT:
        if (flags || uargs) return -EINVAL;
        return set_strict();
    case SECCOMP_SET_MODE_FILTER:
        return set_filter(flags, uargs);
    case SECCOMP_GET_ACTION_AVAIL:
        if (flags) return -EINVAL;
        return action_avail(uargs);
    case SECCOMP_GET_NOTIF_SIZES: {
        if (flags) return -EINVAL;
        /* struct seccomp_notif, seccomp_notif_resp, seccomp_data */
        uint16_t sizes[3] = { 80, 24, 64 };
        return copy_to_user(uargs, sizes, sizeof sizes) ? -EFAULT : 0;
    }
    default:
        return -EINVAL;
    }
}

int64_t seccomp_prctl_set(uint64_t mode, uint64_t filter)
{
    switch (mode) {
    case SECCOMP_MODE_STRICT:
        if (filter) return -EINVAL;
        return set_strict();
    case SECCOMP_MODE_FILTER:
        return set_filter(0, (const void *)filter);
    default:
        return -EINVAL;
    }
}

int64_t seccomp_prctl_get(void)
{
    return current->seccomp_mode;
}
