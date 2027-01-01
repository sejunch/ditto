/*
 * cpufreq.c: asking the processor for its speed, and looking at it.
 *
 * Firmware hands the OS a CPU whose frequency control is the OS's job.
 * Linux's amd-pstate and intel_pstate drivers turn on the processor's own
 * performance control (AMD CPPC, Intel HWP) and tell it to favour speed;
 * an OS that does nothing leaves whatever the firmware set, which on
 * some laptops is a low, power-saving request.  Ditto asks, once per CPU
 * as it starts:
 *
 *   - AMD with CPPC (CPUID 8000_0008h EBX bit 27): MSR_AMD_CPPC_ENABLE,
 *     then MSR_AMD_CPPC_REQ with the full range the CPU reports in
 *     MSR_AMD_CPPC_CAP1 (min = lowest nonlinear, max = highest), desired
 *     perf 0 (the CPU chooses) and an energy preference (EPP).
 *   - Intel with HWP (CPUID 6 EAX bit 7): IA32_PM_ENABLE, then
 *     IA32_HWP_REQUEST the same way.
 *   - AMD without CPPC: the legacy P-state control MSR asks for the
 *     fastest P-state the firmware allows (PStateCurLim).
 *
 * ditto.cpufreq=off leaves the firmware's settings alone,
 * ditto.cpufreq=performance asks for EPP 0 (speed over power); the
 * default is "balanced", EPP 0x80, Linux's balance_performance.  Every
 * MSR access is a *_safe one, so a CPU (or a hypervisor) without them
 * only makes the step a no-op, and every step is checked by reading back.
 *
 * The second half samples each CPU's own MSRs from its timer tick, for
 * /proc/ditto/cpu (ditto-diag reads it): the real frequency from APERF
 * and MPERF, the PAT and MTRRs (what memory type the framebuffer really
 * gets on that CPU), and the frequency-control state.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/cpu.h>
#include <arch/paging.h>
#include <arch/percpu.h>
#include <kernel/cpufreq.h>
#include <kernel/fbcon.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/time.h>
#include <kernel/vmm.h>
#include <lib/string.h>

#define MSR_MTRRCAP            0xFE
#define MSR_MTRR_DEF_TYPE      0x2FF
#define MSR_MTRR_PHYSBASE(n)   (0x200 + 2 * (n))
#define MSR_MTRR_PHYSMASK(n)   (0x201 + 2 * (n))
#define MSR_MPERF              0xE7
#define MSR_APERF              0xE8
#define MSR_PM_ENABLE          0x770
#define MSR_HWP_CAPABILITIES   0x771
#define MSR_HWP_REQUEST        0x774
#define MSR_AMD_HWCR           0xC0010015
#define MSR_AMD_PSTATE_CUR_LIM 0xC0010061
#define MSR_AMD_PSTATE_CTL     0xC0010062
#define MSR_AMD_PSTATE_STATUS  0xC0010063
#define MSR_AMD_PSTATE_DEF(n)  (0xC0010064 + (n))
#define MSR_AMD_CPPC_CAP1      0xC00102B0
#define MSR_AMD_CPPC_ENABLE    0xC00102B1
#define MSR_AMD_CPPC_REQ       0xC00102B3

static struct cpufreq_state state;

static bool is_amd(void) { return strcmp(cpu_features.vendor, "AuthenticAMD") == 0; }
static bool is_intel(void) { return strcmp(cpu_features.vendor, "GenuineIntel") == 0; }

static bool has_amd_cppc(void)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    if (a < 0x80000008) return false;
    cpuid(0x80000008, 0, &a, &b, &c, &d);
    return b & (1u << 27);
}

static bool has_hwp(bool *epp)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    if (a < 6) return false;
    cpuid(6, 0, &a, &b, &c, &d);
    *epp = a & (1u << 10);
    return a & (1u << 7);
}

static bool has_aperf(void)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    if (a < 6) return false;
    cpuid(6, 0, &a, &b, &c, &d);
    return c & 1;
}

static bool under_hypervisor(void)
{
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    return c & (1u << 31);
}

static bool has_mtrr(void)
{
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    return d & (1u << 12);
}

const char *cpufreq_mode_name(int m)
{
    static const char *const n[] = { "off", "balanced", "performance" };
    return m >= 0 && m <= 2 ? n[m] : "?";
}

/* The request word of CPPC and HWP share a layout:
 * min [7:0], max [15:8], desired [23:16], EPP [31:24]. */
static uint64_t request(uint32_t min, uint32_t max, uint8_t epp)
{
    return (uint64_t)(min & 0xff) | (uint64_t)(max & 0xff) << 8 | (uint64_t)epp << 24;
}

static int amd_cppc(uint8_t epp, uint64_t *req_out)
{
    uint64_t cap, en, req;
    if (rdmsr_safe(MSR_AMD_CPPC_CAP1, &cap)) return -1;
    uint32_t lowest_nl = (cap >> 8) & 0xff, highest = (cap >> 24) & 0xff;
    if (!highest || lowest_nl > highest) return -1;
    if (wrmsr_safe(MSR_AMD_CPPC_ENABLE, 1) || rdmsr_safe(MSR_AMD_CPPC_ENABLE, &en) || !(en & 1)) return -1;
    uint64_t want = request(lowest_nl, highest, epp);
    if (wrmsr_safe(MSR_AMD_CPPC_REQ, want) || rdmsr_safe(MSR_AMD_CPPC_REQ, &req)) return -1;
    *req_out = req;
    return (req & 0xFFFFFFFF) == want ? 0 : -1;
}

static int intel_hwp(uint8_t epp, bool has_epp, uint64_t *req_out)
{
    uint64_t cap, req;
    if (wrmsr_safe(MSR_PM_ENABLE, 1) || rdmsr_safe(MSR_HWP_CAPABILITIES, &cap)) return -1;
    uint32_t highest = cap & 0xff, lowest = (cap >> 24) & 0xff;
    if (!highest || lowest > highest) return -1;
    uint64_t want = request(lowest, highest, has_epp ? epp : 0);
    if (wrmsr_safe(MSR_HWP_REQUEST, want) || rdmsr_safe(MSR_HWP_REQUEST, &req)) return -1;
    *req_out = req;
    return (req & 0xFFFFFFFF) == want ? 0 : -1;
}

static int amd_legacy(uint64_t *req_out)
{
    uint64_t lim, ctl;
    if (rdmsr_safe(MSR_AMD_PSTATE_CUR_LIM, &lim)) return -1;
    uint64_t fastest = lim & 7;             /* CurPstateLimit: the lowest index allowed */
    if (rdmsr_safe(MSR_AMD_PSTATE_CTL, &ctl)) return -1;
    if ((ctl & 7) != fastest && wrmsr_safe(MSR_AMD_PSTATE_CTL, (ctl & ~7ULL) | fastest)) return -1;
    if (rdmsr_safe(MSR_AMD_PSTATE_CTL, &ctl)) return -1;
    *req_out = ctl;
    return (ctl & 7) == fastest ? 0 : -1;
}

int cpufreq_parse_mode(const char *v)
{
    if (!v || !*v || strcmp(v, "balanced") == 0) return CPUFREQ_BALANCED;
    if (strcmp(v, "off") == 0 || strcmp(v, "0") == 0) return CPUFREQ_OFF;
    if (strcmp(v, "performance") == 0) return CPUFREQ_PERFORMANCE;
    return CPUFREQ_BALANCED;
}

/* On every CPU as it starts (CPU 0 first, which picks the method). */
void cpufreq_init_cpu(void)
{
    struct cpu *c = this_cpu();
    if (c->id == 0) {
        state.mode = cpufreq_parse_mode(boot_cmdline_get("ditto.cpufreq"));
        bool epp = false;
        if (state.mode == CPUFREQ_OFF) state.method = CPUFREQ_NONE;
        else if (is_amd() && has_amd_cppc()) state.method = CPUFREQ_AMD_CPPC;
        else if (is_intel() && has_hwp(&epp)) state.method = CPUFREQ_INTEL_HWP;
        else if (is_amd() && cpu_features.family >= 0x10 && !under_hypervisor()) state.method = CPUFREQ_AMD_PSTATE;
        else state.method = CPUFREQ_NONE;
        state.hwp_epp = epp;
    }
    if (c->id >= MAX_CPUS || state.method == CPUFREQ_NONE) return;
    uint8_t epp = state.mode == CPUFREQ_PERFORMANCE ? 0x00 : 0x80;
    uint64_t req = 0;
    int r = -1;
    switch (state.method) {
    case CPUFREQ_AMD_CPPC: r = amd_cppc(epp, &req); break;
    case CPUFREQ_INTEL_HWP: r = intel_hwp(epp, state.hwp_epp, &req); break;
    case CPUFREQ_AMD_PSTATE: r = amd_legacy(&req); break;
    default: break;
    }
    state.request[c->id] = req;
    if (r == 0) __atomic_add_fetch(&state.ok_cpus, 1, __ATOMIC_RELAXED);
    else __atomic_add_fetch(&state.failed_cpus, 1, __ATOMIC_RELAXED);
    if (c->id == 0)
        printk("cpufreq: %s, %s (요청 %#lx)%s\n", cpufreq_method_name(state.method),
               cpufreq_mode_name(state.mode), (unsigned long)req, r ? " — 실패, 펌웨어 설정 그대로" : "");
}

const char *cpufreq_method_name(int m)
{
    static const char *const n[] = { "없음", "AMD CPPC", "Intel HWP", "AMD P-state" };
    return m >= 0 && m <= 3 ? n[m] : "?";
}

const struct cpufreq_state *cpufreq_get(void) { return &state; }

/* ---- sampling each CPU's own registers ---- */

static volatile uint64_t want_seq;          /* the sample asked for */
static struct cpudiag_sample samples[MAX_CPUS];
static uint64_t sample_fb_phys;             /* the address whose MTRR type is asked */

/* The MTRR memory type of physical address pa on this CPU, or -1 when the
 * CPU has no MTRRs.  Overlaps go by the SDM's rules: UC wins, WT beats WB. */
static int mtrr_type_of(uint64_t pa, uint64_t *def_out, uint64_t *cap_out)
{
    uint64_t cap, def;
    if (!has_mtrr() || rdmsr_safe(MSR_MTRRCAP, &cap) || rdmsr_safe(MSR_MTRR_DEF_TYPE, &def)) return -1;
    *def_out = def;
    *cap_out = cap;
    if (!(def & (1u << 11))) return 0;      /* MTRRs off: all UC */
    int type = -1;
    unsigned n = cap & 0xff;
    for (unsigned i = 0; i < n && i < 32; i++) {
        uint64_t base, mask;
        if (rdmsr_safe(MSR_MTRR_PHYSBASE(i), &base) || rdmsr_safe(MSR_MTRR_PHYSMASK(i), &mask)) break;
        if (!(mask & (1u << 11))) continue;
        uint64_t m = mask & 0x000FFFFFFFFFF000ULL;
        if ((pa & m) != (base & m)) continue;
        int t = (int)(base & 0xff);
        if (type < 0 || t == 0) type = type == 0 ? 0 : t;
        else if ((type == 6 && t == 4) || (type == 4 && t == 6)) type = 4;
    }
    return type < 0 ? (int)(def & 0xff) : type;
}

/* From tick_early on every CPU, without the kernel lock. */
void cpudiag_tick(struct cpu *c)
{
    uint64_t want = __atomic_load_n(&want_seq, __ATOMIC_ACQUIRE);
    if (c->id >= MAX_CPUS) return;
    struct cpudiag_sample *s = &samples[c->id];
    if (!want || s->seq == want) return;
    memset(s, 0, sizeof *s);
    s->valid = 0;
    if (has_aperf()) {
        s->valid |= CPUDIAG_APERF;
        rdmsr_safe(MSR_APERF, &s->aperf);
        rdmsr_safe(MSR_MPERF, &s->mperf);
    }
    s->tsc = rdtsc();
    if (!rdmsr_safe(MSR_PAT, &s->pat)) s->valid |= CPUDIAG_PAT;
    s->fb_mtrr = mtrr_type_of(sample_fb_phys, &s->mtrr_def, &s->mtrr_cap);
    if (is_amd()) {
        if (!rdmsr_safe(MSR_AMD_PSTATE_STATUS, &s->pstate)) s->valid |= CPUDIAG_PSTATE;
        if (!rdmsr_safe(MSR_AMD_HWCR, &s->hwcr)) s->valid |= CPUDIAG_HWCR;
        if (has_amd_cppc() && !rdmsr_safe(MSR_AMD_CPPC_REQ, &s->perf_req) &&
            !rdmsr_safe(MSR_AMD_CPPC_CAP1, &s->perf_cap) && !rdmsr_safe(MSR_AMD_CPPC_ENABLE, &s->perf_enable))
            s->valid |= CPUDIAG_CPPC;
    } else if (is_intel()) {
        bool epp;
        if (has_hwp(&epp) && !rdmsr_safe(MSR_HWP_REQUEST, &s->perf_req) &&
            !rdmsr_safe(MSR_HWP_CAPABILITIES, &s->perf_cap) && !rdmsr_safe(MSR_PM_ENABLE, &s->perf_enable))
            s->valid |= CPUDIAG_HWP;
    }
    __atomic_store_n(&s->seq, want, __ATOMIC_RELEASE);
}

/* Ask every online CPU for a sample and wait (up to 200 ms) for them;
 * the number of CPUs that answered.  Process context. */
int cpudiag_sample_all(uint64_t fb_phys, struct cpudiag_sample *out)
{
    static uint64_t seq;
    sample_fb_phys = fb_phys;
    uint64_t want = ++seq;
    __atomic_store_n(&want_seq, want, __ATOMIC_RELEASE);
    int online = 0, got = 0;
    for (int i = 0; i < cpu_count && i < MAX_CPUS; i++) online += cpus[i].online;
    for (int tries = 0; tries < 40; tries++) {
        got = 0;
        for (int i = 0; i < cpu_count && i < MAX_CPUS; i++)
            if (cpus[i].online && __atomic_load_n(&samples[i].seq, __ATOMIC_ACQUIRE) == want) got++;
        if (got >= online) break;
        msleep(5);
    }
    for (int i = 0; i < MAX_CPUS; i++) {
        out[i] = samples[i];
        if (out[i].seq != want) out[i].valid = 0, out[i].seq = 0;
    }
    return got;
}
