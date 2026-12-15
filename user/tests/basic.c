/*
 * basic: identity, time, memory and system information system calls.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <stdint.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>

T(ids)
{
    pid_t pid = getpid();
    CHECK(pid > 1);
    CHECK_EQ(getppid(), 1);                 /* utest is PID 1 */
    CHECK_EQ(getpgrp(), pid);               /* utest made us a group leader */
    CHECK_EQ(getuid(), 0);
    CHECK_EQ(geteuid(), 0);
    CHECK_EQ(getgid(), 0);
}

T(uname)
{
    struct utsname u;
    CHECK_EQ(uname(&u), 0);
    CHECK_EQ(strcmp(u.sysname, "Ditto"), 0);
    CHECK_EQ(strcmp(u.machine, "x86_64"), 0);
    CHECK(strstr(u.version, "Sejun Cheon") != NULL);
}

T(write_stdout)
{
    static const char msg[] = "    (stdout works)\n";
    CHECK_EQ(write(1, msg, sizeof msg - 1), (long)sizeof msg - 1);
    CHECK_ERR(write(99, msg, 1), EBADF);
    CHECK_ERR(write(1, (void *)16, 4), EFAULT);
}

T(clocks)
{
    struct timespec a, b, res;
    CHECK_EQ(clock_gettime(CLOCK_MONOTONIC, &a), 0);
    CHECK_EQ(clock_getres(CLOCK_MONOTONIC, &res), 0);
    CHECK(res.tv_sec == 0 && res.tv_nsec > 0);
    struct timespec d = { 0, 50 * 1000 * 1000 };       /* 50 ms */
    CHECK_EQ(nanosleep(&d, NULL), 0);
    CHECK_EQ(clock_gettime(CLOCK_MONOTONIC, &b), 0);
    long long ns = (b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec);
    CHECK(ns >= 50 * 1000 * 1000);
    CHECK(ns < 500 * 1000 * 1000);

    struct timespec rt;
    CHECK_EQ(clock_gettime(CLOCK_REALTIME, &rt), 0);
    CHECK(rt.tv_sec > 1700000000);                       /* after 2023 */
    CHECK(time(NULL) >= rt.tv_sec);
    CHECK_ERR(clock_gettime(12345, &rt), EINVAL);
}

T(brk_and_malloc)
{
    /* musl's sbrk() only answers sbrk(0), so talk to brk directly. */
    uintptr_t cur = syscall(SYS_brk, 0);
    CHECK(cur > 0 && (cur & 4095) == 0);
    CHECK_EQ(syscall(SYS_brk, cur + 8192), (long)(cur + 8192));
    memset((void *)cur, 0xAB, 8192);
    CHECK_EQ(syscall(SYS_brk, cur), (long)cur);
    CHECK_EQ(syscall(SYS_brk, cur + 4096), (long)(cur + 4096));
    CHECK_EQ(*(unsigned char *)cur, 0);              /* shrinking dropped the pages */
    CHECK_EQ(syscall(SYS_brk, cur), (long)cur);
    CHECK_EQ(syscall(SYS_brk, 1), (long)cur);        /* a bad request leaves it */

    /* malloc in musl uses brk and mmap; exercise both sizes. */
    char *small = malloc(100), *big = malloc(4 << 20);
    CHECK(small && big);
    memset(small, 1, 100);
    memset(big, 2, 4 << 20);
    CHECK(big[(4 << 20) - 1] == 2);
    free(small);
    free(big);
}

T(mmap_anon)
{
    size_t len = 64 * 4096;
    unsigned char *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED) return;
    CHECK(((uintptr_t)p & 4095) == 0);
    for (size_t i = 0; i < len; i += 4096) CHECK_EQ(p[i], 0);   /* zero-filled */
    memset(p, 0x5A, len);
    CHECK_EQ(p[len - 1], 0x5A);

    /* Unmap a hole in the middle and map it again. */
    CHECK_EQ(munmap(p + 8 * 4096, 4 * 4096), 0);
    void *q = mmap(p + 8 * 4096, 4 * 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    CHECK(q == p + 8 * 4096);
    CHECK_EQ(p[8 * 4096], 0);
    CHECK_EQ(p[7 * 4096], 0x5A);
    CHECK_EQ(munmap(p, len), 0);

    CHECK(mmap(NULL, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED);
    CHECK_EQ(errno, EINVAL);
}

T(mremap_grows)
{
    char *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    strcpy(p, "덱");
    char *q = mremap(p, 4096, 16 * 4096, MREMAP_MAYMOVE);
    CHECK(q != MAP_FAILED);
    if (q == MAP_FAILED) return;
    CHECK_EQ(strcmp(q, "덱"), 0);
    q[16 * 4096 - 1] = 7;
    CHECK_EQ(munmap(q, 16 * 4096), 0);
}

T(rlimits_and_info)
{
    struct rlimit rl;
    CHECK_EQ(getrlimit(RLIMIT_STACK, &rl), 0);
    CHECK(rl.rlim_cur >= 1 << 20);
    CHECK_EQ(getrlimit(RLIMIT_NOFILE, &rl), 0);
    CHECK(rl.rlim_cur >= 64);

    struct sysinfo si;
    CHECK_EQ(sysinfo(&si), 0);
    CHECK(si.totalram > 0 && si.freeram > 0 && si.freeram <= si.totalram);
    CHECK(si.procs >= 2);

    unsigned char buf[32] = { 0 }, zero[32] = { 0 };
    CHECK_EQ(getrandom(buf, sizeof buf, 0), (long)sizeof buf);
    CHECK(memcmp(buf, zero, sizeof buf) != 0);
}

T(cwd_and_env)
{
    char buf[256];
    CHECK(getcwd(buf, sizeof buf) != NULL);
    CHECK_EQ(strcmp(buf, "/"), 0);
    CHECK(getenv("PATH") != NULL);
    CHECK_EQ(strcmp(getenv("HOME"), "/"), 0);
}

T_MAIN("basic",
       TCASE(ids), TCASE(uname), TCASE(write_stdout), TCASE(clocks),
       TCASE(brk_and_malloc), TCASE(mmap_anon), TCASE(mremap_grows),
       TCASE(rlimits_and_info), TCASE(cwd_and_env))
