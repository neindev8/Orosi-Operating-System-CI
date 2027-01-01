/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/net/afd/afd/main.c
 * PURPOSE:          Ancillary functions driver
 * PROGRAMMER:       Art Yerkes (ayerkes@speakeasy.net)
 *                   Ahmed ARIF (arif.ing@outlook.com)
 * UPDATE HISTORY:
 * 20040630 Created
 *
 * Suggestions: Uniform naming (AfdXxx)
 */

/* INCLUDES */

#include "afd.h"

#if DBG

/* See debug.h for debug/trace constants */
//DWORD DebugTraceLevel = DEBUG_ULTRA;
DWORD DebugTraceLevel = MIN_TRACE;

#endif /* DBG */

/* FIXME: should depend on SystemSize */
ULONG AfdReceiveWindowSize = 0x40000;
ULONG AfdReportedReceiveWindowSize = 0x10000;
ULONG AfdSendWindowSize = 0x10000;

static LIST_ENTRY AfdAddressListChangeSockets;
static FAST_MUTEX AfdAddressListChangeLock;
static UNICODE_STRING AfdTdiClientName = RTL_CONSTANT_STRING(L"AFD");
static HANDLE AfdTdiBindingHandle;

/* Endpoints that outlived their handle while a graceful disconnect
   finishes. See the bounds in afd.h: these are ours, not Windows. */
static LIST_ENTRY AfdOrphanList;
static KSPIN_LOCK AfdOrphanLock;
static ULONG AfdOrphanCount;
ULONG AfdMaxOrphanedEndpoints = AFD_MAX_ORPHANED_ENDPOINTS;
ULONG AfdOrphanLifetimeSeconds = AFD_ORPHAN_LIFETIME_SECONDS;
ULONG AfdOrphanCountCapHits;
ULONG AfdOrphanLifetimeCapHits;

void OskitDumpBuffer( PCHAR Data, UINT Len ) {
    unsigned int i;

    for( i = 0; i < Len; i++ ) {
        if( i && !(i & 0xf) ) DbgPrint( "\n" );
        if( !(i & 0xf) ) DbgPrint( "%p: ", (Data + i) );
        DbgPrint( " %02x", Data[i] & 0xff );
    }
    DbgPrint("\n");
}

/* FUNCTIONS */

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);

NTSTATUS NTAPI
AfdGetDisconnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                        PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (FCB->DisconnectOptionsSize == 0)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    ASSERT(FCB->DisconnectOptions);

    if (FCB->FilledDisconnectOptions < BufferSize) BufferSize = FCB->FilledDisconnectOptions;

    return AfdCopyToCallerAndComplete(FCB, Irp, FCB->DisconnectOptions, BufferSize);
}

NTSTATUS
NTAPI
AfdSetDisconnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                        PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PVOID DisconnectOptions = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT DisconnectOptionsSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!DisconnectOptions)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (FCB->DisconnectOptions)
    {
        ExFreePoolWithTag(FCB->DisconnectOptions, TAG_AFD_DISCONNECT_OPTIONS);
        FCB->DisconnectOptions = NULL;
        FCB->DisconnectOptionsSize = 0;
        FCB->FilledDisconnectOptions = 0;
    }

    FCB->DisconnectOptions = ExAllocatePoolWithTag(PagedPool,
                                                   DisconnectOptionsSize,
                                                   TAG_AFD_DISCONNECT_OPTIONS);

    if (!FCB->DisconnectOptions)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    RtlCopyMemory(FCB->DisconnectOptions,
                  DisconnectOptions,
                  DisconnectOptionsSize);

    FCB->DisconnectOptionsSize = DisconnectOptionsSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdSetDisconnectOptionsSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                      PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PUINT DisconnectOptionsSize = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!DisconnectOptionsSize)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (BufferSize < sizeof(UINT))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (FCB->DisconnectOptions)
    {
        ExFreePoolWithTag(FCB->DisconnectOptions, TAG_AFD_DISCONNECT_OPTIONS);
        FCB->DisconnectOptionsSize = 0;
        FCB->FilledDisconnectOptions = 0;
    }

    FCB->DisconnectOptions = ExAllocatePoolWithTag(PagedPool,
                                                   *DisconnectOptionsSize,
                                                   TAG_AFD_DISCONNECT_OPTIONS);

    if (!FCB->DisconnectOptions) return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    FCB->DisconnectOptionsSize = *DisconnectOptionsSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS NTAPI
AfdGetDisconnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                  PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (FCB->DisconnectDataSize == 0)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    ASSERT(FCB->DisconnectData);

    if (FCB->FilledDisconnectData < BufferSize)
        BufferSize = FCB->FilledDisconnectData;

    return AfdCopyToCallerAndComplete(FCB, Irp, FCB->DisconnectData, BufferSize);
}

NTSTATUS
NTAPI
AfdSetDisconnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                     PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PVOID DisconnectData = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT DisconnectDataSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!DisconnectData)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (FCB->DisconnectData)
    {
        ExFreePoolWithTag(FCB->DisconnectData, TAG_AFD_DISCONNECT_DATA);
        FCB->DisconnectData = NULL;
        FCB->DisconnectDataSize = 0;
        FCB->FilledDisconnectData = 0;
    }

    FCB->DisconnectData = ExAllocatePoolWithTag(PagedPool,
                                                DisconnectDataSize,
                                                TAG_AFD_DISCONNECT_DATA);

    if (!FCB->DisconnectData)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    RtlCopyMemory(FCB->DisconnectData,
                  DisconnectData,
                  DisconnectDataSize);

    FCB->DisconnectDataSize = DisconnectDataSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdSetDisconnectDataSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                      PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PUINT DisconnectDataSize = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!DisconnectDataSize)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (BufferSize < sizeof(UINT))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (FCB->DisconnectData)
    {
        ExFreePoolWithTag(FCB->DisconnectData, TAG_AFD_DISCONNECT_DATA);
        FCB->DisconnectDataSize = 0;
        FCB->FilledDisconnectData = 0;
    }

    FCB->DisconnectData = ExAllocatePoolWithTag(PagedPool,
                                                *DisconnectDataSize,
                                                TAG_AFD_DISCONNECT_DATA);

    if (!FCB->DisconnectData)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    FCB->DisconnectDataSize = *DisconnectDataSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

static NTSTATUS NTAPI
AfdGetTdiHandles(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PULONG HandleFlags = LockRequest(Irp, IrpSp, TRUE, NULL);
    AFD_TDI_HANDLE_DATA LocalHandleData;
    AFD_TDI_HANDLE_DATA32 LocalHandleData32;
    PAFD_TDI_HANDLE_DATA HandleData = &LocalHandleData;
    PAFD_TDI_HANDLE_DATA32 HandleData32 = &LocalHandleData32;
    BOOLEAN Is32Bit = AfdIs32bitIoctl(Irp);
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!HandleFlags)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (IrpSp->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG) ||
        IrpSp->Parameters.DeviceIoControl.OutputBufferLength <
        (Is32Bit ? sizeof(*HandleData32) : sizeof(*HandleData)))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (Is32Bit)
    {
        Status = AfdCopyFromCaller(Irp, HandleData32, sizeof(*HandleData32));
        if (!NT_SUCCESS(Status))
            return UnlockAndMaybeComplete(FCB, Status, Irp, 0);

        if ((*HandleFlags) & AFD_ADDRESS_HANDLE)
            HandleData32->TdiAddressHandle = HandleToUlong(FCB->AddressFile.Handle);

        if ((*HandleFlags) & AFD_CONNECTION_HANDLE)
            HandleData32->TdiConnectionHandle = HandleToUlong(FCB->Connection.Handle);

        return UnlockAndMaybeComplete(FCB, AfdCopyToCaller(Irp, HandleData32, sizeof(*HandleData32)), Irp, 0);
    }

    Status = AfdCopyFromCaller(Irp, HandleData, sizeof(*HandleData));
    if (!NT_SUCCESS(Status))
        return UnlockAndMaybeComplete(FCB, Status, Irp, 0);

    if ((*HandleFlags) & AFD_ADDRESS_HANDLE)
        HandleData->TdiAddressHandle = FCB->AddressFile.Handle;

    if ((*HandleFlags) & AFD_CONNECTION_HANDLE)
        HandleData->TdiConnectionHandle = FCB->Connection.Handle;

    return UnlockAndMaybeComplete(FCB, AfdCopyToCaller(Irp, HandleData, sizeof(*HandleData)), Irp, 0);
}

static NTSTATUS NTAPI
AfdCreateSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                PIO_STACK_LOCATION IrpSp) {
    PAFD_FCB FCB;
    PFILE_OBJECT FileObject;
    PAFD_DEVICE_EXTENSION DeviceExt;
    PFILE_FULL_EA_INFORMATION EaInfo;
    PAFD_CREATE_PACKET ConnectInfo = NULL;
    //ULONG EaLength;
    PWCHAR EaInfoValue = NULL;
    //UINT Disposition;
    UINT i;
    NTSTATUS Status = STATUS_SUCCESS;

    AFD_DbgPrint(MID_TRACE,("AfdCreate(DeviceObject %p Irp %p)\n",
                            DeviceObject, Irp));

    DeviceExt = DeviceObject->DeviceExtension;
    FileObject = IrpSp->FileObject;
    FileObject->Flags |= FO_NAMED_PIPE;
    //Disposition = (IrpSp->Parameters.Create.Options >> 24) & 0xff;

    Irp->IoStatus.Information = 0;

    EaInfo = Irp->AssociatedIrp.SystemBuffer;

    if( EaInfo ) {
        /* The create packet and the transport name inside it must fit in the
         * EA buffer the caller gave. */
        if( IrpSp->Parameters.Create.EaLength < FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) ||
            EaInfo->EaNameLength + 1 >
                IrpSp->Parameters.Create.EaLength - FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) ||
            EaInfo->EaValueLength < FIELD_OFFSET(AFD_CREATE_PACKET, TransportName) ||
            EaInfo->EaValueLength >
                IrpSp->Parameters.Create.EaLength -
                FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) - EaInfo->EaNameLength - 1 ) {
            Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            IoCompleteRequest( Irp, IO_NO_INCREMENT );
            return STATUS_INVALID_PARAMETER;
        }

        ConnectInfo = (PAFD_CREATE_PACKET)(EaInfo->EaName + EaInfo->EaNameLength + 1);
        EaInfoValue = (PWCHAR)(((PCHAR)ConnectInfo) + sizeof(AFD_CREATE_PACKET));

        //EaLength = sizeof(FILE_FULL_EA_INFORMATION) + EaInfo->EaNameLength + EaInfo->EaValueLength;

        AFD_DbgPrint(MID_TRACE,("EaInfo: %p, EaInfoValue: %p\n",
                                EaInfo, EaInfoValue));
    }

    AFD_DbgPrint(MID_TRACE,("About to allocate the new FCB\n"));

    FCB = ExAllocatePoolWithTag(NonPagedPool, sizeof(AFD_FCB), TAG_AFD_FCB);
    if( FCB == NULL ) {
        Irp->IoStatus.Status = STATUS_NO_MEMORY;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_NO_MEMORY;
    }

    AFD_DbgPrint(MID_TRACE,("Initializing the new FCB @ %p (FileObject %p Flags %x)\n",
                            FCB, FileObject, ConnectInfo ? ConnectInfo->EndpointFlags : 0));

    RtlZeroMemory( FCB, sizeof( *FCB ) );

    FCB->Flags = ConnectInfo ? ConnectInfo->EndpointFlags : 0;
    FCB->GroupID = ConnectInfo ? ConnectInfo->GroupID : 0;
    FCB->GroupType = 0; /* FIXME */
    FCB->SharedData.State = SOCKET_STATE_CREATED;
    FCB->FileObject = FileObject;
    FCB->DeviceExt = DeviceExt;
    FCB->AddressFile.Handle = INVALID_HANDLE_VALUE;
    FCB->Connection.Handle = INVALID_HANDLE_VALUE;
    FCB->Recv.Size = AfdReceiveWindowSize;
    FCB->ReportedReceiveWindowSize = AfdReportedReceiveWindowSize;
    FCB->Send.Size = AfdSendWindowSize;

    if (FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS)
    {
        FCB->ReceiveWorkItem = IoAllocateWorkItem(DeviceObject);
        if (!FCB->ReceiveWorkItem)
        {
            ExFreePoolWithTag(FCB, TAG_AFD_FCB);
            Irp->IoStatus.Status = STATUS_NO_MEMORY;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_NO_MEMORY;
        }
    }

    KeInitializeMutex( &FCB->Mutex, 0 );
    ExInitializeRundownProtection( &FCB->DisconnectRundown );

    for( i = 0; i < MAX_FUNCTIONS; i++ ) {
        InitializeListHead( &FCB->PendingIrpList[i] );
    }

    InitializeListHead( &FCB->DatagramList );
    InitializeListHead( &FCB->PendingConnections );
    InitializeListHead( &FCB->AddressListChangeEntry );

    AFD_DbgPrint(MID_TRACE,("%p: Checking command channel\n", FCB));

    if( ConnectInfo ) {
        PAFD_CREATE_PACKET_NT6 ConnectInfoNt6 = (PAFD_CREATE_PACKET_NT6)ConnectInfo;
        PWCHAR TransportName = ConnectInfo->TransportName;
        ULONG SizeOfTransportName = ConnectInfo->SizeOfTransportName;

        if (EaInfo->EaValueLength >= FIELD_OFFSET(AFD_CREATE_PACKET_NT6, TransportName) + sizeof(WCHAR) &&
            ConnectInfoNt6->SizeOfTransportName ==
            EaInfo->EaValueLength - FIELD_OFFSET(AFD_CREATE_PACKET_NT6, TransportName) - sizeof(WCHAR))
        {
            TransportName = ConnectInfoNt6->TransportName;
            SizeOfTransportName = ConnectInfoNt6->SizeOfTransportName;
        }
        else if (SizeOfTransportName >
                 EaInfo->EaValueLength - FIELD_OFFSET(AFD_CREATE_PACKET, TransportName))
        {
            if (FCB->ReceiveWorkItem)
                IoFreeWorkItem(FCB->ReceiveWorkItem);
            ExFreePoolWithTag(FCB, TAG_AFD_FCB);
            Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            IoCompleteRequest( Irp, IO_NO_INCREMENT );
            return STATUS_INVALID_PARAMETER;
        }

        FCB->TdiDeviceName.Length = SizeOfTransportName;
        FCB->TdiDeviceName.MaximumLength = FCB->TdiDeviceName.Length;
        FCB->TdiDeviceName.Buffer = ExAllocatePoolWithTag(NonPagedPool,
                                                          FCB->TdiDeviceName.Length,
                                                          TAG_AFD_TRANSPORT_ADDRESS);

        if( !FCB->TdiDeviceName.Buffer ) {
            if (FCB->ReceiveWorkItem)
                IoFreeWorkItem(FCB->ReceiveWorkItem);
            ExFreePoolWithTag(FCB, TAG_AFD_FCB);
            AFD_DbgPrint(MID_TRACE,("Could not copy target string\n"));
            Irp->IoStatus.Status = STATUS_NO_MEMORY;
            IoCompleteRequest( Irp, IO_NETWORK_INCREMENT );
            return STATUS_NO_MEMORY;
        }

        RtlCopyMemory( FCB->TdiDeviceName.Buffer,
                       TransportName,
                       FCB->TdiDeviceName.Length );

        AFD_DbgPrint(MID_TRACE,("Success: %s %wZ\n",
                                EaInfo->EaName, &FCB->TdiDeviceName));
    } else {
        AFD_DbgPrint(MID_TRACE,("Success: Control connection\n"));
    }

    FileObject->FsContext = FCB;

    /* It seems that UDP sockets are writable from inception */
    if( FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS ) {
        AFD_DbgPrint(MID_TRACE,("Packet oriented socket\n"));

        /* A datagram socket is always sendable */
        FCB->PollState |= AFD_EVENT_SEND;
        FCB->PollStatus[FD_WRITE_BIT] = STATUS_SUCCESS;
        PollReeval( FCB->DeviceExt, FCB->FileObject );
    }

    if( !NT_SUCCESS(Status) ) {
        if (FCB->TdiDeviceName.Buffer)
        {
            ExFreePoolWithTag(FCB->TdiDeviceName.Buffer, TAG_AFD_TRANSPORT_ADDRESS);
        }
        if (FCB->ReceiveWorkItem)
            IoFreeWorkItem(FCB->ReceiveWorkItem);
        ExFreePoolWithTag(FCB, TAG_AFD_FCB);
        FileObject->FsContext = NULL;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest( Irp, IO_NETWORK_INCREMENT );

    return Status;
}

/* The disconnect registration's lifetime. See AFD_DISCONNECT_REG in afd.h
   for who owns and who releases each reference. */
PAFD_DISCONNECT_REG AfdCreateDisconnectReg( PFILE_OBJECT AddressFile )
{
    PAFD_DISCONNECT_REG Reg;

    Reg = ExAllocatePoolWithTag(NonPagedPool,
                                sizeof(AFD_DISCONNECT_REG),
                                TAG_AFD_DISCONNECT_REG);
    if (!Reg)
        return NULL;

    /* The registration keeps the address file alive itself, so that the last
       release can still clear the handler on it. */
    ObReferenceObject(AddressFile);
    Reg->AddressFile = AddressFile;
    Reg->RefCount = 1;
    return Reg;
}

VOID AfdReferenceDisconnectReg( PAFD_DISCONNECT_REG Reg )
{
    if (!Reg)
        return;

    InterlockedIncrement(&Reg->RefCount);
}

VOID AfdReleaseDisconnectReg( PAFD_DISCONNECT_REG Reg )
{
    if (!Reg)
        return;

    if (InterlockedDecrement(&Reg->RefCount) != 0)
        return;

    /* Last one out. This is the guard that used to run in AfdRundownTdi when
       the binding endpoint was torn down: stop asking for disconnect events
       before anything they would be reported against can go away. It is the
       same call, made at the point where nothing is left that the transport
       could still be asked to report about. */
    TdiSetEventHandler(Reg->AddressFile,
                       TDI_EVENT_DISCONNECT,
                       NULL,
                       NULL);

    ObDereferenceObject(Reg->AddressFile);
    ExFreePoolWithTag(Reg, TAG_AFD_DISCONNECT_REG);
}

static VOID
AfdRundownTdi(PAFD_FCB FCB, PFILE_OBJECT FileObject)
{
    UINT i;
    PAFD_IN_FLIGHT_REQUEST InFlightRequest[IN_FLIGHT_REQUESTS];
    BOOLEAN WaitForCompletion = FALSE;
    KEVENT TdiRundownEvent;
    PAFD_TDI_OBJECT_QELT Qelt;
    PAFD_STORED_DATAGRAM Datagram;
    PLIST_ENTRY QeltEntry;

    if( !SocketAcquireStateLock( FCB ) ) return;

    if (FCB->SharedData.State == SOCKET_STATE_CLOSED)
    {
        SocketStateUnlock(FCB);
        return;
    }

    FCB->SharedData.State = SOCKET_STATE_CLOSED;

    InFlightRequest[0] = &FCB->ListenIrp;
    InFlightRequest[1] = &FCB->ReceiveIrp;
    InFlightRequest[2] = &FCB->SendIrp;
    InFlightRequest[3] = &FCB->ConnectIrp;
    InFlightRequest[4] = &FCB->DisconnectIrp;

    KeInitializeEvent(&TdiRundownEvent, NotificationEvent, FALSE);
    FCB->TdiRundownEvent = &TdiRundownEvent;

    /* Cancel our pending requests */
    for( i = 0; i < IN_FLIGHT_REQUESTS; i++ ) {
        if( InFlightRequest[i]->InFlightRequest ) {
            AFD_DbgPrint(MID_TRACE,("Cancelling in flight irp %u (%p)\n",
                                    i, InFlightRequest[i]->InFlightRequest));
            WaitForCompletion = TRUE;
            IoCancelIrp(InFlightRequest[i]->InFlightRequest);
        }
    }

    /* An endpoint that outlived its handle has no file object and no
       selects left: they were all finished when the handle went. */
    if( FileObject )
        KillSelectsForFCB( FCB->DeviceExt, FileObject, FALSE );

    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECT]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECTEX]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_RECV]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_PREACCEPT]));
    ASSERT(IsListEmpty(&FCB->PendingIrpList[FUNCTION_DISCONNECT]));

    while (!IsListEmpty(&FCB->PendingConnections))
    {
        QeltEntry = RemoveHeadList(&FCB->PendingConnections);
        Qelt = CONTAINING_RECORD(QeltEntry, AFD_TDI_OBJECT_QELT, ListEntry);

        /* We have to close all pending connections or the listen won't get closed */
        TdiDisassociateAddressFile(Qelt->Object.Object);
        AfdReleaseDisconnectReg(Qelt->Object.DisconnectReg);
        Qelt->Object.DisconnectReg = NULL;
        AfdFreeConnectionCookie(&Qelt->Object);
        ObDereferenceObject(Qelt->Object.Object);
        ZwClose(Qelt->Object.Handle);

        AfdFreeQueuedConnection(Qelt);
    }

    SocketStateUnlock( FCB );

    if (WaitForCompletion) KeWaitForSingleObject(&TdiRundownEvent, Executive, KernelMode, FALSE, NULL);

    (void)SocketAcquireStateLock(FCB);
    for (i = 0; i < IN_FLIGHT_REQUESTS; i++) ASSERT(InFlightRequest[i]->InFlightRequest == NULL);
    while (!IsListEmpty(&FCB->DatagramList))
    {
        QeltEntry = RemoveHeadList(&FCB->DatagramList);
        Datagram = CONTAINING_RECORD(QeltEntry, AFD_STORED_DATAGRAM, ListEntry);
        ExFreePoolWithTag(Datagram->Address, TAG_AFD_TRANSPORT_ADDRESS);
        ExFreePoolWithTag(Datagram, TAG_AFD_STORED_DATAGRAM);
    }
    FCB->TdiRundownEvent = NULL;
    SocketStateUnlock(FCB);

    if( FCB->Connection.Object )
    {
        TdiDisassociateAddressFile(FCB->Connection.Object);
        AfdReleaseDisconnectReg(FCB->Connection.DisconnectReg);
        FCB->Connection.DisconnectReg = NULL;
        AfdFreeConnectionCookie(&FCB->Connection);
        ObDereferenceObject(FCB->Connection.Object);
        FCB->Connection.Object = NULL;
    }

    if( FCB->AddressFile.Object )
    {
        /* The guard that used to clear the handler here has MOVED to the
           last release of the registration, in AfdReleaseDisconnectReg. It
           has not been weakened: clearing it here stopped the transport
           reporting to THIS endpoint, but it also stopped it reporting to
           every connection taken from this address file, which is how an
           accepted socket lost its only registration the moment the
           listening handle closed.

           A disconnect already on its way still cannot reach freed memory.
           The handler is cleared only when nothing holds the registration,
           so while any endpoint it covers is alive the handler stays made
           and the indication is delivered against an endpoint that exists;
           the endpoint it names is found through the cookie list, which is
           compared and never followed, and is held across the report by its
           own rundown protection. */
        AfdReleaseDisconnectReg(FCB->AddressFile.DisconnectReg);
        FCB->AddressFile.DisconnectReg = NULL;

        ObDereferenceObject(FCB->AddressFile.Object);
        FCB->AddressFile.Object = NULL;
    }

    if( FCB->AddressFile.Handle != INVALID_HANDLE_VALUE )
    {
        if (ZwClose(FCB->AddressFile.Handle) == STATUS_INVALID_HANDLE)
        {
            DbgPrint("INVALID ADDRESS FILE HANDLE VALUE: %p %p\n", FCB->AddressFile.Handle, FCB->AddressFile.Object);
        }
        FCB->AddressFile.Handle = INVALID_HANDLE_VALUE;
    }

    if( FCB->Connection.Handle != INVALID_HANDLE_VALUE )
    {
        if (ZwClose(FCB->Connection.Handle) == STATUS_INVALID_HANDLE)
        {
            DbgPrint("INVALID CONNECTION HANDLE VALUE: %p %p\n", FCB->Connection.Handle, FCB->Connection.Object);
        }
        FCB->Connection.Handle = INVALID_HANDLE_VALUE;
    }
}

static NTSTATUS NTAPI
AfdCleanupSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                 PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PLIST_ENTRY CurrentEntry, NextEntry;
    UINT Function;
    PIRP CurrentIrp;
    BOOLEAN ConnectedStream;

    UNREFERENCED_PARAMETER(DeviceObject);

    if( !SocketAcquireStateLock( FCB ) ) return LostSocket(Irp);

    FCB->CleanedUp = TRUE;

    ConnectedStream = !(FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS) &&
                      FCB->SharedData.State == SOCKET_STATE_CONNECTED;
    if (ConnectedStream)
    {
        while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_RECV]))
        {
            CurrentEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_RECV]);
            CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
            CleanupPendingIrp(CurrentIrp, IoGetCurrentIrpStackLocation(CurrentIrp), NULL);
            CurrentIrp->IoStatus.Status = STATUS_CONNECTION_ABORTED;
            CurrentIrp->IoStatus.Information = 0;
            if (CurrentIrp->MdlAddress)
                UnlockRequest(CurrentIrp, IoGetCurrentIrpStackLocation(CurrentIrp));
            (void)IoSetCancelRoutine(CurrentIrp, NULL);
            IoCompleteRequest(CurrentIrp, IO_NETWORK_INCREMENT);
        }
    }

    for (Function = 0; Function < MAX_FUNCTIONS; Function++)
    {
        CurrentEntry = FCB->PendingIrpList[Function].Flink;
        while (CurrentEntry != &FCB->PendingIrpList[Function])
        {
           NextEntry = CurrentEntry->Flink;
           CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);

           /* The cancel routine will remove the IRP from the list */
           IoCancelIrp(CurrentIrp);

           CurrentEntry = NextEntry;
        }
    }

    KillSelectsForFCB( FCB->DeviceExt, FileObject, FALSE );

    SocketStateUnlock( FCB );

    if (!ConnectedStream)
        AfdRundownTdi(FCB, FileObject);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    return STATUS_SUCCESS;
}

static VOID
AfdDestroyEndpoint(PAFD_FCB FCB, PFILE_OBJECT FileObject);

static NTSTATUS DoDisconnect(PAFD_FCB FCB);

static IO_WORKITEM_ROUTINE AfdOrphanTeardown;
static VOID
NTAPI
AfdOrphanTeardown(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    PAFD_FCB FCB = Context;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(DeviceObject);

    /* A timer that has already expired has its routine queued, and
       cancelling it then does nothing: it would run on freed memory.
       Waiting for the queues to drain is what makes the endpoint safe to
       free, and it costs nothing in the ordinary case where the timer was
       still pending and the cancel took. */
    if (!KeCancelTimer(&FCB->OrphanTimer))
        KeFlushQueuedDpcs();

    KeAcquireSpinLock(&AfdOrphanLock, &OldIrql);
    RemoveEntryList(&FCB->OrphanEntry);
    AfdOrphanCount--;
    KeReleaseSpinLock(&AfdOrphanLock, OldIrql);

    if (FCB->OrphanExpired)
    {
        /* It has waited longer than this driver holds an endpoint for.
           Turn it abortive: the peer is reset and what is still queued is
           dropped, which is where the transport's own retransmission
           limit would have left it in any case. */
        InterlockedIncrement((PLONG)&AfdOrphanLifetimeCapHits);

        if (SocketAcquireStateLock(FCB))
        {
            FCB->DisconnectFlags = TDI_DISCONNECT_ABORT;
            if (FCB->DisconnectPending && !FCB->DisconnectIrp.InFlightRequest)
                (void)DoDisconnect(FCB);
            SocketStateUnlock(FCB);
        }
    }

    IoFreeWorkItem(FCB->OrphanWorkItem);
    FCB->OrphanWorkItem = NULL;

    AfdDestroyEndpoint(FCB, NULL);
}

/* The disconnect finishing and the endpoint running out of time can happen
   at once, and only one of them may tear the endpoint down. Whoever claims
   it owns the endpoint from that moment: the other must touch nothing
   afterwards, because the owner is about to free it. */
static BOOLEAN
AfdClaimOrphanTeardown(PAFD_FCB FCB)
{
    return FCB->Orphaned &&
           InterlockedCompareExchange(&FCB->OrphanTeardownQueued, 1, 0) == 0;
}

static KDEFERRED_ROUTINE AfdOrphanExpired;
static VOID
NTAPI
AfdOrphanExpired(PKDPC Dpc, PVOID Context, PVOID Argument1, PVOID Argument2)
{
    PAFD_FCB FCB = Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);

    /* Nothing here may take the endpoint lock, so the work it needs is
       done where it can be: this only says what happened and claims the
       teardown. The endpoint cannot be freed underneath this routine,
       because whoever tears it down waits for the timer queues to drain
       before doing so. */
    FCB->OrphanExpired = TRUE;
    if (AfdClaimOrphanTeardown(FCB))
        IoQueueWorkItem(FCB->OrphanWorkItem, AfdOrphanTeardown, DelayedWorkQueue, FCB);
}

BOOLEAN
AfdOrphanEndpoint(PAFD_FCB FCB, PFILE_OBJECT FileObject)
{
    LARGE_INTEGER Expiry;
    KIRQL OldIrql;

    if (FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS)
        return FALSE;

    if (!SocketAcquireStateLock(FCB))
        return FALSE;

    /* Only an unfinished graceful disconnect is worth waiting for. An
       abortive one has nothing left to deliver, and one that has already
       finished has nothing left to wait for. */
    if (!FCB->DisconnectPending ||
        (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT) ||
        !FCB->Connection.Object)
    {
        SocketStateUnlock(FCB);
        return FALSE;
    }

    FCB->OrphanWorkItem = IoAllocateWorkItem(FCB->DeviceExt->DeviceObject);
    if (!FCB->OrphanWorkItem)
    {
        SocketStateUnlock(FCB);
        return FALSE;
    }

    KeAcquireSpinLock(&AfdOrphanLock, &OldIrql);
    if (AfdOrphanCount >= AfdMaxOrphanedEndpoints)
    {
        /* At the bound, so this one does not get to wait. It ends the
           way an endpoint that runs out of time does, abortively: the
           peer is told the connection is gone rather than being left to
           read a stream that stops short of what was sent and looks like
           an orderly end. */
        AfdOrphanCountCapHits++;
        KeReleaseSpinLock(&AfdOrphanLock, OldIrql);
        FCB->DisconnectFlags = TDI_DISCONNECT_ABORT;
        if (FCB->DisconnectPending && !FCB->DisconnectIrp.InFlightRequest)
            (void)DoDisconnect(FCB);
        IoFreeWorkItem(FCB->OrphanWorkItem);
        FCB->OrphanWorkItem = NULL;
        SocketStateUnlock(FCB);
        return FALSE;
    }
    InsertTailList(&AfdOrphanList, &FCB->OrphanEntry);
    AfdOrphanCount++;
    KeReleaseSpinLock(&AfdOrphanLock, OldIrql);

    FCB->Orphaned = TRUE;
    FCB->FileObject = NULL;
    FileObject->FsContext = NULL;

    /* The receive side is not freed here, however dead its weight looks.
       A connected endpoint normally still has a receive posted, and that
       request owns the window until it completes: freeing it now would
       hand the transport a buffer to write into that no longer exists,
       for as long as the endpoint waits. It is freed where the receive
       has been cancelled and waited for, with everything else.

       What the endpoint does stop doing is posting another one, so the
       window is not held open on behalf of a reader that cannot come
       back. */

    KeInitializeTimer(&FCB->OrphanTimer);
    KeInitializeDpc(&FCB->OrphanDpc, AfdOrphanExpired, FCB);
    Expiry.QuadPart = -((LONGLONG)AfdOrphanLifetimeSeconds * 10000000LL);
    KeSetTimer(&FCB->OrphanTimer, Expiry, &FCB->OrphanDpc);

    SocketStateUnlock(FCB);

    return TRUE;
}

VOID
AfdReadOrphanParameters(VOID)
{
    RTL_QUERY_REGISTRY_TABLE Table[3];

    RtlZeroMemory(Table, sizeof(Table));

    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    Table[0].Name = L"MaxOrphanedEndpoints";
    Table[0].EntryContext = &AfdMaxOrphanedEndpoints;
    Table[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    Table[0].DefaultData = &AfdMaxOrphanedEndpoints;
    Table[0].DefaultLength = sizeof(ULONG);

    Table[1].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    Table[1].Name = L"OrphanLifetimeSeconds";
    Table[1].EntryContext = &AfdOrphanLifetimeSeconds;
    Table[1].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    Table[1].DefaultData = &AfdOrphanLifetimeSeconds;
    Table[1].DefaultLength = sizeof(ULONG);

    (void)RtlQueryRegistryValues(RTL_REGISTRY_SERVICES | RTL_REGISTRY_OPTIONAL,
                                 L"Afd\\Parameters", Table, NULL, NULL);

    /* Zero endpoints is a legitimate thing to ask for: every endpoint is
       then aborted when its handle goes, rather than being given time to
       finish. It is not what happened before endpoints outlived their
       handles at all, which was that the close never returned. Zero
       seconds is not legitimate, because it would abort every endpoint
       the instant its handle went while still calling it a wait. */
    if (AfdOrphanLifetimeSeconds == 0)
        AfdOrphanLifetimeSeconds = AFD_ORPHAN_LIFETIME_SECONDS;
}

/* Endpoints still waiting at driver unload are not torn down here. The
   driver does not unload in practice, and an endpoint that outlives it
   would need the transport to still be there to tear down against. */
VOID
AfdInitializeOrphans(VOID)
{
    InitializeListHead(&AfdOrphanList);
    KeInitializeSpinLock(&AfdOrphanLock);
    AfdOrphanCount = 0;
}

static VOID
AfdDestroyEndpoint(PAFD_FCB FCB, PFILE_OBJECT FileObject)
{
    /* Stops the transport reaching this socket: the registration goes with the
       address file here. */
    AfdRundownTdi(FCB, FileObject);

    /* Take the cookie out of the list before anything is freed, so an
       indication arriving from here on fails its lookup and goes no further,
       and then wait for any indication already past that lookup to finish
       before this block goes. The cookie itself is unlinked and freed in one
       step, by the same helper every other drop site uses: it is read only
       under the list lock, so being out of the list is already enough. The
       rundown wait below is for the socket, which an indication does go on
       using after it lets that lock go. */
    AfdFreeConnectionCookie(&FCB->Connection);

    ExWaitForRundownProtectionRelease(&FCB->DisconnectRundown);

    if( FCB->EventSelect )
        ObDereferenceObject( FCB->EventSelect );

    if (FCB->Context)
        ExFreePoolWithTag(FCB->Context, TAG_AFD_SOCKET_CONTEXT);

    if (FCB->Recv.Window)
        ExFreePoolWithTag(FCB->Recv.Window, TAG_AFD_DATA_BUFFER);

    if (FCB->Send.Window)
        ExFreePoolWithTag(FCB->Send.Window, TAG_AFD_DATA_BUFFER);

    if (FCB->AddressFrom)
        ExFreePoolWithTag(FCB->AddressFrom, TAG_AFD_TDI_CONNECTION_INFORMATION);

    if (FCB->RecvControl)
        ExFreePoolWithTag(FCB->RecvControl, TAG_AFD_DATA_BUFFER);

    if (FCB->SendDatagramBuffer)
        ExFreePoolWithTag(FCB->SendDatagramBuffer, TAG_AFD_DATA_BUFFER);

    if (FCB->ConnectCallInfo)
        ExFreePoolWithTag(FCB->ConnectCallInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);

    if (FCB->ConnectReturnInfo)
        ExFreePoolWithTag(FCB->ConnectReturnInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);

    if (FCB->ConnectData)
        ExFreePoolWithTag(FCB->ConnectData, TAG_AFD_CONNECT_DATA);

    if (FCB->DisconnectData)
        ExFreePoolWithTag(FCB->DisconnectData, TAG_AFD_DISCONNECT_DATA);

    if (FCB->ConnectOptions)
        ExFreePoolWithTag(FCB->ConnectOptions, TAG_AFD_CONNECT_OPTIONS);

    if (FCB->DisconnectOptions)
        ExFreePoolWithTag(FCB->DisconnectOptions, TAG_AFD_DISCONNECT_OPTIONS);

    if (FCB->LocalAddress)
        ExFreePoolWithTag(FCB->LocalAddress, TAG_AFD_TRANSPORT_ADDRESS);

    if (FCB->RemoteAddress)
        ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);

    if (FCB->OnConnectSendBuffer)
        ExFreePoolWithTag(FCB->OnConnectSendBuffer, TAG_AFD_SUPER_CONNECT_BUFFER);

    if (FCB->TdiDeviceName.Buffer)
    {
        ExFreePoolWithTag(FCB->TdiDeviceName.Buffer, TAG_AFD_TRANSPORT_ADDRESS);
    }

    if (FCB->ReceiveWorkItem)
        IoFreeWorkItem(FCB->ReceiveWorkItem);

    ExFreePoolWithTag(FCB, TAG_AFD_FCB);
}

NTSTATUS
NTAPI
AfdCloseSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
               PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;

    AFD_DbgPrint(MID_TRACE,("AfdClose(DeviceObject %p Irp %p)\n",
                            DeviceObject, Irp));

    if (FCB)
    {
        ExAcquireFastMutex(&AfdAddressListChangeLock);
        if (!IsListEmpty(&FCB->AddressListChangeEntry))
            RemoveEntryList(&FCB->AddressListChangeEntry);
        ExReleaseFastMutex(&AfdAddressListChangeLock);
    }

    if( !FCB ) return STATUS_FILE_CLOSED;

    /* An endpoint still finishing a graceful disconnect outlives the
       handle, so that what the caller already handed over still reaches
       the peer. It tears itself down when the disconnect finishes, or
       when one of the bounds in afd.h stops it waiting. */
    if (!AfdOrphanEndpoint(FCB, FileObject))
        AfdDestroyEndpoint(FCB, FileObject);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    AFD_DbgPrint(MID_TRACE, ("Returning success.\n"));

    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE DisconnectComplete;
static
NTSTATUS
NTAPI
DisconnectComplete(PDEVICE_OBJECT DeviceObject,
                   PIRP Irp,
                   PVOID Context)
{
    PAFD_FCB FCB = Context;
    PIRP CurrentIrp;
    PLIST_ENTRY CurrentEntry;
    PIO_WORKITEM WorkItem;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB))
        return STATUS_FILE_CLOSED;

    ASSERT(FCB->DisconnectIrp.InFlightRequest == Irp);
    FCB->DisconnectIrp.InFlightRequest = NULL;

    ASSERT(FCB->DisconnectPending);
    ASSERT((IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest) ||
           (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT));

    if (NT_SUCCESS(Irp->IoStatus.Status) && (FCB->DisconnectFlags & TDI_DISCONNECT_RELEASE))
    {
        FCB->FilledDisconnectData = MIN(FCB->DisconnectDataSize, FCB->ConnectReturnInfo->UserDataLength);
        if (FCB->FilledDisconnectData)
        {
            RtlCopyMemory(FCB->DisconnectData,
                          FCB->ConnectReturnInfo->UserData,
                          FCB->FilledDisconnectData);
        }

        FCB->FilledDisconnectOptions = MIN(FCB->DisconnectOptionsSize, FCB->ConnectReturnInfo->OptionsLength);
        if (FCB->FilledDisconnectOptions)
        {
            RtlCopyMemory(FCB->DisconnectOptions,
                          FCB->ConnectReturnInfo->Options,
                          FCB->FilledDisconnectOptions);
        }
    }

    FCB->DisconnectPending = FALSE;

    while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_DISCONNECT]))
    {
        CurrentEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_DISCONNECT]);
        CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
        CurrentIrp->IoStatus.Status = Irp->IoStatus.Status;
        CurrentIrp->IoStatus.Information = 0;
        UnlockRequest(CurrentIrp, IoGetCurrentIrpStackLocation(CurrentIrp));
        (void)IoSetCancelRoutine(CurrentIrp, NULL);
        IoCompleteRequest(CurrentIrp, IO_NETWORK_INCREMENT );
    }

    if (!(FCB->DisconnectFlags & TDI_DISCONNECT_RELEASE))
    {
        /* Signal complete connection closure immediately */
        FCB->PollState |= AFD_EVENT_ABORT;
        FCB->PollStatus[FD_CLOSE_BIT] = Irp->IoStatus.Status;
        FCB->LastReceiveStatus = STATUS_FILE_CLOSED;
        PollReeval(FCB->DeviceExt, FCB->FileObject);
    }

    if (FCB->TdiRundownEvent) AfdSignalTdiRundown(FCB);

    /* Claim the teardown while the lock is still held. The endpoint is
       marked an orphan under the same lock, so one that finished its
       disconnect before being orphaned is simply never orphaned; and
       claiming here rather than after the unlock is what keeps a
       completion that loses the claim from touching an endpoint the
       winner has already freed. */
    WorkItem = AfdClaimOrphanTeardown(FCB) ? FCB->OrphanWorkItem : NULL;

    SocketStateUnlock(FCB);

    /* Past this point the endpoint may only be touched by the claimant. */
    if (WorkItem != NULL)
        IoQueueWorkItem(WorkItem, AfdOrphanTeardown, DelayedWorkQueue, FCB);

    return Irp->IoStatus.Status;
}

static
NTSTATUS
DoDisconnect(PAFD_FCB FCB)
{
    NTSTATUS Status;

    ASSERT(FCB->DisconnectPending);
    ASSERT((IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest) ||
           (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT));

    if (FCB->DisconnectIrp.InFlightRequest)
    {
        return STATUS_PENDING;
    }

    FCB->ConnectCallInfo->UserData = FCB->DisconnectData;
    FCB->ConnectCallInfo->UserDataLength = FCB->DisconnectDataSize;
    FCB->ConnectCallInfo->Options = FCB->DisconnectOptions;
    FCB->ConnectCallInfo->OptionsLength = FCB->DisconnectOptionsSize;

    Status = TdiDisconnect(&FCB->DisconnectIrp.InFlightRequest,
                           FCB->Connection.Object,
                           &FCB->DisconnectTimeout,
                           FCB->DisconnectFlags,
                           DisconnectComplete,
                           FCB,
                           FCB->ConnectCallInfo,
                           FCB->ConnectReturnInfo);
    if (Status != STATUS_PENDING)
    {
        FCB->DisconnectPending = FALSE;
    }

    return Status;
}

VOID
RetryDisconnectCompletion(PAFD_FCB FCB)
{
    ASSERT(FCB->RemoteAddress);

    if (FCB->SharedData.State == SOCKET_STATE_CLOSED) return;

    if (IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest && FCB->DisconnectPending)
    {
        /* Sends are done; fire off a TDI_DISCONNECT request */
        DoDisconnect(FCB);
    }
}

static NTSTATUS NTAPI
AfdDisconnect(PDEVICE_OBJECT DeviceObject, PIRP Irp,
              PIO_STACK_LOCATION IrpSp) {
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PAFD_DISCONNECT_INFO DisReq;
    NTSTATUS Status = STATUS_SUCCESS;
    USHORT Flags;
    PLIST_ENTRY CurrentEntry;
    PIRP CurrentIrp;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!(DisReq = LockRequest(Irp, IrpSp, FALSE, NULL)))
        return UnlockAndMaybeComplete( FCB, STATUS_NO_MEMORY,
                                       Irp, 0 );

    if (IrpSp->Parameters.DeviceIoControl.InputBufferLength <
        sizeof(DisReq->DisconnectType))
        return UnlockAndMaybeComplete( FCB, STATUS_INVALID_PARAMETER,
                                       Irp, 0 );

    /* Send direction only */
    if ((DisReq->DisconnectType & AFD_DISCONNECT_SEND) &&
        !(DisReq->DisconnectType & AFD_DISCONNECT_RECV))
    {
        /* Perform a controlled disconnect */
        Flags = TDI_DISCONNECT_RELEASE;
    }
    /* Receive direction or both */
    else
    {
        BOOLEAN UnreadData = (FCB->Recv.Content > FCB->Recv.BytesUsed);
        /* Both directions, gracefully, with nothing unread. The application has
           stopped reading, but the TRANSPORT is still open: it is told
           TDI_DISCONNECT_RELEASE below and may still deliver. Measured on 26100
           (j125 rep B): a receive already waiting is NOT completed by the
           shutdown and still takes data the peer sends afterwards. The other
           cases here end the stream for real - they abort, or they return
           without telling the transport anything - so they keep saying so. */
        BOOLEAN AppShutdownOnly = !(DisReq->DisconnectType & AFD_DISCONNECT_ABORT) &&
                                  !UnreadData &&
                                  (DisReq->DisconnectType & AFD_DISCONNECT_SEND) != 0;

        /* Mark that we can't issue another receive request. TdiReceiveClosed
           means the TRANSPORT will deliver no more; it is not the place to
           record that the application shut its own receive side down, which is
           what ReceiveShutdown says. Setting it for an application shutdown is
           what stopped RefillSocketBuffer (read.c) posting receives at all, so
           nothing the peer sent afterwards could ever reach a waiting caller. */
        if (!AppShutdownOnly)
            FCB->TdiReceiveClosed = TRUE;
        FCB->ReceiveShutdown = TRUE;

        /* Mark an abort before cancelling rather than after telling the transport.
           The cancellation below completes into ReceiveActivity, and what that
           owes the receives already waiting depends on this mark; stored further
           down with the transport's flags, it is read unset by a completion that
           runs at once, and the waiting receives are passed over. Measured: with
           the mark stored late, a receive arriving afterwards is answered
           correctly and the ones already waiting still hang.

           Not for a shutdown of the receive direction alone over an empty
           receive buffer: that one returns below without telling the transport
           anything, and keeps the behaviour it has. Over unread data it does
           abort, so it is marked like any other abort. */
        if (((DisReq->DisconnectType & AFD_DISCONNECT_ABORT) || UnreadData) &&
            !((DisReq->DisconnectType & AFD_DISCONNECT_RECV) &&
              !(DisReq->DisconnectType & AFD_DISCONNECT_SEND) &&
              !UnreadData))
        {
            FCB->DisconnectFlags |= TDI_DISCONNECT_ABORT;
        }

        /* Try to cancel a pending TDI receive IRP if there was one in progress.
           NOT for an application-side shutdown while the transport is still
           open. Cancelling completes that receive as a no-data failure, which
           HandleReceiveComplete answers by setting TdiReceiveClosed (read.c) -
           putting back, microseconds later, the very flag this function just
           declined to set, and leaving nothing posted to catch what the peer
           sends afterwards. Measured: with this cancel left unguarded, leg
           sdboth1 came out byte-identical to the red and the fix above did
           nothing at all. If the application merely stopped reading and the
           transport can still deliver, the receive belongs in flight. */
        if (FCB->ReceiveIrp.InFlightRequest && !AppShutdownOnly)
            IoCancelIrp(FCB->ReceiveIrp.InFlightRequest);

        /* Discard any pending data. NOT for an application-side shutdown, on
           two counts. There is nothing to discard: UnreadData being false means
           Content is not greater than BytesUsed, and BytesUsed never exceeds
           Content, so the two are EQUAL and the buffer is fully consumed. And
           the receive left in flight above was posted to write at
           Window + Content as Content stood then - RefillSocketBuffer, read.c:112.
           Zeroing it here would have the transport write at the old offset while
           the completion accounts from zero, so a later read would take stale
           bytes from the start of the window instead of the data that arrived.
           The cancel used to hide this by ensuring that receive never completed
           with data. */
        if (!AppShutdownOnly)
        {
            FCB->Recv.Content = 0;
            FCB->Recv.BytesUsed = 0;
        }

        /* Set a successful receive status to indicate a shutdown on overread */
        FCB->LastReceiveStatus = STATUS_SUCCESS;

        /* Clear the receive event */
        FCB->PollState &= ~AFD_EVENT_RECEIVE;

        /* Receive direction only, over an empty receive buffer. There is
           nothing the transport needs to hear: the application has said it
           will not read, and nothing was lost by it saying so. */
        if ((DisReq->DisconnectType & AFD_DISCONNECT_RECV) &&
            !(DisReq->DisconnectType & AFD_DISCONNECT_SEND) &&
            !UnreadData)
        {
            return UnlockAndMaybeComplete( FCB, STATUS_SUCCESS, Irp, 0 );
        }
        /* Receive direction only, over data the application never read. That
           data is about to be dropped, and the peer believes it arrived, so
           the connection cannot be left to end in an orderly way that says
           otherwise. The transport is told to abort, which is what reaches
           the peer as a reset. */
        else if (!(DisReq->DisconnectType & AFD_DISCONNECT_ABORT) && !UnreadData)
        {
            Flags = TDI_DISCONNECT_RELEASE;
        }
        else
        {
            /* Perform an abortive disconnect */
            Flags = TDI_DISCONNECT_ABORT;
        }
    }

    if (!(FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS))
    {
        if (!FCB->ConnectCallInfo)
        {
            AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
            return UnlockAndMaybeComplete( FCB, STATUS_INVALID_PARAMETER,
                                           Irp, 0 );
        }

        if (FCB->DisconnectPending)
        {
            if (FCB->DisconnectIrp.InFlightRequest)
            {
                IoCancelIrp(FCB->DisconnectIrp.InFlightRequest);
                ASSERT(!FCB->DisconnectIrp.InFlightRequest);
            }
            else
            {
                while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_DISCONNECT]))
                {
                    CurrentEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_DISCONNECT]);
                    CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
                    CurrentIrp->IoStatus.Status = STATUS_CANCELLED;
                    CurrentIrp->IoStatus.Information = 0;
                    UnlockRequest(CurrentIrp, IoGetCurrentIrpStackLocation(CurrentIrp));
                    (void)IoSetCancelRoutine(CurrentIrp, NULL);
                    IoCompleteRequest(CurrentIrp, IO_NETWORK_INCREMENT );
                }
            }
        }

        FCB->DisconnectFlags = Flags;
        FCB->DisconnectTimeout = DisReq->Timeout;
        FCB->DisconnectPending = TRUE;
        FCB->SendClosed = TRUE;
        FCB->PollState &= ~AFD_EVENT_SEND;

        /* A graceful disconnect does not keep the caller waiting for the
           transport. The caller asked for the send direction to be closed,
           not to be told when the last byte reached the peer, and measured
           on Windows 11 26100 a close with no SO_LINGER set returns in under
           a tenth of a millisecond however much is still queued. Waiting
           here meant a socket holding data a stalled peer was not reading
           never finished closing at all.

           The request is therefore answered now and the disconnect is left
           pending: the sends still have to drain first, and
           RetryDisconnectCompletion starts it when they do. Nothing is
           queued for this request, so the completion path finds no request
           of ours to finish twice.

           Disconnect data coming back from the transport has nowhere to go
           once the request is answered. A graceful close carries none, and
           a caller that wants it has to ask before closing, as it must on
           Windows. */
        if (!(FCB->DisconnectFlags & TDI_DISCONNECT_ABORT))
        {
            if (IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest)
                DoDisconnect(FCB);

            return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
        }

        Status = QueueUserModeIrp(FCB, Irp, FUNCTION_DISCONNECT);
        if (Status == STATUS_PENDING)
        {
            if ((IsListEmpty(&FCB->PendingIrpList[FUNCTION_SEND]) && !FCB->SendIrp.InFlightRequest) ||
                (FCB->DisconnectFlags & TDI_DISCONNECT_ABORT))
            {
                /* Go ahead and execute the disconnect because we're ready for it */
                Status = DoDisconnect(FCB);
            }

            if (Status != STATUS_PENDING)
                RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
        }

        if (Status == STATUS_PENDING)
        {
            SocketStateUnlock(FCB);

            return Status;
        }
    }
    else
    {
        if (!(Flags & TDI_DISCONNECT_RELEASE))
        {
            if (!FCB->RemoteAddress)
            {
                AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
                return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
            }

            ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);

            FCB->RemoteAddress = NULL;
        }

        FCB->PollState &= ~AFD_EVENT_SEND;
        FCB->SendClosed = TRUE;
    }

    return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
}

NTSTATUS
AfdQueryFsDeviceInfo(PDEVICE_OBJECT DeviceObject, PFILE_FS_DEVICE_INFORMATION Buffer, PULONG Length)
{
    if (*Length >= sizeof(FILE_FS_DEVICE_INFORMATION))
    {
        Buffer->Characteristics = 0;
        Buffer->DeviceType = FILE_DEVICE_NAMED_PIPE;

        *Length -= sizeof(FILE_FS_DEVICE_INFORMATION);

        return STATUS_SUCCESS;
    }
    else
    {
        ASSERT(*Length >= sizeof(FILE_FS_DEVICE_INFORMATION));
        return STATUS_INFO_LENGTH_MISMATCH;
    }
}

static NTSTATUS NTAPI
AfdQueryVolumeInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp, PIO_STACK_LOCATION IrpSp)
{
    FS_INFORMATION_CLASS InfoClass;
    PVOID Buffer;
    ULONG Length;
    NTSTATUS Status = STATUS_INVALID_INFO_CLASS;

    Buffer = Irp->AssociatedIrp.SystemBuffer;
    Length = IrpSp->Parameters.QueryVolume.Length;
    InfoClass = IrpSp->Parameters.QueryVolume.FsInformationClass;

    switch (InfoClass)
    {
    case FileFsDeviceInformation:
        Status = AfdQueryFsDeviceInfo(DeviceObject, Buffer, &Length);
        break;
    default:
        break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = IrpSp->Parameters.QueryVolume.Length - Length;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return Status;
}

static NTSTATUS NTAPI
AfdAddressListChange(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                     PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    ULONG AfdFlags = 0;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (IrpSp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(ULONG))
        AfdFlags = *(PULONG)Irp->AssociatedIrp.SystemBuffer;

    ExAcquireFastMutex(&AfdAddressListChangeLock);

    if (!SocketAcquireStateLock(FCB))
    {
        ExReleaseFastMutex(&AfdAddressListChangeLock);
        return LostSocket(Irp);
    }

    if (IsListEmpty(&FCB->AddressListChangeEntry))
        InsertTailList(&AfdAddressListChangeSockets, &FCB->AddressListChangeEntry);

    FCB->PollState &= ~AFD_EVENT_ADDRESS_LIST_CHANGE;
    FCB->EventSelectDisabled &= ~AFD_EVENT_ADDRESS_LIST_CHANGE;

    if (AfdFlags & AFD_IMMEDIATE)
        Status = UnlockAndMaybeComplete(FCB, STATUS_CANT_WAIT, Irp, 0);
    else
        Status = LeaveIrpUntilLater(FCB, Irp, FUNCTION_ADDRESS_LIST_CHANGE);

    ExReleaseFastMutex(&AfdAddressListChangeLock);

    return Status;
}

static VOID
AfdNotifyAddressListChange(USHORT AddressType)
{
    PLIST_ENTRY Entry, NextEntry;
    PAFD_FCB FCB;
    PIRP Irp;

    ExAcquireFastMutex(&AfdAddressListChangeLock);

    for (Entry = AfdAddressListChangeSockets.Flink;
         Entry != &AfdAddressListChangeSockets;
         Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        FCB = CONTAINING_RECORD(Entry, AFD_FCB, AddressListChangeEntry);

        if (!SocketAcquireStateLock(FCB))
            continue;

        if (FCB->LocalAddress && FCB->LocalAddress->TAAddressCount &&
            FCB->LocalAddress->Address[0].AddressType != AddressType)
        {
            SocketStateUnlock(FCB);
            continue;
        }

        RemoveEntryList(Entry);
        InitializeListHead(Entry);

        while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_ADDRESS_LIST_CHANGE]))
        {
            Irp = CONTAINING_RECORD(RemoveHeadList(&FCB->PendingIrpList[FUNCTION_ADDRESS_LIST_CHANGE]),
                                    IRP, Tail.Overlay.ListEntry);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            Irp->IoStatus.Information = 0;
            (void)IoSetCancelRoutine(Irp, NULL);
            IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
        }

        FCB->PollState |= AFD_EVENT_ADDRESS_LIST_CHANGE;
        FCB->PollStatus[FD_ADDRESS_LIST_CHANGE_BIT] = STATUS_SUCCESS;
        PollReeval(FCB->DeviceExt, FCB->FileObject);

        SocketStateUnlock(FCB);
    }

    ExReleaseFastMutex(&AfdAddressListChangeLock);
}

static VOID NTAPI
AfdTdiAddressChange(PTA_ADDRESS Address, PUNICODE_STRING DeviceName, PTDI_PNP_CONTEXT Context)
{
    UNREFERENCED_PARAMETER(DeviceName);
    UNREFERENCED_PARAMETER(Context);

    AfdNotifyAddressListChange(Address->AddressType);
}

static DRIVER_DISPATCH AfdDispatch;
static NTSTATUS NTAPI
AfdDispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_NOT_IMPLEMENTED;
#if DBG
    PFILE_OBJECT FileObject = IrpSp->FileObject;
#endif

    AFD_DbgPrint(MID_TRACE,("AfdDispatch: %u\n", IrpSp->MajorFunction));
    if( IrpSp->MajorFunction != IRP_MJ_CREATE) {
        AFD_DbgPrint(MID_TRACE,("FO %p, IrpSp->FO %p\n",
                                FileObject, IrpSp->FileObject));
        ASSERT(FileObject == IrpSp->FileObject);
    }

    Irp->IoStatus.Information = 0;

    switch(IrpSp->MajorFunction)
    {
        /* opening and closing handles to the device */
    case IRP_MJ_CREATE:
        /* Mostly borrowed from the named pipe file system */
        return AfdCreateSocket(DeviceObject, Irp, IrpSp);

    case IRP_MJ_CLOSE:
        /* Ditto the borrowing */
        return AfdCloseSocket(DeviceObject, Irp, IrpSp);

    case IRP_MJ_CLEANUP:
        return AfdCleanupSocket(DeviceObject, Irp, IrpSp);

    /* write data */
    case IRP_MJ_WRITE:
        return AfdConnectedSocketWriteData( DeviceObject, Irp, IrpSp, TRUE );

    /* read data */
    case IRP_MJ_READ:
        return AfdConnectedSocketReadData( DeviceObject, Irp, IrpSp, TRUE );

    /* query volume info */
    case IRP_MJ_QUERY_VOLUME_INFORMATION:
        return AfdQueryVolumeInformation(DeviceObject, Irp, IrpSp);

    case IRP_MJ_DEVICE_CONTROL:
    {
        switch( IrpSp->Parameters.DeviceIoControl.IoControlCode ) {
        case IOCTL_AFD_BIND:
            return AfdBindSocket( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_CONNECT:
            return AfdStreamSocketConnect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SUPER_CONNECT:
            return AfdStreamSocketSuperConnect(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_START_LISTEN:
            return AfdListenSocket( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_RECV:
            return AfdConnectedSocketReadData( DeviceObject, Irp, IrpSp,
                                               FALSE );

        case IOCTL_AFD_SELECT:
            return AfdSelect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_EVENT_SELECT:
            return AfdEventSelect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_ENUM_NETWORK_EVENTS:
            return AfdEnumEvents( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_RECV_DATAGRAM:
            return AfdPacketSocketReadData( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SEND:
            return AfdConnectedSocketWriteData( DeviceObject, Irp, IrpSp,
                                                FALSE );

        case IOCTL_AFD_SEND_DATAGRAM:
            return AfdPacketSocketWriteData( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_INFO:
            return AfdGetInfo( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SET_INFO:
            return AfdSetInfo( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_CONTEXT_SIZE:
            return AfdGetContextSize( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_CONTEXT:
            return AfdGetContext( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SET_CONTEXT:
            return AfdSetContext( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_WAIT_FOR_LISTEN:
            return AfdWaitForListen( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_SUPER_ACCEPT:
            return AfdSuperAccept( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_ACCEPT:
            return AfdAccept( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_DISCONNECT:
            return AfdDisconnect( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_SOCK_NAME:
            return AfdGetSockName( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_PEER_NAME:
            return AfdGetPeerName( DeviceObject, Irp, IrpSp );

        case IOCTL_AFD_GET_CONNECT_DATA:
            return AfdGetConnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_DATA:
            return AfdSetConnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_DATA:
            return AfdSetDisconnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_DISCONNECT_DATA:
            return AfdGetDisconnectData(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_DATA_SIZE:
            return AfdSetConnectDataSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_DATA_SIZE:
            return AfdSetDisconnectDataSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_OPTIONS:
            return AfdSetConnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_OPTIONS:
            return AfdSetDisconnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_CONNECT_OPTIONS:
            return AfdGetConnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_DISCONNECT_OPTIONS:
            return AfdGetDisconnectOptions(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_CONNECT_OPTIONS_SIZE:
            return AfdSetConnectOptionsSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_SET_DISCONNECT_OPTIONS_SIZE:
            return AfdSetDisconnectOptionsSize(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_TDI_HANDLES:
            return AfdGetTdiHandles(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_DEFER_ACCEPT:
            return AfdDeferAccept(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_ADDRESS_LIST_CHANGE:
            return AfdAddressListChange(DeviceObject, Irp, IrpSp);

        case IOCTL_AFD_GET_PENDING_CONNECT_DATA:
            DbgPrint("IOCTL_AFD_GET_PENDING_CONNECT_DATA is UNIMPLEMENTED!\n");
            break;

        case IOCTL_AFD_VALIDATE_GROUP:
            DbgPrint("IOCTL_AFD_VALIDATE_GROUP is UNIMPLEMENTED!\n");
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            DbgPrint("Unknown IOCTL (0x%x)\n",
                     IrpSp->Parameters.DeviceIoControl.IoControlCode);
            break;
        }
        break;
    }

/* unsupported operations */
    default:
    {
        Status = STATUS_NOT_IMPLEMENTED;
        AFD_DbgPrint(MIN_TRACE,
                     ("Irp: Unknown Major code was %x\n",
                      IrpSp->MajorFunction));
        break;
    }
    }

    AFD_DbgPrint(MID_TRACE, ("Returning %x\n", Status));
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

/* Only a datagram receive locks extra buffers, see AfdPacketSocketReadData */
BOOLEAN CheckUnlockExtraBuffers(PIO_STACK_LOCATION IrpSp)
{
    return IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL &&
           IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_RECV_DATAGRAM;
}

VOID
CleanupPendingIrp(PIRP Irp, PIO_STACK_LOCATION IrpSp, PAFD_ACTIVE_POLL Poll)
{
    PAFD_RECV_INFO RecvReq;
    PAFD_SEND_INFO SendReq;
    PAFD_POLL_INFO PollReq;

    if (IrpSp->MajorFunction == IRP_MJ_READ)
    {
        RecvReq = GetLockedData(Irp, IrpSp);
        UnlockBuffers(RecvReq->BufferArray, RecvReq->BufferCount, CheckUnlockExtraBuffers(IrpSp));
    }
    else if (IrpSp->MajorFunction == IRP_MJ_WRITE)
    {
        SendReq = GetLockedData(Irp, IrpSp);
        UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, CheckUnlockExtraBuffers(IrpSp));
    }
    else
    {
        ASSERT(IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL);

        if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_RECV ||
            IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_RECV_DATAGRAM)
        {
            RecvReq = GetLockedData(Irp, IrpSp);
            UnlockBuffers(RecvReq->BufferArray, RecvReq->BufferCount, CheckUnlockExtraBuffers(IrpSp));
        }
        else if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SEND ||
                 IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SEND_DATAGRAM)
        {
            SendReq = GetLockedData(Irp, IrpSp);
            UnlockBuffers(SendReq->BufferArray, SendReq->BufferCount, CheckUnlockExtraBuffers(IrpSp));
        }
        else if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SELECT)
        {
            ASSERT(Poll);

            PollReq = Irp->AssociatedIrp.SystemBuffer;
            SignalSocket(Poll, NULL, PollReq, STATUS_CANCELLED, TRUE);
        }
        else if (IrpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_AFD_SUPER_ACCEPT)
        {
            AfdSuperAcceptRelease(Irp);
        }
    }
}

VOID
NTAPI
AfdCancelHandler(PDEVICE_OBJECT DeviceObject,
                 PIRP Irp)
{
    KIRQL CancelIrql = Irp->CancelIrql;
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    ULONG Function, IoctlCode;
    PIRP CurrentIrp;
    PLIST_ENTRY CurrentEntry;
    PAFD_DEVICE_EXTENSION DeviceExt = FCB->DeviceExt;
    KIRQL OldIrql;
    PAFD_ACTIVE_POLL Poll;

    UNREFERENCED_PARAMETER(DeviceObject);

    /* Queue membership under the FCB lock selects the completion owner. */
    ObReferenceObject(FileObject);

    switch (IrpSp->MajorFunction)
    {
        case IRP_MJ_DEVICE_CONTROL:
            IoctlCode = IrpSp->Parameters.DeviceIoControl.IoControlCode;
            break;

        case IRP_MJ_READ:
            IoctlCode = IOCTL_AFD_RECV;
            break;

        case IRP_MJ_WRITE:
            IoctlCode = IOCTL_AFD_SEND;
            break;

        default:
            ASSERT(FALSE);
            IoReleaseCancelSpinLock(CancelIrql);
            ObDereferenceObject(FileObject);
            return;
    }

    IoReleaseCancelSpinLock(CancelIrql);

    if (!SocketAcquireStateLock(FCB))
    {
        ObDereferenceObject(FileObject);
        return;
    }

    switch (IoctlCode)
    {
        case IOCTL_AFD_RECV:
        case IOCTL_AFD_RECV_DATAGRAM:
            Function = FUNCTION_RECV;
            break;

        case IOCTL_AFD_SEND:
        case IOCTL_AFD_SEND_DATAGRAM:
            Function = FUNCTION_SEND;
            break;

        case IOCTL_AFD_CONNECT:
            Function = FUNCTION_CONNECT;
            break;

        case IOCTL_AFD_SUPER_CONNECT:
            Function = FUNCTION_CONNECTEX;
            break;

        case IOCTL_AFD_WAIT_FOR_LISTEN:
        case IOCTL_AFD_SUPER_ACCEPT:
            Function = FUNCTION_PREACCEPT;
            break;

        case IOCTL_AFD_SELECT:
            KeAcquireSpinLock(&DeviceExt->Lock, &OldIrql);

            CurrentEntry = DeviceExt->Polls.Flink;
            while (CurrentEntry != &DeviceExt->Polls)
            {
                Poll = CONTAINING_RECORD(CurrentEntry, AFD_ACTIVE_POLL, ListEntry);

                if (Irp == Poll->Irp)
                {
                    CleanupPendingIrp(Irp, IrpSp, Poll);
                    KeReleaseSpinLock(&DeviceExt->Lock, OldIrql);
                    SocketStateUnlock(FCB);
                    ObDereferenceObject(FileObject);
                    return;
                }
                else
                {
                    CurrentEntry = CurrentEntry->Flink;
                }
            }

            KeReleaseSpinLock(&DeviceExt->Lock, OldIrql);

            SocketStateUnlock(FCB);
            ObDereferenceObject(FileObject);
            return;

        case IOCTL_AFD_DISCONNECT:
            Function = FUNCTION_DISCONNECT;
            break;

        case IOCTL_AFD_ADDRESS_LIST_CHANGE:
            Function = FUNCTION_ADDRESS_LIST_CHANGE;
            break;

        default:
            ASSERT(FALSE);
            UnlockAndMaybeComplete(FCB, STATUS_CANCELLED, Irp, 0);
            ObDereferenceObject(FileObject);
            return;
    }

    if (Function == FUNCTION_RECV)
    {
        CurrentEntry = FCB->PendingIrpList[FUNCTION_RECV_OOB].Flink;
        while (CurrentEntry != &FCB->PendingIrpList[FUNCTION_RECV_OOB])
        {
            if (CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry) == Irp)
            {
                Function = FUNCTION_RECV_OOB;
                break;
            }
            CurrentEntry = CurrentEntry->Flink;
        }
    }

    CurrentEntry = FCB->PendingIrpList[Function].Flink;
    while (CurrentEntry != &FCB->PendingIrpList[Function])
    {
        CurrentIrp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);

        if (CurrentIrp == Irp)
        {
            RemoveEntryList(CurrentEntry);
            CleanupPendingIrp(Irp, IrpSp, NULL);
            UnlockAndMaybeComplete(FCB, STATUS_CANCELLED, Irp, 0);
            ObDereferenceObject(FileObject);
            return;
        }
        else
        {
            CurrentEntry = CurrentEntry->Flink;
        }
    }

    SocketStateUnlock(FCB);
    ObDereferenceObject(FileObject);
}

static FAST_IO_DEVICE_CONTROL AfdFastIoDeviceControl;
static BOOLEAN NTAPI
AfdFastIoDeviceControl(
    _In_ PFILE_OBJECT FileObject,
    _In_ BOOLEAN Wait,
    _In_opt_ PVOID InputBuffer,
    _In_ ULONG InputBufferLength,
    _Out_opt_ PVOID OutputBuffer,
    _In_ ULONG OutputBufferLength,
    _In_ ULONG IoControlCode,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    UNREFERENCED_PARAMETER(Wait);
    UNREFERENCED_PARAMETER(OutputBuffer);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(DeviceObject);

    if (IoControlCode == IOCTL_AFD_RECV)
        return AfdFastConnectedSocketReadData(FileObject, InputBuffer, InputBufferLength, IoStatus);

    return FALSE;
}

static FAST_IO_DISPATCH AfdFastIoDispatch;

static DRIVER_UNLOAD AfdUnload;
static VOID NTAPI
AfdUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    if (AfdTdiBindingHandle)
        TdiDeregisterPnPHandlers(AfdTdiBindingHandle);
}

/* Every connection cookie currently handed out, so an indication can tell a
   live one from a pointer that outlived its socket. */
LIST_ENTRY AfdConnectionCookieList;
KSPIN_LOCK AfdConnectionCookieLock;
ULONG_PTR AfdConnectionCookieNextId;
BOOLEAN AfdConnectionCookieIdWrapped;

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    PDEVICE_OBJECT DeviceObject;
    UNICODE_STRING wstrDeviceName = RTL_CONSTANT_STRING(L"\\Device\\Afd");
    PAFD_DEVICE_EXTENSION DeviceExt;
    TDI_CLIENT_INTERFACE_INFO TdiClientInfo;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    InitializeListHead(&AfdConnectionCookieList);
    /* The first id handed out is 1, so that 0 keeps meaning "this
       indication names no connection of ours". */
    AfdConnectionCookieNextId = 0;
    AfdConnectionCookieIdWrapped = FALSE;
    KeInitializeSpinLock(&AfdConnectionCookieLock);

    /* register driver routines */
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_WRITE] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_READ] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = AfdDispatch;
    DriverObject->MajorFunction[IRP_MJ_QUERY_VOLUME_INFORMATION] = AfdDispatch;
    DriverObject->DriverUnload = AfdUnload;
    AfdFastIoDispatch.SizeOfFastIoDispatch = sizeof(AfdFastIoDispatch);
    AfdFastIoDispatch.FastIoDeviceControl = AfdFastIoDeviceControl;
    DriverObject->FastIoDispatch = &AfdFastIoDispatch;

    Status = IoCreateDevice(DriverObject,
                            sizeof(AFD_DEVICE_EXTENSION),
                            &wstrDeviceName,
                            FILE_DEVICE_NAMED_PIPE,
                            FILE_DEVICE_ALLOW_APPCONTAINER_TRAVERSAL,
                            FALSE,
                            &DeviceObject);

    /* failure */
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    DeviceExt = DeviceObject->DeviceExtension;
    /* Declared since the extension was introduced and never filled in.
       Nothing had asked for it until an endpoint needed a work item of
       its own, and a work item allocated against nothing faults when it
       is queued. */
    DeviceExt->DeviceObject = DeviceObject;
    KeInitializeSpinLock( &DeviceExt->Lock );
    InitializeListHead( &DeviceExt->Polls );

    InitializeListHead(&AfdAddressListChangeSockets);
    ExInitializeFastMutex(&AfdAddressListChangeLock);

    AfdInitializeOrphans();
    AfdReadOrphanParameters();

    RtlZeroMemory(&TdiClientInfo, sizeof(TdiClientInfo));
    TdiClientInfo.TdiVersion = TDI_CURRENT_VERSION;
    TdiClientInfo.ClientName = &AfdTdiClientName;
    TdiClientInfo.AddAddressHandlerV2 = AfdTdiAddressChange;
    TdiClientInfo.DelAddressHandlerV2 = AfdTdiAddressChange;
    if (!NT_SUCCESS(TdiRegisterPnPHandlers(&TdiClientInfo, sizeof(TdiClientInfo), &AfdTdiBindingHandle)))
        AfdTdiBindingHandle = NULL;

    AFD_DbgPrint(MID_TRACE,("Device created: object %p ext %p\n",
                            DeviceObject, DeviceExt));

    return Status;
}

/* EOF */
