/*
 * PROJECT:     Orosi unit tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test for the 32-bit classes key an upgrade merges into the shared one
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <wingdi.h>
#include <winuser.h>
#include <setupapi.h>

#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/rtlfuncs.h>

#include <setuplib.h>

#define TEST_KEY L"Software\\OrosiMergeWow64Classes"

extern HANDLE ProcessHeap;

static void SetText(HKEY Root, PCWSTR Key, PCWSTR Name, PCWSTR Text)
{
    LONG Error = RegSetKeyValueW(Root, Key, Name, REG_SZ, Text, (lstrlenW(Text) + 1) * sizeof(WCHAR));
    ok(Error == ERROR_SUCCESS, "%ls: error %ld\n", Key, Error);
}

static void CheckText(HKEY Root, PCWSTR Key, PCWSTR Name, PCWSTR Expected)
{
    WCHAR Text[64] = L"";
    DWORD Size = sizeof(Text);
    LONG Error = RegGetValueW(Root, Key, Name, RRF_RT_REG_SZ, NULL, Text, &Size);
    ok(Error == ERROR_SUCCESS, "%ls: error %ld\n", Key, Error);
    ok(!lstrcmpW(Text, Expected), "%ls: got '%ls', expected '%ls'\n", Key, Text, Expected);
}

static BOOL KeyExists(HKEY Root, PCWSTR Key)
{
    HKEY Handle;
    if (RegOpenKeyExW(Root, Key, 0, KEY_READ, &Handle) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(Handle);
    return TRUE;
}

START_TEST(RegMergeWow64Classes)
{
    HKEY Root, Key;
    LONG Error;

    if (!ProcessHeap)
        ProcessHeap = GetProcessHeap();

    RegDeleteTreeW(HKEY_CURRENT_USER, TEST_KEY);
    Error = RegCreateKeyExW(HKEY_CURRENT_USER, TEST_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Root, NULL);
    ok(Error == ERROR_SUCCESS, "error %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    ok(RegMergeWow64Classes(Root), "no key at all must succeed\n");

    SetText(Root, L"SOFTWARE\\Classes\\Both.App", NULL, L"new");
    SetText(Root, L"SOFTWARE\\Classes\\Wow6432Node\\CLSID\\{1}", NULL, L"new");
    SetText(Root, L"SOFTWARE\\Wow6432Node\\Vendor", L"Kept", L"yes");
    Error = RegCreateKeyExW(Root, L"SOFTWARE\\Wow6432Node\\Classes", 0, NULL, 0, KEY_READ, NULL, &Key, NULL);
    ok(Error == ERROR_SUCCESS, "error %ld\n", Error);
    RegCloseKey(Key);

    ok(RegMergeWow64Classes(Root), "empty key: failed\n");
    ok(!KeyExists(Root, L"SOFTWARE\\Wow6432Node\\Classes"), "the empty key is still there\n");

    SetText(Root, L"SOFTWARE\\Wow6432Node\\Classes\\Both.App", NULL, L"old");
    SetText(Root, L"SOFTWARE\\Wow6432Node\\Classes\\Both.App", L"Extra", L"old");
    SetText(Root, L"SOFTWARE\\Wow6432Node\\Classes\\Old.App\\CLSID", NULL, L"{2}");
    SetText(Root, L"SOFTWARE\\Wow6432Node\\Classes\\clsid\\{1}", NULL, L"old");
    SetText(Root, L"SOFTWARE\\Wow6432Node\\Classes\\clsid\\{2}\\InprocServer32", NULL, L"old.dll");
    SetText(Root, L"SOFTWARE\\Wow6432Node\\Classes\\CLSIDs", NULL, L"shared");

    ok(RegMergeWow64Classes(Root), "filled key: failed\n");
    ok(!KeyExists(Root, L"SOFTWARE\\Wow6432Node\\Classes"), "the filled key is still there\n");
    CheckText(Root, L"SOFTWARE\\Classes\\Both.App", NULL, L"new");
    CheckText(Root, L"SOFTWARE\\Classes\\Both.App", L"Extra", L"old");
    CheckText(Root, L"SOFTWARE\\Classes\\Old.App\\CLSID", NULL, L"{2}");
    CheckText(Root, L"SOFTWARE\\Classes\\CLSIDs", NULL, L"shared");
    CheckText(Root, L"SOFTWARE\\Classes\\Wow6432Node\\CLSID\\{1}", NULL, L"new");
    CheckText(Root, L"SOFTWARE\\Classes\\Wow6432Node\\CLSID\\{2}\\InprocServer32", NULL, L"old.dll");
    ok(!KeyExists(Root, L"SOFTWARE\\Classes\\CLSID"), "a 32-bit class went to the 64-bit classes\n");
    CheckText(Root, L"SOFTWARE\\Wow6432Node\\Vendor", L"Kept", L"yes");

    RegCloseKey(Root);
    RegDeleteTreeW(HKEY_CURRENT_USER, TEST_KEY);
}
