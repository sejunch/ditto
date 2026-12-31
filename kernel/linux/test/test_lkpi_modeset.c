/*
 * test_lkpi_modeset.c: step 6 of docs/nvidia.md, nvidia-modeset in the
 * NVIDIA kernel (make check-nvidia; elsewhere it skips).
 *
 * QEMU has no NVIDIA GPU, so nvidia_init_module failed with -ENODEV and,
 * as modprobe would on Linux, nvidia-modeset's init (nvkms_init) was not
 * called: its device number (195:254) and /proc/driver/nvidia-modeset
 * must be free.  Its init cannot be tried by hand either: its first RM
 * call (nvKmsModuleLoad's NV01_ROOT) would reach the core that nvidia's
 * failed init has shut down.  What runs without RM is checked: the
 * interfaces the modules link through, each a version handshake
 * (nvidia_get_rm_ops, which nvidia-modeset calls in nvidia;
 * nvKmsKapiGetFunctionsTable, which nvidia-drm calls in nvidia-modeset),
 * and NVKMS's soft-float helpers, which run its core's code.  And
 * start.c's /dev rules (lkpi_nvidia_devnodes), in nvidia-modprobe's place.
 *
 * NVIDIA's headers are not visible here, so the two tables are opaque
 * buffers: both start with the version string (nv-modeset-interface.h,
 * nvkms-kapi.h), and are 72 and 424 bytes in 621.73.07.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/cdev.h>
#include <linux/moduleparam.h>
#include <lkpi/ktest.h>
#include <lkpi/os.h>
#include <lkpi/devnode.h>

extern int lkpi_nvidia_boot(void) __attribute__((weak));
extern int lkpi_nvidia_init_result __attribute__((weak));
extern bool lkpi_nvidia_modeset_ran __attribute__((weak));
extern unsigned int nvidia_get_rm_ops(void *rm_ops) __attribute__((weak));
extern unsigned char nvKmsKapiGetFunctionsTable(void *table) __attribute__((weak));
extern u32 nvKmsKapiF16ToF32(u16 a) __attribute__((weak));
extern u16 nvKmsKapiF32ToF16(u32 a) __attribute__((weak));
extern u32 nvKmsKapiF32Mul(u32 a, u32 b) __attribute__((weak));
extern u32 nvKmsKapiF32Div(u32 a, u32 b) __attribute__((weak));
extern u32 nvKmsKapiF32Add(u32 a, u32 b) __attribute__((weak));
extern u32 nvKmsKapiF32ToUI32RMinMag(u32 a, unsigned char exact) __attribute__((weak));
extern u32 nvKmsKapiUI32ToF32(u32 a) __attribute__((weak));

#define NV_OK 0u
#define NV_ERR_GENERIC 0xffffu
#define RM_OPS_WORDS 9                  /* sizeof (nvidia_modeset_rm_ops_t) / 8 */

KTEST(lkpi_nvidia_modeset)
{
    if (!lkpi_nvidia_boot) {
        printk("    skipped: not the NVIDIA kernel\n");
        return;
    }
    KEXPECT_EQ(lkpi_nvidia_init_result, -ENODEV);
    KEXPECT(!lkpi_nvidia_modeset_ran);

    /* Nothing of nvidia-modeset's is registered: 195:254 is free, and
     * there is no /proc/driver/nvidia-modeset. */
    KEXPECT_EQ(register_chrdev_region(MKDEV(195, 254), 1, "ktest"), 0);
    unregister_chrdev_region(MKDEV(195, 254), 1);
    struct file *f = filp_open("/proc/driver/nvidia-modeset/version", O_RDONLY, 0);
    KEXPECT(IS_ERR(f));
    if (!IS_ERR(f)) filp_close(f, NULL);

    /* nvidia.ko's interface for nvidia-modeset: a wrong version is
     * refused with nvidia's own written back; the right one fills the
     * table (allow_write_combining, then seven calls). */
    void **ops = kzalloc(4096, GFP_KERNEL);
    ops[0] = (void *)"0.0";
    KEXPECT_EQ(nvidia_get_rm_ops(ops), NV_ERR_GENERIC);
    KEXPECT_STREQ((const char *)ops[0], "621.73.07");
    KEXPECT_EQ(nvidia_get_rm_ops(ops), NV_OK);
    KEXPECT_EQ(*(unsigned char *)&ops[1], 1);       /* allow_write_combining */
    for (int i = 2; i < RM_OPS_WORDS; i++) KEXPECT(ops[i] != NULL);
    KEXPECT(ops[RM_OPS_WORDS] == NULL);             /* nothing past the table */

    /* nvidia-modeset's interface for nvidia-drm (NVKMS KAPI), likewise. */
    memset(ops, 0, 4096);
    ops[0] = (void *)"0.0";
    KEXPECT_EQ(nvKmsKapiGetFunctionsTable(ops), 0);
    KEXPECT_STREQ((const char *)ops[0], "621.73.07");
    KEXPECT_EQ(nvKmsKapiGetFunctionsTable(ops), 1);
    int calls = 0;
    for (int i = 2; i < 424 / 8; i++) calls += ops[i] != NULL;
    printk("    NVKMS KAPI table: %d calls\n", calls);
    KEXPECT(calls > 40);
    kfree(ops);

    /* NVKMS's soft-float (the core's code; no FPU in the kernel). */
    KEXPECT_EQ(nvKmsKapiF16ToF32(0x3c00), 0x3f800000);          /* 1.0 */
    KEXPECT_EQ(nvKmsKapiF32ToF16(0xc0000000), 0xc000);          /* -2.0 */
    KEXPECT_EQ(nvKmsKapiF32Mul(0x40000000, 0x40400000), 0x40c00000); /* 2 * 3 = 6 */
    KEXPECT_EQ(nvKmsKapiF32Div(0x3f800000, 0x40400000), 0x3eaaaaab); /* 1 / 3 */
    KEXPECT_EQ(nvKmsKapiF32Add(0x3fc00000, 0x3fc00000), 0x40400000); /* 1.5 + 1.5 */
    KEXPECT_EQ(nvKmsKapiF32ToUI32RMinMag(0x40b00000, 0), 5);    /* 5.5 */
    KEXPECT_EQ(nvKmsKapiUI32ToF32(1920), 0x44f00000);
}

static bool node_there(const char *path)
{
    unsigned int m, u, g, ma, mi;
    return lkpi_os_ktest_stat(path, &m, &u, &g, &ma, &mi) == 0;
}

static bool node_is(const struct lkpi_devnode *n, const char *name, umode_t mode, unsigned int id, dev_t devt)
{
    return !strcmp(n->name, name) && n->mode == mode && n->uid == id && n->gid == id && n->devt == devt;
}

static int t_ctl_opens;
static int t_ctl_open(struct inode *inode, struct file *f) { (void)inode; (void)f; t_ctl_opens++; return 0; }
static const struct file_operations t_ctl_fops = { .open = t_ctl_open };

/* start.c's /dev rules, in place of nvidia-modprobe. */
KTEST(lkpi_nvidia_devnodes)
{
    if (!lkpi_nvidia_boot) {
        printk("    skipped: not the NVIDIA kernel\n");
        return;
    }
    /* nvidia's init failed before it added its cdevs: no nodes */
    KEXPECT(!node_there("/dev/nvidiactl") && !node_there("/dev/nvidia0") && !node_there("/dev/nvidia-modeset"));
    struct lkpi_devnode_rule *gpus = lkpi_devnode_rule_find("nvidia"), *ctl = lkpi_devnode_rule_find("nvidiactl"),
                             *ms = lkpi_devnode_rule_find("nvidia-modeset"), *uvm = lkpi_devnode_rule_find("nvidia-uvm"),
                             *caps = lkpi_devnode_rule_find("nvidia-caps");
    KEXPECT(gpus && ctl && ms && uvm && caps);
    struct lkpi_devnode *n = kcalloc(LKPI_DEVNODE_MAX, sizeof *n, GFP_KERNEL);
    if (!gpus || !ctl || !ms || !uvm || !caps || !n) {
        kfree(n);
        return;
    }
    KEXPECT_EQ(ctl->nodes(ctl, MKDEV(195, 255), 1, n, LKPI_DEVNODE_MAX), 1);
    KEXPECT(node_is(&n[0], "nvidiactl", 0666, 0, MKDEV(195, 255)));
    KEXPECT_EQ(ms->nodes(ms, MKDEV(195, 254), 1, n, LKPI_DEVNODE_MAX), 1);
    KEXPECT(node_is(&n[0], "nvidia-modeset", 0666, 0, MKDEV(195, 254)));
    KEXPECT_EQ(gpus->nodes(gpus, MKDEV(195, 0), 248, n, LKPI_DEVNODE_MAX), 0);  /* no GPU probed */
    KEXPECT_EQ(uvm->nodes(uvm, MKDEV(240, 0), 2, n, LKPI_DEVNODE_MAX), 2);
    KEXPECT(node_is(&n[0], "nvidia-uvm", 0666, 0, MKDEV(240, 0)) && node_is(&n[1], "nvidia-uvm-tools", 0666, 0, MKDEV(240, 1)));
    KEXPECT_EQ(caps->nodes(caps, MKDEV(239, 0), 256, n, LKPI_DEVNODE_MAX), 0); /* no capabilities made */
    /* the parameters nvidia-modprobe honours */
    KEXPECT_EQ(lkpi_param_set("nvidia", "NVreg_DeviceFileMode", "0660"), 0);
    KEXPECT_EQ(lkpi_param_set("nvidia", "NVreg_DeviceFileUID", "1000"), 0);
    KEXPECT_EQ(lkpi_param_set("nvidia", "NVreg_DeviceFileGID", "1000"), 0);
    KEXPECT_EQ(ctl->nodes(ctl, MKDEV(195, 255), 1, n, LKPI_DEVNODE_MAX), 1);
    KEXPECT(node_is(&n[0], "nvidiactl", 0660, 1000, MKDEV(195, 255)));
    KEXPECT_EQ(lkpi_param_set("nvidia", "NVreg_ModifyDeviceFiles", "0"), 0);
    KEXPECT_EQ(ctl->nodes(ctl, MKDEV(195, 255), 1, n, LKPI_DEVNODE_MAX), 0);   /* leave the files alone */
    lkpi_param_set("nvidia", "NVreg_ModifyDeviceFiles", "1");
    lkpi_param_set("nvidia", "NVreg_DeviceFileMode", "0666");
    lkpi_param_set("nvidia", "NVreg_DeviceFileUID", "0");
    lkpi_param_set("nvidia", "NVreg_DeviceFileGID", "0");
    kfree(n);
    /* end to end, as nv.c registers its control device: the node comes
     * with cdev_add, opens the cdev and goes with cdev_del */
    struct cdev cd;
    KEXPECT_EQ(register_chrdev_region(MKDEV(195, 255), 1, "nvidiactl"), 0);
    cdev_init(&cd, &t_ctl_fops);
    KEXPECT_EQ(cdev_add(&cd, MKDEV(195, 255), 1), 0);
    unsigned int m = 0, u = 1, g = 1, ma = 0, mi = 0;
    KEXPECT_EQ(lkpi_os_ktest_stat("/dev/nvidiactl", &m, &u, &g, &ma, &mi), 0);
    KEXPECT(m == (S_IFCHR | 0666) && u == 0 && g == 0 && ma == 195 && mi == 255);
    int err = 0;
    void *f = lkpi_os_ktest_open("/dev/nvidiactl", O_RDWR, &err);
    KEXPECT(f != NULL && t_ctl_opens == 1);
    if (f) lkpi_os_ktest_close(f);
    cdev_del(&cd);
    unregister_chrdev_region(MKDEV(195, 255), 1);
    KEXPECT(!node_there("/dev/nvidiactl"));
}
