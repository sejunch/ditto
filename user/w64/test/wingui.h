/*
 * wingui.h: the windows and drawing part of the Windows API (user32 and
 * gdi32) that the test programs and the Windows build of the light cave
 * game use, written out from Microsoft's documentation since there is no
 * Windows SDK on the build machine.  user32.def and gdi32.def beside this
 * file list the functions for llvm-dlltool.
 *
 * Include win.h first, or define the basic types yourself.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef WINGUI_H
#define WINGUI_H

typedef HANDLE HWND, HDC, HBRUSH, HPEN, HFONT, HBITMAP, HGDIOBJ, HINSTANCE, HMENU, HICON, HCURSOR, HRGN;
typedef ULONG_PTR WPARAM;
typedef LONG_PTR LPARAM, LRESULT;
typedef DWORD COLORREF;
typedef WORD ATOM;
#define RGB(r, g, b) ((COLORREF)((BYTE)(r) | (WORD)((BYTE)(g)) << 8 | (DWORD)((BYTE)(b)) << 16))
#define LOWORD(l) ((WORD)((ULONG_PTR)(l) & 0xffff))
#define HIWORD(l) ((WORD)(((ULONG_PTR)(l) >> 16) & 0xffff))
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#define MAKEINTRESOURCEW(i) ((LPCWSTR)(ULONG_PTR)(WORD)(i))

typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
typedef struct { LONG cx, cy; } SIZE;

typedef LRESULT(WINAPI *WNDPROC)(HWND, UINT, WPARAM, LPARAM);
typedef void(WINAPI *TIMERPROC)(HWND, UINT, ULONG_PTR, DWORD);

typedef struct {
    UINT cbSize, style;
    WNDPROC lpfnWndProc;
    int cbClsExtra, cbWndExtra;
    HINSTANCE hInstance;
    HICON hIcon;
    HCURSOR hCursor;
    HBRUSH hbrBackground;
    LPCWSTR lpszMenuName, lpszClassName;
    HICON hIconSm;
} WNDCLASSEXW;

typedef struct {
    UINT style;
    WNDPROC lpfnWndProc;
    int cbClsExtra, cbWndExtra;
    HINSTANCE hInstance;
    HICON hIcon;
    HCURSOR hCursor;
    HBRUSH hbrBackground;
    const char *lpszMenuName, *lpszClassName;
} WNDCLASSA;

typedef struct {
    HWND hwnd;
    UINT message;
    WPARAM wParam;
    LPARAM lParam;
    DWORD time;
    POINT pt;
    DWORD lPrivate;
} MSG;

typedef struct {
    HDC hdc;
    BOOL fErase;
    RECT rcPaint;
    BOOL fRestore, fIncUpdate;
    BYTE rgbReserved[32];
} PAINTSTRUCT;

typedef struct {
    void *lpCreateParams;
    HINSTANCE hInstance;
    HMENU hMenu;
    HWND hwndParent;
    int cy, cx, y, x;
    LONG style;
    LPCWSTR lpszName, lpszClass;
    DWORD dwExStyle;
} CREATESTRUCTW;

typedef struct {
    LONG dx, dy;
    DWORD mouseData, dwFlags, time;
    ULONG_PTR dwExtraInfo;
} MOUSEINPUT;

typedef struct {
    WORD wVk, wScan;
    DWORD dwFlags, time;
    ULONG_PTR dwExtraInfo;
} KEYBDINPUT;

typedef struct {
    DWORD type;
    union {
        MOUSEINPUT mi;
        KEYBDINPUT ki;
    } u;
} INPUT;

typedef struct {
    DWORD biSize;
    LONG biWidth, biHeight;
    WORD biPlanes, biBitCount;
    DWORD biCompression, biSizeImage;
    LONG biXPelsPerMeter, biYPelsPerMeter;
    DWORD biClrUsed, biClrImportant;
} BITMAPINFOHEADER;

typedef struct { BYTE rgbBlue, rgbGreen, rgbRed, rgbReserved; } RGBQUAD;

typedef struct {
    BITMAPINFOHEADER bmiHeader;
    RGBQUAD bmiColors[256];
} BITMAPINFO;

typedef struct {
    LONG tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading, tmAveCharWidth, tmMaxCharWidth,
        tmWeight, tmOverhang, tmDigitizedAspectX, tmDigitizedAspectY;
    WCHAR tmFirstChar, tmLastChar, tmDefaultChar, tmBreakChar;
    BYTE tmItalic, tmUnderlined, tmStruckOut, tmPitchAndFamily, tmCharSet;
} TEXTMETRICW;

/* window styles */
#define WS_OVERLAPPED 0x00000000u
#define WS_POPUP 0x80000000u
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_DISABLED 0x08000000u
#define WS_CAPTION 0x00C00000u
#define WS_BORDER 0x00800000u
#define WS_SYSMENU 0x00080000u
#define WS_THICKFRAME 0x00040000u
#define WS_MINIMIZEBOX 0x00020000u
#define WS_MAXIMIZEBOX 0x00010000u
#define WS_OVERLAPPEDWINDOW 0x00CF0000u
#define CS_VREDRAW 1
#define CS_HREDRAW 2
#define CS_DBLCLKS 8
#define CS_OWNDC 0x20
#define CW_USEDEFAULT ((int)0x80000000)
#define BS_PUSHBUTTON 0
#define BS_AUTOCHECKBOX 3
#define SW_HIDE 0
#define SW_SHOW 5
#define SW_SHOWNORMAL 1
#define GWLP_USERDATA (-21)
#define GWLP_WNDPROC (-4)
#define COLOR_WINDOW 5
#define COLOR_BTNFACE 15
#define IDC_ARROW MAKEINTRESOURCEW(32512)
#define IDI_APPLICATION MAKEINTRESOURCEW(32512)
#define SM_CXSCREEN 0
#define SM_CYSCREEN 1
#define PM_NOREMOVE 0
#define PM_REMOVE 1
#define QS_ALLINPUT 0x04FF
#define HWND_TOP ((HWND)0)
#define SWP_NOSIZE 1
#define SWP_NOMOVE 2
#define SWP_NOZORDER 4

/* messages */
#define WM_NULL 0x0000
#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_ACTIVATEAPP 0x001C
#define WM_GETMINMAXINFO 0x0024
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_COMMAND 0x0111
#define WM_SYSCOMMAND 0x0112
#define WM_TIMER 0x0113
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_RBUTTONDOWN 0x0204
#define WM_RBUTTONUP 0x0205
#define WM_MOUSEWHEEL 0x020A
#define WM_USER 0x0400
#define BN_CLICKED 0
#define BM_GETCHECK 0x00F0
#define BST_CHECKED 1

/* input */
#define INPUT_MOUSE 0
#define INPUT_KEYBOARD 1
#define KEYEVENTF_KEYUP 2
#define KEYEVENTF_UNICODE 4
#define MOUSEEVENTF_MOVE 1
#define MOUSEEVENTF_LEFTDOWN 2
#define MOUSEEVENTF_LEFTUP 4
#define MOUSEEVENTF_RIGHTDOWN 8
#define MOUSEEVENTF_RIGHTUP 0x10
#define MOUSEEVENTF_ABSOLUTE 0x8000
#define VK_LBUTTON 1
#define VK_BACK 8
#define VK_TAB 9
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_ESCAPE 0x1B

#define MB_OK 0x00
#define MB_OKCANCEL 0x01
#define MB_YESNO 0x04
#define MB_ICONERROR 0x10
#define MB_ICONQUESTION 0x20
#define MB_DEFBUTTON2 0x100
#define IDOK 1
#define IDCANCEL 2
#define IDYES 6
#define IDNO 7
#define VK_SPACE 0x20
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72

/* gdi */
#define SRCCOPY 0x00CC0020u
#define SRCPAINT 0x00EE0086u
#define SRCAND 0x008800C6u
#define PATCOPY 0x00F00021u
#define BLACKNESS 0x00000042u
#define WHITENESS 0x00FF0062u
#define DIB_RGB_COLORS 0
#define BI_RGB 0
#define TRANSPARENT 1
#define OPAQUE 2
#define WHITE_BRUSH 0
#define BLACK_BRUSH 4
#define NULL_BRUSH 5
#define BLACK_PEN 7
#define NULL_PEN 8
#define DEFAULT_GUI_FONT 17
#define PS_SOLID 0
#define DT_CENTER 0x1
#define DT_VCENTER 0x4
#define DT_SINGLELINE 0x20
#define DT_CALCRECT 0x400
#define FW_NORMAL 400
#define FW_BOLD 700
#define HORZRES 8
#define VERTRES 10
#define BITSPIXEL 12
#define LOGPIXELSX 88
#define COLORONCOLOR 3

/* user32 */
IMP ATOM WINAPI RegisterClassExW(const WNDCLASSEXW *);
IMP ATOM WINAPI RegisterClassA(const WNDCLASSA *);
IMP BOOL WINAPI UnregisterClassW(LPCWSTR, HINSTANCE);
IMP HWND WINAPI CreateWindowExW(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, void *);
IMP HWND WINAPI CreateWindowExA(DWORD, const char *, const char *, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, void *);
IMP BOOL WINAPI DestroyWindow(HWND);
IMP BOOL WINAPI IsWindow(HWND);
IMP BOOL WINAPI IsWindowVisible(HWND);
IMP BOOL WINAPI ShowWindow(HWND, int);
IMP BOOL WINAPI UpdateWindow(HWND);
IMP BOOL WINAPI MoveWindow(HWND, int, int, int, int, BOOL);
IMP BOOL WINAPI SetWindowPos(HWND, HWND, int, int, int, int, UINT);
IMP BOOL WINAPI GetClientRect(HWND, RECT *);
IMP BOOL WINAPI GetWindowRect(HWND, RECT *);
IMP BOOL WINAPI AdjustWindowRect(RECT *, DWORD, BOOL);
IMP BOOL WINAPI ClientToScreen(HWND, POINT *);
IMP BOOL WINAPI ScreenToClient(HWND, POINT *);
IMP BOOL WINAPI SetWindowTextW(HWND, LPCWSTR);
IMP int WINAPI GetWindowTextW(HWND, LPWSTR, int);
IMP int WINAPI GetWindowTextA(HWND, char *, int);
IMP LONG_PTR WINAPI SetWindowLongPtrW(HWND, int, LONG_PTR);
IMP LONG_PTR WINAPI GetWindowLongPtrW(HWND, int);
IMP HWND WINAPI GetParent(HWND);
IMP HWND WINAPI GetDlgItem(HWND, int);
IMP LRESULT WINAPI DefWindowProcW(HWND, UINT, WPARAM, LPARAM);
IMP LRESULT WINAPI DefWindowProcA(HWND, UINT, WPARAM, LPARAM);
IMP LRESULT WINAPI CallWindowProcW(WNDPROC, HWND, UINT, WPARAM, LPARAM);
IMP LRESULT WINAPI SendMessageW(HWND, UINT, WPARAM, LPARAM);
IMP BOOL WINAPI PostMessageW(HWND, UINT, WPARAM, LPARAM);
IMP void WINAPI PostQuitMessage(int);
IMP BOOL WINAPI GetMessageW(MSG *, HWND, UINT, UINT);
IMP BOOL WINAPI PeekMessageW(MSG *, HWND, UINT, UINT, UINT);
IMP BOOL WINAPI TranslateMessage(const MSG *);
IMP LRESULT WINAPI DispatchMessageW(const MSG *);
IMP ULONG_PTR WINAPI SetTimer(HWND, ULONG_PTR, UINT, TIMERPROC);
IMP BOOL WINAPI KillTimer(HWND, ULONG_PTR);
IMP HWND WINAPI SetFocus(HWND);
IMP HWND WINAPI GetFocus(void);
IMP HWND WINAPI GetActiveWindow(void);
IMP HWND WINAPI SetCapture(HWND);
IMP BOOL WINAPI ReleaseCapture(void);
IMP short WINAPI GetKeyState(int);
IMP short WINAPI GetAsyncKeyState(int);
IMP UINT WINAPI SendInput(UINT, INPUT *, int);
IMP BOOL WINAPI SetCursorPos(int, int);
IMP BOOL WINAPI GetCursorPos(POINT *);
IMP int WINAPI ShowCursor(BOOL);
IMP HCURSOR WINAPI LoadCursorW(HINSTANCE, LPCWSTR);
IMP HICON WINAPI LoadIconW(HINSTANCE, LPCWSTR);
IMP HCURSOR WINAPI SetCursor(HCURSOR);
IMP HDC WINAPI BeginPaint(HWND, PAINTSTRUCT *);
IMP BOOL WINAPI EndPaint(HWND, const PAINTSTRUCT *);
IMP HDC WINAPI GetDC(HWND);
IMP int WINAPI ReleaseDC(HWND, HDC);
IMP BOOL WINAPI InvalidateRect(HWND, const RECT *, BOOL);
IMP BOOL WINAPI ValidateRect(HWND, const RECT *);
IMP int WINAPI FillRect(HDC, const RECT *, HBRUSH);
IMP int WINAPI FrameRect(HDC, const RECT *, HBRUSH);
IMP int WINAPI DrawTextW(HDC, LPCWSTR, int, RECT *, UINT);
IMP int WINAPI GetSystemMetrics(int);
IMP DWORD WINAPI GetSysColor(int);
IMP HBRUSH WINAPI GetSysColorBrush(int);
IMP int WINAPI MessageBoxW(HWND, LPCWSTR, LPCWSTR, UINT);
IMP int WINAPI MessageBoxA(HWND, const char *, const char *, UINT);
IMP int WINAPI GetClassNameW(HWND, LPWSTR, int);
IMP BOOL WINAPI IsWindowEnabled(HWND);
IMP BOOL WINAPI IsDlgButtonChecked(HWND, int);
IMP DWORD WINAPI MsgWaitForMultipleObjects(DWORD, const HANDLE *, BOOL, DWORD, DWORD);
IMP BOOL WINAPI OffsetRect(RECT *, int, int);
IMP BOOL WINAPI IntersectRect(RECT *, const RECT *, const RECT *);

/* gdi32 */
IMP HGDIOBJ WINAPI GetStockObject(int);
IMP HGDIOBJ WINAPI SelectObject(HDC, HGDIOBJ);
IMP BOOL WINAPI DeleteObject(HGDIOBJ);
IMP HDC WINAPI CreateCompatibleDC(HDC);
IMP BOOL WINAPI DeleteDC(HDC);
IMP HBITMAP WINAPI CreateCompatibleBitmap(HDC, int, int);
IMP HBITMAP WINAPI CreateDIBSection(HDC, const BITMAPINFO *, UINT, void **, HANDLE, DWORD);
IMP int WINAPI GetDIBits(HDC, HBITMAP, UINT, UINT, void *, BITMAPINFO *, UINT);
IMP int WINAPI StretchDIBits(HDC, int, int, int, int, int, int, int, int, const void *, const BITMAPINFO *, UINT, DWORD);
IMP int WINAPI SetDIBitsToDevice(HDC, int, int, DWORD, DWORD, int, int, UINT, UINT, const void *, const BITMAPINFO *, UINT);
IMP BOOL WINAPI BitBlt(HDC, int, int, int, int, HDC, int, int, DWORD);
IMP BOOL WINAPI StretchBlt(HDC, int, int, int, int, HDC, int, int, int, int, DWORD);
IMP BOOL WINAPI PatBlt(HDC, int, int, int, int, DWORD);
IMP HBRUSH WINAPI CreateSolidBrush(COLORREF);
IMP HPEN WINAPI CreatePen(int, int, COLORREF);
IMP HFONT WINAPI CreateFontW(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR);
IMP COLORREF WINAPI SetPixel(HDC, int, int, COLORREF);
IMP COLORREF WINAPI GetPixel(HDC, int, int);
IMP BOOL WINAPI MoveToEx(HDC, int, int, POINT *);
IMP BOOL WINAPI LineTo(HDC, int, int);
IMP BOOL WINAPI Rectangle(HDC, int, int, int, int);
IMP BOOL WINAPI Ellipse(HDC, int, int, int, int);
IMP BOOL WINAPI Polygon(HDC, const POINT *, int);
IMP BOOL WINAPI TextOutW(HDC, int, int, LPCWSTR, int);
IMP BOOL WINAPI GetTextExtentPoint32W(HDC, LPCWSTR, int, SIZE *);
IMP BOOL WINAPI GetTextMetricsW(HDC, TEXTMETRICW *);
IMP COLORREF WINAPI SetTextColor(HDC, COLORREF);
IMP COLORREF WINAPI SetBkColor(HDC, COLORREF);
IMP int WINAPI SetBkMode(HDC, int);
IMP int WINAPI SetStretchBltMode(HDC, int);
IMP int WINAPI GetDeviceCaps(HDC, int);
IMP int WINAPI SaveDC(HDC);
IMP BOOL WINAPI RestoreDC(HDC, int);
IMP int WINAPI IntersectClipRect(HDC, int, int, int, int);
IMP BOOL WINAPI SetViewportOrgEx(HDC, int, int, POINT *);
IMP BOOL WINAPI GdiFlush(void);

/* OpenGL's pixel formats and SwapBuffers (gdi32) */
typedef struct {
    WORD nSize, nVersion;
    DWORD dwFlags;
    BYTE iPixelType, cColorBits, cRedBits, cRedShift, cGreenBits, cGreenShift, cBlueBits, cBlueShift, cAlphaBits,
        cAlphaShift, cAccumBits, cAccumRedBits, cAccumGreenBits, cAccumBlueBits, cAccumAlphaBits, cDepthBits,
        cStencilBits, cAuxBuffers, iLayerType, bReserved;
    DWORD dwLayerMask, dwVisibleMask, dwDamageMask;
} PIXELFORMATDESCRIPTOR;
#define PFD_DOUBLEBUFFER 0x1
#define PFD_DRAW_TO_WINDOW 0x4
#define PFD_SUPPORT_OPENGL 0x20
#define PFD_TYPE_RGBA 0
#define PFD_MAIN_PLANE 0
IMP int WINAPI ChoosePixelFormat(HDC, const PIXELFORMATDESCRIPTOR *);
IMP BOOL WINAPI SetPixelFormat(HDC, int, const PIXELFORMATDESCRIPTOR *);
IMP int WINAPI DescribePixelFormat(HDC, int, UINT, PIXELFORMATDESCRIPTOR *);
IMP int WINAPI GetPixelFormat(HDC);
IMP BOOL WINAPI SwapBuffers(HDC);
IMP HWND WINAPI WindowFromDC(HDC);

#endif
