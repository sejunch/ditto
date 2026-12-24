/*
 * fuse_i.h: FUSE, file systems in user space: what the device (dev.c),
 * the file system (inode.c, dir.c, file.c) and the control file system
 * (control.c) share.
 *
 * A connection is one mounted FUSE file system and the daemon that serves
 * it through /dev/fuse.  Every operation becomes a request: the caller
 * queues it and sleeps, the daemon read()s it, answers with a write(),
 * and the caller wakes with the answer.  The caller's sleep can always
 * end: an ordinary signal is passed to the daemon (FUSE_INTERRUPT) and a
 * fatal one (SIGKILL, the process exiting) leaves the request to finish
 * without it; aborting the connection (closing /dev/fuse, unmounting,
 * or writing to /sys/fs/fuse/connections/N/abort) ends every request.
 * While it sleeps, the caller lets go of the directory tree's lock, so a
 * slow or stuck daemon holds up only the processes that use it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_FUSE_I_H
#define FS_FUSE_I_H

#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <uapi/linux/fuse.h>

#define FUSE_MAX_IO (128u * 1024)       /* the most one READ or WRITE moves */
#define FUSE_IHASH 256

enum { REQ_PENDING, REQ_SENT, REQ_DONE };

struct fuse_conn;

struct fuse_req {
    struct deck_node node;          /* pending or processing */
    struct deck_node intr_node;     /* interrupts, once interrupted */
    int refs;
    int state;
    struct fuse_in_header ih;
    void *in;                       /* the arguments after the header (owned) */
    uint32_t in_len;
    void *out;                      /* the answer after its header (owned) */
    uint32_t out_cap, out_len;
    int error;
    bool interrupted;               /* FUSE_INTERRUPT was asked for */
    bool intr_queued;
    bool background;                /* nobody waits: freed when answered */
    bool killable_only;             /* only a fatal signal ends the wait (page faults) */
    bool abandoned;                 /* its caller was killed after the daemon took it (fc->lock) */
    struct fuse_req *after;         /* background: queued once this one has ended (RELEASE after FLUSH) */
    struct wait_queue wq;
    struct fuse_conn *fc;
};

struct fuse_forget_link {
    struct deck_node node;
    struct fuse_forget_one one;
};

struct fuse_conn {
    int refs;
    int id;                         /* st_dev of the file system, its name in fusectl */
    spinlock_t lock;                /* the queues and the flags below */
    struct wait_queue readers;      /* the daemon in read() and poll() */
    struct wait_queue init_wq;      /* callers before INIT is answered */
    struct deck pending, processing, interrupts, forgets;
    uint32_t nforgets, forget_turn;
    bool connected;                 /* until aborted */
    bool initialized;               /* INIT answered */
    bool detached;                  /* lazily unmounted */
    int devs;                       /* /dev/fuse files attached (CLONE adds) */
    int open_files;                 /* files of the file system open */
    int waiting;                    /* requests someone waits for */
    uint64_t reqctr;
    /* what INIT settled */
    uint32_t minor, max_write, max_read, init_flags;
    bool no_open, no_opendir, no_flush, no_interrupt, no_lseek, no_fsync, no_fsyncdir;
    bool no_mknod, no_create, no_link, no_rename, readdirplus, auto_inval;
    /* mount options */
    uint32_t user_id, group_id, rootmode, blksize;  /* user_id, group_id: kernel ids */
    struct user_ns *user_ns;        /* the mounter's: ids to and from the daemon are in it (counted) */
    bool allow_other, allow_root, default_permissions;
    uint32_t max_background, congestion_threshold;
    struct super *sb;
    /* inodes by node id */
    spinlock_t ilock;
    struct fuse_inode *ihash[FUSE_IHASH];
    struct deck_node list_node;     /* every connection (control.c) */
};

struct fuse_inode {
    struct inode *vfs;
    struct fuse_conn *fc;
    uint64_t nodeid, generation;
    uint64_t nlookup;               /* LOOKUP answers for it not yet forgotten */
    uint64_t attr_expire;           /* monotonic ns: the attributes are good until */
    uint64_t entry_expire;          /* and the names that lead to it */
    uint64_t inval_time;            /* a directory: names under it found before this are stale */
    int64_t cache_mtime;            /* what the cached pages were read under */
    uint32_t cache_mtime_ns;
    uint64_t cache_size;
    struct deck pages;              /* its cached pages (file.c) */
    uint32_t npages;
    /* The handle FUSE_CREATE opened, for the open(2) that follows in the
     * task that made it (fc->lock) */
    bool stashed;
    int stash_tid;
    uint64_t stash_fh;
    uint32_t stash_open_flags, stash_flags;
    struct fuse_inode *hnext;
};

struct fuse_file {
    uint64_t fh;
    uint32_t open_flags;            /* FOPEN_* */
    uint32_t flags;                 /* O_* it was opened with */
    bool dir, released;
    struct fuse_conn *fc;
    uint64_t nodeid;
};

static inline struct fuse_inode *FI(struct inode *ino) { return ino->priv; }
static inline struct fuse_conn *FC(struct inode *ino) { return FI(ino)->fc; }

/* dev.c */
struct fuse_conn *fuse_conn_new(void);
void fuse_conn_get(struct fuse_conn *fc);
void fuse_conn_put(struct fuse_conn *fc);
void fuse_abort(struct fuse_conn *fc);
int fuse_dev_attach(int fd, struct fuse_conn *fc);    /* mount's fd= */
/* A request with in_len bytes of arguments (copied) and room for out_cap
 * bytes of answer.  fuse_send waits; it returns the answer's length or
 * -errno, and the answer is in req->out.  fuse_send_bg does not wait. */
struct fuse_req *fuse_req_new(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid,
                              const void *in, uint32_t in_len, uint32_t out_cap);
/* The same with the arguments in pieces (a struct and a name, say). */
struct fuse_req *fuse_req_new2(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid,
                               const void *a, uint32_t alen, const void *b, uint32_t blen,
                               const void *c, uint32_t clen, uint32_t out_cap);
int fuse_send(struct fuse_req *req);
void fuse_send_bg(struct fuse_req *req);
void fuse_req_put(struct fuse_req *req);
/* Send it and copy the answer (at most out_len bytes) out; the length or -errno. */
int fuse_simple(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid, const void *in, uint32_t in_len,
                void *out, uint32_t out_len);
void fuse_queue_forget(struct fuse_conn *fc, uint64_t nodeid, uint64_t nlookup);
void fuse_send_init(struct fuse_conn *fc);
extern spinlock_t fuse_conns_lock;
extern struct deck fuse_conns;

/* inode.c */
uint64_t fuse_expiry(uint64_t sec, uint32_t nsec);
struct inode *fuse_iget(struct fuse_conn *fc, uint64_t nodeid, uint64_t generation,
                        const struct fuse_attr *attr, uint64_t attr_valid_ns);
void fuse_apply_attr(struct inode *ino, const struct fuse_attr *attr, uint64_t attr_expire);
int fuse_refresh_attr(struct inode *ino, bool force);
struct fuse_inode *fuse_ilookup(struct fuse_conn *fc, uint64_t nodeid);  /* a reference to ->vfs */
int fuse_notify(struct fuse_conn *fc, int code, const void *buf, uint32_t len);
void fuse_register(void);
void fuse_dev_register(void);
/* A file of the file system was closed and its RELEASE answered. */
void fuse_file_gone(struct fuse_conn *fc);
bool fuse_allowed(struct fuse_conn *fc, const struct cred *c);

/* dir.c */
extern const struct inode_ops fuse_dir_iops, fuse_file_iops, fuse_link_iops;
extern const struct file_ops fuse_dir_fops;
uint32_t fuse_umask(void);

/* file.c */
extern const struct file_ops fuse_file_fops;
void fuse_cache_drop(struct fuse_inode *fi);
void fuse_cache_drop_conn(struct fuse_conn *fc);
int fuse_open_common(struct inode *ino, struct file *f, bool dir);
int fuse_release_common(struct inode *ino, struct file *f);
/* Keep a handle CREATE opened for the current task's open (one counted
 * in fc->open_files); fuse_drop_stash lets go of one nobody took. */
void fuse_stash_handle(struct fuse_inode *fi, uint64_t fh, uint32_t open_flags, uint32_t flags);
void fuse_drop_stash(struct fuse_inode *fi);

/* control.c */
void fusectl_register(void);

#endif
