/*
 * graphics: /dev/fb0 (Linux fbdev), console modes, /dev/input/mice.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#define F_GET_SEALS 1034
#define F_SEAL_SEAL 0x0001
#define F_SEAL_SHRINK 0x0002
#define F_SEAL_GROW 0x0004
#define F_SEAL_WRITE 0x0008
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002
#endif

static int fb_open(struct fb_var_screeninfo *v, struct fb_fix_screeninfo *x)
{
    int fd = open("/dev/fb0", O_RDWR);
    CHECK(fd >= 0);
    CHECK_EQ(ioctl(fd, FBIOGET_VSCREENINFO, v), 0);
    CHECK_EQ(ioctl(fd, FBIOGET_FSCREENINFO, x), 0);
    return fd;
}

T(screen_info)
{
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    int fd = fb_open(&v, &x);
    CHECK(v.xres >= 640 && v.yres >= 480);
    CHECK_EQ(v.bits_per_pixel, 32);
    CHECK_EQ(x.line_length, v.xres * 4);
    CHECK(x.smem_len >= x.line_length * v.yres);
    CHECK_EQ(x.visual, FB_VISUAL_TRUECOLOR);
    CHECK_EQ(v.red.length, 8);
    CHECK(!strcmp(x.id, "ditto-fb"));
    /* Asking for the mode there is works; another is refused. */
    CHECK_EQ(ioctl(fd, FBIOPUT_VSCREENINFO, &v), 0);
    struct fb_var_screeninfo w = v;
    w.xres = 123;
    CHECK_ERR(ioctl(fd, FBIOPUT_VSCREENINFO, &w), EINVAL);
    CHECK_EQ(w.xres, v.xres);                   /* told what there is */
    close(fd);
}

T(mmap_draws_on_the_screen)
{
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    int fd = fb_open(&v, &x);
    uint32_t *px = mmap(NULL, x.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(px != MAP_FAILED);
    uint32_t stride = x.line_length / 4;
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t i = 0; i < 64; i++) px[(100 + y) * stride + 200 + i] = 0x00123456 + i;
    /* read() sees the same memory: it is the screen, not a copy. */
    uint32_t got[64];
    CHECK_EQ(pread(fd, got, sizeof got, (off_t)(105 * x.line_length + 200 * 4)), (ssize_t)sizeof got);
    for (int i = 0; i < 64; i++) CHECK_EQ(got[i], 0x00123456u + i);
    /* and write() lands in the mapping. */
    uint32_t w = 0x00ABCDEF;
    CHECK_EQ(pwrite(fd, &w, 4, (off_t)(110 * x.line_length + 210 * 4)), 4);
    CHECK_EQ(px[110 * stride + 210], 0x00ABCDEFu);
    /* A child after fork draws on the same screen. */
    pid_t c = fork();
    if (c == 0) {
        px[120 * stride + 220] = 0x00FEDCBA;
        _exit(0);
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK_EQ(px[120 * stride + 220], 0x00FEDCBAu);
    CHECK_EQ(munmap(px, x.smem_len), 0);
    /* Past the end there is nothing to map. */
    long pg = sysconf(_SC_PAGESIZE);
    uint8_t *far = mmap(NULL, pg, PROT_READ, MAP_SHARED, fd, (off_t)((x.smem_len + 2 * pg) & ~(pg - 1)));
    CHECK(far != MAP_FAILED);
    pid_t c2 = fork();
    if (c2 == 0) {
        volatile uint8_t b = far[0];            /* faults: SIGSEGV */
        (void)b;
        _exit(0);
    }
    CHECK_EQ(waitpid(c2, &st, 0), c2);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
    munmap(far, pg);
    close(fd);
}

T(read_only_file_maps_read_only)
{
    int fd = open("/dev/fb0", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED);
    CHECK_EQ(errno, EACCES);
    void *p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED);
    CHECK_ERR(mprotect(p, 4096, PROT_READ | PROT_WRITE), EACCES);
    munmap(p, 4096);
    close(fd);
}

T(console_mode_comes_back)
{
    int tty = open("/dev/tty1", O_RDWR | O_NOCTTY);
    CHECK(tty >= 0);
    int m = -1;
    CHECK_EQ(ioctl(tty, KDGETMODE, &m), 0);
    CHECK_EQ(m, KD_TEXT);
    char kb = 0;
    CHECK_EQ(ioctl(tty, KDGKBTYPE, &kb), 0);
    CHECK_EQ(kb, KB_101);
    /* A program takes the screen and dies without giving it back. */
    pid_t c = fork();
    if (c == 0) {
        int fd = open("/dev/fb0", O_RDWR);
        ioctl(tty, KDSETMODE, KD_GRAPHICS);
        int mm = -1, km = -1;
        ioctl(tty, KDGETMODE, &mm);
        ioctl(tty, KDSKBMODE, K_MEDIUMRAW);
        ioctl(tty, KDGKBMODE, &km);
        _exit(mm == KD_GRAPHICS && km == K_MEDIUMRAW && fd >= 0 ? 7 : 1);
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 7);
    CHECK_EQ(ioctl(tty, KDGETMODE, &m), 0);
    CHECK_EQ(m, KD_TEXT);                       /* the last fb0 closed */
    CHECK_EQ(ioctl(tty, KDGKBMODE, &m), 0);
    CHECK_EQ(m, K_UNICODE);                     /* and the keyboard types text again */
    CHECK_ERR(ioctl(tty, KDSKBMODE, K_RAW), EINVAL);
    CHECK_ERR(ioctl(tty, KDSETMODE, 5), EINVAL);
    /* A pseudo-terminal has no console mode. */
    int ptm = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(ptm >= 0);
    CHECK_ERR(ioctl(ptm, KDGETMODE, &m), ENOTTY);
    close(ptm);
    close(tty);
}

T(mouse_speaks_ps2)
{
    int fd = open("/dev/input/mice", O_RDWR | O_NONBLOCK);
    CHECK(fd >= 0);
    uint8_t b[16];
    CHECK_ERR(read(fd, b, sizeof b), EAGAIN);
    struct pollfd p = { fd, POLLIN, 0 };
    CHECK_EQ(poll(&p, 1, 0), 0);
    /* The IntelliMouse knock, then "who are you": a wheel mouse (id 3). */
    static const uint8_t knock[] = { 0xF3, 200, 0xF3, 100, 0xF3, 80, 0xF2 };
    CHECK_EQ(write(fd, knock, sizeof knock), (ssize_t)sizeof knock);
    CHECK_EQ(poll(&p, 1, 0), 1);
    ssize_t n = read(fd, b, sizeof b);
    CHECK_EQ(n, 8);
    for (int i = 0; i < 7; i++) CHECK_EQ(b[i], 0xFA);
    CHECK_EQ(b[7], 3);
    /* Reset goes back to plain PS/2. */
    uint8_t r = 0xFF, id = 0xF2;
    write(fd, &r, 1);
    write(fd, &id, 1);
    n = read(fd, b, sizeof b);
    CHECK_EQ(n, 5);
    CHECK_EQ(b[1], 0xAA);
    CHECK_EQ(b[4], 0);
    close(fd);
}

/* ---- shared memory: how windows hand their pictures to the server ---- */

static void send_fd(int sock, int fd)
{
    char c = 'f';
    struct iovec iov = { &c, 1 };
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf,
                        .msg_controllen = sizeof u.buf };
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof fd);
    CHECK_EQ(sendmsg(sock, &m, 0), 1);
}

static int recv_fd(int sock)
{
    char c;
    struct iovec iov = { &c, 1 };
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf,
                        .msg_controllen = sizeof u.buf };
    if (recvmsg(sock, &m, 0) != 1) return -1;
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    if (!h || h->cmsg_type != SCM_RIGHTS) return -1;
    int fd;
    memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

/* Seals, as Firefox and Wayland programs use them to share memory they
 * can trust: once sealed, a memfd's size or contents cannot change. */
T(memfd_seals)
{
    int plain = memfd_create("봉인 없음", 0);
    CHECK(plain >= 0);
    CHECK_EQ(fcntl(plain, F_GET_SEALS), F_SEAL_SEAL);       /* no MFD_ALLOW_SEALING */
    CHECK_EQ(fcntl(plain, F_ADD_SEALS, F_SEAL_GROW), -1);
    CHECK_EQ(errno, EPERM);
    close(plain);
    int tmp = open("/tmp", O_RDWR | O_TMPFILE, 0600);
    if (tmp >= 0) {
        CHECK_EQ(fcntl(tmp, F_GET_SEALS), -1);              /* not a memfd */
        CHECK_EQ(errno, EINVAL);
        close(tmp);
    }

    int fd = memfd_create("봉인", MFD_ALLOW_SEALING);
    CHECK(fd >= 0);
    CHECK_EQ(fcntl(fd, F_GET_SEALS), 0);
    CHECK_EQ(ftruncate(fd, 8192), 0);
    CHECK_EQ(fcntl(fd, F_ADD_SEALS, 0x100), -1);            /* no such seal */
    CHECK_EQ(errno, EINVAL);
    CHECK_EQ(fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW), 0);
    CHECK_EQ(fcntl(fd, F_GET_SEALS), F_SEAL_SHRINK | F_SEAL_GROW);
    CHECK_EQ(ftruncate(fd, 4096), -1);
    CHECK_EQ(errno, EPERM);
    CHECK_EQ(ftruncate(fd, 16384), -1);
    CHECK_EQ(errno, EPERM);
    CHECK_EQ(pwrite(fd, "ab", 2, 8191), -1);                /* past the end: grows */
    CHECK_EQ(errno, EPERM);
    CHECK_EQ(pwrite(fd, "ab", 2, 100), 2);                  /* inside: fine */

    CHECK_EQ(fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SEAL), 0);
    CHECK_EQ(pwrite(fd, "cd", 2, 100), -1);
    CHECK_EQ(errno, EPERM);
    CHECK(mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED);
    CHECK_EQ(errno, EPERM);
    char *r = mmap(NULL, 8192, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(r != MAP_FAILED);
    CHECK(r[100] == 'a' && r[101] == 'b');
    CHECK_EQ(mprotect(r, 8192, PROT_READ | PROT_WRITE), -1);
    CHECK_EQ(errno, EPERM);
    char *p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    CHECK(p != MAP_FAILED);                                 /* a private copy may change */
    p[100] = 'z';
    CHECK(r[100] == 'a');
    CHECK_EQ(fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK), -1);    /* F_SEAL_SEAL: no more */
    CHECK_EQ(errno, EPERM);
    munmap(p, 8192);
    munmap(r, 8192);
    close(fd);
}

T(memfd_shared_between_processes)
{
    int fd = memfd_create("창 버퍼", MFD_CLOEXEC);
    CHECK(fd >= 0);
    CHECK_EQ(fcntl(fd, F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);
    char link[128] = {0}, path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    CHECK(readlink(path, link, sizeof link - 1) > 0);
    CHECK(!strcmp(link, "/memfd:창 버퍼 (deleted)"));
    size_t len = 3 * 4096 + 100;
    CHECK_EQ(ftruncate(fd, (off_t)len), 0);
    struct stat st;
    CHECK_EQ(fstat(fd, &st), 0);
    CHECK_EQ(st.st_size, (off_t)len);
    char *a = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(a != MAP_FAILED);
    strcpy(a + 5000, "안녕");
    /* The file sees what the mapping wrote, and the other way round. */
    char got[8] = {0};
    CHECK_EQ(pread(fd, got, 6, 5000), 6);
    CHECK(!strcmp(got, "안녕"));
    CHECK_EQ(pwrite(fd, "XY", 2, 9000), 2);
    CHECK(a[9000] == 'X' && a[9001] == 'Y');

    /* Another process gets the file over a socket, maps it, draws. */
    int sv[2];
    CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    pid_t c = fork();
    if (c == 0) {
        close(sv[0]);
        int f2 = recv_fd(sv[1]);
        if (f2 < 0) _exit(1);
        uint8_t *b = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, f2, 0);
        if (b == MAP_FAILED) _exit(2);
        if (strcmp((char *)b + 5000, "안녕")) _exit(3);
        memset(b + 8192, 0x5A, 4096 + 100);
        char done = 'd';
        write(sv[1], &done, 1);
        _exit(0);
    }
    close(sv[1]);
    send_fd(sv[0], fd);
    char done;
    CHECK_EQ(read(sv[0], &done, 1), 1);
    int ws;
    CHECK_EQ(waitpid(c, &ws, 0), c);
    CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0);
    CHECK_EQ((uint8_t)a[8192], 0x5A);
    CHECK_EQ((uint8_t)a[len - 1], 0x5A);
    close(sv[0]);

    /* Past the file's last page there is nothing (the end is rounded up). */
    char *far = mmap(NULL, 4096 * 6, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(far != MAP_FAILED);
    pid_t c2 = fork();
    if (c2 == 0) { volatile char x = far[4096 * 5]; (void)x; _exit(0); }
    CHECK_EQ(waitpid(c2, &ws, 0), c2);
    CHECK(WIFSIGNALED(ws));
    munmap(far, 4096 * 6);

    /* Shrinking the file under the mapping keeps the mapped pages alive. */
    CHECK_EQ(ftruncate(fd, 0), 0);
    CHECK_EQ((uint8_t)a[8192], 0x5A);
    CHECK_EQ(munmap(a, len), 0);
    close(fd);
    CHECK_ERR(memfd_create("x", 0x100), EINVAL);
}

T(shared_file_mapping_writes_the_file)
{
    int fd = open("/tmp/shared-map", O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(ftruncate(fd, 4096), 0);
    char *a = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(a != MAP_FAILED);
    memcpy(a, "written through memory", 22);
    close(fd);
    fd = open("/tmp/shared-map", O_RDONLY);
    char got[32] = {0};
    CHECK_EQ(read(fd, got, 22), 22);
    CHECK(!strcmp(got, "written through memory"));
    close(fd);
    munmap(a, 4096);
    unlink("/tmp/shared-map");
}

T_MAIN("graphics",
    TCASE(screen_info),
    TCASE(mmap_draws_on_the_screen),
    TCASE(read_only_file_maps_read_only),
    TCASE(console_mode_comes_back),
    TCASE(mouse_speaks_ps2),
    TCASE(memfd_seals),
    TCASE(memfd_shared_between_processes),
    TCASE(shared_file_mapping_writes_the_file))
