#!/usr/bin/env python3
"""mkcabundle: certs/ca-certificates.crt from Mozilla's root list.

    tools/mkcabundle.py [DIR] [OUT]

DIR holds one PEM file per root, as Debian's and Ubuntu's ca-certificates
package installs Mozilla's list (/usr/share/ca-certificates/mozilla).  Each
root is written with its name above it, sorted by name, so a new list
shows as a readable diff.  Run it again to bring Ditto's roots up to date.

SPDX-License-Identifier: MIT
"""
import os
import sys


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/ca-certificates/mozilla"
    out = sys.argv[2] if len(sys.argv) > 2 else "certs/ca-certificates.crt"
    parts = []
    for f in sorted(os.listdir(src)):
        if not f.endswith(".crt"):
            continue
        pem = open(os.path.join(src, f)).read().strip()
        if pem.count("-----BEGIN CERTIFICATE-----") != 1 or "PRIVATE" in pem:
            sys.exit(f"{f}: not one certificate")
        parts.append(f"# {f[:-4].replace('_', ' ')}\n{pem}\n")
    if len(parts) < 100:
        sys.exit(f"only {len(parts)} roots in {src}")
    with open(out + ".tmp", "w") as w:
        w.write("# The root certificates Ditto trusts for TLS: Mozilla's list\n"
                "# (certs/README.md).  Made by tools/mkcabundle.py; do not edit.\n\n")
        w.write("\n".join(parts))
    os.replace(out + ".tmp", out)
    print(f"{out}: {len(parts)} roots")


if __name__ == "__main__":
    main()
