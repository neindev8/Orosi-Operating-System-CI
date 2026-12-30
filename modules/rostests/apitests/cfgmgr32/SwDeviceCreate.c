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
 *
 * Every expectation here was measured on Windows 11 10.0.26100.1742 first;
 * the measurements are in shared/libernt/net/win11-26100-swdevicecreate.txt.
 * The three that are easy to get wrong, because a plain reading of the API
 * suggests the opposite, are:
 *   - the callback carries S_OK even when the device asked for a driver and
 *     nothing matched its hardware ids, and so does the return value;
 *   - the callback runs on another thread, after SwDeviceCreate returns;
 *   - SwDeviceClose takes the node out of the live tree but leaves its key,
 *     so the node is still there as a phantom afterwards.
 */

typedef HRESULT (WINAPI *PFN_SW_DEVICE_CREATE)(PCWSTR, PCWSTR,
    const SW_DEVICE_CREATE_INFO *, ULONG, const DEVPROPERTY *,
    SW_DEVICE_CREATE_CALLBACK, PVOID, PHSWDEVICE);
typedef VOID (WINAPI *PFN_SW_DEVICE_CLOSE)(HSWDEVICE);

static PFN_SW_DEVICE_CREATE pSwDeviceCreate;
static PFN_SW_DEVICE_CLOSE pSwDeviceClose;

/*
 * The access violation Windows raises when SwDeviceCreate has nowhere to
 * write the handle. WIN32_NO_STATUS keeps the status codes out of this
 * translation unit, and EXCEPTION_ACCESS_VIOLATION is one of them.
 */
#define SWTEST_ACCESS_VIOLATION 0xc0000005

/* The exception code of the last TryCreate call, or 0 if it returned. */
static DWORD CreateExceptionCode;

/*
 * An unimplemented entry point raises a noncontinuable exception instead of
 * returning a status, so calling one bare would end this process rather than
 * fail a check. This turns that into an ordinary failure, which is what makes
 * the red state of this test readable.
 */
static
HRESULT
TryCreate(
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

    CreateExceptionCode = 0;

    __try
    {
        hr = pSwDeviceCreate(Enumerator, Parent, CreateInfo, PropertyCount,
                             Properties, Callback, Context, SwDevice);
    }
    __except(EXCEPTION_EXECUTE_HANDLER)
    {
        CreateExceptionCode = (DWORD)GetExceptionCode();
        hr = E_NOTIMPL;
    }

    return hr;
}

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
    HRESULT hr = TryCreate(Enumerator, Parent, CreateInfo, PropertyCount,
                           Properties, Callback, Context, SwDevice);

    ok(CreateExceptionCode == 0,
       "SwDeviceCreate raised 0x%08lx instead of returning; it is not "
       "implemented\n", CreateExceptionCode);

    return hr;
}

static
VOID
SafeClose(
    _In_ HSWDEVICE SwDevice)
{
    __try
    {
        pSwDeviceClose(SwDevice);
    }
    __except(EXCEPTION_EXECUTE_HANDLER)
    {
        ok(0, "SwDeviceClose raised 0x%08lx instead of returning; it is not "
              "implemented\n", (DWORD)GetExceptionCode());
    }
}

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
#define TEST_INSTANCE_CLOSEFIRST L"LiberNTTestSwDevice3"
#define TEST_HWID       L"LiberNTTestSwHardwareId\0"

static HANDLE CallbackDone;
static HRESULT CallbackResult = E_UNEXPECTED;
static WCHAR CallbackInstanceId[MAX_DEVICE_ID_LEN];
static PVOID CallbackContext;
static LONG CallbackCount;
static DWORD CallbackThreadId;
/* Set by the thread that calls SwDeviceCreate, once the call has returned. */
static LONG CreateReturned;
/* What the callback saw of that flag: nonzero if it ran before the return. */
static LONG CallbackRanBeforeReturn;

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
    if (InterlockedCompareExchange(&CreateReturned, 0, 0) == 0)
        InterlockedExchange(&CallbackRanBeforeReturn, 1);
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

static
VOID
ResetCallbackState(VOID)
{
    CallbackCount = 0;
    CallbackResult = E_UNEXPECTED;
    CallbackThreadId = 0;
    CallbackContext = NULL;
    CallbackInstanceId[0] = UNICODE_NULL;
    InterlockedExchange(&CreateReturned, 0);
    InterlockedExchange(&CallbackRanBeforeReturn, 0);
    ResetEvent(CallbackDone);
}

/*
 * The callback is how this API reports that the node exists, and callers wait
 * for it before they use the device. It must not run on the caller's thread,
 * because a caller that waits for it there waits forever.
 */
static
VOID
CheckCallbackWasAsynchronous(
    _In_ DWORD CallerThreadId)
{
    ok(CallbackThreadId != CallerThreadId,
       "the callback ran on the calling thread %lu\n", CallerThreadId);
    /*
     * Windows was measured calling back after the return in every run, but
     * that is the order two threads happened to take, not something the API
     * promises: a caller preempted between storing the handle and returning
     * can see the callback first. So this is reported, not required.
     */
    trace("the callback ran %s SwDeviceCreate returned\n",
          InterlockedCompareExchange(&CallbackRanBeforeReturn, 0, 0) != 0 ?
          "before" : "after");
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

    /*
     * No handle to write the result into. Windows stores through this pointer
     * before it looks at it and faults, so an access violation is as correct
     * an answer here as a refusal; this test accepts either, rather than
     * asking for a fault that leaves the caller nothing to act on.
     */
    hr = TryCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                   0, NULL, CreationCallback, NULL, NULL);
    ok(hr == E_INVALIDARG || CreateExceptionCode == SWTEST_ACCESS_VIOLATION,
       "got 0x%08lx (exception 0x%08lx), expected E_INVALIDARG or an access "
       "violation\n", hr, CreateExceptionCode);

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
    DWORD CallerThreadId = GetCurrentThreadId();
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
    /*
     * No driver is installed for this hardware id, and the test does not want
     * an installation dialog for one that will never match. This case asks
     * for no driver, which is the case that proves the node is made live
     * whether or not one was wanted. It is removable, so that this and the
     * driver-required case below cover a capability set with and without the
     * removable flag.
     */
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesRemovable |
                                 SWDeviceCapabilitiesSilentInstall |
                                 SWDeviceCapabilitiesNoDisplayInUI;

    ResetCallbackState();

    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    ARRAYSIZE(Properties), Properties, CreationCallback,
                    &Marker, &hSwDevice);
    InterlockedExchange(&CreateReturned, 1);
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
        ok(CallbackResult == S_OK, "the callback reported 0x%08lx\n",
           CallbackResult);
        ok(CallbackContext == &Marker, "the callback got context %p, expected %p\n",
           CallbackContext, &Marker);
        CheckCallbackWasAsynchronous(CallerThreadId);
        /* Software devices are enumerated by SWD, so the enumerator name the
         * caller gave is the device part of the id, not the enumerator. */
        StringCchPrintfW(ExpectedId, MAX_DEVICE_ID_LEN, L"SWD\\%s\\%s",
                         TEST_ENUMERATOR, TEST_INSTANCE);
        ok(_wcsicmp(CallbackInstanceId, ExpectedId) == 0,
           "the callback named %S, expected %S\n", CallbackInstanceId, ExpectedId);

        /*
         * And the node is really in the tree. An ordinary locate, not a
         * phantom one: the caller was told the device was created, and a node
         * that is only a registry key is not a device anything can open. This
         * case asked for no driver, so it is the plain creation path that has
         * to leave a live node.
         */
        DevInst = 0;
        cr = CM_Locate_DevNodeW(&DevInst, CallbackInstanceId,
                                CM_LOCATE_DEVNODE_NORMAL);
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

    /*
     * Closing the handle takes the device out of the tree, but not its key:
     * Windows leaves the node behind as a phantom, so an ordinary locate no
     * longer finds it and a phantom locate still does. A caller that creates
     * the same instance id again is then adding the device back rather than
     * creating a new one, which is why this is worth pinning down.
     */
    StringCchCopyW(ExpectedId, MAX_DEVICE_ID_LEN, CallbackInstanceId);
    SafeClose(hSwDevice);

    if (ExpectedId[0] != UNICODE_NULL)
    {
        DevInst = 0;
        cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_NORMAL);
        ok(cr == CR_NO_SUCH_DEVNODE,
           "after SwDeviceClose, CM_Locate_DevNodeW returned 0x%lx, expected "
           "CR_NO_SUCH_DEVNODE\n", cr);

        DevInst = 0;
        cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_PHANTOM);
        ok(cr == CR_SUCCESS,
           "after SwDeviceClose, %S is not even a phantom (0x%lx)\n",
           ExpectedId, cr);
    }
}

static
VOID
TestDriverRequiredWithNoDriver(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    DEVINST DevInst;
    WCHAR ExpectedId[MAX_DEVICE_ID_LEN];
    CONFIGRET cr;
    HRESULT hr;
    DWORD Waited;
    DWORD CallerThreadId = GetCurrentThreadId();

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

    ResetCallbackState();

    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, &hSwDevice);
    InterlockedExchange(&CreateReturned, 1);

    /*
     * Asking for a driver that cannot be found is not a failed creation. The
     * node is created, the caller is handed a handle it must close, and both
     * the call and the callback report S_OK; a caller that needs the driver
     * learns that from the device, not from this result. Reporting a failure
     * here while still handing back a handle would be the worst of both, so
     * the handle is checked against what was reported either way.
     */
    ok(hr == S_OK, "SwDeviceCreate returned 0x%08lx, expected S_OK\n", hr);
    if (SUCCEEDED(hr))
        ok(hSwDevice != NULL, "the call succeeded but gave no handle\n");
    else
        ok(hSwDevice == NULL, "the call returned 0x%08lx but still gave the "
           "handle %p, which a caller has no reason to close\n", hr, hSwDevice);

    Waited = WaitForSingleObject(CallbackDone, 10000);
    ok(Waited == WAIT_OBJECT_0, "the creation callback did not run (wait %lu)\n",
       Waited);
    if (Waited == WAIT_OBJECT_0)
    {
        ok(CallbackCount == 1, "the callback ran %ld times\n", CallbackCount);
        ok(CallbackResult == S_OK, "the callback reported 0x%08lx, expected "
           "S_OK\n", CallbackResult);
        CheckCallbackWasAsynchronous(CallerThreadId);
    }

    StringCchPrintfW(ExpectedId, MAX_DEVICE_ID_LEN, L"SWD\\%s\\%s",
                     TEST_ENUMERATOR, TEST_INSTANCE_NODRIVER);

    if (hSwDevice != NULL)
    {
        SafeClose(hSwDevice);
    }

    /* The same as the case above: out of the live tree, still a phantom. */
    DevInst = 0;
    cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_NORMAL);
    ok(cr == CR_NO_SUCH_DEVNODE, "%S is still a live node (0x%lx)\n",
       ExpectedId, cr);

    DevInst = 0;
    cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_PHANTOM);
    ok(cr == CR_SUCCESS, "%S is not even a phantom (0x%lx)\n", ExpectedId, cr);
}

/*
 * A caller that gives up waiting, or that fails on its own account, closes
 * the device while its creation is still in flight. The node must not come
 * live after that: a device whose handle is gone is one that nothing owns,
 * and nothing would ever remove it from the tree.
 */
static
VOID
TestCloseBeforeCallback(VOID)
{
    SW_DEVICE_CREATE_INFO CreateInfo;
    HSWDEVICE hSwDevice = NULL;
    DEVINST DevInst;
    WCHAR ExpectedId[MAX_DEVICE_ID_LEN];
    CONFIGRET cr;
    HRESULT hr;

    ZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.cbSize = sizeof(CreateInfo);
    CreateInfo.pszInstanceId = TEST_INSTANCE_CLOSEFIRST;
    CreateInfo.pszzHardwareIds = TEST_HWID;
    CreateInfo.pszDeviceDescription = L"LiberNT software device closed early";
    CreateInfo.CapabilityFlags = SWDeviceCapabilitiesSilentInstall |
                                 SWDeviceCapabilitiesNoDisplayInUI;

    ResetCallbackState();

    hr = SafeCreate(TEST_ENUMERATOR, L"HTREE\\ROOT\\0", &CreateInfo,
                    0, NULL, CreationCallback, NULL, &hSwDevice);
    InterlockedExchange(&CreateReturned, 1);
    ok(hr == S_OK, "SwDeviceCreate returned 0x%08lx\n", hr);
    if (hr != S_OK || hSwDevice == NULL)
    {
        skip("the device was not created\n");
        return;
    }

    /* No wait: the point is to close while the creation is still in flight. */
    SafeClose(hSwDevice);

    StringCchPrintfW(ExpectedId, MAX_DEVICE_ID_LEN, L"SWD\\%s\\%s",
                     TEST_ENUMERATOR, TEST_INSTANCE_CLOSEFIRST);

    /*
     * Long enough for a creation that was going to finish to have finished.
     * Whether the callback still arrives is not the point and is not checked;
     * what matters is that the device is not in the tree afterwards.
     */
    WaitForSingleObject(CallbackDone, 10000);
    Sleep(2000);

    DevInst = 0;
    cr = CM_Locate_DevNodeW(&DevInst, ExpectedId, CM_LOCATE_DEVNODE_NORMAL);
    ok(cr == CR_NO_SUCH_DEVNODE,
       "%S came live after it was closed (0x%lx): its handle is gone, so "
       "nothing owns it\n", ExpectedId, cr);
    if (cr == CR_SUCCESS)
    {
        /* Do not leave it behind for the next run. */
        CM_Query_And_Remove_SubTreeW(DevInst, NULL, NULL, 0,
                                     CM_REMOVE_NO_RESTART);
    }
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
    TestCloseBeforeCallback();

    CloseHandle(CallbackDone);
    FreeLibrary(hCfgMgr);
}
