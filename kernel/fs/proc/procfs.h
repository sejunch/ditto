/*
 * procfs.h: internals shared by the /proc files.
 *
 * /proc is generated, not stored.  Every name is looked up afresh (the
 * super sets no_dcache), every inode is freed with its last reference
 * (free_unused), and a file's text is produced once, when it is opened,
 * so one read() sequence sees one consistent snapshot.
 *
 * A node says what it stands for: a fixed entry of the tree (`/proc/meminfo`,
 * `/proc/sys/kernel/hostname`), a process or thread directory, one of the
 * files inside it, or an open file descriptor of some process.  Processes
 * are named by number only; a file whose process has exited reads as ESRCH.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_PROCFS_H
#define FS_PROCFS_H

#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>

/* A growing text buffer. */
struct sbuf {
    char *buf;
    size_t len, cap;
    bool oom;
};
void sb_printf(struct sbuf *s, const char *fmt, ...) __printf(2, 3);
void sb_put(struct sbuf *s, const void *data, size_t n);
void sb_pad_to(struct sbuf *s, size_t line_start, size_t col);
void sb_free(struct sbuf *s);

enum pnode_type {
    PN_FIXED = 1,       /* entry of the fixed tree, idx = index in proc_fixed[] */
    PN_PID_DIR,         /* /proc/<pid> (tid = pid) */
    PN_TID_DIR,         /* /proc/<pid>/task/<tid> */
    PN_PID_ENTRY,       /* a file, link or directory inside one of those; idx in proc_pid_entries[] */
    PN_FD_LINK,         /* .../fd/<fd> */
    PN_FDINFO,          /* .../fdinfo/<fd> */
    PN_NS_LINK,         /* .../ns/<name>, fd = enum ns_type */
    PN_DYN,             /* an entry added at run time (procdyn.h), idx in the dynamic table */
};

struct pid_ns;
struct pnode {
    enum pnode_type type;
    int idx;
    int pid, tid;       /* the process and the thread the node is about (kernel numbers) */
    bool in_task;       /* reached through task/<tid> (thread view) */
    int fd;
    struct pid_ns *ns;  /* the pid namespace this /proc shows: names and contents use its numbers */
};

/* What a generated file is about, while its text is being produced. */
struct pctx {
    const struct pnode *n;
    struct task *t;     /* the thread (a reference), NULL for fixed files */
    struct pid_ns *ns;  /* the namespace whose numbers the text uses */
};

typedef int (*proc_show_fn)(struct pctx *c, struct sbuf *s);
typedef int64_t (*proc_write_fn)(struct pctx *c, const char *buf, size_t len);

/* ---- the fixed tree (proc_sys.c) ---- */

enum fixed_kind { FK_DIR, FK_FILE, FK_LINK, FK_SELF, FK_THREAD_SELF };

struct proc_fixed_entry {
    const char *name;
    int parent;                 /* index of the directory holding it */
    enum fixed_kind kind;
    uint32_t perm;
    proc_show_fn show;
    proc_write_fn write;
    const char *link;           /* FK_LINK target */
};
extern const struct proc_fixed_entry proc_fixed[];
extern const int proc_fixed_count;

/* ---- per-process entries (proc_pid.c) ---- */

enum pid_kind { PK_FILE, PK_LINK, PK_FD_DIR, PK_FDINFO_DIR, PK_TASK_DIR, PK_NS_DIR };

enum pid_link { PL_NONE, PL_EXE, PL_CWD, PL_ROOT };

#define PE_PRIVATE   1      /* only the owner (or root) may open or follow it */
#define PE_PID_ONLY  2      /* not under task/<tid> */

struct proc_pid_entry {
    const char *name;
    enum pid_kind kind;
    uint32_t perm;
    int flags;
    proc_show_fn show;
    proc_write_fn write;
    enum pid_link link;
};
extern const struct proc_pid_entry proc_pid_entries[];
extern const int proc_pid_entry_count;

/* ---- helpers ---- */

/* The thread a node names, with a reference; NULL if it has gone (or, for a
 * task/<tid> node, if it is no longer in that process). */
struct task *pnode_task(const struct pnode *n);
/* References to a thread's resources (NULL if it has none any more). */
struct mm *proc_task_mm(struct task *t);            /* mm_put */
struct files *proc_task_files(struct task *t);      /* files_put */
struct fs_ctx *proc_task_fs(struct task *t);        /* fs_ctx_put */
struct tgroup *proc_task_group(struct task *t);     /* tgroup_put */
struct sighand *proc_task_sighand(struct task *t);  /* sighand_put */
void proc_task_name(struct task *t, char out[TASK_NAME_LEN]);
/* May the caller look inside this process (environ, fds, maps)? */
bool proc_may_inspect(struct task *t);
/* The file at fd, with a reference, or NULL. */
struct file *proc_task_fd(struct task *t, int fd, bool *cloexec);
/* Text a link to this file reads as: its path, "pipe:[ino]", ... */
void proc_describe_file(struct file *f, char *buf, size_t len);
/* Clock ticks (USER_HZ = 100) from scheduler ticks or nanoseconds. */
uint64_t proc_ticks_to_clock(uint64_t ticks);
uint64_t proc_ns_to_clock(uint64_t ns);

#define USER_HZ 100

#endif
