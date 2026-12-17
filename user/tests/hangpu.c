/*
 * hangpu: hanlang's GPU programs run in Ditto, on the processor.
 *
 * Ditto has no Vulkan driver yet, so hanlang's GPU part
 * (ports/hanlang/gpu-cpu.c) runs the compiled SPIR-V shaders on the CPU,
 * one thread per processor.  This draws hanlang's ray tracer
 * (examples/GPU/광선추적.han, built into /bin/hanray) and checks that the
 * picture is the one the build machine draws, bit for bit.  The GPU
 * answers themselves are checked by the hanlang test against hanlang's
 * expected output (tests/t_gpu*.han).
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* The whole file, NUL-terminated, in a buffer the caller frees. */
static char *slurp(const char *path)
{
    int fd = open(path, O_RDONLY);
    size_t cap = 4096, len = 0;
    char *b = malloc(cap);
    if (fd >= 0) {
        ssize_t n;
        while ((n = read(fd, b + len, cap - len - 1)) > 0) {
            len += n;
            if (cap - len < 2) b = realloc(b, cap *= 2);
        }
        close(fd);
    }
    b[len] = 0;
    return b;
}

/* An FNV-1a hash of a file from byte `from` on (0 when it cannot be
 * read), and the file's size. */
static uint64_t file_hash(const char *path, long from, long *size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    uint64_t h = 1469598103934665603ULL;
    unsigned char b[4096];
    ssize_t n;
    *size = 0;
    while ((n = read(fd, b, sizeof b)) > 0) {
        for (ssize_t i = 0; i < n; i++)
            if (*size + i >= from) h = (h ^ b[i]) * 1099511628211ULL;
        *size += n;
    }
    close(fd);
    return h;
}

/* The pictures the build machine draws, 150x84, from row 40 down (the
 * rows above hold the timing text). */
#define RT_HASH_64 0xd37ae5115eeba8e5ULL
#define RT_HASH_32 0xf02f52c19cecf1d3ULL

/* hanlang's GPU ray tracer (examples/GPU/광선추적.han), whose shader runs
 * on the CPU here, draws the same picture as on the build machine, with
 * one thread or many, in 64- and 32-bit floats.  HAN_SCREENSHOT makes the
 * window part save the first frame instead of opening a window. */
T(the_gpu_ray_tracer_draws_the_expected_picture)
{
    if (access("/bin/hanray", X_OK)) {
        printf("    (no /bin/hanray: skipped)\n");
        return;
    }
    mkdir("/tmp/hangpu", 0755);
    static const struct { const char *bits, *threads; uint64_t hash; } runs[] = {
        { "64", "HAN_GPU_THREADS=1", RT_HASH_64 },
        { "64", "HAN_GPU_THREADS=4", RT_HASH_64 },
        { "32", "HAN_GPU_THREADS=3", RT_HASH_32 },
    };
    for (size_t i = 0; i < sizeof runs / sizeof runs[0]; i++) {
        char *const e[] = { "PATH=/bin:/sbin", "HAN_SCREENSHOT=/tmp/hangpu/rt.ppm", (char *)runs[i].threads, NULL };
        unlink("/tmp/hangpu/rt.ppm");
        pid_t c = fork();
        if (c == 0) {
            int fd = open("/tmp/hangpu/rt.out", O_WRONLY | O_CREAT | O_TRUNC, 0644);
            dup2(fd, 1);
            dup2(fd, 2);
            execve("/bin/hanray", (char *[]){ "hanray", (char *)runs[i].bits, "150", "84", NULL }, e);
            _exit(127);
        }
        int st;
        CHECK_EQ(waitpid(c, &st, 0), c);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        char *out = slurp("/tmp/hangpu/rt.out");
        CHECK(strcmp(out, "프레임 1개\n") == 0);
        free(out);
        long size = 0;
        uint64_t h = file_hash("/tmp/hangpu/rt.ppm", 14 + 40 * 150 * 3, &size);
        CHECK_EQ(size, 14L + 150 * 84 * 3);
        CHECK_EQ(h, runs[i].hash);
    }
}

T_MAIN("hangpu",
       TCASE(the_gpu_ray_tracer_draws_the_expected_picture))
