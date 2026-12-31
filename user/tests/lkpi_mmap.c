/*
 * lkpi_mmap: a Linux driver's device mapping seen from a process.
 *
 * /dev/lkpi-mmap (kernel/linux/test/lkpi_testdev.c) is a Linux-style
 * driver that maps QEMU's edu device's BAR 0 from its fault method,
 * uncached, as NVIDIA's driver maps a GPU's registers.  Through the
 * mapping the program reads edu's identification register and writes
 * and reads its liveness and factorial registers with 4-byte accesses
 * (edu answers no other size).  Then the driver takes the mapping away
 * (unmap_mapping_range) and refuses the fault (VM_FAULT_SIGBUS): the next
 * access is a SIGBUS (BUS_ADRERR, at the address touched), in a forked
 * child too, until the driver lets the pages back.
 *
 * Only make check-pci boots with the device (lkpi_testdev and -device
 * edu); elsewhere the test says so and passes.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define LKPI_MMAP_REVOKE 0x4d01
#define LKPI_MMAP_ALLOW  0x4d02
#define LKPI_MMAP_FAULTS 0x4d03

#define EDU_ID       0x00
#define EDU_LIVENESS 0x04
#define EDU_FACT     0x08
#define EDU_STATUS   0x20
#define  EDU_COMPUTING 0x01

static int fd = -1;

static uint32_t rd(volatile uint32_t *bar, unsigned off) { return bar[off / 4]; }
static void wr(volatile uint32_t *bar, unsigned off, uint32_t v) { bar[off / 4] = v; }

static sigjmp_buf jb;
static volatile sig_atomic_t got_sig, got_code;
static volatile void *got_addr;

static void bus_handler(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    got_sig = sig;
    got_code = si->si_code;
    got_addr = si->si_addr;
    siglongjmp(jb, 1);
}

/* Reads a register; true if that raised SIGBUS. */
static bool read_bus(volatile uint32_t *p)
{
    got_sig = 0;
    got_addr = NULL;
    if (!sigsetjmp(jb, 1)) {
        (void)*p;
        return false;
    }
    return got_sig == SIGBUS;
}

T(registers_through_the_mapping)
{
    volatile uint32_t *bar = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(bar != MAP_FAILED);
    if (bar == MAP_FAILED) return;
    long before = ioctl(fd, LKPI_MMAP_FAULTS);
    CHECK_EQ(rd(bar, EDU_ID) & 0xff, 0xed);                 /* 0xRRrr00ed: edu, version major.minor */
    CHECK_EQ(ioctl(fd, LKPI_MMAP_FAULTS), before + 1);      /* the first access faulted the page in */
    wr(bar, EDU_LIVENESS, 0x12345678);
    CHECK_EQ(rd(bar, EDU_LIVENESS), (uint32_t)~0x12345678u);
    wr(bar, EDU_LIVENESS, 0);
    CHECK_EQ(rd(bar, EDU_LIVENESS), 0xffffffffu);
    wr(bar, EDU_FACT, 5);
    for (int i = 0; i < 1000000 && (rd(bar, EDU_STATUS) & EDU_COMPUTING); i++) {}
    CHECK_EQ(rd(bar, EDU_FACT), 120);
    CHECK_EQ(ioctl(fd, LKPI_MMAP_FAULTS), before + 1);      /* one page, one fault */
    CHECK_EQ(munmap((void *)bar, 4096), 0);
}

T(revoked_mapping_gives_sigbus)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = bus_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL);
    volatile uint32_t *bar = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(bar != MAP_FAILED);
    if (bar == MAP_FAILED) return;
    CHECK(!read_bus(bar + EDU_LIVENESS / 4));
    CHECK_EQ(ioctl(fd, LKPI_MMAP_REVOKE), 0);
    long faults = ioctl(fd, LKPI_MMAP_FAULTS);
    CHECK(read_bus(bar + EDU_LIVENESS / 4));
    CHECK_EQ(got_code, BUS_ADRERR);
    CHECK(got_addr == (void *)(bar + EDU_LIVENESS / 4));
    CHECK(read_bus(bar));                                   /* and again: it stays away */
    CHECK_EQ(ioctl(fd, LKPI_MMAP_FAULTS), faults);
    /* a child of the process gets the same */
    pid_t pid = fork();
    if (pid == 0) _exit(read_bus(bar) && got_code == BUS_ADRERR ? 0 : 1);
    int st = 0;
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    /* let back: the page faults in again and works */
    CHECK_EQ(ioctl(fd, LKPI_MMAP_ALLOW), 0);
    CHECK(!read_bus(bar));
    CHECK_EQ(rd(bar, EDU_ID) & 0xff, 0xed);
    CHECK_EQ(ioctl(fd, LKPI_MMAP_FAULTS), faults + 1);
    /* without a handler the SIGBUS kills the process */
    CHECK_EQ(ioctl(fd, LKPI_MMAP_REVOKE), 0);
    pid = fork();
    if (pid == 0) {
        signal(SIGBUS, SIG_DFL);
        (void)rd(bar, EDU_ID);
        _exit(0);
    }
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGBUS);
    CHECK_EQ(ioctl(fd, LKPI_MMAP_ALLOW), 0);
    CHECK_EQ(munmap((void *)bar, 4096), 0);
    signal(SIGBUS, SIG_DFL);
}

T(mapping_larger_than_the_bar_is_refused)
{
    CHECK(mmap(NULL, 2u << 20, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EINVAL);
}

int main(void)
{
    fd = open("/dev/lkpi-mmap", O_RDWR);
    if (fd < 0) {
        printf("  skipped: no /dev/lkpi-mmap (make check-pci boots with it)\n");
        return 0;
    }
    static const struct t_case cases[] = {
        TCASE(registers_through_the_mapping),
        TCASE(revoked_mapping_gives_sigbus),
        TCASE(mapping_larger_than_the_bar_is_refused),
    };
    int failed = t_run("lkpi_mmap", cases, (int)(sizeof cases / sizeof cases[0]));
    close(fd);
    return failed;
}
