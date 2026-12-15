/*
 * kallsyms.c: address -> function name, for backtraces and oops reports.
 *
 * The table is generated after a first link (tools/gen_kallsyms.py) and
 * linked into a section that sits after every function, so it does not
 * move them.  Lookup is a binary search over the sorted addresses.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/types.h>

extern const uint64_t kallsyms_count;
extern const uint64_t kallsyms_addrs[];
extern const uint32_t kallsyms_offsets[];
extern const char kallsyms_names[];
extern char __text_start[], __text_end[];

const char *ksym_lookup(uint64_t addr, uint64_t *off)
{
    uint64_t n = kallsyms_count;
    if (n == 0 || addr < (uint64_t)__text_start || addr >= (uint64_t)__text_end)
        return NULL;
    if (addr < kallsyms_addrs[0])
        return NULL;
    uint64_t lo = 0, hi = n;            /* find the last addr <= target */
    while (hi - lo > 1) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (kallsyms_addrs[mid] <= addr)
            lo = mid;
        else
            hi = mid;
    }
    if (off)
        *off = addr - kallsyms_addrs[lo];
    return kallsyms_names + kallsyms_offsets[lo];
}

/* Reverse lookup, used by tests and the debugger. */
uint64_t ksym_address(const char *name)
{
    for (uint64_t i = 0; i < kallsyms_count; i++) {
        const char *s = kallsyms_names + kallsyms_offsets[i];
        const char *a = name;
        while (*a && *a == *s) { a++; s++; }
        if (*a == 0 && *s == 0)
            return kallsyms_addrs[i];
    }
    return 0;
}
