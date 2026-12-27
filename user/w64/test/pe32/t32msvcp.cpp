/* t32msvcp: a 32-bit program on the C++ runtime's DLL functions (tools/petest.c), as Visual
 * C++ 2015 and later build them for x86: std::mutex, condition_variable and thread's machinery
 * from msvcp140 (_Mtx_*, _Cnd_*, _Thrd_*), its clocks, std::_Lockit (a __thiscall class), the
 * functions that throw its exceptions (std::_Xlength_error and kin), caught by the classes
 * Visual C++ names, and vcruntime140's RTTI: typeid, dynamic_cast, type_info's members.
 * Built with clang++ for i686-pc-windows-msvc with no C++ library: the few std:: classes
 * are declared here by the names the DLLs use.  It prints a line per check and
 * "t32msvcp: N passed, M failed".
 * SPDX-License-Identifier: MIT */
extern "C" {
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) void *__stdcall CreateThread(void *, unsigned, unsigned(__stdcall *)(void *), void *, unsigned,
                                                  unsigned *);
__declspec(dllimport) unsigned __stdcall WaitForSingleObject(void *, unsigned);
__declspec(dllimport) int __stdcall CloseHandle(void *);
__declspec(dllimport) unsigned __stdcall GetCurrentThreadId(void);
__declspec(dllimport) void __stdcall Sleep(unsigned);
__declspec(dllimport) void *__stdcall LoadLibraryA(const char *);
__declspec(dllimport) void *__stdcall GetProcAddress(void *, const char *);
__declspec(dllimport) int __stdcall GetExitCodeThread(void *, unsigned *);

/* msvcp140: the C machinery under <mutex>, <condition_variable>, <thread>, <chrono> */
struct xtime { long long sec; long nsec; };
int __cdecl _Mtx_init_in_situ(void *, int);
void __cdecl _Mtx_destroy_in_situ(void *);
int __cdecl _Mtx_init(void **, int);
void __cdecl _Mtx_destroy(void *);
int __cdecl _Mtx_lock(void *);
int __cdecl _Mtx_trylock(void *);
int __cdecl _Mtx_unlock(void *);
int __cdecl _Mtx_current_owns(void *);
void __cdecl _Cnd_init_in_situ(void *);
int __cdecl _Cnd_wait(void *, void *);
int __cdecl _Cnd_timedwait(void *, void *, const xtime *);
int __cdecl _Cnd_signal(void *);
int __cdecl _Cnd_broadcast(void *);
unsigned __cdecl _Thrd_id(void);
unsigned __cdecl _Thrd_hardware_concurrency(void);
void __cdecl _Thrd_sleep_for(unsigned long);
long long __cdecl _Query_perf_counter(void);
long long __cdecl _Query_perf_frequency(void);
long long __cdecl _Xtime_get_ticks(void);
int __cdecl xtime_get(xtime *, int);
}

/* the classes the runtime throws and RTTI works with, as <exception>, <stdexcept> and
 * <typeinfo> declare them (catch by these names; nothing here makes one) */
class type_info {
public:
    virtual ~type_info();
    const char *name() const;
    const char *raw_name() const;
    bool operator==(const type_info &) const;
    bool operator!=(const type_info &) const;
    bool before(const type_info &) const;
private:
    void *data;
    char dname[1];
};
namespace std {
using ::type_info;
class exception {
public:
    virtual ~exception();
    virtual const char *what() const;
private:
    const char *w;
    bool f;
};
class logic_error : public exception {};
class length_error : public logic_error {};
class out_of_range : public logic_error {};
class invalid_argument : public logic_error {};
class runtime_error : public exception {};
class system_error : public runtime_error {};
class bad_alloc : public exception {};
class bad_cast : public exception {};
class bad_typeid : public exception {};
class bad_function_call : public exception {};
[[noreturn]] void __cdecl _Xlength_error(const char *);
[[noreturn]] void __cdecl _Xout_of_range(const char *);
[[noreturn]] void __cdecl _Xinvalid_argument(const char *);
[[noreturn]] void __cdecl _Xruntime_error(const char *);
[[noreturn]] void __cdecl _Xbad_alloc();
[[noreturn]] void __cdecl _Xbad_function_call();
[[noreturn]] void __cdecl _Throw_C_error(int);
const char *__cdecl _Syserror_map(int);
int __cdecl _Winerror_map(int);
class _Lockit {
public:
    explicit __thiscall _Lockit(int);
    __thiscall ~_Lockit();
private:
    int _Locktype;
};
}

/* type_info's vtable, which type descriptors point to (in a Visual C++ build, the static
 * part of vcruntime.lib); nothing calls through it here */
__asm__(".data\n.globl \"??_7type_info@@6B@\"\n\"??_7type_info@@6B@\":\n.long 0, 0\n.text\n");

void operator delete(void *) noexcept {}
void operator delete(void *, unsigned) noexcept {}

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

static bool same(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* ---- mutexes, condition variables, threads ---- */

alignas(8) static unsigned char mtx[48], rmtx[48], cnd[40];
static volatile int counter, ready, woke;

static unsigned __stdcall adder(void *)
{
    for (int i = 0; i < 20000; i++) {
        _Mtx_lock(mtx);
        counter = counter + 1;
        _Mtx_unlock(mtx);
    }
    return 0;
}

static unsigned __stdcall try_other(void *m) { return (unsigned)_Mtx_trylock(m); }

static unsigned __stdcall waiter(void *)
{
    _Mtx_lock(mtx);
    while (!ready) _Cnd_wait(cnd, mtx);
    woke = 1;
    _Mtx_unlock(mtx);
    return 7;
}

static unsigned run(unsigned(__stdcall *fn)(void *), void *arg)
{
    void *t = CreateThread(0, 0, fn, arg, 0, 0);
    WaitForSingleObject(t, 0xffffffffu);
    unsigned code = 0;
    GetExitCodeThread(t, &code);
    CloseHandle(t);
    return code;
}

static void threads()
{
    check(_Mtx_init_in_situ(mtx, 1) == 0 && _Mtx_lock(mtx) == 0 && _Mtx_current_owns(mtx) && _Mtx_trylock(mtx) == 3 &&
              _Mtx_unlock(mtx) == 0 && !_Mtx_current_owns(mtx) && _Mtx_trylock(mtx) == 0 && _Mtx_unlock(mtx) == 0,
          "_Mtx_init_in_situ, lock, trylock (busy while held), unlock, current_owns");
    _Mtx_lock(mtx);
    unsigned other = run(try_other, mtx);
    _Mtx_unlock(mtx);
    check(other == 3 && run(try_other, mtx) == 0, "another thread's trylock: busy while held, then it gets it");
    _Mtx_unlock(mtx);   /* the other thread's, taken over */
    _Mtx_init_in_situ(rmtx, 0x101);                     /* _Mtx_plain | _Mtx_recursive */
    bool rec = _Mtx_lock(rmtx) == 0 && _Mtx_lock(rmtx) == 0 && _Mtx_trylock(rmtx) == 0;
    _Mtx_unlock(rmtx), _Mtx_unlock(rmtx);
    unsigned held = run(try_other, rmtx);
    _Mtx_unlock(rmtx);
    unsigned free_now = run(try_other, rmtx);
    check(rec && held == 3 && free_now == 0, "a recursive mutex: three locks, held until the third unlock");
    void *t[4];
    for (int i = 0; i < 4; i++) t[i] = CreateThread(0, 0, adder, 0, 0, 0);
    for (int i = 0; i < 4; i++) WaitForSingleObject(t[i], 0xffffffffu), CloseHandle(t[i]);
    check(counter == 80000, "four threads count to 80000 under _Mtx_lock");
    _Cnd_init_in_situ(cnd);
    void *w = CreateThread(0, 0, waiter, 0, 0, 0);
    Sleep(50);
    _Mtx_lock(mtx);
    ready = 1;
    _Cnd_signal(cnd);
    _Mtx_unlock(mtx);
    unsigned code = 0;
    bool joined = WaitForSingleObject(w, 5000) == 0 && GetExitCodeThread(w, &code) && code == 7;
    CloseHandle(w);
    check(joined && woke, "_Cnd_wait wakes on _Cnd_signal, the mutex held again");
    xtime until;
    xtime_get(&until, 1);
    long long before = _Query_perf_counter();
    until.nsec += 60000000;
    if (until.nsec >= 1000000000) until.sec++, until.nsec -= 1000000000;
    _Mtx_lock(mtx);
    int r = _Cnd_timedwait(cnd, mtx, &until);
    bool owns = _Mtx_current_owns(mtx);
    _Mtx_unlock(mtx);
    long long ms = (_Query_perf_counter() - before) * 1000 / _Query_perf_frequency();
    check(r == 2 && owns && ms >= 40 && ms < 2000, "_Cnd_timedwait: _Thrd_timedout after about 60 ms, the mutex held");
    _Cnd_broadcast(cnd);
    void *m = 0;
    check(_Mtx_init(&m, 1) == 0 && m && (unsigned long)m < 0xffffffffu && _Mtx_lock(m) == 0 && _Mtx_unlock(m) == 0,
          "_Mtx_init makes one below 4 GiB");
    _Mtx_destroy(m);
    long long t0 = _Query_perf_counter();
    _Thrd_sleep_for(20);
    long long dt = (_Query_perf_counter() - t0) * 1000 / _Query_perf_frequency();
    check(_Thrd_id() == GetCurrentThreadId() && _Thrd_hardware_concurrency() >= 1 && dt >= 15,
          "_Thrd_id, _Thrd_hardware_concurrency, _Thrd_sleep_for");
    long long ticks = _Xtime_get_ticks();
    check(ticks > 16000000000000000ll && until.sec > 1600000000 && ticks / 10000000 - until.sec < 10,
          "_Xtime_get_ticks and xtime_get: now, since 1970");
}

/* ---- std::_Lockit and the maps ---- */

static void locks()
{
    {
        std::_Lockit a(0), b(0);                       /* the same kind twice in one thread */
        check(true, "std::_Lockit: constructed twice for one kind (thiscall)");
    }
    {
        std::_Lockit c(2);
    }
    check(true, "std::_Lockit: destroyed, another kind");
    check(same(std::_Syserror_map(2), "no such file or directory") && std::_Winerror_map(5) == 13,
          "_Syserror_map, _Winerror_map");
}

/* ---- the exceptions msvcp throws ---- */

static void throws()
{
    int got = 0;
    try {
        std::_Xlength_error("vector too long");
    } catch (std::length_error &e) {
        got = same(e.what(), "vector too long");
    }
    check(got, "_Xlength_error: caught as std::length_error, what() says so");
    got = 0;
    try {
        std::_Xout_of_range("invalid vector subscript");
    } catch (std::logic_error &e) {
        got = same(e.what(), "invalid vector subscript");
    }
    check(got, "_Xout_of_range: caught as its base, std::logic_error");
    got = 0;
    try {
        std::_Xinvalid_argument("invalid stoi argument");
    } catch (std::exception &e) {
        got = same(e.what(), "invalid stoi argument");
    }
    check(got, "_Xinvalid_argument: caught as std::exception");
    got = 0;
    try {
        std::_Xruntime_error("time went wrong");
    } catch (std::logic_error &) {
        got = -1;
    } catch (std::runtime_error &e) {
        got = same(e.what(), "time went wrong");
    }
    check(got == 1, "_Xruntime_error: not a logic_error, a runtime_error");
    got = 0;
    try {
        std::_Xbad_alloc();
    } catch (std::bad_alloc &e) {
        got = same(e.what(), "bad allocation");
    }
    check(got, "_Xbad_alloc: std::bad_alloc, \"bad allocation\"");
    got = 0;
    try {
        std::_Xbad_function_call();
    } catch (std::bad_function_call &) {
        got = 1;
    }
    check(got, "_Xbad_function_call");
    got = 0;
    try {
        std::_Throw_C_error(3);                        /* _Thrd_busy */
    } catch (std::system_error &e) {
        got = same(e.what(), "device or resource busy");
    }
    check(got, "_Throw_C_error: std::system_error");
    int n = 0;
    for (int i = 0; i < 2000; i++) {
        try {
            std::_Xlength_error("again");
        } catch (std::exception &) {
            n++;
        }
    }
    check(n == 2000, "2000 throws in a row");
    got = 0;
    try {
        try {
            std::_Xout_of_range("inner");
        } catch (std::out_of_range &) {
            std::_Xlength_error("from a catch");
        }
    } catch (std::length_error &e) {
        got = same(e.what(), "from a catch");
    }
    check(got, "a throw from inside a catch block");
}

/* ---- RTTI ---- */

struct Animal {
    virtual ~Animal() {}
    virtual int legs() const { return 0; }
    int tag = 1;
};
struct Dog : Animal {
    int legs() const override { return 4; }
};
struct Robot {
    virtual ~Robot() {}
    int serial = 9;
};
struct RoboDog : Robot, Dog {};
struct Fish : Animal {};

static Dog dog;
static RoboDog robodog;
static Fish fish;

static Animal *as_animal(int i) { return i == 0 ? (Animal *)&dog : i == 1 ? (Animal *)&robodog : &fish; }

static void rtti()
{
    Animal *a = as_animal(0), *f = as_animal(2), *rd = as_animal(1);
    check(dynamic_cast<Dog *>(a) == &dog && !dynamic_cast<Dog *>(f), "dynamic_cast to the class, and to another: null");
    Robot *r = dynamic_cast<Robot *>(rd);
    check(r == static_cast<Robot *>(&robodog) && r->serial == 9, "dynamic_cast across to the other base (multiple inheritance)");
    check(dynamic_cast<void *>(rd) == (void *)&robodog, "dynamic_cast<void *>: the complete object");
    int got = 0;
    try {
        Dog &d = dynamic_cast<Dog &>(*f);
        got = d.tag;
    } catch (std::bad_cast &e) {
        got = same(e.what(), "Bad dynamic_cast!") ? 2 : 3;
    }
    check(got == 2, "dynamic_cast to a reference that fails: std::bad_cast");
    const type_info &t = typeid(*a);
    check(t == typeid(Dog) && t != typeid(Fish) && typeid(*rd) == typeid(RoboDog), "typeid(*p): the object's class, ==, !=");
    check(same(t.name(), "struct Dog") && same(t.raw_name(), ".?AUDog@@"), "type_info::name and raw_name");
    check(typeid(Dog).before(typeid(Fish)) && !typeid(Fish).before(typeid(Dog)), "type_info::before");
    got = 0;
    Animal *volatile none = nullptr;
    try {
        Animal *p = none;
        got = typeid(*p) == typeid(Fish) ? 3 : 4;
    } catch (std::bad_typeid &) {
        got = 1;
    }
    check(got == 1, "typeid of a null pointer: std::bad_typeid");
    void *vcr = LoadLibraryA("vcruntime140.dll");
    check(GetProcAddress(vcr, "??_7type_info@@6B@") && GetProcAddress(vcr, "__std_type_info_compare"),
          "vcruntime140's type_info vtable and __std_type_info_compare");
}

extern "C" void start()
{
    threads();
    locks();
    throws();
    rtti();
    put("t32msvcp: ");
    putn((unsigned long)passed);
    put(" passed, ");
    putn((unsigned long)failed);
    put(" failed\n");
    ExitProcess((unsigned)failed);
}
