/*
 * vulkan.c: vulkan-1.dll for Windows programs, on the Linux Vulkan loader.
 *
 * Like Wine's winevulkan, a Windows program's Vulkan calls go to the
 * Linux side's own loader (libvulkan.so.1) and through it to whatever
 * driver Ditto has: Mesa's lavapipe today (the CPU draws), and the GPU
 * drivers later (NVIDIA's, RADV, NVK) with nothing here changed.  The
 * loader is a glibc library, so this works in winrun-linux, the build of
 * winrun against the Linux programs' C library (see the Makefile and
 * docs/graphics.md); the plain winrun hands such programs to it.
 *
 * Passing the calls on: on x86-64 the structures are the same on Windows
 * and on Linux, so tools/vkgen.c makes a WINAPI function for each command
 * (vkthunk.c) that calls the loader's with the same arguments; the C
 * compiler turns the ms_abi call into a System V one.  The loader's
 * function comes from vkGetInstanceProcAddr/vkGetDeviceProcAddr for the
 * object in the first argument, as a native program would get it, and is
 * kept in a table per instance and per device (vk_tab).  A dispatchable
 * handle (VkInstance, VkPhysicalDevice, VkDevice, VkQueue, VkCommandBuffer)
 * begins with the loader's dispatch table pointer, the same for every
 * object of one instance or one device, so that pointer finds the table.
 *
 * What is answered here instead:
 *
 *   - vkGetInstanceProcAddr and vkGetDeviceProcAddr hand out these WINAPI
 *     functions (never the loader's own, which use the other convention),
 *     and only for commands the loader has;
 *   - the extension lists: the Linux window extensions (Wayland, XCB,
 *     Xlib, displays) are hidden and VK_KHR_win32_surface shown, and so
 *     are the extensions this header does not know (their commands would
 *     have no call here) and those that pass Linux file descriptors;
 *   - allocators (VkAllocationCallbacks) are Windows functions: NULL is
 *     passed in their place; debug callbacks are called through a
 *     System V function that calls the program's;
 *   - queue submissions take a lock of the queue's, since this file
 *     submits on the program's queues too (below);
 *   - surfaces and swapchains (VK_KHR_surface, VK_KHR_win32_surface,
 *     VK_KHR_swapchain) are this file's own: winrun's windows are dwin
 *     windows, not Wayland or X ones, so a swapchain is a set of the
 *     driver's images, and presenting one copies it on the GPU into a
 *     buffer the CPU reads and then into the window's picture, which
 *     dwin shows.  The driver needs no window system at all, so the same
 *     path serves a GPU driver later (the copy becomes the GPU writing
 *     to system memory, as PRIME does between two GPUs).
 *
 * Acquiring an image waits for its last copy and signals the program's
 * semaphore or fence with an empty submission on the device's first
 * queue; presenting waits for the copy, so there is one image in flight
 * per present (FIFO, MAILBOX and IMMEDIATE all behave the same: no
 * vertical sync).
 *
 * SPDX-License-Identifier: MIT
 */
#define VK_NO_PROTOTYPES
#include "inc/vulkan/vulkan_core.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#ifdef __GLIBC__
#include <dlfcn.h>
#include <errno.h>
#include <sys/wait.h>
#endif

#include "w64.h"
#include "gui.h"
#include "vk.h"

extern WINAPI BOOL user32_GetClientRect(HANDLE, RECT *);
extern WINAPI BOOL user32_IsWindow(HANDLE);

static int verbose = -1;

static bool vk_verbose(void)
{
    if (verbose < 0) verbose = getenv("WINRUN_VULKAN_DEBUG") != NULL;
    return verbose;
}

#define DBG(...) do { if (vk_verbose()) fprintf(stderr, "winrun vulkan: " __VA_ARGS__); } while (0)

/* ---- the Linux loader ---- */

static PFN_vkGetInstanceProcAddr gipa;
static pthread_once_t load_once = PTHREAD_ONCE_INIT;

#if defined(__GLIBC__) && defined(__x86_64__)
/* AVX2's gathers, checked once before the driver is loaded.  QEMU before
 * 9.1 without KVM (TCG, with a CPU model that has AVX2, such as -cpu max)
 * reads the wrong register for a gather whose index is xmm4/ymm4 (the SIB
 * index field's 4 taken as "no index"; QEMU issue 2474).  Mesa's lavapipe
 * gathers vertex attributes that way, so Direct3D 9 through DXVK drew
 * every corner in the first one's colour (64-bit) or crashed (32-bit:
 * its buffers are below 4 GiB and the bad index ran off them).  A real
 * CPU is never wrong here; under such an emulator lavapipe is kept to
 * SSE4.1 (GALLIUM_OVERRIDE_CPU_CAPS, unless the user set it).  The probe
 * runs in a child, since a wrong index can fault. */
static bool has_avx2(void)
{
    uint32_t a = 1, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(c & (1u << 27)) || !(c & (1u << 28))) return false;      /* OSXSAVE, AVX */
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return false;                               /* the OS keeps YMM */
    a = 7, c = 0;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return b & (1u << 5);
}

static bool gather_right(void)
{
    static const int table[8] = {10, 11, 12, 13, 14, 15, 16, 17};
    static const int index[8] = {7, 6, 5, 4, 3, 2, 1, 0};
    int out[8];
    __asm__ volatile("vmovdqu %1, %%ymm4\n\t"
                     "vpcmpeqd %%ymm5, %%ymm5, %%ymm5\n\t"
                     "vpxor %%ymm6, %%ymm6, %%ymm6\n\t"
                     "vpgatherdd %%ymm5, (%2,%%ymm4,4), %%ymm6\n\t"
                     "vmovdqu %%ymm6, %0\n\t"
                     "vzeroupper"
                     : "=m"(out) : "m"(index), "r"(table) : "xmm4", "xmm5", "xmm6", "memory");
    for (int i = 0; i < 8; i++)
        if (out[i] != table[index[i]]) return false;
    return true;
}

static void check_gathers(void)
{
    if (getenv("GALLIUM_OVERRIDE_CPU_CAPS") || !has_avx2()) return;
    pid_t p = fork();
    if (p == 0) _exit(gather_right() ? 0 : 1);
    int st = 0;
    if (p < 0) return;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) return;
    setenv("GALLIUM_OVERRIDE_CPU_CAPS", "sse4.1", 0);
    fprintf(stderr, "winrun: this CPU's AVX2 gathers read the wrong index (an emulator: QEMU before 9.1 "
                    "without KVM); Mesa's lavapipe is kept to SSE4.1\n");
}
#endif

static void load(void)
{
#ifdef __GLIBC__
#ifdef __x86_64__
    check_gathers();
#endif
    const char *lib = getenv("WINRUN_VULKAN_LOADER");
    void *h = dlopen(lib && *lib ? lib : "libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (h) gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    if (!gipa) DBG("no Linux Vulkan loader: %s\n", dlerror());
#else
    DBG("this winrun has no Linux libraries (winrun-linux has)\n");
#endif
}

static bool loaded(void)
{
    pthread_once(&load_once, load);
    return gipa != NULL;
}

/* ---- tables of the loader's functions ---- */

struct vk_queue {
    VkQueue q;
    uint32_t family;
    pthread_mutex_t lock;
};

#define MAX_QUEUES 16

struct vk_tab {
    void *key;                          /* the loader's dispatch pointer of the object's handles */
    void *obj;                          /* the VkInstance or VkDevice */
    int kind;                           /* 1 instance, 2 device */
    struct vk_tab *inst;                /* a device's instance */
    VkPhysicalDevice phys;              /* a device's */
    PFN_vkGetDeviceProcAddr gdpa;       /* a device's instance's */
    VkPhysicalDeviceMemoryProperties mem;
    struct vk_queue queues[MAX_QUEUES];
    int nqueues;                        /* filled in order, read without the lock */
    pthread_mutex_t qlock;              /* adding queues */
    void *fn[VK_NCMDS];
};

#define MAX_TABS 64
static struct vk_tab *tabs[MAX_TABS];
static pthread_mutex_t tabs_lock = PTHREAD_MUTEX_INITIALIZER;

static struct vk_tab *tab_of(const void *h)
{
    if (!h) return NULL;
    void *key = *(void *const *)h;
    for (int i = 0; i < MAX_TABS; i++) {
        struct vk_tab *t = __atomic_load_n(&tabs[i], __ATOMIC_ACQUIRE);
        if (t && t->key == key) return t;
    }
    return NULL;
}

static struct vk_tab *tab_add(void *obj, int kind)
{
    struct vk_tab *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->key = *(void **)obj;
    t->obj = obj;
    t->kind = kind;
    pthread_mutex_init(&t->qlock, NULL);
    pthread_mutex_lock(&tabs_lock);
    int i = 0;
    while (i < MAX_TABS && tabs[i]) i++;
    if (i < MAX_TABS) __atomic_store_n(&tabs[i], t, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&tabs_lock);
    if (i == MAX_TABS) {
        free(t);
        return NULL;
    }
    return t;
}

static void tab_remove(void *obj)
{
    pthread_mutex_lock(&tabs_lock);
    for (int i = 0; i < MAX_TABS; i++)
        if (tabs[i] && tabs[i]->obj == obj) {
            /* the table itself stays: another thread may still be reading it */
            __atomic_store_n(&tabs[i], NULL, __ATOMIC_RELEASE);
            break;
        }
    pthread_mutex_unlock(&tabs_lock);
}

static _Noreturn void no_function(const char *what, int i)
{
    w64_die("Vulkan 함수 %s를 리눅스 쪽에서 찾지 못했습니다 (%s)", "the Linux Vulkan loader has no %s (%s)",
            vk_cmd_names[i], what);
}

static WINAPI VkResult not_loaded(void) { return VK_ERROR_INITIALIZATION_FAILED; }

void *vk_glob_fn(int i)
{
    if (!loaded()) return (void *)not_loaded;
    void *f = (void *)gipa(NULL, vk_cmd_names[i]);
    if (!f) no_function("global", i);
    return f;
}

void *vk_inst_fn(void *h, int i)
{
    struct vk_tab *t = tab_of(h);
    if (!t || t->kind != 1) no_function("instance", i);
    void *f = t->fn[i];
    if (!f) {
        f = (void *)gipa((VkInstance)t->obj, vk_cmd_names[i]);
        if (!f) no_function("instance", i);
        t->fn[i] = f;
    }
    return f;
}

void *vk_dev_fn(void *h, int i)
{
    struct vk_tab *t = tab_of(h);
    if (!t || t->kind != 2) no_function("device", i);
    void *f = t->fn[i];
    if (!f) {
        f = (void *)t->gdpa((VkDevice)t->obj, vk_cmd_names[i]);
        if (!f) no_function("device", i);
        t->fn[i] = f;
    }
    return f;
}

/* the loader's function for a device's command, by number, for this file */
#define DEV(t, name) ((PFN_##name)vk_dev_fn((t)->obj, VKI_##name))
#define INST(t, name) ((PFN_##name)vk_inst_fn((t)->obj, VKI_##name))

/* ---- extensions ---- */

static bool known_ext(const char *name)
{
    for (int i = 0; vk_known_exts[i]; i++)
        if (!strcmp(vk_known_exts[i], name)) return true;
    return false;
}

static bool in_list(const char *name, const char *const *list)
{
    for (int i = 0; list[i]; i++)
        if (!strcmp(list[i], name)) return true;
    return false;
}

/* Instance extensions answered here; passed to the loader they are not. */
static const char *const OUR_INST[] = {
    "VK_KHR_surface", "VK_KHR_win32_surface", "VK_KHR_get_surface_capabilities2", NULL,
};
static const uint32_t OUR_INST_VER[] = {25, 6, 1};
/* Instance extensions a Windows program has no use for (Linux windows and displays). */
static const char *const HIDE_INST[] = {
    "VK_KHR_wayland_surface", "VK_KHR_xcb_surface", "VK_KHR_xlib_surface", "VK_KHR_display",
    "VK_KHR_get_display_properties2", "VK_EXT_direct_mode_display", "VK_EXT_acquire_xlib_display",
    "VK_EXT_acquire_drm_display", "VK_EXT_display_surface_counter", "VK_EXT_headless_surface",
    "VK_LUNARG_direct_driver_loading", "VK_EXT_swapchain_colorspace", "VK_EXT_surface_maintenance1",
    "VK_KHR_surface_protected_capabilities", "VK_KHR_portability_enumeration", NULL,
};
/* Device extensions answered here (the swapchain) and those hidden: what
   rests on the Linux window system or passes file descriptors, and the
   swapchain's extras this swapchain does not have. */
static const char *const HIDE_DEV[] = {
    "VK_KHR_swapchain", "VK_KHR_swapchain_mutable_format", "VK_EXT_swapchain_maintenance1", "VK_KHR_present_id",
    "VK_KHR_present_wait", "VK_KHR_incremental_present", "VK_KHR_display_swapchain", "VK_EXT_display_control",
    "VK_EXT_hdr_metadata", "VK_GOOGLE_display_timing", "VK_KHR_shared_presentable_image",
    "VK_KHR_external_memory_fd", "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd",
    "VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier", "VK_EXT_physical_device_drm",
    "VK_EXT_device_memory_report", "VK_EXT_queue_family_foreign", "VK_KHR_portability_subset", NULL,
};

/* The two-call way of answering a list: count, then as many as fit. */
static VkResult give_props(const VkExtensionProperties *all, uint32_t n, uint32_t *count, VkExtensionProperties *out)
{
    if (!out) {
        *count = n;
        return VK_SUCCESS;
    }
    uint32_t k = *count < n ? *count : n;
    memcpy(out, all, k * sizeof *out);
    *count = k;
    return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}

/* The loader's list (into a new array), with hidden ones taken out. */
static VkExtensionProperties *ext_list(VkPhysicalDevice phys, const char *layer, uint32_t *n, VkResult *r,
                                       const char *const *hide, uint32_t room)
{
    uint32_t k = 0;
    PFN_vkEnumerateDeviceExtensionProperties dev = NULL;
    PFN_vkEnumerateInstanceExtensionProperties inst = NULL;
    if (phys) dev = (PFN_vkEnumerateDeviceExtensionProperties)vk_inst_fn(phys, VKI_vkEnumerateDeviceExtensionProperties);
    else inst = (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
    *r = dev ? dev(phys, layer, &k, NULL) : inst(layer, &k, NULL);
    if (*r < 0) return NULL;
    VkExtensionProperties *p = calloc(k + room + 1, sizeof *p);
    if (!p) {
        *r = VK_ERROR_OUT_OF_HOST_MEMORY;
        return NULL;
    }
    *r = dev ? dev(phys, layer, &k, p) : inst(layer, &k, p);
    if (*r < 0) {
        free(p);
        return NULL;
    }
    uint32_t m = 0;
    for (uint32_t i = 0; i < k; i++) {
        if (in_list(p[i].extensionName, hide) || !known_ext(p[i].extensionName)) {
            DBG("hiding %s\n", p[i].extensionName);
            continue;
        }
        p[m++] = p[i];
    }
    *n = m;
    return p;
}

WINAPI VkResult vulkan_vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                                               VkExtensionProperties *props)
{
    if (!loaded()) {
        *count = 0;
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    uint32_t n;
    VkResult r;
    VkExtensionProperties *p = ext_list(NULL, layer, &n, &r, HIDE_INST, 4);
    if (!p) return r;
    if (!layer)
        for (int i = 0; OUR_INST[i]; i++) {
            bool have = false;
            for (uint32_t k = 0; k < n; k++) have |= !strcmp(p[k].extensionName, OUR_INST[i]);
            if (have) continue;
            snprintf(p[n].extensionName, sizeof p[n].extensionName, "%s", OUR_INST[i]);
            p[n++].specVersion = OUR_INST_VER[i];
        }
    r = give_props(p, n, count, props);
    free(p);
    return r;
}

WINAPI VkResult vulkan_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice phys, const char *layer, uint32_t *count,
                                                             VkExtensionProperties *props)
{
    uint32_t n;
    VkResult r;
    VkExtensionProperties *p = ext_list(phys, layer, &n, &r, HIDE_DEV, 1);
    if (!p) return r;
    if (!layer) {
        snprintf(p[n].extensionName, sizeof p[n].extensionName, "%s", "VK_KHR_swapchain");
        p[n++].specVersion = 70;
    }
    r = give_props(p, n, count, props);
    free(p);
    return r;
}

/* A copy of a list of names without those in drop. */
static const char **names_without(const char *const *names, uint32_t n, const char *const *drop, uint32_t *out_n)
{
    const char **v = calloc(n + 1, sizeof *v);
    uint32_t k = 0;
    if (!v) return NULL;
    for (uint32_t i = 0; i < n; i++)
        if (!in_list(names[i], drop)) v[k++] = names[i];
        else DBG("not passing %s on\n", names[i]);
    *out_n = k;
    return v;
}

/* ---- debug callbacks: the program's, called the Windows way ---- */

struct dbg_cb {
    void *fn;                           /* the program's (WINAPI) */
    void *user;
};

static VkBool32 VKAPI_PTR utils_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT types,
                                   const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
    struct dbg_cb *c = user;
    return ((VkBool32 (WINAPI *)(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                 const VkDebugUtilsMessengerCallbackDataEXT *, void *))c->fn)(sev, types, data, c->user);
}

static VkBool32 VKAPI_PTR report_cb(VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT type, uint64_t obj,
                                    size_t loc, int32_t code, const char *layer, const char *msg, void *user)
{
    struct dbg_cb *c = user;
    return ((VkBool32 (WINAPI *)(VkDebugReportFlagsEXT, VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t,
                                 const char *, const char *, void *))c->fn)(flags, type, obj, loc, code, layer, msg,
                                                                            c->user);
}

WINAPI VkResult vulkan_vkCreateDebugUtilsMessengerEXT(VkInstance inst, const VkDebugUtilsMessengerCreateInfoEXT *info,
                                                       const VkAllocationCallbacks *alloc, VkDebugUtilsMessengerEXT *out)
{
    struct dbg_cb *c = malloc(sizeof *c);
    if (!c) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *c = (struct dbg_cb){(void *)info->pfnUserCallback, info->pUserData};
    VkDebugUtilsMessengerCreateInfoEXT ci = *info;
    ci.pfnUserCallback = utils_cb;
    ci.pUserData = c;
    return ((PFN_vkCreateDebugUtilsMessengerEXT)vk_inst_fn(inst, VKI_vkCreateDebugUtilsMessengerEXT))(inst, &ci, NULL, out);
}

WINAPI VkResult vulkan_vkCreateDebugReportCallbackEXT(VkInstance inst, const VkDebugReportCallbackCreateInfoEXT *info,
                                                       const VkAllocationCallbacks *alloc, VkDebugReportCallbackEXT *out)
{
    struct dbg_cb *c = malloc(sizeof *c);
    if (!c) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *c = (struct dbg_cb){(void *)info->pfnCallback, info->pUserData};
    VkDebugReportCallbackCreateInfoEXT ci = *info;
    ci.pfnCallback = report_cb;
    ci.pUserData = c;
    return ((PFN_vkCreateDebugReportCallbackEXT)vk_inst_fn(inst, VKI_vkCreateDebugReportCallbackEXT))(inst, &ci, NULL, out);
}

/* ---- instances ---- */

static const char *const DROP_INST[] = {
    "VK_KHR_surface", "VK_KHR_win32_surface", "VK_KHR_get_surface_capabilities2", "VK_EXT_swapchain_colorspace",
    "VK_EXT_surface_maintenance1", "VK_KHR_surface_protected_capabilities", NULL,
};

WINAPI VkResult vulkan_vkCreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc,
                                        VkInstance *out)
{
    if (!loaded()) return VK_ERROR_INITIALIZATION_FAILED;
    VkInstanceCreateInfo ci = *info;
    uint32_t n;
    const char **names = names_without(info->ppEnabledExtensionNames, info->enabledExtensionCount, DROP_INST, &n);
    if (!names) return VK_ERROR_OUT_OF_HOST_MEMORY;
    ci.ppEnabledExtensionNames = names;
    ci.enabledExtensionCount = n;
    /* Debug messengers in the chain call Windows functions: left out
       (the first may be skipped in the copy; one further on is unlinked
       for the call and put back). */
    VkBaseOutStructure *unlinked[8];
    VkBaseOutStructure *after[8];
    int nu = 0;
    while (ci.pNext && (((const VkBaseInStructure *)ci.pNext)->sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT ||
                        ((const VkBaseInStructure *)ci.pNext)->sType == VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT))
        ci.pNext = ((const VkBaseInStructure *)ci.pNext)->pNext;
    for (VkBaseOutStructure *p = (VkBaseOutStructure *)ci.pNext; p && p->pNext && nu < 8;) {
        VkStructureType t = p->pNext->sType;
        if (t == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT || t == VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT) {
            unlinked[nu] = p;
            after[nu++] = p->pNext;
            p->pNext = p->pNext->pNext;
        } else {
            p = p->pNext;
        }
    }
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkResult r = create(&ci, NULL, out);
    while (nu--) unlinked[nu]->pNext = after[nu];
    free(names);
    DBG("vkCreateInstance: %d\n", r);
    if (r != VK_SUCCESS) return r;
    if (!tab_add(*out, 1)) {
        ((PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance"))(*out, NULL);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

WINAPI void vulkan_vkDestroyInstance(VkInstance inst, const VkAllocationCallbacks *alloc)
{
    if (!inst) return;
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)vk_inst_fn(inst, VKI_vkDestroyInstance);
    tab_remove(inst);
    destroy(inst, NULL);
}

/* ---- devices and queues ---- */

static const char *const DROP_DEV[] = {
    "VK_KHR_swapchain", "VK_KHR_swapchain_mutable_format", "VK_EXT_swapchain_maintenance1", "VK_KHR_present_id",
    "VK_KHR_present_wait", "VK_KHR_incremental_present", "VK_KHR_display_swapchain", "VK_EXT_hdr_metadata", NULL,
};

static struct vk_tab *inst_of_phys(VkPhysicalDevice phys) { return tab_of(phys); }

WINAPI VkResult vulkan_vkCreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *info,
                                      const VkAllocationCallbacks *alloc, VkDevice *out)
{
    struct vk_tab *it = inst_of_phys(phys);
    if (!it) return VK_ERROR_INITIALIZATION_FAILED;
    VkDeviceCreateInfo ci = *info;
    uint32_t n;
    const char **names = names_without(info->ppEnabledExtensionNames, info->enabledExtensionCount, DROP_DEV, &n);
    if (!names) return VK_ERROR_OUT_OF_HOST_MEMORY;
    ci.ppEnabledExtensionNames = names;
    ci.enabledExtensionCount = n;
    VkResult r = INST(it, vkCreateDevice)(phys, &ci, NULL, out);
    free(names);
    DBG("vkCreateDevice: %d\n", r);
    if (r != VK_SUCCESS) return r;
    struct vk_tab *t = tab_add(*out, 2);
    if (!t) {
        ((PFN_vkDestroyDevice)gipa(it->obj, "vkDestroyDevice"))(*out, NULL);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    t->inst = it;
    t->phys = phys;
    t->gdpa = (PFN_vkGetDeviceProcAddr)gipa(it->obj, "vkGetDeviceProcAddr");
    INST(it, vkGetPhysicalDeviceMemoryProperties)(phys, &t->mem);
    return VK_SUCCESS;
}

WINAPI void vulkan_vkDestroyDevice(VkDevice dev, const VkAllocationCallbacks *alloc)
{
    if (!dev) return;
    struct vk_tab *t = tab_of(dev);
    PFN_vkDestroyDevice destroy = DEV(t, vkDestroyDevice);
    tab_remove(dev);
    destroy(dev, NULL);
}

static struct vk_queue *queue_of(struct vk_tab *t, VkQueue q)
{
    int n = __atomic_load_n(&t->nqueues, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (t->queues[i].q == q) return &t->queues[i];
    return NULL;
}

static void queue_seen(struct vk_tab *t, VkQueue q, uint32_t family)
{
    if (!q || queue_of(t, q)) return;
    pthread_mutex_lock(&t->qlock);
    if (!queue_of(t, q) && t->nqueues < MAX_QUEUES) {
        struct vk_queue *e = &t->queues[t->nqueues];
        e->q = q;
        e->family = family;
        pthread_mutex_init(&e->lock, NULL);
        __atomic_store_n(&t->nqueues, t->nqueues + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&t->qlock);
}

WINAPI void vulkan_vkGetDeviceQueue(VkDevice dev, uint32_t family, uint32_t index, VkQueue *q)
{
    struct vk_tab *t = tab_of(dev);
    DEV(t, vkGetDeviceQueue)(dev, family, index, q);
    queue_seen(t, *q, family);
}

WINAPI void vulkan_vkGetDeviceQueue2(VkDevice dev, const VkDeviceQueueInfo2 *info, VkQueue *q)
{
    struct vk_tab *t = tab_of(dev);
    DEV(t, vkGetDeviceQueue2)(dev, info, q);
    queue_seen(t, *q, info->queueFamilyIndex);
}

static void qlock(struct vk_tab *t, VkQueue q)
{
    struct vk_queue *e = queue_of(t, q);
    if (e) pthread_mutex_lock(&e->lock);
}

static void qunlock(struct vk_tab *t, VkQueue q)
{
    struct vk_queue *e = queue_of(t, q);
    if (e) pthread_mutex_unlock(&e->lock);
}

WINAPI VkResult vulkan_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f)
{
    struct vk_tab *t = tab_of(q);
    PFN_vkQueueSubmit fn = DEV(t, vkQueueSubmit);
    qlock(t, q);
    VkResult r = fn(q, n, s, f);
    qunlock(t, q);
    return r;
}

static VkResult submit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f, int which)
{
    struct vk_tab *t = tab_of(q);
    PFN_vkQueueSubmit2 fn = (PFN_vkQueueSubmit2)vk_dev_fn(q, which);
    qlock(t, q);
    VkResult r = fn(q, n, s, f);
    qunlock(t, q);
    return r;
}

WINAPI VkResult vulkan_vkQueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f)
{
    return submit2(q, n, s, f, VKI_vkQueueSubmit2);
}

WINAPI VkResult vulkan_vkQueueSubmit2KHR(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f)
{
    return submit2(q, n, s, f, VKI_vkQueueSubmit2KHR);
}

WINAPI VkResult vulkan_vkQueueBindSparse(VkQueue q, uint32_t n, const VkBindSparseInfo *b, VkFence f)
{
    struct vk_tab *t = tab_of(q);
    PFN_vkQueueBindSparse fn = DEV(t, vkQueueBindSparse);
    qlock(t, q);
    VkResult r = fn(q, n, b, f);
    qunlock(t, q);
    return r;
}

WINAPI VkResult vulkan_vkQueueWaitIdle(VkQueue q)
{
    struct vk_tab *t = tab_of(q);
    PFN_vkQueueWaitIdle fn = DEV(t, vkQueueWaitIdle);
    qlock(t, q);
    VkResult r = fn(q);
    qunlock(t, q);
    return r;
}

WINAPI VkResult vulkan_vkDeviceWaitIdle(VkDevice dev)
{
    struct vk_tab *t = tab_of(dev);
    PFN_vkDeviceWaitIdle fn = DEV(t, vkDeviceWaitIdle);
    int n = __atomic_load_n(&t->nqueues, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) pthread_mutex_lock(&t->queues[i].lock);
    VkResult r = fn(dev);
    for (int i = n - 1; i >= 0; i--) pthread_mutex_unlock(&t->queues[i].lock);
    return r;
}

/* ---- surfaces: a window ---- */

/* vulkan_win32.h's, without Windows' headers */
typedef struct {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    HANDLE hinstance;
    HANDLE hwnd;
} VkWin32SurfaceCreateInfoKHR;
#define VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR_ 1000009000

struct surface {
    HANDLE hwnd;
};

static struct surface *surf(VkSurfaceKHR s) { return (struct surface *)(uintptr_t)s; }

WINAPI VkResult vulkan_vkCreateWin32SurfaceKHR(VkInstance inst, const VkWin32SurfaceCreateInfoKHR *info,
                                               const VkAllocationCallbacks *alloc, VkSurfaceKHR *out)
{
    if (!info || !user32_IsWindow(info->hwnd)) return VK_ERROR_INITIALIZATION_FAILED;
    struct surface *s = calloc(1, sizeof *s);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->hwnd = info->hwnd;
    *out = (VkSurfaceKHR)(uintptr_t)s;
    DBG("surface for window %p\n", info->hwnd);
    return VK_SUCCESS;
}

WINAPI void vulkan_vkDestroySurfaceKHR(VkInstance inst, VkSurfaceKHR s, const VkAllocationCallbacks *alloc)
{
    free(surf(s));
}

WINAPI VkBool32 vulkan_vkGetPhysicalDeviceWin32PresentationSupportKHR(VkPhysicalDevice phys, uint32_t family)
{
    return VK_TRUE;
}

WINAPI VkResult vulkan_vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice phys, uint32_t family, VkSurfaceKHR s,
                                                            VkBool32 *ok)
{
    *ok = VK_TRUE;
    return VK_SUCCESS;
}

static VkExtent2D client_size(HANDLE hwnd)
{
    RECT r = {0, 0, 0, 0};
    user32_GetClientRect(hwnd, &r);
    VkExtent2D e = {(uint32_t)(r.right > r.left ? r.right - r.left : 0), (uint32_t)(r.bottom > r.top ? r.bottom - r.top : 0)};
    return e;
}

static void caps_of(struct surface *s, VkSurfaceCapabilitiesKHR *c)
{
    memset(c, 0, sizeof *c);
    c->minImageCount = 2;
    c->maxImageCount = 8;
    c->currentExtent = client_size(s->hwnd);
    c->minImageExtent = (VkExtent2D){1, 1};
    c->maxImageExtent = (VkExtent2D){16384, 16384};
    c->maxImageArrayLayers = 1;
    c->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
}

WINAPI VkResult vulkan_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice phys, VkSurfaceKHR s,
                                                                 VkSurfaceCapabilitiesKHR *c)
{
    if (!user32_IsWindow(surf(s)->hwnd)) return VK_ERROR_SURFACE_LOST_KHR;
    caps_of(surf(s), c);
    return VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice phys,
                                                                  const VkPhysicalDeviceSurfaceInfo2KHR *info,
                                                                  VkSurfaceCapabilities2KHR *c)
{
    if (!user32_IsWindow(surf(info->surface)->hwnd)) return VK_ERROR_SURFACE_LOST_KHR;
    caps_of(surf(info->surface), &c->surfaceCapabilities);
    for (VkBaseOutStructure *p = (VkBaseOutStructure *)c->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR)
            ((VkSurfaceProtectedCapabilitiesKHR *)p)->supportsProtected = VK_FALSE;
    return VK_SUCCESS;
}

/* The window takes 0xAARRGGBB pixels: BGRA in memory; RGBA is turned round on the way. */
static const VkFormat FORMATS[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM,
                                   VK_FORMAT_R8G8B8A8_SRGB};
#define NFORMATS 4

WINAPI VkResult vulkan_vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice phys, VkSurfaceKHR s, uint32_t *count,
                                                            VkSurfaceFormatKHR *out)
{
    if (!out) {
        *count = NFORMATS;
        return VK_SUCCESS;
    }
    uint32_t k = *count < NFORMATS ? *count : NFORMATS;
    for (uint32_t i = 0; i < k; i++) out[i] = (VkSurfaceFormatKHR){FORMATS[i], VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    *count = k;
    return k < NFORMATS ? VK_INCOMPLETE : VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice phys, const VkPhysicalDeviceSurfaceInfo2KHR *info,
                                                             uint32_t *count, VkSurfaceFormat2KHR *out)
{
    if (!out) {
        *count = NFORMATS;
        return VK_SUCCESS;
    }
    uint32_t k = *count < NFORMATS ? *count : NFORMATS;
    for (uint32_t i = 0; i < k; i++) out[i].surfaceFormat = (VkSurfaceFormatKHR){FORMATS[i], VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    *count = k;
    return k < NFORMATS ? VK_INCOMPLETE : VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice phys, VkSurfaceKHR s, uint32_t *count,
                                                                 VkPresentModeKHR *out)
{
    static const VkPresentModeKHR modes[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR,
                                             VK_PRESENT_MODE_IMMEDIATE_KHR};
    if (!out) {
        *count = 3;
        return VK_SUCCESS;
    }
    uint32_t k = *count < 3 ? *count : 3;
    memcpy(out, modes, k * sizeof *out);
    *count = k;
    return k < 3 ? VK_INCOMPLETE : VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetPhysicalDevicePresentRectanglesKHR(VkPhysicalDevice phys, VkSurfaceKHR s, uint32_t *count,
                                                               VkRect2D *out)
{
    if (!out) {
        *count = 1;
        return VK_SUCCESS;
    }
    if (*count < 1) return VK_INCOMPLETE;
    out[0] = (VkRect2D){{0, 0}, client_size(surf(s)->hwnd)};
    *count = 1;
    return VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetDeviceGroupPresentCapabilitiesKHR(VkDevice dev, VkDeviceGroupPresentCapabilitiesKHR *c)
{
    memset(c->presentMask, 0, sizeof c->presentMask);
    c->presentMask[0] = 1;
    c->modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetDeviceGroupSurfacePresentModesKHR(VkDevice dev, VkSurfaceKHR s,
                                                              VkDeviceGroupPresentModeFlagsKHR *modes)
{
    *modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

/* ---- swapchains ---- */

#define MAX_IMAGES 8

struct image {
    VkImage img;
    VkDeviceMemory mem;
    VkBuffer buf;                       /* the copy the CPU reads */
    VkDeviceMemory bmem;
    void *map;
    VkCommandBuffer cb;                 /* image -> buf, recorded once */
    VkFence fence;                      /* its copy is done */
    bool acquired;
};

struct swapchain {
    struct vk_tab *t;
    VkDevice dev;
    struct surface *s;
    HANDLE hwnd;
    VkExtent2D ext;
    VkFormat format;
    bool swap_rb;                       /* RGBA: red and blue change places for the window */
    uint32_t n, next;
    VkCommandPool pool;
    uint32_t family;
    struct image im[MAX_IMAGES];
    pthread_mutex_t lock;
};

static struct swapchain *chain(VkSwapchainKHR s) { return (struct swapchain *)(uintptr_t)s; }

static int mem_type(struct vk_tab *t, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags nice)
{
    int best = -1;
    for (uint32_t i = 0; i < t->mem.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = t->mem.memoryTypes[i].propertyFlags;
        if (!(bits & (1u << i)) || (f & want) != want) continue;
        if ((f & nice) == nice) return (int)i;
        if (best < 0) best = (int)i;
    }
    return best;
}

/* the family of the device's first queue, which the swapchain's own work goes to */
static uint32_t first_family(struct vk_tab *t) { return t->nqueues ? t->queues[0].family : 0; }

static void free_chain(struct swapchain *c)
{
    struct vk_tab *t = c->t;
    VkDevice d = c->dev;
    if (DEV(t, vkWaitForFences) && c->n) {
        VkFence f[MAX_IMAGES];
        uint32_t k = 0;
        for (uint32_t i = 0; i < c->n; i++)
            if (c->im[i].fence) f[k++] = c->im[i].fence;
        if (k) DEV(t, vkWaitForFences)(d, k, f, VK_TRUE, UINT64_MAX);
    }
    for (uint32_t i = 0; i < c->n; i++) {
        struct image *m = &c->im[i];
        if (m->fence) DEV(t, vkDestroyFence)(d, m->fence, NULL);
        if (m->map) DEV(t, vkUnmapMemory)(d, m->bmem);
        if (m->buf) DEV(t, vkDestroyBuffer)(d, m->buf, NULL);
        if (m->bmem) DEV(t, vkFreeMemory)(d, m->bmem, NULL);
        if (m->img) DEV(t, vkDestroyImage)(d, m->img, NULL);
        if (m->mem) DEV(t, vkFreeMemory)(d, m->mem, NULL);
    }
    if (c->pool) DEV(t, vkDestroyCommandPool)(d, c->pool, NULL);
    free(c);
}

static VkResult make_image(struct swapchain *c, struct image *m, const VkSwapchainCreateInfoKHR *info)
{
    struct vk_tab *t = c->t;
    VkDevice d = c->dev;
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = info->imageFormat,
        .extent = {info->imageExtent.width, info->imageExtent.height, 1},
        .mipLevels = 1,
        .arrayLayers = info->imageArrayLayers ? info->imageArrayLayers : 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = info->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (info->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) ii.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    VkResult r = DEV(t, vkCreateImage)(d, &ii, NULL, &m->img);
    if (r) return r;
    VkMemoryRequirements req;
    DEV(t, vkGetImageMemoryRequirements)(d, m->img, &req);
    int ty = mem_type(t, req.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ty < 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = m->img};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ded, .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)ty};
    if ((r = DEV(t, vkAllocateMemory)(d, &ai, NULL, &m->mem))) return r;
    if ((r = DEV(t, vkBindImageMemory)(d, m->img, m->mem, 0))) return r;

    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = (VkDeviceSize)c->ext.width * c->ext.height * 4,
                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if ((r = DEV(t, vkCreateBuffer)(d, &bi, NULL, &m->buf))) return r;
    DEV(t, vkGetBufferMemoryRequirements)(d, m->buf, &req);
    ty = mem_type(t, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (ty < 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    ai = (VkMemoryAllocateInfo){.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                .memoryTypeIndex = (uint32_t)ty};
    if ((r = DEV(t, vkAllocateMemory)(d, &ai, NULL, &m->bmem))) return r;
    if ((r = DEV(t, vkBindBufferMemory)(d, m->buf, m->bmem, 0))) return r;
    if ((r = DEV(t, vkMapMemory)(d, m->bmem, 0, VK_WHOLE_SIZE, 0, &m->map))) return r;

    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    if ((r = DEV(t, vkCreateFence)(d, &fi, NULL, &m->fence))) return r;

    VkCommandBufferAllocateInfo ca = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = c->pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if ((r = DEV(t, vkAllocateCommandBuffers)(d, &ca, &m->cb))) return r;
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if ((r = DEV(t, vkBeginCommandBuffer)(m->cb, &begin))) return r;
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier to = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = m->img,
        .subresourceRange = all,
    };
    DEV(t, vkCmdPipelineBarrier)(m->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL,
                                 0, NULL, 1, &to);
    VkBufferImageCopy copy = {
        .bufferRowLength = c->ext.width,
        .bufferImageHeight = c->ext.height,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {c->ext.width, c->ext.height, 1},
    };
    DEV(t, vkCmdCopyImageToBuffer)(m->cb, m->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m->buf, 1, &copy);
    VkImageMemoryBarrier back = to;
    back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    back.dstAccessMask = 0;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkBufferMemoryBarrier host = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = m->buf,
        .size = VK_WHOLE_SIZE,
    };
    DEV(t, vkCmdPipelineBarrier)(m->cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &host,
                                 1, &back);
    return DEV(t, vkEndCommandBuffer)(m->cb);
}

WINAPI VkResult vulkan_vkCreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR *info,
                                            const VkAllocationCallbacks *alloc, VkSwapchainKHR *out)
{
    struct vk_tab *t = tab_of(dev);
    struct surface *s = surf(info->surface);
    if (!t || !s) return VK_ERROR_INITIALIZATION_FAILED;
    if (!user32_IsWindow(s->hwnd)) return VK_ERROR_SURFACE_LOST_KHR;
    int fi = -1;
    for (int i = 0; i < NFORMATS; i++)
        if (FORMATS[i] == info->imageFormat) fi = i;
    if (fi < 0 || !info->imageExtent.width || !info->imageExtent.height) return VK_ERROR_INITIALIZATION_FAILED;
    struct swapchain *c = calloc(1, sizeof *c);
    if (!c) return VK_ERROR_OUT_OF_HOST_MEMORY;
    c->t = t;
    c->dev = dev;
    c->s = s;
    c->hwnd = s->hwnd;
    c->ext = info->imageExtent;
    c->format = info->imageFormat;
    c->swap_rb = fi >= 2;
    c->n = info->minImageCount < 2 ? 2 : info->minImageCount > MAX_IMAGES ? MAX_IMAGES : info->minImageCount;
    c->family = first_family(t);
    pthread_mutex_init(&c->lock, NULL);
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = c->family};
    VkResult r = DEV(t, vkCreateCommandPool)(dev, &pi, NULL, &c->pool);
    uint32_t made = 0;
    for (; !r && made < c->n; made++) r = make_image(c, &c->im[made], info);
    if (r) {
        c->n = made;
        free_chain(c);
        DBG("swapchain: %d\n", r);
        return r;
    }
    DBG("swapchain %ux%u, %u images, format %d, window %p\n", c->ext.width, c->ext.height, c->n, c->format, c->hwnd);
    *out = (VkSwapchainKHR)(uintptr_t)c;
    return VK_SUCCESS;
}

WINAPI void vulkan_vkDestroySwapchainKHR(VkDevice dev, VkSwapchainKHR s, const VkAllocationCallbacks *alloc)
{
    if (s) free_chain(chain(s));
}

WINAPI VkResult vulkan_vkGetSwapchainImagesKHR(VkDevice dev, VkSwapchainKHR s, uint32_t *count, VkImage *out)
{
    struct swapchain *c = chain(s);
    if (!out) {
        *count = c->n;
        return VK_SUCCESS;
    }
    uint32_t k = *count < c->n ? *count : c->n;
    for (uint32_t i = 0; i < k; i++) out[i] = c->im[i].img;
    *count = k;
    return k < c->n ? VK_INCOMPLETE : VK_SUCCESS;
}

WINAPI VkResult vulkan_vkGetSwapchainStatusKHR(VkDevice dev, VkSwapchainKHR s)
{
    struct swapchain *c = chain(s);
    if (!user32_IsWindow(c->hwnd)) return VK_ERROR_SURFACE_LOST_KHR;
    VkExtent2D e = client_size(c->hwnd);
    return e.width == c->ext.width && e.height == c->ext.height ? VK_SUCCESS : VK_SUBOPTIMAL_KHR;
}

/* An empty submission that signals what the program waits on. */
static VkResult signal_now(struct vk_tab *t, VkSemaphore sem, VkFence fence)
{
    if (!sem && !fence) return VK_SUCCESS;
    int n = __atomic_load_n(&t->nqueues, __ATOMIC_ACQUIRE);
    if (!n) {
        /* no queue asked for yet: take the first one's */
        VkQueue q;
        vulkan_vkGetDeviceQueue(t->obj, 0, 0, &q);
    }
    struct vk_queue *e = &t->queues[0];
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .signalSemaphoreCount = sem ? 1 : 0,
                       .pSignalSemaphores = &sem};
    PFN_vkQueueSubmit submit = DEV(t, vkQueueSubmit);
    pthread_mutex_lock(&e->lock);
    VkResult r = submit(e->q, 1, &si, fence);
    pthread_mutex_unlock(&e->lock);
    return r;
}

static VkResult acquire(VkDevice dev, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t *index)
{
    struct swapchain *c = chain(s);
    struct vk_tab *t = c->t;
    if (!user32_IsWindow(c->hwnd)) return VK_ERROR_SURFACE_LOST_KHR;
    pthread_mutex_lock(&c->lock);
    uint32_t i = c->next, tries = 0;
    while (c->im[i].acquired && tries++ < c->n) i = (i + 1) % c->n;
    if (c->im[i].acquired) {
        pthread_mutex_unlock(&c->lock);
        return timeout ? VK_TIMEOUT : VK_NOT_READY;
    }
    c->im[i].acquired = true;
    c->next = (i + 1) % c->n;
    pthread_mutex_unlock(&c->lock);
    /* its last copy to the window is done before it is drawn on again */
    VkResult r = DEV(t, vkWaitForFences)(dev, 1, &c->im[i].fence, VK_TRUE, UINT64_MAX);
    if (r == VK_SUCCESS) r = signal_now(t, sem, fence);
    if (r != VK_SUCCESS) {
        c->im[i].acquired = false;
        return r;
    }
    *index = i;
    VkExtent2D e = client_size(c->hwnd);
    return e.width == c->ext.width && e.height == c->ext.height ? VK_SUCCESS : VK_SUBOPTIMAL_KHR;
}

WINAPI VkResult vulkan_vkAcquireNextImageKHR(VkDevice dev, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem,
                                             VkFence fence, uint32_t *index)
{
    return acquire(dev, s, timeout, sem, fence, index);
}

WINAPI VkResult vulkan_vkAcquireNextImage2KHR(VkDevice dev, const VkAcquireNextImageInfoKHR *info, uint32_t *index)
{
    return acquire(dev, info->swapchain, info->timeout, info->semaphore, info->fence, index);
}

/* The copied picture into the window: the part that fits its client area. */
static void to_window(struct swapchain *c, struct image *m)
{
    gsurf g;
    int ox, oy;
    RECT clip;
    gui_lock();
    if (gui_window_target(c->hwnd, 0, &g, &ox, &oy, &clip)) {
        int x0 = clip.left > ox ? clip.left : ox, y0 = clip.top > oy ? clip.top : oy;
        int x1 = ox + (int)c->ext.width, y1 = oy + (int)c->ext.height;
        if (x1 > clip.right) x1 = clip.right;
        if (y1 > clip.bottom) y1 = clip.bottom;
        const uint32_t *src = m->map;
        for (int y = y0; y < y1; y++) {
            const uint32_t *s = src + (size_t)(y - oy) * c->ext.width + (x0 - ox);
            uint32_t *d = gs_row(&g, y) + x0;
            if (!c->swap_rb) {
                memcpy(d, s, (size_t)(x1 - x0) * 4);
            } else {
                for (int x = 0; x < x1 - x0; x++) {
                    uint32_t p = s[x];
                    d[x] = (p & 0xff00ff00) | (p & 0xff) << 16 | (p >> 16 & 0xff);
                }
            }
        }
        if (x1 > x0 && y1 > y0) gui_damage(c->hwnd, (RECT){x0, y0, x1, y1});
    }
    gui_unlock();
    gui_flush();
}

WINAPI VkResult vulkan_vkQueuePresentKHR(VkQueue q, const VkPresentInfoKHR *info)
{
    struct vk_tab *t = tab_of(q);
    VkResult all = VK_SUCCESS;
    VkPipelineStageFlags stages[16];
    for (int i = 0; i < 16; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    PFN_vkQueueSubmit submit = DEV(t, vkQueueSubmit);
    for (uint32_t k = 0; k < info->swapchainCount; k++) {
        struct swapchain *c = chain(info->pSwapchains[k]);
        uint32_t i = info->pImageIndices[k];
        VkResult r = VK_SUCCESS;
        if (i >= c->n || !c->im[i].acquired) r = VK_ERROR_OUT_OF_DATE_KHR;
        struct image *m = &c->im[i];
        if (r == VK_SUCCESS) r = DEV(t, vkResetFences)(c->dev, 1, &m->fence);
        if (r == VK_SUCCESS) {
            /* the program's semaphores are waited on by the first copy */
            uint32_t nw = k ? 0 : info->waitSemaphoreCount;
            VkSemaphore *waits = (VkSemaphore *)info->pWaitSemaphores;
            VkPipelineStageFlags *st = stages;
            VkPipelineStageFlags *more = NULL;
            if (nw > 16) {
                more = malloc(nw * sizeof *more);
                if (!more) nw = 16;
                else for (uint32_t w = 0; w < nw; w++) more[w] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                if (more) st = more;
            }
            VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = nw, .pWaitSemaphores = waits,
                               .pWaitDstStageMask = st, .commandBufferCount = 1, .pCommandBuffers = &m->cb};
            qlock(t, q);
            r = submit(q, 1, &si, m->fence);
            qunlock(t, q);
            free(more);
        }
        if (r == VK_SUCCESS) r = DEV(t, vkWaitForFences)(c->dev, 1, &m->fence, VK_TRUE, UINT64_MAX);
        if (r == VK_SUCCESS) {
            if (!user32_IsWindow(c->hwnd)) r = VK_ERROR_SURFACE_LOST_KHR;
            else {
                to_window(c, m);
                VkExtent2D e = client_size(c->hwnd);
                if (e.width != c->ext.width || e.height != c->ext.height) r = VK_SUBOPTIMAL_KHR;
            }
        }
        if (i < c->n) c->im[i].acquired = false;
        if (info->pResults) info->pResults[k] = r;
        if (r < 0 || (all == VK_SUCCESS && r != VK_SUCCESS)) all = r;
    }
    return all;
}

/* ---- the GetProcAddr pair ---- */

/* the swapchain's and surface's, answered here whatever the loader has */
static bool ours(const char *name)
{
    static const char *const N[] = {
        "vkCreateWin32SurfaceKHR", "vkGetPhysicalDeviceWin32PresentationSupportKHR", "vkDestroySurfaceKHR",
        "vkGetPhysicalDeviceSurfaceSupportKHR", "vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
        "vkGetPhysicalDeviceSurfaceFormatsKHR", "vkGetPhysicalDeviceSurfacePresentModesKHR",
        "vkGetPhysicalDeviceSurfaceCapabilities2KHR", "vkGetPhysicalDeviceSurfaceFormats2KHR",
        "vkGetPhysicalDevicePresentRectanglesKHR", "vkCreateSwapchainKHR", "vkDestroySwapchainKHR",
        "vkGetSwapchainImagesKHR", "vkAcquireNextImageKHR", "vkAcquireNextImage2KHR", "vkQueuePresentKHR",
        "vkGetDeviceGroupPresentCapabilitiesKHR", "vkGetDeviceGroupSurfacePresentModesKHR", "vkGetSwapchainStatusKHR",
        "vkGetInstanceProcAddr", "vkGetDeviceProcAddr", NULL,
    };
    return in_list(name, N);
}

WINAPI PFN_vkVoidFunction vulkan_vkGetInstanceProcAddr(VkInstance inst, const char *name)
{
    if (!name || !loaded()) return NULL;
    void *f = w64_lookup("vulkan-1", name);
    if (!f) return NULL;
    if (ours(name)) return (PFN_vkVoidFunction)f;
    struct vk_tab *t = inst ? tab_of(inst) : NULL;
    void *real = (void *)gipa(t ? (VkInstance)t->obj : NULL, name);
    if (!real && inst) real = (void *)gipa(NULL, name);
    return real ? (PFN_vkVoidFunction)f : NULL;
}

WINAPI PFN_vkVoidFunction vulkan_vkGetDeviceProcAddr(VkDevice dev, const char *name)
{
    struct vk_tab *t = tab_of(dev);
    if (!name || !t) return NULL;
    void *f = w64_lookup("vulkan-1", name);
    if (!f) return NULL;
    if (ours(name)) return (PFN_vkVoidFunction)f;
    return t->gdpa(dev, name) ? (PFN_vkVoidFunction)f : NULL;
}

/* ---- the plain winrun hands such programs to winrun-linux ---- */

#ifndef __GLIBC__
/* The DLLs that draw with Vulkan: Ditto's vulkan-1 and the Direct3D ones
   DXVK makes on top of it (a program brings those in its folder). */
static const char *const NEEDS_LINUX[] = {
    "vulkan-1", "d3d11", "dxgi", "d3d10core", "d3d10", "d3d10_1", "d3d9", "d3d8", "d3d12", NULL,
};
#endif

void w64_linux_switch(const char *key)
{
#ifndef __GLIBC__
    static int tried;
    if (tried || !in_list(key, NEEDS_LINUX)) return;
    tried = 1;
    const char *want = getenv("WINRUN_LINUX");
    if (want && !strcmp(want, "0")) return;
    /* Linux's dynamic loader: there when Ditto runs from a disk with the Linux programs */
    if (access("/lib64/ld-linux-x86-64.so.2", X_OK)) return;
    char self[4096], path[4200];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    const char *cands[3] = {want && *want ? want : NULL, "/lib/ditto/winrun-linux", NULL};
    if (n > 0) {
        self[n] = 0;
        char *s = strrchr(self, '/');
        if (s) {
            *s = 0;
            snprintf(path, sizeof path, "%s/winrun-linux", self);
            cands[2] = path;
        }
    }
    const char *exe = NULL;
    for (int i = 0; i < 3 && !exe; i++)
        if (cands[i] && !access(cands[i], X_OK)) exe = cands[i];
    if (!exe) return;
    /* the same arguments, from the kernel's copy */
    FILE *f = fopen("/proc/self/cmdline", "r");
    if (!f) return;
    static char buf[65536];
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (!len || len >= sizeof buf - 1) return;
    buf[len] = 0;
    char *argv[512];
    int argc = 0;
    for (size_t i = 0; i < len && argc < 511; i += strlen(buf + i) + 1) argv[argc++] = buf + i;
    argv[argc] = NULL;
    argv[0] = (char *)exe;
    if (vk_verbose()) fprintf(stderr, "winrun vulkan: %s needs the Linux libraries: %s\n", key, exe);
    execv(exe, argv);
#else
    (void)key;
#endif
}

#ifndef __GLIBC__
/* Whether the program's file names vulkan-1.dll (in ASCII or UTF-16): a
   program that loads it itself (LoadLibrary, as volk does) has its name. */
static bool names_vulkan(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return false;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) {
        close(fd);
        return false;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return false;
    static const char *const forms[] = {"vulkan-1", "VULKAN-1", "Vulkan-1"};
    static const char wide[] = "v\0u\0l\0k\0a\0n\0-\0" "1\0";
    bool found = memmem(p, (size_t)st.st_size, wide, sizeof wide - 1) != NULL;
    for (int i = 0; i < 3 && !found; i++) found = memmem(p, (size_t)st.st_size, forms[i], 8) != NULL;
    munmap(p, (size_t)st.st_size);
    return found;
}
#endif

void w64_linux_switch_dir(const char *path)
{
#ifndef __GLIBC__
    const char *slash = strrchr(path, '/');
    int dir = slash ? (int)(slash - path) : 1;
    for (int i = 0; NEEDS_LINUX[i]; i++) {
        char f[4200];
        snprintf(f, sizeof f, "%.*s/%s.dll", dir, slash ? path : ".", NEEDS_LINUX[i]);
        if (!access(f, R_OK)) {
            w64_linux_switch(NEEDS_LINUX[i]);
            return;
        }
    }
    /* nothing beside it, but it may load vulkan-1.dll later */
    if (!access("/lib64/ld-linux-x86-64.so.2", X_OK) && names_vulkan(path)) w64_linux_switch("vulkan-1");
#else
    (void)path;
#endif
}
