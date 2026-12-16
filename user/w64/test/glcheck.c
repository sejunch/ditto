/*
 * glcheck.exe: a Windows program that tests Ditto's OpenGL (opengl32 and
 * glu32), the way an OpenGL game sets it up: a window, a pixel format,
 * a wgl context, then drawing that it reads back with glReadPixels to
 * see that the right pixels are there.
 *
 * Built with clang for x86_64-pc-windows-msvc and lld-link against
 * msvcrt.dll, with the headers in user/w64/test/inc (GL/gl.h and
 * GL/glu.h are made from user/w64/gl.c by tools/glheaders.py).  It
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
    check(ver && ver[0] == '1' && ver[1] == '.' && ven && ext, "glGetString: 버전 1.x, 만든 곳, 확장 목록");
    if (ver && ven) printf("    %s / %s / %s\n", ven, (const char *)glGetString(GL_RENDERER), ver);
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
    exit(run());
}
