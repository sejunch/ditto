/* t32: a small 32-bit Windows program for winrun --info32 (tools/petest.py): imports, one
 * of them a function winrun lacks, and a table of addresses for base relocations.
 * SPDX-License-Identifier: MIT */
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) int __stdcall DittoNotThere(void);
static const char *const words[] = { "a", "b", "c", "d" };   /* addresses: base relocations */
void __stdcall start(void)
{
    unsigned n;
    WriteFile(GetStdHandle(-11), words[1], 1, &n, 0);
    if (n == 99) DittoNotThere();
    ExitProcess(0);
}
