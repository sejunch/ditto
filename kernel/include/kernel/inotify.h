/*
 * inotify.h: file system change notification (inotify).
 *
 * The VFS calls the fsnotify_* hooks wherever a name is created, removed
 * or moved and wherever a file is opened, read, written, closed or has
 * its attributes changed.  Each hook costs one atomic load while nobody
 * watches anything, and one pointer test per inode while nobody watches
 * that inode or its directory.
 *
 * The constants and struct inotify_event are Linux's.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_INOTIFY_H
#define KERNEL_INOTIFY_H

#include <kernel/types.h>

#define IN_ACCESS        0x00000001
#define IN_MODIFY        0x00000002
#define IN_ATTRIB        0x00000004
#define IN_CLOSE_WRITE   0x00000008
#define IN_CLOSE_NOWRITE 0x00000010
#define IN_OPEN          0x00000020
#define IN_MOVED_FROM    0x00000040
#define IN_MOVED_TO      0x00000080
#define IN_CREATE        0x00000100
#define IN_DELETE        0x00000200
#define IN_DELETE_SELF   0x00000400
#define IN_MOVE_SELF     0x00000800
#define IN_ALL_EVENTS    0x00000fff

#define IN_UNMOUNT       0x00002000
#define IN_Q_OVERFLOW    0x00004000
#define IN_IGNORED       0x00008000

#define IN_ONLYDIR       0x01000000
#define IN_DONT_FOLLOW   0x02000000
#define IN_EXCL_UNLINK   0x04000000
#define IN_MASK_CREATE   0x10000000
#define IN_MASK_ADD      0x20000000
#define IN_ISDIR         0x40000000
#define IN_ONESHOT       0x80000000

struct linux_inotify_event {
    int32_t wd;
    uint32_t mask;
    uint32_t cookie;
    uint32_t len;                   /* bytes of name[], NUL-padded to 16 */
    char name[];
};

struct inode;
struct dentry;
struct file;
struct super;

/* Watches in the whole system: the hooks return at once while it is 0. */
extern int inotify_nmarks;
static inline bool fsnotify_active(void)
{
    return __atomic_load_n(&inotify_nmarks, __ATOMIC_RELAXED) != 0;
}

void __fsnotify_inode(struct inode *ino, uint32_t mask);
void __fsnotify_dentry(struct dentry *d, uint32_t mask);
void __fsnotify_dir(struct inode *dir, uint32_t mask, uint32_t cookie, const char *name);
void __fsnotify_file(struct file *f, uint32_t mask);
void __fsnotify_removed(struct inode *ino);
void __fsnotify_umount(struct super *sb);

/* An event about the inode itself, for its own watches only. */
static inline void fsnotify_inode(struct inode *ino, uint32_t mask)
{
    if (fsnotify_active()) __fsnotify_inode(ino, mask);
}

/* An event about the file named by d: its own watches, and its
 * directory's watches with d's name. */
static inline void fsnotify_dentry(struct dentry *d, uint32_t mask)
{
    if (fsnotify_active()) __fsnotify_dentry(d, mask);
}

/* A name in dir was created, removed or moved (mask may carry IN_ISDIR). */
static inline void fsnotify_dir(struct inode *dir, uint32_t mask, uint32_t cookie, const char *name)
{
    if (fsnotify_active()) __fsnotify_dir(dir, mask, cookie, name);
}

/* An event on an open file (by its dentry when it has one). */
static inline void fsnotify_file(struct file *f, uint32_t mask)
{
    if (fsnotify_active()) __fsnotify_file(f, mask);
}

/* The inode's last name is gone: IN_DELETE_SELF, then its watches end. */
static inline void fsnotify_removed(struct inode *ino)
{
    if (fsnotify_active()) __fsnotify_removed(ino);
}

/* The file system is going away: IN_UNMOUNT, and its watches end. */
static inline void fsnotify_umount(struct super *sb)
{
    if (fsnotify_active()) __fsnotify_umount(sb);
}

/* A new cookie pairing IN_MOVED_FROM with IN_MOVED_TO. */
uint32_t fsnotify_cookie(void);

/* The limits /proc/sys/fs/inotify shows. */
void inotify_limits(uint32_t *events, uint32_t *watches, uint32_t *instances);

#endif
