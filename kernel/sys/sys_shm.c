/*
 * sys_shm.c: System V shared memory (shmget, shmat, shmdt, shmctl).
 *
 * X11's MIT-SHM extension, which GTK and Firefox use to hand pictures to
 * the X server, sends the server a segment id; both sides attach it.
 * Each segment is a memory file (as memfd_create makes) that the table
 * below holds one reference to; every attachment is an ordinary shared
 * mapping of that file, which holds another.  So the number of
 * attachments is the file's reference count less one, and it stays right
 * through fork, exit and execve without any bookkeeping here.
 *
 * IPC_RMID takes a segment's key away at once but keeps the segment,
 * still attachable by its id as on Linux, until its last attachment goes;
 * such segments are swept whenever one of these calls runs.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/nsproxy.h>
#include <kernel/vm.h>
#include <kernel/time.h>
#include <lib/string.h>
#include <lib/format.h>

#define IPC_PRIVATE 0
#define IPC_CREAT   01000
#define IPC_EXCL    02000
#define IPC_RMID    0
#define IPC_SET     1
#define IPC_STAT    2
#define IPC_INFO    3
#define SHM_LOCK    11
#define SHM_UNLOCK  12
#define SHM_STAT    13
#define SHM_INFO    14
#define SHM_STAT_ANY 15
#define SHM_RDONLY  010000
#define SHM_RND     020000
#define SHM_REMAP   040000
#define SHM_EXEC    0100000
#define SHM_DEST    01000
#define SHM_LOCKED  02000

#define SHMMNI 256
#define SHMMAX (1ull << 34)
#define SHMLBA PAGE_SIZE

struct seg {
    bool used, removed;
    int32_t key;
    uint16_t seq;
    uint32_t uid, gid, cuid, cgid;
    uint16_t mode;                  /* 0777 bits, plus SHM_LOCKED */
    uint64_t size;
    struct file *file;
    int64_t atime, dtime, ctime;
    int32_t cpid, lpid;
    struct ipc_ns *ns;              /* the IPC namespace it lives in: no other sees it */
};

static struct seg segs[SHMMNI];
static struct mutex shm_lock = MUTEX_INIT(shm_lock);

struct ipc64_perm {
    int32_t key;
    uint32_t uid, gid, cuid, cgid;
    uint16_t mode, pad1;
    uint16_t seq, pad2;
    uint64_t unused1, unused2;
};

struct shmid64_ds {
    struct ipc64_perm perm;
    uint64_t segsz;
    int64_t atime, dtime, ctime;
    int32_t cpid, lpid;
    uint64_t nattch;
    uint64_t unused4, unused5;
};

struct shminfo64 { uint64_t shmmax, shmmin, shmmni, shmseg, shmall, unused[4]; };
struct shm_info_k {
    int32_t used_ids, pad;
    uint64_t shm_tot, shm_rss, shm_swp, swap_attempts, swap_successes;
};

static int64_t now(void)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    return ts.sec;
}

static struct cred *cred(void) { return &current->group->cred; }

static uint64_t nattch(const struct seg *s)
{
    return (uint64_t)__atomic_load_n(&s->file->refs, __ATOMIC_RELAXED) - 1;
}

static int segid(const struct seg *s) { return s->seq * SHMMNI + (int)(s - segs); }

/* Drop removed segments nobody has attached any more.  shm_lock held. */
static void sweep(void)
{
    for (int i = 0; i < SHMMNI; i++) {
        struct seg *s = &segs[i];
        if (s->used && s->removed && nattch(s) == 0) {
            file_put(s->file);
            s->file = NULL;
            s->used = false;
        }
    }
}

static struct seg *lookup(int id)
{
    if (id < 0) return NULL;
    struct seg *s = &segs[id % SHMMNI];
    return s->used && s->seq == id / SHMMNI && s->ns == current_ipc_ns() ? s : NULL;
}

/* May the caller read (want 4) or read and write (6) the segment?
 * CAP_IPC_OWNER over the namespace's owner passes everything. */
static bool allowed(const struct seg *s, int want)
{
    struct cred *c = cred();
    if (ns_capable(s->ns->user_ns, CAP_IPC_OWNER)) return true;
    int bits;
    if (c->euid == s->uid || c->euid == s->cuid) bits = s->mode >> 6;
    else {
        bool in = c->egid == s->gid || c->egid == s->cgid;
        for (int i = 0; !in && i < c->ngroups; i++)
            in = c->groups[i] == s->gid || c->groups[i] == s->cgid;
        bits = in ? s->mode >> 3 : s->mode;
    }
    return (bits & want) == want;
}

static bool owner(const struct seg *s)
{
    struct cred *c = cred();
    return c->euid == s->uid || c->euid == s->cuid || ns_capable(s->ns->user_ns, CAP_SYS_ADMIN);
}

/* An IPC namespace is gone: so are its segments (attached ones stay
 * mapped, as their files hold the memory). */
void shm_ns_destroy(struct ipc_ns *ns)
{
    mutex_lock(&shm_lock);
    for (int i = 0; i < SHMMNI; i++) {
        struct seg *s = &segs[i];
        if (s->used && s->ns == ns) {
            file_put(s->file);
            s->file = NULL;
            s->used = false;
        }
    }
    mutex_unlock(&shm_lock);
}

int64_t sys_shmget(int32_t key, uint64_t size, int flg)
{
    mutex_lock(&shm_lock);
    sweep();
    int64_t r;
    struct seg *s = NULL;
    if (key != IPC_PRIVATE) {
        for (int i = 0; i < SHMMNI; i++)
            if (segs[i].used && !segs[i].removed && segs[i].key == key && segs[i].ns == current_ipc_ns()) {
                s = &segs[i];
                break;
            }
    }
    if (s) {
        if ((flg & IPC_CREAT) && (flg & IPC_EXCL)) { r = -EEXIST; goto out; }
        if (size > s->size) { r = -EINVAL; goto out; }
        int want = (flg & 0400 ? 4 : 0) | (flg & 0200 ? 2 : 0);
        if (want && !allowed(s, want)) { r = -EACCES; goto out; }
        r = segid(s);
        goto out;
    }
    if (key != IPC_PRIVATE && !(flg & IPC_CREAT)) { r = -ENOENT; goto out; }
    if (size < 1 || size > SHMMAX) { r = -EINVAL; goto out; }
    for (int i = 0; i < SHMMNI; i++)
        if (!segs[i].used) { s = &segs[i]; break; }
    if (!s) { r = -ENOSPC; goto out; }
    char name[24];
    snprintf(name, sizeof name, "SYSV%08x", (uint32_t)key);
    struct file *f = ramfs_memfd(name, 0);
    if (IS_ERR(f)) { r = PTR_ERR(f); goto out; }
    int e = vfs_truncate(f->inode, size);
    if (e < 0) { file_put(f); r = e; goto out; }
    struct cred *c = cred();
    uint16_t seq = (uint16_t)(s->seq + 1);
    if (seq == 0 || seq > 0x7fff) seq = 1;         /* ids stay positive */
    memset(s, 0, sizeof *s);
    s->used = true;
    s->key = key;
    s->seq = seq;
    s->uid = s->cuid = c->euid;
    s->gid = s->cgid = c->egid;
    s->mode = flg & 0777;
    s->size = size;
    s->file = f;
    s->ctime = now();
    s->cpid = task_pid(current);
    s->ns = current_ipc_ns();

    r = segid(s);
out:
    mutex_unlock(&shm_lock);
    return r;
}

int64_t sys_shmat(int id, uint64_t addr, int flg)
{
    if (addr) {
        if (flg & SHM_RND) addr &= ~(uint64_t)(SHMLBA - 1);
        else if (addr & (SHMLBA - 1)) return -EINVAL;
        if (!addr && (flg & SHM_REMAP)) return -EINVAL;
    } else if (flg & SHM_REMAP) {
        return -EINVAL;
    }
    mutex_lock(&shm_lock);
    sweep();
    struct seg *s = lookup(id);
    if (!s) { mutex_unlock(&shm_lock); return -EINVAL; }
    int want = (flg & SHM_RDONLY) ? 4 : 6;
    if (!allowed(s, want) || ((flg & SHM_EXEC) && !allowed(s, 1 | 4))) {
        mutex_unlock(&shm_lock);
        return -EACCES;
    }
    struct file *f = file_get(s->file);
    uint64_t len = (s->size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    mutex_unlock(&shm_lock);

    uint32_t prot = PROT_READ | ((flg & SHM_RDONLY) ? 0 : PROT_WRITE) | ((flg & SHM_EXEC) ? PROT_EXEC : 0);
    uint32_t mflags = MAP_SHARED;
    if (addr) mflags |= (flg & SHM_REMAP) ? MAP_FIXED : MAP_FIXED_NOREPLACE;
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    int64_t r = mm_map(mm, addr, len, prot, mflags, f, 0);
    mutex_unlock(&mm->lock);
    file_put(f);
    if (r == -EEXIST) r = -EINVAL;
    if (r >= 0) {
        mutex_lock(&shm_lock);
        s->atime = now();
        s->lpid = task_pid(current);
        mutex_unlock(&shm_lock);
    }
    return r;
}

int64_t sys_shmdt(uint64_t addr)
{
    if (addr & (PAGE_SIZE - 1)) return -EINVAL;
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    struct vma *v = vma_find(mm, addr);
    struct seg *s = NULL;
    if (v && v->file && v->start == addr) {
        mutex_lock(&shm_lock);
        for (int i = 0; i < SHMMNI; i++)
            if (segs[i].used && segs[i].file->inode == v->file->inode) { s = &segs[i]; break; }
        mutex_unlock(&shm_lock);
    }
    if (!s || v->pgoff != 0) { mutex_unlock(&mm->lock); return -EINVAL; }
    struct inode *ino = v->file->inode;
    uint64_t end = addr + ((s->size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1));
    /* Every piece of this segment's mapping from addr on (mprotect may
     * have split it), and nothing else in between. */
    for (uint64_t a = addr; a < end;) {
        struct vma *w = vma_find(mm, a);
        if (!w) {
            /* a hole: skip to the next mapping, if it is still in range */
            uint64_t next = end;
            struct deck_node *pos, *tmp;
            deck_for_each(pos, tmp, &mm->vmas) {
                struct vma *x = deck_entry(pos, struct vma, node);
                if (x->start > a) { next = x->start; break; }
            }
            a = next;
            continue;
        }
        uint64_t wend = w->end < end ? w->end : end;
        if (w->file && w->file->inode == ino && w->pgoff + (a - w->start) == a - addr)
            mm_unmap(mm, a, wend - a);
        a = wend;
    }
    mutex_unlock(&mm->lock);
    mutex_lock(&shm_lock);
    s->dtime = now();
    s->lpid = task_pid(current);
    sweep();
    mutex_unlock(&shm_lock);
    return 0;
}

static void stat_of(const struct seg *s, struct shmid64_ds *d)
{
    memset(d, 0, sizeof *d);
    d->perm.key = s->removed ? IPC_PRIVATE : s->key;
    struct user_ns *uns = current_user_ns();
    d->perm.uid = from_kuid_munged(uns, s->uid);
    d->perm.gid = from_kgid_munged(uns, s->gid);
    d->perm.cuid = from_kuid_munged(uns, s->cuid);
    d->perm.cgid = from_kgid_munged(uns, s->cgid);

    d->perm.mode = s->mode | (s->removed ? SHM_DEST : 0);
    d->perm.seq = s->seq;
    d->segsz = s->size;
    d->atime = s->atime;
    d->dtime = s->dtime;
    d->ctime = s->ctime;
    d->cpid = s->cpid;
    d->lpid = s->lpid;
    d->nattch = nattch(s);
}

int64_t sys_shmctl(int id, int cmd, void *ubuf)
{
    cmd &= ~0x100;                          /* IPC_64: the only layout here */
    int64_t r = 0;
    mutex_lock(&shm_lock);
    sweep();
    switch (cmd) {
    case IPC_INFO: {
        struct shminfo64 in = { .shmmax = SHMMAX, .shmmin = 1, .shmmni = SHMMNI, .shmseg = SHMMNI,
                                .shmall = SHMMAX / PAGE_SIZE };
        r = copy_to_user(ubuf, &in, sizeof in) ? -EFAULT : 0;
        if (!r) for (int i = 0; i < SHMMNI; i++) if (segs[i].used) r = i;
        break;
    }
    case SHM_INFO: {
        struct shm_info_k in = { 0 };
        int hi = 0;
        for (int i = 0; i < SHMMNI; i++)
            if (segs[i].used) {
                in.used_ids++;
                in.shm_tot += (segs[i].size + PAGE_SIZE - 1) / PAGE_SIZE;
                hi = i;
            }
        in.shm_rss = in.shm_tot;
        r = copy_to_user(ubuf, &in, sizeof in) ? -EFAULT : hi;
        break;
    }
    case SHM_STAT:
    case SHM_STAT_ANY:
    case IPC_STAT: {
        struct seg *s = cmd == IPC_STAT ? lookup(id)
                       : (id >= 0 && id < SHMMNI && segs[id].used && segs[id].ns == current_ipc_ns() ? &segs[id] : NULL);
        if (!s) { r = -EINVAL; break; }
        if (cmd != SHM_STAT_ANY && !allowed(s, 4)) { r = -EACCES; break; }
        struct shmid64_ds d;
        stat_of(s, &d);
        if (copy_to_user(ubuf, &d, sizeof d)) r = -EFAULT;
        else r = cmd == IPC_STAT ? 0 : segid(s);
        break;
    }
    case IPC_SET: {
        struct seg *s = lookup(id);
        if (!s) { r = -EINVAL; break; }
        if (!owner(s)) { r = -EPERM; break; }
        struct shmid64_ds d;
        if (copy_from_user(&d, ubuf, sizeof d)) { r = -EFAULT; break; }
        s->uid = d.perm.uid;
        s->gid = d.perm.gid;
        s->mode = (uint16_t)((s->mode & ~0777) | (d.perm.mode & 0777));
        s->ctime = now();
        break;
    }
    case IPC_RMID: {
        struct seg *s = lookup(id);
        if (!s) { r = -EINVAL; break; }
        if (!owner(s)) { r = -EPERM; break; }
        s->removed = true;
        sweep();
        break;
    }
    case SHM_LOCK:
    case SHM_UNLOCK: {
        struct seg *s = lookup(id);
        if (!s) { r = -EINVAL; break; }
        if (!owner(s)) { r = -EPERM; break; }
        /* nothing here is ever paged out; only the flag changes */
        s->mode = (uint16_t)(cmd == SHM_LOCK ? s->mode | SHM_LOCKED : s->mode & ~SHM_LOCKED);
        break;
    }
    default:
        r = -EINVAL;
    }
    mutex_unlock(&shm_lock);
    return r;
}
