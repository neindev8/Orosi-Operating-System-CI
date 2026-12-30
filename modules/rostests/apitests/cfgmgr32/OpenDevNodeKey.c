/*
 * PROJECT:     LiberNT api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests for CM_Open_DevNode_Key
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <cfgmgr32.h>
#include <strsafe.h>

/* The Net class, which every network adapter is in. Spelled out rather than
 * written as the string the node carries it as. */
#define TEST_CLASS_STRING L"{4D36E972-E325-11CE-BFC1-08002BE10318}"

/*
 * A devnode of this test's own, with an instance id no other run will have:
 * removing a devnode does not currently finish, so a fixed id would collide
 * with the node a previous run left behind and the test would measure that
 * instead.
 */
static BOOL
CreateTestDevNode(_Out_ PDEVINST DevInst, _Out_writes_(Length) PWSTR InstanceId, _In_ SIZE_T Length)
{
    DEVINST RootInst = 0;
    CONFIGRET cr;

    cr = CM_Locate_DevNodeW(&RootInst, (DEVINSTID_W)L"HTREE\\ROOT\\0", CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS)
    {
        skip("the root devnode could not be located: 0x%lx\n", cr);
        return FALSE;
    }

    StringCchPrintfW(InstanceId, Length, L"ROOT\\LIBERNTTESTKEY\\%08lX", GetTickCount());
    cr = CM_Create_DevNodeW(DevInst, InstanceId, RootInst, CM_CREATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS)
    {
        skip("the test devnode could not be created: 0x%lx\n", cr);
        return FALSE;
    }
    return TRUE;
}

/*
 * A device with no driver bound has no software key. Windows 11 26100,
 * measured on a devnode with no driver and no class, refuses both
 * dispositions with CR_NO_SUCH_REGISTRY_KEY: the key is absent, and saying a
 * value is absent instead would send the caller looking for the wrong thing.
 */
static void
TestNoDriverNoClass(void)
{
    WCHAR InstanceId[MAX_PATH];
    DEVINST DevInst = 0;
    HKEY Key = NULL;
    CONFIGRET cr;

    if (!CreateTestDevNode(&DevInst, InstanceId, ARRAYSIZE(InstanceId)))
        return;

    cr = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0, RegDisposition_OpenExisting,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_NO_SUCH_REGISTRY_KEY,
       "OpenExisting on a device with no driver returned 0x%lx, expected 0x%x\n",
       cr, CR_NO_SUCH_REGISTRY_KEY);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    Key = NULL;
    cr = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0, RegDisposition_OpenAlways,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_NO_SUCH_REGISTRY_KEY,
       "OpenAlways on a device with no class returned 0x%lx, expected 0x%x\n",
       cr, CR_NO_SUCH_REGISTRY_KEY);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    CM_Uninstall_DevNode(DevInst, 0);
}

/*
 * With a class and still no driver, the software key is allocated on demand.
 * Windows 11 26100, measured: the open disposition refuses until something
 * allocates; the create disposition returns a new empty key under the node's
 * class and records it on the node as Driver = "{class}\NNNN"; the open
 * disposition then finds that same key. Nothing binds a driver - the device
 * stays unstarted - and the access asked for is the access wanted on the key
 * that comes back, not a statement about the node.
 */
static void
TestAllocatedForAClass(void)
{
    WCHAR InstanceId[MAX_PATH];
    WCHAR DriverValue[MAX_PATH] = { 0 };
    WCHAR SecondDriver[MAX_PATH] = { 0 };
    ULONG SecondSize = sizeof(SecondDriver);
    WCHAR ClassPath[MAX_PATH];
    DEVINST DevInst = 0;
    ULONG DriverSize = sizeof(DriverValue);
    ULONG DriverType = 0;
    HKEY Key = NULL;
    CONFIGRET cr;

    if (!CreateTestDevNode(&DevInst, InstanceId, ARRAYSIZE(InstanceId)))
        return;

    /* The class as a device installation leaves it: the value under the
     * node, which is where the code under test reads it from. Setting it
     * through the property api would be a test of that api instead. */
    StringCchPrintfW(ClassPath, ARRAYSIZE(ClassPath),
                     L"SYSTEM\\CurrentControlSet\\Enum\\%s", InstanceId);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ClassPath, 0, KEY_SET_VALUE, &Key) != ERROR_SUCCESS)
    {
        skip("the test device's own key could not be opened\n");
        CM_Uninstall_DevNode(DevInst, 0);
        return;
    }
    RegSetValueExW(Key, L"ClassGuid", 0, REG_SZ, (const BYTE *)TEST_CLASS_STRING,
                   (DWORD)((wcslen(TEST_CLASS_STRING) + 1) * sizeof(WCHAR)));
    RegCloseKey(Key);
    Key = NULL;

    cr = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0, RegDisposition_OpenExisting,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_NO_SUCH_REGISTRY_KEY,
       "before anything was allocated, OpenExisting returned 0x%lx, expected 0x%x\n",
       cr, CR_NO_SUCH_REGISTRY_KEY);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    Key = NULL;
    cr = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0, RegDisposition_OpenAlways,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_SUCCESS, "OpenAlways on a device with a class returned 0x%lx\n", cr);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    cr = CM_Get_DevNode_Registry_PropertyW(DevInst, CM_DRP_DRIVER, &DriverType,
                                           DriverValue, &DriverSize, 0);
    ok(cr == CR_SUCCESS, "the node has no Driver value afterwards: 0x%lx\n", cr);
    if (cr == CR_SUCCESS)
    {
        trace("the node was given Driver '%S'\n", DriverValue);
        ok(!wcsnicmp(DriverValue, TEST_CLASS_STRING, wcslen(TEST_CLASS_STRING)),
           "Driver '%S' does not name the device's class\n", DriverValue);
        ok(wcslen(DriverValue) == wcslen(TEST_CLASS_STRING) + 5,
           "Driver '%S' is not a class followed by four digits\n", DriverValue);

        StringCchPrintfW(ClassPath, ARRAYSIZE(ClassPath),
                         L"SYSTEM\\CurrentControlSet\\Control\\Class\\%s", DriverValue);
        Key = NULL;
        ok(RegOpenKeyExW(HKEY_LOCAL_MACHINE, ClassPath, 0, KEY_READ, &Key) == ERROR_SUCCESS,
           "the key named by Driver does not exist: %S\n", ClassPath);
        if (Key != NULL)
            RegCloseKey(Key);
    }

    /* A caller that means to write into the key asks for write access, and
     * asking for it is not a reason to be refused the key. */
    Key = NULL;
    cr = CM_Open_DevNode_Key(DevInst, KEY_WRITE, 0, RegDisposition_OpenAlways,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_SUCCESS, "asking for write access alone returned 0x%lx\n", cr);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    /*
     * And a caller that only reads is still only a reader. Once the device
     * has a driver, serving this call needs nothing written, so asking to
     * create must not start requiring write access on the node itself: the
     * Enum tree belongs to the system, and a caller that cannot write there
     * would stop being served a key that is already there. This checks that
     * the call succeeds for a reader; it cannot by itself prove no write
     * access was asked for, which needs a token denied write on Enum.
     */
    Key = NULL;
    cr = CM_Open_DevNode_Key(DevInst, KEY_READ, 0, RegDisposition_OpenAlways,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_SUCCESS,
       "OpenAlways for a reader of an installed device returned 0x%lx\n", cr);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    /* Allocating twice would mean the second call did not see the first
     * call's Driver value, and the device would have two keys and name one. */
    cr = CM_Get_DevNode_Registry_PropertyW(DevInst, CM_DRP_DRIVER, &DriverType,
                                           SecondDriver, &SecondSize, 0);
    ok(cr == CR_SUCCESS && !wcscmp(SecondDriver, DriverValue),
       "the Driver value changed under a second create: '%S' then '%S'\n",
       DriverValue, SecondDriver);

    /* Having been allocated, it is there to be opened. */
    Key = NULL;
    cr = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0, RegDisposition_OpenExisting,
                             &Key, CM_REGISTRY_SOFTWARE);
    ok(cr == CR_SUCCESS, "after the allocation, OpenExisting returned 0x%lx\n", cr);
    if (cr == CR_SUCCESS && Key != NULL)
        RegCloseKey(Key);

    /* The key this test caused to exist is this test's to remove. */
    if (DriverValue[0] != L'\0')
    {
        StringCchPrintfW(ClassPath, ARRAYSIZE(ClassPath),
                         L"SYSTEM\\CurrentControlSet\\Control\\Class\\%s", DriverValue);
        RegDeleteKeyW(HKEY_LOCAL_MACHINE, ClassPath);
    }
    CM_Uninstall_DevNode(DevInst, 0);
}

START_TEST(OpenDevNodeKey)
{
    TestNoDriverNoClass();
    TestAllocatedForAClass();
}
