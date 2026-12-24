/*
 * anon.c: files with no name in any file system.
 *
 * eventfd, epoll, timerfd and signalfd descriptors are files that exist
 * only while something holds them.  Each kind gets an internal super
 * whose type is the kind's name, so /proc/<pid>/fd shows them as Linux
 * does ("anon_inode:[eventfd]").  Each file has its own inode, mode 0600
 * with no file type, owned by the creator.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/anon.h>
#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/wait.h>
#include <lib/string.h>

#define KINDS 16
static struct { const char *name; struct super *sb; } kinds[KINDS];
static struct mutex kinds_lock = MUTEX_INIT(kinds_lock);

static struct super *kind_super(const char *name)
{
    mutex_lock(&kinds_lock);
    struct super *sb = NULL;
    for (int i = 0; i < KINDS && !sb; i++) {
        if (!kinds[i].name) {
            kinds[i].sb = super_new(name);
            if (kinds[i].sb) {
                kinds[i].sb->internal = true;
                kinds[i].name = name;
            }
            sb = kinds[i].sb;
            break;
        }
        if (!strcmp(kinds[i].name, name)) sb = kinds[i].sb;
    }
    mutex_unlock(&kinds_lock);
    return sb;
}

struct file *anon_file_new(const char *kind, const struct file_ops *fops, void *priv,
                           uint32_t flags)
{
    struct super *sb = kind_super(kind);
    if (!sb) return ERR_PTR(-ENOMEM);
    struct inode *ino = inode_new(sb, 0600);
    if (!ino) return ERR_PTR(-ENOMEM);
    ino->fops = fops;
    ino->nlink = 0;                       /* freed with its last file */
    if (current->group) {
        ino->uid = current->group->cred.fsuid;
        ino->gid = current->group->cred.fsgid;
    }
    struct file *f = file_open_inode(ino, NULL, flags & ~(uint32_t)O_CLOEXEC);
    inode_put(ino);
    if (!IS_ERR(f)) f->priv = priv;
    return f;
}

bool anon_file_is(struct file *f, const struct file_ops *fops)
{
    return f && f->fops == fops && f->inode && !f->dentry;
}

int anon_fd_new(const char *kind, const struct file_ops *fops, void *priv, uint32_t flags,
                struct file **out)
{
    struct file *f = anon_file_new(kind, fops, priv, flags);
    if (IS_ERR(f)) return (int)PTR_ERR(f);
    int fd = fd_install(current->files, f, 0, flags & O_CLOEXEC);
    if (fd < 0) {
        f->priv = NULL;                   /* the caller still owns priv */
        file_put(f);
        return fd;
    }
    if (out) *out = f;
    return fd;
}
