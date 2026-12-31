/*
 * vfs.h: the virtual file system.
 *
 * Objects:
 *   inode    a file, directory, device or symlink inside one file system
 *   dentry   a name in the directory tree, cached for the life of the
 *            system for in-memory file systems; a mount hangs off one
 *   file     an open file: inode + position + flags, shared by dup/fork
 *   super    one mounted file system
 *
 * Constants and structure layouts that cross the system-call boundary
 * (open flags, stat, dirent64) are Linux's.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_VFS_H
#define KERNEL_VFS_H

#include <kernel/deck.h>
#include <kernel/spinlock.h>
#include <kernel/types.h>
#include <kernel/wait.h>

/* ---- Linux ABI constants ---- */

#define O_ACCMODE   0003
#define O_RDONLY    00
#define O_WRONLY    01
#define O_RDWR      02
#define O_CREAT     0100
#define O_EXCL      0200
#define O_NOCTTY    0400
#define O_TRUNC     01000
#define O_APPEND    02000
#define O_NONBLOCK  04000
#define O_DSYNC     010000
#define O_DIRECTORY 0200000
#define O_NOFOLLOW  0400000
#define O_CLOEXEC   02000000
#define O_PATH      010000000
#define O_LARGEFILE 0100000

#define S_IFMT   0170000
#define S_IFSOCK 0140000
#define S_IFLNK  0120000
#define S_IFREG  0100000
#define S_IFBLK  0060000
#define S_IFDIR  0040000
#define S_IFCHR  0020000
#define S_IFIFO  0010000
#define S_ISUID  04000
#define S_ISGID  02000
#define S_ISVTX  01000
#define S_ISDIR(m)  (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m)  (((m) & S_IFMT) == S_IFREG)
#define S_ISLNK(m)  (((m) & S_IFMT) == S_IFLNK)
#define S_ISCHR(m)  (((m) & S_IFMT) == S_IFCHR)
#define S_ISBLK(m)  (((m) & S_IFMT) == S_IFBLK)
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)
#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR        0x200
#define AT_SYMLINK_FOLLOW   0x400
#define AT_EMPTY_PATH       0x1000

#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10
#define DT_SOCK    12

#define NAME_MAX 255
#define PATH_MAX 4096
#define SYMLOOP_MAX 40

struct linux_stat {                 /* x86-64 struct stat, 144 bytes */
    uint64_t st_dev;
    uint64_t st_ino;
    uint64_t st_nlink;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t pad0;
    uint64_t st_rdev;
    int64_t st_size;
    int64_t st_blksize;
    int64_t st_blocks;
    int64_t st_atime, st_atime_nsec;
    int64_t st_mtime, st_mtime_nsec;
    int64_t st_ctime, st_ctime_nsec;
    int64_t reserved[3];
};

struct linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[];
};

/* poll events */
#define POLLIN   0x001
#define POLLPRI  0x002
#define POLLOUT  0x004
#define POLLERR  0x008
#define POLLHUP  0x010
#define POLLNVAL 0x020
#define POLLRDNORM 0x040
#define POLLWRNORM 0x100

/* ---- objects ---- */

struct inode;
struct file;
struct dentry;
struct super;
struct poll_table;
struct epitem;
struct inotify_mark;
struct cred;

/* What setattr changes (ATTR_*), as Linux's struct iattr. */
#define ATTR_MODE      (1 << 0)
#define ATTR_UID       (1 << 1)
#define ATTR_GID       (1 << 2)
#define ATTR_SIZE      (1 << 3)
#define ATTR_ATIME     (1 << 4)
#define ATTR_MTIME     (1 << 5)
#define ATTR_ATIME_NOW (1 << 7)
#define ATTR_MTIME_NOW (1 << 8)
struct iattr {
    uint32_t valid;
    uint32_t mode, uid, gid;
    uint64_t size;
    int64_t atime, mtime;
    uint32_t atime_ns, mtime_ns;
};

struct inode_ops {
    /* Find `name` in dir; return a new inode reference or NULL/-errno via *err. */
    struct inode *(*lookup)(struct inode *dir, const char *name, int *err);
    int (*create)(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev,
                  struct inode **out);
    /* open(O_CREAT) of a new regular file, where the file system makes and
     * opens it in one step (FUSE_CREATE: the new file opens for writing
     * even when its mode gives no write bit); its open() follows at once
     * in the same task.  Optional: create is used without it. */
    int (*create_open)(struct inode *dir, const char *name, uint32_t mode, uint32_t flags,
                       struct inode **out);
    int (*mkdir)(struct inode *dir, const char *name, uint32_t mode, struct inode **out);
    int (*symlink)(struct inode *dir, const char *name, const char *target, struct inode **out);
    int (*link)(struct inode *dir, const char *name, struct inode *target);
    int (*unlink)(struct inode *dir, const char *name, struct inode *victim);
    int (*rmdir)(struct inode *dir, const char *name, struct inode *victim);
    int (*rename)(struct inode *odir, const char *oname, struct inode *ndir,
                  const char *nname, struct inode *victim);
    int64_t (*readlink)(struct inode *ino, char *buf, uint64_t len);
    /* Magic links: return the dentry the link stands for (a reference),
     * or NULL with *err.  Path walks use this instead of readlink. */
    struct dentry *(*get_link)(struct inode *ino, struct dentry *self, int *err);
    int (*truncate)(struct inode *ino, uint64_t size);
    int (*sync_inode)(struct inode *ino);   /* write metadata back */
    /* File systems whose names and attributes can change behind the
     * kernel's back (FUSE): is the cached name d in dir still right?  1
     * yes, 0 no (it is looked up again), or -errno. */
    int (*revalidate)(struct inode *dir, struct dentry *d);
    /* Bring the attributes up to date before they are shown (stat). */
    int (*getattr)(struct inode *ino);
    /* Change attributes on the file system itself (chmod, chown, utimes):
     * the caller has checked who may; the inode is not changed first. */
    int (*setattr)(struct inode *ino, const struct iattr *a);
    /* Its own permission check in place of the mode bits (FUSE). */
    int (*permission)(struct inode *ino, int mask, const struct cred *c);
};

struct vma;
struct page;
struct map_frame {
    struct page *page;      /* referenced page, or NULL for device memory */
    uint64_t phys;          /* device memory: physical address */
    uint64_t cache;         /* device memory: PTE cache bits (PTE_CACHE_*) */
};

struct file_ops {
    int (*open)(struct inode *ino, struct file *f);
    int (*release)(struct inode *ino, struct file *f);
    int64_t (*read)(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user);
    int64_t (*write)(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user);
    int64_t (*lseek)(struct file *f, int64_t off, int whence);
    /* Emit linux_dirent64 records from f->pos on into a kernel buffer;
     * return bytes written (0 at the end).  Called with f->pos_lock held. */
    int64_t (*getdents)(struct file *f, void *kbuf, uint64_t len);
    int64_t (*ioctl)(struct file *f, uint32_t cmd, uint64_t arg);
    /* Current readiness; register on wait queues through pt if non-NULL. */
    uint32_t (*poll)(struct file *f, struct poll_table *pt);
    int (*fsync)(struct file *f);
    /* Shared mappings (MAP_SHARED).  Give the frame behind byte offset off
     * of the file: either a page, with a reference the mapping now owns,
     * or device memory (page NULL, phys and cache bits set) that has no
     * struct page and is never freed through a mapping.  Files without
     * this hook only allow private or read-only shared mappings. */
    int (*map_page)(struct file *f, uint64_t off, bool write, struct map_frame *out);
    /* Device mappings (the linuxkpi's character devices): every mmap of
     * the file, shared or private, makes a VM_DEVICE VMA (vm.h), always
     * shared, and calls this to set it up: its vma_ops, flags and
     * protection, or frames put in at once (vma_insert_frame).  mm->lock
     * is held.  0 or -errno (the mapping is then undone).  map_page is
     * not used for such a file. */
    int (*mmap)(struct file *f, struct vma *v);
    /* writev hands the whole vector to one write (/dev/fuse: one message). */
    bool message_writes;
};

struct inode {
    uint64_t ino;
    uint32_t mode;
    uint32_t uid, gid;
    uint32_t nlink;
    uint64_t size;
    uint64_t rdev;                  /* device number for S_IFCHR/S_IFBLK */
    int64_t atime, mtime, ctime;    /* seconds */
    uint32_t atime_ns, mtime_ns, ctime_ns;
    uint64_t blocks;                /* 512-byte units */
    int refs;
    struct super *sb;
    const struct inode_ops *iops;
    const struct file_ops *fops;
    struct mutex lock;
    void *priv;                     /* file system private data */
    struct deck_node sb_node;       /* super's inode list */
    struct wait_queue *pipe_wq;     /* FIFOs */
    void *pipe;
    struct inotify_mark *inotify;   /* watches on it (inotify.c, under its lock) */
};

struct super_ops {
    void (*evict)(struct inode *ino);   /* last reference dropped, nlink 0 */
    int (*sync)(struct super *sb);
    int (*statfs)(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                  uint64_t *ffree, uint32_t *bsize);
    /* Unmounted and nothing uses it any more: write everything out and
     * let go of the device.  The super itself is not freed. */
    void (*put_super)(struct super *sb);
    /* mount -o remount,ro / rw: a disk file system marks itself cleanly
     * unmounted (ro) or in use again (rw).  Optional; 0 or an error. */
    int (*remount)(struct super *sb, bool readonly);
    /* Options of its own for /proc/mounts, after "ro"/"rw" (",user_id=1000"). */
    void (*show_options)(struct super *sb, char *buf, size_t len);
    /* Its last mount is gone (lazy: detached, users may remain). */
    void (*umounted)(struct super *sb, bool lazy);
};

struct super {
    const char *type;
    uint64_t dev;
    struct inode *root;
    const struct super_ops *ops;
    void *priv;
    uint64_t next_ino;
    bool readonly;
    bool no_dcache;                 /* names come and go on their own: don't cache dentries */
    bool free_unused;               /* free inodes at their last reference, linked or not */
    bool exact_blocks;              /* inode->blocks is right even when 0 (no estimate from size) */
    bool fold_case;                 /* names match without regard to ASCII case (FAT) */
    bool no_owners;                 /* no owners kept (FAT): everyone gets the owner's bits */
    struct user_ns *user_ns;        /* mounted by a user namespace's root (tmpfs): its owner; NULL: the first */
    bool nodev;                     /* device nodes on it never open (mounted from a user namespace) */
    bool internal;                  /* never mounted (pipes, sockets, nameless files, nsfs): outside every hierarchy */
    bool remote_perms;              /* the file system decides who may (FUSE without default_permissions) */
    spinlock_t inodes_lock;
    struct deck inodes;
};

struct mount {
    struct dentry *mountpoint;      /* where it hangs in the parent tree */
    struct dentry *root;            /* root dentry of the mounted fs */
    struct super *sb;
    struct deck_node node;
    char source[64];
    bool bind;                      /* MS_BIND: another view of a mounted file system */
    struct dentry *src;             /* bind: the directory it shows, in the tree it was bound from */
    /* mount namespaces (vfs.c) */
    struct mnt_ns *ns;              /* the namespace it is in; NULL once detached */
    int id;                         /* /proc/PID/mountinfo's mount ID */
    uint32_t flags;                 /* MNT_RDONLY ...: this view's own flags */
    uint32_t lock_flags;            /* flags a less privileged namespace may not clear */
    bool locked;                    /* came from a more privileged namespace: not unmounted alone */
    uint8_t propagation;            /* MNT_PRIVATE, MNT_SHARED, MNT_SLAVE, MNT_UNBINDABLE */
    int group;                      /* shared: the peer group's number */
    bool pinned;                    /* its mount point was a /proc-style uncached dentry, kept for it */
};

/* A mount's own flags (the mount(2) MS_ values). */
#define MNT_RDONLY      0x0001
#define MNT_NOSUID      0x0002
#define MNT_NODEV       0x0004
#define MNT_NOEXEC      0x0008
#define MNT_NOSYMFOLLOW 0x0100
#define MNT_NOATIME     0x0400
#define MNT_NODIRATIME  0x0800
#define MNT_RELATIME    0x200000
#define MNT_STRICTATIME 0x1000000
#define MNT_FLAGS_MASK  (MNT_RDONLY | MNT_NOSUID | MNT_NODEV | MNT_NOEXEC | MNT_NOSYMFOLLOW | \
                         MNT_NOATIME | MNT_NODIRATIME | MNT_RELATIME | MNT_STRICTATIME)
enum { MNT_PRIVATE, MNT_SHARED, MNT_SLAVE, MNT_UNBINDABLE };

/* The mount a dentry is seen through (NULL for none). */
struct mount *vfs_mount_of(struct dentry *d);
/* Is the file system at d read-only, through its super or this mount? */
bool vfs_dentry_readonly(struct dentry *d);
/* Does d's mount carry this flag (MNT_NOSUID, MNT_NODEV, MNT_NOEXEC)? */
bool vfs_dentry_mnt_flag(struct dentry *d, uint32_t flag);

struct dentry {
    char name[NAME_MAX + 1];
    struct dentry *parent;          /* self for the global root */
    struct inode *inode;            /* NULL: negative (cached "not found") */
    struct deck children;
    struct deck_node sibling;
    struct mount *mounted;          /* a file system is mounted on this dentry */
    struct mount *mnt_root;         /* this dentry is the root of that mount */
    bool dead;                      /* its name was removed (unlink, rmdir, rename over) */
    uint64_t d_time;                /* monotonic ns when the name was last found good (revalidate) */
    int refs;
};

struct file {
    int refs;
    struct inode *inode;
    struct dentry *dentry;
    const struct file_ops *fops;
    uint32_t flags;                 /* O_* (access mode, append, nonblock) */
    uint64_t pos;
    struct mutex pos_lock;
    void *priv;
    struct epitem *ep_links;        /* epoll items watching this file (epmutex) */
};

/* Per-process state */
struct fs_ctx {
    int refs;
    spinlock_t lock;                /* guards root and cwd swaps */
    struct dentry *root, *cwd;
    uint32_t umask;
};

#define FD_MAX 1024
struct files {
    int refs;
    spinlock_t lock;
    int count;                      /* slots in fd[] */
    struct file **fd;
    uint64_t *cloexec;              /* bitmap */
};

/* ---- API ---- */

void vfs_init(void);
struct dentry *vfs_root(void);

/* inode lifetime */
struct inode *inode_new(struct super *sb, uint32_t mode);
struct inode *inode_get(struct inode *ino);
void inode_put(struct inode *ino);
void inode_touch(struct inode *ino, bool m, bool c);

/* dentries */
struct dentry *dget(struct dentry *d);
void dput(struct dentry *d);
struct dentry *d_alloc_transient(struct dentry *parent, const char *name, struct inode *ino);
/* Held (irqsave) while a dentry's name or parent changes, so that a
 * reader holding a reference to the dentry can look at both. */
extern spinlock_t dentry_name_lock;

/* path lookup */
#define LOOKUP_FOLLOW    1      /* follow a symlink in the last component */
#define LOOKUP_DIRECTORY 2      /* last component must be a directory */
#define LOOKUP_PARENT    4      /* stop at the parent, return the last name */
#define LOOKUP_NOPERM    8      /* the kernel's own lookup: no permission checks */
int vfs_lookup_at(struct dentry *start, const char *path, int flags,
                  struct dentry **out, char *last /* NAME_MAX+1, for PARENT */);
int vfs_lookup(const char *path, int flags, struct dentry **out);
/* Absolute path of d into buf; returns its length or -ERANGE. */
int vfs_path_of(struct dentry *d, char *buf, size_t len);

/* operations (kernel pointers) */
int vfs_open_at(struct dentry *base, const char *path, uint32_t flags, uint32_t mode,
                struct file **out);
int vfs_open(const char *path, uint32_t flags, uint32_t mode, struct file **out);
struct file *file_open_inode(struct inode *ino, struct dentry *d, uint32_t flags);
struct file *file_get(struct file *f);
void file_put(struct file *f);
int vfs_mkdir_at(struct dentry *base, const char *path, uint32_t mode);
int vfs_mknod_at(struct dentry *base, const char *path, uint32_t mode, uint64_t dev);
int vfs_mknod_exact(const char *path, uint32_t mode, uint64_t dev);
int vfs_unlink_at(struct dentry *base, const char *path, bool dir);
int vfs_unlink_exact(const char *path, const struct inode *only);
int vfs_symlink_at(struct dentry *base, const char *target, const char *path);
int vfs_link_at(struct dentry *obase, const char *opath, struct dentry *nbase,
                const char *npath, int flags);
int vfs_rename_at(struct dentry *obase, const char *opath, struct dentry *nbase,
                  const char *npath);
int64_t vfs_readlink_at(struct dentry *base, const char *path, char *buf, uint64_t len);
int vfs_truncate(struct inode *ino, uint64_t size);

/* ---- permissions (perm.c) ---- */

#define MAY_EXEC  1
#define MAY_WRITE 2
#define MAY_READ  4
/* Kernel-only open flag: opened to run it (exec), so execute permission
 * is checked rather than read.  Never taken from a program. */
#define O_KEXEC   0x40000000u

struct cred;
const struct cred *caller_cred(void);      /* NULL for the kernel's own work */
bool cred_in_group(const struct cred *c, uint32_t gid);
/* 0 or -EACCES: may c (the caller, for inode_permission) do mask to ino? */
int inode_permission_cred(const struct cred *c, struct inode *ino, int mask);
/* The mode-bit check alone (what inode_permission does without a hook). */
int generic_permission(const struct cred *c, struct inode *ino, int mask);
int inode_permission(struct inode *ino, int mask);
bool fs_capable(void);                      /* fsuid 0: root's file powers */
bool capable(void);                         /* euid 0: root's other powers */
bool owner_or_capable(struct inode *ino);   /* may change its mode, times... */
int may_delete(struct inode *dir, struct inode *victim);  /* write, search, sticky bit */
void vfs_fill_stat(struct inode *ino, struct linux_stat *st);
int vfs_mount(const char *source, const char *target, const char *fstype, uint32_t flags,
              const void *data);
int vfs_umount(const char *target, int flags);
int vfs_pivot_root(const char *new_root, const char *put_old);
/* Lazily unmount every mount of sb (a FUSE daemon that went away). */
void vfs_detach_super(struct super *sb);
/* Give dir a cached child name -> ino (FUSE readdirplus); takes over the
 * reference to ino.  Nothing happens when the name is cached already. */
void vfs_prime_child(struct dentry *dir, const char *name, struct inode *ino);
/* A file system that waits for someone else (FUSE) lets go of the tree's
 * lock while it waits: true when it was held (and is now released). */
bool vfs_ns_unlock_if_held(void);
void vfs_ns_relock(bool was_held);
/* stat: bring the attributes up to date (getattr) and fill st. */
int vfs_getattr(struct inode *ino, struct linux_stat *st);

/* Mount namespaces: each has its own tree of mounts (NULL stands for the
 * first one).  See vfs.c. */
struct mnt_ns;
struct user_ns;
struct mnt_ns *mntns_get(struct mnt_ns *ns);
void mntns_put(struct mnt_ns *ns);
/* A copy of old's tree owned by user; fs's root and working directory
 * move to the copy.  NULL with *err on failure. */
struct mnt_ns *mntns_copy(struct mnt_ns *old, struct user_ns *user, struct fs_ctx *fs, int *err);
uint64_t mntns_ino(struct mnt_ns *ns);
struct user_ns *mntns_user_ns(struct mnt_ns *ns);
/* setns: fs moves to the root of ns. */
int mntns_install(struct mnt_ns *ns, struct fs_ctx *fs);
/* Is fs's root not its namespace's root (a chroot)? */
bool fs_chrooted(struct fs_ctx *fs, struct mnt_ns *ns);

int64_t vfs_read(struct file *f, void *buf, uint64_t len, bool user);
int64_t vfs_write(struct file *f, const void *buf, uint64_t len, bool user);
int64_t vfs_pread(struct file *f, void *buf, uint64_t len, uint64_t off, bool user);
int64_t vfs_pwrite(struct file *f, const void *buf, uint64_t len, uint64_t off, bool user);
int64_t vfs_lseek(struct file *f, int64_t off, int whence);
/* getdents64: bytes, 0 at the end, -EINVAL if not even one entry fits. */
int64_t vfs_getdents(struct file *f, void *buf, uint64_t len, bool user);

/* Helpers for file systems: copy into a kernel or user buffer. */
int vfs_copy_out(void *dst, const void *src, uint64_t n, bool user);
int vfs_copy_in(void *dst, const void *src, uint64_t n, bool user);
/* Append one dirent64 to buf if it fits; returns bytes used or 0. */
size_t dirent_emit(void *buf, size_t space, uint64_t ino, int64_t next_off,
                   uint8_t type, const char *name);
uint8_t mode_to_dtype(uint32_t mode);

/* file systems */
struct fs_type {
    const char *name;
    int (*mount)(const char *source, const void *data, uint32_t flags, struct super **out);   /* flags: MS_* */
    bool needs_device;              /* backed by a block device ("nodev" otherwise) */
    bool subtypes;                  /* "name.sub" mounts it too (fuse.sshfs) */
    struct deck_node node;
};
void fs_register(struct fs_type *t);
void for_each_fs_type(void (*fn)(const struct fs_type *t, void *arg), void *arg);
/* "source mountpoint type options 0 0" lines, as in /proc/mounts.  Writes at
 * most len bytes and returns the full length (call again if larger). */
/* /proc/PID/mounts (info false) or mountinfo of namespace ns (NULL: the
 * first) as a process with that root sees it: the full length, of which
 * at most len bytes are written. */
size_t vfs_describe_mounts(struct mnt_ns *ns, struct dentry *root, bool info, char *buf, size_t len);
struct task;
struct mnt_ns *task_mntns_get(struct task *t);     /* mntns_put it */
/* sync(2): every mounted file system writes out what it holds. */
void vfs_sync_all(void);
struct super *super_new(const char *type);

/* fd tables */
struct files *files_new(void);
struct files *files_dup(struct files *f);
void files_put(struct files *f);
int fd_install(struct files *fs, struct file *f, int min_fd, bool cloexec);
struct file *fd_get(int fd);                /* new reference, or NULL */
int fd_close(struct files *fs, int fd);
int fd_replace(struct files *fs, int fd, const struct file_ops *expect, struct file *f);
int fd_dup(int oldfd, int newfd, int min, bool cloexec, bool exact);
void fd_set_cloexec(int fd, bool on);
bool fd_get_cloexec(int fd);
void files_close_on_exec(struct files *fs);

struct fs_ctx *fs_ctx_new(void);
struct fs_ctx *fs_ctx_dup(struct fs_ctx *c);
void fs_ctx_put(struct fs_ctx *c);
/* A reference to the root or working directory, safe against chdir. */
struct dentry *fs_ctx_dir(struct fs_ctx *c, bool root);
/* Replace it (takes over the reference to d). */
void fs_ctx_set_dir(struct fs_ctx *c, bool root, struct dentry *d);

/* character devices */
#define MKDEV(ma, mi) (((uint64_t)(ma) << 8) | (mi))
#define MAJOR(d) ((uint32_t)((d) >> 8))
#define MINOR(d) ((uint32_t)((d) & 0xFF))
int chrdev_register(uint32_t major, const char *name, const struct file_ops *fops);
int chrdev_unregister(uint32_t major, const struct file_ops *fops);
const struct file_ops *chrdev_fops(uint64_t rdev);
const char *chrdev_name(uint32_t major);    /* NULL if none */
/* Create /dev/<name> */
struct file *ramfs_memfd(const char *name, uint32_t flags);
const char *ramfs_memfd_name(struct inode *ino);  /* NULL unless a memfd */
/* memfd seals (fcntl F_ADD_SEALS / F_GET_SEALS) */
#define F_ADD_SEALS 1033
#define F_GET_SEALS 1034
#define F_SEAL_SEAL         0x0001
#define F_SEAL_SHRINK       0x0002
#define F_SEAL_GROW         0x0004
#define F_SEAL_WRITE        0x0008
#define F_SEAL_FUTURE_WRITE 0x0010
#define F_SEAL_ALL          0x001f
uint32_t ramfs_seals(struct inode *ino);           /* 0 unless a sealed memfd */
int64_t ramfs_seal_fcntl(struct file *f, int cmd, uint64_t arg);
int devfs_add(const char *name, uint32_t mode, uint64_t rdev);
int devfs_remove(const char *name, const struct inode *only);
/* The groups device nodes belong to (Ubuntu's numbers, rootfs/etc/group). */
#define GID_DISK  6
#define GID_TTY   5
#define GID_VIDEO 44
#define GID_INPUT 101
void devfs_set_owner(const char *name, uint32_t perm, uint32_t gid);
void devfs_init(void);

/* poll support */
struct poll_table {
    void (*add)(struct poll_table *pt, struct wait_queue *wq);
    void *priv;
};
static inline void poll_wait(struct poll_table *pt, struct wait_queue *wq)
{
    if (pt && wq) pt->add(pt, wq);
}

/* /proc, mounted at boot; also makes /dev/fd and /dev/std{in,out,err} */
void procfs_init(void);

/* ramfs and initramfs */
void ramfs_register(void);
int initramfs_unpack(const void *data, uint64_t len);

#endif
