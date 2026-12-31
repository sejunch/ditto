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
 * The /dev nodes nvidia-modprobe would make come from linuxkpi rules
 * (below), added before the inits.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <linux/pci.h>
#include <linux/fs.h>
#include <lkpi/os.h>
#include <lkpi/devnode.h>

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

/* ---- /dev nodes ----
 *
 * Neither nvidia nor nvidia-modeset makes its device files: on Linux the
 * user-space driver's nvidia-modprobe (or a udev rule) runs mknod, as
 * NVIDIA's README describes.  Here linuxkpi rules (lkpi/devnode.h) make
 * the same nodes when the drivers add their cdevs:
 *
 *   /dev/nvidiactl        195:255
 *   /dev/nvidia0..N-1     195:0.., one per GPU the nvidia PCI driver
 *                         probed (it numbers them from 0 in probe order,
 *                         and adds the cdev after probing them all)
 *   /dev/nvidia-modeset   195:254
 *   /dev/nvidia-uvm       nvidia-uvm's major, minor 0 (and
 *   /dev/nvidia-uvm-tools minor 1), once nvidia-uvm is linked
 *
 * with NVreg_DeviceFileMode (0666), NVreg_DeviceFileUID and
 * NVreg_DeviceFileGID (0), none when NVreg_ModifyDeviceFiles=0, as
 * nvidia-modprobe reads them from /proc/driver/nvidia/params.  And
 * /dev/nvidia-caps/nvidia-capN for each capability the driver has made,
 * which nvidia-modprobe -f reads from its file under
 * /proc/driver/nvidia/capabilities (or nvidia-nvlink/capabilities):
 * DeviceFileMinor, DeviceFileMode, and DeviceFileModify (0: leave it
 * alone).  Capabilities come and go after the cdev is added, so that
 * rule watches /proc. */

static int param_int(const char *name, int dflt)
{
    const struct lkpi_param *p = lkpi_param_find("nvidia", name);
    if (!p) return dflt;
    if (p->type == LKPI_PARAM_INT) return *(int *)p->var;
    if (p->type == LKPI_PARAM_UINT) return (int)*(unsigned int *)p->var;
    return dflt;
}

static int nv_node(struct lkpi_devnode *out, int k, int max, dev_t devt, const char *name)
{
    if (k >= max || !param_int("NVreg_ModifyDeviceFiles", 1)) return k;
    strscpy(out[k].name, name, sizeof out[k].name);
    out[k].mode = (umode_t)(param_int("NVreg_DeviceFileMode", 0666) & 07777);
    out[k].uid = (unsigned int)param_int("NVreg_DeviceFileUID", 0);
    out[k].gid = (unsigned int)param_int("NVreg_DeviceFileGID", 0);
    out[k].devt = devt;
    return k + 1;
}

/* GPUs the nvidia PCI driver is bound to. */
static unsigned int nv_gpus(void)
{
    unsigned int n = 0;
    struct pci_dev *d = NULL;
    while ((d = pci_get_device(PCI_VENDOR_ID_NVIDIA, PCI_ANY_ID, d)) != NULL)
        if (d->driver && d->driver->name && !strcmp(d->driver->name, "nvidia")) n++;
    return n;
}

static int nodes_gpus(const struct lkpi_devnode_rule *r, dev_t first, unsigned int count, struct lkpi_devnode *out,
                      int max)
{
    (void)r;
    unsigned int gpus = nv_gpus();
    int k = 0;
    for (unsigned int i = 0; i < gpus && i < count; i++) {
        char name[16];
        snprintf(name, sizeof name, "nvidia%u", MINOR(first) + i);
        k = nv_node(out, k, max, MKDEV(MAJOR(first), MINOR(first) + i), name);
    }
    return k;
}

static int nodes_one(const struct lkpi_devnode_rule *r, dev_t first, unsigned int count, struct lkpi_devnode *out,
                     int max)
{
    (void)count;
    return nv_node(out, 0, max, first, r->region);      /* the node is named as the region */
}

static int nodes_uvm(const struct lkpi_devnode_rule *r, dev_t first, unsigned int count, struct lkpi_devnode *out,
                     int max)
{
    (void)r;
    int k = nv_node(out, 0, max, first, "nvidia-uvm");
    if (count > 1) k = nv_node(out, k, max, MKDEV(MAJOR(first), MINOR(first) + 1), "nvidia-uvm-tools");
    return k;
}

struct caps_walk {
    dev_t first;
    unsigned int count;
    struct lkpi_devnode *out;
    int k, max;
};

/* One capability's file: "DeviceFileMinor: 1\nDeviceFileMode: 256\n
 * DeviceFileModify: 1\n" (nv-caps.c). */
static void cap_file(void *ctx, const char *path)
{
    struct caps_walk *w = ctx;
    char full[300], text[160];
    snprintf(full, sizeof full, "/proc/%s", path);
    struct file *f = filp_open(full, O_RDONLY, 0);
    if (IS_ERR(f)) return;
    loff_t pos = 0;
    ssize_t n = kernel_read(f, text, sizeof text - 1, &pos);
    filp_close(f, NULL);
    if (n <= 0) return;
    text[n] = 0;
    int minor, mode, modify;
    const char *a = strstr(text, "DeviceFileMinor:"), *b = strstr(text, "DeviceFileMode:"),
               *c = strstr(text, "DeviceFileModify:");
    if (!a || !b || !c || sscanf(a, "DeviceFileMinor: %d", &minor) != 1 || sscanf(b, "DeviceFileMode: %d", &mode) != 1 ||
        sscanf(c, "DeviceFileModify: %d", &modify) != 1)
        return;
    if (!modify || minor < 0 || (unsigned int)minor < MINOR(w->first) ||
        (unsigned int)minor >= MINOR(w->first) + w->count || w->k >= w->max)
        return;
    struct lkpi_devnode *d = &w->out[w->k++];
    snprintf(d->name, sizeof d->name, "nvidia-caps/nvidia-cap%d", minor);
    d->mode = (umode_t)(mode & 0777);
    d->uid = d->gid = 0;
    d->devt = MKDEV(MAJOR(w->first), (unsigned int)minor);
}

static int nodes_caps(const struct lkpi_devnode_rule *r, dev_t first, unsigned int count, struct lkpi_devnode *out,
                      int max)
{
    (void)r;
    struct caps_walk w = { first, count, out, 0, max };
    lkpi_proc_walk("driver/nvidia/capabilities", cap_file, &w);
    lkpi_proc_walk("driver/nvidia-nvlink/capabilities", cap_file, &w);
    return w.k;
}

static struct lkpi_devnode_rule nv_rules[] = {
    { .region = "nvidia", .nodes = nodes_gpus },
    { .region = "nvidiactl", .nodes = nodes_one },
    { .region = "nvidia-modeset", .nodes = nodes_one },
    { .region = "nvidia-uvm", .nodes = nodes_uvm },
    { .region = "nvidia-caps", .proc_watch = "driver/nvidia", .nodes = nodes_caps },
};

int lkpi_nvidia_boot(void)
{
    /* the /dev nodes, before the drivers add their cdevs */
    for (size_t i = 0; i < ARRAY_SIZE(nv_rules); i++) lkpi_devnode_rule_add(&nv_rules[i]);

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
        lkpi_devnodes_refresh();
        return 0;
    }
    params("nvidia_modeset.", "nvidia_modeset");
    params("nvidia-modeset.", "nvidia_modeset");
    lkpi_nvidia_modeset_ran = true;
    r = lkpi_module_init_nvkms_init();
    lkpi_nvidia_modeset_init_result = r;
    if (r) pr_info("nvidia-modeset: module init returned %d\n", r);
    else pr_info("nvidia-modeset: module init done\n");
    lkpi_devnodes_refresh();
    return 0;
}
