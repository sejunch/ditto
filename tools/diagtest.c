/*
 * diagtest.c: ditto-diag and the kernel files it reads, under QEMU
 * (make check-diag).
 *
 *   - ditto-diag writes its report (to /root when no FAT partition is
 *     there) with every section, the kernel log last;
 *   - /proc/ditto/cpu answers from every CPU, and the framebuffer is
 *     write-combining on all of them;
 *   - without CPPC or HWP (QEMU has neither) the frequency request is
 *     skipped cleanly, and ditto.cpufreq=off is heard;
 *   - /proc/interrupts counts the local timer on every CPU.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int passed, failed;

static void check(const char *name, bool ok, const char *detail)
{
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", name);
    if (!ok && detail) printf("%s\n", detail);
    if (ok) passed++;
    else failed++;
}

static int run_boot(const char *kernel, const char *initrd, const char *append, bool full)
{
    struct vm vm;
    struct ditto_opts o = { .kernel = kernel, .initrd = initrd, .mem = "1024M", .cpus = 4, .append = append };
    if (!ditto_boot(&vm, &o)) { check("boots", false, NULL); return 1; }
    int st;
    char *out = ditto_run(&vm, "cat /proc/ditto/cpu", 30, &st);
    check("proc_ditto_cpu_reads", out && st == 0, out);
    check("every_cpu_sampled", out && strstr(out, "sampled 4/4"), out);
    check("fb_write_combining_on_all_cpus", out && strstr(out, "fb_write_combining_all_cpus yes"), out);
    if (full) check("no_cppc_or_hwp_skipped_cleanly", out && strstr(out, "cpufreq 없음 mode balanced"), out);
    else check("cpufreq_off_heard", out && strstr(out, "mode off"), out);
    free(out);
    if (!full) { ditto_poweroff(&vm, 30); return 0; }
    out = ditto_run(&vm, "cat /proc/interrupts", 30, &st);
    check("proc_interrupts_counts_the_timer", out && st == 0 && strstr(out, "local timer"), out);
    free(out);
    out = ditto_run(&vm, "ditto-diag -q 2>/dev/null; ls /root/ditto-diag-*.txt", 120, &st);
    check("report_written_to_root", out && st == 0 && strstr(out, "/root/ditto-diag-"), out);
    free(out);
    out = ditto_run(&vm, "grep -c '^==== ' /root/ditto-diag-*.txt; grep -E '^==== (CPU|PCI|Framebuffer|Storage|Kernel log|end)' "
                         "/root/ditto-diag-*.txt | wc -l; grep -E 'full-frame write|LOC|tsc_hz' /root/ditto-diag-*.txt | head -5",
                    60, &st);
    check("report_has_every_section", out && strstr(out, "\n6\n"), out);
    check("report_times_the_framebuffer", out && strstr(out, "full-frame write"), out);
    free(out);
    out = ditto_run(&vm, "tail -c 200 /root/ditto-diag-*.txt", 30, &st);
    check("kernel_log_then_end", out && strstr(out, "==== end ===="), out);
    free(out);
    ditto_poweroff(&vm, 30);
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "diagtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: diagtest KERNEL INITRD");
    printf("1. ditto-diag, /proc/ditto/cpu, /proc/interrupts\n");
    run_boot(argv[1], argv[2], NULL, true);
    printf("2. ditto.cpufreq=off\n");
    run_boot(argv[1], argv[2], "console=ttyS0 ditto.shell=/usr/lib/ditto/bin/dsh ditto.cpufreq=off", false);
    printf("diagtest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
