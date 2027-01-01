/*
 * proc_sys.c: the system-wide part of /proc: memory, CPUs, load, uptime,
 * the kernel's names in /proc/sys/kernel, and Ditto's own /proc/ditto.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/net.h>
#include "procfs.h"

#include <kernel/acpi.h>
#include <kernel/block.h>
#include <kernel/cpufreq.h>
#include <kernel/irq.h>
#include <kernel/vmm.h>
#include <arch/paging.h>
#include <arch/trap.h>
#include <kernel/fbcon.h>
#include <kernel/syscall.h>
#include <kernel/pci.h>
#include <kernel/sound.h>
#include <kernel/errno.h>
#include <kernel/inotify.h>
#include <kernel/multiboot.h>
#include <kernel/pmm.h>
#include <kernel/random.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/uts.h>
#include <kernel/version.h>
#include <arch/cpu.h>
#include <arch/percpu.h>
#include <arch/smp.h>
#include <lib/format.h>
#include <lib/string.h>

#define KB_PER_PAGE 4

/* ---- memory ---- */

static void put_meminfo(struct sbuf *s, const char *label, uint64_t kb)
{
    char lab[24];
    snprintf(lab, sizeof lab, "%s:", label);
    sb_printf(s, "%-16s%8lu kB\n", lab, kb);
}

static int show_meminfo(struct pctx *c, struct sbuf *s)
{
    (void)c;
    struct pmm_stats ps;
    pmm_get_stats(&ps);
    uint64_t slab_pages = 0;
    struct slab_stats st[48];
    int n = slab_get_stats(st, 48);
    for (int i = 0; i < n; i++) {
        slab_pages += st[i].slabs;
    }
    uint64_t total = ps.total_pages * KB_PER_PAGE, free = ps.free_pages * KB_PER_PAGE;
    put_meminfo(s, "MemTotal", total);
    put_meminfo(s, "MemFree", free);
    /* Nothing is reclaimable yet (file data lives in RAM file systems), so
     * what is available is what is free. */
    put_meminfo(s, "MemAvailable", free);
    put_meminfo(s, "Buffers", 0);
    put_meminfo(s, "Cached", 0);
    put_meminfo(s, "SwapCached", 0);
    put_meminfo(s, "SwapTotal", 0);
    put_meminfo(s, "SwapFree", 0);
    put_meminfo(s, "Shmem", 0);
    put_meminfo(s, "Slab", slab_pages * KB_PER_PAGE);
    put_meminfo(s, "SReclaimable", 0);
    put_meminfo(s, "SUnreclaim", slab_pages * KB_PER_PAGE);
    put_meminfo(s, "KernelStack", (uint64_t)nr_tasks() * (KSTACK_SIZE / 1024));
    put_meminfo(s, "Reserved", ps.reserved_pages * KB_PER_PAGE);
    return 0;
}

/* ---- time and load ---- */

static void put_seconds(struct sbuf *s, uint64_t ns)
{
    sb_printf(s, "%lu.%02lu", (uint64_t)(ns / NSEC_PER_SEC), (uint64_t)((ns % NSEC_PER_SEC) / (NSEC_PER_SEC / 100)));
}

static int show_uptime(struct pctx *c, struct sbuf *s)
{
    (void)c;
    uint64_t switches, idle;
    sched_stats(&switches, &idle);
    put_seconds(s, clock_monotonic_ns());
    sb_put(s, " ", 1);
    put_seconds(s, idle * (NSEC_PER_SEC / HZ));
    sb_put(s, "\n", 1);
    return 0;
}

static int show_loadavg(struct pctx *c, struct sbuf *s)
{
    (void)c;
    uint64_t avg[3];
    get_loadavg(avg);
    for (int i = 0; i < 3; i++) {
        uint64_t x = avg[i] + FIXED_1 / 200;                    /* round to 0.01 */
        sb_printf(s, "%lu.%02lu ", x >> FSHIFT, ((x & (FIXED_1 - 1)) * 100) >> FSHIFT);
    }
    sb_printf(s, "%d/%d %d\n", nr_running(), nr_tasks(), last_pid_allocated());
    return 0;
}

static int show_stat(struct pctx *c, struct sbuf *s)
{
    (void)c;
    uint64_t u = 0, sys = 0, idle = 0;
    for (int i = 0; i < cpu_count; i++) {
        u += cpus[i].user_ticks;
        sys += cpus[i].system_ticks;
        idle += cpus[i].idle_ticks;
    }
    sb_printf(s, "cpu  %lu 0 %lu %lu 0 0 0 0 0 0\n", proc_ticks_to_clock(u),
              proc_ticks_to_clock(sys), proc_ticks_to_clock(idle));
    for (int i = 0; i < cpu_count; i++)
        sb_printf(s, "cpu%d %lu 0 %lu %lu 0 0 0 0 0 0\n", i, proc_ticks_to_clock(cpus[i].user_ticks),
                  proc_ticks_to_clock(cpus[i].system_ticks), proc_ticks_to_clock(cpus[i].idle_ticks));
    uint64_t switches, idle_all;
    sched_stats(&switches, &idle_all);
    uint64_t ticks = 0;
    for (int i = 0; i < cpu_count; i++) ticks += cpus[i].ticks;
    sb_printf(s, "intr %lu\nctxt %lu\nbtime %ld\nprocesses %lu\nprocs_running %d\nprocs_blocked %d\n",
              ticks, switches, clock_boot_epoch(), total_forks, nr_running(), nr_uninterruptible());
    return 0;
}

/* Linux's names: pgfault counts every fault, pgmajfault the ones that
 * had to read the page from a file. */
static int show_vmstat(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "pgfault %lu\npgmajfault %lu\n", __atomic_load_n(&page_faults_total, __ATOMIC_RELAXED),
              __atomic_load_n(&page_fills_file, __ATOMIC_RELAXED));
    return 0;
}

/* ---- CPUs ---- */

struct cpu_flag { uint8_t reg; uint8_t bit; const char *name; };
enum { R1D, R1C, R7B, R7C, R7D, RXD, RXC };      /* leaf 1 edx/ecx, 7 ebx/ecx/edx, 0x80000001 edx/ecx */

static const struct cpu_flag cpu_flags[] = {
    { R1D, 0, "fpu" }, { R1D, 1, "vme" }, { R1D, 2, "de" }, { R1D, 3, "pse" },
    { R1D, 4, "tsc" }, { R1D, 5, "msr" }, { R1D, 6, "pae" }, { R1D, 7, "mce" },
    { R1D, 8, "cx8" }, { R1D, 9, "apic" }, { R1D, 11, "sep" }, { R1D, 12, "mtrr" },
    { R1D, 13, "pge" }, { R1D, 14, "mca" }, { R1D, 15, "cmov" }, { R1D, 16, "pat" },
    { R1D, 17, "pse36" }, { R1D, 19, "clflush" }, { R1D, 23, "mmx" }, { R1D, 24, "fxsr" },
    { R1D, 25, "sse" }, { R1D, 26, "sse2" }, { R1D, 27, "ss" }, { R1D, 28, "ht" },
    { RXD, 11, "syscall" }, { RXD, 20, "nx" }, { RXD, 22, "mmxext" }, { RXD, 25, "fxsr_opt" },
    { RXD, 26, "pdpe1gb" }, { RXD, 27, "rdtscp" }, { RXD, 29, "lm" },
    { R1C, 0, "pni" }, { R1C, 1, "pclmulqdq" }, { R1C, 3, "monitor" }, { R1C, 5, "vmx" },
    { R1C, 9, "ssse3" }, { R1C, 12, "fma" }, { R1C, 13, "cx16" }, { R1C, 17, "pcid" },
    { R1C, 19, "sse4_1" }, { R1C, 20, "sse4_2" }, { R1C, 21, "x2apic" }, { R1C, 22, "movbe" },
    { R1C, 23, "popcnt" }, { R1C, 24, "tsc_deadline_timer" }, { R1C, 25, "aes" },
    { R1C, 26, "xsave" }, { R1C, 28, "avx" }, { R1C, 29, "f16c" }, { R1C, 30, "rdrand" },
    { R1C, 31, "hypervisor" },
    { RXC, 0, "lahf_lm" }, { RXC, 2, "svm" }, { RXC, 5, "abm" }, { RXC, 6, "sse4a" },
    { RXC, 8, "3dnowprefetch" },
    { R7B, 0, "fsgsbase" }, { R7B, 3, "bmi1" }, { R7B, 4, "hle" }, { R7B, 5, "avx2" },
    { R7B, 7, "smep" }, { R7B, 8, "bmi2" }, { R7B, 9, "erms" }, { R7B, 10, "invpcid" },
    { R7B, 11, "rtm" }, { R7B, 16, "avx512f" }, { R7B, 17, "avx512dq" }, { R7B, 18, "rdseed" },
    { R7B, 19, "adx" }, { R7B, 20, "smap" }, { R7B, 23, "clflushopt" }, { R7B, 24, "clwb" },
    { R7B, 28, "avx512cd" }, { R7B, 29, "sha_ni" }, { R7B, 30, "avx512bw" }, { R7B, 31, "avx512vl" },
    { R7C, 2, "umip" }, { R7C, 3, "pku" }, { R7C, 7, "cet_ss" }, { R7C, 22, "rdpid" },
    { R7D, 4, "fsrm" }, { R7D, 10, "md_clear" }, { R7D, 26, "ibrs" },
};

static int show_cpuinfo(struct pctx *c, struct sbuf *s)
{
    (void)c;
    uint32_t a, b, cc, d;
    char vendor[13];
    cpuid(0, 0, &a, &b, &cc, &d);
    uint32_t max_leaf = a;
    memcpy(vendor, &b, 4);
    memcpy(vendor + 4, &d, 4);
    memcpy(vendor + 8, &cc, 4);
    vendor[12] = 0;
    uint32_t regs[7] = {0};
    uint32_t sig;
    cpuid(1, 0, &sig, &b, &regs[R1C], &regs[R1D]);
    if (max_leaf >= 7) cpuid(7, 0, &a, &regs[R7B], &regs[R7C], &regs[R7D]);
    cpuid(0x80000000, 0, &a, &b, &cc, &d);
    uint32_t max_ext = a;
    if (max_ext >= 0x80000001) cpuid(0x80000001, 0, &a, &b, &regs[RXC], &regs[RXD]);
    char model_name[49] = "unknown";
    if (max_ext >= 0x80000004) {
        uint32_t *w = (uint32_t *)model_name;
        for (uint32_t l = 0; l < 3; l++) cpuid(0x80000002 + l, 0, &w[l * 4], &w[l * 4 + 1], &w[l * 4 + 2], &w[l * 4 + 3]);
        model_name[48] = 0;
    }
    char *mn = model_name;
    while (*mn == ' ') mn++;
    unsigned family = (sig >> 8) & 0xf, model = (sig >> 4) & 0xf, stepping = sig & 0xf;
    if (family == 0xf) family += (sig >> 20) & 0xff;
    if (family == 6 || family >= 0xf) model |= ((sig >> 16) & 0xf) << 4;
    unsigned phys = 36, virt = 48;
    if (max_ext >= 0x80000008) {
        cpuid(0x80000008, 0, &a, &b, &cc, &d);
        phys = a & 0xff;
        virt = (a >> 8) & 0xff;
    }
    uint64_t khz = tsc_hz() / 1000;

    for (int i = 0; i < cpu_count; i++) {
        sb_printf(s, "processor\t: %d\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\n", i,
                  vendor, family, model);
        sb_printf(s, "model name\t: %s\nstepping\t: %u\n", mn, stepping);
        sb_printf(s, "cpu MHz\t\t: %lu.%03lu\n", khz / 1000, khz % 1000);
        sb_printf(s, "physical id\t: 0\nsiblings\t: %d\ncore id\t\t: %d\ncpu cores\t: %d\n",
                  cpu_count, i, cpu_count);
        sb_printf(s, "apicid\t\t: %u\ninitial apicid\t: %u\n", cpus[i].apic_id, cpus[i].apic_id);
        sb_printf(s, "fpu\t\t: yes\nfpu_exception\t: yes\ncpuid level\t: %u\nwp\t\t: yes\nflags\t\t:",
                  max_leaf);
        for (size_t f = 0; f < sizeof cpu_flags / sizeof cpu_flags[0]; f++)
            if (regs[cpu_flags[f].reg] & (1u << cpu_flags[f].bit)) sb_printf(s, " %s", cpu_flags[f].name);
        sb_printf(s, "\nbogomips\t: %lu.%02lu\n", khz * 2 / 1000, (khz * 2 % 1000) / 10);
        sb_printf(s, "clflush size\t: 64\ncache_alignment\t: 64\n");
        sb_printf(s, "address sizes\t: %u bits physical, %u bits virtual\npower management:\n\n",
                  phys, virt);
    }
    return 0;
}

/* ---- kernel and devices ---- */

static int show_version(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "%s version %s (ditto@build) (clang, ld.lld) %s\n", UTS_SYSNAME, UTS_RELEASE,
              UTS_VERSION);
    return 0;
}

static void fs_line(const struct fs_type *t, void *arg)
{
    sb_printf(arg, "%s\t%s\n", t->needs_device ? "" : "nodev", t->name);
}

static int show_filesystems(struct pctx *c, struct sbuf *s)
{
    (void)c;
    for_each_fs_type(fs_line, s);
    return 0;
}

static int show_cmdline(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "%s\n", boot_info.cmdline);
    return 0;
}

static int show_devices(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "Character devices:\n");
    for (uint32_t ma = 0; ma < 256; ma++) {
        const char *name = chrdev_name(ma);
        if (name) sb_printf(s, "%3u %s\n", ma, name);
    }
    sb_printf(s, "\nBlock devices:\n");
    return 0;
}

/* ---- /proc/sys/kernel ---- */

static int show_hostname(struct pctx *c, struct sbuf *s)
{
    (void)c;
    char name[UTS_LEN + 1];
    uts_get_hostname(name);
    sb_printf(s, "%s\n", name);
    return 0;
}

static int show_domainname(struct pctx *c, struct sbuf *s)
{
    (void)c;
    char name[UTS_LEN + 1];
    uts_get_domainname(name);
    sb_printf(s, "%s\n", name);
    return 0;
}

static int64_t write_name(bool domain, const char *buf, size_t len)
{
    size_t n = len;
    if (n && buf[n - 1] == '\n') n--;           /* echo adds one */
    int r = uts_set_name(domain, buf, n);
    return r ? r : (int64_t)len;
}

static int64_t write_hostname(struct pctx *c, const char *buf, size_t len)
{
    (void)c;
    return write_name(false, buf, len);
}

static int64_t write_domainname(struct pctx *c, const char *buf, size_t len)
{
    (void)c;
    return write_name(true, buf, len);
}

static int show_ostype(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%s\n", UTS_SYSNAME); return 0; }
static int show_osrelease(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%s\n", UTS_RELEASE); return 0; }
static int show_kversion(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%s\n", UTS_VERSION); return 0; }
static int show_pid_max(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%d\n", PID_MAX); return 0; }
/* the ids an unmapped one shows as in a user namespace (bubblewrap reads them) */
static int show_overflow_id(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "65534\n"); return 0; }
/* /proc/sys/user: Linux's limits on namespaces per user, read-only here */
static int show_ns_limit(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%d\n", 63675); return 0; }
static int show_entropy(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "256\n"); return 0; }

/* /proc/sys/fs/inotify: the limits (sys_inotify.c), read-only here. */
static uint32_t in_limit(int which)
{
    uint32_t v[3];
    inotify_limits(&v[0], &v[1], &v[2]);
    return v[which];
}
static int show_in_events(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%u\n", in_limit(0)); return 0; }
static int show_in_watches(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%u\n", in_limit(1)); return 0; }
static int show_in_instances(struct pctx *c, struct sbuf *s) { (void)c; sb_printf(s, "%u\n", in_limit(2)); return 0; }

static void put_uuid(struct sbuf *s, const uint8_t u[16])
{
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) sb_put(s, "-", 1);
        sb_printf(s, "%02x", u[i]);
    }
    sb_put(s, "\n", 1);
}

static void make_uuid(uint8_t u[16])
{
    get_random_bytes(u, 16);
    u[6] = (u[6] & 0x0f) | 0x40;        /* version 4 */
    u[8] = (u[8] & 0x3f) | 0x80;        /* RFC 4122 variant */
}

static int show_uuid(struct pctx *c, struct sbuf *s)
{
    (void)c;
    uint8_t u[16];
    make_uuid(u);
    put_uuid(s, u);
    return 0;
}

static int show_boot_id(struct pctx *c, struct sbuf *s)
{
    (void)c;
    static uint8_t boot_id[16];
    static bool made;
    static spinlock_t lock = SPINLOCK_INIT("boot_id");
    uint8_t tmp[16];
    make_uuid(tmp);                     /* random bytes outside the lock */
    uint64_t f = spin_lock_irqsave(&lock);
    if (!made) { memcpy(boot_id, tmp, 16); made = true; }
    memcpy(tmp, boot_id, 16);
    spin_unlock_irqrestore(&lock, f);
    put_uuid(s, tmp);
    return 0;
}

/* ---- /proc/ditto ---- */

/* /proc/ditto/smp: how the CPUs share the work and the kernel lock. */
static int show_smp(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "cpus %d\n", cpu_count);
    sb_printf(s, "lock_waits %lu\nlock_spins %lu\n", smp_stats.bkl_waits, smp_stats.bkl_spins);
    sb_printf(s, "tlb_shootdowns %lu\nresched_ipis %lu\nsteals %lu\n",
              smp_stats.shootdowns, smp_stats.resched_ipis, smp_stats.steals);
    for (int i = 0; i < cpu_count; i++)
        sb_printf(s, "cpu%d user %lu system %lu idle %lu\n", i, cpus[i].user_ticks,
                  cpus[i].system_ticks, cpus[i].idle_ticks);
    return 0;
}

static int show_ditto_version(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "%s %s\n%s\n", DITTO_NAME, DITTO_VERSION, DITTO_TAGLINE);
    return 0;
}

extern int proc_show_mounts(struct pctx *c, struct sbuf *s);

static int show_partitions(struct pctx *c, struct sbuf *s)
{
    (void)c;
    blk_describe_partitions(s);
    return 0;
}

static int show_disks(struct pctx *c, struct sbuf *s)
{
    (void)c;
    blk_describe_disks(s);
    return 0;
}

extern void dfs_describe(struct sbuf *s);
static int show_dittofs(struct pctx *c, struct sbuf *s)
{
    (void)c;
    dfs_describe(s);
    return 0;
}

static int show_sound(struct pctx *c, struct sbuf *s)
{
    (void)c;
    snd_describe(s);
    return 0;
}

static int show_pci(struct pctx *c, struct sbuf *s)
{
    (void)c;
    pci_describe(s);
    return 0;
}

/* /proc/net: the network, in Linux's formats (net-tools and ss read them). */
#define NET_SHOW(name, fn)                                      \
    static int show_net_##name(struct pctx *c, struct sbuf *s)  \
    {                                                           \
        (void)c;                                                \
        fn(s);                                                  \
        return 0;                                               \
    }
NET_SHOW(dev, netif_describe)
NET_SHOW(route, route_describe)
NET_SHOW(arp, arp_describe)
NET_SHOW(tcp, tcp_describe)
NET_SHOW(udp, udp_describe)
NET_SHOW(unix, unix_describe)

/* /proc/ditto/power_button: what the power button does. */
static const char *const button_names[] = { "poweroff", "reboot", "ignore" };
static int show_power_button(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "%s\n", button_names[acpi_button_action()]);
    return 0;
}

/* The word written, without blanks or the newline, into out. */
static bool proc_word(const char *buf, size_t len, char *out, size_t cap)
{
    while (len && (buf[len - 1] == '\n' || buf[len - 1] == ' ')) len--;
    while (len && *buf == ' ') buf++, len--;
    if (len + 1 > cap) return false;
    memcpy(out, buf, len);
    out[len] = 0;
    return true;
}

static int64_t write_power_button(struct pctx *c, const char *buf, size_t len)
{
    (void)c;
    char w[16];
    if (!capable()) return -EPERM;
    if (!proc_word(buf, len, w, sizeof w)) return -EINVAL;
    for (int i = 0; i < 3; i++)
        if (!strcmp(w, button_names[i])) {
            acpi_button_set_action(i);
            return (int64_t)len;
        }
    return -EINVAL;
}

/* /proc/sys/kernel/sched_rt_runtime_us and sched_rt_period_us: the RT
 * throttle (kernel/proc/sched.c).  The runtime may be -1 (no limit) or up
 * to the period; the period from 1 ms to 1000 s, at least the runtime. */
static int show_rt_runtime(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "%ld\n", (long)sched_rt_runtime_us);
    return 0;
}

static int show_rt_period(struct pctx *c, struct sbuf *s)
{
    (void)c;
    sb_printf(s, "%ld\n", (long)sched_rt_period_us);
    return 0;
}

static bool proc_word(const char *buf, size_t len, char *out, size_t cap);

static int64_t write_rt_time(bool runtime, const char *buf, size_t len)
{
    char w[24], *end;
    if (!capable()) return -EPERM;
    if (!proc_word(buf, len, w, sizeof w) || !w[0]) return -EINVAL;
    long v = strtol(w, &end, 10);
    if (*end) return -EINVAL;
    if (runtime) {
        if (v < -1 || v > sched_rt_period_us) return -EINVAL;
        sched_set_rt_bandwidth(v, sched_rt_period_us);
    } else {
        if (v < 1000 || v > 1000000000L || (sched_rt_runtime_us >= 0 && v < sched_rt_runtime_us)) return -EINVAL;
        sched_set_rt_bandwidth(sched_rt_runtime_us, v);
    }
    return (int64_t)len;
}

static int64_t write_rt_runtime(struct pctx *c, const char *buf, size_t len) { (void)c; return write_rt_time(true, buf, len); }
static int64_t write_rt_period(struct pctx *c, const char *buf, size_t len) { (void)c; return write_rt_time(false, buf, len); }

/* /proc/ditto/strace: tracing system calls as the strace= boot option does. */
static int show_strace(struct pctx *c, struct sbuf *s)
{
    (void)c;
    char b[128];
    syscall_trace_get(b, sizeof b);
    sb_printf(s, "%s\n", b);
    return 0;
}

static int64_t write_strace(struct pctx *c, const char *buf, size_t len)
{
    (void)c;
    char w[128];
    if (!capable()) return -EPERM;
    if (!proc_word(buf, len, w, sizeof w)) return -EINVAL;
    syscall_trace_set(w);
    return (int64_t)len;
}

/* /proc/ditto/fb_modes: the screen modes /dev/fb0 can switch to, the one
 * in use marked with a star. */
static int show_fb_modes(struct pctx *c, struct sbuf *s)
{
    (void)c;
    uint32_t m[32][2];
    int n = fbcon_modes(m, 32);
    struct fbcon_info fi;
    bool have = fbcon_get_info(&fi);
    for (int i = 0; i < n; i++)
        sb_printf(s, "%ux%u%s\n", m[i][0], m[i][1], have && fi.width == m[i][0] && fi.height == m[i][1] ? " *" : "");
    return 0;
}


/* /proc/interrupts: every vector that was taken, per CPU, as Linux shows
 * it (a storm shows as one number far above the rest). */
extern uint32_t trap_counts[MAX_CPUS][256];

static int show_interrupts(struct pctx *c, struct sbuf *s)
{
    (void)c;
    int n = cpu_count < MAX_CPUS ? cpu_count : MAX_CPUS;
    sb_printf(s, "    ");
    for (int i = 0; i < n; i++) sb_printf(s, " %10s%d", "CPU", i);
    sb_printf(s, "\n");
    for (int v = 32; v < 256; v++) {
        uint64_t total = 0;
        for (int i = 0; i < n; i++) total += trap_counts[i][v];
        const char *name = NULL, *src = "";
        uint32_t line = 0;
        bool dev = irq_vector_info(v, &name, &src, &line);
        if (!total && !dev) continue;
        sb_printf(s, "%3d:", v);
        for (int i = 0; i < n; i++) sb_printf(s, " %11u", trap_counts[i][v]);
        if (dev) sb_printf(s, "  %-7s %3u  %s\n", src, line, name);
        else sb_printf(s, "  %s\n", v == VEC_APIC_TIMER ? "LOC  local timer" : v == VEC_IPI_RESCHED ? "RES  reschedule IPI"
                                    : v == VEC_IPI_TLB ? "TLB  TLB shootdown IPI" : v == VEC_IPI_HALT ? "HLT  halt IPI"
                                    : v == VEC_APIC_ERROR ? "ERR  APIC error" : v == VEC_SPURIOUS ? "SPU  spurious"
                                    : "?");
    }
    return 0;
}

/* /proc/ditto/cpu: what each CPU's own registers say, sampled on that CPU
 * (cpufreq.c): the frequency it really ran at over 200 ms (APERF/MPERF),
 * how busy it was, its frequency request, and the memory type the
 * framebuffer gets there (the PAT entry its page uses, and the MTRRs).
 * Reading it takes a quarter of a second. */
static const char *mtype(int t)
{
    switch (t) {
    case 0: return "UC";
    case 1: return "WC";
    case 4: return "WT";
    case 5: return "WP";
    case 6: return "WB";
    case 7: return "UC-";
    default: return "?";
    }
}

static int show_cpudiag(struct pctx *c, struct sbuf *s)
{
    (void)c;
    static struct cpudiag_sample a[MAX_CPUS], b[MAX_CPUS];
    struct fbcon_info fi;
    bool have_fb = fbcon_get_info(&fi);
    uint64_t fb_phys = have_fb ? fi.phys : 0;
    int pat_idx = -1;
    pte_t pte = 0;
    if (have_fb && fi.vram) {
        int t = kmap_cache_type((vaddr_t)fi.vram, &pte);
        if (t >= 0) pat_idx = ((pte & PTE_PWT) ? 1 : 0) | ((pte & PTE_PCD) ? 2 : 0);
    }
    int online = 0;
    for (int i = 0; i < cpu_count && i < MAX_CPUS; i++) online += cpus[i].online;
    int got1 = cpudiag_sample_all(fb_phys, a);
    msleep(200);
    int got2 = cpudiag_sample_all(fb_phys, b);
    const struct cpufreq_state *fs = cpufreq_get();
    sb_printf(s, "vendor %s family %#x model %#x stepping %u\n", cpu_features.vendor, cpu_features.family,
              cpu_features.model, cpu_features.stepping);
    sb_printf(s, "brand %s\n", cpu_features.brand);
    sb_printf(s, "cpus_started %d online %d madt_enabled %d sampled %d/%d\n", cpu_count, online, acpi.ncpus, got1, got2);
    sb_printf(s, "tsc_hz %lu invariant_tsc %d\n", tsc_hz(), cpu_features.invariant_tsc);
    sb_printf(s, "cpufreq %s mode %s ok_cpus %d failed_cpus %d (ditto.cpufreq=off|balanced|performance)\n",
              cpufreq_method_name(fs->method), cpufreq_mode_name(fs->mode), fs->ok_cpus, fs->failed_cpus);
    if (have_fb)
        sb_printf(s, "fb phys %#lx size %lu %ux%u pitch %u bpp %u ram %d kernel_pte %#lx pat_index %d user_pat_index 1\n",
                  fi.phys, (uint64_t)fi.pitch * fi.height, fi.width, fi.height, fi.pitch, fi.bpp, fi.ram,
                  (unsigned long)pte, pat_idx);
    else
        sb_printf(s, "fb none\n");
    sb_printf(s, "cpu   mhz  busy%%  pat               fb_pat fb_mtrr fb_eff  mtrr_def  perf_req   perf_cap   en pstate   hwcr\n");
    for (int i = 0; i < cpu_count && i < MAX_CPUS; i++) {
        const struct cpudiag_sample *x = &a[i], *y = &b[i];
        if (!x->seq || !y->seq) { sb_printf(s, "%3d  (no sample)\n", i); continue; }
        uint64_t dt = y->tsc - x->tsc, da = y->aperf - x->aperf, dm = y->mperf - x->mperf;
        uint64_t mhz = 0, busy = 0;
        if ((x->valid & CPUDIAG_APERF) && dm && dt) {
            mhz = tsc_hz() / 1000000 * da / dm;      /* da is at most ~1e9 here */
            busy = dm * 100 / dt;
        }
        int fpat = (pat_idx >= 0 && (y->valid & CPUDIAG_PAT)) ? (int)((y->pat >> (8 * pat_idx)) & 7) : -1;
        /* PAT WC wins over any MTRR type; UC- takes WC from an MTRR. */
        int eff = fpat == 1 ? 1 : fpat == 7 && y->fb_mtrr == 1 ? 1 : fpat == 7 ? 0 : fpat < 0 ? -1
                : (fpat == 0 || y->fb_mtrr == 0) ? 0 : (fpat == 6 ? y->fb_mtrr : fpat);
        sb_printf(s, "%3d %5lu %5lu  %016lx  %-6s %-7s %-6s  %08lx  %08lx   %08lx   %lu  %06lx  %08lx\n", i,
                  mhz, busy, y->pat, fpat < 0 ? "-" : mtype(fpat), y->fb_mtrr < 0 ? "-" : mtype(y->fb_mtrr),
                  eff < 0 ? "-" : mtype(eff), (unsigned long)y->mtrr_def, (unsigned long)y->perf_req,
                  (unsigned long)y->perf_cap, (unsigned long)(y->perf_enable & 1), (unsigned long)y->pstate,
                  (unsigned long)y->hwcr);
    }
    if (pat_idx >= 0) {
        bool all_wc = true;
        for (int i = 0; i < cpu_count && i < MAX_CPUS; i++)
            if (b[i].seq && (b[i].valid & CPUDIAG_PAT) && ((b[i].pat >> (8 * pat_idx)) & 7) != 1) all_wc = false;
        sb_printf(s, "fb_write_combining_all_cpus %s\n", all_wc && pat_idx == 1 ? "yes" : "NO");
    }
    return 0;
}

/* The tree.  Each entry names its directory by index, so keep the order. */
enum {
    D_ROOT, E_SELF, E_THREAD_SELF, E_MEMINFO, E_UPTIME, E_LOADAVG, E_CPUINFO, E_VERSION,
    E_STAT, E_VMSTAT, E_FILESYSTEMS, E_CMDLINE, E_DEVICES, E_MOUNTS,
    D_SYS, D_SYS_KERNEL, E_HOSTNAME, E_DOMAINNAME, E_OSTYPE, E_OSRELEASE, E_KVERSION,
    E_PID_MAX, D_RANDOM, E_BOOT_ID, E_UUID, E_ENTROPY,
    E_PARTITIONS, D_DITTO, E_DITTO_VERSION, E_DITTO_PCI, E_DITTO_DFS, E_DITTO_DISKS, E_DITTO_SMP, E_DITTO_SOUND,
    D_NET, E_NET_DEV, E_NET_ROUTE, E_NET_ARP, E_NET_TCP, E_NET_UDP, E_NET_UNIX,
    D_SYS_FS, D_INOTIFY, E_IN_EVENTS, E_IN_WATCHES, E_IN_INSTANCES,
    E_DITTO_POWER_BUTTON, E_DITTO_STRACE, E_DITTO_FB_MODES,
    E_OVERFLOWUID, E_OVERFLOWGID, D_SYS_USER, E_MAX_USERNS, E_MAX_MNTNS, E_MAX_PIDNS, E_MAX_NETNS,
    E_RT_RUNTIME, E_RT_PERIOD, E_INTERRUPTS, E_DITTO_CPU,
    N_FIXED
};

const struct proc_fixed_entry proc_fixed[N_FIXED] = {
    [D_ROOT] = { "", D_ROOT, FK_DIR, 0555, NULL, NULL, NULL },
    [E_SELF] = { "self", D_ROOT, FK_SELF, 0777, NULL, NULL, NULL },
    [E_THREAD_SELF] = { "thread-self", D_ROOT, FK_THREAD_SELF, 0777, NULL, NULL, NULL },
    [E_MEMINFO] = { "meminfo", D_ROOT, FK_FILE, 0444, show_meminfo, NULL, NULL },
    [E_UPTIME] = { "uptime", D_ROOT, FK_FILE, 0444, show_uptime, NULL, NULL },
    [E_LOADAVG] = { "loadavg", D_ROOT, FK_FILE, 0444, show_loadavg, NULL, NULL },
    [E_CPUINFO] = { "cpuinfo", D_ROOT, FK_FILE, 0444, show_cpuinfo, NULL, NULL },
    [E_VERSION] = { "version", D_ROOT, FK_FILE, 0444, show_version, NULL, NULL },
    [E_STAT] = { "stat", D_ROOT, FK_FILE, 0444, show_stat, NULL, NULL },
    [E_VMSTAT] = { "vmstat", D_ROOT, FK_FILE, 0444, show_vmstat, NULL, NULL },
    [E_FILESYSTEMS] = { "filesystems", D_ROOT, FK_FILE, 0444, show_filesystems, NULL, NULL },
    [E_CMDLINE] = { "cmdline", D_ROOT, FK_FILE, 0444, show_cmdline, NULL, NULL },
    [E_DEVICES] = { "devices", D_ROOT, FK_FILE, 0444, show_devices, NULL, NULL },
    [E_MOUNTS] = { "mounts", D_ROOT, FK_LINK, 0777, NULL, NULL, "self/mounts" },
    [D_SYS] = { "sys", D_ROOT, FK_DIR, 0555, NULL, NULL, NULL },
    [D_SYS_KERNEL] = { "kernel", D_SYS, FK_DIR, 0555, NULL, NULL, NULL },
    [E_HOSTNAME] = { "hostname", D_SYS_KERNEL, FK_FILE, 0644, show_hostname, write_hostname, NULL },
    [E_DOMAINNAME] = { "domainname", D_SYS_KERNEL, FK_FILE, 0644, show_domainname, write_domainname, NULL },
    [E_OSTYPE] = { "ostype", D_SYS_KERNEL, FK_FILE, 0444, show_ostype, NULL, NULL },
    [E_OSRELEASE] = { "osrelease", D_SYS_KERNEL, FK_FILE, 0444, show_osrelease, NULL, NULL },
    [E_KVERSION] = { "version", D_SYS_KERNEL, FK_FILE, 0444, show_kversion, NULL, NULL },
    [E_PID_MAX] = { "pid_max", D_SYS_KERNEL, FK_FILE, 0444, show_pid_max, NULL, NULL },
    [D_RANDOM] = { "random", D_SYS_KERNEL, FK_DIR, 0555, NULL, NULL, NULL },
    [E_BOOT_ID] = { "boot_id", D_RANDOM, FK_FILE, 0444, show_boot_id, NULL, NULL },
    [E_UUID] = { "uuid", D_RANDOM, FK_FILE, 0444, show_uuid, NULL, NULL },
    [E_ENTROPY] = { "entropy_avail", D_RANDOM, FK_FILE, 0444, show_entropy, NULL, NULL },
    [D_DITTO] = { "ditto", D_ROOT, FK_DIR, 0555, NULL, NULL, NULL },
    [E_DITTO_VERSION] = { "version", D_DITTO, FK_FILE, 0444, show_ditto_version, NULL, NULL },
    [E_PARTITIONS] = { "partitions", D_ROOT, FK_FILE, 0444, show_partitions, NULL, NULL },
    [E_DITTO_PCI] = { "pci", D_DITTO, FK_FILE, 0444, show_pci, NULL, NULL },
    [E_DITTO_DFS] = { "dittofs", D_DITTO, FK_FILE, 0444, show_dittofs, NULL, NULL },
    [E_DITTO_DISKS] = { "disks", D_DITTO, FK_FILE, 0444, show_disks, NULL, NULL },
    [E_DITTO_SMP] = { "smp", D_DITTO, FK_FILE, 0444, show_smp, NULL, NULL },
    [E_DITTO_SOUND] = { "sound", D_DITTO, FK_FILE, 0444, show_sound, NULL, NULL },
    [D_NET] = { "net", D_ROOT, FK_DIR, 0555, NULL, NULL, NULL },
    [E_NET_DEV] = { "dev", D_NET, FK_FILE, 0444, show_net_dev, NULL, NULL },
    [E_NET_ROUTE] = { "route", D_NET, FK_FILE, 0444, show_net_route, NULL, NULL },
    [E_NET_ARP] = { "arp", D_NET, FK_FILE, 0444, show_net_arp, NULL, NULL },
    [E_NET_TCP] = { "tcp", D_NET, FK_FILE, 0444, show_net_tcp, NULL, NULL },
    [E_NET_UDP] = { "udp", D_NET, FK_FILE, 0444, show_net_udp, NULL, NULL },
    [E_NET_UNIX] = { "unix", D_NET, FK_FILE, 0444, show_net_unix, NULL, NULL },
    [D_SYS_FS] = { "fs", D_SYS, FK_DIR, 0555, NULL, NULL, NULL },
    [D_INOTIFY] = { "inotify", D_SYS_FS, FK_DIR, 0555, NULL, NULL, NULL },
    [E_IN_EVENTS] = { "max_queued_events", D_INOTIFY, FK_FILE, 0444, show_in_events, NULL, NULL },
    [E_IN_WATCHES] = { "max_user_watches", D_INOTIFY, FK_FILE, 0444, show_in_watches, NULL, NULL },
    [E_IN_INSTANCES] = { "max_user_instances", D_INOTIFY, FK_FILE, 0444, show_in_instances, NULL, NULL },
    [E_DITTO_POWER_BUTTON] = { "power_button", D_DITTO, FK_FILE, 0644, show_power_button, write_power_button, NULL },
    [E_DITTO_STRACE] = { "strace", D_DITTO, FK_FILE, 0644, show_strace, write_strace, NULL },
    [E_DITTO_FB_MODES] = { "fb_modes", D_DITTO, FK_FILE, 0444, show_fb_modes, NULL, NULL },
    [E_OVERFLOWUID] = { "overflowuid", D_SYS_KERNEL, FK_FILE, 0444, show_overflow_id, NULL, NULL },
    [E_OVERFLOWGID] = { "overflowgid", D_SYS_KERNEL, FK_FILE, 0444, show_overflow_id, NULL, NULL },
    [D_SYS_USER] = { "user", D_SYS, FK_DIR, 0555, NULL, NULL, NULL },
    [E_MAX_USERNS] = { "max_user_namespaces", D_SYS_USER, FK_FILE, 0444, show_ns_limit, NULL, NULL },
    [E_MAX_MNTNS] = { "max_mnt_namespaces", D_SYS_USER, FK_FILE, 0444, show_ns_limit, NULL, NULL },
    [E_MAX_PIDNS] = { "max_pid_namespaces", D_SYS_USER, FK_FILE, 0444, show_ns_limit, NULL, NULL },
    [E_MAX_NETNS] = { "max_net_namespaces", D_SYS_USER, FK_FILE, 0444, show_ns_limit, NULL, NULL },
    [E_RT_RUNTIME] = { "sched_rt_runtime_us", D_SYS_KERNEL, FK_FILE, 0644, show_rt_runtime, write_rt_runtime, NULL },
    [E_RT_PERIOD] = { "sched_rt_period_us", D_SYS_KERNEL, FK_FILE, 0644, show_rt_period, write_rt_period, NULL },
    [E_INTERRUPTS] = { "interrupts", D_ROOT, FK_FILE, 0444, show_interrupts, NULL, NULL },
    [E_DITTO_CPU] = { "cpu", D_DITTO, FK_FILE, 0444, show_cpudiag, NULL, NULL },
};
const int proc_fixed_count = N_FIXED;
