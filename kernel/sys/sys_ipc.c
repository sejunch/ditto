/*
 * sys_ipc.c: System V message queues (msgget, msgsnd, msgrcv, msgctl) and
 * semaphores (semget, semop, semtimedop, semctl).
 *
 * fakeroot, which makepkg and Debian's package builds run every package
 * step under, talks to its daemon through a message queue and guards the
 * daemon's table with a semaphore; Arch's fakeroot knows no other way.
 * The rules are Linux's:
 *
 *   - ids are seq * MNI + slot, so a removed object's id never comes back
 *     at once; IPC_PRIVATE always makes a new object, IPC_CREAT|IPC_EXCL
 *     fails on a key that is there
 *   - the mode's rwx bits are checked as for a file (owner or creator,
 *     group, others); root may do anything
 *   - msgsnd blocks while the queue's bytes would pass msg_qbytes, msgrcv
 *     while nothing matches (type 0: the first, > 0: the first of that
 *     type or, with MSG_EXCEPT, of another, < 0: the lowest type up to
 *     -type); a longer message than asked for is E2BIG unless MSG_NOERROR
 *   - semop applies all its operations or none, and waits until it can
 *   - a waiter wakes with EIDRM when its object is removed, and EINTR on a
 *     signal (these calls are never restarted, as on Linux)
 *   - SEM_UNDO: what a process changed with it is taken back when its last
 *     thread exits (sem_exit(), called from do_exit); SETVAL and SETALL
 *     forget the adjustments of the values they set
 *
 * One mutex guards everything; a waiter sleeps on its object's wait queue
 * until the object's generation (bumped on every change) moves on.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/nsproxy.h>
#include <kernel/time.h>
#include <kernel/wait.h>
#include <lib/string.h>

#define IPC_PRIVATE 0
#define IPC_CREAT   01000
#define IPC_EXCL    02000
#define IPC_NOWAIT  04000
#define IPC_RMID    0
#define IPC_SET     1
#define IPC_STAT    2
#define IPC_INFO    3

#define MSG_STAT     11
#define MSG_INFO     12
#define MSG_STAT_ANY 13
#define MSG_NOERROR  010000
#define MSG_EXCEPT   020000
#define MSG_COPY     040000

#define GETPID  11
#define GETVAL  12
#define GETALL  13
#define GETNCNT 14
#define GETZCNT 15
#define SETVAL  16
#define SETALL  17
#define SEM_STAT 18
#define SEM_INFO 19
#define SEM_STAT_ANY 20
#define SEM_UNDO 0x1000

#define MSGMNI 64
#define MSGMAX 8192
#define MSGMNB 16384
#define SEMMNI 128
#define SEMMSL 250
#define SEMOPM 500
#define SEMVMX 32767

struct ipc64_perm {
    int32_t key;
    uint32_t uid, gid, cuid, cgid;
    uint16_t mode, pad1;
    uint16_t seq, pad2;
    uint64_t unused1, unused2;
};

struct msqid64_ds {
    struct ipc64_perm perm;
    int64_t stime, rtime, ctime;
    uint64_t cbytes, qnum, qbytes;
    int32_t lspid, lrpid;
    uint64_t unused4, unused5;
};

struct semid64_ds {
    struct ipc64_perm perm;
    int64_t otime;
    uint64_t unused1;
    int64_t ctime;
    uint64_t unused2;
    uint64_t nsems;
    uint64_t unused3, unused4;
};

struct msginfo_k { int32_t msgpool, msgmap, msgmax, msgmnb, msgmni, msgssz, msgtql; uint16_t msgseg; };
struct seminfo_k { int32_t semmap, semmni, semmns, semmnu, semmsl, semopm, semume, semusz, semvmx, semaem; };
struct sembuf_k { uint16_t num; int16_t op; int16_t flg; };

/* What every object has: key, id, owner and mode. */
struct ipc_obj {
    bool used;
    int32_t key;
    uint16_t seq;
    uint32_t uid, gid, cuid, cgid;
    uint16_t mode;
    int64_t ctime;
    uint64_t gen;                   /* bumped on every change; waiters watch it */
    struct wait_queue wq;
    struct ipc_ns *ns;              /* the IPC namespace it lives in: no other sees it */
};

struct msg {
    struct msg *next;
    int64_t type;
    uint64_t len;
    char text[];
};

struct msq {
    struct ipc_obj o;
    struct msg *head, *tail;
    uint64_t cbytes, qnum, qbytes;
    int64_t stime, rtime;
    int32_t lspid, lrpid;
};

struct sem {
    int32_t val, pid;
    uint32_t ncnt, zcnt;            /* waiting for it to grow / reach zero */
};

struct semset {
    struct ipc_obj o;
    int nsems;
    struct sem *sems;
    int64_t otime;
};

/* A process's SEM_UNDO adjustments for one set. */
struct undo {
    struct undo *next;
    int tgid, id, nsems;
    int32_t adj[];
};

static struct msq msqs[MSGMNI];
static struct semset sets[SEMMNI];
static struct undo *undos;
static struct mutex ipc_lock = MUTEX_INIT(ipc_lock);
static bool ipc_ready;

static void ipc_init(void)
{
    if (ipc_ready) return;
    for (int i = 0; i < MSGMNI; i++) wait_queue_init(&msqs[i].o.wq);
    for (int i = 0; i < SEMMNI; i++) wait_queue_init(&sets[i].o.wq);
    ipc_ready = true;
}

static int64_t now(void)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    return ts.sec;
}

static struct cred *cred(void) { return &current->group->cred; }

/* May the caller read (4), write (2) or both (6)? */
static bool allowed(const struct ipc_obj *o, int want)
{
    struct cred *c = cred();
    if (ns_capable(o->ns->user_ns, CAP_IPC_OWNER)) return true;
    int bits;
    if (c->euid == o->uid || c->euid == o->cuid) bits = o->mode >> 6;
    else {
        bool in = c->egid == o->gid || c->egid == o->cgid;
        for (int i = 0; !in && i < c->ngroups; i++)
            in = c->groups[i] == o->gid || c->groups[i] == o->cgid;
        bits = in ? o->mode >> 3 : o->mode;
    }
    return (bits & want) == want;
}

static bool owner(const struct ipc_obj *o)
{
    struct cred *c = cred();
    return c->euid == o->uid || c->euid == o->cuid || ns_capable(o->ns->user_ns, CAP_SYS_ADMIN);
}

static void changed(struct ipc_obj *o)
{
    o->gen++;
    wake_up(&o->wq);
}

/* A new object in o, with the caller as its owner. */
static void obj_make(struct ipc_obj *o, int32_t key, int flg)
{
    struct cred *c = cred();
    uint16_t seq = (uint16_t)(o->seq + 1);
    if (seq == 0 || seq > 0x7fff) seq = 1;         /* ids stay positive */
    o->used = true;
    o->key = key;
    o->seq = seq;
    o->uid = o->cuid = c->euid;
    o->gid = o->cgid = c->egid;
    o->mode = (uint16_t)(flg & 0777);
    o->ctime = now();
    o->gen++;
    o->ns = current_ipc_ns();
}

static void perm_of(const struct ipc_obj *o, struct ipc64_perm *p)
{
    memset(p, 0, sizeof *p);
    p->key = o->key;
    struct user_ns *uns = current_user_ns();
    p->uid = from_kuid_munged(uns, o->uid);
    p->gid = from_kgid_munged(uns, o->gid);
    p->cuid = from_kuid_munged(uns, o->cuid);
    p->cgid = from_kgid_munged(uns, o->cgid);
    p->mode = o->mode;
    p->seq = o->seq;
}

static void perm_set(struct ipc_obj *o, const struct ipc64_perm *p)
{
    uint32_t u = make_kuid(current_user_ns(), p->uid), g = make_kgid(current_user_ns(), p->gid);
    if (u != INVALID_ID) o->uid = u;
    if (g != INVALID_ID) o->gid = g;
    o->mode = (uint16_t)((o->mode & ~0777) | (p->mode & 0777));
    o->ctime = now();
}

/* The wait itself: ipc_lock is dropped while sleeping and held again
 * after.  0 when something changed, -EINTR on a signal, -EAGAIN when the
 * time ran out (ticks == UINT64_MAX: no limit). */
static int obj_wait(struct ipc_obj *o, uint64_t *ticks)
{
    uint64_t gen = o->gen;
    int r = 0;
    mutex_unlock(&ipc_lock);
    if (*ticks == UINT64_MAX) {
        if (wait_event_interruptible(&o->wq, o->gen != gen)) r = -EINTR;
    } else {
        int64_t left = wait_event_timeout(&o->wq, o->gen != gen, *ticks);
        if (left < 0) r = -EINTR;
        else if (left == 0) r = -EAGAIN;
        else *ticks = (uint64_t)left;
    }
    mutex_lock(&ipc_lock);
    return r;
}

/* ---- message queues ---- */

static int msq_id(const struct msq *q) { return q->o.seq * MSGMNI + (int)(q - msqs); }

static struct msq *msq_lookup(int id)
{
    if (id < 0) return NULL;
    struct msq *q = &msqs[id % MSGMNI];
    return q->o.used && q->o.seq == id / MSGMNI && q->o.ns == current_ipc_ns() ? q : NULL;
}

static void msq_free(struct msq *q)
{
    for (struct msg *m = q->head, *n; m; m = n) {
        n = m->next;
        kfree(m);
    }
    q->head = q->tail = NULL;
    q->cbytes = q->qnum = 0;
    q->o.used = false;
    changed(&q->o);                 /* waiters see the id gone: EIDRM */
}

int64_t sys_msgget(int32_t key, int flg)
{
    mutex_lock(&ipc_lock);
    ipc_init();
    int64_t r;
    struct msq *q = NULL;
    if (key != IPC_PRIVATE)
        for (int i = 0; i < MSGMNI; i++)
            if (msqs[i].o.used && msqs[i].o.key == key && msqs[i].o.ns == current_ipc_ns()) { q = &msqs[i]; break; }
    if (q) {
        if ((flg & IPC_CREAT) && (flg & IPC_EXCL)) r = -EEXIST;
        else {
            int want = (flg & 0400 ? 4 : 0) | (flg & 0200 ? 2 : 0);
            r = want && !allowed(&q->o, want) ? -EACCES : msq_id(q);
        }
        goto out;
    }
    if (key != IPC_PRIVATE && !(flg & IPC_CREAT)) { r = -ENOENT; goto out; }
    for (int i = 0; i < MSGMNI; i++)
        if (!msqs[i].o.used) { q = &msqs[i]; break; }
    if (!q) { r = -ENOSPC; goto out; }
    obj_make(&q->o, key, flg);
    q->head = q->tail = NULL;
    q->cbytes = q->qnum = 0;
    q->qbytes = MSGMNB;
    q->stime = q->rtime = 0;
    q->lspid = q->lrpid = 0;
    r = msq_id(q);
out:
    mutex_unlock(&ipc_lock);
    return r;
}

int64_t sys_msgsnd(int id, const void *umsg, uint64_t size, int flg)
{
    if (size > MSGMAX || id < 0) return -EINVAL;
    struct msg *m = kmalloc(sizeof *m + size + 1);
    if (!m) return -ENOMEM;
    if (copy_from_user(&m->type, umsg, sizeof m->type) ||
        (size && copy_from_user(m->text, (const char *)umsg + sizeof(int64_t), size))) {
        kfree(m);
        return -EFAULT;
    }
    if (m->type < 1) { kfree(m); return -EINVAL; }
    m->len = size;
    m->next = NULL;
    uint64_t ticks = UINT64_MAX;
    mutex_lock(&ipc_lock);
    ipc_init();
    int64_t r;
    for (;;) {
        struct msq *q = msq_lookup(id);
        if (!q) { r = -EINVAL; break; }
        if (!allowed(&q->o, 2)) { r = -EACCES; break; }
        if (q->cbytes + size <= q->qbytes && q->qnum < q->qbytes) {
            if (q->tail) q->tail->next = m;
            else q->head = m;
            q->tail = m;
            q->cbytes += size;
            q->qnum++;
            q->stime = now();
            q->lspid = task_pid(current);
            changed(&q->o);
            m = NULL;
            r = 0;
            break;
        }
        if (flg & IPC_NOWAIT) { r = -EAGAIN; break; }
        uint16_t seq = q->o.seq;
        r = obj_wait(&q->o, &ticks);
        if (!q->o.used || q->o.seq != seq) { r = -EIDRM; break; }
        if (r) break;
    }
    mutex_unlock(&ipc_lock);
    kfree(m);
    return r;
}

/* The message msgrcv would take, and the one before it (or NULL). */
static struct msg *msg_pick(struct msq *q, int64_t type, int flg, struct msg **prev)
{
    struct msg *best = NULL, *bprev = NULL, *p = NULL;
    for (struct msg *m = q->head; m; p = m, m = m->next) {
        bool ok;
        if (type == 0) ok = true;
        else if (type > 0) ok = (flg & MSG_EXCEPT) ? m->type != type : m->type == type;
        else ok = m->type <= -type && (!best || m->type < best->type);
        if (ok) {
            best = m;
            bprev = p;
            if (type >= 0) break;
        }
    }
    *prev = bprev;
    return best;
}

int64_t sys_msgrcv(int id, void *umsg, uint64_t size, int64_t type, int flg)
{
    if ((int64_t)size < 0 || id < 0) return -EINVAL;
    if (flg & MSG_COPY) return -ENOSYS;             /* Linux without checkpoint/restore */
    uint64_t ticks = UINT64_MAX;
    struct msg *m = NULL;
    mutex_lock(&ipc_lock);
    ipc_init();
    int64_t r;
    for (;;) {
        struct msq *q = msq_lookup(id);
        if (!q) { r = -EINVAL; break; }
        if (!allowed(&q->o, 4)) { r = -EACCES; break; }
        struct msg *prev;
        m = msg_pick(q, type, flg, &prev);
        if (m) {
            if (m->len > size && !(flg & MSG_NOERROR)) { m = NULL; r = -E2BIG; break; }
            if (prev) prev->next = m->next;
            else q->head = m->next;
            if (q->tail == m) q->tail = prev;
            q->cbytes -= m->len;
            q->qnum--;
            q->rtime = now();
            q->lrpid = task_pid(current);
            changed(&q->o);
            r = 0;
            break;
        }
        if (flg & IPC_NOWAIT) { r = -ENOMSG; break; }
        uint16_t seq = q->o.seq;
        r = obj_wait(&q->o, &ticks);
        if (!q->o.used || q->o.seq != seq) { r = -EIDRM; break; }
        if (r) break;
    }
    mutex_unlock(&ipc_lock);
    if (!m) return r;
    uint64_t n = m->len < size ? m->len : size;
    if (copy_to_user(umsg, &m->type, sizeof m->type) ||
        (n && copy_to_user((char *)umsg + sizeof(int64_t), m->text, n)))
        r = -EFAULT;
    else
        r = (int64_t)n;
    kfree(m);
    return r;
}

int64_t sys_msgctl(int id, int cmd, void *ubuf)
{
    cmd &= ~0x100;                          /* IPC_64: the only layout here */
    int64_t r = 0;
    mutex_lock(&ipc_lock);
    ipc_init();
    switch (cmd) {
    case IPC_INFO:
    case MSG_INFO: {
        struct msginfo_k in = { .msgpool = MSGMNI * MSGMNB / 1024, .msgmap = MSGMNB, .msgmax = MSGMAX,
                                .msgmnb = MSGMNB, .msgmni = MSGMNI, .msgssz = 16, .msgtql = MSGMNB,
                                .msgseg = 0xffff };
        int hi = 0;
        if (cmd == MSG_INFO) {
            in.msgpool = in.msgmap = in.msgtql = 0;
            for (int i = 0; i < MSGMNI; i++)
                if (msqs[i].o.used) {
                    in.msgpool++;
                    in.msgmap += (int32_t)msqs[i].qnum;
                    in.msgtql += (int32_t)msqs[i].cbytes;
                }
        }
        for (int i = 0; i < MSGMNI; i++) if (msqs[i].o.used) hi = i;
        r = copy_to_user(ubuf, &in, sizeof in) ? -EFAULT : hi;
        break;
    }
    case MSG_STAT:
    case MSG_STAT_ANY:
    case IPC_STAT: {
        struct msq *q = cmd == IPC_STAT ? msq_lookup(id)
                      : (id >= 0 && id < MSGMNI && msqs[id].o.used && msqs[id].o.ns == current_ipc_ns() ? &msqs[id] : NULL);
        if (!q) { r = -EINVAL; break; }
        if (cmd != MSG_STAT_ANY && !allowed(&q->o, 4)) { r = -EACCES; break; }
        struct msqid64_ds d;
        memset(&d, 0, sizeof d);
        perm_of(&q->o, &d.perm);
        d.stime = q->stime;
        d.rtime = q->rtime;
        d.ctime = q->o.ctime;
        d.cbytes = q->cbytes;
        d.qnum = q->qnum;
        d.qbytes = q->qbytes;
        d.lspid = q->lspid;
        d.lrpid = q->lrpid;
        if (copy_to_user(ubuf, &d, sizeof d)) r = -EFAULT;
        else r = cmd == IPC_STAT ? 0 : msq_id(q);
        break;
    }
    case IPC_SET: {
        struct msq *q = msq_lookup(id);
        if (!q) { r = -EINVAL; break; }
        if (!owner(&q->o)) { r = -EPERM; break; }
        struct msqid64_ds d;
        if (copy_from_user(&d, ubuf, sizeof d)) { r = -EFAULT; break; }
        if (d.qbytes > MSGMNB && !ns_capable(q->o.ns->user_ns, CAP_SYS_RESOURCE)) { r = -EPERM; break; }
        perm_set(&q->o, &d.perm);
        q->qbytes = d.qbytes;
        changed(&q->o);                     /* more room, perhaps */
        break;
    }
    case IPC_RMID: {
        struct msq *q = msq_lookup(id);
        if (!q) { r = -EINVAL; break; }
        if (!owner(&q->o)) { r = -EPERM; break; }
        msq_free(q);
        break;
    }
    default:
        r = -EINVAL;
    }
    mutex_unlock(&ipc_lock);
    return r;
}

/* ---- semaphores ---- */

static int set_id(const struct semset *s) { return s->o.seq * SEMMNI + (int)(s - sets); }

static struct semset *set_lookup(int id)
{
    if (id < 0) return NULL;
    struct semset *s = &sets[id % SEMMNI];
    return s->o.used && s->o.seq == id / SEMMNI && s->o.ns == current_ipc_ns() ? s : NULL;
}

/* Forget the adjustments for a set (num < 0: all its values). */
static void undo_forget(int id, int num)
{
    for (struct undo **pp = &undos; *pp;) {
        struct undo *u = *pp;
        if (u->id == id && num < 0) {
            *pp = u->next;
            kfree(u);
            continue;
        }
        if (u->id == id && num < u->nsems) u->adj[num] = 0;
        pp = &u->next;
    }
}

static struct undo *undo_of(int tgid, int id, int nsems)
{
    for (struct undo *u = undos; u; u = u->next)
        if (u->tgid == tgid && u->id == id) return u;
    struct undo *u = kzalloc(sizeof *u + (size_t)nsems * sizeof(int32_t));
    if (!u) return NULL;
    u->tgid = tgid;
    u->id = id;
    u->nsems = nsems;
    u->next = undos;
    undos = u;
    return u;
}

static void set_free(struct semset *s)
{
    undo_forget(set_id(s), -1);
    kfree(s->sems);
    s->sems = NULL;
    s->nsems = 0;
    s->o.used = false;
    changed(&s->o);
}

int64_t sys_semget(int32_t key, int nsems, int flg)
{
    if (nsems < 0 || nsems > SEMMSL) return -EINVAL;
    mutex_lock(&ipc_lock);
    ipc_init();
    int64_t r;
    struct semset *s = NULL;
    if (key != IPC_PRIVATE)
        for (int i = 0; i < SEMMNI; i++)
            if (sets[i].o.used && sets[i].o.key == key && sets[i].o.ns == current_ipc_ns()) { s = &sets[i]; break; }
    if (s) {
        if ((flg & IPC_CREAT) && (flg & IPC_EXCL)) r = -EEXIST;
        else if (nsems > s->nsems) r = -EINVAL;
        else {
            int want = (flg & 0400 ? 4 : 0) | (flg & 0200 ? 2 : 0);
            r = want && !allowed(&s->o, want) ? -EACCES : set_id(s);
        }
        goto out;
    }
    if (key != IPC_PRIVATE && !(flg & IPC_CREAT)) { r = -ENOENT; goto out; }
    if (nsems < 1) { r = -EINVAL; goto out; }
    for (int i = 0; i < SEMMNI; i++)
        if (!sets[i].o.used) { s = &sets[i]; break; }
    if (!s) { r = -ENOSPC; goto out; }
    struct sem *v = kzalloc((size_t)nsems * sizeof *v);
    if (!v) { r = -ENOMEM; goto out; }
    obj_make(&s->o, key, flg);
    s->sems = v;
    s->nsems = nsems;
    s->otime = 0;
    r = set_id(s);
out:
    mutex_unlock(&ipc_lock);
    return r;
}

/* Try the operations; 0 when done, 1 when op[*block] must wait, or an error. */
static int sem_try(struct semset *s, const struct sembuf_k *ops, int n, int *block)
{
    int32_t vals[SEMMSL];
    for (int i = 0; i < s->nsems; i++) vals[i] = s->sems[i].val;
    for (int i = 0; i < n; i++) {
        int32_t v = vals[ops[i].num] + ops[i].op;
        if (ops[i].op == 0 ? vals[ops[i].num] != 0 : v < 0) {
            *block = i;
            return (ops[i].flg & IPC_NOWAIT) ? -EAGAIN : 1;
        }
        if (v > SEMVMX) return -ERANGE;
        vals[ops[i].num] = v;
    }
    int pid = task_pid(current), id = set_id(s);
    for (int i = 0; i < n; i++) {
        if (!(ops[i].flg & SEM_UNDO) || !ops[i].op) continue;
        struct undo *u = undo_of(pid, id, s->nsems);
        if (!u) return -ENOMEM;
        int32_t a = u->adj[ops[i].num] - ops[i].op;
        if (a < -SEMVMX - 1 || a > SEMVMX) return -ERANGE;
    }
    for (int i = 0; i < n; i++) {
        if ((ops[i].flg & SEM_UNDO) && ops[i].op) undo_of(pid, id, s->nsems)->adj[ops[i].num] -= ops[i].op;
        s->sems[ops[i].num].pid = pid;
    }
    for (int i = 0; i < s->nsems; i++) s->sems[i].val = vals[i];
    s->otime = now();
    changed(&s->o);
    return 0;
}

static int64_t semop_common(int id, const struct sembuf_k *uops, uint64_t nops, uint64_t ticks)
{
    if (id < 0 || nops < 1) return -EINVAL;
    if (nops > SEMOPM) return -E2BIG;
    struct sembuf_k *ops = kmalloc(nops * sizeof *ops);
    if (!ops) return -ENOMEM;
    if (copy_from_user(ops, uops, nops * sizeof *ops)) { kfree(ops); return -EFAULT; }
    bool alter = false;
    for (uint64_t i = 0; i < nops; i++) alter |= ops[i].op != 0;
    mutex_lock(&ipc_lock);
    ipc_init();
    int64_t r;
    for (;;) {
        struct semset *s = set_lookup(id);
        if (!s) { r = -EINVAL; break; }
        bool bad = false;
        for (uint64_t i = 0; i < nops; i++) bad |= ops[i].num >= s->nsems;
        if (bad) { r = -EFBIG; break; }
        if (!allowed(&s->o, alter ? 2 : 4)) { r = -EACCES; break; }
        int block = 0;
        r = sem_try(s, ops, (int)nops, &block);
        if (r <= 0) break;
        struct sem *w = &s->sems[ops[block].num];
        bool zero = ops[block].op == 0;
        if (zero) w->zcnt++;
        else w->ncnt++;
        uint16_t seq = s->o.seq;
        r = obj_wait(&s->o, &ticks);
        if (!s->o.used || s->o.seq != seq) { r = -EIDRM; break; }
        if (zero) w->zcnt--;
        else w->ncnt--;
        if (r) break;
    }
    mutex_unlock(&ipc_lock);
    kfree(ops);
    return r;
}

int64_t sys_semop(int id, const void *ops, uint64_t nops)
{
    return semop_common(id, ops, nops, UINT64_MAX);
}

int64_t sys_semtimedop(int id, const void *ops, uint64_t nops, const struct timespec_k *uts)
{
    uint64_t ticks = UINT64_MAX;
    if (uts) {
        struct timespec_k ts;
        if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= (int64_t)NSEC_PER_SEC) return -EINVAL;
        uint64_t ns = (uint64_t)ts.sec * NSEC_PER_SEC + (uint64_t)ts.nsec;
        ticks = (ns * HZ + NSEC_PER_SEC - 1) / NSEC_PER_SEC;
    }
    return semop_common(id, ops, nops, ticks);
}

int64_t sys_semctl(int id, int num, int cmd, uint64_t arg)
{
    cmd &= ~0x100;
    int64_t r = 0;
    void *ubuf = (void *)arg;
    mutex_lock(&ipc_lock);
    ipc_init();
    if (cmd == IPC_INFO || cmd == SEM_INFO) {
        struct seminfo_k in = { .semmap = SEMMNI * SEMMSL, .semmni = SEMMNI, .semmns = SEMMNI * SEMMSL,
                                .semmnu = SEMMNI * SEMMSL, .semmsl = SEMMSL, .semopm = SEMOPM,
                                .semume = SEMOPM, .semusz = 20, .semvmx = SEMVMX, .semaem = SEMVMX };
        int hi = 0;
        if (cmd == SEM_INFO) {
            in.semusz = in.semaem = 0;
            for (int i = 0; i < SEMMNI; i++)
                if (sets[i].o.used) { in.semusz++; in.semaem += sets[i].nsems; }
        }
        for (int i = 0; i < SEMMNI; i++) if (sets[i].o.used) hi = i;
        r = copy_to_user(ubuf, &in, sizeof in) ? -EFAULT : hi;
        goto out;
    }
    struct semset *s = (cmd == SEM_STAT || cmd == SEM_STAT_ANY)
                     ? (id >= 0 && id < SEMMNI && sets[id].o.used && sets[id].o.ns == current_ipc_ns() ? &sets[id] : NULL)

                     : set_lookup(id);
    if (!s) { r = -EINVAL; goto out; }
    switch (cmd) {
    case IPC_STAT:
    case SEM_STAT:
    case SEM_STAT_ANY: {
        if (cmd != SEM_STAT_ANY && !allowed(&s->o, 4)) { r = -EACCES; break; }
        struct semid64_ds d;
        memset(&d, 0, sizeof d);
        perm_of(&s->o, &d.perm);
        d.otime = s->otime;
        d.ctime = s->o.ctime;
        d.nsems = (uint64_t)s->nsems;
        if (copy_to_user(ubuf, &d, sizeof d)) r = -EFAULT;
        else r = cmd == IPC_STAT ? 0 : set_id(s);
        break;
    }
    case IPC_SET: {
        if (!owner(&s->o)) { r = -EPERM; break; }
        struct semid64_ds d;
        if (copy_from_user(&d, ubuf, sizeof d)) { r = -EFAULT; break; }
        perm_set(&s->o, &d.perm);
        break;
    }
    case IPC_RMID:
        if (!owner(&s->o)) { r = -EPERM; break; }
        set_free(s);
        break;
    case GETVAL:
    case GETPID:
    case GETNCNT:
    case GETZCNT:
        if (num < 0 || num >= s->nsems) { r = -EINVAL; break; }
        if (!allowed(&s->o, 4)) { r = -EACCES; break; }
        r = cmd == GETVAL ? s->sems[num].val : cmd == GETPID ? s->sems[num].pid
          : cmd == GETNCNT ? (int64_t)s->sems[num].ncnt : (int64_t)s->sems[num].zcnt;
        break;
    case GETALL: {
        if (!allowed(&s->o, 4)) { r = -EACCES; break; }
        uint16_t v[SEMMSL];
        for (int i = 0; i < s->nsems; i++) v[i] = (uint16_t)s->sems[i].val;
        if (copy_to_user(ubuf, v, (size_t)s->nsems * sizeof v[0])) r = -EFAULT;
        break;
    }
    case SETVAL: {
        int32_t v = (int32_t)arg;           /* union semun's int, by value */
        if (num < 0 || num >= s->nsems || v < 0 || v > SEMVMX) { r = num < 0 || num >= s->nsems ? -EINVAL : -ERANGE; break; }
        if (!allowed(&s->o, 2)) { r = -EACCES; break; }
        s->sems[num].val = v;
        s->sems[num].pid = task_pid(current);
        undo_forget(set_id(s), num);
        s->o.ctime = now();
        changed(&s->o);
        break;
    }
    case SETALL: {
        if (!allowed(&s->o, 2)) { r = -EACCES; break; }
        uint16_t v[SEMMSL];
        if (copy_from_user(v, ubuf, (size_t)s->nsems * sizeof v[0])) { r = -EFAULT; break; }
        bool bad = false;
        for (int i = 0; i < s->nsems; i++) bad |= v[i] > SEMVMX;
        if (bad) { r = -ERANGE; break; }
        for (int i = 0; i < s->nsems; i++) {
            s->sems[i].val = v[i];
            s->sems[i].pid = task_pid(current);
        }
        undo_forget(set_id(s), -1);
        s->o.ctime = now();
        changed(&s->o);
        break;
    }
    default:
        r = -EINVAL;
    }
out:
    mutex_unlock(&ipc_lock);
    return r;
}

/* A process is ending (its last thread exits): take back what it did
 * with SEM_UNDO, as far as the values allow. */
void sem_exit(int tgid)
{
    if (!__atomic_load_n(&undos, __ATOMIC_RELAXED)) return;
    mutex_lock(&ipc_lock);
    for (struct undo **pp = &undos; *pp;) {
        struct undo *u = *pp;
        if (u->tgid != tgid) { pp = &u->next; continue; }
        *pp = u->next;
        struct semset *s = set_lookup(u->id);
        if (s) {
            bool any = false;
            for (int i = 0; i < u->nsems && i < s->nsems; i++) {
                if (!u->adj[i]) continue;
                int32_t v = s->sems[i].val + u->adj[i];
                s->sems[i].val = v < 0 ? 0 : v > SEMVMX ? SEMVMX : v;
                s->sems[i].pid = tgid;
                any = true;
            }
            if (any) changed(&s->o);
        }
        kfree(u);
    }
    mutex_unlock(&ipc_lock);
}

void shm_ns_destroy(struct ipc_ns *ns);

/* An IPC namespace is gone (its last process left it): its queues,
 * semaphores and shared memory go with it, as on Linux. */
void ipc_ns_destroy(struct ipc_ns *ns)
{
    mutex_lock(&ipc_lock);
    if (ipc_ready) {
        for (int i = 0; i < MSGMNI; i++) if (msqs[i].o.used && msqs[i].o.ns == ns) msq_free(&msqs[i]);
        for (int i = 0; i < SEMMNI; i++) if (sets[i].o.used && sets[i].o.ns == ns) set_free(&sets[i]);
    }
    mutex_unlock(&ipc_lock);
    shm_ns_destroy(ns);
}
