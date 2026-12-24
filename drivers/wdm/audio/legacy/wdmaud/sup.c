/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/legacy/wdmaud/sup.c
 * PURPOSE:         Misc support routines
 * PROGRAMMER:      Andrew Greenwood
 *                  Johannes Anderwald
 */

#include "wdmaud.h"

#include <stdio.h>

#define NDEBUG
#include <debug.h>

#define TAG_WDMAUD 'DMDW'

PVOID
AllocateItem(
    IN POOL_TYPE PoolType,
    IN SIZE_T NumberOfBytes)
{
    return ExAllocatePoolZero(PoolType, NumberOfBytes, TAG_WDMAUD);
}

VOID
FreeItem(
    IN PVOID Item)
{
    ExFreePoolWithTag(Item, TAG_WDMAUD);
}

ULONG
GetSysAudioDeviceCount(
    IN  PDEVICE_OBJECT DeviceObject)
{
    PWDMAUD_DEVICE_EXTENSION DeviceExtension;
    KSPROPERTY Pin;
    ULONG Count, BytesReturned;
    NTSTATUS Status;

    /* setup the query request */
    Pin.Set = KSPROPSETID_Sysaudio;
    Pin.Id = KSPROPERTY_SYSAUDIO_DEVICE_COUNT;
    Pin.Flags = KSPROPERTY_TYPE_GET;

    DeviceExtension = (PWDMAUD_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    /* query sysaudio for the device count */
    Status = KsSynchronousIoControlDevice(DeviceExtension->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)&Pin, sizeof(KSPROPERTY), (PVOID)&Count, sizeof(ULONG), &BytesReturned);
    if (!NT_SUCCESS(Status))
        return 0;

    return Count;
}

NTSTATUS
SetIrpIoStatus(
    IN PIRP Irp,
    IN NTSTATUS Status,
    IN ULONG Length)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    if (IoStack->MajorFunction == IRP_MJ_DEVICE_CONTROL)
        Length = min(Length, IoStack->Parameters.DeviceIoControl.OutputBufferLength);

    Irp->IoStatus.Information = Length;
    Irp->IoStatus.Status = Status;

    if (Irp->Tail.Overlay.DriverContext[3] != WDMAUD_DEFER_IRP_COMPLETION)
        IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

NTSTATUS
WdmAudInsertHandle(
    _Inout_ PWDMAUD_CLIENT ClientInfo,
    _In_ const WDMAUD_HANDLE *NewHandle)
{
    PWDMAUD_HANDLE Handles = NULL, OldHandles;
    ULONG Index, Capacity = 0;
    KIRQL OldIrql;

    for (;;)
    {
        KeAcquireSpinLock(&ClientInfo->DeviceExtension->Lock, &OldIrql);

        for (Index = 0; Index < ClientInfo->NumPins; Index++)
        {
            if (!ClientInfo->hPins[Index].Handle)
                break;
        }

        OldHandles = Handles;
        if (Index == ClientInfo->NumPins && Index < Capacity)
        {
            if (Index)
                RtlCopyMemory(Handles, ClientInfo->hPins, Index * sizeof(*Handles));

            OldHandles = ClientInfo->hPins;
            ClientInfo->hPins = Handles;
            ClientInfo->NumPins++;
        }

        if (Index < ClientInfo->NumPins)
        {
            ClientInfo->hPins[Index] = *NewHandle;
            KeReleaseSpinLock(&ClientInfo->DeviceExtension->Lock, OldIrql);

            if (OldHandles)
                FreeItem(OldHandles);
            return STATUS_SUCCESS;
        }

        KeReleaseSpinLock(&ClientInfo->DeviceExtension->Lock, OldIrql);

        if (Handles)
            FreeItem(Handles);

        Capacity = Index + 1;
        Handles = AllocateItem(NonPagedPool, Capacity * sizeof(*Handles));
        if (!Handles)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
}

BOOLEAN
WdmAudRemoveHandle(
    _Inout_ PWDMAUD_CLIENT ClientInfo,
    _In_ HANDLE Handle,
    _Out_ PWDMAUD_HANDLE Removed)
{
    ULONG Index;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;

    if (!Handle)
        return FALSE;

    KeAcquireSpinLock(&ClientInfo->DeviceExtension->Lock, &OldIrql);

    for (Index = 0; Index < ClientInfo->NumPins; Index++)
    {
        if (ClientInfo->hPins[Index].Handle == Handle)
        {
            *Removed = ClientInfo->hPins[Index];
            RtlZeroMemory(&ClientInfo->hPins[Index], sizeof(ClientInfo->hPins[Index]));
            Found = TRUE;
            break;
        }
    }

    KeReleaseSpinLock(&ClientInfo->DeviceExtension->Lock, OldIrql);
    return Found;
}

/* mmdevapi opens a stream on one wdmaud handle and transfers its data on another. */
NTSTATUS
WdmAudReferencePin(
    _In_ PWDMAUD_CLIENT ClientInfo,
    _In_ HANDLE Handle,
    _Out_ PFILE_OBJECT *FileObject,
    _Out_opt_ PACCESS_MASK GrantedAccess)
{
    PWDMAUD_DEVICE_EXTENSION DeviceExtension = ClientInfo->DeviceExtension;
    PWDMAUD_CLIENT Client;
    PLIST_ENTRY Entry;
    ULONG Index;
    KIRQL OldIrql;
    NTSTATUS Status = STATUS_INVALID_HANDLE;

    *FileObject = NULL;
    if (!Handle)
        return Status;

    KeAcquireSpinLock(&DeviceExtension->Lock, &OldIrql);

    for (Entry = DeviceExtension->WdmAudClientList.Flink;
         Entry != &DeviceExtension->WdmAudClientList && !*FileObject;
         Entry = Entry->Flink)
    {
        Client = CONTAINING_RECORD(Entry, WDMAUD_CLIENT, Entry);
        if (Client->Process != ClientInfo->Process)
            continue;

        for (Index = 0; Index < Client->NumPins; Index++)
        {
            if (Client->hPins[Index].Handle != Handle || !Client->hPins[Index].FileObject)
                continue;

            *FileObject = Client->hPins[Index].FileObject;
            ObReferenceObject(*FileObject);
            if (GrantedAccess)
                *GrantedAccess = Client->hPins[Index].GrantedAccess;
            Status = STATUS_SUCCESS;
            break;
        }
    }

    KeReleaseSpinLock(&DeviceExtension->Lock, OldIrql);
    return Status;
}

NTSTATUS
WdmAudControlPin(
    _In_ PWDMAUD_CLIENT ClientInfo,
    _In_ HANDLE Handle,
    _In_ ULONG IoControlCode,
    _In_reads_bytes_(InputSize) PVOID Input,
    _In_ ULONG InputSize,
    _Out_writes_bytes_opt_(OutputSize) PVOID Output,
    _In_ ULONG OutputSize)
{
    PFILE_OBJECT FileObject;
    ULONG BytesReturned;
    NTSTATUS Status;

    Status = WdmAudReferencePin(ClientInfo, Handle, &FileObject, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = KsSynchronousIoControlDevice(FileObject, KernelMode, IoControlCode, Input, InputSize, Output, OutputSize, &BytesReturned);
    ObDereferenceObject(FileObject);
    return Status;
}

BOOLEAN
WdmAudCloseHandle(
    _In_ PWDMAUD_CLIENT ClientInfo,
    _In_ PWDMAUD_HANDLE Handle)
{
    if (Handle->Type == MIXER_DEVICE_TYPE)
        return WdmAudCloseMixer(ClientInfo, Handle);

    ZwClose(Handle->Handle);
    ObDereferenceObject(Handle->FileObject);
    return TRUE;
}

VOID
WdmAudCloseHandles(
    _Inout_ PWDMAUD_CLIENT ClientInfo)
{
    PWDMAUD_HANDLE Handles;
    ULONG Index, Count;
    KIRQL OldIrql;

    KeAcquireSpinLock(&ClientInfo->DeviceExtension->Lock, &OldIrql);
    Handles = ClientInfo->hPins;
    Count = ClientInfo->NumPins;
    ClientInfo->hPins = NULL;
    ClientInfo->NumPins = 0;
    KeReleaseSpinLock(&ClientInfo->DeviceExtension->Lock, OldIrql);

    for (Index = 0; Index < Count; Index++)
    {
        if (Handles[Index].Handle)
            WdmAudCloseHandle(ClientInfo, &Handles[Index]);
    }

    if (Handles)
        FreeItem(Handles);
}

PKEY_VALUE_PARTIAL_INFORMATION
ReadKeyValue(
    IN HANDLE hSubKey,
    IN PUNICODE_STRING KeyName)
{
    NTSTATUS Status;
    ULONG Length;
    PKEY_VALUE_PARTIAL_INFORMATION PartialInformation;

    /* now query MatchingDeviceId key */
    Status = ZwQueryValueKey(hSubKey, KeyName, KeyValuePartialInformation, NULL, 0, &Length);

    /* check for success */
    if (Status != STATUS_BUFFER_TOO_SMALL)
        return NULL;

    /* allocate a buffer for key data */
    PartialInformation = AllocateItem(NonPagedPool, Length);

    if (!PartialInformation)
        return NULL;


    /* now query MatchingDeviceId key */
    Status = ZwQueryValueKey(hSubKey, KeyName, KeyValuePartialInformation, PartialInformation, Length, &Length);

    /* check for success */
    if (!NT_SUCCESS(Status))
    {
        FreeItem(PartialInformation);
        return NULL;
    }

    if (PartialInformation->Type != REG_SZ)
    {
        /* invalid key type */
        FreeItem(PartialInformation);
        return NULL;
    }

    return PartialInformation;
}

NTSTATUS
CompareProductName(
    IN HANDLE hSubKey,
    IN LPWSTR PnpName,
    IN ULONG ProductNameSize,
    OUT LPWSTR ProductName)
{
    PKEY_VALUE_PARTIAL_INFORMATION PartialInformation;
    UNICODE_STRING DriverDescName = RTL_CONSTANT_STRING(L"DriverDesc");
    UNICODE_STRING MatchingDeviceIdName = RTL_CONSTANT_STRING(L"MatchingDeviceId");
    ULONG Length;
    LPWSTR DeviceName;

    /* read MatchingDeviceId value */
    PartialInformation = ReadKeyValue(hSubKey, &MatchingDeviceIdName);

    if (!PartialInformation)
        return STATUS_UNSUCCESSFUL;


    /* extract last '&' */
    DeviceName = wcsrchr((LPWSTR)PartialInformation->Data, L'&');
    ASSERT(DeviceName);
    /* terminate it */
    DeviceName[0] = L'\0';

    Length = wcslen((LPWSTR)PartialInformation->Data);

    DPRINT("DeviceName %S PnpName %S Length %u\n", (LPWSTR)PartialInformation->Data, PnpName, Length);

    if (_wcsnicmp((LPWSTR)PartialInformation->Data, &PnpName[4], Length))
    {
        FreeItem(PartialInformation);
        return STATUS_NO_MATCH;
    }

    /* free buffer */
    FreeItem(PartialInformation);

    /* read DriverDescName value */
    PartialInformation = ReadKeyValue(hSubKey, &DriverDescName);

    if (!PartialInformation)
    {
        /* failed to read driver desc key */
        return STATUS_UNSUCCESSFUL;
    }

    /* copy key name */
    Length = min(ProductNameSize * sizeof(WCHAR), PartialInformation->DataLength);
    RtlMoveMemory(ProductName, (PVOID)PartialInformation->Data, Length);

    /* zero terminate it */
    ProductName[ProductNameSize-1] = L'\0';

    /* free buffer */
    FreeItem(PartialInformation);

    return STATUS_SUCCESS;
}

NTSTATUS
FindProductName(
    IN LPWSTR PnpName,
    IN ULONG ProductNameSize,
    OUT LPWSTR ProductName)
{
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Class\\{4D36E96C-E325-11CE-BFC1-08002BE10318}");

    UNICODE_STRING SubKeyName;
    WCHAR SubKey[20];
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE hKey, hSubKey;
    NTSTATUS Status;
    ULONG Length, Index;
    PKEY_FULL_INFORMATION KeyInformation;

    for(Index = 0; Index < wcslen(PnpName); Index++)
    {
        if (PnpName[Index] == '#')
            PnpName[Index] = L'\\';
    }


    /* initialize key attributes */
    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_OPENIF, NULL, NULL);

    /* open the key */
    Status = ZwOpenKey(&hKey, GENERIC_READ, &ObjectAttributes);

    /* check for success */
    if (!NT_SUCCESS(Status))
        return Status;

    /* query num of subkeys */
    Status = ZwQueryKey(hKey, KeyFullInformation, NULL, 0, &Length);

    if (Status != STATUS_BUFFER_TOO_SMALL)
    {
        DPRINT1("ZwQueryKey failed with %x\n", Status);
        /* failed */
        ZwClose(hKey);
        return Status;
    }

    /* allocate key information struct */
    KeyInformation = AllocateItem(NonPagedPool, Length);
    if (!KeyInformation)
    {
        /* no memory */
        ZwClose(hKey);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* query num of subkeys */
    Status = ZwQueryKey(hKey, KeyFullInformation, (PVOID)KeyInformation, Length, &Length);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwQueryKey failed with %x\n", Status);
        FreeItem(KeyInformation);
        ZwClose(hKey);
        return Status;
    }

    /* now iterate through all subkeys */
    for(Index = 0; Index < KeyInformation->SubKeys; Index++)
    {
        /* subkeys are always in the format 0000-XXXX */
        _swprintf(SubKey, L"%04u", Index);

        /* initialize subkey name */
        RtlInitUnicodeString(&SubKeyName, SubKey);

        /* initialize key attributes */
        InitializeObjectAttributes(&ObjectAttributes, &SubKeyName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_OPENIF, hKey, NULL);

        /* open the sub key */
        Status = ZwOpenKey(&hSubKey, GENERIC_READ, &ObjectAttributes);

        /* check for success */
        if (NT_SUCCESS(Status))
        {
            /* compare product name */
            Status = CompareProductName(hSubKey, PnpName, ProductNameSize, ProductName);

            /* close subkey */
            ZwClose(hSubKey);

            if (NT_SUCCESS(Status))
                break;
        }
    }

    /* free buffer */
    FreeItem(KeyInformation);

    /* close key */
    ZwClose(hKey);

    /* no matching key found */
    return Status;
}

NTSTATUS
GetSysAudioDevicePnpName(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  ULONG DeviceIndex,
    OUT LPWSTR * Device)
{
    ULONG BytesReturned;
    KSP_PIN Pin;
    NTSTATUS Status;
    PWDMAUD_DEVICE_EXTENSION DeviceExtension;

   /* first check if the device index is within bounds */
   if (DeviceIndex >= GetSysAudioDeviceCount(DeviceObject))
       return STATUS_INVALID_PARAMETER;

    /* setup the query request */
    Pin.Property.Set = KSPROPSETID_Sysaudio;
    Pin.Property.Id = KSPROPERTY_SYSAUDIO_DEVICE_INTERFACE_NAME;
    Pin.Property.Flags = KSPROPERTY_TYPE_GET;
    Pin.PinId = DeviceIndex;

    DeviceExtension = (PWDMAUD_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    /* query sysaudio for the device path */
    Status = KsSynchronousIoControlDevice(DeviceExtension->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)&Pin, sizeof(KSPROPERTY) + sizeof(ULONG), NULL, 0, &BytesReturned);

    /* check if the request failed */
    if (Status != STATUS_BUFFER_TOO_SMALL || BytesReturned == 0)
        return STATUS_UNSUCCESSFUL;

    /* allocate buffer for the device */
    *Device = AllocateItem(NonPagedPool, BytesReturned);
    if (!*Device)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* query sysaudio again for the device path */
    Status = KsSynchronousIoControlDevice(DeviceExtension->FileObject, KernelMode, IOCTL_KS_PROPERTY, (PVOID)&Pin, sizeof(KSPROPERTY) + sizeof(ULONG), (PVOID)*Device, BytesReturned, &BytesReturned);

    if (!NT_SUCCESS(Status))
    {
        /* failed */
        FreeItem(*Device);
        return Status;
    }

    return Status;
}

NTSTATUS
OpenDevice(
    IN LPWSTR Device,
    OUT PHANDLE DeviceHandle,
    OUT PFILE_OBJECT * FileObject)
{
    NTSTATUS Status;
    HANDLE hDevice;

    /* now open the device */
    Status = WdmAudOpenSysAudioDevice(Device, &hDevice);

    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    *DeviceHandle = hDevice;

    if (FileObject)
    {
        Status = ObReferenceObjectByHandle(hDevice, FILE_READ_DATA | FILE_WRITE_DATA, *IoFileObjectType, KernelMode, (PVOID*)FileObject, NULL);

        if (!NT_SUCCESS(Status))
        {
            ZwClose(hDevice);
        }
    }

    return Status;
}
