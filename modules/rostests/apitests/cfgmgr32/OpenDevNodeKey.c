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

START_TEST(OpenDevNodeKey)
{
    TestNoDriverNoClass();
}
