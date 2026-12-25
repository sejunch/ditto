/*
 * xinput.c: XInput (xinput1_4, 1_3, 1_2, 1_1, 9_1_0) on the pads that
 * pads.c reads: up to four, the Xbox pads first.
 *
 * Rumble (XInputSetState) is taken and not felt, and keystrokes
 * (XInputGetKeystroke) are not made; there are no headsets.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>

#include "gameinput.h"
#include "w64.h"

#define ERROR_SUCCESS 0
#define ERROR_BAD_ARGUMENTS 160
#define ERROR_DEVICE_NOT_CONNECTED 1167
#define ERROR_EMPTY 4306
#define XUSER_MAX_COUNT 4

struct xgamepad {
    uint16_t buttons;
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;
};

static int enabled = 1;

/* the pad in XInput's slot i (the Xbox pads first, then the others) */
static int slot_pad(DWORD i, struct pad_state *p, struct pad_state *out)
{
    int n = pads_poll(p), k = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int j = 0; j < n; j++)
            if (p[j].connected && p[j].xbox == !pass) {
                if ((DWORD)k == i) {
                    *out = p[j];
                    return 1;
                }
                k++;
            }
    return 0;
}

static DWORD get_state(DWORD i, uint8_t *state, int guide)
{
    struct pad_state all[PAD_MAX], s;
    if (i >= XUSER_MAX_COUNT || !state) return ERROR_BAD_ARGUMENTS;
    if (!slot_pad(i, all, &s)) return ERROR_DEVICE_NOT_CONNECTED;
    struct xgamepad g = { (uint16_t)(s.xbuttons & (guide ? 0xffff : ~0x400)), s.lt, s.rt, s.lx, s.ly, s.rx, s.ry };
    if (!enabled) memset(&g, 0, sizeof g);
    DWORD packet = s.packet;
    memcpy(state, &packet, 4);
    memcpy(state + 4, &g, sizeof g);
    return ERROR_SUCCESS;
}

WINAPI DWORD xinput_XInputGetState(DWORD i, uint8_t *state) { return get_state(i, state, 0); }
WINAPI DWORD xinput_XInputGetStateEx(DWORD i, uint8_t *state) { return get_state(i, state, 1); }

WINAPI DWORD xinput_XInputSetState(DWORD i, const void *vibration)
{
    struct pad_state all[PAD_MAX], s;
    if (i >= XUSER_MAX_COUNT) return ERROR_BAD_ARGUMENTS;
    return slot_pad(i, all, &s) ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}

/* XINPUT_CAPABILITIES: a wired game pad with every control, and rumble */
WINAPI DWORD xinput_XInputGetCapabilities(DWORD i, DWORD flags, uint8_t *caps)
{
    struct pad_state all[PAD_MAX], s;
    if (i >= XUSER_MAX_COUNT || !caps) return ERROR_BAD_ARGUMENTS;
    if (!slot_pad(i, all, &s)) return ERROR_DEVICE_NOT_CONNECTED;
    memset(caps, 0, 20);
    caps[0] = 1;                                        /* XINPUT_DEVTYPE_GAMEPAD */
    caps[1] = 1;                                        /* XINPUT_DEVSUBTYPE_GAMEPAD */
    struct xgamepad g = { 0xf3ff, 0xff, 0xff, (int16_t)0xffc0, (int16_t)0xffc0, (int16_t)0xffc0, (int16_t)0xffc0 };
    memcpy(caps + 4, &g, sizeof g);
    uint16_t rumble[2] = { 0xffff, 0xffff };
    memcpy(caps + 16, rumble, 4);
    return ERROR_SUCCESS;
}

WINAPI DWORD xinput_XInputGetCapabilitiesEx(DWORD one, DWORD i, DWORD flags, uint8_t *caps)
{
    DWORD r = xinput_XInputGetCapabilities(i, flags, caps);
    if (r == ERROR_SUCCESS) memset(caps + 20, 0, 8);    /* vendor, product, version, unknown: as much as is known */
    return r;
}

WINAPI void xinput_XInputEnable(BOOL on) { enabled = on != 0; }

WINAPI DWORD xinput_XInputGetBatteryInformation(DWORD i, BYTE type, uint8_t *info)
{
    struct pad_state all[PAD_MAX], s;
    if (i >= XUSER_MAX_COUNT || !info) return ERROR_BAD_ARGUMENTS;
    if (!slot_pad(i, all, &s)) return ERROR_DEVICE_NOT_CONNECTED;
    info[0] = type == 0 ? 1 : 0;                        /* the pad: wired; a headset: none */
    info[1] = type == 0 ? 3 : 0;                        /* full */
    return ERROR_SUCCESS;
}

WINAPI DWORD xinput_XInputGetKeystroke(DWORD i, DWORD reserved, void *k)
{
    struct pad_state all[PAD_MAX], s;
    if ((i >= XUSER_MAX_COUNT && i != 0xff) || !k) return ERROR_BAD_ARGUMENTS;
    if (i != 0xff && !slot_pad(i, all, &s)) return ERROR_DEVICE_NOT_CONNECTED;
    return ERROR_EMPTY;
}

WINAPI DWORD xinput_XInputGetDSoundAudioDeviceGuids(DWORD i, void *render, void *capture)
{
    struct pad_state all[PAD_MAX], s;
    if (i >= XUSER_MAX_COUNT || !render || !capture) return ERROR_BAD_ARGUMENTS;
    if (!slot_pad(i, all, &s)) return ERROR_DEVICE_NOT_CONNECTED;
    memset(render, 0, 16);                              /* GUID_NULL: no headset */
    memset(capture, 0, 16);
    return ERROR_SUCCESS;
}

WINAPI DWORD xinput_XInputGetAudioDeviceIds(DWORD i, WCHAR *render, UINT *nrender, WCHAR *capture, UINT *ncapture)
{
    struct pad_state all[PAD_MAX], s;
    if (i >= XUSER_MAX_COUNT) return ERROR_BAD_ARGUMENTS;
    if (!slot_pad(i, all, &s)) return ERROR_DEVICE_NOT_CONNECTED;
    if (render && nrender && *nrender) render[0] = 0;
    if (capture && ncapture && *ncapture) capture[0] = 0;
    if (nrender) *nrender = 0;
    if (ncapture) *ncapture = 0;
    return ERROR_SUCCESS;
}

/* xinput1_3's and 1_4's numbered functions about the guide button and power */
WINAPI DWORD xinput_XInputWaitForGuideButton(DWORD i, DWORD flags, void *listen) { return ERROR_DEVICE_NOT_CONNECTED; }
WINAPI DWORD xinput_XInputCancelGuideButtonWait(DWORD i) { return ERROR_DEVICE_NOT_CONNECTED; }
WINAPI DWORD xinput_XInputPowerOffController(DWORD i) { return ERROR_SUCCESS; }
