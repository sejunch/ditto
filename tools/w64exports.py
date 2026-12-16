#!/usr/bin/env python3
"""Make the table of Windows DLL functions winrun provides.

Reads user/w64/*.c and finds the functions written for Windows programs:
their names start with the DLL they stand in for (k32_CreateFileW is
kernel32's CreateFileW).  Prints a C file of declarations and one table
entry for each.

SPDX-License-Identifier: MIT
"""
import re
import sys

PREFIX = {
    "k32": "kernel32",
    "nt": "ntdll",
    "bcp": "bcryptprimitives",
    "bcrypt": "bcrypt",
    "userenv": "userenv",
    "advapi32": "advapi32",
    "shell32": "shell32",
    "user32": "user32",
    "ws2": "ws2_32",
    "ole32": "ole32",
    "vcr": "vcruntime140",
}

DEF = re.compile(r"^WINAPI\b[^(;=]*?\b(" + "|".join(PREFIX) + r")_(\w+)\s*\(", re.M)
STUB = re.compile(r"^CAPTURE_STUB\((" + "|".join(PREFIX) + r")_(\w+),", re.M)
ASM = re.compile(r'"\.globl (' + "|".join(PREFIX) + r')_(\w+)\\n"')


def main():
    seen = {}
    for path in sys.argv[1:]:
        text = open(path, encoding="utf-8").read()
        for rx in (DEF, STUB, ASM):
            for m in rx.finditer(text):
                if rx is DEF:
                    # a definition, not a declaration: a body follows
                    rest = text[m.end():]
                    brace, semi = rest.find("{"), rest.find(";")
                    if brace < 0 or (0 <= semi < brace):
                        continue
                prefix, name = m.group(1), m.group(2)
                key = (PREFIX[prefix], name)
                if key in seen and seen[key] != path:
                    sys.exit("w64exports: %s_%s is defined in %s and %s" % (prefix, name, seen[key], path))
                seen[key] = path
    print("/* made by tools/w64exports.py from the sources in user/w64; do not edit */")
    syms = sorted({"%s_%s" % (p, n) for p in PREFIX for (d, n) in seen if PREFIX[p] == d})
    for s in syms:
        print("extern void %s(void);" % s)
    print("static const struct w64_export w64_exports[] = {")
    for (dll, name) in sorted(seen):
        prefix = [p for p in PREFIX if PREFIX[p] == dll][0]
        print('    {"%s", "%s", (void *)%s_%s},' % (dll, name, prefix, name))
    print("};")


main()
