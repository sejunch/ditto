/*
 * files.c: commands that work on files and directories.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <fnmatch.h>

#include "cmd.h"

/* ---- shared ---- */

static char *join_path(const char *dir, const char *name)
{
    size_t dl = strlen(dir), nl = strlen(name);
    char *p = malloc(dl + nl + 2);
    if (!p) diex(1, "%s", err_text(ENOMEM));
    memcpy(p, dir, dl);
    size_t k = dl;
    if (dl && dir[dl - 1] != '/') p[k++] = '/';
    memcpy(p + k, name, nl + 1);
    return p;
}

static const char *base_of(const char *path)
{
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    const char *s = path + n;
    while (s > path && s[-1] != '/') s--;
    return s;
}

static void mode_string(mode_t m, char out[11])
{
    out[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b'
           : S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) out[1 + i] = (m & (0400 >> i)) ? rwx[i] : '-';
    if (m & S_ISUID) out[3] = (m & 0100) ? 's' : 'S';
    if (m & S_ISGID) out[6] = (m & 010) ? 's' : 'S';
    if (m & S_ISVTX) out[9] = (m & 01) ? 't' : 'T';
    out[10] = 0;
}

static const char *user_name(uid_t uid, char *buf, size_t n)
{
    struct passwd *pw = getpwuid(uid);
    if (pw) return pw->pw_name;
    snprintf(buf, n, "%u", (unsigned)uid);
    return buf;
}

static const char *group_name(gid_t gid, char *buf, size_t n)
{
    struct group *gr = getgrgid(gid);
    if (gr) return gr->gr_name;
    snprintf(buf, n, "%u", (unsigned)gid);
    return buf;
}

/* "12월 16 02:10", or "2025년 3월  1" for older files. */
static void short_time(time_t t, char *buf, size_t n)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    bool recent = t <= now + 3600 && now - t < 182 * 24 * 3600;
    if (lang_is_korean()) {
        if (recent) snprintf(buf, n, "%2d월 %2d %02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
        else snprintf(buf, n, "%2d월 %2d %5d", tm.tm_mon + 1, tm.tm_mday, tm.tm_year + 1900);
    } else {
        strftime(buf, n, recent ? "%b %e %H:%M" : "%b %e  %Y", &tm);
    }
}

/* ---- ls ---- */

struct ls_opts {
    bool all, almost, longf, human, one, dir_itself, recursive, reverse, by_time, by_size, classify, color,
        inode, numeric;
    int cols;
};

struct entry {
    char *name;
    char *path;
    struct stat st;
    bool ok;
    char *link;
};

static struct ls_opts lo;

static int cmp_entry(const void *a, const void *b)
{
    const struct entry *x = a, *y = b;
    int r = 0;
    if (lo.by_time) {
        if (x->st.st_mtim.tv_sec != y->st.st_mtim.tv_sec) r = x->st.st_mtim.tv_sec > y->st.st_mtim.tv_sec ? -1 : 1;
        else if (x->st.st_mtim.tv_nsec != y->st.st_mtim.tv_nsec) r = x->st.st_mtim.tv_nsec > y->st.st_mtim.tv_nsec ? -1 : 1;
    } else if (lo.by_size) {
        if (x->st.st_size != y->st.st_size) r = x->st.st_size > y->st.st_size ? -1 : 1;
    }
    if (!r) r = strcmp(x->name, y->name);
    return lo.reverse ? -r : r;
}

static const char *color_of(const struct entry *e)
{
    if (!lo.color || !e->ok) return NULL;
    mode_t m = e->st.st_mode;
    if (S_ISDIR(m)) return "\033[1;34m";
    if (S_ISLNK(m)) return "\033[1;36m";
    if (S_ISCHR(m) || S_ISBLK(m)) return "\033[1;33m";
    if (S_ISFIFO(m) || S_ISSOCK(m)) return "\033[35m";
    if (m & 0111) return "\033[1;32m";
    return NULL;
}

static char class_of(const struct entry *e)
{
    if (!lo.classify || !e->ok) return 0;
    mode_t m = e->st.st_mode;
    if (S_ISDIR(m)) return '/';
    if (S_ISLNK(m)) return '@';
    if (S_ISFIFO(m)) return '|';
    if (S_ISSOCK(m)) return '=';
    if (m & 0111) return '*';
    return 0;
}

static int name_width(const struct entry *e) { return text_width(e->name) + (class_of(e) ? 1 : 0); }

static void print_name(const struct entry *e)
{
    const char *c = color_of(e);
    if (c) fputs(c, stdout);
    fputs(e->name, stdout);
    if (c) fputs("\033[0m", stdout);
    char k = class_of(e);
    if (k) putchar(k);
}

static void fill_entry(struct entry *e, const char *dir, const char *name)
{
    e->name = strdup(name);
    e->path = dir ? join_path(dir, name) : strdup(name);
    e->ok = lstat(e->path, &e->st) == 0;
    e->link = NULL;
    if (e->ok && S_ISLNK(e->st.st_mode) && lo.longf) {
        char buf[PATH_MAX];
        ssize_t n = readlink(e->path, buf, sizeof buf - 1);
        if (n >= 0) {
            buf[n] = 0;
            e->link = strdup(buf);
        }
    }
}

static void free_entries(struct entry *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(v[i].name);
        free(v[i].path);
        free(v[i].link);
    }
    free(v);
}

static void print_long(struct entry *v, size_t n)
{
    int wl = 1, wu = 1, wg = 1, ws = 1;
    char tmp[64];
    for (size_t i = 0; i < n; i++) {
        struct stat *s = &v[i].st;
        int k = snprintf(tmp, sizeof tmp, "%lu", (unsigned long)s->st_nlink);
        if (k > wl) wl = k;
        k = text_width(lo.numeric ? (snprintf(tmp, sizeof tmp, "%u", s->st_uid), tmp) : user_name(s->st_uid, tmp, sizeof tmp));
        if (k > wu) wu = k;
        k = text_width(lo.numeric ? (snprintf(tmp, sizeof tmp, "%u", s->st_gid), tmp) : group_name(s->st_gid, tmp, sizeof tmp));
        if (k > wg) wg = k;
        if (S_ISCHR(s->st_mode) || S_ISBLK(s->st_mode)) k = snprintf(tmp, sizeof tmp, "%u, %u", major(s->st_rdev), minor(s->st_rdev));
        else if (lo.human) { human_size(tmp, sizeof tmp, (unsigned long long)s->st_size); k = (int)strlen(tmp); }
        else k = snprintf(tmp, sizeof tmp, "%lld", (long long)s->st_size);
        if (k > ws) ws = k;
    }
    for (size_t i = 0; i < n; i++) {
        struct entry *e = &v[i];
        if (!e->ok) {
            warne("%s", e->path);
            continue;
        }
        struct stat *s = &e->st;
        char mode[11], ub[32], gb[32], size[32], when[64];
        mode_string(s->st_mode, mode);
        if (S_ISCHR(s->st_mode) || S_ISBLK(s->st_mode)) snprintf(size, sizeof size, "%u, %u", major(s->st_rdev), minor(s->st_rdev));
        else if (lo.human) human_size(size, sizeof size, (unsigned long long)s->st_size);
        else snprintf(size, sizeof size, "%lld", (long long)s->st_size);
        short_time(s->st_mtim.tv_sec, when, sizeof when);
        const char *u = lo.numeric ? (snprintf(ub, sizeof ub, "%u", s->st_uid), ub) : user_name(s->st_uid, ub, sizeof ub);
        const char *g = lo.numeric ? (snprintf(gb, sizeof gb, "%u", s->st_gid), gb) : group_name(s->st_gid, gb, sizeof gb);
        if (lo.inode) printf("%8lu ", (unsigned long)s->st_ino);
        printf("%s %*lu %s%*s %s%*s %*s %s ", mode, wl, (unsigned long)s->st_nlink, u, wu - text_width(u), "", g,
               wg - text_width(g), "", ws, size, when);
        print_name(e);
        if (e->link) printf(" -> %s", e->link);
        putchar('\n');
    }
}

static void print_columns(struct entry *v, size_t n)
{
    if (n == 0) return;
    if (lo.one || lo.cols <= 0) {
        for (size_t i = 0; i < n; i++) {
            if (lo.inode) printf("%lu ", (unsigned long)v[i].st.st_ino);
            print_name(&v[i]);
            putchar('\n');
        }
        return;
    }
    int widest = 1;
    for (size_t i = 0; i < n; i++) {
        int w = name_width(&v[i]) + (lo.inode ? 9 : 0);
        if (w > widest) widest = w;
    }
    int colw = widest + 2;
    size_t per = (size_t)(lo.cols / colw);
    if (per < 1) per = 1;
    size_t rows = (n + per - 1) / per;
    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < per; c++) {
            size_t i = c * rows + r;
            if (i >= n) break;
            if (lo.inode) printf("%8lu ", (unsigned long)v[i].st.st_ino);
            print_name(&v[i]);
            if ((c + 1) * rows + r < n) printf("%*s", colw - name_width(&v[i]) - (lo.inode ? 9 : 0), "");
        }
        putchar('\n');
    }
}

static void show_list(struct entry *v, size_t n)
{
    qsort(v, n, sizeof *v, cmp_entry);
    if (lo.longf) print_long(v, n);
    else print_columns(v, n);
}

static int list_dir(const char *path, bool header, bool *first)
{
    DIR *d = opendir(path);
    if (!d) {
        warne("%s", path);
        return 1;
    }
    struct entry *v = NULL;
    size_t n = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && !lo.all) {
            if (!lo.almost) continue;
            if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            v = realloc(v, cap * sizeof *v);
        }
        fill_entry(&v[n++], path, nm);
    }
    closedir(d);
    if (!*first) putchar('\n');
    *first = false;
    if (header) printf("%s:\n", path);
    if (lo.longf) {
        unsigned long long blocks = 0;
        for (size_t i = 0; i < n; i++)
            if (v[i].ok) blocks += (unsigned long long)v[i].st.st_blocks;
        printf(TR("합계 %llu\n", "total %llu\n"), blocks / 2);
    }
    show_list(v, n);
    int st = 0;
    if (lo.recursive) {
        for (size_t i = 0; i < n; i++) {
            if (!v[i].ok || !S_ISDIR(v[i].st.st_mode)) continue;
            if (strcmp(v[i].name, ".") == 0 || strcmp(v[i].name, "..") == 0) continue;
            st |= list_dir(v[i].path, true, first);
        }
    }
    free_entries(v, n);
    return st;
}

static int ls_main(int argc, char **argv)
{
    memset(&lo, 0, sizeof lo);
    bool tty = isatty(1);
    struct winsize ws;
    lo.cols = 80;
    if (tty && ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col) lo.cols = ws.ws_col;
    const char *c = getenv("COLUMNS");
    if (c && atoi(c) > 0) lo.cols = atoi(c);
    if (!tty) lo.one = true;
    lo.color = tty && getenv("TERM") && strcmp(getenv("TERM"), "dumb") != 0;
    struct opts o;
    opts_init(&o, argc, argv, "aAlh1dRrtSFCinG");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'a': lo.all = true; break;
        case 'A': lo.almost = true; break;
        case 'l': lo.longf = true; break;
        case 'n': lo.longf = lo.numeric = true; break;
        case 'h': lo.human = true; break;
        case '1': lo.one = true; break;
        case 'C': lo.one = false; break;
        case 'd': lo.dir_itself = true; break;
        case 'R': lo.recursive = true; break;
        case 'r': lo.reverse = true; break;
        case 't': lo.by_time = true; break;
        case 'S': lo.by_size = true; break;
        case 'F': lo.classify = true; break;
        case 'i': lo.inode = true; break;
        case 'G': lo.color = false; break;
        default: usage();
        }
    }
    int nargs = argc - o.ind;
    char *dot[] = { (char *)"." };
    char **args = nargs ? argv + o.ind : dot;
    if (!nargs) nargs = 1;
    /* files first, then directories */
    struct entry *files = calloc((size_t)nargs, sizeof *files);
    size_t nf = 0;
    int st = 0;
    char **dirs = calloc((size_t)nargs, sizeof *dirs);
    size_t nd = 0;
    for (int i = 0; i < nargs; i++) {
        struct stat s;
        if (stat(args[i], &s) < 0 && lstat(args[i], &s) < 0) {
            warne("%s", args[i]);
            st = 2;
            continue;
        }
        if (S_ISDIR(s.st_mode) && !lo.dir_itself) dirs[nd++] = args[i];
        else fill_entry(&files[nf++], NULL, args[i]);
    }
    bool first = true;
    if (nf) {
        show_list(files, nf);
        first = false;
    }
    for (size_t i = 0; i < nd; i++) st |= list_dir(dirs[i], nargs > 1 || lo.recursive, &first) ? 1 : 0;
    free_entries(files, nf);
    free(dirs);
    return st;
}

/* ---- cat ---- */

static int cat_main(int argc, char **argv)
{
    bool number = false, nonblank = false, show_ends = false, squeeze = false;
    struct opts o;
    opts_init(&o, argc, argv, "nbEsu");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'n': number = true; break;
        case 'b': number = nonblank = true; break;
        case 'E': show_ends = true; break;
        case 's': squeeze = true; break;
        case 'u': break;
        default: usage();
        }
    }
    int st = 0;
    char *dash[] = { (char *)"-" };
    int n = argc - o.ind;
    char **files = n ? argv + o.ind : dash;
    if (!n) n = 1;
    long line = 1;
    bool plain = !number && !show_ends && !squeeze;
    for (int i = 0; i < n; i++) {
        if (plain) {
            int fd = strcmp(files[i], "-") == 0 ? 0 : open(files[i], O_RDONLY | O_CLOEXEC);
            if (fd < 0) {
                warne("%s", files[i]);
                st = 1;
                continue;
            }
            char buf[65536];
            ssize_t r;
            fflush(stdout);
            while ((r = read(fd, buf, sizeof buf)) > 0) {
                for (ssize_t off = 0; off < r;) {
                    ssize_t w = write(1, buf + off, (size_t)(r - off));
                    if (w < 0) {
                        if (errno == EINTR) continue;
                        if (errno != EPIPE) warne(TR("쓰기 오류", "write error"));
                        return 1;
                    }
                    off += w;
                }
            }
            if (r < 0) {
                warne("%s", files[i]);
                st = 1;
            }
            if (fd) close(fd);
            continue;
        }
        FILE *f = open_input(files[i]);
        if (!f) {
            st = 1;
            continue;
        }
        size_t len;
        char *l;
        bool prev_blank = false;
        while ((l = read_line(f, &len))) {
            bool blank = len == 0 || (len == 1 && l[0] == '\n');
            if (squeeze && blank && prev_blank) continue;
            prev_blank = blank;
            if (number && !(nonblank && blank)) printf("%6ld\t", line++);
            bool nl = len && l[len - 1] == '\n';
            fwrite(l, 1, nl ? len - 1 : len, stdout);
            if (nl) fputs(show_ends ? "$\n" : "\n", stdout);
        }
        close_input(f);
    }
    return st;
}

/* ---- mkdir, rmdir ---- */

static int make_dirs(const char *path, mode_t mode, bool verbose)
{
    char *p = strdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(p, 0777) < 0 && errno != EEXIST) {
            warne("%s", p);
            free(p);
            return 1;
        }
        *s = '/';
    }
    int r = mkdir(p, mode);
    if (r < 0 && errno == EEXIST) {
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) r = 0;
    } else if (r == 0 && verbose) {
        printf(TR("디렉터리를 만들었습니다: '%s'\n", "created directory '%s'\n"), p);
    }
    if (r < 0) warne("%s", p);
    free(p);
    return r < 0;
}

static mode_t parse_mode_simple(const char *s)
{
    char *end;
    long m = strtol(s, &end, 8);
    if (*end || m < 0 || m > 07777) diex(2, TR("잘못된 권한입니다: %s", "invalid mode: %s"), s);
    return (mode_t)m;
}

static int mkdir_main(int argc, char **argv)
{
    bool parents = false, verbose = false;
    mode_t mode = 0777;
    struct opts o;
    opts_init(&o, argc, argv, "pvm:");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'p': parents = true; break;
        case 'v': verbose = true; break;
        case 'm': mode = parse_mode_simple(o.val); break;
        default: usage();
        }
    }
    if (o.ind >= argc) usage();
    int st = 0;
    for (int i = o.ind; i < argc; i++) {
        if (parents) {
            st |= make_dirs(argv[i], mode, verbose);
        } else if (mkdir(argv[i], mode) < 0) {
            warne(TR("'%s' 디렉터리를 만들 수 없습니다", "cannot create directory '%s'"), argv[i]);
            st = 1;
        } else if (verbose) {
            printf(TR("디렉터리를 만들었습니다: '%s'\n", "created directory '%s'\n"), argv[i]);
        }
        if (mode != 0777 && (mode & ~0777)) chmod(argv[i], mode);
    }
    return st;
}

static int rmdir_main(int argc, char **argv)
{
    bool parents = false;
    struct opts o;
    opts_init(&o, argc, argv, "p");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'p') parents = true;
        else usage();
    }
    if (o.ind >= argc) usage();
    int st = 0;
    for (int i = o.ind; i < argc; i++) {
        char *p = strdup(argv[i]);
        for (;;) {
            if (rmdir(p) < 0) {
                warne(TR("'%s' 디렉터리를 지울 수 없습니다", "failed to remove '%s'"), p);
                st = 1;
                break;
            }
            if (!parents) break;
            char *slash = strrchr(p, '/');
            while (slash && slash > p && slash[1] == 0) { *slash = 0; slash = strrchr(p, '/'); }
            if (!slash || slash == p) break;
            *slash = 0;
        }
        free(p);
    }
    return st;
}

/* ---- rm ---- */

static bool rm_force, rm_recursive, rm_verbose, rm_interactive;

static bool ask(const char *fmt, const char *path)
{
    fprintf(stderr, "%s: ", prog);
    fprintf(stderr, fmt, path);
    fflush(stderr);
    char buf[32];
    if (!fgets(buf, sizeof buf, stdin)) return false;
    return buf[0] == 'y' || buf[0] == 'Y' || strncmp(buf, "예", 3) == 0 || strncmp(buf, "네", 3) == 0 ||
           strncmp(buf, "ㅇ", 3) == 0;
}

static int remove_path(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) {
        if (rm_force && errno == ENOENT) return 0;
        warne(TR("'%s'를 지울 수 없습니다", "cannot remove '%s'"), path);
        return 1;
    }
    if (S_ISDIR(st.st_mode)) {
        if (!rm_recursive) {
            warnx(TR("'%s'는 디렉터리입니다 (지우려면 -r)", "cannot remove '%s': Is a directory (use -r)"), path);
            return 1;
        }
        DIR *d = opendir(path);
        if (!d) {
            warne("%s", path);
            return 1;
        }
        int r = 0;
        struct dirent *de;
        /* collect first: removing while reading is fragile */
        char **names = NULL;
        size_t n = 0, cap = 0;
        while ((de = readdir(d))) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            if (n == cap) {
                cap = cap ? cap * 2 : 32;
                names = realloc(names, cap * sizeof *names);
            }
            names[n++] = join_path(path, de->d_name);
        }
        closedir(d);
        for (size_t i = 0; i < n; i++) {
            r |= remove_path(names[i]);
            free(names[i]);
        }
        free(names);
        if (rm_interactive && !ask(TR("디렉터리 '%s'를 지울까요? ", "remove directory '%s'? "), path)) return r;
        if (rmdir(path) < 0) {
            warne(TR("'%s'를 지울 수 없습니다", "cannot remove '%s'"), path);
            return 1;
        }
        if (rm_verbose) printf(TR("지웠습니다: '%s'\n", "removed directory '%s'\n"), path);
        return r;
    }
    if (rm_interactive && !ask(TR("'%s'를 지울까요? ", "remove '%s'? "), path)) return 0;
    if (unlink(path) < 0) {
        warne(TR("'%s'를 지울 수 없습니다", "cannot remove '%s'"), path);
        return 1;
    }
    if (rm_verbose) printf(TR("지웠습니다: '%s'\n", "removed '%s'\n"), path);
    return 0;
}

static int rm_main(int argc, char **argv)
{
    rm_force = rm_recursive = rm_verbose = rm_interactive = false;
    struct opts o;
    opts_init(&o, argc, argv, "frRvid");
    int ch;
    bool dirs = false;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'f': rm_force = true; rm_interactive = false; break;
        case 'r': case 'R': rm_recursive = true; break;
        case 'v': rm_verbose = true; break;
        case 'i': rm_interactive = true; rm_force = false; break;
        case 'd': dirs = true; break;
        default: usage();
        }
    }
    if (o.ind >= argc) {
        if (rm_force) return 0;
        usage();
    }
    int st = 0;
    for (int i = o.ind; i < argc; i++) {
        const char *b = base_of(argv[i]);
        if (strcmp(b, ".") == 0 || strcmp(b, "..") == 0 || strcmp(argv[i], "/") == 0) {
            warnx(TR("'%s'는 지우지 않습니다", "refusing to remove '%s'"), argv[i]);
            st = 1;
            continue;
        }
        if (dirs && !rm_recursive) {
            struct stat s;
            if (lstat(argv[i], &s) == 0 && S_ISDIR(s.st_mode)) {
                if (rmdir(argv[i]) < 0) {
                    warne(TR("'%s'를 지울 수 없습니다", "cannot remove '%s'"), argv[i]);
                    st = 1;
                }
                continue;
            }
        }
        st |= remove_path(argv[i]);
    }
    return st;
}

/* ---- cp, mv ---- */

static bool cp_recursive, cp_force, cp_verbose, cp_preserve, cp_noclobber, cp_deref = true;

static int copy_file_data(const char *src, const char *dst, const struct stat *st)
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) {
        warne("%s", src);
        return 1;
    }
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st->st_mode & 07777);
    if (out < 0 && cp_force && errno == EACCES) {
        unlink(dst);
        out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st->st_mode & 07777);
    }
    if (out < 0) {
        warne("%s", dst);
        close(in);
        return 1;
    }
    char buf[65536];
    ssize_t r;
    int err = 0;
    while ((r = read(in, buf, sizeof buf)) > 0) {
        for (ssize_t off = 0; off < r;) {
            ssize_t w = write(out, buf + off, (size_t)(r - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                warne("%s", dst);
                err = 1;
                goto done;
            }
            off += w;
        }
    }
    if (r < 0) {
        warne("%s", src);
        err = 1;
    }
done:
    close(in);
    if (close(out) < 0 && !err) {
        warne("%s", dst);
        err = 1;
    }
    return err;
}

static void preserve(const char *dst, const struct stat *st)
{
    struct timespec ts[2] = { st->st_atim, st->st_mtim };
    utimensat(AT_FDCWD, dst, ts, AT_SYMLINK_NOFOLLOW);
    if (lchown(dst, st->st_uid, st->st_gid) == 0 && !S_ISLNK(st->st_mode)) chmod(dst, st->st_mode & 07777);
}

static int copy_path(const char *src, const char *dst, bool top)
{
    struct stat st;
    int r = (cp_deref && top) || (cp_deref && !cp_recursive) ? stat(src, &st) : lstat(src, &st);
    if (r < 0) {
        warne("%s", src);
        return 1;
    }
    struct stat dst_st;
    if (stat(dst, &dst_st) == 0 && dst_st.st_dev == st.st_dev && dst_st.st_ino == st.st_ino) {
        warnx(TR("'%s'와 '%s'는 같은 파일입니다", "'%s' and '%s' are the same file"), src, dst);
        return 1;
    }
    if (cp_noclobber && lstat(dst, &dst_st) == 0 && !S_ISDIR(st.st_mode)) return 0;
    int err = 0;
    if (S_ISDIR(st.st_mode)) {
        if (!cp_recursive) {
            warnx(TR("'%s'는 디렉터리라서 건너뜁니다 (-r을 쓰세요)", "omitting directory '%s' (use -r)"), src);
            return 1;
        }
        if (mkdir(dst, (st.st_mode & 07777) | 0700) < 0 && errno != EEXIST) {
            warne("%s", dst);
            return 1;
        }
        DIR *d = opendir(src);
        if (!d) {
            warne("%s", src);
            return 1;
        }
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char *s = join_path(src, de->d_name), *t = join_path(dst, de->d_name);
            err |= copy_path(s, t, false);
            free(s);
            free(t);
        }
        closedir(d);
        chmod(dst, st.st_mode & 07777);
    } else if (S_ISLNK(st.st_mode)) {
        char buf[PATH_MAX];
        ssize_t n = readlink(src, buf, sizeof buf - 1);
        if (n < 0) {
            warne("%s", src);
            return 1;
        }
        buf[n] = 0;
        unlink(dst);
        if (symlink(buf, dst) < 0) {
            warne("%s", dst);
            return 1;
        }
    } else if (S_ISREG(st.st_mode)) {
        err = copy_file_data(src, dst, &st);
    } else if (cp_recursive) {
        unlink(dst);
        if (S_ISFIFO(st.st_mode) ? mkfifo(dst, st.st_mode & 07777) : mknod(dst, st.st_mode, st.st_rdev)) {
            warne("%s", dst);
            return 1;
        }
    } else {
        err = copy_file_data(src, dst, &st);
    }
    if (!err && cp_preserve) preserve(dst, &st);
    if (!err && cp_verbose) printf("'%s' -> '%s'\n", src, dst);
    return err;
}

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int cp_main(int argc, char **argv)
{
    cp_recursive = cp_force = cp_verbose = cp_preserve = cp_noclobber = false;
    cp_deref = true;
    struct opts o;
    opts_init(&o, argc, argv, "rRfvpaPLnT");
    int ch;
    bool no_target_dir = false;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'r': case 'R': cp_recursive = true; cp_deref = false; break;
        case 'a': cp_recursive = cp_preserve = true; cp_deref = false; break;
        case 'f': cp_force = true; break;
        case 'v': cp_verbose = true; break;
        case 'p': cp_preserve = true; break;
        case 'P': cp_deref = false; break;
        case 'L': cp_deref = true; break;
        case 'n': cp_noclobber = true; break;
        case 'T': no_target_dir = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    if (n < 2) usage();
    const char *target = argv[argc - 1];
    if (!no_target_dir && is_dir(target)) {
        int st = 0;
        for (int i = o.ind; i < argc - 1; i++) {
            char *t = join_path(target, base_of(argv[i]));
            st |= copy_path(argv[i], t, true);
            free(t);
        }
        return st;
    }
    if (n > 2) diex(1, TR("'%s'는 디렉터리가 아닙니다", "target '%s' is not a directory"), target);
    return copy_path(argv[o.ind], target, true);
}

static int move_path(const char *src, const char *dst, bool force, bool noclobber, bool verbose)
{
    struct stat ds;
    if (noclobber && lstat(dst, &ds) == 0) return 0;
    (void)force;
    if (rename(src, dst) == 0) {
        if (verbose) printf(TR("'%s' -> '%s' (옮김)\n", "renamed '%s' -> '%s'\n"), src, dst);
        return 0;
    }
    if (errno != EXDEV) {
        warne(TR("'%s'를 '%s'로 옮길 수 없습니다", "cannot move '%s' to '%s'"), src, dst);
        return 1;
    }
    /* across file systems: copy, then remove */
    cp_recursive = cp_preserve = true;
    cp_deref = false;
    cp_verbose = false;
    if (copy_path(src, dst, true)) return 1;
    rm_recursive = true;
    rm_force = true;
    rm_verbose = rm_interactive = false;
    int r = remove_path(src);
    if (!r && verbose) printf(TR("'%s' -> '%s' (옮김)\n", "renamed '%s' -> '%s'\n"), src, dst);
    return r;
}

static int mv_main(int argc, char **argv)
{
    bool force = false, noclobber = false, verbose = false, no_target_dir = false;
    struct opts o;
    opts_init(&o, argc, argv, "fnviT");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'f': force = true; noclobber = false; break;
        case 'n': noclobber = true; break;
        case 'v': verbose = true; break;
        case 'i': break;
        case 'T': no_target_dir = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    if (n < 2) usage();
    const char *target = argv[argc - 1];
    /* "mv Photos photos" on FAT or exFAT: the target is the source itself
     * under another case, and the name is what changes. */
    struct stat ss, ts;
    if (n == 2 && lstat(argv[o.ind], &ss) == 0 && stat(target, &ts) == 0 && ss.st_dev == ts.st_dev &&
        ss.st_ino == ts.st_ino && strcmp(base_of(argv[o.ind]), base_of(target)) != 0)
        no_target_dir = true;
    if (!no_target_dir && is_dir(target)) {
        int st = 0;
        for (int i = o.ind; i < argc - 1; i++) {
            char *t = join_path(target, base_of(argv[i]));
            st |= move_path(argv[i], t, force, noclobber, verbose);
            free(t);
        }
        return st;
    }
    if (n > 2) diex(1, TR("'%s'는 디렉터리가 아닙니다", "target '%s' is not a directory"), target);
    return move_path(argv[o.ind], target, force, noclobber, verbose);
}

/* ---- ln ---- */

static int ln_main(int argc, char **argv)
{
    bool sym = false, force = false, verbose = false, no_deref = false;
    struct opts o;
    opts_init(&o, argc, argv, "sfvnT");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 's': sym = true; break;
        case 'f': force = true; break;
        case 'v': verbose = true; break;
        case 'n': case 'T': no_deref = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    if (n < 1) usage();
    if (n == 1) {
        /* ln -s /a/b  ->  ./b */
        argv[argc] = (char *)".";
        argc++;
        n = 2;
    }
    const char *target = argv[argc - 1];
    struct stat st;
    bool into_dir = n > 2 || (lstat(target, &st) == 0 && (no_deref ? S_ISDIR(st.st_mode) : is_dir(target)));
    if (n > 2 && !is_dir(target)) diex(1, TR("'%s'는 디렉터리가 아닙니다", "target '%s' is not a directory"), target);
    int rc = 0;
    for (int i = o.ind; i < argc - 1; i++) {
        char *dst = into_dir ? join_path(target, base_of(argv[i])) : strdup(target);
        if (force) unlink(dst);
        int r = sym ? symlink(argv[i], dst) : link(argv[i], dst);
        if (r < 0) {
            warne(TR("'%s' 링크를 만들 수 없습니다", "failed to create link '%s'"), dst);
            rc = 1;
        } else if (verbose) {
            printf("'%s' -> '%s'\n", dst, argv[i]);
        }
        free(dst);
    }
    return rc;
}

/* ---- touch ---- */

static int touch_main(int argc, char **argv)
{
    bool no_create = false;
    const char *ref = NULL, *date = NULL;
    struct opts o;
    opts_init(&o, argc, argv, "cr:d:t:am");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'c': no_create = true; break;
        case 'r': ref = o.val; break;
        case 'd': case 't': date = o.val; break;
        case 'a': case 'm': break;
        default: usage();
        }
    }
    if (o.ind >= argc) usage();
    struct timespec ts[2] = { { 0, UTIME_NOW }, { 0, UTIME_NOW } };
    if (ref) {
        struct stat st;
        if (stat(ref, &st) < 0) diee(1, "%s", ref);
        ts[0] = st.st_atim;
        ts[1] = st.st_mtim;
    } else if (date) {
        /* @SECONDS or YYYY-MM-DD[ HH:MM[:SS]] or [[CC]YY]MMDDhhmm[.ss] */
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        time_t t;
        if (date[0] == '@') t = (time_t)atoll(date + 1);
        else {
            int y, mo, d, h = 0, mi = 0, s = 0;
            if (sscanf(date, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) >= 3 ||
                sscanf(date, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) >= 3) {
                tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
                tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = s;
            } else if (strlen(date) >= 12 && sscanf(date, "%4d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi) == 5) {
                const char *dot = strchr(date, '.');
                tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
                tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = dot ? atoi(dot + 1) : 0;
            } else {
                diex(1, TR("알 수 없는 날짜 형식입니다: %s", "invalid date format: %s"), date);
            }
            tm.tm_isdst = -1;
            t = mktime(&tm);
        }
        ts[0].tv_sec = ts[1].tv_sec = t;
        ts[0].tv_nsec = ts[1].tv_nsec = 0;
    }
    int st = 0;
    for (int i = o.ind; i < argc; i++) {
        if (utimensat(AT_FDCWD, argv[i], ts, 0) == 0) continue;
        if (errno != ENOENT) {
            warne("%s", argv[i]);
            st = 1;
            continue;
        }
        if (no_create) continue;
        int fd = open(argv[i], O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (fd < 0) {
            warne("%s", argv[i]);
            st = 1;
            continue;
        }
        if (ref || date) futimens(fd, ts);
        close(fd);
    }
    return st;
}

/* ---- chmod ---- */

/* Symbolic modes: [ugoa]*[+-=][rwxXst]*, comma separated. */
static bool apply_mode(const char *spec, mode_t old, bool isdir, mode_t *out)
{
    char *end;
    long v = strtol(spec, &end, 8);
    if (*spec >= '0' && *spec <= '7' && !*end) {
        if (v < 0 || v > 07777) return false;
        *out = (mode_t)v;
        return true;
    }
    mode_t m = old & 07777;
    mode_t um = umask(0);
    umask(um);
    const char *p = spec;
    while (*p) {
        mode_t who = 0;
        for (; *p && strchr("ugoa", *p); p++) {
            if (*p == 'u') who |= 04700;
            if (*p == 'g') who |= 02070;
            if (*p == 'o') who |= 01007;
            if (*p == 'a') who |= 07777;
        }
        bool explicit_who = who != 0;
        if (!who) who = 07777;
        if (!*p || !strchr("+-=", *p)) return false;
        while (*p && strchr("+-=", *p)) {
            char op = *p++;
            mode_t bits = 0;
            for (; *p && strchr("rwxXstugo", *p); p++) {
                switch (*p) {
                case 'r': bits |= 0444; break;
                case 'w': bits |= 0222; break;
                case 'x': bits |= 0111; break;
                case 'X': if (isdir || (old & 0111)) bits |= 0111; break;
                case 's': bits |= 06000; break;
                case 't': bits |= 01000; break;
                case 'u': bits |= (m & 0700) | (m & 0700) >> 3 | (m & 0700) >> 6; break;
                case 'g': bits |= (m & 070) << 3 | (m & 070) | (m & 070) >> 3; break;
                case 'o': bits |= (m & 07) << 6 | (m & 07) << 3 | (m & 07); break;
                }
            }
            bits &= who;
            if (!explicit_who) bits &= ~um | 07000;
            if (op == '+') m |= bits;
            else if (op == '-') m &= ~bits;
            else m = (m & ~(who & 0777)) | bits;
        }
        if (*p == ',') p++;
        else if (*p) return false;
    }
    *out = m;
    return true;
}

static int chmod_path(const char *spec, const char *path, bool recursive, bool verbose)
{
    struct stat st;
    if (stat(path, &st) < 0) {
        warne("%s", path);
        return 1;
    }
    mode_t m;
    if (!apply_mode(spec, st.st_mode, S_ISDIR(st.st_mode), &m)) diex(2, TR("잘못된 권한입니다: %s", "invalid mode: %s"), spec);
    int r = 0;
    if (chmod(path, m) < 0) {
        warne("%s", path);
        r = 1;
    } else if (verbose) {
        printf(TR("'%s'의 권한: %04o -> %04o\n", "mode of '%s' changed from %04o to %04o\n"), path,
               (unsigned)(st.st_mode & 07777), (unsigned)m);
    }
    if (recursive && S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) {
            warne("%s", path);
            return 1;
        }
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char *p = join_path(path, de->d_name);
            struct stat ls;
            if (lstat(p, &ls) == 0 && !S_ISLNK(ls.st_mode)) r |= chmod_path(spec, p, true, verbose);
            free(p);
        }
        closedir(d);
    }
    return r;
}

static int chmod_main(int argc, char **argv)
{
    bool recursive = false, verbose = false;
    int i = 1;
    /* "-x" is a mode, not an option: only take known letters */
    for (; i < argc && argv[i][0] == '-' && argv[i][1] && strspn(argv[i] + 1, "Rv") == strlen(argv[i] + 1); i++) {
        if (strchr(argv[i], 'R')) recursive = true;
        if (strchr(argv[i], 'v')) verbose = true;
    }
    if (i < argc && strcmp(argv[i], "--") == 0) i++;
    if (argc - i < 2) usage();
    const char *spec = argv[i++];
    int st = 0;
    for (; i < argc; i++) st |= chmod_path(spec, argv[i], recursive, verbose);
    return st;
}


/* ---- chown ---- */

/* A user or group: a number, or a name from /etc/passwd or /etc/group. */
static bool owner_id(const char *s, bool group, unsigned *out)
{
    char *end;
    unsigned long n = strtoul(s, &end, 10);
    if (*s && !*end) { *out = (unsigned)n; return true; }
    if (group) {
        struct group *g = getgrnam(s);
        if (g) *out = g->gr_gid;
        return g != NULL;
    }
    struct passwd *p = getpwnam(s);
    if (p) *out = p->pw_uid;
    return p != NULL;
}

static int chown_path(uid_t uid, gid_t gid, const char *path, bool recursive, bool nofollow)
{
    int r = 0;
    if ((nofollow ? lchown(path, uid, gid) : chown(path, uid, gid)) < 0) {
        warne("%s", path);
        r = 1;
    }
    struct stat st;
    if (recursive && lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) {
            warne("%s", path);
            return 1;
        }
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char *p = join_path(path, de->d_name);
            r |= chown_path(uid, gid, p, true, true);      /* links in the tree: the link itself */
            free(p);
        }
        closedir(d);
    }
    return r;
}

static int chown_main(int argc, char **argv)
{
    bool recursive = false, nofollow = false;
    struct opts o;
    opts_init(&o, argc, argv, "Rh");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'R') recursive = true;
        else if (ch == 'h') nofollow = true;
        else usage();
    }
    if (argc - o.ind < 2) usage();
    char *spec = argv[o.ind++];
    char *colon = strchr(spec, ':');
    if (!colon) colon = strchr(spec, '.');
    uid_t uid = (uid_t)-1;
    gid_t gid = (gid_t)-1;
    unsigned v;
    if (colon) *colon = 0;
    if (*spec) {
        if (!owner_id(spec, false, &v)) diex(2, TR("%s라는 사용자가 없습니다", "invalid user: %s"), spec);
        uid = v;
    }
    if (colon && colon[1]) {
        if (!owner_id(colon + 1, true, &v)) diex(2, TR("%s라는 그룹이 없습니다", "invalid group: %s"), colon + 1);
        gid = v;
    } else if (colon && *spec) {
        struct passwd *p = getpwuid(uid);     /* "user:": the user's own group */
        if (p) gid = p->pw_gid;
    }
    int st = 0;
    for (int i = o.ind; i < argc; i++) st |= chown_path(uid, gid, argv[i], recursive, nofollow);
    return st;
}
/* ---- stat ---- */

static const char *type_name(mode_t m)
{
    if (S_ISREG(m)) return TR("일반 파일", "regular file");
    if (S_ISDIR(m)) return TR("디렉터리", "directory");
    if (S_ISLNK(m)) return TR("심볼릭 링크", "symbolic link");
    if (S_ISCHR(m)) return TR("문자 장치", "character special file");
    if (S_ISBLK(m)) return TR("블록 장치", "block special file");
    if (S_ISFIFO(m)) return TR("파이프(FIFO)", "fifo");
    if (S_ISSOCK(m)) return TR("소켓", "socket");
    return "?";
}

static void full_time(const struct timespec *ts, char *buf, size_t n)
{
    struct tm tm;
    localtime_r(&ts->tv_sec, &tm);
    char a[64], z[16];
    strftime(a, sizeof a, "%Y-%m-%d %H:%M:%S", &tm);
    strftime(z, sizeof z, "%z", &tm);
    snprintf(buf, n, "%s.%09ld %s", a, ts->tv_nsec, z);
}

static int stat_main(int argc, char **argv)
{
    bool deref = false;
    const char *fmt = NULL;
    struct opts o;
    opts_init(&o, argc, argv, "Lc:");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'L': deref = true; break;
        case 'c': fmt = o.val; break;
        default: usage();
        }
    }
    if (o.ind >= argc) usage();
    int rc = 0;
    for (int i = o.ind; i < argc; i++) {
        struct stat st;
        if ((deref ? stat : lstat)(argv[i], &st) < 0) {
            warne("%s", argv[i]);
            rc = 1;
            continue;
        }
        char mode[11];
        mode_string(st.st_mode, mode);
        char ub[32], gb[32];
        if (fmt) {
            for (const char *p = fmt; *p; p++) {
                if (*p != '%' || !p[1]) { putchar(*p); continue; }
                switch (*++p) {
                case 'n': fputs(argv[i], stdout); break;
                case 's': printf("%lld", (long long)st.st_size); break;
                case 'a': printf("%o", (unsigned)(st.st_mode & 07777)); break;
                case 'A': fputs(mode, stdout); break;
                case 'F': fputs(type_name(st.st_mode), stdout); break;
                case 'u': printf("%u", st.st_uid); break;
                case 'g': printf("%u", st.st_gid); break;
                case 'U': fputs(user_name(st.st_uid, ub, sizeof ub), stdout); break;
                case 'G': fputs(group_name(st.st_gid, gb, sizeof gb), stdout); break;
                case 'h': printf("%lu", (unsigned long)st.st_nlink); break;
                case 'i': printf("%lu", (unsigned long)st.st_ino); break;
                case 'b': printf("%lld", (long long)st.st_blocks); break;
                case 'Y': printf("%lld", (long long)st.st_mtim.tv_sec); break;
                case 'X': printf("%lld", (long long)st.st_atim.tv_sec); break;
                case 'Z': printf("%lld", (long long)st.st_ctim.tv_sec); break;
                case '%': putchar('%'); break;
                default: putchar('%'); putchar(*p);
                }
            }
            putchar('\n');
            continue;
        }
        char ta[96], tm[96], tc[96];
        full_time(&st.st_atim, ta, sizeof ta);
        full_time(&st.st_mtim, tm, sizeof tm);
        full_time(&st.st_ctim, tc, sizeof tc);
        if (lang_is_korean()) {
            printf("  파일: %s\n", argv[i]);
            printf("  크기: %-12lld 블록: %-8lld 종류: %s\n", (long long)st.st_size, (long long)st.st_blocks,
                   type_name(st.st_mode));
            printf("  장치: %u,%u  아이노드: %lu  링크: %lu\n", major(st.st_dev), minor(st.st_dev),
                   (unsigned long)st.st_ino, (unsigned long)st.st_nlink);
            printf("  권한: (%04o/%s)  소유자: (%u/%s)  그룹: (%u/%s)\n", (unsigned)(st.st_mode & 07777), mode,
                   st.st_uid, user_name(st.st_uid, ub, sizeof ub), st.st_gid, group_name(st.st_gid, gb, sizeof gb));
            printf("  읽은 때: %s\n  바뀐 때: %s\n  정보가 바뀐 때: %s\n", ta, tm, tc);
        } else {
            printf("  File: %s\n", argv[i]);
            printf("  Size: %-12lld Blocks: %-8lld %s\n", (long long)st.st_size, (long long)st.st_blocks,
                   type_name(st.st_mode));
            printf("Device: %u,%u  Inode: %lu  Links: %lu\n", major(st.st_dev), minor(st.st_dev),
                   (unsigned long)st.st_ino, (unsigned long)st.st_nlink);
            printf("Access: (%04o/%s)  Uid: (%u/%s)  Gid: (%u/%s)\n", (unsigned)(st.st_mode & 07777), mode, st.st_uid,
                   user_name(st.st_uid, ub, sizeof ub), st.st_gid, group_name(st.st_gid, gb, sizeof gb));
            printf("Access: %s\nModify: %s\nChange: %s\n", ta, tm, tc);
        }
    }
    return rc;
}

/* ---- readlink, realpath, basename, dirname ---- */

static int readlink_main(int argc, char **argv)
{
    bool canon = false, no_nl = false;
    struct opts o;
    opts_init(&o, argc, argv, "fen");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'f' || ch == 'e') canon = true;
        else if (ch == 'n') no_nl = true;
        else usage();
    }
    if (o.ind >= argc) usage();
    int rc = 0;
    for (int i = o.ind; i < argc; i++) {
        char buf[PATH_MAX];
        if (canon) {
            if (!realpath(argv[i], buf)) { rc = 1; continue; }
        } else {
            ssize_t n = readlink(argv[i], buf, sizeof buf - 1);
            if (n < 0) { rc = 1; continue; }
            buf[n] = 0;
        }
        fputs(buf, stdout);
        if (!no_nl) putchar('\n');
    }
    return rc;
}

static int realpath_main(int argc, char **argv)
{
    if (argc < 2) usage();
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char buf[PATH_MAX];
        if (!realpath(argv[i], buf)) {
            warne("%s", argv[i]);
            rc = 1;
            continue;
        }
        puts(buf);
    }
    return rc;
}

static int basename_main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) usage();
    char *p = strdup(argv[1]);
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') p[--n] = 0;
    const char *b = strcmp(p, "/") == 0 ? "/" : base_of(p);
    size_t bl = strlen(b);
    if (argc == 3) {
        size_t sl = strlen(argv[2]);
        if (sl < bl && strcmp(b + bl - sl, argv[2]) == 0) bl -= sl;
    }
    printf("%.*s\n", (int)bl, b);
    free(p);
    return 0;
}

static int dirname_main(int argc, char **argv)
{
    if (argc < 2) usage();
    for (int i = 1; i < argc; i++) {
        char *p = strdup(argv[i]);
        size_t n = strlen(p);
        while (n > 1 && p[n - 1] == '/') p[--n] = 0;
        char *s = strrchr(p, '/');
        if (!s) puts(".");
        else {
            while (s > p && s[-1] == '/') s--;
            if (s == p) puts("/");
            else printf("%.*s\n", (int)(s - p), p);
        }
        free(p);
    }
    return 0;
}

/* ---- du ---- */

static bool du_all, du_summary, du_human, du_bytes;
static int du_depth = -1;

static unsigned long long du_path(const char *path, int depth, int *rc)
{
    struct stat st;
    if (lstat(path, &st) < 0) {
        warne("%s", path);
        *rc = 1;
        return 0;
    }
    unsigned long long total = du_bytes ? (unsigned long long)st.st_size : (unsigned long long)st.st_blocks * 512;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) {
            warne("%s", path);
            *rc = 1;
        } else {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                char *p = join_path(path, de->d_name);
                total += du_path(p, depth + 1, rc);
                free(p);
            }
            closedir(d);
        }
    }
    bool show = (S_ISDIR(st.st_mode) || du_all || depth == 0) && !(du_summary && depth > 0) &&
                (du_depth < 0 || depth <= du_depth);
    if (show) {
        char buf[32];
        if (du_human) human_size(buf, sizeof buf, total);
        else snprintf(buf, sizeof buf, "%llu", du_bytes ? total : (total + 1023) / 1024);
        printf("%s\t%s\n", buf, path);
    }
    return total;
}

static int du_main(int argc, char **argv)
{
    du_all = du_summary = du_human = du_bytes = false;
    du_depth = -1;
    bool total = false;
    struct opts o;
    opts_init(&o, argc, argv, "ashbcd:k");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'a': du_all = true; break;
        case 's': du_summary = true; break;
        case 'h': du_human = true; break;
        case 'b': du_bytes = true; break;
        case 'c': total = true; break;
        case 'd': du_depth = (int)parse_long(o.val, "-d"); break;
        case 'k': break;
        default: usage();
        }
    }
    int rc = 0;
    unsigned long long sum = 0;
    if (o.ind >= argc) sum = du_path(".", 0, &rc);
    for (int i = o.ind; i < argc; i++) sum += du_path(argv[i], 0, &rc);
    if (total) {
        char buf[32];
        if (du_human) human_size(buf, sizeof buf, sum);
        else snprintf(buf, sizeof buf, "%llu", du_bytes ? sum : (sum + 1023) / 1024);
        printf(TR("%s\t합계\n", "%s\ttotal\n"), buf);
    }
    return rc;
}

/* ---- find ---- */

/* A small find: paths, then tests and actions joined by AND, with
 * -o, ! and ( ) for the common cases.  Tests: -name -iname -path -type
 * -size -newer -mtime -maxdepth -mindepth -empty; actions -print
 * -print0 -delete -exec cmd {} ; */

enum f_kind { F_NAME, F_INAME, F_PATH, F_TYPE, F_SIZE, F_NEWER, F_MTIME, F_EMPTY, F_PRINT, F_PRINT0, F_DELETE,
              F_EXEC, F_TRUE, F_AND, F_OR, F_NOT };

struct f_node {
    enum f_kind kind;
    const char *arg;
    char type;
    long long num;
    int cmp;            /* -1 less, 0 exact, 1 more */
    time_t when;
    char **exec_argv;
    int exec_argc;
    struct f_node *a, *b;
};

static char **f_args;
static int f_nargs, f_pos;
static bool f_has_action;
static int f_maxdepth = -1, f_mindepth = 0;
static int f_rc;

static struct f_node *f_new(enum f_kind k)
{
    struct f_node *n = calloc(1, sizeof *n);
    n->kind = k;
    return n;
}

static struct f_node *f_or(void);

static const char *f_need(const char *opt)
{
    if (f_pos >= f_nargs) diex(1, TR("%s 뒤에 값이 필요합니다", "missing argument to %s"), opt);
    return f_args[f_pos++];
}

static void f_numeric(struct f_node *n, const char *s)
{
    n->cmp = 0;
    if (*s == '+') { n->cmp = 1; s++; }
    else if (*s == '-') { n->cmp = -1; s++; }
    char *end;
    n->num = strtoll(s, &end, 10);
    n->type = *end ? *end : 0;
}

static struct f_node *f_primary(void)
{
    if (f_pos >= f_nargs) return f_new(F_TRUE);
    const char *a = f_args[f_pos++];
    struct f_node *n;
    if (strcmp(a, "(") == 0) {
        n = f_or();
        if (f_pos >= f_nargs || strcmp(f_args[f_pos], ")") != 0) diex(1, TR("')'가 없습니다", "missing ')'"));
        f_pos++;
        return n;
    }
    if (strcmp(a, "!") == 0 || strcmp(a, "-not") == 0) {
        n = f_new(F_NOT);
        n->a = f_primary();
        return n;
    }
    if (strcmp(a, "-name") == 0) { n = f_new(F_NAME); n->arg = f_need(a); return n; }
    if (strcmp(a, "-iname") == 0) { n = f_new(F_INAME); n->arg = f_need(a); return n; }
    if (strcmp(a, "-path") == 0 || strcmp(a, "-wholename") == 0) { n = f_new(F_PATH); n->arg = f_need(a); return n; }
    if (strcmp(a, "-type") == 0) { n = f_new(F_TYPE); n->type = f_need(a)[0]; return n; }
    if (strcmp(a, "-size") == 0) { n = f_new(F_SIZE); f_numeric(n, f_need(a)); return n; }
    if (strcmp(a, "-mtime") == 0) { n = f_new(F_MTIME); f_numeric(n, f_need(a)); return n; }
    if (strcmp(a, "-empty") == 0) return f_new(F_EMPTY);
    if (strcmp(a, "-newer") == 0) {
        n = f_new(F_NEWER);
        const char *ref = f_need(a);
        struct stat st;
        if (stat(ref, &st) < 0) diee(1, "%s", ref);
        n->when = st.st_mtim.tv_sec;
        return n;
    }
    if (strcmp(a, "-maxdepth") == 0) { f_maxdepth = (int)parse_long(f_need(a), a); return f_new(F_TRUE); }
    if (strcmp(a, "-mindepth") == 0) { f_mindepth = (int)parse_long(f_need(a), a); return f_new(F_TRUE); }
    if (strcmp(a, "-print") == 0) { f_has_action = true; return f_new(F_PRINT); }
    if (strcmp(a, "-print0") == 0) { f_has_action = true; return f_new(F_PRINT0); }
    if (strcmp(a, "-delete") == 0) { f_has_action = true; f_maxdepth = f_maxdepth; return f_new(F_DELETE); }
    if (strcmp(a, "-exec") == 0) {
        f_has_action = true;
        n = f_new(F_EXEC);
        int start = f_pos;
        while (f_pos < f_nargs && strcmp(f_args[f_pos], ";") != 0) f_pos++;
        if (f_pos >= f_nargs) diex(1, TR("-exec 끝에 ';'가 없습니다", "missing ';' after -exec"));
        n->exec_argc = f_pos - start;
        n->exec_argv = f_args + start;
        f_pos++;
        return n;
    }
    if (strcmp(a, "-true") == 0) return f_new(F_TRUE);
    if (strcmp(a, "-false") == 0) { n = f_new(F_NOT); n->a = f_new(F_TRUE); return n; }
    diex(1, TR("알 수 없는 조건입니다: %s", "unknown predicate: %s"), a);
}

static struct f_node *f_and(void)
{
    struct f_node *l = f_primary();
    while (f_pos < f_nargs && strcmp(f_args[f_pos], "-o") != 0 && strcmp(f_args[f_pos], "-or") != 0 &&
           strcmp(f_args[f_pos], ")") != 0) {
        if (strcmp(f_args[f_pos], "-a") == 0 || strcmp(f_args[f_pos], "-and") == 0) f_pos++;
        struct f_node *n = f_new(F_AND);
        n->a = l;
        n->b = f_primary();
        l = n;
    }
    return l;
}

static struct f_node *f_or(void)
{
    struct f_node *l = f_and();
    while (f_pos < f_nargs && (strcmp(f_args[f_pos], "-o") == 0 || strcmp(f_args[f_pos], "-or") == 0)) {
        f_pos++;
        struct f_node *n = f_new(F_OR);
        n->a = l;
        n->b = f_and();
        l = n;
    }
    return l;
}

static bool f_cmp(const struct f_node *n, long long v)
{
    return n->cmp > 0 ? v > n->num : n->cmp < 0 ? v < n->num : v == n->num;
}

static bool f_eval(struct f_node *n, const char *path, const struct stat *st)
{
    switch (n->kind) {
    case F_TRUE: return true;
    case F_AND: return f_eval(n->a, path, st) && f_eval(n->b, path, st);
    case F_OR: return f_eval(n->a, path, st) || f_eval(n->b, path, st);
    case F_NOT: return !f_eval(n->a, path, st);
    case F_NAME: return fnmatch(n->arg, base_of(path), 0) == 0;
    case F_INAME: return fnmatch(n->arg, base_of(path), FNM_CASEFOLD) == 0;
    case F_PATH: return fnmatch(n->arg, path, 0) == 0;
    case F_TYPE: {
        mode_t m = st->st_mode;
        switch (n->type) {
        case 'f': return S_ISREG(m);
        case 'd': return S_ISDIR(m);
        case 'l': return S_ISLNK(m);
        case 'c': return S_ISCHR(m);
        case 'b': return S_ISBLK(m);
        case 'p': return S_ISFIFO(m);
        case 's': return S_ISSOCK(m);
        }
        return false;
    }
    case F_SIZE: {
        long long unit = 512;
        switch (n->type) {
        case 'c': unit = 1; break;
        case 'k': unit = 1024; break;
        case 'M': unit = 1024 * 1024; break;
        case 'G': unit = 1024LL * 1024 * 1024; break;
        }
        long long v = (st->st_size + unit - 1) / unit;
        return f_cmp(n, v);
    }
    case F_MTIME: return f_cmp(n, (long long)((time(NULL) - st->st_mtim.tv_sec) / 86400));
    case F_NEWER: return st->st_mtim.tv_sec > n->when;
    case F_EMPTY: {
        if (S_ISREG(st->st_mode)) return st->st_size == 0;
        if (!S_ISDIR(st->st_mode)) return false;
        DIR *d = opendir(path);
        if (!d) return false;
        struct dirent *de;
        bool empty = true;
        while ((de = readdir(d)))
            if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) { empty = false; break; }
        closedir(d);
        return empty;
    }
    case F_PRINT: puts(path); return true;
    case F_PRINT0: fputs(path, stdout); putchar(0); return true;
    case F_DELETE:
        if ((S_ISDIR(st->st_mode) ? rmdir(path) : unlink(path)) < 0) {
            warne("%s", path);
            f_rc = 1;
            return false;
        }
        return true;
    case F_EXEC: {
        char **argv = calloc((size_t)n->exec_argc + 1, sizeof *argv);
        for (int i = 0; i < n->exec_argc; i++) argv[i] = strcmp(n->exec_argv[i], "{}") == 0 ? (char *)path : n->exec_argv[i];
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            execvp(argv[0], argv);
            warne("%s", argv[0]);
            _exit(127);
        }
        free(argv);
        int ws;
        if (pid < 0 || waitpid(pid, &ws, 0) < 0) return false;
        return WIFEXITED(ws) && WEXITSTATUS(ws) == 0;
    }
    }
    return false;
}

static bool f_depth_first;

static void f_walk(struct f_node *expr, const char *path, int depth)
{
    struct stat st;
    if (lstat(path, &st) < 0) {
        warne("%s", path);
        f_rc = 1;
        return;
    }
    bool in_range = depth >= f_mindepth && (f_maxdepth < 0 || depth <= f_maxdepth);
    if (!f_depth_first && in_range && f_eval(expr, path, &st) && !f_has_action) puts(path);
    if (S_ISDIR(st.st_mode) && (f_maxdepth < 0 || depth < f_maxdepth)) {
        DIR *d = opendir(path);
        if (!d) {
            warne("%s", path);
            f_rc = 1;
        } else {
            char **names = NULL;
            size_t n = 0, cap = 0;
            struct dirent *de;
            while ((de = readdir(d))) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                if (n == cap) {
                    cap = cap ? cap * 2 : 32;
                    names = realloc(names, cap * sizeof *names);
                }
                names[n++] = join_path(path, de->d_name);
            }
            closedir(d);
            for (size_t i = 0; i < n; i++) {
                f_walk(expr, names[i], depth + 1);
                free(names[i]);
            }
            free(names);
        }
    }
    if (f_depth_first && in_range && f_eval(expr, path, &st) && !f_has_action) puts(path);
}

static bool uses_delete(struct f_node *n)
{
    if (!n) return false;
    return n->kind == F_DELETE || uses_delete(n->a) || uses_delete(n->b);
}

static int find_main(int argc, char **argv)
{
    int i = 1;
    while (i < argc && argv[i][0] != '-' && strcmp(argv[i], "(") != 0 && strcmp(argv[i], "!") != 0) i++;
    f_args = argv + i;
    f_nargs = argc - i;
    f_pos = 0;
    f_has_action = false;
    f_maxdepth = -1;
    f_mindepth = 0;
    f_rc = 0;
    struct f_node *expr = f_or();
    if (f_pos < f_nargs) diex(1, TR("알 수 없는 인자입니다: %s", "unexpected argument: %s"), f_args[f_pos]);
    f_depth_first = uses_delete(expr);
    if (i == 1) f_walk(expr, ".", 0);
    for (int k = 1; k < i; k++) f_walk(expr, argv[k], 0);
    return f_rc;
}

/* ---- dd: copy blocks, the way disk images are written ---- */

/* 512, 4k, 1M, 2G, 1MB (1000*1000), 2x512; false on nonsense. */
static bool dd_number(const char *s, unsigned long long *out)
{
    unsigned long long total = 1;
    for (;;) {
        char *end;
        errno = 0;
        unsigned long long v = strtoull(s, &end, 10);
        if (end == s || errno) return false;
        unsigned long long mul = 1;
        const char *suf = end;
        if (*suf == 'c') { mul = 1; suf++; }
        else if (*suf == 'w') { mul = 2; suf++; }
        else if (*suf == 'b') { mul = 512; suf++; }
        else if (*suf && strchr("kKMGT", *suf)) {
            int shift = *suf == 'T' ? 40 : *suf == 'G' ? 30 : *suf == 'M' ? 20 : 10;
            unsigned long long p1000 = *suf == 'T' ? 1000000000000ull : *suf == 'G' ? 1000000000ull
                                     : *suf == 'M' ? 1000000ull : 1000ull;
            suf++;
            if (*suf == 'B') { mul = p1000; suf++; }
            else {
                if (*suf == 'i' && suf[1] == 'B') suf += 2;
                mul = 1ull << shift;
            }
        }
        total *= v * mul;
        if (*suf == 'x') {
            s = suf + 1;
            continue;
        }
        if (*suf) return false;
        *out = total;
        return true;
    }
}

static double dd_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void dd_bytes(char *out, size_t n, unsigned long long b)
{
    if (b >= 1000ull * 1000 * 1000) snprintf(out, n, "%.1f GB", (double)b / 1e9);
    else if (b >= 1000ull * 1000) snprintf(out, n, "%.1f MB", (double)b / 1e6);
    else if (b >= 1000) snprintf(out, n, "%.1f kB", (double)b / 1e3);
    else snprintf(out, n, "%llu B", b);
}

struct dd_stats { unsigned long long in_full, in_part, out_full, out_part, bytes; double start; };

static void dd_report(const struct dd_stats *st, int level)
{
    if (level == 0) return;
    if (level >= 1) {
        fprintf(stderr, TR("%llu+%llu 레코드 들어옴\n%llu+%llu 레코드 나감\n", "%llu+%llu records in\n%llu+%llu records out\n"),
                st->in_full, st->in_part, st->out_full, st->out_part);
    }
    if (level >= 2) {
        double secs = dd_now() - st->start;
        char h[32], r[32];
        dd_bytes(h, sizeof h, st->bytes);
        dd_bytes(r, sizeof r, secs > 0 ? (unsigned long long)((double)st->bytes / secs) : 0);
        fprintf(stderr, TR("%llu 바이트 (%s) 복사함, %.3f 초, %s/s\n", "%llu bytes (%s) copied, %.3f s, %s/s\n"),
                st->bytes, h, secs, r);
    }
}

/* read() until n bytes or the end: a pipe gives what it has. */
static ssize_t dd_read(int fd, char *buf, size_t n, bool full)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return got ? (ssize_t)got : -1;
        }
        if (r == 0) break;
        got += (size_t)r;
        if (!full) break;
    }
    return (ssize_t)got;
}

static bool dd_write(int fd, const char *buf, size_t n)
{
    while (n) {
        ssize_t w = write(fd, buf, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        buf += w;
        n -= (size_t)w;
    }
    return true;
}

static int dd_main(int argc, char **argv)
{
    const char *in = NULL, *out = NULL;
    unsigned long long ibs = 512, obs = 512, count = ~0ull, skip = 0, seek = 0;
    bool notrunc = false, fsync_end = false, pad = false, noerror = false, fullblock = false;
    bool count_bytes = false, skip_bytes = false, seek_bytes = false;
    int level = 2;          /* status: 2 all, 1 no speed line, 0 none, 3 progress */
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        char *eq = strchr(a, '=');
        if (!eq) diex(1, TR("알 수 없는 인자입니다: %s (이름=값 꼴로 씁니다)", "unexpected argument: %s (use name=value)"), a);
        *eq = 0;
        const char *v = eq + 1;
        unsigned long long num = 0;
        bool is_num = dd_number(v, &num);
        if (!strcmp(a, "if")) in = v;
        else if (!strcmp(a, "of")) out = v;
        else if (!strcmp(a, "bs") && is_num && num) ibs = obs = num;
        else if (!strcmp(a, "ibs") && is_num && num) ibs = num;
        else if (!strcmp(a, "obs") && is_num && num) obs = num;
        else if (!strcmp(a, "count") && is_num) count = num;
        else if (!strcmp(a, "skip") && is_num) skip = num;
        else if (!strcmp(a, "seek") && is_num) seek = num;
        else if (!strcmp(a, "status")) {
            if (!strcmp(v, "none")) level = 0;
            else if (!strcmp(v, "noxfer")) level = 1;
            else if (!strcmp(v, "progress")) level = 3;
            else diex(1, TR("status는 none, noxfer, progress 중 하나입니다", "status is none, noxfer or progress"));
        } else if (!strcmp(a, "conv") || !strcmp(a, "iflag") || !strcmp(a, "oflag")) {
            char *list = strdup(v);
            for (char *w = strtok(list, ","); w; w = strtok(NULL, ",")) {
                if (!strcmp(w, "notrunc")) notrunc = true;
                else if (!strcmp(w, "fsync") || !strcmp(w, "fdatasync")) fsync_end = true;
                else if (!strcmp(w, "sync")) pad = true;
                else if (!strcmp(w, "noerror")) noerror = true;
                else if (!strcmp(w, "fullblock")) fullblock = true;
                else if (!strcmp(w, "count_bytes")) count_bytes = true;
                else if (!strcmp(w, "skip_bytes")) skip_bytes = true;
                else if (!strcmp(w, "seek_bytes")) seek_bytes = true;
                else if (!strcmp(w, "direct") || !strcmp(w, "dsync") || !strcmp(w, "nocreat")) { }
                else diex(1, TR("모르는 %s 값입니다: %s", "unknown %s value: %s"), a, w);
            }
            free(list);
        } else {
            diex(1, TR("알 수 없는 인자이거나 값이 틀렸습니다: %s=%s", "bad operand: %s=%s"), a, v);
        }
    }
    int ifd = 0, ofd = 1;
    if (in && (ifd = open(in, O_RDONLY)) < 0) diee(1, "%s", in);
    if (out) {
        int fl = O_WRONLY | O_CREAT;
        if (!notrunc && !seek) fl |= O_TRUNC;
        if ((ofd = open(out, fl, 0666)) < 0) diee(1, "%s", out);
        if (!notrunc && seek) {
            struct stat st;
            if (fstat(ofd, &st) == 0 && S_ISREG(st.st_mode))
                ftruncate(ofd, (off_t)(seek_bytes ? seek : seek * obs));
        }
    }
    char *buf = malloc(ibs > obs ? ibs : obs);
    char *obuf = ibs == obs ? buf : malloc(obs);
    if (!buf || !obuf) diex(1, TR("메모리가 모자랍니다", "out of memory"));

    unsigned long long skip_at = skip_bytes ? skip : skip * ibs;
    if (skip_at && lseek(ifd, (off_t)skip_at, SEEK_SET) < 0) {
        /* a pipe: read and drop */
        for (unsigned long long left = skip_at; left;) {
            size_t n = left < ibs ? (size_t)left : (size_t)ibs;
            ssize_t r = dd_read(ifd, buf, n, true);
            if (r <= 0) break;
            left -= (unsigned long long)r;
        }
    }
    unsigned long long seek_at = seek_bytes ? seek : seek * obs;
    if (seek_at && lseek(ofd, (off_t)seek_at, SEEK_SET) < 0) diee(1, "%s", out ? out : TR("표준 출력", "stdout"));

    struct dd_stats st = { 0, 0, 0, 0, 0, dd_now() };
    double last = st.start;
    size_t pending = 0;         /* bytes in obuf, when ibs != obs */
    unsigned long long left = count_bytes ? count : ~0ull, blocks = 0;
    int rc = 0;
    while ((count_bytes ? left > 0 : blocks < count)) {
        size_t want = (size_t)(count_bytes && left < ibs ? left : ibs);
        ssize_t r = dd_read(ifd, buf, want, fullblock || ifd != 0);
        if (r < 0) {
            warne("%s", in ? in : TR("표준 입력", "stdin"));
            rc = 1;
            if (!noerror) break;
            if (lseek(ifd, (off_t)want, SEEK_CUR) < 0) break;
            r = 0;
            if (pad) { memset(buf, 0, want); r = (ssize_t)want; }
            else continue;
        }
        if (r == 0) break;
        if ((size_t)r == want) st.in_full++;
        else st.in_part++;
        if (pad && (size_t)r < ibs) {
            memset(buf + r, 0, ibs - (size_t)r);
            r = (ssize_t)ibs;
        }
        blocks++;
        if (count_bytes) left -= (unsigned long long)r < left ? (unsigned long long)r : left;
        if (ibs == obs) {
            if (!dd_write(ofd, buf, (size_t)r)) {
                warne("%s", out ? out : TR("표준 출력", "stdout"));
                rc = 1;
                break;
            }
            if ((size_t)r == obs) st.out_full++;
            else st.out_part++;
        } else {
            size_t off = 0;
            while (off < (size_t)r) {
                size_t take = obs - pending < (size_t)r - off ? obs - pending : (size_t)r - off;
                memcpy(obuf + pending, buf + off, take);
                pending += take;
                off += take;
                if (pending == obs) {
                    if (!dd_write(ofd, obuf, obs)) { warne("%s", out); rc = 1; goto done; }
                    st.out_full++;
                    pending = 0;
                }
            }
        }
        st.bytes += (unsigned long long)r;
        if (level == 3 && dd_now() - last >= 1.0) {
            last = dd_now();
            char h[32];
            dd_bytes(h, sizeof h, st.bytes);
            fprintf(stderr, TR("\r%llu 바이트 (%s) 복사함, %.0f 초 ", "\r%llu bytes (%s) copied, %.0f s "), st.bytes, h,
                    last - st.start);
        }
    }
    if (pending) {
        if (!dd_write(ofd, obuf, pending)) { warne("%s", out); rc = 1; }
        else st.out_part++;
    }
done:
    if (fsync_end && fsync(ofd) < 0) { warne("%s", out ? out : "fsync"); rc = 1; }
    if (level == 3) fprintf(stderr, "\n");
    dd_report(&st, level);
    if (ofd != 1 && close(ofd) < 0) { warne("%s", out); rc = 1; }
    return rc;
}

/* ---- the table ---- */

const struct command files_commands[] = {
    { "ls", ls_main, "[-aAlh1dRrtSFin] [파일...]",
      "파일과 디렉터리의 목록을 보여 줍니다.\n"
      "  -a  숨김 파일(.으로 시작)도    -A  . 과 ..만 빼고 모두\n"
      "  -l  자세히 (권한, 크기, 시각)  -h  크기를 K, M, G로\n"
      "  -1  한 줄에 하나              -R  하위 디렉터리까지\n"
      "  -t  바뀐 시각 순    -S  크기 순    -r  거꾸로\n"
      "  -d  디렉터리 자체를    -F  종류 표시(/ * @)    -i  아이노드 번호",
      "List files and directories.\n"
      "  -a all  -A almost all  -l long  -h human sizes  -1 one per line  -R recursive\n"
      "  -t by time  -S by size  -r reverse  -d directories themselves  -F classify  -i inodes" },
    { "cat", cat_main, "[-nbEs] [파일...]",
      "파일 내용을 이어서 출력합니다. 파일이 없거나 -이면 표준 입력을 읽습니다.\n"
      "  -n  줄 번호    -b  빈 줄 빼고 번호    -E  줄 끝에 $    -s  빈 줄 여러 개를 하나로",
      "Concatenate files to standard output.\n  -n number lines  -b number non-blank  -E show ends  -s squeeze blank" },
    { "cp", cp_main, "[-rafvpn] 원본... 대상",
      "파일을 복사합니다. 대상이 디렉터리면 그 안으로 복사합니다.\n"
      "  -r  디렉터리째    -a  모두 그대로(-r -p)    -p  권한과 시각 유지\n"
      "  -f  쓸 수 없으면 지우고 다시    -n  이미 있으면 덮어쓰지 않음    -v  하는 일 보이기",
      "Copy files.\n  -r recursive  -a archive  -p preserve  -f force  -n no clobber  -v verbose" },
    { "mv", mv_main, "[-fnv] 원본... 대상", "파일을 옮기거나 이름을 바꿉니다.\n  -n  이미 있으면 덮어쓰지 않음    -v  하는 일 보이기",
      "Move or rename files.\n  -n no clobber  -v verbose" },
    { "rm", rm_main, "[-frvid] 파일...",
      "파일을 지웁니다. 지운 파일은 되돌릴 수 없습니다.\n"
      "  -r  디렉터리째    -f  없는 파일은 조용히 넘어감    -i  하나씩 물어보기    -v  하는 일 보이기",
      "Remove files.\n  -r recursive  -f force  -i interactive  -v verbose  -d empty directories" },
    { "mkdir", mkdir_main, "[-pv] [-m 권한] 디렉터리...", "디렉터리를 만듭니다.\n  -p  중간 디렉터리도 만들고, 이미 있어도 괜찮음    -m  권한(8진수)",
      "Make directories.\n  -p parents  -m mode  -v verbose" },
    { "rmdir", rmdir_main, "[-p] 디렉터리...", "빈 디렉터리를 지웁니다.\n  -p  위쪽 디렉터리도 비면 지움",
      "Remove empty directories.\n  -p parents" },
    { "ln", ln_main, "[-sfvn] 원본... [대상]", "링크를 만듭니다.\n  -s  심볼릭 링크    -f  있으면 바꾸기",
      "Make links.\n  -s symbolic  -f force  -v verbose  -n no dereference" },
    { "touch", touch_main, "[-c] [-r 파일 | -d 날짜] 파일...",
      "파일의 시각을 지금으로 바꿉니다. 없으면 빈 파일을 만듭니다.\n  -c  없으면 만들지 않음    -r  다른 파일의 시각으로    -d  '2026-12-16 10:00' 같은 날짜로",
      "Change file times, creating files if needed.\n  -c no create  -r reference  -d date" },
    { "chmod", chmod_main, "[-Rv] 권한 파일...",
      "파일 권한을 바꿉니다. 권한은 755 같은 8진수나 u+x, go-w 같은 글로 씁니다.\n  -R  디렉터리째",
      "Change file modes (octal or symbolic like u+x).\n  -R recursive  -v verbose" },
    { "chown", chown_main, "[-Rh] 사용자[:그룹] 파일...",
      "파일의 주인(과 그룹)을 바꿉니다. 사용자와 그룹은 이름이나 번호로.\n  -R  디렉터리째    -h  링크 자체를",
      "Change file owner and group.\n  -R recursive  -h the link itself" },
    { "stat", stat_main, "[-L] [-c 형식] 파일...", "파일의 자세한 정보를 보여 줍니다.\n  -L  링크를 따라감    -c  %n %s %a %A %U %G %Y 같은 형식으로",
      "Show file status.\n  -L follow links  -c format (%n %s %a %A %U %G %Y ...)" },
    { "readlink", readlink_main, "[-fn] 링크...", "심볼릭 링크가 가리키는 곳을 보여 줍니다.\n  -f  끝까지 따라간 절대 경로",
      "Print the target of a symbolic link.\n  -f canonicalize  -n no newline" },
    { "realpath", realpath_main, "경로...", "링크와 . .. 를 모두 푼 절대 경로를 보여 줍니다.", "Print the resolved absolute path." },
    { "basename", basename_main, "경로 [접미사]", "경로에서 마지막 이름만 남깁니다. 접미사를 주면 그것도 뗍니다.",
      "Strip the directory (and a suffix) from a path." },
    { "dirname", dirname_main, "경로...", "경로에서 마지막 이름을 떼고 디렉터리 부분만 남깁니다.", "Strip the last component from a path." },
    { "du", du_main, "[-ashbc] [-d 깊이] [경로...]",
      "디렉터리가 차지하는 공간을 보여 줍니다 (KB).\n  -s  합계만    -h  K, M, G로    -a  파일도    -d  깊이까지만    -c  전체 합계",
      "Estimate disk usage (KB).\n  -s summary  -h human  -a all files  -d depth  -c total  -b bytes" },
    { "find", find_main, "[경로...] [조건...]",
      "파일을 찾습니다.\n"
      "  조건: -name 패턴  -iname 패턴  -path 패턴  -type f|d|l  -size +10k  -mtime -1\n"
      "        -newer 파일  -empty  -maxdepth n  -mindepth n  ! 조건  조건 -o 조건  ( ... )\n"
      "  동작: -print  -print0  -delete  -exec 명령 {} ;",
      "Find files.\n  tests: -name -iname -path -type -size -mtime -newer -empty -maxdepth -mindepth ! -o ( )\n"
      "  actions: -print -print0 -delete -exec cmd {} ;" },
    { "dd", dd_main, "[if=입력] [of=출력] [bs=크기] [count=개수] [skip=N] [seek=N] [conv=...] [status=...]",
      "블록 단위로 복사합니다. 디스크 이미지를 USB나 디스크에 쓸 때 씁니다.\n"
      "  if= of=  입력과 출력 (기본 표준 입출력)    bs=4M  한 번에 읽고 쓰는 크기 (ibs= obs= 따로도)\n"
      "  count=N  N블록만    skip=N  입력의 앞 N블록 건너뛰기    seek=N  출력의 앞 N블록 건너뛰기\n"
      "  크기: 512, 4k(K), 1M, 2G (1024배), 1MB (1000배), 2x512\n"
      "  conv=notrunc  출력 파일을 자르지 않기   conv=fsync  끝에 디스크까지 쓰기   conv=sync  모자란 블록은 0으로\n"
      "  conv=noerror  읽기 오류에도 계속   iflag=fullblock  블록을 끝까지 채워 읽기\n"
      "  iflag=count_bytes,skip_bytes  oflag=seek_bytes  개수를 바이트로\n"
      "  status=progress  1초마다 진행    status=none  아무것도 쓰지 않기    status=noxfer  속도 줄 빼기",
      "Copy blocks, as when writing a disk image.\n"
      "  if= of= input/output  bs= ibs= obs= block sizes  count= skip= seek= blocks\n"
      "  sizes: 512 4k 1M 2G (x1024) 1MB (x1000) 2x512\n"
      "  conv=notrunc,fsync,sync,noerror  iflag=fullblock,count_bytes,skip_bytes  oflag=seek_bytes\n"
      "  status=progress|none|noxfer" },
    { NULL, NULL, NULL, NULL, NULL },
};
