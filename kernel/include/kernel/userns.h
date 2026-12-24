/*
 * userns.h: user namespaces and capabilities (kernel/proc/userns.c).
 *
 * Credentials hold kernel ids: the uids and gids of the first ("init")
 * user namespace.  A user namespace maps ranges of its own ids onto
 * those (/proc/PID/uid_map, gid_map); a process sees and names ids
 * through the maps of its own namespace, and ids that are not mapped
 * read as the overflow id 65534.
 *
 * Capabilities are Linux's: the permitted, effective, inheritable,
 * bounding and ambient sets of struct cred, with the same rules for
 * execve, set*id and capset.  A capability works in the namespace the
 * credentials belong to and the namespaces below it; the creator of a
 * namespace (its effective uid in the parent) holds every capability in
 * it.  The kernel's own checks ask ns_capable(namespace, capability).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_USERNS_H
#define KERNEL_USERNS_H

#include <kernel/types.h>

/* Linux's capability numbers */
#define CAP_CHOWN            0
#define CAP_DAC_OVERRIDE     1
#define CAP_DAC_READ_SEARCH  2
#define CAP_FOWNER           3
#define CAP_FSETID           4
#define CAP_KILL             5
#define CAP_SETGID           6
#define CAP_SETUID           7
#define CAP_SETPCAP          8
#define CAP_LINUX_IMMUTABLE  9
#define CAP_NET_BIND_SERVICE 10
#define CAP_NET_BROADCAST    11
#define CAP_NET_ADMIN        12
#define CAP_NET_RAW          13
#define CAP_IPC_LOCK         14
#define CAP_IPC_OWNER        15
#define CAP_SYS_MODULE       16
#define CAP_SYS_RAWIO        17
#define CAP_SYS_CHROOT       18
#define CAP_SYS_PTRACE       19
#define CAP_SYS_PACCT        20
#define CAP_SYS_ADMIN        21
#define CAP_SYS_BOOT         22
#define CAP_SYS_NICE         23
#define CAP_SYS_RESOURCE     24
#define CAP_SYS_TIME         25
#define CAP_SYS_TTY_CONFIG   26
#define CAP_MKNOD            27
#define CAP_LEASE            28
#define CAP_AUDIT_WRITE      29
#define CAP_AUDIT_CONTROL    30
#define CAP_SETFCAP          31
#define CAP_MAC_OVERRIDE     32
#define CAP_MAC_ADMIN        33
#define CAP_SYSLOG           34
#define CAP_WAKE_ALARM       35
#define CAP_BLOCK_SUSPEND    36
#define CAP_AUDIT_READ       37
#define CAP_PERFMON          38
#define CAP_BPF              39
#define CAP_CHECKPOINT_RESTORE 40
#define CAP_LAST_CAP         40
#define CAP_FULL_SET         ((1ULL << (CAP_LAST_CAP + 1)) - 1)
#define CAP_BIT(c)           (1ULL << (c))
/* The file system capabilities, which follow fsuid. */
#define CAP_FS_MASK (CAP_BIT(CAP_CHOWN) | CAP_BIT(CAP_DAC_OVERRIDE) | CAP_BIT(CAP_DAC_READ_SEARCH) | \
                     CAP_BIT(CAP_FOWNER) | CAP_BIT(CAP_FSETID) | CAP_BIT(CAP_LINUX_IMMUTABLE) | \
                     CAP_BIT(CAP_MAC_OVERRIDE) | CAP_BIT(CAP_MKNOD))

/* securebits (prctl PR_SET_SECUREBITS) */
#define SECBIT_NOROOT                (1u << 0)
#define SECBIT_NOROOT_LOCKED         (1u << 1)
#define SECBIT_NO_SETUID_FIXUP       (1u << 2)
#define SECBIT_NO_SETUID_FIXUP_LOCKED (1u << 3)
#define SECBIT_KEEP_CAPS             (1u << 4)
#define SECBIT_KEEP_CAPS_LOCKED      (1u << 5)
#define SECBIT_NO_CAP_AMBIENT_RAISE  (1u << 6)
#define SECBIT_NO_CAP_AMBIENT_RAISE_LOCKED (1u << 7)
#define SECBIT_ALL_BITS              0xffu

#define OVERFLOW_ID 65534u
#define INVALID_ID  0xffffffffu

#define USERNS_MAX_LEVEL 32
#define ID_MAP_MAX 340              /* Linux's limit of lines in uid_map */

struct id_extent { uint32_t first, lower, count; };   /* lower: a kernel id */
struct id_map { int n; struct id_extent *e; };

struct user_ns {
    int refs;
    struct user_ns *parent;
    int level;                      /* 0 for the first namespace */
    uint32_t owner, group;          /* kernel ids of the creator */
    struct id_map uid_map, gid_map; /* empty until written; written once */
    bool setgroups_denied;          /* /proc/PID/setgroups said "deny" (or a parent did) */
    bool owner_had_setfcap;         /* the creator could map uid 0 of its own (Linux 5.12+) */
    uint64_t ino;                   /* its number in /proc/PID/ns/user */
};

extern struct user_ns init_user_ns;

struct cred;
struct task;

struct user_ns *userns_get(struct user_ns *ns);
void userns_put(struct user_ns *ns);
/* The namespace of the caller's credentials (init_user_ns for the kernel). */
struct user_ns *current_user_ns(void);
/* Is `ns` `anc` or below it? */
bool userns_is_below(struct user_ns *ns, struct user_ns *anc);

/* ids between a namespace and the kernel's */
uint32_t make_kuid(struct user_ns *ns, uint32_t uid);    /* INVALID_ID if not mapped */
uint32_t make_kgid(struct user_ns *ns, uint32_t gid);
uint32_t from_kuid(struct user_ns *ns, uint32_t kuid);   /* INVALID_ID if not mapped */
uint32_t from_kgid(struct user_ns *ns, uint32_t kgid);
uint32_t from_kuid_munged(struct user_ns *ns, uint32_t kuid);    /* OVERFLOW_ID if not mapped */
uint32_t from_kgid_munged(struct user_ns *ns, uint32_t kgid);
static inline bool kuid_has_mapping(struct user_ns *ns, uint32_t k) { return from_kuid(ns, k) != INVALID_ID; }
static inline bool kgid_has_mapping(struct user_ns *ns, uint32_t k) { return from_kgid(ns, k) != INVALID_ID; }

/* Capabilities: does c (the caller's for ns_capable) hold cap in ns? */
bool cred_ns_capable(const struct cred *c, struct user_ns *ns, int cap);
bool ns_capable(struct user_ns *ns, int cap);
/* In the first namespace: the whole system's power. */
bool capable_cap(int cap);
/* cap over a file: held in the caller's namespace, which maps the
 * file's owner and group (Linux's capable_wrt_inode_uidgid). */
struct inode;
bool capable_wrt_inode(const struct cred *c, struct inode *ino, int cap);

/* The rules credentials follow (Linux's commoncap): call after a set*id
 * changed `nw` from `old`. */
void cred_fixup_setuid(const struct cred *old, struct cred *nw);
/* After setfsuid. */
void cred_fixup_setfsuid(const struct cred *old, struct cred *nw);
/* execve: the new ids are already in nw (set-user-id bits applied unless
 * no_new_privs); computes the new capability sets.  Returns true when the
 * program gains privileges (AT_SECURE). */
bool cred_exec(const struct cred *old, struct cred *nw, bool setid_file);
/* Full capabilities in the first namespace: PID 1's credentials. */
void cred_init_root(struct cred *c);

/* A new user namespace owned by the caller's credentials, which move
 * into it with every capability (clone and unshare CLONE_NEWUSER). */
int userns_create(struct cred *c);
/* setns(2) into a user namespace. */
int userns_install(struct cred *c, struct user_ns *ns);

/* /proc/PID/uid_map, gid_map, setgroups (procfs). */
int userns_read_map(struct task *t, int which, char *buf, size_t len);   /* which: 0 uid, 1 gid */
int userns_write_map(struct task *t, int which, const char *buf, size_t len);
int userns_read_setgroups(struct task *t, char *buf, size_t len);
int userns_write_setgroups(struct task *t, const char *buf, size_t len);
/* May setgroups(2) be called in this namespace? */
bool userns_may_setgroups(struct user_ns *ns);

#endif
