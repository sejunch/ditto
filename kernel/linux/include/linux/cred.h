/*
 * linux/cred.h: credentials.  A task's are a snapshot of its Ditto ids
 * (lkpi/task.h), taken when it is current; nothing here changes them.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_CRED_H
#define _LKPI_LINUX_CRED_H
#include <linux/types.h>
#include <linux/uidgid.h>
#include <linux/sched.h>
#include <lkpi/task.h>

/* The layout of lkpi_task's lkpi_ids[8]. */
struct cred {
    kuid_t uid;
    kgid_t gid;
    kuid_t suid;
    kgid_t sgid;
    kuid_t euid;
    kgid_t egid;
    kuid_t fsuid;
    kgid_t fsgid;
};
_Static_assert(sizeof(struct cred) == 8 * sizeof(unsigned int), "struct cred is lkpi_ids");

#define current_cred() (current->cred)
#define current_uid() (current_cred()->uid)
#define current_gid() (current_cred()->gid)
#define current_euid() (current_cred()->euid)
#define current_egid() (current_cred()->egid)
#define current_fsuid() (current_cred()->fsuid)
static inline const struct cred *get_cred(const struct cred *c) { return c; }
static inline void put_cred(const struct cred *c) { (void)c; }
#endif
