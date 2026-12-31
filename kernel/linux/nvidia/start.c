/*
 * start.c: runs NVIDIA's module inits at boot in the NVIDIA kernel
 * (make kernel NVIDIA=1, docs/nvidia.md steps 5 and 6); linked only
 * there.  kernel/linux/bridge.c's lkpi_drivers_init calls
 * lkpi_nvidia_boot once the kernel's PCI devices, /dev and /proc are up.
 *
 * The order is modprobe's: nvidia, then nvidia-modeset, which uses
 * nvidia's exports (nvidia_get_rm_ops).  When nvidia's init fails, as
 * it does with no NVIDIA GPU (-ENODEV), modprobe nvidia-modeset fails
 * too, before the module's init runs; so here nvidia-modeset's init is
 * not called then, and there is no /dev/nvidia-modeset.
 *
 * Module parameters come from the kernel command line first:
 * nvidia.NVreg_Name=value and nvidia_modeset.name=value (or
 * nvidia-modeset.name=value; as Linux's modprobe options), so the laptop
 * can be told, say, nvidia.NVreg_EnableMSI=0 without a rebuild.
 * nvidia_modeset.off skips nvidia-modeset alone (nvidia.off, which skips
 * both, is bridge.c's).
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <lkpi/os.h>

int lkpi_module_init_nvidia_init_module(void);
int lkpi_module_init_nvkms_init(void);
int lkpi_nvidia_boot(void);
int lkpi_nvidia_init_result;           /* what nvidia_init_module returned (ktest lkpi_nvidia) */
bool lkpi_nvidia_modeset_ran;          /* nvkms_init was called (ktest lkpi_nvidia_modeset) */
int lkpi_nvidia_modeset_init_result;   /* and what it returned */

/* Each word of the command line that starts with prefix ("nvidia.")
 * and has name=value sets module's parameter name. */
static void params(const char *prefix, const char *module)
{
    size_t pl = strlen(prefix);
    const char *s = lkpi_os_cmdline();
    while (s && *s) {
        while (*s == ' ') s++;
        const char *end = s;
        while (*end && *end != ' ') end++;
        if (!strncmp(s, prefix, pl)) {
            char name[64], value[128];
            const char *eq = memchr(s, '=', (size_t)(end - s));
            size_t nl = eq ? (size_t)(eq - s - pl) : 0;
            size_t vl = eq ? (size_t)(end - eq - 1) : 0;
            if (eq && nl && nl < sizeof name && vl < sizeof value) {
                memcpy(name, s + pl, nl);
                name[nl] = 0;
                memcpy(value, eq + 1, vl);
                value[vl] = 0;
                if (lkpi_param_set(module, name, value))
                    pr_warn("%s: unknown parameter %s\n", module, name);
            }
        }
        s = end;
    }
}

static bool cmdline_has_word(const char *word)
{
    size_t wl = strlen(word);
    for (const char *s = lkpi_os_cmdline(); s && *s; ) {
        while (*s == ' ') s++;
        const char *end = s;
        while (*end && *end != ' ') end++;
        if ((size_t)(end - s) == wl && !strncmp(s, word, wl)) return true;
        s = end;
    }
    return false;
}

int lkpi_nvidia_boot(void)
{
    /* Ditto's defaults, before the command line's: no IMEX channels (a
     * multi-node NVLink feature; its 2048 minors do not fit Ditto's 8-bit
     * minors, and init fails on them). */
    lkpi_param_set("nvidia", "NVreg_ImexChannelCount", "0");
    params("nvidia.", "nvidia");
    int r = lkpi_module_init_nvidia_init_module();
    lkpi_nvidia_init_result = r;
    if (r) {
        pr_info("nvidia: module init returned %d (no NVIDIA GPU, or it failed)\n", r);
        pr_info("nvidia-modeset: not loaded: it needs nvidia (as modprobe on Linux)\n");
        return r;
    }
    pr_info("nvidia: module init done\n");

    if (cmdline_has_word("nvidia_modeset.off") || cmdline_has_word("nvidia-modeset.off")) {
        pr_info("nvidia-modeset: skipped (nvidia_modeset.off)\n");
        return 0;
    }
    params("nvidia_modeset.", "nvidia_modeset");
    params("nvidia-modeset.", "nvidia_modeset");
    lkpi_nvidia_modeset_ran = true;
    r = lkpi_module_init_nvkms_init();
    lkpi_nvidia_modeset_init_result = r;
    if (r) pr_info("nvidia-modeset: module init returned %d\n", r);
    else pr_info("nvidia-modeset: module init done\n");
    return 0;
}
