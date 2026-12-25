/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/legacy/wdmaud/mmixer.c
 * PURPOSE:         WDM Legacy Mixer
 * PROGRAMMER:      Johannes Anderwald
 */

#include "wdmaud.h"

#include <mmixer.h>
#include <wdmguid.h>

#define NDEBUG
#include <debug.h>

PVOID Alloc(ULONG NumBytes);
MIXER_STATUS Close(HANDLE hDevice);
VOID Free(PVOID Block);
VOID Copy(PVOID Src, PVOID Dst, ULONG NumBytes);
MIXER_STATUS Open(IN LPWSTR DevicePath, OUT PHANDLE hDevice);
MIXER_STATUS Control(IN HANDLE hMixer, IN ULONG dwIoControlCode, IN PVOID lpInBuffer, IN ULONG nInBufferSize, OUT PVOID lpOutBuffer, ULONG nOutBufferSize, PULONG lpBytesReturned);
MIXER_STATUS Enum(IN  PVOID EnumContext, IN  ULONG DeviceIndex, OUT LPWSTR * DeviceName, OUT PHANDLE OutHandle, OUT PHANDLE OutKey);
MIXER_STATUS OpenKey(IN HANDLE hKey, IN LPWSTR SubKey, IN ULONG DesiredAccess, OUT PHANDLE OutKey);
MIXER_STATUS CloseKey(IN HANDLE hKey);
MIXER_STATUS QueryKeyValue(IN HANDLE hKey, IN LPWSTR KeyName, OUT PVOID * ResultBuffer, OUT PULONG ResultLength, OUT PULONG KeyType);
PVOID AllocEventData(IN ULONG ExtraSize);
VOID FreeEventData(IN PVOID EventData);

MIXER_CONTEXT MixerContext =
{
    sizeof(MIXER_CONTEXT),
    NULL,
    Alloc,
    Control,
    Free,
    Open,
    Close,
    Copy,
    OpenKey,
    QueryKeyValue,
    CloseKey,
    AllocEventData,
    FreeEventData
};

GUID CategoryGuid = {STATIC_KSCATEGORY_AUDIO};

static LIST_ENTRY WdmAudFilterList = {&WdmAudFilterList, &WdmAudFilterList};

MIXER_STATUS
QueryKeyValue(
    IN HANDLE hKey,
    IN LPWSTR lpKeyName,
    OUT PVOID * ResultBuffer,
    OUT PULONG ResultLength,
    OUT PULONG KeyType)
{
    NTSTATUS Status;
    UNICODE_STRING KeyName;
    ULONG Length;
    PKEY_VALUE_PARTIAL_INFORMATION PartialInformation;

    /* initialize key name */
    RtlInitUnicodeString(&KeyName, lpKeyName);

    /* now query MatchingDeviceId key */
    Status = ZwQueryValueKey(hKey, &KeyName, KeyValuePartialInformation, NULL, 0, &Length);

    /* check for success */
    if (Status != STATUS_BUFFER_TOO_SMALL)
        return MM_STATUS_UNSUCCESSFUL;

    /* allocate a buffer for key data */
    PartialInformation = AllocateItem(NonPagedPool, Length);

    if (!PartialInformation)
        return MM_STATUS_NO_MEMORY;


    /* now query MatchingDeviceId key */
    Status = ZwQueryValueKey(hKey, &KeyName, KeyValuePartialInformation, PartialInformation, Length, &Length);

    /* check for success */
    if (!NT_SUCCESS(Status))
    {
        FreeItem(PartialInformation);
        return MM_STATUS_UNSUCCESSFUL;
    }

    if (KeyType)
    {
        /* return key type */
        *KeyType = PartialInformation->Type;
    }

    if (ResultLength)
    {
        /* return data length */
        *ResultLength = PartialInformation->DataLength;
    }

    *ResultBuffer = AllocateItem(NonPagedPool, PartialInformation->DataLength);
    if (!*ResultBuffer)
    {
        /* not enough memory */
        FreeItem(PartialInformation);
        return MM_STATUS_NO_MEMORY;
    }

    /* copy key value */
    RtlMoveMemory(*ResultBuffer, PartialInformation->Data, PartialInformation->DataLength);

    /* free key info */
    FreeItem(PartialInformation);

    return MM_STATUS_SUCCESS;
}

MIXER_STATUS
OpenKey(
    IN HANDLE hKey,
    IN LPWSTR lpSubKeyName,
    IN ULONG DesiredAccess,
    OUT PHANDLE OutKey)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING SubKeyName;
    NTSTATUS Status;

    /* initialize sub key name */
    RtlInitUnicodeString(&SubKeyName, lpSubKeyName);

    /* initialize key attributes */
    InitializeObjectAttributes(&ObjectAttributes, &SubKeyName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_OPENIF, hKey, NULL);

    /* open the key */
    Status = ZwOpenKey(OutKey, DesiredAccess, &ObjectAttributes);

    if (NT_SUCCESS(Status))
        return MM_STATUS_SUCCESS;
    else
        return MM_STATUS_UNSUCCESSFUL;
}

MIXER_STATUS
CloseKey(
    IN HANDLE hKey)
{
    if (ZwClose(hKey) == STATUS_SUCCESS)
        return MM_STATUS_SUCCESS;
    else
        return MM_STATUS_UNSUCCESSFUL;
}


PVOID Alloc(ULONG NumBytes)
{
    return AllocateItem(NonPagedPool, NumBytes);
}

static
VOID
WdmAudCloseFilterFile(
    _Inout_ PWDMAUD_FILTER Filter)
{
    PAGED_CODE();
    ASSERT((Filter->FileObject == NULL) == (Filter->Handle == NULL));

    if (Filter->FileObject)
    {
        ObDereferenceObject(Filter->FileObject);
        ZwClose(Filter->Handle);
        Filter->FileObject = NULL;
        Filter->Handle = NULL;
    }
}

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE WdmAudFilterRemovalCallback;

static
NTSTATUS
WdmAudOpenFilterFile(
    _Inout_ PWDMAUD_FILTER Filter)
{
    NTSTATUS Status;

    PAGED_CODE();
    ASSERT(Filter->FileObject == NULL && Filter->Notification == NULL);

    Status = OpenDevice(Filter->DeviceName, &Filter->Handle, &Filter->FileObject);
    if (!NT_SUCCESS(Status))
    {
        Filter->Handle = NULL;
        Filter->FileObject = NULL;
        return Status;
    }

    Filter->NotificationFile = Filter->FileObject;
    Status = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange,
                                            0,
                                            Filter->FileObject,
                                            Filter->DriverObject,
                                            WdmAudFilterRemovalCallback,
                                            Filter,
                                            &Filter->Notification);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("WDMAUD: no removal notification for %S: %x\n", Filter->DeviceName, Status);
        Filter->Notification = NULL;
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
WdmAudFilterRemovalCallback(
    _In_ PVOID NotificationStructure,
    _Inout_opt_ PVOID Context)
{
    PTARGET_DEVICE_REMOVAL_NOTIFICATION Event = NotificationStructure;
    PWDMAUD_FILTER Filter = Context;
    PVOID Previous = NULL;
    NTSTATUS Status;

    PAGED_CODE();
    ASSERT(Filter != NULL);

    KeWaitForSingleObject(&Filter->Lock, Executive, KernelMode, FALSE, NULL);

    /* Unregistering does not wait: a late event of an earlier registration names another file */
    if (Filter->Notification && Event->FileObject == Filter->NotificationFile)
    {
        if (IsEqualGUIDAligned(&Event->Event, &GUID_TARGET_DEVICE_QUERY_REMOVE))
        {
            WdmAudCloseFilterFile(Filter);
        }
        else if (IsEqualGUIDAligned(&Event->Event, &GUID_TARGET_DEVICE_REMOVE_CANCELLED))
        {
            if (!Filter->FileObject)
            {
                Previous = Filter->Notification;
                Filter->Notification = NULL;
                Status = WdmAudOpenFilterFile(Filter);
                if (!NT_SUCCESS(Status))
                {
                    DPRINT1("WDMAUD: failed to reopen %S: %x\n", Filter->DeviceName, Status);
                    InterlockedExchange(&Filter->DeviceExtension->MixerOutdated, TRUE);
                }
            }
        }
        else if (IsEqualGUIDAligned(&Event->Event, &GUID_TARGET_DEVICE_REMOVE_COMPLETE))
        {
            WdmAudCloseFilterFile(Filter);
            Previous = Filter->Notification;
            Filter->Notification = NULL;
            InterlockedExchange(&Filter->DeviceExtension->MixerOutdated, TRUE);
        }
    }

    KeReleaseMutex(&Filter->Lock, FALSE);

    if (Previous)
        IoUnregisterPlugPlayNotification(Previous);

    return STATUS_SUCCESS;
}

MIXER_STATUS
Close(HANDLE hDevice)
{
    PWDMAUD_FILTER Filter = hDevice;
    PVOID Notification;

    PAGED_CODE();

    KeWaitForSingleObject(&Filter->Lock, Executive, KernelMode, FALSE, NULL);
    WdmAudCloseFilterFile(Filter);
    Notification = Filter->Notification;
    Filter->Notification = NULL;
    KeReleaseMutex(&Filter->Lock, FALSE);

    if (Notification)
        IoUnregisterPlugPlayNotification(Notification);

    return MM_STATUS_SUCCESS;
}

static
NTSTATUS
WdmAudOpenFilter(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ LPCWSTR DeviceName,
    _Out_ PHANDLE OutHandle)
{
    PWDMAUD_FILTER Filter = NULL;
    PLIST_ENTRY Entry;
    NTSTATUS Status;
    SIZE_T Size;

    PAGED_CODE();
    ASSERT(((PWDMAUD_DEVICE_EXTENSION)DeviceObject->DeviceExtension)->MixerLock.OwnerThread == KeGetCurrentThread());

    for (Entry = WdmAudFilterList.Flink; Entry != &WdmAudFilterList; Entry = Entry->Flink)
    {
        Filter = CONTAINING_RECORD(Entry, WDMAUD_FILTER, Entry);
        if (!_wcsicmp(Filter->DeviceName, DeviceName))
            break;
    }

    if (Entry == &WdmAudFilterList)
    {
        Size = (wcslen(DeviceName) + 1) * sizeof(WCHAR);
        Filter = AllocateItem(NonPagedPool, FIELD_OFFSET(WDMAUD_FILTER, DeviceName) + Size);
        if (!Filter)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlZeroMemory(Filter, FIELD_OFFSET(WDMAUD_FILTER, DeviceName));
        KeInitializeMutex(&Filter->Lock, 0);
        Filter->DeviceExtension = DeviceObject->DeviceExtension;
        Filter->DriverObject = DeviceObject->DriverObject;
        RtlCopyMemory(Filter->DeviceName, DeviceName, Size);
        InsertTailList(&WdmAudFilterList, &Filter->Entry);
    }

    KeWaitForSingleObject(&Filter->Lock, Executive, KernelMode, FALSE, NULL);
    Status = Filter->FileObject ? STATUS_DEVICE_BUSY : WdmAudOpenFilterFile(Filter);
    KeReleaseMutex(&Filter->Lock, FALSE);

    if (NT_SUCCESS(Status))
        *OutHandle = Filter;

    return Status;
}

VOID
Free(PVOID Block)
{
    FreeItem(Block);
}

VOID
Copy(PVOID Src, PVOID Dst, ULONG NumBytes)
{
    RtlMoveMemory(Src, Dst, NumBytes);
}

MIXER_STATUS
Open(
    IN LPWSTR DevicePath,
    OUT PHANDLE hDevice)
{
    if (WdmAudOpenSysAudioDevice(DevicePath, hDevice) == STATUS_SUCCESS)
        return MM_STATUS_SUCCESS;
    else
        return MM_STATUS_UNSUCCESSFUL;
}

MIXER_STATUS
Control(
    IN HANDLE hMixer,
    IN ULONG dwIoControlCode,
    IN PVOID lpInBuffer,
    IN ULONG nInBufferSize,
    OUT PVOID lpOutBuffer,
    ULONG nOutBufferSize,
    PULONG lpBytesReturned)
{
    PWDMAUD_FILTER Filter = hMixer;
    NTSTATUS Status = STATUS_DEVICE_NOT_CONNECTED;

    if (!Filter)
        return MM_STATUS_UNSUCCESSFUL;

    /* The lock keeps the file open for the request, and a removal waits for the request */
    KeWaitForSingleObject(&Filter->Lock, Executive, KernelMode, FALSE, NULL);
    if (Filter->FileObject)
        Status = KsSynchronousIoControlDevice(Filter->FileObject, KernelMode, dwIoControlCode, lpInBuffer, nInBufferSize, lpOutBuffer, nOutBufferSize, lpBytesReturned);
    KeReleaseMutex(&Filter->Lock, FALSE);

    if (Status == STATUS_MORE_ENTRIES || Status == STATUS_BUFFER_OVERFLOW || Status == STATUS_BUFFER_TOO_SMALL)
    {
        /* more data is available */
        return MM_STATUS_MORE_ENTRIES;
    }
    else if (Status == STATUS_SUCCESS)
    {
        /* operation succeeded */
        return MM_STATUS_SUCCESS;
    }
    else
    {
        DPRINT("Failed with %lx\n", Status);
        return MM_STATUS_UNSUCCESSFUL;
    }
}

MIXER_STATUS
Enum(
    IN  PVOID EnumContext,
    IN  ULONG DeviceIndex,
    OUT LPWSTR * DeviceName,
    OUT PHANDLE OutHandle,
    OUT PHANDLE OutKey)
{
    PDEVICE_OBJECT DeviceObject;
    ULONG DeviceCount;
    NTSTATUS Status;
    UNICODE_STRING KeyName;

    /* get enumeration context */
    DeviceObject = (PDEVICE_OBJECT)EnumContext;

    /* get device count */
    DeviceCount = GetSysAudioDeviceCount(DeviceObject);
    DPRINT("WDMAUD: Enum index %lu sysaudio count %lu\n",
            DeviceIndex,
            DeviceCount);

    if (DeviceIndex >= DeviceCount)
    {
        /* no more devices */
        return MM_STATUS_NO_MORE_DEVICES;
    }

    /* get device name */
    Status = GetSysAudioDevicePnpName(DeviceObject, DeviceIndex, DeviceName);

    if (!NT_SUCCESS(Status))
    {
        /* failed to retrieve device name */
        DPRINT1("WDMAUD: GetSysAudioDevicePnpName(%lu) failed %x\n",
                DeviceIndex,
                Status);
        return MM_STATUS_UNSUCCESSFUL;
    }

    DPRINT("WDMAUD: Enum device %lu name %S\n", DeviceIndex, *DeviceName);

    /* initialize key name */
    RtlInitUnicodeString(&KeyName, *DeviceName);

    /* open device interface key */
    Status = IoOpenDeviceInterfaceRegistryKey(&KeyName, GENERIC_READ | GENERIC_WRITE, OutKey);

    if (!NT_SUCCESS(Status))
    {
        *OutKey = NULL;
    }

#if 0
    if (!NT_SUCCESS(Status))
    {
        /* failed to open key */
        DPRINT("IoOpenDeviceInterfaceRegistryKey failed with %lx\n", Status);
        FreeItem(*DeviceName);
        return MM_STATUS_UNSUCCESSFUL;
    }
#endif

    /* open device handle */
    Status = WdmAudOpenFilter(DeviceObject, *DeviceName, OutHandle);
    if (!NT_SUCCESS(Status))
    {
        /* failed to open device */
        DPRINT1("WDMAUD: OpenDevice(%S) failed %x\n", *DeviceName, Status);
        if (*OutKey)
            ZwClose(*OutKey);
        FreeItem(*DeviceName);
        return MM_STATUS_UNSUCCESSFUL;
    }

    return MM_STATUS_SUCCESS;
}

PVOID
AllocEventData(
    IN ULONG ExtraSize)
{
    PKSEVENTDATA Data = (PKSEVENTDATA)AllocateItem(NonPagedPool, sizeof(KSEVENTDATA) + ExtraSize);
    if (!Data)
        return NULL;

    Data->EventObject.Event = AllocateItem(NonPagedPool, sizeof(KEVENT));
    if (!Data->EventHandle.Event)
    {
        FreeItem(Data);
        return NULL;
    }

    KeInitializeEvent(Data->EventObject.Event, NotificationEvent, FALSE);

    Data->NotificationType = KSEVENTF_EVENT_HANDLE;
    return Data;
}

VOID
FreeEventData(IN PVOID EventData)
{
    PKSEVENTDATA Data = (PKSEVENTDATA)EventData;

    FreeItem(Data->EventHandle.Event);
    FreeItem(Data);
}

VOID
CALLBACK
EventCallback(
    IN PVOID MixerEventContext,
    IN HANDLE hMixer,
    IN ULONG NotificationType,
    IN ULONG Value)
{
    PWDMAUD_CLIENT ClientInfo = MixerEventContext;
    PEVENT_ENTRY Entry;
    ULONG Index;
    KIRQL OldIrql;

    Entry = AllocateItem(NonPagedPool, sizeof(EVENT_ENTRY));
    if (!Entry)
        return;

    Entry->NotificationType = NotificationType;
    Entry->Value = Value;
    Entry->hMixer = hMixer;

    KeAcquireSpinLock(&ClientInfo->DeviceExtension->Lock, &OldIrql);

    for (Index = 0; Index < ClientInfo->NumPins; Index++)
    {
        if (ClientInfo->hPins[Index].Handle == hMixer && ClientInfo->hPins[Index].Type == MIXER_DEVICE_TYPE)
        {
            if (ClientInfo->hPins[Index].NotifyEvent)
            {
                InsertTailList(&ClientInfo->MixerEventList, &Entry->Entry);
                KeSetEvent(ClientInfo->hPins[Index].NotifyEvent, 0, FALSE);
                Entry = NULL;
            }
            break;
        }
    }

    KeReleaseSpinLock(&ClientInfo->DeviceExtension->Lock, OldIrql);

    if (Entry)
        FreeItem(Entry);
}


NTSTATUS
WdmAudMixerInitialize(
    IN PDEVICE_OBJECT DeviceObject)
{
    MIXER_STATUS Status;

    /* initialize the mixer library */
    Status = MMixerInitialize(&MixerContext, Enum, (PVOID)DeviceObject);

    if (Status != MM_STATUS_SUCCESS)
    {
        /* failed to initialize mmixer library */
        DPRINT("MMixerInitialize failed with %lx\n", Status);
    }

    return Status;
}

NTSTATUS
WdmAudMixerCapabilities(
    IN PDEVICE_OBJECT DeviceObject,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo,
    IN PWDMAUD_DEVICE_EXTENSION DeviceExtension)
{
    if (MMixerGetCapabilities(&MixerContext, DeviceInfo->DeviceIndex, &DeviceInfo->u.MixCaps) == MM_STATUS_SUCCESS)
        return STATUS_SUCCESS;

    return STATUS_INVALID_PARAMETER;
}

NTSTATUS
WdmAudControlOpenMixer(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    HANDLE hMixer;
    WDMAUD_HANDLE Handle;
    MIXER_STATUS MixerStatus;
    //PWDMAUD_DEVICE_EXTENSION DeviceExtension;
    NTSTATUS Status;
    PKEVENT EventObject = NULL;

    DPRINT("WdmAudControlOpenMixer\n");

    //DeviceExtension = (PWDMAUD_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    if (DeviceInfo->u.hNotifyEvent)
    {
        Status = ObReferenceObjectByHandle(DeviceInfo->u.hNotifyEvent, EVENT_MODIFY_STATE, *ExEventObjectType, UserMode, (LPVOID*)&EventObject, NULL);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Invalid notify event passed %p from client %p\n", DeviceInfo->u.hNotifyEvent, ClientInfo);
            return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, 0);
        }
    }

    KeWaitForSingleObject(&ClientInfo->DeviceExtension->MixerLock, Executive, KernelMode, FALSE, NULL);
    MixerStatus = MMixerOpen(&MixerContext, DeviceInfo->DeviceIndex, ClientInfo, EventCallback, &hMixer);
    KeReleaseMutex(&ClientInfo->DeviceExtension->MixerLock, FALSE);

    if (MixerStatus != MM_STATUS_SUCCESS)
    {
        if (EventObject)
            ObDereferenceObject(EventObject);
        DPRINT1("Failed to open mixer\n");
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, 0);
    }

    RtlZeroMemory(&Handle, sizeof(Handle));
    Handle.Handle = hMixer;
    Handle.Type = MIXER_DEVICE_TYPE;
    Handle.DeviceIndex = DeviceInfo->DeviceIndex;
    Handle.NotifyEvent = EventObject;

    if (!NT_SUCCESS(WdmAudInsertHandle(ClientInfo, &Handle)))
    {
        WdmAudCloseMixer(ClientInfo, &Handle);
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, sizeof(WDMAUD_DEVICE_INFO));
    }

    DeviceInfo->hDevice = hMixer;

    return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
}

BOOLEAN
WdmAudCloseMixer(
    IN PWDMAUD_CLIENT ClientInfo,
    IN PWDMAUD_HANDLE Handle)
{
    BOOLEAN Closed = TRUE;
    MIXER_STATUS Status;

    KeWaitForSingleObject(&ClientInfo->DeviceExtension->MixerLock, Executive, KernelMode, FALSE, NULL);
    Status = MMixerClose(&MixerContext, Handle->DeviceIndex, ClientInfo, EventCallback);
    KeReleaseMutex(&ClientInfo->DeviceExtension->MixerLock, FALSE);

    if (Status != MM_STATUS_SUCCESS)
    {
        DPRINT1("Failed to close mixer %lu\n", Handle->DeviceIndex);
        Closed = FALSE;
    }

    if (Handle->NotifyEvent)
        ObDereferenceObject(Handle->NotifyEvent);

    return Closed;
}

static
NTSTATUS
WdmAudCopyCallerData(
    _In_ PVOID CallerBuffer,
    _Inout_ PVOID Buffer,
    _In_ SIZE_T Size,
    _In_ BOOLEAN ToCaller)
{
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY
    {
        if (ToCaller)
        {
            ProbeForWrite(CallerBuffer, Size, sizeof(UCHAR));
            RtlCopyMemory(CallerBuffer, Buffer, Size);
        }
        else
        {
            ProbeForRead(CallerBuffer, Size, sizeof(UCHAR));
            RtlCopyMemory(Buffer, CallerBuffer, Size);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

static
BOOLEAN
WdmAudGetControlDataSize(
    _In_ ULONG MixerIndex,
    _In_ ULONG Flags,
    _In_ BOOLEAN Set,
    _In_ const MIXERCONTROLDETAILS *Details,
    _Out_ PULONG Size,
    _Out_ PBOOLEAN Selector)
{
    MIXERLINECONTROLSW Controls;
    MIXERCONTROLW Control;
    ULONG Count, ItemSize = sizeof(MIXERCONTROLDETAILS_UNSIGNED);

    RtlZeroMemory(&Controls, sizeof(Controls));
    Controls.cbStruct = sizeof(Controls);
    Controls.dwControlID = Details->dwControlID;
    Controls.cControls = 1;
    Controls.cbmxctrl = sizeof(Control);
    Controls.pamxctrl = &Control;
    if (MMixerGetLineControls(&MixerContext, NULL, MixerIndex, MIXER_GETLINECONTROLSF_ONEBYID, &Controls) != MM_STATUS_SUCCESS)
        return FALSE;

    *Selector = Control.dwControlType == MIXERCONTROL_CONTROLTYPE_MUX;
    if (*Selector)
    {
        Count = Control.cMultipleItems;
        if (Details->cMultipleItems != Count)
            return FALSE;

        if (!Set && (Flags & MIXER_GETCONTROLDETAILSF_QUERYMASK) == MIXER_GETCONTROLDETAILSF_LISTTEXT)
            ItemSize = sizeof(MIXERCONTROLDETAILS_LISTTEXTW);
        else if (Set && (Flags & MIXER_SETCONTROLDETAILSF_QUERYMASK) != MIXER_SETCONTROLDETAILSF_VALUE)
            return FALSE;
    }
    else
    {
        Count = Details->cChannels;
    }

    if (Details->cbDetails != ItemSize || !Count || Count > WDMAUD_MAX_MIXER_ITEMS)
        return FALSE;

    *Size = Count * ItemSize;
    return TRUE;
}

static
NTSTATUS
WdmAudControlDetails(
    _In_ PWDMAUD_CLIENT ClientInfo,
    _In_ const WDMAUD_DEVICE_INFO *DeviceInfo,
    _In_ BOOLEAN Set)
{
    MIXERCONTROLDETAILS Details = DeviceInfo->u.MixDetails;
    ULONG Flags = DeviceInfo->Flags & ~MIXER_OBJECTF_HMIXER;
    ULONG MixerIndex = (ULONG)DeviceInfo->DeviceIndex;
    LPMIXERCONTROLDETAILS_BOOLEAN Values;
    ULONG Size, Index, Selected = 0;
    PVOID CallerData = Details.paDetails;
    MIXER_STATUS MixerStatus;
    BOOLEAN Selector;
    NTSTATUS Status;

    if (!CallerData || !WdmAudGetControlDataSize(MixerIndex, Flags, Set, &Details, &Size, &Selector))
        return STATUS_UNSUCCESSFUL;

    Details.paDetails = AllocateItem(NonPagedPool, Size);
    if (!Details.paDetails)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = WdmAudCopyCallerData(CallerData, Details.paDetails, Size, FALSE);
    if (NT_SUCCESS(Status) && Set && Selector)
    {
        Values = Details.paDetails;
        for (Index = 0; Index < Size / sizeof(*Values); Index++)
        {
            if (Values[Index].fValue)
                Selected++;
        }

        if (Selected != 1)
            Status = STATUS_UNSUCCESSFUL;
    }

    if (NT_SUCCESS(Status))
    {
        if (Set)
        {
            KeWaitForSingleObject(&ClientInfo->DeviceExtension->MixerLock, Executive, KernelMode, FALSE, NULL);
            MixerStatus = MMixerSetControlDetails(&MixerContext, NULL, MixerIndex, Flags, &Details);
            KeReleaseMutex(&ClientInfo->DeviceExtension->MixerLock, FALSE);
        }
        else
        {
            MixerStatus = MMixerGetControlDetails(&MixerContext, NULL, MixerIndex, Flags, &Details);
        }

        if (MixerStatus != MM_STATUS_SUCCESS)
            Status = STATUS_UNSUCCESSFUL;
        else if (!Set)
            Status = WdmAudCopyCallerData(CallerData, Details.paDetails, Size, TRUE);
    }

    FreeItem(Details.paDetails);
    return Status;
}

NTSTATUS
NTAPI
WdmAudGetControlDetails(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    return SetIrpIoStatus(Irp, WdmAudControlDetails(ClientInfo, DeviceInfo, FALSE), sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
NTAPI
WdmAudGetLineInfo(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    MIXER_STATUS Status;

    /* clear hmixer type flag */
    DeviceInfo->Flags &= ~MIXER_OBJECTF_HMIXER;

    /* query mixer library */
    Status = MMixerGetLineInfo(&MixerContext, DeviceInfo->hDevice, DeviceInfo->DeviceIndex, DeviceInfo->Flags, &DeviceInfo->u.MixLine);

    if (Status == MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
    else
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
NTAPI
WdmAudGetLineControls(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    MIXERLINECONTROLSW Controls = DeviceInfo->u.MixControls;
    ULONG Flags = DeviceInfo->Flags & ~MIXER_OBJECTF_HMIXER;
    LPMIXERCONTROLW CallerControls = Controls.pamxctrl;
    NTSTATUS Status = STATUS_UNSUCCESSFUL;
    ULONG Size;

    if ((Flags & MIXER_GETLINECONTROLSF_QUERYMASK) != MIXER_GETLINECONTROLSF_ALL)
        Controls.cControls = 1;

    if (!CallerControls ||
        Controls.cbmxctrl != sizeof(MIXERCONTROLW) ||
        !Controls.cControls ||
        Controls.cControls > WDMAUD_MAX_MIXER_ITEMS)
    {
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, sizeof(WDMAUD_DEVICE_INFO));
    }

    Size = Controls.cControls * sizeof(MIXERCONTROLW);
    Controls.pamxctrl = AllocateItem(NonPagedPool, Size);
    if (!Controls.pamxctrl)
        return SetIrpIoStatus(Irp, STATUS_INSUFFICIENT_RESOURCES, sizeof(WDMAUD_DEVICE_INFO));

    if (MMixerGetLineControls(&MixerContext, NULL, (ULONG)DeviceInfo->DeviceIndex, Flags, &Controls) == MM_STATUS_SUCCESS)
        Status = WdmAudCopyCallerData(CallerControls, Controls.pamxctrl, Size, TRUE);

    FreeItem(Controls.pamxctrl);
    return SetIrpIoStatus(Irp, Status, sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
NTAPI
WdmAudSetControlDetails(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    return SetIrpIoStatus(Irp, WdmAudControlDetails(ClientInfo, DeviceInfo, TRUE), sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
NTAPI
WdmAudGetMixerEvent(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    PLIST_ENTRY Entry;
    PEVENT_ENTRY EventEntry = NULL;
    KIRQL OldIrql;

    KeAcquireSpinLock(&ClientInfo->DeviceExtension->Lock, &OldIrql);

    for (Entry = ClientInfo->MixerEventList.Flink;
         Entry != &ClientInfo->MixerEventList;
         Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, EVENT_ENTRY, Entry)->hMixer == DeviceInfo->hDevice)
        {
            EventEntry = CONTAINING_RECORD(Entry, EVENT_ENTRY, Entry);
            RemoveEntryList(Entry);
            break;
        }
    }

    KeReleaseSpinLock(&ClientInfo->DeviceExtension->Lock, OldIrql);

    if (!EventEntry)
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, sizeof(WDMAUD_DEVICE_INFO));

    DeviceInfo->u.MixerEvent.hMixer = EventEntry->hMixer;
    DeviceInfo->u.MixerEvent.NotificationType = EventEntry->NotificationType;
    DeviceInfo->u.MixerEvent.Value = EventEntry->Value;
    FreeItem(EventEntry);

    return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
}

ULONG
WdmAudGetMixerDeviceCount()
{
    return MMixerGetCount(&MixerContext);
}

ULONG
WdmAudGetWaveInDeviceCount()
{
    return MMixerGetWaveInCount(&MixerContext);
}

ULONG
WdmAudGetWaveOutDeviceCount()
{
    return MMixerGetWaveOutCount(&MixerContext);
}

ULONG
WdmAudGetMidiInDeviceCount()
{
    return MMixerGetMidiInCount(&MixerContext);
}

ULONG
WdmAudGetMidiOutDeviceCount()
{
    return MMixerGetWaveOutCount(&MixerContext);
}

NTSTATUS
WdmAudGetPnpNameByIndexAndType(
    IN ULONG DeviceIndex,
    IN SOUND_DEVICE_TYPE DeviceType,
    OUT LPWSTR *DevicePath)
{
    if (DeviceType == WAVE_IN_DEVICE_TYPE || DeviceType == WAVE_OUT_DEVICE_TYPE)
    {
        if (MMixerGetWaveDevicePath(&MixerContext, DeviceType == WAVE_IN_DEVICE_TYPE, DeviceIndex, DevicePath) == MM_STATUS_SUCCESS)
            return STATUS_SUCCESS;
        else
            return STATUS_UNSUCCESSFUL;
    }
    else if (DeviceType == MIDI_IN_DEVICE_TYPE || DeviceType == MIDI_OUT_DEVICE_TYPE)
    {
        if (MMixerGetMidiDevicePath(&MixerContext, DeviceType == MIDI_IN_DEVICE_TYPE, DeviceIndex, DevicePath) == MM_STATUS_SUCCESS)
            return STATUS_SUCCESS;
        else
            return STATUS_UNSUCCESSFUL;
    }
    else if (DeviceType == MIXER_DEVICE_TYPE)
    {
        UNIMPLEMENTED;
    }

    return STATUS_UNSUCCESSFUL;
}

NTSTATUS
WdmAudWaveCapabilities(
    IN PDEVICE_OBJECT DeviceObject,
    IN PWDMAUD_DEVICE_INFO DeviceInfo,
    IN PWDMAUD_CLIENT ClientInfo,
    IN PWDMAUD_DEVICE_EXTENSION DeviceExtension)
{
    MIXER_STATUS Status = MM_STATUS_UNSUCCESSFUL;

    if (DeviceInfo->DeviceType == WAVE_IN_DEVICE_TYPE)
    {
        /* get capabilities */
        Status = MMixerWaveInCapabilities(&MixerContext, DeviceInfo->DeviceIndex, &DeviceInfo->u.WaveInCaps);
    }
    else if (DeviceInfo->DeviceType == WAVE_OUT_DEVICE_TYPE)
    {
        /* get capabilities */
        Status = MMixerWaveOutCapabilities(&MixerContext, DeviceInfo->DeviceIndex, &DeviceInfo->u.WaveOutCaps);
    }

    if (Status == MM_STATUS_SUCCESS)
        return STATUS_SUCCESS;
    else
        return Status;
}

NTSTATUS
WdmAudGetPreferredWaveFormat(
    IN PIRP Irp,
    IN PWDMAUD_DEVICE_INFO DeviceInfo)
{
    PIO_STACK_LOCATION IoStack;
    MIXER_STATUS Status;

    IoStack = IoGetCurrentIrpStackLocation(Irp);
    if (IoStack->Parameters.DeviceIoControl.OutputBufferLength <
        sizeof(WDMAUD_DEVICE_INFO))
    {
        return SetIrpIoStatus(Irp, STATUS_BUFFER_TOO_SMALL, 0);
    }

    if (DeviceInfo->DeviceType != WAVE_IN_DEVICE_TYPE &&
        DeviceInfo->DeviceType != WAVE_OUT_DEVICE_TYPE)
    {
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    }

    Status = MMixerGetWaveFormat(&MixerContext,
                                 DeviceInfo->DeviceIndex,
                                 DeviceInfo->DeviceType == WAVE_IN_DEVICE_TYPE,
                                 &DeviceInfo->u.WaveFormatExtensible);
    if (Status != MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_NOT_SUPPORTED, 0);

    return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
WdmAudGetWaveMixerId(
    IN PIRP Irp,
    IN PWDMAUD_DEVICE_INFO DeviceInfo)
{
    MIXER_STATUS Status;

    if (DeviceInfo->DeviceType != WAVE_IN_DEVICE_TYPE &&
        DeviceInfo->DeviceType != WAVE_OUT_DEVICE_TYPE)
    {
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    }

    Status = MMixerGetWaveMixerId(&MixerContext,
                                  DeviceInfo->DeviceIndex,
                                  DeviceInfo->DeviceType == WAVE_IN_DEVICE_TYPE,
                                  &DeviceInfo->u.MixerId);
    if (Status != MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_NOT_SUPPORTED, 0);

    return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
WdmAudGetEndpointState(
    IN PIRP Irp,
    IN PWDMAUD_DEVICE_INFO DeviceInfo)
{
    PIO_STACK_LOCATION IoStack;
    MIXER_STATUS Status;
    ULONG PresenceDetection;
    ULONG IsConnected;

    IoStack = IoGetCurrentIrpStackLocation(Irp);
    if (IoStack->Parameters.DeviceIoControl.OutputBufferLength <
        sizeof(WDMAUD_DEVICE_INFO))
    {
        return SetIrpIoStatus(Irp, STATUS_BUFFER_TOO_SMALL, 0);
    }

    if (DeviceInfo->DeviceType != WAVE_IN_DEVICE_TYPE &&
        DeviceInfo->DeviceType != WAVE_OUT_DEVICE_TYPE)
    {
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    }

    Status = MMixerGetWaveConnectionState(
        &MixerContext,
        DeviceInfo->DeviceIndex,
        DeviceInfo->DeviceType == WAVE_IN_DEVICE_TYPE,
        &PresenceDetection,
        &IsConnected);
    if (Status == MM_STATUS_INVALID_PARAMETER)
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    if (Status != MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, 0);

    DeviceInfo->u.EndpointState =
        PresenceDetection && !IsConnected
            ? WDMAUD_ENDPOINT_STATE_UNPLUGGED
            : WDMAUD_ENDPOINT_STATE_ACTIVE;
    return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
WdmAudGetWaveConnector(
    IN PIRP Irp,
    IN PWDMAUD_DEVICE_INFO DeviceInfo)
{
    PIO_STACK_LOCATION IoStack;
    MIXER_STATUS Status;
    LPWSTR DevicePath;
    ULONG PinId, Size, Length;
    NTSTATUS Result = STATUS_SUCCESS;

    PAGED_CODE();
    ASSERT(Irp);
    ASSERT(DeviceInfo);

    IoStack = IoGetCurrentIrpStackLocation(Irp);
    if (IoStack->Parameters.DeviceIoControl.OutputBufferLength <
        sizeof(WDMAUD_DEVICE_INFO))
    {
        return SetIrpIoStatus(Irp, STATUS_BUFFER_TOO_SMALL, 0);
    }

    if (DeviceInfo->DeviceType != WAVE_IN_DEVICE_TYPE &&
        DeviceInfo->DeviceType != WAVE_OUT_DEVICE_TYPE)
    {
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    }

    DevicePath = NULL;
    PinId = MAXULONG;
    Status = MMixerGetWaveConnector(&MixerContext,
                                    DeviceInfo->DeviceIndex,
                                    DeviceInfo->DeviceType == WAVE_IN_DEVICE_TYPE,
                                    &DevicePath,
                                    &PinId);
    if (Status == MM_STATUS_INVALID_PARAMETER)
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    if (Status == MM_STATUS_NO_MEMORY)
        return SetIrpIoStatus(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    if (Status != MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_NOT_FOUND, 0);

    ASSERT(DevicePath);
    ASSERT(PinId != MAXULONG);

    Size = DeviceInfo->u.Connector.DeviceInterfaceStringSize;
    Length = (ULONG)(wcslen(DevicePath) + 1) * sizeof(WCHAR);
    DeviceInfo->u.Connector.DeviceInterfaceStringSize = Length;
    DeviceInfo->u.Connector.PinId = PinId;

    if (Size && Size < Length)
    {
        Result = STATUS_BUFFER_OVERFLOW;
    }
    else if (Size)
    {
        _SEH2_TRY
        {
            ProbeForWrite(DeviceInfo->u.Connector.DeviceInterfaceString, Length, sizeof(WCHAR));
            RtlCopyMemory(DeviceInfo->u.Connector.DeviceInterfaceString, DevicePath, Length);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Result = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    FreeItem(DevicePath);
    return SetIrpIoStatus(Irp,
                          Result,
                          NT_SUCCESS(Result) || Result == STATUS_BUFFER_OVERFLOW
                              ? sizeof(WDMAUD_DEVICE_INFO)
                              : 0);
}

NTSTATUS
WdmAudMidiCapabilities(
    IN PDEVICE_OBJECT DeviceObject,
    IN PWDMAUD_DEVICE_INFO DeviceInfo,
    IN PWDMAUD_CLIENT ClientInfo,
    IN PWDMAUD_DEVICE_EXTENSION DeviceExtension)
{
    MIXER_STATUS Status = MM_STATUS_UNSUCCESSFUL;

    if (DeviceInfo->DeviceType == MIDI_IN_DEVICE_TYPE)
    {
        /* get capabilities */
        Status = MMixerMidiInCapabilities(&MixerContext, DeviceInfo->DeviceIndex, &DeviceInfo->u.MidiInCaps);
    }
    else if (DeviceInfo->DeviceType == WAVE_OUT_DEVICE_TYPE)
    {
        /* get capabilities */
        Status = MMixerMidiOutCapabilities(&MixerContext, DeviceInfo->DeviceIndex, &DeviceInfo->u.MidiOutCaps);
    }

    if (Status == MM_STATUS_SUCCESS)
        return STATUS_SUCCESS;
    else
        return STATUS_UNSUCCESSFUL;
}

NTSTATUS
NTAPI
WdmAudGetPosition(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PWDMAUD_DEVICE_INFO DeviceInfo,
    _In_ PWDMAUD_CLIENT ClientInfo)
{
    KSAUDIO_POSITION AudioPosition = {0};
    KSPROPERTY Property;
    NTSTATUS Status;

    Property.Set = KSPROPSETID_Audio;
    Property.Id = KSPROPERTY_AUDIO_POSITION;
    Property.Flags = KSPROPERTY_TYPE_GET;

    Status = WdmAudControlPin(ClientInfo, DeviceInfo->hDevice, IOCTL_KS_PROPERTY, &Property, sizeof(Property), &AudioPosition, sizeof(AudioPosition));
    if (!NT_SUCCESS(Status))
        return SetIrpIoStatus(Irp, STATUS_UNSUCCESSFUL, sizeof(WDMAUD_DEVICE_INFO));

    DeviceInfo->u.Position = AudioPosition.PlayOffset;
    return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
}


MIXER_STATUS
CreatePinCallback(
    IN PVOID Ctx,
    IN ULONG VirtualDeviceId,
    IN ULONG PinId,
    IN HANDLE hFilter,
    IN PKSPIN_CONNECT PinConnect,
    IN ACCESS_MASK DesiredAccess,
    OUT PHANDLE PinHandle)
{
    ULONG BytesReturned;
    OBJECT_HANDLE_INFORMATION HandleInformation;
    WDMAUD_HANDLE Handle;
    SYSAUDIO_INSTANCE_INFO InstanceInfo;
    NTSTATUS Status;
    PPIN_CREATE_CONTEXT Context = (PPIN_CREATE_CONTEXT)Ctx;
    PDEVICE_OBJECT DeviceObject = Context->DeviceExtension->DeviceObject;
    CCHAR StackSize;
    KIRQL OldIrql;

    /* setup property request */
    InstanceInfo.Property.Set = KSPROPSETID_Sysaudio;
    InstanceInfo.Property.Id = KSPROPERTY_SYSAUDIO_INSTANCE_INFO;
    InstanceInfo.Property.Flags = KSPROPERTY_TYPE_SET;
    InstanceInfo.Flags = 0;
    InstanceInfo.DeviceNumber = VirtualDeviceId;

    /* attach to virtual device */
    Status = KsSynchronousIoControlDevice(Context->DeviceExtension->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)&InstanceInfo, sizeof(SYSAUDIO_INSTANCE_INFO), NULL, 0, &BytesReturned);

    if (!NT_SUCCESS(Status))
        return MM_STATUS_UNSUCCESSFUL;

    /* now create the pin */
    Status = KsCreatePin(Context->DeviceExtension->hSysAudio, PinConnect, DesiredAccess, PinHandle);

    /* check for success */
    if (!NT_SUCCESS(Status))
        return MM_STATUS_UNSUCCESSFUL;

    /* store the handle */
    RtlZeroMemory(&Handle, sizeof(Handle));
    Handle.Handle = *PinHandle;
    Handle.Type = Context->DeviceType;
    Handle.FilterId = VirtualDeviceId;
    Handle.PinId = PinId;

    Status = ObReferenceObjectByHandle(*PinHandle, 0, *IoFileObjectType, KernelMode, (PVOID*)&Handle.FileObject, &HandleInformation);
    if (NT_SUCCESS(Status))
    {
        Handle.GrantedAccess = HandleInformation.GrantedAccess;

        /* requests of programs are handed on to the pin, so they get as many stack locations as it needs */
        StackSize = IoGetRelatedDeviceObject(Handle.FileObject)->StackSize;
        KeAcquireSpinLock(&Context->DeviceExtension->Lock, &OldIrql);
        if (DeviceObject->StackSize < StackSize)
            DeviceObject->StackSize = StackSize;
        KeReleaseSpinLock(&Context->DeviceExtension->Lock, OldIrql);

        Status = WdmAudInsertHandle(Context->ClientInfo, &Handle);
        if (!NT_SUCCESS(Status))
            ObDereferenceObject(Handle.FileObject);
    }

    if (!NT_SUCCESS(Status))
    {
        /* failed to insert handle */
        ZwClose(*PinHandle);
        return MM_STATUS_UNSUCCESSFUL;
    }

    return MM_STATUS_SUCCESS;
}

typedef struct
{
    KEVENT Event;
    PPIN_CREATE_CONTEXT Context;
    ULONG DeviceIndex;
    ULONG WaveIn;
    LPWAVEFORMATEX WaveFormat;
    PHANDLE PinHandle;
    MIXER_STATUS Status;
} OPEN_WAVE_WORK, *POPEN_WAVE_WORK;

static
VOID
NTAPI
OpenWaveWorker(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PVOID Parameter)
{
    POPEN_WAVE_WORK Work = Parameter;

    UNREFERENCED_PARAMETER(DeviceObject);

    Work->Status = MMixerOpenWave(&MixerContext,
                                  Work->DeviceIndex,
                                  Work->WaveIn,
                                  Work->WaveFormat,
                                  CreatePinCallback,
                                  Work->Context,
                                  Work->PinHandle);
    KeSetEvent(&Work->Event, IO_NO_INCREMENT, FALSE);
}

NTSTATUS
WdmAudControlOpenWave(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    MIXER_STATUS Status;
    PIN_CREATE_CONTEXT Context;
    LPWAVEFORMATEX WaveFormat;
    OPEN_WAVE_WORK Work;
    PIO_WORKITEM WorkItem;

    WaveFormat = &DeviceInfo->u.WaveFormatEx;
    if ((WaveFormat->wFormatTag == WAVE_FORMAT_PCM && WaveFormat->cbSize != 0) ||
        (WaveFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
         WaveFormat->cbSize !=
             sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) ||
        (WaveFormat->wFormatTag != WAVE_FORMAT_PCM &&
         WaveFormat->wFormatTag != WAVE_FORMAT_EXTENSIBLE))
    {
        return SetIrpIoStatus(Irp, STATUS_INVALID_PARAMETER, 0);
    }

    Context.ClientInfo = ClientInfo;
    Context.DeviceExtension = (PWDMAUD_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    Context.DeviceType = DeviceInfo->DeviceType;

    WorkItem = IoAllocateWorkItem(DeviceObject);
    if (!WorkItem)
        return SetIrpIoStatus(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);

    KeInitializeEvent(&Work.Event, NotificationEvent, FALSE);
    Work.Context = &Context;
    Work.DeviceIndex = DeviceInfo->DeviceIndex;
    Work.WaveIn = DeviceInfo->DeviceType == WAVE_IN_DEVICE_TYPE;
    Work.WaveFormat = WaveFormat;
    Work.PinHandle = &DeviceInfo->hDevice;
    Work.Status = MM_STATUS_UNSUCCESSFUL;

    IoQueueWorkItem(WorkItem, OpenWaveWorker, DelayedWorkQueue, &Work);
    KeWaitForSingleObject(&Work.Event, Executive, KernelMode, FALSE, NULL);
    IoFreeWorkItem(WorkItem);
    Status = Work.Status;

    if (Status == MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
    else
        return SetIrpIoStatus(Irp, STATUS_NOT_SUPPORTED, sizeof(WDMAUD_DEVICE_INFO));
}

NTSTATUS
WdmAudControlOpenMidi(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp,
    IN  PWDMAUD_DEVICE_INFO DeviceInfo,
    IN  PWDMAUD_CLIENT ClientInfo)
{
    MIXER_STATUS Status;
    PIN_CREATE_CONTEXT Context;

    Context.ClientInfo = ClientInfo;
    Context.DeviceExtension = (PWDMAUD_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    Context.DeviceType = DeviceInfo->DeviceType;

    Status = MMixerOpenMidi(&MixerContext, DeviceInfo->DeviceIndex, DeviceInfo->DeviceType == MIDI_IN_DEVICE_TYPE, CreatePinCallback, &Context, &DeviceInfo->hDevice);

    if (Status == MM_STATUS_SUCCESS)
        return SetIrpIoStatus(Irp, STATUS_SUCCESS, sizeof(WDMAUD_DEVICE_INFO));
    else
        return SetIrpIoStatus(Irp, STATUS_NOT_SUPPORTED, sizeof(WDMAUD_DEVICE_INFO));
}
