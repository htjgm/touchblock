/* TouchBlock (C port) - swallow touch input (not mouse, not pen) inside a user-chosen screen rectangle.
 *
 * A nearly invisible (alpha 1/255) topmost, non-activating window covers the rectangle.
 *   OPAQUE (default)  touch hits the overlay and is swallowed as WM_POINTER* (never forwarded to
 *                     DefWindowProc, so no mouse input is synthesized from it).
 *   CLICK-THROUGH     entered when the overlay receives real mouse movement / a mouse button
 *                     (cursor position changed); WS_EX_TRANSPARENT lets the mouse through. A 400 ms
 *                     timer, alive only in this state, returns to OPAQUE when the mouse is idle or
 *                     has left the area.
 * Known limit: a touch within ~0.4 s of mouse activity inside the area is not blocked.
 *
 * Idle: blocked in GetMessage. No polling, no input hooks.
 * Build: run build.cmd (needs the MSVC C++ Build Tools). No C runtime is linked; entry point is start().
 */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>

#define WM_TRAY (WM_APP + 1)
#define KEY_PATH L"Software\\TouchBlock"
#define RUN_PATH L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

static HINSTANCE hInst;
static HWND hMain, hBlock, hPick;
static HWINEVENTHOOK hHook;
static HICON hIconOn, hIconOff;
static UINT taskbarCreated;
static BOOL enabled, haveArea, dragging, trans;
static RECT area;                 /* physical pixels, virtual desktop coordinates (derived, see Recompute) */
/* The area is stored anchored to the physical panel: fractions (0..10000) of one monitor in its
   NATIVE (unrotated) orientation, so it stays over the same spot of the glass when the screen
   rotates or the resolution changes. */
static wchar_t monName[CCHDEVICENAME];
static int nu0, nv0, nu1, nv1;
#ifdef TBTEST
static int testOrient = -1;       /* test builds: force an orientation without rotating the display */
#endif
static POINT dragA, dragB, lastPos;
static int vx, vy;

/* ---------- settings ---------- */
static DWORD RegGetDw(HKEY k, const wchar_t *n, DWORD def)
{
    DWORD v, sz = sizeof v, t;
    return RegQueryValueExW(k, n, NULL, &t, (BYTE *)&v, &sz) == ERROR_SUCCESS && t == REG_DWORD ? v : def;
}
static void RegSetDw(HKEY k, const wchar_t *n, DWORD v) { RegSetValueExW(k, n, 0, REG_DWORD, (BYTE *)&v, sizeof v); }

/* ---------- panel-anchored geometry ---------- */
static int Orient(const wchar_t *dev)   /* 0, 1, 2, 3 = DMDO_DEFAULT, _90, _180, _270 */
{
    static DEVMODEW dm;
#ifdef TBTEST
    if (testOrient >= 0) return testOrient;
#endif
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &dm) && (dm.dmFields & DM_DISPLAYORIENTATION))
        return (int)dm.dmDisplayOrientation;
    return 0;
}
/* current-orientation fraction  <->  native-panel fraction (DMDO_n = display rotated n*90 deg clockwise) */
static void ToNative(int o, int x, int y, int *u, int *v)
{
    switch (o) { case 1: *u = y; *v = 10000 - x; break; case 2: *u = 10000 - x; *v = 10000 - y; break;
                 case 3: *u = 10000 - y; *v = x; break; default: *u = x; *v = y; }
}
static void FromNative(int o, int u, int v, int *x, int *y)
{
    switch (o) { case 1: *x = 10000 - v; *y = u; break; case 2: *x = 10000 - u; *y = 10000 - v; break;
                 case 3: *x = v; *y = 10000 - u; break; default: *x = u; *y = v; }
}
static HMONITOR hFoundMon; static RECT foundRect; static const wchar_t *wantName;
static BOOL CALLBACK MonEnum(HMONITOR hm, HDC dc, LPRECT r, LPARAM l)
{
    MONITORINFOEXW mi; mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(hm, (MONITORINFO *)&mi) && lstrcmpW(mi.szDevice, wantName) == 0) { hFoundMon = hm; foundRect = mi.rcMonitor; return FALSE; }
    return TRUE;
}
static BOOL MonitorByName(const wchar_t *name, RECT *r)   /* falls back to the primary monitor */
{
    hFoundMon = NULL; wantName = name;
    if (name[0]) EnumDisplayMonitors(NULL, NULL, MonEnum, 0);
    if (!hFoundMon) {
        MONITORINFOEXW mi; POINT z = { 0, 0 }; mi.cbSize = sizeof mi;
        HMONITOR pm = MonitorFromPoint(z, MONITOR_DEFAULTTOPRIMARY);
        if (!GetMonitorInfoW(pm, (MONITORINFO *)&mi)) return FALSE;
        lstrcpyW(monName, mi.szDevice); foundRect = mi.rcMonitor;
    }
    *r = foundRect; return TRUE;
}
static int Clamp(int v) { return v < 0 ? 0 : v > 10000 ? 10000 : v; }
/* pixel rect (screen coords) -> native fractions of the monitor it sits on. Also records monName. */
static void CaptureArea(void)
{
    MONITORINFOEXW mi; HMONITOR hm = MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST);
    int W, H, o, a0, b0, a1, b1;
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(hm, (MONITORINFO *)&mi)) return;
    lstrcpyW(monName, mi.szDevice);
    W = mi.rcMonitor.right - mi.rcMonitor.left; H = mi.rcMonitor.bottom - mi.rcMonitor.top;
    o = Orient(monName);
    a0 = Clamp((int)((area.left - mi.rcMonitor.left) * 10000LL / W));  b0 = Clamp((int)((area.top - mi.rcMonitor.top) * 10000LL / H));
    a1 = Clamp((int)((area.right - mi.rcMonitor.left) * 10000LL / W)); b1 = Clamp((int)((area.bottom - mi.rcMonitor.top) * 10000LL / H));
    { int u0, v0, u1, v1;
      ToNative(o, a0, b0, &u0, &v0); ToNative(o, a1, b1, &u1, &v1);
      nu0 = min(u0, u1); nu1 = max(u0, u1); nv0 = min(v0, v1); nv1 = max(v0, v1); }
}
/* native fractions + current monitor geometry/orientation -> pixel area; moves the overlay if present */
static void Recompute(void)
{
    RECT mr; int W, H, o, x0, y0, x1, y1;
    if (!haveArea || !MonitorByName(monName, &mr)) return;
    W = mr.right - mr.left; H = mr.bottom - mr.top; o = Orient(monName);
    FromNative(o, nu0, nv0, &x0, &y0); FromNative(o, nu1, nv1, &x1, &y1);
    area.left = mr.left + (int)(min(x0, x1) * (long long)W / 10000); area.right = mr.left + (int)(max(x0, x1) * (long long)W / 10000);
    area.top = mr.top + (int)(min(y0, y1) * (long long)H / 10000);   area.bottom = mr.top + (int)(max(y0, y1) * (long long)H / 10000);
    if (area.right <= area.left) area.right = area.left + 1;
    if (area.bottom <= area.top) area.bottom = area.top + 1;
    if (hBlock) SetWindowPos(hBlock, HWND_TOPMOST, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOACTIVATE);
}

static void LoadSettings(void)
{
    HKEY k; DWORD sz = sizeof monName, t;
    enabled = TRUE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, KEY_PATH, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    enabled = RegGetDw(k, L"Enabled", 1) != 0;
    if (RegGetDw(k, L"Version", 0) >= 2 && RegQueryValueExW(k, L"Monitor", NULL, &t, (BYTE *)monName, &sz) == ERROR_SUCCESS) {
        nu0 = (int)RegGetDw(k, L"U0", 0); nv0 = (int)RegGetDw(k, L"V0", 0);
        nu1 = (int)RegGetDw(k, L"U1", 0); nv1 = (int)RegGetDw(k, L"V1", 0);
        haveArea = nu1 > nu0 && nv1 > nv0;
        Recompute();
    } else {   /* v1 settings: pixel rectangle only; convert to panel-anchored */
        area.left = (int)RegGetDw(k, L"Left", 0);   area.top = (int)RegGetDw(k, L"Top", 0);
        area.right = (int)RegGetDw(k, L"Right", 0); area.bottom = (int)RegGetDw(k, L"Bottom", 0);
        haveArea = area.right > area.left && area.bottom > area.top;
        if (haveArea) CaptureArea();
    }
    RegCloseKey(k);
}
static void SaveSettings(void)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, KEY_PATH, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    RegSetDw(k, L"Enabled", enabled); RegSetDw(k, L"Version", 2);
    RegSetValueExW(k, L"Monitor", 0, REG_SZ, (BYTE *)monName, (lstrlenW(monName) + 1) * sizeof(wchar_t));
    RegSetDw(k, L"U0", nu0); RegSetDw(k, L"V0", nv0); RegSetDw(k, L"U1", nu1); RegSetDw(k, L"V1", nv1);
    RegSetDw(k, L"Left", area.left);   RegSetDw(k, L"Top", area.top);   /* informational / v1 compatibility */
    RegSetDw(k, L"Right", area.right); RegSetDw(k, L"Bottom", area.bottom);
    RegCloseKey(k);
}
static BOOL RunAtStartup(void)
{
    HKEY k; BOOL r = FALSE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_PATH, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        r = RegQueryValueExW(k, L"TouchBlock", NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
        RegCloseKey(k);
    }
    return r;
}
static void SetRunAtStartup(BOOL on)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_PATH, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t buf[MAX_PATH + 2];
        DWORD n = GetModuleFileNameW(NULL, buf + 1, MAX_PATH);
        buf[0] = L'"'; buf[n + 1] = L'"'; buf[n + 2] = 0;
        RegSetValueExW(k, L"TouchBlock", 0, REG_SZ, (BYTE *)buf, (n + 3) * sizeof(wchar_t));
    } else RegDeleteValueW(k, L"TouchBlock");
    RegCloseKey(k);
}

/* ---------- tray ---------- */
static HICON MakeIcon(BOOL on)
{
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    HBITMAP color = CreateCompatibleBitmap(sdc, 32, 32), mask = CreateBitmap(32, 32, 1, 1, NULL);
    HGDIOBJ old = SelectObject(dc, color);
    HBRUSH edge = CreateSolidBrush(0xFFFFFF);
    HBRUSH fill = CreateSolidBrush(on ? 0x3030E0 : 0x909090);
    HBRUSH inner = CreateSolidBrush(on ? 0x3030E0 : 0xF0F0F0);
    RECT a = { 2, 4, 30, 28 };
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON ico;
    FillRect(dc, &a, edge);
    a.left = 4; a.top = 6; a.right = 28; a.bottom = 26; FillRect(dc, &a, fill);
    if (!on) { a.left = 7; a.top = 9; a.right = 25; a.bottom = 23; FillRect(dc, &a, inner); }
    SelectObject(dc, old);
    ico = CreateIconIndirect(&ii);
    DeleteObject(edge); DeleteObject(fill); DeleteObject(inner);
    DeleteObject(color); DeleteObject(mask); DeleteDC(dc); ReleaseDC(NULL, sdc);
    return ico;
}
static void Tray(DWORD msg)
{
    static NOTIFYICONDATAW d;   /* static: zeroed, fields below are rewritten each call */
    BOOL active = enabled && haveArea;
    d.cbSize = sizeof d; d.hWnd = hMain; d.uID = 1;
    d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; d.uCallbackMessage = WM_TRAY;
    d.hIcon = active ? hIconOn : hIconOff;
    lstrcpyW(d.szTip, active ? L"TouchBlock: ON (touch ignored in area)" : L"TouchBlock: OFF");
    Shell_NotifyIconW(msg, &d);
}
static void Trim(void) { SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); }

/* ---------- blocking overlay ---------- */
static void CALLBACK OnForeground(HWINEVENTHOOK h, DWORD e, HWND w, LONG o, LONG c, DWORD t, DWORD tm)
{
    if (hBlock && w != hBlock) {
        SetWindowPos(hBlock, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetTimer(hBlock, 2, 150, NULL);   /* the other window's own raise can land just after its event: re-assert once more */
    }
}
static void ApplyBlock(void)
{
    if (hBlock) { DestroyWindow(hBlock); hBlock = NULL; trans = FALSE; }
    if (hHook) { UnhookWinEvent(hHook); hHook = NULL; }
    if (enabled && haveArea) {
        hBlock = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"TBBlock", L"TouchBlock overlay", WS_POPUP, area.left, area.top,
            area.right - area.left, area.bottom - area.top, NULL, NULL, hInst, NULL);
        SetLayeredWindowAttributes(hBlock, 0, 1, LWA_ALPHA);   /* invisible but still hit-testable */
        ShowWindow(hBlock, SW_SHOWNOACTIVATE);
        /* foreground change, menus, mouse capture start/end: events that accompany another
           topmost window being clicked and raised above us (still event-driven, no polling) */
        hHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_CAPTUREEND, NULL, OnForeground, 0, 0, WINEVENT_OUTOFCONTEXT);
    }
    Tray(NIM_MODIFY);
    Trim();
}
static void GoTransparent(HWND h)
{
    if (trans) return;
    trans = TRUE;
    SetWindowLongPtrW(h, GWL_EXSTYLE, GetWindowLongPtrW(h, GWL_EXSTYLE) | WS_EX_TRANSPARENT);
    GetCursorPos(&lastPos);
    SetTimer(h, 1, 400, NULL);
}
static void GoOpaque(HWND h)
{
    if (!trans) return;
    trans = FALSE;
    KillTimer(h, 1);
    SetWindowLongPtrW(h, GWL_EXSTYLE, GetWindowLongPtrW(h, GWL_EXSTYLE) & ~(LONG_PTR)WS_EX_TRANSPARENT);
}
static void Resend(DWORD flag)
{
    static INPUT i;
    i.type = INPUT_MOUSE; i.mi.dwFlags = flag;
    SendInput(1, &i, sizeof i);
}
static LRESULT CALLBACK BlockProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCHITTEST: return HTCLIENT;      /* the device is not known yet at hit-test time */
    case WM_MOUSEMOVE: {
        /* Windows also posts a same-position WM_MOUSEMOVE to a window that just appeared under a
           parked cursor; only a position change is real mouse movement. */
        POINT cp; GetCursorPos(&cp);
        if (trans || cp.x != lastPos.x || cp.y != lastPos.y) GoTransparent(h);
        return 0;
    }
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: GoTransparent(h); Resend(MOUSEEVENTF_LEFTDOWN); return 0;     /* click on a parked, idle */
    case WM_RBUTTONDOWN: GoTransparent(h); Resend(MOUSEEVENTF_RIGHTDOWN); return 0;    /* cursor: pass it underneath */
    case WM_MBUTTONDOWN: GoTransparent(h); Resend(MOUSEEVENTF_MIDDLEDOWN); return 0;
    case WM_TIMER: {
        POINT p; BOOL inside;
        if (w == 2) { KillTimer(h, 2); SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); return 0; }
        GetCursorPos(&p);
        inside = p.x >= area.left && p.x < area.right && p.y >= area.top && p.y < area.bottom;
        if (!inside || (p.x == lastPos.x && p.y == lastPos.y)) GoOpaque(h);
        lastPos = p;
        return 0;
    }
    case WM_TOUCH: case WM_GESTURE: return 0;
#ifdef TBTEST   /* test build only: count swallowed touches in the window title */
    case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP: {
        static int d, u, x; wchar_t t[48];
        if (m == WM_POINTERDOWN) d++; else if (m == WM_POINTERUP) u++; else x++;
        wsprintfW(t, L"down %d update %d up %d", d, x, u); SetWindowTextW(h, t); return 0; }
#endif
    }
    if (m >= WM_POINTERUPDATE && m <= WM_POINTERCAPTURECHANGED) return 0;   /* never synthesize mouse input */
    return DefWindowProcW(h, m, w, l);
}

/* ---------- area picker ---------- */
static void BeginPick(void)
{
    if (hPick) return;
    if (hBlock) ShowWindow(hBlock, SW_HIDE);
    vx = GetSystemMetrics(SM_XVIRTUALSCREEN); vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    dragging = FALSE;
    hPick = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW, L"TBPick", L"TouchBlock setup", WS_POPUP,
        vx, vy, GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), NULL, NULL, hInst, NULL);
    SetLayeredWindowAttributes(hPick, 0, 150, LWA_ALPHA);
    ShowWindow(hPick, SW_SHOW);
    SetForegroundWindow(hPick);
}
static RECT DragRect(void)
{
    RECT r;
    r.left = min(dragA.x, dragB.x); r.right = max(dragA.x, dragB.x);
    r.top = min(dragA.y, dragB.y);  r.bottom = max(dragA.y, dragB.y);
    return r;
}
static void EndPick(BOOL accept)
{
    if (dragging) { dragging = FALSE; ReleaseCapture(); }
    if (accept) {
        RECT r = DragRect();
        if (r.right - r.left >= 20 && r.bottom - r.top >= 20) {
            area.left = r.left + vx; area.right = r.right + vx; area.top = r.top + vy; area.bottom = r.bottom + vy;
            haveArea = TRUE; enabled = TRUE; CaptureArea(); SaveSettings();
        }
    }
    DestroyWindow(hPick); hPick = NULL;
    ApplyBlock();
}
static void PaintPick(HWND h)
{
    PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
    RECT rc, t; GetClientRect(h, &rc);
    {
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        HBRUSH bg = CreateSolidBrush(0x302018), fg = CreateSolidBrush(0x4040E0);
        FillRect(mem, &rc, bg);
        if (haveArea) {   /* the area that is being blocked right now: blue with a white outline and label */
            RECT c = area, lab; HBRUSH cur = CreateSolidBrush(0xC07030), edge = CreateSolidBrush(0xFFFFFF);
            OffsetRect(&c, -vx, -vy);
            FillRect(mem, &c, cur); FrameRect(mem, &c, edge);
            lab = c; lab.top += 6;
            SetBkMode(mem, TRANSPARENT); SetTextColor(mem, 0xFFFFFF);
            DrawTextW(mem, L"Current area", -1, &lab, DT_CENTER | DT_SINGLELINE);
            DeleteObject(cur); DeleteObject(edge);
        }
        if (dragging) { RECT d = DragRect(); FillRect(mem, &d, fg); }
        t.left = -vx; t.top = -vy + 80; t.right = -vx + GetSystemMetrics(SM_CXSCREEN); t.bottom = t.top + 200;
        SetBkMode(mem, TRANSPARENT); SetTextColor(mem, 0xFFFFFF);
        DrawTextW(mem, L"Drag with the mouse to choose the area where touch will be ignored.\r\nRelease to confirm  -  Esc or right-click to cancel.\r\nBlue = current area, red = new selection.",
            -1, &t, DT_CENTER | DT_WORDBREAK);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bmp); DeleteObject(bg); DeleteObject(fg); DeleteDC(mem);
    }
    EndPaint(h, &ps);
}
static LRESULT CALLBACK PickProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN:
        dragA.x = dragB.x = (short)LOWORD(l); dragA.y = dragB.y = (short)HIWORD(l);
        dragging = TRUE; SetCapture(h); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_MOUSEMOVE:
        if (dragging) { dragB.x = (short)LOWORD(l); dragB.y = (short)HIWORD(l); InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_LBUTTONUP:
        if (dragging) { dragB.x = (short)LOWORD(l); dragB.y = (short)HIWORD(l); EndPick(TRUE); }
        return 0;
    case WM_RBUTTONUP: EndPick(FALSE); return 0;
    case WM_KEYDOWN: if (w == VK_ESCAPE) EndPick(FALSE); return 0;
    case WM_PAINT: PaintPick(h); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* ---------- main window / menu ---------- */
static void Toggle(void)
{
    if (!haveArea) { BeginPick(); return; }
    enabled = !enabled; SaveSettings(); ApplyBlock();
}
static void ShowMenu(void)
{
    HMENU menu = CreatePopupMenu(); POINT p;
    AppendMenuW(menu, MF_STRING | (enabled && haveArea ? MF_CHECKED : 0), 1, L"Block touch in area");
    AppendMenuW(menu, MF_STRING, 2, L"Set area...");
    AppendMenuW(menu, MF_STRING | (RunAtStartup() ? MF_CHECKED : 0), 3, L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 4, L"Exit");
    GetCursorPos(&p);
    SetForegroundWindow(hMain);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, hMain, NULL);
    PostMessageW(hMain, WM_NULL, 0, 0);
    DestroyMenu(menu);
}
static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == taskbarCreated && m) { Tray(NIM_ADD); return 0; }
    switch (m) {
    case WM_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP) Toggle();
        else if (LOWORD(l) == WM_RBUTTONUP) ShowMenu();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case 1: Toggle(); break;
        case 2: BeginPick(); break;
        case 3: SetRunAtStartup(!RunAtStartup()); break;
        case 4: if (hBlock) DestroyWindow(hBlock); PostQuitMessage(0); break;
        }
        return 0;
    case WM_DISPLAYCHANGE:   /* rotation, resolution, monitor plugged/unplugged */
        Recompute();
        return 0;
#ifdef TBTEST
    case WM_APP + 9: testOrient = (int)w; Recompute(); return 0;
#endif
    }
    return DefWindowProcW(h, m, w, l);
}

static void Reg(const wchar_t *name, WNDPROC p, HCURSOR cur, HBRUSH br)
{
    static WNDCLASSEXW c;   /* static: zero-initialised without needing memset */
    c.cbSize = sizeof c; c.lpfnWndProc = p; c.hInstance = hInst; c.hCursor = cur; c.hbrBackground = br; c.lpszClassName = name;
    RegisterClassExW(&c);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show)
{
    MSG msg;
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\TouchBlock.Singleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   /* coordinates are real pixels */
    hInst = inst;
    Reg(L"TBMain", MainProc, NULL, NULL);
    Reg(L"TBBlock", BlockProc, NULL, (HBRUSH)GetStockObject(BLACK_BRUSH));
    Reg(L"TBPick", PickProc, LoadCursorW(NULL, IDC_CROSS), NULL);
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    hIconOn = MakeIcon(TRUE); hIconOff = MakeIcon(FALSE);
    hMain = CreateWindowExW(WS_EX_TOOLWINDOW, L"TBMain", L"TouchBlock", WS_POPUP, 0, 0, 0, 0, NULL, NULL, hInst, NULL);
    LoadSettings();
    Tray(NIM_ADD);
    if (!haveArea) BeginPick(); else ApplyBlock();
    Trim();
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    Tray(NIM_DELETE);
    CloseHandle(mtx);
    return 0;
}

void start(void) { ExitProcess((UINT)wWinMain(GetModuleHandleW(NULL), NULL, NULL, 0)); }   /* no CRT */
