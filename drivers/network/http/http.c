/*
 * PROJECT:     LiberNT HTTP Server
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WSK registration and cancel-safe anonymous request queues
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <ntifs.h>
#include <ws2def.h>
#include <wsk.h>
#include <wdmsec.h>
#include <drivers/http/httpqueue.h>

#define HTTP_TAG 'qptH'
#define HTTP_MAX_WAITERS 16
#define HTTP_MAX_QUEUES 64

typedef struct _HTTP_QUEUE
{
    IO_CSQ Csq;
    KSPIN_LOCK Lock;
    LIST_ENTRY Waiters;
    ULONG Count;
    BOOLEAN Shutdown;
} HTTP_QUEUE;

static WSK_REGISTRATION Registration;
static const WSK_CLIENT_DISPATCH ClientDispatch = { MAKE_WSK_VERSION(1, 0), 0, NULL };
static WSK_CLIENT_NPI Client = { NULL, &ClientDispatch };
static UNICODE_STRING Link = RTL_CONSTANT_STRING(HTTP_QUEUE_LINK);
static LONG QueueCount;

static VOID
HttpComplete(PIRP Irp, NTSTATUS Status, ULONG_PTR Bytes)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Bytes;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID NTAPI
HttpAcquire(PIO_CSQ Csq, PKIRQL Irql)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    KeAcquireSpinLock(&Queue->Lock, Irql);
}

static VOID NTAPI
HttpRelease(PIO_CSQ Csq, KIRQL Irql)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    KeReleaseSpinLock(&Queue->Lock, Irql);
}

static NTSTATUS NTAPI
HttpInsert(PIO_CSQ Csq, PIRP Irp, PVOID Context)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);

    UNREFERENCED_PARAMETER(Context);
    if (Queue->Shutdown)
        return STATUS_CANCELLED;
    if (Queue->Count >= HTTP_MAX_WAITERS)
        return STATUS_QUOTA_EXCEEDED;
    InsertTailList(&Queue->Waiters, &Irp->Tail.Overlay.ListEntry);
    Queue->Count++;
    return STATUS_SUCCESS;
}

static VOID NTAPI
HttpRemove(PIO_CSQ Csq, PIRP Irp)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    Queue->Count--;
}

static PIRP NTAPI
HttpPeek(PIO_CSQ Csq, PIRP Irp, PVOID Context)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    PLIST_ENTRY Next = Irp ? Irp->Tail.Overlay.ListEntry.Flink : Queue->Waiters.Flink;

    UNREFERENCED_PARAMETER(Context);
    if (Next == &Queue->Waiters)
        return NULL;
    return CONTAINING_RECORD(Next, IRP, Tail.Overlay.ListEntry);
}

static VOID NTAPI
HttpCancel(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    HttpComplete(Irp, STATUS_CANCELLED, 0);
}

static VOID
HttpShutdown(HTTP_QUEUE *Queue)
{
    KIRQL Irql;
    PIRP Irp;

    KeAcquireSpinLock(&Queue->Lock, &Irql);
    Queue->Shutdown = TRUE;
    KeReleaseSpinLock(&Queue->Lock, Irql);
    while ((Irp = IoCsqRemoveNextIrp(&Queue->Csq, NULL)) != NULL)
        HttpComplete(Irp, STATUS_CANCELLED, 0);
}

static NTSTATUS
HttpOpen(PFILE_OBJECT File)
{
    HTTP_QUEUE *Queue;
    NTSTATUS Status = STATUS_QUOTA_EXCEEDED;

    if (File->FileName.Length)
        return STATUS_OBJECT_NAME_INVALID;
    if (InterlockedIncrement(&QueueCount) <= HTTP_MAX_QUEUES)
    {
        Queue = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Queue), HTTP_TAG);
        Status = STATUS_INSUFFICIENT_RESOURCES;
        if (Queue)
        {
            RtlZeroMemory(Queue, sizeof(*Queue));
            KeInitializeSpinLock(&Queue->Lock);
            InitializeListHead(&Queue->Waiters);
            Status = IoCsqInitializeEx(&Queue->Csq, HttpInsert, HttpRemove, HttpPeek,
                                       HttpAcquire, HttpRelease, HttpCancel);
            if (NT_SUCCESS(Status))
            {
                File->FsContext = Queue;
                return STATUS_SUCCESS;
            }
            ExFreePoolWithTag(Queue, HTTP_TAG);
        }
    }
    InterlockedDecrement(&QueueCount);
    return Status;
}

static NTSTATUS NTAPI
HttpDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT File = Stack->FileObject;
    HTTP_QUEUE *Queue = File->FsContext;
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Bytes = 0;
    ULONG Length;

    UNREFERENCED_PARAMETER(Device);
    if (Stack->MajorFunction == IRP_MJ_CREATE)
        Status = HttpOpen(File);
    else if (!Queue)
        Status = STATUS_INVALID_HANDLE;
    else if (Stack->MajorFunction == IRP_MJ_CLEANUP)
    {
        HttpShutdown(Queue);
        Status = STATUS_SUCCESS;
    }
    else if (Stack->MajorFunction == IRP_MJ_CLOSE)
    {
        File->FsContext = NULL;
        ExFreePoolWithTag(Queue, HTTP_TAG);
        InterlockedDecrement(&QueueCount);
        Status = STATUS_SUCCESS;
    }
    else if (Stack->MajorFunction == IRP_MJ_DEVICE_CONTROL)
    {
        Length = Stack->Parameters.DeviceIoControl.OutputBufferLength;
        switch (Stack->Parameters.DeviceIoControl.IoControlCode)
        {
            case IOCTL_HTTP_QUEUE_CHECK:
                if (Length < sizeof(ULONG))
                    Status = STATUS_BUFFER_TOO_SMALL;
                else
                {
                    *(PULONG)Irp->AssociatedIrp.SystemBuffer = HTTP_QUEUE_SIGNATURE;
                    Bytes = sizeof(ULONG);
                    Status = STATUS_SUCCESS;
                }
                break;

            case IOCTL_HTTP_QUEUE_SHUTDOWN:
                HttpShutdown(Queue);
                Status = STATUS_SUCCESS;
                break;

            case IOCTL_HTTP_QUEUE_RECEIVE:
                if (!Length || Length > HTTP_QUEUE_MAX_RECEIVE || !Irp->MdlAddress)
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
                Status = IoCsqInsertIrpEx(&Queue->Csq, Irp, NULL, NULL);
                if (!NT_SUCCESS(Status))
                    HttpComplete(Irp, Status, 0);
                return STATUS_PENDING;
        }
    }
    HttpComplete(Irp, Status, Bytes);
    return Status;
}

static VOID NTAPI
HttpUnload(PDRIVER_OBJECT Driver)
{
    IoDeleteSymbolicLink(&Link);
    IoDeleteDevice(Driver->DeviceObject);
    WskDeregister(&Registration);
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(HTTP_QUEUE_DEVICE);
    PDEVICE_OBJECT Device;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);
    Status = WskRegister(&Client, &Registration);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = IoCreateDeviceSecure(Driver, 0, &Name, FILE_DEVICE_NETWORK, FILE_DEVICE_SECURE_OPEN,
                                  FALSE, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL, NULL, &Device);
    if (NT_SUCCESS(Status))
    {
        Driver->MajorFunction[IRP_MJ_CREATE] = HttpDispatch;
        Driver->MajorFunction[IRP_MJ_CLEANUP] = HttpDispatch;
        Driver->MajorFunction[IRP_MJ_CLOSE] = HttpDispatch;
        Driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HttpDispatch;
        Driver->DriverUnload = HttpUnload;
        Status = IoCreateSymbolicLink(&Link, &Name);
        if (NT_SUCCESS(Status))
        {
            Device->Flags &= ~DO_DEVICE_INITIALIZING;
            return STATUS_SUCCESS;
        }
        IoDeleteDevice(Device);
    }
    WskDeregister(&Registration);
    return Status;
}
