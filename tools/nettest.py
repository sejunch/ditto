#!/usr/bin/env python3
"""nettest.py: boot Ditto on a real (emulated) network card and use it.

QEMU gives Ditto a virtio-net card on its user-mode network ("slirp"):
the guest is 10.0.2.15, the host is reachable as 10.0.2.2, slirp's DNS
is 10.0.2.3, and a host port is forwarded to the guest's port 8080.
At boot /etc/rc runs dhcp on the card, so by the time the shell prompt
shows, the network should already be up.  Then:

  * the address, the default route and resolv.conf came from DHCP
  * ping reaches the gateway
  * fetch downloads a megabyte from an HTTP server on the host, intact
  * nc sends a line to a TCP server on the host and reads its answer
  * httpd in Ditto serves a file that the host downloads through the
    forwarded port, and netstat shows it listening
  * a UDP datagram goes from Ditto to the host

The card is NET_CARD from the environment, a QEMU device name:
virtio-net-pci (the default), or e1000, e1000-82545em, e1000e (Intel
PRO/1000 cards, drivers/e1000.c).

usage: nettest.py KERNEL INITRD   (QEMU and QEMU_FLAGS from the environment)

SPDX-License-Identifier: MIT
"""
import http.server
import os
import re
import select
import shlex
import socket
import socketserver
import subprocess
import sys
import threading
import time
import urllib.request

kernel, initrd = sys.argv[1], sys.argv[2]
qemu = os.environ.get("QEMU", "qemu-system-x86_64")
flags = shlex.split(os.environ.get("QEMU_FLAGS", "-m 512M -no-reboot"))
card = os.environ.get("NET_CARD", "virtio-net-pci")
log_path = os.path.join(os.path.dirname(kernel), f"nettest-{card}.log")


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


# ---- the host's side -------------------------------------------------

# A megabyte of numbered lines: easy to check from the Ditto shell.
BIG = b"".join(b"line %07d of the Ditto network test\n" % i for i in range(28000))
SMALL = "안녕, Ditto! 호스트에서 왔습니다\n".encode()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path == "/big.txt":
            body, chunked = BIG, False
        elif self.path == "/small.txt":
            body, chunked = SMALL, False
        elif self.path == "/chunked.txt":
            body, chunked = BIG[:100000], True
        elif self.path == "/moved":
            self.send_response(302)
            self.send_header("Location", "/small.txt")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        if chunked:
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(0, len(body), 7777):
                part = body[i:i + 7777]
                self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
            self.wfile.write(b"0\r\n\r\n")
        else:
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


http_port = free_port()
httpd = Server(("127.0.0.1", http_port), Handler)
threading.Thread(target=httpd.serve_forever, daemon=True).start()

# A line server: answers each line with its upper-case form.
echo_port = free_port()
echo_srv = socket.socket()
echo_srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
echo_srv.bind(("127.0.0.1", echo_port))
echo_srv.listen(4)


def echo_loop():
    while True:
        c, _ = echo_srv.accept()
        f = c.makefile("rb")
        for line in f:
            c.sendall(b"HOST SAYS " + line.upper())
        c.close()


threading.Thread(target=echo_loop, daemon=True).start()

# A UDP sink.
udp_port = free_port(socket.SOCK_DGRAM)
udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
udp.bind(("127.0.0.1", udp_port))
udp.settimeout(20)

fwd_port = free_port()

# ---- the guest -------------------------------------------------------

proc = subprocess.Popen(
    [qemu, *flags, "-kernel", kernel, "-initrd", initrd, "-append", "console=ttyS0",
     "-display", "none", "-serial", "stdio", "-monitor", "none",
     "-netdev", f"user,id=n0,hostfwd=tcp:127.0.0.1:{fwd_port}-:8080",
     "-device", f"{card},netdev=n0"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
log = open(log_path, "wb")
seen = b""
pos = 0
passed = failed = 0


def pump(timeout):
    global seen
    r, _, _ = select.select([proc.stdout], [], [], timeout)
    if not r:
        return False
    chunk = os.read(proc.stdout.fileno(), 65536)
    if not chunk:
        return False
    seen += chunk
    log.write(chunk)
    log.flush()
    return True


def wait_for(pattern, timeout=60):
    global pos
    rx = re.compile(pattern)
    deadline = time.time() + timeout
    while True:
        m = rx.search(seen, pos)
        if m:
            pos = m.end()
            return m
        if proc.poll() is not None and not pump(0.1):
            return None
        if time.time() > deadline:
            return None
        pump(min(0.5, max(0.0, deadline - time.time())))


def send(line):
    for i in range(0, len(line), 8):
        proc.stdin.write(line[i:i + 8].encode())
        proc.stdin.flush()
        time.sleep(0.01)
    proc.stdin.write(b"\r")
    proc.stdin.flush()


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"    ok   net.{name}")
    else:
        failed += 1
        print(f"    FAIL net.{name} {detail}")


def prompt(timeout=60):
    return wait_for(rb"[#$] ", timeout)


def ask(name, cmd, expect, timeout=30):
    send(f'echo "<$({cmd})>"')
    m = wait_for(rb"\r?\n<([^\r\n]*)>\r?\n", timeout)
    got = m.group(1).decode("utf-8", "replace") if m else None
    ok = got is not None and (re.fullmatch(expect, got) is not None)
    check(name, ok, f"expected /{expect}/, got {got!r}")
    prompt(10)
    return got


def run(cmd, timeout=30):
    send(cmd)
    prompt(timeout)


print(f"net: {card} 카드를 단 Ditto로 부팅해서 네트워크를 써 봅니다")
check("prompt", prompt(120) is not None)

# DHCP ran from /etc/rc
ask("card_found", "ifconfig -l | grep -c eth0", r"1")
ask("dhcp_address", "ifconfig eth0 | grep -o 'IPv4 [0-9.]*'", r"IPv4 10\.0\.2\.15")
ask("dhcp_netmask", "ifconfig eth0 | grep -o '마스크 [0-9.]*'", r"마스크 255\.255\.255\.0")
ask("mac_address", "ifconfig eth0 | grep -c 'MAC 52:54:00'", r"1")
ask("default_route", "route | grep -c '기본 *10.0.2.2 '", r"1")
ask("resolv_conf", "grep -c 'nameserver 10.0.2.3' /etc/resolv.conf", r"1")
# Asking again with an address already set (a renewal): the broadcast must
# leave with a checksum that matches the source address it carries.
ask("dhcp_again", "dhcp -q -t 8 eth0 && echo again-ok", r"again-ok", timeout=40)

# ICMP
ask("ping_gateway", "ping -c 3 -i 0.2 10.0.2.2 | grep -o '3개 받음'", r"3개 받음", 30)

# HTTP from the host
host = f"10.0.2.2:{http_port}"
ask("fetch_small", f"fetch http://{host}/small.txt", re.escape(SMALL.decode().strip()))
run(f"fetch -q -o /tmp/big.txt http://{host}/big.txt", 120)
ask("fetch_big_size", "wc -c < /tmp/big.txt", str(len(BIG)))
ask("fetch_big_last", "tail -1 /tmp/big.txt", r"line 0027999 of the Ditto network test")
ask("fetch_big_lines", "grep -c 'of the Ditto' /tmp/big.txt", r"28000")
run(f"fetch -q -o /tmp/ch.txt http://{host}/chunked.txt", 60)
ask("fetch_chunked", "wc -c < /tmp/ch.txt", "100000")
ask("fetch_redirect", f"fetch -q http://{host}/moved", re.escape(SMALL.decode().strip()))
ask("fetch_404", f"fetch -q http://{host}/nothing 2>&1 | grep -c 404", r"1")
ask("fetch_https_refused", "fetch https://example.com 2>&1 | grep -c TLS", r"1")

# TCP both ways with nc
ask("nc_to_host", f"echo hello ditto | nc -w 3 10.0.2.2 {echo_port}", r"HOST SAYS HELLO DITTO")
ask("nc_refused", "nc 10.0.2.2 1 2>&1 | grep -c '거부'", r"1")

# UDP to the host
run(f"echo udp from ditto | nc -u -w 1 10.0.2.2 {udp_port}")
try:
    data, _ = udp.recvfrom(2048)
except socket.timeout:
    data = b""
check("udp_to_host", data == b"udp from ditto\n", repr(data))

# Ditto as a server: httpd behind the forwarded port
run("mkdir -p /srv/docs && echo 'served by Ditto 천세준' > /srv/index.html && echo a > /srv/docs/a.txt")
run("httpd -p 8080 /srv 2>/tmp/httpd.log &")
time.sleep(1)
ask("netstat_listen", "netstat -tl | grep -c ':8080 .*LISTEN'", r"1")
body = None
for _ in range(10):
    try:
        body = urllib.request.urlopen(f"http://127.0.0.1:{fwd_port}/", timeout=10).read()
        break
    except Exception as e:
        body = repr(e).encode()
        time.sleep(1)
check("httpd_from_host", body == "served by Ditto 천세준\n".encode(), repr(body))
try:
    big = urllib.request.urlopen(f"http://127.0.0.1:{fwd_port}/docs/", timeout=10).read()
    check("httpd_dir_listing", b'href="a.txt"' in big, repr(big[:200]))
except Exception as e:
    check("httpd_dir_listing", False, repr(e))
ask("httpd_logged", "grep -c 'GET / 200' /tmp/httpd.log", r"1")
ask("proc_net_dev_counts", "grep -c eth0 /proc/net/dev", r"1")

send("poweroff")
check("poweroff", wait_for("전원을 끕니다".encode(), 30) is not None)
try:
    proc.wait(timeout=30)
except subprocess.TimeoutExpired:
    proc.kill()
    proc.wait()
httpd.shutdown()

print(f"net: {passed + failed}개 중 {passed}개 통과, {failed}개 실패 (기록: {log_path})")
sys.exit(1 if failed else 0)
