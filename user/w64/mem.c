/*
 * mem.c: kernel32's memory: heaps, VirtualAlloc and file mappings.
 *
 * Every heap is the C library's malloc (it is thread-safe and returns
 * 16-byte aligned blocks, as Windows' heaps do on x64).  VirtualAlloc
 * reserves address space with mmap(PROT_NONE) on 64 KB boundaries and
 * commits it with mprotect; the reservations are remembered so that
 * MEM_RELEASE and VirtualQuery know their extent.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <malloc.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <sys/sysinfo.h>

#include "w64.h"
#include "handle.h"
#include "xproc.h"

#define HEAP_ZERO_MEMORY 0x8
#define HEAP_REALLOC_IN_PLACE_ONLY 0x10

static int heap_marker;
#define PROCESS_HEAP ((HANDLE)&heap_marker)

WINAPI HANDLE k32_GetProcessHeap(void)
{
    return PROCESS_HEAP;
}

WINAPI DWORD k32_GetProcessHeaps(DWORD n, HANDLE *out)
{
    if (n) out[0] = PROCESS_HEAP;
    return 1;
}

WINAPI HANDLE k32_HeapCreate(DWORD opts, SIZE_T initial, SIZE_T max)
{
    int *h = malloc(16);
    return h;
}

WINAPI BOOL k32_HeapDestroy(HANDLE h)
{
    if (h != PROCESS_HEAP) free(h);
    return TRUE;
}

WINAPI void *k32_HeapAlloc(HANDLE heap, DWORD flags, SIZE_T n)
{
    void *p = flags & HEAP_ZERO_MEMORY ? calloc(1, n ? n : 1) : malloc(n ? n : 1);
    if (!p) set_error(ERROR_NOT_ENOUGH_MEMORY);
    return p;
}

WINAPI BOOL k32_HeapFree(HANDLE heap, DWORD flags, void *p)
{
    free(p);
    return TRUE;
}

WINAPI SIZE_T k32_HeapSize(HANDLE heap, DWORD flags, const void *p)
{
    return p ? malloc_usable_size((void *)p) : (SIZE_T)-1;
}

WINAPI void *k32_HeapReAlloc(HANDLE heap, DWORD flags, void *p, SIZE_T n)
{
    if (!p) return k32_HeapAlloc(heap, flags, n);
    size_t old = malloc_usable_size(p);
    if (flags & HEAP_REALLOC_IN_PLACE_ONLY) {
        if (n <= old) return p;
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if ((flags & HEAP_ZERO_MEMORY) && n > old) memset((char *)q + old, 0, n - old);
    return q;
}

WINAPI BOOL k32_HeapValidate(HANDLE heap, DWORD flags, const void *p)
{
    return TRUE;
}

WINAPI BOOL k32_HeapSetInformation(HANDLE heap, int cls, void *info, SIZE_T n)
{
    return TRUE;
}

/* LocalAlloc and GlobalAlloc: LMEM_FIXED blocks only (LMEM_ZEROINIT 0x40) */
WINAPI void *k32_LocalAlloc(UINT flags, SIZE_T n)
{
    return k32_HeapAlloc(PROCESS_HEAP, flags & 0x40 ? HEAP_ZERO_MEMORY : 0, n);
}

WINAPI void *k32_LocalFree(void *p)
{
    free(p);
    return NULL;
}

WINAPI void *k32_LocalReAlloc(void *p, SIZE_T n, UINT flags)
{
    return k32_HeapReAlloc(PROCESS_HEAP, flags & 0x40 ? HEAP_ZERO_MEMORY : 0, p, n);
}

WINAPI void *k32_GlobalAlloc(UINT flags, SIZE_T n)
{
    return k32_LocalAlloc(flags, n);
}

WINAPI void *k32_GlobalFree(void *p)
{
    free(p);
    return NULL;
}

WINAPI void *k32_GlobalLock(void *p)
{
    return p;
}

WINAPI BOOL k32_GlobalUnlock(void *p)
{
    return TRUE;
}

/* a Global or Local handle is the block itself */
WINAPI SIZE_T k32_GlobalSize(void *p)
{
    return p ? malloc_usable_size(p) : 0;
}

WINAPI SIZE_T k32_LocalSize(void *p)
{
    return p ? malloc_usable_size(p) : 0;
}

WINAPI void *k32_GlobalReAlloc(void *p, SIZE_T n, UINT flags)
{
    return k32_LocalReAlloc(p, n, flags);
}

WINAPI void *k32_GlobalHandle(const void *p)
{
    return (void *)p;
}

WINAPI void *k32_LocalLock(void *p)
{
    return p;
}

WINAPI BOOL k32_LocalUnlock(void *p)
{
    return TRUE;
}

WINAPI UINT k32_GlobalFlags(void *p)
{
    return 0;
}

/* ---- VirtualAlloc ---- */

#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_DECOMMIT 0x4000
#define MEM_RELEASE 0x8000
#define MEM_FREE 0x10000
#define MEM_PRIVATE 0x20000
#define MEM_MAPPED 0x40000
#define MEM_IMAGE 0x1000000
#define MEM_RESET 0x80000

struct region {
    uint8_t *base;
    size_t size;
    DWORD protect;      /* at reservation */
    struct region *next;
};

static struct region *regions;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int prot_of(DWORD p)
{
    switch (p & 0xff) {
    case 0x01: return PROT_NONE;
    case 0x02: return PROT_READ;
    case 0x04: case 0x08: return PROT_READ | PROT_WRITE;
    case 0x10: return PROT_EXEC;
    case 0x20: return PROT_READ | PROT_EXEC;
    case 0x40: case 0x80: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default: return -1;
    }
}

static struct region *find_region(const void *p)
{
    for (struct region *r = regions; r; r = r->next)
        if ((uint8_t *)p >= r->base && (uint8_t *)p < r->base + r->size) return r;
    return NULL;
}

WINAPI void *k32_VirtualAlloc(void *addr, SIZE_T size, DWORD type, DWORD protect)
{
    int prot = prot_of(protect);
    if (!size || prot < 0) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (protect & 0x100) prot = PROT_NONE;     /* PAGE_GUARD: no access until touched */
    if (type & MEM_RESET) return addr;
    pthread_mutex_lock(&lock);
    if (!(type & MEM_RESERVE) && addr) {
        /* commit inside an existing reservation */
        struct region *r = find_region(addr);
        if (!r) {
            pthread_mutex_unlock(&lock);
            set_error(ERROR_INVALID_ADDRESS);
            return NULL;
        }
        uint8_t *start = (uint8_t *)((uintptr_t)addr & ~0xfffull);
        uint8_t *end = (uint8_t *)(((uintptr_t)addr + size + 0xfff) & ~0xfffull);
        pthread_mutex_unlock(&lock);
        if (mprotect(start, end - start, prot) < 0) {
            fail_errno();
            return NULL;
        }
        return start;
    }
    size_t len = (size + 0xffff) & ~0xffffull;
    uint8_t *base;
    if (addr) {
        uint8_t *want = (uint8_t *)((uintptr_t)addr & ~0xffffull);
        base = mmap(want, len, (type & MEM_COMMIT) ? prot : PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (base != MAP_FAILED && base != want) {
            munmap(base, len);
            pthread_mutex_unlock(&lock);
            set_error(ERROR_INVALID_ADDRESS);
            return NULL;
        }
    } else {
        uint8_t *raw = mmap(NULL, len + 0x10000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (raw == MAP_FAILED) {
            base = MAP_FAILED;
        } else {
            base = (uint8_t *)(((uintptr_t)raw + 0xffff) & ~0xffffull);
            if (base > raw) munmap(raw, base - raw);
            munmap(base + len, raw + len + 0x10000 - (base + len));
            if ((type & MEM_COMMIT) && prot != PROT_NONE) mprotect(base, len, prot);
        }
    }
    if (base == MAP_FAILED) {
        pthread_mutex_unlock(&lock);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    struct region *r = malloc(sizeof *r);
    r->base = base;
    r->size = len;
    r->protect = protect;
    r->next = regions;
    regions = r;
    pthread_mutex_unlock(&lock);
    return base;
}

WINAPI BOOL k32_VirtualFree(void *addr, SIZE_T size, DWORD type)
{
    pthread_mutex_lock(&lock);
    struct region **pp = &regions, *r;
    while ((r = *pp) && !((uint8_t *)addr >= r->base && (uint8_t *)addr < r->base + r->size)) pp = &r->next;
    if (!r) {
        pthread_mutex_unlock(&lock);
        set_error(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    if (type & MEM_RELEASE) {
        if (size || addr != r->base) {
            pthread_mutex_unlock(&lock);
            set_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        munmap(r->base, r->size);
        *pp = r->next;
        free(r);
    } else if (type & MEM_DECOMMIT) {
        uint8_t *start = (uint8_t *)((uintptr_t)addr & ~0xfffull);
        size_t len = size ? (((uintptr_t)addr + size + 0xfff) & ~0xfffull) - (uintptr_t)start
                          : (size_t)(r->base + r->size - start);
        mmap(start, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
    }
    pthread_mutex_unlock(&lock);
    return TRUE;
}

WINAPI BOOL k32_VirtualProtect(void *addr, SIZE_T size, DWORD protect, DWORD *old)
{
    int prot = prot_of(protect);
    if (prot < 0) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (protect & 0x100) prot = PROT_NONE;
    uint8_t *start = (uint8_t *)((uintptr_t)addr & ~0xfffull);
    uint8_t *end = (uint8_t *)(((uintptr_t)addr + size + 0xfff) & ~0xfffull);
    if (old) {
        struct region *r = find_region(addr);
        *old = r ? r->protect : 0x04;
        if (!r && w64_module_at(addr)) *old = 0x20;
    }
    if (mprotect(start, end - start, prot) < 0) return fail_errno();
    return TRUE;
}

struct mbi {
    void *base, *alloc_base;
    DWORD alloc_protect;
    WORD partition, pad;
    SIZE_T size;
    DWORD state, protect, type, pad2;
};

/* The mapping that holds addr, as the kernel lists it in /proc/self/maps:
 * its start and end, its protection in Windows' terms, and where its
 * allocation starts (a no-access guard mapping just below it, as under a
 * thread's stack, is part of it).  0 when the kernel has no such list or
 * the address isn't mapped. */
static int kernel_mapping(uintptr_t addr, uintptr_t *start, uintptr_t *end, DWORD *protect, uintptr_t *alloc)
{
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[8192];
    size_t have = 0;
    int found = 0;
    uintptr_t prev_end = 0, prev_start = 0;
    int prev_none = 0;
    for (;;) {
        ssize_t n = read(fd, buf + have, sizeof buf - 1 - have);
        if (n <= 0) break;
        have += (size_t)n;
        buf[have] = 0;
        char *line = buf, *nl;
        while ((nl = memchr(line, '\n', buf + have - line))) {
            *nl = 0;
            unsigned long s, e;
            char perms[8] = "";
            if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) == 3) {
                if (addr >= s && addr < e) {
                    *start = s;
                    *end = e;
                    int r = perms[0] == 'r', w = perms[1] == 'w', x = perms[2] == 'x';
                    *protect = x ? (w ? 0x40 : r ? 0x20 : 0x10) : w ? 0x04 : r ? 0x02 : 0x01;
                    *alloc = prev_none && prev_end == s ? prev_start : s;
                    found = 1;
                    break;
                }
                prev_none = perms[0] == '-' && perms[1] == '-' && perms[2] == '-';
                prev_start = s;
                prev_end = e;
            }
            line = nl + 1;
        }
        if (found) break;
        have = (size_t)(buf + have - line);
        memmove(buf, line, have);
    }
    close(fd);
    return found;
}

WINAPI SIZE_T k32_VirtualQuery(const void *addr, struct mbi *m, SIZE_T len)
{
    if (len < sizeof *m) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memset(m, 0, sizeof *m);
    uintptr_t page = (uintptr_t)addr & ~0xfffull;
    m->base = (void *)page;
    pthread_mutex_lock(&lock);
    struct region *r = find_region(addr);
    if (r) {
        m->alloc_base = r->base;
        m->alloc_protect = r->protect;
        m->size = r->base + r->size - (uint8_t *)page;
        m->state = MEM_COMMIT;
        m->protect = r->protect;
        m->type = MEM_PRIVATE;
    } else if (w64_module_at(addr)) {
        struct pe_image *im = w64_module_at(addr);
        m->alloc_base = im->base;
        m->alloc_protect = 0x80;
        m->size = im->base + im->size - (uint8_t *)page;
        m->state = MEM_COMMIT;
        m->protect = 0x20;
        m->type = MEM_IMAGE;
    } else {
        /* the kernel says what is mapped there, or mincore whether it is */
        unsigned char v;
        uintptr_t s, e, alloc;
        DWORD prot;
        if (kernel_mapping(page, &s, &e, &prot, &alloc)) {
            m->alloc_base = (void *)alloc;
            m->alloc_protect = prot;
            m->size = e - page;
            m->state = prot == 0x01 ? MEM_RESERVE : MEM_COMMIT;
            m->protect = prot == 0x01 ? 0 : prot;
            m->type = MEM_PRIVATE;
        } else if (mincore((void *)page, 4096, &v) == 0) {
            m->alloc_base = (void *)page;
            m->alloc_protect = 0x04;
            m->size = 4096;
            m->state = MEM_COMMIT;
            m->protect = 0x04;
            m->type = MEM_PRIVATE;
        } else {
            m->size = 4096;
            m->state = MEM_FREE;
            m->protect = 0x01;
        }
    }
    pthread_mutex_unlock(&lock);
    return sizeof *m;
}

WINAPI BOOL k32_FlushInstructionCache(HANDLE p, const void *a, SIZE_T n)
{
    return TRUE;
}

/* ---- file mappings ----
 * A mapping is an fd: the file's, or a memory file (memfd) for one
 * backed by the paging file.  Passing it to another process passes the
 * fd, so both map the same pages.  A mapping made with a name is listed
 * in the registry (xproc.c); another process opening the name asks one
 * of the processes that hold it for the fd. */

struct mapping {
    struct wobj o;
    int fd;
    uint64_t size;
    DWORD protect;
    int sh;                     /* named: its registry slot + 1 */
    struct mapping *next;       /* the named ones, which other processes may ask for */
};

struct view {
    void *base;
    size_t len;
    struct view *next;
};

static struct view *views;
static struct mapping *named_maps;
static pthread_mutex_t maps_lock = PTHREAD_MUTEX_INITIALIZER;

static void mapping_destroy(struct wobj *o)
{
    struct mapping *m = (struct mapping *)o;
    if (m->sh) {
        pthread_mutex_lock(&maps_lock);
        for (struct mapping **pp = &named_maps; *pp; pp = &(*pp)->next) {
            if (*pp == m) {
                *pp = m->next;
                break;
            }
        }
        pthread_mutex_unlock(&maps_lock);
        xs_unuse(m->sh - 1);
    }
    if (m->fd >= 0) close(m->fd);
    free(m);
}

static struct mapping *mapping_new(int fd, uint64_t size, DWORD protect, int sh)
{
    struct mapping *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->o.refs = 1;
    m->o.destroy = mapping_destroy;
    m->fd = fd;
    m->size = size;
    m->protect = protect;
    m->sh = sh;
    if (sh) {
        pthread_mutex_lock(&maps_lock);
        m->next = named_maps;
        named_maps = m;
        pthread_mutex_unlock(&maps_lock);
    }
    return m;
}

int w64_mapping_export(void *obj, struct xfer *x, int *fd)
{
    struct mapping *m = obj;
    x->a = (int64_t)m->size;
    x->b = m->protect;
    *fd = fcntl(m->fd, F_DUPFD_CLOEXEC, 3);
    return *fd < 0 ? errno_to_win(errno) : 0;
}

struct wobj *w64_mapping_import(const struct xfer *x, int fd)
{
    struct mapping *m = mapping_new(fd, (uint64_t)x->a, (DWORD)x->b, 0);
    return m ? &m->o : NULL;
}

/* another process asks for the named mapping in this registry slot */
int w64_mapping_by_slot(int slot, struct xfer *x, int *fd)
{
    int err = ERROR_FILE_NOT_FOUND;
    pthread_mutex_lock(&maps_lock);
    for (struct mapping *m = named_maps; m; m = m->next) {
        if (m->sh == slot + 1) {
            x->kind = H_MAPPING;
            err = w64_mapping_export(m, x, fd);
            break;
        }
    }
    pthread_mutex_unlock(&maps_lock);
    return err;
}

/* A handle to the named mapping in a slot this process now uses: its
 * own, or one another process holds (ERROR_FILE_NOT_FOUND if none can
 * give it). */
static HANDLE mapping_of_slot(int slot, uint32_t gen)
{
    struct mapping *mine = NULL;
    pthread_mutex_lock(&maps_lock);
    for (struct mapping *m = named_maps; m && !mine; m = m->next)
        if (m->sh == slot + 1) mine = m;
    if (mine) __atomic_add_fetch(&mine->o.refs, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&maps_lock);
    if (mine) {
        xs_unuse(slot);         /* this process used it already */
        HANDLE h = h_new(H_MAPPING, mine, -1);
        if (!h) mine->o.destroy(&mine->o);
        return h;
    }
    pid_t pids[16];
    int n = xs_holders(slot, pids, 16);
    for (int i = 0; i < n; i++) {
        struct xfer x;
        int fd;
        if (xa_object(pids[i], slot, gen, &x, &fd) || fd < 0) continue;
        struct mapping *m = mapping_new(fd, (uint64_t)x.a, (DWORD)x.b, slot + 1);
        if (!m) {
            close(fd);
            break;
        }
        HANDLE h = h_new(H_MAPPING, m, -1);
        if (!h) mapping_destroy(&m->o);
        return h;
    }
    xs_unuse(slot);
    set_error(ERROR_FILE_NOT_FOUND);
    return NULL;
}

WINAPI HANDLE k32_CreateFileMappingW(HANDLE file, void *sa, DWORD protect, DWORD max_high, DWORD max_low,
                                     const WCHAR *name)
{
    uint64_t size = (uint64_t)max_high << 32 | max_low;
    int fd;
    int sh = 0;
    if (name && *name) {
        int existed;
        uint32_t gen;
        int slot = xs_create(H_MAPPING, XS_CLS_OBJECT, name, &existed, &gen, NULL);
        if (slot == -2) {
            set_error(ERROR_INVALID_HANDLE);
            return NULL;
        }
        if (slot >= 0 && existed) {
            /* the existing one, whatever size was asked for */
            HANDLE h = mapping_of_slot(slot, gen);
            if (h) {
                h_inherit_sa(h, sa);
                set_error(ERROR_ALREADY_EXISTS);
            }
            return h;
        }
        if (slot >= 0) sh = slot + 1;
    }
    if (file == INVALID_HANDLE_VALUE) {
        if (!size) {
            set_error(ERROR_INVALID_PARAMETER);
            goto fail;
        }
        fd = memfd_create("winrun-mapping", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, size) < 0) {
            if (fd >= 0) close(fd);
            fail_errno();
            goto fail;
        }
    } else {
        int f = h_fd(file);
        if (f < 0) {
            set_error(ERROR_INVALID_HANDLE);
            goto fail;
        }
        struct stat st;
        if (fstat(f, &st) < 0) {
            fail_errno();
            goto fail;
        }
        if (!size) {
            if (!st.st_size) {
                set_error(1006);    /* ERROR_FILE_INVALID: an empty file can't be mapped */
                goto fail;
            }
            size = st.st_size;
        } else if (size > (uint64_t)st.st_size && (protect & 0xff) != 0x02 && (protect & 0xff) != 0x20) {
            if (ftruncate(f, size) < 0) {
                fail_errno();
                goto fail;
            }
        }
        fd = fcntl(f, F_DUPFD_CLOEXEC, 3);
    }
    struct mapping *m = mapping_new(fd, size, protect, sh);
    if (!m) {
        close(fd);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        goto fail;
    }
    HANDLE h = h_new(H_MAPPING, m, -1);
    if (!h) {
        mapping_destroy(&m->o);
        return NULL;
    }
    h_inherit_sa(h, sa);
    set_error(0);
    return h;
fail:
    if (sh) xs_unuse(sh - 1);
    return NULL;
}

WINAPI HANDLE k32_CreateFileMappingA(HANDLE file, void *sa, DWORD protect, DWORD hi, DWORD lo, const char *name)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = k32_CreateFileMappingW(file, sa, protect, hi, lo, w);
    free(w);
    return h;
}

WINAPI HANDLE k32_OpenFileMappingW(DWORD access, BOOL inherit, const WCHAR *name)
{
    uint32_t gen;
    int slot = name && *name ? xs_open(H_MAPPING, XS_CLS_OBJECT, name, &gen) : -1;
    if (slot == -2) {
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    if (slot < 0) {
        set_error(ERROR_FILE_NOT_FOUND);
        return NULL;
    }
    HANDLE h = mapping_of_slot(slot, gen);
    if (h && inherit) h_get(h, H_FREE)->flags |= HF_INHERIT;
    return h;
}

WINAPI HANDLE k32_OpenFileMappingA(DWORD access, BOOL inherit, const char *name)
{
    WCHAR *w = name ? u2w(name, -1, NULL) : NULL;
    HANDLE h = k32_OpenFileMappingW(access, inherit, w);
    free(w);
    return h;
}

static void *map_view(HANDLE hm, DWORD access, DWORD off_high, DWORD off_low, SIZE_T n, int low);

WINAPI void *k32_MapViewOfFile(HANDLE hm, DWORD access, DWORD off_high, DWORD off_low, SIZE_T n)
{
    return map_view(hm, access, off_high, off_low, n, 0);
}

/* The same below 4 GiB, for 32-bit programs (pe32.c) */
void *w64_map_view_low(HANDLE hm, DWORD access, DWORD off_high, DWORD off_low, SIZE_T n)
{
    return map_view(hm, access, off_high, off_low, n, 1);
}

static void *map_view(HANDLE hm, DWORD access, DWORD off_high, DWORD off_low, SIZE_T n, int low)
{
    struct mapping *m = h_obj(hm, H_MAPPING);
    if (!m) {
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    uint64_t off = (uint64_t)off_high << 32 | off_low;
    if (off & 0xffff) {
        set_error(ERROR_MAPPED_ALIGNMENT);
        return NULL;
    }
    if (!n) n = m->size - off;
    if (off + n > m->size) {
        set_error(ERROR_ACCESS_DENIED);
        return NULL;
    }
    int prot = PROT_READ, flags = MAP_SHARED;
    if (access & 2) prot |= PROT_WRITE;                 /* FILE_MAP_WRITE */
    /* FILE_MAP_COPY (1) is also SECTION_QUERY, part of FILE_MAP_ALL_ACCESS:
     * copy-on-write only when asked for alone (or with FILE_MAP_EXECUTE), as Windows reads it */
    if ((access & ~0x20u) == 1) { prot |= PROT_WRITE; flags = MAP_PRIVATE; }
    if (access & 0x20) prot |= PROT_EXEC;
    void *p = MAP_FAILED;
    if (low) {
        for (uintptr_t a = 0x40000000; p == MAP_FAILED && a + n < 0xf0000000u; a += 0x01000000) {
            p = mmap((void *)a, n, prot, flags | MAP_FIXED_NOREPLACE, m->fd, off);
            if (p != MAP_FAILED && (uintptr_t)p != a) {
                munmap(p, n);
                p = MAP_FAILED;
            }
        }
        if (p == MAP_FAILED) errno = ENOMEM;
    } else
        p = mmap(NULL, n, prot, flags, m->fd, off);
    if (p == MAP_FAILED) {
        fail_errno();
        return NULL;
    }
    struct view *v = malloc(sizeof *v);
    v->base = p;
    v->len = n;
    pthread_mutex_lock(&lock);
    v->next = views;
    views = v;
    pthread_mutex_unlock(&lock);
    return p;
}

WINAPI void *k32_MapViewOfFileEx(HANDLE hm, DWORD access, DWORD hi, DWORD lo, SIZE_T n, void *base)
{
    if (base) {
        set_error(ERROR_INVALID_ADDRESS);
        return NULL;
    }
    return k32_MapViewOfFile(hm, access, hi, lo, n);
}

WINAPI BOOL k32_UnmapViewOfFile(const void *p)
{
    pthread_mutex_lock(&lock);
    struct view **pp = &views, *v;
    while ((v = *pp) && v->base != p) pp = &v->next;
    if (!v) {
        pthread_mutex_unlock(&lock);
        set_error(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    *pp = v->next;
    pthread_mutex_unlock(&lock);
    munmap(v->base, v->len);
    free(v);
    return TRUE;
}

WINAPI BOOL k32_FlushViewOfFile(const void *p, SIZE_T n)
{
    uintptr_t start = (uintptr_t)p & ~0xfffull;
    if (msync((void *)start, n ? n + ((uintptr_t)p - start) : 4096, MS_SYNC) < 0) return fail_errno();
    return TRUE;
}

/* ---- how much memory there is ---- */

struct memstatus_ex {
    DWORD length, load;
    uint64_t total_phys, avail_phys, total_page, avail_page, total_virt, avail_virt, avail_ext;
};

WINAPI BOOL k32_GlobalMemoryStatusEx(struct memstatus_ex *m)
{
    if (!m || m->length != sizeof *m) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    struct sysinfo si;
    uint64_t total = 512ull << 20, avail = 256ull << 20, swap = 0, swap_free = 0;
    if (sysinfo(&si) == 0) {
        uint64_t u = si.mem_unit ? si.mem_unit : 1;
        total = si.totalram * u;
        avail = (si.freeram + si.bufferram) * u;
        swap = si.totalswap * u;
        swap_free = si.freeswap * u;
    }
    if (avail > total) avail = total;
    m->load = total ? (DWORD)((total - avail) * 100 / total) : 0;
    m->total_phys = total;
    m->avail_phys = avail;
    m->total_page = total + swap;           /* the commit limit */
    m->avail_page = avail + swap_free;
    m->total_virt = 0x7ffffffe0000ull;      /* a 64-bit process's user address space */
    m->avail_virt = 0x7ffffffe0000ull - (total - avail);
    m->avail_ext = 0;
    return TRUE;
}

/* MEMORYSTATUS: the same with SIZE_T fields, and no failure */
WINAPI void k32_GlobalMemoryStatus(SIZE_T *m)
{
    struct memstatus_ex x;
    memset(&x, 0, sizeof x);
    x.length = sizeof x;
    k32_GlobalMemoryStatusEx(&x);
    DWORD head[2] = {56, x.load};
    memcpy(m, head, 8);
    m[1] = x.total_phys;
    m[2] = x.avail_phys;
    m[3] = x.total_page;
    m[4] = x.avail_page;
    m[5] = x.total_virt;
    m[6] = x.avail_virt;
}

/* ---- another process's memory ----
 * Only the current process can be reached this way: another Windows
 * program is another winrun, whose memory this one can't see. */

WINAPI DWORD k32_GetProcessId(HANDLE h);

static int own_process(HANDLE h)
{
    if (h == PSEUDO_PROCESS || k32_GetProcessId(h) == (DWORD)getpid()) return 1;
    set_error(ERROR_ACCESS_DENIED);
    return 0;
}

WINAPI void *k32_VirtualAllocEx(HANDLE h, void *addr, SIZE_T size, DWORD type, DWORD protect)
{
    return own_process(h) ? k32_VirtualAlloc(addr, size, type, protect) : NULL;
}

WINAPI BOOL k32_VirtualFreeEx(HANDLE h, void *addr, SIZE_T size, DWORD type)
{
    return own_process(h) && k32_VirtualFree(addr, size, type);
}

WINAPI BOOL k32_VirtualProtectEx(HANDLE h, void *addr, SIZE_T size, DWORD protect, DWORD *old)
{
    return own_process(h) && k32_VirtualProtect(addr, size, protect, old);
}

WINAPI SIZE_T k32_VirtualQueryEx(HANDLE h, const void *addr, struct mbi *m, SIZE_T len)
{
    return own_process(h) ? k32_VirtualQuery(addr, m, len) : 0;
}

WINAPI BOOL k32_ReadProcessMemory(HANDLE h, const void *addr, void *buf, SIZE_T n, SIZE_T *done)
{
    if (done) *done = 0;
    if (!own_process(h)) return FALSE;
    WINAPI NTSTATUS nt_NtReadVirtualMemory(HANDLE process, const void *a, void *b, SIZE_T k, SIZE_T *d);
    if (nt_NtReadVirtualMemory(h, addr, buf, n, done)) {
        set_error(299);             /* ERROR_PARTIAL_COPY */
        return FALSE;
    }
    return TRUE;
}

/* writing to the program's own code is allowed, as on Windows, by
 * making the pages writable for the time of the copy */
WINAPI BOOL k32_WriteProcessMemory(HANDLE h, void *addr, const void *buf, SIZE_T n, SIZE_T *done)
{
    if (done) *done = 0;
    if (!own_process(h)) return FALSE;
    struct mbi m;
    if (!k32_VirtualQuery(addr, &m, sizeof m) || (m.state == MEM_COMMIT && (m.protect & 0x101))) {
        set_error(ERROR_NOACCESS);
        return FALSE;
    }
    uint8_t *start = (uint8_t *)((uintptr_t)addr & ~0xfffull);
    uint8_t *end = (uint8_t *)(((uintptr_t)addr + n + 0xfff) & ~0xfffull);
    DWORD old = 0;
    int changed = !(m.state == MEM_COMMIT && (m.protect & 0xcc)) && k32_VirtualProtect(start, end - start, 0x40, &old);
    memcpy(addr, buf, n);
    if (changed) k32_VirtualProtect(start, end - start, old ? old : 0x20, &old);
    if (done) *done = n;
    return TRUE;
}

/* a file mapping's size, for NtQuerySection; 0 when h isn't one */
int w64_mapping_size(HANDLE h, uint64_t *size)
{
    struct mapping *m = h_obj(h, H_MAPPING);
    if (!m) return 0;
    *size = m->size;
    if (!*size && m->fd >= 0) {
        struct stat st;
        if (fstat(m->fd, &st) == 0) *size = (uint64_t)st.st_size;
    }
    return 1;
}
