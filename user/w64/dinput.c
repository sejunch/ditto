/*
 * dinput.c: DirectInput (dinput8.dll's DirectInput8Create, dinput.dll's
 * DirectInputCreate and DirectInputCreateEx, and CoCreateInstance): the
 * system keyboard and mouse, and a joystick for each pad pads.c finds.
 *
 * The keyboard's keys and the mouse's movements come from the window
 * code (gui.c: dinput_key, dinput_mouse) as the window system passes
 * them; the pads are read when a program asks (GetDeviceState, Poll,
 * GetDeviceData).  A device's objects are those of DIJOYSTATE2, DIMOUSESTATE2
 * and the 256 keys; SetDataFormat matches a program's data format to them
 * (by type, instance and GUID, as DirectInput does), so c_dfDIKeyboard,
 * c_dfDIMouse(2), c_dfDIJoystick(2) and formats of a program's own all
 * work, for GetDeviceState and for the buffer of GetDeviceData.  An
 * exclusive mouse locks the pointer (gui_mouse_lock): only movements come.
 * Joystick axes are scaled to their DIPROP_RANGE (0..65535 at first).
 *
 * The same tables serve DirectInput 3-7 and 8, A and W (only the strings
 * differ).  For 32-bit programs (w64_low_dibs) the structures with
 * pointers (DIDATAFORMAT, DIDEVICEOBJECTDATA) are read in their layout
 * here, callbacks are called as 32-bit code, and what is passed to them
 * is below 4 GiB.  No force feedback, and no action maps.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio.h"
#include "com.h"
#include "gameinput.h"
#include "pe32.h"
#include "w64.h"

WINAPI BOOL k32_SetEvent(HANDLE h);

#define DI_OK 0
#define DI_NOEFFECT 1
#define DI_BUFFEROVERFLOW 1
#define DIERR_INVALIDPARAM E_INVALIDARG
#define DIERR_NOTINITIALIZED ((HRESULT)0x80070015)
#define DIERR_ACQUIRED ((HRESULT)0x800700AA)
#define DIERR_NOTACQUIRED ((HRESULT)0x8007000C)
#define DIERR_DEVICENOTREG REGDB_E_CLASSNOTREG
#define DIERR_OBJECTNOTFOUND ((HRESULT)0x80070002)
#define DIERR_UNSUPPORTED E_NOTIMPL
#define DIERR_INPUTLOST ((HRESULT)0x8007001E)

#define DIDFT_RELAXIS 0x1
#define DIDFT_ABSAXIS 0x2
#define DIDFT_AXIS 0x3
#define DIDFT_PSHBUTTON 0x4
#define DIDFT_TGLBUTTON 0x8
#define DIDFT_BUTTON 0xC
#define DIDFT_POV 0x10
#define DIDFT_ANYINSTANCE 0xFFFF00
#define DIDFT_OPTIONAL 0x80000000u
#define DIDF_ABSAXIS 1
#define DIPH_DEVICE 0
#define DIPH_BYOFFSET 1
#define DIPH_BYID 2
#define DISCL_EXCLUSIVE 1
#define DIGDD_PEEK 1
#define DIEDFL_ATTACHEDONLY 1

#define G(a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
#define DIG(a, b, c) G(a, b, c, 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00)
static const struct guid GUID_XAxis = DIG(0xa36d02e0, 0xc9f3, 0x11cf), GUID_YAxis = DIG(0xa36d02e1, 0xc9f3, 0x11cf),
                         GUID_ZAxis = DIG(0xa36d02e2, 0xc9f3, 0x11cf), GUID_RxAxis = DIG(0xa36d02f4, 0xc9f3, 0x11cf),
                         GUID_RyAxis = DIG(0xa36d02f5, 0xc9f3, 0x11cf), GUID_RzAxis = DIG(0xa36d02e3, 0xc9f3, 0x11cf),
                         GUID_Slider = DIG(0xa36d02e4, 0xc9f3, 0x11cf), GUID_Button = DIG(0xa36d02f0, 0xc9f3, 0x11cf),
                         GUID_Key = DIG(0x55728220, 0xd33c, 0x11cf), GUID_POV = DIG(0xa36d02f2, 0xc9f3, 0x11cf),
                         GUID_SysMouse = DIG(0x6f1d2b60, 0xd5a0, 0x11cf), GUID_SysKeyboard = DIG(0x6f1d2b61, 0xd5a0, 0x11cf),
                         GUID_Joystick = DIG(0x6f1d2b70, 0xd5a0, 0x11cf);
static const struct guid IID_IDirectInput8A = G(0xbf798030, 0x483a, 0x4da2, 0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00);
static const struct guid IID_IDirectInput8W = G(0xbf798031, 0x483a, 0x4da2, 0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00);
static const struct guid IID_IDirectInput7A = G(0x9a4cb684, 0x236d, 0x11d3, 0x8e, 0x9d, 0x00, 0xc0, 0x4f, 0x68, 0x44, 0xae);
static const struct guid IID_IDirectInput7W = G(0x9a4cb685, 0x236d, 0x11d3, 0x8e, 0x9d, 0x00, 0xc0, 0x4f, 0x68, 0x44, 0xae);
static const struct guid IID_IDirectInputA = DIG(0x89521360, 0xaa8a, 0x11cf), IID_IDirectInputW = DIG(0x89521361, 0xaa8a, 0x11cf);
static const struct guid IID_IDirectInput2A = DIG(0x5944e662, 0xaa8a, 0x11cf), IID_IDirectInput2W = DIG(0x5944e663, 0xaa8a, 0x11cf);
static const struct guid IID_IDirectInputDevice8A = G(0x54d41080, 0xdc15, 0x4833, 0xa4, 0x1b, 0x74, 0x8f, 0x73, 0xa3, 0x81, 0x79);
static const struct guid IID_IDirectInputDevice8W = G(0x54d41081, 0xdc15, 0x4833, 0xa4, 0x1b, 0x74, 0x8f, 0x73, 0xa3, 0x81, 0x79);
static const struct guid IID_IDirectInputDevice7A = G(0x57d7c6bc, 0x2356, 0x11d3, 0x8e, 0x9d, 0x00, 0xc0, 0x4f, 0x68, 0x44, 0xae);
static const struct guid IID_IDirectInputDevice7W = G(0x57d7c6bd, 0x2356, 0x11d3, 0x8e, 0x9d, 0x00, 0xc0, 0x4f, 0x68, 0x44, 0xae);
static const struct guid IID_IDirectInputDeviceA = DIG(0x5944e680, 0xc92e, 0x11cf), IID_IDirectInputDeviceW = DIG(0x5944e681, 0xc92e, 0x11cf);
static const struct guid IID_IDirectInputDevice2A = DIG(0x5944e682, 0xc92e, 0x11cf), IID_IDirectInputDevice2W = DIG(0x5944e683, 0xc92e, 0x11cf);
static const struct guid CLSID_DirectInput = DIG(0x25e609e0, 0xb259, 0x11cf), CLSID_DirectInput8 = DIG(0x25e609e4, 0xb259, 0x11cf),
                         CLSID_DirectInputDevice8 = DIG(0x25e609e5, 0xb259, 0x11cf);

enum { KEYBOARD, MOUSE, JOYSTICK };

/* an object of a device: its kind (DIDFT_*), instance, type GUID, place in the native state */
struct diobj {
    uint32_t type;
    int inst;
    const struct guid *guid;
    uint32_t native;                /* offset in DIJOYSTATE2 / DIMOUSESTATE2 / the keys */
    const char *name;
};

#define NOBJ 300
#define NBUF_MAX 4096

struct dievent { uint32_t ofs, data, time, seq; };

struct didev {
    struct comobj com;              /* IDirectInputDevice8 (A or W) */
    int kind, wide, ver, pad;       /* pad: pads.c's slot for a joystick */
    pthread_mutex_t lock;
    struct diobj obj[NOBJ];
    int nobj;
    /* the program's data format: for each object its offset (-1: not in it) */
    int32_t fofs[NOBJ];
    uint32_t fsize, fflags;
    int formatted, acquired;
    uint32_t coop;
    HANDLE event;
    /* the state */
    uint8_t keys[256];
    int32_t mouse[3], mouse_abs[3];
    uint8_t mbuttons[8];
    struct pad_state ps;
    int32_t range[8][2];            /* joystick axes: DIPROP_RANGE */
    uint32_t deadzone[8], saturation[8];
    /* the buffer (DIPROP_BUFFERSIZE) */
    struct dievent *buf;
    unsigned bufsize, head, tail;
    int overflow;
    struct didev *next;
};

static pthread_mutex_t devs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct didev *devices;       /* keyboards and mice, for gui.c's events */
static uint32_t sequence;

static uint32_t ms_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* a callback of the program: 32-bit code for a 32-bit program */
static BOOL call_cb(void *cb, const void *a, void *ref)
{
    if (w64_low_dibs) {
        uint32_t args[2] = { (uint32_t)(uintptr_t)a, (uint32_t)(uintptr_t)ref };
        return pe32_run32((uint32_t)(uintptr_t)cb, args, 2) != 0;
    }
    return ((BOOL (WINAPI *)(const void *, void *))cb)(a, ref);
}

static void put_null(void **out)
{
    if (!out) return;
    if (w64_low_dibs) *(uint32_t *)out = 0;
    else *out = NULL;
}

/* ---- the objects of each kind ---- */

static const char *const key_names[256] = {
    [1] = "Esc", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=", "Backspace", "Tab", "Q", "W", "E", "R", "T",
    "Y", "U", "I", "O", "P", "[", "]", "Enter", "Ctrl", "A", "S", "D", "F", "G", "H", "J", "K", "L", ";", "'", "`",
    "Shift", "\\", "Z", "X", "C", "V", "B", "N", "M", ",", ".", "/", "Right Shift", "Num *", "Alt", "Space",
    "Caps Lock", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "Num Lock", "Scroll Lock", "Num 7",
    "Num 8", "Num 9", "Num -", "Num 4", "Num 5", "Num 6", "Num +", "Num 1", "Num 2", "Num 3", "Num 0", "Num Del",
    [0x56] = "\\", "F11", "F12", [0x9c] = "Num Enter", "Right Ctrl", [0xb5] = "Num /", [0xb7] = "Prnt Scrn",
    "Right Alt", [0xc5] = "Pause", [0xc7] = "Home", "Up", "Page Up", [0xcb] = "Left", [0xcd] = "Right",
    [0xcf] = "End", "Down", "Page Down", "Insert", "Delete", [0xdb] = "Left Windows", "Right Windows", "Application",
};

static void add_obj(struct didev *d, uint32_t type, int inst, const struct guid *g, uint32_t native, const char *name)
{
    if (d->nobj < NOBJ) d->obj[d->nobj++] = (struct diobj){ type, inst, g, native, name };
}

static void make_objects(struct didev *d)
{
    if (d->kind == KEYBOARD) {
        for (int k = 1; k < 256; k++)
            if (key_names[k]) add_obj(d, DIDFT_PSHBUTTON, k, &GUID_Key, (uint32_t)k, key_names[k]);
    } else if (d->kind == MOUSE) {
        add_obj(d, DIDFT_RELAXIS, 0, &GUID_XAxis, 0, "X-axis");
        add_obj(d, DIDFT_RELAXIS, 1, &GUID_YAxis, 4, "Y-axis");
        add_obj(d, DIDFT_RELAXIS, 2, &GUID_ZAxis, 8, "Wheel");
        static const char *const b[5] = { "Button 0", "Button 1", "Button 2", "Button 3", "Button 4" };
        for (int i = 0; i < 5; i++) add_obj(d, DIDFT_PSHBUTTON, 3 + i, &GUID_Button, 12 + (uint32_t)i, b[i]);
    } else {
        static const struct guid *const ag[PAD_AXES] = { &GUID_XAxis, &GUID_YAxis, &GUID_ZAxis, &GUID_RxAxis,
                                                         &GUID_RyAxis, &GUID_RzAxis, &GUID_Slider, &GUID_Slider };
        static const char *const an[PAD_AXES] = { "X Axis", "Y Axis", "Z Axis", "X Rotation", "Y Rotation",
                                                  "Z Rotation", "Slider", "Slider" };
        int inst = 0;
        for (int a = 0; a < PAD_AXES; a++)
            if (d->ps.has_axis[a]) add_obj(d, DIDFT_ABSAXIS, inst++, ag[a], 4u * (uint32_t)a, an[a]);
        add_obj(d, DIDFT_POV, 0, &GUID_POV, 32, "Hat Switch");
        static char bn[PAD_BUTTONS][12];
        for (int i = 0; i < d->ps.nbuttons; i++) {
            if (!bn[i][0]) snprintf(bn[i], sizeof bn[i], "Button %d", i);
            add_obj(d, DIDFT_PSHBUTTON, i, &GUID_Button, 48 + (uint32_t)i, bn[i]);
        }
        for (int a = 0; a < 8; a++) d->range[a][0] = 0, d->range[a][1] = 65535;
    }
    for (int i = 0; i < d->nobj; i++) d->fofs[i] = -1;
}

/* the DIDFT_ type of an object as a program sees it: kind | instance */
static uint32_t obj_type(const struct didev *d, const struct diobj *o)
{
    uint32_t inst = (uint32_t)(d->kind == MOUSE && (o->type & DIDFT_BUTTON) ? o->inst - 3 : o->inst);
    return o->type | inst << 8;
}

/* ---- the state ---- */

static void push(struct didev *d, int obj, uint32_t data)
{
    if (!d->buf || !d->acquired || d->fofs[obj] < 0) return;
    if (d->head - d->tail >= d->bufsize) {
        d->overflow = 1;
        return;
    }
    d->buf[d->head++ % d->bufsize] = (struct dievent){ (uint32_t)d->fofs[obj], data, ms_now(), ++sequence };
}

static int find_native(const struct didev *d, uint32_t native, uint32_t kind)
{
    for (int i = 0; i < d->nobj; i++)
        if (d->obj[i].native == native && (d->obj[i].type & kind)) return i;
    return -1;
}

static void notify_app(struct didev *d)
{
    if (d->event) k32_SetEvent(d->event);
}

void dinput_key(unsigned dik, int down)
{
    pthread_mutex_lock(&devs_lock);
    for (struct didev *d = devices; d; d = d->next) {
        if (d->kind != KEYBOARD) continue;
        pthread_mutex_lock(&d->lock);
        uint8_t v = down ? 0x80 : 0;
        if (dik < 256 && d->keys[dik] != v) {
            d->keys[dik] = v;
            int o = find_native(d, dik, DIDFT_BUTTON);
            if (o >= 0) push(d, o, v);
            if (d->acquired) notify_app(d);
        }
        pthread_mutex_unlock(&d->lock);
    }
    pthread_mutex_unlock(&devs_lock);
}

void dinput_mouse(int dx, int dy, int wheel, int button, int down)
{
    pthread_mutex_lock(&devs_lock);
    for (struct didev *d = devices; d; d = d->next) {
        if (d->kind != MOUSE) continue;
        pthread_mutex_lock(&d->lock);
        int32_t mv[3] = { dx, dy, wheel * 120 };
        for (int a = 0; a < 3; a++)
            if (mv[a]) {
                d->mouse[a] += mv[a];
                d->mouse_abs[a] += mv[a];
                push(d, a, (uint32_t)((d->fflags & DIDF_ABSAXIS) ? d->mouse_abs[a] : mv[a]));
            }
        if (button >= 0 && button < 5) {
            d->mbuttons[button] = down ? 0x80 : 0;
            push(d, 3 + button, d->mbuttons[button]);
        }
        if (d->acquired && (dx || dy || wheel || button >= 0)) notify_app(d);
        pthread_mutex_unlock(&d->lock);
    }
    pthread_mutex_unlock(&devs_lock);
}

/* a joystick: the pad's state now, its changes into the buffer */
static void poll_pad(struct didev *d)
{
    struct pad_state all[PAD_MAX];
    pads_poll(all);
    struct pad_state old = d->ps, *s = &all[d->pad];
    if (!s->connected) {
        d->ps.connected = 0;
        return;
    }
    d->ps = *s;
    for (int i = 0; i < d->nobj; i++) {
        const struct diobj *o = &d->obj[i];
        uint32_t before, now;
        if (o->type & DIDFT_AXIS) {
            int a = (int)o->native / 4;
            if (old.axis[a] == s->axis[a]) continue;
            int32_t lo = d->range[o->inst][0], hi = d->range[o->inst][1];
            now = (uint32_t)(lo + (int32_t)(((int64_t)s->axis[a] + 32768) * ((int64_t)hi - lo) / 65535));
            push(d, i, now);
        } else if (o->type & DIDFT_POV) {
            if (old.hat != s->hat) push(d, i, (uint32_t)s->hat);
        } else {
            before = old.button[o->inst], now = s->button[o->inst];
            if (before != now) push(d, i, now ? 0x80 : 0);
        }
    }
}

/* one object's value in the native state */
static void native_value(struct didev *d, const struct diobj *o, uint32_t *v)
{
    if (d->kind == KEYBOARD) *v = d->keys[o->native];
    else if (d->kind == MOUSE) {
        if (o->type & DIDFT_AXIS) *v = (uint32_t)((d->fflags & DIDF_ABSAXIS) ? d->mouse_abs[o->native / 4] : d->mouse[o->native / 4]);
        else *v = d->mbuttons[o->native - 12];
    } else if (o->type & DIDFT_AXIS) {
        int32_t lo = d->range[o->inst][0], hi = d->range[o->inst][1];
        *v = (uint32_t)(lo + (int32_t)(((int64_t)d->ps.axis[o->native / 4] + 32768) * ((int64_t)hi - lo) / 65535));
    } else if (o->type & DIDFT_POV) *v = (uint32_t)d->ps.hat;
    else *v = d->ps.button[o->inst] ? 0x80 : 0;
}

/* ---- IDirectInputDevice8 ---- */

#define DEV(t) ((struct didev *)com_obj(t))

static void dev_destroy(struct comobj *o)
{
    struct didev *d = (struct didev *)o;
    pthread_mutex_lock(&devs_lock);
    for (struct didev **p = &devices; *p; p = &(*p)->next)
        if (*p == d) {
            *p = d->next;
            break;
        }
    pthread_mutex_unlock(&devs_lock);
    if (d->acquired && d->kind == MOUSE && (d->coop & DISCL_EXCLUSIVE)) gui_mouse_lock(0);
    free(d->buf);
    pthread_mutex_destroy(&d->lock);
    free(d);
}

static int dev_is_iid(const void *iid)
{
    const struct guid *ids[] = { &IID_IUnknown_, &IID_IDirectInputDevice8A, &IID_IDirectInputDevice8W,
                                 &IID_IDirectInputDevice7A, &IID_IDirectInputDevice7W, &IID_IDirectInputDeviceA,
                                 &IID_IDirectInputDeviceW, &IID_IDirectInputDevice2A, &IID_IDirectInputDevice2W };
    for (size_t i = 0; i < sizeof ids / sizeof *ids; i++)
        if (guid_eq(iid, ids[i])) return 1;
    return 0;
}

static WINAPI HRESULT d_qi(void *t, const void *iid, void **out)
{
    if (!out) return E_POINTER;
    if (dev_is_iid(iid)) {
        com_addref(t);
        *out = t;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static WINAPI ULONG d_addref(void *t) { return com_addref(t); }
static WINAPI ULONG d_release(void *t) { return com_release(t); }

static uint32_t dev_type(const struct didev *d)
{
    if (d->ver >= 0x800)
        return d->kind == KEYBOARD ? 0x413 : d->kind == MOUSE ? 0x112 : (d->ps.xbox || d->ps.nbuttons >= 10 ? 0x10215 : 0x10214);
    return d->kind == KEYBOARD ? 0x403 : d->kind == MOUSE ? 0x102 : 0x10204;
}

static WINAPI HRESULT d_getcaps(void *t, DWORD *c)
{
    struct didev *d = DEV(t);
    if (!c || (c[0] != 44 && c[0] != 24)) return DIERR_INVALIDPARAM;
    DWORD size = c[0];
    memset(c, 0, size);
    c[0] = size;
    c[1] = 1 | (d->kind == JOYSTICK ? 2 : 0);          /* DIDC_ATTACHED, DIDC_POLLEDDEVICE */
    c[2] = dev_type(d);
    for (int i = 0; i < d->nobj; i++) {
        if (d->obj[i].type & DIDFT_AXIS) c[3]++;
        else if (d->obj[i].type & DIDFT_POV) c[5]++;
        else c[4]++;
    }
    return DI_OK;
}

/* DIDEVICEOBJECTINSTANCE of object i (A or W, of the size the program says) */
static void object_instance(struct didev *d, int i, uint8_t *p, DWORD size)
{
    const struct diobj *o = &d->obj[i];
    memset(p, 0, size);
    memcpy(p, &size, 4);
    memcpy(p + 4, o->guid, 16);
    uint32_t ofs = d->formatted ? (uint32_t)(d->fofs[i] < 0 ? 0 : d->fofs[i]) : o->native, type = obj_type(d, o);
    memcpy(p + 20, &ofs, 4);
    memcpy(p + 24, &type, 4);
    uint32_t flags = (o->type & DIDFT_AXIS) && d->kind == JOYSTICK ? 0x100 : 0;   /* DIDOI_ASPECTPOSITION */
    memcpy(p + 28, &flags, 4);
    for (int k = 0; o->name[k] && k < 259; k++) {
        if (d->wide) ((WCHAR *)(p + 32))[k] = (WCHAR)(uint8_t)o->name[k];
        else p[32 + k] = (uint8_t)o->name[k];
    }
    size_t after = 32 + (d->wide ? 520 : 260);
    if (size >= after + 24 && d->kind == JOYSTICK) {   /* the HID usage */
        uint16_t page = (o->type & DIDFT_BUTTON) ? 9 : 1, usage = (o->type & DIDFT_BUTTON) ? (uint16_t)(o->inst + 1) :
                        (o->type & DIDFT_POV) ? 0x39 : (uint16_t)(0x30 + o->native / 4);
        memcpy(p + after + 12, &page, 2);
        memcpy(p + after + 14, &usage, 2);
    }
}

static WINAPI HRESULT d_enumobjects(void *t, void *cb, void *ref, DWORD flags)
{
    struct didev *d = DEV(t);
    if (!cb) return DIERR_INVALIDPARAM;
    DWORD size = d->wide ? 576 : 316;
    uint8_t *p = audio_alloc(size);
    if (!p) return E_OUTOFMEMORY;
    uint32_t want = flags & 0xff;
    for (int i = 0; i < d->nobj; i++) {
        if (want && !(d->obj[i].type & want)) continue;
        object_instance(d, i, p, size);
        if (!call_cb(cb, p, ref)) break;
    }
    audio_free(p);
    return DI_OK;
}

/* the object a property header names, or -1 */
static int prop_obj(const struct didev *d, const DWORD *h)
{
    for (int i = 0; i < d->nobj; i++) {
        if (h[3] == DIPH_BYOFFSET && d->formatted && d->fofs[i] == (int32_t)h[2]) return i;
        if (h[3] == DIPH_BYOFFSET && !d->formatted && d->obj[i].native == h[2]) return i;
        if (h[3] == DIPH_BYID && obj_type(d, &d->obj[i]) == (h[2] & 0xffffff)) return i;
    }
    return -1;
}

static void put_string(const struct didev *d, uint8_t *p, const char *s)
{
    WCHAR *w = (WCHAR *)p;
    for (int k = 0; k < 259 && s[k]; k++) w[k] = (WCHAR)(uint8_t)s[k];
}

static WINAPI HRESULT d_getprop(void *t, const void *prop, DWORD *h)
{
    struct didev *d = DEV(t);
    uintptr_t id = (uintptr_t)prop;
    if (!h || id > 0xffff) return DIERR_UNSUPPORTED;
    int o = h[3] == DIPH_DEVICE ? -1 : prop_obj(d, h);
    if (h[3] != DIPH_DEVICE && o < 0) return DIERR_OBJECTNOTFOUND;
    switch (id) {
    case 1: h[4] = d->bufsize; return DI_OK;            /* DIPROP_BUFFERSIZE */
    case 2: h[4] = (d->fflags & DIDF_ABSAXIS) ? 0 : 1; return DI_OK;   /* DIPROP_AXISMODE */
    case 3: h[4] = d->kind == MOUSE && o == 2 ? 120 : 1; return DI_OK;    /* DIPROP_GRANULARITY */
    case 4:                                             /* DIPROP_RANGE */
        if (o < 0 || !(d->obj[o].type & DIDFT_ABSAXIS)) return DIERR_UNSUPPORTED;
        h[4] = (DWORD)d->range[d->obj[o].inst][0];
        h[5] = (DWORD)d->range[d->obj[o].inst][1];
        return DI_OK;
    case 5: h[4] = o >= 0 ? d->deadzone[d->obj[o].inst & 7] : 0; return DI_OK;
    case 6: h[4] = o >= 0 ? d->saturation[d->obj[o].inst & 7] : 10000; return DI_OK;
    case 9: h[4] = 0; return DI_OK;                     /* DIPROP_AUTOCENTER: off */
    case 13: case 14: case 22: {                        /* DIPROP_INSTANCENAME, PRODUCTNAME, TYPENAME */
        const char *s = d->kind == KEYBOARD ? "Keyboard" : d->kind == MOUSE ? "Mouse" : d->ps.name;
        memset(h + 4, 0, 520);
        put_string(d, (uint8_t *)(h + 4), s);
        return DI_OK;
    }
    case 15: h[4] = (DWORD)d->pad; return DI_OK;        /* DIPROP_JOYSTICKID */
    case 24:                                            /* DIPROP_VIDPID */
        if (d->kind != JOYSTICK) return DIERR_UNSUPPORTED;
        h[4] = (DWORD)d->ps.vendor | (DWORD)d->ps.product << 16;
        return DI_OK;
    case 12:                                            /* DIPROP_GUIDANDPATH */
        memset(h + 4, 0, 16 + 520);
        put_string(d, (uint8_t *)(h + 8), "\\\\?\\HID#VID_0000&PID_0000#ditto");
        return DI_OK;
    }
    return DIERR_UNSUPPORTED;
}

static WINAPI HRESULT d_setprop(void *t, const void *prop, const DWORD *h)
{
    struct didev *d = DEV(t);
    uintptr_t id = (uintptr_t)prop;
    if (!h || id > 0xffff) return DIERR_UNSUPPORTED;
    int o = h[3] == DIPH_DEVICE ? -1 : prop_obj(d, h);
    pthread_mutex_lock(&d->lock);
    HRESULT r = DI_OK;
    switch (id) {
    case 1:
        if (d->acquired) r = DIERR_ACQUIRED;
        else {
            unsigned n = h[4] > NBUF_MAX ? NBUF_MAX : h[4];
            free(d->buf);
            d->buf = n ? calloc(n, sizeof *d->buf) : NULL;
            d->bufsize = d->buf ? n : 0;
            d->head = d->tail = 0;
        }
        break;
    case 2:
        if (h[4]) d->fflags &= ~(uint32_t)DIDF_ABSAXIS;
        else d->fflags |= DIDF_ABSAXIS;
        break;
    case 4:                                             /* the range: one axis or all */
        for (int i = 0; i < d->nobj; i++)
            if ((o < 0 || i == o) && (d->obj[i].type & DIDFT_ABSAXIS) && d->obj[i].inst < 8) {
                d->range[d->obj[i].inst][0] = (int32_t)h[4];
                d->range[d->obj[i].inst][1] = (int32_t)h[5];
            }
        break;
    case 5: case 6:
        for (int i = 0; i < d->nobj; i++)
            if ((o < 0 || i == o) && (d->obj[i].type & DIDFT_ABSAXIS) && d->obj[i].inst < 8)
                (id == 5 ? d->deadzone : d->saturation)[d->obj[i].inst] = h[4];
        break;
    default:
        r = DI_NOEFFECT;                                /* taken: nothing to change here */
    }
    pthread_mutex_unlock(&d->lock);
    return r;
}

static WINAPI HRESULT d_acquire(void *t)
{
    struct didev *d = DEV(t);
    if (!d->formatted) return DIERR_INVALIDPARAM;
    pthread_mutex_lock(&d->lock);
    int was = d->acquired;
    d->acquired = 1;
    memset(d->mouse, 0, sizeof d->mouse);
    pthread_mutex_unlock(&d->lock);
    if (!was && d->kind == MOUSE && (d->coop & DISCL_EXCLUSIVE)) gui_mouse_lock(1);
    if (d->kind == JOYSTICK) poll_pad(d);
    return was ? DI_NOEFFECT : DI_OK;
}

static WINAPI HRESULT d_unacquire(void *t)
{
    struct didev *d = DEV(t);
    pthread_mutex_lock(&d->lock);
    int was = d->acquired;
    d->acquired = 0;
    pthread_mutex_unlock(&d->lock);
    if (was && d->kind == MOUSE && (d->coop & DISCL_EXCLUSIVE)) gui_mouse_lock(0);
    return was ? DI_OK : DI_NOEFFECT;
}

static WINAPI HRESULT d_getstate(void *t, DWORD size, void *data)
{
    struct didev *d = DEV(t);
    if (!data) return DIERR_INVALIDPARAM;
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (size != d->fsize) return DIERR_INVALIDPARAM;
    if (d->kind == JOYSTICK) {
        poll_pad(d);
        if (!d->ps.connected) return DIERR_INPUTLOST;
    }
    pthread_mutex_lock(&d->lock);
    memset(data, 0, size);
    for (int i = 0; i < d->nobj; i++) {
        int32_t at = d->fofs[i];
        if (at < 0) continue;
        uint32_t v;
        native_value(d, &d->obj[i], &v);
        if (d->obj[i].type & DIDFT_BUTTON) {
            if ((uint32_t)at < size) ((uint8_t *)data)[at] = (uint8_t)v;
        } else if ((uint32_t)at + 4 <= size) memcpy((uint8_t *)data + at, &v, 4);
    }
    if (d->kind == MOUSE && !(d->fflags & DIDF_ABSAXIS)) memset(d->mouse, 0, sizeof d->mouse);
    pthread_mutex_unlock(&d->lock);
    return DI_OK;
}

/* DIDEVICEOBJECTDATA: 16 bytes (DirectInput 3), 20 (32-bit), 24 (64-bit) */
static WINAPI HRESULT d_getdata(void *t, DWORD objsize, void *out, DWORD *n, DWORD flags)
{
    struct didev *d = DEV(t);
    if (!n || (objsize != 16 && objsize != 20 && objsize != 24)) return DIERR_INVALIDPARAM;
    if (!d->buf) return DIERR_NOTINITIALIZED;           /* DIERR_NOTBUFFERED */
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (d->kind == JOYSTICK) poll_pad(d);
    pthread_mutex_lock(&d->lock);
    unsigned have = d->head - d->tail, k = 0, want = *n;
    for (; k < have && k < want; k++) {
        const struct dievent *e = &d->buf[(d->tail + k) % d->bufsize];
        if (out) {
            uint8_t *p = (uint8_t *)out + (size_t)k * objsize;
            memset(p, 0, objsize);
            memcpy(p, e, 16);
        }
    }
    if (!(flags & DIGDD_PEEK)) d->tail += k;
    *n = k;
    HRESULT r = d->overflow ? DI_BUFFEROVERFLOW : DI_OK;
    if (!(flags & DIGDD_PEEK)) d->overflow = 0;
    pthread_mutex_unlock(&d->lock);
    return r;
}

/* DIDATAFORMAT and its DIOBJECTDATAFORMATs (pointers 4 bytes in 32 bits) */
static WINAPI HRESULT d_setformat(void *t, const uint8_t *f)
{
    struct didev *d = DEV(t);
    if (!f) return DIERR_INVALIDPARAM;
    if (d->acquired) return DIERR_ACQUIRED;
    int ps = w64_low_dibs ? 4 : 8;
    uint32_t size, objsize, flags, datasize, nobjs;
    memcpy(&size, f, 4);
    memcpy(&objsize, f + 4, 4);
    memcpy(&flags, f + 8, 4);
    memcpy(&datasize, f + 12, 4);
    memcpy(&nobjs, f + 16, 4);
    const uint8_t *objs = ps == 8 ? *(const uint8_t *const *)(const void *)(f + 24) :
                          (const uint8_t *)(uintptr_t)*(const uint32_t *)(f + 20);
    if (size != (uint32_t)(ps == 8 ? 32 : 24) || objsize != (uint32_t)(ps == 8 ? 24 : 16) || (nobjs && !objs) ||
        datasize > 65536)
        return DIERR_INVALIDPARAM;
    pthread_mutex_lock(&d->lock);
    int used[NOBJ] = { 0 };
    for (int i = 0; i < d->nobj; i++) d->fofs[i] = -1;
    for (uint32_t k = 0; k < nobjs; k++) {
        const uint8_t *e = objs + (size_t)k * objsize;
        const struct guid *g = ps == 8 ? *(const struct guid *const *)(const void *)e :
                               (const struct guid *)(uintptr_t)*(const uint32_t *)e;
        uint32_t ofs, type;
        memcpy(&ofs, e + ps, 4);
        memcpy(&type, e + ps + 4, 4);
        uint32_t inst = (type >> 8) & 0xffff;
        for (int i = 0; i < d->nobj; i++) {
            const struct diobj *o = &d->obj[i];
            if (used[i] || !(type & o->type & 0x1f)) continue;
            if ((type & DIDFT_ANYINSTANCE) != DIDFT_ANYINSTANCE && ((obj_type(d, o) >> 8) & 0xffff) != inst) continue;
            if (g && !guid_eq(g, o->guid)) continue;
            used[i] = 1;
            d->fofs[i] = (int32_t)ofs;
            break;
        }
    }
    d->fsize = datasize;
    d->fflags = flags;
    d->formatted = 1;
    pthread_mutex_unlock(&d->lock);
    return DI_OK;
}

static WINAPI HRESULT d_setevent(void *t, HANDLE ev)
{
    struct didev *d = DEV(t);
    if (d->acquired) return DIERR_ACQUIRED;
    d->event = ev;
    return DI_OK;
}

static WINAPI HRESULT d_setcoop(void *t, HANDLE hwnd, DWORD flags)
{
    struct didev *d = DEV(t);
    if (d->acquired) return DIERR_ACQUIRED;
    d->coop = flags;
    return DI_OK;
}

static WINAPI HRESULT d_getobjectinfo(void *t, uint8_t *p, DWORD obj, DWORD how)
{
    struct didev *d = DEV(t);
    if (!p) return DIERR_INVALIDPARAM;
    DWORD h[4] = { 16, 16, obj, how };
    int o = prop_obj(d, h);
    if (o < 0) return DIERR_OBJECTNOTFOUND;
    DWORD size;
    memcpy(&size, p, 4);
    object_instance(d, o, p, size);
    return DI_OK;
}

/* DIDEVICEINSTANCE of a device (A or W; DirectInput 3's lacks the last three) */
static void device_instance(int kind, int wide, int ver, const struct pad_state *ps, int pad, uint8_t *p, DWORD size)
{
    memset(p, 0, size);
    memcpy(p, &size, 4);
    struct guid inst = kind == KEYBOARD ? GUID_SysKeyboard : kind == MOUSE ? GUID_SysMouse : GUID_Joystick;
    if (kind == JOYSTICK) inst.a += (uint32_t)pad + 1;
    struct guid prod = inst;
    if (kind == JOYSTICK)
        prod = (struct guid){ (uint32_t)ps->vendor | (uint32_t)ps->product << 16, 0, 0, { 0, 0, 'P', 'I', 'D', 'V', 'I', 'D' } };
    memcpy(p + 4, &inst, 16);
    memcpy(p + 20, &prod, 16);
    struct didev tmp = { .kind = kind, .ver = ver };
    if (ps) tmp.ps = *ps;
    uint32_t type = dev_type(&tmp);
    memcpy(p + 36, &type, 4);
    const char *name = kind == KEYBOARD ? "Keyboard" : kind == MOUSE ? "Mouse" : ps->name;
    size_t n = wide ? 520 : 260;
    for (int i = 0; i < 2; i++)
        for (int k = 0; name[k] && k < 259; k++) {
            if (wide) ((WCHAR *)(p + 40 + n * (size_t)i))[k] = (WCHAR)(uint8_t)name[k];
            else p[40 + n * (size_t)i + (size_t)k] = (uint8_t)name[k];
        }
    if (size >= 40 + 2 * n + 20) {                      /* guidFFDriver, wUsagePage, wUsage */
        uint16_t page = 1, usage = kind == KEYBOARD ? 6 : kind == MOUSE ? 2 : (type & 0xff) == 0x15 ? 5 : 4;
        memcpy(p + 40 + 2 * n + 16, &page, 2);
        memcpy(p + 40 + 2 * n + 18, &usage, 2);
    }
}

static WINAPI HRESULT d_getdeviceinfo(void *t, uint8_t *p)
{
    struct didev *d = DEV(t);
    if (!p) return DIERR_INVALIDPARAM;
    DWORD size;
    memcpy(&size, p, 4);
    DWORD full = d->wide ? 1100 : 580, dx3 = full - 20;
    if (size != full && size != dx3) return DIERR_INVALIDPARAM;
    device_instance(d->kind, d->wide, d->ver, &d->ps, d->pad, p, size);
    return DI_OK;
}

static WINAPI HRESULT d_controlpanel(void *t, HANDLE hwnd, DWORD flags) { return DI_OK; }
static WINAPI HRESULT d_initialize(void *t, HANDLE inst, DWORD ver, const void *guid) { return DI_OK; }

static WINAPI HRESULT d_createeffect(void *t, const void *guid, const void *eff, void **out, void *outer)
{
    put_null(out);
    return DIERR_UNSUPPORTED;
}
static WINAPI HRESULT d_enumeffects(void *t, void *cb, void *ref, DWORD type) { return DI_OK; }
static WINAPI HRESULT d_effectinfo(void *t, void *info, const void *guid) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_ffstate(void *t, DWORD *s) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_ffcommand(void *t, DWORD c) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_enumcreated(void *t, void *cb, void *ref, DWORD flags) { return DI_OK; }
static WINAPI HRESULT d_escape(void *t, void *esc) { return DIERR_UNSUPPORTED; }

static WINAPI HRESULT d_poll(void *t)
{
    struct didev *d = DEV(t);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (d->kind != JOYSTICK) return DI_NOEFFECT;
    poll_pad(d);
    return d->ps.connected ? DI_OK : DIERR_INPUTLOST;
}

static WINAPI HRESULT d_senddata(void *t, DWORD size, const void *data, DWORD *n, DWORD flags) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_effectsfile(void *t, const void *file, void *cb, void *ref, DWORD flags) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_writeeffects(void *t, const void *file, DWORD n, void *e, DWORD flags) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_actionmap(void *t, void *f, const void *user, DWORD flags) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT d_imageinfo(void *t, void *h) { return DIERR_UNSUPPORTED; }

COM_VTABLE(dev_vt, "IDirectInputDevice8", 0, d_qi, d_addref, d_release, d_getcaps, d_enumobjects, d_getprop,
           d_setprop, d_acquire, d_unacquire, d_getstate, d_getdata, d_setformat, d_setevent, d_setcoop,
           d_getobjectinfo, d_getdeviceinfo, d_controlpanel, d_initialize, d_createeffect, d_enumeffects,
           d_effectinfo, d_ffstate, d_ffcommand, d_enumcreated, d_escape, d_poll, d_senddata, d_effectsfile,
           d_writeeffects, d_actionmap, d_actionmap, d_imageinfo);

/* ---- IDirectInput8 (and 7, 2, 1) ---- */

struct di {
    struct comobj com;
    int wide, ver;
};

#define DI(t) ((struct di *)com_obj(t))

static void di_destroy(struct comobj *o) { free(o); }

static int di_iid(const void *iid, int *wide, int *v8)
{
    const struct { const struct guid *g; int wide, v8; } ids[] = {
        { &IID_IDirectInput8A, 0, 1 }, { &IID_IDirectInput8W, 1, 1 }, { &IID_IDirectInput7A, 0, 0 },
        { &IID_IDirectInput7W, 1, 0 }, { &IID_IDirectInputA, 0, 0 }, { &IID_IDirectInputW, 1, 0 },
        { &IID_IDirectInput2A, 0, 0 }, { &IID_IDirectInput2W, 1, 0 },
    };
    for (size_t i = 0; i < sizeof ids / sizeof *ids; i++)
        if (guid_eq(iid, ids[i].g)) {
            *wide = ids[i].wide;
            *v8 = ids[i].v8;
            return 1;
        }
    return 0;
}

static WINAPI HRESULT i_qi(void *t, const void *iid, void **out)
{
    int wide, v8;
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || (di_iid(iid, &wide, &v8) && (v8 == (DI(t)->ver >= 0x800)))) {
        com_addref(t);
        *out = t;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static WINAPI ULONG i_addref(void *t) { return com_addref(t); }
static WINAPI ULONG i_release(void *t) { return com_release(t); }

/* the pad of a joystick's instance GUID, or -1 */
static int pad_of(const void *guid, struct pad_state *all, int n)
{
    struct guid g;
    memcpy(&g, guid, 16);
    uint32_t base = GUID_Joystick.a;
    g.a = base;
    if (!guid_eq(&g, &GUID_Joystick)) return -1;
    int k = (int)(((const struct guid *)guid)->a - base) - 1;
    return k >= 0 && k < n && all[k].connected ? k : -1;
}

static WINAPI HRESULT i_createdevice(void *t, const void *guid, void **out, void *outer)
{
    struct di *di = DI(t);
    if (!out || !guid) return DIERR_INVALIDPARAM;
    put_null(out);
    struct pad_state all[PAD_MAX];
    int n = pads_poll(all), kind, pad = 0;
    if (guid_eq(guid, &GUID_SysKeyboard)) kind = KEYBOARD;
    else if (guid_eq(guid, &GUID_SysMouse)) kind = MOUSE;
    else if ((pad = pad_of(guid, all, n)) >= 0) kind = JOYSTICK;
    else return DIERR_DEVICENOTREG;
    struct didev *d = calloc(1, sizeof *d);
    if (!d) return E_OUTOFMEMORY;
    com_init(&d->com, dev_destroy);
    d->com.vt[0] = VT(dev_vt);
    d->kind = kind;
    d->wide = di->wide;
    d->ver = di->ver;
    d->pad = pad;
    if (kind == JOYSTICK) d->ps = all[pad];
    pthread_mutex_init(&d->lock, NULL);
    make_objects(d);
    pthread_mutex_lock(&devs_lock);
    d->next = devices;
    devices = d;
    pthread_mutex_unlock(&devs_lock);
    void *iface = com_iface(&d->com, 0);
    *(void **)out = iface;
    return DI_OK;
}

/* does a device of kind (a pad's type) pass EnumDevices' filter? */
static int passes(const struct di *di, DWORD filter, uint32_t type)
{
    if (!filter) return 1;
    if (di->ver >= 0x800) {
        if (filter == 1) return 0;                      /* DI8DEVCLASS_DEVICE: none of these */
        if (filter == 2) return (type & 0xff) == 0x12;  /* POINTER */
        if (filter == 3) return (type & 0xff) == 0x13;  /* KEYBOARD */
        if (filter == 4) return (type & 0xff) >= 0x14 && (type & 0xff) <= 0x19;   /* GAMECTRL */
        return (type & 0xff) == (filter & 0xff);
    }
    return (type & 0xff) == (filter & 0xff);
}

static WINAPI HRESULT i_enumdevices(void *t, DWORD filter, void *cb, void *ref, DWORD flags)
{
    struct di *di = DI(t);
    if (!cb) return DIERR_INVALIDPARAM;
    DWORD size = di->wide ? 1100 : 580;
    uint8_t *p = audio_alloc(size);
    if (!p) return E_OUTOFMEMORY;
    struct pad_state all[PAD_MAX];
    int n = pads_poll(all);
    for (int k = -2; k < n; k++) {
        int kind = k == -2 ? MOUSE : k == -1 ? KEYBOARD : JOYSTICK;
        if (kind == JOYSTICK && !all[k].connected) continue;
        device_instance(kind, di->wide, di->ver, kind == JOYSTICK ? &all[k] : NULL, k, p, size);
        uint32_t type;
        memcpy(&type, p + 36, 4);
        if (!passes(di, filter, type)) continue;
        if (!call_cb(cb, p, ref)) break;
    }
    audio_free(p);
    return DI_OK;
}

static WINAPI HRESULT i_status(void *t, const void *guid)
{
    struct pad_state all[PAD_MAX];
    int n = pads_poll(all);
    if (guid_eq(guid, &GUID_SysKeyboard) || guid_eq(guid, &GUID_SysMouse) || pad_of(guid, all, n) >= 0) return DI_OK;
    return DI_NOEFFECT;                                 /* DI_NOTATTACHED */
}

static WINAPI HRESULT i_controlpanel(void *t, HANDLE hwnd, DWORD flags) { return DI_OK; }
static WINAPI HRESULT i_initialize(void *t, HANDLE inst, DWORD ver)
{
    DI(t)->ver = (int)ver;
    return DI_OK;
}
static WINAPI HRESULT i_finddevice(void *t, const void *guid, const void *name, void *out) { return DIERR_DEVICENOTREG; }
static WINAPI HRESULT i_bysemantics(void *t, const void *user, void *f, void *cb, void *ref, DWORD flags) { return DIERR_UNSUPPORTED; }
static WINAPI HRESULT i_configure(void *t, void *cb, void *params, DWORD flags, void *ref) { return DIERR_UNSUPPORTED; }

static WINAPI HRESULT i_createdevice7(void *t, const void *guid, const void *iid, void **out, void *outer)
{
    if (iid && !dev_is_iid(iid)) {
        put_null(out);
        return E_NOINTERFACE;
    }
    return i_createdevice(t, guid, out, outer);
}

COM_VTABLE(di8_vt, "IDirectInput8", 0, i_qi, i_addref, i_release, i_createdevice, i_enumdevices, i_status,
           i_controlpanel, i_initialize, i_finddevice, i_bysemantics, i_configure);
COM_VTABLE(di7_vt, "IDirectInput7", 0, i_qi, i_addref, i_release, i_createdevice, i_enumdevices, i_status,
           i_controlpanel, i_initialize, i_finddevice, i_createdevice7);

static HRESULT new_di(DWORD ver, const void *iid, void **out)
{
    int wide = 1, v8 = ver >= 0x800;
    if (!out) return DIERR_INVALIDPARAM;
    put_null(out);
    if (iid && !di_iid(iid, &wide, &v8)) return E_NOINTERFACE;
    struct di *di = calloc(1, sizeof *di);
    if (!di) return E_OUTOFMEMORY;
    com_init(&di->com, di_destroy);
    di->wide = wide;
    di->ver = v8 ? (ver >= 0x800 ? (int)ver : 0x800) : (ver && ver < 0x800 ? (int)ver : 0x700);
    di->com.vt[0] = v8 ? VT(di8_vt) : VT(di7_vt);
    *(void **)out = com_iface(&di->com, 0);
    return DI_OK;
}

WINAPI HRESULT dinput8_DirectInput8Create(HANDLE inst, DWORD ver, const void *iid, void **out, void *outer)
{
    return new_di(ver < 0x800 ? 0x800 : ver, iid, out);
}

WINAPI HRESULT dinput_DirectInputCreateEx(HANDLE inst, DWORD ver, const void *iid, void **out, void *outer)
{
    return new_di(ver, iid, out);
}

WINAPI HRESULT dinput_DirectInputCreateW(HANDLE inst, DWORD ver, void **out, void *outer)
{
    return new_di(ver >= 0x800 ? 0x700 : ver, &IID_IDirectInput7W, out);
}

WINAPI HRESULT dinput_DirectInputCreateA(HANDLE inst, DWORD ver, void **out, void *outer)
{
    return new_di(ver >= 0x800 ? 0x700 : ver, &IID_IDirectInput7A, out);
}

WINAPI HRESULT dinput8_DllCanUnloadNow(void) { return S_FALSE; }

/* CoCreateInstance: an object to Initialize */
HRESULT dinput_class(const void *clsid, const void *iid, void **out)
{
    if (guid_eq(clsid, &CLSID_DirectInput8)) return new_di(0x800, iid, out);
    if (guid_eq(clsid, &CLSID_DirectInput)) return new_di(0x700, iid, out);
    if (guid_eq(clsid, &CLSID_DirectInputDevice8)) return DIERR_UNSUPPORTED;
    return REGDB_E_CLASSNOTREG;
}
