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
 */
#define SW_DEVICE_HANDLE_SIGNATURE 0x53574456 /* "SWDV" */

typedef struct _SW_DEVICE_HANDLE
{
    ULONG Signature;
    DEVINST DevInst;
    SW_DEVICE_LIFETIME Lifetime;
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    /*
     * The creation callback runs on another thread and is given this handle,
     * so the handle outlives whichever of the two finishes first: the caller
     * holds one count and the callback thread another, and the last to let
     * go frees it. Waiting for the callback instead would hang a caller that
     * closes from inside it, which is an ordinary thing to do on a failed
     * creation - the close would be on the callback thread, waiting for the
     * call it is inside.
     */
    LONG ReferenceCount;
    SW_DEVICE_CREATE_CALLBACK Callback;
    PVOID CallbackContext;
    HRESULT CreateResult;
} SW_DEVICE_HANDLE, *PSW_DEVICE_HANDLE;

/*
 * Gives up on a node this call has created, without erasing the record.
 *
 * The node may be new, but the key under it need not be: creating a device
 * whose instance id was used before reuses the key that close left behind,
 * with the properties the last creation set. Uninstalling deletes that,
 * where taking the node out of the tree leaves it - so a creation that fails
 * half way does not cost the caller what an earlier one wrote.
 *
 * Raised by nr-netadaptercx5's review of the same pattern on their series.
 */
static
VOID
SwpAbandonDevNode(
    _In_ DEVINST DevInst)
{
    CONFIGRET cr;

    cr = CM_Query_And_Remove_SubTreeW(DevInst, NULL, NULL, 0, CM_REMOVE_NO_RESTART);
    if (cr != CR_SUCCESS)
        WARN("could not remove the devnode being abandoned: 0x%lx\n", cr);

    cr = CmpDeregisterDevNode(DevInst);
    if (cr != CR_SUCCESS)
        WARN("could not deregister the devnode being abandoned: 0x%lx\n", cr);
}

/* Lets go of one count and frees the handle with the last of them. */
static
VOID
SwpReleaseDevice(
    _In_ PSW_DEVICE_HANDLE Device)
{
    if (InterlockedDecrement(&Device->ReferenceCount) == 0)
        /* If the callback thread is still running, its own count keeps the
     * handle alive until it returns - including when this close is that
     * callback. */
    SwpReleaseDevice(Device);
}

static
DWORD
WINAPI
SwpCreationCallbackThread(
    _In_ PVOID Parameter)
{
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)Parameter;

    Device->Callback((HSWDEVICE)Device, Device->CreateResult,
                     Device->CallbackContext, Device->InstanceId);

    /* The callback may have closed the handle; this count is what kept it
     * alive for the call above. */
    SwpReleaseDevice(Device);
    return 0;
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
    DEVINST Parent = 0, DevInst = 0;
    ULONG Index;
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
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

    /* The caller's own count. The callback thread takes a second one when
     * it is queued. */
    Device->ReferenceCount = 1;

    /*
     * Not created as a phantom: closing a handle leaves the registration
     * behind, so the same instance id is routinely created again, and a
     * phantom creation refuses any id whose key still exists. Creating it
     * normally reuses that key and refuses only a device that is already
     * present, which is the case that really is a duplicate.
     */
    cr = CM_Create_DevNodeW(&DevInst, InstanceId, Parent,
                            CM_CREATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS)
    {
        HeapFree(GetProcessHeap(), 0, Device);
        return SwpConfigRetToHResult(cr);
    }

    /* The hardware ids are what a driver is matched against, so they are the
     * one property this call cannot be useful without. */
    cr = CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_HARDWAREID,
                                           (PVOID)pCreateInfo->pszzHardwareIds,
                                           SwpMultiSzSize(pCreateInfo->pszzHardwareIds),
                                           0);
    if (cr != CR_SUCCESS)
    {
        hr = SwpConfigRetToHResult(cr);
        SwpAbandonDevNode(DevInst);
        HeapFree(GetProcessHeap(), 0, Device);
        return hr;
    }

    /*
     * The properties below are the creation structure's own, and a device is
     * still the device the caller asked for without its description or
     * location, so a failure to write one is logged by the call that failed
     * and does not undo the device. Properties the caller passes separately
     * are different: it asked for those by key and will read them back, so
     * one that cannot be set undoes the device instead.
     */
    if (pCreateInfo->pszzCompatibleIds != NULL)
    {
        CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_COMPATIBLEIDS,
                                          (PVOID)pCreateInfo->pszzCompatibleIds,
                                          SwpMultiSzSize(pCreateInfo->pszzCompatibleIds),
                                          0);
    }

    if (pCreateInfo->pszDeviceDescription != NULL)
    {
        CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_DEVICEDESC,
                                          (PVOID)pCreateInfo->pszDeviceDescription,
                                          (ULONG)((wcslen(pCreateInfo->pszDeviceDescription) + 1) * sizeof(WCHAR)),
                                          0);
    }

    if (pCreateInfo->pszDeviceLocation != NULL)
    {
        CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_LOCATION_INFORMATION,
                                          (PVOID)pCreateInfo->pszDeviceLocation,
                                          (ULONG)((wcslen(pCreateInfo->pszDeviceLocation) + 1) * sizeof(WCHAR)),
                                          0);
    }

    if (pCreateInfo->CapabilityFlags != SWDeviceCapabilitiesNone)
    {
        ULONG Caps = SwpCapabilitiesToDevCaps(pCreateInfo->CapabilityFlags);

        CM_Set_DevNode_Registry_PropertyW(DevInst, CM_DRP_CAPABILITIES,
                                          &Caps, sizeof(Caps), 0);
    }

    /*
     * The caller's own properties. A property it asked for and did not get is
     * a property it will act as though it has, so a failure here undoes the
     * device rather than being reported beside a handle that works.
     */
    for (Index = 0; Index < cPropertyCount; Index++)
    {
        cr = CM_Set_DevNode_PropertyW(DevInst, &pProperties[Index].CompKey.Key,
                                      pProperties[Index].Type,
                                      pProperties[Index].Buffer,
                                      pProperties[Index].BufferSize, 0);
        if (cr != CR_SUCCESS)
        {
            WARN("property %lu of %lu was refused: 0x%lx\n", Index, cPropertyCount, cr);
            hr = SwpConfigRetToHResult(cr);
            SwpAbandonDevNode(DevInst);
            HeapFree(GetProcessHeap(), 0, Device);
            return hr;
        }
    }

    Device->DevInst = DevInst;
    Device->Lifetime = SWDeviceLifetimeHandle;
    StringCchCopyW(Device->InstanceId, ARRAYSIZE(Device->InstanceId), InstanceId);

    /*
     * With a driver required, the node must be started before the caller can
     * use the device. A driver that does not start is the caller's to handle
     * and is reported through the callback, which is where this API reports
     * what happens once the node exists. The return value says only that
     * creation was begun, so it stays S_OK: a caller that was handed a
     * handle has something it must close, and a failed return would tell it
     * otherwise.
     */
    /*
     * Every software device is enumerated, whether or not it asks for a
     * driver: the node is created as a phantom and started here, and a node
     * that is never started stays a phantom, which means nothing is ever
     * matched to it and a caller waits for a device that cannot arrive.
     * SWDeviceCapabilitiesDriverRequired says only whether ending up without
     * a driver counts as a failure, not whether the device exists.
     *
     * Windows reports success to the callback either way, so the caller is
     * told the same here. A caller that needs to know whether a driver took
     * the device asks the device, not this call.
     */
    cr = CM_Setup_DevNode(DevInst, CM_SETUP_DEVNODE_READY);
    if (cr != CR_SUCCESS)
    {
        WARN("%s was created but not started: 0x%lx\n", debugstr_w(InstanceId), cr);
    }

    Device->Signature = SW_DEVICE_HANDLE_SIGNATURE;
    Device->Callback = pCallback;
    Device->CallbackContext = pContext;
    Device->CreateResult = S_OK;

    *phSwDevice = (HSWDEVICE)Device;

    /*
     * The callback runs after this call returns and on another thread, as it
     * does on Windows. A caller is free to hold a lock across the call and
     * take it again in the callback, which a callback made from inside the
     * call would deadlock.
     */
    /* The thread's own count, taken before it can run: once queued, the work
     * item may be inside the callback before this call returns, and the
     * callback may close the handle. */
    InterlockedIncrement(&Device->ReferenceCount);

    if (!QueueUserWorkItem(SwpCreationCallbackThread, Device, WT_EXECUTEDEFAULT))
    {
        /* Nothing will report the device if the callback cannot be queued,
         * and a device nobody is told about is not a device. */
        WARN("the creation callback could not be queued for %s\n",
             debugstr_w(InstanceId));
        *phSwDevice = NULL;
        SwpAbandonDevNode(DevInst);
        /* Nothing was queued, so the count taken for it goes back, and the
         * caller's with it: it never received the handle. */
        InterlockedDecrement(&Device->ReferenceCount);
        SwpReleaseDevice(Device);
        return HRESULT_FROM_WIN32(GetLastError());
    }

    return S_OK;
}

/*
 * @implemented
 */
VOID
WINAPI
SwDeviceClose(
    _In_ HSWDEVICE hSwDevice)
{
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)hSwDevice;

    TRACE("SwDeviceClose(%p)\n", hSwDevice);

    /* A handle that was already closed, or was never one, is refused rather
     * than taken apart. */
    if (Device == NULL || Device->Signature != SW_DEVICE_HANDLE_SIGNATURE)
        return;

    Device->Signature = 0;


    /*
     * The default lifetime ties the device to this handle, so closing it
     * takes the node away. A device asked to outlive its handle is left in
     * the tree for its parent to account for.
     */
    if (Device->Lifetime == SWDeviceLifetimeHandle)
    {
        /*
         * Closing takes the device out of the live tree and leaves its key
         * behind, so it is still findable as a phantom afterwards. That is
         * what Windows does, with and without RemoveOnRelease, and it is
         * what lets the same instance id be created again: uninstalling the
         * node outright would delete properties the next creation is
         * entitled to find.
         */
        /*
         * Nothing is to be restarted: the caller has closed its device and
         * the node is on its way out, so letting PnP bring the stack back up
         * under it would only be work undone.
         */
        CONFIGRET cr = CM_Query_And_Remove_SubTreeW(Device->DevInst, NULL, NULL, 0,
                                                    CM_REMOVE_NO_RESTART);

        if (cr != CR_SUCCESS)
            WARN("could not remove %s from the tree: 0x%lx\n",
                 debugstr_w(Device->InstanceId), cr);

        /*
         * A remove request only brings the node to the removed state. The
         * root bus goes on listing it, so it is still located as a present
         * device and the same instance id cannot be created again - which
         * is the whole point of closing it. Deregistering is what takes it
         * out of the bus's list, and it leaves the key and the properties
         * alone, which is what the next creation needs to find.
         */
        cr = CmpDeregisterDevNode(Device->DevInst);
        if (cr != CR_SUCCESS)
            WARN("could not deregister %s: 0x%lx\n",
                 debugstr_w(Device->InstanceId), cr);
    }

    HeapFree(GetProcessHeap(), 0, Device);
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
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)hSwDevice;

    TRACE("SwDeviceSetLifetime(%p %u)\n", hSwDevice, Lifetime);

    if (Device == NULL || Device->Signature != SW_DEVICE_HANDLE_SIGNATURE)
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
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)hSwDevice;

    TRACE("SwDeviceGetLifetime(%p %p)\n", hSwDevice, pLifetime);

    if (pLifetime == NULL)
        return E_POINTER;

    if (Device == NULL || Device->Signature != SW_DEVICE_HANDLE_SIGNATURE)
        return E_HANDLE;

    *pLifetime = Device->Lifetime;
    return S_OK;
}
