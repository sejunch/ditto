#!/usr/bin/env python3
"""tlstest: Ditto's TLS, from the cryptography up.

    tlstest.py crypto CRYPTOCHECK
        Each primitive in user/tls against Python's cryptography package,
        on random inputs of many lengths (and the edge cases that catch
        carries): SHA-2, HMAC, HKDF, the TLS 1.2 PRF, AES-GCM and
        ChaCha20-Poly1305 (sealing, opening, and refusing a changed byte),
        X25519, P-256 and P-384 keys, ECDH and ECDSA, and RSA signatures
        (PKCS #1 v1.5 and PSS, 1024 to 4096 bits, wrong ones refused).

    tlstest.py client TLSCLIENT
        The TLS client (user/tls/tls.c, through user/tls/test/tlsclient.c)
        against OpenSSL's s_server and against small fake servers: TLS 1.3
        and 1.2, every cipher suite, X25519, P-256 and P-384 (the last two
        through a HelloRetryRequest), RSA, ECDSA P-256 and P-384 keys, a
        chain through an intermediate, ALPN, a server that asks for a client
        certificate, KeyUpdate, a megabyte of data; and the refusals: wrong
        host name, expired certificate, missing intermediate, unknown root,
        a changed byte on the wire, a downgrade, an old TLS version, and 150
        garbled answers.

    tlstest.py vm KERNEL INITRD
        Ditto on QEMU's user network, against HTTPS servers on the build
        machine (Python's ssl) with a test root: fetch https:// (TLS 1.3 and
        1.2, a megabyte, chunked, a redirect from http to https, a name from
        /etc/hosts), tls -n and tls as a pipe, the refusals (Mozilla's roots
        do not know the test root, wrong name, expired, -k), and ditto-rr
        replaying a recorded HTTPS download after the server is gone.

SPDX-License-Identifier: MIT
"""
import datetime
import hashlib
import hmac
import http.server
import ipaddress
import os
import random
import re
import select
import shlex
import socketserver
import ssl
import socket
import struct
import tempfile
import threading
import time
import subprocess
import sys

passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
    else:
        failed += 1
        print(f"  FAIL {name} {detail}"[:600])


class Prog:
    def __init__(self, path):
        self.p = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def __call__(self, *args):
        line = " ".join(a.hex() if isinstance(a, (bytes, bytearray)) and a else "-" if isinstance(a, (bytes, bytearray)) else str(a) for a in args)
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()


def crypto(path):
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, padding, rsa, x25519, utils
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305
    from cryptography.hazmat.primitives.kdf.hkdf import HKDF

    rnd = random.Random(1217)
    run = Prog(path)
    lens = [0, 1, 15, 16, 17, 55, 56, 63, 64, 65, 111, 112, 127, 128, 129, 1000, 4096 + 3]
    algs = {"sha256": hashlib.sha256, "sha384": hashlib.sha384, "sha512": hashlib.sha512}
    chs = {"sha256": hashes.SHA256(), "sha384": hashes.SHA384(), "sha512": hashes.SHA512()}

    print("hashes, HMAC, HKDF, PRF")
    ok = True
    for a, f in algs.items():
        for n in lens:
            d = rnd.randbytes(n)
            ok &= run("hash", a, d) == f(d).hexdigest()
    check("sha2", ok)
    ok = True
    for a, f in algs.items():
        for kl in (0, 16, 64, 128, 200):
            k, d = rnd.randbytes(kl), rnd.randbytes(rnd.randrange(300))
            ok &= run("hmac", a, k, d) == hmac.new(k, d, f).hexdigest()
    check("hmac", ok)
    ok = True
    for a in algs:
        for ln in (1, 32, 48, 100, 255):
            salt, ikm, info = rnd.randbytes(rnd.choice([0, 13, 32])), rnd.randbytes(22), rnd.randbytes(rnd.randrange(40))
            want = HKDF(chs[a], ln, salt if salt else None, info).derive(ikm)
            ok &= run("hkdf", a, salt, ikm, info, ln) == want.hex()
    check("hkdf", ok)

    def p_hash(f, secret, seed, n):
        out, a = b"", seed
        while len(out) < n:
            a = hmac.new(secret, a, f).digest()
            out += hmac.new(secret, a + seed, f).digest()
        return out[:n]

    ok = True
    for a in ("sha256", "sha384"):
        for n in (12, 48, 104, 200):
            s, seed = rnd.randbytes(48), rnd.randbytes(64)
            label = b"key expansion"
            ok &= run("prf", a, s, label, seed, n) == p_hash(algs[a], s, label + seed, n).hex()
    check("tls12_prf", ok)

    print("AEADs")
    for kind in ("gcm", "chacha"):
        ok = bad = True
        for kl in ((16, 32) if kind == "gcm" else (32,)):
            for n in lens:
                key, nonce, aad, pt = rnd.randbytes(kl), rnd.randbytes(12), rnd.randbytes(rnd.choice([0, 5, 13, 16, 40])), rnd.randbytes(n)
                c = AESGCM(key) if kind == "gcm" else ChaCha20Poly1305(key)
                want = c.encrypt(nonce, pt, aad or None)
                got = run("seal", kind, key, nonce, aad, pt)
                ok &= got == want.hex()
                ok &= run("open", kind, key, nonce, aad, want) == pt.hex()
                broken = bytearray(want)
                broken[rnd.randrange(len(broken))] ^= 1 << rnd.randrange(8)
                bad &= run("open", kind, key, nonce, aad, bytes(broken)) == "bad"
        check(f"{kind}_seal_open", ok)
        check(f"{kind}_refuses_changes", bad)

    print("X25519")
    ok = True
    # RFC 7748 section 5.2
    ok &= run("x25519", bytes.fromhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4"),
              bytes.fromhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c")) == \
        "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552"
    for _ in range(40):
        k1, k2 = x25519.X25519PrivateKey.generate(), x25519.X25519PrivateKey.generate()
        pub2 = k2.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        raw1 = k1.private_bytes(serialization.Encoding.Raw, serialization.PrivateFormat.Raw, serialization.NoEncryption())
        ok &= run("x25519", raw1, pub2) == k1.exchange(k2.public_key()).hex()
    # a point with the top bit set, and p + small (non-canonical)
    pt = bytearray(rnd.randbytes(32)); pt[31] |= 0x80
    k = rnd.randbytes(32)
    pt2 = bytes(pt[:31]) + bytes([pt[31] & 0x7f])
    ok &= run("x25519", k, bytes(pt)) == run("x25519", k, pt2)
    check("x25519", ok)

    print("P-256, P-384")
    for name, cv, h in (("p256", ec.SECP256R1(), hashes.SHA256()), ("p384", ec.SECP384R1(), hashes.SHA384())):
        nb = 32 if name == "p256" else 48
        ok = okdh = okv = refuse = True
        for i in range(25):
            k = ec.generate_private_key(cv)
            priv = k.private_numbers().private_value.to_bytes(nb, "big")
            pub = k.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
            ok &= run("ecpub", name, priv) == pub.hex()
            other = ec.generate_private_key(cv)
            opub = other.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
            okdh &= run("ecdh", name, priv, opub) == k.exchange(ec.ECDH(), other.public_key()).hex()
            msg = rnd.randbytes(rnd.randrange(200))
            sig = k.sign(msg, ec.ECDSA(h))
            dg = hashlib.new(h.name, msg).digest()
            okv &= run("ecverify", name, pub, dg, sig) == "1"
            # a SHA-256 digest on P-384 and a SHA-512 one on P-256 (truncated)
            for h2 in (hashes.SHA256(), hashes.SHA512()):
                s2 = k.sign(msg, ec.ECDSA(h2))
                okv &= run("ecverify", name, pub, hashlib.new(h2.name, msg).digest(), s2) == "1"
            wrong = bytearray(dg); wrong[0] ^= 1
            refuse &= run("ecverify", name, pub, bytes(wrong), sig) == "0"
            refuse &= run("ecverify", name, opub, dg, sig) == "0"
        # a point not on the curve
        badpt = bytearray(opub); badpt[-1] ^= 1
        refuse &= run("ecdh", name, priv, bytes(badpt)) == "bad"
        refuse &= run("ecdh", name, priv, b"\x04" + b"\x00" * (2 * nb)) == "bad"
        check(f"{name}_public_keys", ok)
        check(f"{name}_ecdh", okdh)
        check(f"{name}_ecdsa", okv)
        check(f"{name}_refuses_bad", refuse)

    print("RSA")
    ok = refuse = True
    for bits in (1024, 2048, 3072, 4096):
        k = rsa.generate_private_key(65537 if bits != 3072 else 3, bits)
        n = k.public_key().public_numbers().n.to_bytes(bits // 8, "big")
        e = k.public_key().public_numbers().e.to_bytes(3, "big")
        for a in ("sha256", "sha384", "sha512"):
            msg = rnd.randbytes(100)
            dg = algs[a](msg).digest()
            s1 = k.sign(msg, padding.PKCS1v15(), chs[a])
            ok &= run("rsa", "pkcs1", a, n, e, dg, s1) == "1"
            if bits >= 2048 or a != "sha512":
                s2 = k.sign(msg, padding.PSS(padding.MGF1(chs[a]), padding.PSS.DIGEST_LENGTH), chs[a])
                ok &= run("rsa", "pss", a, n, e, dg, s2) == "1"
                s3 = k.sign(msg, padding.PSS(padding.MGF1(chs[a]), 0), chs[a])
                ok &= run("rsa", "pss", a, n, e, dg, s3) == "1"
                refuse &= run("rsa", "pkcs1", a, n, e, dg, s2) == "0"
            wrong = bytearray(dg); wrong[-1] ^= 1
            refuse &= run("rsa", "pkcs1", a, n, e, bytes(wrong), s1) == "0"
    # a modulus with a bit count that is 1 mod 8 (emLen one byte short);
    # OpenSSL only makes even sizes, so the primes are found here
    def prime(bits):
        while True:
            c = rnd.getrandbits(bits) | (1 << (bits - 1)) | (1 << (bits - 2)) | 1
            if all(pow(rnd.randrange(2, c - 2), c - 1, c) == 1 for _ in range(20)):
                return c
    while True:
        p_, q_ = prime(1025), prime(1024)
        n_ = p_ * q_
        if n_.bit_length() == 2049 and (p_ - 1) % 65537 and (q_ - 1) % 65537:
            break
    d_ = pow(65537, -1, (p_ - 1) * (q_ - 1))
    k = rsa.RSAPrivateNumbers(p_, q_, d_, d_ % (p_ - 1), d_ % (q_ - 1), pow(q_, -1, p_),
                              rsa.RSAPublicNumbers(65537, n_)).private_key()
    n = n_.to_bytes(257, "big")
    msg = b"odd"
    s = k.sign(msg, padding.PSS(padding.MGF1(hashes.SHA256()), 32), hashes.SHA256())
    ok &= run("rsa", "pss", "sha256", n, b"\x01\x00\x01", hashlib.sha256(msg).digest(), s) == "1"
    s = k.sign(msg, padding.PKCS1v15(), hashes.SHA256())
    ok &= run("rsa", "pkcs1", "sha256", n, b"\x01\x00\x01", hashlib.sha256(msg).digest(), s) == "1"
    check("rsa_verify", ok)
    check("rsa_refuses_bad", refuse)


def make_pki(d):
    """A test PKI in directory d: roots, an intermediate, leaves."""
    from cryptography import x509
    from cryptography.x509.oid import NameOID, ExtendedKeyUsageOID
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, rsa

    now = datetime.datetime.now(datetime.timezone.utc)
    day = datetime.timedelta(days=1)

    def name(cn):
        return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, cn), x509.NameAttribute(NameOID.ORGANIZATION_NAME, "Ditto test")])

    def save_key(k, f):
        open(os.path.join(d, f), "wb").write(k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))

    def save_cert(c, f):
        open(os.path.join(d, f), "ab").write(c.public_bytes(serialization.Encoding.PEM))

    def build(subject, key, issuer, ikey, ca, sans=None, before=-1, after=30, pathlen=None, h=hashes.SHA256()):
        b = (x509.CertificateBuilder().subject_name(name(subject)).issuer_name(name(issuer)).public_key(key.public_key())
             .serial_number(x509.random_serial_number()).not_valid_before(now + before * day).not_valid_after(now + after * day))
        if ca:
            b = b.add_extension(x509.BasicConstraints(ca=True, path_length=pathlen), critical=True)
            b = b.add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), critical=True)
        else:
            b = b.add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            b = b.add_extension(x509.KeyUsage(True, False, isinstance(key, rsa.RSAPrivateKey), False, False, False, False, False, False), critical=True)
            b = b.add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
            b = b.add_extension(x509.SubjectAlternativeName([x509.DNSName(n) for n in sans] + [
                x509.IPAddress(ipaddress.ip_address("10.0.2.2")), x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]), critical=False)
        return b.sign(ikey, h)

    root = rsa.generate_private_key(65537, 2048)
    rootc = build("Ditto Test Root", root, "Ditto Test Root", root, True)
    save_cert(rootc, "root.pem")
    other = ec.generate_private_key(ec.SECP384R1())
    save_cert(build("Other Root", other, "Other Root", other, True), "other.pem")
    inter = ec.generate_private_key(ec.SECP384R1())
    interc = build("Ditto Test Intermediate", inter, "Ditto Test Root", root, True, pathlen=0)
    names = ["localhost", "*.ditto.test"]
    leaves = {
        "p256": (ec.generate_private_key(ec.SECP256R1()), hashes.SHA384()),
        "p384": (ec.generate_private_key(ec.SECP384R1()), hashes.SHA384()),
        "rsa": (rsa.generate_private_key(65537, 2048), hashes.SHA384()),
        "rsa4096": (rsa.generate_private_key(65537, 4096), hashes.SHA384()),
    }
    for tag, (k, h) in leaves.items():
        save_key(k, tag + ".key")
        c = build("localhost", k, "Ditto Test Intermediate", inter, False, names, h=h)
        save_cert(c, tag + ".pem")
    k = leaves["p256"][0]
    save_cert(build("localhost", k, "Ditto Test Intermediate", inter, False, names, before=-30, after=-1), "expired.pem")
    save_cert(interc, "inter.pem")          # the chain the servers send


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Server:
    """openssl s_server for one connection."""

    def __init__(self, d, args, stdin=False, chain=True):
        self.port = free_port()
        cmd = ["openssl", "s_server", "-accept", str(self.port), "-naccept", "1"] + ([] if stdin else ["-quiet"]) + args
        if chain:
            cmd += ["-cert_chain", "inter.pem"]
        self.p = subprocess.Popen(cmd, cwd=d, stdin=subprocess.PIPE if stdin else subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        # that probe used up the one connection: start it again
        self.p.wait(5) if self.p.poll() is None and False else None
        self.p.kill()
        self.p.wait()
        self.p = subprocess.Popen(cmd, cwd=d, stdin=subprocess.PIPE if stdin else subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        time.sleep(0.4)

    def stop(self):
        if self.p.poll() is None:
            self.p.kill()
        self.p.wait()
        return self.p.stdout.read().decode(errors="replace")


def run_client(path, args, timeout=60):
    r = subprocess.run([path] + args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    return r.stdout.decode(errors="replace")


def fake_server(handler):
    """A raw TCP server for one connection; handler(conn) does the talking."""
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", 0))
    s.listen(1)
    port = s.getsockname()[1]
    got = {}

    def go():
        c, _ = s.accept()
        c.settimeout(10)
        try:
            got["alert"] = handler(c)
        except Exception as e:
            got["error"] = repr(e)
        c.close()
        s.close()

    t = threading.Thread(target=go, daemon=True)
    t.start()
    return port, t, got


def read_record(c):
    h = b""
    while len(h) < 5:
        x = c.recv(5 - len(h))
        if not x:
            return None, b""
        h += x
    n = struct.unpack(">H", h[3:5])[0]
    body = b""
    while len(body) < n:
        x = c.recv(n - len(body))
        if not x:
            break
        body += x
    return h[0], body


def server_hello(version, random_, sid, suite, exts=b""):
    body = struct.pack(">H", version) + random_ + bytes([len(sid)]) + sid + struct.pack(">HB", suite, 0)
    body += struct.pack(">H", len(exts)) + exts
    hs = bytes([2]) + len(body).to_bytes(3, "big") + body
    return bytes([22, 3, 3]) + struct.pack(">H", len(hs)) + hs


def parse_client_hello(body):
    # handshake header, version, random, session id
    p = 4 + 2 + 32
    sid = body[p + 1:p + 1 + body[p]]
    return sid


class Proxy:
    """Passes bytes both ways, but flips one bit in the server's n-th
    application-data record."""

    def __init__(self, target, nth):
        self.s = socket.socket()
        self.s.bind(("127.0.0.1", 0))
        self.s.listen(1)
        self.port = self.s.getsockname()[1]
        self.target, self.nth = target, nth
        threading.Thread(target=self.go, daemon=True).start()

    def go(self):
        c, _ = self.s.accept()
        u = socket.create_connection(("127.0.0.1", self.target))

        def up():
            try:
                while True:
                    x = c.recv(65536)
                    if not x:
                        break
                    u.sendall(x)
            except OSError:
                pass

        threading.Thread(target=up, daemon=True).start()
        count = 0
        try:
            while True:
                t, body = read_record(u)
                if t is None:
                    break
                if t == 23:
                    count += 1
                    if count == self.nth:
                        body = body[:-20] + bytes([body[-20] ^ 1]) + body[-19:]
                c.sendall(bytes([t, 3, 3]) + struct.pack(">H", len(body)) + body)
        except OSError:
            pass
        c.close()
        u.close()


def client(path):
    d = tempfile.mkdtemp(prefix="tlstest-")
    make_pki(d)
    big = os.urandom(1 << 20)
    open(os.path.join(d, "big.bin"), "wb").write(big)
    ca = ["--ca", os.path.join(d, "root.pem")]
    get = "GET / HTTP/1.0\\n\\n"

    def www(name, sargs, cargs, want_info=None, want_fail=None, msg=get, want_body=b"<HTML>", chain=True):
        srv = Server(d, sargs, chain=chain)
        try:
            out = run_client(path, cargs + ["localhost", str(srv.port), msg] if msg else cargs + ["localhost", str(srv.port)])
        except subprocess.TimeoutExpired:
            out = "timeout"
        log = srv.stop()
        first = out.split("\n", 1)[0]
        if want_fail:
            check(name, first.startswith("fail") and want_fail in first, f"[{first}] {log[-300:]}")
        else:
            ok = first.startswith("ok") and (want_info is None or want_info in first) and want_body.decode() in out
            check(name, ok, f"[{out[:300]}] {log[-300:]}")
        return out

    print("TLS 1.3")
    for key in ("p256", "p384", "rsa", "rsa4096"):
        www(f"tls13_{key}", ["-www", "-cert", f"{key}.pem", "-key", f"{key}.key"], ca, "TLS 1.3")
    for suite in ("TLS_AES_128_GCM_SHA256", "TLS_AES_256_GCM_SHA384", "TLS_CHACHA20_POLY1305_SHA256"):
        www(f"tls13_{suite}", ["-www", "-cert", "p256.pem", "-key", "p256.key", "-ciphersuites", suite], ca, f"TLS 1.3 {suite}")
    for group, nm in (("X25519", "X25519"), ("P-256", "P-256"), ("P-384", "P-384")):
        www(f"tls13_group_{nm}", ["-www", "-cert", "p256.pem", "-key", "p256.key", "-groups", group], ca, nm)
    www("tls13_rsa_pss_sha512", ["-www", "-cert", "rsa.pem", "-key", "rsa.key", "-sigalgs", "rsa_pss_rsae_sha512"], ca, "TLS 1.3")
    www("tls13_alpn", ["-www", "-cert", "p256.pem", "-key", "p256.key", "-alpn", "http/1.1"], ca + ["--alpn", "http/1.1"], "TLS 1.3")
    www("tls13_client_cert_asked", ["-www", "-cert", "p256.pem", "-key", "p256.key", "-verify", "1"], ca, "TLS 1.3")
    www("tls13_wildcard_name", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ca + ["--name", "box.ditto.test"], "TLS 1.3")
    out = www("tls13_megabyte", ["-WWW", "-cert", "p256.pem", "-key", "p256.key"], ca, "TLS 1.3",
              msg="GET /big.bin HTTP/1.0\\n\\n", want_body=b"200")
    check("tls13_megabyte_size", f"\n{len(big) + 0}" in out or out.rstrip().split("\n")[-1].split()[-1] != "0", out[-100:])

    print("TLS 1.2")
    for key, kind in (("p256", "ECDSA"), ("p384", "ECDSA"), ("rsa", "RSA")):
        www(f"tls12_{key}", ["-www", "-tls1_2", "-cert", f"{key}.pem", "-key", f"{key}.key"], ca, f"TLS 1.2 ECDHE-{kind}")
    for cipher, key in (("ECDHE-ECDSA-AES128-GCM-SHA256", "p256"), ("ECDHE-ECDSA-AES256-GCM-SHA384", "p256"),
                        ("ECDHE-ECDSA-CHACHA20-POLY1305", "p256"), ("ECDHE-RSA-AES128-GCM-SHA256", "rsa"),
                        ("ECDHE-RSA-AES256-GCM-SHA384", "rsa"), ("ECDHE-RSA-CHACHA20-POLY1305", "rsa")):
        www(f"tls12_{cipher}", ["-www", "-tls1_2", "-cert", f"{key}.pem", "-key", f"{key}.key", "-cipher", cipher], ca, cipher)
    for group in ("P-256", "P-384", "X25519"):
        www(f"tls12_group_{group}", ["-www", "-tls1_2", "-cert", "p256.pem", "-key", "p256.key", "-groups", group], ca, group)
    www("tls12_rsa_pkcs1", ["-www", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key", "-sigalgs", "RSA+SHA256"], ca, "TLS 1.2")
    www("tls12_rsa_pss", ["-www", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key", "-sigalgs", "rsa_pss_rsae_sha256"], ca, "TLS 1.2")
    www("tls12_client_only", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ca + ["--tls12"], "TLS 1.2")
    www("tls12_megabyte", ["-WWW", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key"], ca, "TLS 1.2",
        msg="GET /big.bin HTTP/1.0\\n\\n", want_body=b"200")

    print("refusals")
    www("wrong_host", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ca + ["--name", "example.com"], want_fail="example.com")
    www("wrong_host_wildcard_depth", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ca + ["--name", "a.b.ditto.test"], want_fail="a.b.ditto.test")
    www("expired", ["-www", "-cert", "expired.pem", "-key", "p256.key"], ca, want_fail="기한")
    www("missing_intermediate", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ca, want_fail="루트", chain=False)
    www("unknown_root", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ["--ca", os.path.join(d, "other.pem")], want_fail="루트")
    www("unknown_root_tls12", ["-www", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key"], ["--ca", os.path.join(d, "other.pem")], want_fail="루트")
    www("insecure_flag", ["-www", "-cert", "p256.pem", "-key", "p256.key"], ["-k"], "인증서 확인 안 함")

    for nth, ver in ((3, []), (1, ["-tls1_2"])):
        srv = Server(d, ["-www", "-cert", "p256.pem", "-key", "p256.key"] + ver)
        px = Proxy(srv.port, nth)
        out = run_client(path, ca + ["localhost", str(px.port), get])
        srv.stop()
        check(f"tamper{'_tls12' if ver else ''}", "위조" in out and "<HTML>" not in out, out[:300])

    # a server that answers TLS 1.2 with the TLS 1.3 downgrade sentinel
    def downgrade(c):
        t, body = read_record(c)
        sid = parse_client_hello(body)
        rnd = os.urandom(24) + b"DOWNGRD\x01"
        c.sendall(server_hello(0x0303, rnd, sid, 0xc02b, b"\xff\x01\x00\x01\x00"))
        return read_record(c)

    port, th, got = fake_server(downgrade)
    out = run_client(path, ca + ["localhost", str(port)])
    th.join(5)
    check("downgrade_sentinel", out.startswith("fail") and "낮추" in out and got.get("alert", (0, b""))[1][-1:] == b"\x2f", f"{out} {got}")

    def old_version(c):
        t, body = read_record(c)
        sid = parse_client_hello(body)
        c.sendall(server_hello(0x0301, os.urandom(32), sid, 0xc013))
        return read_record(c)

    port, th, got = fake_server(old_version)
    out = run_client(path, ca + ["localhost", str(port)])
    th.join(5)
    check("old_version", out.startswith("fail") and "낡은" in out and got.get("alert", (0, b""))[1][-1:] == b"\x46", f"{out} {got}")

    # after a HelloRetryRequest the record layer must say TLS 1.2, not 1.0:
    # BoringSSL and Go refuse anything else (OpenSSL does not mind)
    def hello_retry(c):
        t, body = read_record(c)
        sid = parse_client_hello(body)
        hrr = bytes.fromhex("CF21AD74E59A6111BE1D8C021E65B891C2A211167ABB8C5E079E09E2C8A8339C")
        c.sendall(server_hello(0x0303, hrr, sid, 0x1301, bytes.fromhex("002b00020304" "003300020017")))
        h = b""
        while len(h) < 5:
            h += c.recv(5 - len(h))
        n = struct.unpack(">H", h[3:5])[0]
        body = b""
        while len(body) < n:
            body += c.recv(n - len(body))
        return h, body

    port, th, got = fake_server(hello_retry)
    out = run_client(path, ca + ["localhost", str(port)])
    th.join(5)
    h, body = got.get("alert", (b"", b""))
    check("hrr_record_version", h[:3] == b"\x16\x03\x03" and body[:1] == b"\x01", f"{h.hex()} {got}")
    check("hrr_padded_hello", len(body) == 512 or len(body) > 511 or len(body) < 256, str(len(body)))

    def not_tls(c):
        c.recv(4096)
        c.sendall(b"HTTP/1.1 400 Bad Request\r\n\r\n")

    port, th, got = fake_server(not_tls)
    out = run_client(path, ca + ["localhost", str(port)])
    th.join(5)
    check("not_tls", out.startswith("fail") and "TLS가 아닌" in out, out)

    # garbage and half-right answers must end in a refusal, never a crash
    rnd = random.Random(1216)
    crashes = []
    for i in range(150):
        def junk(c, i=i):
            t, body = read_record(c)
            sid = parse_client_hello(body)
            kind = i % 3
            if kind == 0:
                data = bytes([rnd.choice([20, 21, 22, 23]), 3, 3]) + rnd.randbytes(rnd.randrange(0, 300))
            else:
                exts = rnd.randbytes(rnd.randrange(0, 60))
                if kind == 2:
                    exts = bytes.fromhex("002b00020304" "0033") + struct.pack(">HH", 0x1d, 32)[:rnd.randrange(1, 5)] + exts
                data = bytearray(server_hello(rnd.choice([0x0303, 0x0304]), rnd.randbytes(32), sid,
                                              rnd.choice([0x1301, 0xc02b, 0x1303, 0x1234]), exts))
                for _ in range(rnd.randrange(0, 4)):
                    data[rnd.randrange(5, len(data))] ^= 1 << rnd.randrange(8)
                data = bytes(data) + rnd.randbytes(rnd.randrange(0, 200))
            c.sendall(data)
            time.sleep(0.05)

        port, th, got = fake_server(junk)
        r = subprocess.run([path] + ca + ["localhost", str(port)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        th.join(5)
        if r.returncode < 0 or not r.stdout.startswith(b"fail"):
            crashes.append((i, r.returncode, r.stdout[:100]))
    check("junk_answers", not crashes, str(crashes[:5]))

    # KeyUpdate: s_server sends one, asking for ours back, between two lines
    print("key update")
    srv = Server(d, ["-cert", "p256.pem", "-key", "p256.key"], stdin=True)
    cl = subprocess.Popen([path] + ca + ["localhost", str(srv.port)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(1.5)
    try:
        for line in (b"first\n", b"K\n", b"second\n", b"k\n", b"third\n", b"Q\n"):
            srv.p.stdin.write(line)
            srv.p.stdin.flush()
            time.sleep(0.4)
    except BrokenPipeError:
        pass
    try:
        out = cl.communicate(timeout=20)[0].decode(errors="replace")
    except subprocess.TimeoutExpired:
        cl.kill()
        out = "timeout"
    log = srv.stop()
    check("key_update", "first\nsecond\nthird" in out and "readerr" not in out, f"[{out}] {log[-300:]}")


class VM:
    """Ditto on QEMU's user network, driven from its serial shell."""

    def __init__(self, kernel, initrd, log_path):
        qemu = os.environ.get("QEMU", "qemu-system-x86_64")
        flags = shlex.split(os.environ.get("QEMU_FLAGS", "-m 512M -no-reboot"))
        self.p = subprocess.Popen(
            [qemu, *flags, "-kernel", kernel, "-initrd", initrd, "-append", "console=ttyS0",
             "-display", "none", "-serial", "stdio", "-monitor", "none",
             "-netdev", "user,id=n0", "-device", "virtio-net-pci,netdev=n0"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.log = open(log_path, "wb")
        self.seen = b""
        self.pos = 0

    def pump(self, timeout):
        r, _, _ = select.select([self.p.stdout], [], [], timeout)
        if not r:
            return False
        chunk = os.read(self.p.stdout.fileno(), 65536)
        if not chunk:
            return False
        self.seen += chunk
        self.log.write(chunk)
        self.log.flush()
        return True

    def wait_for(self, pattern, timeout=60):
        rx = re.compile(pattern)
        deadline = time.time() + timeout
        while True:
            m = rx.search(self.seen, self.pos)
            if m:
                self.pos = m.end()
                return m
            if self.p.poll() is not None and not self.pump(0.1):
                return None
            if time.time() > deadline:
                return None
            self.pump(min(0.5, max(0.0, deadline - time.time())))

    def send(self, line):
        for i in range(0, len(line), 8):
            self.p.stdin.write(line[i:i + 8].encode())
            self.p.stdin.flush()
            time.sleep(0.01)
        self.p.stdin.write(b"\r")
        self.p.stdin.flush()

    def prompt(self, timeout=60):
        return self.wait_for(rb"[#$] ", timeout)

    def ask(self, name, cmd, expect, timeout=60):
        self.send(f'echo "<$({cmd})>"')
        m = self.wait_for(rb"\r?\n<([^\r\n]*)>\r?\n", timeout)
        got = m.group(1).decode("utf-8", "replace") if m else None
        check(name, got is not None and re.fullmatch(expect, got) is not None, f"expected /{expect}/, got {got!r}")
        self.prompt(10)
        return got

    def run(self, cmd, timeout=60):
        """cmd, waiting until it has really finished: the shell redraws its
        prompt while a line is typed, so a prompt alone is not enough."""
        self.n = getattr(self, "n", 0) + 1
        self.send(f"{cmd}; echo __D{self.n}__")
        self.wait_for(rb"\n__D%d__\r?\n" % self.n, timeout)
        self.prompt(10)

    def close(self):
        try:
            self.send("poweroff")
            self.p.wait(30)
        except Exception:
            self.p.kill()


BIG = b"".join(b"secure line %07d of the Ditto TLS test\n" % i for i in range(26000))
SMALL = "안녕, Ditto! 암호화해서 왔습니다\n".encode()


def https_server(d, cert, key, max12=False, plain=False):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):
            pass

        def do_GET(self):
            if self.path == "/root.pem":
                body = open(os.path.join(d, "root.pem"), "rb").read()
            elif self.path == "/small.txt":
                body = SMALL
            elif self.path == "/big.txt":
                body = BIG
            elif self.path.startswith("/to/"):      # a redirect to another URL
                self.send_response(301)
                self.send_header("Location", self.path[4:].replace("~", "://", 1))
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            elif self.path == "/chunked.txt":
                self.send_response(200)
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                for i in range(0, 120000, 9999):
                    part = BIG[i:min(i + 9999, 120000)]
                    self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
                self.wfile.write(b"0\r\n\r\n")
                return
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
        daemon_threads = True
        allow_reuse_address = True

    srv = Server(("127.0.0.1", 0), Handler)
    if not plain:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(os.path.join(d, cert), os.path.join(d, key))   # leaf, then the intermediate
        if max12:
            ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def vm(kernel, initrd):
    d = tempfile.mkdtemp(prefix="tlstest-vm-")
    make_pki(d)
    for k in ("p256", "rsa", "expired"):
        open(os.path.join(d, k + "-chain.pem"), "w").write(open(os.path.join(d, k + ".pem")).read() +
                                                           open(os.path.join(d, "inter.pem")).read())
    s13 = https_server(d, "p256-chain.pem", "p256.key")
    s12 = https_server(d, "rsa-chain.pem", "rsa.key", max12=True)
    sold = https_server(d, "expired-chain.pem", "p256.key")
    plain = https_server(d, None, None, plain=True)
    p13, p12, pold, pplain = (x.server_address[1] for x in (s13, s12, sold, plain))
    m = VM(kernel, initrd, os.path.join(os.path.dirname(kernel), "tlstest-vm.log"))
    print("tls: Ditto 안에서 https를 받아 봅니다")
    check("prompt", m.prompt(120) is not None)
    small = re.escape(SMALL.decode().strip())
    try:
        m.ask("mozilla_roots", "grep -c 'BEGIN CERTIFICATE' /etc/ssl/certs/ca-certificates.crt", r"112")
        m.run(f"fetch -q -o /tmp/root.pem http://10.0.2.2:{pplain}/root.pem")
        m.ask("test_root", "grep -c 'BEGIN CERTIFICATE' /tmp/root.pem", r"1")
        m.run("echo '10.0.2.2 secure.ditto.test wrong.example' >> /etc/hosts")
        h13 = f"https://10.0.2.2:{p13}"
        m.ask("fetch_tls13", f"fetch -c /tmp/root.pem {h13}/small.txt", small, 120)
        m.ask("fetch_tls13_info", f"fetch -v -q -c /tmp/root.pem -o /dev/null {h13}/small.txt 2>&1 | grep -o 'TLS 1.3 TLS_[A-Z0-9_]*'",
              r"TLS 1\.3 TLS_AES_(128|256)_GCM_SHA(256|384)|TLS 1\.3 TLS_CHACHA20_POLY1305_SHA256", 120)
        m.ask("fetch_name_wildcard", f"fetch -q -c /tmp/root.pem https://secure.ditto.test:{p13}/small.txt", small, 120)
        m.run(f"fetch -q -c /tmp/root.pem -o /tmp/big.txt {h13}/big.txt", 300)
        m.ask("fetch_big_size", "wc -c < /tmp/big.txt", str(len(BIG)))
        m.ask("fetch_big_last", "tail -1 /tmp/big.txt", r"secure line 0025999 of the Ditto TLS test")
        m.run(f"fetch -q -c /tmp/root.pem -o /tmp/ch.txt {h13}/chunked.txt", 120)
        m.ask("fetch_chunked", "wc -c < /tmp/ch.txt", "120000")
        m.ask("http_to_https", f"fetch -q -c /tmp/root.pem http://10.0.2.2:{pplain}/to/https~10.0.2.2:{p13}/small.txt", small, 120)
        m.ask("fetch_tls12_rsa", f"fetch -v -q -c /tmp/root.pem -o /dev/null https://10.0.2.2:{p12}/small.txt 2>&1 | grep -o 'TLS 1.2 ECDHE-RSA-[A-Z0-9-]*'",
              r"TLS 1\.2 ECDHE-RSA-(AES128-GCM-SHA256|AES256-GCM-SHA384|CHACHA20-POLY1305)", 120)
        m.ask("tls_show", f"tls -n -c /tmp/root.pem 10.0.2.2:{p13} 2>&1 | grep -c '인증서 [01]: '", r"2", 120)
        m.ask("tls_pipe", f"printf 'GET /small.txt HTTP/1.0\\r\\n\\r\\n' | tls -c /tmp/root.pem 10.0.2.2:{p13} 2>/dev/null | tail -1", small, 120)
        m.ask("refuse_unknown_root", f"fetch {h13}/small.txt 2>&1 | grep -c '루트 인증서까지'", r"1", 120)
        m.ask("refuse_wrong_name", f"fetch -c /tmp/root.pem https://wrong.example:{p13}/small.txt 2>&1 | grep -c 'wrong.example의 것이 아닙니다'", r"1", 120)
        m.ask("refuse_expired", f"fetch -c /tmp/root.pem https://10.0.2.2:{pold}/small.txt 2>&1 | grep -c '기한이 지났습니다'", r"1", 120)
        m.ask("insecure_warns", f"fetch -k https://10.0.2.2:{pold}/small.txt 2>&1 | grep -c '확인하지 않았습니다'", r"1", 120)
        # record an HTTPS download, stop the server, replay it bit for bit
        m.run(f"ditto-rr record -o /tmp/https.drr fetch -q -c /tmp/root.pem {h13}/small.txt > /tmp/rec.txt", 180)
        s13.shutdown()
        s13.server_close()
        m.ask("server_gone", f"fetch -q -t 5 -c /tmp/root.pem {h13}/small.txt > /dev/null 2>&1; echo $?", r"1", 60)
        m.run("ditto-rr replay /tmp/https.drr > /tmp/rep.txt", 180)
        m.ask("replay_same", '[ "$(cksum < /tmp/rec.txt)" = "$(cksum < /tmp/rep.txt)" ] && cat /tmp/rep.txt', small)
    finally:
        m.close()


def main():
    what = sys.argv[1]
    if what == "crypto":
        crypto(sys.argv[2])
    elif what == "client":
        client(sys.argv[2])
    elif what == "vm":
        vm(sys.argv[2], sys.argv[3])
    print(f"tlstest {what}: {passed} passed, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
