/*
 * mft.c: MFT records, their attributes, attribute lists, run lists, and
 * reading attribute values, LZNT1-compressed ones included.
 *
 * Everything read from the disk is checked before it is used: offsets
 * and lengths against the record or block holding them, runs against
 * the volume, attribute list entries against the records they name.  A
 * damaged structure gives EIO and a message naming the record.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>

/* ---- update sequence arrays ---- */

int ntfs_fixup(struct ntfs_fs *fs, uint8_t *b, uint32_t size, const char *magic, const char *what,
               uint64_t which)
{
    if (memcmp(b, magic, 4) != 0) {
        ntfs_error(fs, "%s %lu: no \"%s\" signature", what, (unsigned long)which, magic);
        return -EIO;
    }
    uint32_t off = nt16(b + 4), cnt = nt16(b + 6);
    uint32_t stride = 512;
    if (cnt < 2 || (cnt - 1) * stride != size || off + 2 * cnt > size || (off & 1)) {
        ntfs_error(fs, "%s %lu: bad update sequence array (offset %u, %u entries)", what,
                   (unsigned long)which, off, cnt);
        return -EIO;
    }
    uint16_t usn = nt16(b + off);
    for (uint32_t i = 1; i < cnt; i++) {
        uint8_t *end = b + i * stride - 2;
        if (nt16(end) != usn) {
            ntfs_error(fs, "%s %lu: torn write (sector %u doesn't match the update sequence)", what,
                       (unsigned long)which, i - 1);
            return -EIO;
        }
        end[0] = b[off + 2 * i];
        end[1] = b[off + 2 * i + 1];
    }
    return 0;
}

/* ---- records ---- */

int ntfs_read_record(struct ntfs_fs *fs, uint64_t recno, uint8_t *buf)
{
    if (recno >= fs->nrecords) {
        ntfs_error(fs, "record %lu is past the end of the MFT", (unsigned long)recno);
        return -EIO;
    }
    int r = ntfs_stream_read(fs, &fs->mft, recno * fs->rec_size, buf, fs->rec_size);
    if (r) return r;
    if ((r = ntfs_fixup(fs, buf, fs->rec_size, "FILE", "record", recno))) return r;
    uint32_t used = nt32(buf + 24), first = nt16(buf + 20);
    if (used > fs->rec_size || first < 42 || first + 8 > used || (first & 7)) {
        ntfs_error(fs, "record %lu: bad header (attributes at %u, %u bytes used)",
                   (unsigned long)recno, first, used);
        return -EIO;
    }
    return 0;
}

const uint8_t *ntfs_attr_next(struct ntfs_fs *fs, const uint8_t *buf, uint32_t *off, uint32_t *len,
                              int *err)
{
    uint32_t used = nt32(buf + 24);
    uint32_t p = *off ? *off : nt16(buf + 20);
    *err = 0;
    if (p + 4 > used) goto bad;
    if (nt32(buf + p) == AT_END) return NULL;
    if (p + 16 > used) goto bad;
    uint32_t n = nt32(buf + p + 4);
    bool nonres = buf[p + 8];
    if (n < (nonres ? 64u : 24u) || p + n > used || (n & 7)) goto bad;
    uint32_t nlen = buf[p + 9], noff = nt16(buf + p + 10);
    if (nlen && (noff + 2 * nlen > n)) goto bad;
    if (!nonres) {
        uint32_t vlen = nt32(buf + p + 16), voff = nt16(buf + p + 20);
        if (voff + vlen > n || voff + vlen < voff) goto bad;
    } else {
        uint32_t roff = nt16(buf + p + 32);
        if (roff >= n) goto bad;
    }
    *off = p + n;
    *len = n;
    return buf + p;
bad:
    ntfs_error(fs, "record %lu: an attribute runs past the record", (unsigned long)nt32(buf + 44));
    *err = -EIO;
    return NULL;
}

/* Does attribute a have this type and (ASCII) name, "" for unnamed? */
bool ntfs_attr_is(const uint8_t *a, uint32_t type, const char *name)
{
    if (nt32(a) != type) return false;
    uint32_t nlen = a[9];
    if (nlen != strlen(name)) return false;
    const uint8_t *n = a + nt16(a + 10);
    for (uint32_t i = 0; i < nlen; i++)
        if (nt16(n + 2 * i) != (uint8_t)name[i]) return false;
    return true;
}

/* An attribute list's entries, checked: 1 with fields set, 0 at the end. */
struct alist_pos {
    const uint8_t *data;
    uint32_t len, off;
};

static int alist_next(struct ntfs_fs *fs, uint64_t recno, struct alist_pos *p, uint32_t *type,
                      uint64_t *ref, uint16_t *id)
{
    if (p->off >= p->len) return 0;
    if (p->off + 26 > p->len) goto bad;
    const uint8_t *e = p->data + p->off;
    uint32_t n = nt16(e + 4);
    if (n < 26 || p->off + n > p->len || e[7] + 2u * e[6] > n) goto bad;
    *type = nt32(e);
    *ref = nt64(e + 16);
    *id = nt16(e + 24);
    p->off += n;
    return 1;
bad:
    ntfs_error(fs, "record %lu: damaged attribute list", (unsigned long)recno);
    return -EIO;
}

/* Find the attribute with this id in record buf. */
static const uint8_t *by_id(struct ntfs_fs *fs, const uint8_t *buf, uint32_t type, uint16_t id,
                            uint32_t *len, int *err)
{
    uint32_t off = 0;
    const uint8_t *a;
    while ((a = ntfs_attr_next(fs, buf, &off, len, err)))
        if (nt32(a) == type && nt16(a + 14) == id) return a;
    return NULL;
}

int ntfs_each_attr(struct ntfs_fs *fs, uint64_t recno, ntfs_attr_fn fn, void *ctx, uint8_t *hdr)
{
    uint8_t *base = kmalloc(fs->rec_size);
    uint8_t *ext = kmalloc(fs->rec_size);
    struct ntfs_stream list = { 0 };
    uint8_t *ldata = NULL;
    int r = -ENOMEM;
    if (!base || !ext) goto out;
    if ((r = ntfs_read_record(fs, recno, base))) goto out;
    if (!(nt16(base + 22) & MFT_IN_USE)) {
        ntfs_error(fs, "record %lu is not in use, but a directory names it", (unsigned long)recno);
        r = -EIO;
        goto out;
    }
    if (nt64(base + 32)) {
        ntfs_error(fs, "record %lu is an extension record, but a directory names it",
                   (unsigned long)recno);
        r = -EIO;
        goto out;
    }
    if (hdr) memcpy(hdr, base, fs->rec_size);
    uint32_t off = 0, len;
    const uint8_t *a;
    bool has_list = false;
    while ((a = ntfs_attr_next(fs, base, &off, &len, &r))) {
        if (nt32(a) == AT_ATTRIBUTE_LIST) {
            if ((r = ntfs_stream_add(fs, &list, a, len, recno))) goto out;
            has_list = true;
        }
    }
    if (r) goto out;
    if (!has_list) {
        off = 0;
        while ((a = ntfs_attr_next(fs, base, &off, &len, &r)))
            if ((r = fn(fs, a, len, ctx))) goto out;
        goto out;
    }
    /* Read the whole list: it can live in clusters of its own. */
    uint32_t llen;
    if (list.resident) {
        ldata = list.value;
        list.value = NULL;
        llen = list.vlen;
    } else {
        if (list.size > 1024 * 1024) { r = -EIO; goto out; }
        llen = (uint32_t)list.size;
        ldata = kmalloc(llen ? llen : 1);
        if (!ldata) { r = -ENOMEM; goto out; }
        if ((r = ntfs_stream_read(fs, &list, 0, ldata, llen))) goto out;
    }
    struct alist_pos p = { ldata, llen, 0 };
    uint64_t ext_no = ~0ull;
    uint32_t type;
    uint64_t ref;
    uint16_t id;
    while ((r = alist_next(fs, recno, &p, &type, &ref, &id)) > 0) {
        uint64_t rn = ref & 0xFFFFFFFFFFFFull;
        const uint8_t *buf = base;
        if (rn != recno) {
            if (rn != ext_no) {
                ext_no = ~0ull;
                if ((r = ntfs_read_record(fs, rn, ext))) goto out;
                if ((nt64(ext + 32) & 0xFFFFFFFFFFFFull) != recno || !(nt16(ext + 22) & MFT_IN_USE)) {
                    ntfs_error(fs, "record %lu: its attribute list names record %lu, which "
                               "belongs elsewhere", (unsigned long)recno, (unsigned long)rn);
                    r = -EIO;
                    goto out;
                }
                ext_no = rn;
            }
            buf = ext;
        }
        a = by_id(fs, buf, type, id, &len, &r);
        if (r) goto out;
        if (!a) {
            ntfs_error(fs, "record %lu: its attribute list names an attribute record %lu "
                       "doesn't hold", (unsigned long)recno, (unsigned long)rn);
            r = -EIO;
            goto out;
        }
        if ((r = fn(fs, a, len, ctx))) goto out;
    }
out:
    if (ldata) kfree(ldata);
    ntfs_stream_free(&list);
    kfree(base);
    kfree(ext);
    return r;
}

/* ---- run lists ---- */

static int add_run(struct ntfs_stream *s, uint64_t vcn, int64_t lcn, uint64_t len)
{
    if (s->nruns && s->runs[s->nruns - 1].lcn >= 0 && lcn >= 0 &&
        s->runs[s->nruns - 1].lcn + (int64_t)s->runs[s->nruns - 1].len == lcn &&
        s->runs[s->nruns - 1].vcn + s->runs[s->nruns - 1].len == vcn) {
        s->runs[s->nruns - 1].len += len;
        return 0;
    }
    if (s->nruns == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 8;
        struct ntfs_run *r = kmalloc(sizeof *r * cap);
        if (!r) return -ENOMEM;
        if (s->nruns) memcpy(r, s->runs, sizeof *r * s->nruns);
        kfree(s->runs);
        s->runs = r;
        s->cap = cap;
    }
    s->runs[s->nruns++] = (struct ntfs_run){ vcn, lcn, len };
    return 0;
}

int ntfs_stream_add(struct ntfs_fs *fs, struct ntfs_stream *s, const uint8_t *a, uint32_t len,
                    uint64_t recno)
{
    if (!a[8]) {
        if (s->present) {
            ntfs_error(fs, "record %lu: an attribute appears twice", (unsigned long)recno);
            return -EIO;
        }
        uint32_t vlen = nt32(a + 16), voff = nt16(a + 20);
        s->value = kmalloc(vlen ? vlen : 1);
        if (!s->value) return -ENOMEM;
        memcpy(s->value, a + voff, vlen);
        s->vlen = vlen;
        s->size = s->init = s->alloc = vlen;
        s->present = s->resident = true;
        s->flags = nt16(a + 12);
        return 0;
    }
    uint64_t start = nt64(a + 16), last = nt64(a + 24);
    if (s->present && (s->resident || start != s->next_vcn)) goto bad;
    if (!s->present) {
        if (start != 0) goto bad;
        s->present = true;
        s->flags = nt16(a + 12);
        s->cu = a[34];
        s->alloc = nt64(a + 40);
        s->size = nt64(a + 48);
        s->init = nt64(a + 56);
        s->comp = (s->flags & (ATTR_COMPRESSED | ATTR_SPARSE)) && len >= 72 ? nt64(a + 64) : s->alloc;
        if (s->init > s->size || s->size > s->alloc) goto bad;
    }
    if (last + 1 < start) goto bad;
    const uint8_t *p = a + nt16(a + 32), *end = a + len;
    uint64_t vcn = start;
    int64_t lcn = 0;
    while (p < end && *p) {
        uint32_t lb = *p & 15, ob = *p >> 4;
        if (!lb || lb > 8 || ob > 8 || p + 1 + lb + ob > end) goto bad;
        uint64_t n = 0;
        for (uint32_t i = 0; i < lb; i++) n |= (uint64_t)p[1 + i] << (8 * i);
        int64_t lc = -1;
        if (ob) {
            uint64_t d = 0;
            for (uint32_t i = 0; i < ob; i++) d |= (uint64_t)p[1 + lb + i] << (8 * i);
            if (ob < 8 && (d >> (8 * ob - 1)) & 1) d |= ~0ull << (8 * ob);
            lcn += (int64_t)d;
            lc = lcn;
            if (lcn < 0 || (uint64_t)lcn >= fs->clusters || n > fs->clusters - (uint64_t)lcn) {
                ntfs_error(fs, "record %lu: a run points outside the volume (cluster %ld)",
                           (unsigned long)recno, (long)lcn);
                return -EIO;
            }
        }
        if (!n || vcn + n - 1 > last) goto bad;
        int r = add_run(s, vcn, lc, n);
        if (r) return r;
        vcn += n;
        p += 1 + lb + ob;
    }
    if (p >= end) goto bad;
    if (vcn != last + 1) goto bad;
    s->next_vcn = vcn;
    return 0;
bad:
    ntfs_error(fs, "record %lu: damaged run list", (unsigned long)recno);
    return -EIO;
}

void ntfs_stream_free(struct ntfs_stream *s)
{
    kfree(s->value);
    kfree(s->runs);
    memset(s, 0, sizeof *s);
}

int64_t ntfs_vcn_to_lcn(const struct ntfs_stream *s, uint64_t vcn)
{
    uint32_t lo = 0, hi = s->nruns;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const struct ntfs_run *r = &s->runs[mid];
        if (vcn < r->vcn) hi = mid;
        else if (vcn >= r->vcn + r->len) lo = mid + 1;
        else return r->lcn < 0 ? -1 : r->lcn + (int64_t)(vcn - r->vcn);
    }
    return -2;
}

int ntfs_stream_read(struct ntfs_fs *fs, const struct ntfs_stream *s, uint64_t pos, void *dst,
                     uint32_t len)
{
    uint8_t *out = dst;
    if (s->resident) {
        for (uint32_t i = 0; i < len; i++) out[i] = pos + i < s->vlen ? s->value[pos + i] : 0;
        return 0;
    }
    while (len) {
        uint64_t vcn = pos / fs->cs;
        uint32_t in = (uint32_t)(pos % fs->cs);
        uint32_t n = MIN(len, fs->cs - in);
        if (pos >= s->init) {
            memset(out, 0, len);
            return 0;
        }
        if (pos + n > s->init) n = (uint32_t)(s->init - pos);
        int64_t lcn = ntfs_vcn_to_lcn(s, vcn);
        if (lcn == -2) {
            ntfs_error(fs, "data at byte %lu has no run", (unsigned long)pos);
            return -EIO;
        }
        if (lcn == -1) memset(out, 0, n);
        else {
            int r = ntfs_read_bytes(fs, (uint64_t)lcn * fs->cs + in, out, n);
            if (r) return r;
        }
        out += n;
        pos += n;
        len -= n;
    }
    return 0;
}

/* ---- LZNT1 ---- */

/* Decompress one compression unit: chunks of at most 4096 bytes each, a
 * 2-byte header before each (size - 3 in the low 12 bits, bit 15 set when
 * compressed).  Whatever the chunks don't fill reads as zeros. */
int ntfs_lznt1(const uint8_t *src, uint32_t slen, uint8_t *dst, uint32_t dlen)
{
    uint32_t sp = 0, dp = 0;
    while (sp + 2 <= slen && dp < dlen) {
        uint32_t h = nt16(src + sp);
        if (!h) break;
        uint32_t cend = sp + (h & 0xFFF) + 3;
        if (cend > slen) return -EIO;
        sp += 2;
        uint32_t cstart = dp, cmax = MIN(dlen, cstart + 4096);
        if (!(h & 0x8000)) {
            uint32_t n = MIN(cend - sp, cmax - dp);
            memcpy(dst + dp, src + sp, n);
            dp += n;
            sp = cend;
        } else {
            while (sp < cend) {
                uint8_t fl = src[sp++];
                for (int bit = 0; bit < 8 && sp < cend; bit++) {
                    if (!(fl >> bit & 1)) {
                        if (dp >= cmax) return -EIO;
                        dst[dp++] = src[sp++];
                        continue;
                    }
                    if (sp + 2 > cend) return -EIO;
                    uint32_t pt = nt16(src + sp);
                    sp += 2;
                    uint32_t pos = dp - cstart;
                    if (!pos) return -EIO;
                    uint32_t lg = 0;
                    for (uint32_t i = pos - 1; i >= 0x10; i >>= 1) lg++;
                    uint32_t back = (pt >> (12 - lg)) + 1;
                    uint32_t n = (pt & (0xFFFu >> lg)) + 3;
                    if (back > pos || dp + n > cmax) return -EIO;
                    while (n--) {
                        dst[dp] = dst[dp - back];
                        dp++;
                    }
                }
            }
        }
        if (dp < cmax) memset(dst + dp, 0, cmax - dp);
        dp = cmax;
    }
    if (dp < dlen) memset(dst + dp, 0, dlen - dp);
    return 0;
}
