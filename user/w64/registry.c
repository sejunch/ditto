/*
 * registry.c: the Windows registry for winrun's programs.
 *
 * Two hives are kept, each a text file that every winrun process reads
 * and writes: HKEY_LOCAL_MACHINE in C:\Windows\System32\config\ditto.reg
 * and HKEY_CURRENT_USER in %USERPROFILE%\ntuser.reg (or both in
 * $DITTO_REGISTRY, for tests).  HKEY_CLASSES_ROOT is the user's
 * Software\Classes, read through to the machine's; HKEY_USERS has the
 * one user.  A new machine hive starts with the keys programs read to
 * learn which Windows they run on.
 *
 * The file holds lines
 *     K path                  a key (path parts joined by \)
 *     V name type data        a value of the key above: its type in hex,
 *                             its bytes in hex ("-" for none)
 * with every byte below '!', '%', a space and DEL written as %XX and the
 * unnamed (default) value as "@".  A process reloads a hive when the
 * file has changed, and changes it under a lock (flock), writing a new
 * file in its place.  Key names compare without case, as on Windows.
 *
 * Values are kept as the W functions give them (text in UTF-16); the A
 * functions convert text values from and to UTF-8.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "handle.h"
#include "w64.h"

const char *w64_env_get(const char *name);  /* proc.c: the environment winrun gives programs */

#define ERROR_MORE_DATA_ 234
#define ERROR_NO_MORE_ITEMS_ 259
#define ERROR_KEY_DELETED_ 1018
#define ERROR_UNSUPPORTED_TYPE_ 1630
#define ERROR_BADKEY_ 1010

#define REG_NONE 0
#define REG_SZ 1
#define REG_EXPAND_SZ 2
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_MULTI_SZ 7
#define REG_QWORD 11

enum { HIVE_LM, HIVE_CU, NHIVES };

struct rval {
    char *name;                 /* UTF-8; "" for the default value */
    DWORD type, len;
    uint8_t *data;
    struct rval *next;
};

struct rkey {
    char *name;
    struct rkey *kids, *next;
    struct rval *vals;
    uint64_t written;           /* FILETIME of the last change */
};

struct hive {
    char *file;
    struct rkey *root;
    struct timespec mt;
    off_t size;
    ino_t ino;
    int loaded;
};

static struct hive hives[NHIVES];
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;

/* an open key: which hive and where; the tree is found again each time
   (another process may have changed the file) */
struct regkey {
    struct wobj o;
    int hive;
    char *path;
};

/* ---- the tree ---- */

static struct rkey *key_new(const char *name)
{
    struct rkey *k = calloc(1, sizeof *k);
    if (k) k->name = strdup(name);
    return k;
}

static void key_free(struct rkey *k)
{
    while (k) {
        struct rkey *n = k->next;
        key_free(k->kids);
        for (struct rval *v = k->vals, *vn; v; v = vn) {
            vn = v->next;
            free(v->name);
            free(v->data);
            free(v);
        }
        free(k->name);
        free(k);
        k = n;
    }
}

static struct rkey *kid(struct rkey *k, const char *name, size_t n, int make)
{
    struct rkey **pp = &k->kids;
    for (; *pp; pp = &(*pp)->next)
        if (strlen((*pp)->name) == n && !strncasecmp((*pp)->name, name, n)) return *pp;
    if (!make) return NULL;
    char *t = strndup(name, n);
    struct rkey *c = t ? key_new(t) : NULL;
    free(t);
    if (c) *pp = c;
    return c;
}

/* the key at path (parts joined by \); made if make, then *made says so */
static struct rkey *walk(struct rkey *k, const char *path, int make, int *made)
{
    if (made) *made = 0;
    const char *p = path;
    while (k && p && *p) {
        while (*p == '\\') p++;
        if (!*p) break;
        size_t n = strcspn(p, "\\");
        struct rkey *c = kid(k, p, n, 0);
        if (!c && make) {
            c = kid(k, p, n, 1);
            if (made) *made = 1;
        }
        k = c;
        p += n;
    }
    return k;
}

static struct rval *val(struct rkey *k, const char *name)
{
    for (struct rval *v = k->vals; v; v = v->next)
        if (!strcasecmp(v->name, name)) return v;
    return NULL;
}

static uint64_t now_ft(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 10000000ull + (uint64_t)ts.tv_nsec / 100 + 116444736000000000ull;
}

static int val_set(struct rkey *k, const char *name, DWORD type, const void *data, DWORD len)
{
    struct rval *v = val(k, name);
    if (!v) {
        v = calloc(1, sizeof *v);
        if (!v || !(v->name = strdup(name))) { free(v); return 0; }
        struct rval **pp = &k->vals;
        while (*pp) pp = &(*pp)->next;
        *pp = v;
    }
    uint8_t *d = len ? malloc(len) : NULL;
    if (len && !d) return 0;
    if (len) memcpy(d, data, len);
    free(v->data);
    v->data = d;
    v->len = len;
    v->type = type;
    k->written = now_ft();
    return 1;
}

/* ---- the files ---- */

static void put_esc(FILE *f, const char *s)
{
    if (!*s) { fputc('@', f); return; }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p <= ' ' || *p == '%' || *p == 0x7f || (*p == '@' && p == (const unsigned char *)s)) fprintf(f, "%%%02X", *p);
        else fputc(*p, f);
}

static char *get_esc(const char *s, size_t n)
{
    if (n == 1 && s[0] == '@') return strdup("");
    char *o = malloc(n + 1), *q = o;
    if (!o) return NULL;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n + 1 && i + 2 <= n) {
            unsigned v;
            char h[3] = { s[i + 1], i + 2 < n ? s[i + 2] : 0, 0 };
            if (sscanf(h, "%2x", &v) == 1) { *q++ = (char)v; i += 2; continue; }
        }
        *q++ = s[i];
    }
    *q = 0;
    return o;
}

static void save_key(FILE *f, struct rkey *k, char *path, size_t cap)
{
    size_t pl = strlen(path);
    if (pl) {
        fputs("K ", f);
        put_esc(f, path);
        fputc('\n', f);
        for (struct rval *v = k->vals; v; v = v->next) {
            fputs("V ", f);
            put_esc(f, v->name);
            fprintf(f, " %x ", v->type);
            if (!v->len) fputc('-', f);
            for (DWORD i = 0; i < v->len; i++) fprintf(f, "%02x", v->data[i]);
            fputc('\n', f);
        }
    }
    for (struct rkey *c = k->kids; c; c = c->next) {
        size_t nl = strlen(c->name);
        if (pl + nl + 2 > cap) continue;
        if (pl) path[pl] = '\\';
        memcpy(path + pl + (pl ? 1 : 0), c->name, nl + 1);
        save_key(f, c, path, cap);
        path[pl] = 0;
    }
}

static void stat_of(struct hive *h)
{
    struct stat st;
    if (stat(h->file, &st) == 0) {
        h->mt = st.st_mtim;
        h->size = st.st_size;
        h->ino = st.st_ino;
    } else {
        memset(&h->mt, 0, sizeof h->mt);
        h->size = -1;
        h->ino = 0;
    }
}

static int changed(struct hive *h)
{
    struct stat st;
    if (stat(h->file, &st) != 0) return h->size != -1;
    return st.st_mtim.tv_sec != h->mt.tv_sec || st.st_mtim.tv_nsec != h->mt.tv_nsec || st.st_size != h->size ||
           st.st_ino != h->ino;
}

static void mkdirs(const char *file)
{
    char *d = strdup(file);
    if (!d) return;
    for (char *c = d + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(d, 0755);
            *c = '/';
        }
    free(d);
}

static int save(struct hive *h)
{
    mkdirs(h->file);
    size_t n = strlen(h->file);
    char *tmp = malloc(n + 32);
    if (!tmp) return 0;
    snprintf(tmp, n + 32, "%s.%d.new", h->file, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) { free(tmp); return 0; }
    fputs("DITTO-REGISTRY 1\n", f);
    char path[4096] = "";
    save_key(f, h->root, path, sizeof path);
    int ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok) ok = rename(tmp, h->file) == 0;
    if (!ok) unlink(tmp);
    free(tmp);
    stat_of(h);
    return ok;
}

static void seed_machine(struct rkey *root);

static void load(struct hive *h, int which)
{
    key_free(h->root);
    h->root = key_new("");
    stat_of(h);
    FILE *f = fopen(h->file, "r");
    if (!f) {
        if (which == HIVE_LM) {
            seed_machine(h->root);
            save(h);
        }
        h->loaded = 1;
        return;
    }
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    struct rkey *cur = NULL;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (line[len - 1] == '\n') line[--len] = 0;
        if (len > 2 && line[0] == 'K' && line[1] == ' ') {
            char *p = get_esc(line + 2, (size_t)len - 2);
            cur = p ? walk(h->root, p, 1, NULL) : NULL;
            free(p);
        } else if (len > 2 && line[0] == 'V' && line[1] == ' ' && cur) {
            char *a = line + 2, *b = strchr(a, ' ');
            if (!b) continue;
            char *c = strchr(b + 1, ' ');
            if (!c) continue;
            char *name = get_esc(a, (size_t)(b - a));
            DWORD type = (DWORD)strtoul(b + 1, NULL, 16);
            const char *hx = c + 1;
            size_t hl = strlen(hx);
            DWORD dl = (hx[0] == '-' && hl == 1) ? 0 : (DWORD)(hl / 2);
            uint8_t *d = malloc(dl + 1);
            for (DWORD i = 0; d && i < dl; i++) {
                unsigned v = 0;
                sscanf(hx + 2 * i, "%2x", &v);
                d[i] = (uint8_t)v;
            }
            if (name && (d || !dl)) val_set(cur, name, type, d, dl);
            free(name);
            free(d);
        }
    }
    free(line);
    fclose(f);
    h->loaded = 1;
}

static char *hive_file(int which)
{
    const char *dir = getenv("DITTO_REGISTRY");
    char *p = NULL;
    if (dir && *dir) {
        size_t n = strlen(dir) + 16;
        p = malloc(n);
        if (p) snprintf(p, n, "%s/%s", dir, which == HIVE_LM ? "machine.reg" : "user.reg");
        return p;
    }
    if (which == HIVE_LM) return win_to_unix("C:\\Windows\\System32\\config\\ditto.reg");
    const char *prof = w64_env_get("USERPROFILE");
    if (prof && *prof) {
        size_t n = strlen(prof) + 16;
        char *w = malloc(n);
        if (w) {
            snprintf(w, n, "%s\\ntuser.reg", prof);
            p = win_to_unix(w);
            free(w);
            return p;
        }
    }
    const char *home = getenv("HOME");
    size_t n = strlen(home ? home : "/") + 16;
    p = malloc(n);
    if (p) snprintf(p, n, "%s/ntuser.reg", home ? home : "");
    return p;
}

/* the hive, current; with the lock held for a change (flock on a side
   file, as the hive itself is replaced) */
static struct hive *hive_get(int which)
{
    struct hive *h = &hives[which];
    if (!h->file) h->file = hive_file(which);
    if (!h->file) return NULL;
    if (!h->loaded || changed(h)) load(h, which);
    return h;
}

static int lock_fd(struct hive *h)
{
    size_t n = strlen(h->file) + 8;
    char *l = malloc(n);
    if (!l) return -1;
    snprintf(l, n, "%s.lock", h->file);
    mkdirs(l);
    int fd = open(l, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    free(l);
    if (fd >= 0) flock(fd, LOCK_EX);
    return fd;
}

static void unlock_fd(int fd)
{
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

/* ---- the keys programs read to learn the system ---- */

static void put_sz(struct rkey *k, const char *name, const char *s)
{
    size_t n;
    WCHAR *w = u2w(s, -1, &n);
    if (w) val_set(k, name, REG_SZ, w, (DWORD)(2 * (n + 1)));
    free(w);
}

static void put_dword(struct rkey *k, const char *name, DWORD v) { val_set(k, name, REG_DWORD, &v, 4); }

static void seed_machine(struct rkey *root)
{
    struct rkey *nt = walk(root, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 1, NULL);
    if (nt) {
        put_sz(nt, "ProductName", "Windows 10 Pro");
        put_sz(nt, "EditionID", "Professional");
        put_sz(nt, "InstallationType", "Client");
        put_sz(nt, "CurrentVersion", "6.3");
        put_sz(nt, "CurrentBuild", "19045");
        put_sz(nt, "CurrentBuildNumber", "19045");
        put_dword(nt, "CurrentMajorVersionNumber", 10);
        put_dword(nt, "CurrentMinorVersionNumber", 0);
        put_sz(nt, "ReleaseId", "2009");
        put_sz(nt, "DisplayVersion", "22H2");
        put_dword(nt, "UBR", 0);
        put_sz(nt, "SystemRoot", "C:\\Windows");
        put_sz(nt, "RegisteredOwner", "Ditto");
    }
    struct rkey *cv = walk(root, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion", 1, NULL);
    if (cv) {
        put_sz(cv, "ProgramFilesDir", "C:\\Program Files");
        put_sz(cv, "ProgramFilesDir (x86)", "C:\\Program Files (x86)");
        put_sz(cv, "ProgramW6432Dir", "C:\\Program Files");
        put_sz(cv, "CommonFilesDir", "C:\\Program Files\\Common Files");
        put_sz(cv, "CommonFilesDir (x86)", "C:\\Program Files (x86)\\Common Files");
        put_sz(cv, "ProgramFilesPath", "%ProgramFiles%");
    }
    walk(root, "SOFTWARE\\Classes", 1, NULL);
    walk(root, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 1, NULL);
    walk(root, "SYSTEM\\CurrentControlSet\\Control", 1, NULL);
}

/* ---- handles ---- */

#define HKEY_CLASSES_ROOT ((uintptr_t)(intptr_t)(int32_t)0x80000000)
#define HKEY_CURRENT_USER ((uintptr_t)(intptr_t)(int32_t)0x80000001)
#define HKEY_LOCAL_MACHINE ((uintptr_t)(intptr_t)(int32_t)0x80000002)
#define HKEY_USERS ((uintptr_t)(intptr_t)(int32_t)0x80000003)
#define HKEY_PERFORMANCE_DATA ((uintptr_t)(intptr_t)(int32_t)0x80000004)
#define HKEY_CURRENT_CONFIG ((uintptr_t)(intptr_t)(int32_t)0x80000005)

static void regkey_destroy(struct wobj *o)
{
    struct regkey *k = (struct regkey *)o;
    free(k->path);
    free(k);
}

/* A key named by a handle and a subkey, as hive and path.  HKCR is the
   user's classes; *also is set to the machine's for reading. */
static int resolve(HANDLE h, const char *sub, int *hive, char **path, char **also)
{
    uintptr_t v = (uintptr_t)h;
    if (v >= 0x80000000u && v <= 0x80000005u) v = (uintptr_t)(intptr_t)(int32_t)v;   /* written without the sign */
    const char *base = NULL;
    if (also) *also = NULL;
    switch (v) {
    case HKEY_CLASSES_ROOT: *hive = HIVE_CU; base = "Software\\Classes"; break;
    case HKEY_CURRENT_USER: *hive = HIVE_CU; base = ""; break;
    case HKEY_LOCAL_MACHINE: *hive = HIVE_LM; base = ""; break;
    case HKEY_CURRENT_CONFIG: *hive = HIVE_LM; base = "SYSTEM\\CurrentControlSet\\Hardware Profiles\\Current"; break;
    case HKEY_USERS: {
        /* HKU\.DEFAULT and HKU\<the user's SID> are the user's hive */
        *hive = HIVE_CU;
        base = "";
        if (sub && *sub) {
            size_t n = strcspn(sub, "\\");
            sub += n;
        }
        break;
    }
    default: {
        struct regkey *k = h_obj(h, H_REGKEY);
        if (!k) return ERROR_INVALID_HANDLE;
        *hive = k->hive;
        base = k->path;
        break;
    }
    }
    while (sub && *sub == '\\') sub++;
    size_t bl = strlen(base), sl = sub ? strlen(sub) : 0;
    char *p = malloc(bl + sl + 2);
    if (!p) return ERROR_NOT_ENOUGH_MEMORY;
    memcpy(p, base, bl);
    p[bl] = 0;
    if (sl) {
        if (bl) strcat(p, "\\");
        strcat(p, sub);
    }
    size_t pl = strlen(p);
    while (pl && p[pl - 1] == '\\') p[--pl] = 0;
    *path = p;
    if (also && v == HKEY_CLASSES_ROOT) {
        char *m = malloc(pl + 16);
        if (m) {
            snprintf(m, pl + 16, "SOFTWARE\\Classes%s%s", sl ? "\\" : "", sl ? sub : "");
            size_t ml = strlen(m);
            while (ml && m[ml - 1] == '\\') m[--ml] = 0;
        }
        *also = m;
    }
    return 0;
}

/* a predefined key's or an open key's tree node now, the machine's
   classes standing in for the user's where the user has none */
static struct rkey *find(HANDLE h, const char *sub, int *hive_out, char **path_out)
{
    int hv;
    char *p, *also;
    if (resolve(h, sub, &hv, &p, &also)) return NULL;
    struct hive *hi = hive_get(hv);
    struct rkey *k = hi ? walk(hi->root, p, 0, NULL) : NULL;
    if (!k && also) {
        struct hive *lm = hive_get(HIVE_LM);
        k = lm ? walk(lm->root, also, 0, NULL) : NULL;
        if (k) {
            hv = HIVE_LM;
            free(p);
            p = also;
            also = NULL;
        }
    }
    free(also);
    if (hive_out) *hive_out = hv;
    if (path_out) *path_out = p;
    else free(p);
    return k;
}

static HANDLE new_handle(int hive, char *path)
{
    struct regkey *k = calloc(1, sizeof *k);
    if (!k) { free(path); return NULL; }
    k->o.refs = 1;
    k->o.destroy = regkey_destroy;
    k->hive = hive;
    k->path = path;
    HANDLE h = h_new(H_REGKEY, k, -1);
    if (!h) regkey_destroy(&k->o);
    return h;
}

static char *u8(const WCHAR *w) { return w ? w2u(w, -1) : NULL; }

/* ---- opening, making and closing keys ---- */

static LONG open_key(HANDLE key, const char *sub, HANDLE *out)
{
    if (!out) return ERROR_INVALID_PARAMETER;
    *out = NULL;
    pthread_mutex_lock(&reg_lock);
    int hv;
    char *p = NULL;
    struct rkey *k = find(key, sub, &hv, &p);
    LONG r = 0;
    if (!k) {
        r = (uintptr_t)key >> 31 == 0 && !h_obj(key, H_REGKEY) && (uintptr_t)key < HKEY_CLASSES_ROOT ?
            ERROR_INVALID_HANDLE : ERROR_FILE_NOT_FOUND;
        free(p);
    } else {
        *out = new_handle(hv, p);
        if (!*out) r = ERROR_NOT_ENOUGH_MEMORY;
    }
    pthread_mutex_unlock(&reg_lock);
    return r;
}

WINAPI LONG advapi32_RegOpenKeyExW(HANDLE key, const WCHAR *sub, DWORD opt, DWORD sam, HANDLE *out)
{
    char *s = u8(sub);
    LONG r = open_key(key, s, out);
    free(s);
    return r;
}

WINAPI LONG advapi32_RegOpenKeyExA(HANDLE key, const char *sub, DWORD opt, DWORD sam, HANDLE *out)
{
    return open_key(key, sub, out);
}

WINAPI LONG advapi32_RegOpenKeyW(HANDLE key, const WCHAR *sub, HANDLE *out) { return advapi32_RegOpenKeyExW(key, sub, 0, 0, out); }
WINAPI LONG advapi32_RegOpenKeyA(HANDLE key, const char *sub, HANDLE *out) { return open_key(key, sub, out); }

WINAPI LONG advapi32_RegOpenCurrentUser(DWORD sam, HANDLE *out)
{
    if (!out) return ERROR_INVALID_PARAMETER;
    *out = (HANDLE)HKEY_CURRENT_USER;
    return 0;
}

static LONG create_key(HANDLE key, const char *sub, HANDLE *out, DWORD *disp)
{
    if (!out) return ERROR_INVALID_PARAMETER;
    *out = NULL;
    int hv;
    char *p, *also;
    LONG r = resolve(key, sub, &hv, &p, &also);
    if (r) return r;
    free(also);
    pthread_mutex_lock(&reg_lock);
    struct hive *h = &hives[hv];
    if (!h->file) h->file = hive_file(hv);
    int fd = h->file ? lock_fd(h) : -1;
    h = hive_get(hv);
    int made = 0;
    struct rkey *k = h ? walk(h->root, p, 1, &made) : NULL;
    if (!k) r = ERROR_ACCESS_DENIED;
    else if (made && !save(h)) r = ERROR_ACCESS_DENIED;
    unlock_fd(fd);
    if (!r) {
        if (disp) *disp = made ? 1 : 2;         /* REG_CREATED_NEW_KEY, REG_OPENED_EXISTING_KEY */
        *out = new_handle(hv, p);
        p = NULL;
        if (!*out) r = ERROR_NOT_ENOUGH_MEMORY;
    }
    free(p);
    pthread_mutex_unlock(&reg_lock);
    return r;
}

WINAPI LONG advapi32_RegCreateKeyExW(HANDLE key, const WCHAR *sub, DWORD res, WCHAR *cls, DWORD opt, DWORD sam,
                                     void *sa, HANDLE *out, DWORD *disp)
{
    char *s = u8(sub);
    LONG r = create_key(key, s, out, disp);
    free(s);
    return r;
}

WINAPI LONG advapi32_RegCreateKeyExA(HANDLE key, const char *sub, DWORD res, char *cls, DWORD opt, DWORD sam,
                                     void *sa, HANDLE *out, DWORD *disp)
{
    return create_key(key, sub, out, disp);
}

WINAPI LONG advapi32_RegCreateKeyW(HANDLE key, const WCHAR *sub, HANDLE *out)
{
    return advapi32_RegCreateKeyExW(key, sub, 0, NULL, 0, 0, NULL, out, NULL);
}

WINAPI LONG advapi32_RegCreateKeyA(HANDLE key, const char *sub, HANDLE *out) { return create_key(key, sub, out, NULL); }

WINAPI LONG advapi32_RegCloseKey(HANDLE key)
{
    uintptr_t v = (uintptr_t)key;
    if (v >= 0x80000000u && v <= 0x80000005u) return 0;
    if (v >= HKEY_CLASSES_ROOT && v <= HKEY_CURRENT_CONFIG) return 0;
    return h_close(key) ? 0 : ERROR_INVALID_HANDLE;
}

WINAPI LONG advapi32_RegFlushKey(HANDLE key) { return 0; }

/* ---- values ---- */

static LONG set_value(HANDLE key, const char *sub, const char *name, DWORD type, const void *data, DWORD len)
{
    int hv;
    char *p, *also;
    LONG r = resolve(key, sub, &hv, &p, &also);
    if (r) return r;
    free(also);
    pthread_mutex_lock(&reg_lock);
    struct hive *h = &hives[hv];
    if (!h->file) h->file = hive_file(hv);
    int fd = h->file ? lock_fd(h) : -1;
    h = hive_get(hv);
    struct rkey *k = h ? walk(h->root, p, sub != NULL, NULL) : NULL;
    if (!k) r = sub ? ERROR_ACCESS_DENIED : ERROR_KEY_DELETED_;
    else if (!val_set(k, name ? name : "", type, data, len)) r = ERROR_NOT_ENOUGH_MEMORY;
    else if (!save(h)) r = ERROR_ACCESS_DENIED;
    unlock_fd(fd);
    pthread_mutex_unlock(&reg_lock);
    free(p);
    return r;
}

static int is_text(DWORD t) { return t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ; }

WINAPI LONG advapi32_RegSetValueExW(HANDLE key, const WCHAR *name, DWORD res, DWORD type, const BYTE *data, DWORD len)
{
    if (len && !data) return ERROR_INVALID_PARAMETER;
    char *n = u8(name);
    LONG r = set_value(key, NULL, n, type, data, len);
    free(n);
    return r;
}

/* UTF-8 text (and MULTI_SZ lists) to the UTF-16 kept */
static WCHAR *text_w(const BYTE *data, DWORD len, DWORD *wlen_out)
{
    WCHAR *w = malloc(2 * ((size_t)len + 2));
    if (!w) return NULL;
    size_t n = utf8_to_utf16((const char *)data, len, w, len + 1, NULL);
    *wlen_out = (DWORD)(2 * n);
    return w;
}

WINAPI LONG advapi32_RegSetValueExA(HANDLE key, const char *name, DWORD res, DWORD type, const BYTE *data, DWORD len)
{
    if (len && !data) return ERROR_INVALID_PARAMETER;
    if (!is_text(type) || !len) return set_value(key, NULL, name, type, data, len);
    DWORD wl;
    WCHAR *w = text_w(data, len, &wl);
    if (!w) return ERROR_NOT_ENOUGH_MEMORY;
    LONG r = set_value(key, NULL, name, type, w, wl);
    free(w);
    return r;
}

WINAPI LONG advapi32_RegSetKeyValueW(HANDLE key, const WCHAR *sub, const WCHAR *name, DWORD type, const void *data,
                                     DWORD len)
{
    char *s = u8(sub), *n = u8(name);
    LONG r = set_value(key, s ? s : "", n, type, data, len);
    free(s);
    free(n);
    return r;
}

/* a value's type and bytes, copied out under the lock */
static LONG get_value(HANDLE key, const char *sub, const char *name, DWORD *type, uint8_t **data, DWORD *len)
{
    pthread_mutex_lock(&reg_lock);
    struct rkey *k = find(key, sub, NULL, NULL);
    struct rval *v = k ? val(k, name ? name : "") : NULL;
    LONG r = 0;
    if (!k) r = sub ? ERROR_FILE_NOT_FOUND : ERROR_FILE_NOT_FOUND;
    else if (!v) r = ERROR_FILE_NOT_FOUND;
    else {
        *type = v->type;
        *len = v->len;
        *data = malloc(v->len + 2);
        if (!*data) r = ERROR_NOT_ENOUGH_MEMORY;
        else {
            memcpy(*data, v->data, v->len);
            (*data)[v->len] = (*data)[v->len + 1] = 0;
        }
    }
    pthread_mutex_unlock(&reg_lock);
    return r;
}

static LONG copy_out(DWORD t, const uint8_t *d, DWORD n, DWORD *type, BYTE *data, DWORD *len)
{
    if (type) *type = t;
    if (!len) return data ? ERROR_INVALID_PARAMETER : 0;
    if (!data) {
        *len = n;
        return 0;
    }
    if (*len < n) {
        *len = n;
        return ERROR_MORE_DATA_;
    }
    memcpy(data, d, n);
    *len = n;
    return 0;
}

WINAPI LONG advapi32_RegQueryValueExW(HANDLE key, const WCHAR *name, DWORD *res, DWORD *type, BYTE *data, DWORD *len)
{
    char *n = u8(name);
    DWORD t, l;
    uint8_t *d;
    LONG r = get_value(key, NULL, n, &t, &d, &l);
    free(n);
    if (r) return r;
    r = copy_out(t, d, l, type, data, len);
    free(d);
    return r;
}

static uint8_t *text_a(DWORD t, const uint8_t *d, DWORD l, DWORD *out)
{
    size_t units = l / 2;
    char *u = malloc(3 * units + 2);
    if (!u) return NULL;
    size_t n = utf16_to_utf8((const WCHAR *)d, units, u, 3 * units + 1, NULL);
    u[n] = 0;
    *out = (DWORD)n;
    (void)t;
    return (uint8_t *)u;
}

WINAPI LONG advapi32_RegQueryValueExA(HANDLE key, const char *name, DWORD *res, DWORD *type, BYTE *data, DWORD *len)
{
    DWORD t, l;
    uint8_t *d;
    LONG r = get_value(key, NULL, name, &t, &d, &l);
    if (r) return r;
    if (is_text(t)) {
        DWORD al;
        uint8_t *a = text_a(t, d, l, &al);
        free(d);
        if (!a) return ERROR_NOT_ENOUGH_MEMORY;
        d = a;
        l = al;
    }
    r = copy_out(t, d, l, type, data, len);
    free(d);
    return r;
}

/* RegGetValue: a subkey, a filter on the type (RRF_RT_*), text ended by
   a zero that is counted */
static int type_ok(DWORD t, DWORD flags)
{
    DWORD m = flags & 0xffff;
    if (m == 0xffff) return 1;
    switch (t) {
    case REG_NONE: return m & 0x01;
    case REG_SZ: return m & 0x02;
    case REG_EXPAND_SZ: return m & 0x04;
    case REG_BINARY: return m & 0x08;
    case REG_DWORD: return m & 0x10;
    case REG_MULTI_SZ: return m & 0x20;
    case REG_QWORD: return m & 0x40;
    }
    return 0;
}

static LONG get_value_filtered(HANDLE key, const char *sub, const char *name, DWORD flags, DWORD *type, void *data,
                               DWORD *len, int ansi)
{
    DWORD t, l;
    uint8_t *d;
    LONG r = get_value(key, sub, name, &t, &d, &l);
    if (r) return r;
    if (!type_ok(t, flags)) {
        free(d);
        return ERROR_UNSUPPORTED_TYPE_;
    }
    if (is_text(t)) {
        if (ansi) {
            DWORD al;
            uint8_t *a = text_a(t, d, l, &al);
            free(d);
            if (!a) return ERROR_NOT_ENOUGH_MEMORY;
            d = a;
            l = al;
            if (!l || d[l - 1]) d[l++] = 0;
        } else if (l < 2 || d[l - 1] || d[l - 2]) {
            l &= ~1u;
            d[l] = d[l + 1] = 0;
            l += 2;
        }
    }
    r = copy_out(t, d, l, type, data, len);
    free(d);
    return r;
}

WINAPI LONG advapi32_RegGetValueW(HANDLE key, const WCHAR *sub, const WCHAR *name, DWORD flags, DWORD *type,
                                  void *data, DWORD *len)
{
    char *s = u8(sub), *n = u8(name);
    LONG r = get_value_filtered(key, s, n, flags, type, data, len, 0);
    free(s);
    free(n);
    return r;
}

WINAPI LONG advapi32_RegGetValueA(HANDLE key, const char *sub, const char *name, DWORD flags, DWORD *type,
                                  void *data, DWORD *len)
{
    return get_value_filtered(key, sub, name, flags, type, data, len, 1);
}

/* the old RegQueryValue: the default value of a subkey, as text */
WINAPI LONG advapi32_RegQueryValueW(HANDLE key, const WCHAR *sub, WCHAR *data, LONG *len)
{
    DWORD l = len ? (DWORD)*len : 0;
    char *s = u8(sub);
    LONG r = get_value_filtered(key, s ? s : "", "", 0x02, NULL, data, len ? &l : NULL, 0);
    free(s);
    if (len) *len = (LONG)l;
    return r;
}

static LONG delete_value(HANDLE key, const char *name)
{
    int hv;
    char *p, *also;
    LONG r = resolve(key, NULL, &hv, &p, &also);
    if (r) return r;
    free(also);
    pthread_mutex_lock(&reg_lock);
    struct hive *h = &hives[hv];
    if (!h->file) h->file = hive_file(hv);
    int fd = h->file ? lock_fd(h) : -1;
    h = hive_get(hv);
    struct rkey *k = h ? walk(h->root, p, 0, NULL) : NULL;
    r = ERROR_FILE_NOT_FOUND;
    if (k)
        for (struct rval **pp = &k->vals; *pp; pp = &(*pp)->next)
            if (!strcasecmp((*pp)->name, name ? name : "")) {
                struct rval *v = *pp;
                *pp = v->next;
                free(v->name);
                free(v->data);
                free(v);
                k->written = now_ft();
                r = save(h) ? 0 : ERROR_ACCESS_DENIED;
                break;
            }
    unlock_fd(fd);
    pthread_mutex_unlock(&reg_lock);
    free(p);
    return r;
}

WINAPI LONG advapi32_RegDeleteValueW(HANDLE key, const WCHAR *name)
{
    char *n = u8(name);
    LONG r = delete_value(key, n);
    free(n);
    return r;
}

WINAPI LONG advapi32_RegDeleteValueA(HANDLE key, const char *name) { return delete_value(key, name); }

/* ---- deleting keys ---- */

static LONG delete_key(HANDLE key, const char *sub, int tree)
{
    int hv;
    char *p, *also;
    LONG r = resolve(key, sub, &hv, &p, &also);
    if (r) return r;
    free(also);
    pthread_mutex_lock(&reg_lock);
    struct hive *h = &hives[hv];
    if (!h->file) h->file = hive_file(hv);
    int fd = h->file ? lock_fd(h) : -1;
    h = hive_get(hv);
    r = ERROR_FILE_NOT_FOUND;
    char *slash = strrchr(p, '\\');
    const char *leaf = slash ? slash + 1 : p;
    if (slash) *slash = 0;
    struct rkey *parent = h && *leaf ? walk(h->root, slash ? p : "", 0, NULL) : NULL;
    if (h && !*leaf && tree) {
        /* RegDeleteTree on the key itself: its subkeys and values go */
        struct rkey *k = walk(h->root, p, 0, NULL);
        if (k) {
            key_free(k->kids);
            k->kids = NULL;
            for (struct rval *v = k->vals, *vn; v; v = vn) {
                vn = v->next;
                free(v->name);
                free(v->data);
                free(v);
            }
            k->vals = NULL;
            r = save(h) ? 0 : ERROR_ACCESS_DENIED;
        }
    } else if (parent) {
        for (struct rkey **pp = &parent->kids; *pp; pp = &(*pp)->next)
            if (!strcasecmp((*pp)->name, leaf)) {
                struct rkey *k = *pp;
                if (k->kids && !tree) {
                    r = ERROR_ACCESS_DENIED;    /* a key with subkeys is not deleted (RegDeleteKey) */
                    break;
                }
                *pp = k->next;
                k->next = NULL;
                key_free(k);
                r = save(h) ? 0 : ERROR_ACCESS_DENIED;
                break;
            }
    }
    unlock_fd(fd);
    pthread_mutex_unlock(&reg_lock);
    free(p);
    return r;
}

WINAPI LONG advapi32_RegDeleteKeyW(HANDLE key, const WCHAR *sub)
{
    if (!sub) return ERROR_INVALID_PARAMETER;
    char *s = u8(sub);
    LONG r = *s ? delete_key(key, s, 0) : ERROR_ACCESS_DENIED;
    free(s);
    return r;
}

WINAPI LONG advapi32_RegDeleteKeyA(HANDLE key, const char *sub)
{
    if (!sub) return ERROR_INVALID_PARAMETER;
    return *sub ? delete_key(key, sub, 0) : ERROR_ACCESS_DENIED;
}

WINAPI LONG advapi32_RegDeleteKeyExW(HANDLE key, const WCHAR *sub, DWORD sam, DWORD res)
{
    return advapi32_RegDeleteKeyW(key, sub);
}

WINAPI LONG advapi32_RegDeleteKeyExA(HANDLE key, const char *sub, DWORD sam, DWORD res)
{
    return advapi32_RegDeleteKeyA(key, sub);
}

WINAPI LONG advapi32_RegDeleteTreeW(HANDLE key, const WCHAR *sub)
{
    char *s = u8(sub);
    LONG r = delete_key(key, s ? s : "", 1);
    free(s);
    return r;
}

WINAPI LONG advapi32_RegDeleteTreeA(HANDLE key, const char *sub) { return delete_key(key, sub ? sub : "", 1); }

/* ---- listing ---- */

static LONG put_name(const char *name, WCHAR *buf, DWORD *cch)
{
    if (!cch) return ERROR_INVALID_PARAMETER;
    size_t n;
    WCHAR *w = u2w(name, -1, &n);
    if (!w) return ERROR_NOT_ENOUGH_MEMORY;
    LONG r = 0;
    if (!buf || *cch < n + 1) r = ERROR_MORE_DATA_;
    else {
        memcpy(buf, w, 2 * (n + 1));
        *cch = (DWORD)n;
    }
    free(w);
    return r;
}

static LONG put_name_a(const char *name, char *buf, DWORD *cch)
{
    if (!cch) return ERROR_INVALID_PARAMETER;
    size_t n = strlen(name);
    if (!buf || *cch < n + 1) return ERROR_MORE_DATA_;
    memcpy(buf, name, n + 1);
    *cch = (DWORD)n;
    return 0;
}

static LONG enum_key(HANDLE key, DWORD i, void *name, DWORD *cch, uint64_t *ft, int ansi)
{
    pthread_mutex_lock(&reg_lock);
    struct rkey *k = find(key, NULL, NULL, NULL);
    LONG r = ERROR_NO_MORE_ITEMS_;
    if (!k) r = ERROR_INVALID_HANDLE;
    else {
        struct rkey *c = k->kids;
        for (DWORD j = 0; c && j < i; j++) c = c->next;
        if (c) {
            r = ansi ? put_name_a(c->name, name, cch) : put_name(c->name, name, cch);
            if (!r && ft) *ft = c->written ? c->written : now_ft();
        }
    }
    pthread_mutex_unlock(&reg_lock);
    return r;
}

WINAPI LONG advapi32_RegEnumKeyExW(HANDLE key, DWORD i, WCHAR *name, DWORD *cch, DWORD *res, WCHAR *cls,
                                   DWORD *ccls, uint64_t *ft)
{
    if (ccls) *ccls = 0;
    if (cls && ccls) cls[0] = 0;
    return enum_key(key, i, name, cch, ft, 0);
}

WINAPI LONG advapi32_RegEnumKeyExA(HANDLE key, DWORD i, char *name, DWORD *cch, DWORD *res, char *cls,
                                   DWORD *ccls, uint64_t *ft)
{
    if (ccls) *ccls = 0;
    if (cls && ccls) cls[0] = 0;
    return enum_key(key, i, name, cch, ft, 1);
}

WINAPI LONG advapi32_RegEnumKeyW(HANDLE key, DWORD i, WCHAR *name, DWORD cch)
{
    return enum_key(key, i, name, &cch, NULL, 0);
}

WINAPI LONG advapi32_RegEnumKeyA(HANDLE key, DWORD i, char *name, DWORD cch)
{
    return enum_key(key, i, name, &cch, NULL, 1);
}

static LONG enum_value(HANDLE key, DWORD i, void *name, DWORD *cch, DWORD *type, BYTE *data, DWORD *len, int ansi)
{
    pthread_mutex_lock(&reg_lock);
    struct rkey *k = find(key, NULL, NULL, NULL);
    LONG r = ERROR_NO_MORE_ITEMS_;
    struct rval *v = NULL;
    char *vname = NULL;
    uint8_t *d = NULL;
    DWORD t = 0, l = 0;
    if (!k) r = ERROR_INVALID_HANDLE;
    else {
        v = k->vals;
        for (DWORD j = 0; v && j < i; j++) v = v->next;
        if (v) {
            vname = strdup(v->name);
            t = v->type;
            l = v->len;
            d = malloc(l + 2);
            if (d) memcpy(d, v->data, l);
            r = vname && d ? 0 : ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    pthread_mutex_unlock(&reg_lock);
    if (!r) {
        r = ansi ? put_name_a(vname, name, cch) : put_name(vname, name, cch);
        if (!r && ansi && is_text(t)) {
            DWORD al;
            uint8_t *a = text_a(t, d, l, &al);
            free(d);
            d = a;
            l = al;
            if (!d) r = ERROR_NOT_ENOUGH_MEMORY;
        }
        if (!r) r = copy_out(t, d, l, type, data, len);
    }
    free(vname);
    free(d);
    return r;
}

WINAPI LONG advapi32_RegEnumValueW(HANDLE key, DWORD i, WCHAR *name, DWORD *cch, DWORD *res, DWORD *type,
                                   BYTE *data, DWORD *len)
{
    return enum_value(key, i, name, cch, type, data, len, 0);
}

WINAPI LONG advapi32_RegEnumValueA(HANDLE key, DWORD i, char *name, DWORD *cch, DWORD *res, DWORD *type,
                                   BYTE *data, DWORD *len)
{
    return enum_value(key, i, name, cch, type, data, len, 1);
}

static LONG query_info(HANDLE key, DWORD *subkeys, DWORD *max_sub, DWORD *values, DWORD *max_name,
                       DWORD *max_val, uint64_t *ft)
{
    pthread_mutex_lock(&reg_lock);
    struct rkey *k = find(key, NULL, NULL, NULL);
    LONG r = 0;
    if (!k) r = ERROR_INVALID_HANDLE;
    else {
        DWORD ns = 0, ms = 0, nv = 0, mn = 0, mv = 0;
        for (struct rkey *c = k->kids; c; c = c->next) {
            ns++;
            size_t n;
            WCHAR *w = u2w(c->name, -1, &n);
            free(w);
            if (n > ms) ms = (DWORD)n;
        }
        for (struct rval *v = k->vals; v; v = v->next) {
            nv++;
            size_t n;
            WCHAR *w = u2w(v->name, -1, &n);
            free(w);
            if (n > mn) mn = (DWORD)n;
            if (v->len > mv) mv = v->len;
        }
        if (subkeys) *subkeys = ns;
        if (max_sub) *max_sub = ms;
        if (values) *values = nv;
        if (max_name) *max_name = mn;
        if (max_val) *max_val = mv;
        if (ft) *ft = k->written ? k->written : now_ft();
    }
    pthread_mutex_unlock(&reg_lock);
    return r;
}

WINAPI LONG advapi32_RegQueryInfoKeyW(HANDLE key, WCHAR *cls, DWORD *ccls, DWORD *res, DWORD *subkeys,
                                      DWORD *max_sub, DWORD *max_cls, DWORD *values, DWORD *max_name,
                                      DWORD *max_val, DWORD *sd, uint64_t *ft)
{
    if (ccls) {
        if (cls && *ccls) cls[0] = 0;
        *ccls = 0;
    }
    if (max_cls) *max_cls = 0;
    if (sd) *sd = 0;
    return query_info(key, subkeys, max_sub, values, max_name, max_val, ft);
}

WINAPI LONG advapi32_RegQueryInfoKeyA(HANDLE key, char *cls, DWORD *ccls, DWORD *res, DWORD *subkeys,
                                      DWORD *max_sub, DWORD *max_cls, DWORD *values, DWORD *max_name,
                                      DWORD *max_val, DWORD *sd, uint64_t *ft)
{
    if (ccls) {
        if (cls && *ccls) cls[0] = 0;
        *ccls = 0;
    }
    if (max_cls) *max_cls = 0;
    if (sd) *sd = 0;
    return query_info(key, subkeys, max_sub, values, max_name, max_val, ft);
}

/* Change notifications are not sent yet: the call returns at once, and
   an event given to it is not set */
WINAPI LONG advapi32_RegNotifyChangeKeyValue(HANDLE key, BOOL tree, DWORD filter, HANDLE ev, BOOL async)
{
    return 0;
}

/* the predefined keys (HKEY_CURRENT_USER ...) aren't cached here */
WINAPI LONG advapi32_RegDisablePredefinedCache(void)
{
    return 0;
}

WINAPI LONG advapi32_RegDisablePredefinedCacheEx(void)
{
    return 0;
}
