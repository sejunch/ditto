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
    "gdi32": "gdi32",
    "opengl32": "opengl32",
    "glu32": "glu32",
    "ws2": "ws2_32",
    "winmm": "winmm",
    "comctl32": "comctl32",
    "ole32": "ole32",
    "oleaut32": "oleaut32",
    "shlwapi": "shlwapi",
    "psapi": "psapi",
    "secur32": "secur32",
    "version": "version",
    "wininet": "wininet",
    "vcr": "vcruntime140",
    "crt": "crt",           # the C runtime: msvcrt, ucrtbase, api-ms-win-crt-*, vcruntime140
    "mscrt": "mscrt",       # where old msvcrt.dll differs from ucrt (searched first for msvcrt)
}

DEF = re.compile(r"^WINAPI\b[^(;=]*?\b(" + "|".join(PREFIX) + r")_(\w+)\s*\(", re.M)
# a function made by a macro, named by its first argument: CAPTURE_STUB(nt_RtlCaptureContext, ...)
STUB = re.compile(r"^[A-Z][A-Z0-9_]*\((" + "|".join(PREFIX) + r")_(\w+)\s*[,)]", re.M)
# data a program imports: W64_DATA char **crt___initenv;
DATA = re.compile(r"^W64_DATA\b[^;=(]*?\b(" + "|".join(PREFIX) + r")_(\w+)\s*[\[=;]", re.M)
ASM = re.compile(r'"\.globl (' + "|".join(PREFIX) + r')_(\w+)\\n"')


def main():
    seen = {}
    data = set()
    for path in sys.argv[1:]:
        text = open(path, encoding="utf-8").read()
        for rx in (DEF, STUB, ASM, DATA):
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
                if rx is DATA:
                    data.add(key)
    print("/* made by tools/w64exports.py from the sources in user/w64; do not edit */")
    syms = sorted({"%s_%s" % (p, n) for p in PREFIX for (d, n) in seen if PREFIX[p] == d})
    for s in syms:
        print("extern void %s(void);" % s)
    print("static const struct w64_export w64_exports[] = {")
    for (dll, name) in sorted(seen):
        prefix = [p for p in PREFIX if PREFIX[p] == dll][0]
        print('    {"%s", "%s", (void *)%s_%s, %d},' % (dll, name, prefix, name, (dll, name) in data))
    print("};")


main()
