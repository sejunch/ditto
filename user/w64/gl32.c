/*
 * gl32.c: opengl32.dll and glu32.dll for 32-bit Windows programs.
 *
 * The OpenGL itself is gl.c's: a 32-bit program's calls come through
 * pe32.c's call layer, which converts each one's stdcall arguments by
 * its signature (floats and doubles into the xmm registers the 64-bit
 * functions read) and calls the 64-bit function.  The signatures are
 * gl32sig.h's, which tools/glheaders.c writes from gl.c's own
 * definitions, so every function gl.c exports, and every one
 * wglGetProcAddress gives, has one.  What cannot be passed on as it is
 * is here:
 *
 *   - contexts (HGLRC) and quadrics are 64-bit objects; a 32-bit program
 *     holds a small number standing for each;
 *   - strings gl.c keeps (glGetString, gluErrorString,
 *     wglGetExtensionsString) are copied below 4 GiB once;
 *   - wglGetProcAddress gives a 32-bit stub for the extension's function,
 *     made once a name;
 *   - pointers written back (glGetPointerv, glGetBufferPointerv) are
 *     4 bytes, and buffer objects keep their bytes below 4 GiB, so that
 *     glMapBuffer's address is one the program can use.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pe32.h"
#include "w64.h"

#define W __attribute__((ms_abi))

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);

/* gl.c */
extern void *(*gl_buf_alloc)(size_t n);
extern void (*gl_buf_free)(void *p);
void *gl_ext_proc(const char *name, const char **fn_name);
WINAPI HANDLE opengl32_wglCreateContext(HANDLE dc);
WINAPI HANDLE opengl32_wglCreateLayerContext(HANDLE dc, int layer);
WINAPI BOOL opengl32_wglMakeCurrent(HANDLE dc, HANDLE ctx);
WINAPI BOOL opengl32_wglDeleteContext(HANDLE ctx);
WINAPI HANDLE opengl32_wglGetCurrentContext(void);
WINAPI HANDLE opengl32_wglGetCurrentDC(void);
WINAPI BOOL opengl32_wglShareLists(HANDLE a, HANDLE b);
WINAPI BOOL opengl32_wglCopyContext(HANDLE a, HANDLE b, UINT mask);
WINAPI const uint8_t *opengl32_glGetString(uint32_t name);
WINAPI const uint8_t *glu32_gluErrorString(uint32_t e);
WINAPI const uint8_t *glu32_gluGetString(uint32_t name);
WINAPI void *glu32_gluNewQuadric(void);
WINAPI void glu32_gluDeleteQuadric(void *q);
WINAPI void glu32_gluQuadricNormals(void *q, uint32_t n);
WINAPI void glu32_gluQuadricTexture(void *q, uint8_t t);
WINAPI void glu32_gluQuadricOrientation(void *q, uint32_t o);
WINAPI void glu32_gluQuadricDrawStyle(void *q, uint32_t d);
WINAPI void glu32_gluCylinder(void *q, double base, double top, double height, int32_t slices, int32_t stacks);
WINAPI void glu32_gluSphere(void *q, double radius, int32_t slices, int32_t stacks);
WINAPI void glu32_gluPartialDisk(void *q, double inner, double outer, int32_t slices, int32_t loops, double start,
                                 double sweep);
WINAPI void glu32_gluDisk(void *q, double inner, double outer, int32_t slices, int32_t loops);

static HANDLE h(uint64_t v) { return (HANDLE)(intptr_t)(int32_t)(uint32_t)v; }   /* a handle, sign-extended */

/* ---- contexts and quadrics: a number below 4 GiB for each ---- */

#define NOBJ 256
#define OBJ_BASE 0x6c000010u
enum { OBJ_CTX = 1, OBJ_QUADRIC };
static struct { void *p; int kind; } objs[NOBJ];
static pthread_mutex_t obj_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t obj_add(void *p, int kind)
{
    if (!p) return 0;
    pthread_mutex_lock(&obj_lock);
    for (int i = 0; i < NOBJ; i++)
        if (!objs[i].p) {
            objs[i].p = p, objs[i].kind = kind;
            pthread_mutex_unlock(&obj_lock);
            return OBJ_BASE + 16u * (uint32_t)i;
        }
    pthread_mutex_unlock(&obj_lock);
    return 0;
}

static int obj_index(uint64_t v, int kind)
{
    uint32_t n = (uint32_t)v;
    if (n < OBJ_BASE || (n - OBJ_BASE) % 16 || (n - OBJ_BASE) / 16 >= NOBJ) return -1;
    int i = (int)((n - OBJ_BASE) / 16);
    return objs[i].p && objs[i].kind == kind ? i : -1;
}

static void *obj(uint64_t v, int kind)
{
    pthread_mutex_lock(&obj_lock);
    int i = obj_index(v, kind);
    void *p = i < 0 ? NULL : objs[i].p;
    pthread_mutex_unlock(&obj_lock);
    return p;
}

static uint32_t obj_number(void *p)
{
    if (!p) return 0;
    pthread_mutex_lock(&obj_lock);
    uint32_t r = 0;
    for (int i = 0; i < NOBJ && !r; i++)
        if (objs[i].p == p) r = OBJ_BASE + 16u * (uint32_t)i;
    pthread_mutex_unlock(&obj_lock);
    return r;
}

static void obj_drop(uint64_t v, int kind)
{
    pthread_mutex_lock(&obj_lock);
    int i = obj_index(v, kind);
    if (i >= 0) objs[i].p = NULL, objs[i].kind = 0;
    pthread_mutex_unlock(&obj_lock);
}

/* ---- wgl ---- */

static void *low_alloc(size_t n) { return h32_alloc(n, 0); }

static uint32_t new_context(HANDLE c)
{
    gl_buf_alloc = low_alloc;           /* a 32-bit program's buffers: below 4 GiB, before it makes any */
    gl_buf_free = h32_free;
    uint32_t n = obj_add(c, OBJ_CTX);
    if (c && !n) opengl32_wglDeleteContext(c);
    return n;
}

static uint32_t W wgl_CreateContext(uint64_t dc) { return new_context(opengl32_wglCreateContext(h(dc))); }

static uint32_t W wgl_CreateLayerContext(uint64_t dc, uint64_t layer)
{
    return new_context(opengl32_wglCreateLayerContext(h(dc), (int)layer));
}

static uint32_t W wgl_MakeCurrent(uint64_t dc, uint64_t ctx)
{
    void *c = NULL;
    if ((uint32_t)ctx && !(c = obj(ctx, OBJ_CTX))) return 0;
    return (uint32_t)opengl32_wglMakeCurrent(h(dc), c);
}

static uint32_t W wgl_DeleteContext(uint64_t ctx)
{
    void *c = obj(ctx, OBJ_CTX);
    if (!c || !opengl32_wglDeleteContext(c)) return 0;
    obj_drop(ctx, OBJ_CTX);
    return 1;
}

static uint32_t W wgl_GetCurrentContext(void) { return obj_number(opengl32_wglGetCurrentContext()); }
static uint32_t W wgl_GetCurrentDC(void) { return (uint32_t)(uintptr_t)opengl32_wglGetCurrentDC(); }

static uint32_t W wgl_ShareLists(uint64_t a, uint64_t b)
{
    void *x = obj(a, OBJ_CTX), *y = obj(b, OBJ_CTX);
    return x && y ? (uint32_t)opengl32_wglShareLists(x, y) : 0;
}

static uint32_t W wgl_CopyContext(uint64_t a, uint64_t b, uint64_t mask)
{
    void *x = obj(a, OBJ_CTX), *y = obj(b, OBJ_CTX);
    return x && y ? (uint32_t)opengl32_wglCopyContext(x, y, (UINT)mask) : 0;
}

/* ---- strings gl.c keeps: a copy below 4 GiB, made once ---- */

static pthread_mutex_t str_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { const void *from; uint32_t at; } strs[64];

static uint32_t low_string(const void *s)
{
    if (!s) return 0;
    if (!((uintptr_t)s >> 32)) return (uint32_t)(uintptr_t)s;
    pthread_mutex_lock(&str_lock);
    uint32_t r = 0;
    int i = 0;
    for (; i < 64 && strs[i].from; i++)
        if (strs[i].from == s) r = strs[i].at;
    if (!r && i < 64) {
        size_t n = strlen(s) + 1;
        char *c = h32_alloc(n, 0);
        if (c) {
            memcpy(c, s, n);
            strs[i].from = s, strs[i].at = r = (uint32_t)(uintptr_t)c;
        }
    }
    pthread_mutex_unlock(&str_lock);
    return r;
}

static uint32_t W gl_GetString(uint64_t name) { return low_string(opengl32_glGetString((uint32_t)name)); }
static uint32_t W glu_ErrorString(uint64_t e) { return low_string(glu32_gluErrorString((uint32_t)e)); }
static uint32_t W glu_GetString(uint64_t name) { return low_string(glu32_gluGetString((uint32_t)name)); }

static uint32_t W wgl_GetExtensionsStringARB(uint64_t dc)
{
    const char *fn;
    void *f = gl_ext_proc("wglGetExtensionsStringARB", &fn);
    return f ? low_string(((const char *(WINAPI *)(HANDLE))f)(h(dc))) : 0;
}

static uint32_t W wgl_GetExtensionsStringEXT(void)
{
    const char *fn;
    void *f = gl_ext_proc("wglGetExtensionsStringEXT", &fn);
    return f ? low_string(((const char *(WINAPI *)(void))f)()) : 0;
}

static uint32_t W nothing0(void) { return 0; }
static uint32_t W nothing1(uint64_t a) { return 0; }

/* ---- glu's quadrics ---- */

static uint32_t W glu_NewQuadric(void)
{
    void *q = glu32_gluNewQuadric();
    uint32_t n = obj_add(q, OBJ_QUADRIC);
    if (q && !n) glu32_gluDeleteQuadric(q);
    return n;
}

static uint32_t W glu_DeleteQuadric(uint64_t q)
{
    void *p = obj(q, OBJ_QUADRIC);
    if (p) {
        obj_drop(q, OBJ_QUADRIC);
        glu32_gluDeleteQuadric(p);
    }
    return 0;
}

#define QF(name, T) static uint32_t W glu_##name(uint64_t q, uint64_t v) { glu32_glu##name(obj(q, OBJ_QUADRIC), (T)v); return 0; }
QF(QuadricNormals, uint32_t)
QF(QuadricTexture, uint8_t)
QF(QuadricOrientation, uint32_t)
QF(QuadricDrawStyle, uint32_t)
#undef QF

/* each needs its quadric; gl.c's functions do nothing with NULL */
static void W glu_Cylinder(uint64_t q, double base, double top, double height, int32_t slices, int32_t stacks)
{
    void *p = obj(q, OBJ_QUADRIC);
    if (p) glu32_gluCylinder(p, base, top, height, slices, stacks);
}

static void W glu_Sphere(uint64_t q, double radius, int32_t slices, int32_t stacks)
{
    void *p = obj(q, OBJ_QUADRIC);
    if (p) glu32_gluSphere(p, radius, slices, stacks);
}

static void W glu_PartialDisk(uint64_t q, double inner, double outer, int32_t slices, int32_t loops, double start,
                              double sweep)
{
    void *p = obj(q, OBJ_QUADRIC);
    if (p) glu32_gluPartialDisk(p, inner, outer, slices, loops, start, sweep);
}

static void W glu_Disk(uint64_t q, double inner, double outer, int32_t slices, int32_t loops)
{
    void *p = obj(q, OBJ_QUADRIC);
    if (p) glu32_gluDisk(p, inner, outer, slices, loops);
}

/* ---- the signatures ---- */

static const struct gsig {
    const char *name, *sig;
    int ret;                            /* 1 a pointer or handle, 2 nothing, 0 a value */
} gsigs[] = {
#include "gl32sig.h"
};

static uint32_t W wgl_GetProcAddress(uint64_t name);

/* what differs from gl32sig.h: a function of this file's (fn), or gl.c's
 * own with another signature (fn NULL; a pointer it returns is below
 * 4 GiB) */
static const struct {
    const char *name, *sig;
    void *fn;
} own[] = {
    { "wglCreateContext", "h", (void *)wgl_CreateContext },
    { "wglCreateLayerContext", "hi", (void *)wgl_CreateLayerContext },
    { "wglMakeCurrent", "hu", (void *)wgl_MakeCurrent },
    { "wglDeleteContext", "u", (void *)wgl_DeleteContext },
    { "wglGetCurrentContext", "", (void *)wgl_GetCurrentContext },
    { "wglGetCurrentDC", "", (void *)wgl_GetCurrentDC },
    { "wglShareLists", "uu", (void *)wgl_ShareLists },
    { "wglCopyContext", "uuu", (void *)wgl_CopyContext },
    { "wglGetProcAddress", "p", (void *)wgl_GetProcAddress },
    { "wglGetDefaultProcAddress", "p", (void *)nothing1 },
    { "wglGetExtensionsStringARB", "h", (void *)wgl_GetExtensionsStringARB },
    { "wglGetExtensionsStringEXT", "", (void *)wgl_GetExtensionsStringEXT },
    { "glGetString", "u", (void *)gl_GetString },
    { "glGetPointerv", "uo", NULL },
    { "glGetPointervEXT", "uo", NULL },
    { "glMapBuffer", "uu", NULL },
    { "glGetBufferPointerv", "uuo", NULL },
    { "gluErrorString", "u", (void *)glu_ErrorString },
    { "gluGetString", "u", (void *)glu_GetString },
    { "gluNewQuadric", "", (void *)glu_NewQuadric },
    { "gluDeleteQuadric", "u", (void *)glu_DeleteQuadric },
    { "gluQuadricNormals", "uu", (void *)glu_QuadricNormals },
    { "gluQuadricTexture", "uu", (void *)glu_QuadricTexture },
    { "gluQuadricOrientation", "uu", (void *)glu_QuadricOrientation },
    { "gluQuadricDrawStyle", "uu", (void *)glu_QuadricDrawStyle },
    { "gluCylinder", "udddii", (void *)glu_Cylinder },
    { "gluSphere", "udii", (void *)glu_Sphere },
    { "gluPartialDisk", "uddiidd", (void *)glu_PartialDisk },
    { "gluDisk", "uddii", (void *)glu_Disk },
    { "gluNewTess", "", (void *)nothing0 },                 /* gl.c has no tessellator: NULL, as there */
    { "gluNewNurbsRenderer", "", (void *)nothing0 },
};

static const struct gsig *gen_sig(const char *name)
{
    size_t lo = 0, hi = sizeof gsigs / sizeof *gsigs;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(name, gsigs[mid].name);
        if (!c) return &gsigs[mid];
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

const char *gl32_sig(const char *name, void **fn)
{
    if (fn) *fn = NULL;
    if (!((name[0] == 'g' && name[1] == 'l') || (name[0] == 'w' && name[1] == 'g' && name[2] == 'l'))) return NULL;
    for (size_t i = 0; i < sizeof own / sizeof *own; i++)
        if (!strcmp(own[i].name, name)) {
            if (fn) *fn = own[i].fn;
            return own[i].sig;
        }
    const struct gsig *s = gen_sig(name);
    return s && s->ret != 1 ? s->sig : NULL;    /* a pointer returned that nothing here converts: none */
}

/* ---- calls that may wait: pe32.c's ring ----
 *
 * A call that returns nothing, takes its arguments by value (or one
 * array of a size its name or its pname gives, last) and reads nothing of the
 * program's memory later may be kept in the calling thread's ring and
 * made at the next call into winrun that is not one of these (glEnd too
 * waits: a glGetError, a swap, a glReadPixels, any other DLL's call, or
 * a full ring comes first).  The calls are made in their order, by the
 * same thread with the same context current, so the program sees what
 * it would have; what an array held is copied when the call is made.
 * Not kept: what reads the program's vertex arrays (glDrawArrays,
 * glArrayElement, glLockArraysEXT), glFlush and glFinish, and what this
 * file does itself. */

/* the bytes of the array a vector call (glVertex3fv, glMultiTexCoord2fvARB,
 * glLoadMatrixd...) reads, from its name; 0 for any other */
static int vector_bytes(const char *name)
{
    if (!strcmp(name, "glEdgeFlagv")) return 1;     /* one GLboolean */
    size_t n = strlen(name);
    if (n > 3 && (!strcmp(name + n - 3, "ARB") || !strcmp(name + n - 3, "EXT"))) n -= 3;
    if (n < 4) return 0;
    static const struct { const char *pre; int count; } vec[] = {
        { "glVertex", 0 }, { "glColor", 0 }, { "glSecondaryColor", 0 }, { "glNormal", 0 }, { "glTexCoord", 0 },
        { "glMultiTexCoord", 0 }, { "glRasterPos", 0 }, { "glWindowPos", 0 }, { "glEvalCoord", 0 },
        { "glIndex", 1 }, { "glFogCoord", 1 }, { "glLoadMatrix", 16 }, { "glMultMatrix", 16 },
        { "glLoadTransposeMatrix", 16 }, { "glMultTransposeMatrix", 16 },
    };
    for (size_t i = 0; i < sizeof vec / sizeof *vec; i++) {
        size_t k = strlen(vec[i].pre);
        if (n <= k || strncmp(name, vec[i].pre, k)) continue;
        const char *p = name + k, *end = name + n;   /* the count (if any), the type, then v (but for a matrix) */
        int count = vec[i].count;
        if (end[-1] == 'v') end--;
        else if (count != 16) return 0;
        if (!count) {
            if (*p < '1' || *p > '4') return 0;
            count = *p++ - '0';
        }
        size_t t = (size_t)(end - p);
        int size = t == 1 && (*p == 'b') ? 1 : t == 2 && !strncmp(p, "ub", 2) ? 1 : t == 1 && *p == 's' ? 2 :
                   t == 2 && !strncmp(p, "us", 2) ? 2 : t == 1 && (*p == 'i' || *p == 'f') ? 4 :
                   t == 2 && !strncmp(p, "ui", 2) ? 4 : t == 1 && *p == 'd' ? 8 : 0;
        return size * count;
    }
    return 0;
}

/* The vector calls whose array's size their pname gives (glLightfv,
 * glMaterialiv, glTexGendv...): each pname gl.c knows and how many values
 * it reads of the array for it.  A pname not listed (a wrong one, or
 * GL_COLOR_INDEXES, which gl.c refuses) is not kept: the call crosses, so
 * its error comes where it would.  Families in the order gl32_pnames
 * numbers them; 0 ends a list. */
static const uint16_t pn_material[] = { 0x1200, 4, 0x1201, 4, 0x1202, 4, 0x1600, 4, 0x1601, 1, 0x1602, 4, 0 };
static const uint16_t pn_light[] = { 0x1200, 4, 0x1201, 4, 0x1202, 4, 0x1203, 4, 0x1204, 3, 0x1205, 1,
                                     0x1206, 1, 0x1207, 1, 0x1208, 1, 0x1209, 1, 0 };
static const uint16_t pn_light_model[] = { 0xB51, 1, 0xB52, 1, 0xB53, 4, 0x81F8, 1, 0 };
static const uint16_t pn_fog[] = { 0xB61, 1, 0xB62, 1, 0xB63, 1, 0xB64, 1, 0xB65, 1, 0xB66, 4, 0x8450, 1, 0 };
static const uint16_t pn_tex_env[] = { 0x2200, 1, 0x2201, 4, 0x8501, 1, 0x8571, 1, 0x8572, 1, 0x8573, 1, 0xD1C, 1,
                                       0x8580, 1, 0x8581, 1, 0x8582, 1, 0x8588, 1, 0x8589, 1, 0x858A, 1,
                                       0x8590, 1, 0x8591, 1, 0x8592, 1, 0x8598, 1, 0x8599, 1, 0x859A, 1, 0 };
static const uint16_t pn_tex_param[] = { 0x2800, 1, 0x2801, 1, 0x2802, 1, 0x2803, 1, 0x8072, 1, 0x884B, 1,
                                         0x884C, 1, 0x884D, 1, 0x8191, 1, 0x1004, 4, 0x813A, 1, 0x813B, 1,
                                         0x813C, 1, 0x813D, 1, 0x8501, 1, 0x8066, 1, 0x84FE, 1, 0 };
static const uint16_t pn_tex_gen[] = { 0x2500, 1, 0x2501, 4, 0x2502, 4, 0 };
static const struct { const char *name; const uint16_t *pn; } pname_calls[] = {
    { "glMaterial", pn_material }, { "glLightModel", pn_light_model }, { "glLight", pn_light }, { "glFog", pn_fog },
    { "glTexEnv", pn_tex_env }, { "glTexParameter", pn_tex_param }, { "glTexGen", pn_tex_gen },
};

/* table k (1 to GL32_PNAME_TABLES - 1) for pe32.c's stubs: pname, bytes,
 * ... 0, for family (k - 1) / 2 of the list above with 4-byte values (k
 * odd) or 8-byte ones (k even), an empty one past the last; the number
 * of words written */
int gl32_pnames(unsigned k, uint32_t *out, int max)
{
    unsigned f = (k - 1) / 2;
    static const uint16_t none[] = { 0 };
    if (max < 1) return 0;
    int n = 0, size = k & 1 ? 4 : 8;
    for (const uint16_t *p = !k || f >= sizeof pname_calls / sizeof *pname_calls ? none : pname_calls[f].pn; *p && n + 3 <= max; p += 2)
        out[n++] = p[0], out[n++] = (uint32_t)(p[1] * size);
    out[n++] = 0;
    return n;
}

/* the table (as gl32_pnames numbers them) of a call whose array's size its
 * pname gives, the argument before it; 0 for any other */
static unsigned pname_table(const char *name)
{
    size_t n = strlen(name);
    if (n < 3 || name[n - 1] != 'v') return 0;
    char t = name[n - 2];
    if (t != 'f' && t != 'i' && t != 'd') return 0;
    for (size_t i = 0; i < sizeof pname_calls / sizeof *pname_calls; i++) {
        size_t k = strlen(pname_calls[i].name);
        if (k + 2 != n || strncmp(name, pname_calls[i].name, k)) continue;
        if (t == 'd' && pname_calls[i].pn != pn_tex_gen) return 0;
        return (unsigned)(2 * i + (t == 'd' ? 2 : 1));
    }
    return 0;
}

uint32_t gl32_batch(const char *name, const char *sig)
{
    if (name[0] != 'g' || name[1] != 'l' || !sig) return 0;
    for (size_t i = 0; i < sizeof own / sizeof *own; i++)
        if (!strcmp(own[i].name, name)) return 0;
    static const char *const never[] = { "glFlush", "glFinish", "glDrawArrays", "glDrawArraysEXT", "glArrayElement",
                                         "glArrayElementEXT", "glLockArraysEXT", "glUnlockArraysEXT" };
    for (size_t i = 0; i < sizeof never / sizeof *never; i++)
        if (!strcmp(never[i], name)) return 0;
    const struct gsig *s = gen_sig(name);
    if (!s || s->ret != 2 || strcmp(s->sig, sig)) return 0;
    unsigned words = 0, array = 0, table = 0;
    for (const char *c = sig; *c; c++)
        if (*c == 'd') words += 2;
        else if (*c == 'u' || *c == 'i' || *c == 'f') words++;
        else if (*c == 'p' && !c[1] && (array = (unsigned)vector_bytes(name))) words++;
        else if (*c == 'p' && !c[1] && c > sig && c[-1] == 'u' && (table = pname_table(name))) {
            words++;
            array = table & 1 ? 16 : 32;        /* room for the most a pname takes: four values */
        } else return 0;
    unsigned keep = 4 * words + ((array + 3) & ~3u);
    if (keep > 252) return 0;
    /* a pname's call: the stub finds its array's bytes in the table (none given here) */
    return table ? words | keep << 8 | table << GL32_PNAME_SHIFT : words | keep << 8 | array << 16;
}

/* ---- wglGetProcAddress: a 32-bit stub for each name, made once ---- */

static pthread_mutex_t proc_lock = PTHREAD_MUTEX_INITIALIZER;
static struct proc32 {
    char *name;
    uint32_t at;
} *procs;
static int nprocs;

static uint32_t W wgl_GetProcAddress(uint64_t name64)
{
    const char *name = (const char *)(uintptr_t)(uint32_t)name64;
    if (!name || (uintptr_t)name < 0x10000) return 0;
    pthread_mutex_lock(&proc_lock);
    for (int i = 0; i < nprocs; i++)
        if (!strcmp(procs[i].name, name)) {
            uint32_t r = procs[i].at;
            pthread_mutex_unlock(&proc_lock);
            return r;
        }
    uint32_t at = 0;
    const char *fn_name = NULL;
    void *fn = gl_ext_proc(name, &fn_name);
    if (fn) {
        void *mine = NULL;
        const char *sig = gl32_sig(name, &mine);       /* this file's own (by the name asked) first */
        if (!sig || !mine) {
            sig = gl32_sig(fn_name, &mine);            /* else the signature of the function behind it */
            mine = NULL;
        }
        if (sig) {
            char *keep = strdup(name);
            struct proc32 *more = keep ? realloc(procs, (size_t)(nprocs + 1) * sizeof *more) : NULL;
            if (more) {
                procs = more;
                at = pe32_stub(keep, sig, mine ? mine : fn);
                if (at) procs[nprocs++] = (struct proc32){ keep, at };
                else free(keep);
            } else free(keep);
        } else
            fprintf(stderr, "winrun: wglGetProcAddress(\"%s\"): 32비트로 넘기는 법을 모릅니다\n", name);
    }
    pthread_mutex_unlock(&proc_lock);
    return at;
}
