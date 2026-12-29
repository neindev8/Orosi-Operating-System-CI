/*
 * PROJECT:     Orosi isohba miniport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     StorPort miniport of the virtual DVD-ROM that holds an attached ISO image
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Language: C glue only; the command responses are in isohba-rs (Rust).
 */

#include <ntddk.h>
#include <storport.h>
#include <ntddstor.h>
#include <ntddscsi.h>
#include <wdmsec.h>

#define NDEBUG
#include <debug.h>

#include <reactos/isohba.h>


#define ISOHBA_TAG 'abSI'

typedef struct _ISO_DISC
{
    ULONG Blocks;
    ULONG Present;
    UCHAR Id[16];
} ISO_DISC;

typedef struct _ISO_RESPONSE
{
    ULONG Status;
    UCHAR Key, Asc, Ascq, Eject;
    ULONG Len;
    ULONG ReadValid, ReadLba, ReadCount;
} ISO_RESPONSE;

ULONG IsoHbaExecute(const UCHAR *Cdb, ULONG CdbLen, const ISO_DISC *Disc, UCHAR *Out, ULONG OutLen, ISO_RESPONSE *Resp);

typedef struct _ISOHBA_EXTENSION
{
    PVOID Self;
    ISO_DISC Disc;
    HANDLE File;
    KSPIN_LOCK QueueLock;
    LIST_ENTRY Queue;
    KEVENT Wake;
    HANDLE Thread;
    BOOLEAN Stop;
    BOOLEAN Attached; /* the device exists; an eject only drops the media */
    KMUTEX FileLock;
} ISOHBA_EXTENSION, *PISOHBA_EXTENSION;

static VOID IsoHbaStop(PISOHBA_EXTENSION Ext);
static NTSTATUS IsoHbaRestart(PISOHBA_EXTENSION Ext);
static VOID IsoHbaTakeKept(PISOHBA_EXTENSION Ext);

static PISOHBA_EXTENSION g_Ext;
static PDEVICE_OBJECT g_Ctl;
static KMUTEX g_Lock; /* guards g_Ext against adapter stop */
static PDRIVER_DISPATCH g_Create, g_Close, g_DeviceControl;

typedef struct _ISOHBA_SRB_EXTENSION
{
    LIST_ENTRY Link;
    PSCSI_REQUEST_BLOCK Srb;
    ISO_RESPONSE Resp;
} ISOHBA_SRB_EXTENSION, *PISOHBA_SRB_EXTENSION;

static VOID
IsoHbaFinish(PISOHBA_EXTENSION Ext, PSCSI_REQUEST_BLOCK Srb, const ISO_RESPONSE *Resp)
{
    Srb->DataTransferLength = Resp->Len;
    Srb->ScsiStatus = Resp->Status == 0 ? SCSISTAT_GOOD : SCSISTAT_CHECK_CONDITION;
    Srb->SrbStatus = SRB_STATUS_SUCCESS;
    if (Resp->Status != 0)
    {
        Srb->SrbStatus = SRB_STATUS_ERROR;
        if (Resp->Status == 1 && Srb->SenseInfoBuffer && Srb->SenseInfoBufferLength >= 14)
        {
            PUCHAR Sense = Srb->SenseInfoBuffer;
            RtlZeroMemory(Sense, Srb->SenseInfoBufferLength < 18 ? Srb->SenseInfoBufferLength : 18);
            Sense[0] = 0x70;
            Sense[2] = Resp->Key;
            Sense[7] = 10;
            Sense[12] = Resp->Asc;
            Sense[13] = Resp->Ascq;
            Srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
            Srb->SenseInfoBufferLength = 18 < Srb->SenseInfoBufferLength ? 18 : Srb->SenseInfoBufferLength;
        }
        else
        {
            Srb->DataTransferLength = 0;
        }
    }
    StorPortNotification(RequestComplete, Ext, Srb);
}

/* PASSIVE_LEVEL: copy the blocks of a READ out of the image file. */
static VOID
IsoHbaDoRead(PISOHBA_EXTENSION Ext, PSCSI_REQUEST_BLOCK Srb, ISO_RESPONSE *Resp)
{
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Offset;
    ULONG Bytes = Resp->ReadCount * 2048;
    BOOLEAN Ok;

    KeWaitForSingleObject(&Ext->FileLock, Executive, KernelMode, FALSE, NULL);
    if (!Ext->File || Bytes > Srb->DataTransferLength)
        Ok = FALSE;
    else
    {
        Offset.QuadPart = (ULONGLONG)Resp->ReadLba * 2048;
        Ok = NT_SUCCESS(ZwReadFile(Ext->File, NULL, NULL, NULL, &Iosb, Srb->DataBuffer, Bytes, &Offset, NULL)) &&
             Iosb.Information == Bytes;
    }
    KeReleaseMutex(&Ext->FileLock, FALSE);
    if (!Ok)
    {
        Resp->Status = 1;
        Resp->Key = 3;
        Resp->Asc = 0x11;
        Resp->Ascq = 0;
        Resp->Len = 0;
        return;
    }
    Resp->Len = Bytes;
}

static ULONG
IsoHbaBlocksOf(HANDLE File, PULONG Blocks)
{
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;

    if (!NT_SUCCESS(ZwQueryInformationFile(File, &Iosb, &Info, sizeof(Info), FileStandardInformation)))
        return 0;
    if (Info.EndOfFile.QuadPart < 2048 * 17 || Info.EndOfFile.QuadPart / 2048 > 0xFFFFFFFFLL)
        return 0;
    *Blocks = (ULONG)(Info.EndOfFile.QuadPart / 2048);
    return 1;
}

static VOID
IsoHbaDetachNow(PISOHBA_EXTENSION Ext)
{
    HANDLE File = Ext->File;

    Ext->Disc.Present = 0;
    Ext->File = NULL;
    if (File)
        ZwClose(File);
}

/* PASSIVE_LEVEL: attach, detach and query of the private interface. */
static NTSTATUS
IsoHbaControl(PISOHBA_EXTENSION Ext, PISOHBA_REQUEST Req)
{
    NTSTATUS Status = STATUS_SUCCESS;

    KeWaitForSingleObject(&Ext->FileLock, Executive, KernelMode, FALSE, NULL);
    if (Req->Command == ISOHBA_CMD_ATTACH)
    {
        if (Ext->Attached)
            Status = STATUS_DEVICE_BUSY;
        else if (!(Req->Flags & 1))
            Status = STATUS_INVALID_PARAMETER;
        else
        {
            UNICODE_STRING Path;
            OBJECT_ATTRIBUTES Attr;
            IO_STATUS_BLOCK Iosb;
            HANDLE File;
            ULONG Blocks = 0;

            Req->Path[ISOHBA_PATH_MAX / 2 - 1] = 0;
            RtlInitUnicodeString(&Path, Req->Path);
            InitializeObjectAttributes(&Attr, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_FORCE_ACCESS_CHECK, NULL, NULL);
            Status = ZwCreateFile(&File, FILE_READ_DATA | SYNCHRONIZE, &Attr, &Iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                  FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
            if (NT_SUCCESS(Status) && !IsoHbaBlocksOf(File, &Blocks))
            {
                ZwClose(File);
                Status = STATUS_INVALID_IMAGE_FORMAT;
            }
            if (NT_SUCCESS(Status))
            {
                LARGE_INTEGER Now;

                KeQuerySystemTime(&Now);
                Ext->File = File;
                Ext->Disc.Blocks = Blocks;
                RtlCopyMemory(Ext->Disc.Id, &Now, sizeof(Now));
                RtlCopyMemory(Ext->Disc.Id + 8, &Blocks, sizeof(Blocks));
                Ext->Disc.Present = 1;
                Ext->Attached = TRUE;
                StorPortNotification(BusChangeDetected, Ext, 0);
            }
        }
    }
    else if (Req->Command == ISOHBA_CMD_DETACH)
    {
        if (!Ext->Attached)
            Status = STATUS_DEVICE_NOT_READY;
        else
        {
            IsoHbaDetachNow(Ext);
            Ext->Attached = FALSE;
            StorPortNotification(BusChangeDetected, Ext, 0);
        }
    }
    else if (Req->Command == ISOHBA_CMD_QUERY)
    {
        Req->Present = Ext->Disc.Present;
        Req->Blocks = Ext->Disc.Blocks;
        RtlCopyMemory(Req->DeviceId, Ext->Disc.Id, sizeof(Req->DeviceId));
    }
    else
        Status = STATUS_INVALID_PARAMETER;
    KeReleaseMutex(&Ext->FileLock, FALSE);
    return Status;
}

/* The control device shares the driver's dispatch table with StorPort: its own requests are answered
   here, every other device object goes to the StorPort routine. */
static NTSTATUS
NTAPI
IsoHbaDispatchCreateClose(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

    if (Device != g_Ctl)
        return (Stack->MajorFunction == IRP_MJ_CREATE ? g_Create : g_Close)(Device, Irp);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS
NTAPI
IsoHbaDispatchDeviceControl(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;

    if (Device != g_Ctl)
        return g_DeviceControl(Device, Irp);
    Irp->IoStatus.Information = 0;
    if (Stack->Parameters.DeviceIoControl.IoControlCode == IOCTL_ISOHBA_REQUEST)
    {
        KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
        if (!g_Ext)
            Status = STATUS_DEVICE_NOT_READY;
        else if (Stack->Parameters.DeviceIoControl.InputBufferLength < sizeof(ISOHBA_REQUEST) ||
                 Stack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(ISOHBA_REQUEST))
            Status = STATUS_BUFFER_TOO_SMALL;
        else
        {
            PISOHBA_REQUEST Req = Irp->AssociatedIrp.SystemBuffer;

            if (Req->Command == ISOHBA_CMD_CYCLE)
            {
                /* what the port does on a power-down and power-up, for the apitest */
                PISOHBA_EXTENSION Ext = g_Ext;

                IsoHbaStop(Ext);
                Status = IsoHbaRestart(Ext);
            }
            else
                Status = IsoHbaControl(g_Ext, Req);
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = sizeof(ISOHBA_REQUEST);
        }
        KeReleaseMutex(&g_Lock, FALSE);
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static VOID
NTAPI
IsoHbaWorker(PVOID Context)
{
    PISOHBA_EXTENSION Ext = Context;

    for (;;)
    {
        PLIST_ENTRY Entry;
        KIRQL Irql;

        KeWaitForSingleObject(&Ext->Wake, Executive, KernelMode, FALSE, NULL);
        for (;;)
        {
            PISOHBA_SRB_EXTENSION SrbExt;

            KeAcquireSpinLock(&Ext->QueueLock, &Irql);
            Entry = IsListEmpty(&Ext->Queue) ? NULL : RemoveHeadList(&Ext->Queue);
            KeReleaseSpinLock(&Ext->QueueLock, Irql);
            if (!Entry)
                break;
            SrbExt = CONTAINING_RECORD(Entry, ISOHBA_SRB_EXTENSION, Link);
            if (SrbExt->Resp.Eject) /* START STOP UNIT eject: the media goes, the device stays */
            {
                KeWaitForSingleObject(&Ext->FileLock, Executive, KernelMode, FALSE, NULL);
                IsoHbaDetachNow(Ext);
                KeReleaseMutex(&Ext->FileLock, FALSE);
            }
            else
                IsoHbaDoRead(Ext, SrbExt->Srb, &SrbExt->Resp);
            IsoHbaFinish(Ext, SrbExt->Srb, &SrbExt->Resp);
        }
        if (Ext->Stop)
            break;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID
IsoHbaQueue(PISOHBA_EXTENSION Ext, PSCSI_REQUEST_BLOCK Srb, PISOHBA_SRB_EXTENSION SrbExt)
{
    KIRQL Irql;

    SrbExt->Srb = Srb;
    KeAcquireSpinLock(&Ext->QueueLock, &Irql);
    InsertTailList(&Ext->Queue, &SrbExt->Link);
    KeReleaseSpinLock(&Ext->QueueLock, Irql);
    KeSetEvent(&Ext->Wake, IO_NO_INCREMENT, FALSE);
}

static VOID
IsoHbaExecuteScsi(PISOHBA_EXTENSION Ext, PSCSI_REQUEST_BLOCK Srb)
{
    PISOHBA_SRB_EXTENSION SrbExt = Srb->SrbExtension;

    if (Srb->PathId == 0 && Srb->TargetId == ISOHBA_TARGET && Srb->Cdb[0] == SCSIOP_REPORT_LUNS)
    {
        /* The port scans LUN 0 first; report only LUN 1 so it creates that device */
        UCHAR Lun[16] = { 0, 0, 0, 8, 0, 0, 0, 0, 0, ISOHBA_LUN };
        ULONG Len = min(Srb->DataTransferLength, sizeof(Lun));

        RtlCopyMemory(Srb->DataBuffer, Lun, Len);
        Srb->DataTransferLength = Len;
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }
    if (Srb->PathId != 0 || Srb->TargetId != ISOHBA_TARGET || Srb->Lun != ISOHBA_LUN)
    {
        Srb->SrbStatus = SRB_STATUS_NO_DEVICE;
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }
    RtlZeroMemory(&SrbExt->Resp, sizeof(SrbExt->Resp));
    if (IsoHbaExecute(Srb->Cdb, Srb->CdbLength, &Ext->Disc, Srb->DataBuffer, Srb->DataTransferLength,
                      &SrbExt->Resp))
    {
        Srb->SrbStatus = SRB_STATUS_ERROR;
        StorPortNotification(RequestComplete, Ext, Srb);
        return;
    }
    if (SrbExt->Resp.ReadValid || SrbExt->Resp.Eject)
    {
        IsoHbaQueue(Ext, Srb, SrbExt);
        return;
    }
    IsoHbaFinish(Ext, Srb, &SrbExt->Resp);
}

static ULONG
NTAPI
IsoHbaFindAdapter(
    PVOID DeviceExtension,
    PVOID HwContext,
    PVOID BusInformation,
    PCHAR ArgumentString,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN Again)
{
    PISOHBA_EXTENSION Ext = DeviceExtension;
    OBJECT_ATTRIBUTES Attr;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;
    RtlZeroMemory(Ext, sizeof(*Ext));
    Ext->Self = Ext;
    KeInitializeSpinLock(&Ext->QueueLock);
    InitializeListHead(&Ext->Queue);
    KeInitializeEvent(&Ext->Wake, SynchronizationEvent, FALSE);
    InitializeObjectAttributes(&Attr, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&Ext->Thread, THREAD_ALL_ACCESS, &Attr, NULL, NULL, IsoHbaWorker, Ext)))
        return SP_RETURN_ERROR;

    KeInitializeMutex(&Ext->FileLock, 0);
    g_Ext = Ext;
    IsoHbaTakeKept(Ext);

    StorPortSetAdapterBusType(Ext, BusTypeFileBackedVirtual);
    ConfigInfo->MaximumTransferLength = 0x800000;
    ConfigInfo->NumberOfPhysicalBreaks = 0xFFFFFFFF;
    ConfigInfo->AlignmentMask = 1;
    ConfigInfo->NumberOfBuses = 1;
    ConfigInfo->MaximumNumberOfTargets = 1;
    ConfigInfo->MaximumNumberOfLogicalUnits = 2;
    ConfigInfo->ScatterGather = TRUE;
    ConfigInfo->Master = FALSE;
    ConfigInfo->CachesData = FALSE;
    ConfigInfo->SynchronizationModel = StorSynchronizeFullDuplex;
    ConfigInfo->InitiatorBusId[0] = 7;
    return SP_RETURN_FOUND;
}

static BOOLEAN NTAPI IsoHbaInitialize(PVOID Ext) { UNREFERENCED_PARAMETER(Ext); return TRUE; }
static BOOLEAN NTAPI IsoHbaInterrupt(PVOID Ext) { UNREFERENCED_PARAMETER(Ext); return FALSE; }
static BOOLEAN NTAPI IsoHbaResetBus(PVOID Ext, ULONG PathId)
{
    UNREFERENCED_PARAMETER(Ext);
    UNREFERENCED_PARAMETER(PathId);
    return TRUE;
}

/* The mounted image outlives a stop (a sleep must not unmount it): the stop parks it here and the restart,
   or a re-added adapter, takes it back.\n   The slot is single: the driver creates one adapter. */
static struct { HANDLE File; ISO_DISC Disc; BOOLEAN Attached; } g_Kept;

static VOID
IsoHbaTakeKept(PISOHBA_EXTENSION Ext)
{
    KeWaitForSingleObject(&Ext->FileLock, Executive, KernelMode, FALSE, NULL);
    if (g_Kept.Attached && !Ext->Attached)
    {
        Ext->File = g_Kept.File;
        Ext->Disc = g_Kept.Disc;
        Ext->Attached = TRUE;
        RtlZeroMemory(&g_Kept, sizeof(g_Kept));
    }
    KeReleaseMutex(&Ext->FileLock, FALSE);
}

static NTSTATUS
IsoHbaRestart(PISOHBA_EXTENSION Ext)
{
    OBJECT_ATTRIBUTES Attr;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attr, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Ext->Stop = FALSE;
    Status = PsCreateSystemThread(&Ext->Thread, THREAD_ALL_ACCESS, &Attr, NULL, NULL, IsoHbaWorker, Ext);
    if (!NT_SUCCESS(Status))
    {
        Ext->Thread = NULL;
        return Status;
    }
    IsoHbaTakeKept(Ext);
    /* requests queued while the worker was gone must not wait for the next one */
    KeSetEvent(&Ext->Wake, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
    g_Ext = Ext;
    KeReleaseMutex(&g_Lock, FALSE);
    return STATUS_SUCCESS;
}

static VOID
IsoHbaStop(PISOHBA_EXTENSION Ext)
{
    PVOID Thread;

    KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
    g_Ext = NULL;
    KeReleaseMutex(&g_Lock, FALSE);
    KeWaitForSingleObject(&Ext->FileLock, Executive, KernelMode, FALSE, NULL);
    if (Ext->Attached)
    {
        g_Kept.File = Ext->File;
        g_Kept.Disc = Ext->Disc;
        g_Kept.Attached = TRUE;
        Ext->File = NULL;
        Ext->Disc.Present = 0;
        Ext->Attached = FALSE;
    }
    KeReleaseMutex(&Ext->FileLock, FALSE);
    if (!Ext->Thread)
        return;
    Ext->Stop = TRUE;
    KeSetEvent(&Ext->Wake, IO_NO_INCREMENT, FALSE);
    if (NT_SUCCESS(ObReferenceObjectByHandle(Ext->Thread, SYNCHRONIZE, *PsThreadType, KernelMode, &Thread, NULL)))
    {
        KeWaitForSingleObject(Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Thread);
    }
    ZwClose(Ext->Thread);
    Ext->Thread = NULL;
}

static SCSI_ADAPTER_CONTROL_STATUS
NTAPI
IsoHbaAdapterControl(PVOID DeviceExtension, SCSI_ADAPTER_CONTROL_TYPE ControlType, PVOID Parameters)
{
    PSCSI_SUPPORTED_CONTROL_TYPE_LIST List;

    /* The port calls stop and restart at PASSIVE_LEVEL from its PnP and power paths, so they may wait. */
    if (ControlType == ScsiRestartAdapter)
        return NT_SUCCESS(IsoHbaRestart(DeviceExtension)) ? ScsiAdapterControlSuccess : ScsiAdapterControlUnsuccessful;
    if (ControlType == ScsiStopAdapter)
    {
        IsoHbaStop(DeviceExtension);
        return ScsiAdapterControlSuccess;
    }
    if (ControlType != ScsiQuerySupportedControlTypes)
        return ScsiAdapterControlSuccess;
    List = Parameters;
    for (ULONG i = 0; i < List->MaxControlType; i++)
        List->SupportedTypeList[i] = (i == ScsiQuerySupportedControlTypes || i == ScsiStopAdapter ||
                                      i == ScsiRestartAdapter);
    return ScsiAdapterControlSuccess;
}

static BOOLEAN
NTAPI
IsoHbaStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb)
{
    PISOHBA_EXTENSION Ext = DeviceExtension;

    switch (Srb->Function)
    {
        case SRB_FUNCTION_EXECUTE_SCSI:
            IsoHbaExecuteScsi(Ext, Srb);
            return TRUE;
        case SRB_FUNCTION_RESET_LOGICAL_UNIT:
        case SRB_FUNCTION_RESET_DEVICE:
        case SRB_FUNCTION_RESET_BUS:
        case SRB_FUNCTION_ABORT_COMMAND:
        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
        case SRB_FUNCTION_PNP:
        case SRB_FUNCTION_POWER:
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;
        default:
            Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;
    }
    StorPortNotification(RequestComplete, Ext, Srb);
    return TRUE;
}

ULONG
NTAPI
DriverEntry(PVOID DriverObject, PVOID RegistryPath)
{
    HW_INITIALIZATION_DATA InitData;

    RtlZeroMemory(&InitData, sizeof(InitData));
    InitData.HwInitializationDataSize = sizeof(InitData);
    InitData.AdapterInterfaceType = Internal;
    InitData.HwInitialize = IsoHbaInitialize;
    InitData.HwStartIo = IsoHbaStartIo;
    InitData.HwInterrupt = IsoHbaInterrupt;
    InitData.HwFindAdapter = IsoHbaFindAdapter;
    InitData.HwResetBus = IsoHbaResetBus;
    InitData.HwAdapterControl = IsoHbaAdapterControl;
    InitData.DeviceExtensionSize = sizeof(ISOHBA_EXTENSION);
    InitData.SrbExtensionSize = sizeof(ISOHBA_SRB_EXTENSION);
    InitData.NumberOfAccessRanges = 0;
    InitData.MapBuffers = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    InitData.NeedPhysicalAddresses = FALSE;
    InitData.TaggedQueuing = TRUE;
    InitData.AutoRequestSense = TRUE;
    InitData.MultipleRequestPerLu = TRUE;

    {
        UNICODE_STRING Name = RTL_CONSTANT_STRING(ISOHBA_DEVICE_NAME), Link = RTL_CONSTANT_STRING(ISOHBA_LINK_NAME);
        PDRIVER_OBJECT Driver = DriverObject;
        NTSTATUS Status;
        ULONG Result;

        KeInitializeMutex(&g_Lock, 0);
        Status = IoCreateDeviceSecure(Driver, 0, &Name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE,
                                      &SDDL_DEVOBJ_SYS_ALL_ADM_ALL, NULL, &g_Ctl);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = IoCreateSymbolicLink(&Link, &Name);
        if (!NT_SUCCESS(Status))
        {
            IoDeleteDevice(g_Ctl);
            return Status;
        }
        Result = StorPortInitialize(DriverObject, RegistryPath, &InitData, NULL);
        if (Result != STATUS_SUCCESS)
        {
            IoDeleteSymbolicLink(&Link);
            IoDeleteDevice(g_Ctl);
            return Result;
        }
        g_Create = Driver->MajorFunction[IRP_MJ_CREATE];
        g_Close = Driver->MajorFunction[IRP_MJ_CLOSE];
        g_DeviceControl = Driver->MajorFunction[IRP_MJ_DEVICE_CONTROL];
        Driver->MajorFunction[IRP_MJ_CREATE] = IsoHbaDispatchCreateClose;
        Driver->MajorFunction[IRP_MJ_CLOSE] = IsoHbaDispatchCreateClose;
        Driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = IsoHbaDispatchDeviceControl;
        g_Ctl->Flags &= ~DO_DEVICE_INITIALIZING;
        return Result;
    }
}
