/*
 * debug.c: the rewind debugger (ditto-rr debug).
 *
 * A recording replays the same way every time, so a debugger can go
 * backwards by replaying again: to reach an earlier moment it starts a
 * fresh replay and runs it forward to that moment.  A moment is named
 * exactly by three things the kernel gives us (PTRACE_DITTO_STATE): how
 * many events the replay has gone through, the instruction pointer, and a
 * hash of the stopped thread's registers and all of the program's writable
 * memory.  Between two events execution is deterministic, so the same
 * (event, rip, hash) is the same moment in every replay.
 *
 *   reverse-continue  replays from the start to here, noting every
 *                     breakpoint hit, watched change and signal on the way,
 *                     then goes to the last one.
 *   reverse-step(i)   finds a nearby earlier anchor (the last time the
 *                     program was at this instruction since the last event,
 *                     or the event itself), single-steps from it to here
 *                     while noting each instruction, and picks the answer
 *                     from that list: the instruction before, or the start
 *                     of the previous source line.
 *
 * Going to a moment: start a replay, ask the kernel to stop at its event
 * (PTRACE_DITTO_STOPAT), then stop at its rip until the hash matches.
 *
 * There are no checkpoints yet, so every backward command replays from the
 * start: fine for programs that replay in seconds.
 *
 * SPDX-License-Identifier: MIT
 */
#include "syms.h"
#include "tool.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_BP     32
#define MAX_ADDRS  4            /* code addresses of one breakpoint */
#define MAX_SITES  (MAX_BP * MAX_ADDRS + 1)
#define MAX_STEPS  2000000      /* single steps in one go, forward or back */
#define PIE_BASE   0x555555554000ull

#ifndef TRAP_HWBKPT
#define TRAP_HWBKPT 4
#endif

enum bp_kind { BP_CODE, BP_WATCH };

struct bp {
    bool used;
    int id;
    enum bp_kind kind;
    uint64_t addr[MAX_ADDRS];   /* code: where; watch: addr[0] */
    int naddr;
    unsigned len;               /* watch: 1, 2, 4 or 8 bytes */
    char what[128];             /* as the user wrote it */
    uint64_t hits;
    uint64_t value;             /* watch: value last seen in this replay */
};

/* A moment of the replay.  end: after the program finished. */
struct pos {
    uint64_t event, rip, hash;
    uint32_t tid;
    bool end;
};

enum why { W_STEP, W_BREAK, W_TEMP, W_WATCH, W_EVENT, W_SIGNAL, W_EXIT, W_FAIL };

struct stop {
    enum why why;
    int bp;                     /* index in D.bps */
    int sig;
    bool changed;               /* watch: the value changed */
    uint64_t old, new;
    uint64_t addr;
};

struct site {
    uint64_t addr;
    uint8_t orig;
};

/* One instruction of a single-stepped stretch. */
enum { K_NONE, K_CALL, K_RET };
struct sstep {
    uint64_t rip, rsp;
    uint8_t kind;               /* what this instruction did */
};

struct steps {
    struct sstep *v;
    size_t n, cap;
};

static struct {
    struct trace tr;
    const char *file;
    struct program prog;
    size_t *ev_off;             /* event index -> offset in the trace */

    pid_t pid;
    bool alive;
    int status;                 /* wait status once it ended */
    struct user_regs_struct regs;
    struct drr_state st;        /* without the hash */
    uint64_t start_event;       /* events at the exec stop */
    uint64_t hw;                /* furthest event reached: output shown up to it */
    int pending_sig;            /* a real signal to pass on at the next resume */
    uint64_t replays;
    int threads;                /* threads (and processes) in the recording */

    struct bp bps[MAX_BP];
    int next_id;
    bool armed;                 /* user breakpoints and watchpoints active */
    bool temp_on;
    uint64_t temp;              /* a temporary code breakpoint */
    struct site sites[MAX_SITES];
    int nsites;
} D;

/* ---- talking to the replay ---- */

static long pt(int req, uint64_t addr, uint64_t data)
{
    return ptrace(req, D.pid, (void *)addr, (void *)data);
}

static bool peek(uint64_t addr, uint64_t *out)
{
    errno = 0;
    long v = pt(PTRACE_PEEKDATA, addr, 0);
    if (errno) return false;
    *out = (uint64_t)v;
    return true;
}

static bool read_mem(uint64_t addr, void *buf, size_t len)
{
    uint8_t *b = buf;
    while (len) {
        uint64_t base = addr & ~7ull, w;
        if (!peek(base, &w)) return false;
        size_t off = addr - base, n = 8 - off < len ? 8 - off : len;
        memcpy(b, (uint8_t *)&w + off, n);
        b += n; addr += n; len -= n;
    }
    return true;
}

static void get_regs(void)
{
    pt(PTRACE_GETREGS, 0, (uint64_t)&D.regs);
}

static void set_regs(void)
{
    pt(PTRACE_SETREGS, 0, (uint64_t)&D.regs);
}

static void refresh(void)
{
    get_regs();
    memset(&D.st, 0, sizeof D.st);
    pt(PTRACE_DITTO_STATE, DRR_STATE_NOHASH, (uint64_t)&D.st);
    if (D.st.event > D.hw) D.hw = D.st.event;
}

static uint64_t hash_now(void)
{
    struct drr_state s = { 0 };
    pt(PTRACE_DITTO_STATE, 0, (uint64_t)&s);
    return s.hash;
}

static void here(struct pos *p)
{
    memset(p, 0, sizeof *p);
    if (!D.alive) { p->end = true; return; }
    p->event = D.st.event;
    p->rip = D.regs.rip;
    p->tid = D.st.tid;
    p->hash = hash_now();
}

static bool at(const struct pos *p)
{
    if (p->end) return !D.alive;
    return D.alive && D.st.event == p->event && D.regs.rip == p->rip && D.st.tid == p->tid &&
           hash_now() == p->hash;
}

/* ---- code breakpoints: int3 bytes ("sites") ---- */

static int site_find(uint64_t addr)
{
    for (int i = 0; i < D.nsites; i++)
        if (D.sites[i].addr == addr) return i;
    return -1;
}

static bool site_put(uint64_t addr)
{
    if (site_find(addr) >= 0) return true;
    uint64_t base = addr & ~7ull, w;
    if (D.nsites == MAX_SITES || !peek(base, &w)) return false;
    int sh = (int)(addr - base) * 8;
    D.sites[D.nsites].addr = addr;
    D.sites[D.nsites].orig = (uint8_t)(w >> sh);
    w = (w & ~(0xffull << sh)) | (0xccull << sh);
    if (pt(PTRACE_POKEDATA, base, w) < 0) return false;
    D.nsites++;
    return true;
}

static void site_take(int i)
{
    uint64_t addr = D.sites[i].addr, base = addr & ~7ull, w;
    if (D.alive && peek(base, &w)) {
        int sh = (int)(addr - base) * 8;
        w = (w & ~(0xffull << sh)) | ((uint64_t)D.sites[i].orig << sh);
        pt(PTRACE_POKEDATA, base, w);
    }
    D.sites[i] = D.sites[--D.nsites];
}

static bool wanted(uint64_t addr)
{
    if (D.temp_on && D.temp == addr) return true;
    if (!D.armed) return false;
    for (int i = 0; i < MAX_BP; i++) {
        const struct bp *b = &D.bps[i];
        if (b->used && b->kind == BP_CODE)
            for (int k = 0; k < b->naddr; k++)
                if (b->addr[k] == addr) return true;
    }
    return false;
}

/* Put in exactly the int3s wanted now, except at skip (the instruction
 * about to run). */
static void sync_sites(uint64_t skip)
{
    for (int i = D.nsites - 1; i >= 0; i--)
        if (!wanted(D.sites[i].addr) || D.sites[i].addr == skip) site_take(i);
    if (D.temp_on && D.temp != skip) site_put(D.temp);
    if (!D.armed) return;
    for (int i = 0; i < MAX_BP; i++) {
        const struct bp *b = &D.bps[i];
        if (b->used && b->kind == BP_CODE)
            for (int k = 0; k < b->naddr; k++)
                if (b->addr[k] != skip) site_put(b->addr[k]);
    }
}

static int code_bp_at(uint64_t addr)
{
    for (int i = 0; i < MAX_BP; i++) {
        const struct bp *b = &D.bps[i];
        if (b->used && b->kind == BP_CODE)
            for (int k = 0; k < b->naddr; k++)
                if (b->addr[k] == addr) return i;
    }
    return -1;
}

/* ---- watchpoints: debug registers, and the kernel's replayed writes ---- */

static uint64_t watch_value(const struct bp *b)
{
    uint64_t v = 0;
    read_mem(b->addr[0], &v, b->len);
    return v;
}

static void sync_watches(void)
{
    uint64_t dr7 = 0, lo = ~0ull, hi = 0;
    int slot = 0;
    size_t dr = offsetof(struct user, u_debugreg);
    for (int i = 0; i < MAX_BP && D.armed; i++) {
        struct bp *b = &D.bps[i];
        if (!b->used || b->kind != BP_WATCH || slot == 4) continue;
        static const unsigned lenbits[9] = { 0, 0, 1, 0, 3, 0, 0, 0, 2 };
        pt(PTRACE_POKEUSER, dr + 8 * (unsigned)slot, b->addr[0]);
        dr7 |= (1ull << (2 * slot)) | (1ull << (16 + 4 * slot)) |
               ((uint64_t)lenbits[b->len] << (18 + 4 * slot));
        if (b->addr[0] < lo) lo = b->addr[0];
        if (b->addr[0] + b->len > hi) hi = b->addr[0] + b->len;
        slot++;
    }
    pt(PTRACE_POKEUSER, dr + 7 * 8, dr7);
    pt(PTRACE_DITTO_WATCH, dr7 ? lo : 0, dr7 ? hi - lo : 0);
}

static void arm(bool on)
{
    D.armed = on;
    if (!D.alive) return;
    if (on)
        for (int i = 0; i < MAX_BP; i++)
            if (D.bps[i].used && D.bps[i].kind == BP_WATCH) D.bps[i].value = watch_value(&D.bps[i]);
    sync_watches();
}

static int watch_hit(uint64_t addr)
{
    for (int i = 0; i < MAX_BP; i++) {
        const struct bp *b = &D.bps[i];
        if (b->used && b->kind == BP_WATCH && addr < b->addr[0] + b->len && b->addr[0] <= addr) return i;
    }
    return -1;
}

/* ---- running ---- */

static void ended(int st)
{
    if (D.alive) D.hw = ~0ull;      /* it ran to the end: all output shown */
    D.alive = false;
    D.status = st;
    D.nsites = 0;
}

static void wait_stop(struct stop *s)
{
    memset(s, 0, sizeof *s);
    int st;
    while (waitpid(D.pid, &st, 0) < 0) {
        if (errno != EINTR) { s->why = W_FAIL; return; }
    }
    if (!WIFSTOPPED(st)) {
        ended(st);
        s->why = W_EXIT;
        return;
    }
    int sig = WSTOPSIG(st);
    siginfo_t si;
    memset(&si, 0, sizeof si);
    pt(PTRACE_GETSIGINFO, 0, (uint64_t)&si);
    refresh();
    if (sig != SIGTRAP) {
        s->why = W_SIGNAL;
        s->sig = sig;
        D.pending_sig = sig;
        return;
    }
    switch (si.si_code) {
    case SI_KERNEL:                             /* int3 */
        if (site_find(D.regs.rip - 1) >= 0) {
            D.regs.rip--;
            set_regs();
            int b = D.armed ? code_bp_at(D.regs.rip) : -1;
            s->why = b >= 0 ? W_BREAK : W_TEMP;
            s->bp = b;
            if (b >= 0) D.bps[b].hits++;
            return;
        }
        break;
    case TRAP_TRACE:
        s->why = W_STEP;
        return;
    case DRR_TRAP_EVENT:
        s->why = W_EVENT;
        return;
    case TRAP_HWBKPT:
    case DRR_TRAP_WRITE: {
        int b = watch_hit((uint64_t)si.si_addr);
        if (b < 0) { s->why = W_STEP; return; }     /* not ours (any more) */
        s->why = W_WATCH;
        s->bp = b;
        s->addr = (uint64_t)si.si_addr;
        s->old = D.bps[b].value;
        s->new = watch_value(&D.bps[b]);
        s->changed = s->old != s->new;
        D.bps[b].value = s->new;
        if (s->changed) D.bps[b].hits++;
        return;
    }
    }
    s->why = W_SIGNAL;                          /* the program's own SIGTRAP */
    s->sig = sig;
    D.pending_sig = sig;
}

static void raw_resume(int req, struct stop *s)
{
    int sig = D.pending_sig;
    D.pending_sig = 0;
    fflush(stdout);
    if (pt(req, 0, (uint64_t)sig) < 0) { s->why = W_FAIL; return; }
    wait_stop(s);
}

/* One instruction. */
static void step_insn(struct stop *s)
{
    if (!D.alive) { s->why = W_EXIT; return; }
    sync_sites(D.regs.rip);         /* never step onto our own int3 */
    raw_resume(PTRACE_SINGLESTEP, s);
}

/* Run until something stops it. */
static void cont(struct stop *s)
{
    if (!D.alive) { s->why = W_EXIT; return; }
    if (wanted(D.regs.rip)) {
        /* Step off the breakpoint we are standing on first. */
        step_insn(s);
        if (s->why != W_STEP) return;
    }
    sync_sites(~0ull);
    raw_resume(PTRACE_CONT, s);
}

static void kill_replay(void)
{
    if (!D.alive) return;
    kill(D.pid, SIGKILL);
    int st;
    while (waitpid(D.pid, &st, 0) < 0 && errno == EINTR) {}
    D.alive = false;
    D.status = st;
    D.nsites = 0;
}

static void load_symbols(void)
{
    uint64_t base = 0;
    if (D.prog.is_pie || !D.prog.nsyms) {
        /* Ditto loads position-independent programs at a fixed place; take
         * it from the maps if we can. */
        char path[64], line[512];
        snprintf(path, sizeof path, "/proc/%d/maps", D.pid);
        FILE *f = fopen(path, "r");
        base = PIE_BASE;
        if (f) {
            while (fgets(line, sizeof line, f)) {
                unsigned long lo, off;
                if (sscanf(line, "%lx-%*x %*s %lx", &lo, &off) == 2 && strstr(line, D.tr.path) && !off) {
                    base = lo;
                    break;
                }
            }
            fclose(f);
        }
    }
    if (D.prog.base != base || !D.prog.syms) {
        prog_free(&D.prog);
        prog_load(&D.prog, D.tr.path, base);
        if (!D.prog.is_pie && base) { prog_free(&D.prog); prog_load(&D.prog, D.tr.path, 0); }
    }
}

/* A fresh replay, stopped where the program starts. */
static bool restart(bool armed)
{
    kill_replay();
    int fd = open(D.file, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || lseek(fd, D.tr.hdr->hdr_size, SEEK_SET) < 0) {
        fprintf(stderr, "ditto-rr: %s: %s\n", D.file, strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    fflush(stdout);
    pid_t c = fork();
    if (c < 0) { close(fd); return false; }
    if (c == 0) {
        if (chdir(D.tr.hdr->cwd) < 0) { /* the replay does not depend on it */ }
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        if (syscall(SYS_ditto_rr, DRR_OP_REPLAY, fd, 0, 0) < 0) _exit(126);
        execve(D.tr.path, D.tr.argv, D.tr.envp);
        _exit(127);
    }
    close(fd);
    D.pid = c;
    D.alive = true;
    D.nsites = 0;
    D.pending_sig = 0;
    D.temp_on = false;
    D.replays++;
    struct stop s;
    wait_stop(&s);
    if (s.why != W_SIGNAL || s.sig != SIGTRAP) {
        if (s.why != W_EXIT) kill_replay();
        fprintf(stderr, "ditto-rr: 재생을 시작하지 못했습니다\n");
        return false;
    }
    D.pending_sig = 0;              /* the exec stop's SIGTRAP is ours */
    D.start_event = D.st.event;
    pt(PTRACE_DITTO_ECHO, 0, D.hw > D.st.event ? D.hw : 0);
    if (D.hw < D.st.event) D.hw = D.st.event;
    if (D.replays == 1) load_symbols();
    arm(armed);
    return true;
}

/* Run a fresh replay to p.  Breakpoints stay off on the way. */
static bool go_to(const struct pos *p)
{
    if (!restart(false)) return false;
    struct stop s;
    if (p->end) {
        while (D.alive) {
            cont(&s);
            if (s.why == W_FAIL) return false;
        }
        arm(true);
        return true;
    }
    if (p->event > D.st.event) {
        if (pt(PTRACE_DITTO_STOPAT, 0, p->event) < 0) return false;
        do cont(&s); while (s.why == W_SIGNAL);
        if (s.why != W_EVENT) { pt(PTRACE_DITTO_STOPAT, 0, 0); return false; }
    }
    D.temp = p->rip;
    D.temp_on = true;
    for (;;) {
        if (D.st.event == p->event && D.regs.rip == p->rip && at(p)) break;
        if (D.st.event > p->event) { D.temp_on = false; return false; }
        cont(&s);
        if (s.why == W_EXIT || s.why == W_FAIL) return false;
    }
    D.temp_on = false;
    arm(true);
    return true;
}

/* ---- showing where we are ---- */

static void show_source(uint32_t file, uint32_t line)
{
    const char *path = D.prog.files[file];
    FILE *f = fopen(path, "r");
    if (!f) {
        const char *slash = strrchr(path, '/');
        if (slash) f = fopen(slash + 1, "r");
    }
    if (!f) return;
    char buf[512];
    for (uint32_t n = 1; fgets(buf, sizeof buf, f); n++) {
        if (n == line) {
            buf[strcspn(buf, "\n")] = 0;
            printf("%6u │ %s\n", n, buf);
            break;
        }
    }
    fclose(f);
}

static void show_where(void)
{
    if (!D.alive) {
        char how[64];
        fmt_status(how, sizeof how, D.status);
        printf("프로그램이 끝난 뒤입니다 (%s)\n", how);
        return;
    }
    char loc[256];
    describe_addr(&D.prog, D.regs.rip, loc, sizeof loc);
    printf("[사건 %llu/%llu", (unsigned long long)D.st.event, (unsigned long long)D.tr.nevents);
    if (D.threads > 1) printf(", 스레드 %u", D.st.tid);
    printf("] %s", loc);
    if (sym_at(&D.prog, D.regs.rip)) printf("  %#llx", (unsigned long long)D.regs.rip);
    printf("\n");
    const struct line_row *r = row_at(&D.prog, D.regs.rip);
    if (r) show_source(r->file, r->line);
}

static void fmt_value(char *buf, size_t len, uint64_t v, unsigned size)
{
    int64_t sv = size == 8 ? (int64_t)v : size == 4 ? (int32_t)v : size == 2 ? (int16_t)v : (int8_t)v;
    /* Bytes that read as text (a char array watched 8 bytes at a time):
     * printable ASCII, then only NULs, at least two characters. */
    char text[9];
    unsigned n = 0;
    bool is_text = size >= 2;
    for (unsigned i = 0; i < size && is_text; i++) {
        unsigned char c = (unsigned char)(v >> (8 * i));
        if (c == 0) { if (n == 0) is_text = false; else break; }
        else if (c < 0x20 || c > 0x7e || n != i) is_text = false;
        else text[n++] = (char)c;
    }
    for (unsigned i = n; i < size && is_text; i++)
        if ((unsigned char)(v >> (8 * i))) is_text = false;
    if (is_text && n >= 2) {
        text[n] = 0;
        snprintf(buf, len, "\"%s\" (%#llx)", text, (unsigned long long)v);
        return;
    }
    snprintf(buf, len, "%lld (%#llx)", (long long)sv, (unsigned long long)v);
}

static void report(const struct stop *s, bool backward)
{
    const char *dir = backward ? "되감음: " : "";
    switch (s->why) {
    case W_BREAK:
        printf("%s멈춤 %d (%s)\n", dir, D.bps[s->bp].id, D.bps[s->bp].what);
        break;
    case W_WATCH: {
        const struct bp *b = &D.bps[s->bp];
        char o[64], n[64];
        fmt_value(o, sizeof o, s->old, b->len);
        fmt_value(n, sizeof n, s->new, b->len);
        printf("%s감시점 %d (%s): %s → %s\n", dir, b->id, b->what, o, n);
        break;
    }
    case W_SIGNAL:
        printf("%s시그널 %s를 받음\n", dir, sig_name(s->sig));
        break;
    case W_EXIT: {
        char res[512] = "";
        if (WIFEXITED(D.status) && WEXITSTATUS(D.status) == DRR_DIVERGED_EXIT &&
            syscall(SYS_ditto_rr, DRR_OP_RESULT, res, sizeof res, 0) >= 0 && res[0])
            printf("재생이 녹화와 어긋났습니다: %s\n", res);
        char how[64];
        fmt_status(how, sizeof how, D.status);
        printf("프로그램이 끝났습니다 (%s)\n", how);
        return;
    }
    case W_FAIL:
        printf("디버깅을 계속할 수 없습니다: %s\n", strerror(errno));
        return;
    default:
        if (backward) printf("되감음\n");
        break;
    }
    show_where();
}

/* ---- forward ---- */

static void cmd_continue(void)
{
    struct stop s;
    do cont(&s);
    while ((s.why == W_WATCH && !s.changed) || s.why == W_TEMP || s.why == W_STEP);
    report(&s, false);
}

static bool is_ret(uint64_t rip)
{
    uint8_t b[2];
    if (!read_mem(rip, b, 2)) return false;
    return b[0] == 0xc3 || b[0] == 0xc2 || (b[0] == 0xf3 && b[1] == 0xc3);
}

/* Did the instruction at (rip, rsp) just call?  Then *ret is where it
 * returns to. */
static bool was_call(uint64_t rip, uint64_t rsp, uint64_t *ret)
{
    if (D.regs.rsp != rsp - 8 || !peek(D.regs.rsp, ret)) return false;
    return *ret > rip && *ret <= rip + 15 && D.regs.rip != *ret;
}

/* Run until the call made from a frame with stack pointer rsp returns to
 * ret.  Returns false (with *s set) if something else stopped it first. */
static bool run_to_return(uint64_t ret, uint64_t rsp, struct stop *s)
{
    D.temp = ret;
    D.temp_on = true;
    for (;;) {
        cont(s);
        if (s->why == W_TEMP && D.regs.rsp == rsp) break;
        if (s->why == W_TEMP || s->why == W_STEP || (s->why == W_WATCH && !s->changed)) continue;
        D.temp_on = false;
        return false;
    }
    D.temp_on = false;
    s->why = W_STEP;
    return true;
}

static bool same_line(const struct line_row *a, const struct line_row *b)
{
    return a && b && a->file == b->file && a->line == b->line;
}

static void cmd_stepi(void)
{
    struct stop s;
    step_insn(&s);
    report(&s, false);
}

/* s and n: to the start of another source line. */
static void cmd_step(bool over)
{
    struct stop s;
    const struct line_row *start = row_at(&D.prog, D.regs.rip);
    if (!start) {
        printf("이곳에는 소스 줄 정보가 없어 명령 하나만 실행합니다\n");
        cmd_stepi();
        return;
    }
    uint64_t fn = D.regs.rip;
    const struct sym *f0 = sym_at(&D.prog, fn);
    for (long n = 0; n < MAX_STEPS; n++) {
        uint64_t rip = D.regs.rip, rsp = D.regs.rsp, ret;
        bool ret_insn = is_ret(rip);
        step_insn(&s);
        if (s.why != W_STEP && s.why != W_EVENT && !(s.why == W_WATCH && !s.changed)) break;
        if (was_call(rip, rsp, &ret)) {
            if (!over && row_at(&D.prog, D.regs.rip)) break;        /* into a function we know */
            if (!run_to_return(ret, rsp, &s)) break;
            continue;
        }
        if (ret_insn && D.regs.rsp > rsp) {
            if (row_at(&D.prog, D.regs.rip)) break;                 /* back in the caller */
            continue;
        }
        const struct line_row *r = stmt_at(&D.prog, D.regs.rip);
        if (r && (!same_line(r, start) || sym_at(&D.prog, D.regs.rip) != f0)) break;
    }
    if (s.why == W_EVENT || (s.why == W_WATCH && !s.changed)) s.why = W_STEP;
    report(&s, false);
}

/* ---- backward ---- */

static bool push_step(struct steps *v, uint64_t rip, uint64_t rsp)
{
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 4096;
        struct sstep *n = realloc(v->v, cap * sizeof *n);
        if (!n) return false;
        v->v = n;
        v->cap = cap;
    }
    v->v[v->n++] = (struct sstep){ rip, rsp, K_NONE };
    return true;
}

/* Single-step from where the replay is to p, noting each instruction.
 * first: p is the first arrival at p->rip from here (so no hash needed). */
static bool step_to(const struct pos *p, struct steps *v)
{
    v->n = 0;
    if (!push_step(v, D.regs.rip, D.regs.rsp)) return false;
    struct stop s;
    for (long n = 0; n < MAX_STEPS; n++) {
        uint64_t rip = D.regs.rip, rsp = D.regs.rsp, ret;
        bool ret_insn = is_ret(rip);
        step_insn(&s);
        if (s.why == W_EXIT) {
            if (p->end) return true;
            return false;
        }
        if (s.why == W_FAIL) return false;
        struct sstep *last = &v->v[v->n - 1];
        if (was_call(rip, rsp, &ret)) last->kind = K_CALL;
        else if (ret_insn && D.regs.rsp > rsp) last->kind = K_RET;
        if (!push_step(v, D.regs.rip, D.regs.rsp)) return false;
        if (!p->end && D.st.event == p->event && D.regs.rip == p->rip && D.st.tid == p->tid) return true;
        if (!p->end && D.st.event > p->event) return false;
    }
    printf("한 번에 되돌아보기에는 구간이 너무 깁니다 (명령 %d개 이상)\n", MAX_STEPS);
    return false;
}

/* A stretch of execution ending at p: an anchor a the replay can go to,
 * and every instruction from a to p (v->v[0] is a, v->v[v->n - 1] is p, or
 * the last instruction if p is the end). */
static bool segment(const struct pos *p, struct pos *a, struct steps *v)
{
    struct stop s;
    if (!restart(false)) return false;
    uint64_t ev = p->end ? (D.tr.nevents > 0 ? D.tr.nevents - 1 : 0) : p->event;
    if (ev > D.st.event) {
        pt(PTRACE_DITTO_STOPAT, 0, ev);
        do cont(&s); while (s.why == W_SIGNAL || s.why == W_STEP);
        if (s.why == W_EXIT && p->end) {
            /* The last event was not where the program ended (threads or
             * processes): step all the way from the start. */
            if (!restart(false)) return false;
        } else if (s.why != W_EVENT) {
            return false;
        }
    }
    here(a);
    if (p->end) return step_to(p, v);

    if (at(p)) {
        /* p is just after an event.  Before it: the SYSCALL (or RDTSC) that
         * was the event, which runs once in the stretch before. */
        if (p->event <= D.start_event) return false;            /* the very start */
        uint8_t b[2];
        uint64_t prev = p->rip - 2;
        bool insn = read_mem(prev, b, 2) && b[0] == 0x0f && (b[1] == 0x05 || b[1] == 0x31);
        if (!restart(false)) return false;
        if (p->event - 1 > D.st.event) {
            pt(PTRACE_DITTO_STOPAT, 0, p->event - 1);
            do cont(&s); while (s.why == W_SIGNAL || s.why == W_STEP);
            if (s.why != W_EVENT) return false;
        }
        if (insn) {
            D.temp = prev;
            D.temp_on = true;
            do cont(&s); while (s.why == W_SIGNAL || (s.why == W_TEMP && D.st.tid != p->tid));
            D.temp_on = false;
            if (s.why != W_TEMP || D.st.event != p->event - 1) return false;
        }
        here(a);
        return step_to(p, v);
    }

    /* The last arrival at p's instruction before p, since the event. */
    D.temp = p->rip;
    D.temp_on = true;
    for (;;) {
        if (D.st.event == p->event && D.regs.rip == p->rip && D.st.tid == p->tid) {
            if (at(p)) break;
            here(a);
        }
        if (D.st.event > p->event) { D.temp_on = false; return false; }
        cont(&s);
        if (s.why == W_EXIT || s.why == W_FAIL) { D.temp_on = false; return false; }
    }
    D.temp_on = false;
    struct pos anchor = *a;
    if (!go_to(&anchor)) return false;
    arm(false);
    return step_to(p, v);
}

enum rev { R_INSN, R_STEP, R_NEXT };

/* What the backward walk has found so far, across stretches. */
struct walk {
    int phase;                  /* 0: leaving the current line; 1: on the previous line */
    const struct line_row *line0, *line1;
    int depth;                  /* calls entered going back (R_NEXT) */
    int depth1;
};

/* Walk v back from its end.  Returns the earliest index of this stretch
 * that is on the line found (or -1), and sets *done once the walk has
 * gone past that line's start: otherwise it may go on in the stretch
 * before. */
static long walk_back(struct steps *v, enum rev kind, struct walk *w, bool *done)
{
    long n = (long)v->n - 1;
    *done = false;
    if (kind == R_INSN) { *done = n >= 1; return n >= 1 ? n - 1 : -1; }
    long target = -1;
    for (long j = n - 1; j >= 0; j--) {
        const struct sstep *x = &v->v[j];
        /* Going back over instruction j: a return enters the callee, a
         * call leaves to the caller. */
        if (x->kind == K_RET) w->depth++;
        else if (x->kind == K_CALL) w->depth--;
        const struct line_row *r = row_at(&D.prog, x->rip);
        if (w->phase == 0) {
            if (!r || same_line(r, w->line0) || (kind == R_NEXT && w->depth > 0)) continue;
            w->phase = 1;
            w->line1 = r;
            w->depth1 = w->depth;
            target = j;
            continue;
        }
        if (kind == R_NEXT && w->depth > w->depth1) continue;          /* inside a call */
        if ((x->kind != K_NONE && kind == R_STEP) || !same_line(r, w->line1) || w->depth != w->depth1) {
            *done = true;
            return target;
        }
        target = j;
    }
    return target;
}

static void cmd_reverse_step(enum rev kind)
{
    struct pos p, a;
    here(&p);
    struct walk w = { 0 };
    w.line0 = p.end ? NULL : row_at(&D.prog, p.rip);
    /* With no line here (a library without line tables), the line found
     * is the first one going back: the caller's, usually. */
    struct steps v = { 0 };
    struct pos found = { 0 };
    long found_idx = -1;
    for (int round = 0; round < 10000; round++) {
        if (!segment(&p, &a, &v)) break;            /* nothing before: the start */
        bool done;
        long idx = walk_back(&v, kind, &w, &done);
        if (idx >= 0) { found = a; found_idx = idx; }
        if (done) break;
        p = a;
    }
    free(v.v);
    if (found_idx < 0) {
        if (!restart(true)) { printf("되감지 못했습니다\n"); return; }
        printf("처음까지 되감았습니다\n");
        show_where();
        return;
    }
    if (!go_to(&found)) { printf("되감은 위치를 다시 찾지 못했습니다\n"); return; }
    arm(false);
    struct stop s = { .why = W_STEP };
    for (long i = 0; i < found_idx && s.why != W_EXIT; i++) step_insn(&s);
    arm(true);
    s.why = W_STEP;
    report(&s, true);
}

/* Back to the last breakpoint, watched change or signal before here. */
static void cmd_reverse_continue(void)
{
    struct pos p;
    here(&p);
    if (!restart(true)) return;
    struct pos best = { 0 };
    struct stop best_stop = { 0 };
    bool have = false;
    if (!p.end) { D.temp = p.rip; D.temp_on = true; }
    struct stop s;
    if (!p.end && at(&p)) {             /* here is the start */
        D.temp_on = false;
        printf("처음까지 되감았습니다\n");
        show_where();
        return;
    }
    for (;;) {
        cont(&s);
        if (s.why == W_FAIL) { report(&s, true); return; }
        if (s.why == W_EXIT) {
            if (p.end) break;
            printf("지금 위치를 다시 찾지 못했습니다\n");
            return;
        }
        if (!p.end && D.st.event == p.event && D.regs.rip == p.rip && at(&p)) break;
        if (!p.end && D.st.event > p.event) {
            printf("지금 위치를 다시 찾지 못했습니다\n");
            return;
        }
        if (s.why == W_BREAK || (s.why == W_WATCH && s.changed) || s.why == W_SIGNAL) {
            here(&best);
            best_stop = s;
            have = true;
        }
    }
    D.temp_on = false;
    if (!have) {
        restart(true);
        printf("처음까지 되감았습니다\n");
        show_where();
        return;
    }
    if (!go_to(&best)) { printf("되감은 위치를 다시 찾지 못했습니다\n"); return; }
    if (best_stop.why == W_WATCH) D.bps[best_stop.bp].value = best_stop.new;
    if (best_stop.why == W_SIGNAL) D.pending_sig = best_stop.sig;
    report(&best_stop, true);
}

/* ---- commands ---- */

static bool parse_num(const char *s, uint64_t *out)
{
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (errno || end == s || *end) return false;
    *out = v;
    return true;
}

static struct bp *new_bp(enum bp_kind kind, const char *what)
{
    for (int i = 0; i < MAX_BP; i++) {
        if (D.bps[i].used) continue;
        struct bp *b = &D.bps[i];
        memset(b, 0, sizeof *b);
        b->used = true;
        b->kind = kind;
        b->id = ++D.next_id;
        snprintf(b->what, sizeof b->what, "%s", what);
        return b;
    }
    printf("멈춤점이 너무 많습니다 (%d개까지)\n", MAX_BP);
    return NULL;
}

static void cmd_break(const char *loc)
{
    uint64_t addrs[MAX_ADDRS];
    int n = 0;
    char what[128];
    snprintf(what, sizeof what, "%s", loc);
    const char *colon = strrchr(loc, ':');
    uint64_t v;
    if (loc[0] == '*' && parse_num(loc + 1, &v)) {
        addrs[n++] = v;
    } else if (parse_num(loc, &v) || (colon && parse_num(colon + 1, &v))) {
        char file[256];
        if (colon) snprintf(file, sizeof file, "%.*s", (int)(colon - loc), loc);
        else {
            const struct line_row *r = row_at(&D.prog, D.regs.rip);
            if (!r) { printf("지금 있는 파일을 모릅니다: 파일:줄 로 적어 주세요\n"); return; }
            const char *f = D.prog.files[r->file], *slash = strrchr(f, '/');
            snprintf(file, sizeof file, "%s", slash ? slash + 1 : f);
        }
        uint32_t got = 0;
        n = line_addrs(&D.prog, file, (uint32_t)v, addrs, MAX_ADDRS, &got);
        if (!n) { printf("%s의 %llu번째 줄 근처에 코드가 없습니다\n", file, (unsigned long long)v); return; }
        snprintf(what, sizeof what, "%.100s:%u", file, got);
    } else {
        const struct sym *s = sym_named(&D.prog, loc);
        if (!s || !s->func) { printf("함수 %s를 찾지 못했습니다\n", loc); return; }
        addrs[n++] = s->addr;
    }
    struct bp *b = new_bp(BP_CODE, what);
    if (!b) return;
    memcpy(b->addr, addrs, sizeof addrs[0] * (size_t)n);
    b->naddr = n;
    char d[256];
    describe_addr(&D.prog, addrs[0], d, sizeof d);
    printf("멈춤 %d: %s", b->id, d);
    if (n > 1) printf(" 외 %d곳", n - 1);
    printf("\n");
}

/* An address and size from "name", "*0x1234" or "*0x1234 4". */
static bool parse_place(char **arg, int argc, uint64_t *addr, unsigned *size)
{
    if (argc < 1) return false;
    uint64_t v;
    if (arg[0][0] == '*' && parse_num(arg[0] + 1, &v)) {
        *addr = v;
        *size = 8;
    } else {
        const struct sym *s = sym_named(&D.prog, arg[0]);
        if (!s) {
            printf("%s를 찾지 못했습니다 (전역 변수와 함수만 알고, 지역 변수는 아직 모릅니다: $레지스터나 x $rsp로 보세요)\n",
                   arg[0]);
            return false;
        }
        *addr = s->addr;
        *size = s->size ? (unsigned)(s->size < 64 ? s->size : 64) : 8;
    }
    if (argc > 1) {
        if (!parse_num(arg[1], &v) || !v || v > 4096) { printf("크기가 이상합니다: %s\n", arg[1]); return false; }
        *size = (unsigned)v;
    }
    return true;
}

static void cmd_watch(char **arg, int argc)
{
    uint64_t addr;
    unsigned size;
    if (!parse_place(arg, argc, &addr, &size)) return;
    unsigned len = size >= 8 ? 8 : size >= 4 ? 4 : size >= 2 ? 2 : 1;
    if (addr & (len - 1)) { printf("감시할 주소는 %u바이트 단위로 맞아야 합니다\n", len); return; }
    int watches = 0;
    for (int i = 0; i < MAX_BP; i++) watches += D.bps[i].used && D.bps[i].kind == BP_WATCH;
    if (watches == 4) { printf("감시점은 4개까지입니다 (디버그 레지스터 4개)\n"); return; }
    char what[128];
    snprintf(what, sizeof what, "%s%s", arg[0], len < size ? " (앞부분)" : "");
    struct bp *b = new_bp(BP_WATCH, what);
    if (!b) return;
    b->addr[0] = addr;
    b->naddr = 1;
    b->len = len;
    arm(D.armed);
    char v[64];
    fmt_value(v, sizeof v, b->value, len);
    printf("감시점 %d: %s (%#llx, %u바이트), 지금 값 %s\n", b->id, what, (unsigned long long)addr, len, v);
}

static void cmd_delete(char **arg, int argc)
{
    if (!argc) {
        for (int i = 0; i < MAX_BP; i++) D.bps[i].used = false;
        printf("멈춤점과 감시점을 모두 지웠습니다\n");
    } else {
        for (int k = 0; k < argc; k++) {
            uint64_t id;
            bool hit = false;
            for (int i = 0; parse_num(arg[k], &id) && i < MAX_BP; i++)
                if (D.bps[i].used && (uint64_t)D.bps[i].id == id) { D.bps[i].used = false; hit = true; }
            if (!hit) printf("%s번은 없습니다\n", arg[k]);
        }
    }
    if (D.alive) { sync_sites(~0ull); sync_watches(); }
}

static void cmd_info(void)
{
    bool any = false;
    for (int i = 0; i < MAX_BP; i++) {
        const struct bp *b = &D.bps[i];
        if (!b->used) continue;
        any = true;
        if (b->kind == BP_CODE) {
            char d[256];
            describe_addr(&D.prog, b->addr[0], d, sizeof d);
            printf("%3d  멈춤    %s  %s, %llu번 멈춤\n", b->id, b->what, d, (unsigned long long)b->hits);
        } else {
            printf("%3d  감시점  %s  %#llx, %u바이트, %llu번 바뀜\n", b->id, b->what,
                   (unsigned long long)b->addr[0], b->len, (unsigned long long)b->hits);
        }
    }
    if (!any) printf("멈춤점이 없습니다\n");
}

static const struct { const char *name; size_t off; } regnames[] = {
#define R(n) { #n, offsetof(struct user_regs_struct, n) }
    R(rax), R(rbx), R(rcx), R(rdx), R(rsi), R(rdi), R(rbp), R(rsp), R(r8), R(r9), R(r10), R(r11),
    R(r12), R(r13), R(r14), R(r15), R(rip), R(eflags), R(fs_base), R(orig_rax),
#undef R
};

static bool reg_value(const char *name, uint64_t *v)
{
    for (size_t i = 0; i < sizeof regnames / sizeof regnames[0]; i++)
        if (!strcmp(name, regnames[i].name)) {
            memcpy(v, (const char *)&D.regs + regnames[i].off, 8);
            return true;
        }
    return false;
}

static void cmd_regs(void)
{
    for (size_t i = 0; i < sizeof regnames / sizeof regnames[0]; i++) {
        uint64_t v;
        memcpy(&v, (const char *)&D.regs + regnames[i].off, 8);
        printf("%-8s %#018llx%s", regnames[i].name, (unsigned long long)v, i % 3 == 2 ? "\n" : "   ");
    }
    printf("\n");
}

static void hexdump(uint64_t addr, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i += 16) {
        printf("%#014llx ", (unsigned long long)(addr + i));
        for (size_t k = i; k < i + 16; k++) {
            if (k < n) printf(" %02x", b[k]);
            else printf("   ");
        }
        printf("  ");
        for (size_t k = i; k < i + 16 && k < n; k++) putchar(isprint(b[k]) ? b[k] : '.');
        printf("\n");
    }
}

static void cmd_print(char **arg, int argc)
{
    if (!argc) { printf("무엇을 볼까요? 예: p 변수이름, p $rax, p *0x1234\n"); return; }
    uint64_t v;
    if (arg[0][0] == '$') {
        if (!reg_value(arg[0] + 1, &v)) { printf("레지스터 %s는 없습니다\n", arg[0] + 1); return; }
        char d[256];
        describe_addr(&D.prog, v, d, sizeof d);
        printf("%s = %lld (%#llx)%s%s\n", arg[0], (long long)v, (unsigned long long)v,
               sym_at(&D.prog, v) ? "  " : "", sym_at(&D.prog, v) ? d : "");
        return;
    }
    uint64_t addr;
    unsigned size;
    if (!parse_place(arg, argc, &addr, &size)) return;
    uint8_t buf[64];
    if (size > sizeof buf) size = sizeof buf;
    if (!read_mem(addr, buf, size)) { printf("%#llx를 읽을 수 없습니다\n", (unsigned long long)addr); return; }
    if (size == 1 || size == 2 || size == 4 || size == 8) {
        v = 0;
        memcpy(&v, buf, size);
        char t[64];
        fmt_value(t, sizeof t, v, size);
        printf("%s = %s\n", arg[0], t);
        return;
    }
    size_t len = strnlen((const char *)buf, size);
    bool text = len > 0;
    for (size_t i = 0; i < len; i++) text &= isprint(buf[i]) || buf[i] >= 0x80;
    if (text) printf("%s = \"%.*s\"\n", arg[0], (int)len, buf);
    else hexdump(addr, buf, size);
}

static void cmd_examine(char **arg, int argc)
{
    uint64_t addr, n = 64;
    unsigned size;
    if (!argc) { printf("어디를 볼까요? 예: x 변수이름 32, x *0x1234\n"); return; }
    if (arg[0][0] == '$') {
        if (!reg_value(arg[0] + 1, &addr)) { printf("레지스터 %s는 없습니다\n", arg[0] + 1); return; }
    } else {
        if (!parse_place(arg, 1, &addr, &size)) return;
    }
    if (argc > 1 && (!parse_num(arg[1], &n) || !n || n > 4096)) { printf("크기가 이상합니다: %s\n", arg[1]); return; }
    uint8_t *buf = malloc(n);
    if (!buf) return;
    if (read_mem(addr, buf, n)) hexdump(addr, buf, n);
    else printf("%#llx를 읽을 수 없습니다\n", (unsigned long long)addr);
    free(buf);
}

static void cmd_events(char **arg, int argc)
{
    uint64_t now = D.alive ? D.st.event : D.tr.nevents, from, n = 7;
    if (argc && parse_num(arg[0], &from)) n = argc > 1 && parse_num(arg[1], &n) ? n : 10;
    else from = now > 3 ? now - 3 : 0;
    for (uint64_t i = from; i < from + n && i < D.tr.nevents; i++) {
        printf("%s", i == now ? "▶ " : "  ");
        print_event(&D.tr, D.ev_off[i], i);
    }
    if (now >= D.tr.nevents && from + n >= D.tr.nevents) printf("▶ (끝)\n");
}

static void cmd_goto(char **arg, int argc)
{
    uint64_t ev;
    if (!argc || !parse_num(arg[0], &ev)) { printf("몇 번째 사건으로 갈까요? 예: goto 12\n"); return; }
    if (ev > D.tr.nevents) { printf("사건은 %llu개뿐입니다\n", (unsigned long long)D.tr.nevents); return; }
    struct stop s = { .why = W_EVENT };
    bool back = !D.alive || ev < D.st.event;
    if (back || ev <= D.start_event) {
        if (!restart(false)) return;
    }
    if (ev > D.st.event) {
        arm(false);
        if (pt(PTRACE_DITTO_STOPAT, 0, ev) < 0) { printf("사건 %llu로 갈 수 없습니다\n", (unsigned long long)ev); return; }
        do cont(&s); while (s.why == W_SIGNAL || s.why == W_STEP || s.why == W_TEMP);
        if (s.why == W_EVENT) printf("사건 %llu 직후입니다\n", (unsigned long long)ev);
    }
    arm(true);
    report(&s, back);
}

static void usage_debug(void)
{
    printf("되감기 디버거 명령 (한국어나 영어로):\n"
           "  계속 c              다음 멈춤점, 감시점, 시그널, 끝까지 실행\n"
           "  되감기 rc           거꾸로 실행: 바로 전의 멈춤점, 감시점 변화, 시그널로\n"
           "  단계 s              다음 소스 줄로 (함수 안으로 들어감)\n"
           "  다음 n              다음 소스 줄로 (함수 호출은 넘김)\n"
           "  뒤로 rs             이전 소스 줄로 (함수 안으로 들어감)\n"
           "  뒤로다음 rn         이전 소스 줄로 (함수 호출은 넘김)\n"
           "  명령 si / 뒤로명령 rsi   기계어 명령 하나 앞으로 / 뒤로\n"
           "  멈춤 b 위치         멈춤점: 함수, 파일:줄, 줄, *주소\n"
           "  감시 w 이름|*주소 [크기]   값이 바뀌면 멈춤 (프로그램과 시스템 호출의 쓰기 모두)\n"
           "  지우기 d [번호..]   멈춤점, 감시점 지우기 (번호가 없으면 모두)\n"
           "  목록 i              멈춤점과 감시점\n"
           "  값 p 이름|$레지스터|*주소 [크기]\n"
           "  메모리 x 이름|*주소 [크기]\n"
           "  레지스터 regs       레지스터 전부\n"
           "  어디 where          지금 위치\n"
           "  사건 ev [번호 [개수]]   녹화된 사건 (▶ 다음에 일어날 사건)\n"
           "  이동 goto 번호      그 사건 직후로 (앞으로든 뒤로든)\n"
           "  처음 restart        프로그램 시작으로\n"
           "  끝내기 q            나가기\n"
           "빈 줄은 앞 명령을 다시 합니다.\n");
}

static int split(char *line, char **argv, int max)
{
    int n = 0;
    for (char *p = strtok(line, " \t\n"); p && n < max; p = strtok(NULL, " \t\n")) argv[n++] = p;
    return n;
}

static bool is(const char *cmd, const char *a, const char *b, const char *c)
{
    return !strcmp(cmd, a) || (b && !strcmp(cmd, b)) || (c && !strcmp(cmd, c));
}

/* Returns false to quit. */
static bool command(char **argv, int argc)
{
    const char *c = argv[0];
    char **arg = argv + 1;
    int n = argc - 1;
    bool dead = !D.alive;
    if (is(c, "q", "quit", "끝내기") || is(c, "exit", "나가기", NULL)) return false;
    if (is(c, "h", "help", "도움말") || !strcmp(c, "?")) usage_debug();
    else if (is(c, "rc", "reverse-continue", "되감기")) cmd_reverse_continue();
    else if (is(c, "rs", "reverse-step", "뒤로")) cmd_reverse_step(R_STEP);
    else if (is(c, "rn", "reverse-next", "뒤로다음")) cmd_reverse_step(R_NEXT);
    else if (is(c, "rsi", "reverse-stepi", "뒤로명령")) cmd_reverse_step(R_INSN);
    else if (is(c, "restart", "처음", "start")) { if (restart(true)) { printf("처음입니다\n"); show_where(); } }
    else if (is(c, "goto", "이동", NULL)) cmd_goto(arg, n);
    else if (is(c, "b", "break", "멈춤")) { if (n) cmd_break(arg[0]); else printf("어디서 멈출까요? 예: b main, b demo.c:12\n"); }
    else if (is(c, "w", "watch", "감시")) cmd_watch(arg, n);
    else if (is(c, "d", "delete", "지우기")) cmd_delete(arg, n);
    else if (is(c, "i", "info", "목록")) cmd_info();
    else if (is(c, "ev", "events", "사건")) cmd_events(arg, n);
    else if (dead && (is(c, "c", "continue", "계속") || is(c, "s", "step", "단계") || is(c, "n", "next", "다음") ||
                      is(c, "si", "stepi", "명령") || is(c, "p", "print", "값") || is(c, "x", "메모리", NULL) ||
                      is(c, "regs", "레지스터", NULL)))
        printf("프로그램이 끝났습니다: 되감기(rc, 뒤로)나 처음(restart)으로 돌아가세요\n");
    else if (is(c, "c", "continue", "계속")) cmd_continue();
    else if (is(c, "s", "step", "단계")) cmd_step(false);
    else if (is(c, "n", "next", "다음")) cmd_step(true);
    else if (is(c, "si", "stepi", "명령")) cmd_stepi();
    else if (is(c, "p", "print", "값")) cmd_print(arg, n);
    else if (is(c, "x", "메모리", NULL)) cmd_examine(arg, n);
    else if (is(c, "regs", "레지스터", "registers")) cmd_regs();
    else if (is(c, "where", "어디", "bt")) show_where();
    else printf("모르는 명령입니다: %s (도움말: h)\n", c);
    return true;
}

int cmd_debug(int argc, char **argv)
{
    int force = 0, i = 0;
    if (i < argc && !strcmp(argv[i], "-f")) { force = 1; i++; }
    if (i + 1 != argc) {
        fprintf(stderr, "사용법: ditto-rr debug [-f] 녹화.drr\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    D.file = argv[i];
    if (trace_load(D.file, &D.tr) < 0) return 1;
    if (check_program(&D.tr, force) < 0) { trace_free(&D.tr); return 1; }
    D.ev_off = calloc(D.tr.nevents + 1, sizeof *D.ev_off);
    if (!D.ev_off) return 1;
    uint64_t k = 0;
    D.threads = 1;
    for (size_t pos = D.tr.first; pos < D.tr.end && k < D.tr.nevents; k++) {
        D.ev_off[k] = pos;
        if (trace_ev(&D.tr, pos)->type == DRR_START) D.threads++;
        pos += trace_ev(&D.tr, pos)->size;
    }
    if (prog_load(&D.prog, D.tr.path, 0) < 0)
        fprintf(stderr, "ditto-rr: %s: 기호를 읽지 못했습니다 (주소로만 보입니다)\n", D.tr.path);

    printf("Ditto 되감기 디버거: %s (사건 %llu개). 도움말은 h\n", D.tr.path, (unsigned long long)D.tr.nevents);
    if (!restart(true)) { trace_free(&D.tr); return 1; }
    if (!D.prog.nrows) printf("소스 줄 정보가 없습니다: -g로 빌드하면 줄 단위로 움직일 수 있습니다\n");
    show_where();

    bool tty = isatty(0);
    char line[1024], last[1024] = "";
    for (;;) {
        if (tty) { printf("(되감기) "); fflush(stdout); }
        if (!fgets(line, sizeof line, stdin)) break;
        if (!tty) printf("(되감기) %s", line[strspn(line, " \t")] ? line : "\n");
        char *argv2[16];
        char work[1024];
        if (!line[strspn(line, " \t\n")]) snprintf(work, sizeof work, "%s", last);
        else snprintf(work, sizeof work, "%s", line);
        snprintf(last, sizeof last, "%s", work);
        int n = split(work, argv2, 16);
        if (!n) continue;
        if (!command(argv2, n)) break;
    }
    kill_replay();
    prog_free(&D.prog);
    free(D.ev_off);
    trace_free(&D.tr);
    return 0;
}
