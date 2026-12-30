/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests that no WMI registration query reaches a stack before it has started
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <winuser.h>
#include <winreg.h>
#include <setupapi.h>
#include <newdev.h>

static const GUID TestClass = {0x4d36e97d, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
static const WCHAR HardwareIds[] = L"ROOT\\KMTESTWMISTART\0";
static const WCHAR ServiceKey[] = L"SYSTEM\\CurrentControlSet\\Services\\KmtestWmiStart";

/* Long enough for the WMI worker on a slow machine, short enough to fail a hung one */
#define WAIT_FOR_QUERY_MS 10000
#define POLL_MS 100

static BOOL ReadDword(PCWSTR Name, PDWORD Value)
{
    HKEY Key;
    DWORD Type = 0, Size = sizeof(*Value);
    LONG Error;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ServiceKey, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
        return FALSE;
    Error = RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)Value, &Size);
    RegCloseKey(Key);
    return Error == ERROR_SUCCESS && Type == REG_DWORD;
}

/*
 * A value the driver only writes when something happened. Absent means it
 * did not happen, which for the early flag is the result the test wants.
 */
static DWORD ReadFlag(PCWSTR Name)
{
    DWORD Value = 0;

    if (!ReadDword(Name, &Value))
        return 0;
    return Value;
}

static void ClearValues(void)
{
    HKEY Key;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ServiceKey, 0, KEY_SET_VALUE, &Key) != ERROR_SUCCESS)
        return;
    RegDeleteValueW(Key, L"RegisterStatus");
    RegDeleteValueW(Key, L"StackStarted");
    RegDeleteValueW(Key, L"RegInfoCount");
    RegDeleteValueW(Key, L"RegInfoBeforeStart");
    RegCloseKey(Key);
}

/*
 * Both the start and the query are asynchronous: the install call returns
 * before the device has finished starting, and with the order fixed the
 * query only goes out after that. Reading once right after the install
 * measures the race and not the behaviour, so poll.
 */
static DWORD WaitForValue(PCWSTR Name, DWORD Timeout)
{
    DWORD Waited, Value = 0;

    for (Waited = 0; Waited < Timeout; Waited += POLL_MS)
    {
        if (ReadDword(Name, &Value) && Value != 0)
            return Value;
        Sleep(POLL_MS);
    }
    ReadDword(Name, &Value);
    return Value;
}

START_TEST(WmiProviderStart)
{
    HDEVINFO Devices;
    SP_DEVINFO_DATA Device = { sizeof(Device) };
    WCHAR InfPath[MAX_PATH];
    PWSTR Filename;
    DWORD Length, Value = 0;
    BOOL Success, Reboot = FALSE, Registered = FALSE;

    Length = GetModuleFileNameW(NULL, InfPath, RTL_NUMBER_OF(InfPath));
    ok(Length != 0 && Length < RTL_NUMBER_OF(InfPath), "Cannot locate kmtest.exe: %lu\n", GetLastError());
    if (!Length || Length >= RTL_NUMBER_OF(InfPath))
        return;
    Filename = wcsrchr(InfPath, L'\\');
    if (!Filename || Filename - InfPath + RTL_NUMBER_OF(L"\\kmtest_wmistart.inf") > RTL_NUMBER_OF(InfPath))
    {
        ok(FALSE, "INF path is too long\n");
        return;
    }
    wcscpy(Filename + 1, L"kmtest_wmistart.inf");

    ClearValues();

    Devices = SetupDiCreateDeviceInfoList(&TestClass, NULL);
    ok(Devices != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList failed: %lu\n", GetLastError());
    if (Devices == INVALID_HANDLE_VALUE)
        return;
    Success = SetupDiCreateDeviceInfoW(Devices, L"KmtestWmiStart", &TestClass,
                                       L"Kmtest WMI registration order fixture", NULL,
                                       DICD_GENERATE_ID, &Device);
    ok(Success, "SetupDiCreateDeviceInfo failed: %lu\n", GetLastError());
    if (!Success)
        goto Cleanup;
    Success = SetupDiSetDeviceRegistryPropertyW(Devices, &Device, SPDRP_HARDWAREID,
                                                (const BYTE *)HardwareIds, sizeof(HardwareIds));
    ok(Success, "Setting hardware ID failed: %lu\n", GetLastError());
    if (!Success)
        goto Cleanup;
    Success = SetupDiCallClassInstaller(DIF_REGISTERDEVICE, Devices, &Device);
    ok(Success, "Registering test devnode failed: %lu\n", GetLastError());
    if (!Success)
        goto Cleanup;
    Registered = TRUE;

    Success = UpdateDriverForPlugAndPlayDevicesW(NULL, HardwareIds, InfPath,
                                                 INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE,
                                                 &Reboot);
    ok(Success, "Installing the fixture failed: %lu\n", GetLastError());
    if (!Success)
        goto Cleanup;

    /* The driver holds its own start open, so give it that long and more */
    Value = WaitForValue(L"StackStarted", WAIT_FOR_QUERY_MS);
    ok(Value == 1, "The fixture never finished starting (StackStarted %lu)\n", Value);
    if (Value != 1)
        goto Cleanup;

    Value = 0;
    ok(ReadDword(L"RegisterStatus", &Value), "The fixture never registered with WMI\n");
    ok_eq_hex(Value, 0UL);

    Value = WaitForValue(L"RegInfoCount", WAIT_FOR_QUERY_MS);
    ok(Value >= 1, "WMI never queried the registration of a started stack (count %lu)\n", Value);

    /*
     * The point of the test. A query that goes out without waiting for the
     * devnode arrives while the driver still runs its own start, which is
     * what bugchecked a real stack; one that waits cannot.
     */
    Value = ReadFlag(L"RegInfoBeforeStart");
    ok(Value == 0, "A WMI registration query reached the stack while it was still starting\n");

Cleanup:
    if (Registered)
    {
        Success = SetupDiCallClassInstaller(DIF_REMOVE, Devices, &Device);
        ok(Success, "Removing the test devnode failed: %lu\n", GetLastError());
    }
    Success = SetupDiDestroyDeviceInfoList(Devices);
    ok(Success, "SetupDiDestroyDeviceInfoList failed: %lu\n", GetLastError());
}
