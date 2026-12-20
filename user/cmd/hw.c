/*
 * hw.c: hwinfo, what the machine is made of and what Ditto drives.
 *
 * For trying Ditto on a real computer: the processor (by name, cores,
 * threads, and the instruction sets games care about), memory, the
 * screen Ditto draws on, disks, and every PCI device with its maker,
 * what kind of device it is, and whether Ditto has a driver for it.
 * Graphics cards get their model where the table below knows the chip
 * (the laptops Ditto is aimed at first: GeForce RTX 40 laptop chips and
 * Radeon 700M integrated graphics).
 *
 *   hwinfo        everything
 *   hwinfo -p     PCI devices only
 *   hwinfo -c     the processor only
 *
 * SPDX-License-Identifier: MIT
 */
#include "cmd.h"

#include <ctype.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <unistd.h>

static bool slurp(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t got = 0;
    ssize_t r;
    while (got + 1 < n && (r = read(fd, buf + got, n - 1 - got)) > 0) got += (size_t)r;
    close(fd);
    buf[got] = 0;
    return true;
}

/* Print s padded to w columns (Hangul takes two). */
static void putpad(const char *s, int w)
{
    fputs(s, stdout);
    for (int n = text_width(s); n < w; n++) putchar(' ');
}

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

/* ---- the processor ---- */

static const char *amd_core_name(unsigned family, unsigned model)
{
    if (family == 0x19) {
        if (model >= 0x60 && model <= 0x7f) return "Zen 4 (Phoenix / Raphael)";
        if (model >= 0x10 && model <= 0x1f) return "Zen 4 (Genoa)";
        if (model >= 0xa0 && model <= 0xaf) return "Zen 4c";
        if (model >= 0x40 && model <= 0x4f) return "Zen 3+ (Rembrandt)";
        return "Zen 3 / Zen 4";
    }
    if (family == 0x1a) return "Zen 5";
    if (family == 0x17) return "Zen / Zen 2";
    return NULL;
}

static void show_cpu(void)
{
    uint32_t r[4], name[13] = {0};
    cpuid(0, 0, r);
    uint32_t max = r[0];
    char vendor[13];
    memcpy(vendor, &r[1], 4);
    memcpy(vendor + 4, &r[3], 4);
    memcpy(vendor + 8, &r[2], 4);
    vendor[12] = 0;
    bool amd = !strcmp(vendor, "AuthenticAMD"), intel = !strcmp(vendor, "GenuineIntel");
    cpuid(0x80000000, 0, r);
    uint32_t maxx = r[0];
    if (maxx >= 0x80000004)
        for (uint32_t i = 0; i < 3; i++) cpuid(0x80000002 + i, 0, &name[i * 4]);
    const char *n = (const char *)name;
    while (*n == ' ') n++;
    putpad("CPU", 9);
    printf("%s\n", *n ? n : vendor);

    uint32_t sig[4];
    cpuid(1, 0, sig);
    unsigned family = (sig[0] >> 8) & 0xf, model = (sig[0] >> 4) & 0xf;
    if (family == 0xf) family += (sig[0] >> 20) & 0xff;
    if (family == 6 || family >= 0xf) model |= ((sig[0] >> 16) & 0xf) << 4;

    /* Threads and cores of the whole package, from the CPU itself. */
    unsigned threads = 0, per_core = 1;
    if (amd && maxx >= 0x80000008) {
        cpuid(0x80000008, 0, r);
        threads = (r[2] & 0xff) + 1;
        if (maxx >= 0x8000001e) {
            cpuid(0x8000001e, 0, r);
            per_core = ((r[1] >> 8) & 0xff) + 1;
        }
    } else if (intel && max >= 0xb) {
        for (uint32_t lvl = 0; lvl < 4; lvl++) {
            cpuid(0xb, lvl, r);
            unsigned type = (r[2] >> 8) & 0xff;
            if (!type) break;
            if (type == 1) per_core = r[1] & 0xffff;
            if (type == 2) threads = r[1] & 0xffff;
        }
    }
    if (!threads) threads = (sig[1] >> 16) & 0xff;
    if (!per_core) per_core = 1;
    long used = sysconf(_SC_NPROCESSORS_ONLN);
    if (threads) {
        if (lang_is_korean())
            printf("         %u코어 %u스레드, Ditto가 쓰는 것 %ld개\n", threads / per_core, threads, used);
        else
            printf("         %u cores, %u threads; Ditto uses %ld\n", threads / per_core, threads, used);
    }
    const char *core = amd ? amd_core_name(family, model) : NULL;
    printf("         %s %#x, %s %#x%s%s%s\n", TR("계열", "family"), family, TR("모델", "model"), model,
           core ? " (" : "", core ? core : "", core ? ")" : "");

    uint32_t f7[4] = {0}, fx[4] = {0};
    if (max >= 7) cpuid(7, 0, f7);
    if (maxx >= 0x80000001) cpuid(0x80000001, 0, fx);
    struct { const char *name; bool on; } feat[] = {
        { "SSE4.2", sig[2] & (1u << 20) }, { "AVX", sig[2] & (1u << 28) }, { "AVX2", f7[1] & (1u << 5) },
        { "AVX-512", f7[1] & (1u << 16) }, { "AES", sig[2] & (1u << 25) }, { "SHA", f7[1] & (1u << 29) },
        { amd ? "SVM" : "VT-x", amd ? (fx[2] & (1u << 2)) : (sig[2] & (1u << 5)) },
    };
    printf("         ");
    for (size_t i = 0; i < sizeof feat / sizeof feat[0]; i++)
        printf("%s%s %s", i ? ", " : "", feat[i].name, feat[i].on ? TR("있음", "yes") : TR("없음", "no"));
    printf("\n");
}

/* ---- memory, screen, disks ---- */

static long meminfo_kb(const char *buf, const char *key)
{
    const char *p = strstr(buf, key);
    return p ? strtol(p + strlen(key), NULL, 10) : -1;
}

static void show_memory_screen_disks(void)
{
    char buf[4096];
    if (slurp("/proc/meminfo", buf, sizeof buf)) {
        long total = meminfo_kb(buf, "MemTotal:"), avail = meminfo_kb(buf, "MemAvailable:");
        putpad(TR("메모리", "Memory"), 9);
        printf("%.1f GB", total / 1048576.0);
        if (avail >= 0) printf(TR(" (남은 것 %.1f GB)", " (%.1f GB available)"), avail / 1048576.0);
        printf("\n");
    }
    int fb = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
    struct fb_var_screeninfo v;
    if (fb >= 0 && ioctl(fb, FBIOGET_VSCREENINFO, &v) == 0) {
        putpad(TR("화면", "Screen"), 9);
        printf("%ux%u, %u%s\n", v.xres, v.yres, v.bits_per_pixel, TR("비트", "-bit"));
    }
    if (fb >= 0) close(fb);
    char parts[4096];
    if (slurp("/proc/partitions", parts, sizeof parts)) {
        bool first = true;
        for (char *line = strtok(parts, "\n"); line; line = strtok(NULL, "\n")) {
            unsigned maj, min;
            unsigned long long kb;
            char name[64];
            if (sscanf(line, "%u %u %llu %63s", &maj, &min, &kb, name) != 4) continue;
            size_t nl = strlen(name);
            /* whole disks only: vda, sda, nvme0n1 (not vda1, nvme0n1p1) */
            if (isdigit((unsigned char)name[nl - 1]) && strncmp(name, "nvme", 4)) continue;
            if (!strncmp(name, "nvme", 4) && strchr(name + 4, 'p')) continue;
            putpad(first ? TR("디스크", "Disks") : "", 9);
            printf("%s  %.1f GB\n", name, kb / 1048576.0);
            first = false;
        }
    }
}

/* ---- PCI ---- */

static const struct { uint16_t id; const char *name; } vendors[] = {
    { 0x8086, "Intel" }, { 0x1022, "AMD" }, { 0x1002, "AMD (Radeon)" }, { 0x10de, "NVIDIA" },
    { 0x10ec, "Realtek" }, { 0x14c3, "MediaTek" }, { 0x17cb, "Qualcomm" }, { 0x168c, "Qualcomm Atheros" },
    { 0x144d, "Samsung" }, { 0x15b7, "Western Digital" }, { 0x1e0f, "KIOXIA" }, { 0x1c5c, "SK hynix" },
    { 0xc0a9, "Micron" }, { 0x1987, "Phison" }, { 0x126f, "Silicon Motion" }, { 0x1b21, "ASMedia" },
    { 0x1b4b, "Marvell" }, { 0x1217, "O2 Micro" }, { 0x1af4, "virtio" }, { 0x1234, "QEMU" },
    { 0x1b36, "QEMU" }, { 0x15ad, "VMware" }, { 0x80ee, "VirtualBox" }, { 0x106b, "Apple" },
};

/* Chips named by model: the graphics of the laptops Ditto is aimed at
 * first, and the devices QEMU gives it. */
static const struct { uint16_t ven, dev; const char *name; } chips[] = {
    { 0x10de, 0x28a0, "GeForce RTX 4060 Laptop GPU (AD107)" },
    { 0x10de, 0x28e0, "GeForce RTX 4060 Laptop GPU (AD107)" },
    { 0x10de, 0x28a1, "GeForce RTX 4050 Laptop GPU (AD107)" },
    { 0x10de, 0x28e1, "GeForce RTX 4050 Laptop GPU (AD107)" },
    { 0x10de, 0x2820, "GeForce RTX 4070 Laptop GPU (AD106)" },
    { 0x10de, 0x2860, "GeForce RTX 4070 Laptop GPU (AD106)" },
    { 0x10de, 0x22be, "AD107 HDMI 소리" },
    { 0x1002, 0x15bf, "Radeon 780M / 760M (Phoenix)" },
    { 0x1002, 0x15c8, "Radeon 740M (Phoenix 2)" },
    { 0x1002, 0x1900, "Radeon 780M / 760M (Hawk Point)" },
    { 0x1002, 0x1901, "Radeon 740M (Hawk Point 2)" },
    { 0x1002, 0x1640, "Rembrandt/Phoenix HDMI 소리" },
    { 0x1022, 0x15e3, "HD Audio" },
    { 0x8086, 0x100e, "82540EM 기가비트 이더넷 (e1000)" },
    { 0x8086, 0x2922, "ICH9 AHCI SATA" },
    { 0x8086, 0x293e, "ICH9 HD Audio" },
    { 0x8086, 0x2415, "AC'97 소리" },
    { 0x8086, 0x2668, "ICH6 HD Audio" },
    { 0x8086, 0x1237, "440FX" }, { 0x8086, 0x7000, "PIIX3 ISA" }, { 0x8086, 0x7010, "PIIX3 IDE" },
    { 0x8086, 0x7113, "PIIX4 ACPI" }, { 0x8086, 0x29c0, "Q35" }, { 0x8086, 0x2918, "ICH9 LPC" },
    { 0x8086, 0x2930, "ICH9 SMBus" },
    { 0x1234, 0x1111, "표준 VGA (bochs)" },
    { 0x1b36, 0x0010, "NVMe" },
    { 0x1b36, 0x000d, "xHCI USB 3" },
    { 0x1af4, 0x1001, "블록 장치 (virtio-blk)" },
    { 0x1af4, 0x1000, "네트워크 (virtio-net)" },
    { 0x1af4, 0x1050, "GPU (virtio-gpu)" },
};

static const struct { uint16_t cls; const char *ko, *en; } classes[] = {
    { 0x0100, "SCSI 저장 장치", "SCSI storage" }, { 0x0101, "IDE 저장 장치", "IDE storage" },
    { 0x0106, "SATA 저장 장치", "SATA storage" }, { 0x0108, "NVMe SSD", "NVMe SSD" },
    { 0x0200, "유선 네트워크", "Ethernet" }, { 0x0280, "무선 네트워크", "wireless network" },
    { 0x0300, "그래픽 (VGA)", "graphics (VGA)" }, { 0x0302, "그래픽 (3D)", "graphics (3D)" },
    { 0x0380, "그래픽", "graphics" }, { 0x0401, "소리", "audio" }, { 0x0403, "소리 (HD Audio)", "audio (HD Audio)" },
    { 0x0480, "멀티미디어", "multimedia" }, { 0x0600, "호스트 브리지", "host bridge" },
    { 0x0601, "ISA 브리지", "ISA bridge" }, { 0x0604, "PCI 브리지", "PCI bridge" },
    { 0x0680, "브리지", "bridge" }, { 0x0805, "SD 카드 리더", "SD card reader" },
    { 0x0880, "시스템 장치", "system device" }, { 0x0c03, "USB", "USB" }, { 0x0c05, "SMBus", "SMBus" },
    { 0x0c80, "직렬 버스", "serial bus" }, { 0x0d11, "블루투스", "Bluetooth" },
    { 0x1080, "암호 처리기", "crypto processor" }, { 0x1101, "신호 처리기", "signal processing" },
    { 0x1200, "가속기 (NPU)", "accelerator (NPU)" }, { 0x0b40, "보조 프로세서", "coprocessor" },
};

static const char *class_name(unsigned cls)
{
    for (size_t i = 0; i < sizeof classes / sizeof classes[0]; i++)
        if (classes[i].cls == cls) return TR(classes[i].ko, classes[i].en);
    for (size_t i = 0; i < sizeof classes / sizeof classes[0]; i++)    /* the class alone */
        if (classes[i].cls >> 8 == cls >> 8) return TR(classes[i].ko, classes[i].en);
    return NULL;
}

static const char *vendor_name(unsigned v)
{
    for (size_t i = 0; i < sizeof vendors / sizeof vendors[0]; i++)
        if (vendors[i].id == v) return vendors[i].name;
    return NULL;
}

static const char *chip_name(unsigned v, unsigned d)
{
    for (size_t i = 0; i < sizeof chips / sizeof chips[0]; i++)
        if (chips[i].ven == v && chips[i].dev == d) return chips[i].name;
    return NULL;
}

static void show_pci(void)
{
    static char buf[16384];
    if (!slurp("/proc/ditto/pci", buf, sizeof buf)) {
        warne("/proc/ditto/pci");
        return;
    }
    printf(TR("PCI 장치\n", "PCI devices\n"));
    int gpus = 0, nodriver = 0;
    char gpu_names[4][160];
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        /* 00:02.0 8086:100e 0200 Ethernet       irq 11 e1000 */
        char addr[16], kind[64], drv[32];
        unsigned ven, dev, cls;
        int pos = 0;
        if (sscanf(line, "%15s %x:%x %x %n", addr, &ven, &dev, &cls, &pos) != 4) continue;
        const char *rest = line + pos;
        const char *irq = strstr(rest, " irq ");
        size_t kl = irq ? (size_t)(irq - rest) : strlen(rest);
        if (kl >= sizeof kind) kl = sizeof kind - 1;
        memcpy(kind, rest, kl);
        kind[kl] = 0;
        while (kl && kind[kl - 1] == ' ') kind[--kl] = 0;
        drv[0] = 0;
        if (irq) sscanf(irq, " irq %*u %31s", drv);
        bool has = drv[0] && strcmp(drv, "-");
        const char *vn = vendor_name(ven), *cn = chip_name(ven, dev);
        char who[128];
        snprintf(who, sizeof who, "%s%s%s", vn ? vn : "", vn && cn ? " " : "", cn ? cn : "");
        const char *kn = class_name(cls);
        if (kn) snprintf(kind, sizeof kind, "%s", kn);
        printf("  %s %04x:%04x  ", addr, ven, dev);
        putpad(kind, 17);
        putpad(who[0] ? who : "-", 42);
        bool bridge = (cls >> 8) == 0x06;         /* bridges work without one */
        printf(" %s\n", has ? drv : bridge ? TR("(필요 없음)", "(not needed)") : TR("드라이버 없음", "no driver"));
        if (!has && !bridge) nodriver++;
        if ((cls >> 8) == 0x03 && gpus < 4) {
            snprintf(gpu_names[gpus], sizeof gpu_names[gpus], "%s%s",
                     who[0] ? who : kind, has ? "" : TR(" (드라이버 없음)", " (no driver)"));
            gpus++;
        }
    }
    if (gpus) {
        putpad(TR("그래픽", "Graphics"), 9);
        for (int i = 0; i < gpus; i++) printf("%s%s", i ? ", " : "", gpu_names[i]);
        printf("\n");
    }
    if (nodriver)
        printf(TR("드라이버 없는 장치 %d개: Ditto가 아직 쓰지 못하지만 다른 장치에는 영향이 없습니다.\n",
                  "%d devices without a driver: Ditto does not use them yet; the rest is unaffected.\n"), nodriver);
}

static int hwinfo_main(int argc, char **argv)
{
    bool cpu = true, pci = true, rest = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p")) { cpu = false; rest = false; }
        else if (!strcmp(argv[i], "-c")) { pci = false; rest = false; }
        else {
            usage();
        }
    }
    if (cpu) show_cpu();
    if (rest) show_memory_screen_disks();
    if (pci) show_pci();
    return 0;
}

const struct command hw_commands[] = {
    { "hwinfo", hwinfo_main, "[-p | -c]",
      "이 컴퓨터의 부품을 보여 줍니다: CPU(이름, 코어, AVX 같은 기능), 메모리, 화면, 디스크,\n"
      "PCI 장치와 Ditto 드라이버가 있는지. 실제 PC에서 Ditto를 켜 볼 때 씁니다.\n"
      "  -p  PCI 장치만    -c  CPU만",
      "Show the machine's parts: CPU, memory, screen, disks, PCI devices and Ditto's drivers.\n"
      "  -p PCI only  -c CPU only" },
    { NULL, NULL, NULL, NULL, NULL },
};
