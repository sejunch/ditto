/*
 * gameio32.c: game sound and input for 32-bit programs.
 *
 * pe32.c passes a 32-bit program's calls to winrun's 64-bit functions by
 * a signature per function; this file has the signatures of winmm,
 * DirectSound, XAudio2, WASAPI, XInput and DirectInput, and the
 * functions that cannot simply be passed on: those that write a handle
 * or an object back, read structures with pointers in them, or call the
 * program back.  The objects themselves (sound buffers, voices, devices)
 * are the 64-bit ones; a 32-bit program holds a small object below
 * 4 GiB whose vtable is 32-bit stubs into the functions here, and each
 * of those converts its arguments and calls the 64-bit method.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "pe32.h"
#include "w64.h"

#define W __attribute__((ms_abi))

void *h32_alloc(size_t n, int zero);
void h32_free(void *p);

static void *p32(uint64_t v) { return (void *)(uintptr_t)(uint32_t)v; }
static uint64_t sx(uint64_t v) { return (uint64_t)(int64_t)(int32_t)(uint32_t)v; }   /* a handle */

/* ---- winmm ---- */

typedef UINT MMRESULT;
MMRESULT winmm_wave_open(void **out, UINT dev, const void *fmt, uint64_t cb, uint64_t inst, DWORD flags, int abi32);
MMRESULT winmm_wave_prepare(void *h, void *hdr, UINT size, int abi32);
MMRESULT winmm_wave_unprepare(void *h, void *hdr, UINT size, int abi32);
MMRESULT winmm_wave_write(void *h, void *hdr, UINT size, int abi32);
WINAPI UINT winmm_timeSetEvent(UINT delay, UINT resolution, void *cb, uint64_t user, UINT flags);

#define CALLBACK_TYPEMASK 0x70000
#define CALLBACK_WINDOW 0x10000
#define CALLBACK_EVENT 0x50000

static uint32_t W w32_waveOutOpen(uint64_t out, uint64_t dev, uint64_t fmt, uint64_t cb, uint64_t inst, uint64_t flags)
{
    void *h = NULL;
    uint32_t type = (uint32_t)flags & CALLBACK_TYPEMASK;
    if (type == CALLBACK_WINDOW || type == CALLBACK_EVENT) cb = sx(cb);
    else cb = (uint32_t)cb;
    MMRESULT r = winmm_wave_open((uint32_t)out ? &h : NULL, (UINT)dev, p32(fmt), cb, (uint32_t)inst, (DWORD)flags, 1);
    if (!r && (uint32_t)out) *(uint32_t *)p32(out) = (uint32_t)(uintptr_t)h;
    return r;
}

static uint32_t W w32_waveOutPrepareHeader(uint64_t h, uint64_t hdr, uint64_t n)
{
    return winmm_wave_prepare(p32(h), p32(hdr), (UINT)n, 1);
}

static uint32_t W w32_waveOutUnprepareHeader(uint64_t h, uint64_t hdr, uint64_t n)
{
    return winmm_wave_unprepare(p32(h), p32(hdr), (UINT)n, 1);
}

static uint32_t W w32_waveOutWrite(uint64_t h, uint64_t hdr, uint64_t n)
{
    return winmm_wave_write(p32(h), p32(hdr), (UINT)n, 1);
}

/* timeSetEvent: winrun's timer calls a 64-bit bridge, which calls the
 * program's function (an event handle goes as it is) */
#define TIME_CALLBACK_EVENT_SET 0x10
#define TIME_CALLBACK_EVENT_PULSE 0x20

struct tbridge {
    uint32_t fn, user;
};

static WINAPI void timer_bridge(UINT id, UINT msg, uint64_t user, uint64_t a, uint64_t b)
{
    const struct tbridge *t = (const struct tbridge *)(uintptr_t)user;
    uint32_t args[5] = { id, msg, t->user, (uint32_t)a, (uint32_t)b };
    pe32_run32(t->fn, args, 5);
}

static uint32_t W w32_timeSetEvent(uint64_t delay, uint64_t res, uint64_t cb, uint64_t user, uint64_t flags)
{
    if ((uint32_t)flags & (TIME_CALLBACK_EVENT_SET | TIME_CALLBACK_EVENT_PULSE))
        return winmm_timeSetEvent((UINT)delay, (UINT)res, (void *)(uintptr_t)sx(cb), (uint32_t)user, (UINT)flags);
    struct tbridge *t = malloc(sizeof *t);         /* kept: the timer may fire until it is killed */
    if (!t) return 0;
    t->fn = (uint32_t)cb;
    t->user = (uint32_t)user;
    UINT id = winmm_timeSetEvent((UINT)delay, (UINT)res, (void *)timer_bridge, (uint64_t)(uintptr_t)t, (UINT)flags);
    if (!id) free(t);
    return id;
}

/* ---- the table ---- */

static const struct { const char *name, *sig; void *fn; } table[] = {
    /* winmm: time */
    { "timeGetTime", "", NULL },
    { "timeBeginPeriod", "u", NULL },
    { "timeEndPeriod", "u", NULL },
    { "timeGetDevCaps", "pu", NULL },
    { "timeGetSystemTime", "pu", NULL },
    { "timeSetEvent", "uupuu", (void *)w32_timeSetEvent },
    { "timeKillEvent", "u", NULL },
    /* winmm: wave output (MMTIME and the caps hold no pointers) */
    { "waveOutGetNumDevs", "", NULL },
    { "waveOutGetDevCapsA", "upu", NULL },
    { "waveOutGetDevCapsW", "upu", NULL },
    { "waveOutOpen", "pupuuu", (void *)w32_waveOutOpen },
    { "waveOutPrepareHeader", "upu", (void *)w32_waveOutPrepareHeader },
    { "waveOutUnprepareHeader", "upu", (void *)w32_waveOutUnprepareHeader },
    { "waveOutWrite", "upu", (void *)w32_waveOutWrite },
    { "waveOutPause", "u", NULL },
    { "waveOutRestart", "u", NULL },
    { "waveOutReset", "u", NULL },
    { "waveOutBreakLoop", "u", NULL },
    { "waveOutClose", "u", NULL },
    { "waveOutGetPosition", "upu", NULL },
    { "waveOutGetVolume", "up", NULL },
    { "waveOutSetVolume", "uu", NULL },
    { "waveOutGetID", "up", NULL },
    { "waveOutGetPitch", "up", NULL },
    { "waveOutGetPlaybackRate", "up", NULL },
    { "waveOutMessage", "uuuu", NULL },
    { "waveOutGetErrorTextA", "upu", NULL },
    { "waveOutGetErrorTextW", "upu", NULL },
    { "waveInGetNumDevs", "", NULL },
    { "waveInOpen", "pupuuu", NULL },
    { "PlaySoundA", "pmu", NULL },
    { "PlaySoundW", "pmu", NULL },
    { "sndPlaySoundA", "pu", NULL },
    { "sndPlaySoundW", "pu", NULL },
    { "midiOutGetNumDevs", "", NULL },
    { "midiOutOpen", "puuuu", NULL },
    { "mixerGetNumDevs", "", NULL },
    /* winmm: MCI (no CD drive) */
    { "mciSendCommandA", "uuuu", NULL },
    { "mciSendCommandW", "uuuu", NULL },
    { "mciSendStringA", "ppuh", NULL },
    { "mciSendStringW", "ppuh", NULL },
    { "mciGetErrorStringA", "upu", NULL },
    { "mciGetErrorStringW", "upu", NULL },
};

const char *gio32_sig(const char *name, void **fn)
{
    for (size_t i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) {
            if (fn) *fn = table[i].fn;
            return table[i].sig;
        }
    return NULL;
}
