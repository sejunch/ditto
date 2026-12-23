/*
 * nettest: boot Ditto on a real (emulated) network card and use it.
 *
 *   nettest KERNEL INITRD   (QEMU and QEMU_FLAGS from the environment)
 *
 * QEMU gives Ditto a virtio-net card on its user-mode network ("slirp"):
 * the guest is 10.0.2.15, the host is reachable as 10.0.2.2, slirp's DNS
 * is 10.0.2.3, and a host port is forwarded to the guest's port 8080.  At
 * boot /etc/rc runs dhcp on the card, so by the time the shell prompt
 * shows, the network should already be up.  Then:
 *
 *   - the address, the default route and resolv.conf came from DHCP
 *   - ping reaches the gateway
 *   - fetch downloads a megabyte from an HTTP server on the host, intact
 *   - nc sends a line to a TCP server on the host and reads its answer
 *   - httpd in Ditto serves a file that the host downloads through the
 *     forwarded port, and netstat shows it listening
 *   - a UDP datagram goes from Ditto to the host
 *
 * The card is NET_CARD from the environment, a QEMU device name:
 * virtio-net-pci (the default), or e1000, e1000-82545em, e1000e (Intel
 * PRO/1000 cards, drivers/e1000.c).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static struct buf big;
static const char SMALL[] = "안녕, Ditto! 호스트에서 왔습니다\n";

/* a socket bound to 127.0.0.1 on a free port */
static int bound(int type, int *port)
{
    int fd = socket(AF_INET, type | SOCK_CLOEXEC, 0);
    if (fd < 0) die_errno("socket");
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) die_errno("bind");
    socklen_t al = sizeof a;
    getsockname(fd, (struct sockaddr *)&a, &al);
    *port = ntohs(a.sin_port);
    return fd;
}

static int free_port(void)
{
    int port, fd = bound(SOCK_STREAM, &port);
    close(fd);
    return port;
}

static void send_all(int fd, const void *p, size_t n)
{
    const char *b = p;
    while (n) {
        ssize_t w = send(fd, b, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return;
        }
        b += w, n -= w;
    }
}

/* ---- the host's HTTP server: HTTP/1.1, the connection kept open ---- */

static void reply_head(int fd, int code, const char *reason, const char *extra)
{
    char date[64];
    time_t t = time(NULL);
    strftime(date, sizeof date, "%a, %d %b %Y %H:%M:%S GMT", gmtime(&t));
    char *h = xasprintf("HTTP/1.1 %d %s\r\nServer: ditto-test\r\nDate: %s\r\n%s\r\n", code, reason, date, extra);
    send_all(fd, h, strlen(h));
    free(h);
}

static void *http_conn(void *arg)
{
    int fd = (int)(intptr_t)arg;
    struct buf in = {0};
    for (;;) {
        char *end;
        buf_reserve(&in, 0);
        while (!(end = strstr((char *)in.data, "\r\n\r\n"))) {
            char tmp[4096];
            ssize_t n = recv(fd, tmp, sizeof tmp, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) goto out;
            buf_add(&in, tmp, n);
        }
        size_t used = end + 4 - (char *)in.data;
        char method[16] = "", path[2048] = "", version[16] = "";
        sscanf((char *)in.data, "%15s %2047s %15s", method, path, version);
        bool close_after = strcasestr((char *)in.data, "\r\nConnection: close") != NULL || strcmp(version, "HTTP/1.1");
        memmove(in.data, in.data + used, in.len - used);
        in.len -= used;
        in.data[in.len] = 0;
        const uint8_t *body = NULL;
        size_t len = 0;
        bool chunked = false;
        if (!strcmp(path, "/big.txt")) {
            body = big.data, len = big.len;
        } else if (!strcmp(path, "/small.txt")) {
            body = (const uint8_t *)SMALL, len = strlen(SMALL);
        } else if (!strcmp(path, "/chunked.txt")) {
            body = big.data, len = 100000, chunked = true;
        } else if (!strcmp(path, "/moved")) {
            reply_head(fd, 302, "Found", "Location: /small.txt\r\nContent-Length: 0\r\n");
            if (close_after) goto out;
            continue;
        } else {
            static const char page[] = "<!DOCTYPE HTML>\n<html><body><h1>Error response</h1>"
                                       "<p>Error code: 404</p><p>Message: Not Found.</p></body></html>\n";
            char *extra = xasprintf("Connection: close\r\nContent-Type: text/html;charset=utf-8\r\n"
                                    "Content-Length: %zu\r\n", strlen(page));
            reply_head(fd, 404, "Not Found", extra);
            free(extra);
            if (strcmp(method, "HEAD")) send_all(fd, page, strlen(page));
            goto out;
        }
        if (chunked) {
            reply_head(fd, 200, "OK", "Content-Type: text/plain; charset=utf-8\r\nTransfer-Encoding: chunked\r\n");
            for (size_t i = 0; i < len; i += 7777) {
                size_t n = len - i < 7777 ? len - i : 7777;
                char *h = xasprintf("%zx\r\n", n);
                send_all(fd, h, strlen(h));
                send_all(fd, body + i, n);
                send_all(fd, "\r\n", 2);
                free(h);
            }
            send_all(fd, "0\r\n\r\n", 5);
        } else {
            char *extra = xasprintf("Content-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\n", len);
            reply_head(fd, 200, "OK", extra);
            free(extra);
            send_all(fd, body, len);
        }
        if (close_after) break;
    }
out:
    buf_free(&in);
    shutdown(fd, SHUT_WR);
    close(fd);
    return NULL;
}

static void *http_loop(void *arg)
{
    int srv = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            return NULL;
        }
        pthread_t t;
        if (pthread_create(&t, NULL, http_conn, (void *)(intptr_t)fd)) close(fd);
        else pthread_detach(t);
    }
}

/* A line server: answers each line with its upper-case form. */
static void *echo_loop(void *arg)
{
    int srv = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            return NULL;
        }
        struct buf line = {0};
        char c;
        for (;;) {
            ssize_t n = recv(fd, &c, 1, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0 || c == '\n') {
                if (line.len || (n > 0 && c == '\n')) {
                    struct buf out = {0};
                    buf_adds(&out, "HOST SAYS ");
                    for (size_t i = 0; i < line.len; i++)
                        buf_addc(&out, line.data[i] >= 'a' && line.data[i] <= 'z' ? line.data[i] - 32 : line.data[i]);
                    if (n > 0) buf_addc(&out, '\n');
                    send_all(fd, out.data, out.len);
                    buf_free(&out);
                }
                line.len = 0;
                if (n <= 0) break;
                continue;
            }
            buf_addc(&line, c);
        }
        buf_free(&line);
        close(fd);
    }
}

static void start_thread(void *(*fn)(void *), int fd)
{
    pthread_t t;
    if (pthread_create(&t, NULL, fn, (void *)(intptr_t)fd)) die("pthread_create failed");
    pthread_detach(t);
}

int main(int argc, char **argv)
{
    tool_name = "nettest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: nettest KERNEL INITRD");
    const char *kernel = argv[1], *initrd = argv[2];
    const char *card = env_or("NET_CARD", "virtio-net-pci");
    char *log_path;
    {
        const char *s = strrchr(kernel, '/');
        log_path = s ? xasprintf("%.*s/nettest-%s.log", (int)(s - kernel), kernel, card) : xasprintf("nettest-%s.log", card);
    }
    check_prefix = "net";

    /* A megabyte of numbered lines: easy to check from the Ditto shell. */
    for (int i = 0; i < 28000; i++) buf_printf(&big, "line %07d of the Ditto network test\n", i);

    int http_port, echo_port, udp_port;
    int hs = bound(SOCK_STREAM, &http_port);
    if (listen(hs, 16)) die_errno("listen");
    start_thread(http_loop, hs);
    int es = bound(SOCK_STREAM, &echo_port);
    if (listen(es, 4)) die_errno("listen");
    start_thread(echo_loop, es);
    int udp = bound(SOCK_DGRAM, &udp_port);
    struct timeval tv20 = {20, 0};
    setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, &tv20, sizeof tv20);
    int fwd_port = free_port();

    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_split(&a, getenv("QEMU_FLAGS") ? getenv("QEMU_FLAGS") : "-m 512M -no-reboot");
    const char *rest[] = {"-kernel", kernel, "-initrd", initrd, "-append", "console=ttyS0", "-display", "none",
                          "-serial", "stdio", "-monitor", "none", "-netdev"};
    for (size_t i = 0; i < sizeof rest / sizeof rest[0]; i++) argv_add(&a, rest[i]);
    argv_addf(&a, "user,id=n0,hostfwd=tcp:127.0.0.1:%d-:8080", fwd_port);
    argv_add(&a, "-device");
    argv_addf(&a, "%s,netdev=n0", card);
    FILE *log = fopen(log_path, "wb");
    if (!log) die_errno("%s", log_path);
    struct vm vm;
    vm_spawn(&vm, argv_get(&a));
    vm.log = log;

    printf("net: %s 카드를 단 Ditto로 부팅해서 네트워크를 써 봅니다\n", card);
    vm_check("prompt", vm_prompt(&vm, 120), NULL);

    /* DHCP ran from /etc/rc */
    vm_ask(&vm, "card_found", "ifconfig -l | grep -c eth0", "1", 30);
    vm_ask(&vm, "dhcp_address", "ifconfig eth0 | grep -o 'IPv4 [0-9.]*'", "IPv4 10\\.0\\.2\\.15", 30);
    vm_ask(&vm, "dhcp_netmask", "ifconfig eth0 | grep -o '마스크 [0-9.]*'", "마스크 255\\.255\\.255\\.0", 30);
    vm_ask(&vm, "mac_address", "ifconfig eth0 | grep -c 'MAC 52:54:00'", "1", 30);
    vm_ask(&vm, "default_route", "route | grep -c '기본 *10.0.2.2 '", "1", 30);
    vm_ask(&vm, "resolv_conf", "grep -c 'nameserver 10.0.2.3' /etc/resolv.conf", "1", 30);
    /* Asking again with an address already set (a renewal): the broadcast
       must leave with a checksum that matches the source address it carries. */
    vm_ask(&vm, "dhcp_again", "dhcp -q -t 8 eth0 && echo again-ok", "again-ok", 40);

    /* ICMP */
    vm_ask(&vm, "ping_gateway", "ping -c 3 -i 0.2 10.0.2.2 | grep -o '3개 받음'", "3개 받음", 30);

    /* HTTP from the host */
    char small_stripped[256];
    snprintf(small_stripped, sizeof small_stripped, "%s", SMALL);
    rstrip(small_stripped);
    char *small_re = ere_escape(small_stripped), *c;
    c = xasprintf("fetch http://10.0.2.2:%d/small.txt", http_port);
    vm_ask(&vm, "fetch_small", c, small_re, 30);
    c = xasprintf("fetch -q -o /tmp/big.txt http://10.0.2.2:%d/big.txt", http_port);
    vm_cmd(&vm, c, 120);
    char *size = xasprintf("%zu", big.len);
    vm_ask(&vm, "fetch_big_size", "wc -c < /tmp/big.txt", size, 30);
    vm_ask(&vm, "fetch_big_last", "tail -1 /tmp/big.txt", "line 0027999 of the Ditto network test", 30);
    vm_ask(&vm, "fetch_big_lines", "grep -c 'of the Ditto' /tmp/big.txt", "28000", 30);
    c = xasprintf("fetch -q -o /tmp/ch.txt http://10.0.2.2:%d/chunked.txt", http_port);
    vm_cmd(&vm, c, 60);
    vm_ask(&vm, "fetch_chunked", "wc -c < /tmp/ch.txt", "100000", 30);
    c = xasprintf("fetch -q http://10.0.2.2:%d/moved", http_port);
    vm_ask(&vm, "fetch_redirect", c, small_re, 30);
    c = xasprintf("fetch -q http://10.0.2.2:%d/nothing 2>&1 | grep -c 404", http_port);
    vm_ask(&vm, "fetch_404", c, "1", 30);

    /* TCP both ways with nc */
    c = xasprintf("echo hello ditto | nc -w 3 10.0.2.2 %d", echo_port);
    vm_ask(&vm, "nc_to_host", c, "HOST SAYS HELLO DITTO", 30);
    vm_ask(&vm, "nc_refused", "nc 10.0.2.2 1 2>&1 | grep -c '거부'", "1", 30);

    /* UDP to the host */
    c = xasprintf("echo udp from ditto | nc -u -w 1 10.0.2.2 %d", udp_port);
    vm_cmd(&vm, c, 30);
    char data[2048];
    ssize_t n = recv(udp, data, sizeof data, 0);
    if (n < 0) n = 0;
    char *r = py_repr_bytes(data, n);
    vm_check("udp_to_host", n == 15 && !memcmp(data, "udp from ditto\n", 15), r);

    /* Ditto as a server: httpd behind the forwarded port */
    vm_cmd(&vm, "mkdir -p /srv/docs && echo 'served by Ditto' > /srv/index.html && echo a > /srv/docs/a.txt", 30);
    vm_cmd(&vm, "httpd -p 8080 /srv 2>/tmp/httpd.log &", 30);
    sleep_s(1);
    vm_ask(&vm, "netstat_listen", "netstat -tl | grep -c ':8080 .*LISTEN'", "1", 30);
    struct buf body = {0};
    bool got = false;
    for (int i = 0; i < 10 && !got; i++) {
        body.len = 0;
        int st = http_get(fwd_port, "/", 10, &body);
        if (st == 200) got = true;
        else sleep_s(1);
    }
    r = got ? py_repr_bytes(body.data, body.len) : xstrdup("no answer");
    vm_check("httpd_from_host", got && body.len == 16 && !memcmp(body.data, "served by Ditto\n", 16), r);
    body.len = 0;
    int st = http_get(fwd_port, "/docs/", 10, &body);
    r = py_repr_bytes(body.data, body.len < 200 ? body.len : 200);
    vm_check("httpd_dir_listing", st == 200 && memmem(body.data, body.len, "href=\"a.txt\"", 12), r);
    vm_ask(&vm, "httpd_logged", "grep -c 'GET / 200' /tmp/httpd.log", "1", 30);
    vm_ask(&vm, "proc_net_dev_counts", "grep -c eth0 /proc/net/dev", "1", 30);

    vm_type(&vm, "poweroff");
    vm_check("poweroff", vm_wait_str(&vm, "전원을 끕니다", 30), NULL);
    if (vm_wait_exit(&vm, 30) < 0) vm_close(&vm);
    vm_close(&vm);
    fclose(log);

    printf("net: %d개 중 %d개 통과, %d개 실패 (기록: %s)\n", checks_passed + checks_failed, checks_passed, checks_failed,
           log_path);
    return checks_failed ? 1 : 0;
}
