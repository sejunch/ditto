/*
 * msvcpio.c: msvcp60 to msvcp140's iostreams and locale (60 to 90 for
 * x86 only so far), for 64-bit and 32-bit programs alike: std::cout,
 * cerr, clog and cin, ios_base,
 * basic_ios, basic_streambuf, basic_ostream, basic_istream and
 * basic_iostream for char, their sentries and manipulators, and the
 * locale under them (locale, _Locimp, locale::id, facet, ctype<char>,
 * numpunct<char>, codecvt<char,char,_Mbstatet>, num_put and num_get);
 * and what msvcp60 to 90 export besides: basic_stringbuf<char>,
 * basic_filebuf<char> and the string and file streams on them.
 *
 * Visual C++'s headers keep most of iostreams in the program: basic_filebuf
 * and basic_stringbuf whole, sputc and sgetc on the buffer pointers,
 * use_facet reading the locale's facet table, the stream classes'
 * constructors laying out the virtual base.  So everything here is laid
 * out as the headers have it, in the program's own pointer size (ps: 4
 * or 8; the offsets below follow it), and a virtual function is always
 * called through the object's vtable, which may be the program's own
 * (its filebuf's overflow, say).  For a 32-bit program such a call goes
 * back into 32-bit code (msvcp32.c: msvcp32_thiscall), and the vtables
 * here hold the 32-bit entries msvcp32.c makes for the members.
 *
 * The names are listed once, as Visual C++ mangles them for x86, with ^
 * for streamsize, ! for streamoff and * for fpos's state type (expand()
 * spells them as the DLL's version has them); to64() writes the x64 form
 * (pointers and references take E, member functions are __cdecl,
 * size_t is unsigned __int64, written ~ here).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msvcp.h"
#include "w64.h"

#define W __attribute__((ms_abi))
typedef uint64_t u64;

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);

struct crt_file;
WINAPI struct crt_file *crt___acrt_iob_func(unsigned i);
WINAPI struct crt_file *crt_fopen(const char *path, const char *mode);
WINAPI struct crt_file *crt__wfopen(const WCHAR *path, const WCHAR *mode);
WINAPI int crt_fclose(struct crt_file *f);
WINAPI int crt__fseeki64(struct crt_file *f, int64_t off, int whence);
WINAPI int64_t crt__ftelli64(struct crt_file *f);
WINAPI int crt_setvbuf(struct crt_file *f, char *buf, int mode, size_t size);
WINAPI size_t crt_fwrite(const void *p, size_t size, size_t n, struct crt_file *f);
WINAPI size_t crt_fread(void *p, size_t size, size_t n, struct crt_file *f);
WINAPI int crt_fputc(int c, struct crt_file *f);
WINAPI int crt_fgetc(struct crt_file *f);
WINAPI int crt_ungetc(int c, struct crt_file *f);
WINAPI int crt_fflush(struct crt_file *f);
uint32_t crt32_file32(void *f);
void *crt32_file64(uint32_t f);

static int ps;          /* the program's pointer size: 4 or 8 (0: no lookup yet) */

#define AT(a) ((uint8_t *)(uintptr_t)(a))
#define EOF_ (-1)

static u64 getp(u64 a) { return ps == 4 ? *(uint32_t *)AT(a) : *(uint64_t *)AT(a); }
static void putp(u64 a, u64 v)
{
    if (ps == 4) *(uint32_t *)AT(a) = (uint32_t)v;
    else *(uint64_t *)AT(a) = v;
}
static int32_t get32(u64 a) { return *(int32_t *)AT(a); }
static void put32(u64 a, int32_t v) { *(int32_t *)AT(a) = v; }
static int64_t get64(u64 a) { int64_t v; memcpy(&v, AT(a), 8); return v; }
static void put64(u64 a, int64_t v) { memcpy(AT(a), &v, 8); }
static u64 ptr(u64 v) { return ps == 4 ? (uint32_t)v : v; }      /* an argument or result used as an address */
/* a streamsize or streamoff in an object (o32: four bytes) */
#define getsz(a) (o32 ? (int64_t)get32(a) : get64(a))
#define putsz(a, v) (o32 ? put32((a), (int32_t)(v)) : put64((a), (v)))

static u64 alloc(size_t n)
{
    void *p = ps == 4 ? h32_alloc(n, 1) : calloc(1, n);
    if (!p) w64_die("C++ 라이브러리에 쓸 메모리가 없습니다", "no memory for the C++ library");
    return (u64)(uintptr_t)p;
}
static void release(u64 p)
{
    if (!p) return;
    if (ps == 4) h32_free(AT(p));
    else free(AT(p));
}
static u64 keep_str(const char *s)
{
    size_t n = strlen(s) + 1;
    u64 p = alloc(n);
    memcpy(AT(p), s, n);
    return p;
}

/* ---- the layouts ---- */

/* msvcp71 to 90 on x86 (o32): streamsize is an int and streamoff a long, so
 * ios_base has no 8-byte member and nothing in the stream classes is
 * aligned to 8; their x64 layouts are msvcp100's */
static int o32;
#define SSZ (o32 ? 4 : 8)               /* a streamsize or streamoff */
/* ios_base: vtable, _Stdstr, _Mystate, _Except, _Fmtfl, _Prec, _Wide, _Arr, _Calls, _Ploc;
 * msvcp60 (Visual C++ 6) has _Stdstr last, after _Ploc */
static int ver;                 /* 0: not chosen yet */
/* (x86 from msvcp100: the vtable pointer takes the class's 8-byte alignment) */
#define IOS_STDSTR (ver == 60 ? 36 : o32 ? 4 : 8)
#define IOS_STATE (ver == 60 ? 4 : IOS_STDSTR + ps)
#define IOS_EXCEPT (IOS_STATE + 4)
#define IOS_FMTFL (IOS_STATE + 8)
#define IOS_PREC (ver == 60 ? 16 : o32 ? 20 : ps == 4 ? 24 : 32)
#define IOS_WIDE (IOS_PREC + SSZ)
#define IOS_ARR (IOS_PREC + 2 * SSZ)
#define IOS_CALLS (IOS_ARR + ps)
#define IOS_PLOC (IOS_ARR + 2 * ps)
#define IOS_SIZE (o32 ? 40 : ps == 4 ? 56 : 72)
/* basic_ios<char>: then _Mystrbuf, _Tiestr, _Fillch */
#define BIOS_SB IOS_SIZE
#define BIOS_TIE (IOS_SIZE + ps)
#define BIOS_FILL (IOS_SIZE + 2 * ps)
#define BIOS_SIZE (o32 ? 52 : ps == 4 ? 72 : 96)
/* basic_ostream<char>: vbptr, the virtual base at OSB; basic_istream<char>: vbptr,
 * _Chcount, the base at ISB; basic_iostream<char>: the istream, the ostream at IOS_OS,
 * the base at IOSB */
#define OSB (o32 ? 4 : 8)
#define ISB (o32 ? 8 : 16)
#define IOS_OS ISB
#define IOSB (o32 ? 12 : 24)
#define OS_SIZE (OSB + BIOS_SIZE)
#define IS_COUNT (o32 ? 4 : 8)
#define IS_SIZE (ISB + BIOS_SIZE)
/* The version whose layouts the objects have: one for the process, the
 * first msvcp DLL whose iostreams it imports (110 to 140 share theirs; 71 to
 * 90 share msvcp100's, with o32 on x86, and msvcp71 has no _Xsgetn_s).
 * msvcp100 (Visual C++ 2010) differs in three places, all
 * of which the program's inline code sees: basic_streambuf has a lock
 * (std::_Mutex, one pointer) before _Gfirst (sbl: its size), its vtable
 * has _Xsgetn_s after xsgetn (sbx: 1), and facet::_Incref and _Decref are
 * not virtual, so a facet's vtable is its destructor and then its own
 * virtual functions (fsh: 2, the slots they come earlier by).  msvcp60 has
 * msvcp71's layouts but for three more: no lock in basic_streambuf and no
 * _Lock and _Unlock in its vtable (nlk: 2, the slots after them come
 * earlier by), _Stdstr at the end of ios_base, and facets with fewer
 * virtual functions (ctype<char> has no do_widen and do_narrow, num_put and
 * num_get no __int64 forms). */
static int sbl, sbx, fsh, nlk;
static int built;               /* the objects are made: the version is fixed */

/* basic_streambuf<char>: vtable, (msvcp100: _Mylock), _Gfirst, _Pfirst, _IGfirst,
 * _IPfirst, _Gnext, _Pnext, _IGnext, _IPnext, _Gcount, _Pcount, _IGcount, _IPcount,
 * _Plocale */
#define SB_GFIRST (ps + sbl)
#define SB_IGFIRST (3 * ps + sbl)
#define SB_IPFIRST (4 * ps + sbl)
#define SB_IGNEXT (7 * ps + sbl)
#define SB_IPNEXT (8 * ps + sbl)
#define SB_GCOUNT (9 * ps + sbl)
#define SB_IGCOUNT (9 * ps + 8 + sbl)
#define SB_IPCOUNT (10 * ps + 8 + sbl)
#define SB_PLOC (11 * ps + 8 + sbl)
#define SB_SIZE (12 * ps + 8 + sbl)
/* facet: vtable, _Refs; _Locimp: then _Facetvec, _Facetcount, _Catmask, _Xparent, _Name */
#define FAC_REFS ps
#define LI_VEC (2 * ps)
#define LI_COUNT (3 * ps)
#define LI_CATMASK (4 * ps)
#define LI_XPARENT (4 * ps + 4)
#define LI_NAME (4 * ps + 8)
/* ctype<char>: _Ctype { _Page, _Table, _Delfl, _LocaleName }; numpunct<char>:
 * _Grouping, _Dp, _Kseparator, _Falsename, _Truename */
#define CT_TABLE (3 * ps)
#define CT_DELFL (4 * ps)
#define NP_GROUPING (2 * ps)
#define NP_DP (3 * ps)
#define NP_KSEP (3 * ps + 1)
#define NP_FALSE (4 * ps)
#define NP_TRUE (5 * ps)

/* ios_base's constants */
#define F_SKIPWS 0x1
#define F_UNITBUF 0x2
#define F_UPPERCASE 0x4
#define F_SHOWBASE 0x8
#define F_SHOWPOINT 0x10
#define F_SHOWPOS 0x20
#define F_LEFT 0x40
#define F_INTERNAL 0x100
#define F_DEC 0x200
#define F_OCT 0x400
#define F_HEX 0x800
#define F_SCIENTIFIC 0x1000
#define F_FIXED 0x2000
#define F_BOOLALPHA 0x4000
#define F_ADJUST 0x1c0
#define F_BASE 0xe00
#define F_FLOAT 0x3000
#define S_EOF 0x1
#define S_FAIL 0x2
#define S_BAD 0x4
#define S_MASK 0x17

/* the facets' ids (locale::id), fixed here; the program's own come after */
enum { ID_CTYPE = 1, ID_NUMPUNCT, ID_CODECVT, ID_NUMPUT, ID_NUMGET, NIDS };

/* ---- virtual calls ---- */

/* fn(object, ...) through slot of the object's vtable.  sig: one letter an
 * argument (p, i: one 32-bit slot on x86; q: a 64-bit value, two; z: a streamsize
 * or streamoff, one with o32, else two; F: an
 * fpos<_Mbstatet> by value, given by its address: six slots on x86, the
 * address on x64; I: an 8-byte iterator by value, given by its address) */
static u64 vcall(u64 obj, int slot, const char *sig, ...)
{
    u64 a[8] = { 0 };
    int n = (int)strlen(sig);
    va_list ap;
    va_start(ap, sig);
    for (int i = 0; i < n && i < 8; i++) a[i] = va_arg(ap, u64);
    va_end(ap);
    u64 fn = getp(getp(obj) + (u64)slot * (u64)ps);
    if (ps == 8) {
        typedef u64 (W *f6)(u64, u64, u64, u64, u64, u64, u64, u64, u64);
        return ((f6)(uintptr_t)fn)(obj, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    }
    uint32_t s[24];
    int k = 0;
    for (int i = 0; i < n && i < 8; i++) switch (sig[i]) {
        case 'z': case 'q':
            s[k++] = (uint32_t)a[i];
            if (sig[i] == 'q' || !o32) s[k++] = (uint32_t)(a[i] >> 32);
            break;
        case 'F': memcpy(s + k, AT(a[i]), 24), k += 6; break;
        case 'I': memcpy(s + k, AT(a[i]), 8), k += 2; break;
        default: s[k++] = (uint32_t)a[i]; break;
        }
    return (u64)(int64_t)(int32_t)msvcp32_thiscall((uint32_t)fn, (uint32_t)obj, s, k);
}

/* a plain function of the program's (a manipulator), one pointer argument */
static u64 call1(u64 fn, u64 arg)
{
    if (ps == 8) return ((u64 (W *)(u64))(uintptr_t)fn)(arg);
    uint32_t s = (uint32_t)arg;
    return msvcp32_call((uint32_t)fn, &s, 1);
}

/* the deleting destructor every vtable here starts with: slot 0 */
static void vdelete(u64 obj) { vcall(obj, 0, "i", (u64)1); }

/* ---- basic_streambuf<char>: the buffer pointers ---- */

enum { V_DTOR, V_LOCK, V_UNLOCK, V_OVERFLOW, V_PBACKFAIL, V_SHOWMANYC, V_UNDERFLOW, V_UFLOW, V_XSGETN, V_XSPUTN,
       V_SEEKOFF, V_SEEKPOS, V_SETBUF, V_SYNC, V_IMBUE, NSBV };
/* a slot of basic_streambuf's vtable, as the version has it (msvcp100: _Xsgetn_s after xsgetn;
 * msvcp60: no _Lock and _Unlock) */
#define SV(v) (((v) > V_XSGETN ? (v) + sbx : (v)) - ((v) > V_UNLOCK ? nlk : 0))
/* a facet's own virtual function, by its slot in msvcp110 to 140 */
#define FV(n) ((n) - fsh)
/* a do_put of num_put by its slot in msvcp110 to 140 (msvcp60: no __int64 forms, at 6 and 7) */
#define NPS(n) (FV(n) - (ver == 60 && (n) >= 8 ? 2 : 0))

static u64 gnext(u64 sb) { return getp(getp(sb + SB_IGNEXT)); }
static u64 pnext(u64 sb) { return getp(getp(sb + SB_IPNEXT)); }
static int64_t gnavail(u64 sb) { return gnext(sb) ? get32(getp(sb + SB_IGCOUNT)) : 0; }
static int64_t pnavail(u64 sb) { return pnext(sb) ? get32(getp(sb + SB_IPCOUNT)) : 0; }
static void gadvance(u64 sb, int n)
{
    putp(getp(sb + SB_IGNEXT), gnext(sb) + (u64)(int64_t)n);
    u64 c = getp(sb + SB_IGCOUNT);
    put32(c, get32(c) - n);
}
static void padvance(u64 sb, int n)
{
    putp(getp(sb + SB_IPNEXT), pnext(sb) + (u64)(int64_t)n);
    u64 c = getp(sb + SB_IPCOUNT);
    put32(c, get32(c) - n);
}

static void sb_init(u64 sb)
{
    for (int i = 1; i <= 8 + (sbl > 0); i++) putp(sb + (u64)i * (u64)ps, 0);   /* and _Mylock */
    put32(sb + SB_GCOUNT, 0);
    put32(sb + SB_GCOUNT + 4, 0);
    putp(sb + SB_IGFIRST, sb + SB_GFIRST);
    putp(sb + SB_IPFIRST, sb + SB_GFIRST + ps);
    putp(sb + SB_IGNEXT, sb + SB_GFIRST + 4 * ps);
    putp(sb + SB_IPNEXT, sb + SB_GFIRST + 5 * ps);
    putp(sb + SB_IGCOUNT, sb + SB_GCOUNT);
    putp(sb + SB_IPCOUNT, sb + SB_GCOUNT + 4);
}

static int sputc(u64 sb, int c)
{
    if (pnavail(sb) > 0) {
        *AT(pnext(sb)) = (uint8_t)c;
        padvance(sb, 1);
        return (uint8_t)c;
    }
    return (int)vcall(sb, SV(V_OVERFLOW), "i", (u64)(uint8_t)c);
}
static int sgetc(u64 sb) { return gnavail(sb) > 0 ? *AT(gnext(sb)) : (int)vcall(sb, SV(V_UNDERFLOW), ""); }
static int sbumpc(u64 sb)
{
    if (gnavail(sb) > 0) {
        int c = *AT(gnext(sb));
        gadvance(sb, 1);
        return c;
    }
    return (int)vcall(sb, SV(V_UFLOW), "");
}
static int snextc(u64 sb)
{
    if (gnavail(sb) > 1) {
        gadvance(sb, 1);
        return *AT(gnext(sb));
    }
    return sbumpc(sb) == EOF_ ? EOF_ : sgetc(sb);
}
static int64_t sputn(u64 sb, u64 p, int64_t n) { return (int64_t)vcall(sb, SV(V_XSPUTN), "pz", p, (u64)n); }
/* sputn of winrun's own text: a 32-bit program's xsputn needs it below 4 GiB */
static int64_t sputn_c(u64 sb, const void *p, int64_t n)
{
    if (ps == 8 || !((uintptr_t)p >> 32)) return sputn(sb, (u64)(uintptr_t)p, n);
    u64 low = alloc((size_t)n + 1);
    memcpy(AT(low), p, (size_t)n);
    int64_t r = sputn(sb, low, n);
    release(low);
    return r;
}
static int64_t sgetn(u64 sb, u64 p, int64_t n) { return (int64_t)vcall(sb, SV(V_XSGETN), "pz", p, (u64)n); }
static int pubsync(u64 sb) { return (int)vcall(sb, SV(V_SYNC), ""); }
static int sputbackc(u64 sb, int c)
{
    u64 g = gnext(sb);
    if (g && getp(getp(sb + SB_IGFIRST)) < g && AT(g)[-1] == (uint8_t)c) {
        gadvance(sb, -1);
        return (uint8_t)c;
    }
    return (int)vcall(sb, SV(V_PBACKFAIL), "i", (u64)(uint8_t)c);
}
static int sungetc(u64 sb)
{
    u64 g = gnext(sb);
    if (g && getp(getp(sb + SB_IGFIRST)) < g) {
        gadvance(sb, -1);
        return *AT(g - 1);
    }
    return (int)vcall(sb, SV(V_PBACKFAIL), "i", (u64)(uint32_t)EOF_);
}

/* ---- the locale ---- */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static u64 classic_imp, global_imp, classic_loc;     /* _Locimp *, _Locimp *, locale */
static u64 facets[NIDS];                             /* ours, by id */
static u64 id_obj[NIDS], id_cnt;                     /* the exported locale::id objects, _Id_cnt */
static u64 ctype_table;

static int own_facet(u64 f);
/* msvcp100's _Incref and _Decref are not virtual: the count is the facet's
 * own (a size_t, whose low half counts here), and _Decref gives the facet
 * back at 0 for its caller to delete */
static void incref(u64 f)
{
    if (own_facet(f) || fsh) __atomic_add_fetch((uint32_t *)AT(f + FAC_REFS), 1, __ATOMIC_ACQ_REL);
    else vcall(f, 1, "");
}
static void decref(u64 f)
{
    if (own_facet(f)) {
        __atomic_sub_fetch((uint32_t *)AT(f + FAC_REFS), 1, __ATOMIC_ACQ_REL);   /* ours stay */
        return;
    }
    u64 r = fsh ? (__atomic_sub_fetch((uint32_t *)AT(f + FAC_REFS), 1, __ATOMIC_ACQ_REL) == 0 ? f : 0)
                : ptr(vcall(f, 2, ""));
    if (r) vdelete(r);
}

static u64 getfacet(u64 imp, u64 id)
{
    u64 f = id < getp(imp + LI_COUNT) ? getp(getp(imp + LI_VEC) + id * (u64)ps) : 0;
    if (f || !*AT(imp + LI_XPARENT)) return f;
    return id < getp(global_imp + LI_COUNT) ? getp(getp(global_imp + LI_VEC) + id * (u64)ps) : 0;
}

/* a locale's _Locimp, or the global one for none */
static u64 loc_imp(u64 loc) { return loc && getp(loc) ? getp(loc) : global_imp; }
static u64 ios_facet(u64 ios, int id) { return getfacet(loc_imp(getp(ios + IOS_PLOC)), (u64)id); }

static u64 new_locale(u64 imp)
{
    u64 l = alloc((size_t)ps);
    putp(l, imp);
    incref(imp);
    return l;
}
static void free_locale(u64 l)
{
    if (!l) return;
    if (getp(l)) decref(getp(l));
    release(l);
}

/* a std::string by value: _Bx (16 bytes or a pointer), _Mysize, _Myres; msvcp71 to
 * 90 (msvcpstr.c) have the allocator first, padded to a pointer */
#define STR_BX (ver && ver < 100 ? (u64)ps : 0)
/* msvcp60's (msvcpstr.c): the allocator (padded), _Ptr, _Len, _Res; _Ptr is 0 or one
 * byte into a block of _Res + 2, after the count of the strings sharing it */
#define STR6_PTR ((u64)ps)
#define STR6_LEN (2 * (u64)ps)
/* (n bytes at t, which need not end there) */
static void make_string_n(u64 s, const void *t, size_t n)
{
    if (ver == 60) {
        memset(AT(s), 0, 4 * (size_t)ps);
        if (!n) return;
        size_t res = n | 31;
        u64 b = alloc(res + 2);
        memcpy(AT(b + 1), t, n);
        putp(s + STR6_PTR, b + 1), putp(s + STR6_LEN, n), putp(s + STR6_LEN + ps, res);
        return;
    }
    memset(AT(s), 0, 16 + STR_BX);
    s += STR_BX;
    if (n < 16) memcpy(AT(s), t, n), AT(s)[n] = 0;
    else {
        u64 p = alloc(n + 1);
        memcpy(AT(p), t, n);
        AT(p)[n] = 0;
        putp(s, p);
    }
    putp(s + 16, n);
    putp(s + 16 + ps, n < 16 ? 15 : n);
}
static void make_string(u64 s, const char *t) { make_string_n(s, t, strlen(t)); }
/* a string's text (terminated) and its length */
static u64 str_data(u64 s)
{
    static u64 none;
    if (ver == 60 && !getp(s + STR6_PTR) && !none) none = alloc(4);
    if (ver == 60) return getp(s + STR6_PTR) ? getp(s + STR6_PTR) : none;
    s += STR_BX;
    return getp(s + 16 + ps) > 15 ? getp(s) : s;
}
static u64 str_size(u64 s) { return getp(s + (ver == 60 ? STR6_LEN : STR_BX + 16)); }

/* ---- ios_base, basic_ios ---- */

static u64 os_ios(u64 o) { return o + (u64)(int64_t)get32(getp(o) + 4); }   /* through the vbtable */

static int rdstate(u64 ios) { return get32(ios + IOS_STATE); }
static int flags(u64 ios) { return get32(ios + IOS_FMTFL); }
static u64 rdbuf(u64 ios) { return getp(ios + BIOS_SB); }

static void ios_clear(u64 ios, int st, int reraise)
{
    st &= S_MASK;
    put32(ios + IOS_STATE, st);
    int hit = st & get32(ios + IOS_EXCEPT);
    if (!hit) return;
    (void)reraise;
    const char *what = hit & S_BAD ? "ios_base::badbit set" : hit & S_FAIL ? "ios_base::failbit set" :
                                                                            "ios_base::eofbit set";
    if (ps == 4) msvcp32_throw_failure(what);
    w64_cxx_throw_here(CXX_FAILURE, what, 1);         /* io_errc::stream */
    /* reached by no guard (not the program's call): the state stays set */
}
static void bios_clear(u64 ios, int st, int rr) { ios_clear(ios, st | (rdbuf(ios) ? 0 : S_BAD), rr); }
static void ios_setstate(u64 ios, int st)
{
    if (st) bios_clear(ios, rdstate(ios) | st, 0);
}

static void ios_init(u64 ios)
{
    putp(ios + IOS_STDSTR, 0);
    put32(ios + IOS_STATE, 0);
    put32(ios + IOS_EXCEPT, 0);
    put32(ios + IOS_FMTFL, F_SKIPWS | F_DEC);
    putsz(ios + IOS_PREC, 6);
    putsz(ios + IOS_WIDE, 0);
    putp(ios + IOS_ARR, 0);
    putp(ios + IOS_CALLS, 0);
    putp(ios + IOS_PLOC, new_locale(global_imp));
}

/* the long and pointer words (iword, pword): { next, index, long, void * } */
static u64 ios_word(u64 ios, int idx, int pw)
{
    u64 n = getp(ios + IOS_ARR);
    while (n && get32(n + ps) != idx) n = getp(n);
    if (!n) {
        n = alloc((size_t)(4 * ps));
        putp(n, getp(ios + IOS_ARR));
        put32(n + ps, idx);
        putp(ios + IOS_ARR, n);
    }
    return n + (u64)(pw ? 3 * ps : 2 * ps);
}

static void ios_dtor(u64 ios)
{
    for (u64 n = getp(ios + IOS_ARR), next; n; n = next) {
        next = getp(n);
        release(n);
    }
    putp(ios + IOS_ARR, 0);
    free_locale(getp(ios + IOS_PLOC));
    putp(ios + IOS_PLOC, 0);
}

static int ct_widen(u64 ios, int c)
{
    u64 f = ios_facet(ios, ID_CTYPE);
    if (!f || f == facets[ID_CTYPE] || ver == 60) return (char)c;     /* msvcp60: widen is not virtual */
    return (char)vcall(f, FV(8), "i", (u64)(uint8_t)c);
}

static void bios_init(u64 ios, u64 sb, int isstd)
{
    ios_init(ios);
    putp(ios + BIOS_SB, sb);
    putp(ios + BIOS_TIE, 0);
    *AT(ios + BIOS_FILL) = (uint8_t)ct_widen(ios, ' ');
    if (!sb) ios_setstate(ios, S_BAD);
    if (isstd) putp(ios + IOS_STDSTR, 1);
}

/* ---- the objects winrun makes ---- */

enum { VT_IOS, VT_BIOS, VT_SB, VT_STDBUF, VT_OS, VT_IS, VT_IOSTREAM,
       VT_SSB, VT_FB, VT_ISS, VT_OSS, VT_SS, VT_IFS, VT_OFS, VT_FS,        /* msvcp71 to 90's buffers and streams */
       VT_FACET, VT_LOCIMP, VT_CTYPE, VT_NUMPUNCT,
       VT_CODECVT, VT_NUMPUT, VT_NUMGET, NVT };
static u64 vt[NVT];                 /* each at its first slot */
static u64 vbt_os, vbt_is, vbt_iosi, vbt_ioso;
static u64 std_out, std_err, std_log, std_in;         /* the objects */
static u64 ptr_cell[4];                                 /* _Ptr_cout and kin */
static u64 init_cnt, ios_index;
static u64 stdbuf[3];

static void sb_construct(u64 sb, u64 vtab)
{
    putp(sb, vtab);
    sb_init(sb);
    putp(sb + SB_PLOC, new_locale(global_imp));
}

/* a buffer on the C runtime's stdin, stdout or stderr: a basic_streambuf,
 * then its 64-bit FILE (no buffer of its own: the FILE's does that), found
 * when first used, as the loader makes the streams before the C runtime is up */
static struct crt_file *stdbuf_file(u64 sb)
{
    int64_t f = get64(sb + SB_SIZE);
    if (f < 3) put64(sb + SB_SIZE, f = (int64_t)(uintptr_t)crt___acrt_iob_func((unsigned)f));   /* at first use */
    return (struct crt_file *)(uintptr_t)f;
}

static u64 make_stdbuf(int which)
{
    u64 sb = alloc((size_t)SB_SIZE + 8);
    sb_construct(sb, vt[VT_STDBUF]);
    put64(sb + SB_SIZE, which);                         /* the stream's number until it is used */
    return sb;
}

static u64 make_ostream(u64 sb, u64 tie, int fl)
{
    u64 o = alloc((size_t)OS_SIZE), ios = o + OSB;
    putp(o, vbt_os);
    putp(ios, vt[VT_OS]);
    bios_init(ios, sb, 1);
    putp(ios + BIOS_TIE, tie);
    put32(ios + IOS_FMTFL, flags(ios) | fl);
    return o;
}

static void build(void);

static void make_objects(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, build);
}

/* ---- number formatting (num_put) ---- */

enum { N_BOOL, N_LONG, N_ULONG, N_LL, N_ULL, N_DOUBLE, N_PTR };

static int np_text(u64 ios, int kind, int64_t iv, double dv, char *b, size_t cap, int *pre)
{
    int fl = flags(ios), n;
    char f[16], *p = f;
    *p++ = '%';
    *pre = 0;
    if (kind == N_BOOL) {
        if (fl & F_BOOLALPHA) {
            u64 np = ios_facet(ios, ID_NUMPUNCT);
            const char *s = iv ? "true" : "false";
            if (np && np != facets[ID_NUMPUNCT]) {                /* the program's own numpunct */
                u64 str = alloc(48);
                vcall(np, FV(iv ? 7 : 6), "p", str);
                snprintf(b, cap, "%s", (char *)AT(str_data(str)));
                release(str);
                return (int)strlen(b);
            }
            return snprintf(b, cap, "%s", s);
        }
        kind = N_LONG;
    }
    if (kind == N_PTR) return snprintf(b, cap, "%0*llX", 2 * ps, (unsigned long long)iv);
    if (kind == N_DOUBLE) {
        int ff = fl & F_FLOAT;
        long long prec = getsz(ios + IOS_PREC);
        if (prec <= 0 && ff != F_FIXED) prec = 6;
        if (prec > 100) prec = 100;
        if (fl & F_SHOWPOS) *p++ = '+';
        if (fl & F_SHOWPOINT) *p++ = '#';
        if (ff != (F_FIXED | F_SCIENTIFIC)) *p++ = '.', *p++ = '*';
        char c = ff == F_FIXED ? 'f' : ff == F_SCIENTIFIC ? 'e' : ff == (F_FIXED | F_SCIENTIFIC) ? 'a' : 'g';
        *p++ = (fl & F_UPPERCASE) ? (char)(c - 32) : c;
        *p = 0;
        n = ff == (F_FIXED | F_SCIENTIFIC) ? snprintf(b, cap, f, dv) : snprintf(b, cap, f, (int)prec, dv);
        if (n > 0 && (b[0] == '+' || b[0] == '-')) *pre = 1;
        if (n > 1 && b[*pre] == '0' && (b[*pre + 1] == 'x' || b[*pre + 1] == 'X')) *pre += 2;
        return n < (int)cap ? n : (int)cap - 1;
    }
    int base = fl & F_BASE, sgn = (kind == N_LONG || kind == N_LL) && base != F_OCT && base != F_HEX;
    if (sgn && (fl & F_SHOWPOS)) *p++ = '+';
    if (fl & F_SHOWBASE) *p++ = '#';
    *p++ = 'l', *p++ = 'l';
    *p++ = base == F_OCT ? 'o' : base == F_HEX ? ((fl & F_UPPERCASE) ? 'X' : 'x') : sgn ? 'd' : 'u';
    *p = 0;
    if (kind == N_LONG) iv = sgn ? (int64_t)(int32_t)iv : (int64_t)(uint32_t)iv;    /* long is 32 bits */
    if (kind == N_ULONG) iv = (int64_t)(uint32_t)iv;
    n = snprintf(b, cap, f, (long long)iv);
    if (n > 0 && (b[0] == '+' || b[0] == '-')) *pre = 1;
    if (base == F_HEX && (fl & F_SHOWBASE) && n > 1 && b[1] != '0' && (b[1] == 'x' || b[1] == 'X')) *pre = 2;
    return n;
}

/* writes the field padded to the stream's width (which goes back to 0); 0: failed */
static int put_field(u64 sb, u64 ios, int fill, const char *b, int n, int pre)
{
    int64_t w = getsz(ios + IOS_WIDE), pad = w > n ? w - n : 0;
    int adj = flags(ios) & F_ADJUST, ok = 1;
    putsz(ios + IOS_WIDE, 0);
    if (adj != F_INTERNAL) pre = adj == F_LEFT ? n : 0;
    for (int i = 0; i < pre; i++) ok &= sputc(sb, b[i]) != EOF_;
    for (; pad > 0 && ok; pad--) ok &= sputc(sb, fill) != EOF_;
    if (ok && n > pre) ok = sputn_c(sb, b + pre, n - pre) == n - pre;
    return ok;
}

/* num_put's do_put for ours: 0 if writing failed */
static int np_put(u64 sb, u64 ios, int fill, int kind, int64_t iv, double dv)
{
    char b[400];
    int pre, n = np_text(ios, kind, iv, dv, b, sizeof b, &pre);
    if (n < 0) n = 0;
    return sb && put_field(sb, ios, fill, b, n, pre);
}

/* the num_put of the stream's locale: ours directly, a program's by its do_put */
static int np_slot(int kind)
{
    static const int slot[] = { [N_BOOL] = 10, [N_LONG] = 9, [N_ULONG] = 8, [N_LL] = 7, [N_ULL] = 6, [N_DOUBLE] = 5,
                                [N_PTR] = 3 };
    return NPS(slot[kind]);
}

static int os_num(u64 ios, int kind, int64_t iv, double dv)
{
    u64 f = ios_facet(ios, ID_NUMPUT), sb = rdbuf(ios);
    int fill = *AT(ios + BIOS_FILL);
    if (!f || f == facets[ID_NUMPUT]) return np_put(sb, ios, fill, kind, iv, dv);
    u64 low = alloc(32), itp = low, rp = low + 16;     /* the iterator, the result: where the program can see them */
    uint8_t *it = AT(itp), *ret = AT(rp);
    if (ps == 4) memcpy(it + 4, &sb, 4);
    else memcpy(it + 8, &sb, 8);
    if (kind == N_DOUBLE) {
        u64 fn = getp(getp(f) + (u64)np_slot(kind) * (u64)ps);
        if (ps == 8)
            ((u64 (W *)(u64, u64, u64, u64, u64, double))(uintptr_t)fn)(f, rp, itp, ios, (u64)fill, dv);
        else {
            uint32_t s[8] = { (uint32_t)rp, 0, (uint32_t)sb, (uint32_t)ios, (uint32_t)fill };
            memcpy(s + 5, &dv, 8);
            msvcp32_thiscall((uint32_t)fn, (uint32_t)f, s, 7);
        }
    } else vcall(f, np_slot(kind), kind == N_LL || kind == N_ULL ? "pIpiq" : "pIpip", rp, itp, ios, (u64)fill, (u64)iv);
    int failed = ret[0];
    release(low);
    return !failed;
}

/* ---- number parsing (num_get) ---- */

static int is_digit_in(int c, int base)
{
    if (c >= '0' && c <= '9') return c - '0' < base;
    if (base == 16) return (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    return 0;
}

/* reads an integer field: its text in b, its base back; 0 if no digits */
static int ng_int(u64 sb, u64 ios, char *b, int cap, int *base, int *st)
{
    int bf = flags(ios) & F_BASE, n = 0, digits = 0;
    *base = bf == F_OCT ? 8 : bf == F_HEX ? 16 : bf == F_DEC ? 10 : 0;
    int c = sgetc(sb);
    if (c == '+' || c == '-') b[n++] = (char)c, c = snextc(sb);
    if ((*base == 0 || *base == 16) && c == '0') {
        digits = 1;
        b[n++] = '0';
        c = snextc(sb);
        if (c == 'x' || c == 'X') {
            b[n++] = (char)c, c = snextc(sb);
            *base = 16;
            digits = 0;
        } else if (*base == 0) *base = 8;
    }
    if (*base == 0) *base = 10;
    while (c != EOF_ && is_digit_in(c, *base)) {
        if (n < cap - 1) b[n++] = (char)c;
        digits = 1;
        c = snextc(sb);
    }
    b[n] = 0;
    if (c == EOF_) *st |= S_EOF;
    if (!digits) *st |= S_FAIL;
    return digits;
}

static int ng_float(u64 sb, char *b, int cap, int *st)
{
    int n = 0, digits = 0, c = sgetc(sb);
#define TAKE() (n < cap - 1 ? (void)(b[n++] = (char)c) : (void)0, c = snextc(sb))
    if (c == '+' || c == '-') TAKE();
    while (c >= '0' && c <= '9') digits = 1, TAKE();
    if (c == '.') {
        TAKE();
        while (c >= '0' && c <= '9') digits = 1, TAKE();
    }
    if (digits && (c == 'e' || c == 'E')) {
        TAKE();
        if (c == '+' || c == '-') TAKE();
        while (c >= '0' && c <= '9') TAKE();
    }
#undef TAKE
    b[n] = 0;
    if (c == EOF_) *st |= S_EOF;
    if (!digits) *st |= S_FAIL;
    return digits;
}

enum { G_BOOL, G_USHORT, G_UINT, G_LONG, G_ULONG, G_LL, G_ULL, G_FLOAT, G_DOUBLE, G_LDOUBLE, G_PTR, G_SHORT, G_INT };

/* reads one value of that kind into out (its size the kind's) */
static void ng_get(u64 sb, u64 ios, int kind, u64 out, int *st)
{
    char b[400];
    int base;
    if (kind == G_FLOAT || kind == G_DOUBLE || kind == G_LDOUBLE) {
        double d = 0;
        if (ng_float(sb, b, sizeof b, st)) {
            errno = 0;
            d = strtod(b, NULL);
            if (errno == ERANGE) *st |= S_FAIL;
        }
        if (kind == G_FLOAT) {
            float f = (float)d;
            memcpy(AT(out), &f, 4);
        } else memcpy(AT(out), &d, 8);
        return;
    }
    if (kind == G_BOOL && (flags(ios) & F_BOOLALPHA)) {
        static const char *const names[2] = { "false", "true" };
        int c = sgetc(sb), n = 0, live = 3, v = -1;
        while (live && c != EOF_) {
            for (int i = 0; i < 2; i++)
                if ((live >> i & 1) && names[i][n] != c) live &= ~(1 << i);
            if (!live) break;
            n++;
            c = snextc(sb);
            for (int i = 0; i < 2; i++)
                if ((live >> i & 1) && !names[i][n]) v = i;
            if (v >= 0) break;
        }
        if (c == EOF_) *st |= S_EOF;
        if (v < 0) *st |= S_FAIL;
        *AT(out) = v > 0;
        return;
    }
    int fl = flags(ios);
    if (kind == G_PTR) put32(ios + IOS_FMTFL, (fl & ~F_BASE) | F_HEX);
    int ok = ng_int(sb, ios, b, sizeof b, &base, st);
    put32(ios + IOS_FMTFL, fl);
    int neg = b[0] == '-';
    errno = 0;
    unsigned long long u = ok ? strtoull(b, NULL, base) : 0;
    long long s = ok ? strtoll(b, NULL, base) : 0;
    int range = errno == ERANGE;
    switch (kind) {
    case G_BOOL:
        if (ok && (s == 0 || s == 1)) *AT(out) = (uint8_t)s;
        else if (ok) *st |= S_FAIL, *AT(out) = 1;
        break;
    case G_SHORT: case G_INT: case G_LONG: {
        long long lo = kind == G_SHORT ? SHRT_MIN : INT_MIN, hi = kind == G_SHORT ? SHRT_MAX : INT_MAX;
        if (range || s < lo || s > hi) *st |= S_FAIL, s = s < 0 ? lo : hi;
        if (kind == G_SHORT) *(int16_t *)AT(out) = (int16_t)s;
        else put32(out, (int32_t)s);
        break;
    }
    case G_USHORT: case G_UINT: case G_ULONG: {
        unsigned long long hi = kind == G_USHORT ? 0xffffu : 0xffffffffu;
        if (neg) u = (unsigned long long)-s;
        if (range || (neg ? (unsigned long long)-s > hi : u > hi)) *st |= S_FAIL, u = hi;
        if (kind == G_USHORT) *(uint16_t *)AT(out) = (uint16_t)u;
        else put32(out, (int32_t)(uint32_t)u);
        break;
    }
    case G_LL:
        if (range) *st |= S_FAIL;
        put64(out, s);
        break;
    case G_ULL:
        if (range) *st |= S_FAIL;
        put64(out, (int64_t)u);
        break;
    case G_PTR: putp(out, u); break;
    }
}

/* ---- the prefixes and suffixes (the sentries' work) ---- */

static void os_flush(u64 o);

static int os_prefix(u64 o)
{
    u64 ios = os_ios(o), tie;
    if (rdstate(ios)) return 0;
    if ((tie = getp(ios + BIOS_TIE)) && tie != o) os_flush(tie);
    return !rdstate(ios);
}

static void os_osfx(u64 o)
{
    u64 ios = os_ios(o);
    if (!rdstate(ios) && (flags(ios) & F_UNITBUF) && pubsync(rdbuf(ios)) == EOF_) ios_setstate(ios, S_BAD);
}

static void sb_lock(u64 sb, int on)
{
    if (sb && !nlk) vcall(sb, on ? V_LOCK : V_UNLOCK, "");
}

static void os_flush(u64 o)
{
    u64 ios = os_ios(o), sb = rdbuf(ios);
    if (!sb) return;
    sb_lock(sb, 1);
    if (!rdstate(ios) && pubsync(sb) == EOF_) ios_setstate(ios, S_BAD);
    sb_lock(sb, 0);
}

static int is_prefix(u64 i, int noskip)
{
    u64 ios = os_ios(i), sb = rdbuf(ios), tie;
    if (!rdstate(ios)) {
        if ((tie = getp(ios + BIOS_TIE))) os_flush(tie);
        if (!noskip && (flags(ios) & F_SKIPWS)) {
            u64 ct = ios_facet(ios, ID_CTYPE);
            u64 tab = ct ? getp(ct + CT_TABLE) : ctype_table;
            int c = sgetc(sb);
            while (c != EOF_ && (*(int16_t *)AT(tab + 2 * (u64)(uint8_t)c) & 0x48)) c = snextc(sb);
            if (c == EOF_) ios_setstate(ios, S_EOF);
        }
        if (!rdstate(ios)) return 1;
    }
    ios_setstate(ios, S_FAIL);
    return 0;
}

/* ---- ios_base's members ---- */

static u64 W ib_flags(u64 s) { return (uint32_t)flags(s); }
static u64 W ib_flags_set(u64 s, u64 f)
{
    int o = flags(s);
    put32(s + IOS_FMTFL, (int)f);
    return (uint32_t)o;
}
static u64 W ib_setf(u64 s, u64 f) { return ib_flags_set(s, (uint32_t)(flags(s) | (int)f)); }
static u64 W ib_setf2(u64 s, u64 f, u64 m) { return ib_flags_set(s, (uint32_t)((flags(s) & ~(int)m) | ((int)f & (int)m))); }
static u64 W ib_unsetf(u64 s, u64 f)
{
    put32(s + IOS_FMTFL, flags(s) & ~(int)f);
    return 0;
}
static u64 W ib_prec(u64 s) { return (u64)getsz(s + IOS_PREC); }
static u64 W ib_prec_set(u64 s, u64 v)
{
    u64 o = (u64)getsz(s + IOS_PREC);
    putsz(s + IOS_PREC, (int64_t)v);
    return o;
}
static u64 W ib_width(u64 s) { return (u64)getsz(s + IOS_WIDE); }
static u64 W ib_width_set(u64 s, u64 v)
{
    u64 o = (u64)getsz(s + IOS_WIDE);
    putsz(s + IOS_WIDE, (int64_t)v);
    return o;
}
static u64 W ib_rdstate(u64 s) { return (uint32_t)rdstate(s); }
static u64 W ib_clear2(u64 s, u64 st, u64 rr) { ios_clear(s, (int)st, (uint8_t)rr); return 0; }
static u64 W ib_clear(u64 s, u64 st) { ios_clear(s, (int)st, 0); return 0; }
static u64 W ib_setstate2(u64 s, u64 st, u64 rr) { ios_clear(s, rdstate(s) | (int)st, (uint8_t)rr); return 0; }
static u64 W ib_setstate(u64 s, u64 st) { ios_clear(s, rdstate(s) | (int)st, 0); return 0; }
static u64 W ib_good(u64 s) { return rdstate(s) == 0; }
static u64 W ib_eof(u64 s) { return (rdstate(s) & S_EOF) != 0; }
static u64 W ib_fail(u64 s) { return (rdstate(s) & (S_FAIL | S_BAD)) != 0; }
static u64 W ib_bad(u64 s) { return (rdstate(s) & S_BAD) != 0; }
static u64 W ib_ok(u64 s) { return (rdstate(s) & (S_FAIL | S_BAD)) == 0; }
static u64 W ib_exceptions(u64 s) { return (uint32_t)get32(s + IOS_EXCEPT); }
static u64 W ib_exceptions_set(u64 s, u64 st)
{
    put32(s + IOS_EXCEPT, (int)st & S_MASK);
    ios_clear(s, rdstate(s), 0);
    return 0;
}
static u64 W ib_getloc(u64 s, u64 ret)
{
    u64 imp = loc_imp(getp(s + IOS_PLOC));
    putp(ret, imp);
    incref(imp);
    return ret;
}
static u64 W ib_imbue(u64 s, u64 ret, u64 loc)
{
    ib_getloc(s, ret);
    u64 l = getp(s + IOS_PLOC), imp = getp(loc);
    incref(imp);
    if (!l) putp(s + IOS_PLOC, l = new_locale(imp)), decref(imp);
    else {
        decref(getp(l));
        putp(l, imp);
    }
    return ret;
}
static u64 W ib_sync_with_stdio(u64 v) { (void)v; return 1; }
static u64 W ib_xalloc(void)
{
    pthread_mutex_lock(&lock);
    int i = get32(ios_index);
    put32(ios_index, i + 1);
    pthread_mutex_unlock(&lock);
    return (uint32_t)i;
}
static u64 W ib_iword(u64 s, u64 i) { return ios_word(s, (int)i, 0); }
static u64 W ib_pword(u64 s, u64 i) { return ios_word(s, (int)i, 1); }
static u64 W ib_ctor(u64 s)
{
    putp(s, vt[VT_IOS]);
    return s;
}
static u64 W ib_dtor(u64 s) { ios_dtor(s); return 0; }
static u64 W ib_init(u64 s) { ios_init(s); return 0; }
static u64 W ib_ios_base_dtor(u64 s) { ios_dtor(ptr(s)); return 0; }
static u64 W ib_addstd(u64 s) { putp(ptr(s) + IOS_STDSTR, 1); return 0; }
static u64 W ib_copyfmt(u64 s, u64 o)
{
    if (s == o) return s;
    put32(s + IOS_FMTFL, flags(o));
    putsz(s + IOS_PREC, getsz(o + IOS_PREC));
    putsz(s + IOS_WIDE, getsz(o + IOS_WIDE));
    put32(s + IOS_EXCEPT, get32(o + IOS_EXCEPT));
    ios_clear(s, rdstate(s), 0);
    return s;
}
/* the deleting destructor of a stream winrun made: they live to the end */
static u64 W keep_dtor(u64 s, u64 fl) { (void)fl; return s; }
static u64 W ib_deleting_dtor(u64 s, u64 fl)
{
    ios_dtor(s);
    if (fl & 1) release(s);
    return s;
}
static u64 W ib_init_ctor(u64 s) { make_objects(); return s; }
static u64 W ib_init_dtor(u64 s)
{
    if (std_out) os_flush(std_out);
    return s;
}
static u64 W ib_init_static(u64 s) { make_objects(); (void)s; return 0; }

/* ---- basic_ios<char> ---- */

static u64 W bi_rdbuf(u64 s) { return rdbuf(s); }
static u64 W bi_rdbuf_set(u64 s, u64 sb)
{
    u64 o = rdbuf(s);
    putp(s + BIOS_SB, sb);
    bios_clear(s, 0, 0);
    return o;
}
static u64 W bi_clear2(u64 s, u64 st, u64 rr) { bios_clear(s, (int)st, (uint8_t)rr); return 0; }
static u64 W bi_clear(u64 s, u64 st) { bios_clear(s, (int)st, 0); return 0; }
static u64 W bi_setstate2(u64 s, u64 st, u64 rr) { bios_clear(s, rdstate(s) | (int)st, (uint8_t)rr); return 0; }
static u64 W bi_setstate(u64 s, u64 st) { bios_clear(s, rdstate(s) | (int)st, 0); return 0; }
static u64 W bi_tie(u64 s) { return getp(s + BIOS_TIE); }
static u64 W bi_tie_set(u64 s, u64 t)
{
    u64 o = getp(s + BIOS_TIE);
    putp(s + BIOS_TIE, t);
    return o;
}
static u64 W bi_fill(u64 s) { return *AT(s + BIOS_FILL); }
static u64 W bi_fill_set(u64 s, u64 c)
{
    u64 o = *AT(s + BIOS_FILL);
    *AT(s + BIOS_FILL) = (uint8_t)c;
    return o;
}
static u64 W bi_widen(u64 s, u64 c) { return (uint8_t)ct_widen(s, (uint8_t)c); }
static u64 W bi_narrow(u64 s, u64 c, u64 d)
{
    u64 f = ios_facet(s, ID_CTYPE);
    if (!f || f == facets[ID_CTYPE] || ver == 60) return (uint8_t)c;
    return (uint8_t)vcall(f, FV(10), "ii", (u64)(uint8_t)c, (u64)(uint8_t)d);
}
static u64 W bi_imbue(u64 s, u64 ret, u64 loc)
{
    ib_imbue(s, ret, loc);
    u64 sb = rdbuf(s);
    if (sb) {
        vcall(sb, SV(V_IMBUE), "p", loc);
        u64 l = getp(sb + SB_PLOC), imp = getp(loc);
        if (l) {
            incref(imp);
            decref(getp(l));
            putp(l, imp);
        }
    }
    return ret;
}
static u64 W bi_init(u64 s, u64 sb, u64 isstd) { bios_init(s, sb, (uint8_t)isstd); return 0; }
static u64 W bi_ctor(u64 s)
{
    putp(s, vt[VT_BIOS]);
    return s;
}
static u64 W bi_ctor_sb(u64 s, u64 sb)
{
    putp(s, vt[VT_BIOS]);
    bios_init(s, sb, 0);
    return s;
}
static u64 W bi_copyfmt(u64 s, u64 o)
{
    ib_copyfmt(s, o);
    putp(s + BIOS_TIE, getp(o + BIOS_TIE));
    *AT(s + BIOS_FILL) = *AT(o + BIOS_FILL);
    return s;
}

/* ---- basic_streambuf<char> ---- */

static u64 W sb_ctor(u64 s)
{
    sb_construct(s, vt[VT_SB]);
    return s;
}
static u64 W sb_dtor(u64 s)
{
    free_locale(getp(s + SB_PLOC));
    putp(s + SB_PLOC, 0);
    return 0;
}
static u64 W sb_deleting_dtor(u64 s, u64 fl)
{
    sb_dtor(s);
    if (fl & 1) release(s);
    return s;
}
static u64 W sb_init0(u64 s) { sb_init(s); return 0; }
static u64 W sb_init6(u64 s, u64 gf, u64 gn, u64 gc, u64 pf, u64 pn, u64 pc)
{
    putp(s + SB_IGFIRST, gf);
    putp(s + SB_IGNEXT, gn);
    putp(s + SB_IGCOUNT, gc);
    putp(s + SB_IPFIRST, pf);
    putp(s + SB_IPNEXT, pn);
    putp(s + SB_IPCOUNT, pc);
    return 0;
}
static u64 W sb_nothing(u64 s) { (void)s; return 0; }
static u64 W sb_eof1(u64 s, u64 c) { (void)s, (void)c; return (uint32_t)EOF_; }
static u64 W sb_eof0(u64 s) { (void)s; return (uint32_t)EOF_; }
static u64 W sb_zero(u64 s) { (void)s; return 0; }
static u64 W sb_uflow(u64 s)
{
    if ((int)vcall(s, SV(V_UNDERFLOW), "") == EOF_) return (uint32_t)EOF_;
    int c = *AT(gnext(s));
    gadvance(s, 1);
    return (uint32_t)c;
}
static u64 W sb_xsgetn(u64 s, u64 p, u64 n)
{
    int64_t done = 0, want = (int64_t)n;
    p = ptr(p);
    while (done < want) {
        int64_t av = gnavail(s);
        if (av > 0) {
            int64_t m = av < want - done ? av : want - done;
            memcpy(AT(p + (u64)done), AT(gnext(s)), (size_t)m);
            gadvance(s, (int)m);
            done += m;
        } else {
            int c = (int)vcall(s, SV(V_UFLOW), "");
            if (c == EOF_) break;
            AT(p)[done++] = (uint8_t)c;
        }
    }
    return (u64)done;
}
static u64 W sb_xsputn(u64 s, u64 p, u64 n)
{
    int64_t done = 0, want = (int64_t)n;
    p = ptr(p);
    while (done < want) {
        int64_t av = pnavail(s);
        if (av > 0) {
            int64_t m = av < want - done ? av : want - done;
            memcpy(AT(pnext(s)), AT(p + (u64)done), (size_t)m);
            padvance(s, (int)m);
            done += m;
        } else if ((int)vcall(s, SV(V_OVERFLOW), "i", (u64)AT(p)[done]) == EOF_) break;
        else done++;
    }
    return (u64)done;
}
/* fpos<_Mbstatet> by value: { _Myoff, _Fpos, _Mystate } */
static void make_pos(u64 ret, int64_t off)
{
    put64(ret, off);
    put64(ret + 8, 0);
    put64(ret + 16, 0);
}
static u64 W sb_seekoff(u64 s, u64 ret, u64 off, u64 way, u64 mode) { (void)s, (void)off, (void)way, (void)mode; make_pos(ret, -1); return ret; }
static u64 W sb_seekpos(u64 s, u64 ret) { (void)s; make_pos(ret, -1); return ret; }
static u64 W sb_setbuf(u64 s, u64 p, u64 n) { (void)p, (void)n; return s; }
static u64 W sb_imbue(u64 s, u64 l) { (void)s, (void)l; return 0; }
static u64 W sb_sputc(u64 s, u64 c) { return (uint32_t)sputc(s, (uint8_t)c); }
static u64 W sb_sgetc(u64 s) { return (uint32_t)sgetc(s); }
static u64 W sb_sbumpc(u64 s) { return (uint32_t)sbumpc(s); }
static u64 W sb_snextc(u64 s) { return (uint32_t)snextc(s); }
static u64 W sb_sputn(u64 s, u64 p, u64 n) { return (u64)sputn(s, p, (int64_t)n); }
static u64 W sb_sgetn(u64 s, u64 p, u64 n) { return (u64)sgetn(s, p, (int64_t)n); }
/* msvcp100's _Xsgetn_s (virtual) and _Sgetn_s: xsgetn with the room at p, which it fills no more than */
static u64 W sb_xsgetn_s(u64 s, u64 p, u64 room, u64 n)
{
    (void)room;
    return (u64)sgetn(s, p, (int64_t)n);
}
static u64 W sb_sgetn_s(u64 s, u64 p, u64 room, u64 n)
{
    return sbx ? vcall(s, SV(V_XSGETN) + 1, "ppz", p, room, n) : (u64)sgetn(s, p, (int64_t)n);
}
/* msvcp100's std::_Mutex, basic_streambuf's lock: winrun's _Lock and _Unlock do not use it */
static u64 W mtx_nothing(u64 s) { return s; }
static u64 W sb_sputbackc(u64 s, u64 c) { return (uint32_t)sputbackc(s, (uint8_t)c); }
static u64 W sb_sungetc(u64 s) { return (uint32_t)sungetc(s); }
static u64 W sb_stossc(u64 s) { sbumpc(s); return 0; }
static u64 W sb_in_avail(u64 s)
{
    int64_t n = gnavail(s);
    return (u64)(n > 0 ? n : (int64_t)vcall(s, SV(V_SHOWMANYC), ""));
}
static u64 W sb_pubsync(u64 s) { return (uint32_t)pubsync(s); }
static u64 W sb_pubsetbuf(u64 s, u64 p, u64 n) { return vcall(s, SV(V_SETBUF), "pz", p, n); }
static u64 W sb_pubseekoff(u64 s, u64 ret, u64 off, u64 way, u64 mode)
{
    vcall(s, SV(V_SEEKOFF), "pzii", ret, off, way, mode);
    return ret;
}
/* fpos by value: six slots on x86, gathered for the virtual call; its address on x64 */
static u64 W sb_pubseekpos4(u64 s, u64 ret, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 mode)
{
    uint32_t p[6] = { (uint32_t)a0, (uint32_t)a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4, (uint32_t)a5 };
    vcall(s, SV(V_SEEKPOS), "pFi", ret, (u64)(uintptr_t)p, mode);
    return ret;
}
static u64 W sb_pubseekpos8(u64 s, u64 ret, u64 pos, u64 mode)
{
    vcall(s, SV(V_SEEKPOS), "pFi", ret, pos, mode);
    return ret;
}
static u64 W sb_getloc(u64 s, u64 ret)
{
    u64 imp = loc_imp(getp(s + SB_PLOC));
    putp(ret, imp);
    incref(imp);
    return ret;
}
static u64 W sb_pubimbue(u64 s, u64 ret, u64 loc)
{
    sb_getloc(s, ret);
    vcall(s, SV(V_IMBUE), "p", loc);
    u64 l = getp(s + SB_PLOC), imp = getp(loc);
    incref(imp);
    if (l) {
        decref(getp(l));
        putp(l, imp);
    } else putp(s + SB_PLOC, new_locale(imp)), decref(imp);
    return ret;
}
static u64 W sb_eback(u64 s) { return getp(getp(s + SB_IGFIRST)); }
static u64 W sb_gptr(u64 s) { return gnext(s); }
static u64 W sb_egptr(u64 s) { return gnext(s) + (u64)(int64_t)get32(getp(s + SB_IGCOUNT)); }
static u64 W sb_pbase(u64 s) { return getp(getp(s + SB_IPFIRST)); }
static u64 W sb_pptr(u64 s) { return pnext(s); }
static u64 W sb_epptr(u64 s) { return pnext(s) + (u64)(int64_t)get32(getp(s + SB_IPCOUNT)); }
static u64 W sb_gbump(u64 s, u64 n) { gadvance(s, (int)n); return 0; }
static u64 W sb_pbump(u64 s, u64 n) { padvance(s, (int)n); return 0; }
static u64 W sb_setg(u64 s, u64 f, u64 n, u64 l)
{
    putp(getp(s + SB_IGFIRST), f);
    putp(getp(s + SB_IGNEXT), n);
    put32(getp(s + SB_IGCOUNT), (int32_t)(ptr(l) - ptr(n)));
    return 0;
}
static u64 W sb_setp(u64 s, u64 f, u64 l)
{
    putp(getp(s + SB_IPFIRST), f);
    putp(getp(s + SB_IPNEXT), f);
    put32(getp(s + SB_IPCOUNT), (int32_t)(ptr(l) - ptr(f)));
    return 0;
}
static u64 W sb_setp3(u64 s, u64 f, u64 n, u64 l)
{
    putp(getp(s + SB_IPFIRST), f);
    putp(getp(s + SB_IPNEXT), n);
    put32(getp(s + SB_IPCOUNT), (int32_t)(ptr(l) - ptr(n)));
    return 0;
}
static u64 W sb_gnavail(u64 s) { return (u64)gnavail(s); }
static u64 W sb_pnavail(u64 s) { return (u64)pnavail(s); }
static u64 W sb_gninc(u64 s)
{
    u64 g = gnext(s);
    gadvance(s, 1);
    return g;
}
static u64 W sb_gndec(u64 s)
{
    gadvance(s, -1);
    return gnext(s);
}
static u64 W sb_gnpreinc(u64 s)
{
    gadvance(s, 1);
    return gnext(s);
}
static u64 W sb_pninc(u64 s)
{
    u64 p = pnext(s);
    padvance(s, 1);
    return p;
}

/* the buffers on stdin, stdout and stderr */
static u64 W std_overflow(u64 s, u64 c)
{
    if ((int)c == EOF_) return 0;
    return (uint32_t)crt_fputc((uint8_t)c, stdbuf_file(s));
}
static u64 W std_xsputn(u64 s, u64 p, u64 n) { return crt_fwrite(AT(ptr(p)), 1, (size_t)n, stdbuf_file(s)); }
static u64 W std_sync(u64 s) { return crt_fflush(stdbuf_file(s)) ? (uint32_t)EOF_ : 0; }
static u64 W std_uflow(u64 s) { return (uint32_t)crt_fgetc(stdbuf_file(s)); }
static u64 W std_underflow(u64 s)
{
    int c = crt_fgetc(stdbuf_file(s));
    if (c != EOF_) crt_ungetc(c, stdbuf_file(s));
    return (uint32_t)c;
}
static u64 W std_pbackfail(u64 s, u64 c)
{
    if ((int)c == EOF_) return (uint32_t)EOF_;
    return (uint32_t)crt_ungetc((uint8_t)c, stdbuf_file(s));
}
static u64 W std_xsgetn(u64 s, u64 p, u64 n) { return crt_fread(AT(ptr(p)), 1, (size_t)n, stdbuf_file(s)); }

/* ---- basic_ostream<char> ---- */

static u64 W os_ctor(u64 s, u64 sb, u64 isstd, u64 vb)
{
    if ((int)vb) {
        putp(s, vbt_os);
        ib_ctor(s + OSB);
    }
    u64 ios = os_ios(s);
    putp(ios, vt[VT_OS]);
    bios_init(ios, sb, (uint8_t)isstd);
    return s;
}
/* msvcp60: basic_ostream(streambuf *, bool isstd, bool doinit) */
static u64 W os_ctor6(u64 s, u64 sb, u64 isstd, u64 doinit, u64 vb)
{
    if (!(uint8_t)doinit) {
        if ((int)vb) {
            putp(s, vbt_os);
            ib_ctor(s + OSB);
        }
        putp(os_ios(s), vt[VT_OS]);
        return s;
    }
    return os_ctor(s, sb, isstd, vb);
}
static u64 W os_ctor_noinit(u64 s, u64 how, u64 addit, u64 vb)
{
    (void)how, (void)addit;
    if ((int)vb) {
        putp(s, vbt_os);
        ib_ctor(s + OSB);
    }
    putp(os_ios(s), vt[VT_OS]);
    return s;
}
static u64 W os_dtor(u64 s) { (void)s; return 0; }       /* basic_ostream itself has nothing to undo */
static u64 W os_vbdtor(u64 s) { ios_dtor(os_ios(s)); return 0; }
static u64 W os_deleting_dtor(u64 ios, u64 fl)          /* from the virtual base */
{
    ios_dtor(ios);
    if (fl & 1) release(ios - OSB);
    return ios;
}

static u64 W osb_ctor(u64 s, u64 o)
{
    putp(s, o);
    sb_lock(rdbuf(os_ios(o)), 1);
    return s;
}
static u64 W osb_dtor(u64 s)
{
    sb_lock(rdbuf(os_ios(getp(s))), 0);
    return 0;
}
static u64 W ose_ctor(u64 s, u64 o)
{
    osb_ctor(s, o);
    *AT(s + ps) = (uint8_t)os_prefix(o);
    return s;
}
static u64 W ose_dtor(u64 s)
{
    os_osfx(getp(s));
    return osb_dtor(s);
}
static u64 W sentry_ok(u64 s) { return *AT(s + ps); }

static u64 W os_osfx_m(u64 s) { os_osfx(s); return 0; }
static u64 W os_opfx(u64 s) { return (uint32_t)os_prefix(s); }

/* a formatted insertion: the sentry, the number, the suffix */
static u64 os_insert(u64 o, int kind, int64_t iv, double dv)
{
    u64 ios = os_ios(o), sb = rdbuf(ios);
    int st = 0;
    sb_lock(sb, 1);
    if (os_prefix(o) && !os_num(ios, kind, iv, dv)) st = S_BAD;
    ios_setstate(ios, st);
    os_osfx(o);
    sb_lock(sb, 0);
    return o;
}
static u64 W os_bool(u64 s, u64 v) { return os_insert(s, N_BOOL, (uint8_t)v, 0); }
static u64 W os_short(u64 s, u64 v)
{
    int b = flags(os_ios(s)) & F_BASE;
    return os_insert(s, N_LONG, b == F_OCT || b == F_HEX ? (int64_t)(uint16_t)v : (int64_t)(int16_t)v, 0);
}
static u64 W os_ushort(u64 s, u64 v) { return os_insert(s, N_ULONG, (uint16_t)v, 0); }
static u64 W os_int(u64 s, u64 v)
{
    int b = flags(os_ios(s)) & F_BASE;
    return os_insert(s, N_LONG, b == F_OCT || b == F_HEX ? (int64_t)(uint32_t)v : (int64_t)(int32_t)v, 0);
}
static u64 W os_uint(u64 s, u64 v) { return os_insert(s, N_ULONG, (uint32_t)v, 0); }
static u64 W os_ll(u64 s, u64 v) { return os_insert(s, N_LL, (int64_t)v, 0); }
static u64 W os_ull(u64 s, u64 v) { return os_insert(s, N_ULL, (int64_t)v, 0); }
static u64 W os_double(u64 s, double v) { return os_insert(s, N_DOUBLE, 0, v); }
static u64 W os_float(u64 s, float v) { return os_insert(s, N_DOUBLE, 0, v); }
static u64 W os_ptr(u64 s, u64 v) { return os_insert(s, N_PTR, (int64_t)ptr(v), 0); }
static u64 W os_sbuf(u64 s, u64 from)
{
    u64 ios = os_ios(s), sb = rdbuf(ios);
    int st = 0, n = 0;
    sb_lock(sb, 1);
    if (!from) st = S_BAD;
    else if (os_prefix(s)) {
        for (int c = sgetc(from); c != EOF_; c = snextc(from), n++)
            if (sputc(sb, c) == EOF_) break;
        if (!n) st = S_FAIL;
    }
    ios_setstate(ios, st);
    os_osfx(s);
    sb_lock(sb, 0);
    return s;
}
static u64 W os_manip(u64 s, u64 fn) { return ptr(call1(fn, s)); }
static u64 W os_manip_ios(u64 s, u64 fn)
{
    call1(fn, os_ios(s));
    return s;
}
static u64 W os_put(u64 s, u64 c)
{
    u64 ios = os_ios(s), sb = rdbuf(ios);
    sb_lock(sb, 1);
    if (!os_prefix(s)) ios_setstate(ios, S_BAD);
    else if (sputc(sb, (uint8_t)c) == EOF_) ios_setstate(ios, S_BAD);
    os_osfx(s);
    sb_lock(sb, 0);
    return s;
}
static u64 W os_write(u64 s, u64 p, u64 n)
{
    u64 ios = os_ios(s), sb = rdbuf(ios);
    sb_lock(sb, 1);
    if (!os_prefix(s)) ios_setstate(ios, S_BAD);
    else if (sputn(sb, ptr(p), (int64_t)n) != (int64_t)n) ios_setstate(ios, S_BAD);
    os_osfx(s);
    sb_lock(sb, 0);
    return s;
}
static u64 W os_flush_m(u64 s) { os_flush(s); return s; }
static u64 W os_tellp(u64 s, u64 ret)
{
    u64 ios = os_ios(s);
    if (rdstate(ios) & (S_FAIL | S_BAD)) make_pos(ret, -1);
    else vcall(rdbuf(ios), SV(V_SEEKOFF), "pzii", ret, (u64)0, (u64)1, (u64)2);
    return ret;
}
static u64 W os_seekp(u64 s, u64 off, u64 way)
{
    u64 ios = os_ios(s);
    u64 pos = alloc(24);
    if (!(rdstate(ios) & (S_FAIL | S_BAD))) {
        vcall(rdbuf(ios), SV(V_SEEKOFF), "pzii", pos, off, way, (u64)2);
        if (getsz(pos) == -1) ios_setstate(ios, S_FAIL);
    }
    release(pos);
    return s;
}

/* the free functions: endl, ends, flush, operator<< for const char * and char */
static u64 W f_endl(u64 o)
{
    o = ptr(o);
    os_put(o, (uint8_t)ct_widen(os_ios(o), '\n'));
    os_flush(o);
    return o;
}
static u64 W f_ends(u64 o) { return os_put(ptr(o), 0); }
static u64 W f_flush(u64 o) { return os_flush_m(ptr(o)); }
static u64 put_text(u64 o, const char *t, int64_t n)
{
    u64 ios = os_ios(o), sb = rdbuf(ios);
    int64_t w = getsz(ios + IOS_WIDE), pad = w <= 0 || w <= n ? 0 : w - n;
    int st = 0, fill = *AT(ios + BIOS_FILL);
    sb_lock(sb, 1);
    if (!os_prefix(o)) st = S_BAD;
    else {
        int left = (flags(ios) & F_ADJUST) == F_LEFT;
        for (; !left && pad > 0 && !st; pad--) st = sputc(sb, fill) == EOF_ ? S_BAD : 0;
        if (!st && sputn_c(sb, t, n) != n) st = S_BAD;
        for (; pad > 0 && !st; pad--) st = sputc(sb, fill) == EOF_ ? S_BAD : 0;
        putsz(ios + IOS_WIDE, 0);
    }
    ios_setstate(ios, st);
    os_osfx(o);
    sb_lock(sb, 0);
    return o;
}
static u64 W f_put_str(u64 o, u64 s) { return put_text(ptr(o), (const char *)AT(ptr(s)), (int64_t)strlen((char *)AT(ptr(s)))); }
static u64 W f_put_char(u64 o, u64 c)
{
    char t = (char)c;
    return put_text(ptr(o), &t, 1);
}

/* ---- basic_istream<char> ---- */

static u64 W is_ctor(u64 s, u64 sb, u64 isstd, u64 vb)
{
    if ((int)vb) {
        putp(s, vbt_is);
        ib_ctor(s + ISB);
    }
    u64 ios = os_ios(s);
    putp(ios, vt[VT_IS]);
    bios_init(ios, sb, (uint8_t)isstd);
    putsz(s + IS_COUNT, 0);
    return s;
}
/* msvcp60: basic_istream(streambuf *, bool isstd, bool noinit) */
static u64 W is_ctor6(u64 s, u64 sb, u64 isstd, u64 noinit, u64 vb)
{
    if ((uint8_t)noinit) {
        if ((int)vb) {
            putp(s, vbt_is);
            ib_ctor(s + ISB);
        }
        putp(os_ios(s), vt[VT_IS]);
        putsz(s + IS_COUNT, 0);
        return s;
    }
    return is_ctor(s, sb, isstd, vb);
}
static u64 W is_dtor(u64 s) { (void)s; return 0; }
static u64 W is_deleting_dtor(u64 ios, u64 fl)
{
    ios_dtor(ios);
    if (fl & 1) release(ios - ISB);
    return ios;
}
static u64 W iost_ctor(u64 s, u64 sb, u64 vb)
{
    if ((int)vb) {
        putp(s, vbt_iosi);
        putp(s + IOS_OS, vbt_ioso);
        ib_ctor(s + IOSB);
    }
    is_ctor(s, sb, 0, 0);
    putp(os_ios(s), vt[VT_IOSTREAM]);
    return s;
}
static u64 W iost_deleting_dtor(u64 ios, u64 fl)
{
    ios_dtor(ios);
    if (fl & 1) release(ios - IOSB);
    return ios;
}

static u64 W isb_ctor(u64 s, u64 i)
{
    putp(s, i);
    sb_lock(rdbuf(os_ios(i)), 1);
    return s;
}
static u64 W ise_ctor(u64 s, u64 i, u64 noskip)
{
    isb_ctor(s, i);
    *AT(s + ps) = (uint8_t)is_prefix(i, (uint8_t)noskip);
    return s;
}
static u64 W ise_dtor(u64 s) { return osb_dtor(s); }
static u64 W is_ipfx(u64 s, u64 noskip) { return (uint32_t)is_prefix(s, (uint8_t)noskip); }
static u64 W is_isfx(u64 s) { (void)s; return 0; }

static u64 is_extract(u64 i, int kind, u64 out)
{
    u64 ios = os_ios(i), sb = rdbuf(ios);
    int st = 0;
    sb_lock(sb, 1);
    if (is_prefix(i, 0)) ng_get(sb, ios, kind, ptr(out), &st);
    ios_setstate(ios, st);
    sb_lock(sb, 0);
    return i;
}
#define EXTRACT(name, kind) static u64 W name(u64 s, u64 out) { return is_extract(s, kind, out); }
EXTRACT(is_bool, G_BOOL)
EXTRACT(is_short, G_SHORT)
EXTRACT(is_ushort, G_USHORT)
EXTRACT(is_int, G_INT)
EXTRACT(is_uint, G_UINT)
EXTRACT(is_long, G_LONG)
EXTRACT(is_ulong, G_ULONG)
EXTRACT(is_ll, G_LL)
EXTRACT(is_ull, G_ULL)
EXTRACT(is_float, G_FLOAT)
EXTRACT(is_double, G_DOUBLE)
EXTRACT(is_ptr, G_PTR)
static u64 W is_manip(u64 s, u64 fn) { return ptr(call1(fn, s)); }
static u64 W is_manip_ios(u64 s, u64 fn)
{
    call1(fn, os_ios(s));
    return s;
}
static void set_count(u64 i, int64_t n) { putsz(i + IS_COUNT, n); }

/* unformatted input: the sentry with noskip, the count back to 0 */
static u64 begin_unf(u64 i, u64 *sb)
{
    u64 ios = os_ios(i);
    set_count(i, 0);
    *sb = rdbuf(ios);
    sb_lock(*sb, 1);
    return is_prefix(i, 1) ? ios : 0;
}
static u64 end_unf(u64 i, u64 sb, int st)
{
    ios_setstate(os_ios(i), st);
    sb_lock(sb, 0);
    return i;
}
static u64 W is_get(u64 s)
{
    u64 sb, ios = begin_unf(s, &sb);
    int c = EOF_, st = 0;
    if (ios) {
        c = sbumpc(sb);
        if (c == EOF_) st = S_EOF | S_FAIL;
        else set_count(s, 1);
    }
    end_unf(s, sb, st);
    return (uint32_t)c;
}
static u64 W is_get_ch(u64 s, u64 out)
{
    u64 sb, ios = begin_unf(s, &sb);
    int st = 0;
    if (ios) {
        int c = sbumpc(sb);
        if (c == EOF_) st = S_EOF | S_FAIL;
        else *AT(ptr(out)) = (uint8_t)c, set_count(s, 1);
    }
    return end_unf(s, sb, st);
}
static u64 get_line(u64 s, u64 p, int64_t n, int delim, int take)
{
    u64 sb, ios = begin_unf(s, &sb);
    int st = 0;
    int64_t got = 0;
    p = ptr(p);
    if (ios && n > 0) {
        for (int c = sgetc(sb);; c = snextc(sb)) {
            if (c == EOF_) {
                st |= S_EOF;
                break;
            }
            if (c == delim) {
                if (take) got++, sbumpc(sb);
                break;
            }
            if (--n <= 0) {
                if (take) st |= S_FAIL;
                break;
            }
            *AT(p++) = (uint8_t)c;
            got++;
        }
    }
    if (n > 0 || take) *AT(p) = 0;
    set_count(s, got);
    return end_unf(s, sb, got ? st : st | S_FAIL);
}
static u64 W is_get_str(u64 s, u64 p, u64 n) { return get_line(s, p, (int64_t)n, ct_widen(os_ios(s), '\n'), 0); }
static u64 W is_get_str_d(u64 s, u64 p, u64 n, u64 d) { return get_line(s, p, (int64_t)n, (uint8_t)d, 0); }
static u64 W is_getline(u64 s, u64 p, u64 n) { return get_line(s, p, (int64_t)n, ct_widen(os_ios(s), '\n'), 1); }
static u64 W is_getline_d(u64 s, u64 p, u64 n, u64 d) { return get_line(s, p, (int64_t)n, (uint8_t)d, 1); }
static u64 W is_ignore(u64 s, u64 n, u64 delim)
{
    u64 sb, ios = begin_unf(s, &sb);
    int st = 0;
    int64_t got = 0, left = (int64_t)n;
    if (ios && left > 0) {
        for (;;) {
            if (left != (o32 ? INT_MAX : INT64_MAX) && --left < 0) break;
            int c = sbumpc(sb);
            if (c == EOF_) {
                st = S_EOF;
                break;
            }
            got++;
            if (c == (int)delim) break;
        }
    }
    set_count(s, got);
    return end_unf(s, sb, st);
}
static u64 W is_read(u64 s, u64 p, u64 n)
{
    u64 sb, ios = begin_unf(s, &sb);
    int st = 0;
    if (ios) {
        int64_t got = sgetn(sb, ptr(p), (int64_t)n);
        set_count(s, got);
        if (got != (int64_t)n) st = S_EOF | S_FAIL;
    }
    return end_unf(s, sb, st);
}
static u64 W is_readsome(u64 s, u64 p, u64 n)
{
    u64 ios = os_ios(s), sb = rdbuf(ios);
    int64_t av = sb ? (int64_t)sb_in_avail(sb) : -1, got = 0;
    set_count(s, 0);
    if (av < 0) ios_setstate(ios, S_EOF);
    else if (av > 0) is_read(s, p, av < (int64_t)n ? (u64)av : n), got = getsz(s + IS_COUNT);
    return (u64)got;
}
static u64 W is_peek(u64 s)
{
    u64 sb, ios = begin_unf(s, &sb);
    int c = EOF_, st = 0;
    if (ios && (c = sgetc(sb)) == EOF_) st = S_EOF;
    end_unf(s, sb, st);
    return (uint32_t)c;
}
static u64 putback(u64 s, int c, int un)
{
    u64 ios = os_ios(s), sb;
    set_count(s, 0);
    ios_clear(ios, rdstate(ios) & ~S_EOF, 0);
    if (begin_unf(s, &sb) && (un ? sungetc(sb) : sputbackc(sb, c)) == EOF_) return end_unf(s, sb, S_BAD);
    return end_unf(s, sb, 0);
}
static u64 W is_putback(u64 s, u64 c) { return putback(s, (uint8_t)c, 0); }
static u64 W is_unget(u64 s) { return putback(s, 0, 1); }
static u64 W is_gcount(u64 s) { return (u64)getsz(s + IS_COUNT); }
static u64 W is_sync(u64 s)
{
    u64 ios = os_ios(s), sb = rdbuf(ios);
    if (!sb) return (uint32_t)EOF_;
    if (pubsync(sb) == EOF_) {
        ios_setstate(ios, S_BAD);
        return (uint32_t)EOF_;
    }
    return 0;
}
static u64 W is_tellg(u64 s, u64 ret)
{
    u64 ios = os_ios(s);
    if (rdstate(ios) & (S_FAIL | S_BAD)) make_pos(ret, -1);
    else vcall(rdbuf(ios), SV(V_SEEKOFF), "pzii", ret, (u64)0, (u64)1, (u64)1);
    return ret;
}
static u64 W is_seekg(u64 s, u64 off, u64 way)
{
    u64 ios = os_ios(s);
    u64 pos = alloc(24);
    ios_clear(ios, rdstate(ios) & ~S_EOF, 0);
    if (!(rdstate(ios) & (S_FAIL | S_BAD))) {
        vcall(rdbuf(ios), SV(V_SEEKOFF), "pzii", pos, off, way, (u64)1);
        if (getsz(pos) == -1) ios_setstate(ios, S_FAIL);
    }
    release(pos);
    return s;
}
static u64 W f_get_char(u64 i, u64 out)
{
    i = ptr(i);
    u64 ios = os_ios(i), sb = rdbuf(ios);
    int st = 0;
    sb_lock(sb, 1);
    if (is_prefix(i, 0)) {
        int c = sbumpc(sb);
        if (c == EOF_) st = S_EOF | S_FAIL;
        else *AT(ptr(out)) = (uint8_t)c;
    }
    ios_setstate(ios, st);
    sb_lock(sb, 0);
    return i;
}
static u64 W f_get_word(u64 i, u64 out)
{
    i = ptr(i);
    out = ptr(out);
    u64 ios = os_ios(i), sb = rdbuf(ios);
    int st = 0;
    int64_t n = 0, w = getsz(ios + IOS_WIDE), max = w > 0 ? w - 1 : INT64_MAX;
    sb_lock(sb, 1);
    if (is_prefix(i, 0)) {
        u64 ct = ios_facet(ios, ID_CTYPE);
        u64 tab = ct ? getp(ct + CT_TABLE) : ctype_table;
        int c = sgetc(sb);
        for (; n < max; c = snextc(sb)) {
            if (c == EOF_) {
                st |= S_EOF;
                break;
            }
            if (*(int16_t *)AT(tab + 2 * (u64)(uint8_t)c) & 0x48) break;
            *AT(out + (u64)n++) = (uint8_t)c;
        }
    }
    *AT(out + (u64)n) = 0;
    putsz(ios + IOS_WIDE, 0);
    ios_setstate(ios, n ? st : st | S_FAIL);
    sb_lock(sb, 0);
    return i;
}
static u64 W f_ws(u64 i)
{
    i = ptr(i);
    u64 ios = os_ios(i), sb = rdbuf(ios);
    sb_lock(sb, 1);
    if (!rdstate(ios)) {
        u64 ct = ios_facet(ios, ID_CTYPE);
        u64 tab = ct ? getp(ct + CT_TABLE) : ctype_table;
        int c = sgetc(sb);
        while (c != EOF_ && (*(int16_t *)AT(tab + 2 * (u64)(uint8_t)c) & 0x48)) c = snextc(sb);
        if (c == EOF_) ios_setstate(ios, S_EOF);
    }
    sb_lock(sb, 0);
    return i;
}

/* ---- locale ---- */

static u64 W lo_init(u64 incref_)
{
    make_objects();
    if ((uint8_t)incref_) incref(global_imp);
    return global_imp;
}
static u64 W lo_getgloballocale(void) { make_objects(); return global_imp; }
static u64 W lo_setgloballocale(u64 imp)
{
    pthread_mutex_lock(&lock);
    if (ptr(imp)) global_imp = ptr(imp);
    pthread_mutex_unlock(&lock);
    return 0;
}
static u64 W lo_classic(void) { make_objects(); return classic_loc; }
static u64 W lo_global(u64 ret, u64 loc)
{
    ret = ptr(ret);
    make_objects();
    pthread_mutex_lock(&lock);
    u64 old = global_imp, imp = getp(ptr(loc));
    putp(ret, old);                                 /* the old one's reference goes to the result */
    incref(imp);
    global_imp = imp;
    pthread_mutex_unlock(&lock);
    return ret;
}
static u64 W lo_ctor(u64 s) { putp(s, lo_init(1)); return s; }
static u64 W lo_copy(u64 s, u64 o)
{
    putp(s, getp(o));
    incref(getp(o));
    return s;
}
static u64 W lo_ctor_name(u64 s, u64 name, u64 cat)
{
    (void)name, (void)cat;
    make_objects();
    putp(s, classic_imp);
    incref(classic_imp);
    return s;
}
static u64 W lo_dtor(u64 s)
{
    if (getp(s)) decref(getp(s));
    return 0;
}
static u64 W lo_assign(u64 s, u64 o)
{
    if (getp(s) != getp(o)) {
        incref(getp(o));
        if (getp(s)) decref(getp(s));
        putp(s, getp(o));
    }
    return s;
}
static const char *imp_name(u64 imp) { return getp(imp + LI_NAME) ? (const char *)AT(getp(imp + LI_NAME)) : "*"; }
static u64 W lo_eq(u64 s, u64 o)
{
    u64 a = getp(s), b = getp(o);
    return a == b || (strcmp(imp_name(a), "*") && !strcmp(imp_name(a), imp_name(b)));
}
static u64 W lo_ne(u64 s, u64 o) { return !lo_eq(s, o); }
static u64 W lo_name(u64 s, u64 ret)
{
    make_string(ret, imp_name(getp(s)));
    return ret;
}
static u64 W lo_getfacet(u64 s, u64 id) { return getfacet(getp(s), id); }
static u64 W lo_empty(u64 ret)
{
    make_objects();
    putp(ptr(ret), classic_imp);
    incref(classic_imp);
    return ptr(ret);
}
static u64 W id_value(u64 s)
{
    if (!getp(s)) {
        pthread_mutex_lock(&lock);
        if (!getp(s)) {
            int n = get32(id_cnt) + 1;
            put32(id_cnt, n);
            putp(s, (u64)n);
        }
        pthread_mutex_unlock(&lock);
    }
    return getp(s);
}

/* facet: the reference count; winrun's own facets and _Locimp stay */
static u64 W fa_incref(u64 s)
{
    __atomic_add_fetch((uint32_t *)AT(s + FAC_REFS), 1, __ATOMIC_ACQ_REL);
    return 0;
}
static u64 W fa_decref(u64 s)
{
    return __atomic_sub_fetch((uint32_t *)AT(s + FAC_REFS), 1, __ATOMIC_ACQ_REL) == 0 ? s : 0;
}
static u64 W fa_ctor(u64 s, u64 refs)
{
    putp(s, vt[VT_FACET]);
    put32(s + FAC_REFS, (int32_t)refs);
    return s;
}
static u64 W fa_dtor(u64 s) { (void)s; return 0; }
static u64 W fa_deleting_dtor(u64 s, u64 fl)
{
    if (fl & 1) release(s);
    return s;
}
static u64 W fa_getcat(u64 pp, u64 loc) { (void)pp, (void)loc; return (u64)(int64_t)-1; }
static u64 W fa_register(u64 f) { (void)f; return 0; }

/* _Locimp: a copy to add facets to (_New_Locimp), and _Addfac */
static u64 new_imp(u64 from)
{
    u64 imp = alloc((size_t)(6 * ps + 8));
    putp(imp, vt[VT_LOCIMP]);
    put32(imp + FAC_REFS, 1);
    u64 n = from ? getp(from + LI_COUNT) : (u64)NIDS, vec = alloc((size_t)((n + 8) * (u64)ps));
    for (u64 i = 0; i < n && from; i++) {
        u64 f = getp(getp(from + LI_VEC) + i * (u64)ps);
        putp(vec + i * (u64)ps, f);
        if (f) incref(f);
    }
    putp(imp + LI_VEC, vec);
    putp(imp + LI_COUNT, n);
    put32(imp + LI_CATMASK, from ? get32(from + LI_CATMASK) : 0x3f);
    *AT(imp + LI_XPARENT) = 0;
    putp(imp + LI_NAME, from ? getp(from + LI_NAME) : 0);
    return imp;
}
static u64 W li_new(u64 from) { make_objects(); return new_imp(ptr(from)); }
static u64 W li_addfac(u64 imp, u64 f, u64 id)
{
    imp = ptr(imp);
    f = ptr(f);
    u64 n = getp(imp + LI_COUNT);
    if (id >= n) {
        u64 vec = alloc((size_t)((id + 8) * (u64)ps));
        memcpy(AT(vec), AT(getp(imp + LI_VEC)), (size_t)(n * (u64)ps));
        putp(imp + LI_VEC, vec);                    /* the old array stays: _Getfacet may be reading it */
        putp(imp + LI_COUNT, id + 1);
    }
    u64 slot = getp(imp + LI_VEC) + id * (u64)ps, old = getp(slot);
    incref(f);
    putp(slot, f);
    if (old) decref(old);
    putp(imp + LI_NAME, keep_str("*"));
    return 0;
}
static u64 W li_addfac_m(u64 imp, u64 f, u64 id) { return li_addfac(imp, f, id); }

/* each facet's _Getcat: its category, and in *pp ours */
static u64 getcat(u64 pp, int id, int cat)
{
    make_objects();
    if (ptr(pp) && !getp(ptr(pp))) {
        putp(ptr(pp), facets[id]);
        incref(facets[id]);
    }
    return (u64)cat;
}
static u64 W ct_getcat(u64 pp, u64 loc) { (void)loc; return getcat(pp, ID_CTYPE, 2); }
static u64 W np_getcat(u64 pp, u64 loc) { (void)loc; return getcat(pp, ID_NUMPUNCT, 8); }
static u64 W cv_getcat(u64 pp, u64 loc) { (void)loc; return getcat(pp, ID_CODECVT, 2); }
static u64 W nput_getcat(u64 pp, u64 loc) { (void)loc; return getcat(pp, ID_NUMPUT, 8); }
static u64 W nget_getcat(u64 pp, u64 loc) { (void)loc; return getcat(pp, ID_NUMGET, 8); }

/* ctype<char> */
static int lower_(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int upper_(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static u64 W ct_tolower(u64 s, u64 c) { (void)s; return (uint8_t)lower_((uint8_t)c); }
static u64 W ct_toupper(u64 s, u64 c) { (void)s; return (uint8_t)upper_((uint8_t)c); }
static u64 W ct_tolower_r(u64 s, u64 f, u64 l)
{
    (void)s;
    for (u64 p = ptr(f); p < ptr(l); p++) *AT(p) = (uint8_t)lower_(*AT(p));
    return l;
}
static u64 W ct_toupper_r(u64 s, u64 f, u64 l)
{
    (void)s;
    for (u64 p = ptr(f); p < ptr(l); p++) *AT(p) = (uint8_t)upper_(*AT(p));
    return l;
}
static u64 W ctf_widen(u64 s, u64 c) { (void)s; return (uint8_t)c; }
static u64 W ct_widen_r(u64 s, u64 f, u64 l, u64 to)
{
    (void)s;
    memcpy(AT(ptr(to)), AT(ptr(f)), (size_t)(ptr(l) - ptr(f)));
    return l;
}
static u64 W ct_narrow(u64 s, u64 c, u64 d) { (void)s, (void)d; return (uint8_t)c; }
static u64 W ct_narrow_r(u64 s, u64 f, u64 l, u64 d, u64 to)
{
    (void)d;
    return ct_widen_r(s, f, l, to);
}
static u64 W ct_is(u64 s, u64 m, u64 c) { return (*(int16_t *)AT(getp(s + CT_TABLE) + 2 * (uint8_t)c) & (int16_t)m) != 0; }
static u64 W ct_table(u64 s) { return getp(s + CT_TABLE); }
static u64 W ct_classic_table(void) { make_objects(); return ctype_table; }
static u64 W ct_ctor(u64 s, u64 tab, u64 del, u64 refs)
{
    make_objects();
    putp(s, vt[VT_CTYPE]);
    put32(s + FAC_REFS, (int32_t)refs);
    put32(s + 2 * ps, 0);
    putp(s + CT_TABLE, ptr(tab) ? ptr(tab) : ctype_table);
    put32(s + CT_DELFL, ptr(tab) ? (uint8_t)del : 0);
    putp(s + 5 * ps, 0);
    return s;
}
/* virtual calls on a ctype facet (the public members MSVC exports) */
static u64 W ctv_tolower(u64 s, u64 c) { return (uint8_t)vcall(s, FV(4), "i", (u64)(uint8_t)c); }
static u64 W ctv_toupper(u64 s, u64 c) { return (uint8_t)vcall(s, FV(6), "i", (u64)(uint8_t)c); }
static u64 W ctv_tolower_r(u64 s, u64 f, u64 l) { return vcall(s, FV(3), "pp", f, l); }
static u64 W ctv_toupper_r(u64 s, u64 f, u64 l) { return vcall(s, FV(5), "pp", f, l); }
static u64 W ctv_widen(u64 s, u64 c) { return ver == 60 ? (uint8_t)c : (uint8_t)vcall(s, FV(8), "i", (u64)(uint8_t)c); }
static u64 W ctv_narrow(u64 s, u64 c, u64 d)
{
    return ver == 60 ? (uint8_t)c : (uint8_t)vcall(s, FV(10), "ii", (u64)(uint8_t)c, (u64)(uint8_t)d);
}

/* numpunct<char> */
static u64 W np_dp(u64 s) { return *AT(s + NP_DP); }
static u64 W np_ksep(u64 s) { return *AT(s + NP_KSEP); }
static u64 W np_grouping(u64 s, u64 ret) { make_string(ret, (const char *)AT(getp(s + NP_GROUPING))); return ret; }
static u64 W np_falsename(u64 s, u64 ret) { make_string(ret, (const char *)AT(getp(s + NP_FALSE))); return ret; }
static u64 W np_truename(u64 s, u64 ret) { make_string(ret, (const char *)AT(getp(s + NP_TRUE))); return ret; }
static u64 W npv_dp(u64 s) { return (uint8_t)vcall(s, FV(3), ""); }
static u64 W npv_ksep(u64 s) { return (uint8_t)vcall(s, FV(4), ""); }
static u64 W npv_grouping(u64 s, u64 ret) { vcall(s, FV(5), "p", ret); return ret; }
static u64 W npv_falsename(u64 s, u64 ret) { vcall(s, FV(6), "p", ret); return ret; }
static u64 W npv_truename(u64 s, u64 ret) { vcall(s, FV(7), "p", ret); return ret; }

/* codecvt<char, char, _Mbstatet>: no conversion */
static u64 W cv_true(u64 s) { (void)s; return 1; }
static u64 W cv_false(u64 s) { (void)s; return 0; }
static u64 W cv_one(u64 s) { (void)s; return 1; }
static u64 W cvv_noconv(u64 s) { return (uint8_t)vcall(s, FV(3), ""); }
static u64 W cvv_max_length(u64 s) { return (uint32_t)vcall(s, FV(4), ""); }
static u64 W cvv_encoding(u64 s) { return (uint32_t)vcall(s, FV(5), ""); }
/* do_in, do_out (state, from, from_end, from_next&, to, to_end, to_next&): noconv */
static u64 W cv_inout(u64 s, u64 st, u64 f, u64 fe, u64 fn, u64 t, u64 te, u64 tn)
{
    (void)s, (void)st, (void)fe, (void)te;
    putp(ptr(fn), f);
    putp(ptr(tn), t);
    return 3;
}
static u64 W cv_unshift(u64 s, u64 st, u64 t, u64 te, u64 tn)
{
    (void)s, (void)st, (void)te;
    putp(ptr(tn), t);
    return 3;
}
static u64 W cv_length(u64 s, u64 st, u64 f, u64 l, u64 n)
{
    (void)s, (void)st;
    u64 m = ptr(l) - ptr(f);
    return ptr(n) < m ? ptr(n) : m;
}

/* num_put<char>: do_put and put.  The iterator (ostreambuf_iterator: _Failed,
 * _Strbuf) comes by value: two 4-byte slots on x86, its address on x64; the
 * result, the same, through the hidden pointer */
static u64 np_iter_put(u64 ret, u64 a, u64 b, u64 ios, int fill, int kind, int64_t iv, double dv, int x86)
{
    u64 sb = x86 ? ptr(b) : getp(a + 8);
    int failed = x86 ? (uint8_t)a : *AT(a);
    if (!failed) failed = !np_put(sb, ptr(ios), fill, kind, iv, dv);
    ret = ptr(ret);
    memset(AT(ret), 0, (size_t)(2 * ps));
    *AT(ret) = (uint8_t)failed;
    putp(ret + ps, sb);
    return ret;
}
#define NPUT(name, kind, conv)                                                                                 \
    static u64 W np4_##name(u64 s, u64 ret, u64 f, u64 sb, u64 ios, u64 fill, u64 v)                           \
    {                                                                                                          \
        (void)s;                                                                                               \
        return np_iter_put(ret, f, sb, ios, (uint8_t)fill, kind, conv, 0, 1);                                  \
    }                                                                                                          \
    static u64 W np8_##name(u64 s, u64 ret, u64 it, u64 ios, u64 fill, u64 v)                                  \
    {                                                                                                          \
        (void)s;                                                                                               \
        return np_iter_put(ret, it, 0, ios, (uint8_t)fill, kind, conv, 0, 0);                                  \
    }
NPUT(bool, N_BOOL, (int64_t)(uint8_t)v)
NPUT(long, N_LONG, (int64_t)(int32_t)v)
NPUT(ulong, N_ULONG, (int64_t)(uint32_t)v)
NPUT(ll, N_LL, (int64_t)v)
NPUT(ull, N_ULL, (int64_t)v)
NPUT(ptr, N_PTR, (int64_t)ptr(v))
static u64 W np4_double(u64 s, u64 ret, u64 f, u64 sb, u64 ios, u64 fill, double v)
{
    (void)s;
    return np_iter_put(ret, f, sb, ios, (uint8_t)fill, N_DOUBLE, 0, v, 1);
}
static u64 W np8_double(u64 s, u64 ret, u64 it, u64 ios, u64 fill, double v)
{
    (void)s;
    return np_iter_put(ret, it, 0, ios, (uint8_t)fill, N_DOUBLE, 0, v, 0);
}
/* put: the same through the facet's own do_put */
static u64 nput_call(u64 s, int slot, u64 ret, u64 a, u64 b, u64 ios, u64 fill, u64 v, int q)
{
    if (ps == 4) {
        uint32_t it[2] = { (uint32_t)a, (uint32_t)b };
        return vcall(s, NPS(slot), q ? "pIpiq" : "pIpip", ret, (u64)(uintptr_t)it, ios, fill, v);
    }
    return vcall(s, NPS(slot), "pppip", ret, a, ios, fill, v);
}
#define NPUTV(name, slot, q)                                                                                   \
    static u64 W npv4_##name(u64 s, u64 ret, u64 f, u64 sb, u64 ios, u64 fill, u64 v)                          \
    {                                                                                                          \
        return nput_call(s, slot, ret, f, sb, ios, fill, v, q);                                                \
    }                                                                                                          \
    static u64 W npv8_##name(u64 s, u64 ret, u64 it, u64 ios, u64 fill, u64 v)                                 \
    {                                                                                                          \
        return nput_call(s, slot, ret, it, 0, ios, fill, v, q);                                                \
    }
NPUTV(bool, 10, 0)
NPUTV(long, 9, 0)
NPUTV(ulong, 8, 0)
NPUTV(ll, 7, 1)
NPUTV(ull, 6, 1)
NPUTV(ptr, 3, 0)
static u64 W npv4_double(u64 s, u64 ret, u64 f, u64 sb, u64 ios, u64 fill, double v)
{
    uint32_t sl[8] = { (uint32_t)ret, (uint32_t)f, (uint32_t)sb, (uint32_t)ios, (uint32_t)fill };
    memcpy(sl + 5, &v, 8);
    msvcp32_thiscall((uint32_t)getp(getp(s) + (u64)FV(5) * 4), (uint32_t)s, sl, 7);
    return ret;
}
static u64 W npv8_double(u64 s, u64 ret, u64 it, u64 ios, u64 fill, double v)
{
    u64 fn = getp(getp(s) + (u64)FV(5) * 8);
    ((u64 (W *)(u64, u64, u64, u64, u64, double))(uintptr_t)fn)(s, ret, it, ios, fill, v);
    return ret;
}

/* num_get<char>: do_get (first, last: istreambuf_iterator { _Strbuf, _Got, _Val } by
 * value; the state and the value by reference) */
static u64 ng_iter_get(u64 ret, u64 sb, u64 ios, u64 state, u64 out, int kind)
{
    int st = 0;
    sb = ptr(sb);
    if (sb) ng_get(sb, ptr(ios), kind, ptr(out), &st);
    put32(ptr(state), get32(ptr(state)) | st);
    ret = ptr(ret);
    memset(AT(ret), 0, (size_t)(2 * ps));
    putp(ret, st & S_EOF ? 0 : sb);
    return ret;
}
#define NGET(name, kind)                                                                                       \
    static u64 W ng4_##name(u64 s, u64 ret, u64 fsb, u64 fg, u64 lsb, u64 lg, u64 ios, u64 st, u64 out)        \
    {                                                                                                          \
        (void)s, (void)fg, (void)lsb, (void)lg;                                                                \
        return ng_iter_get(ret, fsb, ios, st, out, kind);                                                      \
    }                                                                                                          \
    static u64 W ng8_##name(u64 s, u64 ret, u64 first, u64 last, u64 ios, u64 st, u64 out)                     \
    {                                                                                                          \
        (void)s, (void)last;                                                                                   \
        return ng_iter_get(ret, getp(ptr(first)), ios, st, out, kind);                                         \
    }
NGET(bool, G_BOOL)
NGET(ushort, G_USHORT)
NGET(uint, G_UINT)
NGET(long, G_LONG)
NGET(ulong, G_ULONG)
NGET(ll, G_LL)
NGET(ull, G_ULL)
NGET(float, G_FLOAT)
NGET(double, G_DOUBLE)
NGET(ldouble, G_LDOUBLE)
NGET(ptr, G_PTR)

/* ---- _Fiopen ---- */

static u64 fiopen(const char *name, const WCHAR *wname, int mode)
{
    static const struct { int m; const char *s; } modes[] = {
        { 0x01, "r" }, { 0x02, "w" }, { 0x12, "w" }, { 0x0a, "a" }, { 0x08, "a" }, { 0x03, "r+" },
        { 0x13, "w+" }, { 0x0b, "a+" }, { 0x09, "a+" },
    };
    int m = mode & ~(0x04 | 0x20 | 0x40 | 0x80);         /* ate, binary, _Nocreate, _Noreplace */
    const char *s = NULL;
    for (size_t i = 0; i < sizeof modes / sizeof *modes && !s; i++)
        if (modes[i].m == m) s = modes[i].s;
    if (!s) return 0;
    char ms[4];
    snprintf(ms, sizeof ms, "%s%s", s, mode & 0x20 ? "b" : "");
    if (mode & 0xc0) {                                  /* _Nocreate: it must be there; _Noreplace: not */
        struct crt_file *t = wname ? crt__wfopen(wname, (const WCHAR[]){ 'r', 0 }) : crt_fopen(name, "r");
        if (t) crt_fclose(t);
        if ((mode & 0x40) && !t) return 0;
        if ((mode & 0x80) && t) return 0;
    }
    WCHAR wm[4] = { 0 };
    for (int i = 0; ms[i]; i++) wm[i] = (WCHAR)ms[i];
    struct crt_file *f = wname ? crt__wfopen(wname, wm) : crt_fopen(name, ms);
    if (!f) return 0;
    if ((mode & 0x04) && crt__fseeki64(f, 0, 2)) {
        crt_fclose(f);
        return 0;
    }
    return ps == 4 ? crt32_file32(f) : (u64)(uintptr_t)f;
}
static u64 W f_fiopen(u64 name, u64 mode, u64 prot) { (void)prot; return fiopen((const char *)AT(ptr(name)), NULL, (int)mode); }
static u64 W f_wfiopen(u64 name, u64 mode, u64 prot) { (void)prot; return fiopen(NULL, (const WCHAR *)AT(ptr(name)), (int)mode); }

/* ---- msvcp71 to 90's basic_stringbuf<char>, basic_filebuf<char> and the streams on them ---- */

/* Visual C++ 2003 to 2008 export these from the DLL itself; the program's
 * inline code sees their members as <sstream> and <fstream> lay them out.
 * basic_stringbuf: basic_streambuf, then _Seekhigh, _Mystate (its _Strstate)
 * and the allocator (a byte, padded) */
#define SS_SEEKHIGH SB_SIZE
#define SS_STATE (SB_SIZE + ps)
#define SS_SIZE (SB_SIZE + ps + 8)
enum { SS_ALLOCATED = 1, SS_CONSTANT = 2, SS_NOREAD = 4, SS_APPEND = 8, SS_ATEND = 16 };
/* basic_filebuf: then _Pcvt, _Mychar, _Wrotesome, _State (msvcp71: an int),
 * _Closef, _Myfile (the program's FILE *: a 32-bit one for a 32-bit program) */
#define FB_PCVT SB_SIZE
#define FB_WROTE (SB_SIZE + ps + 1)
#define FB_STATE (SB_SIZE + ps + 4)
#define FB_CLOSEF (FB_STATE + (ver == 71 || ver == 60 ? 4 : 8))
#define FB_FILE ((FB_CLOSEF + 1 + ps - 1) / ps * ps)
#define FB_SIZE (FB_FILE + ps)
enum { FB_NEWFL, FB_OPENFL, FB_CLOSEFL };

static void bump_high(u64 s)                    /* _Seekhigh: the most that was written */
{
    if (pnext(s) && getp(s + SS_SEEKHIGH) < pnext(s)) putp(s + SS_SEEKHIGH, pnext(s));
}

static u64 W ssb_getstate(u64 s, u64 mode)
{
    (void)s;
    int st = 0;
    if (!(mode & 1)) st |= SS_NOREAD;
    if (!(mode & 2)) st |= SS_CONSTANT;
    if (mode & 8) st |= SS_APPEND;
    if (mode & 4) st |= SS_ATEND;
    return (u64)st;
}
static u64 W ssb_init(u64 s, u64 p, u64 n, u64 st)
{
    p = ptr(p), n = ptr(n);
    putp(s + SS_SEEKHIGH, 0);
    put32(s + SS_STATE, (int)st);
    if (n && (st & (SS_NOREAD | SS_CONSTANT)) != (SS_NOREAD | SS_CONSTANT)) {
        u64 b = alloc((size_t)n);
        memcpy(AT(b), AT(p), (size_t)n);
        putp(s + SS_SEEKHIGH, b + n);
        if (!(st & SS_NOREAD)) sb_setg(s, b, b, b + n);
        if (!(st & SS_CONSTANT)) {
            sb_setp3(s, b, st & SS_ATEND ? b + n : b, b + n);
            if (!gnext(s)) sb_setg(s, b, 0, b);
        }
        put32(s + SS_STATE, (int)st | SS_ALLOCATED);
    }
    return 0;
}
static u64 W ssb_tidy(u64 s)
{
    int st = get32(s + SS_STATE);
    if (st & SS_ALLOCATED) release(sb_eback(s));
    sb_setg(s, 0, 0, 0);
    sb_setp3(s, 0, 0, 0);
    putp(s + SS_SEEKHIGH, 0);
    put32(s + SS_STATE, st & ~SS_ALLOCATED);
    return 0;
}
static u64 W ssb_ctor(u64 s, u64 mode)
{
    sb_construct(s, vt[VT_SSB]);
    ssb_init(s, 0, 0, ssb_getstate(s, mode));
    return s;
}
static u64 W ssb_ctor_str(u64 s, u64 str, u64 mode)
{
    str = ptr(str);
    sb_construct(s, vt[VT_SSB]);
    ssb_init(s, str_data(str), str_size(str), ssb_getstate(s, mode));
    return s;
}
static u64 W ssb_dtor(u64 s)
{
    ssb_tidy(s);
    return sb_dtor(s);
}
static u64 W ssb_deleting_dtor(u64 s, u64 fl)
{
    ssb_dtor(s);
    if (fl & 1) release(s);
    return s;
}
static u64 W ssb_str(u64 s, u64 ret)
{
    int st = get32(s + SS_STATE);
    if (!(st & SS_CONSTANT) && pnext(s)) {             /* what was written */
        u64 hi = getp(s + SS_SEEKHIGH) < pnext(s) ? pnext(s) : getp(s + SS_SEEKHIGH);
        make_string_n(ret, AT(sb_pbase(s)), (size_t)(hi - sb_pbase(s)));
    } else if (!(st & SS_NOREAD) && gnext(s))          /* what there is to read */
        make_string_n(ret, AT(sb_eback(s)), (size_t)(sb_egptr(s) - sb_eback(s)));
    else make_string_n(ret, "", 0);
    return ret;
}
static u64 W ssb_str_set(u64 s, u64 str)
{
    str = ptr(str);
    ssb_tidy(s);
    ssb_init(s, str_data(str), str_size(str), (u64)(uint32_t)get32(s + SS_STATE));
    return 0;
}
static u64 W ssb_overflow(u64 s, u64 c)
{
    int st = get32(s + SS_STATE);
    if ((st & SS_APPEND) && pnext(s) && pnext(s) < getp(s + SS_SEEKHIGH))
        sb_setp3(s, sb_pbase(s), getp(s + SS_SEEKHIGH), sb_epptr(s));
    if ((int)c == EOF_) return 0;
    if (pnavail(s) > 0) {
        *AT(pnext(s)) = (uint8_t)c;
        padvance(s, 1);
        return (uint8_t)c;
    }
    if (st & SS_CONSTANT) return (uint32_t)EOF_;
    /* grow by half, 32 at least, as <sstream> does */
    u64 old = sb_eback(s), oldsize = pnext(s) ? sb_epptr(s) - old : 0;
    u64 inc = oldsize / 2 < 32 ? 32 : oldsize / 2;
    while (inc && INT_MAX - inc < oldsize) inc /= 2;
    if (!inc) return (uint32_t)EOF_;
    u64 size = oldsize + inc, b = alloc((size_t)size);
    if (oldsize) memcpy(AT(b), AT(old), (size_t)oldsize);
    if (!oldsize) {
        putp(s + SS_SEEKHIGH, b);
        sb_setp(s, b, b + size);
        if (st & SS_NOREAD) sb_setg(s, b, 0, b);
        else sb_setg(s, b, b, b + 1);
    } else {
        putp(s + SS_SEEKHIGH, getp(s + SS_SEEKHIGH) - old + b);
        sb_setp3(s, b + (sb_pbase(s) - old), b + (pnext(s) - old), b + size);
        if (st & SS_NOREAD) sb_setg(s, b, 0, b);
        else sb_setg(s, b, b + (gnext(s) - old), pnext(s) + 1);
    }
    if (st & SS_ALLOCATED) release(old);
    put32(s + SS_STATE, st | SS_ALLOCATED);
    *AT(pnext(s)) = (uint8_t)c;
    padvance(s, 1);
    return (uint8_t)c;
}
static u64 W ssb_pbackfail(u64 s, u64 c)
{
    u64 g = gnext(s);
    if (!g || g <= sb_eback(s) ||
        ((int)c != EOF_ && (uint8_t)c != AT(g)[-1] && (get32(s + SS_STATE) & SS_CONSTANT)))
        return (uint32_t)EOF_;
    gadvance(s, -1);
    if ((int)c == EOF_) return 0;
    *AT(gnext(s)) = (uint8_t)c;
    return (uint8_t)c;
}
static u64 W ssb_underflow(u64 s)
{
    u64 g = gnext(s), hi = getp(s + SS_SEEKHIGH);
    if (!g) return (uint32_t)EOF_;
    if (g < sb_egptr(s)) return *AT(g);
    if ((get32(s + SS_STATE) & SS_NOREAD) || !pnext(s) || (pnext(s) <= g && hi <= g)) return (uint32_t)EOF_;
    bump_high(s);
    sb_setg(s, sb_eback(s), g, getp(s + SS_SEEKHIGH));
    return *AT(gnext(s));
}
/* the seek both seekoff and seekpos end in: off from the start, or -1 */
static int64_t ssb_seek(u64 s, int64_t off, int which)
{
    int64_t high = (int64_t)(getp(s + SS_SEEKHIGH) - sb_eback(s));
    if ((which & 1) && gnext(s)) {
        if (off < 0 || off > high) return -1;
        gadvance(s, (int)((int64_t)(sb_eback(s) - gnext(s)) + off));
        if ((which & 2) && pnext(s)) sb_setp3(s, sb_pbase(s), gnext(s), sb_epptr(s));
        return off;
    }
    if ((which & 2) && pnext(s)) {
        if (off < 0 || off > high) return -1;
        padvance(s, (int)((int64_t)(sb_eback(s) - pnext(s)) + off));
        return off;
    }
    return -1;
}
static int64_t soff(u64 off) { return o32 ? (int64_t)(int32_t)off : (int64_t)off; }
static u64 W ssb_seekoff(u64 s, u64 ret, u64 off, u64 way, u64 which)
{
    int64_t o = soff(off);
    bump_high(s);
    u64 base = (which & 1) && gnext(s) ? gnext(s) : pnext(s);
    if ((int)way == 2) o += (int64_t)(getp(s + SS_SEEKHIGH) - sb_eback(s));
    else if ((int)way == 1 && ((which & 1) && gnext(s) ? !(which & 2) : 1)) o += (int64_t)(base - sb_eback(s));
    else if ((int)way != 0) o = -1;
    make_pos(ret, o < 0 ? -1 : ssb_seek(s, o, (int)which));
    return ret;
}
/* an fpos<_Mbstatet> by value: six slots on x86 (_Myoff, then _Fpos), its address on x64 */
static int64_t pos_at(u64 p) { return get64(p) + get64(p + 8); }
static int64_t pos_of(const u64 *a)
{
    int64_t off = o32 ? (int64_t)(int32_t)a[0] : (int64_t)((uint32_t)a[0] | a[1] << 32);
    return off + (int64_t)((uint32_t)a[2] | a[3] << 32);
}
static u64 W ssb_seekpos4(u64 s, u64 ret, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 which)
{
    u64 a[4] = { a0, a1, a2, a3 };
    (void)a4, (void)a5;
    int64_t o = pos_of(a);
    bump_high(s);
    make_pos(ret, o < 0 ? -1 : ssb_seek(s, o, (int)which));
    return ret;
}
static u64 W ssb_seekpos8(u64 s, u64 ret, u64 pos, u64 which)
{
    int64_t o = pos_at(ptr(pos));
    bump_high(s);
    make_pos(ret, o < 0 ? -1 : ssb_seek(s, o, (int)which));
    return ret;
}

/* basic_filebuf<char>, unbuffered on the FILE's own buffer: its pointers stay
 * empty, so every character goes through overflow and uflow to the C runtime */
static struct crt_file *fb_file(u64 s)
{
    u64 f = getp(s + FB_FILE);
    if (!f) return NULL;
    return ps == 4 ? crt32_file64((uint32_t)f) : (struct crt_file *)(uintptr_t)f;
}
static u64 W fb_init(u64 s, u64 file, u64 which)
{
    *AT(s + FB_CLOSEF) = (int)which == FB_OPENFL;
    *AT(s + FB_WROTE) = 0;
    sb_init(s);
    putp(s + FB_FILE, ptr(file));
    memset(AT(s + FB_STATE), 0, ver == 71 || ver == 60 ? 4 : 8);
    putp(s + FB_PCVT, 0);
    return 0;
}
static u64 W fb_initcvt(u64 s, u64 cv)
{
    cv = ptr(cv);
    int noconv = !cv || cv == facets[ID_CODECVT] || (uint8_t)vcall(cv, FV(3), "");
    putp(s + FB_PCVT, noconv ? 0 : cv);         /* a codecvt that converts: bytes go as they are */
    sb_init(s);
    return 0;
}
static u64 W fb_ctor(u64 s, u64 file)
{
    sb_construct(s, vt[VT_FB]);
    fb_init(s, file, FB_NEWFL);
    return s;
}
static u64 W fb_close(u64 s)
{
    u64 ans = s;
    struct crt_file *f = fb_file(s);
    if (!f || crt_fclose(f)) ans = 0;
    fb_init(s, 0, FB_CLOSEFL);
    return ans;
}
static u64 W fb_dtor(u64 s)
{
    if (*AT(s + FB_CLOSEF)) fb_close(s);
    return sb_dtor(s);
}
static u64 W fb_deleting_dtor(u64 s, u64 fl)
{
    fb_dtor(s);
    if (fl & 1) release(s);
    return s;
}
static u64 fb_open_(u64 s, const char *name, const WCHAR *wname, int mode)
{
    if (getp(s + FB_FILE)) return 0;
    u64 f = fiopen(name, wname, mode);
    if (!f) return 0;
    fb_init(s, f, FB_OPENFL);
    fb_initcvt(s, getfacet(loc_imp(getp(s + SB_PLOC)), ID_CODECVT));
    return s;
}
static u64 W fb_open(u64 s, u64 name, u64 mode, u64 prot) { (void)prot; return fb_open_(s, (const char *)AT(ptr(name)), NULL, (int)mode); }
static u64 W fb_wopen(u64 s, u64 name, u64 mode, u64 prot) { (void)prot; return fb_open_(s, NULL, (const WCHAR *)AT(ptr(name)), (int)mode); }
static u64 W fb_is_open(u64 s) { return getp(s + FB_FILE) != 0; }
static u64 W fb_endwrite(u64 s) { (void)s; return 1; }
static u64 W fb_overflow(u64 s, u64 c)
{
    if ((int)c == EOF_) return 0;
    if (pnavail(s) > 0) {
        *AT(pnext(s)) = (uint8_t)c;
        padvance(s, 1);
        return (uint8_t)c;
    }
    struct crt_file *f = fb_file(s);
    if (!f) return (uint32_t)EOF_;
    *AT(s + FB_WROTE) = 1;
    return crt_fputc((uint8_t)c, f) == EOF_ ? (uint32_t)EOF_ : (uint8_t)c;
}
static u64 W fb_pbackfail(u64 s, u64 c)
{
    u64 g = gnext(s);
    if (g && sb_eback(s) < g && ((int)c == EOF_ || AT(g)[-1] == (uint8_t)c)) {
        gadvance(s, -1);
        return (int)c == EOF_ ? 0 : (uint8_t)c;
    }
    struct crt_file *f = fb_file(s);
    if (!f || (int)c == EOF_) return (uint32_t)EOF_;
    return crt_ungetc((uint8_t)c, f) == EOF_ ? (uint32_t)EOF_ : (uint8_t)c;
}
static u64 W fb_uflow(u64 s)
{
    if (gnavail(s) > 0) {
        int c = *AT(gnext(s));
        gadvance(s, 1);
        return (uint32_t)c;
    }
    struct crt_file *f = fb_file(s);
    return f ? (uint32_t)crt_fgetc(f) : (uint32_t)EOF_;
}
static u64 W fb_underflow(u64 s)
{
    if (gnavail(s) > 0) return *AT(gnext(s));
    int c = (int)vcall(s, SV(V_UFLOW), "");
    if (c != EOF_) vcall(s, SV(V_PBACKFAIL), "i", (u64)(uint32_t)c);
    return (uint32_t)c;
}
/* fpos from a file's position: _Myoff 0, _Fpos the position */
static void make_fpos(u64 ret, int64_t pos)
{
    if (pos < 0) {
        make_pos(ret, -1);
        return;
    }
    put64(ret, 0);
    put64(ret + 8, pos);
    put64(ret + 16, 0);
}
static int64_t fb_seek(u64 s, int64_t off, int way)
{
    struct crt_file *f = fb_file(s);
    if (!f || ((off || way != 1) && crt__fseeki64(f, off, way))) return -1;
    return crt__ftelli64(f);
}
static u64 W fb_seekoff(u64 s, u64 ret, u64 off, u64 way, u64 which)
{
    (void)which;
    make_fpos(ret, fb_seek(s, soff(off), (int)way));
    return ret;
}
static u64 W fb_seekpos4(u64 s, u64 ret, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 which)
{
    u64 a[4] = { a0, a1, a2, a3 };
    (void)a4, (void)a5, (void)which;
    make_fpos(ret, fb_seek(s, pos_of(a), 0));
    return ret;
}
static u64 W fb_seekpos8(u64 s, u64 ret, u64 pos, u64 which)
{
    (void)which;
    make_fpos(ret, fb_seek(s, pos_at(ptr(pos)), 0));
    return ret;
}
static u64 W fb_setbuf(u64 s, u64 p, u64 n)
{
    struct crt_file *f = fb_file(s);
    p = ptr(p);
    if (!f || crt_setvbuf(f, p ? (char *)AT(p) : NULL, p ? 0 : 4, (size_t)soff(n))) return 0;   /* _IOFBF, _IONBF */
    fb_init(s, getp(s + FB_FILE), FB_OPENFL);
    return s;
}
static u64 W fb_sync(u64 s)
{
    struct crt_file *f = fb_file(s);
    return !f || !crt_fflush(f) ? 0 : (uint32_t)EOF_;
}
static u64 W fb_imbue(u64 s, u64 loc)
{
    fb_initcvt(s, getfacet(loc_imp(ptr(loc)), ID_CODECVT));
    return 0;
}

/* The streams: istringstream, ostringstream, stringstream, ifstream, ofstream,
 * fstream (kind k: k % 3 the stream class under it, from 3 a file).  Each is
 * its stream class's vbptrs (and _Chcount), its buffer, then basic_ios. */
enum { K_ISS, K_OSS, K_SS, K_IFS, K_OFS, K_FS, NKS };
static u64 vbt_k[NKS][2];
static u64 st_buf(int k) { return (u64)(k % 3 == 0 ? ISB : k % 3 == 1 ? OSB : IOSB); }
static u64 st_vbase(int k)
{
    u64 n = (u64)(k >= K_IFS ? FB_SIZE : SS_SIZE), a = o32 ? 4 : 8;
    return st_buf(k) + (n + a - 1) / a * a;
}
static int st_mode(int k) { return k % 3 == 0 ? 1 : k % 3 == 1 ? 2 : 0; }   /* in or out, always */
/* the stream class under it, on the buffer; then the buffer is made (fn) */
static void st_construct(u64 s, int k, u64 vb)
{
    if ((int)vb) {
        putp(s, vbt_k[k][0]);
        if (k % 3 == 2) putp(s + IOS_OS, vbt_k[k][1]);
        ib_ctor(s + st_vbase(k));
    }
    u64 sb = s + st_buf(k);
    if (k % 3 == 0) is_ctor(s, sb, 0, 0);
    else if (k % 3 == 1) os_ctor(s, sb, 0, 0);
    else iost_ctor(s, sb, 0);
    putp(s + st_vbase(k), vt[VT_ISS + k]);
}
/* ??1, the destructor proper, is virtual (from ios_base) and so takes basic_ios's
 * address, as the vtable's entries do; ??_D, the whole object's, takes the start */
static void st_dtor(u64 s, int k)                  /* the buffer; the stream class has nothing */
{
    if (k >= K_IFS) fb_dtor(s + st_buf(k));
    else ssb_dtor(s + st_buf(k));
}
static void st_vbdtor(u64 s, int k)
{
    st_dtor(s, k);
    ios_dtor(s + st_vbase(k));
}
static u64 st_deleting_dtor(u64 ios, u64 fl, int k)  /* from basic_ios's vtable */
{
    u64 s = ios - st_vbase(k);
    st_vbdtor(s, k);
    if (fl & 1) release(s);
    return ios;
}
static void st_fail(u64 s, int k) { ios_setstate(s + st_vbase(k), S_FAIL); }

#define SSTREAM(k, n)                                                                                   \
    static u64 W n##_ctor(u64 s, u64 mode, u64 vb)                                                      \
    {                                                                                                   \
        st_construct(s, k, vb);                                                                         \
        ssb_ctor(s + st_buf(k), mode | (u64)st_mode(k));                                                \
        return s;                                                                                       \
    }                                                                                                   \
    static u64 W n##_ctor_str(u64 s, u64 str, u64 mode, u64 vb)                                         \
    {                                                                                                   \
        st_construct(s, k, vb);                                                                         \
        ssb_ctor_str(s + st_buf(k), str, mode | (u64)st_mode(k));                                       \
        return s;                                                                                       \
    }                                                                                                   \
    static u64 W n##_dtor(u64 ios) { st_dtor(ios - st_vbase(k), k); return 0; }                         \
    static u64 W n##_vbdtor(u64 s) { st_vbdtor(s, k); return 0; }                                      \
    static u64 W n##_deleting_dtor(u64 ios, u64 fl) { return st_deleting_dtor(ios, fl, k); }           \
    static u64 W n##_rdbuf(u64 s) { return s + st_buf(k); }                                            \
    static u64 W n##_str(u64 s, u64 ret) { return ssb_str(s + st_buf(k), ret); }                       \
    static u64 W n##_str_set(u64 s, u64 str) { return ssb_str_set(s + st_buf(k), str); }
SSTREAM(K_ISS, iss)
SSTREAM(K_OSS, oss)
SSTREAM(K_SS, sss)

#define FSTREAM(k, n)                                                                                   \
    static u64 W n##_ctor0(u64 s, u64 vb)                                                               \
    {                                                                                                   \
        st_construct(s, k, vb);                                                                         \
        fb_ctor(s + st_buf(k), 0);                                                                      \
        return s;                                                                                       \
    }                                                                                                   \
    static u64 W n##_ctor_file(u64 s, u64 file, u64 vb)                                                 \
    {                                                                                                   \
        st_construct(s, k, vb);                                                                         \
        fb_ctor(s + st_buf(k), file);                                                                   \
        return s;                                                                                       \
    }                                                                                                   \
    static u64 W n##_open(u64 s, u64 name, u64 mode, u64 prot)                                          \
    {                                                                                                   \
        if (!fb_open(s + st_buf(k), name, mode | (u64)st_mode(k), prot)) st_fail(s, k);                 \
        return 0;                                                                                       \
    }                                                                                                   \
    static u64 W n##_wopen(u64 s, u64 name, u64 mode, u64 prot)                                         \
    {                                                                                                   \
        if (!fb_wopen(s + st_buf(k), name, mode | (u64)st_mode(k), prot)) st_fail(s, k);                \
        return 0;                                                                                       \
    }                                                                                                   \
    static u64 W n##_ctor_name(u64 s, u64 name, u64 mode, u64 prot, u64 vb)                             \
    {                                                                                                   \
        n##_ctor0(s, vb);                                                                               \
        n##_open(s, name, mode, prot);                                                                  \
        return s;                                                                                       \
    }                                                                                                   \
    static u64 W n##_ctor_name6(u64 s, u64 name, u64 mode, u64 vb) /* msvcp60: no protection */      \
    {                                                                                                   \
        return n##_ctor_name(s, name, mode, 0x40, vb);                                                 \
    }                                                                                                   \
    static u64 W n##_ctor_wname(u64 s, u64 name, u64 mode, u64 prot, u64 vb)                            \
    {                                                                                                   \
        n##_ctor0(s, vb);                                                                               \
        n##_wopen(s, name, mode, prot);                                                                 \
        return s;                                                                                       \
    }                                                                                                   \
    static u64 W n##_close(u64 s)                                                                       \
    {                                                                                                   \
        if (!fb_close(s + st_buf(k))) st_fail(s, k);                                                    \
        return 0;                                                                                       \
    }                                                                                                   \
    static u64 W n##_is_open(u64 s) { return fb_is_open(s + st_buf(k)); }                             \
    static u64 W n##_dtor(u64 ios) { st_dtor(ios - st_vbase(k), k); return 0; }                         \
    static u64 W n##_vbdtor(u64 s) { st_vbdtor(s, k); return 0; }                                      \
    static u64 W n##_deleting_dtor(u64 ios, u64 fl) { return st_deleting_dtor(ios, fl, k); }           \
    static u64 W n##_rdbuf(u64 s) { return s + st_buf(k); }
FSTREAM(K_IFS, ifs)
FSTREAM(K_OFS, ofs)
FSTREAM(K_FS, fst)

/* ---- the names ---- */

#define CT "U?$char_traits@D@std@@"
#define C_(n) "?$" n "@D" CT "@std@@"       /* a class template of <char, char_traits<char>> */
#define SBUF C_("basic_streambuf")
#define BIOS C_("basic_ios")
#define OSTR C_("basic_ostream")
#define ISTR C_("basic_istream")
#define IOST C_("basic_iostream")
#define OSREF "AAV01@"                      /* basic_ostream & as the result of one of its members */
#define FPOS "?AV?$fpos@*@2@"
#define STR "?AV?$basic_string@D" CT "V?$allocator@D@2@@2@"
#define NPUT_C "?$num_put@DV?$ostreambuf_iterator@D" CT "@std@@@std@@"
#define NGET_C "?$num_get@DV?$istreambuf_iterator@D" CT "@std@@@std@@"
#define OSBI "?AV?$ostreambuf_iterator@D" CT "@2@V32@AAVios_base@2@D"
#define ISBI "?AV?$istreambuf_iterator@D" CT "@2@V32@0AAVios_base@2@AAH"
#define FREEOS "@std@@YAAAV?$basic_ostream@D" CT "@0@AAV10@"
#define FREEIS "@std@@YAAAV?$basic_istream@D" CT "@0@AAV10@"
#define AL "V?$allocator@D@2@"
#define C3_(n) "?$" n "@D" CT AL "@std@@"   /* a class template of <char, char_traits<char>, allocator<char>> */
#define SSBUF C3_("basic_stringbuf")
#define FBUF C_("basic_filebuf")
#define STRARG1 "ABV?$basic_string@D" CT AL "@1@"   /* const std::string & in a constructor */
#define STRARG2 "ABV?$basic_string@D" CT AL "@2@"   /* and in a member */
#define SSTREAM_NAMES(C, n, k)                                                                                  \
    M("??0" C "QAE@H@Z", "pii", n##_ctor), M("??0" C "QAE@" STRARG1 "H@Z", "ppii", n##_ctor_str),             \
    M("??1" C "UAE@XZ", "p", n##_dtor), M("??_D" C "QAEXXZ", "p", n##_vbdtor),                                 \
    M("#" #n " deleting destructor", "pi", n##_deleting_dtor),                                                  \
    M("?rdbuf@" C "QBEPAV?$basic_stringbuf@D" CT AL "@2@XZ", "p", n##_rdbuf),                                  \
    M("?str@" C "QBE" STR "XZ", "pp", n##_str), M("?str@" C "QAEX" STRARG2 "@Z", "pp", n##_str_set),         \
    D("??_7" C "6B@", D_VT_BUF + 2 + k), D("??_8" C "7B@", D_VBT_K + 2 * k)
#define FSTREAM_NAMES(C, n, k)                                                                                  \
    M("??0" C "QAE@XZ", "pi", n##_ctor0), M("??0" C "QAE@PBDHH@Z", "ppiii", n##_ctor_name),                    \
    M("??0" C "QAE@PB_WHH@Z", "ppiii", n##_ctor_wname), M("??0" C "QAE@PBGHH@Z", "ppiii", n##_ctor_wname),     \
    M("??0" C "QAE@PAU_iobuf@@@Z", "ppi", n##_ctor_file),                                                       \
    M("??1" C "UAE@XZ", "p", n##_dtor), M("??_D" C "QAEXXZ", "p", n##_vbdtor),                                 \
    M("#" #n " deleting destructor", "pi", n##_deleting_dtor),                                                  \
    M("?rdbuf@" C "QBEPAV?$basic_filebuf@D" CT "@2@XZ", "p", n##_rdbuf),                                       \
    M("?is_open@" C "QBE_NXZ", "p", n##_is_open), M("?close@" C "QAEXXZ", "p", n##_close),                     \
    M("??0" C "QAE@PBDH@Z", "ppii", n##_ctor_name6), M("?open@" C "QAEXPBDH@Z", "ppi", n##_open),           \
    M("?open@" C "QAEXPBDHH@Z", "ppii", n##_open), M("?open@" C "QAEXPB_WHH@Z", "ppii", n##_wopen),           \
    M("?open@" C "QAEXPBGHH@Z", "ppii", n##_wopen),                                                             \
    D("??_7" C "6B@", D_VT_BUF + 2 + k), D("??_8" C "7B@", D_VBT_K + 2 * k)

enum { K_FN, K_MEMBER, K_DATA };

/* data: what each names */
enum { D_COUT, D_CERR, D_CLOG, D_CIN, D_PCOUT, D_PCERR, D_PCLOG, D_PCIN, D_ID_CT, D_ID_NP, D_ID_CV, D_ID_NPUT,
       D_ID_NGET, D_IDCNT, D_INITCNT, D_INDEX, D_VT_IOS, D_VT_BIOS, D_VT_SB, D_VT_OS, D_VT_IS, D_VT_IOSTREAM,
       D_VT_CT, D_VT_NP, D_VT_CV, D_VT_NPUT, D_VT_NGET, D_VBT_OS, D_VBT_IS,
       D_VT_BUF, D_VBT_K = D_VT_BUF + 8 };     /* msvcp71 to 90: VT_SSB to VT_FS; vbt_k by kind, two each */

struct entry {
    const char *name, *sig;     /* the x86 name (~: size_t); the 32-bit call's arguments */
    void *fn, *fn64;            /* fn64: the x64 one, where the arguments are laid out otherwise */
    int kind, data;
};

#define M(n, s, f) { n, s, (void *)(f), NULL, K_MEMBER, 0 }
#define M2(n, s, f4, f8) { n, s, (void *)(f4), (void *)(f8), K_MEMBER, 0 }
#define F(n, s, f) { n, s, (void *)(f), NULL, K_FN, 0 }
#define D(n, d) { n, NULL, NULL, NULL, K_DATA, d }

static const struct entry table[] = {
    /* the objects */
    D("?cout@std@@3V?$basic_ostream@D" CT "@1@A", D_COUT), D("?cerr@std@@3V?$basic_ostream@D" CT "@1@A", D_CERR),
    D("?clog@std@@3V?$basic_ostream@D" CT "@1@A", D_CLOG), D("?cin@std@@3V?$basic_istream@D" CT "@1@A", D_CIN),
    D("?_Ptr_cout@std@@3PAV?$basic_ostream@D" CT "@1@A", D_PCOUT), D("?_Ptr_cerr@std@@3PAV?$basic_ostream@D" CT "@1@A", D_PCERR),
    D("?_Ptr_clog@std@@3PAV?$basic_ostream@D" CT "@1@A", D_PCLOG), D("?_Ptr_cin@std@@3PAV?$basic_istream@D" CT "@1@A", D_PCIN),
    D("?id@?$ctype@D@std@@2V0locale@2@A", D_ID_CT), D("?id@?$numpunct@D@std@@2V0locale@2@A", D_ID_NP),
    D("?id@?$codecvt@DD*@std@@2V0locale@2@A", D_ID_CV), D("?id@" NPUT_C "2V0locale@2@A", D_ID_NPUT),
    D("?id@" NGET_C "2V0locale@2@A", D_ID_NGET), D("?_Id_cnt@id@locale@std@@0HA", D_IDCNT),
    D("?_Init_cnt@Init@ios_base@std@@0HA", D_INITCNT), D("?_Index@ios_base@std@@0HA", D_INDEX),
    D("??_7ios_base@std@@6B@", D_VT_IOS), D("??_7" BIOS "6B@", D_VT_BIOS), D("??_7" SBUF "6B@", D_VT_SB),
    D("??_7" OSTR "6B@", D_VT_OS), D("??_7" ISTR "6B@", D_VT_IS), D("??_7" IOST "6B@", D_VT_IOSTREAM),
    D("??_7?$ctype@D@std@@6B@", D_VT_CT), D("??_7?$numpunct@D@std@@6B@", D_VT_NP),
    D("??_7?$codecvt@DD*@std@@6B@", D_VT_CV), D("??_7" NPUT_C "6B@", D_VT_NPUT),
    D("??_7" NGET_C "6B@", D_VT_NGET), D("??_8" OSTR "7B@", D_VBT_OS), D("??_8" ISTR "7B@", D_VBT_IS),

    /* ios_base */
    M("?flags@ios_base@std@@QBEHXZ", "p", ib_flags), M("?flags@ios_base@std@@QAEHH@Z", "pi", ib_flags_set),
    M("?setf@ios_base@std@@QAEHH@Z", "pi", ib_setf), M("?setf@ios_base@std@@QAEHHH@Z", "pii", ib_setf2),
    M("?unsetf@ios_base@std@@QAEXH@Z", "pi", ib_unsetf),
    M("?precision@ios_base@std@@QBE^XZ", "p", ib_prec), M("?precision@ios_base@std@@QAE^^@Z", "pz", ib_prec_set),
    M("?width@ios_base@std@@QBE^XZ", "p", ib_width), M("?width@ios_base@std@@QAE^^@Z", "pz", ib_width_set),
    M("?rdstate@ios_base@std@@QBEHXZ", "p", ib_rdstate), M("?clear@ios_base@std@@QAEXH_N@Z", "pii", ib_clear2),
    M("?clear@ios_base@std@@QAEXH@Z", "pi", ib_clear), M("?clear@ios_base@std@@QAEXI@Z", "pi", ib_clear),
    M("?setstate@ios_base@std@@QAEXH_N@Z", "pii", ib_setstate2), M("?setstate@ios_base@std@@QAEXH@Z", "pi", ib_setstate),
    M("?setstate@ios_base@std@@QAEXI@Z", "pi", ib_setstate),
    M("?good@ios_base@std@@QBE_NXZ", "p", ib_good), M("?eof@ios_base@std@@QBE_NXZ", "p", ib_eof),
    M("?fail@ios_base@std@@QBE_NXZ", "p", ib_fail), M("?bad@ios_base@std@@QBE_NXZ", "p", ib_bad),
    M("??7ios_base@std@@QBE_NXZ", "p", ib_fail), M("??Bios_base@std@@QBE_NXZ", "p", ib_ok),
    M("?exceptions@ios_base@std@@QBEHXZ", "p", ib_exceptions), M("?exceptions@ios_base@std@@QAEXH@Z", "pi", ib_exceptions_set),
    M("?exceptions@ios_base@std@@QAEXI@Z", "pi", ib_exceptions_set),
    M("?getloc@ios_base@std@@QBE?AVlocale@2@XZ", "pp", ib_getloc),
    M("?imbue@ios_base@std@@QAE?AVlocale@2@ABV32@@Z", "ppp", ib_imbue),
    F("?sync_with_stdio@ios_base@std@@SA_N_N@Z", "i", ib_sync_with_stdio), F("?xalloc@ios_base@std@@SAHXZ", "", ib_xalloc),
    M("?iword@ios_base@std@@QAEAAJH@Z", "pi", ib_iword), M("?pword@ios_base@std@@QAEAAPAXH@Z", "pi", ib_pword),
    M("??0ios_base@std@@IAE@XZ", "p", ib_ctor), M("??1ios_base@std@@UAE@XZ", "p", ib_dtor),
    M("?_Init@ios_base@std@@IAEXXZ", "p", ib_init), F("?_Ios_base_dtor@ios_base@std@@CAXPAV12@@Z", "p", ib_ios_base_dtor),
    M("?_Addstd@ios_base@std@@IAEXXZ", "p", ib_addstd), /* msvcp60 */
    F("?_Addstd@ios_base@std@@SAXPAV12@@Z", "p", ib_addstd), M("?copyfmt@ios_base@std@@QAEAAV12@ABV12@@Z", "pp", ib_copyfmt),
    M("??0Init@ios_base@std@@QAE@XZ", "p", ib_init_ctor), M("??1Init@ios_base@std@@QAE@XZ", "p", ib_init_dtor),
    F("?_Init_ctor@Init@ios_base@std@@CAXPAV123@@Z", "p", ib_init_static),
    F("?_Init_dtor@Init@ios_base@std@@CAXPAV123@@Z", "p", ib_init_static),
    M("#ios_base deleting destructor", "pi", ib_deleting_dtor),

    /* basic_ios<char> */
    M("?rdbuf@" BIOS "QBEPAV?$basic_streambuf@D" CT "@2@XZ", "p", bi_rdbuf),
    M("?rdbuf@" BIOS "QAEPAV?$basic_streambuf@D" CT "@2@PAV32@@Z", "pp", bi_rdbuf_set),
    M("?clear@" BIOS "QAEXH_N@Z", "pii", bi_clear2), M("?clear@" BIOS "QAEXI@Z", "pi", bi_clear),
    M("?setstate@" BIOS "QAEXH_N@Z", "pii", bi_setstate2), M("?setstate@" BIOS "QAEXI@Z", "pi", bi_setstate),
    M("?tie@" BIOS "QBEPAV?$basic_ostream@D" CT "@2@XZ", "p", bi_tie),
    M("?tie@" BIOS "QAEPAV?$basic_ostream@D" CT "@2@PAV32@@Z", "pp", bi_tie_set),
    M("?fill@" BIOS "QBEDXZ", "p", bi_fill), M("?fill@" BIOS "QAEDD@Z", "pi", bi_fill_set),
    M("?widen@" BIOS "QBEDD@Z", "pi", bi_widen), M("?narrow@" BIOS "QBEDDD@Z", "pii", bi_narrow),
    M("?imbue@" BIOS "QAE?AVlocale@2@ABV32@@Z", "ppp", bi_imbue),
    M("?init@" BIOS "IAEXPAV?$basic_streambuf@D" CT "@2@_N@Z", "ppi", bi_init),
    M("??0" BIOS "IAE@XZ", "p", bi_ctor), M("??0" BIOS "QAE@PAV?$basic_streambuf@D" CT "@1@@Z", "pp", bi_ctor_sb),
    M("??1" BIOS "UAE@XZ", "p", ib_dtor), M("?copyfmt@" BIOS "QAEAAV12@ABV12@@Z", "pp", bi_copyfmt),

    /* basic_streambuf<char> */
    M("??0" SBUF "IAE@XZ", "p", sb_ctor), M("??1" SBUF "UAE@XZ", "p", sb_dtor),
    M("#basic_streambuf deleting destructor", "pi", sb_deleting_dtor),
    M("?_Init@" SBUF "IAEXXZ", "p", sb_init0), M("?_Init@" SBUF "IAEXPAPAD0PAH001@Z", "ppppppp", sb_init6),
    M("?_Lock@" SBUF "UAEXXZ", "p", sb_nothing), M("?_Unlock@" SBUF "UAEXXZ", "p", sb_nothing),
    M("?overflow@" SBUF "MAEHH@Z", "pi", sb_eof1), M("?pbackfail@" SBUF "MAEHH@Z", "pi", sb_eof1),
    M("?showmanyc@" SBUF "MAE^XZ", "p", sb_zero), M("?underflow@" SBUF "MAEHXZ", "p", sb_eof0),
    M("?uflow@" SBUF "MAEHXZ", "p", sb_uflow), M("?xsgetn@" SBUF "MAE^PAD^@Z", "ppz", sb_xsgetn),
    M("?xsputn@" SBUF "MAE^PBD^@Z", "ppz", sb_xsputn),
    M("?seekoff@" SBUF "MAE" FPOS "!HH@Z", "ppzii", sb_seekoff),
    M2("?seekpos@" SBUF "MAE" FPOS "V32@H@Z", "ppiiiiiii", sb_seekpos, sb_seekpos),
    M("?setbuf@" SBUF "MAEPAV12@PAD^@Z", "ppz", sb_setbuf), M("?sync@" SBUF "MAEHXZ", "p", sb_zero),
    M("?imbue@" SBUF "MAEXABVlocale@2@@Z", "pp", sb_imbue),
    M("?sputc@" SBUF "QAEHD@Z", "pi", sb_sputc), M("?sgetc@" SBUF "QAEHXZ", "p", sb_sgetc),
    M("?sbumpc@" SBUF "QAEHXZ", "p", sb_sbumpc), M("?snextc@" SBUF "QAEHXZ", "p", sb_snextc),
    M("?sputn@" SBUF "QAE^PBD^@Z", "ppz", sb_sputn), M("?sgetn@" SBUF "QAE^PAD^@Z", "ppz", sb_sgetn),
    /* msvcp100's */
    M("?_Xsgetn_s@" SBUF "MAE^PAD~^@Z", "pppz", sb_xsgetn_s), M("?_Sgetn_s@" SBUF "QAE^PAD~^@Z", "pppz", sb_sgetn_s),
    M("??0_Mutex@std@@QAE@XZ", "p", mtx_nothing), M("??1_Mutex@std@@QAE@XZ", "p", mtx_nothing),
    M("?_Lock@_Mutex@std@@QAEXXZ", "p", mtx_nothing), M("?_Unlock@_Mutex@std@@QAEXXZ", "p", mtx_nothing),
    M("?sputbackc@" SBUF "QAEHD@Z", "pi", sb_sputbackc), M("?sungetc@" SBUF "QAEHXZ", "p", sb_sungetc),
    M("?stossc@" SBUF "QAEXXZ", "p", sb_stossc), M("?in_avail@" SBUF "QAE^XZ", "p", sb_in_avail),
    M("?pubsync@" SBUF "QAEHXZ", "p", sb_pubsync), M("?pubsetbuf@" SBUF "QAEPAV12@PAD^@Z", "ppz", sb_pubsetbuf),
    M("?pubseekoff@" SBUF "QAE" FPOS "!HH@Z", "ppzii", sb_pubseekoff),
    M2("?pubseekpos@" SBUF "QAE" FPOS "V32@H@Z", "ppiiiiiii", sb_pubseekpos4, sb_pubseekpos8),
    M("?getloc@" SBUF "QBE?AVlocale@2@XZ", "pp", sb_getloc),
    M("?pubimbue@" SBUF "QAE?AVlocale@2@ABV32@@Z", "ppp", sb_pubimbue),
    M("?eback@" SBUF "IBEPADXZ", "p", sb_eback), M("?gptr@" SBUF "IBEPADXZ", "p", sb_gptr),
    M("?egptr@" SBUF "IBEPADXZ", "p", sb_egptr), M("?pbase@" SBUF "IBEPADXZ", "p", sb_pbase),
    M("?pptr@" SBUF "IBEPADXZ", "p", sb_pptr), M("?epptr@" SBUF "IBEPADXZ", "p", sb_epptr),
    M("?gbump@" SBUF "IAEXH@Z", "pi", sb_gbump), M("?pbump@" SBUF "IAEXH@Z", "pi", sb_pbump),
    M("?setg@" SBUF "IAEXPAD00@Z", "pppp", sb_setg), M("?setp@" SBUF "IAEXPAD0@Z", "ppp", sb_setp),
    M("?setp@" SBUF "IAEXPAD00@Z", "pppp", sb_setp3),
    M("?_Gnavail@" SBUF "IBE^XZ", "p", sb_gnavail), M("?_Pnavail@" SBUF "IBE^XZ", "p", sb_pnavail),
    M("?_Gninc@" SBUF "IAEPADXZ", "p", sb_gninc), M("?_Gndec@" SBUF "IAEPADXZ", "p", sb_gndec),
    M("?_Gnpreinc@" SBUF "IAEPADXZ", "p", sb_gnpreinc), M("?_Pninc@" SBUF "IAEPADXZ", "p", sb_pninc),
    M("#stdio overflow", "pi", std_overflow), M("#stdio xsputn", "ppz", std_xsputn), M("#stdio sync", "p", std_sync),
    M("#stdio uflow", "p", std_uflow), M("#stdio underflow", "p", std_underflow),
    M("#stdio pbackfail", "pi", std_pbackfail), M("#stdio xsgetn", "ppz", std_xsgetn),
    M("#stream deleting destructor", "pi", keep_dtor),

    /* basic_ostream<char> */
    M("??0" OSTR "QAE@PAV?$basic_streambuf@D" CT "@1@_N@Z", "ppii", os_ctor),
    M("??0" OSTR "QAE@W4_Uninitialized@1@_N@Z", "piii", os_ctor_noinit),
    M("??0" OSTR "QAE@PAV?$basic_streambuf@D" CT "@1@_N1@Z", "ppiii", os_ctor6), /* msvcp60: and whether to init */
    M("??1" OSTR "UAE@XZ", "p", os_dtor), M("??_D" OSTR "QAEXXZ", "p", os_vbdtor),
    M("#basic_ostream deleting destructor", "pi", os_deleting_dtor),
    M("??0_Sentry_base@" OSTR "QAE@AAV12@@Z", "pp", osb_ctor), M("??1_Sentry_base@" OSTR "QAE@XZ", "p", osb_dtor),
    M("??0sentry@" OSTR "QAE@AAV12@@Z", "pp", ose_ctor), M("??1sentry@" OSTR "QAE@XZ", "p", ose_dtor),
    M("??Bsentry@" OSTR "QBE_NXZ", "p", sentry_ok),
    M("?_Osfx@" OSTR "QAEXXZ", "p", os_osfx_m), M("?osfx@" OSTR "QAEXXZ", "p", os_osfx_m),
    M("?opfx@" OSTR "QAE_NXZ", "p", os_opfx),
    M("??6" OSTR "QAE" OSREF "_N@Z", "pi", os_bool), M("??6" OSTR "QAE" OSREF "F@Z", "pi", os_short),
    M("??6" OSTR "QAE" OSREF "G@Z", "pi", os_ushort), M("??6" OSTR "QAE" OSREF "H@Z", "pi", os_int),
    M("??6" OSTR "QAE" OSREF "I@Z", "pi", os_uint), M("??6" OSTR "QAE" OSREF "J@Z", "pi", os_int),
    M("??6" OSTR "QAE" OSREF "K@Z", "pi", os_uint), M("??6" OSTR "QAE" OSREF "_J@Z", "pq", os_ll),
    M("??6" OSTR "QAE" OSREF "_K@Z", "pq", os_ull), M("??6" OSTR "QAE" OSREF "M@Z", "pf", os_float),
    M("??6" OSTR "QAE" OSREF "N@Z", "pd", os_double), M("??6" OSTR "QAE" OSREF "O@Z", "pd", os_double),
    M("??6" OSTR "QAE" OSREF "PBX@Z", "pp", os_ptr), M("??6" OSTR "QAE" OSREF "$$T@Z", "pp", os_ptr),
    M("??6" OSTR "QAE" OSREF "PAV?$basic_streambuf@D" CT "@1@@Z", "pp", os_sbuf),
    M("??6" OSTR "QAE" OSREF "P6A" OSREF "AAV01@@Z@Z", "pp", os_manip),
    M("??6" OSTR "QAE" OSREF "P6AAAVios_base@1@AAV21@@Z@Z", "pp", os_manip_ios),
    M("??6" OSTR "QAE" OSREF "P6AAAV?$basic_ios@D" CT "@1@AAV21@@Z@Z", "pp", os_manip_ios),
    M("?put@" OSTR "QAEAAV12@D@Z", "pi", os_put), M("?write@" OSTR "QAEAAV12@PBD^@Z", "ppz", os_write),
    M("?flush@" OSTR "QAEAAV12@XZ", "p", os_flush_m), M("?tellp@" OSTR "QAE" FPOS "XZ", "pp", os_tellp),
    M("?seekp@" OSTR "QAEAAV12@!H@Z", "pzi", os_seekp),
    F("??$endl@D" CT FREEOS "@Z", "p", f_endl), F("??$ends@D" CT FREEOS "@Z", "p", f_ends),
    F("??$flush@D" CT FREEOS "@Z", "p", f_flush),
    F("?endl@std@@YAAAV?$basic_ostream@D" CT "@1@AAV21@@Z", "p", f_endl),
    F("?ends@std@@YAAAV?$basic_ostream@D" CT "@1@AAV21@@Z", "p", f_ends),
    F("?flush@std@@YAAAV?$basic_ostream@D" CT "@1@AAV21@@Z", "p", f_flush),
    F("??$?6" CT FREEOS "PBD@Z", "pp", f_put_str), F("??$?6D" CT FREEOS "PBD@Z", "pp", f_put_str),
    F("??$?6" CT FREEOS "D@Z", "pi", f_put_char), F("??$?6D" CT FREEOS "D@Z", "pi", f_put_char),
    F("??$?6" CT FREEOS "PBC@Z", "pp", f_put_str), F("??$?6" CT FREEOS "PBE@Z", "pp", f_put_str),
    F("??$?6" CT FREEOS "C@Z", "pi", f_put_char), F("??$?6" CT FREEOS "E@Z", "pi", f_put_char),

    /* basic_istream<char>, basic_iostream<char> */
    M("??0" ISTR "QAE@PAV?$basic_streambuf@D" CT "@1@_N@Z", "ppii", is_ctor),
    M("??0" ISTR "QAE@PAV?$basic_streambuf@D" CT "@1@_N1@Z", "ppiii", is_ctor6), /* msvcp60: and whether not to */
    M("??1" ISTR "UAE@XZ", "p", is_dtor), M("??_D" ISTR "QAEXXZ", "p", os_vbdtor),
    M("#basic_istream deleting destructor", "pi", is_deleting_dtor),
    M("??0" IOST "QAE@PAV?$basic_streambuf@D" CT "@1@@Z", "ppi", iost_ctor),
    M("??1" IOST "UAE@XZ", "p", is_dtor), M("??_D" IOST "QAEXXZ", "p", os_vbdtor),
    M("#basic_iostream deleting destructor", "pi", iost_deleting_dtor),
    M("??0_Sentry_base@" ISTR "QAE@AAV12@@Z", "pp", isb_ctor), M("??1_Sentry_base@" ISTR "QAE@XZ", "p", osb_dtor),
    M("??0sentry@" ISTR "QAE@AAV12@_N@Z", "ppi", ise_ctor), M("??1sentry@" ISTR "QAE@XZ", "p", ise_dtor),
    M("??Bsentry@" ISTR "QBE_NXZ", "p", sentry_ok),
    M("?_Ipfx@" ISTR "QAE_N_N@Z", "pi", is_ipfx), M("?ipfx@" ISTR "QAE_N_N@Z", "pi", is_ipfx),
    M("?isfx@" ISTR "QAEXXZ", "p", is_isfx),
    M("??5" ISTR "QAEAAV01@AA_N@Z", "pp", is_bool), M("??5" ISTR "QAEAAV01@AAF@Z", "pp", is_short),
    M("??5" ISTR "QAEAAV01@AAG@Z", "pp", is_ushort), M("??5" ISTR "QAEAAV01@AAH@Z", "pp", is_int),
    M("??5" ISTR "QAEAAV01@AAI@Z", "pp", is_uint), M("??5" ISTR "QAEAAV01@AAJ@Z", "pp", is_long),
    M("??5" ISTR "QAEAAV01@AAK@Z", "pp", is_ulong), M("??5" ISTR "QAEAAV01@AA_J@Z", "pp", is_ll),
    M("??5" ISTR "QAEAAV01@AA_K@Z", "pp", is_ull), M("??5" ISTR "QAEAAV01@AAM@Z", "pp", is_float),
    M("??5" ISTR "QAEAAV01@AAN@Z", "pp", is_double), M("??5" ISTR "QAEAAV01@AAO@Z", "pp", is_double),
    M("??5" ISTR "QAEAAV01@AAPAX@Z", "pp", is_ptr),
    M("??5" ISTR "QAEAAV01@P6AAAV01@AAV01@@Z@Z", "pp", is_manip),
    M("??5" ISTR "QAEAAV01@P6AAAVios_base@1@AAV21@@Z@Z", "pp", is_manip_ios),
    M("??5" ISTR "QAEAAV01@P6AAAV?$basic_ios@D" CT "@1@AAV21@@Z@Z", "pp", is_manip_ios),
    M("?get@" ISTR "QAEHXZ", "p", is_get), M("?get@" ISTR "QAEAAV12@AAD@Z", "pp", is_get_ch),
    M("?get@" ISTR "QAEAAV12@PAD^@Z", "ppz", is_get_str), M("?get@" ISTR "QAEAAV12@PAD^D@Z", "ppzi", is_get_str_d),
    M("?getline@" ISTR "QAEAAV12@PAD^@Z", "ppz", is_getline),
    M("?getline@" ISTR "QAEAAV12@PAD^D@Z", "ppzi", is_getline_d),
    M("?ignore@" ISTR "QAEAAV12@^H@Z", "pzi", is_ignore), M("?read@" ISTR "QAEAAV12@PAD^@Z", "ppz", is_read),
    M("?readsome@" ISTR "QAE^PAD^@Z", "ppz", is_readsome), M("?peek@" ISTR "QAEHXZ", "p", is_peek),
    M("?putback@" ISTR "QAEAAV12@D@Z", "pi", is_putback), M("?unget@" ISTR "QAEAAV12@XZ", "p", is_unget),
    M("?gcount@" ISTR "QBE^XZ", "p", is_gcount), M("?sync@" ISTR "QAEHXZ", "p", is_sync),
    M("?tellg@" ISTR "QAE" FPOS "XZ", "pp", is_tellg), M("?seekg@" ISTR "QAEAAV12@!H@Z", "pzi", is_seekg),
    F("??$?5D" CT FREEIS "AAD@Z", "pp", f_get_char), F("??$?5D" CT FREEIS "PAD@Z", "pp", f_get_word),
    F("??$?5" CT FREEIS "AAD@Z", "pp", f_get_char), F("??$?5" CT FREEIS "PAD@Z", "pp", f_get_word),
    F("??$ws@D" CT FREEIS "@Z", "p", f_ws), F("?ws@std@@YAAAV?$basic_istream@D" CT "@1@AAV21@@Z", "p", f_ws),

    /* locale, its id, facet, _Locimp */
    F("?_Init@locale@std@@CAPAV_Locimp@12@_N@Z", "i", lo_init), F("?_Init@locale@std@@CAPAV_Locimp@12@XZ", "", lo_init),
    F("?_Getgloballocale@locale@std@@CAPAV_Locimp@12@XZ", "", lo_getgloballocale),
    F("?_Getgloballocale@locale@std@@SAPAV_Locimp@12@XZ", "", lo_getgloballocale),
    F("?_Setgloballocale@locale@std@@CAXPAX@Z", "p", lo_setgloballocale),
    F("?classic@locale@std@@SAABV12@XZ", "", lo_classic), F("?global@locale@std@@SA?AV12@ABV12@@Z", "pp", lo_global),
    F("?empty@locale@std@@SA?AV12@XZ", "p", lo_empty),
    M("??0locale@std@@QAE@XZ", "p", lo_ctor), M("??0locale@std@@QAE@ABV01@@Z", "pp", lo_copy),
    M("??0locale@std@@QAE@PBDH@Z", "ppi", lo_ctor_name), M("??1locale@std@@QAE@XZ", "p", lo_dtor),
    M("??4locale@std@@QAEAAV01@ABV01@@Z", "pp", lo_assign), M("??8locale@std@@QBE_NABV01@@Z", "pp", lo_eq),
    M("??9locale@std@@QBE_NABV01@@Z", "pp", lo_ne), M("?name@locale@std@@QBE" STR "XZ", "pp", lo_name),
    M("?_Getfacet@locale@std@@QBEPBVfacet@12@~_N@Z", "ppi", lo_getfacet), /* msvcp60 */
    M("?_Getfacet@locale@std@@QBEPBVfacet@12@~@Z", "pp", lo_getfacet), M("??Bid@locale@std@@QAE~XZ", "p", id_value),
    M("?_Incref@facet@locale@std@@UAEXXZ", "p", fa_incref),
    M("?_Decref@facet@locale@std@@UAEPAV_Facet_base@3@XZ", "p", fa_decref),
    M("?_Incref@facet@locale@std@@QAEXXZ", "p", fa_incref), M("?_Decref@facet@locale@std@@QAEPAV123@XZ", "p", fa_decref),
    M("?_Register@facet@locale@std@@QAEXXZ", "p", fa_register),
    M("??0facet@locale@std@@IAE@~@Z", "pp", fa_ctor), M("??1facet@locale@std@@MAE@XZ", "p", fa_dtor),
    M("#facet deleting destructor", "pi", fa_deleting_dtor),
    F("?_Getcat@facet@locale@std@@SA~PAPBV123@PBV23@@Z", "pp", fa_getcat),
    F("?_Getcat@facet@locale@std@@SA~PAPBV123@@Z", "p", fa_getcat), /* msvcp71, msvcp80 */
    F("?_Facet_Register@std@@YAXPAV_Facet_base@1@@Z", "p", fa_register),
    F("?_Facet_Register@std@@YAXPAVfacet@locale@1@@Z", "p", fa_register),
    F("?_New_Locimp@_Locimp@locale@std@@CAPAV123@ABV123@@Z", "p", li_new),
    F("?_Locimp_Addfac@_Locimp@locale@std@@CAXPAV123@PAVfacet@23@~@Z", "ppp", li_addfac),
    M("?_Addfac@_Locimp@locale@std@@AAEXPAVfacet@23@~@Z", "ppp", li_addfac_m),

    /* ctype<char> */
    F("?_Getcat@?$ctype@D@std@@SA~PAPBVfacet@locale@2@PBV42@@Z", "pp", ct_getcat),
    F("?_Getcat@?$ctype@D@std@@SA~PAPBVfacet@locale@2@@Z", "p", ct_getcat), /* msvcp71, msvcp80 */
    M("??0?$ctype@D@std@@QAE@PBF_N~@Z", "pppp", ct_ctor), M("??1?$ctype@D@std@@MAE@XZ", "p", fa_dtor),
    M("?is@?$ctype@D@std@@QBE_NFD@Z", "pii", ct_is), M("?table@?$ctype@D@std@@IBEPBFXZ", "p", ct_table),
    M("?table@?$ctype@D@std@@QBEPBFXZ", "p", ct_table), F("?classic_table@?$ctype@D@std@@SAPBFXZ", "", ct_classic_table),
    M("?tolower@?$ctype@D@std@@QBEDD@Z", "pi", ctv_tolower), M("?toupper@?$ctype@D@std@@QBEDD@Z", "pi", ctv_toupper),
    M("?tolower@?$ctype@D@std@@QBEPBDPADPBD@Z", "ppp", ctv_tolower_r),
    M("?toupper@?$ctype@D@std@@QBEPBDPADPBD@Z", "ppp", ctv_toupper_r),
    M("?widen@?$ctype@D@std@@QBEDD@Z", "pi", ctv_widen), M("?narrow@?$ctype@D@std@@QBEDDD@Z", "pii", ctv_narrow),
    M("?do_tolower@?$ctype@D@std@@MBEDD@Z", "pi", ct_tolower),
    M("?do_tolower@?$ctype@D@std@@MBEPBDPADPBD@Z", "ppp", ct_tolower_r),
    M("?do_toupper@?$ctype@D@std@@MBEDD@Z", "pi", ct_toupper),
    M("?do_toupper@?$ctype@D@std@@MBEPBDPADPBD@Z", "ppp", ct_toupper_r),
    M("?do_widen@?$ctype@D@std@@MBEDD@Z", "pi", ctf_widen),
    M("?do_widen@?$ctype@D@std@@MBEPBDPBD0PAD@Z", "pppp", ct_widen_r),
    M("?do_narrow@?$ctype@D@std@@MBEDDD@Z", "pii", ct_narrow),
    M("?do_narrow@?$ctype@D@std@@MBEPBDPBD0DPAD@Z", "ppppp", ct_narrow_r),

    /* numpunct<char> */
    F("?_Getcat@?$numpunct@D@std@@SA~PAPBVfacet@locale@2@PBV42@@Z", "pp", np_getcat),
    F("?_Getcat@?$numpunct@D@std@@SA~PAPBVfacet@locale@2@@Z", "p", np_getcat), /* msvcp71, msvcp80 */
    M("?decimal_point@?$numpunct@D@std@@QBEDXZ", "p", npv_dp), M("?thousands_sep@?$numpunct@D@std@@QBEDXZ", "p", npv_ksep),
    M("?grouping@?$numpunct@D@std@@QBE" STR "XZ", "pp", npv_grouping),
    M("?falsename@?$numpunct@D@std@@QBE" STR "XZ", "pp", npv_falsename),
    M("?truename@?$numpunct@D@std@@QBE" STR "XZ", "pp", npv_truename),
    M("?do_decimal_point@?$numpunct@D@std@@MBEDXZ", "p", np_dp),
    M("?do_thousands_sep@?$numpunct@D@std@@MBEDXZ", "p", np_ksep),
    M("?do_grouping@?$numpunct@D@std@@MBE" STR "XZ", "pp", np_grouping),
    M("?do_falsename@?$numpunct@D@std@@MBE" STR "XZ", "pp", np_falsename),
    M("?do_truename@?$numpunct@D@std@@MBE" STR "XZ", "pp", np_truename),
    M("??1?$numpunct@D@std@@MAE@XZ", "p", fa_dtor),

    /* codecvt<char, char, _Mbstatet> */
    F("?_Getcat@?$codecvt@DD*@std@@SA~PAPBVfacet@locale@2@PBV42@@Z", "pp", cv_getcat),
    F("?_Getcat@?$codecvt@DD*@std@@SA~PAPBVfacet@locale@2@@Z", "p", cv_getcat), /* msvcp71, msvcp80 */
    M("?always_noconv@codecvt_base@std@@QBE_NXZ", "p", cvv_noconv),
    M("?max_length@codecvt_base@std@@QBEHXZ", "p", cvv_max_length),
    M("?encoding@codecvt_base@std@@QBEHXZ", "p", cvv_encoding),
    M("?do_always_noconv@codecvt_base@std@@MBE_NXZ", "p", cv_false),
    M("?do_max_length@codecvt_base@std@@MBEHXZ", "p", cv_one), M("?do_encoding@codecvt_base@std@@MBEHXZ", "p", cv_one),
    M("?do_always_noconv@?$codecvt@DD*@std@@MBE_NXZ", "p", cv_true),
    M("?do_max_length@?$codecvt@DD*@std@@MBEHXZ", "p", cv_one),
    M("?do_encoding@?$codecvt@DD*@std@@MBEHXZ", "p", cv_one),
    M("#codecvt do_in", "pppppppp", cv_inout), M("#codecvt do_out", "pppppppp", cv_inout),
    M("#codecvt do_unshift", "ppppp", cv_unshift), M("#codecvt do_length", "ppppp", cv_length),

    /* num_put<char>, num_get<char> */
    F("?_Getcat@" NPUT_C "SA~PAPBVfacet@locale@2@PBV42@@Z", "pp", nput_getcat),
    F("?_Getcat@" NPUT_C "SA~PAPBVfacet@locale@2@@Z", "p", nput_getcat), /* msvcp71, msvcp80 */
    F("?_Getcat@" NGET_C "SA~PAPBVfacet@locale@2@PBV42@@Z", "pp", nget_getcat),
    F("?_Getcat@" NGET_C "SA~PAPBVfacet@locale@2@@Z", "p", nget_getcat), /* msvcp71, msvcp80 */
    M2("?put@" NPUT_C "QBE" OSBI "_N@Z", "ppippii", npv4_bool, npv8_bool),
    M2("?put@" NPUT_C "QBE" OSBI "J@Z", "ppippii", npv4_long, npv8_long),
    M2("?put@" NPUT_C "QBE" OSBI "K@Z", "ppippii", npv4_ulong, npv8_ulong),
    M2("?put@" NPUT_C "QBE" OSBI "_J@Z", "ppippiq", npv4_ll, npv8_ll),
    M2("?put@" NPUT_C "QBE" OSBI "_K@Z", "ppippiq", npv4_ull, npv8_ull),
    M2("?put@" NPUT_C "QBE" OSBI "N@Z", "ppippid", npv4_double, npv8_double),
    M2("?put@" NPUT_C "QBE" OSBI "O@Z", "ppippid", npv4_double, npv8_double),
    M2("?put@" NPUT_C "QBE" OSBI "PBX@Z", "ppippip", npv4_ptr, npv8_ptr),
    M2("?do_put@" NPUT_C "MBE" OSBI "_N@Z", "ppippii", np4_bool, np8_bool),
    M2("?do_put@" NPUT_C "MBE" OSBI "J@Z", "ppippii", np4_long, np8_long),
    M2("?do_put@" NPUT_C "MBE" OSBI "K@Z", "ppippii", np4_ulong, np8_ulong),
    M2("?do_put@" NPUT_C "MBE" OSBI "_J@Z", "ppippiq", np4_ll, np8_ll),
    M2("?do_put@" NPUT_C "MBE" OSBI "_K@Z", "ppippiq", np4_ull, np8_ull),
    M2("?do_put@" NPUT_C "MBE" OSBI "N@Z", "ppippid", np4_double, np8_double),
    M2("?do_put@" NPUT_C "MBE" OSBI "O@Z", "ppippid", np4_double, np8_double),
    M2("?do_put@" NPUT_C "MBE" OSBI "PBX@Z", "ppippip", np4_ptr, np8_ptr),
    M2("?do_get@" NGET_C "MBE" ISBI "AA_N@Z", "ppppppppp", ng4_bool, ng8_bool),
    M2("?do_get@" NGET_C "MBE" ISBI "AAG@Z", "ppppppppp", ng4_ushort, ng8_ushort),
    M2("?do_get@" NGET_C "MBE" ISBI "AAI@Z", "ppppppppp", ng4_uint, ng8_uint),
    M2("?do_get@" NGET_C "MBE" ISBI "AAJ@Z", "ppppppppp", ng4_long, ng8_long),
    M2("?do_get@" NGET_C "MBE" ISBI "AAK@Z", "ppppppppp", ng4_ulong, ng8_ulong),
    M2("?do_get@" NGET_C "MBE" ISBI "AA_J@Z", "ppppppppp", ng4_ll, ng8_ll),
    M2("?do_get@" NGET_C "MBE" ISBI "AA_K@Z", "ppppppppp", ng4_ull, ng8_ull),
    M2("?do_get@" NGET_C "MBE" ISBI "AAM@Z", "ppppppppp", ng4_float, ng8_float),
    M2("?do_get@" NGET_C "MBE" ISBI "AAN@Z", "ppppppppp", ng4_double, ng8_double),
    M2("?do_get@" NGET_C "MBE" ISBI "AAO@Z", "ppppppppp", ng4_ldouble, ng8_ldouble),
    M2("?do_get@" NGET_C "MBE" ISBI "AAPAX@Z", "ppppppppp", ng4_ptr, ng8_ptr),


    /* msvcp71 to 90's basic_stringbuf<char> */
    M("??0" SSBUF "QAE@H@Z", "pi", ssb_ctor), M("??0" SSBUF "QAE@" STRARG1 "H@Z", "ppi", ssb_ctor_str),
    M("??1" SSBUF "UAE@XZ", "p", ssb_dtor), M("#basic_stringbuf deleting destructor", "pi", ssb_deleting_dtor),
    M("?str@" SSBUF "QBE" STR "XZ", "pp", ssb_str), M("?str@" SSBUF "QAEX" STRARG2 "@Z", "pp", ssb_str_set),
    M("?overflow@" SSBUF "MAEHH@Z", "pi", ssb_overflow), M("?pbackfail@" SSBUF "MAEHH@Z", "pi", ssb_pbackfail),
    M("?underflow@" SSBUF "MAEHXZ", "p", ssb_underflow),
    M("?seekoff@" SSBUF "MAE" FPOS "!HH@Z", "ppzii", ssb_seekoff),
    M2("?seekpos@" SSBUF "MAE" FPOS "V32@H@Z", "ppiiiiiii", ssb_seekpos4, ssb_seekpos8),
    M("?_Init@" SSBUF "IAEXPBD~H@Z", "pppi", ssb_init), M("?_Getstate@" SSBUF "IAEHH@Z", "pi", ssb_getstate),
    M("?_Tidy@" SSBUF "IAEXXZ", "p", ssb_tidy), D("??_7" SSBUF "6B@", D_VT_BUF),
    /* basic_istringstream, basic_ostringstream, basic_stringstream */
    SSTREAM_NAMES(C3_("basic_istringstream"), iss, K_ISS),
    SSTREAM_NAMES(C3_("basic_ostringstream"), oss, K_OSS),
    SSTREAM_NAMES(C3_("basic_stringstream"), sss, K_SS),
    D("??_8" C3_("basic_stringstream") "7B?$basic_istream@D" CT "@1@@", D_VBT_K + 2 * K_SS),
    D("??_8" C3_("basic_stringstream") "7B?$basic_ostream@D" CT "@1@@", D_VBT_K + 2 * K_SS + 1),
    /* basic_filebuf<char> */
    M("??0" FBUF "QAE@PAU_iobuf@@@Z", "pp", fb_ctor), M("??1" FBUF "UAE@XZ", "p", fb_dtor),
    M("#basic_filebuf deleting destructor", "pi", fb_deleting_dtor),
    M("?is_open@" FBUF "QBE_NXZ", "p", fb_is_open), M("?close@" FBUF "QAEPAV12@XZ", "p", fb_close),
    M("?open@" FBUF "QAEPAV12@PBDH@Z", "ppi", fb_open), /* msvcp60 */
    M("?open@" FBUF "QAEPAV12@PBDHH@Z", "ppii", fb_open), M("?open@" FBUF "QAEPAV12@PB_WHH@Z", "ppii", fb_wopen),
    M("?open@" FBUF "QAEPAV12@PBGHH@Z", "ppii", fb_wopen),
    M("?_Lock@" FBUF "MAEXXZ", "p", sb_nothing), M("?_Unlock@" FBUF "MAEXXZ", "p", sb_nothing),
    M("?_Lock@" FBUF "UAEXXZ", "p", sb_nothing), M("?_Unlock@" FBUF "UAEXXZ", "p", sb_nothing),
    M("?overflow@" FBUF "MAEHH@Z", "pi", fb_overflow), M("?pbackfail@" FBUF "MAEHH@Z", "pi", fb_pbackfail),
    M("?underflow@" FBUF "MAEHXZ", "p", fb_underflow), M("?uflow@" FBUF "MAEHXZ", "p", fb_uflow),
    M("?seekoff@" FBUF "MAE" FPOS "!HH@Z", "ppzii", fb_seekoff),
    M2("?seekpos@" FBUF "MAE" FPOS "V32@H@Z", "ppiiiiiii", fb_seekpos4, fb_seekpos8),
    M("?setbuf@" FBUF "MAEPAV?$basic_streambuf@D" CT "@2@PAD^@Z", "ppz", fb_setbuf),
    M("?sync@" FBUF "MAEHXZ", "p", fb_sync), M("?imbue@" FBUF "MAEXABVlocale@2@@Z", "pp", fb_imbue),
    M("?_Init@" FBUF "IAEXPAU_iobuf@@W4_Initfl@12@@Z", "ppi", fb_init),
    M("?_Initcvt@" FBUF "IAEXPAV?$codecvt@DD*@2@@Z", "pp", fb_initcvt), M("?_Endwrite@" FBUF "IAE_NXZ", "p", fb_endwrite),
    D("??_7" FBUF "6B@", D_VT_BUF + 1),
    /* basic_ifstream, basic_ofstream, basic_fstream */
    FSTREAM_NAMES(C_("basic_ifstream"), ifs, K_IFS),
    FSTREAM_NAMES(C_("basic_ofstream"), ofs, K_OFS),
    FSTREAM_NAMES(C_("basic_fstream"), fst, K_FS),
    D("??_8" C_("basic_fstream") "7B?$basic_istream@D" CT "@1@@", D_VBT_K + 2 * K_FS),
    D("??_8" C_("basic_fstream") "7B?$basic_ostream@D" CT "@1@@", D_VBT_K + 2 * K_FS + 1),

    /* _Fiopen */
    F("?_Fiopen@std@@YAPAU_iobuf@@PBDHH@Z", "pii", f_fiopen), F("?_Fiopen@std@@YAPAU_iobuf@@PB_WHH@Z", "pii", f_wfiopen),
    F("?_Fiopen@std@@YAPAU_iobuf@@PBGHH@Z", "pii", f_wfiopen),
    F("?_Fiopen@std@@YAPAU_iobuf@@PBDH@Z", "pi", f_fiopen), /* msvcp60, msvcp71: no protection */
};
#define NENTRIES ((int)(sizeof table / sizeof *table))

/* The x64 form of an x86 name: in the type after the name (its first "@@"
 * that is not part of a longer run), a member function's E (__thiscall)
 * becomes E for the 64-bit this and A (__cdecl); each pointer and
 * reference (P, A, Q before its A or B) takes an E; a pointer variable
 * takes one more before its own A; ~ is size_t. */
static void to64(const char *s, char *o, size_t cap)
{
    size_t n = 0, len = strlen(s), t = len;
    for (size_t i = 1; i + 2 < len; i++)
        if (s[i] == '@' && s[i + 1] == '@' && s[i - 1] != '@' && s[i + 2] != '@') {
            t = i + 2;
            break;
        }
#define OUT(c) (n + 1 < cap ? (void)(o[n++] = (c)) : (void)0)
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '~') {
            OUT('_'), OUT('K');
            continue;
        }
        if (i < t || s[0] == '#') {
            OUT(c);
            continue;
        }
        if (i == t && strchr("SKCY", c)) {              /* static or free: its calling convention as it is */
            OUT(c), OUT(s[i + 1]);
            i++;
            continue;
        }
        if (i == t && (s[i + 1] == 'A' || s[i + 1] == 'B') && s[i + 2] == 'E') {   /* a member */
            OUT(c), OUT('E'), OUT(s[i + 1]), OUT('A');
            i += 2;
            continue;
        }
        if (c == 'P' && s[i + 1] == '6') {              /* a function pointer: P6A, no E */
            OUT('P'), OUT('6'), OUT(s[i + 2]);
            i += 2;
            continue;
        }
        OUT(c);
        if ((c == 'P' || c == 'A' || c == 'Q') && (s[i + 1] == 'A' || s[i + 1] == 'B')) OUT('E');
    }
    if (s[0] != '#' && t < len && s[t] == '3' && s[t + 1] == 'P' && n && o[n - 1] == 'A') o[n - 1] = 'E', OUT('A');
    o[n] = 0;
#undef OUT
}

/* A name as the DLL of version v spells it: ^ is streamsize, ! streamoff
 * (msvcp60 to 90 on x86: int and long, else __int64), * the state type
 * of fpos and codecvt (msvcp60 and 71: int, else _Mbstatet); msvcp60's
 * seekdir, which follows each streamoff as an int (H) in the list, is the
 * enum ios_base::seekdir */
static void expand(const char *s, char *o, size_t cap, int v)
{
    size_t n = 0;
    int old = ps == 4 && v && v < 100;
    for (; *s && n + 32 < cap; s++) {
        if (*s == '!' && v == 60 && s[1] == 'H') {
            const char *r = "JW4seekdir@ios_base@2@";
            while (*r) o[n++] = *r++;
            s++;
            continue;
        }
        const char *r = *s == '^' ? (old ? "H" : "_J") : *s == '!' ? (old ? "J" : "_J") :
                        *s == '*' ? (v == 71 || v == 60 ? "H" : "U_Mbstatet@@") : NULL;
        if (!r) o[n++] = *s;
        else while (*r) o[n++] = *r++;
    }
    o[n] = 0;
}

static int find(const char *name, int v)
{
    char buf[512], e[512];
    for (int i = 0; i < NENTRIES; i++) {
        const char *s = table[i].name;
        if (s[0] == '#') continue;
        expand(s, e, sizeof e, v);
        s = e;
        if (ps == 8) {
            to64(s, buf, sizeof buf);
            if (!strcmp(buf, name)) return i;
            continue;
        }
        const char *a = s, *b = name;
        for (; *a && *b; a++, b++)
            if (*a != *b && !(*a == '~' && *b == 'I')) break;
        if (!*a && !*b) return i;
    }
    return -1;
}

static int find_hash(const char *name, int v);

/* the 32-bit entry of each member function (made once) */
static uint32_t *ent32;
static void *fn_for(int i) { return ps == 8 && table[i].fn64 ? table[i].fn64 : table[i].fn; }
/* a 32-bit signature with z (a streamsize or streamoff) as the version has it */
static const char *sig32(const char *sig)
{
    if (!sig || !strchr(sig, 'z')) return sig;
    static const char *made[64][2];
    static int nmade;
    for (int i = 0; i < nmade; i++)
        if (made[i][0] == sig) return made[i][1];
    char *s = strdup(sig);
    if (!s) w64_die("C++ 라이브러리에 쓸 메모리가 없습니다", "no memory for the C++ library");
    for (char *p = s; *p; p++)
        if (*p == 'z') *p = o32 ? 'i' : 'q';
    if (nmade < 64) made[nmade][0] = sig, made[nmade++][1] = s;
    return s;
}
static u64 entry_of(int i)
{
    if (ps == 8) return (u64)(uintptr_t)w64_cxx_guard(fn_for(i));
    if (!ent32[i]) ent32[i] = msvcp32_entry(table[i].name, sig32(table[i].sig), table[i].fn);
    return ent32[i];
}
static int by_fn(void *fn)
{
    for (int i = 0; i < NENTRIES; i++)
        if (table[i].fn == fn && table[i].kind == K_MEMBER) return i;
    return -1;
}

/* a vtable of entries (by their functions), with a slot before it for the RTTI locator */
static u64 make_vt(void *const *fns, int n)
{
    u64 v = alloc((size_t)((n + 1) * ps)) + (u64)ps;
    for (int i = 0; i < n; i++) {
        int e = by_fn(fns[i]);
        if (e < 0) w64_die("C++ 라이브러리의 표가 틀렸습니다", "msvcpio: a vtable entry with no table entry");
        putp(v + (u64)i * (u64)ps, entry_of(e));
    }
    return v;
}

/* basic_streambuf's vtable from its NSBV functions, with msvcp100's _Xsgetn_s and without
 * msvcp60's _Lock and _Unlock */
static u64 make_sbvt(void *const *fns)
{
    void *v[NSBV + 1];
    for (int i = 0, k = 0; i < NSBV; i++) {
        if (nlk && (i == V_LOCK || i == V_UNLOCK)) continue;
        v[k++] = fns[i];
        if (i == V_XSGETN && sbx) v[k++] = (void *)sb_xsgetn_s;
    }
    return make_vt(v, NSBV + sbx - nlk);
}

/* a facet's vtable from msvcp140's order (the destructor, _Incref, _Decref,
 * its own): msvcp100's has no _Incref and _Decref */
static u64 make_fvt(void *const *fns, int n)
{
    if (!fsh) return make_vt(fns, n);
    void *v[16];
    v[0] = fns[0];
    for (int i = 3; i < n; i++) v[i - 2] = fns[i];
    return make_vt(v, n - 2);
}

/* the classic table of ctype<char>: the C runtime's character classes */
static void make_ctype_table(void)
{
    ctype_table = alloc(257 * 2) + 2;
    for (int c = 0; c < 256; c++) {
        int m = 0;
        if (c < 0x20 || c == 0x7f) m |= 0x20;
        if ((c >= 9 && c <= 13) || c == ' ') m |= 0x08;
        if (c == ' ' || c == '\t') m |= 0x40;
        if (c >= '0' && c <= '9') m |= 0x04 | 0x80;
        if (c >= 'A' && c <= 'Z') m |= 0x01 | 0x100;
        if (c >= 'a' && c <= 'z') m |= 0x02 | 0x100;
        if ((c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) m |= 0x80;
        if (c > 0x20 && c < 0x7f && !(m & (0x04 | 0x103))) m |= 0x10;
        *(int16_t *)AT(ctype_table + 2 * (u64)c) = (int16_t)m;
    }
}

static u64 make_facet(int id, u64 vtab, size_t size)
{
    u64 f = alloc(size);
    putp(f, vtab);
    put32(f + FAC_REFS, 0x40000000);                    /* never let go */
    facets[id] = f;
    return f;
}

static void build(void)
{
    built = 1;
    if (!ver) ver = 140;
    ent32 = calloc(NENTRIES, sizeof *ent32);
    if (!ent32) w64_die("C++ 라이브러리에 쓸 메모리가 없습니다", "no memory for the C++ library");
    /* the vtables */
    void *v_ios[] = { ib_deleting_dtor };
    void *v_sb[NSBV] = { sb_deleting_dtor, sb_nothing, sb_nothing, sb_eof1, sb_eof1, sb_zero, sb_eof0,
                         sb_uflow, sb_xsgetn, sb_xsputn, sb_seekoff, sb_seekpos, sb_setbuf, sb_zero, sb_imbue };
    vt[VT_IOS] = make_vt(v_ios, 1);
    vt[VT_BIOS] = make_vt(v_ios, 1);
    vt[VT_SB] = make_sbvt(v_sb);
    v_sb[V_DTOR] = keep_dtor;
    v_sb[V_OVERFLOW] = std_overflow, v_sb[V_PBACKFAIL] = std_pbackfail, v_sb[V_UNDERFLOW] = std_underflow;
    v_sb[V_UFLOW] = std_uflow, v_sb[V_XSGETN] = std_xsgetn, v_sb[V_XSPUTN] = std_xsputn, v_sb[V_SYNC] = std_sync;
    vt[VT_STDBUF] = make_sbvt(v_sb);
    void *v_os[] = { os_deleting_dtor }, *v_is[] = { is_deleting_dtor }, *v_iost[] = { iost_deleting_dtor };
    vt[VT_OS] = make_vt(v_os, 1);
    vt[VT_IS] = make_vt(v_is, 1);
    vt[VT_IOSTREAM] = make_vt(v_iost, 1);
    /* msvcp71 to 90's basic_stringbuf and basic_filebuf, and each stream's basic_ios */
    void *v_ssb[NSBV] = { ssb_deleting_dtor, sb_nothing, sb_nothing, ssb_overflow, ssb_pbackfail, sb_zero,
                          ssb_underflow, sb_uflow, sb_xsgetn, sb_xsputn, ssb_seekoff, ssb_seekpos4, sb_setbuf, sb_zero,
                          sb_imbue };
    void *v_fb[NSBV] = { fb_deleting_dtor, sb_nothing, sb_nothing, fb_overflow, fb_pbackfail, sb_zero, fb_underflow,
                         fb_uflow, sb_xsgetn, sb_xsputn, fb_seekoff, fb_seekpos4, fb_setbuf, fb_sync, fb_imbue };
    vt[VT_SSB] = make_sbvt(v_ssb);
    vt[VT_FB] = make_sbvt(v_fb);
    void *v_st[NKS] = { iss_deleting_dtor, oss_deleting_dtor, sss_deleting_dtor, ifs_deleting_dtor,
                        ofs_deleting_dtor, fst_deleting_dtor };
    for (int k = 0; k < NKS; k++) {
        vt[VT_ISS + k] = make_vt(v_st + k, 1);
        for (int j = 0; j < 1 + (k % 3 == 2); j++) {
            vbt_k[k][j] = alloc(8);
            put32(vbt_k[k][j] + 4, (int32_t)(st_vbase(k) - (j ? (u64)IOS_OS : 0)));
        }
    }
    void *v_fac[] = { fa_deleting_dtor, fa_incref, fa_decref };
    vt[VT_FACET] = make_fvt(v_fac, 3);
    vt[VT_LOCIMP] = make_fvt(v_fac, 3);
    void *v_ct[] = { fa_deleting_dtor, fa_incref, fa_decref, ct_tolower_r, ct_tolower, ct_toupper_r, ct_toupper,
                     ct_widen_r, ctf_widen, ct_narrow_r, ct_narrow };
    vt[VT_CTYPE] = make_fvt(v_ct, ver == 60 ? 7 : 11);              /* msvcp60: no do_widen, do_narrow */
    void *v_np[] = { fa_deleting_dtor, fa_incref, fa_decref, np_dp, np_ksep, np_grouping, np_falsename, np_truename };
    vt[VT_NUMPUNCT] = make_fvt(v_np, 8);
    void *v_cv[] = { fa_deleting_dtor, fa_incref, fa_decref, cv_true, cv_one, cv_one, cv_inout, cv_inout, cv_unshift,
                     cv_length };
    vt[VT_CODECVT] = make_fvt(v_cv, 10);
    void *v_nput[] = { fa_deleting_dtor, fa_incref, fa_decref, np4_ptr, np4_double, np4_double, np4_ull, np4_ll,
                       np4_ulong, np4_long, np4_bool };
    void *v_nput6[] = { fa_deleting_dtor, fa_incref, fa_decref, np4_ptr, np4_double, np4_double, np4_ulong, np4_long,
                        np4_bool };
    void *v_nget6[] = { fa_deleting_dtor, fa_incref, fa_decref, ng4_ptr, ng4_ldouble, ng4_double, ng4_float,
                        ng4_ulong, ng4_long, ng4_uint, ng4_ushort, ng4_bool };
    vt[VT_NUMPUT] = ver == 60 ? make_fvt(v_nput6, 9) : make_fvt(v_nput, 11);
    void *v_nget[] = { fa_deleting_dtor, fa_incref, fa_decref, ng4_ptr, ng4_ldouble, ng4_double, ng4_float,
                       ng4_ull, ng4_ll, ng4_ulong, ng4_long, ng4_uint, ng4_ushort, ng4_bool };
    vt[VT_NUMGET] = ver == 60 ? make_fvt(v_nget6, 12) : make_fvt(v_nget, 14);
    /* the vbtables: the offset of the virtual base from the vbptr */
    u64 vb = alloc(32);
    vbt_os = vb, vbt_is = vb + 8, vbt_iosi = vb + 16, vbt_ioso = vb + 24;
    put32(vbt_os + 4, OSB), put32(vbt_is + 4, ISB), put32(vbt_iosi + 4, IOSB), put32(vbt_ioso + 4, IOSB - IOS_OS);
    /* the locale and its facets */
    make_ctype_table();
    u64 ct = make_facet(ID_CTYPE, vt[VT_CTYPE], (size_t)(6 * ps));
    putp(ct + CT_TABLE, ctype_table);
    u64 np = make_facet(ID_NUMPUNCT, vt[VT_NUMPUNCT], (size_t)(6 * ps));
    putp(np + NP_GROUPING, keep_str(""));
    *AT(np + NP_DP) = '.';
    *AT(np + NP_KSEP) = ',';
    putp(np + NP_FALSE, keep_str("false"));
    putp(np + NP_TRUE, keep_str("true"));
    make_facet(ID_CODECVT, vt[VT_CODECVT], (size_t)(2 * ps + 48));
    make_facet(ID_NUMPUT, vt[VT_NUMPUT], (size_t)(2 * ps));
    make_facet(ID_NUMGET, vt[VT_NUMGET], (size_t)(2 * ps));
    classic_imp = new_imp(0);
    put32(classic_imp + FAC_REFS, 0x40000000);
    for (int i = 1; i < NIDS; i++) putp(getp(classic_imp + LI_VEC) + (u64)i * (u64)ps, facets[i]);
    putp(classic_imp + LI_NAME, keep_str("C"));
    global_imp = classic_imp;
    classic_loc = alloc((size_t)ps);
    putp(classic_loc, classic_imp);
    for (int i = 1; i < NIDS; i++) {
        id_obj[i] = alloc((size_t)ps);
        putp(id_obj[i], (u64)i);
    }
    id_cnt = alloc(4);
    put32(id_cnt, NIDS - 1);
    init_cnt = alloc(4);
    ios_index = alloc(4);
    /* the standard streams */
    for (int i = 0; i < 3; i++) stdbuf[i] = make_stdbuf(i);
    std_out = make_ostream(stdbuf[1], 0, 0);
    std_err = make_ostream(stdbuf[2], std_out, F_UNITBUF);
    std_log = make_ostream(stdbuf[2], std_out, 0);
    std_in = alloc((size_t)IS_SIZE);
    putp(std_in, vbt_is);
    putp(std_in + ISB, vt[VT_IS]);
    bios_init(std_in + ISB, stdbuf[0], 1);
    putp(std_in + ISB + BIOS_TIE, std_out);
    u64 objs[4] = { std_out, std_err, std_log, std_in };
    for (int i = 0; i < 4; i++) {
        ptr_cell[i] = alloc((size_t)ps);
        putp(ptr_cell[i], objs[i]);
    }
}

static int own_facet(u64 f)
{
    u64 v = getp(f);
    for (int i = VT_FACET; i < NVT; i++)
        if (v == vt[i]) return 1;
    return 0;
}

static u64 data_of(int d)
{
    make_objects();
    switch (d) {
    case D_COUT: return std_out;
    case D_CERR: return std_err;
    case D_CLOG: return std_log;
    case D_CIN: return std_in;
    case D_PCOUT: case D_PCERR: case D_PCLOG: case D_PCIN: return ptr_cell[d - D_PCOUT];
    case D_ID_CT: return id_obj[ID_CTYPE];
    case D_ID_NP: return id_obj[ID_NUMPUNCT];
    case D_ID_CV: return id_obj[ID_CODECVT];
    case D_ID_NPUT: return id_obj[ID_NUMPUT];
    case D_ID_NGET: return id_obj[ID_NUMGET];
    case D_IDCNT: return id_cnt;
    case D_INITCNT: return init_cnt;
    case D_INDEX: return ios_index;
    case D_VT_IOS: return vt[VT_IOS];
    case D_VT_BIOS: return vt[VT_BIOS];
    case D_VT_SB: return vt[VT_SB];
    case D_VT_OS: return vt[VT_OS];
    case D_VT_IS: return vt[VT_IS];
    case D_VT_IOSTREAM: return vt[VT_IOSTREAM];
    case D_VT_CT: return vt[VT_CTYPE];
    case D_VT_NP: return vt[VT_NUMPUNCT];
    case D_VT_CV: return vt[VT_CODECVT];
    case D_VT_NPUT: return vt[VT_NUMPUT];
    case D_VT_NGET: return vt[VT_NUMGET];
    case D_VBT_OS: return vbt_os;
    case D_VBT_IS: return vbt_is;
    default:
        if (d >= D_VBT_K) return vbt_k[(d - D_VBT_K) / 2][(d - D_VBT_K) % 2];
        if (d >= D_VT_BUF) return vt[VT_SSB + d - D_VT_BUF];
    }
    return 0;
}

static int find_hash(const char *name, int v) { return find(name, v); }

/* ---- for the loaders ---- */

int msvcp_version(const char *dll)
{
    char b[64];
    if (!dll) return 0;
    w64_dll_base(dll, b, sizeof b);
    if (strncmp(b, "msvcp", 5) || b[5] < '0' || b[5] > '9') return 0;
    return atoi(b + 5);
}

/* An import of one of this file's names from dll: the first such import
 * chooses the layouts, before any object is made (a later import from a
 * DLL of other layouts gets these, with a word on stderr) */
static void choose(const char *dll)
{
    int v = msvcp_version(dll);
    if (!v) return;
    /* the layout families: 110 to 140, 100, 80 and 90, 71, 60 */
    int want = v == 60 || v == 71 || v == 100 ? v : v == 80 || v == 90 ? 90 : 140;
    pthread_mutex_lock(&lock);
    if (!ver && !built) {
        ver = want;
        sbl = ver <= 100 && ver != 60 ? ps : 0;        /* 71 to 100: the lock */
        nlk = ver == 60 ? 2 : 0;                        /* 60: no _Lock and _Unlock */
        sbx = ver == 100 || ver == 90;                  /* 80 to 100: _Xsgetn_s */
        fsh = ver <= 100 ? 2 : 0;
        o32 = ver < 100 && ps == 4;
    } else if (want != (ver ? ver : 140)) {
        static int said;
        if (!said++)
            fprintf(stderr, "winrun: %s의 iostream이 먼저 가져온 msvcp%d의 배치로 갑니다 (한 프로세스에 한 배치)\n",
                    dll, ver ? ver : 140);
    }
    pthread_mutex_unlock(&lock);
}

/* 32 bits (msvcp32.c): a function's signature (the cdecl ones, static members included) */
const char *msvcpio_sig(const char *dll, const char *name, void **fn)
{
    if (name[0] != '?') return NULL;
    ps = 4;
    int i = find_hash(name, msvcp_version(dll));
    if (i < 0) return msvcpstr_sig(msvcp_version(dll), name, fn);   /* msvcp60 to 90's basic_string */
    if (table[i].kind != K_FN) return NULL;
    choose(dll);
    if (fn) *fn = table[i].fn;
    return sig32(table[i].sig);
}

/* 32 bits: a member function's entry or an object's address (make 0: only whether) */
uint32_t msvcpio_native32(const char *dll, const char *name, int make)
{
    if (name[0] != '?') return 0;
    ps = 4;
    int i = find_hash(name, msvcp_version(dll));
    if (i < 0) return msvcpstr_native32(msvcp_version(dll), name, make);
    if (table[i].kind == K_FN) return 0;
    if (!make) return 1;
    choose(dll);
    make_objects();
    pthread_mutex_lock(&lock);
    u64 a = table[i].kind == K_DATA ? data_of(table[i].data) : entry_of(i);
    pthread_mutex_unlock(&lock);
    return (uint32_t)a;
}

/* 64 bits (exports.c): the function or the object */
void *msvcpio_lookup64(const char *dll, const char *name)
{
    if (name[0] != '?' || ps == 4) return NULL;
    ps = 8;
    int i = find_hash(name, msvcp_version(dll));
    if (i < 0) return msvcpstr_lookup64(msvcp_version(dll), name);
    choose(dll);
    if (table[i].kind == K_DATA) return (void *)(uintptr_t)data_of(table[i].data);
    return w64_cxx_guard(fn_for(i));           /* so that it can throw */
}
