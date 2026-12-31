/*
 * start.c: runs NVIDIA's module init at boot in the NVIDIA kernel
 * (make kernel NVIDIA=1, docs/nvidia.md step 5); linked only there.
 * kernel/linux/bridge.c's lkpi_drivers_init calls lkpi_nvidia_boot once
 * the kernel's PCI devices, /dev and /proc are up.
 *
 * Module parameters come from the kernel command line first:
 * nvidia.NVreg_Name=value (as Linux's modprobe options), so the laptop
 * can be told, say, nvidia.NVreg_EnableMSI=0 without a rebuild.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <lkpi/os.h>

int lkpi_module_init_nvidia_init_module(void);
int lkpi_nvidia_boot(void);
int lkpi_nvidia_init_result;           /* what nvidia_init_module returned (ktest lkpi_nvidia) */


static void nvidia_params(void)
{
    const char *s = lkpi_os_cmdline();
    while (s && *s) {
        while (*s == ' ') s++;
        const char *end = s;
        while (*end && *end != ' ') end++;
        if (!strncmp(s, "nvidia.", 7)) {
            char name[64], value[128];
            const char *eq = memchr(s, '=', (size_t)(end - s));
            size_t nl = eq ? (size_t)(eq - s - 7) : 0;
            size_t vl = eq ? (size_t)(end - eq - 1) : 0;
            if (eq && nl && nl < sizeof name && vl < sizeof value) {
                memcpy(name, s + 7, nl);
                name[nl] = 0;
                memcpy(value, eq + 1, vl);
                value[vl] = 0;
                if (lkpi_param_set("nvidia", name, value))
                    pr_warn("nvidia: unknown parameter %s\n", name);
            }
        }
        s = end;
    }
}

int lkpi_nvidia_boot(void)
{
    /* Ditto's defaults, before the command line's: no IMEX channels (a
     * multi-node NVLink feature; its 2048 minors do not fit Ditto's 8-bit
     * minors, and init fails on them). */
    lkpi_param_set("nvidia", "NVreg_ImexChannelCount", "0");
    nvidia_params();
    int r = lkpi_module_init_nvidia_init_module();
    lkpi_nvidia_init_result = r;
    if (r) pr_info("nvidia: module init returned %d (no NVIDIA GPU, or it failed)\n", r);
    else pr_info("nvidia: module init done\n");
    return r;
}
