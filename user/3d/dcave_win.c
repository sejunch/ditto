/*
 * dcave_win: "빛 동굴" as a Windows program.
 *
 * The same game as dcave (game.c, cave.c, art.c and the r3d engine,
 * compiled unchanged), with a front end written the way a Windows game of
 * the software-rendering years was: a window class and a message loop
 * (user32), a 32-bit DIB section the 3D picture is scaled into, the HUD's
 * letters drawn with TextOutW, and BitBlt to put each frame on the
 * screen (gdi32).  The Makefile builds dcave.exe from it with clang for
 * x86_64-pc-windows-msvc and lld-link, against msvcrt.dll, kernel32.dll,
 * user32.dll and gdi32.dll; Ditto runs it with winrun, in a window of
 * its own window system.
 *
 *     dcave.exe [--seed N] [--scale 1|2|3] [--size WxH]
 *     dcave.exe --bench N [--seed N] [--size WxH] [--shot f.ppm [--pose]]
 *     dcave.exe --demo SECONDS
 *
 * --bench needs no window and prints the same picture hash as dcave's:
 * the game is decided by the seed and the inputs alone, so the hash says
 * that the Windows build, under winrun, draws exactly the same pictures.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "win.h"
#include "wingui.h"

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

/* ---- the frame: a DIB section in a memory DC ---- */

static HWND wnd;
static HDC frame_dc;
static HBITMAP frame_bmp;
static HGDIOBJ frame_old;
static uint32_t *frame_px;
static int frame_w, frame_h;
static HFONT fonts[5];

static int make_frame(int w, int h)
{
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    if (frame_bmp && w == frame_w && h == frame_h) return 0;
    if (!frame_dc) frame_dc = CreateCompatibleDC(NULL);
    if (frame_bmp) {
        SelectObject(frame_dc, frame_old);
        DeleteObject(frame_bmp);
    }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi.bmiHeader);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;         /* top-down: row 0 at the top, as r3d draws */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    frame_bmp = CreateDIBSection(frame_dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!frame_bmp) return -1;
    frame_old = SelectObject(frame_dc, frame_bmp);
    frame_px = bits;
    frame_w = w;
    frame_h = h;
    SetBkMode(frame_dc, TRANSPARENT);
    return 0;
}

static void present(HDC dc) { BitBlt(dc, 0, 0, frame_w, frame_h, frame_dc, 0, 0, SRCCOPY); }

/* ---- the HUD's letters: GDI text into the frame ---- */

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
    HGDIOBJ old = SelectObject(frame_dc, font_of(scale));
    SetTextColor(frame_dc, RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255));
    TextOutW(frame_dc, x, y, w, n);
    SelectObject(frame_dc, old);
}

static int hud_width(void *ctx, const char *t)
{
    WCHAR w[256];
    int n = to_wide(t, w, 256);
    SIZE sz;
    HGDIOBJ old = SelectObject(frame_dc, font_of(1));
    GetTextExtentPoint32W(frame_dc, w, n, &sz);
    SelectObject(frame_dc, old);
    return sz.cx;
}

/* ---- input ---- */

static unsigned char held[256];         /* by virtual-key code */
static int quit, dragging, lastx, lasty, rshoot;
static game g;

static LRESULT WINAPI wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        held[wp & 255] = 1;
        if (lp & 0x40000000) return 0;                  /* auto-repeat */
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
        return 1;                       /* the frame covers it all */
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (frame_bmp) present(dc);
        EndPaint(h, &ps);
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

static void usage(FILE *f)
{
    fprintf(f, "사용법: dcave.exe [--seed 수] [--scale 1|2|3] [--size 가로x세로]\n"
               "       dcave.exe --bench 장수 [--seed 수] [--size 가로x세로] [--shot 파일.ppm [--pose]]\n"
               "       dcave.exe --demo 초 [--seed 수]\n"
               "\n"
               "빛 동굴의 Windows 판: user32와 gdi32로 창을 열고 그림을 그립니다.\n"
               "Ditto에서는 winrun이 Windows 프로그램처럼 실행합니다.\n"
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
        } else if (!strcmp(a, "--scale") && val) {
            scale = atoi(val);
            i++;
        } else if (!strcmp(a, "--size") && val && sscanf(val, "%dx%d", &W, &H) == 2) {
            size_given = 1;
            i++;
        } else {
            fprintf(stderr, "dcave.exe: 알 수 없는 인자: %s\n\n", a);
            usage(stderr);
            return 2;
        }
    }
    if (scale < 1 || scale > 4 || W < 160 || H < 120 || W > 4096 || H > 4096) {
        fprintf(stderr, "dcave.exe: 크기나 배율이 맞지 않습니다\n");
        return 2;
    }
    if (bench_frames > 0) {
        int r = game_bench(seed, bench_frames, size_given ? W : 320, size_given ? H : 240, shot, posed);
        fflush(stdout);
        return r;
    }

    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.lpszClassName = L"DittoLightCave";
    if (!RegisterClassExW(&wc)) {
        fprintf(stderr, "dcave.exe: 창 클래스를 등록하지 못했습니다\n");
        return 1;
    }
    RECT rc = { 0, 0, W, H };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    wnd = CreateWindowExW(0, L"DittoLightCave", L"빛 동굴 (Windows 판)", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                          rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, inst, NULL);
    if (!wnd) {
        fprintf(stderr, "dcave.exe: 창을 만들지 못했습니다\n");
        return 1;
    }
    if (game_make_art() < 0 || make_frame(W, H) < 0) {
        fprintf(stderr, "dcave.exe: 메모리가 모자랍니다\n");
        return 1;
    }
    ShowWindow(wnd, SW_SHOW);
    SetFocus(wnd);
    g.show_help = 1;
    game_start(&g, seed);

    r3d r;
    uint32_t *px = NULL;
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

        /* the picture size follows the window */
        RECT cr;
        GetClientRect(wnd, &cr);
        if (make_frame(cr.right, cr.bottom) < 0) break;
        if (frame_w / scale != rw || frame_h / scale != rh) {
            if (px) r3d_free(&r);
            free(px);
            rw = frame_w / scale;
            rh = frame_h / scale;
            if (rw < 16) rw = 16;
            if (rh < 16) rh = 16;
            px = malloc((size_t)rw * rh * 4);
            if (!px || r3d_init(&r, px, rw, rh, rw) < 0) {
                fprintf(stderr, "dcave.exe: 메모리가 모자랍니다\n");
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

        double r0 = game_now_ms();
        game_render(&g, &r);
        double r1 = game_now_ms();
        ms_sum += r1 - r0;
        ms_all += r1 - r0;
        game_scale_up(frame_px, frame_w, frame_h, frame_w, &r, scale);
        game_hud hud = { frame_px, frame_w, frame_h, frame_w, NULL, hud_text, hud_width };
        game_hud_draw(&g, &hud, fps, ms3d);
        HDC dc = GetDC(wnd);
        present(dc);
        ReleaseDC(wnd, dc);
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
            printf("dcave.exe 데모: %.0f초 동안 %ld장, 초당 %.1f장 (3D %.1f ms)\n", (r1 - start) / 1000, frames_total,
                   frames_total * 1000 / (r1 - start), ms3d);
            break;
        }
        /* at most 60 pictures a second: wait, but wake for input */
        double spent = game_now_ms() - t;
        if (spent < 16) MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(16 - spent), QS_ALLINPUT);
    }
    DestroyWindow(wnd);
    /* how it went, for tests (DCAVE_LOG=/dev/ttyS0) */
    const char *log = getenv("DCAVE_LOG");
    FILE *lf = log ? fopen(log, "a") : NULL;
    if (lf) {
        double secs = (game_now_ms() - start) / 1000;
        fprintf(lf, "dcave.exe: %ld장, %.1f초, 초당 %.1f장, 3D %.1f ms, %d층, 점수 %d, 걸은 거리 %.1f\n", frames_total,
                secs, frames_total / secs, frames_total ? ms_all / frames_total : 0, g.level, g.score, g.walked);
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
