/*
 * nsproxy.h: the namespaces a task lives in (kernel/proc/nsproxy.c).
 *
 * Linux's set: the user namespace goes with the credentials (userns.h);
 * the others (uts, ipc, mount, pid for children, network, cgroup) are
 * shared through one struct nsproxy that clone, unshare and setns replace
 * whole.  A task with no nsproxy (a kernel thread) is in the first of
 * each.  Each namespace names the user namespace that owns it: having
 * CAP_SYS_ADMIN there is what changing it takes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_NSPROXY_H
#define KERNEL_NSPROXY_H

#include <kernel/types.h>
#include <kernel/uts.h>

struct user_ns;
struct task;
struct cred;
struct mnt_ns;
struct pid_ns;

/* Linux's CLONE_NEW* bits */
#define CLONE_NEWTIME   0x00000080
#define CLONE_NEWCGROUP 0x02000000
#define CLONE_NEWUTS    0x04000000
#define CLONE_NEWIPC    0x08000000
#define CLONE_NEWUSER   0x10000000
#define CLONE_NEWPID    0x20000000
#define CLONE_NEWNET    0x40000000
#define CLONE_NEW_ANY (CLONE_NEWNS_BIT | CLONE_NEWCGROUP | CLONE_NEWUTS | CLONE_NEWIPC | \
                       CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNET)
#define CLONE_NEWNS_BIT 0x00020000

struct uts_ns {
    int refs;
    struct user_ns *user_ns;
    char hostname[UTS_LEN + 1], domainname[UTS_LEN + 1];
    uint64_t ino;
};

struct ipc_ns {
    int refs;
    struct user_ns *user_ns;
    uint64_t ino;
};

/* A network namespace other than the first has only a loopback device of
 * its own (kernel/net): none of the machine's interfaces. */
struct net_ns {
    int refs;
    struct user_ns *user_ns;
    uint64_t ino;
    bool lo_up;                     /* RTM_NEWLINK set lo up */
    bool lo_addr;                   /* RTM_NEWADDR gave it 127.0.0.1/8 */
};

struct cgroup_ns {
    int refs;
    struct user_ns *user_ns;
    uint64_t ino;
};

struct nsproxy {
    int refs;
    struct uts_ns *uts;
    struct ipc_ns *ipc;
    struct mnt_ns *mnt;
    struct pid_ns *pid_for_children;
    struct net_ns *net;
    struct cgroup_ns *cgroup;
};

extern struct nsproxy init_nsproxy;
extern struct uts_ns init_uts_ns;
extern struct ipc_ns init_ipc_ns;
extern struct net_ns init_net_ns;
extern struct cgroup_ns init_cgroup_ns;

struct nsproxy *task_nsproxy(struct task *t);
struct nsproxy *nsproxy_get(struct nsproxy *p);
void nsproxy_put(struct nsproxy *p);

/* The caller's (current's) namespaces. */
struct uts_ns *current_uts_ns(void);
struct ipc_ns *current_ipc_ns(void);
struct net_ns *current_net_ns(void);
struct user_ns *current_uts_user_ns(void);
struct user_ns *current_net_user_ns(void);
struct user_ns *current_ipc_user_ns(void);
static inline bool net_ns_is_init(const struct net_ns *n) { return n == &init_net_ns; }

/* clone/fork: the child's namespaces, given its credentials (with any new
 * user namespace already made).  0 or -errno; sets child->nsproxy. */
int ns_clone(struct task *child, struct task *parent, uint64_t flags, struct cred *child_cred);
/* Check clone's namespace flags against each other (EINVAL). */
int ns_clone_check(uint64_t flags);
/* The task is going away. */
void ns_exit(struct task *t);

/* A namespace's number in /proc/PID/ns, and what kind it is. */
enum ns_type { NS_CGROUP, NS_IPC, NS_MNT, NS_NET, NS_PID, NS_PID_CHILDREN, NS_USER, NS_UTS,
               NS_TIME, NS_TIME_CHILDREN, NS_NTYPES };
uint64_t ns_alloc_ino(void);
/* For /proc/PID/ns/<name>: "<type>:[<ino>]" and an open file for it. */
const char *ns_type_name(enum ns_type t);
int ns_describe(struct task *t, enum ns_type type, char *buf, size_t len);
struct file *ns_open_file(struct task *t, enum ns_type type, int *err);
struct inode;
struct inode *ns_inode(struct task *t, enum ns_type type, int *err);    /* an nsfs inode (inode_put it) */

#endif
