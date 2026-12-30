/*
 * PROJECT:     LiberNT api tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test for SwDeviceCreate and SwDeviceClose
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <cfgmgr32.h>
#include <swdevice.h>
#include <strsafe.h>
#include <pseh/pseh2.h>

/*
 * A software device is how a driver with no hardware behind it gets a node in
 * the device tree: the caller names an enumerator and a hardware ID, and the
 * PnP manager matches a driver to the node it creates. Code that creates a
 * virtual network adapter does this and then waits for the callback before it
 * touches the adapter, so a SwDeviceCreate that does nothing strands the
 * caller rather than failing it.
 *
 * The API is resolved at run time by its callers, so these tests do the same:
 * the point is what cfgmgr32 exports, not what this binary links against.
 */

typedef HRESULT (WINAPI *PFN_SW_DEVICE_CREATE)(PCWSTR, PCWSTR,
    const SW_DEVICE_CREATE_INFO *, ULONG, const DEVPROPERTY *,
    SW_DEVICE_CREATE_CALLBACK, PVOID, PHSWDEVICE);
typedef VOID (WINAPI *PFN_SW_DEVICE_CLOSE)(HSWDEVICE);

static PFN_SW_DEVICE_CREATE pSwDeviceCreate;
static PFN_SW_DEVICE_CLOSE pSwDeviceClose;

/*
 * An unimplemented entry point raises a noncontinuable exception instead of
 * returning a status, so calling one bare would end this process rather than
 * fail a check. These wrappers turn that into an ordinary failure, which is
 * what makes the red state of this test readable.
 */
static
HRESULT
SafeCreate(
    _In_ PCWSTR Enumerator,
    _In_ PCWSTR Parent,
    _In_ const SW_DEVICE_CREATE_INFO *CreateInfo,
    _In_ ULONG PropertyCount,
    _In_opt_ const DEVPROPERTY *Properties,
    _In_ SW_DEVICE_CREATE_CALLBACK Callback,
    _In_opt_ PVOID Context,
    _Out_opt_ PHSWDEVICE SwDevice)
{
    HRESULT hr;

    _SEH2_TRY
    {
        hr = pSwDeviceCreate(Enumerator, Parent, CreateInfo, PropertyCount,
                             Properties, Callback, Context, SwDevice);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        ok(0, "SwDeviceCreate raised 0x%08lx instead of returning; it is not "
              "implemented\n", (DWORD)_SEH2_GetExceptionCode());
        hr = E_NOTIMPL;
    }
    _SEH2_END;

    return hr;
}

static
VOID
SafeClose(
    _In_ HSWDEVICE SwDevice)
{
    _SEH2_TRY
    {
        pSwDeviceClose(SwDevice);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        ok(0, "SwDeviceClose raised 0x%08lx instead of returning; it is not "
              "implemented\n", (DWORD)_SEH2_GetExceptionCode());
    }
    _SEH2_END;
}

/* DEVPKEY_Device_ClassGuid, spelled out rather than pulled in with
 * devpkey.h and INITGUID, which would define every key in that header in
 * this object for the sake of one. */
#define TEST_NET_CLASS_STRING L"{4D36E972-E325-11CE-BFC1-08002BE10318}\\"

static const DEVPROPKEY TestClassGuidKey =
{
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 10
};

/* A key of this test's own: setting a real one could collide with a property
 * the system itself maintains. */
static const DEVPROPKEY TestPropertyKey =
{
    { 0x6a2b1c3d, 0x4e5f, 0x4a7b, { 0x8c, 0x9d, 0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5 } }, 2
};
#define TEST_PROPERTY_VALUE L"software device property round trip"

#define TEST_ENUMERATOR L"LiberNTTestSwEnum"
#define TEST_INSTANCE   L"LiberNTTestSwDevice1"
#define TEST_INSTANCE_NODRIVER L"LiberNTTestSwDevice2"
#define TEST_INSTANCE_PLAIN L"LiberNTTestSwDevice3"
#define TEST_HWID       L"LiberNTTestSwHardwareId\0"

static HANDLE CallbackDone;
static HRESULT CallbackResult = E_UNEXPECTED;
static WCHAR CallbackInstanceId[MAX_DEVICE_ID_LEN];
static PVOID CallbackContext;
static LONG CallbackCount;
static DWORD CallbackThreadId;

/*
 * Waits for a device to leave the live tree. Removal is asynchronous - about
 * 1.5 seconds on Windows 11 26100 - so a single lookup right after closing
 * reads the same as a removal that never happened, which is how both this
 * suite and another one came to report a defect that was really a timing bug.
 */
static CONFIGRET WaitForDeviceGone(_In_ PCWSTR InstanceId, _In_ ULONG TimeoutMs)
{
    ULONG Waited;
    CONFIGRET cr;
    DEVINST DevInst;

    for (Waited = 0;; Waited += 100)
    {
        DevInst = 0;
        cr = CM_Locate_DevNodeW(&DevInst, (DEVINSTID_W)InstanceId,
                                CM_LOCATE_DEVNODE_NORMAL);
        if (cr != CR_SUCCESS || Waited >= TimeoutMs)
            break;
        Sleep(100);
    }

    trace("the device stopped being present after about %lu ms (0x%lx)\n",
          Waited, cr);
    return cr;
}
static LONG CallbackHadRunOnReturn;

static
VOID
CALLBACK
CreationCallback(
    _In_ HSWDEVICE hSwDevice,
    _In_ HRESULT CreateResult,
    _In_opt_ PVOID pContext,
    _In_opt_ PCWSTR pszDeviceInstanceId)
{
    UNREFERENCED_PARAMETER(hSwDevice);

    InterlockedIncrement(&CallbackCount);
    CallbackThreadId = GetCurrentThreadId();
    CallbackResult = CreateResult;
    CallbackContext = pContext;
    CallbackInstanceId[0] = UNICODE_NULL;
    if (pszDeviceInstanceId != NULL)
    {
        StringCchCopyW(CallbackInstanceId, MAX_DEVICE_ID_LEN, pszDeviceInstanceId);
    }
    SetEvent(CallbackDone);
}

/*
 * Closing the device from inside the creation callback. A caller is told
 * about its device in that callback and is entitled to act on it there,
 * giving up on it included: closing on a failed creation is the obvious
 * case.
 *
 * The close then runs on the callback thread, so anything in SwDeviceClose
 * that waits for the callback to finish is waiting for the call it is
 * sitting inside. That wait cannot be satisfied, and on a thread-pool
 * thread it keeps the slot with it.
 *
 * What this has to watch is the callback thread, not the creating one.
 * SwDeviceCreate returns as soon as the callback is queued, so a creation
 * that leaves its callback stuck forever still returns S_OK promptly: a
 * test that waits on the creating thread sees nothing wrong. The event
 * below is set after the close returns, inside the callback, and is the
 * only thing that says the callback thread got out.
 */
static HANDLE ClosedInCallback;
static DWORD CloseInCallbackThreadId;

static VOID WINAPI
ClosingCallback(
    _In_ HSWDEVICE hSwDevice,
    _In_ HRESULT CreateResult,
    _In_opt_ PVOID pContext,
    _In_opt_ PCWSTR pszDeviceInstanceId)
{
    UNREFERENCED_PARAMETER(CreateResult);
    UNREFERENCED_PARAMETER(pContext);
    UNREFERENCED_PARAMETER(pszDeviceInstanceId);

    CloseInCallbackThreadId = GetCurrentThreadId();
    pSwDeviceClose(hSwDevice);
    /* Reached only if the close returned. */
    SetEvent(ClosedInCallback);
}

static
VOID
TestCloseFromCallback(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    HRESULT hr;
    DWORD Waited;

    ClosedInCallback = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (ClosedInCallback == NULL)
    {
        skip("could not create the event for the close-from-callback case\n");
        return;
    }
    CloseInCallbackThreadId = 0;

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = L"NrgCloseInCb";
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesNone;
    CreateInfo.pszDeviceDescription = L"close from the callback";

    hr = pSwDeviceCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                         0, NULL, ClosingCallback, NULL, &hSwDevice);
    ok(hr == S_OK, "creating the device to close from its callback returned "
       "0x%08lx\n", hr);
    if (hr != S_OK)
    {
        CloseHandle(ClosedInCallback);
        ClosedInCallback = NULL;
        return;
    }

    /* A deadline, not a measurement: ten seconds is far longer than a close
     * takes. If it passes, the callback thread is in a wait it cannot
     * leave - and the handle must not be touched again, since the thread
     * still holds it. */
    Waited = WaitForSingleObject(ClosedInCallback, 10000);
    ok(Waited == WAIT_OBJECT_0,
       "closing from inside the creation callback did not return: the wait "
       "for it gave 0x%08lx. The close runs on the callback thread, so a "
       "wait for that callback cannot be satisfied.\n", Waited);

    ok(CloseInCallbackThreadId != 0, "the creation callback did not run\n");
    ok(CloseInCallbackThreadId != GetCurrentThreadId(),
       "the callback ran on the calling thread, so this case says nothing "
       "about closing from the callback thread\n");

    if (Waited != WAIT_OBJECT_0)
    {
        /* The stuck thread owns both the event and the handle; leaving them
         * alone is the only safe thing left. */
        skip("the callback thread is stuck, so its device is left as it is\n");
        return;
    }
    /*
     * The callback thread lets go of the handle after the close inside it
     * returns, and whichever of the two is last is the one that frees. Both
     * orders are exercised here, and a return value says nothing about
     * either.
     *
     * What this check can see is narrow, and worth stating so that nobody
     * reads a green run as proof of more: HeapValidate walks the heap and
     * reports a block freed twice, or metadata damaged by a write that
     * overran one. It does not see a read of, or a write into, the user
     * data of a block that was freed once and correctly, because the
     * allocator bookkeeping it checks is undisturbed by that. A count that
     * is one too low shows up here only if it leads to a second free.
     *
     * The short sleep is for the thread to get out of the callback and
     * release before the heap is walked.
     */
    Sleep(500);
    ok(HeapValidate(GetProcessHeap(), 0, NULL),
       "the process heap is damaged after closing from the creation "
       "callback: the handle was freed while its other holder still had "
       "it\n");

    CloseHandle(ClosedInCallback);
    ClosedInCallback = NULL;
}

/*
 * The other order: the caller closes before the callback has run at all,
 * which is what a caller does when something it needed failed right after
 * the create returned. The callback thread then comes to a handle the
 * caller has let go of, and must still find it there - it reads the
 * callback pointer, the result and the instance id out of it, and calls
 * through that pointer.
 */
static HANDLE ClosedBeforeCallback;
static BOOLEAN CallbackRanAfterClose;

static VOID WINAPI
AfterCloseCallback(
    _In_ HSWDEVICE hSwDevice,
    _In_ HRESULT CreateResult,
    _In_opt_ PVOID pContext,
    _In_opt_ PCWSTR pszDeviceInstanceId)
{
    UNREFERENCED_PARAMETER(hSwDevice);
    UNREFERENCED_PARAMETER(CreateResult);
    UNREFERENCED_PARAMETER(pContext);

    /* Reading this is the point: it lives in the handle the caller closed. */
    CallbackRanAfterClose = (BOOLEAN)(pszDeviceInstanceId != NULL &&
                                      pszDeviceInstanceId[0] != L'\0');
    SetEvent(ClosedBeforeCallback);
}

static
VOID
TestCloseBeforeCallback(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    HRESULT hr;

    ClosedBeforeCallback = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (ClosedBeforeCallback == NULL)
    {
        skip("could not create the event for the close-before-callback case\n");
        return;
    }
    CallbackRanAfterClose = FALSE;

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = L"NrgCloseBeforeCb";
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesNone;
    CreateInfo.pszDeviceDescription = L"close before the callback";

    hr = pSwDeviceCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                         0, NULL, AfterCloseCallback, NULL, &hSwDevice);
    ok(hr == S_OK, "creating the device to close before its callback "
       "returned 0x%08lx\n", hr);
    if (hr != S_OK)
    {
        CloseHandle(ClosedBeforeCallback);
        return;
    }

    /* No wait: closing before the callback has run is the whole case. */
    pSwDeviceClose(hSwDevice);

    ok(WaitForSingleObject(ClosedBeforeCallback, 10000) == WAIT_OBJECT_0,
       "the creation callback did not run after the handle was closed\n");
    ok(CallbackRanAfterClose,
       "the callback read an empty instance id out of the closed handle\n");

    Sleep(500);
    ok(HeapValidate(GetProcessHeap(), 0, NULL),
       "the process heap is damaged after closing before the callback ran: "
       "the handle was freed while the callback thread still had it\n");

    CloseHandle(ClosedBeforeCallback);
    ClosedBeforeCallback = NULL;
}

static
VOID
TestParameters(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice;
    HRESULT hr;

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = TEST_INSTANCE;
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesSilentInstall;

    /* No handle to write the result into. */
    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, NULL);
    ok(hr == E_INVALIDARG, "got 0x%08lx, expected E_INVALIDARG\n", hr);

    /* A cbSize that does not match any known version of the structure. */
    hSwDevice = NULL;
    CreateInfo.cbSize = sizeof(CreateInfo) - 1;
    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, &hSwDevice);
    ok(hr == E_INVALIDARG, "got 0x%08lx, expected E_INVALIDARG\n", hr);
    CreateInfo.cbSize = sizeof(CreateInfo);

    /* No instance id. */
    hSwDevice = NULL;
    CreateInfo.pszInstanceId = NULL;
    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, &hSwDevice);
    ok(hr == E_INVALIDARG, "got 0x%08lx, expected E_INVALIDARG\n", hr);
}

static
VOID
TestCreateAndClose(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    DEVINST DevInst;
    WCHAR ExpectedId[MAX_DEVICE_ID_LEN];
    CONFIGRET cr;
    HRESULT hr;
    DWORD Waited;
    int Marker = 0x5a5a;
    DEVPROPERTY Properties[1];
    WCHAR ReadBack[128];
    DEVPROPTYPE ReadType;
    ULONG ReadSize;

    /*
     * Properties travel with the creation call, and a caller that asked for
     * one acts as though the device has it, so this checks that the device
     * really carries it afterwards rather than that the call tolerated it.
     */
    ZeroMemory(Properties, sizeof(Properties));
    Properties[0].CompKey.Key = TestPropertyKey;
    Properties[0].Type = DEVPROP_TYPE_STRING;
    Properties[0].Buffer = (PVOID)TEST_PROPERTY_VALUE;
    Properties[0].BufferSize = sizeof(TEST_PROPERTY_VALUE);

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = TEST_INSTANCE;
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.pszDeviceDescription = L"LiberNT software device test";
    /* No driver is installed for this hardware id, and the test does not want
     * an installation dialog for one that will never match. */
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesSilentInstall |
                                 SWDeviceCapabilitiesNoDisplayInUI;

    CallbackCount = 0;
    CallbackResult = E_UNEXPECTED;
    ResetEvent(CallbackDone);

    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    ARRAYSIZE(Properties), Properties, CreationCallback,
                    &Marker, &hSwDevice);
    /* Read before waiting: on Windows the call returns before the callback
     * runs, so a callback already finished here would be this tree calling it
     * from inside the call. */
    CallbackHadRunOnReturn = CallbackCount;
    ok(hr == S_OK, "SwDeviceCreate returned 0x%08lx\n", hr);
    ok(hSwDevice != NULL, "SwDeviceCreate gave no handle\n");
    if (hr != S_OK || hSwDevice == NULL)
    {
        skip("the device was not created\n");
        return;
    }

    /* The caller is told through the callback, not the return value, that the
     * node now exists; everything else here depends on that having happened. */
    Waited = WaitForSingleObject(CallbackDone, 10000);
    ok(Waited == WAIT_OBJECT_0, "the creation callback did not run (wait %lu)\n",
       Waited);
    if (Waited == WAIT_OBJECT_0)
    {
        ok(CallbackCount == 1, "the callback ran %ld times\n", CallbackCount);
        /*
         * The callback belongs to the system, not to the caller's stack: a
         * caller may hold a lock across the creation call and take it again
         * in the callback, which only a callback made from inside the call
         * can deadlock.
         */
        ok(CallbackThreadId != GetCurrentThreadId(),
           "the callback ran on the calling thread (%lu)\n", CallbackThreadId);
        trace("the callback had %s by the time the call returned\n",
              CallbackHadRunOnReturn ? "already run" : "not yet run");
        ok(CallbackResult == S_OK, "the callback reported 0x%08lx\n",
           CallbackResult);
        ok(CallbackContext == &Marker, "the callback got context %p, expected %p\n",
           CallbackContext, &Marker);
        /* Software devices are enumerated by SWD, so the enumerator name the
         * caller gave is the device part of the id, not the enumerator. */
        StringCchPrintfW(ExpectedId, MAX_DEVICE_ID_LEN, L"SWD\\%s\\%s",
                         TEST_ENUMERATOR, TEST_INSTANCE);
        ok(_wcsicmp(CallbackInstanceId, ExpectedId) == 0,
           "the callback named %S, expected %S\n", CallbackInstanceId, ExpectedId);

        /* And the node is really in the tree, not just reported. */
        DevInst = 0;
        cr = CM_Locate_DevNodeW(&DevInst, CallbackInstanceId,
                                CM_LOCATE_DEVNODE_PHANTOM);
        ok(cr == CR_SUCCESS, "CM_Locate_DevNodeW returned 0x%lx for %S\n",
           cr, CallbackInstanceId);

        if (cr == CR_SUCCESS)
        {
            ReadType = DEVPROP_TYPE_EMPTY;
            ReadSize = sizeof(ReadBack);
            ZeroMemory(ReadBack, sizeof(ReadBack));
            cr = CM_Get_DevNode_PropertyW(DevInst, &TestPropertyKey, &ReadType,
                                          (PBYTE)ReadBack, &ReadSize, 0);
            ok(cr == CR_SUCCESS, "reading the property back returned 0x%lx\n", cr);
            ok(ReadType == DEVPROP_TYPE_STRING, "the property came back as type %#lx\n",
               ReadType);
            ok(wcscmp(ReadBack, TEST_PROPERTY_VALUE) == 0,
               "the property came back as %S, expected %S\n", ReadBack,
               TEST_PROPERTY_VALUE);
        }
    }

    /* Closing the handle takes the device away again: the default lifetime is
     * the handle's, so nothing should be left behind for the next run. */
    StringCchCopyW(ExpectedId, MAX_DEVICE_ID_LEN, CallbackInstanceId);
    SafeClose(hSwDevice);

    if (ExpectedId[0] != UNICODE_NULL)
    {
        /*
         * Present is what closing takes away. Whether the node also stops
         * being registered differs: Windows 11 26100 still finds it with a
         * phantom lookup after the handle is closed, so a phantom lookup is
         * not what this asserts.
         */
        /* Removal is asynchronous, so this waits for it rather than
         * asserting once. */
        /*
         * What a close leaves behind, measured on Windows 11 26100.1742 and
         * the same for every CapabilityFlags combination tried, including
         * RemoveOnRelease: the node stops being in the tree within about
         * 55 ms, but the registration does not go with it. So a close ends
         * the device's presence and keeps its record, and the checks below
         * are entitled to find both of those true.
         */
        cr = WaitForDeviceGone(ExpectedId, 5000);
        ok(cr == CR_NO_SUCH_DEVNODE,
           "five seconds after SwDeviceClose the device is still present: "
           "CM_Locate_DevNodeW returned 0x%lx\n", cr);

        /*
         * A property that has a home of its own outside the Properties tree.
         * DEVPKEY_Device_ClassGuid is read back from the node's ClassGuid
         * value, not from Properties, so writing it to one place and reading
         * it from the other loses it. A caller that sets the class of the
         * device it just created - which is what a tunnel adapter does -
         * gets no error and no class.
         */
        {
            static const GUID NetClass =
                { 0x4d36e972, 0xe325, 0x11ce, { 0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18 } };
            GUID ReadBack = { 0 };
            DEVPROPTYPE PropType = 0;
            ULONG PropSize = sizeof(ReadBack);

            cr = CM_Set_DevNode_PropertyW(DevInst, &TestClassGuidKey,
                                          DEVPROP_TYPE_GUID,
                                          (const BYTE *)&NetClass,
                                          sizeof(NetClass), 0);
            ok(cr == CR_SUCCESS, "setting the class returned 0x%lx\n", cr);

            cr = CM_Get_DevNode_PropertyW(DevInst, &TestClassGuidKey,
                                          &PropType, (PBYTE)&ReadBack,
                                          &PropSize, 0);
            ok(cr == CR_SUCCESS,
               "reading the class back returned 0x%lx\n", cr);
            if (cr == CR_SUCCESS)
            {
                ok(PropType == DEVPROP_TYPE_GUID,
                   "the class came back as type 0x%lx\n", PropType);
                ok(IsEqualGUID(&ReadBack, &NetClass),
                   "the class read back as a different guid\n");
            }
        }

        /*
         * The hardware ids decide which driver, if any, is matched to the
         * device, so they are the one thing a creation cannot usefully drop.
         * A live WireGuard node on this tree has an empty HardwareID, and
         * this says whether that is written here or passed in that way.
         */
        {
            WCHAR HwId[MAX_DEVICE_ID_LEN] = { 0 };
            ULONG HwSize = sizeof(HwId);
            ULONG PropType = 0;

            cr = CM_Get_DevNode_Registry_PropertyW(DevInst, CM_DRP_HARDWAREID,
                                                   &PropType, HwId, &HwSize, 0);
            ok(cr == CR_SUCCESS,
               "reading the hardware ids back returned 0x%lx\n", cr);
            if (cr == CR_SUCCESS)
            {
                ok(PropType == REG_MULTI_SZ,
                   "the hardware ids came back as type %lu, expected %u\n",
                   PropType, REG_MULTI_SZ);
                ok(!wcscmp(HwId, TEST_HWID),
                   "the hardware ids came back as '%S', expected '%S'\n",
                   HwId, TEST_HWID);
            }

            /*
             * The call a tunnel's adapter creation stops at. The device now
             * has a class and no driver, and Windows 11 26100 treats that as
             * the case where the software key is allocated on demand: the
             * open disposition still refuses, the create disposition makes a
             * new empty key under the node's class, hands it back, and
             * records it on the node as Driver = "{class}\NNNN". Afterwards
             * the open disposition finds that same key. Nothing binds a
             * driver: the device stays at problem 28. All of that is
             * measured, not reasoned.
             */
            {
                WCHAR DriverValue[MAX_PATH] = { 0 };
                WCHAR ClassPath[MAX_PATH];
                ULONG DriverSize = sizeof(DriverValue);
                ULONG DriverType = 0;
                HKEY SoftwareKey = NULL;
                HKEY ClassKey = NULL;
                CONFIGRET crKey;

                crKey = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0,
                                            RegDisposition_OpenExisting,
                                            &SoftwareKey,
                                            CM_REGISTRY_SOFTWARE);
                ok(crKey == CR_NO_SUCH_REGISTRY_KEY,
                   "before anything was allocated, OpenExisting returned "
                   "0x%lx, expected 0x%x\n", crKey, CR_NO_SUCH_REGISTRY_KEY);
                if (crKey == CR_SUCCESS && SoftwareKey != NULL)
                    RegCloseKey(SoftwareKey);

                SoftwareKey = NULL;
                crKey = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0,
                                            RegDisposition_OpenAlways,
                                            &SoftwareKey,
                                            CM_REGISTRY_SOFTWARE);
                ok(crKey == CR_SUCCESS,
                   "OpenAlways on a device with a class returned 0x%lx\n",
                   crKey);
                if (crKey == CR_SUCCESS && SoftwareKey != NULL)
                    RegCloseKey(SoftwareKey);

                /* The node records which key it was given. */
                crKey = CM_Get_DevNode_Registry_PropertyW(DevInst,
                                                          CM_DRP_DRIVER,
                                                          &DriverType,
                                                          DriverValue,
                                                          &DriverSize, 0);
                ok(crKey == CR_SUCCESS,
                   "the node has no Driver value afterwards: 0x%lx\n", crKey);
                if (crKey == CR_SUCCESS)
                {
                    trace("the node was given Driver '%S'\n", DriverValue);
                    ok(!wcsnicmp(DriverValue, TEST_NET_CLASS_STRING,
                                 wcslen(TEST_NET_CLASS_STRING)),
                       "Driver '%S' does not name the device's class\n",
                       DriverValue);
                    ok(wcslen(DriverValue) == wcslen(TEST_NET_CLASS_STRING) + 4,
                       "Driver '%S' is not a class followed by four digits\n",
                       DriverValue);

                    /* And the key it names exists. */
                    StringCchPrintfW(ClassPath, ARRAYSIZE(ClassPath),
                                     L"SYSTEM\\CurrentControlSet\\Control\\Class\\%s",
                                     DriverValue);
                    ok(RegOpenKeyExW(HKEY_LOCAL_MACHINE, ClassPath, 0,
                                     KEY_READ, &ClassKey) == ERROR_SUCCESS,
                       "the key named by Driver does not exist: %S\n",
                       ClassPath);
                    if (ClassKey != NULL)
                        RegCloseKey(ClassKey);
                }

                /*
                 * The access asked for is the access wanted on the key that
                 * comes back. It does not say what this call may read while
                 * working out which key that is: a caller asking only to
                 * write is still asking for the same key. A tunnel adapter
                 * asks for write access here, so this is the shape that
                 * matters and not an invented one.
                 */
                SoftwareKey = NULL;
                crKey = CM_Open_DevNode_Key(DevInst, KEY_WRITE, 0,
                                            RegDisposition_OpenAlways,
                                            &SoftwareKey,
                                            CM_REGISTRY_SOFTWARE);
                ok(crKey == CR_SUCCESS,
                   "asking for write access alone returned 0x%lx\n", crKey);
                if (crKey == CR_SUCCESS && SoftwareKey != NULL)
                    RegCloseKey(SoftwareKey);

                /* Having been allocated, it is now there to be opened. */
                SoftwareKey = NULL;
                crKey = CM_Open_DevNode_Key(DevInst, KEY_ALL_ACCESS, 0,
                                            RegDisposition_OpenExisting,
                                            &SoftwareKey,
                                            CM_REGISTRY_SOFTWARE);
                ok(crKey == CR_SUCCESS,
                   "after the allocation, OpenExisting returned 0x%lx\n",
                   crKey);
                if (crKey == CR_SUCCESS && SoftwareKey != NULL)
                    RegCloseKey(SoftwareKey);
            }
        }

        /* The registration outlives the handle: Windows 11 26100 still finds
         * the node with a phantom lookup after closing, with and without
         * RemoveOnRelease. */
        DevInst = 0;
        cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_PHANTOM);
        ok(cr == CR_SUCCESS,
           "after SwDeviceClose the registration is gone too: "
           "a phantom lookup returned 0x%lx\n", cr);

        /*
         * And what was in it is still in it. Windows 11 26100.1742, measured
         * for four CapabilityFlags combinations including RemoveOnRelease,
         * keeps the key and the properties given at creation, readable
         * through that phantom devnode. A close that kept the node findable
         * but lost what it held would be no use to the next creation.
         */
        if (cr == CR_SUCCESS)
        {
            WCHAR PropValue[64] = { 0 };
            DEVPROPTYPE PropType = 0;
            ULONG PropSize = sizeof(PropValue);
            CONFIGRET crProp;

            crProp = CM_Get_DevNode_PropertyW(DevInst, &TestPropertyKey, &PropType,
                                              (PBYTE)PropValue, &PropSize, 0);
            ok(crProp == CR_SUCCESS,
               "the property set at creation did not survive the close: 0x%lx\n",
               crProp);
            if (crProp == CR_SUCCESS)
                ok(!wcscmp(PropValue, TEST_PROPERTY_VALUE),
                   "the property read back as '%S' after the close\n", PropValue);
        }

        /*
         * And the id can be used again, which is the point of keeping the
         * registration: a caller that closes a device and creates it again
         * under the same name must not be refused for the first one.
         * Windows 11 26100 does this (probe P3b) and reports S_OK.
         */
        CallbackCount = 0;
        ResetEvent(CallbackDone);
        hSwDevice = NULL;
        hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                        0, NULL, CreationCallback, NULL, &hSwDevice);
        ok(hr == S_OK, "creating %S again returned 0x%08lx\n", ExpectedId, hr);
        if (hr == S_OK && hSwDevice != NULL)
        {
            ok(WaitForSingleObject(CallbackDone, 10000) == WAIT_OBJECT_0,
               "the callback did not run for the second creation\n");
            SafeClose(hSwDevice);
        }
        else
        {
            skip("the id could not be created again\n");
        }
    }
}

static
VOID
TestDriverRequiredWithNoDriver(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    WCHAR ExpectedId[MAX_DEVICE_ID_LEN];
    CONFIGRET cr;
    HRESULT hr;

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = TEST_INSTANCE_NODRIVER;
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.pszDeviceDescription = L"LiberNT software device without a driver";
    /* Nothing matches this hardware id, so the driver this asks for cannot
     * start. */
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesDriverRequired |
                                 SWDeviceCapabilitiesSilentInstall |
                                 SWDeviceCapabilitiesNoDisplayInUI;

    CallbackCount = 0;
    CallbackResult = E_UNEXPECTED;
    ResetEvent(CallbackDone);

    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, &hSwDevice);

    /*
     * No class on this device, so there is no class key to allocate under,
     * and Windows 11 26100 refuses both dispositions and creates nothing.
     * That is the contrast to the allocation above: it is the class, not the
     * disposition alone, that decides.
     */
    if (hSwDevice != NULL)
    {
        DEVINST NoClassInst = 0;
        HKEY SoftwareKey = NULL;
        CONFIGRET crKey;

        if (CM_Locate_DevNodeW(&NoClassInst, ExpectedId,
                               CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS)
        {
            crKey = CM_Open_DevNode_Key(NoClassInst, KEY_ALL_ACCESS, 0,
                                        RegDisposition_OpenAlways,
                                        &SoftwareKey, CM_REGISTRY_SOFTWARE);
            ok(crKey == CR_NO_SUCH_REGISTRY_KEY,
               "OpenAlways on a device with no class returned 0x%lx, "
               "expected 0x%x\n", crKey, CR_NO_SUCH_REGISTRY_KEY);
            if (crKey == CR_SUCCESS && SoftwareKey != NULL)
                RegCloseKey(SoftwareKey);
        }
    }

    /* Wait for the callback before reading what it carried. It runs after the
     * call returns, so reading straight away reports the value this test set
     * up rather than the callback's, which is how this case came to be quoted
     * with a result nobody had measured. */
    if (hr == S_OK)
    {
        ok(WaitForSingleObject(CallbackDone, 10000) == WAIT_OBJECT_0,
           "the callback did not run for a device with no driver\n");
    }

    /* Reported for comparison with the same test on Windows: which of the two
     * carries the failure is what that run settles. */
    trace("driver required and none matches: returned 0x%08lx, handle %p, "
          "callback ran %ld times with 0x%08lx\n", hr, hSwDevice, CallbackCount,
          CallbackResult);

    /*
     * A caller closes what it was given, and only when it was told it has
     * something. A failed call that still hands back a handle leaves a device
     * node behind that nothing will ever remove.
     */
    /*
     * Windows reports success to the callback here too: the node exists, and
     * whether a driver took it is something the caller asks the device. This
     * asserts the value rather than only printing it, so a change of mind
     * about it cannot pass unnoticed.
     */
    if (WaitForSingleObject(CallbackDone, 10000) == WAIT_OBJECT_0)
    {
        ok(CallbackCount == 1, "the callback ran %ld times\n", CallbackCount);
        ok(CallbackResult == S_OK,
           "the callback reported 0x%08lx for a device whose driver did not "
           "start, expected S_OK as Windows reports\n", CallbackResult);
    }
    else
    {
        ok(0, "the creation callback did not run\n");
    }

    if (SUCCEEDED(hr))
        ok(hSwDevice != NULL, "the call succeeded but gave no handle\n");
    else
        ok(hSwDevice == NULL, "the call returned 0x%08lx but still gave the "
           "handle %p, which a caller has no reason to close\n", hr, hSwDevice);

    StringCchPrintfW(ExpectedId, MAX_DEVICE_ID_LEN, L"SWD\\%s\\%s",
                     TEST_ENUMERATOR, TEST_INSTANCE_NODRIVER);

    if (hSwDevice != NULL)
    {
        SafeClose(hSwDevice);
    }

    /* Closing takes it out of the live tree; the registration stays, as it
     * does on Windows, so the next run creates the same id over it. */
    cr = WaitForDeviceGone(ExpectedId, 5000);
    ok(cr == CR_NO_SUCH_DEVNODE, "%S is still present five seconds after "
       "closing (0x%lx)\n", ExpectedId, cr);
}

static
VOID
TestPresentWithoutDriverRequired(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    DEVINST DevInst;
    WCHAR ExpectedId[MAX_DEVICE_ID_LEN];
    CONFIGRET cr;
    HRESULT hr;

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = TEST_INSTANCE_PLAIN;
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.pszDeviceDescription = L"LiberNT software device, no driver asked for";
    /* Deliberately no SWDeviceCapabilitiesDriverRequired: that flag says
     * whether ending up without a driver is a failure, not whether the
     * device is enumerated. */
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesSilentInstall |
                                 SWDeviceCapabilitiesNoDisplayInUI;

    CallbackCount = 0;
    CallbackResult = E_UNEXPECTED;
    ResetEvent(CallbackDone);

    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, &hSwDevice);
    ok(hr == S_OK, "SwDeviceCreate returned 0x%08lx\n", hr);
    if (hr != S_OK || hSwDevice == NULL)
    {
        skip("the device was not created\n");
        return;
    }

    ok(WaitForSingleObject(CallbackDone, 10000) == WAIT_OBJECT_0,
       "the creation callback did not run\n");

    StringCchPrintfW(ExpectedId, MAX_DEVICE_ID_LEN, L"SWD\\%s\\%s",
                     TEST_ENUMERATOR, TEST_INSTANCE_PLAIN);

    /*
     * The device must be in the live tree, not merely registered. A node
     * that is only findable as a phantom was never enumerated, so nothing
     * would ever be matched to it, and a caller told the device exists would
     * be waiting for a device that cannot arrive. Windows 11 26100 locates
     * this case normally (probe P1, locate=CR 0).
     */
    DevInst = 0;
    cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_NORMAL);
    ok(cr == CR_SUCCESS, "the device is not present: CM_Locate_DevNodeW "
       "returned 0x%lx for %S\n", cr, ExpectedId);

    if (cr == CR_SUCCESS)
    {
        PNP_VETO_TYPE VetoType = PNP_VetoTypeUnknown;
        WCHAR VetoName[MAX_PATH] = { 0 };
        CONFIGRET crRemove;

        /* Reported, not asserted: this is the call closing the handle makes,
         * and what it answers here decides whether a device that stays
         * present after closing is this API's doing or the manager's. */
        crRemove = CM_Query_And_Remove_SubTreeW(DevInst, &VetoType, VetoName,
                                                ARRAYSIZE(VetoName), 0);
        trace("CM_Query_And_Remove_SubTreeW returned 0x%lx, veto type %u, "
              "veto name '%S'\n", crRemove, VetoType, VetoName);

        crRemove = WaitForDeviceGone(ExpectedId, 5000);
        trace("and a normal lookup then returned 0x%lx\n", crRemove);
    }

    SafeClose(hSwDevice);
}

START_TEST(SwDeviceCreate)
{
    HMODULE hCfgMgr;

    hCfgMgr = LoadLibraryW(L"cfgmgr32.dll");
    if (hCfgMgr == NULL)
    {
        skip("cfgmgr32.dll did not load\n");
        return;
    }

    pSwDeviceCreate = (PFN_SW_DEVICE_CREATE)GetProcAddress(hCfgMgr, "SwDeviceCreate");
    pSwDeviceClose = (PFN_SW_DEVICE_CLOSE)GetProcAddress(hCfgMgr, "SwDeviceClose");
    ok(pSwDeviceCreate != NULL, "cfgmgr32 does not export SwDeviceCreate\n");
    ok(pSwDeviceClose != NULL, "cfgmgr32 does not export SwDeviceClose\n");
    if (pSwDeviceCreate == NULL || pSwDeviceClose == NULL)
    {
        FreeLibrary(hCfgMgr);
        return;
    }

    CallbackDone = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(CallbackDone != NULL, "could not create the callback event\n");
    if (CallbackDone == NULL)
    {
        FreeLibrary(hCfgMgr);
        return;
    }

    TestParameters();
    TestCreateAndClose();
    TestDriverRequiredWithNoDriver();
    TestPresentWithoutDriverRequired();
    TestCloseFromCallback();
    TestCloseBeforeCallback();

    CloseHandle(CallbackDone);
    FreeLibrary(hCfgMgr);
}
