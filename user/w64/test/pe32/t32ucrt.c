/* t32ucrt: a 32-bit program on the Universal C Runtime, as Visual C++ 2015 and later link
 * one (tools/petest.c).  Its start does what the startup code of such a program does,
 * through the api-ms-win-crt-* DLLs and vcruntime140.dll: _set_app_type,
 * _configure_narrow_argv, __p___argc and __p___argv, the environment, an onexit table and
 * _crt_atexit.  Then printf and sprintf through __stdio_common_vfprintf and
 * __stdio_common_vsprintf with a 32-bit va_list (integers, 64-bit integers, doubles,
 * strings, width and precision from the arguments), the wide and the _s forms, a file
 * written, read back and closed, strtol, _errno, and the onexit table run in reverse.
 * It prints a line per check and "t32ucrt: N passed, M failed", and exit() runs the atexit
 * function, which prints "t32ucrt: atexit ran" last.
 * SPDX-License-Identifier: MIT */
typedef unsigned short wchar;
typedef char *va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap) __builtin_va_end(ap)
typedef struct { void *p; } FILE;
typedef void(__cdecl *onexit_fn)(void);
typedef struct { onexit_fn *first, *last, *end; } onexit_table;

__declspec(dllimport) void __cdecl _set_app_type(int);
__declspec(dllimport) int __cdecl _configure_narrow_argv(int);
__declspec(dllimport) int __cdecl _initialize_narrow_environment(void);
__declspec(dllimport) int *__cdecl __p___argc(void);
__declspec(dllimport) char ***__cdecl __p___argv(void);
__declspec(dllimport) char **__cdecl _get_initial_narrow_environment(void);
__declspec(dllimport) int __cdecl _initialize_onexit_table(onexit_table *);
__declspec(dllimport) int __cdecl _register_onexit_function(onexit_table *, onexit_fn);
__declspec(dllimport) int __cdecl _execute_onexit_table(onexit_table *);
__declspec(dllimport) int __cdecl _crt_atexit(onexit_fn);
__declspec(dllimport) __declspec(noreturn) void __cdecl exit(int);
__declspec(dllimport) int *__cdecl _errno(void);
__declspec(dllimport) long __cdecl strtol(const char *, char **, int);
__declspec(dllimport) FILE *__cdecl __acrt_iob_func(unsigned);
__declspec(dllimport) int __cdecl __stdio_common_vfprintf(unsigned long long, FILE *, const char *, void *, va_list);
__declspec(dllimport) int __cdecl __stdio_common_vsprintf(unsigned long long, char *, unsigned, const char *, void *,
                                                          va_list);
__declspec(dllimport) int __cdecl __stdio_common_vsnprintf_s(unsigned long long, char *, unsigned, unsigned,
                                                             const char *, void *, va_list);
__declspec(dllimport) int __cdecl __stdio_common_vswprintf(unsigned long long, wchar *, unsigned, const wchar *, void *,
                                                           va_list);
__declspec(dllimport) FILE *__cdecl fopen(const char *, const char *);
__declspec(dllimport) int __cdecl fclose(FILE *);
__declspec(dllimport) unsigned __cdecl fwrite(const void *, unsigned, unsigned, FILE *);
__declspec(dllimport) char *__cdecl fgets(char *, int, FILE *);
__declspec(dllimport) int __cdecl fflush(FILE *);
__declspec(dllimport) void *__cdecl malloc(unsigned);
__declspec(dllimport) void __cdecl free(void *);
__declspec(dllimport) void *__cdecl memset(void *, int, unsigned);
__declspec(dllimport) void *__cdecl memcpy(void *, const void *, unsigned);
__declspec(dllimport) unsigned __cdecl strlen(const char *);
__declspec(dllimport) int __cdecl strcmp(const char *, const char *);
__declspec(dllimport) char *__cdecl getenv(const char *);
__declspec(dllimport) int __cdecl remove(const char *);

int _fltused;    /* the compiler's mark that floating point is used */

static int passed, failed;

static int out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = __stdio_common_vfprintf(0, __acrt_iob_func(1), fmt, 0, ap);
    va_end(ap);
    return r;
}

static int format(char *buf, unsigned n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = __stdio_common_vsprintf(0, buf, n, fmt, 0, ap);
    va_end(ap);
    return r;
}

static int format_s(char *buf, unsigned n, unsigned count, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = __stdio_common_vsnprintf_s(0, buf, n, count, fmt, 0, ap);
    va_end(ap);
    return r;
}

static int wformat(wchar *buf, unsigned n, const wchar *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    /* the options a program's inline swprintf passes: _CRT_INTERNAL_PRINTF_LEGACY_WIDE_SPECIFIERS
     * (%s of a wide function is a wide string) */
    int r = __stdio_common_vswprintf(4, buf, n, fmt, 0, ap);
    va_end(ap);
    return r;
}

static void check(int ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    out("%s: %s\n", ok ? "통과" : "실패", what);
}

static char order[8];
static int norder;
static void __cdecl first(void) { order[norder++] = '1'; }
static void __cdecl second(void) { order[norder++] = '2'; }
static void __cdecl at_end(void) { out("t32ucrt: atexit ran\n"); }

static int wsame(const wchar *a, const char *b)
{
    while (*a && *a == (unsigned char)*b) a++, b++;
    return !*a && !*b;
}

void __cdecl start(void)
{
    _set_app_type(1);
    check(_configure_narrow_argv(2) == 0 && _initialize_narrow_environment() == 0,
          "_configure_narrow_argv, _initialize_narrow_environment");
    int argc = *__p___argc();
    char **argv = *__p___argv();
    check(argc == 2 && !strcmp(argv[1], "하나"), "__p___argc and __p___argv: the arguments");
    char **env = _get_initial_narrow_environment();
    int found = 0;
    for (int i = 0; env && env[i]; i++) found |= !strcmp(env[i], "T32UCRT=값");
    check(found && getenv("T32UCRT") && !strcmp(getenv("T32UCRT"), "값"), "the environment and getenv");

    onexit_table t;
    check(_initialize_onexit_table(&t) == 0 && _register_onexit_function(&t, first) == 0 &&
          _register_onexit_function(&t, second) == 0, "an onexit table");
    check(_crt_atexit(at_end) == 0, "_crt_atexit");

    char buf[256];
    int n = format(buf, sizeof buf, "%d|%5s|%-4x|%c|%%|%u", -42, "ab", 0xbeef, 'z', 4000000000u);
    check(n == (int)strlen(buf) && !strcmp(buf, "-42|   ab|beef|z|%|4000000000"),
          "__stdio_common_vsprintf: integers, strings, width, characters");
    format(buf, sizeof buf, "%lld %I64x %llu", -1234567890123ll, 0x123456789abcull, 18446744073709551615ull);
    check(!strcmp(buf, "-1234567890123 123456789abc 18446744073709551615"), "64-bit integers (ll, I64)");
    format(buf, sizeof buf, "%.3f %8.2f %e %g", 3.14159, -2.5, 1500.0, 0.0001);
    check(!strcmp(buf, "3.142    -2.50 1.500000e+03 0.0001"), "doubles (f, e, g) from the 32-bit va_list");
    format(buf, sizeof buf, "%*d|%.*s|%d", 6, 77, 2, "xyz", 9);
    check(!strcmp(buf, "    77|xy|9"), "width and precision from the arguments (*)");
    format(buf, sizeof buf, "%s %s", "첫째", "둘째");
    check(!strcmp(buf, "첫째 둘째"), "UTF-8 strings");
    n = format_s(buf, 8, (unsigned)-1, "%s", "too long for it");
    check(n == -1 && !strcmp(buf, "too lon"), "__stdio_common_vsnprintf_s with _TRUNCATE");
    wchar w[64];
    static const wchar wfmt[] = {'%', 'd', '-', '%', 's', 0};
    static const wchar ws[] = {'w', 'i', 'd', 'e', 0};
    wformat(w, 64, wfmt, 5, ws);
    check(wsame(w, "5-wide"), "__stdio_common_vswprintf");
    check(out("%s %d\n", "printf to stdout:", 1) == 20, "__stdio_common_vfprintf to stdout returns the length");

    const char *path = "t32ucrt.tmp";
    FILE *f = fopen(path, "w");
    int ok = f && fwrite("line one\nline two\n", 1, 18, f) == 18 && fclose(f) == 0;
    f = fopen(path, "r");
    char a[32] = "", b[32] = "";
    ok = ok && f && fgets(a, sizeof a, f) && fgets(b, sizeof b, f) && !strcmp(a, "line one\n") && !strcmp(b, "line two\n");
    if (f) fclose(f);
    remove(path);
    check(ok, "fopen, fwrite, fgets, fclose");

    char *end = 0;
    long v = strtol("  -123abc", &end, 10);
    check(v == -123 && end && *end == 'a', "strtol and its end pointer");
    strtol("99999999999999999999", 0, 10);
    check(*_errno() == 34, "_errno after an overflow (ERANGE)");

    char *m = malloc(100000);
    check(m != 0, "malloc and free of 100000 bytes");
    if (m) {
        memset(m, 7, 100000);
        free(m);
    }

    _execute_onexit_table(&t);
    check(norder == 2 && order[0] == '2' && order[1] == '1', "_execute_onexit_table runs the last registered first");

    out("t32ucrt: %d passed, %d failed\n", passed, failed);
    fflush(0);
    exit(failed);
}
