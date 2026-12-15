#!/usr/bin/env python3
"""dfstest.py: tests for mkfs.dittofs and fsck.dittofs on the build machine.

    python3 tools/dfstest.py build/host

Each case makes an image, damages it the way a crash, a bug or a bad disk
would, and checks that fsck.dittofs finds it, repairs it (exit 1), and
then finds nothing (exit 0), with every file still reading back right.
The image is read with tools/dfs.py, written apart from the C code.

SPDX-License-Identifier: MIT
"""
import hashlib
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dfs  # noqa: E402

BIN = sys.argv[1] if len(sys.argv) > 1 else "build/host"
MKFS = os.path.join(BIN, "mkfs.dittofs")
FSCK = os.path.join(BIN, "fsck.dittofs")
ENV = dict(os.environ, LANG="en_US.UTF-8")
failures = 0
cases = 0


def run(*args):
    p = subprocess.run(args, capture_output=True, text=True, env=ENV)
    return p.returncode, p.stdout + p.stderr


def fsck(img, *opts):
    return run(FSCK, *opts, img)


def check(cond, what, detail=""):
    global failures
    if not cond:
        failures += 1
        print(f"  FAIL: {what}")
        if detail:
            print("    " + detail.strip().replace("\n", "\n    "))


def make_tree(root):
    """A source tree that exercises every part of the format."""
    os.makedirs(f"{root}/etc/deep/er/still")
    with open(f"{root}/etc/hello.txt", "w") as f:
        f.write("안녕하세요, Ditto!\n")
    with open(f"{root}/etc/deep/er/still/leaf", "wb") as f:
        f.write(b"leaf\n")
    data = hashlib.sha256(b"seed").digest() * (5 * 1024 * 1024 // 32 + 7)
    with open(f"{root}/big.bin", "wb") as f:      # past the single indirect block
        f.write(data)
    with open(f"{root}/sparse.bin", "wb") as f:   # a hole in the middle
        f.write(b"start")
        f.seek(3 * 1024 * 1024)
        f.write(b"end")
    os.symlink("etc/hello.txt", f"{root}/short-link")
    os.symlink("x" * 200, f"{root}/long-link")
    os.link(f"{root}/etc/hello.txt", f"{root}/hard")
    os.mkfifo(f"{root}/fifo")
    os.mknod(f"{root}/null", 0o666 | stat.S_IFCHR, os.makedev(1, 3))
    os.makedirs(f"{root}/many")
    for i in range(300):                          # a directory of several blocks
        with open(f"{root}/many/file-{i:03d}-with-a-long-name", "w") as f:
            f.write(str(i))


def same_tree(img, root):
    """Every file under root reads back the same from the image."""
    bad = []
    for dirpath, dirs, files in os.walk(root):
        rel = dirpath[len(root):] or "/"
        names = img.ls(rel)
        for n in dirs + files:
            if n not in names:
                bad.append(f"{rel}/{n} missing")
                continue
            p = os.path.join(dirpath, n)
            st = os.lstat(p)
            ino = img.inode(names[n])
            if (ino["mode"] & 0o170000) != stat.S_IFMT(st.st_mode):
                bad.append(f"{rel}/{n} type")
            elif stat.S_ISREG(st.st_mode) and img.data(names[n]) != open(p, "rb").read():
                bad.append(f"{rel}/{n} contents")
            elif stat.S_ISLNK(st.st_mode) and img.data(names[n]).decode() != os.readlink(p):
                bad.append(f"{rel}/{n} link target")
    return bad


def case(name):
    global cases
    cases += 1
    print(f"{name}")


def fresh(tmp, tree=None, size="64M"):
    img = os.path.join(tmp, "t.img")
    if os.path.exists(img):
        os.unlink(img)
    args = [MKFS, "-q"] + (["-d", tree] if tree else []) + [img, size]
    rc, out = run(*args)
    check(rc == 0, "mkfs.dittofs", out)
    return img


def repaired(img, want_in_output):
    rc, out = fsck(img)
    check(rc == 1, f"fsck exits 1 after fixing (got {rc})", out)
    for w in want_in_output:
        check(w in out, f"fsck reports {w!r}", out)
    rc, out = fsck(img)
    check(rc == 0, f"fsck is clean afterwards (got {rc})", out)


def main():
    for tool in (MKFS, FSCK):
        if not os.access(tool, os.X_OK):
            sys.exit(f"dfstest: {tool} is missing; build it with make host-tools")
    tmp = tempfile.mkdtemp(prefix="dfstest.")
    tree = os.path.join(tmp, "tree")
    make_tree(tree)
    try:
        case("mkfs makes a clean, empty file system")
        img = fresh(tmp)
        rc, out = fsck(img)
        check(rc == 0, "fsck clean", out)
        i = dfs.Image(img)
        check(i.sb["crc_ok"], "superblock checksum")
        check(set(i.ls("/")) == {".", "..", "lost+found"}, "root holds lost+found", str(i.ls("/")))
        check(i.inode(2)["nlink"] == 3, "root link count")
        i.close()

        case("mkfs refuses to overwrite a DittoFS without -f")
        rc, out = run(MKFS, "-q", img)
        check(rc != 0, "refused", out)
        rc, out = run(MKFS, "-q", "-f", img)
        check(rc == 0, "-f overwrites", out)

        case("mkfs -d copies a tree: big files, holes, links, devices, large directories")
        img = fresh(tmp, tree)
        rc, out = fsck(img)
        check(rc == 0, "fsck clean", out)
        i = dfs.Image(img)
        check(same_tree(i, tree) == [], "contents", "\n".join(same_tree(i, tree)))
        check(i.ls("/")["hard"] == i.ls("/etc")["hello.txt"], "hard link shares an inode")
        check(i.inode(i.ls("/")["hard"])["nlink"] == 2, "hard link count")
        sp = i.inode(i.ls("/")["sparse.bin"])
        check(sp["blocks"] == 3 * 8, f"sparse file has 2 blocks and an indirect block (has {sp['blocks'] // 8})")
        nul = i.inode(i.ls("/")["null"])
        check(nul["rdev"] == (1 << 8) | 3, "device number")
        check(i.inode(i.ls("/")["many"])["size"] >= 3 * dfs.BS, "many-entry directory spans blocks")
        check(i.inode(2)["nlink"] == 2 + 3, "root counts its subdirectories")
        i.close()

        case("fsck -n reports and changes nothing")
        i = dfs.Image(img)
        f = i.ls("/etc")["hello.txt"]
        i.put_inode(f, {"nlink": 7})
        i.close()
        before = open(img, "rb").read()
        rc, out = fsck(img, "-n")
        check(rc == 4, f"exit 4 (got {rc})", out)
        check(open(img, "rb").read() == before, "image unchanged")
        repaired(img, ["link count 7, should be 2"])

        case("wrong bitmaps and free counts")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        big = i.inode(i.ls("/")["big.bin"])
        i.set_bit("b", big["block"][3], 0)            # a used block marked free
        i.set_bit("b", i.sb["block_count"] - 1, 1)    # a free block marked used
        i.set_bit("i", 4000, 1)
        i.put_super({"free_blocks": 5})
        i.close()
        repaired(img, ["block bitmap is wrong in 2 places", "inode bitmap", "free counts"])

        case("a file without a name goes to lost+found")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        target = i.ls("/")["big.bin"]
        for (blk, off, ino, rec, typ, name) in i.entries(2):
            if name == "big.bin":
                b = i.block(blk)
                struct.pack_into("<I", b, off, 0)
                i.write_block(blk, b)
        i.close()
        repaired(img, ["has no name; moving it to lost+found"])
        i = dfs.Image(img)
        lf = i.ls("/lost+found")
        check(f"#{target}" in lf, "found in lost+found", str(lf))
        check(i.data(lf[f"#{target}"]) == open(f"{tree}/big.bin", "rb").read(), "contents intact")
        i.close()

        case("an unlinked inode with no links is freed (an orphan left by a crash)")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        target = i.ls("/")["big.bin"]
        for (blk, off, ino, rec, typ, name) in i.entries(2):
            if name == "big.bin":
                b = i.block(blk)
                struct.pack_into("<I", b, off, 0)
                i.write_block(blk, b)
        i.put_inode(target, {"nlink": 0, "flags": 1})
        i.put_super({"orphan_head": target})
        free_before = i.sb["free_blocks"]
        i.close()
        repaired(img, ["is an orphan; freeing it", "orphan list"])
        i = dfs.Image(img)
        check(i.inode(target)["mode"] == 0, "inode freed")
        check(i.sb["free_blocks"] > free_before + 1000, "its blocks are free again")
        i.close()

        case("a directory without a name is reconnected and its '..' fixed")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        d = i.lookup("/etc/deep")
        for (blk, off, ino, rec, typ, name) in i.entries(i.lookup("/etc")):
            if name == "deep":
                b = i.block(blk)
                struct.pack_into("<I", b, off, 0)
                i.write_block(blk, b)
        i.close()
        repaired(img, [f"directory {d} is not connected"])
        i = dfs.Image(img)
        check(i.ls(f"/lost+found/#{d}/er/still")["leaf"] > 0, "subtree intact")
        check(i.ls(f"/lost+found/#{d}")[".."] == i.lookup("/lost+found"), "'..' points at lost+found")
        i.close()

        case("a block used by two files")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        a, b = i.ls("/")["big.bin"], i.ls("/etc")["deep"]
        leaf = i.lookup("/etc/deep/er/still/leaf")
        stolen = i.inode(a)["block"][0]
        blocks = i.inode(leaf)["block"]
        blocks[0] = stolen
        i.put_inode(leaf, {"block": blocks})
        i.close()
        repaired(img, ["used twice"])

        case("damaged inode checksum, bad block numbers, blocks past the end")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        hello = i.ls("/etc")["hello.txt"]
        i.put_inode(hello, {"uid": 99}, fix_crc=False)
        leaf = i.lookup("/etc/deep/er/still/leaf")
        bl = i.inode(leaf)["block"]
        bl[0] = 999999999
        i.put_inode(leaf, {"block": bl})
        sp = i.ls("/")["sparse.bin"]
        bl = i.inode(sp)["block"]
        bl[5] = bl[0]                                   # also a second use of the block
        i.put_inode(sp, {"block": bl, "size": 10})
        i.close()
        repaired(img, ["bad checksum", "bad block number", "past the end", "points at a free inode"])

        case("damaged directory records")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        ents = i.entries(i.lookup("/many"))
        blk, off = ents[10][0], ents[10][1]
        b = i.block(blk)
        struct.pack_into("<H", b, off + 4, 3)          # rec_len not a multiple of 4
        i.write_block(blk, b)
        i.close()
        repaired(img, ["damaged record"])

        case("the journal: a committed transaction is replayed")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        leaf = i.lookup("/etc/deep/er/still/leaf")
        ino = i.inode(leaf)
        newdata = bytearray(b"written by the journal\n".ljust(dfs.BS, b"\0"))
        newdata[0:4] = struct.pack("<I", dfs.JMAGIC)    # the copy must be escaped
        i.journal_commit({ino["block"][0]: newdata})
        i.close()
        # A hand-made transaction is not escaped; check that the escaped
        # form, which is what the kernel writes, also works.
        i = dfs.Image(img)
        j = i.sb["journal_start"]
        d = i.block(j + 1)
        struct.pack_into("<I", d, 24 + 8, 3)              # tag flags: ESCAPED | LAST
        tags = d[24:24 + 16]
        struct.pack_into("<I", d, 20, dfs.crc32c(tags))
        i.write_block(j + 1, d)
        c = i.block(j + 2)
        c[0:4] = b"\0\0\0\0"
        i.write_block(j + 2, c)
        i.close()
        rc, out = fsck(img)
        check(rc == 0 and "replayed 1 blocks" in out, f"replayed (exit {rc})", out)
        i = dfs.Image(img)
        check(i.block(ino["block"][0]) == newdata, "home block written")
        rc, out = fsck(img)
        check("replayed" not in out, "the transaction is retired", out)
        i.close()

        case("a damaged copy in the journal is discarded, not replayed")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        home = i.inode(i.lookup("/etc/deep/er/still/leaf"))["block"][0]
        before = i.block(home)
        i.journal_commit({home: bytearray(b"x" * dfs.BS)})
        j = i.sb["journal_start"]
        c = i.block(j + 2)
        c[100] ^= 1
        i.write_block(j + 2, c)
        i.close()
        rc, out = fsck(img)
        check(rc == 0 and "discarding" in out, f"discarded (exit {rc})", out)
        i = dfs.Image(img)
        check(i.block(home) == before, "home block untouched")
        i.close()

        case("a torn transaction (no commit block) is ignored")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        home = i.inode(i.lookup("/etc/deep/er/still/leaf"))["block"][0]
        before = i.block(home)
        i.journal_commit({home: bytearray(b"y" * dfs.BS)})
        i.write_block(i.sb["journal_start"] + 3, bytearray(dfs.BS))
        i.close()
        rc, out = fsck(img)
        check(rc == 0 and "replayed" not in out, f"ignored (exit {rc})", out)
        i = dfs.Image(img)
        check(i.block(home) == before, "home block untouched")
        i.close()

        case("a lost lost+found is made again")
        img = fresh(tmp, tree)
        i = dfs.Image(img)
        lf = i.lookup("/lost+found")
        i.put_inode(lf, {"mode": 0, "nlink": 0, "size": 0, "blocks": 0, "block": [0] * 15})
        target = i.ls("/")["big.bin"]
        for (blk, off, ino, rec, typ, name) in i.entries(2):
            if name == "big.bin":
                b = i.block(blk)
                struct.pack_into("<I", b, off, 0)
                i.write_block(blk, b)
        i.close()
        repaired(img, ["made lost+found", "has no name"])
        i = dfs.Image(img)
        check(f"#{target}" in i.ls("/lost+found"), "reconnected", str(i.ls("/lost+found")))
        i.close()

        case("an image too small is refused, a file is grown to the size asked")
        img = os.path.join(tmp, "small.img")
        rc, out = run(MKFS, "-q", img, "100K")
        check(rc != 0, "refused", out)
        rc, out = run(MKFS, "-q", "-L", "작은디스크", img, "2M")
        check(rc == 0 and os.path.getsize(img) == 2 * 1024 * 1024, "2M image", out)
        i = dfs.Image(img)
        check(i.sb["label"].rstrip(b"\0").decode() == "작은디스크", "Korean label")
        i.close()
        rc, out = fsck(img)
        check(rc == 0, "clean", out)
    finally:
        shutil.rmtree(tmp)
    print(f"dfstest: {cases} cases, {failures} failures")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
