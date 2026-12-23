/*
 * user32.c: the clipboard, and message boxes on the console.
 *
 * Ditto's clipboard is a file every program shares: text in UTF-8 at
 * /tmp/.ditto-clipboard (or wherever DITTO_CLIPBOARD says), and any
 * other format beside it as "<file>.<format number>".  Windows'
 * three text formats (CF_TEXT, CF_OEMTEXT, CF_UNICODETEXT) are one
 * text, converted on the way out, as Windows itself does.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "w64.h"
#include "gui.h"

#define CF_TEXT 1
#define CF_OEMTEXT 7
#define CF_UNICODETEXT 13
#define CF_LOCALE 16

#define ERROR_CLIPBOARD_NOT_OPEN 1418

static pthread_mutex_t clip_lock = PTHREAD_MUTEX_INITIALIZER;
static int clip_open;
static pthread_t clip_owner;
/* what GetClipboardData handed out, freed when the clipboard changes or closes,
 * as the system owns it on Windows */
static void *handed[8];
static int nhanded;

static const char *clip_path(void)
{
    const char *p = getenv("DITTO_CLIPBOARD");
    return p && *p ? p : "/tmp/.ditto-clipboard";
}

static char *format_path(UINT fmt)
{
    char *p;
    if (fmt == CF_TEXT || fmt == CF_OEMTEXT || fmt == CF_UNICODETEXT) {
        p = strdup(clip_path());
    } else if (asprintf(&p, "%s.%u", clip_path(), fmt) < 0) {
        p = NULL;
    }
    return p;
}

static void forget_handed(void)
{
    for (int i = 0; i < nhanded; i++) free(handed[i]);
    nhanded = 0;
}

static int is_open_here(void)
{
    return clip_open && pthread_equal(clip_owner, pthread_self());
}

WINAPI BOOL user32_OpenClipboard(HANDLE window)
{
    pthread_mutex_lock(&clip_lock);
    if (clip_open && !pthread_equal(clip_owner, pthread_self())) {
        pthread_mutex_unlock(&clip_lock);
        set_error(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    clip_open = 1;
    clip_owner = pthread_self();
    pthread_mutex_unlock(&clip_lock);
    return TRUE;
}

WINAPI BOOL user32_CloseClipboard(void)
{
    pthread_mutex_lock(&clip_lock);
    if (!is_open_here()) {
        pthread_mutex_unlock(&clip_lock);
        set_error(ERROR_CLIPBOARD_NOT_OPEN);
        return FALSE;
    }
    clip_open = 0;
    pthread_mutex_unlock(&clip_lock);
    return TRUE;
}

static void remove_formats(void)
{
    const char *base = clip_path();
    unlink(base);
    char *dir = strdup(base), *slash = strrchr(dir, '/');
    const char *name = slash ? slash + 1 : base;
    if (slash) *slash = 0;
    else strcpy(dir, ".");
    char *pattern;
    if (asprintf(&pattern, "%s.", name) >= 0) {
        /* the other formats: <name>.<number> */
        for (UINT f = 1; f < 0x10000; f = f < 32 ? f + 1 : f == 32 ? 0xC000 : f + 1) {
            if (f == CF_TEXT || f == CF_OEMTEXT || f == CF_UNICODETEXT) continue;
            char *p;
            if (asprintf(&p, "%s/%s%u", dir, pattern, f) < 0) break;
            unlink(p);
            free(p);
            if (f >= 0xC010) break;     /* registered formats Ditto hands out: a few */
        }
        free(pattern);
    }
    free(dir);
}

WINAPI BOOL user32_EmptyClipboard(void)
{
    pthread_mutex_lock(&clip_lock);
    if (!is_open_here()) {
        pthread_mutex_unlock(&clip_lock);
        set_error(ERROR_CLIPBOARD_NOT_OPEN);
        return FALSE;
    }
    remove_formats();
    forget_handed();
    pthread_mutex_unlock(&clip_lock);
    return TRUE;
}

static int write_file(const char *path, const void *data, size_t n)
{
    char *tmp;
    if (asprintf(&tmp, "%s.%d.tmp", path, (int)getpid()) < 0) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        free(tmp);
        return -1;
    }
    const char *p = data;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            free(tmp);
            return -1;
        }
        p += w;
        n -= w;
    }
    close(fd);
    int r = rename(tmp, path);
    free(tmp);
    return r;
}

static char *read_file(const char *path, size_t *n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = 4096, len = 0;
    char *b = malloc(cap + 1);
    for (;;) {
        if (len == cap) {
            cap *= 2;
            char *nb = realloc(b, cap + 1);
            if (!nb) {
                free(b);
                close(fd);
                return NULL;
            }
            b = nb;
        }
        ssize_t r = read(fd, b + len, cap - len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        len += r;
    }
    close(fd);
    b[len] = 0;
    *n = len;
    return b;
}

/* SetClipboardData: the text goes to the shared file */
WINAPI HANDLE user32_SetClipboardData(UINT fmt, HANDLE mem)
{
    pthread_mutex_lock(&clip_lock);
    if (!is_open_here()) {
        pthread_mutex_unlock(&clip_lock);
        set_error(ERROR_CLIPBOARD_NOT_OPEN);
        return NULL;
    }
    if (!mem) {
        /* delayed rendering: Ditto has no owner window to ask later */
        pthread_mutex_unlock(&clip_lock);
        set_error(ERROR_NOT_SUPPORTED);
        return NULL;
    }
    size_t size = malloc_usable_size(mem);
    int r;
    char *path = format_path(fmt);
    if (fmt == CF_UNICODETEXT) {
        const WCHAR *w = mem;
        size_t n = 0;
        while (n * 2 + 1 < size && w[n]) n++;
        char *u = w2u(w, n);
        r = u ? write_file(path, u, strlen(u)) : -1;
        free(u);
    } else if (fmt == CF_TEXT || fmt == CF_OEMTEXT) {
        /* Ditto's code page is UTF-8 */
        r = write_file(path, mem, strnlen(mem, size));
    } else {
        r = write_file(path, mem, size);
    }
    free(path);
    pthread_mutex_unlock(&clip_lock);
    if (r < 0) {
        fail_errno();
        return NULL;
    }
    /* the block is the clipboard's now; Ditto keeps it rather than free
     * it, since a program that frees it anyway would free it twice */
    return mem;
}

WINAPI HANDLE user32_GetClipboardData(UINT fmt)
{
    pthread_mutex_lock(&clip_lock);
    if (!is_open_here()) {
        pthread_mutex_unlock(&clip_lock);
        set_error(ERROR_CLIPBOARD_NOT_OPEN);
        return NULL;
    }
    char *path = format_path(fmt);
    size_t n = 0;
    char *data = path ? read_file(path, &n) : NULL;
    free(path);
    void *out = NULL;
    if (!data) {
        set_error(ERROR_FILE_NOT_FOUND);
    } else if (fmt == CF_UNICODETEXT) {
        size_t wl;
        out = u2w(data, n, &wl);
        free(data);
    } else if (fmt == CF_LOCALE) {
        free(data);
        DWORD *lcid = malloc(4);
        *lcid = 0x412;
        out = lcid;
    } else {
        out = data;     /* text keeps the NUL read_file put after it */
    }
    if (out) {
        if (nhanded == 8) {
            free(handed[0]);
            memmove(handed, handed + 1, 7 * sizeof *handed);
            nhanded--;
        }
        handed[nhanded++] = out;
    }
    pthread_mutex_unlock(&clip_lock);
    return out;
}

WINAPI BOOL user32_IsClipboardFormatAvailable(UINT fmt)
{
    char *path = format_path(fmt);
    struct stat st;
    BOOL r = path && !stat(path, &st);
    free(path);
    return r;
}

WINAPI int user32_CountClipboardFormats(void)
{
    return user32_IsClipboardFormatAvailable(CF_TEXT) ? 3 : 0;
}

WINAPI UINT user32_EnumClipboardFormats(UINT prev)
{
    static const UINT text[] = {CF_UNICODETEXT, CF_TEXT, CF_OEMTEXT, 0};
    if (!user32_IsClipboardFormatAvailable(CF_TEXT)) return 0;
    if (!prev) return text[0];
    for (int i = 0; text[i]; i++)
        if (text[i] == prev) return text[i + 1];
    return 0;
}

WINAPI DWORD user32_GetClipboardSequenceNumber(void)
{
    struct stat st;
    if (stat(clip_path(), &st)) return 0;
    return (DWORD)(st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000);
}

WINAPI HANDLE user32_GetClipboardOwner(void) { return NULL; }
WINAPI HANDLE user32_GetOpenClipboardWindow(void) { return NULL; }

static UINT next_format = 0xC000;
WINAPI UINT user32_RegisterClipboardFormatW(const WCHAR *name)
{
    return __atomic_fetch_add(&next_format, 1, __ATOMIC_SEQ_CST);
}
WINAPI UINT user32_RegisterClipboardFormatA(const char *name)
{
    return __atomic_fetch_add(&next_format, 1, __ATOMIC_SEQ_CST);
}

/* ---- message boxes, on the console ---- */

#define MB_TYPEMASK 0xf
#define MB_OK 0
#define MB_OKCANCEL 1
#define MB_YESNOCANCEL 3
#define MB_YESNO 4
#define IDOK 1
#define IDCANCEL 2
#define IDYES 6
#define IDNO 7

static int korean(void)
{
    const char *l = getenv("LANG");
    return !(l && !strncmp(l, "en", 2));
}

/* A program without a window still gets its message to the person:
 * written to the console's error stream, with the answer read there
 * when there is a terminal to ask. */
static int message_box(const char *text, const char *caption, UINT type)
{
    char *m;
    if (asprintf(&m, "\n[%s]\n%s\n", caption ? caption : (korean() ? "오류" : "Error"), text ? text : "") < 0)
        return 0;
    if (write(2, m, strlen(m)) < 0) {
    }
    free(m);
    UINT t = type & MB_TYPEMASK;
    if (t == MB_OK) return IDOK;
    if (!isatty(0)) return t == MB_OKCANCEL ? IDOK : IDYES;
    const char *ask = t == MB_OKCANCEL ? (korean() ? "확인(y) / 취소(n)? " : "OK (y) / Cancel (n)? ")
                                       : (korean() ? "예(y) / 아니요(n)? " : "Yes (y) / No (n)? ");
    if (write(2, ask, strlen(ask)) < 0) {
    }
    char c = 0, line[64];
    ssize_t n = read(0, line, sizeof line);
    if (n > 0) c = line[0];
    int yes = c == 'y' || c == 'Y' || c == '\n';
    if (t == MB_OKCANCEL) return yes ? IDOK : IDCANCEL;
    return yes ? IDYES : t == MB_YESNOCANCEL && c != 'n' && c != 'N' ? IDCANCEL : IDNO;
}

WINAPI int user32_MessageBoxW(HANDLE w, const WCHAR *text, const WCHAR *caption, UINT type)
{
    if (getenv("WINRUN_HEADLESS")) {
        /* with no screen to look at, the box's words go to stderr too */
        char *t = text ? w2u(text, -1) : NULL, *c = caption ? w2u(caption, -1) : NULL;
        fprintf(stderr, "winrun: message box \"%s\": %s\n", c ? c : "", t ? t : "");
        free(t);
        free(c);
    }
    int r = gui_message_box(w, text, caption, type);
    if (r >= 0) return r;
    char *t = text ? w2u(text, -1) : NULL, *c = caption ? w2u(caption, -1) : NULL;
    r = message_box(t, c, type);
    free(t);
    free(c);
    return r;
}

WINAPI int user32_MessageBoxExW(HANDLE w, const WCHAR *text, const WCHAR *caption, UINT type, WORD lang)
{
    return user32_MessageBoxW(w, text, caption, type);
}

/* the A forms go through the W one, so the box is the same either way */
static WCHAR *a2w_box(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s);
    WCHAR *w = calloc(n + 1, sizeof(WCHAR));
    if (!w) return NULL;
    int bad;
    size_t k = utf8_to_utf16(s, n, w, n, &bad);
    w[k] = 0;
    return w;
}

WINAPI int user32_MessageBoxA(HANDLE w, const char *text, const char *caption, UINT type)
{
    static const WCHAR none[1] = { 0 };
    WCHAR *t = a2w_box(text), *c = a2w_box(caption);
    int r = user32_MessageBoxW(w, t ? t : text ? none : NULL, c, type);
    free(t);
    free(c);
    return r;
}

WINAPI int user32_MessageBoxExA(HANDLE w, const char *text, const char *caption, UINT type, WORD lang)
{
    return user32_MessageBoxA(w, text, caption, type);
}

WINAPI BOOL user32_MessageBeep(UINT type)
{
    if (write(2, "\a", 1) < 0) {
    }
    return TRUE;
}


/* ---- window stations and desktops ----
 * Ditto's window system is one window station, WinSta0, with one
 * desktop, Default, that every program draws on.  Their handles are
 * fixed; no other station or desktop can be made (a sandbox that would
 * put its children on a desktop of their own then keeps them on this
 * one). */

#define WINSTA0 ((HANDLE)(intptr_t)0x5f00)
#define DESKTOP_DEFAULT ((HANDLE)(intptr_t)0x5f04)

#define UOI_FLAGS 1
#define UOI_NAME 2
#define UOI_TYPE 3
#define UOI_USER_SID 4
#define UOI_IO 6

WINAPI HANDLE user32_GetProcessWindowStation(void)
{
    return WINSTA0;
}

WINAPI HANDLE user32_GetThreadDesktop(DWORD tid)
{
    return DESKTOP_DEFAULT;
}

WINAPI HANDLE user32_OpenInputDesktop(DWORD flags, BOOL inherit, DWORD access)
{
    return DESKTOP_DEFAULT;
}

WINAPI HANDLE user32_OpenDesktopW(const WCHAR *name, DWORD flags, BOOL inherit, DWORD access)
{
    static const char def[] = "Default";
    for (int i = 0; name && i < 8; i++)
        if ((name[i] | (name[i] < 0x80 ? 0x20 : 0)) != (WCHAR)(def[i] | (def[i] ? 0x20 : 0))) {
            set_error(ERROR_FILE_NOT_FOUND);
            return NULL;
        }
    return DESKTOP_DEFAULT;
}

WINAPI HANDLE user32_OpenWindowStationW(const WCHAR *name, BOOL inherit, DWORD access)
{
    return WINSTA0;
}

WINAPI HANDLE user32_CreateDesktopW(const WCHAR *name, const WCHAR *dev, void *mode, DWORD flags, DWORD access,
                                    void *sa)
{
    set_error(ERROR_ACCESS_DENIED);
    return NULL;
}

WINAPI HANDLE user32_CreateWindowStationW(const WCHAR *name, DWORD flags, DWORD access, void *sa)
{
    set_error(ERROR_ACCESS_DENIED);
    return NULL;
}

WINAPI BOOL user32_CloseDesktop(HANDLE h)
{
    return h == DESKTOP_DEFAULT;
}

WINAPI BOOL user32_CloseWindowStation(HANDLE h)
{
    return h == WINSTA0;
}

WINAPI BOOL user32_SetProcessWindowStation(HANDLE h)
{
    if (h == WINSTA0) return TRUE;
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}

WINAPI BOOL user32_SetThreadDesktop(HANDLE h)
{
    if (h == DESKTOP_DEFAULT) return TRUE;
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}

WINAPI BOOL user32_GetUserObjectInformationW(HANDLE h, int index, void *buf, DWORD len, DWORD *need)
{
    if (h != WINSTA0 && h != DESKTOP_DEFAULT) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    uint8_t tmp[64];
    DWORD n = 0;
    const char *text = NULL;
    switch (index) {
    case UOI_FLAGS: {
        DWORD v[3] = {0, 0, h == WINSTA0 ? 1u : 0u};        /* inherit, reserved, WSF_VISIBLE */
        memcpy(tmp, v, sizeof v);
        n = sizeof v;
        break;
    }
    case UOI_NAME: text = h == WINSTA0 ? "WinSta0" : "Default"; break;
    case UOI_TYPE: text = h == WINSTA0 ? "WindowStation" : "Desktop"; break;
    case UOI_IO: {
        BOOL v = TRUE;
        memcpy(tmp, &v, 4);
        n = 4;
        break;
    }
    case UOI_USER_SID: n = 0; break;
    default:
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (text) {
        size_t k = strlen(text);
        for (size_t i = 0; i <= k; i++) ((WCHAR *)tmp)[i] = (WCHAR)text[i];
        n = (DWORD)(k + 1) * 2;
    }
    if (need) *need = n;
    if (len < n || (n && !buf)) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, tmp, n);
    return TRUE;
}

WINAPI BOOL user32_SetUserObjectInformationW(HANDLE h, int index, void *buf, DWORD len)
{
    return h == WINSTA0 || h == DESKTOP_DEFAULT;
}

/* ---- wsprintf: at most 1024 characters, as Windows' ---- */

#include "crt.h"

WINAPI int crt__vsnwprintf(WCHAR *buf, size_t n, const WCHAR *fmt, char *ap);
WINAPI int crt__vsnprintf(char *buf, size_t n, const char *fmt, char *ap);

WINAPI int user32_wvsprintfW(WCHAR *buf, const WCHAR *fmt, char *ap)
{
    int r = crt__vsnwprintf(buf, 1024, fmt, ap);
    if (r < 0) {
        buf[1023] = 0;
        r = 1023;
    }
    return r;
}

WINAPI int user32_wsprintfW(WCHAR *buf, const WCHAR *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = user32_wvsprintfW(buf, fmt, ap);
    MS_VA_END(ap);
    return r;
}

WINAPI int user32_wvsprintfA(char *buf, const char *fmt, char *ap)
{
    int r = crt__vsnprintf(buf, 1024, fmt, ap);
    if (r < 0) {
        buf[1023] = 0;
        r = 1023;
    }
    return r;
}

WINAPI int user32_wsprintfA(char *buf, const char *fmt, ...)
{
    MS_VA_START(ap, fmt);
    int r = user32_wvsprintfA(buf, fmt, ap);
    MS_VA_END(ap);
    return r;
}
