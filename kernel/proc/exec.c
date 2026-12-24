/*
 * exec.c: execve.  Loads ELF64 programs (static, static-PIE and dynamic
 * with a PT_INTERP loader), "#!" scripts, and Windows PE programs
 * (handed to /bin/winrun, with or without an execute bit).
 *
 * Load addresses are fixed rather than randomised: a PIE always lands at
 * 0x555555554000 and the dynamic loader at 0x7ffff7000000.  Record/replay
 * needs a run to see the same addresses every time; the loss of ASLR is
 * the price, and is documented in docs/record-replay.md.
 *
 * The new address space is built completely beside the old one.  Only
 * when every mapping and the stack are in place do the other threads die
 * and the old memory go away, so a broken binary fails execve with an
 * error instead of killing the caller.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/proc.h>
#include <kernel/errno.h>
#include <kernel/landlock.h>
#include <kernel/printk.h>
#include <kernel/random.h>
#include <kernel/rr.h>
#include <kernel/ptrace.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/userns.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <kernel/vmm.h>
#include <arch/cpu.h>
#include <arch/layout.h>
#include <arch/fpu.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <lib/string.h>

#define ARG_SPACE      (256u * 1024)    /* argv + envp strings (Linux: 1/4 of the stack) */
#define MAX_ARGS       0x7FFFFFFF
#define SHEBANG_DEPTH  4
#define PIE_BASE       0x0000555555554000ULL
#define INTERP_BASE    0x00007FFFF7000000ULL
/* 32-bit (i386) programs: everything below 4 GiB, where Linux puts it. */
#define PIE32_BASE     0x56555000ULL
#define INTERP32_BASE  0xF7F00000ULL
#define MMAP32_BASE    0xF7000000ULL
#define STACK32_TOP    0xFFFFE000ULL
#define EM_386         3
#define MAX_PHNUM      64
#define PG             PAGE_SIZE

/* ---- ELF ---- */

struct elf64_ehdr {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf64_phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

struct elf32_ehdr {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf32_phdr {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};

#define ET_EXEC 2
#define ET_DYN  3
#define EM_X86_64 62
#define PT_LOAD 1
#define PT_INTERP 3
#define PT_PHDR 6
#define PT_GNU_STACK 0x6474e551
#define PF_X 1
#define PF_W 2
#define PF_R 4

/* auxv */
#define AT_NULL 0
#define AT_PHDR 3
#define AT_PHENT 4
#define AT_PHNUM 5
#define AT_PAGESZ 6
#define AT_BASE 7
#define AT_FLAGS 8
#define AT_ENTRY 9
#define AT_UID 11
#define AT_EUID 12
#define AT_GID 13
#define AT_EGID 14
#define AT_PLATFORM 15
#define AT_HWCAP 16
#define AT_CLKTCK 17
#define AT_SECURE 23
#define AT_RANDOM 25
#define AT_HWCAP2 26
#define AT_EXECFN 31
#define AT_MINSIGSTKSZ 51

struct elf_image {
    struct file *file;
    struct elf64_ehdr eh;
    struct elf64_phdr ph[MAX_PHNUM];
    uint64_t base;          /* load bias */
    uint64_t lo, hi;        /* page-aligned span of the PT_LOAD segments (before bias) */
    bool is32;              /* an i386 program (ELFCLASS32): read into the 64-bit forms */
};

/* The arguments being built for the new program. */
struct bprm {
    char *buf;              /* argv strings, then envp strings */
    uint32_t used;
    int argc, envc;
    char path[PATH_MAX];    /* what was executed (AT_EXECFN) */
    char interp[PATH_MAX];  /* PT_INTERP, if any */
    uint32_t euid, egid;    /* the effective ids the program runs with */
    bool secure;            /* set-user-id or set-group-id: AT_SECURE */
    struct cred cred;       /* the credentials the program runs with (ids and capabilities) */
};

static int bprm_add(struct bprm *b, const char *s, bool user)
{
    uint32_t room = ARG_SPACE - b->used;
    if (room == 0) return -E2BIG;
    long n;
    if (user) {
        n = strncpy_from_user(b->buf + b->used, s, room);
        if (n < 0) return (int)n;
    } else {
        n = (long)strlen(s);
        if ((uint32_t)n < room) memcpy(b->buf + b->used, s, (size_t)n + 1);
    }
    if ((uint32_t)n >= room) return -E2BIG;
    b->used += (uint32_t)n + 1;
    return 0;
}

static int bprm_copy_vec(struct bprm *b, char *const *vec, bool user, int *count)
{
    *count = 0;
    if (!vec) return 0;
    for (int i = 0;; i++) {
        const char *p;
        if (user) {
            if (copy_from_user(&p, &vec[i], sizeof p)) return -EFAULT;
        } else {
            p = vec[i];
        }
        if (!p) break;
        if (i >= MAX_ARGS) return -E2BIG;
        int r = bprm_add(b, p, user);
        if (r) return r;
        (*count)++;
    }
    return 0;
}

/* Windows programs (PE files) run under this loader; see user/w64. */
#define WINRUN_PATH "/usr/lib/ditto/bin/winrun"     /* the boot image's, on any root */

/* Replace argv[0] with the interpreter line: interp [arg] path argv[1..]. */
static int bprm_shebang(struct bprm *b, const char *interp, const char *arg, const char *path)
{
    char *old = b->buf;
    uint32_t old_used = b->used;
    /* The old argv[0] is replaced; with no argv at all, nothing is. */
    size_t first = b->argc > 0 ? strlen(old) + 1 : 0;
    int added = (arg ? 3 : 2) - (b->argc > 0 ? 1 : 0);
    char *nb = vmalloc(ARG_SPACE);
    if (!nb) return -ENOMEM;
    b->buf = nb;
    b->used = 0;
    int r = bprm_add(b, interp, false);
    if (!r && arg) r = bprm_add(b, arg, false);
    if (!r) r = bprm_add(b, path, false);
    if (!r && old_used - first > ARG_SPACE - b->used) r = -E2BIG;
    if (r) { vfree(nb); b->buf = old; b->used = old_used; return r; }
    memcpy(nb + b->used, old + first, old_used - first);
    b->used += old_used - (uint32_t)first;
    b->argc += added;
    vfree(old);
    return 0;
}

/* A Windows program: "MZ", then "PE\0\0" where the DOS header's e_lfanew
 * points.  Only a real PE header counts, so an ordinary file that
 * happens to start with "MZ" is not one. */
static bool is_pe(struct file *f, const char *head, int64_t n)
{
    if (n < 64 || head[0] != 'M' || head[1] != 'Z') return false;
    uint32_t lfanew;
    char sig[4];
    memcpy(&lfanew, head + 0x3c, 4);
    return lfanew < 0x10000000 && file_read_at(f, sig, 4, lfanew) == 4 && !memcmp(sig, "PE\0\0", 4);
}

/* The program file.  A regular file without an execute bit is refused
 * with EACCES, as on Linux, except a Windows program when pe_ok: one
 * downloaded or copied from a Windows disk has no mode bits of its own,
 * and Windows users start it by its name (docs/windows.md).  It can only
 * be run by winrun, which reads it like any readable file, so the bit
 * guards nothing there.  *pe_only says the file got in that way. */
static int open_exec(const char *path, struct file **out, bool pe_ok, bool *pe_only)
{
    struct file *f;
    int r = vfs_open(path, O_RDONLY | O_KEXEC, 0, &f);     /* execute permission, not read */
    if (pe_only) *pe_only = false;
    if (r == -EACCES && pe_ok && !landlock_restricted()) {
        /* no execute permission: still a Windows program if it is one and
         * can be read (winrun reads it), never anything else; never in a
         * Landlock domain, whose EXECUTE this would get round */
        if (vfs_open(path, O_RDONLY, 0, &f)) return -EACCES;
        char head[64];
        int64_t n = (f->inode->mode & S_IFMT) == S_IFREG ? file_read_at(f, head, sizeof head, 0) : -1;
        if (n < (int64_t)sizeof head || !is_pe(f, head, n)) { file_put(f); return -EACCES; }
        *pe_only = true;
        *out = f;
        return 0;
    }
    if (r) return r;
    /* a noexec mount runs nothing (MS_NOEXEC) */
    if (vfs_dentry_mnt_flag(f->dentry, MNT_NOEXEC)) { file_put(f); return -EACCES; }
    uint32_t mode = f->inode->mode;
    /* Linux: "the file or a script interpreter is not a regular file" is EACCES. */
    if ((mode & S_IFMT) != S_IFREG) { file_put(f); return -EACCES; }
    if (!(mode & 0111)) {
        char head[64];
        int64_t n = pe_ok ? file_read_at(f, head, sizeof head, 0) : -1;
        if (n < (int64_t)sizeof head || !is_pe(f, head, n)) { file_put(f); return -EACCES; }
        *pe_only = true;
    }
    *out = f;
    return 0;
}

static int read_exact(struct file *f, void *buf, uint64_t len, uint64_t off)
{
    int64_t n = file_read_at(f, buf, len, off);
    if (n < 0) return (int)n;
    return (uint64_t)n == len ? 0 : -ENOEXEC;
}

static int elf_read(struct elf_image *im)
{
    struct elf64_ehdr *e = &im->eh;
    uint8_t id[16];
    if (read_exact(im->file, id, sizeof id, 0)) return -ENOEXEC;
    if (memcmp(id, "\177ELF", 4) || id[5] != 1 /* little-endian */ || id[6] != 1) return -ENOEXEC;
    im->is32 = id[4] == 1;
    if (im->is32) {
        /* An i386 program: the same fields, in the 64-bit forms. */
        struct elf32_ehdr e32;
        if (read_exact(im->file, &e32, sizeof e32, 0)) return -ENOEXEC;
        if (e32.machine != EM_386 || (e32.type != ET_EXEC && e32.type != ET_DYN)) return -ENOEXEC;
        if (e32.phentsize != sizeof(struct elf32_phdr) || e32.phnum == 0 || e32.phnum > MAX_PHNUM)
            return -ENOEXEC;
        memcpy(e->ident, e32.ident, 16);
        e->type = e32.type;
        e->machine = e32.machine;
        e->version = e32.version;
        e->entry = e32.entry;
        e->phoff = e32.phoff;
        e->shoff = e32.shoff;
        e->flags = e32.flags;
        e->ehsize = e32.ehsize;
        e->phentsize = e32.phentsize;
        e->phnum = e32.phnum;
        struct elf32_phdr p32[MAX_PHNUM];
        if (read_exact(im->file, p32, (uint64_t)e->phnum * sizeof p32[0], e->phoff)) return -ENOEXEC;
        for (int i = 0; i < e->phnum; i++)
            im->ph[i] = (struct elf64_phdr){ p32[i].type, p32[i].flags, p32[i].offset, p32[i].vaddr,
                                             p32[i].paddr, p32[i].filesz, p32[i].memsz, p32[i].align };
    } else {
        if (id[4] != 2) return -ENOEXEC;
        if (read_exact(im->file, e, sizeof *e, 0)) return -ENOEXEC;
        if (e->machine != EM_X86_64 || (e->type != ET_EXEC && e->type != ET_DYN)) return -ENOEXEC;
        if (e->phentsize != sizeof(struct elf64_phdr) || e->phnum == 0 || e->phnum > MAX_PHNUM)
            return -ENOEXEC;
        if (read_exact(im->file, im->ph, (uint64_t)e->phnum * sizeof(struct elf64_phdr), e->phoff))
            return -ENOEXEC;
    }
    im->lo = UINT64_MAX;
    im->hi = 0;
    for (int i = 0; i < e->phnum; i++) {
        struct elf64_phdr *p = &im->ph[i];
        if (p->type != PT_LOAD) continue;
        if (p->filesz > p->memsz) return -ENOEXEC;
        if ((p->offset & (PG - 1)) != (p->vaddr & (PG - 1))) return -ENOEXEC;
        if (p->vaddr + p->memsz < p->vaddr || p->vaddr + p->memsz > USER_TOP) return -ENOEXEC;
        if (im->is32 && p->vaddr + p->memsz > 0xFFFFFFFFULL) return -ENOEXEC;
        uint64_t lo = ALIGN_DOWN(p->vaddr, PG), hi = ALIGN_UP(p->vaddr + p->memsz, PG);
        if (lo < im->lo) im->lo = lo;
        if (hi > im->hi) im->hi = hi;
    }
    if (im->hi == 0) return -ENOEXEC;
    return 0;
}

static int elf_interp(struct elf_image *im, char *out)
{
    out[0] = 0;
    for (int i = 0; i < im->eh.phnum; i++) {
        struct elf64_phdr *p = &im->ph[i];
        if (p->type != PT_INTERP) continue;
        if (p->filesz < 2 || p->filesz > PATH_MAX) return -ENOEXEC;
        if (read_exact(im->file, out, p->filesz, p->offset)) return -ENOEXEC;
        if (out[p->filesz - 1] != 0) return -ENOEXEC;
        return 1;
    }
    return 0;
}

static uint32_t elf_prot(uint32_t f)
{
    return ((f & PF_R) ? PROT_READ : 0) | ((f & PF_W) ? PROT_WRITE : 0) | ((f & PF_X) ? PROT_EXEC : 0);
}

/* Map every PT_LOAD of im into mm at im->base.  mm->lock held. */
static int elf_map(struct mm *mm, struct elf_image *im)
{
    for (int i = 0; i < im->eh.phnum; i++) {
        struct elf64_phdr *p = &im->ph[i];
        if (p->type != PT_LOAD || p->memsz == 0) continue;
        uint64_t va = im->base + p->vaddr;
        uint64_t start = ALIGN_DOWN(va, PG);
        uint64_t file_end = va + p->filesz, mem_end = va + p->memsz;
        uint32_t prot = elf_prot(p->flags);
        uint64_t anon_start = start;
        if (p->filesz) {
            uint64_t len = ALIGN_UP(file_end, PG) - start;
            int64_t r = mm_map(mm, start, len, prot, MAP_PRIVATE | MAP_FIXED, im->file,
                               p->offset - (va - start));
            if (r < 0) return (int)r;
            /* The rest of the last file page belongs to .bss: zero, not file data. */
            if (mem_end > file_end && (file_end & (PG - 1))) {
                struct vma *v = vma_find(mm, ALIGN_DOWN(file_end, PG));
                if (v) v->file_limit = file_end;
            }
            anon_start = ALIGN_UP(file_end, PG);
        }
        if (ALIGN_UP(mem_end, PG) > anon_start) {
            int64_t r = mm_map(mm, anon_start, ALIGN_UP(mem_end, PG) - anon_start, prot,
                               MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, NULL, 0);
            if (r < 0) return (int)r;
        }
    }
    return 0;
}

/* Code and data bounds of the main program, for /proc/<pid>/stat. */
static void note_layout(struct mm *mm, struct elf_image *im)
{
    mm->start_code = mm->start_data = UINT64_MAX;
    mm->end_code = mm->end_data = 0;
    for (int i = 0; i < im->eh.phnum; i++) {
        struct elf64_phdr *p = &im->ph[i];
        if (p->type != PT_LOAD || p->memsz == 0) continue;
        uint64_t va = im->base + p->vaddr, end = va + p->filesz;
        if (p->flags & PF_X) {
            if (va < mm->start_code) mm->start_code = va;
            if (end > mm->end_code) mm->end_code = end;
        } else if (p->flags & PF_W) {
            if (va < mm->start_data) mm->start_data = va;
            if (end > mm->end_data) mm->end_data = end;
        }
    }
    if (mm->start_code == UINT64_MAX) mm->start_code = 0;
    if (mm->start_data == UINT64_MAX) mm->start_data = 0;
}

static uint64_t elf_phdr_addr(struct elf_image *im)
{
    for (int i = 0; i < im->eh.phnum; i++)
        if (im->ph[i].type == PT_PHDR) return im->base + im->ph[i].vaddr;
    for (int i = 0; i < im->eh.phnum; i++) {
        struct elf64_phdr *p = &im->ph[i];
        if (p->type == PT_LOAD && p->offset <= im->eh.phoff &&
            im->eh.phoff + (uint64_t)im->eh.phnum * im->eh.phentsize <= p->offset + p->filesz)
            return im->base + p->vaddr + (im->eh.phoff - p->offset);
    }
    return 0;
}

/* ---- the initial stack ---- */

struct stack_builder {
    uint8_t *k;             /* kernel copy of the top of the stack */
    uint64_t size;
    uint64_t top;           /* user address of k + size */
    uint64_t sp;            /* user address of the lowest byte used */
};

static uint64_t sb_push(struct stack_builder *s, const void *data, uint64_t len, uint64_t align)
{
    uint64_t sp = (s->sp - len) & ~(align - 1);
    if (s->top - sp > s->size) return 0;
    memcpy(s->k + (sp - (s->top - s->size)), data, len);
    s->sp = sp;
    return sp;
}

static int build_stack(struct mm *mm, struct bprm *b, struct elf_image *exe,
                       struct elf_image *interp, uint64_t *rsp)
{
    /* An i386 program gets the same stack in 4-byte words, below 4 GiB. */
    bool w32 = exe->is32;
    uint64_t top = w32 ? STACK32_TOP : USER_STACK_TOP, ws = w32 ? 4 : 8;
    uint64_t stack_size = current->group->rlim[RLIMIT_STACK].cur;
    if (stack_size < (1ULL << 20)) stack_size = 1ULL << 20;
    if (stack_size > (256ULL << 20)) stack_size = 256ULL << 20;   /* leave room for mmap */
    if (w32 && stack_size > (64ULL << 20)) stack_size = 64ULL << 20;
    int64_t r = mm_map(mm, top - stack_size, stack_size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS | MAP_GROWSDOWN, NULL, 0);
    if (r < 0) return (int)r;
    mm->stack_top = top;

    struct stack_builder s;
    s.size = ARG_SPACE + PATH_MAX + 4096 + (uint64_t)(b->argc + b->envc + 64) * 8;
    s.k = vmalloc(s.size);
    if (!s.k) return -ENOMEM;
    s.top = top;
    s.sp = s.top - 8;                                  /* a zero word marks the very top */
    memset(s.k, 0, s.size);

    int err = -E2BIG;
    uint64_t execfn = sb_push(&s, b->path, strlen(b->path) + 1, 1);
    uint64_t strings = sb_push(&s, b->buf, b->used, 1);
    uint64_t platform = sb_push(&s, w32 ? "i686" : "x86_64", w32 ? 5 : 7, 1);
    uint8_t rnd[16];
    get_random_bytes(rnd, sizeof rnd);
    if (current->rr) rr_exec_random(rnd);
    uint64_t random = sb_push(&s, rnd, sizeof rnd, 16);
    if (!execfn || !strings || !platform || !random) goto out;
    mm->arg_start = strings;
    uint64_t p = strings;
    uint64_t *argv = kmalloc(((size_t)b->argc + b->envc + 2) * 8);
    if (!argv) { err = -ENOMEM; goto out; }
    for (int i = 0; i < b->argc + b->envc; i++) {
        argv[i] = p;
        size_t n = strlen(b->buf + (p - strings)) + 1;
        if (i == b->argc - 1) mm->arg_end = p + n;
        if (i == b->argc) mm->env_start = p;
        p += n;
    }
    if (b->argc == 0) mm->arg_end = strings;
    if (b->envc == 0) mm->env_start = mm->arg_end;
    mm->env_end = p;

    uint32_t a, bx, c, d;
    cpuid(1, 0, &a, &bx, &c, &d);
    const struct cred *cr = &current->group->cred;
    uint64_t aux[] = {
        AT_PHDR, elf_phdr_addr(exe),
        AT_PHENT, exe->eh.phentsize,
        AT_PHNUM, exe->eh.phnum,
        AT_PAGESZ, PG,
        AT_BASE, interp ? interp->base : 0,
        AT_FLAGS, 0,
        AT_ENTRY, exe->base + exe->eh.entry,
        AT_UID, from_kuid_munged(current_user_ns(), cr->uid), AT_EUID, from_kuid_munged(current_user_ns(), b->euid),
        AT_GID, from_kgid_munged(current_user_ns(), cr->gid), AT_EGID, from_kgid_munged(current_user_ns(), b->egid),
        AT_PLATFORM, platform,
        AT_HWCAP, d,
        AT_CLKTCK, 100,
        AT_SECURE, b->secure,
        AT_RANDOM, random,
        AT_HWCAP2, fsgsbase_enabled && !w32 ? 2 : 0,    /* HWCAP2_FSGSBASE */
        AT_EXECFN, execfn,
        AT_MINSIGSTKSZ, 2048 + fpu_state_size(),
        AT_NULL, 0,
    };
    size_t naux = sizeof aux / 8;
    /* argc, argv[], NULL, envp[], NULL, auxv[]: argc must land 16-aligned. */
    uint64_t words = 1 + (uint64_t)b->argc + 1 + (uint64_t)b->envc + 1 + naux;
    s.sp = (s.sp - words * ws) & ~15ULL;
    s.sp += words * ws;
    /* One table of words, written in the program's size. */
    uint8_t *tab = kmalloc(words * 8);
    if (!tab) { kfree(argv); err = -ENOMEM; goto out; }
    uint64_t k = 0;
#define PUTW(v) do { uint64_t v_ = (v); if (w32) { uint32_t x_ = (uint32_t)v_; memcpy(tab + k * 4, &x_, 4); } \
                     else memcpy(tab + k * 8, &v_, 8); k++; } while (0)
    PUTW((uint64_t)b->argc);
    for (int i = 0; i < b->argc; i++) PUTW(argv[i]);
    PUTW(0);
    for (int i = 0; i < b->envc; i++) PUTW(argv[b->argc + i]);
    PUTW(0);
    for (size_t i = 0; i < naux; i++) PUTW(aux[i]);
#undef PUTW
    kfree(argv);
    uint64_t at = sb_push(&s, tab, words * ws, 16);
    kfree(tab);
    if (!at) goto out;
    if (s.sp & 15) panic("exec: misaligned initial stack");

    err = copy_to_user((void *)s.sp, s.k + (s.sp - (s.top - s.size)), s.top - s.sp) ? -EFAULT : 0;
    *rsp = s.sp;
    mm->start_stack = s.sp;
out:
    vfree(s.k);
    return err;
}

/* ---- killing the other threads ---- */

static void release_old_leader(struct task *leader);

/* Make the caller the only thread of its group, and its leader.
 * Returns -EINTR if the group is being killed meanwhile. */
static int de_thread(void)
{
    struct task *t = current;
    struct tgroup *g = t->group;
    uint64_t f = spin_lock_irqsave(&t->sighand->lock);
    if (g->exiting || g->execing) { spin_unlock_irqrestore(&t->sighand->lock, f); return -EINTR; }
    if (g->nr_threads == 1) { spin_unlock_irqrestore(&t->sighand->lock, f); return 0; }
    g->execing = t;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &g->threads) {
        struct task *th = deck_entry(pos, struct task, thread_node);
        if (th == t) continue;
        th->pending.set |= SIGBIT(SIGKILL);
        wake_up_state(th, WAKE_SLEEPING | WAKE_STOPPED);
    }
    spin_unlock_irqrestore(&t->sighand->lock, f);

    /* The others see SIGKILL on their way out of the kernel.  Their exit
     * code sees g->execing and exits only the thread, not the group. */
    for (;;) {
        prepare_to_wait(&g->thread_exit_wait, TASK_UNINTERRUPTIBLE);
        f = spin_lock_irqsave(&tasklist_lock);
        if (g->exiting) {
            /* Killed while waiting: the group exit wins over the exec. */
            g->execing = NULL;
            spin_unlock_irqrestore(&tasklist_lock, f);
            finish_wait(&g->thread_exit_wait);
            return -EINTR;
        }
        bool done = g->nr_threads == 1 &&
                    (task_is_leader(t) || g->leader->state == TASK_ZOMBIE);
        if (done) {
            if (!task_is_leader(t)) {
                /* Take over the leader's pid, parent and children. */
                struct task *old = g->leader;
                task_swap_tids(t, old);
                t->tgid = t->tid;
                old->tgid = old->tid;
                t->parent = old->parent;
                t->exit_signal = old->exit_signal;
                if (t->parent) {
                    deck_remove(&t->parent->children, &old->sibling);
                    deck_push_back(&t->parent->children, &t->sibling);
                }
                while (!deck_empty(&old->children)) {
                    struct task *c = deck_entry(deck_pop_front(&old->children), struct task, sibling);
                    c->parent = t;
                    deck_push_back(&t->children, &c->sibling);
                }
                old->parent = NULL;
                deck_remove(&g->threads, &old->thread_node);
                g->leader = t;
                release_old_leader(old);
            }
            g->execing = NULL;
            spin_unlock_irqrestore(&tasklist_lock, f);
            finish_wait(&g->thread_exit_wait);
            return 0;
        }
        spin_unlock_irqrestore(&tasklist_lock, f);
        schedule();
    }
}

static void release_old_leader(struct task *leader)
{
    while (__atomic_load_n(&leader->on_cpu, __ATOMIC_ACQUIRE)) cpu_relax();
    /* Its group and handlers are ours now; drop its references. */
    leader->state = TASK_DEAD;
    task_free(leader);
}

/* ---- execve ---- */

static void bprm_free(struct bprm *b)
{
    if (b->buf) vfree(b->buf);
    kfree(b);
}

static void image_close(struct elf_image *im)
{
    if (im && im->file) file_put(im->file);
}

int do_execve(const char *upath, char *const *argv, char *const *envp, bool user,
              struct trap_frame *frame)
{
    struct task *t = current;
    struct bprm *b = kzalloc(sizeof *b);
    struct elf_image *exe = kzalloc(sizeof *exe), *interp = NULL;
    int r = -ENOMEM;
    if (!b || !exe) goto out_early;
    b->buf = vmalloc(ARG_SPACE);
    if (!b->buf) goto out_early;

    if (user) {
        long n = strncpy_from_user(b->path, upath, sizeof b->path);
        if (n < 0) { r = (int)n; goto out_early; }
        if ((size_t)n >= sizeof b->path) { r = -ENAMETOOLONG; goto out_early; }
    } else {
        if (strlcpy(b->path, upath, sizeof b->path) >= sizeof b->path) { r = -ENAMETOOLONG; goto out_early; }
    }
    if (!b->path[0]) { r = -ENOENT; goto out_early; }
    if ((r = bprm_copy_vec(b, argv, user, &b->argc))) goto out_early;
    if ((r = bprm_copy_vec(b, envp, user, &b->envc))) goto out_early;
    /* buf now holds the argv strings followed by the envp strings. */

    /* Find the real program, following "#!" lines. */
    char path[PATH_MAX];
    strlcpy(path, b->path, sizeof path);
    for (int depth = 0;; depth++) {
        bool pe_only;
        if ((r = open_exec(path, &exe->file, depth < SHEBANG_DEPTH, &pe_only))) goto out;
        char head[256];
        int64_t n = file_read_at(exe->file, head, sizeof head - 1, 0);
        if (n < 0) { r = (int)n; goto out; }
        if (n >= 2 && head[0] == '#' && head[1] == '!') {
            if (depth == SHEBANG_DEPTH) { r = -ELOOP; goto out; }
            head[n] = 0;
            char *nl = strchr(head, '\n');
            if (!nl && n == sizeof head - 1) { r = -ENOEXEC; goto out; }
            if (nl) *nl = 0;
            char *p = head + 2;
            while (*p == ' ' || *p == '\t') p++;
            char *ip = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            char *arg = NULL;
            if (*p) {
                *p++ = 0;
                while (*p == ' ' || *p == '\t') p++;
                if (*p) {
                    arg = p;                            /* the rest, as one argument (as Linux) */
                    char *e = arg + strlen(arg);
                    while (e > arg && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
                }
            }
            if (!*ip) { r = -ENOEXEC; goto out; }
            if ((r = bprm_shebang(b, ip, arg, path))) goto out;
            /* bprm_shebang put the new argv strings in front; envp stays behind. */
            strlcpy(path, ip, sizeof path);
            file_put(exe->file);
            exe->file = NULL;
            continue;
        }
        if (depth < SHEBANG_DEPTH && strcmp(path, WINRUN_PATH) != 0 && is_pe(exe->file, head, n)) {
            /* A Windows program (PE): run it under winrun, as if it began
             * with "#!/usr/lib/ditto/bin/winrun".  An ordinary file that happens to start
             * with "MZ" stays ENOEXEC. */
            if ((r = bprm_shebang(b, WINRUN_PATH, NULL, path))) goto out;
            strlcpy(path, WINRUN_PATH, sizeof path);
            file_put(exe->file);
            exe->file = NULL;
            continue;
        }
        if (pe_only) { r = -EACCES; goto out; }  /* let in only to go to winrun */
        break;
    }
    if ((r = elf_read(exe))) goto out;
    /* A set-user-id (set-group-id) program runs as its file's owner
     * (group); not under a tracer, not for a script, not after
     * PR_SET_NO_NEW_PRIVS, not from a nosuid mount, and not for an owner
     * the caller's user namespace cannot name (as Linux).  The capability
     * sets change as Linux's commoncap says (cred_exec). */
    struct cred *cr = &t->group->cred;
    struct inode *xi = exe->file->inode;
    uint32_t xmode = xi->mode;
    bool nosuid = t->group->ptraced || t->no_new_privs || vfs_dentry_mnt_flag(exe->file->dentry, MNT_NOSUID);
    struct user_ns *uns = current_user_ns();
    b->cred = *cr;
    if ((xmode & S_ISUID) && !nosuid && kuid_has_mapping(uns, xi->uid)) b->cred.euid = xi->uid;
    if ((xmode & S_ISGID) && (xmode & 0010) && !nosuid && kgid_has_mapping(uns, xi->gid)) b->cred.egid = xi->gid;
    bool setid = b->cred.euid != cr->euid || b->cred.egid != cr->egid;
    b->secure = cred_exec(cr, &b->cred, setid);
    b->euid = b->cred.euid;
    b->egid = b->cred.egid;
    int has_interp = elf_interp(exe, b->interp);
    if (has_interp < 0) { r = has_interp; goto out; }
    if (has_interp) {
        interp = kzalloc(sizeof *interp);
        if (!interp) { r = -ENOMEM; goto out; }
        if ((r = open_exec(b->interp, &interp->file, false, NULL))) goto out;
        if ((r = elf_read(interp))) goto out;
        if (interp->eh.type != ET_DYN || interp->is32 != exe->is32) { r = -ELIBBAD; goto out; }
        char dummy[PATH_MAX];
        if (elf_interp(interp, dummy) != 0) { r = -ELIBBAD; goto out; }
    }
    uint64_t pie = exe->is32 ? PIE32_BASE : PIE_BASE, ib = exe->is32 ? INTERP32_BASE : INTERP_BASE;
    exe->base = exe->eh.type == ET_DYN ? pie - exe->lo : 0;
    if (interp) interp->base = ib - interp->lo;
    if (exe->base + exe->hi > ib || exe->base + exe->lo < USER_BASE) { r = -ENOEXEC; goto out; }
    if (interp && interp->base + interp->hi > (exe->is32 ? STACK32_TOP - (64ULL << 20) : USER_STACK_TOP)) { r = -ENOEXEC; goto out; }

    /* Build the new address space while the old one stays intact. */
    struct mm *old_mm = t->mm, *mm = mm_create();
    if (!mm) { r = -ENOMEM; goto out; }
    uint64_t rsp = 0;
    uint64_t flags = spin_lock_irqsave(&tasklist_lock);  /* page faults look at t->mm */
    task_lock(t);
    t->mm = mm;
    task_unlock(t);
    mm_activate(mm);
    spin_unlock_irqrestore(&tasklist_lock, flags);
    mutex_lock(&mm->lock);
    r = elf_map(mm, exe);
    if (!r && interp) r = elf_map(mm, interp);
    if (!r) {
        note_layout(mm, exe);
        mm->exe_file = file_get(exe->file);
        /* Page aligned, as Linux: the heap starts on a page of its own. */
        mm->brk_start = mm->brk = ALIGN_UP(exe->base + exe->hi, PG);
        mm->mmap_base = exe->is32 ? MMAP32_BASE : USER_MMAP_BASE;
        mm->ia32 = exe->is32;
    }
    mutex_unlock(&mm->lock);
    if (!r) r = build_stack(mm, b, exe, interp, &rsp);    /* faults take mm->lock itself */
    if (!r) r = de_thread();
    if (r) {
        task_lock(t);
        t->mm = old_mm;
        task_unlock(t);
        mm_activate(old_mm);
        mm_put(mm);
        goto out;
    }

    /* Point of no return. */
    ia32_scratch_free(t, old_mm);
    if (old_mm) mm_put(old_mm);
    /* The saved ids follow the effective ones across exec (Linux). */
    cr->euid = cr->suid = cr->fsuid = b->euid;
    cr->egid = cr->sgid = cr->fsgid = b->egid;
    cr->cap_permitted = b->cred.cap_permitted;
    cr->cap_effective = b->cred.cap_effective;
    cr->cap_ambient = b->cred.cap_ambient;
    cr->securebits = b->cred.securebits;
    /* A program that gained privileges may not be looked into. */
    t->group->undumpable = b->secure;
    if (t->vfork_done) { complete(t->vfork_done); t->vfork_done = NULL; }
    if (t->files->refs > 1) {
        struct files *nf = files_dup(t->files);
        if (nf) {
            task_lock(t);
            struct files *of = t->files;
            t->files = nf;
            task_unlock(t);
            files_put(of);
        }
    }
    files_close_on_exec(t->files);
    if (t->group) ptimers_delete_all(t->group);        /* POSIX timers do not survive exec */
    if (t->sighand->refs > 1) {
        struct sighand *nh = sighand_dup(t->sighand);
        if (nh) {
            uint64_t sf = spin_lock_irqsave(&tasklist_lock);
            struct sighand *old = t->sighand;
            task_lock(t);
            t->sighand = nh;
            task_unlock(t);
            spin_unlock_irqrestore(&tasklist_lock, sf);
            sighand_put(old);
        }
    }
    sighand_reset_for_exec(t->sighand);
    t->altstack_sp = t->altstack_size = 0;
    t->altstack_flags = SS_DISABLE;
    t->clear_child_tid = t->set_child_tid = 0;
    t->fs_base = 0;
    t->user_gs_base = 0;
    /* 32-bit code needs valid data selectors; its TLS (set_thread_area) starts empty */
    uint16_t dsel = exe->is32 ? SEL_UDATA : 0;
    t->user_ds = t->user_es = dsel;
    t->user_fs = 0;
    __asm__ volatile("movw %w0, %%ds\n\tmovw %w0, %%es\n\tmovw %w1, %%fs" :: "r"(dsel), "r"(0));
    memset(t->tls, 0, sizeof t->tls);
    tls_load(t);
    set_user_gs(t, 0);
    wrmsr(MSR_FS_BASE, 0);
    wrmsr(MSR_KERNEL_GS_BASE, 0);
    fpu_state_init(t->fpu);
    fpu_restore(t->fpu);
    const char *base = strrchr(b->path, '/');
    task_lock(t);
    strlcpy(t->name, base ? base + 1 : b->path, sizeof t->name);
    task_unlock(t);

    memset(frame, 0, sizeof *frame);
    frame->rip = interp ? interp->base + interp->eh.entry : exe->base + exe->eh.entry;
    frame->rsp = rsp;
    frame->cs = exe->is32 ? SEL_UCODE32 : SEL_UCODE;
    frame->ss = SEL_UDATA;
    frame->rflags = RFLAGS_IF | 0x2;
    frame->error = (uint64_t)-2;                    /* no syscall return value to fix up */
    r = 0;
    ptrace_exec_trap();

out:
    image_close(exe);
    image_close(interp);
out_early:
    kfree(interp);
    kfree(exe);
    if (b) bprm_free(b);
    return r;
}
