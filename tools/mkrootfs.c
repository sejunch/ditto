/*
 * mkrootfs: an ext4 disk image holding a small Ubuntu, taken from this
 * machine.
 *
 *   mkrootfs OUT.img [SIZE_MB] [--with-gcc] [--with-x] [--firefox=TAR] [--node=DIR] [--deb=FILE...]
 *            [--with=PKG,...] [--only=PKG,...] [--tree]
 *
 * The build host's own Debian or Ubuntu packages are copied, file by file
 * (as `dpkg -L` lists them, without manuals and translations), together
 * with every shared library their programs load (found with ldd), into a
 * staging tree laid out like Ubuntu's (/bin, /lib and /sbin pointing into
 * /usr).  A few files under /etc are written fresh; ldconfig builds the
 * library cache for the new root; mkfs.ext4 -d turns the tree into the
 * image.  Nothing is changed on the host.
 *
 * The programs are the distribution's own builds, unmodified: Ditto runs
 * them through its Linux system call layer after
 *
 *   mount /dev/vda /mnt
 *   mount --bind /dev /mnt/dev
 *   mount -t proc proc /mnt/proc
 *   chroot /mnt /bin/bash
 *
 * --firefox=TAR unpacks Mozilla's own Linux build (firefox-*.tar.xz, as
 * download.mozilla.org gives it) into /opt/firefox, links
 * /usr/bin/firefox to it, and copies the libraries it loads (GTK, X,
 * ALSA, D-Bus...) from the host like any other program.
 *
 * --deb=FILE (any number of times) unpacks a Debian package that this
 * machine does not have (Xwayland, for the tests) into the root, and
 * copies the host libraries its programs load; dpkg's record leaves it out.
 *
 * FISH_DEBS (in the environment: files separated by spaces) are unpacked
 * like --deb; the Makefile fetches fish, Ditto's login shell, that way
 * (a file that is missing is skipped).
 *
 * --with=PKG,... adds more of this machine's packages (and what they
 * depend on); --only=PKG,... takes just those, in place of the usual
 * set.  --tree leaves the staging tree itself at OUT (a new folder)
 * instead of making an image: tools/aurtest.c packs one into a tarball.
 *
 * --node=DIR copies a Node.js folder (bin/node, lib/node_modules with the
 * npm packages installed in it) into /opt/node and links its programs
 * from /usr/bin.
 *
 * The image is for testing and trying Ditto; it is not part of Ditto and
 * is not distributed with it (the packages keep their own licences, which
 * the image carries under /usr/share/doc/STAR/copyright).
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *const PACKAGES[] = {
    /* the base */
    "libc6", "libgcc-s1", "libstdc++6", "bash", "dash", "coreutils", "grep", "sed", "mawk", "findutils",
    "tar", "gzip", "xz-utils", "bzip2", "diffutils", "less", "ncurses-base", "ncurses-bin",
    "procps", "util-linux", "file", "libmagic1t64", "libmagic-mgc", "bc", "jq", "nano",
    "vim", "vim-runtime", "vim-common",
    /* languages and tools */
    "python3", "python3-minimal", "python3.12", "python3.12-minimal", "libpython3.12-minimal",
    "libpython3.12-stdlib", "perl", "perl-base", "perl-modules-5.38", "libperl5.38t64",
    "git", "make", NULL,
};
/* Installing more: apt and dpkg, so `pkg install` (rootfs/bin/pkg) brings
   in packages from the archive this disk's packages came from. */
static const char *const APT[] = {
    "apt", "libapt-pkg6.0t64", "dpkg", "debconf", "gpgv", "debianutils", "ubuntu-keyring", "libc-bin", NULL,
};
static const char *const GCC[] = {
    "gcc", "gcc-13", "gcc-13-x86-64-linux-gnu", "cpp", "cpp-13", "cpp-13-x86-64-linux-gnu",
    "binutils", "binutils-x86-64-linux-gnu", "binutils-common", "libbinutils", "libsframe1",
    "libctf0", "libctf-nobfd0", "libgprofng0", "libc6-dev", "libc-dev-bin", "libgcc-13-dev",
    "linux-libc-dev", "libcrypt-dev", "libisl23", "libmpc3", "libmpfr6", "libgmp10", "libzstd1", NULL,
};
/* An X server with no screen of its own (Xvfb draws into memory, or into
   a file with -fbdir) and a few X programs to try on it. */
static const char *const X11[] = {
    "xvfb", "xserver-common", "x11-xkb-utils", "xkb-data", "xauth", "xfonts-encodings",
    "xfonts-utils", "xfonts-scalable", "imagemagick", "imagemagick-6.q16", "imagemagick-6-common",
    "libmagickcore-6.q16-7t64", "libmagickwand-6.q16-7t64",
    /* GTK 3 with what it loads at run time (themes, icons, fonts, schemas) */
    "libgtk-3-0t64", "libgtk-3-common", "adwaita-icon-theme", "hicolor-icon-theme", "fontconfig",
    "fontconfig-config", "fonts-dejavu-core", "fonts-dejavu-mono", "libglib2.0-0t64", "libglib2.0-data",
    "gsettings-desktop-schemas", "shared-mime-info", "libgdk-pixbuf-2.0-0", "libgdk-pixbuf2.0-common",
    /* the X server for X programs (Steam): Xwayland, inside Ditto's Wayland,
       when this machine has it; otherwise `pkg install` brings it */
    "xwayland",
    /* a font with Hangul, so Korean pages and labels show */
    "fonts-wqy-zenhei", NULL,
};
/* apt's package cache: see dpkg_database(). */
#define APT_CACHE_CONF "APT::Cache-Start \"209715200\";\nAPT::Cache-Grow \"16777216\";\n"

static const char *const SKIP[] = {
    "/usr/share/doc/", "/usr/share/man/", "/usr/share/info/", "/usr/share/locale/",
    "/usr/share/lintian/", "/usr/share/bug/", "/usr/share/menu/", NULL,
};
#define KEEP_DOC "/copyright"

static const char *const ETC[][2] = {
    {"passwd", "root:x:0:0:root:/root:/bin/bash\nnobody:x:65534:65534:nobody:/nonexistent:/usr/sbin/nologin\n"},
    /* Debian's static system groups (base-passwd), whose numbers packages
       count on: files keep them (keep_owner).  Not uucp: its 10 is Ditto's
       wheel (rootfs/etc/group). */
    {"group", "root:x:0:\ndaemon:x:1:\nbin:x:2:\nsys:x:3:\nadm:x:4:\ntty:x:5:\ndisk:x:6:\nlp:x:7:\nmail:x:8:\n"
              "news:x:9:\nman:x:12:\nproxy:x:13:\nkmem:x:15:\ndialout:x:20:\nfax:x:21:\nvoice:x:22:\n"
              "cdrom:x:24:\nfloppy:x:25:\ntape:x:26:\nsudo:x:27:\naudio:x:29:\ndip:x:30:\nwww-data:x:33:\n"
              "backup:x:34:\noperator:x:37:\nlist:x:38:\nirc:x:39:\nsrc:x:40:\nshadow:x:42:\nutmp:x:43:\nvideo:x:44:\n"
              "sasl:x:45:\nplugdev:x:46:\nstaff:x:50:\ngames:x:60:\nusers:x:100:\nnogroup:x:65534:\n"},
    {"hostname", "ditto\n"},
    {"hosts", "127.0.0.1 localhost ditto\n"},
    {"nsswitch.conf", "passwd: files\ngroup: files\nhosts: files dns\n"},
    {"profile", "export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin\n"
                "export LANG=C.UTF-8 TERM=${TERM:-linux}\n"
                "[ -n \"$BASH_VERSION\" ] && PS1='\\u@ditto:\\w\\$ '\n"},
    {"bash.bashrc", "[ -z \"$PS1\" ] && return\nPS1='\\u@ditto:\\w\\$ '\n"},
    {"ld.so.conf", "include /etc/ld.so.conf.d/*.conf\n"},
    {"shells", "/bin/sh\n/bin/bash\n/usr/bin/bash\n"},
    /* What the disk says it is: Ditto.  The packages are still the build
       host's (ID_LIKE and the codename keep tools that ask working), and
       each one's copyright file stays under /usr/share/doc, shown by
       `notices`. */
    {"lsb-release", "DISTRIB_ID=Ditto\nDISTRIB_RELEASE=2026.12\nDISTRIB_DESCRIPTION=\"Ditto\"\n"},
    {"issue", "Ditto \\n \\l\n\n"},
    {"issue.net", "Ditto\n"},
};

/* ---- a set (and map) of strings ---- */

struct strmap {
    char **keys;
    char **vals;
    size_t cap, n;
};

static uint64_t hash(const char *s)
{
    uint64_t h = 1469598103934665603ull;
    while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211ull;
    return h;
}

static size_t map_slot(const struct strmap *m, const char *k)
{
    size_t i = hash(k) & (m->cap - 1);
    while (m->keys[i] && strcmp(m->keys[i], k)) i = (i + 1) & (m->cap - 1);
    return i;
}

static char *map_get(const struct strmap *m, const char *k)
{
    if (!m->cap) return NULL;
    size_t i = map_slot(m, k);
    return m->keys[i] ? (m->vals ? m->vals[i] : m->keys[i]) : NULL;
}

static bool map_has(const struct strmap *m, const char *k) { return m->cap && m->keys[map_slot(m, k)]; }

/* Add k (with v, for a map) unless it is there; true when added. */
static bool map_put(struct strmap *m, const char *k, const char *v)
{
    if ((m->n + 1) * 2 > m->cap) {
        struct strmap g = {xcalloc(m->cap ? m->cap * 2 : 1024, sizeof(char *)), NULL, m->cap ? m->cap * 2 : 1024, 0};
        if (v || m->vals) g.vals = xcalloc(g.cap, sizeof(char *));
        for (size_t i = 0; i < m->cap; i++) {
            if (!m->keys[i]) continue;
            size_t j = map_slot(&g, m->keys[i]);
            g.keys[j] = m->keys[i];
            if (g.vals) g.vals[j] = m->vals[i];
            g.n++;
        }
        free(m->keys);
        free(m->vals);
        *m = g;
    }
    size_t i = map_slot(m, k);
    if (m->keys[i]) return false;
    m->keys[i] = xstrdup(k);
    if (m->vals) m->vals[i] = v ? xstrdup(v) : NULL;
    m->n++;
    return true;
}

/* A list of strings in order. */
struct strlist {
    char **v;
    size_t n;
};

static void list_add(struct strlist *l, const char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = xstrdup(s);
}

/* ---- running programs ---- */

/* Run argv; its output goes to *out when out is given.  extra_env is one
   NAME=VALUE or NULL.  Returns the exit status (-1 when it did not run). */
static int run(char *const argv[], struct buf *out, const char *extra_env, bool quiet_err)
{
    int pfd[2];
    if (out && pipe(pfd)) die_errno("pipe");
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        if (out) {
            dup2(pfd[1], 1);
            close(pfd[0]);
            close(pfd[1]);
        }
        if (quiet_err) {
            int null = open("/dev/null", O_WRONLY);
            if (null >= 0) dup2(null, 2);
        }
        if (extra_env) putenv((char *)extra_env);
        execvp(argv[0], argv);
        _exit(127);
    }
    if (out) {
        close(pfd[1]);
        char tmp[65536];
        for (;;) {
            ssize_t n = read(pfd[0], tmp, sizeof tmp);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            buf_add(out, tmp, n);
        }
        close(pfd[0]);
        if (!out->data) buf_reserve(out, 0);
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) die_errno("waitpid");
    if (WIFEXITED(st)) return WEXITSTATUS(st) == 127 ? -1 : WEXITSTATUS(st);
    return -1;
}

static void run_checked(char *const argv[])
{
    if (run(argv, NULL, NULL, false)) die("%s failed", argv[0]);
}

/* ---- paths ---- */

/* A path with . and .. and repeated slashes taken out, absolute or relative. */
static char *normpath(const char *p)
{
    bool abs = *p == '/';
    char *copy = xstrdup(p), **parts = xmalloc((strlen(p) / 2 + 2) * sizeof *parts), *save;
    size_t n = 0;
    for (char *t = strtok_r(copy, "/", &save); t; t = strtok_r(NULL, "/", &save)) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) {
            if (n && strcmp(parts[n - 1], "..")) n--;
            else if (!abs) parts[n++] = t;
            continue;
        }
        parts[n++] = t;
    }
    struct buf b = {0};
    if (abs) buf_addc(&b, '/');
    for (size_t i = 0; i < n; i++) {
        if (i) buf_addc(&b, '/');
        buf_adds(&b, parts[i]);
    }
    if (!b.len) buf_addc(&b, '.');
    free(parts);
    free(copy);
    return (char *)b.data;
}

static char *dirname_of(const char *p)
{
    const char *s = strrchr(p, '/');
    if (!s) return xstrdup("");
    if (s == p) return xstrdup("/");
    return xstrndup(p, s - p);
}

static char *join(const char *a, const char *b)
{
    if (*b == '/') return xstrdup(b);
    return xasprintf("%s%s%s", a, *a && !ends_with(a, "/") ? "/" : "", b);
}

static bool lexists(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0;
}

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static bool is_link(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 && S_ISLNK(st.st_mode);
}

static void makedirs(const char *p)
{
    if (is_dir(p)) return;
    char *parent = dirname_of(p);
    if (*parent && strcmp(parent, p)) makedirs(parent);
    free(parent);
    if (mkdir(p, 0777) && !(errno == EEXIST && is_dir(p))) die_errno("mkdir %s", p);
}

static char *realpath_of(const char *p)
{
    char *r = realpath(p, NULL);
    if (r) return r;
    /* a path that does not resolve is answered too, made normal */
    return normpath(p);
}

/* shutil.copy2: the bytes, the mode and the times */
static void copy2(const char *src, const char *dst)
{
    int in = open(src, O_RDONLY);
    if (in < 0) die_errno("%s", src);
    struct stat st;
    if (fstat(in, &st)) die_errno("%s", src);
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (out < 0) die_errno("%s", dst);
    static char b[1 << 20];
    for (;;) {
        ssize_t n = read(in, b, sizeof b);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) die_errno("%s", src);
        if (n == 0) break;
        for (ssize_t off = 0; off < n;) {
            ssize_t w = write(out, b + off, n - off);
            if (w < 0 && errno == EINTR) continue;
            if (w < 0) die_errno("%s", dst);
            off += w;
        }
    }
    struct timespec ts[2] = {st.st_atim, st.st_mtim};
    if (fchmod(out, st.st_mode & 07777) || futimens(out, ts)) die_errno("%s", dst);
    close(in);
    if (close(out)) die_errno("%s", dst);
}

static void write_text(const char *path, const char *text)
{
    write_file(path, text, strlen(text));
}

static void touch(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) die_errno("%s", path);
    close(fd);
}

static void symlink_or_die(const char *target, const char *link)
{
    if (symlink(target, link)) die_errno("symlink %s", link);
}

static void unlink_if_there(const char *p)
{
    if (lexists(p) && unlink(p)) die_errno("unlink %s", p);
}

/* The names in a folder, in the order the system lists them. */
static struct strlist listdir(const char *d)
{
    struct strlist l = {0};
    DIR *dir = opendir(d);
    if (!dir) return l;
    for (struct dirent *e; (e = readdir(dir));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) list_add(&l, e->d_name);
    closedir(dir);
    return l;
}

/* os.walk(top) without following links: every file below, files first in
   each folder (symlinks to folders count as folders, and are not entered) */
static void walk_files(const char *top, struct strlist *out)
{
    struct strlist names = listdir(top);
    struct strlist dirs = {0};
    for (size_t i = 0; i < names.n; i++) {
        char *p = join(top, names.v[i]);
        if (is_dir(p)) {
            if (!is_link(p)) list_add(&dirs, p);
        } else {
            list_add(out, p);
        }
        free(p);
    }
    for (size_t i = 0; i < dirs.n; i++) walk_files(dirs.v[i], out);
}

static int rm_one(const char *p, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st, (void)ftw;
    if (flag == FTW_DP) rmdir(p);
    else unlink(p);
    return 0;
}

/* ---- the stage ---- */

static char *stage_root;
static struct strmap copied;
static struct strlist copied_list;      /* the same, in order */

/* Files whose group is one of Debian's static system groups (base-passwd:
   shadow for unix_chkpwd and chage, utmp, mail...) keep it, as dpkg would
   have unpacked them; their set-group-id bit means nothing otherwise.
   The groups get their lines in /etc/group (see static_groups()).  Other
   owners (a uid or a dynamic group this machine made) become root's. */
static struct strmap owners;            /* stage path -> "gid" */

static bool static_gid(gid_t g)
{
    return g > 0 && g < 100 && g != 10;
}

static void keep_owner(const char *d, const struct stat *st)
{
    if (!static_gid(st->st_gid)) return;
    if (geteuid() == 0) {
        if (lchown(d, 0, st->st_gid)) die_errno("chown %s", d);
        if (!S_ISLNK(st->st_mode) && chmod(d, st->st_mode & 07777)) die_errno("chmod %s", d);
    } else {
        char g[16];
        snprintf(g, sizeof g, "%u", (unsigned)st->st_gid);
        map_put(&owners, d + strlen(stage_root), g);
    }
}

static char *dest(const char *path)
{
    while (*path == '/') path++;
    return join(stage_root, path);
}

static void stage_init(const char *root)
{
    stage_root = xstrdup(root);
    static const char *const dirs[] = {"usr/bin", "usr/sbin", "usr/lib", "usr/lib64", "etc", "proc", "sys", "dev",
                                       "run", "root", "home", "mnt", "var/tmp", "var/lib", "tmp"};
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        char *p = join(root, dirs[i]);
        makedirs(p);
        free(p);
    }
    static const char *const links[][2] = {{"bin", "usr/bin"}, {"sbin", "usr/sbin"}, {"lib", "usr/lib"},
                                           {"lib64", "usr/lib64"}};
    for (size_t i = 0; i < 4; i++) {
        char *p = join(root, links[i][0]);
        symlink_or_die(links[i][1], p);
        free(p);
    }
    char *p = join(root, "tmp");
    chmod(p, 01777);
    free(p);
    p = join(root, "var/tmp");
    chmod(p, 01777);
    free(p);
    p = join(root, "root");
    chmod(p, 0700);
    free(p);
}

/* Copy one host path (a file or a symlink, and what a symlink points to)
   into the stage at the same place. */
static void stage_copy(const char *path)
{
    if (!map_put(&copied, path, NULL)) return;
    list_add(&copied_list, path);
    struct stat st;
    if (lstat(path, &st)) return;
    char *d = dest(path);
    if (S_ISDIR(st.st_mode)) {
        makedirs(d);
        free(d);
        return;
    }
    char *dd = dirname_of(d);
    makedirs(dd);
    free(dd);
    if (lexists(d)) {
        free(d);
        return;
    }
    if (S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t n = readlink(path, target, sizeof target - 1);
        if (n < 0) die_errno("readlink %s", path);
        target[n] = 0;
        symlink_or_die(target, d);
        keep_owner(d, &st);
        char *dir = dirname_of(path), *j = join(dir, target), *next = normpath(j);
        stage_copy(next);
        free(dir), free(j), free(next);
    } else if (S_ISREG(st.st_mode)) {
        copy2(path, d);
        keep_owner(d, &st);
    }
    free(d);
}

static bool is_elf(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    char m[4];
    bool elf = read(fd, m, 4) == 4 && !memcmp(m, "\x7f" "ELF", 4);
    close(fd);
    return elf;
}

static struct strlist libs_of(const char *path, const char *extra)
{
    struct strlist out = {0};
    struct buf o = {0};
    char *env = extra ? xasprintf("LD_LIBRARY_PATH=%s", extra) : NULL;
    char *argv[] = {"ldd", (char *)path, NULL};
    run(argv, &o, env, true);
    for (char *line = (char *)o.data, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *f[16], *save;
        int nf = 0;
        for (char *t = strtok_r(line, " \t\r", &save); t && nf < 16; t = strtok_r(NULL, " \t\r", &save)) f[nf++] = t;
        int arrow = -1;
        for (int i = 0; i < nf; i++)
            if (!strcmp(f[i], "=>")) {
                arrow = i;
                break;
            }
        if (arrow >= 0) {
            if (arrow + 1 < nf && f[arrow + 1][0] == '/') list_add(&out, f[arrow + 1]);
        } else if (nf && f[0][0] == '/') {
            list_add(&out, f[0]);
        }
    }
    buf_free(&o);
    return out;
}

/* ---- dpkg's status file ---- */

struct field {
    char *key, *val;
};

struct para {
    char *text;             /* the paragraph as it stands in the file */
    struct field *f;
    size_t nf;
};

static const char *field(const struct para *p, const char *key)
{
    for (size_t i = p->nf; i-- > 0;)
        if (!strcmp(p->f[i].key, key)) return p->f[i].val;
    return NULL;
}

static void set_field(struct para *p, const char *key, char *val)
{
    for (size_t i = 0; i < p->nf; i++)
        if (!strcmp(p->f[i].key, key)) {
            p->f[i].val = val;
            return;
        }
    p->f = xrealloc(p->f, (p->nf + 1) * sizeof *p->f);
    p->f[p->nf++] = (struct field){xstrdup(key), val};
}

/* The fields of one paragraph.  continued: lines that start with a space
   or a tab continue the field before (joined with a space); otherwise they
   are left out, as the first version of this tool read them. */
static void parse_fields(struct para *p, bool continued)
{
    char *copy = xstrdup(p->text), *key = NULL;
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (continued && (line[0] == ' ' || line[0] == '\t') && key) {
            const char *old = field(p, key);
            char *s = line;
            while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\f' || *s == '\v') s++;
            char *e = s + strlen(s);
            while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\f' || e[-1] == '\v')) e--;
            set_field(p, key, xasprintf("%s %.*s", old, (int)(e - s), s));
            continue;
        }
        if (!continued && line[0] == ' ') continue;
        char *colon = strstr(line, ": ");
        if (!colon) continue;
        *colon = 0;
        free(key);
        key = xstrdup(line);
        set_field(p, key, xstrdup(colon + 2));
    }
    free(key);
    free(copy);
}

/* The status file's paragraphs, split at blank lines ("\n\n"). */
static struct para *read_status(size_t *n, bool continued)
{
    char *text = (char *)read_file("/var/lib/dpkg/status", NULL);
    struct para *ps = NULL;
    *n = 0;
    for (char *p = text;;) {
        char *e = strstr(p, "\n\n");
        ps = xrealloc(ps, (*n + 1) * sizeof *ps);
        ps[*n] = (struct para){e ? xstrndup(p, e - p) : xstrdup(p), NULL, 0};
        parse_fields(&ps[*n], continued);
        (*n)++;
        if (!e) break;
        p = e + 2;
    }
    free(text);
    return ps;
}

static bool installed_ok(const struct para *p)
{
    const char *s = field(p, "Status");
    return field(p, "Package") && s && strstr(s, "install ok installed");
}

/* The names a Depends-like field asks for: for each comma-separated
   dependency, its alternatives (names without versions or :arch). */
struct dep {
    char **alts;
    size_t n;
};

static struct dep *parse_deps(const char *s, size_t *ndeps)
{
    struct dep *deps = NULL;
    *ndeps = 0;
    if (!s) return NULL;
    char *copy = xstrdup(s), *save;
    for (char *d = strtok_r(copy, ",", &save); d; d = strtok_r(NULL, ",", &save)) {
        struct dep dep = {0};
        char *save2;
        for (char *a = strtok_r(d, "|", &save2); a; a = strtok_r(NULL, "|", &save2)) {
            while (*a == ' ' || *a == '\t' || *a == '\n') a++;
            if (!*a) continue;
            size_t len = strcspn(a, " \t\n:");
            dep.alts = xrealloc(dep.alts, (dep.n + 1) * sizeof *dep.alts);
            dep.alts[dep.n++] = xstrndup(a, len);
        }
        deps = xrealloc(deps, (*ndeps + 1) * sizeof *deps);
        deps[(*ndeps)++] = dep;
    }
    free(copy);
    return deps;
}

/* The first word of each comma-separated entry of Provides. */
static void add_provides(const struct para *p, struct strlist *out)
{
    const char *s = field(p, "Provides");
    if (!s) return;
    char *copy = xstrdup(s), *save;
    for (char *x = strtok_r(copy, ",", &save); x; x = strtok_r(NULL, ",", &save)) {
        while (*x == ' ' || *x == '\t') x++;
        size_t len = strcspn(x, " \t");
        if (len) {
            char *w = xstrndup(x, len);
            list_add(out, w);
            free(w);
        }
    }
    free(copy);
}

/* pkgs and everything they depend on (Depends, Pre-Depends), as
   installed here, so that dpkg's record on the disk is whole and apt can
   install more without first wanting to repair it. */
static struct strlist with_dependencies(const struct strlist *pkgs)
{
    size_t np;
    struct para *ps = read_status(&np, true);
    struct strmap pk = {0}, prov = {0};       /* name -> index; name -> first provider */
    struct para **byname = NULL;
    size_t nby = 0;
    for (size_t i = 0; i < np; i++) {
        if (!installed_ok(&ps[i])) continue;
        const char *name = field(&ps[i], "Package");
        char idx[32];
        /* a later paragraph of the same name replaces the earlier one */
        const char *old = map_get(&pk, name);
        if (old) {
            byname[atoi(old)] = &ps[i];
        } else {
            snprintf(idx, sizeof idx, "%zu", nby);
            map_put(&pk, name, idx);
            byname = xrealloc(byname, (nby + 1) * sizeof *byname);
            byname[nby++] = &ps[i];
        }
        struct strlist pv = {0};
        add_provides(&ps[i], &pv);
        for (size_t j = 0; j < pv.n; j++) map_put(&prov, pv.v[j], name);
    }
    struct strlist out = {0}, todo = {0};
    struct strmap seen = {0};
    for (size_t i = 0; i < pkgs->n; i++) list_add(&todo, pkgs->v[i]);
    for (size_t t = 0; t < todo.n; t++) {
        char *n = xstrndup(todo.v[t], strcspn(todo.v[t], ":"));
        if (!map_put(&seen, n, NULL)) continue;
        list_add(&out, n);
        const char *idx = map_get(&pk, n);
        if (!idx) continue;
        struct para *p = byname[atoi(idx)];
        static const char *const fields[] = {"Pre-Depends", "Depends"};
        for (int k = 0; k < 2; k++) {
            size_t nd;
            struct dep *deps = parse_deps(field(p, fields[k]), &nd);
            for (size_t d = 0; d < nd; d++) {
                const char *pick = NULL;
                for (size_t a = 0; a < deps[d].n && !pick; a++)
                    if (map_has(&pk, deps[d].alts[a])) pick = deps[d].alts[a];
                for (size_t a = 0; a < deps[d].n && !pick; a++)
                    pick = map_get(&prov, deps[d].alts[a]);
                if (pick && !map_has(&seen, pick)) list_add(&todo, pick);
            }
        }
    }
    return out;
}

static bool installed(const char *pkg)
{
    char *argv[] = {"dpkg-query", "-W", "-f=${Status}", (char *)pkg, NULL};
    struct buf o = {0};
    int st = run(argv, &o, NULL, true);
    bool ok = st == 0 && o.data && strstr((char *)o.data, "installed") && !strstr((char *)o.data, "not-installed");
    buf_free(&o);
    return ok;
}

static struct strlist files_of(const char *pkg)
{
    char *argv[] = {"dpkg", "-L", (char *)pkg, NULL};
    struct buf o = {0};
    struct strlist l = {0};
    run(argv, &o, NULL, true);
    for (char *line = (char *)o.data, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (line[0] == '/') list_add(&l, line);
    }
    buf_free(&o);
    return l;
}

/* /lib, /bin and /sbin are links into /usr: a file has two names */
static char *canon(const char *path)
{
    static const char *const a[] = {"/lib/", "/bin/", "/sbin/", "/lib64/"};
    for (int i = 0; i < 4; i++)
        if (starts_with(path, a[i])) return xasprintf("/usr%s", path);
    return xstrdup(path);
}

static char *host_codename(void)
{
    char *text = (char *)try_read_file("/usr/lib/os-release", NULL), *code = xstrdup("noble");
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!starts_with(line, "VERSION_CODENAME=")) continue;
        char *v = line + strlen("VERSION_CODENAME="), *e = v + strlen(v);
        while (*v == ' ' || *v == '\t' || *v == '\r') v++;
        while (e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
        while (v < e && *v == '"') v++;
        while (e > v && e[-1] == '"') e--;
        free(code);
        code = xstrndup(v, e - v);
    }
    free(text);
    return code;
}

/* dpkg's record of what is installed, for apt: every package that has a
   file on the disk (also those whose libraries came along through ldd),
   with its paragraph from this machine's status file and its file list.
   And apt's own setup: where to get packages, run as root, no pager. */
static void dpkg_database(void)
{
    static const char info[] = "/var/lib/dpkg/info";
    struct strmap owner = {0}, canon_owner = {0};
    struct strlist owner_order = {0};
    struct strlist names = listdir(info);
    for (size_t i = 0; i < names.n; i++) {
        if (!ends_with(names.v[i], ".list")) continue;
        char *pkg = xstrndup(names.v[i], strlen(names.v[i]) - 5), *p = join(info, names.v[i]);
        char *text = (char *)try_read_file(p, NULL);
        for (char *line = text, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (*line && !ends_with(line, "/") && map_put(&owner, line, pkg)) list_add(&owner_order, line);
        }
        free(text), free(p), free(pkg);
    }
    for (size_t i = 0; i < owner_order.n; i++) {
        char *c = canon(owner_order.v[i]);
        map_put(&canon_owner, c, map_get(&owner, owner_order.v[i]));
        free(c);
    }
    struct strmap have = {0};
    for (size_t i = 0; i < copied_list.n; i++) {
        const char *path = copied_list.v[i];
        if (is_dir(path) && !is_link(path)) continue;       /* directories belong to many packages */
        char *c = canon(path), *real = realpath_of(path), *cr = canon(real);
        const char *p = map_get(&owner, path);
        if (!p) p = map_get(&canon_owner, c);
        if (!p) p = map_get(&canon_owner, cr);
        if (p) map_put(&have, p, NULL);
        free(c), free(real), free(cr);
    }

    size_t np;
    struct para *ps = read_status(&np, false);
    struct para *keep = NULL;
    size_t nkeep = 0;
    char *dinfo = dest(info);
    for (size_t i = 0; i < np; i++) {
        const char *name = field(&ps[i], "Package"), *arch = field(&ps[i], "Architecture");
        if (!arch) arch = "";
        if (!installed_ok(&ps[i])) continue;
        char *na = xasprintf("%s:%s", name, arch);
        if (map_has(&have, name) || map_has(&have, na)) {
            char *t = ps[i].text;
            while (*t == '\n') t++;
            size_t len = strlen(t);
            while (len && t[len - 1] == '\n') len--;
            keep = xrealloc(keep, (nkeep + 1) * sizeof *keep);
            keep[nkeep] = (struct para){xstrndup(t, len), NULL, 0};
            parse_fields(&keep[nkeep], true);
            nkeep++;
            static const char *const suffix[] = {".list", ".md5sums", ".conffiles"};
            for (int s = 0; s < 3; s++) {
                const char *base[2] = {name, na};
                for (int b = 0; b < 2; b++) {
                    char *n = xasprintf("%s%s", base[b], suffix[s]), *src = join(info, n);
                    if (lexists(src) && (is_file(src) || is_dir(src))) {
                        makedirs(dinfo);
                        char *d = join(dinfo, n);
                        copy2(src, d);
                        free(d);
                    }
                    free(n), free(src);
                }
            }
        }
        free(na);
    }
    static const char *const dirs[] = {
        "/var/lib/dpkg/info", "/var/lib/dpkg/updates", "/var/lib/dpkg/triggers", "/var/lib/apt/lists/partial",
        "/var/cache/apt/archives/partial", "/var/log/apt", "/etc/apt/sources.list.d", "/etc/apt/apt.conf.d",
        "/etc/apt/preferences.d", "/etc/apt/trusted.gpg.d"};
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        char *d = dest(dirs[i]);
        makedirs(d);
        free(d);
    }
    /* A package that only shares a file with one copied here (and whose own
       dependencies are not on the disk) is left out, so the record is whole. */
    for (;;) {
        struct strmap pnames = {0}, provides = {0};
        for (size_t i = 0; i < nkeep; i++) {
            map_put(&pnames, field(&keep[i], "Package"), NULL);
            struct strlist pv = {0};
            add_provides(&keep[i], &pv);
            for (size_t j = 0; j < pv.n; j++) map_put(&provides, pv.v[j], NULL);
        }
        bool *bad = xcalloc(nkeep, sizeof *bad);
        struct strmap badnames = {0};
        for (size_t i = 0; i < nkeep; i++) {
            static const char *const fields[] = {"Pre-Depends", "Depends"};
            for (int k = 0; k < 2; k++) {
                size_t nd;
                struct dep *deps = parse_deps(field(&keep[i], fields[k]), &nd);
                for (size_t d = 0; d < nd; d++) {
                    if (!deps[d].n) continue;
                    bool ok = false;
                    for (size_t a = 0; a < deps[d].n && !ok; a++)
                        ok = map_has(&pnames, deps[d].alts[a]) || map_has(&provides, deps[d].alts[a]);
                    if (!ok) map_put(&badnames, field(&keep[i], "Package"), NULL);
                }
            }
        }
        size_t m = 0;
        for (size_t i = 0; i < nkeep; i++)
            if (!map_has(&badnames, field(&keep[i], "Package"))) keep[m++] = keep[i];
        free(bad);
        bool done = m == nkeep;
        nkeep = m;
        if (done) break;
    }
    struct buf st = {0};
    for (size_t i = 0; i < nkeep; i++) {
        if (i) buf_adds(&st, "\n\n");
        buf_adds(&st, keep[i].text);
    }
    buf_adds(&st, "\n");
    char *p = dest("/var/lib/dpkg/status");
    write_file(p, st.data, st.len);
    free(p);
    static const char *const empty[] = {"available", "lock", "lock-frontend", "triggers/Lock"};
    for (int i = 0; i < 4; i++) {
        char *n = xasprintf("/var/lib/dpkg/%s", empty[i]), *d = dest(n);
        touch(d);
        free(n), free(d);
    }
    char *code = host_codename();
    /* A mirror in Korea first (much faster there), the archive itself when
       it fails: apt's mirror method goes down the list.  Signatures are
       checked the same either way. */
    p = dest("/etc/apt/ditto-mirrors.txt");
    write_text(p, "http://mirror.kakao.com/ubuntu\nhttp://archive.ubuntu.com/ubuntu\n");
    free(p);
    p = dest("/etc/apt/sources.list.d/ditto.sources");
    char *src = xasprintf("Types: deb\nURIs: mirror+file:/etc/apt/ditto-mirrors.txt\n"
                          "Suites: %s %s-updates %s-security\nComponents: main restricted universe multiverse\n"
                          "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n",
                          code, code, code);
    write_text(p, src);
    free(p), free(src);
    p = dest("/etc/apt/apt.conf.d/99ditto");
    write_text(p, "APT::Sandbox::User \"root\";\nDpkg::Use-Pty \"0\";\nAcquire::Languages \"none\";\n"
                  "APT::Install-Recommends \"false\";\nBinary::apt::Pager \"false\";\n");
    free(p);
    /* Room for the whole archive's package cache from the start (Ubuntu's
       main, universe and multiverse, for two architectures, fill well over
       the default 24 MiB), growing 16 MiB at a time past that.
       rootfs/lib/ditto/linux-enter writes the same file on older disks. */
    p = dest("/etc/apt/apt.conf.d/98ditto-cache");
    write_text(p, APT_CACHE_CONF);
    free(p);
    /* 32-bit programs (Steam) come from the i386 packages. */
    p = dest("/var/lib/dpkg/arch");
    write_text(p, "amd64\ni386\n");
    free(p);
    printf("mkrootfs: dpkg knows %zu packages\n", nkeep);
    fflush(stdout);
}

/* /usr/lib/os-release for the disk: Ditto's name, the host's codename. */
static char *os_release(void)
{
    char *text = (char *)try_read_file("/usr/lib/os-release", NULL);
    char *keys[64], *vals[64];
    size_t n = 0;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        char *e = line + strlen(line);
        while (e > line && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
        char *eq = strchr(line, '=');
        char *v = eq ? eq + 1 : "";
        if (eq) *eq = 0;
        while (*v == '"') v++;
        size_t vl = strlen(v);
        while (vl && v[vl - 1] == '"') vl--;
        size_t k;
        for (k = 0; k < n && strcmp(keys[k], line); k++)
            ;
        if (k == n && n < 64) n++;
        if (k < 64) keys[k] = line, vals[k] = xstrndup(v, vl);
    }
    const char *id = "", *like = "", *vc = "", *uc = "";
    for (size_t k = 0; k < n; k++) {
        if (!strcmp(keys[k], "ID")) id = vals[k];
        if (!strcmp(keys[k], "ID_LIKE")) like = vals[k];
        if (!strcmp(keys[k], "VERSION_CODENAME")) vc = vals[k];
        if (!strcmp(keys[k], "UBUNTU_CODENAME")) uc = vals[k];
    }
    struct buf b = {0};
    buf_adds(&b, "NAME=\"Ditto\"\nPRETTY_NAME=\"Ditto\"\nID=ditto\nVERSION_ID=\"2026.12\"\n"
                 "HOME_URL=\"https://github.com/sejunch/ditto\"\n");
    if (*id || *like) buf_printf(&b, "ID_LIKE=\"%s%s%s\"\n", id, *id && *like ? " " : "", like);
    if (*vc) buf_printf(&b, "VERSION_CODENAME=%s\n", vc);
    if (*uc) buf_printf(&b, "UBUNTU_CODENAME=%s\n", uc);
    return (char *)b.data;
}

static FILE *own_script;

static int own_one(const char *p, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st, (void)flag, (void)ftw;
    const char *rel = p + strlen(stage_root);
    if (!*rel) rel = "/";
    if (strchr(rel, '"') || strchr(rel, '\n')) return 0;
    const char *g = map_get(&owners, rel);
    fprintf(own_script, "sif \"%s\" uid 0\nsif \"%s\" gid %s\n", rel, rel, g ? g : "0");
    /* debugfs sif leaves the mode alone, set-group-id included */
    return 0;
}

/* Every file of the image root's (debugfs, one script). */
static void root_owned(const char *img)
{
    char *script = xasprintf("%s.own", img);
    own_script = fopen(script, "w");
    if (!own_script) die_errno("%s", script);
    nftw(stage_root, own_one, 64, FTW_PHYS);
    fclose(own_script);
    char *argv[] = {"debugfs", "-w", "-f", script, (char *)img, NULL};
    struct buf o = {0};
    run(argv, &o, NULL, true);
    buf_free(&o);
    unlink(script);
    free(script);
}

static bool skipped(const char *f)
{
    for (int i = 0; SKIP[i]; i++)
        if (starts_with(f, SKIP[i])) return !ends_with(f, KEEP_DOC);
    return false;
}

static const char *opt_value(int argc, char **argv, const char *prefix)
{
    for (int i = 1; i < argc; i++)
        if (starts_with(argv[i], prefix)) return argv[i] + strlen(prefix);
    return NULL;
}

static bool has_flag(int argc, char **argv, const char *flag)
{
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], flag)) return true;
    return false;
}

static void add_all(struct strlist *l, const char *const *v)
{
    for (; *v; v++) list_add(l, *v);
}

int main(int argc, char **argv)
{
    tool_name = "mkrootfs";
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *args[2] = {NULL, NULL};
    int nargs = 0;
    for (int i = 1; i < argc; i++)
        if (!starts_with(argv[i], "--") && nargs < 2) args[nargs++] = argv[i];
    if (!nargs) {
        printf("usage: mkrootfs OUT.img [SIZE_MB] [--with-gcc] [--with-x] [--firefox=TAR] [--node=DIR] [--deb=FILE...]\n"
               "                [--with=PKG,...] [--only=PKG,...] [--tree]\n");
        return 2;
    }
    const char *out = args[0];
    long size_mb = args[1] ? strtol(args[1], NULL, 10) : 1024;
    struct strlist want = {0};
    const char *only = opt_value(argc, argv, "--only="), *with = opt_value(argc, argv, "--with=");
    if (!only) {
        add_all(&want, PACKAGES);
        add_all(&want, APT);
    }
    for (int k = 0; k < 2; k++) {
        const char *l = k ? with : only;
        if (!l) continue;
        char *c = xstrdup(l), *save;
        for (char *t = strtok_r(c, ",", &save); t; t = strtok_r(NULL, ",", &save)) list_add(&want, t);
    }
    bool tree = has_flag(argc, argv, "--tree");
    if (has_flag(argc, argv, "--with-gcc")) add_all(&want, GCC);
    if (has_flag(argc, argv, "--with-x")) add_all(&want, X11);

    const char *tmpdir = getenv("TMPDIR");
    char *tmp = xasprintf("%s/mkrootfs.XXXXXX", tmpdir && *tmpdir ? tmpdir : "/tmp");
    if (!mkdtemp(tmp)) die_errno("mkdtemp");
    char *root = join(tmp, "root");
    if (tree) {
        if (lexists(out)) die("%s exists", out);
        root = xstrdup(out);
    }
    stage_init(root);

    struct strlist missing = {0};
    struct strlist pkgs = with_dependencies(&want);
    for (size_t i = 0; i < pkgs.n; i++) {
        if (!installed(pkgs.v[i])) {
            list_add(&missing, pkgs.v[i]);
            continue;
        }
        struct strlist fs = files_of(pkgs.v[i]);
        for (size_t j = 0; j < fs.n; j++)
            if (!skipped(fs.v[j])) stage_copy(fs.v[j]);
    }

    /* Firefox, as Mozilla builds it, in /opt/firefox. */
    const char *ff = opt_value(argc, argv, "--firefox=");
    char *ffdir = dest("/opt/firefox");
    struct strlist todo = {0};
    if (ff) {
        char *opt = dest("/opt");
        makedirs(opt);
        char *tar[] = {"tar", "-xJf", (char *)ff, "-C", opt, NULL};
        run_checked(tar);
        char *bin = join(ffdir, "firefox");
        if (!is_file(bin)) die("%s has no firefox/firefox", ff);
        char *link = dest("/usr/bin/firefox");
        symlink_or_die("/opt/firefox/firefox", link);
        struct strlist all = {0};
        walk_files(ffdir, &all);
        for (size_t i = 0; i < all.n; i++)
            if (is_elf(all.v[i])) list_add(&todo, all.v[i]);
        free(opt), free(bin), free(link);
    }
    /* Node.js, as nodejs.org builds it (a folder with bin/node and
       lib/node_modules), in /opt/node, with whatever npm packages it holds. */
    const char *nd = opt_value(argc, argv, "--node=");
    if (nd) {
        char *node = xasprintf("%s/bin/node", nd);
        if (!is_file(node)) die("%s has no bin/node", nd);
        char *opt = dest("/opt"), *dst = dest("/opt/node");
        makedirs(opt);
        if (lexists(dst)) die("%s exists", dst);
        char *cp[] = {"cp", "-R", "-P", "--preserve=mode,timestamps", (char *)nd, dst, NULL};
        run_checked(cp);
        char *bindir = dest("/opt/node/bin");
        struct strlist bins = listdir(bindir);
        for (size_t i = 0; i < bins.n; i++) {
            char *n = xasprintf("/usr/bin/%s", bins.v[i]), *link = dest(n), *target = xasprintf("/opt/node/bin/%s", bins.v[i]);
            if (!lexists(link)) symlink_or_die(target, link);
            free(n), free(link), free(target);
        }
        list_add(&todo, node);
        free(node), free(opt), free(dst), free(bindir);
    }
    /* Packages given as files, unpacked over the root (directories that are
       links, /bin and /lib, stay links). */
    struct strlist debs = {0};
    for (int i = 1; i < argc; i++)
        if (starts_with(argv[i], "--deb=")) list_add(&debs, argv[i] + 6);
    static const char *const deb_envs[] = {"FISH_DEBS", "FUSE_DEBS"};
    for (int k = 0; k < 2; k++) {
        const char *env = getenv(deb_envs[k]);
        if (!env) continue;
        char *copy = xstrdup(env), *save = NULL;
        for (char *t = strtok_r(copy, " ", &save); t; t = strtok_r(NULL, " ", &save))
            if (is_file(t)) list_add(&debs, t);
        free(copy);
    }
    for (size_t i = 0; i < debs.n; i++) {
        const char *deb = debs.v[i];
        char *cmd = xasprintf("dpkg-deb --fsys-tarfile '%s' | tar -x --keep-directory-symlink -C '%s'", deb, stage_root);
        char *sh[] = {"sh", "-c", cmd, NULL};
        run_checked(sh);
        free(cmd);
        struct buf names = {0};
        char *lcmd = xasprintf("dpkg-deb --fsys-tarfile '%s' | tar -t", deb);
        char *lsh[] = {"sh", "-c", lcmd, NULL};
        run(lsh, &names, NULL, false);
        free(lcmd);
        for (char *line = (char *)names.data, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            const char *rel = line[0] == '.' ? line + 1 : line;
            char *p = dest(rel);
            if (is_file(p) && !is_link(p) && is_elf(p)) list_add(&todo, p);
            free(p);
        }
        printf("mkrootfs: %s unpacked\n", deb);
    }
    /* What fuse3's maintainer script does: fusermount3 is set-user-id root
       (users mount FUSE file systems, AppImages among them, through it). */
    char *fm = dest("/usr/bin/fusermount3");
    if (is_file(fm) && chmod(fm, 04755)) die_errno("chmod %s", fm);
    free(fm);
    /* Every shared library a program or library here loads. */
    for (size_t i = 0; i < copied_list.n; i++)
        if (is_file(copied_list.v[i]) && is_elf(copied_list.v[i])) list_add(&todo, copied_list.v[i]);
    struct strmap seen = {0};
    while (todo.n) {
        char *p = todo.v[--todo.n];
        if (!map_put(&seen, p, NULL)) continue;
        struct strlist libs = libs_of(p, starts_with(p, ffdir) ? ffdir : NULL);
        for (size_t i = 0; i < libs.n; i++) {
            if (starts_with(libs.v[i], stage_root)) continue;   /* Firefox's own, already there */
            if (map_has(&copied, libs.v[i])) continue;
            stage_copy(libs.v[i]);
            char *real = realpath_of(libs.v[i]);
            list_add(&todo, real);
            free(real);
        }
    }
    /* The C.UTF-8 locale, the time zone, /etc. */
    struct strlist loc = {0};
    walk_files("/usr/lib/locale/C.utf8", &loc);
    for (size_t i = 0; i < loc.n; i++) stage_copy(loc.v[i]);
    static const char *const zones[] = {"/usr/share/zoneinfo/Asia/Seoul", "/usr/share/zoneinfo/UTC",
                                        "/usr/share/zoneinfo/Etc/UTC"};
    for (int i = 0; i < 3; i++) stage_copy(zones[i]);
    static const char *const etc[] = {"/etc/os-release", "/usr/lib/os-release", "/etc/inputrc", "/etc/vim/vimrc",
                                      "/etc/magic", "/etc/ld.so.conf.d/x86_64-linux-gnu.conf",
                                      "/etc/ld.so.conf.d/libc.conf", "/etc/gitconfig", "/etc/protocols",
                                      "/etc/services", "/etc/mime.types"};
    for (size_t i = 0; i < sizeof etc / sizeof etc[0]; i++) stage_copy(etc[i]);
    /* Caches Debian's triggers write, not in any package: GTK finds its
       input method modules (im-wayland: text input on Wayland, Hangul from
       dwin) and gdk-pixbuf its image loaders through them. */
    static const char *const caches[] = {"/usr/lib/x86_64-linux-gnu/gtk-3.0/3.0.0/immodules.cache",
                                         "/usr/lib/x86_64-linux-gnu/gdk-pixbuf-2.0/2.10.0/loaders.cache"};
    for (int i = 0; i < 2; i++) {
        char *dir = dirname_of(caches[i]), *d = dest(dir);
        struct stat st;
        if (stat(caches[i], &st) == 0 && is_dir(d)) stage_copy(caches[i]);
        free(dir), free(d);
    }
    for (size_t i = 0; i < sizeof ETC / sizeof ETC[0]; i++) {
        char *n = xasprintf("/etc/%s", ETC[i][0]), *p = dest(n);
        unlink_if_there(p);
        write_text(p, ETC[i][1]);
        free(n), free(p);
    }
    char *osr = dest("/usr/lib/os-release"), *eosr = dest("/etc/os-release");
    unlink_if_there(osr);
    unlink_if_there(eosr);
    char *rel = os_release();
    write_text(osr, rel);
    symlink_or_die("../usr/lib/os-release", eosr);
    dpkg_database();
    /* Commands Debian names through update-alternatives (awk, vi, vim,
       editor, pager...): point each straight at the program chosen on this
       machine, when that program was copied. */
    static const char *const bindirs[] = {"/usr/bin", "/usr/sbin"};
    for (int k = 0; k < 2; k++) {
        struct strlist names = listdir(bindirs[k]);
        for (size_t i = 0; i < names.n; i++) {
            char *link = join(bindirs[k], names.v[i]), target[PATH_MAX];
            ssize_t n = is_link(link) ? readlink(link, target, sizeof target - 1) : -1;
            if (n >= 0) target[n] = 0;
            if (n >= 0 && starts_with(target, "/etc/alternatives/")) {
                char *real = realpath_of(link), *d = dest(link);
                if (map_has(&copied, real) && !lexists(d)) symlink_or_die(real, d);
                free(real), free(d);
            }
            free(link);
        }
    }
    /* Ubuntu's own choices where this machine may have changed them
       (update-alternatives, diversions): sh is dash, python3 is 3.12. */
    static const char *const fixed[][2] = {{"/usr/bin/sh", "dash"}, {"/usr/bin/python3", "python3.12"}};
    for (int i = 0; i < 2; i++) {
        char *p = dest(fixed[i][0]);
        unlink_if_there(p);
        symlink_or_die(fixed[i][1], p);
        free(p);
    }
    /* /etc/mtab is the kernel's list, as on Linux (fusermount reads it) */
    char *mtab = dest("/etc/mtab");
    unlink_if_there(mtab);
    symlink_or_die("../proc/self/mounts", mtab);
    free(mtab);
    char *lt = dest("/etc/localtime");
    unlink_if_there(lt);
    symlink_or_die("/usr/share/zoneinfo/Asia/Seoul", lt);
    char *rc = dest("/root/.bashrc");
    write_text(rc, ". /etc/profile\n");
    char *ldconfig[] = {"ldconfig", "-r", stage_root, NULL};
    run(ldconfig, NULL, NULL, false);
    if (tree) {
        printf("mkrootfs: %s: %zu files, from %zu packages\n", out, copied.n, pkgs.n - missing.n);
        nftw(tmp, rm_one, 64, FTW_DEPTH | FTW_PHYS);
        return 0;
    }

    char *abs = out[0] == '/' ? xstrdup(out) : xasprintf("%s/%s", getcwd(NULL, 0), out);
    char *img_dir = dirname_of(abs);
    makedirs(img_dir);
    unlink_if_there(out);
    int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0 || ftruncate(fd, (off_t)size_mb << 20) || close(fd)) die_errno("%s", out);
    char *mkfs[] = {"mkfs.ext4", "-q", "-F", "-L", "ditto-linux", "-d", stage_root, (char *)out, NULL};
    run_checked(mkfs);
    /* mkfs.ext4 -d gives each file its owner here; run by someone other than
       root, that would make the disk's system files that user's, so they
       are handed to root afterwards (modes, set-user-id included, stay). */
    if (geteuid() != 0) root_owned(out);
    char *du[] = {"du", "-sm", stage_root, NULL};
    struct buf used = {0};
    run(du, &used, NULL, false);
    size_t ul = used.data ? strcspn((char *)used.data, " \t\n") : 0;
    printf("mkrootfs: %s: %zu files, %.*s MiB, from %zu packages", out, copied.n, (int)ul,
           used.data ? (char *)used.data : "", pkgs.n - missing.n);
    if (missing.n) {
        printf(" (not installed here: ");
        for (size_t i = 0; i < missing.n; i++) printf("%s%s", i ? ", " : "", missing.v[i]);
        printf(")");
    }
    printf("\n");
    nftw(tmp, rm_one, 64, FTW_DEPTH | FTW_PHYS);
    return 0;
}
