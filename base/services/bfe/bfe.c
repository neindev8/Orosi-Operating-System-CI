/*
 * PROJECT:     LiberNT Base Filtering Engine (BFE)
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        base/services/bfe/bfe.c
 * PURPOSE:     Bind the SCM service lifecycle to a privileged WFP owner handle.
 *
 * COPYRIGHT:   Copyright 2026 dev-nt6-1 branch contributors.
 */

#include <windows.h>
#include <winsvc.h>
#include <winioctl.h>
#include <drivers/wfp/wfpioctl.h>

#define BFE_SERVICE_NAMEW L"BFE"

static SERVICE_STATUS_HANDLE g_BfeStatusHandle = NULL;
static SERVICE_STATUS        g_BfeStatus;
static HANDLE                g_BfeStopEvent = NULL;

static BOOL
BfeReportStatus(DWORD State, DWORD ExitCode, DWORD WaitHint)
{
    static DWORD checkPoint = 1;

    g_BfeStatus.dwCurrentState = State;
    g_BfeStatus.dwWin32ExitCode = ExitCode;
    g_BfeStatus.dwWaitHint = WaitHint;

    g_BfeStatus.dwControlsAccepted = State == SERVICE_RUNNING ?
        SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;

    if (State == SERVICE_RUNNING || State == SERVICE_STOPPED)
        g_BfeStatus.dwCheckPoint = 0;
    else
        g_BfeStatus.dwCheckPoint = checkPoint++;

    return SetServiceStatus(g_BfeStatusHandle, &g_BfeStatus);
}

static DWORD WINAPI
BfeControlHandler(DWORD Control, DWORD EventType, LPVOID EventData, LPVOID Ctx)
{
    (void)EventType; (void)EventData; (void)Ctx;

    switch (Control)
    {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            if (!SetEvent(g_BfeStopEvent))
                return GetLastError();
            return NO_ERROR;

        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;

        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static DWORD
BfeRun(HANDLE Engine)
{
    WFP_IOCTL_OPEN Open = {0};
    DWORD Bytes, Wait;
    ULONG Mode;
    BOOL Starting = TRUE;

    if (!DeviceIoControl(Engine, IOCTL_WFP_BFE_CLAIM, NULL, 0, NULL, 0, &Bytes, NULL) ||
        !DeviceIoControl(Engine, IOCTL_WFP_OPEN, &Open, sizeof(Open), NULL, 0, &Bytes, NULL))
        return GetLastError();

    for (;;)
    {
        if (!DeviceIoControl(Engine, IOCTL_WFP_GET_MODE, NULL, 0, &Mode, sizeof(Mode), &Bytes, NULL))
            return GetLastError();
        if (Bytes != sizeof(Mode) || (Mode != WfpModeOff && Mode != WfpModeOn))
            return ERROR_INVALID_DATA;

        if (Starting)
        {
            if (!DeviceIoControl(Engine, IOCTL_WFP_BFE_READY, NULL, 0, NULL, 0, &Bytes, NULL))
                return GetLastError();
            if (!BfeReportStatus(SERVICE_RUNNING, NO_ERROR, 0))
                return GetLastError();
            Starting = FALSE;
        }

        Wait = WaitForSingleObject(g_BfeStopEvent, 30000);
        if (Wait == WAIT_OBJECT_0)
            return ERROR_SUCCESS;
        if (Wait != WAIT_TIMEOUT)
            return Wait == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
    }
}

static VOID WINAPI
BfeServiceMain(DWORD Argc, LPWSTR* Argv)
{
    HANDLE Engine;
    DWORD Error;

    (void)Argc; (void)Argv;

    g_BfeStatusHandle = RegisterServiceCtrlHandlerExW(
        BFE_SERVICE_NAMEW, BfeControlHandler, NULL);
    if (g_BfeStatusHandle == NULL)
        return;

    g_BfeStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_BfeStatus.dwServiceSpecificExitCode = 0;

    BfeReportStatus(SERVICE_START_PENDING, NO_ERROR, 3000);

    g_BfeStopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_BfeStopEvent == NULL)
    {
        BfeReportStatus(SERVICE_STOPPED, GetLastError(), 0);
        return;
    }

    Engine = CreateFileW(WFP_ENGINE_WIN32_NAME, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    if (Engine == INVALID_HANDLE_VALUE)
        Error = GetLastError();
    else
    {
        Error = BfeRun(Engine);
        if (g_BfeStatus.dwCurrentState == SERVICE_RUNNING)
            BfeReportStatus(SERVICE_STOP_PENDING, NO_ERROR, 1000);
        CloseHandle(Engine);
    }

    CloseHandle(g_BfeStopEvent);
    g_BfeStopEvent = NULL;

    BfeReportStatus(SERVICE_STOPPED, Error, 0);
}

int wmain(int argc, wchar_t* argv[])
{
    SERVICE_TABLE_ENTRYW dispatchTable[] = {
        { (LPWSTR)BFE_SERVICE_NAMEW, BfeServiceMain },
        { NULL, NULL }
    };

    (void)argc; (void)argv;

    if (!StartServiceCtrlDispatcherW(dispatchTable))
        return (int)GetLastError();

    return 0;
}

/* EOF */
