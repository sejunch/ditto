/*
 * module.c: the program and the DLLs it brings, in memory.
 *
 * A Windows program comes as an .exe and often DLLs of its own beside it.
 * The system DLLs (kernel32, ntdll, the C runtime...) are winrun's own
 * code (exports.c); every other DLL is a real PE file, found and loaded
 * as Windows' loader does it:
 *
 *   1. find the file: the program's folder, the current folder, then
 *      PATH, with the name's case ignored (Windows' names are);
 *   2. map it at its preferred base, or anywhere with its relocations;
 *   3. bind its imports, loading the DLLs they name, which may import
 *      it back: a module is on the list before its imports are bound;
 *   4. set each section's protection;
 *   5. once all are loaded, run each DLL's TLS callbacks and DllMain
 *      with DLL_PROCESS_ATTACH, those it depends on first.
 *
 * Exports are looked up by name (binary search in the sorted name table)
 * or ordinal, and a forwarded export ("OTHER.Name") is followed.  Each
 * module with static TLS (__declspec(thread)) gets a slot in every
 * thread's ThreadLocalStoragePointer array; DllMain hears of threads
 * starting and ending (DLL_THREAD_ATTACH, DLL_THREAD_DETACH) unless it
 * asked not to, and of the process ending (DLL_PROCESS_DETACH).
 *
 * Modules stay mapped until the process ends: FreeLibrary only counts.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "w64.h"
#include "pe.h"

struct pe_image *w64_modules[W64_MAX_MODULES];
int w64_nmodules;

/* the order DllMain hears of the process starting: each after those it imports */
static struct pe_image *init_order[W64_MAX_MODULES];
static int ninit;

/* LoadLibrary may be called from DllMain, which a load calls: the lock
 * is the thread's for as long as it holds it, however often it takes it */
static pthread_mutex_t lock_m = PTHREAD_MUTEX_INITIALIZER;
static pid_t lock_owner;
static int lock_depth;

static void loader_lock(void)
{
    pid_t me = (pid_t)syscall(SYS_gettid);
    if (__atomic_load_n(&lock_owner, __ATOMIC_ACQUIRE) == me) {
        lock_depth++;
        return;
    }
    pthread_mutex_lock(&lock_m);
    __atomic_store_n(&lock_owner, me, __ATOMIC_RELEASE);
    lock_depth = 1;
}

static void loader_unlock(void)
{
    if (--lock_depth) return;
    __atomic_store_n(&lock_owner, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&lock_m);
}

/* why the last load failed, in the user's language */
static __thread char why[600];

static void fail(const char *ko, const char *en, ...) __attribute__((format(printf, 2, 3)));
static void fail(const char *ko, const char *en, ...)
{
    va_list ap;
    va_start(ap, en);
    vsnprintf(why, sizeof why, w64_english() ? en : ko, ap);
    va_end(ap);
}

const char *w64_load_error(void)
{
    return why;
}

static void *rva(const struct pe_image *im, uint32_t r)
{
    return im->base + r;
}

static int in_module(const struct pe_image *im, const void *p, size_t n)
{
    return (const uint8_t *)p >= im->base && (const uint8_t *)p + n <= im->base + im->size;
}

/* ---- the module list ---- */

struct pe_image *w64_module_at(const void *addr)
{
    int n = __atomic_load_n(&w64_nmodules, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        struct pe_image *im = w64_modules[i];
        if ((const uint8_t *)addr >= im->base && (const uint8_t *)addr < im->base + im->size) return im;
    }
    return NULL;
}

struct pe_image *w64_module_by_key(const char *key)
{
    int n = __atomic_load_n(&w64_nmodules, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (!strcmp(w64_modules[i]->key, key)) return w64_modules[i];
    return NULL;
}

static int add_module(struct pe_image *im)
{
    if (w64_nmodules >= W64_MAX_MODULES) {
        fail("모듈이 너무 많습니다 (%d개까지)", "too many modules (at most %d)", W64_MAX_MODULES);
        return -1;
    }
    w64_modules[w64_nmodules] = im;
    __atomic_store_n(&w64_nmodules, w64_nmodules + 1, __ATOMIC_RELEASE);
    return 0;
}

/* ---- mapping ---- */

static int relocate(struct pe_image *im, const struct pe_dirent *d, int64_t delta)
{
    uint8_t *p = rva(im, d->rva), *end = p + d->size;
    while (p + 8 <= end) {
        uint32_t page = *(uint32_t *)p, bsize = *(uint32_t *)(p + 4);
        if (bsize < 8 || p + bsize > end) {
            fail("%s: 재배치 정보가 손상되었습니다", "%s: damaged base relocations", im->path);
            return -1;
        }
        for (uint16_t *e = (uint16_t *)(p + 8); (uint8_t *)e < p + bsize; e++) {
            int type = *e >> 12, off = *e & 0xfff;
            uint8_t *at = rva(im, page + off);
            if (!in_module(im, at, 8)) {
                if (!type) continue;
                fail("%s: 재배치 위치가 이미지 밖에 있습니다", "%s: a base relocation lies outside the image", im->path);
                return -1;
            }
            switch (type) {
            case 0: break;                                   /* padding */
            case 3: *(uint32_t *)at += (uint32_t)delta; break;   /* HIGHLOW */
            case 10: *(uint64_t *)at += delta; break;            /* DIR64 */
            default:
                fail("%s: 재배치 종류 %d는 지원하지 않습니다", "%s: base relocation type %d isn't supported", im->path, type);
                return -1;
            }
        }
        p += bsize;
    }
    return 0;
}

static void protect(struct pe_image *im, const struct pe_section *s, int nsec)
{
    for (int i = 0; i < nsec; i++) {
        uint32_t c = s[i].characteristics;
        int prot = 0;
        if (c & 0x40000000) prot |= PROT_READ;
        if (c & 0x80000000) prot |= PROT_WRITE | PROT_READ;
        if (c & 0x20000000) prot |= PROT_EXEC | PROT_READ;
        uint64_t start = s[i].virtual_address & ~0xfffull;
        uint64_t len = ((uint64_t)s[i].virtual_address + (s[i].virtual_size ? s[i].virtual_size : s[i].size_of_raw_data) + 0xfff) & ~0xfffull;
        if (len > im->size) len = im->size;
        if (len > start) mprotect(im->base + start, len - start, prot);
    }
    mprotect(im->base, 0x1000, PROT_READ);
}

/* ---- exports ---- */

static void *resolve(const char *dll, const char *name, struct pe_image *for_im, int delay);

/* the export `name` ("#N" or a pointer below 0x10000 for an ordinal) */
void *w64_module_export(struct pe_image *im, const char *name)
{
    const struct pe_dirent *ed = &im_dir(im, PE_DIR_EXPORT);
    if (!ed->rva || ed->size < 40) return NULL;
    const uint32_t *d = rva(im, ed->rva);
    uint32_t ord_base = d[4], nfuncs = d[5], nnames = d[6];
    const uint32_t *funcs = rva(im, d[7]), *names = rva(im, d[8]);
    const uint16_t *ords = rva(im, d[9]);
    uint32_t idx = UINT32_MAX;
    if ((uintptr_t)name < 0x10000)
        idx = (uint32_t)(uintptr_t)name - ord_base;
    else if (name[0] == '#')
        idx = (uint32_t)strtoul(name + 1, NULL, 10) - ord_base;
    else {
        /* the name table is sorted, as the linker writes it */
        long lo = 0, hi = (long)nnames - 1;
        while (lo <= hi) {
            long mid = (lo + hi) / 2;
            int c = strcmp(rva(im, names[mid]), name);
            if (!c) {
                idx = ords[mid];
                break;
            }
            if (c < 0) lo = mid + 1;
            else hi = mid - 1;
        }
    }
    if (idx >= nfuncs || !funcs[idx]) return NULL;
    uint32_t f = funcs[idx];
    if (f < ed->rva || f >= ed->rva + ed->size) return rva(im, f);

    /* forwarded: "OTHER.Name" or "OTHER.#N" */
    const char *fwd = rva(im, f);
    const char *dot = strrchr(fwd, '.');
    if (!dot || dot == fwd || dot - fwd > 100) return NULL;
    char dll[112];
    snprintf(dll, sizeof dll, "%.*s", (int)(dot - fwd), fwd);
    return resolve(dll, dot + 1, im, 0);
}

/* ---- finding a DLL's file ---- */

/* the entry in dir whose name is name, ignoring case */
static char *find_in(const char *dir, const char *name)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct stat st;
    if (!stat(path, &st) && S_ISREG(st.st_mode)) return strdup(path);
    DIR *d = opendir(dir);
    if (!d) return NULL;
    char *found = NULL;
    for (struct dirent *e; !found && (e = readdir(d));)
        if (!strcasecmp(e->d_name, name)) {
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
            if (!stat(path, &st) && S_ISREG(st.st_mode)) found = strdup(path);
        }
    closedir(d);
    return found;
}

static char *dir_of(const char *path)
{
    char *d = strdup(path);
    char *s = d ? strrchr(d, '/') : NULL;
    if (!d) return NULL;
    if (s == d) d[1] = 0;
    else if (s) *s = 0;
    else strcpy(d, ".");
    return d;
}

/* The folders SetDllDirectory and AddDllDirectory name, searched after
 * the program's own folder (Ditto paths, malloc'd; [0] is SetDllDirectory's) */
#define DLL_DIRS 16
static char *dll_dirs[DLL_DIRS];

/* slot 0 replaces SetDllDirectory's folder (NULL clears it); otherwise a
 * new slot, whose number+1 is the cookie, or 0 when they're all taken */
int w64_dll_dir(int slot, const char *upath)
{
    loader_lock();
    int r = 0;
    if (slot == 0) {
        free(dll_dirs[0]);
        dll_dirs[0] = upath ? strdup(upath) : NULL;
        r = 1;
    } else if (slot < 0) {
        for (int i = 1; i < DLL_DIRS && !r; i++)
            if (!dll_dirs[i]) {
                dll_dirs[i] = strdup(upath);
                r = i + 1;
            }
    } else if (slot - 1 < DLL_DIRS && slot > 1 && dll_dirs[slot - 1]) {
        free(dll_dirs[slot - 1]);
        dll_dirs[slot - 1] = NULL;
        r = 1;
    }
    loader_unlock();
    return r;
}

/* name as a program gives it: "x.dll", "x", "sub\x.dll", "C:\...\x.dll" */
static char *find_dll(const char *name, const struct pe_image *importer)
{
    char file[256];
    if (strchr(name, '\\') || strchr(name, '/')) {
        char *p = strchr(name, '\\') || (isalpha((unsigned char)name[0]) && name[1] == ':') ? win_to_unix(name) : strdup(name);
        if (!p) return NULL;
        char *dir = dir_of(p), *base = strrchr(p, '/');
        char *r = dir ? find_in(dir, base ? base + 1 : p) : NULL;
        if (!r && dir && !strchr(base ? base + 1 : p, '.')) {
            snprintf(file, sizeof file, "%s.dll", base ? base + 1 : p);
            r = find_in(dir, file);
        }
        free(dir);
        free(p);
        return r;
    }
    snprintf(file, sizeof file, "%s%s", name, strchr(name, '.') ? "" : ".dll");
    char *r = NULL;
    char *dir = dir_of(w64_image.path);
    if (dir) r = find_in(dir, file);
    free(dir);
    if (!r && importer && importer != &w64_image) {
        dir = dir_of(importer->path);
        if (dir) r = find_in(dir, file);
        free(dir);
    }
    for (int i = 0; i < DLL_DIRS && !r; i++)
        if (dll_dirs[i]) r = find_in(dll_dirs[i], file);
    if (!r) r = find_in(".", file);
    const char *path = getenv("PATH");
    if (!r && path) {
        char *copy = strdup(path), *save = NULL;
        for (char *p = copy ? strtok_r(copy, ":", &save) : NULL; p && !r; p = strtok_r(NULL, ":", &save))
            r = find_in(p, file);
        free(copy);
    }
    return r;
}

/* ---- loading ---- */

static int bind_imports(struct pe_image *im);

static int missing_count;
static char missing_list[2048];

const char *w64_missing_imports(void) { return missing_list; }

/* WINRUN_VERBOSE=2: each missing import on a line of its own, also for
 * the DLLs loaded later with LoadLibrary */
static void note_missing(const char *key, const char *name, const struct pe_image *for_im)
{
    const char *v = getenv("WINRUN_VERBOSE");
    if (v && atoi(v) >= 2) {
        const char *b = strrchr(for_im->path, '/');
        dprintf(2, "winrun: %s: %s!%s\n", b ? b + 1 : for_im->path, key, name);
    }
}

/* whether the program brings a DLL of its own (in its folder, the current
 * folder or PATH), for w64_known_dll */
static int brings(const char *key)
{
    static struct { char key[64]; int has; } seen[8];
    static int nseen;
    for (int i = 0; i < nseen; i++)
        if (!strcmp(seen[i].key, key)) return seen[i].has;
    char name[80];
    snprintf(name, sizeof name, "%s.dll", key);
    char *p = find_dll(name, NULL);
    free(p);
    if (nseen < 8) {
        snprintf(seen[nseen].key, sizeof seen[nseen].key, "%s", key);
        seen[nseen++].has = p != NULL;
    }
    return p != NULL;
}

/* a function a module imports from dll.  delay: a delay-loaded import,
 * which Windows binds only when it is first called, so a DLL that isn't
 * there stops the program then and not at the start. */
static int loading_main;        /* binding the program's own imports: none of its code has run */

static void *resolve(const char *dll, const char *name, struct pe_image *for_im, int delay)
{
    char key[64];
    w64_dll_base(dll, key, sizeof key);
    /* Vulkan and Direct3D need the Linux libraries: winrun-linux (vulkan.c) */
    if (loading_main) w64_linux_switch(key);
    if (w64_known_dll(key)) {
        void *fn = w64_lookup(key, name);
        if (fn) return fn;
        note_missing(key, name, for_im);
        missing_count++;
        size_t l = strlen(missing_list);
        if (l < sizeof missing_list - 80)
            snprintf(missing_list + l, sizeof missing_list - l, "%s%s!%s", l ? ", " : "", key, name);
        return w64_missing_stub(key, name);
    }
    struct pe_image *m = w64_load_module(dll, for_im);
    if (!m) {
        if (!delay && !getenv("WINRUN_LAX")) return NULL;
        note_missing(key, name, for_im);
        missing_count++;
        return w64_missing_stub(key, name);
    }
    void *fn = w64_module_export(m, name);
    if (!fn)
        fail("%s에 함수 %s 없음 (가져다 쓰는 모듈: %s)", "%s has no %s (which %s imports)", m->path, name, for_im->path);
    return fn;
}

static void *bind_one(const char *dll, struct pe_image *im, uint64_t thunk, int delay)
{
    char name[256];
    if (thunk >> 63) {
        snprintf(name, sizeof name, "#%u", (unsigned)(thunk & 0xffff));
    } else {
        const char *n = rva(im, (uint32_t)thunk + 2);
        if (!in_module(im, n, 1)) return NULL;
        snprintf(name, sizeof name, "%s", n);
    }
    return resolve(dll, name, im, delay);
}

static int bind_imports(struct pe_image *im)
{
    const struct pe_dirent *d = &im_dir(im, PE_DIR_IMPORT);
    if (d->size) {
        for (struct pe_import *imp = rva(im, d->rva); in_module(im, imp, sizeof *imp) && imp->name; imp++) {
            const char *dll = rva(im, imp->name);
            uint64_t *names = rva(im, imp->original_first_thunk ? imp->original_first_thunk : imp->first_thunk);
            uint64_t *iat = rva(im, imp->first_thunk);
            for (size_t i = 0; names[i]; i++) {
                void *fn = bind_one(dll, im, names[i], 0);
                if (!fn) return -1;
                iat[i] = (uint64_t)fn;
            }
        }
    }
    /* delay-loaded imports are bound at once, like the others */
    d = &im_dir(im, PE_DIR_DELAY_IMPORT);
    if (d->size) {
        for (struct pe_delay *dl = rva(im, d->rva); in_module(im, dl, sizeof *dl) && dl->dll_name; dl++) {
            const char *dll = rva(im, dl->dll_name);
            uint64_t *names = rva(im, dl->import_name_table);
            uint64_t *iat = rva(im, dl->import_address_table);
            for (size_t i = 0; names[i]; i++) {
                void *fn = bind_one(dll, im, names[i], 1);
                if (!fn) return -1;
                iat[i] = (uint64_t)fn;
            }
            if (dl->module_handle) {
                char key[64];
                w64_dll_base(dll, key, sizeof key);
                struct pe_image *m = w64_module_by_key(key);
                *(void **)rva(im, dl->module_handle) = m ? m->base : im->base;
            }
        }
    }
    return 0;
}

static int read_file(const char *path, uint8_t **data, size_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    uint8_t *p = mmap(NULL, st.st_size ? st.st_size : 1, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return -ENOMEM;
    *data = p;
    *size = st.st_size;
    return 0;
}

/* map the file at path into im: headers, sections, relocations */
static int map_image(struct pe_image *im, const char *path, int want_dll)
{
    uint8_t *f = NULL;
    size_t fsize = 0;
    int r = read_file(path, &f, &fsize);
    if (r) {
        fail("%s: %s", "%s: %s", path, strerror(-r));
        return -1;
    }
    int ok = -1;
    snprintf(im->path, sizeof im->path, "%s", path);
    const struct pe_file *fh;
    const struct pe_opt *o;
    const struct pe_section *sec;
    uint8_t *base;
    uint32_t pe;
    if (fsize < 0x40 || f[0] != 'M' || f[1] != 'Z') {
        fail("%s는 윈도우 프로그램이 아닙니다 (MZ 머리가 없음)", "%s isn't a Windows program (no MZ header)", path);
        goto out;
    }
    pe = *(uint32_t *)(f + 0x3c);
    if (pe > fsize - 24 || memcmp(f + pe, "PE\0\0", 4)) {
        fail("%s는 MS-DOS 프로그램입니다. 64비트 윈도우 프로그램만 실행됩니다", "%s is an MS-DOS program; only 64-bit Windows programs run", path);
        goto out;
    }
    fh = (void *)(f + pe + 4);
    if (fh->machine == 0x14c) {
        fail("%s는 32비트 윈도우 프로그램입니다. Ditto는 64비트(x64) 프로그램을 실행합니다", "%s is a 32-bit Windows program; Ditto runs 64-bit (x64) ones", path);
        goto out;
    }
    if (fh->machine == 0xaa64) {
        fail("%s는 ARM64 윈도우용입니다. Ditto는 x64 프로그램을 실행합니다", "%s is for ARM64 Windows; Ditto runs x64 ones", path);
        goto out;
    }
    if (fh->machine != 0x8664) {
        fail("%s: 기계 종류 0x%x는 x64가 아닙니다", "%s: machine type 0x%x isn't x64", path, fh->machine);
        goto out;
    }
    o = (void *)(fh + 1);
    if ((uint8_t *)o + sizeof *o > f + fsize || o->magic != 0x20b) {
        fail("%s: PE32+ 이미지가 아닙니다", "%s: not a PE32+ image", path);
        goto out;
    }
    if (!want_dll && (fh->characteristics & 0x2000)) {
        fail("%s는 DLL이지 프로그램이 아닙니다", "%s is a DLL, not a program", path);
        goto out;
    }
    if (want_dll && !(fh->characteristics & 0x2000)) {
        fail("%s는 DLL이 아닙니다", "%s isn't a DLL", path);
        goto out;
    }
    if (!want_dll && o->subsystem != 3 && o->subsystem != 2) {
        fail("%s: 하위 시스템 %u는 윈도우 프로그램이 아닙니다", "%s: subsystem %u isn't a Windows program", path, o->subsystem);
        goto out;
    }
    sec = (void *)((uint8_t *)o + fh->size_of_optional_header);
    if ((uint8_t *)(sec + fh->number_of_sections) > f + fsize) {
        fail("%s: 섹션 표가 손상되었습니다", "%s: damaged section table", path);
        goto out;
    }

    im->size = (o->size_of_image + 0xfff) & ~0xfffull;
    uint8_t *want = (uint8_t *)o->image_base;
    base = mmap(want, im->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
        fail("%s: %lu KB를 올릴 자리가 없습니다", "%s: no room for %lu KB", path, (unsigned long)(im->size >> 10));
        goto out;
    }
    im->base = base;
    memcpy(base, f, o->size_of_headers < fsize ? o->size_of_headers : fsize);
    for (int i = 0; i < fh->number_of_sections; i++) {
        const struct pe_section *s = &sec[i];
        uint32_t n = s->size_of_raw_data;
        if (s->virtual_size && n > s->virtual_size) n = s->virtual_size;
        if (!n) continue;
        if ((uint64_t)s->pointer_to_raw_data + n > fsize || (uint64_t)s->virtual_address + n > im->size) {
            fail("%s: 섹션 %.8s가 파일이나 이미지 밖에 있습니다", "%s: section %.8s lies outside the file or the image", path, s->name);
            goto unmap;
        }
        memcpy(base + s->virtual_address, f + s->pointer_to_raw_data, n);
    }
    /* from here on, the headers are read from the mapped copy */
    fh = (void *)(base + pe + 4);
    o = (void *)(fh + 1);
    im->opt = o;
    im->file = fh;
    im->sections = (void *)((uint8_t *)o + fh->size_of_optional_header);
    if (base != want) {
        if (!im_dir(im, PE_DIR_BASERELOC).size || (fh->characteristics & 1)) {
            fail("%s는 %p에 실려야 하는데 그 자리가 이미 쓰이고 있고, 재배치 정보도 없습니다",
                 "%s must load at %p, which is taken, and has no relocations", path, want);
            goto unmap;
        }
        if (relocate(im, &im_dir(im, PE_DIR_BASERELOC), base - want)) goto unmap;
        ((struct pe_opt *)o)->image_base = (uint64_t)base;
    }
    im->entry = o->address_of_entry_point;
    im->stack_reserve = o->size_of_stack_reserve;
    im->stack_commit = o->size_of_stack_commit;
    im->subsystem = o->subsystem;
    im->is_dll = want_dll;
    im->thread_calls = 1;

    const struct pe_dirent *t = &im_dir(im, PE_DIR_TLS);
    if (t->size) {
        const struct pe_tls *tls = rva(im, t->rva);
        im->tls_start = (uint8_t *)tls->start_address_of_raw_data;
        im->tls_data_size = tls->end_address_of_raw_data - tls->start_address_of_raw_data;
        im->tls_zero_size = tls->size_of_zero_fill;
        im->tls_index = (uint32_t *)tls->address_of_index;
        im->tls_callbacks = (void **)tls->address_of_callbacks;
    }
    const struct pe_dirent *x = &im_dir(im, PE_DIR_EXCEPTION);
    if (x->size) {
        im->pdata = rva(im, x->rva);
        im->pdata_count = x->size / 12;
    }
    ok = 0;
    goto out;
unmap:
    munmap(base, im->size);
    im->base = NULL;
out:
    munmap(f, fsize ? fsize : 1);
    return ok;
}

/* each module with static TLS has a slot; slot 0 is the program's */
static uint32_t ntls_slots;
#define TLS_SLOTS 64

static void give_tls_slot(struct pe_image *im)
{
    if (!im->tls_index) return;
    if (ntls_slots >= TLS_SLOTS) {
        im->tls_index = NULL;       /* it gets none; its TLS reads will fault */
        return;
    }
    im->tls_slot = ntls_slots++;
    *im->tls_index = im->tls_slot;
}

/* the thread's TLS block for one module */
static void tls_block(struct teb *t, struct pe_image *im)
{
    if (!im->tls_index) return;
    void **arr = t->thread_local_storage;
    if (!arr) {
        arr = calloc(TLS_SLOTS, sizeof(void *));
        if (!arr) w64_die("스레드 지역 저장소에 쓸 메모리가 부족합니다", "out of memory for thread-local storage");
        t->thread_local_storage = arr;
    }
    if (arr[im->tls_slot]) return;
    uint8_t *blk = calloc(1, im->tls_data_size + im->tls_zero_size + 16);
    if (!blk) w64_die("스레드 지역 저장소에 쓸 메모리가 부족합니다", "out of memory for thread-local storage");
    memcpy(blk, im->tls_start, im->tls_data_size);
    arr[im->tls_slot] = blk;
}

typedef void (WINAPI *tls_callback)(void *module, DWORD reason, void *reserved);
typedef BOOL (WINAPI *dll_main)(void *module, DWORD reason, void *reserved);

static BOOL notify(struct pe_image *im, DWORD reason, void *reserved)
{
    if (im->tls_callbacks)
        for (void **cb = im->tls_callbacks; *cb; cb++) ((tls_callback)*cb)(im->base, reason, reserved);
    if (im->is_dll && im->entry && (reason == 0 || reason == 1 || im->thread_calls))
        return ((dll_main)(im->base + im->entry))(im->base, reason, reserved);
    return TRUE;
}

/* Load a DLL and what it imports.  Returns NULL, with w64_load_error()
 * saying why, if it or anything it needs can't be loaded. */
struct pe_image *w64_load_module(const char *name, struct pe_image *importer)
{
    char key[64];
    w64_dll_base(name, key, sizeof key);
    struct pe_image *im = w64_module_by_key(key);
    if (im && im->failed) {
        fail("앞서 불러오지 못한 DLL: %s", "%s failed to load earlier", im->path);
        return NULL;
    }
    if (im) return im;
    char *path = find_dll(name, importer);
    if (!path) {
        if (importer)
            fail("%s에 필요한 DLL(%s)이 Ditto에 없고, 프로그램 폴더·현재 폴더·PATH에서도 찾지 못했습니다",
                 "%s needs %s, which Ditto doesn't provide and which isn't in the program's folder, the current folder or PATH",
                 importer->path, name);
        else
            fail("DLL(%s)을 프로그램 폴더·현재 폴더·PATH에서 찾지 못했습니다",
                 "%s isn't in the program's folder, the current folder or PATH", name);
        return NULL;
    }
    im = calloc(1, sizeof *im);
    if (!im) {
        free(path);
        fail("메모리가 부족합니다", "out of memory");
        return NULL;
    }
    snprintf(im->key, sizeof im->key, "%s", key);
    int r = map_image(im, path, 1);
    free(path);
    if (r || add_module(im)) {
        if (im->base) munmap(im->base, im->size);
        free(im);
        return NULL;
    }
    give_tls_slot(im);
    if (bind_imports(im)) {
        im->failed = 1;                     /* it stays on the list, unusable */
        return NULL;
    }
    const struct pe_section *sec = im->sections;
    protect(im, sec, im->file->number_of_sections);
    init_order[ninit++] = im;
    return im;
}

/* the program itself */
void w64_load_main(const char *path)
{
    struct pe_image *im = &w64_image;
    why[0] = 0;
    if (map_image(im, path, 0)) w64_die("%s", "%s", why);
    const char *b = strrchr(path, '/');
    w64_dll_base(b ? b + 1 : path, im->key, sizeof im->key);
    w64_opt = im->opt;
    add_module(im);
    give_tls_slot(im);
    /* DXVK's DLLs beside it: it may load them later (LoadLibrary) */
    w64_linux_switch_dir(path);
    w64_brings_dll = brings;
    loading_main = 1;
    int bad = bind_imports(im);
    loading_main = 0;
    if (bad) w64_die("%s", "%s", why);
    if (missing_count && getenv("WINRUN_VERBOSE"))
        dprintf(2, "winrun: %d imported functions aren't in Ditto yet (they stop the program if called): %s\n",
                missing_count, missing_list);
    protect(im, im->sections, im->file->number_of_sections);
}

/* ---- the program's life ---- */

static int process_started;
static int nnotified;           /* init_order[0..nnotified) have heard DLL_PROCESS_ATTACH */

/* DLL_PROCESS_ATTACH to the modules loaded since the last time; FALSE
 * from a DllMain makes that module unusable */
static int attach_new(void *reserved)
{
    int ok = 1;
    for (; nnotified < ninit; nnotified++) {
        struct pe_image *m = init_order[nnotified];
        if (m->failed) continue;
        if (!notify(m, 1, reserved)) {
            m->failed = 1;
            if (ok) fail("%s: DllMain이 초기화에 실패했습니다", "%s's DllMain failed to initialize", m->path);
            ok = 0;
            continue;
        }
        m->attached = 1;
    }
    return ok;
}

/* the main thread, before the program's entry point: TLS blocks, then
 * DLL_PROCESS_ATTACH to each DLL and the program's TLS callbacks */
void w64_process_attach(struct teb *t)
{
    loader_lock();
    for (int i = 0; i < w64_nmodules; i++) tls_block(t, w64_modules[i]);
    if (!attach_new((void *)1)) {
        loader_unlock();
        w64_die("%s", "%s", why);
    }
    process_started = 1;
    notify(&w64_image, 1, NULL);
    loader_unlock();
}

void w64_thread_attach(struct teb *t)
{
    loader_lock();
    for (int i = 0; i < w64_nmodules; i++) tls_block(t, w64_modules[i]);
    for (int i = 0; i < ninit; i++)
        if (init_order[i]->attached) notify(init_order[i], 2, NULL);
    notify(&w64_image, 2, NULL);
    loader_unlock();
}

void fls_thread_exit(struct teb *t);

void w64_thread_detach(struct teb *t)
{
    loader_lock();
    notify(&w64_image, 3, NULL);
    for (int i = ninit; i-- > 0;)
        if (init_order[i]->attached) notify(init_order[i], 3, NULL);
    loader_unlock();
    fls_thread_exit(t);
}

/* ExitProcess: DLL_PROCESS_DETACH, last loaded first */
static int detaching;

void w64_process_detach(void)
{
    int done = __atomic_load_n(&detaching, __ATOMIC_ACQUIRE);
    if (!process_started || done) return;
    loader_lock();
    __atomic_store_n(&detaching, 1, __ATOMIC_RELEASE);
    for (int i = ninit; i-- > 0;)
        if (init_order[i]->attached) {
            init_order[i]->attached = 0;
            notify(init_order[i], 0, (void *)1);
        }
    notify(&w64_image, 0, (void *)1);
    loader_unlock();
}

/* Whether the process is ending: DLLs (DXVK's) leave their threads alone then. */
WINAPI BYTE nt_RtlDllShutdownInProgress(void)
{
    return __atomic_load_n(&detaching, __ATOMIC_ACQUIRE);
}

/* LoadLibrary: load it and what it needs, then tell the new ones */
struct pe_image *w64_load_library(const char *name)
{
    loader_lock();
    why[0] = 0;
    struct pe_image *im = w64_load_module(name, NULL);
    struct teb *t = w64_teb();
    for (int i = 0; i < w64_nmodules; i++) tls_block(t, w64_modules[i]);
    /* the DLLs that did load hear of it even if one they were loaded
     * with didn't, so a later load finds them ready */
    if (!attach_new(NULL) && im && im->failed) im = NULL;
    if (im) im->refs++;
    loader_unlock();
    return im;
}

int w64_free_library(struct pe_image *im)
{
    loader_lock();
    if (im->refs > 0) im->refs--;
    loader_unlock();
    return 1;
}
