/* tcppio: a program on msvcp140's iostreams and locale (tools/petest.c), built twice, as
 * t32cppio.exe for x86 and t64cppio.exe for x64.  Built with clang++ for the MSVC ABI with
 * no C++ library: the classes are declared here by the names, layouts and virtual
 * functions Visual C++ 2015 and later give them, and the parts its headers keep in the
 * program are written here as they write them: a file buffer on the C runtime's FILE
 * (_Fiopen, _get_stream_buffer_pointers), string buffers, the stream classes over them
 * (each with the virtual base basic_ios), use_facet reading the locale's facet table
 * inline, sputc and sgetc working on the buffer pointers inline.  It writes to cout
 * (and, through cout with another buffer, to a string), to a file and to string
 * streams, reads them back and checks the text; it reads a number from cin (petest
 * pipes one in).  Each check prints a line; the last line, "t32cppio: N passed, M
 * failed", is written with std::cout.  With -DMSVCP=100, 90, 80 or 71 the classes take
 * that Visual C++'s layouts and names (t32io100 ...; 71 to 90 for x86 only).
 * SPDX-License-Identifier: MIT */
#define IMP __declspec(dllimport)
#ifndef MSVCP
#define MSVCP 140
#endif
/* the Visual C++ 2003 to 2010 layouts: a lock in basic_streambuf, facets without
 * _Facet_base; and from 2005, _Xsgetn_s */
#define LOCKED (MSVCP <= 100)
#define XSGETN_S (MSVCP >= 80 && MSVCP <= 100)
#if MSVCP <= 100
#define STR_(v) #v
#define STR(v) STR_(v)
#ifdef _M_IX86
#define NAME "t32io" STR(MSVCP)
#else
#define NAME "t64io" STR(MSVCP)
#endif
#elif defined _M_IX86
#define NAME "t32cppio"
#else
#define NAME "t64cppio"
#endif

typedef decltype(sizeof 0) size_t;
#if MSVCP < 100 && defined _M_IX86
/* Visual C++ 2003 to 2008 on x86: streamsize is an int, streamoff a long */
typedef int streamsize;
typedef long streamoff;
#else
typedef long long streamsize;
typedef long long streamoff;
#endif

extern "C" {
IMP void __stdcall ExitProcess(unsigned);
IMP void *__stdcall GetStdHandle(unsigned);
IMP int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
typedef struct _iobuf { void *_Placeholder; } FILE;
IMP int __cdecl fputc(int, FILE *);
IMP int __cdecl fgetc(FILE *);
IMP int __cdecl ungetc(int, FILE *);
IMP int __cdecl fflush(FILE *);
IMP int __cdecl fclose(FILE *);
IMP size_t __cdecl fwrite(const void *, size_t, size_t, FILE *);
IMP int __cdecl _get_stream_buffer_pointers(FILE *, char ***, char ***, int **);
IMP void *__cdecl malloc(size_t);
IMP void *__cdecl realloc(void *, size_t);
IMP void __cdecl free(void *);

/* what the compiler may call for copies and loops */
void *memcpy(void *d, const void *s, size_t n)
{
    char *a = (char *)d;
    const char *b = (const char *)s;
    while (n--) *a++ = *b++;
    return d;
}
void *memset(void *d, int c, size_t n)
{
    char *a = (char *)d;
    while (n--) *a++ = (char)c;
    return d;
}
}

extern "C" int _fltused = 0;
extern "C" void __std_terminate() { ExitProcess(3); }

void *operator new(size_t n) { return malloc(n); }
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

#ifdef _M_IX86
/* type_info's vtable, which type descriptors point to (in a Visual C++ build, the static
 * part of vcruntime.lib); nothing calls through it here */
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.long 0, 0\n.text\n");
#endif

#if MSVCP == 71
typedef int _Mbstatet;                  /* Visual C++ 2003: mbstate_t is an int */
#else
struct _Mbstatet { unsigned long _Wchar; unsigned short _Byte, _State; };
#endif

/* ---- <xstring>, <iosfwd>, <xlocale>, <xiosbase>, <streambuf>, <ios>, <ostream>, <istream> ---- */

namespace std {
template <class _Elem> struct char_traits;
template <> struct char_traits<char> {
    typedef char char_type;
    typedef int int_type;
    static size_t length(const char *s)
    {
        size_t n = 0;
        while (s[n]) n++;
        return n;
    }
    static int_type eof() { return -1; }
    static int_type to_int_type(char c) { return (unsigned char)c; }
};
template <class _Ty> class allocator {};
template <class _Elem, class _Traits, class _Alloc> class basic_string {
public:
    const char *c_str() const { return _Myres > 15 ? _Bx._Ptr : _Bx._Buf; }
#if MSVCP < 100
    allocator<char> _Alval;             /* Visual C++ 2003 to 2008: the allocator first */
#endif
    union { char _Buf[16]; char *_Ptr; } _Bx;
    size_t _Mysize, _Myres;
};
typedef basic_string<char, char_traits<char>, allocator<char>> string;

template <class _Statetype> class fpos {
public:
    fpos(streamoff off = 0) : _Myoff(off), _Fpos(0), _Mystate() {}
    operator streamoff() const { return (streamoff)(_Myoff + _Fpos); }
    streamoff _Myoff;
    long long _Fpos;
    _Statetype _Mystate;
};
typedef fpos<_Mbstatet> streampos;

class locale;
template <class _Elem, class _Traits> class basic_streambuf;
template <class _Elem, class _Traits> class basic_ostream;
typedef basic_streambuf<char, char_traits<char>> streambuf;
typedef basic_ostream<char, char_traits<char>> ostream;

class exception {
public:
    virtual ~exception();
    virtual const char *what() const;
    const char *_What;
    bool _DoFree;
};

#if !LOCKED
class IMP _Facet_base {
public:
    virtual ~_Facet_base() {}
    virtual void _Incref() = 0;
    virtual _Facet_base *_Decref() = 0;
};
IMP void __cdecl _Facet_Register(_Facet_base *);
#endif

template <class _Dummy> class _Locbase {};

class IMP locale : public _Locbase<int> {
public:
    class IMP id {
    public:
        id(size_t v = 0) : _Id(v) {}
        operator size_t();
        size_t _Id;
    };
    class _Locimp;
#if LOCKED
    /* Visual C++ 2003 to 2010: no _Facet_base; _Incref and _Decref are not virtual */
    class IMP facet {
    public:
        static size_t __cdecl _Getcat(const facet ** = 0, const locale * = 0);
        void _Incref();
        facet *_Decref();
        void _Register();
        size_t _Refs;
    protected:
        explicit facet(size_t refs = 0);
        virtual ~facet();
    };
#else
    class IMP facet : public _Facet_base {
    public:
        static size_t __cdecl _Getcat(const facet ** = 0, const locale * = 0);
        void _Incref() override;
        _Facet_base *_Decref() override;
        unsigned long _Refs;
    protected:
        explicit facet(size_t refs = 0);
        ~facet() override;
    };
#endif
#if MSVCP < 100
    locale() : _Ptr(_Init()) {}
#else
    locale() : _Ptr(_Init(true)) {}
#endif
    locale(const locale &);
    ~locale();
    bool operator==(const locale &) const;
    static const locale &__cdecl classic();
    static locale __cdecl global(const locale &);
    string name() const;
    /* as <xlocale> has it, inline: the facet at that id, else the global locale's */
    const facet *_Getfacet(size_t id) const;
#if MSVCP < 100
    static _Locimp *__cdecl _Init();
#else
    static _Locimp *__cdecl _Init(bool = false);
#endif
    static _Locimp *__cdecl _Getgloballocale();
    _Locimp *_Ptr;
};

class IMP locale::_Locimp : public locale::facet {
public:
    facet **_Facetvec;
    size_t _Facetcount;
    int _Catmask;
    bool _Xparent;
};

inline const locale::facet *locale::_Getfacet(size_t id) const
{
    const facet *f = id < _Ptr->_Facetcount ? _Ptr->_Facetvec[id] : 0;
    if (f || !_Ptr->_Xparent) return f;
    const _Locimp *g = _Getgloballocale();
    return id < g->_Facetcount ? g->_Facetvec[id] : 0;
}

/* use_facet, as <xlocale> writes it (without the lazily made facets) */
template <class _Facet> const _Facet &use_facet(const locale &loc)
{
    const size_t id = _Facet::id;
    const locale::facet *f = loc._Getfacet(id);
    return *static_cast<const _Facet *>(f);
}

struct IMP ctype_base : public locale::facet {
    enum { alnum = 0x107, alpha = 0x103, digit = 0x4, lower = 0x2, punct = 0x10, space = 0x48, upper = 0x1,
           xdigit = 0x80 };
    typedef short mask;
};

template <class _Elem> class ctype;
template <> class IMP ctype<char> : public ctype_base {
public:
    bool is(mask m, char c) const { return (_Ctype._Table[(unsigned char)c] & m) != 0; }
    char tolower(char c) const { return do_tolower(c); }
    char toupper(char c) const { return do_toupper(c); }
    const char *toupper(char *f, const char *l) const { return do_toupper(f, l); }
    char widen(char c) const { return do_widen(c); }
    char narrow(char c, char d) const { return do_narrow(c, d); }
    static locale::id id;
protected:
    ~ctype() override;
    virtual char do_tolower(char) const;
    virtual const char *do_tolower(char *, const char *) const;
    virtual char do_toupper(char) const;
    virtual const char *do_toupper(char *, const char *) const;
    virtual char do_widen(char) const;
    virtual const char *do_widen(const char *, const char *, char *) const;
    virtual char do_narrow(char, char) const;
    virtual const char *do_narrow(const char *, const char *, char, char *) const;
public:
    struct _Ctypevec { unsigned long _Page; const short *_Table; int _Delfl; wchar_t *_LocaleName; } _Ctype;
};

template <class _Elem> class numpunct;
template <> class IMP numpunct<char> : public locale::facet {
public:
    char decimal_point() const { return do_decimal_point(); }
    char thousands_sep() const { return do_thousands_sep(); }
    string truename() const { return do_truename(); }
    static locale::id id;
protected:
    virtual char do_decimal_point() const;
    virtual char do_thousands_sep() const;
    virtual string do_grouping() const;
    virtual string do_falsename() const;
    virtual string do_truename() const;
};

class IMP codecvt_base : public locale::facet {
public:
    bool always_noconv() const { return do_always_noconv(); }
    int max_length() const { return do_max_length(); }
protected:
    virtual bool do_always_noconv() const;
    virtual int do_max_length() const;
    virtual int do_encoding() const;
};
template <class _Elem, class _Byte, class _Statype> class codecvt;
template <> class IMP codecvt<char, char, _Mbstatet> : public codecvt_base {
public:
    static locale::id id;
};

class IMP ios_base {
public:
    typedef int fmtflags, iostate, openmode, seekdir;
    enum { skipws = 1, unitbuf = 2, uppercase = 4, showbase = 8, showpoint = 0x10, showpos = 0x20, left = 0x40,
           right = 0x80, internal = 0x100, dec = 0x200, oct = 0x400, hex = 0x800, scientific = 0x1000,
           fixed = 0x2000, boolalpha = 0x4000, adjustfield = 0x1c0, basefield = 0xe00, floatfield = 0x3000 };
    enum { goodbit = 0, eofbit = 1, failbit = 2, badbit = 4 };
    enum { in = 1, out = 2, ate = 4, app = 8, trunc = 0x10, binary = 0x20 };
    enum { beg = 0, cur = 1, end = 2 };
    class failure : public exception {};
    fmtflags flags() const;
    fmtflags flags(fmtflags);
    fmtflags setf(fmtflags);
    fmtflags setf(fmtflags, fmtflags);
    void unsetf(fmtflags);
    streamsize precision() const;
    streamsize precision(streamsize);
    streamsize width() const;
    streamsize width(streamsize);
    iostate rdstate() const;
    void clear(iostate, bool);
    void setstate(iostate);
    bool good() const;
    bool eof() const;
    bool fail() const;
    bool bad() const;
    void exceptions(iostate);
    locale getloc() const;
    static bool __cdecl sync_with_stdio(bool = true);
    virtual ~ios_base();
protected:
    ios_base();
public:
    size_t _Stdstr;
    iostate _Mystate, _Except;
    fmtflags _Fmtfl;
    streamsize _Prec, _Wide;
    void *_Arr, *_Calls;
    locale *_Ploc;
};

template <class _Elem, class _Traits> class basic_streambuf;
template <> class IMP basic_streambuf<char, char_traits<char>> {
protected:
    basic_streambuf();
public:
    typedef int int_type;
    virtual ~basic_streambuf();
    streamsize sputn(const char *, streamsize);
    streamsize sgetn(char *, streamsize);
#if XSGETN_S
    streamsize _Sgetn_s(char *, size_t, streamsize);
#endif
    int pubsync();
    locale getloc() const;
    /* inline, as <streambuf> has them */
    int sputc(char c) { return 0 < _Pnavail() ? (unsigned char)(*_Pninc() = c) : overflow((unsigned char)c); }
    int sgetc() { return 0 < _Gnavail() ? (unsigned char)*gptr() : underflow(); }
    int sbumpc() { return 0 < _Gnavail() ? (unsigned char)*_Gninc() : uflow(); }
    virtual void _Lock();
    virtual void _Unlock();
protected:
    char *eback() const { return *_IGfirst; }
    char *gptr() const { return *_IGnext; }
    char *egptr() const { return *_IGnext + *_IGcount; }
    char *pbase() const { return *_IPfirst; }
    char *pptr() const { return *_IPnext; }
    char *epptr() const { return *_IPnext + *_IPcount; }
    void setg(char *f, char *n, char *l) { *_IGfirst = f, *_IGnext = n, *_IGcount = (int)(l - n); }
    void setp(char *f, char *l) { *_IPfirst = f, *_IPnext = f, *_IPcount = (int)(l - f); }
    void pbump(int n) { *_IPcount -= n, *_IPnext += n; }
    char *_Gninc() { --*_IGcount; return (*_IGnext)++; }
    char *_Pninc() { --*_IPcount; return (*_IPnext)++; }
    streamsize _Gnavail() const { return *_IGnext ? *_IGcount : 0; }
    streamsize _Pnavail() const { return *_IPnext ? *_IPcount : 0; }
    void _Init();
    void _Init(char **, char **, int *, char **, char **, int *);
    virtual int overflow(int = -1);
    virtual int pbackfail(int = -1);
    virtual streamsize showmanyc();
    virtual int underflow();
    virtual int uflow();
    virtual streamsize xsgetn(char *, streamsize);
#if XSGETN_S
    virtual streamsize _Xsgetn_s(char *, size_t, streamsize);
#endif
    virtual streamsize xsputn(const char *, streamsize);
    virtual streampos seekoff(streamoff, ios_base::seekdir, ios_base::openmode = ios_base::in | ios_base::out);
    virtual streampos seekpos(streampos, ios_base::openmode = ios_base::in | ios_base::out);
    virtual basic_streambuf *setbuf(char *, streamsize);
    virtual int sync();
    virtual void imbue(const locale &);
public:
#if LOCKED
    void *_Mylock;                      /* std::_Mutex */
#endif
    char *_Gfirst, *_Pfirst, **_IGfirst, **_IPfirst, *_Gnext, *_Pnext, **_IGnext, **_IPnext;
    int _Gcount, _Pcount, *_IGcount, *_IPcount;
    locale *_Plocale;
};

template <class _Elem, class _Traits> class basic_ios;
template <> class IMP basic_ios<char, char_traits<char>> : public ios_base {
public:
    void clear(iostate = goodbit, bool = false);
    void setstate(iostate, bool = false);
    streambuf *rdbuf() const;
    streambuf *rdbuf(streambuf *);
    ostream *tie() const;
    char fill() const;
    char fill(char);
    char widen(char) const;
    ~basic_ios() override;
protected:
    basic_ios();
public:
    streambuf *_Mystrbuf;
    ostream *_Tiestr;
    char _Fillch;
};
typedef basic_ios<char, char_traits<char>> ios;

template <> class IMP basic_ostream<char, char_traits<char>> : virtual public ios {
public:
    explicit basic_ostream(streambuf *, bool = false);
    ~basic_ostream() override;
    class IMP _Sentry_base {
    public:
        _Sentry_base(basic_ostream &);
        ~_Sentry_base();
        basic_ostream &_Myostr;
    };
    class IMP sentry : public _Sentry_base {
    public:
        explicit sentry(basic_ostream &);
        ~sentry();
        explicit operator bool() const;
        bool _Ok;
    };
    basic_ostream &operator<<(basic_ostream &(__cdecl *)(basic_ostream &));
    basic_ostream &operator<<(ios_base &(__cdecl *)(ios_base &));
    basic_ostream &operator<<(bool);
    basic_ostream &operator<<(short);
    basic_ostream &operator<<(unsigned short);
    basic_ostream &operator<<(int);
    basic_ostream &operator<<(unsigned int);
    basic_ostream &operator<<(long);
    basic_ostream &operator<<(unsigned long);
    basic_ostream &operator<<(long long);
    basic_ostream &operator<<(unsigned long long);
    basic_ostream &operator<<(float);
    basic_ostream &operator<<(double);
    basic_ostream &operator<<(long double);
    basic_ostream &operator<<(const void *);
    basic_ostream &put(char);
    basic_ostream &write(const char *, streamsize);
    basic_ostream &flush();
};

template <class _Elem, class _Traits> class basic_istream;
template <> class IMP basic_istream<char, char_traits<char>> : virtual public ios {
public:
    explicit basic_istream(streambuf *, bool = false);
    ~basic_istream() override;
    bool _Ipfx(bool = false);
    basic_istream &operator>>(int &);
    basic_istream &operator>>(unsigned int &);
    basic_istream &operator>>(long &);
    basic_istream &operator>>(long long &);
    basic_istream &operator>>(unsigned short &);
    basic_istream &operator>>(double &);
    basic_istream &operator>>(float &);
    basic_istream &operator>>(bool &);
    int get();
    basic_istream &get(char *, streamsize, char);
    basic_istream &getline(char *, streamsize);
    basic_istream &getline(char *, streamsize, char);
    basic_istream &ignore(streamsize = 1, int = -1);
    basic_istream &read(char *, streamsize);
    int peek();
    basic_istream &unget();
    streamsize gcount() const;
    streamsize _Chcount;
};
typedef basic_istream<char, char_traits<char>> istream;

template <class _Elem, class _Traits> class basic_iostream;
template <> class IMP basic_iostream<char, char_traits<char>> : public istream, public ostream {
public:
    explicit basic_iostream(streambuf *);
    ~basic_iostream() override;
};
typedef basic_iostream<char, char_traits<char>> iostream;

template <class _Elem, class _Traits> basic_ostream<_Elem, _Traits> &__cdecl endl(basic_ostream<_Elem, _Traits> &);
template <> IMP ostream &__cdecl endl<char, char_traits<char>>(ostream &);
template <class _Elem, class _Traits> basic_ostream<_Elem, _Traits> &__cdecl ends(basic_ostream<_Elem, _Traits> &);
template <> IMP ostream &__cdecl ends<char, char_traits<char>>(ostream &);
template <class _Traits> basic_ostream<char, _Traits> &__cdecl operator<<(basic_ostream<char, _Traits> &, const char *);
template <> IMP ostream &__cdecl operator<< <char_traits<char>>(ostream &, const char *);
template <class _Traits> basic_ostream<char, _Traits> &__cdecl operator<<(basic_ostream<char, _Traits> &, char);
template <> IMP ostream &__cdecl operator<< <char_traits<char>>(ostream &, char);

/* the manipulators <xiosbase> keeps inline */
inline ios_base &__cdecl hex(ios_base &s) { s.setf(ios_base::hex, ios_base::basefield); return s; }
inline ios_base &__cdecl dec(ios_base &s) { s.setf(ios_base::dec, ios_base::basefield); return s; }
inline ios_base &__cdecl boolalpha(ios_base &s) { s.setf(ios_base::boolalpha); return s; }

/* and endl as a program's own copy of the template would write it: imports put, widen, flush */
template <class _Traits> basic_ostream<char, _Traits> &__cdecl my_endl(basic_ostream<char, _Traits> &s)
{
    s.put(s.widen('\n'));
    s.flush();
    return s;
}

#if MSVCP == 71
IMP FILE *__cdecl _Fiopen(const char *, ios_base::openmode);
#else
IMP FILE *__cdecl _Fiopen(const char *, ios_base::openmode, int);
#endif

extern IMP ostream cout, cerr, clog;
extern IMP istream cin;

template <class _Elem, class _Traits> class ostreambuf_iterator {
public:
    ostreambuf_iterator(streambuf *sb) : _Failed(false), _Strbuf(sb) {}
    bool failed() const { return _Failed; }
    bool _Failed;
    streambuf *_Strbuf;
};
typedef ostreambuf_iterator<char, char_traits<char>> obuf_it;

template <class _Elem, class _OutIt> class num_put;
template <> class IMP num_put<char, obuf_it> : public locale::facet {
public:
    obuf_it put(obuf_it d, ios_base &s, char fill, long v) const { return do_put(d, s, fill, v); }
    obuf_it put(obuf_it d, ios_base &s, char fill, double v) const { return do_put(d, s, fill, v); }
    obuf_it put(obuf_it d, ios_base &s, char fill, bool v) const { return do_put(d, s, fill, v); }
    static locale::id id;
protected:
    virtual obuf_it do_put(obuf_it, ios_base &, char, bool) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, long) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, unsigned long) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, long long) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, unsigned long long) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, double) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, long double) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, const void *) const;
};
}

/* ---- what <fstream> and <sstream> keep in the program ---- */

/* basic_filebuf, on the C runtime's FILE as Visual C++'s is (its buffer pointers inside the FILE) */
class filebuf_t : public std::streambuf {
public:
    filebuf_t() : _Pcvt(0), _Mychar(0), _Wrotesome(false), _Closef(false), _Myfile(0) {}
    ~filebuf_t() override
    {
        if (_Closef) close();
    }
    bool open(const char *name, int mode)
    {
        if (_Myfile) return false;
        #if MSVCP == 71
        FILE *f = std::_Fiopen(name, mode);
#else
        FILE *f = std::_Fiopen(name, mode, 0x40);
#endif
        if (!f) return false;
        _Initf(f);
        _Closef = true;
        const std::codecvt<char, char, _Mbstatet> &c = std::use_facet<std::codecvt<char, char, _Mbstatet>>(getloc());
        _Pcvt = c.always_noconv() ? 0 : &c;
        return true;
    }
    bool close()
    {
        if (!_Myfile) return false;
        bool ok = fclose(_Myfile) == 0;
        _Myfile = 0;
        _Closef = false;
        _Init();
        return ok;
    }
    bool noconv() const { return !_Pcvt; }
protected:
    int overflow(int c) override
    {
        if (c == -1) return 0;
        if (pptr() && pptr() < epptr()) {
            *_Pninc() = (char)c;
            return c;
        }
        if (!_Myfile) return -1;
        _Wrotesome = true;
        return fputc(c, _Myfile) == -1 ? -1 : c;
    }
    int pbackfail(int c) override
    {
        if (gptr() && eback() < gptr() && (c == -1 || (char)c == gptr()[-1])) {
            ++*_IGcount, --*_IGnext;
            return c == -1 ? 0 : c;
        }
        if (!_Myfile || c == -1) return -1;
        return ungetc(c, _Myfile) == -1 ? -1 : c;
    }
    int underflow() override
    {
        if (gptr() && gptr() < egptr()) return (unsigned char)*gptr();
        int c = uflow();
        if (c != -1) pbackfail(c);
        return c;
    }
    int uflow() override
    {
        if (gptr() && gptr() < egptr()) return (unsigned char)*_Gninc();
        return _Myfile ? fgetc(_Myfile) : -1;
    }
    streamsize xsputn(const char *p, streamsize n) override
    {
        if (!_Myfile) return 0;
        _Wrotesome = true;
        return (streamsize)fwrite(p, 1, (size_t)n, _Myfile);
    }
    int sync() override { return _Myfile && fflush(_Myfile) ? -1 : 0; }
public:
    void _Initf(FILE *f)
    {
        char **pb = 0, **pn = 0;
        int *nr = 0;
        _Init();
        _get_stream_buffer_pointers(f, &pb, &pn, &nr);
        _Init(pb, pn, nr, pb, pn, nr);
        _Myfile = f;
    }
    const std::codecvt<char, char, _Mbstatet> *_Pcvt;
    char _Mychar;
    bool _Wrotesome;
    _Mbstatet _State;
    bool _Closef;
    FILE *_Myfile;
};

/* basic_stringbuf: one growing buffer for writing, read back up to what was written */
class stringbuf_t : public std::streambuf {
public:
    explicit stringbuf_t(const char *s = 0) : _Buf(0), _Cap(0)
    {
        size_t n = s ? std::char_traits<char>::length(s) : 0;
        grow(n + 16);
        memcpy(_Buf, s ? s : "", n);
        setp(_Buf, _Buf + _Cap);
        pbump((int)n);
        setg(_Buf, _Buf, _Buf + n);
    }
    ~stringbuf_t() override { free(_Buf); }
    /* the text so far, terminated */
    const char *str()
    {
        if (pptr() == epptr()) overflow('\0'), pbump(-1);
        *pptr() = 0;
        return _Buf;
    }
    void reset()
    {
        setp(_Buf, _Buf + _Cap);
        setg(_Buf, _Buf, _Buf);
    }
protected:
    int overflow(int c) override
    {
        if (c == -1) return 0;
        size_t used = (size_t)(pptr() - _Buf), got = (size_t)(gptr() - _Buf);
        grow(_Cap * 2);
        setp(_Buf, _Buf + _Cap);
        pbump((int)used);
        setg(_Buf, _Buf + got, _Buf + used);
        *_Pninc() = (char)c;
        return (unsigned char)c;
    }
    int underflow() override
    {
        if (!gptr()) return -1;
        if (pptr() > egptr()) setg(eback(), gptr(), pptr());       /* what was written since */
        return gptr() < egptr() ? (unsigned char)*gptr() : -1;
    }
private:
    void grow(size_t n)
    {
        _Buf = (char *)realloc(_Buf, n);
        _Cap = n;
    }
    char *_Buf;
    size_t _Cap;
};

class ofstream_t : public std::ostream {
public:
    explicit ofstream_t(const char *name) : std::ostream(&_Fb)
    {
        if (!_Fb.open(name, std::ios_base::out | std::ios_base::trunc)) setstate(failbit);
    }
    ~ofstream_t() override {}
    void close()
    {
        if (!_Fb.close()) setstate(failbit);
    }
    filebuf_t _Fb;
};

class ifstream_t : public std::istream {
public:
    explicit ifstream_t(const char *name) : std::istream(&_Fb)
    {
        if (!_Fb.open(name, std::ios_base::in)) setstate(failbit);
    }
    ~ifstream_t() override {}
    filebuf_t _Fb;
};

class ostringstream_t : public std::ostream {
public:
    ostringstream_t() : std::ostream(&_Sb) {}
    ~ostringstream_t() override {}
    const char *str() { return _Sb.str(); }
    stringbuf_t _Sb;
};

class istringstream_t : public std::istream {
public:
    explicit istringstream_t(const char *s) : std::istream(&_Sb), _Sb(s) {}
    ~istringstream_t() override {}
    stringbuf_t _Sb;
};

class stringstream_t : public std::iostream {
public:
    stringstream_t() : std::iostream(&_Sb) {}
    ~stringstream_t() override {}
    const char *str() { return _Sb.str(); }
    stringbuf_t _Sb;
};

/* ---- the checks ---- */

static int passed, failed;

static void put(const char *s)
{
    unsigned n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((unsigned)-11), s, n, &w, 0);
}

static bool same(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static void check(bool ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    put("\n");
}

/* a check on text: says what came, when it is not what it should be */
static void check_text(const char *got, const char *want, const char *what)
{
    bool ok = same(got, want);
    check(ok, what);
    if (!ok) {
        put("    \"");
        put(got ? got : "(null)");
        put("\" (\"");
        put(want);
        put("\")\n");
    }
}

static void objects()
{
    using std::ios_base;
    std::ostream &o = std::cout;
    check(o.flags() == (ios_base::skipws | ios_base::dec) && o.precision() == 6 && o.width() == 0 &&
              o.fill() == ' ' && o.good() && o.rdbuf(),
          "std::cout: flags skipws|dec, precision 6, width 0, fill ' ', good, a buffer");
    check(o._Fmtfl == o.flags() && o._Prec == 6 && o._Fillch == ' ' && o._Mystrbuf == o.rdbuf() && o._Mystate == 0,
          "std::cout's members where Visual C++'s headers read them inline");
    check(std::cin.tie() == &std::cout && std::cerr.tie() == &std::cout && (std::cerr.flags() & ios_base::unitbuf) &&
              !std::cout.tie() && std::clog.rdbuf() && !(std::clog.flags() & ios_base::unitbuf),
          "cin and cerr tied to cout, cerr unit-buffered, clog not");
    check(ios_base::sync_with_stdio(true), "ios_base::sync_with_stdio");
}

static void formatting()
{
    using std::ios_base;
    std::ostream &o = std::cout;
    stringbuf_t sb;
    std::streambuf *old = o.rdbuf(&sb);
    o << 42 << ' ' << -7 << ' ' << 3.5 << ' ' << true << ' ' << "text" << 'c' << std::endl;
    check_text(sb.str(), "42 -7 3.5 1 textc\n", "cout with another buffer: int, char, double, bool, const char *, endl");
    sb.reset();
    o << std::hex << 255 << ' ';
    o.setf(ios_base::showbase | ios_base::uppercase);
    o << 255 << ' ' << std::dec;
    o.unsetf(ios_base::showbase | ios_base::uppercase);
    o.width(6);
    o.fill('*');
    o << 255 << ' ';
    o.setf(ios_base::left, ios_base::adjustfield);
    o.width(6);
    o << 255 << ' ';
    o.setf(ios_base::internal, ios_base::adjustfield);
    o.width(6);
    o << -12 << '|';
    o.setf(ios_base::right, ios_base::adjustfield);
    o.width(5);
    o << "ab" << '|';
    o.fill(' ');
    o << std::my_endl;
    check_text(sb.str(), "ff 0XFF ***255 255*** -***12|***ab|\n", "hex, showbase, uppercase, width, fill, left, internal");
    check(o.width() == 0, "the width goes back to 0 after each insertion");
    sb.reset();
    o.setf(ios_base::fixed, ios_base::floatfield);
    o.precision(2);
    o << 3.14159 << ' ';
    o.setf(ios_base::scientific, ios_base::floatfield);
    o.precision(3);
    o << 1234.5 << ' ';
    o.unsetf(ios_base::floatfield);
    o.precision(6);
    o << 1e20 << ' ' << 0.1 + 0.2 << ' ' << 0.5f << ' ' << (long double)2.25 << ' ';
    o.setf(ios_base::showpos);
    o << 5 << ' ' << 1.5;
    o.unsetf(ios_base::showpos);
    o << std::ends;
    check_text(sb.str(), "3.14 1.234e+03 1e+20 0.3 0.5 2.25 +5 +1.5", "fixed, scientific, precision, float, showpos, ends");
    sb.reset();
    o << std::boolalpha << false << ' ' << true << ' ';
    o.unsetf(ios_base::boolalpha);
    o << (short)-5 << ' ' << (unsigned short)65535 << ' ' << 4000000000u << ' ' << -2147483647L - 1 << ' '
      << 18446744073709551615ull << ' ' << -9223372036854775807ll - 1 << ' ' << (const void *)0x1234;
    o.put('!').write("xyz", 2).flush();
#ifdef _M_IX86
    check_text(sb.str(), "false true -5 65535 4000000000 -2147483648 18446744073709551615 -9223372036854775808 00001234!xy",
               "boolalpha, short, unsigned, long, 64-bit, a pointer, put, write");
#else
    check_text(sb.str(),
               "false true -5 65535 4000000000 -2147483648 18446744073709551615 -9223372036854775808 0000000000001234!xy",
               "boolalpha, short, unsigned, long, 64-bit, a pointer, put, write");
#endif
    check(o.rdbuf(old) == &sb && o.rdbuf() == old && o.good(), "rdbuf: the old buffer back, the stream good");
    {
        std::ostream::sentry s(o);
        check((bool)s && s._Ok, "basic_ostream::sentry on a good stream");
    }
}

static void strings()
{
    ostringstream_t os;
    os << "x=" << 12 << ", y=" << 2.5;
    check_text(os.str(), "x=12, y=2.5", "an ostringstream on its own buffer (basic_ostream's constructor, virtual base)");

    istringstream_t is("  42 -17 3.25 abc\nline two\n0x1f  99999999999 7");
    int i = 0;
    long l = 0;
    double d = 0;
    is >> i >> l >> d;
    check(i == 42 && l == -17 && d == 3.25 && is.good(), "istringstream >> int, long, double (skipping spaces)");
    char buf[64];
    check(is.get() == ' ', "get(): the space after the number");
    is.getline(buf, sizeof buf);
    check(same(buf, "abc") && is.gcount() == 4, "getline: \"abc\", four characters taken with the newline");
    is.getline(buf, sizeof buf, '\n');
    check(same(buf, "line two") && is.peek() == '0', "getline with a delimiter, peek");
    is.setf(0, std::ios_base::basefield);
    is >> i;
    check(i == 31, "basefield 0: \"0x1f\" read as hex");
    is >> i;
    check(is.fail() && !is.eof(), "a number too big for an int: failbit");
    is.clear(0, false);
    long long ll = 0;
    is >> ll;
    is >> i;
    check(ll == 7 && is.fail() && is.eof(), "past the end: failbit and eofbit");

    istringstream_t b("true 0 1 2.5e3 65536 12345");
    bool t = false, f = true;
    unsigned short us = 0;
    float fl = 0;
    unsigned u = 0;
    b.setf(std::ios_base::boolalpha);
    b >> t;
    b.unsetf(std::ios_base::boolalpha);
    b >> f >> t >> fl >> us;
    check(t && !f && fl == 2500.0f && b.fail(), "bool by name and by number, float, an unsigned short out of range");
    b.clear(0, false);
    b >> u;
    check(u == 12345 && b.eof(), "then unsigned int, at the end");

    stringstream_t ss;
    ss << 7 << ' ' << 8 << " nine";
    int a = 0, c = 0;
    ss >> a >> c;
    ss.ignore(1);
    ss.read(buf, 4);
    buf[4] = 0;
    check(a == 7 && c == 8 && same(buf, "nine") && ss.gcount() == 4, "a stringstream (basic_iostream): written, read back");
    check_text(ss.str(), "7 8 nine", "and its text");
}

static void files()
{
    {
        ofstream_t f("tcppio.txt");
        check(f.good() && f._Fb.noconv(), "ofstream: opened by _Fiopen; codecvt<char,char,_Mbstatet> needs no conversion");
        f << "line 1\n" << 123 << ' ' << 4.5 << std::endl;
        f.write("end", 3);
        f.close();
        check(f.good(), "written and closed");
    }
    ifstream_t g("tcppio.txt");
    char buf[32];
    g.getline(buf, sizeof buf);
    int n = 0;
    double d = 0;
    g >> n >> d;
    check(g.good() && same(buf, "line 1") && n == 123 && d == 4.5, "ifstream: the line and the numbers read back");
    g.get();
    g.read(buf, 8);
    check(g.gcount() == 3 && buf[0] == 'e' && buf[2] == 'd' && g.eof() && g.fail(), "read past the end: three bytes, eof");
}

static void locales()
{
    const std::locale &c = std::locale::classic();
    std::locale here = std::cout.getloc();
    check(c._Ptr && here == c && c._Ptr->_Facetcount > 4 && !c._Ptr->_Xparent, "locale::classic, and cout's is it");
    const std::ctype<char> &ct = std::use_facet<std::ctype<char>>(c);
    check(ct.is(std::ctype_base::space, ' ') && ct.is(std::ctype_base::space, '\n') && ct.is(std::ctype_base::digit, '7') &&
              !ct.is(std::ctype_base::alpha, '7') && ct.is(std::ctype_base::upper, 'Q') && ct.is(std::ctype_base::xdigit, 'f'),
          "ctype<char>: is(), through its table, inline");
    char word[] = "mixed Case";
    ct.toupper(word, word + 10);
    check(ct.toupper('q') == 'Q' && ct.tolower('Q') == 'q' && ct.widen('a') == 'a' && ct.narrow('b', '?') == 'b' &&
              same(word, "MIXED CASE"),
          "ctype<char>: toupper, tolower, widen, narrow through its vtable");
    const std::numpunct<char> &np = std::use_facet<std::numpunct<char>>(c);
    std::string tn = np.truename();
    check(np.decimal_point() == '.' && np.thousands_sep() == ',' && same(tn.c_str(), "true") && tn._Mysize == 4,
          "numpunct<char>: decimal point, separator, truename (a std::string)");
    size_t id1 = std::ctype<char>::id, id2 = std::numpunct<char>::id, id3 = std::codecvt<char, char, _Mbstatet>::id;
    check(id1 && id2 && id3 && id1 != id2 && id2 != id3 && id1 < c._Ptr->_Facetcount, "locale::id: a number each");
    stringbuf_t sb;
    const std::num_put<char, std::obuf_it> &npu = std::use_facet<std::num_put<char, std::obuf_it>>(c);
    std::obuf_it it = npu.put(std::obuf_it(&sb), std::cout, ' ', 77L);
    it = npu.put(it, std::cout, ' ', 2.5);
    npu.put(it, std::cout, ' ', false);
    check_text(sb.str(), "772.50", "num_put<char>: do_put for long, double and bool, by its vtable");
    std::locale old = std::locale::global(c);
    std::string nm = old.name();
    check(old == c && same(nm.c_str(), "C"), "locale::global: the old one back, named \"C\"");
}

static void failures()
{
#ifdef _M_IX86
    istringstream_t is("zz");
    int got = 0, n = 0;
    try {
        is.exceptions(std::ios_base::failbit);
        is >> n;
    } catch (std::ios_base::failure &e) {
        got = e.what() != 0;
    }
    check(got && is.fail(), "exceptions(failbit): a failed read throws ios_base::failure");
#endif
}

#if LOCKED
/* what is msvcp71 to msvcp100's own: _Sgetn_s through the vtable's _Xsgetn_s (from
 * msvcp80), a stream buffer's lock before its pointers, the facets' count kept by
 * non-virtual members */
static void v100()
{
    istringstream_t is("abcdef");
    char b[4] = { 0 };
    std::streambuf *sb = is.rdbuf();
#if XSGETN_S
    check(sb->_Sgetn_s(b, sizeof b, 3) == 3 && same(b, "abc") && sb->sgetc() == 'd',
          "_Sgetn_s: three characters through _Xsgetn_s, then sgetc inline");
#else
    (void)b;
#endif
    check(sb->_Mylock == 0 && sb->_IGfirst == &sb->_Gfirst && sb->_IPnext == &sb->_Pnext,
          "basic_streambuf: its lock, then the pointers where the constructor put them");
    std::locale c = std::locale::classic();
    std::ctype<char> &ct = const_cast<std::ctype<char> &>(std::use_facet<std::ctype<char>>(c));
    size_t r = ct._Refs;
    ct._Incref();
    bool up = ct._Refs == r + 1;
    check(up && ct._Decref() == 0 && ct._Refs == r && ct.widen('x') == 'x' && ct.is(std::ctype_base::digit, '7'),
          "facet: _Incref and _Decref on its count, do_widen by the vtable without them");
}
#endif

extern "C" void start()
{
#if LOCKED
    v100();
#endif
    objects();
    formatting();
    strings();
    files();
    locales();
    failures();
    int n = 0;
    std::cin >> n;
    check(n == 21 && std::cin.good(), "std::cin >> int: the number petest pipes in");
    std::cout << NAME ": " << passed << " passed, " << failed << " failed" << std::endl;
    ExitProcess((unsigned)failed);
}
