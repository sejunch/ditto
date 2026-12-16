/*
 * rock.c: Rock Ridge (RRIP 1.09/1.10/1.12) over SUSP.
 *
 * A directory record may end in a system use area: entries of a two-
 * letter signature, a length and a version.  CE points to a continuation
 * area elsewhere on the disc.  Understood here:
 *   SP  SUSP is in use (root "." only), with bytes to skip per area
 *   CE  continuation area          ST  end of the entries
 *   PX  mode, links, owner, group  PN  device number
 *   NM  name (may be split)        SL  symlink target (may be split)
 *   TF  times                      ZF  zisofs compression (reported)
 *   CL  a relocated directory lives at this extent
 *   PL  the real parent of a relocated directory
 *   RE  this is the relocated copy: hide it from its parent
 *
 * SPDX-License-Identifier: MIT
 */
#include "iso.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>

#define MAX_CONTINUATIONS 16
#define LINK_MAX 4095

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* Offset of the system use area in a directory record. */
static uint32_t su_start(const uint8_t *rec)
{
    uint32_t n = rec[32];
    uint32_t off = 33 + n;
    if (off & 1) off++;
    return off;
}

bool iso_has_susp(const uint8_t *rec, uint32_t len, uint8_t *skip)
{
    uint32_t off = su_start(rec);
    if (off + 7 > len) return false;
    const uint8_t *e = rec + off;
    if (e[0] == 'S' && e[1] == 'P' && e[2] >= 7 && e[4] == 0xBE && e[5] == 0xEF) {
        *skip = e[6];
        return true;
    }
    return false;
}

struct sl_state {
    char *buf;
    uint32_t len;
    bool more;          /* the last component continues in the next SL */
};

static void sl_add(struct sl_state *s, const char *p, uint32_t n)
{
    if (!s->buf || s->len + n > LINK_MAX) return;
    memcpy(s->buf + s->len, p, n);
    s->len += n;
}

static void parse_sl(struct sl_state *s, const uint8_t *d, uint32_t n)
{
    /* d[0] = flags (continue), then components: flags, len, bytes */
    if (!s->buf) {
        s->buf = kmalloc(LINK_MAX + 1);
        if (!s->buf) return;
        s->len = 0;
        s->more = false;
    }
    uint32_t i = 1;
    while (i + 2 <= n) {
        uint8_t cf = d[i], cl = d[i + 1];
        if (i + 2 + cl > n) break;
        const char *c = (const char *)d + i + 2;
        /* separator unless continuing a component or starting at the root */
        if (!s->more && s->len && !(s->len == 1 && s->buf[0] == '/')) sl_add(s, "/", 1);
        if (cf & 0x08) {
            s->len = 0;
            sl_add(s, "/", 1);
        } else if (cf & 0x02) sl_add(s, ".", 1);
        else if (cf & 0x04) sl_add(s, "..", 2);
        else sl_add(s, c, cl);
        s->more = cf & 0x01;
        i += 2 + cl;
    }
}

static int64_t tf_time(const uint8_t *p, bool lng)
{
    return lng ? iso_time17(p) : iso_time7(p);
}

void iso_rock(struct iso_fs *fs, const uint8_t *rec, uint32_t len, struct iso_rec *r)
{
    uint32_t off = su_start(rec) + fs->susp_skip;
    const uint8_t *area = rec;
    uint32_t end = len;
    uint8_t *cont = NULL;
    struct sl_state sl = { 0 };
    char nm[NAME_MAX + 1];
    uint32_t nmlen = 0;
    bool nm_done = false;
    int hops = 0;

    for (;;) {
        uint64_t ce_pos = 0;
        uint32_t ce_len = 0;
        while (off + 4 <= end) {
            const uint8_t *e = area + off;
            uint8_t elen = e[2];
            if (elen < 4 || off + elen > end) break;
            const uint8_t *d = e + 4;
            uint32_t dn = elen - 4u;
            uint16_t sig = (uint16_t)(e[0] << 8 | e[1]);
            switch (sig) {
            case 'C' << 8 | 'E':
                if (dn >= 24) {
                    ce_pos = (uint64_t)le32(d) * fs->lbs + le32(d + 8);
                    ce_len = le32(d + 16);
                }
                break;
            case 'S' << 8 | 'T':
                off = end;
                continue;
            case 'P' << 8 | 'X':
                if (dn >= 32) {
                    r->px = true;
                    r->mode = le32(d);
                    r->nlink = le32(d + 8);
                    r->uid = le32(d + 16);
                    r->gid = le32(d + 24);
                }
                break;
            case 'P' << 8 | 'N':
                if (dn >= 16) {
                    uint32_t hi = le32(d), lo = le32(d + 8);
                    r->pn = true;
                    r->rdev = hi ? MKDEV(hi, lo & 0xFF) : lo;
                }
                break;
            case 'N' << 8 | 'M':
                if (dn >= 1 && !nm_done) {
                    uint8_t fl = d[0];
                    if (fl & 0x06) {            /* "." or ".." itself */
                        nm_done = true;
                        break;
                    }
                    uint32_t k = MIN(dn - 1, (uint32_t)NAME_MAX - nmlen);
                    memcpy(nm + nmlen, d + 1, k);
                    nmlen += k;
                    if (!(fl & 0x01)) nm_done = true;
                    r->nm = true;
                }
                break;
            case 'S' << 8 | 'L':
                if (dn >= 1) parse_sl(&sl, d, dn);
                break;
            case 'T' << 8 | 'F':
                if (dn >= 1) {
                    uint8_t fl = d[0];
                    bool lng = fl & 0x80;
                    uint32_t sz = lng ? 17 : 7, p = 1;
                    for (int bit = 0; bit < 7; bit++) {
                        if (!(fl & (1u << bit))) continue;
                        if (p + sz > dn) break;
                        int64_t t = tf_time(d + p, lng);
                        if (bit == 1) r->mtime = t;
                        else if (bit == 2) r->atime = t;
                        else if (bit == 3) r->ctime = t;
                        p += sz;
                    }
                    r->tf = true;
                }
                break;
            case 'C' << 8 | 'L':
                if (dn >= 8) r->cl = le32(d);
                break;
            case 'P' << 8 | 'L':
                if (dn >= 8) r->pl = le32(d);
                break;
            case 'R' << 8 | 'E':
                r->re = true;
                break;
            case 'Z' << 8 | 'F':
                r->zf = true;
                break;
            default:
                break;
            }
            off += elen;
        }
        if (!ce_pos || !ce_len || ++hops > MAX_CONTINUATIONS) break;
        if (ce_len > 4096) ce_len = 4096;
        if (!cont) cont = kmalloc(4096);
        if (!cont || iso_read(fs, ce_pos, cont, ce_len)) break;
        area = cont;
        off = 0;
        end = ce_len;
    }
    kfree(cont);
    if (r->nm && nmlen && !r->dot && !r->dotdot) {
        nm[nmlen] = 0;
        if (!memchr(nm, '/', nmlen) && !memchr(nm, 0, nmlen)) memcpy(r->name, nm, nmlen + 1);
    }
    if (sl.buf) {
        sl.buf[sl.len] = 0;
        r->link = sl.buf;
    }
}
