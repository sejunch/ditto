/*
 * devpts.c: mount -t devpts, a pseudo-terminal file system of its own.
 *
 * Ditto's /dev/pts is a directory of devtmpfs that the pty driver fills
 * (pty.c).  A sandbox that makes a /dev of its own (bubblewrap's --dev,
 * Flatpak) mounts devpts there and links /dev/ptmx to pts/ptmx: every
 * such mount is a new instance, as on Linux since 4.7, holding its own
 * "ptmx" and only the slaves of the masters opened through that ptmx.  So
 * a sandbox sees none of the terminals outside it.
 *
 * Numbers come from the one pool of the pty driver (slaves are found by
 * device number), so a sandbox's first terminal need not be /dev/pts/0;
 * TIOCGPTN and ptsname give the right name all the same.  The directory
 * takes no new names from anyone.
 *
 * Options, as Linux's: mode= (slaves, default 0600), ptmxmode= (default
 * 0000), gid= (slaves' group, an id of the mounter's user namespace;
 * default the opener's), uid=, newinstance and max= (taken, ignored).
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/tty.h>
#include <kernel/userns.h>
#include <lib/format.h>
#include <lib/string.h>

struct pts_entry {
    struct deck_node node;
    int index;
    struct inode *inode;
};

struct devpts {
    int refs;                       /* the super's and each live pty's */
    struct super *sb;
    struct mutex lock;
    struct deck entries;            /* pts_entry */
    struct inode *ptmx;
    uint32_t mode, ptmx_mode;
    uint32_t uid, gid;              /* kernel ids; INVALID_ID: the opener's */
};

static struct devpts *instance_of(struct super *sb) { return sb ? sb->priv : NULL; }

bool devpts_super(struct super *sb);

static void instance_put(struct devpts *p)
{
    if (__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) == 0) kfree(p);
}

static struct inode *pts_lookup(struct inode *dir, const char *name, int *err)
{
    struct devpts *p = instance_of(dir->sb);
    if (!strcmp(name, "ptmx")) return inode_get(p->ptmx);
    struct inode *found = NULL;
    mutex_lock(&p->lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &p->entries) {
        struct pts_entry *e = deck_entry(pos, struct pts_entry, node);
        char n[16];
        snprintf(n, sizeof n, "%d", e->index);
        if (!strcmp(n, name)) { found = inode_get(e->inode); break; }
    }
    mutex_unlock(&p->lock);
    if (!found) *err = -ENOENT;
    return found;
}

static int64_t pts_getdents(struct file *f, void *buf, uint64_t len)
{
    struct inode *dir = f->inode;
    struct devpts *p = instance_of(dir->sb);
    uint8_t *out = buf;
    uint64_t used = 0;
    mutex_lock(&p->lock);
    static const char *const fixed[] = { ".", "..", "ptmx" };
    while (f->pos < 3) {
        struct inode *ino = f->pos == 2 ? p->ptmx : dir;
        size_t n = dirent_emit(out + used, len - used, ino->ino, (int64_t)f->pos + 1,
                               mode_to_dtype(ino->mode), fixed[f->pos]);
        if (!n) goto full;
        used += n;
        f->pos++;
    }
    uint64_t idx = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &p->entries) {
        if (idx++ < f->pos - 3) continue;
        struct pts_entry *e = deck_entry(pos, struct pts_entry, node);
        char n[16];
        snprintf(n, sizeof n, "%d", e->index);
        size_t k = dirent_emit(out + used, len - used, e->inode->ino, (int64_t)f->pos + 1, DT_CHR, n);
        if (!k) break;
        used += k;
        f->pos++;
    }
full:
    mutex_unlock(&p->lock);
    return (int64_t)used;
}

static const struct inode_ops pts_dir_iops = { .lookup = pts_lookup };
static const struct file_ops pts_dir_fops = { .getdents = pts_getdents };

static void pts_put_super(struct super *sb)
{
    struct devpts *p = instance_of(sb);
    if (p && p->sb == sb) {
        p->sb = NULL;
        instance_put(p);
    }
}

static const struct super_ops pts_sops = { .put_super = pts_put_super };

static bool opt_num(const char *s, size_t n, int base, uint32_t *out)
{
    if (!n) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        int d = s[i] - '0';
        if (d < 0 || d >= base) return false;
        v = v * (uint64_t)base + (uint64_t)d;
        if (v > 0xffffffffu) return false;
    }
    *out = (uint32_t)v;
    return true;
}

static int devpts_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    (void)source; (void)flags;
    struct devpts *p = kzalloc(sizeof *p);
    if (!p) return -ENOMEM;
    p->refs = 1;
    mutex_init(&p->lock);
    deck_init(&p->entries);
    p->mode = 0600;
    p->ptmx_mode = 0;
    p->uid = INVALID_ID;
    p->gid = INVALID_ID;
    struct user_ns *uns = current_user_ns();
    for (const char *s = data; s && *s;) {
        const char *e = s;
        while (*e && *e != ',') e++;
        const char *eq = s;
        while (eq < e && *eq != '=') eq++;
        size_t kn = (size_t)(eq - s), vn = eq < e ? (size_t)(e - eq - 1) : 0;
        const char *v = eq + 1;
        uint32_t x = 0;
        int r = 0;
        if (kn == 4 && !memcmp(s, "mode", 4)) {
            if (!opt_num(v, vn, 8, &x) || x > 0777) r = -EINVAL; else p->mode = x;
        } else if (kn == 8 && !memcmp(s, "ptmxmode", 8)) {
            if (!opt_num(v, vn, 8, &x) || x > 0777) r = -EINVAL; else p->ptmx_mode = x;
        } else if (kn == 3 && !memcmp(s, "gid", 3)) {
            if (!opt_num(v, vn, 10, &x) || (p->gid = make_kgid(uns, x)) == INVALID_ID) r = -EINVAL;
        } else if (kn == 3 && !memcmp(s, "uid", 3)) {
            if (!opt_num(v, vn, 10, &x) || (p->uid = make_kuid(uns, x)) == INVALID_ID) r = -EINVAL;
        } else if ((kn == 11 && !memcmp(s, "newinstance", 11)) || (kn == 3 && !memcmp(s, "max", 3))) {
            /* every mount is a new instance; no limit of its own */
        } else if (kn) {
            r = -EINVAL;
        }
        if (r) { kfree(p); return r; }
        s = *e ? e + 1 : e;
    }
    struct super *sb = super_new("devpts");
    if (!sb) { kfree(p); return -ENOMEM; }
    sb->ops = &pts_sops;
    sb->no_dcache = true;           /* slaves come and go behind the VFS */
    sb->free_unused = true;
    sb->priv = p;
    p->sb = sb;
    /* the root of the mounter's user namespace owns the directory and ptmx */
    uint32_t root_uid = make_kuid(uns, 0), root_gid = make_kgid(uns, 0);
    if (root_uid == INVALID_ID) root_uid = caller_cred() ? caller_cred()->fsuid : 0;
    if (root_gid == INVALID_ID) root_gid = caller_cred() ? caller_cred()->fsgid : 0;
    sb->root = inode_new(sb, S_IFDIR | 0755);
    p->ptmx = inode_new(sb, S_IFCHR | p->ptmx_mode);
    if (!sb->root || !p->ptmx) {
        if (sb->root) inode_put(sb->root);
        if (p->ptmx) inode_put(p->ptmx);
        sb->root = NULL;
        sb->priv = NULL;
        kfree(p);
        return -ENOMEM;
    }
    sb->root->nlink = 2;
    sb->root->iops = &pts_dir_iops;
    sb->root->fops = &pts_dir_fops;
    sb->root->uid = root_uid;
    sb->root->gid = root_gid;
    p->ptmx->nlink = 1;
    p->ptmx->rdev = MKDEV(TTYAUX_MAJOR, 2);
    p->ptmx->uid = root_uid;
    p->ptmx->gid = root_gid;
    *out = sb;
    return 0;
}

bool devpts_super(struct super *sb) { return sb && sb->ops == &pts_sops; }

/* A master was opened through this instance's ptmx: its slave appears. */
void *devpts_add(struct super *sb, int index, uint64_t rdev)
{
    struct devpts *p = instance_of(sb);
    if (!p || !p->sb) return NULL;
    struct pts_entry *e = kzalloc(sizeof *e);
    if (!e) return NULL;
    e->index = index;
    e->inode = inode_new(sb, S_IFCHR | p->mode);
    if (!e->inode) { kfree(e); return NULL; }
    const struct cred *c = caller_cred();
    e->inode->nlink = 1;
    e->inode->rdev = rdev;
    e->inode->uid = p->uid != INVALID_ID ? p->uid : c ? c->fsuid : 0;
    e->inode->gid = p->gid != INVALID_ID ? p->gid : c ? c->fsgid : 0;
    deck_node_init(&e->node);
    __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
    mutex_lock(&p->lock);
    deck_push_back(&p->entries, &e->node);
    mutex_unlock(&p->lock);
    return p;
}

/* Its master is gone: the slave's name goes (open slaves keep the inode). */
void devpts_remove(void *instance, int index)
{
    struct devpts *p = instance;
    if (!p) return;
    struct inode *gone = NULL;
    mutex_lock(&p->lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &p->entries) {
        struct pts_entry *e = deck_entry(pos, struct pts_entry, node);
        if (e->index != index) continue;
        deck_remove(&p->entries, &e->node);
        gone = e->inode;
        kfree(e);
        break;
    }
    mutex_unlock(&p->lock);
    if (gone) {
        gone->nlink = 0;
        inode_put(gone);
    }
    instance_put(p);
}

static struct fs_type devpts_type = { .name = "devpts", .mount = devpts_mount };

void devpts_register(void) { fs_register(&devpts_type); }
