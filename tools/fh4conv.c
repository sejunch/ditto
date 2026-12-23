/*
 * fh4conv: rewrite a program's C++ exception tables from FH3 to FH4.
 *
 *   fh4conv in.exe out.exe
 *
 * Visual C++ 2019 and later describe try blocks and the objects to
 * destroy in a packed form (FH4) that __CxxFrameHandler4 reads; clang, the
 * only C++ compiler for Windows on the build machine, writes the older
 * FH3 form that __CxxFrameHandler3 reads.  So that winrun's FH4 reader is
 * tested on the same program as its FH3 one, this tool rewrites every FH3
 * FuncInfo of a program into FH4 tables, in a new section, points each
 * function's unwind data at them, and renames the program's import of
 * __CxxFrameHandler3 to __CxxFrameHandler4 (from the same DLL: winrun
 * finds both in its vcruntime).
 *
 * What it writes is FH4 as the format is publicly described: a header
 * byte, variable-length numbers, an unwind map whose entries name the next
 * state by how far back it starts, try and handler maps, and one
 * address-to-state map for each piece of a function (the function and each
 * of its funclets), since clang's functions are split that way.  Unwind
 * actions are all funclets, as in FH3; FH4's destructor-with-object entries
 * and continuation addresses are not produced, as clang's code has no
 * counterpart for them.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FH4_IS_CATCH 1
#define FH4_IS_SEPARATED 2
#define FH4_UNWIND_MAP 8
#define FH4_TRY_MAP 0x10
#define FH4_EHS 0x20
#define FH4_NOEXCEPT 0x40

struct section {
    uint32_t vsize, va, rawsize, raw;
};

static struct buf pe;
static uint32_t coff, opt, nsect, sect_align, file_align, headers_size, dirs, sects;
static struct section *sec;

/* FH4's variable-length number: the low bits of the first byte say how long */
static void enc_u(struct buf *b, int64_t value)
{
    uint32_t v = (uint32_t)value;
    uint8_t t[5];
    if (v < 1u << 7) {
        buf_addc(b, v << 1);
    } else if (v < 1u << 14) {
        put16(t, (v << 2) | 1);
        buf_add(b, t, 2);
    } else if (v < 1u << 21) {
        put32(t, (v << 3) | 3);
        buf_add(b, t, 3);
    } else if (v < 1u << 28) {
        put32(t, (v << 4) | 7);
        buf_add(b, t, 4);
    } else {
        t[0] = 0x0F;
        put32(t + 1, v);
        buf_add(b, t, 5);
    }
}

static void add_i32(struct buf *b, int32_t v)
{
    uint8_t t[4];
    put32(t, v);
    buf_add(b, t, 4);
}

static uint64_t align(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

/* the file offset of an RVA; -1 when it is in no section */
static int64_t off_of(uint32_t rva)
{
    for (uint32_t i = 0; i < nsect; i++) {
        uint32_t size = sec[i].vsize > sec[i].rawsize ? sec[i].vsize : sec[i].rawsize;
        if (sec[i].va <= rva && rva < (uint64_t)sec[i].va + size) return (int64_t)sec[i].raw + rva - sec[i].va;
    }
    return -1;
}

static size_t off(uint32_t rva)
{
    int64_t o = off_of(rva);
    if (o < 0 || (uint64_t)o + 4 > pe.len) die("RVA %#x is in no section", rva);
    return o;
}

static uint32_t u32(uint32_t rva) { return get32(pe.data + off(rva)); }
static int32_t i32(uint32_t rva) { return (int32_t)get32(pe.data + off(rva)); }

static void load(const char *path)
{
    size_t len;
    pe.data = read_file(path, &len);
    pe.len = pe.cap = len;
    if (len < 0x40) die("not a PE file");
    uint32_t p = get32(pe.data + 0x3C);
    if (p + 24 > len || memcmp(pe.data + p, "PE\0\0", 4)) die("not a PE file");
    coff = p + 4;
    nsect = get16(pe.data + coff + 2);
    uint32_t optsize = get16(pe.data + coff + 16);
    opt = coff + 20;
    if (get16(pe.data + opt) != 0x20B) die("not a 64-bit program");
    sect_align = get32(pe.data + opt + 32);
    file_align = get32(pe.data + opt + 36);
    headers_size = get32(pe.data + opt + 60);
    dirs = opt + 112;
    sects = opt + optsize;
    sec = xcalloc(nsect + 1, sizeof *sec);
    for (uint32_t i = 0; i < nsect; i++) {
        const uint8_t *h = pe.data + sects + 40 * i;
        sec[i] = (struct section){get32(h + 8), get32(h + 12), get32(h + 16), get32(h + 20)};
    }
}

/* append a read-only data section; returns its RVA */
static uint32_t add_section(const char name[8], size_t size)
{
    uint32_t hdr = sects + 40 * nsect, lim = headers_size;
    for (uint32_t i = 0; i < nsect; i++)
        if (sec[i].rawsize && sec[i].raw < lim) lim = sec[i].raw;
    if (hdr + 40 > lim) die("no room for another section header");
    uint32_t last = 0;
    for (uint32_t i = 1; i < nsect; i++)
        if (sec[i].va > sec[last].va) last = i;
    uint32_t lsize = sec[last].vsize > sec[last].rawsize ? sec[last].vsize : sec[last].rawsize;
    uint32_t rva = align((uint64_t)sec[last].va + lsize, sect_align);
    uint32_t raw = align(pe.len, file_align), rawsize = align(size, file_align);
    buf_zero(&pe, raw - pe.len + rawsize);
    uint8_t *h = pe.data + hdr;
    memcpy(h, name, 8);
    put32(h + 8, size), put32(h + 12, rva), put32(h + 16, rawsize), put32(h + 20, raw);
    memset(h + 24, 0, 12);
    put32(h + 36, 0x40000040);
    sec[nsect++] = (struct section){size, rva, rawsize, raw};
    put16(pe.data + coff + 2, nsect);
    put32(pe.data + opt + 56, align((uint64_t)rva + size, sect_align));
    return rva;
}

/* the RVA of the handler data in an UNWIND_INFO, or 0 */
static uint32_t handler_data(uint32_t unwind_rva)
{
    size_t o = off(unwind_rva);
    int flags = pe.data[o] >> 3;
    if (flags & 4 || !(flags & 3)) return 0;    /* chained, or no handler */
    int ncodes = pe.data[o + 2];
    return unwind_rva + 4 + (ncodes + 1) / 2 * 4 + 4;
}

struct piece {
    uint32_t begin, end, hd;
};

struct func {
    uint32_t info;
    struct piece *p;
    size_t n;
};

static struct func *funcs;
static size_t nfuncs;

struct patch {
    uint32_t hd, rva;
};

static int by_info(const void *a, const void *b)
{
    const struct func *x = a, *y = b;
    return x->info < y->info ? -1 : x->info > y->info;
}

static int by_piece(const void *a, const void *b)
{
    const struct piece *x = a, *y = b;
    if (x->begin != y->begin) return x->begin < y->begin ? -1 : 1;
    if (x->end != y->end) return x->end < y->end ? -1 : 1;
    return x->hd < y->hd ? -1 : x->hd > y->hd;
}

struct catchframe {
    uint32_t handler;
    int32_t frame;
};

static struct buf build(uint32_t base, struct patch **patches, size_t *npatches)
{
    struct buf out = {0};
    buf_reserve(&out, 0);
    *patches = NULL;
    *npatches = 0;
#define HERE ((uint32_t)(base + out.len))
    for (size_t fi = 0; fi < nfuncs; fi++) {
        struct func *f = &funcs[fi];
        uint32_t info = f->info;
        int32_t magic = i32(info), n_unwind = i32(info + 4);
        uint32_t unwind_map = u32(info + 8);
        int32_t n_try = i32(info + 12);
        uint32_t try_map = u32(info + 16);
        int32_t n_ip = i32(info + 20);
        uint32_t ip_map = u32(info + 24);
        int32_t flags = magic >= 0x19930522 ? i32(info + 36) : 0;

        /* unwind map: kind 3 (a funclet) or 0, and how far back the next state starts */
        int64_t unwind_rva = -1;
        if (n_unwind) {
            unwind_rva = HERE;
            enc_u(&out, n_unwind);
            size_t start = out.len;
            size_t *offs = xcalloc(n_unwind > 0 ? n_unwind : 1, sizeof *offs);
            for (int32_t s = 0; s < n_unwind; s++) {
                int32_t prev = i32(unwind_map + 8 * s), action = i32(unwind_map + 8 * s + 4);
                offs[s] = out.len - start;
                if (prev >= s) die("state %d goes on to state %d, which FH4 cannot say", s, prev);
                int64_t back = prev >= 0 ? (int64_t)offs[s] - (int64_t)offs[prev] : 0;
                enc_u(&out, back << 2 | (action ? 3 : 0));
                if (action) add_i32(&out, action);
            }
            free(offs);
        }

        /* handler arrays, then the try map */
        int32_t (*tries)[5] = xcalloc(n_try > 0 ? n_try : 1, sizeof *tries);
        uint32_t *handler_rvas = xcalloc(n_try > 0 ? n_try : 1, sizeof *handler_rvas);
        struct catchframe *cf = NULL;
        size_t ncf = 0;
        for (int32_t t = 0; t < n_try; t++) {
            for (int k = 0; k < 5; k++) tries[t][k] = i32(try_map + 20 * t + 4 * k);
            int32_t n_catch = tries[t][3];
            uint32_t catches = tries[t][4];
            handler_rvas[t] = HERE;
            enc_u(&out, n_catch);
            for (int32_t c = 0; c < n_catch; c++) {
                int32_t cflags = i32(catches + 20 * c), ctype = i32(catches + 20 * c + 4);
                int32_t cobj = i32(catches + 20 * c + 8), chandler = i32(catches + 20 * c + 12);
                int32_t cframe = i32(catches + 20 * c + 16);
                size_t k;
                for (k = 0; k < ncf && cf[k].handler != (uint32_t)chandler; k++)
                    ;
                if (k == ncf) {
                    cf = xrealloc(cf, (ncf + 1) * sizeof *cf);
                    cf[ncf++].handler = chandler;
                }
                cf[k].frame = cframe;
                buf_addc(&out, (cflags ? 1 : 0) | (ctype ? 2 : 0) | (cobj ? 4 : 0));
                if (cflags) enc_u(&out, cflags);
                if (ctype) add_i32(&out, ctype);
                if (cobj) enc_u(&out, cobj);
                add_i32(&out, chandler);
            }
        }
        int64_t try_rva = -1;
        if (n_try) {
            try_rva = HERE;
            enc_u(&out, n_try);
            for (int32_t t = 0; t < n_try; t++) {
                enc_u(&out, tries[t][0]);
                enc_u(&out, tries[t][1]);
                enc_u(&out, tries[t][2]);
                add_i32(&out, handler_rvas[t]);
            }
        }

        /* an address-to-state map for each piece */
        int32_t (*ips)[2] = xcalloc(n_ip > 0 ? n_ip : 1, sizeof *ips);
        for (int32_t k = 0; k < n_ip; k++) ips[k][0] = i32(ip_map + 8 * k), ips[k][1] = i32(ip_map + 8 * k + 4);
        struct piece *sorted = xmalloc(f->n * sizeof *sorted);
        memcpy(sorted, f->p, f->n * sizeof *sorted);
        qsort(sorted, f->n, sizeof *sorted, by_piece);
        uint32_t (*maps)[2] = xcalloc(f->n, sizeof *maps);
        for (size_t m = 0; m < f->n; m++) {
            int64_t begin = sorted[m].begin, end = sorted[m].end;
            int32_t state = -1;
            size_t nent = 1;
            for (int32_t k = 0; k < n_ip; k++) {
                if (ips[k][0] <= begin) state = ips[k][1];
                if (begin < ips[k][0] && ips[k][0] < end) nent++;
            }
            maps[m][0] = begin, maps[m][1] = HERE;
            enc_u(&out, nent);
            int64_t last = begin;
            enc_u(&out, begin - last);
            enc_u(&out, (int64_t)state + 1);
            for (int32_t k = 0; k < n_ip; k++) {
                if (!(begin < ips[k][0] && ips[k][0] < end)) continue;
                enc_u(&out, ips[k][0] - last);
                enc_u(&out, (int64_t)ips[k][1] + 1);
                last = ips[k][0];
            }
        }
        uint32_t ip_rva;
        if (f->n > 1) {
            ip_rva = HERE;
            enc_u(&out, f->n);
            for (size_t m = 0; m < f->n; m++) {
                add_i32(&out, maps[m][0]);
                add_i32(&out, maps[m][1]);
            }
        } else {
            ip_rva = maps[0][1];
        }

        /* a FuncInfo4 for each piece: catch funclets say where their parent's frame is */
        for (size_t m = 0; m < f->n; m++) {
            int h = (unwind_rva >= 0 ? FH4_UNWIND_MAP : 0) | (try_rva >= 0 ? FH4_TRY_MAP : 0);
            h |= f->n > 1 ? FH4_IS_SEPARATED : 0;
            h |= (flags & 1 ? FH4_EHS : 0) | (flags & 4 ? FH4_NOEXCEPT : 0);
            size_t k;
            for (k = 0; k < ncf && cf[k].handler != f->p[m].begin; k++)
                ;
            bool is_catch = k < ncf;
            if (is_catch) h |= FH4_IS_CATCH;
            *patches = xrealloc(*patches, (*npatches + 1) * sizeof **patches);
            (*patches)[(*npatches)++] = (struct patch){f->p[m].hd, HERE};
            buf_addc(&out, h);
            if (unwind_rva >= 0) add_i32(&out, unwind_rva);
            if (try_rva >= 0) add_i32(&out, try_rva);
            add_i32(&out, ip_rva);
            if (is_catch) enc_u(&out, cf[k].frame);
        }
        free(tries), free(handler_rvas), free(cf), free(ips), free(sorted), free(maps);
    }
#undef HERE
    return out;
}

int main(int argc, char **argv)
{
    tool_name = "fh4conv";
    if (argc != 3) die("usage: fh4conv in.exe out.exe");
    load(argv[1]);

    /* the functions with FH3 data, and the pieces (RUNTIME_FUNCTIONs) of each */
    uint32_t pdata = get32(pe.data + dirs + 8 * 3), psize = get32(pe.data + dirs + 8 * 3 + 4);
    size_t npieces = 0;
    for (uint32_t i = 0; i < psize / 12; i++) {
        size_t o = off(pdata + 12 * i);
        uint32_t begin = get32(pe.data + o), end = get32(pe.data + o + 4), unwind = get32(pe.data + o + 8);
        uint32_t hd = handler_data(unwind);
        if (!hd) continue;
        uint32_t info = u32(hd);
        int64_t io = off_of(info);
        if (io < 0 || (uint64_t)io + 4 > pe.len) continue;
        uint32_t magic = get32(pe.data + io);
        if (magic != 0x19930520 && magic != 0x19930521 && magic != 0x19930522) continue;
        size_t f;
        for (f = 0; f < nfuncs && funcs[f].info != info; f++)
            ;
        if (f == nfuncs) {
            funcs = xrealloc(funcs, (nfuncs + 1) * sizeof *funcs);
            funcs[nfuncs++] = (struct func){info, NULL, 0};
        }
        funcs[f].p = xrealloc(funcs[f].p, (funcs[f].n + 1) * sizeof *funcs[f].p);
        funcs[f].p[funcs[f].n++] = (struct piece){begin, end, hd};
        npieces++;
    }
    qsort(funcs, nfuncs, sizeof *funcs, by_info);

    /* the section's place does not depend on its size, so build once to
       know the size, then again at that place */
    struct patch *patches;
    size_t npatches;
    struct buf probe = build(0, &patches, &npatches);
    free(patches);
    uint32_t sec_rva = add_section(".fh4\0\0\0\0", probe.len);
    struct buf blob = build(sec_rva, &patches, &npatches);
    if (blob.len != probe.len) die("the tables changed size (%zu, %zu)", blob.len, probe.len);
    memcpy(pe.data + off(sec_rva), blob.data, blob.len);
    for (size_t i = 0; i < npatches; i++) put32(pe.data + off(patches[i].hd), patches[i].rva);

    static const char name[] = "__CxxFrameHandler3";
    uint8_t *at = memmem(pe.data, pe.len, name, sizeof name);
    if (!at || memmem(at + 1, pe.data + pe.len - at - 1, name, sizeof name))
        die("the import of __CxxFrameHandler3 is not there exactly once");
    at[sizeof name - 2] = '4';
    write_file(argv[2], pe.data, pe.len);
    printf("fh4conv: %zu functions, %zu pieces, %zu bytes of FH4 tables\n", nfuncs, npieces, blob.len);
    return 0;
}
