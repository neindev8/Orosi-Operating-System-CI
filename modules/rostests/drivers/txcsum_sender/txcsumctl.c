/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Loads txcsum_sender.sys and asks it to send checksum-offload test frames
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winioctl.h>
#include <winsvc.h>
#include "txcsum_sender.h"

#define SERVICE_NAME L"txcsum_sender"

static
int
Load(
    _In_ PCWSTR Path)
{
    SC_HANDLE Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CREATE_SERVICE);
    SC_HANDLE Service;

    if (!Manager)
        return wprintf(L"OpenSCManager failed: %lu\n", GetLastError()), 1;
    Service = CreateServiceW(Manager, SERVICE_NAME, SERVICE_NAME, SERVICE_ALL_ACCESS, SERVICE_KERNEL_DRIVER,
                             SERVICE_DEMAND_START, SERVICE_ERROR_IGNORE, Path, NULL, NULL, NULL, NULL, NULL);
    if (!Service && GetLastError() == ERROR_SERVICE_EXISTS)
        Service = OpenServiceW(Manager, SERVICE_NAME, SERVICE_ALL_ACCESS);
    if (!Service)
        return wprintf(L"CreateService failed: %lu\n", GetLastError()), CloseServiceHandle(Manager), 1;
    if (!StartServiceW(Service, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        wprintf(L"StartService failed: %lu\n", GetLastError());
    else
        wprintf(L"loaded\n");
    CloseServiceHandle(Service);
    CloseServiceHandle(Manager);
    return 0;
}

static
int
Unload(VOID)
{
    SC_HANDLE Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE Service = Manager ? OpenServiceW(Manager, SERVICE_NAME, SERVICE_ALL_ACCESS) : NULL;
    SERVICE_STATUS Status;

    if (Service)
    {
        ControlService(Service, SERVICE_CONTROL_STOP, &Status);
        DeleteService(Service);
        CloseServiceHandle(Service);
    }
    if (Manager)
        CloseServiceHandle(Manager);
    wprintf(L"unloaded\n");
    return 0;
}

static
int
Send(
    _In_ int Argc,
    _In_reads_(Argc) wchar_t **Argv)
{
    TXCSUM_SEND_REQUEST Request = { TXCSUM_PROTO_TCP, TXCSUM_FIELD_PSEUDO, 0, 64, 1, 0, 1, 4 };
    TXCSUM_SEND_RESULT Result;
    HANDLE Device;
    DWORD Returned;
    int i;

    for (i = 2; i < Argc; i++)
    {
        if (!_wcsicmp(Argv[i], L"tcp")) Request.Protocol = TXCSUM_PROTO_TCP;
        else if (!_wcsicmp(Argv[i], L"udp")) Request.Protocol = TXCSUM_PROTO_UDP;
        else if (!_wcsicmp(Argv[i], L"v4")) Request.Family = 4;
        else if (!_wcsicmp(Argv[i], L"v6")) Request.Family = 6;
        else if (!_wcsicmp(Argv[i], L"zero")) Request.FieldMode = TXCSUM_FIELD_ZERO;
        else if (!_wcsicmp(Argv[i], L"pseudo")) Request.FieldMode = TXCSUM_FIELD_PSEUDO;
        else if (!_wcsicmp(Argv[i], L"final")) Request.FieldMode = TXCSUM_FIELD_FINAL;
        else if (!_wcsicmp(Argv[i], L"nooffload")) Request.Flags |= TXCSUM_FLAG_NO_OFFLOAD;
        else if (!_wcsicmp(Argv[i], L"offset0")) Request.Flags |= TXCSUM_FLAG_OFFSET_ZERO;
        else if (!_wcsnicmp(Argv[i], L"count=", 6)) Request.Count = wcstoul(Argv[i] + 6, NULL, 0);
        else if (!_wcsnicmp(Argv[i], L"payload=", 8)) Request.PayloadLength = wcstoul(Argv[i] + 8, NULL, 0);
        else if (!_wcsnicmp(Argv[i], L"tag=", 4)) Request.Tag = wcstoul(Argv[i] + 4, NULL, 0);
        else if (!_wcsnicmp(Argv[i], L"adapter=", 8)) Request.AdapterIndex = wcstoul(Argv[i] + 8, NULL, 0);
        else return wprintf(L"unknown argument %ls\n", Argv[i]), 2;
    }

    Device = CreateFileW(TXCSUM_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (Device == INVALID_HANDLE_VALUE)
        return wprintf(L"open failed: %lu\n", GetLastError()), 1;
    if (!DeviceIoControl(Device, IOCTL_TXCSUM_SEND, &Request, sizeof(Request), &Result, sizeof(Result), &Returned, NULL))
    {
        wprintf(L"ioctl failed: %lu\n", GetLastError());
        CloseHandle(Device);
        return 1;
    }
    CloseHandle(Device);
    wprintf(L"v%lu proto=%lu field=%lu flags=%#lx tag=%lu: bound=%lu completed=%lu failed=%lu status=%#lx info=%#lx stragglers=%lu\n",
            Request.Family, Request.Protocol, Request.FieldMode, Request.Flags, Request.Tag, Result.BoundAdapters,
            Result.Completed, Result.Failed, (ULONG)Result.FirstStatus, Result.InfoValue, Result.Stragglers);
    return (Result.Completed == Request.Count) ? 0 : 1;
}

int
wmain(
    _In_ int Argc,
    _In_reads_(Argc) wchar_t **Argv)
{
    if (Argc >= 3 && !_wcsicmp(Argv[1], L"load"))
        return Load(Argv[2]);
    if (Argc >= 2 && !_wcsicmp(Argv[1], L"unload"))
        return Unload();
    if (Argc >= 2 && !_wcsicmp(Argv[1], L"send"))
        return Send(Argc, Argv);
    wprintf(L"usage: txcsumctl load <path-to-sys> | unload |\n"
            L"       send [v4|v6] [tcp|udp] [zero|pseudo|final] [nooffload] [offset0] [count=N] [payload=N] [tag=N] [adapter=N]\n");
    return 2;
}
