/*
 * gamesnd.exe: a Windows program that plays a tone through each of the
 * sound APIs games use, for `make check-sound` to hear.  It is built for
 * x64 (gamesnd.exe) and for 32-bit Windows (gamesnd32.exe, through
 * pe32.c's call layer).  In order, each 0.4 s followed by silence:
 *
 *   1. 330 Hz, waveOut, 11025 Hz 16-bit mono, a callback function
 *   2. 523 Hz on the left only, a DirectSound buffer played once,
 *      22050 Hz 16-bit mono, panned fully left, with a stop notification
 *   3. 659 Hz, DirectSound streaming: a looping 0.1 s buffer at 44100 Hz
 *      16-bit stereo, refilled half by half as notifications come
 *   4. 880 Hz left and 440 Hz right, XAudio2 2.9: a 32000 Hz 16-bit stereo
 *      source of 440 Hz left and 880 Hz right whose output matrix swaps
 *      them, through a submix voice, in four buffers with callbacks
 *   5. 587 Hz, XAudio2 2.7 (CoCreateInstance and Initialize), 44100 Hz
 *      float mono, one buffer
 *   6. 698 Hz, WASAPI: a shared-mode stream in the mix format, fed when
 *      its event says, through IAudioRenderClient
 *
 * It checks what each API says along the way (positions, states,
 * callbacks, padding) and how long a short buffer takes to come back
 * (the latency), prints a line per check ("통과" or "실패") and exits
 * with the number of failures.  The interfaces are called through their
 * tables of functions, in the order of Microsoft's headers.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "crt32.h"

#ifdef _WIN64
#define NAME "gamesnd"
#else
#define NAME "gamesnd32"
#endif

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

typedef long HRESULT;
typedef struct { DWORD a; WORD b, c; BYTE d[8]; } GUID;

/* a method: the n-th function of an interface's table */
#define M(o, n, type) ((type)((*(void ***)(o))[n]))
typedef HRESULT (WINAPI *m_v)(void *);
typedef HRESULT (WINAPI *m_p)(void *, void *);
typedef HRESULT (WINAPI *m_pp)(void *, void *, void *);
typedef HRESULT (WINAPI *m_u)(void *, DWORD);
typedef HRESULT (WINAPI *m_uu)(void *, DWORD, DWORD);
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

#pragma pack(push, 1)
typedef struct {
    WORD wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX;
typedef struct {
    WAVEFORMATEX Format;
    WORD wValidBitsPerSample;
    DWORD dwChannelMask;
    GUID SubFormat;
} WAVEFORMATEXTENSIBLE;
#pragma pack(pop)

static WAVEFORMATEX pcm(int rate, int ch, int bits)
{
    WAVEFORMATEX f = { 1, (WORD)ch, (DWORD)rate, (DWORD)(rate * ch * bits / 8), (WORD)(ch * bits / 8), (WORD)bits, 0 };
    return f;
}

/* a tone's sample n of len, faded in and out over 5 ms */
static float tone_at(double hz, int rate, int n, int len)
{
    float v = 0.5f * sinf((float)(2 * 3.14159265358979 * hz * (double)(n % rate) / rate));
    int fade = rate / 200;
    if (n < fade) v *= (float)n / fade;
    if (len - n < fade) v *= (float)(len - n) / fade;
    return n < len ? v : 0;
}

static short s16(float v) { return (short)(v * 32767.0f); }

/* a tone played, for the host to expect (tools/soundtest.c reads these lines) */
static void played(int left, int right, const char *what)
{
    printf("    소리 %d/%d: %s (%s)\n", left, right, what, NAME);
    fflush(stdout);
}

/* ---- 1. waveOut ---- */

typedef UINT MMRESULT;
typedef struct wavehdr {
    char *lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    ULONG_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct wavehdr *lpNext;
    ULONG_PTR reserved;
} WAVEHDR;
typedef struct { UINT wType; union { DWORD ms, sample, cb; BYTE pad[8]; } u; } MMTIME;
#define WAVE_MAPPER 0xffffffffu
#define CALLBACK_FUNCTION 0x30000
#define WHDR_DONE 1
#define WOM_DONE 0x3BD
#define TIME_BYTES 4
IMP MMRESULT WINAPI waveOutOpen(HANDLE *h, UINT dev, const WAVEFORMATEX *f, ULONG_PTR cb, ULONG_PTR inst, DWORD flags);
IMP MMRESULT WINAPI waveOutPrepareHeader(HANDLE h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutUnprepareHeader(HANDLE h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutWrite(HANDLE h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutClose(HANDLE h);
IMP MMRESULT WINAPI waveOutGetPosition(HANDLE h, MMTIME *t, UINT n);
IMP DWORD WINAPI timeGetTime(void);

static volatile LONG wave_dones;
static ULONG_PTR wave_inst;

static void WINAPI wave_done(HANDLE w, UINT msg, ULONG_PTR inst, ULONG_PTR a, ULONG_PTR b)
{
    if (msg == WOM_DONE && inst == 0x1234) wave_dones++;
    wave_inst = inst;
}

static short wave_buf[11025 * 4 / 10];
static short wave_click[441];               /* 10 ms at 44100 Hz, silent */

static void wave_out(void)
{
    WAVEFORMATEX f = pcm(11025, 1, 16);
    int len = (int)(sizeof wave_buf / sizeof *wave_buf);
    for (int i = 0; i < len; i++) wave_buf[i] = s16(tone_at(330, 11025, i, len));
    HANDLE w = NULL;
    check(waveOutOpen(&w, WAVE_MAPPER, &f, (ULONG_PTR)wave_done, 0x1234, CALLBACK_FUNCTION) == 0 && w,
          "waveOutOpen 11025 Hz 16-bit mono, CALLBACK_FUNCTION");
    if (!w) return;
    WAVEHDR h;
    memset(&h, 0, sizeof h);
    h.lpData = (char *)wave_buf;
    h.dwBufferLength = sizeof wave_buf;
    waveOutPrepareHeader(w, &h, sizeof h);
    double t0 = now_ms();
    check(waveOutWrite(w, &h, sizeof h) == 0, "waveOutWrite");
    played(330, 330, "waveOut 11025 Hz 16-bit mono");
    while (!(h.dwFlags & WHDR_DONE) && now_ms() - t0 < 3000) Sleep(2);
    double took = now_ms() - t0;
    char m[96];
    snprintf(m, sizeof m, "0.4 s of sound came back in %.0f ms", took);
    check(took >= 380 && took < 1200, m);
    Sleep(20);
    check(wave_dones == 1 && wave_inst == 0x1234, "the callback said WOM_DONE once, with its instance");
    MMTIME mt = { TIME_BYTES };
    check(waveOutGetPosition(w, &mt, sizeof mt) == 0 && mt.u.cb == sizeof wave_buf, "waveOutGetPosition: all of it");
    waveOutUnprepareHeader(w, &h, sizeof h);
    waveOutClose(w);
    Sleep(200);

    /* how long a short silent buffer takes to be heard: the latency */
    WAVEFORMATEX g = pcm(44100, 1, 16);
    if (waveOutOpen(&w, WAVE_MAPPER, &g, 0, 0, 0)) return;
    double sum = 0;
    for (int k = 0; k < 5; k++) {
        memset(&h, 0, sizeof h);
        h.lpData = (char *)wave_click;
        h.dwBufferLength = sizeof wave_click;
        waveOutPrepareHeader(w, &h, sizeof h);
        t0 = now_ms();
        waveOutWrite(w, &h, sizeof h);
        while (!(h.dwFlags & WHDR_DONE) && now_ms() - t0 < 1000) Sleep(1);
        sum += now_ms() - t0 - 10;
        waveOutUnprepareHeader(w, &h, sizeof h);
        Sleep(30);
    }
    printf("    %s: 지연 (쓰고 나서 들릴 때까지) %.1f ms\n", NAME, sum / 5);
    check(sum / 5 < 100, "a short buffer is heard within 100 ms");
    waveOutClose(w);
}

/* ---- 2, 3. DirectSound ---- */

typedef struct {
    DWORD dwSize, dwFlags, dwBufferBytes, dwReserved;
    WAVEFORMATEX *lpwfxFormat;
    GUID guid3DAlgorithm;
} DSBUFFERDESC;
typedef struct { DWORD dwOffset; HANDLE hEventNotify; } DSBPOSITIONNOTIFY;
#define DSSCL_PRIORITY 2
#define DSBCAPS_PRIMARYBUFFER 0x1
#define DSBCAPS_CTRLPAN 0x40
#define DSBCAPS_CTRLVOLUME 0x80
#define DSBCAPS_CTRLPOSITIONNOTIFY 0x100
#define DSBCAPS_GETCURRENTPOSITION2 0x10000
#define DSBPLAY_LOOPING 1
#define DSBSTATUS_PLAYING 1
#define DSBLOCK_ENTIREBUFFER 2
#define DSBPN_OFFSETSTOP 0xffffffffu
#define DSERR_CONTROLUNAVAIL ((HRESULT)0x8878001E)
static const GUID IID_IDirectSoundNotify = { 0xb0210783, 0x89cd, 0x11d0, { 0xaf, 0x08, 0x00, 0xa0, 0xc9, 0x25, 0xcd, 0x16 } };
IMP HRESULT WINAPI DirectSoundCreate8(const GUID *dev, void **ds, void *outer);
IMP HRESULT WINAPI DirectSoundEnumerateA(BOOL (WINAPI *cb)(GUID *, const char *, const char *, void *), void *ctx);

/* IDirectSound8 */
enum { DS_CreateSoundBuffer = 3, DS_GetCaps, DS_Duplicate, DS_SetCooperativeLevel };
/* IDirectSoundBuffer8 */
enum { DSB_GetCaps = 3, DSB_GetCurrentPosition, DSB_GetFormat, DSB_GetVolume, DSB_GetPan, DSB_GetFrequency,
       DSB_GetStatus, DSB_Initialize, DSB_Lock, DSB_Play, DSB_SetCurrentPosition, DSB_SetFormat, DSB_SetVolume,
       DSB_SetPan, DSB_SetFrequency, DSB_Stop, DSB_Unlock };
typedef HRESULT (WINAPI *m_lock)(void *, DWORD, DWORD, void **, DWORD *, void **, DWORD *, DWORD);
typedef HRESULT (WINAPI *m_unlock)(void *, void *, DWORD, void *, DWORD);
typedef HRESULT (WINAPI *m_play)(void *, DWORD, DWORD, DWORD);
typedef HRESULT (WINAPI *m_long)(void *, LONG);
typedef HRESULT (WINAPI *m_create)(void *, const DSBUFFERDESC *, void **, void *);
typedef HRESULT (WINAPI *m_coop)(void *, HANDLE, DWORD);
typedef HRESULT (WINAPI *m_getformat)(void *, WAVEFORMATEX *, DWORD, DWORD *);
typedef HRESULT (WINAPI *m_notify)(void *, DWORD, const DSBPOSITIONNOTIFY *);

static int ds_devices;
static BOOL WINAPI ds_enum(GUID *g, const char *desc, const char *mod, void *ctx)
{
    if (desc && desc[0] && ctx == (void *)0x55) ds_devices++;
    return TRUE;
}

static void fill_s16(void *p, DWORD bytes, double hz, int rate, int ch, int *n, int len)
{
    short *s = p;
    for (DWORD i = 0; i < bytes / (2 * (DWORD)ch); i++) {
        short v = s16(tone_at(hz, rate, *n, len));
        for (int c = 0; c < ch; c++) s[i * ch + c] = v;
        (*n)++;
    }
}

static void direct_sound(void)
{
    check(DirectSoundEnumerateA(ds_enum, (void *)0x55) == 0 && ds_devices >= 1, "DirectSoundEnumerateA");
    void *ds = NULL;
    check(DirectSoundCreate8(NULL, &ds, NULL) == 0 && ds, "DirectSoundCreate8");
    if (!ds) return;
    check(M(ds, DS_SetCooperativeLevel, m_coop)(ds, NULL, DSSCL_PRIORITY) == 0, "SetCooperativeLevel");
    DWORD caps[24] = { 96 };
    check(M(ds, DS_GetCaps, m_p)(ds, caps) == 0 && (caps[1] & 0x2) && caps[3] >= 48000, "GetCaps: stereo, up to 48 kHz and more");

    /* the primary buffer's format */
    DSBUFFERDESC d = { sizeof d, DSBCAPS_PRIMARYBUFFER | DSBCAPS_CTRLVOLUME, 0, 0, NULL, { 0 } };
    void *prim = NULL;
    check(M(ds, DS_CreateSoundBuffer, m_create)(ds, &d, &prim, NULL) == 0 && prim, "the primary buffer");
    if (prim) {
        WAVEFORMATEX pf = pcm(44100, 2, 16), got;
        DWORD n = 0;
        check(M(prim, DSB_SetFormat, m_p)(prim, &pf) == 0 &&
                  M(prim, DSB_GetFormat, m_getformat)(prim, &got, sizeof got, &n) == 0 && got.nSamplesPerSec == 44100 &&
                  got.nChannels == 2 && got.wBitsPerSample == 16,
              "SetFormat 44100 Hz 16-bit stereo, read back");
        check(M(prim, DSB_Play, m_play)(prim, 0, 0, DSBPLAY_LOOPING) == 0, "the primary buffer plays");
    }

    /* 2. once, panned left, to a stop notification */
    WAVEFORMATEX f = pcm(22050, 1, 16);
    int len = 22050 * 4 / 10, n = 0;
    DSBUFFERDESC bd = { sizeof bd, DSBCAPS_CTRLPAN | DSBCAPS_CTRLPOSITIONNOTIFY | DSBCAPS_GETCURRENTPOSITION2,
                        (DWORD)len * 2, 0, &f, { 0 } };
    void *b = NULL;
    check(M(ds, DS_CreateSoundBuffer, m_create)(ds, &bd, &b, NULL) == 0 && b, "a 0.4 s buffer, 22050 Hz mono");
    if (!b) return;
    void *p1 = NULL, *p2 = NULL;
    DWORD n1 = 0, n2 = 0;
    check(M(b, DSB_Lock, m_lock)(b, 0, 0, &p1, &n1, &p2, &n2, DSBLOCK_ENTIREBUFFER) == 0 && p1 && n1 == (DWORD)len * 2 &&
              !p2 && !n2,
          "Lock the whole buffer");
    if (p1) fill_s16(p1, n1, 523, 22050, 1, &n, len);
    M(b, DSB_Unlock, m_unlock)(b, p1, n1, p2, n2);
    check(M(b, DSB_SetVolume, m_long)(b, -100) == DSERR_CONTROLUNAVAIL, "no volume control asked for: SetVolume refused");
    check(M(b, DSB_SetPan, m_long)(b, -10000) == 0, "SetPan fully left");
    void *nt = NULL;
    HANDLE stop = CreateEventW(NULL, FALSE, FALSE, NULL);
    check(M(b, 0, m_pp)(b, (void *)&IID_IDirectSoundNotify, &nt) == 0 && nt, "QueryInterface IDirectSoundNotify");
    if (nt) {
        DSBPOSITIONNOTIFY pn = { DSBPN_OFFSETSTOP, stop };
        check(M(nt, 3, m_notify)(nt, 1, &pn) == 0, "SetNotificationPositions: at the stop");
    }
    double t0 = now_ms();
    check(M(b, DSB_Play, m_play)(b, 0, 0, 0) == 0, "Play once");
    played(523, 0, "DirectSound, panned left");
    DWORD play = 0, write = 0, last = 0, status = 0;
    int forward = 1, moved = 0;
    for (;;) {
        M(b, DSB_GetStatus, m_p)(b, &status);
        if (!(status & DSBSTATUS_PLAYING) || now_ms() - t0 > 3000) break;
        M(b, DSB_GetCurrentPosition, m_pp)(b, &play, &write);
        if (play < last) forward = 0;
        if (play > last) moved++;
        last = play;
        Sleep(10);
    }
    double took = now_ms() - t0;
    char m[96];
    snprintf(m, sizeof m, "it played for %.0f ms, the play cursor going forward (%d steps)", took, moved);
    check(took >= 350 && took < 1200 && forward && moved >= 10, m);
    check(WaitForSingleObject(stop, 1000) == 0, "the stop notification came");
    if (nt) RELEASE(nt);
    RELEASE(b);
    Sleep(200);

    /* 3. streaming: a looping 0.1 s buffer, halves refilled as the cursor passes them */
    WAVEFORMATEX s = pcm(44100, 2, 16);
    DWORD size = 4410 * 4, half = size / 2;
    len = 44100 * 4 / 10;
    n = 0;
    DSBUFFERDESC sd = { sizeof sd, DSBCAPS_CTRLPOSITIONNOTIFY | DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_CTRLVOLUME, size, 0,
                        &s, { 0 } };
    check(M(ds, DS_CreateSoundBuffer, m_create)(ds, &sd, &b, NULL) == 0 && b, "a looping 0.1 s buffer, 44100 Hz stereo");
    if (!b) return;
    HANDLE ev[2] = { CreateEventW(NULL, FALSE, FALSE, NULL), CreateEventW(NULL, FALSE, FALSE, NULL) };
    M(b, 0, m_pp)(b, (void *)&IID_IDirectSoundNotify, &nt);
    DSBPOSITIONNOTIFY pn[2] = { { 0, ev[0] }, { half, ev[1] } };
    check(nt && M(nt, 3, m_notify)(nt, 2, pn) == 0, "notifications at 0 and half way");
    M(b, DSB_Lock, m_lock)(b, 0, size, &p1, &n1, &p2, &n2, 0);
    fill_s16(p1, n1, 659, 44100, 2, &n, len);
    M(b, DSB_Unlock, m_unlock)(b, p1, n1, p2, n2);
    M(b, DSB_SetVolume, m_long)(b, 0);
    t0 = now_ms();
    M(b, DSB_Play, m_play)(b, 0, 0, DSBPLAY_LOOPING);
    played(659, 659, "DirectSound streaming");
    int events = 0, quiet = 0;
    while (quiet < 4 && now_ms() - t0 < 4000) {
        DWORD w = WaitForMultipleObjects(2, ev, FALSE, 1000);
        if (w > 1) break;
        events++;
        /* the cursor entered half w: the other half was played, fill it */
        DWORD at = w == 0 ? half : 0;
        M(b, DSB_Lock, m_lock)(b, at, half, &p1, &n1, &p2, &n2, 0);
        fill_s16(p1, n1, 659, 44100, 2, &n, len);
        M(b, DSB_Unlock, m_unlock)(b, p1, n1, p2, n2);
        if (n > len) quiet++;
    }
    M(b, DSB_Stop, m_v)(b);
    took = now_ms() - t0;
    snprintf(m, sizeof m, "%d notifications in %.0f ms of streaming", events, took);
    check(events >= 8 && events <= 14, m);
    M(b, DSB_GetStatus, m_p)(b, &status);
    check(!(status & DSBSTATUS_PLAYING), "Stop: not playing");
    RELEASE(nt);
    RELEASE(b);
    if (prim) RELEASE(prim);
    RELEASE(ds);
    Sleep(200);
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    wave_out();
    direct_sound();
    printf("%s: %d개 통과, %d개 실패\n", NAME, checks - failures, failures);
    exit(failures);
}
