/*
 * glslc: the GLSL compiler of gl.c on the build host, for tests.
 *
 *   glslc [-v|-f] [-D NAME[=VALUE]]... [-H] FILE...
 *
 * Compiles the files as one shader (-v vertex, -f fragment, by default
 * by the name: *_vp*, *.vert are vertex shaders) and prints the log.
 * -H puts the header Quake III's GLSL renderer puts in front of its
 * shaders.  Exit status 0 when it compiled.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../../glsl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc(n + 1);
    if (fread(s, 1, n, f) != (size_t)n) {
        perror(path);
        exit(2);
    }
    s[n] = 0;
    fclose(f);
    return s;
}

static const char q3header[] =
    "#version 120\n"
    "#define shadow2D(a,b) shadow2D(a,b).r\n"
    "#ifndef M_PI\n#define M_PI 3.14159265358979323846\n#endif\n"
    "#ifndef deformGen_t\n#define deformGen_t\n#define DGEN_WAVE_SIN 1\n#define DGEN_WAVE_SQUARE 2\n"
    "#define DGEN_WAVE_TRIANGLE 3\n#define DGEN_WAVE_SAWTOOTH 4\n#define DGEN_WAVE_INVERSE_SAWTOOTH 5\n"
    "#define DGEN_BULGE 7\n#define DGEN_MOVE 8\n#endif\n"
    "#ifndef tcGen_t\n#define tcGen_t\n#define TCGEN_LIGHTMAP 2\n#define TCGEN_TEXTURE 7\n"
    "#define TCGEN_ENVIRONMENT_MAPPED 3\n#define TCGEN_FOG 4\n#define TCGEN_VECTOR 9\n#endif\n"
    "#ifndef colorGen_t\n#define colorGen_t\n#define CGEN_LIGHTING_DIFFUSE 10\n#endif\n"
    "#ifndef alphaGen_t\n#define alphaGen_t\n#define AGEN_LIGHTING_SPECULAR 6\n#define AGEN_PORTAL 7\n#endif\n"
    "#ifndef r_FBufScale\n#define r_FBufScale vec2(0.003125, 0.004167)\n#endif\n"
    "#line 0\n";

int main(int argc, char **argv)
{
    int stage = -1;
    const char *src[64];
    int n = 0;
    char defs[8192] = "";
    bool header = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v"))
            stage = GLSL_VERTEX;
        else if (!strcmp(argv[i], "-f"))
            stage = GLSL_FRAGMENT;
        else if (!strcmp(argv[i], "-H"))
            header = true;
        else if (!strcmp(argv[i], "-D") && i + 1 < argc) {
            char *d = argv[++i], *eq = strchr(d, '=');
            char line[512];
            if (eq)
                snprintf(line, sizeof line, "#define %.*s %s\n", (int)(eq - d), d, eq + 1);
            else
                snprintf(line, sizeof line, "#define %s\n", d);
            strncat(defs, line, sizeof defs - strlen(defs) - 1);
        } else if (n < 60) {
            if (stage < 0)
                stage = strstr(argv[i], "_vp") || strstr(argv[i], ".vert") ? GLSL_VERTEX : GLSL_FRAGMENT;
            src[n++] = slurp(argv[i]);
        }
    }
    if (!n) {
        fprintf(stderr, "usage: glslc [-v|-f] [-H] [-D NAME[=VALUE]]... FILE...\n");
        return 2;
    }
    /* the header and defines go before the files (after #version when there is one) */
    const char *all[66];
    int k = 0;
    if (header) {
        char *h = malloc(sizeof q3header + strlen(defs) + 1);
        strcpy(h, q3header);
        /* defines go right after #version */
        char *nl = strchr(h, '\n') + 1;
        memmove(nl + strlen(defs), nl, strlen(nl) + 1);
        memcpy(nl, defs, strlen(defs));
        all[k++] = h;
    } else if (defs[0])
        all[k++] = defs;
    for (int i = 0; i < n; i++)
        all[k++] = src[i];
    glsl_shader *s = glsl_compile(stage, k, all, NULL);
    fputs(glsl_shader_log(s), stdout);
    return glsl_shader_ok(s) ? 0 : 1;
}
