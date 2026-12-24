/*
 * rootsetup.h: getting a disk ready to be Ditto's "/" (included by init.c).
 *
 * Ditto's root on a disk is one tree: the Linux programs' files where
 * Linux keeps them (/usr/bin, /usr/lib/x86_64-linux-gnu, /etc/apt,
 * /var/lib/dpkg: apt and dpkg install into it directly), the user's home,
 * /etc, and everything installed or changed, all kept across boots.
 * Ditto's own system is not copied onto the disk: it is the boot image
 * (the initramfs), loaded fresh at every boot and hung at
 * /run/ditto/system once the disk is "/".  The disk only points into it:
 *
 *   /usr/lib/ditto            -> /run/ditto/system/lib/ditto
 *                                (Ditto's scripts; bin/, sbin/ and first/
 *                                inside lead to the image's programs)
 *   /usr/bin/NAME             -> /run/ditto/system/bin/NAME, for each of
 *                                Ditto's commands whose name no Linux
 *                                package has taken (a package that later
 *                                installs the name replaces the link)
 *   /usr/sbin/NAME            the same for /sbin (not init)
 *   /usr/lib/hanlang, /usr/share/fonts/ditto-16.font, /usr/share/doc/ditto,
 *   /usr/lib/musl/...         other files of the image, linked where the
 *                                disk has nothing of its own
 *
 * so a new Ditto is a new boot image, and nothing on the disk needs
 * rewriting for it.  /etc is the exception: it is the disk's own, seeded
 * from the image's /etc the first time and merged at each boot after:
 *
 *   - a file the disk lacks is copied in;
 *   - passwd, group and shells get the image's lines whose names they
 *     lack (accounts and groups already there are never changed);
 *   - a file Ditto installed and nobody changed since follows the image;
 *   - a file changed on the disk stays, and the image's new version is
 *     put beside it as NAME.ditto-new (dpkg's .dpkg-dist, in effect).
 *
 * What Ditto installed last is kept in /var/lib/ditto/etc to tell the
 * cases apart.  /var/lib/ditto/root marks a finished disk root.
 *
 * Moving from the old layout (the Linux programs' partition that Ditto
 * reached through /.linux and chroot): the partition is adopted as the
 * root as it is, so the installed packages and the home stay where they
 * are.  Its /etc files that Ditto now writes are backed up first to
 * /var/lib/ditto/old-etc, its /ditto folder moves to
 * /var/lib/ditto/legacy, and root's 다운로드 moves into the user's.
 * Nothing is deleted; every step can run again, and the marker is
 * written last, so a boot that stops half way does it again next time.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_ROOTSETUP_H
#define DITTO_ROOTSETUP_H

/* Paths are cut at PATH_MAX like everywhere else; the warning only says
   that they could be. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define RS_SYSTEM "/run/ditto/system"   /* where the boot image hangs once the disk is "/" */
#define RS_STATE "var/lib/ditto"        /* Ditto's own records on the disk */
#define RS_UID 1000                     /* the desktop user */

/* Notes for the console, shown once the boot is through. */
static char rs_notes[4096];

static void rs_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void rs_note(const char *fmt, ...)
{
    size_t n = strlen(rs_notes);
    if (n >= sizeof rs_notes - 2) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rs_notes + n, sizeof rs_notes - n - 1, fmt, ap);
    va_end(ap);
    n = strlen(rs_notes);
    if (n && rs_notes[n - 1] != '\n' && n < sizeof rs_notes - 1) strcat(rs_notes, "\n");
}

/* ---- paths and files ---- */

static const char *rs_root;             /* the disk root, mounted, e.g. "/sysroot" */
static const char *rs_image;            /* the boot image's root, "" for "/" */

/* root + "/" + rel, in one of a few rotating buffers */
static const char *rs_at(const char *base, const char *rel)
{
    static char bufs[8][PATH_MAX];
    static int k;
    char *b = bufs[k++ & 7];
    while (*rel == '/') rel++;
    snprintf(b, PATH_MAX, "%s/%s", base, rel);
    return b;
}
#define DISK(rel) rs_at(rs_root, rel)
#define IMG(rel) rs_at(rs_image, rel)

static bool rs_lexists(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0;
}

static bool rs_isdir(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool rs_islink(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 && S_ISLNK(st.st_mode);
}

static bool rs_isfile(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 && S_ISREG(st.st_mode);
}

/* mkdir -p, each new directory with mode (the umask aside) */
static int rs_mkdirs(const char *path, mode_t mode)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(p, 0755) < 0 && errno != EEXIST) return -1;
        *s = '/';
    }
    if (mkdir(p, mode) < 0 && errno != EEXIST) return -1;
    return 0;
}

/* a directory of the disk, made with this mode and owner if missing */
static void rs_dir(const char *rel, mode_t mode, uid_t uid)
{
    const char *p = DISK(rel);
    if (rs_lexists(p)) return;
    if (rs_mkdirs(p, mode) < 0) {
        rs_note("ditto: %s를 만들지 못했습니다: %s", p, strerror(errno));
        return;
    }
    chmod(p, mode);
    if (uid) { if (chown(p, uid, uid)) {} }
}

static char *rs_read(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap + 1);
    for (;;) {
        if (n == cap) b = realloc(b, (cap *= 2) + 1);
        ssize_t r = read(fd, b + n, cap - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    b[n] = 0;
    if (len) *len = n;
    return b;
}

/* Write a file whole and in place of the old one only once it is on the
 * disk (a temporary name, fsync, rename). */
static int rs_write(const char *path, const char *data, size_t len, mode_t mode)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s.ditto-tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            close(fd);
            unlink(tmp);
            return -1;
        }
        off += (size_t)w;
    }
    fchmod(fd, mode);
    fsync(fd);
    close(fd);
    if (rename(tmp, path) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int rs_copy(const char *src, const char *dst)
{
    size_t n;
    char *b = rs_read(src, &n);
    if (!b) return -1;
    struct stat st;
    mode_t mode = stat(src, &st) == 0 ? st.st_mode & 07777 : 0644;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", dst);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        rs_mkdirs(dir, 0755);
    }
    int r = rs_write(dst, b, n, mode);
    free(b);
    return r;
}

static bool rs_same(const char *a, const char *b)
{
    size_t na, nb;
    char *x = rs_read(a, &na), *y = rs_read(b, &nb);
    bool same = x && y && na == nb && memcmp(x, y, na) == 0;
    free(x);
    free(y);
    return same;
}

/* A one-time step: has it been done on this disk?  (Done: mark it.) */
static bool rs_done(const char *name)
{
    return rs_lexists(DISK(rs_at(RS_STATE "/notes", name)));
}

static void rs_mark(const char *name)
{
    rs_mkdirs(DISK(RS_STATE "/notes"), 0755);
    const char *p = DISK(rs_at(RS_STATE "/notes", name));
    rs_write(p, "", 0, 0644);
}

/* A symbolic link at the disk's rel to target, replacing only a link. */
static void rs_link(const char *rel, const char *target)
{
    const char *p = DISK(rel);
    char cur[PATH_MAX];
    ssize_t n = readlink(p, cur, sizeof cur - 1);
    if (n >= 0) {
        cur[n] = 0;
        if (strcmp(cur, target) == 0) return;
        unlink(p);
    } else if (rs_lexists(p)) {
        return;                         /* something of the disk's own: it stays */
    }
    if (symlink(target, p) < 0) rs_note("ditto: %s: %s", p, strerror(errno));
}

/* Does this link of the disk point into the boot image? */
static bool rs_ours(const char *p, char *target, size_t len)
{
    ssize_t n = readlink(p, target, len - 1);
    if (n < 0) return false;
    target[n] = 0;
    return strncmp(target, RS_SYSTEM "/", sizeof RS_SYSTEM) == 0;
}

/* ---- the image's files, linked into the disk ---- */

/* The image's rel (a file or a folder) at the disk's drel: a link into
 * the image where the disk has nothing; inside a folder both have, the
 * same one level down; anything else of the disk's own stays. */
static void rs_link_tree(const char *rel, const char *drel, int depth)
{
    char target[PATH_MAX], cur[PATH_MAX];
    snprintf(target, sizeof target, RS_SYSTEM "/%s", rel);
    const char *d = DISK(drel);
    if (!rs_lexists(d) || rs_ours(d, cur, sizeof cur)) {
        rs_link(drel, target);
        return;
    }
    if (depth > 8 || !rs_isdir(d) || !rs_isdir(IMG(rel))) return;
    DIR *dir = opendir(IMG(rel));
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
        char r2[PATH_MAX], d2[PATH_MAX];
        snprintf(r2, sizeof r2, "%s/%s", rel, e->d_name);
        snprintf(d2, sizeof d2, "%s/%s", drel, e->d_name);
        rs_link_tree(r2, d2, depth + 1);
    }
    closedir(dir);
}

/* Each command of the image's dir (bin or sbin) as /usr/DIR/NAME, where
 * the name is free; links whose command the image no longer has go. */
static void rs_link_commands(const char *dir)
{
    char drel[64];
    snprintf(drel, sizeof drel, "usr/%s", dir);
    rs_mkdirs(DISK(drel), 0755);
    DIR *dp = opendir(IMG(dir));
    if (dp) {
        struct dirent *e;
        while ((e = readdir(dp))) {
            if (e->d_name[0] == '.') continue;
            if (strcmp(dir, "sbin") == 0 && strcmp(e->d_name, "init") == 0) continue;
            char rel[PATH_MAX], d2[PATH_MAX], target[PATH_MAX], cur[PATH_MAX];
            snprintf(rel, sizeof rel, "%s/%s", drel, e->d_name);
            snprintf(target, sizeof target, RS_SYSTEM "/%s/%s", dir, e->d_name);
            snprintf(d2, sizeof d2, "%s", DISK(rel));
            if (!rs_lexists(d2) || rs_ours(d2, cur, sizeof cur)) rs_link(rel, target);
        }
        closedir(dp);
    }
    /* stale links: a command of an older image */
    dp = opendir(DISK(drel));
    if (!dp) return;
    struct dirent *e;
    while ((e = readdir(dp))) {
        char p[PATH_MAX], cur[PATH_MAX];
        snprintf(p, sizeof p, "%s/%s", DISK(drel), e->d_name);
        if (!rs_ours(p, cur, sizeof cur)) continue;
        if (!rs_lexists(IMG(cur + sizeof RS_SYSTEM))) unlink(p);
    }
    closedir(dp);
}

/* ---- /etc ---- */

/* The key of a line: its first field (before ':'), or the whole line. */
static size_t rs_key(const char *line, size_t len)
{
    const char *c = memchr(line, ':', len);
    return c ? (size_t)(c - line) : len;
}

/* Field i (0-based) of a ':' line, as a pointer and a length. */
static const char *rs_field(const char *line, size_t len, int i, size_t *flen)
{
    const char *p = line, *end = line + len;
    for (int k = 0; k < i; k++) {
        const char *c = memchr(p, ':', (size_t)(end - p));
        if (!c) { *flen = 0; return end; }
        p = c + 1;
    }
    const char *c = memchr(p, ':', (size_t)(end - p));
    *flen = c ? (size_t)(c - p) : (size_t)(end - p);
    return p;
}

/* Has text a line with this key (or, idfield >= 0, this id in that field)? */
static bool rs_has_line(const char *text, const char *line, size_t len, int idfield)
{
    size_t kl = rs_key(line, len), il = 0;
    const char *id = idfield >= 0 ? rs_field(line, len, idfield, &il) : NULL;
    for (const char *p = text; p && *p;) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        size_t k = rs_key(p, l);
        if (k == kl && memcmp(p, line, kl) == 0) return true;
        if (id && il) {
            size_t fl;
            const char *f = rs_field(p, l, idfield, &fl);
            if (fl == il && memcmp(f, id, il) == 0 && strchr(p, ':') && strchr(p, ':') < p + l) return true;
        }
        p = nl ? nl + 1 : NULL;
    }
    return false;
}

/* The image's lines that the disk's file lacks, added at its end. */
static void rs_merge_lines(const char *rel, int idfield)
{
    const char *d = DISK(rel);
    char *disk = rs_read(d, NULL), *img = rs_read(IMG(rel), NULL);
    if (!img) {
        free(disk);
        return;
    }
    if (!disk) disk = strdup("");
    size_t cap = strlen(disk) + strlen(img) + 2, n = strlen(disk);
    char *out = malloc(cap + 1);
    memcpy(out, disk, n);
    if (n && out[n - 1] != '\n') out[n++] = '\n';
    bool added = false;
    for (const char *p = img; *p;) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        if (l && p[0] != '#' && !rs_has_line(disk, p, l, idfield)) {
            memcpy(out + n, p, l);
            n += l;
            out[n++] = '\n';
            added = true;
        }
        p = nl ? nl + 1 : p + l;
    }
    struct stat st;
    mode_t mode = stat(d, &st) == 0 ? st.st_mode & 07777 : 0644;
    if (added && rs_write(d, out, n, mode) < 0) rs_note("ditto: %s: %s", d, strerror(errno));
    free(out);
    free(disk);
    free(img);
}

/* Files a disk made by mkrootfs (or of the old layout) has, now Ditto's. */
static bool rs_ditto_owned(const char *rel)
{
    static const char *const own[] = { "etc/profile", "etc/hostname", "etc/hosts", "etc/motd", NULL };
    for (int i = 0; own[i]; i++)
        if (strcmp(rel, own[i]) == 0) return true;
    return false;
}

static void rs_etc_file(const char *rel, bool fresh)
{
    const char *img = IMG(rel);
    char disk[PATH_MAX], pristine[PATH_MAX];
    snprintf(disk, sizeof disk, "%s", DISK(rel));
    snprintf(pristine, sizeof pristine, "%s", DISK(rs_at(RS_STATE, rel)));
    if (strcmp(rel, "etc/passwd") == 0 || strcmp(rel, "etc/group") == 0) {
        rs_merge_lines(rel, strcmp(rel, "etc/passwd") == 0 ? 2 : 2);
        rs_copy(img, pristine);
        return;
    }
    if (strcmp(rel, "etc/shells") == 0) {
        rs_merge_lines(rel, -1);
        rs_copy(img, pristine);
        return;
    }
    if (rs_isfile(pristine) && rs_same(pristine, img)) return;    /* this image's version is in */
    if (!rs_lexists(disk) || rs_same(disk, img)) {
        if (!rs_lexists(disk) && rs_copy(img, disk) < 0) {
            rs_note("ditto: %s를 만들지 못했습니다: %s", disk, strerror(errno));
            return;
        }
    } else if (rs_isfile(pristine) ? rs_same(disk, pristine) : (fresh && rs_ditto_owned(rel))) {
        /* nobody changed what Ditto put there (or mkrootfs did): the new one */
        if (!rs_isfile(pristine)) rs_copy(disk, DISK(rs_at(RS_STATE "/old-etc", rel + 4)));
        if (rs_copy(img, disk) < 0) {
            rs_note("ditto: %s를 바꾸지 못했습니다: %s", disk, strerror(errno));
            return;
        }
    } else if (rs_isfile(pristine)) {
        /* changed on the disk: it stays, the image's new one beside it */
        char side[PATH_MAX];
        snprintf(side, sizeof side, "%s.ditto-new", disk);
        rs_copy(img, side);
        rs_note("ditto: 고친 %s는 그대로 두고, 새 Ditto의 것을 %s.ditto-new에 두었습니다", rel + 3, rel + 3);
    } else {
        return;                         /* the Linux side's own file: Ditto never put it there */
    }
    rs_copy(img, pristine);
}

static void rs_etc_walk(const char *rel, bool migrating, int depth)
{
    DIR *d = opendir(IMG(rel));
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char r2[PATH_MAX];
        snprintf(r2, sizeof r2, "%s/%s", rel, e->d_name);
        const char *ip = IMG(r2);
        if (rs_isdir(ip)) {
            if (depth < 6) {
                rs_mkdirs(DISK(r2), 0755);
                rs_etc_walk(r2, migrating, depth + 1);
            }
        } else if (rs_isfile(ip)) {
            rs_etc_file(r2, migrating);
        }
    }
    closedir(d);
}

/* ---- the accounts ---- */

/* The passwd line of uid (a malloc'd copy), or NULL. */
static char *rs_passwd_of(uid_t uid)
{
    char *text = rs_read(DISK("etc/passwd"), NULL);
    char *found = NULL;
    for (char *p = text; p && *p && !found;) {
        char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        size_t fl;
        const char *f = rs_field(p, l, 2, &fl);
        char num[16];
        snprintf(num, sizeof num, "%u", (unsigned)uid);
        if (fl == strlen(num) && memcmp(f, num, fl) == 0) found = strndup(p, l);
        p = nl ? nl + 1 : NULL;
    }
    free(text);
    return found;
}

/* Field i of a passwd line into buf. */
static const char *rs_pw(const char *line, int i, char *buf, size_t len)
{
    size_t fl;
    const char *f = rs_field(line, strlen(line), i, &fl);
    snprintf(buf, len, "%.*s", (int)fl, f);
    return buf;
}

/* Set the login shell of uid in the disk's /etc/passwd. */
static void rs_set_shell(uid_t uid, const char *shell)
{
    const char *path = DISK("etc/passwd");
    char *text = rs_read(path, NULL);
    if (!text) return;
    size_t cap = strlen(text) + 256, n = 0;
    char *out = malloc(cap);
    char num[16];
    snprintf(num, sizeof num, "%u", (unsigned)uid);
    for (char *p = text; *p;) {
        char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        size_t fl;
        const char *f = rs_field(p, l, 2, &fl);
        const char *last = memrchr(p, ':', l);
        if (fl == strlen(num) && memcmp(f, num, fl) == 0 && last && n + l + strlen(shell) + 2 < cap) {
            size_t keep = (size_t)(last - p) + 1;
            memcpy(out + n, p, keep);
            n += keep;
            n += (size_t)sprintf(out + n, "%s", shell);
        } else {
            memcpy(out + n, p, l);
            n += l;
        }
        out[n++] = '\n';
        p = nl ? nl + 1 : p + l;
    }
    struct stat st;
    rs_write(path, out, n, stat(path, &st) == 0 ? st.st_mode & 07777 : 0644);
    free(out);
    free(text);
}

/* Change the owner of a tree (the user's moved files). */
static void rs_chown_tree(const char *p, uid_t uid, int depth)
{
    if (lchown(p, uid, uid)) {}
    if (depth > 32 || !rs_isdir(p)) return;
    DIR *d = opendir(p);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
        char c[PATH_MAX];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        rs_chown_tree(c, uid, depth + 1);
    }
    closedir(d);
}

/* The folders of a Korean desktop, as xdg-user-dirs names them. */
static const char *const rs_xdg[][2] = {
    { "DESKTOP", "바탕화면" }, { "DOWNLOAD", "다운로드" }, { "DOCUMENTS", "문서" },
    { "MUSIC", "음악" }, { "PICTURES", "사진" }, { "VIDEOS", "동영상" },
};

/* The user's home: there, theirs, with the folders and user-dirs.dirs
 * that Firefox, GTK and the file manager read. */
static void rs_home(const char *home)
{
    char rel[PATH_MAX];
    snprintf(rel, sizeof rel, "%s", home + 1);
    rs_dir(rel, 0750, RS_UID);
    for (size_t i = 0; i < sizeof rs_xdg / sizeof rs_xdg[0]; i++) {
        char r2[PATH_MAX];
        snprintf(r2, sizeof r2, "%s/%s", rel, rs_xdg[i][1]);
        rs_dir(r2, 0755, RS_UID);
    }
    char r2[PATH_MAX];
    snprintf(r2, sizeof r2, "%s/.config", rel);
    rs_dir(r2, 0755, RS_UID);
    snprintf(r2, sizeof r2, "%s/.config/user-dirs.dirs", rel);
    if (!rs_lexists(DISK(r2))) {
        char text[1024];
        size_t n = (size_t)snprintf(text, sizeof text,
                                    "# Ditto: the folders of the desktop (xdg-user-dirs)\n"
                                    "XDG_TEMPLATES_DIR=\"$HOME/\"\nXDG_PUBLICSHARE_DIR=\"$HOME/\"\n");
        for (size_t i = 0; i < sizeof rs_xdg / sizeof rs_xdg[0]; i++)
            n += (size_t)snprintf(text + n, sizeof text - n, "XDG_%s_DIR=\"$HOME/%s\"\n", rs_xdg[i][0], rs_xdg[i][1]);
        const char *p = DISK(r2);
        if (rs_write(p, text, n, 0644) == 0) { if (chown(p, RS_UID, RS_UID)) {} }
        snprintf(r2, sizeof r2, "%s/.config/user-dirs.locale", rel);
        p = DISK(r2);
        if (!rs_lexists(p) && rs_write(p, "ko_KR\n", 6, 0644) == 0) { if (chown(p, RS_UID, RS_UID)) {} }
    }
}

/* Move what is in from (root's old downloads) into to, the user's. */
static void rs_move_into(const char *from, const char *to)
{
    DIR *d = opendir(from);
    if (!d) return;
    struct dirent *e;
    int moved = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
        char src[PATH_MAX], dst[PATH_MAX];
        snprintf(src, sizeof src, "%s/%s", from, e->d_name);
        snprintf(dst, sizeof dst, "%s/%s", to, e->d_name);
        for (int k = 2; rs_lexists(dst) && k < 100; k++)
            snprintf(dst, sizeof dst, "%s/%s (%d)", to, e->d_name, k);
        if (rename(src, dst) == 0) {
            rs_chown_tree(dst, RS_UID, 0);
            moved++;
        }
    }
    closedir(d);
    if (moved) rs_note("ditto: 관리자의 다운로드 %d개를 사용자의 다운로드 폴더로 옮겼습니다", moved);
}

/* Does the text name the distribution the Linux programs came from?  Ditto
 * says what it is itself (mkrootfs writes /etc/lsb-release and the like). */
static bool rs_names_distro(const char *text)
{
    for (const char *p = text; p && *p; p++)
        if ((p[0] | 32) == 'u' && strncasecmp(p, "ubuntu", 6) == 0) return true;
    return false;
}

/* What a login on the console shows besides /etc/motd: pam_motd runs the
 * scripts in /etc/update-motd.d and shows /etc/legal once to each user.
 * The scripts that speak of the distribution (its help pages, its news)
 * are switched off the documented way, by taking away their execute
 * bits, and /etc/legal says the same in Ditto's words; the first version
 * of each is kept in /var/lib/ditto/old-etc.  Every boot, as an upgrade of
 * the package can bring them back. */
static void rs_quiet_distro(void)
{
    DIR *d = opendir(DISK("etc/update-motd.d"));
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char p[PATH_MAX];
            snprintf(p, sizeof p, "%s/%s", DISK("etc/update-motd.d"), e->d_name);
            struct stat st;
            if (lstat(p, &st) < 0 || !S_ISREG(st.st_mode) || !(st.st_mode & 0111)) continue;
            char *text = rs_read(p, NULL);
            if (text && rs_names_distro(text)) chmod(p, st.st_mode & 07666);
            free(text);
        }
        closedir(d);
    }
    const char *legal = DISK("etc/legal");
    char *text = rs_read(legal, NULL);
    if (text && rs_names_distro(text)) {
        const char *keep = DISK(RS_STATE "/old-etc/legal");
        if (!rs_lexists(keep)) rs_copy(legal, keep);
        static const char ours[] =
            "\nDitto에 깔린 리눅스 프로그램은 자유 소프트웨어입니다. 프로그램마다 배포 조건이\n"
            "/usr/share/doc/*/copyright에 있습니다 (notices 명령으로 볼 수 있습니다).\n\n"
            "이 프로그램들은 법이 허용하는 한 아무런 보증 없이 제공됩니다.\n\n";
        rs_write(legal, ours, sizeof ours - 1, 0644);
    }
    free(text);
}

/* Disks made by an older tools/mkrootfs.c gave every file to root:root, so
 * the set-group-id helpers that read /etc/shadow (pam_unix's unix_chkpwd,
 * chage, expiry) lost their group, as did /etc/shadow when Ditto made it:
 * give them back group shadow, as dpkg unpacks them.  Cheap enough for
 * every boot. */
static void rs_fix_shadow_group(void)
{
    char *grp = rs_read(DISK("etc/group"), NULL);
    char *line = grp ? strstr(grp, "\nshadow:") : NULL;
    if (grp && !line && strncmp(grp, "shadow:", 7) == 0) line = grp - 1;
    long gid = -1;
    if (line) {
        const char *f = strchr(line + 8, ':');
        if (f) gid = strtol(f + 1, NULL, 10);
    }
    free(grp);
    if (gid <= 0) return;
    static const char *const helpers[] = { "usr/sbin/unix_chkpwd", "usr/sbin/pam_extrausers_chkpwd",
                                           "usr/bin/chage", "usr/bin/expiry", NULL };
    for (int i = 0; helpers[i]; i++) {
        struct stat st;
        const char *p = DISK(helpers[i]);
        if (lstat(p, &st) < 0 || !S_ISREG(st.st_mode) || !(st.st_mode & S_ISGID) || st.st_gid != 0) continue;
        if (chown(p, 0, (gid_t)gid) == 0) chmod(p, st.st_mode & 07777);
    }
    struct stat st;
    const char *sh = DISK("etc/shadow");
    if (lstat(sh, &st) == 0 && S_ISREG(st.st_mode) && st.st_gid == 0 && (st.st_mode & 0077) == 0) {
        if (chown(sh, 0, (gid_t)gid) == 0) chmod(sh, 0640);
    }
}

/* ---- all of it ---- */

/* Is this a Ditto root on the disk, the old Linux programs' partition, or a
 * disk made to be one? */
static bool rs_is_root(const char *root)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/" RS_STATE "/root", root);
    if (rs_isfile(p)) return true;
    snprintf(p, sizeof p, "%s/ditto/x.sh", root);
    if (rs_isfile(p)) return true;
    snprintf(p, sizeof p, "%s/ditto/wl.sh", root);
    if (rs_isfile(p)) return true;
    /* a disk made for Ditto (tools/mkrootfs.c names it in os-release) */
    snprintf(p, sizeof p, "%s/usr/lib/os-release", root);
    char *osr = rs_read(p, NULL);
    bool ours = osr && (strncmp(osr, "ID=ditto\n", 9) == 0 || strstr(osr, "\nID=ditto\n"));
    free(osr);
    return ours;
}

/* Get the disk mounted at root ready; image is the boot image's root
 * ("" for "/").  0 when the disk can be "/" now. */
static int rs_setup(const char *root, const char *image)
{
    rs_root = root;
    rs_image = image;
    rs_notes[0] = 0;
    bool fresh = !rs_isfile(DISK(RS_STATE "/root"));
    bool migrating = fresh && rs_isdir(DISK("ditto"));
    if (fresh) rs_note(migrating ? "ditto: 예전 리눅스 프로그램 디스크를 Ditto의 루트로 옮깁니다 (처음 한 번)"
                                 : "ditto: 디스크를 Ditto의 루트로 준비합니다 (처음 한 번)");

    /* The tree Linux programs expect: /bin, /sbin and /lib inside /usr. */
    static const char *const dirs[] = { "usr/bin", "usr/sbin", "usr/lib", "usr/share", "usr/local/bin",
                                        "etc", "home", "var/lib", "var/log", "var/cache", "run", "dev",
                                        "proc", "sys", "mnt", "opt", RS_STATE, NULL };
    for (int i = 0; dirs[i]; i++) rs_dir(dirs[i], 0755, 0);
    rs_dir("root", 0700, 0);
    rs_dir("tmp", 01777, 0);
    rs_dir("var/tmp", 01777, 0);
    static const char *const merged[][2] = { { "bin", "usr/bin" }, { "sbin", "usr/sbin" }, { "lib", "usr/lib" } };
    for (int i = 0; i < 3; i++)
        if (!rs_lexists(DISK(merged[i][0]))) rs_link(merged[i][0], merged[i][1]);
    if (!rs_isdir(DISK("usr/bin"))) {
        rs_note("ditto: 디스크의 /usr/bin이 디렉터리가 아닙니다");
        return -1;
    }

    /* Ditto's system, from the boot image. */
    const char *ul = DISK("usr/lib/ditto");
    char cur[PATH_MAX];
    if (rs_lexists(ul) && !rs_ours(ul, cur, sizeof cur)) {
        char aside[PATH_MAX];
        snprintf(aside, sizeof aside, "%s.old", ul);
        if (rename(ul, aside) < 0) {
            rs_note("ditto: %s를 치우지 못했습니다: %s", ul, strerror(errno));
            return -1;
        }
    }
    rs_link("usr/lib/ditto", RS_SYSTEM "/lib/ditto");
    if (!rs_islink(ul)) return -1;
    rs_link_commands("bin");
    rs_link_commands("sbin");
    DIR *d = opendir(IMG("lib"));
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' || strcmp(e->d_name, "ditto") == 0) continue;
            char r[PATH_MAX], dr[PATH_MAX];
            snprintf(r, sizeof r, "lib/%s", e->d_name);
            snprintf(dr, sizeof dr, "usr/lib/%s", e->d_name);
            rs_link_tree(r, dr, 0);
        }
        closedir(d);
    }
    d = opendir(IMG("usr"));
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' || strcmp(e->d_name, "bin") == 0 || strcmp(e->d_name, "sbin") == 0) continue;
            char r[PATH_MAX];
            snprintf(r, sizeof r, "usr/%s", e->d_name);
            if (strcmp(e->d_name, "lib") == 0) {
                /* usr/lib/ditto is the link above */
                DIR *d2 = opendir(IMG(r));
                struct dirent *f;
                while (d2 && (f = readdir(d2))) {
                    if (f->d_name[0] == '.' || strcmp(f->d_name, "ditto") == 0) continue;
                    char r2[PATH_MAX];
                    snprintf(r2, sizeof r2, "usr/lib/%s", f->d_name);
                    rs_link_tree(r2, r2, 1);
                }
                if (d2) closedir(d2);
            } else {
                rs_link_tree(r, r, 0);
            }
        }
        closedir(d);
    }

    /* /etc */
    rs_etc_walk("etc", fresh, 0);
    rs_quiet_distro();
    rs_fix_shadow_group();

    /* The desktop user (uid 1000) and its home. */
    char *pw = rs_passwd_of(RS_UID);
    if (pw) {
        char home[PATH_MAX], name[64];
        rs_pw(pw, 5, home, sizeof home);
        rs_pw(pw, 0, name, sizeof name);
        if (strncmp(home, "/.linux/", 8) == 0 || home[0] != '/') {
            snprintf(home, sizeof home, "/home/%s", name);
            rs_note("ditto: %s의 홈을 %s로 바로잡습니다", name, home);
        }
        rs_home(home);
        if (migrating && !rs_done("downloads-1")) {
            char to[PATH_MAX];
            snprintf(to, sizeof to, "%s/다운로드", DISK(home + 1));
            rs_move_into(DISK("root/다운로드"), to);
            rs_mark("downloads-1");
        }
        free(pw);
    }
    /* fish is the login shell (chsh changes it after; this is once) */
    if (!rs_done("shell-fish") && rs_isfile(DISK("usr/bin/fish"))) {
        rs_set_shell(0, "/usr/bin/fish");
        rs_set_shell(RS_UID, "/usr/bin/fish");
        rs_mark("shell-fish");
    }
    /* Windows programs' C:\Program Files and the like, the user's to
       write (installers run as the user) */
    static const char *const win[] = { "Program Files", "Program Files (x86)", "ProgramData", NULL };
    for (int i = 0; win[i]; i++) rs_dir(win[i], 0755, RS_UID);
    /* Korean names for glibc's locales: the C.UTF-8 data under ko_KR, so
       Linux programs run in UTF-8 with LANG=ko_KR.UTF-8 */
    if (rs_isdir(DISK("usr/lib/locale/C.utf8")) && !rs_lexists(DISK("usr/lib/locale/ko_KR.utf8")))
        rs_link("usr/lib/locale/ko_KR.utf8", "C.utf8");

    /* the old layout's own folder, kept but out of sight */
    if (migrating) {
        rs_mkdirs(DISK(RS_STATE), 0755);
        if (rename(DISK("ditto"), DISK(RS_STATE "/legacy")) < 0)
            rs_note("ditto: /ditto를 옮기지 못했습니다: %s", strerror(errno));
    }
    if (fresh) {
        static const char mark[] = "ditto-root 1\n";
        if (rs_write(DISK(RS_STATE "/root"), mark, sizeof mark - 1, 0644) < 0) {
            rs_note("ditto: %s를 쓰지 못했습니다: %s", DISK(RS_STATE "/root"), strerror(errno));
            return -1;
        }
        rs_note("ditto: 디스크가 이제 Ditto의 루트입니다. 바꾼 것은 다시 켜도 남습니다");
    }
    sync();
    return 0;
}

#endif
