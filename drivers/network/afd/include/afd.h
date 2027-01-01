/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/net/afd/include/afd.h
 * PURPOSE:          Ancillary functions driver -- constants and structures
 * PROGRAMMER:       Art Yerkes (ayerkes@speakeasy.net)
 * UPDATE HISTORY:
 * 20040630 Created
 */

#ifndef _AFD_H
#define _AFD_H

#include <ntifs.h>
#include <ndk/obfuncs.h>
#include <ndk/obtypes.h>
#include <tdi.h>
#include <tdikrnl.h>
#include <tcpioctl.h>
#define _WINBASE_
#define _WINDOWS_H
#define _INC_WINDOWS
#include <windef.h>
#include <winsock2.h>
#include <afd/shared.h>
#include <pseh/pseh2.h>

#include "tdi_proto.h"
#include "tdiconn.h"
#include "debug.h"

#ifndef MIN
#define MIN(x,y) (((x)<(y))?(x):(y))
#endif

#define TL_INSTANCE 0
#define	IP_MIB_STATS_ID 1
#define	IP_MIB_ADDRTABLE_ENTRY_ID 0x102

#define TAG_AFD_DATA_BUFFER                'BdfA'
#define TAG_AFD_TRANSPORT_ADDRESS          'tdfA'
#define TAG_AFD_SOCKET_CONTEXT             'XdfA'
#define TAG_AFD_CONNECTION_COOKIE          'kcfA'
#define TAG_AFD_DISCONNECT_REG             'rdfA'
#define TAG_AFD_CONNECT_DATA               'cdfA'
#define TAG_AFD_DISCONNECT_DATA            'ddfA'

#define TAG_AFD_CONNECT_OPTIONS            'ocfA'
#define TAG_AFD_DISCONNECT_OPTIONS         'odfA'
#define TAG_AFD_SUPER_CONNECT_BUFFER       'sdfA'
#define TAG_AFD_ACCEPT_QUEUE               'qafA'
#define TAG_AFD_POLL_HANDLE                'hpfA'
#define TAG_AFD_FCB                        'cffA'
#define TAG_AFD_ACTIVE_POLL                'pafA'
#define TAG_AFD_EA_INFO                    'aefA'
#define TAG_AFD_STORED_DATAGRAM            'gsfA'
#define TAG_AFD_SNMP_ADDRESS_INFO          'asfA'
#define TAG_AFD_TDI_CONNECTION_INFORMATION 'cTfA'
#define TAG_AFD_WSA_BUFFER                 'bWfA'
#define TAG_AFD_TDI_IRP_CONTEXT            'iTfA'

static __inline BOOLEAN
AfdIs32bitIoctl(PIRP Irp)
{
#ifdef _WIN64
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    return (IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL ||
            IrpSp->MajorFunction == IRP_MJ_INTERNAL_DEVICE_CONTROL) && IoIs32bitProcess(Irp);
#else
    UNREFERENCED_PARAMETER(Irp);
    return FALSE;
#endif
}

static __inline BOOLEAN
AfdIs32bitCaller(KPROCESSOR_MODE Mode)
{
#ifdef _WIN64
    return Mode != KernelMode && IoIs32bitProcess(NULL);
#else
    UNREFERENCED_PARAMETER(Mode);
    return FALSE;
#endif
}

typedef struct IPADDR_ENTRY {
	ULONG  Addr;
	ULONG  Index;
	ULONG  Mask;
	ULONG  BcastAddr;
	ULONG  ReasmSize;
	USHORT Context;
	USHORT Pad;
} IPADDR_ENTRY, *PIPADDR_ENTRY;

#define DN2H(dw) \
    ((((dw) & 0xFF000000L) >> 24) | \
	 (((dw) & 0x00FF0000L) >> 8) | \
	 (((dw) & 0x0000FF00L) << 8) | \
	 (((dw) & 0x000000FFL) << 24))

#define SOCKET_STATE_INVALID_TRANSITION ((DWORD)-1)
#define SOCKET_STATE_CREATED            0
#define SOCKET_STATE_BOUND              1
#define SOCKET_STATE_CONNECTING         2
#define SOCKET_STATE_CONNECTED          3
#define SOCKET_STATE_LISTENING          4
#define SOCKET_STATE_MASK               0x0000ffff
#define SOCKET_STATE_EOF_READ           0x20000000
#define SOCKET_STATE_LOCKED             0x40000000
#define SOCKET_STATE_NEW                0x80000000
#define SOCKET_STATE_CLOSED             0x00000100

#define FUNCTION_CONNECT                0
#define FUNCTION_RECV                   1
#define FUNCTION_SEND                   2
#define FUNCTION_PREACCEPT              3
#define FUNCTION_ACCEPT                 4
#define FUNCTION_DISCONNECT             5
#define FUNCTION_CLOSE                  6
#define FUNCTION_CONNECTEX              7
#define FUNCTION_RECV_OOB               8
#define FUNCTION_ADDRESS_LIST_CHANGE    9
#define MAX_FUNCTIONS                   10

#define AFD_OOB_BUFFER_SIZE             64

#define IN_FLIGHT_REQUESTS              5

#define EXTRA_LOCK_BUFFERS              5 /* Number of extra buffers needed
					   * for ancillary data on packet
					   * requests. */

#define AFD_RECV_CONTROL_SIZE           256

#define AFD_HANDLES(Irp) ((PAFD_HANDLE)(Irp)->Tail.Overlay.DriverContext[1])
#define SET_AFD_HANDLES(Irp,y) ((Irp)->Tail.Overlay.DriverContext[1] = (y))

typedef struct _AFD_HANDLE32 {
    ULONG Handle;
    ULONG Events;
    NTSTATUS Status;
} AFD_HANDLE32, *PAFD_HANDLE32;

typedef struct _AFD_POLL_INFO32 {
    LARGE_INTEGER Timeout;
    ULONG HandleCount;
    ULONG Exclusive;
    AFD_HANDLE32 Handles[1];
} AFD_POLL_INFO32, *PAFD_POLL_INFO32;

typedef struct _AFD_ACCEPT_DATA32 {
    ULONG UseSAN;
    ULONG SequenceNumber;
    ULONG ListenHandle;
} AFD_ACCEPT_DATA32, *PAFD_ACCEPT_DATA32;

typedef struct _AFD_SUPER_ACCEPT_INFO32 {
    ULONG AcceptHandle;
    ULONG ReceiveDataLength;
    ULONG LocalAddressLength;
    ULONG RemoteAddressLength;
} AFD_SUPER_ACCEPT_INFO32, *PAFD_SUPER_ACCEPT_INFO32;

typedef struct _AFD_EVENT_SELECT_INFO32 {
    ULONG EventObject;
    ULONG Events;
} AFD_EVENT_SELECT_INFO32, *PAFD_EVENT_SELECT_INFO32;

typedef struct _AFD_ENUM_NETWORK_EVENTS_INFO32 {
    ULONG Event;
    ULONG PollEvents;
    NTSTATUS EventStatus[AFD_MAX_EVENTS];
} AFD_ENUM_NETWORK_EVENTS_INFO32, *PAFD_ENUM_NETWORK_EVENTS_INFO32;

typedef struct _AFD_TDI_HANDLE_DATA32 {
    ULONG TdiAddressHandle;
    ULONG TdiConnectionHandle;
} AFD_TDI_HANDLE_DATA32, *PAFD_TDI_HANDLE_DATA32;

C_ASSERT(FIELD_OFFSET(AFD_POLL_INFO, Handles) == 16);
C_ASSERT(FIELD_OFFSET(AFD_POLL_INFO32, Handles) == 16);
C_ASSERT(sizeof(AFD_HANDLE32) == 12);
C_ASSERT(sizeof(AFD_ACCEPT_DATA32) == 12);
C_ASSERT(sizeof(AFD_SUPER_ACCEPT_INFO32) == 16);
C_ASSERT(sizeof(AFD_EVENT_SELECT_INFO32) == 8);
C_ASSERT(FIELD_OFFSET(AFD_ENUM_NETWORK_EVENTS_INFO32, EventStatus) == 8);
C_ASSERT(sizeof(AFD_TDI_HANDLE_DATA32) == 8);

typedef struct _AFD_MAPBUF {
    PVOID BufferAddress;
    PMDL  Mdl;
} AFD_MAPBUF, *PAFD_MAPBUF;

typedef struct _AFD_DEVICE_EXTENSION {
    PDEVICE_OBJECT DeviceObject;
    LIST_ENTRY Polls;
    KSPIN_LOCK Lock;
} AFD_DEVICE_EXTENSION, *PAFD_DEVICE_EXTENSION;

extern ULONG AfdReceiveWindowSize;
extern ULONG AfdReportedReceiveWindowSize;

typedef struct _AFD_ACTIVE_POLL {
    LIST_ENTRY ListEntry;
    PIRP Irp;
    KDPC TimeoutDpc;
    KTIMER Timer;
    PKEVENT EventObject;
    LONG References;
    BOOLEAN Exclusive;
    BOOLEAN Active;
} AFD_ACTIVE_POLL, *PAFD_ACTIVE_POLL;

typedef struct _IRP_LIST {
    LIST_ENTRY ListEntry;
    PIRP Irp;
} IRP_LIST, *PIRP_LIST;

/* What a connection endpoint is told to hand back with every indication it
   makes. It is not the socket itself, because a connection is pre-opened by a
   listener and only later handed to the socket that accepted it, and an
   endpoint's context cannot be changed once it is open. The cookie can be
   re-pointed instead.

   What the endpoint is actually given is the id below, never this address.
   Ids come from one counter and are never reused, so an indication that
   outlived the connection it was about matches no entry in the list and is
   dropped. An address would not do: the block is freed as soon as its
   connection is dropped, and the next cookie has the same size and tag, so
   whatever is allocated in its place would answer for a reset that was
   never about it. The address therefore stays inside this driver. */
struct _AFD_FCB;

typedef struct _AFD_CONNECTION_COOKIE {
    LIST_ENTRY ListEntry;
    struct _AFD_FCB *Fcb;
    ULONG_PTR Id;
} AFD_CONNECTION_COOKIE, *PAFD_CONNECTION_COOKIE;

extern LIST_ENTRY AfdConnectionCookieList;
extern KSPIN_LOCK AfdConnectionCookieLock;
extern ULONG_PTR AfdConnectionCookieNextId;
extern BOOLEAN AfdConnectionCookieIdWrapped;

/* The disconnect registration made on an address file, and how long it has
   to stay made.

   The registration is a property of the ADDRESS FILE, but the endpoints it
   covers outlive the handle that created it: an accepted socket never binds,
   so the only registration that covers it is the one the listener made, and
   closing the listening handle must not stop a connection taken from it
   being told about a reset. So the registration is refcounted and the
   deregistration runs when the last user drops it, rather than when the
   binding endpoint happens to be torn down.

   Who owns a reference: the endpoint that bound the address file owns the
   first one, and every connection endpoint associated with that address file
   owns one more, taken where the association is made. Who releases one: the
   binding endpoint releases its own when it runs down, and each connection
   releases its own where it is disassociated. The reference travels with the
   connection when a queued connection is handed to the socket that accepts
   it, because the whole object is copied across; it is moved, not copied, so
   no extra reference is taken and none is released for the queue entry.

   The registration holds its own reference on the address file object. That
   is what lets the last release still call into the transport to clear the
   handler: without it the object could already be gone by the time the last
   connection is torn down. */
typedef struct _AFD_DISCONNECT_REG {
    PFILE_OBJECT AddressFile;
    LONG RefCount;
} AFD_DISCONNECT_REG, *PAFD_DISCONNECT_REG;

typedef struct _AFD_TDI_OBJECT {
    PFILE_OBJECT Object;
    HANDLE Handle;
    PAFD_CONNECTION_COOKIE Cookie;
    PAFD_DISCONNECT_REG DisconnectReg;
} AFD_TDI_OBJECT, *PAFD_TDI_OBJECT;

typedef struct _AFD_TDI_OBJECT_QELT {
    LIST_ENTRY ListEntry;
    UINT Seq;
    PTDI_CONNECTION_INFORMATION ConnInfo;
    AFD_TDI_OBJECT Object;
} AFD_TDI_OBJECT_QELT, *PAFD_TDI_OBJECT_QELT;

typedef struct _AFD_IN_FLIGHT_REQUEST {
    PIRP InFlightRequest;
    PTDI_CONNECTION_INFORMATION ConnectionCallInfo;
    PTDI_CONNECTION_INFORMATION ConnectionReturnInfo;
} AFD_IN_FLIGHT_REQUEST, *PAFD_IN_FLIGHT_REQUEST;

typedef struct _AFD_DATA_WINDOW {
    PCHAR Window;
    UINT BytesUsed, Size, Content;
} AFD_DATA_WINDOW, *PAFD_DATA_WINDOW;

typedef struct _AFD_STORED_DATAGRAM {
    LIST_ENTRY ListEntry;
    NTSTATUS Status;
    UINT Len;
    PTRANSPORT_ADDRESS Address;
    PVOID Control;
    UINT ControlLen;
    CHAR Buffer[1];
} AFD_STORED_DATAGRAM, *PAFD_STORED_DATAGRAM;

/* A connected endpoint whose handle has gone, but whose graceful
   disconnect has not finished, stays alive so that the data already
   accepted still reaches the peer. How long that takes is the peer's
   decision, and a peer that never reads would otherwise hold the
   endpoint for ever, so two bounds limit what one can cost: how many may
   be waiting at once, and how long any one of them may wait.

   Neither bound has a documented Windows equivalent. They are ours, a
   limit on what this driver will hold, not an attempt to reproduce a
   behaviour, and nothing should be inferred from them about what Windows
   does. Both are set far above what an ordinary workload reaches: a
   transfer that drains in seconds never meets them. An endpoint that
   does meet one is aborted, which is where the transport's own
   retransmission limit would have left it in any case.

   Both can be set under the service's Parameters key, as
   MaxOrphanedEndpoints and OrphanLifetimeSeconds. */
#define AFD_MAX_ORPHANED_ENDPOINTS   4096
#define AFD_ORPHAN_LIFETIME_SECONDS  600

typedef struct _AFD_FCB {
    SOCK_SHARED_INFO SharedData;
    BOOLEAN Locked, Critical, NonBlocking, OobInline, TdiReceiveClosed, SendClosed;
    BOOLEAN ReceiveShutdown;
    BOOLEAN ReceiveRepostActive, ReceiveRepostPending;
    BOOLEAN SendStartActive, SendStartPending;
    BOOLEAN CleanedUp;
    UINT OobLength;
    UCHAR OobData[AFD_OOB_BUFFER_SIZE];
    UINT SendUrgentEnd;
    UINT Flags, GroupID, GroupType;
    KIRQL OldIrql;
    PVOID CurrentThread;
    PFILE_OBJECT FileObject;
    PAFD_DEVICE_EXTENSION DeviceExt;
    BOOLEAN DelayedAccept;
    UINT ConnSeq;
    USHORT DisconnectFlags;
    BOOLEAN DisconnectPending;
    LARGE_INTEGER DisconnectTimeout;
    PTRANSPORT_ADDRESS LocalAddress, RemoteAddress;
    ULONG ConnectedSourceAddress;
    USHORT ConnectedSource6[8];
    ULONG ConnectedSourceScope;
    PTDI_CONNECTION_INFORMATION AddressFrom, ConnectCallInfo, ConnectReturnInfo;
    PVOID RecvControl;
    PVOID SendDatagramBuffer;
    AFD_TDI_OBJECT AddressFile, Connection;
    AFD_IN_FLIGHT_REQUEST ConnectIrp, ListenIrp, ReceiveIrp, SendIrp, DisconnectIrp;
    PIO_WORKITEM ReceiveWorkItem;
    AFD_DATA_WINDOW Send, Recv;
    UINT ReceiveWindowAllocationSize, PendingReceiveWindowSize, ReportedReceiveWindowSize;
    KMUTEX Mutex;
    /* Held by a disconnect indication while it works, and waited on before
       this block is freed, because an indication is delivered from a work
       item and can still be in flight when the socket goes. */
    EX_RUNDOWN_REF DisconnectRundown;
    PKEVENT TdiRundownEvent;
    PKEVENT EventSelect;
    DWORD EventSelectTriggers;
    DWORD EventSelectDisabled;
    UNICODE_STRING TdiDeviceName;
    PVOID Context;
    DWORD PollState;
    NTSTATUS PollStatus[FD_MAX_EVENTS];
    NTSTATUS LastReceiveStatus;
    UINT ContextSize;
    PVOID ConnectData;
    UINT FilledConnectData;
    UINT ConnectDataSize;
    PVOID DisconnectData;
    UINT FilledDisconnectData;
    UINT DisconnectDataSize;
    PVOID ConnectOptions;
    UINT FilledConnectOptions;
    UINT ConnectOptionsSize;
    PVOID DisconnectOptions;
    UINT FilledDisconnectOptions;
    UINT DisconnectOptionsSize;
    PVOID OnConnectSendBuffer;
    UINT OnConnectSendBufferSize;
    LIST_ENTRY PendingIrpList[MAX_FUNCTIONS];
    LIST_ENTRY DatagramList;
    LIST_ENTRY PendingConnections;
    LIST_ENTRY AddressListChangeEntry;
    BOOLEAN Orphaned;
    BOOLEAN OrphanExpired;
    LONG OrphanTeardownQueued;
    LIST_ENTRY OrphanEntry;
    KTIMER OrphanTimer;
    KDPC OrphanDpc;
    PIO_WORKITEM OrphanWorkItem;
} AFD_FCB, *PAFD_FCB;

/* bind.c */

NTSTATUS WarmSocketForBind( PAFD_FCB FCB, ULONG ShareType, PHANDLE UserHandle );
PAFD_DISCONNECT_REG AfdCreateDisconnectReg( PFILE_OBJECT AddressFile );
VOID AfdReferenceDisconnectReg( PAFD_DISCONNECT_REG Reg );
VOID AfdReleaseDisconnectReg( PAFD_DISCONNECT_REG Reg );
NTSTATUS NTAPI
AfdBindSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
	      PIO_STACK_LOCATION IrpSp);

/* connect.c */

NTSTATUS MakeSocketIntoConnection( PAFD_FCB FCB );
VOID AfdCloseConnection( PAFD_FCB FCB );
VOID AfdFreeConnectionCookie( PAFD_TDI_OBJECT Connection );
NTSTATUS WarmSocketForConnection( PAFD_FCB FCB, BOOLEAN FcbOwnsConnection );
NTSTATUS NTAPI
AfdStreamSocketConnect(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                       PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdStreamSocketSuperConnect(PDEVICE_OBJECT DeviceObject, PIRP Irp,
		                    PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdGetConnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
	          PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdSetConnectData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                  PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdSetConnectDataSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                      PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdGetConnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
	             PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdSetConnectOptions(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                     PIO_STACK_LOCATION IrpSp);
NTSTATUS NTAPI
AfdSetConnectOptionsSize(PDEVICE_OBJECT DeviceObject, PIRP Irp,
                         PIO_STACK_LOCATION IrpSp);

/* context.c */

NTSTATUS NTAPI
AfdGetContext( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	       PIO_STACK_LOCATION IrpSp );
NTSTATUS NTAPI
AfdGetContextSize( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	           PIO_STACK_LOCATION IrpSp );
NTSTATUS NTAPI
AfdSetContext( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	       PIO_STACK_LOCATION IrpSp );

/* info.c */

NTSTATUS NTAPI
AfdGetInfo( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	    PIO_STACK_LOCATION IrpSp );

NTSTATUS NTAPI
AfdSetInfo( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	    PIO_STACK_LOCATION IrpSp );

BOOLEAN
AfdTryApplyPendingReceiveWindow(PAFD_FCB FCB);

NTSTATUS
AfdRearmDatagram(PAFD_FCB FCB);

NTSTATUS NTAPI
AfdGetSockName( PDEVICE_OBJECT DeviceObject, PIRP Irp,
                PIO_STACK_LOCATION IrpSp );

NTSTATUS NTAPI
AfdGetPeerName( PDEVICE_OBJECT DeviceObject, PIRP Irp,
                PIO_STACK_LOCATION IrpSp );

/* listen.c */
NTSTATUS AfdSuperAccept( PDEVICE_OBJECT DeviceObject, PIRP Irp,
                         PIO_STACK_LOCATION IrpSp );
VOID AfdFreeQueuedConnection( PAFD_TDI_OBJECT_QELT Qelt );
VOID AfdSuperAcceptRelease( PIRP Irp );
VOID AfdCompleteAcceptData( PIRP Irp, NTSTATUS Status, ULONG_PTR Information );
NTSTATUS AfdWaitForListen( PDEVICE_OBJECT DeviceObject, PIRP Irp,
			   PIO_STACK_LOCATION IrpSp );

NTSTATUS AfdListenSocket(PDEVICE_OBJECT DeviceObject, PIRP Irp,
			 PIO_STACK_LOCATION IrpSp);

NTSTATUS AfdAccept( PDEVICE_OBJECT DeviceObject, PIRP Irp,
		    PIO_STACK_LOCATION IrpSp );

NTSTATUS AfdDeferAccept( PDEVICE_OBJECT DeviceObject, PIRP Irp,
                         PIO_STACK_LOCATION IrpSp );

/* lock.c */

PAFD_WSABUF LockBuffers( PAFD_WSABUF Buf, UINT Count,
                        PVOID AddressBuf, PINT AddressLen,
                        BOOLEAN Write, BOOLEAN LockAddress,
                        KPROCESSOR_MODE LockMode, BOOLEAN Is32Bit );
VOID UnlockBuffers( PAFD_WSABUF Buf, UINT Count, BOOL Address );
BOOLEAN AfdTransportAddressFits(PTRANSPORT_ADDRESS Address, ULONG Available);
BOOLEAN AfdIsRecvMsgRequest(PIRP Irp, PIO_STACK_LOCATION IrpSp);
BOOLEAN AfdLockMessageBuffers(PAFD_WSABUF Buf, UINT Count, PAFD_RECV_MSG_INFO Message, KPROCESSOR_MODE LockMode);
BOOLEAN SocketAcquireStateLock( PAFD_FCB FCB );
NTSTATUS NTAPI UnlockAndMaybeComplete
( PAFD_FCB FCB, NTSTATUS Status, PIRP Irp,
  UINT Information );
VOID SocketStateUnlock( PAFD_FCB FCB );
VOID AfdSignalTdiRundown(PAFD_FCB FCB);
NTSTATUS LostSocket( PIRP Irp );
PAFD_HANDLE LockHandles( PAFD_HANDLE HandleArray, UINT HandleCount, PDEVICE_OBJECT DeviceObject, KPROCESSOR_MODE RequestorMode );
VOID UnlockHandles( PAFD_HANDLE HandleArray, UINT HandleCount );
PVOID LockRequest( PIRP Irp, PIO_STACK_LOCATION IrpSp, BOOLEAN Output, KPROCESSOR_MODE *LockMode );
VOID UnlockRequest( PIRP Irp, PIO_STACK_LOCATION IrpSp );
NTSTATUS AfdCopyToCaller( PIRP Irp, const VOID *Source, ULONG Length );
NTSTATUS AfdCopyFromCaller( PIRP Irp, PVOID Destination, ULONG Length );
NTSTATUS AfdCopyToCallerAndComplete( PAFD_FCB FCB, PIRP Irp, const VOID *Source, ULONG Length );
PVOID GetLockedData( PIRP Irp, PIO_STACK_LOCATION IrpSp );
BOOLEAN AfdCaptureRecvRequest(PVOID InputBuffer, ULONG InputBufferLength, KPROCESSOR_MODE Mode, BOOLEAN Is32Bit, PAFD_RECV_INFO Request);
VOID AfdReadUserWsaBuf(PAFD_WSABUF Array, UINT Index, KPROCESSOR_MODE Mode, BOOLEAN Is32Bit, PAFD_WSABUF Buffer);
NTSTATUS LeaveIrpUntilLater( PAFD_FCB FCB, PIRP Irp, UINT Function );
NTSTATUS QueueUserModeIrp(PAFD_FCB FCB, PIRP Irp, UINT Function);

/* main.c */

VOID OskitDumpBuffer( PCHAR Buffer, UINT Len );
VOID DestroySocket( PAFD_FCB FCB );
DRIVER_CANCEL AfdCancelHandler;
VOID RetryDisconnectCompletion(PAFD_FCB FCB);
BOOLEAN AfdOrphanEndpoint(PAFD_FCB FCB, PFILE_OBJECT FileObject);
VOID AfdInitializeOrphans(VOID);
VOID AfdReadOrphanParameters(VOID);

extern ULONG AfdMaxOrphanedEndpoints;
extern ULONG AfdOrphanLifetimeSeconds;
extern ULONG AfdOrphanCountCapHits;
extern ULONG AfdOrphanLifetimeCapHits;
BOOLEAN CheckUnlockExtraBuffers(PIO_STACK_LOCATION IrpSp);
VOID CleanupPendingIrp(PIRP Irp, PIO_STACK_LOCATION IrpSp, PAFD_ACTIVE_POLL Poll);

/* read.c */

IO_COMPLETION_ROUTINE ReceiveComplete;
VOID AfdSatisfyAcceptData( PAFD_FCB FCB );

IO_COMPLETION_ROUTINE PacketSocketRecvComplete;

NTSTATUS NTAPI
AfdConnectedSocketReadData(PDEVICE_OBJECT DeviceObject, PIRP Irp, PIO_STACK_LOCATION IrpSp, BOOLEAN Short);
BOOLEAN
AfdFastConnectedSocketReadData(PFILE_OBJECT FileObject, PVOID InputBuffer, ULONG InputBufferLength, PIO_STATUS_BLOCK IoStatus);
NTSTATUS NTAPI
AfdPacketSocketReadData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
			PIO_STACK_LOCATION IrpSp );

/* select.c */

NTSTATUS NTAPI
AfdSelect( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	   PIO_STACK_LOCATION IrpSp );
NTSTATUS NTAPI
AfdEventSelect( PDEVICE_OBJECT DeviceObject, PIRP Irp,
		PIO_STACK_LOCATION IrpSp );
NTSTATUS NTAPI
AfdEnumEvents( PDEVICE_OBJECT DeviceObject, PIRP Irp,
	       PIO_STACK_LOCATION IrpSp );
VOID PollReeval( PAFD_DEVICE_EXTENSION DeviceObject, PFILE_OBJECT FileObject );

/* Registered for TDI_EVENT_DISCONNECT so the transport can report a reset
   without a receive being posted to carry it. */
NTSTATUS
NTAPI
AfdDisconnectEvent(
    PVOID TdiEventContext,
    CONNECTION_CONTEXT ConnectionContext,
    LONG DisconnectDataLength,
    PVOID DisconnectData,
    LONG DisconnectInformationLength,
    PVOID DisconnectInformation,
    ULONG DisconnectFlags);
VOID KillSelectsForFCB( PAFD_DEVICE_EXTENSION DeviceExt,
                        PFILE_OBJECT FileObject, BOOLEAN ExclusiveOnly );
VOID ZeroEvents( PAFD_HANDLE HandleArray,
		 UINT HandleCount );
BOOLEAN SignalSocket(PAFD_ACTIVE_POLL Poll OPTIONAL, PIRP _Irp OPTIONAL, PAFD_POLL_INFO PollReq OPTIONAL, NTSTATUS Status, BOOLEAN CancelOwner);

/* write.c */

NTSTATUS NTAPI
AfdConnectedSocketWriteData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
			    PIO_STACK_LOCATION IrpSp, BOOLEAN Short);
NTSTATUS NTAPI
AfdPacketSocketWriteData(PDEVICE_OBJECT DeviceObject, PIRP Irp,
			 PIO_STACK_LOCATION IrpSp);

#endif /* _AFD_H */
