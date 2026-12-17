/*
 * glslrun: draws one triangle with a GLSL program on the build host, with
 * gl.c's compiler and a small rasterizer of its own, to compare with Mesa
 * (tools/glsltest.py draws the same with llvmpipe).
 *
 *   glslrun SPEC OUT
 *
 * SPEC is text:
 *   size W H
 *   vs N            then N bytes of vertex shader source
 *   fs N            then N bytes of fragment shader source
 *   attr NAME C     then 3*C floats: the three vertices (bound to locations 1, 2...)
 *   uniform NAME N  then N floats (ints and samplers as floats too)
 *   tex UNIT W H FILTER   then W*H*4 floats, FILTER 0 nearest or 1 linear, wrap repeat
 * OUT gets W*H*4 floats (RGBA of colour 0, bottom row first, as glReadPixels),
 * then for each pixel 1 if it was discarded.  The log goes to stderr and
 * the exit status is 0 when the program linked.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../../glsl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int W = 32, H = 32;

typedef struct tex { int w, h, linear; float *px; } tex;
static tex texs[16];

static char *anames[16];
static int nattr;
static float *avals[16];
static int acomps[16];

static int bind(void *u, const char *name)
{
    for (int i = 0; i < nattr; i++)
        if (!strcmp(anames[i], name))
            return i + 1;
    return -1;
}

static float wrap(float c)
{
    return c - floorf(c);
}

static void fetch(const tex *t, int x, int y, float *o)
{
    x %= t->w;
    if (x < 0) x += t->w;
    y %= t->h;
    if (y < 0) y += t->h;
    memcpy(o, t->px + 4 * (y * t->w + x), 4 * sizeof(float));
}

static void sample2d(const tex *t, float s, float tt, float *o)
{
    if (!t->px) {
        o[0] = o[1] = o[2] = 0;
        o[3] = 1;
        return;
    }
    float u = wrap(s) * t->w, v = wrap(tt) * t->h;
    if (!isfinite(u) || !isfinite(v)) {
        u = 0;
        v = 0;
    }
    if (!t->linear) {
        fetch(t, (int)floorf(u), (int)floorf(v), o);
        return;
    }
    u -= 0.5f;
    v -= 0.5f;
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    float fx = u - x0, fy = v - y0;
    float a[4], b[4], c[4], d[4];
    fetch(t, x0, y0, a);
    fetch(t, x0 + 1, y0, b);
    fetch(t, x0, y0 + 1, c);
    fetch(t, x0 + 1, y0 + 1, d);
    for (int i = 0; i < 4; i++)
        o[i] = (a[i] * (1 - fx) + b[i] * fx) * (1 - fy) + (c[i] * (1 - fx) + d[i] * fx) * fy;
}

static void sample(void *user, int unit, int kind, unsigned flags, glsl_reg *coord, const float *lod, glsl_reg *out)
{
    const tex *t = &texs[unit & 15];
    for (int l = 0; l < GLSL_LANES; l++) {
        float s = coord[0][l], tt = kind == GLSL_S1D ? 0.5f : coord[1][l];
        if (flags & GLSL_TEX_PROJ) {
            int q = kind == GLSL_S1D ? 1 : 2;
            s /= coord[q][l];
            if (kind != GLSL_S1D)
                tt /= coord[q][l];
        }
        float o[4];
        sample2d(t, s, tt, o);
        for (int i = 0; i < 4; i++)
            out[i][l] = o[i];
    }
}

static char *readn(FILE *f, int n)
{
    char *s = malloc(n + 1);
    if (fread(s, 1, n, f) != (size_t)n)
        exit(3);
    s[n] = 0;
    return s;
}

static float *floats(FILE *f, int n)
{
    float *v = malloc((n + 1) * sizeof(float));
    for (int i = 0; i < n; i++)
        if (fscanf(f, "%f", &v[i]) != 1)
            exit(3);
    return v;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "glslrun SPEC OUT\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    char *vs = NULL, *fs = NULL;
    char *uname[256];
    float *uval[256];
    int ucount[256], nuni = 0;
    char word[64];
    while (fscanf(f, "%63s", word) == 1) {
        if (!strcmp(word, "size")) {
            if (fscanf(f, "%d %d", &W, &H) != 2)
                return 3;
        } else if (!strcmp(word, "vs") || !strcmp(word, "fs")) {
            int n;
            if (fscanf(f, "%d", &n) != 1)
                return 3;
            fgetc(f);
            char *s = readn(f, n);
            if (word[0] == 'v')
                vs = s;
            else
                fs = s;
        } else if (!strcmp(word, "attr")) {
            char name[128];
            int c;
            if (fscanf(f, "%127s %d", name, &c) != 2 || nattr >= 15)
                return 3;
            anames[nattr] = strdup(name);
            acomps[nattr] = c;
            avals[nattr] = floats(f, 3 * c);
            nattr++;
        } else if (!strcmp(word, "uniform")) {
            char name[128];
            int n;
            if (fscanf(f, "%127s %d", name, &n) != 2 || nuni >= 256)
                return 3;
            uname[nuni] = strdup(name);
            ucount[nuni] = n;
            uval[nuni] = floats(f, n);
            nuni++;
        } else if (!strcmp(word, "tex")) {
            int u, w, h, lin;
            if (fscanf(f, "%d %d %d %d", &u, &w, &h, &lin) != 4)
                return 3;
            texs[u & 15] = (tex){ w, h, lin, floats(f, w * h * 4) };
        } else
            return 3;
    }
    fclose(f);

    glsl_shader *sh[2];
    const char *src[1];
    src[0] = vs;
    sh[0] = glsl_compile(GLSL_VERTEX, 1, src, NULL);
    src[0] = fs;
    sh[1] = glsl_compile(GLSL_FRAGMENT, 1, src, NULL);
    fputs(glsl_shader_log(sh[0]), stderr);
    fputs(glsl_shader_log(sh[1]), stderr);
    glsl_prog *p = glsl_link(sh, 2, bind, NULL);
    fputs(glsl_prog_log(p), stderr);
    if (!glsl_prog_ok(p))
        return 1;

    float *store = glsl_store(p);
    for (int i = 0; i < nuni; i++) {
        int loc = glsl_uniform_location(p, uname[i]);
        if (loc < 0)
            continue;
        const struct glsl_loc *l = glsl_location(p, loc);
        int n = ucount[i];
        if (n > l->comps * l->left)
            n = l->comps * l->left;
        memcpy(store + l->slot, uval[i], n * sizeof(float));
    }

    /* the three vertices */
    glsl_exec *e = glsl_exec_new();
    glsl_bind(e, p, GLSL_VERTEX, sample, NULL);
    const struct glsl_attrib *at;
    int na = glsl_attribs(p, &at);
    glsl_reg *in = glsl_in(e);
    for (int i = 0; i < na; i++) {
        int k = bind(NULL, at[i].name);
        for (int v = 0; v < 3; v++)
            for (int c = 0; c < at[i].comps * at[i].locs; c++) {
                float x = c == 3 ? 1 : 0;
                if (k > 0 && c < acomps[k - 1])
                    x = avals[k - 1][v * acomps[k - 1] + c];
                in[at[i].in + c][v] = x;
            }
    }
    glsl_run(e);
    int nv = glsl_varyings(p);
    glsl_reg *out = glsl_out(e);
    float pos[3][4], vary[3][64];
    for (int v = 0; v < 3; v++) {
        for (int c = 0; c < 4; c++)
            pos[v][c] = out[c][v];
        for (int c = 0; c < nv && c < 64; c++)
            vary[v][c] = out[GLSL_VS_VARY + c][v];
    }

    /* window positions */
    float sx[3], sy[3], sz[3], iw[3];
    for (int v = 0; v < 3; v++) {
        iw[v] = 1 / pos[v][3];
        sx[v] = (pos[v][0] * iw[v] + 1) * W / 2;
        sy[v] = (pos[v][1] * iw[v] + 1) * H / 2;
        sz[v] = (pos[v][2] * iw[v] + 1) / 2;
    }
    float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    float *img = calloc((size_t)W * H * 5, sizeof(float));
    glsl_bind(e, p, GLSL_FRAGMENT, sample, NULL);
    in = glsl_in(e);
    out = glsl_out(e);
    int kill = glsl_out_kill(p);
    for (int ty = 0; ty < H; ty += 4)
        for (int tx = 0; tx < W; tx += 4) {
            bool covered[GLSL_LANES];
            for (int l = 0; l < GLSL_LANES; l++) {
                int q = l / 4, x = tx + (q & 1) * 2 + (l & 1), y = ty + (q >> 1) * 2 + ((l >> 1) & 1);
                float px = x + 0.5f, py = y + 0.5f;
                float b0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
                float b1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
                float b2 = 1 - b0 - b1;
                covered[l] = x < W && y < H && b0 >= 0 && b1 >= 0 && b2 >= 0;
                float z = b0 * sz[0] + b1 * sz[1] + b2 * sz[2];
                float w = b0 * iw[0] + b1 * iw[1] + b2 * iw[2];
                float p0 = b0 * iw[0] / w, p1 = b1 * iw[1] / w, p2 = b2 * iw[2] / w;
                in[0][l] = px;
                in[1][l] = py;
                in[2][l] = z;
                in[3][l] = w;
                in[4][l] = area > 0;
                in[5][l] = 0;
                in[6][l] = 0;
                for (int c = 0; c < nv; c++)
                    in[GLSL_FS_VARY + c][l] = p0 * vary[0][c] + p1 * vary[1][c] + p2 * vary[2][c];
            }
            glsl_run(e);
            for (int l = 0; l < GLSL_LANES; l++) {
                if (!covered[l])
                    continue;
                int q = l / 4, x = tx + (q & 1) * 2 + (l & 1), y = ty + (q >> 1) * 2 + ((l >> 1) & 1);
                float *o = img + 4 * (y * W + x);
                for (int c = 0; c < 4; c++)
                    o[c] = out[c][l];
                img[4 * W * H + y * W + x] = out[kill][l] != 0;
            }
        }
    FILE *o = fopen(argv[2], "wb");
    fwrite(img, sizeof(float), (size_t)W * H * 5, o);
    fclose(o);
    glsl_exec_free(e);
    glsl_prog_free(p);
    glsl_shader_free(sh[0]);
    glsl_shader_free(sh[1]);
    return 0;
}
