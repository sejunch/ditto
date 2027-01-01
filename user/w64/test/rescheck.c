/*
 * rescheck.exe and rescheck32.exe: a program's own resources through
 * kernel32's resource functions, built for x64 and for 32-bit Windows
 * from this one file and rescheck.rc (make check-pe, check-pe32):
 *
 *   - EnumResourceTypes, EnumResourceNames and EnumResourceLanguages
 *     (W, A and Ex) list what the resource compiler wrote: numbers as
 *     MAKEINTRESOURCE, names as strings readable during the callback;
 *   - a callback that returns FALSE stops the walk, which then fails
 *     with ERROR_RESOURCE_ENUM_USER_STOP; a type or name that isn't
 *     there fails with ERROR_RESOURCE_TYPE_NOT_FOUND / _NAME_NOT_FOUND;
 *   - FindResourceEx picks the language asked for, "#2" is the number 2,
 *     and LoadString reads a string table.
 *
 * With an argument it does one thing for the crash report's test:
 *
 *   rescheck crash      reads address 0x480 two calls deep (the report
 *                       names this program and the offset)
 *   rescheck missing    calls DittoNotThere, which winrun lacks: it
 *                       fails with ERROR_CALL_NOT_IMPLEMENTED (x64 only)
 *
 * Each check prints "ok" or "FAIL"; the last line counts them, and the
 * exit status is the number that failed.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "crt32.h"

#ifdef _WIN64
#define NAME "rescheck"
#else
#define NAME "rescheck32"
#endif

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

typedef BOOL(WINAPI *TYPEPROCW)(HMODULE, LPWSTR, LONG_PTR);
typedef BOOL(WINAPI *TYPEPROCA)(HMODULE, char *, LONG_PTR);
typedef BOOL(WINAPI *NAMEPROCW)(HMODULE, LPCWSTR, LPWSTR, LONG_PTR);
typedef BOOL(WINAPI *NAMEPROCA)(HMODULE, const char *, char *, LONG_PTR);
typedef BOOL(WINAPI *LANGPROCW)(HMODULE, LPCWSTR, LPCWSTR, WORD, LONG_PTR);

IMP BOOL WINAPI EnumResourceTypesW(HMODULE, TYPEPROCW, LONG_PTR);
IMP BOOL WINAPI EnumResourceTypesA(HMODULE, TYPEPROCA, LONG_PTR);
IMP BOOL WINAPI EnumResourceNamesW(HMODULE, LPCWSTR, NAMEPROCW, LONG_PTR);
IMP BOOL WINAPI EnumResourceNamesA(HMODULE, const char *, NAMEPROCA, LONG_PTR);
IMP BOOL WINAPI EnumResourceNamesExW(HMODULE, LPCWSTR, NAMEPROCW, LONG_PTR, DWORD, WORD);
IMP BOOL WINAPI EnumResourceLanguagesW(HMODULE, LPCWSTR, LPCWSTR, LANGPROCW, LONG_PTR);
IMP BOOL WINAPI EnumResourceLanguagesExW(HMODULE, LPCWSTR, LPCWSTR, LANGPROCW, LONG_PTR, DWORD, WORD);
IMP HANDLE WINAPI FindResourceW(HMODULE, LPCWSTR, LPCWSTR);
IMP HANDLE WINAPI FindResourceExW(HMODULE, LPCWSTR, LPCWSTR, WORD);
IMP HANDLE WINAPI LoadResource(HMODULE, HANDLE);
IMP void *WINAPI LockResource(HANDLE);
IMP DWORD WINAPI SizeofResource(HMODULE, HANDLE);
IMP void WINAPI SetLastError(DWORD);
IMP void *WINAPI GetProcAddress(HMODULE, const char *);
IMP int WINAPI LoadStringW(HMODULE, UINT, LPWSTR, int);
#ifdef _WIN64
IMP int WINAPI DittoNotThere(int, int);
#endif

#define RT_STRING ((LPCWSTR)6)
#define RT_RCDATA ((LPCWSTR)10)
#define ID(n) ((LPCWSTR)(ULONG_PTR)(n))
#define IS_ID(p) (((ULONG_PTR)(p) >> 16) == 0)
#define RESOURCE_ENUM_LN 1
#define RESOURCE_ENUM_MUI 2

static int checks, failures;

static void check(const char *what, int ok)
{
    checks++;
    if (!ok) failures++;
    printf("%s %s\n", ok ? "ok" : "FAIL", what);
}

static int weq(LPCWSTR w, const char *a)
{
    while (*a && *w == (WCHAR)*a) w++, a++;
    return !*a && !*w;
}

/* what a callback saw, as text: "10 MYTYPE 6 ..." */
static char seen[400];
static int nseen;

static void add(const char *s)
{
    size_t l = strlen(seen);
    snprintf(seen + l, sizeof seen - l, "%s%s", l ? " " : "", s);
    nseen++;
}

static void add_w(LPCWSTR w)
{
    char b[64];
    if (IS_ID(w)) {
        snprintf(b, sizeof b, "%u", (unsigned)(ULONG_PTR)w);
    } else {
        int i = 0;
        for (; w[i] && i < 63; i++) b[i] = w[i] < 128 ? (char)w[i] : '?';
        b[i] = 0;
    }
    add(b);
}

static void reset(void)
{
    seen[0] = 0;
    nseen = 0;
}

static int lp_ok = 1;

static BOOL WINAPI type_w(HMODULE m, LPWSTR t, LONG_PTR lp)
{
    if (lp != 1234) lp_ok = 0;
    add_w(t);
    return TRUE;
}

static BOOL WINAPI type_a(HMODULE m, char *t, LONG_PTR lp)
{
    char b[24];
    if (IS_ID(t)) snprintf(b, sizeof b, "%u", (unsigned)(ULONG_PTR)t), add(b);
    else add(t);
    return TRUE;
}

static BOOL WINAPI name_w(HMODULE m, LPCWSTR t, LPWSTR n, LONG_PTR lp)
{
    if (t != (LPCWSTR)lp) lp_ok = 0;       /* the type as the program gave it */
    add_w(n);
    return TRUE;
}

static BOOL WINAPI name_a(HMODULE m, const char *t, char *n, LONG_PTR lp)
{
    char b[24];
    if (IS_ID(n)) snprintf(b, sizeof b, "%u", (unsigned)(ULONG_PTR)n), add(b);
    else add(n);
    return TRUE;
}

static BOOL WINAPI name_stop(HMODULE m, LPCWSTR t, LPWSTR n, LONG_PTR lp)
{
    add_w(n);
    return FALSE;
}

static BOOL WINAPI lang_w(HMODULE m, LPCWSTR t, LPCWSTR n, WORD lang, LONG_PTR lp)
{
    char b[16];
    snprintf(b, sizeof b, "%04x", lang);
    add(b);
    return TRUE;
}

static const char *data_of(LPCWSTR type, LPCWSTR name, WORD lang, DWORD *size)
{
    HANDLE r = lang ? FindResourceExW(NULL, type, name, lang) : FindResourceW(NULL, name, type);
    *size = r ? SizeofResource(NULL, r) : 0;
    return r ? (const char *)LockResource(LoadResource(NULL, r)) : NULL;
}

/* two calls deep, so the report's stack has this program's frames */
static __declspec(noinline) int deeper(volatile int *p) { return *p + 1; }
static __declspec(noinline) int crash(int n) { return deeper((volatile int *)(ULONG_PTR)(0x480 + n)) * 2; }

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    if (argc > 1 && !strcmp(argv[1], "crash")) {
        SetLastError(0);                    /* for the report's list of last calls */
        GetModuleHandleW(NULL);
        printf("%s: reading 0x480\n", NAME);
        fflush(stdout);
        exit(crash(argc - 2));
    }
#ifdef _WIN64
    if (argc > 1 && !strcmp(argv[1], "missing")) {
        SetLastError(0);
        int r = DittoNotThere(1, 2);
        DWORD e = GetLastError();
        printf("%s: DittoNotThere returned %d, error %u\n", NAME, r, (unsigned)e);
        exit(r == 0 && e == 120 ? 0 : 1);
    }
#endif

    reset();
    BOOL ok = EnumResourceTypesW(NULL, type_w, 1234);
    check("EnumResourceTypesW lists the types, names first", ok && lp_ok && !strcmp(seen, "MYTYPE 6 10"));
    if (strcmp(seen, "MYTYPE 6 10")) printf("  saw: %s\n", seen);
    reset();
    ok = EnumResourceTypesA(NULL, type_a, 0);
    check("EnumResourceTypesA: the same, the name in ANSI", ok && !strcmp(seen, "MYTYPE 6 10"));

    reset();
    ok = EnumResourceNamesW(NULL, RT_RCDATA, name_w, (LONG_PTR)RT_RCDATA);
    check("EnumResourceNamesW(RT_RCDATA): a name, then the numbers in order", ok && lp_ok && !strcmp(seen, "ALPHA 1 2"));
    if (strcmp(seen, "ALPHA 1 2")) printf("  saw: %s\n", seen);
    reset();
    static const WCHAR mytype[] = { 'm', 'y', 'T', 'y', 'p', 'e', 0 };
    ok = EnumResourceNamesW(NULL, mytype, name_w, (LONG_PTR)mytype);
    check("EnumResourceNamesW by a type's name, in any case", ok && lp_ok && !strcmp(seen, "BETA 7"));
    reset();
    ok = EnumResourceNamesA(NULL, "MYTYPE", name_a, 0);
    check("EnumResourceNamesA by a type's name", ok && !strcmp(seen, "BETA 7"));
    reset();
    static const WCHAR hash10[] = { '#', '1', '0', 0 };
    ok = EnumResourceNamesW(NULL, hash10, name_w, (LONG_PTR)hash10);
    check("EnumResourceNamesW(\"#10\") is RT_RCDATA", ok && !strcmp(seen, "ALPHA 1 2"));

    reset();
    SetLastError(0);
    ok = EnumResourceNamesW(NULL, ID(99), name_w, (LONG_PTR)ID(99));
    check("EnumResourceNamesW of a type that isn't there: ERROR_RESOURCE_TYPE_NOT_FOUND",
          !ok && GetLastError() == 1813 && nseen == 0);
    reset();
    SetLastError(0);
    ok = EnumResourceNamesW(NULL, RT_RCDATA, name_stop, 0);
    check("a callback returning FALSE stops: ERROR_RESOURCE_ENUM_USER_STOP", !ok && GetLastError() == 15106 && nseen == 1);

    reset();
    ok = EnumResourceNamesExW(NULL, RT_RCDATA, name_w, (LONG_PTR)RT_RCDATA, RESOURCE_ENUM_LN, 0);
    check("EnumResourceNamesExW(RESOURCE_ENUM_LN)", ok && !strcmp(seen, "ALPHA 1 2"));
    reset();
    ok = EnumResourceNamesExW(NULL, RT_RCDATA, name_w, (LONG_PTR)RT_RCDATA, 0, 0);
    check("EnumResourceNamesExW(0): the module's own too", ok && !strcmp(seen, "ALPHA 1 2"));
    reset();
    ok = EnumResourceNamesExW(NULL, RT_RCDATA, name_w, (LONG_PTR)RT_RCDATA, RESOURCE_ENUM_MUI, 0);
    check("EnumResourceNamesExW(RESOURCE_ENUM_MUI) alone: no MUI file, nothing listed", !ok && nseen == 0);

    reset();
    ok = EnumResourceLanguagesW(NULL, RT_RCDATA, ID(2), lang_w, 0);
    check("EnumResourceLanguagesW: both languages of one name", ok && !strcmp(seen, "0409 0412"));
    if (strcmp(seen, "0409 0412")) printf("  saw: %s\n", seen);
    reset();
    ok = EnumResourceLanguagesExW(NULL, RT_RCDATA, ID(2), lang_w, 0, RESOURCE_ENUM_LN, 0x412);
    check("EnumResourceLanguagesExW for one language", ok && !strcmp(seen, "0412"));
    reset();
    SetLastError(0);
    ok = EnumResourceLanguagesW(NULL, RT_RCDATA, ID(77), lang_w, 0);
    check("EnumResourceLanguagesW of a name that isn't there: ERROR_RESOURCE_NAME_NOT_FOUND",
          !ok && GetLastError() == 1814);

    DWORD n;
    const char *d = data_of(RT_RCDATA, ID(2), 0x412, &n);
    check("FindResourceExW picks the Korean one", d && n == 2 && !memcmp(d, "ko", 2));
    d = data_of(RT_RCDATA, ID(2), 0x409, &n);
    check("FindResourceExW picks the English one", d && n == 2 && !memcmp(d, "en", 2));
    static const WCHAR hash1[] = { '#', '1', 0 }, alpha[] = { 'a', 'l', 'p', 'h', 'a', 0 };
    d = data_of(RT_RCDATA, hash1, 0, &n);
    check("FindResourceW(\"#1\") is number 1", d && n == 3 && !memcmp(d, "one", 3));
    d = data_of(RT_RCDATA, alpha, 0, &n);
    check("FindResourceW by name, in any case", d && n == 5 && !memcmp(d, "first", 5));
    SetLastError(0);
    check("FindResourceW of a name that isn't there: NULL, ERROR_RESOURCE_NAME_NOT_FOUND",
          !FindResourceW(NULL, ID(55), RT_RCDATA) && GetLastError() == 1814);

    WCHAR s[32];
    int len = LoadStringW(NULL, 5, s, 32);
    check("LoadStringW reads the string table", len == 5 && weq(s, "hello"));
    check("GetProcAddress finds EnumResourceNamesW",
          GetProcAddress(GetModuleHandleW((LPCWSTR)L"kernel32.dll"), "EnumResourceNamesW") != NULL);

    printf("%s: %d passed, %d failed\n", NAME, checks - failures, failures);
    fflush(stdout);
    exit(failures);
}
