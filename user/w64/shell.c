/*
 * shell.c: where the shell keeps things.  The known folders (by
 * KNOWNFOLDERID, Vista's way) and the CSIDL numbers before them name
 * the same places: the user's folders under USERPROFILE and APPDATA,
 * which winrun sets from HOME, and the system's under C:\Windows and
 * C:\Program Files.  A folder that is asked to be made is made.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "w64.h"

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

WINAPI DWORD k32_GetEnvironmentVariableA(const char *name, char *buf, DWORD cap);
WINAPI void *ole32_CoTaskMemAlloc(SIZE_T n);

#define E_INVALIDARG ((LONG)0x80070057)
#define E_FAIL ((LONG)0x80004005)
#define E_OUTOFMEMORY ((LONG)0x8007000E)

enum place { P_NONE, P_PROFILE, P_APPDATA, P_LOCALAPPDATA, P_WINDOWS, P_SYSTEM, P_PROGRAMFILES, P_PROGRAMDATA,
             P_TEMP };

/* each folder: the place it is under, and the folder below that */
struct folder {
    int csidl;              /* -1: none */
    struct guid id;
    enum place place;
    const char *sub;
};

static const struct folder folders[] = {
    {0x1a, {0x3EB685DB, 0x65F9, 0x4CF6, {0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D}}, P_APPDATA, NULL},
    {0x1c, {0xF1B32785, 0x6FBA, 0x4FCF, {0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}}, P_LOCALAPPDATA, NULL},
    {-1, {0xA520A1A4, 0x1780, 0x4FF6, {0xBD, 0x18, 0x16, 0x73, 0x43, 0xC5, 0xAF, 0x16}}, P_PROFILE, "AppData\\LocalLow"},
    {0x28, {0x5E6C858F, 0x0E22, 0x4760, {0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73}}, P_PROFILE, NULL},
    {0x05, {0xFDD39AD0, 0x238F, 0x46AF, {0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7}}, P_PROFILE, "Documents"},
    {0x10, {0xB4BFCC3A, 0xDB2C, 0x424C, {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}}, P_PROFILE, "Desktop"},
    {0x00, {0xB4BFCC3A, 0xDB2C, 0x424C, {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}}, P_PROFILE, "Desktop"},
    {-1, {0x374DE290, 0x123F, 0x4565, {0x91, 0x64, 0x39, 0xC4, 0x92, 0x5E, 0x46, 0x7B}}, P_PROFILE, "Downloads"},
    {0x0d, {0x4BD8D571, 0x6D19, 0x48D3, {0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43}}, P_PROFILE, "Music"},
    {0x27, {0x33E28130, 0x4E1E, 0x4676, {0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB}}, P_PROFILE, "Pictures"},
    {0x0e, {0x18989B1D, 0x99B5, 0x455B, {0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC}}, P_PROFILE, "Videos"},
    {0x24, {0xF38BF404, 0x1D43, 0x42F2, {0x93, 0x05, 0x67, 0xDE, 0x0B, 0x28, 0xFC, 0x23}}, P_WINDOWS, NULL},
    {0x25, {0x1AC14E77, 0x02E7, 0x4E5D, {0xB7, 0x44, 0x2E, 0xB1, 0xAE, 0x51, 0x98, 0xB7}}, P_SYSTEM, NULL},
    {0x14, {0xFD228CB7, 0xAE11, 0x4AE3, {0x86, 0x4C, 0x16, 0xF3, 0x91, 0x0A, 0xB8, 0xFE}}, P_WINDOWS, "Fonts"},
    {0x26, {0x905E63B6, 0xC1BF, 0x494E, {0xB2, 0x9C, 0x65, 0xB7, 0x32, 0xD3, 0xD2, 0x1A}}, P_PROGRAMFILES, NULL},
    {0x2a, {0x7C5A40EF, 0xA0FB, 0x4BFC, {0x87, 0x4A, 0xC0, 0xF2, 0xE0, 0xB9, 0xFA, 0x8E}}, P_PROGRAMFILES, NULL},
    {0x2b, {0xF7F1ED05, 0x9F6D, 0x47A2, {0xAA, 0xAE, 0x29, 0xD3, 0x17, 0xC6, 0xF0, 0x66}}, P_PROGRAMFILES, "Common Files"},
    {0x23, {0x62AB5D82, 0xFDC1, 0x4DC3, {0xA9, 0xDD, 0x07, 0x0D, 0x1D, 0x49, 0x5D, 0x97}}, P_PROGRAMDATA, NULL},
    {0x07, {0xB97D20BB, 0xF46A, 0x4C97, {0xBA, 0x10, 0x5E, 0x36, 0x08, 0x43, 0x08, 0x54}}, P_APPDATA,
     "Microsoft\\Windows\\Start Menu\\Programs\\Startup"},
    {0x02, {0xA77F5D77, 0x2E2B, 0x44C3, {0xA6, 0xA2, 0xAB, 0xA6, 0x01, 0x05, 0x4A, 0x51}}, P_APPDATA,
     "Microsoft\\Windows\\Start Menu\\Programs"},
    {0x0b, {0x625B53C3, 0xAB48, 0x4EC1, {0xBA, 0x1F, 0xA1, 0xEF, 0x41, 0x46, 0xFC, 0x19}}, P_APPDATA,
     "Microsoft\\Windows\\Start Menu"},
    {0x06, {0x1777F761, 0x68AD, 0x4D8A, {0x87, 0xBD, 0x30, 0xB7, 0x59, 0xFA, 0x33, 0xDD}}, P_PROFILE, "Favorites"},
    {0x20, {0x352481E8, 0x33BE, 0x4251, {0xBA, 0x85, 0x60, 0x07, 0xCA, 0xED, 0xCF, 0x9D}}, P_LOCALAPPDATA,
     "Microsoft\\Windows\\INetCache"},
    {0x21, {0x2B0F765D, 0xC0E9, 0x4171, {0x90, 0x8E, 0x08, 0xA6, 0x11, 0xB8, 0x4F, 0xF6}}, P_LOCALAPPDATA,
     "Microsoft\\Windows\\INetCookies"},
    {0x22, {0xD9DC8A3B, 0xB784, 0x432E, {0xA7, 0x81, 0x5A, 0x11, 0x30, 0xA7, 0x59, 0x63}}, P_LOCALAPPDATA,
     "Microsoft\\Windows\\History"},
};

/* the folder's Windows path, or NULL; malloc'd */
static char *folder_path(const struct folder *f)
{
    char base[1024];
    const char *v = NULL;
    switch (f->place) {
    case P_PROFILE: v = "USERPROFILE"; break;
    case P_APPDATA: v = "APPDATA"; break;
    case P_LOCALAPPDATA: v = "LOCALAPPDATA"; break;
    case P_TEMP: v = "TEMP"; break;
    case P_WINDOWS: snprintf(base, sizeof base, "C:\\Windows"); break;
    case P_SYSTEM: snprintf(base, sizeof base, "C:\\Windows\\System32"); break;
    case P_PROGRAMFILES: snprintf(base, sizeof base, "C:\\Program Files"); break;
    case P_PROGRAMDATA: snprintf(base, sizeof base, "C:\\ProgramData"); break;
    case P_NONE: return NULL;
    }
    if (v) {
        DWORD n = k32_GetEnvironmentVariableA(v, base, sizeof base);
        if (!n || n >= sizeof base) return NULL;
    }
    char *r;
    if (asprintf(&r, "%s%s%s", base, f->sub ? "\\" : "", f->sub ? f->sub : "") < 0) return NULL;
    return r;
}

/* make the folder and those above it */
static void make_folder(const char *win)
{
    char *u = win_to_unix(win);
    if (!u) return;
    for (char *c = u + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(u, 0755);
            *c = '/';
        }
    mkdir(u, 0755);
    free(u);
}

static const struct folder *by_csidl(int csidl)
{
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++)
        if (folders[i].csidl == csidl) return &folders[i];
    return NULL;
}

static const struct folder *by_id(const struct guid *id)
{
    for (size_t i = 0; id && i < sizeof folders / sizeof *folders; i++)
        if (!memcmp(&folders[i].id, id, sizeof *id)) return &folders[i];
    return NULL;
}

#define CSIDL_FLAG_CREATE 0x8000
#define KF_FLAG_CREATE 0x8000

/* SHGetFolderPathW: MAX_PATH characters at out */
WINAPI LONG shell32_SHGetFolderPathW(HANDLE hwnd, int csidl, HANDLE token, DWORD flags, WCHAR *out)
{
    const struct folder *f = by_csidl(csidl & 0xff);
    char *p = f ? folder_path(f) : NULL;
    if (!p) {
        if (out) out[0] = 0;
        return E_INVALIDARG;
    }
    if (csidl & CSIDL_FLAG_CREATE) make_folder(p);
    size_t n;
    WCHAR *w = u2w(p, -1, &n);
    free(p);
    if (!w) return E_OUTOFMEMORY;
    if (n >= 260) {
        free(w);
        return E_FAIL;
    }
    memcpy(out, w, (n + 1) * 2);
    free(w);
    return 0;
}

WINAPI BOOL shell32_SHGetSpecialFolderPathW(HANDLE hwnd, WCHAR *out, int csidl, BOOL create)
{
    return shell32_SHGetFolderPathW(hwnd, csidl | (create ? CSIDL_FLAG_CREATE : 0), NULL, 0, out) == 0;
}

WINAPI LONG shell32_SHGetKnownFolderPath(const struct guid *id, DWORD flags, HANDLE token, WCHAR **out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    const struct folder *f = by_id(id);
    char *p = f ? folder_path(f) : NULL;
    if (!p) return (LONG)0x80070002;           /* HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) */
    if (flags & KF_FLAG_CREATE) make_folder(p);
    size_t n;
    WCHAR *w = u2w(p, -1, &n);
    free(p);
    if (!w) return E_OUTOFMEMORY;
    *out = ole32_CoTaskMemAlloc((n + 1) * 2);
    if (*out) memcpy(*out, w, (n + 1) * 2);
    free(w);
    return *out ? 0 : E_OUTOFMEMORY;
}

/* ---- the process's AppUserModelID (how the taskbar groups windows) ---- */

static WCHAR *app_id;

WINAPI LONG shell32_SetCurrentProcessExplicitAppUserModelID(const WCHAR *id)
{
    if (!id) return E_INVALIDARG;
    size_t n = wlen(id);
    WCHAR *c = malloc((n + 1) * 2);
    if (!c) return E_OUTOFMEMORY;
    memcpy(c, id, (n + 1) * 2);
    free(app_id);
    app_id = c;
    return 0;
}

WINAPI LONG shell32_GetCurrentProcessExplicitAppUserModelID(WCHAR **out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!app_id) return E_FAIL;     /* none set */
    size_t n = wlen(app_id);
    *out = ole32_CoTaskMemAlloc((n + 1) * 2);
    if (!*out) return E_OUTOFMEMORY;
    memcpy(*out, app_id, (n + 1) * 2);
    return 0;
}

/* ---- telling the shell, which has no taskbar, tray or recent list ---- */

WINAPI void shell32_SHChangeNotify(LONG event, UINT flags, const void *a, const void *b) {}
WINAPI void shell32_SHAddToRecentDocs(UINT flags, const void *pv) {}

WINAPI BOOL shell32_Shell_NotifyIconW(DWORD msg, void *data)
{
    return FALSE;
}

/* QUNS_ACCEPTS_NOTIFICATIONS: nothing is in full screen or presenting */
WINAPI LONG shell32_SHQueryUserNotificationState(int *state)
{
    if (!state) return E_INVALIDARG;
    *state = 5;
    return 0;
}

/* no shell icons or file type names: nothing is filled in */
WINAPI ULONG_PTR shell32_SHGetFileInfoW(const WCHAR *path, DWORD attrs, void *info, UINT size, UINT flags)
{
    if (info && size) memset(info, 0, size);
    return 0;
}

WINAPI LONG shell32_SHGetStockIconInfo(int id, UINT flags, void *info)
{
    return E_FAIL;
}

WINAPI UINT shell32_DragQueryFileW(HANDLE drop, UINT i, WCHAR *buf, UINT cap)
{
    return 0;                       /* no files were dropped */
}

WINAPI void shell32_DragFinish(HANDLE drop) {}
WINAPI void shell32_DragAcceptFiles(HANDLE hwnd, BOOL accept) {}

WINAPI LONG shell32_SHGetPropertyStoreForWindow(HANDLE hwnd, const void *iid, void **out)
{
    if (out) *out = NULL;
    return (LONG)0x80004001;       /* E_NOTIMPL */
}

WINAPI LONG shell32_SHCreateItemFromParsingName(const WCHAR *path, void *bc, const void *iid, void **out)
{
    if (out) *out = NULL;
    return (LONG)0x80004001;
}

WINAPI LONG shell32_SHGetKnownFolderItem(const struct guid *id, DWORD flags, HANDLE token, const void *iid, void **out)
{
    if (out) *out = NULL;
    return (LONG)0x80004001;
}

/* The user is an administrator, already elevated (security.c) */
WINAPI BOOL shell32_IsUserAnAdmin(void) { return TRUE; }

/* the shell's folder objects (IShellFolder): not there yet */
WINAPI LONG shell32_SHGetDesktopFolder(void **out)
{
    if (out) *out = NULL;
    return (LONG)0x80004001;
}

WINAPI LONG shell32_SHOpenFolderAndSelectItems(const void *pidl, UINT n, const void **items, DWORD flags)
{
    return E_FAIL;
}

/* ---- item ID lists: a path in a list of one item ----
 * An item is its size, the tag "Ditto" and the Windows path in UTF-16;
 * a zero size ends the list (the same as the 32-bit layer's). */

static const uint8_t pidl_tag[6] = {'D', 'i', 't', 't', 'o', 0};

static void *make_pidl(const WCHAR *path)
{
    size_t n = wlen(path);
    size_t cb = 2 + sizeof pidl_tag + 2 * (n + 1);
    if (cb > 0xfff0) return NULL;
    uint8_t *p = ole32_CoTaskMemAlloc(cb + 2);
    if (!p) return NULL;
    uint16_t c = (uint16_t)cb;
    memcpy(p, &c, 2);
    memcpy(p + 2, pidl_tag, sizeof pidl_tag);
    memcpy(p + 2 + sizeof pidl_tag, path, 2 * (n + 1));
    memset(p + cb, 0, 2);
    return p;
}

WINAPI void *shell32_ILCreateFromPathW(const WCHAR *path)
{
    return path ? make_pidl(path) : NULL;
}

WINAPI void shell32_ILFree(void *pidl)
{
    WINAPI void ole32_CoTaskMemFree(void *p);
    ole32_CoTaskMemFree(pidl);
}

WINAPI BOOL shell32_SHGetPathFromIDListW(const void *pidl, WCHAR *buf)
{
    const uint8_t *p = pidl;
    if (!p || !buf) return FALSE;
    uint16_t cb;
    memcpy(&cb, p, 2);
    if (cb < 2 + sizeof pidl_tag + 2 || memcmp(p + 2, pidl_tag, sizeof pidl_tag)) {
        buf[0] = 0;
        return FALSE;
    }
    size_t n = (cb - 2 - sizeof pidl_tag) / 2;
    if (n > 260) n = 260;
    memcpy(buf, p + 2 + sizeof pidl_tag, 2 * n);
    buf[n - 1] = 0;
    return TRUE;
}

WINAPI LONG shell32_SHGetSpecialFolderLocation(HANDLE hwnd, int csidl, void **out)
{
    WCHAR path[260];
    if (!out) return E_INVALIDARG;
    *out = NULL;
    LONG r = shell32_SHGetFolderPathW(hwnd, csidl, NULL, 0, path);
    if (r) return r;
    *out = make_pidl(path);
    return *out ? 0 : E_OUTOFMEMORY;
}

WINAPI LONG shell32_SHParseDisplayName(const WCHAR *name, void *bc, void **out, ULONG want, ULONG *attrs)
{
    if (!name || !out) return E_INVALIDARG;
    if (attrs) *attrs = 0;
    *out = make_pidl(name);
    return *out ? 0 : E_OUTOFMEMORY;
}

WINAPI BOOL shell32_SHGetSpecialFolderPathA(HANDLE hwnd, char *out, int csidl, BOOL create)
{
    WCHAR w[260];
    if (!shell32_SHGetSpecialFolderPathW(hwnd, w, csidl, create)) return FALSE;
    char *u = w2u(w, -1);
    if (!u) return FALSE;
    snprintf(out, 260, "%s", u);
    free(u);
    return TRUE;
}
