/*
 * d3d9check.exe: a Windows program that draws with Direct3D 9, as the
 * games of the 2000s do, for DXVK's d3d9.dll on winrun's vulkan-1.dll.
 * It is built for x64 (d3d9check.exe) and for 32-bit Windows
 * (d3d9check32.exe, through pe32.c's call layer and DXVK's x32 d3d9.dll).
 * Direct3DCreate9 and CreateDevice on a window, then with the fixed
 * function pipeline (no shaders: transformed vertices, D3DFVF_XYZRHW)
 *
 *   - a triangle with a colour at each corner, drawn into a 64x64 render
 *     target and read back (GetRenderTargetData into a system memory
 *     surface, LockRect): the clear colour outside, the corners' colours
 *     near them, a mix in the middle;
 *   - a quad with a 2x2 managed texture (red, green / blue, white,
 *     written with LockRect), point sampled, read back the same way;
 *   - FRAMES frames presented to the window (the triangle turning, the
 *     quad beside it), timed.
 *
 *   d3d9check.exe [FRAMES] [--hold SECONDS]
 *
 * d3d9.dll (DXVK's) is in the program's folder.  Without
 * D3DCREATE_FPU_PRESERVE, Direct3D 9 sets the x87 to 24-bit precision, as
 * on Windows; the 32-bit program checks that it did and that the C
 * runtime still prints exactly.  It prints a line per check ("통과" or
 * "실패") and exits with the number of failures.  The interfaces are called
 * through their tables of functions, in the order of Microsoft's d3d9.h
 * (Wine's d3d9.h lists them the same way).
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "wingui.h"
#include "crt32.h"

/* its name in what it prints: d3d9check, or d3d9check32 built for 32-bit Windows */
#ifdef _WIN64
#define NAME "d3d9check"
#else
#define NAME "d3d9check32"
#endif

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);
IMP unsigned _controlfp(unsigned v, unsigned mask);

/* ---- the little of d3d9.h used here ---- */

typedef long HRESULT;
typedef struct {
    UINT BackBufferWidth, BackBufferHeight, BackBufferFormat, BackBufferCount, MultiSampleType;
    DWORD MultiSampleQuality;
    UINT SwapEffect;
    HWND hDeviceWindow;
    BOOL Windowed, EnableAutoDepthStencil;
    UINT AutoDepthStencilFormat;
    DWORD Flags;
    UINT FullScreen_RefreshRateInHz, PresentationInterval;
} D3DPRESENT_PARAMETERS;
typedef struct { DWORD X, Y, Width, Height; float MinZ, MaxZ; } D3DVIEWPORT9;
typedef struct { INT Pitch; void *pBits; } D3DLOCKED_RECT;

enum {
    D3D_SDK_VERSION = 32, D3DADAPTER_DEFAULT = 0, D3DDEVTYPE_HAL = 1,
    D3DCREATE_HARDWARE_VERTEXPROCESSING = 0x40,
    D3DFMT_A8R8G8B8 = 21, D3DFMT_X8R8G8B8 = 22, D3DSWAPEFFECT_DISCARD = 1, D3DPRESENT_INTERVAL_IMMEDIATE = (int)0x80000000,
    D3DPOOL_MANAGED = 1, D3DPOOL_SYSTEMMEM = 2, D3DBACKBUFFER_TYPE_MONO = 0,
    D3DCLEAR_TARGET = 1, D3DPT_TRIANGLELIST = 4, D3DPT_TRIANGLESTRIP = 5,
    D3DFVF_XYZRHW = 0x4, D3DFVF_DIFFUSE = 0x40, D3DFVF_TEX1 = 0x100,
    D3DRS_CULLMODE = 22, D3DRS_LIGHTING = 137, D3DRS_ZENABLE = 7, D3DCULL_NONE = 1,
    D3DTSS_COLOROP = 1, D3DTSS_COLORARG1 = 2, D3DTSS_ALPHAOP = 4, D3DTSS_ALPHAARG1 = 5,
    D3DTOP_DISABLE = 1, D3DTOP_SELECTARG1 = 2, D3DTA_DIFFUSE = 0, D3DTA_TEXTURE = 2,
    D3DSAMP_ADDRESSU = 1, D3DSAMP_ADDRESSV = 2, D3DSAMP_MAGFILTER = 5, D3DSAMP_MINFILTER = 6, D3DSAMP_MIPFILTER = 7,
    D3DTADDRESS_CLAMP = 3, D3DTEXF_NONE = 0, D3DTEXF_POINT = 1,
};

IMP void *WINAPI Direct3DCreate9(UINT sdk);

/* Method i of a COM object: its table of functions comes first in it. */
#define METHOD(obj, i, type) ((type)((*(void ***)(obj))[i]))
typedef ULONG(WINAPI *release_fn)(void *);
static void release(void *o)
{
    if (o) METHOD(o, 2, release_fn)(o);
}

/* IDirect3D9 */
#define D3D_GetAdapterCount 4
#define D3D_CreateDevice 16
/* IDirect3DDevice9 */
#define DEV_Present 17
#define DEV_GetBackBuffer 18
#define DEV_CreateTexture 23
#define DEV_CreateRenderTarget 28
#define DEV_GetRenderTargetData 32
#define DEV_CreateOffscreenPlainSurface 36
#define DEV_SetRenderTarget 37
#define DEV_BeginScene 41
#define DEV_EndScene 42
#define DEV_Clear 43
#define DEV_SetViewport 47
#define DEV_SetRenderState 57
#define DEV_SetTexture 65
#define DEV_SetTextureStageState 67
#define DEV_SetSamplerState 69
#define DEV_DrawPrimitiveUP 83
#define DEV_SetFVF 89
/* IDirect3DSurface9 */
#define SURF_LockRect 13
#define SURF_UnlockRect 14
/* IDirect3DTexture9 */
#define TEX_LockRect 19
#define TEX_UnlockRect 20

typedef UINT(WINAPI *count_fn)(void *);
typedef HRESULT(WINAPI *create_device_fn)(void *, UINT, UINT, HWND, DWORD, D3DPRESENT_PARAMETERS *, void **);
typedef HRESULT(WINAPI *present_fn)(void *, const RECT *, const RECT *, HWND, const void *);
typedef HRESULT(WINAPI *get_back_fn)(void *, UINT, UINT, UINT, void **);
typedef HRESULT(WINAPI *create_tex_fn)(void *, UINT, UINT, UINT, DWORD, UINT, UINT, void **, HANDLE *);
typedef HRESULT(WINAPI *create_rt_fn)(void *, UINT, UINT, UINT, UINT, DWORD, BOOL, void **, HANDLE *);
typedef HRESULT(WINAPI *get_rt_data_fn)(void *, void *, void *);
typedef HRESULT(WINAPI *create_plain_fn)(void *, UINT, UINT, UINT, UINT, void **, HANDLE *);
typedef HRESULT(WINAPI *set_rt_fn)(void *, DWORD, void *);
typedef HRESULT(WINAPI *plain_fn)(void *);
typedef HRESULT(WINAPI *clear_fn)(void *, DWORD, const void *, DWORD, DWORD, float, DWORD);
typedef HRESULT(WINAPI *set_vp_fn)(void *, const D3DVIEWPORT9 *);
typedef HRESULT(WINAPI *set_state_fn)(void *, DWORD, DWORD);
typedef HRESULT(WINAPI *set_stage_fn)(void *, DWORD, DWORD, DWORD);
typedef HRESULT(WINAPI *set_tex_fn)(void *, DWORD, void *);
typedef HRESULT(WINAPI *draw_up_fn)(void *, UINT, UINT, const void *, UINT);
typedef HRESULT(WINAPI *set_fvf_fn)(void *, DWORD);
typedef HRESULT(WINAPI *surf_lock_fn)(void *, D3DLOCKED_RECT *, const RECT *, DWORD);
typedef HRESULT(WINAPI *surf_unlock_fn)(void *);
typedef HRESULT(WINAPI *tex_lock_fn)(void *, UINT, D3DLOCKED_RECT *, const RECT *, DWORD);
typedef HRESULT(WINAPI *tex_unlock_fn)(void *, UINT);

/* ---- the program ---- */

#define W 320
#define H 240
#define N 64

static int passed, failed;

static void check(int ok, const char *what)
{
    printf("  %s %s\n", ok ? "통과" : "실패", what);
    if (ok) passed++;
    else failed++;
}

static double seconds(void)
{
    LONGLONG c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c / (double)f;
}

static LRESULT WINAPI proc(HWND wnd, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcW(wnd, m, wp, lp); }

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, 1)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void *d3d, *dev, *tex;

/* transformed vertices: screen position, 1/w, then a colour or a texture position */
struct cvtx {
    float x, y, z, rhw;
    DWORD color;
};
struct tvtx {
    float x, y, z, rhw, u, v;
};

#define CLEAR 0xff101830u

/* clockwise on the screen, the side Direct3D draws by default (culling is off anyway) */
static const float TRI[3][2] = {{0.0f, 0.7f}, {0.7f, -0.6f}, {-0.7f, -0.6f}};
static const DWORD TRI_COL[3] = {0xffff0000u, 0xff0000ffu, 0xff00ff00u};

/* the triangle turned by angle, scaled and moved by dx (in -1..1 of a w x h target) */
static void triangle(struct cvtx *v, float angle, float dx, float scale, UINT w, UINT h)
{
    float c = cosf(angle), s = sinf(angle);
    for (int i = 0; i < 3; i++) {
        float x = (c * TRI[i][0] - s * TRI[i][1]) * scale + dx, y = (s * TRI[i][0] + c * TRI[i][1]) * scale;
        v[i] = (struct cvtx){(x + 1) * 0.5f * (float)w, (1 - y) * 0.5f * (float)h, 0.5f, 1, TRI_COL[i]};
    }
}

/* the quad from (x0, y0) to (x1, y1) in pixels, the texture's top row at the top */
static void quad(struct tvtx *v, float x0, float y0, float x1, float y1)
{
    v[0] = (struct tvtx){x0, y0, 0.5f, 1, 0, 0};
    v[1] = (struct tvtx){x1, y0, 0.5f, 1, 1, 0};
    v[2] = (struct tvtx){x0, y1, 0.5f, 1, 0, 1};
    v[3] = (struct tvtx){x1, y1, 0.5f, 1, 1, 1};
}

static void draw(void *rt, UINT w, UINT h, const struct cvtx *tri, const struct tvtx *q)
{
    METHOD(dev, DEV_SetRenderTarget, set_rt_fn)(dev, 0, rt);
    D3DVIEWPORT9 vp = {0, 0, w, h, 0, 1};
    METHOD(dev, DEV_SetViewport, set_vp_fn)(dev, &vp);
    METHOD(dev, DEV_Clear, clear_fn)(dev, 0, NULL, D3DCLEAR_TARGET, CLEAR, 1.0f, 0);
    METHOD(dev, DEV_BeginScene, plain_fn)(dev);
    METHOD(dev, DEV_SetTexture, set_tex_fn)(dev, 0, NULL);
    METHOD(dev, DEV_SetTextureStageState, set_stage_fn)(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    METHOD(dev, DEV_SetTextureStageState, set_stage_fn)(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    METHOD(dev, DEV_SetFVF, set_fvf_fn)(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    METHOD(dev, DEV_DrawPrimitiveUP, draw_up_fn)(dev, D3DPT_TRIANGLELIST, 1, tri, sizeof *tri);
    METHOD(dev, DEV_SetTexture, set_tex_fn)(dev, 0, tex);
    METHOD(dev, DEV_SetTextureStageState, set_stage_fn)(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    METHOD(dev, DEV_SetFVF, set_fvf_fn)(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    METHOD(dev, DEV_DrawPrimitiveUP, draw_up_fn)(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof *q);
    METHOD(dev, DEV_EndScene, plain_fn)(dev);
}

static int near(unsigned a, unsigned b, int d)
{
    for (int s = 0; s < 24; s += 8) {
        int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        if (x - y > d || y - x > d) return 0;
    }
    return 1;
}

/* A8R8G8B8 bytes (blue first) as 0xRRGGBB */
static unsigned rgb(const unsigned char *p) { return (unsigned)p[2] << 16 | (unsigned)p[1] << 8 | p[0]; }

/* One drawing into a 64x64 render target, read back: the triangle alone
   (the quad outside), then the quad alone (the triangle outside). */
static void offscreen(void)
{
    void *rt = NULL, *sys = NULL;
    HRESULT hr = METHOD(dev, DEV_CreateRenderTarget, create_rt_fn)(dev, N, N, D3DFMT_A8R8G8B8, 0, 0, FALSE, &rt, NULL);
    if (!hr)
        hr = METHOD(dev, DEV_CreateOffscreenPlainSurface, create_plain_fn)(dev, N, N, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
                                                                           &sys, NULL);
    check(!hr, "렌더 타깃, 읽어 올 시스템 메모리 표면");
    if (hr) return;
    for (int pass = 0; pass < 2; pass++) {
        struct cvtx t[3];
        struct tvtx q[4];
        if (pass == 0) {
            triangle(t, 0, 0, 1, N, N);
            quad(q, 200, 200, 210, 210);
        } else {
            triangle(t, 0, 5, 1, N, N);
            quad(q, 16, 16, 48, 48);
        }
        draw(rt, N, N, t, q);
        hr = METHOD(dev, DEV_GetRenderTargetData, get_rt_data_fn)(dev, rt, sys);
        D3DLOCKED_RECT lr = {0, NULL};
        if (!hr) hr = METHOD(sys, SURF_LockRect, surf_lock_fn)(sys, &lr, NULL, 0);
        check(!hr && lr.pBits, pass ? "사각형: 그리고 GetRenderTargetData, LockRect로 읽기"
                                    : "삼각형: DrawPrimitiveUP, GetRenderTargetData, LockRect로 읽기");
        if (hr) break;
        const unsigned char *px = lr.pBits;
#define AT(x, y) rgb(px + (size_t)(y) * (size_t)lr.Pitch + (size_t)(x) * 4)
        unsigned corner = AT(2, 2);
        check(near(corner, CLEAR & 0xffffff, 2), pass ? "사각형 밖은 지운 색" : "삼각형 밖은 지운 색");
        if (pass == 0) {
            unsigned top = AT(32, 16), left = AT(14, 48), right = AT(50, 48), mid = AT(32, 34);
            printf("    모서리 %06X, 가운데 %06X, 위 %06X, 왼쪽 아래 %06X, 오른쪽 아래 %06X\n", corner, mid, top, left,
                   right);
            check((top >> 16) > 180 && (top >> 8 & 255) < 70 && (top & 255) < 70, "위 꼭짓점 가까이 빨강");
            check((left >> 8 & 255) > 180 && (left >> 16) < 70 && (left & 255) < 70, "왼쪽 아래 꼭짓점 가까이 초록");
            check((right & 255) > 180 && (right >> 16) < 70 && (right >> 8 & 255) < 70, "오른쪽 아래 꼭짓점 가까이 파랑");
            check((mid >> 16) > 40 && (mid >> 8 & 255) > 40 && (mid & 255) > 40, "가운데는 세 색이 섞임");
        } else {
            unsigned tl = AT(24, 24), tr = AT(40, 24), bl = AT(24, 40), br = AT(40, 40);
            printf("    왼쪽 위 %06X, 오른쪽 위 %06X, 왼쪽 아래 %06X, 오른쪽 아래 %06X\n", tl, tr, bl, br);
            check(near(tl, 0xff0000, 2) && near(tr, 0x00ff00, 2) && near(bl, 0x0000ff, 2) && near(br, 0xffffff, 2),
                  "텍스처의 네 칸이 제자리에 (점 샘플링)");
        }
#undef AT
        METHOD(sys, SURF_UnlockRect, surf_unlock_fn)(sys);
    }
    release(sys), release(rt);
}

static int run(int frames, int hold)
{
    printf(NAME ": Direct3D 9 (d3d9.dll) on Ditto's Vulkan\n");
    RECT rc = {0, 0, W, H};
    AdjustWindowRect(&rc, 0x00CF0000, FALSE);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"d3d9check";
    RegisterClassExW(&wc);
    HWND win = CreateWindowExW(0, L"d3d9check", L"d3d9check", 0x00CF0000 | 0x10000000, 80, 80, rc.right - rc.left,
                               rc.bottom - rc.top, NULL, NULL, GetModuleHandleW(NULL), NULL);
    check(win != NULL, "창 만들기");
    pump();

    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    check(d3d != NULL, "Direct3DCreate9");
    if (!d3d) {
        printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
        return failed;
    }
    check(METHOD(d3d, D3D_GetAdapterCount, count_fn)(d3d) >= 1, "어댑터가 하나 넘게");
    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof pp);
    pp.BackBufferWidth = W;
    pp.BackBufferHeight = H;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = win;
    pp.Windowed = TRUE;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    HRESULT hr = METHOD(d3d, D3D_CreateDevice, create_device_fn)(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, win,
                                                                 D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    printf("    CreateDevice: %08lX\n", (unsigned long)hr);
    check(!hr && dev, "CreateDevice (HAL, 창 모드)");
    if (hr) {
        printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
        return failed;
    }
#ifndef _WIN64
    {
        /* Direct3D 9 lowered the x87's precision (no D3DCREATE_FPU_PRESERVE) */
        char buf[32];
        unsigned cw = _controlfp(0, 0);
        snprintf(buf, sizeof buf, "%.17g", 0.1);
        printf("    x87: %s 정밀도\n", (cw & 0x30000) == 0x20000 ? "24비트" : (cw & 0x30000) == 0x10000 ? "53비트" : "64비트");
        check((cw & 0x30000) == 0x20000 && !strcmp(buf, "0.10000000000000001"),
              "x87이 24비트 정밀도로 (D3DCREATE_FPU_PRESERVE 없이), C 런타임의 printf는 그대로 정확");
    }
#endif
    METHOD(dev, DEV_SetRenderState, set_state_fn)(dev, D3DRS_LIGHTING, FALSE);
    METHOD(dev, DEV_SetRenderState, set_state_fn)(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    METHOD(dev, DEV_SetRenderState, set_state_fn)(dev, D3DRS_ZENABLE, FALSE);
    METHOD(dev, DEV_SetTextureStageState, set_stage_fn)(dev, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    METHOD(dev, DEV_SetTextureStageState, set_stage_fn)(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    METHOD(dev, DEV_SetSamplerState, set_stage_fn)(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    METHOD(dev, DEV_SetSamplerState, set_stage_fn)(dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    METHOD(dev, DEV_SetSamplerState, set_stage_fn)(dev, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    METHOD(dev, DEV_SetSamplerState, set_stage_fn)(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    METHOD(dev, DEV_SetSamplerState, set_stage_fn)(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);

    hr = METHOD(dev, DEV_CreateTexture, create_tex_fn)(dev, 2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, NULL);
    D3DLOCKED_RECT lr = {0, NULL};
    if (!hr) hr = METHOD(tex, TEX_LockRect, tex_lock_fn)(tex, 0, &lr, NULL, 0);
    if (!hr) {
        static const DWORD texels[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
        for (int y = 0; y < 2; y++) memcpy((char *)lr.pBits + y * lr.Pitch, texels + 2 * y, 8);
        hr = METHOD(tex, TEX_UnlockRect, tex_unlock_fn)(tex, 0);
    }
    check(!hr, "텍스처 (2x2, MANAGED, LockRect로 쓰기)");
    if (hr) {
        printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
        return failed;
    }

    offscreen();

    void *back = NULL;
    hr = METHOD(dev, DEV_GetBackBuffer, get_back_fn)(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    check(!hr && back, "뒤 버퍼 (GetBackBuffer)");
    if (hr) return failed;
    int bad = 0, shown = 0;
    double t0 = seconds();
    for (int f = 0; f < frames; f++) {
        struct cvtx t[3];
        struct tvtx q[4];
        triangle(t, (float)f * 0.05f, 0.25f, 0.9f, W, H);
        quad(q, W * 0.025f, H * 0.35f, W * 0.275f, H * 0.65f);
        draw(back, W, H, t, q);
        hr = METHOD(dev, DEV_Present, present_fn)(dev, NULL, NULL, NULL, NULL);
        if (hr) bad++;
        else shown++;
        pump();
    }
    double t = seconds() - t0;
    check(!bad && shown == frames, "Present: 모든 장이 창에");
    printf(NAME ": %d장, %.2f초, 초당 %.1f장 (%dx%d)\n", shown, t, t > 0 ? shown / t : 0.0, W, H);
    fflush(stdout);
    for (int i = 0; i < hold * 10; i++) {
        pump();
        Sleep(100);
    }
    release(back), release(tex), release(dev), release(d3d);
    DestroyWindow(win);
    check(1, "모두 치우기");
    printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
    fflush(stdout);
    return failed;
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    int frames = 120, hold = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--hold") && i + 1 < argc) hold = atoi(argv[++i]);
        else frames = atoi(argv[i]);
    }
    if (frames < 1) frames = 1;
    exit(run(frames, hold));
}
