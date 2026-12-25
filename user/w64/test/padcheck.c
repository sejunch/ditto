/*
 * padcheck.exe: a Windows program that reads the two pads check-gameio
 * plugs in (tools/gameiotest.c) through XInput and DirectInput 8, built
 * for x64 (padcheck.exe) and 32-bit Windows (padcheck32.exe).  It asks
 * the host for the pads' states by printing "pad: 단계 N":
 *
 *   4. XInput: the Xbox pad's A, Y, LB and the pad right, the left stick
 *      up, the right trigger at 200
 *   5. DirectInput: the HID pad's buttons 2 and 4, X left, the hat down
 *   6. let go
 *
 * It prints a line per check ("통과" or "실패") and exits with the
 * number of failures.  The interfaces are called through their tables.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "crt32.h"

#ifdef _WIN64
#define NAME "padcheck"
#else
#define NAME "padcheck32"
#endif

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

typedef long HRESULT;
typedef struct { DWORD a; WORD b, c; BYTE d[8]; } GUID;

#define M(o, n, type) ((type)((*(void ***)(o))[n]))
typedef HRESULT (WINAPI *m_v)(void *);
typedef HRESULT (WINAPI *m_p)(void *, void *);
typedef ULONG (WINAPI *m_release)(void *);
#define RELEASE(o) M(o, 2, m_release)(o)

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

static void phase(int n)
{
    printf("    pad: 단계 %d\n", n);
    fflush(stdout);
}

/* ---- XInput ---- */

typedef struct {
    WORD wButtons;
    BYTE bLeftTrigger, bRightTrigger;
    short sThumbLX, sThumbLY, sThumbRX, sThumbRY;
} XINPUT_GAMEPAD;
typedef struct { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; } XINPUT_STATE;
typedef struct { BYTE Type, SubType; WORD Flags; XINPUT_GAMEPAD Gamepad; WORD wLeft, wRight; } XINPUT_CAPABILITIES;
IMP DWORD WINAPI XInputGetState(DWORD i, XINPUT_STATE *s);
IMP DWORD WINAPI XInputGetCapabilities(DWORD i, DWORD flags, XINPUT_CAPABILITIES *c);

static void xinput(void)
{
    XINPUT_STATE s;
    memset(&s, 0, sizeof s);
    check(XInputGetState(0, &s) == 0, "XInputGetState(0): the Xbox pad");
    check(XInputGetState(1, &s) == 0, "XInputGetState(1): the HID pad, as an Xbox pad");
    check(XInputGetState(2, &s) == 1167, "XInputGetState(2): ERROR_DEVICE_NOT_CONNECTED");
    XINPUT_CAPABILITIES c;
    check(XInputGetCapabilities(0, 0, &c) == 0 && c.Type == 1 && c.SubType == 1, "XInputGetCapabilities: a game pad");
    XInputGetState(0, &s);
    DWORD packet = s.dwPacketNumber;
    phase(4);
    double t0 = now_ms();
    int ok = 0;
    while (now_ms() - t0 < 5000 && !ok) {
        XInputGetState(0, &s);
        ok = s.Gamepad.wButtons == (0x1000 | 0x8000 | 0x100 | 0x8) && s.Gamepad.sThumbLY == 32767 &&
             s.Gamepad.sThumbLX == 0 && s.Gamepad.bRightTrigger == 200 && s.Gamepad.bLeftTrigger == 0;
        if (!ok) Sleep(10);
    }
    char m[128];
    snprintf(m, sizeof m, "A, Y, LB, pad right, left stick up, right trigger 200 (buttons %04x, LY %d, RT %d)",
             s.Gamepad.wButtons, s.Gamepad.sThumbLY, s.Gamepad.bRightTrigger);
    check(ok, m);
    check(s.dwPacketNumber != packet, "the packet number moved");
}

/* ---- DirectInput 8 ---- */

typedef struct { const GUID *pguid; DWORD dwOfs, dwType, dwFlags; } DIOBJECTDATAFORMAT;
typedef struct { DWORD dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs; DIOBJECTDATAFORMAT *rgodf; } DIDATAFORMAT;
typedef struct { DWORD dwSize, dwHeaderSize, dwObj, dwHow; } DIPROPHEADER;
typedef struct { DIPROPHEADER h; LONG lMin, lMax; } DIPROPRANGE;
typedef struct { DIPROPHEADER h; DWORD dwData; } DIPROPDWORD;
typedef struct { DWORD dwOfs, dwData, dwTimeStamp, dwSequence; ULONG_PTR uAppData; } DIDEVICEOBJECTDATA;
typedef struct {
    DWORD dwSize;
    GUID guidInstance, guidProduct;
    DWORD dwDevType;
    char tszInstanceName[260], tszProductName[260];
    GUID guidFFDriver;
    WORD wUsagePage, wUsage;
} DIDEVICEINSTANCEA;
typedef struct { DWORD size, flags, type, axes, buttons, povs, ff1, ff2, fw, hw, ffd; } DIDEVCAPS;

#define DIG(a, b, c) { a, b, c, { 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } }
static const GUID IID_IDirectInput8A = { 0xbf798030, 0x483a, 0x4da2, { 0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00 } };
static const GUID GUID_XAxis = DIG(0xa36d02e0, 0xc9f3, 0x11cf), GUID_YAxis = DIG(0xa36d02e1, 0xc9f3, 0x11cf),
                  GUID_ZAxis = DIG(0xa36d02e2, 0xc9f3, 0x11cf), GUID_RzAxis = DIG(0xa36d02e3, 0xc9f3, 0x11cf),
                  GUID_POV = DIG(0xa36d02f2, 0xc9f3, 0x11cf);
#define DIDFT_AXIS 0x3
#define DIDFT_BUTTON 0xC
#define DIDFT_POV 0x10
#define DIDFT_ANYINSTANCE 0xFFFF00
#define DIDFT_OPTIONAL 0x80000000u
#define DIDF_ABSAXIS 1
#define DI8DEVCLASS_GAMECTRL 4
#define DIEDFL_ATTACHEDONLY 1
#define DIPROP_BUFFERSIZE ((const GUID *)1)
#define DIPROP_RANGE ((const GUID *)4)

IMP HRESULT WINAPI DirectInput8Create(HANDLE inst, DWORD ver, const GUID *iid, void **out, void *outer);

/* IDirectInput8 */
typedef HRESULT (WINAPI *m_createdevice)(void *, const GUID *, void **, void *);
typedef HRESULT (WINAPI *m_enumdevices)(void *, DWORD, BOOL (WINAPI *)(const DIDEVICEINSTANCEA *, void *), void *, DWORD);
/* IDirectInputDevice8 */
enum { D_GetCapabilities = 3, D_EnumObjects, D_GetProperty, D_SetProperty, D_Acquire, D_Unacquire, D_GetDeviceState,
       D_GetDeviceData, D_SetDataFormat, D_SetEventNotification, D_SetCooperativeLevel, D_GetObjectInfo,
       D_GetDeviceInfo, D_RunControlPanel, D_Initialize, D_CreateEffect, D_EnumEffects, D_GetEffectInfo,
       D_GetForceFeedbackState, D_SendForceFeedbackCommand, D_EnumCreatedEffectObjects, D_Escape, D_Poll };
typedef HRESULT (WINAPI *m_prop)(void *, const GUID *, DIPROPHEADER *);
typedef HRESULT (WINAPI *m_state)(void *, DWORD, void *);
typedef HRESULT (WINAPI *m_data)(void *, DWORD, DIDEVICEOBJECTDATA *, DWORD *, DWORD);
typedef HRESULT (WINAPI *m_coop)(void *, HANDLE, DWORD);
typedef HRESULT (WINAPI *m_enumobjects)(void *, BOOL (WINAPI *)(const void *, void *), void *, DWORD);

static int ndevices;
static GUID hid_pad;
static int found_hid;

static BOOL WINAPI on_device(const DIDEVICEINSTANCEA *d, void *ref)
{
    if (ref != (void *)0x77) return FALSE;
    ndevices++;
    if (!strcmp(d->tszProductName, "Ditto Test Pad")) {
        hid_pad = d->guidInstance;
        found_hid = 1;
    }
    return TRUE;
}

static int nobjects;
static BOOL WINAPI on_object(const void *o, void *ref)
{
    nobjects++;
    return TRUE;
}

/* the program's own format: four axes, the hat, twelve buttons */
struct joy {
    LONG x, y, z, rz;
    DWORD pov;
    BYTE buttons[12];
};

static DIOBJECTDATAFORMAT objs[17];

static void direct_input(void)
{
    void *di = NULL, *dev = NULL;
    check(DirectInput8Create(GetModuleHandleW(NULL), 0x800, &IID_IDirectInput8A, &di, NULL) == 0 && di,
          "DirectInput8Create");
    if (!di) return;
    check(M(di, 4, m_enumdevices)(di, DI8DEVCLASS_GAMECTRL, on_device, (void *)0x77, DIEDFL_ATTACHEDONLY) == 0 &&
              ndevices == 2 && found_hid,
          "EnumDevices: two game controllers, the HID pad among them");
    if (!found_hid) return;
    check(M(di, 3, m_createdevice)(di, &hid_pad, &dev, NULL) == 0 && dev, "CreateDevice");
    if (!dev) return;
    const GUID *axes[4] = { &GUID_XAxis, &GUID_YAxis, &GUID_ZAxis, &GUID_RzAxis };
    for (int i = 0; i < 4; i++) objs[i] = (DIOBJECTDATAFORMAT){ axes[i], 4u * (DWORD)i, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0 };
    objs[4] = (DIOBJECTDATAFORMAT){ &GUID_POV, 16, DIDFT_POV | DIDFT_ANYINSTANCE, 0 };
    for (int i = 0; i < 12; i++)
        objs[5 + i] = (DIOBJECTDATAFORMAT){ NULL, 20u + (DWORD)i, DIDFT_BUTTON | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0 };
    DIDATAFORMAT f = { sizeof f, sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, sizeof(struct joy), 17, objs };
    check(M(dev, D_SetDataFormat, m_p)(dev, &f) == 0, "SetDataFormat: the program's own");
    M(dev, D_SetCooperativeLevel, m_coop)(dev, NULL, 2 | 8);
    DIPROPRANGE r = { { sizeof r, sizeof r.h, 0, 0 }, -1000, 1000 };
    check(M(dev, D_SetProperty, m_prop)(dev, DIPROP_RANGE, &r.h) == 0, "DIPROP_RANGE -1000..1000");
    DIPROPDWORD b = { { sizeof b, sizeof b.h, 0, 0 }, 32 };
    check(M(dev, D_SetProperty, m_prop)(dev, DIPROP_BUFFERSIZE, &b.h) == 0, "DIPROP_BUFFERSIZE 32");
    DIDEVCAPS caps = { sizeof caps };
    M(dev, D_GetCapabilities, m_p)(dev, &caps);
    char m[160];
    snprintf(m, sizeof m, "GetCapabilities: %u axes, %u buttons, %u POVs", (unsigned)caps.axes, (unsigned)caps.buttons,
             (unsigned)caps.povs);
    check(caps.axes == 4 && caps.buttons == 12 && caps.povs == 1, m);
    M(dev, D_EnumObjects, m_enumobjects)(dev, on_object, NULL, 0);
    check(nobjects == 17, "EnumObjects: 17");
    check(M(dev, D_Acquire, m_v)(dev) == 0, "Acquire");
    struct joy j;
    phase(5);
    double t0 = now_ms();
    int ok = 0;
    while (now_ms() - t0 < 5000 && !ok) {
        M(dev, D_Poll, m_v)(dev);
        memset(&j, 0, sizeof j);
        if (M(dev, D_GetDeviceState, m_state)(dev, sizeof j, &j) != 0) break;
        ok = j.buttons[1] == 0x80 && j.buttons[3] == 0x80 && !j.buttons[0] && j.x == -1000 && j.pov == 18000;
        if (!ok) Sleep(10);
    }
    snprintf(m, sizeof m, "GetDeviceState: buttons 2 and 4, X %ld, POV %ld", (long)j.x, (long)j.pov);
    check(ok, m);
    DIDEVICEOBJECTDATA d[32];
    DWORD n = 32;
    HRESULT h = M(dev, D_GetDeviceData, m_data)(dev, sizeof d[0], d, &n, 0);
    int pov_seen = 0, b2 = 0;
    for (DWORD i = 0; i < n; i++) {
        if (d[i].dwOfs == 16 && d[i].dwData == 18000) pov_seen = 1;
        if (d[i].dwOfs == 21 && d[i].dwData == 0x80) b2 = 1;
    }
    snprintf(m, sizeof m, "GetDeviceData: %u events, the hat and button 2 among them", (unsigned)n);
    check(h == 0 && pov_seen && b2, m);
    phase(6);
    t0 = now_ms();
    ok = 0;
    while (now_ms() - t0 < 5000 && !ok) {
        M(dev, D_Poll, m_v)(dev);
        M(dev, D_GetDeviceState, m_state)(dev, sizeof j, &j);
        ok = !j.buttons[1] && !j.buttons[3] && j.pov == 0xFFFFFFFFu && j.x >= -2 && j.x <= 2;
        if (!ok) Sleep(10);
    }
    check(ok, "let go: centred, the hat at -1");
    M(dev, D_Unacquire, m_v)(dev);
    RELEASE(dev);
    RELEASE(di);
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    xinput();
    direct_input();
    printf("%s: %d개 통과, %d개 실패\n", NAME, checks - failures, failures);
    exit(failures);
}
