/*
 * ntfs.h: NTFS, read-only: the file system of Windows disks.
 *
 * What a volume shows:
 *   files and directories by their long (Win32 or POSIX) names, matched
 *       without regard to case through the volume's $UpCase table; the
 *       8.3 short names are found by lookups but not listed;
 *   the data of each file: kept in its MFT record (resident), in
 *       clusters (run lists, fragmented or not), sparse, or compressed
 *       with LZNT1; runs spread over several records under an attribute
 *       list;
 *   hard links (one inode, several names), symbolic links and junctions
 *       (reparse points) as symlinks, WSL symlinks too;
 *   times from $STANDARD_INFORMATION.
 *
 * Not read: files encrypted with EFS (EACCES), alternate data streams,
 * security descriptors (everything is owned by root, 0755), and $LogFile:
 * a volume Windows didn't shut down cleanly (Fast Startup, hibernation)
 * is shown as it is on disk, with a warning.
 *
 * Inode numbers are MFT record numbers; the root directory is 5.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FS_NTFS_NTFS_H
#define FS_NTFS_NTFS_H

#include <kernel/bcache.h>
#include <kernel/block.h>
#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#define NTFS_IHASH 64
#define NTFS_ROOT 5
#define NTFS_FIRST_USER 16      /* records below this are the system's own */
#define NTFS_MAX_DEPTH 32       /* B-tree levels followed before calling it a loop */
#define NTFS_NAME_MAX 255       /* UTF-16 units */

/* attribute types */
#define AT_STANDARD_INFORMATION 0x10
#define AT_ATTRIBUTE_LIST       0x20
#define AT_FILE_NAME            0x30
#define AT_VOLUME_NAME          0x60
#define AT_VOLUME_INFORMATION   0x70
#define AT_DATA                 0x80
#define AT_INDEX_ROOT           0x90
#define AT_INDEX_ALLOCATION     0xA0
#define AT_BITMAP               0xB0
#define AT_REPARSE_POINT        0xC0
#define AT_END                  0xFFFFFFFFu

/* attribute header flags */
#define ATTR_COMPRESSED 0x0001
#define ATTR_ENCRYPTED  0x4000
#define ATTR_SPARSE     0x8000

/* file attributes */
#define FA_READONLY  0x0001
#define FA_REPARSE   0x0400
#define FA_DIR_INDEX 0x10000000  /* $FILE_NAME: the record holds a $I30 index */

/* record header flags */
#define MFT_IN_USE 0x0001
#define MFT_IS_DIR 0x0002

/* name spaces */
#define NS_POSIX 0
#define NS_WIN32 1
#define NS_DOS   2
#define NS_BOTH  3

/* index entry flags */
#define IE_SUBNODE 0x01
#define IE_LAST    0x02

/* reparse tags */
#define TAG_MOUNT_POINT 0xA0000003u
#define TAG_SYMLINK     0xA000000Cu
#define TAG_LX_SYMLINK  0xA000001Du

struct ntfs_run {
    uint64_t vcn;
    int64_t lcn;                /* -1: sparse */
    uint64_t len;
};

/* One attribute's value, put together from all its pieces. */
struct ntfs_stream {
    bool present, resident;
    uint8_t *value;             /* resident: a copy */
    uint32_t vlen;
    struct ntfs_run *runs;      /* non-resident */
    uint32_t nruns, cap;
    uint64_t next_vcn;          /* where the next piece must start */
    uint64_t size, init, alloc, comp;
    uint16_t flags;
    uint8_t cu;                 /* compression unit, log2 clusters */
};

struct ntfs_fs {
    struct blkdev *bd;
    struct super *sb;
    struct mutex lock;
    uint32_t bps, cs;           /* bytes per sector, per cluster */
    uint32_t rec_size, idx_size;
    uint64_t clusters, mft_lcn, mirr_lcn;
    struct ntfs_stream mft;     /* $MFT's $DATA */
    uint64_t nrecords;
    uint16_t *upcase;           /* NULL: ASCII only */
    uint32_t upcase_len;
    uint8_t major, minor;
    uint16_t vflags;
    bool free_known;
    uint64_t free;
    bool warned_efs;
    char label[128];
    struct deck ihash[NTFS_IHASH];
};

struct ntfs_ii {                /* inode->priv */
    struct ntfs_fs *fs;
    struct inode *vfs;
    struct deck_node hash;
    uint64_t recno;
    uint16_t seq;
    uint64_t parent;
    uint32_t fa;
    struct ntfs_stream data;    /* the unnamed $DATA */
    /* directories */
    uint8_t *iroot;             /* $INDEX_ROOT value */
    uint32_t iroot_len;
    uint32_t iblock;            /* index block size */
    uint32_t ivcn;              /* bytes per index VCN */
    struct ntfs_stream ialloc;  /* $INDEX_ALLOCATION:$I30 */
    uint8_t *ibitmap;
    uint32_t ibitmap_len;
    char *link;                 /* symlinks */
    /* the last compression unit read */
    uint8_t *cbuf;
    uint64_t cunit;
    bool cvalid;
};

#define NFS(ino) (((struct ntfs_ii *)(ino)->priv)->fs)
#define NII(ino) ((struct ntfs_ii *)(ino)->priv)

static inline uint16_t nt16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t nt32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint64_t nt64(const uint8_t *p) { return nt32(p) | (uint64_t)nt32(p + 4) << 32; }

/* super.c */
void ntfs_error(struct ntfs_fs *fs, const char *fmt, ...);
int ntfs_read_bytes(struct ntfs_fs *fs, uint64_t pos, void *dst, uint32_t len);
int64_t ntfs_time(uint64_t t, uint32_t *ns);

/* mft.c */
int ntfs_fixup(struct ntfs_fs *fs, uint8_t *b, uint32_t size, const char *magic, const char *what,
               uint64_t which);
int ntfs_read_record(struct ntfs_fs *fs, uint64_t recno, uint8_t *buf);
/* The attributes of record buf, one at a time: *off starts at 0; NULL at
 * the end, or with *err set. */
const uint8_t *ntfs_attr_next(struct ntfs_fs *fs, const uint8_t *buf, uint32_t *off, uint32_t *len,
                              int *err);
typedef int (*ntfs_attr_fn)(struct ntfs_fs *fs, const uint8_t *a, uint32_t len, void *ctx);
/* Call fn for each attribute of file recno, in its base record and any
 * extension records an attribute list names.  hdr (rec_size bytes, or
 * NULL) gets the base record. */
int ntfs_each_attr(struct ntfs_fs *fs, uint64_t recno, ntfs_attr_fn fn, void *ctx, uint8_t *hdr);
bool ntfs_attr_is(const uint8_t *a, uint32_t type, const char *ascii_name);
int ntfs_stream_add(struct ntfs_fs *fs, struct ntfs_stream *s, const uint8_t *a, uint32_t len,
                    uint64_t recno);
void ntfs_stream_free(struct ntfs_stream *s);
/* Bytes of a plain (not compressed) stream; past init or holes read as zeros. */
int ntfs_stream_read(struct ntfs_fs *fs, const struct ntfs_stream *s, uint64_t pos, void *dst,
                     uint32_t len);
/* The cluster behind vcn: -1 sparse, -2 past the runs. */
int64_t ntfs_vcn_to_lcn(const struct ntfs_stream *s, uint64_t vcn);
int ntfs_lznt1(const uint8_t *src, uint32_t slen, uint8_t *dst, uint32_t dlen);

/* index.c */
struct inode *ntfs_iget(struct ntfs_fs *fs, uint64_t ref, uint64_t parent, int *err);
int ntfs_name_utf8(const uint8_t *u16, int n, char *out, size_t cap);

extern const struct inode_ops ntfs_dir_iops, ntfs_file_iops, ntfs_link_iops;
extern const struct file_ops ntfs_dir_fops, ntfs_file_fops;

#endif
