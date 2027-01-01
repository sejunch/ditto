/*
 * main.c: kernel entry and start-up order.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/cpu.h>
#include <arch/percpu.h>
#include <arch/trap.h>
#include <kernel/cpufreq.h>
#include <kernel/block.h>
#include <kernel/pci.h>
#include <kernel/sound.h>
#include <kernel/usb.h>
#include <kernel/fbcon.h>
#include <kernel/virtio_gpu.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/mm.h>
#include <kernel/random.h>
#include <kernel/vfs.h>
#include <kernel/serial.h>
#include <kernel/term.h>
#include <kernel/tty.h>
#include <kernel/version.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/slab.h>
#include <kernel/ktest.h>
#include <kernel/proc.h>
#include <arch/io.h>
#include <arch/apic.h>
#include <kernel/acpi.h>
#include <kernel/efi.h>
#include <kernel/irq.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/sched.h>
#include <kernel/net.h>
#include <kernel/power.h>
#include <kernel/syscall.h>
#include <arch/smp.h>
#include <arch/fpu.h>

void vmm_enable_buddy(void);

static void serial_console_write(struct console *c, const char *s, size_t n)
{
    (void)c;
    serial_write(COM1, s, n);
}

static struct console serial_console = { .name = "serial", .write = serial_console_write };

static void banner(void)
{
    printk("\033[1;36m" DITTO_NAME " " DITTO_VERSION "\033[0m  " DITTO_TAGLINE "\n\n");
}

/* The rest of boot runs as a thread, so it may sleep. */
static void mount_initial_filesystems(void)
{
    vfs_init();
    devfs_init();
    extern void fuse_register(void);
    fuse_register();                /* FUSE, /dev/fuse and fusectl */
    efivarfs_register();            /* /sys/firmware/efi/efivars, with UEFI runtime services */
    futex_init();
    vfs_mkdir_at(vfs_root(), "/tmp", 01777);
    vfs_mount("tmpfs", "/tmp", "tmpfs", 0, NULL);
    for (int i = 0; i < boot_info.mod_count; i++) {
        struct boot_module *m = &boot_info.mods[i];
        printk("initramfs: module %d \"%s\" (%lu KiB)\n", i, m->name,
               (unsigned long)((m->end - m->start) / 1024));
        initramfs_unpack(phys_to_virt(m->start), m->end - m->start);
    }
    procfs_init();
}

void lkpi_drivers_init(void);        /* kernel/linux/bridge.c */

static void kernel_init(void *arg)
{
    random_init();
    mount_initial_filesystems();
    pci_init();                     /* finds the disks, which appear in /dev */
    virtio_blk_init();
    ahci_init();
    nvme_init();
    net_init();                     /* loopback and the stack's own thread */
    virtio_net_init();              /* network cards, if any */
    e1000_init();
    virtio_gpu_init();              /* a virtio GPU, for the screen if there is no other */
    sound_init();                   /* a sound card, if any: /dev/dsp */
    lkpi_drivers_init();            /* Linux drivers linked in (NVIDIA=1 kernels, lkpi_testdev), else nothing */
    if (boot_cmdline_has("ktest")) {
        int failed = ktest_run_all(boot_cmdline_get("ktest"));
        qemu_exit(failed ? 1 : 0);
    }
    /* Hangul needs pixels: move the console onto the framebuffer. */
    struct screen *scr = fbcon_init();
    if (scr) vt_switch_screen(scr);
    tty_devices_init();
    fbdev_init();                   /* /dev/fb0 on the same pixels */
    drm_init();                     /* and /dev/dri/card0 */
    ps2kbd_init();                  /* and the mouse, /dev/input/mice */
    xhci_init();                    /* USB keyboards, mice, tablets, disks */
    acpi_button_init();             /* the power button, through the SCI */

    /* Become PID 1: the program named by init= (default /sbin/init). */
    static char path[128] = "/sbin/init";
    const char *iarg = boot_cmdline_get("init");
    if (iarg) {
        size_t n = 0;
        while (iarg[n] && iarg[n] != ' ' && n < sizeof path - 1) { path[n] = iarg[n]; n++; }
        path[n] = 0;
    }
    /* initarg=WORD gives it one argument, e.g. the one test utest runs. */
    static char iarg1[64];
    const char *aarg = boot_cmdline_get("initarg");
    if (aarg) {
        size_t n = 0;
        while (aarg[n] && aarg[n] != ' ' && n < sizeof iarg1 - 1) { iarg1[n] = aarg[n]; n++; }
        iarg1[n] = 0;
    }
    char *argv[] = { path, iarg1[0] ? iarg1 : NULL, NULL };
    char *envp[] = { "HOME=/", "PATH=/bin:/sbin:/usr/bin", "TERM=linux", "LANG=ko_KR.UTF-8", NULL };
    printk("boot complete, starting %s\n", path);
    proc_start_init(path, argv, envp);
}

void kmain(uint32_t magic, paddr_t mbi)
{
    /* Consoles first, so everything after can report problems. */
    serial_init(COM1);
    console_register(&serial_console);
    vt_early_init();

    banner();

    multiboot_parse(magic, mbi);
    cpu_detect();
    printk("cpu: %s (%s) family %u model %u\n",
           cpu_features.brand[0] ? cpu_features.brand : "unknown", cpu_features.vendor,
           cpu_features.family, cpu_features.model);

    cpus[0].id = 0;
    gdt_init_cpu(&cpus[0]);
    idt_init();
    cpu_init_bsp();
    fpu_init_cpu();

    printk("boot: loader \"%s\", command line \"%s\"\n", boot_info.loader, boot_info.cmdline);
    for (int i = 0; i < boot_info.mmap_count; i++) {
        const struct boot_mem_region *r = &boot_info.mmap[i];
        printk("  mem %016lx-%016lx %s\n", r->base, r->base + r->len - 1,
               r->type == 1 ? "usable" : r->type == 3 ? "ACPI" : r->type == 4 ? "ACPI NVS" : "reserved");
    }


    panic_exits_qemu = boot_cmdline_has("ktest") || boot_cmdline_has("panic=exit");
    syscall_trace_all = boot_cmdline_has("strace");
    syscall_trace_quiet = boot_cmdline_has("strace_quiet");
    if (syscall_trace_all) {
        const char *only = boot_cmdline_get("strace");      /* strace=prog1,prog2 */
        if (only) syscall_trace_only(only);
    }

    pmm_early_init();
    vmm_init();
    pmm_init();
    vmm_enable_buddy();
    slab_init();
    pmm_dump();

    acpi_init();
    efi_init();
    time_init();
    lapic_init();
    cpus[0].apic_id = lapic_id();
    irq_init();
    timer_init();
    sti();
    cpufreq_init_cpu();             /* the processor's speed request (CPU 0) */

    sched_init();
    smp_init();
    if (!kthread_run(kernel_init, NULL, "init"))
        panic("cannot start the init thread");
    cpu_idle();
}
