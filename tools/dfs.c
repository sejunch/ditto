/*
 * dfs.c: a small reader and writer for DittoFS images (see dfs.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"
#include "tool.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t table[256];

uint32_t crc32c(const void *data, size_t n, uint32_t crc)
{
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
            table[i] = c;
        }
    const uint8_t *p = data;
    crc ^= 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

bool dfs_open(struct dfs *d, const char *path)
{
    d->fd = open(path, O_RDWR);
    if (d->fd < 0) return false;
    dfs_read_super(d);
    return true;
}

void dfs_close(struct dfs *d)
{
    if (d->fd >= 0) close(d->fd);
    d->fd = -1;
}

uint8_t *dfs_block(struct dfs *d, uint64_t n)
{
    uint8_t *b = xcalloc(DFS_BS, 1);
    ssize_t r = pread(d->fd, b, DFS_BS, (off_t)(n * DFS_BS));
    (void)r;
    return b;
}

void dfs_write_block(struct dfs *d, uint64_t n, const uint8_t *data)
{
    if (pwrite(d->fd, data, DFS_BS, (off_t)(n * DFS_BS)) != DFS_BS) die_errno("writing block %llu", (unsigned long long)n);
}

void dfs_read_super(struct dfs *d)
{
    uint8_t *b = dfs_block(d, 0);
    struct dfs_sb *s = &d->sb;
    memcpy(s->magic, b, 8);
    s->version = get32(b + 8), s->block_size = get32(b + 12), s->block_count = get64(b + 16);
    s->inode_count = get32(b + 24), s->free_inodes = get32(b + 28);
    uint64_t *q[] = {&s->free_blocks, &s->journal_start, &s->journal_blocks, &s->ibitmap_start, &s->ibitmap_blocks,
                     &s->bbitmap_start, &s->bbitmap_blocks, &s->itable_start, &s->itable_blocks, &s->data_start};
    for (int i = 0; i < 10; i++) *q[i] = get64(b + 32 + 8 * i);
    s->root_ino = get32(b + 112), s->state = get32(b + 116), s->orphan_head = get32(b + 120);
    s->mount_count = get32(b + 124);
    s->mkfs_time = get64(b + 128), s->mount_time = get64(b + 136), s->write_time = get64(b + 144);
    memcpy(s->uuid, b + 152, 16), memcpy(s->label, b + 168, 32), memcpy(s->creator, b + 200, 32);
    s->crc = get32(b + DFS_BS - 4);
    s->crc_ok = s->crc == crc32c(b, DFS_BS - 4, 0);
    free(b);
}

void dfs_put_super(struct dfs *d)
{
    uint8_t *b = dfs_block(d, 0);
    struct dfs_sb *s = &d->sb;
    memcpy(b, s->magic, 8);
    put32(b + 8, s->version), put32(b + 12, s->block_size), put64(b + 16, s->block_count);
    put32(b + 24, s->inode_count), put32(b + 28, s->free_inodes);
    uint64_t q[] = {s->free_blocks, s->journal_start, s->journal_blocks, s->ibitmap_start, s->ibitmap_blocks,
                    s->bbitmap_start, s->bbitmap_blocks, s->itable_start, s->itable_blocks, s->data_start};
    for (int i = 0; i < 10; i++) put64(b + 32 + 8 * i, q[i]);
    put32(b + 112, s->root_ino), put32(b + 116, s->state), put32(b + 120, s->orphan_head);
    put32(b + 124, s->mount_count);
    put64(b + 128, s->mkfs_time), put64(b + 136, s->mount_time), put64(b + 144, s->write_time);
    memcpy(b + 152, s->uuid, 16), memcpy(b + 168, s->label, 32), memcpy(b + 200, s->creator, 32);
    put32(b + DFS_BS - 4, crc32c(b, DFS_BS - 4, 0));
    dfs_write_block(d, 0, b);
    free(b);
    dfs_read_super(d);
}

static void islot(struct dfs *d, uint32_t n, uint64_t *blk, uint32_t *off)
{
    *blk = d->sb.itable_start + (n - 1) / (DFS_BS / DFS_ISZ);
    *off = ((n - 1) % (DFS_BS / DFS_ISZ)) * DFS_ISZ;
}

static uint32_t inode_crc(const uint8_t *raw, uint32_t n)
{
    uint8_t nb[4];
    put32(nb, n);
    return crc32c(raw, DFS_ISZ - 4, crc32c(nb, 4, 0));
}

struct dfs_inode dfs_inode(struct dfs *d, uint32_t n)
{
    uint64_t blk;
    uint32_t off;
    islot(d, n, &blk, &off);
    uint8_t *b = dfs_block(d, blk), *r = b + off;
    struct dfs_inode i;
    i.mode = get32(r), i.nlink = get32(r + 4), i.uid = get32(r + 8), i.gid = get32(r + 12);
    i.size = get64(r + 16), i.blocks = get64(r + 24);
    i.atime = get64(r + 32), i.mtime = get64(r + 40), i.ctime = get64(r + 48), i.btime = get64(r + 56);
    i.atime_ns = get32(r + 64), i.mtime_ns = get32(r + 68), i.ctime_ns = get32(r + 72), i.btime_ns = get32(r + 76);
    i.flags = get32(r + 80), i.generation = get32(r + 84), i.rdev = get64(r + 88);
    for (int k = 0; k < 15; k++) i.block[k] = get32(r + 96 + 4 * k);
    i.orphan_next = get32(r + 156);
    i.crc = get32(r + DFS_ISZ - 4);
    i.crc_ok = i.crc == inode_crc(r, n);
    free(b);
    return i;
}

void dfs_put_inode(struct dfs *d, uint32_t n, const struct dfs_inode *i, bool fix_crc)
{
    uint64_t blk;
    uint32_t off;
    islot(d, n, &blk, &off);
    uint8_t *b = dfs_block(d, blk), *r = b + off;
    put32(r, i->mode), put32(r + 4, i->nlink), put32(r + 8, i->uid), put32(r + 12, i->gid);
    put64(r + 16, i->size), put64(r + 24, i->blocks);
    put64(r + 32, i->atime), put64(r + 40, i->mtime), put64(r + 48, i->ctime), put64(r + 56, i->btime);
    put32(r + 64, i->atime_ns), put32(r + 68, i->mtime_ns), put32(r + 72, i->ctime_ns), put32(r + 76, i->btime_ns);
    put32(r + 80, i->flags), put32(r + 84, i->generation), put64(r + 88, i->rdev);
    for (int k = 0; k < 15; k++) put32(r + 96 + 4 * k, i->block[k]);
    put32(r + 156, i->orphan_next);
    if (fix_crc) put32(r + DFS_ISZ - 4, inode_crc(r, n));
    dfs_write_block(d, blk, b);
    free(b);
}

uint32_t dfs_bmap(struct dfs *d, const struct dfs_inode *ino, uint64_t idx)
{
    if (idx < DFS_NDIRECT) return ino->block[idx];
    idx -= DFS_NDIRECT;
    int level;
    uint32_t b;
    if (idx < DFS_PER) {
        level = 1, b = ino->block[DFS_IND];
    } else if (idx - DFS_PER < (uint64_t)DFS_PER * DFS_PER) {
        idx -= DFS_PER;
        level = 2, b = ino->block[DFS_DIND];
    } else {
        idx -= DFS_PER + (uint64_t)DFS_PER * DFS_PER;
        level = 3, b = ino->block[DFS_TIND];
    }
    while (level && b) {
        level--;
        uint8_t *blk = dfs_block(d, b);
        b = get32(blk + 4 * ((idx >> (10 * level)) & (DFS_PER - 1)));
        free(blk);
    }
    return b;
}

uint8_t *dfs_data(struct dfs *d, uint32_t n, size_t *len)
{
    struct dfs_inode ino = dfs_inode(d, n);
    if ((ino.mode & 0170000) == 0120000 && ino.blocks == 0) {
        uint8_t *t = xcalloc(61, 1);
        for (int k = 0; k < 15; k++) put32(t + 4 * k, ino.block[k]);
        *len = ino.size < 60 ? ino.size : 60;
        t[*len] = 0;
        return t;
    }
    uint64_t nb = (ino.size + DFS_BS - 1) / DFS_BS;
    uint8_t *out = xcalloc(nb * DFS_BS + 1, 1);
    for (uint64_t i = 0; i < nb; i++) {
        uint32_t b = dfs_bmap(d, &ino, i);
        if (!b) continue;
        uint8_t *blk = dfs_block(d, b);
        memcpy(out + i * DFS_BS, blk, DFS_BS);
        free(blk);
    }
    *len = ino.size;
    out[*len] = 0;
    return out;
}

struct dfs_ent *dfs_entries(struct dfs *d, uint32_t n, size_t *count)
{
    struct dfs_inode ino = dfs_inode(d, n);
    struct dfs_ent *out = NULL;
    *count = 0;
    for (uint64_t i = 0; i < ino.size / DFS_BS; i++) {
        uint32_t b = dfs_bmap(d, &ino, i);
        uint8_t *data = dfs_block(d, b);
        uint32_t off = 0;
        while (off < DFS_BS) {
            if (off + 8 > DFS_BS) break;
            uint32_t e_ino = get32(data + off), rec = get16(data + off + 4), nl = data[off + 6], typ = data[off + 7];
            if (rec < 8) break;
            size_t avail = DFS_BS - (off + 8), l = nl < avail ? nl : avail;
            out = xrealloc(out, (*count + 1) * sizeof *out);
            out[(*count)++] = (struct dfs_ent){b, off, e_ino, rec, typ, xstrndup((char *)data + off + 8, l)};
            off += rec;
        }
        free(data);
    }
    return out;
}

uint32_t dfs_find(struct dfs *d, uint32_t dir, const char *name)
{
    size_t n;
    struct dfs_ent *e = dfs_entries(d, dir, &n);
    uint32_t found = 0;
    for (size_t i = 0; i < n; i++) {
        if (e[i].ino && !strcmp(e[i].name, name)) found = e[i].ino;
        free(e[i].name);
    }
    free(e);
    return found;
}

uint32_t dfs_lookup(struct dfs *d, const char *path)
{
    uint32_t n = d->sb.root_ino;
    char *c = xstrdup(path), *save;
    for (char *part = strtok_r(c, "/", &save); part && n; part = strtok_r(NULL, "/", &save)) n = dfs_find(d, n, part);
    free(c);
    return n;
}

uint8_t *dfs_read(struct dfs *d, const char *path, size_t *len)
{
    uint32_t n = dfs_lookup(d, path);
    return n ? dfs_data(d, n, len) : NULL;
}

int dfs_bit(struct dfs *d, char which, uint64_t i)
{
    uint64_t start = which == 'i' ? d->sb.ibitmap_start : d->sb.bbitmap_start;
    uint8_t *b = dfs_block(d, start + i / (DFS_BS * 8));
    int v = (b[(i % (DFS_BS * 8)) / 8] >> (i % 8)) & 1;
    free(b);
    return v;
}

void dfs_set_bit(struct dfs *d, char which, uint64_t i, int v)
{
    uint64_t start = which == 'i' ? d->sb.ibitmap_start : d->sb.bbitmap_start;
    uint64_t blk = start + i / (DFS_BS * 8);
    uint8_t *b = dfs_block(d, blk);
    size_t j = (i % (DFS_BS * 8)) / 8;
    if (v) b[j] |= 1 << (i % 8);
    else b[j] &= ~(1 << (i % 8));
    dfs_write_block(d, blk, b);
    free(b);
}

void dfs_journal_commit(struct dfs *d, const uint64_t *homes, uint8_t *const *data, size_t n)
{
    uint8_t *js = dfs_block(d, d->sb.journal_start);
    uint32_t magic = get32(js), typ = get32(js + 4);
    uint64_t seq = get64(js + 8);
    free(js);
    if (magic != DFS_JMAGIC || typ != 1) die("the journal has no superblock");
    uint8_t *desc = xcalloc(DFS_BS, 1), *tags = xcalloc(n ? n : 1, 16);
    put32(desc, DFS_JMAGIC), put32(desc + 4, 2), put64(desc + 8, seq);
    for (size_t i = 0; i < n; i++) {
        put64(tags + 16 * i, homes[i]);
        put32(tags + 16 * i + 8, i == n - 1 ? 2 : 0);
        put32(tags + 16 * i + 12, crc32c(data[i], DFS_BS, 0));
    }
    put32(desc + 16, n);
    put32(desc + 20, crc32c(tags, 16 * n, 0));
    memcpy(desc + 24, tags, 16 * n);
    uint64_t j = d->sb.journal_start;
    dfs_write_block(d, j + 1, desc);
    for (size_t i = 0; i < n; i++) dfs_write_block(d, j + 2 + i, data[i]);
    uint8_t *commit = xcalloc(DFS_BS, 1);
    put32(commit, DFS_JMAGIC), put32(commit + 4, 3), put64(commit + 8, seq), put64(commit + 16, n), put64(commit + 24, 0);
    put32(commit + DFS_BS - 4, crc32c(commit, DFS_BS - 4, 0));
    dfs_write_block(d, j + 2 + n, commit);
    free(desc), free(tags), free(commit);
}
