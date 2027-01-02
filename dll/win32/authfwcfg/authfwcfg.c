/*
 * PROJECT:     LiberNT
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     netsh helper for the Windows Firewall: the advfirewall context
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

/* The profile state is read and written through INetFwPolicy2 (hnetcfg), so netsh shows and
   changes the same policy that the firewall service applies. */

#define WIN32_NO_STATUS
#define COBJMACROS
#include <windows.h>
#include <winioctl.h>
#include <drivers/wfp/wfpioctl.h>
#include <ole2.h>
#include <netfw.h>
#include <netsh.h>
#include <initguid.h>

#define NDEBUG
#include <debug.h>

#include "resource.h"

/* {7D3E9F52-6B0A-4C3E-9C1D-4E8B2A6F5D10} */
DEFINE_GUID(GUID_AUTHFWCFG, 0x7d3e9f52, 0x6b0a, 0x4c3e, 0x9c, 0x1d, 0x4e, 0x8b, 0x2a, 0x6f, 0x5d, 0x10);

static HINSTANCE hDllInstance;

static UINT
EnforcementMessage(VOID)
{
    DWORD mode, bytes;
    BOOL ok;
    HANDLE engine = CreateFileW(WFP_ENGINE_WIN32_NAME, GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                OPEN_EXISTING, 0, NULL);
    if (engine == INVALID_HANDLE_VALUE)
        return IDS_MODE_UNKNOWN;

    ok = DeviceIoControl(engine, IOCTL_WFP_GET_MODE, NULL, 0,
                         &mode, sizeof(mode), &bytes, NULL);
    CloseHandle(engine);
    if (!ok || bytes != sizeof(mode))
        return IDS_MODE_UNKNOWN;
    switch (mode)
    {
        case WfpModeOn: return IDS_MODE_ON;
        case WfpModeOff: return IDS_MODE_OFF;
        default: return IDS_MODE_UNKNOWN;
    }
}

static FN_HANDLE_CMD ShowProfile;
static FN_HANDLE_CMD SetProfile;

static
CMD_ENTRY
ShowCommands[] =
{
    {L"allprofiles", ShowProfile, IDS_HLP_SHOW_ALLPROFILES, IDS_HLP_SHOW_ALLPROFILES_EX, 0},
    {L"currentprofile", ShowProfile, IDS_HLP_SHOW_CURRENTPROFILE, IDS_HLP_SHOW_CURRENTPROFILE_EX, 0},
    {L"domainprofile", ShowProfile, IDS_HLP_SHOW_DOMAINPROFILE, IDS_HLP_SHOW_DOMAINPROFILE_EX, 0},
    {L"privateprofile", ShowProfile, IDS_HLP_SHOW_PRIVATEPROFILE, IDS_HLP_SHOW_PRIVATEPROFILE_EX, 0},
    {L"publicprofile", ShowProfile, IDS_HLP_SHOW_PUBLICPROFILE, IDS_HLP_SHOW_PUBLICPROFILE_EX, 0},
};

static
CMD_ENTRY
SetCommands[] =
{
    {L"allprofiles", SetProfile, IDS_HLP_SET_ALLPROFILES, IDS_HLP_SET_ALLPROFILES_EX, 0},
    {L"currentprofile", SetProfile, IDS_HLP_SET_CURRENTPROFILE, IDS_HLP_SET_CURRENTPROFILE_EX, 0},
    {L"domainprofile", SetProfile, IDS_HLP_SET_DOMAINPROFILE, IDS_HLP_SET_DOMAINPROFILE_EX, 0},
    {L"privateprofile", SetProfile, IDS_HLP_SET_PRIVATEPROFILE, IDS_HLP_SET_PRIVATEPROFILE_EX, 0},
    {L"publicprofile", SetProfile, IDS_HLP_SET_PUBLICPROFILE, IDS_HLP_SET_PUBLICPROFILE_EX, 0},
};

static
CMD_GROUP_ENTRY
AdvFirewallGroups[] =
{
    {L"set", IDS_HLP_SET, ARRAYSIZE(SetCommands), 0, SetCommands, NULL},
    {L"show", IDS_HLP_SHOW, ARRAYSIZE(ShowCommands), 0, ShowCommands, NULL},
};

static const struct
{
    NET_FW_PROFILE_TYPE2 Type;
    UINT NameId;
} Profiles[] =
{
    { NET_FW_PROFILE2_DOMAIN, IDS_DOMAIN },
    { NET_FW_PROFILE2_PRIVATE, IDS_PRIVATE },
    { NET_FW_PROFILE2_PUBLIC, IDS_PUBLIC },
};

static
DWORD
ErrorFromHresult(
    _In_ HRESULT hr)
{
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32)
        return HRESULT_CODE(hr);
    return (DWORD)hr;
}

static
DWORD
OpenPolicy(
    _Out_ INetFwPolicy2 **Policy)
{
    HRESULT hr;

    *Policy = NULL;
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr))
        return ErrorFromHresult(hr);

    hr = CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER, &IID_INetFwPolicy2, (void **)Policy);
    if (FAILED(hr))
    {
        DPRINT1("NetFwPolicy2: 0x%lx\n", hr);
        CoUninitialize();
        return ErrorFromHresult(hr);
    }
    return ERROR_SUCCESS;
}

static
VOID
ClosePolicy(
    _In_ INetFwPolicy2 *Policy)
{
    INetFwPolicy2_Release(Policy);
    CoUninitialize();
}

/* The profiles a command names: the token before its arguments */
static
DWORD
ProfileMask(
    _In_ INetFwPolicy2 *Policy,
    _In_ PCWSTR Token,
    _Out_ LONG *Mask)
{
    HRESULT hr;

    if (_wcsicmp(Token, L"allprofiles") == 0)
        *Mask = NET_FW_PROFILE2_DOMAIN | NET_FW_PROFILE2_PRIVATE | NET_FW_PROFILE2_PUBLIC;
    else if (_wcsicmp(Token, L"domainprofile") == 0)
        *Mask = NET_FW_PROFILE2_DOMAIN;
    else if (_wcsicmp(Token, L"privateprofile") == 0)
        *Mask = NET_FW_PROFILE2_PRIVATE;
    else if (_wcsicmp(Token, L"publicprofile") == 0)
        *Mask = NET_FW_PROFILE2_PUBLIC;
    else if (_wcsicmp(Token, L"currentprofile") == 0)
    {
        hr = INetFwPolicy2_get_CurrentProfileTypes(Policy, Mask);
        if (FAILED(hr))
            return ErrorFromHresult(hr);
    }
    else
        return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}

static
DWORD
WINAPI
ShowProfile(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    VARIANT_BOOL Enabled[ARRAYSIZE(Profiles)];
    WCHAR Name[32], State[8];
    INetFwPolicy2 *Policy;
    DWORD Error, i;
    LONG Mask;
    HRESULT hr;

    /* the state is the one setting this helper shows */
    if (dwCurrentIndex == 0 || dwArgCount != dwCurrentIndex + 1 || _wcsicmp(argv[dwCurrentIndex], L"state") != 0)
        return ERROR_SHOW_USAGE;

    Error = OpenPolicy(&Policy);
    if (Error != ERROR_SUCCESS)
        return Error;

    Error = ProfileMask(Policy, argv[dwCurrentIndex - 1], &Mask);
    for (i = 0; Error == ERROR_SUCCESS && i < ARRAYSIZE(Profiles); i++)
    {
        if (Mask & Profiles[i].Type)
        {
            hr = INetFwPolicy2_get_FirewallEnabled(Policy, Profiles[i].Type, &Enabled[i]);
            if (FAILED(hr))
                Error = ErrorFromHresult(hr);
        }
    }
    ClosePolicy(Policy);
    if (Error != ERROR_SUCCESS)
        return Error;

    for (i = 0; i < ARRAYSIZE(Profiles); i++)
    {
        if (!(Mask & Profiles[i].Type))
            continue;
        LoadStringW(hDllInstance, Profiles[i].NameId, Name, ARRAYSIZE(Name));
        LoadStringW(hDllInstance, Enabled[i] ? IDS_ON : IDS_OFF, State, ARRAYSIZE(State));
        PrintMessageFromModule(hDllInstance, IDS_PROFILE_HEADER, Name);
        PrintMessageFromModule(hDllInstance, IDS_STATE, State);
    }
    PrintMessageFromModule(hDllInstance, EnforcementMessage());
    PrintMessageFromModule(hDllInstance, IDS_OK);
    return ERROR_SUCCESS;
}

static
DWORD
WINAPI
SetProfile(
    LPCWSTR pwszMachine,
    LPWSTR *argv,
    DWORD dwCurrentIndex,
    DWORD dwArgCount,
    DWORD dwFlags,
    LPCVOID pvData,
    BOOL *pbDone)
{
    INetFwPolicy2 *Policy;
    VARIANT_BOOL Enable;
    DWORD Error, i;
    LONG Mask;
    HRESULT hr;

    if (dwCurrentIndex == 0 || dwArgCount != dwCurrentIndex + 2 || _wcsicmp(argv[dwCurrentIndex], L"state") != 0)
        return ERROR_SHOW_USAGE;
    if (_wcsicmp(argv[dwCurrentIndex + 1], L"on") == 0)
        Enable = VARIANT_TRUE;
    else if (_wcsicmp(argv[dwCurrentIndex + 1], L"off") == 0)
        Enable = VARIANT_FALSE;
    else
        return ERROR_SHOW_USAGE;

    Error = OpenPolicy(&Policy);
    if (Error != ERROR_SUCCESS)
        return Error;

    Error = ProfileMask(Policy, argv[dwCurrentIndex - 1], &Mask);
    for (i = 0; Error == ERROR_SUCCESS && i < ARRAYSIZE(Profiles); i++)
    {
        if (Mask & Profiles[i].Type)
        {
            hr = INetFwPolicy2_put_FirewallEnabled(Policy, Profiles[i].Type, Enable);
            if (FAILED(hr))
                Error = ErrorFromHresult(hr);
        }
    }
    ClosePolicy(Policy);
    if (Error != ERROR_SUCCESS)
        return Error;

    PrintMessageFromModule(hDllInstance, EnforcementMessage());
    PrintMessageFromModule(hDllInstance, IDS_OK);
    return ERROR_SUCCESS;
}

static
DWORD
WINAPI
AdvFirewallStart(
    _In_ const GUID *pguidParent,
    _In_ DWORD dwVersion)
{
    NS_CONTEXT_ATTRIBUTES ContextAttributes;

    ZeroMemory(&ContextAttributes, sizeof(ContextAttributes));
    ContextAttributes.dwVersion = 1;
    ContextAttributes.pwszContext = L"advfirewall";
    ContextAttributes.guidHelper = GUID_AUTHFWCFG;
    ContextAttributes.ulNumTopCmds = 0;
    ContextAttributes.pTopCmds = NULL;
    ContextAttributes.ulNumGroups = ARRAYSIZE(AdvFirewallGroups);
    ContextAttributes.pCmdGroups = AdvFirewallGroups;

    return RegisterContext(&ContextAttributes);
}

DWORD
WINAPI
InitHelperDll(
    _In_ DWORD dwNetshVersion,
    _Out_ PVOID pReserved)
{
    NS_HELPER_ATTRIBUTES HelperAttributes;

    ZeroMemory(&HelperAttributes, sizeof(HelperAttributes));
    HelperAttributes.dwVersion = 1;
    HelperAttributes.guidHelper = GUID_AUTHFWCFG;
    HelperAttributes.pfnStart = AdvFirewallStart;
    HelperAttributes.pfnStop = NULL;

    return RegisterHelper(NULL, &HelperAttributes);
}

BOOL
WINAPI
DllMain(
    _In_ HINSTANCE hinstDLL,
    _In_ DWORD dwReason,
    _In_ LPVOID lpvReserved)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        hDllInstance = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}
