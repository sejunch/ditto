#!/usr/bin/env python3
"""mkimports: import libraries for a Windows program that winrun runs.

    python3 mkimports.py EXPORTS_INC OBJ_DIR OUT_DIR

Looks at what the objects in OBJ_DIR use and do not define (llvm-nm), finds
each name in winrun's export table (build/user/w64/exports.inc, made by
tools/w64exports.py) and writes one .def and one import library
(llvm-dlltool) per DLL into OUT_DIR.  A name winrun does not export is an
error: the program would stop at load time on Ditto anyway.

SPDX-License-Identifier: MIT
"""
import glob
import os
import re
import subprocess
import sys

# when winrun exports a name from more than one DLL, the first DLL here wins
ORDER = ("opengl32", "ws2_32", "winmm", "comctl32", "user32", "gdi32", "kernel32", "advapi32", "shell32",
         "psapi", "mscrt", "crt")
DLL = {"opengl32": "opengl32", "ws2_32": "wsock32", "winmm": "winmm", "comctl32": "comctl32",
       "crt": "msvcrt", "mscrt": "msvcrt", "kernel32": "kernel32", "user32": "user32", "gdi32": "gdi32",
       "advapi32": "advapi32", "shell32": "shell32", "psapi": "psapi"}


def main():
    inc, objdir, out = sys.argv[1:4]
    have = {}
    for group, name in re.findall(r'\{"(\w+)", "(\w+)"', open(inc).read()):
        have.setdefault(name, set()).add(group)
    undefined, defined = set(), set()
    for o in sorted(glob.glob(os.path.join(objdir, "*.obj"))):
        nm = subprocess.run(["llvm-nm", o], capture_output=True, text=True, check=True).stdout
        for line in nm.splitlines():
            p = line.split()
            if len(p) == 2 and p[0] == "U":
                undefined.add(p[1])
            elif len(p) == 3 and p[1].isupper():    # a file's static functions do not count
                defined.add(p[2])
    need = {n[6:] if n.startswith("__imp_") else n for n in undefined - defined}
    per_dll, missing = {}, []
    for name in sorted(need):
        groups = have.get(name, set())
        group = next((g for g in ORDER if g in groups), None)
        if group is None:
            missing.append(name)
        else:
            per_dll.setdefault(DLL[group], []).append(name)
    if missing:
        sys.exit("mkimports: winrun does not export: " + " ".join(missing))
    os.makedirs(out, exist_ok=True)
    for dll, names in sorted(per_dll.items()):
        d = os.path.join(out, dll + ".def")
        with open(d, "w") as f:
            f.write("LIBRARY %s.dll\nEXPORTS\n" % dll + "".join(n + "\n" for n in names))
        subprocess.run(["llvm-dlltool", "-m", "i386:x86-64", "-d", d, "-l", os.path.join(out, dll + ".lib")],
                       check=True)
    print("  IMPORTS  " + ", ".join("%s %d" % (d, len(n)) for d, n in sorted(per_dll.items())))


if __name__ == "__main__":
    main()
