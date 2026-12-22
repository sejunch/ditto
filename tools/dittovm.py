"""dittovm: Ditto in QEMU, driven from its serial shell one command at a time.

Used by the test scripts that need a running Ditto and a disk image.

SPDX-License-Identifier: MIT
"""
import os
import re
import select
import subprocess
import time

QEMU = os.environ.get("QEMU", "qemu-system-x86_64")


class Ditto:
    def __init__(self, kernel, initrd, disks=(), mem="1024M", append="console=ttyS0",
                 drives=(), cpus=None, extra=()):
        cpus = cpus or int(os.environ.get("DITTO_CPUS", "1"))
        cmd = [QEMU, "-m", mem, "-smp", str(cpus), "-no-reboot", "-kernel", kernel, "-initrd", initrd,
               "-append", append, "-display", "none", "-serial", "stdio", "-monitor", "none"]
        if os.environ.get("DITTO_CPU"):       # a CPU model, e.g. max (FSGSBASE, SMAP)
            cmd += ["-cpu", os.environ["DITTO_CPU"]]
        for d in disks:
            cmd += ["-drive", f"file={d},if=virtio,format=raw"]
        for d in drives:            # raw -drive specs, e.g. fat:rw:16:DIR
            cmd += ["-drive", d]
        cmd += list(extra)          # more QEMU options, e.g. a sound card
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
        self.buf = b""
        if self.wait(b"# ", 90) is None:
            self.close()
            raise RuntimeError("Ditto did not boot to a shell")

    def wait(self, tok, t):
        end = time.time() + t
        while tok not in self.buf and time.time() < end:
            r, _, _ = select.select([self.p.stdout], [], [], 0.2)
            if r:
                d = os.read(self.p.stdout.fileno(), 65536)
                if not d:
                    break
                self.buf += d
        if tok not in self.buf:
            return None
        i = self.buf.find(tok)
        out, self.buf = self.buf[:i], self.buf[i + len(tok):]
        return out.decode("utf-8", "replace")

    def run(self, cmd, t=300):
        """Output of cmd (without the echoed line) and its exit status."""
        self.p.stdin.write((cmd + "; echo __S$?__E''ND__\n").encode())
        self.p.stdin.flush()
        out = self.wait(b"__E" + b"ND__", t)
        if out is None:
            raise RuntimeError(f"no answer to: {cmd}")
        i = out.rfind("__S")
        status = int(out[i + 3:].split("__")[0]) if i >= 0 else -1
        body = out[:i]
        j = body.rfind("E''ND__")
        body = body[j + 7:] if j >= 0 else body
        body = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", body.replace("\r", ""))
        lines = [l for l in body.split("\n") if l.strip() and "root@ditto" not in l]
        return "\n".join(lines), status

    def poweroff(self, t=60):
        """Power off cleanly, so QEMU writes back what it buffers (vvfat)."""
        self.p.stdin.write(b"poweroff\n")
        self.p.stdin.flush()
        try:
            self.p.wait(t)
            return True
        except subprocess.TimeoutExpired:
            self.close()
            return False

    def close(self):
        # SIGTERM first: QEMU then finishes its files (a WAV recording's
        # header gets its sizes); kill only if it does not go.
        self.p.terminate()
        try:
            self.p.wait(10)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
