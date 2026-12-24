/*
 * ramfs.c: a file system kept entirely in memory (the root file system
 * and /tmp).  File data lives in whole pages; directories are decks of
 * entries in creation order.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/userns.h>
#include <lib/string.h>

struct rentry {
    struct deck_node node;
    struct inode *inode;
    char name[];
};

struct rdir {
    struct deck entries;
    struct inode *parent;       /* for ".." in getdents */
};

struct rfile {
    struct page **pages;
    uint64_t cap;               /* slots in pages[] */
    char name[64];              /* memfd_create's name, for /proc/<pid>/fd */
    uint32_t seals;             /* F_SEAL_*: what may no longer change */
};

static const struct inode_ops ramfs_dir_iops, ramfs_file_iops, ramfs_link_iops;
static const struct file_ops ramfs_dir_fops, ramfs_file_fops;
static const struct super_ops ramfs_sops;

static struct inode *ramfs_inode(struct super *sb, uint32_t mode)
{
    struct inode *ino = inode_new(sb, mode);
    if (!ino) return NULL;
    if (S_ISDIR(mode)) {
        struct rdir *d = kzalloc(sizeof *d);
        if (!d) { ino->nlink = 0; inode_put(ino); return NULL; }
        deck_init(&d->entries);
        ino->priv = d;
        ino->nlink = 2;
        ino->iops = &ramfs_dir_iops;
        ino->fops = &ramfs_dir_fops;
    } else if (S_ISREG(mode)) {
        ino->priv = kzalloc(sizeof(struct rfile));
        if (!ino->priv) { ino->nlink = 0; inode_put(ino); return NULL; }
        ino->iops = &ramfs_file_iops;
        ino->fops = &ramfs_file_fops;
    } else if (S_ISLNK(mode)) {
        ino->iops = &ramfs_link_iops;
    }
    return ino;
}

static struct rentry *find(struct inode *dir, const char *name)
{
    struct rdir *d = dir->priv;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &d->entries) {
        struct rentry *e = deck_entry(pos, struct rentry, node);
        if (strcmp(e->name, name) == 0) return e;
    }
    return NULL;
}

static int add_entry(struct inode *dir, const char *name, struct inode *ino)
{
    size_t n = strlen(name);
    struct rentry *e = kmalloc(sizeof *e + n + 1);
    if (!e) return -ENOMEM;
    memcpy(e->name, name, n + 1);
    e->inode = inode_get(ino);
    deck_node_init(&e->node);
    deck_push_back(&((struct rdir *)dir->priv)->entries, &e->node);
    dir->size++;
    return 0;
}

static void del_entry(struct inode *dir, struct rentry *e)
{
    deck_remove(&((struct rdir *)dir->priv)->entries, &e->node);
    dir->size--;
    inode_put(e->inode);
    kfree(e);
}

/* ---- directory operations ----
 *
 * The VFS serialises every change to the name space with its own lock,
 * so these only take the directory's inode lock to keep getdents, which
 * runs without the name-space lock, from seeing a half-changed list.
 */

static struct inode *r_lookup(struct inode *dir, const char *name, int *err)
{
    mutex_lock(&dir->lock);
    struct rentry *e = find(dir, name);
    struct inode *ino = e ? inode_get(e->inode) : NULL;
    mutex_unlock(&dir->lock);
    if (!ino) *err = -ENOENT;
    return ino;
}

static int create_locked(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev,
                         struct inode **out)
{
    if (find(dir, name)) return -EEXIST;
    struct inode *ino = ramfs_inode(dir->sb, mode);
    if (!ino) return -ENOMEM;
    ino->rdev = rdev;
    int r = add_entry(dir, name, ino);
    if (r) { ino->nlink = 0; inode_put(ino); return r; }
    *out = ino;                 /* the caller's reference */
    return 0;
}

static int r_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev,
                    struct inode **out)
{
    mutex_lock(&dir->lock);
    int r = create_locked(dir, name, mode, rdev, out);
    mutex_unlock(&dir->lock);
    return r;
}

static int r_mkdir(struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    mutex_lock(&dir->lock);
    int r = create_locked(dir, name, mode, 0, out);
    if (r == 0) {
        ((struct rdir *)(*out)->priv)->parent = dir;
        dir->nlink++;
    }
    mutex_unlock(&dir->lock);
    return r;
}

static int r_symlink(struct inode *dir, const char *name, const char *target, struct inode **out)
{
    char *copy = kstrdup(target);
    if (!copy) return -ENOMEM;
    mutex_lock(&dir->lock);
    int r = create_locked(dir, name, S_IFLNK | 0777, 0, out);
    if (r == 0) {
        (*out)->priv = copy;
        (*out)->size = strlen(target);
    }
    mutex_unlock(&dir->lock);
    if (r) kfree(copy);
    return r;
}

static int r_link(struct inode *dir, const char *name, struct inode *target)
{
    mutex_lock(&dir->lock);
    int r = find(dir, name) ? -EEXIST : add_entry(dir, name, target);
    if (r == 0) target->nlink++;
    mutex_unlock(&dir->lock);
    return r;
}

static int unlink_locked(struct inode *dir, const char *name, struct inode *victim)
{
    struct rentry *e = find(dir, name);
    if (!e) return -ENOENT;
    victim->nlink--;
    del_entry(dir, e);
    return 0;
}

static int rmdir_locked(struct inode *dir, const char *name, struct inode *victim)
{
    struct rentry *e = find(dir, name);
    if (!e) return -ENOENT;
    if (!deck_empty(&((struct rdir *)victim->priv)->entries)) return -ENOTEMPTY;
    victim->nlink = 0;
    dir->nlink--;
    del_entry(dir, e);
    return 0;
}

static int r_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    mutex_lock(&dir->lock);
    int r = unlink_locked(dir, name, victim);
    mutex_unlock(&dir->lock);
    return r;
}

static int r_rmdir(struct inode *dir, const char *name, struct inode *victim)
{
    mutex_lock(&dir->lock);
    int r = rmdir_locked(dir, name, victim);
    mutex_unlock(&dir->lock);
    return r;
}

static int r_rename(struct inode *odir, const char *oname, struct inode *ndir,
                    const char *nname, struct inode *victim)
{
    /* Two directory locks at once are safe: the VFS lets one rename run at a time. */
    mutex_lock(&odir->lock);
    if (ndir != odir) mutex_lock(&ndir->lock);
    int r = 0;
    struct rentry *e = find(odir, oname);
    if (!e) { r = -ENOENT; goto out; }
    struct inode *ino = inode_get(e->inode);
    if (victim) {
        r = S_ISDIR(victim->mode) ? rmdir_locked(ndir, nname, victim)
                                  : unlink_locked(ndir, nname, victim);
        if (r) { inode_put(ino); goto out; }
    }
    r = add_entry(ndir, nname, ino);
    if (r == 0) {
        del_entry(odir, e);
        if (S_ISDIR(ino->mode) && odir != ndir) {
            ((struct rdir *)ino->priv)->parent = ndir;
            odir->nlink--;
            ndir->nlink++;
        }
    }
    inode_put(ino);
out:
    if (ndir != odir) mutex_unlock(&ndir->lock);
    mutex_unlock(&odir->lock);
    return r;
}

static int64_t r_getdents(struct file *f, void *buf, uint64_t len)
{
    struct inode *dir = f->inode;
    struct rdir *d = dir->priv;
    uint8_t *out = buf;
    uint64_t used = 0;
    mutex_lock(&dir->lock);
    if (f->pos == 0) {
        size_t n = dirent_emit(out + used, len - used, dir->ino, 1, DT_DIR, ".");
        if (!n) goto full;
        used += n; f->pos = 1;
    }
    if (f->pos == 1) {
        struct inode *p = d->parent ? d->parent : dir;
        size_t n = dirent_emit(out + used, len - used, p->ino, 2, DT_DIR, "..");
        if (!n) goto full;
        used += n; f->pos = 2;
    }
    uint64_t idx = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &d->entries) {
        if (idx++ < f->pos - 2) continue;
        struct rentry *e = deck_entry(pos, struct rentry, node);
        size_t n = dirent_emit(out + used, len - used, e->inode->ino, (int64_t)f->pos + 1,
                               mode_to_dtype(e->inode->mode), e->name);
        if (!n) break;
        used += n;
        f->pos++;
    }
full:
    mutex_unlock(&dir->lock);
    return (int64_t)used;
}

/* ---- file data ---- */

static int ensure_cap(struct rfile *rf, uint64_t npages)
{
    if (npages <= rf->cap) return 0;
    uint64_t ncap = rf->cap ? rf->cap : 4;
    while (ncap < npages) ncap *= 2;
    struct page **np = kzalloc(sizeof(struct page *) * ncap);
    if (!np) return -ENOMEM;
    if (rf->pages) memcpy(np, rf->pages, sizeof(struct page *) * rf->cap);
    kfree(rf->pages);
    rf->pages = np;
    rf->cap = ncap;
    return 0;
}

static int r_truncate(struct inode *ino, uint64_t size)
{
    struct rfile *rf = ino->priv;
    if ((size < ino->size && (rf->seals & F_SEAL_SHRINK)) ||
        (size > ino->size && (rf->seals & F_SEAL_GROW)))
        return -EPERM;
    uint64_t keep = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint64_t i = keep; i < rf->cap; i++) {
        /* A shared mapping may still hold the page; it goes with its last user. */
        if (rf->pages[i]) { page_put(rf->pages[i]); rf->pages[i] = NULL; }
    }
    /* Zero the tail of the last kept page so a later extension reads zeros. */
    if (size % PAGE_SIZE && keep && keep - 1 < rf->cap && rf->pages[keep - 1])
        memset((char *)page_address(rf->pages[keep - 1]) + size % PAGE_SIZE, 0,
               PAGE_SIZE - size % PAGE_SIZE);
    ino->size = size;
    return 0;
}

static int64_t r_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct rfile *rf = ino->priv;
    mutex_lock(&ino->lock);
    uint64_t done = 0;
    while (done < len && *pos < ino->size) {
        uint64_t pi = *pos / PAGE_SIZE, off = *pos % PAGE_SIZE;
        uint64_t n = MIN(PAGE_SIZE - off, MIN(len - done, ino->size - *pos));
        struct page *p = pi < rf->cap ? rf->pages[pi] : NULL;
        int r;
        if (p) r = vfs_copy_out((char *)buf + done, (char *)page_address(p) + off, n, user);
        else if (user) r = clear_user((char *)buf + done, n);
        else { memset((char *)buf + done, 0, n); r = 0; }
        if (r) { mutex_unlock(&ino->lock); return done ? (int64_t)done : r; }
        done += n;
        *pos += n;
    }
    mutex_unlock(&ino->lock);
    return (int64_t)done;
}

static int64_t r_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct inode *ino = f->inode;
    struct rfile *rf = ino->priv;
    if (*pos + len < *pos) return -EFBIG;
    mutex_lock(&ino->lock);
    if ((rf->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) ||
        ((rf->seals & F_SEAL_GROW) && *pos + len > ino->size)) {
        mutex_unlock(&ino->lock);
        return -EPERM;
    }
    uint64_t done = 0;
    int err = ensure_cap(rf, (*pos + len + PAGE_SIZE - 1) / PAGE_SIZE);
    while (!err && done < len) {
        uint64_t pi = *pos / PAGE_SIZE, off = *pos % PAGE_SIZE;
        uint64_t n = MIN(PAGE_SIZE - off, len - done);
        if (!rf->pages[pi]) {
            rf->pages[pi] = alloc_pages(0, GFP_ZERO);
            if (!rf->pages[pi]) { err = -ENOSPC; break; }
        }
        err = vfs_copy_in((char *)page_address(rf->pages[pi]) + off, (const char *)buf + done, n, user);
        if (err) break;
        done += n;
        *pos += n;
        if (*pos > ino->size) ino->size = *pos;
    }
    mutex_unlock(&ino->lock);
    if (done) inode_touch(ino, true, true);
    return done ? (int64_t)done : err;
}

/* MAP_SHARED: the file's own page, so every mapping, read() and write()
 * see the same bytes. */
static int r_map_page(struct file *f, uint64_t off, bool write, struct map_frame *out)
{
    struct inode *ino = f->inode;
    struct rfile *rf = ino->priv;
    mutex_lock(&ino->lock);
    if (off >= ALIGN_UP(ino->size, PAGE_SIZE)) { mutex_unlock(&ino->lock); return -EFAULT; }
    uint64_t pi = off / PAGE_SIZE;
    int err = ensure_cap(rf, pi + 1);
    if (!err && !rf->pages[pi]) {
        rf->pages[pi] = alloc_pages(0, GFP_ZERO);
        if (!rf->pages[pi]) err = -ENOMEM;
    }
    if (!err) {
        page_get(rf->pages[pi]);
        out->page = rf->pages[pi];
    }
    mutex_unlock(&ino->lock);
    return err;
}

static int64_t r_readlink(struct inode *ino, char *buf, uint64_t len)
{
    const char *t = ino->priv;
    if (!t) return -EINVAL;
    uint64_t n = MIN(len, ino->size);
    memcpy(buf, t, n);
    return (int64_t)n;
}

static void r_evict(struct inode *ino)
{
    if (S_ISREG(ino->mode) && ino->priv) {
        struct rfile *rf = ino->priv;
        r_truncate(ino, 0);
        kfree(rf->pages);
        kfree(rf);
    } else if (S_ISDIR(ino->mode)) {
        kfree(ino->priv);
    } else if (S_ISLNK(ino->mode)) {
        kfree(ino->priv);
    }
    ino->priv = NULL;
}

static int r_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                    uint64_t *ffree, uint32_t *bsize)
{
    struct pmm_stats s;
    pmm_get_stats(&s);
    *blocks = s.total_pages;
    *bfree = s.free_pages;
    *files = sb->next_ino + s.free_pages;
    *ffree = s.free_pages;
    *bsize = PAGE_SIZE;
    return 0;
}

static const struct inode_ops ramfs_dir_iops = {
    .lookup = r_lookup, .create = r_create, .mkdir = r_mkdir, .symlink = r_symlink,
    .link = r_link, .unlink = r_unlink, .rmdir = r_rmdir, .rename = r_rename,
};
static const struct inode_ops ramfs_file_iops = { .truncate = r_truncate };
static const struct inode_ops ramfs_link_iops = { .readlink = r_readlink };
static const struct file_ops ramfs_dir_fops = { .getdents = r_getdents };
static const struct file_ops ramfs_file_fops = { .read = r_read, .write = r_write,
                                                 .map_page = r_map_page };
static const struct super_ops ramfs_sops = { .evict = r_evict, .statfs = r_statfs };

static int mount_with_mode(const char *type, uint32_t mode, struct super **out)
{
    struct super *sb = super_new(type);
    if (!sb) return -ENOMEM;
    sb->ops = &ramfs_sops;
    sb->root = ramfs_inode(sb, S_IFDIR | mode);
    if (!sb->root) return -ENOMEM;
    *out = sb;
    return 0;
}

/* The root directory belongs to whoever mounts it (as on Linux), unless
 * tmpfs's uid= and gid= say otherwise. */
static void own_root(struct super *sb, uint32_t uid, uint32_t gid)
{
    const struct cred *c = caller_cred();
    sb->root->uid = uid != INVALID_ID ? uid : c ? c->fsuid : 0;
    sb->root->gid = gid != INVALID_ID ? gid : c ? c->fsgid : 0;
}

static int ramfs_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    int r = mount_with_mode("ramfs", 0755, out);
    if (!r) own_root(*out, INVALID_ID, INVALID_ID);
    return r;
}

/* An option's number: mode= in octal, uid= and gid= in decimal. */
static bool opt_number(const char *s, size_t n, int base, uint32_t *out)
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

/* tmpfs, as on Linux, is open to everyone with the sticky bit (/tmp, /dev/shm);
 * /dev (devtmpfs) is root's.  Options: mode=, uid=, gid= (ids of the
 * mounter's user namespace).  The rest (size=, nr_inodes=, huge=...) set
 * limits and policies this tmpfs does not keep: taken and ignored. */
static int tmpfs_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    uint32_t mode = source && !strcmp(source, "devtmpfs") ? 0755 : 01777;
    uint32_t uid = INVALID_ID, gid = INVALID_ID;
    for (const char *s = data; s && *s;) {
        const char *e = s;
        while (*e && *e != ',') e++;
        const char *eq = s;
        while (eq < e && *eq != '=') eq++;
        size_t kn = (size_t)(eq - s), vn = eq < e ? (size_t)(e - eq - 1) : 0;
        const char *v = eq + 1;
        uint32_t x;
        if (kn == 4 && !memcmp(s, "mode", 4) && opt_number(v, vn, 8, &x) && x <= 07777) mode = x;
        else if (kn == 3 && !memcmp(s, "uid", 3) && opt_number(v, vn, 10, &x)) {
            uid = make_kuid(current_user_ns(), x);
            if (uid == INVALID_ID) return -EINVAL;
        } else if (kn == 3 && !memcmp(s, "gid", 3) && opt_number(v, vn, 10, &x)) {
            gid = make_kgid(current_user_ns(), x);
            if (gid == INVALID_ID) return -EINVAL;
        } else if (kn == 4 && !memcmp(s, "mode", 4)) {
            return -EINVAL;                     /* not a mode */
        }
        s = *e ? e + 1 : e;
    }
    int r = mount_with_mode(source && !strcmp(source, "devtmpfs") ? "devtmpfs" : "tmpfs", mode, out);
    if (!r) own_root(*out, uid, gid);
    return r;
}


static struct fs_type ramfs_type = { .name = "ramfs", .mount = ramfs_mount };
static struct fs_type tmpfs_type = { .name = "tmpfs", .mount = tmpfs_mount };

void ramfs_register(void)
{
    fs_register(&ramfs_type);
    fs_register(&tmpfs_type);
}

/* ---- memfd_create: a file in memory with no name anywhere ---- */

static struct super *memfd_sb;
static struct mutex memfd_lock = MUTEX_INIT(memfd_lock);

#define MFD_CLOEXEC       0x0001u
#define MFD_ALLOW_SEALING 0x0002u

/* flags: O_CLOEXEC, and MFD_ALLOW_SEALING (without it the file comes
 * sealed against more seals, as on Linux). */
struct file *ramfs_memfd(const char *name, uint32_t flags)
{
    mutex_lock(&memfd_lock);
    if (!memfd_sb) {
        struct super *sb = super_new("memfd");
        if (sb) {
            sb->ops = &ramfs_sops;
            sb->internal = true;
        }
        memfd_sb = sb;
    }
    mutex_unlock(&memfd_lock);
    if (!memfd_sb) return ERR_PTR(-ENOMEM);
    struct inode *ino = ramfs_inode(memfd_sb, S_IFREG | 0777);
    if (!ino) return ERR_PTR(-ENOMEM);
    ino->nlink = 0;                         /* goes with its last file */
    struct rfile *rf = ino->priv;
    strlcpy(rf->name, name, sizeof rf->name);
    rf->seals = (flags & MFD_ALLOW_SEALING) ? 0 : F_SEAL_SEAL;
    if (current->group) {
        ino->uid = current->group->cred.fsuid;
        ino->gid = current->group->cred.fsgid;
    }
    struct file *f = file_open_inode(ino, NULL, O_RDWR | (flags & O_CLOEXEC));
    inode_put(ino);
    return f;
}

const char *ramfs_memfd_name(struct inode *ino)
{
    if (!memfd_sb || ino->sb != memfd_sb || !S_ISREG(ino->mode)) return NULL;
    return ((struct rfile *)ino->priv)->name;
}

static bool is_memfd(struct inode *ino)
{
    return memfd_sb && ino->sb == memfd_sb && S_ISREG(ino->mode);
}

uint32_t ramfs_seals(struct inode *ino)
{
    return is_memfd(ino) ? ((struct rfile *)ino->priv)->seals : 0;
}

/* fcntl F_ADD_SEALS and F_GET_SEALS.  Only memfds take seals; other
 * files answer -EINVAL, as on Linux for files that are not shmem. */
int64_t ramfs_seal_fcntl(struct file *f, int cmd, uint64_t arg)
{
    struct inode *ino = f->inode;
    if (!is_memfd(ino)) return -EINVAL;
    struct rfile *rf = ino->priv;
    if (cmd == F_GET_SEALS) return rf->seals;
    if (arg & ~(uint64_t)F_SEAL_ALL) return -EINVAL;
    if ((f->flags & O_ACCMODE) != O_RDWR && (f->flags & O_ACCMODE) != O_WRONLY) return -EPERM;
    mutex_lock(&ino->lock);
    int64_t r = 0;
    if (rf->seals & F_SEAL_SEAL) r = -EPERM;
    else rf->seals |= (uint32_t)arg;
    mutex_unlock(&ino->lock);
    return r;
}

int64_t sys_memfd_create(const char *uname, unsigned int flags)
{
    if (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING)) return -EINVAL;
    char name[250];             /* Linux's limit: 249 bytes; /proc shows the first 63 */
    long n = strncpy_from_user(name, uname, sizeof name);
    if (n == -ENAMETOOLONG || n >= (long)sizeof name) return -EINVAL;
    if (n < 0) return n;
    struct file *f = ramfs_memfd(name, ((flags & MFD_CLOEXEC) ? O_CLOEXEC : 0) | (flags & MFD_ALLOW_SEALING));
    if (IS_ERR(f)) return PTR_ERR(f);
    int fd = fd_install(current->files, f, 0, flags & MFD_CLOEXEC);
    if (fd < 0) file_put(f);
    return fd;
}
