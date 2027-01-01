/*
 * mkbundle: a signed Ditto update, for `ditto update` to find over the
 * network (make update-serve) or on a USB stick.
 *
 *   mkbundle --genkey KEY PUB        make the signing key KEY (32 random
 *                                    bytes, mode 0600) if it is not there,
 *                                    and write its public key to PUB
 *   mkbundle --key KEY --update ditto-update.img --commit HASH --time UNIX
 *            [--refresh FILE] [--fat FAT.img] -o DIR
 *                                    the bundle, in DIR:
 *       UPDATE.IMG     the update file (tools/mkupdate.c), as it is
 *       MANIFEST       what it is, as text (below)
 *       MANIFEST.SIG   the Ed25519 signature of MANIFEST, in hex
 *     --fat also puts the three files into a FAT32 image, as they would
 *     be on a USB stick (tools/updatetest.c attaches it as a disk).
 *   mkbundle --selftest              Ed25519 against RFC 8032's vectors
 *
 * MANIFEST, a line each ("word value..."):
 *
 *   ditto-update 1
 *   label Ditto 2027-01-01 abc1234     the boot menu's name for it
 *   commit HASH                        the commit it was built from
 *   time UNIX                          that commit's time: ditto update
 *                                      refuses a bundle older than the
 *                                      running Ditto (an old signed bundle
 *                                      replayed), unless --force
 *   kernel CRC32 BYTES                 what the boot menu will record for
 *   initrd CRC32 BYTES                 the kernel and the initramfs, so
 *                                      "is this the one running?" needs
 *                                      no download
 *   file UPDATE.IMG BYTES SHA256
 *   refresh NAME                       Ditto's own Linux packages the new
 *                                      image puts on a disk without them
 *                                      (rootfs/lib/ditto/packages)
 *
 * The private key stays where the build keeps it (build/update-key/, kept
 * by make clean, never in git); the image carries the public key
 * (/lib/ditto/update-key.pub) and `ditto update` checks the signature
 * before it reads anything else of the manifest.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../boot/bootfmt.h"
#include "../user/tls/crypto.h"
#include "fat32.h"
#include "tool.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    uint32_t c = ~0u;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

static void hex(const uint8_t *p, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", p[i]);
}

static void unhex(const char *h, uint8_t *o, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(h + 2 * i, "%2x", &v) != 1) die("bad hex");
        o[i] = (uint8_t)v;
    }
}

/* The bytes of the kernel the loader copies (its Multiboot header's
   load range), as user/sbin/ditto.c and tools/mkdisk.c read them. */
static bool kernel_bytes(const uint8_t *k, size_t len, size_t *start, size_t *size)
{
    long lim = (long)(len < 8192 ? len : 8192) - 32;
    for (long off = 0; off < lim; off += 4) {
        uint32_t magic = get32(k + off), flags = get32(k + off + 4), check = get32(k + off + 8);
        if (magic != 0x1BADB002u || (uint32_t)(magic + flags + check) != 0) continue;
        if (!(flags & (1u << 16))) return false;
        uint32_t header_addr = get32(k + off + 12), load_addr = get32(k + off + 16), load_end = get32(k + off + 20);
        long s = off - ((long)header_addr - (long)load_addr);
        if (s < 0) return false;
        size_t n = load_end ? (size_t)(load_end - load_addr) : len - (size_t)s;
        if ((size_t)s + n > len) return false;
        *start = (size_t)s, *size = n;
        return true;
    }
    return false;
}

static void genkey(const char *key, const char *pub)
{
    uint8_t seed[32], p[32];
    size_t n;
    uint8_t *old = try_read_file(key, &n);
    if (old) {
        if (n != 64 && n != 65) die("%s: not a key made by mkbundle --genkey", key);
        unhex((char *)old, seed, 32);
        free(old);
    } else {
        if (getrandom(seed, sizeof seed, 0) != (ssize_t)sizeof seed) die_errno("getrandom");
        char h[65];
        hex(seed, 32, h);
        h[64] = '\n';
        int fd = open(key, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) die_errno("%s", key);
        if (write(fd, h, 65) != 65 || close(fd)) die_errno("%s", key);
        printf("mkbundle: made the update signing key %s (keep it; never put it in git)\n", key);
    }
    ed25519_public(p, seed);
    secure_zero(seed, sizeof seed);
    write_file_if_changed(pub, p, 32);
}

static int selftest(void)
{
    static const char *const v[][4] = {
        { "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
          "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
          "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
        { "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
          "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
          "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
    };
    int bad = 0;
    for (int k = 0; k < 2; k++) {
        uint8_t seed[32], pub[32], want[64], sig[64], p[32], m[1];
        size_t ml = strlen(v[k][2]) / 2;
        unhex(v[k][0], seed, 32);
        unhex(v[k][1], pub, 32);
        unhex(v[k][3], want, 64);
        unhex(v[k][2], m, ml);
        ed25519_public(p, seed);
        ed25519_sign(sig, m, ml, seed);
        bool ok = !memcmp(p, pub, 32) && !memcmp(sig, want, 64) && ed25519_verify(want, m, ml, pub);
        want[10] ^= 4;
        ok = ok && !ed25519_verify(want, m, ml, pub);
        want[10] ^= 4;
        want[63] |= 0x80;      /* S past the group order */
        ok = ok && !ed25519_verify(want, m, ml, pub);
        printf("mkbundle: Ed25519 RFC 8032 test %d: %s\n", k + 1, ok ? "ok" : "FAILED");
        bad += !ok;
    }
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    tool_name = "mkbundle";
    if (argc == 2 && !strcmp(argv[1], "--selftest")) return selftest();
    if (argc == 4 && !strcmp(argv[1], "--genkey")) {
        genkey(argv[2], argv[3]);
        return 0;
    }
    const char *key = NULL, *upd = NULL, *commit = NULL, *when = NULL, *refresh = NULL, *fat = NULL, *out = NULL;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *a = argv[i], *v = argv[i + 1];
        if (!strcmp(a, "--key")) key = v;
        else if (!strcmp(a, "--update")) upd = v;
        else if (!strcmp(a, "--commit")) commit = v;
        else if (!strcmp(a, "--time")) when = v;
        else if (!strcmp(a, "--refresh")) refresh = v;
        else if (!strcmp(a, "--fat")) fat = v;
        else if (!strcmp(a, "-o")) out = v;
        else die("unknown option %s", a);
    }
    if (!key || !upd || !commit || !when || !out)
        die("usage: mkbundle --key KEY --update IMG --commit HASH --time UNIX [--refresh FILE] [--fat IMG] -o DIR");
    for (const char *c = commit; *c; c++)
        if (!(*c >= '0' && *c <= '9') && !(*c >= 'a' && *c <= 'z') && *c != '-' && *c != '+') die("bad commit %s", commit);

    size_t n;
    uint8_t *img = read_file(upd, &n);
    if (n < 4096 || memcmp(img, DITTO_UPD_MAGIC, 8)) die("%s: not an update file (mkupdate)", upd);
    char label[DITTO_E_NAME_MAX + 1] = { 0 };
    memcpy(label, img + DITTO_UPD_LABEL, DITTO_E_NAME_MAX);
    uint32_t kcrc = 0, icrc = 0;
    size_t kbytes = 0, ibytes = 0;
    bool have_k = false, have_i = false;
    for (uint32_t i = 0; i < get32(img + DITTO_UPD_COUNT) && i < DITTO_UPD_MAX_ITEMS; i++) {
        const uint8_t *e = img + DITTO_UPD_ITEMS + i * DITTO_UPD_ITEM_SIZE;
        uint64_t off = get64(e + DITTO_UPD_I_OFFSET), size = get64(e + DITTO_UPD_I_SIZE);
        if (off + size > n) die("%s: cut short", upd);
        if (!strncmp((const char *)e, "kernel", 16)) {
            size_t s, len;
            if (!kernel_bytes(img + off, size, &s, &len)) die("%s: the kernel has no Multiboot header", upd);
            kcrc = crc32_of(img + off + s, len), kbytes = len, have_k = true;
        } else if (!strncmp((const char *)e, "initrd", 16)) {
            icrc = crc32_of(img + off, size), ibytes = size, have_i = true;
        }
    }
    if (!have_k || !have_i) die("%s: no kernel or no initramfs", upd);

    uint8_t sha[32];
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, img, n);
    sha256_final(&c, sha);
    char sh[65];
    hex(sha, 32, sh);

    struct buf m = { 0 };
    char line[512];
    snprintf(line, sizeof line, "ditto-update 1\nlabel %s\ncommit %s\ntime %s\nkernel %08x %zu\ninitrd %08x %zu\n"
             "file UPDATE.IMG %zu %s\n", label, commit, when, kcrc, kbytes, icrc, ibytes, n, sh);
    buf_adds(&m, line);
    if (refresh) {
        size_t rn;
        char *r = (char *)read_file(refresh, &rn);
        r = xrealloc(r, rn + 1);
        r[rn] = 0;
        for (char *l = strtok(r, "\n"); l; l = strtok(NULL, "\n")) {
            while (*l == ' ') l++;
            if (!*l || *l == '#') continue;
            snprintf(line, sizeof line, "refresh %s\n", l);
            buf_adds(&m, line);
        }
        free(r);
    }

    size_t kn;
    uint8_t *k = read_file(key, &kn), seed[32], sig[64];
    if (kn != 64 && kn != 65) die("%s: not a key made by mkbundle --genkey", key);
    unhex((char *)k, seed, 32);
    secure_zero(k, kn);
    free(k);
    ed25519_sign(sig, m.data, m.len, seed);
    secure_zero(seed, sizeof seed);
    char sigh[130];
    hex(sig, 64, sigh);
    sigh[128] = '\n';
    sigh[129] = 0;

    mkdir(out, 0755);
    char *p = xasprintf("%s/UPDATE.IMG", out);
    write_file(p, img, n);
    free(p);
    p = xasprintf("%s/MANIFEST", out);
    write_file(p, m.data, m.len);
    free(p);
    p = xasprintf("%s/MANIFEST.SIG", out);
    write_file(p, sigh, 129);
    free(p);
    if (fat) {
        struct fat32_file files[] = {
            { "MANIFEST", m.data, m.len },
            { "MANIFEST.SIG", (uint8_t *)sigh, 129 },
            { "UPDATE.IMG", img, n },
        };
        size_t size = (n + m.len + 64 * 1024 * 1024) / (1024 * 1024) * (1024 * 1024);
        if (size < 40u << 20) size = 40u << 20;
        uint8_t *f = make_fat32(size, files, 3, "DITTOUPD", 0, 0x44555044);
        write_file(fat, f, size);
        free(f);
    }
    printf("mkbundle: %s: %s, commit %s, %zu KiB, signed\n", out, label, commit, n / 1024);
    buf_free(&m);
    free(img);
    return 0;
}
