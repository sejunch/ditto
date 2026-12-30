/*
 * gamesnd.exe: a Windows program that plays a tone through each of the
 * sound APIs games use, for `make check-sound` to hear.  It is built for
 * x64 (gamesnd.exe) and for 32-bit Windows (gamesnd32.exe, through
 * pe32.c's call layer).  In order, each 0.4 s followed by silence:
 *
 *   1. 330 Hz, waveOut, 11025 Hz 16-bit mono, a callback function
 *   2. 523 Hz on the left only, a DirectSound buffer played once,
 *      22050 Hz 16-bit mono, panned fully left, with a stop notification
 *   3. 659 Hz, DirectSound streaming: a looping 0.2 s buffer at 44100 Hz
 *      16-bit stereo, refilled half by half as notifications come
 *   4. 880 Hz left and 440 Hz right, XAudio2 2.9: a 32000 Hz 16-bit stereo
 *      source of 440 Hz left and 880 Hz right whose output matrix swaps
 *      them, through a submix voice, in four buffers with callbacks
 *   5. 587 Hz, XAudio2 2.7 (CoCreateInstance and Initialize), 44100 Hz
 *      float mono, one buffer
 *   6. 698 Hz, WASAPI: a shared-mode stream in the mix format, fed when
 *      its event says, through IAudioRenderClient
 *
 * "gamesnd busy" plays one tone instead: 740 Hz through XAudio2 while
 * eight threads spin, a game that keeps every CPU busy (section 7).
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

IMP HMODULE WINAPI LoadLibraryA(const char *);

/* The calling thread's Linux scheduling policy (0 normal, 2 SCHED_RR)
 * and its nice, from Ditto's /proc (C:\proc\TID\stat; a Windows thread
 * id is its Linux one under winrun); -1 if it can't be read. */
static int linux_sched(int *nice)
{
    char path[48], buf[600];
    WCHAR wpath[48];
    snprintf(path, sizeof path, "C:\\proc\\%lu\\stat", (unsigned long)GetCurrentThreadId());
    for (int i = 0; i < 48; i++) wpath[i] = (WCHAR)path[i];
    HANDLE f = CreateFileW(wpath, GENERIC_READ, 7, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    DWORD n = 0;
    BOOL ok = ReadFile(f, buf, sizeof buf - 1, &n, NULL);
    CloseHandle(f);
    if (!ok) return -1;
    buf[n] = 0;
    char *p = NULL;
    for (char *q = buf; *q; q++)
        if (*q == ')') p = q;
    if (!p) return -1;
    /* fields after the name, from the third: nice is the 19th, policy the 41st */
    long field[42] = { 0 };
    int k = 3;
    for (p++; *p && k < 42; k++) {
        while (*p == ' ') p++;
        int neg = *p == '-';
        if (neg) p++;
        long v = 0;
        for (; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
        field[k] = neg ? -v : v;
        while (*p && *p != ' ') p++;
    }
    if (k < 42) return -1;
    *nice = (int)field[19];
    return (int)field[41];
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

    /* 3. streaming: a looping 0.2 s buffer, halves refilled as the cursor passes them */
    WAVEFORMATEX s = pcm(44100, 2, 16);
    DWORD size = 8820 * 4, half = size / 2;
    len = 44100 * 4 / 10;
    n = 0;
    DSBUFFERDESC sd = { sizeof sd, DSBCAPS_CTRLPOSITIONNOTIFY | DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_CTRLVOLUME, size, 0,
                        &s, { 0 } };
    check(M(ds, DS_CreateSoundBuffer, m_create)(ds, &sd, &b, NULL) == 0 && b, "a looping 0.2 s buffer, 44100 Hz stereo");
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
    check(events >= 6 && events <= 12, m);
    M(b, DSB_GetStatus, m_p)(b, &status);
    check(!(status & DSBSTATUS_PLAYING), "Stop: not playing");
    RELEASE(nt);
    RELEASE(b);
    if (prim) RELEASE(prim);
    RELEASE(ds);
    Sleep(200);
}

/* ---- 4, 5. XAudio2 ---- */

#pragma pack(push, 1)
typedef struct {
    DWORD Flags, AudioBytes;
    const BYTE *pAudioData;
    DWORD PlayBegin, PlayLength, LoopBegin, LoopLength, LoopCount;
    void *pContext;
} XAUDIO2_BUFFER;
typedef struct { void *pCurrentBufferContext; DWORD BuffersQueued; ULONGLONG SamplesPlayed; } XAUDIO2_VOICE_STATE;
typedef struct { DWORD Flags; void *pOutputVoice; } XAUDIO2_SEND_DESCRIPTOR;
typedef struct { DWORD SendCount; XAUDIO2_SEND_DESCRIPTOR *pSends; } XAUDIO2_VOICE_SENDS;
#pragma pack(pop)
#define XAUDIO2_END_OF_STREAM 0x40
IMP HRESULT WINAPI XAudio2Create(void **xa, DWORD flags, DWORD processor);
IMP HRESULT WINAPI CoInitializeEx(void *reserved, DWORD flags);

/* IXAudio2 (2.9), and 2.7's three more at the start */
enum { XA_Register = 3, XA_Unregister, XA_CreateSourceVoice, XA_CreateSubmixVoice, XA_CreateMasteringVoice,
       XA_StartEngine };
/* IXAudio2Voice, and IXAudio2SourceVoice after it */
enum { V_GetVoiceDetails = 0, V_SetOutputVoices, V_SetVolume = 12, V_GetVolume, V_SetOutputMatrix = 16,
       V_GetOutputMatrix, V_DestroyVoice, S_Start, S_Stop, S_SubmitSourceBuffer, S_Flush, S_Discontinuity,
       S_ExitLoop, S_GetState };
typedef HRESULT (WINAPI *m_csrc)(void *, void **, const WAVEFORMATEX *, DWORD, float, void *, const XAUDIO2_VOICE_SENDS *, const void *);
typedef HRESULT (WINAPI *m_csub)(void *, void **, DWORD, DWORD, DWORD, DWORD, const XAUDIO2_VOICE_SENDS *, const void *);
typedef HRESULT (WINAPI *m_cmaster)(void *, void **, DWORD, DWORD, DWORD, const WCHAR *, const void *, DWORD);
typedef HRESULT (WINAPI *m_cmaster27)(void *, void **, DWORD, DWORD, DWORD, DWORD, const void *);
typedef HRESULT (WINAPI *m_matrix)(void *, void *, DWORD, DWORD, const float *, DWORD);
typedef void (WINAPI *m_getmatrix)(void *, void *, DWORD, DWORD, float *);
typedef HRESULT (WINAPI *m_submit)(void *, const XAUDIO2_BUFFER *, const void *);
typedef void (WINAPI *m_getstate)(void *, XAUDIO2_VOICE_STATE *, DWORD);
typedef void (WINAPI *m_getstate27)(void *, XAUDIO2_VOICE_STATE *);
typedef HRESULT (WINAPI *m_fu)(void *, float, DWORD);
typedef void (WINAPI *m_vp)(void *, void *);
typedef void (WINAPI *m_vv)(void *);

/* IXAudio2VoiceCallback: what was called, by a voice's own object */
struct vcb {
    void **vt;
    volatile LONG pass_start, pass_end, buf_start, buf_end, loop_end, stream_end, order_ok;
    volatile LONG next_ctx;
    HANDLE done;
};
#define VCB(t) ((struct vcb *)(t))
static void WINAPI c_pass_start(void *t, DWORD bytes) { VCB(t)->pass_start++; }
static void WINAPI c_pass_end(void *t) { VCB(t)->pass_end++; }
static void WINAPI c_stream_end(void *t) { VCB(t)->stream_end++; SetEvent(VCB(t)->done); }
static void WINAPI c_buf_start(void *t, void *ctx)
{
    VCB(t)->buf_start++;
    if ((LONG)(ULONG_PTR)ctx != VCB(t)->next_ctx) VCB(t)->order_ok = 0;
}
static void WINAPI c_buf_end(void *t, void *ctx)
{
    VCB(t)->buf_end++;
    if ((LONG)(ULONG_PTR)ctx != VCB(t)->next_ctx) VCB(t)->order_ok = 0;
    VCB(t)->next_ctx++;
}
static void WINAPI c_loop_end(void *t, void *ctx) { VCB(t)->loop_end++; }
static void WINAPI c_error(void *t, void *ctx, HRESULT h) {}
static void *vcb_vt[] = { (void *)c_pass_start, (void *)c_pass_end, (void *)c_stream_end, (void *)c_buf_start,
                          (void *)c_buf_end, (void *)c_loop_end, (void *)c_error };

/* IXAudio2EngineCallback */
struct ecb { void **vt; volatile LONG passes; };
static void WINAPI e_pass_start(void *t) { ((struct ecb *)t)->passes++; }
static void WINAPI e_pass_end(void *t) {}
static void WINAPI e_error(void *t, HRESULT h) {}
static void *ecb_vt[] = { (void *)e_pass_start, (void *)e_pass_end, (void *)e_error };

static short xa_stereo[32000 * 4 / 10 * 2];
static float xa_mono[44100 * 4 / 10];

static void xaudio2_9(void)
{
    void *xa = NULL;
    check(XAudio2Create(&xa, 0, 1) == 0 && xa, "XAudio2Create (2.9)");
    if (!xa) return;
    struct ecb ec = { ecb_vt, 0 };
    check(M(xa, XA_Register, m_p)(xa, &ec) == 0, "RegisterForCallbacks");
    void *master = NULL, *sub = NULL, *src = NULL;
    check(M(xa, XA_CreateMasteringVoice, m_cmaster)(xa, &master, 0, 0, 0, NULL, NULL, 0) == 0 && master,
          "CreateMasteringVoice");
    if (!master) return;
    DWORD det[4] = { 0 };
    M(master, V_GetVoiceDetails, m_vp)(master, det);
    check(det[2] == 2 && det[3] >= 44100, "the mastering voice: two channels, 44.1 kHz or more");
    check(M(xa, XA_CreateSubmixVoice, m_csub)(xa, &sub, 2, 48000, 0, 0, NULL, NULL) == 0 && sub, "CreateSubmixVoice");
    if (!sub) return;
    XAUDIO2_SEND_DESCRIPTOR sd = { 0, sub };
    XAUDIO2_VOICE_SENDS sends = { 1, &sd };
    WAVEFORMATEX f = pcm(32000, 2, 16);
    struct vcb cb = { vcb_vt, 0, 0, 0, 0, 0, 0, 1, 0, CreateEventW(NULL, FALSE, FALSE, NULL) };
    check(M(xa, XA_CreateSourceVoice, m_csrc)(xa, &src, &f, 0, 2.0f, &cb, &sends, NULL) == 0 && src,
          "CreateSourceVoice 32000 Hz 16-bit stereo, to the submix voice");
    if (!src) return;
    /* 440 Hz left and 880 Hz right, swapped by the matrix */
    int len = 32000 * 4 / 10;
    for (int i = 0; i < len; i++) {
        xa_stereo[2 * i] = s16(tone_at(440, 32000, i, len));
        xa_stereo[2 * i + 1] = s16(tone_at(880, 32000, i, len));
    }
    static const float swap[4] = { 0, 1, 1, 0 };
    float got[4] = { 9, 9, 9, 9 };
    check(M(src, V_SetOutputMatrix, m_matrix)(src, sub, 2, 2, swap, 0) == 0, "SetOutputMatrix: the sides swapped");
    M(src, V_GetOutputMatrix, m_getmatrix)(src, sub, 2, 2, got);
    check(!memcmp(got, swap, sizeof swap), "GetOutputMatrix reads it back");
    check(M(src, V_SetVolume, m_fu)(src, 1.0f, 0) == 0, "SetVolume");
    int ok = 1;
    for (int k = 0; k < 4; k++) {
        XAUDIO2_BUFFER b = { k == 3 ? XAUDIO2_END_OF_STREAM : 0, (DWORD)(len / 4 * 4),
                             (const BYTE *)(xa_stereo + k * (len / 4) * 2), 0, 0, 0, 0, 0, (void *)(ULONG_PTR)k };
        ok &= M(src, S_SubmitSourceBuffer, m_submit)(src, &b, NULL) == 0;
    }
    check(ok, "SubmitSourceBuffer, four buffers");
    XAUDIO2_VOICE_STATE st;
    M(src, S_GetState, m_getstate)(src, &st, 0);
    check(st.BuffersQueued == 4 && st.SamplesPlayed == 0 && st.pCurrentBufferContext == 0, "GetState before Start");
    double t0 = now_ms();
    check(M(src, S_Start, m_uu)(src, 0, 0) == 0, "Start");
    played(880, 440, "XAudio2 2.9, through a submix voice, sides swapped");
    check(WaitForSingleObject(cb.done, 3000) == 0, "OnStreamEnd");
    double took = now_ms() - t0;
    char m[128];
    snprintf(m, sizeof m, "0.4 s of buffers played out in %.0f ms", took);
    check(took >= 340 && took < 1000, m);
    Sleep(30);
    M(src, S_GetState, m_getstate)(src, &st, 0);
    snprintf(m, sizeof m, "GetState: none queued, %u samples played", (unsigned)st.SamplesPlayed);
    check(st.BuffersQueued == 0 && st.SamplesPlayed == (ULONGLONG)(len / 4 * 4), m);
    snprintf(m, sizeof m, "callbacks: %d buffer starts, %d ends, in order; %d passes", (int)cb.buf_start,
             (int)cb.buf_end, (int)cb.pass_start);
    check(cb.buf_start == 4 && cb.buf_end == 4 && cb.order_ok && cb.stream_end == 1 && cb.pass_start >= 40 &&
              cb.pass_end >= 40,
          m);
    check(ec.passes >= cb.pass_start, "the engine's callback: a pass start for each pass");
    M(src, S_Stop, m_uu)(src, 0, 0);
    M(src, V_DestroyVoice, m_vv)(src);
    M(sub, V_DestroyVoice, m_vv)(sub);
    M(master, V_DestroyVoice, m_vv)(master);
    M(xa, XA_Unregister, m_vp)(xa, &ec);
    RELEASE(xa);
    Sleep(200);
}

static const GUID CLSID_XAudio27 = { 0x5a508685, 0xa254, 0x4fba, { 0x9b, 0x82, 0x9a, 0x24, 0xb0, 0x03, 0x06, 0xaf } };
static const GUID IID_IXAudio27 = { 0x8bcf1f58, 0x9fe7, 0x4583, { 0x8a, 0xc6, 0xe2, 0xad, 0xc4, 0x65, 0xc8, 0xbb } };

static void xaudio2_7(void)
{
    void *xa = NULL;
    CoInitializeEx(NULL, 0);
    check(CoCreateInstance(&CLSID_XAudio27, NULL, 1, &IID_IXAudio27, &xa) == 0 && xa, "CoCreateInstance XAudio2 2.7");
    if (!xa) return;
    DWORD n = 0;
    check(M(xa, 3, m_p)(xa, &n) == 0 && n == 1, "GetDeviceCount");
    check(M(xa, 5, m_uu)(xa, 0, 1) == 0, "Initialize");
    void *master = NULL, *src = NULL;
    check(M(xa, XA_CreateMasteringVoice + 3, m_cmaster27)(xa, &master, 0, 0, 0, 0, NULL) == 0 && master,
          "CreateMasteringVoice (2.7)");
    if (!master) return;
    WAVEFORMATEX f = { 3, 1, 44100, 44100 * 4, 4, 32, 0 };
    check(M(xa, XA_CreateSourceVoice + 3, m_csrc)(xa, &src, &f, 0, 2.0f, NULL, NULL, NULL) == 0 && src,
          "CreateSourceVoice 44100 Hz float mono");
    if (!src) return;
    int len = (int)(sizeof xa_mono / sizeof *xa_mono);
    for (int i = 0; i < len; i++) xa_mono[i] = tone_at(587, 44100, i, len);
    XAUDIO2_BUFFER b = { XAUDIO2_END_OF_STREAM, sizeof xa_mono, (const BYTE *)xa_mono, 0, 0, 0, 0, 0, NULL };
    check(M(src, S_SubmitSourceBuffer, m_submit)(src, &b, NULL) == 0, "SubmitSourceBuffer");
    M(master, V_SetVolume, m_fu)(master, 1.0f, 0);
    double t0 = now_ms();
    M(src, S_Start, m_uu)(src, 0, 0);
    played(587, 587, "XAudio2 2.7");
    XAUDIO2_VOICE_STATE st = { 0 };
    do {
        Sleep(5);
        M(src, S_GetState, m_getstate27)(src, &st);
    } while (st.BuffersQueued && now_ms() - t0 < 3000);
    double took = now_ms() - t0;
    char m[96];
    snprintf(m, sizeof m, "GetState (2.7): played out in %.0f ms, %u samples", took, (unsigned)st.SamplesPlayed);
    check(!st.BuffersQueued && took >= 340 && took < 1000 && st.SamplesPlayed == (ULONGLONG)len, m);
    Sleep(50);
    M(src, V_DestroyVoice, m_vv)(src);
    M(master, V_DestroyVoice, m_vv)(master);
    RELEASE(xa);
    Sleep(200);
}

/* ---- 6. WASAPI ---- */

static const GUID CLSID_MMDeviceEnumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const GUID IID_IMMDeviceEnumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const GUID IID_IAudioClient = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const GUID IID_IAudioRenderClient = { 0xf294acfc, 0x3146, 0x4483, { 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2 } };
static const GUID IID_IAudioClock = { 0xcd63314f, 0x3fba, 0x4a1b, { 0x81, 0x2c, 0xef, 0x96, 0x35, 0x87, 0x28, 0xe7 } };
static const GUID PKEY_Device_FriendlyName = { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } };
typedef struct { GUID fmtid; DWORD pid; } PROPERTYKEY;
typedef struct { WORD vt, r1, r2, r3; union { WCHAR *pwszVal; ULONGLONG pad[2]; } u; } PROPVARIANT;
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x40000
typedef HRESULT (WINAPI *m_default)(void *, DWORD, DWORD, void **);
typedef HRESULT (WINAPI *m_activate)(void *, const GUID *, DWORD, void *, void **);
typedef HRESULT (WINAPI *m_init)(void *, DWORD, DWORD, LONGLONG, LONGLONG, const void *, const GUID *);
typedef HRESULT (WINAPI *m_getbuf)(void *, DWORD, BYTE **);
typedef HRESULT (WINAPI *m_getprop)(void *, const PROPERTYKEY *, PROPVARIANT *);
typedef HRESULT (WINAPI *m_props)(void *, DWORD, void **);
typedef HRESULT (WINAPI *m_period)(void *, LONGLONG *, LONGLONG *);
/* IAudioClient */
enum { AC_Initialize = 3, AC_GetBufferSize, AC_GetStreamLatency, AC_GetCurrentPadding, AC_IsFormatSupported,
       AC_GetMixFormat, AC_GetDevicePeriod, AC_Start, AC_Stop, AC_Reset, AC_SetEventHandle, AC_GetService };

static void wasapi(void)
{
    void *en = NULL, *dev = NULL, *ac = NULL, *rc = NULL, *clk = NULL, *ps = NULL;
    CoInitializeEx(NULL, 0);
    check(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, 1, &IID_IMMDeviceEnumerator, &en) == 0 && en,
          "CoCreateInstance MMDeviceEnumerator");
    if (!en) return;
    check(M(en, 4, m_default)(en, 0, 0, &dev) == 0 && dev, "GetDefaultAudioEndpoint (eRender, eConsole)");
    if (!dev) return;
    void *cap = NULL;
    check(M(en, 4, m_default)(en, 1, 0, &cap) != 0 && !cap, "no capture endpoint");
    WCHAR *id = NULL;
    check(M(dev, 5, m_p)(dev, &id) == 0 && id && id[0] == '{', "IMMDevice::GetId");
    if (id) CoTaskMemFree(id);
    if (M(dev, 4, m_props)(dev, 0, &ps) == 0 && ps) {
        PROPERTYKEY k = { PKEY_Device_FriendlyName, 14 };
        PROPVARIANT v;
        memset(&v, 0, sizeof v);
        check(M(ps, 5, m_getprop)(ps, &k, &v) == 0 && v.vt == 31 && v.u.pwszVal && v.u.pwszVal[0],
              "the device's friendly name");
        if (v.vt == 31) CoTaskMemFree(v.u.pwszVal);
        RELEASE(ps);
    }
    check(M(dev, 3, m_activate)(dev, &IID_IAudioClient, 0x17, NULL, &ac) == 0 && ac, "Activate IAudioClient");
    if (!ac) return;
    WAVEFORMATEXTENSIBLE *mf = NULL;
    check(M(ac, AC_GetMixFormat, m_p)(ac, &mf) == 0 && mf && mf->Format.nChannels == 2 &&
              mf->Format.wBitsPerSample == 32 && mf->Format.nSamplesPerSec >= 44100,
          "GetMixFormat: 32-bit stereo");
    if (!mf) return;
    LONGLONG def = 0, min = 0;
    check(M(ac, AC_GetDevicePeriod, m_period)(ac, &def, &min) == 0 && def >= min && min > 0, "GetDevicePeriod");
    check(M(ac, AC_Initialize, m_init)(ac, 0, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, mf, NULL) == 0,
          "Initialize, shared, event-driven, in the mix format");
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    check(M(ac, AC_SetEventHandle, m_p)(ac, ev) == 0, "SetEventHandle");
    DWORD frames = 0, pad = 0;
    M(ac, AC_GetBufferSize, m_p)(ac, &frames);
    check(frames > 0 && frames < mf->Format.nSamplesPerSec, "GetBufferSize");
    check(M(ac, AC_GetService, m_pp)(ac, (void *)&IID_IAudioRenderClient, &rc) == 0 && rc, "GetService IAudioRenderClient");
    M(ac, AC_GetService, m_pp)(ac, (void *)&IID_IAudioClock, &clk);
    if (!rc) return;
    int rate = (int)mf->Format.nSamplesPerSec, len = rate * 4 / 10, n = 0, writes = 0;
    BYTE *data = NULL;
    /* prefill, start, then fill what was played each time the event comes */
    double t0 = now_ms(), t_end = 0;
    int started = 0, ok = 1;
    while (now_ms() - t0 < 4000) {
        M(ac, AC_GetCurrentPadding, m_p)(ac, &pad);
        if (n >= len + rate / 10) {             /* 0.1 s of silence after it, then until played out */
            if (!pad) break;
        } else {
            DWORD room = frames - pad;
            if (room && M(rc, 3, m_getbuf)(rc, room, &data) == 0 && data) {
                float *f = (float *)data;
                for (DWORD i = 0; i < room; i++) f[2 * i] = f[2 * i + 1] = tone_at(698, rate, n++, len);
                ok &= M(rc, 4, m_uu)(rc, room, 0) == 0;
                writes++;
            }
        }
        if (!started) {
            check(M(ac, AC_Start, m_v)(ac) == 0, "Start");
            played(698, 698, "WASAPI shared mode, event-driven");
            started = 1;
            t0 = now_ms();
        }
        if (WaitForSingleObject(ev, 1000) != 0) {
            ok = 0;
            break;
        }
    }
    t_end = now_ms() - t0;
    char m[128];
    snprintf(m, sizeof m, "%d writes through IAudioRenderClient, played out in %.0f ms", writes, t_end);
    check(ok && writes >= 20 && t_end >= 450 && t_end < 1500, m);
    if (clk) {
        ULONGLONG freq = 0, pos = 0, qpc = 0;
        M(clk, 3, m_p)(clk, &freq);
        Sleep(60);
        M(clk, 4, m_pp)(clk, &pos, &qpc);
        double secs = freq ? (double)pos / (double)freq : 0;
        snprintf(m, sizeof m, "IAudioClock: %.3f s heard of %.3f s written", secs, (double)n / rate);
        check(secs > (double)n / rate - 0.03 && secs <= (double)n / rate + 0.001, m);
        RELEASE(clk);
    }
    LONGLONG lat = 0;
    M(ac, AC_GetStreamLatency, m_p)(ac, &lat);
    printf("    %s: WASAPI 지연 %.1f ms, 버퍼 %.1f ms\n", NAME, lat / 10000.0, frames * 1000.0 / rate);
    check(M(ac, AC_Stop, m_v)(ac) == 0, "Stop");
    CoTaskMemFree(mf);
    RELEASE(rc);
    RELEASE(ac);
    RELEASE(dev);
    RELEASE(en);
}

/* ---- 7. a busy game: a tone while every CPU spins ----
 *
 * A game's threads often keep every CPU busy (a render loop that never
 * sleeps), and its sound must still come out whole: the mixer behind
 * every API has to get the CPU whenever the card wants more.  "gamesnd
 * busy" plays only this: 740 Hz through XAudio2 2.9, 48000 Hz float mono
 * in eight buffers of 50 ms queued at once, while eight threads at the
 * normal priority spin in a tight loop until it has played out.  Half
 * of them are at THREAD_PRIORITY_LOWEST and must get less of the CPU. */

static volatile LONG spin_stop, spinning;
static volatile double spin_sink;
static volatile ULONGLONG spin_n[8];

static DWORD WINAPI spinner(void *arg)
{
    double x = 1.0 + (double)(ULONG_PTR)arg;
    __atomic_add_fetch(&spinning, 1, __ATOMIC_SEQ_CST);
    int me = (int)(ULONG_PTR)arg;
    while (!spin_stop) {
        for (int i = 0; i < 1000; i++) x = x * 1.0000001 + 0.5;
        spin_n[me]++;
    }
    spin_sink = x;
    __atomic_sub_fetch(&spinning, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static float busy_mono[48000 * 4 / 10];

static void busy_tone(void)
{
    void *xa = NULL;
    check(XAudio2Create(&xa, 0, 1) == 0 && xa, "XAudio2Create (busy)");
    if (!xa) return;
    void *master = NULL, *src = NULL;
    check(M(xa, XA_CreateMasteringVoice, m_cmaster)(xa, &master, 0, 0, 0, NULL, NULL, 0) == 0 && master,
          "CreateMasteringVoice (busy)");
    if (!master) return;
    WAVEFORMATEX f = { 3, 1, 48000, 48000 * 4, 4, 32, 0 };
    struct vcb cb = { vcb_vt, 0, 0, 0, 0, 0, 0, 1, 0, CreateEventW(NULL, FALSE, FALSE, NULL) };
    check(M(xa, XA_CreateSourceVoice, m_csrc)(xa, &src, &f, 0, 2.0f, &cb, NULL, NULL) == 0 && src,
          "CreateSourceVoice 48000 Hz float mono (busy)");
    if (!src) return;
    int len = (int)(sizeof busy_mono / sizeof *busy_mono), part = len / 8;
    for (int i = 0; i < len; i++) busy_mono[i] = tone_at(740, 48000, i, len);
    int ok = 1;
    for (int k = 0; k < 8; k++) {
        XAUDIO2_BUFFER b = { k == 7 ? XAUDIO2_END_OF_STREAM : 0, (DWORD)(part * 4),
                             (const BYTE *)(busy_mono + k * part), 0, 0, 0, 0, 0, (void *)(ULONG_PTR)k };
        ok &= M(src, S_SubmitSourceBuffer, m_submit)(src, &b, NULL) == 0;
    }
    check(ok, "SubmitSourceBuffer, eight buffers of 50 ms");
    HANDLE th[8];
    spin_stop = 0;
    for (int i = 0; i < 8; i++) th[i] = CreateThread(NULL, 0, spinner, (void *)(ULONG_PTR)i, 0, NULL);
    while (__atomic_load_n(&spinning, __ATOMIC_SEQ_CST) < 8) Sleep(1);
    int prio_ok = 1;
    for (int i = 0; i < 4; i++) prio_ok &= th[i] && SetThreadPriority(th[i], -2) && GetThreadPriority(th[i]) == -2;
    check(prio_ok, "SetThreadPriority LOWEST on four of them, GetThreadPriority reads it");
    for (int i = 0; i < 8; i++) spin_n[i] = 0;
    Sleep(100);                     /* every spinner well under way */
    double t0 = now_ms();
    check(M(src, S_Start, m_uu)(src, 0, 0) == 0, "Start, with eight threads spinning");
    played(740, 740, "XAudio2 2.9 while eight threads spin");
    check(WaitForSingleObject(cb.done, 5000) == 0, "OnStreamEnd, with eight threads spinning");
    double took = now_ms() - t0;
    spin_stop = 1;
    for (int i = 0; i < 8; i++)
        if (th[i]) {
            WaitForSingleObject(th[i], 5000);
            CloseHandle(th[i]);
        }
    char m[128];
    snprintf(m, sizeof m, "0.4 s played out in %.0f ms with every CPU busy", took);
    check(took >= 340 && took < 1000, m);
    double lo = 0, hi = 0;
    for (int i = 0; i < 8; i++) *(i < 4 ? &lo : &hi) += (double)spin_n[i];
    snprintf(m, sizeof m, "the normal threads got %.1f times what the lowest ones did", lo > 0 ? hi / lo : 0.0);
    check(lo > 0 && hi > 1.4 * lo, m);    /* 3 by the weights; about 2 measured over this short time */
    printf("    %s: 바쁜 스레드 중 보통 우선순위가 LOWEST의 %.1f배를 돌았음\n", NAME, lo > 0 ? hi / lo : 0.0);

    /* the values, and that they come back */
    HANDLE me = GetCurrentThread();
    check(GetThreadPriority(me) == 0 && !SetThreadPriority(me, 7) && GetLastError() == 87,
          "GetThreadPriority 0, SetThreadPriority 7 is ERROR_INVALID_PARAMETER");
    check(SetThreadPriority(me, 15) && GetThreadPriority(me) == 15 && SetThreadPriority(me, 0) &&
              GetThreadPriority(me) == 0,
          "THREAD_PRIORITY_TIME_CRITICAL and back");
    check(GetPriorityClass(GetCurrentProcess()) == 0x20 && SetPriorityClass(GetCurrentProcess(), 0x80) &&
              GetPriorityClass(GetCurrentProcess()) == 0x80 && SetPriorityClass(GetCurrentProcess(), 0x20),
          "SetPriorityClass HIGH_PRIORITY_CLASS and back");

    /* What they are on Linux (this runs as root, which may have real
     * time).  TIME_CRITICAL in a normal or high class is level 15, still
     * a dynamic level on Windows: a nice value here, never real time, so a
     * spinning one cannot take 95% of a CPU from the desktop.  The realtime
     * class and MMCSS's audio tasks are real time; its other tasks are not. */
    int nice = 99, pol;
    SetThreadPriority(me, 15);
    pol = linux_sched(&nice);
    check(pol == 0 && nice == -15, "TIME_CRITICAL in NORMAL_PRIORITY_CLASS is nice -15, not SCHED_RR");
    SetPriorityClass(GetCurrentProcess(), 0x80);
    pol = linux_sched(&nice);
    check(pol == 0 && nice == -15, "TIME_CRITICAL in HIGH_PRIORITY_CLASS is nice -15, not SCHED_RR");
    SetPriorityClass(GetCurrentProcess(), 0x100);
    pol = linux_sched(&nice);
    check(pol == 2, "TIME_CRITICAL in REALTIME_PRIORITY_CLASS is SCHED_RR");
    SetPriorityClass(GetCurrentProcess(), 0x20);
    SetThreadPriority(me, 0);
    pol = linux_sched(&nice);
    check(pol == 0 && nice == 0, "back to a normal thread: SCHED_OTHER, nice 0");
    HMODULE avrt = LoadLibraryA("avrt.dll");
    HANDLE(WINAPI *av_set)(const char *, DWORD *) =
        avrt ? (HANDLE(WINAPI *)(const char *, DWORD *))GetProcAddress(avrt, "AvSetMmThreadCharacteristicsA") : NULL;
    BOOL(WINAPI *av_revert)(HANDLE) =
        avrt ? (BOOL(WINAPI *)(HANDLE))GetProcAddress(avrt, "AvRevertMmThreadCharacteristics") : NULL;
    check(av_set && av_revert, "avrt.dll AvSetMmThreadCharacteristicsA, AvRevertMmThreadCharacteristics");
    if (av_set && av_revert) {
        DWORD idx = 0;
        HANDLE mm = av_set("Games", &idx);
        pol = linux_sched(&nice);
        check(mm && pol == 0 && nice == -15, "MMCSS \"Games\" is nice -15, not SCHED_RR");
        av_revert(mm);
        mm = av_set("Pro Audio", &idx);
        pol = linux_sched(&nice);
        check(mm && pol == 2, "MMCSS \"Pro Audio\" is SCHED_RR");
        av_revert(mm);
        pol = linux_sched(&nice);
        check(pol == 0 && nice == 0, "AvRevertMmThreadCharacteristics: SCHED_OTHER, nice 0 again");
    }
    Sleep(30);
    M(src, S_Stop, m_uu)(src, 0, 0);
    M(src, V_DestroyVoice, m_vv)(src);
    M(master, V_DestroyVoice, m_vv)(master);
    RELEASE(xa);
    Sleep(200);
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    if (argc > 1 && !strcmp(argv[1], "busy")) busy_tone();
    else {
        wave_out();
        direct_sound();
        xaudio2_9();
        xaudio2_7();
        wasapi();
    }
    printf("%s: %d개 통과, %d개 실패\n", NAME, checks - failures, failures);
    exit(failures);
}
