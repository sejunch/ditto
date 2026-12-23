/* t32cxx: a 32-bit program on C++ exceptions (tools/petest.c), the way Visual C++ builds
 * them for x86: _CxxThrowException raises 0xE06D7363 with the object and its ThrowInfo, and
 * each function's frame on the fs:[0] chain has __CxxFrameHandler3 (FuncInfo in eax) find
 * the catch by type, copy the object into it, run the destructors of the frames it unwinds,
 * call the catch block and go on after it.  Checked: catch by value, by reference and of a
 * base class, catch(...), a class with a copy constructor and a destructor, destructors of
 * locals in unwound frames (innermost first), rethrow with "throw;", nested try blocks, a
 * throw inside a catch, int and pointer exceptions, and many throws in a row.
 * Built with clang++ for i686-pc-windows-msvc (no C++ library: just vcruntime's four
 * functions).  It prints a line per check and "t32cxx: N passed, M failed".
 * SPDX-License-Identifier: MIT */
extern "C" {
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
}
/* type_info's vtable, which type descriptors point to: in a Visual C++ build the static part of
 * vcruntime.lib supplies it; nothing calls through it here */
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.long 0, 0\n.text\n");
void *operator new(unsigned);
void operator delete(void *, unsigned) noexcept;

static int passed, failed;

static void put(const char *s)
{
    unsigned n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((unsigned)-11), s, n, &w, 0);
}

static void putn(unsigned long v)
{
    char b[12];
    int i = 11;
    b[i] = 0;
    do b[--i] = (char)('0' + v % 10); while (v /= 10);
    put(b + i);
}

static void check(bool ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    put("\n");
}

static char trail[64];
static int ntrail;
static void mark(char c)
{
    if (ntrail < 63) trail[ntrail++] = c;
    trail[ntrail] = 0;
}
static bool trail_is(const char *s)
{
    int i = 0;
    for (; s[i] && trail[i] == s[i]; i++)
        ;
    bool ok = !s[i] && !trail[i];
    ntrail = 0;
    trail[0] = 0;
    return ok;
}

struct Base {
    int code;
    explicit Base(int c) : code(c) {}
    virtual ~Base() {}
    virtual int kind() const { return 1; }
};
struct Derived : Base {
    explicit Derived(int c) : Base(c) {}
    int kind() const override { return 2; }
};

static int copies, destroyed;
struct Tracked {
    int v;
    explicit Tracked(int x) : v(x) {}
    Tracked(const Tracked &o) : v(o.v + 1000) { copies++; }
    ~Tracked() { destroyed++; }
};

struct Guard {
    char c;
    explicit Guard(char x) : c(x) {}
    ~Guard() { mark(c); }
};

__declspec(noinline) static void throw_int(int v) { throw v; }
__declspec(noinline) static void throw_derived(int v) { throw Derived(v); }
__declspec(noinline) static void throw_tracked(int v) { throw Tracked(v); }
static const char message[] = "pointer";
__declspec(noinline) static void throw_ptr() { throw message; }

__declspec(noinline) static void deep(int n)
{
    Guard g((char)('0' + n));
    if (n == 0) throw_int(7);
    deep(n - 1);
}

__declspec(noinline) static int rethrower()
{
    try {
        throw_int(41);
    } catch (int) {
        mark('r');
        throw;
    }
    return 0;
}

__declspec(noinline) static int count_up(int n)
{
    try {
        throw_int(n);
    } catch (int v) {
        return v + 1;
    }
    return -1;
}

extern "C" void __stdcall start()
{
    int got = 0;
    try {
        throw_int(42);
    } catch (int v) {
        got = v;
    }
    check(got == 42, "catch (int) gets the thrown value");

    got = 0;
    try {
        throw_derived(5);
    } catch (const Derived &d) {
        got = d.code * 10 + d.kind();
    }
    check(got == 52, "catch (const Derived &) by reference");

    got = 0;
    try {
        throw_derived(6);
    } catch (int) {
        got = -1;
    } catch (Base &b) {
        got = b.code * 10 + b.kind();
    }
    check(got == 62, "a derived class is caught as its base, after a catch that doesn't match");

    got = 0;
    try {
        throw_ptr();
    } catch (const char *s) {
        got = s == message;
    }
    check(got == 1, "a pointer is caught as a pointer");

    got = 0;
    try {
        throw_derived(1);
    } catch (...) {
        got = 9;
    }
    check(got == 9, "catch (...)");

    copies = destroyed = 0;
    got = 0;
    try {
        throw_tracked(3);
    } catch (Tracked t) {
        got = t.v;
    }
    check(got >= 1003 && copies >= 1, "catch by value uses the copy constructor");
    check(destroyed == copies + 1, "the thrown object and its copy are destroyed after the catch");

    got = 0;
    try {
        Guard a('a');
        {
            Guard b('b');
            deep(3);
        }
    } catch (int v) {
        got = v;
    }
    check(got == 7 && trail_is("0123ba"), "destructors run innermost first while the throw unwinds");

    got = 0;
    try {
        rethrower();
    } catch (int v) {
        got = v;
    }
    check(got == 41 && trail_is("r"), "throw; rethrows to the outer catch");

    got = 0;
    try {
        try {
            throw_int(1);
        } catch (const char *) {
            got = -1;
        }
    } catch (int v) {
        got = v + 1;
    }
    check(got == 2, "an inner try that doesn't match passes it to the outer one");

    got = 0;
    try {
        try {
            throw_int(1);
        } catch (int) {
            throw_derived(8);
        }
    } catch (Base &b) {
        got = b.code;
    }
    check(got == 8, "a throw inside a catch reaches the outer handler");

    int sum = 0;
    for (int i = 0; i < 2000; i++) sum += count_up(i) - i;
    check(sum == 2000, "2000 throws and catches in a row");

    put("t32cxx: ");
    putn((unsigned long)passed);
    put(" passed, ");
    putn((unsigned long)failed);
    put(" failed\n");
    ExitProcess((unsigned)failed);
}
