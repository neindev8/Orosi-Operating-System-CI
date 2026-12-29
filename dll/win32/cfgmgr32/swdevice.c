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
typedef struct _SW_DEVICE_HANDLE
{
    DEVINST DevInst;
    SW_DEVICE_LIFETIME Lifetime;
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
} SW_DEVICE_HANDLE, *PSW_DEVICE_HANDLE;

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
    HRESULT CallbackResult;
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

    cr = CM_Create_DevNodeW(&DevInst, InstanceId, Parent,
                            CM_CREATE_DEVNODE_PHANTOM);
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
        CM_Uninstall_DevNode(DevInst, 0);
        HeapFree(GetProcessHeap(), 0, Device);
        return hr;
    }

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
            CM_Uninstall_DevNode(DevInst, 0);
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
    CallbackResult = S_OK;
    if (pCreateInfo->CapabilityFlags & SWDeviceCapabilitiesDriverRequired)
    {
        cr = CM_Setup_DevNode(DevInst, CM_SETUP_DEVNODE_READY);
        if (cr != CR_SUCCESS)
        {
            WARN("no driver started for %s: 0x%lx\n", debugstr_w(InstanceId), cr);
            CallbackResult = SwpConfigRetToHResult(cr);
        }
    }

    *phSwDevice = (HSWDEVICE)Device;

    pCallback((HSWDEVICE)Device, CallbackResult, pContext, Device->InstanceId);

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

    if (Device == NULL)
        return;

    /*
     * The default lifetime ties the device to this handle, so closing it
     * takes the node away. A device asked to outlive its handle is left in
     * the tree for its parent to account for.
     */
    if (Device->Lifetime == SWDeviceLifetimeHandle)
    {
        CONFIGRET cr = CM_Uninstall_DevNode(Device->DevInst, 0);

        if (cr != CR_SUCCESS)
            WARN("could not remove %s: 0x%lx\n",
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
    PSW_DEVICE_HANDLE Device = (PSW_DEVICE_HANDLE)hSwDevice;

    TRACE("SwDeviceGetLifetime(%p %p)\n", hSwDevice, pLifetime);

    if (pLifetime == NULL)
        return E_POINTER;

    if (Device == NULL)
        return E_HANDLE;

    *pLifetime = Device->Lifetime;
    return S_OK;
}
