/*
 * dinput.h: DirectInput as DirectX 3 had it (mouse and keyboard devices),
 * written out from Microsoft's documentation.  The GUIDs a program passes
 * are defined here as static data, so no dxguid.lib is needed.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_DINPUT_H
#define DITTO_SDK_DINPUT_H
#include <windows.h>
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0300
#endif
#define FIELD_OFFSET(t, f) ((LONG)offsetof(t, f))

static const GUID GUID_XAxis = { 0xA36D02E0, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID GUID_YAxis = { 0xA36D02E1, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID GUID_ZAxis = { 0xA36D02E2, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID GUID_Button = { 0xA36D02F0, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID GUID_Key = { 0x55728220, 0xD33C, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID GUID_SysMouse = { 0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID GUID_SysKeyboard = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };

#define DI_OK S_OK
#define DI_BUFFEROVERFLOW S_FALSE
#define DIERR_INPUTLOST ((HRESULT)0x8007001E)
#define DIERR_NOTACQUIRED ((HRESULT)0x8007000C)
#define DIERR_OTHERAPPHASPRIO ((HRESULT)0x80070005)
#define DIERR_INVALIDPARAM E_INVALIDARG
#define DIERR_DEVICENOTREG ((HRESULT)0x80040154)
#define DIDFT_RELAXIS 0x00000001
#define DIDFT_ABSAXIS 0x00000002
#define DIDFT_AXIS 0x00000003
#define DIDFT_PSHBUTTON 0x00000004
#define DIDFT_TGLBUTTON 0x00000008
#define DIDFT_BUTTON 0x0000000C
#define DIDFT_POV 0x00000010
#define DIDFT_ANYINSTANCE 0x00FFFF00
#define DIDF_ABSAXIS 0x00000001
#define DIDF_RELAXIS 0x00000002
#define DISCL_EXCLUSIVE 0x00000001
#define DISCL_NONEXCLUSIVE 0x00000002
#define DISCL_FOREGROUND 0x00000004
#define DISCL_BACKGROUND 0x00000008
#define DIPH_DEVICE 0
#define DIPH_BYOFFSET 1
#define DIPH_BYID 2
#define MAKEDIPROP(prop) ((REFGUID)(prop))
#define DIPROP_BUFFERSIZE MAKEDIPROP(1)
#define DIPROP_AXISMODE MAKEDIPROP(2)
#define DIMOFS_X 0
#define DIMOFS_Y 4
#define DIMOFS_Z 8
#define DIMOFS_BUTTON0 12
#define DIMOFS_BUTTON1 13
#define DIMOFS_BUTTON2 14
#define DIMOFS_BUTTON3 15
#define DIGDD_PEEK 0x00000001

typedef struct _DIOBJECTDATAFORMAT { const GUID *pguid; DWORD dwOfs, dwType, dwFlags; } DIOBJECTDATAFORMAT, *LPDIOBJECTDATAFORMAT;
typedef const DIOBJECTDATAFORMAT *LPCDIOBJECTDATAFORMAT;
typedef struct _DIDATAFORMAT { DWORD dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs; LPDIOBJECTDATAFORMAT rgodf; } DIDATAFORMAT, *LPDIDATAFORMAT;
typedef const DIDATAFORMAT *LPCDIDATAFORMAT;
typedef struct DIDEVICEOBJECTDATA { DWORD dwOfs, dwData, dwTimeStamp, dwSequence; } DIDEVICEOBJECTDATA, *LPDIDEVICEOBJECTDATA;
typedef struct DIPROPHEADER { DWORD dwSize, dwHeaderSize, dwObj, dwHow; } DIPROPHEADER, *LPDIPROPHEADER;
typedef const DIPROPHEADER *LPCDIPROPHEADER;
typedef struct DIPROPDWORD { DIPROPHEADER diph; DWORD dwData; } DIPROPDWORD, *LPDIPROPDWORD;
typedef struct _DIMOUSESTATE { LONG lX, lY, lZ; BYTE rgbButtons[4]; } DIMOUSESTATE, *LPDIMOUSESTATE;

typedef struct IDirectInputA IDirectInputA, IDirectInput, *LPDIRECTINPUT, *LPDIRECTINPUTA;
typedef struct IDirectInputDeviceA IDirectInputDeviceA, IDirectInputDevice, *LPDIRECTINPUTDEVICE, *LPDIRECTINPUTDEVICEA;
struct IDirectInputAVtbl {
    HRESULT(WINAPI *QueryInterface)(IDirectInputA *, REFIID, void **);
    ULONG(WINAPI *AddRef)(IDirectInputA *);
    ULONG(WINAPI *Release)(IDirectInputA *);
    HRESULT(WINAPI *CreateDevice)(IDirectInputA *, REFGUID, LPDIRECTINPUTDEVICEA *, IUnknown *);
    HRESULT(WINAPI *EnumDevices)(IDirectInputA *, DWORD, void *, LPVOID, DWORD);
    HRESULT(WINAPI *GetDeviceStatus)(IDirectInputA *, REFGUID);
    HRESULT(WINAPI *RunControlPanel)(IDirectInputA *, HWND, DWORD);
    HRESULT(WINAPI *Initialize)(IDirectInputA *, HINSTANCE, DWORD);
};
struct IDirectInputA { const struct IDirectInputAVtbl *lpVtbl; };
struct IDirectInputDeviceAVtbl {
    HRESULT(WINAPI *QueryInterface)(IDirectInputDeviceA *, REFIID, void **);
    ULONG(WINAPI *AddRef)(IDirectInputDeviceA *);
    ULONG(WINAPI *Release)(IDirectInputDeviceA *);
    HRESULT(WINAPI *GetCapabilities)(IDirectInputDeviceA *, void *);
    HRESULT(WINAPI *EnumObjects)(IDirectInputDeviceA *, void *, LPVOID, DWORD);
    HRESULT(WINAPI *GetProperty)(IDirectInputDeviceA *, REFGUID, LPDIPROPHEADER);
    HRESULT(WINAPI *SetProperty)(IDirectInputDeviceA *, REFGUID, LPCDIPROPHEADER);
    HRESULT(WINAPI *Acquire)(IDirectInputDeviceA *);
    HRESULT(WINAPI *Unacquire)(IDirectInputDeviceA *);
    HRESULT(WINAPI *GetDeviceState)(IDirectInputDeviceA *, DWORD, LPVOID);
    HRESULT(WINAPI *GetDeviceData)(IDirectInputDeviceA *, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
    HRESULT(WINAPI *SetDataFormat)(IDirectInputDeviceA *, LPCDIDATAFORMAT);
    HRESULT(WINAPI *SetEventNotification)(IDirectInputDeviceA *, HANDLE);
    HRESULT(WINAPI *SetCooperativeLevel)(IDirectInputDeviceA *, HWND, DWORD);
    HRESULT(WINAPI *GetObjectInfo)(IDirectInputDeviceA *, void *, DWORD, DWORD);
    HRESULT(WINAPI *GetDeviceInfo)(IDirectInputDeviceA *, void *);
    HRESULT(WINAPI *RunControlPanel)(IDirectInputDeviceA *, HWND, DWORD);
    HRESULT(WINAPI *Initialize)(IDirectInputDeviceA *, HINSTANCE, DWORD, REFGUID);
};
struct IDirectInputDeviceA { const struct IDirectInputDeviceAVtbl *lpVtbl; };

#define IDirectInput_QueryInterface(p, a, b) (p)->lpVtbl->QueryInterface(p, a, b)
#define IDirectInput_AddRef(p) (p)->lpVtbl->AddRef(p)
#define IDirectInput_Release(p) (p)->lpVtbl->Release(p)
#define IDirectInput_CreateDevice(p, a, b, c) (p)->lpVtbl->CreateDevice(p, a, b, c)
#define IDirectInputDevice_Release(p) (p)->lpVtbl->Release(p)
#define IDirectInputDevice_GetProperty(p, a, b) (p)->lpVtbl->GetProperty(p, a, b)
#define IDirectInputDevice_SetProperty(p, a, b) (p)->lpVtbl->SetProperty(p, a, b)
#define IDirectInputDevice_Acquire(p) (p)->lpVtbl->Acquire(p)
#define IDirectInputDevice_Unacquire(p) (p)->lpVtbl->Unacquire(p)
#define IDirectInputDevice_GetDeviceState(p, a, b) (p)->lpVtbl->GetDeviceState(p, a, b)
#define IDirectInputDevice_GetDeviceData(p, a, b, c, d) (p)->lpVtbl->GetDeviceData(p, a, b, c, d)
#define IDirectInputDevice_SetDataFormat(p, a) (p)->lpVtbl->SetDataFormat(p, a)
#define IDirectInputDevice_SetEventNotification(p, a) (p)->lpVtbl->SetEventNotification(p, a)
#define IDirectInputDevice_SetCooperativeLevel(p, a, b) (p)->lpVtbl->SetCooperativeLevel(p, a, b)
HRESULT WINAPI DirectInputCreateA(HINSTANCE, DWORD, LPDIRECTINPUTA *, IUnknown *);
#define DirectInputCreate DirectInputCreateA
#endif
