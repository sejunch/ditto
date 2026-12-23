/*
 * ia32: a 32-bit Linux program (i386 ELF), run as is.
 *
 * Steam's bootstrap and much of what it starts are i386 programs, which
 * call the kernel with int $0x80 and Linux's 32-bit numbers and
 * structures.  This test is such a program itself, built freestanding
 * (no C library, so nothing but the kernel is tested) and holds the
 * kernel to what glibc and its programs use: the auxiliary vector,
 * memory below 4 GiB, set_thread_area and a GS-based thread pointer,
 * threads from clone with their own TLS descriptor, futexes, signals
 * with both kinds of frame, fork, wait and execve, stat64 and the other
 * converted structures, socket messages that pass descriptors, and the
 * calls that split 64-bit offsets over two registers.
 *
 * It prints in the user tests' format and exits with the number of
 * failed cases, so utest runs it like any other.
 *
 * SPDX-License-Identifier: MIT
 */
typedef unsigned int u32;
typedef int s32;
typedef unsigned long long u64;
typedef long long s64;
typedef unsigned short u16;
typedef short s16;
typedef unsigned char u8;

/* ---- the system call ---- */

/* sc(nr, a..f): int $0x80 with up to six arguments, ebp the sixth. */
long sc(long nr, long a, long b, long c, long d, long e, long f);
__asm__(".text\n.globl sc\nsc:\n"
        "push %ebp\npush %ebx\npush %esi\npush %edi\n"
        "mov 20(%esp), %eax\nmov 24(%esp), %ebx\nmov 28(%esp), %ecx\nmov 32(%esp), %edx\n"
        "mov 36(%esp), %esi\nmov 40(%esp), %edi\nmov 44(%esp), %ebp\n"
        "int $0x80\n"
        "pop %edi\npop %esi\npop %ebx\npop %ebp\nret\n");
#define S0(n) sc(n, 0, 0, 0, 0, 0, 0)
#define S1(n, a) sc(n, (long)(a), 0, 0, 0, 0, 0)
#define S2(n, a, b) sc(n, (long)(a), (long)(b), 0, 0, 0, 0)
#define S3(n, a, b, c) sc(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define S4(n, a, b, c, d) sc(n, (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define S5(n, a, b, c, d, e) sc(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define S6(n, a, b, c, d, e, f) sc(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

enum {
    NR_exit = 1, NR_fork = 2, NR_read = 3, NR_write = 4, NR_open = 5, NR_close = 6, NR_waitpid = 7,
    NR_unlink = 10, NR_execve = 11, NR_getpid = 20, NR_kill = 37, NR_pipe = 42, NR_brk = 45,
    NR_sigaction = 67, NR_gettimeofday = 78, NR_munmap = 91, NR_socketcall = 102, NR_wait4 = 114,
    NR_sigreturn = 119, NR_clone = 120, NR_uname = 122, NR_llseek = 140, NR_readv = 145,
    NR_writev = 146, NR_nanosleep = 162, NR_mremap = 163, NR_rt_sigreturn = 173,
    NR_rt_sigaction = 174, NR_rt_sigprocmask = 175, NR_pread64 = 180, NR_sigaltstack = 186,
    NR_ugetrlimit = 191, NR_mmap2 = 192, NR_stat64 = 195, NR_fstat64 = 197, NR_fcntl64 = 221,
    NR_gettid = 224, NR_futex = 240, NR_set_thread_area = 243, NR_get_thread_area = 244,
    NR_exit_group = 252, NR_clock_gettime = 265, NR_openat = 295, NR_socketpair = 360,
    NR_sendmsg = 370, NR_recvmsg = 372, NR_statx = 383, NR_clock_gettime64 = 403,
    NR_futex_time64 = 422,
};

/* ---- a few library pieces ---- */

void *memset(void *d, int c, unsigned n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, unsigned n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }
static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static int has(const char *s, const char *w)
{
    unsigned n = slen(w);
    for (; *s; s++) {
        unsigned i = 0;
        while (i < n && s[i] == w[i]) i++;
        if (i == n) return 1;
    }
    return 0;
}

static void out(const char *s) { S3(NR_write, 1, s, slen(s)); }
static void outn(long v)
{
    char b[16];
    int i = 15;
    int neg = v < 0;
    unsigned long u = neg ? -(unsigned long)v : (unsigned long)v;
    b[i] = 0;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) b[--i] = '-';
    out(b + i);
}

static int failures;
static int case_failed;
static const char *case_name;

#define CHECK(cond) do { if (!(cond)) { out("    "); out(case_name); out(": failed: " #cond "\n"); case_failed = 1; } } while (0)
#define CHECKV(cond, v) do { if (!(cond)) { out("    "); out(case_name); out(": failed: " #cond " ("); outn((long)(v)); out(")\n"); case_failed = 1; } } while (0)

static void run(const char *name, void (*fn)(void))
{
    case_name = name;
    case_failed = 0;
    fn();
    out(case_failed ? "  FAIL " : "  ok   ");
    out(name);
    out("\n");
    failures += case_failed;
}

static char **envp0;
static u32 *auxv0;
static char *self;

/* ---- cases ---- */

static void t_basics(void)
{
    CHECK(S0(NR_getpid) > 0);
    CHECK(S0(NR_gettid) == S0(NR_getpid));
    char u[6 * 65];
    CHECK(S1(NR_uname, u) == 0);
    CHECK(u[0] != 0 && u[4 * 65] != 0);                 /* a system name and a machine */
    CHECK(S1(9999, 0) == -38);                          /* ENOSYS */
}

static void t_auxv(void)
{
    u32 phent = 0, pagesz = 0, random = 0, entry = 0, phdr = 0;
    for (u32 *a = auxv0; a[0]; a += 2) {
        if (a[0] == 4) phent = a[1];
        if (a[0] == 6) pagesz = a[1];
        if (a[0] == 25) random = a[1];
        if (a[0] == 9) entry = a[1];
        if (a[0] == 3) phdr = a[1];
    }
    CHECKV(phent == 32, phent);                         /* Elf32_Phdr */
    CHECKV(pagesz == 4096, pagesz);
    CHECK(random != 0);
    CHECK(entry != 0 && phdr != 0);
    /* the stack is near the top of the 4 GiB */
    u32 sp = (u32)(unsigned long)&phent;
    CHECKV(sp > 0xF0000000u, sp);
}

static void t_memory(void)
{
    long p = S6(NR_mmap2, 0, 65536, 3, 0x22 /* PRIVATE|ANON */, -1, 0);
    CHECKV(p > 0 || (unsigned long)p > 0x10000, p);
    if ((unsigned long)p > 0xFFFFF000ul) return;
    u8 *m = (u8 *)p;
    m[0] = 1;
    m[65535] = 2;
    /* grow it: it may move, and its contents come along */
    long q = S5(NR_mremap, m, 65536, 1 << 20, 1 /* MAYMOVE */, 0);
    CHECK((unsigned long)q < 0xFFFFF000ul);
    if ((unsigned long)q < 0xFFFFF000ul) {
        u8 *n = (u8 *)q;
        CHECK(n[0] == 1 && n[65535] == 2);
        n[(1 << 20) - 1] = 3;
        CHECK(S2(NR_munmap, n, 1 << 20) == 0);
    }
    /* the heap */
    long b = S1(NR_brk, 0);
    CHECK(b > 0);
    long b2 = S1(NR_brk, b + 3 * 4096);
    CHECKV(b2 == b + 3 * 4096, b2);
    if (b2 == b + 3 * 4096) ((u8 *)b)[3 * 4096 - 1] = 9;
    /* a hint that would reach past 4 GiB is not taken */
    long h = S6(NR_mmap2, 0xFFFF0000u, 1 << 20, 3, 0x22, -1, 0);
    CHECKV((unsigned long)h < 0xFFFFF000ul && (u64)(unsigned long)h + (1 << 20) <= 0x100000000ull, h);
}

struct user_desc { u32 entry, base, limit, flags; };
#define UD_FLAGS (1 /* 32-bit */ | 1 << 4 /* pages */ | 1 << 6 /* useable */)

static u32 tls_block[4] = { 0x11223344, 0, 0, 0 };
static u32 tls_entry;

static u32 gs_read0(void) { u32 v; __asm__ volatile("movl %%gs:0, %0" : "=r"(v)); return v; }

static void t_tls(void)
{
    struct user_desc d = { (u32)-1, (u32)(unsigned long)tls_block, 0xFFFFF, UD_FLAGS };
    long r = S1(NR_set_thread_area, &d);
    CHECKV(r == 0, r);
    CHECKV(d.entry >= 6 && d.entry < 16, d.entry);
    tls_entry = d.entry;
    u16 sel = (u16)(d.entry << 3 | 3);
    __asm__ volatile("movw %0, %%gs" :: "r"(sel));
    CHECK(gs_read0() == 0x11223344);
    /* it stays across a sleep (a switch to another task and back) */
    struct { s32 s, ns; } ts = { 0, 20000000 };
    S2(NR_nanosleep, &ts, 0);
    CHECK(gs_read0() == 0x11223344);
    struct user_desc g = { d.entry, 0, 0, 0 };
    CHECK(S1(NR_get_thread_area, &g) == 0);
    CHECK(g.base == (u32)(unsigned long)tls_block && g.limit == 0xFFFFF && (g.flags & 0x51) == 0x51);
}

struct stat64 {
    u64 dev; u8 pad0[4]; u32 ino32; u32 mode, nlink, uid, gid; u64 rdev; u8 pad3[4];
    s64 size; u32 blksize; u64 blocks; u32 atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns; u64 ino;
} __attribute__((packed));

static void t_files(void)
{
    struct stat64 st;
    memset(&st, 0xAA, sizeof st);
    CHECK(S2(NR_stat64, "/", &st) == 0);
    CHECKV((st.mode & 0170000) == 0040000, st.mode);
    CHECK(st.ino != 0 && (u32)st.ino == st.ino32);
    int fd = (int)S3(NR_open, self, 0, 0);
    CHECKV(fd >= 0, fd);
    if (fd < 0) return;
    CHECK(S2(NR_fstat64, fd, &st) == 0);
    CHECK(st.size > 1000);
    /* _llseek: the offset in two halves, the result through a pointer */
    s64 at = -1;
    CHECK(S5(NR_llseek, fd, 0, 0, &at, 2 /* SEEK_END */) == 0);
    CHECKV(at == st.size, (long)at);
    /* pread64: the offset in two registers */
    char b[4];
    CHECK(S5(NR_pread64, fd, b, 4, 1, 0) == 4);
    CHECK(b[0] == 'E' && b[1] == 'L' && b[2] == 'F' && b[3] == 1);     /* ELFCLASS32 */
    /* statx: the same structure as 64-bit programs' */
    u8 sx[256];
    CHECK(S5(NR_statx, -100, self, 0, 0x7FF, sx) == 0);
    u64 sxsize;
    memcpy(&sxsize, sx + 40, 8);
    CHECK((s64)sxsize == st.size);
    S1(NR_close, fd);
    /* openat with AT_FDCWD (-100) */
    fd = (int)S4(NR_openat, -100, "/", 0200000 /* O_DIRECTORY */, 0);
    CHECKV(fd >= 0, fd);
    S1(NR_close, fd);
}

static void t_locks(void)
{
    const char *p = "/tmp/ia32-lock";
    int fd = (int)S3(NR_open, p, 0102 /* O_RDWR|O_CREAT */, 0600);
    CHECKV(fd >= 0, fd);
    if (fd < 0) return;
    struct { s16 type, whence; s64 start, len; s32 pid; } __attribute__((packed)) l =
        { 1 /* F_WRLCK */, 0, 0x100000000ll, 10, 0 };
    CHECK(S3(NR_fcntl64, fd, 13 /* F_SETLK64 */, &l) == 0);
    l.type = 1; l.start = 0; l.len = 0;
    CHECK(S3(NR_fcntl64, fd, 12 /* F_GETLK64 */, &l) == 0);
    CHECK(l.type == 2 /* F_UNLCK: our own lock does not conflict */);
    S1(NR_close, fd);
    S1(NR_unlink, p);
}

static void t_time(void)
{
    struct { s32 s, ns; } a;
    struct { s64 s, ns; } b;
    CHECK(S2(NR_clock_gettime, 1, &a) == 0);
    CHECK(S2(NR_clock_gettime64, 1, &b) == 0);
    CHECK(b.s >= a.s && b.s - a.s < 5 && a.ns >= 0 && a.ns < 1000000000);
    struct { s32 s, us; } tv;
    CHECK(S2(NR_gettimeofday, &tv, 0) == 0);
    CHECK(tv.s > 1600000000 && tv.us >= 0 && tv.us < 1000000);
    struct { s32 s, ns; } d = { 0, 30000000 }, rem = { 7, 7 };
    S2(NR_clock_gettime, 1, &a);
    CHECK(S2(NR_nanosleep, &d, &rem) == 0);
    S2(NR_clock_gettime64, 1, &b);
    s64 ns = (b.s - a.s) * 1000000000ll + (b.ns - a.ns);
    CHECKV(ns >= 30000000, (long)(ns >> 10));
}

/* ---- signals ---- */

static volatile int got_sig, got_code, got_pid;
static volatile u32 got_esp_align;

static void on_rt(int sig, void *info, void *uc)
{
    (void)uc;
    got_sig = sig;
    got_code = ((s32 *)info)[2];
    got_pid = ((s32 *)info)[3];
    u32 sp;
    __asm__ volatile("mov %%esp, %0" : "=r"(sp));
    got_esp_align = sp;
}

static void on_old(int sig) { got_sig = sig + 100; }

/* the restorers, as glibc has them: back into the kernel by sigreturn */
void restore_rt(void);
void restore_old(void);
__asm__(".text\n.globl restore_rt\nrestore_rt:\nmov $173, %eax\nint $0x80\n"
        ".globl restore_old\nrestore_old:\npop %eax\nmov $119, %eax\nint $0x80\n");
#define SA_RESTORER 0x04000000

struct sigaction32 { u32 handler, flags, restorer; u32 mask[2]; };
struct old_sigaction32 { u32 handler, mask, flags, restorer; };

static void t_signals(void)
{
    /* an rt frame */
    struct sigaction32 sa = { (u32)(unsigned long)on_rt, 4 /* SA_SIGINFO */ | SA_RESTORER,
                            (u32)(unsigned long)restore_rt, { 0, 0 } };
    CHECK(S4(NR_rt_sigaction, 10 /* SIGUSR1 */, &sa, 0, 8) == 0);
    long me = S0(NR_getpid);
    volatile u32 keep = 0xC0FFEE;
    CHECK(S2(NR_kill, me, 10) == 0);
    CHECKV(got_sig == 10, got_sig);
    CHECKV(got_code == 0 /* SI_USER */, got_code);
    CHECKV(got_pid == me, got_pid);
    CHECK(keep == 0xC0FFEE);
    CHECK(gs_read0() == 0x11223344);                    /* GS comes back too */
    struct sigaction32 old;
    CHECK(S4(NR_rt_sigaction, 10, 0, &old, 8) == 0);
    CHECK(old.handler == sa.handler && (old.flags & 4));
    /* the old frame and sigreturn (119) */
    struct old_sigaction32 os = { (u32)(unsigned long)on_old, 0, SA_RESTORER, (u32)(unsigned long)restore_old };
    CHECK(S3(NR_sigaction, 12 /* SIGUSR2 */, &os, 0) == 0);
    got_sig = 0;
    CHECK(S2(NR_kill, me, 12) == 0);
    CHECKV(got_sig == 112, got_sig);
    /* a blocked signal waits for the unblock */
    u64 set = 1ull << 9;
    got_sig = 0;
    CHECK(S4(NR_rt_sigprocmask, 0 /* SIG_BLOCK */, &set, 0, 8) == 0);
    S2(NR_kill, me, 10);
    CHECK(got_sig == 0);
    CHECK(S4(NR_rt_sigprocmask, 1 /* SIG_UNBLOCK */, &set, 0, 8) == 0);
    CHECK(got_sig == 10);
    /* on an alternate stack */
    static u8 alt[16384];
    struct { u32 sp; s32 flags; u32 size; } ss = { (u32)(unsigned long)alt, 0, sizeof alt }, oss;
    CHECK(S2(NR_sigaltstack, &ss, 0) == 0);
    CHECK(S2(NR_sigaltstack, 0, &oss) == 0);
    CHECK(oss.sp == ss.sp && oss.size == sizeof alt);
    sa.flags |= 0x08000000;                             /* SA_ONSTACK */
    S4(NR_rt_sigaction, 10, &sa, 0, 8);
    got_esp_align = 0;
    S2(NR_kill, me, 10);
    u32 lo = (u32)(unsigned long)alt;
    CHECKV(got_esp_align >= lo && got_esp_align < lo + sizeof alt, got_esp_align);
}

/* ---- processes ---- */

static void t_fork(void)
{
    long pid = S0(NR_fork);
    if (pid == 0) S1(NR_exit_group, 42);
    CHECKV(pid > 0, pid);
    int status = 0;
    CHECK(S3(NR_waitpid, pid, &status, 0) == pid);
    CHECKV(status == 42 << 8, status);
    /* wait4 with the rusage in its 32-bit layout */
    pid = S0(NR_fork);
    if (pid == 0) S1(NR_exit_group, 7);
    s32 ru[18];
    memset(ru, 0x55, sizeof ru);
    CHECK(S4(NR_wait4, pid, &status, 0, ru) == pid);
    CHECK(status == 7 << 8);
    CHECK(ru[1] >= 0 && ru[1] < 1000000 && ru[3] >= 0 && ru[3] < 1000000);    /* usec fields */
}

static void t_exec(void)
{
    long pid = S0(NR_fork);
    if (pid == 0) {
        char *argv[] = { self, "child", "two", 0 };
        S3(NR_execve, self, argv, envp0);
        S1(NR_exit_group, 99);
    }
    int status = 0;
    CHECK(S3(NR_waitpid, pid, &status, 0) == pid);
    CHECKV(status == 33 << 8, status);                  /* the child mode's answer */
}

/* clone: the child runs fn(arg) on its own stack, then exits. */
long clone_thread(u32 flags, void *stack, int *ptid, struct user_desc *tls, int *ctid,
                  void (*fn)(void *), void *arg);
__asm__(".text\n.globl clone_thread\nclone_thread:\n"
        "push %ebp\npush %ebx\npush %esi\npush %edi\n"
        "mov 24(%esp), %ecx\n"                  /* the child's stack: fn and arg on it */
        "mov 40(%esp), %eax\nsub $8, %ecx\nmov %eax, (%ecx)\n"
        "mov 44(%esp), %eax\nmov %eax, 4(%ecx)\n"
        "mov 20(%esp), %ebx\nmov 28(%esp), %edx\nmov 32(%esp), %esi\nmov 36(%esp), %edi\n"
        "mov $120, %eax\nint $0x80\n"
        "test %eax, %eax\njnz 1f\n"
        "pop %eax\ncall *%eax\n"                /* fn(arg): arg is now at (%esp) */
        "mov $1, %eax\nxor %ebx, %ebx\nint $0x80\n"
        "1:\npop %edi\npop %esi\npop %ebx\npop %ebp\nret\n");

static u32 child_tls[4] = { 0x55667788, 0, 0, 0 };
static volatile u32 child_saw, child_tid_seen;

static void child_fn(void *arg)
{
    child_saw = gs_read0() ^ (u32)(unsigned long)arg;
    child_tid_seen = (u32)S0(NR_gettid);
}

static void t_threads(void)
{
    static u8 stack[65536] __attribute__((aligned(16)));
    struct user_desc d = { tls_entry, (u32)(unsigned long)child_tls, 0xFFFFF, UD_FLAGS };
    static volatile int ctid = -1, ptid;
    u32 flags = 0x100 | 0x200 | 0x400 | 0x800 | 0x10000 | 0x40000 | 0x80000 | 0x100000 | 0x200000;
    /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */
    long tid = clone_thread(flags, stack + sizeof stack, (int *)&ptid, &d, (int *)&ctid, child_fn, (void *)1);
    CHECKV(tid > 0, tid);
    if (tid <= 0) return;
    CHECK(ptid == tid);
    /* wait for the kernel to clear ctid at the thread's exit */
    for (int i = 0; i < 200 && ctid != 0; i++) {
        struct { s64 s, ns; } t = { 0, 10000000 };
        int v = ctid;
        if (v) S6(NR_futex_time64, &ctid, 0 /* WAIT */, v, &t, 0, 0);
    }
    CHECK(ctid == 0);
    CHECKV(child_saw == (0x55667788 ^ 1), child_saw);   /* its own TLS */
    CHECK(child_tid_seen == (u32)tid);
    CHECK(gs_read0() == 0x11223344);                    /* ours is untouched */
    /* the old futex call, with a 32-bit timeout: it times out */
    volatile int word = 5;
    struct { s32 s, ns; } t32 = { 0, 20000000 };
    CHECKV(S6(NR_futex, &word, 0, 5, &t32, 0, 0) == -110 /* ETIMEDOUT */, 0);
}

/* ---- descriptors and sockets ---- */

struct iov { u32 base, len; };
struct msghdr { u32 name, namelen, iov, iovlen, control, controllen; s32 flags; };

static void t_io(void)
{
    int p[2];
    CHECK(S1(NR_pipe, p) == 0);
    struct iov v[2] = { { (u32)(unsigned long)"ab", 2 }, { (u32)(unsigned long)"cde", 3 } };
    CHECK(S3(NR_writev, p[1], v, 2) == 5);
    char x[3], y[2];
    struct iov w[2] = { { (u32)(unsigned long)x, 3 }, { (u32)(unsigned long)y, 2 } };
    CHECK(S3(NR_readv, p[0], w, 2) == 5);
    CHECK(x[0] == 'a' && x[2] == 'c' && y[1] == 'e');

    /* a socket pair, from both ways of asking */
    int s[2];
    CHECK(S4(NR_socketpair, 1 /* AF_UNIX */, 1 /* STREAM */, 0, s) == 0);
    int s2[2];
    u32 args[4] = { 1, 1, 0, (u32)(unsigned long)s2 };
    CHECK(S2(NR_socketcall, 8 /* SOCKETPAIR */, args) == 0);
    S1(NR_close, s2[0]);
    S1(NR_close, s2[1]);
    /* pass the pipe's write end across, then write through what came */
    u8 ctl[16];
    u32 h[3] = { 16, 1 /* SOL_SOCKET */, 1 /* SCM_RIGHTS */ };
    memcpy(ctl, h, 12);
    memcpy(ctl + 12, &p[1], 4);
    struct iov one = { (u32)(unsigned long)"F", 1 };
    struct msghdr m = { 0, 0, (u32)(unsigned long)&one, 1, (u32)(unsigned long)ctl, 16, 0 };
    CHECKV(S3(NR_sendmsg, s[0], &m, 0) == 1, 0);
    u8 rctl[32];
    memset(rctl, 0, sizeof rctl);
    char c = 0;
    struct iov rone = { (u32)(unsigned long)&c, 1 };
    struct msghdr r = { 0, 0, (u32)(unsigned long)&rone, 1, (u32)(unsigned long)rctl, sizeof rctl, 0 };
    CHECK(S3(NR_recvmsg, s[1], &r, 0) == 1);
    CHECK(c == 'F');
    u32 rh[3];
    memcpy(rh, rctl, 12);
    CHECKV(r.controllen == 16 && rh[0] == 16 && rh[1] == 1 && rh[2] == 1, r.controllen);
    int fd;
    memcpy(&fd, rctl + 12, 4);
    CHECK(fd > 2 && fd != p[1]);
    CHECK(S3(NR_write, fd, "Z", 1) == 1);
    char z = 0;
    CHECK(S3(NR_read, p[0], &z, 1) == 1 && z == 'Z');
    S1(NR_close, fd);
    S1(NR_close, s[0]);
    S1(NR_close, s[1]);
    S1(NR_close, p[0]);
    S1(NR_close, p[1]);
}

static void t_limits(void)
{
    u32 rl[2] = { 0, 0 };
    CHECK(S2(NR_ugetrlimit, 7 /* NOFILE */, rl) == 0);
    CHECK(rl[0] > 0 && rl[0] <= rl[1]);
}

static void t_maps(void)
{
    /* the kernel's own areas above 4 GiB are not listed */
    int fd = (int)S3(NR_open, "/proc/self/maps", 0, 0);
    CHECKV(fd >= 0, fd);
    if (fd < 0) return;
    static char b[16384];
    long n = 0, k;
    while (n < (long)sizeof b - 1 && (k = S3(NR_read, fd, b + n, sizeof b - 1 - n)) > 0) n += k;
    b[n] = 0;
    S1(NR_close, fd);
    CHECK(n > 0);
    int wide = 0;
    for (char *l = b; *l;) {
        int digits = 0;
        while (l[digits] && l[digits] != '-') digits++;
        if (digits > 8) wide = 1;
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
    CHECK(!wide);
    CHECK(has(b, "[stack]"));
}

int main(int argc, char **argv)
{
    if (argc > 1 && seq(argv[1], "child"))
        return argc == 3 && seq(argv[2], "two") && envp0 ? 33 : 1;
    out("ia32: a 32-bit program\n");
    run("basics", t_basics);
    run("auxv", t_auxv);
    run("memory", t_memory);
    run("tls", t_tls);
    run("files", t_files);
    run("locks", t_locks);
    run("time", t_time);
    run("signals", t_signals);
    run("fork", t_fork);
    run("exec", t_exec);
    run("threads", t_threads);
    run("io", t_io);
    run("limits", t_limits);
    run("maps", t_maps);
    return failures;
}

void start_c(u32 *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    envp0 = argv + argc + 1;
    char **e = envp0;
    while (*e) e++;
    auxv0 = (u32 *)(e + 1);
    self = argv[0];
    S1(NR_exit_group, main(argc, argv));
}

__asm__(".text\n.globl _start\n_start:\n"
        "xor %ebp, %ebp\nmov %esp, %eax\nand $-16, %esp\nsub $12, %esp\npush %eax\ncall start_c\nhlt\n");
