/*
 * glcheck.exe: a Windows program that tests Ditto's OpenGL (opengl32 and
 * glu32), the way an OpenGL game sets it up: a window, a pixel format,
 * a wgl context, then drawing that it reads back with glReadPixels to
 * see that the right pixels are there.
 *
 * Built with clang for x86_64-pc-windows-msvc and lld-link against
 * msvcrt.dll, with the headers in user/w64/test/inc (GL/gl.h and
 * GL/glu.h are made from user/w64/gl.c by tools/glheaders.c).  It
 * prints a line per check ("통과" or "실패") and exits with the number of
 * failures.  It needs no window system (WINRUN_HEADLESS=1 works).
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "wingui.h"
#include <GL/gl.h>
#include <GL/glu.h>

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

#define W 160
#define H 120

static int passed, failed;

static void check(int ok, const char *what)
{
    printf("  %s %s\n", ok ? "통과" : "실패", what);
    if (ok) passed++;
    else failed++;
}

/* the pixel at (x, y), counted from the bottom left, as 0xRRGGBB */
static unsigned px(int x, int y)
{
    unsigned char p[4] = { 0, 0, 0, 0 };
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return (unsigned)p[0] << 16 | (unsigned)p[1] << 8 | p[2];
}

static int near(unsigned a, unsigned b, int tol)
{
    for (int s = 0; s < 24; s += 8) {
        int d = (int)(a >> s & 255) - (int)(b >> s & 255);
        if (d < -tol || d > tol) return 0;
    }
    return 1;
}

static void report(const char *what, unsigned got, unsigned want)
{
    if (got != want) printf("    (읽은 값 %06X, 기대 %06X)\n", got, want);
    (void)what;
}

/* an orthographic view where one unit is one pixel */
static void pixels_view(void)
{
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

static void reset(void)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_SCISSOR_TEST);
    glShadeModel(GL_SMOOTH);
    glColor4f(1, 1, 1, 1);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    pixels_view();
}

static void quad(float x0, float y0, float x1, float y1, float z)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex3f(x0, y0, z);
    glTexCoord2f(1, 0), glVertex3f(x1, y0, z);
    glTexCoord2f(1, 1), glVertex3f(x1, y1, z);
    glTexCoord2f(0, 1), glVertex3f(x0, y1, z);
    glEnd();
}

/* the rest of OpenGL 1.1: 1D textures, texture coordinate generation,
 * stipples, logic ops, edge flags, the accumulation buffer, selection
 * and feedback, evaluators, pixel transfer and storage, depth and
 * stencil pixels, and the state getters that go with them */
static void gl11_rest(void)
{
    /* a 1D texture: red, green, blue, white across the quad */
    reset();
    static const unsigned char row[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    GLuint t1 = 0;
    glGenTextures(1, &t1);
    glBindTexture(GL_TEXTURE_1D, t1);
    glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, row);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_1D);
    quad(0, 0, 80, 20, 0);
    GLint b1 = 0, w1 = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_1D, &b1);
    glGetTexLevelParameteriv(GL_TEXTURE_1D, 0, GL_TEXTURE_WIDTH, &w1);
    check(px(10, 10) == 0xFF0000 && px(30, 10) == 0x00FF00 && px(50, 10) == 0x0000FF && px(70, 10) == 0xFFFFFF &&
              b1 == (GLint)t1 && w1 == 4,
          "1D 텍스처 (glTexImage1D, GL_TEXTURE_BINDING_1D)");

    /* the same texture, its coordinate made from the vertex: object space */
    static const float plane[4] = { 1.0f / 80, 0, 0, 0 };
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glTexGenfv(GL_S, GL_OBJECT_PLANE, plane);
    glEnable(GL_TEXTURE_GEN_S);
    glBegin(GL_QUADS);
    glTexCoord1f(0.9f);                 /* ignored: S is generated */
    glVertex2f(0, 30), glVertex2f(80, 30), glVertex2f(80, 50), glVertex2f(0, 50);
    glEnd();
    float got[4] = { 0, 0, 0, 0 };
    GLint mode = 0;
    glGetTexGenfv(GL_S, GL_OBJECT_PLANE, got);
    glGetTexGeniv(GL_S, GL_TEXTURE_GEN_MODE, &mode);
    check(px(10, 40) == 0xFF0000 && px(30, 40) == 0x00FF00 && px(70, 40) == 0xFFFFFF && mode == GL_OBJECT_LINEAR &&
              fabsf(got[0] - plane[0]) < 1e-7f,
          "텍스처 좌표 자동 생성 (GL_OBJECT_LINEAR, glGetTexGenfv)");

    /* eye space: the plane is fixed when given, so moving the quad 80
     * pixels left and the view 80 right gives the same colours */
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
    glTexGenfv(GL_S, GL_EYE_PLANE, plane);
    glPushMatrix();
    glTranslatef(80, 0, 0);
    glBegin(GL_QUADS);
    glVertex2f(-80, 60), glVertex2f(0, 60), glVertex2f(0, 80), glVertex2f(-80, 80);
    glEnd();
    glPopMatrix();
    check(px(10, 70) == 0xFF0000 && px(50, 70) == 0x0000FF && px(70, 70) == 0xFFFFFF, "텍스처 좌표 자동 생성 (GL_EYE_LINEAR)");
    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_1D);
    glDeleteTextures(1, &t1);

    /* a stippled line: 8 pixels on, 8 off */
    reset();
    glEnable(GL_LINE_STIPPLE);
    glLineStipple(1, 0x00FF);
    glBegin(GL_LINES);
    glVertex2f(0, 60.5f), glVertex2f(64, 60.5f);
    glEnd();
    GLint pat = 0;
    glGetIntegerv(GL_LINE_STIPPLE_PATTERN, &pat);
    glDisable(GL_LINE_STIPPLE);
    check(px(3, 60) == 0xFFFFFF && px(11, 60) == 0 && px(19, 60) == 0xFFFFFF && pat == 0xFF, "선 스티플 (glLineStipple)");

    /* a stippled polygon: every other column */
    unsigned char stip[128];
    memset(stip, 0xAA, sizeof stip);
    glPolygonStipple(stip);
    glEnable(GL_POLYGON_STIPPLE);
    quad(20, 70, 60, 100, 0);
    glDisable(GL_POLYGON_STIPPLE);
    unsigned char back[128];
    memset(back, 0, sizeof back);
    glGetPolygonStipple(back);
    check(px(32, 80) == 0xFFFFFF && px(33, 80) == 0 && px(40, 90) == 0xFFFFFF && back[5] == 0xAA,
          "다각형 스티플 (glPolygonStipple, glGetPolygonStipple)");

    /* logic ops: yellow XOR yellow is black; INVERT turns yellow blue */
    reset();
    glEnable(GL_COLOR_LOGIC_OP);
    glLogicOp(GL_XOR);
    glColor3f(1, 1, 0);
    quad(10, 10, 50, 50, 0);
    quad(10, 10, 30, 50, 0);
    unsigned once = px(40, 30), twice = px(20, 30);
    glLogicOp(GL_INVERT);
    quad(60, 10, 100, 50, 0);           /* black inverted: white */
    unsigned inv = px(80, 30);
    GLint lop = 0;
    glGetIntegerv(GL_LOGIC_OP_MODE, &lop);
    int col_on = glIsEnabled(GL_COLOR_LOGIC_OP), idx_on = glIsEnabled(GL_LOGIC_OP);
    glDisable(GL_COLOR_LOGIC_OP);
    report("xor once", once, 0xFFFF00);
    check(once == 0xFFFF00 && twice == 0 && inv == 0xFFFFFF && lop == GL_INVERT && col_on && !idx_on,
          "논리 연산 (GL_COLOR_LOGIC_OP, GL_XOR, GL_INVERT)");

    /* edge flags: the outline of a quad without its right side */
    reset();
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glBegin(GL_POLYGON);
    glEdgeFlag(GL_TRUE), glVertex2f(10.5f, 10.5f);
    glEdgeFlag(GL_FALSE), glVertex2f(50.5f, 10.5f);
    glEdgeFlag(GL_TRUE), glVertex2f(50.5f, 40.5f);
    glVertex2f(10.5f, 40.5f);
    glEnd();
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    check(px(30, 10) == 0xFFFFFF && px(10, 25) == 0xFFFFFF && px(30, 40) == 0xFFFFFF && px(50, 25) == 0 && px(30, 25) == 0,
          "에지 플래그 (glEdgeFlag): 선으로 그릴 때 감춘 변은 안 그림");

    /* the accumulation buffer: half red plus half blue, then halved */
    reset();
    GLint abits = 0;
    glGetIntegerv(GL_ACCUM_RED_BITS, &abits);
    glClearAccum(0, 0, 0, 0);
    glClear(GL_ACCUM_BUFFER_BIT);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glAccum(GL_LOAD, 0.5f);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glAccum(GL_ACCUM, 0.5f);
    glAccum(GL_RETURN, 1);
    unsigned mix = px(80, 60);
    glAccum(GL_MULT, 0.5f);
    glAccum(GL_RETURN, 1);
    unsigned half = px(80, 60);
    glAccum(GL_ADD, 0.25f);
    glAccum(GL_RETURN, 1);
    unsigned plus = px(80, 60);
    report("accum", mix, 0x800080);
    report("accum mult", half, 0x400040);
    check(abits >= 8 && near(mix, 0x800080, 1) && near(half, 0x400040, 1) && near(plus, 0x804080, 1),
          "누적 버퍼 (glAccum: GL_LOAD, GL_ACCUM, GL_RETURN, GL_MULT, GL_ADD)");
    glClearAccum(0.25f, 0.5f, 0.75f, 1);
    glPushAttrib(GL_ACCUM_BUFFER_BIT);
    glClearAccum(0, 0, 0, 0);
    glPopAttrib();
    float acv[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_ACCUM_CLEAR_VALUE, acv);
    check(acv[0] == 0.25f && acv[2] == 0.75f, "glPushAttrib(GL_ACCUM_BUFFER_BIT): 누적 버퍼 지우는 값");

    /* selection: which named quads fall in the view */
    reset();
    GLuint sel[64];
    memset(sel, 0xEE, sizeof sel);
    glSelectBuffer(64, sel);
    glRenderMode(GL_SELECT);
    glInitNames();
    glPushName(0);
    glLoadName(7);
    quad(10, 10, 50, 50, 0);
    glLoadName(8);
    quad(500, 500, 600, 600, 0);        /* outside the view: no hit */
    glLoadName(9);
    glPushName(3);
    quad(60, 10, 70, 20, 0.5f);
    GLint depth = 0;
    glGetIntegerv(GL_NAME_STACK_DEPTH, &depth);
    GLint hits = glRenderMode(GL_RENDER);
    report("hits", (unsigned)hits, 2);
    check(hits == 2 && sel[0] == 1 && sel[3] == 7 && sel[4] == 2 && sel[7] == 9 && sel[8] == 3 && depth == 2 &&
              sel[5] < sel[1] && px(30, 30) == 0,
          "선택 모드 (glRenderMode(GL_SELECT), 이름 스택, 맞은 기록, 그리지는 않음)");

    /* feedback: what would be drawn, as numbers */
    float fb[32];
    memset(fb, 0, sizeof fb);
    glFeedbackBuffer(32, GL_2D, fb);
    glRenderMode(GL_FEEDBACK);
    glPassThrough(5);
    glBegin(GL_POINTS);
    glVertex2f(10.5f, 20.5f);
    glEnd();
    glBegin(GL_LINES);
    glVertex2f(1, 2), glVertex2f(3, 4);
    glEnd();
    GLint vals = glRenderMode(GL_RENDER);
    report("feedback", (unsigned)vals, 10);
    check(vals == 10 && fb[0] == GL_PASS_THROUGH_TOKEN && fb[1] == 5 && fb[2] == GL_POINT_TOKEN && fabsf(fb[3] - 10.5f) < 1e-4f &&
              fabsf(fb[4] - 20.5f) < 1e-4f && fb[5] == GL_LINE_RESET_TOKEN && fabsf(fb[6] - 1) < 1e-4f && fabsf(fb[9] - 4) < 1e-4f,
          "피드백 모드 (glFeedbackBuffer, glPassThrough, 점과 선 토큰)");

    /* evaluators: a line from a degree-1 curve, coloured red to blue */
    reset();
    static const float ends[6] = { 10, 100.5f, 0, 150, 100.5f, 0 };
    static const float cols[8] = { 1, 0, 0, 1, 0, 0, 1, 1 };
    glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 2, ends);
    glMap1f(GL_MAP1_COLOR_4, 0, 1, 4, 2, cols);
    glEnable(GL_MAP1_VERTEX_3);
    glEnable(GL_MAP1_COLOR_4);
    glMapGrid1f(14, 0, 1);
    glEvalMesh1(GL_LINE, 0, 14);
    glDisable(GL_MAP1_COLOR_4);
    unsigned l0 = px(12, 100), lm = px(80, 100), l1 = px(148, 100);
    report("eval mid", lm, 0x800080);
    check((l0 >> 16) > 0xF0 && near(lm, 0x800080, 3) && (l1 & 255) > 0xF0 && px(80, 98) == 0,
          "이밸류에이터 곡선 (glMap1f, glMapGrid1f, glEvalMesh1, 색 지도)");

    /* a patch, filled */
    static const float corners[12] = { 10, 10, 0, 60, 10, 0, 10, 50, 0, 60, 50, 0 };
    glMap2f(GL_MAP2_VERTEX_3, 0, 1, 3, 2, 0, 1, 6, 2, corners);
    glEnable(GL_MAP2_VERTEX_3);
    glColor3f(0, 1, 0);
    glMapGrid2f(4, 0, 1, 4, 0, 1);
    glEvalMesh2(GL_FILL, 0, 4, 0, 4);
    GLint ord[2] = { 0, 0 }, segs[2] = { 0, 0 };
    glGetMapiv(GL_MAP2_VERTEX_3, GL_ORDER, ord);
    glGetIntegerv(GL_MAP2_GRID_SEGMENTS, segs);
    float dom[4] = { 0, 0, 0, 0 };
    glGetMapfv(GL_MAP2_VERTEX_3, GL_DOMAIN, dom);
    glDisable(GL_MAP2_VERTEX_3);
    glDisable(GL_MAP1_VERTEX_3);
    check(px(30, 30) == 0x00FF00 && px(59, 49) == 0x00FF00 && px(70, 30) == 0 && px(30, 55) == 0 && ord[0] == 2 &&
              ord[1] == 2 && segs[0] == 4 && dom[1] == 1,
          "이밸류에이터 면 (glMap2f, glEvalMesh2(GL_FILL), glGetMapiv)");

    /* one point of the curve by hand */
    glEnable(GL_MAP1_VERTEX_3);
    glColor3f(1, 1, 0);
    glBegin(GL_POINTS);
    glEvalCoord1f(0.5f);                /* (80, 100.5) */
    glEnd();
    glDisable(GL_MAP1_VERTEX_3);
    check(px(80, 100) == 0xFFFF00, "glEvalCoord1f");

    /* pixel transfer: red halved on the way in */
    reset();
    static const unsigned char white[64] = {
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    };
    glRasterPos2i(10, 10);
    glPixelTransferf(GL_RED_SCALE, 0.5f);
    glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, white);
    float rs = 0;
    glGetFloatv(GL_RED_SCALE, &rs);
    glPixelTransferf(GL_RED_SCALE, 1);
    unsigned scaled = px(11, 11);
    report("red scale", scaled, 0x80FFFF);
    check(near(scaled, 0x80FFFF, 1) && rs == 0.5f, "픽셀 전송 (glPixelTransferf(GL_RED_SCALE))");

    /* the red-to-red map turns red off; with GL_MAP_COLOR on, the other
     * three maps apply too, so they are set to leave their colour alone */
    static const float off[2] = { 1, 0 }, same[2] = { 0, 1 };
    glPixelMapfv(GL_PIXEL_MAP_R_TO_R, 2, off);
    glPixelMapfv(GL_PIXEL_MAP_G_TO_G, 2, same);
    glPixelMapfv(GL_PIXEL_MAP_B_TO_B, 2, same);
    glPixelMapfv(GL_PIXEL_MAP_A_TO_A, 2, same);
    glPixelTransferi(GL_MAP_COLOR, GL_TRUE);
    glRasterPos2i(20, 10);
    glDrawPixels(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glPixelTransferi(GL_MAP_COLOR, GL_FALSE);
    GLint msz = 0;
    glGetIntegerv(GL_PIXEL_MAP_R_TO_R_SIZE, &msz);
    float mv[2] = { 0, 0 };
    glGetPixelMapfv(GL_PIXEL_MAP_R_TO_R, mv);
    report("r map", px(21, 11), 0x00FFFF);
    check(px(21, 11) == 0x00FFFF && msz == 2 && mv[0] == 1 && mv[1] == 0, "픽셀 지도 (glPixelMapfv, GL_MAP_COLOR)");

    /* colour indices through the I_TO_* maps: index 2 is green */
    static const float ir[4] = { 0, 0, 0, 0 }, ig[4] = { 0, 0, 1, 0 }, ia[4] = { 1, 1, 1, 1 };
    glPixelMapfv(GL_PIXEL_MAP_I_TO_R, 4, ir);
    glPixelMapfv(GL_PIXEL_MAP_I_TO_G, 4, ig);
    glPixelMapfv(GL_PIXEL_MAP_I_TO_B, 4, ir);
    glPixelMapfv(GL_PIXEL_MAP_I_TO_A, 4, ia);
    static const unsigned char idx[4] = { 2, 2, 2, 2 };
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2i(30, 10);
    glDrawPixels(2, 2, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
    unsigned ci = px(30, 10);
    /* and the same index moved by GL_INDEX_OFFSET: 1 + 1 */
    static const unsigned char one[4] = { 1, 1, 1, 1 };
    glPixelTransferi(GL_INDEX_OFFSET, 1);
    glRasterPos2i(40, 10);
    glDrawPixels(2, 2, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, one);
    glPixelTransferi(GL_INDEX_OFFSET, 0);
    check(ci == 0x00FF00 && px(41, 11) == 0x00FF00, "색 번호 그림 (GL_COLOR_INDEX, GL_PIXEL_MAP_I_TO_G, GL_INDEX_OFFSET)");

    /* unpacking from the middle of a bigger image */
    static const unsigned char strip[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255 };
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 4);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 2);
    glRasterPos2i(50, 10);
    glDrawPixels(2, 1, GL_RGBA, GL_UNSIGNED_BYTE, strip);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    /* and packing into the middle of one */
    unsigned char outp[16];
    memset(outp, 0x11, sizeof outp);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 1);
    glReadPixels(50, 10, 2, 1, GL_RGB, GL_UNSIGNED_BYTE, outp);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    check(px(50, 10) == 0x0000FF && px(51, 10) == 0xFFFF00 && outp[0] == 0x11 && outp[2] == 0x11 && outp[5] == 255 &&
              outp[6] == 255 && outp[8] == 0,
          "픽셀 저장 옵션 (GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS)");

    /* a 1-bit bitmap, least significant bit first */
    glPixelStorei(GL_UNPACK_LSB_FIRST, GL_TRUE);
    static const unsigned char bits[1] = { 0x01 };   /* the leftmost pixel only */
    glColor3f(1, 0, 1);
    glRasterPos2i(60, 10);
    glBitmap(8, 1, 0, 0, 0, 0, bits);
    glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);
    check(px(60, 10) == 0xFF00FF && px(61, 10) == 0 && px(67, 10) == 0, "glBitmap (GL_UNPACK_LSB_FIRST)");
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    /* depth and stencil values written with glDrawPixels */
    reset();
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    static const float quarter[4] = { 0.25f, 0.25f, 0.25f, 0.25f };
    glColor3f(0, 1, 1);
    glRasterPos2i(100, 10);
    glDrawPixels(2, 2, GL_DEPTH_COMPONENT, GL_FLOAT, quarter);
    float dv = 0;
    glReadPixels(101, 11, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &dv);
    unsigned dc_col = px(101, 11);
    static const unsigned char five[4] = { 5, 5, 5, 5 };
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2i(120, 10);
    glDrawPixels(2, 2, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, five);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    unsigned char sv = 0;
    glReadPixels(121, 11, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &sv);
    check(fabsf(dv - 0.25f) < 1e-5f && dc_col == 0x00FFFF && sv == 5 && px(121, 11) == 0,
          "깊이·스텐실 값 그리기 (glDrawPixels(GL_DEPTH_COMPONENT, GL_STENCIL_INDEX))");

    /* glCopyPixels: colour, depth and stencil */
    glColor3f(1, 0, 0);
    glDepthFunc(GL_LESS);
    glDisable(GL_DEPTH_TEST);
    quad(10, 60, 20, 70, 0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glRasterPos2i(40, 60);
    glCopyPixels(10, 60, 10, 10, GL_COLOR);
    glRasterPos2i(110, 10);
    glCopyPixels(100, 10, 2, 2, GL_DEPTH);
    glRasterPos2i(130, 10);
    glCopyPixels(120, 10, 2, 2, GL_STENCIL);
    float dv2 = 0;
    unsigned char sv2 = 0;
    glReadPixels(111, 11, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &dv2);
    glReadPixels(131, 11, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &sv2);
    glDepthFunc(GL_LESS);
    glDisable(GL_DEPTH_TEST);
    check(px(45, 65) == 0xFF0000 && px(35, 65) == 0 && fabsf(dv2 - 0.25f) < 1e-5f && sv2 == 5,
          "glCopyPixels (GL_COLOR, GL_DEPTH, GL_STENCIL)");

    /* the new commands in a display list: they record their data, so
     * changing the arrays afterwards changes nothing */
    reset();
    float lends[6] = { 10, 30.5f, 0, 90, 30.5f, 0 };
    unsigned char img[16];
    memset(img, 255, sizeof img);
    GLuint dl = glGenLists(1);
    glNewList(dl, GL_COMPILE);
    glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 2, lends);
    glEnable(GL_MAP1_VERTEX_3);
    glMapGrid1f(8, 0, 1);
    glEvalMesh1(GL_LINE, 0, 8);
    glDisable(GL_MAP1_VERTEX_3);
    glPixelTransferf(GL_GREEN_SCALE, 0);
    glRasterPos2i(10, 60);
    glDrawPixels(2, 2, GL_RGBA, GL_UNSIGNED_BYTE, img);
    glPixelTransferf(GL_GREEN_SCALE, 1);
    glClearAccum(0, 0, 1, 1);
    glEndList();
    lends[1] = lends[4] = 80.5f;
    memset(img, 0, sizeof img);
    unsigned before = px(50, 30);
    glCallList(dl);
    float acc[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_ACCUM_CLEAR_VALUE, acc);
    unsigned dlp = px(11, 61);
    report("list pixels", dlp, 0xFF00FF);
    check(before == 0 && px(50, 30) == 0xFFFFFF && px(50, 80) == 0 && dlp == 0xFF00FF && acc[2] == 1,
          "디스플레이 리스트 안의 glMap1f, glEvalMesh1, glDrawPixels, glPixelTransferf, glClearAccum");
    glDeleteLists(dl, 1);

    /* getters */
    GLint ldif[4] = { 0, 0, 0, 0 }, cut = 0, mspec[4] = { 0, 0, 0, 0 };
    glGetLightiv(GL_LIGHT0, GL_DIFFUSE, ldif);
    glGetLightiv(GL_LIGHT0, GL_SPOT_CUTOFF, &cut);
    glGetMaterialiv(GL_FRONT, GL_SPECULAR, mspec);
    check(ldif[0] == 0x7FFFFFFF && cut == 180 && mspec[0] == 0 && mspec[3] == 0x7FFFFFFF,
          "glGetLightiv, glGetMaterialiv");

    GLuint lst = glGenLists(1);
    glListBase(5);
    glNewList(lst, GL_COMPILE);
    GLint lmode = 0, lindex = 0;
    glGetIntegerv(GL_LIST_MODE, &lmode);
    glGetIntegerv(GL_LIST_INDEX, &lindex);
    glEndList();
    GLint lbase = 0, lmode2 = 1;
    glGetIntegerv(GL_LIST_BASE, &lbase);
    glGetIntegerv(GL_LIST_MODE, &lmode2);
    glListBase(0);
    glDeleteLists(lst, 1);
    check(lmode == GL_COMPILE && lindex == (GLint)lst && lbase == 5 && lmode2 == 0, "GL_LIST_MODE, GL_LIST_INDEX, GL_LIST_BASE");

    GLint align = 0, cdepth = 1;
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glGetIntegerv(GL_CLIENT_ATTRIB_STACK_DEPTH, &cdepth);
    glPopClientAttrib();
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    check(align == 4 && cdepth == 1 && glGetError() == GL_NO_ERROR, "glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT)");
}

/* ---- OpenGL 1.2 to 1.4, through wglGetProcAddress ---- */
#define X_UNSIGNED_SHORT_5_6_5 0x8363
#define X_UNSIGNED_SHORT_4_4_4_4_REV 0x8365
#define X_UNSIGNED_INT_8_8_8_8 0x8035
#define X_MIRRORED_REPEAT 0x8370
#define X_CLAMP_TO_BORDER 0x812D
#define X_TEXTURE_BASE_LEVEL 0x813C
#define X_TEXTURE_MAX_LEVEL 0x813D
#define X_TEXTURE_MIN_LOD 0x813A
#define X_TEXTURE_LOD_BIAS 0x8501
#define X_TEXTURE_FILTER_CONTROL 0x8500
#define X_CONSTANT_COLOR 0x8001
#define X_FUNC_ADD 0x8006
#define X_MIN 0x8007
#define X_MAX 0x8008
#define X_BLEND_EQUATION 0x8009
#define X_FUNC_SUBTRACT 0x800A
#define X_FUNC_REVERSE_SUBTRACT 0x800B
#define X_BLEND_COLOR 0x8005
#define X_COLOR_SUM 0x8458
#define X_CURRENT_SECONDARY_COLOR 0x8459
#define X_LIGHT_MODEL_COLOR_CONTROL 0x81F8
#define X_SINGLE_COLOR 0x81F9
#define X_SEPARATE_SPECULAR_COLOR 0x81FA
#define X_FOG_COORDINATE_SOURCE 0x8450
#define X_FOG_COORDINATE 0x8451
#define X_FRAGMENT_DEPTH 0x8452
#define X_FOG_COORDINATE_ARRAY 0x8457
#define X_SECONDARY_COLOR_ARRAY 0x845E
#define X_POINT_SIZE_MAX 0x8127
#define X_POINT_DISTANCE_ATTENUATION 0x8129

typedef void(WINAPI *PF4F)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void(WINAPI *PF3F)(GLfloat, GLfloat, GLfloat);
typedef void(WINAPI *PF1F)(GLfloat);
typedef void(WINAPI *PF1E)(GLenum);
typedef void(WINAPI *PF4E)(GLenum, GLenum, GLenum, GLenum);
typedef void(WINAPI *PF2I)(GLint, GLint);
typedef void(WINAPI *PFEFV)(GLenum, const GLfloat *);
typedef void(WINAPI *PFEF)(GLenum, GLfloat);
typedef void(WINAPI *PFMAT)(const GLfloat *);
typedef void(WINAPI *PFPTR3)(GLint, GLenum, GLsizei, const void *);
typedef void(WINAPI *PFPTR2)(GLenum, GLsizei, const void *);
typedef void(WINAPI *PFRANGE)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *);
typedef void(WINAPI *PFMULTI)(GLenum, const GLint *, const GLsizei *, GLsizei);
typedef int(WINAPI *PFSWAP)(int);
typedef int(WINAPI *PFGETSWAP)(void);
typedef const char *(WINAPI *PFEXTS)(void *);

static void *gp(const char *n) { return wglGetProcAddress(n); }

/* a 2D texture from pixels as given, nearest filtering, bound and on */
static GLuint tex2(int w, int h, GLenum format, GLenum type, const void *p)
{
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, format, type, p);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    return t;
}

/* a quad from (x0, y0) to (x1, y1) with s from s0 to s1 */
static void squad(float x0, float y0, float x1, float y1, float s0, float s1)
{
    glBegin(GL_QUADS);
    glTexCoord2f(s0, 0), glVertex2f(x0, y0);
    glTexCoord2f(s1, 0), glVertex2f(x1, y0);
    glTexCoord2f(s1, 1), glVertex2f(x1, y1);
    glTexCoord2f(s0, 1), glVertex2f(x0, y1);
    glEnd();
}

static void gl12_14(void)
{
    /* packed pixels (1.2): 5_6_5, 4_4_4_4_REV in BGRA order, 8_8_8_8 */
    reset();
    static const unsigned short p565[2] = { 0xF800, 0x001F };   /* red, blue */
    GLuint t = tex2(2, 1, GL_RGB, X_UNSIGNED_SHORT_5_6_5, p565);
    squad(0, 0, 40, 10, 0, 1);
    static const unsigned short p4444[2] = { 0xF0F0, 0xFF00 }; /* B0 G15 R0 A15: green; R15 A15: red */
    tex2(2, 1, GL_BGRA, X_UNSIGNED_SHORT_4_4_4_4_REV, p4444);
    squad(0, 10, 40, 20, 0, 1);
    static const unsigned p8888[2] = { 0xFF0000FFu, 0x00FF00FFu };  /* R in the top byte: red, green */
    tex2(2, 1, GL_RGBA, X_UNSIGNED_INT_8_8_8_8, p8888);
    squad(0, 20, 40, 30, 0, 1);
    unsigned short back = 0;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(5, 5, 1, 1, GL_RGB, X_UNSIGNED_SHORT_5_6_5, &back);
    check(px(5, 5) == 0xFF0000 && px(35, 5) == 0x0000FF && px(5, 15) == 0x00FF00 && px(35, 15) == 0xFF0000 &&
              px(5, 25) == 0xFF0000 && px(35, 25) == 0x00FF00 && back == 0xF800,
          "묶음 픽셀 형식 (5_6_5, 4_4_4_4_REV, 8_8_8_8, 읽기)");
    glPixelStorei(GL_PACK_ALIGNMENT, 4);

    /* mirrored repeat and the border colour (1.4, 1.3) */
    reset();
    static const unsigned char rb[8] = { 255, 0, 0, 255, 0, 0, 255, 255 };
    tex2(2, 1, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, X_MIRRORED_REPEAT);
    squad(0, 0, 80, 10, 0, 2);
    check(px(10, 5) == 0xFF0000 && px(30, 5) == 0x0000FF && px(50, 5) == 0x0000FF && px(70, 5) == 0xFF0000,
          "GL_MIRRORED_REPEAT: 텍스처가 거울처럼 되풀이됨");
    static const float green[4] = { 0, 1, 0, 1 };
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, X_CLAMP_TO_BORDER);
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, green);
    squad(0, 10, 80, 20, 0, 2);
    float bc[4] = { 0, 0, 0, 0 };
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, bc);
    check(px(10, 15) == 0xFF0000 && px(30, 15) == 0x0000FF && px(50, 15) == 0x00FF00 && px(70, 15) == 0x00FF00 &&
              bc[1] == 1 && bc[0] == 0,
          "GL_CLAMP_TO_BORDER와 테두리 색");

    /* levels: the base level, the LOD bias and the smallest LOD (1.2, 1.4) */
    reset();
    static unsigned char l0[4 * 4 * 4], l1[2 * 2 * 4], l2[4];
    for (int i = 0; i < 16; i++) l0[i * 4] = 255, l0[i * 4 + 3] = 255;
    for (int i = 0; i < 4; i++) l1[i * 4 + 1] = 255, l1[i * 4 + 3] = 255;
    l2[2] = 255, l2[3] = 255;
    GLuint lt = tex2(4, 4, GL_RGBA, GL_UNSIGNED_BYTE, l0);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, l1);
    glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, l2);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    squad(0, 0, 4, 4, 0, 1);                            /* one texel a pixel: level 0 */
    unsigned lod0 = px(1, 1);
    glTexParameterf(GL_TEXTURE_2D, X_TEXTURE_LOD_BIAS, 1);
    squad(10, 0, 14, 4, 0, 1);                          /* biased by one: level 1 */
    unsigned lod1 = px(11, 1);
    glTexEnvf(X_TEXTURE_FILTER_CONTROL, X_TEXTURE_LOD_BIAS, 1);
    squad(20, 0, 24, 4, 0, 1);                          /* and the unit's bias too: level 2 */
    unsigned lod2 = px(21, 1);
    glTexEnvf(X_TEXTURE_FILTER_CONTROL, X_TEXTURE_LOD_BIAS, 0);
    glTexParameterf(GL_TEXTURE_2D, X_TEXTURE_LOD_BIAS, 0);
    glTexParameterf(GL_TEXTURE_2D, X_TEXTURE_MIN_LOD, 2);
    squad(30, 0, 34, 4, 0, 1);                          /* never finer than level 2 */
    unsigned minlod = px(31, 1);
    glTexParameterf(GL_TEXTURE_2D, X_TEXTURE_MIN_LOD, -1000);
    glTexParameteri(GL_TEXTURE_2D, X_TEXTURE_BASE_LEVEL, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    squad(40, 0, 44, 4, 0, 1);                          /* level 1 is the texture now */
    unsigned base = px(41, 1);
    GLint bl = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, X_TEXTURE_BASE_LEVEL, &bl);
    check(lod0 == 0xFF0000 && lod1 == 0x00FF00 && lod2 == 0x0000FF && minlod == 0x0000FF && base == 0x00FF00 && bl == 1,
          "밉맵 단계: LOD 치우침, 최소 LOD, 기본 단계");
    if (lod0 != 0xFF0000 || lod1 != 0x00FF00 || lod2 != 0x0000FF || minlod != 0x0000FF || base != 0x00FF00)
        printf("    (%06X %06X %06X %06X %06X)\n", lod0, lod1, lod2, minlod, base);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &lt);
    glDeleteTextures(1, &t);

    /* blending (1.2's imaging subset, 1.4): equations, a constant colour,
     * separate factors for alpha */
    PF1E eq = (PF1E)gp("glBlendEquation");
    PF4F bcol = (PF4F)gp("glBlendColor");
    PF4E bsep = (PF4E)gp("glBlendFuncSeparate");
    check(eq && bcol && bsep && gp("glBlendEquationEXT") && gp("glBlendFuncSeparateEXT"),
          "glBlendEquation, glBlendColor, glBlendFuncSeparate를 찾음");
    if (eq && bcol && bsep) {
        reset();
        glClearColor(0.5f, 0.5f, 0.5f, 0.25f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        glColor3f(0.25f, 0.75f, 0);
        static const GLenum eqs[4] = { X_FUNC_SUBTRACT, X_FUNC_REVERSE_SUBTRACT, X_MIN, X_MAX };
        for (int i = 0; i < 4; i++) {
            eq(eqs[i]);
            squad(i * 10.0f, 0, i * 10.0f + 10, 10, 0, 1);
        }
        GLint e = 0;
        glGetIntegerv(X_BLEND_EQUATION, &e);
        eq(X_FUNC_ADD);
        unsigned a = px(5, 5), b = px(15, 5), c = px(25, 5), d = px(35, 5);
        check(near(a, 0x003F00, 2) && near(b, 0x400080, 2) && near(c, 0x408000, 2) && near(d, 0x80BF80, 2) &&
                  e == X_MAX,
              "블렌드 식: 빼기, 거꾸로 빼기, 최소, 최대");
        if (!near(a, 0x003F00, 2) || !near(b, 0x400080, 2) || !near(c, 0x408000, 2) || !near(d, 0x80BF80, 2))
            printf("    (%06X %06X %06X %06X)\n", a, b, c, d);

        bcol(1, 0.5f, 0, 1);
        glBlendFunc(X_CONSTANT_COLOR, GL_ZERO);
        glColor3f(1, 1, 1);
        squad(50, 0, 60, 10, 0, 1);
        float bc2[4] = { 0, 0, 0, 0 };
        glGetFloatv(X_BLEND_COLOR, bc2);
        check(near(px(55, 5), 0xFF8000, 1) && bc2[1] == 0.5f, "상수 블렌드 색 (GL_CONSTANT_COLOR)");

        /* the colour replaced, the alpha kept */
        bsep(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);
        glColor4f(1, 0, 0, 1);
        squad(70, 0, 80, 10, 0, 1);
        unsigned char rgba[4] = { 0, 0, 0, 0 };
        glReadPixels(75, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        check(rgba[0] == 255 && rgba[1] == 0 && rgba[3] >= 63 && rgba[3] <= 65, "색과 알파를 따로 섞기 (glBlendFuncSeparate)");
        glBlendFunc(GL_ONE, GL_ZERO);
        glDisable(GL_BLEND);
    }

    /* the secondary colour, added after texturing (1.4) */
    PF3F sec = (PF3F)gp("glSecondaryColor3f");
    PF1F fogc = (PF1F)gp("glFogCoordf");
    PFPTR3 secp = (PFPTR3)gp("glSecondaryColorPointer");
    PFPTR2 fogp = (PFPTR2)gp("glFogCoordPointer");
    check(sec && fogc && secp && fogp && gp("glSecondaryColor3ubEXT") && gp("glFogCoordfEXT"),
          "보조 색과 안개 좌표 함수를 찾음");
    if (sec && fogc && secp && fogp) {
        reset();
        glColor3f(0.5f, 0, 0);
        sec(0, 0.5f, 0);
        squad(0, 0, 10, 10, 0, 1);
        glEnable(X_COLOR_SUM);
        squad(10, 0, 20, 10, 0, 1);
        float cs[4] = { 0, 0, 0, 0 };
        glGetFloatv(X_CURRENT_SECONDARY_COLOR, cs);
        check(near(px(5, 5), 0x800000, 1) && near(px(15, 5), 0x808000, 1) && glIsEnabled(X_COLOR_SUM) && cs[1] == 0.5f,
              "보조 색을 더하기 (GL_COLOR_SUM)");
        glDisable(X_COLOR_SUM);

        /* lit, with a black texture: the specular light only shows when
         * it is kept apart and added after the texture */
        static const unsigned char black[4] = { 0, 0, 0, 255 };
        GLuint bt = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black);
        static const float dir[4] = { 0, 0, 1, 0 }, one[4] = { 1, 1, 1, 1 }, none[4] = { 0, 0, 0, 1 };
        glEnable(GL_LIGHTING);
        glEnable(GL_LIGHT0);
        glLightfv(GL_LIGHT0, GL_POSITION, dir);
        glLightfv(GL_LIGHT0, GL_SPECULAR, one);
        glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, one);
        glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, none);
        glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 0);
        glNormal3f(0, 0, 1);
        squad(30, 0, 40, 10, 0, 1);
        glLightModeli(X_LIGHT_MODEL_COLOR_CONTROL, X_SEPARATE_SPECULAR_COLOR);
        squad(40, 0, 50, 10, 0, 1);
        GLint ctl = 0;
        glGetIntegerv(X_LIGHT_MODEL_COLOR_CONTROL, &ctl);
        check(px(35, 5) == 0x000000 && near(px(45, 5), 0xFFFFFF, 1) && ctl == X_SEPARATE_SPECULAR_COLOR,
              "반사광을 텍스처 뒤에 더하기 (GL_SEPARATE_SPECULAR_COLOR)");
        glLightModeli(X_LIGHT_MODEL_COLOR_CONTROL, X_SINGLE_COLOR);
        glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, none);
        glDisable(GL_LIGHT0);
        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glDeleteTextures(1, &bt);

        /* fog by a coordinate given with the vertex */
        reset();
        static const float blue[4] = { 0, 0, 1, 1 };
        glEnable(GL_FOG);
        glFogi(GL_FOG_MODE, GL_LINEAR);
        glFogf(GL_FOG_START, 0);
        glFogf(GL_FOG_END, 10);
        glFogfv(GL_FOG_COLOR, blue);
        squad(0, 0, 10, 10, 0, 1);                      /* by depth: at the eye, no fog */
        glFogi(X_FOG_COORDINATE_SOURCE, X_FOG_COORDINATE);
        fogc(5);
        squad(10, 0, 20, 10, 0, 1);                     /* half way */
        GLint src = 0;
        glGetIntegerv(X_FOG_COORDINATE_SOURCE, &src);
        check(px(5, 5) == 0xFFFFFF && near(px(15, 5), 0x8080FF, 1) && src == X_FOG_COORDINATE,
              "안개 좌표 (GL_FOG_COORDINATE)");

        /* both from arrays */
        static const float vx[8] = { 30, 0, 40, 0, 40, 10, 30, 10 };
        static const float fc[4] = { 10, 10, 10, 10 };              /* all fog */
        static const unsigned char sc[12] = { 0, 255, 0, 0, 255, 0, 0, 255, 0, 0, 255, 0 };
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, vx);
        glEnableClientState(X_FOG_COORDINATE_ARRAY);
        fogp(GL_FLOAT, 0, fc);
        glDrawArrays(GL_QUADS, 0, 4);
        glDisableClientState(X_FOG_COORDINATE_ARRAY);
        glDisable(GL_FOG);
        glFogi(X_FOG_COORDINATE_SOURCE, X_FRAGMENT_DEPTH);
        glTranslatef(20, 0, 0);
        glColor3f(1, 0, 0);
        glEnable(X_COLOR_SUM);
        glEnableClientState(X_SECONDARY_COLOR_ARRAY);
        secp(3, GL_UNSIGNED_BYTE, 0, sc);
        glDrawArrays(GL_QUADS, 0, 4);
        glDisableClientState(X_SECONDARY_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
        glDisable(X_COLOR_SUM);
        glLoadIdentity();
        check(px(35, 5) == 0x0000FF && px(55, 5) == 0xFFFF00, "안개 좌표와 보조 색을 배열로");

        /* in a display list */
        GLuint dl = glGenLists(1);
        glNewList(dl, GL_COMPILE);
        sec(0.25f, 0.5f, 1);
        glEndList();
        sec(0, 0, 0);
        glCallList(dl);
        glGetFloatv(X_CURRENT_SECONDARY_COLOR, cs);
        glDeleteLists(dl, 1);
        sec(0, 0, 0);
        check(cs[0] == 0.25f && cs[2] == 1, "디스플레이 리스트 안의 glSecondaryColor");
    }

    /* the raster position in window coordinates (1.4) */
    PF2I wpos = (PF2I)gp("glWindowPos2i");
    if (wpos) {
        reset();
        static const unsigned char red4[16] = { 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255 };
        glMatrixMode(GL_MODELVIEW);
        glTranslatef(1000, 1000, 0);                    /* the matrices don't matter */
        wpos(20, 30);
        glDrawPixels(2, 2, GL_RGBA, GL_UNSIGNED_BYTE, red4);
        float rp[4] = { 0, 0, 0, 0 };
        glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
        glLoadIdentity();
        check(px(20, 30) == 0xFF0000 && px(21, 31) == 0xFF0000 && rp[0] == 20 && rp[1] == 30, "glWindowPos2i");
    } else
        check(0, "glWindowPos2i");

    /* points that shrink with distance (1.4) */
    PFEFV pparam = (PFEFV)gp("glPointParameterfv");
    PFEF pparamf = (PFEF)gp("glPointParameterf");
    if (pparam && pparamf) {
        reset();
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(-80, 80, -60, 60, -10, 10);
        glMatrixMode(GL_MODELVIEW);
        glPointSize(8);
        glBegin(GL_POINTS);
        glVertex3f(0, 0, -2);
        glEnd();
        int big = px(83, 60) == 0xFFFFFF;
        glClear(GL_COLOR_BUFFER_BIT);
        static const float att[3] = { 0, 0, 1 };        /* 1 / d^2: two away, half the size */
        pparam(X_POINT_DISTANCE_ATTENUATION, att);
        glBegin(GL_POINTS);
        glVertex3f(0, 0, -2);
        glEnd();
        int half = px(81, 60) == 0xFFFFFF && px(83, 60) == 0;
        glClear(GL_COLOR_BUFFER_BIT);
        pparamf(X_POINT_SIZE_MAX, 2);
        glBegin(GL_POINTS);
        glVertex3f(0, 0, -2);
        glEnd();
        int capped = px(80, 60) == 0xFFFFFF && px(81, 60) == 0;
        static const float att1[3] = { 1, 0, 0 };
        pparam(X_POINT_DISTANCE_ATTENUATION, att1);
        pparamf(X_POINT_SIZE_MAX, 64);
        glPointSize(1);
        check(big && half && capped, "점 크기 감쇠와 최대 크기 (glPointParameterfv)");
    } else
        check(0, "glPointParameterfv");

    /* rows first, and several draws in one call */
    PFMAT ltm = (PFMAT)gp("glLoadTransposeMatrixf");
    PFRANGE range = (PFRANGE)gp("glDrawRangeElements");
    PFMULTI multi = (PFMULTI)gp("glMultiDrawArrays");
    if (ltm && range && multi) {
        reset();
        static const float tm[16] = { 1, 0, 0, 10, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };   /* x + 10 */
        ltm(tm);
        float mv[16];
        glGetFloatv(GL_MODELVIEW_MATRIX, mv);
        static const float v2[16] = { 0, 0, 10, 0, 10, 10, 0, 10, 30, 0, 40, 0, 40, 10, 30, 10 };
        static const unsigned short idx[4] = { 4, 5, 6, 7 };
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, v2);
        static const GLint first[2] = { 0, 4 };
        static const GLsizei count[2] = { 4, 4 };
        multi(GL_QUADS, first, count, 2);
        int both = px(15, 5) == 0xFFFFFF && px(45, 5) == 0xFFFFFF && px(30, 5) == 0;
        glClear(GL_COLOR_BUFFER_BIT);
        range(GL_QUADS, 4, 7, 4, GL_UNSIGNED_SHORT, idx);
        int ranged = px(45, 5) == 0xFFFFFF && px(15, 5) == 0;
        glDisableClientState(GL_VERTEX_ARRAY);
        glLoadIdentity();
        check(mv[12] == 10 && both && ranged, "glLoadTransposeMatrixf, glMultiDrawArrays, glDrawRangeElements");
    } else
        check(0, "glLoadTransposeMatrixf, glMultiDrawArrays, glDrawRangeElements");

    /* the names a game looks up, and wgl's */
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    PFEXTS wext = (PFEXTS)gp("wglGetExtensionsStringARB");
    PFSWAP swap = (PFSWAP)gp("wglSwapIntervalEXT");
    PFGETSWAP getswap = (PFGETSWAP)gp("wglGetSwapIntervalEXT");
    int sw = swap && getswap && swap(1) && getswap() == 1;
    if (swap) swap(0);
    check(ext && strstr(ext, "GL_EXT_blend_minmax") && strstr(ext, "GL_ARB_texture_mirrored_repeat") && wext &&
              strstr(wext(wglGetCurrentDC()), "WGL_EXT_swap_control") && sw && gp("glActiveTexture") &&
              gp("glMultiTexCoord2fv") && !gp("glNoSuchFunction"),
          "확장 문자열, wglGetExtensionsStringARB, wglSwapIntervalEXT, 1.3 이름");
}


/* ---- GL_COMBINE (1.3: ARB_texture_env_combine, _dot3, _crossbar) ---- */
#define X_COMBINE 0x8570
#define X_COMBINE_RGB 0x8571
#define X_COMBINE_ALPHA 0x8572
#define X_RGB_SCALE 0x8573
#define X_ADD_SIGNED 0x8574
#define X_INTERPOLATE 0x8575
#define X_CONSTANT 0x8576
#define X_PRIMARY_COLOR 0x8577
#define X_PREVIOUS 0x8578
#define X_SOURCE0_RGB 0x8580
#define X_SOURCE1_RGB 0x8581
#define X_SOURCE2_RGB 0x8582
#define X_SOURCE0_ALPHA 0x8588
#define X_SOURCE1_ALPHA 0x8589
#define X_OPERAND2_RGB 0x8592
#define X_SUBTRACT 0x84E7
#define X_DOT3_RGB 0x86AE
#define X_TEXTURE0 0x84C0
#define X_TEXTURE1 0x84C1

static void env_default(void)
{
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_ALPHA, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_RGB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE1_RGB, X_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE2_RGB, X_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_ALPHA, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE1_ALPHA, X_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, X_OPERAND2_RGB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, X_RGB_SCALE, 1);
}

static void combine_checks(void)
{
    /* INTERPOLATE: the texture's red and the vertex's blue mixed by the constant's alpha */
    reset();
    static const unsigned char red[4] = { 255, 0, 0, 255 };
    GLuint t = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, red);
    static const float k[4] = { 0, 0, 0, 0.25f };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, k);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, X_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, X_INTERPOLATE);
    glColor3f(0, 0, 1);
    squad(0, 0, 10, 10, 0, 1);
    GLint fn = 0, op2 = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, X_COMBINE_RGB, &fn);
    glGetTexEnviv(GL_TEXTURE_ENV, X_OPERAND2_RGB, &op2);
    check(near(px(5, 5), 0x4000BF, 1) && fn == X_INTERPOLATE && op2 == GL_SRC_ALPHA, "GL_COMBINE: INTERPOLATE");

    /* ADD_SIGNED, doubled */
    static const unsigned char mid[4] = { 128, 191, 64, 255 };
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, mid);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, X_ADD_SIGNED);
    glTexEnvi(GL_TEXTURE_ENV, X_RGB_SCALE, 2);
    glColor3f(0.5f, 0.5f, 0.5f);
    squad(10, 0, 20, 10, 0, 1);
    glTexEnvi(GL_TEXTURE_ENV, X_RGB_SCALE, 1);
    check(near(px(15, 5), 0xFFFF81, 2), "GL_COMBINE: ADD_SIGNED와 RGB_SCALE 2");
    if (!near(px(15, 5), 0xFFFF81, 2)) printf("    (%06X)\n", px(15, 5));

    /* SUBTRACT on alpha: the constant's 1 less the texture's 0.25 */
    static const unsigned char quarter[4] = { 0, 0, 0, 64 };
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, quarter);
    static const float k1[4] = { 0, 0, 0, 1 };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, k1);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_ALPHA, X_SUBTRACT);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_ALPHA, X_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE1_ALPHA, GL_TEXTURE);
    squad(20, 0, 30, 10, 0, 1);
    unsigned char rgba[4] = { 0, 0, 0, 0 };
    glReadPixels(25, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    check(rgba[3] >= 190 && rgba[3] <= 192, "GL_COMBINE: 알파의 SUBTRACT");

    /* DOT3: a normal map's texel against a light direction in the colour */
    static const unsigned char up[4] = { 128, 128, 255, 255 };   /* the normal (0, 0, 1) */
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, up);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_ALPHA, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_ALPHA, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, X_SOURCE1_ALPHA, X_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, X_DOT3_RGB);
    glColor3ub(128, 128, 255);                          /* light along the normal: full */
    squad(30, 0, 40, 10, 0, 1);
    glColor3ub(255, 128, 128);                          /* light from the side: none */
    squad(40, 0, 50, 10, 0, 1);
    check(near(px(35, 5), 0xFFFFFF, 2) && near(px(45, 5), 0x000000, 3), "GL_COMBINE: DOT3_RGB (법선 지도 빛)");
    env_default();
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &t);

    /* the crossbar: unit 0 takes unit 1's texture, unit 1 passes it on */
    PF1E active = (PF1E)gp("glActiveTexture");
    typedef void(WINAPI * MTC2)(GLenum, GLfloat, GLfloat);
    MTC2 mtc = (MTC2)gp("glMultiTexCoord2f");
    if (active && mtc) {
        reset();
        static const unsigned char grn[4] = { 0, 255, 0, 255 };
        GLuint a = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, red);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, X_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, GL_REPLACE);
        glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_RGB, X_TEXTURE1);
        active(X_TEXTURE1);
        GLuint b = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, grn);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, X_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, X_COMBINE_RGB, GL_REPLACE);
        glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_RGB, X_PRIMARY_COLOR);
        glColor3f(0, 0, 1);
        glBegin(GL_QUADS);
        mtc(X_TEXTURE1, 0, 0), glVertex2f(0, 0);
        mtc(X_TEXTURE1, 1, 0), glVertex2f(10, 0);
        mtc(X_TEXTURE1, 1, 1), glVertex2f(10, 10);
        mtc(X_TEXTURE1, 0, 1), glVertex2f(0, 10);
        glEnd();
        unsigned prim = px(5, 5);                       /* unit 1 took the vertex colour */
        glTexEnvi(GL_TEXTURE_ENV, X_SOURCE0_RGB, X_PREVIOUS);
        squad(10, 0, 20, 10, 0, 1);
        unsigned cross = px(15, 5);                     /* unit 0's result: unit 1's green */
        env_default();
        glDisable(GL_TEXTURE_2D);
        active(X_TEXTURE0);
        env_default();
        glDisable(GL_TEXTURE_2D);
        glDeleteTextures(1, &a);
        glDeleteTextures(1, &b);
        check(prim == 0x0000FF && cross == 0x00FF00, "텍스처 유닛 사이 가로지르기 (crossbar), PRIMARY_COLOR");
        if (prim != 0x0000FF || cross != 0x00FF00) printf("    (%06X %06X)\n", prim, cross);
    } else
        check(0, "glActiveTexture");
}


/* ---- the fast rasterizer's cases: two units, alpha test, mipmaps mixed,
 * every depth function (DITTO_GL_EXACT=1 gives the same answers) ---- */
typedef void(WINAPI *PFMTC2F)(GLenum, GLfloat, GLfloat);

/* a quad with both units' coordinates from 0 to 1 */
static void mquad(PFMTC2F mtc, float x0, float y0, float x1, float y1)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), mtc(X_TEXTURE1, 0, 0), glVertex2f(x0, y0);
    glTexCoord2f(1, 0), mtc(X_TEXTURE1, 1, 0), glVertex2f(x1, y0);
    glTexCoord2f(1, 1), mtc(X_TEXTURE1, 1, 1), glVertex2f(x1, y1);
    glTexCoord2f(0, 1), mtc(X_TEXTURE1, 0, 1), glVertex2f(x0, y1);
    glEnd();
}

static void fast_path_checks(void)
{
    PF1E active = (PF1E)gp("glActiveTexture");
    PFMTC2F mtc = (PFMTC2F)gp("glMultiTexCoord2f");
    if (!active || !mtc) {
        check(0, "빠른 길: glActiveTexture, glMultiTexCoord2f");
        return;
    }

    /* unit 0 a colour by REPLACE, unit 1 a grey light map by MODULATE, BLEND and ADD */
    reset();
    static const unsigned char base[4] = { 200, 100, 50, 255 }, grey[4] = { 128, 128, 128, 255 };
    GLuint t0 = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, base);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    active(X_TEXTURE1);
    GLuint t1 = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, grey);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    mquad(mtc, 0, 0, 40, 20);
    unsigned mod = px(20, 10);
    static const float green[4] = { 0, 1, 0, 1 };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, green);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
    mquad(mtc, 40, 0, 80, 20);
    unsigned bl = px(60, 10);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x0104);   /* GL_ADD */
    mquad(mtc, 80, 0, 120, 20);
    unsigned add = px(100, 10);
    report("modulate", mod, 0x643219);
    report("blend", bl, 0x64B219);
    report("add", add, 0xFFE4B2);
    check(near(mod, 0x643219, 2) && near(bl, 0x64B219, 2) && near(add, 0xFFE4B2, 2),
          "두 텍스처 유닛: 색 REPLACE 위에 빛 지도 MODULATE, BLEND, ADD");

    /* alpha test with both units on: the clear half keeps the background */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    active(X_TEXTURE0);
    static const unsigned char half[8] = { 255, 0, 0, 0, 255, 0, 0, 255 };
    GLuint ta = tex2(2, 1, GL_RGBA, GL_UNSIGNED_BYTE, half);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glClearColor(0, 0, 1, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    mquad(mtc, 0, 30, 40, 50);
    unsigned clear_half = px(10, 40), solid_half = px(30, 40);
    glAlphaFunc(GL_LESS, 0.5f);
    mquad(mtc, 50, 30, 90, 50);
    unsigned less_clear = px(60, 40), less_solid = px(80, 40);
    glDisable(GL_ALPHA_TEST);
    glAlphaFunc(GL_ALWAYS, 0);
    glClearColor(0, 0, 0, 0);
    report("alpha", clear_half, 0x0000FF);
    report("alpha", solid_half, 0x800000);
    check(clear_half == 0x0000FF && near(solid_half, 0x800000, 1) && near(less_clear, 0x800000, 1) &&
              less_solid == 0x0000FF,
          "알파 검사와 두 번째 유닛 함께 (GREATER, LESS)");
    active(X_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    active(X_TEXTURE0);
    glDeleteTextures(1, &ta);
    glDeleteTextures(1, &t1);
    glDeleteTextures(1, &t0);

    /* half way between a red level 0 and blue level 1: lod 0.5 */
    reset();
    static unsigned char lvl[64 * 64 * 4];
    GLuint tm = 0;
    glGenTextures(1, &tm);
    glBindTexture(GL_TEXTURE_2D, tm);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int l = 0, n = 64; n >= 1; l++, n /= 2) {
        for (int i = 0; i < n * n; i++) lvl[4 * i] = l ? 0 : 255, lvl[4 * i + 1] = 0, lvl[4 * i + 2] = l ? 255 : 0, lvl[4 * i + 3] = 255;
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, lvl);
    }
    glEnable(GL_TEXTURE_2D);
    unsigned mix[2];
    for (int k = 0; k < 2; k++) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, k ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR);
        glBegin(GL_QUADS);                          /* 64 x 0.7071 texels over 32 pixels: rho = sqrt 2 */
        glTexCoord2f(0, 0), glVertex2f(40 * k, 0);
        glTexCoord2f(0.70711f, 0), glVertex2f(40 * k + 32, 0);
        glTexCoord2f(0.70711f, 0.70711f), glVertex2f(40 * k + 32, 32);
        glTexCoord2f(0, 0.70711f), glVertex2f(40 * k, 32);
        glEnd();
        mix[k] = px(40 * k + 16, 16);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glBegin(GL_QUADS);                              /* the same at lod 0.4 picks level 0 alone */
    glTexCoord2f(0, 0), glVertex2f(80, 0);
    glTexCoord2f(0.66f, 0), glVertex2f(112, 0);
    glTexCoord2f(0.66f, 0.66f), glVertex2f(112, 32);
    glTexCoord2f(0, 0.66f), glVertex2f(80, 32);
    glEnd();
    unsigned pick = px(96, 16);
    /* texture coordinates that overflow to infinity or NaN (Quake III's
       sky and environment maps can make them): drawn without crashing */
    volatile float big = 1e30f;
    float inf = big * big, nan = inf - inf;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    for (int k = 0; k < 2; k++) {
        float c = k ? nan : inf;
        glBegin(GL_TRIANGLES);
        glTexCoord2f(0, 0), glVertex2f(120, 0);
        glTexCoord2f(c, c), glVertex2f(152, 0);
        glTexCoord2f(0, c), glVertex2f(152, 32);
        glEnd();
    }
    check(1, "끝없이 큰 텍스처 좌표와 NaN 좌표도 그림 (밉맵 두 층 섞기)");
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tm);
    if (!near(mix[0], 0x80007F, 6) || !near(mix[1], 0x80007F, 6) || pick != 0xFF0000)
        printf("    (%06X %06X %06X)\n", mix[0], mix[1], pick);
    check(near(mix[0], 0x80007F, 6) && near(mix[1], 0x80007F, 6) && pick == 0xFF0000,
          "밉맵 두 층 섞기 (NEAREST_MIPMAP_LINEAR, LINEAR_MIPMAP_LINEAR)");

    /* every depth function, cleared to 0 with GEQUAL as GLQuake's z trick does */
    reset();
    glClearDepth(0);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    static const struct { GLenum f; float z; unsigned want; } zs[] = {
        { GL_GEQUAL, 0, 0xFF0000 },    /* 0.5 >= 0: drawn, depth 0.5 */
        { GL_GEQUAL, 0.4f, 0xFF0000 }, /* 0.3 < 0.5: not */
        { GL_GREATER, 0, 0xFF0000 },   /* equal: not */
        { GL_EQUAL, 0, 0x00FF00 },     /* equal: drawn */
        { GL_NOTEQUAL, 0, 0x00FF00 },  /* not */
        { GL_GREATER, -0.4f, 0x0000FF }, /* 0.7 > 0.5: drawn */
        { GL_LEQUAL, 0.4f, 0xFFFF00 },   /* 0.3 <= 0.7: drawn */
        { GL_NEVER, 0, 0xFFFF00 },
    };
    static const float cols[][3] = { { 1, 0, 0 }, { 0, 1, 1 }, { 1, 1, 1 }, { 0, 1, 0 }, { 1, 0, 1 }, { 0, 0, 1 },
                                     { 1, 1, 0 }, { 1, 1, 1 } };
    int zok = 1;
    for (int i = 0; i < 8; i++) {
        glDepthFunc(zs[i].f);
        glColor3fv(cols[i]);
        quad(0, 0, 20, 20, zs[i].z);
        unsigned got = px(10, 10);
        if (got != zs[i].want) printf("    (깊이 함수 %d: %06X, 기대 %06X)\n", i, got, zs[i].want), zok = 0;
    }
    glDepthFunc(GL_LESS);
    glClearDepth(1);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);
    glColor3f(1, 1, 1);
    check(zok, "깊이 비교 여덟 가지 (GLQuake의 GEQUAL 깊이 반 나누기 포함)");
}

/* ---- compressed textures (ARB_texture_compression, S3TC) ---- */
typedef void(WINAPI *PFCTI)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
typedef void(WINAPI *PFCTSI)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void *);
typedef void(WINAPI *PFGCTI)(GLenum, GLint, void *);

/* texel (x, y) of the bound 2D texture's level 0, as 0xAARRGGBB */
static unsigned texel_at(int w, int x, int y)
{
    static unsigned char buf[64 * 64 * 4];
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    const unsigned char *p = buf + ((size_t)y * w + x) * 4;
    return (unsigned)p[3] << 24 | (unsigned)p[0] << 16 | (unsigned)p[1] << 8 | p[2];
}


/* ---- OpenGL 1.5: buffer objects and occlusion queries ---- */

#define X_ARRAY_BUFFER 0x8892
#define X_ELEMENT_ARRAY_BUFFER 0x8893
#define X_ARRAY_BUFFER_BINDING 0x8894
#define X_VERTEX_ARRAY_BUFFER_BINDING 0x8896
#define X_STATIC_DRAW 0x88E4
#define X_DYNAMIC_DRAW 0x88E8
#define X_WRITE_ONLY 0x88B9
#define X_BUFFER_SIZE 0x8764
#define X_BUFFER_USAGE 0x8765
#define X_BUFFER_MAPPED 0x88BC
#define X_SAMPLES_PASSED 0x8914
#define X_CURRENT_QUERY 0x8865
#define X_QUERY_COUNTER_BITS 0x8864
#define X_QUERY_RESULT 0x8866
#define X_QUERY_RESULT_AVAILABLE 0x8867

typedef void(WINAPI *PFGEN)(GLsizei, GLuint *);
typedef void(WINAPI *PFDEL)(GLsizei, const GLuint *);
typedef void(WINAPI *PFBIND)(GLenum, GLuint);
typedef void(WINAPI *PFBDATA)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void(WINAPI *PFBSUB)(GLenum, ptrdiff_t, ptrdiff_t, const void *);
typedef void *(WINAPI *PFMAP)(GLenum, GLenum);
typedef GLboolean(WINAPI *PFUNMAP)(GLenum);
typedef void(WINAPI *PFBPARAM)(GLenum, GLenum, GLint *);
typedef GLboolean(WINAPI *PFIS)(GLuint);
typedef void(WINAPI *PFENDQ)(GLenum);
typedef void(WINAPI *PFQOBJ)(GLuint, GLenum, GLuint *);
typedef void(WINAPI *PFQIV)(GLenum, GLenum, GLint *);

static void gl15_checks(void)
{
    PFGEN genb = gp("glGenBuffers"), genq = gp("glGenQueriesARB");
    PFDEL delb = gp("glDeleteBuffersARB"), delq = gp("glDeleteQueries");
    PFBIND bindb = gp("glBindBuffer"), beginq = gp("glBeginQuery");
    PFBDATA bdata = gp("glBufferData");
    PFBSUB bsub = gp("glBufferSubData"), bget = gp("glGetBufferSubData");
    PFMAP map = gp("glMapBuffer");
    PFUNMAP unmap = gp("glUnmapBuffer");
    PFBPARAM bparam = gp("glGetBufferParameteriv");
    PFIS isb = gp("glIsBuffer"), isq = gp("glIsQuery");
    PFENDQ endq = gp("glEndQuery");
    PFQOBJ qobj = gp("glGetQueryObjectuiv");
    PFQIV qiv = gp("glGetQueryiv");
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    check(genb && genq && delb && delq && bindb && beginq && bdata && bsub && bget && map && unmap && bparam && isb &&
              isq && endq && qobj && qiv && strstr(ext, "GL_ARB_vertex_buffer_object ") &&
              strstr(ext, "GL_ARB_occlusion_query "),
          "1.5 함수와 확장 이름 (GL_ARB_vertex_buffer_object, GL_ARB_occlusion_query)");
    if (!genb || !genq || !delb || !delq || !bindb || !beginq || !bdata || !bsub || !bget || !map || !unmap || !bparam ||
        !isb || !isq || !endq || !qobj || !qiv)
        return;

    /* a vertex buffer: positions then colours, read by offset */
    reset();
    static const float verts[] = { 10, 10, 50, 10, 50, 40, 10, 40,                  /* positions */
                                   1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0 };         /* red */
    GLuint b[2] = { 0, 0 };
    genb(2, b);
    bindb(X_ARRAY_BUFFER, b[0]);
    bdata(X_ARRAY_BUFFER, sizeof verts, verts, X_STATIC_DRAW);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, (const void *)0);
    glColorPointer(3, GL_FLOAT, 0, (const void *)(8 * sizeof(float)));
    bindb(X_ARRAY_BUFFER, 0);           /* the arrays keep the buffer they were given in */
    glDrawArrays(GL_QUADS, 0, 4);
    GLint vab = -1, ab = -1, size = 0, usage = 0;
    void *vp = (void *)1;
    glGetIntegerv(X_VERTEX_ARRAY_BUFFER_BINDING, &vab);
    glGetIntegerv(X_ARRAY_BUFFER_BINDING, &ab);
    glGetPointerv(GL_VERTEX_ARRAY_POINTER, &vp);
    bindb(X_ARRAY_BUFFER, b[0]);
    bparam(X_ARRAY_BUFFER, X_BUFFER_SIZE, &size);
    bparam(X_ARRAY_BUFFER, X_BUFFER_USAGE, &usage);
    check(px(30, 25) == 0xFF0000 && px(5, 5) == 0 && vab == (GLint)b[0] && ab == 0 && vp == NULL &&
              size == (GLint)sizeof verts && usage == X_STATIC_DRAW && isb(b[0]) && !isb(12345),
          "버퍼 객체에서 꼭짓점과 색 읽기 (오프셋, 묶음 조회, 크기·용도)");

    /* a part replaced, then read back; the whole replaced (the bytes move) */
    static const float green[12] = { 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0 };
    bsub(X_ARRAY_BUFFER, 8 * sizeof(float), sizeof green, green);
    float back[12] = { 0 };
    bget(X_ARRAY_BUFFER, 8 * sizeof(float), sizeof back, back);
    glDrawArrays(GL_QUADS, 0, 4);
    unsigned c1 = px(30, 25);
    float moved[20];
    memcpy(moved, verts, sizeof moved);
    for (int i = 0; i < 8; i += 2) moved[i] += 60;             /* the quad 60 to the right, blue */
    for (int i = 8; i < 20; i++) moved[i] = (i - 8) % 3 == 2;
    bdata(X_ARRAY_BUFFER, sizeof moved, moved, X_DYNAMIC_DRAW);
    glDrawArrays(GL_QUADS, 0, 4);
    check(c1 == 0x00FF00 && back[1] == 1 && back[3] == 0 && px(90, 25) == 0x0000FF && px(30, 25) == 0x00FF00,
          "glBufferSubData, glGetBufferSubData, glBufferData로 다시 채우기");

    /* written through glMapBuffer */
    float *m = map(X_ARRAY_BUFFER, X_WRITE_ONLY);
    GLint mapped = 0;
    bparam(X_ARRAY_BUFFER, X_BUFFER_MAPPED, &mapped);
    int unmapped = 0;
    if (m) {
        for (int i = 0; i < 8; i += 2) m[i] -= 60, m[i + 1] += 40;   /* up 40: (10, 50) .. (50, 80), white */
        for (int i = 8; i < 20; i++) m[i] = 1;
        unmapped = unmap(X_ARRAY_BUFFER);
    }
    glDrawArrays(GL_QUADS, 0, 4);
    check(m && mapped && unmapped && px(30, 65) == 0xFFFFFF, "glMapBuffer로 쓰고 glUnmapBuffer");

    /* indices in an element buffer; glDrawElements and glDrawRangeElements */
    reset();
    static const float tri[] = { 0, 0, 80, 0, 80, 60, 0, 60, 1, 1, 0, 1, 1, 0, 1, 1, 0, 1, 1, 0 };
    bdata(X_ARRAY_BUFFER, sizeof tri, tri, X_STATIC_DRAW);
    glVertexPointer(2, GL_FLOAT, 0, (const void *)0);
    glColorPointer(3, GL_FLOAT, 0, (const void *)(8 * sizeof(float)));
    static const unsigned short idx[] = { 7, 7, 0, 1, 2, 0, 2, 3 };     /* two to skip at the front */
    bindb(X_ELEMENT_ARRAY_BUFFER, b[1]);
    bdata(X_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, X_STATIC_DRAW);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)(2 * sizeof(short)));
    unsigned half = px(70, 10), other = px(10, 50);
    PFRANGE range = gp("glDrawRangeElements");
    if (range) range(GL_TRIANGLES, 0, 3, 3, GL_UNSIGNED_SHORT, (const void *)(5 * sizeof(short)));
    check(half == 0xFFFF00 && other == 0 && px(10, 50) == 0xFFFF00, "인덱스 버퍼로 glDrawElements, glDrawRangeElements");

    /* deleted: the bindings go back to 0 */
    delb(2, b);
    ab = vab = -1;
    glGetIntegerv(X_ARRAY_BUFFER_BINDING, &ab);
    glGetIntegerv(X_VERTEX_ARRAY_BUFFER_BINDING, &vab);
    GLint eb = -1;
    glGetIntegerv(0x8895, &eb);
    check(ab == 0 && vab == 0 && eb == 0 && !isb(b[0]) && glGetError() == GL_NO_ERROR, "glDeleteBuffers: 묶음이 0으로");
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);

    /* occlusion queries: a wall at z = -0.5, then squares behind it and in front */
    reset();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glColor3f(0.5f, 0.5f, 0.5f);
    quad(0, 0, 80, 60, 0.5f);           /* glOrtho(.., -1, 1): z 0.5 is depth 0.25 */
    GLuint q[3] = { 0, 0, 0 };
    genq(3, q);
    int before = isq(q[0]);
    beginq(X_SAMPLES_PASSED, q[0]);
    GLint cur = 0, bits = 0;
    qiv(X_SAMPLES_PASSED, X_CURRENT_QUERY, &cur);
    qiv(X_SAMPLES_PASSED, X_QUERY_COUNTER_BITS, &bits);
    beginq(X_SAMPLES_PASSED, q[1]);     /* one at a time */
    GLenum nested = glGetError();
    glColor3f(1, 0, 0);
    quad(10, 10, 20, 20, 0);            /* behind the wall: hidden */
    endq(X_SAMPLES_PASSED);
    beginq(X_SAMPLES_PASSED, q[1]);
    quad(10, 10, 20, 20, 0.9f);         /* in front: 100 pixels */
    quad(100, 10, 110, 30, 0);          /* beside the wall: 200 more */
    endq(X_SAMPLES_PASSED);
    /* the same through the exact path (the stencil test on) */
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 0, 0xff);
    beginq(X_SAMPLES_PASSED, q[2]);
    quad(30, 10, 34, 15, 0.95f);        /* 20 pixels */
    glDisable(GL_DEPTH_TEST);
    glRasterPos2i(120, 40);
    static const unsigned char pix[3 * 6] = { 0 };
    glDrawPixels(3, 2, GL_RGB, GL_UNSIGNED_BYTE, pix);      /* 6 more */
    endq(X_SAMPLES_PASSED);
    glDisable(GL_STENCIL_TEST);
    GLuint r0 = 99, r1 = 0, r2 = 0, avail = 0;
    qobj(q[0], X_QUERY_RESULT, &r0);
    qobj(q[1], X_QUERY_RESULT, &r1);
    qobj(q[2], X_QUERY_RESULT, &r2);
    qobj(q[1], X_QUERY_RESULT_AVAILABLE, &avail);
    check(!before && isq(q[0]) && cur == (GLint)q[0] && bits >= 24 && nested == GL_INVALID_OPERATION && r0 == 0 &&
              r1 == 300 && r2 == 26 && avail == 1,
          "가림 질의: 가려진 것 0, 보이는 화소 수 (빠른 길, 정확한 길, glDrawPixels)");
    delq(3, q);
    check(!isq(q[0]) && glGetError() == GL_NO_ERROR, "glDeleteQueries");
    glDisable(GL_DEPTH_TEST);
}

/* OpenGL 1.2 and 1.3 textures that came later: 3D textures, cube maps,
 * depth textures with the shadow compare (ARB_depth_texture and
 * ARB_shadow, core in 1.4) and coordinates divided by q per pixel */
#define X_TEXTURE_3D 0x806F
#define X_PROXY_TEXTURE_3D 0x8070
#define X_TEXTURE_DEPTH 0x8071
#define X_TEXTURE_WRAP_R 0x8072
#define X_MAX_3D_TEXTURE_SIZE 0x8073
#define X_TEXTURE_BINDING_3D 0x806A
#define X_PACK_SKIP_IMAGES 0x806B
#define X_UNPACK_SKIP_IMAGES 0x806D
#define X_UNPACK_IMAGE_HEIGHT 0x806E
#define X_CLAMP_TO_EDGE 0x812F
#define X_GENERATE_MIPMAP 0x8191
#define X_NORMAL_MAP 0x8511
#define X_REFLECTION_MAP 0x8512
#define X_TEXTURE_CUBE_MAP 0x8513
#define X_TEXTURE_BINDING_CUBE_MAP 0x8514
#define X_CUBE_POSITIVE_X 0x8515
#define X_PROXY_TEXTURE_CUBE_MAP 0x851B
#define X_MAX_CUBE_MAP_TEXTURE_SIZE 0x851C
#define X_DEPTH_COMPONENT24 0x81A6
#define X_TEXTURE_DEPTH_SIZE 0x884A
#define X_DEPTH_TEXTURE_MODE 0x884B
#define X_TEXTURE_COMPARE_MODE 0x884C
#define X_TEXTURE_COMPARE_FUNC 0x884D
#define X_COMPARE_R_TO_TEXTURE 0x884E

typedef void(WINAPI *PFTI3)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
typedef void(WINAPI *PFTSI3)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum,
                             const void *);
typedef void(WINAPI *PFCTSI3)(GLenum, GLint, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);

/* a quad at one r, s and t from 0 to 1 */
static void rquad(float x0, float y0, float x1, float y1, float r)
{
    glBegin(GL_QUADS);
    glTexCoord3f(0, 0, r), glVertex2f(x0, y0);
    glTexCoord3f(1, 0, r), glVertex2f(x1, y0);
    glTexCoord3f(1, 1, r), glVertex2f(x1, y1);
    glTexCoord3f(0, 1, r), glVertex2f(x0, y1);
    glEnd();
}

/* a quad whose corners all look in one direction */
static void dquad(float x0, float y0, float x1, float y1, float s, float t, float r)
{
    glTexCoord3f(s, t, r);
    glBegin(GL_QUADS);
    glVertex2f(x0, y0), glVertex2f(x1, y0), glVertex2f(x1, y1), glVertex2f(x0, y1);
    glEnd();
}

static void tex_target_checks(void)
{
    PFTI3 ti3 = gp("glTexImage3D");
    PFTSI3 tsi3 = gp("glTexSubImage3D");
    PFCTSI3 ctsi3 = gp("glCopyTexSubImage3D");
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    check(ti3 && tsi3 && ctsi3 && gp("glTexImage3DEXT") && gp("glCompressedTexImage3D") &&
              strstr(ext, "GL_EXT_texture3D ") && strstr(ext, "GL_ARB_texture_cube_map ") &&
              strstr(ext, "GL_ARB_depth_texture ") && strstr(ext, "GL_ARB_shadow "),
          "3D 텍스처 함수와 확장 이름 (EXT_texture3D, ARB_texture_cube_map, ARB_depth_texture, ARB_shadow)");
    if (!ti3 || !tsi3 || !ctsi3) return;
    glGetError();

    /* a 3D texture 2x2x4: red, green, blue, white slices, picked by r */
    reset();
    static const unsigned char rgbw[4][4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 },
                                              { 255, 255, 255, 255 } };
    unsigned char vol[4 * 4 * 4];
    for (int i = 0; i < 16; i++) memcpy(vol + 4 * i, rgbw[i / 4], 4);
    GLuint t3 = 0;
    glGenTextures(1, &t3);
    glBindTexture(X_TEXTURE_3D, t3);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    ti3(X_TEXTURE_3D, 0, GL_RGBA, 2, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, vol);
    glTexParameteri(X_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(X_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(X_TEXTURE_3D);
    for (int k = 0; k < 4; k++) rquad(10 + 20 * k, 10, 25 + 20 * k, 25, (k + 0.5f) / 4);
    rquad(10, 40, 25, 55, 1.125f);                  /* the default wrap repeats r: red */
    unsigned slice[4] = { px(17, 17), px(37, 17), px(57, 17), px(77, 17) }, wrapped = px(17, 47);
    GLint binding = 0, depth = 0, wrap_r = 0, max3d = 0, on = glIsEnabled(X_TEXTURE_3D);
    glGetIntegerv(X_TEXTURE_BINDING_3D, &binding);
    glGetTexLevelParameteriv(X_TEXTURE_3D, 0, X_TEXTURE_DEPTH, &depth);
    glGetTexParameteriv(X_TEXTURE_3D, X_TEXTURE_WRAP_R, &wrap_r);
    glGetIntegerv(X_MAX_3D_TEXTURE_SIZE, &max3d);
    for (int k = 0; k < 4; k++) report("slice", slice[k], (unsigned)rgbw[k][0] << 16 | rgbw[k][1] << 8 | rgbw[k][2]);
    check(slice[0] == 0xFF0000 && slice[1] == 0x00FF00 && slice[2] == 0x0000FF && slice[3] == 0xFFFFFF &&
              wrapped == 0xFF0000 && on && binding == (GLint)t3 && depth == 4 && wrap_r == GL_REPEAT && max3d >= 64,
          "3D 텍스처: r로 층 고르기, r 반복, 묶음·깊이·최대 크기 조회");

    /* clamped r, then linear between two slices */
    glTexParameteri(X_TEXTURE_3D, X_TEXTURE_WRAP_R, X_CLAMP_TO_EDGE);
    rquad(30, 40, 45, 55, 1.125f);                  /* clamped: the last slice, white */
    unsigned clamped = px(37, 47);
    glTexParameteri(X_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    rquad(50, 40, 65, 55, 0.5f);                    /* half green, half blue */
    unsigned mid = px(57, 47);
    report("clamp", clamped, 0xFFFFFF);
    report("linear r", mid, 0x008080);
    check(clamped == 0xFFFFFF && near(mid, 0x008080, 3), "3D 텍스처: r 가장자리 고정, 두 층 사이 선형 보간");
    glTexParameteri(X_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    /* replaced in part, copied from the screen, read back slice by slice */
    static const unsigned char yellow[16] = { 255, 255, 0, 255, 255, 255, 0, 255, 255, 255, 0, 255, 255, 255, 0, 255 };
    tsi3(X_TEXTURE_3D, 0, 0, 0, 1, 2, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, yellow);
    glDisable(X_TEXTURE_3D);
    glColor3f(1, 0, 1);
    quad(100, 60, 110, 70, 0);                      /* magenta on the screen */
    glColor3f(1, 1, 1);
    ctsi3(X_TEXTURE_3D, 0, 0, 0, 2, 102, 62, 2, 2); /* into slice 2 */
    GLenum copy_err = glGetError();
    unsigned char back[64];
    memset(back, 0, sizeof back);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(X_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    unsigned char skipped[80];
    memset(skipped, 0, sizeof skipped);
    glPixelStorei(X_PACK_SKIP_IMAGES, 1);           /* the first image's room in memory is left alone */
    glGetTexImage(X_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, skipped);
    glPixelStorei(X_PACK_SKIP_IMAGES, 0);
    check(copy_err == GL_NO_ERROR && back[16] == 255 && back[17] == 255 && back[18] == 0 && back[32] == 255 &&
              back[33] == 0 && back[34] == 255 && back[48] == 255 && back[49] == 255 && back[50] == 255 &&
              back[0] == 255 && back[1] == 0 && skipped[0] == 0 && skipped[15] == 0 && skipped[16] == 255 &&
              skipped[17] == 0 && skipped[32] == 255 && skipped[34] == 0,
          "glTexSubImage3D, glCopyTexSubImage3D, glGetTexImage로 층마다 읽기 (GL_PACK_SKIP_IMAGES)");

    /* unpacking skips whole images; a proxy too big reports 0 */
    static const unsigned char three[12] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255 };
    glPixelStorei(X_UNPACK_SKIP_IMAGES, 2);
    ti3(X_TEXTURE_3D, 0, GL_RGBA, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, three);
    glPixelStorei(X_UNPACK_SKIP_IMAGES, 0);
    memset(back, 0, 4);
    glGetTexImage(X_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    GLint pw = -1, pw2 = -1;
    ti3(X_PROXY_TEXTURE_3D, 0, GL_RGBA, 4096, 4096, 4096, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGetTexLevelParameteriv(X_PROXY_TEXTURE_3D, 0, GL_TEXTURE_WIDTH, &pw);
    ti3(X_PROXY_TEXTURE_3D, 0, GL_RGBA, 32, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGetTexLevelParameteriv(X_PROXY_TEXTURE_3D, 0, GL_TEXTURE_WIDTH, &pw2);
    check(back[0] == 0 && back[1] == 0 && back[2] == 255 && pw == 0 && pw2 == 32 && glGetError() == GL_NO_ERROR,
          "GL_UNPACK_SKIP_IMAGES, 3D 대리 텍스처");

    /* mipmaps made by GL_GENERATE_MIPMAP average 2x2x2 */
    unsigned char big[4 * 4 * 4 * 4];
    for (int i = 0; i < 64; i++) memcpy(big + 4 * i, i < 32 ? rgbw[0] : rgbw[2], 4);   /* red below, blue above */
    glTexParameteri(X_TEXTURE_3D, X_GENERATE_MIPMAP, GL_TRUE);
    ti3(X_TEXTURE_3D, 0, GL_RGBA, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, big);
    unsigned char l1[2 * 2 * 2 * 4], l2[4];
    glGetTexImage(X_TEXTURE_3D, 1, GL_RGBA, GL_UNSIGNED_BYTE, l1);
    glGetTexImage(X_TEXTURE_3D, 2, GL_RGBA, GL_UNSIGNED_BYTE, l2);
    GLint d2 = 0;
    glGetTexLevelParameteriv(X_TEXTURE_3D, 2, X_TEXTURE_DEPTH, &d2);
    check(l1[0] == 255 && l1[2] == 0 && l1[16] == 0 && l1[18] == 255 && l2[0] >= 126 && l2[0] <= 129 &&
              l2[2] >= 126 && l2[2] <= 129 && l2[1] == 0 && d2 == 1,
          "3D 텍스처 밉맵 자동 생성 (2x2x2 평균)");

    /* a 2D texture name can't be bound as 3D */
    GLuint t2 = 0;
    glGenTextures(1, &t2);
    glBindTexture(GL_TEXTURE_2D, t2);
    glBindTexture(X_TEXTURE_3D, t2);
    GLenum mismatch = glGetError();
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindTexture(X_TEXTURE_3D, 0);
    glDeleteTextures(1, &t3);
    check(mismatch == GL_INVALID_OPERATION && glGetError() == GL_NO_ERROR, "다른 종류로 묶은 이름은 GL_INVALID_OPERATION");

    /* a cube map, one colour a face: +x red, -x green, +y blue, -y yellow, +z magenta, -z cyan */
    reset();
    static const unsigned char faces[6][4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 },
                                               { 255, 255, 0, 255 }, { 255, 0, 255, 255 }, { 0, 255, 255, 255 } };
    static const unsigned face_rgb[6] = { 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF };
    static const float dirs[6][3] = { { 1, 0.2f, -0.3f }, { -1, 0.3f, 0.1f }, { 0.1f, 1, 0.2f },
                                      { -0.2f, -1, 0.3f }, { 0.3f, -0.1f, 1 }, { -0.2f, 0.4f, -1 } };
    GLuint tc = 0;
    glGenTextures(1, &tc);
    glBindTexture(X_TEXTURE_CUBE_MAP, tc);
    for (int f = 0; f < 6; f++)
        glTexImage2D(X_CUBE_POSITIVE_X + f, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, faces[f]);
    glTexParameteri(X_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(X_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    static const unsigned char blue2d[4] = { 0, 0, 255, 255 };
    GLuint tb = tex2(1, 1, GL_RGBA, GL_UNSIGNED_BYTE, blue2d);     /* 2D on too: the cube map wins */
    glEnable(X_TEXTURE_CUBE_MAP);
    int faces_ok = 1;
    for (int f = 0; f < 6; f++) {
        dquad(10 + 20 * f, 10, 25 + 20 * f, 25, dirs[f][0], dirs[f][1], dirs[f][2]);
        unsigned c = px(17 + 20 * f, 17);
        report("face", c, face_rgb[f]);
        if (c != face_rgb[f]) faces_ok = 0;
    }
    GLint cb = 0, maxcube = 0;
    glGetIntegerv(X_TEXTURE_BINDING_CUBE_MAP, &cb);
    glGetIntegerv(X_MAX_CUBE_MAP_TEXTURE_SIZE, &maxcube);
    check(faces_ok && cb == (GLint)tc && maxcube >= 256, "큐브맵: 방향마다 여섯 면 고르기, 2D보다 우선");
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tb);

    /* a face that isn't square, and a proxy */
    GLint cpw = -1;
    glTexImage2D(X_PROXY_TEXTURE_CUBE_MAP, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGetTexLevelParameteriv(X_PROXY_TEXTURE_CUBE_MAP, 0, GL_TEXTURE_WIDTH, &cpw);
    glGetError();
    glTexImage2D(X_CUBE_POSITIVE_X, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    GLenum not_square = glGetError();
    check(cpw == 64 && not_square == GL_INVALID_VALUE, "큐브맵 대리 텍스처, 정사각형 아닌 면은 GL_INVALID_VALUE");

    /* texgen: normal map looks along the normal; reflection map bounces the view */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, -100, 100);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, X_NORMAL_MAP);
    glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, X_NORMAL_MAP);
    glTexGeni(GL_R, GL_TEXTURE_GEN_MODE, X_NORMAL_MAP);
    glEnable(GL_TEXTURE_GEN_S);
    glEnable(GL_TEXTURE_GEN_T);
    glEnable(GL_TEXTURE_GEN_R);
    glNormal3f(-1, 0, 0);
    quad(10, 40, 25, 55, -50);
    glNormal3f(0, 0, 1);
    quad(30, 40, 45, 55, -50);
    unsigned nx = px(17, 47), nz = px(37, 47);
    GLint mode = 0;
    glGetTexGeniv(GL_R, GL_TEXTURE_GEN_MODE, &mode);
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, X_REFLECTION_MAP);
    glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, X_REFLECTION_MAP);
    glTexGeni(GL_R, GL_TEXTURE_GEN_MODE, X_REFLECTION_MAP);
    /* small quads straight ahead of the eye, moved on the screen by the projection */
    glMatrixMode(GL_PROJECTION);
    glTranslatef(7, 67, 0);
    glMatrixMode(GL_MODELVIEW);
    glNormal3f(0, 0, 1);                            /* facing the eye: the view comes straight back */
    quad(-5, -5, 5, 5, -50);
    unsigned rz = px(7, 67);
    glMatrixMode(GL_PROJECTION);
    glTranslatef(0, 18, 0);
    glMatrixMode(GL_MODELVIEW);
    glNormal3f(0.7071f, 0, 0.7071f);                /* a mirror at 45 degrees: the view turns to +x */
    quad(-5, -5, 5, 5, -50);
    unsigned rx = px(7, 85);
    glTexGeni(GL_Q, GL_TEXTURE_GEN_MODE, X_REFLECTION_MAP);  /* not for q */
    GLenum q_err = glGetError();
    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_GEN_T);
    glDisable(GL_TEXTURE_GEN_R);
    glDisable(X_TEXTURE_CUBE_MAP);
    glDeleteTextures(1, &tc);
    report("normal -x", nx, 0x00FF00);
    report("normal +z", nz, 0xFF00FF);
    report("reflect +z", rz, 0xFF00FF);
    report("reflect +x", rx, 0xFF0000);
    check(nx == 0x00FF00 && nz == 0xFF00FF && mode == X_NORMAL_MAP && rz == 0xFF00FF && rx == 0xFF0000 &&
              q_err == GL_INVALID_ENUM,
          "GL_NORMAL_MAP, GL_REFLECTION_MAP 좌표 생성 (q에는 GL_INVALID_ENUM)");

    /* a depth texture: as grey, then compared with r */
    reset();
    static const float dd[2] = { 0.25f, 0.75f };
    GLuint td = 0;
    glGenTextures(1, &td);
    glBindTexture(GL_TEXTURE_2D, td);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 2, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, dd);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    rquad(0, 10, 40, 20, 0.5f);
    unsigned g0 = px(5, 15), g1 = px(35, 15);
    GLint dsize = 0, ifmt = 0, dmode = 0, cmode = -1, cfunc = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, X_TEXTURE_DEPTH_SIZE, &dsize);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &ifmt);
    glGetTexParameteriv(GL_TEXTURE_2D, X_DEPTH_TEXTURE_MODE, &dmode);
    glGetTexParameteriv(GL_TEXTURE_2D, X_TEXTURE_COMPARE_MODE, &cmode);
    glGetTexParameteriv(GL_TEXTURE_2D, X_TEXTURE_COMPARE_FUNC, &cfunc);
    report("depth .25", g0, 0x404040);
    report("depth .75", g1, 0xBFBFBF);
    check(near(g0, 0x404040, 1) && near(g1, 0xBFBFBF, 1) && dsize >= 16 && ifmt == GL_DEPTH_COMPONENT &&
              dmode == GL_LUMINANCE && cmode == 0 && cfunc == GL_LEQUAL,
          "깊이 텍스처를 회색으로 (GL_DEPTH_TEXTURE_MODE, 깊이 비트, 기본 비교 설정)");

    glTexParameteri(GL_TEXTURE_2D, X_TEXTURE_COMPARE_MODE, X_COMPARE_R_TO_TEXTURE);
    rquad(0, 30, 40, 40, 0.5f);                     /* r <= depth: lit on the right only */
    unsigned le0 = px(5, 35), le1 = px(35, 35);
    glTexParameteri(GL_TEXTURE_2D, X_TEXTURE_COMPARE_FUNC, GL_GEQUAL);
    rquad(0, 50, 40, 60, 0.5f);
    unsigned ge0 = px(5, 55), ge1 = px(35, 55);
    glTexParameteri(GL_TEXTURE_2D, X_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    rquad(0, 70, 40, 80, 0.5f);                     /* filtered: x 20 is 52.5% of the way to the lit texel */
    unsigned pcf = px(20, 75);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, X_DEPTH_TEXTURE_MODE, GL_ALPHA);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glColor3f(1, 0, 0);
    rquad(0, 90, 40, 100, 0.5f);                    /* the result in alpha: the shadowed half is cut */
    unsigned a0 = px(5, 95), a1 = px(35, 95);
    glDisable(GL_ALPHA_TEST);
    glColor3f(1, 1, 1);
    report("le", le0, 0);
    report("le", le1, 0xFFFFFF);
    report("pcf", pcf, 0x868686);
    check(le0 == 0 && le1 == 0xFFFFFF && ge0 == 0xFFFFFF && ge1 == 0 && near(pcf, 0x868686, 3) && a0 == 0 &&
              a1 == 0xFF0000,
          "그림자 비교: GL_LEQUAL, GL_GEQUAL, 선형 거르기(PCF), 알파로 내기");

    /* a depth texture copied from the depth buffer, then read back */
    reset();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    quad(0, 0, 8, 16, 0);                           /* depth 0.5 on the left half */
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, X_DEPTH_COMPONENT24, 0, 0, 16, 16, 0);
    GLenum cerr = glGetError();
    float depths[16 * 16];
    memset(depths, 0, sizeof depths);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    GLint cifmt = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &cifmt);
    unsigned char rgba[16 * 16 * 4];
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    GLenum ferr = glGetError();
    glTexParameteri(GL_TEXTURE_2D, X_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
    glTexParameteri(GL_TEXTURE_2D, X_TEXTURE_COMPARE_MODE, X_COMPARE_R_TO_TEXTURE);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D);
    rquad(0, 20, 16, 36, 0.75f);                    /* nearer than 0.75 on the left: in shadow */
    unsigned s0 = px(3, 28), s1 = px(12, 28);
    printf("    (깊이 %g, %g)\n", depths[2 * 16 + 2], depths[2 * 16 + 12]);
    check(cerr == GL_NO_ERROR && fabsf(depths[2 * 16 + 2] - 0.5f) < 0.001f && depths[2 * 16 + 12] > 0.999f &&
              cifmt == X_DEPTH_COMPONENT24 && ferr == GL_INVALID_OPERATION && s0 == 0 && s1 == 0xFFFFFF,
          "깊이 버퍼에서 glCopyTexImage2D로 그림자 지도 만들기, 깊이로 읽기");
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &td);
    glDeleteTextures(1, &t2);

    /* coordinates divided by q per pixel: s/q goes 0 to 1 but faster at first */
    reset();
    static const unsigned char rg[8] = { 255, 0, 0, 255, 0, 255, 0, 255 };
    GLuint tq = tex2(2, 1, GL_RGBA, GL_UNSIGNED_BYTE, rg);
    glBegin(GL_QUADS);
    glTexCoord4f(0, 0, 0, 1), glVertex2f(0, 10);
    glTexCoord4f(3, 0, 0, 3), glVertex2f(80, 10);
    glTexCoord4f(3, 3, 0, 3), glVertex2f(80, 20);
    glTexCoord4f(0, 1, 0, 1), glVertex2f(0, 20);
    glEnd();
    /* s/q = 3f/(1+2f): one half at f = 1/4, x = 20 */
    unsigned q0 = px(17, 15), q1 = px(23, 15), q2 = px(38, 15);
    glDeleteTextures(1, &tq);
    glDisable(GL_TEXTURE_2D);
    report("q 17", q0, 0xFF0000);
    report("q 23", q1, 0x00FF00);
    check(q0 == 0xFF0000 && q1 == 0x00FF00 && q2 == 0x00FF00 && glGetError() == GL_NO_ERROR,
          "q로 화소마다 나누는 투영 텍스처 좌표");
}

static void s3tc_checks(void)
{
    PFCTI cti = (PFCTI)gp("glCompressedTexImage2D");
    PFCTSI ctsi = (PFCTSI)gp("glCompressedTexSubImage2D");
    PFGCTI gcti = (PFGCTI)gp("glGetCompressedTexImage");
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    GLint nfmt = 0;
    glGetIntegerv(0x86A2, &nfmt);                       /* NUM_COMPRESSED_TEXTURE_FORMATS */
    check(cti && ctsi && gcti && gp("glCompressedTexImage2DARB") && strstr(ext, "GL_EXT_texture_compression_s3tc") &&
              nfmt == 4,
          "압축 텍스처 함수와 형식 4가지");
    if (!cti || !ctsi || !gcti) return;

    /* DXT1: red and blue at the ends, the two thirds between on the first row */
    reset();
    static const unsigned char dxt1[8] = { 0x00, 0xF8, 0x1F, 0x00, 0xE4, 0, 0, 0 };
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    cti(GL_TEXTURE_2D, 0, 0x83F0, 4, 4, 0, 8, dxt1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    squad(0, 0, 40, 40, 0, 1);
    unsigned char back[8] = { 0 };
    gcti(GL_TEXTURE_2D, 0, back);
    GLint comp = 0, size = 0, fmt = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, 0x86A1, &comp);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, 0x86A0, &size);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, 0x1003, &fmt);
    check(px(5, 5) == 0xFF0000 && px(15, 5) == 0x0000FF && near(px(25, 5), 0xAA0055, 1) && near(px(35, 5), 0x5500AA, 1) &&
              px(5, 15) == 0xFF0000 && !memcmp(back, dxt1, 8) && comp == 1 && size == 8 && fmt == 0x83F0,
          "DXT1 풀기, glGetCompressedTexImage, 상태 읽기");

    /* DXT1 with alpha: the fourth colour of the three-colour form is clear */
    static const unsigned char dxt1a[8] = { 0x1F, 0x00, 0x00, 0xF8, 0xE4, 0, 0, 0 };
    cti(GL_TEXTURE_2D, 0, 0x83F1, 4, 4, 0, 8, dxt1a);
    unsigned a2 = texel_at(4, 2, 0), a3 = texel_at(4, 3, 0);
    check(near(a2, 0xFF800080, 1) && a3 == 0, "DXT1 알파: 세 색과 투명");

    /* DXT3: four bits of alpha */
    static const unsigned char dxt3[16] = { 0x08, 0, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0 };
    cti(GL_TEXTURE_2D, 0, 0x83F2, 4, 4, 0, 16, dxt3);
    unsigned d3a = texel_at(4, 0, 0), d3b = texel_at(4, 1, 0);
    /* DXT5: alphas 255 and 0 with six steps between */
    static const unsigned char dxt5[16] = { 255, 0, 0x88, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0 };
    cti(GL_TEXTURE_2D, 0, 0x83F3, 4, 4, 0, 16, dxt5);
    unsigned d5a = texel_at(4, 0, 0), d5b = texel_at(4, 1, 0), d5c = texel_at(4, 2, 0);
    check(d3a == 0x88FF0000 && d3b == 0x00FF0000 && d5a == 0xFFFF0000 && d5b == 0x00FF0000 && d5c == 0xDBFF0000,
          "DXT3과 DXT5의 알파");
    if (d3a != 0x88FF0000 || d5c != 0xDBFF0000) printf("    (%08X %08X %08X %08X %08X)\n", d3a, d3b, d5a, d5b, d5c);

    /* a block replaced in an 8x4 texture; a size that doesn't fit is refused */
    static unsigned char two[16];
    memcpy(two, dxt1, 8), memcpy(two + 8, dxt1, 8);
    cti(GL_TEXTURE_2D, 0, 0x83F0, 8, 4, 0, 16, two);
    static const unsigned char blue[8] = { 0x1F, 0x00, 0x1F, 0x00, 0, 0, 0, 0 };
    while (glGetError()) {}
    ctsi(GL_TEXTURE_2D, 0, 4, 0, 4, 4, 0x83F0, 8, blue);
    unsigned char got[16] = { 0 };
    gcti(GL_TEXTURE_2D, 0, got);
    int ok = texel_at(8, 0, 1) == 0xFFFF0000 && texel_at(8, 5, 1) == 0xFF0000FF && !memcmp(got + 8, blue, 8) &&
             glGetError() == GL_NO_ERROR;
    cti(GL_TEXTURE_2D, 0, 0x83F0, 8, 4, 0, 9, two);
    ok = ok && glGetError() == GL_INVALID_VALUE;
    check(ok, "glCompressedTexSubImage2D, 크기 검사");
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &t);
}

/* ---- the same picture on every thread ----
 *
 * Ditto's OpenGL draws a primitive's triangles on every processor, each
 * thread owning bands of rows.  This scene (16 primitives of 60 triangles
 * in perspective, with mipmaps, two units, the blend factors games use,
 * the alpha test and fog) is drawn and its colours and depths hashed: the
 * test (tools/petest.c) runs it on one thread and on several, and the
 * hashes must be the same. */

static unsigned lcg(unsigned *s)
{
    *s = *s * 1103515245u + 12345u;
    return *s >> 8 & 0xffff;
}

static float frand(unsigned *s, float lo, float hi) { return lo + (hi - lo) * (float)lcg(s) / 65535.0f; }

static unsigned scene_hash(void)
{
    typedef void (WINAPI *ACTIVE)(GLenum);
    typedef void (WINAPI *MTC2F)(GLenum, GLfloat, GLfloat);
    ACTIVE active = (ACTIVE)wglGetProcAddress("glActiveTextureARB");
    MTC2F mtc = (MTC2F)wglGetProcAddress("glMultiTexCoord2fARB");
    static unsigned char img[64 * 64 * 4], lm[16 * 16 * 4];
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            unsigned char *p = img + (y * 64 + x) * 4;
            p[0] = (unsigned char)(x * 4), p[1] = (unsigned char)(y * 4), p[2] = ((x ^ y) & 8) ? 255 : 40;
            p[3] = (unsigned char)((x + y) * 2);
        }
    for (int i = 0; i < 16 * 16; i++) {
        lm[i * 4] = (unsigned char)(i * 7), lm[i * 4 + 1] = (unsigned char)(255 - i), lm[i * 4 + 2] = 200;
        lm[i * 4 + 3] = 255;
    }
    GLuint tex[2];
    glGenTextures(2, tex);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGBA, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, img);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, lm);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(70, (double)W / H, 1, 50);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 3);
    glFogf(GL_FOG_END, 12);
    float fogc[4] = { 0.2f, 0.3f, 0.4f, 1 };
    glFogfv(GL_FOG_COLOR, fogc);
    static const GLenum bl[8][2] = { { 0, 0 }, { GL_ONE, GL_ONE }, { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA },
                                     { GL_DST_COLOR, GL_ZERO }, { GL_DST_COLOR, GL_SRC_ALPHA },
                                     { GL_SRC_ALPHA, GL_ONE }, { GL_ONE_MINUS_DST_COLOR, GL_ONE },
                                     { GL_ZERO, GL_SRC_COLOR } };
    unsigned seed = 7;
    for (int pass = 0; pass < 16; pass++) {
        int two = active && mtc && pass % 4 == 1;
        glBindTexture(GL_TEXTURE_2D, tex[0]);
        if (pass % 5 != 4) glEnable(GL_TEXTURE_2D);
        else glDisable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, pass % 3 == 2 ? GL_REPLACE : GL_MODULATE);
        if (two) {
            active(0x84C1);
            glBindTexture(GL_TEXTURE_2D, tex[1]);
            glEnable(GL_TEXTURE_2D);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            active(0x84C0);
        }
        if (bl[pass % 8][0]) {
            glEnable(GL_BLEND);
            glBlendFunc(bl[pass % 8][0], bl[pass % 8][1]);
        } else {
            glDisable(GL_BLEND);
        }
        if (pass % 2) glEnable(GL_ALPHA_TEST), glAlphaFunc(GL_GREATER, 0.3f);
        else glDisable(GL_ALPHA_TEST);
        if (pass % 3 == 0) glEnable(GL_FOG);
        else glDisable(GL_FOG);
        glDepthMask(pass % 4 != 3);
        glBegin(GL_TRIANGLES);
        for (int i = 0; i < 60; i++) {
            float cx = frand(&seed, -6, 6), cy = frand(&seed, -4, 4), cz = frand(&seed, -14, -2);
            for (int k = 0; k < 3; k++) {
                glColor4f(frand(&seed, 0, 1), frand(&seed, 0, 1), frand(&seed, 0, 1), frand(&seed, 0, 1));
                glTexCoord2f(frand(&seed, -1, 3), frand(&seed, -1, 3));
                if (two) mtc(0x84C1, frand(&seed, 0, 1), frand(&seed, 0, 1));
                glVertex3f(cx + frand(&seed, -3, 3), cy + frand(&seed, -3, 3), cz + frand(&seed, -2, 2));
            }
        }
        glEnd();
        if (two) {
            active(0x84C1);
            glDisable(GL_TEXTURE_2D);
            active(0x84C0);
        }
    }
    glDepthMask(GL_TRUE);
    static unsigned char col[W * H * 4];
    static GLuint dep[W * H];
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, col);
    glReadPixels(0, 0, W, H, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, dep);
    unsigned h = 2166136261u;
    for (int i = 0; i < W * H * 4; i++) h = (h ^ col[i]) * 16777619u;
    for (int i = 0; i < W * H; i++) h = (h ^ (dep[i] >> 8)) * 16777619u;
    int lit = 0;
    for (int i = 0; i < W * H; i++) lit += (col[i * 4] | col[i * 4 + 1] | col[i * 4 + 2]) != 0;
    glDeleteTextures(2, tex);
    reset();
    printf("    그림 해시 %08X (색이 있는 화소 %d개)\n", h, lit);
    return lit > W * H / 2;
}

/* What the 32-bit build's calls kept for later (pe32.c's ring: glVertex,
 * glColor, glBegin, glEnd... made at the next call that is not one) must
 * leave as the calls made at once would: the current values after
 * glEnd, a vector call's array as it was at the call, errors in their
 * order, display lists compiled and called, a ring filled many times
 * over, and each context's own state across wglMakeCurrent.  The x64
 * build checks the same. */
static int eq4(const float *a, float x, float y, float z, float w)
{
    return a[0] == x && a[1] == y && a[2] == z && a[3] == w;
}

static void batch_checks(HDC dc, HGLRC rc)
{
    reset();
    float c[4], n[4] = { 0, 0, 0, 0 }, t[4];
    glBegin(GL_POINTS);
    glColor4f(0.25f, 0.5f, 0.75f, 1), glNormal3f(0, 1, 0), glTexCoord2f(0.5f, 0.25f), glVertex3f(-100, -100, 0);
    float v[4] = { 0.125f, 0.375f, 0.625f, 0.875f }, nv[3] = { 1, 0, 0 };
    glColor4fv(v), glNormal3fv(nv);
    v[0] = 1, nv[0] = 0;                /* after the calls: what they were given counts */
    glEnd();
    glGetFloatv(GL_CURRENT_COLOR, c);
    glGetFloatv(GL_CURRENT_NORMAL, n);
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, t);
    check(eq4(c, 0.125f, 0.375f, 0.625f, 0.875f) && n[0] == 1 && n[1] == 0 && n[2] == 0 && eq4(t, 0.5f, 0.25f, 0, 1),
          "glEnd 뒤의 현재 색, 법선, 텍스처 좌표 (벡터 호출은 부른 때의 배열 값)");

    /* errors: the first one stays, in the order the calls were made */
    while (glGetError()) {}
    glEnable(0x1234);                   /* GL_INVALID_ENUM */
    glEnd();                            /* GL_INVALID_OPERATION: no glBegin */
    GLenum e1 = glGetError(), e2 = glGetError();
    glBegin(GL_TRIANGLES);
    glBegin(GL_TRIANGLES);              /* GL_INVALID_OPERATION */
    glEnd();
    glEnable(0x1234);
    GLenum e3 = glGetError(), e4 = glGetError();
    check(e1 == GL_INVALID_ENUM && e2 == GL_NO_ERROR && e3 == GL_INVALID_OPERATION && e4 == GL_NO_ERROR,
          "glGetError: 앞선 호출의 오류가 차례대로 (GL_INVALID_ENUM, GL_INVALID_OPERATION)");

    /* a display list: compiled, not drawn; then called, twice */
    GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    glColor3f(0, 1, 0);
    glBegin(GL_QUADS);
    glVertex2f(0, 0), glVertex2f(20, 0), glVertex2f(20, 20), glVertex2f(0, 20);
    glEnd();
    GLint in_list = 0;
    glGetIntegerv(GL_LIST_INDEX, &in_list);
    glTranslatef(40, 0, 0);             /* into the list too */
    glEndList();
    GLint after = -1;
    glGetIntegerv(GL_LIST_INDEX, &after);
    glColor3f(1, 0, 0);
    glGetFloatv(GL_CURRENT_COLOR, c);
    unsigned before = px(10, 10);
    glCallList(list);
    glCallList(list);
    glGetFloatv(GL_CURRENT_COLOR, t);
    unsigned a = px(10, 10), b = px(50, 10), z = px(90, 10);
    glDeleteLists(list, 1);
    report("list", b, 0x00FF00);
    check((GLuint)in_list == list && after == 0 && eq4(c, 1, 0, 0, 1) && before == 0 && a == 0x00FF00 &&
              b == 0x00FF00 && z == 0 && eq4(t, 0, 1, 0, 1),
          "표시 목록: glNewList로 기록만 하고, glCallList로 두 번 (색과 이동도 목록 안에서)");

    /* many more calls than a ring holds: the last triangle's colour wins */
    reset();
    glBegin(GL_TRIANGLES);
    for (int i = 0; i < 6000; i++) {
        glColor3ub((GLubyte)(i & 255), (GLubyte)(i >> 4), i == 5999 ? 255 : 0);
        glVertex2f(-1, -1), glVertex2f(2 * W + 2, -1), glVertex2f(-1, 2 * H + 2);
    }
    glEnd();
    unsigned last = px(W / 2, H / 2);
    report("many", last, (5999 & 255) << 16 | (5999 >> 4 & 255) << 8 | 255);
    check(last == ((5999 & 255) << 16 | (5999 >> 4 & 255) << 8 | 255), "삼각형 6000개를 한 glBegin에: 마지막 색이 남음");

    /* two contexts: each keeps its own current colour */
    HGLRC rc2 = wglCreateContext(dc);
    glColor3f(1, 0, 0);
    int ok = rc2 && wglMakeCurrent(dc, rc2);
    glColor3f(0, 0, 1);
    float c2[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_CURRENT_COLOR, c2);
    ok = ok && wglMakeCurrent(dc, rc);
    glGetFloatv(GL_CURRENT_COLOR, c);
    if (rc2) wglDeleteContext(rc2);
    check(ok && eq4(c, 1, 0, 0, 1) && eq4(c2, 0, 0, 1, 1), "문맥 두 개: wglMakeCurrent 앞뒤로 저마다의 현재 색");
    reset();
}

/* The vector calls whose array's size their pname gives (glLightfv,
 * glMaterialiv, glFogfv, glTexEnvfv, glTexParameteriv, glTexGendv...)
 * and glEdgeFlagv, kept for later in the 32-bit build too: a lit, fogged
 * scene with a generated texture, set up through them and drawn with a
 * material and an edge flag a vertex (in glBegin/glEnd), with a glLightfv
 * inside glBegin/glEnd as well; every array is scribbled on after its
 * call.  Drawn in a context of its own, made for it, so that it starts
 * from the defaults on any thread; its pixels, depths, errors and state
 * hashed.  The test (tools/pe32test.c) compares the hash with its calls
 * kept and with each crossing (WINRUN_GL32_NOBATCH=1), and the x64
 * build's.  ok: the state read back is what the arrays held at the
 * calls. */
static unsigned fnv(unsigned h, const void *p, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

static int eq4d(const double *a, float x, float y, float z, float w)
{
    return a[0] == (double)x && a[1] == (double)y && a[2] == (double)z && a[3] == (double)w;
}

static unsigned vec_scene(int *ok)
{
    unsigned h = 2166136261u;
    while (glGetError()) {}
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60, (double)W / H, 1, 30);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING), glEnable(GL_LIGHT0), glEnable(GL_LIGHT1);
    float a[4] = { 0.1f, 0.05f, 0.05f, 1 }, d[4] = { 0.9f, 0.8f, 0.6f, 1 }, s[4] = { 1, 1, 1, 1 };
    float pos[4] = { 2, 3, 4, 1 }, dir[3] = { 0.25f, 0, -1 }, cut = 50, ex = 6, att = 0.05f;
    GLint d1[4] = { 0x40000000, 0x10000000, 0x7fffffff, 0x7fffffff }, p1[4] = { -3, 0, 2, 1 }, at1 = 1;
    glLightfv(GL_LIGHT0, GL_AMBIENT, a), glLightfv(GL_LIGHT0, GL_DIFFUSE, d), glLightfv(GL_LIGHT0, GL_SPECULAR, s);
    glLightfv(GL_LIGHT0, GL_POSITION, pos), glLightfv(GL_LIGHT0, GL_LINEAR_ATTENUATION, &att);
    glLightiv(GL_LIGHT1, GL_DIFFUSE, d1), glLightiv(GL_LIGHT1, GL_POSITION, p1);
    glLightfv(GL_LIGHT1, GL_SPOT_DIRECTION, dir), glLightfv(GL_LIGHT1, GL_SPOT_CUTOFF, &cut);
    glLightfv(GL_LIGHT1, GL_SPOT_EXPONENT, &ex), glLightiv(GL_LIGHT1, GL_CONSTANT_ATTENUATION, &at1);
    float lm[4] = { 0.2f, 0.2f, 0.3f, 1 };
    GLint two = 1;
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, lm), glLightModeliv(GL_LIGHT_MODEL_TWO_SIDE, &two);
    float fc[4] = { 0.3f, 0.2f, 0.1f, 1 }, fs = 4, fe = 20;
    GLint fm = GL_LINEAR;
    glEnable(GL_FOG);
    glFogfv(GL_FOG_COLOR, fc), glFogiv(GL_FOG_MODE, &fm), glFogfv(GL_FOG_START, &fs), glFogfv(GL_FOG_END, &fe);
    unsigned char img[8 * 8 * 4];
    for (int i = 0; i < 64; i++) {
        unsigned char v = ((i ^ i >> 3) & 1) ? 255 : 30;
        img[i * 4] = v, img[i * 4 + 1] = (unsigned char)(255 - v), img[i * 4 + 2] = 128, img[i * 4 + 3] = 255;
    }
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    GLint filt = GL_NEAREST, wrap = 0x812D;     /* CLAMP_TO_BORDER */
    float bc[4] = { 0, 0.5f, 1, 1 }, ec[4] = { 1, 0.2f, 0.2f, 1 }, gmf = GL_OBJECT_LINEAR, sp[4] = { 0.3f, 0, 0, 0.5f };
    GLint mode = GL_BLEND, gm = GL_OBJECT_LINEAR;
    double tp[4] = { 0, 0.3, 0.1, 0.5 };
    glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filt), glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &filt);
    glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap), glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrap);
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, bc);
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, ec), glTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &mode);
    glTexGeniv(GL_S, GL_TEXTURE_GEN_MODE, &gm), glTexGenfv(GL_T, GL_TEXTURE_GEN_MODE, &gmf);
    glTexGenfv(GL_S, GL_OBJECT_PLANE, sp), glTexGendv(GL_T, GL_OBJECT_PLANE, tp);
    glEnable(GL_TEXTURE_GEN_S), glEnable(GL_TEXTURE_GEN_T), glEnable(GL_TEXTURE_2D);
    /* after the calls: what the arrays held at them counts */
    for (int i = 0; i < 4; i++) a[i] = d[i] = s[i] = pos[i] = lm[i] = fc[i] = bc[i] = ec[i] = sp[i] = 9, tp[i] = 9;
    for (int i = 0; i < 3; i++) dir[i] = 9;
    d1[0] = p1[0] = 5, at1 = two = fm = filt = wrap = mode = gm = 7, cut = ex = att = fs = fe = gmf = 3;

    unsigned seed = 11;
    float last[4] = { 0, 0, 0, 0 };
    for (int pass = 0; pass < 3; pass++) {
        glPolygonMode(GL_FRONT_AND_BACK, pass == 2 ? GL_LINE : GL_FILL);
        glBegin(GL_TRIANGLES);
        for (int i = 0; i < 40; i++) {
            float md[4] = { frand(&seed, 0, 1), frand(&seed, 0, 1), frand(&seed, 0, 1), 1 }, spec[4] = { 0.5f, 0.5f, 0.5f, 1 };
            GLint sh = (GLint)frand(&seed, 0, 100);
            glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, md), glMaterialiv(GL_FRONT, GL_SHININESS, &sh);
            glMaterialfv(GL_FRONT, GL_SPECULAR, spec);
            memcpy(last, md, sizeof last);
            md[0] = md[1] = 9, sh = 1000;
            float cx = frand(&seed, -5, 5), cy = frand(&seed, -4, 4), cz = frand(&seed, -18, -4);
            for (int k = 0; k < 3; k++) {
                GLboolean ef = (GLboolean)((i + k) & 1);
                glEdgeFlagv(&ef);
                ef = !ef;
                glNormal3f(frand(&seed, -1, 1), frand(&seed, -1, 1), 1);
                glVertex3f(cx + frand(&seed, -3, 3), cy + frand(&seed, -3, 3), cz + frand(&seed, -2, 2));
            }
            if (pass == 1 && i == 20) glLightfv(GL_LIGHT0, GL_DIFFUSE, md);   /* inside glBegin/glEnd */
        }
        glEnd();
        GLenum e = glGetError();
        h = fnv(h, &e, sizeof e);
    }
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    unsigned char *col = malloc(W * H * 4);       /* (not static: two threads draw it at once) */
    GLuint *dep = malloc(W * H * sizeof *dep);
    if (!col || !dep) {
        free(col), free(dep);
        *ok = 0;
        return 0;
    }
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, col);
    glReadPixels(0, 0, W, H, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, dep);
    h = fnv(h, col, W * H * 4);
    h = fnv(h, dep, W * H * sizeof *dep);
    float m[4], l1[4], sd[4] = { 0, 0, 0, 0 }, b[4], en[4], f[4], am[4], shin = -1;
    double pl[4];
    glGetMaterialfv(GL_FRONT, GL_DIFFUSE, m), glGetMaterialfv(GL_FRONT, GL_SHININESS, &shin);
    glGetLightfv(GL_LIGHT0, GL_AMBIENT, l1), glGetLightfv(GL_LIGHT1, GL_SPOT_DIRECTION, sd);
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, b), glGetTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, en);
    glGetFloatv(GL_FOG_COLOR, f), glGetFloatv(GL_LIGHT_MODEL_AMBIENT, am), glGetTexGendv(GL_T, GL_OBJECT_PLANE, pl);
    float st[] = { m[0], m[1], m[2], m[3], shin, l1[0], l1[1], l1[2], l1[3], sd[0], sd[1], sd[2], b[0], b[1], b[2], b[3],
                   en[0], en[1], en[2], en[3], f[0], f[1], f[2], f[3], am[0], am[1], am[2], am[3] };
    h = fnv(h, st, sizeof st);
    h = fnv(h, pl, sizeof pl);
    int lit = 0;
    for (int i = 0; i < W * H; i++) lit += (col[i * 4] | col[i * 4 + 1] | col[i * 4 + 2]) != 0;
    *ok = eq4(m, last[0], last[1], last[2], 1) && shin >= 0 && shin <= 100 && eq4(l1, 0.1f, 0.05f, 0.05f, 1) &&
          sd[0] == 0.25f && sd[1] == 0 && sd[2] == -1 && eq4(b, 0, 0.5f, 1, 1) && eq4(en, 1, 0.2f, 0.2f, 1) &&
          eq4(f, 0.3f, 0.2f, 0.1f, 1) && eq4(am, 0.2f, 0.2f, 0.3f, 1) && eq4d(pl, 0, 0.3f, 0.1f, 0.5f) && lit > W * H / 4;
    free(col), free(dep);
    glDeleteTextures(1, &tex);
    return h;
}

/* vec_scene in a context made for it on dc, then rc current again */
static unsigned vec_scene_ctx(HDC dc, HGLRC rc, int *ok)
{
    HGLRC own = wglCreateContext(dc);
    unsigned h = 0;
    *ok = 0;
    if (own && wglMakeCurrent(dc, own)) h = vec_scene(ok);
    wglMakeCurrent(dc, rc);
    if (own) wglDeleteContext(own);
    return h;
}

/* a window of W x H with an OpenGL context current on this thread */
static HGLRC gl_window(HWND *win, HDC *dc)
{
    RECT r = { 0, 0, W, H };
    AdjustWindowRect(&r, 0x00CF0000, FALSE);
    *win = CreateWindowExW(0, L"glcheck", L"glcheck", 0x00CF0000 | 0x10000000, 60, 60, r.right - r.left,
                           r.bottom - r.top, NULL, NULL, NULL, NULL);
    if (!*win) return NULL;
    *dc = GetDC(*win);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd, pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.cColorBits = 32, pfd.cDepthBits = 24;
    int fmt = ChoosePixelFormat(*dc, &pfd);
    HGLRC rc = fmt > 0 && SetPixelFormat(*dc, fmt, &pfd) ? wglCreateContext(*dc) : NULL;
    if (rc && !wglMakeCurrent(*dc, rc)) wglDeleteContext(rc), rc = NULL;
    return rc;
}

enum { VEC_RUNS = 4 };
static unsigned vec_hash[2][VEC_RUNS];
static int vec_ok[2];

/* the second thread: its own window and context (and its own ring) */
static DWORD WINAPI vec_thread(void *arg)
{
    (void)arg;
    HWND win;
    HDC dc;
    HGLRC rc = gl_window(&win, &dc);
    vec_ok[1] = rc != NULL;
    for (int i = 0; rc && i < VEC_RUNS; i++) {
        int ok;
        vec_hash[1][i] = vec_scene(&ok);
        vec_ok[1] = vec_ok[1] && ok;
    }
    wglMakeCurrent(NULL, NULL);
    if (rc) wglDeleteContext(rc);
    if (win) ReleaseDC(win, dc), DestroyWindow(win);
    return 0;
}

static void vec_checks(HDC dc, HGLRC rc)
{
    int ok;
    unsigned h = vec_scene_ctx(dc, rc, &ok);
    printf("    벡터 호출의 그림 해시 %08X\n", h);
    check(ok && h, "pname이 크기를 정하는 벡터 호출 (glLightfv, glMaterialiv, glFogfv, glTexEnvfv, glTexParameteriv, "
                   "glTexGendv...)과 glEdgeFlagv: glBegin 안팎에서, 부른 때의 배열 값으로");

    /* a wrong pname: its error in its place among the calls kept */
    reset();
    while (glGetError()) {}
    float v4[4] = { 1, 1, 1, 1 };
    glEnd();                                            /* GL_INVALID_OPERATION */
    glLightfv(GL_LIGHT0, 0x1234, v4);                   /* GL_INVALID_ENUM, after it */
    GLenum e1 = glGetError(), e2 = glGetError();
    glFogfv(0x1234, v4);                                /* GL_INVALID_ENUM, first */
    glEnd();
    glTexParameterfv(GL_TEXTURE_2D, 0x4321, v4);
    GLenum e3 = glGetError(), e4 = glGetError();
    glFogfv(GL_FOG_COLOR, v4);
    glLightfv(GL_LIGHT0 + 200, GL_AMBIENT, v4);         /* a wrong light: GL_INVALID_ENUM */
    glEnd();
    glMaterialfv(GL_FRONT, 0x4321, v4);
    GLenum e5 = glGetError(), e6 = glGetError();
    float fc[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_FOG_COLOR, fc);
    GLfloat zero[4] = { 0, 0, 0, 0 };
    glFogfv(GL_FOG_COLOR, zero);
    check(e1 == GL_INVALID_OPERATION && e2 == GL_NO_ERROR && e3 == GL_INVALID_ENUM && e4 == GL_NO_ERROR &&
              e5 == GL_INVALID_ENUM && e6 == GL_NO_ERROR && eq4(fc, 1, 1, 1, 1),
          "벡터 호출의 잘못된 pname: glGetError의 차례가 그대로");

    /* a second thread drawing at the same time, in its own context */
    vec_ok[0] = 1;
    HANDLE t = CreateThread(NULL, 0, vec_thread, NULL, 0, NULL);
    HGLRC own = wglCreateContext(dc);
    int mine = own && wglMakeCurrent(dc, own);
    for (int i = 0; mine && i < VEC_RUNS; i++) {
        vec_hash[0][i] = vec_scene(&ok);
        vec_ok[0] = vec_ok[0] && ok;
    }
    wglMakeCurrent(dc, rc);
    if (own) wglDeleteContext(own);
    if (t) WaitForSingleObject(t, INFINITE), CloseHandle(t);
    int same = t && mine && vec_ok[0] && vec_ok[1];
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < VEC_RUNS; i++) same = same && vec_hash[k][i] == h;
    if (!same) printf("    (해시 %08X %08X / %08X %08X)\n", vec_hash[0][0], vec_hash[0][1], vec_hash[1][0], vec_hash[1][1]);
    check(same, "스레드 두 개가 저마다의 문맥으로 함께 그림: 해시가 같음 (스레드마다의 고리)");
    reset();
}

/* glcheck.exe bench: what an OpenGL call costs, in nanoseconds a call.
 * The 32-bit build's calls cross pe32.c's call layer (32-bit to 64-bit
 * mode and back), the x64 build's go straight in; the difference is the
 * layer's.  Four loops: a state call outside glBegin/glEnd (glColor3f:
 * the call and little else), immediate mode (glColor4f, glTexCoord2f,
 * glVertex3f a vertex, triangles off the screen, so that the vertices
 * are transformed and clipped but nothing is drawn), glGetError and
 * glMaterialfv (an array whose size its pname gives). */
static double now_ns(void)
{
    static LONGLONG f;
    LONGLONG c;
    if (!f) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c * 1e9 / (double)f;
}

static void bench(void)
{
    enum { N = 200000 };
    reset();
    double t0 = now_ns();
    for (int i = 0; i < N; i++) glColor3f((float)(i & 255) / 255, 0.5f, 0.25f);
    double t1 = now_ns();
    glBegin(GL_TRIANGLES);
    for (int i = 0; i < N / 3; i++) {
        float x = (float)(i % 97) - 4000;               /* left of the window: clipped */
        glColor4f(1, (float)(i & 7) / 8, 0, 1), glTexCoord2f(0, 0), glVertex3f(x, 0, 0);
        glColor4f(1, 0, (float)(i & 7) / 8, 1), glTexCoord2f(1, 0), glVertex3f(x + 1, 0, 0);
        glColor4f(0, 1, (float)(i & 7) / 8, 1), glTexCoord2f(0, 1), glVertex3f(x, 1, 0);
    }
    glEnd();
    double t2 = now_ns();
    unsigned e = 0;
    for (int i = 0; i < N; i++) e |= glGetError();
    double t3 = now_ns();
    float mv[4] = { 0.5f, 0.25f, 0.125f, 1 };
    for (int i = 0; i < N; i++) mv[0] = (float)(i & 255) / 255, glMaterialfv(GL_FRONT, GL_DIFFUSE, mv);
    e |= glGetError();
    double t4 = now_ns();
    int v = N / 3 * 3;
    printf("glcheck bench: glColor3f %.1f ns, 한 꼭짓점(색, 텍스처 좌표, 위치) %.1f ns (호출당 %.1f ns), glGetError %.1f ns, glMaterialfv %.1f ns%s\n",
           (t1 - t0) / N, (t2 - t1) / v, (t2 - t1) / (3.0 * v), (t3 - t2) / N, (t4 - t3) / N, e ? " (오류!)" : "");
}

static int hash_only;                   /* glcheck.exe hash: only the scene's hash */
static int bench_only;                  /* glcheck.exe bench: ns a call (below) */
static int vhash_only;                  /* glcheck.exe vhash: only vec_scene's hash */

static LRESULT WINAPI proc(HWND w, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcW(w, m, wp, lp); }

static int run(void)
{
    printf("glcheck: Ditto의 OpenGL (opengl32, glu32)\n");
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = 0x20;                    /* CS_OWNDC, as OpenGL programs ask */
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"glcheck";
    RegisterClassExW(&wc);
    RECT r = { 0, 0, W, H };
    AdjustWindowRect(&r, 0x00CF0000, FALSE);
    HWND win = CreateWindowExW(0, L"glcheck", L"glcheck", 0x00CF0000 | 0x10000000, 40, 40, r.right - r.left,
                               r.bottom - r.top, NULL, NULL, NULL, NULL);
    check(win != NULL, "창 만들기");
    HDC dc = GetDC(win);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd, pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.cColorBits = 32, pfd.cDepthBits = 24;
    int fmt = ChoosePixelFormat(dc, &pfd);
    PIXELFORMATDESCRIPTOR got;
    memset(&got, 0, sizeof got);
    int n = DescribePixelFormat(dc, fmt, sizeof got, &got);
    check(fmt > 0 && SetPixelFormat(dc, fmt, &pfd) && n >= 1 && (got.dwFlags & PFD_SUPPORT_OPENGL) &&
              got.cDepthBits >= 16 && got.cColorBits >= 24,
          "픽셀 형식: ChoosePixelFormat, DescribePixelFormat (OpenGL, 깊이 24비트)");
    HGLRC rc = wglCreateContext(dc);
    check(rc && wglMakeCurrent(dc, rc) && wglGetCurrentContext() == rc && wglGetCurrentDC() == dc,
          "wglCreateContext, wglMakeCurrent");
    const char *ver = (const char *)glGetString(GL_VERSION), *ven = (const char *)glGetString(GL_VENDOR);
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    check(ver && ver[0] == '1' && ver[1] == '.' && ver[2] == '5' && ven && ext, "glGetString: 버전 1.5, 만든 곳, 확장 목록");
    if (ver && ven) printf("    %s / %s / %s\n", ven, (const char *)glGetString(GL_RENDERER), ver);
    if (bench_only) {
        bench();
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(rc);
        ReleaseDC(win, dc);
        DestroyWindow(win);
        fflush(stdout);
        return 0;
    }
    if (vhash_only) {
        int ok = 0;
        unsigned h = vec_scene(&ok);    /* in a context still as made */
        printf("    그림 해시 %08X\n", h);
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(rc);
        ReleaseDC(win, dc);
        DestroyWindow(win);
        fflush(stdout);
        return !ok;
    }
    if (hash_only) {
        int r = scene_hash();
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(rc);
        ReleaseDC(win, dc);
        DestroyWindow(win);
        fflush(stdout);
        return !r;
    }
    GLint vp[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_VIEWPORT, vp);
    check(vp[2] == W && vp[3] == H, "처음 뷰포트는 창의 크기");

    /* clearing */
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    check(px(0, 0) == 0xFF0000 && px(W - 1, H - 1) == 0xFF0000 && px(80, 60) == 0xFF0000, "glClear: 화면 전체가 빨강");

    /* a filled quad, flat colour */
    reset();
    glColor3ub(0, 255, 0);
    quad(20, 20, 60, 50, 0);
    check(px(20, 20) == 0x00FF00 && px(59, 49) == 0x00FF00 && px(60, 49) == 0 && px(19, 20) == 0 && px(40, 50) == 0,
          "사각형: 경계까지 정확히 채움 (40x30 화소)");

    /* smooth colours: the middle of an edge is the average of its ends */
    reset();
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0), glVertex2f(0, 0);
    glColor3f(0, 0, 1), glVertex2f(160, 0);
    glColor3f(0, 0, 1), glVertex2f(0, 120);
    glEnd();
    /* pixel (80, 0) has its centre at (80.5, 0.5): red weight 1 - 80.5/160 - 0.5/120 */
    unsigned mid = px(80, 0);
    report("smooth", mid, 0x7E0081);
    check(near(mid, 0x7E0081, 1) && near(px(1, 1), 0xF90006, 1), "색 보간 (부드러운 음영): 화소 중심에서 무게대로 섞임");
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0), glVertex2f(0, 0);
    glColor3f(0, 1, 0), glVertex2f(160, 0);
    glColor3f(0, 0, 1), glVertex2f(0, 120);
    glEnd();
    check(px(10, 10) == 0x0000FF && px(100, 5) == 0x0000FF, "평평한 음영: 마지막 꼭짓점의 색 하나");

    /* shared edges: two triangles of a quad, added together, touch every
     * pixel exactly once (no gaps, nothing twice) */
    reset();
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glColor3ub(100, 100, 100);
    glBegin(GL_TRIANGLES);
    glVertex2f(10.3f, 10.7f), glVertex2f(90.6f, 15.2f), glVertex2f(70.1f, 100.9f);
    glVertex2f(10.3f, 10.7f), glVertex2f(70.1f, 100.9f), glVertex2f(5.5f, 80.2f);
    glEnd();
    int twice = 0, gaps = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            unsigned p = px(x, y);
            if (p == 0xC8C8C8) twice++;
            /* inside the quad's interior (well away from its outline) */
            if (p == 0 && x > 20 && x < 60 && y > 30 && y < 70) gaps++;
        }
    check(!twice && !gaps, "공유 변: 두 삼각형 사이에 빈틈도, 두 번 칠한 화소도 없음 (top-left 규칙)");

    /* depth */
    reset();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glColor3f(0, 0, 1);
    quad(20, 20, 100, 100, 0.5f);       /* nearer: glOrtho looks down -z, depth 0.25 */
    glColor3f(1, 0, 0);
    quad(60, 60, 140, 110, -0.5f);      /* farther, depth 0.75 */
    check(px(80, 80) == 0x0000FF && px(120, 105) == 0xFF0000 && px(30, 30) == 0x0000FF, "깊이 검사: 가까운 면이 앞에 남음");
    float d = 0;
    glReadPixels(80, 80, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &d);
    check(fabsf(d - 0.25f) < 0.001f, "깊이 값 읽기 (glReadPixels, GL_DEPTH_COMPONENT)");
    glDepthMask(GL_FALSE);
    glColor3f(0, 1, 0);
    quad(0, 0, 10, 10, -0.9f);
    glReadPixels(5, 5, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &d);
    check(px(5, 5) == 0x00FF00 && d == 1.0f, "glDepthMask(GL_FALSE): 그리되 깊이는 그대로");
    glDepthMask(GL_TRUE);

    /* culling */
    reset();
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glBegin(GL_TRIANGLES);
    glVertex2f(10, 10), glVertex2f(70, 10), glVertex2f(10, 70);   /* counter-clockwise: front */
    glVertex2f(90, 10), glVertex2f(90, 70), glVertex2f(150, 10);  /* clockwise: back */
    glEnd();
    check(px(20, 20) == 0xFFFFFF && px(100, 20) == 0, "뒷면 제거 (glCullFace)");
    glFrontFace(GL_CW);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glVertex2f(10, 10), glVertex2f(70, 10), glVertex2f(10, 70);
    glVertex2f(90, 10), glVertex2f(90, 70), glVertex2f(150, 10);
    glEnd();
    check(px(20, 20) == 0 && px(100, 20) == 0xFFFFFF, "glFrontFace(GL_CW)로 앞뒤가 바뀜");
    glFrontFace(GL_CCW);

    /* scissor */
    reset();
    glEnable(GL_SCISSOR_TEST);
    glScissor(10, 10, 20, 20);
    glClearColor(0, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    check(px(10, 10) == 0x00FFFF && px(29, 29) == 0x00FFFF && px(30, 29) == 0 && px(9, 10) == 0, "가위 영역 (glScissor)");

    /* textures */
    reset();
    unsigned char tex[2 * 2 * 3] = { 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0 };
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    quad(0, 0, 100, 100, 0);
    check(px(10, 10) == 0xFF0000 && px(90, 10) == 0x00FF00 && px(10, 90) == 0x0000FF && px(90, 90) == 0xFFFF00,
          "텍스처 (최근접): 네 모서리에 네 텍셀");
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3f(0.5f, 0.5f, 0.5f);
    quad(0, 0, 100, 100, 0);
    check(near(px(10, 10), 0x800000, 1) && near(px(90, 90), 0x808000, 1), "GL_MODULATE: 텍스처 × 색");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glColor3f(1, 1, 1);
    quad(0, 0, 100, 100, 0);
    unsigned c = px(50, 50);
    report("bilinear", c, 0x7F7F3F);
    check(near(c, 0x807F40, 3), "텍스처 (쌍선형): 가운데는 네 텍셀의 평균");
    glDeleteTextures(1, &t);
    check(!glIsTexture(t), "glDeleteTextures");

    /* mipmaps: a fine checkerboard drawn small turns grey */
    reset();
    unsigned char *chk = malloc(64 * 64 * 4);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            unsigned char v = ((x ^ y) & 1) ? 255 : 0;
            unsigned char *p = chk + (y * 64 + x) * 4;
            p[0] = p[1] = p[2] = v, p[3] = 255;
        }
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    check(gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGBA, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, chk) == 0, "gluBuild2DMipmaps");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glEnable(GL_TEXTURE_2D);
    quad(0, 0, 8, 8, 0);
    c = px(4, 4);
    report("mip", c, 0x808080);
    check(near(c, 0x808080, 2), "밉맵: 64x64 바둑판을 8x8로 그리면 회색 (밉맵 수준 선택)");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    quad(0, 0, 8, 8, 0);
    c = px(4, 4);
    check(c == 0 || c == 0xFFFFFF, "밉맵 없이(최근접)는 흑백 그대로");
    GLint tw = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 3, GL_TEXTURE_WIDTH, &tw);
    check(tw == 8, "밉맵 수준 3의 폭은 8");
    glDeleteTextures(1, &t);
    free(chk);

    /* blending and alpha test */
    reset();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 0.5f);
    quad(0, 0, 50, 50, 0);
    check(near(px(25, 25), 0x808080, 1), "반투명 섞기 (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)");
    glDisable(GL_BLEND);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.6f);
    glColor4f(1, 0, 0, 0.5f);
    quad(0, 0, 50, 50, 0);
    glColor4f(0, 1, 0, 0.7f);
    quad(60, 0, 110, 50, 0);
    check(near(px(25, 25), 0x808080, 1) && px(80, 25) == 0x00FF00, "알파 검사 (GL_GREATER 0.6)");

    /* lighting */
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-1, 1, -1, 1, -10, 10);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    float pos[4] = { 0, 0, 1, 0 };      /* from the viewer's side, far away */
    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    glNormal3f(0, 0, 1);
    quad(-1, -1, 1, 1, 0);
    c = px(80, 60);
    report("lit", c, 0xD6D6D6);
    check(near(c, 0xD6D6D6, 1), "조명: 빛을 정면으로 받는 면 = 주변광 0.04 + 확산 0.8");
    glNormal3f(0, 0.70710678f, 0.70710678f);
    quad(-1, -1, 1, 1, 0);
    c = px(80, 60);
    report("lit45", c, 0x9A9A9A);
    check(near(c, 0x9A9A9A, 1), "조명: 45도 기운 면은 cos 45도만큼");
    float red[4] = { 1, 0, 0, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, red);
    glNormal3f(0, 0, 1);
    quad(-1, -1, 1, 1, 0);
    c = px(80, 60);
    check(near(c, 0xFF0A0A, 1), "재질의 확산색 (glMaterialfv): 빨강 1 + 주변광 0.04");
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glColor3f(0, 0, 1);
    quad(-1, -1, 1, 1, 0);
    c = px(80, 60);
    check(near(c, 0x0000FF, 2), "glColorMaterial: 색이 재질이 됨");
    glDisable(GL_COLOR_MATERIAL);
    float white[4] = { 0.8f, 0.8f, 0.8f, 1 }, spec[4] = { 1, 1, 1, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, white);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 20);
    glNormal3f(0, 0, 1);
    quad(-1, -1, 1, 1, 0);
    check(px(80, 60) == 0xFFFFFF, "반사광 (GL_SPECULAR, GL_SHININESS)");
    float nospec[4] = { 0, 0, 0, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, nospec);
    glDisable(GL_LIGHTING);

    /* fog */
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1, 1, -1, 1, 1, 100);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0);
    glFogf(GL_FOG_END, 20);
    float fogc[4] = { 0, 0, 1, 1 };
    glFogfv(GL_FOG_COLOR, fogc);
    glColor3f(1, 0, 0);
    quad(-50, -50, 50, 50, -10);        /* halfway into the fog */
    c = px(80, 60);
    report("fog", c, 0x800080);
    check(near(c, 0x800080, 2), "안개 (선형): 중간 거리에서 반은 안개 색");
    glDisable(GL_FOG);

    /* perspective and clipping: a quad that runs behind the viewer */
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(90, (double)W / H, 0.5, 50);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(1, 1, 0);
    glBegin(GL_QUADS);                  /* a floor from behind the camera to far ahead */
    glVertex3f(-5, -1, 5), glVertex3f(5, -1, 5), glVertex3f(5, -1, -40), glVertex3f(-5, -1, -40);
    glEnd();
    check(px(80, 2) == 0xFFFF00 && px(80, H - 2) == 0 && px(80, 56) == 0xFFFF00 && px(80, 62) == 0,
          "원근 투영과 클리핑: 카메라 뒤까지 이어진 바닥이 지평선 아래만 채움");
    GLdouble mv[16], pr[16], wx, wy, wz;
    glGetDoublev(GL_MODELVIEW_MATRIX, mv);
    glGetDoublev(GL_PROJECTION_MATRIX, pr);
    GLint vpi[4];
    glGetIntegerv(GL_VIEWPORT, vpi);
    gluProject(2, 1, -5, mv, pr, vpi, &wx, &wy, &wz);
    glClear(GL_COLOR_BUFFER_BIT);
    glPointSize(3);
    glBegin(GL_POINTS);
    glColor3f(0, 1, 1), glVertex3f(2, 1, -5);
    glEnd();
    glPointSize(1);
    check(px((int)wx, (int)wy) == 0x00FFFF, "gluProject가 가리키는 곳에 점이 찍힘");
    GLdouble ox, oy, oz;
    gluUnProject(wx, wy, wz, mv, pr, vpi, &ox, &oy, &oz);
    check(fabs(ox - 2) < 1e-3 && fabs(oy - 1) < 1e-3 && fabs(oz + 5) < 1e-3, "gluUnProject는 gluProject를 되돌림");

    /* perspective-correct texturing: on a floor going away, the texture's
     * middle (s = 0.5 along the depth) is nearer the horizon than the
     * screen's middle of the floor */
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60, (double)W / H, 1, 100);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    unsigned char two[2 * 3] = { 255, 0, 0, 0, 255, 0 };   /* 1x2: red near, green far */
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, two);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex3f(-4, -1, -2);
    glTexCoord2f(1, 0), glVertex3f(4, -1, -2);
    glTexCoord2f(1, 1), glVertex3f(4, -1, -20);
    glTexCoord2f(0, 1), glVertex3f(-4, -1, -20);
    glEnd();
    /* where the floor meets z = -(2+20)/2 = -11 on screen: red ends there */
    double z11[3];
    glGetDoublev(GL_MODELVIEW_MATRIX, mv);
    glGetDoublev(GL_PROJECTION_MATRIX, pr);
    gluProject(0, -1, -11, mv, pr, vpi, &z11[0], &z11[1], &z11[2]);
    int yb = (int)z11[1];
    check(px(80, yb - 2) == 0xFF0000 && px(80, yb + 2) == 0x00FF00, "원근 보정 텍스처: 텍스처의 반이 실제 거리의 반에 옴");
    glDeleteTextures(1, &t);

    /* display lists */
    reset();
    GLuint list = glGenLists(2);
    glNewList(list, GL_COMPILE);
    glColor3f(1, 0, 1);
    glTranslatef(10, 0, 0);
    quad(0, 0, 20, 20, 0);
    glEndList();
    check(px(15, 10) == 0, "GL_COMPILE: 기록만 하고 그리지 않음");
    glCallList(list);
    glCallList(list);                   /* translated twice */
    check(px(15, 10) == 0xFF00FF && px(35, 10) == 0xFF00FF && px(45, 10) == 0, "glCallList: 기록한 변환과 그리기를 다시");
    glLoadIdentity();
    glClear(GL_COLOR_BUFFER_BIT);
    glNewList(list + 1, GL_COMPILE_AND_EXECUTE);
    glTranslatef(0, 30, 0);
    glCallList(list);
    glEndList();
    check(px(15, 40) == 0xFF00FF && px(15, 10) == 0, "GL_COMPILE_AND_EXECUTE, 리스트 안의 리스트");
    glLoadIdentity();
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned char ids[2] = { 0, 1 };
    glListBase(list);
    glCallLists(2, GL_UNSIGNED_BYTE, ids);   /* x 10..30; then up 30 and x 20..40 */
    glListBase(0);
    check(px(15, 10) == 0xFF00FF && px(35, 40) == 0xFF00FF && px(15, 40) == 0, "glListBase, glCallLists");
    glDeleteLists(list, 2);
    check(!glIsList(list), "glDeleteLists");

    /* vertex arrays */
    reset();
    float verts[] = { 100, 10, 150, 10, 150, 60, 100, 60 };
    unsigned char cols[] = { 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255 };
    unsigned short idx[] = { 0, 1, 2, 0, 2, 3 };
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, verts);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, cols);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    check(px(110, 20) == 0xFF0000 && px(140, 50) == 0xFF0000, "꼭짓점 배열 (glDrawElements)");
    glDisableClientState(GL_COLOR_ARRAY);
    glColor3f(0, 1, 0);
    glDrawArrays(GL_QUADS, 0, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
    check(px(125, 35) == 0x00FF00, "glDrawArrays");

    /* lines */
    reset();
    glBegin(GL_LINES);
    glVertex2f(10.5f, 30.5f), glVertex2f(110.5f, 30.5f);
    glEnd();
    int on = 0;
    for (int x = 10; x < 111; x++) on += px(x, 30) == 0xFFFFFF;
    check(on >= 99 && px(60, 31) == 0 && px(60, 29) == 0, "선 (가로 100화소, 한 줄 굵기)");
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    quad(20, 50, 80, 90, 0);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    check(px(50, 70) == 0 && px(20, 70) == 0xFFFFFF, "glPolygonMode(GL_LINE): 테두리만");

    /* matrices and state */
    reset();
    glPushMatrix();
    glTranslatef(1, 2, 3);
    glRotatef(90, 0, 0, 1);
    float m[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, m);
    glPopMatrix();
    float m2[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, m2);
    check(fabsf(m[12] - 1) < 1e-6f && fabsf(m[14] - 3) < 1e-6f && fabsf(m[1] - 1) < 1e-6f && fabsf(m[4] + 1) < 1e-6f &&
              m2[12] == 0,
          "glTranslatef, glRotatef, glPushMatrix, glPopMatrix");
    glEnable(GL_DEPTH_TEST);
    glPushAttrib(GL_ENABLE_BIT);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glPopAttrib();
    check(glIsEnabled(GL_DEPTH_TEST) && !glIsEnabled(GL_BLEND), "glPushAttrib, glPopAttrib");
    while (glGetError()) {
    }
    glEnable(0x1234);
    GLenum e1 = glGetError(), e2 = glGetError();
    check(e1 == GL_INVALID_ENUM && e2 == GL_NO_ERROR, "glGetError: 잘못된 값을 한 번 알림");
    glPopMatrix();
    check(glGetError() == GL_STACK_UNDERFLOW, "행렬 스택이 비면 GL_STACK_UNDERFLOW");

    /* quadrics */
    reset();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-2, 2, -1.5, 1.5, -5, 5);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    GLUquadric *qd = gluNewQuadric();
    gluSphere(qd, 1, 24, 16);
    glDisable(GL_CULL_FACE);
    gluDeleteQuadric(qd);
    int inside = px(80, 60) == 0xFFFFFF && px(80 + 35, 60) == 0xFFFFFF, outside = px(80 + 45, 60) == 0 && px(80, 60 + 45) == 0;
    check(inside && outside, "gluSphere: 바깥쪽을 향한 원 (뒷면 제거를 켜도 보임)");

    /* text with wglUseFontBitmaps */
    reset();
    GLuint font = glGenLists(128);
    check(wglUseFontBitmapsW(dc, 0, 128, font), "wglUseFontBitmaps");
    glRasterPos2i(10, 20);
    glListBase(font);
    glCallLists(5, GL_UNSIGNED_BYTE, "Ditto");
    glListBase(0);
    int lit = 0;
    for (int y = 15; y < 40; y++)
        for (int x = 10; x < 60; x++) lit += px(x, y) == 0xFFFFFF;
    GLfloat rp[4];
    glGetFloatv(0xB07, rp);             /* GL_CURRENT_RASTER_POSITION */
    check(lit > 40 && rp[0] == 50, "글자 (glBitmap 리스트): 화소가 찍히고 다섯 글자만큼 나아감");
    glDeleteLists(font, 128);

    /* the stencil buffer */
    reset();
    GLint sbits = 0;
    glGetIntegerv(GL_STENCIL_BITS, &sbits);
    glClearColor(0, 0, 0, 1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    quad(20, 20, 60, 60, 0);            /* the mask: stencil 1, no colour */
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glColor3f(1, 0, 0);
    quad(0, 0, W, H, 0);                /* the whole window, kept to the mask */
    unsigned char sv[2] = { 9, 9 };
    glReadPixels(40, 40, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &sv[0]);
    glReadPixels(80, 80, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &sv[1]);
    check(sbits == 8 && px(40, 40) == 0xFF0000 && px(80, 80) == 0 && px(10, 10) == 0 && sv[0] == 1 && sv[1] == 0,
          "스텐실: 가린 곳에만 그림, 값 읽기 (8비트)");
    /* counting overlaps with INCR */
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_ALWAYS, 0, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    quad(10, 10, 50, 50, 0);
    quad(30, 30, 70, 70, 0);
    quad(40, 40, 90, 90, 0);
    unsigned char cnt[3] = { 0, 0, 0 };
    glReadPixels(15, 15, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &cnt[0]);
    glReadPixels(35, 35, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &cnt[1]);
    glReadPixels(45, 45, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &cnt[2]);
    check(cnt[0] == 1 && cnt[1] == 2 && cnt[2] == 3, "스텐실 INCR: 겹친 수를 셈");
    /* the depth-fail operation, as shadow volumes use it */
    glClear(GL_STENCIL_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    quad(0, 0, 60, 60, 0.5f);           /* near */
    glDepthMask(GL_FALSE);
    glStencilOp(GL_KEEP, GL_INCR, GL_KEEP);
    quad(30, 30, 90, 90, -0.5f);        /* far: counted only where hidden */
    glDepthMask(GL_TRUE);
    unsigned char zf[2] = { 9, 9 };
    glReadPixels(45, 45, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &zf[0]);
    glReadPixels(75, 75, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &zf[1]);
    check(zf[0] == 1 && zf[1] == 0, "스텐실 깊이 실패 연산 (그림자 볼륨에서 쓰는 방식)");
    /* the write mask, and the state read back */
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilMask(0x0F);
    glClearStencil(0xFF);
    glClear(GL_STENCIL_BUFFER_BIT);
    unsigned char wm = 0;
    glReadPixels(5, 5, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &wm);
    GLint ref = -1, fn = 0;
    glStencilFunc(GL_NOTEQUAL, 3, 0x7);
    glGetIntegerv(GL_STENCIL_REF, &ref);
    glGetIntegerv(GL_STENCIL_FUNC, &fn);
    check(wm == 0x0F && ref == 3 && fn == GL_NOTEQUAL, "스텐실 쓰기 마스크, 상태 읽기");
    glStencilMask(0xFF);
    glDisable(GL_STENCIL_TEST);

    /* user clip planes: given in object space, kept in eye space */
    reset();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glPushMatrix();
    glTranslatef(50, 0, 0);
    GLdouble eq[4] = { 1, 0, 0, 0 };    /* keep x >= 0 here, x >= 50 in the window */
    glClipPlane(GL_CLIP_PLANE0, eq);
    glPopMatrix();
    glEnable(GL_CLIP_PLANE0);
    glColor3f(0, 1, 0);
    quad(10, 10, 90, 90, 0);
    glBegin(GL_LINES);
    glVertex2f(10, 95), glVertex2f(90, 95);
    glEnd();
    GLdouble back[4] = { 0, 0, 0, 0 };
    glGetClipPlane(GL_CLIP_PLANE0, back);
    int cp_on = glIsEnabled(GL_CLIP_PLANE0);
    glDisable(GL_CLIP_PLANE0);
    check(px(30, 50) == 0 && px(70, 50) == 0x00FF00 && px(48, 50) == 0 && px(52, 50) == 0x00FF00 &&
          px(30, 95) == 0 && px(70, 95) == 0x00FF00 && cp_on && back[0] == 1 && back[3] == -50,
          "사용자 클리핑 평면 (glClipPlane): 면과 선이 잘리고, 눈 좌표로 저장됨");

    /* extensions: GL_ARB_multitexture and friends, by wglGetProcAddress */
    {
        typedef void (WINAPI *ACTIVE)(GLenum);
        typedef void (WINAPI *MTC2F)(GLenum, GLfloat, GLfloat);
        typedef void (WINAPI *LOCK)(GLint, GLsizei);
        enum { TEX0 = 0x84C0, TEX1 = 0x84C1, SGIS0 = 0x835E, SGIS1 = 0x835F };
        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        ACTIVE active = (ACTIVE)wglGetProcAddress("glActiveTextureARB");
        ACTIVE client = (ACTIVE)wglGetProcAddress("glClientActiveTextureARB");
        MTC2F mtc = (MTC2F)wglGetProcAddress("glMultiTexCoord2fARB");
        ACTIVE select = (ACTIVE)wglGetProcAddress("glSelectTextureSGIS");
        MTC2F smtc = (MTC2F)wglGetProcAddress("glMTexCoord2fSGIS");
        LOCK lock = (LOCK)wglGetProcAddress("glLockArraysEXT");
        void (WINAPI *unlock)(void) = (void (WINAPI *)(void))wglGetProcAddress("glUnlockArraysEXT");
        GLint units = 0;
        glGetIntegerv(0x84E2, &units);
        check(ext && strstr(ext, "GL_ARB_multitexture ") && strstr(ext, "GL_SGIS_multitexture ") &&
              strstr(ext, "GL_EXT_texture_env_add ") && active && client && mtc && select && smtc && lock && unlock &&
              wglGetProcAddress("glBindTextureEXT") && !wglGetProcAddress("glNoSuchFunction") && units == 2,
              "확장 목록과 wglGetProcAddress (멀티텍스처 등), 텍스처 유닛 2개");
        if (active && client && mtc && select && smtc && lock && unlock) {
            /* unit 0: orange, one texel; unit 1: white on the left, grey on the right */
            static const unsigned char orange[3] = { 255, 128, 0 }, wg[6] = { 255, 255, 255, 128, 128, 128 };
            static const unsigned char blue[3] = { 0, 0, 255 };
            GLuint tx[3];
            glGenTextures(3, tx);
            reset();
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            for (int k = 0; k < 3; k++) {
                glBindTexture(GL_TEXTURE_2D, tx[k]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                if (k == 0) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, orange);
                if (k == 1) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, wg);
                if (k == 2) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, blue);
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            active(TEX0);
            glBindTexture(GL_TEXTURE_2D, tx[0]);
            glEnable(GL_TEXTURE_2D);
            active(TEX1);
            glBindTexture(GL_TEXTURE_2D, tx[1]);
            glEnable(GL_TEXTURE_2D);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            GLint act = 0, b1 = 0;
            glGetIntegerv(0x84E0, &act);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &b1);
            active(TEX0);
            GLint b0 = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &b0);
            glBegin(GL_QUADS);
            glTexCoord2f(0.5f, 0.5f), mtc(TEX1, 0, 0), glVertex2f(10, 10);
            mtc(TEX1, 1, 0), glVertex2f(90, 10);
            mtc(TEX1, 1, 1), glVertex2f(90, 50);
            mtc(TEX1, 0, 1), glVertex2f(10, 50);
            glEnd();
            unsigned l = px(20, 30), r = px(80, 30);
            report("mtex l", l, 0xFF8000);
            report("mtex r", r, 0x804000);
            check(act == TEX1 && b1 == (GLint)tx[1] && b0 == (GLint)tx[0] && near(l, 0xFF8000, 1) && near(r, 0x804000, 2),
                  "멀티텍스처: 두 유닛을 곱함 (glActiveTextureARB, glMultiTexCoord2fARB)");

            /* unit 1's own texture matrix moves only unit 1's texture */
            active(TEX1);
            glMatrixMode(GL_TEXTURE);
            glTranslatef(0.5f, 0, 0);
            glMatrixMode(GL_MODELVIEW);
            active(TEX0);
            glBegin(GL_QUADS);
            glTexCoord2f(0.5f, 0.5f), mtc(TEX1, 0, 0), glVertex2f(10, 60);
            mtc(TEX1, 1, 0), glVertex2f(90, 60);
            mtc(TEX1, 1, 1), glVertex2f(90, 100);
            mtc(TEX1, 0, 1), glVertex2f(10, 100);
            glEnd();
            l = px(20, 80), r = px(80, 80);
            active(TEX1);
            glMatrixMode(GL_TEXTURE);
            glLoadIdentity();
            glMatrixMode(GL_MODELVIEW);
            active(TEX0);
            check(near(l, 0x804000, 2) && near(r, 0xFF8000, 1), "유닛 1의 텍스처 행렬은 유닛 1에만");

            /* GL_ADD on unit 1, unit 0 replacing: red + blue */
            glClear(GL_COLOR_BUFFER_BIT);
            static const unsigned char red[3] = { 255, 0, 0 };
            glBindTexture(GL_TEXTURE_2D, tx[0]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, red);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            active(TEX1);
            glBindTexture(GL_TEXTURE_2D, tx[2]);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
            active(TEX0);
            glColor3f(0.2f, 0.2f, 0.2f);
            quad(10, 10, 50, 50, 0);
            unsigned add = px(30, 30);
            report("add", add, 0xFF00FF);
            check(add == 0xFF00FF, "GL_ADD (GL_EXT_texture_env_add): 빨강 더하기 파랑");

            /* unit 1 off: unit 0 alone */
            active(TEX1);
            glDisable(GL_TEXTURE_2D);
            active(TEX0);
            quad(60, 10, 100, 50, 0);
            unsigned one = px(80, 30);
            check(one == 0xFF0000, "유닛 1을 끄면 유닛 0만");

            /* arrays: unit 1's coordinates from glClientActiveTextureARB's
             * array, drawn with glDrawArrays between glLockArraysEXT and
             * glUnlockArraysEXT */
            glClear(GL_COLOR_BUFFER_BIT);
            glColor3f(1, 1, 1);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            glBindTexture(GL_TEXTURE_2D, tx[0]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, orange);
            active(TEX1);
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, tx[1]);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            active(TEX0);
            static const float vtx[8] = { 10, 10, 90, 10, 90, 50, 10, 50 };
            static const float t0[8] = { .5f, .5f, .5f, .5f, .5f, .5f, .5f, .5f };
            static const float t1[8] = { 1, 0, 0, 0, 0, 1, 1, 1 };   /* mirrored: grey on the left */
            glEnableClientState(GL_VERTEX_ARRAY);
            glVertexPointer(2, GL_FLOAT, 0, vtx);
            client(TEX0);
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            glTexCoordPointer(2, GL_FLOAT, 0, t0);
            client(TEX1);
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            glTexCoordPointer(2, GL_FLOAT, 0, t1);
            lock(0, 4);
            glDrawArrays(GL_QUADS, 0, 4);
            unlock();
            GLint cl = 0;
            glGetIntegerv(0x84E1, &cl);
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            client(TEX0);
            int on0 = glIsEnabled(GL_TEXTURE_COORD_ARRAY);
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            glDisableClientState(GL_VERTEX_ARRAY);
            l = px(20, 30), r = px(80, 30);
            report("arr l", l, 0x804000);
            check(cl == TEX1 && on0 && near(l, 0x804000, 2) && near(r, 0xFF8000, 1),
                  "멀티텍스처 배열 (glClientActiveTextureARB, glDrawArrays, glLockArraysEXT)");

            /* GLQuake's way: glSelectTextureSGIS and glMTexCoord2fSGIS, in a display list */
            glClear(GL_COLOR_BUFFER_BIT);
            GLuint list = glGenLists(1);
            glNewList(list, GL_COMPILE);
            select(SGIS0);
            glBegin(GL_QUADS);
            smtc(SGIS0, .5f, .5f), smtc(SGIS1, 0, 0), glVertex2f(10, 10);
            smtc(SGIS1, 1, 0), glVertex2f(90, 10);
            smtc(SGIS1, 1, 1), glVertex2f(90, 50);
            smtc(SGIS1, 0, 1), glVertex2f(10, 50);
            glEnd();
            glEndList();
            select(SGIS1);
            glCallList(list);
            GLint sel = 0;
            glGetIntegerv(0x835C, &sel);
            l = px(20, 30), r = px(80, 30);
            check(sel == SGIS0 && near(l, 0xFF8000, 1) && near(r, 0x804000, 2),
                  "GLQuake 방식 (glSelectTextureSGIS, glMTexCoord2fSGIS), 디스플레이 리스트 안에서");
            glDeleteLists(list, 1);

            /* glPushAttrib(GL_TEXTURE_BIT) keeps both units and the active one */
            active(TEX1);
            glPushAttrib(GL_TEXTURE_BIT);
            glDisable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, tx[2]);
            active(TEX0);
            glBindTexture(GL_TEXTURE_2D, tx[2]);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
            glPopAttrib();
            GLint pa = 0, pb1 = 0, pb0 = 0, pe0 = 0, pon1 = 0;
            glGetIntegerv(0x84E0, &pa);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &pb1);
            pon1 = glIsEnabled(GL_TEXTURE_2D);
            active(TEX0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &pb0);
            glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &pe0);
            check(pa == TEX1 && pb1 == (GLint)tx[1] && pon1 && pb0 == (GLint)tx[0] && pe0 == GL_MODULATE,
                  "glPushAttrib(GL_TEXTURE_BIT): 두 유닛과 활성 유닛을 되돌림");
            active(TEX1);
            glDisable(GL_TEXTURE_2D);
            active(TEX0);
            glDisable(GL_TEXTURE_2D);
            glDeleteTextures(3, tx);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        }
    }

    gl11_rest();
    gl12_14();
    combine_checks();
    s3tc_checks();
    gl15_checks();
    tex_target_checks();
    fast_path_checks();
    batch_checks(dc, rc);
    vec_checks(dc, rc);

    /* SwapBuffers: what was drawn shows in the window */
    reset();
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 1, 0);
    quad(0, 0, 40, 30, 0);              /* the bottom-left corner */
    check(SwapBuffers(dc), "SwapBuffers");
    COLORREF tl = GetPixel(dc, 100, 10), bl = GetPixel(dc, 10, H - 5);
    report("swap tl", tl, 0xFF0000);
    report("swap bl", bl, 0x00FFFF);
    check(tl == 0xFF0000 && bl == 0x00FFFF, "창에 보인 그림: 위는 파랑, 왼쪽 아래 모서리는 노랑 (아래에서 위로 뒤집힘 없음)");

    /* drawing to the front buffer: it shows at glFlush, without a swap */
    glDrawBuffer(GL_FRONT);
    GLint dbuf = 0;
    glGetIntegerv(GL_DRAW_BUFFER, &dbuf);
    glColor3f(0, 1, 0);
    quad(0, 0, 40, 30, 0);
    glFlush();
    COLORREF fr = GetPixel(dc, 10, H - 5);
    glReadBuffer(GL_FRONT);
    unsigned rf = px(10, 5);
    glReadBuffer(GL_BACK);
    unsigned rb = px(10, 5);
    GLint rbuf = 0;
    glGetIntegerv(GL_READ_BUFFER, &rbuf);
    glDrawBuffer(GL_BACK);
    report("front", fr, 0x00FF00);
    check(dbuf == GL_FRONT && fr == 0x00FF00 && rf == 0x00FF00 && rb == 0xFFFF00 && rbuf == GL_BACK,
          "앞 버퍼에 그리기 (glDrawBuffer(GL_FRONT), glFlush, glReadBuffer)");

    check(scene_hash(), "삼각형 960개의 장면 (멀티텍스처, 블렌딩 8가지, 알파 테스트, 안개): 해시가 스레드 수와 무관 (petest)");

    wglMakeCurrent(NULL, NULL);
    check(wglGetCurrentContext() == NULL && wglDeleteContext(rc), "wglDeleteContext");
    ReleaseDC(win, dc);
    DestroyWindow(win);
    printf("glcheck: %d개 통과, %d개 실패\n", passed, failed);
    fflush(stdout);
    return failed;
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    hash_only = argc > 1 && !strcmp(argv[1], "hash");
    bench_only = argc > 1 && !strcmp(argv[1], "bench");
    vhash_only = argc > 1 && !strcmp(argv[1], "vhash");
    exit(run());
}
