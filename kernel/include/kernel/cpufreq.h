/*
 * cpufreq.h: the processor's frequency request, and per-CPU register
 * samples for diagnostics (kernel/arch/x86_64/cpufreq.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_CPUFREQ_H
#define KERNEL_CPUFREQ_H

#include <arch/percpu.h>
#include <kernel/types.h>

enum { CPUFREQ_OFF, CPUFREQ_BALANCED, CPUFREQ_PERFORMANCE };
enum { CPUFREQ_NONE, CPUFREQ_AMD_CPPC, CPUFREQ_INTEL_HWP, CPUFREQ_AMD_PSTATE };

struct cpufreq_state {
    int mode;                       /* CPUFREQ_OFF... (ditto.cpufreq=) */
    int method;                     /* CPUFREQ_NONE... */
    bool hwp_epp;
    int ok_cpus, failed_cpus;
    uint64_t request[MAX_CPUS];     /* what each CPU's request MSR read back */
};

int cpufreq_parse_mode(const char *v);
void cpufreq_init_cpu(void);
const struct cpufreq_state *cpufreq_get(void);
const char *cpufreq_mode_name(int m);
const char *cpufreq_method_name(int m);

#define CPUDIAG_APERF  1
#define CPUDIAG_PAT    2
#define CPUDIAG_PSTATE 4
#define CPUDIAG_HWCR   8
#define CPUDIAG_CPPC   16
#define CPUDIAG_HWP    32

struct cpudiag_sample {
    uint64_t seq;
    uint32_t valid;                 /* CPUDIAG_* */
    int fb_mtrr;                    /* MTRR type of the framebuffer, -1 unknown */
    uint64_t tsc, aperf, mperf;
    uint64_t pat, mtrr_def, mtrr_cap;
    uint64_t pstate, hwcr;
    uint64_t perf_req, perf_cap, perf_enable;   /* CPPC or HWP */
};

void cpudiag_tick(struct cpu *c);
int cpudiag_sample_all(uint64_t fb_phys, struct cpudiag_sample *out);

#endif
