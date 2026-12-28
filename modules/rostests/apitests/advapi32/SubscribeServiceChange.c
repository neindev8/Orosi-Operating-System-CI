/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests for SubscribeServiceChangeNotifications and UnsubscribeServiceChangeNotifications
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include "precomp.h"

#define EVENT_DATABASE_CHANGE 0
#define EVENT_PROPERTY_CHANGE 1
#define EVENT_STATUS_CHANGE 2

typedef VOID (CALLBACK *PCALLBACK)(DWORD, PVOID);
typedef DWORD (WINAPI *PSUBSCRIBE)(SC_HANDLE, DWORD, PCALLBACK, PVOID, PVOID *);
typedef VOID (WINAPI *PUNSUBSCRIBE)(PVOID);

static PSUBSCRIBE pSubscribe;
static PUNSUBSCRIBE pUnsubscribe;

static CRITICAL_SECTION cs;
static HANDLE signal_event;
static DWORD recorded[32];
static ULONG recorded_count;
static PVOID recorded_context[32];

static WCHAR service_nameW[100];
static SERVICE_STATUS_HANDLE service_status_handle;
static HANDLE stop_event;

static VOID CALLBACK record_callback(DWORD notify, PVOID context)
{
    EnterCriticalSection(&cs);
    if (recorded_count < _countof(recorded))
    {
        recorded[recorded_count] = notify;
        recorded_context[recorded_count] = context;
        recorded_count++;
    }
    LeaveCriticalSection(&cs);
    SetEvent(signal_event);
}

static void reset_records(void)
{
    EnterCriticalSection(&cs);
    recorded_count = 0;
    LeaveCriticalSection(&cs);
    ResetEvent(signal_event);
}

static BOOL wait_for_notify(DWORD notify, DWORD timeout)
{
    DWORD start = GetTickCount();
    ULONG i;

    for (;;)
    {
        BOOL found = FALSE;

        EnterCriticalSection(&cs);
        for (i = 0; i < recorded_count; i++)
            if (recorded[i] == notify)
                found = TRUE;
        LeaveCriticalSection(&cs);
        if (found)
            return TRUE;
        if (GetTickCount() - start >= timeout)
            return FALSE;
        WaitForSingleObject(signal_event, 100);
    }
}

static ULONG count_records(void)
{
    ULONG count;

    EnterCriticalSection(&cs);
    count = recorded_count;
    LeaveCriticalSection(&cs);
    return count;
}

static BOOL wait_for_count(ULONG count, DWORD timeout)
{
    DWORD start = GetTickCount();

    while (count_records() < count)
    {
        if (GetTickCount() - start >= timeout)
            return FALSE;
        WaitForSingleObject(signal_event, 100);
    }
    return TRUE;
}

static VOID WINAPI service_handler(DWORD ctrl)
{
    SERVICE_STATUS status;

    ZeroMemory(&status, sizeof(status));
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = SERVICE_RUNNING;
    status.dwControlsAccepted = SERVICE_ACCEPT_STOP;
    if (ctrl == SERVICE_CONTROL_STOP)
    {
        status.dwCurrentState = SERVICE_STOP_PENDING;
        status.dwControlsAccepted = 0;
        status.dwWaitHint = 1000;
        SetServiceStatus(service_status_handle, &status);
        SetEvent(stop_event);
        return;
    }
    SetServiceStatus(service_status_handle, &status);
}

static void WINAPI service_main(DWORD argc, WCHAR **argv)
{
    SERVICE_STATUS status;

    service_status_handle = RegisterServiceCtrlHandlerW(service_nameW, service_handler);
    if (!service_status_handle)
        return;

    ZeroMemory(&status, sizeof(status));
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = SERVICE_RUNNING;
    status.dwControlsAccepted = SERVICE_ACCEPT_STOP;
    SetServiceStatus(service_status_handle, &status);

    WaitForSingleObject(stop_event, 20000);

    status.dwCurrentState = SERVICE_STOPPED;
    status.dwControlsAccepted = 0;
    SetServiceStatus(service_status_handle, &status);
}

static void service_process(void)
{
    SERVICE_TABLE_ENTRYW servtbl[] =
    {
        { service_nameW, service_main },
        { NULL, NULL }
    };

    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    StartServiceCtrlDispatcherW(servtbl);
}

static SC_HANDLE register_service(SC_HANDLE scm, DWORD access)
{
    WCHAR cmd[MAX_PATH + 150];
    SC_HANDLE service;

    GetModuleFileNameW(NULL, cmd, MAX_PATH);
    StringCbCatW(cmd, sizeof(cmd), L" SubscribeServiceChange ");
    StringCbCatW(cmd, sizeof(cmd), service_nameW);

    service = CreateServiceW(scm, service_nameW, service_nameW, access,
                             SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_IGNORE,
                             cmd, NULL, NULL, NULL, NULL, NULL);
    return service;
}

static void test_parameters(SC_HANDLE scm)
{
    PVOID subscription;
    DWORD ret;

    subscription = (PVOID)(ULONG_PTR)0x1234;
    ret = pSubscribe(NULL, EVENT_DATABASE_CHANGE, record_callback, NULL, &subscription);
    ok(ret == ERROR_INVALID_HANDLE, "NULL handle: %lu\n", ret);

    ret = pSubscribe(scm, EVENT_DATABASE_CHANGE, NULL, NULL, &subscription);
    ok(ret == ERROR_INVALID_PARAMETER, "NULL callback: %lu\n", ret);

    ret = pSubscribe(scm, 3, record_callback, NULL, &subscription);
    ok(ret == ERROR_INVALID_PARAMETER, "bad event type: %lu\n", ret);

    ret = pSubscribe(scm, EVENT_STATUS_CHANGE, record_callback, NULL, &subscription);
    ok(ret == ERROR_INVALID_HANDLE, "status change on the SCM handle: %lu\n", ret);
}

static void test_database_change(SC_HANDLE scm)
{
    PVOID subscription = NULL, context = (PVOID)(ULONG_PTR)0x5a5a;
    SC_HANDLE service;
    DWORD ret;

    reset_records();
    ret = pSubscribe(scm, EVENT_DATABASE_CHANGE, record_callback, context, &subscription);
    ok(ret == ERROR_SUCCESS, "subscribe returned %lu\n", ret);
    if (ret != ERROR_SUCCESS)
        return;
    ok(subscription != NULL, "no subscription returned\n");

    /* Windows reports once at subscribe time, then once per created or deleted service; the value is always 0 */
    ok(wait_for_count(1, 5000), "no notification at subscribe time\n");
    Sleep(300);
    ok(count_records() == 1, "%lu notifications before any change\n", count_records());
    ok(recorded[0] == 0, "subscribe time notification %lx\n", recorded[0]);

    StringCbPrintfW(service_nameW, sizeof(service_nameW), L"LiberNTSubscribe%lu", GetTickCount());
    service = register_service(scm, SERVICE_ALL_ACCESS);
    ok(service != NULL, "CreateService failed: %lu\n", GetLastError());
    if (service)
    {
        ok(wait_for_count(2, 5000), "no created notification\n");
        ok(recorded[1] == 0, "created notification %lx\n", recorded[1]);
        ok(recorded_context[0] == context, "context %p\n", recorded_context[0]);

        ok(DeleteService(service), "DeleteService failed: %lu\n", GetLastError());
        CloseServiceHandle(service);
        ok(wait_for_count(3, 5000), "no deleted notification\n");
        ok(recorded[2] == 0, "deleted notification %lx\n", recorded[2]);
    }

    /* A second change after the first one was delivered is also reported */
    reset_records();
    StringCbPrintfW(service_nameW, sizeof(service_nameW), L"LiberNTSubscribeB%lu", GetTickCount());
    service = register_service(scm, SERVICE_ALL_ACCESS);
    if (service)
    {
        ok(wait_for_notify(0, 5000), "no created notification for the second service\n");
        pUnsubscribe(subscription);

        reset_records();
        ok(DeleteService(service), "DeleteService failed: %lu\n", GetLastError());
        CloseServiceHandle(service);
        Sleep(500);
        ok(count_records() == 0, "%lu notifications after unsubscribe\n", count_records());
    }
    else
        pUnsubscribe(subscription);
}

static void test_status_change(SC_HANDLE scm)
{
    PVOID subscription = NULL;
    SC_HANDLE service;
    SERVICE_STATUS status;
    DWORD ret;

    StringCbPrintfW(service_nameW, sizeof(service_nameW), L"LiberNTSubscribeS%lu", GetTickCount());
    service = register_service(scm, SERVICE_ALL_ACCESS);
    ok(service != NULL, "CreateService failed: %lu\n", GetLastError());
    if (!service)
        return;

    ret = pSubscribe(service, EVENT_DATABASE_CHANGE, record_callback, NULL, &subscription);
    ok(ret == ERROR_INVALID_HANDLE, "database change on a service handle: %lu\n", ret);

    reset_records();
    ret = pSubscribe(service, EVENT_STATUS_CHANGE, record_callback, NULL, &subscription);
    ok(ret == ERROR_SUCCESS, "subscribe returned %lu\n", ret);
    if (ret == ERROR_SUCCESS)
    {
        ok(StartServiceW(service, 0, NULL), "StartService failed: %lu\n", GetLastError());
        ok(wait_for_notify(SERVICE_NOTIFY_RUNNING, 10000), "no running notification\n");

        ok(ControlService(service, SERVICE_CONTROL_STOP, &status), "ControlService failed: %lu\n", GetLastError());
        ok(wait_for_notify(SERVICE_NOTIFY_STOPPED, 10000), "no stopped notification\n");

        pUnsubscribe(subscription);
        reset_records();
        ok(StartServiceW(service, 0, NULL), "second StartService failed: %lu\n", GetLastError());
        Sleep(1000);
        ok(count_records() == 0, "%lu notifications after unsubscribe\n", count_records());
        ControlService(service, SERVICE_CONTROL_STOP, &status);
        Sleep(1000);
    }

    DeleteService(service);
    CloseServiceHandle(service);
}

START_TEST(SubscribeServiceChange)
{
    HMODULE sechost;
    SC_HANDLE scm;
    int argc;
    char **argv;

    argc = winetest_get_mainargs(&argv);
    if (argc >= 3)
    {
        MultiByteToWideChar(CP_ACP, 0, argv[2], -1, service_nameW, _countof(service_nameW));
        service_process();
        return;
    }

    sechost = LoadLibraryA("sechost.dll");
    pSubscribe = sechost ? (PSUBSCRIBE)GetProcAddress(sechost, "SubscribeServiceChangeNotifications") : NULL;
    pUnsubscribe = sechost ? (PUNSUBSCRIBE)GetProcAddress(sechost, "UnsubscribeServiceChangeNotifications") : NULL;
    if (!pSubscribe || !pUnsubscribe)
    {
        skip("SubscribeServiceChangeNotifications is not available\n");
        return;
    }

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm)
    {
        skip("Failed to open service control manager. Skipping test\n");
        return;
    }

    InitializeCriticalSection(&cs);
    signal_event = CreateEventW(NULL, FALSE, FALSE, NULL);

    test_parameters(scm);
    test_database_change(scm);
    test_status_change(scm);

    CloseServiceHandle(scm);
    CloseHandle(signal_event);
    DeleteCriticalSection(&cs);
}
