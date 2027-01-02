/*
 * PROJECT:     LiberNT Remote Access Service
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Enumerate started modem devices for RAS clients
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <cfg.h>
#include <ras.h>
#include <raserror.h>
#include <initguid.h>
#include <devguid.h>

#define RAS_MODEM_LIMIT 256

static DWORD
ReadModemName(HDEVINFO Set, SP_DEVINFO_DATA *Device, WCHAR *Name)
{
    DWORD Type, Length, Error;
    DWORD Property = SPDRP_FRIENDLYNAME;
    DWORD Capacity = (RAS_MaxDeviceName + 1) * sizeof(WCHAR);

    while (!SetupDiGetDeviceRegistryPropertyW(Set, Device, Property, &Type,
                                               (BYTE *)Name, Capacity, &Length))
    {
        Error = GetLastError();
        if (Error == ERROR_INSUFFICIENT_BUFFER)
            return ERROR_DEVICENAME_TOO_LONG;
        if (Property == SPDRP_DEVICEDESC || (Error != ERROR_INVALID_DATA && Error != ERROR_FILE_NOT_FOUND))
            return Error;
        Property = SPDRP_DEVICEDESC;
    }
    if (Type != REG_SZ || Length > Capacity || Length < 2 * sizeof(WCHAR) ||
        Length % sizeof(WCHAR) || Name[Length / sizeof(WCHAR) - 1] ||
        wcslen(Name) + 1 != Length / sizeof(WCHAR))
        return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

static DWORD
EnumModems(void *Output, DWORD *Bytes, DWORD *Count, BOOL Ansi)
{
    DWORD Size = Ansi ? sizeof(RASDEVINFOA) : sizeof(RASDEVINFOW);
    DWORD Index, Capacity, Found = 0, Error = ERROR_SUCCESS;
    SP_DEVINFO_DATA Device = {0};
    HDEVINFO Set;
    BYTE *Buffer = NULL;

    if (!Bytes || !Count)
        return ERROR_INVALID_PARAMETER;
    if (Output && *Bytes && (*Bytes < sizeof(DWORD) || *(DWORD *)Output != Size))
        return ERROR_INVALID_SIZE;
    Capacity = Output ? min(*Bytes / Size, RAS_MODEM_LIMIT) : 0;
    Set = SetupDiGetClassDevsW(&GUID_DEVCLASS_MODEM, NULL, NULL, DIGCF_PRESENT);
    if (Set == INVALID_HANDLE_VALUE)
        return GetLastError();
    if (Capacity)
    {
        Buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Capacity * Size);
        if (!Buffer)
        {
            SetupDiDestroyDeviceInfoList(Set);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    Device.cbSize = sizeof(Device);
    for (Index = 0; ; Index++)
    {
        WCHAR Name[RAS_MaxDeviceName + 1];
        ULONG Status, Problem;
        CONFIGRET Result;

        if (!SetupDiEnumDeviceInfo(Set, Index, &Device))
        {
            Error = GetLastError();
            if (Error == ERROR_NO_MORE_ITEMS)
                Error = ERROR_SUCCESS;
            break;
        }
        if (Index >= RAS_MODEM_LIMIT)
        {
            Error = ERROR_BUFFER_OVERFLOW;
            break;
        }
        Result = CM_Get_DevNode_Status(&Status, &Problem, Device.DevInst, 0);
        if (Result == CR_NO_SUCH_DEVNODE)
            continue;
        if (Result != CR_SUCCESS)
        {
            Error = ERROR_GEN_FAILURE;
            break;
        }
        if (!(Status & DN_STARTED) || (Status & DN_HAS_PROBLEM))
            continue;
        /* A modem whose name cannot be read is left out; the others are
         * still listed */
        Error = ReadModemName(Set, &Device, Name);
        if (Error == ERROR_DEVICENAME_TOO_LONG || Error == ERROR_INVALID_DATA ||
            Error == ERROR_FILE_NOT_FOUND)
        {
            Error = ERROR_SUCCESS;
            continue;
        }
        if (Error)
            break;
        if (Found < Capacity && Ansi)
        {
            RASDEVINFOA *Entry = (RASDEVINFOA *)Buffer + Found;
            Entry->dwSize = Size;
            CopyMemory(Entry->szDeviceType, "modem", sizeof("modem"));
            if (!WideCharToMultiByte(CP_ACP, 0, Name, -1, Entry->szDeviceName,
                                     sizeof(Entry->szDeviceName), NULL, NULL))
            {
                Error = GetLastError();
                break;
            }
        }
        else if (Found < Capacity)
        {
            RASDEVINFOW *Entry = (RASDEVINFOW *)Buffer + Found;
            Entry->dwSize = Size;
            CopyMemory(Entry->szDeviceType, L"modem", sizeof(L"modem"));
            CopyMemory(Entry->szDeviceName, Name, (wcslen(Name) + 1) * sizeof(WCHAR));
        }
        Found++;
    }
    SetupDiDestroyDeviceInfoList(Set);
    if (!Error)
    {
        if (*Bytes || !Found)
            *Count = Found;
        *Bytes = Found * Size;
        if (Found > Capacity)
            Error = ERROR_BUFFER_TOO_SMALL;
        else if (Found)
            CopyMemory(Output, Buffer, *Bytes);
    }
    if (Buffer)
        HeapFree(GetProcessHeap(), 0, Buffer);
    return Error;
}

DWORD WINAPI
RasEnumDevicesA(LPRASDEVINFOA Devices, LPDWORD Bytes, LPDWORD Count)
{
    return EnumModems(Devices, Bytes, Count, TRUE);
}

DWORD WINAPI
RasEnumDevicesW(LPRASDEVINFOW Devices, LPDWORD Bytes, LPDWORD Count)
{
    return EnumModems(Devices, Bytes, Count, FALSE);
}
