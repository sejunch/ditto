/* t32: a small 32-bit Windows program for winrun (tools/petest.py): imports, one of them a
 * function winrun lacks, and a table of addresses for base relocations.  Run, it prints
 * "bcdef" and ends with status 0: c, a value round trip through SetLastError and GetLastError;
 * d, the same through a function found with LoadLibraryA and GetProcAddress; e, memory from
 * VirtualAlloc, written, made read-only with VirtualProtect and freed; f, the thread block
 * through fs: (its self pointer, the end of the exception chain, the process block).
 * Built with -DMISS it calls the function winrun lacks; with -DRET it returns 7 from its
 * entry instead of calling ExitProcess (Windows then ends the process with that status).
 * SPDX-License-Identifier: MIT */
unsigned long __readfsdword(unsigned long);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) void __stdcall SetLastError(unsigned);
__declspec(dllimport) unsigned __stdcall GetLastError(void);
__declspec(dllimport) void *__stdcall LoadLibraryA(const char *);
__declspec(dllimport) void *__stdcall GetProcAddress(void *, const char *);
__declspec(dllimport) void *__stdcall VirtualAlloc(void *, unsigned long, unsigned, unsigned);
__declspec(dllimport) int __stdcall VirtualProtect(void *, unsigned long, unsigned, unsigned *);
__declspec(dllimport) int __stdcall VirtualFree(void *, unsigned long, unsigned);
__declspec(dllimport) int __stdcall DittoNotThere(void);
static const char *const words[] = { "a", "b", "c", "d" };   /* addresses: base relocations */
unsigned __stdcall start(void)
{
    unsigned n;
    void *out = GetStdHandle(-11);
    WriteFile(out, words[1], 1, &n, 0);
    SetLastError(0x12345678);
    if (GetLastError() == 0x12345678) WriteFile(out, words[2], 1, &n, 0);
    void *k32 = LoadLibraryA("KERNEL32.dll");
    void(__stdcall *set)(unsigned) = (void(__stdcall *)(unsigned))GetProcAddress(k32, "SetLastError");
    if (set && !LoadLibraryA("ditto-no-such.dll") && GetLastError() == 126 && !GetProcAddress(k32, "NoSuchFunction")) {
        set(77);
        if (GetLastError() == 77) WriteFile(out, words[3], 1, &n, 0);
    }
    volatile unsigned *mem = VirtualAlloc(0, 70000, 0x3000, 4);
    unsigned old = 0;
    if (mem) {
        mem[17000] = 0xabcd;
        if (mem[17000] == 0xabcd && VirtualProtect((void *)mem, 4096, 2, &old) && mem[0] == 0 &&
            VirtualFree((void *)mem, 0, 0x8000))
            WriteFile(out, "e", 1, &n, 0);
    }
    unsigned self = __readfsdword(0x18), peb = __readfsdword(0x30);
    if (self && __readfsdword(0) == 0xffffffffu && *(unsigned *)self == 0xffffffffu && peb &&
        ((unsigned *)peb)[0xa4 / 4] == 10)
        WriteFile(out, "f", 1, &n, 0);
#ifdef MISS
    DittoNotThere();
#else
    if (n == 99) DittoNotThere();
#endif
#ifdef RET
    return 7;
#else
    ExitProcess(0);
    return 1;
#endif
}
