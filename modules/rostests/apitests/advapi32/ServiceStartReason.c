/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests for QueryServiceDynamicInformation, run inside real service processes
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 *
 * The test starts itself as a service. The service process asks why it was started, checks the
 * error paths of the API and reports the start reason to the test process over a named pipe.
 * A second scenario makes the first instance crash so that the service control manager restarts it.
 */

#include "precomp.h"

#define LEVEL_START_REASON 1

static char **argv;
static int argc;

static HANDLE pipe_handle = INVALID_HANDLE_VALUE;
static WCHAR service_nameW[100];
static WCHAR named_pipe_name[100];

/* Test process */
static SC_HANDLE scm_handle;
static DWORD reasons[8];
static LONG reason_count;

/* Service process */
static SERVICE_STATUS_HANDLE service_status_handle;
static BOOL crash_first_instance;

static void send_msg(const char *type, const char *msg)
{
    DWORD written = 0;
    char buf[512];

    StringCbPrintfA(buf, sizeof(buf), "%s:%s", type, msg);
    WriteFile(pipe_handle, buf, lstrlenA(buf) + 1, &written, NULL);
}

static void service_ok(int cnd, const char *msg, ...)
{
    va_list valist;
    char buf[512];

    va_start(valist, msg);
    StringCbVPrintfA(buf, sizeof(buf), msg, valist);
    va_end(valist);

    send_msg(cnd ? "OK" : "FAIL", buf);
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
    }
    SetServiceStatus(service_status_handle, &status);
}

static void service_check_api(DWORD *reason)
{
    PVOID info;
    BOOL ret;
    char buf[64];

    /* A handle that no started service owns */
    info = (PVOID)(ULONG_PTR)0x1234;
    SetLastError(0xdeadbeef);
    ret = QueryServiceDynamicInformation((SERVICE_STATUS_HANDLE)(ULONG_PTR)0x1234, LEVEL_START_REASON, &info);
    service_ok(!ret, "unknown handle succeeded");
    service_ok(GetLastError() == ERROR_SERVICE_NOT_IN_EXE, "unknown handle: error %lu", GetLastError());
    service_ok(info == (PVOID)(ULONG_PTR)0x1234, "unknown handle changed the output");

    SetLastError(0xdeadbeef);
    ret = QueryServiceDynamicInformation(NULL, LEVEL_START_REASON, &info);
    service_ok(!ret, "NULL handle succeeded");
    service_ok(GetLastError() == ERROR_SERVICE_NOT_IN_EXE, "NULL handle: error %lu", GetLastError());

    /* Our own handle, bad arguments (the handle is looked up first) */
    SetLastError(0xdeadbeef);
    ret = QueryServiceDynamicInformation(service_status_handle, LEVEL_START_REASON, NULL);
    service_ok(!ret, "NULL output succeeded");
    service_ok(GetLastError() == ERROR_INVALID_PARAMETER, "NULL output: error %lu", GetLastError());

    info = (PVOID)(ULONG_PTR)0x1234;
    SetLastError(0xdeadbeef);
    ret = QueryServiceDynamicInformation(service_status_handle, 0, &info);
    service_ok(!ret, "level 0 succeeded");
    service_ok(GetLastError() == ERROR_INVALID_PARAMETER, "level 0: error %lu", GetLastError());

    SetLastError(0xdeadbeef);
    ret = QueryServiceDynamicInformation(service_status_handle, 2, &info);
    service_ok(!ret, "level 2 succeeded");
    service_ok(GetLastError() == ERROR_INVALID_PARAMETER, "level 2: error %lu", GetLastError());
    service_ok(info == (PVOID)(ULONG_PTR)0x1234, "failed call changed the output");

    /* The real query: a LocalAlloc block holding one DWORD */
    info = NULL;
    ret = QueryServiceDynamicInformation(service_status_handle, LEVEL_START_REASON, &info);
    service_ok(ret, "query failed: %lu", GetLastError());
    if (ret && info != NULL)
    {
        service_ok(LocalSize(info) >= sizeof(DWORD), "block is %Iu bytes", LocalSize(info));
        *reason = *(DWORD *)info;
        LocalFree(info);
    }

    /* Asking twice gives the same answer in a new block */
    info = NULL;
    ret = QueryServiceDynamicInformation(service_status_handle, LEVEL_START_REASON, &info);
    service_ok(ret && info != NULL && *(DWORD *)info == *reason, "second query differs");
    if (ret && info != NULL)
        LocalFree(info);

    StringCbPrintfA(buf, sizeof(buf), "%lx", *reason);
    send_msg("REASON", buf);
}

static void WINAPI service_main(DWORD service_argc, WCHAR **service_argv)
{
    SERVICE_STATUS status;
    DWORD reason = 0;

    service_status_handle = RegisterServiceCtrlHandlerW(service_nameW, service_handler);
    service_ok(service_status_handle != NULL, "RegisterServiceCtrlHandler failed: %lu", GetLastError());
    if (!service_status_handle)
        return;

    ZeroMemory(&status, sizeof(status));
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = SERVICE_RUNNING;
    status.dwControlsAccepted = SERVICE_ACCEPT_STOP;
    SetServiceStatus(service_status_handle, &status);

    service_check_api(&reason);

    /* The first instance dies without reporting a stop: the recovery action restarts it */
    if (crash_first_instance && reason == SERVICE_START_REASON_DEMAND)
    {
        CloseHandle(pipe_handle);
        ExitProcess(1);
    }

    Sleep(100);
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
    BOOL res;

    if (!WaitNamedPipeW(named_pipe_name, NMPWAIT_USE_DEFAULT_WAIT))
        return;

    pipe_handle = CreateFileW(named_pipe_name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (pipe_handle == INVALID_HANDLE_VALUE)
        return;

    res = StartServiceCtrlDispatcherW(servtbl);
    service_ok(res, "StartServiceCtrlDispatcherW failed: %lu", GetLastError());
    CloseHandle(pipe_handle);
}

static volatile LONG pipe_stop;

static DWORD WINAPI pipe_thread(void *arg)
{
    char buf[512];
    DWORD read;
    BOOL res;

    for (;;)
    {
        res = ConnectNamedPipe(pipe_handle, NULL);
        if (pipe_stop || (!res && GetLastError() != ERROR_PIPE_CONNECTED))
            break;

        while (ReadFile(pipe_handle, buf, sizeof(buf), &read, NULL))
        {
            if (!strncmp(buf, "OK:", 3))
            {
                ok(1, "service: %s\n", buf + 3);
            }
            else if (!strncmp(buf, "FAIL:", 5))
            {
                ok(0, "service: %s\n", buf + 5);
            }
            else if (!strncmp(buf, "REASON:", 7))
            {
                LONG i = reason_count;

                if (i < (LONG)_countof(reasons))
                    reasons[i] = strtoul(buf + 7, NULL, 16);
                InterlockedIncrement(&reason_count);
            }
            else
            {
                ok(0, "malformed service message: %s\n", buf);
            }
        }
        DisconnectNamedPipe(pipe_handle);
    }
    return 0;
}

static void wait_for_stop(SC_HANDLE service, LONG expected_reasons)
{
    SERVICE_STATUS status;
    ULONG i;

    for (i = 0; i < 200; i++)
    {
        Sleep(100);
        ZeroMemory(&status, sizeof(status));
        if (!QueryServiceStatus(service, &status))
            break;
        if (status.dwCurrentState == SERVICE_STOPPED && reason_count >= expected_reasons)
            break;
    }
    ok(status.dwCurrentState == SERVICE_STOPPED, "state is %lu\n", status.dwCurrentState);
    /* let the pipe thread drain the last messages */
    Sleep(300);
}

static SC_HANDLE register_service(void)
{
    WCHAR cmd[MAX_PATH + 150];
    SC_HANDLE service;

    GetModuleFileNameW(NULL, cmd, MAX_PATH);
    StringCbCatW(cmd, sizeof(cmd), L" ServiceStartReason ");
    StringCbCatW(cmd, sizeof(cmd), service_nameW);

    service = CreateServiceW(scm_handle, service_nameW, service_nameW, SERVICE_ALL_ACCESS,
                             SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_IGNORE,
                             cmd, NULL, NULL, NULL, NULL, NULL);
    if (!service && GetLastError() == ERROR_ACCESS_DENIED)
    {
        skip("Not enough access right to create service\n");
        return NULL;
    }
    ok(service != NULL, "CreateService failed: %lu\n", GetLastError());
    return service;
}

static void test_runner(BOOL restart_scenario)
{
    HANDLE thread;
    SC_HANDLE service;
    BOOL res;

    reason_count = 0;
    ZeroMemory(reasons, sizeof(reasons));

    StringCbPrintfW(service_nameW, sizeof(service_nameW), L"LiberNTStartReason%lu", GetTickCount());
    StringCbPrintfW(named_pipe_name, sizeof(named_pipe_name), L"\\\\.\\pipe\\%ls_pipe", service_nameW);

    pipe_handle = CreateNamedPipeW(named_pipe_name, PIPE_ACCESS_INBOUND,
                                   PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 10, 2048, 2048, 10000, NULL);
    ok(pipe_handle != INVALID_HANDLE_VALUE, "CreateNamedPipe failed: %lu\n", GetLastError());
    if (pipe_handle == INVALID_HANDLE_VALUE)
        return;

    thread = CreateThread(NULL, 0, pipe_thread, NULL, 0, NULL);
    ok(thread != NULL, "CreateThread failed: %lu\n", GetLastError());

    service = register_service();
    if (service)
    {
        if (restart_scenario)
        {
            SC_ACTION action = { SC_ACTION_RESTART, 100 };
            SERVICE_FAILURE_ACTIONSW actions = { 60, NULL, NULL, 1, &action };

            /* the service reads this to know that its first instance must crash */
            res = ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, &actions);
            ok(res, "ChangeServiceConfig2 failed: %lu\n", GetLastError());
        }

        res = StartServiceW(service, 0, NULL);
        ok(res, "StartService failed: %lu\n", GetLastError());
        if (res)
        {
            wait_for_stop(service, restart_scenario ? 2 : 1);

            if (restart_scenario)
            {
                ok(reason_count == 2, "%ld instances reported\n", reason_count);
                if (reason_count >= 1)
                    ok(reasons[0] == SERVICE_START_REASON_DEMAND, "first start: %lx\n", reasons[0]);
                if (reason_count >= 2)
                    ok(reasons[1] == SERVICE_START_REASON_RESTART_ON_FAILURE, "restart: %lx\n", reasons[1]);
            }
            else
            {
                ok(reason_count == 1, "%ld instances reported\n", reason_count);
                if (reason_count >= 1)
                    ok(reasons[0] == SERVICE_START_REASON_DEMAND, "demand start: %lx\n", reasons[0]);
            }
        }

        res = DeleteService(service);
        ok(res, "DeleteService failed: %lu\n", GetLastError());
        CloseServiceHandle(service);
    }

    /* Wake the thread out of ConnectNamedPipe with a throwaway client and wait for it */
    if (thread)
    {
        HANDLE client;

        InterlockedExchange(&pipe_stop, 1);
        client = CreateFileW(named_pipe_name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (client != INVALID_HANDLE_VALUE)
            CloseHandle(client);
        if (WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0)
            trace("pipe thread did not exit\n");
        CloseHandle(thread);
    }
    InterlockedExchange(&pipe_stop, 0);
    CloseHandle(pipe_handle);
}

START_TEST(ServiceStartReason)
{
    argc = winetest_get_mainargs(&argv);

    if (argc < 3)
    {
        scm_handle = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
        ok(scm_handle != NULL, "OpenSCManager failed: %lu\n", GetLastError());
        if (!scm_handle)
        {
            skip("Failed to open service control manager. Skipping test\n");
            return;
        }

        /* Outside a service process there is nothing to ask */
        {
            PVOID info = NULL;

            SetLastError(0xdeadbeef);
            ok(!QueryServiceDynamicInformation(NULL, LEVEL_START_REASON, &info), "succeeded outside a service\n");
            ok(GetLastError() == ERROR_SERVICE_NOT_IN_EXE, "error %lu\n", GetLastError());
        }

        test_runner(FALSE);
        test_runner(TRUE);
        CloseServiceHandle(scm_handle);
    }
    else
    {
        MultiByteToWideChar(CP_ACP, 0, argv[2], -1, service_nameW, _countof(service_nameW));
        StringCbPrintfW(named_pipe_name, sizeof(named_pipe_name), L"\\\\.\\pipe\\%ls_pipe", service_nameW);
        /* the restart scenario is the one with failure actions configured */
        {
            SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
            SC_HANDLE service = scm ? OpenServiceW(scm, service_nameW, SERVICE_QUERY_CONFIG) : NULL;
            DWORD needed = 0;

            if (service)
            {
                QueryServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, NULL, 0, &needed);
                if (needed != 0)
                {
                    LPBYTE buffer = HeapAlloc(GetProcessHeap(), 0, needed);

                    if (buffer && QueryServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, buffer, needed, &needed))
                        crash_first_instance = ((LPSERVICE_FAILURE_ACTIONSW)buffer)->cActions != 0;
                    HeapFree(GetProcessHeap(), 0, buffer);
                }
                CloseServiceHandle(service);
            }
            if (scm)
                CloseServiceHandle(scm);
        }
        service_process();
    }
}
