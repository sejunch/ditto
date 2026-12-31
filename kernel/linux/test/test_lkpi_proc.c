/*
 * test_lkpi_proc.c: step 5 of docs/nvidia.md: /proc entries and
 * seq_file, files the kernel opens (filp_open), request_firmware,
 * sscanf, DMI, and in the NVIDIA kernel what nvidia_init_module left.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/seq_file.h>
#include <linux/proc_fs.h>
#include <linux/firmware.h>
#include <linux/dmi.h>
#include <linux/cred.h>
#include <linux/pid.h>
#include <lkpi/ktest.h>

/* The whole text of a file through filp_open/kernel_read, or NULL. */
static char *read_all(const char *path, int *err)
{
    struct file *f = filp_open(path, O_RDONLY, 0);
    if (IS_ERR(f)) { *err = (int)PTR_ERR(f); return NULL; }
    size_t cap = 65536, len = 0;
    char *buf = kmalloc(cap, GFP_KERNEL);
    loff_t pos = 0;
    for (;;) {
        ssize_t n = kernel_read(f, buf + len, cap - 1 - len, &pos);
        if (n <= 0) { *err = (int)n; break; }
        len += (size_t)n;
        if (len == cap - 1) break;
    }
    buf[len] = 0;
    filp_close(f, NULL);
    return buf;
}

static int lines_show(struct seq_file *m, void *v)
{
    int n = *(int *)m->private;
    (void)v;
    for (int i = 0; i < n; i++) seq_printf(m, "line %d of %d\n", i, n);
    return 0;
}
static int lines_open(struct inode *inode, struct file *file) { return single_open(file, lines_show, PDE_DATA(inode)); }
static const struct file_operations lines_fops = {
    .open = lines_open, .read = seq_read, .llseek = seq_lseek, .release = single_release,
};

KTEST(lkpi_proc)
{
    static int few = 3, many = 2000;            /* 2000 lines: the buffer grows past a page */
    struct proc_dir_entry *dir = proc_mkdir("lkpitest/sub", NULL);
    KEXPECT(dir != NULL);
    struct proc_dir_entry *a = proc_create_data("few", 0444, dir, &lines_fops, &few);
    struct proc_dir_entry *b = proc_create_data("many", 0444, dir, &lines_fops, &many);
    KEXPECT(a && b);
    KEXPECT(proc_create_data("few", 0444, dir, &lines_fops, &few) == NULL);   /* taken */

    int err = 0;
    char *t = read_all("/proc/lkpitest/sub/few", &err);
    KEXPECT(t != NULL);
    if (t) KEXPECT_STREQ(t, "line 0 of 3\nline 1 of 3\nline 2 of 3\n");
    kfree(t);
    t = read_all("/proc/lkpitest/sub/many", &err);
    KEXPECT(t != NULL);
    if (t) {
        KEXPECT(strstr(t, "line 0 of 2000\n") == t);
        KEXPECT(strstr(t, "line 1999 of 2000\n") != NULL);
    }
    kfree(t);
    /* read-only: no writes */
    struct file *w = filp_open("/proc/lkpitest/sub/few", O_WRONLY, 0);
    KEXPECT(IS_ERR(w));
    if (!IS_ERR(w)) filp_close(w, NULL);

    remove_proc_entry("few", dir);
    t = read_all("/proc/lkpitest/sub/few", &err);
    KEXPECT(t == NULL && err == -ENOENT);
    kfree(t);
    KEXPECT(proc_mkdir("lkpitest", NULL) == NULL);              /* exists */
    lkpi_remove_proc_entry("lkpitest", NULL);                   /* and everything under it */
    t = read_all("/proc/lkpitest/sub/many", &err);
    KEXPECT(t == NULL && err == -ENOENT);
    kfree(t);
}

KTEST(lkpi_sscanf)
{
    int a = 0, b = 0, n = 0;
    unsigned u = 0;
    unsigned long long ll = 0;
    char s[16];
    KEXPECT_EQ(sscanf("gpu3/mig/gi12", "gpu%d/mig/gi%d", &a, &b), 2);
    KEXPECT_EQ(a, 3);
    KEXPECT_EQ(b, 12);
    KEXPECT_EQ(sscanf("  -17 0x1f zz", "%d %x %s%n", &a, &u, s, &n), 3);
    KEXPECT_EQ(a, -17);
    KEXPECT_EQ(u, 0x1f);
    KEXPECT_STREQ(s, "zz");
    KEXPECT_EQ(n, 13);
    KEXPECT_EQ(sscanf("123456789012", "%llu", &ll), 1);
    KEXPECT_EQ(ll, 123456789012ULL);
    KEXPECT_EQ(sscanf("12ab", "%2d%s", &a, s), 2);
    KEXPECT_EQ(a, 12);
    KEXPECT_EQ(sscanf("x", "%d", &a), 0);
    KEXPECT_EQ(sscanf("", "%d", &a), -1);
}

KTEST(lkpi_kfile)
{
    /* filp_open on a file the test makes, written and read back */
    struct file *f = filp_open("/lkpi-kfile-test", O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (IS_ERR(f)) {
        printk("    skipped: no writable root (%ld)\n", PTR_ERR(f));
        return;
    }
    loff_t pos = 0;
    KEXPECT_EQ(kernel_write(f, "hello firmware", 14, &pos), 14);
    KEXPECT_EQ(pos, 14);
    char buf[32] = { 0 };
    pos = 6;
    KEXPECT_EQ(kernel_read(f, buf, sizeof buf, &pos), 8);
    KEXPECT_STREQ(buf, "firmware");
    filp_close(f, NULL);
    KEXPECT(IS_ERR(filp_open("/no/such/file", O_RDONLY, 0)));

    const struct firmware *fw = (const struct firmware *)1;
    KEXPECT_EQ(firmware_request_nowarn(&fw, "lkpi/none.bin", NULL), -ENOENT);
    KEXPECT(fw == NULL);
    KEXPECT_EQ(request_firmware(&fw, "../etc/passwd", NULL), -EINVAL);
    /* /lib/firmware/lkpi/test.bin, when the image has /lib */
    struct file *g = filp_open("/lib/firmware/lkpi-test.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (!IS_ERR(g)) {
        static char big[20000];
        for (size_t i = 0; i < sizeof big; i++) big[i] = (char)(i * 7);
        pos = 0;
        KEXPECT_EQ(kernel_write(g, big, sizeof big, &pos), (long)sizeof big);
        filp_close(g, NULL);
        KEXPECT_EQ(request_firmware(&fw, "lkpi-test.bin", NULL), 0);
        if (fw) {
            KEXPECT_EQ(fw->size, sizeof big);
            KEXPECT(!memcmp(fw->data, big, sizeof big));
            release_firmware(fw);
        }
    } else {
        printk("    firmware read skipped: no /lib/firmware (%ld)\n", PTR_ERR(g));
    }
}

KTEST(lkpi_task_ids)
{
    /* a kernel thread is root; pids are Ditto's */
    KEXPECT(current->cred != NULL);
    KEXPECT_EQ(__kuid_val(current_euid()), 0);
    KEXPECT(current->fs == NULL);
    struct pid *p = get_task_pid(current, PIDTYPE_PID);
    KEXPECT(p != NULL);
    KEXPECT_EQ(pid_vnr(p), current->pid);
    put_pid(p);
    /* DMI: QEMU's SeaBIOS publishes SMBIOS; under UEFI alone it is NULL */
    const char *v = dmi_get_system_info(DMI_SYS_VENDOR);
    printk("    dmi: vendor %s, product %s, chassis %s\n", v ? v : "(none)",
           dmi_get_system_info(DMI_PRODUCT_NAME) ?: "(none)", dmi_get_system_info(DMI_CHASSIS_TYPE) ?: "(none)");
    if (v) KEXPECT_STREQ(v, "QEMU");
}

/* The NVIDIA kernel only (make check-nvidia).  QEMU has no NVIDIA GPU, so
 * nvidia_init_module did what it does on Linux without one: made
 * /proc/driver/nvidia, the capability and NVLink devices, initialised the
 * core (RM), counted no device, returned -ENODEV and took everything down
 * again.  (It is not run twice: its statics keep state that a module
 * reload would reset.)  The test checks that the unwind left nothing, and reads NVIDIA's own /proc files by setting them
 * up once more (nv_procfs_init, as the init's first step does). */
extern int lkpi_nvidia_boot(void) __attribute__((weak));
extern int lkpi_nvidia_init_result __attribute__((weak));
extern int nv_procfs_init(void) __attribute__((weak));
extern void nv_procfs_exit(void) __attribute__((weak));

KTEST(lkpi_nvidia)
{
    if (!lkpi_nvidia_boot) {
        printk("    skipped: not the NVIDIA kernel\n");
        return;
    }
    int err = 0;
    KEXPECT_EQ(lkpi_nvidia_init_result, -ENODEV);
    char *t = read_all("/proc/driver/nvidia/version", &err);
    KEXPECT(t == NULL && err == -ENOENT);           /* the unwind removed it */
    kfree(t);
    struct file *f = filp_open("/dev/nvidiactl", O_RDWR, 0);
    KEXPECT(IS_ERR(f));
    if (!IS_ERR(f)) filp_close(f, NULL);

    KEXPECT_EQ(nv_procfs_init(), 0);
    t = read_all("/proc/driver/nvidia/version", &err);
    KEXPECT(t != NULL);
    if (t) {
        printk("    /proc/driver/nvidia/version:\n%s", t);
        KEXPECT(strstr(t, "NVRM version:") != NULL);
        KEXPECT(strstr(t, "621.73.07") != NULL);
    }
    kfree(t);
    t = read_all("/proc/driver/nvidia/params", &err);
    KEXPECT(t != NULL);
    if (t) KEXPECT(strstr(t, "EnableMSI") != NULL);
    kfree(t);
    nv_procfs_exit();
    t = read_all("/proc/driver/nvidia/params", &err);
    KEXPECT(t == NULL && err == -ENOENT);
    kfree(t);
}
