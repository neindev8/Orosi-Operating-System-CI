/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     NDIS 6 protocol that sends IPv4 TCP and UDP frames with a transmit
 *              checksum request, so the bytes on the wire can be checked
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#define NDIS60 1
#include <ntddk.h>
#include <ndis.h>
#include "txcsum_sender.h"

#define TXS_TAG         'sCxT'
#define TXS_MAX_BIND    8
#define TXS_MAX_FRAMES  64
#define TXS_FRAME_MAX   1514
#define TXS_ETH_HDR     14
#define TXS_IP_HDR      20

typedef struct _TXS_BINDING
{
    NDIS_HANDLE Handle;
    volatile LONG Running;
    BOOLEAN Open;
    NDIS_HANDLE BindContext;    /* held while an open is pending */
    NDIS_HANDLE UnbindContext;  /* held while a close is pending */
} TXS_BINDING;

static NDIS_HANDLE TxsProtocol;
static PDEVICE_OBJECT TxsDevice;
static NDIS_HANDLE TxsNblPool;
static TXS_BINDING TxsBindings[TXS_MAX_BIND];
static ULONG TxsBindingCount;
static FAST_MUTEX TxsLock;

/* One send request in flight; completion handler counts frames back */
static KEVENT TxsDone;
static volatile LONG TxsOutstanding;
static volatile LONG TxsCompleted;
static volatile LONG TxsFailed;
static volatile LONG TxsFirstStatus;
static volatile LONG TxsStragglers;     /* frames of a timed-out request still owned by the miniport */
static volatile LONG TxsGeneration;     /* request number; frames carry it in ProtocolReserved[2] */

static
USHORT
TxsFold(
    _In_ ULONG Sum)
{
    while (Sum >> 16)
        Sum = (Sum & 0xFFFF) + (Sum >> 16);
    return (USHORT)Sum;
}

static
ULONG
TxsSum(
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    ULONG Sum = 0;
    ULONG i;

    for (i = 0; i + 1 < Length; i += 2)
        Sum += ((ULONG)Data[i] << 8) | Data[i + 1];
    if (Length & 1)
        Sum += (ULONG)Data[Length - 1] << 8;
    return Sum;
}

static
VOID
TxsPut16(
    _Out_writes_bytes_(2) UCHAR *Where,
    _In_ USHORT Value)
{
    Where[0] = (UCHAR)(Value >> 8);
    Where[1] = (UCHAR)Value;
}

static
ULONG
TxsBuildFrame(
    _In_ const TXCSUM_SEND_REQUEST *Request,
    _In_ ULONG Index,
    _Out_writes_bytes_(TXS_FRAME_MAX) UCHAR *Frame)
{
    static const UCHAR Dst[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    static const UCHAR Src[6] = { 0x02, 0x00, 0x00, 0x00, 0xC5, 0x01 };
    const BOOLEAN V6 = (Request->Family == 6);
    const ULONG IpHeader = V6 ? 40 : TXS_IP_HDR;
    const ULONG L4Offset = TXS_ETH_HDR + IpHeader;
    const ULONG L4Header = (Request->Protocol == TXCSUM_PROTO_TCP) ? 20 : 8;
    const ULONG L4Length = L4Header + Request->PayloadLength;
    UCHAR *Ip = Frame + TXS_ETH_HDR;
    UCHAR *L4 = Frame + L4Offset;
    ULONG Sum, i;
    USHORT Field = 0;

    RtlZeroMemory(Frame, L4Offset + L4Length);
    RtlCopyMemory(Frame, Dst, 6);
    RtlCopyMemory(Frame + 6, Src, 6);
    TxsPut16(Frame + 12, V6 ? 0x86DD : 0x0800);

    if (V6)
    {
        Ip[0] = 0x60;
        TxsPut16(Ip + 4, (USHORT)L4Length);
        Ip[6] = (UCHAR)Request->Protocol;
        Ip[7] = 64;
        Ip[8] = 0xFD; Ip[23] = 0x0F;        /* fd00::f */
        Ip[24] = 0xFD; Ip[39] = 0x02;       /* fd00::2 */
    }
    else
    {
        Ip[0] = 0x45;
        TxsPut16(Ip + 2, (USHORT)(TXS_IP_HDR + L4Length));
        TxsPut16(Ip + 4, (USHORT)(Request->Tag + Index));
        Ip[8] = 64;
        Ip[9] = (UCHAR)Request->Protocol;
        Ip[12] = 10; Ip[13] = 0; Ip[14] = 2; Ip[15] = 15;
        Ip[16] = 10; Ip[17] = 0; Ip[18] = 2; Ip[19] = 2;
        TxsPut16(Ip + 10, (USHORT)~TxsFold(TxsSum(Ip, TXS_IP_HDR)));
    }

    TxsPut16(L4, (USHORT)(40000 + Request->Tag));
    TxsPut16(L4 + 2, 9);
    if (Request->Protocol == TXCSUM_PROTO_TCP)
    {
        L4[4] = 0x12; L4[5] = 0x34; L4[6] = 0x56; L4[7] = (UCHAR)Index;
        L4[12] = 0x50;
        L4[13] = 0x18;
        TxsPut16(L4 + 14, 8192);
    }
    else
    {
        TxsPut16(L4 + 4, (USHORT)L4Length);
    }
    for (i = 0; i < Request->PayloadLength; i++)
        L4[L4Header + i] = (UCHAR)(i * 7 + Index);

    /* Pseudo header: both addresses, the L4 length and the protocol */
    Sum = (V6 ? TxsSum(Ip + 8, 32) : TxsSum(Ip + 12, 8)) + Request->Protocol + L4Length;
    if (Request->FieldMode == TXCSUM_FIELD_PSEUDO)
    {
        Field = TxsFold(Sum);
    }
    else if (Request->FieldMode == TXCSUM_FIELD_FINAL)
    {
        Field = (USHORT)~TxsFold(Sum + TxsSum(L4, L4Length));
        if (Request->Protocol == TXCSUM_PROTO_UDP && Field == 0)
            Field = 0xFFFF;
    }
    TxsPut16(L4 + ((Request->Protocol == TXCSUM_PROTO_TCP) ? 16 : 6), Field);
    return L4Offset + L4Length;
}


static
VOID
NTAPI
TxsSendComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG SendCompleteFlags)
{
    PNET_BUFFER_LIST List, Next;

    UNREFERENCED_PARAMETER(ProtocolBindingContext);
    UNREFERENCED_PARAMETER(SendCompleteFlags);

    for (List = NetBufferLists; List; List = Next)
    {
        PVOID Frame = List->ProtocolReserved[0];
        PMDL Mdl = List->ProtocolReserved[1];
        LONG Generation = (LONG)(LONG_PTR)List->ProtocolReserved[2];
        NDIS_STATUS Status = NET_BUFFER_LIST_STATUS(List);

        Next = NET_BUFFER_LIST_NEXT_NBL(List);
        NET_BUFFER_LIST_NEXT_NBL(List) = NULL;
        NdisFreeMdl(Mdl);
        ExFreePoolWithTag(Frame, TXS_TAG);
        NdisFreeNetBufferList(List);

        /* A frame of an abandoned request must not count toward the current one */
        if (Generation != TxsGeneration)
        {
            InterlockedDecrement(&TxsStragglers);
            continue;
        }
        if (Status != NDIS_STATUS_SUCCESS)
        {
            InterlockedCompareExchange(&TxsFirstStatus, Status, 0);
            InterlockedIncrement(&TxsFailed);
        }
        else
        {
            InterlockedIncrement(&TxsCompleted);
        }
        if (InterlockedDecrement(&TxsOutstanding) == 0)
            KeSetEvent(&TxsDone, IO_NO_INCREMENT, FALSE);
    }
}

static
NDIS_STATUS
TxsSend(
    _In_ TXS_BINDING *Binding,
    _In_ const TXCSUM_SEND_REQUEST *Request,
    _Out_ ULONG *InfoValue)
{
    PNET_BUFFER_LIST Chain = NULL, Tail = NULL;
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Info;
    ULONG Index;

    Info.Value = NULL;
    if (!(Request->Flags & TXCSUM_FLAG_NO_OFFLOAD))
    {
        if (Request->Family == 6)
            Info.Transmit.IsIPv6 = 1;
        else
            Info.Transmit.IsIPv4 = 1;
        Info.Transmit.IpHeaderChecksum = 0;
        if (Request->Protocol == TXCSUM_PROTO_TCP)
            Info.Transmit.TcpChecksum = 1;
        else
            Info.Transmit.UdpChecksum = 1;
        Info.Transmit.TcpHeaderOffset = (Request->Flags & TXCSUM_FLAG_OFFSET_ZERO) ? 0 :
                                        TXS_ETH_HDR + ((Request->Family == 6) ? 40 : TXS_IP_HDR);
    }
    *InfoValue = (ULONG)(ULONG_PTR)Info.Value;

    KeClearEvent(&TxsDone);
    InterlockedIncrement(&TxsGeneration);
    TxsOutstanding = (LONG)Request->Count;
    TxsCompleted = 0;
    TxsFailed = 0;
    TxsFirstStatus = 0;

    for (Index = 0; Index < Request->Count; Index++)
    {
        PUCHAR Frame = ExAllocatePoolWithTag(NonPagedPoolNx, TXS_FRAME_MAX, TXS_TAG);
        PMDL Mdl;
        PNET_BUFFER_LIST Nbl;
        ULONG Length;

        if (!Frame)
            break;
        Length = TxsBuildFrame(Request, Index, Frame);
        Mdl = NdisAllocateMdl(Binding->Handle, Frame, Length);
        if (!Mdl)
        {
            ExFreePoolWithTag(Frame, TXS_TAG);
            break;
        }
        Nbl = NdisAllocateNetBufferAndNetBufferList(TxsNblPool, 0, 0, Mdl, 0, Length);
        if (!Nbl)
        {
            NdisFreeMdl(Mdl);
            ExFreePoolWithTag(Frame, TXS_TAG);
            break;
        }
        Nbl->ProtocolReserved[0] = Frame;
        Nbl->ProtocolReserved[1] = Mdl;
        Nbl->ProtocolReserved[2] = (PVOID)(LONG_PTR)TxsGeneration;
        NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo) = Info.Value;
        if (Tail)
            NET_BUFFER_LIST_NEXT_NBL(Tail) = Nbl;
        else
            Chain = Nbl;
        Tail = Nbl;
    }

    if (Index != Request->Count)
    {
        /* Allocation failed: account for the frames that were never built */
        LONG Missing = (LONG)(Request->Count - Index);

        InterlockedCompareExchange(&TxsFirstStatus, NDIS_STATUS_RESOURCES, 0);
        InterlockedAdd(&TxsFailed, Missing);
        if (InterlockedAdd(&TxsOutstanding, -Missing) == 0 && !Chain)
        {
            KeSetEvent(&TxsDone, IO_NO_INCREMENT, FALSE);
            return NDIS_STATUS_RESOURCES;
        }
    }
    if (Chain)
        NdisSendNetBufferLists(Binding->Handle, Chain, NDIS_DEFAULT_PORT_NUMBER, 0);
    return NDIS_STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
TxsDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
TxsDispatchControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PTXCSUM_SEND_REQUEST Request = Irp->AssociatedIrp.SystemBuffer;
    PTXCSUM_SEND_RESULT Result = Irp->AssociatedIrp.SystemBuffer;
    TXCSUM_SEND_REQUEST Copy;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    ULONG Info = 0;
    LARGE_INTEGER Timeout;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Stack->Parameters.DeviceIoControl.IoControlCode != IOCTL_TXCSUM_SEND ||
        Stack->Parameters.DeviceIoControl.InputBufferLength < sizeof(Copy) ||
        Stack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(*Result))
        goto Done;
    Copy = *Request;
    if ((Copy.Protocol != TXCSUM_PROTO_TCP && Copy.Protocol != TXCSUM_PROTO_UDP) ||
        Copy.FieldMode > TXCSUM_FIELD_FINAL ||
        (Copy.Family != 0 && Copy.Family != 4 && Copy.Family != 6) ||
        Copy.PayloadLength > 1400 ||
        Copy.Count == 0 || Copy.Count > TXS_MAX_FRAMES)
        goto Done;

    ExAcquireFastMutex(&TxsLock);
    RtlZeroMemory(Result, sizeof(*Result));
    Result->BoundAdapters = TxsBindingCount;
    Result->Stragglers = (ULONG)TxsStragglers;
    if (TxsStragglers != 0)
    {
        /* An earlier request timed out and the miniport still owns some of its frames */
        Result->FirstStatus = NDIS_STATUS_RESET_IN_PROGRESS;
        Status = STATUS_SUCCESS;
        Info = sizeof(*Result);
    }
    else if (Copy.AdapterIndex >= TxsBindingCount || !TxsBindings[Copy.AdapterIndex].Open ||
        !InterlockedCompareExchange(&TxsBindings[Copy.AdapterIndex].Running, 1, 1))
    {
        Result->FirstStatus = NDIS_STATUS_ADAPTER_NOT_READY;
        Status = STATUS_SUCCESS;
        Info = sizeof(*Result);
    }
    else
    {
        NDIS_STATUS Sent = TxsSend(&TxsBindings[Copy.AdapterIndex], &Copy, &Result->InfoValue);

        Timeout.QuadPart = -10000000LL * 10;
        if (Sent == NDIS_STATUS_SUCCESS &&
            KeWaitForSingleObject(&TxsDone, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
        {
            /* Frames still out belong to a request nobody waits for: bump the generation so their
               completions are counted as stragglers, and refuse sends until they have all returned */
            InterlockedCompareExchange(&TxsFirstStatus, NDIS_STATUS_REQUEST_ABORTED, 0);
            InterlockedIncrement(&TxsGeneration);
            InterlockedExchangeAdd(&TxsStragglers, TxsOutstanding);
        }
        Result->Completed = (ULONG)TxsCompleted;
        Result->Failed = (ULONG)TxsFailed;
        Result->FirstStatus = TxsFirstStatus;
        Result->BoundAdapters = TxsBindingCount;
        Result->Stragglers = (ULONG)TxsStragglers;
        Status = STATUS_SUCCESS;
        Info = sizeof(*Result);
    }
    ExReleaseFastMutex(&TxsLock);

Done:
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
VOID
TxsOpened(
    _In_ TXS_BINDING *Binding)
{
    ExAcquireFastMutex(&TxsLock);
    Binding->Open = TRUE;
    InterlockedExchange(&Binding->Running, 1);
    ExReleaseFastMutex(&TxsLock);
}

static
NDIS_STATUS
NTAPI
TxsBind(
    _In_ NDIS_HANDLE ProtocolDriverContext,
    _In_ NDIS_HANDLE BindContext,
    _In_ PNDIS_BIND_PARAMETERS BindParameters)
{
    NDIS_OPEN_PARAMETERS Open;
    NDIS_MEDIUM Media[] = { NdisMedium802_3 };
    UINT Selected = 0;
    NDIS_STATUS Status;
    TXS_BINDING *Binding;

    UNREFERENCED_PARAMETER(ProtocolDriverContext);

    if (BindParameters->MediaType != NdisMedium802_3)
        return NDIS_STATUS_NOT_SUPPORTED;
    ExAcquireFastMutex(&TxsLock);
    if (TxsBindingCount >= TXS_MAX_BIND)
    {
        ExReleaseFastMutex(&TxsLock);
        return NDIS_STATUS_NOT_SUPPORTED;
    }
    Binding = &TxsBindings[TxsBindingCount++];
    Binding->BindContext = BindContext;
    ExReleaseFastMutex(&TxsLock);

    RtlZeroMemory(&Open, sizeof(Open));
    Open.Header.Type = NDIS_OBJECT_TYPE_OPEN_PARAMETERS;
    Open.Header.Revision = NDIS_OPEN_PARAMETERS_REVISION_1;
    Open.Header.Size = NDIS_SIZEOF_OPEN_PARAMETERS_REVISION_1;
    Open.AdapterName = BindParameters->AdapterName;
    Open.MediumArray = Media;
    Open.MediumArraySize = RTL_NUMBER_OF(Media);
    Open.SelectedMediumIndex = &Selected;
    Open.FrameTypeArray = NULL;
    Open.FrameTypeArraySize = 0;
    Status = NdisOpenAdapterEx(TxsProtocol, Binding, &Open, BindContext, &Binding->Handle);
    if (Status == NDIS_STATUS_SUCCESS)
        TxsOpened(Binding);
    /* On PENDING, TxsOpenComplete finishes the bind. On failure the slot stays closed. */
    return Status;
}

static
VOID
NTAPI
TxsOpenComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ NDIS_STATUS Status)
{
    TXS_BINDING *Binding = ProtocolBindingContext;
    NDIS_HANDLE Context = Binding->BindContext;

    if (Status == NDIS_STATUS_SUCCESS)
        TxsOpened(Binding);
    NdisCompleteBindAdapterEx(Context, Status);
}

static
VOID
NTAPI
TxsCloseComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    TXS_BINDING *Binding = ProtocolBindingContext;

    NdisCompleteUnbindAdapterEx(Binding->UnbindContext);
}

static
NDIS_STATUS
NTAPI
TxsUnbind(
    _In_ NDIS_HANDLE UnbindContext,
    _In_ NDIS_HANDLE ProtocolBindingContext)
{
    TXS_BINDING *Binding = ProtocolBindingContext;

    ExAcquireFastMutex(&TxsLock);
    Binding->Running = 0;
    Binding->Open = FALSE;
    Binding->UnbindContext = UnbindContext;
    ExReleaseFastMutex(&TxsLock);
    return NdisCloseAdapterEx(Binding->Handle);
}

static
NDIS_STATUS
NTAPI
TxsPnPEvent(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_PNP_EVENT_NOTIFICATION Event)
{
    TXS_BINDING *Binding = ProtocolBindingContext;

    if (Binding && Event->NetPnPEvent.NetEvent == NetEventRestart)
        InterlockedExchange(&Binding->Running, 1);
    else if (Binding && Event->NetPnPEvent.NetEvent == NetEventPause)
        InterlockedExchange(&Binding->Running, 0);
    return NDIS_STATUS_SUCCESS;
}

static
VOID
NTAPI
TxsOidComplete(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_OID_REQUEST OidRequest,
    _In_ NDIS_STATUS Status)
{
    UNREFERENCED_PARAMETER(ProtocolBindingContext);
    UNREFERENCED_PARAMETER(OidRequest);
    UNREFERENCED_PARAMETER(Status);
}

static
VOID
NTAPI
TxsStatus(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNDIS_STATUS_INDICATION StatusIndication)
{
    UNREFERENCED_PARAMETER(ProtocolBindingContext);
    UNREFERENCED_PARAMETER(StatusIndication);
}

static
VOID
NTAPI
TxsReceive(
    _In_ NDIS_HANDLE ProtocolBindingContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG NumberOfNetBufferLists,
    _In_ ULONG ReceiveFlags)
{
    UNREFERENCED_PARAMETER(ProtocolBindingContext);
    UNREFERENCED_PARAMETER(PortNumber);
    UNREFERENCED_PARAMETER(NumberOfNetBufferLists);

    if (!(ReceiveFlags & NDIS_RECEIVE_FLAGS_RESOURCES))
        NdisReturnNetBufferLists(ProtocolBindingContext ? ((TXS_BINDING *)ProtocolBindingContext)->Handle : NULL,
                                 NetBufferLists,
                                 (ReceiveFlags & NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL) ? NDIS_RETURN_FLAGS_DISPATCH_LEVEL : 0);
}

static
VOID
NTAPI
TxsUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING Link = RTL_CONSTANT_STRING(TXCSUM_LINK_NAME);

    UNREFERENCED_PARAMETER(DriverObject);
    IoDeleteSymbolicLink(&Link);
    if (TxsDevice)
        IoDeleteDevice(TxsDevice);
    if (TxsProtocol)
        NdisDeregisterProtocolDriver(TxsProtocol);
    if (TxsNblPool)
        NdisFreeNetBufferListPool(TxsNblPool);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_PROTOCOL_DRIVER_CHARACTERISTICS Chars;
    NET_BUFFER_LIST_POOL_PARAMETERS Pool;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(TXCSUM_DEVICE_NAME);
    UNICODE_STRING Link = RTL_CONSTANT_STRING(TXCSUM_LINK_NAME);
    UNICODE_STRING Protocol = RTL_CONSTANT_STRING(L"TxCsumSender");
    NDIS_STATUS NdisStatus;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    ExInitializeFastMutex(&TxsLock);
    KeInitializeEvent(&TxsDone, NotificationEvent, FALSE);

    RtlZeroMemory(&Pool, sizeof(Pool));
    Pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.ProtocolId = NDIS_PROTOCOL_ID_TCP_IP;
    Pool.fAllocateNetBuffer = TRUE;
    Pool.PoolTag = TXS_TAG;
    TxsNblPool = NdisAllocateNetBufferListPool(NULL, &Pool);
    if (!TxsNblPool)
        return STATUS_INSUFFICIENT_RESOURCES;

    DriverObject->MajorFunction[IRP_MJ_CREATE] = TxsDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = TxsDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = TxsDispatchControl;
    DriverObject->DriverUnload = TxsUnload;
    Status = IoCreateDevice(DriverObject, 0, &Name, FILE_DEVICE_NETWORK, FILE_DEVICE_SECURE_OPEN, FALSE, &TxsDevice);
    if (NT_SUCCESS(Status))
        Status = IoCreateSymbolicLink(&Link, &Name);
    if (!NT_SUCCESS(Status))
    {
        if (TxsDevice)
            IoDeleteDevice(TxsDevice);
        TxsDevice = NULL;
        NdisFreeNetBufferListPool(TxsNblPool);
        TxsNblPool = NULL;
        return Status;
    }

    RtlZeroMemory(&Chars, sizeof(Chars));
    Chars.Header.Type = NDIS_OBJECT_TYPE_PROTOCOL_DRIVER_CHARACTERISTICS;
    Chars.Header.Revision = NDIS_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Chars.Header.Size = NDIS_SIZEOF_PROTOCOL_DRIVER_CHARACTERISTICS_REVISION_1;
    Chars.MajorNdisVersion = 6;
    Chars.MinorNdisVersion = 0;
    Chars.Name = Protocol;
    Chars.BindAdapterHandlerEx = TxsBind;
    Chars.UnbindAdapterHandlerEx = TxsUnbind;
    Chars.OpenAdapterCompleteHandlerEx = TxsOpenComplete;
    Chars.CloseAdapterCompleteHandlerEx = TxsCloseComplete;
    Chars.NetPnPEventHandler = TxsPnPEvent;
    Chars.OidRequestCompleteHandler = TxsOidComplete;
    Chars.StatusHandlerEx = TxsStatus;
    Chars.ReceiveNetBufferListsHandler = TxsReceive;
    Chars.SendNetBufferListsCompleteHandler = TxsSendComplete;
    NdisStatus = NdisRegisterProtocolDriver(NULL, &Chars, &TxsProtocol);
    if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
        TxsUnload(DriverObject);
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}
