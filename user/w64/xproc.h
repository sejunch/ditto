/*
 * xproc.h: Windows objects that more than one winrun process sees
 * (xproc.c): the shared object registry, the agent each process runs
 * for the others, and handles passed from one process to another.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_XPROC_H
#define W64_XPROC_H

#include "w64.h"

struct handle;

/* An object, described for another process.  Its fd, if it has one,
 * travels beside it (over exec, or with SCM_RIGHTS). */
struct xfer {
    uint32_t kind;          /* enum h_kind */
    uint32_t hflags;        /* the handle's HF_ flags */
    int64_t a, b, c;        /* by kind: see xp_export */
};

/* the registry's name spaces */
#define XS_CLS_OBJECT 1     /* events, mutexes, semaphores, file mappings: one name space, as on Windows */
#define XS_CLS_PIPE 2       /* named pipes, by their lower-case name */

#define XK_PIPE 100         /* the registry's kind for a named pipe's name */

/* An object in the registry.  Its state is here, in memory every winrun
 * process maps, so any of them can change it; read or change it only
 * between xs_lock and xs_unlock. */
struct xs_obj {
    uint32_t kind;          /* 0 for a free slot */
    uint32_t gen;           /* bumped each time the slot is reused */
    uint32_t name;          /* its name's entry + 1, or 0 */
    uint32_t pad;
    uint64_t users[4];      /* the processes (by registry slot) that hold it */
    int32_t v[4];           /* event: manual, signaled; semaphore: count, max;
                             * mutex: count, owner thread, owner process */
};

int xs_ready(void);                 /* attach to the registry, once: 1 if it can be used */
void xs_lock(void);
void xs_unlock(void);
struct xs_obj *xs_obj(int slot);
/* A new object, or with a name the existing one of that name and kind
 * (*existed = 1).  This process uses it from now on (xs_unuse to stop).
 * Returns its slot, -2 when the name belongs to another kind, -1 when the
 * registry can't take it. */
int xs_create(uint32_t kind, int cls, const WCHAR *name, int *existed, uint32_t *gen, const int32_t *init);
/* the object of that name (and kind, unless 0), now used by this process; -1 if none */
int xs_open(uint32_t kind, int cls, const WCHAR *name, uint32_t *gen);
/* the object of that name, without using it; -1 if none */
int xs_find(int cls, const WCHAR *name);
int xs_use(int slot, uint32_t gen);         /* 0, or -1 if the slot no longer holds that object */
void xs_unuse(int slot);
void xs_ring_locked(int slot);               /* wake the other processes that use it */
int xs_holders(int slot, pid_t *pids, int max);  /* the other processes that use it */
/* A child about to start: it uses these objects already, so they live
 * on if the parent closes its handles before the child looks. */
void xs_preregister(pid_t pid, const int *slots, const uint32_t *gens, int n);
void xs_set_poke(void (*fn)(void));          /* called when another process rings this one */

/* handles to and from other processes */
int xp_export(HANDLE h, struct xfer *x, int *fd);   /* 0 or a Windows error; *fd is the caller's to close */
HANDLE xp_import(const struct xfer *x, int fd, HANDLE at, int inherit);  /* takes fd; NULL on failure */

/* the agent: requests to another winrun process; 0 or a Windows error */
int xa_pull(pid_t pid, HANDLE h, int close_source, struct xfer *x, int *fd);
int xa_push(pid_t pid, const struct xfer *x, int fd, int inherit, HANDLE *out);
int xa_pipe(pid_t pid, const WCHAR *key, int *fd, uint32_t *hflags);
int xa_object(pid_t pid, int slot, uint32_t gen, struct xfer *x, int *fd);

/* handles a child inherits (proc.c) */
struct xp_inh {
    HANDLE h;
    struct xfer x;
    int fd;                 /* the parent's copy; dup'ed in the child */
};
int xp_inherit_prepare(const HANDLE *only, int nonly, struct xp_inh **out);
void xp_inherit_child(struct xp_inh *v, int n, char *buf, size_t cap);  /* after fork: WINRUN_HANDLES */
void xp_inherit_parent(pid_t pid, struct xp_inh *v, int n);  /* the child's registry uses */
void xp_inherit_free(struct xp_inh *v, int n);

/* at the start of winrun: the inherited handles, the agent */
void w64_xproc_init(void);
void w64_xproc_exit(void);

/* by module */
int w64_sync_export(struct handle *e, struct xfer *x);       /* sync.c */
struct wobj *w64_sync_import(const struct xfer *x);
int w64_mapping_export(void *obj, struct xfer *x, int *fd);  /* mem.c */
struct wobj *w64_mapping_import(const struct xfer *x, int fd);
int w64_mapping_by_slot(int slot, struct xfer *x, int *fd);
pid_t w64_proc_pid(void *obj);                               /* proc.c */
struct wobj *w64_proc_import(pid_t pid);
int w64_pipe_take(const WCHAR *key, int *fd, uint32_t *hflags);  /* file.c */
void w64_pipe_closed(HANDLE h);

#endif
