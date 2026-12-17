#!/usr/bin/env python3
"""boottest.py: boot the Ditto image and use it like a person would.

QEMU runs with the console on the serial line, which is our stdin and
stdout.  We wait for the shell's prompt, type commands, and read the
answers.  Every answer is printed as <...> around a $(...) so the
terminal echoing what we type can never be mistaken for the answer.
The run ends with poweroff, which must stop QEMU by itself.

usage: boottest.py KERNEL INITRD   (QEMU and QEMU_FLAGS from the environment)
       boottest.py --disk IMAGE    (boot a disk made by tools/mkdisk.py through
                                    the BIOS and Ditto's own boot loader, and
                                    set the command line in its editor)
       boottest.py --uefi IMAGE    (the same disk through UEFI firmware and
                                    boot/efi.c; OVMF_CODE and OVMF_VARS name
                                    the firmware, UEFI_MACHINE the machine,
                                    UEFI_COPY=1 says the loader was built to
                                    move the kernel on the way out)

SPDX-License-Identifier: MIT
"""
import os
import re
import select
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

uefi = sys.argv[1] == "--uefi"
disk = sys.argv[2] if sys.argv[1] in ("--disk", "--uefi") else None
qemu = os.environ.get("QEMU", "qemu-system-x86_64")
flags = shlex.split(os.environ.get("QEMU_FLAGS", "-m 512M -no-reboot"))
if uefi:
    machine = os.environ.get("UEFI_MACHINE", "q35")
    log_path = os.path.join(os.path.dirname(disk), f"boottest-uefi-{machine}.log")
    # the firmware writes its variables: give it a copy to write
    vars_copy = os.path.join(tempfile.mkdtemp(prefix="ditto-uefi-"), "vars.fd")
    shutil.copy(os.environ["OVMF_VARS"], vars_copy)
    boot = ["-machine", machine,
            "-drive", f"if=pflash,format=raw,readonly=on,file={os.environ['OVMF_CODE']}",
            "-drive", f"if=pflash,format=raw,file={vars_copy}",
            "-drive", f"file={disk},format=raw,if={'virtio' if machine == 'q35' else 'ide'},snapshot=on"]
elif disk:
    log_path = os.path.join(os.path.dirname(disk), "boottest-disk.log")
    boot = ["-drive", f"file={disk},format=raw,if=virtio,snapshot=on"]
else:
    kernel, initrd = sys.argv[1], sys.argv[2]
    log_path = os.path.join(os.path.dirname(kernel), "boottest.log")
    boot = ["-kernel", kernel, "-initrd", initrd, "-append", "console=ttyS0"]

proc = subprocess.Popen(
    [qemu, *flags, *boot, "-display", "none", "-serial", "stdio", "-monitor", "none"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
log = open(log_path, "wb")
seen = b""          # everything so far
pos = 0             # where the next wait starts looking
passed = failed = 0


def pump(timeout):
    global seen
    r, _, _ = select.select([proc.stdout], [], [], timeout)
    if not r:
        return False
    chunk = os.read(proc.stdout.fileno(), 65536)
    if not chunk:
        return False
    seen += chunk
    log.write(chunk)
    log.flush()
    return True


def wait_for(pattern, timeout=60):
    """Wait for a regex (bytes) after pos; move pos past it; return the match."""
    global pos
    rx = re.compile(pattern)
    deadline = time.time() + timeout
    while True:
        m = rx.search(seen, pos)
        if m:
            pos = m.end()
            return m
        if proc.poll() is not None and not pump(0.1):
            return None
        if time.time() > deadline:
            return None
        pump(min(0.5, max(0.0, deadline - time.time())))


def send(line):
    # type slowly enough for a 16550 without flow control
    for i in range(0, len(line), 8):
        proc.stdin.write(line[i:i + 8].encode())
        proc.stdin.flush()
        time.sleep(0.01)
    proc.stdin.write(b"\r")
    proc.stdin.flush()


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"    ok   boot.{name}")
    else:
        failed += 1
        print(f"    FAIL boot.{name} {detail}")




def prompt(timeout=60):
    return wait_for(rb"[#$] ", timeout)


def ask(name, cmd, expect, timeout=30):
    """Run `echo "<$(cmd)>"` and compare what is between < and >."""
    send(f'echo "<$({cmd})>"')
    m = wait_for(rb"\r?\n<([^\r\n]*)>\r?\n", timeout)
    got = m.group(1).decode("utf-8", "replace") if m else None
    ok = got is not None and (re.fullmatch(expect, got) is not None)
    check(name, ok, f"expected /{expect}/, got {got!r}")
    prompt(10)


print("boot: Ditto 이미지로 부팅해서 콘솔에 명령을 쳐 봅니다" +
      (f" (UEFI, {machine})" if uefi else " (디스크, 자체 부트로더)" if disk else ""))
if uefi:
    # The firmware finds the EFI partition and starts BOOTX64.EFI, which
    # talks on the serial line through the firmware's console.
    check("efi_greets", wait_for(rb"Ditto UEFI boot loader", 120) is not None)
    check("efi_countdown", wait_for(rb"Press E to edit the command line", 30) is not None)
    proc.stdin.write(b"e")
    proc.stdin.flush()
    check("efi_editor", wait_for(rb"Command line \(Enter boots", 10) is not None)
    # the line from DITTO.CFG: erase it one key at a time, then type ours
    for _ in range(80):
        proc.stdin.write(b"\x7f")
        proc.stdin.flush()
        time.sleep(0.01)
    for ch in b"console=ttyS0 hello=uefi\r":
        proc.stdin.write(bytes([ch]))
        proc.stdin.flush()
        time.sleep(0.03)
    check("efi_reads_files", wait_for(rb"INITRD\.CPI \.\.\. [0-9]+ KiB", 60) is not None)
    copy = os.environ.get("UEFI_COPY") == "1"
    check("efi_kernel_place", wait_for(rb"Starting Ditto \(the kernel moves" if copy else rb"Starting Ditto:", 30) is not None)
    # the kernel gets our line, and where the ACPI tables are
    check("efi_cmdline", wait_for(rb'command line "console=ttyS0 hello=uefi acpi_rsdp=0x[0-9a-f]+"', 60) is not None)
    check("efi_memory_map", wait_for(rb"pmm: [0-9]+ MiB free", 30) is not None)
    check("efi_acpi", wait_for(rb"acpi: rev [0-9]", 30) is not None)
    check("efi_screen", wait_for(re.escape("1024x768, 32비트 (UEFI GOP)".encode()), 90) is not None)
elif disk:
    # The loader talks on the serial line too: wait for its countdown,
    # open the editor, clear the line and type our own.
    check("loader_greets", wait_for(rb"Ditto boot loader", 30) is not None)
    check("loader_countdown", wait_for(rb"E: edit the command line", 10) is not None)
    proc.stdin.write(b"e")
    proc.stdin.flush()
    check("loader_editor", wait_for(rb"Command line \(Enter to boot", 10) is not None)
    proc.stdin.write(b"\x15")
    proc.stdin.flush()
    time.sleep(0.2)
    send("console=ttyS0 hello=disk")
    check("loader_loads", wait_for(rb"Starting Ditto", 60) is not None)
    # It asks the VESA BIOS for a graphics screen (1024x768 by default) ...
    check("loader_vesa_mode", wait_for(rb"Screen: 1024x768, 32 bits a pixel", 10) is not None)
    check("loader_cmdline", wait_for(rb'command line "console=ttyS0 hello=disk"', 30) is not None)
    # ... and the kernel's console takes that screen as it is.
    check("kernel_uses_loader_screen", wait_for(re.escape("1024x768, 32비트 (부트 로더 VESA)".encode()), 90) is not None)
check("banner", wait_for("모든 실행을 다시 돌릴 수 있는 운영체제".encode(), 90) is not None)
check("motd", wait_for("ditto-cmd --list".encode(), 30) is not None)
check("prompt", prompt(60) is not None)

ask("arith", "echo $((6*7))", r"42")
ask("uname", "uname -s", r"Ditto")
ask("hostname", "hostname", r"ditto")
ask("home", "pwd", r"/root")
ask("login_profile", "echo $LANG $TZ", r"ko_KR\.UTF-8 KST-9")
ask("time_zone", "date +%Z", r"KST")
ask("commands", "ls /bin | wc -l", r"[6-9][0-9]|[1-9][0-9][0-9]")
ask("hangul_sed", "echo 안녕 | sed s/안녕/반가워/", r"반가워")
ask("pipeline", "seq 1 100 | grep 7 | wc -l", r"19")
ask("pid1", "cat /proc/1/comm", r"init")
ask("ps_sees_init", "ps -e | grep -c init", r"[1-9]")
ask("controlling_tty", "tty", r"/dev/console|/dev/ttyS0")
send("sleep 50 &")
prompt(10)
send("jobs > /tmp/jobs")
prompt(10)
ask("job_control", "grep -c 'sleep 50' /tmp/jobs", r"1")
ask("files", "mkdir -p /tmp/t && echo 저장 > /tmp/t/f && cat /tmp/t/f", r"저장")
if uefi and machine == "q35":
    # Ditto's own FAT driver reads the EFI partition it was started from.
    ask("esp_mount", "mkdir -p /mnt/esp && mount -t vfat /dev/vda3 /mnt/esp && ls /mnt/esp/EFI/BOOT | grep -ci bootx64",
        r"1")
    ask("esp_config", "grep -c timeout= /mnt/esp/DITTO/DITTO.CFG", r"1")
    ask("esp_umount", "umount /mnt/esp && echo done", r"done")

# A shell that ends is replaced by a new one.
send("exit")
check("respawn", prompt(30) is not None)
ask("respawned_works", "echo again", r"again")

# poweroff: init asks every program to end, then QEMU must stop.
send("poweroff")
check("poweroff_message", wait_for("전원을 끕니다".encode(), 30) is not None)
try:
    code = proc.wait(timeout=30)
    check("qemu_stopped", True)
except subprocess.TimeoutExpired:
    check("qemu_stopped", False, "QEMU still running 30 s after poweroff")
    proc.kill()
    proc.wait()
if uefi:
    shutil.rmtree(os.path.dirname(vars_copy), ignore_errors=True)

print(f"boot: {passed + failed}개 중 {passed}개 통과, {failed}개 실패 (기록: {log_path})")
sys.exit(1 if failed else 0)
