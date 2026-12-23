#!/usr/bin/env python3
"""claudetest: Node.js and Claude Code, unmodified, on Ditto.

    python3 tools/claudetest.py build/ditto.bin build/ditto-initramfs.cpio [NODE_DIR]

NODE_DIR is a Node.js folder (bin/node, lib/node_modules) with the npm
package @anthropic-ai/claude-code installed in it ($CLAUDE_NODE, or
/opt/node22 when that has it).  tools/mkrootfs.c copies it onto a
small Ubuntu disk (--node), which is for this test only: Claude Code is
Anthropic's and is not part of Ditto (rootfs/bin/claude installs it on
the user's machine with Anthropic's own installer).

Ditto boots with the disk, mounts it as the Linux programs' disk is
mounted, and checks inside chroot: node runs a script, reads a file with
fs.promises (fstat through statx(AT_EMPTY_PATH)), a timer and a child
process work; `claude --version` names its version; and `claude` on the
terminal draws its welcome screen ("Welcome to Claude Code").  The test
machine has no network, so the screen then says it cannot reach
Anthropic, which is expected here.

Skipped when there is no such Node folder.

SPDX-License-Identifier: MIT
"""
import os
import re
import subprocess
import sys
import tempfile
import shutil

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dittovm import Ditto  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
# the build tools (tools/*.c), built into build/host
TOOLS = os.environ.get("DITTO_TOOLS") or os.path.join(os.path.dirname(HERE), "build", "host")
PKG = os.path.join("lib", "node_modules", "@anthropic-ai", "claude-code")

SCRIPT = r"""export HOME=/root PATH=/usr/bin:/bin TERM=xterm-256color
node -e 'console.log("node", 1 + 2)'
node -e 'require("fs").promises.readFile("/etc/os-release", "utf8").then(t => console.log("fsread", t.length > 0))'
node -e 'setTimeout(() => console.log("timer fired"), 50)'
node -e 'console.log("child", require("child_process").execSync("echo hi").toString().trim())'
claude --version
mkdir -p /root/proj && cd /root/proj
timeout --foreground -s KILL 120 claude
echo "claude ended"
"""


def main():
    kernel, initrd = sys.argv[1:3]
    src = sys.argv[3] if len(sys.argv) > 3 else os.environ.get("CLAUDE_NODE", "/opt/node22")
    if not os.path.isfile(os.path.join(src, "bin", "node")) or not os.path.isdir(os.path.join(src, PKG)) \
            or not shutil.which("mkfs.ext4") or not shutil.which("dpkg-query"):
        print("claudetest: skipped (needs a Node.js folder with @anthropic-ai/claude-code, and a Debian or Ubuntu host)")
        return 0
    tmp = tempfile.mkdtemp(prefix="claudetest-")
    fails = []
    try:
        # a Node folder with only npm and Claude Code in it
        nd = os.path.join(tmp, "node")
        os.makedirs(os.path.join(nd, "bin"))
        os.makedirs(os.path.join(nd, "lib", "node_modules", "@anthropic-ai"))
        shutil.copy2(os.path.join(src, "bin", "node"), os.path.join(nd, "bin", "node"))
        shutil.copytree(os.path.join(src, PKG), os.path.join(nd, PKG), symlinks=True)
        os.symlink("../" + PKG + "/cli.js", os.path.join(nd, "bin", "claude"))
        img = os.path.join(tmp, "node.img")
        subprocess.run([os.path.join(TOOLS, "mkrootfs"), img, "2048", "--node=" + nd],
                       check=True, stdout=subprocess.DEVNULL)
        sh = os.path.join(tmp, "check.sh")
        with open(sh, "w") as f:
            f.write(SCRIPT)
        subprocess.run(["debugfs", "-w", "-R", f"write {sh} /root/check.sh", img], check=True, capture_output=True)
        vm = Ditto(kernel, initrd, [img], mem="3072M")
        try:
            for c in ("mount /dev/vda /mnt", "mount --bind /dev /mnt/dev", "mount -t proc proc /mnt/proc",
                      "mount -t tmpfs tmpfs /mnt/tmp"):
                vm.run(c)
            out, st = vm.run("chroot /mnt /bin/bash /root/check.sh", t=900)
            vm.run("umount /mnt/tmp; umount /mnt/proc; umount /mnt/dev; umount /mnt")
        finally:
            vm.close()
        plain = re.sub(r"\x1b\[[0-9;?<>=]*[A-Za-z~]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)", "", out)
        squashed = re.sub(r"\s+", "", plain)
        checks = [
            ("node runs a script", "node 3" in plain),
            ("fs.promises.readFile (fstat of an open file)", "fsread true" in plain),
            ("a timer fires", "timer fired" in plain),
            ("a child process", "child hi" in plain),
            ("claude --version", re.search(r"\d+\.\d+\.\d+ \(Claude Code\)", plain) is not None),
            ("claude draws its welcome screen on the terminal", "WelcometoClaudeCode" in squashed),
        ]
        for name, ok in checks:
            print(f"claudetest: {'ok   ' if ok else 'FAIL:'} {name}")
            if not ok:
                fails.append(name)
        if fails:
            print(plain[-3000:])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if fails:
        print(f"claudetest: {len(fails)} failed")
        return 1
    print("claudetest: all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
