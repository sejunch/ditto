/*
 * iso.h: ISO 9660 (CD and DVD images), read-only, with Joliet and
 * Rock Ridge.
 *
 * Which names a volume shows, as Linux does:
 *   Rock Ridge (SUSP "SP" on the primary root): POSIX names, modes,
 *       owners, link counts, symlinks, device nodes, times, relocated
 *       deep directories;
 *   otherwise Joliet (a supplementary descriptor with UCS-2 names):
 *       Unicode names up to 103 characters, case-insensitive lookups;
 *   otherwise plain ISO 9660: "README.TXT;1" shows as "readme.txt",
 *       matched without regard to case.
 *
 * Inode numbers are byte positions on the disc: a directory's is where
 * its "." record lies, a file's where its directory record lies.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_ISO9660_ISO_H
#define FS_ISO9660_ISO_H

#include <kernel/bcache.h>
#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#define ISO_IHASH 64

/* directory record flags */
#define ISO_HIDDEN     0x01
#define ISO_DIR        0x02
#define ISO_ASSOCIATED 0x04
#define ISO_MULTI      0x80     /* the file continues in the next record */

struct iso_fs {
    struct blkdev *bd;
    struct super *sb;
    struct mutex lock;
    uint32_t lbs;               /* logical block size (2048) */
    uint64_t blocks;            /* volume space size, in lbs */
    uint32_t root_extent, root_size;
    bool joliet, rock;
    uint8_t susp_skip;          /* bytes to skip at the start of each system use area */
    bool warned_zf;
    char label[64];
    struct deck ihash[ISO_IHASH];
};

struct iso_extent {
    uint32_t lba, len;
};

struct iso_ii {                 /* inode->priv */
    struct iso_fs *fs;
    struct inode *vfs;
    struct deck_node hash;
    uint64_t key;               /* = inode number */
    uint32_t next;
    struct iso_extent *ext;     /* file data or the directory's own extent */
    char *link;                 /* Rock Ridge symlink target */
    bool zf;                    /* zisofs-compressed: not supported */
    uint64_t parent;            /* directories: the parent's inode number */
};

/* One directory record, decoded. */
struct iso_rec {
    uint64_t pos;               /* byte position of the record on the disc */
    uint32_t extent, size;
    uint8_t flags;
    int64_t time;               /* recording time */
    bool dot, dotdot;
    char name[NAME_MAX + 1];
    /* Rock Ridge */
    bool px, pn, tf, nm, re, zf;
    uint32_t mode, nlink, uid, gid;
    uint64_t rdev;
    int64_t mtime, atime, ctime;
    uint32_t cl, pl;            /* child / parent link extents, 0 if none */
    char *link;                 /* kmalloc'd symlink target, or NULL */
};

struct iso_ii;
#define IFS(ino) (((struct iso_ii *)(ino)->priv)->fs)
#define III(ino) ((struct iso_ii *)(ino)->priv)

/* super.c */
int iso_read(struct iso_fs *fs, uint64_t pos, void *dst, uint32_t len);
int64_t iso_time7(const uint8_t *t);
int64_t iso_time17(const uint8_t *t);

/* rock.c: fill r's Rock Ridge fields from the system use area of the
 * record at rec[0..len). */
void iso_rock(struct iso_fs *fs, const uint8_t *rec, uint32_t len, struct iso_rec *r);
bool iso_has_susp(const uint8_t *rec, uint32_t len, uint8_t *skip);

/* dir.c */
struct iso_dirpos {
    uint32_t extent, size;
    uint32_t off;               /* next record, from the start of the directory */
};
/* Next record at or after p->off: 1 with *r filled, 0 at the end, <0 on error.
 * p->off moves past it. */
int iso_next(struct iso_fs *fs, struct iso_dirpos *p, struct iso_rec *r);
void iso_rec_free(struct iso_rec *r);
struct inode *iso_iget(struct iso_fs *fs, struct iso_dirpos *p, struct iso_rec *r,
                       uint64_t parent, int *err);
struct inode *iso_root(struct iso_fs *fs, int *err);

extern const struct inode_ops iso_dir_iops, iso_file_iops, iso_link_iops;
extern const struct file_ops iso_dir_fops, iso_file_fops;

#endif
