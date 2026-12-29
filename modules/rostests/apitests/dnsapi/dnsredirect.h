/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Points the DNS Client at a resolver on 127.0.0.1 the way Windows honours it:
 *              SetInterfaceDnsSettings on an up adapter (the global NameServer value is ignored there)
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#ifndef DNSREDIRECT_H
#define DNSREDIRECT_H

#include <iphlpapi.h>
#include <winreg.h>
#include <wchar.h>

typedef struct _REDIRECT_SETTINGS
{
    ULONG Version;
    ULONG64 Flags;
    PWSTR Domain;
    PWSTR NameServer;
    PWSTR SearchList;
    ULONG RegistrationEnabled;
    ULONG RegisterAdapterName;
    ULONG EnableLLMNR;
    ULONG QueryAdapterName;
    PWSTR ProfileNameServer;
} REDIRECT_SETTINGS;

typedef DWORD (WINAPI *PFN_SETIFDNS)(GUID, const REDIRECT_SETTINGS *);

static GUID g_RedirectGuid;
static WCHAR g_RedirectOld[256];
static BOOL g_RedirectActive;

static DWORD
RedirectSet(PCWSTR Servers)
{
    PFN_SETIFDNS Set = (PFN_SETIFDNS)GetProcAddress(GetModuleHandleW(L"iphlpapi.dll"), "SetInterfaceDnsSettings");
    REDIRECT_SETTINGS Settings;

    if (!Set)
        return ERROR_PROC_NOT_FOUND;
    ZeroMemory(&Settings, sizeof(Settings));
    Settings.Version = 1;
    Settings.Flags = 2; /* DNS_SETTING_NAMESERVER */
    Settings.NameServer = (PWSTR)Servers;
    return Set(g_RedirectGuid, &Settings);
}

/* The statically configured servers of the interface, so that the redirect can be undone. */
static VOID
RedirectReadOld(PCWSTR GuidString)
{
    WCHAR Path[160];
    DWORD Size = sizeof(g_RedirectOld) - sizeof(WCHAR);
    HKEY Key;

    g_RedirectOld[0] = 0;
    wsprintfW(Path, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\%s", GuidString);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
        return;
    if (RegQueryValueExW(Key, L"NameServer", NULL, NULL, (PBYTE)g_RedirectOld, &Size) != ERROR_SUCCESS)
        g_RedirectOld[0] = 0;
    RegCloseKey(Key);
}

/* Redirects the first up, non-loopback adapter to 127.0.0.1. Returns ERROR_SUCCESS or the error. */
static DWORD
RedirectStart(VOID)
{
    PIP_ADAPTER_ADDRESSES List, Adapter;
    ULONG Size = 16384;
    WCHAR GuidString[64];
    DWORD Error;

    List = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!List)
        return ERROR_OUTOFMEMORY;
    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, NULL, List, &Size);
    if (Error == ERROR_BUFFER_OVERFLOW)
    {
        HeapFree(GetProcessHeap(), 0, List);
        List = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!List)
            return ERROR_OUTOFMEMORY;
        Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, NULL, List, &Size);
    }
    if (Error != ERROR_SUCCESS)
    {
        HeapFree(GetProcessHeap(), 0, List);
        return Error;
    }
    for (Adapter = List; Adapter; Adapter = Adapter->Next)
    {
        if (Adapter->OperStatus == IfOperStatusUp && Adapter->IfType != IF_TYPE_SOFTWARE_LOOPBACK)
            break;
    }
    if (!Adapter)
    {
        HeapFree(GetProcessHeap(), 0, List);
        return ERROR_NOT_FOUND;
    }
    MultiByteToWideChar(CP_ACP, 0, Adapter->AdapterName, -1, GuidString, ARRAYSIZE(GuidString));
    HeapFree(GetProcessHeap(), 0, List);
    if (FAILED(CLSIDFromString(GuidString, &g_RedirectGuid)))
        return ERROR_INVALID_PARAMETER;

    RedirectReadOld(GuidString);
    Error = RedirectSet(L"127.0.0.1");
    g_RedirectActive = (Error == ERROR_SUCCESS);
    return Error;
}

static VOID
RedirectStop(VOID)
{
    if (!g_RedirectActive)
        return;
    RedirectSet(g_RedirectOld);
    g_RedirectActive = FALSE;
}

#endif
