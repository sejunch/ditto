/*
 * sys_ia32.c: i386 programs' system calls (int $0x80).
 *
 * A 32-bit Linux program asks with its own numbers (Linux's
 * syscall_32.tbl) and its own argument registers: eax the number, ebx,
 * ecx, edx, esi, edi and ebp the arguments.  Most calls mean the same as
 * a 64-bit one and go straight to its handler, the arguments
 * zero-extended (a handler's int parameters see the low 32 bits, so
 * AT_FDCWD and -1 survive).  The others take or give structures whose
 * layout differs (longs and pointers are 32-bit, 64-bit fields are only
 * 4-byte aligned, time_t is 32-bit in the old calls) or split a 64-bit
 * value over two registers; for those this file converts.
 *
 * The handlers read and write user memory, so a converted structure has
 * to be in user memory too: each thread gets a scratch area of its own,
 * mapped above 4 GiB where the 32-bit program can neither see nor touch
 * it (and /proc/<pid>/maps leaves it out).  Each call uses it from the
 * start, so it needs no freeing; a restarted call converts again.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/seccomp.h>
#include <kernel/net.h>
#include <kernel/printk.h>
#include <kernel/time.h>
#include <kernel/vm.h>
#include <arch/cpu.h>
#include <arch/percpu.h>
#include <arch/smp.h>
#include <lib/string.h>

int64_t syscall_native(uint64_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f);
int64_t sys_nice(int inc);     /* sys_proc.c: i386 alone has it */
#define N(name, ...) N_(SYS_##name, __VA_ARGS__, 0, 0, 0, 0, 0, 0)
#define N_(nr, a, b, c, d, e, f, ...) syscall_native(nr, (uint64_t)(a), (uint64_t)(b), (uint64_t)(c), \
                                                     (uint64_t)(d), (uint64_t)(e), (uint64_t)(f))
#define FOURG 0x100000000ULL
#define LL(lo, hi) ((uint64_t)(uint32_t)(lo) | (uint64_t)(uint32_t)(hi) << 32)
#define NR_IA32 453                        /* fchmodat2 is the last: 452 */

/* ---- the scratch area ---- */

#define SCRATCH_SIZE (64 * 1024)
#define SCRATCH_BASE 0x10000000000ULL      /* 1 TiB; one area per thread upwards */

struct scr { uint64_t base, used; };

static uint64_t scratch_area(void)
{
    struct task *t = current;
    if (t->ia32_scratch) return t->ia32_scratch;
    struct mm *mm = t->mm;
    int64_t r = -EEXIST;
    mutex_lock(&mm->lock);
    for (uint64_t a = SCRATCH_BASE; r == -EEXIST && a < 2 * SCRATCH_BASE; a += SCRATCH_SIZE)
        r = mm_map(mm, a, SCRATCH_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, NULL, 0);
    mutex_unlock(&mm->lock);
    if (r < 0) return 0;
    t->ia32_scratch = (uint64_t)r;
    return t->ia32_scratch;
}

/* The thread is going, or execs: its scratch area with it, when others
 * still use the memory (the last user takes it all). */
void ia32_scratch_free(struct task *t, struct mm *mm)
{
    if (t->ia32_scratch && mm && mm->users > 1) {
        mutex_lock(&mm->lock);
        mm_unmap(mm, t->ia32_scratch, SCRATCH_SIZE);
        mutex_unlock(&mm->lock);
    }
    t->ia32_scratch = 0;
}

/* n bytes of scratch (user memory), 16-byte aligned; 0 when it is full. */
static uint64_t ua(struct scr *s, size_t n)
{
    if (!s->base && !(s->base = scratch_area())) return 0;
    n = (n + 15) & ~(size_t)15;
    if (n > SCRATCH_SIZE - s->used) return 0;
    uint64_t at = s->base + s->used;
    s->used += n;
    return at;
}

/* Scratch holding a copy of n kernel bytes. */
static uint64_t ua_put(struct scr *s, const void *k, size_t n)
{
    uint64_t at = ua(s, n);
    if (at && copy_to_user((void *)at, k, n)) return 0;
    return at;
}

static int get(void *k, uint64_t u, size_t n) { return copy_from_user(k, (const void *)u, n) ? -EFAULT : 0; }
static int put(uint64_t u, const void *k, size_t n) { return copy_to_user((void *)u, k, n) ? -EFAULT : 0; }

/* ---- time ---- */

struct ts32 { int32_t sec, nsec; };
struct ts64 { int64_t sec, nsec; };     /* timespec and timeval alike */

/* n 32-bit timespecs (or timevals) at u, widened into scratch; 0 for a
 * null u (*out 0), or -errno. */
static int ts_in(struct scr *s, uint64_t u, int n, uint64_t *out)
{
    *out = 0;
    if (!u) return 0;
    struct ts32 a[2];
    struct ts64 b[2];
    if (get(a, u, sizeof a[0] * (size_t)n)) return -EFAULT;
    for (int i = 0; i < n; i++) b[i] = (struct ts64){ a[i].sec, a[i].nsec };
    if (!(*out = ua_put(s, b, sizeof b[0] * (size_t)n))) return -ENOMEM;
    return 0;
}

/* Scratch for n 64-bit times, or 0 (*out) when u is null. */
static int ts_room(struct scr *s, uint64_t u, int n, uint64_t *out)
{
    *out = 0;
    if (!u) return 0;
    if (!(*out = ua(s, sizeof(struct ts64) * (size_t)n))) return -ENOMEM;
    return 0;
}

static int ts_out(uint64_t u, uint64_t k, int n)
{
    if (!u || !k) return 0;
    struct ts64 b[2];
    struct ts32 a[2];
    if (get(b, k, sizeof b[0] * (size_t)n)) return -EFAULT;
    for (int i = 0; i < n; i++) a[i] = (struct ts32){ (int32_t)b[i].sec, (int32_t)b[i].nsec };
    return put(u, a, sizeof a[0] * (size_t)n);
}

/* A call with n times in (at argument `in`) and/or out (at `out`); the
 * others pass through.  -1 for none. */
static int64_t timed(uint64_t nr, uint64_t *a, int in, int out, int n)
{
    struct scr s = { 0 };
    uint64_t uin = in >= 0 ? a[in] : 0, uout = out >= 0 ? a[out] : 0, k;
    int r;
    if (in >= 0) {
        if ((r = ts_in(&s, uin, n, &k))) return r;
        a[in] = k;
    }
    if (out >= 0 && out != in) {
        if ((r = ts_room(&s, uout, n, &k))) return r;
        a[out] = k;
    }
    int64_t ret = syscall_native(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (out >= 0 && (ret >= 0 || ret == -EINTR || ret == -ERESTART_RESTARTBLOCK)) {
        int e = ts_out(uout, a[out], n);
        if (e && ret >= 0) ret = e;
    }
    return ret;
}

static int64_t ia32_time(uint64_t ut)
{
    int64_t r = N(time, 0);
    int32_t v = (int32_t)r;
    if (r >= 0 && ut && put(ut, &v, 4)) return -EFAULT;
    return (int32_t)r;
}

struct rusage32 { struct ts32 utime, stime; int32_t rest[14]; };
struct rusage64 { struct ts64 utime, stime; int64_t rest[14]; };

static int rusage_out(uint64_t u, uint64_t k)
{
    if (!u) return 0;
    struct rusage64 b;
    struct rusage32 a;
    if (get(&b, k, sizeof b)) return -EFAULT;
    a.utime = (struct ts32){ (int32_t)b.utime.sec, (int32_t)b.utime.nsec };
    a.stime = (struct ts32){ (int32_t)b.stime.sec, (int32_t)b.stime.nsec };
    for (int i = 0; i < 14; i++) a.rest[i] = (int32_t)b.rest[i];
    return put(u, &a, sizeof a);
}

static int64_t ia32_wait4(uint64_t pid, uint64_t status, uint64_t opts, uint64_t uru)
{
    struct scr s = { 0 };
    uint64_t k = 0;
    if (uru && !(k = ua(&s, sizeof(struct rusage64)))) return -ENOMEM;
    int64_t r = N(wait4, pid, status, opts, k);
    if (r > 0 && uru && rusage_out(uru, k)) return -EFAULT;
    return r;
}

static int64_t ia32_getrusage(uint64_t who, uint64_t uru)
{
    struct scr s = { 0 };
    uint64_t k = ua(&s, sizeof(struct rusage64));
    if (!k) return -ENOMEM;
    int64_t r = N(getrusage, who, k);
    if (r == 0) r = rusage_out(uru, k);
    return r;
}

static int64_t ia32_times(uint64_t u)
{
    struct scr s = { 0 };
    uint64_t k = 0;
    if (u && !(k = ua(&s, 32))) return -ENOMEM;
    int64_t r = N(times, k);
    if (r >= 0 && u) {
        int64_t b[4];
        int32_t a[4];
        if (get(b, k, sizeof b)) return -EFAULT;
        for (int i = 0; i < 4; i++) a[i] = (int32_t)b[i];
        if (put(u, a, sizeof a)) return -EFAULT;
    }
    return (int32_t)r;
}

struct sysinfo64 {
    int64_t uptime;
    uint64_t loads[3];
    uint64_t totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    uint16_t procs, pad;
    uint32_t pad2;
    uint64_t totalhigh, freehigh;
    uint32_t mem_unit;
    char reserved[4];
};
struct sysinfo32 {
    int32_t uptime;
    uint32_t loads[3];
    uint32_t totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    uint16_t procs, pad;
    uint32_t totalhigh, freehigh;
    uint32_t mem_unit;
    char reserved[8];
};
_Static_assert(sizeof(struct sysinfo32) == 64, "sysinfo32");

static int64_t ia32_sysinfo(uint64_t u)
{
    struct scr s = { 0 };
    uint64_t k = ua(&s, sizeof(struct sysinfo64));
    if (!k) return -ENOMEM;
    int64_t r = N(sysinfo, k);
    if (r) return r;
    struct sysinfo64 b;
    if (get(&b, k, sizeof b)) return -EFAULT;
    /* Too much memory for 32 bits: count it in larger units, as Linux does. */
    uint32_t unit = b.mem_unit ? b.mem_unit : 1;
    uint64_t *m = &b.totalram;
    for (;;) {
        bool fits = true;
        for (int i = 0; i < 6; i++) if (m[i] > 0xFFFFFFFFULL) fits = false;
        if (fits || unit >= (1u << 30)) break;
        for (int i = 0; i < 6; i++) m[i] >>= 1;
        unit <<= 1;
    }
    struct sysinfo32 a;
    memset(&a, 0, sizeof a);
    a.uptime = (int32_t)b.uptime;
    for (int i = 0; i < 3; i++) a.loads[i] = (uint32_t)b.loads[i];
    a.totalram = (uint32_t)b.totalram; a.freeram = (uint32_t)b.freeram;
    a.sharedram = (uint32_t)b.sharedram; a.bufferram = (uint32_t)b.bufferram;
    a.totalswap = (uint32_t)b.totalswap; a.freeswap = (uint32_t)b.freeswap;
    a.procs = b.procs;
    a.mem_unit = unit;
    return put(u, &a, sizeof a);
}

/* ---- files ---- */

struct stat64_32 {
    uint64_t dev;
    uint8_t pad0[4];
    uint32_t ino32;
    uint32_t mode, nlink, uid, gid;
    uint64_t rdev;
    uint8_t pad3[4];
    int64_t size;
    uint32_t blksize;
    uint64_t blocks;
    uint32_t atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    uint64_t ino;
} __attribute__((packed));
_Static_assert(sizeof(struct stat64_32) == 96, "stat64");

/* A stat call whose buffer is argument `at`. */
static int64_t stat64_call(uint64_t nr, uint64_t *a, int at)
{
    struct scr s = { 0 };
    uint64_t u = a[at], k = ua(&s, sizeof(struct linux_stat));
    if (!k) return -ENOMEM;
    a[at] = k;
    int64_t r = syscall_native(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (r) return r;
    struct linux_stat b;
    if (get(&b, k, sizeof b)) return -EFAULT;
    struct stat64_32 o;
    memset(&o, 0, sizeof o);
    o.dev = b.st_dev;
    o.ino32 = (uint32_t)b.st_ino;
    o.mode = b.st_mode;
    o.nlink = (uint32_t)b.st_nlink;
    o.uid = b.st_uid;
    o.gid = b.st_gid;
    o.rdev = b.st_rdev;
    o.size = b.st_size;
    o.blksize = (uint32_t)b.st_blksize;
    o.blocks = (uint64_t)b.st_blocks;
    o.atime = (uint32_t)b.st_atime; o.atime_nsec = (uint32_t)b.st_atime_nsec;
    o.mtime = (uint32_t)b.st_mtime; o.mtime_nsec = (uint32_t)b.st_mtime_nsec;
    o.ctime = (uint32_t)b.st_ctime; o.ctime_nsec = (uint32_t)b.st_ctime_nsec;
    o.ino = b.st_ino;
    return put(u, &o, sizeof o);
}

struct statfs64k {
    int64_t type, bsize;
    uint64_t blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    int64_t namelen, frsize, flags, spare[4];
};
struct statfs64_32 {
    uint32_t type, bsize;
    uint64_t blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    uint32_t namelen, frsize, flags, spare[4];
} __attribute__((packed));
_Static_assert(sizeof(struct statfs64_32) == 84, "statfs64");
struct statfs_32 {
    uint32_t type, bsize, blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    uint32_t namelen, frsize, flags, spare[4];
};

/* statfs (wide false) or statfs64 (wide true) of a path or descriptor. */
static int64_t statfs_call(uint64_t nr, uint64_t what, uint64_t u, bool wide)
{
    struct scr s = { 0 };
    uint64_t k = ua(&s, sizeof(struct statfs64k));
    if (!k) return -ENOMEM;
    int64_t r = syscall_native(nr, what, k, 0, 0, 0, 0);
    if (r) return r;
    struct statfs64k b;
    if (get(&b, k, sizeof b)) return -EFAULT;
    if (wide) {
        struct statfs64_32 o = {
            (uint32_t)b.type, (uint32_t)b.bsize, b.blocks, b.bfree, b.bavail, b.files, b.ffree,
            { b.fsid[0], b.fsid[1] }, (uint32_t)b.namelen, (uint32_t)b.frsize, (uint32_t)b.flags, { 0 } };
        return put(u, &o, sizeof o);
    }
    if ((b.blocks | b.bfree | b.bavail) >> 32 || (b.files | b.ffree) >> 32) return -EOVERFLOW;
    struct statfs_32 o = {
        (uint32_t)b.type, (uint32_t)b.bsize, (uint32_t)b.blocks, (uint32_t)b.bfree, (uint32_t)b.bavail,
        (uint32_t)b.files, (uint32_t)b.ffree, { b.fsid[0], b.fsid[1] },
        (uint32_t)b.namelen, (uint32_t)b.frsize, (uint32_t)b.flags, { 0 } };
    return put(u, &o, sizeof o);
}

struct iov32 { uint32_t base, len; };
struct iov64 { uint64_t base, len; };

/* cnt 32-bit iovecs at u, widened into scratch. */
static int iov_in(struct scr *s, uint64_t u, uint64_t cnt, uint64_t *out)
{
    if (cnt > 1024) return -EINVAL;
    *out = 0;
    if (!cnt) { *out = ua(s, 16); return *out ? 0 : -ENOMEM; }
    uint64_t k = ua(s, cnt * sizeof(struct iov64));
    if (!k) return -ENOMEM;
    struct iov32 a[32];
    struct iov64 b[32];
    for (uint64_t i = 0; i < cnt; i += 32) {
        uint64_t n = cnt - i < 32 ? cnt - i : 32;
        if (get(a, u + i * sizeof a[0], n * sizeof a[0])) return -EFAULT;
        for (uint64_t j = 0; j < n; j++) b[j] = (struct iov64){ a[j].base, a[j].len };
        if (put(k + i * sizeof b[0], b, n * sizeof b[0])) return -EFAULT;
    }
    *out = k;
    return 0;
}

/* readv and the like: the iovec is argument 1, its count argument 2. */
static int64_t iov_call(uint64_t nr, uint64_t *a)
{
    struct scr s = { 0 };
    uint64_t k;
    int r = iov_in(&s, a[1], a[2], &k);
    if (r) return r;
    a[1] = k;
    return syscall_native(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
}

struct flock32 { int16_t type, whence; int32_t start, len, pid; };
struct flock64_32 { int16_t type, whence; int64_t start, len; int32_t pid; } __attribute__((packed));
struct flock64k { int16_t type, whence; int64_t start, len; int32_t pid; };

#define F_GETLK 5
#define F_SETLK 6
#define F_SETLKW 7
#define F_GETLK64 12
#define F_SETLK64 13
#define F_SETLKW64 14
#define F_OFD_GETLK 36
#define F_OFD_SETLK 37
#define F_OFD_SETLKW 38

static int64_t ia32_fcntl(uint64_t fd, uint64_t cmd, uint64_t arg, bool is64)
{
    bool small = cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW;
    bool big = is64 && (cmd == F_GETLK64 || cmd == F_SETLK64 || cmd == F_SETLKW64 ||
                        cmd == F_OFD_GETLK || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW);
    if (!small && !big) {
        if (cmd == F_GETLK64 || cmd == F_SETLK64 || cmd == F_SETLKW64) return -EINVAL;
        return N(fcntl, fd, cmd, arg);
    }
    struct flock64k l;
    if (small) {
        struct flock32 a;
        if (get(&a, arg, sizeof a)) return -EFAULT;
        l = (struct flock64k){ a.type, a.whence, a.start, a.len, a.pid };
    } else {
        struct flock64_32 a;
        if (get(&a, arg, sizeof a)) return -EFAULT;
        l = (struct flock64k){ a.type, a.whence, a.start, a.len, a.pid };
    }
    uint64_t ncmd = cmd == F_GETLK64 ? F_GETLK : cmd == F_SETLK64 ? F_SETLK : cmd == F_SETLKW64 ? F_SETLKW : cmd;
    struct scr s = { 0 };
    uint64_t k = ua_put(&s, &l, sizeof l);
    if (!k) return -ENOMEM;
    int64_t r = N(fcntl, fd, ncmd, k);
    if (r == 0 && (ncmd == F_GETLK || ncmd == F_OFD_GETLK)) {
        if (get(&l, k, sizeof l)) return -EFAULT;
        if (small) {
            if (l.start > 0x7FFFFFFF || l.len > 0x7FFFFFFF) return -EOVERFLOW;
            struct flock32 a = { l.type, l.whence, (int32_t)l.start, (int32_t)l.len, l.pid };
            return put(arg, &a, sizeof a);
        }
        struct flock64_32 a = { l.type, l.whence, l.start, l.len, l.pid };
        return put(arg, &a, sizeof a);
    }
    return r;
}

static int64_t ia32_sendfile(uint64_t out, uint64_t in, uint64_t uoff, uint64_t count)
{
    if (!uoff) return N(sendfile, out, in, 0, count);
    int32_t o;
    if (get(&o, uoff, 4)) return -EFAULT;
    int64_t wide = o;
    struct scr s = { 0 };
    uint64_t k = ua_put(&s, &wide, 8);
    if (!k) return -ENOMEM;
    int64_t r = N(sendfile, out, in, k, count);
    if (get(&wide, k, 8)) return -EFAULT;
    o = (int32_t)wide;
    if (put(uoff, &o, 4)) return -EFAULT;
    return r;
}

/* A NULL-terminated array of 32-bit pointers, widened into scratch (the
 * chunks of scratch follow each other, nothing else being taken
 * meanwhile). */
static int ptrs_in(struct scr *s, uint64_t u, uint64_t *out)
{
    *out = 0;
    if (!u) return 0;
    uint64_t k = 0;
    for (uint64_t n = 0;; n++) {
        uint32_t p;
        if (get(&p, u + n * 4, 4)) return -EFAULT;
        if (n % 512 == 0) {
            uint64_t at = ua(s, 512 * 8);
            if (!at) return -E2BIG;
            if (!k) k = at;
        }
        uint64_t w = p;
        if (put(k + n * 8, &w, 8)) return -EFAULT;
        if (!p) break;
    }
    *out = k;
    return 0;
}

static int64_t ia32_execve(uint64_t dfd, uint64_t path, uint64_t argv, uint64_t envp, uint64_t flags, bool at)
{
    struct scr s = { 0 };
    uint64_t ka, ke;
    int r = ptrs_in(&s, argv, &ka);
    if (!r) r = ptrs_in(&s, envp, &ke);
    if (r) return r;
    return at ? N(execveat, dfd, path, ka, ke, flags) : N(execve, path, ka, ke);
}

/* ---- memory ---- */

static int64_t ia32_mmap(uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, uint64_t fd, uint64_t off)
{
    if (len > FOURG || (flags & 0x40 /* MAP_32BIT: 64-bit only */)) return -EINVAL;
    bool fixed = flags & (MAP_FIXED | MAP_FIXED_NOREPLACE);
    if (addr + ALIGN_UP(len, PAGE_SIZE) > FOURG) {
        if (fixed) return -ENOMEM;
        addr = 0;                                   /* a hint it cannot have */
    }
    int64_t r = N(mmap, addr, len, prot, flags, (int32_t)fd, off);
    if (r >= 0 && (uint64_t)r + len > FOURG) {      /* cannot happen: the gaps are below 4 GiB */
        N(munmap, r, len);
        return -ENOMEM;
    }
    return r;
}

static int64_t ia32_old_mmap(uint64_t u)
{
    uint32_t a[6];
    if (get(a, u, sizeof a)) return -EFAULT;
    if (a[5] & (PAGE_SIZE - 1)) return -EINVAL;
    return ia32_mmap(a[0], a[1], a[2], a[3], a[4], a[5]);
}

static int64_t ia32_mremap(uint64_t old, uint64_t oldlen, uint64_t newlen, uint64_t flags, uint64_t newaddr)
{
    if (flags & 2 /* MREMAP_FIXED */) {
        if (newaddr + ALIGN_UP(newlen, PAGE_SIZE) > FOURG) return -EINVAL;
    } else if (old + ALIGN_UP(newlen, PAGE_SIZE) > FOURG && !(flags & 1 /* MAYMOVE */)) {
        return -ENOMEM;
    }
    int64_t r = N(mremap, old, oldlen, newlen, flags, newaddr);
    if (r >= 0 && (uint64_t)r + newlen > FOURG) {
        /* grown in place over 4 GiB: give back what it may not have */
        N(mremap, r, newlen, oldlen, 0, 0);
        return -ENOMEM;
    }
    return r;
}

/* ---- signals ---- */

struct sigaction32 { uint32_t handler, flags, restorer; uint32_t mask[2]; };
struct old_sigaction32 { uint32_t handler, mask, flags, restorer; };

static int64_t ia32_rt_sigaction(uint64_t sig, uint64_t uact, uint64_t uold, uint64_t size)
{
    if (size != 8) return -EINVAL;
    struct scr s = { 0 };
    uint64_t kact = 0, kold = 0;
    if (uact) {
        struct sigaction32 a;
        if (get(&a, uact, sizeof a)) return -EFAULT;
        struct k_sigaction b = { a.handler, a.flags, a.restorer, 0 };
        memcpy(&b.mask, a.mask, 8);
        if (!(kact = ua_put(&s, &b, sizeof b))) return -ENOMEM;
    }
    if (uold && !(kold = ua(&s, sizeof(struct k_sigaction)))) return -ENOMEM;
    int64_t r = N(rt_sigaction, sig, kact, kold, 8);
    if (r || !uold) return r;
    struct k_sigaction b;
    if (get(&b, kold, sizeof b)) return -EFAULT;
    struct sigaction32 a = { (uint32_t)b.handler, (uint32_t)b.flags, (uint32_t)b.restorer, { 0 } };
    memcpy(a.mask, &b.mask, 8);
    return put(uold, &a, sizeof a);
}

static int64_t ia32_sigaction(uint64_t sig, uint64_t uact, uint64_t uold)
{
    struct scr s = { 0 };
    uint64_t kact = 0, kold = 0;
    if (uact) {
        struct old_sigaction32 a;
        if (get(&a, uact, sizeof a)) return -EFAULT;
        struct k_sigaction b = { a.handler, a.flags, a.restorer, a.mask };
        if (!(kact = ua_put(&s, &b, sizeof b))) return -ENOMEM;
    }
    if (uold && !(kold = ua(&s, sizeof(struct k_sigaction)))) return -ENOMEM;
    int64_t r = N(rt_sigaction, sig, kact, kold, 8);
    if (r || !uold) return r;
    struct k_sigaction b;
    if (get(&b, kold, sizeof b)) return -EFAULT;
    struct old_sigaction32 a = { (uint32_t)b.handler, (uint32_t)b.mask, (uint32_t)b.flags, (uint32_t)b.restorer };
    return put(uold, &a, sizeof a);
}

static int64_t ia32_sigprocmask(uint64_t how, uint64_t uset, uint64_t uold)
{
    struct scr s = { 0 };
    uint64_t kset = 0, kold = 0;
    if (uset) {
        uint32_t m;
        if (get(&m, uset, 4)) return -EFAULT;
        uint64_t w = m;
        if (how == 2 /* SIG_SETMASK: the high half stays */) {
            uint64_t cur;
            uint64_t kc = ua(&s, 8);
            if (!kc || N(rt_sigprocmask, 0, 0, kc, 8) || get(&cur, kc, 8)) return -EFAULT;
            w |= cur & ~0xFFFFFFFFULL;
        }
        if (!(kset = ua_put(&s, &w, 8))) return -ENOMEM;
    }
    if (uold && !(kold = ua(&s, 8))) return -ENOMEM;
    int64_t r = N(rt_sigprocmask, how, kset, kold, 8);
    if (r || !uold) return r;
    uint64_t o;
    if (get(&o, kold, 8)) return -EFAULT;
    uint32_t lo = (uint32_t)o;
    return put(uold, &lo, 4);
}

static int64_t ia32_sigpending(uint64_t u)
{
    struct scr s = { 0 };
    uint64_t k = ua(&s, 8);
    if (!k) return -ENOMEM;
    int64_t r = N(rt_sigpending, k, 8);
    uint64_t v;
    if (r || get(&v, k, 8)) return r ? r : -EFAULT;
    uint32_t lo = (uint32_t)v;
    return put(u, &lo, 4);
}

static int64_t ia32_sigsuspend(uint64_t mask)
{
    struct scr s = { 0 };
    uint64_t w = (uint32_t)mask;
    uint64_t k = ua_put(&s, &w, 8);
    if (!k) return -ENOMEM;
    return N(rt_sigsuspend, k, 8);
}

struct stack32 { uint32_t sp; int32_t flags; uint32_t size; };
struct stack64 { uint64_t sp; int32_t flags, pad; uint64_t size; };

static int64_t ia32_sigaltstack(uint64_t uss, uint64_t uoss)
{
    struct scr s = { 0 };
    uint64_t kss = 0, koss = 0;
    if (uss) {
        struct stack32 a;
        if (get(&a, uss, sizeof a)) return -EFAULT;
        struct stack64 b = { a.sp, a.flags, 0, a.size };
        if (!(kss = ua_put(&s, &b, sizeof b))) return -ENOMEM;
    }
    if (uoss && !(koss = ua(&s, sizeof(struct stack64)))) return -ENOMEM;
    int64_t r = N(sigaltstack, kss, koss);
    if (r || !uoss) return r;
    struct stack64 b;
    if (get(&b, koss, sizeof b)) return -EFAULT;
    struct stack32 a = { (uint32_t)b.sp, b.flags, (uint32_t)b.size };
    return put(uoss, &a, sizeof a);
}

/* siginfo from an i386 program (sigqueue): the same three ints, then
 * pid, uid and the value, each 32 bits. */
static int siginfo_in(struct scr *s, uint64_t u, uint64_t *out)
{
    uint8_t raw[128];
    if (get(raw, u, sizeof raw)) return -EFAULT;
    struct ksiginfo k;
    memset(&k, 0, sizeof k);
    int32_t h[6];
    memcpy(h, raw, sizeof h);
    k.si_signo = h[0];
    k.si_errno = h[1];
    k.si_code = h[2];
    k.kill.pid = h[3];
    k.kill.uid = (uint32_t)h[4];
    k.kill.value = (uint32_t)h[5];
    if (!(*out = ua_put(s, &k, sizeof k))) return -ENOMEM;
    return 0;
}

static int siginfo_out(uint64_t u, uint64_t k)
{
    if (!u) return 0;
    struct ksiginfo b;
    uint8_t a[128];
    if (get(&b, k, sizeof b)) return -EFAULT;
    siginfo_to32(&b, a);
    return put(u, a, sizeof a);
}

static int64_t ia32_sigqueueinfo(uint64_t nr, uint64_t *a, int at)
{
    struct scr s = { 0 };
    uint64_t k;
    int r = siginfo_in(&s, a[at], &k);
    if (r) return r;
    a[at] = k;
    return syscall_native(nr, a[0], a[1], a[2], a[3], 0, 0);
}

static int64_t ia32_sigtimedwait(uint64_t set, uint64_t uinfo, uint64_t uts, uint64_t size, bool ts64)
{
    struct scr s = { 0 };
    uint64_t ki = 0, kt = uts;
    if (uinfo && !(ki = ua(&s, sizeof(struct ksiginfo)))) return -ENOMEM;
    if (!ts64) {
        int r = ts_in(&s, uts, 1, &kt);
        if (r) return r;
    }
    int64_t r = N(rt_sigtimedwait, set, ki, kt, size);
    if (r > 0 && uinfo && siginfo_out(uinfo, ki)) return -EFAULT;
    return r;
}

static int64_t ia32_waitid(uint64_t which, uint64_t id, uint64_t uinfo, uint64_t opts, uint64_t uru)
{
    struct scr s = { 0 };
    uint64_t ki = 0, kr = 0;
    if (uinfo && !(ki = ua(&s, sizeof(struct ksiginfo)))) return -ENOMEM;
    if (uru && !(kr = ua(&s, sizeof(struct rusage64)))) return -ENOMEM;
    if (ki) {
        struct ksiginfo z;
        memset(&z, 0, sizeof z);
        if (put(ki, &z, sizeof z)) return -EFAULT;
    }
    int64_t r = N(waitid, which, id, ki, opts, kr);
    if (r == 0) {
        if (uinfo && siginfo_out(uinfo, ki)) return -EFAULT;
        if (uru && rusage_out(uru, kr)) return -EFAULT;
    }
    return r;
}

/* ---- futexes and select ---- */

static int64_t ia32_futex(uint64_t *a)
{
    int cmd = (int)a[1] & 127;
    /* the timeout is a timespec for the waits, a number for the requeues */
    if (a[3] && (cmd == 0 || cmd == 6 || cmd == 9 || cmd == 11 /* WAIT, LOCK_PI, WAIT_BITSET, WAIT_REQUEUE_PI */))
        return timed(SYS_futex, a, 3, -1, 1);
    return syscall_native(SYS_futex, a[0], a[1], a[2], a[3], a[4], a[5]);
}

/* pselect6's sixth argument: { sigset pointer, size }, 32-bit here. */
static int sigarg_in(struct scr *s, uint64_t u, uint64_t *out)
{
    *out = 0;
    if (!u) return 0;
    uint32_t p[2];
    if (get(p, u, sizeof p)) return -EFAULT;
    uint64_t w[2] = { p[0], p[1] };
    if (!(*out = ua_put(s, w, sizeof w))) return -ENOMEM;
    return 0;
}

static int64_t ia32_pselect6(uint64_t *a, bool ts64)
{
    struct scr s = { 0 };
    uint64_t sig, uts = a[4], kt = uts;
    int r = sigarg_in(&s, a[5], &sig);
    if (!r && !ts64) r = ts_in(&s, uts, 1, &kt);
    if (r) return r;
    int64_t ret = N(pselect6, a[0], a[1], a[2], a[3], kt, sig);
    if (!ts64 && uts) ts_out(uts, kt, 1);
    return ret;
}

static int64_t ia32_select(uint64_t n, uint64_t in, uint64_t out, uint64_t ex, uint64_t utv)
{
    struct scr s = { 0 };
    uint64_t kt;
    int r = ts_in(&s, utv, 1, &kt);
    if (r) return r;
    int64_t ret = N(select, n, in, out, ex, kt);
    if (utv) ts_out(utv, kt, 1);
    return ret;
}

static int64_t ia32_old_select(uint64_t u)
{
    uint32_t a[5];
    if (get(a, u, sizeof a)) return -EFAULT;
    return ia32_select(a[0], a[1], a[2], a[3], a[4]);
}

/* ---- sockets ---- */

struct msghdr32 { uint32_t name, namelen, iov, iovlen, control, controllen; int32_t flags; };
struct msghdr64 { uint64_t name; uint32_t namelen, pad; uint64_t iov, iovlen, control, controllen;
                  int32_t flags, pad2; };
struct cmsg32 { uint32_t len; int32_t level, type; };
struct cmsg64 { uint64_t len; int32_t level, type; };
#define CMSG32_ALIGN(n) (((n) + 3) & ~(size_t)3)
#define CMSG64_ALIGN(n) (((n) + 7) & ~(size_t)7)
#define CONTROL_MAX 8192

struct msgconv {
    uint64_t u;                 /* the program's msghdr */
    struct msghdr32 m;
    uint64_t k;                 /* ours, in scratch */
    uint64_t kcontrol;
};

/* A program's msghdr as ours: the iovec and (sending) the control
 * messages converted, or (receiving) room for them. */
static int msg_in(struct scr *s, uint64_t u, bool send, struct msgconv *c)
{
    c->u = u;
    if (get(&c->m, u, sizeof c->m)) return -EFAULT;
    struct msghdr64 b;
    memset(&b, 0, sizeof b);
    b.name = c->m.name;
    b.namelen = c->m.namelen;
    b.iovlen = c->m.iovlen;
    b.flags = c->m.flags;
    int r = iov_in(s, c->m.iov, c->m.iovlen, &b.iov);
    if (r) return r;
    c->kcontrol = 0;
    if (c->m.control && c->m.controllen) {
        size_t len = c->m.controllen < CONTROL_MAX ? c->m.controllen : CONTROL_MAX;
        if (send) {
            uint8_t *in = kmalloc(len), *out = kmalloc(2 * len + 64);
            if (!in || !out) { kfree(in); kfree(out); return -ENOMEM; }
            size_t o = 0;
            r = get(in, c->m.control, len);
            for (size_t i = 0; !r && i + sizeof(struct cmsg32) <= len;) {
                struct cmsg32 h;
                memcpy(&h, in + i, sizeof h);
                if (h.len < sizeof h || h.len > len - i) { r = -EINVAL; break; }
                size_t data = h.len - sizeof h;
                struct cmsg64 w = { sizeof w + data, h.level, h.type };
                memcpy(out + o, &w, sizeof w);
                memcpy(out + o + sizeof w, in + i + sizeof h, data);
                size_t step = CMSG64_ALIGN(sizeof w + data);
                memset(out + o + sizeof w + data, 0, step - sizeof w - data);
                o += step;
                i += CMSG32_ALIGN(h.len);
            }
            if (!r && o && !(c->kcontrol = ua_put(s, out, o))) r = -ENOMEM;
            kfree(in);
            kfree(out);
            if (r) return r;
            b.controllen = o;
        } else {
            size_t room = 2 * len + 64;
            if (!(c->kcontrol = ua(s, room))) return -ENOMEM;
            b.controllen = room;
        }
        b.control = c->kcontrol;
    }
    if (!(c->k = ua_put(s, &b, sizeof b))) return -ENOMEM;
    return 0;
}

/* After a receive: name length, flags and the control messages back in
 * the program's layout. */
static int msg_out(struct msgconv *c)
{
    struct msghdr64 b;
    if (get(&b, c->k, sizeof b)) return -EFAULT;
    struct msghdr32 m = c->m;
    m.namelen = b.namelen;
    m.flags = b.flags;
    size_t used = 0;
    if (c->kcontrol && b.controllen) {
        size_t len = b.controllen < 2 * CONTROL_MAX + 64 ? b.controllen : 2 * CONTROL_MAX + 64;
        uint8_t *in = kmalloc(len), *out = kmalloc(c->m.controllen < CONTROL_MAX ? c->m.controllen : CONTROL_MAX);
        size_t room = c->m.controllen < CONTROL_MAX ? c->m.controllen : CONTROL_MAX;
        if (!in || !out) { kfree(in); kfree(out); return -ENOMEM; }
        int r = get(in, c->kcontrol, len);
        for (size_t i = 0; !r && i + sizeof(struct cmsg64) <= len;) {
            struct cmsg64 h;
            memcpy(&h, in + i, sizeof h);
            if (h.len < sizeof h || h.len > len - i) break;
            size_t data = h.len - sizeof h;
            size_t need = sizeof(struct cmsg32) + data;
            if (used + need > room) {
                m.flags |= MSG_CTRUNC;
                /* what fits of a list of descriptors: whole ones only */
                if (h.level == SOL_SOCKET && h.type == SCM_RIGHTS && used + sizeof(struct cmsg32) + 4 <= room)
                    data = (room - used - sizeof(struct cmsg32)) & ~(size_t)3;
                else
                    break;
                need = sizeof(struct cmsg32) + data;
            }
            struct cmsg32 w = { (uint32_t)need, h.level, h.type };
            memcpy(out + used, &w, sizeof w);
            memcpy(out + used + sizeof w, in + i + sizeof h, data);
            size_t step = CMSG32_ALIGN(need);
            if (used + step > room) step = room - used;
            memset(out + used + need, 0, step - need);
            used += step;
            i += CMSG64_ALIGN(h.len);
        }
        if (!r && used) r = put(c->m.control, out, used);
        kfree(in);
        kfree(out);
        if (r) return r;
    }
    m.controllen = (uint32_t)used;
    return put(c->u, &m, sizeof m);
}

static int64_t ia32_sendmsg(uint64_t fd, uint64_t u, uint64_t flags)
{
    struct scr s = { 0 };
    struct msgconv c;
    int r = msg_in(&s, u, true, &c);
    if (r) return r;
    return N(sendmsg, fd, c.k, flags);
}

static int64_t ia32_recvmsg(uint64_t fd, uint64_t u, uint64_t flags)
{
    struct scr s = { 0 };
    struct msgconv c;
    int r = msg_in(&s, u, false, &c);
    if (r) return r;
    int64_t ret = N(recvmsg, fd, c.k, flags);
    if (ret >= 0 && (r = msg_out(&c))) return r;
    return ret;
}

#define MMSG_MAX 16

/* sendmmsg and recvmmsg: up to MMSG_MAX messages a call (a caller loops
 * for the rest, as it must anyway). */
static int64_t ia32_mmsg(uint64_t fd, uint64_t uvec, uint64_t vlen, uint64_t flags, uint64_t uts,
                         bool send, bool ts64)
{
    if (vlen > MMSG_MAX) vlen = MMSG_MAX;
    if (!vlen) return 0;
    struct scr s = { 0 };
    struct msgconv c[MMSG_MAX];
    uint64_t kvec = ua(&s, vlen * 64);
    if (!kvec) return -ENOMEM;
    for (uint64_t i = 0; i < vlen; i++) {
        int r = msg_in(&s, uvec + i * 32, send, &c[i]);
        if (r) return r;
        uint8_t m[64] = { 0 };
        if (get(m, c[i].k, 56) || put(kvec + i * 64, m, 64)) return -EFAULT;
    }
    uint64_t kt = uts;
    if (!send && !ts64) {
        int r = ts_in(&s, uts, 1, &kt);
        if (r) return r;
    }
    int64_t n = send ? N(sendmmsg, fd, kvec, vlen, flags) : N(recvmmsg, fd, kvec, vlen, flags, kt);
    for (int64_t i = 0; i < n; i++) {
        uint8_t m[64];
        if (get(m, kvec + (uint64_t)i * 64, 64)) return -EFAULT;
        uint32_t len;
        memcpy(&len, m + 56, 4);
        if (!send) {
            if (put(c[i].k, m, 56) || msg_out(&c[i])) return -EFAULT;
        }
        if (put(uvec + (uint64_t)i * 32 + 28, &len, 4)) return -EFAULT;
    }
    if (!send && !ts64 && uts) ts_out(uts, kt, 1);
    return n;
}

#define SO_RCVTIMEO_OLD 20
#define SO_SNDTIMEO_OLD 21
#define SO_RCVTIMEO_NEW 66
#define SO_SNDTIMEO_NEW 67

static int64_t ia32_setsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t uval, uint64_t len)
{
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO_OLD || name == SO_SNDTIMEO_OLD)) {
        if (len < 8) return -EINVAL;
        struct scr s = { 0 };
        uint64_t k;
        int r = ts_in(&s, uval, 1, &k);
        if (r) return r;
        return N(setsockopt, fd, level, name, k, 16);
    }
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO_NEW || name == SO_SNDTIMEO_NEW))
        name = name == SO_RCVTIMEO_NEW ? SO_RCVTIMEO_OLD : SO_SNDTIMEO_OLD;
    return N(setsockopt, fd, level, name, uval, len);
}

static int64_t ia32_getsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t uval, uint64_t ulen)
{
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO_OLD || name == SO_SNDTIMEO_OLD)) {
        uint32_t len;
        if (get(&len, ulen, 4)) return -EFAULT;
        if (len < 8) return -EINVAL;
        struct scr s = { 0 };
        uint32_t klen = 16;
        uint64_t k = ua(&s, 16), kl = ua_put(&s, &klen, 4);
        if (!k || !kl) return -ENOMEM;
        int64_t r = N(getsockopt, fd, level, name, k, kl);
        if (r) return r;
        len = 8;
        if (ts_out(uval, k, 1) || put(ulen, &len, 4)) return -EFAULT;
        return 0;
    }
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO_NEW || name == SO_SNDTIMEO_NEW))
        name = name == SO_RCVTIMEO_NEW ? SO_RCVTIMEO_OLD : SO_SNDTIMEO_OLD;
    return N(getsockopt, fd, level, name, uval, ulen);
}

/* socketcall(2): the socket calls of old, through one number. */
static int64_t ia32_socketcall(uint64_t call, uint64_t uargs)
{
    static const uint8_t nargs[21] = { 0, 3, 3, 3, 2, 3, 3, 3, 4, 4, 4, 6, 6, 2, 5, 5, 3, 3, 4, 5, 4 };
    if (call < 1 || call > 20) return -EINVAL;
    uint32_t v[6] = { 0 };
    if (get(v, uargs, nargs[call] * 4u)) return -EFAULT;
    uint64_t a = v[0], b = v[1], c = v[2], d = v[3], e = v[4], f = v[5];
    switch (call) {
    case 1: return N(socket, a, b, c);
    case 2: return N(bind, a, b, c);
    case 3: return N(connect, a, b, c);
    case 4: return N(listen, a, b);
    case 5: return N(accept, a, b, c);
    case 6: return N(getsockname, a, b, c);
    case 7: return N(getpeername, a, b, c);
    case 8: return N(socketpair, a, b, c, d);
    case 9: return N(sendto, a, b, c, d, 0, 0);
    case 10: return N(recvfrom, a, b, c, d, 0, 0);
    case 11: return N(sendto, a, b, c, d, e, f);
    case 12: return N(recvfrom, a, b, c, d, e, f);
    case 13: return N(shutdown, a, b);
    case 14: return ia32_setsockopt(a, b, c, d, e);
    case 15: return ia32_getsockopt(a, b, c, d, e);
    case 16: return ia32_sendmsg(a, b, c);
    case 17: return ia32_recvmsg(a, b, c);
    case 18: return N(accept4, a, b, c, d);
    case 19: return ia32_mmsg(a, b, c, d, e, false, false);
    case 20: return ia32_mmsg(a, b, c, d, 0, true, false);
    }
    return -EINVAL;
}

/* ---- System V shared memory ---- */

#define IPC_64 0x100

struct ipc64_perm32 { int32_t key; uint32_t uid, gid, cuid, cgid; uint16_t mode, pad1, seq, pad2;
                      uint32_t unused1, unused2; };
struct shmid64_ds32 { struct ipc64_perm32 perm; uint32_t segsz; uint32_t atime, atime_high,
                      dtime, dtime_high, ctime, ctime_high; int32_t cpid, lpid; uint32_t nattch,
                      unused4, unused5; };
_Static_assert(sizeof(struct shmid64_ds32) == 84, "shmid64_ds");
struct ipc64_permk { int32_t key; uint32_t uid, gid, cuid, cgid; uint16_t mode, pad1, seq, pad2;
                     uint64_t unused1, unused2; };
struct shmid64_dsk { struct ipc64_permk perm; uint64_t segsz; int64_t atime, dtime, ctime;
                     int32_t cpid, lpid; uint64_t nattch, unused4, unused5; };

static int64_t ia32_shmctl(uint64_t id, uint64_t cmd, uint64_t u)
{
    int c = (int)cmd & ~IPC_64;
    bool v64 = cmd & IPC_64;
    struct scr s = { 0 };
    uint64_t k = ua(&s, 128);
    if (!k) return -ENOMEM;
    switch (c) {
    case 0 /* IPC_RMID */: case 11 /* SHM_LOCK */: case 12 /* SHM_UNLOCK */:
        return N(shmctl, id, c, 0);
    case 1 /* IPC_SET */: {
        if (!v64) return -EINVAL;
        struct shmid64_ds32 a;
        if (get(&a, u, sizeof a)) return -EFAULT;
        struct shmid64_dsk b;
        memset(&b, 0, sizeof b);
        b.perm.uid = a.perm.uid;
        b.perm.gid = a.perm.gid;
        b.perm.mode = a.perm.mode;
        if (put(k, &b, sizeof b)) return -EFAULT;
        return N(shmctl, id, c | IPC_64, k);
    }
    case 2 /* IPC_STAT */: case 13 /* SHM_STAT */: case 15 /* SHM_STAT_ANY */: {
        if (!v64) return -EINVAL;               /* glibc always asks for the 64 layout */
        int64_t r = N(shmctl, id, c | IPC_64, k);
        if (r < 0) return r;
        struct shmid64_dsk b;
        if (get(&b, k, sizeof b)) return -EFAULT;
        struct shmid64_ds32 a;
        memset(&a, 0, sizeof a);
        a.perm = (struct ipc64_perm32){ b.perm.key, b.perm.uid, b.perm.gid, b.perm.cuid, b.perm.cgid,
                                        b.perm.mode, 0, b.perm.seq, 0, 0, 0 };
        a.segsz = (uint32_t)b.segsz;
        a.atime = (uint32_t)b.atime; a.atime_high = (uint32_t)((uint64_t)b.atime >> 32);
        a.dtime = (uint32_t)b.dtime; a.dtime_high = (uint32_t)((uint64_t)b.dtime >> 32);
        a.ctime = (uint32_t)b.ctime; a.ctime_high = (uint32_t)((uint64_t)b.ctime >> 32);
        a.cpid = b.cpid;
        a.lpid = b.lpid;
        a.nattch = (uint32_t)b.nattch;
        return put(u, &a, sizeof a) ? -EFAULT : r;
    }
    case 3 /* IPC_INFO */: case 14 /* SHM_INFO */: {
        int64_t r = N(shmctl, id, c | IPC_64, k);
        if (r < 0) return r;
        uint64_t b[9];
        uint32_t a[9];
        if (get(b, k, sizeof b)) return -EFAULT;
        if (c == 3) {
            for (int i = 0; i < 9; i++) a[i] = (uint32_t)(b[i] > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : b[i]);
            return put(u, a, 36) ? -EFAULT : r;
        }
        /* shm_info: an int used_ids, then five longs */
        uint32_t used;
        memcpy(&used, b, 4);
        a[0] = used;
        for (int i = 0; i < 5; i++) a[1 + i] = (uint32_t)b[1 + i];
        return put(u, a, 24) ? -EFAULT : r;
    }
    }
    return -EINVAL;
}

static int64_t ia32_ipc(uint64_t call, uint64_t first, uint64_t second, uint64_t third, uint64_t ptr, uint64_t fifth)
{
    (void)fifth;
    uint32_t version = (uint32_t)call >> 16;
    switch (call & 0xFFFF) {
    case 21: {                                  /* SHMAT: the address goes to *third */
        if (version == 1) return -EINVAL;
        int64_t r = N(shmat, first, ptr, second);
        if (r < 0) return r;
        uint32_t at = (uint32_t)r;
        return put(third, &at, 4);
    }
    case 22: return N(shmdt, ptr);
    case 23: return N(shmget, first, second, third);
    case 24: return ia32_shmctl(first, second, ptr);
    }
    return -ENOSYS;                             /* semaphores and message queues: none here */
}

/* ---- identity: the 16-bit calls ---- */

static uint64_t id16(uint64_t v) { return (uint16_t)v == 0xFFFF ? (uint64_t)(uint32_t)-1 : (uint16_t)v; }
static int64_t ret16(int64_t r) { return r < 0 ? r : r > 0xFFFF ? 0xFFFE /* overflowuid */ : r; }

static int64_t ia32_getres16(uint64_t nr, uint64_t *a)
{
    struct scr s = { 0 };
    uint64_t k = ua(&s, 12);
    if (!k) return -ENOMEM;
    int64_t r = syscall_native(nr, k, k + 4, k + 8, 0, 0, 0);
    if (r) return r;
    uint32_t v[3];
    if (get(v, k, sizeof v)) return -EFAULT;
    for (int i = 0; i < 3; i++) {
        uint16_t x = (uint16_t)ret16(v[i]);
        if (a[i] && put(a[i], &x, 2)) return -EFAULT;
    }
    return 0;
}

static int64_t ia32_getgroups16(uint64_t n, uint64_t u)
{
    if ((int32_t)n < 0) return -EINVAL;
    struct scr s = { 0 };
    uint64_t k = ua(&s, 65536 * 4 / 16);
    if (!k) return -ENOMEM;
    if (n > 4096) n = 4096;
    int64_t r = N(getgroups, n, n ? k : 0);
    if (r <= 0 || !n) return r;
    uint32_t g[64];
    for (int64_t i = 0; i < r; i += 64) {
        int64_t m = r - i < 64 ? r - i : 64;
        if (get(g, k + (uint64_t)i * 4, (size_t)m * 4)) return -EFAULT;
        uint16_t h[64];
        for (int64_t j = 0; j < m; j++) h[j] = (uint16_t)ret16(g[j]);
        if (put(u + (uint64_t)i * 2, h, (size_t)m * 2)) return -EFAULT;
    }
    return r;
}

static int64_t ia32_setgroups16(uint64_t n, uint64_t u)
{
    if (n > 4096) return -EINVAL;
    struct scr s = { 0 };
    uint64_t k = ua(&s, n * 4 + 4);
    if (!k) return -ENOMEM;
    for (uint64_t i = 0; i < n; i += 64) {
        uint64_t m = n - i < 64 ? n - i : 64;
        uint16_t h[64];
        uint32_t g[64];
        if (get(h, u + i * 2, m * 2)) return -EFAULT;
        for (uint64_t j = 0; j < m; j++) g[j] = (uint32_t)id16(h[j]);
        if (put(k + i * 4, g, m * 4)) return -EFAULT;
    }
    return N(setgroups, n, k);
}

/* ---- limits ---- */

static int64_t ia32_getrlimit(uint64_t res, uint64_t u, bool old)
{
    struct scr s = { 0 };
    uint64_t k = ua(&s, 16);
    if (!k) return -ENOMEM;
    int64_t r = N(prlimit64, 0, res, 0, k);
    if (r) return r;
    uint64_t b[2];
    if (get(b, k, sizeof b)) return -EFAULT;
    uint32_t a[2];
    /* the old call's "infinity" was the largest signed value */
    uint64_t inf = old ? 0x7FFFFFFF : 0xFFFFFFFF;
    for (int i = 0; i < 2; i++) a[i] = (uint32_t)(b[i] > inf ? inf : b[i]);
    return put(u, a, sizeof a);
}

static int64_t ia32_setrlimit(uint64_t res, uint64_t u)
{
    uint32_t a[2];
    if (get(a, u, sizeof a)) return -EFAULT;
    uint64_t b[2];
    for (int i = 0; i < 2; i++) b[i] = a[i] == 0xFFFFFFFF ? ~0ULL : a[i];
    struct scr s = { 0 };
    uint64_t k = ua_put(&s, b, sizeof b);
    if (!k) return -ENOMEM;
    return N(prlimit64, 0, res, k, 0);
}

/* ---- thread-local storage: set_thread_area ---- */

struct user_desc32 { uint32_t entry_number, base_addr, limit, flags; };
#define UD_SEG_32BIT(f)     ((f) & 1)
#define UD_CONTENTS(f)      (((f) >> 1) & 3)
#define UD_READ_EXEC_ONLY(f) (((f) >> 3) & 1)
#define UD_LIMIT_IN_PAGES(f) (((f) >> 4) & 1)
#define UD_NOT_PRESENT(f)   (((f) >> 5) & 1)
#define UD_USEABLE(f)       (((f) >> 6) & 1)

static bool desc_empty(const struct user_desc32 *d)
{
    if (!d->base_addr && !d->limit && !d->flags) return true;          /* all zero */
    return !d->base_addr && !d->limit && UD_CONTENTS(d->flags) == 0 && UD_READ_EXEC_ONLY(d->flags) &&
           !UD_SEG_32BIT(d->flags) && !UD_LIMIT_IN_PAGES(d->flags) && UD_NOT_PRESENT(d->flags) &&
           !UD_USEABLE(d->flags);
}

static uint64_t desc_encode(const struct user_desc32 *d)
{
    if (desc_empty(d)) return 0;
    uint32_t b = d->base_addr, l = d->limit, f = d->flags;
    uint32_t lo = ((b & 0xFFFF) << 16) | (l & 0xFFFF);
    uint32_t hi = (b & 0xFF000000) | ((b >> 16) & 0xFF) | (l & 0xF0000) |
                  ((UD_READ_EXEC_ONLY(f) ^ 1) << 9) | (UD_CONTENTS(f) << 10) |
                  ((UD_NOT_PRESENT(f) ^ 1) << 15) | (UD_SEG_32BIT(f) << 22) |
                  (UD_LIMIT_IN_PAGES(f) << 23) | (UD_USEABLE(f) << 20) | 0x7000 /* S, DPL 3 */;
    return (uint64_t)hi << 32 | lo;
}

/* Fill t's TLS entry from a user_desc at u; with can_alloc an entry
 * number of -1 takes the first free one and tells the program which. */
static int64_t tls_set(struct task *t, uint64_t u, bool can_alloc)
{
    struct user_desc32 d;
    if (get(&d, u, sizeof d)) return -EFAULT;
    int idx = (int)d.entry_number;
    if (idx == -1 && can_alloc) {
        for (idx = 0; idx < GDT_TLS_N && t->tls[idx]; idx++) {}
        if (idx == GDT_TLS_N) return -ESRCH;
        idx += GDT_TLS;
        uint32_t e = (uint32_t)idx;
        if (put(u, &e, 4)) return -EFAULT;
    }
    if (idx < GDT_TLS || idx >= GDT_TLS + GDT_TLS_N) return -EINVAL;
    /* data segments only, 32-bit, as Linux allows */
    if (!desc_empty(&d) && (!UD_SEG_32BIT(d.flags) || UD_CONTENTS(d.flags) > 1)) return -EINVAL;
    t->tls[idx - GDT_TLS] = desc_encode(&d);
    return 0;
}

/* clone(CLONE_SETTLS) for an i386 program: tls is a user_desc (process.c). */
int ia32_clone_tls(struct task *child, uint64_t u)
{
    return (int)tls_set(child, u, false);
}

static int64_t ia32_set_thread_area(uint64_t u)
{
    struct task *t = current;
    int64_t r = tls_set(t, u, true);
    if (r) return r;
    tls_load(t);
    /* the segment GS selects may have changed under it */
    if (t->user_gs) wrmsr(MSR_KERNEL_GS_BASE, tls_base(t, t->user_gs));
    return 0;
}

static int64_t ia32_get_thread_area(uint64_t u)
{
    struct task *t = current;
    uint32_t idx;
    if (get(&idx, u, 4)) return -EFAULT;
    if (idx < GDT_TLS || idx >= GDT_TLS + GDT_TLS_N) return -EINVAL;
    uint64_t v = t->tls[idx - GDT_TLS];
    uint32_t lo = (uint32_t)v, hi = (uint32_t)(v >> 32);
    struct user_desc32 d = { idx, 0, 0, 0 };
    d.base_addr = (lo >> 16) | ((hi & 0xFF) << 16) | (hi & 0xFF000000);
    d.limit = (lo & 0xFFFF) | (hi & 0xF0000);
    d.flags = ((hi >> 22) & 1) | (((hi >> 10) & 3) << 1) | ((((hi >> 9) & 1) ^ 1) << 3) |
              (((hi >> 23) & 1) << 4) | ((((hi >> 15) & 1) ^ 1) << 5) | (((hi >> 20) & 1) << 6);
    return put(u, &d, sizeof d);
}

/* ---- the table ---- */

/* i386 calls that are a 64-bit call with the same arguments: number + 1. */
#define P(name) (SYS_##name + 1)
static const uint16_t same[NR_IA32] = {
    [0] = P(restart_syscall), [1] = P(exit), [2] = P(fork), [3] = P(read), [4] = P(write),
    [5] = P(open), [6] = P(close), [8] = P(creat), [9] = P(link), [10] = P(unlink),
    [12] = P(chdir), [14] = P(mknod), [15] = P(chmod), [20] = P(getpid), [21] = P(mount),
    [27] = P(alarm), [29] = P(pause), [33] = P(access), [36] = P(sync), [37] = P(kill),
    [38] = P(rename), [39] = P(mkdir), [40] = P(rmdir), [41] = P(dup), [42] = P(pipe),
    [45] = P(brk), [52] = P(umount2), [54] = P(ioctl), [57] = P(setpgid), [60] = P(umask),
    [61] = P(chroot), [63] = P(dup2), [64] = P(getppid), [65] = P(getpgrp), [66] = P(setsid),
    [74] = P(sethostname), [83] = P(symlink), [85] = P(readlink), [88] = P(reboot),
    [91] = P(munmap), [94] = P(fchmod), [96] = P(getpriority), [97] = P(setpriority),
    [103] = P(syslog), [118] = P(fsync), [121] = P(setdomainname), [122] = P(uname),
    [125] = P(mprotect), [132] = P(getpgid), [133] = P(fchdir), [136] = P(personality),
    [143] = P(flock), [144] = P(msync), [147] = P(getsid), [148] = P(fdatasync),
    [150] = P(mlock), [151] = P(munlock), [152] = P(mlockall), [153] = P(munlockall),
    [154] = P(sched_setparam), [155] = P(sched_getparam), [156] = P(sched_setscheduler),
    [157] = P(sched_getscheduler), [158] = P(sched_yield), [159] = P(sched_get_priority_max),
    [160] = P(sched_get_priority_min), [168] = P(poll), [172] = P(prctl),
    [175] = P(rt_sigprocmask), [176] = P(rt_sigpending), [179] = P(rt_sigsuspend),
    [183] = P(getcwd), [184] = P(capget), [185] = P(capset), [190] = P(vfork),
    [198] = P(lchown), [199] = P(getuid), [200] = P(getgid), [201] = P(geteuid),
    [202] = P(getegid), [203] = P(setreuid), [204] = P(setregid), [205] = P(getgroups),
    [206] = P(setgroups), [207] = P(fchown), [208] = P(setresuid), [209] = P(getresuid),
    [210] = P(setresgid), [211] = P(getresgid), [212] = P(chown), [213] = P(setuid),
    [214] = P(setgid), [215] = P(setfsuid), [216] = P(setfsgid), [218] = P(mincore),
    [219] = P(madvise), [220] = P(getdents64), [224] = P(gettid), [226] = P(setxattr),
    [227] = P(lsetxattr), [228] = P(fsetxattr), [229] = P(getxattr), [230] = P(lgetxattr),
    [231] = P(fgetxattr), [232] = P(listxattr), [233] = P(llistxattr), [234] = P(flistxattr),
    [235] = P(removexattr), [236] = P(lremovexattr), [237] = P(fremovexattr), [238] = P(tkill),
    [239] = P(sendfile), [241] = P(sched_setaffinity), [242] = P(sched_getaffinity),
    [252] = P(exit_group), [254] = P(epoll_create), [255] = P(epoll_ctl), [256] = P(epoll_wait),
    [258] = P(set_tid_address), [259] = P(timer_create), [262] = P(timer_getoverrun),
    [263] = P(timer_delete), [270] = P(tgkill), [291] = P(inotify_init),
    [292] = P(inotify_add_watch), [293] = P(inotify_rm_watch), [295] = P(openat),
    [296] = P(mkdirat), [297] = P(mknodat), [298] = P(fchownat), [301] = P(unlinkat),
    [302] = P(renameat), [303] = P(linkat), [304] = P(symlinkat), [305] = P(readlinkat),
    [306] = P(fchmodat), [307] = P(faccessat), [318] = P(getcpu), [319] = P(epoll_pwait),
    [321] = P(signalfd), [322] = P(timerfd_create), [323] = P(eventfd), [327] = P(signalfd4),
    [328] = P(eventfd2), [329] = P(epoll_create1), [330] = P(dup3), [331] = P(pipe2),
    [332] = P(inotify_init1), [340] = P(prlimit64), [344] = P(syncfs), [353] = P(renameat2),
    [355] = P(getrandom), [356] = P(memfd_create), [359] = P(socket), [360] = P(socketpair),
    [361] = P(bind), [362] = P(connect), [363] = P(listen), [364] = P(accept4),
    [367] = P(getsockname), [368] = P(getpeername), [369] = P(sendto), [371] = P(recvfrom),
    [373] = P(shutdown), [375] = P(membarrier), [376] = P(mlock2), [377] = P(copy_file_range),
    [383] = P(statx), [395] = P(shmget), [397] = P(shmat), [398] = P(shmdt),
    /* the 64-bit-time calls: the same structures as 64-bit programs' */
    [403] = P(clock_gettime), [404] = P(clock_settime), [406] = P(clock_getres),
    [407] = P(clock_nanosleep), [408] = P(timer_gettime), [409] = P(timer_settime),
    [410] = P(timerfd_gettime), [411] = P(timerfd_settime), [412] = P(utimensat),
    [414] = P(ppoll), [422] = P(futex), [423] = P(sched_rr_get_interval),
    /* from 424 on the numbers are the same as x86-64's */
    [217] = P(pivot_root), [310] = P(unshare), [346] = P(setns), [354] = P(seccomp),
    [351] = P(sched_setattr), [352] = P(sched_getattr),
    [435] = P(clone3), [436] = P(close_range), [439] = P(faccessat2), [441] = P(epoll_pwait2),
    [452] = P(fchmodat2),
};

static uint64_t warned32[NR_IA32 / 64 + 1];

static int64_t call32(struct trap_frame *f, uint64_t nr, uint64_t *a)
{
    switch (nr) {
    /* calls with converted structures or split arguments */
    case 7: return N(wait4, a[0], a[1], a[2], 0);                       /* waitpid */
    case 11: return ia32_execve(0, a[0], a[1], a[2], 0, false);
    case 13: return ia32_time(a[0]);
    case 16: return N(lchown, a[0], id16(a[1]), id16(a[2]));
    case 19: {                                                          /* lseek, 32-bit offset */
        int64_t r = N(lseek, a[0], (int64_t)(int32_t)a[1], a[2]);
        return r > 0x7FFFFFFF ? -EOVERFLOW : r;
    }
    case 23: return N(setuid, id16(a[0]));
    case 24: return ret16(N(getuid, 0));
    case 30: {                                                          /* utime */
        if (!a[1]) return N(utime, a[0], 0);
        int32_t t32[2];
        if (get(t32, a[1], sizeof t32)) return -EFAULT;
        int64_t t64[2] = { t32[0], t32[1] };
        struct scr s = { 0 };
        uint64_t k = ua_put(&s, t64, sizeof t64);
        return k ? N(utime, a[0], k) : -ENOMEM;
    }
    case 43: return ia32_times(a[0]);
    case 46: return N(setgid, id16(a[0]));
    case 47: return ret16(N(getgid, 0));
    case 49: return ret16(N(geteuid, 0));
    case 50: return ret16(N(getegid, 0));
    case 55: return ia32_fcntl(a[0], a[1], a[2], false);
    case 67: return ia32_sigaction(a[0], a[1], a[2]);
    case 70: return N(setreuid, id16(a[0]), id16(a[1]));
    case 71: return N(setregid, id16(a[0]), id16(a[1]));
    case 72: return ia32_sigsuspend(a[2]);
    case 73: return ia32_sigpending(a[0]);
    case 75: return ia32_setrlimit(a[0], a[1]);
    case 76: return ia32_getrlimit(a[0], a[1], true);
    case 77: return ia32_getrusage(a[0], a[1]);
    case 78: {                                                          /* gettimeofday */
        struct scr s = { 0 };
        uint64_t k;
        int r = ts_room(&s, a[0], 1, &k);
        if (r) return r;
        int64_t ret = N(gettimeofday, k, a[1]);
        if (!ret) ret = ts_out(a[0], k, 1);
        return ret;
    }
    case 34: return sys_nice((int)a[0]);
    case 79: return timed(SYS_settimeofday, a, 0, -1, 1);
    case 80: return ia32_getgroups16(a[0], a[1]);
    case 81: return ia32_setgroups16(a[0], a[1]);
    case 82: return ia32_old_select(a[0]);
    case 90: return ia32_old_mmap(a[0]);
    case 92: return N(truncate, a[0], (int64_t)(int32_t)a[1]);
    case 93: return N(ftruncate, a[0], (int64_t)(int32_t)a[1]);
    case 95: return N(fchown, a[0], id16(a[1]), id16(a[2]));
    case 99: return statfs_call(SYS_statfs, a[0], a[1], false);
    case 100: return statfs_call(SYS_fstatfs, a[0], a[1], false);
    case 102: return ia32_socketcall(a[0], a[1]);
    case 104: return timed(SYS_setitimer, a, 1, 2, 2);
    case 105: return timed(SYS_getitimer, a, -1, 1, 2);
    case 114: return ia32_wait4(a[0], a[1], a[2], a[3]);
    case 116: return ia32_sysinfo(a[0]);
    case 117: return ia32_ipc(a[0], a[1], a[2], a[3], a[4], a[5]);
    case 119: return sys_ia32_sigreturn(f);
    case 120: return N(clone, a[0], a[1], a[2], a[4], a[3]);           /* flags, sp, ptid, tls, ctid */
    case 138: return N(setfsuid, id16(a[0]));
    case 139: return N(setfsgid, id16(a[0]));
    case 126: return ia32_sigprocmask(a[0], a[1], a[2]);
    case 140: {                                                         /* _llseek */
        int64_t r = N(lseek, a[0], LL(a[2], a[1]), a[4]);
        if (r < 0) return r;
        return put(a[3], &r, 8);
    }
    case 142: return ia32_select(a[0], a[1], a[2], a[3], a[4]);
    case 145: return iov_call(SYS_readv, a);
    case 146: return iov_call(SYS_writev, a);
    case 161: return timed(SYS_sched_rr_get_interval, a, -1, 1, 1);
    case 162: return timed(SYS_nanosleep, a, 0, 1, 1);
    case 163: return ia32_mremap(a[0], a[1], a[2], a[3], a[4]);
    case 164: return N(setresuid, id16(a[0]), id16(a[1]), id16(a[2]));
    case 165: return ia32_getres16(SYS_getresuid, a);
    case 170: return N(setresgid, id16(a[0]), id16(a[1]), id16(a[2]));
    case 171: return ia32_getres16(SYS_getresgid, a);
    case 173: return sys_ia32_rt_sigreturn(f);
    case 174: return ia32_rt_sigaction(a[0], a[1], a[2], a[3]);
    case 177: return ia32_sigtimedwait(a[0], a[1], a[2], a[3], false);
    case 178: return ia32_sigqueueinfo(SYS_rt_sigqueueinfo, a, 2);
    case 180: return N(pread64, a[0], a[1], a[2], LL(a[3], a[4]));
    case 181: return N(pwrite64, a[0], a[1], a[2], LL(a[3], a[4]));
    case 182: return N(chown, a[0], id16(a[1]), id16(a[2]));
    case 186: return ia32_sigaltstack(a[0], a[1]);
    case 187: return ia32_sendfile(a[0], a[1], a[2], a[3]);
    case 191: return ia32_getrlimit(a[0], a[1], false);
    case 192: return ia32_mmap(a[0], a[1], a[2], a[3], a[4], a[5] << PAGE_SHIFT);
    case 193: return N(truncate, a[0], LL(a[1], a[2]));
    case 194: return N(ftruncate, a[0], LL(a[1], a[2]));
    case 195: return stat64_call(SYS_stat, a, 1);
    case 196: return stat64_call(SYS_lstat, a, 1);
    case 197: return stat64_call(SYS_fstat, a, 1);
    case 221: return ia32_fcntl(a[0], a[1], a[2], true);
    case 225: return N(readahead, a[0], LL(a[1], a[2]), a[3]);
    case 240: return ia32_futex(a);
    case 243: return ia32_set_thread_area(a[0]);
    case 244: return ia32_get_thread_area(a[0]);
    case 250: return N(fadvise64, a[0], LL(a[1], a[2]), a[3], a[4]);
    case 260: return timed(SYS_timer_settime, a, 2, 3, 2);
    case 261: return timed(SYS_timer_gettime, a, -1, 1, 2);
    case 264: return timed(SYS_clock_settime, a, 1, -1, 1);
    case 265: return timed(SYS_clock_gettime, a, -1, 1, 1);
    case 266: return timed(SYS_clock_getres, a, -1, 1, 1);
    case 267: return timed(SYS_clock_nanosleep, a, 2, 3, 1);
    case 268: return a[1] != sizeof(struct statfs64_32) ? -EINVAL : statfs_call(SYS_statfs, a[0], a[2], true);
    case 269: return a[1] != sizeof(struct statfs64_32) ? -EINVAL : statfs_call(SYS_fstatfs, a[0], a[2], true);
    case 271: return timed(SYS_utimes, a, 1, -1, 2);
    case 272: return N(fadvise64, a[0], LL(a[1], a[2]), LL(a[3], a[4]), a[5]);
    case 284: return ia32_waitid(a[0], a[1], a[2], a[3], a[4]);
    case 299: return timed(SYS_futimesat, a, 2, -1, 2);
    case 300: return stat64_call(SYS_newfstatat, a, 2);
    case 308: return ia32_pselect6(a, false);
    case 309: return timed(SYS_ppoll, a, 2, 2, 1);
    case 314: return N(sync_file_range, a[0], LL(a[1], a[2]), LL(a[3], a[4]), a[5]);
    case 320: return timed(SYS_utimensat, a, 2, -1, 2);
    case 324: return N(fallocate, a[0], a[1], LL(a[2], a[3]), LL(a[4], a[5]));
    case 325: return timed(SYS_timerfd_settime, a, 2, 3, 2);
    case 326: return timed(SYS_timerfd_gettime, a, -1, 1, 2);
    case 333: case 334: {                                              /* preadv, pwritev */
        a[3] = LL(a[3], a[4]);
        return iov_call(nr == 333 ? SYS_preadv : SYS_pwritev, a);
    }
    case 335: return ia32_sigqueueinfo(SYS_rt_tgsigqueueinfo, a, 3);
    case 337: return ia32_mmsg(a[0], a[1], a[2], a[3], a[4], false, false);
    case 345: return ia32_mmsg(a[0], a[1], a[2], a[3], 0, true, false);
    case 358: return ia32_execve(a[0], a[1], a[2], a[3], a[4], true);
    case 365: return ia32_getsockopt(a[0], a[1], a[2], a[3], a[4]);
    case 366: return ia32_setsockopt(a[0], a[1], a[2], a[3], a[4]);
    case 370: return ia32_sendmsg(a[0], a[1], a[2]);
    case 372: return ia32_recvmsg(a[0], a[1], a[2]);
    case 378: case 379: {                                              /* preadv2, pwritev2 */
        a[3] = LL(a[3], a[4]);
        a[4] = a[5];
        return iov_call(nr == 378 ? SYS_preadv2 : SYS_pwritev2, a);
    }
    case 384: return -EINVAL;                   /* arch_prctl: nothing an i386 program may set */
    case 396: return ia32_shmctl(a[0], a[1], a[2]);
    case 413: return ia32_pselect6(a, true);
    case 417: return ia32_mmsg(a[0], a[1], a[2], a[3], a[4], false, true);
    case 421: return ia32_sigtimedwait(a[0], a[1], a[2], a[3], true);
    /* glibc copes without these: the robust list is 32-bit pointers, rseq
     * an area the kernel would have to update */
    case 311: case 312: case 386: return -ENOSYS;
    }
    uint16_t m = nr < NR_IA32 ? same[nr] : 0;
    if (m) return syscall_native(m - 1u, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (nr < NR_IA32 && !(__atomic_fetch_or(&warned32[nr / 64], 1ULL << (nr % 64), __ATOMIC_RELAXED) & (1ULL << (nr % 64))))
        printk("syscall: i386 call %lu is not implemented (pid %d, %s)\n", nr, current->tgid, current->name);
    return -ENOSYS;
}

void ia32_syscall(struct trap_frame *f)
{
    struct task *t = current;
    uint64_t nr = (uint32_t)f->rax;
    t->uregs = f;
    f->vector = nr;                     /* the restart path reissues it */
    f->error = (uint64_t)-1;            /* a system call's frame (signal.c) */
    bkl_enter();                        /* trap_return lets it go */
    sti();
    uint64_t a[6] = { (uint32_t)f->rbx, (uint32_t)f->rcx, (uint32_t)f->rdx,
                      (uint32_t)f->rsi, (uint32_t)f->rdi, (uint32_t)f->rbp };
    int64_t r;
    /* seccomp sees i386 calls by their own numbers (AUDIT_ARCH_I386). */
    if (t->seccomp_mode && seccomp_syscall_enter(f, nr, a, true, &r)) {
        f->rax = (uint64_t)r;
        cli();
        trap_exit_to_user(f);
        return;
    }
    r = call32(f, nr, a);

    /* The whole value, so the restart codes are seen (the program sees
     * eax); the sigreturns leave eax as the interrupted code had it. */
    if (nr != 119 && nr != 173) f->rax = (uint64_t)r;
    cli();
    trap_exit_to_user(f);
}
