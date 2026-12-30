/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     PnP driver that registers with WMI while its own start still runs
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <ntifs.h>
#include <wmistr.h>

/*
 * The fixture is one root-enumerated device and nothing else: no bus, no
 * child, no second stack. It registers itself with WMI from inside its
 * own IRP_MN_START_DEVICE and then holds that start open for a while,
 * which is the whole point of the test. A registration query that does
 * not wait for the devnode arrives inside that window and is recorded as
 * early; one that waits cannot arrive before the window closes.
 *
 * Only one instance is ever installed, so the lower device object is a
 * single static and not a device extension. There is deliberately no
 * DriverUnload either: the driver stays loaded until the machine goes
 * down, which is all a one-shot test in a fresh VM needs.
 */

#define START_HOLD_MS 500

static WCHAR ServicePath[260];
static PDEVICE_OBJECT LowerDevice;
static volatile LONG StackStarted;
static volatile LONG RegInfoCount;
static volatile LONG RegInfoBeforeStart;
static BOOLEAN Registered;

static VOID Record(PCWSTR Name, ULONG Value)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServicePath, (PWSTR)Name, REG_DWORD,
                          &Value, sizeof(Value));
}

static NTSTATUS NTAPI ForwardComplete(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Sends the IRP down and waits for it, leaving it ours to complete */
static NTSTATUS ForwardAndWait(PIRP Irp)
{
    KEVENT Event;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, ForwardComplete, &Event, TRUE, TRUE, TRUE);
    IoCallDriver(LowerDevice, Irp);
    KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
    return Irp->IoStatus.Status;
}

static NTSTATUS Pass(PIRP Irp)
{
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(LowerDevice, Irp);
}

static NTSTATUS NTAPI DispatchPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    LARGE_INTEGER Hold;
    NTSTATUS Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = ForwardAndWait(Irp);
            if (NT_SUCCESS(Status))
            {
                /* Like a hub child PDO, this registers as its stack starts */
                Status = IoWMIRegistrationControl(DeviceObject, WMIREG_ACTION_REGISTER);
                Record(L"RegisterStatus", (ULONG)Status);
                Registered = NT_SUCCESS(Status);

                /*
                 * Hold the start open. A query that goes out without waiting
                 * for the devnode has this long to arrive, and the test only
                 * means anything because of this margin.
                 */
                Hold.QuadPart = -10000LL * START_HOLD_MS;
                KeDelayExecutionThread(KernelMode, FALSE, &Hold);

                InterlockedExchange(&StackStarted, 1);
                Record(L"StackStarted", 1);
                Status = STATUS_SUCCESS;
            }
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;

        case IRP_MN_REMOVE_DEVICE:
            if (Registered)
            {
                IoWMIRegistrationControl(DeviceObject, WMIREG_ACTION_DEREGISTER);
                Registered = FALSE;
            }
            Status = Pass(Irp);
            IoDetachDevice(LowerDevice);
            LowerDevice = NULL;
            IoDeleteDevice(DeviceObject);
            return Status;

        default:
            return Pass(Irp);
    }
}

/*
 * The device answers the queries of its own registration and declares no
 * GUIDs, so WMI asks it nothing further. What the test reads is when the
 * first of these arrived: the early flag is written before the count, so
 * a reader that sees a count can trust the flag beside it.
 */
static NTSTATUS NTAPI DispatchSystemControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PWMIREGINFOW RegInfo;

    if ((Stack->MinorFunction != IRP_MN_REGINFO && Stack->MinorFunction != IRP_MN_REGINFO_EX) ||
        Stack->Parameters.WMI.ProviderId != (ULONG_PTR)DeviceObject)
    {
        return Pass(Irp);
    }

    if (!StackStarted)
    {
        InterlockedExchange(&RegInfoBeforeStart, 1);
        Record(L"RegInfoBeforeStart", 1);
    }
    Record(L"RegInfoCount", (ULONG)InterlockedIncrement(&RegInfoCount));

    if (Stack->Parameters.WMI.BufferSize < sizeof(WMIREGINFOW))
    {
        /* Short buffer, answered the way WMI asks: the size needed goes in
         * the first ULONG, and that ULONG is all that was written */
        if (Stack->Parameters.WMI.BufferSize >= sizeof(ULONG))
        {
            *(PULONG)Stack->Parameters.WMI.Buffer = sizeof(WMIREGINFOW);
            Irp->IoStatus.Information = sizeof(ULONG);
        }
        else
        {
            Irp->IoStatus.Information = 0;
        }
        Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_BUFFER_TOO_SMALL;
    }

    RegInfo = Stack->Parameters.WMI.Buffer;
    RtlZeroMemory(RegInfo, sizeof(*RegInfo));
    RegInfo->BufferSize = sizeof(*RegInfo);
    Irp->IoStatus.Information = sizeof(*RegInfo);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI DispatchPower(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(LowerDevice, Irp);
}

static NTSTATUS NTAPI DispatchAny(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    if (!LowerDevice)
    {
        Irp->IoStatus.Status = STATUS_NO_SUCH_DEVICE;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_NO_SUCH_DEVICE;
    }
    return Pass(Irp);
}

static NTSTATUS NTAPI TestAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo;
    NTSTATUS Status;

    Status = IoCreateDevice(DriverObject, 0, NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &Fdo);
    if (!NT_SUCCESS(Status))
        return Status;

    LowerDevice = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (!LowerDevice)
    {
        IoDeleteDevice(Fdo);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    ULONG Function;

    if (RegistryPath->Length >= sizeof(ServicePath))
        return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(ServicePath, RegistryPath->Buffer, RegistryPath->Length);
    ServicePath[RegistryPath->Length / sizeof(WCHAR)] = UNICODE_NULL;

    for (Function = 0; Function <= IRP_MJ_MAXIMUM_FUNCTION; Function++)
        DriverObject->MajorFunction[Function] = DispatchAny;
    DriverObject->MajorFunction[IRP_MJ_PNP] = DispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = DispatchPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = DispatchSystemControl;
    DriverObject->DriverExtension->AddDevice = TestAddDevice;
    return STATUS_SUCCESS;
}
