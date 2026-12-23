/*
 * glsltest: draws the same GLSL programs with gl.c's compiler (glslrun,
 * built for the host) and with Mesa's llvmpipe, and compares every pixel.
 *
 *   LIBGL_ALWAYS_SOFTWARE=1 xvfb-run -a glsltest GLSLRUN [NAME...]
 *
 * Each case is one triangle covering the whole picture; uv runs 0..1 over
 * it.  The exit status is 0 when every case matches.
 *
 * Mesa is reached through GLX on the X server (Xvfb): libX11 and libGL are
 * opened at run time, so building this needs no GL headers; the entry
 * points past OpenGL 1.1 come from glXGetProcAddress.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define W 32
#define H 32

/* ---- the cases ---- */

struct vals {
    const char *name;
    int n;
    const double *v;
};

struct tex {
    int unit, w, h, linear;
    double *px;                 /* w*h*4, made by checker() */
};

struct glcase {
    const char *name, *vs, *fs;
    struct vals uniforms[8];
    struct tex textures[2];
    int ntex;
};

#define V(...) ((const double[]){__VA_ARGS__})
#define N(...) (int)(sizeof((const double[]){__VA_ARGS__}) / sizeof(double)), V(__VA_ARGS__)

static const char *const VS = "\n"
                              "attribute vec4 pos;\n"
                              "attribute vec2 uv;\n"
                              "varying vec2 v;\n"
                              "void main() { v = uv; gl_Position = pos; }\n";

/* the attributes: the one triangle and its uv */
static const struct vals ATTRS[] = {
    {"pos", 4, V(-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1)},
    {"uv", 2, V(0, 0, 2, 0, 0, 2)},
};
#define NATTRS 2

static double *checker(int w, int h)
{
    double *px = xmalloc(sizeof *px * w * h * 4), *p = px;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            *p++ = (double)x / (w - 1);
            *p++ = (double)y / (h - 1);
            *p++ = ((x ^ y) & 1) * 1.0;
            *p++ = 0.5 + 0.5 * sin(x + y);
        }
    return px;
}

static struct glcase CASES[] = {
    {.name = "flat", .fs = "void main() { gl_FragColor = vec4(0.25, 0.5, 0.75, 1.0); }"},
    {.name = "varying", .fs = "varying vec2 v; void main() { gl_FragColor = vec4(v, v.x * v.y, 1.0); }"},
    {.name = "swizzle", .fs =
     "varying vec2 v;\n"
     "void main() { vec4 a = vec4(v, 1.0 - v); a.wx = a.yz; vec3 b = a.zyx; b.yz *= 0.5;\n"
     "  gl_FragColor = vec4(b, a.w); }"},
    {.name = "math", .fs =
     "varying vec2 v;\n"
     "void main() { float x = v.x * 6.0 - 3.0, y = v.y * 2.0 - 1.0;\n"
     "  gl_FragColor = vec4(sin(x) * 0.5 + 0.5, cos(y * 3.0), fract(x * 1.7) + abs(y),\n"
     "                      clamp(exp2(y) - log(v.x + 0.5), -1.0, 2.0)); }"},
    {.name = "builtins", .fs =
     "varying vec2 v;\n"
     "void main() { vec3 n = normalize(vec3(v - 0.5, 0.3)); vec3 r = reflect(vec3(0.0, 0.0, -1.0), n);\n"
     "  float s = smoothstep(0.2, 0.8, v.x) + step(0.5, v.y);\n"
     "  gl_FragColor = vec4(r.xy, s, mix(length(n), distance(v, vec2(0.3)), 0.25) + dot(n, r)); }"},
    {.name = "matrix", .fs =
     "varying vec2 v; uniform mat4 m; uniform mat3 n;\n"
     "void main() { vec4 p = m * vec4(v, 0.5, 1.0); vec3 q = vec3(v, 1.0) * n;\n"
     "  mat2 t = mat2(v.x, v.y, -v.y, v.x); vec2 r = t * vec2(0.3, 0.7);\n"
     "  gl_FragColor = vec4(p.x + q.y, p.y * q.z, r); }",
     .uniforms = {{"m", N(1, .2, 0, 0, -.3, .9, 0, 0, 0, 0, 1, 0, .1, .2, 0, 1)}, {"n", N(.5, .1, 0, .2, .7, .1, 0, .3, 1)}}},
    {.name = "if", .fs =
     "varying vec2 v;\n"
     "void main() { vec4 c = vec4(0.0);\n"
     "  if (v.x > 0.5) { c.r = 1.0; if (v.y < 0.3) c.g = 0.5; else c.b = v.y; }\n"
     "  else c = vec4(v, 0.2, 1.0);\n"
     "  gl_FragColor = c; }"},
    {.name = "loop_unrolled", .fs =
     "varying vec2 v;\n"
     "void main() { float s = 0.0; for (int i = 0; i < 8; i++) s += v.x * float(i) * 0.03;\n"
     "  vec4 c = vec4(s); for (int k = 3; k > 0; --k) c.g -= 0.1 * float(k) * v.y;\n"
     "  gl_FragColor = c; }"},
    {.name = "loop_dynamic", .fs =
     "varying vec2 v; uniform int n;\n"
     "void main() { float s = 0.0; int i = 0;\n"
     "  while (float(i) < v.x * 10.0) { s += 0.05; i++; }\n"
     "  for (int k = 0; k < n; k++) s += v.y * 0.1;\n"
     "  gl_FragColor = vec4(s, float(i) * 0.1, 0.0, 1.0); }",
     .uniforms = {{"n", N(3)}}},
    {.name = "break_continue", .fs =
     "varying vec2 v;\n"
     "void main() { float s = 0.0;\n"
     "  for (int i = 0; i < 20; i++) {\n"
     "    if (float(i) > v.x * 20.0) break;\n"
     "    if (i - (i / 2) * 2 == 1) continue;\n"
     "    s += 0.04;\n"
     "  }\n"
     "  int j = 0; float t = 0.0;\n"
     "  do { t += v.y; j++; if (t > 1.0) break; } while (j < 10);\n"
     "  gl_FragColor = vec4(s, t * 0.3, float(j) * 0.1, 1.0); }"},
    {.name = "functions", .fs =
     "varying vec2 v;\n"
     "float sq(float x) { return x * x; }\n"
     "vec2 f(vec2 a, out float o, inout float io) { o = a.x + a.y; io *= 2.0; return a.yx * 0.5; }\n"
     "float early(float x) { if (x > 0.5) return 1.0; if (x > 0.25) return 0.5; return x; }\n"
     "void main() { float o, io = v.y; vec2 r = f(v, o, io);\n"
     "  gl_FragColor = vec4(sq(r.x) + early(v.x), o * 0.5, io * 0.25, early(v.y)); }"},
    {.name = "loop_return", .fs =
     "varying vec2 v;\n"
     "float find(float x) { for (int i = 0; i < 16; i++) { if (float(i) * 0.0625 >= x) return float(i) * 0.05; } "
     "return -1.0; }\n"
     "float find2(float x) { float k = 0.0; while (true) { k += 0.1; if (k > x) return k; } return 0.0; }\n"
     "void main() { gl_FragColor = vec4(find(v.x), find2(v.y), find(v.y * 0.5), 1.0); }"},
    {.name = "discard", .fs =
     "varying vec2 v;\n"
     "void main() { if (v.x + v.y > 1.2) discard; gl_FragColor = vec4(v, 0.0, 1.0); }"},
    {.name = "arrays", .fs =
     "varying vec2 v; uniform vec4 pal[4]; uniform float w[3];\n"
     "void main() { float a[5]; for (int i = 0; i < 5; i++) a[i] = float(i) * v.x;\n"
     "  int k = int(v.y * 4.99); a[k] += 1.0; int j = int(v.x * 3.99);\n"
     "  vec4 c = pal[j]; float s = a[0] + a[1] + a[2] + a[3] + a[4];\n"
     "  gl_FragColor = vec4(c.rgb * w[int(v.y * 2.99)], s * 0.1); }",
     .uniforms = {{"pal", N(1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, .5, .5, .5, 1)}, {"w", N(.2, .6, 1.0)}}},
    {.name = "const_arrays", .fs =
     "#version 120\n"
     "varying vec2 v;\n"
     "const float k[4] = float[4](0.1, 0.4, 0.7, 0.9);\n"
     "void main() { int i = int(v.x * 3.99); vec3 m[2]; m[0] = vec3(v, 0.1); m[1] = vec3(0.5);\n"
     "  gl_FragColor = vec4(k[i], m[int(v.y * 1.99)].xy, k[3]); }"},
    {.name = "structs", .fs =
     "varying vec2 v;\n"
     "struct L { vec3 color; float power; };\n"
     "uniform L lights[2];\n"
     "struct P { vec2 at; L l; };\n"
     "void main() { P p = P(v, L(vec3(v.x), 0.5)); p.l.power += lights[1].power;\n"
     "  int i = int(v.x * 1.99);\n"
     "  gl_FragColor = vec4(lights[i].color * p.l.power, p.at.y); }",
     .uniforms = {{"lights[0].color", N(1, .5, .25)},
      {"lights[0].power", N(.3)},
      {"lights[1].color", N(.2, .4, .8)},
      {"lights[1].power", N(.6)}}},
    {.name = "texture", .fs =
     "varying vec2 v; uniform sampler2D t; uniform sampler2D u;\n"
     "void main() { vec4 a = texture2D(t, v * 1.5); vec4 b = texture2D(u, v.yx);\n"
     "  gl_FragColor = a * 0.5 + b * 0.5; }",
     .uniforms = {{"t", N(0)}, {"u", N(1)}},
     .textures = {{0, 8, 8, 0, NULL}, {1, 4, 4, 1, NULL}},
     .ntex = 2},
    {.name = "texture_proj", .fs =
     "varying vec2 v; uniform sampler2D t;\n"
     "void main() { gl_FragColor = texture2DProj(t, vec3(v, 1.0 + v.x)) + texture2DProj(t, vec4(v.yx, 0.0, 2.0)); }",
     .uniforms = {{"t", N(0)}},
     .textures = {{0, 4, 4, 1, NULL}},
     .ntex = 1},
    {.name = "derivatives", .fs =
     "varying vec2 v;\n"
     "void main() { float f = v.x * v.x * 4.0 + v.y; gl_FragColor = vec4(dFdx(f) * 8.0, dFdy(f) * 8.0, "
     "fwidth(v.x * 3.0) * 8.0, 1.0); }"},
    {.name = "ternary", .fs =
     "varying vec2 v;\n"
     "void main() { float a = v.x > 0.5 ? v.y : 1.0 - v.y; int c = 0;\n"
     "  bool b = v.y > 0.5 && (c++ < 1); float d = (v.x < 0.2 || v.y < 0.2) ? 0.3 : 0.6;\n"
     "  gl_FragColor = vec4(a, b ? 1.0 : 0.0, float(c), d); }"},
    {.name = "globals", .fs =
     "varying vec2 v; float g = 0.25; vec3 acc;\n"
     "void add(float x) { acc += vec3(x, x * 0.5, g); g += 0.1; }\n"
     "void main() { acc = vec3(0.0); for (int i = 0; i < 3; i++) add(v.x); if (v.y > 0.5) add(v.y);\n"
     "  gl_FragColor = vec4(acc * 0.3, g); }"},
    {.name = "ints_bools", .fs =
     "varying vec2 v;\n"
     "void main() { int a = int(v.x * 17.0), b = int(v.y * 5.0) + 1;\n"
     "  ivec2 p = ivec2(a / b, a - (a / b) * b); bvec3 q = lessThan(vec3(v, 0.5), vec3(0.5));\n"
     "  gl_FragColor = vec4(float(p.x) * 0.1, float(p.y) * 0.2, any(q) ? 1.0 : 0.0, all(q) ? 1.0 : 0.5); }"},
    {.name = "vertex_work",
     .vs = "attribute vec4 pos; attribute vec2 uv; uniform mat4 mvp; varying vec4 c;\n"
     "void main() { vec4 p = mvp * pos; float s = 0.0; for (int i = 0; i < 4; i++) s += uv.x * float(i);\n"
     "  c = vec4(uv, s * 0.1, p.w); gl_Position = p; }",
     .fs = "varying vec4 c; void main() { gl_FragColor = c; }",
     .uniforms = {{"mvp", N(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)}}},
    {.name = "builtin_vars", .fs =
     "varying vec2 v;\n"
     "void main() { gl_FragColor = vec4(fract(gl_FragCoord.xy / 8.0), gl_FragCoord.z, gl_FrontFacing ? 1.0 : 0.0); "
     "}"},
    {.name = "frag_data", .fs = "varying vec2 v; void main() { gl_FragData[0] = vec4(v, 0.5, 1.0); }"},
    {.name = "nested_loops", .fs =
     "varying vec2 v;\n"
     "void main() { float s = 0.0;\n"
     "  for (int i = 0; i < 4; i++) { for (int j = 0; j < 4; j++) { if (j > i) break; s += v.x * 0.05; }\n"
     "    int k = 0; while (k < i) { k++; if (float(k) > v.y * 4.0) break; s += 0.01; } }\n"
     "  gl_FragColor = vec4(s, 0.0, 0.0, 1.0); }"},
};
#define NCASES (sizeof CASES / sizeof CASES[0])

static int nuniforms(const struct glcase *c)
{
    int n = 0;
    while (n < 8 && c->uniforms[n].name) n++;
    return n;
}

/* ---- numbers written as their shortest round trip ---- */

/* v the way it reads back exactly: the fewest digits, plain from 1e-4 up
   to 1e16 (with ".0" when whole), else with an exponent */
static void put_num(struct buf *b, double v)
{
    if (isnan(v)) {
        buf_adds(b, "nan");
        return;
    }
    if (isinf(v)) {
        buf_adds(b, v < 0 ? "-inf" : "inf");
        return;
    }
    char e[64];
    int p;
    for (p = 0; p < 17; p++) {
        snprintf(e, sizeof e, "%.*e", p, v);
        if (strtod(e, NULL) == v) break;
    }
    /* e is [-]D.DDDDe[+-]X: the digits and the exponent */
    char digits[32];
    int nd = 0, neg = e[0] == '-';
    const char *s = e + neg;
    for (; *s && *s != 'e'; s++)
        if (*s != '.') digits[nd++] = *s;
    int ex = atoi(s + 1);
    while (nd > 1 && digits[nd - 1] == '0') nd--;
    digits[nd] = 0;
    if (neg) buf_addc(b, '-');
    if (ex >= -4 && ex < 16) {
        if (ex < 0) {
            buf_adds(b, "0.");
            for (int i = -1; i > ex; i--) buf_addc(b, '0');
            buf_adds(b, digits);
        } else {
            for (int i = 0; i <= ex; i++) buf_addc(b, i < nd ? digits[i] : '0');
            buf_addc(b, '.');
            if (nd > ex + 1) buf_adds(b, digits + ex + 1);
            else buf_addc(b, '0');
        }
    } else {
        buf_addc(b, digits[0]);
        if (nd > 1) {
            buf_addc(b, '.');
            buf_adds(b, digits + 1);
        }
        buf_printf(b, "e%c%02d", ex < 0 ? '-' : '+', ex < 0 ? -ex : ex);
    }
}

static void put_nums(struct buf *b, const double *v, int n)
{
    for (int i = 0; i < n; i++) {
        if (i) buf_addc(b, ' ');
        put_num(b, v[i]);
    }
}

/* ---- Mesa through GLX ---- */

typedef unsigned int GLuint;
typedef int GLint;
typedef unsigned int GLenum;
typedef float GLfloat;
typedef void *Display;

static struct {
    /* libX11 */
    Display *(*XOpenDisplay)(const char *);
    int (*XDefaultScreen)(Display *);
    unsigned long (*XDefaultRootWindow)(Display *);
    unsigned long (*XCreatePixmap)(Display *, unsigned long, unsigned, unsigned, unsigned);
    /* GLX */
    void *(*glXChooseVisual)(Display *, int, int *);
    void *(*glXCreateContext)(Display *, void *, void *, int);
    unsigned long (*glXCreateGLXPixmap)(Display *, void *, unsigned long);
    int (*glXMakeCurrent)(Display *, unsigned long, void *);
    void *(*glXGetProcAddress)(const unsigned char *);
    /* OpenGL 1.1 */
    void (*GenTextures)(int, GLuint *);
    void (*BindTexture)(GLenum, GLuint);
    void (*TexImage2D)(GLenum, GLint, GLint, int, int, GLint, GLenum, GLenum, const void *);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*Viewport)(GLint, GLint, int, int);
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*Clear)(GLuint);
    void (*DrawArrays)(GLenum, GLint, int);
    void (*ReadPixels)(GLint, GLint, int, int, GLenum, GLenum, void *);
    /* past 1.1 */
    GLuint (*CreateShader)(GLenum);
    void (*ShaderSource)(GLuint, int, const char *const *, const GLint *);
    void (*CompileShader)(GLuint);
    void (*GetShaderiv)(GLuint, GLenum, GLint *);
    void (*GetShaderInfoLog)(GLuint, int, int *, char *);
    GLuint (*CreateProgram)(void);
    void (*AttachShader)(GLuint, GLuint);
    void (*LinkProgram)(GLuint);
    void (*BindAttribLocation)(GLuint, GLuint, const char *);
    void (*GetProgramiv)(GLuint, GLenum, GLint *);
    void (*GetProgramInfoLog)(GLuint, int, int *, char *);
    void (*UseProgram)(GLuint);
    void (*DeleteProgram)(GLuint);
    void (*GenFramebuffers)(int, GLuint *);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (*ActiveTexture)(GLenum);
    void (*GetActiveUniform)(GLuint, GLuint, int, int *, GLint *, GLenum *, char *);
    GLint (*GetUniformLocation)(GLuint, const char *);
    void (*Uniformfv[5])(GLint, int, const GLfloat *);
    void (*Uniformiv[5])(GLint, int, const GLint *);
    void (*UniformMatrixfv[5])(GLint, int, unsigned char, const GLfloat *);
    void (*VertexAttribPointer)(GLuint, GLint, GLenum, unsigned char, int, const void *);
    void (*EnableVertexAttribArray)(GLuint);
    void (*DisableVertexAttribArray)(GLuint);
} gl;

static Display *dpy;
static GLuint fbo;
static bool have_fbo;

static void *sym(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) die("%s is missing", name);
    return p;
}

static void *proc(const char *name)
{
    void *p = gl.glXGetProcAddress((const unsigned char *)name);
    if (!p) die("%s is missing", name);
    return p;
}

/* a function pointer from a data pointer, as dlsym's own manual page does */
#define LOAD(field, p) (*(void **)&gl.field = (p))

/* false (with why) when there is no X display or no GLX context */
static bool mesa_open(const char **why)
{
    void *x11 = dlopen("libX11.so.6", RTLD_NOW), *lgl = dlopen("libGL.so.1", RTLD_NOW);
    if (!x11 || !lgl) {
        *why = "libX11.so.6 or libGL.so.1 is missing";
        return false;
    }
    LOAD(XOpenDisplay, sym(x11, "XOpenDisplay"));
    LOAD(XDefaultScreen, sym(x11, "XDefaultScreen"));
    LOAD(XDefaultRootWindow, sym(x11, "XDefaultRootWindow"));
    LOAD(XCreatePixmap, sym(x11, "XCreatePixmap"));
    LOAD(glXChooseVisual, sym(lgl, "glXChooseVisual"));
    LOAD(glXCreateContext, sym(lgl, "glXCreateContext"));
    LOAD(glXCreateGLXPixmap, sym(lgl, "glXCreateGLXPixmap"));
    LOAD(glXMakeCurrent, sym(lgl, "glXMakeCurrent"));
    LOAD(glXGetProcAddress, sym(lgl, "glXGetProcAddress"));
    LOAD(GenTextures, sym(lgl, "glGenTextures"));
    LOAD(BindTexture, sym(lgl, "glBindTexture"));
    LOAD(TexImage2D, sym(lgl, "glTexImage2D"));
    LOAD(TexParameteri, sym(lgl, "glTexParameteri"));
    LOAD(Viewport, sym(lgl, "glViewport"));
    LOAD(ClearColor, sym(lgl, "glClearColor"));
    LOAD(Clear, sym(lgl, "glClear"));
    LOAD(DrawArrays, sym(lgl, "glDrawArrays"));
    LOAD(ReadPixels, sym(lgl, "glReadPixels"));

    dpy = gl.XOpenDisplay(NULL);
    if (!dpy) {
        *why = "no X display (run under xvfb-run)";
        return false;
    }
    int attrs[] = {4, 8, 8, 9, 8, 10, 8, 12, 24, 0};    /* RGBA, red, green and blue 8, depth 24 */
    void *vi = gl.glXChooseVisual(dpy, gl.XDefaultScreen(dpy), attrs);
    void *ctx = gl.glXCreateContext(dpy, vi, NULL, 1);
    unsigned long pm = gl.XCreatePixmap(dpy, gl.XDefaultRootWindow(dpy), W, H, 24);
    unsigned long gp = gl.glXCreateGLXPixmap(dpy, vi, pm);
    if (!gl.glXMakeCurrent(dpy, gp, ctx)) {
        *why = "glXMakeCurrent failed";
        return false;
    }

    LOAD(CreateShader, proc("glCreateShader"));
    LOAD(ShaderSource, proc("glShaderSource"));
    LOAD(CompileShader, proc("glCompileShader"));
    LOAD(GetShaderiv, proc("glGetShaderiv"));
    LOAD(GetShaderInfoLog, proc("glGetShaderInfoLog"));
    LOAD(CreateProgram, proc("glCreateProgram"));
    LOAD(AttachShader, proc("glAttachShader"));
    LOAD(LinkProgram, proc("glLinkProgram"));
    LOAD(BindAttribLocation, proc("glBindAttribLocation"));
    LOAD(GetProgramiv, proc("glGetProgramiv"));
    LOAD(GetProgramInfoLog, proc("glGetProgramInfoLog"));
    LOAD(UseProgram, proc("glUseProgram"));
    LOAD(DeleteProgram, proc("glDeleteProgram"));
    LOAD(GenFramebuffers, proc("glGenFramebuffers"));
    LOAD(BindFramebuffer, proc("glBindFramebuffer"));
    LOAD(FramebufferTexture2D, proc("glFramebufferTexture2D"));
    LOAD(ActiveTexture, proc("glActiveTexture"));
    LOAD(GetActiveUniform, proc("glGetActiveUniform"));
    LOAD(GetUniformLocation, proc("glGetUniformLocation"));
    static const char *const fv[] = {NULL, "glUniform1fv", "glUniform2fv", "glUniform3fv", "glUniform4fv"};
    static const char *const iv[] = {NULL, "glUniform1iv", "glUniform2iv", "glUniform3iv", "glUniform4iv"};
    static const char *const mv[] = {NULL, NULL, "glUniformMatrix2fv", "glUniformMatrix3fv", "glUniformMatrix4fv"};
    for (int k = 1; k <= 4; k++) {
        LOAD(Uniformfv[k], proc(fv[k]));
        LOAD(Uniformiv[k], proc(iv[k]));
        if (mv[k]) LOAD(UniformMatrixfv[k], proc(mv[k]));
    }
    LOAD(VertexAttribPointer, proc("glVertexAttribPointer"));
    LOAD(EnableVertexAttribArray, proc("glEnableVertexAttribArray"));
    LOAD(DisableVertexAttribArray, proc("glDisableVertexAttribArray"));
    return true;
}

#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_ACTIVE_UNIFORMS 0x8B86
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA 0x1908
#define GL_RGBA32F 0x8814
#define GL_FLOAT 0x1406
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_REPEAT 0x2901
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_TEXTURE0 0x84C0

static char *info_log(GLuint obj, bool prog)
{
    GLint n = 0;
    (prog ? gl.GetProgramiv : gl.GetShaderiv)(obj, GL_INFO_LOG_LENGTH, &n);
    int len = (n > 1 ? n : 1) + 1;
    char *s = xcalloc(len, 1);
    (prog ? gl.GetProgramInfoLog : gl.GetShaderInfoLog)(obj, len, NULL, s);
    return s;
}

static GLuint shader(GLenum stage, const char *src, bool *ok, char **log)
{
    GLuint s = gl.CreateShader(stage);
    gl.ShaderSource(s, 1, &src, NULL);
    gl.CompileShader(s);
    GLint st = 0;
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &st);
    *ok = st != 0;
    *log = info_log(s, false);
    return s;
}

/* the program, or 0 with why */
static GLuint program(const char *vs, const char *fs, char **why)
{
    bool okv, okf;
    char *logv, *logf;
    GLuint sv = shader(GL_VERTEX_SHADER, vs, &okv, &logv), sf = shader(GL_FRAGMENT_SHADER, fs, &okf, &logf);
    if (!okv || !okf) {
        *why = xasprintf("compile: %s%s", logv, logf);
        free(logv), free(logf);
        return 0;
    }
    free(logv), free(logf);
    GLuint p = gl.CreateProgram();
    gl.AttachShader(p, sv);
    gl.AttachShader(p, sf);
    for (int i = 0; i < NATTRS; i++) gl.BindAttribLocation(p, i + 1, ATTRS[i].name);
    gl.LinkProgram(p);
    GLint st = 0;
    gl.GetProgramiv(p, GL_LINK_STATUS, &st);
    if (!st) {
        char *l = info_log(p, true);
        *why = xasprintf("link: %s", l);
        free(l);
        return 0;
    }
    return p;
}

static float *to_floats(const double *v, int n)
{
    float *f = xmalloc(sizeof *f * (n ? n : 1));
    for (int i = 0; i < n; i++) f[i] = (float)v[i];
    return f;
}

/* the uniform's declared type, -1 when it has none */
struct utype {
    char name[256];
    GLenum type;
};

static long find_type(const struct utype *t, int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(t[i].name, name)) return t[i].type;
    return -1;
}

/* how a uniform of a type is set: 'f' or 'i' with the components, or 'm'
   with the matrix's columns */
static bool shape(GLenum ty, char *kind, int *k)
{
    static const struct {
        GLenum ty;
        char kind;
        int k;
    } t[] = {
        {0x1406, 'f', 1}, {0x8B50, 'f', 2}, {0x8B51, 'f', 3}, {0x8B52, 'f', 4}, {0x1404, 'i', 1}, {0x8B53, 'i', 2},
        {0x8B54, 'i', 3}, {0x8B55, 'i', 4}, {0x8B56, 'i', 1}, {0x8B57, 'i', 2}, {0x8B58, 'i', 3}, {0x8B59, 'i', 4},
        {0x8B5D, 'i', 1}, {0x8B5E, 'i', 1}, {0x8B5F, 'i', 1}, {0x8B60, 'i', 1}, {0x8B61, 'i', 1}, {0x8B62, 'i', 1},
        {0x8B5A, 'm', 2}, {0x8B5B, 'm', 3}, {0x8B5C, 'm', 4},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (t[i].ty == ty) {
            *kind = t[i].kind, *k = t[i].k;
            return true;
        }
    return false;
}

/* One triangle into a float framebuffer: W*H*4 floats, bottom row first;
   NULL with why when the program does not build. */
static float *mesa_draw(const struct glcase *c, char **why)
{
    static const float clear[4] = {0.25, 0.5, 0.75, 0.125};
    GLuint p = program(c->vs ? c->vs : VS, c->fs, why);
    if (!p) return NULL;
    if (!have_fbo) {
        GLuint t = 0;
        gl.GenFramebuffers(1, &fbo);
        gl.GenTextures(1, &t);
        gl.BindTexture(GL_TEXTURE_2D, t);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, W, H, 0, GL_RGBA, GL_FLOAT, NULL);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
        have_fbo = true;
    }
    gl.UseProgram(p);
    gl.Viewport(0, 0, W, H);
    gl.ClearColor(clear[0], clear[1], clear[2], clear[3]);
    gl.Clear(0x4000);
    for (int i = 0; i < c->ntex; i++) {
        const struct tex *x = &c->textures[i];
        gl.ActiveTexture(GL_TEXTURE0 + x->unit);
        GLuint t = 0;
        gl.GenTextures(1, &t);
        gl.BindTexture(GL_TEXTURE_2D, t);
        float *px = to_floats(x->px, x->w * x->h * 4);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, x->w, x->h, 0, GL_RGBA, GL_FLOAT, px);
        free(px);
        GLint f = x->linear ? GL_LINEAR : GL_NEAREST;
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    gl.ActiveTexture(GL_TEXTURE0);

    /* uniforms by their declared type; an array's is under name[0] and name */
    GLint n = 0;
    gl.GetProgramiv(p, GL_ACTIVE_UNIFORMS, &n);
    struct utype *types = xcalloc(2 * (n > 0 ? n : 1), sizeof *types);
    int nt = 0;
    for (GLint i = 0; i < n; i++) {
        char buf[256] = {0};
        GLint size = 0;
        GLenum ty = 0;
        gl.GetActiveUniform(p, i, 256, NULL, &size, &ty, buf);
        snprintf(types[nt].name, sizeof types[nt].name, "%s", buf);
        types[nt++].type = ty;
        size_t len = strlen(buf);
        if (len >= 3 && !strcmp(buf + len - 3, "[0]")) {
            snprintf(types[nt].name, sizeof types[nt].name, "%.*s", (int)(len - 3), buf);
            types[nt++].type = ty;
        }
    }
    for (int u = 0; u < nuniforms(c); u++) {
        const struct vals *v = &c->uniforms[u];
        GLint loc = gl.GetUniformLocation(p, v->name);
        char base[256];
        size_t len = strlen(v->name);
        snprintf(base, sizeof base, "%s", v->name);
        if (len && v->name[len - 1] == ']' && !strchr(v->name, '.')) base[strcspn(base, "[")] = 0;
        long ty = find_type(types, nt, v->name);
        if (ty < 0) ty = find_type(types, nt, base);
        char kind;
        int k;
        if (loc < 0 || ty < 0 || !shape((GLenum)ty, &kind, &k)) continue;
        if (kind == 'm') {
            float *f = to_floats(v->v, v->n);
            gl.UniformMatrixfv[k](loc, v->n / (k * k), 0, f);
            free(f);
        } else if (kind == 'f') {
            float *f = to_floats(v->v, v->n);
            gl.Uniformfv[k](loc, v->n / k, f);
            free(f);
        } else {
            GLint *iv = xmalloc(sizeof *iv * v->n);
            for (int i = 0; i < v->n; i++) iv[i] = (GLint)v->v[i];
            gl.Uniformiv[k](loc, v->n / k, iv);
            free(iv);
        }
    }
    free(types);
    float *arrs[NATTRS];
    for (int i = 0; i < NATTRS; i++) {
        arrs[i] = to_floats(ATTRS[i].v, 3 * ATTRS[i].n);
        gl.VertexAttribPointer(i + 1, ATTRS[i].n, GL_FLOAT, 0, 0, arrs[i]);
        gl.EnableVertexAttribArray(i + 1);
    }
    gl.DrawArrays(4, 0, 3);
    for (int i = 0; i < NATTRS; i++) gl.DisableVertexAttribArray(i + 1);
    float *out = xcalloc(W * H * 4, sizeof *out);
    gl.ReadPixels(0, 0, W, H, GL_RGBA, GL_FLOAT, out);
    gl.UseProgram(0);
    gl.DeleteProgram(p);
    for (int i = 0; i < NATTRS; i++) free(arrs[i]);
    return out;
}

/* ---- glslrun ---- */

static void write_spec(const struct glcase *c, const char *path)
{
    struct buf b = {0};
    const char *vs = c->vs ? c->vs : VS;
    buf_printf(&b, "size %d %d\n", W, H);
    buf_printf(&b, "vs %zu\n%s\n", strlen(vs), vs);
    buf_printf(&b, "fs %zu\n%s\n", strlen(c->fs), c->fs);
    for (int i = 0; i < NATTRS; i++) {
        buf_printf(&b, "attr %s %d ", ATTRS[i].name, ATTRS[i].n);
        put_nums(&b, ATTRS[i].v, 3 * ATTRS[i].n);
        buf_addc(&b, '\n');
    }
    for (int i = 0; i < nuniforms(c); i++) {
        buf_printf(&b, "uniform %s %d ", c->uniforms[i].name, c->uniforms[i].n);
        put_nums(&b, c->uniforms[i].v, c->uniforms[i].n);
        buf_addc(&b, '\n');
    }
    for (int i = 0; i < c->ntex; i++) {
        const struct tex *t = &c->textures[i];
        buf_printf(&b, "tex %d %d %d %d ", t->unit, t->w, t->h, t->linear);
        put_nums(&b, t->px, t->w * t->h * 4);
        buf_addc(&b, '\n');
    }
    write_file(path, b.data, b.len);
    buf_free(&b);
}

/* run glslrun: its exit status (minus the signal when one stopped it) and
   what it wrote to stderr */
static int run_ours(const char *run, const char *spec, const char *out, struct buf *err)
{
    int pe[2];
    if (pipe(pe)) die_errno("pipe");
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 1);
        dup2(pe[1], 2);
        close(pe[0]), close(pe[1]);
        setenv("ASAN_OPTIONS", "detect_leaks=0", 1);
        execl(run, run, spec, out, (char *)NULL);
        _exit(127);
    }
    close(pe[1]);
    char tmp[4096];
    ssize_t n;
    while ((n = read(pe[0], tmp, sizeof tmp)) != 0) {
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        buf_add(err, tmp, n);
    }
    close(pe[0]);
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st);
}

/* white space off both ends, at most max characters (UTF-8) */
static char *strip_cut(const char *s, size_t max)
{
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || (s[n - 1] >= '\t' && s[n - 1] <= '\r'))) n--;
    size_t i = 0, chars = 0;
    while (i < n && chars < max) {
        i++;
        while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80) i++;
        chars++;
    }
    return xstrndup(s, i);
}

int main(int argc, char **argv)
{
    tool_name = "glsltest";
    if (argc < 2) {
        fprintf(stderr, "usage: glsltest GLSLRUN [NAME...]\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *run = argv[1];
    for (size_t i = 0; i < NCASES; i++)
        for (int t = 0; t < CASES[i].ntex; t++)
            CASES[i].textures[t].px = checker(CASES[i].textures[t].w, CASES[i].textures[t].h);
    /* the cases named, or all of them */
    size_t nnames = argc > 2 ? (size_t)argc - 2 : NCASES;
    struct glcase **list = xcalloc(nnames, sizeof *list);
    for (size_t i = 0; i < nnames; i++) {
        if (argc > 2) {
            for (size_t k = 0; k < NCASES && !list[i]; k++)
                if (!strcmp(CASES[k].name, argv[2 + i])) list[i] = &CASES[k];
            if (!list[i]) die("no case named %s", argv[2 + i]);
        } else {
            list[i] = &CASES[i];
        }
    }
    const char *why;
    if (!mesa_open(&why)) die("%s", why);
    char tmpl[] = "/tmp/glsltest.XXXXXX";
    char *tmp = mkdtemp(tmpl);
    if (!tmp) die_errno("mkdtemp");
    int bad = 0;
    static const double clear[4] = {0.25, 0.5, 0.75, 0.125};
    for (size_t ci = 0; ci < nnames; ci++) {
        const struct glcase *c = list[ci];
        char *err = NULL;
        float *ref = mesa_draw(c, &err);
        if (!ref) {
            printf("%-16s Mesa failed: %s\n", c->name, err);
            free(err);
            bad++;
            continue;
        }
        char *sp = xasprintf("%s/%s.spec", tmp, c->name), *out = xasprintf("%s/%s.out", tmp, c->name);
        write_spec(c, sp);
        struct buf e = {0};
        buf_reserve(&e, 1);
        int rc = run_ours(run, sp, out, &e);
        if (rc) {
            char *s = strip_cut((char *)e.data, 2000);
            printf("%-16s ours failed (%d): %s\n", c->name, rc, s);
            free(s);
            bad++;
        } else {
            size_t n;
            uint8_t *data = read_file(out, &n);
            if (n != (size_t)W * H * 5 * sizeof(float)) die("%s: %zu bytes, not %zu", out, n, (size_t)W * H * 5 * 4);
            float *ours = (float *)data;
            double worst = 0;
            bool have_where = false;
            int wx = 0, wy = 0, wk = 0;
            double wa = 0, wb = 0;
            for (int i = 0; i < W * H; i++) {
                bool killed = ours[4 * W * H + i] != 0;
                for (int k = 0; k < 4; k++) {
                    double a = killed ? clear[k] : ours[4 * i + k], b = ref[4 * i + k];
                    double d = fabs(a - b) / fmax(1.0, fabs(b));
                    if (!(d <= worst) || a != a) {
                        if (d > worst || a != a) {
                            worst = d == d ? d : 1e9;
                            have_where = true;
                            wx = i % W, wy = i / W, wk = k, wa = a, wb = b;
                        }
                    }
                }
            }
            bool ok = worst <= 2e-3;
            bad += !ok;
            struct buf at = {0};
            buf_reserve(&at, 1);
            if (!ok && have_where) {
                buf_printf(&at, "  at x=%d y=%d c=%d ours ", wx, wy, wk);
                put_num(&at, wa);
                buf_adds(&at, " Mesa ");
                put_num(&at, wb);
            }
            printf("%-16s %s  worst %.2g%s\n", c->name, ok ? "ok  " : "DIFF", worst, (char *)at.data);
            buf_free(&at);
            free(data);
        }
        buf_free(&e);
        free(ref), free(sp), free(out);
    }
    printf("%d of %zu differ\n", bad, nnames);
    char *rm = xasprintf("rm -rf '%s'", tmp);
    if (system(rm)) {
        /* a folder left in /tmp is no reason to fail */
    }
    free(rm);
    return bad ? 1 : 0;
}
