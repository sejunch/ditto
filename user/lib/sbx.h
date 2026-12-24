/*
 * sbx.h: Linux's sandboxing interfaces for the tests (seccomp, capabilities,
 * namespaces, Landlock).  musl has no kernel headers, so the structures and
 * numbers are spelled out here, as <linux/...> gives them.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SBX_H
#define DITTO_SBX_H

#include <stdint.h>
#include <sys/syscall.h>
#include <unistd.h>

/* ---- seccomp ---- */
#define SECCOMP_MODE_STRICT 1
#define SECCOMP_MODE_FILTER 2
#define SECCOMP_SET_MODE_STRICT 0
#define SECCOMP_SET_MODE_FILTER 1
#define SECCOMP_GET_ACTION_AVAIL 2
#define SECCOMP_GET_NOTIF_SIZES 3
#define SECCOMP_FILTER_FLAG_TSYNC (1u << 0)
#define SECCOMP_FILTER_FLAG_LOG (1u << 1)
#define SECCOMP_FILTER_FLAG_NEW_LISTENER (1u << 3)
#define SECCOMP_FILTER_FLAG_TSYNC_ESRCH (1u << 4)
#define SECCOMP_RET_KILL_PROCESS 0x80000000u
#define SECCOMP_RET_KILL_THREAD 0x00000000u
#define SECCOMP_RET_TRAP 0x00030000u
#define SECCOMP_RET_ERRNO 0x00050000u
#define SECCOMP_RET_USER_NOTIF 0x7fc00000u
#define SECCOMP_RET_TRACE 0x7ff00000u
#define SECCOMP_RET_LOG 0x7ffc0000u
#define SECCOMP_RET_ALLOW 0x7fff0000u
#define AUDIT_ARCH_X86_64 0xC000003Eu
#define AUDIT_ARCH_I386 0x40000003u
#define SYS_SECCOMP 1

struct sock_filter { uint16_t code; uint8_t jt, jf; uint32_t k; };
struct sock_fprog { unsigned short len; struct sock_filter *filter; };
struct seccomp_data { int nr; uint32_t arch; uint64_t instruction_pointer; uint64_t args[6]; };

#define BPF_LD 0x00
#define BPF_LDX 0x01
#define BPF_ST 0x02
#define BPF_ALU 0x04
#define BPF_JMP 0x05
#define BPF_RET 0x06
#define BPF_W 0x00
#define BPF_H 0x08
#define BPF_ABS 0x20
#define BPF_MEM 0x60
#define BPF_JA 0x00
#define BPF_JEQ 0x10
#define BPF_K 0x00
#define BPF_DIV 0x30
#define BPF_STMT(c, k) { (uint16_t)(c), 0, 0, (uint32_t)(k) }
#define BPF_JUMP(c, k, t, f) { (uint16_t)(c), (uint8_t)(t), (uint8_t)(f), (uint32_t)(k) }
#define SD_NR 0
#define SD_ARCH 4
#define SD_ARG0 16

static inline long sbx_seccomp(unsigned op, unsigned flags, void *args)
{
    return syscall(SYS_seccomp, op, flags, args);
}

/* ---- capabilities ---- */
#define CAP_CHOWN 0
#define CAP_DAC_OVERRIDE 1
#define CAP_DAC_READ_SEARCH 2
#define CAP_KILL 5
#define CAP_SETGID 6
#define CAP_SETUID 7
#define CAP_SETPCAP 8
#define CAP_NET_ADMIN 12
#define CAP_SYS_CHROOT 18
#define CAP_SYS_ADMIN 21
#define CAP_LAST 40
#define CAP_V3 0x20080522
struct cap_hdr { uint32_t version; int pid; };
struct cap_dat { uint32_t effective, permitted, inheritable; };

static inline uint64_t sbx_caps(int which)    /* 0 eff, 1 prm, 2 inh */
{
    struct cap_hdr h = { CAP_V3, 0 };
    struct cap_dat d[2];
    if (syscall(SYS_capget, &h, d)) return ~0ULL;
    uint32_t lo = which == 0 ? d[0].effective : which == 1 ? d[0].permitted : d[0].inheritable;
    uint32_t hi = which == 0 ? d[1].effective : which == 1 ? d[1].permitted : d[1].inheritable;
    return lo | (uint64_t)hi << 32;
}

static inline int sbx_capset(uint64_t eff, uint64_t prm, uint64_t inh)
{
    struct cap_hdr h = { CAP_V3, 0 };
    struct cap_dat d[2] = { { (uint32_t)eff, (uint32_t)prm, (uint32_t)inh },
                            { (uint32_t)(eff >> 32), (uint32_t)(prm >> 32), (uint32_t)(inh >> 32) } };
    return (int)syscall(SYS_capset, &h, d);
}

#define CAP_ALL ((1ULL << (CAP_LAST + 1)) - 1)

/* ---- prctl ---- */
#define PR_SET_DUMPABLE 4
#define PR_GET_KEEPCAPS 7
#define PR_SET_KEEPCAPS 8
#define PR_GET_SECCOMP 21
#define PR_SET_SECCOMP 22
#define PR_CAPBSET_READ 23
#define PR_CAPBSET_DROP 24
#define PR_SET_CHILD_SUBREAPER 36
#define PR_SET_NO_NEW_PRIVS 38
#define PR_GET_NO_NEW_PRIVS 39
#define PR_CAP_AMBIENT 47
#define PR_CAP_AMBIENT_IS_SET 1
#define PR_CAP_AMBIENT_RAISE 2
#define PR_CAP_AMBIENT_LOWER 3
#define PR_CAP_AMBIENT_CLEAR_ALL 4

/* ---- namespaces ---- */
#ifndef CLONE_NEWNS
#define CLONE_NEWNS 0x00020000
#endif
#ifndef CLONE_NEWCGROUP
#define CLONE_NEWCGROUP 0x02000000
#endif
#ifndef CLONE_NEWUTS
#define CLONE_NEWUTS 0x04000000
#endif
#ifndef CLONE_NEWIPC
#define CLONE_NEWIPC 0x08000000
#endif
#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#ifndef CLONE_NEWPID
#define CLONE_NEWPID 0x20000000
#endif
#ifndef CLONE_NEWNET
#define CLONE_NEWNET 0x40000000
#endif

/* Write a short text to a file (/proc/self/uid_map and friends): the
 * write's result, or -1. */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
static inline long sbx_write_file(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    long n = write(fd, text, strlen(text));
    int e = n < 0 ? errno : 0;
    close(fd);
    if (e) errno = e;
    return n;
}

static inline long sbx_read_file(const char *path, char *buf, size_t len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    long n = read(fd, buf, len - 1);
    close(fd);
    buf[n > 0 ? n : 0] = 0;
    return n;
}


/* ---- Landlock (ABI 1) ---- */
#define NR_landlock_create_ruleset 444
#define NR_landlock_add_rule 445
#define NR_landlock_restrict_self 446
#define LANDLOCK_CREATE_RULESET_VERSION (1u << 0)
#define LANDLOCK_RULE_PATH_BENEATH 1
#define LANDLOCK_ACCESS_FS_EXECUTE (1ull << 0)
#define LANDLOCK_ACCESS_FS_WRITE_FILE (1ull << 1)
#define LANDLOCK_ACCESS_FS_READ_FILE (1ull << 2)
#define LANDLOCK_ACCESS_FS_READ_DIR (1ull << 3)
#define LANDLOCK_ACCESS_FS_REMOVE_DIR (1ull << 4)
#define LANDLOCK_ACCESS_FS_REMOVE_FILE (1ull << 5)
#define LANDLOCK_ACCESS_FS_MAKE_CHAR (1ull << 6)
#define LANDLOCK_ACCESS_FS_MAKE_DIR (1ull << 7)
#define LANDLOCK_ACCESS_FS_MAKE_REG (1ull << 8)
#define LANDLOCK_ACCESS_FS_MAKE_SOCK (1ull << 9)
#define LANDLOCK_ACCESS_FS_MAKE_FIFO (1ull << 10)
#define LANDLOCK_ACCESS_FS_MAKE_BLOCK (1ull << 11)
#define LANDLOCK_ACCESS_FS_MAKE_SYM (1ull << 12)
#define LANDLOCK_ACCESS_FS_REFER (1ull << 13)   /* ABI 2 */
struct landlock_ruleset_attr { uint64_t handled_access_fs; };
struct landlock_path_beneath_attr { uint64_t allowed_access; int32_t parent_fd; } __attribute__((packed));

static inline long sbx_ll_create(const void *attr, size_t size, uint32_t flags)
{
    return syscall(NR_landlock_create_ruleset, attr, size, flags);
}

static inline long sbx_ll_add(int fd, int type, const void *attr, uint32_t flags)
{
    return syscall(NR_landlock_add_rule, fd, type, attr, flags);
}

static inline long sbx_ll_restrict(int fd, uint32_t flags)
{
    return syscall(NR_landlock_restrict_self, fd, flags);
}
#endif
