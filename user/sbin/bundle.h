/*
 * bundle.h: finding a new Ditto while Ditto runs (included by ditto.c).
 *
 *   sudo ditto update            find, download, check, install, ask
 *   ditto update --find          find and check only: is there a newer one?
 *   ... --later / --reboot       do not ask: leave the reboot for later,
 *                                or reboot when it is in place
 *   ... --force                  install a bundle older than this Ditto
 *
 * A bundle (tools/mkbundle.c) is three files: UPDATE.IMG (the update file
 * ditto.c installs), MANIFEST (text: what it is, with the SHA-256 and size
 * of UPDATE.IMG) and MANIFEST.SIG (the Ed25519 signature of MANIFEST,
 * by the key whose public half this image carries at
 * /lib/ditto/update-key.pub).  Without a SOURCE, ditto update looks, in
 * this order,
 *
 *   1. at the disks, for an update file attached as a whole disk (QEMU's
 *      -drive file=ditto-update.img: tools/dist/run.sh update);
 *   2. on FAT and exFAT file systems (a USB stick): those mounted, then
 *      those not mounted, which it mounts read-only at
 *      /run/ditto/update/usb for as long as it needs them; a bundle is a
 *      folder ditto-update/ (make update-usb puts it there) or the three
 *      files at the top;
 *   3. at the update servers: each url= line of /etc/ditto/update.conf,
 *      else http://10.0.2.2:8790/, which is the build machine's
 *      127.0.0.1:8790 as QEMU's user network shows it (make update-serve).
 *
 * Before anything is written, a bundle must pass, in order: the
 * signature of MANIFEST; its format; not older than this Ditto (the
 * commit time in /lib/ditto/build), so an old signed bundle cannot be
 * replayed; not the Ditto already on the disk (the boot menu's CRC-32 of
 * the kernel and the initramfs against the manifest's, with no download
 * when they match); the size and SHA-256 of UPDATE.IMG (downloaded to
 * /var/cache/ditto-update first, never straight onto the disk); and then
 * every SHA-256 inside it, as for any update file.  A refusal at any step
 * changes nothing on the disk.
 *
 * What it is doing is kept in /run/ditto/update/status (key=value lines:
 * state, source, label, commit, progress, error, refresh, and the pid of
 * the ditto update that wrote it), written whole
 * and renamed into place, so that Settings (user/settings/registry.c)
 * shows the same as the command without doing any of it itself.  States:
 * checking, downloading, verifying, installing, ready (in place: the next
 * boot starts it), latest, found (--find), error.
 *
 * Only the boot image changes: the kernel and Ditto's own programs are one
 * tested unit (the image lives in memory at /run/ditto/system while Ditto
 * runs) and switch together at the next boot, so nothing running is
 * disturbed and no open window closes.  Linux programs (pkg) are the
 * disk's and change at once when pkg changes them.
 *
 * SPDX-License-Identifier: MIT
 */

/* Messages and paths are cut at their buffers like everywhere else; the
   warning only says that they could be. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#define UPD_RUN     "/run/ditto/update"
#define UPD_STATUS  UPD_RUN "/status"
#define UPD_USB     UPD_RUN "/usb"
#define UPD_CACHE   "/var/cache/ditto-update"
#define UPD_CONF    "/etc/ditto/update.conf"
#define UPD_DEFAULT_URL "http://10.0.2.2:8790/"

/* ---- the status file ---- */

static struct {
    bool on;
    char state[16], source[256], label[DITTO_E_NAME_MAX], commit[80], error[600], refresh[200];
    int progress;
} st;

static void mkdirs(const char *path, int mode)
{
    char p[512];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, (mode_t)mode);
            *s = '/';
        }
    mkdir(p, (mode_t)mode);
}

static void status_write(void)
{
    if (!st.on) return;
    mkdirs(UPD_RUN, 0755);
    char tmp[] = UPD_RUN "/status.new";
    FILE *f = fopen(tmp, "we");
    if (!f) return;
    fprintf(f, "state=%s\nsource=%s\nlabel=%s\ncommit=%s\nprogress=%d\nerror=%s\nrefresh=%s\ntime=%lld\npid=%d\n",
            st.state, st.source, st.label, st.commit, st.progress, st.error, st.refresh, (long long)time(NULL), (int)getpid());
    if (fclose(f) == 0) rename(tmp, UPD_STATUS);
}

static void status_set(const char *state, int progress)
{
    snprintf(st.state, sizeof st.state, "%s", state);
    st.progress = progress;
    if (strcmp(state, "error")) st.error[0] = 0;
    status_write();
}

/* fail() lands here first: the last error, one line */
static void status_fail(const char *msg)
{
    if (!st.on) return;
    snprintf(st.error, sizeof st.error, "%s", msg);
    for (char *c = st.error; *c; c++)
        if (*c == '\n') *c = ' ';
    snprintf(st.state, sizeof st.state, "error");
    status_write();
}

/* ---- this Ditto ---- */

struct build { char commit[80]; long long time; };

static void this_build(struct build *b)
{
    memset(b, 0, sizeof *b);
    snprintf(b->commit, sizeof b->commit, "unknown");
    static const char *const at[] = { "/run/ditto/system/lib/ditto/build", "/usr/lib/ditto/build", "/lib/ditto/build" };
    for (int i = 0; i < 3; i++) {
        FILE *f = fopen(at[i], "re");
        if (!f) continue;
        char l[160];
        while (fgets(l, sizeof l, f)) {
            l[strcspn(l, "\n")] = 0;
            if (!strncmp(l, "commit=", 7)) snprintf(b->commit, sizeof b->commit, "%s", l + 7);
            else if (!strncmp(l, "time=", 5)) b->time = atoll(l + 5);
        }
        fclose(f);
        return;
    }
}

static bool update_key(uint8_t pub[32])
{
    static const char *const at[] = { "/run/ditto/system/lib/ditto/update-key.pub", "/usr/lib/ditto/update-key.pub",
                                      "/lib/ditto/update-key.pub" };
    for (int i = 0; i < 3; i++) {
        size_t n;
        uint8_t *b = read_path(at[i], &n);
        if (!b) continue;
        bool ok = n == 32;
        if (ok) memcpy(pub, b, 32);
        free(b);
        if (ok) return true;
    }
    return false;
}

/* ---- the manifest ---- */

struct manifest {
    char label[DITTO_E_NAME_MAX], commit[80], file[32];
    long long time;
    uint32_t kcrc, icrc;
    uint64_t kbytes, ibytes, size;
    uint8_t sha[32];
    char refresh[200];
};

static bool unhex_n(const char *h, uint8_t *o, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (!h[2 * i] || !h[2 * i + 1] || sscanf(h + 2 * i, "%2x", &v) != 1) return false;
        o[i] = (uint8_t)v;
    }
    return true;
}

/* Check the signature first, then read it.  false with why in err. */
static bool manifest_read(const uint8_t *m, size_t mlen, const uint8_t *sig, size_t slen, struct manifest *out,
                          char *err, size_t errlen)
{
    memset(out, 0, sizeof *out);
    uint8_t pub[32], s[64];
    if (!update_key(pub)) {
        snprintf(err, errlen, "%s", TR("이 Ditto에는 업데이트 서명 키(/lib/ditto/update-key.pub)가 없어 서명을 확인할 수 없습니다",
                                       "this Ditto has no update signing key (/lib/ditto/update-key.pub) to check the signature"));
        return false;
    }
    if (slen < 128 || !unhex_n((const char *)sig, s, 64) || !ed25519_verify(s, m, mlen, pub)) {
        snprintf(err, errlen, "%s", TR("서명이 맞지 않습니다. 이 Ditto를 만든 곳에서 온 업데이트가 아니거나 고쳐졌습니다",
                                       "the signature does not match: the update is not from where this Ditto was built, or was changed"));
        return false;
    }
    char *t = xmalloc(mlen + 1);
    memcpy(t, m, mlen);
    t[mlen] = 0;
    bool head = false, file = false, kern = false, init = false;
    for (char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) {
        char sh[80];
        unsigned long long a, b;
        if (!strcmp(l, "ditto-update 1")) head = true;
        else if (!strncmp(l, "label ", 6)) snprintf(out->label, sizeof out->label, "%s", l + 6);
        else if (!strncmp(l, "commit ", 7)) snprintf(out->commit, sizeof out->commit, "%s", l + 7);
        else if (!strncmp(l, "time ", 5)) out->time = atoll(l + 5);
        else if (sscanf(l, "kernel %x %llu", &out->kcrc, &a) == 2) out->kbytes = a, kern = true;
        else if (sscanf(l, "initrd %x %llu", &out->icrc, &b) == 2) out->ibytes = b, init = true;
        else if (sscanf(l, "file %31s %llu %79s", out->file, &a, sh) == 3 && strlen(sh) == 64 && unhex_n(sh, out->sha, 32))
            out->size = a, file = true;
        else if (!strncmp(l, "refresh ", 8) && strlen(out->refresh) + strlen(l + 8) + 2 < sizeof out->refresh) {
            if (out->refresh[0]) strcat(out->refresh, " ");
            strcat(out->refresh, l + 8);
        }
    }
    free(t);
    if (!head || !file || !kern || !init || strcmp(out->file, "UPDATE.IMG") || out->size > (1ull << 30)) {
        snprintf(err, errlen, "%s", TR("MANIFEST의 형식이 이 Ditto가 아는 것이 아닙니다", "MANIFEST is not in a format this Ditto knows"));
        return false;
    }
    for (char *c = out->label; *c; c++)
        if (*c < ' ' || *c > '~') *c = '?';
    return true;
}

/* The verdict before any download: 1 install, 0 nothing to do (said why),
   -1 refused (err). */
static int manifest_judge(const struct manifest *m, const struct disk *d, bool force, char *err, size_t errlen)
{
    struct build b;
    this_build(&b);
    uint32_t running = booted_serial();
    const struct entry *def = d ? &d->e[d->def] : NULL;
    const struct entry *run = NULL;
    for (uint32_t i = 0; d && i < d->n; i++)
        if (running && d->e[i].serial == running) run = &d->e[i];
    bool is_def = def && d->v2 && def->kernel_crc == m->kcrc && def->initrd_crc == m->icrc &&
                  def->kernel_bytes == m->kbytes && def->initrd_bytes == m->ibytes;
    bool is_run = run && run->kernel_crc == m->kcrc && run->initrd_crc == m->icrc;
    if (!run && !strcmp(b.commit, m->commit)) is_run = true;      /* booted another way: by the commit */
    if (is_run && (is_def || !d)) {
        say(TR("이미 최신입니다: %s (커밋 %.12s)\n", "already up to date: %s (commit %.12s)\n"), m->label, m->commit);
        status_set("latest", 100);
        return 0;
    }
    if (is_def) {
        say(TR("이 판(%s)은 이미 디스크에 넣었습니다. 다시 시작하면 켜집니다\n",
               "this one (%s) is already on the disk; it starts at the next boot\n"),
            m->label);
        status_set("ready", 100);
        return 0;
    }
    if (m->time < b.time && !force) {
        snprintf(err, errlen,
                 TR("%s는 지금 켠 Ditto(커밋 %.12s)보다 오래된 판입니다. 넣지 않았습니다 (꼭 넣으려면 --force)",
                    "%s is older than the running Ditto (commit %.12s); not installed (--force to install it anyway)"),
                 m->label, b.commit);
        return -1;
    }
    return 1;
}

/* ---- downloading ---- */

static const char *fetch_prog(void)
{
    static const char *const at[] = { "/usr/lib/ditto/bin/fetch", "/run/ditto/system/bin/fetch", "/bin/fetch" };
    for (int i = 0; i < 3; i++)
        if (access(at[i], X_OK) == 0) return at[i];
    return "fetch";
}

/* fetch URL into path; while it runs, expect bytes of it (0: unknown) for
   the progress.  false with fetch's own last words in err. */
static bool download(const char *url, const char *path, uint64_t expect, int timeout, char *err, size_t errlen)
{
    char errf[] = UPD_RUN "/fetch.err";
    unlink(path);
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(err, errlen, "fork: %s", ko_strerror(errno));
        return false;
    }
    if (pid == 0) {
        int e = open(errf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (e >= 0) dup2(e, 2);
        if (nul >= 0) dup2(nul, 0), dup2(nul, 1);
        char t[16];
        snprintf(t, sizeof t, "%d", timeout);
        execl(fetch_prog(), "fetch", "-q", "-t", t, "-o", path, url, (char *)NULL);
        _exit(127);
    }
    int last = -1, status = 0;
    bool tty = isatty(1);
    for (;;) {
        pid_t r = waitpid(pid, &status, expect ? WNOHANG : 0);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) break;
        struct stat sb;
        if (expect && stat(path, &sb) == 0) {
            int pc = (int)((uint64_t)sb.st_size * 100 / expect);
            if (pc > 100) pc = 100;
            if (pc != last) {
                if (tty) say(TR("\r  받는 중 %3d%% (%llu / %llu MiB)", "\r  downloading %3d%% (%llu / %llu MiB)"), pc,
                             (unsigned long long)(sb.st_size >> 20), (unsigned long long)(expect >> 20));
                else if (pc / 25 != last / 25) say(TR("  받는 중 %d%%\n", "  downloading %d%%\n"), pc);
                st.progress = pc;
                status_write();
                last = pc;
            }
        }
        if (expect) usleep(250000);
    }
    if (tty && expect) say("\n");
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    char msg[400] = "";
    size_t n;
    uint8_t *b = read_path(errf, &n);
    if (b) {
        /* the last line fetch wrote */
        while (n && (b[n - 1] == '\n' || b[n - 1] == '\r')) n--;
        size_t s = n;
        while (s && b[s - 1] != '\n') s--;
        snprintf(msg, sizeof msg, "%.*s", (int)(n - s), (char *)b + s);
        free(b);
    }
    if (!msg[0]) snprintf(msg, sizeof msg, TR("fetch가 %d로 끝났습니다", "fetch exited with %d"), WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    snprintf(err, errlen, "%s", msg);
    unlink(path);
    return false;
}

/* Check UPDATE.IMG against the manifest: size, then SHA-256. */
static bool image_matches(const char *path, const struct manifest *m, char *err, size_t errlen)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat sb;
    if (fd < 0 || fstat(fd, &sb) < 0) {
        snprintf(err, errlen, "%s: %s", path, ko_strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    if ((uint64_t)sb.st_size != m->size) {
        snprintf(err, errlen, TR("UPDATE.IMG의 크기가 MANIFEST와 다릅니다 (%llu, %llu바이트여야 함). 덜 받아졌거나 다른 파일입니다",
                                 "UPDATE.IMG has the wrong size (%llu, not %llu bytes): incomplete or another file"),
                 (unsigned long long)sb.st_size, (unsigned long long)m->size);
        close(fd);
        return false;
    }
    sha256_ctx c;
    sha256_init(&c);
    uint8_t *buf = xmalloc(1 << 20), h[32];
    ssize_t r;
    while ((r = read(fd, buf, 1 << 20)) > 0) sha256_update(&c, buf, (size_t)r);
    close(fd);
    free(buf);
    sha256_final(&c, h);
    if (r < 0 || memcmp(h, m->sha, 32)) {
        snprintf(err, errlen, "%s", TR("UPDATE.IMG의 SHA-256이 MANIFEST와 다릅니다. 파일이 망가졌습니다",
                                       "the SHA-256 of UPDATE.IMG does not match MANIFEST: the file is damaged"));
        return false;
    }
    return true;
}

/* ---- where bundles are ---- */

/* A bundle in a folder (a USB stick's): 1 found (img set to its
   UPDATE.IMG, m read), 0 none there, -1 refused (err). */
static int bundle_in_dir(const char *dir, struct manifest *m, char *img, size_t ilen, char *err, size_t errlen)
{
    static const char *const sub[] = { "ditto-update", "DITTO-UPDATE", "DITTOUPD", "" };
    static const char *const man[] = { "MANIFEST", "manifest" };
    static const char *const sig[] = { "MANIFEST.SIG", "manifest.sig" };
    static const char *const upd[] = { "UPDATE.IMG", "update.img" };
    for (int i = 0; i < 4; i++)
        for (int c = 0; c < 2; c++) {
            char p[600], q[600];
            snprintf(p, sizeof p, "%s%s%s/%s", dir, sub[i][0] ? "/" : "", sub[i], man[c]);
            size_t mn, sn;
            uint8_t *mb = read_path(p, &mn);
            if (!mb) continue;
            snprintf(q, sizeof q, "%s%s%s/%s", dir, sub[i][0] ? "/" : "", sub[i], sig[c]);
            uint8_t *sb = read_path(q, &sn);
            int rc = -1;
            if (!sb) snprintf(err, errlen, TR("%s: MANIFEST.SIG가 없습니다", "%s: no MANIFEST.SIG"), p);
            else if (manifest_read(mb, mn, sb, sn, m, err, errlen)) {
                snprintf(img, ilen, "%s%s%s/%s", dir, sub[i][0] ? "/" : "", sub[i], upd[c]);
                rc = 1;
            }
            free(mb);
            free(sb);
            return rc;
        }
    return 0;
}

static bool is_mounted_dev(const char *dev)
{
    char dir[256];
    return mounted_dir(dev, dir, sizeof dir);
}

/* A FAT or exFAT file system's first sector? Its mount type, or NULL. */
static const char *fat_type(const char *dev)
{
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    uint8_t b[SECTOR];
    bool ok = pread(fd, b, SECTOR, 0) == SECTOR;
    close(fd);
    if (!ok || b[510] != 0x55 || b[511] != 0xAA) return NULL;
    if (!memcmp(b + 3, "EXFAT   ", 8)) return "exfat";
    if (!memcmp(b + 82, "FAT32   ", 8) || !memcmp(b + 54, "FAT1", 4)) return "vfat";
    return NULL;
}

static bool usb_mounted;
static void usb_release(void)
{
    if (usb_mounted) umount(UPD_USB);
    usb_mounted = false;
}

/* The FAT and exFAT file systems for a bundle. */
static int find_usb(const char *root_dev, struct manifest *m, char *img, size_t ilen, char *where, size_t wlen,
                    char *err, size_t errlen)
{
    /* those mounted */
    FILE *f = fopen("/proc/mounts", "re");
    char line[1024];
    while (f && fgets(line, sizeof line, f)) {
        char dev[256], dir[512], type[32];
        if (sscanf(line, "%255s %511s %31s", dev, dir, type) != 3) continue;
        if (strcmp(type, "vfat") && strcmp(type, "msdos") && strcmp(type, "exfat") && strcmp(type, "fat")) continue;
        if (!strcmp(dir, ESP_DIR)) continue;
        int rc = bundle_in_dir(dir, m, img, ilen, err, errlen);
        if (rc) {
            snprintf(where, wlen, "%s (%s)", dir, dev);
            fclose(f);
            return rc;
        }
    }
    if (f) fclose(f);
    /* those not mounted: partitions and whole disks, not the root disk's */
    DIR *d = opendir("/dev");
    struct dirent *e;
    size_t rl = strlen(root_dev);
    while (d && (e = readdir(d))) {
        const char *n = e->d_name;
        if (strncmp(n, "vd", 2) && strncmp(n, "sd", 2) && strncmp(n, "nvme", 4) && strncmp(n, "mmcblk", 6)) continue;
        char dev[80];
        snprintf(dev, sizeof dev, "/dev/%.60s", n);
        if (!strncmp(dev, root_dev, rl)) continue;
        const char *type = fat_type(dev);
        if (!type || is_mounted_dev(dev)) continue;
        mkdirs(UPD_USB, 0755);
        if (mount(dev, UPD_USB, type, MS_RDONLY, NULL) < 0) continue;
        usb_mounted = true;
        int rc = bundle_in_dir(UPD_USB, m, img, ilen, err, errlen);
        if (rc) {
            snprintf(where, wlen, "%s", dev);
            closedir(d);
            return rc;
        }
        usb_release();
    }
    if (d) closedir(d);
    return 0;
}

/* The servers: url= lines of the config, else the build machine's. */
static int server_urls(char urls[][256], int max)
{
    int n = 0;
    FILE *f = fopen(UPD_CONF, "re");
    char l[300];
    while (f && n < max && fgets(l, sizeof l, f)) {
        l[strcspn(l, "\r\n")] = 0;
        char *v = l;
        while (*v == ' ') v++;
        if (strncmp(v, "url", 3)) continue;
        v += 3;
        while (*v == ' ') v++;
        if (*v != '=') continue;
        v++;
        while (*v == ' ') v++;
        if (!*v) continue;
        snprintf(urls[n++], 256, "%s%s", v, v[strlen(v) - 1] == '/' ? "" : "/");
    }
    if (f) fclose(f);
    if (!n) snprintf(urls[n++], 256, "%s", UPD_DEFAULT_URL);
    return n;
}

/* One server: its manifest.  1 found, -1 not reached or refused (err). */
static int bundle_at(const char *url, struct manifest *m, char *err, size_t errlen)
{
    char u[320], mp[] = UPD_RUN "/MANIFEST", sp[] = UPD_RUN "/MANIFEST.SIG", why[400];
    snprintf(u, sizeof u, "%sMANIFEST", url);
    if (!download(u, mp, 0, 15, why, sizeof why)) {
        snprintf(err, errlen, TR("업데이트 서버 %s 에 닿지 않습니다: %s", "cannot reach the update server %s: %s"), url, why);
        return -1;
    }
    snprintf(u, sizeof u, "%sMANIFEST.SIG", url);
    if (!download(u, sp, 0, 15, why, sizeof why)) {
        snprintf(err, errlen, TR("%s 에 MANIFEST.SIG가 없습니다: %s", "%s has no MANIFEST.SIG: %s"), url, why);
        return -1;
    }
    size_t mn, sn;
    uint8_t *mb = read_path(mp, &mn), *sb = read_path(sp, &sn);
    int rc = mb && sb && manifest_read(mb, mn, sb, sn, m, err, errlen) ? 1 : -1;
    free(mb);
    free(sb);
    return rc;
}

/* What the new image will put on the disk at its first boot. */
static void say_refresh(const struct manifest *m)
{
    if (!m->refresh[0] || access("/usr/bin/apt-get", X_OK)) return;
    char missing[200] = "", names[200];
    snprintf(names, sizeof names, "%s", m->refresh);
    for (char *p = strtok(names, " "); p; p = strtok(NULL, " ")) {
        char f[300];
        snprintf(f, sizeof f, "/var/lib/dpkg/info/%s.list", p);
        char g[300];
        snprintf(g, sizeof g, "/var/lib/dpkg/info/%s:amd64.list", p);
        if (access(f, F_OK) && access(g, F_OK) && strlen(missing) + strlen(p) + 2 < sizeof missing) {
            if (missing[0]) strcat(missing, " ");
            strcat(missing, p);
        }
    }
    snprintf(st.refresh, sizeof st.refresh, "%s", missing);
    if (missing[0])
        say(TR("  새 판은 처음 켤 때 디스크에 없는 Ditto 꾸러미를 인터넷에서 깝니다: %s\n",
               "  at its first boot the new one installs Ditto's packages this disk lacks: %s\n"),
            missing);
}

static void reboot_now(void)
{
    say("%s", TR("다시 시작합니다...\n", "restarting...\n"));
    sync();
    static const char *const at[] = { "/usr/lib/ditto/bin/reboot", "/run/ditto/system/bin/reboot", "/bin/reboot" };
    for (int i = 0; i < 3; i++)
        if (access(at[i], X_OK) == 0) execl(at[i], "reboot", (char *)NULL);
    execlp("reboot", "reboot", (char *)NULL);
    fail("reboot: %s", ko_strerror(errno));
}

enum { ASK, LATER, REBOOT };

/* sudo ditto update with no SOURCE.  find_only: --find. */
static int update_find(const char *disk, bool find_only, bool force, int then)
{
    st.on = true;
    atexit(usb_release);
    status_set("checking", 0);
    say("%s", TR("새 Ditto를 찾습니다...\n", "looking for a new Ditto...\n"));
    struct disk d;
    open_disk(&d, disk, !find_only);
    struct source s;
    char err[700] = "";

    /* 1. an update file attached as a disk, as before */
    if (attached_update(disk, &s)) {
        snprintf(st.source, sizeof st.source, "%s", s.where);
        snprintf(st.label, sizeof st.label, "%s", s.label);
        say(TR("%s: %s (SHA-256 모두 맞음, 서명 없는 업데이트 디스크)\n", "%s: %s (every SHA-256 matches; an unsigned update disk)\n"),
            s.where, s.label);
        if (find_only) {
            status_set("found", 0);
            return 0;
        }
        status_set("installing", 0);
        if (update(&d, &s) == 3) {
            status_set("latest", 100);
            return 0;
        }
        goto done;
    }

    /* 2. a USB stick, 3. the servers */
    struct manifest m;
    char img[600] = "", where[320] = "", notes[1400] = "";
    int rc = find_usb(disk, &m, img, sizeof img, where, sizeof where, err, sizeof err);
    bool remote = false;
    if (rc < 0) fail("%s: %s", where[0] ? where : "USB", err);
    if (!rc) {
        snprintf(notes, sizeof notes, "%s", TR("  - USB 메모리(FAT, exFAT): ditto-update 폴더가 있는 것이 없습니다\n",
                                               "  - USB sticks (FAT, exFAT): none with a ditto-update folder\n"));
        char urls[8][256];
        int nu = server_urls(urls, 8);
        for (int i = 0; i < nu && rc <= 0; i++) {
            say(TR("  %s 에 묻습니다\n", "  asking %s\n"), urls[i]);
            rc = bundle_at(urls[i], &m, err, sizeof err);
            if (rc > 0) {
                snprintf(where, sizeof where, "%s", urls[i]);
                remote = true;
            } else {
                size_t nl = strlen(notes);
                snprintf(notes + nl, sizeof notes - nl, "  - %s\n", err);
                /* a server that answered with a bad bundle: stop at once */
                if (strstr(err, TR("서명", "signature")) || strstr(err, "MANIFEST")) fail("%s", err);
            }
        }
    }
    if (rc <= 0) {
        notes[strlen(notes) ? strlen(notes) - 1 : 0] = 0;
        fail(TR("새 판을 찾지 못했습니다:\n%s\n  (노트북에서 make update-serve를 켰는지, 또는 USB에 make update-usb로 넣었는지 확인하세요)",
                "no new Ditto found:\n%s\n  (is make update-serve running on the build machine, or a stick made with make update-usb attached?)"),
             notes);
    }
    snprintf(st.source, sizeof st.source, "%s", where);
    snprintf(st.label, sizeof st.label, "%s", m.label);
    snprintf(st.commit, sizeof st.commit, "%s", m.commit);
    say(TR("%s 에서 찾았습니다: %s (커밋 %.12s, %llu MiB, 서명 맞음)\n", "found at %s: %s (commit %.12s, %llu MiB, signature good)\n"),
        where, m.label, m.commit, (unsigned long long)(m.size >> 20));
    int j = manifest_judge(&m, &d, force, err, sizeof err);
    if (j < 0) fail("%s", err);
    if (j == 0) {
        usb_release();
        return 0;
    }
    if (find_only) {
        say("%s", TR("새 판이 있습니다. 넣으려면: sudo ditto update\n", "a new Ditto is there; to install it: sudo ditto update\n"));
        status_set("found", 0);
        usb_release();
        return 0;
    }

    if (remote) {
        mkdirs(UPD_CACHE, 0755);
        struct statvfs vf;
        if (statvfs(UPD_CACHE, &vf) == 0 && (uint64_t)vf.f_bavail * vf.f_frsize < m.size + (16u << 20))
            fail(TR("%s에 받을 자리(%llu MiB)가 없습니다", "no room in %s for the download (%llu MiB)"), UPD_CACHE,
                 (unsigned long long)(m.size >> 20) + 16);
        snprintf(img, sizeof img, "%s/UPDATE.IMG", UPD_CACHE);
        char part[640], u[320];
        snprintf(part, sizeof part, "%s.part", img);
        snprintf(u, sizeof u, "%sUPDATE.IMG", where);
        status_set("downloading", 0);
        if (!download(u, part, m.size, 120, err, sizeof err))
            fail(TR("UPDATE.IMG를 받지 못했습니다: %s", "could not download UPDATE.IMG: %s"), err);
        if (rename(part, img) < 0) fail("%s: %s", img, ko_strerror(errno));
    }
    status_set("verifying", 100);
    say("%s", TR("  확인하는 중 (크기, SHA-256)\n", "  checking (size, SHA-256)\n"));
    if (!image_matches(img, &m, err, sizeof err)) {
        if (remote) unlink(img);
        fail("%s", err);
    }
    load_source(img, NULL, &s);
    snprintf(s.where, sizeof s.where, "%s", where);
    usb_release();
    say(TR("%s: %s (서명과 SHA-256 모두 맞음)\n", "%s: %s (signature and every SHA-256 match)\n"), where, s.label);
    status_set("installing", 0);
    int u = update(&d, &s);
    if (remote) unlink(img);
    if (u == 3) {
        status_set("latest", 100);
        return 0;
    }
    say_refresh(&m);
done:
    status_set("ready", 100);
    say("%s", TR("열린 창과 프로그램은 그대로입니다. 새 커널과 Ditto의 프로그램은 다시 시작하면 함께 켜집니다.\n",
                 "open windows and programs stay as they are; the new kernel and Ditto's programs start together at the next boot.\n"));
    if (then == REBOOT) reboot_now();
    if (then == ASK && isatty(0)) {
        say("%s", TR("지금 다시 시작할까요? [y/N] ", "restart now? [y/N] "));
        char a[32] = "";
        if (fgets(a, sizeof a, stdin) && (a[0] == 'y' || a[0] == 'Y' || !strncmp(a, "예", 3) || !strncmp(a, "ㅇ", 3)))
            reboot_now();
    }
    say("%s", TR("나중에: 다음에 켤 때 새 판으로 켜집니다.\n", "later: the next boot starts the new one.\n"));
    return 0;
}
