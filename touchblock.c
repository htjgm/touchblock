/* TouchBlock - ignore touch input (not mouse, not pen) inside a user-chosen screen rectangle.
 *
 * Driver block: when the TouchBlock touch driver (driver\) is installed and running, this program only edits its
 * settings in HKLM\SOFTWARE\TouchBlock\Driver (no administrator rights needed) and watches its counters through a
 * registry notification. The touch is erased before Windows sees it.
 *
 * Software block, without the driver: a nearly invisible (alpha 1/255) topmost, non-activating window covers the rectangle.
 *   OPAQUE (default)  touch hits the overlay and is swallowed as WM_POINTER* (never forwarded to
 *                     DefWindowProc, so no mouse input is synthesized from it).
 *   CLICK-THROUGH     entered when the overlay receives real mouse movement / a mouse button
 *                     (cursor position changed); WS_EX_TRANSPARENT lets the mouse through. A 400 ms
 *                     timer, alive only in this state, returns to OPAQUE when the mouse is idle or
 *                     has left the area.
 * Known limit: a touch within ~0.4 s of mouse activity inside the area is not blocked.
 *
 * More than 30 blocked touch signals within 3 seconds turn the tray icon red until 5 seconds after it calms down.
 *
 * Idle: blocked in MsgWaitForMultipleObjects. No polling, no input hooks.
 * Build: cl /O1 /GS- /MT /DUNICODE /D_UNICODE touchblock.c /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib shell32.lib advapi32.lib cfgmgr32.lib ole32.lib
 */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#define WM_TRAY (WM_APP + 1)
#ifndef TBTEST
#define APP_NAME L"TouchBlock"
#define KEY_PATH L"Software\\TouchBlock"
#define RUN_PATH L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define DRV_ROOT HKEY_LOCAL_MACHINE
#define DRV_PARENT L"SOFTWARE\\TouchBlock"
#else   /* test builds never touch the real settings, startup entry or driver */
#define APP_NAME L"TouchBlockTest"
#define KEY_PATH L"Software\\TouchBlockTest"
#define RUN_PATH L"Software\\TouchBlockTest\\Run"
#define DRV_ROOT HKEY_CURRENT_USER
#define DRV_PARENT L"Software\\TouchBlockTest\\Machine"
#endif
#define DRV_PATH DRV_PARENT L"\\Driver"
#define CONTROLLER L"HID\\VEN_8086&DEV_A0D0&SUBSYS_00551414&REV_20&"
#define DRV_DEVICE CONTROLLER L"Col04\\"
/* The Surface packages the driver was made and tested with: the one that reads the touch data and the panel firmware that
   produces it. The menu shows them next to what is installed now; update these after testing with newer ones. */
#ifndef DESIGNED_DRIVER
#define DESIGNED_DRIVER L"15.30.139.0"
#define DESIGNED_FIRMWARE L"1.949.137.0"
#endif
#define PANEL_X 27388      /* the driver's units, and the touch sensor's cells (same numbers as heatfilter.h) */
#define PANEL_Y 18258
#define CELLS_X 68
#define CELLS_Y 46
static HINSTANCE hInst;
static HWND hMain, hBlock, hPick;
static HWINEVENTHOOK hHook;
static HICON hIconOn, hIconOff, hIconWarn;
static UINT taskbarCreated;
static BOOL enabled, haveArea, dragging, trans, warning;
static BOOL preferDriver;         /* the user's choice; the overlay steps in while the driver is missing or not running */
static BOOL viaDriver;            /* the driver is doing the blocking right now */
static enum { DRV_NONE, DRV_WORKING, DRV_STOPPED } drv;
static ULONG drvProblem;
static DWORD drvZone[4], drvRemoved, drvHeld;
static BOOL effOn, effKnown, effFailed;     /* Efficiency mode: on, offered by the installed driver, switched itself off after a crash */
static BOOL drvSeen;
static HKEY hWatch;
static HANDLE hChanged, hSetup;   /* driver settings or counters changed; a running driver install/uninstall */
static BOOL setupInstalls;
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
static UINT32 dragId;            /* the finger or pen that draws the new area, 0 = mouse */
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
    enabled = preferDriver = TRUE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, KEY_PATH, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    enabled = RegGetDw(k, L"Enabled", 1) != 0;
    preferDriver = RegGetDw(k, L"UseDriver", 1) != 0;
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
    RegSetDw(k, L"Enabled", enabled); RegSetDw(k, L"Version", 2); RegSetDw(k, L"UseDriver", preferDriver);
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
        r = RegQueryValueExW(k, APP_NAME, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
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
        RegSetValueExW(k, APP_NAME, 0, REG_SZ, (BYTE *)buf, (n + 3) * sizeof(wchar_t));
    } else RegDeleteValueW(k, APP_NAME);
    RegCloseKey(k);
}

/* ---------- tray ---------- */
static HICON MakeIcon(BOOL on, COLORREF c)
{
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    HBITMAP color = CreateCompatibleBitmap(sdc, 32, 32), mask = CreateBitmap(32, 32, 1, 1, NULL);
    HGDIOBJ old = SelectObject(dc, color);
    HBRUSH edge = CreateSolidBrush(0xFFFFFF);
    HBRUSH fill = CreateSolidBrush(c);
    HBRUSH inner = CreateSolidBrush(0xF0F0F0);
    RECT a = { 2, 4, 30, 28 };
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON ico;
    PatBlt(dc, 0, 0, 32, 32, BLACKNESS);
    SelectObject(dc, mask); PatBlt(dc, 0, 0, 32, 32, WHITENESS); PatBlt(dc, 2, 4, 28, 24, BLACKNESS);   /* transparent around it */
    SelectObject(dc, color);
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
    d.hIcon = !active ? hIconOff : warning ? hIconWarn : hIconOn;
    lstrcpyW(d.szTip, !active ? L"TouchBlock: OFF" : warning ? L"TouchBlock: many touches being blocked (ghost touch?)"
                      : viaDriver ? L"TouchBlock: ON (driver block)" : L"TouchBlock: ON (software block)");
    Shell_NotifyIconW(msg, &d);
#ifdef TBTEST
    SetWindowTextW(hMain, d.szTip);
#endif
}
static void Say(const wchar_t *text)
{
    static NOTIFYICONDATAW d;
    d.cbSize = sizeof d; d.hWnd = hMain; d.uID = 1; d.uFlags = NIF_INFO; d.dwInfoFlags = NIIF_INFO;
    lstrcpyW(d.szInfoTitle, L"TouchBlock"); lstrcpynW(d.szInfo, text, ARRAYSIZE(d.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &d);
#ifdef TBTEST
    RegSetKeyValueW(HKEY_CURRENT_USER, KEY_PATH, L"Said", REG_SZ, d.szInfo, (lstrlenW(d.szInfo) + 1) * sizeof(wchar_t));
#endif
}
/* n more touch signals were blocked: red icon when it is more than 30 within 3 seconds (30 slots of 100 ms) */
static void Blocked(DWORD n)
{
    static DWORD slot[30], count[30];
    DWORD now = GetTickCount() / 100, i = now % 30, sum = 0;
    if (slot[i] != now) { slot[i] = now; count[i] = 0; }
    count[i] += n;
    for (i = 0; i < 30; i++) if (now - slot[i] < 30) sum += count[i];
    if (sum <= 30) return;
    SetTimer(hMain, 3, 5000, NULL);
    if (!warning) { warning = TRUE; Tray(NIM_MODIFY); }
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
    if (enabled && haveArea && !viaDriver) {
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
/* ---------- driver ---------- */
static void DetectDriver(void)   /* about 25 ms, so only when something may have changed */
{
    HKEY k;
    drv = DRV_NONE; drvProblem = 0;
    if (RegOpenKeyExW(DRV_ROOT, DRV_PATH, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return;
    drv = DRV_STOPPED;
#ifdef TBTEST
    if (RegGetDw(k, L"TestRunning", 0)) drv = DRV_WORKING; else drvProblem = RegGetDw(k, L"TestProblem", 0);
#else
    {
        const ULONG flags = CM_GETIDLIST_FILTER_SERVICE | CM_GETIDLIST_FILTER_PRESENT;   /* devices run by a user-mode driver */
        const int len = ARRAYSIZE(DRV_DEVICE) - 1;
        ULONG n = 0, st = 0; wchar_t *ids, *p; DEVINST dev;
        if (CM_Get_Device_ID_List_SizeW(&n, L"WUDFRd", flags) == CR_SUCCESS && n && (ids = (wchar_t *)LocalAlloc(LPTR, (n + 2) * sizeof(wchar_t))) != NULL) {
            if (CM_Get_Device_ID_ListW(L"WUDFRd", ids, n, flags) == CR_SUCCESS)
                for (p = ids; *p; p += lstrlenW(p) + 1)
                    if (lstrlenW(p) > len && CompareStringOrdinal(p, len, DRV_DEVICE, len, TRUE) == CSTR_EQUAL
                        && CM_Locate_DevNodeW(&dev, p, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS
                        && CM_Get_DevNode_Status(&st, &drvProblem, dev, 0) == CR_SUCCESS && (st & DN_STARTED)) { drv = DRV_WORKING; break; }
            LocalFree(ids);
        }
    }
#endif
    RegCloseKey(k);
}
/* Version of the Surface extension package on one part of the touch controller. The property is a list of
   "oem56.inf:<hardware id>,SurfaceTouch...,<date>,<version>". */
static void SurfaceVersion(const wchar_t *device, wchar_t *out)
{
    static wchar_t ids[1024], list[2048];
    const ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    DEVINST dev; DEVPROPTYPE type; ULONG cb = sizeof list - 2 * sizeof(wchar_t); wchar_t *p, *q, *comma;
    lstrcpyW(out, L"not found");
    if (CM_Get_Device_ID_ListW(device, ids, ARRAYSIZE(ids), flags) != CR_SUCCESS || !ids[0]
        || CM_Locate_DevNodeW(&dev, ids, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS
        || CM_Get_DevNode_PropertyW(dev, &DEVPKEY_Device_ExtendedConfigurationIds, &type, (BYTE *)list, &cb, 0) != CR_SUCCESS
        || type != DEVPROP_TYPE_STRING_LIST) return;
    list[cb / sizeof(wchar_t)] = list[cb / sizeof(wchar_t) + 1] = 0;
    for (p = list; *p; p += lstrlenW(p) + 1) {
        BOOL ours = FALSE;
        for (comma = NULL, q = p; *q; q++) if (*q == L',') {
            if (CompareStringOrdinal(q + 1, min(lstrlenW(q + 1), 12), L"SurfaceTouch", 12, TRUE) == CSTR_EQUAL) ours = TRUE;
            comma = q;
        }
        if (ours) { lstrcpynW(out, comma + 1, 32); return; }
    }
}
static BOOL TouchMonitor(wchar_t *name)   /* the screen the touch panel belongs to */
{
    static POINTER_DEVICE_INFO d[16]; UINT32 n = ARRAYSIZE(d), i; MONITORINFOEXW mi;
    mi.cbSize = sizeof mi;
    if (!GetPointerDevices(&n, d)) return FALSE;
    for (i = 0; i < n && i < ARRAYSIZE(d); i++)
        if (d[i].pointerDeviceType == POINTER_DEVICE_TYPE_TOUCH && GetMonitorInfoW(d[i].monitor, (MONITORINFO *)&mi)) { lstrcpyW(name, mi.szDevice); return TRUE; }
    return FALSE;
}
/* The driver blanks whole sensor cells, at most a quarter of them, on the touch screen only. NULL = fine. */
static const wchar_t *DriverRefuses(void)
{
    static wchar_t t[CCHDEVICENAME];
    int c = min(nu1 * CELLS_X / 10000, CELLS_X - 1) - min(nu0 * CELLS_X / 10000, CELLS_X - 1) + 1;
    int r = min(nv1 * CELLS_Y / 10000, CELLS_Y - 1) - min(nv0 * CELLS_Y / 10000, CELLS_Y - 1) + 1;
    if (TouchMonitor(t) && lstrcmpW(t, monName) != 0) return L"The driver can only block on the touch screen itself. Nothing was changed.";
    if (c * r * 4 > CELLS_X * CELLS_Y) return L"The driver blocks at most a quarter of the screen. Choose a smaller area. Nothing was changed.";
    return NULL;
}
static BOOL PushDriver(BOOL on, BOOL withArea)
{
    HKEY k;
    if (RegOpenKeyExW(DRV_ROOT, DRV_PATH, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return FALSE;
    if (withArea) {
        RegSetDw(k, L"X0", drvZone[0] = (DWORD)(nu0 * (long long)PANEL_X / 10000)); RegSetDw(k, L"Y0", drvZone[1] = (DWORD)(nv0 * (long long)PANEL_Y / 10000));
        RegSetDw(k, L"X1", drvZone[2] = (DWORD)(nu1 * (long long)PANEL_X / 10000)); RegSetDw(k, L"Y1", drvZone[3] = (DWORD)(nv1 * (long long)PANEL_Y / 10000));
    }
    RegSetDw(k, L"Enabled", on);
    RegCloseKey(k);
    return TRUE;
}
/* While the driver does the blocking its settings are the truth, whoever changed them. */
static void ReadDriver(void)
{
    HKEY k, s; DWORD z[4], removed = 0; BOOL on, failed = FALSE;
    if (RegOpenKeyExW(DRV_ROOT, DRV_PATH, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    if (RegOpenKeyExW(k, L"Stats", 0, KEY_QUERY_VALUE, &s) == ERROR_SUCCESS) {
        removed = RegGetDw(s, L"Removed", 0);
        drvHeld = RegGetDw(s, L"Held", 0xFFFFFFFF); effKnown = drvHeld != 0xFFFFFFFF;
        failed = RegGetDw(s, L"EffFailed", 0) != 0;
        RegCloseKey(s);
    } else effKnown = FALSE;
    effOn = effKnown && RegGetDw(k, L"Efficiency", 0) == 1;
    on = RegGetDw(k, L"Enabled", 0) != 0;
    z[0] = RegGetDw(k, L"X0", 0); z[1] = RegGetDw(k, L"Y0", 0); z[2] = RegGetDw(k, L"X1", 0); z[3] = RegGetDw(k, L"Y1", 0);
    RegCloseKey(k);
    if (viaDriver && drvSeen && removed > drvRemoved) Blocked(removed - drvRemoved);
    drvRemoved = removed; drvSeen = TRUE;
    if (!viaDriver || hSetup) return;
    if (failed && !effFailed) Say(L"The driver had a problem in Efficiency mode and went back to Normal mode by itself.");
    effFailed = failed;
    if ((z[0] != drvZone[0] || z[1] != drvZone[1] || z[2] != drvZone[2] || z[3] != drvZone[3])
        && z[0] < z[2] && z[1] < z[3] && z[2] <= PANEL_X && z[3] <= PANEL_Y) {
        drvZone[0] = z[0]; drvZone[1] = z[1]; drvZone[2] = z[2]; drvZone[3] = z[3];
        nu0 = (int)((z[0] * 10000 + PANEL_X / 2) / PANEL_X); nu1 = (int)((z[2] * 10000 + PANEL_X / 2) / PANEL_X);
        nv0 = (int)((z[1] * 10000 + PANEL_Y / 2) / PANEL_Y); nv1 = (int)((z[3] * 10000 + PANEL_Y / 2) / PANEL_Y);
        if (!TouchMonitor(monName)) monName[0] = 0;
        haveArea = TRUE; Recompute(); SaveSettings();
    }
    if (on != enabled) { enabled = on; SaveSettings(); Tray(NIM_MODIFY); }
}
static void WatchDriver(void)   /* fires once per change, so it is armed again before each read */
{
    if (!hWatch && RegOpenKeyExW(DRV_ROOT, DRV_PARENT, 0, KEY_READ, &hWatch) != ERROR_SUCCESS) { hWatch = NULL; return; }
    if (RegNotifyChangeKeyValue(hWatch, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, hChanged, TRUE) != ERROR_SUCCESS) { RegCloseKey(hWatch); hWatch = NULL; }
}
static void RefreshDriver(void)
{
    BOOL was = viaDriver;
    if (!hWatch) WatchDriver();
    DetectDriver();
    viaDriver = preferDriver && drv == DRV_WORKING;
    if (viaDriver != was) drvSeen = FALSE;
    ReadDriver();
    if (viaDriver != was) ApplyBlock();
}
static void OnDriverChanged(void)
{
    HKEY k; BOOL there = RegOpenKeyExW(DRV_ROOT, DRV_PATH, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS;
    if (there) RegCloseKey(k);
    WatchDriver();
    if (there && drv == DRV_WORKING) ReadDriver();
    else if (there || drv != DRV_NONE) RefreshDriver();
}
static void SetMode(BOOL driver)
{
    const wchar_t *no;
    if (driver == viaDriver || (driver && drv != DRV_WORKING)) return;
    if (driver && haveArea && (no = DriverRefuses()) != NULL) { Say(no); return; }
    if (!PushDriver(driver && enabled, driver && haveArea)) { Say(L"The driver's settings could not be changed."); return; }
    preferDriver = viaDriver = driver; drvSeen = FALSE;
    SaveSettings(); ApplyBlock();
}
#define TRIAL_TITLE APP_NAME L" - Efficiency mode"
#ifndef TBTEST
#define TRIAL_MS 30000
#else
#define TRIAL_MS 3000
#endif
static BOOL WriteEfficiency(BOOL on)
{
    HKEY k, s;
    if (RegOpenKeyExW(DRV_ROOT, DRV_PATH, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return FALSE;
    if (on && RegOpenKeyExW(k, L"Stats", 0, KEY_SET_VALUE, &s) == ERROR_SUCCESS) { RegSetDw(s, L"EffFailed", 0); RegCloseKey(s); effFailed = FALSE; }
    RegSetDw(k, L"Efficiency", on);
    RegCloseKey(k);
    effOn = on;
    return TRUE;
}
/* Switching on starts a trial: without a clear yes the driver goes back to normal, also when touch no longer works. */
static void SetEfficiency(BOOL on)
{
    static BOOL trial; int answer;
    if (trial || !viaDriver || !effKnown || on == effOn) return;
    if (!WriteEfficiency(on)) { Say(L"The driver's settings could not be changed."); return; }
    if (!on) return;
    trial = TRUE;
    SetTimer(hMain, 5, TRIAL_MS, NULL);
    answer = MessageBoxW(NULL, L"Efficiency mode is on. It only does something while a ghost touch is being blocked, so try it then.\r\n\r\n"
        L"Tap, scroll, drag and hold a finger still. Does touch work normally?\r\n\r\n"
        L"Without an answer it goes back to Normal mode in 30 seconds.",
        TRIAL_TITLE, MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
    KillTimer(hMain, 5);
    trial = FALSE;
    if (answer != IDYES) { WriteEfficiency(FALSE); Say(L"Back to Normal mode."); }
}
/* Administrators only can change this folder, so nothing else can slip its own script into the elevation prompt. */
static BOOL ScriptPath(const wchar_t *name, wchar_t *out)
{
#ifdef TBTEST
    GetEnvironmentVariableW(L"TB_TEST_SCRIPTS", out, MAX_PATH - 40);
#else
    if (SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, 0, out) != S_OK || lstrlenW(out) > MAX_PATH - 60) return FALSE;
    lstrcatW(out, L"\\TouchBlock\\driver");
#endif
    lstrcatW(out, L"\\"); lstrcatW(out, name);
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}
static void RunSetup(BOOL install)
{
    static SHELLEXECUTEINFOW e; static wchar_t script[MAX_PATH], exe[MAX_PATH + 60], args[MAX_PATH + 80];
    if (hSetup || !ScriptPath(install ? L"install.ps1" : L"uninstall.ps1", script)) return;
    GetSystemDirectoryW(exe, MAX_PATH); lstrcatW(exe, L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    wsprintfW(args, L"-NoProfile -ExecutionPolicy Bypass -File \"%s\"", script);
    e.cbSize = sizeof e; e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; e.hwnd = hMain; e.lpFile = exe; e.lpParameters = args; e.nShow = SW_SHOWNORMAL;
#ifdef TBTEST
    e.lpVerb = L"open"; e.nShow = SW_HIDE;
#else
    e.lpVerb = L"runas";
#endif
    e.hProcess = NULL; setupInstalls = install;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (ShellExecuteExW(&e)) hSetup = e.hProcess;      /* the main loop waits for it */
    CoUninitialize();
}
static void OnSetupDone(void)
{
    CloseHandle(hSetup); hSetup = NULL;
    if (!setupInstalls) { RefreshDriver(); if (drv == DRV_NONE) Say(L"The driver is removed. Software block is used instead."); return; }
    DetectDriver();
    if (drv != DRV_WORKING) { RefreshDriver(); Say(L"The driver was not installed. Software block is used instead."); return; }
    preferDriver = TRUE;
    if (haveArea && !DriverRefuses()) PushDriver(enabled, TRUE);   /* otherwise keep the area the installer chose */
    RefreshDriver(); SaveSettings();
    Say(enabled ? L"The driver is installed and blocking." : L"The driver is installed. Blocking is off.");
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
    case WM_POINTERDOWN: case WM_POINTERUPDATE: {
        POINTER_INPUT_TYPE t;
        if (GetPointerType(GET_POINTERID_WPARAM(w), &t) && t == PT_TOUCH) Blocked(1);
#ifndef TBTEST
        return 0;
    }
#else
        /* fall through to the test counters */
    }
    case WM_POINTERUP: {   /* test build only: count swallowed touches in the window title */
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
        RECT r = DragRect(), oldArea = area; int o[4]; wchar_t oldMon[CCHDEVICENAME]; BOOL had = haveArea; const wchar_t *no;        if (r.right - r.left >= 20 && r.bottom - r.top >= 20) {
            area.left = r.left + vx; area.right = r.right + vx; area.top = r.top + vy; area.bottom = r.bottom + vy;
            o[0] = nu0; o[1] = nv0; o[2] = nu1; o[3] = nv1; lstrcpyW(oldMon, monName);
            haveArea = TRUE; CaptureArea();
            if (viaDriver && ((no = DriverRefuses()) != NULL || (PushDriver(TRUE, TRUE) ? 0 : (no = L"The driver's settings could not be changed.", 1)))) {
                area = oldArea; haveArea = had; nu0 = o[0]; nv0 = o[1]; nu1 = o[2]; nv1 = o[3]; lstrcpyW(monName, oldMon);
                Say(no);
            } else { enabled = TRUE; SaveSettings(); }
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
        DrawTextW(mem, L"Drag with the mouse, a pen or a finger to choose the area where touch will be ignored.\r\nRelease to confirm  -  Esc, right-click or a tap to cancel.\r\nBlue = current area (fingers are ignored there), red = new selection.",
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
        if (dragging) return 0;
        dragA.x = dragB.x = (short)LOWORD(l); dragA.y = dragB.y = (short)HIWORD(l);
        dragging = TRUE; dragId = 0; SetCapture(h); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_MOUSEMOVE:
        if (dragging && !dragId) { dragB.x = (short)LOWORD(l); dragB.y = (short)HIWORD(l); InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_LBUTTONUP:
        if (dragging && !dragId) { dragB.x = (short)LOWORD(l); dragB.y = (short)HIWORD(l); EndPick(TRUE); }
        return 0;
    /* Fingers and pen, handled here so that Windows does not turn them into mouse clicks: a ghost touch sits inside the
       current area, so a touch that starts there is ignored and cannot draw, confirm or close anything. */
    case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP: {
        UINT32 id = GET_POINTERID_WPARAM(w); POINT s = { (short)LOWORD(l), (short)HIWORD(l) }, c = { s.x - vx, s.y - vy };
        if (m == WM_POINTERDOWN && !dragging) {
            POINTER_INPUT_TYPE t;
            if (haveArea && PtInRect(&area, s) && GetPointerType(id, &t) && t == PT_TOUCH) return 0;
            dragId = id; dragA = dragB = c; dragging = TRUE; InvalidateRect(h, NULL, FALSE);
        } else if (dragging && dragId == id) {
            dragB = c;
            if (m == WM_POINTERUP) EndPick(TRUE); else InvalidateRect(h, NULL, FALSE);
        }
        return 0; }
    case WM_POINTERCAPTURECHANGED:
        if (dragging && dragId == GET_POINTERID_WPARAM(w)) { dragging = FALSE; InvalidateRect(h, NULL, FALSE); }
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
    if (viaDriver && !PushDriver(!enabled, FALSE)) { Say(L"The driver's settings could not be changed."); return; }
    enabled = !enabled; SaveSettings(); ApplyBlock();
}
/* Ctrl+Alt+B: with blocking off a ghost touch can make the screen and the trackpad useless, so this works from the
   keyboard alone. It never turns anything off, and it leaves Efficiency mode in case that is what broke touch. */
#ifndef TBTEST
#define RESCUE_MODS (MOD_CONTROL | MOD_ALT | MOD_NOREPEAT)
#else
#define RESCUE_MODS (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT)      /* the real one may be running */
#endif
static BOOL rescueKey;
static void BlockOn(void)
{
    HWND box = FindWindowW(L"#32770", TRIAL_TITLE);
    if (box) PostMessageW(box, WM_COMMAND, IDNO, 0);
    if (hPick) EndPick(FALSE);
    RefreshDriver();
    if (!haveArea) { Say(L"No area is set yet, so there is nothing to block."); return; }
    if (preferDriver && drv != DRV_NONE) {          /* also while it is not running, or it would come back switched off */
        BOOL ok = PushDriver(TRUE, FALSE);
        WriteEfficiency(FALSE);
        if (!ok && viaDriver) { Say(L"The driver's settings could not be changed."); return; }
    }
    enabled = TRUE; SaveSettings(); ApplyBlock();
    Say(viaDriver ? L"Blocking is on, in Normal mode." : L"Blocking is on (software block).");
}
static void ShowMenu(void)
{
    static wchar_t status[128], path[MAX_PATH], ver[40], fw[40];
    HMENU menu = CreatePopupMenu(); POINT p;
    RefreshDriver();
    if (hSetup) lstrcpyW(status, setupInstalls ? L"Driver: installing..." : L"Driver: uninstalling...");
    else if (drv == DRV_NONE) lstrcpyW(status, L"Driver: not installed");
    else if (drv == DRV_STOPPED) wsprintfW(status, L"Driver: NOT working (code %u)", drvProblem);
    else if (effOn && drvHeld) wsprintfW(status, L"Driver: working (%u touch signals blocked, %u held back)", drvRemoved, drvHeld);
    else wsprintfW(status, L"Driver: working (%u touch signals blocked)", drvRemoved);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"Designed for Surface touch driver: " DESIGNED_DRIVER L" (firmware " DESIGNED_FIRMWARE L")");
    SurfaceVersion(CONTROLLER L"Col04", ver); SurfaceVersion(CONTROLLER L"Col08", fw);
    wsprintfW(status, L"Currently installed: %s (firmware %s)%s", ver, fw,
              lstrcmpW(ver, DESIGNED_DRIVER) || lstrcmpW(fw, DESIGNED_FIRMWARE) ? L" - DIFFERENT" : L" - same");
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (enabled && haveArea ? MF_CHECKED : 0), 1, rescueKey ? L"Block touch in area\tTurn on: Ctrl+Alt+B" : L"Block touch in area");
    AppendMenuW(menu, MF_STRING, 2, L"Set area...");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (drv == DRV_WORKING ? 0 : MF_GRAYED), 5, L"Use driver block");
    AppendMenuW(menu, MF_STRING, 6, L"Use software block");
    CheckMenuRadioItem(menu, 5, 6, viaDriver ? 5 : 6, MF_BYCOMMAND);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (viaDriver && effKnown ? 0 : MF_GRAYED), 9, L"Normal mode");
    AppendMenuW(menu, MF_STRING | (viaDriver && effKnown ? 0 : MF_GRAYED), 10,
                effFailed ? L"Efficiency mode (Experimental) - switched itself off after a problem" : L"Efficiency mode (Experimental)");
    CheckMenuRadioItem(menu, 9, 10, effOn ? 10 : 9, MF_BYCOMMAND);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (!hSetup && ScriptPath(L"install.ps1", path) ? 0 : MF_GRAYED), 7, drv == DRV_NONE ? L"Install driver..." : L"Reinstall driver...");
    AppendMenuW(menu, MF_STRING | (!hSetup && drv != DRV_NONE && ScriptPath(L"uninstall.ps1", path) ? 0 : MF_GRAYED), 8, L"Uninstall driver...");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (RunAtStartup() ? MF_CHECKED : 0), 3, L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 4, viaDriver && enabled ? L"Exit (the driver keeps blocking)" : L"Exit");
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
        case 5: SetMode(TRUE); break;
        case 6: SetMode(FALSE); break;
        case 7: RunSetup(TRUE); break;
        case 8: RunSetup(FALSE); break;
        case 9: SetEfficiency(FALSE); break;
        case 10: SetEfficiency(TRUE); break;
        case 4: if (hBlock) DestroyWindow(hBlock); PostQuitMessage(0); break;
        }
        return 0;
    case WM_HOTKEY: BlockOn(); return 0;
    case WM_DEVICECHANGE: SetTimer(h, 4, 1500, NULL); return TRUE;   /* the driver may have come or gone; wait for the dust to settle */
    case WM_TIMER:
        KillTimer(h, w);
        if (w == 3) { warning = FALSE; Tray(NIM_MODIFY); }
        else if (w == 4) RefreshDriver();
        else if (w == 5) { HWND box = FindWindowW(L"#32770", TRIAL_TITLE); if (box) PostMessageW(box, WM_COMMAND, IDNO, 0); }
        return 0;
    case WM_DISPLAYCHANGE:   /* rotation, resolution, monitor plugged/unplugged */
        Recompute();
        return 0;
#ifdef TBTEST
    case WM_APP + 10: return (LRESULT)(w == 0 ? hIconOn : w == 1 ? hIconWarn : hIconOff);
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
    MSG msg; HANDLE wait[2]; DWORD n, r;
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\" APP_NAME L".Singleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   /* coordinates are real pixels */
    hInst = inst;
    Reg(L"TBMain", MainProc, NULL, NULL);
    Reg(L"TBBlock", BlockProc, NULL, (HBRUSH)GetStockObject(BLACK_BRUSH));
    Reg(L"TBPick", PickProc, LoadCursorW(NULL, IDC_CROSS), NULL);
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    hIconOn = MakeIcon(TRUE, RGB(255, 196, 0)); hIconWarn = MakeIcon(TRUE, RGB(224, 48, 48)); hIconOff = MakeIcon(FALSE, RGB(144, 144, 144));
    hChanged = CreateEventW(NULL, FALSE, FALSE, NULL);
    hMain = CreateWindowExW(WS_EX_TOOLWINDOW, L"TBMain", L"TouchBlock", WS_POPUP, 0, 0, 0, 0, NULL, NULL, hInst, NULL);
    LoadSettings();
    Tray(NIM_ADD);
    rescueKey = RegisterHotKey(hMain, 1, RESCUE_MODS, 'B');      /* removed by Windows when the program ends */
    if (!rescueKey) Say(L"Ctrl+Alt+B is used by another program, so it cannot turn blocking on.");
    RefreshDriver();
    if (!haveArea) BeginPick(); else ApplyBlock();
    Trim();
    for (;;) {
        n = 0; wait[n++] = hChanged; if (hSetup) wait[n++] = hSetup;
        r = MsgWaitForMultipleObjectsEx(n, wait, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r == WAIT_OBJECT_0) OnDriverChanged();
        else if (r == WAIT_OBJECT_0 + 1 && n == 2) OnSetupDone();
        else if (r == WAIT_FAILED) break;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
done:
    Tray(NIM_DELETE);
    CloseHandle(mtx);
    return 0;
}

void start(void) { ExitProcess((UINT)wWinMain(GetModuleHandleW(NULL), NULL, NULL, 0)); }   /* no CRT */
