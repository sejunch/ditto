/*
 * kbcheck.exe: a Windows program in a window that reads the keyboard and
 * the mouse as games do: DirectInput 8 (the keyboard buffered, the mouse
 * exclusive: the pointer locked, only its movements come), raw input
 * (WM_INPUT), and the pointer kept in a rectangle (ClipCursor), hidden
 * (ShowCursor) and moved (SetCursorPos).  Built for x64 (kbcheck.exe) and
 * 32-bit Windows (kbcheck32.exe).  check-gameio types and moves the mouse
 * through QEMU's monitor when it says "kb: 단계 N":
 *
 *   1. the key A pressed and let go, the mouse moved right and down
 *   2. a click of the left button
 *   3. the mouse moved far right and down (the pointer stays in the rectangle)
 *   4. the mouse moved a little (from where SetCursorPos put it)
 *
 * It prints a line per check ("통과" or "실패") and exits with the
 * number of failures.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "wingui.h"
#include "crt32.h"

#ifdef _WIN64
#define NAME "kbcheck"
#else
#define NAME "kbcheck32"
#endif

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);
IMP BOOL WINAPI RegisterRawInputDevices(const void *devs, UINT n, UINT size);
IMP UINT WINAPI GetRawInputData(HANDLE raw, UINT cmd, void *data, UINT *size, UINT header);
IMP BOOL WINAPI ClipCursor(const RECT *r);
IMP BOOL WINAPI SetForegroundWindow(HWND w);

typedef long HRESULT;
typedef unsigned short USHORT;
typedef struct { DWORD a; WORD b, c; BYTE d[8]; } GUID;
#define M(o, n, type) ((type)((*(void ***)(o))[n]))
typedef HRESULT (WINAPI *m_v)(void *);
typedef HRESULT (WINAPI *m_p)(void *, void *);

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    printf("%s: %s\n", ok ? "통과" : "실패", what);
    fflush(stdout);
}

static double now_ms(void)
{
    LONGLONG c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c * 1000.0 / (double)f;
}

/* ---- raw input ---- */

typedef struct { USHORT page, usage; DWORD flags; HWND target; } RAWINPUTDEVICE;
typedef struct { DWORD type, size; HANDLE dev; WPARAM wparam; } RAWINPUTHEADER;
typedef struct {
    RAWINPUTHEADER h;
    union {
        struct { USHORT flags, pad; USHORT bflags, bdata; ULONG raw; LONG x, y; ULONG extra; } m;
        struct { USHORT make, flags, res, vkey; UINT msg; ULONG extra; } k;
    } u;
} RAWINPUT;
#define WM_INPUT 0x00FF
#define RID_INPUT 0x10000003

static LONG raw_x, raw_y;
static int raw_a_down, raw_a_up, raw_left_down, raw_left_up;

static LRESULT WINAPI proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INPUT) {
        RAWINPUT r;
        UINT size = sizeof r;
        if (GetRawInputData((HANDLE)lp, RID_INPUT, &r, &size, sizeof r.h) != (UINT)-1) {
            if (r.h.type == 0) {
                raw_x += r.u.m.x;
                raw_y += r.u.m.y;
                if (r.u.m.bflags & 1) raw_left_down++;
                if (r.u.m.bflags & 2) raw_left_up++;
            } else if (r.h.type == 1 && r.u.k.make == 0x1e && r.u.k.vkey == 'A') {
                if (r.u.k.flags & 1) raw_a_up++;
                else raw_a_down++;
            }
        }
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static void pump(double ms)
{
    double end = now_ms() + ms;
    do {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, 1)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(5);
    } while (now_ms() < end);
}

static void phase(int n)
{
    printf("    kb: 단계 %d\n", n);
    fflush(stdout);
}

/* ---- DirectInput ---- */

typedef struct { const GUID *pguid; DWORD dwOfs, dwType, dwFlags; } DIOBJECTDATAFORMAT;
typedef struct { DWORD dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs; DIOBJECTDATAFORMAT *rgodf; } DIDATAFORMAT;
typedef struct { DWORD dwSize, dwHeaderSize, dwObj, dwHow; } DIPROPHEADER;
typedef struct { DIPROPHEADER h; DWORD dwData; } DIPROPDWORD;
typedef struct { DWORD dwOfs, dwData, dwTimeStamp, dwSequence; ULONG_PTR uAppData; } DIDEVICEOBJECTDATA;
typedef struct { LONG x, y, z; BYTE buttons[4]; } DIMOUSESTATE;
#define DIG(a, b, c) { a, b, c, { 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } }
static const GUID IID_IDirectInput8W = { 0xbf798031, 0x483a, 0x4da2, { 0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00 } };
static const GUID GUID_SysMouse = DIG(0x6f1d2b60, 0xd5a0, 0x11cf), GUID_SysKeyboard = DIG(0x6f1d2b61, 0xd5a0, 0x11cf),
                  GUID_XAxis = DIG(0xa36d02e0, 0xc9f3, 0x11cf), GUID_YAxis = DIG(0xa36d02e1, 0xc9f3, 0x11cf),
                  GUID_ZAxis = DIG(0xa36d02e2, 0xc9f3, 0x11cf), GUID_Key = DIG(0x55728220, 0xd33c, 0x11cf);
IMP HRESULT WINAPI DirectInput8Create(HANDLE inst, DWORD ver, const GUID *iid, void **out, void *outer);
enum { D_Acquire = 7, D_Unacquire, D_GetDeviceState, D_GetDeviceData, D_SetDataFormat, D_SetEventNotification,
       D_SetCooperativeLevel };
typedef HRESULT (WINAPI *m_createdevice)(void *, const GUID *, void **, void *);
typedef HRESULT (WINAPI *m_prop)(void *, const GUID *, DIPROPHEADER *);
typedef HRESULT (WINAPI *m_state)(void *, DWORD, void *);
typedef HRESULT (WINAPI *m_data)(void *, DWORD, DIDEVICEOBJECTDATA *, DWORD *, DWORD);
typedef HRESULT (WINAPI *m_coop)(void *, HANDLE, DWORD);

static DIOBJECTDATAFORMAT key_objs[256], mouse_objs[7];

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"kbcheck";
    RegisterClassExW(&wc);
    HWND win = CreateWindowExW(0, L"kbcheck", L"kbcheck", 0x00CF0000 | 0x10000000, 0, 0, 600, 440, NULL, NULL,
                               GetModuleHandleW(NULL), NULL);
    check(win != NULL, "a window");
    SetForegroundWindow(win);
    pump(1500);

    RAWINPUTDEVICE rid[2] = { { 1, 2, 0, win }, { 1, 6, 0, win } };
    check(RegisterRawInputDevices(rid, 2, sizeof rid[0]), "RegisterRawInputDevices: the mouse and the keyboard");

    void *di = NULL, *kb = NULL, *ms = NULL;
    check(DirectInput8Create(GetModuleHandleW(NULL), 0x800, &IID_IDirectInput8W, &di, NULL) == 0 && di, "DirectInput8Create");
    if (!di) exit(failures);
    M(di, 3, m_createdevice)(di, &GUID_SysKeyboard, &kb, NULL);
    M(di, 3, m_createdevice)(di, &GUID_SysMouse, &ms, NULL);
    check(kb && ms, "CreateDevice: the keyboard and the mouse");
    if (!kb || !ms) exit(failures);
    for (int i = 0; i < 256; i++) key_objs[i] = (DIOBJECTDATAFORMAT){ &GUID_Key, (DWORD)i, 0x80000000u | 0xC | (DWORD)i << 8, 0 };
    DIDATAFORMAT kf = { sizeof kf, sizeof key_objs[0], 2, 256, 256, key_objs };
    const GUID *axes[3] = { &GUID_XAxis, &GUID_YAxis, &GUID_ZAxis };
    for (int i = 0; i < 3; i++) mouse_objs[i] = (DIOBJECTDATAFORMAT){ axes[i], 4u * (DWORD)i, 0x3 | 0xFFFF00 | (i == 2 ? 0x80000000u : 0), 0 };
    for (int i = 0; i < 4; i++) mouse_objs[3 + i] = (DIOBJECTDATAFORMAT){ NULL, 12u + (DWORD)i, 0xC | 0xFFFF00 | 0x80000000u, 0 };
    DIDATAFORMAT mf = { sizeof mf, sizeof mouse_objs[0], 2, sizeof(DIMOUSESTATE), 7, mouse_objs };
    check(M(kb, D_SetDataFormat, m_p)(kb, &kf) == 0 && M(ms, D_SetDataFormat, m_p)(ms, &mf) == 0,
          "SetDataFormat: keyboard and mouse formats of the program's own");
    DIPROPDWORD b = { { sizeof b, sizeof b.h, 0, 0 }, 64 };
    M(kb, 6, m_prop)(kb, (const GUID *)1, &b.h);
    M(ms, 6, m_prop)(ms, (const GUID *)1, &b.h);
    M(kb, D_SetCooperativeLevel, m_coop)(kb, win, 2 | 4);           /* non-exclusive, foreground */
    M(ms, D_SetCooperativeLevel, m_coop)(ms, win, 1 | 4);           /* exclusive, foreground: locked */
    check(M(kb, D_Acquire, m_v)(kb) == 0 && M(ms, D_Acquire, m_v)(ms) == 0, "Acquire both");
    pump(300);
    POINT before;
    GetCursorPos(&before);
    DIMOUSESTATE st;
    M(ms, D_GetDeviceState, m_state)(ms, sizeof st, &st);          /* from here on */
    raw_x = raw_y = 0;

    /* 1: the key A, the mouse moved */
    phase(1);
    double t0 = now_ms();
    int a_down = 0, a_up = 0;
    LONG dx = 0, dy = 0;
    while (now_ms() - t0 < 6000 && !(a_up && raw_a_up && dx >= 40 && dy >= 30 && raw_x >= 40 && raw_y >= 30)) {
        pump(20);
        DIDEVICEOBJECTDATA d[16];
        DWORD n = 16;
        if (M(kb, D_GetDeviceData, m_data)(kb, sizeof d[0], d, &n, 0) >= 0)
            for (DWORD i = 0; i < n; i++)
                if (d[i].dwOfs == 0x1e) { if (d[i].dwData & 0x80) a_down++; else a_up++; }
        if (M(ms, D_GetDeviceState, m_state)(ms, sizeof st, &st) == 0) dx += st.x, dy += st.y;
    }
    char m[160];
    check(a_down == 1 && a_up == 1, "DirectInput's keyboard: A down and up, buffered");
    check(raw_a_down == 1 && raw_a_up == 1, "WM_INPUT: A down and up (make code 0x1e, VK_A)");
    snprintf(m, sizeof m, "DirectInput's mouse moved %ld, %ld; WM_INPUT's %ld, %ld", (long)dx, (long)dy, (long)raw_x,
             (long)raw_y);
    check(dx >= 40 && dy >= 30 && dx == raw_x && dy == raw_y, m);
    POINT after;
    GetCursorPos(&after);
    snprintf(m, sizeof m, "the exclusive mouse left the pointer where it was (%ld,%ld -> %ld,%ld)", (long)before.x,
             (long)before.y, (long)after.x, (long)after.y);
    check(after.x == before.x && after.y == before.y, m);

    /* 2: a click */
    phase(2);
    t0 = now_ms();
    int down = 0, up = 0;
    while (now_ms() - t0 < 6000 && !(up && raw_left_up)) {
        pump(20);
        DIDEVICEOBJECTDATA d[16];
        DWORD n = 16;
        if (M(ms, D_GetDeviceData, m_data)(ms, sizeof d[0], d, &n, 0) >= 0)
            for (DWORD i = 0; i < n; i++)
                if (d[i].dwOfs == 12) { if (d[i].dwData & 0x80) down++; else up++; }
    }
    check(down == 1 && up == 1, "DirectInput's mouse: button 0 down and up, buffered");
    check(raw_left_down == 1 && raw_left_up == 1, "WM_INPUT: the left button down and up");
    M(ms, D_Unacquire, m_v)(ms);

    /* 3: kept inside a rectangle of the window, hidden */
    RECT cr;
    GetClientRect(win, &cr);
    POINT o = { 0, 0 };
    ClientToScreen(win, &o);
    RECT clip = { o.x + 100, o.y + 100, o.x + 300, o.y + 250 };
    SetCursorPos(o.x + 200, o.y + 175);
    ClipCursor(&clip);
    ShowCursor(FALSE);
    pump(300);
    raw_x = raw_y = 0;
    phase(3);
    t0 = now_ms();
    POINT p = { 0, 0 };
    while (now_ms() - t0 < 6000 && !(raw_x >= 200 && raw_y >= 200)) pump(20);
    pump(600);                                  /* the rest of the movement */
    GetCursorPos(&p);
    snprintf(m, sizeof m, "ClipCursor: the pointer stopped at %ld,%ld, the corner %ld,%ld (raw input %ld, %ld)", (long)p.x,
             (long)p.y, (long)clip.right - 1, (long)clip.bottom - 1, (long)raw_x, (long)raw_y);
    check(p.x == clip.right - 1 && p.y == clip.bottom - 1 && raw_x >= 200, m);
    ClipCursor(NULL);
    ShowCursor(TRUE);

    /* 4: SetCursorPos moves the pointer itself */
    SetCursorPos(o.x + 150, o.y + 120);
    pump(300);
    phase(4);
    t0 = now_ms();
    while (now_ms() - t0 < 6000) {
        pump(20);
        GetCursorPos(&p);
        if (p.x > o.x + 150 && p.y > o.y + 120) break;
    }
    pump(200);
    GetCursorPos(&p);
    snprintf(m, sizeof m, "SetCursorPos moved the pointer: a small move from it reached %ld,%ld", (long)(p.x - o.x),
             (long)(p.y - o.y));
    check(p.x > o.x + 150 && p.x < o.x + 190 && p.y > o.y + 120 && p.y < o.y + 160, m);

    printf("%s: %d개 통과, %d개 실패\n", NAME, checks - failures, failures);
    exit(failures);
}
