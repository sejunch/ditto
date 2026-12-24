/*
 * vkgen32: the 32-bit half of winrun's vulkan-1.dll (user/w64/vulkan32.c),
 * written from the Khronos headers.
 *
 *   vkgen32 OUT.c OUT.def vulkan_core.h vulkan_win32.h [VIDEO_HEADERS...]
 *
 * A 32-bit Windows program's Vulkan structures are not the 64-bit ones:
 * its pointers, size_t members and dispatchable handles are 4 bytes, so
 * every structure that holds one is laid out differently.  Structures
 * without them are the same in both (MSVC aligns 8-byte members to 8 on
 * i386 too), and so are the non-dispatchable handles (uint64_t on 32-bit
 * Windows).  For each command this writes a function that reads the
 * command's stdcall arguments off the 32-bit stack (pe32.c hands it the
 * stack), converts what differs into the 64-bit form in an arena, calls
 * the 64-bit vulkan-1.dll's function (vulkan_vk..., user/w64/vulkan.c and
 * vkthunk.c) and converts back what the driver wrote.  As Wine's
 * winevulkan does for its WoW64 side, but from the C header instead of
 * vk.xml, so a few things are found by the header's conventions:
 *
 *   - the layout of each structure: the 32-bit mirror (struct VkX_32) has
 *     uint32_t where the 64-bit one has a pointer, size_t or dispatchable
 *     handle, and the compiler lays it out;
 *   - whether a pointer is an array, and its length: a plural name
 *     ("pStages", "ppEnabledLayerNames") is an array whose length is the
 *     nearest member or parameter before it named ...Count (by value for
 *     an input, pointed to for an output); any other name is one element;
 *   - pNext chains: each structure's VK_STRUCTURE_TYPE_ is found by its
 *     name (letters and digits compared, underscores left out); a chained
 *     structure this cannot convert (one with a callback, or a union of
 *     pointers) is left out of the 64-bit chain.
 *
 * Dispatchable handles get a 32-bit object of their own (vk32_wrap, in
 * vulkan32.c), allocators are dropped (NULL, as on the 64-bit side), and
 * the commands listed in HOOKS go to vulkan32.c (vk32_...) instead, with
 * their arguments already converted.  A command with a parameter this
 * cannot convert is not written; vk32_hidden_exts lists the extensions
 * that have one, which the 32-bit side does not show.
 *
 * OUT.def lists every written command with its stdcall decoration
 * (vkCmdDraw@20), for llvm-dlltool to make a 32-bit import library.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- types ---- */

enum kind {
    K_UNKNOWN, K_VOID, K_CHAR, K_SCALAR, K_SIZE, K_DH, K_NDH, K_WINH, K_PFN, K_PTRT, K_STRUCT, K_UNION,
};

struct decl {
    char *base;                 /* the type's last word ("VkSubmitInfo", "char") */
    char *name;
    char *dims;                 /* "[4]", "[VK_UUID_SIZE]" or "" */
    char *text;                 /* the whole declaration, for prototypes */
    int depth;                  /* pointers */
    int pconst;                 /* the pointed-to type is const (input) */
    int bits;                   /* a bit field */
    char cls;                   /* how it is passed: see classify() */
    int count;                  /* the member or parameter holding the length, or -1 */
};

struct type {
    char *name;
    enum kind k;
    int size8;                  /* a scalar of 8 bytes */
    struct type *alias;         /* typedef A B: B -> A */
    struct decl *m;
    int nm;
    int conv;                   /* laid out differently in 32 bits */
    int bad;                    /* cannot be converted */
    int pfn;                    /* holds a callback (dropped from chains) */
    char *stype;                /* its VK_STRUCTURE_TYPE_ name */
};

#define MAXT 8192
static struct type types[MAXT];
static int ntypes;

static struct type *find(const char *name)
{
    for (int i = 0; i < ntypes; i++)
        if (!strcmp(types[i].name, name)) return &types[i];
    return NULL;
}

static struct type *add(const char *name, enum kind k)
{
    struct type *t = find(name);
    if (t) return t;
    if (ntypes >= MAXT) die("too many types");
    t = &types[ntypes++];
    t->name = xstrdup(name);
    t->k = k;
    return t;
}

static struct type *resolve(const char *name)
{
    struct type *t = find(name);
    for (int i = 0; t && t->alias && i < 16; i++) t = t->alias;
    return t;
}

/* ---- structure types ---- */

static char *stnames[2048];
static char *stkeys[2048];
static int nst;

/* letters and digits only, upper case */
static char *key_of(const char *s)
{
    char *k = xstrdup(s), *o = k;
    for (; *s; s++)
        if (isalnum((unsigned char)*s)) *o++ = (char)toupper((unsigned char)*s);
    *o = 0;
    return k;
}

/* ---- commands ---- */

struct cmd {
    char *name;
    char *ret;
    char *ext;                  /* the extension it belongs to, or NULL (core) */
    struct decl p[24];
    int n;
    int ok;
};

static struct cmd cmds[1200];
static int ncmds;

/* written by hand in vulkan32.c */
static const char *const OWN[] = {"vkGetInstanceProcAddr", "vkGetDeviceProcAddr", NULL};
/* converted here, then handed to vulkan32.c's vk32_NAME */
static const char *const HOOKS[] = {
    "vkCreateDevice", "vkEnumerateDeviceExtensionProperties", "vkAllocateMemory", "vkFreeMemory",
    "vkCreateDebugUtilsMessengerEXT", "vkDestroyDebugUtilsMessengerEXT", "vkCreateDebugReportCallbackEXT",
    "vkDestroyDebugReportCallbackEXT", NULL,
};
/* the Windows commands vulkan.c has (the others in vulkan_win32.h it has not) */
static const char *const WIN32_CMDS[] = {"vkCreateWin32SurfaceKHR", "vkGetPhysicalDeviceWin32PresentationSupportKHR", NULL};

static bool in(const char *s, const char *const *list)
{
    for (int i = 0; list[i]; i++)
        if (!strcmp(list[i], s)) return true;
    return false;
}

/* ---- reading declarations ---- */

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* "const VkFoo* const* ppX[2]", "uint32_t mask:8", "float blendConstants[4]" */
static struct decl parse_decl(const char *src)
{
    struct decl d = {0};
    d.count = -1;
    char *s = xstrdup(src);
    s = trim(s);
    d.text = xstrdup(s);
    char *colon = strchr(s, ':');
    if (colon) {
        d.bits = 1;
        *colon = 0;
        s = trim(s);
    }
    char *br = strchr(s, '[');
    if (br) {
        d.dims = xstrdup(br);
        *br = 0;
        s = trim(s);
    } else d.dims = xstrdup("");
    /* the name: the last identifier */
    char *e = s + strlen(s);
    char *b = e;
    while (b > s && (isalnum((unsigned char)b[-1]) || b[-1] == '_')) b--;
    if (b == e) die("cannot read the declaration: %s", src);
    d.name = xstrdup(b);
    *b = 0;
    for (char *p = s; *p; p++)
        if (*p == '*') d.depth++;
    char *words[8];
    int nw = 0;
    for (char *t = strtok(s, " \t*"); t && nw < 8; t = strtok(NULL, " \t*")) words[nw++] = t;
    if (!nw) die("no type: %s", src);
    d.pconst = !strcmp(words[0], "const");
    for (int i = 0; i < nw; i++)
        if (strcmp(words[i], "const") && strcmp(words[i], "struct")) d.base = xstrdup(words[i]);
    if (!d.base) die("no type: %s", src);
    return d;
}

/* "pStages", "ppEnabledLayerNames": names of arrays */
static bool plural(const char *name) { return ends_with(name, "s") && !ends_with(name, "ss") && !ends_with(name, "Status"); }

/* ---- classes ----
 *
 * By value:  S same in both, z size_t, h a Windows handle (sign-extended),
 *            D a dispatchable handle, C a structure to convert, F a
 *            callback (NULL), U cannot be converted.
 * Pointers:  P to the same data (widened), N pNext, A to structures to
 *            convert (an array or one), Q to dispatchable handles, T to
 *            strings, X to pointers to structures.
 * Parameters only: u a 4-byte value, q an 8-byte one, f a float, a the
 *            allocator, B structures written (converted in and back), I
 *            dispatchable handles read, O dispatchable handles written,
 *            Z a size_t written, V a pointer written (void **).
 */

static char member_class(struct decl *d)
{
    struct type *t = resolve(d->base);
    if (d->depth == 0) {
        if (!t) return 'U';
        switch (t->k) {
        case K_SCALAR: case K_NDH: case K_CHAR: return 'S';
        case K_SIZE: return 'z';
        case K_DH: return 'D';
        case K_WINH: return 'h';
        case K_PFN: return 'F';
        case K_PTRT: return 'P';
        case K_STRUCT: return t->bad ? 'U' : t->conv ? 'C' : 'S';
        case K_UNION: return t->bad ? 'U' : 'S';
        default: return 'U';
        }
    }
    if (d->depth == 1) {
        if (!strcmp(d->name, "pNext")) return 'N';
        if (!t) return 'P';                         /* SECURITY_ATTRIBUTES and the like */
        switch (t->k) {
        case K_VOID: case K_CHAR: case K_SCALAR: case K_NDH: case K_PTRT: return 'P';
        case K_STRUCT: return t->bad ? 'U' : t->conv ? 'A' : 'P';
        case K_UNION: return t->bad ? 'U' : 'P';
        case K_DH: return 'Q';
        default: return 'U';
        }
    }
    if (d->depth == 2) {
        if (t && t->k == K_CHAR && d->pconst) return 'T';
        if (t && t->k == K_STRUCT && !t->bad) return 'X';
    }
    return 'U';
}

/* the ...Count before member (or parameter) i, for a plural name */
static int count_before(struct decl *m, int i, int want_ptr)
{
    if (!plural(m[i].name)) return -1;
    for (int j = i - 1; j >= 0; j--) {
        if (!ends_with(m[j].name, "Count") && !ends_with(m[j].name, "count")) continue;
        struct type *t = resolve(m[j].base);
        if (!t || (t->k != K_SCALAR && t->k != K_SIZE) || t->size8) continue;
        if (want_ptr >= 0 && (m[j].depth == 1) != want_ptr) continue;
        return j;
    }
    return -1;
}

static void classify_structs(void)
{
    /* unions: the same if they hold no pointer; the two address unions
       are taken as device addresses (host addresses only for host builds) */
    for (int changed = 1, round = 0; changed && round < 64; round++) {
        changed = 0;
        for (int i = 0; i < ntypes; i++) {
            struct type *t = &types[i];
            if ((t->k != K_STRUCT && t->k != K_UNION) || t->alias) continue;
            int conv = 0, bad = 0, pfn = 0;
            for (int k = 0; k < t->nm; k++) {
                char c = member_class(&t->m[k]);
                struct type *mt = resolve(t->m[k].base);
                if (c == 'U') bad = 1;
                if (c != 'S') conv = 1;
                if (c == 'F' || (mt && mt->pfn && (c == 'C' || c == 'A'))) pfn = 1;
                if (mt && mt->bad && (c == 'C' || c == 'A' || c == 'X')) bad = 1;
            }
            if (t->k == K_UNION) {
                if (conv && strcmp(t->name, "VkDeviceOrHostAddressKHR") && strcmp(t->name, "VkDeviceOrHostAddressConstKHR"))
                    bad = 1;
                conv = 0;
            }
            if (conv != t->conv || bad != t->bad || pfn != t->pfn) changed = 1;
            t->conv = conv, t->bad = bad, t->pfn = pfn;
        }
    }
    for (int i = 0; i < ntypes; i++) {
        struct type *t = &types[i];
        if (t->k != K_STRUCT || t->alias) continue;
        for (int k = 0; k < t->nm; k++) {
            struct decl *d = &t->m[k];
            d->cls = member_class(d);
            if (strchr("AQTX", d->cls)) d->count = count_before(t->m, k, 0);
        }
        if (t->nm >= 2 && !strcmp(t->m[0].name, "sType") && !strcmp(t->m[1].name, "pNext")) {
            char *k = key_of(t->name + 2);
            for (int j = 0; j < nst; j++)
                if (!strcmp(stkeys[j], k)) {
                    t->stype = stnames[j];
                    break;
                }
            free(k);
        }
    }
}

/* ---- reading the headers ---- */

static char *cur_ext;

static void read_header(char *text, int core, int win32)
{
    char *pending_struct = NULL;
    int in_union = 0, in_stype = 0;
    struct type *st = NULL;
    for (char *l = text, *next; l && *l; l = next) {
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        char a[256], b[256];
        if (st) {
            char *s = trim(xstrdup(l));
            if (s[0] == '}') {
                st = NULL;
                continue;
            }
            if (!*s || s[0] == '/' || s[0] == '#') continue;
            char *semi = strchr(s, ';');
            if (!semi) continue;
            *semi = 0;
            st->m = realloc(st->m, sizeof *st->m * (size_t)(st->nm + 1));
            st->m[st->nm++] = parse_decl(s);
            continue;
        }
        if (in_stype) {
            if (strchr(l, '}')) {
                in_stype = 0;
                continue;
            }
            if (sscanf(l, " VK_STRUCTURE_TYPE_%255[A-Z0-9_] = %255s", a, b) == 2 && nst < 2048 &&
                strcmp(a, "MAX_ENUM")) {
                char *k = key_of(a);
                int dup = -1;
                for (int j = 0; j < nst; j++)
                    if (!strcmp(stkeys[j], k)) dup = j;
                /* a name with a number is the structure's own; an alias names another */
                if (dup >= 0 && !isdigit((unsigned char)b[0])) {
                    free(k);
                    continue;
                }
                char *full = xasprintf("VK_STRUCTURE_TYPE_%s", a);
                if (dup >= 0) stnames[dup] = full, free(k);
                else stnames[nst] = full, stkeys[nst++] = k;
            }
            continue;
        }
        (void)pending_struct, (void)in_union;
        if (sscanf(l, "VK_DEFINE_HANDLE(%255[A-Za-z0-9_])", a) == 1) {
            add(a, K_DH);
            continue;
        }
        if (sscanf(l, "VK_DEFINE_NON_DISPATCHABLE_HANDLE(%255[A-Za-z0-9_])", a) == 1) {
            add(a, K_NDH)->size8 = 1;
            continue;
        }
        if (!strncmp(l, "#define VK_", 11) && strstr(l, "_EXTENSION_NAME") && strchr(l, '"')) {
            if (sscanf(strchr(l, '"'), "\"%255[^\"]\"", a) == 1) cur_ext = xstrdup(a);
            continue;
        }
        if (!strncmp(l, "#define VK_VERSION_", 19)) {
            cur_ext = NULL;
            continue;
        }
        if (sscanf(l, "typedef enum %255[A-Za-z0-9_] {", a) == 1) {
            add(a, K_SCALAR);
            if (!strcmp(a, "VkStructureType")) in_stype = 1;
            continue;
        }
        if (sscanf(l, "typedef struct %255[A-Za-z0-9_] {", a) == 1) {
            st = add(a, K_STRUCT);
            continue;
        }
        if (sscanf(l, "typedef union %255[A-Za-z0-9_] {", a) == 1) {
            st = add(a, K_UNION);
            continue;
        }
        if (sscanf(l, "typedef void* %255[A-Za-z0-9_];", a) == 1) {
            add(a, K_PTRT);
            continue;
        }
        char *pf = strstr(l, "(VKAPI_PTR *PFN_");
        if (!strncmp(l, "typedef ", 8) && pf) {
            char *name = pf + strlen("(VKAPI_PTR *");
            char *close = strchr(name, ')');
            if (!close) die("cannot read: %s", l);
            char *pfn = xstrndup(name, (size_t)(close - name));
            add(pfn, K_PFN);
            size_t len = strlen(l);
            if (close[1] != '(' || len < 2 || strcmp(l + len - 2, ");")) continue;   /* a callback */
            char *cname = pfn + 4;
            if (!core && !(win32 && in(cname, WIN32_CMDS))) continue;
            if (!strcmp(cname, "vkVoidFunction")) continue;     /* the type of what GetProcAddr returns */
            if (ncmds >= 1200) die("too many commands");
            struct cmd *c = &cmds[ncmds++];
            c->name = xstrdup(cname);
            c->ret = trim(xstrndup(l + 8, (size_t)(pf - l - 8)));
            c->ext = cur_ext;
            char *params = xstrndup(close + 2, len - 2 - (size_t)(close + 2 - l));
            if (!strcmp(trim(params), "void")) continue;
            char *save = NULL;
            for (char *p = strtok_r(params, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
                if (c->n >= 24) die("%s: too many parameters", c->name);
                c->p[c->n++] = parse_decl(p);
            }
            continue;
        }
        if (sscanf(l, "typedef %255[A-Za-z0-9_] %255[A-Za-z0-9_];", a, b) == 2) {
            struct type *t = find(a);
            if (!t) {
                /* the C types */
                if (!strcmp(a, "uint64_t") || !strcmp(a, "int64_t")) (t = add(a, K_SCALAR))->size8 = 1;
                else t = add(a, K_SCALAR);
            }
            add(b, t->k)->alias = t;
            continue;
        }
    }
}

/* ---- writing ---- */

static struct buf o;

#define P(...) buf_printf(&o, __VA_ARGS__)

static bool convertible(struct type *t) { return t && t->k == K_STRUCT && t->conv && !t->bad && !t->alias; }

/* the 32-bit mirror's member type */
static void mirror_member(struct decl *d)
{
    switch (d->cls) {
    case 'S': P("    %s %s%s;\n", resolve(d->base)->name, d->name, d->dims); break;
    case 'C': P("    struct %s_32 %s%s;\n", resolve(d->base)->name, d->name, d->dims); break;
    default: P("    uint32_t %s%s;\n", d->name, d->dims); break;
    }
}

static const char *count_expr(struct type *t, struct decl *d, const char *side)
{
    static char b[256];
    if (d->count < 0) return "1";
    snprintf(b, sizeof b, "%s->%s", side, t->m[d->count].name);
    return b;
}

static void write_in(struct type *t)
{
    P("\nstatic void in_%s(struct cv *cv, %s *d, const struct %s_32 *s)\n{\n", t->name, t->name, t->name);
    int uses_cv = 0;
    for (int k = 0; k < t->nm; k++) {
        struct decl *d = &t->m[k];
        const char *n = d->name;
        struct type *mt = resolve(d->base);
        switch (d->cls) {
        case 'S':
            if (*d->dims) P("    memcpy(d->%s, s->%s, sizeof d->%s);\n", n, n, n);
            else P("    d->%s = s->%s;\n", n, n);
            break;
        case 'z':
            P("    d->%s = s->%s;\n", n, n);
            break;
        case 'h':
            P("    d->%s = (typeof(d->%s))(intptr_t)(int32_t)s->%s;\n", n, n, n);
            break;
        case 'P':
            P("    d->%s = (typeof(d->%s))(uintptr_t)s->%s;\n", n, n, n);
            break;
        case 'F':
            P("    d->%s = NULL;\n", n);
            break;
        case 'N':
            P("    d->%s = in_chain(cv, s->%s);\n", n, n);
            uses_cv = 1;
            break;
        case 'D':
            if (*d->dims)
                P("    for (size_t k = 0; k < sizeof d->%s / sizeof d->%s[0]; k++) d->%s[k] = vk32_unwrap(s->%s[k]);\n", n,
                  n, n, n);
            else P("    d->%s = vk32_unwrap(s->%s);\n", n, n);
            break;
        case 'C':
            if (*d->dims)
                P("    for (size_t k = 0; k < sizeof d->%s / sizeof d->%s[0]; k++) in_%s(cv, &d->%s[k], &s->%s[k]);\n", n, n,
                  mt->name, n, n);
            else P("    in_%s(cv, &d->%s, &s->%s);\n", mt->name, n, n);
            uses_cv = 1;
            break;
        case 'A':
            P("    d->%s = s->%s ? in_n_%s(cv, P32(s->%s), %s) : NULL;\n", n, n, mt->name, n, count_expr(t, d, "s"));
            uses_cv = 1;
            break;
        case 'Q':
            P("    d->%s = s->%s ? (typeof(d->%s))vk32_unwrap_n(cv, P32(s->%s), %s) : NULL;\n", n, n, n, n, count_expr(t, d, "s"));
            uses_cv = 1;
            break;
        case 'T':
            P("    d->%s = s->%s ? (typeof(d->%s))vk32_widen_n(cv, P32(s->%s), %s) : NULL;\n", n, n, n, n, count_expr(t, d, "s"));
            uses_cv = 1;
            break;
        case 'X':
            if (convertible(mt))
                P("    d->%s = s->%s ? (typeof(d->%s))in_pp_%s(cv, P32(s->%s), %s) : NULL;\n", n, n, n, mt->name, n,
                  count_expr(t, d, "s"));
            else
                P("    d->%s = s->%s ? (typeof(d->%s))vk32_widen_n(cv, P32(s->%s), %s) : NULL;\n", n, n, n, n,
                  count_expr(t, d, "s"));
            uses_cv = 1;
            break;
        default: die("%s.%s: class %c", t->name, n, d->cls);
        }
    }
    if (!uses_cv) P("    (void)cv;\n");
    P("}\n");
    P("\nstatic %s *in_n_%s(struct cv *cv, const struct %s_32 *s, uint32_t n)\n{\n", t->name, t->name, t->name);
    P("    %s *d = cv_alloc(cv, sizeof *d * n);\n    for (uint32_t i = 0; i < n; i++) in_%s(cv, &d[i], &s[i]);\n    return d;\n}\n",
      t->name, t->name);
    P("\nstatic const %s **in_pp_%s(struct cv *cv, const uint32_t *s, uint32_t n)\n{\n", t->name, t->name);
    P("    const %s **d = cv_alloc(cv, sizeof *d * n);\n", t->name);
    P("    for (uint32_t i = 0; i < n; i++) d[i] = s[i] ? in_n_%s(cv, P32(s[i]), 1) : NULL;\n    return d;\n}\n", t->name);
}

static void write_out(struct type *t)
{
    P("\nstatic void out_%s(struct %s_32 *d, const %s *s)\n{\n", t->name, t->name, t->name);
    for (int k = 0; k < t->nm; k++) {
        struct decl *d = &t->m[k];
        const char *n = d->name;
        struct type *mt = resolve(d->base);
        switch (d->cls) {
        case 'S':
            if (*d->dims) P("    memcpy(d->%s, s->%s, sizeof d->%s);\n", n, n, n);
            else if (!strcmp(n, "sType")) break;
            else P("    d->%s = s->%s;\n", n, n);
            break;
        case 'z': P("    d->%s = (uint32_t)s->%s;\n", n, n); break;
        case 'h': P("    d->%s = (uint32_t)(uintptr_t)s->%s;\n", n, n); break;
        case 'N': P("    out_chain(d->%s, s->%s);\n", n, n); break;
        case 'D':
            if (*d->dims)
                P("    for (size_t k = 0; k < sizeof d->%s / sizeof d->%s[0]; k++) d->%s[k] = vk32_wrap(s->%s[k]);\n", n, n,
                  n, n);
            else P("    d->%s = vk32_wrap(s->%s);\n", n, n);
            break;
        case 'C':
            if (*d->dims)
                P("    for (size_t k = 0; k < sizeof d->%s / sizeof d->%s[0]; k++) out_%s(&d->%s[k], &s->%s[k]);\n", n, n,
                  mt->name, n, n);
            else P("    out_%s(&d->%s, &s->%s);\n", mt->name, n, n);
            break;
        case 'A':
            if (!d->pconst)
                P("    if (d->%s && s->%s) out_n_%s(P32(d->%s), s->%s, %s);\n", n, n, mt->name, n, n, count_expr(t, d, "s"));
            break;
        case 'Q':
            if (!d->pconst)
                P("    if (d->%s && s->%s) vk32_wrap_n(P32(d->%s), (void *const *)s->%s, %s);\n", n, n, n, n,
                  count_expr(t, d, "s"));
            break;
        default: break;
        }
    }
    P("    (void)d, (void)s;\n}\n");
    P("\nstatic void out_n_%s(struct %s_32 *d, const %s *s, uint32_t n)\n{\n", t->name, t->name, t->name);
    P("    for (uint32_t i = 0; i < n; i++) out_%s(&d[i], &s[i]);\n}\n", t->name);
}

/* ---- commands ---- */

static int slots_of(struct decl *d)
{
    if (d->depth || *d->dims) return 1;
    struct type *t = resolve(d->base);
    return t && t->size8 ? 2 : 1;
}

static char param_class(struct cmd *c, int i)
{
    struct decl *d = &c->p[i];
    struct type *t = resolve(d->base);
    int depth = d->depth + (*d->dims ? 1 : 0);
    if (depth == 0) {
        if (!t) return 'U';
        switch (t->k) {
        case K_SCALAR:
            if (!strcmp(t->name, "float")) return 'f';
            if (!strcmp(t->name, "double")) return 'U';
            return t->size8 ? 'q' : 'u';
        case K_NDH: return 'q';
        case K_SIZE: return 'z';
        case K_DH: return 'D';
        case K_WINH: return 'h';
        default: return 'U';
        }
    }
    if (depth == 1) {
        if (t && !strcmp(t->name, "VkAllocationCallbacks")) return 'a';
        if (!t) return 'P';
        switch (t->k) {
        case K_VOID: case K_CHAR: case K_SCALAR: case K_NDH: case K_PTRT: return 'P';
        case K_SIZE: return d->pconst ? 'U' : 'Z';
        case K_STRUCT: return t->bad ? 'U' : !t->conv ? 'P' : d->pconst ? 'A' : 'B';
        case K_UNION: return t->bad ? 'U' : 'P';
        case K_DH: return d->pconst ? 'I' : 'O';
        default: return 'U';
        }
    }
    if (depth == 2) {
        if (t && t->k == K_VOID && !d->pconst) return 'V';
        if (t && t->k == K_STRUCT && !t->bad && d->pconst) return 'X';
    }
    return 'U';
}

/* the parameter's 64-bit type, from its declaration */
static char *type_text(struct decl *d)
{
    char *s = xstrdup(d->text);
    char *br = strchr(s, '[');
    if (br) *br = 0;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    e -= strlen(d->name);
    *e = 0;
    char *r = xasprintf("%s%s", trim(s), d->dims[0] ? "*" : "");
    free(s);
    return r;
}

static void write_cmd(struct cmd *c, struct buf *table, struct buf *def)
{
    char cls[24];
    int slot[24], nslots = 0;
    for (int i = 0; i < c->n; i++) {
        cls[i] = param_class(c, i);
        if (cls[i] == 'U') {
            if (getenv("VKGEN32_VERBOSE")) fprintf(stderr, "vkgen32: %s: parameter %s cannot be converted\n", c->name, c->p[i].name);
            return;
        }
        if (strchr("ABIOX", cls[i])) c->p[i].count = count_before(c->p, i, strchr("BO", cls[i]) ? 1 : 0);
        slot[i] = nslots;
        nslots += slots_of(&c->p[i]);
    }
    c->ok = 1;
    bool hook = in(c->name, HOOKS);
    bool vres = !strcmp(c->ret, "VkResult"), vvoid = !strcmp(c->ret, "void");
    /* the function called */
    P("\n%s%s %s%s(", hook ? "" : "WINAPI ", c->ret, hook ? "vk32_" : "vulkan_", c->name);
    for (int i = 0; i < c->n; i++) P("%s%s", i ? ", " : "", c->p[i].text);
    if (!c->n) P("void");
    P(");\n\nstatic uint64_t t32_%s(const uint32_t *a)\n{\n", c->name);
    P("    struct cv cv;\n    cv_init(&cv);\n");
    for (int i = 0; i < c->n; i++) {
        char *ty = type_text(&c->p[i]);
        int s = slot[i];
        struct decl *d = &c->p[i];
        struct type *t = resolve(d->base);
        const char *cnt = d->count >= 0 ? xasprintf(cls[i] == 'B' || cls[i] == 'O' ? "(p%d ? *p%d : 0)" : "p%d",
                                                    d->count, d->count) : "1";
        if (cls[i] == 'O' && !strcmp(c->name, "vkAllocateCommandBuffers")) cnt = "(p1 ? p1->commandBufferCount : 0)";
        switch (cls[i]) {
        case 'u': P("    %s p%d = (%s)a[%d];\n", ty, i, ty, s); break;
        case 'q': P("    %s p%d = (%s)(uintptr_t)(a[%d] | (uint64_t)a[%d] << 32);\n", ty, i, ty, s, s + 1); break;
        case 'f': P("    %s p%d;\n    memcpy(&p%d, &a[%d], 4);\n", ty, i, i, s); break;
        case 'z': P("    %s p%d = a[%d];\n", ty, i, s); break;
        case 'h': P("    %s p%d = (%s)(intptr_t)(int32_t)a[%d];\n", ty, i, ty, s); break;
        case 'D': P("    %s p%d = vk32_unwrap(a[%d]);\n", ty, i, s); break;
        case 'a': P("    %s p%d = NULL;\n", ty, i); break;
        case 'P': P("    %s p%d = (%s)(uintptr_t)a[%d];\n", ty, i, ty, s); break;
        case 'Z': P("    size_t z%d = a[%d] ? *(uint32_t *)P32(a[%d]) : 0;\n    %s p%d = a[%d] ? &z%d : NULL;\n", i, s, s, ty, i, s, i); break;
        case 'V': P("    void *v%d = NULL;\n    %s p%d = a[%d] ? &v%d : NULL;\n", i, ty, i, s, i); break;
        case 'A': P("    %s p%d = a[%d] ? in_n_%s(&cv, P32(a[%d]), %s) : NULL;\n", ty, i, s, t->name, s, cnt); break;
        case 'B': P("    %s p%d = a[%d] ? in_n_%s(&cv, P32(a[%d]), %s) : NULL;\n", ty, i, s, t->name, s, cnt); break;
        case 'I': P("    %s p%d = a[%d] ? (%s)vk32_unwrap_n(&cv, P32(a[%d]), %s) : NULL;\n", ty, i, s, ty, s, cnt); break;
        case 'O': P("    uint32_t n%d = %s;\n    %s p%d = a[%d] ? cv_alloc(&cv, sizeof *p%d * (n%d ? n%d : 1)) : NULL;\n", i, cnt,
                    ty, i, s, i, i, i); break;
        case 'X':
            if (convertible(t)) P("    %s p%d = a[%d] ? (%s)in_pp_%s(&cv, P32(a[%d]), %s) : NULL;\n", ty, i, s, ty, t->name, s, cnt);
            else P("    %s p%d = a[%d] ? (%s)vk32_widen_n(&cv, P32(a[%d]), %s) : NULL;\n", ty, i, s, ty, s, cnt);
            break;
        default: die("%s: class %c", c->name, cls[i]);
        }
        free(ty);
    }
    P("    %s%s%s%s(", vvoid ? "" : c->ret, vvoid ? "" : " r = ", hook ? "vk32_" : "vulkan_", c->name);
    for (int i = 0; i < c->n; i++) P("%sp%d", i ? ", " : "", i);
    P(");\n");
    if (vvoid) P("    uint64_t r = 0;\n");
    /* what the driver wrote */
    for (int i = 0; i < c->n; i++) {
        int s = slot[i];
        struct decl *d = &c->p[i];
        struct type *t = resolve(d->base);
        const char *cnt = d->count >= 0 ? xasprintf("(p%d ? *p%d : 0)", d->count, d->count) : "1";
        const char *ok = vres ? "r >= 0 && " : "";
        switch (cls[i]) {
        case 'Z': P("    if (a[%d]) *(uint32_t *)P32(a[%d]) = (uint32_t)z%d;\n", s, s, i); break;
        case 'V': P("    if (%sa[%d] && !vk32_ptr_out(a[%d], v%d)) r = %s;\n", ok, s, s, i, vres ? "VK_ERROR_MEMORY_MAP_FAILED" : "r"); break;
        case 'B': P("    if (%sp%d) out_n_%s(P32(a[%d]), p%d, %s);\n", ok, i, t->name, s, i, cnt); break;
        case 'O':
            if (d->count >= 0) P("    if (%sp%d) vk32_wrap_n(P32(a[%d]), (void *const *)p%d, %s);\n", ok, i, s, i, cnt);
            else P("    if (%sp%d) vk32_wrap_n(P32(a[%d]), (void *const *)p%d, n%d ? n%d : 1);\n", ok, i, s, i, i, i);
            break;
        default: break;
        }
    }
    P("    cv_done(&cv);\n");
    if (vvoid) P("    return r;\n");
    else if (vres) P("    return (uint32_t)r;\n");
    else P("    return (uint64_t)r;\n");
    P("}\n");
    buf_printf(table, "    {\"%s\", t32_%s, %d},\n", c->name, c->name, nslots);
    buf_printf(def, "    %s@%d\n", c->name, 4 * nslots);
}

int main(int argc, char **argv)
{
    tool_name = "vkgen32";
    if (argc < 5) die("usage: vkgen32 OUT.c OUT.def vulkan_core.h vulkan_win32.h [vk_video/*.h ...]");
    static const char *const scalars[] = {"uint8_t", "int8_t", "uint16_t", "int16_t", "uint32_t", "int32_t", "int",
                                          "float", "double", "DWORD", NULL};
    for (int i = 0; scalars[i]; i++) add(scalars[i], K_SCALAR);
    add("uint64_t", K_SCALAR)->size8 = 1;
    add("int64_t", K_SCALAR)->size8 = 1;
    add("double", K_SCALAR)->size8 = 1;
    add("void", K_VOID);
    add("char", K_CHAR);
    add("size_t", K_SIZE);
    add("LPCWSTR", K_PTRT);
    static const char *const winh[] = {"HINSTANCE", "HWND", "HANDLE", "HMONITOR", NULL};
    for (int i = 0; winh[i]; i++) add(winh[i], K_WINH);
    /* the video headers first (their types are used in the core one), then core, then Windows */
    for (int i = 5; i < argc; i++) read_header((char *)read_file(argv[i], NULL), 0, 0);
    read_header((char *)read_file(argv[3], NULL), 1, 0);
    read_header((char *)read_file(argv[4], NULL), 0, 1);
    if (ncmds < 500 || nst < 500) die("only %d commands and %d structure types found", ncmds, nst);
    classify_structs();

    P("/*\n * Made by tools/vkgen32.c from the Vulkan headers in user/w64/inc; do not edit.\n");
    P(" * The 32-bit side of vulkan-1.dll: see tools/vkgen32.c and user/w64/vulkan32.c.\n */\n");
    P("#include \"vk32.h\"\n\n#pragma GCC diagnostic ignored \"-Wunused-function\"\n");
    P("#pragma GCC diagnostic ignored \"-Wunused-variable\"\n#pragma GCC diagnostic ignored \"-Wunused-but-set-variable\"\n");
    P("#pragma GCC diagnostic ignored \"-Wdiscarded-qualifiers\"\n\n");
    /* mirrors, in the headers' order (a member's type comes before it) */
    int nconv = 0, nbad = 0;
    for (int i = 0; i < ntypes; i++) {
        struct type *t = &types[i];
        if (!convertible(t)) {
            if (t->k == K_STRUCT && t->bad && !t->alias) nbad++;
            continue;
        }
        nconv++;
        P("struct %s_32 {\n", t->name);
        for (int k = 0; k < t->nm; k++) mirror_member(&t->m[k]);
        P("};\n");
    }
    P("\nstatic const void *in_chain(struct cv *cv, uint32_t p);\nstatic void out_chain(uint32_t p, const void *c);\n");
    for (int i = 0; i < ntypes; i++) {
        struct type *t = &types[i];
        if (!convertible(t)) continue;
        P("static void in_%s(struct cv *, %s *, const struct %s_32 *);\n", t->name, t->name, t->name);
        P("static %s *in_n_%s(struct cv *, const struct %s_32 *, uint32_t);\n", t->name, t->name, t->name);
        P("static void out_%s(struct %s_32 *, const %s *);\n", t->name, t->name, t->name);
        P("static void out_n_%s(struct %s_32 *, const %s *, uint32_t);\n", t->name, t->name, t->name);
    }
    for (int i = 0; i < ntypes; i++)
        if (convertible(&types[i])) write_in(&types[i]), write_out(&types[i]);
    /* chains */
    P("\nstatic const void *in_chain(struct cv *cv, uint32_t p)\n{\n    while (p) {\n        const uint32_t *h = P32(p);\n");
    P("        switch (h[0]) {\n");
    int nchain = 0;
    for (int i = 0; i < ntypes; i++) {
        struct type *t = &types[i];
        if (!convertible(t) || !t->stype || t->pfn) continue;
        nchain++;
        P("        case %s: { %s *d = cv_alloc(cv, sizeof *d); in_%s(cv, d, (const void *)h); return d; }\n", t->stype,
          t->name, t->name);
    }
    P("        default: break;\n        }\n        vk32_skipped(h[0]);\n        p = h[1];\n    }\n    return NULL;\n}\n");
    P("\nstatic void out_chain(uint32_t p, const void *c)\n{\n    for (; p; p = ((const uint32_t *)P32(p))[1]) {\n");
    P("        const VkBaseOutStructure *e = c;\n        while (e && (uint32_t)e->sType != ((const uint32_t *)P32(p))[0]) e = e->pNext;\n");
    P("        if (!e) continue;\n        switch (e->sType) {\n");
    for (int i = 0; i < ntypes; i++) {
        struct type *t = &types[i];
        if (!convertible(t) || !t->stype || t->pfn) continue;
        P("        case %s: out_%s((void *)P32(p), (const void *)e); break;\n", t->stype, t->name);
    }
    P("        default: break;\n        }\n    }\n}\n");
    /* commands */
    struct buf table = {0}, def = {0};
    buf_printf(&def, "; Made by tools/vkgen32.c: vulkan-1.dll for 32-bit programs (stdcall)\nLIBRARY vulkan-1.dll\nEXPORTS\n");
    for (int i = 0; i < ncmds; i++)
        if (!in(cmds[i].name, OWN)) write_cmd(&cmds[i], &table, &def);
    buf_printf(&def, "    vkGetInstanceProcAddr@8\n    vkGetDeviceProcAddr@8\n");
    P("\nconst struct vk32_cmd vk32_cmds[] = {\n%s    {NULL, NULL, 0},\n};\n", table.data ? (char *)table.data : "");
    /* extensions with a command not written */
    P("\nconst char *const vk32_hidden_exts[] = {\n");
    int nhidden = 0, nok = 0;
    for (int i = 0; i < ncmds; i++) {
        if (cmds[i].ok || in(cmds[i].name, OWN)) {
            nok++;
            continue;
        }
        if (!cmds[i].ext) die("%s, a core command, cannot be converted", cmds[i].name);
        bool seen = false;
        for (int j = 0; j < i; j++)
            if (!cmds[j].ok && !in(cmds[j].name, OWN) && cmds[j].ext && !strcmp(cmds[j].ext, cmds[i].ext)) seen = true;
        if (!seen) P("    \"%s\",\n", cmds[i].ext), nhidden++;
    }
    P("    NULL,\n};\n");
    write_file_if_changed(argv[1], o.data, o.len);
    write_file_if_changed(argv[2], def.data, def.len);
    fprintf(stderr, "vkgen32: %d of %d commands, %d structures converted (%d cannot be, %d in chains), %d extensions hidden\n",
            nok, ncmds, nconv, nbad, nchain, nhidden);
    return 0;
}
