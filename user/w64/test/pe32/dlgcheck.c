/*
 * dlgcheck32.exe: a 32-bit Windows program whose dialog comes from its
 * own resources (dlgcheck.rc, built with llvm-rc), as an installer's
 * pages do (make check-pe32, tools/pe32test.c).  It makes the dialog,
 * lets it paint, and reads the pixels back:
 *
 *   - the dialog's font (DS_SETFONT) is told to it and to each control,
 *     and its dialog units come from that font (MapDialogRect);
 *   - the edit and the button listed before the group box around them
 *     are drawn inside it, and the mouse reaches the edit through it;
 *   - text whose parent leaves the colours to DefWindowProc sits on the
 *     dialog's grey, with no white behind it; a header band the dialog
 *     paints white through WM_CTLCOLORSTATIC is white;
 *   - a two-line subtitle and a line of text fit their controls;
 *   - SS_BITMAP shows a BITMAP resource named in the template (and the
 *     control takes its size), and a .bmp file loaded with LoadImage and
 *     given with STM_SETIMAGE; LoadImage scales to the size asked for;
 *   - SS_ETCHEDHORZ is a grey line over a white one;
 *   - a dialog's own background is the brush it gives for WM_CTLCOLORDLG;
 *   - DialogBoxParam returns what EndDialog was given.
 *
 * Each check prints "ok" or "FAIL"; the last line counts them, and the
 * exit status is the number that failed.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "wingui.h"
#include "crt32.h"

int _fltused;

IMP HWND WINAPI CreateDialogParamW(HINSTANCE, LPCWSTR, HWND, void *, LPARAM);
IMP LONG_PTR WINAPI DialogBoxParamW(HINSTANCE, LPCWSTR, HWND, void *, LPARAM);
IMP BOOL WINAPI EndDialog(HWND, LONG_PTR);
IMP BOOL WINAPI MapDialogRect(HWND, RECT *);
IMP HANDLE WINAPI LoadImageW(HINSTANCE, LPCWSTR, UINT, int, int, UINT);
IMP HWND WINAPI WindowFromPoint(POINT);
IMP HWND WINAPI ChildWindowFromPoint(HWND, POINT);
IMP LRESULT WINAPI DefWindowProcW(HWND, UINT, WPARAM, LPARAM);
IMP int WINAPI GetObjectW(HANDLE, int, void *);
IMP COLORREF WINAPI GetBkColor(HDC);
IMP DWORD WINAPI GetTempPathW(DWORD, LPWSTR);
IMP BOOL WINAPI DeleteFileW(LPCWSTR);
IMP HMODULE WINAPI GetModuleHandleW(LPCWSTR);

#define WM_SETFONT 0x0030
#define WM_GETFONT 0x0031
#define WM_INITDIALOG 0x0110
#define WM_CTLCOLORDLG 0x0136
#define WM_CTLCOLORSTATIC 0x0138
#define STM_SETIMAGE 0x0172
#define STM_GETIMAGE 0x0173
#define IMAGE_BITMAP 0
#define LR_LOADFROMFILE 0x10
#define DT_WORDBREAK 0x10

typedef struct { LONG type, w, h, wbytes; WORD planes, bpp; void *bits; } BITMAP;

static int passed, failed;

static void check(int ok, const char *what)
{
    if (ok) passed++;
    else failed++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
}

static HBRUSH white, yellow;
static int dlg_yellow;                  /* the second dialog paints itself yellow */

static LONG_PTR WINAPI proc(HWND d, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG:
        return TRUE;
    case WM_CTLCOLORSTATIC: {
        /* the header band and its text white, as NSIS's SetCtlColors makes them */
        HWND c = (HWND)lp;
        if (c == GetDlgItem(d, 1034) || c == GetDlgItem(d, 1037) || c == GetDlgItem(d, 1038)) {
            SetBkMode((HDC)wp, TRANSPARENT);
            return (LONG_PTR)white;
        }
        return 0;
    }
    case WM_CTLCOLORDLG:
        return dlg_yellow ? (LONG_PTR)yellow : 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) EndDialog(d, 42);
        return TRUE;
    }
    return FALSE;
}

/* the modal dialog presses its own OK */
static LONG_PTR WINAPI proc_ok(HWND d, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INITDIALOG) {
        PostMessageW(d, WM_COMMAND, IDOK, 0);
        return TRUE;
    }
    return proc(d, msg, wp, lp);
}

static void pump(void)
{
    MSG m;
    for (int round = 0; round < 20; round++) {
        int any = 0;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            any = 1;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!any) break;
    }
}

/* a control's rectangle in the dialog's client area */
static RECT where(HWND d, int id)
{
    RECT r = { 0, 0, 0, 0 };
    HWND c = GetDlgItem(d, id);
    if (!c) return r;
    GetWindowRect(c, &r);
    POINT a = { r.left, r.top }, b = { r.right, r.bottom };
    ScreenToClient(d, &a);
    ScreenToClient(d, &b);
    return (RECT){ a.x, a.y, b.x, b.y };
}

static int is_dark(COLORREF c) { return (c & 0xff) < 96 && (c >> 8 & 0xff) < 96 && (c >> 16 & 0xff) < 96; }

/* the pixels of r: how many are white, the face colour, dark */
static void count(HDC dc, RECT r, int *nwhite, int *nface, int *ndark)
{
    COLORREF face = GetSysColor(COLOR_BTNFACE);
    *nwhite = *nface = *ndark = 0;
    for (int y = r.top; y < r.bottom; y++)
        for (int x = r.left; x < r.right; x++) {
            COLORREF c = GetPixel(dc, x, y);
            *nwhite += c == RGB(255, 255, 255);
            *nface += c == face;
            *ndark += is_dark(c);
        }
}

/* a .bmp file of 4 x 2 pixels, 8 bits a pixel with a palette: red, green on top, blue, yellow below */
static int write_bmp(const WCHAR *path)
{
    static const BYTE bmp[] = {
        'B', 'M', 70 + 8, 0, 0, 0, 0, 0, 0, 0, 70, 0, 0, 0,
        40, 0, 0, 0, 4, 0, 0, 0, 2, 0, 0, 0, 1, 0, 8, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        4, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 255, 0, 0, 255, 0, 0, 255, 0, 0, 0, 0, 255, 255, 0,      /* BGRx: red, green, blue, yellow */
        2, 2, 3, 3,                     /* the bottom row first; 4 bytes, no padding */
        0, 0, 1, 1,
    };
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD n = 0;
    BOOL ok = WriteFile(f, bmp, sizeof bmp, &n, NULL) && n == sizeof bmp;
    CloseHandle(f);
    return ok;
}

/* a .bmp file as NSIS's header pictures are: 150 x 57, 24 bits a pixel
 * (rows padded to 452 bytes), white with a red band at the left */
static int write_bmp24(const WCHAR *path)
{
    static BYTE b[54 + 452 * 57];
    static const BYTE head[54] = {
        'B', 'M', (54 + 452 * 57) & 255, (54 + 452 * 57) >> 8, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,
        40, 0, 0, 0, 150, 0, 0, 0, 57, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0,
        (452 * 57) & 255, (452 * 57) >> 8, 0, 0,
    };
    memcpy(b, head, sizeof head);
    for (int y = 0; y < 57; y++)
        for (int x = 0; x < 150; x++) {
            BYTE *p = b + 54 + y * 452 + x * 3;
            p[0] = p[1] = x < 20 ? 0 : 255;
            p[2] = 255;
        }
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD n = 0;
    BOOL ok = WriteFile(f, b, sizeof b, &n, NULL) && n == sizeof b;
    CloseHandle(f);
    return ok;
}

void start(void)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    white = CreateSolidBrush(RGB(255, 255, 255));
    yellow = CreateSolidBrush(RGB(255, 255, 160));
    HWND d = CreateDialogParamW(inst, MAKEINTRESOURCEW(100), NULL, proc, 0);
    check(d != NULL, "CreateDialogParam: a dialog from the program's resources");
    if (!d) {
        printf("dlgcheck32: %d passed, %d failed\n", passed, failed);
        exit(1);
    }
    static const int ids[] = { 1034, 1037, 1038, 1046, 1006, 1019, 1001, 1020, 1023, 1050, 1035, 1 };
    int made = 0;
    for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++) made += GetDlgItem(d, ids[i]) != NULL;
    check(made == 12, "its 12 controls are there, the edit and the button in the group box too");

    /* the font and the dialog units */
    HFONT font = (HFONT)SendMessageW(d, WM_GETFONT, 0, 0);
    int same = font != NULL;
    for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++)
        same = same && (HFONT)SendMessageW(GetDlgItem(d, ids[i]), WM_GETFONT, 0, 0) == font;
    check(same, "DS_SETFONT: the dialog and each control have the template's font");
    HDC mdc = CreateCompatibleDC(NULL);
    HGDIOBJ oldf = SelectObject(mdc, font);
    TEXTMETRICW tm;
    GetTextMetricsW(mdc, &tm);
    SIZE abc;
    GetTextExtentPoint32W(mdc, L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 52, &abc);
    RECT du = { 0, 0, 4, 8 };
    MapDialogRect(d, &du);
    char line[160];
    snprintf(line, sizeof line, "dialog units from the font: 4 x 8 units are %ldx%ld pixels (font %ld high, letters %ld wide)",
             (long)du.right, (long)du.bottom, (long)tm.tmHeight, (long)abc.cx);
    check(du.right == (abc.cx / 26 + 1) / 2 && du.bottom == tm.tmHeight, line);
    RECT sub = where(d, 1038), calc = { 0, 0, sub.right - sub.left, 0 };
    WCHAR text[128];
    GetWindowTextW(GetDlgItem(d, 1038), text, 128);
    DrawTextW(mdc, text, -1, &calc, DT_CALCRECT | DT_WORDBREAK);
    snprintf(line, sizeof line, "the two-line subtitle fits its control (%ld of %ld pixels)", (long)calc.bottom,
             (long)(sub.bottom - sub.top));
    check(calc.bottom > tm.tmHeight && calc.bottom <= sub.bottom - sub.top, line);
    RECT one = where(d, 1023);
    check(one.bottom - one.top >= tm.tmHeight, "a line of text (SS_LEFTNOWORDWRAP) is as tall as the font");
    SelectObject(mdc, oldf);

    /* DefWindowProc's colours for a static */
    HBRUSH br = (HBRUSH)DefWindowProcW(d, WM_CTLCOLORSTATIC, (WPARAM)mdc, (LPARAM)GetDlgItem(d, 1006));
    check(br == GetSysColorBrush(COLOR_BTNFACE) && GetBkColor(mdc) == GetSysColor(COLOR_BTNFACE),
          "DefWindowProc's WM_CTLCOLORSTATIC: the face brush, and the DC's background colour set to it");
    DeleteDC(mdc);

    /* a picture from a file, as nsDialogs and SetBrandingImage give one */
    WCHAR path[300];
    DWORD n = GetTempPathW(260, path);
    memcpy(path + n, L"dlgcheck.bmp", 13 * sizeof(WCHAR));
    check(write_bmp(path), "a .bmp file written");
    HANDLE pic = LoadImageW(NULL, path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
    BITMAP bm = { 0 };
    check(pic && GetObjectW(pic, sizeof bm, &bm) && bm.w == 4 && bm.h == 2, "LoadImage(LR_LOADFROMFILE): a 4x2 bitmap");
    HANDLE big = LoadImageW(NULL, path, IMAGE_BITMAP, 40, 20, LR_LOADFROMFILE);
    check(big && GetObjectW(big, sizeof bm, &bm) && bm.w == 40 && bm.h == 20, "LoadImage scales to the size asked for");
    SendMessageW(GetDlgItem(d, 1050), STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)big);
    check((HANDLE)SendMessageW(GetDlgItem(d, 1050), STM_GETIMAGE, IMAGE_BITMAP, 0) == big, "STM_GETIMAGE gives it back");
    check(write_bmp24(path), "a 24-bit .bmp file written");
    HANDLE hdr = LoadImageW(NULL, path, IMAGE_BITMAP, 200, 70, LR_LOADFROMFILE);
    HDC pdc = CreateCompatibleDC(NULL);
    HGDIOBJ oldb = hdr ? SelectObject(pdc, hdr) : NULL;
    COLORREF left = GetPixel(pdc, 5, 35), right = GetPixel(pdc, 150, 35);
    if (oldb) SelectObject(pdc, oldb);
    DeleteDC(pdc);
    snprintf(line, sizeof line, "a 150x57 24-bit picture loaded at 200x70, its rows padded (%06lx %06lx)",
             (unsigned long)left, (unsigned long)right);
    check(hdr && GetObjectW(hdr, sizeof bm, &bm) && bm.w == 200 && bm.h == 70 && left == RGB(255, 0, 0) &&
          right == RGB(255, 255, 255), line);
    DeleteFileW(path);

    ShowWindow(d, SW_SHOW);
    UpdateWindow(d);
    pump();
    HDC dc = GetDC(d);
    int nw, nf, nd;

    RECT e = where(d, 1019);
    COLORREF mid = GetPixel(dc, (e.left + e.right) / 2, (e.top + e.bottom) / 2);
    snprintf(line, sizeof line, "the edit is drawn inside the group box (%06lx in its middle)", (unsigned long)mid);
    check(mid == RGB(255, 255, 255), line);
    COLORREF edge = GetPixel(dc, e.left, (e.top + e.bottom) / 2);
    snprintf(line, sizeof line, "a dialog's edit with WS_BORDER gets the sunken 3D edge (%06lx)", (unsigned long)edge);
    check(edge != GetSysColor(COLOR_BTNFACE) && edge != RGB(255, 255, 255), line);
    RECT b = where(d, 1001);
    count(dc, (RECT){ b.left + 3, b.top + 3, b.right - 3, b.bottom - 3 }, &nw, &nf, &nd);
    check(nf > 0 && nd > 0, "the Browse button is drawn there too, with its text");
    RECT g = where(d, 1020);
    count(dc, (RECT){ g.left, g.top, g.right, g.top + tm.tmHeight }, &nw, &nf, &nd);
    check(nd > 0, "the group box's title is drawn");
    POINT p = { (e.left + e.right) / 2, (e.top + e.bottom) / 2 };
    ClientToScreen(d, &p);
    check(WindowFromPoint(p) == GetDlgItem(d, 1019), "WindowFromPoint finds the edit through the group box");
    RECT t = where(d, 1006);
    POINT q = { t.left + 2, t.top + 2 };
    check(ChildWindowFromPoint(d, q) == GetDlgItem(d, 1006), "ChildWindowFromPoint still finds a static");

    count(dc, t, &nw, &nf, &nd);
    snprintf(line, sizeof line, "text on the dialog sits on its grey (%d white, %d grey, %d dark pixels)", nw, nf, nd);
    check(nw == 0 && nf > 0 && nd > 0, line);
    count(dc, one, &nw, &nf, &nd);
    check(nw == 0 && nd > 0, "the space line too");
    RECT band = where(d, 1034), pic1 = where(d, 1046);
    count(dc, (RECT){ band.left, sub.bottom, pic1.left, band.bottom }, &nw, &nf, &nd);
    snprintf(line, sizeof line, "the header band is white (%d white, %d grey pixels below the subtitle)", nw, nf);
    check(nw > 0 && nf == 0, line);
    count(dc, (RECT){ sub.left, sub.top + (sub.bottom - sub.top) / 2, sub.right, sub.bottom }, &nw, &nf, &nd);
    check(nd > 0 && nf == 0, "the subtitle's second line is drawn, on white");

    check(pic1.right - pic1.left == 16 && pic1.bottom - pic1.top == 8,
          "SS_BITMAP with a resource: the control takes the bitmap's size, 16x8");
    COLORREF q1 = GetPixel(dc, pic1.left + 2, pic1.top + 1), q2 = GetPixel(dc, pic1.left + 13, pic1.top + 2),
             q3 = GetPixel(dc, pic1.left + 2, pic1.top + 6), q4 = GetPixel(dc, pic1.left + 13, pic1.top + 6);
    snprintf(line, sizeof line, "the resource bitmap is drawn, top row first (%06lx %06lx %06lx %06lx)", (unsigned long)q1,
             (unsigned long)q2, (unsigned long)q3, (unsigned long)q4);
    check(q1 == RGB(255, 0, 0) && q2 == RGB(0, 255, 0) && q3 == RGB(0, 0, 255) && q4 == RGB(255, 255, 0), line);
    RECT pic2 = where(d, 1050);
    q1 = GetPixel(dc, pic2.left + 2, pic2.top + 2);
    q2 = GetPixel(dc, pic2.right - 3, pic2.top + 2);
    q3 = GetPixel(dc, pic2.left + 2, pic2.bottom - 3);
    q4 = GetPixel(dc, pic2.right - 3, pic2.bottom - 3);
    snprintf(line, sizeof line, "the file's bitmap is drawn at 40x20 (%ldx%ld: %06lx %06lx %06lx %06lx)",
             (long)(pic2.right - pic2.left), (long)(pic2.bottom - pic2.top), (unsigned long)q1, (unsigned long)q2,
             (unsigned long)q3, (unsigned long)q4);
    check(pic2.right - pic2.left == 40 && q1 == RGB(255, 0, 0) && q2 == RGB(0, 255, 0) && q3 == RGB(0, 0, 255) &&
          q4 == RGB(255, 255, 0), line);
    RECT sep = where(d, 1035);
    q1 = GetPixel(dc, sep.left + 20, sep.top);
    q2 = GetPixel(dc, sep.left + 20, sep.top + 1);
    snprintf(line, sizeof line, "SS_ETCHEDHORZ: a grey line over a white one (%06lx, %06lx)", (unsigned long)q1,
             (unsigned long)q2);
    check(q1 == GetSysColor(16) && q2 == GetSysColor(20), line);
    COLORREF bg = GetPixel(dc, 3, sep.top - 4);
    check(bg == GetSysColor(COLOR_BTNFACE), "the dialog's own background is the face colour");
    ReleaseDC(d, dc);
    DestroyWindow(d);

    /* a dialog that picks its own background, as nsDialogs' pages do */
    dlg_yellow = 1;
    HWND d2 = CreateDialogParamW(inst, MAKEINTRESOURCEW(100), NULL, proc, 0);
    ShowWindow(d2, SW_SHOW);
    UpdateWindow(d2);
    pump();
    dc = GetDC(d2);
    bg = GetPixel(dc, 3, where(d2, 1035).top - 4);
    ReleaseDC(d2, dc);
    snprintf(line, sizeof line, "WM_CTLCOLORDLG: the dialog's background is the brush it gives (%06lx)", (unsigned long)bg);
    check(bg == RGB(255, 255, 160), line);
    DestroyWindow(d2);
    dlg_yellow = 0;

    /* a modal one: OK, pressed as it opens, ends it with 42 */
    LONG_PTR r = DialogBoxParamW(inst, MAKEINTRESOURCEW(100), NULL, proc_ok, 0);
    snprintf(line, sizeof line, "DialogBoxParam returns what EndDialog gave (%ld)", (long)r);
    check(r == 42, line);

    printf("dlgcheck32: %d passed, %d failed\n", passed, failed);
    fflush(stdout);
    exit(failed);
}
