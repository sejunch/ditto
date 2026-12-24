/*
 * d3dcheck.exe: a Windows program that draws with Direct3D 11, as a game
 * does, for DXVK's d3d11.dll and dxgi.dll on winrun's vulkan-1.dll
 * (user/w64/vulkan.c).  It makes a device and a swap chain on a window
 * (D3D11CreateDeviceAndSwapChain), vertex and pixel shaders (Direct3D's
 * own shader bytecode, DXBC, written out below: there is no HLSL compiler
 * on the build machine), an input layout and a vertex buffer, then
 *
 *   - draws a triangle with a colour at each corner into a 64x64 texture
 *     and reads it back through a staging texture: the clear colour
 *     outside, the corners' colours near them, a mix in the middle;
 *   - draws a quad with a 2x2 texture (red, green / blue, white) sampled
 *     with a point sampler, read back the same way;
 *   - presents FRAMES frames to the window (the triangle turning, the
 *     quad beside it, vertices written through Map with WRITE_DISCARD),
 *     timed.
 *
 *   d3dcheck.exe [FRAMES] [--hold SECONDS]
 *
 * The program's folder holds d3d11.dll and dxgi.dll (DXVK's, for x64; built
 * for 32-bit Windows it is d3dcheck32.exe, with DXVK's x32 DLLs, through
 * pe32.c's call layer); winrun loads them as it loads any DLL of a
 * program's.  It prints a line per check ("통과" or "실패") and exits with
 * the number of failures.
 * The interfaces are called through their tables of functions, in the
 * order of Microsoft's d3d11.h and dxgi.h (Wine's d3d11.idl and dxgi.idl
 * list them the same way).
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

/* its name in what it prints: d3dcheck, or d3dcheck32 built for 32-bit Windows */
#ifdef _WIN64
#define NAME "d3dcheck"
#else
#define NAME "d3dcheck32"
#endif

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

/* ---- the little of d3d11.h and dxgi.h used here ---- */

typedef long HRESULT;
typedef struct { unsigned long d1; unsigned short d2, d3; unsigned char d4[8]; } GUID;

typedef struct { UINT Numerator, Denominator; } DXGI_RATIONAL;
typedef struct {
    UINT Width, Height;
    DXGI_RATIONAL RefreshRate;
    UINT Format, ScanlineOrdering, Scaling;
} DXGI_MODE_DESC;
typedef struct { UINT Count, Quality; } DXGI_SAMPLE_DESC;
typedef struct {
    DXGI_MODE_DESC BufferDesc;
    DXGI_SAMPLE_DESC SampleDesc;
    UINT BufferUsage, BufferCount;
    HWND OutputWindow;
    BOOL Windowed;
    UINT SwapEffect, Flags;
} DXGI_SWAP_CHAIN_DESC;
typedef struct { UINT ByteWidth, Usage, BindFlags, CPUAccessFlags, MiscFlags, StructureByteStride; } D3D11_BUFFER_DESC;
typedef struct { const void *pSysMem; UINT SysMemPitch, SysMemSlicePitch; } D3D11_SUBRESOURCE_DATA;
typedef struct {
    const char *SemanticName;
    UINT SemanticIndex, Format, InputSlot, AlignedByteOffset, InputSlotClass, InstanceDataStepRate;
} D3D11_INPUT_ELEMENT_DESC;
typedef struct {
    UINT Width, Height, MipLevels, ArraySize, Format;
    DXGI_SAMPLE_DESC SampleDesc;
    UINT Usage, BindFlags, CPUAccessFlags, MiscFlags;
} D3D11_TEXTURE2D_DESC;
typedef struct { float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth; } D3D11_VIEWPORT;
typedef struct {
    UINT Filter, AddressU, AddressV, AddressW;
    float MipLODBias;
    UINT MaxAnisotropy, ComparisonFunc;
    float BorderColor[4], MinLOD, MaxLOD;
} D3D11_SAMPLER_DESC;
typedef struct { void *pData; UINT RowPitch, DepthPitch; } D3D11_MAPPED_SUBRESOURCE;

enum {
    DXGI_FORMAT_R32G32B32A32_FLOAT = 2, DXGI_FORMAT_R8G8B8A8_UNORM = 28, DXGI_FORMAT_B8G8R8A8_UNORM = 87,
    D3D11_USAGE_DEFAULT = 0, D3D11_USAGE_IMMUTABLE = 1, D3D11_USAGE_DYNAMIC = 2, D3D11_USAGE_STAGING = 3,
    D3D11_BIND_VERTEX_BUFFER = 0x1, D3D11_BIND_SHADER_RESOURCE = 0x8, D3D11_BIND_RENDER_TARGET = 0x20,
    D3D11_CPU_ACCESS_WRITE = 0x10000, D3D11_CPU_ACCESS_READ = 0x20000,
    D3D11_MAP_READ = 1, D3D11_MAP_WRITE_DISCARD = 4,
    D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST = 4, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP = 5,
    D3D11_FILTER_MIN_MAG_MIP_POINT = 0, D3D11_TEXTURE_ADDRESS_CLAMP = 3, D3D11_COMPARISON_NEVER = 1,
    D3D_DRIVER_TYPE_HARDWARE = 1, D3D_FEATURE_LEVEL_10_0 = 0xa000, D3D_FEATURE_LEVEL_11_0 = 0xb000,
    D3D11_SDK_VERSION = 7, DXGI_USAGE_RENDER_TARGET_OUTPUT = 0x20, DXGI_SWAP_EFFECT_DISCARD = 0,
};

static const GUID IID_ID3D11Texture2D = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};

IMP HRESULT WINAPI D3D11CreateDeviceAndSwapChain(void *adapter, UINT driver, HANDLE swrast, UINT flags, const UINT *levels,
                                          UINT nlevels, UINT sdk, const DXGI_SWAP_CHAIN_DESC *desc, void **swap,
                                          void **dev, UINT *got, void **ctx);

/* Method i of a COM object: its table of functions comes first in it. */
#define METHOD(obj, i, type) ((type)((*(void ***)(obj))[i]))
typedef ULONG(WINAPI *release_fn)(void *);
static void release(void *o)
{
    if (o) METHOD(o, 2, release_fn)(o);
}

/* ID3D11Device */
#define DEV_CreateBuffer 3
#define DEV_CreateTexture2D 5
#define DEV_CreateShaderResourceView 7
#define DEV_CreateRenderTargetView 9
#define DEV_CreateInputLayout 11
#define DEV_CreateVertexShader 12
#define DEV_CreatePixelShader 15
#define DEV_CreateSamplerState 23
#define DEV_GetFeatureLevel 37
/* ID3D11DeviceContext */
#define CTX_PSSetShaderResources 8
#define CTX_PSSetShader 9
#define CTX_PSSetSamplers 10
#define CTX_VSSetShader 11
#define CTX_Draw 13
#define CTX_Map 14
#define CTX_Unmap 15
#define CTX_IASetInputLayout 17
#define CTX_IASetVertexBuffers 18
#define CTX_IASetPrimitiveTopology 24
#define CTX_OMSetRenderTargets 33
#define CTX_RSSetViewports 44
#define CTX_CopyResource 47
#define CTX_ClearRenderTargetView 50
#define CTX_ClearState 110
#define CTX_Flush 111
/* IDXGISwapChain */
#define SWAP_Present 8
#define SWAP_GetBuffer 9

typedef HRESULT(WINAPI *create_buffer_fn)(void *, const D3D11_BUFFER_DESC *, const D3D11_SUBRESOURCE_DATA *, void **);
typedef HRESULT(WINAPI *create_tex2d_fn)(void *, const D3D11_TEXTURE2D_DESC *, const D3D11_SUBRESOURCE_DATA *, void **);
typedef HRESULT(WINAPI *create_view_fn)(void *, void *, const void *, void **);
typedef HRESULT(WINAPI *create_layout_fn)(void *, const D3D11_INPUT_ELEMENT_DESC *, UINT, const void *, size_t, void **);
typedef HRESULT(WINAPI *create_shader_fn)(void *, const void *, size_t, void *, void **);
typedef HRESULT(WINAPI *create_sampler_fn)(void *, const D3D11_SAMPLER_DESC *, void **);
typedef UINT(WINAPI *level_fn)(void *);
typedef void(WINAPI *set_views_fn)(void *, UINT, UINT, void *const *);
typedef void(WINAPI *set_shader_fn)(void *, void *, void *const *, UINT);
typedef void(WINAPI *draw_fn)(void *, UINT, UINT);
typedef HRESULT(WINAPI *map_fn)(void *, void *, UINT, UINT, UINT, D3D11_MAPPED_SUBRESOURCE *);
typedef void(WINAPI *unmap_fn)(void *, void *, UINT);
typedef void(WINAPI *set_one_fn)(void *, void *);
typedef void(WINAPI *set_vbs_fn)(void *, UINT, UINT, void *const *, const UINT *, const UINT *);
typedef void(WINAPI *set_topo_fn)(void *, UINT);
typedef void(WINAPI *set_rts_fn)(void *, UINT, void *const *, void *);
typedef void(WINAPI *set_vps_fn)(void *, UINT, const D3D11_VIEWPORT *);
typedef void(WINAPI *copy_fn)(void *, void *, void *);
typedef void(WINAPI *clear_rt_fn)(void *, void *, const float *);
typedef void(WINAPI *plain_fn)(void *);
typedef HRESULT(WINAPI *present_fn)(void *, UINT, UINT);
typedef HRESULT(WINAPI *get_buffer_fn)(void *, UINT, const GUID *, void **);

/* ---- the shaders, in DXBC ---- */

/* A signature (ISGN, OSGN): its elements, each a name, a register and the
   components it has (mask) and uses (rw: read for inputs, not written for
   outputs). */
struct sig {
    const char *name;
    unsigned sysval, reg, mask, rw;
};

/* A DXBC container of the two signatures and the program (SHDR). */
static size_t dxbc(unsigned *out, const struct sig *in, int nin, const struct sig *outs, int nout, const unsigned *code,
                   int ncode)
{
    unsigned char *b = (unsigned char *)out;
    size_t at = 32 + 3 * 4;
    unsigned offs[3];
    const struct sig *sigs[2] = {in, outs};
    int ns[2] = {nin, nout};
    for (int s = 0; s < 2; s++) {
        offs[s] = (unsigned)at;
        memcpy(b + at, s ? "OSGN" : "ISGN", 4);
        size_t data = at + 8, p = data + 8 + (size_t)ns[s] * 24;
        unsigned *h = (unsigned *)(b + data);
        h[0] = (unsigned)ns[s];
        h[1] = 8;
        for (int i = 0; i < ns[s]; i++) {
            unsigned *e = h + 2 + i * 6;
            e[0] = (unsigned)(p - data);
            e[1] = 0;                           /* semantic index */
            e[2] = sigs[s][i].sysval;
            e[3] = 3;                           /* float */
            e[4] = sigs[s][i].reg;
            e[5] = sigs[s][i].mask | sigs[s][i].rw << 8;
            size_t n = strlen(sigs[s][i].name) + 1;
            memcpy(b + p, sigs[s][i].name, n);
            p += n;
        }
        while (p & 3) b[p++] = 0;
        *(unsigned *)(b + at + 4) = (unsigned)(p - data);
        at = p;
    }
    offs[2] = (unsigned)at;
    memcpy(b + at, "SHDR", 4);
    *(unsigned *)(b + at + 4) = (unsigned)ncode * 4;
    memcpy(b + at + 8, code, (size_t)ncode * 4);
    ((unsigned *)(b + at + 8))[1] = (unsigned)ncode;      /* the length token */
    at += 8 + (size_t)ncode * 4;
    memcpy(b, "DXBC", 4);
    memset(b + 4, 0, 16);                       /* checksum: not checked by DXVK */
    out[5] = 1;
    out[6] = (unsigned)at;
    out[7] = 3;
    memcpy(out + 8, offs, sizeof offs);
    return at;
}

/* Operand tokens: o# and v# with all four components, t0 and s0. */
#define O_XYZW 0x001020f2u              /* output, mask xyzw */
#define V_XYZW 0x00101e46u              /* input, swizzle xyzw */
#define V_XYXX 0x00101046u              /* input, swizzle xyxx */
#define DCL_V_XYZW 0x001010f2u          /* input, mask xyzw */
#define T_XYZW 0x00107e46u              /* resource, swizzle xyzw */
#define S_REG 0x00106000u               /* sampler */

/* vs_4_0: o0 (SV_Position) = v0, o1 = v1 */
static const unsigned VS[] = {
    0x00010040, 0,
    0x0300005f, DCL_V_XYZW, 0,          /* dcl_input v0.xyzw */
    0x0300005f, DCL_V_XYZW, 1,          /* dcl_input v1.xyzw */
    0x04000067, O_XYZW, 0, 1,           /* dcl_output_siv o0.xyzw, position */
    0x03000065, O_XYZW, 1,              /* dcl_output o1.xyzw */
    0x05000036, O_XYZW, 0, V_XYZW, 0,   /* mov o0, v0 */
    0x05000036, O_XYZW, 1, V_XYZW, 1,   /* mov o1, v1 */
    0x0100003e,                         /* ret */
};
/* ps_4_0: o0 = v1, the colour */
static const unsigned PS_COLOR[] = {
    0x00000040, 0,
    0x03001062, DCL_V_XYZW, 1,          /* dcl_input_ps linear v1.xyzw */
    0x03000065, O_XYZW, 0,              /* dcl_output o0.xyzw */
    0x05000036, O_XYZW, 0, V_XYZW, 1,   /* mov o0, v1 */
    0x0100003e,
};
/* ps_4_0: o0 = t0.Sample(s0, v1.xy) */
static const unsigned PS_TEX[] = {
    0x00000040, 0,
    0x0300005a, S_REG, 0,               /* dcl_sampler s0, mode_default */
    0x04001858, 0x00107000, 0, 0x5555,  /* dcl_resource_texture2d (float x4) t0 */
    0x03001062, 0x00101032, 1,          /* dcl_input_ps linear v1.xy */
    0x03000065, O_XYZW, 0,              /* dcl_output o0.xyzw */
    0x09000045, O_XYZW, 0, V_XYXX, 1, T_XYZW, 0, S_REG, 0, /* sample o0, v1.xyxx, t0, s0 */
    0x0100003e,
};

static const struct sig VS_IN[] = {{"POSITION", 0, 0, 0xf, 0xf}, {"COLOR", 0, 1, 0xf, 0xf}};
static const struct sig VS_OUT[] = {{"SV_Position", 1, 0, 0xf, 0}, {"COLOR", 0, 1, 0xf, 0}};
static const struct sig PS_IN[] = {{"SV_Position", 1, 0, 0xf, 0}, {"COLOR", 0, 1, 0xf, 0xf}};
static const struct sig PS_IN_TEX[] = {{"SV_Position", 1, 0, 0xf, 0}, {"COLOR", 0, 1, 0xf, 0x3}};
static const struct sig PS_OUT[] = {{"SV_Target", 0, 0, 0xf, 0}};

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

static void *dev, *ctx, *swap;
static void *vs, *ps_color, *ps_tex, *layout, *vbuf, *sampler, *tex, *srv;

/* a vertex: position (x, y, 0, 1) and a colour, or a texture position in its first two */
struct vtx {
    float pos[4], col[4];
};

#define NV 7                            /* the triangle (3), the quad (4, a strip) */

/* clockwise, the side Direct3D draws by default */
static const float TRI[3][2] = {{0.0f, 0.7f}, {0.7f, -0.6f}, {-0.7f, -0.6f}};
static const float TRI_COL[3][4] = {{1, 0, 0, 1}, {0, 0, 1, 1}, {0, 1, 0, 1}};

/* The vertices, the triangle turned by angle and moved by dx; the quad
   from (qx0, qy0) to (qx1, qy1) with its texture positions. */
static void vertices(struct vtx *v, float angle, float dx, float scale, float qx0, float qy0, float qx1, float qy1)
{
    float c = cosf(angle), s = sinf(angle);
    for (int i = 0; i < 3; i++) {
        float x = TRI[i][0], y = TRI[i][1];
        v[i] = (struct vtx){{(c * x - s * y) * scale + dx, (s * x + c * y) * scale, 0, 1},
                            {TRI_COL[i][0], TRI_COL[i][1], TRI_COL[i][2], TRI_COL[i][3]}};
    }
    v[3] = (struct vtx){{qx0, qy1, 0, 1}, {0, 0, 0, 0}};
    v[4] = (struct vtx){{qx1, qy1, 0, 1}, {1, 0, 0, 0}};
    v[5] = (struct vtx){{qx0, qy0, 0, 1}, {0, 1, 0, 0}};
    v[6] = (struct vtx){{qx1, qy0, 0, 1}, {1, 1, 0, 0}};
}

static int write_vertices(const struct vtx *v)
{
    D3D11_MAPPED_SUBRESOURCE m;
    if (METHOD(ctx, CTX_Map, map_fn)(ctx, vbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)) return 0;
    memcpy(m.pData, v, NV * sizeof *v);
    METHOD(ctx, CTX_Unmap, unmap_fn)(ctx, vbuf, 0);
    return 1;
}

static const float CLEAR[4] = {0x10 / 255.0f, 0x18 / 255.0f, 0x30 / 255.0f, 1};

/* the triangle with its colours, then the quad with the texture */
static void draw(void *rtv, UINT w, UINT h)
{
    METHOD(ctx, CTX_OMSetRenderTargets, set_rts_fn)(ctx, 1, &rtv, NULL);
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    METHOD(ctx, CTX_RSSetViewports, set_vps_fn)(ctx, 1, &vp);
    METHOD(ctx, CTX_ClearRenderTargetView, clear_rt_fn)(ctx, rtv, CLEAR);
    UINT stride = sizeof(struct vtx), off = 0;
    METHOD(ctx, CTX_IASetInputLayout, set_one_fn)(ctx, layout);
    METHOD(ctx, CTX_IASetVertexBuffers, set_vbs_fn)(ctx, 0, 1, &vbuf, &stride, &off);
    METHOD(ctx, CTX_VSSetShader, set_shader_fn)(ctx, vs, NULL, 0);
    METHOD(ctx, CTX_IASetPrimitiveTopology, set_topo_fn)(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    METHOD(ctx, CTX_PSSetShader, set_shader_fn)(ctx, ps_color, NULL, 0);
    METHOD(ctx, CTX_Draw, draw_fn)(ctx, 3, 0);
    METHOD(ctx, CTX_IASetPrimitiveTopology, set_topo_fn)(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    METHOD(ctx, CTX_PSSetShader, set_shader_fn)(ctx, ps_tex, NULL, 0);
    METHOD(ctx, CTX_PSSetShaderResources, set_views_fn)(ctx, 0, 1, &srv);
    METHOD(ctx, CTX_PSSetSamplers, set_views_fn)(ctx, 0, 1, &sampler);
    METHOD(ctx, CTX_Draw, draw_fn)(ctx, 4, 3);
}

static int near(unsigned a, unsigned b, int d)
{
    for (int s = 0; s < 24; s += 8) {
        int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        if (x - y > d || y - x > d) return 0;
    }
    return 1;
}

/* RGBA bytes as 0xRRGGBB */
static unsigned rgb(const unsigned char *p) { return (unsigned)p[0] << 16 | (unsigned)p[1] << 8 | p[2]; }

/* One drawing into a 64x64 texture, read back: the triangle alone (the
   quad outside), then the quad alone (the triangle outside). */
static void offscreen(void)
{
    D3D11_TEXTURE2D_DESC td = {N, N, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET, 0, 0};
    void *img = NULL, *rtv = NULL, *stage = NULL;
    HRESULT hr = METHOD(dev, DEV_CreateTexture2D, create_tex2d_fn)(dev, &td, NULL, &img);
    if (!hr) hr = METHOD(dev, DEV_CreateRenderTargetView, create_view_fn)(dev, img, NULL, &rtv);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!hr) hr = METHOD(dev, DEV_CreateTexture2D, create_tex2d_fn)(dev, &td, NULL, &stage);
    check(!hr, "그릴 텍스처, 렌더 타깃 뷰, 읽어 올 스테이징 텍스처");
    if (hr) return;
    for (int pass = 0; pass < 2; pass++) {
        struct vtx v[NV];
        if (pass == 0) vertices(v, 0, 0, 1, 2, 2, 3, 3);
        else vertices(v, 0, 5, 1, -0.5f, -0.5f, 0.5f, 0.5f);
        write_vertices(v);
        draw(rtv, N, N);
        METHOD(ctx, CTX_CopyResource, copy_fn)(ctx, stage, img);
        D3D11_MAPPED_SUBRESOURCE m;
        hr = METHOD(ctx, CTX_Map, map_fn)(ctx, stage, 0, D3D11_MAP_READ, 0, &m);
        check(!hr && m.pData, pass ? "사각형: 그리고 Map으로 읽기" : "삼각형: Draw, CopyResource, Map으로 읽기");
        if (hr) break;
        const unsigned char *px = m.pData;
#define AT(x, y) rgb(px + (size_t)(y) * m.RowPitch + (size_t)(x) * 4)
        unsigned corner = AT(2, 2);
        check(near(corner, 0x101830, 2), pass ? "사각형 밖은 지운 색" : "삼각형 밖은 지운 색");
        if (pass == 0) {
            /* top at y = 0.7 (row 9.6), bottom at -0.6 (row 51.2) */
            unsigned top = AT(32, 16), left = AT(14, 48), right = AT(50, 48), mid = AT(32, 34);
            printf("    모서리 %06X, 가운데 %06X, 위 %06X, 왼쪽 아래 %06X, 오른쪽 아래 %06X\n", corner, mid, top, left,
                   right);
            check((top >> 16) > 180 && (top >> 8 & 255) < 70 && (top & 255) < 70, "위 꼭짓점 가까이 빨강");
            check((left >> 8 & 255) > 180 && (left >> 16) < 70 && (left & 255) < 70, "왼쪽 아래 꼭짓점 가까이 초록");
            check((right & 255) > 180 && (right >> 16) < 70 && (right >> 8 & 255) < 70, "오른쪽 아래 꼭짓점 가까이 파랑");
            check((mid >> 16) > 40 && (mid >> 8 & 255) > 40 && (mid & 255) > 40, "가운데는 세 색이 섞임");
        } else {
            /* the quad covers 16..48 each way; texture row 0 is at the top */
            unsigned tl = AT(24, 24), tr = AT(40, 24), bl = AT(24, 40), br = AT(40, 40);
            printf("    왼쪽 위 %06X, 오른쪽 위 %06X, 왼쪽 아래 %06X, 오른쪽 아래 %06X\n", tl, tr, bl, br);
            check(near(tl, 0xff0000, 2) && near(tr, 0x00ff00, 2) && near(bl, 0x0000ff, 2) && near(br, 0xffffff, 2),
                  "텍스처의 네 칸이 제자리에 (점 샘플링)");
        }
#undef AT
        METHOD(ctx, CTX_Unmap, unmap_fn)(ctx, stage, 0);
    }
    release(stage), release(rtv), release(img);
}

static int run(int frames, int hold)
{
    printf(NAME ": Direct3D 11 (d3d11.dll, dxgi.dll) on Ditto's Vulkan\n");
    RECT rc = {0, 0, W, H};
    AdjustWindowRect(&rc, 0x00CF0000, FALSE);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"d3dcheck";
    RegisterClassExW(&wc);
    HWND win = CreateWindowExW(0, L"d3dcheck", L"d3dcheck", 0x00CF0000 | 0x10000000, 80, 80, rc.right - rc.left,
                               rc.bottom - rc.top, NULL, NULL, GetModuleHandleW(NULL), NULL);
    check(win != NULL, "창 만들기");
    pump();

    DXGI_SWAP_CHAIN_DESC sd;
    memset(&sd, 0, sizeof sd);
    sd.BufferDesc = (DXGI_MODE_DESC){W, H, {60, 1}, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 0};
    sd.SampleDesc = (DXGI_SAMPLE_DESC){1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = win;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const UINT levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    UINT level = 0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 2, D3D11_SDK_VERSION,
                                               &sd, &swap, &dev, &level, &ctx);
    printf("    D3D11CreateDeviceAndSwapChain: %08lX, 기능 수준 %X\n", (unsigned long)hr, level);
    check(!hr && dev && ctx && swap, "D3D11CreateDeviceAndSwapChain");
    if (hr) {
        printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
        return failed;
    }
    check(level == D3D_FEATURE_LEVEL_11_0 && METHOD(dev, DEV_GetFeatureLevel, level_fn)(dev) == level, "기능 수준 11_0");

    static unsigned blob[3][256];
    size_t nvs = dxbc(blob[0], VS_IN, 2, VS_OUT, 2, VS, sizeof VS / 4);
    size_t nps = dxbc(blob[1], PS_IN, 2, PS_OUT, 1, PS_COLOR, sizeof PS_COLOR / 4);
    size_t npt = dxbc(blob[2], PS_IN_TEX, 2, PS_OUT, 1, PS_TEX, sizeof PS_TEX / 4);
    hr = METHOD(dev, DEV_CreateVertexShader, create_shader_fn)(dev, blob[0], nvs, NULL, &vs);
    if (!hr) hr = METHOD(dev, DEV_CreatePixelShader, create_shader_fn)(dev, blob[1], nps, NULL, &ps_color);
    if (!hr) hr = METHOD(dev, DEV_CreatePixelShader, create_shader_fn)(dev, blob[2], npt, NULL, &ps_tex);
    check(!hr, "셰이더 (DXBC: 꼭짓점 하나, 픽셀 둘)");
    const D3D11_INPUT_ELEMENT_DESC el[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, 0, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, 0, 0},
    };
    if (!hr) hr = METHOD(dev, DEV_CreateInputLayout, create_layout_fn)(dev, el, 2, blob[0], nvs, &layout);
    check(!hr, "입력 레이아웃");
    D3D11_BUFFER_DESC bd = {NV * sizeof(struct vtx), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER,
                            D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (!hr) hr = METHOD(dev, DEV_CreateBuffer, create_buffer_fn)(dev, &bd, NULL, &vbuf);
    check(!hr, "꼭짓점 버퍼 (DYNAMIC, Map WRITE_DISCARD)");
    static const unsigned char texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    D3D11_TEXTURE2D_DESC td = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE,
                               D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {texels, 8, 16};
    if (!hr) hr = METHOD(dev, DEV_CreateTexture2D, create_tex2d_fn)(dev, &td, &init, &tex);
    if (!hr) hr = METHOD(dev, DEV_CreateShaderResourceView, create_view_fn)(dev, tex, NULL, &srv);
    D3D11_SAMPLER_DESC smp = {D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                              D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, 1000};
    if (!hr) hr = METHOD(dev, DEV_CreateSamplerState, create_sampler_fn)(dev, &smp, &sampler);
    check(!hr, "텍스처 (2x2, IMMUTABLE), 셰이더 리소스 뷰, 샘플러");
    if (hr) {
        printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
        return failed;
    }

    offscreen();

    void *back = NULL, *rtv = NULL;
    hr = METHOD(swap, SWAP_GetBuffer, get_buffer_fn)(swap, 0, &IID_ID3D11Texture2D, &back);
    if (!hr) hr = METHOD(dev, DEV_CreateRenderTargetView, create_view_fn)(dev, back, NULL, &rtv);
    check(!hr, "스왑 체인의 버퍼와 그 렌더 타깃 뷰");
    if (hr) return failed;
    int bad = 0, shown = 0;
    double t0 = seconds();
    for (int f = 0; f < frames; f++) {
        struct vtx v[NV];
        vertices(v, (float)f * 0.05f, 0.25f, 0.9f, -0.95f, -0.3f, -0.45f, 0.3f);
        write_vertices(v);
        draw(rtv, W, H);
        hr = METHOD(swap, SWAP_Present, present_fn)(swap, 0, 0);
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
    METHOD(ctx, CTX_ClearState, plain_fn)(ctx);
    METHOD(ctx, CTX_Flush, plain_fn)(ctx);
    release(rtv), release(back), release(sampler), release(srv), release(tex), release(vbuf), release(layout);
    release(ps_tex), release(ps_color), release(vs), release(swap), release(ctx), release(dev);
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
