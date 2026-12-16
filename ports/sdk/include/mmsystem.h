/*
 * mmsystem.h: winmm's timers, wave output, joysticks and MCI, the parts
 * 1990s games use.  Written out from Microsoft's documentation.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_MMSYSTEM_H
#define DITTO_SDK_MMSYSTEM_H
#include <windows.h>
#define WINMMAPI __declspec(dllimport)

typedef UINT MMRESULT, MCIERROR, MCIDEVICEID;
DECLARE_HANDLE(HWAVEOUT);
typedef HWAVEOUT *LPHWAVEOUT;
#define MAXPNAMELEN 32
#define MAXERRORLENGTH 256
#define MMSYSERR_NOERROR 0
#define MMSYSERR_ERROR 1
#define MMSYSERR_BADDEVICEID 2
#define MMSYSERR_ALLOCATED 4
#define MMSYSERR_INVALHANDLE 5
#define MMSYSERR_NODRIVER 6
#define MMSYSERR_NOMEM 7
#define MMSYSERR_INVALPARAM 11
#define WAVERR_STILLPLAYING 33
#define TIMERR_NOERROR 0
#define WAVE_MAPPER ((UINT)-1)
#define WAVE_FORMAT_PCM 1
#define CALLBACK_NULL 0x00000000L
#define CALLBACK_WINDOW 0x00010000L
#define CALLBACK_FUNCTION 0x00030000L
#define CALLBACK_THREAD 0x00020000L
#define CALLBACK_EVENT 0x00050000L
#define WHDR_DONE 0x00000001
#define WHDR_PREPARED 0x00000002
#define WHDR_BEGINLOOP 0x00000004
#define WHDR_ENDLOOP 0x00000008
#define WHDR_INQUEUE 0x00000010
#define MM_WOM_OPEN 0x3BB
#define MM_WOM_CLOSE 0x3BC
#define MM_WOM_DONE 0x3BD
#define MM_MCINOTIFY 0x3B9

#pragma pack(push, 1)
typedef struct tWAVEFORMATEX {
    WORD wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX, *PWAVEFORMATEX, *LPWAVEFORMATEX;
typedef const WAVEFORMATEX *LPCWAVEFORMATEX;
typedef struct waveformat_tag { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign; } WAVEFORMAT;
typedef struct pcmwaveformat_tag { WAVEFORMAT wf; WORD wBitsPerSample; } PCMWAVEFORMAT, *LPPCMWAVEFORMAT;
#pragma pack(pop)
typedef struct wavehdr_tag {
    LPSTR lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    DWORD_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct wavehdr_tag *lpNext;
    DWORD_PTR reserved;
} WAVEHDR, *PWAVEHDR, *LPWAVEHDR;
typedef struct tagWAVEOUTCAPSA {
    WORD wMid, wPid;
    UINT vDriverVersion;
    CHAR szPname[MAXPNAMELEN];
    DWORD dwFormats;
    WORD wChannels, wReserved1;
    DWORD dwSupport;
} WAVEOUTCAPSA, WAVEOUTCAPS, *LPWAVEOUTCAPSA, *LPWAVEOUTCAPS;
#define TIME_MS 0x0001
#define TIME_SAMPLES 0x0002
#define TIME_BYTES 0x0004
typedef struct mmtime_tag {
    UINT wType;
    union {
        DWORD ms, sample, cb, ticks;
        struct { BYTE hour, min, sec, frame, fps, dummy, pad[2]; } smpte;
        struct { DWORD songptrpos; } midi;
    } u;
} MMTIME, *PMMTIME, *LPMMTIME;
typedef struct timecaps_tag { UINT wPeriodMin, wPeriodMax; } TIMECAPS, *LPTIMECAPS;

WINMMAPI DWORD WINAPI timeGetTime(void);
WINMMAPI MMRESULT WINAPI timeBeginPeriod(UINT);
WINMMAPI MMRESULT WINAPI timeEndPeriod(UINT);
WINMMAPI MMRESULT WINAPI timeGetDevCaps(LPTIMECAPS, UINT);
WINMMAPI UINT WINAPI waveOutGetNumDevs(void);
WINMMAPI MMRESULT WINAPI waveOutGetDevCapsA(UINT_PTR, LPWAVEOUTCAPSA, UINT);
WINMMAPI MMRESULT WINAPI waveOutOpen(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
WINMMAPI MMRESULT WINAPI waveOutClose(HWAVEOUT);
WINMMAPI MMRESULT WINAPI waveOutPrepareHeader(HWAVEOUT, LPWAVEHDR, UINT);
WINMMAPI MMRESULT WINAPI waveOutUnprepareHeader(HWAVEOUT, LPWAVEHDR, UINT);
WINMMAPI MMRESULT WINAPI waveOutWrite(HWAVEOUT, LPWAVEHDR, UINT);
WINMMAPI MMRESULT WINAPI waveOutReset(HWAVEOUT);
WINMMAPI MMRESULT WINAPI waveOutPause(HWAVEOUT);
WINMMAPI MMRESULT WINAPI waveOutRestart(HWAVEOUT);
WINMMAPI MMRESULT WINAPI waveOutGetPosition(HWAVEOUT, void *, UINT);
WINMMAPI MMRESULT WINAPI waveOutSetVolume(HWAVEOUT, DWORD);
WINMMAPI MMRESULT WINAPI waveOutGetVolume(HWAVEOUT, LPDWORD);
WINMMAPI BOOL WINAPI PlaySoundA(LPCSTR, HMODULE, DWORD);
#define waveOutGetDevCaps waveOutGetDevCapsA
#define PlaySound PlaySoundA

/* joysticks */
#define JOYERR_NOERROR 0
#define JOYERR_PARMS 165
#define JOYERR_UNPLUGGED 167
#define JOYSTICKID1 0
#define JOY_RETURNX 0x00000001l
#define JOY_RETURNY 0x00000002l
#define JOY_RETURNZ 0x00000004l
#define JOY_RETURNR 0x00000008l
#define JOY_RETURNU 0x00000010l
#define JOY_RETURNV 0x00000020l
#define JOY_RETURNPOV 0x00000040l
#define JOY_RETURNBUTTONS 0x00000080l
#define JOY_RETURNCENTERED 0x00000400l
#define JOY_RETURNALL (JOY_RETURNX | JOY_RETURNY | JOY_RETURNZ | JOY_RETURNR | JOY_RETURNU | JOY_RETURNV | JOY_RETURNPOV | JOY_RETURNBUTTONS)
#define JOY_POVCENTERED (WORD)-1
#define JOY_POVFORWARD 0
#define JOY_POVRIGHT 9000
#define JOY_POVBACKWARD 18000
#define JOY_POVLEFT 27000
#define JOYCAPS_HASZ 0x0001
#define JOYCAPS_HASR 0x0002
#define JOYCAPS_HASU 0x0004
#define JOYCAPS_HASV 0x0008
#define JOYCAPS_HASPOV 0x0010
typedef struct joyinfoex_tag {
    DWORD dwSize, dwFlags, dwXpos, dwYpos, dwZpos, dwRpos, dwUpos, dwVpos, dwButtons, dwButtonNumber, dwPOV,
        dwReserved1, dwReserved2;
} JOYINFOEX, *PJOYINFOEX, *LPJOYINFOEX;
typedef struct tagJOYCAPSA {
    WORD wMid, wPid;
    CHAR szPname[MAXPNAMELEN];
    UINT wXmin, wXmax, wYmin, wYmax, wZmin, wZmax, wNumButtons, wPeriodMin, wPeriodMax, wRmin, wRmax, wUmin, wUmax,
        wVmin, wVmax, wCaps, wMaxAxes, wNumAxes, wMaxButtons;
    CHAR szRegKey[MAXPNAMELEN];
    CHAR szOEMVxD[260];
} JOYCAPSA, JOYCAPS, *LPJOYCAPSA, *LPJOYCAPS;
WINMMAPI UINT WINAPI joyGetNumDevs(void);
WINMMAPI MMRESULT WINAPI joyGetDevCapsA(UINT_PTR, LPJOYCAPSA, UINT);
WINMMAPI MMRESULT WINAPI joyGetPosEx(UINT, LPJOYINFOEX);
#define joyGetDevCaps joyGetDevCapsA

/* MCI, for CD audio */
#define MCI_OPEN 0x0803
#define MCI_CLOSE 0x0804
#define MCI_PLAY 0x0806
#define MCI_STOP 0x0808
#define MCI_PAUSE 0x0809
#define MCI_SET 0x080D
#define MCI_STATUS 0x0814
#define MCI_RESUME 0x0855
#define MCI_NOTIFY 0x00000001L
#define MCI_WAIT 0x00000002L
#define MCI_FROM 0x00000004L
#define MCI_TO 0x00000008L
#define MCI_TRACK 0x00000010L
#define MCI_OPEN_SHAREABLE 0x00000100L
#define MCI_OPEN_ELEMENT 0x00000200L
#define MCI_OPEN_TYPE 0x00002000L
#define MCI_SET_DOOR_OPEN 0x00000100L
#define MCI_SET_DOOR_CLOSED 0x00000200L
#define MCI_SET_TIME_FORMAT 0x00000400L
#define MCI_STATUS_ITEM 0x00000100L
#define MCI_STATUS_LENGTH 0x00000001L
#define MCI_STATUS_POSITION 0x00000002L
#define MCI_STATUS_NUMBER_OF_TRACKS 0x00000003L
#define MCI_STATUS_MODE 0x00000004L
#define MCI_STATUS_MEDIA_PRESENT 0x00000005L
#define MCI_STATUS_READY 0x00000007L
#define MCI_FORMAT_MILLISECONDS 0
#define MCI_FORMAT_MSF 2
#define MCI_FORMAT_TMSF 10
#define MCI_CDA_STATUS_TYPE_TRACK 0x00004001L
#define MCI_CDA_TRACK_AUDIO 1088
#define MCI_CDA_TRACK_OTHER 1089
#define MCI_NOTIFY_SUCCESSFUL 0x0001
#define MCI_NOTIFY_SUPERSEDED 0x0002
#define MCI_NOTIFY_ABORTED 0x0004
#define MCI_NOTIFY_FAILURE 0x0008
#define MCI_MAKE_TMSF(t, m, s, f) ((DWORD)(((BYTE)(t) | ((WORD)(m) << 8)) | ((DWORD)(BYTE)(s) | ((WORD)(f) << 8)) << 16))
#define MCI_TMSF_TRACK(t) ((BYTE)(t))
typedef struct tagMCI_GENERIC_PARMS { DWORD_PTR dwCallback; } MCI_GENERIC_PARMS;
typedef struct tagMCI_OPEN_PARMSA {
    DWORD_PTR dwCallback;
    MCIDEVICEID wDeviceID;
    LPCSTR lpstrDeviceType, lpstrElementName, lpstrAlias;
} MCI_OPEN_PARMSA, MCI_OPEN_PARMS;
typedef struct tagMCI_PLAY_PARMS { DWORD_PTR dwCallback; DWORD dwFrom, dwTo; } MCI_PLAY_PARMS;
typedef struct tagMCI_STATUS_PARMS { DWORD_PTR dwCallback, dwReturn; DWORD dwItem, dwTrack; } MCI_STATUS_PARMS;
typedef struct tagMCI_SET_PARMS { DWORD_PTR dwCallback; DWORD dwTimeFormat, dwAudio; } MCI_SET_PARMS;
WINMMAPI MCIERROR WINAPI mciSendCommandA(MCIDEVICEID, UINT, DWORD_PTR, DWORD_PTR);
WINMMAPI BOOL WINAPI mciGetErrorStringA(MCIERROR, LPSTR, UINT);
#define mciSendCommand mciSendCommandA
#define mciGetErrorString mciGetErrorStringA
#endif
