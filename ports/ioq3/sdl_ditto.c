/*
 * sdl_ditto.c: the part of SDL 2 that ioquake3 uses, written over the
 * Win32 API that Ditto's winrun provides.
 *
 * ioquake3 talks to its platform through about ninety SDL functions: a
 * window with an OpenGL context, keyboard and mouse events, an audio
 * device that pulls samples through a callback, timers and a few queries.
 * This file gives it those, using the SDL 2 headers for the types (so the
 * structures are SDL's own) and plain Win32 underneath:
 *
 *   window, events    CreateWindowExA, a window procedure, PeekMessage
 *   OpenGL            ChoosePixelFormat, wglCreateContext, SwapBuffers
 *   mouse look        the cursor is put back in the window's centre each
 *                     frame and the distance it moved is reported, as SDL's
 *                     relative mode does
 *   audio             waveOut, fed by a thread that calls the callback
 *   joysticks         none: the game sees no controllers
 *
 * The program's main() is renamed SDL_main by SDL_main.h; WinMain below
 * splits the command line and calls it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SDL.h"

#ifndef WM_XBUTTONDOWN
#define WM_XBUTTONDOWN 0x020B
#define WM_XBUTTONUP 0x020C
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

/* ---- errors, versions, memory ---- */

static char err_buf[256];

static int set_error(const char *msg)
{
    snprintf(err_buf, sizeof err_buf, "%s", msg);
    return -1;
}

int SDL_SetError(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err_buf, sizeof err_buf, fmt, ap);
    va_end(ap);
    return -1;
}

const char *SDL_GetError(void) { return err_buf; }
void SDL_ClearError(void) { err_buf[0] = 0; }

void SDL_GetVersion(SDL_version *v)
{
    v->major = SDL_MAJOR_VERSION;
    v->minor = SDL_MINOR_VERSION;
    v->patch = SDL_PATCHLEVEL;
}

void *SDL_malloc(size_t n) { return malloc(n); }
void *SDL_calloc(size_t n, size_t s) { return calloc(n, s); }
void *SDL_realloc(void *p, size_t n) { return realloc(p, n); }
void SDL_free(void *p) { free(p); }
void *SDL_memset(void *d, int c, size_t n) { return memset(d, c, n); }
void *SDL_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }

/* ---- shared objects: the game modules are DLLs ---- */

void *SDL_LoadObject(const char *file)
{
    HMODULE m = LoadLibraryA(file);
    if (!m) SDL_SetError("cannot load %s (error %lu)", file, (unsigned long)GetLastError());
    return m;
}

void *SDL_LoadFunction(void *handle, const char *name)
{
    void *p = (void *)GetProcAddress((HMODULE)handle, name);
    if (!p) SDL_SetError("no function %s", name);
    return p;
}

void SDL_UnloadObject(void *handle)
{
    if (handle) FreeLibrary((HMODULE)handle);
}

/* ---- CPU features: x86-64 always has MMX, SSE and SSE2 ---- */

SDL_bool SDL_HasRDTSC(void) { return SDL_TRUE; }
SDL_bool SDL_HasMMX(void) { return SDL_TRUE; }
SDL_bool SDL_HasSSE(void) { return SDL_TRUE; }
SDL_bool SDL_HasSSE2(void) { return SDL_TRUE; }
SDL_bool SDL_Has3DNow(void) { return SDL_FALSE; }
SDL_bool SDL_HasAltiVec(void) { return SDL_FALSE; }

/* ---- subsystems ---- */

static Uint32 inited;

int SDL_Init(Uint32 flags)
{
    if (flags & SDL_INIT_GAMECONTROLLER) flags |= SDL_INIT_JOYSTICK;
    if (flags & (SDL_INIT_VIDEO | SDL_INIT_JOYSTICK)) flags |= SDL_INIT_EVENTS;
    inited |= flags;
    return 0;
}

int SDL_InitSubSystem(Uint32 flags) { return SDL_Init(flags); }
void SDL_QuitSubSystem(Uint32 flags) { inited &= ~flags; }
Uint32 SDL_WasInit(Uint32 flags) { return flags ? inited & flags : inited; }
void SDL_Quit(void) { inited = 0; }

const char *SDL_GetCurrentVideoDriver(void) { return (inited & SDL_INIT_VIDEO) ? "windows" : NULL; }
const char *SDL_GetCurrentAudioDriver(void) { return (inited & SDL_INIT_AUDIO) ? "winmm" : NULL; }

Uint32 SDL_GetTicks(void) { return timeGetTime(); }
Uint64 SDL_GetTicks64(void) { return timeGetTime(); }
void SDL_Delay(Uint32 ms) { Sleep(ms); }

/* ---- the event queue ---- */

#define QLEN 512
static SDL_Event queue[QLEN];
static int q_head, q_len;
static Uint8 ev_state[SDL_LASTEVENT >> 8 > 0 ? 256 : 256];     /* by type >> 8: enabled unless 1 */

static int ev_enabled(Uint32 type)
{
    return type != SDL_DROPFILE || ev_state[0];     /* drop events are off until asked for */
}

static void push(const SDL_Event *e)
{
    if (!ev_enabled(e->type)) return;
    if (q_len == QLEN) {                /* full: the oldest goes */
        q_head = (q_head + 1) % QLEN;
        q_len--;
    }
    SDL_Event *slot = &queue[(q_head + q_len) % QLEN];
    *slot = *e;
    slot->common.timestamp = timeGetTime();
    q_len++;
}

static void q_remove(int i)
{
    for (int k = i; k < q_len - 1; k++)
        queue[(q_head + k) % QLEN] = queue[(q_head + k + 1) % QLEN];
    q_len--;
}

Uint8 SDL_EventState(Uint32 type, int state)
{
    int was = ev_enabled(type) ? SDL_ENABLE : SDL_DISABLE;
    if (type == SDL_DROPFILE && state != SDL_QUERY) ev_state[0] = state == SDL_ENABLE;
    return was;
}

/* ---- the window ---- */

struct SDL_Window {
    HWND hwnd;
    HDC hdc;
    Uint32 flags;
    int w, h;
    float brightness;
};

static SDL_Window *the_window;
static int relative_mode, text_input = 1, cursor_shown = 1;
static int last_x, last_y;

static Uint32 window_id(void) { return 1; }

static void window_event(Uint8 what, int d1, int d2)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_WINDOWEVENT;
    e.window.windowID = window_id();
    e.window.event = what;
    e.window.data1 = d1;
    e.window.data2 = d2;
    push(&e);
}

/* Windows virtual keys -> USB scan codes (SDL_Scancode) */
static SDL_Scancode vk_scancode(WPARAM vk, LPARAM lp)
{
    int ext = (lp >> 24) & 1;
    if (vk >= 'A' && vk <= 'Z') return SDL_SCANCODE_A + (int)(vk - 'A');
    if (vk >= '1' && vk <= '9') return SDL_SCANCODE_1 + (int)(vk - '1');
    if (vk == '0') return SDL_SCANCODE_0;
    if (vk >= 0x70 && vk <= 0x7B) return SDL_SCANCODE_F1 + (int)(vk - 0x70);
    if (vk >= 0x7C && vk <= 0x87) return SDL_SCANCODE_F13 + (int)(vk - 0x7C);
    if (vk >= 0x61 && vk <= 0x69) return SDL_SCANCODE_KP_1 + (int)(vk - 0x61);
    switch (vk) {
    case 0x08: return SDL_SCANCODE_BACKSPACE;
    case 0x09: return SDL_SCANCODE_TAB;
    case 0x0C: return SDL_SCANCODE_KP_5;            /* VK_CLEAR: keypad 5 without num lock */
    case 0x0D: return ext ? SDL_SCANCODE_KP_ENTER : SDL_SCANCODE_RETURN;
    case 0x10: return ((lp >> 16) & 0xff) == 0x36 ? SDL_SCANCODE_RSHIFT : SDL_SCANCODE_LSHIFT;
    case 0x11: return ext ? SDL_SCANCODE_RCTRL : SDL_SCANCODE_LCTRL;
    case 0x12: return ext ? SDL_SCANCODE_RALT : SDL_SCANCODE_LALT;
    case 0x13: return SDL_SCANCODE_PAUSE;
    case 0x14: return SDL_SCANCODE_CAPSLOCK;
    case 0x1B: return SDL_SCANCODE_ESCAPE;
    case 0x20: return SDL_SCANCODE_SPACE;
    case 0x21: return ext ? SDL_SCANCODE_PAGEUP : SDL_SCANCODE_KP_9;
    case 0x22: return ext ? SDL_SCANCODE_PAGEDOWN : SDL_SCANCODE_KP_3;
    case 0x23: return ext ? SDL_SCANCODE_END : SDL_SCANCODE_KP_1;
    case 0x24: return ext ? SDL_SCANCODE_HOME : SDL_SCANCODE_KP_7;
    case 0x25: return ext ? SDL_SCANCODE_LEFT : SDL_SCANCODE_KP_4;
    case 0x26: return ext ? SDL_SCANCODE_UP : SDL_SCANCODE_KP_8;
    case 0x27: return ext ? SDL_SCANCODE_RIGHT : SDL_SCANCODE_KP_6;
    case 0x28: return ext ? SDL_SCANCODE_DOWN : SDL_SCANCODE_KP_2;
    case 0x2C: return SDL_SCANCODE_PRINTSCREEN;
    case 0x2D: return ext ? SDL_SCANCODE_INSERT : SDL_SCANCODE_KP_0;
    case 0x2E: return ext ? SDL_SCANCODE_DELETE : SDL_SCANCODE_KP_PERIOD;
    case 0x5B: return SDL_SCANCODE_LGUI;
    case 0x5C: return SDL_SCANCODE_RGUI;
    case 0x5D: return SDL_SCANCODE_APPLICATION;
    case 0x60: return SDL_SCANCODE_KP_0;
    case 0x6A: return SDL_SCANCODE_KP_MULTIPLY;
    case 0x6B: return SDL_SCANCODE_KP_PLUS;
    case 0x6D: return SDL_SCANCODE_KP_MINUS;
    case 0x6E: return SDL_SCANCODE_KP_PERIOD;
    case 0x6F: return SDL_SCANCODE_KP_DIVIDE;
    case 0x90: return SDL_SCANCODE_NUMLOCKCLEAR;
    case 0x91: return SDL_SCANCODE_SCROLLLOCK;
    case 0xA0: return SDL_SCANCODE_LSHIFT;
    case 0xA1: return SDL_SCANCODE_RSHIFT;
    case 0xA2: return SDL_SCANCODE_LCTRL;
    case 0xA3: return SDL_SCANCODE_RCTRL;
    case 0xA4: return SDL_SCANCODE_LALT;
    case 0xA5: return SDL_SCANCODE_RALT;
    case 0xBA: return SDL_SCANCODE_SEMICOLON;
    case 0xBB: return SDL_SCANCODE_EQUALS;
    case 0xBC: return SDL_SCANCODE_COMMA;
    case 0xBD: return SDL_SCANCODE_MINUS;
    case 0xBE: return SDL_SCANCODE_PERIOD;
    case 0xBF: return SDL_SCANCODE_SLASH;
    case 0xC0: return SDL_SCANCODE_GRAVE;
    case 0xDB: return SDL_SCANCODE_LEFTBRACKET;
    case 0xDC: return SDL_SCANCODE_BACKSLASH;
    case 0xDD: return SDL_SCANCODE_RIGHTBRACKET;
    case 0xDE: return SDL_SCANCODE_APOSTROPHE;
    case 0xE2: return SDL_SCANCODE_NONUSBACKSLASH;
    case 0x15: return SDL_SCANCODE_LANG1;           /* Hangul / English */
    case 0x19: return SDL_SCANCODE_LANG2;           /* Hanja */
    }
    return SDL_SCANCODE_UNKNOWN;
}

/* scan code -> key code, for a US layout (the layout Quake's binds assume) */
static const char sc_ascii[SDL_SCANCODE_SLASH + 1] = {
    [SDL_SCANCODE_RETURN] = '\r', [SDL_SCANCODE_ESCAPE] = 27, [SDL_SCANCODE_BACKSPACE] = 8,
    [SDL_SCANCODE_TAB] = '\t', [SDL_SCANCODE_SPACE] = ' ', [SDL_SCANCODE_MINUS] = '-',
    [SDL_SCANCODE_EQUALS] = '=', [SDL_SCANCODE_LEFTBRACKET] = '[', [SDL_SCANCODE_RIGHTBRACKET] = ']',
    [SDL_SCANCODE_BACKSLASH] = '\\', [SDL_SCANCODE_SEMICOLON] = ';', [SDL_SCANCODE_APOSTROPHE] = '\'',
    [SDL_SCANCODE_GRAVE] = '`', [SDL_SCANCODE_COMMA] = ',', [SDL_SCANCODE_PERIOD] = '.',
    [SDL_SCANCODE_SLASH] = '/',
};

SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode sc)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 'a' + (sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return '1' + (sc - SDL_SCANCODE_1);
    if (sc == SDL_SCANCODE_0) return '0';
    if (sc <= SDL_SCANCODE_SLASH && sc_ascii[sc]) return (unsigned char)sc_ascii[sc];
    if (sc == SDL_SCANCODE_DELETE) return SDLK_DELETE;
    if (sc == SDL_SCANCODE_NONUSBACKSLASH) return '\\';
    return SDL_SCANCODE_TO_KEYCODE(sc);
}

static Uint16 mods(void)
{
    Uint16 m = 0;
    if (GetKeyState(0xA0) & 0x8000) m |= KMOD_LSHIFT;
    if (GetKeyState(0xA1) & 0x8000) m |= KMOD_RSHIFT;
    if (GetKeyState(0xA2) & 0x8000) m |= KMOD_LCTRL;
    if (GetKeyState(0xA3) & 0x8000) m |= KMOD_RCTRL;
    if (GetKeyState(0xA4) & 0x8000) m |= KMOD_LALT;
    if (GetKeyState(0xA5) & 0x8000) m |= KMOD_RALT;
    if (GetKeyState(0x14) & 1) m |= KMOD_CAPS;
    if (GetKeyState(0x90) & 1) m |= KMOD_NUM;
    return m;
}

static void key_event(WPARAM vk, LPARAM lp, int down)
{
    SDL_Event e;
    SDL_Scancode sc = vk_scancode(vk, lp);
    if (sc == SDL_SCANCODE_UNKNOWN) return;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.windowID = window_id();
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.repeat = down && (lp & (1 << 30)) ? 1 : 0;
    e.key.keysym.scancode = sc;
    e.key.keysym.sym = SDL_GetKeyFromScancode(sc);
    e.key.keysym.mod = mods();
    push(&e);
}

static WCHAR high_surrogate;

static void char_event(WPARAM ch)
{
    unsigned c = (unsigned)ch;
    char u[5];
    int n = 0;
    if (!text_input) return;
    if (c >= 0xD800 && c < 0xDC00) {
        high_surrogate = (WCHAR)c;
        return;
    }
    if (c >= 0xDC00 && c < 0xE000) {
        if (!high_surrogate) return;
        c = 0x10000 + ((high_surrogate - 0xD800) << 10) + (c - 0xDC00);
        high_surrogate = 0;
    }
    if (c < 0x20 || c == 0x7f) return;          /* control characters come as key events */
    if (c < 0x80) u[n++] = (char)c;
    else if (c < 0x800) {
        u[n++] = (char)(0xC0 | c >> 6);
        u[n++] = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        u[n++] = (char)(0xE0 | c >> 12);
        u[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
        u[n++] = (char)(0x80 | (c & 0x3F));
    } else {
        u[n++] = (char)(0xF0 | c >> 18);
        u[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
        u[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
        u[n++] = (char)(0x80 | (c & 0x3F));
    }
    u[n] = 0;
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_TEXTINPUT;
    e.text.windowID = window_id();
    memcpy(e.text.text, u, n + 1);
    push(&e);
}

static void button_event(int button, int down, LPARAM lp)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.windowID = window_id();
    e.button.button = (Uint8)button;
    e.button.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.button.clicks = 1;
    e.button.x = (short)LOWORD(lp);
    e.button.y = (short)HIWORD(lp);
    push(&e);
    if (the_window) {
        if (down) SetCapture(the_window->hwnd);
        else ReleaseCapture();
    }
}

static void motion_event(int x, int y, int dx, int dy)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_MOUSEMOTION;
    e.motion.windowID = window_id();
    e.motion.x = x;
    e.motion.y = y;
    e.motion.xrel = dx;
    e.motion.yrel = dy;
    push(&e);
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    SDL_Window *w = the_window;
    SDL_Event e;
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        key_event(wp, lp, 1);
        return 0;                       /* no Alt menu, no F10 menu */
    case WM_KEYUP:
    case WM_SYSKEYUP:
        key_event(wp, lp, 0);
        return 0;
    case WM_CHAR:
        char_event(wp);
        return 0;
    case WM_SYSCHAR:
        return 0;
    case WM_MOUSEMOVE:
        if (!relative_mode) {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            motion_event(x, y, x - last_x, y - last_y);
            last_x = x;
            last_y = y;
        }
        if (w) w->flags |= SDL_WINDOW_MOUSE_FOCUS;
        return 0;
    case WM_LBUTTONDOWN: button_event(SDL_BUTTON_LEFT, 1, lp); return 0;
    case WM_LBUTTONUP: button_event(SDL_BUTTON_LEFT, 0, lp); return 0;
    case WM_RBUTTONDOWN: button_event(SDL_BUTTON_RIGHT, 1, lp); return 0;
    case WM_RBUTTONUP: button_event(SDL_BUTTON_RIGHT, 0, lp); return 0;
    case WM_MBUTTONDOWN: button_event(SDL_BUTTON_MIDDLE, 1, lp); return 0;
    case WM_MBUTTONUP: button_event(SDL_BUTTON_MIDDLE, 0, lp); return 0;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
        button_event(HIWORD(wp) == 2 ? SDL_BUTTON_X2 : SDL_BUTTON_X1, msg == WM_XBUTTONDOWN, lp);
        return TRUE;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        int d = (short)HIWORD(wp);
        memset(&e, 0, sizeof e);
        e.type = SDL_MOUSEWHEEL;
        e.wheel.windowID = window_id();
        if (msg == WM_MOUSEWHEEL) e.wheel.y = d > 0 ? 1 : d < 0 ? -1 : 0;
        else e.wheel.x = d > 0 ? 1 : d < 0 ? -1 : 0;
        e.wheel.preciseX = (float)e.wheel.x;
        e.wheel.preciseY = (float)e.wheel.y;
        e.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
        push(&e);
        return 0;
    }
    case WM_SETFOCUS:
        if (w) w->flags |= SDL_WINDOW_INPUT_FOCUS;
        window_event(SDL_WINDOWEVENT_FOCUS_GAINED, 0, 0);
        return 0;
    case WM_KILLFOCUS:
        if (w) w->flags &= ~(SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_MOUSE_FOCUS);
        window_event(SDL_WINDOWEVENT_FOCUS_LOST, 0, 0);
        return 0;
    case WM_SIZE:
        if (!w) break;
        if (wp == 1) {                  /* SIZE_MINIMIZED */
            w->flags |= SDL_WINDOW_MINIMIZED;
            window_event(SDL_WINDOWEVENT_MINIMIZED, 0, 0);
        } else {
            int nw = LOWORD(lp), nh = HIWORD(lp);
            if (w->flags & SDL_WINDOW_MINIMIZED) {
                w->flags &= ~SDL_WINDOW_MINIMIZED;
                window_event(SDL_WINDOWEVENT_RESTORED, 0, 0);
            }
            if (nw && nh && (nw != w->w || nh != w->h)) {
                w->w = nw;
                w->h = nh;
                window_event(SDL_WINDOWEVENT_RESIZED, nw, nh);
            }
        }
        return 0;
    case WM_CLOSE:
        memset(&e, 0, sizeof e);
        e.type = SDL_QUIT;
        push(&e);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void window_centre(POINT *p)
{
    RECT r;
    GetClientRect(the_window->hwnd, &r);
    p->x = (r.right - r.left) / 2;
    p->y = (r.bottom - r.top) / 2;
    ClientToScreen(the_window->hwnd, p);
}

/* Relative mouse: how far the pointer moved from the window's centre,
   then put it back there. */
static void relative_motion(void)
{
    POINT c, p;
    if (!the_window || !(the_window->flags & SDL_WINDOW_INPUT_FOCUS)) return;
    window_centre(&c);
    if (!GetCursorPos(&p)) return;
    if (p.x != c.x || p.y != c.y) {
        motion_event(0, 0, p.x - c.x, p.y - c.y);
        SetCursorPos(c.x, c.y);
    }
}

void SDL_PumpEvents(void)
{
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) {
            SDL_Event e;
            memset(&e, 0, sizeof e);
            e.type = SDL_QUIT;
            push(&e);
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    if (relative_mode) relative_motion();
}

int SDL_PeepEvents(SDL_Event *ev, int n, SDL_eventaction action, Uint32 lo, Uint32 hi)
{
    int got = 0;
    if (action == SDL_ADDEVENT) {
        for (; got < n; got++) push(&ev[got]);
        return got;
    }
    for (int i = 0; i < q_len && got < n;) {
        SDL_Event *e = &queue[(q_head + i) % QLEN];
        if (e->type >= lo && e->type <= hi) {
            if (ev) ev[got] = *e;
            got++;
            if (action == SDL_GETEVENT) {
                q_remove(i);
                continue;
            }
        }
        i++;
    }
    return got;
}

int SDL_PollEvent(SDL_Event *e)
{
    SDL_PumpEvents();
    if (!q_len) return 0;
    if (e) {
        *e = queue[q_head];
        q_head = (q_head + 1) % QLEN;
        q_len--;
    }
    return 1;
}

int SDL_PushEvent(SDL_Event *e)
{
    push(e);
    return 1;
}

void SDL_StartTextInput(void) { text_input = 1; }
void SDL_StopTextInput(void) { text_input = 0; }
SDL_bool SDL_IsTextInputActive(void) { return text_input ? SDL_TRUE : SDL_FALSE; }

int SDL_SetRelativeMouseMode(SDL_bool on)
{
    if (on && !relative_mode && the_window) {
        POINT c;
        window_centre(&c);
        SetCursorPos(c.x, c.y);
    }
    relative_mode = on;
    SDL_ShowCursor(on ? SDL_DISABLE : SDL_ENABLE);
    return 0;
}

SDL_bool SDL_GetRelativeMouseMode(void) { return relative_mode ? SDL_TRUE : SDL_FALSE; }

int SDL_ShowCursor(int toggle)
{
    if (toggle == SDL_QUERY) return cursor_shown;
    if (!!toggle != cursor_shown) {
        cursor_shown = !!toggle;
        ShowCursor(cursor_shown);
    }
    return cursor_shown;
}

void SDL_WarpMouseInWindow(SDL_Window *w, int x, int y)
{
    POINT p = { x, y };
    if (!w) w = the_window;
    if (!w) return;
    ClientToScreen(w->hwnd, &p);
    SetCursorPos(p.x, p.y);
    last_x = x;
    last_y = y;
}

void SDL_SetWindowGrab(SDL_Window *w, SDL_bool grab)
{
    RECT r;
    if (!w) return;
    if (grab) {
        GetClientRect(w->hwnd, &r);
        ClientToScreen(w->hwnd, (POINT *)&r.left);
        ClientToScreen(w->hwnd, (POINT *)&r.right);
        ClipCursor(&r);
        w->flags |= SDL_WINDOW_INPUT_GRABBED;
    } else {
        ClipCursor(NULL);
        w->flags &= ~SDL_WINDOW_INPUT_GRABBED;
    }
}

/* key names, for the game's debug printing */
const char *SDL_GetScancodeName(SDL_Scancode sc)
{
    static char buf[16];
    snprintf(buf, sizeof buf, "scancode %d", (int)sc);
    return buf;
}

const char *SDL_GetKeyName(SDL_Keycode k)
{
    static char buf[16];
    if (k > ' ' && k < 0x7f) {
        buf[0] = (char)(k >= 'a' && k <= 'z' ? k - 32 : k);
        buf[1] = 0;
    } else snprintf(buf, sizeof buf, "key 0x%x", (unsigned)k);
    return buf;
}

char *SDL_GetClipboardText(void)
{
    char *s = NULL;
    if (OpenClipboard(NULL)) {
        HANDLE h = GetClipboardData(CF_TEXT);
        const char *t = h ? GlobalLock(h) : NULL;
        if (t) {
            s = strdup(t);
            GlobalUnlock(h);
        }
        CloseClipboard();
    }
    return s ? s : strdup("");
}

/* ---- displays ---- */

static void desktop_size(int *w, int *h)
{
    *w = GetSystemMetrics(SM_CXSCREEN);
    *h = GetSystemMetrics(SM_CYSCREEN);
    if (*w <= 0 || *h <= 0) {
        *w = 1024;
        *h = 768;
    }
}

static const int std_modes[][2] = {
    {1920, 1080}, {1600, 900}, {1280, 1024}, {1280, 720}, {1024, 768}, {800, 600}, {640, 480}, {320, 240},
};

static int mode_list(int out[][2])
{
    int dw, dh, n = 0;
    desktop_size(&dw, &dh);
    out[n][0] = dw;
    out[n][1] = dh;
    n++;
    for (size_t i = 0; i < sizeof std_modes / sizeof *std_modes; i++)
        if (std_modes[i][0] <= dw && std_modes[i][1] <= dh && (std_modes[i][0] != dw || std_modes[i][1] != dh)) {
            out[n][0] = std_modes[i][0];
            out[n][1] = std_modes[i][1];
            n++;
        }
    return n;
}

static void fill_mode(SDL_DisplayMode *m, int w, int h)
{
    memset(m, 0, sizeof *m);
    m->format = SDL_PIXELFORMAT_RGB888;
    m->w = w;
    m->h = h;
    m->refresh_rate = 60;
}

int SDL_GetNumVideoDisplays(void) { return 1; }

int SDL_GetNumDisplayModes(int display)
{
    int modes[16][2];
    return display == 0 ? mode_list(modes) : set_error("no such display");
}

int SDL_GetDisplayMode(int display, int index, SDL_DisplayMode *m)
{
    int modes[16][2];
    int n = mode_list(modes);
    if (display != 0 || index < 0 || index >= n) return set_error("no such display mode");
    fill_mode(m, modes[index][0], modes[index][1]);
    return 0;
}

int SDL_GetDesktopDisplayMode(int display, SDL_DisplayMode *m)
{
    int w, h;
    if (display != 0) return set_error("no such display");
    desktop_size(&w, &h);
    fill_mode(m, w, h);
    return 0;
}

int SDL_GetCurrentDisplayMode(int display, SDL_DisplayMode *m) { return SDL_GetDesktopDisplayMode(display, m); }

int SDL_GetWindowDisplayIndex(SDL_Window *w) { return w ? 0 : set_error("no window"); }

int SDL_GetWindowDisplayMode(SDL_Window *w, SDL_DisplayMode *m)
{
    if (!w) return set_error("no window");
    fill_mode(m, w->w, w->h);
    return 0;
}

int SDL_SetWindowDisplayMode(SDL_Window *w, const SDL_DisplayMode *m) { return 0; }

/* ---- windows ---- */

static const char *class_name = "ioquake3";

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags)
{
    static int registered;
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = wndproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = class_name;
        if (!RegisterClassA(&wc)) {
            set_error("RegisterClass failed");
            return NULL;
        }
        registered = 1;
    }
    DWORD style = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS)) ? WS_POPUP
                : (flags & SDL_WINDOW_RESIZABLE) ? WS_OVERLAPPEDWINDOW
                : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX);
    RECT r = { 0, 0, w, h };
    AdjustWindowRect(&r, style, FALSE);
    if (flags & SDL_WINDOW_FULLSCREEN) x = y = 0;
    if (SDL_WINDOWPOS_ISUNDEFINED(x) || SDL_WINDOWPOS_ISCENTERED(x)) x = CW_USEDEFAULT;
    if (SDL_WINDOWPOS_ISUNDEFINED(y) || SDL_WINDOWPOS_ISCENTERED(y)) y = CW_USEDEFAULT;
    SDL_Window *win = calloc(1, sizeof *win);
    win->w = w;
    win->h = h;
    win->brightness = 1.0f;
    win->flags = (flags & ~SDL_WINDOW_SHOWN) | SDL_WINDOW_HIDDEN;
    the_window = win;
    win->hwnd = CreateWindowExA(0, class_name, title ? title : "", style | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, GetModuleHandleA(NULL), NULL);
    if (!win->hwnd) {
        free(win);
        the_window = NULL;
        set_error("CreateWindow failed");
        return NULL;
    }
    win->hdc = GetDC(win->hwnd);
    if (!(flags & SDL_WINDOW_HIDDEN)) SDL_ShowWindow(win);
    return win;
}

void SDL_ShowWindow(SDL_Window *w)
{
    if (!w) return;
    ShowWindow(w->hwnd, SW_SHOW);
    SetForegroundWindow(w->hwnd);
    SetFocus(w->hwnd);
    w->flags = (w->flags & ~SDL_WINDOW_HIDDEN) | SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_MOUSE_FOCUS;
}

void SDL_DestroyWindow(SDL_Window *w)
{
    if (!w) return;
    if (relative_mode) ClipCursor(NULL);
    ReleaseDC(w->hwnd, w->hdc);
    DestroyWindow(w->hwnd);
    if (the_window == w) the_window = NULL;
    free(w);
}

Uint32 SDL_GetWindowFlags(SDL_Window *w) { return w ? w->flags : 0; }

void SDL_GetWindowPosition(SDL_Window *w, int *x, int *y)
{
    RECT r = { 0, 0, 0, 0 };
    if (w) GetWindowRect(w->hwnd, &r);
    if (x) *x = r.left;
    if (y) *y = r.top;
}

void SDL_GetWindowSize(SDL_Window *w, int *pw, int *ph)
{
    if (pw) *pw = w ? w->w : 0;
    if (ph) *ph = w ? w->h : 0;
}

void SDL_SetWindowIcon(SDL_Window *w, SDL_Surface *icon) { }
void SDL_SetWindowTitle(SDL_Window *w, const char *t) { if (w) SetWindowTextA(w->hwnd, t); }

void SDL_MinimizeWindow(SDL_Window *w)
{
    if (w) ShowWindow(w->hwnd, SW_MINIMIZE);
}

int SDL_SetWindowFullscreen(SDL_Window *w, Uint32 flags)
{
    if (!w) return set_error("no window");
    w->flags = (w->flags & ~SDL_WINDOW_FULLSCREEN_DESKTOP) | (flags & SDL_WINDOW_FULLSCREEN_DESKTOP);
    return 0;
}

/* Hardware gamma: winrun's OpenGL has none, so the game brightens its
   textures instead (r_overBrightBits, r_intensity), as on a driver
   without gamma ramps. */
int SDL_SetWindowBrightness(SDL_Window *w, float b) { return set_error("no gamma ramps"); }
int SDL_SetWindowGammaRamp(SDL_Window *w, const Uint16 *r, const Uint16 *g, const Uint16 *b)
{
    return set_error("no gamma ramps");
}

/* ---- surfaces: only the window icon uses one ---- */

SDL_Surface *SDL_CreateRGBSurfaceFrom(void *pixels, int w, int h, int depth, int pitch,
                                      Uint32 rm, Uint32 gm, Uint32 bm, Uint32 am)
{
    SDL_Surface *s = calloc(1, sizeof *s);
    s->w = w;
    s->h = h;
    s->pitch = pitch;
    s->pixels = pixels;
    s->refcount = 1;
    s->flags = SDL_PREALLOC;
    return s;
}

void SDL_FreeSurface(SDL_Surface *s) { free(s); }

/* ---- OpenGL ---- */

static int gl_attr[SDL_GL_FLOATBUFFERS + 1];
static HMODULE opengl32;

void SDL_GL_ResetAttributes(void)
{
    memset(gl_attr, 0, sizeof gl_attr);
    gl_attr[SDL_GL_RED_SIZE] = gl_attr[SDL_GL_GREEN_SIZE] = gl_attr[SDL_GL_BLUE_SIZE] = 3;
    gl_attr[SDL_GL_DEPTH_SIZE] = 16;
    gl_attr[SDL_GL_DOUBLEBUFFER] = 1;
    gl_attr[SDL_GL_ACCELERATED_VISUAL] = -1;
    gl_attr[SDL_GL_CONTEXT_MAJOR_VERSION] = 2;
}

int SDL_GL_SetAttribute(SDL_GLattr a, int v)
{
    if ((unsigned)a > SDL_GL_FLOATBUFFERS) return set_error("unknown OpenGL attribute");
    gl_attr[a] = v;
    return 0;
}

int SDL_GL_GetAttribute(SDL_GLattr a, int *v)
{
    if ((unsigned)a > SDL_GL_FLOATBUFFERS) return set_error("unknown OpenGL attribute");
    *v = gl_attr[a];
    return 0;
}

SDL_GLContext SDL_GL_CreateContext(SDL_Window *w)
{
    PIXELFORMATDESCRIPTOR pfd;
    if (!w) {
        set_error("no window");
        return NULL;
    }
    /* winrun's OpenGL 1.x renderer: a core or ES context is not on offer,
       so the game falls back to the compatibility one it asks for last */
    if (gl_attr[SDL_GL_CONTEXT_PROFILE_MASK] & (SDL_GL_CONTEXT_PROFILE_CORE | SDL_GL_CONTEXT_PROFILE_ES)) {
        set_error("only a compatibility OpenGL context is available");
        return NULL;
    }
    if (gl_attr[SDL_GL_CONTEXT_MAJOR_VERSION] > 1) {
        set_error("OpenGL 1.5 is the newest version available");
        return NULL;
    }
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | (gl_attr[SDL_GL_DOUBLEBUFFER] ? PFD_DOUBLEBUFFER : 0);
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.cAlphaBits = (BYTE)gl_attr[SDL_GL_ALPHA_SIZE];
    pfd.cDepthBits = (BYTE)gl_attr[SDL_GL_DEPTH_SIZE];
    pfd.cStencilBits = (BYTE)gl_attr[SDL_GL_STENCIL_SIZE];
    pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(w->hdc, &pfd);
    if (!pf || !SetPixelFormat(w->hdc, pf, &pfd)) {
        set_error("no pixel format");
        return NULL;
    }
    HGLRC rc = wglCreateContext(w->hdc);
    if (!rc || !wglMakeCurrent(w->hdc, rc)) {
        set_error("wglCreateContext failed");
        return NULL;
    }
    if (!opengl32) opengl32 = LoadLibraryA("opengl32.dll");
    return (SDL_GLContext)rc;
}

int SDL_GL_MakeCurrent(SDL_Window *w, SDL_GLContext c)
{
    return wglMakeCurrent(w ? w->hdc : NULL, (HGLRC)c) ? 0 : set_error("wglMakeCurrent failed");
}

void SDL_GL_DeleteContext(SDL_GLContext c)
{
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext((HGLRC)c);
}

void SDL_GL_SwapWindow(SDL_Window *w)
{
    if (w) SwapBuffers(w->hdc);
}

int SDL_GL_SetSwapInterval(int n) { return n ? set_error("no vertical sync") : 0; }
int SDL_GL_GetSwapInterval(void) { return 0; }

void *SDL_GL_GetProcAddress(const char *name)
{
    void *p = (void *)wglGetProcAddress(name);
    if (!p) {
        if (!opengl32) opengl32 = LoadLibraryA("opengl32.dll");
        if (opengl32) p = (void *)GetProcAddress(opengl32, name);
    }
    return p;
}

SDL_bool SDL_GL_ExtensionSupported(const char *ext)
{
    typedef const unsigned char *(WINAPI *get_string_fn)(unsigned);
    get_string_fn get_string = (get_string_fn)SDL_GL_GetProcAddress("glGetString");
    const char *all = get_string ? (const char *)get_string(0x1F03) : NULL;    /* GL_EXTENSIONS */
    size_t n = strlen(ext);
    if (!all || !n || strchr(ext, ' ')) return SDL_FALSE;
    for (const char *p = all; (p = strstr(p, ext)); p += n)
        if ((p == all || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return SDL_TRUE;
    return SDL_FALSE;
}

/* ---- joysticks and game controllers: none ---- */

int SDL_NumJoysticks(void) { return 0; }
SDL_bool SDL_IsGameController(int i) { return SDL_FALSE; }
const char *SDL_JoystickNameForIndex(int i) { set_error("no joysticks"); return NULL; }
SDL_Joystick *SDL_JoystickOpen(int i) { set_error("no joysticks"); return NULL; }
void SDL_JoystickClose(SDL_Joystick *j) { }
int SDL_JoystickNumAxes(SDL_Joystick *j) { return 0; }
int SDL_JoystickNumBalls(SDL_Joystick *j) { return 0; }
int SDL_JoystickNumButtons(SDL_Joystick *j) { return 0; }
int SDL_JoystickNumHats(SDL_Joystick *j) { return 0; }
Sint16 SDL_JoystickGetAxis(SDL_Joystick *j, int a) { return 0; }
int SDL_JoystickGetBall(SDL_Joystick *j, int b, int *dx, int *dy) { return -1; }
Uint8 SDL_JoystickGetButton(SDL_Joystick *j, int b) { return 0; }
Uint8 SDL_JoystickGetHat(SDL_Joystick *j, int h) { return SDL_HAT_CENTERED; }
void SDL_JoystickUpdate(void) { }
int SDL_JoystickEventState(int s) { return SDL_IGNORE; }
SDL_GameController *SDL_GameControllerOpen(int i) { set_error("no game controllers"); return NULL; }
void SDL_GameControllerClose(SDL_GameController *c) { }
void SDL_GameControllerUpdate(void) { }
int SDL_GameControllerEventState(int s) { return SDL_IGNORE; }
Uint8 SDL_GameControllerGetButton(SDL_GameController *c, SDL_GameControllerButton b) { return 0; }
Sint16 SDL_GameControllerGetAxis(SDL_GameController *c, SDL_GameControllerAxis a) { return 0; }

/* ---- audio: a callback fed into waveOut by a thread of its own ---- */

#define NBUF 4

static struct {
    SDL_AudioSpec spec;
    HWAVEOUT wo;
    HANDLE event, thread;
    WAVEHDR hdr[NBUF];
    Uint8 *mem;
    CRITICAL_SECTION lock;
    volatile LONG paused, quit;
    int open;
} au;

static DWORD WINAPI audio_thread(void *arg)
{
    int next = 0;
    while (!au.quit) {
        WAVEHDR *h = &au.hdr[next];
        if (!(h->dwFlags & WHDR_DONE)) {
            WaitForSingleObject(au.event, 50);
            continue;
        }
        if (au.paused) memset(h->lpData, au.spec.silence, h->dwBufferLength);
        else {
            EnterCriticalSection(&au.lock);
            au.spec.callback(au.spec.userdata, (Uint8 *)h->lpData, (int)h->dwBufferLength);
            LeaveCriticalSection(&au.lock);
        }
        waveOutWrite(au.wo, h, sizeof *h);
        next = (next + 1) % NBUF;
    }
    return 0;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(const char *device, int iscapture, const SDL_AudioSpec *want,
                                      SDL_AudioSpec *have, int allowed)
{
    WAVEFORMATEX fmt;
    if (iscapture) {
        set_error("no audio capture");
        return 0;
    }
    if (au.open) {
        set_error("the audio device is already open");
        return 0;
    }
    au.spec = *want;
    if (au.spec.format != AUDIO_U8 && au.spec.format != AUDIO_S16LSB) au.spec.format = AUDIO_S16LSB;
    if (au.spec.channels < 1 || au.spec.channels > 2) au.spec.channels = 2;
    if (!au.spec.freq) au.spec.freq = 22050;
    if (!au.spec.samples) au.spec.samples = 1024;
    au.spec.silence = au.spec.format == AUDIO_U8 ? 0x80 : 0;
    au.spec.size = au.spec.samples * au.spec.channels * SDL_AUDIO_BITSIZE(au.spec.format) / 8;
    memset(&fmt, 0, sizeof fmt);
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = au.spec.channels;
    fmt.nSamplesPerSec = au.spec.freq;
    fmt.wBitsPerSample = SDL_AUDIO_BITSIZE(au.spec.format);
    fmt.nBlockAlign = fmt.nChannels * fmt.wBitsPerSample / 8;
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    au.event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (waveOutOpen(&au.wo, WAVE_MAPPER, &fmt, (DWORD_PTR)au.event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        CloseHandle(au.event);
        set_error("waveOutOpen failed");
        return 0;
    }
    au.mem = calloc(NBUF, au.spec.size);
    for (int i = 0; i < NBUF; i++) {
        WAVEHDR *h = &au.hdr[i];
        memset(h, 0, sizeof *h);
        h->lpData = (LPSTR)(au.mem + i * au.spec.size);
        h->dwBufferLength = au.spec.size;
        memset(h->lpData, au.spec.silence, au.spec.size);
        waveOutPrepareHeader(au.wo, h, sizeof *h);
        h->dwFlags |= WHDR_DONE;
    }
    InitializeCriticalSection(&au.lock);
    au.paused = 1;
    au.quit = 0;
    au.open = 1;
    au.thread = CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
    if (have) *have = au.spec;
    return 2;
}

void SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause) { if (dev == 2) au.paused = pause; }
void SDL_LockAudioDevice(SDL_AudioDeviceID dev) { if (dev == 2 && au.open) EnterCriticalSection(&au.lock); }
void SDL_UnlockAudioDevice(SDL_AudioDeviceID dev) { if (dev == 2 && au.open) LeaveCriticalSection(&au.lock); }

void SDL_CloseAudioDevice(SDL_AudioDeviceID dev)
{
    if (dev != 2 || !au.open) return;
    au.quit = 1;
    SetEvent(au.event);
    WaitForSingleObject(au.thread, INFINITE);
    CloseHandle(au.thread);
    waveOutReset(au.wo);
    for (int i = 0; i < NBUF; i++) waveOutUnprepareHeader(au.wo, &au.hdr[i], sizeof au.hdr[i]);
    waveOutClose(au.wo);
    CloseHandle(au.event);
    DeleteCriticalSection(&au.lock);
    free(au.mem);
    au.open = 0;
}

Uint32 SDL_GetQueuedAudioSize(SDL_AudioDeviceID dev) { return 0; }
Uint32 SDL_DequeueAudio(SDL_AudioDeviceID dev, void *data, Uint32 len) { return 0; }
void SDL_ClearQueuedAudio(SDL_AudioDeviceID dev) { }

/* ---- the program's entry ---- */

static int split_args(char *s, char **argv, int max)
{
    int n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        char *out = s, *start = s;
        int quoted = 0;
        while (*s && (quoted || (*s != ' ' && *s != '\t'))) {
            if (*s == '"') {
                quoted = !quoted;
                s++;
            } else *out++ = *s++;
        }
        if (*s) s++;
        *out = 0;
        if (n < max - 1) argv[n++] = start;
    }
    argv[n] = NULL;
    return n;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    static char *argv[256];
    static char exe[MAX_PATH];
    char *line = strdup(cmd ? cmd : "");
    GetModuleFileNameA(NULL, exe, sizeof exe);
    argv[0] = exe;
    int argc = 1 + split_args(line, argv + 1, 255);
    SDL_GL_ResetAttributes();
    return SDL_main(argc, argv);
}
