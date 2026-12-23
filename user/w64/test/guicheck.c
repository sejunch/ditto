/*
 * guicheck.exe: a Windows program that tests Ditto's windows and drawing
 * (user32 and gdi32), the way a game or a small tool uses them.
 *
 * Like pecheck.exe it is built with clang for x86_64-pc-windows-msvc and
 * lld-link, with no C library: it registers a window class, makes a
 * window with a button in it, sends itself keys and mouse clicks with
 * SendInput, waits for timers, paints, and reads the pixels back to see
 * that what it drew is there.  It prints a line per check ("통과" or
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

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    window_checks();
    timer_checks();
    input_checks();
    memory_dc_checks();
    ansi_checks();
    frame_checks();
    msgbox_checks();
    end_checks();
    put("  guicheck: 검사 ");
    putn(checks);
    put("개 중 실패 ");
    putn(failures);
    put("개\n");
    ExitProcess(failures);
}
