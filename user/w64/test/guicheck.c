/*
 * guicheck.exe: a Windows program that tests Ditto's windows and drawing
 * (user32 and gdi32), the way a game or a small tool uses them.
 *
 * Like pecheck.exe it is built with clang for x86_64-pc-windows-msvc and
 * lld-link, with no C library: it registers a window class, makes a
 * window with a button in it, sends itself keys and mouse clicks with
 * SendInput, waits for timers, paints, and reads the pixels back to see
 * that what it drew is there; then it types into EDIT controls, picks from
 * LISTBOX and COMBOBOX controls and clicks BUTTON's kinds.  It prints a line per check ("통과" or
 * "실패") and exits with the number of failures.
 *
 * It needs no window system: with WINRUN_HEADLESS=1, or with none
 * running, winrun keeps the window's picture itself.
 *
 * SPDX-License-Identifier: MIT
 */
#include "win.h"
#include "wingui.h"

int _fltused;

void *memset(void *d, int c, SIZE_T n)
{
    volatile unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}

void *memcpy(void *d, const void *s, SIZE_T n)
{
    volatile unsigned char *p = d;
    const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}

/* ---- output ---- */

static HANDLE out;

static void put(const char *s)
{
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(out, s, n, &w, NULL);
}

static void putn(long long v)
{
    char b[24];
    int i = 23;
    int neg = v < 0;
    unsigned long long u = neg ? -(unsigned long long)v : (unsigned long long)v;
    b[i] = 0;
    do b[--i] = '0' + u % 10; while (u /= 10);
    if (neg) b[--i] = '-';
    put(b + i);
}

static void puthex(unsigned long long v)
{
    char b[20];
    int i = 19;
    b[i] = 0;
    do b[--i] = "0123456789abcdef"[v & 15]; while (v >>= 4);
    put("0x");
    put(b + i);
}

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    put(ok ? "통과: " : "실패: ");
    put(what);
    put("\n");
}

static int weq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* ---- the main window ---- */

static HWND main_wnd, button;
static int got_nccreate, got_create, create_param_ok, got_size, size_w, size_h;
static int paints, erases, timers, timer_ids_ok = 1;
static int keydowns, keyups, chars, last_char, last_key, key_lparam_ok = 1, shift_seen;
static int lbutton_downs, lbutton_ups, last_mx, last_my, commands, command_id, command_code;
static int destroyed, ncdestroyed, user_msgs, closes;
static LRESULT user_result;
static int paint_red_ok;

#define CLIENT_W 320
#define CLIENT_H 200
#define ID_BUTTON 101
#define ID_CHECK 102

static LRESULT WINAPI wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCCREATE:
        got_nccreate++;
        break;
    case WM_CREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        got_create++;
        create_param_ok = cs->lpCreateParams == (void *)0x1234 && weq(cs->lpszName, L"Ditto 창 검사");
        return 0;
    }
    case WM_SIZE:
        got_size++;
        size_w = LOWORD(lp);
        size_h = HIWORD(lp);
        return 0;
    case WM_ERASEBKGND:
        erases++;
        break;              /* the class brush (white) */
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paints++;
        RECT r = { 10, 50, 60, 100 };
        HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
        FillRect(dc, &r, red);
        DeleteObject(red);
        /* a green line and a blue-edged rectangle */
        HPEN green = CreatePen(PS_SOLID, 1, RGB(0, 255, 0));
        HGDIOBJ old = SelectObject(dc, green);
        MoveToEx(dc, 70, 60, NULL);
        LineTo(dc, 170, 60);
        SelectObject(dc, old);
        DeleteObject(green);
        HPEN blue = CreatePen(PS_SOLID, 1, RGB(0, 0, 255));
        old = SelectObject(dc, blue);
        HGDIOBJ oldb = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 70, 70, 120, 110);
        SelectObject(dc, oldb);
        SelectObject(dc, old);
        DeleteObject(blue);
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkMode(dc, TRANSPARENT);
        TextOutW(dc, 130, 80, L"가나다 ABC", 7);
        EndPaint(h, &ps);
        paint_red_ok = 1;
        return 0;
    }
    case WM_TIMER:
        timers++;
        if (wp != 7) timer_ids_ok = 0;
        return 0;
    case WM_KEYDOWN:
        keydowns++;
        last_key = (int)wp;
        /* bit 30: was down before; bits 16-23: the scan code */
        if ((lp & 0x40000000) || ((lp >> 16) & 0xff) == 0) key_lparam_ok = 0;
        if (GetKeyState(VK_SHIFT) < 0) shift_seen++;
        return 0;
    case WM_KEYUP:
        keyups++;
        if (!(lp & 0x80000000)) key_lparam_ok = 0;
        return 0;
    case WM_CHAR:
        chars++;
        last_char = (int)wp;
        return 0;
    case WM_LBUTTONDOWN:
        lbutton_downs++;
        last_mx = GET_X_LPARAM(lp);
        last_my = GET_Y_LPARAM(lp);
        return 0;
    case WM_LBUTTONUP:
        lbutton_ups++;
        return 0;
    case WM_COMMAND:
        commands++;
        command_id = LOWORD(wp);
        command_code = HIWORD(wp);
        return 0;
    case WM_USER + 5:
        user_msgs++;
        return (LRESULT)(wp + lp);
    case WM_CLOSE:
        closes++;
        break;              /* DefWindowProc destroys it */
    case WM_DESTROY:
        destroyed++;
        PostQuitMessage(42);
        return 0;
    case WM_NCDESTROY:
        ncdestroyed++;
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* every message that is waiting, handed out */
static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static void key(WORD vk, int up)
{
    INPUT in;
    memset(&in, 0, sizeof in);
    in.type = INPUT_KEYBOARD;
    in.u.ki.wVk = vk;
    in.u.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof in);
}

static void click_at(HWND w, int x, int y)
{
    POINT p = { x, y };
    ClientToScreen(w, &p);
    SetCursorPos(p.x, p.y);
    INPUT in[2];
    memset(in, 0, sizeof in);
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].u.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].u.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof in[0]);
}

static COLORREF pixel(HWND w, int x, int y)
{
    HDC dc = GetDC(w);
    COLORREF c = GetPixel(dc, x, y);
    ReleaseDC(w, dc);
    return c;
}

/* ---- checks ---- */

static void window_checks(void)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = L"DittoCheck";
    check(RegisterClassExW(&wc) != 0, "RegisterClassExW");
    check(RegisterClassExW(&wc) == 0, "같은 이름의 클래스는 두 번 등록되지 않음");

    RECT want = { 0, 0, CLIENT_W, CLIENT_H };
    AdjustWindowRect(&want, WS_OVERLAPPEDWINDOW, FALSE);
    check(want.right - want.left > CLIENT_W && want.bottom - want.top > CLIENT_H, "AdjustWindowRect가 테두리와 제목 줄을 더함");

    main_wnd = CreateWindowExW(0, L"DittoCheck", L"Ditto 창 검사", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               want.right - want.left, want.bottom - want.top, NULL, NULL, inst, (void *)0x1234);
    check(main_wnd != NULL, "CreateWindowExW");
    check(got_nccreate == 1 && got_create == 1, "WM_NCCREATE와 WM_CREATE를 한 번씩 받음");
    check(create_param_ok, "CREATESTRUCT에 lpCreateParams와 창 제목");
    check(!IsWindowVisible(main_wnd), "WS_VISIBLE 없이 만든 창은 숨어 있음");

    RECT cr;
    GetClientRect(main_wnd, &cr);
    check(cr.left == 0 && cr.top == 0 && cr.right == CLIENT_W && cr.bottom == CLIENT_H, "GetClientRect가 요청한 크기");
    if (cr.right != CLIENT_W || cr.bottom != CLIENT_H) {
        put("  받은 것: ");
        putn(cr.right);
        put("x");
        putn(cr.bottom);
        put("\n");
    }
    check(got_size >= 1 && size_w == CLIENT_W && size_h == CLIENT_H, "WM_SIZE에 클라이언트 크기");

    WCHAR title[64];
    int n = GetWindowTextW(main_wnd, title, 64);
    check(n == 10 && weq(title, L"Ditto 창 검사"), "GetWindowTextW");
    char atitle[64];
    n = GetWindowTextA(main_wnd, atitle, 64);
    check(n == 16 && atitle[6] == (char)0xec, "GetWindowTextA는 UTF-8");
    SetWindowLongPtrW(main_wnd, GWLP_USERDATA, 0x5555);
    check(GetWindowLongPtrW(main_wnd, GWLP_USERDATA) == 0x5555, "GWLP_USERDATA");

    button = CreateWindowExW(0, L"BUTTON", L"확인", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 200, 150, 100, 30, main_wnd,
                             (HMENU)(ULONG_PTR)ID_BUTTON, inst, NULL);
    check(button != NULL && GetParent(button) == main_wnd && GetDlgItem(main_wnd, ID_BUTTON) == button, "BUTTON 자식 창");
    HWND box = CreateWindowExW(0, L"BUTTON", L"켜기", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 200, 110, 100, 24,
                               main_wnd, (HMENU)(ULONG_PTR)ID_CHECK, inst, NULL);
    check(box != NULL, "체크 상자");

    ShowWindow(main_wnd, SW_SHOW);
    check(IsWindowVisible(main_wnd), "ShowWindow");
    UpdateWindow(main_wnd);
    check(paints == 1 && erases >= 1, "UpdateWindow가 WM_ERASEBKGND와 WM_PAINT를 보냄");
    check(paint_red_ok, "BeginPaint와 EndPaint");

    COLORREF c = pixel(main_wnd, 30, 70);
    check(c == RGB(255, 0, 0), "FillRect로 칠한 빨간 사각형이 창에 있음");
    if (c != RGB(255, 0, 0)) {
        put("  받은 색: ");
        puthex(c);
        put("\n");
    }
    check(pixel(main_wnd, 5, 5) == RGB(255, 255, 255), "배경은 클래스 붓(흰색)으로 지워짐");
    check(pixel(main_wnd, 100, 60) == RGB(0, 255, 0) && pixel(main_wnd, 100, 61) == RGB(255, 255, 255), "LineTo로 그은 1픽셀 초록 선");
    check(pixel(main_wnd, 70, 90) == RGB(0, 0, 255) && pixel(main_wnd, 119, 90) == RGB(0, 0, 255) &&
              pixel(main_wnd, 95, 90) == RGB(255, 255, 255),
          "Rectangle의 파란 테두리, 속은 NULL_BRUSH로 비움");
    /* text: some black pixels in "가나다 ABC" */
    int black = 0;
    HDC dc = GetDC(main_wnd);
    for (int y = 80; y < 96; y++)
        for (int x = 130; x < 210; x++)
            if (GetPixel(dc, x, y) == 0) black++;
    ReleaseDC(main_wnd, dc);
    check(black > 40, "TextOutW로 쓴 한글과 영문 글자");
    /* the button drew itself with the 3D face colour */
    check(pixel(main_wnd, 250, 152) == GetSysColor(COLOR_BTNFACE), "버튼이 스스로 그려짐");

    pump();
    int before = paints;
    pump();
    check(paints == before, "다시 그릴 곳이 없으면 WM_PAINT가 오지 않음");
    RECT inv = { 0, 0, 10, 10 };
    InvalidateRect(main_wnd, &inv, TRUE);
    pump();
    check(paints == before + 1, "InvalidateRect 뒤 WM_PAINT 한 번");

    /* messages */
    check(SendMessageW(main_wnd, WM_USER + 5, 3, 4) == 7 && user_msgs == 1, "SendMessageW가 창 함수의 값을 돌려줌");
    PostMessageW(main_wnd, WM_USER + 5, 1, 1);
    check(user_msgs == 1, "PostMessageW는 바로 부르지 않음");
    pump();
    check(user_msgs == 2, "PostMessageW는 큐로 옴");
    (void)user_result;
}

static void timer_checks(void)
{
    check(SetTimer(main_wnd, 7, 15, NULL) == 7, "SetTimer");
    DWORD start = GetTickCount();
    MSG m;
    while (timers < 3 && GetTickCount() - start < 3000 && GetMessageW(&m, NULL, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DWORD took = GetTickCount() - start;
    check(timers >= 3 && timer_ids_ok, "WM_TIMER가 세 번 옴");
    check(took >= 30 && took < 1500, "타이머 간격이 대략 맞음");
    KillTimer(main_wnd, 7);
    int had = timers;
    Sleep(50);
    pump();
    check(timers == had, "KillTimer 뒤로는 오지 않음");
}

static void input_checks(void)
{
    SetFocus(main_wnd);
    check(GetFocus() == main_wnd, "SetFocus");
    key('A', 0);
    key('A', 1);
    pump();
    check(keydowns == 1 && keyups == 1 && last_key == 'A', "SendInput 키가 WM_KEYDOWN·WM_KEYUP으로");
    check(chars == 1 && last_char == 'a', "TranslateMessage가 WM_CHAR 'a'를 만듦");
    check(key_lparam_ok, "키 메시지의 lParam (스캔 코드, 이전 상태, 놓음)");
    key(VK_SHIFT, 0);
    key('B', 0);
    key('B', 1);
    check(GetKeyState(VK_SHIFT) < 0 || GetAsyncKeyState(VK_SHIFT) < 0, "GetKeyState로 Shift가 눌려 있음");
    key(VK_SHIFT, 1);
    pump();
    check(last_char == 'B' && shift_seen >= 1, "Shift와 함께면 대문자 'B'");

    INPUT u;
    memset(&u, 0, sizeof u);
    u.type = INPUT_KEYBOARD;
    u.u.ki.wScan = 0xD55C;      /* 한 */
    u.u.ki.dwFlags = KEYEVENTF_UNICODE;
    SendInput(1, &u, sizeof u);
    pump();
    check(last_char == 0xD55C, "KEYEVENTF_UNICODE로 한글 글자");

    click_at(main_wnd, 40, 30);
    pump();
    check(lbutton_downs == 1 && lbutton_ups == 1 && last_mx == 40 && last_my == 30, "마우스 클릭이 클라이언트 좌표로");

    click_at(main_wnd, 250, 165);
    pump();
    check(commands == 1 && command_id == ID_BUTTON && command_code == BN_CLICKED, "버튼을 누르면 부모가 WM_COMMAND(BN_CLICKED)");
    check(lbutton_downs == 1, "버튼 위의 클릭은 부모 창으로 가지 않음");
    click_at(main_wnd, 210, 120);
    pump();
    check(IsDlgButtonChecked(main_wnd, ID_CHECK) == 1, "체크 상자가 눌려서 켜짐");
}

static void memory_dc_checks(void)
{
    /* a 32-bit top-down DIB section: its pixels are memory we can read */
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 64;
    bi.bmiHeader.biHeight = -32;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HDC mem = CreateCompatibleDC(NULL);
    HBITMAP dib = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    check(mem && dib && bits, "CreateCompatibleDC와 CreateDIBSection");
    HGDIOBJ old = SelectObject(mem, dib);
    DWORD *px = bits;
    RECT r = { 0, 0, 64, 32 };
    HBRUSH b = CreateSolidBrush(RGB(0, 0, 255));
    FillRect(mem, &r, b);
    DeleteObject(b);
    check((px[0] & 0xffffff) == 0x0000ff && (px[64 * 32 - 1] & 0xffffff) == 0x0000ff, "DIB 섹션의 픽셀은 BGRA (파랑 = 0x0000ff)");
    SetPixel(mem, 3, 2, RGB(255, 0, 0));
    check((px[2 * 64 + 3] & 0xffffff) == 0xff0000, "SetPixel이 위에서 아래로 놓인 DIB의 그 자리에");
    px[5 * 64 + 6] = 0x00ff00;
    check(GetPixel(mem, 6, 5) == RGB(0, 255, 0), "프로그램이 직접 쓴 픽셀을 GetPixel이 읽음");

    /* copy it into the window and read it back */
    HDC wdc = GetDC(main_wnd);
    BitBlt(wdc, 10, 120, 64, 32, mem, 0, 0, SRCCOPY);
    check(GetPixel(wdc, 13, 122) == RGB(255, 0, 0) && GetPixel(wdc, 16, 125) == RGB(0, 255, 0) &&
              GetPixel(wdc, 40, 140) == RGB(0, 0, 255),
          "BitBlt로 메모리 DC에서 창으로");
    StretchBlt(wdc, 100, 120, 128, 64, mem, 0, 0, 64, 32, SRCCOPY);
    check(GetPixel(wdc, 106, 124) == RGB(255, 0, 0) && GetPixel(wdc, 107, 125) == RGB(255, 0, 0), "StretchBlt로 두 배 확대");

    /* StretchDIBits from a bottom-up 2x2 picture: its first row is the bottom */
    DWORD four[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
    BITMAPINFO bi2;
    memset(&bi2, 0, sizeof bi2);
    bi2.bmiHeader.biSize = sizeof bi2.bmiHeader;
    bi2.bmiHeader.biWidth = 2;
    bi2.bmiHeader.biHeight = 2;
    bi2.bmiHeader.biPlanes = 1;
    bi2.bmiHeader.biBitCount = 32;
    StretchDIBits(mem, 0, 0, 4, 4, 0, 0, 2, 2, four, &bi2, DIB_RGB_COLORS, SRCCOPY);
    check(GetPixel(mem, 0, 0) == RGB(0, 0, 255) && GetPixel(mem, 3, 0) == RGB(255, 255, 255) &&
              GetPixel(mem, 0, 3) == RGB(255, 0, 0) && GetPixel(mem, 3, 3) == RGB(0, 255, 0),
          "StretchDIBits: 아래에서 위로 놓인 그림을 뒤집고 확대");

    /* an 8-bit DIB with a palette, as old games draw */
    struct {
        BITMAPINFOHEADER h;
        RGBQUAD pal[2];
    } b8;
    memset(&b8, 0, sizeof b8);
    b8.h.biSize = sizeof b8.h;
    b8.h.biWidth = 4;
    b8.h.biHeight = -1;
    b8.h.biPlanes = 1;
    b8.h.biBitCount = 8;
    b8.h.biClrUsed = 2;
    b8.pal[1].rgbRed = 200;
    BYTE idx[4] = { 0, 1, 1, 0 };
    SetDIBitsToDevice(mem, 10, 10, 4, 1, 0, 0, 0, 1, idx, (BITMAPINFO *)&b8, DIB_RGB_COLORS);
    check(GetPixel(mem, 10, 10) == RGB(0, 0, 0) && GetPixel(mem, 11, 10) == RGB(200, 0, 0), "8비트 팔레트 DIB (SetDIBitsToDevice)");

    /* GetDIBits from an ordinary bitmap */
    HBITMAP cb = CreateCompatibleBitmap(wdc, 8, 8);
    HDC mem2 = CreateCompatibleDC(wdc);
    HGDIOBJ old2 = SelectObject(mem2, cb);
    PatBlt(mem2, 0, 0, 8, 8, WHITENESS);
    SetPixel(mem2, 0, 0, RGB(1, 2, 3));
    SelectObject(mem2, old2);
    DWORD got[64];
    BITMAPINFO gi;
    memset(&gi, 0, sizeof gi);
    gi.bmiHeader.biSize = sizeof gi.bmiHeader;
    gi.bmiHeader.biWidth = 8;
    gi.bmiHeader.biHeight = 8;      /* bottom-up: the top row comes last */
    gi.bmiHeader.biPlanes = 1;
    gi.bmiHeader.biBitCount = 32;
    int lines = GetDIBits(wdc, cb, 0, 8, got, &gi, DIB_RGB_COLORS);
    check(lines == 8 && (got[7 * 8] & 0xffffff) == 0x010203 && (got[0] & 0xffffff) == 0xffffff, "GetDIBits");
    DeleteDC(mem2);
    DeleteObject(cb);

    /* text measures */
    SIZE sz;
    GetTextExtentPoint32W(mem, L"AB가", 3, &sz);
    TEXTMETRICW tm;
    GetTextMetricsW(mem, &tm);
    check(sz.cx == 32 && sz.cy == tm.tmHeight && tm.tmHeight == 16, "글자 폭: 영문 8, 한글 16");
    HFONT big = CreateFontW(-32, 0, 0, 0, FW_BOLD, 0, 0, 0, 0, 0, 0, 0, 0, L"Arial");
    HGDIOBJ of = SelectObject(mem, big);
    GetTextExtentPoint32W(mem, L"AB", 2, &sz);
    check(sz.cx == 32 && sz.cy == 32, "두 배 크기 글꼴");
    SelectObject(mem, of);
    DeleteObject(big);

    check(GetDeviceCaps(wdc, BITSPIXEL) == 32 && GetDeviceCaps(wdc, LOGPIXELSX) == 96 && GetDeviceCaps(wdc, HORZRES) > 0,
          "GetDeviceCaps");
    ReleaseDC(main_wnd, wdc);
    SelectObject(mem, old);
    check(DeleteObject(dib), "DIB 섹션 지우기");
    check(DeleteDC(mem), "DeleteDC");
}

/* MessageBox: a window of its own, with its own message loop.  A thread
 * timer (it runs inside that loop) looks at the box and answers it. */
static int box_step, box_seen, box_owner_off, box_icon_ok, box_title_ok;
static HWND box_wnd;
static void box_timer_body(ULONG_PTR id);

static void WINAPI box_timer(HWND h, UINT msg, ULONG_PTR id, DWORD t)
{
    (void)h, (void)msg, (void)t;
    box_timer_body(id);
}

static void box_timer_body(ULONG_PTR id)
{
    HWND b = GetActiveWindow();
    WCHAR cls[16], title[16];
    if (!b || b == main_wnd || !GetClassNameW(b, cls, 16) || !weq(cls, L"#32770")) return;  /* not up yet */
    KillTimer(NULL, id);
    box_seen++;
    box_wnd = b;
    box_owner_off = !IsWindowEnabled(main_wnd);
    GetWindowTextW(b, title, 16);
    switch (box_step) {
    case 0:
        box_title_ok = weq(title, L"질문");
        box_icon_ok = pixel(b, 24, 34) == RGB(0x20, 0x70, 0xd0);    /* the question's blue circle */
        key('N', 0);                                                /* 아니요(&N) */
        key('N', 1);
        break;
    case 1:
        key(VK_RETURN, 0);                                          /* the default: 취소 */
        key(VK_RETURN, 1);
        break;
    case 2:
        key(VK_ESCAPE, 0);
        key(VK_ESCAPE, 1);
        break;
    case 3: {
        HWND yes = GetDlgItem(b, IDYES);
        box_title_ok = weq(title, L"한글 제목");
        if (yes) click_at(yes, 10, 10);
        break;
    }
    }
}

static void msgbox_checks(void)
{
    SetTimer(NULL, 0, 20, box_timer);
    int r = MessageBoxW(main_wnd, L"바꾼 내용을 저장할까요?", L"질문", MB_YESNO | MB_ICONQUESTION);
    check(box_seen == 1 && r == IDNO, "MessageBoxW: 창으로 떠서 N 키에 아니요(IDNO)");
    check(box_title_ok, "MessageBox 창의 제목");
    check(box_icon_ok, "MessageBox의 물음표 아이콘");
    check(box_owner_off, "MessageBox가 떠 있는 동안 주인 창은 꺼짐");
    check(IsWindowEnabled(main_wnd) && !IsWindow(box_wnd), "MessageBox가 닫히면 주인 창이 다시 켜지고 상자는 사라짐");

    box_step = 1;
    SetTimer(NULL, 0, 20, box_timer);
    r = MessageBoxW(main_wnd, L"계속할까요?", NULL, MB_OKCANCEL | MB_DEFBUTTON2);
    check(box_seen == 2 && r == IDCANCEL, "Enter는 기본 단추(MB_DEFBUTTON2: 취소)");

    box_step = 2;
    SetTimer(NULL, 0, 20, box_timer);
    r = MessageBoxW(NULL, L"끝났습니다.\n두 번째 줄입니다.", L"알림", MB_OK | MB_ICONERROR);
    check(box_seen == 3 && r == IDOK, "MB_OK 상자는 Esc에 IDOK");

    box_step = 3;
    SetTimer(NULL, 0, 20, box_timer);
    r = MessageBoxA(main_wnd, "UTF-8 text", "\xed\x95\x9c\xea\xb8\x80 \xec\xa0\x9c\xeb\xaa\xa9", MB_YESNO);
    check(box_seen == 4 && r == IDYES && box_title_ok, "MessageBoxA (UTF-8 제목), 예 단추를 마우스로 누름");
}

static void end_checks(void)
{
    /* WM_CLOSE -> DefWindowProc -> DestroyWindow -> WM_DESTROY -> PostQuitMessage(42) */
    PostMessageW(main_wnd, WM_CLOSE, 0, 0);
    MSG m;
    int quit = -1;
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 3000) {
        BOOL r = GetMessageW(&m, NULL, 0, 0);
        if (!r) {
            quit = (int)m.wParam;
            break;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    check(closes == 1 && destroyed == 1 && ncdestroyed == 1, "WM_CLOSE, WM_DESTROY, WM_NCDESTROY");
    check(quit == 42, "GetMessageW가 WM_QUIT에서 0, wParam은 PostQuitMessage의 값");
    check(!IsWindow(main_wnd) && !IsWindow(button), "창과 자식 창이 모두 사라짐");
}

/* an ANSI window procedure gets UTF-8 text */
static int ansi_ok;
static LRESULT WINAPI ansi_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CREATE) {
        const char *name = ((const char **)lp)[7];      /* CREATESTRUCTA.lpszName */
        ansi_ok = name && (unsigned char)name[0] == 0xed && (unsigned char)name[1] == 0x95 && (unsigned char)name[2] == 0x9c;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void ansi_checks(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = ansi_proc;
    wc.lpszClassName = "DittoAnsi";
    check(RegisterClassA(&wc) != 0, "RegisterClassA");
    HWND h = CreateWindowExA(0, "DittoAnsi", "\xed\x95\x9c\xea\xb8\x80", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, NULL, NULL,
                             NULL, NULL);
    check(h && ansi_ok, "ANSI 창 함수가 UTF-8 제목을 받음");
    WCHAR t[8];
    check(GetWindowTextW(h, t, 8) == 2 && t[0] == 0xD55C && t[1] == 0xAE00, "ANSI로 만든 창의 제목을 UTF-16으로 (한글)");
    DestroyWindow(h);
}

/* a window that draws its own frame: WM_NCCALCSIZE gives it the whole
 * window as its client area, and WM_WINDOWPOSCHANGED brings WM_SIZE
 * through DefWindowProc */
static int frame_poschanged, frame_size_w;
static LRESULT WINAPI frame_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == 0x0083 /* WM_NCCALCSIZE */ && wp) return 0;     /* no frame */
    if (msg == 0x0047 /* WM_WINDOWPOSCHANGED */) frame_poschanged++;
    if (msg == WM_SIZE) frame_size_w = (int)(lp & 0xffff);
    return DefWindowProcW(h, msg, wp, lp);
}

static void frame_checks(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = frame_proc;
    wc.lpszClassName = L"DittoFrame";
    check(RegisterClassExW(&wc) != 0, "RegisterClassExW (테두리를 스스로 그리는 창)");
    HWND h = CreateWindowExW(0, L"DittoFrame", L"frame", WS_OVERLAPPEDWINDOW, 0, 0, 300, 200, NULL, NULL, NULL, NULL);
    RECT cr;
    GetClientRect(h, &cr);
    check(h && cr.right == 300 && cr.bottom == 200, "WM_NCCALCSIZE가 0을 돌려주면 창 전체가 클라이언트 영역");
    frame_poschanged = 0;
    SetWindowPos(h, NULL, 0, 0, 340, 220, SWP_NOMOVE | SWP_NOZORDER);
    GetClientRect(h, &cr);
    check(frame_poschanged == 1 && frame_size_w == 340 && cr.right == 340 && cr.bottom == 220,
          "SetWindowPos: WM_WINDOWPOSCHANGED, 그리고 DefWindowProc가 보내는 WM_SIZE");
    DestroyWindow(h);
}

/* ---- the standard controls: EDIT, LISTBOX, COMBOBOX, rich edit ---- */

#define EM_GETSEL 0x00B0
#define WM_GETTEXTLENGTH 0x000E
#ifndef VK_HOME
#define VK_HOME 0x24
#endif
#ifndef VK_UP
#define VK_UP 0x26
#endif
#ifndef VK_DOWN
#define VK_DOWN 0x28
#endif
#ifndef VK_LEFT
#define VK_LEFT 0x25
#endif
#ifndef VK_BACK
#define VK_BACK 0x08
#endif
#ifndef VK_RETURN
#define VK_RETURN 0x0D
#endif
#define EM_SETSEL 0x00B1
#define EM_GETLINECOUNT 0x00BA
#define EM_LINEINDEX 0x00BB
#define EM_LINELENGTH 0x00C1
#define EM_REPLACESEL 0x00C2
#define EM_GETLINE 0x00C4
#define EM_LIMITTEXT 0x00C5
#define EM_UNDO 0x00C7
#define EM_LINEFROMCHAR 0x00C9
#define EM_GETPASSWORDCHAR 0x00D2
#define EM_EXLIMITTEXT 0x0435
#define WM_COPY 0x0301
#define WM_PASTE 0x0302
#define ES_MULTILINE 0x0004
#define ES_PASSWORD 0x0020
#define ES_AUTOHSCROLL 0x0080
#define ES_NUMBER 0x2000
#define EN_CHANGE 0x0300
#define EN_MAXTEXT 0x0501
#define LBS_NOTIFY 0x0001
#define LBS_SORT 0x0002
#define LBS_EXTENDEDSEL 0x0800
#define LB_ADDSTRING 0x0180
#define LB_DELETESTRING 0x0182
#define LB_SELITEMRANGEEX 0x0183
#define LB_SETCURSEL 0x0186
#define LB_GETCURSEL 0x0188
#define LB_GETTEXT 0x0189
#define LB_GETCOUNT 0x018B
#define LB_FINDSTRING 0x018F
#define LB_GETSELCOUNT 0x0190
#define LB_GETSELITEMS 0x0191
#define LB_GETITEMDATA 0x0199
#define LB_SETITEMDATA 0x019A
#define LB_GETITEMHEIGHT 0x01A1
#define LBN_SELCHANGE 1
#define CBS_DROPDOWN 0x0002
#define CBS_DROPDOWNLIST 0x0003
#define CB_ADDSTRING 0x0143
#define CB_GETCOUNT 0x0146
#define CB_GETCURSEL 0x0147
#define CB_GETLBTEXT 0x0148
#define CB_SETCURSEL 0x014E
#define CB_SHOWDROPDOWN 0x014F
#define CB_GETDROPPEDSTATE 0x0157
#define CB_GETCOMBOBOXINFO 0x0164
#define CBN_SELCHANGE 1
#define CBN_EDITCHANGE 5
#define CBN_DROPDOWN 7
#define CBN_CLOSEUP 8
#define WS_GROUP 0x00020000u

static int ctl_cmds[16][2], ctl_ncmds;

static int ctl_seen(int id, int code)
{
    for (int i = 0; i < ctl_ncmds; i++)
        if (ctl_cmds[i][0] == id && ctl_cmds[i][1] == code) return 1;
    return 0;
}

static LRESULT WINAPI ctlparent_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COMMAND && ctl_ncmds < 16) {
        ctl_cmds[ctl_ncmds][0] = LOWORD(wp);
        ctl_cmds[ctl_ncmds++][1] = HIWORD(wp);
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void type_text(const WCHAR *s)
{
    for (; *s; s++) {
        INPUT u;
        memset(&u, 0, sizeof u);
        u.type = INPUT_KEYBOARD;
        u.u.ki.wScan = *s;
        u.u.ki.dwFlags = KEYEVENTF_UNICODE;
        SendInput(1, &u, sizeof u);
    }
    pump();
}

static void tap(WORD vk)
{
    key(vk, 0);
    key(vk, 1);
    pump();
}

static int text_is(HWND w, const WCHAR *want)
{
    WCHAR b[128];
    GetWindowTextW(w, b, 128);
    return weq(b, want);
}

static void control_checks(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = ctlparent_proc;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"DittoControls";
    RegisterClassExW(&wc);
    HWND p = CreateWindowExW(0, L"DittoControls", L"controls", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 420, 300, NULL,
                             NULL, NULL, NULL);
    HWND e = CreateWindowExW(0, L"EDIT", L"abc", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 10, 10, 200, 24,
                             p, (HMENU)(ULONG_PTR)201, NULL, NULL);
    check(e && text_is(e, L"abc") && SendMessageW(e, WM_GETTEXTLENGTH, 0, 0) == 3, "EDIT: 만들 때의 글");
    SetFocus(e);
    SendMessageW(e, EM_SETSEL, 3, 3);
    ctl_ncmds = 0;
    type_text(L"x한글");
    check(text_is(e, L"abcx한글") && ctl_seen(201, EN_CHANGE), "EDIT: 타자와 한글 입력, 부모에 EN_CHANGE");
    tap(VK_BACK);
    tap(VK_LEFT);
    key(VK_SHIFT, 0);
    tap(VK_HOME);
    key(VK_SHIFT, 1);
    pump();
    DWORD a = 0, z = 0;
    SendMessageW(e, EM_GETSEL, (WPARAM)&a, (LPARAM)&z);
    check(text_is(e, L"abcx한") && a == 0 && z == 4, "EDIT: Backspace, 왼쪽 화살표, Shift+Home으로 고르기 (EM_GETSEL)");
    SendMessageW(e, EM_REPLACESEL, TRUE, (LPARAM)L"Z");
    check(text_is(e, L"Z한"), "EDIT: EM_REPLACESEL");
    SendMessageW(e, EM_UNDO, 0, 0);
    check(text_is(e, L"abcx한"), "EDIT: EM_UNDO");
    SendMessageW(e, EM_LIMITTEXT, 6, 0);
    SendMessageW(e, EM_SETSEL, 5, 5);
    ctl_ncmds = 0;
    type_text(L"12");
    check(text_is(e, L"abcx한1") && ctl_seen(201, EN_MAXTEXT), "EDIT: EM_LIMITTEXT 너머는 받지 않고 EN_MAXTEXT");
    SendMessageW(e, EM_SETSEL, 0, 3);
    SendMessageW(e, WM_COPY, 0, 0);

    HWND num = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_NUMBER, 10, 40, 100, 24, p, NULL, NULL,
                               NULL);
    SetFocus(num);
    type_text(L"4a2");
    SendMessageW(num, WM_PASTE, 0, 0);
    check(text_is(num, L"42abc"), "EDIT: ES_NUMBER는 숫자만 타자로 받고, WM_PASTE는 클립보드의 글");
    HWND pw = CreateWindowExW(0, L"EDIT", L"secret", WS_CHILD | WS_VISIBLE | ES_PASSWORD, 120, 40, 100, 24, p, NULL,
                              NULL, NULL);
    check(SendMessageW(pw, EM_GETPASSWORDCHAR, 0, 0) != 0 && text_is(pw, L"secret"), "EDIT: ES_PASSWORD");

    HWND m = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOHSCROLL, 10, 70, 200, 80,
                             p, NULL, NULL, NULL);
    SetWindowTextW(m, L"one\r\ntwo\r\nthree");
    WCHAR line[16];
    line[0] = 15;
    LRESULT got = SendMessageW(m, EM_GETLINE, 2, (LPARAM)line);
    line[got > 0 && got < 16 ? got : 0] = 0;
    check(SendMessageW(m, EM_GETLINECOUNT, 0, 0) == 3 && SendMessageW(m, EM_LINEINDEX, 1, 0) == 5 &&
              SendMessageW(m, EM_LINELENGTH, 5, 0) == 3 && SendMessageW(m, EM_LINEFROMCHAR, 11, 0) == 2 &&
              got == 5 && weq(line, L"three"),
          "EDIT: 여러 줄 (EM_GETLINECOUNT, EM_LINEINDEX, EM_LINELENGTH, EM_LINEFROMCHAR, EM_GETLINE)");
    SetFocus(m);
    SendMessageW(m, EM_SETSEL, 3, 3);
    tap(VK_RETURN);
    tap(VK_DOWN);
    type_text(L"!");
    check(text_is(m, L"one\r\n\r\n!two\r\nthree"), "EDIT: Enter는 줄을 나누고 아래 화살표는 다음 줄로");
    pump();
    UpdateWindow(p);
    pump();
    int dark = 0;
    for (int y = 12; y < 32; y++)
        for (int x = 12; x < 60; x++)
            if ((pixel(e, x - 10, y - 10) & 0xffffff) < 0x606060) dark++;
    check(pixel(e, 150, 12) == RGB(255, 255, 255) && dark > 10, "EDIT: 흰 바탕에 검은 글자를 그림");

    /* LISTBOX */
    HWND lb = CreateWindowExW(0, L"LISTBOX", NULL, WS_CHILD | WS_VISIBLE | WS_BORDER | LBS_NOTIFY | LBS_SORT, 220, 10,
                              150, 100, p, (HMENU)(ULONG_PTR)202, NULL, NULL);
    SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)L"pear");
    SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)L"apple");
    SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)L"fig");
    WCHAR it[16];
    SendMessageW(lb, LB_GETTEXT, 0, (LPARAM)it);
    check(SendMessageW(lb, LB_GETCOUNT, 0, 0) == 3 && weq(it, L"apple") &&
              SendMessageW(lb, LB_FINDSTRING, (WPARAM)-1, (LPARAM)L"fi") == 1,
          "LISTBOX: LBS_SORT로 정렬, LB_FINDSTRING");
    SendMessageW(lb, LB_SETITEMDATA, 2, 77);
    SendMessageW(lb, LB_SETCURSEL, 2, 0);
    check(SendMessageW(lb, LB_GETCURSEL, 0, 0) == 2 && SendMessageW(lb, LB_GETITEMDATA, 2, 0) == 77,
          "LISTBOX: LB_SETCURSEL, 항목 데이터");
    int ih = (int)SendMessageW(lb, LB_GETITEMHEIGHT, 0, 0);
    ctl_ncmds = 0;
    click_at(lb, 20, ih / 2);
    pump();
    int clicked = SendMessageW(lb, LB_GETCURSEL, 0, 0) == 0 && ctl_seen(202, LBN_SELCHANGE);
    ctl_ncmds = 0;
    tap(VK_DOWN);
    check(clicked && SendMessageW(lb, LB_GETCURSEL, 0, 0) == 1 && ctl_seen(202, LBN_SELCHANGE),
          "LISTBOX: 클릭과 아래 화살표로 고르면 LBN_SELCHANGE");
    SendMessageW(lb, LB_DELETESTRING, 0, 0);
    check(SendMessageW(lb, LB_GETCOUNT, 0, 0) == 2, "LISTBOX: LB_DELETESTRING");
    HWND ml = CreateWindowExW(0, L"LISTBOX", NULL, WS_CHILD | WS_VISIBLE | LBS_EXTENDEDSEL, 220, 120, 150, 60, p, NULL,
                              NULL, NULL);
    for (int i = 0; i < 5; i++) SendMessageW(ml, LB_ADDSTRING, 0, (LPARAM)L"item");
    SendMessageW(ml, LB_SELITEMRANGEEX, 1, 3);
    int items[8] = {0};
    check(SendMessageW(ml, LB_GETSELCOUNT, 0, 0) == 3 && SendMessageW(ml, LB_GETSELITEMS, 8, (LPARAM)items) == 3 &&
              items[0] == 1 && items[2] == 3,
          "LISTBOX: 여러 항목 고르기 (LB_SELITEMRANGEEX, LB_GETSELITEMS)");

    /* COMBOBOX */
    HWND cb = CreateWindowExW(0, L"COMBOBOX", NULL, WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 10, 160, 150, 200, p,
                              (HMENU)(ULONG_PTR)203, NULL, NULL);
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"빨강");
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"초록");
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"파랑");
    SendMessageW(cb, CB_SETCURSEL, 1, 0);
    RECT cr;
    GetClientRect(cb, &cr);
    check(SendMessageW(cb, CB_GETCOUNT, 0, 0) == 3 && text_is(cb, L"초록") && cr.bottom < 40,
          "COMBOBOX: 항목, CB_SETCURSEL, 닫힌 상자는 한 줄 높이");
    ctl_ncmds = 0;
    click_at(cb, 20, cr.bottom / 2);
    pump();
    int dropped = SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0) == 1 && ctl_seen(203, CBN_DROPDOWN);
    struct {
        DWORD size;
        RECT item, button;
        DWORD state;
        HWND combo, item_w, list;
    } ci;
    memset(&ci, 0, sizeof ci);
    ci.size = sizeof ci;
    SendMessageW(cb, CB_GETCOMBOBOXINFO, 0, (LPARAM)&ci);
    int lih = ci.list ? (int)SendMessageW(ci.list, LB_GETITEMHEIGHT, 0, 0) : 16;
    ctl_ncmds = 0;
    if (ci.list) click_at(ci.list, 20, lih * 2 + lih / 2);
    pump();
    check(dropped && ci.list && SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0) == 0 &&
              SendMessageW(cb, CB_GETCURSEL, 0, 0) == 2 && ctl_seen(203, CBN_SELCHANGE) &&
              ctl_seen(203, CBN_CLOSEUP) && text_is(cb, L"파랑"),
          "COMBOBOX: 눌러서 펼치고 목록에서 고르면 CBN_SELCHANGE·CBN_CLOSEUP");
    SetFocus(cb);
    ctl_ncmds = 0;
    tap(VK_UP);
    check(SendMessageW(cb, CB_GETCURSEL, 0, 0) == 1 && ctl_seen(203, CBN_SELCHANGE), "COMBOBOX: 닫힌 채 위 화살표");
    HWND cd = CreateWindowExW(0, L"COMBOBOX", NULL, WS_CHILD | WS_VISIBLE | CBS_DROPDOWN, 170, 160, 150, 200, p,
                              (HMENU)(ULONG_PTR)204, NULL, NULL);
    SendMessageW(cd, CB_ADDSTRING, 0, (LPARAM)L"one");
    SetFocus(cd);
    ctl_ncmds = 0;
    type_text(L"새것");
    check(text_is(cd, L"새것") && ctl_seen(204, CBN_EDITCHANGE), "COMBOBOX: CBS_DROPDOWN의 입력 칸, CBN_EDITCHANGE");

    /* BUTTON's kinds */
    HWND r1 = CreateWindowExW(0, L"BUTTON", L"하나", WS_CHILD | WS_VISIBLE | WS_GROUP | 9 /* BS_AUTORADIOBUTTON */, 10, 250,
                              80, 20, p, (HMENU)(ULONG_PTR)211, NULL, NULL);
    HWND r2 = CreateWindowExW(0, L"BUTTON", L"둘", WS_CHILD | WS_VISIBLE | 9, 100, 250, 80, 20, p,
                              (HMENU)(ULONG_PTR)212, NULL, NULL);
    HWND r3 = CreateWindowExW(0, L"BUTTON", L"다른 무리", WS_CHILD | WS_VISIBLE | WS_GROUP | 9, 190, 250, 80, 20, p,
                              (HMENU)(ULONG_PTR)213, NULL, NULL);
    SendMessageW(r3, 0x00F1 /* BM_SETCHECK */, 1, 0);
    click_at(r1, 5, 10);
    pump();
    int first = SendMessageW(r1, BM_GETCHECK, 0, 0) == 1;
    click_at(r2, 5, 10);
    pump();
    check(first && SendMessageW(r1, BM_GETCHECK, 0, 0) == 0 && SendMessageW(r2, BM_GETCHECK, 0, 0) == 1 &&
              SendMessageW(r3, BM_GETCHECK, 0, 0) == 1,
          "BUTTON: 자동 라디오 버튼은 WS_GROUP 무리 안에서 하나만");
    HWND t3 = CreateWindowExW(0, L"BUTTON", L"세 상태", WS_CHILD | WS_VISIBLE | 6 /* BS_AUTO3STATE */, 280, 250, 100, 20,
                              p, NULL, NULL, NULL);
    SendMessageW(t3, 0x00F5 /* BM_CLICK */, 0, 0);
    SendMessageW(t3, 0x00F5, 0, 0);
    int two = (int)SendMessageW(t3, BM_GETCHECK, 0, 0);
    SendMessageW(t3, 0x00F5, 0, 0);
    check(two == 2 && SendMessageW(t3, BM_GETCHECK, 0, 0) == 0, "BUTTON: BS_AUTO3STATE는 꺼짐, 켜짐, 중간으로 돎");
    HWND gb = CreateWindowExW(0, L"BUTTON", L"무리", WS_CHILD | WS_VISIBLE | 7 /* BS_GROUPBOX */, 300, 200, 100, 40, p,
                              (HMENU)(ULONG_PTR)214, NULL, NULL);
    HWND pb = CreateWindowExW(0, L"BUTTON", L"확인", WS_CHILD | WS_VISIBLE, 300, 120, 80, 24, p, (HMENU)(ULONG_PTR)215,
                              NULL, NULL);
    ctl_ncmds = 0;
    click_at(gb, 50, 30);
    pump();
    SetFocus(pb);
    tap(VK_SPACE);
    check(!ctl_seen(214, 0) && ctl_seen(215, 0) && SendMessageW(gb, 0x0087 /* WM_GETDLGCODE */, 0, 0) == 0x100,
          "BUTTON: 무리 상자는 눌리지 않고, 스페이스 바가 버튼을 누름");
    HWND re = CreateWindowExW(0, L"RichEdit20W", L"rich", WS_CHILD | WS_VISIBLE | ES_MULTILINE, 10, 200, 150, 40, p,
                              NULL, NULL, NULL);
    SendMessageW(re, EM_EXLIMITTEXT, 0, 100);
    check(re && text_is(re, L"rich"), "RichEdit20W: 여러 줄 편집 칸으로");
    DestroyWindow(p);
    pump();
}

/* ---- common controls: list view, tree view, tabs, status bar, track bar, up-down ---- */

static int ntf[32][2], nntf;

static int ntf_seen(int id, int code)
{
    for (int i = 0; i < nntf; i++)
        if (ntf[i][0] == id && ntf[i][1] == code) return 1;
    return 0;
}

static LRESULT WINAPI ccparent_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == 0x004E /* WM_NOTIFY */ && nntf < 32) {
        const struct {
            HWND from;
            ULONG_PTR id;
            UINT code;
        } *nm = (const void *)lp;
        ntf[nntf][0] = (int)nm->id;
        ntf[nntf++][1] = (int)nm->code;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

typedef struct {
    UINT mask;
    int item, sub;
    UINT state, stateMask;
    WCHAR *text;
    int cap, image;
    LPARAM param;
    int indent;
} LVITEMW_;
typedef struct {
    UINT mask;
    int fmt, cx;
    WCHAR *text;
    int cap, sub;
} LVCOLUMNW_;
typedef struct {
    UINT mask;
    void *item;
    UINT state, stateMask;
    WCHAR *text;
    int cap, image, selimage, children;
    LPARAM param;
} TVITEMW_;
typedef struct {
    void *parent, *after;
    TVITEMW_ item;
    BYTE more[16];
} TVINSERTW_;

static void common_control_checks(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = ccparent_proc;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"DittoCommon";
    RegisterClassExW(&wc);
    HWND p = CreateWindowExW(0, L"DittoCommon", L"common", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 500, 400, NULL,
                             NULL, NULL, NULL);
    HWND lv = CreateWindowExW(0, L"SysListView32", NULL, WS_CHILD | WS_VISIBLE | 1 /* LVS_REPORT */ | 4 /* SINGLESEL */,
                              10, 10, 300, 150, p, (HMENU)(ULONG_PTR)301, NULL, NULL);
    LVCOLUMNW_ col = {2 | 4, 0, 120, L"이름", 0, 0};
    SendMessageW(lv, 0x1061 /* LVM_INSERTCOLUMNW */, 0, (LPARAM)&col);
    col.text = L"크기";
    col.cx = 80;
    SendMessageW(lv, 0x1061, 1, (LPARAM)&col);
    SendMessageW(lv, 0x1036 /* LVM_SETEXTENDEDLISTVIEWSTYLE */, 0x20, 0x20);
    const WCHAR *names[3] = {L"하나.txt", L"둘.txt", L"셋.txt"};
    for (int i = 0; i < 3; i++) {
        LVITEMW_ it = {1 | 4, i, 0, 0, 0, (WCHAR *)names[i], 0, 0, 100 + i, 0};
        SendMessageW(lv, 0x104D /* LVM_INSERTITEMW */, 0, (LPARAM)&it);
        LVITEMW_ sub = {1, i, 1, 0, 0, L"1 KB", 0, 0, 0, 0};
        SendMessageW(lv, 0x1074 /* LVM_SETITEMTEXTW */, i, (LPARAM)&sub);
    }
    WCHAR buf[32];
    LVITEMW_ get = {1 | 4, 1, 1, 0, 0, buf, 32, 0, 0, 0};
    SendMessageW(lv, 0x104B /* LVM_GETITEMW */, 0, (LPARAM)&get);
    check(SendMessageW(lv, 0x1004 /* LVM_GETITEMCOUNT */, 0, 0) == 3 && weq(buf, L"1 KB") && get.param == 101,
          "SysListView32: 열, 항목, 하위 항목, lParam");
    nntf = 0;
    click_at(lv, 30, 18 + 18 * 2 + 8);
    pump();
    int sel = (int)SendMessageW(lv, 0x100C /* LVM_GETNEXTITEM */, (WPARAM)-1, 2 /* LVNI_SELECTED */);
    check(sel >= 1 && ntf_seen(301, -101 /* LVN_ITEMCHANGED */) && ntf_seen(301, -2 /* NM_CLICK */),
          "SysListView32: 클릭으로 고르면 LVN_ITEMCHANGED와 NM_CLICK");
    SetFocus(lv);
    nntf = 0;
    int before = sel;
    tap(VK_UP);
    sel = (int)SendMessageW(lv, 0x100C, (WPARAM)-1, 2);
    check(sel == before - 1 && SendMessageW(lv, 0x1032 /* LVM_GETSELECTEDCOUNT */, 0, 0) == 1,
          "SysListView32: 위 화살표, 하나만 고름 (LVS_SINGLESEL)");
    SendMessageW(lv, 0x1008 /* LVM_DELETEITEM */, 0, 0);
    LVITEMW_ g0 = {1, 0, 0, 0, 0, buf, 32, 0, 0, 0};
    SendMessageW(lv, 0x1073 /* LVM_GETITEMTEXTW */, 0, (LPARAM)&g0);
    check(SendMessageW(lv, 0x1004, 0, 0) == 2 && weq(buf, L"둘.txt"), "SysListView32: LVM_DELETEITEM");

    HWND tv = CreateWindowExW(0, L"SysTreeView32", NULL, WS_CHILD | WS_VISIBLE | 1 | 2 | 4, 320, 10, 160, 150, p,
                              (HMENU)(ULONG_PTR)302, NULL, NULL);
    TVINSERTW_ ins;
    memset(&ins, 0, sizeof ins);
    ins.parent = (void *)(LONG_PTR)-0x10000;            /* TVI_ROOT */
    ins.after = (void *)(LONG_PTR)-0xFFFE;              /* TVI_LAST */
    ins.item.mask = 1 | 4;
    ins.item.text = L"폴더";
    ins.item.param = 7;
    void *root = (void *)SendMessageW(tv, 0x1132 /* TVM_INSERTITEMW */, 0, (LPARAM)&ins);
    ins.parent = root;
    ins.item.text = L"파일 1";
    void *c1 = (void *)SendMessageW(tv, 0x1132, 0, (LPARAM)&ins);
    ins.item.text = L"파일 2";
    void *c2 = (void *)SendMessageW(tv, 0x1132, 0, (LPARAM)&ins);
    check(root && c1 && c2 && SendMessageW(tv, 0x1105 /* TVM_GETCOUNT */, 0, 0) == 3 &&
              (void *)SendMessageW(tv, 0x110A, 4 /* TVGN_CHILD */, (LPARAM)root) == c1 &&
              (void *)SendMessageW(tv, 0x110A, 1 /* TVGN_NEXT */, (LPARAM)c1) == c2,
          "SysTreeView32: 항목 아래 항목 (TVM_INSERTITEMW, TVM_GETNEXTITEM)");
    nntf = 0;
    SendMessageW(tv, 0x1102 /* TVM_EXPAND */, 2, (LPARAM)root);
    SendMessageW(tv, 0x110B /* TVM_SELECTITEM */, 9 /* TVGN_CARET */, (LPARAM)c2);
    TVITEMW_ ti;
    memset(&ti, 0, sizeof ti);
    ti.mask = 1 | 8 | 0x10;
    ti.item = root;
    ti.text = buf;
    ti.cap = 32;
    ti.stateMask = 0xff;
    SendMessageW(tv, 0x113E /* TVM_GETITEMW */, 0, (LPARAM)&ti);
    check(weq(buf, L"폴더") && (ti.state & 0x20) && (void *)SendMessageW(tv, 0x110A, 9, 0) == c2 &&
              ntf_seen(302, -455 /* TVN_ITEMEXPANDEDW */) && ntf_seen(302, -451 /* TVN_SELCHANGEDW */),
          "SysTreeView32: 펼치기와 고르기 (TVN_ITEMEXPANDEDW, TVN_SELCHANGEDW)");
    SetFocus(tv);
    tap(VK_UP);
    int up_ok = (void *)SendMessageW(tv, 0x110A, 9, 0) == c1;
    tap(VK_LEFT);
    tap(VK_LEFT);
    memset(&ti, 0, sizeof ti);
    ti.mask = 8 | 0x10;
    ti.item = root;
    ti.stateMask = 0xff;
    SendMessageW(tv, 0x113E, 0, (LPARAM)&ti);
    check(up_ok && (void *)SendMessageW(tv, 0x110A, 9, 0) == root && !(ti.state & 0x20),
          "SysTreeView32: 위 화살표, 왼쪽 화살표로 부모로 가고 접기");

    HWND tab = CreateWindowExW(0, L"SysTabControl32", NULL, WS_CHILD | WS_VISIBLE, 10, 170, 300, 100, p,
                               (HMENU)(ULONG_PTR)303, NULL, NULL);
    struct {
        UINT mask, state, stateMask;
        WCHAR *text;
        int cap, image;
        LPARAM param;
    } tci = {1, 0, 0, L"일반", 0, 0, 0};
    SendMessageW(tab, 0x133E /* TCM_INSERTITEMW */, 0, (LPARAM)&tci);
    tci.text = L"고급 설정";
    SendMessageW(tab, 0x133E, 1, (LPARAM)&tci);
    RECT tr;
    SendMessageW(tab, 0x130A /* TCM_GETITEMRECT */, 1, (LPARAM)&tr);
    nntf = 0;
    click_at(tab, (tr.left + tr.right) / 2, (tr.top + tr.bottom) / 2);
    pump();
    check(SendMessageW(tab, 0x1304 /* TCM_GETITEMCOUNT */, 0, 0) == 2 &&
              SendMessageW(tab, 0x130B /* TCM_GETCURSEL */, 0, 0) == 1 && ntf_seen(303, -551 /* TCN_SELCHANGE */),
          "SysTabControl32: 탭을 누르면 TCN_SELCHANGE");
    HWND sb = CreateWindowExW(0, L"msctls_statusbar32", NULL, WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, p, NULL, NULL, NULL);
    int parts[2] = {100, -1};
    SendMessageW(sb, 0x0404 /* SB_SETPARTS */, 2, (LPARAM)parts);
    SendMessageW(sb, 0x040B /* SB_SETTEXTW */, 1, (LPARAM)L"준비");
    RECT sr, pr;
    GetWindowRect(sb, &sr);
    GetWindowRect(p, &pr);
    WCHAR st[16];
    SendMessageW(sb, 0x040D /* SB_GETTEXTW */, 1, (LPARAM)st);
    check(weq(st, L"준비") && sr.bottom > sr.top && sr.bottom <= pr.bottom && sr.top > pr.top + 300,
          "msctls_statusbar32: 칸과 글, 부모의 아래에 붙음");
    HWND trk = CreateWindowExW(0, L"msctls_trackbar32", NULL, WS_CHILD | WS_VISIBLE, 10, 280, 200, 30, p,
                               (HMENU)(ULONG_PTR)304, NULL, NULL);
    SendMessageW(trk, 0x0406 /* TBM_SETRANGE */, TRUE, (LPARAM)(0 | (10 << 16)));
    SendMessageW(trk, 0x0405 /* TBM_SETPOS */, TRUE, 4);
    SetFocus(trk);
    tap(VK_RIGHT);
    HWND buddy = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE, 220, 280, 50, 24, p, NULL, NULL, NULL);
    HWND ud = CreateWindowExW(0, L"msctls_updown32", NULL, WS_CHILD | WS_VISIBLE | 2 /* UDS_SETBUDDYINT */, 270, 280,
                              16, 24, p, NULL, NULL, NULL);
    SendMessageW(ud, 0x0469 /* UDM_SETBUDDY */, (WPARAM)buddy, 0);
    SendMessageW(ud, 0x046F /* UDM_SETRANGE32 */, 0, 20);
    SendMessageW(ud, 0x0471 /* UDM_SETPOS32 */, 0, 5);
    click_at(ud, 8, 4);
    pump();
    check(SendMessageW(trk, 0x0400 /* TBM_GETPOS */, 0, 0) == 5 && SendMessageW(ud, 0x0472 /* UDM_GETPOS32 */, 0, 0) == 6 &&
              text_is(buddy, L"6"),
          "msctls_trackbar32와 msctls_updown32: 범위 안의 값, 짝 EDIT에 숫자");
    HWND tb = CreateWindowExW(0, L"ToolbarWindow32", NULL, WS_CHILD | WS_VISIBLE, 0, 0, 100, 20, p, NULL, NULL, NULL);
    check(tb != NULL, "ToolbarWindow32: 그리지는 않아도 만들어짐");
    DestroyWindow(p);
    pump();
}

/* ---- GDI+: a bitmap drawn on and read back, images from files, a window's DC ---- */

typedef struct {
    UINT version;
    void *debug_cb;
    BOOL no_thread, no_codecs;
} GdiplusStartupInput;
typedef struct {
    UINT w, h;
    int stride, format;
    void *scan0;
    ULONG_PTR reserved;
} BitmapData;
typedef struct {
    float x, y, w, h;
} RectF;
IMP int WINAPI GdiplusStartup(ULONG_PTR *, const GdiplusStartupInput *, void *);
IMP void WINAPI GdiplusShutdown(ULONG_PTR);
IMP int WINAPI GdipCreateBitmapFromScan0(int, int, int, int, BYTE *, void **);
IMP int WINAPI GdipCreateBitmapFromFile(const WCHAR *, void **);
IMP int WINAPI GdipDisposeImage(void *);
IMP int WINAPI GdipGetImageWidth(void *, UINT *);
IMP int WINAPI GdipGetImageHeight(void *, UINT *);
IMP int WINAPI GdipGetImageGraphicsContext(void *, void **);
IMP int WINAPI GdipCreateFromHDC(HDC, void **);
IMP int WINAPI GdipDeleteGraphics(void *);
IMP int WINAPI GdipGraphicsClear(void *, DWORD);
IMP int WINAPI GdipCreateSolidFill(DWORD, void **);
IMP int WINAPI GdipDeleteBrush(void *);
IMP int WINAPI GdipCreatePen1(DWORD, float, int, void **);
IMP int WINAPI GdipDeletePen(void *);
IMP int WINAPI GdipFillRectangleI(void *, void *, int, int, int, int);
IMP int WINAPI GdipFillEllipse(void *, void *, float, float, float, float);
IMP int WINAPI GdipDrawLineI(void *, void *, int, int, int, int);
IMP int WINAPI GdipDrawRectangleI(void *, void *, int, int, int, int);
IMP int WINAPI GdipBitmapGetPixel(void *, int, int, DWORD *);
IMP int WINAPI GdipBitmapLockBits(void *, const int *, UINT, int, BitmapData *);
IMP int WINAPI GdipBitmapUnlockBits(void *, BitmapData *);
IMP int WINAPI GdipDrawImageI(void *, void *, int, int);
IMP int WINAPI GdipTranslateWorldTransform(void *, float, float, int);
IMP int WINAPI GdipCreateFontFamilyFromName(const WCHAR *, void *, void **);
IMP int WINAPI GdipCreateFont(void *, float, int, int, void **);
IMP int WINAPI GdipDeleteFont(void *);
IMP int WINAPI GdipDeleteFontFamily(void *);
IMP int WINAPI GdipDrawString(void *, const WCHAR *, int, void *, const RectF *, void *, void *);
IMP int WINAPI GdipCreateHBITMAPFromBitmap(void *, HBITMAP *, DWORD);
#define GetRValue(c) ((BYTE)(c))
#define GetBValue(c) ((BYTE)((c) >> 16))
typedef struct {
    LONG bmType, bmWidth, bmHeight, bmWidthBytes;
    WORD bmPlanes, bmBitsPixel;
    void *bmBits;
} BITMAP;
IMP int WINAPI GetObjectW(HANDLE, int, void *);

/* small images made with ImageMagick: a 6x4 RGBA PNG (left three columns red, the rest
 * blue at half alpha), a 9x7 interlaced palette PNG (white, green from 3,2), a 5x3 BMP */
static const BYTE a_png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x04, 0x08, 0x06, 0x00, 0x00, 0x00, 0xad, 0x04, 0x4e,
    0x43, 0x00, 0x00, 0x00, 0x20, 0x63, 0x48, 0x52, 0x4d, 0x00, 0x00, 0x7a, 0x26, 0x00, 0x00, 0x80,
    0x84, 0x00, 0x00, 0xfa, 0x00, 0x00, 0x00, 0x80, 0xe8, 0x00, 0x00, 0x75, 0x30, 0x00, 0x00, 0xea,
    0x60, 0x00, 0x00, 0x3a, 0x98, 0x00, 0x00, 0x17, 0x70, 0x9c, 0xba, 0x51, 0x3c, 0x00, 0x00, 0x00,
    0x06, 0x62, 0x4b, 0x47, 0x44, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0xa0, 0xbd, 0xa7, 0x93, 0x00,
    0x00, 0x00, 0x07, 0x74, 0x49, 0x4d, 0x45, 0x07, 0xea, 0x0c, 0x17, 0x13, 0x13, 0x3a, 0xca, 0xb6,
    0x95, 0x6a, 0x00, 0x00, 0x00, 0x1b, 0x49, 0x44, 0x41, 0x54, 0x08, 0xd7, 0x63, 0xfc, 0xcf, 0xc0,
    0xf0, 0x9f, 0x01, 0x0a, 0x18, 0x19, 0xfe, 0x37, 0xc0, 0xd8, 0x4c, 0x0c, 0x38, 0x00, 0xe9, 0x12,
    0x00, 0x43, 0x42, 0x03, 0x86, 0xb7, 0xa6, 0x27, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
    0x44, 0xae, 0x42, 0x60, 0x82,
};
static const BYTE b_png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x07, 0x08, 0x03, 0x00, 0x00, 0x01, 0x9a, 0x42, 0xa7,
    0xc4, 0x00, 0x00, 0x00, 0x20, 0x63, 0x48, 0x52, 0x4d, 0x00, 0x00, 0x7a, 0x26, 0x00, 0x00, 0x80,
    0x84, 0x00, 0x00, 0xfa, 0x00, 0x00, 0x00, 0x80, 0xe8, 0x00, 0x00, 0x75, 0x30, 0x00, 0x00, 0xea,
    0x60, 0x00, 0x00, 0x3a, 0x98, 0x00, 0x00, 0x17, 0x70, 0x9c, 0xba, 0x51, 0x3c, 0x00, 0x00, 0x00,
    0x06, 0x50, 0x4c, 0x54, 0x45, 0xff, 0xff, 0xff, 0x00, 0xff, 0x00, 0xc6, 0xe6, 0x2e, 0x0c, 0x00,
    0x00, 0x00, 0x01, 0x62, 0x4b, 0x47, 0x44, 0x00, 0x88, 0x05, 0x1d, 0x48, 0x00, 0x00, 0x00, 0x07,
    0x74, 0x49, 0x4d, 0x45, 0x07, 0xea, 0x0c, 0x17, 0x13, 0x13, 0x3b, 0xbd, 0xb1, 0xa5, 0xfc, 0x00,
    0x00, 0x00, 0x1c, 0x49, 0x44, 0x41, 0x54, 0x08, 0xd7, 0x63, 0x60, 0x00, 0x03, 0x46, 0x46, 0x08,
    0x05, 0x66, 0x22, 0x48, 0x06, 0x18, 0x0b, 0x41, 0x20, 0x03, 0x46, 0x30, 0x40, 0xb0, 0x00, 0x04,
    0x14, 0x00, 0x1f, 0xde, 0xb6, 0x25, 0x93, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
    0x42, 0x60, 0x82,
};
static const BYTE c_bmp[] = {
    0x42, 0x4d, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x00, 0x28, 0x00,
    0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x18, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x56, 0x34, 0x12, 0x56, 0x34, 0x12, 0x56, 0x34, 0x12, 0x56,
    0x34, 0x12, 0x00, 0x88, 0xff, 0x00, 0x56, 0x34, 0x12, 0x56, 0x34, 0x12, 0x56, 0x34, 0x12, 0x56,
    0x34, 0x12, 0x56, 0x34, 0x12, 0x00, 0x56, 0x34, 0x12, 0x56, 0x34, 0x12, 0x56, 0x34, 0x12, 0x56,
    0x34, 0x12, 0x56, 0x34, 0x12, 0x00,
};

static void *load_bytes(const BYTE *d, DWORD n, const WCHAR *name)
{
    HANDLE f = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD put = 0;
    WriteFile(f, d, n, &put, NULL);
    CloseHandle(f);
    void *img = NULL;
    GdipCreateBitmapFromFile(name, &img);
    DeleteFileW(name);
    return img;
}

static DWORD px_of(void *img, int x, int y)
{
    DWORD c = 0;
    GdipBitmapGetPixel(img, x, y, &c);
    return c;
}

static void gdiplus_checks(void)
{
    GdiplusStartupInput in = {1, NULL, FALSE, FALSE};
    ULONG_PTR token = 0;
    check(GdiplusStartup(&token, &in, NULL) == 0 && token, "GDI+: GdiplusStartup");
    void *bmp = NULL, *g = NULL, *red = NULL, *blue = NULL, *pen = NULL;
    GdipCreateBitmapFromScan0(64, 64, 0, 0x26200A /* PixelFormat32bppARGB */, NULL, &bmp);
    GdipGetImageGraphicsContext(bmp, &g);
    GdipGraphicsClear(g, 0xFFFFFFFF);
    GdipCreateSolidFill(0xFFFF0000, &red);
    GdipCreateSolidFill(0x800000FF, &blue);
    GdipFillRectangleI(g, red, 10, 10, 20, 20);
    check(px_of(bmp, 10, 10) == 0xFFFF0000 && px_of(bmp, 29, 29) == 0xFFFF0000 && px_of(bmp, 30, 30) == 0xFFFFFFFF &&
              px_of(bmp, 9, 15) == 0xFFFFFFFF,
          "GDI+: Clear와 FillRectangle을 비트맵에서 다시 읽음");
    GdipFillEllipse(g, blue, 40, 40, 20, 20);
    DWORD mix = px_of(bmp, 50, 50);
    check(px_of(bmp, 41, 41) == 0xFFFFFFFF && (mix >> 24) == 0xFF && (mix & 0xFF) == 0xFF && ((mix >> 16) & 0xFF) > 0x70 &&
              ((mix >> 16) & 0xFF) < 0x90,
          "GDI+: 반투명 타원은 바탕과 섞임");
    GdipCreatePen1(0xFF00FF00, 1.0f, 2 /* UnitPixel */, &pen);
    GdipDrawLineI(g, pen, 0, 5, 63, 5);
    GdipTranslateWorldTransform(g, 2, 0, 0);
    GdipDrawRectangleI(g, pen, 0, 34, 4, 4);
    check(px_of(bmp, 30, 5) == 0xFF00FF00 && px_of(bmp, 30, 6) == 0xFFFFFFFF && px_of(bmp, 2, 36) == 0xFF00FF00 &&
              px_of(bmp, 1, 36) == 0xFFFFFFFF,
          "GDI+: 선과 사각형 테두리, 이동한 세계 변환");
    BitmapData bd;
    int r[4] = {10, 10, 2, 2};
    int ok = GdipBitmapLockBits(bmp, r, 3 /* read | write */, 0x21808 /* PixelFormat24bppRGB */, &bd) == 0;
    BYTE *p = bd.scan0;
    ok = ok && p[0] == 0 && p[1] == 0 && p[2] == 0xFF;
    if (ok) p[3] = 0x11, p[4] = 0x22, p[5] = 0x33;
    ok = ok && GdipBitmapUnlockBits(bmp, &bd) == 0;
    check(ok && px_of(bmp, 11, 10) == 0xFF332211, "GDI+: LockBits로 24비트로 읽고 쓰기");

    void *fam = NULL, *font = NULL, *black = NULL;
    GdipCreateFontFamilyFromName(L"Noto Sans CJK KR", NULL, &fam);
    GdipCreateFont(fam, 14, 0, 2, &font);
    GdipCreateSolidFill(0xFF000000, &black);
    RectF lay = {0, 40, 40, 24};
    GdipGraphicsClear(g, 0xFFFFFFFF);
    GdipDrawString(g, L"글자 A", -1, font, &lay, NULL, black);
    int dark = 0;
    for (int y = 40; y < 64; y++)
        for (int x = 0; x < 40; x++) dark += (px_of(bmp, x, y) & 0xFF) < 0x80;
    check(dark > 10 && px_of(bmp, 60, 20) == 0xFFFFFFFF, "GDI+: DrawString으로 비트맵에 글자");

    void *a = load_bytes(a_png, sizeof a_png, L"gp_a.png"), *b = load_bytes(b_png, sizeof b_png, L"gp_b.png"),
         *c = load_bytes(c_bmp, sizeof c_bmp, L"gp_c.bmp");
    UINT w = 0, h = 0;
    if (a) GdipGetImageWidth(a, &w), GdipGetImageHeight(a, &h);
    check(a && w == 6 && h == 4 && px_of(a, 0, 0) == 0xFFFF0000 && px_of(a, 2, 3) == 0xFFFF0000 &&
              (px_of(a, 5, 3) & 0xFFFFFF) == 0x0000FF && (px_of(a, 5, 3) >> 24) > 0x70 && (px_of(a, 5, 3) >> 24) < 0x90,
          "GDI+: PNG (RGBA, 반투명) 읽기");
    check(b && px_of(b, 0, 0) == 0xFFFFFFFF && px_of(b, 4, 3) == 0xFF00FF00 && px_of(b, 8, 6) == 0xFF00FF00 &&
              px_of(b, 2, 2) == 0xFFFFFFFF,
          "GDI+: PNG (팔레트, 인터레이스) 읽기");
    check(c && px_of(c, 0, 0) == 0xFF123456 && px_of(c, 4, 2) == 0xFFFF8800, "GDI+: BMP 읽기");

    /* on a window's DC */
    HDC dc = GetDC(main_wnd);
    void *wg = NULL;
    GdipCreateFromHDC(dc, &wg);
    GdipFillRectangleI(wg, red, 200, 10, 10, 10);
    if (a) GdipDrawImageI(wg, a, 220, 10);
    GdipDeleteGraphics(wg);
    ReleaseDC(main_wnd, dc);
    COLORREF blended = pixel(main_wnd, 225, 12);
    check(pixel(main_wnd, 205, 15) == RGB(255, 0, 0) && pixel(main_wnd, 220, 10) == RGB(255, 0, 0) &&
              GetBValue(blended) > 0xC0 && GetRValue(blended) > 0x60 && GetRValue(blended) < 0xA0,
          "GDI+: 창의 DC에 채우기와 반투명 그림");
    HBITMAP hb = NULL;
    BITMAP bm;
    memset(&bm, 0, sizeof bm);
    check(GdipCreateHBITMAPFromBitmap(bmp, &hb, 0xFF000000) == 0 && GetObjectW(hb, sizeof bm, &bm) && bm.bmWidth == 64,
          "GDI+: GdipCreateHBITMAPFromBitmap");
    DeleteObject(hb);
    GdipDeleteFont(font);
    GdipDeleteFontFamily(fam);
    GdipDeleteBrush(black);
    GdipDeleteBrush(red);
    GdipDeleteBrush(blue);
    GdipDeletePen(pen);
    GdipDeleteGraphics(g);
    GdipDisposeImage(bmp);
    if (a) GdipDisposeImage(a);
    if (b) GdipDisposeImage(b);
    if (c) GdipDisposeImage(c);
    GdiplusShutdown(token);
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    window_checks();
    timer_checks();
    input_checks();
    memory_dc_checks();
    gdiplus_checks();
    ansi_checks();
    frame_checks();
    control_checks();
    common_control_checks();
    msgbox_checks();
    end_checks();
    put("  guicheck: 검사 ");
    putn(checks);
    put("개 중 실패 ");
    putn(failures);
    put("개\n");
    ExitProcess(failures);
}
