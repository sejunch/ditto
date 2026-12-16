/*
 * wavecheck.exe: a Windows program that plays two tones through winmm's
 * waveOut, the way games do, for `make check-sound` to hear:
 *
 *   1. 784 Hz, 44100 Hz 32-bit float stereo (WAVEFORMATEXTENSIBLE), in
 *      four buffers of 0.1 s with an event the player waits on
 *   2. 392 Hz, 8000 Hz 8-bit mono, in one buffer, with a callback
 *
 * each 0.4 s, followed by 0.2 s of silence.  It checks that every buffer
 * comes back, that playing takes about as long as the sound lasts, and
 * that waveOutGetPosition ends at the bytes written.  On a Ditto without a
 * sound card winmm plays the same in silence, so the checks hold there
 * too.  It prints a line per check ("통과" or "실패") and exits with the
 * number of failures.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

typedef UINT MMRESULT;
#define WAVE_MAPPER 0xffffffffu
#define WAVE_FORMAT_PCM 1
#define WAVE_FORMAT_EXTENSIBLE 0xfffe
#define CALLBACK_FUNCTION 0x30000
#define CALLBACK_EVENT 0x50000
#define WHDR_DONE 1
#define WOM_DONE 0x3BD
#define TIME_BYTES 4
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
    BYTE SubFormat[16];
} WAVEFORMATEXTENSIBLE;
#pragma pack(pop)
typedef struct wavehdr {
    char *lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    ULONG_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct wavehdr *lpNext;
    ULONG_PTR reserved;
} WAVEHDR;
typedef struct { UINT wType; union { DWORD ms, sample, cb; BYTE pad[8]; } u; } MMTIME;
typedef void *HWAVEOUT;

IMP DWORD WINAPI timeGetTime(void);
IMP MMRESULT WINAPI waveOutOpen(HWAVEOUT *h, UINT dev, const WAVEFORMATEX *f, ULONG_PTR cb, ULONG_PTR inst, DWORD flags);
IMP MMRESULT WINAPI waveOutPrepareHeader(HWAVEOUT h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutUnprepareHeader(HWAVEOUT h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutWrite(HWAVEOUT h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutClose(HWAVEOUT h);
IMP MMRESULT WINAPI waveOutGetPosition(HWAVEOUT h, MMTIME *t, UINT n);

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    printf("%s: %s\n", ok ? "통과" : "실패", what);
}

/* KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: 00000003-0000-0010-8000-00aa00389b71 */
static const BYTE float_guid[16] = {3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};

static float tone_f[5][4410 * 2];       /* 0.1 s each, stereo; the last one silence x2 */

static void float_tone(void)
{
    WAVEFORMATEXTENSIBLE f;
    memset(&f, 0, sizeof f);
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = 2;
    f.Format.nSamplesPerSec = 44100;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = 8;
    f.Format.nAvgBytesPerSec = 44100 * 8;
    f.Format.cbSize = 22;
    f.wValidBitsPerSample = 32;
    f.dwChannelMask = 3;
    memcpy(f.SubFormat, float_guid, 16);

    for (int b = 0; b < 4; b++)
        for (int i = 0; i < 4410; i++) {
            int n = b * 4410 + i;
            float v = 0.5f * sinf(2 * 3.14159265f * 784 * n / 44100.0f);
            if (n < 220) v *= n / 220.0f;                       /* 5 ms in */
            if (n > 4 * 4410 - 220) v *= (4 * 4410 - n) / 220.0f;  /* and out */
            tone_f[b][2 * i] = tone_f[b][2 * i + 1] = v;
        }
    /* tone_f[4] stays zero: silence after */

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HWAVEOUT w = NULL;
    MMRESULT r = waveOutOpen(&w, WAVE_MAPPER, &f.Format, (ULONG_PTR)ev, 0, CALLBACK_EVENT);
    check(r == 0 && w, "waveOutOpen 44100 Hz float stereo (WAVEFORMATEXTENSIBLE), CALLBACK_EVENT");
    if (r) return;
    WAVEHDR h[6];
    memset(h, 0, sizeof h);
    for (int i = 0; i < 6; i++) {
        h[i].lpData = (char *)tone_f[i < 4 ? i : 4];
        h[i].dwBufferLength = sizeof tone_f[0];
        waveOutPrepareHeader(w, &h[i], sizeof h[i]);
    }
    DWORD t0 = timeGetTime();
    int ok = 1;
    for (int i = 0; i < 6; i++) ok &= waveOutWrite(w, &h[i], sizeof h[i]) == 0;
    check(ok, "six buffers written: four of the tone, two of silence");
    while (!(h[5].dwFlags & WHDR_DONE) && timeGetTime() - t0 < 5000) WaitForSingleObject(ev, 100);
    DWORD took = timeGetTime() - t0;
    int all = 1;
    for (int i = 0; i < 6; i++) all &= (h[i].dwFlags & WHDR_DONE) != 0;
    check(all, "every buffer came back");
    char msg[96];
    snprintf(msg, sizeof msg, "0.6 s of sound took %lu ms", (unsigned long)took);
    check(took >= 500 && took < 2000, msg);
    MMTIME mt = {TIME_BYTES};
    check(waveOutGetPosition(w, &mt, sizeof mt) == 0 && mt.u.cb == 6 * sizeof tone_f[0],
          "waveOutGetPosition: all the bytes played");
    for (int i = 0; i < 6; i++) waveOutUnprepareHeader(w, &h[i], sizeof h[i]);
    check(waveOutClose(w) == 0, "waveOutClose");
    CloseHandle(ev);
}

static volatile LONG dones;

static void WINAPI on_done(HWAVEOUT w, UINT msg, ULONG_PTR inst, ULONG_PTR a, ULONG_PTR b)
{
    if (msg == WOM_DONE) dones++;
}

static unsigned char tone_8[8000 * 6 / 10];  /* 0.4 s of tone, 0.2 s of silence */

static void byte_tone(void)
{
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 1, 8000, 8000, 1, 8, 0};
    for (int i = 0; i < (int)sizeof tone_8; i++) {
        float v = i < 3200 ? 100 * sinf(2 * 3.14159265f * 392 * i / 8000.0f) : 0;
        if (i < 40) v *= i / 40.0f;
        if (i < 3200 && i > 3160) v *= (3200 - i) / 40.0f;
        tone_8[i] = (unsigned char)(128 + (int)v);
    }
    HWAVEOUT w = NULL;
    MMRESULT r = waveOutOpen(&w, WAVE_MAPPER, &f, (ULONG_PTR)on_done, 0, CALLBACK_FUNCTION);
    check(r == 0 && w, "waveOutOpen 8000 Hz 8-bit mono, CALLBACK_FUNCTION");
    if (r) return;
    WAVEHDR h;
    memset(&h, 0, sizeof h);
    h.lpData = (char *)tone_8;
    h.dwBufferLength = sizeof tone_8;
    waveOutPrepareHeader(w, &h, sizeof h);
    DWORD t0 = timeGetTime();
    check(waveOutWrite(w, &h, sizeof h) == 0, "one buffer written");
    while (!(h.dwFlags & WHDR_DONE) && timeGetTime() - t0 < 5000) Sleep(5);
    DWORD took = timeGetTime() - t0;
    check(dones == 1, "the callback said WOM_DONE once");
    char msg[96];
    snprintf(msg, sizeof msg, "0.6 s of sound took %lu ms", (unsigned long)took);
    check(took >= 500 && took < 2000, msg);
    MMTIME mt = {TIME_BYTES};
    check(waveOutGetPosition(w, &mt, sizeof mt) == 0 && mt.u.cb == sizeof tone_8,
          "waveOutGetPosition: all the bytes played");
    waveOutUnprepareHeader(w, &h, sizeof h);
    check(waveOutClose(w) == 0, "waveOutClose");
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    float_tone();
    byte_tone();
    printf("wavecheck: %d개 통과, %d개 실패\n", checks - failures, failures);
    exit(failures);
}
