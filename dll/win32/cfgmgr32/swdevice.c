/*
 * PROJECT:     LiberNT Configuration Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Software Device API
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include "cfgmgr32_private.h"

#include <swdevice.h>
#include <strsafe.h>

#include <wine/debug.h>
WINE_DEFAULT_DEBUG_CHANNEL(cfgmgr);

/*
 * A software device is a device node with no hardware behind it: the caller
 * supplies an enumerator name and hardware ids, and the PnP manager matches a
 * driver to the node that appears. Callers are told the node exists through
 * the creation callback rather than the return value, and they wait for it
 * before using the device, so this must create the node for real.
 *
 * What Windows 11 10.0.26100 does, measured before this was written and
 * recorded in shared/libernt/net/win11-26100-swdevicecreate.txt:
 *   - the call returns S_OK with a handle straight away, and the callback
 *     runs afterwards on another thread;
 *   - the node is live by the time the callback runs, whether or not the
 *     device asked for a driver;
 *   - asking for a driver that nothing matches is not a failure: the call and
 *     the callback both report S_OK, and the caller finds out about the
 *     missing driver from the device;
 *   - closing the handle takes the node out of the live tree and leaves its
 *     key, so the node remains as a phantom, and the same id can be created
 *     again afterwards.
 */

#define SW_DEVICE_SIGNATURE 0x56445753 /* 'SWDV' */

typedef struct _SW_DEVICE_HANDLE
{
    /* Checked on every entry point, so that a handle this module never
     * produced is refused instead of followed. Cleared when the last
     * reference goes, which also catches a handle used after it was closed. */
    ULONG Signature;
    /* The caller's handle holds one reference and the creation thread holds
     * another, because the thread passes this handle to the callback and the
     * callback is free to close it. */
    LONG ReferenceCount;
    DEVINST DevInst;
    SW_DEVICE_LIFETIME Lifetime;
    SW_DEVICE_CREATE_CALLBACK Callback;
    PVOID Context;
    HANDLE Thread;
    /*
     * Guards Closed and MadeLive against each other: closing and making the
     * node live are the two halves of a race that would otherwise leave a
     * live device behind with its handle already gone.
     */
    CRITICAL_SECTION Lock;
    /* The handle has been closed. Set under Lock. */
    BOOL Closed;
    /* The node has been handed to the PnP manager to start, so it may be in
     * the live tree. Set under Lock. */
    BOOL MadeLive;
    /* The node was already in the tree, as the phantom a closed device leaves
     * behind, so this call did not bring it into being. */
    BOOL Existed;
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
} SW_DEVICE_HANDLE, *PSW_DEVICE_HANDLE;

static
PSW_DEVICE_HANDLE
SwpDeviceFromHandle(
    _In_opt_ HSWDEVICE hSwDevice)
{
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)hSwDevice;

    if (Device == NULL || Device->Signature != SW_DEVICE_SIGNATURE)
        return NULL;

    return Device;
}

static
VOID
SwpReleaseDevice(
    _In_ PSW_DEVICE_HANDLE Device)
{
    if (InterlockedDecrement(&Device->ReferenceCount) != 0)
        return;

    Device->Signature = 0;
    DeleteCriticalSection(&Device->Lock);
    if (Device->Thread != NULL)
        CloseHandle(Device->Thread);

    HeapFree(GetProcessHeap(), 0, Device);
}

/*
 * Takes the node out of the live tree and leaves its key behind, which is
 * what Windows does when a software device is closed: an ordinary locate no
 * longer finds the node and a phantom locate still does. Uninstalling would
 * delete the key, and a caller that creates the same id again would then get
 * a different device than it would on Windows.
 */
static
CONFIGRET
SwpRemoveFromTree(
    _In_ DEVINST DevInst)
{
    return CM_Query_And_Remove_SubTreeW(DevInst, NULL, NULL, 0,
                                        CM_REMOVE_NO_RESTART);
}

/* Length in bytes of a REG_MULTI_SZ, including both terminators. */
static
ULONG
SwpMultiSzSize(
    _In_ PCZZWSTR MultiSz)
{
    PCWSTR p = MultiSz;

    while (*p != UNICODE_NULL)
        p += wcslen(p) + 1;

    return (ULONG)((p - MultiSz + 1) * sizeof(WCHAR));
}

static
ULONG
SwpStringSize(
    _In_ PCWSTR String)
{
    return (ULONG)((wcslen(String) + 1) * sizeof(WCHAR));
}

static
ULONG
SwpCapabilitiesToDevCaps(
    _In_ ULONG CapabilityFlags)
{
    ULONG Caps = 0;

    if (CapabilityFlags & SWDeviceCapabilitiesRemovable)
        Caps |= CM_DEVCAP_REMOVABLE;
    if (CapabilityFlags & SWDeviceCapabilitiesSilentInstall)
        Caps |= CM_DEVCAP_SILENTINSTALL;

    return Caps;
}

static
HRESULT
SwpConfigRetToHResult(
    _In_ CONFIGRET cr)
{
    switch (cr)
    {
        case CR_SUCCESS: return S_OK;
        case CR_OUT_OF_MEMORY: return E_OUTOFMEMORY;
        case CR_INVALID_POINTER: return E_POINTER;
        case CR_INVALID_DEVICE_ID:
        case CR_INVALID_DEVNODE:
        case CR_INVALID_DATA:
        case CR_INVALID_FLAG: return E_INVALIDARG;
        case CR_ACCESS_DENIED: return E_ACCESSDENIED;
        case CR_ALREADY_SUCH_DEVNODE: return HRESULT_FROM_WIN32(ERROR_DEVINST_ALREADY_EXISTS);
        default: return E_FAIL;
    }
}

/*
 * The rest of creation, once the node and its properties are in place. This
 * runs on its own thread so that the callback reaches the caller after
 * SwDeviceCreate has returned: callers wait for the callback, and one that
 * was called on the waiting thread would wait for itself.
 */
static
DWORD
WINAPI
SwpCreationThread(
    _In_ PVOID Parameter)
{
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)Parameter;
    CONFIGRET cr;

    EnterCriticalSection(&Device->Lock);
    if (Device->Closed)
    {
        /*
         * The caller closed the device before this thread got to start it,
         * which a caller does when it gives up waiting or fails on its own
         * account. Starting it now would put a live device in the tree whose
         * handle is already gone, so nothing would ever remove it.
         */
        TRACE("%s was closed before it started\n", debugstr_w(Device->InstanceId));
        LeaveCriticalSection(&Device->Lock);
    }
    else
    {
        /*
         * The node was created as a phantom so that its properties were in
         * place before a driver could be matched to it. This is what makes it
         * a live node, and it is done whether or not the device asked for a
         * driver: the caller is about to be told the device was created, and
         * a node that is only a registry key is not a device anything can
         * open.
         *
         * This is held under the lock, and a close that lands meanwhile waits
         * for it, so that the close sees a node that is already live and
         * removes it. The wait is one round trip to the PnP manager, and a
         * close from inside the callback cannot reach it: by then this thread
         * has long left the lock.
         */
        Device->MadeLive = TRUE;
        cr = CM_Setup_DevNode(Device->DevInst, CM_SETUP_DEVNODE_READY);
        LeaveCriticalSection(&Device->Lock);

        if (cr != CR_SUCCESS)
        {
            /*
             * No driver matched the hardware ids, or the one that did would
             * not start. Windows reports S_OK to the caller anyway and leaves
             * the node in the tree with a problem code, which is where a
             * caller that needs the driver looks. Failing the creation here
             * instead would leave that caller with a device it cannot close.
             * The node can be in the tree either way, so MadeLive is set
             * before the call rather than from its result.
             */
            WARN("no driver started for %s: 0x%lx\n",
                 debugstr_w(Device->InstanceId), cr);
        }
    }

    Device->Callback((HSWDEVICE)Device, S_OK, Device->Context,
                     Device->InstanceId);

    /* The callback may have closed the handle; nothing touches Device after
     * this release. */
    SwpReleaseDevice(Device);
    return 0;
}

/*
 * @implemented
 */
HRESULT
WINAPI
SwDeviceCreate(
    _In_ PCWSTR pszEnumeratorName,
    _In_ PCWSTR pszParentDeviceInstance,
    _In_ const SW_DEVICE_CREATE_INFO *pCreateInfo,
    _In_ ULONG cPropertyCount,
    _In_reads_opt_(cPropertyCount) const DEVPROPERTY *pProperties,
    _In_ SW_DEVICE_CREATE_CALLBACK pCallback,
    _In_opt_ PVOID pContext,
    _Out_ PHSWDEVICE phSwDevice)
{
    PSW_DEVICE_HANDLE Device;
    DEVINST Parent = 0, DevInst = 0, Existing = 0;
    ULONG Index;
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    BOOL Existed = FALSE;
    CONFIGRET cr;
    HRESULT hr;

    TRACE("SwDeviceCreate(%s %s %p %lu %p %p %p %p)\n",
          debugstr_w(pszEnumeratorName), debugstr_w(pszParentDeviceInstance),
          pCreateInfo, cPropertyCount, pProperties, pCallback, pContext,
          phSwDevice);

    if (phSwDevice == NULL)
        return E_INVALIDARG;

    *phSwDevice = NULL;

    if (pszEnumeratorName == NULL || pCreateInfo == NULL || pCallback == NULL)
        return E_INVALIDARG;

    if (pCreateInfo->cbSize != sizeof(*pCreateInfo))
        return E_INVALIDARG;

    if (pCreateInfo->pszInstanceId == NULL ||
        pCreateInfo->pszzHardwareIds == NULL)
        return E_INVALIDARG;

    if (cPropertyCount != 0 && pProperties == NULL)
        return E_INVALIDARG;

    /*
     * A device instance id names an enumerator, a device and an instance. A
     * software device is enumerated by SWD, which leaves the caller's
     * enumerator name as the device part. An id with fewer than three parts
     * leaves the instance part empty, and the PnP manager then finds the
     * device key it has just created and reports a device that already
     * exists.
     */
    if (FAILED(StringCchPrintfW(InstanceId, ARRAYSIZE(InstanceId), L"SWD\\%s\\%s",
                                pszEnumeratorName, pCreateInfo->pszInstanceId)))
        return E_INVALIDARG;

    /*
     * An id that is live belongs to a device somebody else still holds. A
     * second handle to it would be a second owner, and whichever closed first
     * would take the device away from the other. Windows was measured
     * creating an id again after its device was closed, which is the case
     * below, but not while it was still live; until that is measured too,
     * refuse, because a refusal is the answer a caller can act on.
     */
    if (CM_Locate_DevNodeW(&Existing, InstanceId,
                           CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS)
    {
        WARN("%s is already a live device\n", debugstr_w(InstanceId));
        return HRESULT_FROM_WIN32(ERROR_DEVINST_ALREADY_EXISTS);
    }

    /* A node needs a parent, and the root is the parent of a device that has
     * no hardware above it. */
    if (pszParentDeviceInstance != NULL)
        cr = CM_Locate_DevNodeW(&Parent, (DEVINSTID_W)pszParentDeviceInstance,
                                CM_LOCATE_DEVNODE_PHANTOM);
    else
        cr = CM_Locate_DevNodeW(&Parent, NULL, CM_LOCATE_DEVNODE_NORMAL);

    if (cr != CR_SUCCESS)
    {
        WARN("the parent %s is not in the tree: 0x%lx\n",
             debugstr_w(pszParentDeviceInstance), cr);
        return SwpConfigRetToHResult(cr);
    }

    Device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Device));
    if (Device == NULL)
        return E_OUTOFMEMORY;

    cr = CM_Create_DevNodeW(&DevInst, InstanceId, Parent,
                            CM_CREATE_DEVNODE_PHANTOM);
    if (cr == CR_ALREADY_SUCH_DEVNODE)
    {
        /*
         * Closing a software device leaves its key behind, so an id used
         * before is still in the tree as a phantom. Creating it again adds
         * that same device back, which is what Windows does with a repeated
         * id, rather than refusing the caller a device it used to have. It is
         * not live, or the check above would have refused it.
         */
        Existed = TRUE;
        cr = CM_Locate_DevNodeW(&DevInst, InstanceId, CM_LOCATE_DEVNODE_PHANTOM);
    }

    if (cr != CR_SUCCESS)
    {
        HeapFree(GetProcessHeap(), 0, Device);
        return SwpConfigRetToHResult(cr);
    }

    Device->Existed = Existed;

    /*
     * Everything below comes from the caller: the hardware ids a driver is
     * matched against, the ids and text the device is described by, and the
     * caller's own properties. A property the caller asked for and did not
     * get is a property it will act as though the device has, so one rule
     * covers all of them: the device is undone and the failure is returned,
     * rather than reported beside a handle to a device that is missing part
     * of what was asked for.
     */
    cr = CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_HARDWAREID,
                                           (PVOID)pCreateInfo->pszzHardwareIds,
                                           SwpMultiSzSize(pCreateInfo->pszzHardwareIds),
                                           0);
    if (cr != CR_SUCCESS)
        goto Failed;

    if (pCreateInfo->pszzCompatibleIds != NULL)
    {
        cr = CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_COMPATIBLEIDS,
                                               (PVOID)pCreateInfo->pszzCompatibleIds,
                                               SwpMultiSzSize(pCreateInfo->pszzCompatibleIds),
                                               0);
        if (cr != CR_SUCCESS)
            goto Failed;
    }

    if (pCreateInfo->pszDeviceDescription != NULL)
    {
        cr = CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_DEVICEDESC,
                                               (PVOID)pCreateInfo->pszDeviceDescription,
                                               SwpStringSize(pCreateInfo->pszDeviceDescription),
                                               0);
        if (cr != CR_SUCCESS)
            goto Failed;
    }

    if (pCreateInfo->pszDeviceLocation != NULL)
    {
        cr = CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_LOCATION_INFORMATION,
                                               (PVOID)pCreateInfo->pszDeviceLocation,
                                               SwpStringSize(pCreateInfo->pszDeviceLocation),
                                               0);
        if (cr != CR_SUCCESS)
            goto Failed;
    }

    if (pCreateInfo->CapabilityFlags != SWDeviceCapabilitiesNone)
    {
        ULONG Caps = SwpCapabilitiesToDevCaps(pCreateInfo->CapabilityFlags);

        cr = CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_CAPABILITIES,
                                               &Caps, sizeof(Caps), 0);
        if (cr != CR_SUCCESS)
            goto Failed;
    }

    for (Index = 0; Index < cPropertyCount; Index++)
    {
        cr = CM_Set_DevNode_PropertyW(DevInst, &pProperties[Index].CompKey.Key,
                                      pProperties[Index].Type,
                                      pProperties[Index].Buffer,
                                      pProperties[Index].BufferSize, 0);
        if (cr != CR_SUCCESS)
        {
            WARN("property %lu of %lu was refused: 0x%lx\n", Index, cPropertyCount, cr);
            goto Failed;
        }
    }

    Device->ReferenceCount = 2;
    Device->DevInst = DevInst;
    Device->Lifetime = SWDeviceLifetimeHandle;
    Device->Callback = pCallback;
    Device->Context = pContext;
    StringCchCopyW(Device->InstanceId, ARRAYSIZE(Device->InstanceId), InstanceId);
    InitializeCriticalSection(&Device->Lock);

    /*
     * Suspended, so that the thread handle is stored before the thread can
     * run: the thread releases the last reference once the callback is done,
     * and that release closes this handle.
     */
    Device->Thread = CreateThread(NULL, 0, SwpCreationThread, Device,
                                  CREATE_SUSPENDED, NULL);
    if (Device->Thread == NULL)
    {
        DeleteCriticalSection(&Device->Lock);
        cr = CR_FAILURE;
        goto Failed;
    }

    /* The handle becomes one from here on: the thread is suspended, so
     * nothing has been able to use it before now. */
    Device->Signature = SW_DEVICE_SIGNATURE;

    /*
     * The caller's handle is stored before the thread starts, because the
     * callback is given the same handle and a caller that compares the two
     * reads its own variable while the callback runs. Starting the thread is
     * the last thing done here, so the callback ordinarily follows the
     * return; a caller preempted between the two can still see the callback
     * first, and nothing here depends on which way that falls.
     */
    *phSwDevice = (HSWDEVICE)Device;
    ResumeThread(Device->Thread);

    return S_OK;

Failed:
    hr = SwpConfigRetToHResult(cr);
    /*
     * Nothing was handed to the caller and the node was never made live. A
     * node this call brought into being goes away with its key, so that a
     * half-made device is not left for nothing to own; one that was already
     * there is only taken back out of the tree, because its key belongs to
     * the device that was closed earlier and holds that device's properties.
     */
    if (Device->Existed)
        SwpRemoveFromTree(DevInst);
    else
        CM_Uninstall_DevNode(DevInst, 0);
    HeapFree(GetProcessHeap(), 0, Device);
    return hr;
}

/*
 * @implemented
 */
VOID
WINAPI
SwDeviceClose(
    _In_ HSWDEVICE hSwDevice)
{
    PSW_DEVICE_HANDLE Device = SwpDeviceFromHandle(hSwDevice);

    TRACE("SwDeviceClose(%p)\n", hSwDevice);

    if (Device == NULL)
        return;

    EnterCriticalSection(&Device->Lock);

    /*
     * Closed before the creation thread has started the node, the node is
     * left as the phantom it still is and the thread will not start it: a
     * device that came live after its handle was closed would be one that
     * nothing owns and nothing removes.
     */
    Device->Closed = TRUE;

    /*
     * The default lifetime ties the device to this handle, so closing it
     * takes the node out of the tree. A device asked to outlive its handle is
     * left there for its parent to account for; that lifetime is what the API
     * documents, and unlike the rest of this file it has not been measured
     * against Windows.
     */
    if (Device->MadeLive && Device->Lifetime == SWDeviceLifetimeHandle)
    {
        CONFIGRET cr = SwpRemoveFromTree(Device->DevInst);

        if (cr != CR_SUCCESS)
            WARN("could not remove %s: 0x%lx\n",
                 debugstr_w(Device->InstanceId), cr);
    }

    LeaveCriticalSection(&Device->Lock);

    /*
     * The creation thread holds a reference of its own, so this frees the
     * handle only once that thread is done with it. Nothing here waits for
     * the thread: a caller is free to close the device from inside its own
     * creation callback, and waiting would be that thread waiting for itself.
     */
    SwpReleaseDevice(Device);
}

/*
 * @implemented
 */
HRESULT
WINAPI
SwDeviceSetLifetime(
    _In_ HSWDEVICE hSwDevice,
    _In_ SW_DEVICE_LIFETIME Lifetime)
{
    PSW_DEVICE_HANDLE Device = SwpDeviceFromHandle(hSwDevice);

    TRACE("SwDeviceSetLifetime(%p %u)\n", hSwDevice, Lifetime);

    if (Device == NULL)
        return E_HANDLE;

    if (Lifetime >= SWDeviceLifetimeMax)
        return E_INVALIDARG;

    Device->Lifetime = Lifetime;
    return S_OK;
}

/*
 * @implemented
 */
HRESULT
WINAPI
SwDeviceGetLifetime(
    _In_ HSWDEVICE hSwDevice,
    _Out_ PSW_DEVICE_LIFETIME pLifetime)
{
    PSW_DEVICE_HANDLE Device = SwpDeviceFromHandle(hSwDevice);

    TRACE("SwDeviceGetLifetime(%p %p)\n", hSwDevice, pLifetime);

    if (pLifetime == NULL)
        return E_POINTER;

    if (Device == NULL)
        return E_HANDLE;

    *pLifetime = Device->Lifetime;
    return S_OK;
}
