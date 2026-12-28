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
 * that Visual C++'s layouts and names (t32io100 ...; 71 and 80 for x86 only, t64io90 for x64).  With
 * -DDLLBUF as well (71 to 90), the string and file buffers and streams are the DLL's
 * own (t32buf90 ...), on that Visual C++'s C runtime.  -DMSVCP=60 -DDLLBUF is Visual C++ 6's
 * (t32buf60, on msvcrt): its own layouts, names and copy-on-write std::string.
 * SPDX-License-Identifier: MIT */
#define IMP __declspec(dllimport)
#ifndef MSVCP
#define MSVCP 140
#endif
/* the Visual C++ 2003 to 2010 layouts: a lock in basic_streambuf, facets without
 * _Facet_base (Visual C++ 6 too); and from 2005, _Xsgetn_s */
#define VC6 (MSVCP == 60)
#define LOCKED (MSVCP >= 71 && MSVCP <= 100)
#define NVFACET (MSVCP <= 100)
#define XSGETN_S (MSVCP >= 80 && MSVCP <= 100)
#if MSVCP <= 100
#define STR_(v) #v
#define STR(v) STR_(v)
#if defined DLLBUF
#define NAME "t32buf" STR(MSVCP)
#elif defined _M_IX86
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
#ifdef DLLBUF
IMP FILE *__cdecl fopen(const char *, const char *);
#endif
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

/* type_info's vtable, which type descriptors point to (in a Visual C++ build, the static
 * part of vcruntime.lib); nothing calls through it here */
#ifdef _M_IX86
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.long 0, 0\n.text\n");
#else
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.quad 0, 0\n.text\n");
#endif

#if MSVCP <= 71
typedef int _Mbstatet;                  /* Visual C++ 6 and 2003: mbstate_t is an int */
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
#ifdef DLLBUF
    /* from the DLL (msvcpstr.c): str() gives and takes one */
    basic_string();
    basic_string(const char *);
    ~basic_string();
#endif
#if VC6
    /* Visual C++ 6's copy-on-write string: no text yet is _Nullstr() */
    const char *c_str() const { return _Ptr ? _Ptr : _Nullstr(); }
private:
    static const char *__cdecl _Nullstr();     /* private, as <xstring> has it */
public:
    allocator<char> _A;
    char *_Ptr;
    size_t _Len, _Res;
    size_t size() const { return _Len; }
#else
    const char *c_str() const { return _Myres > 15 ? _Bx._Ptr : _Bx._Buf; }
    size_t size() const { return _Mysize; }
#if MSVCP < 100
    allocator<char> _Alval;             /* Visual C++ 2003 to 2008: the allocator first */
#endif
    union { char _Buf[16]; char *_Ptr; } _Bx;
    size_t _Mysize, _Myres;
#endif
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
class logic_error : public exception {};
class length_error : public logic_error {};
class out_of_range : public logic_error {};
#if MSVCP >= 100
/* the throwers the headers call (std::vector::at and the like) */
[[noreturn]] IMP void __cdecl _Xlength_error(const char *);
[[noreturn]] IMP void __cdecl _Xout_of_range(const char *);
#endif

#if !NVFACET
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
#if VC6
    class IMP facet {
    public:
        static size_t __cdecl _Getcat(const facet ** = 0);
        void _Incref();
        facet *_Decref();
        size_t _Refs;
    protected:
        explicit facet(size_t refs = 0);
        virtual ~facet();
    };
#elif NVFACET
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
#if VC6
    const facet *_Getfacet(size_t, bool = false) const;     /* Visual C++ 6: from the DLL */
#else
    /* as <xlocale> has it, inline: the facet at that id, else the global locale's */
    const facet *_Getfacet(size_t id) const;
#endif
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

#if !VC6
inline const locale::facet *locale::_Getfacet(size_t id) const
{
    const facet *f = id < _Ptr->_Facetcount ? _Ptr->_Facetvec[id] : 0;
    if (f || !_Ptr->_Xparent) return f;
    const _Locimp *g = _Getgloballocale();
    return id < g->_Facetcount ? g->_Facetvec[id] : 0;
}
#endif

/* use_facet, as <xlocale> writes it (without the lazily made facets) */
template <class _Facet> const _Facet &use_facet(const locale &loc)
{
    const size_t id = _Facet::id;
#if VC6
    const locale::facet *f = loc._Getfacet(id, true);
#else
    const locale::facet *f = loc._Getfacet(id);
#endif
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
#if VC6
    char widen(char c) const { return c; }              /* Visual C++ 6: not virtual */
    char narrow(char c, char) const { return c; }
#else
    char widen(char c) const { return do_widen(c); }
    char narrow(char c, char d) const { return do_narrow(c, d); }
#endif
    static locale::id id;
protected:
    ~ctype() override;
    virtual char do_tolower(char) const;
    virtual const char *do_tolower(char *, const char *) const;
    virtual char do_toupper(char) const;
    virtual const char *do_toupper(char *, const char *) const;
#if !VC6
    virtual char do_widen(char) const;
    virtual const char *do_widen(const char *, const char *, char *) const;
    virtual char do_narrow(char, char) const;
    virtual const char *do_narrow(const char *, const char *, char, char *) const;
#endif
public:
#if VC6
    struct _Ctypevec { unsigned long _Hand; const short *_Table; int _Delfl; } _Ctype;
#else
    struct _Ctypevec { unsigned long _Page; const short *_Table; int _Delfl; wchar_t *_LocaleName; } _Ctype;
#endif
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
#if VC6
    typedef int fmtflags, iostate, openmode;
    enum seekdir { beg = 0, cur = 1, end = 2 };      /* Visual C++ 6: an enum of its own name */
#else
    typedef int fmtflags, iostate, openmode, seekdir;
    enum { beg = 0, cur = 1, end = 2 };
#endif
    enum { skipws = 1, unitbuf = 2, uppercase = 4, showbase = 8, showpoint = 0x10, showpos = 0x20, left = 0x40,
           right = 0x80, internal = 0x100, dec = 0x200, oct = 0x400, hex = 0x800, scientific = 0x1000,
           fixed = 0x2000, boolalpha = 0x4000, adjustfield = 0x1c0, basefield = 0xe00, floatfield = 0x3000 };
    enum { goodbit = 0, eofbit = 1, failbit = 2, badbit = 4 };
    enum { in = 1, out = 2, ate = 4, app = 8, trunc = 0x10, binary = 0x20 };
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
#if !VC6
    size_t _Stdstr;
#endif
    iostate _Mystate, _Except;
    fmtflags _Fmtfl;
    streamsize _Prec, _Wide;
    void *_Arr, *_Calls;
    locale *_Ploc;
#if VC6
    size_t _Stdstr;                     /* Visual C++ 6: last */
#endif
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
#ifdef DLLBUF
    streampos pubseekoff(streamoff, ios_base::seekdir, ios_base::openmode = ios_base::in | ios_base::out);
    streampos pubseekpos(streampos, ios_base::openmode = ios_base::in | ios_base::out);
    int sputbackc(char);
#endif
    /* inline, as <streambuf> has them */
    int sputc(char c) { return 0 < _Pnavail() ? (unsigned char)(*_Pninc() = c) : overflow((unsigned char)c); }
    int sgetc() { return 0 < _Gnavail() ? (unsigned char)*gptr() : underflow(); }
    int sbumpc() { return 0 < _Gnavail() ? (unsigned char)*_Gninc() : uflow(); }
#if !VC6
    virtual void _Lock();
    virtual void _Unlock();
#endif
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
#if VC6
    explicit basic_ostream(streambuf *, bool = false, bool = true);
    ~basic_ostream() override;
    /* Visual C++ 6's sentry, inline on opfx and osfx */
    bool opfx();
    void osfx();
    class sentry {
    public:
        explicit sentry(basic_ostream &o) : _Ok(o.opfx()), _Ostr(o) {}
        ~sentry() { _Ostr.osfx(); }
        explicit operator bool() const { return _Ok; }
        bool _Ok;
        basic_ostream &_Ostr;
    };
#else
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
#endif
    basic_ostream &operator<<(basic_ostream &(__cdecl *)(basic_ostream &));
    basic_ostream &operator<<(ios_base &(__cdecl *)(ios_base &));
    basic_ostream &operator<<(bool);
    basic_ostream &operator<<(short);
    basic_ostream &operator<<(unsigned short);
    basic_ostream &operator<<(int);
    basic_ostream &operator<<(unsigned int);
    basic_ostream &operator<<(long);
    basic_ostream &operator<<(unsigned long);
#if !VC6                                /* Visual C++ 6: no __int64 insertion */
    basic_ostream &operator<<(long long);
    basic_ostream &operator<<(unsigned long long);
#endif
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
#if VC6
    explicit basic_istream(streambuf *, bool = false, bool = false);
    bool ipfx(bool = false);
#else
    explicit basic_istream(streambuf *, bool = false);
    bool _Ipfx(bool = false);
#endif
    ~basic_istream() override;
    basic_istream &operator>>(int &);
    basic_istream &operator>>(unsigned int &);
    basic_istream &operator>>(long &);
#if !VC6
    basic_istream &operator>>(long long &);
#endif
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

#if VC6
#define PROT                            /* Visual C++ 6: no protection argument */
#else
#define PROT , int = 0x40
#endif
#ifdef DLLBUF
/* Visual C++ 2003 to 2008's <sstream> and <fstream>: the DLL has these (members public
 * here, for the checks) */
template <class _Elem, class _Traits, class _Alloc> class basic_stringbuf;
template <> class IMP basic_stringbuf<char, char_traits<char>, allocator<char>> : public streambuf {
public:
    explicit basic_stringbuf(ios_base::openmode = ios_base::in | ios_base::out);
    explicit basic_stringbuf(const string &, ios_base::openmode = ios_base::in | ios_base::out);
    ~basic_stringbuf() override;
    string str() const;
    void str(const string &);
protected:
    int overflow(int = -1) override;
    int pbackfail(int = -1) override;
    int underflow() override;
    streampos seekoff(streamoff, ios_base::seekdir, ios_base::openmode = ios_base::in | ios_base::out) override;
    streampos seekpos(streampos, ios_base::openmode = ios_base::in | ios_base::out) override;
    void _Init(const char *, size_t, int);
    int _Getstate(ios_base::openmode);
    void _Tidy();
public:
    char *_Seekhigh;
    int _Mystate;
    allocator<char> _Al;
};
typedef basic_stringbuf<char, char_traits<char>, allocator<char>> stringbuf;

template <class _Elem, class _Traits, class _Alloc> class basic_istringstream;
template <> class IMP basic_istringstream<char, char_traits<char>, allocator<char>> : public istream {
public:
    explicit basic_istringstream(ios_base::openmode = ios_base::in);
    explicit basic_istringstream(const string &, ios_base::openmode = ios_base::in);
    ~basic_istringstream() override;
    stringbuf *rdbuf() const;
    string str() const;
    void str(const string &);
    stringbuf _Stringbuffer;
};
template <class _Elem, class _Traits, class _Alloc> class basic_ostringstream;
template <> class IMP basic_ostringstream<char, char_traits<char>, allocator<char>> : public ostream {
public:
    explicit basic_ostringstream(ios_base::openmode = ios_base::out);
    explicit basic_ostringstream(const string &, ios_base::openmode = ios_base::out);
    ~basic_ostringstream() override;
    stringbuf *rdbuf() const;
    string str() const;
    void str(const string &);
    stringbuf _Stringbuffer;
};
template <class _Elem, class _Traits, class _Alloc> class basic_stringstream;
template <> class IMP basic_stringstream<char, char_traits<char>, allocator<char>> : public iostream {
public:
    explicit basic_stringstream(ios_base::openmode = ios_base::in | ios_base::out);
    explicit basic_stringstream(const string &, ios_base::openmode = ios_base::in | ios_base::out);
    ~basic_stringstream() override;
    stringbuf *rdbuf() const;
    string str() const;
    void str(const string &);
    stringbuf _Stringbuffer;
};
typedef basic_istringstream<char, char_traits<char>, allocator<char>> istringstream;
typedef basic_ostringstream<char, char_traits<char>, allocator<char>> ostringstream;
typedef basic_stringstream<char, char_traits<char>, allocator<char>> stringstream;

template <class _Elem, class _Traits> class basic_filebuf;
template <> class IMP basic_filebuf<char, char_traits<char>> : public streambuf {
public:
    basic_filebuf(FILE * = 0);
    ~basic_filebuf() override;
    enum _Initfl { _Newfl, _Openfl, _Closefl };
    bool is_open() const;
    basic_filebuf *open(const char *, ios_base::openmode PROT);
    basic_filebuf *open(const wchar_t *, ios_base::openmode PROT);
    basic_filebuf *close();
protected:
#if !VC6
    void _Lock() override;
    void _Unlock() override;
#endif
    int overflow(int = -1) override;
    int pbackfail(int = -1) override;
    int underflow() override;
    int uflow() override;
    streampos seekoff(streamoff, ios_base::seekdir, ios_base::openmode = ios_base::in | ios_base::out) override;
    streampos seekpos(streampos, ios_base::openmode = ios_base::in | ios_base::out) override;
    streambuf *setbuf(char *, streamsize) override;
    int sync() override;
    void imbue(const locale &) override;
    void _Init(FILE *, _Initfl);
    void _Initcvt(codecvt<char, char, _Mbstatet> *);
    bool _Endwrite();
public:
    const codecvt<char, char, _Mbstatet> *_Pcvt;
    char _Mychar;
    bool _Wrotesome;
    _Mbstatet _State;
    bool _Closef;
    FILE *_Myfile;
};
typedef basic_filebuf<char, char_traits<char>> filebuf;

template <class _Elem, class _Traits> class basic_ifstream;
template <> class IMP basic_ifstream<char, char_traits<char>> : public istream {
public:
    basic_ifstream();
    explicit basic_ifstream(const char *, ios_base::openmode = ios_base::in PROT);
    explicit basic_ifstream(FILE *);
    ~basic_ifstream() override;
    filebuf *rdbuf() const;
    bool is_open() const;
    void open(const char *, ios_base::openmode = ios_base::in PROT);
    void close();
    filebuf _Filebuffer;
};
template <class _Elem, class _Traits> class basic_ofstream;
template <> class IMP basic_ofstream<char, char_traits<char>> : public ostream {
public:
    basic_ofstream();
    explicit basic_ofstream(const char *, ios_base::openmode = ios_base::out PROT);
    explicit basic_ofstream(FILE *);
    ~basic_ofstream() override;
    filebuf *rdbuf() const;
    bool is_open() const;
    void open(const char *, ios_base::openmode = ios_base::out PROT);
    void close();
    filebuf _Filebuffer;
};
template <class _Elem, class _Traits> class basic_fstream;
template <> class IMP basic_fstream<char, char_traits<char>> : public iostream {
public:
    basic_fstream();
    explicit basic_fstream(const char *, ios_base::openmode = ios_base::in | ios_base::out PROT);
    explicit basic_fstream(FILE *);
    ~basic_fstream() override;
    filebuf *rdbuf() const;
    bool is_open() const;
    void open(const char *, ios_base::openmode = ios_base::in | ios_base::out PROT);
    void close();
    filebuf _Filebuffer;
};
typedef basic_ifstream<char, char_traits<char>> ifstream;
typedef basic_ofstream<char, char_traits<char>> ofstream;
typedef basic_fstream<char, char_traits<char>> fstream;
#endif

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

#if MSVCP <= 71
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
#if !VC6
    virtual obuf_it do_put(obuf_it, ios_base &, char, long long) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, unsigned long long) const;
#endif
    virtual obuf_it do_put(obuf_it, ios_base &, char, double) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, long double) const;
    virtual obuf_it do_put(obuf_it, ios_base &, char, const void *) const;
};
}

#ifndef DLLBUF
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
#if MSVCP <= 71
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

static const char *text(stringbuf_t &b) { return b.str(); }
static const char *text(ostringstream_t &s) { return s.str(); }
static const char *text(stringstream_t &s) { return s.str(); }
static void reset(stringbuf_t &b) { b.reset(); }
static bool noconv(ofstream_t &f) { return f._Fb.noconv(); }
#else
/* -DDLLBUF: the DLL's buffers and streams themselves */
typedef std::stringbuf stringbuf_t;
typedef std::istringstream istringstream_t;
typedef std::ostringstream ostringstream_t;
typedef std::stringstream stringstream_t;
typedef std::ifstream ifstream_t;
typedef std::ofstream ofstream_t;

/* the text of the std::string str() gives, kept until four more are asked for */
template <class T> static const char *text(T &x)
{
    static char b[4][256];
    static int n;
    char *d = b[n++ & 3];
    std::string s = x.str();
    const char *p = s.c_str();
    size_t i = 0;
    for (; p[i] && i < 255; i++) d[i] = p[i];
    d[i] = 0;
    return d;
}
static void reset(stringbuf_t &b) { b.str(std::string()); }
static bool noconv(ofstream_t &f) { return !f._Filebuffer._Pcvt; }
#endif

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
    check_text(text(sb), "42 -7 3.5 1 textc\n", "cout with another buffer: int, char, double, bool, const char *, endl");
    reset(sb);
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
    check_text(text(sb), "ff 0XFF ***255 255*** -***12|***ab|\n", "hex, showbase, uppercase, width, fill, left, internal");
    check(o.width() == 0, "the width goes back to 0 after each insertion");
    reset(sb);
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
    check_text(text(sb), "3.14 1.234e+03 1e+20 0.3 0.5 2.25 +5 +1.5", "fixed, scientific, precision, float, showpos, ends");
    reset(sb);
    o << std::boolalpha << false << ' ' << true << ' ';
    o.unsetf(ios_base::boolalpha);
    o << (short)-5 << ' ' << (unsigned short)65535 << ' ' << 4000000000u << ' ' << -2147483647L - 1 << ' '
#if !VC6
      << 18446744073709551615ull << ' ' << -9223372036854775807ll - 1 << ' '
#endif
      << (const void *)0x1234;
    o.put('!').write("xyz", 2).flush();
#if VC6
    check_text(text(sb), "false true -5 65535 4000000000 -2147483648 00001234!xy",
               "boolalpha, short, unsigned, long, a pointer, put, write");
#elif defined _M_IX86
    check_text(text(sb), "false true -5 65535 4000000000 -2147483648 18446744073709551615 -9223372036854775808 00001234!xy",
               "boolalpha, short, unsigned, long, 64-bit, a pointer, put, write");
#else
    check_text(text(sb),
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
    check_text(text(os), "x=12, y=2.5", "an ostringstream on its own buffer (basic_ostream's constructor, virtual base)");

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
#if VC6
    long ll = 0;
#else
    long long ll = 0;
#endif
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
    check_text(text(ss), "7 8 nine", "and its text");
}

static void files()
{
    {
        ofstream_t f("tcppio.txt");
        check(f.good() && noconv(f), "ofstream: opened by _Fiopen; codecvt<char,char,_Mbstatet> needs no conversion");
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
    check(np.decimal_point() == '.' && np.thousands_sep() == ',' && same(tn.c_str(), "true") && tn.size() == 4,
          "numpunct<char>: decimal point, separator, truename (a std::string)");
    size_t id1 = std::ctype<char>::id, id2 = std::numpunct<char>::id, id3 = std::codecvt<char, char, _Mbstatet>::id;
    check(id1 && id2 && id3 && id1 != id2 && id2 != id3 && id1 < c._Ptr->_Facetcount, "locale::id: a number each");
    stringbuf_t sb;
    const std::num_put<char, std::obuf_it> &npu = std::use_facet<std::num_put<char, std::obuf_it>>(c);
    std::obuf_it it = npu.put(std::obuf_it(&sb), std::cout, ' ', 77L);
    it = npu.put(it, std::cout, ' ', 2.5);
    npu.put(it, std::cout, ' ', false);
    check_text(text(sb), "772.50", "num_put<char>: do_put for long, double and bool, by its vtable");
    std::locale old = std::locale::global(c);
    std::string nm = old.name();
    check(old == c && same(nm.c_str(), "C"), "locale::global: the old one back, named \"C\"");
}

static void failures()
{
    istringstream_t is("zz");
    int got = 0, n = 0;
    try {
        is.exceptions(std::ios_base::failbit);
        is >> n;
    } catch (std::ios_base::failure &e) {
        got = e.what() != 0;
    }
    check(got && is.fail(), "exceptions(failbit): a failed read throws ios_base::failure");
    const char *what = 0;
    try {
        istringstream_t bad("");
        bad.exceptions(std::ios_base::eofbit);
        bad.get();
    } catch (std::exception &e) {
        what = e.what();
    }
    check(what && same(what, "ios_base::eofbit set"), "exceptions(eofbit): caught as std::exception, its what()");
#if MSVCP >= 100
    what = 0;
    try {
        std::_Xlength_error("vector too long");
    } catch (std::length_error &e) {
        what = e.what();
    }
    check(what && same(what, "vector too long"), "_Xlength_error: std::length_error with the words given");
    what = 0;
    try {
        std::_Xout_of_range("invalid vector subscript");
    } catch (std::logic_error &e) {
        what = e.what();
    }
    check(what && same(what, "invalid vector subscript"), "_Xout_of_range: caught by its base, std::logic_error");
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

#if VC6
/* a program's own stream buffer: its vtable as Visual C++ 6 lays it out (no _Lock) */
class upper_buf : public std::streambuf {
public:
    upper_buf() : n(0) {}
    char b[32];
    int n;
protected:
    int overflow(int c) override
    {
        if (c != -1 && n < 31) b[n++] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c), b[n] = 0;
        return c;
    }
};

/* what is Visual C++ 6's own: no lock, _Stdstr last, the copy-on-write std::string,
 * facets counted inline, a program's buffer called by the slots it has */
static void v60()
{
    std::ostream &o = std::cout;
    check(sizeof(std::ios_base) == 40 && (char *)&o._Mystate - (char *)static_cast<std::ios_base *>(&o) == 4 &&
              (char *)&o._Stdstr - (char *)static_cast<std::ios_base *>(&o) == 36 && sizeof(std::ios) == 52,
          "ios_base: Visual C++ 6's layout, _Stdstr after the locale");
    istringstream_t is("abc");
    std::streambuf *sb = is.rdbuf();
    check((char *)&sb->_Gfirst - (char *)sb == 4 && sb->_IGfirst == &sb->_Gfirst && sb->sgetc() == 'a',
          "basic_streambuf: the pointers straight after the vtable");
#ifdef DLLBUF
    std::string s = is.str();
    check(s._Ptr && ((unsigned char *)s._Ptr)[-1] == 0 && s._Len == 3 && s._Res >= 31 && same(s.c_str(), "abc"),
          "str(): a copy-on-write string of its own (count 0, room for 31)");
    std::ostringstream e;
    std::string none = e.str();
    check(!none._Ptr && none.size() == 0 && same(none.c_str(), ""), "str() of nothing: no text, _Nullstr");
#endif
    std::locale c = std::locale::classic();
    std::ctype<char> &ct = const_cast<std::ctype<char> &>(std::use_facet<std::ctype<char>>(c));
    size_t r = ct._Refs;
    ct._Incref();
    bool up = ct._Refs == r + 1;
    check(up && ct._Decref() == 0 && ct._Refs == r && ct.tolower('Q') == 'q', "facet: _Incref, _Decref on _Refs");
    upper_buf ub;
    std::ostream uo(&ub);
    uo << "hi " << 42 << std::endl;
    check(same(ub.b, "HI 42\n") && uo.good(), "an ostream on the program's buffer: overflow by Visual C++ 6's slot");
#ifdef DLLBUF
    std::istringstream ns("x 5");
    std::streampos p = ns.rdbuf()->pubseekoff(2, std::ios_base::beg, std::ios_base::in);
    int five = 0;
    ns >> five;
    check((streamoff)p == 2 && five == 5, "pubseekoff with Visual C++ 6's seekdir enum");
#endif
}
#endif

#ifdef DLLBUF
/* the DLL's own buffers and streams: their layouts, the members the checks above do
 * not reach, and the deleting destructor through the virtual base */
static void dllbuf()
{
    using std::ios_base;
    std::istringstream is(std::string("5 6"));
    std::ostringstream os;
    std::stringstream ss;
    const int lk = VC6 ? 0 : 4;          /* Visual C++ 6: no lock in basic_streambuf */
    check(sizeof(std::stringbuf) == 68 + lk && (char *)&is._Stringbuffer - (char *)&is == 8 &&
              (char *)&os._Stringbuffer - (char *)&os == 4 && (char *)&ss._Stringbuffer - (char *)&ss == 12 &&
              (char *)static_cast<std::ios *>(&is) - (char *)&is == 76 + lk &&
              (char *)static_cast<std::ios *>(&ss) - (char *)&ss == 80 + lk,
          "basic_stringbuf and the string streams: Visual C++ 2008's sizes, the buffer before the virtual base");
    check(sizeof(std::filebuf) == (MSVCP <= 71 ? 76 : 80) + lk && sizeof(std::fstream) == 12 + sizeof(std::filebuf) + 52,
          "basic_filebuf and basic_fstream: their sizes");
    int a = 0, b = 0;
    is >> a >> b;
    check(a == 5 && b == 6 && is.rdbuf() == &is._Stringbuffer && is.eof(), "istringstream from a std::string, rdbuf()");
    is.clear(0, false);
    is.str(std::string("17"));
    is >> a;
    check(a == 17 && !is.fail(), "istringstream::str(string): the new text read");

    std::stringbuf in(std::string("hello world"), ios_base::in);
    streamoff at = in.pubseekoff(6, ios_base::beg, ios_base::in);
    check(at == 6 && in.sgetc() == 'w' && in.sputc('x') == -1 && in.sputbackc('x') == -1,
          "stringbuf(in): seekoff, sgetc, no writing, no changing putback");
    check(in.sputbackc(' ') == ' ' && in.sgetc() == ' ', "stringbuf: putback of the character before");
    std::stringbuf c(std::string("abc"), ios_base::in | ios_base::out | ios_base::ate);
    c.sputc('d');
    check_text(text(c), "abcd", "stringbuf(in|out|ate): writing at the end");
    streamoff p = c.pubseekpos(std::streampos(1), ios_base::out);
    c.sputc('X');
    check(p == 1 && c.sgetc() == 'a', "stringbuf::seekpos on the write position only");
    check_text(text(c), "aXcd", "and the write lands there");
    for (int i = 0; i < 100; i++) c.sputc((char)('0' + i % 10));
    std::string big = c.str();
    check(big.size() == 102 && c._Seekhigh && (c._Mystate & 1), "stringbuf: grown past its first buffer");
    c.str(std::string("new"));
    check(c.sgetc() == 'n' && same(text(c), "new"), "stringbuf::str(string): replaced");

    std::ostringstream *hp = new std::ostringstream;
    *hp << 42 << " on the heap";
    check_text(text(*hp), "42 on the heap", "an ostringstream made with new");
    delete hp;                                          /* the deleting destructor, through basic_ios's vtable */
    check(true, "and deleted through its virtual destructor");

    std::filebuf fb;
    check(!fb.is_open() && fb.open("tcppio2.txt", ios_base::out | ios_base::trunc) == &fb && fb.is_open(),
          "filebuf::open, is_open");
    check(fb.sputn("hello\n", 6) == 6 && fb.close() == &fb && !fb.is_open() && !fb.close(), "filebuf: written, closed");
    fb.open("tcppio2.txt", ios_base::in);
    int h = fb.sgetc();
    streamoff two = fb.pubseekoff(2, ios_base::beg, ios_base::in);
    check(h == 'h' && two == 2 && fb.sbumpc() == 'l' && fb.sputbackc('l') == 'l' && fb.sbumpc() == 'l',
          "filebuf: underflow, seekoff, uflow, pbackfail");
    fb.close();

    {
        std::fstream fs("tcppio3.txt", ios_base::in | ios_base::out | ios_base::trunc);
        fs << 12 << ' ' << 34;
        fs.flush();
        fs.rdbuf()->pubseekoff(0, ios_base::beg, ios_base::in | ios_base::out);
        a = b = 0;
        fs >> a >> b;
        check(fs.is_open() && a == 12 && b == 34 && fs.rdbuf() == &fs._Filebuffer, "fstream: written, sought, read back");
        fs.close();
        check(!fs.is_open() && !fs.fail(), "fstream::close");
        fs.close();
        check(fs.fail(), "a second close: failbit");
    }
    std::ifstream none("no/such/file.txt");
    check(none.fail() && !none.is_open(), "ifstream on a missing file: failbit");
    FILE *f = fopen("tcppio2.txt", "r");
    {
        std::ifstream g(f);
        char line[16];
        g.getline(line, sizeof line);
        check(same(line, "hello") && g.is_open(), "ifstream on a FILE from msvcr's fopen");
    }
    check(fclose(f) == 0, "which it leaves open");
}
#endif

extern "C" void start()
{
#ifdef DLLBUF
    dllbuf();
#endif
#if LOCKED
    v100();
#endif
#if VC6
    v60();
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
