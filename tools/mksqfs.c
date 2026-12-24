/*
 * mksqfs: a SquashFS 4.0 image of a folder, with nothing compressed.
 *
 *   mksqfs DIR OUT [--prefix=FILE] [--mtime=SECONDS]
 *
 * The build machine has no mksquashfs; the AppImage and FUSE tests
 * (tools/appimagetest.c, tools/fusetest.c) need SquashFS images, so this
 * writes them.  The image is what mksquashfs makes with -noI -noD -noF
 * -no-fragments -no-xattrs -all-root: data blocks and metadata stored
 * uncompressed (marked so in every block, which every reader honours
 * whatever the compressor says), no fragments, no export table, every
 * file root's.  Directories, regular files and symbolic links are kept
 * (other kinds are skipped, with a word); names are sorted as readers
 * expect.
 *
 * --prefix=FILE puts FILE first and the image right after it (offsets in
 * the image stay relative to its own start, as SquashFS readers given an
 * offset expect): an AppImage is its runtime followed by its image.  The
 * result keeps FILE's execute bits.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK_SIZE 131072u
#define BLOCK_LOG 17
#define META 8192u
#define UNCOMPRESSED_META 0x8000u
#define UNCOMPRESSED_BLOCK (1u << 24)
#define MIN(a, b) ((a) < (b) ? (a) : (b))

enum { T_DIR = 1, T_FILE = 2, T_SYMLINK = 3, T_LDIR = 8 };

/* Flags: inodes, data, fragments, ids uncompressed; no fragments; no xattrs. */
#define FLAGS (0x0001 | 0x0002 | 0x0008 | 0x0010 | 0x0200 | 0x0800)

static FILE *out;
static uint64_t pos;                /* bytes of the image written so far */
static uint64_t base;               /* where the image starts in OUT (after the prefix) */
static struct buf itable, dtable;   /* uncompressed inode and directory tables */
static uint32_t ninodes;
static int64_t fixed_mtime = -1;

struct ent {
    char *name;
    uint32_t inode_number;
    uint64_t ref_pos;               /* the inode's place in the uncompressed inode table */
    uint16_t type;                  /* basic type for directory entries */
};

static void emit(const void *p, size_t n)
{
    if (n && fwrite(p, 1, n, out) != n) die_errno("write");
    pos += n;
}

static uint32_t mtime_of(const struct stat *st)
{
    return (uint32_t)(fixed_mtime >= 0 ? fixed_mtime : st->st_mtime);
}

/* A metadata reference: the on-disk start of the block that holds
   logical position p of a table, and the offset in that block. */
static uint64_t meta_block(uint64_t p) { return p / META * (META + 2); }
static uint64_t inode_ref(uint64_t p) { return meta_block(p) << 16 | (p % META); }

static void inode_header(struct buf *b, uint16_t type, const struct stat *st, uint32_t number)
{
    uint8_t h[16];
    put16(h, type);
    put16(h + 2, (uint16_t)(st->st_mode & 07777));
    put16(h + 4, 0);                /* uid: id table entry 0 (root) */
    put16(h + 6, 0);
    put32(h + 8, mtime_of(st));
    put32(h + 12, number);
    buf_add(b, h, sizeof h);
}

static int cmp_ent(const void *a, const void *b)
{
    return strcmp(((const struct ent *)a)->name, ((const struct ent *)b)->name);
}

/* A file's data blocks, then its inode. */
static void add_file(const char *path, const struct stat *st, struct ent *e)
{
    uint64_t size = (uint64_t)st->st_size;
    if (size >= 0xFFFFFFFFull) die("%s: too large for a basic inode", path);
    uint32_t nblocks = (uint32_t)((size + BLOCK_SIZE - 1) / BLOCK_SIZE);
    uint32_t *sizes = xcalloc(nblocks ? nblocks : 1, sizeof *sizes);
    uint64_t start = pos;
    if (size) {
        FILE *f = fopen(path, "rb");
        if (!f) die_errno("%s", path);
        uint8_t *blk = xmalloc(BLOCK_SIZE);
        for (uint32_t i = 0; i < nblocks; i++) {
            size_t want = (size_t)MIN((uint64_t)BLOCK_SIZE, size - (uint64_t)i * BLOCK_SIZE);
            if (fread(blk, 1, want, f) != want) die("%s: changed while read", path);
            emit(blk, want);
            sizes[i] = (uint32_t)want | UNCOMPRESSED_BLOCK;
        }
        free(blk);
        fclose(f);
    }
    e->inode_number = ++ninodes;
    e->ref_pos = itable.len;
    e->type = T_FILE;
    inode_header(&itable, T_FILE, st, e->inode_number);
    uint8_t f[16];
    put32(f, size ? (uint32_t)start : 0);
    put32(f + 4, 0xFFFFFFFFu);     /* no fragment */
    put32(f + 8, 0);
    put32(f + 12, (uint32_t)size);
    buf_add(&itable, f, sizeof f);
    for (uint32_t i = 0; i < nblocks; i++) {
        uint8_t s[4];
        put32(s, sizes[i]);
        buf_add(&itable, s, 4);
    }
    free(sizes);
}

static void add_symlink(const char *path, const struct stat *st, struct ent *e)
{
    char target[4096];
    ssize_t n = readlink(path, target, sizeof target);
    if (n < 0 || n == (ssize_t)sizeof target) die_errno("%s", path);
    e->inode_number = ++ninodes;
    e->ref_pos = itable.len;
    e->type = T_SYMLINK;
    inode_header(&itable, T_SYMLINK, st, e->inode_number);
    uint8_t s[8];
    put32(s, 1);
    put32(s + 4, (uint32_t)n);
    buf_add(&itable, s, sizeof s);
    buf_add(&itable, target, (size_t)n);
}

/* A directory: its children first, then its listing, then its inode.
   parent is filled in afterwards (it is not known yet): the inode's
   place is returned through e, its parent field's place through *pfix. */
static void add_dir(const char *path, const struct stat *st, struct ent *e, uint64_t *pfix)
{
    DIR *d = opendir(path);
    if (!d) die_errno("%s", path);
    struct ent *kids = NULL;
    size_t n = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (n == cap) kids = xrealloc(kids, (cap = cap ? cap * 2 : 16) * sizeof *kids);
        kids[n++] = (struct ent){ .name = xstrdup(de->d_name) };
    }
    closedir(d);
    qsort(kids, n, sizeof *kids, cmp_ent);
    uint64_t *fix = xcalloc(n ? n : 1, sizeof *fix);
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        char *p = xasprintf("%s/%s", path, kids[i].name);
        struct stat cs;
        if (lstat(p, &cs)) die_errno("%s", p);
        fix[kept] = 0;
        if (S_ISDIR(cs.st_mode)) add_dir(p, &cs, &kids[i], &fix[kept]);
        else if (S_ISREG(cs.st_mode)) add_file(p, &cs, &kids[i]);
        else if (S_ISLNK(cs.st_mode)) add_symlink(p, &cs, &kids[i]);
        else {
            fprintf(stderr, "mksqfs: %s: not a file, folder or link; left out\n", p);
            free(kids[i].name);
            free(p);
            continue;
        }
        kids[kept++] = kids[i];
        free(p);
    }
    n = kept;
    /* The listing: headers of up to 256 entries whose inodes share one
       metadata block (and numbers within reach of the header's). */
    uint64_t list_pos = dtable.len;
    for (size_t i = 0; i < n;) {
        uint64_t blk = meta_block(kids[i].ref_pos);
        size_t j = i;
        while (j < n && j - i < 256 && meta_block(kids[j].ref_pos) == blk &&
               (int64_t)kids[j].inode_number - (int64_t)kids[i].inode_number < 32767 &&
               (int64_t)kids[j].inode_number - (int64_t)kids[i].inode_number > -32767)
            j++;
        uint8_t h[12];
        put32(h, (uint32_t)(j - i - 1));
        put32(h + 4, (uint32_t)blk);
        put32(h + 8, kids[i].inode_number);
        buf_add(&dtable, h, sizeof h);
        for (size_t k = i; k < j; k++) {
            size_t nl = strlen(kids[k].name);
            if (nl > 256) die("%s/%s: name too long", path, kids[k].name);
            uint8_t en[8];
            put16(en, (uint16_t)(kids[k].ref_pos % META));
            put16(en + 2, (uint16_t)(int16_t)((int64_t)kids[k].inode_number - (int64_t)kids[i].inode_number));
            put16(en + 4, kids[k].type);
            put16(en + 6, (uint16_t)(nl - 1));
            buf_add(&dtable, en, sizeof en);
            buf_add(&dtable, kids[k].name, nl);
        }
        i = j;
    }
    uint64_t list_size = dtable.len - list_pos + 3;
    uint32_t nsub = 0;
    for (size_t i = 0; i < n; i++) nsub += kids[i].type == T_DIR;
    e->inode_number = ++ninodes;
    e->ref_pos = itable.len;
    e->type = T_DIR;
    /* the children's ".." */
    for (size_t i = 0; i < n; i++)
        if (fix[i]) put32(itable.data + fix[i], e->inode_number);
    if (list_size <= 0xFFFF) {
        inode_header(&itable, T_DIR, st, e->inode_number);
        uint8_t b[16];
        put32(b, (uint32_t)meta_block(list_pos));
        put32(b + 4, 2 + nsub);
        put16(b + 8, (uint16_t)list_size);
        put16(b + 10, (uint16_t)(list_pos % META));
        put32(b + 12, 0);
        *pfix = itable.len + 12;
        buf_add(&itable, b, sizeof b);
    } else {
        inode_header(&itable, T_LDIR, st, e->inode_number);
        uint8_t b[24];
        put32(b, 2 + nsub);
        put32(b + 4, (uint32_t)list_size);
        put32(b + 8, (uint32_t)meta_block(list_pos));
        put32(b + 12, 0);
        put16(b + 16, 0);           /* no index */
        put16(b + 18, (uint16_t)(list_pos % META));
        put32(b + 20, 0xFFFFFFFFu); /* no xattrs */
        *pfix = itable.len + 12;
        buf_add(&itable, b, sizeof b);
    }
    for (size_t i = 0; i < n; i++) free(kids[i].name);
    free(kids);
    free(fix);
}

/* A table as metadata blocks: 8 KiB pieces, each after its header. */
static void emit_meta(const struct buf *b)
{
    for (size_t at = 0; at < b->len; at += META) {
        size_t n = MIN((size_t)META, b->len - at);
        uint8_t h[2];
        put16(h, (uint16_t)(n | UNCOMPRESSED_META));
        emit(h, 2);
        emit(b->data + at, n);
    }
}

int main(int argc, char **argv)
{
    tool_name = "mksqfs";
    const char *dir = NULL, *dst = NULL, *prefix = NULL;
    for (int i = 1; i < argc; i++) {
        if (starts_with(argv[i], "--prefix=")) prefix = argv[i] + 9;
        else if (starts_with(argv[i], "--mtime=")) fixed_mtime = strtoll(argv[i] + 8, NULL, 10);
        else if (!dir) dir = argv[i];
        else if (!dst) dst = argv[i];
        else die("usage: mksqfs DIR OUT [--prefix=FILE] [--mtime=SECONDS]");
    }
    if (!dir || !dst) die("usage: mksqfs DIR OUT [--prefix=FILE] [--mtime=SECONDS]");
    struct stat rs;
    if (stat(dir, &rs) || !S_ISDIR(rs.st_mode)) die("%s: not a folder", dir);
    out = fopen(dst, "wb");
    if (!out) die_errno("%s", dst);
    mode_t mode = 0644;
    if (prefix) {
        size_t n;
        uint8_t *p = read_file(prefix, &n);
        if (fwrite(p, 1, n, out) != n) die_errno("write");
        struct stat ps;
        if (stat(prefix, &ps) == 0) mode = ps.st_mode & 0777;
        free(p);
        base = n;
    }
    uint8_t sb[96] = {0};
    emit(sb, sizeof sb);            /* written again at the end */
    struct ent root = {0};
    uint64_t root_fix = 0;
    add_dir(dir, &rs, &root, &root_fix);
    put32(itable.data + root_fix, ninodes + 1);     /* mksquashfs's parent for the root */
    uint64_t inode_start = pos;
    emit_meta(&itable);
    uint64_t dir_start = pos;
    emit_meta(&dtable);
    uint64_t frag_start = pos;      /* no fragments: an empty table */
    uint64_t ids_block = pos;
    struct buf ids = {0};
    uint8_t zero[4] = {0};
    buf_add(&ids, zero, 4);         /* one id: root */
    emit_meta(&ids);
    uint64_t id_start = pos;
    uint8_t ptr[8];
    put64(ptr, ids_block);
    emit(ptr, 8);
    uint64_t used = pos;
    /* mksquashfs pads to 4 KiB */
    uint8_t pad[4096] = {0};
    if (pos % 4096) emit(pad, 4096 - pos % 4096);

    put32(sb, 0x73717368);          /* "hsqs" */
    put32(sb + 4, ninodes);
    put32(sb + 8, (uint32_t)(fixed_mtime >= 0 ? fixed_mtime : rs.st_mtime));
    put32(sb + 12, BLOCK_SIZE);
    put32(sb + 16, 0);              /* fragments */
    put16(sb + 20, 1);              /* compressor: gzip (never used: nothing is compressed) */
    put16(sb + 22, BLOCK_LOG);
    put16(sb + 24, FLAGS);
    put16(sb + 26, 1);              /* ids */
    put16(sb + 28, 4);
    put16(sb + 30, 0);
    put64(sb + 32, inode_ref(root.ref_pos));
    put64(sb + 40, used);
    put64(sb + 48, id_start);
    put64(sb + 56, ~0ULL);          /* no xattr table */
    put64(sb + 64, inode_start);
    put64(sb + 72, dir_start);
    put64(sb + 80, frag_start);
    put64(sb + 88, ~0ULL);          /* not exportable */
    if (fseek(out, (long)base, SEEK_SET) || fwrite(sb, 1, sizeof sb, out) != sizeof sb) die_errno("write");
    if (fclose(out)) die_errno("%s", dst);
    if (prefix && chmod(dst, mode)) die_errno("chmod %s", dst);
    printf("mksqfs: %s: %u inodes, %llu bytes\n", dst, ninodes, (unsigned long long)used);
    return 0;
}
