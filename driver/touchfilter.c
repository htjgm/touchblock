/* touchfilter v3 - user-mode (UMDF 2) driver for the Surface Pro 8 touch heat map (HID collection 04).
 * Everything is passed through; a rectangle of the heat map is blanked before Windows looks for fingers in it.
 *
 * Settings:   HKLM\SOFTWARE\TouchBlock\Driver  Enabled, X0, Y0, X1, Y1 (DWORD, 0..27388 x 0..18258)
 *             Efficiency (DWORD, 0 = pass every report on, 1 = hold back reports that tell Windows nothing new)
 * Statistics: HKLM\SOFTWARE\TouchBlock\Driver\Stats (volatile) Reads, Frames, Removed, Errors, Held; Rest, Step, Other
 *             describe the last report. Armed is 1 while Efficiency mode is at work: finding it set at start-up means the
 *             driver died in that mode, so it switches itself back to normal and leaves EffFailed = 1. * Both are only touched while touch data is flowing, at most once a second, plus once right after it stops.
 */
#include <windows.h>
#include <wdf.h>
#include "heatfilter.h"

#define KEY_PATH L"SOFTWARE\\TouchBlock\\Driver"

typedef struct {
    WDFWAITLOCK lock;
    WDFTIMER timer;             /* one shot: writes the final counters after a burst of touch data */
    BOOL timerSet;
    ZONE zone;
    HOLD hold;
    DWORD efficiency, armed, held;
    WDFQUEUE again[2];          /* a held back read waits here for the next report; two, as a queue cannot forward to itself */
    ULONGLONG lastSync;
    DWORD reads, frames, removed, errors;
} DEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD DeviceAdd;
EVT_WDF_IO_QUEUE_IO_READ OnRead;
EVT_WDF_REQUEST_COMPLETION_ROUTINE OnReadDone;
EVT_WDF_TIMER OnTimer;
EVT_WDF_OBJECT_CONTEXT_CLEANUP OnCleanup;

static DWORD GetDword(HKEY k, PCWSTR name)
{
    DWORD v = 0, cb = sizeof v;
    return RegGetValueW(k, NULL, name, RRF_RT_REG_DWORD, NULL, &v, &cb) == ERROR_SUCCESS ? v : 0;
}

static void PutDword(HKEY k, PCWSTR name, DWORD v)
{
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
}

static void PutStat(PCWSTR name, DWORD v)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH L"\\Stats", 0, NULL, REG_OPTION_VOLATILE,
                        KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) { PutDword(k, name, v); RegCloseKey(k); }
}

/* Called once at start-up: did the previous instance die in Efficiency mode? */
static void CheckLastRun(void)
{
    HKEY k; DWORD armed;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH L"\\Stats", 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return;
    armed = GetDword(k, L"Armed");
    RegCloseKey(k);
    if (!armed) return;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) { PutDword(k, L"Efficiency", 0); RegCloseKey(k); }
    PutStat(L"Armed", 0); PutStat(L"EffFailed", 1);
}

/* Missing or unreadable settings mean "off", so the driver can only ever fail towards normal touch. */
static void Sync(DEVCTX *c)
{
    ZONE z = { 0, 0, 0, 0, 0 };
    DWORD eff = 0;
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        z.enabled = GetDword(k, L"Enabled");
        z.x0 = GetDword(k, L"X0"); z.y0 = GetDword(k, L"Y0");
        z.x1 = GetDword(k, L"X1"); z.y1 = GetDword(k, L"Y1");
        eff = GetDword(k, L"Efficiency") == 1;
        RegCloseKey(k);
    }
    if (eff != c->efficiency || memcmp(&z, &c->zone, sizeof z)) HoldReset(&c->hold);     /* new settings: start careful again */
    c->zone = z; c->efficiency = eff;
    if (!eff && c->armed) { c->armed = 0; PutStat(L"Armed", 0); }
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH L"\\Stats", 0, NULL, REG_OPTION_VOLATILE,
                        KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        PutDword(k, L"Reads", c->reads);
        PutDword(k, L"Frames", c->frames);
        PutDword(k, L"Removed", c->removed);
        PutDword(k, L"Errors", c->errors);
        PutDword(k, L"Held", c->held);
        PutDword(k, L"Rest", c->hold.rest);
        PutDword(k, L"Step", c->hold.step);
        PutDword(k, L"Other", c->hold.other);
        RegCloseKey(k);
    }
}

VOID OnTimer(WDFTIMER timer)
{
    DEVCTX *c = Ctx((WDFDEVICE)WdfTimerGetParentObject(timer));
    WdfWaitLockAcquire(c->lock, NULL);
    c->timerSet = FALSE;
    c->lastSync = GetTickCount64();
    Sync(c);
    WdfWaitLockRelease(c->lock);
}

static VOID Forward(WDFDEVICE dev, WDFREQUEST req)
{
    WdfRequestFormatRequestUsingCurrentType(req);
    WdfRequestSetCompletionRoutine(req, OnReadDone, dev);
    if (!WdfRequestSend(req, WdfDeviceGetIoTarget(dev), WDF_NO_SEND_OPTIONS))
        WdfRequestComplete(req, WdfRequestGetStatus(req));
}

VOID OnRead(WDFQUEUE q, WDFREQUEST req, size_t length)
{
    UNREFERENCED_PARAMETER(length);
    Forward(WdfIoQueueGetDevice(q), req);
}

VOID OnCleanup(WDFOBJECT device)        /* a normal goodbye, not a crash */
{
    if (Ctx(device)->armed) PutStat(L"Armed", 0);
}

VOID OnReadDone(WDFREQUEST req, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS p, WDFCONTEXT context)
{
    WDFDEVICE dev = (WDFDEVICE)context;
    NTSTATUS status = p->IoStatus.Status;
    size_t info = (size_t)p->IoStatus.Information;
    PVOID buf;
    size_t cap;
    BOOL hold = FALSE;
    UNREFERENCED_PARAMETER(target);

    if (NT_SUCCESS(status) && info) {
        DEVCTX *c = Ctx(dev);
        ULONGLONG now = GetTickCount64();
        WdfWaitLockAcquire(c->lock, NULL);
        c->reads++;
        if (!c->timerSet) {
            if (now - c->lastSync >= 1000) { c->lastSync = now; Sync(c); }     /* first data after a pause: fresh settings */
            c->timerSet = TRUE;
            WdfTimerStart(c->timer, WDF_REL_TIMEOUT_IN_MS(1000));
        }
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(req, 1, &buf, &cap)) && info <= cap) {
            size_t o;                       /* one read can return several reports back to back */
            if (info != HEAT_LEN) HoldReset(&c->hold);
            for (o = 0; o + HEAT_LEN <= info; o += HEAT_LEN) {
                LAYOUT m;
                int r = BlankZone(&c->zone, (u8 *)buf + o, HEAT_LEN, &m);
                if (((u8 *)buf)[o] == HEAT_ID) c->frames++;
                if (r == 2) c->removed++;
                if (info == HEAT_LEN) hold = HoldBack(&c->hold, (u8 *)buf, r, &m) && c->efficiency;
            }
        } else { c->errors++; HoldReset(&c->hold); }
        if (hold) {
            c->held++;
            if (!c->armed) { c->armed = 1; PutStat(L"Armed", 1); }
        }
        WdfWaitLockRelease(c->lock);
        /* Through a queue rather than sent again directly: the queue notices when the reader has cancelled meanwhile.
           If it refuses, the request is still ours and simply goes back to Windows. */
        if (hold && NT_SUCCESS(WdfRequestForwardToIoQueue(req, c->again[WdfRequestGetIoQueue(req) == c->again[0]]))) return;
    }
    WdfRequestCompleteWithInformation(req, status, info);
}

NTSTATUS DeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_TIMER_CONFIG tc;
    WDFDEVICE dev;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(driver);

    WdfFdoInitSetFilter(init);              /* pass everything we do not handle, own no power policy */
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEVCTX);
    a.EvtCleanupCallback = OnCleanup;
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;

    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    st = WdfWaitLockCreate(&a, &Ctx(dev)->lock);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT(&tc, OnTimer);
    tc.AutomaticSerialization = FALSE;      /* the lock does it */
    st = WdfTimerCreate(&tc, &a, &Ctx(dev)->timer);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoRead = OnRead;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &Ctx(dev)->again[0]);
    if (NT_SUCCESS(st)) st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &Ctx(dev)->again[1]);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoRead = OnRead;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (NT_SUCCESS(st)) { CheckLastRun(); Sync(Ctx(dev)); }     /* also proves in Stats that the driver started */
    return st;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, DeviceAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
