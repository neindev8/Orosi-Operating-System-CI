/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform stream callout test
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_tcp.h"
#include "../wfp_testmode.h"

#ifndef AF_INET
#define AF_INET 2
#endif

#define MAX_EVENTS 48

DEFINE_GUID(TEST_SUBLAYER, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x11);
DEFINE_GUID(TEST_FLOW_CALLOUT, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x12);
DEFINE_GUID(TEST_STREAM_CALLOUT, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x13);

typedef struct _WFP_EVENT
{
    UINT16 LayerId;
    UINT32 Direction;
    UINT32 LocalAddress;
    UINT32 RemoteAddress;
    UINT16 LocalPort;
    UINT16 RemotePort;
    UINT8 Protocol;
    UINT32 Flags;
    UINT32 Metadata;
    UINT32 MetadataFlags;
    UINT64 FlowHandle;
    UINT64 EndpointHandle;
    ULONG Compartment;
    KIRQL Irql;
    UINT64 FlowContext;
    UINT64 FilterContext;
    UINT32 FilterAction;
    UINT32 Rights;
    UINT32 Action;
    NTSTATUS AssociateStatus;
    BOOLEAN HasLayerData;
    BOOLEAN HasPath;
    UINT32 StreamFlags;
    SIZE_T DataLength;
    SIZE_T Copied;
    UCHAR Data[8];
    BOOLEAN HasChain;
    BOOLEAN HasOffset;
    SIZE_T StreamOffset;
    SIZE_T MissedBytes;
    UINT32 BytesRequired;
    SIZE_T BytesEnforced;
    UINT32 StreamAction;
    ULONG Values;
    BOOLEAN ValuesValid;
    BOOLEAN Cloned;
    NTSTATUS CloneStatus;
    ULONG CloneLists;
    SIZE_T CloneBytes;
    UCHAR CloneData[8];
    NTSTATUS OwnCloneStatus;
    ULONG OwnCloneLists;
    SIZE_T OwnCloneBytes;
    UCHAR OwnCloneData[8];
} WFP_EVENT, *PWFP_EVENT;

static KMT_MESSAGE_HANDLER TestMessageHandler;

static HANDLE EngineHandle;
static UINT32 FlowCalloutId, StreamCalloutId;
static WFP_EVENT Events[MAX_EVENTS];
static volatile LONG EventCount;
/* Counted in the classify itself rather than read out of Events[], which keeps only the first
 * MAX_EVENTS. A megabyte received in MSS-sized pieces is far more classifies than that. */
static volatile LONG StreamSendCount, StreamRecvCount;
static volatile LONG64 StreamSendBytes, StreamRecvBytes;
static volatile LONG FlowDeleteCount;
static volatile LONG FlowCount;
static UINT16 ClientPort;
static UINT64 FlowHandles[2];
static NDIS_HANDLE OwnListPool, OwnBufferPool, OwnDataPool;
static HANDLE InjectionHandle;
static volatile LONG InjectArmed, Absorbed, SelfSeen, Completed;
static NTSTATUS InjectStatus[2], CompleteStatus[2];
static volatile LONG BigArmed, BigCompleted;
static NTSTATUS BigStatus = STATUS_UNSUCCESSFUL, BigCompleteStatus = STATUS_UNSUCCESSFUL;
static volatile LONG AbortArmed, AbortCalls;
static NTSTATUS AbortStatus, StaleAbortStatus;

static
BOOLEAN
IsNumber(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ ULONG Field,
    _In_ FWP_DATA_TYPE Type,
    _In_ UINT64 Expected)
{
    const FWP_VALUE0 *Value = &Values->incomingValue[Field].value;

    if (Field >= Values->valueCount || Value->type != Type)
    {
        return FALSE;
    }
    return Type == FWP_UINT8 ? Value->uint8 == Expected : Value->uint32 == Expected;
}

static
BOOLEAN
IsType(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ ULONG Field,
    _In_ FWP_DATA_TYPE Type)
{
    return Field < Values->valueCount && Values->incomingValue[Field].value.type == Type;
}

static
PWFP_EVENT
NewEvent(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _In_ const FWPS_CLASSIFY_OUT0 *ClassifyOut,
    _In_opt_ PVOID LayerData)
{
    LONG Index = InterlockedIncrement(&EventCount) - 1;
    PWFP_EVENT Event;

    if (Index >= MAX_EVENTS)
    {
        return NULL;
    }

    Event = &Events[Index];
    RtlZeroMemory(Event, sizeof(*Event));
    Event->LayerId = Values->layerId;
    Event->Values = Values->valueCount;
    Event->Metadata = Metadata->currentMetadataValues;
    Event->MetadataFlags = Metadata->flags;
    Event->FlowHandle = Metadata->flowHandle;
    Event->EndpointHandle = Metadata->transportEndpointHandle;
    Event->Compartment = Metadata->compartmentId;
    Event->Irql = KeGetCurrentIrql();
    Event->FlowContext = FlowContext;
    Event->FilterContext = Filter->context;
    Event->FilterAction = Filter->action.type;
    Event->Rights = ClassifyOut->rights;
    Event->Action = ClassifyOut->actionType;
    Event->HasLayerData = (LayerData != NULL);
    Event->HasPath = FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_PROCESS_PATH) &&
                     Metadata->processPath != NULL && Metadata->processPath->size != 0;
    return Event;
}

static
VOID
NTAPI
FlowClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    PWFP_EVENT Event = NewEvent(Values, Metadata, Filter, FlowContext, ClassifyOut, LayerData);

    UNREFERENCED_PARAMETER(ClassifyContext);

    if (Event != NULL)
    {
        Event->Direction = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_DIRECTION].value.uint32;
        Event->LocalAddress = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_ADDRESS].value.uint32;
        Event->RemoteAddress = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_REMOTE_ADDRESS].value.uint32;
        Event->LocalPort = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_PORT].value.uint16;
        Event->RemotePort = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_REMOTE_PORT].value.uint16;
        Event->Protocol = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_PROTOCOL].value.uint8;
        Event->Flags = Values->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_FLAGS].value.uint32;
        if (FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_FLOW_HANDLE))
        {
            Event->AssociateStatus = FwpsFlowAssociateContext0(Metadata->flowHandle,
                                                               FWPS_LAYER_STREAM_V4,
                                                               StreamCalloutId,
                                                               0x2000 + Event->RemotePort);
            if (NT_SUCCESS(Event->AssociateStatus))
            {
                InterlockedIncrement(&FlowCount);
            }
        }
    }

    ClassifyOut->actionType = FWP_ACTION_PERMIT;
    if (Filter->flags & FWPS_FILTER_FLAG_CLEAR_ACTION_RIGHT)
    {
        ClassifyOut->rights &= ~FWPS_RIGHT_ACTION_WRITE;
    }
}

/* The first bytes of a net buffer, walking its MDL chain from its current offset */
static
SIZE_T
CopyNetBuffer(
    _In_ NET_BUFFER *NetBuffer,
    _Out_writes_bytes_(Size) PUCHAR Out,
    _In_ SIZE_T Size)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    SIZE_T Left = min(Size, NET_BUFFER_DATA_LENGTH(NetBuffer)), Done = 0, Count;
    PUCHAR Address;
    ULONG Length;

    while (Mdl != NULL && Done < Left)
    {
        Length = MmGetMdlByteCount(Mdl);
        if (Offset < Length)
        {
            Address = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
            if (Address == NULL)
            {
                break;
            }
            Count = min(Length - Offset, Left - Done);
            RtlCopyMemory(Out + Done, Address + Offset, Count);
            Done += Count;
            Offset = 0;
        }
        else
        {
            Offset -= Length;
        }
        Mdl = Mdl->Next;
    }
    return Done;
}

/* Count the lists and bytes of a clone and read its first bytes, then discard it */
static
VOID
ReadClone(
    _In_ NET_BUFFER_LIST *Chain,
    _Out_ PULONG Lists,
    _Out_ PSIZE_T Bytes,
    _Out_writes_bytes_(Size) PUCHAR Out,
    _In_ SIZE_T Size)
{
    NET_BUFFER_LIST *NetBufferList;
    NET_BUFFER *NetBuffer;

    *Lists = 0;
    *Bytes = 0;
    for (NetBufferList = Chain; NetBufferList != NULL; NetBufferList = NET_BUFFER_LIST_NEXT_NBL(NetBufferList))
    {
        (*Lists)++;
        for (NetBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList); NetBuffer != NULL; NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
        {
            if (*Bytes < Size)
            {
                CopyNetBuffer(NetBuffer, Out + *Bytes, Size - *Bytes);
            }
            *Bytes += NET_BUFFER_DATA_LENGTH(NetBuffer);
        }
    }
    FwpsDiscardClonedStreamData0(Chain, 0, KeGetCurrentIrql() == DISPATCH_LEVEL);
}

/* Clone the indicated data as a callout that takes it out of the stream would, once from the
   engine's pools and once from the callout's own list and buffer pools, read the clones back and
   discard them */
static
VOID
CloneStreamData(
    _Inout_ FWPS_STREAM_DATA0 *Data,
    _Inout_ PWFP_EVENT Event)
{
    NET_BUFFER_LIST *Chain = NULL;

    Event->Cloned = TRUE;
    Event->CloneStatus = FwpsCloneStreamData0(Data, NULL, NULL, 0, &Chain);
    if (NT_SUCCESS(Event->CloneStatus) && Chain != NULL)
    {
        ReadClone(Chain, &Event->CloneLists, &Event->CloneBytes, Event->CloneData, sizeof(Event->CloneData));
    }

    Chain = NULL;
    Event->OwnCloneStatus = FwpsCloneStreamData0(Data, OwnListPool, OwnBufferPool, 0, &Chain);
    if (NT_SUCCESS(Event->OwnCloneStatus) && Chain != NULL)
    {
        ReadClone(Chain, &Event->OwnCloneLists, &Event->OwnCloneBytes, Event->OwnCloneData, sizeof(Event->OwnCloneData));
    }
}

static
VOID
NTAPI
InjectComplete(
    _In_ VOID *Context,
    _Inout_ NET_BUFFER_LIST *NetBufferList,
    _In_ BOOLEAN DispatchLevel)
{
    LONG Index = (LONG)(ULONG_PTR)Context;

    if (Index >= 0 && Index < (LONG)RTL_NUMBER_OF(CompleteStatus))
    {
        CompleteStatus[Index] = NET_BUFFER_LIST_STATUS(NetBufferList);
    }
    FwpsDiscardClonedStreamData0(NetBufferList, 0, DispatchLevel);
    InterlockedIncrement(&Completed);
}

/* While armed: take "TAKEN001" out of a send stream and "GIVEN001" out of a receive stream, as a
   proxying callout does (block with no bytes enforced, keep a clone), and inject the clone back
   into the same stream. Data this handle injected is permitted. TRUE when the classify is decided. */
static
BOOLEAN
TakeForInjection(
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ FWPS_STREAM_CALLOUT_IO_PACKET0 *Packet,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    FWPS_STREAM_DATA0 *Data = Packet != NULL ? Packet->streamData : NULL;
    NET_BUFFER_LIST *Clone = NULL;
    UCHAR Bytes[8];
    SIZE_T Copied = 0;
    UINT32 StreamFlags;
    NTSTATUS Status;
    LONG Index;

    if (Data == NULL || Data->dataLength != sizeof(Bytes) || Data->netBufferListChain == NULL)
    {
        return FALSE;
    }
    if (FwpsQueryPacketInjectionState0(InjectionHandle, Data->netBufferListChain, NULL) == FWPS_PACKET_INJECTED_BY_SELF)
    {
        InterlockedIncrement(&SelfSeen);
        ClassifyOut->actionType = FWP_ACTION_PERMIT;
        return TRUE;
    }
    FwpsCopyStreamDataToBuffer0(Data, Bytes, sizeof(Bytes), &Copied);
    if (Copied != sizeof(Bytes))
    {
        return FALSE;
    }
    if ((Data->flags & FWPS_STREAM_FLAG_SEND) && RtlEqualMemory(Bytes, "TAKEN001", sizeof(Bytes)))
    {
        StreamFlags = FWPS_STREAM_FLAG_SEND;
    }
    else if ((Data->flags & FWPS_STREAM_FLAG_RECEIVE) && RtlEqualMemory(Bytes, "GIVEN001", sizeof(Bytes)))
    {
        StreamFlags = FWPS_STREAM_FLAG_RECEIVE;
    }
    else
    {
        return FALSE;
    }
    Index = InterlockedIncrement(&Absorbed) - 1;
    if (Index >= (LONG)RTL_NUMBER_OF(InjectStatus))
    {
        return FALSE;
    }

    ClassifyOut->actionType = FWP_ACTION_BLOCK;
    ClassifyOut->rights &= ~FWPS_RIGHT_ACTION_WRITE;
    Packet->countBytesEnforced = 0;
    Packet->streamAction = FWPS_STREAM_ACTION_NONE;
    Status = FwpsCloneStreamData0(Data, NULL, NULL, 0, &Clone);
    if (NT_SUCCESS(Status))
    {
        Status = FwpsStreamInjectAsync0(InjectionHandle,
                                        NULL,
                                        0,
                                        Metadata->flowHandle,
                                        StreamCalloutId,
                                        FWPS_LAYER_STREAM_V4,
                                        StreamFlags,
                                        Clone,
                                        sizeof(Bytes),
                                        InjectComplete,
                                        (HANDLE)(ULONG_PTR)Index);
        if (!NT_SUCCESS(Status))
        {
            FwpsDiscardClonedStreamData0(Clone, 0, KeGetCurrentIrql() == DISPATCH_LEVEL);
        }
    }
    InjectStatus[Index] = Status;
    return TRUE;
}

#define WFPTCP_BIG_BYTES (1024 * 1024)
#define WFPTCP_BIG_TAG 'gBfW'

static
VOID
NTAPI
BigInjectComplete(
    _In_ VOID *Context,
    _Inout_ NET_BUFFER_LIST *NetBufferList,
    _In_ BOOLEAN DispatchLevel)
{
    PMDL Mdl = Context;
    PVOID Buffer = MmGetMdlVirtualAddress(Mdl);

    UNREFERENCED_PARAMETER(DispatchLevel);

    BigCompleteStatus = NET_BUFFER_LIST_STATUS(NetBufferList);
    FwpsFreeNetBufferList0(NetBufferList);
    IoFreeMdl(Mdl);
    ExFreePoolWithTag(Buffer, WFPTCP_BIG_TAG);
    InterlockedIncrement(&BigCompleted);
}

/* While armed: when "BOUND001" is sent, inject a megabyte into the same connection's receive
   stream, which is more than a reader can be made to hold, and let the eight bytes themselves
   through. A proxying callout that injects faster than its application reads does this. */
static
BOOLEAN
InjectTooMuch(
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ FWPS_STREAM_CALLOUT_IO_PACKET0 *Packet,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    FWPS_STREAM_DATA0 *Data = Packet != NULL ? Packet->streamData : NULL;
    NET_BUFFER_LIST *NetBufferList = NULL;
    UCHAR Bytes[8];
    SIZE_T Copied = 0;
    PVOID Buffer;
    PMDL Mdl;
    NTSTATUS Status;

    if (Data == NULL || !(Data->flags & FWPS_STREAM_FLAG_SEND) || Data->dataLength != sizeof(Bytes))
    {
        return FALSE;
    }
    FwpsCopyStreamDataToBuffer0(Data, Bytes, sizeof(Bytes), &Copied);
    if (Copied != sizeof(Bytes) || !RtlEqualMemory(Bytes, "BOUND001", sizeof(Bytes)))
    {
        return FALSE;
    }
    if (InterlockedCompareExchange(&BigArmed, 2, 1) != 1)
    {
        return FALSE;
    }

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    Buffer = ExAllocatePoolWithTag(NonPagedPoolNx, WFPTCP_BIG_BYTES, WFPTCP_BIG_TAG);
    if (Buffer == NULL)
    {
        BigStatus = STATUS_INSUFFICIENT_RESOURCES;
        InterlockedIncrement(&BigCompleted);
        return TRUE;
    }
    RtlFillMemory(Buffer, WFPTCP_BIG_BYTES, 'B');
    Mdl = IoAllocateMdl(Buffer, WFPTCP_BIG_BYTES, FALSE, FALSE, NULL);
    if (Mdl == NULL)
    {
        ExFreePoolWithTag(Buffer, WFPTCP_BIG_TAG);
        BigStatus = STATUS_INSUFFICIENT_RESOURCES;
        InterlockedIncrement(&BigCompleted);
        return TRUE;
    }
    MmBuildMdlForNonPagedPool(Mdl);

    Status = FwpsAllocateNetBufferAndNetBufferList0(OwnDataPool, 0, 0, Mdl, 0, WFPTCP_BIG_BYTES, &NetBufferList);
    if (NT_SUCCESS(Status))
    {
        Status = FwpsStreamInjectAsync0(InjectionHandle,
                                        NULL,
                                        0,
                                        Metadata->flowHandle,
                                        StreamCalloutId,
                                        FWPS_LAYER_STREAM_V4,
                                        FWPS_STREAM_FLAG_RECEIVE,
                                        NetBufferList,
                                        WFPTCP_BIG_BYTES,
                                        BigInjectComplete,
                                        Mdl);
        if (!NT_SUCCESS(Status))
        {
            /* the call took nothing: the list, and what it points at, are still the callout's */
            FwpsFreeNetBufferList0(NetBufferList);
            IoFreeMdl(Mdl);
            ExFreePoolWithTag(Buffer, WFPTCP_BIG_TAG);
            InterlockedIncrement(&BigCompleted);
        }
    }
    else
    {
        IoFreeMdl(Mdl);
        ExFreePoolWithTag(Buffer, WFPTCP_BIG_TAG);
        InterlockedIncrement(&BigCompleted);
    }
    BigStatus = Status;
    return TRUE;
}

/* While armed: abort the flow that sends "ABORT001", and abort a flow handle that names no flow */
static
BOOLEAN
AbortOnData(
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ FWPS_STREAM_CALLOUT_IO_PACKET0 *Packet,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    FWPS_STREAM_DATA0 *Data = Packet != NULL ? Packet->streamData : NULL;
    UCHAR Bytes[8];
    SIZE_T Copied = 0;

    if (Data == NULL || !(Data->flags & FWPS_STREAM_FLAG_SEND) || Data->dataLength != sizeof(Bytes))
    {
        return FALSE;
    }
    FwpsCopyStreamDataToBuffer0(Data, Bytes, sizeof(Bytes), &Copied);
    if (Copied != sizeof(Bytes) || !RtlEqualMemory(Bytes, "ABORT001", sizeof(Bytes)))
    {
        return FALSE;
    }
    if (InterlockedIncrement(&AbortCalls) == 1)
    {
        AbortStatus = FwpsFlowAbort0(Metadata->flowHandle);
        StaleAbortStatus = FwpsFlowAbort0(MAXUINT64);
    }
    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    return TRUE;
}

static
VOID
NTAPI
StreamClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    PWFP_EVENT Event = NewEvent(Values, Metadata, Filter, FlowContext, ClassifyOut, LayerData);
    FWPS_STREAM_CALLOUT_IO_PACKET0 *Packet = LayerData;
    FWPS_STREAM_DATA0 *Data;
    FWPS_STREAM_DATA0 *Counted = Packet != NULL ? Packet->streamData : NULL;

    UNREFERENCED_PARAMETER(ClassifyContext);

    /* The direction of the DATA is in these flags. The layer's own DIRECTION field is the
     * direction of the CONNECTION, so splitting on it would mix sends and receives together. */
    if (Counted != NULL && Counted->dataLength != 0)
    {
        if (Counted->flags & FWPS_STREAM_FLAG_SEND)
        {
            InterlockedIncrement(&StreamSendCount);
            InterlockedAdd64(&StreamSendBytes, (LONG64)Counted->dataLength);
        }
        else if (Counted->flags & FWPS_STREAM_FLAG_RECEIVE)
        {
            InterlockedIncrement(&StreamRecvCount);
            InterlockedAdd64(&StreamRecvBytes, (LONG64)Counted->dataLength);
        }
    }

    if (InjectArmed && TakeForInjection(Metadata, Packet, ClassifyOut))
    {
        return;
    }
    if (BigArmed && InjectTooMuch(Metadata, Packet, ClassifyOut))
    {
        return;
    }
    if (AbortArmed)
    {
        /* the second connection is only there to be aborted: nothing of it is recorded */
        if (!AbortOnData(Metadata, Packet, ClassifyOut))
        {
            ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        }
        return;
    }

    if (Event != NULL)
    {
        Event->Direction = Values->incomingValue[FWPS_FIELD_STREAM_V4_DIRECTION].value.uint32;
        Event->LocalAddress = Values->incomingValue[FWPS_FIELD_STREAM_V4_IP_LOCAL_ADDRESS].value.uint32;
        Event->RemoteAddress = Values->incomingValue[FWPS_FIELD_STREAM_V4_IP_REMOTE_ADDRESS].value.uint32;
        Event->LocalPort = Values->incomingValue[FWPS_FIELD_STREAM_V4_IP_LOCAL_PORT].value.uint16;
        Event->RemotePort = Values->incomingValue[FWPS_FIELD_STREAM_V4_IP_REMOTE_PORT].value.uint16;
        Event->Flags = Values->incomingValue[FWPS_FIELD_STREAM_V4_FLAGS].value.uint32;
        Event->ValuesValid = IsType(Values, FWPS_FIELD_STREAM_V4_IP_LOCAL_ADDRESS, FWP_UINT32) &&
                             IsNumber(Values, FWPS_FIELD_STREAM_V4_IP_LOCAL_ADDRESS_TYPE, FWP_UINT8, 1) &&
                             IsType(Values, FWPS_FIELD_STREAM_V4_IP_REMOTE_ADDRESS, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_STREAM_V4_IP_LOCAL_PORT, FWP_UINT16) &&
                             IsType(Values, FWPS_FIELD_STREAM_V4_IP_REMOTE_PORT, FWP_UINT16) &&
                             IsType(Values, FWPS_FIELD_STREAM_V4_DIRECTION, FWP_UINT32) &&
                             IsNumber(Values, FWPS_FIELD_STREAM_V4_FLAGS, FWP_UINT32, FWP_CONDITION_FLAG_IS_LOOPBACK) &&
                             IsNumber(Values, FWPS_FIELD_STREAM_V4_COMPARTMENT_ID, FWP_UINT32, 1);
        if (Packet != NULL)
        {
            Event->MissedBytes = Packet->missedBytes;
            Event->BytesRequired = Packet->countBytesRequired;
            Event->BytesEnforced = Packet->countBytesEnforced;
            Event->StreamAction = Packet->streamAction;
            Data = Packet->streamData;
            if (Data != NULL)
            {
                Event->StreamFlags = Data->flags;
                Event->DataLength = Data->dataLength;
                Event->HasChain = (Data->netBufferListChain != NULL);
                Event->HasOffset = (Data->dataOffset.netBufferList != NULL);
                Event->StreamOffset = Data->dataOffset.streamDataOffset;
                if (Data->dataLength != 0)
                {
                    FwpsCopyStreamDataToBuffer0(Data, Event->Data, min(Data->dataLength, sizeof(Event->Data)), &Event->Copied);
                    CloneStreamData(Data, Event);
                }
            }
        }
    }

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
}

static
NTSTATUS
NTAPI
CalloutNotify(
    _In_ FWPS_CALLOUT_NOTIFY_TYPE NotifyType,
    _In_ const GUID *FilterKey,
    _Inout_ FWPS_FILTER3 *Filter)
{
    UNREFERENCED_PARAMETER(NotifyType);
    UNREFERENCED_PARAMETER(FilterKey);
    UNREFERENCED_PARAMETER(Filter);

    return STATUS_SUCCESS;
}

static
VOID
NTAPI
FlowDelete(
    _In_ UINT16 LayerId,
    _In_ UINT32 CalloutId,
    _In_ UINT64 FlowContext)
{
    UNREFERENCED_PARAMETER(LayerId);
    UNREFERENCED_PARAMETER(CalloutId);
    UNREFERENCED_PARAMETER(FlowContext);

    InterlockedIncrement(&FlowDeleteCount);
}

static
NTSTATUS
AddFilter(
    _In_ const GUID *LayerKey,
    _In_ const GUID *CalloutKey,
    _In_opt_ const GUID *PortField,
    _In_ FWP_ACTION_TYPE Action,
    _In_ UINT64 Context)
{
    FWPM_FILTER_CONDITION0 Conditions[2];
    FWPM_FILTER0 Filter;
    ULONG Count = 0;

    RtlZeroMemory(&Filter, sizeof(Filter));
    RtlZeroMemory(Conditions, sizeof(Conditions));
    Filter.layerKey = *LayerKey;
    Filter.displayData.name = L"LiberNT WFP stream test filter";
    Filter.displayData.description = L"LiberNT WFP stream test filter";
    Filter.action.type = Action;
    Filter.action.calloutKey = *CalloutKey;
    Filter.subLayerKey = TEST_SUBLAYER;
    Filter.weight.type = FWP_EMPTY;
    Filter.rawContext = Context;

    if (PortField != NULL)
    {
        Conditions[Count].fieldKey = FWPM_CONDITION_IP_PROTOCOL;
        Conditions[Count].matchType = FWP_MATCH_EQUAL;
        Conditions[Count].conditionValue.type = FWP_UINT8;
        Conditions[Count].conditionValue.uint8 = IPPROTO_TCP;
        Count++;
        Conditions[Count].fieldKey = *PortField;
        Conditions[Count].matchType = FWP_MATCH_EQUAL;
        Conditions[Count].conditionValue.type = FWP_UINT16;
        Conditions[Count].conditionValue.uint16 = WFPTCP_SERVER_PORT;
        Count++;
    }
    Filter.numFilterConditions = Count;
    Filter.filterCondition = Conditions;

    return FwpmFilterAdd0(EngineHandle, &Filter, NULL, NULL);
}

static
NTSTATUS
AddCallout(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ const GUID *CalloutKey,
    _In_ const GUID *LayerKey,
    _In_ FWPS_CALLOUT_CLASSIFY_FN3 Classify,
    _In_ BOOLEAN Stream,
    _Out_ PUINT32 CalloutId)
{
    FWPM_CALLOUT0 Management;
    FWPS_CALLOUT3 Callout;
    NTSTATUS Status;

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = *CalloutKey;
    Callout.classifyFn = Classify;
    Callout.notifyFn = CalloutNotify;
    if (Stream)
    {
        Callout.flowDeleteFn = FlowDelete;
        Callout.flags = FWP_CALLOUT_FLAG_CONDITIONAL_ON_FLOW;
    }

    Status = FwpsCalloutRegister3(DeviceObject, &Callout, CalloutId);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = *CalloutKey;
    Management.displayData.name = L"LiberNT WFP stream test callout";
    Management.displayData.description = L"LiberNT WFP stream test callout";
    Management.applicableLayer = *LayerKey;
    return FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL);
}

static
VOID
TestSetup(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    NET_BUFFER_LIST_POOL_PARAMETERS ListPool;
    NET_BUFFER_POOL_PARAMETERS BufferPool;
    FWPM_SUBLAYER0 SubLayer;
    FWPM_SESSION0 Session;
    NTSTATUS Status;

    RtlZeroMemory(&Session, sizeof(Session));
    Session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    Status = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &Session, &EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        EngineHandle = NULL;
        return;
    }

    RtlZeroMemory(&ListPool, sizeof(ListPool));
    ListPool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    ListPool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    ListPool.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    ListPool.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    ListPool.fAllocateNetBuffer = FALSE;
    ListPool.PoolTag = 'lTfW';
    OwnListPool = NdisAllocateNetBufferListPool(NULL, &ListPool);
    ListPool.fAllocateNetBuffer = TRUE;
    ListPool.PoolTag = 'dTfW';
    OwnDataPool = NdisAllocateNetBufferListPool(NULL, &ListPool);
    RtlZeroMemory(&BufferPool, sizeof(BufferPool));
    BufferPool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    BufferPool.Header.Revision = NET_BUFFER_POOL_PARAMETERS_REVISION_1;
    BufferPool.Header.Size = NDIS_SIZEOF_NET_BUFFER_POOL_PARAMETERS_REVISION_1;
    BufferPool.PoolTag = 'bTfW';
    OwnBufferPool = NdisAllocateNetBufferPool(NULL, &BufferPool);
    ok(OwnListPool != NULL && OwnBufferPool != NULL, "pools %p %p\n", OwnListPool, OwnBufferPool);

    Status = FwpsInjectionHandleCreate0(AF_INET, FWPS_INJECTION_TYPE_STREAM, &InjectionHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = FwpmTransactionBegin0(EngineHandle, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&SubLayer, sizeof(SubLayer));
    SubLayer.subLayerKey = TEST_SUBLAYER;
    SubLayer.displayData.name = L"LiberNT WFP stream test sublayer";
    SubLayer.displayData.description = L"LiberNT WFP stream test sublayer";
    SubLayer.weight = 0x100;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = AddCallout(DeviceObject, &TEST_FLOW_CALLOUT, &FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4, FlowClassify, FALSE, &FlowCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddCallout(DeviceObject, &TEST_STREAM_CALLOUT, &FWPM_LAYER_STREAM_V4, StreamClassify, TRUE, &StreamCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = AddFilter(&FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4, &TEST_FLOW_CALLOUT, &FWPM_CONDITION_IP_REMOTE_PORT, FWP_ACTION_CALLOUT_INSPECTION, 1);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddFilter(&FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4, &TEST_FLOW_CALLOUT, &FWPM_CONDITION_IP_LOCAL_PORT, FWP_ACTION_CALLOUT_INSPECTION, 2);
    ok_eq_hex(Status, STATUS_SUCCESS);
    /* terminating: the callout takes data out of the stream when the test arms it */
    Status = AddFilter(&FWPM_LAYER_STREAM_V4, &TEST_STREAM_CALLOUT, NULL, FWP_ACTION_CALLOUT_TERMINATING, 3);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = FwpmTransactionCommit0(EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

static
BOOLEAN
CheckCommon(
    _In_ PCSTR Phase,
    _In_ LONG Index,
    _In_ UINT16 LayerId,
    _In_ UINT32 Direction,
    _In_ UINT16 LocalPort,
    _In_ UINT16 RemotePort,
    _In_ UINT64 FilterContext,
    _In_ UINT32 Required)
{
    PWFP_EVENT Event = &Events[Index];

    if (Index >= min(EventCount, MAX_EVENTS))
    {
        ok(FALSE, "%s[%ld]: missing event\n", Phase, Index);
        return FALSE;
    }

    ok(Event->LayerId == LayerId && Event->Direction == Direction,
       "%s[%ld]: layer %u direction %lu\n", Phase, Index, Event->LayerId, Event->Direction);
    ok(Event->LocalAddress == INADDR_LOOPBACK && Event->RemoteAddress == INADDR_LOOPBACK,
       "%s[%ld]: addresses %08lx %08lx\n", Phase, Index, Event->LocalAddress, Event->RemoteAddress);
    ok(Event->LocalPort == LocalPort && Event->RemotePort == RemotePort,
       "%s[%ld]: ports %u %u, expected %u %u\n", Phase, Index, Event->LocalPort, Event->RemotePort, LocalPort, RemotePort);
    ok(Event->Flags == FWP_CONDITION_FLAG_IS_LOOPBACK, "%s[%ld]: flags %08lx\n", Phase, Index, Event->Flags);
    ok((Event->Metadata & Required) == Required, "%s[%ld]: metadata %08lx\n", Phase, Index, Event->Metadata);
    ok(Event->FlowHandle != 0 && Event->Compartment == 1,
       "%s[%ld]: flow %I64x compartment %lu\n", Phase, Index, Event->FlowHandle, Event->Compartment);
    /* measured on Windows: a callout on the data path is called at dispatch level and
       never below it, at every layer this test registers for */
    ok(Event->Irql == DISPATCH_LEVEL, "%s[%ld]: IRQL %u\n", Phase, Index, Event->Irql);
    ok(Event->FilterContext == FilterContext &&
       Event->FilterAction == (FilterContext == 3 ? FWP_ACTION_CALLOUT_TERMINATING : FWP_ACTION_CALLOUT_INSPECTION),
       "%s[%ld]: filter %I64u action %lx\n", Phase, Index, Event->FilterContext, Event->FilterAction);
    ok(Event->Rights == FWPS_RIGHT_ACTION_WRITE && Event->Action == 0,
       "%s[%ld]: rights %lx action %lx\n", Phase, Index, Event->Rights, Event->Action);
    return TRUE;
}

static
VOID
CheckFlow(
    _In_ LONG Index,
    _In_ UINT32 Direction,
    _In_ UINT16 LocalPort,
    _In_ UINT16 RemotePort,
    _In_ UINT64 FilterContext)
{
    PWFP_EVENT Event = &Events[Index];

    if (!CheckCommon("connect",
                     Index,
                     FWPS_LAYER_ALE_FLOW_ESTABLISHED_V4,
                     Direction,
                     LocalPort,
                     RemotePort,
                     FilterContext,
                     FWPS_METADATA_FIELD_FLOW_HANDLE | FWPS_METADATA_FIELD_COMPARTMENT_ID |
                     FWPS_METADATA_FIELD_TRANSPORT_ENDPOINT_HANDLE | FWPS_METADATA_FIELD_PROCESS_ID |
                     FWPS_METADATA_FIELD_PROCESS_PATH))
    {
        return;
    }

    ok(Event->Values == FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_MAX && Event->Protocol == IPPROTO_TCP,
       "connect[%ld]: values %lu protocol %u\n", Index, Event->Values, Event->Protocol);
    ok(Event->EndpointHandle != 0 && Event->HasPath && Event->FlowContext == 0,
       "connect[%ld]: endpoint %I64x path %d context %I64x\n",
       Index, Event->EndpointHandle, Event->HasPath, Event->FlowContext);
    ok_eq_hex(Event->AssociateStatus, STATUS_SUCCESS);
}

static
VOID
CheckStream(
    _In_ PCSTR Phase,
    _In_ LONG Index,
    _In_ LONG FlowEvent,
    _In_ UINT32 StreamFlags,
    _In_ ULONG Length,
    _In_opt_ PCSTR Data)
{
    PWFP_EVENT Event = &Events[Index];
    UINT16 LocalPort = FlowEvent == 0 ? ClientPort : WFPTCP_SERVER_PORT;
    UINT16 RemotePort = FlowEvent == 0 ? WFPTCP_SERVER_PORT : ClientPort;

    if (!CheckCommon(Phase,
                     Index,
                     FWPS_LAYER_STREAM_V4,
                     FlowEvent == 0 ? FWP_DIRECTION_OUTBOUND : FWP_DIRECTION_INBOUND,
                     LocalPort,
                     RemotePort,
                     3,
                     FWPS_METADATA_FIELD_FLOW_HANDLE | FWPS_METADATA_FIELD_COMPARTMENT_ID))
    {
        return;
    }

    ok(Event->Values == FWPS_FIELD_STREAM_V4_MAX && Event->ValuesValid,
       "%s[%ld]: values %lu valid %d\n", Phase, Index, Event->Values, Event->ValuesValid);
    ok(Event->FlowHandle == FlowHandles[FlowEvent] && Event->FlowContext == 0x2000ULL + RemotePort,
       "%s[%ld]: flow %I64x context %I64x\n", Phase, Index, Event->FlowHandle, Event->FlowContext);
    ok(Event->HasLayerData && Event->StreamFlags == StreamFlags && Event->DataLength == Length,
       "%s[%ld]: packet %d stream flags %08lx length %lu\n",
       Phase, Index, Event->HasLayerData, Event->StreamFlags, (ULONG)Event->DataLength);
    ok(Event->MissedBytes == 0 && Event->BytesRequired == 0 && Event->BytesEnforced == 0 &&
       Event->StreamAction == FWPS_STREAM_ACTION_NONE && Event->StreamOffset == 0,
       "%s[%ld]: missed %lu required %lu enforced %lu action %lu offset %lu\n",
       Phase, Index, (ULONG)Event->MissedBytes, Event->BytesRequired, (ULONG)Event->BytesEnforced,
       Event->StreamAction, (ULONG)Event->StreamOffset);
    if (Data != NULL)
    {
        ok(Event->HasChain && Event->HasOffset && Event->Copied == 8 && RtlEqualMemory(Event->Data, Data, 8),
           "%s[%ld]: chain %d offset %d copied %lu data %.8s\n",
           Phase, Index, Event->HasChain, Event->HasOffset, (ULONG)Event->Copied, (PCSTR)Event->Data);
        /* the clone holds the indicated bytes, from the data offset on */
        ok(Event->Cloned && Event->CloneStatus == STATUS_SUCCESS && Event->CloneLists >= 1 &&
           Event->CloneBytes == Length && RtlEqualMemory(Event->CloneData, Data, 8),
           "%s[%ld]: clone %d status %lx lists %lu bytes %lu data %.8s\n",
           Phase, Index, Event->Cloned, Event->CloneStatus, Event->CloneLists, (ULONG)Event->CloneBytes,
           (PCSTR)Event->CloneData);
        /* a list pool without net buffers and a separate net buffer pool, as the call allows */
        ok(Event->OwnCloneStatus == STATUS_SUCCESS && Event->OwnCloneLists >= 1 &&
           Event->OwnCloneBytes == Length && RtlEqualMemory(Event->OwnCloneData, Data, 8),
           "%s[%ld]: clone from own pools: status %lx lists %lu bytes %lu data %.8s\n",
           Phase, Index, Event->OwnCloneStatus, Event->OwnCloneLists, (ULONG)Event->OwnCloneBytes,
           (PCSTR)Event->OwnCloneData);
        /* how the clone is cut into net buffer lists is not documented */
        trace("%s[%ld]: clone of %lu bytes in %lu net buffer lists\n",
              Phase, Index, (ULONG)Event->CloneBytes, Event->CloneLists);
    }
}

static
VOID
TestConnected(VOID)
{
    ok_eq_long(EventCount, 2L);
    ClientPort = Events[0].LocalPort;
    FlowHandles[0] = Events[0].FlowHandle;
    FlowHandles[1] = Events[1].FlowHandle;
    CheckFlow(0, FWP_DIRECTION_OUTBOUND, ClientPort, WFPTCP_SERVER_PORT, 1);
    CheckFlow(1, FWP_DIRECTION_INBOUND, WFPTCP_SERVER_PORT, ClientPort, 2);
    ok(FlowHandles[0] != FlowHandles[1] && Events[0].EndpointHandle != Events[1].EndpointHandle,
       "Flows %I64x %I64x\n", FlowHandles[0], FlowHandles[1]);
    ok_eq_long(FlowCount, 2L);
    trace("metadata %08lx/%08lx, IRQL %u\n", Events[0].Metadata, Events[0].MetadataFlags, Events[0].Irql);
    EventCount = 0;
}

static
VOID
TestExchanged(VOID)
{
    ok_eq_long(EventCount, 6L);
    CheckStream("exchange", 0, 0, FWPS_STREAM_FLAG_SEND, 8, "HELLO001");
    CheckStream("exchange", 1, 1, FWPS_STREAM_FLAG_RECEIVE | FWPS_STREAM_FLAG_RECEIVE_PUSH, 8, "HELLO001");
    CheckStream("exchange", 2, 1, FWPS_STREAM_FLAG_SEND, 17, "REPLY001");
    CheckStream("exchange", 3, 0, FWPS_STREAM_FLAG_RECEIVE | FWPS_STREAM_FLAG_RECEIVE_PUSH, 17, "REPLY001");
    CheckStream("exchange", 4, 0, FWPS_STREAM_FLAG_SEND, 8, "HELLO002");
    CheckStream("exchange", 5, 1, FWPS_STREAM_FLAG_RECEIVE | FWPS_STREAM_FLAG_RECEIVE_PUSH, 8, "HELLO002");
    trace("metadata %08lx/%08lx, IRQL %u\n", Events[0].Metadata, Events[0].MetadataFlags, Events[0].Irql);
    EventCount = 0;
}

static
VOID
TestBigArm(VOID)
{
    StreamSendCount = 0;
    StreamRecvCount = 0;
    StreamSendBytes = 0;
    StreamRecvBytes = 0;
    EventCount = 0;
}

static
VOID
TestBigSend(
    _In_ ULONG Sent,
    _In_ BOOLEAN OneClassify)
{
    /* Measured on Windows 11 26100: a stream callout is classified exactly ONCE for each send(),
     * whatever its size, and that classify carries the whole buffer - a megabyte sent in one call
     * is one classify of 1048576 bytes, and shrinking the send buffer to 8 KB does not change it.
     * A send of eight or seventeen bytes, which is all the rest of this suite sends, fits in one
     * segment and so cannot tell that apart from classifying per segment. Hence these two sizes.
     *
     * We match that only while the send fits in the socket's send buffer. Above it we do not, and
     * the cause is not in the filtering: the socket layer holds AfdSendWindowSize (64 KB) at a
     * time, so a larger send reaches the stack as several sends and is honestly classified once
     * per send - of a send the caller never made. Pinning the count here would therefore pin a
     * buffer size in a stream test, and would go red on any change to it, so above the buffer
     * only the delimiting-independent property is asserted: every byte crosses the callout
     * exactly once. The count is traced, so the day the socket layer stops splitting, the trace
     * says so. */
    if (OneClassify)
    {
        ok_eq_long(StreamSendCount, 1L);
    }
    else
    {
        ok(StreamSendCount >= 1L, "a send of %lu bytes was never classified\n", Sent);
    }
    ok(StreamSendBytes == (LONG64)Sent,
       "send classified %I64d bytes, expected %lu\n", StreamSendBytes, Sent);

    /* The receive side is deliberately not pinned to a count either. On 26100 it is classified
     * once per receive indication - a batch of segments whose size follows the path, 65495 on
     * loopback there against 1460 here - so the number says more about the link than about the
     * filtering. What must hold on any path is that every byte is carried exactly once. */
    ok(StreamRecvBytes == (LONG64)Sent,
       "receive classified %I64d bytes, expected %lu\n", StreamRecvBytes, Sent);
    ok(StreamRecvCount >= 1L, "receive was never classified\n");
    trace("BIG %lu: send %ld classify/%I64d bytes, receive %ld classify/%I64d bytes\n",
          Sent, StreamSendCount, StreamSendBytes, StreamRecvCount, StreamRecvBytes);
    TestBigArm();
}

static
VOID
TestArmInject(VOID)
{
    EventCount = 0;
    InterlockedExchange(&InjectArmed, 1);
}

static
VOID
TestInjected(VOID)
{
    LARGE_INTEGER Delay;
    ULONG Tries;

    Delay.QuadPart = -10 * 1000 * 10;
    for (Tries = 0; Tries < 300 && Completed < 2; Tries++)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    InterlockedExchange(&InjectArmed, 0);
    ok_eq_long(Absorbed, 2L);
    ok_eq_hex(InjectStatus[0], STATUS_SUCCESS);
    ok_eq_hex(InjectStatus[1], STATUS_SUCCESS);
    ok_eq_long(Completed, 2L);
    ok_eq_hex(CompleteStatus[0], STATUS_SUCCESS);
    ok_eq_hex(CompleteStatus[1], STATUS_SUCCESS);
    /* measured on Win11 26100: injected stream data is not indicated to the injecting callout */
    ok_eq_long(SelfSeen, 0L);
    EventCount = 0;
}

static
VOID
TestArmBig(VOID)
{
    EventCount = 0;
    InterlockedExchange(&BigArmed, 1);
}

static
VOID
TestBigInjected(VOID)
{
    LARGE_INTEGER Delay;
    ULONG Tries;

    Delay.QuadPart = -10 * 1000 * 10;
    for (Tries = 0; Tries < 600 && BigCompleted == 0; Tries++)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    ok_eq_long(InterlockedExchange(&BigArmed, 0), 2L);
    ok_eq_long(BigCompleted, 1L);
    ok_eq_hex(BigStatus, STATUS_SUCCESS);
    /* ASSUMPTION: a receive injection larger than what the stack will hold for the reader is
       refused instead of queued without a bound; the bound of Windows itself is not measured */
    ok_eq_hex(BigCompleteStatus, STATUS_INSUFFICIENT_RESOURCES);
    EventCount = 0;
}

/* What the flow delete count stood at when the connection went quiet. */
static volatile LONG IdleDeleteBase;

static
VOID
TestArmIdle(VOID)
{
    EventCount = 0;
    InterlockedExchange(&IdleDeleteBase, FlowDeleteCount);
}

static
VOID
TestIdleDone(VOID)
{
    /* A connection that says nothing is still a connection. If a flow delete ran while it sat
       quiet, the engine took the state of a live connection away, every callout holding a context
       on it was told the flow was over, and nothing can give it back. */
    ok_eq_long(FlowDeleteCount, IdleDeleteBase);

    /* And the proof that the state is still there: the bytes sent after the silence reach the
       callout, at the same flow, with the context it associated with that flow still on it -
       CheckStream asserts the handle and the context as well as the data. A stack that deleted
       the state reports no stream events here at all, because the stream path finds no flow for
       the endpoint and lets the data past without classifying it. */
    ok_eq_long(EventCount, 2L);
    CheckStream("idle", 0, 0, FWPS_STREAM_FLAG_SEND, 8, "QUIET001");
    CheckStream("idle", 1, 1, FWPS_STREAM_FLAG_RECEIVE | FWPS_STREAM_FLAG_RECEIVE_PUSH, 8, "QUIET001");
    EventCount = 0;
}

static
VOID
TestArmAbort(VOID)
{
    EventCount = 0;
    InterlockedExchange(&AbortArmed, 1);
}

static
VOID
TestAborted(VOID)
{
    LARGE_INTEGER Delay;
    ULONG Tries;

    Delay.QuadPart = -10 * 1000 * 10;
    for (Tries = 0; Tries < 300 && FlowDeleteCount != FlowCount; Tries++)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    InterlockedExchange(&AbortArmed, 0);
    ok_eq_long(AbortCalls, 1L);
    ok_eq_hex(AbortStatus, STATUS_SUCCESS);
    ok_eq_hex(StaleAbortStatus, STATUS_FWP_NOT_FOUND);
    ok_eq_long(FlowCount, 4L);
    ok_eq_long(FlowDeleteCount, FlowCount);
    EventCount = 0;
}

static
VOID
TestShutdown(VOID)
{
    ok_eq_long(EventCount, 4L);
    CheckStream("shutdown", 0, 0, FWPS_STREAM_FLAG_SEND | FWPS_STREAM_FLAG_SEND_DISCONNECT, 0, NULL);
    CheckStream("shutdown", 1, 1, FWPS_STREAM_FLAG_RECEIVE | FWPS_STREAM_FLAG_RECEIVE_DISCONNECT, 0, NULL);
    CheckStream("shutdown", 2, 1, FWPS_STREAM_FLAG_SEND | FWPS_STREAM_FLAG_SEND_DISCONNECT, 0, NULL);
    CheckStream("shutdown", 3, 0, FWPS_STREAM_FLAG_RECEIVE | FWPS_STREAM_FLAG_RECEIVE_DISCONNECT, 0, NULL);
    ok_eq_long(FlowDeleteCount, 0L);
    EventCount = 0;
}

static
VOID
TestClosed(VOID)
{
    LARGE_INTEGER Delay;
    ULONG Tries;

    Delay.QuadPart = -10 * 1000 * 10;
    for (Tries = 0; Tries < 300 && FlowDeleteCount != FlowCount; Tries++)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
    ok_eq_long(EventCount, 0L);
    ok_eq_long(FlowDeleteCount, 2L);
}

static
VOID
TestTeardown(VOID)
{
    NTSTATUS Status;

    if (EngineHandle == NULL)
    {
        return;
    }

    if (InjectionHandle != NULL)
    {
        Status = FwpsInjectionHandleDestroy0(InjectionHandle);
        ok_eq_hex(Status, STATUS_SUCCESS);
        InjectionHandle = NULL;
    }

    Status = FwpmEngineClose0(EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    EngineHandle = NULL;

    Status = FwpsCalloutUnregisterById0(StreamCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpsCalloutUnregisterById0(FlowCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);

    if (OwnListPool != NULL)
    {
        NdisFreeNetBufferListPool(OwnListPool);
        OwnListPool = NULL;
    }
    if (OwnDataPool != NULL)
    {
        NdisFreeNetBufferListPool(OwnDataPool);
        OwnDataPool = NULL;
    }
    if (OwnBufferPool != NULL)
    {
        NdisFreeNetBufferPool(OwnBufferPool);
        OwnBufferPool = NULL;
    }
}

NTSTATUS
TestEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PCUNICODE_STRING RegistryPath,
    OUT PCWSTR *DeviceName,
    IN OUT INT *Flags)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);
    UNREFERENCED_PARAMETER(Flags);

    *DeviceName = L"WfpTcp";
    ok_eq_hex(WfpTestSetMode(1), STATUS_SUCCESS);
    KmtRegisterMessageHandler(0, NULL, TestMessageHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);

    (VOID)WfpTestSetMode(0);

    TestTeardown();
}

static
NTSTATUS
TestMessageHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN ULONG ControlCode,
    IN PVOID Buffer OPTIONAL,
    IN SIZE_T InLength,
    IN OUT PSIZE_T OutLength)
{
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);
    UNREFERENCED_PARAMETER(OutLength);

    switch (ControlCode)
    {
        case IOCTL_WFPTCP_SETUP:
            TestSetup(DeviceObject);
            break;

        case IOCTL_WFPTCP_CONNECTED:
            TestConnected();
            break;

        case IOCTL_WFPTCP_EXCHANGED:
            TestExchanged();
            break;

        case IOCTL_WFPTCP_SHUTDOWN:
            TestShutdown();
            break;

        case IOCTL_WFPTCP_BIG_ARM:
            TestBigArm();
            break;

        case IOCTL_WFPTCP_BIG_64K:
            TestBigSend(WFPTCP_BIG_64K, TRUE);
            break;

        case IOCTL_WFPTCP_BIG_1M:
            TestBigSend(WFPTCP_BIG_1M, FALSE);
            break;

        case IOCTL_WFPTCP_ARM_INJECT:
            TestArmInject();
            break;

        case IOCTL_WFPTCP_INJECTED:
            TestInjected();
            break;

        case IOCTL_WFPTCP_ARM_BIG:
            TestArmBig();
            break;

        case IOCTL_WFPTCP_BIG_DONE:
            TestBigInjected();
            break;

        case IOCTL_WFPTCP_ARM_IDLE:
            TestArmIdle();
            break;

        case IOCTL_WFPTCP_IDLE_DONE:
            TestIdleDone();
            break;

        case IOCTL_WFPTCP_ARM_ABORT:
            TestArmAbort();
            break;

        case IOCTL_WFPTCP_ABORTED:
            TestAborted();
            break;

        case IOCTL_WFPTCP_CLOSED:
            TestClosed();
            break;

        case IOCTL_WFPTCP_TEARDOWN:
            TestTeardown();
            break;

        default:
            return STATUS_NOT_SUPPORTED;
    }

    return STATUS_SUCCESS;
}
