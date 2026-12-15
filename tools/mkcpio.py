#!/usr/bin/env python3
"""Build a cpio "newc" archive (the initramfs format) without the cpio tool.

usage: mkcpio.py OUT SPEC...
  SPEC is  dest=src      a file (mode from src)
           dest/=srcdir/ a directory and the files directly in srcdir
           dest/         a directory
           dest@target   a symbolic link
"""
import os
import stat
import sys

def header(ino, mode, size, name, nlink=1):
    fields = [ino, mode, 0, 0, nlink, 0, size, 0, 0, 0, 0, len(name) + 1, 0]
    return b"070701" + b"".join(b"%08X" % f for f in fields)

def pad4(n):
    return b"\0" * ((4 - n % 4) % 4)

def main():
    out, specs = sys.argv[1], sys.argv[2:]
    data = bytearray()
    ino = 1
    def add(name, mode, body=b""):
        nonlocal ino
        nb = name.encode() + b"\0"
        h = header(ino, mode, len(body), name.encode())
        data.extend(h + nb + pad4(len(h) + len(nb)))
        data.extend(body + pad4(len(body)))
        ino += 1
    for s in specs:
        if "=" in s and s.split("=", 1)[0].endswith("/"):
            dest, src = s.split("=", 1)
            add(dest.strip("/"), stat.S_IFDIR | 0o755)
            for name in sorted(os.listdir(src)):
                path = os.path.join(src, name)
                if os.path.isfile(path):
                    with open(path, "rb") as f:
                        add(dest.strip("/") + "/" + name,
                            stat.S_IFREG | (os.stat(path).st_mode & 0o7777), f.read())
        elif "=" in s:
            dest, src = s.split("=", 1)
            st = os.stat(src)
            with open(src, "rb") as f:
                add(dest.lstrip("/"), stat.S_IFREG | (st.st_mode & 0o7777), f.read())
        elif "@" in s:
            dest, target = s.split("@", 1)
            add(dest.lstrip("/"), stat.S_IFLNK | 0o777, target.encode())
        elif s.endswith("/"):
            add(s.strip("/"), stat.S_IFDIR | 0o755)
        else:
            sys.exit("mkcpio: bad spec " + s)
    add("TRAILER!!!", 0)
    data.extend(b"\0" * ((512 - len(data) % 512) % 512))
    with open(out, "wb") as f:
        f.write(data)

if __name__ == "__main__":
    main()
