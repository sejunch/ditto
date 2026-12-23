/*
 * t32reg.c: a 32-bit program for winrun's registry and folder listing.
 *
 * Makes HKCU\Software\DittoTest\A, writes and reads back a text value,
 * lists the parent's subkeys, deletes the tree and checks it is gone;
 * then makes a folder with one file and lists it, which should give ".",
 * ".." and the file, in that order.  Prints one letter for each check
 * that passes: "rwlgdf".
 *
 * SPDX-License-Identifier: MIT
 */
typedef unsigned short W;
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) void *__stdcall FindFirstFileW(const W *, void *);
__declspec(dllimport) int __stdcall FindNextFileW(void *, void *);
__declspec(dllimport) int __stdcall FindClose(void *);
__declspec(dllimport) int __stdcall CreateDirectoryW(const W *, void *);
__declspec(dllimport) void *__stdcall CreateFileW(const W *, unsigned, unsigned, void *, unsigned, unsigned, void *);
__declspec(dllimport) int __stdcall CloseHandle(void *);
__declspec(dllimport) long __stdcall RegCreateKeyExW(void *, const W *, unsigned, W *, unsigned, unsigned, void *, void **,
                                                    unsigned *);
__declspec(dllimport) long __stdcall RegSetValueExW(void *, const W *, unsigned, unsigned, const void *, unsigned);
__declspec(dllimport) long __stdcall RegQueryValueExW(void *, const W *, unsigned *, unsigned *, void *, unsigned *);
__declspec(dllimport) long __stdcall RegCloseKey(void *);
__declspec(dllimport) long __stdcall RegOpenKeyExW(void *, const W *, unsigned, unsigned, void **);
__declspec(dllimport) long __stdcall RegEnumKeyExW(void *, unsigned, W *, unsigned *, unsigned *, W *, unsigned *, void *);
__declspec(dllimport) long __stdcall RegDeleteTreeW(void *, const W *);

#define HKCU ((void *)0x80000001)
static void *out;
static void say(char c) { unsigned n; WriteFile(out, &c, 1, &n, 0); }

static int same(const W *a, const char *b)
{
    while (*b) if (*a++ != (W)*b++) return 0;
    return !*a;
}

void __stdcall start(void)
{
    out = GetStdHandle((unsigned)-11);
    static const W sub[] = { 'S','o','f','t','w','a','r','e','\\','D','i','t','t','o','T','e','s','t','\\','A',0 };
    static const W par[] = { 'S','o','f','t','w','a','r','e','\\','D','i','t','t','o','T','e','s','t',0 };
    static const W nm[] = { 'N','a','m','e',0 };
    static const W val[] = { 'h','i',0 };
    void *k = 0, *p = 0;
    unsigned disp = 0;
    if (!RegCreateKeyExW(HKCU, sub, 0, 0, 0, 0x20006, 0, &k, &disp) && k && disp == 1) say('r');
    W buf[8];
    unsigned t = 0, n = sizeof buf;
    if (!RegSetValueExW(k, nm, 0, 1, val, sizeof val) && !RegQueryValueExW(k, nm, 0, &t, buf, &n) && t == 1 &&
        n == sizeof val && same(buf, "hi"))
        say('w');
    RegCloseKey(k);
    W kn[16];
    unsigned kc = 16;
    if (!RegOpenKeyExW(HKCU, par, 0, 0x20019, &p) && !RegEnumKeyExW(p, 0, kn, &kc, 0, 0, 0, 0) && kc == 1 &&
        same(kn, "A") && RegEnumKeyExW(p, 1, kn, &kc, 0, 0, 0, 0) == 259)
        say('l');
    RegCloseKey(p);
    if (!RegDeleteTreeW(HKCU, par)) say('g');
    if (RegOpenKeyExW(HKCU, par, 0, 0x20019, &p) == 2) say('d');

    static const W dir[] = { 'C',':','\\','t','m','p','\\','t','3','2','d',0 };
    static const W file[] = { 'C',':','\\','t','m','p','\\','t','3','2','d','\\','a','.','t','x','t',0 };
    static const W pat[] = { 'C',':','\\','t','m','p','\\','t','3','2','d','\\','*',0 };
    CreateDirectoryW(dir, 0);
    CloseHandle(CreateFileW(file, 0x40000000, 0, 0, 2, 0x80, 0));
    static unsigned char fd[600];
    const char *want[] = { ".", "..", "a.txt" };
    int i = 0, good = 1;
    void *h = FindFirstFileW(pat, fd);
    if (h == (void *)-1) good = 0;
    else {
        do good = good && i < 3 && same((const W *)(fd + 44), want[i]), i++;
        while (FindNextFileW(h, fd));
        FindClose(h);
    }
    if (good && i == 3) say('f');
    say('\n');
    ExitProcess(0);
}
