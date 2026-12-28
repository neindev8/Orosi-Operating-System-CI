/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     NotifyServiceStatusChangeW on a service control manager handle (created/deleted services)
 */

#include "precomp.h"

#define TEST_SERVICE_NAME L"OrosiNotifyTestSvc"

static volatile LONG callback_count;
static SERVICE_NOTIFYW *last_notify;

static VOID CALLBACK notify_callback(PVOID parameter)
{
    last_notify = parameter;
    InterlockedIncrement(&callback_count);
}

static BOOL wait_for_callback(LONG expected)
{
    DWORD i;

    for (i = 0; i < 50 && callback_count < expected; ++i)
        SleepEx(100, TRUE);
    return callback_count >= expected;
}

START_TEST(NotifyServiceManager)
{
    SERVICE_NOTIFYW notify;
    SC_HANDLE scm, service;
    DWORD error;

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm)
    {
        skip("Cannot open the service control manager (error %lu)\n", GetLastError());
        return;
    }

    /* Stale service from an aborted run. */
    service = OpenServiceW(scm, TEST_SERVICE_NAME, DELETE);
    if (service)
    {
        DeleteService(service);
        CloseServiceHandle(service);
        Sleep(500);
    }

    /* A manager handle accepts only the created/deleted masks. */
    ZeroMemory(&notify, sizeof(notify));
    notify.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
    notify.pfnNotifyCallback = notify_callback;
    error = NotifyServiceStatusChangeW(scm, SERVICE_NOTIFY_RUNNING, &notify);
    ok(error == ERROR_INVALID_PARAMETER, "mask RUNNING on a manager handle returned %lu, expected ERROR_INVALID_PARAMETER\n", error);

    error = NotifyServiceStatusChangeW(scm, 0, &notify);
    ok(error == ERROR_INVALID_PARAMETER, "mask 0 on a manager handle returned %lu, expected ERROR_INVALID_PARAMETER\n", error);

    /* Created. */
    ZeroMemory(&notify, sizeof(notify));
    notify.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
    notify.pfnNotifyCallback = notify_callback;
    error = NotifyServiceStatusChangeW(scm, SERVICE_NOTIFY_CREATED, &notify);
    ok(error == ERROR_SUCCESS, "NotifyServiceStatusChangeW(CREATED) returned %lu\n", error);
    if (error == ERROR_SUCCESS)
    {
        SERVICE_NOTIFYW second;

        ZeroMemory(&second, sizeof(second));
        second.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
        second.pfnNotifyCallback = notify_callback;
        error = NotifyServiceStatusChangeW(scm, SERVICE_NOTIFY_DELETED, &second);
        ok(error == ERROR_ALREADY_REGISTERED, "second registration returned %lu, expected ERROR_ALREADY_REGISTERED\n", error);

        service = CreateServiceW(scm, TEST_SERVICE_NAME, TEST_SERVICE_NAME, SERVICE_ALL_ACCESS,
                SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_IGNORE,
                L"C:\\Windows\\System32\\cmd.exe", NULL, NULL, NULL, NULL, NULL);
        ok(service != NULL, "CreateServiceW failed with %lu\n", GetLastError());
        if (service)
        {
            ok(wait_for_callback(1), "no CREATED notification within 5 s\n");
            if (callback_count >= 1)
            {
                ok(last_notify == &notify, "callback parameter %p, expected %p\n", last_notify, &notify);
                ok(notify.dwNotificationTriggered == SERVICE_NOTIFY_CREATED, "triggered %#lx\n", notify.dwNotificationTriggered);
                ok(notify.dwNotificationStatus == ERROR_SUCCESS, "status %lu\n", notify.dwNotificationStatus);
                ok(notify.pszServiceNames && !wcscmp(notify.pszServiceNames, L"/" TEST_SERVICE_NAME),
                        "service names %S\n", notify.pszServiceNames ? notify.pszServiceNames : L"(null)");
                if (notify.pszServiceNames)
                    LocalFree(notify.pszServiceNames);
            }

            ZeroMemory(&notify, sizeof(notify));
            notify.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
            notify.pfnNotifyCallback = notify_callback;
            error = NotifyServiceStatusChangeW(service, 0, &notify);
            ok(error == ERROR_INVALID_PARAMETER, "mask 0 on a service handle returned %lu, expected ERROR_INVALID_PARAMETER\n", error);
            error = NotifyServiceStatusChangeW(service, SERVICE_NOTIFY_CREATED, &notify);
            ok(error == ERROR_INVALID_HANDLE, "mask CREATED on a service handle returned %lu, expected ERROR_INVALID_HANDLE\n", error);

            /* Delete pending, then deleted (when the last handle closes). */
            ZeroMemory(&notify, sizeof(notify));
            notify.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
            notify.pfnNotifyCallback = notify_callback;
            error = NotifyServiceStatusChangeW(scm, SERVICE_NOTIFY_DELETE_PENDING, &notify);
            ok(error == ERROR_SUCCESS, "NotifyServiceStatusChangeW(DELETE_PENDING) returned %lu\n", error);
            ok(DeleteService(service), "DeleteService failed with %lu\n", GetLastError());
            ok(wait_for_callback(2), "no DELETE_PENDING notification within 5 s\n");
            if (callback_count >= 2)
            {
                ok(notify.dwNotificationTriggered == SERVICE_NOTIFY_DELETE_PENDING, "triggered %#lx\n", notify.dwNotificationTriggered);
                if (notify.pszServiceNames)
                    LocalFree(notify.pszServiceNames);
            }

            ZeroMemory(&notify, sizeof(notify));
            notify.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
            notify.pfnNotifyCallback = notify_callback;
            error = NotifyServiceStatusChangeW(scm, SERVICE_NOTIFY_DELETED, &notify);
            ok(error == ERROR_SUCCESS, "NotifyServiceStatusChangeW(DELETED) returned %lu\n", error);
            CloseServiceHandle(service);
            ok(wait_for_callback(3), "no DELETED notification within 5 s\n");
            if (callback_count >= 3)
            {
                ok(notify.dwNotificationTriggered == SERVICE_NOTIFY_DELETED, "triggered %#lx\n", notify.dwNotificationTriggered);
                ok(notify.pszServiceNames && !wcscmp(notify.pszServiceNames, L"\\" TEST_SERVICE_NAME),
                        "deleted service names %S\n", notify.pszServiceNames ? notify.pszServiceNames : L"(null)");
                if (notify.pszServiceNames)
                    LocalFree(notify.pszServiceNames);
            }
        }
    }

    CloseServiceHandle(scm);
}
