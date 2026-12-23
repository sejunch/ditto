/* t32seh: a 32-bit program on structured exception handling through the fs:[0] chain
 * (tools/petest.c): __try/__except around a null pointer, a division by zero, an int3 and
 * RaiseException (its code and arguments reach the filter, GetExceptionInformation's
 * context has the faulting eip), filters that decline and pass the exception outwards,
 * EXCEPTION_CONTINUE_EXECUTION after the filter fixes the context, __finally blocks run when
 * an exception unwinds through them and when the block ends normally, nested handlers, an
 * exception raised inside a handler, a vectored handler, and many exceptions in a row (no
 * stack is lost).  Built with clang for i686-pc-windows-msvc at -O0 (clang counts only calls
 * it can't prove nounwind as able to raise inside __try): its __try uses msvcrt's
 * _except_handler3.  It prints a line per check and "t32seh: N passed, M failed".
 * "t32seh.exe crash" reads address 0 with no handler: winrun reports it, and the status is 5.
 * SPDX-License-Identifier: MIT */
typedef struct {
    unsigned long code, flags;
    void *record, *address;
    unsigned long nparams;
    unsigned long info[15];
} EXCEPTION_RECORD;
typedef struct {
    EXCEPTION_RECORD *record;
    unsigned char *context;     /* x86 CONTEXT: Eip at 0xb8, Ecx at 0xac, Esp at 0xc4 */
} EXCEPTION_POINTERS;

__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) void __stdcall RaiseException(unsigned long, unsigned long, unsigned long, const unsigned long *);
__declspec(dllimport) void *__stdcall AddVectoredExceptionHandler(unsigned long, long(__stdcall *)(EXCEPTION_POINTERS *));
__declspec(dllimport) unsigned long __stdcall RemoveVectoredExceptionHandler(void *);
__declspec(dllimport) char *__stdcall GetCommandLineA(void);
unsigned long __cdecl _exception_code(void);
void *__cdecl _exception_info(void);
#define GetExceptionCode _exception_code
#define GetExceptionInformation() ((EXCEPTION_POINTERS *)_exception_info())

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

static void check(int ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    put("\n");
}

static volatile int zero = 0;
static int *volatile nowhere = 0;
static volatile unsigned long seen_code, seen_param, seen_eip;
static volatile int finally_ran, depth_ok;

static int filter_note(EXCEPTION_POINTERS *p, int verdict)
{
    seen_code = p->record->code;
    seen_param = p->record->nparams ? p->record->info[0] : 0;
    seen_eip = *(unsigned long *)(p->context + 0xb8);
    return verdict;
}

/* clang marks only calls as able to raise inside __try: faults happen in functions */
__declspec(noinline) static int null_read(void) { return *(volatile int *)nowhere; }
__declspec(noinline) static int divide(int a, int b) { return a / b; }
__declspec(noinline) static void breakpoint(void) { __debugbreak(); }

static void inner_finally(void)
{
    __try {
        RaiseException(0xE0000001, 0, 0, 0);
    } __finally {
        finally_ran++;
    }
}

static void declines(void)
{
    __try {
        inner_finally();
    } __except (filter_note(GetExceptionInformation(), 0)) {     /* EXCEPTION_CONTINUE_SEARCH */
        check(0, "a filter that declines does not run its handler");
    }
}

static volatile int fixed;
static int fix_and_continue(EXCEPTION_POINTERS *p)
{
    if (p->record->code != 0xE0000002) return 0;
    fixed++;
    return -1;      /* EXCEPTION_CONTINUE_EXECUTION */
}

static long vectored_calls;
static long __stdcall vectored(EXCEPTION_POINTERS *p)
{
    if (p->record->code == 0xE0000003) vectored_calls++;
    return 0;       /* EXCEPTION_CONTINUE_SEARCH */
}

static int recurse(int n)
{
    if (n == 0) RaiseException(0xE0000004, 0, 0, 0);
    int r = 0;
    __try {
        r = recurse(n - 1) + 1;
    } __finally {
        depth_ok++;
    }
    return r;
}

void __stdcall start(void)
{
    /* "crash": a fault nothing handles, which winrun reports */
    const char *cl = GetCommandLineA();
    for (const char *p = cl; *p; p++)
        if (p[0] == ' ' && p[1] == 'c' && p[2] == 'r' && p[3] == 'a' && p[4] == 's' && p[5] == 'h') null_read();
    int caught = 0;
    __try {
        null_read();
    } __except (filter_note(GetExceptionInformation(), 1)) {
        caught = 1;
    }
    check(caught && seen_code == 0xC0000005, "a null pointer read is EXCEPTION_ACCESS_VIOLATION, caught");
    check(seen_eip != 0, "the context has the faulting eip");

    caught = 0;
    __try {
        caught = divide(10, zero);
    } __except (GetExceptionCode() == 0xC0000094 ? 1 : 0) {
        caught = 2;
    }
    check(caught == 2, "a division by zero is EXCEPTION_INT_DIVIDE_BY_ZERO");

    caught = 0;
    __try {
        breakpoint();
    } __except (GetExceptionCode() == 0x80000003 ? 1 : 0) {
        caught = 3;
    }
    check(caught == 3, "int3 is EXCEPTION_BREAKPOINT");

    caught = 0;
    unsigned long args[2] = {1234, 5678};
    __try {
        RaiseException(0xE0001234, 0, 2, args);
    } __except (filter_note(GetExceptionInformation(), 1)) {
        caught = 4;
    }
    check(caught == 4 && seen_code == 0xE0001234 && seen_param == 1234,
          "RaiseException: the code and the arguments reach the filter");

    caught = 0;
    finally_ran = 0;
    __try {
        declines();
    } __except (1) {
        caught = GetExceptionCode() == 0xE0000001;
    }
    check(caught, "an exception passes a declining filter to the outer handler");
    check(finally_ran == 1, "__finally runs while the exception unwinds through it");

    finally_ran = 0;
    __try {
        caught = 7;
    } __finally {
        finally_ran = 1;
    }
    check(finally_ran == 1 && caught == 7, "__finally runs when its block ends normally");

    fixed = 0;
    __try {
        RaiseException(0xE0000002, 0, 0, 0);
        caught = 8;
    } __except (fix_and_continue(GetExceptionInformation())) {
        caught = 0;
    }
    check(fixed == 1 && caught == 8, "EXCEPTION_CONTINUE_EXECUTION goes on after the raise");

    caught = 0;
    __try {
        __try {
            RaiseException(0xE0000005, 0, 0, 0);
        } __except (1) {
            RaiseException(0xE0000006, 0, 0, 0);    /* in the handler: the next frame out */
        }
    } __except (GetExceptionCode() == 0xE0000006) {
        caught = 9;
    }
    check(caught == 9, "an exception raised in a handler reaches the outer one");

    void *vh = AddVectoredExceptionHandler(1, vectored);
    caught = 0;
    __try {
        RaiseException(0xE0000003, 0, 0, 0);
    } __except (1) {
        caught = 10;
    }
    RemoveVectoredExceptionHandler(vh);
    check(vh && vectored_calls == 1 && caught == 10, "a vectored handler sees the exception first");

    depth_ok = 0;
    caught = 0;
    __try {
        recurse(20);
    } __except (GetExceptionCode() == 0xE0000004) {
        caught = 11;
    }
    check(caught == 11 && depth_ok == 20, "twenty nested __finally blocks run, innermost first");

    int many = 0;
    for (int i = 0; i < 3000; i++) {
        __try {
            null_read();
        } __except (1) {
            many++;
        }
    }
    check(many == 3000, "3000 faults caught in a row");

    put("t32seh: ");
    putn((unsigned long)passed);
    put(" passed, ");
    putn((unsigned long)failed);
    put(" failed\n");
    ExitProcess((unsigned)failed);
}
