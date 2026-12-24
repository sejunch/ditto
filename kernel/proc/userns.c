/*
 * userns.c: user namespaces, id maps and capabilities.
 *
 * Linux's model, which sandboxes depend on to the letter:
 *
 *   - Credentials hold kernel ids.  A namespace's uid_map and gid_map say
 *     which of its ids stand for which kernel ids; each is written once,
 *     by a process with CAP_SYS_ADMIN in the namespace, and checked like
 *     Linux's map_write: at most 340 lines, no overlapping ranges, every
 *     range mapped in the parent namespace, and either the one line
 *     "id own-euid 1" (gid: own egid, and only after setgroups is
 *     "deny") written by the namespace's owner, or CAP_SETUID/CAP_SETGID
 *     in the parent for both the writer and the target.
 *   - Creating a namespace makes its creator's effective ids its owner
 *     and gives the creator every capability inside it, and none outside.
 *     A capability holds in the credentials' own namespace and the ones
 *     below it; the owner of a namespace, seen from the parent, holds all.
 *   - Capability sets change across execve and set*id exactly as
 *     Linux's commoncap.c (no file capabilities: Ditto has no xattrs for
 *     them), and the kernel's checks (file access, mount, setuid ...) ask
 *     for the one capability Linux asks for.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/userns.h>
#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/vfs.h>
#include <lib/format.h>
#include <lib/string.h>

static struct id_extent init_extent = { 0, 0, 0xffffffffu };

struct user_ns init_user_ns = {
    .refs = 1,
    .level = 0,
    .uid_map = { 1, &init_extent },
    .gid_map = { 1, &init_extent },
    .owner_had_setfcap = true,
    .ino = 0xEFFFFFFDu,             /* PROC_USER_INIT_INO */
};

static int nr_userns;               /* namespaces besides the first */
#define USERNS_MAX 8192             /* user.max_user_namespaces, roughly */

static struct user_ns *cred_ns(const struct cred *c)
{
    return c && c->user_ns ? c->user_ns : &init_user_ns;
}

struct user_ns *userns_get(struct user_ns *ns)
{
    if (ns && ns != &init_user_ns) __atomic_add_fetch(&ns->refs, 1, __ATOMIC_RELAXED);
    return ns;
}

void userns_put(struct user_ns *ns)
{
    while (ns && ns != &init_user_ns && __atomic_sub_fetch(&ns->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        struct user_ns *parent = ns->parent;
        kfree(ns->uid_map.e);
        kfree(ns->gid_map.e);
        kfree(ns);
        nr_userns--;
        ns = parent;
    }
}

struct user_ns *current_user_ns(void)
{
    return cred_ns(caller_cred());
}

bool userns_is_below(struct user_ns *ns, struct user_ns *anc)
{
    for (; ns; ns = ns->parent) if (ns == anc) return true;
    return false;
}

/* ---- ids ---- */

static uint32_t map_down(const struct id_map *m, uint32_t id)
{
    for (int i = 0; i < m->n; i++) {
        const struct id_extent *e = &m->e[i];
        if (id >= e->first && id - e->first < e->count) return e->lower + (id - e->first);
    }
    return INVALID_ID;
}

/* A whole range [id, id+count) within one range of the map, or INVALID_ID. */
static uint32_t map_range_down(const struct id_map *m, uint32_t id, uint32_t count)
{
    for (int i = 0; i < m->n; i++) {
        const struct id_extent *e = &m->e[i];
        if (id >= e->first && id - e->first < e->count && (uint64_t)(id - e->first) + count <= e->count)
            return e->lower + (id - e->first);
    }
    return INVALID_ID;
}

static uint32_t map_up(const struct id_map *m, uint32_t k)
{
    for (int i = 0; i < m->n; i++) {
        const struct id_extent *e = &m->e[i];
        if (k >= e->lower && k - e->lower < e->count) return e->first + (k - e->lower);
    }
    return INVALID_ID;
}

uint32_t make_kuid(struct user_ns *ns, uint32_t uid)
{
    if (uid == INVALID_ID) return INVALID_ID;
    return ns == &init_user_ns ? uid : map_down(&ns->uid_map, uid);
}

uint32_t make_kgid(struct user_ns *ns, uint32_t gid)
{
    if (gid == INVALID_ID) return INVALID_ID;
    return ns == &init_user_ns ? gid : map_down(&ns->gid_map, gid);
}

uint32_t from_kuid(struct user_ns *ns, uint32_t k)
{
    return ns == &init_user_ns ? k : map_up(&ns->uid_map, k);
}

uint32_t from_kgid(struct user_ns *ns, uint32_t k)
{
    return ns == &init_user_ns ? k : map_up(&ns->gid_map, k);
}

uint32_t from_kuid_munged(struct user_ns *ns, uint32_t k)
{
    uint32_t u = from_kuid(ns, k);
    return u == INVALID_ID ? OVERFLOW_ID : u;
}

uint32_t from_kgid_munged(struct user_ns *ns, uint32_t k)
{
    uint32_t g = from_kgid(ns, k);
    return g == INVALID_ID ? OVERFLOW_ID : g;
}

/* ---- capabilities ---- */

bool cred_ns_capable(const struct cred *c, struct user_ns *ns, int cap)
{
    if (!c) return true;                            /* the kernel's own work */
    if (cap < 0 || cap > CAP_LAST_CAP) return false;
    struct user_ns *mine = cred_ns(c);
    for (;;) {
        if (ns == mine) return (c->cap_effective & CAP_BIT(cap)) != 0;
        /* A namespace that is not below ours: nothing. */
        if (ns->level <= mine->level) return false;
        /* The owner of a child namespace holds everything in it. */
        if (ns->parent == mine && ns->owner == c->euid) return true;
        ns = ns->parent;
    }
}

bool ns_capable(struct user_ns *ns, int cap)
{
    return cred_ns_capable(caller_cred(), ns, cap);
}

bool capable_cap(int cap)
{
    return ns_capable(&init_user_ns, cap);
}

bool capable_wrt_inode(const struct cred *c, struct inode *ino, int cap)
{
    if (!c) return true;
    struct user_ns *ns = cred_ns(c);
    return cred_ns_capable(c, ns, cap) && kuid_has_mapping(ns, ino->uid) && kgid_has_mapping(ns, ino->gid);
}

void cred_init_root(struct cred *c)
{
    c->cap_inheritable = 0;
    c->cap_permitted = c->cap_effective = c->cap_bset = CAP_FULL_SET;
    c->cap_ambient = 0;
    c->securebits = 0;
}

static uint32_t root_kuid(const struct cred *c)
{
    return make_kuid(cred_ns(c), 0);
}

void cred_fixup_setuid(const struct cred *old, struct cred *nw)
{
    if (old->securebits & SECBIT_NO_SETUID_FIXUP) return;
    uint32_t root = root_kuid(old);
    bool had_root = old->uid == root || old->euid == root || old->suid == root;
    bool all_gone = nw->uid != root && nw->euid != root && nw->suid != root;
    if (had_root && all_gone) {
        if (!(old->securebits & SECBIT_KEEP_CAPS)) nw->cap_permitted = nw->cap_effective = 0;
        nw->cap_ambient = 0;
    }
    if (old->euid == root && nw->euid != root) nw->cap_effective = 0;
    if (old->euid != root && nw->euid == root) nw->cap_effective = nw->cap_permitted;
}

void cred_fixup_setfsuid(const struct cred *old, struct cred *nw)
{
    if (old->securebits & SECBIT_NO_SETUID_FIXUP) return;
    uint32_t root = root_kuid(old);
    if (old->fsuid == root && nw->fsuid != root) nw->cap_effective &= ~CAP_FS_MASK;
    if (old->fsuid != root && nw->fsuid == root) nw->cap_effective |= nw->cap_permitted & CAP_FS_MASK;
}

bool cred_exec(const struct cred *old, struct cred *nw, bool setid_file)
{
    uint32_t root = root_kuid(nw);
    uint64_t perm = 0;
    bool effective = false;
    if (!(nw->securebits & SECBIT_NOROOT)) {
        /* root (of the namespace) runs anything with the bounding set */
        if (nw->euid == root || nw->uid == root) perm = old->cap_bset | old->cap_inheritable;
        if (nw->euid == root) effective = true;
    }
    perm &= old->cap_bset | old->cap_inheritable;
    /* a set-user-id or set-group-id program ends the ambient set */
    uint64_t amb = setid_file ? 0 : old->cap_ambient;
    perm |= amb;
    nw->cap_permitted = perm;
    nw->cap_ambient = amb;
    nw->cap_effective = effective ? perm : amb;
    /* KEEP_CAPS ends with execve (unless locked) */
    if (!(nw->securebits & SECBIT_KEEP_CAPS_LOCKED)) nw->securebits &= ~SECBIT_KEEP_CAPS;
    bool id_changed = nw->euid != nw->uid || nw->egid != nw->gid;
    bool grew = (perm & ~amb) != 0;
    return id_changed || (nw->uid != root && (effective || grew));
}

/* ---- creating and entering ---- */

static uint64_t next_ino = 0xF0000001u;     /* 0xF0000000: the first net, 0xF0000001: the first mount namespace */

uint64_t ns_alloc_ino(void)
{
    return __atomic_add_fetch(&next_ino, 1, __ATOMIC_RELAXED);
}

/* The credentials move into ns, with every capability there (Linux's
 * set_cred_user_ns). */
static void enter_ns(struct cred *c, struct user_ns *ns)
{
    struct user_ns *old = c->user_ns;
    c->user_ns = ns == &init_user_ns ? NULL : userns_get(ns);
    userns_put(old);
    c->securebits = 0;
    c->cap_inheritable = 0;
    c->cap_permitted = c->cap_effective = c->cap_bset = CAP_FULL_SET;
    c->cap_ambient = 0;
}

int userns_create(struct cred *c)
{
    struct user_ns *parent = cred_ns(c);
    if (parent->level >= USERNS_MAX_LEVEL) return -EUSERS;
    if (nr_userns >= USERNS_MAX) return -ENOSPC;
    /* The creator must be someone the parent namespace can name. */
    if (!kuid_has_mapping(parent, c->euid) || !kgid_has_mapping(parent, c->egid)) return -EPERM;
    struct user_ns *ns = kzalloc(sizeof *ns);
    if (!ns) return -ENOMEM;
    ns->refs = 1;
    ns->parent = userns_get(parent);
    ns->level = parent->level + 1;
    ns->owner = c->euid;
    ns->group = c->egid;
    ns->setgroups_denied = parent->setgroups_denied;
    ns->owner_had_setfcap = cred_ns_capable(c, parent, CAP_SETFCAP);
    ns->ino = ns_alloc_ino();
    nr_userns++;
    enter_ns(c, ns);
    userns_put(ns);                 /* the credentials hold it now */
    return 0;
}

int userns_install(struct cred *c, struct user_ns *ns)
{
    if (ns == cred_ns(c)) return -EINVAL;
    if (!cred_ns_capable(c, ns, CAP_SYS_ADMIN)) return -EPERM;
    enter_ns(c, ns);
    return 0;
}

/* ---- /proc/PID/uid_map, gid_map, setgroups ---- */

static struct user_ns *task_ns(struct task *t)
{
    return t && t->group ? cred_ns(&t->group->cred) : &init_user_ns;
}

int userns_read_map(struct task *t, int which, char *buf, size_t len)
{
    struct user_ns *ns = task_ns(t);
    struct user_ns *reader = current_user_ns();
    /* Lower ids as the reader names them: from inside the namespace,
     * those of its parent (Linux's proc_id_map_show). */
    struct user_ns *lower_ns = reader == ns && ns->parent ? ns->parent : reader;
    const struct id_map *m = which ? &ns->gid_map : &ns->uid_map;
    size_t n = 0;
    for (int i = 0; i < m->n; i++) {
        const struct id_extent *e = &m->e[i];
        uint32_t lower = which ? from_kgid(lower_ns, e->lower) : from_kuid(lower_ns, e->lower);
        if (lower == INVALID_ID) continue;
        int k = snprintf(buf + n, n < len ? len - n : 0, "%10u %10u %10u\n", e->first, lower, e->count);
        if (k > 0) n += (size_t)k;
    }
    return (int)(n < len ? n : len);
}

static bool overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    uint64_t ae = (uint64_t)a + an, be = (uint64_t)b + bn;
    return a < be && b < ae;
}

/* Parse "first lower count" lines (Linux's map_write format). */
static int parse_map(const char *buf, size_t len, struct id_extent *out, int *count)
{
    int n = 0;
    size_t i = 0;
    while (i < len) {
        size_t eol = i;
        while (eol < len && buf[eol] != '\n') eol++;
        uint64_t v[3];
        size_t p = i;
        for (int f = 0; f < 3; f++) {
            while (p < eol && (buf[p] == ' ' || buf[p] == '\t')) p++;
            if (p >= eol || buf[p] < '0' || buf[p] > '9') return -EINVAL;
            uint64_t x = 0;
            while (p < eol && buf[p] >= '0' && buf[p] <= '9') {
                x = x * 10 + (uint64_t)(buf[p] - '0');
                if (x > 0xffffffffull) return -EINVAL;
                p++;
            }
            if (f < 2 && p < eol && buf[p] != ' ' && buf[p] != '\t') return -EINVAL;
            v[f] = x;
        }
        while (p < eol && (buf[p] == ' ' || buf[p] == '\t')) p++;
        if (p != eol) return -EINVAL;
        if (n >= ID_MAP_MAX) return -EINVAL;
        /* no empty ranges, and none that wrap around */
        if (v[2] == 0 || v[0] + v[2] > 0xffffffffull || v[1] + v[2] > 0xffffffffull) return -EINVAL;
        out[n++] = (struct id_extent){ (uint32_t)v[0], (uint32_t)v[1], (uint32_t)v[2] };
        i = eol + 1;
    }
    if (n == 0) return -EINVAL;
    for (int a = 0; a < n; a++)
        for (int b = a + 1; b < n; b++)
            if (overlap(out[a].first, out[a].count, out[b].first, out[b].count) ||
                overlap(out[a].lower, out[a].count, out[b].lower, out[b].count))
                return -EINVAL;
    *count = n;
    return 0;
}

int userns_write_map(struct task *t, int which, const char *buf, size_t len)
{
    const struct cred *me = caller_cred();
    struct user_ns *ns = task_ns(t);
    struct user_ns *mine = cred_ns(me);
    if (!ns->parent) return -EPERM;                         /* the first namespace's are fixed */
    if (mine != ns && mine != ns->parent) return -EPERM;
    struct id_map *m = which ? &ns->gid_map : &ns->uid_map;
    if (m->n) return -EPERM;                                /* written once */
    if (len >= 4096) return -EINVAL;
    if (!cred_ns_capable(me, ns, CAP_SYS_ADMIN)) return -EPERM;

    struct id_extent *ext = kmalloc(ID_MAP_MAX * sizeof *ext);
    if (!ext) return -ENOMEM;
    int n = 0;
    int r = parse_map(buf, len, ext, &n);
    if (r) goto fail;

    r = -EPERM;
    int cap = which ? CAP_SETGID : CAP_SETUID;
    /* Mapping the parent's root needs CAP_SETFCAP there (Linux 5.12). */
    if (!which) {
        for (int i = 0; i < n; i++) {
            if (ext[i].lower != 0) continue;
            if (mine == ns ? !ns->owner_had_setfcap : !cred_ns_capable(me, ns->parent, CAP_SETFCAP)) goto fail;
        }
    }
    bool ok = false;
    /* The owner may map one id: its own (gid: only with setgroups denied). */
    if (n == 1 && ext[0].count == 1 && me && ns->owner == me->euid) {
        if (!which && make_kuid(ns->parent, ext[0].lower) == me->euid) ok = true;
        if (which && ns->setgroups_denied && make_kgid(ns->parent, ext[0].lower) == me->egid) ok = true;
    }
    /* Anything else: CAP_SETUID/CAP_SETGID over the parent namespace. */
    if (!ok && cred_ns_capable(me, ns->parent, cap)) ok = true;
    if (!ok) goto fail;
    /* Lower ids are the parent's: make them kernel ids, each range within
     * one range of the parent's map. */
    for (int i = 0; i < n; i++) {
        struct user_ns *p = ns->parent;
        uint32_t lo = p == &init_user_ns ? ext[i].lower
                    : map_range_down(which ? &p->gid_map : &p->uid_map, ext[i].lower, ext[i].count);
        if (lo == INVALID_ID) goto fail;
        ext[i].lower = lo;
    }
    struct id_extent *keep = kmalloc((size_t)n * sizeof *keep);
    if (!keep) { r = -ENOMEM; goto fail; }
    memcpy(keep, ext, (size_t)n * sizeof *keep);
    kfree(ext);
    m->e = keep;
    m->n = n;
    return (int)len;
fail:
    kfree(ext);
    return r;
}

int userns_read_setgroups(struct task *t, char *buf, size_t len)
{
    struct user_ns *ns = task_ns(t);
    const char *s = ns->setgroups_denied ? "deny\n" : "allow\n";
    size_t n = strlen(s);
    if (n > len) n = len;
    memcpy(buf, s, n);
    return (int)n;
}

int userns_write_setgroups(struct task *t, const char *buf, size_t len)
{
    struct user_ns *ns = task_ns(t);
    char w[8];
    size_t n = len;
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) n--;
    if (n == 0 || n >= sizeof w) return -EINVAL;
    memcpy(w, buf, n);
    w[n] = 0;
    bool allow;
    if (!strcmp(w, "allow")) allow = true;
    else if (!strcmp(w, "deny")) allow = false;
    else return -EINVAL;
    if (!ns_capable(ns, CAP_SYS_ADMIN)) return -EPERM;
    if (allow) {
        if (ns->setgroups_denied) return -EPERM;            /* once denied, for good */
    } else {
        if (ns == &init_user_ns) return -EPERM;
        if (ns->gid_map.n) return -EPERM;                   /* only before gid_map */
        ns->setgroups_denied = true;
    }
    return (int)len;
}

bool userns_may_setgroups(struct user_ns *ns)
{
    return ns->gid_map.n != 0 && !ns->setgroups_denied;
}
