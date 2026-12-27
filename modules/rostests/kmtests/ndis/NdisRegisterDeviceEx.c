/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     NdisRegisterDeviceEx / NdisDeregisterDeviceEx control devices
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif193@gmail.com>
 */

#define NDIS_MINIPORT_DRIVER 1
#define NDIS680_MINIPORT 1
#include <kmt_test.h>
#include <ndis.h>

/* Declared in ndk/iofuncs.h, which the kernel-mode half of kmt_platform.h
 * does not pull in. */
NTSTATUS
NTAPI
IoCreateDriver(
    _In_opt_ PUNICODE_STRING DriverName,
    _In_ PDRIVER_INITIALIZE InitializationFunction);

#define NDIS_CTL_TAG                'tcdN'
#define NDIS_CTL_IOCTL_INFORMATION  0x5ac3u
#define NDIS_CTL_EXTENSION_SIZE     64
#define NDIS_CTL_EXTENSION_PATTERN  0xA5

static UNICODE_STRING NdisCtlDeviceName =
    RTL_CONSTANT_STRING(L"\\Device\\KmtNdisControlTest");
static UNICODE_STRING NdisCtlSymbolicName =
    RTL_CONSTANT_STRING(L"\\DosDevices\\KmtNdisControlTest");
static UNICODE_STRING NdisCtlRegistryPath =
    RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\NdisControlTest");

static PDEVICE_OBJECT NdisCtlExpectedDevice;
static LONG NdisCtlCreateCount;
static LONG NdisCtlCloseCount;
static LONG NdisCtlCleanupCount;
static LONG NdisCtlControlCount;

/* The control device is created on this driver object with IoCreateDevice,
 * which references it, and it is opened by name, so it has to be a real
 * object manager object: a pool block shaped like a DRIVER_OBJECT would be
 * referenced through an object header that is not there. */
static PDRIVER_OBJECT NdisCtlDriverObject;

static
NTSTATUS
NTAPI
NdisCtlDriverInitialize(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    NdisCtlDriverObject = DriverObject;
    return STATUS_SUCCESS;
}

/* None of the helper registration's miniport handlers has anything to drive:
 * it never gets an adapter. Each one says which it was if it is called anyway.
 * MiniportDriverUnload is the exception - NDIS routes the driver object's
 * unload through it, so it is expected to run once when the helper driver is
 * torn down at the end of the test. */
static LONG NdisCtlUnloadCount;

#define NDIS_CTL_DEFINE_STUB(Name)                                      \
static                                                                  \
VOID                                                                    \
NTAPI                                                                   \
NdisCtlHandler##Name(VOID)                                              \
{                                                                       \
    ok(FALSE, "the miniport " #Name " handler was called\n");           \
}

NDIS_CTL_DEFINE_STUB(Initialize)
NDIS_CTL_DEFINE_STUB(Halt)
NDIS_CTL_DEFINE_STUB(Pause)
NDIS_CTL_DEFINE_STUB(Restart)
NDIS_CTL_DEFINE_STUB(OidRequest)
NDIS_CTL_DEFINE_STUB(CancelOidRequest)
NDIS_CTL_DEFINE_STUB(Send)
NDIS_CTL_DEFINE_STUB(Return)
NDIS_CTL_DEFINE_STUB(CancelSend)
NDIS_CTL_DEFINE_STUB(PnpEvent)
NDIS_CTL_DEFINE_STUB(Shutdown)

static
VOID
NTAPI
NdisCtlHandlerUnload(VOID)
{
    InterlockedIncrement(&NdisCtlUnloadCount);
}

#define NDIS_CTL_HANDLER(Type, Name) ((Type *)(PVOID)NdisCtlHandler##Name)

static
NTSTATUS
NTAPI
NdisCtlDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION  IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS            Status = STATUS_SUCCESS;
    ULONG_PTR           Information = 0;

    ok(DeviceObject == NdisCtlExpectedDevice,
       "a control-device IRP was dispatched to %p, expected %p\n",
       DeviceObject, NdisCtlExpectedDevice);

    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_CREATE:
            InterlockedIncrement(&NdisCtlCreateCount);
            break;
        case IRP_MJ_CLOSE:
            InterlockedIncrement(&NdisCtlCloseCount);
            break;
        case IRP_MJ_CLEANUP:
            InterlockedIncrement(&NdisCtlCleanupCount);
            break;
        case IRP_MJ_DEVICE_CONTROL:
            InterlockedIncrement(&NdisCtlControlCount);
            Information = NDIS_CTL_IOCTL_INFORMATION;
            break;
        default:
            ok(FALSE, "an unexpected major function %u reached the control device\n",
               IoStack->MajorFunction);
            Status = STATUS_NOT_SUPPORTED;
            break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
VOID
NdisCtlInitializeAttributes(
    _Out_ PNDIS_DEVICE_OBJECT_ATTRIBUTES Attributes,
    _In_ PDRIVER_DISPATCH *MajorFunctions)
{
    RtlZeroMemory(Attributes, sizeof(*Attributes));
    Attributes->Header.Type = NDIS_OBJECT_TYPE_DEVICE_OBJECT_ATTRIBUTES;
    Attributes->Header.Revision = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    Attributes->Header.Size = NDIS_SIZEOF_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    Attributes->DeviceName = &NdisCtlDeviceName;
    Attributes->SymbolicName = &NdisCtlSymbolicName;
    Attributes->MajorFunctions = MajorFunctions;
    Attributes->ExtensionSize = NDIS_CTL_EXTENSION_SIZE;
}

static
VOID
NdisCtlInitializeMajorFunctions(
    _Out_writes_(IRP_MJ_MAXIMUM_FUNCTION + 1) PDRIVER_DISPATCH *MajorFunctions)
{
    RtlZeroMemory(MajorFunctions, (IRP_MJ_MAXIMUM_FUNCTION + 1) * sizeof(PDRIVER_DISPATCH));
    MajorFunctions[IRP_MJ_CREATE] = NdisCtlDispatch;
    MajorFunctions[IRP_MJ_CLOSE] = NdisCtlDispatch;
    MajorFunctions[IRP_MJ_CLEANUP] = NdisCtlDispatch;
    MajorFunctions[IRP_MJ_DEVICE_CONTROL] = NdisCtlDispatch;
}

static
BOOLEAN
NdisCtlRegisterMiniportDriver(
    _Out_ PNDIS_HANDLE DriverHandle)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Characteristics;
    NDIS_STATUS Status;
    NTSTATUS NtStatus;

    *DriverHandle = NULL;
    NdisCtlDriverObject = NULL;

    NtStatus = IoCreateDriver(NULL, NdisCtlDriverInitialize);
    ok(NtStatus == STATUS_SUCCESS, "IoCreateDriver returned 0x%08lx\n", NtStatus);
    if (!NT_SUCCESS(NtStatus) || NdisCtlDriverObject == NULL)
        return FALSE;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Characteristics.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MinorNdisVersion = 20;
    Characteristics.InitializeHandlerEx = NDIS_CTL_HANDLER(MINIPORT_INITIALIZE, Initialize);
    Characteristics.HaltHandlerEx = NDIS_CTL_HANDLER(MINIPORT_HALT, Halt);
    Characteristics.UnloadHandler = NDIS_CTL_HANDLER(MINIPORT_UNLOAD, Unload);
    Characteristics.PauseHandler = NDIS_CTL_HANDLER(MINIPORT_PAUSE, Pause);
    Characteristics.RestartHandler = NDIS_CTL_HANDLER(MINIPORT_RESTART, Restart);
    Characteristics.OidRequestHandler = NDIS_CTL_HANDLER(MINIPORT_OID_REQUEST, OidRequest);
    Characteristics.SendNetBufferListsHandler = NDIS_CTL_HANDLER(MINIPORT_SEND_NET_BUFFER_LISTS, Send);
    Characteristics.ReturnNetBufferListsHandler = NDIS_CTL_HANDLER(MINIPORT_RETURN_NET_BUFFER_LISTS, Return);
    Characteristics.CancelSendHandler = NDIS_CTL_HANDLER(MINIPORT_CANCEL_SEND, CancelSend);
    Characteristics.DevicePnPEventNotifyHandler = NDIS_CTL_HANDLER(MINIPORT_DEVICE_PNP_EVENT_NOTIFY, PnpEvent);
    Characteristics.ShutdownHandlerEx = NDIS_CTL_HANDLER(MINIPORT_SHUTDOWN, Shutdown);
    Characteristics.CancelOidRequestHandler = NDIS_CTL_HANDLER(MINIPORT_CANCEL_OID_REQUEST, CancelOidRequest);

    Status = NdisMRegisterMiniportDriver(NdisCtlDriverObject,
                                         &NdisCtlRegistryPath,
                                         NULL,
                                         &Characteristics,
                                         DriverHandle);
    if (Status != NDIS_STATUS_SUCCESS || *DriverHandle == NULL)
    {
        ok(FALSE, "the helper miniport registration returned 0x%08lx\n", Status);
        ObMakeTemporaryObject(NdisCtlDriverObject);
        ObDereferenceObject(NdisCtlDriverObject);
        NdisCtlDriverObject = NULL;
        return FALSE;
    }

    return TRUE;
}

/* Every way the attributes themselves can be wrong is rejected before any
 * device is created, and neither output is left set. */
static
VOID
NdisCtlTestParameterValidation(
    _In_ NDIS_HANDLE DriverHandle)
{
    PDRIVER_DISPATCH MajorFunctions[IRP_MJ_MAXIMUM_FUNCTION + 1];
    NDIS_DEVICE_OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING OddSymbolicName;
    PDEVICE_OBJECT Device;
    NDIS_HANDLE Handle;
    NDIS_STATUS Status;

    NdisCtlInitializeMajorFunctions(MajorFunctions);

    Device = (PDEVICE_OBJECT)(ULONG_PTR)-1;
    Handle = (NDIS_HANDLE)(ULONG_PTR)-1;
    Status = NdisRegisterDeviceEx(DriverHandle, NULL, &Device, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "no attributes returned 0x%08lx\n", Status);
    ok(Device == NULL, "no attributes left the device object as %p\n", Device);
    ok(Handle == NULL, "no attributes left the handle as %p\n", Handle);

    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, NULL, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "no device object output returned 0x%08lx\n", Status);

    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, NULL);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "no handle output returned 0x%08lx\n", Status);

    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    Attributes.DeviceName = NULL;
    Device = (PDEVICE_OBJECT)(ULONG_PTR)-1;
    Handle = (NDIS_HANDLE)(ULONG_PTR)-1;
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "no device name returned 0x%08lx\n", Status);
    ok(Device == NULL, "no device name left the device object as %p\n", Device);
    ok(Handle == NULL, "no device name left the handle as %p\n", Handle);

    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    Attributes.MajorFunctions = NULL;
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "no major functions returned 0x%08lx\n", Status);

    /* A symbolic name is copied into a NUL-terminated buffer, so a length that
     * is not a whole number of characters cannot be honoured. */
    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    OddSymbolicName = NdisCtlSymbolicName;
    OddSymbolicName.Length = 3;
    Attributes.SymbolicName = &OddSymbolicName;
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "an odd symbolic name length returned 0x%08lx\n", Status);

    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    OddSymbolicName = NdisCtlSymbolicName;
    OddSymbolicName.Buffer = NULL;
    Attributes.SymbolicName = &OddSymbolicName;
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "a symbolic name with no buffer returned 0x%08lx\n", Status);

    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    Attributes.ExtensionSize = MAXULONG;
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_INVALID_PARAMETER,
       "an extension size that overflows returned 0x%08lx\n", Status);
}

/* A handle that belongs to no registered driver and to no live adapter is
 * refused. This also guards the miniport-adapter-handle fallback against
 * degenerating into "accept anything". */
static
VOID
NdisCtlTestUnknownHandles(VOID)
{
    PDRIVER_DISPATCH MajorFunctions[IRP_MJ_MAXIMUM_FUNCTION + 1];
    NDIS_DEVICE_OBJECT_ATTRIBUTES Attributes;
    PDEVICE_OBJECT Device;
    NDIS_HANDLE Handle;
    NDIS_STATUS Status;
    PVOID Stranger;

    NdisCtlInitializeMajorFunctions(MajorFunctions);
    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);

    Device = (PDEVICE_OBJECT)(ULONG_PTR)-1;
    Handle = (NDIS_HANDLE)(ULONG_PTR)-1;
    Status = NdisRegisterDeviceEx(NULL, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_NOT_SUPPORTED,
       "a NULL handle returned 0x%08lx\n", Status);
    ok(Device == NULL, "a NULL handle left the device object as %p\n", Device);
    ok(Handle == NULL, "a NULL handle left the handle as %p\n", Handle);

    Stranger = ExAllocatePoolZero(NonPagedPool, PAGE_SIZE, NDIS_CTL_TAG);
    if (!skip(Stranger != NULL, "no memory for the stranger handle\n"))
    {
        Device = (PDEVICE_OBJECT)(ULONG_PTR)-1;
        Handle = (NDIS_HANDLE)(ULONG_PTR)-1;
        Status = NdisRegisterDeviceEx((NDIS_HANDLE)Stranger, &Attributes,
                                      &Device, &Handle);
        ok(Status == NDIS_STATUS_NOT_SUPPORTED,
           "a handle that is neither a driver nor an adapter returned 0x%08lx\n",
           Status);
        ok(Device == NULL, "a stranger handle left the device object as %p\n", Device);
        ok(Handle == NULL, "a stranger handle left the handle as %p\n", Handle);
        ExFreePoolWithTag(Stranger, NDIS_CTL_TAG);
    }
}

/* Registering with the driver handle creates a usable device: it carries the
 * caller's reserved extension, its name and symbolic link resolve, and IRPs for
 * the major functions the caller asked for reach the caller's own dispatch. */
static
VOID
NdisCtlTestRegisteredDevice(
    _In_ NDIS_HANDLE DriverHandle,
    _In_ PDRIVER_OBJECT ExpectedDriverObject)
{
    PDRIVER_DISPATCH MajorFunctions[IRP_MJ_MAXIMUM_FUNCTION + 1];
    NDIS_DEVICE_OBJECT_ATTRIBUTES Attributes;
    PDEVICE_OBJECT Device = NULL;
    PDEVICE_OBJECT Resolved = NULL;
    PDEVICE_OBJECT Second = (PDEVICE_OBJECT)(ULONG_PTR)-1;
    PFILE_OBJECT FileObject = NULL;
    NDIS_HANDLE Handle = NULL;
    NDIS_HANDLE SecondHandle = (NDIS_HANDLE)(ULONG_PTR)-1;
    NDIS_STATUS Status;
    NTSTATUS NtStatus;
    PDRIVER_DISPATCH SavedPnp;
    PDRIVER_DISPATCH SavedPower;
    PDRIVER_DISPATCH SavedSystemControl;
    PUCHAR Extension;
    ULONG i;

    NdisCtlInitializeMajorFunctions(MajorFunctions);
    /* NDIS keeps these three for itself and must not hand them to a caller. */
    MajorFunctions[IRP_MJ_PNP] = NdisCtlDispatch;
    MajorFunctions[IRP_MJ_POWER] = NdisCtlDispatch;
    MajorFunctions[IRP_MJ_SYSTEM_CONTROL] = NdisCtlDispatch;
    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);

    SavedPnp = ExpectedDriverObject->MajorFunction[IRP_MJ_PNP];
    SavedPower = ExpectedDriverObject->MajorFunction[IRP_MJ_POWER];
    SavedSystemControl = ExpectedDriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL];

    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_SUCCESS,
       "registering a control device returned 0x%08lx\n", Status);
    if (skip(Status == NDIS_STATUS_SUCCESS && Device != NULL && Handle != NULL,
             "no control device to examine\n"))
    {
        return;
    }

    NdisCtlExpectedDevice = Device;

    ok(Device->DriverObject == ExpectedDriverObject,
       "the control device belongs to driver object %p, expected %p\n",
       Device->DriverObject, ExpectedDriverObject);
    ok(Device->DeviceType == FILE_DEVICE_NETWORK,
       "the control device has type 0x%08lx\n", (ULONG)Device->DeviceType);
    ok((Device->Flags & DO_DEVICE_INITIALIZING) == 0,
       "the control device is still initializing, flags 0x%08lx\n", Device->Flags);

    /* The caller's reserved extension is its own storage, past NDIS's block. */
    Extension = NdisGetDeviceReservedExtension(Device);
    ok(Extension != NULL, "the control device has no reserved extension\n");
    if (Extension != NULL)
    {
        ok((PVOID)Extension > Device->DeviceExtension,
           "the reserved extension %p overlaps NDIS's own block at %p\n",
           Extension, Device->DeviceExtension);
        RtlFillMemory(Extension, NDIS_CTL_EXTENSION_SIZE, NDIS_CTL_EXTENSION_PATTERN);
        for (i = 0; i < NDIS_CTL_EXTENSION_SIZE; i++)
        {
            if (Extension[i] != NDIS_CTL_EXTENSION_PATTERN)
            {
                ok(FALSE, "the reserved extension byte %lu reads 0x%02x\n",
                   i, Extension[i]);
                break;
            }
        }
    }

    /* NDIS owns PNP, POWER and SYSTEM_CONTROL even when the caller asks. */
    ok(ExpectedDriverObject->MajorFunction[IRP_MJ_PNP] == SavedPnp,
       "NDIS gave IRP_MJ_PNP away to the control driver\n");
    ok(ExpectedDriverObject->MajorFunction[IRP_MJ_POWER] == SavedPower,
       "NDIS gave IRP_MJ_POWER away to the control driver\n");
    ok(ExpectedDriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] == SavedSystemControl,
       "NDIS gave IRP_MJ_SYSTEM_CONTROL away to the control driver\n");
    ok(ExpectedDriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] != NULL,
       "the driver object has no dispatch for IRP_MJ_DEVICE_CONTROL\n");
    ok(ExpectedDriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] != NdisCtlDispatch,
       "NDIS installed the caller's handler on the driver object directly\n");

    /* The same device name cannot be registered twice. */
    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Second, &SecondHandle);
    ok(Status == (NDIS_STATUS)STATUS_OBJECT_NAME_COLLISION,
       "registering the same device name twice returned 0x%08lx\n", Status);
    if (Status == NDIS_STATUS_SUCCESS)
        NdisDeregisterDeviceEx(SecondHandle);

    /* The symbolic link resolves to this very device, and opening it drives
     * the caller's IRP_MJ_CREATE. */
    NtStatus = IoGetDeviceObjectPointer(&NdisCtlSymbolicName,
                                        FILE_READ_DATA | FILE_WRITE_DATA,
                                        &FileObject,
                                        &Resolved);
    ok(NtStatus == STATUS_SUCCESS,
       "opening the symbolic link returned 0x%08lx\n", NtStatus);
    if (!skip(NT_SUCCESS(NtStatus), "the control device did not open\n"))
    {
        KEVENT Event;
        IO_STATUS_BLOCK IoStatus;
        PIRP Irp;

        ok(Resolved == Device,
           "the symbolic link resolved to %p, expected %p\n", Resolved, Device);
        ok(NdisCtlCreateCount == 1,
           "the caller's IRP_MJ_CREATE ran %ld time(s)\n", NdisCtlCreateCount);

        KeInitializeEvent(&Event, NotificationEvent, FALSE);
        RtlZeroMemory(&IoStatus, sizeof(IoStatus));
        Irp = IoBuildDeviceIoControlRequest(
                  CTL_CODE(FILE_DEVICE_NETWORK, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS),
                  Device, NULL, 0, NULL, 0, FALSE, &Event, &IoStatus);
        if (!skip(Irp != NULL, "no IRP for the control device\n"))
        {
            NtStatus = IoCallDriver(Device, Irp);
            if (NtStatus == STATUS_PENDING)
            {
                KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
                NtStatus = IoStatus.Status;
            }
            ok(NtStatus == STATUS_SUCCESS,
               "the control IOCTL returned 0x%08lx\n", NtStatus);
            ok(NdisCtlControlCount == 1,
               "the caller's IRP_MJ_DEVICE_CONTROL ran %ld time(s)\n",
               NdisCtlControlCount);
            ok(IoStatus.Information == NDIS_CTL_IOCTL_INFORMATION,
               "the control IOCTL reported %Iu bytes\n", IoStatus.Information);
        }

        ObDereferenceObject(FileObject);
        ok(NdisCtlCleanupCount == 1,
           "the caller's IRP_MJ_CLEANUP ran %ld time(s)\n", NdisCtlCleanupCount);
        ok(NdisCtlCloseCount == 1,
           "the caller's IRP_MJ_CLOSE ran %ld time(s)\n", NdisCtlCloseCount);
    }

    NdisDeregisterDeviceEx(Handle);
    NdisCtlExpectedDevice = NULL;

    /* Both names are gone once the device is deregistered. */
    FileObject = NULL;
    Resolved = NULL;
    NtStatus = IoGetDeviceObjectPointer(&NdisCtlSymbolicName,
                                        FILE_READ_DATA,
                                        &FileObject,
                                        &Resolved);
    ok(NtStatus == STATUS_OBJECT_NAME_NOT_FOUND,
       "the symbolic link still opens after deregistering: 0x%08lx\n", NtStatus);
    if (NT_SUCCESS(NtStatus))
        ObDereferenceObject(FileObject);

    FileObject = NULL;
    Resolved = NULL;
    NtStatus = IoGetDeviceObjectPointer(&NdisCtlDeviceName,
                                        FILE_READ_DATA,
                                        &FileObject,
                                        &Resolved);
    ok(NtStatus == STATUS_OBJECT_NAME_NOT_FOUND,
       "the device name still opens after deregistering: 0x%08lx\n", NtStatus);
    if (NT_SUCCESS(NtStatus))
        ObDereferenceObject(FileObject);
}

/* A control device can be registered without a symbolic name at all: only the
 * device name is then published. */
static
VOID
NdisCtlTestWithoutSymbolicName(
    _In_ NDIS_HANDLE DriverHandle)
{
    PDRIVER_DISPATCH MajorFunctions[IRP_MJ_MAXIMUM_FUNCTION + 1];
    NDIS_DEVICE_OBJECT_ATTRIBUTES Attributes;
    PDEVICE_OBJECT Device = NULL;
    PDEVICE_OBJECT Resolved = NULL;
    PFILE_OBJECT FileObject = NULL;
    NDIS_HANDLE Handle = NULL;
    NDIS_STATUS Status;
    NTSTATUS NtStatus;

    NdisCtlInitializeMajorFunctions(MajorFunctions);
    NdisCtlInitializeAttributes(&Attributes, MajorFunctions);
    Attributes.SymbolicName = NULL;
    Attributes.ExtensionSize = 0;

    Status = NdisRegisterDeviceEx(DriverHandle, &Attributes, &Device, &Handle);
    ok(Status == NDIS_STATUS_SUCCESS,
       "registering without a symbolic name returned 0x%08lx\n", Status);
    if (skip(Status == NDIS_STATUS_SUCCESS && Device != NULL, "no control device\n"))
        return;

    NdisCtlExpectedDevice = Device;

    NtStatus = IoGetDeviceObjectPointer(&NdisCtlSymbolicName,
                                        FILE_READ_DATA,
                                        &FileObject,
                                        &Resolved);
    ok(NtStatus == STATUS_OBJECT_NAME_NOT_FOUND,
       "a symbolic link exists although none was asked for: 0x%08lx\n", NtStatus);
    if (NT_SUCCESS(NtStatus))
        ObDereferenceObject(FileObject);

    FileObject = NULL;
    Resolved = NULL;
    NtStatus = IoGetDeviceObjectPointer(&NdisCtlDeviceName,
                                        FILE_READ_DATA,
                                        &FileObject,
                                        &Resolved);
    ok(NtStatus == STATUS_SUCCESS,
       "opening the device name returned 0x%08lx\n", NtStatus);
    if (NT_SUCCESS(NtStatus))
    {
        ok(Resolved == Device,
           "the device name resolved to %p, expected %p\n", Resolved, Device);
        ObDereferenceObject(FileObject);
    }

    NdisDeregisterDeviceEx(Handle);
    NdisCtlExpectedDevice = NULL;
}

START_TEST(NdisRegisterDeviceEx)
{
    NDIS_HANDLE DriverHandle;

    NdisCtlExpectedDevice = NULL;
    NdisCtlCreateCount = 0;
    NdisCtlCloseCount = 0;
    NdisCtlCleanupCount = 0;
    NdisCtlControlCount = 0;

    /* Deregistering nothing is a no-op, as a failed registration path does. */
    NdisDeregisterDeviceEx(NULL);

    NdisCtlTestUnknownHandles();

    if (skip(NdisCtlRegisterMiniportDriver(&DriverHandle), "no helper miniport driver\n"))
        return;

    NdisCtlTestParameterValidation(DriverHandle);
    NdisCtlTestRegisteredDevice(DriverHandle, NdisCtlDriverObject);
    NdisCtlTestWithoutSymbolicName(DriverHandle);

    NdisMDeregisterMiniportDriver(DriverHandle);
    ObMakeTemporaryObject(NdisCtlDriverObject);
    ObDereferenceObject(NdisCtlDriverObject);
    NdisCtlDriverObject = NULL;

    trace("the helper miniport unload handler ran %ld time(s)\n", NdisCtlUnloadCount);
}
