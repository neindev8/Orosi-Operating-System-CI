/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Internal mouse requests a PS/2 filter driver sends to the i8042 port driver
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <kmt_test.h>
#include <ntdd8042.h>

static
NTSTATUS
SendInternal(
    _In_ PDEVICE_OBJECT Device,
    _In_ ULONG Code,
    _In_opt_ PVOID Buffer,
    _In_ ULONG Length)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(Code, Device, Buffer, Length, NULL, 0, TRUE, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = IoCallDriver(Device, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    return Status;
}

static
PDEVICE_OBJECT
FindMouse(VOID)
{
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\i8042prt");
    PDEVICE_OBJECT *List, Found = NULL;
    PDRIVER_OBJECT Driver;
    ULONG Count = 0, Index;
    NTSTATUS Status;

    Status = ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0, IoDriverObjectType, KernelMode, NULL,
                                     (PVOID *)&Driver);
    if (!NT_SUCCESS(Status))
        return NULL;

    IoEnumerateDeviceObjectList(Driver, NULL, 0, &Count);
    List = ExAllocatePoolWithTag(NonPagedPool, (Count + 16) * sizeof(PDEVICE_OBJECT), 'm24i');
    if (List != NULL)
    {
        Status = IoEnumerateDeviceObjectList(Driver, List, (Count + 16) * sizeof(PDEVICE_OBJECT), &Count);
        if (NT_SUCCESS(Status))
        {
            for (Index = 0; Index < Count; Index++)
            {
                INTERNAL_I8042_START_INFORMATION Info;

                /* The port devices take the type of their PDO: only the mouse one answers this request */
                if (!Found && SendInternal(List[Index], IOCTL_INTERNAL_I8042_MOUSE_START_INFORMATION,
                                           &Info, sizeof(Info)) != STATUS_INVALID_DEVICE_REQUEST)
                    Found = List[Index];
                else
                    ObDereferenceObject(List[Index]);
            }
        }
        ExFreePoolWithTag(List, 'm24i');
    }
    ObDereferenceObject(Driver);
    return Found;
}

START_TEST(IoI8042MouseHooks)
{
    INTERNAL_I8042_START_INFORMATION Info;
    UCHAR Rate[2] = { 0xF3, 0x64 };
    UCHAR Bytes[16];
    INTERNAL_I8042_HOOK_MOUSE Hook;
    PDEVICE_OBJECT Mouse = FindMouse();

    if (skip(Mouse != NULL, "no i8042 mouse port device\n"))
        return;

    RtlFillMemory(&Info, sizeof(Info), 0xCC);
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_START_INFORMATION, &Info, sizeof(Info)), STATUS_SUCCESS);
    ok_eq_ulong(Info.Size, sizeof(Info));
    ok(Info.InterruptObject != NULL, "InterruptObject is NULL\n");
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_START_INFORMATION, &Info, sizeof(Info) - 1),
              STATUS_INVALID_PARAMETER);
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_START_INFORMATION, NULL, 0), STATUS_INVALID_PARAMETER);

    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER, NULL, 0), STATUS_INVALID_PARAMETER);
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER, Bytes, 0), STATUS_INVALID_PARAMETER);

    /* Set the default sample rate: the device acknowledges both bytes */
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER, Rate, sizeof(Rate)), STATUS_SUCCESS);
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER, Rate, sizeof(Rate)), STATUS_SUCCESS);

    /* A filter driver receives the port driver's write and queue callbacks in the hook structure */
    RtlZeroMemory(&Hook, sizeof(Hook));
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_HOOK_MOUSE, &Hook, sizeof(Hook)), STATUS_SUCCESS);
    ok(Hook.IsrWritePort != NULL, "IsrWritePort is NULL\n");
    ok(Hook.QueueMousePacket != NULL, "QueueMousePacket is NULL\n");
    ok(Hook.CallContext != NULL, "CallContext is NULL\n");
    ok_eq_hex(SendInternal(Mouse, IOCTL_INTERNAL_I8042_HOOK_MOUSE, &Hook, sizeof(Hook) - 1), STATUS_INVALID_PARAMETER);

    ObDereferenceObject(Mouse);
}
