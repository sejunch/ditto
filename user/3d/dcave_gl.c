/*
 * dcave_gl: "빛 동굴" drawn with OpenGL 1.1.
 *
 * The same game as dcave and dcave.exe (game.c, cave.c, art.c, compiled
 * unchanged), but every 3D picture is drawn by OpenGL, the way a Windows
 * game of the late 1990s did it: a window with CS_OWNDC, a pixel format
 * chosen with ChoosePixelFormat, a context from wglCreateContext, the
 * art uploaded once as mipmapped textures (glTexImage2D), the cave and
 * its things sent as vertex arrays (glDrawElements) with linear fog,
 * additive blending for glows and a depth buffer, the HUD put on top
 * with glDrawPixels, and SwapBuffers.  Nothing here knows whose OpenGL
 * it is: on Ditto it is opengl32.dll from winrun, which draws on the CPU.
 *
 *     dcave_gl.exe [--seed N] [--scale 1|2|3] [--size WxH] [--sharp]
 *     dcave_gl.exe --bench N [--seed N] [--size WxH] [--shot f.ppm [--pose]] [--sharp]
 *     dcave_gl.exe --demo SECONDS
 *
 * --sharp samples the textures as r3d does (nearest texel, nearest
 * mipmap); the default is bilinear, the look an OpenGL card gave.
 *
 * Light: the game lights each vertex with up to 4 times a texel's own
 * colour, and OpenGL 1.1 clamps colours to 1, so a triangle that is lit
 * brighter is drawn again, added on top (GL_ONE, GL_ONE, fog to black),
 * with what was left over: what multipass engines of the time did.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "win.h"
#include "wingui.h"
#include <GL/gl.h>
#include <GL/glu.h>

#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

/* ---- the clock ---- */

static LONGLONG qpf;

double game_now_ms(void)
{
    LONGLONG t;
    if (!qpf) QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&t);
    return (double)t * 1000.0 / (double)qpf;
}

/* ---- the OpenGL back end for game_render_gfx ---- */

static int sharp;                       /* nearest texels, as r3d */

typedef struct {
    const r3d_tex *t;
    GLuint name;
    int mip;                            /* the filter set: 1 mipmapped, 0 not, -1 none yet */
} gl_tex;

static gl_tex texs[32];
static int ntexs;
static float *cols;                     /* each pass's colours */
static int cols_cap;

/* the game's texture as an OpenGL one, uploaded the first time with all
 * its mipmap levels (0x00RRGGBB texels: opaque, but 0 when R3D_KEY) */
static GLuint tex_of(const r3d_tex *t)
{
    for (int i = 0; i < ntexs; i++)
        if (texs[i].t == t) return texs[i].name;
    if (ntexs == (int)(sizeof texs / sizeof texs[0])) return 0;
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    int w = 1 << t->logw, h = 1 << t->logh;
    uint32_t *buf = malloc((size_t)w * h * 4);
    if (!buf) return 0;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    for (int lvl = 0; lvl < t->levels; lvl++) {
        int lw = w >> lvl > 0 ? w >> lvl : 1, lh = h >> lvl > 0 ? h >> lvl : 1;
        for (int i = 0; i < lw * lh; i++) buf[i] = t->mip[lvl][i] ? 0xff000000u | t->mip[lvl][i] : 0;
        glTexImage2D(GL_TEXTURE_2D, lvl, GL_RGBA, lw, lh, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, buf);
    }
    free(buf);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, sharp ? GL_NEAREST : GL_LINEAR);
    texs[ntexs] = (gl_tex){ t, name, -1 };
    return texs[ntexs++].name;
}

static void bind(const r3d_tex *t, int mip)
{
    if (!t) {
        glDisable(GL_TEXTURE_2D);
        return;
    }
    GLuint name = tex_of(t);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, name);
    for (int i = 0; i < ntexs; i++)
        if (texs[i].name == name && texs[i].mip != mip) {
            GLint f = mip ? (sharp ? GL_NEAREST_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_NEAREST) : sharp ? GL_NEAREST : GL_LINEAR;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
            texs[i].mip = mip;
        }
}

static void color3(uint32_t rgb, float *c)
{
    c[0] = (rgb >> 16 & 255) / 255.0f;
    c[1] = (rgb >> 8 & 255) / 255.0f;
    c[2] = (rgb & 255) / 255.0f;
    c[3] = 1;
}

typedef struct {
    int w, h;                           /* where the 3D picture goes: (0, 0) to (w, h) */
    float fog[4];
} gl_out;

static void gl_begin(void *ctx, const game_frame *f)
{
    gl_out *o = ctx;
    glViewport(0, 0, o->w, o->h);
    glDisable(GL_SCISSOR_TEST);
    float c[4];
    color3(f->clear, c);
    glClearColor(c[0], c[1], c[2], 1);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(f->fovy * 57.29577951, f->aspect, f->near, 64.0);
    glMatrixMode(GL_MODELVIEW);
    float m[16];                        /* m4 is by rows, OpenGL by columns */
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) m[j * 4 + i] = f->camera.m[i * 4 + j];
    glLoadMatrixf(m);

    color3(f->fog_color, o->fog);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, f->fog_near);
    glFogf(GL_FOG_END, f->fog_far);
    glFogfv(GL_FOG_COLOR, o->fog);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
    glShadeModel(GL_SMOOTH);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glBlendFunc(GL_ONE, GL_ONE);
    glAlphaFunc(GL_GREATER, 0.5f);
    glDisable(GL_LIGHTING);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
}

static void gl_draw(void *ctx, const m4 *vp, const r3d_vert *v, int nv, const uint16_t *idx, int ni, const r3d_tex *t,
                    unsigned flags)
{
    gl_out *o = ctx;
    if (nv <= 0 || ni <= 0) return;
    if (nv * 3 > cols_cap) {
        cols_cap = nv * 3 + 4096;
        free(cols);
        cols = malloc((size_t)cols_cap * sizeof *cols);
        if (!cols) {
            cols_cap = 0;
            return;
        }
    }
    glVertexPointer(3, GL_FLOAT, sizeof *v, &v->x);
    glTexCoordPointer(2, GL_FLOAT, sizeof *v, &v->u);
    glColorPointer(3, GL_FLOAT, 0, cols);
    bind(t, !(flags & R3D_NO_MIPMAP));
    if (flags & R3D_CULL_NONE)
        glDisable(GL_CULL_FACE);
    else
        glEnable(GL_CULL_FACE);
    if (flags & R3D_KEY)
        glEnable(GL_ALPHA_TEST);
    else
        glDisable(GL_ALPHA_TEST);
    int fog = !(flags & R3D_NO_FOG), add = (flags & R3D_ADD) != 0;
    /* light above 1 comes in more passes, each adding up to 1 more */
    for (int pass = 0; pass < 4; pass++) {
        float lo = (float)pass;
        int more = 0;
        for (int i = 0; i < nv; i++) {
            const float *l = &v[i].r;
            for (int k = 0; k < 3; k++) {
                float c = l[k] - lo;
                if (c > 1) more = 1;
                cols[i * 3 + k] = c < 0 ? 0 : c > 1 ? 1 : c;
            }
        }
        int adding = add || pass > 0;
        if (adding)
            glEnable(GL_BLEND);
        else
            glDisable(GL_BLEND);
        glDepthMask(adding || (flags & R3D_NO_DEPTH_WRITE) ? GL_FALSE : GL_TRUE);
        if (fog) {
            static const float black[4] = { 0, 0, 0, 1 };
            glEnable(GL_FOG);
            glFogfv(GL_FOG_COLOR, pass > 0 ? black : o->fog);
        } else {
            glDisable(GL_FOG);
        }
        glDrawElements(GL_TRIANGLES, ni, GL_UNSIGNED_SHORT, idx);
        if (!more) break;
    }
    if (fog) glFogfv(GL_FOG_COLOR, o->fog);
    (void)vp;
}

/* the 3D picture, w x h at the window's bottom left, top-down 0x00RRGGBB */
static uint32_t *rows;
static int rows_cap;

static void gl_read(void *ctx, uint32_t *px)
{
    gl_out *o = ctx;
    if (o->w * o->h > rows_cap) {
        rows_cap = o->w * o->h;
        free(rows);
        rows = malloc((size_t)rows_cap * 4);
        if (!rows) {
            rows_cap = 0;
            return;
        }
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, o->w, o->h, GL_BGRA_EXT, GL_UNSIGNED_BYTE, rows);
    for (int y = 0; y < o->h; y++)          /* OpenGL's rows go up */
        for (int x = 0; x < o->w; x++) px[(size_t)y * o->w + x] = rows[(size_t)(o->h - 1 - y) * o->w + x] & 0xffffff;
}

/* ---- the window and its context ---- */

static HWND wnd;
static HDC wnd_dc;
static HGLRC glrc;
static HDC text_dc;                     /* the HUD's letters: GDI into a DIB section */
static HBITMAP text_bmp;
static HGDIOBJ text_old;
static uint32_t *frame_px;              /* the whole picture with the HUD, top-down */
static int frame_w, frame_h;
static HFONT fonts[5];

static int make_frame(int w, int h)
{
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    if (text_bmp && w == frame_w && h == frame_h) return 0;
    if (!text_dc) text_dc = CreateCompatibleDC(NULL);
    if (text_bmp) {
        SelectObject(text_dc, text_old);
        DeleteObject(text_bmp);
    }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi.bmiHeader);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    text_bmp = CreateDIBSection(text_dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!text_bmp) return -1;
    text_old = SelectObject(text_dc, text_bmp);
    frame_px = bits;
    frame_w = w;
    frame_h = h;
    SetBkMode(text_dc, TRANSPARENT);
    return 0;
}

static int to_wide(const char *utf8, WCHAR *out, int cap)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, cap);
    return n > 0 ? n - 1 : 0;
}

static HFONT font_of(int scale)
{
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    if (!fonts[scale])
        fonts[scale] = CreateFontW(-16 * scale, 0, 0, 0, FW_NORMAL, 0, 0, 0, 0, 0, 0, 0, 0, L"Ditto");
    return fonts[scale];
}

static void hud_text(void *ctx, int x, int y, const char *t, uint32_t rgb, int scale)
{
    WCHAR w[256];
    int n = to_wide(t, w, 256);
    HGDIOBJ old = SelectObject(text_dc, font_of(scale));
    SetTextColor(text_dc, RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255));
    TextOutW(text_dc, x, y, w, n);
    SelectObject(text_dc, old);
}

static int hud_width(void *ctx, const char *t)
{
    WCHAR w[256];
    int n = to_wide(t, w, 256);
    SIZE sz;
    HGDIOBJ old = SelectObject(text_dc, font_of(1));
    GetTextExtentPoint32W(text_dc, w, n, &sz);
    SelectObject(text_dc, old);
    return sz.cx;
}

/* the 3D picture made `scale` times bigger into the frame */
static void scale_up(const uint32_t *small, int sw, int sh, int scale)
{
    for (int y = 0; y < frame_h; y++) {
        int sy = y / scale < sh ? y / scale : sh - 1;
        const uint32_t *src = small + (size_t)sy * sw;
        uint32_t *d = frame_px + (size_t)y * frame_w;
        if (y % scale && y > 0) {
            memcpy(d, d - frame_w, (size_t)frame_w * 4);
            continue;
        }
        for (int x = 0; x < frame_w; x++) {
            int sx = x / scale < sw ? x / scale : sw - 1;
            d[x] = src[sx];
        }
    }
}

/* the frame, HUD and all, over the whole window, top row first */
static void put_frame(void)
{
    glViewport(0, 0, frame_w, frame_h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, frame_w, 0, frame_h, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_FOG);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_TEXTURE_2D);
    glRasterPos2f(0, frame_h - 0.25f);
    glPixelZoom(1, -1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glDrawPixels(frame_w, frame_h, GL_BGRA_EXT, GL_UNSIGNED_BYTE, frame_px);
    glPixelZoom(1, 1);
}

/* ---- input ---- */

static unsigned char held[256];
static int quit, dragging, lastx, lasty, rshoot;
static game g;

static LRESULT WINAPI wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        held[wp & 255] = 1;
        if (lp & 0x40000000) return 0;
        if (wp == VK_ESCAPE) quit = 1;
        if (wp == 'M') g.show_map = !g.show_map;
        if (wp == VK_F1) g.show_help = g.show_help ? 0 : 2;
        if (wp == 'P') g.paused = !g.paused;
        if (wp == VK_RETURN && g.state == DEAD) game_restart(&g);
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        held[wp & 255] = 0;
        return 0;
    case WM_KILLFOCUS:
        memset(held, 0, sizeof held);
        dragging = rshoot = 0;
        return 0;
    case WM_LBUTTONDOWN:
        dragging = 1;
        lastx = GET_X_LPARAM(lp);
        lasty = GET_Y_LPARAM(lp);
        SetCapture(h);
        return 0;
    case WM_LBUTTONUP:
        dragging = 0;
        ReleaseCapture();
        return 0;
    case WM_RBUTTONDOWN:
        rshoot = 1;
        return 0;
    case WM_RBUTTONUP:
        rshoot = 0;
        return 0;
    case WM_MOUSEMOVE:
        if (dragging && !g.paused) {
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            game_look(&g, (x - lastx) * 0.006f, -(y - lasty) * 0.006f);
            lastx = x;
            lasty = y;
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        if (glrc) SwapBuffers(wnd_dc);  /* the last frame again */
        return 0;
    }
    case WM_CLOSE:
        quit = 1;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* a window with an OpenGL context made current on its DC */
static int open_window(int W, int H, int show)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.lpszClassName = L"DittoLightCaveGL";
    if (!RegisterClassExW(&wc)) {
        fprintf(stderr, "dcave_gl.exe: 창 클래스를 등록하지 못했습니다\n");
        return -1;
    }
    RECT rc = { 0, 0, W, H };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    wnd = CreateWindowExW(0, L"DittoLightCaveGL", L"빛 동굴 (OpenGL 판)", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                          CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, inst, NULL);
    if (!wnd) {
        fprintf(stderr, "dcave_gl.exe: 창을 만들지 못했습니다\n");
        return -1;
    }
    wnd_dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.iLayerType = PFD_MAIN_PLANE;
    int fmt = ChoosePixelFormat(wnd_dc, &pfd);
    if (!fmt || !SetPixelFormat(wnd_dc, fmt, &pfd) || !(glrc = wglCreateContext(wnd_dc)) || !wglMakeCurrent(wnd_dc, glrc)) {
        fprintf(stderr, "dcave_gl.exe: OpenGL을 쓸 수 없습니다\n");
        return -1;
    }
    if (show) {
        ShowWindow(wnd, SW_SHOW);
        SetFocus(wnd);
    }
    return 0;
}

static void close_window(void)
{
    wglMakeCurrent(NULL, NULL);
    if (glrc) wglDeleteContext(glrc);
    glrc = NULL;
    DestroyWindow(wnd);
}

static void usage(FILE *f)
{
    fprintf(f, "사용법: dcave_gl.exe [--seed 수] [--scale 1|2|3] [--size 가로x세로] [--sharp]\n"
               "       dcave_gl.exe --bench 장수 [--seed 수] [--size 가로x세로] [--shot 파일.ppm [--pose]] [--sharp]\n"
               "       dcave_gl.exe --demo 초 [--seed 수]\n"
               "\n"
               "빛 동굴의 OpenGL 판: 동굴과 수정, 그림자, 빛을 모두 OpenGL 1.1로 그립니다\n"
               "(텍스처와 밉맵, 안개, 덧그리기, 깊이 버퍼).  --sharp는 텍스처를 가장 가까운 점으로 읽습니다.\n"
               "Ditto에서는 winrun의 opengl32.dll이 CPU로 그립니다.\n"
               "\n"
               "조작: W A S D/화살표 걷기, ← → Q E 돌기, 마우스 끌기 둘러보기, Space/F/오른쪽 단추 빛 쏘기,\n"
               "      Shift 달리기, M 지도, P 멈춤, F1 도움말, Esc 끝내기\n");
}

static int run(int argc, char **argv)
{
    uint32_t seed = 1;
    int bench_frames = 0, scale = 2, W = 640, H = 480, size_given = 0, posed = 0;
    float demo = 0;
    const char *shot = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "--seed") && val) {
            seed = (uint32_t)strtoul(val, NULL, 0);
            i++;
        } else if (!strcmp(a, "--bench") && val) {
            bench_frames = atoi(val);
            i++;
        } else if (!strcmp(a, "--demo") && val) {
            demo = (float)atof(val);
            i++;
        } else if (!strcmp(a, "--shot") && val) {
            shot = val;
            i++;
        } else if (!strcmp(a, "--pose")) {
            posed = 1;
        } else if (!strcmp(a, "--sharp")) {
            sharp = 1;
        } else if (!strcmp(a, "--scale") && val) {
            scale = atoi(val);
            i++;
        } else if (!strcmp(a, "--size") && val && sscanf(val, "%dx%d", &W, &H) == 2) {
            size_given = 1;
            i++;
        } else {
            fprintf(stderr, "dcave_gl.exe: 알 수 없는 인자: %s\n\n", a);
            usage(stderr);
            return 2;
        }
    }
    if (scale < 1 || scale > 4 || W < 160 || H < 120 || W > 4096 || H > 4096) {
        fprintf(stderr, "dcave_gl.exe: 크기나 배율이 맞지 않습니다\n");
        return 2;
    }
    if (game_make_art() < 0) {
        fprintf(stderr, "dcave_gl.exe: 메모리가 모자랍니다\n");
        return 1;
    }
    if (bench_frames > 0) {
        /* the scripted walk of dcave --bench, drawn by OpenGL in a window
         * that isn't shown */
        int bw = size_given ? W : 320, bh = size_given ? H : 240;
        if (open_window(bw, bh, 0) < 0) return 1;
        gl_out o = { bw, bh, { 0 } };
        game_gfx gx = { &o, bw, bh, 0.05f, gl_begin, gl_draw };
        game_bench_to to = { &gx, gl_read, "dcave_gl (OpenGL)" };
        int r = game_bench_out(seed, bench_frames, bw, bh, shot, posed, &to);
        printf("OpenGL: %s, %s\n", (const char *)glGetString(GL_RENDERER), sharp ? "가까운 점" : "쌍선형 거르기");
        fflush(stdout);
        close_window();
        return r;
    }

    if (open_window(W, H, 1) < 0) return 1;
    if (make_frame(W, H) < 0) {
        fprintf(stderr, "dcave_gl.exe: 메모리가 모자랍니다\n");
        return 1;
    }
    g.show_help = 1;
    game_start(&g, seed);

    uint32_t *small = NULL;
    int rw = 0, rh = 0;
    double last = game_now_ms(), acc = 0, fps_t = last, start = last;
    int fps_frames = 0;
    float fps = 0, ms3d = 0;
    double ms_sum = 0, ms_all = 0;
    game_script sc = { 0 };
    long frames_total = 0;

    while (!quit) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) quit = 1;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (quit) break;

        RECT cr;
        GetClientRect(wnd, &cr);
        if (make_frame(cr.right, cr.bottom) < 0) break;
        if (frame_w / scale != rw || frame_h / scale != rh) {
            rw = frame_w / scale > 16 ? frame_w / scale : 16;
            rh = frame_h / scale > 16 ? frame_h / scale : 16;
            free(small);
            small = malloc((size_t)rw * rh * 4);
            if (!small) {
                fprintf(stderr, "dcave_gl.exe: 메모리가 모자랍니다\n");
                return 1;
            }
        }

        double t = game_now_ms();
        double el = t - last;
        last = t;
        if (el > 250) el = 250;
        if (!g.paused) acc += el / 1000;
        while (acc >= TICK) {
            game_input in = { 0 };
            if (demo > 0) {
                game_script_input(&g, &sc, &in);
            } else {
                unsigned char *k = held;
                in.fwd = (float)((k['W'] || k[VK_UP]) - (k['S'] || k[VK_DOWN]));
                in.side = (float)(k['D'] - k['A']);
                in.turn = (float)((k[VK_RIGHT] || k['E']) - (k[VK_LEFT] || k['Q']));
                in.run = k[VK_SHIFT];
                in.shoot = k[VK_SPACE] || k['F'] || rshoot;
            }
            game_step(&g, &in);
            acc -= TICK;
            if (g.t > 10 && g.show_help == 1 && demo <= 0) g.show_help = 0;
        }

        /* the 3D picture by OpenGL, rw x rh at the bottom left */
        double r0 = game_now_ms();
        gl_out o = { rw, rh, { 0 } };
        game_gfx gx = { &o, rw, rh, 0.05f, gl_begin, gl_draw };
        game_render_gfx(&g, &gx);
        double r1 = game_now_ms();
        ms_sum += r1 - r0;
        ms_all += r1 - r0;
        /* then read back, made bigger, the HUD drawn on, and put over the
         * whole window */
        gl_read(&o, small);
        scale_up(small, rw, rh, scale);
        game_hud hud = { frame_px, frame_w, frame_h, frame_w, NULL, hud_text, hud_width };
        game_hud_draw(&g, &hud, fps, ms3d);
        put_frame();
        SwapBuffers(wnd_dc);

        fps_frames++;
        frames_total++;
        if (r1 - fps_t >= 1000) {
            fps = (float)(fps_frames * 1000 / (r1 - fps_t));
            ms3d = (float)(ms_sum / fps_frames);
            fps_frames = 0;
            ms_sum = 0;
            fps_t = r1;
        }
        if (demo > 0 && r1 - start >= demo * 1000) {
            printf("dcave_gl.exe 데모: %.0f초 동안 %ld장, 초당 %.1f장 (OpenGL 3D %.1f ms)\n", (r1 - start) / 1000,
                   frames_total, frames_total * 1000 / (r1 - start), ms3d);
            break;
        }
        double spent = game_now_ms() - t;
        if (spent < 16) MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(16 - spent), QS_ALLINPUT);
    }
    close_window();
    const char *log = getenv("DCAVE_LOG");
    FILE *lf = log ? fopen(log, "a") : NULL;
    if (lf) {
        double secs = (game_now_ms() - start) / 1000;
        fprintf(lf, "dcave_gl.exe: %ld장, %.1f초, 초당 %.1f장, OpenGL 3D %.1f ms, %d층, 점수 %d, 걸은 거리 %.1f\n",
                frames_total, secs, frames_total / secs, frames_total ? ms_all / frames_total : 0, g.level, g.score,
                g.walked);
        fclose(lf);
    }
    fflush(stdout);
    return 0;
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    exit(run(argc, argv));
}
