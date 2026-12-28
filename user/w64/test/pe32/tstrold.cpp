/* tstrold: a program on the std::basic_string that Visual C++ 2003, 2005 and 2008 export
 * from msvcp71.dll, msvcp80.dll and msvcp90.dll (tools/petest.c builds it as t32str71.exe,
 * t32str80.exe and t32str90.exe for x86, and t64str90.exe for x64), and Visual C++ 6's
 * from msvcp60.dll on msvcrt.dll (-DMSVCP=60, t32str60.exe: a copy-on-write string of
 * 16 bytes, its own class below).  Built with clang++
 * for the MSVC ABI with no C++ library: basic_string is declared here by the name, layout
 * and members those headers give it (an allocator byte, the 16-byte buffer or pointer,
 * _Mysize, _Myres), every member imported, so each call goes to the DLL; the def file of
 * each build is the names the object imports.  Visual C++ 2003's wchar_t was unsigned
 * short (/Zc:wchar_t- by default), so t32str71 uses that for the wide string.  Each check
 * prints a line; the last, "t32str90: N passed, M failed".
 * SPDX-License-Identifier: MIT */
#define IMP __declspec(dllimport)
#ifdef _M_IX86
#define BITS "t32str"
#else
#define BITS "t64str"
#endif
#define STR_(x) #x
#define STR(x) STR_(x)
#define NAME BITS STR(MSVCP)
#if MSVCP == 71 || MSVCP == 60
typedef unsigned short wch;
#else
typedef wchar_t wch;
#endif

typedef decltype(sizeof 0) size_t;

extern "C" {
IMP void __stdcall ExitProcess(unsigned);
IMP void *__stdcall GetStdHandle(unsigned);
IMP int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
IMP void *__cdecl malloc(size_t);
IMP void __cdecl free(void *);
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
void *operator new(size_t n) { return malloc(n); }
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

#ifdef _M_IX86
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.long 0, 0\n.text\n");
#else
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.quad 0, 0\n.text\n");
#endif

struct peek;
namespace std {
class exception {
public:
    virtual ~exception();
    virtual const char *what() const;
private:
    const char *w;
    int f;
};
class logic_error : public exception {};
class length_error : public logic_error {};
class out_of_range : public logic_error {};

template <class E> struct char_traits {};
template <class T> class allocator {};

#if MSVCP == 60
/* <xstring> of Visual C++ 6: copy on write; _Ptr one element into its block, the byte
 * before it the count of the other strings sharing it; pointers for iterators; every
 * constructor takes the allocator */
template <class E, class Tr = char_traits<E>, class A = allocator<E>>
class basic_string {
    friend struct ::peek;
public:
    typedef size_t size_type;
    typedef E *iterator;
    typedef const E *const_iterator;
    static const size_type npos;
    explicit basic_string(const A & = A());
    basic_string(const basic_string &);
    basic_string(const basic_string &, size_type, size_type, const A & = A());
    basic_string(const E *, size_type, const A & = A());
    basic_string(const E *, const A & = A());
    basic_string(size_type, E, const A & = A());
    basic_string(const_iterator, const_iterator, const A & = A());
    ~basic_string();
    basic_string &operator=(const basic_string &);
    basic_string &operator=(const E *);
    basic_string &operator=(E);
    basic_string &operator+=(const basic_string &);
    basic_string &operator+=(const E *);
    basic_string &operator+=(E);
    basic_string &append(const basic_string &);
    basic_string &append(const basic_string &, size_type, size_type);
    basic_string &append(const E *, size_type);
    basic_string &append(const E *);
    basic_string &append(size_type, E);
    basic_string &append(const_iterator, const_iterator);
    basic_string &assign(const basic_string &);
    basic_string &assign(const basic_string &, size_type, size_type);
    basic_string &assign(const E *, size_type);
    basic_string &assign(const E *);
    basic_string &assign(size_type, E);
    basic_string &assign(const_iterator, const_iterator);
    basic_string &insert(size_type, const basic_string &);
    basic_string &insert(size_type, const basic_string &, size_type, size_type);
    basic_string &insert(size_type, const E *, size_type);
    basic_string &insert(size_type, const E *);
    basic_string &insert(size_type, size_type, E);
    iterator insert(iterator, E = E());
    void insert(iterator, size_type, E);
    void insert(iterator, const_iterator, const_iterator);
    basic_string &erase(size_type = 0, size_type = npos);
    iterator erase(iterator);
    iterator erase(iterator, iterator);
    basic_string &replace(size_type, size_type, const basic_string &);
    basic_string &replace(size_type, size_type, const basic_string &, size_type, size_type);
    basic_string &replace(size_type, size_type, const E *, size_type);
    basic_string &replace(size_type, size_type, const E *);
    basic_string &replace(size_type, size_type, size_type, E);
    basic_string &replace(iterator, iterator, const basic_string &);
    basic_string &replace(iterator, iterator, const E *, size_type);
    basic_string &replace(iterator, iterator, const E *);
    basic_string &replace(iterator, iterator, size_type, E);
    basic_string &replace(iterator, iterator, const_iterator, const_iterator);
    iterator begin();
    const_iterator begin() const;
    iterator end();
    const_iterator end() const;
    E &at(size_type);
    const E &at(size_type) const;
    E &operator[](size_type);
    const E &operator[](size_type) const;
    const E *c_str() const;
    const E *data() const;
    size_type length() const;
    size_type size() const;
    size_type max_size() const;
    void resize(size_type, E);
    void resize(size_type);
    size_type capacity() const;
    void reserve(size_type = 0);
    bool empty() const;
    size_type copy(E *, size_type, size_type = 0) const;
    void swap(basic_string &);
#define FINDS(f)                                                                                                       \
    size_type f(const basic_string &, size_type = 0) const;                                                            \
    size_type f(const E *, size_type, size_type) const;                                                                \
    size_type f(const E *, size_type = 0) const;                                                                       \
    size_type f(E, size_type = 0) const;
    FINDS(find) FINDS(rfind) FINDS(find_first_of) FINDS(find_last_of) FINDS(find_first_not_of) FINDS(find_last_not_of)
    basic_string substr(size_type = 0, size_type = npos) const;
    int compare(const basic_string &) const;
    int compare(size_type, size_type, const basic_string &) const;
    int compare(size_type, size_type, const basic_string &, size_type, size_type) const;
    int compare(const E *) const;
    int compare(size_type, size_type, const E *) const;
    int compare(size_type, size_type, const E *, size_type) const;
private:
    void _Copy(size_type);
    void _Eos(size_type);
    void _Freeze();
    bool _Grow(size_type, bool = false);
    static const E *_Nullstr();
    static size_type _Pdif(const E *, const E *);
    static const E *_Psum(const E *, size_type);
    static E *_Psum(E *, size_type);
    unsigned char &_Refcnt(const E *);
    void _Split();
    void _Tidy(bool = false);
public:
    char _Alval;
    E *_Ptr;
    size_type _Len, _Res;
};
#else
/* <xstring> of Visual C++ 2003 to 2008 (release: no iterator debugging) */
template <class E, class Tr = char_traits<E>, class A = allocator<E>>
class basic_string {
public:
    typedef size_t size_type;
    static const size_type npos;
    basic_string();
    basic_string(const E *);
    basic_string(const E *, size_type);
    basic_string(const basic_string &);
    basic_string(const basic_string &, size_type, size_type);
    basic_string(size_type, E);
    ~basic_string();
    basic_string &operator=(const basic_string &);
    basic_string &operator=(const E *);
    basic_string &operator=(E);
    basic_string &operator+=(const basic_string &);
    basic_string &operator+=(const E *);
    basic_string &operator+=(E);
    basic_string &append(const basic_string &);
    basic_string &append(const basic_string &, size_type, size_type);
    basic_string &append(const E *, size_type);
    basic_string &append(const E *);
    basic_string &append(size_type, E);
    basic_string &assign(const basic_string &);
    basic_string &assign(const basic_string &, size_type, size_type);
    basic_string &assign(const E *, size_type);
    basic_string &assign(const E *);
    basic_string &assign(size_type, E);
    basic_string &insert(size_type, const basic_string &);
    basic_string &insert(size_type, const basic_string &, size_type, size_type);
    basic_string &insert(size_type, const E *, size_type);
    basic_string &insert(size_type, const E *);
    basic_string &insert(size_type, size_type, E);
    basic_string &erase(size_type = 0, size_type = npos);
    basic_string &replace(size_type, size_type, const basic_string &);
    basic_string &replace(size_type, size_type, const basic_string &, size_type, size_type);
    basic_string &replace(size_type, size_type, const E *, size_type);
    basic_string &replace(size_type, size_type, const E *);
    basic_string &replace(size_type, size_type, size_type, E);
#define FINDS(f)                                                                                                       \
    size_type f(const basic_string &, size_type) const;                                                                \
    size_type f(const E *, size_type, size_type) const;                                                                \
    size_type f(const E *, size_type) const;                                                                           \
    size_type f(E, size_type) const;
    FINDS(find) FINDS(rfind) FINDS(find_first_of) FINDS(find_last_of) FINDS(find_first_not_of) FINDS(find_last_not_of)
    int compare(const basic_string &) const;
    int compare(size_type, size_type, const basic_string &) const;
    int compare(size_type, size_type, const basic_string &, size_type, size_type) const;
    int compare(const E *) const;
    int compare(size_type, size_type, const E *) const;
    int compare(size_type, size_type, const E *, size_type) const;
    const E *c_str() const;
    const E *data() const;
    size_type size() const;
    size_type length() const;
    size_type capacity() const;
    size_type max_size() const;
    bool empty() const;
    void reserve(size_type = 0);
    void resize(size_type);
    void resize(size_type, E);
    void swap(basic_string &);
    basic_string substr(size_type = 0, size_type = npos) const;
    size_type copy(E *, size_type, size_type = 0) const;
    E &at(size_type);
    const E &at(size_type) const;
    E &operator[](size_type);
    const E &operator[](size_type) const;
    void push_back(E);
protected:
    void _Tidy(bool = false, size_type = 0);
    bool _Grow(size_type, bool = false);
    void _Copy(size_type, size_type);
    void _Eos(size_type);
    bool _Inside(const E *);
public:
    char _Alval;
    union {
        E _Buf[16 / sizeof(E)];
        E *_Ptr;
    } _Bx;
    size_type _Mysize, _Myres;
};
#endif
template <class E, class Tr, class A>
basic_string<E, Tr, A> operator+(const basic_string<E, Tr, A> &, const basic_string<E, Tr, A> &);
template <class E, class Tr, class A> basic_string<E, Tr, A> operator+(const basic_string<E, Tr, A> &, const E *);
template <class E, class Tr, class A> basic_string<E, Tr, A> operator+(const E *, const basic_string<E, Tr, A> &);
template <class E, class Tr, class A> bool operator==(const basic_string<E, Tr, A> &, const basic_string<E, Tr, A> &);
template <class E, class Tr, class A> bool operator==(const basic_string<E, Tr, A> &, const E *);
template <class E, class Tr, class A> bool operator==(const E *, const basic_string<E, Tr, A> &);
template <class E, class Tr, class A> bool operator!=(const basic_string<E, Tr, A> &, const basic_string<E, Tr, A> &);
template <class E, class Tr, class A> bool operator<(const basic_string<E, Tr, A> &, const basic_string<E, Tr, A> &);

extern template class IMP basic_string<char>;
extern template class IMP basic_string<wch>;
typedef basic_string<char> string;
typedef basic_string<wch> wstring;
#define FREE(E)                                                                                                        \
    extern template IMP basic_string<E> operator+(const basic_string<E> &, const basic_string<E> &);                   \
    extern template IMP basic_string<E> operator+(const basic_string<E> &, const E *);                                 \
    extern template IMP basic_string<E> operator+(const E *, const basic_string<E> &);                                 \
    extern template IMP bool operator==(const basic_string<E> &, const basic_string<E> &);                             \
    extern template IMP bool operator==(const basic_string<E> &, const E *);                                           \
    extern template IMP bool operator==(const E *, const basic_string<E> &);                                           \
    extern template IMP bool operator!=(const basic_string<E> &, const basic_string<E> &);                             \
    extern template IMP bool operator<(const basic_string<E> &, const basic_string<E> &);
FREE(char)
FREE(wch)
}

#if MSVCP == 60
/* the private members, as the inline code of Visual C++ 6's header reaches them */
struct peek {
    static void tidy(std::string &s, bool b) { s._Tidy(b); }
    static bool grow(std::string &s, size_t n, bool trim) { return s._Grow(n, trim); }
    static void eos(std::string &s, size_t n) { s._Eos(n); }
    static void copy(std::string &s, size_t n) { s._Copy(n); }
    static void freeze(std::string &s) { s._Freeze(); }
    static void split(std::string &s) { s._Split(); }
    static unsigned char &refcnt(std::string &s) { return s._Refcnt(s._Ptr); }
    static const char *nullstr() { return std::string::_Nullstr(); }
    static size_t pdif(const char *a, const char *b) { return std::string::_Pdif(a, b); }
    static const char *psum(const char *p, size_t n) { return std::string::_Psum(p, n); }
    static char *psum(char *p, size_t n) { return std::string::_Psum(p, n); }
};
#define MYRES(s) (s)._Res
#define ZERO ((size_t)0)        /* 0 alone could be an iterator too */
#else
/* the protected members, as a class of the program's might reach them */
struct mystring : std::string {
    void tidy(bool b, size_t n) { _Tidy(b, n); }
    bool grow(size_t n, bool trim) { return _Grow(n, trim); }
    void eos(size_t n) { _Eos(n); }
    bool inside(const char *p) { return _Inside(p); }
};
#define MYRES(s) (s)._Myres
#define ZERO 0
#endif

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

static bool wsame(const wch *a, const char *b)
{
    if (!a) return false;
    while (*a && *a == (wch)(unsigned char)*b) a++, b++;
    return *a == (wch)(unsigned char)*b;
}

static void check(bool ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    put("\n");
}

static void check_text(const std::string &s, const char *want, const char *what)
{
    size_t n = 0;
    while (want[n]) n++;
    bool ok = same(s.c_str(), want) && s.size() == n;
    check(ok, what);
    if (!ok) {
        put("    \"");
        put(s.c_str());
        put("\" (\"");
        put(want);
        put("\")\n");
    }
}

static void put_number(size_t n)
{
    char b[24], *p = b + 23;
    *p = 0;
    do *--p = (char)('0' + n % 10), n /= 10;
    while (n);
    put(p);
}

#if MSVCP == 60
static unsigned char rc(const std::string &s) { return ((const unsigned char *)s._Ptr)[-1]; }

static void layout()
{
    std::string e, s("abc");
    check(sizeof s == 16, "sizeof(std::string): the allocator, _Ptr, _Len, _Res");
    check(!e._Ptr && !e._Len && !e._Res && e.c_str() == peek::nullstr() && !e.c_str()[0],
          "an empty string: no memory, c_str is _Nullstr");
    check(s._Ptr && s._Len == 3 && s._Res == 31 && same(s._Ptr, "abc") && s.c_str() == s._Ptr && rc(s) == 0,
          "a string: its own block, _Res 31, nobody sharing (the byte before _Ptr 0)");
    std::wstring w;
    check(!w._Ptr && w.c_str()[0] == 0 && w.size() == 0, "an empty wide string: no memory");
    check(std::string::npos == (size_t)-1 && s.max_size() == 0xfffffffdu && w.max_size() == 0x7ffffffdu,
          "npos: imported, all ones; max_size: the allocator's less 2");
}

/* copy on write: copies share, an edit takes a copy of its own, a writable
 * element freezes the text so no copy shares it */
static void sharing()
{
    std::string s("shared text");
    {
        std::string t(s), u;
        u = s;
        check(t._Ptr == s._Ptr && u._Ptr == s._Ptr && rc(s) == 2, "a copy and an assignment share the text: count 2");
        t += "!";
        check(t._Ptr != s._Ptr && rc(s) == 1 && same(t.c_str(), "shared text!") && same(s.c_str(), "shared text"),
              "an edit of a copy: its own text, the count down");
    }
    check(rc(s) == 0, "the copies gone: the count back to 0");
    std::string p(s, 0, 6);
    check(p._Ptr != s._Ptr && same(p.c_str(), "shared"), "a part is never shared");
    {
        std::string a(s), b(s);
        b.at(0) = 'S';
        check(same(s.c_str(), "shared text") && same(b.c_str(), "Shared text") && rc(b) == 255 && rc(s) == 1,
              "at on a shared text: a copy of its own, frozen");
        a[1] = 'H';
        check(same(s.c_str(), "shared text") && same(a.c_str(), "sHared text") && rc(s) == 0,
              "operator[]: the same");
        std::string c(b);
        check(c._Ptr != b._Ptr && same(c.c_str(), "Shared text"), "a frozen text is copied, not shared");
        a.erase(0, 1);
        std::string d(s);
        d.erase(5);
        check(same(d.c_str(), "share") && same(s.c_str(), "shared text") && d._Ptr != s._Ptr, "erase of a shared text");
        std::string f(s);
        f.swap(c);
        check(same(f.c_str(), "Shared text") && same(c.c_str(), "shared text") && c._Ptr == s._Ptr, "swap");
    }
    std::string g("x");
    g = "";
    check(!g._Ptr && g.empty(), "assigning nothing: the memory freed");
    std::string h("abc");
    h.erase();
    check(h._Ptr && h._Len == 0 && h._Res == 31, "erase(): the memory kept");
    const std::string k("const");
    check(k[1] == 'o' && k.at(4) == 't' && rc(k) == 0 && *k.end() == 0 && k.end() - k.begin() == 5,
          "the const members freeze nothing");
}

static void iterators()
{
    const char text[] = "iterators";
    std::string s(text + 2, text + 6);
    check_text(s, "erat", "basic_string(first, last)");
    s.append(text, text + 2).assign(s.begin(), s.end() - 1);
    check_text(s, "erati", "append(first, last), assign(first, last)");
    char *p = s.insert(s.begin() + 1, 'Z');
    check(*p == 'Z' && p == s.begin() + 1 && rc(s) == 255, "insert(it, char): the place returned, frozen");
    check_text(s, "eZrati", "  the text");
    s.insert(s.end(), 2, '!');
    s.insert(s.begin(), text, text + 3);
    check_text(s, "iteeZrati!!", "insert(it, count, char), insert(it, first, last)");
    p = s.erase(s.begin() + 3);
    check(*p == 'Z', "erase(it): the next one returned");
    p = s.erase(s.begin(), s.begin() + 2);
    check_text(s, "eZrati!!", "erase(first, last)");
    s.replace(s.begin(), s.begin() + 2, "<>").replace(s.end() - 2, s.end(), 3, '.');
    check_text(s, "<>rati...", "replace(first, last, ptr), replace(first, last, count, char)");
    s.replace(s.begin() + 2, s.begin() + 3, std::string("##")).replace(s.begin(), s.begin() + 1, text, 4);
    s.replace(s.end() - 3, s.end(), text + 5, text + 9);
    check_text(s, "iter>##atitors", "replace(first, last, string / ptr+count / first2, last2)");
}

static void inner()
{
    std::string m("abcdef");
    check(peek::grow(m, 100, false) && m._Res >= 100 && same(m.c_str(), "abcdef"), "_Grow: more room, the text kept");
    peek::eos(m, 3);
    check(same(m.c_str(), "abc") && m.size() == 3, "_Eos: the end moved");
    peek::copy(m, 40);
    check(m._Res == 63 && same(m.c_str(), "abc"), "_Copy(40): a new block of 40 | 31");
    std::string n(m);
    peek::split(n);
    check(n._Ptr != m._Ptr && rc(m) == 0 && same(n.c_str(), "abc"), "_Split: a shared text made its own");
    peek::refcnt(m) = 3;
    check(rc(m) == 3, "_Refcnt: the byte before _Ptr");
    peek::refcnt(m) = 0;
    peek::freeze(m);
    check(rc(m) == 255, "_Freeze");
    check(peek::psum(m._Ptr, 2) == m._Ptr + 2 && !peek::psum((const char *)0, 2) && peek::pdif(m._Ptr + 3, m._Ptr) == 3,
          "_Psum, _Pdif");
    peek::tidy(m, true);
    check(!m._Ptr && !m._Len && !m._Res, "_Tidy(true): the block freed");
}
#else
static void layout()
{
    std::string s("abc");
    const char *raw = (const char *)&s;
    check(sizeof s == 3 * sizeof(void *) + 16, "sizeof(std::string): the allocator, the buffer, _Mysize, _Myres");
    check(same(raw + sizeof(void *), "abc") && s._Mysize == 3 && s._Myres == 15,
          "a short string: in the buffer after the allocator, _Myres 15");
    check(s.c_str() == raw + sizeof(void *), "c_str of a short string: the buffer itself");
    std::string l("a string longer than the sixteen bytes of the buffer");
    check(l._Myres >= l._Mysize && l._Mysize == 52 && l._Bx._Ptr == l.c_str() && same(l._Bx._Ptr, l.data()),
          "a long string: its own memory through _Bx._Ptr");
    std::wstring w;
    check(w._Myres == 7 && w._Mysize == 0 && w.c_str()[0] == 0, "an empty wide string: _Myres 7, the buffer empty");
    check(std::string::npos == (size_t)-1, "npos: imported, all ones");
}
#endif

static void building()
{
    std::string a, b("hello"), c("hello world", 5), d(b), e(std::string("abcdef"), 2, 3), f(4, 'x');
    check(a.empty() && a.size() == 0 && same(a.c_str(), ""), "basic_string(): empty");
    check_text(b, "hello", "basic_string(const char *)");
    check_text(c, "hello", "basic_string(const char *, size_t)");
    check_text(d, "hello", "basic_string(const basic_string &)");
    check_text(e, "cde", "basic_string(const basic_string &, pos, count)");
    check_text(f, "xxxx", "basic_string(size_t, char)");
    a = "one";
    a += ' ';
    a += "two";
    a += std::string(" three");
    check_text(a, "one two three", "operator= and operator+= (char *, char, string)");
    a.assign("xyz").append(3, '!').append("abc", 2).append(std::string("0123"), 1, 2);
    check_text(a, "xyz!!!ab12", "assign, then append (count+char, ptr+count, string+pos+count)");
    a.assign(a, 3, 3);
    check_text(a, "!!!", "assign from itself, a part of it");
    std::string big;
    for (int i = 0; i < 40; i++) big += (char)('a' + i % 26);
    check(big.size() == 40 && big[39] == 'n' && big.capacity() >= 40, "+= one char at a time past the buffer: it grows");
    big.append(big.c_str() + 30, 10);
    check(big.size() == 50 && same(big.c_str() + 40, "efghijklmn"), "append from inside itself while it grows");
    std::string g("0123456789");
    g.insert(3, "abc").insert(ZERO, 2, '-').insert(g.size(), std::string("end")).insert(5, std::string("XYZW"), 1, 2);
    check_text(g, "--012YZabc3456789end", "insert (ptr, count+char, string, string+pos+count)");
    g.erase(2, 3);
    check_text(g, "--YZabc3456789end", "erase(pos, count)");
    g.erase(12);
    check_text(g, "--YZabc34567", "erase(pos): to the end");
    g.replace(0, 2, "<<<").replace(3, 2, std::string("..")).replace(5, 3, 2, '#').replace(7, 1, "pqrs", 2);
    check_text(g, "<<<..##pq4567", "replace (ptr, string, count+char, ptr+count)");
    g.replace(0, 3, g, 9, 4);
    check_text(g, "4567..##pq4567", "replace with a part of itself");
    std::string h("abc");
#if MSVCP == 60
    h += 'd';          /* Visual C++ 6 had no push_back */
#else
    h.push_back('d');
#endif
    h.resize(6, 'z');
    check_text(h, "abcdzz", "push_back, resize with a char");
    h.resize(2);
    check_text(h, "ab", "resize: shorter");
    h.reserve(100);
    check(h.capacity() >= 100 && same(h.c_str(), "ab"), "reserve: room, the text kept");
    std::string s1("first, and long enough to have its own memory"), s2("second");
    s1.swap(s2);
    check(same(s1.c_str(), "second") && same(s2.c_str(), "first, and long enough to have its own memory"),
          "swap a short string and a long one");
    check_text(s2.substr(7, 3), "and", "substr");
    char buf[8] = { 0 };
    size_t n = s2.copy(buf, 5, 1);
    check(n == 5 && same(buf, "irst,"), "copy(ptr, count, pos)");
    s1.at(0) = 'S';
    check(s1[0] == 'S' && s1.at(1) == 'e' && s1.length() == 6 && s1.max_size() > 1000000, "at, operator[], length");
}

static void searching()
{
    std::string s("one two three two one");
    check(s.find("two", 0) == 4 && s.find("two", 5) == 14 && s.find('e', 0) == 2 && s.find("xyz", 0) == std::string::npos,
          "find (ptr, char; not there: npos)");
    check(s.find(std::string("three"), 0) == 8 && s.find("twofold", 0, 3) == 4 && s.find("", 3) == 3,
          "find (string, ptr+count, empty)");
    check(s.rfind("two", std::string::npos) == 14 && s.rfind('o', 10) == 6 && s.rfind("one", 0) == 0,
          "rfind");
    check(s.find_first_of("wxyz", 0) == 5 && s.find_last_of("nt", std::string::npos) == 19 &&
              s.find_first_not_of("eno ", 0) == 4 && s.find_last_not_of("eno ", std::string::npos) == 15,
          "find_first_of, find_last_of, find_first_not_of, find_last_not_of");
    check(s.find_first_of('t', 0) == 4 && s.find_last_of(std::string("h"), 20) == 9, "the char and string forms");
    std::string a("apple"), b("banana");
    check(a.compare(b) < 0 && b.compare(a) > 0 && a.compare("apple") == 0 && a.compare(1, 3, "ppl") == 0 &&
              a.compare(0, 5, b, 1, 3) > 0 && a.compare(0, 2, std::string("ap")) == 0 && a.compare(0, 3, "apz", 2) > 0,
          "compare in each form");
    check(a + b == "applebanana" && a + "!" == std::string("apple!") && "<" + a == std::string("<apple"),
          "operator+ (string, ptr), operator== (string, ptr)");
    check(a != b && a < b && !(b < a) && "apple" == a, "operator!=, operator<, operator== (ptr, string)");
}

static void wide()
{
    const wch hello[] = { 'h', 'e', 'l', 'l', 'o', 0 }, wor[] = { ' ', 'w', 'o', 'r', 'l', 'd', 0 };
    std::wstring w(hello);
    w += wor;
    w.append(3, (wch)'!');
    check(wsame(w.c_str(), "hello world!!!") && w.size() == 14 && MYRES(w) >= 14, "a wide string: build and grow");
    check(w.find(wor, 0) == 5 && w.rfind((wch)'l', std::wstring::npos) == 9, "a wide string: find, rfind");
    w.replace(0, 5, 2, (wch)'H');
    w.erase(2, 1);
    check(wsame(w.c_str(), "HHworld!!!"), "a wide string: replace, erase");
    std::wstring x(w, 2, 5);
    check(wsame(x.c_str(), "world") && x.compare(w) > 0 && x + w == x + w.c_str(), "a wide string: part, compare, +");
}

#if MSVCP != 60
static void inner()
{
    mystring m;
    m.assign("abcdef");
    check(m.grow(40, false) && m.capacity() >= 40 && same(m.c_str(), "abcdef"), "_Grow: more room, the text kept");
    m.eos(3);
    check(same(m.c_str(), "abc") && m.size() == 3, "_Eos: the end moved");
    check(m.inside(m.c_str() + 1) && !m.inside("abc"), "_Inside");
    m.tidy(true, 2);
    check(m.capacity() == 15 && same(m.c_str(), "ab"), "_Tidy(true, 2): back into the buffer");
}
#endif

static void failures()
{
    bool got = false;
    try {
        std::string s("abc");
        s.at(3);
    } catch (std::out_of_range &e) {
        got = same(e.what(), "invalid string position");
    }
    check(got, "at past the end: std::out_of_range");
    got = false;
    try {
        std::string s("abc");
        s.insert(4, "x");
    } catch (std::out_of_range &) {
        got = true;
    }
    check(got, "insert past the end: std::out_of_range");
    got = false;
    try {
        std::string s;
        s.resize(std::string::npos);
    } catch (std::length_error &e) {
        got = same(e.what(), "string too long");
    }
    check(got, "resize too far: std::length_error");
}

extern "C" void start()
{
    layout();
    building();
#if MSVCP == 60
    sharing();
    iterators();
#endif
    searching();
    wide();
    inner();
    failures();
    put(NAME ": ");
    put_number((size_t)passed);
    put(" passed, ");
    put_number((size_t)failed);
    put(" failed\n");
    ExitProcess((unsigned)failed);
}
