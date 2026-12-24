/* t32clib: a 32-bit program on the parts of the C runtime that differ in 32 bits
 * (tools/petest.c): functions that return floating point in the x87's st(0), bit for bit
 * (sqrt, pow, floor, fmaxf from the UCRT's math DLL, strtod, frexp, the old compilers'
 * _CIpow and _ftol); the x87 control word (_controlfp's 24-bit precision kept across calls
 * into winrun, and winrun's own printf still exact meanwhile); strings and structures
 * the C runtime keeps (strerror, setlocale, localeconv, gmtime, asctime); FILE (msvcrt's
 * _iob, a file written, read with fgets, fscanf and the inline getc, seek, eof in _flag,
 * _fileno); scanf; errno as the program's own variable; setjmp and longjmp across frames,
 * out of an SEH frame (its handler unwinds) and out of a qsort comparator; _aligned_malloc,
 * bsearch, signal and raise.  It prints a line per check and "t32clib: N passed, M failed".
 * SPDX-License-Identifier: MIT */
typedef unsigned short wchar;
typedef unsigned long long u64;
typedef struct {
    char *ptr;
    int cnt;
    char *base;
    int flag, file, charbuf, bufsiz;
    char *tmpfname;
} FILE;                         /* msvcrt's */
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};
struct lconv {
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol, *mon_decimal_point,
        *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space,
        p_sign_posn, n_sign_posn;
};
typedef int jmp_buf[16];

__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) extern FILE _iob[];
__declspec(dllimport) FILE *__cdecl __iob_func(void);
__declspec(dllimport) int __cdecl printf(const char *, ...);
__declspec(dllimport) int __cdecl sprintf(char *, const char *, ...);
__declspec(dllimport) int __cdecl sscanf(const char *, const char *, ...);
__declspec(dllimport) int __cdecl fscanf(FILE *, const char *, ...);
__declspec(dllimport) int __cdecl fprintf(FILE *, const char *, ...);
__declspec(dllimport) double __cdecl sqrt(double);
__declspec(dllimport) double __cdecl pow(double, double);
__declspec(dllimport) double __cdecl floor(double);
__declspec(dllimport) double __cdecl ceil(double);
__declspec(dllimport) double __cdecl atan2(double, double);
__declspec(dllimport) double __cdecl fmod(double, double);
__declspec(dllimport) double __cdecl frexp(double, int *);
__declspec(dllimport) double __cdecl ldexp(double, int);
__declspec(dllimport) double __cdecl modf(double, double *);
__declspec(dllimport) double __cdecl strtod(const char *, char **);
__declspec(dllimport) double __cdecl atof(const char *);
__declspec(dllimport) float __cdecl fmaxf(float, float);
__declspec(dllimport) float __cdecl fminf(float, float);
__declspec(dllimport) float __cdecl sqrtf(float);
__declspec(dllimport) unsigned __cdecl _controlfp(unsigned, unsigned);
__declspec(dllimport) void _CIpow(void);
__declspec(dllimport) void _CIsqrt(void);
__declspec(dllimport) void _ftol(void);
__declspec(dllimport) char *__cdecl strerror(int);
__declspec(dllimport) char *__cdecl setlocale(int, const char *);
__declspec(dllimport) struct lconv *__cdecl localeconv(void);
__declspec(dllimport) struct tm *__cdecl gmtime(const long *);
__declspec(dllimport) char *__cdecl asctime(const struct tm *);
__declspec(dllimport) FILE *__cdecl fopen(const char *, const char *);
__declspec(dllimport) int __cdecl fclose(FILE *);
__declspec(dllimport) int __cdecl fputs(const char *, FILE *);
__declspec(dllimport) char *__cdecl fgets(char *, int, FILE *);
__declspec(dllimport) int __cdecl fseek(FILE *, long, int);
__declspec(dllimport) long __cdecl ftell(FILE *);
__declspec(dllimport) int __cdecl _fileno(FILE *);
__declspec(dllimport) int __cdecl _filbuf(FILE *);
__declspec(dllimport) int __cdecl ungetc(int, FILE *);
__declspec(dllimport) int __cdecl remove(const char *);
__declspec(dllimport) int *__cdecl _errno(void);
__declspec(dllimport) long __cdecl strtol(const char *, char **, int);
__declspec(dllimport) unsigned __cdecl strlen(const char *);
__declspec(dllimport) int __cdecl strcmp(const char *, const char *);
__declspec(dllimport) int __cdecl _setjmp3(jmp_buf, int, ...) __attribute__((returns_twice));
__declspec(dllimport) __declspec(noreturn) void __cdecl longjmp(jmp_buf, int);
__declspec(dllimport) void __cdecl qsort(void *, unsigned, unsigned, int(__cdecl *)(const void *, const void *));
__declspec(dllimport) void *__cdecl bsearch(const void *, const void *, unsigned, unsigned,
                                            int(__cdecl *)(const void *, const void *));
__declspec(dllimport) void *__cdecl _aligned_malloc(unsigned, unsigned);
__declspec(dllimport) void __cdecl _aligned_free(void *);
__declspec(dllimport) void(__cdecl *__cdecl signal(int, void(__cdecl *)(int)))(int);
__declspec(dllimport) int __cdecl raise(int);
__declspec(dllimport) char *__cdecl _getcwd(char *, int);
__declspec(dllimport) void __cdecl free(void *);

int _fltused;
#define setjmp(b) _setjmp3(b, 0)

static int passed, failed;

static void check(int ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    printf("%s: %s\n", ok ? "통과" : "실패", what);
}

static u64 bits(double d)
{
    union { double d; u64 u; } v = { d };
    return v.u;
}

static unsigned fbits(float f)
{
    union { float f; unsigned u; } v = { f };
    return v.u;
}

/* the old compilers' helpers, as they call them: arguments on the x87 stack */
static double ci_pow(double x, double y)
{
    double r;
    __asm__ volatile("fldl %1\n\tfldl %2\n\tcall *%3\n\tfstpl %0" : "=m"(r) : "m"(x), "m"(y), "r"(_CIpow)
                     : "eax", "ecx", "edx", "memory", "st", "st(1)");
    return r;
}

static double ci_sqrt(double x)
{
    double r;
    __asm__ volatile("fldl %1\n\tcall *%2\n\tfstpl %0" : "=m"(r) : "m"(x), "r"(_CIsqrt)
                     : "eax", "ecx", "edx", "memory", "st");
    return r;
}

static long long ftol(double x)
{
    unsigned lo, hi;
    __asm__ volatile("fldl %2\n\tcall *%3" : "=a"(lo), "=d"(hi) : "m"(x), "r"(_ftol) : "ecx", "memory", "st");
    return (long long)((u64)hi << 32 | lo);
}

/* 1/3 divided by the x87 itself, at whatever precision its control word says */
static double x87_third(void)
{
    double one = 1.0, three = 3.0, r;
    __asm__ volatile("fldl %1\n\tfdivl %2\n\tfstpl %0" : "=m"(r) : "m"(one), "m"(three) : "st");
    return r;
}

static void float_checks(void)
{
    char *end;
    int e;
    double ip;
    check(bits(sqrt(2.0)) == 0x3FF6A09E667F3BCDull, "sqrt(2) in st(0), bit for bit");
    check(pow(2.0, 10.0) == 1024.0 && bits(pow(1.5, 3.0)) == bits(3.375), "pow(2, 10), pow(1.5, 3)");
    check(floor(-2.5) == -3.0 && ceil(2.25) == 3.0 && bits(floor(-0.0)) == 0x8000000000000000ull,
          "floor and ceil (and floor of -0)");
    check(bits(atan2(1.0, 1.0)) == 0x3FE921FB54442D18ull, "atan2(1, 1) is pi/4");
    check(fmod(7.5, 2.0) == 1.5 && modf(3.25, &ip) == 0.25 && ip == 3.0, "fmod, modf (and its part through a pointer)");
    check(frexp(8.0, &e) == 0.5 && e == 4 && ldexp(0.75, 3) == 6.0, "frexp and ldexp");
    check(strtod("1.25e3xyz", &end) == 1250.0 && !strcmp(end, "xyz") && atof("-0.5") == -0.5,
          "strtod (the end through a pointer) and atof");
    check(fbits(fmaxf(1.5f, -2.0f)) == 0x3fc00000u && fbits(fminf(1.5f, -2.0f)) == 0xc0000000u &&
              fbits(sqrtf(2.0f)) == 0x3fb504f3u,
          "fmaxf, fminf, sqrtf (the UCRT's math DLL): floats in st(0)");
    check(ci_pow(2.0, 0.5) == sqrt(2.0) && ci_sqrt(16.0) == 4.0, "_CIpow and _CIsqrt: arguments on the x87 stack");
    check(ftol(3.75) == 3 && ftol(-3.75) == -3 && ftol(1e10) == 10000000000ll, "_ftol truncates to edx:eax");
    unsigned cw = _controlfp(0, 0);
    check(cw == 0x9001f, "_controlfp: Windows' defaults (exceptions masked, 53-bit, to nearest)");
    double d53 = x87_third();
    _controlfp(0x20000, 0x30000);                       /* _PC_24 */
    double s = sqrt(2.0);                               /* a call into winrun in between */
    char buf[64];
    sprintf(buf, "%.17g", 0.1);
    double d24 = x87_third();
    unsigned cw24 = _controlfp(0, 0);
    _controlfp(0x10000, 0x30000);                       /* back to _PC_53 */
    check(bits(d53) == 0x3FD5555555555555ull && bits(d24) == 0x3FD5555560000000ull && (cw24 & 0x30000) == 0x20000,
          "_controlfp(_PC_24): the x87 divides in 24 bits, across calls into winrun");
    if (bits(s) != 0x3FF6A09E667F3BCDull || strcmp(buf, "0.10000000000000001"))
        printf("    sqrt(2) %08x%08x, 0.1 printed \"%s\"\n", (unsigned)(bits(s) >> 32), (unsigned)bits(s), buf);
    check(bits(s) == 0x3FF6A09E667F3BCDull && !strcmp(buf, "0.10000000000000001"),
          "winrun's own sqrt and printf stay exact while the program's precision is 24 bits");
}

static void string_checks(void)
{
    char *a = strerror(2), first[64];
    int i = 0;
    for (; a[i] && i < 63; i++) first[i] = a[i];
    first[i] = 0;
    char *b = strerror(22);
    check(a == b && first[0] && b[0] && strcmp(first, b),
          "strerror: the C runtime's buffer below 4 GiB, overwritten by the next call");
    check(!strcmp(setlocale(0, 0), "C"), "setlocale(LC_ALL, NULL)");
    struct lconv *l = localeconv();
    check(!strcmp(l->decimal_point, ".") && !strcmp(l->thousands_sep, "") && l->frac_digits == 127,
          "localeconv: the structure and its strings below 4 GiB");
    long t = 365L * 86400 + 3600 * 5 + 61;
    struct tm *g = gmtime(&t);
    check(g && g->tm_year == 71 && g->tm_mon == 0 && g->tm_mday == 1 && g->tm_hour == 5 && g->tm_min == 1 &&
              g->tm_sec == 1 && g->tm_wday == 5,
          "gmtime with msvcrt's 32-bit time_t");
    check(!strcmp(asctime(g), "Fri Jan 01 05:01:01 1971\n") || !strcmp(asctime(g), "Fri Jan  1 05:01:01 1971\n"),
          "asctime");
    char *cwd = _getcwd(0, 0);
    check(cwd && cwd[0] && cwd[1] == ':', "_getcwd(NULL): a string the program frees");
    free(cwd);
}

static void file_checks(void)
{
    FILE *out = __iob_func() + 1;
    check(out == &_iob[1] && _fileno(&_iob[2]) == 2 && _iob[1].file == 1, "_iob: stdin, stdout, stderr and _file");
    FILE *f = fopen("t32clib.txt", "w");
    check(f && f->file == _fileno(f) && f->file > 2, "fopen: a stand-in with its descriptor in _file");
    fputs("first line\n", f);
    fprintf(f, "%d %s %g\n", 42, "word", 2.5);
    fclose(f);
    f = fopen("t32clib.txt", "r");
    char line[64];
    int n = 0;
    char w[16];
    double d = 0;
    check(f && fgets(line, sizeof line, f) && !strcmp(line, "first line\n"), "fgets");
    long at = ftell(f);
    check(fscanf(f, "%d %15s %lf", &n, w, &d) == 3 && n == 42 && !strcmp(w, "word") && d == 2.5,
          "fscanf: an int, a string and a double through 32-bit pointers");
    fseek(f, at, 0);
    /* the inline getc of old msvcrt headers: --_cnt, then _filbuf */
    int c = --f->cnt >= 0 ? 0xff & *f->ptr++ : _filbuf(f);
    ungetc(c, f);
    int c2 = --f->cnt >= 0 ? 0xff & *f->ptr++ : _filbuf(f);
    check(c == '4' && c2 == '4' && ftell(f) == at + 1, "the inline getc (_filbuf), ungetc, ftell after fseek");
    while (fgets(line, sizeof line, f)) {
    }
    check((f->flag & 0x10) != 0, "end of file shows in _flag (_IOEOF), as msvcrt's feof macro reads it");
    check(fclose(f) == 0 && remove("t32clib.txt") == 0, "fclose, remove");
    int x = 0;
    unsigned u = 0;
    char s[8];
    check(sscanf("12 0x1f abc", "%d %x %7s", &x, &u, s) == 3 && x == 12 && u == 31 && !strcmp(s, "abc"), "sscanf");
}

static void errno_checks(void)
{
    *_errno() = 0;
    long v = strtol("99999999999999999999", 0, 10);
    int e1 = *_errno();
    *_errno() = 0;
    (void)strlen("x");
    check(v == 0x7fffffffL && e1 == 34 && *_errno() == 0, "errno: ERANGE from strtol, and the program's 0 stays");
}

static jmp_buf jb;
static int depth;
static void __attribute__((noinline)) deeper(int n)
{
    depth++;
    if (n) deeper(n - 1);
    else longjmp(jb, 7);
}

static int unwound;
static int __cdecl seh_handler(unsigned *rec, void *frame, void *ctx, void *dc)
{
    if (rec[1] & 2) unwound++;                          /* EH_UNWINDING */
    return 1;                                           /* ExceptionContinueSearch */
}

static unsigned fs0(void)
{
    unsigned v;
    __asm__ volatile("movl %%fs:0, %0" : "=r"(v));
    return v;
}

static void __attribute__((noinline)) in_seh_frame(void)
{
    struct { unsigned prev; void *handler; } reg = { fs0(), (void *)seh_handler };
    __asm__ volatile("movl %0, %%fs:0" : : "r"(&reg) : "memory");
    longjmp(jb, 3);
}

static int compares;
static int __cdecl cmp_jump(const void *a, const void *b)
{
    if (++compares == 3) longjmp(jb, 5);
    return *(const int *)a - *(const int *)b;
}

static int __cdecl cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static void jump_checks(void)
{
    volatile int r, round = 0;
    r = setjmp(jb);
    round++;
    if (round == 1) deeper(3);
    check(round == 2 && r == 7 && depth == 4, "longjmp from four frames down returns 7 at setjmp");
    r = setjmp(jb);
    if (!r) longjmp(jb, 0);
    check(r == 1, "longjmp(jb, 0) returns 1");
    unsigned before = fs0();
    r = setjmp(jb);
    if (!r) in_seh_frame();
    check(r == 3 && unwound == 1 && fs0() == before, "longjmp out of an SEH frame: its handler unwinds, fs:[0] back");
    int arr[6] = { 5, 3, 9, 1, 7, 2 };
    r = setjmp(jb);
    if (!r) qsort(arr, 6, sizeof *arr, cmp_jump);
    qsort(arr, 6, sizeof *arr, cmp_int);
    check(r == 5 && arr[0] == 1 && arr[5] == 9, "longjmp out of a qsort comparator, and qsort again after");
}

static int raised;
static void __cdecl on_signal(int s) { raised = s; }

static void misc_checks(void)
{
    char *p = _aligned_malloc(100, 64);
    check(p && !((unsigned)p & 63), "_aligned_malloc(100, 64)");
    p[99] = 1;
    _aligned_free(p);
    static const int sorted[] = { 1, 4, 9, 16, 25, 36 };
    int key = 16;
    const int *at = bsearch(&key, sorted, 6, sizeof *sorted, cmp_int);
    key = 17;
    check(at == &sorted[3] && !bsearch(&key, sorted, 6, sizeof *sorted, cmp_int), "bsearch with the program's comparator");
    void(__cdecl * old)(int) = signal(15, on_signal);
    int r = raise(15);
    check(!old && r == 0 && raised == 15 && signal(15, 0) == 0, "signal and raise: the program's handler, reset after");
}

void __cdecl start(void)
{
    float_checks();
    string_checks();
    file_checks();
    errno_checks();
    jump_checks();
    misc_checks();
    printf("t32clib: %d passed, %d failed\n", passed, failed);
    ExitProcess(failed != 0);
}
