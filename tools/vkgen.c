/*
 * vkgen: the calls that carry each Vulkan command from a Windows program
 * to the Linux Vulkan loader, for winrun's vulkan-1.dll (user/w64/vulkan.c).
 *
 *   vkgen vulkan_core.h OUTDIR       writes OUTDIR/vkthunk.c and OUTDIR/vkcmds.h
 *
 * Reads the Khronos header (user/w64/inc/vulkan/vulkan_core.h): every
 * command's PFN_vk... typedef, which is one line with the whole parameter
 * list, and which extension (or core version) each belongs to.  On x86-64
 * the Windows and the Linux structures are laid out alike, so a command
 * passes as it is; only the calling convention differs (ms_abi against
 * System V), and the C compiler converts it when a function declared
 * WINAPI calls one that is not.  So each command becomes
 *
 *   WINAPI uint64_t vulkan_vkCmdDraw(uint64_t a0, uint64_t a1, ...)
 *   {
 *       return ((uint64_t (*)(uint64_t, uint64_t, ...))vk_dev_fn((void *)a0, VKI_vkCmdDraw))(a0, a1, ...);
 *   }
 *
 * with float parameters as float (they travel in xmm registers at other
 * places in the two conventions) and every other one as a 64-bit integer
 * (32-bit values, handles and pointers all fit, and a callee reads only
 * the part it declared).  No command takes a structure by value; one that
 * did would be refused here.  The function to call is found by the first
 * parameter's kind (vk_inst_fn for an instance or physical device,
 * vk_dev_fn for a device, queue or command buffer, vk_glob_fn for none),
 * from the loader's vkGetInstanceProcAddr/vkGetDeviceProcAddr for that
 * object, as a native program would get it.  An allocator
 * (const VkAllocationCallbacks *pAllocator) holds Windows functions the
 * Linux side cannot call, so NULL goes in its place.
 *
 * The commands winrun answers itself (surfaces and swapchains, instance
 * and device creation, queue submission, the extension lists, the
 * GetProcAddr pair, debug callbacks) are only numbered here; vulkan.c
 * defines them.
 *
 * vkcmds.h numbers the commands (VKI_name) and lists the extensions the
 * header knows (vk_known_exts), so that vulkan.c can hide those it does
 * not: their commands would have no call here.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* answered by user/w64/vulkan.c */
static const char *const SPECIAL[] = {
    "vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkCreateInstance", "vkDestroyInstance",
    "vkEnumerateInstanceExtensionProperties", "vkEnumerateDeviceExtensionProperties", "vkCreateDevice",
    "vkDestroyDevice", "vkGetDeviceQueue", "vkGetDeviceQueue2", "vkQueueSubmit", "vkQueueSubmit2",
    "vkQueueSubmit2KHR", "vkQueueWaitIdle", "vkQueueBindSparse", "vkDeviceWaitIdle", "vkDestroySurfaceKHR",
    "vkGetPhysicalDeviceSurfaceSupportKHR", "vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
    "vkGetPhysicalDeviceSurfaceFormatsKHR", "vkGetPhysicalDeviceSurfacePresentModesKHR",
    "vkGetPhysicalDeviceSurfaceCapabilities2KHR", "vkGetPhysicalDeviceSurfaceFormats2KHR",
    "vkGetPhysicalDevicePresentRectanglesKHR", "vkCreateSwapchainKHR", "vkDestroySwapchainKHR",
    "vkGetSwapchainImagesKHR", "vkAcquireNextImageKHR", "vkAcquireNextImage2KHR", "vkQueuePresentKHR",
    "vkGetDeviceGroupPresentCapabilitiesKHR", "vkGetDeviceGroupSurfacePresentModesKHR", "vkGetSwapchainStatusKHR",
    "vkCreateDebugUtilsMessengerEXT", "vkCreateDebugReportCallbackEXT", NULL,
};

static bool special(const char *name)
{
    for (int i = 0; SPECIAL[i]; i++)
        if (!strcmp(SPECIAL[i], name)) return true;
    return false;
}

struct param {
    char cls;                   /* 'i' integer or pointer, 'f' float, 'a' the allocator (NULL passed) */
};

struct cmd {
    char *name;
    int kind;                   /* 0 global, 1 instance, 2 device */
    int n;
    struct param p[24];
};

static struct cmd cmds[1024];
static int ncmds;
static char *exts[1024];
static int nexts;
static char *structs[4096];
static int nstructs;

static bool is_struct(const char *t)
{
    for (int i = 0; i < nstructs; i++)
        if (!strcmp(structs[i], t)) return true;
    return false;
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* One parameter: "const VkAllocationCallbacks* pAllocator", "float lineWidth", "const float blendConstants[4]" */
static struct param classify(const char *cmd, char *p, int i, int *kind)
{
    struct param r = {'i'};
    bool ptr = strchr(p, '*') || strchr(p, '[');
    /* the type: the words before the name */
    char *words[8];
    int nw = 0;
    for (char *t = strtok(p, " \t*"); t && nw < 8; t = strtok(NULL, " \t*")) words[nw++] = t;
    if (nw < 2) die("%s: parameter %d: cannot read its type", cmd, i);
    const char *type = NULL;
    for (int k = 0; k < nw - 1; k++)
        if (strcmp(words[k], "const") && strcmp(words[k], "struct")) type = words[k];
    if (!type) die("%s: parameter %d: no type", cmd, i);
    if (i == 0) {
        if (!strcmp(type, "VkInstance") || !strcmp(type, "VkPhysicalDevice")) *kind = 1;
        else if (!strcmp(type, "VkDevice") || !strcmp(type, "VkQueue") || !strcmp(type, "VkCommandBuffer")) *kind = 2;
        else *kind = 0;
    }
    if (ptr) {
        if (!strcmp(type, "VkAllocationCallbacks")) r.cls = 'a';
        return r;
    }
    if (!strcmp(type, "float")) r.cls = 'f';
    else if (!strcmp(type, "double")) die("%s: a double parameter", cmd);
    else if (is_struct(type)) die("%s: parameter %d is a %s by value", cmd, i, type);
    return r;
}

int main(int argc, char **argv)
{
    tool_name = "vkgen";
    if (argc != 3) die("usage: vkgen vulkan_core.h OUTDIR");
    char *text = (char *)read_file(argv[1], NULL);
    /* structures and unions first: none may be passed by value */
    for (char *l = text; l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        char name[256];
        if ((sscanf(l, "typedef struct %255[A-Za-z0-9_] {", name) == 1 || sscanf(l, "typedef union %255[A-Za-z0-9_] {", name) == 1) &&
            nstructs < 4096)
            structs[nstructs++] = xstrdup(name);
    }
    const char *version = "?";
    int vmajor = 1, vminor = 0;
    for (char *l = text, *next; l && *l; l = next) {
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        char ext[256], num[64];
        int a, b;
        if (sscanf(l, "#define VK_HEADER_VERSION %63[0-9]", num) == 1) version = xstrdup(num);
        if (sscanf(l, "#define VK_HEADER_VERSION_COMPLETE VK_MAKE_API_VERSION(0, %d, %d,", &a, &b) == 2) vmajor = a, vminor = b;
        char *en = strstr(l, "_EXTENSION_NAME");
        if (!strncmp(l, "#define VK_", 11) && en && isspace((unsigned char)en[15]) && sscanf(strchr(en, '"') ? strchr(en, '"') : "", "\"%255[^\"]\"", ext) == 1) {
            if (nexts >= 1024) die("too many extensions");
            exts[nexts++] = xstrdup(ext);
            continue;
        }
        if (strncmp(l, "typedef ", 8)) continue;
        char *pf = strstr(l, "(VKAPI_PTR *PFN_vk");
        if (!pf) continue;
        size_t len = strlen(l);
        if (len < 2 || strcmp(l + len - 2, ");")) continue;      /* the callbacks, over several lines */
        char *name = pf + strlen("(VKAPI_PTR *PFN_");
        char *close = strchr(name, ')');
        if (!close || close[1] != '(') die("cannot read: %s", l);
        if (ncmds >= 1024) die("too many commands");
        struct cmd *c = &cmds[ncmds++];
        c->name = xstrndup(name, close - name);
        char *params = xstrndup(close + 2, len - 2 - (size_t)(close + 2 - l));
        if (!strcmp(trim(params), "void")) {
            c->n = 0;
            continue;
        }
        char *save = NULL;
        for (char *p = strtok_r(params, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
            if (c->n >= 24) die("%s: too many parameters", c->name);
            char *q = xstrdup(trim(p));
            c->p[c->n] = classify(c->name, q, c->n, &c->kind);
            c->n++;
            free(q);
        }
        free(params);
    }
    if (ncmds < 500) die("%s: only %d commands found", argv[1], ncmds);

    struct buf h = {0}, t = {0};
    buf_printf(&h, "/* Made by tools/vkgen.c from vulkan_core.h (Vulkan-Headers %d.%d.%s); do not edit. */\n", vmajor, vminor, version);
    buf_printf(&h, "#ifndef W64_VKCMDS_H\n#define W64_VKCMDS_H\n\nenum {\n");
    for (int i = 0; i < ncmds; i++) buf_printf(&h, "    VKI_%s,\n", cmds[i].name);
    buf_printf(&h, "    VK_NCMDS\n};\n\n/* each command's name, by number, and whose it is (0 global, 1 instance, 2 device) */\n");
    buf_printf(&h, "extern const char *const vk_cmd_names[VK_NCMDS];\nextern const unsigned char vk_cmd_kinds[VK_NCMDS];\n");
    buf_printf(&h, "/* the extensions this header has (NULL at the end) */\nextern const char *const vk_known_exts[];\n\n#endif\n");

    buf_printf(&t, "/*\n * Made by tools/vkgen.c from vulkan_core.h (Vulkan-Headers %d.%d.%s); do not edit.\n", vmajor, vminor, version);
    buf_printf(&t, " * Each Vulkan command a Windows program calls, passed to the Linux loader:\n");
    buf_printf(&t, " * see tools/vkgen.c and user/w64/vulkan.c.\n *\n * SPDX-License-Identifier: MIT\n */\n");
    buf_printf(&t, "#include <stddef.h>\n#include <stdint.h>\n\n#include \"vk.h\"\n\n");
    buf_printf(&t, "const char *const vk_cmd_names[VK_NCMDS] = {\n");
    for (int i = 0; i < ncmds; i++) buf_printf(&t, "    \"%s\",\n", cmds[i].name);
    buf_printf(&t, "};\n\nconst unsigned char vk_cmd_kinds[VK_NCMDS] = {");
    for (int i = 0; i < ncmds; i++) buf_printf(&t, "%s%d,", i % 32 ? " " : "\n    ", cmds[i].kind);
    buf_printf(&t, "\n};\n\nconst char *const vk_known_exts[] = {\n");
    for (int i = 0; i < nexts; i++) buf_printf(&t, "    \"%s\",\n", exts[i]);
    buf_printf(&t, "    NULL,\n};\n");
    static const char *const fn[] = {"vk_glob_fn(", "vk_inst_fn((void *)a0, ", "vk_dev_fn((void *)a0, "};
    for (int i = 0; i < ncmds; i++) {
        struct cmd *c = &cmds[i];
        if (special(c->name)) continue;
        struct buf decl = {0}, types = {0}, args = {0};
        for (int k = 0; k < c->n; k++) {
            const char *ty = c->p[k].cls == 'f' ? "float" : "uint64_t";
            buf_printf(&decl, "%s%s a%d", k ? ", " : "", ty, k);
            buf_printf(&types, "%s%s", k ? ", " : "", ty);
            if (c->p[k].cls == 'a') buf_printf(&args, "%s0", k ? ", " : "");
            else buf_printf(&args, "%sa%d", k ? ", " : "", k);
        }
        if (!c->n) buf_adds(&decl, "void"), buf_adds(&types, "void");
        buf_printf(&t, "\nWINAPI uint64_t vulkan_%s(%s)\n{\n", c->name, (char *)decl.data);
        buf_printf(&t, "    return ((uint64_t (*)(%s))%sVKI_%s))(%s);\n}\n", (char *)types.data, fn[c->kind], c->name,
                   args.data ? (char *)args.data : "");
        buf_free(&decl), buf_free(&types), buf_free(&args);
    }
    char *hp = xasprintf("%s/vkcmds.h", argv[2]), *tp = xasprintf("%s/vkthunk.c", argv[2]);
    write_file_if_changed(hp, h.data, h.len);
    write_file_if_changed(tp, t.data, t.len);
    fprintf(stderr, "vkgen: %d commands (%d answered by vulkan.c), %d extensions\n", ncmds, (int)(sizeof SPECIAL / sizeof *SPECIAL) - 1,
            nexts);
    return 0;
}
