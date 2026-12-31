/*
 * lkpi/devnode.h: /dev nodes for Linux drivers that leave them to user
 * space (kernel/linux/fs.c).
 *
 * NVIDIA's drivers register their character devices with
 * register_chrdev_region/alloc_chrdev_region and cdev_add but never call
 * device_create: on Linux, nvidia-modprobe or a udev rule runs mknod.
 * Here a rule plays that part.  It names a region (the name given to
 * register_chrdev_region, alloc_chrdev_region or register_chrdev), and
 * its nodes() says which nodes a cdev added on that region gets.  The
 * linuxkpi makes them when the cdev is added, takes them away with
 * cdev_del (or when the rule goes), and asks every rule again on
 * lkpi_devnodes_refresh(), for minors that came to be used after the
 * add.  A rule with proc_watch is also asked again, from a work item,
 * whenever a linuxkpi /proc entry whose path starts so appears or goes
 * (the nvidia-caps files that say which capability minors exist).
 *
 * A node that already exists when its rule asks for it (made by hand or
 * by device_create) is left as it is and never removed by the rule.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_DEVNODE_H
#define _LKPI_DEVNODE_H
#include <linux/types.h>
#include <linux/list.h>

#define LKPI_DEVNODE_MAX 256            /* nodes one cdev can have (Ditto's minors) */

struct lkpi_devnode {
    char name[64];                      /* under /dev; may hold a directory ("nvidia-caps/nvidia-cap1") */
    umode_t mode;                       /* permission bits */
    unsigned int uid, gid;
    dev_t devt;                         /* within the cdev's minors */
};

struct lkpi_devnode_rule {
    const char *region;
    const char *proc_watch;             /* NULL, or the start of paths below /proc ("driver/nvidia") */
    /* The nodes for a cdev on minors [first, first + count) of the
     * region, into out (at most max); how many.  May sleep.  cdev_add
     * calls it, so with whatever locks its caller holds; it must not add
     * or delete cdevs. */
    int (*nodes)(const struct lkpi_devnode_rule *rule, dev_t first, unsigned int count,
                 struct lkpi_devnode *out, int max);
    struct list_head link;
};

/* Adding a rule makes the nodes of cdevs already added; removing it
 * takes away the nodes it made. */
void lkpi_devnode_rule_add(struct lkpi_devnode_rule *rule);
void lkpi_devnode_rule_remove(struct lkpi_devnode_rule *rule);
/* The rule for a region name, or NULL. */
struct lkpi_devnode_rule *lkpi_devnode_rule_find(const char *region);
/* Ask every rule again, now. */
void lkpi_devnodes_refresh(void);
/* Wait for the refresh a /proc change started (tests). */
void lkpi_devnodes_flush(void);
/* kfile.c: the /proc entry at path (below /proc) appeared or went. */
void lkpi_devnodes_proc_changed(const char *path);

/* kfile.c: calls fn with the path below /proc of every file (not
 * directory) under the linuxkpi /proc directory dir; how many, or
 * -ENOENT when there is no such directory.  fn runs with no lock held. */
int lkpi_proc_walk(const char *dir, void (*fn)(void *ctx, const char *path), void *ctx);

#endif
