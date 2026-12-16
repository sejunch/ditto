/*
 * cxxcheck.cpp: C++ exceptions and RTTI under winrun.
 *
 * Built with clang++ for x86_64-pc-windows-msvc, so the try/catch tables,
 * throw calls and dynamic_cast calls are exactly what MSVC-compatible
 * compilers emit, and imports only msvcrt.dll, vcruntime140.dll and
 * kernel32.dll.  There are no C++ library headers on the build machine,
 * so the few library classes it needs (std::exception and friends,
 * type_info) are written out below in the layout vcruntime uses.
 *
 * Like pecheck, it prints one line per check ("통과" or "실패") and
 * exits with the number that failed.  Two arguments run single cases
 * that end the program: "terminate" (a throw out of a noexcept function)
 * and "unhandled" (an exception nothing catches).
 *
 * SPDX-License-Identifier: MIT
 */

typedef unsigned long long size_t;

extern "C" {
int __cdecl printf(const char *, ...);
int __cdecl strcmp(const char *, const char *);
void __cdecl exit(int);
int __cdecl __uncaught_exceptions(void);

struct __std_exception_data { const char *what; bool do_free; };
void __cdecl __std_exception_copy(const __std_exception_data *, __std_exception_data *);
void __cdecl __std_exception_destroy(__std_exception_data *);

struct __std_type_info_data { const char *undecorated; const char decorated[1]; };
struct __type_info_node { void *next; };
const char *__cdecl __std_type_info_name(__std_type_info_data *, __type_info_node *);
int __cdecl __std_type_info_compare(const __std_type_info_data *, const __std_type_info_data *);

__declspec(dllimport) void *__stdcall CreateThread(void *, size_t, unsigned long (__stdcall *)(void *),
                                                   void *, unsigned long, unsigned long *);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *, unsigned long);
__declspec(dllimport) int __stdcall CloseHandle(void *);
__declspec(dllimport) int __stdcall GetExitCodeThread(void *, unsigned long *);
}

__type_info_node __type_info_root_node;
extern "C" int _fltused = 0;     /* the compiler asks for it when floating point is used */

/* ---- the library classes, as vcruntime lays them out ---- */

class type_info {
public:
    type_info(const type_info &) = delete;
    type_info &operator=(const type_info &) = delete;
    virtual ~type_info() noexcept;
    const char *name() const noexcept { return __std_type_info_name(&data, &__type_info_root_node); }
    const char *raw_name() const noexcept { return data.decorated; }
    bool operator==(const type_info &o) const noexcept { return !__std_type_info_compare(&data, &o.data); }
    bool operator!=(const type_info &o) const noexcept { return !(*this == o); }
private:
    mutable __std_type_info_data data;
};

typedef void (__cdecl *terminate_handler)();
terminate_handler __cdecl set_terminate(terminate_handler) noexcept;

namespace std {
using ::type_info;
using ::set_terminate;

class exception {
public:
    exception() noexcept : data() {}
    explicit exception(const char *msg) noexcept : data()
    {
        __std_exception_data init = { msg, true };
        __std_exception_copy(&init, &data);
    }
    exception(const exception &o) noexcept : data() { __std_exception_copy(&o.data, &data); }
    exception &operator=(const exception &o) noexcept
    {
        if (this != &o) {
            __std_exception_destroy(&data);
            __std_exception_copy(&o.data, &data);
        }
        return *this;
    }
    virtual ~exception() noexcept { __std_exception_destroy(&data); }
    virtual const char *what() const { return data.what ? data.what : "Unknown exception"; }
private:
    __std_exception_data data;
};

class bad_cast : public exception {
public:
    bad_cast() noexcept : exception() {}
};

class bad_typeid : public exception {
public:
    bad_typeid() noexcept : exception() {}
};

class runtime_error : public exception {
public:
    explicit runtime_error(const char *msg) : exception(msg) {}
};
}

/* ---- checking ---- */

static int failed, passed;

static void check(bool ok, const char *what)
{
    printf("%s%s\n", ok ? "통과: " : "실패: ", what);
    if (ok) passed++;
    else failed++;
}

/* a record of what ran, to check the order of destructors */
static char trail[256];
static int trail_len;

static void mark(char c)
{
    if (trail_len < (int)sizeof trail - 1) trail[trail_len++] = c;
    trail[trail_len] = 0;
}

static void clear_trail(void) { trail_len = 0; trail[0] = 0; }

/* objects that count how many of them are alive */
static int live, copies;

struct Counted {
    int value;
    explicit Counted(int v) : value(v) { live++; }
    Counted(const Counted &o) : value(o.value) { live++; copies++; }
    ~Counted() { live--; }
};

struct Guard {
    char c;
    explicit Guard(char c) : c(c) {}
    ~Guard() { mark(c); }
};

struct Base { int code; explicit Base(int c) : code(c) {} virtual ~Base() {} };
struct Derived : Base { int extra; Derived(int c, int x) : Base(c), extra(x) {} };
struct Other { virtual ~Other() {} int o = 7; };
struct Both : Derived, Other { Both() : Derived(1, 2) {} };

struct Shape { virtual ~Shape() {} virtual int sides() const { return 0; } };
struct Square : Shape { int sides() const override { return 4; } };
struct Circle : Shape {};

/* ---- the cases ---- */

static __attribute__((noinline)) void deep(int depth, int what)
{
    Guard g((char)('0' + depth));
    if (depth == 0) {
        if (what == 1) throw 42;
        if (what == 2) throw Derived(7, 9);
        if (what == 3) throw "text";
        if (what == 4) throw 2.5;
        if (what == 5) throw new Derived(11, 12);
        if (what == 6) throw Counted(5);
        if (what == 7) throw std::runtime_error("디스크가 꽉 찼어요");
        return;
    }
    deep(depth - 1, what);
}

static void basic_catches(void)
{
    int got = 0;
    try { deep(3, 1); } catch (int v) { got = v; }
    check(got == 42, "int 던지고 int로 받기");

    clear_trail();
    try { Guard a('a'); deep(3, 1); } catch (int) { mark('c'); }
    check(!strcmp(trail, "0123ac"), "되감기 때 소멸자가 안쪽부터 차례로 불림");

    got = 0;
    try { deep(2, 2); } catch (Base &b) { got = b.code; }
    check(got == 7, "파생 클래스를 기반 클래스 참조로 받기");

    got = 0;
    try { deep(2, 2); } catch (const Derived &d) { got = d.extra; }
    check(got == 9, "const 참조로 받기");

    got = 0;
    try { deep(1, 2); } catch (Base b) { got = b.code; }
    check(got == 7, "기반 클래스 값으로 받기(잘라내기)");

    const char *s = nullptr;
    try { deep(1, 3); } catch (const char *p) { s = p; }
    check(s && !strcmp(s, "text"), "문자열 상수 받기");

    double d = 0;
    try { deep(1, 4); } catch (int) { d = -1; } catch (double v) { d = v; }
    check(d == 2.5, "여러 catch 중 맞는 것(double) 고르기");

    Base *bp = nullptr;
    try { deep(1, 5); } catch (Base *p) { bp = p; }
    check(bp && bp->code == 11, "포인터를 기반 클래스 포인터로 받기");
    delete bp;

    bool any = false;
    try { deep(1, 2); } catch (int) {} catch (...) { any = true; }
    check(any, "catch(...)가 나머지를 받음");

    got = 0;
    try {
        try { deep(1, 1); } catch (double) { got = -1; }
    } catch (int v) { got = v; }
    check(got == 42, "안쪽에 맞는 catch가 없으면 바깥으로");
}

static void copies_and_lifetimes(void)
{
    live = copies = 0;
    try { deep(2, 6); } catch (Counted c) { check(c.value == 5 && live == 2, "값으로 받으면 복사본이 생김"); }
    check(live == 0, "값으로 받은 예외와 원본이 모두 소멸");

    live = copies = 0;
    try { deep(2, 6); } catch (Counted &c) { check(copies == 0 && live == 1, "참조로 받으면 복사하지 않음"); }
    check(live == 0, "참조로 받은 예외가 catch 끝에서 소멸");

    live = 0;
    for (int i = 0; i < 20000; i++) {
        try { throw Counted(i); } catch (const Counted &c) { if (c.value != i) break; }
    }
    check(live == 0, "2만 번 던지고 받아도 남는 객체 없음");
}

static void rethrows(void)
{
    int got = 0;
    try {
        try { deep(1, 1); } catch (int v) { got = v; throw; }
    } catch (int v) { got += v; }
    check(got == 84, "throw;로 다시 던지기");

    live = 0;
    got = 0;
    try {
        try { deep(1, 6); } catch (...) { throw; }
    } catch (Counted &c) { got = c.value; }
    check(got == 5 && live == 0, "catch(...)에서 다시 던진 걸 타입으로 받기");

    live = 0;
    got = 0;
    try {
        try { throw Counted(1); } catch (Counted &) { throw Counted(2); }
    } catch (Counted &c) { got = c.value; check(live == 1, "catch 안에서 새로 던지면 옛 예외는 소멸"); }
    check(got == 2 && live == 0, "catch 안에서 새로 던진 예외 받기");

    clear_trail();
    try {
        try {
            throw 1;
        } catch (int) {
            Guard g('g');
            try { throw 2.0; } catch (double) { mark('d'); }
            mark('i');
        }
        mark('e');
    } catch (...) { mark('x'); }
    check(!strcmp(trail, "dige"), "catch 안의 try가 따로 돌고 원래 흐름으로 복귀");

    got = 0;
    try {
        try { throw 3; }
        catch (int) {
            try { throw; } catch (int v) { got = v; }
        }
    } catch (...) { got = -1; }
    check(got == 3, "catch 안에서 throw;를 안쪽 try로 받기");
}

static void std_exceptions(void)
{
    const char *msg = nullptr;
    bool same = false;
    try { deep(2, 7); } catch (const std::exception &e) {
        msg = e.what();
        same = !strcmp(msg, "디스크가 꽉 찼어요");
    }
    check(same, "std::exception으로 받아 what() 읽기");

    std::runtime_error a("하나");
    std::runtime_error b = a;
    check(!strcmp(b.what(), "하나") && b.what() != a.what(), "예외 복사가 메시지도 복사");

    check(__uncaught_exceptions() == 0, "평소에는 처리 중인 예외 0개");
    struct Probe { int *seen; ~Probe() { *seen = __uncaught_exceptions(); } };
    int seen = -1;
    try { Probe p{ &seen }; throw 1; } catch (int) {}
    check(seen == 1, "되감기 중에는 처리 중인 예외 1개");
}

static void rtti(void)
{
    Square sq;
    Circle ci;
    Shape *s = &sq;
    check(dynamic_cast<Square *>(s) == &sq, "dynamic_cast 성공");
    check(dynamic_cast<Circle *>(s) == nullptr, "dynamic_cast 실패는 nullptr");
    s = &ci;
    check(dynamic_cast<Circle *>(s) == &ci, "dynamic_cast 다른 파생 클래스");

    Both both;
    Base *b = &both;
    Other *o = dynamic_cast<Other *>(b);
    check(o == static_cast<Other *>(&both) && o->o == 7, "다중 상속 옆 방향 dynamic_cast");
    check(dynamic_cast<void *>(o) == (void *)&both, "dynamic_cast<void *>는 객체 시작 주소");

    bool caught = false;
    const char *what = nullptr;
    try {
        Shape &r = sq;
        (void)dynamic_cast<Circle &>(r);
    } catch (std::bad_cast &e) { caught = true; what = e.what(); }
    check(caught && what && *what, "참조 dynamic_cast 실패는 std::bad_cast");

    caught = false;
    try { Shape &r = ci; (void)dynamic_cast<Square &>(r); } catch (std::exception &) { caught = true; }
    check(caught, "std::bad_cast를 std::exception으로 받기");

    s = &sq;
    check(typeid(*s) == typeid(Square), "typeid가 실제 타입을 앎");
    check(typeid(*s) != typeid(Circle), "typeid 다름 비교");
    check(!strcmp(typeid(Square).name(), "struct Square"), "type_info::name()");
    check(!strcmp(typeid(int).name(), "int"), "기본 타입 이름");
    check(!strcmp(typeid(Square).raw_name(), ".?AUSquare@@"), "type_info::raw_name()");

    caught = false;
    try {
        Shape *null = nullptr;
        (void)typeid(*null);
    } catch (std::bad_typeid &) { caught = true; }
    check(caught, "널 포인터 typeid는 std::bad_typeid");
}

static unsigned long __stdcall thrower_thread(void *arg)
{
    int base = (int)(size_t)arg, sum = 0;
    for (int i = 0; i < 3000; i++) {
        try { deep(2, (i & 1) ? 1 : 2); } catch (int v) { sum += v == 42; } catch (Base &b) { sum += b.code == 7; }
    }
    return sum == 3000 ? 0 : (unsigned long)base;
}

static void threads(void)
{
    void *t[4];
    for (int i = 0; i < 4; i++) t[i] = CreateThread(nullptr, 0, thrower_thread, (void *)(size_t)(i + 1), 0, nullptr);
    bool ok = true;
    for (int i = 0; i < 4; i++) {
        unsigned long code = 1;
        ok = ok && t[i] && !WaitForSingleObject(t[i], 0xffffffff) && GetExitCodeThread(t[i], &code) && !code;
        CloseHandle(t[i]);
    }
    /* each thread checks its own catches; the main thread checks it can still throw */
    int got = 0;
    try { deep(1, 1); } catch (int v) { got = v; }
    check(ok && got == 42, "스레드 4개가 동시에 1만 2천 번 던지기");
}

static void on_terminate()
{
    printf("terminate 호출됨\n");
    exit(9);
}

static void never_throws() noexcept { deep(1, 1); }

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "terminate")) {
        std::set_terminate(on_terminate);
        never_throws();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "unhandled")) {
        deep(2, 7);
        return 0;
    }

    basic_catches();
    copies_and_lifetimes();
    rethrows();
    std_exceptions();
    rtti();
    threads();

    printf("통과 %d개, 실패 %d개\n", passed, failed);
    return failed;
}

/* no C runtime startup objects either: the entry point asks msvcrt for the arguments */
extern "C" int __cdecl __getmainargs(int *, char ***, char ***, int, int *);
extern "C" int mainCRTStartup()
{
    int argc, mode = 0;
    char **argv, **envp;
    __getmainargs(&argc, &argv, &envp, 0, &mode);
    exit(main(argc, argv));
    return 0;
}
