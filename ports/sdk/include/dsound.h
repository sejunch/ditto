/*
 * dsound.h: DirectSound as DirectX 3 had it, the interfaces C programs
 * call through lpVtbl.  Written out from Microsoft's documentation; the
 * method order is the binary interface and must not change.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_DSOUND_H
#define DITTO_SDK_DSOUND_H
#include <windows.h>
#include <mmsystem.h>

#define _FACDS 0x878
#define MAKE_DSHRESULT(code) MAKE_HRESULT(1, _FACDS, code)
#define DS_OK 0
#define DSERR_ALLOCATED MAKE_DSHRESULT(10)
#define DSERR_CONTROLUNAVAIL MAKE_DSHRESULT(30)
#define DSERR_INVALIDPARAM E_INVALIDARG
#define DSERR_INVALIDCALL MAKE_DSHRESULT(50)
#define DSERR_GENERIC E_FAIL
#define DSERR_PRIOLEVELNEEDED MAKE_DSHRESULT(70)
#define DSERR_OUTOFMEMORY E_OUTOFMEMORY
#define DSERR_BADFORMAT MAKE_DSHRESULT(100)
#define DSERR_UNSUPPORTED ((HRESULT)0x80004001)
#define DSERR_NODRIVER MAKE_DSHRESULT(120)
#define DSERR_ALREADYINITIALIZED MAKE_DSHRESULT(130)
#define DSERR_NOAGGREGATION ((HRESULT)0x80040110)
#define DSERR_BUFFERLOST MAKE_DSHRESULT(150)
#define DSERR_OTHERAPPHASPRIO MAKE_DSHRESULT(160)
#define DSERR_UNINITIALIZED MAKE_DSHRESULT(170)

#define DSSCL_NORMAL 1
#define DSSCL_PRIORITY 2
#define DSSCL_EXCLUSIVE 3
#define DSSCL_WRITEPRIMARY 4
#define DSCAPS_PRIMARYMONO 0x00000001
#define DSCAPS_PRIMARYSTEREO 0x00000002
#define DSCAPS_PRIMARY8BIT 0x00000004
#define DSCAPS_PRIMARY16BIT 0x00000008
#define DSCAPS_CONTINUOUSRATE 0x00000010
#define DSCAPS_EMULDRIVER 0x00000020
#define DSCAPS_CERTIFIED 0x00000040
#define DSBCAPS_PRIMARYBUFFER 0x00000001
#define DSBCAPS_STATIC 0x00000002
#define DSBCAPS_LOCHARDWARE 0x00000004
#define DSBCAPS_LOCSOFTWARE 0x00000008
#define DSBCAPS_CTRLFREQUENCY 0x00000020
#define DSBCAPS_CTRLPAN 0x00000040
#define DSBCAPS_CTRLVOLUME 0x00000080
#define DSBCAPS_CTRLDEFAULT 0x000000E0
#define DSBCAPS_STICKYFOCUS 0x00004000
#define DSBCAPS_GETCURRENTPOSITION2 0x00010000
#define DSBCAPS_GLOBALFOCUS 0x00008000
#define DSBPLAY_LOOPING 0x00000001
#define DSBSTATUS_PLAYING 0x00000001
#define DSBSTATUS_BUFFERLOST 0x00000002
#define DSBSTATUS_LOOPING 0x00000004
#define DSBLOCK_FROMWRITECURSOR 0x00000001

typedef struct _DSCAPS {
    DWORD dwSize, dwFlags, dwMinSecondarySampleRate, dwMaxSecondarySampleRate, dwPrimaryBuffers,
        dwMaxHwMixingAllBuffers, dwMaxHwMixingStaticBuffers, dwMaxHwMixingStreamingBuffers,
        dwFreeHwMixingAllBuffers, dwFreeHwMixingStaticBuffers, dwFreeHwMixingStreamingBuffers,
        dwMaxHw3DAllBuffers, dwMaxHw3DStaticBuffers, dwMaxHw3DStreamingBuffers, dwFreeHw3DAllBuffers,
        dwFreeHw3DStaticBuffers, dwFreeHw3DStreamingBuffers, dwTotalHwMemBytes, dwFreeHwMemBytes,
        dwMaxContigFreeHwMemBytes, dwUnlockTransferRateHwBuffers, dwPlayCpuOverheadSwBuffers, dwReserved1, dwReserved2;
} DSCAPS, *LPDSCAPS;
typedef struct _DSBCAPS { DWORD dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate, dwPlayCpuOverhead; } DSBCAPS, *LPDSBCAPS;
typedef struct _DSBUFFERDESC { DWORD dwSize, dwFlags, dwBufferBytes, dwReserved; LPWAVEFORMATEX lpwfxFormat; } DSBUFFERDESC, *LPDSBUFFERDESC;
typedef const DSBUFFERDESC *LPCDSBUFFERDESC;

typedef struct IDirectSound IDirectSound, *LPDIRECTSOUND;
typedef struct IDirectSoundBuffer IDirectSoundBuffer, *LPDIRECTSOUNDBUFFER;
struct IDirectSoundVtbl {
    HRESULT(WINAPI *QueryInterface)(IDirectSound *, REFIID, void **);
    ULONG(WINAPI *AddRef)(IDirectSound *);
    ULONG(WINAPI *Release)(IDirectSound *);
    HRESULT(WINAPI *CreateSoundBuffer)(IDirectSound *, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER *, IUnknown *);
    HRESULT(WINAPI *GetCaps)(IDirectSound *, LPDSCAPS);
    HRESULT(WINAPI *DuplicateSoundBuffer)(IDirectSound *, LPDIRECTSOUNDBUFFER, LPDIRECTSOUNDBUFFER *);
    HRESULT(WINAPI *SetCooperativeLevel)(IDirectSound *, HWND, DWORD);
    HRESULT(WINAPI *Compact)(IDirectSound *);
    HRESULT(WINAPI *GetSpeakerConfig)(IDirectSound *, LPDWORD);
    HRESULT(WINAPI *SetSpeakerConfig)(IDirectSound *, DWORD);
    HRESULT(WINAPI *Initialize)(IDirectSound *, const GUID *);
};
struct IDirectSound { const struct IDirectSoundVtbl *lpVtbl; };
struct IDirectSoundBufferVtbl {
    HRESULT(WINAPI *QueryInterface)(IDirectSoundBuffer *, REFIID, void **);
    ULONG(WINAPI *AddRef)(IDirectSoundBuffer *);
    ULONG(WINAPI *Release)(IDirectSoundBuffer *);
    HRESULT(WINAPI *GetCaps)(IDirectSoundBuffer *, LPDSBCAPS);
    HRESULT(WINAPI *GetCurrentPosition)(IDirectSoundBuffer *, LPDWORD, LPDWORD);
    HRESULT(WINAPI *GetFormat)(IDirectSoundBuffer *, LPWAVEFORMATEX, DWORD, LPDWORD);
    HRESULT(WINAPI *GetVolume)(IDirectSoundBuffer *, LPLONG);
    HRESULT(WINAPI *GetPan)(IDirectSoundBuffer *, LPLONG);
    HRESULT(WINAPI *GetFrequency)(IDirectSoundBuffer *, LPDWORD);
    HRESULT(WINAPI *GetStatus)(IDirectSoundBuffer *, LPDWORD);
    HRESULT(WINAPI *Initialize)(IDirectSoundBuffer *, LPDIRECTSOUND, LPCDSBUFFERDESC);
    HRESULT(WINAPI *Lock)(IDirectSoundBuffer *, DWORD, DWORD, LPVOID *, LPDWORD, LPVOID *, LPDWORD, DWORD);
    HRESULT(WINAPI *Play)(IDirectSoundBuffer *, DWORD, DWORD, DWORD);
    HRESULT(WINAPI *SetCurrentPosition)(IDirectSoundBuffer *, DWORD);
    HRESULT(WINAPI *SetFormat)(IDirectSoundBuffer *, LPCWAVEFORMATEX);
    HRESULT(WINAPI *SetVolume)(IDirectSoundBuffer *, LONG);
    HRESULT(WINAPI *SetPan)(IDirectSoundBuffer *, LONG);
    HRESULT(WINAPI *SetFrequency)(IDirectSoundBuffer *, DWORD);
    HRESULT(WINAPI *Stop)(IDirectSoundBuffer *);
    HRESULT(WINAPI *Unlock)(IDirectSoundBuffer *, LPVOID, DWORD, LPVOID, DWORD);
    HRESULT(WINAPI *Restore)(IDirectSoundBuffer *);
};
struct IDirectSoundBuffer { const struct IDirectSoundBufferVtbl *lpVtbl; };
HRESULT WINAPI DirectSoundCreate(LPGUID, LPDIRECTSOUND *, IUnknown *);
#endif
