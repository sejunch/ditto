/*
 * control.c: fusectl, the FUSE control file system, as Linux mounts it at
 * /sys/fs/fuse/connections: a directory per connection, named by the
 * file system's device number (st_dev), with
 *
 *   abort                 write anything: end the connection (every
 *                         waiting request fails with ENOTCONN)
 *   waiting               requests queued or with the daemon
 *   max_background        as INIT set it
 *   congestion_threshold  the same
 *
 * The tree is made up as it is looked at (no cached names).
 *
 * SPDX-License-Identifier: MIT
 */
#include "fuse_i.h"

#include <kernel/errno.h>
#include <kernel/slab.h>
#include <lib/format.h>
#include <lib/string.h>

enum { CTL_ROOT, CTL_CONN, CTL_ABORT, CTL_WAITING, CTL_MAXBG, CTL_CONG };
static const char *const ctl_names[] = { NULL, NULL, "abort", "waiting", "max_background", "congestion_threshold" };

struct ctl { int kind, id; };
static struct super *ctl_sb;
static const struct inode_ops ctl_iops;
static const struct file_ops ctl_dir_fops, ctl_file_fops;

static struct fuse_conn *conn_by_id(int id)
{
    struct fuse_conn *found = NULL;
    spin_lock(&fuse_conns_lock);
    struct deck_node *p, *t;
    deck_for_each(p, t, &fuse_conns) {
        struct fuse_conn *fc = deck_entry(p, struct fuse_conn, list_node);
        if (fc->sb && fc->id == id) { found = fc; fuse_conn_get(fc); break; }
    }
    spin_unlock(&fuse_conns_lock);
    return found;
}

static struct inode *ctl_inode(int kind, int id)
{
    struct ctl *c = kzalloc(sizeof *c);
    if (!c) return NULL;
    uint32_t mode = kind <= CTL_CONN ? S_IFDIR | 0500 : kind == CTL_ABORT ? S_IFREG | 0200
                  : kind == CTL_WAITING ? S_IFREG | 0400 : S_IFREG | 0600;
    struct inode *ino = inode_new(ctl_sb, mode);
    if (!ino) { kfree(c); return NULL; }
    c->kind = kind;
    c->id = id;
    ino->priv = c;
    ino->ino = kind == CTL_ROOT ? 1 : ((uint64_t)id << 4) | (uint64_t)kind;
    ino->nlink = kind <= CTL_CONN ? 2 : 1;
    ino->iops = &ctl_iops;
    ino->fops = kind <= CTL_CONN ? &ctl_dir_fops : &ctl_file_fops;
    return ino;
}

static struct inode *ctl_lookup(struct inode *dir, const char *name, int *err)
{
    struct ctl *c = dir->priv;
    if (c->kind == CTL_ROOT) {
        char *end;
        unsigned long id = strtoul(name, &end, 10);
        struct fuse_conn *fc = *name && !*end ? conn_by_id((int)id) : NULL;
        if (!fc) { *err = -ENOENT; return NULL; }
        fuse_conn_put(fc);
        struct inode *ino = ctl_inode(CTL_CONN, (int)id);
        if (!ino) *err = -ENOMEM;
        return ino;
    }
    for (int k = CTL_ABORT; k <= CTL_CONG; k++)
        if (!strcmp(name, ctl_names[k])) {
            struct inode *ino = ctl_inode(k, c->id);
            if (!ino) *err = -ENOMEM;
            return ino;
        }
    *err = -ENOENT;
    return NULL;
}

static const struct inode_ops ctl_iops = { .lookup = ctl_lookup };

static int64_t ctl_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct ctl *c = f->inode->priv;
    uint64_t used = 0;
    for (;;) {
        char name[24];
        uint64_t ino;
        uint8_t type = DT_DIR;
        uint64_t i = f->pos;
        if (i == 0) { strlcpy(name, ".", sizeof name); ino = f->inode->ino; }
        else if (i == 1) { strlcpy(name, "..", sizeof name); ino = 1; }
        else if (c->kind == CTL_CONN) {
            int k = (int)(i - 2) + CTL_ABORT;
            if (k > CTL_CONG) break;
            strlcpy(name, ctl_names[k], sizeof name);
            ino = ((uint64_t)c->id << 4) | (uint64_t)k;
            type = DT_REG;
        } else {
            /* the (i-2)th connection with a file system */
            int id = -1;
            uint64_t n = 0;
            spin_lock(&fuse_conns_lock);
            struct deck_node *p, *t;
            deck_for_each(p, t, &fuse_conns) {
                struct fuse_conn *fc = deck_entry(p, struct fuse_conn, list_node);
                if (!fc->sb) continue;
                if (n++ == i - 2) { id = fc->id; break; }
            }
            spin_unlock(&fuse_conns_lock);
            if (id < 0) break;
            snprintf(name, sizeof name, "%d", id);
            ino = ((uint64_t)id << 4) | CTL_CONN;
        }
        size_t k = dirent_emit((uint8_t *)kbuf + used, len - used, ino, (int64_t)(i + 1), type, name);
        if (!k) break;
        used += k;
        f->pos = i + 1;
    }
    return used || f->pos ? (int64_t)used : -EINVAL;
}

static int64_t ctl_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct ctl *c = f->inode->priv;
    struct fuse_conn *fc = conn_by_id(c->id);
    if (!fc) return -ENOENT;
    char text[32];
    uint64_t v = 0;
    if (c->kind == CTL_WAITING) {
        spin_lock(&fc->lock);
        v = deck_count(&fc->pending) + deck_count(&fc->processing);
        spin_unlock(&fc->lock);
    } else if (c->kind == CTL_MAXBG) {
        v = fc->max_background;
    } else if (c->kind == CTL_CONG) {
        v = fc->congestion_threshold;
    } else {
        fuse_conn_put(fc);
        return -EINVAL;
    }
    fuse_conn_put(fc);
    int n = snprintf(text, sizeof text, "%lu\n", (unsigned long)v);
    if (*pos >= (uint64_t)n) return 0;
    uint64_t k = MIN(len, (uint64_t)n - *pos);
    if (vfs_copy_out(buf, text + *pos, k, user)) return -EFAULT;
    *pos += k;
    return (int64_t)k;
}

static int64_t ctl_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct ctl *c = f->inode->priv;
    struct fuse_conn *fc = conn_by_id(c->id);
    if (!fc) return -ENOENT;
    int64_t r = (int64_t)len;
    if (c->kind == CTL_ABORT) {
        fuse_abort(fc);
    } else if (c->kind == CTL_MAXBG || c->kind == CTL_CONG) {
        char text[16] = "";
        uint64_t n = MIN(len, (uint64_t)sizeof text - 1);
        if (vfs_copy_in(text, buf, n, user)) r = -EFAULT;
        else {
            char *end;
            unsigned long v = strtoul(text, &end, 10);
            if (end == text || v == 0 || v > 65535) r = -EINVAL;
            else if (c->kind == CTL_MAXBG) fc->max_background = (uint32_t)v;
            else fc->congestion_threshold = (uint32_t)v;
        }
    } else {
        r = -EINVAL;
    }
    fuse_conn_put(fc);
    return r;
}

static const struct file_ops ctl_dir_fops = { .getdents = ctl_getdents };
static const struct file_ops ctl_file_fops = { .read = ctl_read, .write = ctl_write };

static void ctl_evict(struct inode *ino)
{
    kfree(ino->priv);
    ino->priv = NULL;
}

static const struct super_ops ctl_sops = { .evict = ctl_evict };

static int ctl_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    (void)source, (void)data, (void)flags;
    if (!ctl_sb) {
        struct super *sb = super_new("fusectl");
        if (!sb) return -ENOMEM;
        sb->ops = &ctl_sops;
        sb->no_dcache = true;
        sb->free_unused = true;
        ctl_sb = sb;
        sb->root = ctl_inode(CTL_ROOT, 0);
        if (!sb->root) { ctl_sb = NULL; kfree(sb); return -ENOMEM; }
    }
    *out = ctl_sb;
    return 0;
}

static struct fs_type ctl_type = { .name = "fusectl", .mount = ctl_mount };

void fusectl_register(void)
{
    fs_register(&ctl_type);
}
