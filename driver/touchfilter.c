/* touchfilter v3 - user-mode (UMDF 2) driver for the Surface Pro 8 touch heat map (HID collection 04).
 * Everything is passed through; a rectangle of the heat map is blanked before Windows looks for fingers in it.
 *
 * Settings:   HKLM\SOFTWARE\TouchBlock\Driver  Enabled, X0, Y0, X1, Y1 (DWORD, 0..27388 x 0..18258)
 * Statistics: HKLM\SOFTWARE\TouchBlock\Driver\Stats (volatile) Reads, Frames, Removed, Errors
 * Both are only touched while touch data is flowing, at most once a second, plus once right after it stops.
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
    ULONGLONG lastSync;
    DWORD reads, frames, removed, errors;
} DEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD DeviceAdd;
EVT_WDF_IO_QUEUE_IO_READ OnRead;
EVT_WDF_REQUEST_COMPLETION_ROUTINE OnReadDone;
EVT_WDF_TIMER OnTimer;

static DWORD GetDword(HKEY k, PCWSTR name)
{
    DWORD v = 0, cb = sizeof v;
    return RegGetValueW(k, NULL, name, RRF_RT_REG_DWORD, NULL, &v, &cb) == ERROR_SUCCESS ? v : 0;
}

static void PutDword(HKEY k, PCWSTR name, DWORD v)
{
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
}

/* Missing or unreadable settings mean "off", so the driver can only ever fail towards normal touch. */
static void Sync(DEVCTX *c)
{
    ZONE z = { 0, 0, 0, 0, 0 };
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        z.enabled = GetDword(k, L"Enabled");
        z.x0 = GetDword(k, L"X0"); z.y0 = GetDword(k, L"Y0");
        z.x1 = GetDword(k, L"X1"); z.y1 = GetDword(k, L"Y1");
        RegCloseKey(k);
    }
    c->zone = z;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, KEY_PATH L"\\Stats", 0, NULL, REG_OPTION_VOLATILE,
                        KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        PutDword(k, L"Reads", c->reads);
        PutDword(k, L"Frames", c->frames);
        PutDword(k, L"Removed", c->removed);
        PutDword(k, L"Errors", c->errors);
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

VOID OnReadDone(WDFREQUEST req, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS p, WDFCONTEXT context)
{
    WDFDEVICE dev = (WDFDEVICE)context;
    NTSTATUS status = p->IoStatus.Status;
    size_t info = (size_t)p->IoStatus.Information;
    PVOID buf;
    size_t cap;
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
            for (o = 0; o + HEAT_LEN <= info; o += HEAT_LEN) {
                int r = BlankZone(&c->zone, (u8 *)buf + o, HEAT_LEN);
                if (((u8 *)buf)[o] == HEAT_ID) c->frames++;
                if (r == 2) c->removed++;
            }
        } else c->errors++;
        WdfWaitLockRelease(c->lock);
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

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoRead = OnRead;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (NT_SUCCESS(st)) Sync(Ctx(dev));     /* also proves in Stats that the driver started */
    return st;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, DeviceAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
