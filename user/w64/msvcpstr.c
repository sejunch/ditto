/*
 * msvcpstr.c: std::basic_string as msvcp71, msvcp80 and msvcp90 export it
 * (Visual C++ 2003, 2005 and 2008), for char, wchar_t and unsigned short
 * (the wchar_t of /Zc:wchar_t-), for 32-bit and 64-bit programs.
 *
 * Those versions explicitly instantiate basic_string in the DLL, so a
 * program calls into it for most members, while the members its headers
 * keep inline (the destructor, size(), c_str() at times) work on the
 * object directly.  So the object is laid out as those headers have it, in
 * release builds (no iterator debugging): the allocator (one byte, padded
 * to a pointer), the union _Bx of a 16-byte buffer and a pointer, _Mysize
 * and _Myres; the text is in the buffer while _Myres is below the buffer's
 * length in elements (16 / sizeof(E)), and in memory of the program's C
 * runtime (operator new: malloc) otherwise, which an inline destructor
 * frees.  Growth follows _Grow and _Copy (the capacity rounded up to a
 * multiple of 16 bytes less one, or half again).  msvcp60's string
 * (Visual C++ 6: reference counted) is another layout and is not here.
 *
 * Each name is written once with $S for the class, $s for its back
 * reference form, $T for a free function's template arguments, ^ for the
 * element, ~ for size_t and | where the type begins; the x86 and x64 forms
 * are made from it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "msvcp.h"
#include "w64.h"

#define W __attribute__((ms_abi))
typedef uint64_t u64;

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);

static int ps;          /* the program's pointer size: 4 or 8 */

#define AT(a) ((uint8_t *)(uintptr_t)(a))

static u64 getp(u64 a) { return ps == 4 ? *(uint32_t *)AT(a) : *(uint64_t *)AT(a); }
static void putp(u64 a, u64 v)
{
    if (ps == 4) *(uint32_t *)AT(a) = (uint32_t)v;
    else *(uint64_t *)AT(a) = v;
}
static u64 sz(u64 v) { return ps == 4 ? (uint32_t)v : v; }        /* a size_t or pointer argument */
static u64 npos(void) { return ps == 4 ? 0xffffffffu : ~(u64)0; }

/* the layout: _Alval, _Bx, _Mysize, _Myres */
#define BX ((u64)ps)
#define SIZE ((u64)ps + 16)
#define RES (2 * (u64)ps + 16)
#define BUFN(es) (16u / (unsigned)(es))

static u64 msize(u64 s) { return getp(s + SIZE); }
static u64 myres(u64 s) { return getp(s + RES); }
static u64 myptr(u64 s, int es) { return BUFN(es) <= myres(s) ? getp(s + BX) : s + BX; }
static u64 maxsz(int es) { return npos() / (u64)es - 1; }
static unsigned elem(u64 p, int es, u64 i) { return es == 1 ? AT(p)[i] : ((uint16_t *)AT(p))[i]; }
static void put_elem(u64 p, int es, u64 i, unsigned c)
{
    if (es == 1) AT(p)[i] = (uint8_t)c;
    else ((uint16_t *)AT(p))[i] = (uint16_t)c;
}
static u64 slen(u64 p, int es)
{
    u64 n = 0;
    while (elem(p, es, n)) n++;
    return n;
}

static u64 heap(u64 n)
{
    void *p = ps == 4 ? h32_alloc((size_t)n, 0) : malloc((size_t)n);
    if (!p) {
        if (ps == 4) msvcp32_throw_string(0);
        w64_die("문자열에 쓸 메모리가 없습니다", "no memory for a string");
    }
    return (u64)(uintptr_t)p;
}
static void unheap(u64 p)
{
    if (ps == 4) h32_free(AT(p));
    else free(AT(p));
}

static _Noreturn void xlen(void)
{
    if (ps == 4) msvcp32_throw_string(0);
    w64_die("문자열이 너무 깁니다 (std::length_error)", "string too long");
}
static _Noreturn void xran(void)
{
    if (ps == 4) msvcp32_throw_string(1);
    w64_die("문자열의 위치가 틀렸습니다 (std::out_of_range)", "invalid string position");
}

static void eos(u64 s, int es, u64 n)
{
    putp(s + SIZE, n);
    put_elem(myptr(s, es), es, n, 0);
}

static void tidy(u64 s, int es, int built, u64 newsize)
{
    if (built && BUFN(es) <= myres(s)) {
        u64 p = getp(s + BX);
        if (newsize) memcpy(AT(s + BX), AT(p), (size_t)(newsize * (u64)es));
        unheap(p);
    }
    putp(s + RES, BUFN(es) - 1);
    eos(s, es, newsize);
}

static void copy_to(u64 s, int es, u64 newsize, u64 oldlen)
{
    u64 newres = newsize | (BUFN(es) - 1), res = myres(s);
    if (maxsz(es) < newres) newres = newsize;
    else if (res / 2 > newres / 3 && res <= maxsz(es) - res / 2) newres = res + res / 2;
    u64 p = heap((newres + 1) * (u64)es);
    if (oldlen) memcpy(AT(p), AT(myptr(s, es)), (size_t)(oldlen * (u64)es));
    tidy(s, es, 1, 0);
    putp(s + BX, p);
    putp(s + RES, newres);
    eos(s, es, oldlen);
}

static int grow(u64 s, int es, u64 newsize, int trim)
{
    if (maxsz(es) < newsize) xlen();
    if (myres(s) < newsize) copy_to(s, es, newsize, msize(s));
    else if (trim && newsize < BUFN(es)) tidy(s, es, 1, newsize < msize(s) ? newsize : msize(s));
    else if (!newsize) eos(s, es, 0);
    return newsize > 0;
}

static int inside(u64 s, int es, u64 p)
{
    u64 b = myptr(s, es);
    return p && p >= b && p < b + msize(s) * (u64)es;
}

static void init(u64 s, int es)
{
    *AT(s) = 0;
    putp(s + RES, BUFN(es) - 1);
    eos(s, es, 0);
}

/* The one edit under the others: count elements from src (or count of ch,
 * src 0) in place of n0 at off */
static u64 rep(u64 s, int es, u64 off, u64 n0, u64 src, u64 count, unsigned ch)
{
    u64 size = msize(s);
    if (size < off) xran();
    if (size - off < n0) n0 = size - off;
    if (npos() - count <= size - n0) xlen();
    void *tmp = NULL;
    if (src && count && (inside(s, es, src) || inside(s, es, src + (count - 1) * (u64)es))) {
        tmp = malloc((size_t)(count * (u64)es));
        if (!tmp) xlen();
        memcpy(tmp, AT(src), (size_t)(count * (u64)es));
        src = (u64)(uintptr_t)tmp;
    }
    u64 tail = size - off - n0, newsize = size - n0 + count;
    if (newsize > size) grow(s, es, newsize, 0);
    u64 p = myptr(s, es);
    memmove(AT(p + (off + count) * (u64)es), AT(p + (off + n0) * (u64)es), (size_t)(tail * (u64)es));
    if (src) memcpy(AT(p + off * (u64)es), AT(src), (size_t)(count * (u64)es));
    else
        for (u64 i = 0; i < count; i++) put_elem(p, es, off + i, ch);
    eos(s, es, newsize);
    free(tmp);
    return s;
}

/* a part of another string: its address and length, checked */
static u64 part(u64 o, int es, u64 roff, u64 *count)
{
    if (msize(o) < roff) xran();
    if (msize(o) - roff < *count) *count = msize(o) - roff;
    return myptr(o, es) + roff * (u64)es;
}

/* ---- the members (each as one function of the element size) ---- */

#define ARGS u64 a, u64 b, u64 c, u64 d, u64 e, u64 f
#define UNUSED (void)a, (void)b, (void)c, (void)d, (void)e, (void)f
typedef u64 (*core_fn)(int es, ARGS);

/* constructors and the destructor (a: this) */
static u64 ctor(int es, ARGS) { UNUSED; init(a, es); return a; }
static u64 ctor_p(int es, ARGS) { UNUSED; init(a, es); return rep(a, es, 0, 0, sz(b), slen(sz(b), es), 0); }
static u64 ctor_pn(int es, ARGS) { UNUSED; init(a, es); return rep(a, es, 0, 0, sz(b), sz(c), 0); }
static u64 ctor_range(int es, ARGS) { UNUSED; init(a, es); return rep(a, es, 0, 0, sz(b), (sz(c) - sz(b)) / (u64)es, 0); }
static u64 ctor_s(int es, ARGS)
{
    UNUSED;
    init(a, es);
    u64 n = npos(), p = part(sz(b), es, 0, &n);
    return rep(a, es, 0, 0, p, n, 0);
}
static u64 ctor_spn(int es, ARGS)
{
    UNUSED;
    init(a, es);
    u64 n = sz(d), p = part(sz(b), es, sz(c), &n);
    return rep(a, es, 0, 0, p, n, 0);
}
static u64 ctor_nc(int es, ARGS) { UNUSED; init(a, es); return rep(a, es, 0, 0, 0, sz(b), (unsigned)c); }
static u64 dtor(int es, ARGS) { UNUSED; tidy(a, es, 1, 0); return 0; }

/* assign, append, insert, replace (a: this) */
static u64 edit_s(u64 s, int es, u64 off, u64 n0, u64 o, u64 roff, u64 count)
{
    u64 p = part(o, es, roff, &count);
    return rep(s, es, off, n0, p, count, 0);
}
static u64 assign_s(int es, ARGS) { UNUSED; return edit_s(a, es, 0, npos(), sz(b), 0, npos()); }
static u64 assign_spn(int es, ARGS) { UNUSED; return edit_s(a, es, 0, npos(), sz(b), sz(c), sz(d)); }
static u64 assign_pn(int es, ARGS) { UNUSED; return rep(a, es, 0, npos(), sz(b), sz(c), 0); }
static u64 assign_p(int es, ARGS) { UNUSED; return rep(a, es, 0, npos(), sz(b), slen(sz(b), es), 0); }
static u64 assign_nc(int es, ARGS)
{
    UNUSED;
    if (sz(b) == npos()) xlen();
    return rep(a, es, 0, npos(), 0, sz(b), (unsigned)c);
}
static u64 assign_c(int es, ARGS) { UNUSED; return rep(a, es, 0, npos(), 0, 1, (unsigned)b); }
static u64 append_s(int es, ARGS) { UNUSED; return edit_s(a, es, msize(a), 0, sz(b), 0, npos()); }
static u64 append_spn(int es, ARGS) { UNUSED; return edit_s(a, es, msize(a), 0, sz(b), sz(c), sz(d)); }
static u64 append_pn(int es, ARGS) { UNUSED; return rep(a, es, msize(a), 0, sz(b), sz(c), 0); }
static u64 append_p(int es, ARGS) { UNUSED; return rep(a, es, msize(a), 0, sz(b), slen(sz(b), es), 0); }
static u64 append_nc(int es, ARGS) { UNUSED; return rep(a, es, msize(a), 0, 0, sz(b), (unsigned)c); }
static u64 append_c(int es, ARGS) { UNUSED; return rep(a, es, msize(a), 0, 0, 1, (unsigned)b); }
static u64 push_back(int es, ARGS) { append_c(es, a, b, c, d, e, f); return 0; }
static u64 insert_s(int es, ARGS) { UNUSED; return edit_s(a, es, sz(b), 0, sz(c), 0, npos()); }
static u64 insert_spn(int es, ARGS) { UNUSED; return edit_s(a, es, sz(b), 0, sz(c), sz(d), sz(e)); }
static u64 insert_pn(int es, ARGS) { UNUSED; return rep(a, es, sz(b), 0, sz(c), sz(d), 0); }
static u64 insert_p(int es, ARGS) { UNUSED; return rep(a, es, sz(b), 0, sz(c), slen(sz(c), es), 0); }
static u64 insert_nc(int es, ARGS) { UNUSED; return rep(a, es, sz(b), 0, 0, sz(c), (unsigned)d); }
static u64 replace_s(int es, ARGS) { UNUSED; return edit_s(a, es, sz(b), sz(c), sz(d), 0, npos()); }
static u64 replace_spn(int es, ARGS) { UNUSED; return edit_s(a, es, sz(b), sz(c), sz(d), sz(e), sz(f)); }
static u64 replace_pn(int es, ARGS) { UNUSED; return rep(a, es, sz(b), sz(c), sz(d), sz(e), 0); }
static u64 replace_p(int es, ARGS) { UNUSED; return rep(a, es, sz(b), sz(c), sz(d), slen(sz(d), es), 0); }
static u64 replace_nc(int es, ARGS) { UNUSED; return rep(a, es, sz(b), sz(c), 0, sz(d), (unsigned)e); }
static u64 erase(int es, ARGS)
{
    UNUSED;
    u64 size = msize(a), off = sz(b), n = sz(c);
    if (size < off) xran();
    if (size - off < n) n = size - off;
    if (n) {
        u64 p = myptr(a, es);
        memmove(AT(p + off * (u64)es), AT(p + (off + n) * (u64)es), (size_t)((size - off - n) * (u64)es));
        eos(a, es, size - n);
    }
    return a;
}

/* searching: (this, what, its length, from) under the four forms */
enum { S_FIND, S_RFIND, S_FIRST_OF, S_LAST_OF, S_FIRST_NOT, S_LAST_NOT };
static int in_set(u64 p, int es, u64 n, unsigned c)
{
    for (u64 i = 0; i < n; i++)
        if (elem(p, es, i) == c) return 1;
    return 0;
}
static int match_at(u64 s, int es, u64 i, u64 p, u64 n)
{
    u64 b = myptr(s, es);
    for (u64 k = 0; k < n; k++)
        if (elem(b, es, i + k) != elem(p, es, k)) return 0;
    return 1;
}
static u64 search(u64 s, int es, int how, u64 p, u64 n, u64 off)
{
    u64 size = msize(s), b = myptr(s, es);
    switch (how) {
    case S_FIND:
        if (!n && off <= size) return off;
        if (off < size && n <= size - off)
            for (u64 i = off; i <= size - n; i++)
                if (match_at(s, es, i, p, n)) return i;
        break;
    case S_RFIND:
        if (!n) return off < size ? off : size;
        if (n <= size)
            for (u64 i = off < size - n ? off : size - n;; i--) {
                if (match_at(s, es, i, p, n)) return i;
                if (!i) break;
            }
        break;
    case S_FIRST_OF: case S_FIRST_NOT:
        if ((n || how == S_FIRST_NOT) && off < size)
            for (u64 i = off; i < size; i++)
                if (in_set(p, es, n, elem(b, es, i)) == (how == S_FIRST_OF)) return i;
        break;
    case S_LAST_OF: case S_LAST_NOT:
        if ((n || how == S_LAST_NOT) && size)
            for (u64 i = off < size ? off : size - 1;; i--) {
                if (in_set(p, es, n, elem(b, es, i)) == (how == S_LAST_OF)) return i;
                if (!i) break;
            }
        break;
    }
    return npos();
}
#define SEARCH(name, how)                                                                                              \
    static u64 name##_s(int es, ARGS) { UNUSED; return search(a, es, how, myptr(sz(b), es), msize(sz(b)), sz(c)); }   \
    static u64 name##_pnn(int es, ARGS) { UNUSED; return search(a, es, how, sz(b), sz(d), sz(c)); }                   \
    static u64 name##_p(int es, ARGS) { UNUSED; return search(a, es, how, sz(b), slen(sz(b), es), sz(c)); }           \
    static u64 name##_c(int es, ARGS)                                                                                  \
    {                                                                                                                  \
        UNUSED;                                                                                                        \
        uint16_t ch = (uint16_t)(es == 1 ? (uint8_t)b : (uint16_t)b);                                                  \
        uint8_t c1 = (uint8_t)ch;                                                                                      \
        return search(a, es, how, es == 1 ? (u64)(uintptr_t)&c1 : (u64)(uintptr_t)&ch, 1, sz(c));                      \
    }
SEARCH(find, S_FIND)
SEARCH(rfind, S_RFIND)
SEARCH(ffo, S_FIRST_OF)
SEARCH(flo, S_LAST_OF)
SEARCH(ffno, S_FIRST_NOT)
SEARCH(flno, S_LAST_NOT)

/* compare: char_traits::compare (unsigned elements), then the lengths */
static u64 cmp(u64 s, int es, u64 off, u64 n0, u64 p, u64 n)
{
    u64 size = msize(s);
    if (size < off) xran();
    if (size - off < n0) n0 = size - off;
    u64 b = myptr(s, es) + off * (u64)es, m = n0 < n ? n0 : n;
    for (u64 i = 0; i < m; i++) {
        unsigned x = elem(b, es, i), y = elem(p, es, i);
        if (x != y) return x < y ? (uint32_t)-1 : 1;
    }
    return n0 < n ? (uint32_t)-1 : n0 == n ? 0 : 1;
}
static u64 compare_s(int es, ARGS) { UNUSED; return cmp(a, es, 0, npos(), myptr(sz(b), es), msize(sz(b))); }
static u64 compare_nns(int es, ARGS) { UNUSED; return cmp(a, es, sz(b), sz(c), myptr(sz(d), es), msize(sz(d))); }
static u64 compare_nnsnn(int es, ARGS)
{
    UNUSED;
    u64 n = sz(f), p = part(sz(d), es, sz(e), &n);
    return cmp(a, es, sz(b), sz(c), p, n);
}
static u64 compare_p(int es, ARGS) { UNUSED; return cmp(a, es, 0, npos(), sz(b), slen(sz(b), es)); }
static u64 compare_nnp(int es, ARGS) { UNUSED; return cmp(a, es, sz(b), sz(c), sz(d), slen(sz(d), es)); }
static u64 compare_nnpn(int es, ARGS) { UNUSED; return cmp(a, es, sz(b), sz(c), sz(d), sz(e)); }

/* the rest */
static u64 c_str(int es, ARGS) { UNUSED; return myptr(a, es); }
static u64 m_size(int es, ARGS) { UNUSED; (void)es; return msize(a); }
static u64 capacity(int es, ARGS) { UNUSED; (void)es; return myres(a); }
static u64 max_size(int es, ARGS) { UNUSED; return maxsz(es); }
static u64 empty(int es, ARGS) { UNUSED; (void)es; return !msize(a); }
static u64 reserve(int es, ARGS)
{
    UNUSED;
    u64 n = sz(b), keep = msize(a);
    if (keep <= n && myres(a) != n && grow(a, es, n, 1)) eos(a, es, keep);
    return 0;
}
static u64 resize_c(int es, ARGS)
{
    UNUSED;
    u64 n = sz(b), size = msize(a);
    if (n <= size) erase(es, a, n, npos(), 0, 0, 0);
    else rep(a, es, size, 0, 0, n - size, (unsigned)c);
    return 0;
}
static u64 resize(int es, ARGS) { UNUSED; return resize_c(es, a, b, 0, 0, 0, 0); }
static u64 m_swap(int es, ARGS)
{
    UNUSED;
    (void)es;
    u64 o = sz(b);
    if (o != a) {
        uint8_t t[40];
        size_t n = (size_t)(RES + (u64)ps - BX);
        memcpy(t, AT(a + BX), n);
        memcpy(AT(a + BX), AT(o + BX), n);
        memcpy(AT(o + BX), t, n);
    }
    return 0;
}
static u64 substr(int es, ARGS)          /* (this, the result, off, count) */
{
    UNUSED;
    u64 r = sz(b), n = sz(d), p = part(a, es, sz(c), &n);
    init(r, es);
    rep(r, es, 0, 0, p, n, 0);
    return r;
}
static u64 m_cp(int es, ARGS)            /* (this, to, count, off) */
{
    UNUSED;
    u64 n = sz(c), p = part(a, es, sz(d), &n);
    memcpy(AT(sz(b)), AT(p), (size_t)(n * (u64)es));
    return n;
}
static u64 m_cp_s(int es, ARGS)          /* (this, to, its size, count, off) */
{
    UNUSED;
    u64 n = sz(d), p = part(a, es, sz(e), &n);
    if (n > sz(c)) n = sz(c);
    memcpy(AT(sz(b)), AT(p), (size_t)(n * (u64)es));
    return n;
}
static u64 at(int es, ARGS)
{
    UNUSED;
    if (msize(a) <= sz(b)) xran();
    return myptr(a, es) + sz(b) * (u64)es;
}
static u64 m_index(int es, ARGS) { UNUSED; return myptr(a, es) + sz(b) * (u64)es; }
static u64 m_tidy(int es, ARGS) { UNUSED; tidy(a, es, (uint8_t)b, sz(c)); return 0; }
static u64 m_grow(int es, ARGS) { UNUSED; return (u64)grow(a, es, sz(b), (uint8_t)c); }
static u64 m_copy(int es, ARGS) { UNUSED; copy_to(a, es, sz(b), sz(c)); return 0; }
static u64 m_eos(int es, ARGS) { UNUSED; eos(a, es, sz(b)); return 0; }
static u64 m_inside(int es, ARGS) { UNUSED; return (u64)inside(a, es, sz(b)); }

/* the free functions: operator+ (the result, the left, the right) and the comparisons */
enum { L_S = 1, L_P, L_C };
static u64 side(u64 v, int es, int kind, u64 *n, uint16_t *cell)
{
    if (kind == L_S) return *n = msize(sz(v)), myptr(sz(v), es);
    if (kind == L_P) return *n = slen(sz(v), es), sz(v);
    *cell = (uint16_t)v;
    if (es == 1) *(uint8_t *)cell = (uint8_t)v;
    *n = 1;
    return (u64)(uintptr_t)cell;
}
static u64 plus(int es, u64 r, u64 x, int kx, u64 y, int ky)
{
    uint16_t cx, cy;
    u64 nx, ny, px = side(x, es, kx, &nx, &cx), py = side(y, es, ky, &ny, &cy);
    r = sz(r);
    init(r, es);
    grow(r, es, nx + ny, 0);
    rep(r, es, 0, 0, px, nx, 0);
    rep(r, es, nx, 0, py, ny, 0);
    return r;
}
static int order(int es, u64 x, int kx, u64 y, int ky)
{
    uint16_t cx, cy;
    u64 nx, ny, px = side(x, es, kx, &nx, &cx), py = side(y, es, ky, &ny, &cy), m = nx < ny ? nx : ny;
    for (u64 i = 0; i < m; i++) {
        unsigned a = elem(px, es, i), b = elem(py, es, i);
        if (a != b) return a < b ? -1 : 1;
    }
    return nx < ny ? -1 : nx > ny;
}
static u64 plus_ss(int es, ARGS) { UNUSED; return plus(es, a, b, L_S, c, L_S); }
static u64 plus_sp(int es, ARGS) { UNUSED; return plus(es, a, b, L_S, c, L_P); }
static u64 plus_ps(int es, ARGS) { UNUSED; return plus(es, a, b, L_P, c, L_S); }
static u64 plus_sc(int es, ARGS) { UNUSED; return plus(es, a, b, L_S, c, L_C); }
static u64 plus_cs(int es, ARGS) { UNUSED; return plus(es, a, b, L_C, c, L_S); }
#define COMPARE(name, test)                                                                                            \
    static u64 name##_ss(int es, ARGS) { UNUSED; int o = order(es, a, L_S, b, L_S); return (test); }                  \
    static u64 name##_sp(int es, ARGS) { UNUSED; int o = order(es, a, L_S, b, L_P); return (test); }                  \
    static u64 name##_ps(int es, ARGS) { UNUSED; int o = order(es, a, L_P, b, L_S); return (test); }
COMPARE(eq, o == 0)
COMPARE(ne, o != 0)
COMPARE(lt, o < 0)
COMPARE(gt, o > 0)
COMPARE(le, o <= 0)
COMPARE(ge, o >= 0)

/* each core function for char (1) and the wide ones (2), as the 32-bit stubs and
 * x64 callers call them: up to six arguments, the ones a member does not take unused */
#define EACH(X)                                                                                                        \
    X(ctor) X(ctor_p) X(ctor_pn) X(ctor_range) X(ctor_s) X(ctor_spn) X(ctor_nc) X(dtor) X(assign_s) X(assign_spn)      \
    X(assign_pn) X(assign_p) X(assign_nc) X(assign_c) X(append_s) X(append_spn) X(append_pn) X(append_p) X(append_nc)  \
    X(append_c) X(push_back) X(insert_s) X(insert_spn) X(insert_pn) X(insert_p) X(insert_nc) X(replace_s)              \
    X(replace_spn) X(replace_pn) X(replace_p) X(replace_nc) X(erase) X(find_s) X(find_pnn) X(find_p) X(find_c)         \
    X(rfind_s) X(rfind_pnn) X(rfind_p) X(rfind_c) X(ffo_s) X(ffo_pnn) X(ffo_p) X(ffo_c) X(flo_s) X(flo_pnn) X(flo_p)   \
    X(flo_c) X(ffno_s) X(ffno_pnn) X(ffno_p) X(ffno_c) X(flno_s) X(flno_pnn) X(flno_p) X(flno_c) X(compare_s)          \
    X(compare_nns) X(compare_nnsnn) X(compare_p) X(compare_nnp) X(compare_nnpn) X(c_str) X(m_size) X(capacity)           \
    X(max_size) X(empty) X(reserve) X(resize_c) X(resize) X(m_swap) X(substr) X(m_cp) X(m_cp_s) X(at) X(m_index) X(m_tidy) \
    X(m_grow) X(m_copy) X(m_eos) X(m_inside) X(plus_ss) X(plus_sp) X(plus_ps) X(plus_sc) X(plus_cs) X(eq_ss) X(eq_sp)  \
    X(eq_ps) X(ne_ss) X(ne_sp) X(ne_ps) X(lt_ss) X(lt_sp) X(lt_ps) X(gt_ss) X(gt_sp) X(gt_ps) X(le_ss) X(le_sp)        \
    X(le_ps) X(ge_ss) X(ge_sp) X(ge_ps)
#define WRAP(n)                                                                                                        \
    static u64 W n##_1(ARGS) { return n(1, a, b, c, d, e, f); }                                                       \
    static u64 W n##_2(ARGS) { return n(2, a, b, c, d, e, f); }
EACH(WRAP)

/* ---- the names ---- */

enum { K_FN, K_MEMBER, K_DATA };
struct entry {
    const char *name, *sig;     /* the pattern; the 32-bit call's arguments (the object first) */
    void *fn1, *fn2;
    int kind;
};
#define M(n, s, f) { n, s, (void *)f##_1, (void *)f##_2, K_MEMBER }
#define F(n, s, f) { n, s, (void *)f##_1, (void *)f##_2, K_FN }
#define FREE3(op, f)                                                                                                   \
    F("??$" op "$T|YA_NABV$s0@ABV$s0@@Z", "pp", f##_ss), F("??$" op "$T|YA_NABV$s0@PB^@Z", "pp", f##_sp),                     \
        F("??$" op "$T|YA_NPB^ABV$s0@@Z", "pp", f##_ps)

static const struct entry table[] = {
    { "?npos@$S|2~B", NULL, NULL, NULL, K_DATA },
    M("??0$S|QAE@XZ", "p", ctor), M("??0$S|QAE@PB^@Z", "pp", ctor_p), M("??0$S|QAE@PB^~@Z", "ppp", ctor_pn),
    M("??0$S|QAE@PB^PB^@Z", "ppp", ctor_range), M("??0$S|QAE@ABV01@@Z", "pp", ctor_s),
    M("??0$S|QAE@ABV01@~~@Z", "pppp", ctor_spn), M("??0$S|QAE@~^@Z", "ppi", ctor_nc),
    M("??0$S|QAE@ABV?$allocator@^@1@@Z", "pp", ctor), M("??0$S|QAE@PB^ABV?$allocator@^@1@@Z", "ppp", ctor_p),
    M("??0$S|QAE@PB^~ABV?$allocator@^@1@@Z", "pppp", ctor_pn),
    M("??0$S|QAE@ABV01@~~ABV?$allocator@^@1@@Z", "ppppp", ctor_spn),
    M("??0$S|QAE@~^ABV?$allocator@^@1@@Z", "ppip", ctor_nc),
    M("??1$S|QAE@XZ", "p", dtor),
    M("??4$S|QAEAAV01@ABV01@@Z", "pp", assign_s), M("??4$S|QAEAAV01@PB^@Z", "pp", assign_p),
    M("??4$S|QAEAAV01@^@Z", "pi", assign_c),
    M("??Y$S|QAEAAV01@ABV01@@Z", "pp", append_s), M("??Y$S|QAEAAV01@PB^@Z", "pp", append_p),
    M("??Y$S|QAEAAV01@^@Z", "pi", append_c),
    M("?assign@$S|QAEAAV12@ABV12@@Z", "pp", assign_s), M("?assign@$S|QAEAAV12@ABV12@~~@Z", "pppp", assign_spn),
    M("?assign@$S|QAEAAV12@PB^~@Z", "ppp", assign_pn), M("?assign@$S|QAEAAV12@PB^@Z", "pp", assign_p),
    M("?assign@$S|QAEAAV12@~^@Z", "ppi", assign_nc),
    M("?append@$S|QAEAAV12@ABV12@@Z", "pp", append_s), M("?append@$S|QAEAAV12@ABV12@~~@Z", "pppp", append_spn),
    M("?append@$S|QAEAAV12@PB^~@Z", "ppp", append_pn), M("?append@$S|QAEAAV12@PB^@Z", "pp", append_p),
    M("?append@$S|QAEAAV12@~^@Z", "ppi", append_nc), M("?push_back@$S|QAEX^@Z", "pi", push_back),
    M("?insert@$S|QAEAAV12@~ABV12@@Z", "ppp", insert_s), M("?insert@$S|QAEAAV12@~ABV12@~~@Z", "ppppp", insert_spn),
    M("?insert@$S|QAEAAV12@~PB^~@Z", "pppp", insert_pn), M("?insert@$S|QAEAAV12@~PB^@Z", "ppp", insert_p),
    M("?insert@$S|QAEAAV12@~~^@Z", "pppi", insert_nc),
    M("?erase@$S|QAEAAV12@~~@Z", "ppp", erase),
    M("?replace@$S|QAEAAV12@~~ABV12@@Z", "pppp", replace_s),
    M("?replace@$S|QAEAAV12@~~ABV12@~~@Z", "pppppp", replace_spn),
    M("?replace@$S|QAEAAV12@~~PB^~@Z", "ppppp", replace_pn), M("?replace@$S|QAEAAV12@~~PB^@Z", "pppp", replace_p),
    M("?replace@$S|QAEAAV12@~~~^@Z", "ppppi", replace_nc),
#define FINDS(n, f)                                                                                                    \
    M("?" n "@$S|QBE~ABV12@~@Z", "ppp", f##_s), M("?" n "@$S|QBE~PB^~~@Z", "pppp", f##_pnn),                            \
        M("?" n "@$S|QBE~PB^~@Z", "ppp", f##_p), M("?" n "@$S|QBE~^~@Z", "pip", f##_c)
    FINDS("find", find), FINDS("rfind", rfind), FINDS("find_first_of", ffo), FINDS("find_last_of", flo),
    FINDS("find_first_not_of", ffno), FINDS("find_last_not_of", flno),
    M("?compare@$S|QBEHABV12@@Z", "pp", compare_s), M("?compare@$S|QBEH~~ABV12@@Z", "pppp", compare_nns),
    M("?compare@$S|QBEH~~ABV12@~~@Z", "pppppp", compare_nnsnn), M("?compare@$S|QBEHPB^@Z", "pp", compare_p),
    M("?compare@$S|QBEH~~PB^@Z", "pppp", compare_nnp), M("?compare@$S|QBEH~~PB^~@Z", "ppppp", compare_nnpn),
    M("?c_str@$S|QBEPB^XZ", "p", c_str), M("?data@$S|QBEPB^XZ", "p", c_str),
    M("?size@$S|QBE~XZ", "p", m_size), M("?length@$S|QBE~XZ", "p", m_size), M("?capacity@$S|QBE~XZ", "p", capacity),
    M("?max_size@$S|QBE~XZ", "p", max_size), M("?empty@$S|QBE_NXZ", "p", empty),
    M("?reserve@$S|QAEX~@Z", "pp", reserve), M("?resize@$S|QAEX~@Z", "pp", resize),
    M("?resize@$S|QAEX~^@Z", "ppi", resize_c), M("?swap@$S|QAEXAAV12@@Z", "pp", m_swap),
    M("?substr@$S|QBE?AV12@~~@Z", "pppp", substr), M("?copy@$S|QBE~PA^~~@Z", "pppp", m_cp),
    M("?_Copy_s@$S|QBE~PA^~~~@Z", "ppppp", m_cp_s),
    M("?at@$S|QAEAA^~@Z", "pp", at), M("?at@$S|QBEAB^~@Z", "pp", at),
    M("??A$S|QAEAA^~@Z", "pp", m_index), M("??A$S|QBEAB^~@Z", "pp", m_index),
    M("?_Tidy@$S|IAEX_N~@Z", "pip", m_tidy), M("?_Grow@$S|IAE_N~_N@Z", "ppi", m_grow),
    M("?_Copy@$S|IAEX~~@Z", "ppp", m_copy), M("?_Eos@$S|IAEX~@Z", "pp", m_eos),
    M("?_Inside@$S|IAE_NPB^@Z", "pp", m_inside),
    M("?_Myptr@$S|IAEPA^XZ", "p", c_str), M("?_Myptr@$S|IBEPB^XZ", "p", c_str),
    F("??$?H$T|YA?AV$s0@ABV10@ABV10@@Z", "ppp", plus_ss), F("??$?H$T|YA?AV$s0@ABV10@PB^@Z", "ppp", plus_sp),
    F("??$?H$T|YA?AV$s0@PB^ABV10@@Z", "ppp", plus_ps), F("??$?H$T|YA?AV$s0@ABV10@^@Z", "ppi", plus_sc),
    F("??$?H$T|YA?AV$s0@^ABV10@@Z", "pip", plus_cs),
    FREE3("?8", eq), FREE3("?9", ne), FREE3("?M", lt), FREE3("?O", gt), FREE3("?N", le), FREE3("?P", ge),
};
#define NENTRIES ((int)(sizeof table / sizeof *table))

/* the elements: char, wchar_t, unsigned short */
static const char *const elems[] = { "D", "_W", "G" };

/* The length of one type in a pattern (after the name): a pointer or
 * reference, a class (V, its name to the @ that ends it), a two-letter or
 * one-letter type */
static size_t type_len(const char *s)
{
    if (!s[0]) return 0;
    if (s[0] == '_') return 2;
    if (s[0] == '?' && s[1] == 'A') return 2 + type_len(s + 2);
    if ((s[0] == 'P' || s[0] == 'A') && (s[1] == 'A' || s[1] == 'B')) return 2 + type_len(s + 2);
    if (s[0] == 'V') {
        size_t i = 1;
        if (!strncmp(s + 1, "$s", 2)) i = 3;
        else if (!strncmp(s + 1, "?$allocator@^@", 14)) i = 15;
        while (s[i] && s[i] != '@') i++;
        return s[i] ? i + 1 : i;
    }
    return 1;
}

/* A piece of a pattern as it is written for the element and the pointer
 * size: $S, $s, $T, ^ and ~ spelt out; on x64 a pointer or reference takes
 * its E (type: only past the name) */
static size_t conv(const char *s, size_t len, const char *el, int type, char *o, size_t n, size_t cap)
{
#define OUT(c) (n + 1 < cap ? (void)(o[n++] = (c)) : (void)0)
    for (size_t i = 0; i < len; i++) {
        const char *r = NULL;
        if (s[i] == '$' && s[i + 1] == 'S') r = "?$basic_string@^U?$char_traits@^@std@@V?$allocator@^@2@@std@@";
        else if (s[i] == '$' && s[i + 1] == 's') r = "?$basic_string@^U?$char_traits@^@std@@V?$allocator@^@2@@";
        else if (s[i] == '$' && s[i + 1] == 'T') r = "^U?$char_traits@^@std@@V?$allocator@^@1@@std@@";
        if (r) {
            n = conv(r, strlen(r), el, 0, o, n, cap);
            i++;
            continue;
        }
        char c = s[i];
        if (c == '^') {
            for (const char *e = el; *e; e++) OUT(*e);
            continue;
        }
        if (c == '~') {
            if (ps == 4) OUT('I');
            else OUT('_'), OUT('K');
            continue;
        }
        OUT(c);
        if (ps == 8 && type && (c == 'P' || c == 'A') && i + 1 < len && (s[i + 1] == 'A' || s[i + 1] == 'B') &&
            !(c == 'A' && i && s[i - 1] == '?'))
            OUT('E');
    }
    o[n] = 0;
    return n;
#undef OUT
}

/* A pattern as the name of one element, for the program's pointer size:
 * the calling convention of a member on x64 (this E, __cdecl), and the
 * arguments' back references (a type longer than one letter, written again,
 * is the digit of its first place; the return type has none) */
static void expand(const char *pat, const char *el, char *o, size_t cap)
{
    const char *t = strchr(pat, '|');
    size_t n = conv(pat, (size_t)(t - pat), el, 0, o, 0, cap);
    t++;
    if (t[0] == '2') {                                  /* data */
        conv(t, strlen(t), el, 1, o, n, cap);
        return;
    }
    if (t[0] == 'Y') n = conv(t, 2, el, 0, o, n, cap), t += 2;
    else if (ps == 8) {
        char cc[5] = { t[0], 'E', t[1], 'A', 0 };
        n = conv(cc, 4, el, 0, o, n, cap), t += 3;
    } else n = conv(t, 3, el, 0, o, n, cap), t += 3;
    if (t[0] == '@') n = conv(t, 1, el, 0, o, n, cap), t++;
    else {
        size_t l = type_len(t);
        n = conv(t, l, el, 1, o, n, cap), t += l;
    }
    char seen[10][160];
    int nseen = 0;
    while (t[0] && !(t[0] == '@' && t[1] == 'Z') && !(t[0] == 'X' && t[1] == 'Z') && t[0] != 'Z') {
        size_t l = type_len(t);
        char one[160];
        conv(t, l, el, 1, one, 0, sizeof one);
        t += l;
        int k = -1;
        for (int i = 0; i < nseen && k < 0; i++)
            if (!strcmp(seen[i], one)) k = i;
        if (k >= 0) {
            char d[2] = { (char)('0' + k), 0 };
            n = conv(d, 1, el, 0, o, n, cap);
            continue;
        }
        if (strlen(one) > 1 && nseen < 10) strcpy(seen[nseen++], one);
        n = conv(one, strlen(one), "", 0, o, n, cap);
    }
    conv(t, strlen(t), el, 0, o, n, cap);
}

static int find(const char *name, int *wide)
{
    if (!strstr(name, "basic_string@")) return -1;
    char buf[512];
    for (int i = 0; i < NENTRIES; i++)
        for (int e = 0; e < 3; e++) {
            expand(table[i].name, elems[e], buf, sizeof buf);
            if (!strcmp(buf, name)) {
                *wide = e > 0;
                return i;
            }
        }
    return -1;
}

static void *fn_of(int i, int wide) { return wide ? table[i].fn2 : table[i].fn1; }

/* npos, where a 32-bit program can read it */
static u64 npos_cell(void)
{
    static u64 cell4, cell8 = ~(u64)0;
    if (ps == 8) return (u64)(uintptr_t)&cell8;
    if (!cell4) {
        uint32_t *p = h32_alloc(4, 0);
        if (!p) return 0;
        *p = 0xffffffffu;
        cell4 = (u64)(uintptr_t)p;
    }
    return cell4;
}

/* ---- for the loaders, through msvcpio.c ---- */

const char *msvcpstr_sig(const char *name, void **fn)
{
    ps = 4;
    int wide, i = find(name, &wide);
    if (i < 0 || table[i].kind != K_FN) return NULL;
    if (fn) *fn = fn_of(i, wide);
    return table[i].sig;
}

uint32_t msvcpstr_native32(const char *name, int make)
{
    ps = 4;
    int wide, i = find(name, &wide);
    if (i < 0 || table[i].kind == K_FN) return 0;
    if (!make) return 1;
    if (table[i].kind == K_DATA) return (uint32_t)npos_cell();
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t made[NENTRIES][2];
    pthread_mutex_lock(&lock);
    if (!made[i][wide]) made[i][wide] = msvcp32_entry(name, table[i].sig, fn_of(i, wide));
    uint32_t at = made[i][wide];
    pthread_mutex_unlock(&lock);
    return at;
}

void *msvcpstr_lookup64(const char *name)
{
    ps = 8;
    int wide, i = find(name, &wide);
    if (i < 0) return NULL;
    if (table[i].kind == K_DATA) return (void *)(uintptr_t)npos_cell();
    return fn_of(i, wide);
}
