/*
 * boottest: boot the Ditto image and use it like a person would.
 *
 *   boottest KERNEL INITRD   (QEMU and QEMU_FLAGS from the environment)
 *   boottest --disk IMAGE    (boot a disk made by tools/mkdisk.c through the
 *                            BIOS and Ditto's own boot loader, and set the
 *                            command line in its editor)
 *   boottest --uefi IMAGE    (the same disk through UEFI firmware and
 *                            boot/efi.c; OVMF_CODE and OVMF_VARS name the
 *                            firmware, UEFI_MACHINE the machine, UEFI_COPY=1
 *                            says the loader was built to move the kernel on
 *                            the way out)
 *
 * QEMU runs with the console on the serial line, which is our pipe.  We
 * wait for the shell's prompt, type commands, and read the answers.
 * Every answer is printed as <...> around a $(...) so the terminal
 * echoing what we type can never be mistaken for the answer.  The run
 * ends with poweroff, which must stop QEMU by itself.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>

static struct vm vm;
static int passed, failed;

static void check(const char *name, bool ok, const char *detail)
{
    if (ok) {
        passed++;
        printf("    ok   boot.%s\n", name);
    } else {
        failed++;
        printf("    FAIL boot.%s %s\n", name, detail ? detail : "");
    }
}

static bool prompt(double timeout) { return vm_wait_re(&vm, "[#$] ", timeout, NULL); }

/* Python's repr() of a string, closely enough for a message */
static char *repr(const char *s)
{
    if (!s) return xstrdup("None");
    struct buf b = {0};
    buf_addc(&b, '\'');
    for (const char *p = s; *p; p++) {
        if (*p == '\'' || *p == '\\') buf_printf(&b, "\\%c", *p);
        else if (*p == '\n') buf_adds(&b, "\\n");
        else if (*p == '\r') buf_adds(&b, "\\r");
        else if (*p == '\t') buf_adds(&b, "\\t");
        else if ((unsigned char)*p < 0x20 || *p == 0x7f) buf_printf(&b, "\\x%02x", (unsigned char)*p);
        else buf_addc(&b, *p);
    }
    buf_addc(&b, '\'');
    return (char *)b.data;
}

/* Run `echo "<$(cmd)>"` and compare what is between < and >. */
static void ask(const char *name, const char *cmd, const char *expect, double timeout)
{
    char *line = xasprintf("echo \"<$(%s)>\"", cmd);
    vm_type(&vm, line);
    free(line);
    struct vm_match m;
    char *got = vm_wait_re(&vm, "\r?\n<([^\r\n]*)>\r?\n", timeout, &m) ? vm_group(&vm, &m, 1) : NULL;
    bool ok = got && re_full(expect, got);
    char *r = repr(got), *detail = xasprintf("expected /%s/, got %s", expect, r);
    check(name, ok, detail);
    free(r), free(detail), free(got);
    prompt(10);
}

static char *in_dir_of(const char *path, const char *name)
{
    const char *s = strrchr(path, '/');
    if (!s) return xstrdup(name);
    return xasprintf("%.*s/%s", (int)(s - path), path, name);
}

int main(int argc, char **argv)
{
    tool_name = "boottest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: boottest KERNEL INITRD | --disk IMAGE | --uefi IMAGE");
    bool uefi = !strcmp(argv[1], "--uefi");
    const char *disk = uefi || !strcmp(argv[1], "--disk") ? argv[2] : NULL;
    const char *machine = env_or("UEFI_MACHINE", "q35");
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_split(&a, getenv("QEMU_FLAGS") ? getenv("QEMU_FLAGS") : "-m 512M -no-reboot");
    char *log_path, *vars_dir = NULL;
    if (uefi) {
        char *name = xasprintf("boottest-uefi-%s.log", machine);
        log_path = in_dir_of(disk, name);
        free(name);
        /* the firmware writes its variables: give it a copy to write */
        const char *code = getenv("OVMF_CODE"), *vars = getenv("OVMF_VARS");
        if (!code || !vars) die("OVMF_CODE and OVMF_VARS must name the firmware");
        vars_dir = make_temp_dir("ditto-uefi-");
        char *vars_copy = xasprintf("%s/vars.fd", vars_dir);
        copy_file(vars, vars_copy);
        argv_add(&a, "-machine");
        argv_add(&a, machine);
        argv_add(&a, "-drive");
        argv_addf(&a, "if=pflash,format=raw,readonly=on,file=%s", code);
        argv_add(&a, "-drive");
        argv_addf(&a, "if=pflash,format=raw,file=%s", vars_copy);
        argv_add(&a, "-drive");
        argv_addf(&a, "file=%s,format=raw,if=%s,snapshot=on", disk, !strcmp(machine, "q35") ? "virtio" : "ide");
    } else if (disk) {
        log_path = in_dir_of(disk, "boottest-disk.log");
        argv_add(&a, "-drive");
        argv_addf(&a, "file=%s,format=raw,if=virtio,snapshot=on", disk);
    } else {
        log_path = in_dir_of(argv[1], "boottest.log");
        argv_add(&a, "-kernel");
        argv_add(&a, argv[1]);
        argv_add(&a, "-initrd");
        argv_add(&a, argv[2]);
        argv_add(&a, "-append");
        argv_add(&a, "console=ttyS0");
    }
    const char *tail[] = {"-display", "none", "-serial", "stdio", "-monitor", "none"};
    for (int i = 0; i < 6; i++) argv_add(&a, tail[i]);
    FILE *log = fopen(log_path, "wb");
    if (!log) die_errno("%s", log_path);
    vm_spawn(&vm, argv_get(&a));
    vm.log = log;

    printf("boot: Ditto 이미지로 부팅해서 콘솔에 명령을 쳐 봅니다%s\n",
           uefi ? xasprintf(" (UEFI, %s)", machine) : disk ? " (디스크, 자체 부트로더)" : "");
    if (uefi) {
        /* The firmware finds the EFI partition and starts BOOTX64.EFI, which
           talks on the serial line through the firmware's console. */
        check("efi_greets", vm_wait_str(&vm, "Ditto UEFI boot loader", 120), NULL);
        check("efi_countdown", vm_wait_str(&vm, "Press E to edit the command line", 30), NULL);
        vm_puts(&vm, "e");
        check("efi_editor", vm_wait_str(&vm, "Command line (Enter boots", 10), NULL);
        /* the line from DITTO.CFG: erase it one key at a time, then type ours */
        for (int i = 0; i < 80; i++) {
            vm_write(&vm, "\x7f", 1);
            sleep_s(0.01);
        }
        for (const char *p = "console=ttyS0 hello=uefi\r"; *p; p++) {
            vm_write(&vm, p, 1);
            sleep_s(0.03);
        }
        check("efi_reads_files", vm_wait_re(&vm, "INITRD\\.CPI \\.\\.\\. [0-9]+ KiB", 60, NULL), NULL);
        bool copy = !strcmp(env_or("UEFI_COPY", ""), "1");
        check("efi_kernel_place", vm_wait_str(&vm, copy ? "Starting Ditto (the kernel moves" : "Starting Ditto:", 30), NULL);
        /* the kernel gets our line, and where the ACPI tables are */
        check("efi_cmdline", vm_wait_re(&vm, "command line \"console=ttyS0 hello=uefi acpi_rsdp=0x[0-9a-f]+\"", 60, NULL),
              NULL);
        check("efi_memory_map", vm_wait_re(&vm, "pmm: [0-9]+ MiB free", 30, NULL), NULL);
        check("efi_acpi", vm_wait_re(&vm, "acpi: rev [0-9]", 30, NULL), NULL);
        check("efi_screen", vm_wait_str(&vm, "1024x768, 32비트 (UEFI GOP)", 90), NULL);
    } else if (disk) {
        /* The loader talks on the serial line too: wait for its countdown,
           open the editor, clear the line and type our own. */
        check("loader_greets", vm_wait_str(&vm, "Ditto boot loader", 30), NULL);
        check("loader_countdown", vm_wait_str(&vm, "E: edit the command line", 10), NULL);
        vm_puts(&vm, "e");
        check("loader_editor", vm_wait_str(&vm, "Command line (Enter to boot", 10), NULL);
        vm_puts(&vm, "\x15");
        sleep_s(0.2);
        vm_type(&vm, "console=ttyS0 hello=disk");
        check("loader_loads", vm_wait_str(&vm, "Starting Ditto", 60), NULL);
        /* It asks the VESA BIOS for a graphics screen (1024x768 by default) ... */
        check("loader_vesa_mode", vm_wait_str(&vm, "Screen: 1024x768, 32 bits a pixel", 10), NULL);
        check("loader_cmdline", vm_wait_str(&vm, "command line \"console=ttyS0 hello=disk\"", 30), NULL);
        /* ... and the kernel's console takes that screen as it is. */
        check("kernel_uses_loader_screen", vm_wait_str(&vm, "1024x768, 32비트 (부트 로더 VESA)", 90), NULL);
    }
    check("banner", vm_wait_str(&vm, "모든 실행을 다시 돌릴 수 있는 운영체제", 90), NULL);
    check("motd", vm_wait_str(&vm, "ditto-cmd --list", 30), NULL);
    check("prompt", prompt(60), NULL);

    ask("arith", "echo $((6*7))", "42", 30);
    ask("uname", "uname -s", "Ditto", 30);
    ask("hostname", "hostname", "ditto", 30);
    ask("home", "pwd", "/root", 30);
    ask("login_profile", "echo $LANG $TZ", "ko_KR\\.UTF-8 KST-9", 30);
    ask("time_zone", "date +%Z", "KST", 30);
    ask("commands", "ls /bin | wc -l", "[6-9][0-9]|[1-9][0-9][0-9]", 30);
    ask("hangul_sed", "echo 안녕 | sed s/안녕/반가워/", "반가워", 30);
    ask("pipeline", "seq 1 100 | grep 7 | wc -l", "19", 30);
    ask("pid1", "cat /proc/1/comm", "init", 30);
    ask("ps_sees_init", "ps -e | grep -c init", "[1-9]", 30);
    ask("controlling_tty", "tty", "/dev/console|/dev/ttyS0", 30);
    vm_type(&vm, "sleep 50 &");
    prompt(10);
    vm_type(&vm, "jobs > /tmp/jobs");
    prompt(10);
    ask("job_control", "grep -c 'sleep 50' /tmp/jobs", "1", 30);
    ask("files", "mkdir -p /tmp/t && echo 저장 > /tmp/t/f && cat /tmp/t/f", "저장", 30);
    if (uefi && !strcmp(machine, "q35")) {
        /* Ditto's own FAT driver reads the EFI partition it was started from. */
        ask("esp_mount", "mkdir -p /mnt/esp && mount -t vfat /dev/vda3 /mnt/esp && ls /mnt/esp/EFI/BOOT | grep -ci bootx64",
            "1", 30);
        ask("esp_config", "grep -c timeout= /mnt/esp/DITTO/DITTO.CFG", "1", 30);
        ask("esp_umount", "umount /mnt/esp && echo done", "done", 30);
    }

    /* A shell that ends is replaced by a new one. */
    vm_type(&vm, "exit");
    check("respawn", prompt(30), NULL);
    ask("respawned_works", "echo again", "again", 30);

    /* poweroff: init asks every program to end, then QEMU must stop. */
    vm_type(&vm, "poweroff");
    check("poweroff_message", vm_wait_str(&vm, "전원을 끕니다", 30), NULL);
    if (vm_wait_exit(&vm, 30) >= 0) {
        check("qemu_stopped", true, NULL);
    } else {
        check("qemu_stopped", false, "QEMU still running 30 s after poweroff");
        vm_close(&vm);
    }
    vm_close(&vm);
    if (vars_dir) remove_tree(vars_dir);
    fclose(log);

    printf("boot: %d개 중 %d개 통과, %d개 실패 (기록: %s)\n", passed + failed, passed, failed, log_path);
    return failed ? 1 : 0;
}
