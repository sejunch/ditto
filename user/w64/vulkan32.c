/*
 * vulkan32.c: vulkan-1.dll for 32-bit Windows programs.
 *
 * A 32-bit program's Vulkan calls come here from pe32.c's call layer,
 * which hands each one the program's stack (its stdcall arguments).  The
 * functions tools/vkgen32.c writes from the Khronos headers (vkthunk32.c)
 * convert the structures that differ in 32 bits (pointers, size_t,
 * dispatchable handles; pNext chains) and call the 64-bit vulkan-1.dll
 * (vulkan.c, vkthunk.c), so everything the 64-bit side does (the Linux
 * loader, surfaces and swapchains in dwin windows) serves 32-bit programs
 * too.  This file has what those functions use, and what they cannot do
 * by conversion alone:
 *
 *   - dispatchable handles: the 32-bit program's VkDevice is a 16-byte
 *     object below 4 GiB holding the 64-bit handle (a table finds the
 *     object again for a handle written back, as vkEnumeratePhysicalDevices
 *     writes the same devices each time);
 *   - memory the program maps must be below 4 GiB, where the 64-bit driver
 *     would not put it: host-visible memory is allocated here, below 4 GiB,
 *     and given to the driver with VK_EXT_external_memory_host (enabled on
 *     every device that has it), so that vkMapMemory returns an address in
 *     it;
 *   - vkGetInstanceProcAddr and vkGetDeviceProcAddr return 32-bit stubs
 *     (pe32_vk_stub), and only for commands the 64-bit side has;
 *   - debug callbacks would be 32-bit code called from the driver's
 *     threads: a messenger is accepted and never calls;
 *   - the device extensions whose commands cannot be converted
 *     (vk32_hidden_exts) are not shown.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vk32.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

void *h32_alloc(size_t n, int zero);            /* heap32.c: below 4 GiB */

static int verbose = -1;

static bool vk_verbose(void)
{
    if (verbose < 0) verbose = getenv("WINRUN_VULKAN_DEBUG") != NULL;
    return verbose;
}

#define DBG(...) do { if (vk_verbose()) fprintf(stderr, "winrun vulkan32: " __VA_ARGS__); } while (0)

/* ---- one call's structures ---- */

struct cvblk {
    struct cvblk *next;
    _Alignas(16) unsigned char data[];
};

void cv_init(struct cv *cv)
{
    cv->used = 0;
    cv->more = NULL;
}

void *cv_alloc(struct cv *cv, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (cv->used + n <= sizeof cv->buf) {
        void *p = cv->buf + cv->used;
        cv->used += n;
        memset(p, 0, n);
        return p;
    }
    struct cvblk *b = calloc(1, sizeof *b + (n ? n : 16));
    if (!b) {
        fprintf(stderr, "winrun vulkan32: out of memory\n");
        abort();
    }
    b->next = cv->more;
    cv->more = b;
    return b->data;
}

void cv_done(struct cv *cv)
{
    for (struct cvblk *b = cv->more, *n; b; b = n) {
        n = b->next;
        free(b);
    }
    cv->more = NULL;
}

/* ---- dispatchable handles ---- */

#define ICD_LOADER_MAGIC 0x01CDC0DEu
#define NBUCKETS 1024

struct wrap {
    uint32_t magic, pad;
    uint64_t h;                         /* the 64-bit handle */
};

struct wnode {
    void *h;
    struct wrap *w;
    struct wnode *next;
};

static struct wnode *buckets[NBUCKETS];
static pthread_mutex_t wlock = PTHREAD_MUTEX_INITIALIZER;

static unsigned bucket(void *h) { return (unsigned)(((uintptr_t)h >> 4) * 2654435761u) % NBUCKETS; }

void *vk32_unwrap(uint32_t h)
{
    if (!h) return NULL;
    return (void *)(uintptr_t)((const struct wrap *)P32(h))->h;
}

uint32_t vk32_wrap(void *h)
{
    if (!h) return 0;
    unsigned b = bucket(h);
    pthread_mutex_lock(&wlock);
    for (struct wnode *n = buckets[b]; n; n = n->next)
        if (n->h == h) {
            pthread_mutex_unlock(&wlock);
            return (uint32_t)(uintptr_t)n->w;
        }
    /* never freed: a handle the driver gives again (a command buffer from
       a reset pool) finds its object, which holds the same handle */
    struct wrap *w = h32_alloc(sizeof *w, 1);
    struct wnode *n = malloc(sizeof *n);
    if (!w || !n) {
        pthread_mutex_unlock(&wlock);
        fprintf(stderr, "winrun vulkan32: no memory below 4 GiB for a handle\n");
        abort();
    }
    w->magic = ICD_LOADER_MAGIC;
    w->h = (uint64_t)(uintptr_t)h;
    *n = (struct wnode){h, w, buckets[b]};
    buckets[b] = n;
    pthread_mutex_unlock(&wlock);
    return (uint32_t)(uintptr_t)w;
}

void **vk32_unwrap_n(struct cv *cv, const uint32_t *h, uint32_t n)
{
    void **d = cv_alloc(cv, sizeof *d * n);
    for (uint32_t i = 0; i < n; i++) d[i] = vk32_unwrap(h[i]);
    return d;
}

void vk32_wrap_n(uint32_t *out, void *const *h, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) out[i] = vk32_wrap(h[i]);
}

void **vk32_widen_n(struct cv *cv, const uint32_t *p, uint32_t n)
{
    void **d = cv_alloc(cv, sizeof *d * n);
    for (uint32_t i = 0; i < n; i++) d[i] = P32(p[i]);
    return d;
}

int vk32_ptr_out(uint32_t at, void *v)
{
    uint32_t *o = P32(at);
    if ((uintptr_t)v >> 32) {
        DBG("a pointer above 4 GiB for the program: %p\n", v);
        *o = 0;
        return 0;
    }
    *o = (uint32_t)(uintptr_t)v;
    return 1;
}

void vk32_skipped(uint32_t stype)
{
    DBG("left out of a pNext chain: structure type %u\n", stype);
}

/* ---- the 64-bit side ---- */

WINAPI PFN_vkVoidFunction vulkan_vkGetInstanceProcAddr(VkInstance inst, const char *name);
WINAPI PFN_vkVoidFunction vulkan_vkGetDeviceProcAddr(VkDevice dev, const char *name);
WINAPI VkResult vulkan_vkCreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *info,
                                      const VkAllocationCallbacks *alloc, VkDevice *dev);
WINAPI VkResult vulkan_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice phys, const char *layer, uint32_t *count,
                                                            VkExtensionProperties *out);
WINAPI void vulkan_vkGetPhysicalDeviceProperties2(VkPhysicalDevice phys, VkPhysicalDeviceProperties2 *p);
WINAPI void vulkan_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice phys, VkPhysicalDeviceMemoryProperties *p);
WINAPI VkResult vulkan_vkAllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *alloc,
                                        VkDeviceMemory *mem);
WINAPI void vulkan_vkFreeMemory(VkDevice dev, VkDeviceMemory mem, const VkAllocationCallbacks *alloc);

/* ---- the program's commands ---- */

static uint64_t t32_vkGetInstanceProcAddr(const uint32_t *a);
static uint64_t t32_vkGetDeviceProcAddr(const uint32_t *a);

static const struct vk32_cmd own[] = {
    {"vkGetInstanceProcAddr", t32_vkGetInstanceProcAddr, 2},
    {"vkGetDeviceProcAddr", t32_vkGetDeviceProcAddr, 2},
};

static const struct vk32_cmd *cmd_of(const char *name)
{
    if (!name || name[0] != 'v' || name[1] != 'k') return NULL;
    for (size_t i = 0; i < sizeof own / sizeof *own; i++)
        if (!strcmp(own[i].name, name)) return &own[i];
    for (const struct vk32_cmd *c = vk32_cmds; c->name; c++)
        if (!strcmp(c->name, name)) return c;
    return NULL;
}

void *vk32_fn(const char *name)
{
    const struct vk32_cmd *c = cmd_of(name);
    return c ? (void *)c->fn : NULL;
}

const char *vk32_sig(const char *name)
{
    static char sigs[64][12];
    const struct vk32_cmd *c = cmd_of(name);
    if (!c || c->slots < 0 || c->slots >= 64) return NULL;
    char *s = sigs[c->slots];
    if (!s[0]) snprintf(s, sizeof sigs[0], "R%d", c->slots);
    return s;
}

/* a stub for a command the 64-bit side has (found = its function there) */
static uint32_t stub_of(const char *name, bool found)
{
    if (!found || !cmd_of(name)) {
        DBG("no 32-bit %s\n", name ? name : "(null)");
        return 0;
    }
    return pe32_vk_stub(name);
}

static uint64_t t32_vkGetInstanceProcAddr(const uint32_t *a)
{
    const char *name = P32(a[1]);
    if (!a[1]) return 0;
    if (!strcmp(name, "vkGetInstanceProcAddr") || !strcmp(name, "vkGetDeviceProcAddr")) return stub_of(name, true);
    return stub_of(name, vulkan_vkGetInstanceProcAddr(vk32_unwrap(a[0]), name) != NULL);
}

static uint64_t t32_vkGetDeviceProcAddr(const uint32_t *a)
{
    const char *name = P32(a[1]);
    if (!a[1]) return 0;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return stub_of(name, true);
    return stub_of(name, vulkan_vkGetDeviceProcAddr(vk32_unwrap(a[0]), name) != NULL);
}

/* ---- devices and their memory ---- */

struct dev {
    VkDevice dev;
    bool host_import;                   /* VK_EXT_external_memory_host on */
    VkDeviceSize align;                 /* minImportedHostPointerAlignment */
    VkPhysicalDeviceMemoryProperties mem;
};

#define MAX_DEVS 16
static struct dev devs[MAX_DEVS];
static int ndevs;

struct lowmem {
    VkDeviceMemory mem;
    void *p;
    size_t size;
};

static struct lowmem *lows;
static int nlows, caplows;
static pthread_mutex_t mem_lock = PTHREAD_MUTEX_INITIALIZER;

static struct dev *dev_of(VkDevice d)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].dev == d) return &devs[i];
    return NULL;
}

static bool has_ext(VkPhysicalDevice phys, const char *name)
{
    uint32_t n = 0;
    if (vulkan_vkEnumerateDeviceExtensionProperties(phys, NULL, &n, NULL) != VK_SUCCESS || !n) return false;
    VkExtensionProperties *e = calloc(n, sizeof *e);
    bool found = false;
    if (e && vulkan_vkEnumerateDeviceExtensionProperties(phys, NULL, &n, e) >= 0)
        for (uint32_t i = 0; i < n && !found; i++) found = !strcmp(e[i].extensionName, name);
    free(e);
    return found;
}

VkResult vk32_vkCreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc,
                             VkDevice *out)
{
    static const char HOST[] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    VkDeviceCreateInfo ci = *info;
    bool host = has_ext(phys, HOST), had = false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++) had |= !strcmp(info->ppEnabledExtensionNames[i], HOST);
    const char **names = NULL;
    if (host && !had) {
        names = calloc(info->enabledExtensionCount + 1, sizeof *names);
        if (!names) return VK_ERROR_OUT_OF_HOST_MEMORY;
        for (uint32_t i = 0; i < info->enabledExtensionCount; i++) names[i] = info->ppEnabledExtensionNames[i];
        names[info->enabledExtensionCount] = HOST;
        ci.enabledExtensionCount++;
        ci.ppEnabledExtensionNames = names;
    }
    VkResult r = vulkan_vkCreateDevice(phys, &ci, alloc, out);
    free(names);
    if (r != VK_SUCCESS) return r;
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = host ? &hp : NULL};
    vulkan_vkGetPhysicalDeviceProperties2(phys, &p2);
    pthread_mutex_lock(&mem_lock);
    struct dev *d = dev_of(NULL);       /* a free entry */
    if (!d && ndevs < MAX_DEVS) d = &devs[ndevs++];
    if (d) {
        d->dev = *out;
        d->host_import = host;
        d->align = hp.minImportedHostPointerAlignment ? hp.minImportedHostPointerAlignment : 4096;
        vulkan_vkGetPhysicalDeviceMemoryProperties(phys, &d->mem);
    }
    pthread_mutex_unlock(&mem_lock);
    if (!host) DBG("%s missing: mapped memory may be above 4 GiB\n", HOST);
    return VK_SUCCESS;
}

/* what needs VK_KHR_acceleration_structure, hidden with it (its geometry is a
   union of structures, which the conversions do not take apart yet) */
static const char *const NEEDS_AS[] = {
    "VK_KHR_ray_tracing_pipeline", "VK_KHR_ray_query", "VK_KHR_ray_tracing_maintenance1",
    "VK_KHR_ray_tracing_position_fetch", "VK_NV_ray_tracing_motion_blur", "VK_EXT_opacity_micromap",
    "VK_NV_displacement_micromap", "VK_NV_ray_tracing_invocation_reorder", NULL,
};

VkResult vk32_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice phys, const char *layer, uint32_t *count,
                                                   VkExtensionProperties *out)
{
    uint32_t n = 0;
    VkResult r = vulkan_vkEnumerateDeviceExtensionProperties(phys, layer, &n, NULL);
    if (r != VK_SUCCESS) return r;
    VkExtensionProperties *all = calloc(n ? n : 1, sizeof *all);
    if (!all) return VK_ERROR_OUT_OF_HOST_MEMORY;
    r = vulkan_vkEnumerateDeviceExtensionProperties(phys, layer, &n, all);
    if (r < 0) {
        free(all);
        return r;
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        bool hide = false;
        for (int j = 0; vk32_hidden_exts[j] && !hide; j++) hide = !strcmp(all[i].extensionName, vk32_hidden_exts[j]);
        for (int j = 0; NEEDS_AS[j] && !hide; j++) hide = !strcmp(all[i].extensionName, NEEDS_AS[j]);
        if (hide) DBG("hidden from 32-bit programs: %s\n", all[i].extensionName);
        else all[k++] = all[i];
    }
    r = VK_SUCCESS;
    if (!out) *count = k;
    else {
        if (*count < k) r = VK_INCOMPLETE;
        else *count = k;
        memcpy(out, all, sizeof *out * *count);
    }
    free(all);
    return r;
}

/* anonymous memory below 4 GiB, n a multiple of the page */
static void *map_low(size_t n)
{
    static uintptr_t next = 0x40000000;
    for (int pass = 0; pass < 2; pass++) {
        for (uintptr_t a = next; a + n <= 0xf0000000u; a += 1u << 20) {
            void *p = mmap((void *)a, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p == MAP_FAILED) {
                if (errno == ENOMEM) return NULL;
                continue;
            }
            if ((uintptr_t)p == a) {
                next = (a + n + 0xfffff) & ~(uintptr_t)0xfffff;
                return p;
            }
            munmap(p, n);
        }
        next = 0x10000000;
    }
    return NULL;
}

VkResult vk32_vkAllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *alloc,
                               VkDeviceMemory *out)
{
    pthread_mutex_lock(&mem_lock);
    struct dev *d = dev_of(dev);
    bool host = d && d->host_import && info->memoryTypeIndex < d->mem.memoryTypeCount &&
                (d->mem.memoryTypes[info->memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkDeviceSize align = d ? d->align : 4096;
    pthread_mutex_unlock(&mem_lock);
    if (!host) return vulkan_vkAllocateMemory(dev, info, alloc, out);
    size_t size = (size_t)((info->allocationSize + align - 1) / align * align);
    void *p = map_low(size);
    if (!p) {
        DBG("no room below 4 GiB for %zu bytes\n", size);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    /* the program's chain (converted, so ours to change) without what an
       import does not go with */
    VkBaseOutStructure *chain = (VkBaseOutStructure *)info->pNext, **link = &chain;
    while (*link) {
        VkStructureType t = (*link)->sType;
        if (t == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO || t == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO)
            *link = (*link)->pNext;
        else link = &(*link)->pNext;
    }
    VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, chain,
                                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, p};
    VkMemoryAllocateInfo ai = *info;
    ai.pNext = &imp;
    ai.allocationSize = size;
    VkResult r = vulkan_vkAllocateMemory(dev, &ai, alloc, out);
    if (r != VK_SUCCESS) {
        munmap(p, size);
        return r;
    }
    pthread_mutex_lock(&mem_lock);
    if (nlows == caplows) {
        int c = caplows ? caplows * 2 : 64;
        struct lowmem *l = realloc(lows, sizeof *l * (size_t)c);
        if (l) lows = l, caplows = c;
    }
    if (nlows < caplows) lows[nlows++] = (struct lowmem){*out, p, size};
    pthread_mutex_unlock(&mem_lock);
    return VK_SUCCESS;
}

void vk32_vkFreeMemory(VkDevice dev, VkDeviceMemory mem, const VkAllocationCallbacks *alloc)
{
    vulkan_vkFreeMemory(dev, mem, alloc);
    if (!mem) return;
    pthread_mutex_lock(&mem_lock);
    for (int i = 0; i < nlows; i++)
        if (lows[i].mem == mem) {
            munmap(lows[i].p, lows[i].size);
            lows[i] = lows[--nlows];
            break;
        }
    pthread_mutex_unlock(&mem_lock);
}

/* ---- debug callbacks: accepted, never called ---- */

static uint64_t next_cb = 1;

VkResult vk32_vkCreateDebugUtilsMessengerEXT(VkInstance inst, const VkDebugUtilsMessengerCreateInfoEXT *info,
                                             const VkAllocationCallbacks *alloc, VkDebugUtilsMessengerEXT *out)
{
    *out = (VkDebugUtilsMessengerEXT)(uintptr_t)__atomic_fetch_add(&next_cb, 1, __ATOMIC_RELAXED);
    DBG("a debug messenger (its callback is not called)\n");
    return VK_SUCCESS;
}

void vk32_vkDestroyDebugUtilsMessengerEXT(VkInstance inst, VkDebugUtilsMessengerEXT m, const VkAllocationCallbacks *alloc) {}

VkResult vk32_vkCreateDebugReportCallbackEXT(VkInstance inst, const VkDebugReportCallbackCreateInfoEXT *info,
                                             const VkAllocationCallbacks *alloc, VkDebugReportCallbackEXT *out)
{
    *out = (VkDebugReportCallbackEXT)(uintptr_t)__atomic_fetch_add(&next_cb, 1, __ATOMIC_RELAXED);
    return VK_SUCCESS;
}

void vk32_vkDestroyDebugReportCallbackEXT(VkInstance inst, VkDebugReportCallbackEXT c, const VkAllocationCallbacks *alloc) {}
