/*
 * perm.c: who may do what with a file (Linux's discretionary access
 * control).
 *
 * A file's mode gives read, write and execute bits to its owner, its
 * group and everyone else; a process is checked with its file system
 * ids (fsuid, fsgid and the supplementary groups), which follow the
 * effective ids.  Linux's capabilities override the bits: CAP_DAC_OVERRIDE
 * reads and writes anything and searches any directory, but runs only
 * files someone may execute; CAP_DAC_READ_SEARCH reads and searches.  They
 * count over files whose owner and group the caller's user namespace can
 * name, so root that dropped them, and the root of a user namespace over
 * files from outside it, are refused.  File systems that keep no owners
 * (FAT, exFAT, NTFS) give everyone the owner's bits, as a desktop mounts
 * a USB stick for its user.  The kernel's own work (no process, or a
 * kernel thread) is never refused.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/userns.h>

const struct cred *caller_cred(void)
{
    return current && current->group ? &current->group->cred : NULL;
}

bool cred_in_group(const struct cred *c, uint32_t gid)
{
    if (c->fsgid == gid) return true;
    for (int i = 0; i < c->ngroups && i < 16; i++)
        if (c->groups[i] == gid) return true;
    return false;
}

int inode_permission_cred(const struct cred *c, struct inode *ino, int mask)
{
    if (!c || !ino) return 0;
    if (ino->iops && ino->iops->permission) return ino->iops->permission(ino, mask, c);
    return generic_permission(c, ino, mask);
}

int generic_permission(const struct cred *c, struct inode *ino, int mask)
{
    if (!c || !ino) return 0;
    mask &= MAY_READ | MAY_WRITE | MAY_EXEC;
    uint32_t mode = ino->mode;
    uint32_t bits;
    if ((ino->sb && ino->sb->no_owners) || c->fsuid == ino->uid) bits = mode >> 6;
    else if (cred_in_group(c, ino->gid)) bits = mode >> 3;
    else bits = mode;
    if (!(mask & ~(int)bits & 7)) return 0;
    /* Linux's capability overrides: CAP_DAC_OVERRIDE for everything but
     * running a file no one may run, CAP_DAC_READ_SEARCH for reading and
     * searching; each over files whose owner the caller's user namespace
     * can name. */
    if (capable_wrt_inode(c, ino, CAP_DAC_OVERRIDE) &&
        (!(mask & MAY_EXEC) || S_ISDIR(mode) || (mode & 0111)))
        return 0;
    if (capable_wrt_inode(c, ino, CAP_DAC_READ_SEARCH) &&
        (mask == MAY_READ || (S_ISDIR(mode) && !(mask & MAY_WRITE))))
        return 0;
    return -EACCES;
}

int inode_permission(struct inode *ino, int mask)
{
    return inode_permission_cred(caller_cred(), ino, mask);
}

bool fs_capable(void)
{
    return capable_cap(CAP_DAC_OVERRIDE);
}

bool capable(void)
{
    return capable_cap(CAP_SYS_ADMIN);
}

bool owner_or_capable(struct inode *ino)
{
    const struct cred *c = caller_cred();
    if (!c) return true;
    if (ino->sb && (ino->sb->no_owners || ino->sb->remote_perms)) return true;
    return c->fsuid == ino->uid || capable_wrt_inode(c, ino, CAP_FOWNER);
}

/* The sticky bit (/tmp): only the file's owner, the directory's owner or
 * one with CAP_FOWNER may remove or rename a name in such a directory. */
int may_delete(struct inode *dir, struct inode *victim)
{
    int r = inode_permission(dir, MAY_WRITE | MAY_EXEC);
    if (r) return r;
    const struct cred *c = caller_cred();
    if (!c || !(dir->mode & S_ISVTX)) return 0;
    if (c->fsuid == dir->uid || (victim && c->fsuid == victim->uid)) return 0;
    if (dir->sb && (dir->sb->no_owners || dir->sb->remote_perms)) return 0;
    if (victim ? capable_wrt_inode(c, victim, CAP_FOWNER) : capable_wrt_inode(c, dir, CAP_FOWNER)) return 0;
    return -EPERM;
}
