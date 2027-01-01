/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/net/afd/afd/connect.c
 * PURPOSE:          Ancillary functions driver
 * PROGRAMMER:       Art Yerkes (ayerkes@speakeasy.net)
 * UPDATE HISTORY:
 * 20040708 Created
 */

#include "afd.h"
#include <ws2ipdef.h>
#define IPHLPAPI_DLL_LINKAGE
#include <netioapi.h>

NTSTATUS
NTAPI
AfdGetConnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                     PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (FCB->ConnectOptionsSize == 0)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    ASSERT(FCB->ConnectOptions);

    if (FCB->FilledConnectOptions < BufferSize) BufferSize = FCB->FilledConnectOptions;

    return AfdCopyToCallerAndComplete(FCB, Irp, FCB->ConnectOptions, BufferSize);
}

NTSTATUS
NTAPI
AfdSetConnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                     PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PVOID ConnectOptions = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT ConnectOptionsSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!ConnectOptions)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (FCB->ConnectOptions)
    {
        ExFreePoolWithTag(FCB->ConnectOptions, TAG_AFD_CONNECT_OPTIONS);
        FCB->ConnectOptions = NULL;
        FCB->ConnectOptionsSize = 0;
        FCB->FilledConnectOptions = 0;
    }

    FCB->ConnectOptions = ExAllocatePoolWithTag(PagedPool,
                                                ConnectOptionsSize,
                                                TAG_AFD_CONNECT_OPTIONS);

    if (!FCB->ConnectOptions)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    RtlCopyMemory(FCB->ConnectOptions,
                  ConnectOptions,
                  ConnectOptionsSize);

    FCB->ConnectOptionsSize = ConnectOptionsSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdSetConnectOptionsSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                         PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PUINT ConnectOptionsSize = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!ConnectOptionsSize)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (BufferSize < sizeof(UINT))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (FCB->ConnectOptions)
    {
        ExFreePoolWithTag(FCB->ConnectOptions, TAG_AFD_CONNECT_OPTIONS);
        FCB->ConnectOptionsSize = 0;
        FCB->FilledConnectOptions = 0;
    }

    FCB->ConnectOptions = ExAllocatePoolWithTag(PagedPool,
                                                *ConnectOptionsSize,
                                                TAG_AFD_CONNECT_OPTIONS);

    if (!FCB->ConnectOptions) return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    FCB->ConnectOptionsSize = *ConnectOptionsSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdGetConnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                  PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (FCB->ConnectDataSize == 0)
    {
        AFD_DbgPrint(MIN_TRACE,("Invalid parameter\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);
    }

    ASSERT(FCB->ConnectData);

    if (FCB->FilledConnectData < BufferSize) BufferSize = FCB->FilledConnectData;

    return AfdCopyToCallerAndComplete(FCB, Irp, FCB->ConnectData, BufferSize);
}

NTSTATUS
NTAPI
AfdSetConnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                  PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PVOID ConnectData = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT ConnectDataSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!ConnectData)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (FCB->ConnectData)
    {
        ExFreePoolWithTag(FCB->ConnectData, TAG_AFD_CONNECT_DATA);
        FCB->ConnectData = NULL;
        FCB->ConnectDataSize = 0;
        FCB->FilledConnectData = 0;
    }

    FCB->ConnectData = ExAllocatePoolWithTag(PagedPool,
                                             ConnectDataSize,
                                             TAG_AFD_CONNECT_DATA);

    if (!FCB->ConnectData) return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    RtlCopyMemory(FCB->ConnectData,
                  ConnectData,
                  ConnectDataSize);

    FCB->ConnectDataSize = ConnectDataSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}

NTSTATUS
NTAPI
AfdSetConnectDataSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                      PIO_STACK_LOCATION IrpSp)
{
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PUINT ConnectDataSize = LockRequest(Irp, IrpSp, FALSE, NULL);
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.InputBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB)) return LostSocket(Irp);

    if (!ConnectDataSize)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (BufferSize < sizeof(UINT))
    {
        AFD_DbgPrint(MIN_TRACE,("Buffer too small\n"));
        return UnlockAndMaybeComplete(FCB, STATUS_BUFFER_TOO_SMALL, Irp, 0);
    }

    if (FCB->ConnectData)
    {
        ExFreePoolWithTag(FCB->ConnectData, TAG_AFD_CONNECT_DATA);
        FCB->ConnectDataSize = 0;
        FCB->FilledConnectData = 0;
    }

    FCB->ConnectData = ExAllocatePoolWithTag(PagedPool,
                                             *ConnectDataSize,
                                             TAG_AFD_CONNECT_DATA);

    if (!FCB->ConnectData) return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    FCB->ConnectDataSize = *ConnectDataSize;

    return UnlockAndMaybeComplete(FCB, STATUS_SUCCESS, Irp, 0);
}


static
BOOLEAN
AfdIsUnspecifiedIpAddress(
    _In_ PTRANSPORT_ADDRESS Address)
{
    static const USHORT Zero[8];
    PTDI_ADDRESS_IP Ip;
    PTDI_ADDRESS_IP6 Ip6;

    if (Address->TAAddressCount != 0 &&
        Address->Address[0].AddressType == TDI_ADDRESS_TYPE_IP6 &&
        Address->Address[0].AddressLength >= sizeof(TDI_ADDRESS_IP6))
    {
        Ip6 = (PTDI_ADDRESS_IP6)Address->Address[0].Address;
        return Ip6->sin6_port == 0 && RtlCompareMemory(Ip6->sin6_addr, Zero, sizeof(Zero)) == sizeof(Zero);
    }

    if (Address->TAAddressCount == 0 ||
        Address->Address[0].AddressType != TDI_ADDRESS_TYPE_IP ||
        Address->Address[0].AddressLength < sizeof(TDI_ADDRESS_IP))
    {
        return FALSE;
    }

    Ip = (PTDI_ADDRESS_IP)Address->Address[0].Address;
    return Ip->in_addr == 0 && Ip->sin_port == 0;
}

static
VOID
AfdRouteSourceAddress(
    _In_ PAFD_FCB FCB,
    _In_ PTRANSPORT_ADDRESS Address)
{
    PTDI_ADDRESS_IP Ip;
    PTDI_ADDRESS_IP6 Ip6;
    SOCKADDR_INET Destination, Source;
    MIB_IPFORWARD_ROW2 Route;

    if (Address->TAAddressCount == 0)
        return;

    RtlZeroMemory(&Destination, sizeof(Destination));
    if (Address->Address[0].AddressType == TDI_ADDRESS_TYPE_IP6 &&
        Address->Address[0].AddressLength >= sizeof(TDI_ADDRESS_IP6))
    {
        Ip6 = (PTDI_ADDRESS_IP6)Address->Address[0].Address;
        Destination.Ipv6.sin6_family = AF_INET6;
        Destination.Ipv6.sin6_port = Ip6->sin6_port;
        RtlCopyMemory(&Destination.Ipv6.sin6_addr, Ip6->sin6_addr, sizeof(Ip6->sin6_addr));
        Destination.Ipv6.sin6_scope_id = Ip6->sin6_scope_id;
        if (!NT_SUCCESS(GetBestRoute2(NULL, 0, NULL, &Destination, 0, &Route, &Source)) ||
            Source.si_family != AF_INET6)
        {
            return;
        }
        RtlCopyMemory(FCB->ConnectedSource6, &Source.Ipv6.sin6_addr, sizeof(FCB->ConnectedSource6));
        FCB->ConnectedSourceScope = Source.Ipv6.sin6_scope_id;
        return;
    }

    if (Address->Address[0].AddressType != TDI_ADDRESS_TYPE_IP ||
        Address->Address[0].AddressLength < sizeof(TDI_ADDRESS_IP))
    {
        return;
    }

    Ip = (PTDI_ADDRESS_IP)Address->Address[0].Address;
    Destination.Ipv4.sin_family = AF_INET;
    Destination.Ipv4.sin_port = Ip->sin_port;
    Destination.Ipv4.sin_addr.s_addr = Ip->in_addr;
    if (!NT_SUCCESS(GetBestRoute2(NULL, 0, NULL, &Destination, 0, &Route, &Source)) ||
        Source.si_family != AF_INET)
    {
        return;
    }
    FCB->ConnectedSourceAddress = Source.Ipv4.sin_addr.s_addr;
}

/* A cookie lives exactly as long as the connection it was made for, and it
   is dropped wherever that connection is. Unlinking happens under the list
   lock, which is the lock the indication's lookup runs under, so once the
   cookie is out of the list no later indication can find it. One already past
   that lookup holds the socket's rundown and is finished with the cookie
   itself: it reads the cookie only under that same lock and uses the socket
   afterwards. The block is therefore safe to free as soon as it is unlinked,
   and the socket's own rundown wait is what covers the socket.

   Paired with the disassociate at every site, because a connection dropped
   without being accepted used to leave its cookie allocated AND listed, with
   Fcb still naming a socket that was freed later: a leak on every re-warm,
   and an indication that could take rundown on freed memory. */
VOID AfdFreeConnectionCookie( PAFD_TDI_OBJECT Connection ) {
    PAFD_CONNECTION_COOKIE Cookie = Connection->Cookie;
    KIRQL OldIrql;

    if( !Cookie )
        return;

    Connection->Cookie = NULL;

    KeAcquireSpinLock( &AfdConnectionCookieLock, &OldIrql );
    RemoveEntryList( &Cookie->ListEntry );
    Cookie->Fcb = NULL;
    KeReleaseSpinLock( &AfdConnectionCookieLock, OldIrql );

    ExFreePoolWithTag( Cookie, TAG_AFD_CONNECTION_COOKIE );
}

VOID AfdCloseConnection( PAFD_FCB FCB ) {
    if( FCB->Connection.Object ) {
        TdiDisassociateAddressFile( FCB->Connection.Object );
        AfdReleaseDisconnectReg( FCB->Connection.DisconnectReg );
        FCB->Connection.DisconnectReg = NULL;
        ObDereferenceObject( FCB->Connection.Object );
        FCB->Connection.Object = NULL;
    }
    AfdFreeConnectionCookie( &FCB->Connection );
    if( FCB->Connection.Handle != INVALID_HANDLE_VALUE ) {
        ZwClose( FCB->Connection.Handle );
        FCB->Connection.Handle = INVALID_HANDLE_VALUE;
    }
}

NTSTATUS
WarmSocketForConnection(PAFD_FCB FCB, BOOLEAN FcbOwnsConnection) {
    NTSTATUS Status;
    PAFD_CONNECTION_COOKIE Cookie;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    if( !FCB->TdiDeviceName.Length || !FCB->TdiDeviceName.Buffer ) {
        AFD_DbgPrint(MIN_TRACE,("Null Device\n"));
        return STATUS_NO_SUCH_DEVICE;
    }

    /* Start with a new connection object */
    ASSERT( !FCB->Connection.Object ||
            (!FCB->ListenIrp.InFlightRequest && !FCB->ConnectIrp.InFlightRequest &&
             !FCB->ReceiveIrp.InFlightRequest) );
    AfdCloseConnection( FCB );

    /* The endpoint is told to hand this back with every indication it makes.
       It is not the socket itself: a listener opens the endpoint, and the
       socket that ends up owning it is whichever one accepts it later, which
       cannot be known here. So it names a socket only when the caller is
       that socket - an outbound connect owns what it opens. A listener does
       not: its connection is queued for whichever accept takes it, and until
       one does the cookie names nobody, so an indication arriving in that
       window finds no socket to act on and is dropped. Naming the listener
       here instead is what let a reset on a queued connection be applied to
       the listening socket. */
    Cookie = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Cookie),
                                   TAG_AFD_CONNECTION_COOKIE);
    if (!Cookie)
        return STATUS_NO_MEMORY;

    Cookie->Fcb = FcbOwnsConnection ? FCB : NULL;

    /* The id is what the transport is given to hand back, never this
       address. Ids come from one counter and are never reused, so an
       indication queued against a connection that has since gone matches
       nothing, where a pointer would match whatever took its place in the
       pool. Allocated under the list lock, which the lookup also runs
       under, so the id and the entry become visible together. Zero is
       stepped over rather than handed out: it is the value that means an
       indication names no connection of ours, so a connection given it
       would have every reset about it ignored. On 32-bit that is the one
       id a wrap would otherwise produce. */
    KeAcquireSpinLock(&AfdConnectionCookieLock, &OldIrql);
    for (;;)
    {
        if (++AfdConnectionCookieNextId == 0)
        {
            ++AfdConnectionCookieNextId;
            AfdConnectionCookieIdWrapped = TRUE;
        }

        /* Until the counter has come round once, nothing it produces can
           belong to anyone, so the common case does no searching at all.
           This stays FALSE for the life of a 64-bit system. */
        if (!AfdConnectionCookieIdWrapped)
            break;

        for (Entry = AfdConnectionCookieList.Flink;
             Entry != &AfdConnectionCookieList;
             Entry = Entry->Flink)
        {
            if (CONTAINING_RECORD(Entry, AFD_CONNECTION_COOKIE,
                                  ListEntry)->Id ==
                AfdConnectionCookieNextId)
                break;
        }

        if (Entry == &AfdConnectionCookieList)
            break;
    }
    Cookie->Id = AfdConnectionCookieNextId;
    InsertTailList(&AfdConnectionCookieList, &Cookie->ListEntry);
    KeReleaseSpinLock(&AfdConnectionCookieLock, OldIrql);

    Status = TdiOpenConnectionEndpointFile(&FCB->TdiDeviceName,
                                           (PVOID)Cookie->Id,
                                           &FCB->Connection.Handle,
                                           &FCB->Connection.Object );

    if( !NT_SUCCESS(Status) ) {
        KeAcquireSpinLock(&AfdConnectionCookieLock, &OldIrql);
        RemoveEntryList(&Cookie->ListEntry);
        KeReleaseSpinLock(&AfdConnectionCookieLock, OldIrql);
        ExFreePoolWithTag(Cookie, TAG_AFD_CONNECTION_COOKIE);
        return Status;
    }

    FCB->Connection.Cookie = Cookie;

    if( NT_SUCCESS(Status) ) {
        Status = TdiAssociateAddressFile( FCB->AddressFile.Handle,
                                          FCB->Connection.Object );
        if( NT_SUCCESS(Status) ) {
            /* This connection is now covered by the address file's
               registration, so it owns a reference to it until it is
               disassociated. Taken here, where the association is made, so
               that the two are paired in one place. */
            if( FCB->AddressFile.DisconnectReg ) {
                AfdReferenceDisconnectReg( FCB->AddressFile.DisconnectReg );
                FCB->Connection.DisconnectReg = FCB->AddressFile.DisconnectReg;
            }
        } else
            AfdCloseConnection( FCB );
    }

    return Status;
}

NTSTATUS
MakeSocketIntoConnection(PAFD_FCB FCB) {
    BOOLEAN ReceiveClosed = FCB->TdiReceiveClosed;
    NTSTATUS ReceiveStatus = FCB->LastReceiveStatus;
    NTSTATUS CloseStatus = FCB->PollStatus[FD_CLOSE_BIT];
    DWORD PollState = FCB->PollState;
    NTSTATUS Status;

    ASSERT(!FCB->Recv.Window);
    ASSERT(!FCB->Send.Window);

    if (!FCB->Recv.Size)
    {
        Status = TdiQueryMaxDatagramLength(FCB->Connection.Object,
                                           &FCB->Recv.Size);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    if (!FCB->Send.Size)
    {
        Status = TdiQueryMaxDatagramLength(FCB->Connection.Object,
                                           &FCB->Send.Size);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    /* Allocate the receive area and start receiving */
    if (!FCB->Recv.Window)
    {
        FCB->Recv.Window = ExAllocatePoolWithTag(PagedPool,
                                                 FCB->Recv.Size,
                                                 TAG_AFD_DATA_BUFFER);

        if( !FCB->Recv.Window ) return STATUS_NO_MEMORY;
        FCB->ReceiveWindowAllocationSize = FCB->Recv.Size;
    }

    if (!FCB->Send.Window)
    {
        FCB->Send.Window = ExAllocatePoolWithTag(PagedPool,
                                                 FCB->Send.Size * 2,
                                                 TAG_AFD_DATA_BUFFER);

        if( !FCB->Send.Window )
        {
            Status = STATUS_NO_MEMORY;
            goto Failed;
        }
    }

    Status = TdiReceive( &FCB->ReceiveIrp.InFlightRequest,
                         FCB->Connection.Object,
                         TDI_RECEIVE_NORMAL,
                         FCB->Recv.Window,
                         FCB->Recv.Size,
                         ReceiveComplete,
                         FCB );

   if( Status == STATUS_PENDING ) Status = STATUS_SUCCESS;
   if( !NT_SUCCESS(Status) ) goto Failed;

   FCB->SharedData.State = SOCKET_STATE_CONNECTED;
   FCB->SharedData.ConnectTime = 0; // Not used

   FCB->PollState |= AFD_EVENT_CONNECT | AFD_EVENT_SEND;
   FCB->PollStatus[FD_CONNECT_BIT] = STATUS_SUCCESS;
   FCB->PollStatus[FD_WRITE_BIT] = STATUS_SUCCESS;
   PollReeval( FCB->DeviceExt, FCB->FileObject );

   return Status;

Failed:
    /* The receive may have completed inside TdiReceive; restore the state from before */
    ASSERT(!FCB->ReceiveIrp.InFlightRequest);
    ExFreePoolWithTag(FCB->Recv.Window, TAG_AFD_DATA_BUFFER);
    FCB->Recv.Window = NULL;
    FCB->Recv.Content = 0;
    FCB->Recv.BytesUsed = 0;
    FCB->ReceiveWindowAllocationSize = 0;
    if (FCB->Send.Window)
    {
        ExFreePoolWithTag(FCB->Send.Window, TAG_AFD_DATA_BUFFER);
        FCB->Send.Window = NULL;
    }
    FCB->TdiReceiveClosed = ReceiveClosed;
    FCB->LastReceiveStatus = ReceiveStatus;
    FCB->PollState = PollState;
    FCB->PollStatus[FD_CLOSE_BIT] = CloseStatus;
    return Status;
}

static IO_COMPLETION_ROUTINE StreamSocketConnectSendComplete;

static
NTSTATUS
NTAPI
StreamSocketConnectSendComplete(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    PVOID Context)
{
    PAFD_FCB FCB = (PAFD_FCB)Context;
    PLIST_ENTRY NextIrpEntry;
    PIRP NextIrp;

    if (!SocketAcquireStateLock(FCB))
        return STATUS_FILE_CLOSED;

    ASSERT(FCB->SendIrp.InFlightRequest == Irp);
    FCB->SendIrp.InFlightRequest = NULL;

    while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECTEX]))
    {
        NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_CONNECTEX]);
        NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);

        AFD_DbgPrint(MID_TRACE,("Completing connectex %p\n", NextIrp));
        NextIrp->IoStatus.Status = Irp->IoStatus.Status;
        NextIrp->IoStatus.Information = Irp->IoStatus.Information;
        if (NextIrp->MdlAddress)
            UnlockRequest(NextIrp, IoGetCurrentIrpStackLocation(NextIrp));
        (void)IoSetCancelRoutine(NextIrp, NULL);
        IoCompleteRequest(NextIrp, IO_NETWORK_INCREMENT);
    }

    if (FCB->OnConnectSendBuffer)
    {
        ExFreePoolWithTag(FCB->OnConnectSendBuffer, TAG_AFD_SUPER_CONNECT_BUFFER);
        FCB->OnConnectSendBuffer = NULL;
        FCB->OnConnectSendBufferSize = 0;
    }
    
    if (FCB->TdiRundownEvent) AfdSignalTdiRundown(FCB);
    SocketStateUnlock(FCB);
    
    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE StreamSocketConnectComplete;
static
NTSTATUS
NTAPI
StreamSocketConnectComplete(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                            PVOID Context) {
    NTSTATUS Status = Irp->IoStatus.Status;
    PAFD_FCB FCB = (PAFD_FCB)Context;
    PLIST_ENTRY NextIrpEntry;
    PIRP NextIrp;
    BOOLEAN ConnectFailed;

    AFD_DbgPrint(MID_TRACE,("Called: FCB %p, FO %p\n",
                            Context, FCB->FileObject));

    /* I was wrong about this before as we can have pending writes to a not
     * yet connected socket */
    if( !SocketAcquireStateLock( FCB ) )
        return STATUS_FILE_CLOSED;

    AFD_DbgPrint(MID_TRACE,("Irp->IoStatus.Status = %x\n",
                            Irp->IoStatus.Status));

    ASSERT(FCB->ConnectIrp.InFlightRequest == Irp);
    FCB->ConnectIrp.InFlightRequest = NULL;

    if( FCB->SharedData.State == SOCKET_STATE_CLOSED ) {
        /* Cleanup our IRP queue because the FCB is being destroyed */
        while( !IsListEmpty( &FCB->PendingIrpList[FUNCTION_CONNECT] ) ) {
               NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_CONNECT]);
               NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);
               NextIrp->IoStatus.Status = STATUS_FILE_CLOSED;
               NextIrp->IoStatus.Information = 0;
               if( NextIrp->MdlAddress ) UnlockRequest( NextIrp, IoGetCurrentIrpStackLocation( NextIrp ) );
               (void)IoSetCancelRoutine(NextIrp, NULL);
               IoCompleteRequest( NextIrp, IO_NETWORK_INCREMENT );
        }
        while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECTEX]))
        {
               NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_CONNECTEX]);
               NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);
               NextIrp->IoStatus.Status = STATUS_FILE_CLOSED;
               NextIrp->IoStatus.Information = Irp->IoStatus.Information;
               if (NextIrp->MdlAddress)
                   UnlockRequest(NextIrp, IoGetCurrentIrpStackLocation(NextIrp));
               (void)IoSetCancelRoutine(NextIrp, NULL);
               IoCompleteRequest(NextIrp, IO_NETWORK_INCREMENT);
        }
        if (FCB->TdiRundownEvent) AfdSignalTdiRundown(FCB);
        SocketStateUnlock( FCB );
        return STATUS_FILE_CLOSED;
    }

    if( NT_SUCCESS(Status) ) {
        Status = MakeSocketIntoConnection( FCB );
    }

    ConnectFailed = !NT_SUCCESS(Status);

    if( ConnectFailed ) {
        FCB->PollState |= AFD_EVENT_CONNECT_FAIL;
        FCB->PollStatus[FD_CONNECT_BIT] = Status;
        AFD_DbgPrint(MID_TRACE,("Going to bound state\n"));
        FCB->SharedData.State = SOCKET_STATE_BOUND;
    } else {
        FCB->FilledConnectData = MIN(FCB->ConnectReturnInfo->UserDataLength, FCB->ConnectDataSize);
        if (FCB->FilledConnectData)
        {
            RtlCopyMemory(FCB->ConnectData,
                          FCB->ConnectReturnInfo->UserData,
                          FCB->FilledConnectData);
        }

        FCB->FilledConnectOptions = MIN(FCB->ConnectReturnInfo->OptionsLength, FCB->ConnectOptionsSize);
        if (FCB->FilledConnectOptions)
        {
            RtlCopyMemory(FCB->ConnectOptions,
                          FCB->ConnectReturnInfo->Options,
                          FCB->FilledConnectOptions);
        }
    }

    /* Complete connect only after the socket state and poll state are final. */
    while( !IsListEmpty( &FCB->PendingIrpList[FUNCTION_CONNECT] ) ) {
        NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_CONNECT]);
        NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);
        AFD_DbgPrint(MID_TRACE,("Completing connect %p\n", NextIrp));
        NextIrp->IoStatus.Status = Status;
        NextIrp->IoStatus.Information = NT_SUCCESS(Status) ? ((ULONG_PTR)FCB->Connection.Handle) : 0;
        if( NextIrp->MdlAddress ) UnlockRequest( NextIrp, IoGetCurrentIrpStackLocation( NextIrp ) );
        (void)IoSetCancelRoutine(NextIrp, NULL);
        IoCompleteRequest( NextIrp, IO_NETWORK_INCREMENT );
    }

    if( ConnectFailed )
        PollReeval( FCB->DeviceExt, FCB->FileObject );

    if( NT_SUCCESS(Status) ) {
        if( !IsListEmpty( &FCB->PendingIrpList[FUNCTION_SEND] ) ) {
            NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_SEND]);
            NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP,
                                        Tail.Overlay.ListEntry);
            AFD_DbgPrint(MID_TRACE,("Launching send request %p\n", NextIrp));
            Status = AfdConnectedSocketWriteData
                ( DeviceObject,
                  NextIrp,
                  IoGetCurrentIrpStackLocation( NextIrp ),
                  FALSE );
        }

        if( Status == STATUS_PENDING )
            Status = STATUS_SUCCESS;

        if (FCB->OnConnectSendBuffer)
        {
            PFILE_OBJECT object = FCB->Connection.Object;
            PVOID sendBuffer = FCB->OnConnectSendBuffer;
            UINT sendBufferLength = FCB->OnConnectSendBufferSize;
            Status = TdiSend(&FCB->SendIrp.InFlightRequest,
                             object,
                             AFD_OVERLAPPED,
                             sendBuffer,
                             sendBufferLength,
                             StreamSocketConnectSendComplete,
                             FCB);

            if (FCB->TdiRundownEvent) AfdSignalTdiRundown(FCB);
            SocketStateUnlock(FCB);
            return Status == STATUS_PENDING ? STATUS_SUCCESS : Status;
        }
    }

    while (!IsListEmpty(&FCB->PendingIrpList[FUNCTION_CONNECTEX]))
    {
        NextIrpEntry = RemoveHeadList(&FCB->PendingIrpList[FUNCTION_CONNECTEX]);
        NextIrp = CONTAINING_RECORD(NextIrpEntry, IRP, Tail.Overlay.ListEntry);

        AFD_DbgPrint(MID_TRACE,("Completing connectex %p\n", NextIrp));
        NextIrp->IoStatus.Status = Status;
        NextIrp->IoStatus.Information = 0;
        if (NextIrp->MdlAddress)
            UnlockRequest(NextIrp, IoGetCurrentIrpStackLocation(NextIrp));
        (void)IoSetCancelRoutine(NextIrp, NULL);
        IoCompleteRequest(NextIrp, IO_NETWORK_INCREMENT);
    }
    if (FCB->TdiRundownEvent) AfdSignalTdiRundown(FCB);
    SocketStateUnlock( FCB );

    AFD_DbgPrint(MID_TRACE,("Returning %x\n", Status));

    return Status;
}

static
NTSTATUS
StreamSocketStartConnect(PAFD_FCB FCB, PIRP Irp, UINT Function)
{
    PLIST_ENTRY Entry;
    NTSTATUS Status;

    ASSERT(FCB->SharedData.State == SOCKET_STATE_CONNECTING);
    ASSERT(FCB->ConnectIrp.InFlightRequest == NULL);

    Status = QueueUserModeIrp(FCB, Irp, Function);
    if (Status != STATUS_PENDING)
    {
        FCB->SharedData.State = SOCKET_STATE_BOUND;
        return Status;
    }

    Status = TdiConnect(&FCB->ConnectIrp.InFlightRequest,
                        FCB->Connection.Object,
                        FCB->ConnectCallInfo,
                        FCB->ConnectReturnInfo,
                        StreamSocketConnectComplete,
                        FCB);
    if (Status == STATUS_PENDING)
        return STATUS_PENDING;

    for (Entry = FCB->PendingIrpList[Function].Flink;
         Entry != &FCB->PendingIrpList[Function];
         Entry = Entry->Flink)
    {
        if (Entry != &Irp->Tail.Overlay.ListEntry)
            continue;

        /* TdiConnect failed before calling the transport, so StreamSocketConnectComplete did not run */
        ASSERT(!NT_SUCCESS(Status));
        ASSERT(FCB->ConnectIrp.InFlightRequest == NULL);
        RemoveEntryList(Entry);
        FCB->SharedData.State = SOCKET_STATE_BOUND;
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = 0;
        if (Irp->MdlAddress) UnlockRequest(Irp, IoGetCurrentIrpStackLocation(Irp));
        (void)IoSetCancelRoutine(Irp, NULL);
        IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
        break;
    }

    return STATUS_PENDING;
}

/* Return the socket object for ths request only if it is a connected or
   stream type. */
NTSTATUS
NTAPI
AfdStreamSocketConnect(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                       PIO_STACK_LOCATION IrpSp) {
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PAFD_CONNECT_INFO ConnectReq;
    AFD_DbgPrint(MID_TRACE,("Called on %p\n", FCB));

    UNREFERENCED_PARAMETER(DeviceObject);

    if( !SocketAcquireStateLock( FCB ) ) return LostSocket( Irp );
    if( !(ConnectReq = LockRequest( Irp, IrpSp, FALSE, NULL )) )
        return UnlockAndMaybeComplete( FCB, STATUS_NO_MEMORY, Irp,
                                       0 );

    if (IrpSp->Parameters.DeviceIoControl.InputBufferLength <
        FIELD_OFFSET(AFD_CONNECT_INFO, RemoteAddress) ||
        !AfdTransportAddressFits(&ConnectReq->RemoteAddress,
                                 IrpSp->Parameters.DeviceIoControl.InputBufferLength -
                                 FIELD_OFFSET(AFD_CONNECT_INFO, RemoteAddress)))
        return UnlockAndMaybeComplete( FCB, STATUS_INVALID_PARAMETER, Irp,
                                       0 );

    AFD_DbgPrint(MID_TRACE,("Connect request:\n"));
#if 0
    OskitDumpBuffer
        ( (PCHAR)ConnectReq,
          IrpSp->Parameters.DeviceIoControl.InputBufferLength );
#endif

   if( FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS )
   {
        if (FCB->RemoteAddress)
        {
            ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
            FCB->RemoteAddress = NULL;
        }
        FCB->ConnectedSourceAddress = 0;
        RtlZeroMemory(FCB->ConnectedSource6, sizeof(FCB->ConnectedSource6));
        FCB->ConnectedSourceScope = 0;

        if (AfdIsUnspecifiedIpAddress(&ConnectReq->RemoteAddress))
            return UnlockAndMaybeComplete( FCB, STATUS_SUCCESS, Irp, 0 );

        FCB->RemoteAddress =
            TaCopyTransportAddress( &ConnectReq->RemoteAddress );

        if( !FCB->RemoteAddress )
        {
            Status = STATUS_NO_MEMORY;
        }
        else
        {
            AfdRouteSourceAddress(FCB, FCB->RemoteAddress);
            Status = STATUS_SUCCESS;
        }

        return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
   }

    switch(FCB->SharedData.State)
    {
    case SOCKET_STATE_CONNECTED:
        Status = STATUS_CONNECTION_ACTIVE;
        break;

    case SOCKET_STATE_CONNECTING:
        Status = STATUS_ADDRESS_ALREADY_ASSOCIATED;
        break;

    case SOCKET_STATE_CREATED:
        if (FCB->LocalAddress)
        {
            ExFreePoolWithTag(FCB->LocalAddress, TAG_AFD_TRANSPORT_ADDRESS);
        }

        FCB->LocalAddress =
            TaBuildNullTransportAddress( ConnectReq->RemoteAddress.Address[0].AddressType );

        if( FCB->LocalAddress ) {
            Status = WarmSocketForBind( FCB, AFD_SHARE_WILDCARD, NULL );

            if( NT_SUCCESS(Status) )
                FCB->SharedData.State = SOCKET_STATE_BOUND;
            else
                return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
        } else
            return UnlockAndMaybeComplete
                ( FCB, STATUS_NO_MEMORY, Irp, 0 );

    /* Drop through to SOCKET_STATE_BOUND */

    case SOCKET_STATE_BOUND:
        if (FCB->RemoteAddress)
        {
            ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
        }

        FCB->RemoteAddress =
            TaCopyTransportAddress( &ConnectReq->RemoteAddress );

        if( !FCB->RemoteAddress ) {
            Status = STATUS_NO_MEMORY;
            break;
        }

        Status = WarmSocketForConnection( FCB, TRUE );

        if( !NT_SUCCESS(Status) )
            break;

        if (FCB->ConnectReturnInfo)
        {
            ExFreePoolWithTag(FCB->ConnectReturnInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
        }

        Status = TdiBuildConnectionInfo
            ( &FCB->ConnectReturnInfo,
              &ConnectReq->RemoteAddress );

        if( NT_SUCCESS(Status) )
        {
            if (FCB->ConnectCallInfo)
            {
                ExFreePoolWithTag(FCB->ConnectCallInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
            }

            Status = TdiBuildConnectionInfo(&FCB->ConnectCallInfo,
                                              &ConnectReq->RemoteAddress);
        }
        else break;


        if( NT_SUCCESS(Status) ) {
            FCB->ConnectCallInfo->UserData = FCB->ConnectData;
            FCB->ConnectCallInfo->UserDataLength = FCB->ConnectDataSize;
            FCB->ConnectCallInfo->Options = FCB->ConnectOptions;
            FCB->ConnectCallInfo->OptionsLength = FCB->ConnectOptionsSize;

            FCB->SharedData.State = SOCKET_STATE_CONNECTING;

            AFD_DbgPrint(MID_TRACE,("Queueing IRP %p\n", Irp));
            Status = StreamSocketStartConnect(FCB, Irp, FUNCTION_CONNECT);

            SocketStateUnlock(FCB);

            return Status;
        }
        break;

    default:
        AFD_DbgPrint(MIN_TRACE,("Inappropriate socket state %u for connect\n",
                                FCB->SharedData.State));
        break;
    }

    return UnlockAndMaybeComplete(FCB, Status, Irp, 0);
}

/* Return the socket object for ths request only if it is a connected or stream type. */
NTSTATUS
NTAPI
AfdStreamSocketSuperConnect(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp,
    PIO_STACK_LOCATION IrpSp)
{
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    PFILE_OBJECT FileObject = IrpSp->FileObject;
    PAFD_FCB FCB = FileObject->FsContext;
    PAFD_SUPER_CONNECT_INFO ConnectReq;
    KPROCESSOR_MODE LockMode;
    UINT BufferSize = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    AFD_DbgPrint(MID_TRACE,("Called on %p\n", FCB));

    UNREFERENCED_PARAMETER(DeviceObject);

    if (!SocketAcquireStateLock(FCB))
        return LostSocket(Irp);

    ConnectReq = LockRequest(Irp, IrpSp, FALSE, &LockMode);
    if (!ConnectReq)
        return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

    if (IrpSp->Parameters.DeviceIoControl.InputBufferLength <
        FIELD_OFFSET(AFD_SUPER_CONNECT_INFO, RemoteAddress) ||
        !AfdTransportAddressFits(&ConnectReq->RemoteAddress,
                                 IrpSp->Parameters.DeviceIoControl.InputBufferLength -
                                 FIELD_OFFSET(AFD_SUPER_CONNECT_INFO, RemoteAddress)))
        return UnlockAndMaybeComplete(FCB, STATUS_INVALID_PARAMETER, Irp, 0);

    AFD_DbgPrint(MID_TRACE,("Connect request:\n"));
#if DBG
    OskitDumpBuffer((PCHAR)ConnectReq,
                    IrpSp->Parameters.DeviceIoControl.InputBufferLength);
#endif

    if (FCB->OnConnectSendBuffer)
    {
        ExFreePoolWithTag(FCB->OnConnectSendBuffer, TAG_AFD_SUPER_CONNECT_BUFFER);
        FCB->OnConnectSendBuffer = NULL;
        FCB->OnConnectSendBufferSize = 0;
    }

    if (Irp->UserBuffer)
    {
         NTSTATUS CopyStatus = STATUS_SUCCESS;

         FCB->OnConnectSendBufferSize = BufferSize;
         FCB->OnConnectSendBuffer = ExAllocatePoolWithTag(PagedPool,
                                                        BufferSize,
                                                        TAG_AFD_SUPER_CONNECT_BUFFER);

         if (!FCB->OnConnectSendBuffer)
             return UnlockAndMaybeComplete(FCB, STATUS_NO_MEMORY, Irp, 0);

         CopyStatus = AfdCopyFromCaller(Irp, FCB->OnConnectSendBuffer, BufferSize);
         if (!NT_SUCCESS(CopyStatus))
         {
             ExFreePoolWithTag(FCB->OnConnectSendBuffer, TAG_AFD_SUPER_CONNECT_BUFFER);
             FCB->OnConnectSendBuffer = NULL;
             FCB->OnConnectSendBufferSize = 0;
             return UnlockAndMaybeComplete(FCB, CopyStatus, Irp, 0);
         }
    }

    if (FCB->Flags & AFD_ENDPOINT_CONNECTIONLESS)
    {
        AFD_DbgPrint(MIN_TRACE,("Cannot call IOCTL_CONNECTEX on connectionless socket\n",
                                 FCB->SharedData.State));
         if (FCB->RemoteAddress)
         {
             ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
         }

         FCB->RemoteAddress =
             TaCopyTransportAddress(&ConnectReq->RemoteAddress);

         if(!FCB->RemoteAddress)
             Status = STATUS_NO_MEMORY;
         else
             Status = STATUS_SUCCESS;

         return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
    }

    switch (FCB->SharedData.State)
    {
    case SOCKET_STATE_CONNECTED:
        Status = STATUS_SUCCESS;
        break;

    case SOCKET_STATE_CONNECTING:
        return LeaveIrpUntilLater( FCB, Irp, FUNCTION_CONNECTEX );

    case SOCKET_STATE_BOUND:
        if (FCB->RemoteAddress)
        {
            ExFreePoolWithTag(FCB->RemoteAddress, TAG_AFD_TRANSPORT_ADDRESS);
        }

        FCB->RemoteAddress =
            TaCopyTransportAddress(&ConnectReq->RemoteAddress);
        if (!FCB->RemoteAddress)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }

        Status = WarmSocketForConnection(FCB, TRUE);
        if (!NT_SUCCESS(Status))
            break;

        if (FCB->ConnectReturnInfo)
        {
            ExFreePoolWithTag(FCB->ConnectReturnInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
        }

        Status = TdiBuildConnectionInfo(&FCB->ConnectReturnInfo,
                                        &ConnectReq->RemoteAddress);
        if (!NT_SUCCESS(Status))
            break;

        if (FCB->ConnectCallInfo)
        {
            ExFreePoolWithTag(FCB->ConnectCallInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
        }

        Status = TdiBuildConnectionInfo(&FCB->ConnectCallInfo,
                                        &ConnectReq->RemoteAddress);


        if (!NT_SUCCESS(Status))
            break;

        FCB->ConnectCallInfo->UserData = FCB->ConnectData ?  FCB->ConnectData : FCB->OnConnectSendBuffer;
        FCB->ConnectCallInfo->UserDataLength = FCB->ConnectData ?  FCB->ConnectDataSize : FCB->OnConnectSendBufferSize;
        FCB->ConnectCallInfo->Options = FCB->ConnectOptions;
        FCB->ConnectCallInfo->OptionsLength = FCB->ConnectOptionsSize;
        FCB->SharedData.State = SOCKET_STATE_CONNECTING;

        AFD_DbgPrint(MID_TRACE,("Queueing IRP %p\n", Irp));
        Status = StreamSocketStartConnect(FCB, Irp, FUNCTION_CONNECTEX);

        SocketStateUnlock(FCB);

        return Status;

    default:
        AFD_DbgPrint(MIN_TRACE,("Inappropriate socket state %u for connect\n",
                                FCB->SharedData.State));
        break;
    }

    return UnlockAndMaybeComplete( FCB, Status, Irp, 0 );
}
