/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform data flows and transport layer classification
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "wfp.h"

#define NDEBUG
#include <reactos/debug.h>

/* Every layer this shim classifies at belongs to the data path, and Windows calls a callout there
   at dispatch level: a measurement of about sixty-three thousand classifies at seven layers on
   Windows 11 26100, over loopback and over an adapter, found none below it. A callout is entitled
   to rely on that - it may take an NDIS read/write lock with the flag that asserts its caller is
   already at dispatch level, and it may not block. Traffic to a local address is delivered on the
   sending thread at passive level, so the level is made the same from either side before any
   callout runs. */
static
BOOLEAN
WfpEnterDataPath(
    _Out_ PKIRQL OldIrql)
{
    *OldIrql = PASSIVE_LEVEL;
    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
    {
        return FALSE;
    }

    KeRaiseIrql(DISPATCH_LEVEL, OldIrql);
    return TRUE;
}

static
VOID
WfpLeaveDataPath(
    _In_ BOOLEAN Raised,
    _In_ KIRQL OldIrql)
{
    if (Raised)
    {
        KeLowerIrql(OldIrql);
    }
}


#define WFP_COMPARTMENT_ID 1
#define WFP_ADDRESS_TYPE_UNICAST 1

typedef struct _WFP_DATAGRAM_DATA
{
    const WFP_SHIM_DATAGRAM *Datagram;
    PWFP_PACKET Packet;
} WFP_DATAGRAM_DATA, *PWFP_DATAGRAM_DATA;

typedef struct _WFP_STREAM_DATA
{
    FWPS_STREAM_CALLOUT_IO_PACKET0 IoPacket;
    FWPS_STREAM_DATA0 Data;
    const VOID *Bytes;
    ULONG Length;
    PWFP_PACKET Packet;
} WFP_STREAM_DATA, *PWFP_STREAM_DATA;

static LIST_ENTRY WfpPendingOptions = { &WfpPendingOptions, &WfpPendingOptions };
static KTIMER WfpSweepTimer;
static KDPC WfpSweepDpc;
static LIST_ENTRY WfpFlows = { &WfpFlows, &WfpFlows };
static UINT64 WfpNextFlowId;

static
PWFP_FLOW
WfpFindFlowByIdLocked(
    _In_ UINT64 FlowId)
{
    PWFP_FLOW Flow;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = Entry->Flink)
    {
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->Id == FlowId)
        {
            return Flow;
        }
    }
    return NULL;
}

static
PWFP_FLOW_CONTEXT
WfpFindContextLocked(
    _In_ PWFP_FLOW Flow,
    _In_ UINT16 LayerId,
    _In_ PWFP_CALLOUT Callout)
{
    PWFP_FLOW_CONTEXT FlowContext;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = Flow->Contexts.Flink; Entry != &Flow->Contexts; Entry = Entry->Flink)
    {
        FlowContext = CONTAINING_RECORD(Entry, WFP_FLOW_CONTEXT, Link);
        if (FlowContext->LayerId == LayerId && FlowContext->Callout == Callout)
        {
            return FlowContext;
        }
    }
    return NULL;
}

PWFP_FLOW_CONTEXT
WfpFindFlowContextLocked(
    _In_ UINT64 FlowId,
    _In_ UINT16 LayerId,
    _In_ PWFP_CALLOUT Callout)
{
    PWFP_FLOW Flow;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (FlowId == 0)
    {
        return NULL;
    }

    Flow = WfpFindFlowByIdLocked(FlowId);
    return Flow != NULL ? WfpFindContextLocked(Flow, LayerId, Callout) : NULL;
}

/* Called from the sweep as well as from endpoint close, so at DISPATCH_LEVEL, which the whole
   path is good for: a callout's flow delete function is contracted to run there and must be
   non-paged, and WfpDereferenceCallout only takes WfpLock and, on the last reference, frees a
   WFP_CALLOUT that its one allocation site takes from NonPagedPoolNx. Nothing here wants PASSIVE.
   The lock is not held: every caller releases it before releasing what it unlinked. */
VOID
WfpDeleteFlowContext(
    _In_ PWFP_FLOW_CONTEXT FlowContext)
{
    PWFP_CALLOUT Callout = FlowContext->Callout;

    if (Callout->FlowDeleteFn != NULL)
    {
        Callout->FlowDeleteFn(FlowContext->LayerId, Callout->Id, FlowContext->Context);
    }
    InterlockedDecrement(&Callout->FlowContexts);
    WfpDereferenceCallout(Callout);
    ExFreePoolWithTag(FlowContext, WFP_TAG);
}

NTSTATUS
NTAPI
FwpsFlowAssociateContext0(
    _In_ UINT64 flowId,
    _In_ UINT16 layerId,
    _In_ UINT32 calloutId,
    _In_ UINT64 flowContext)
{
    PWFP_FLOW_CONTEXT FlowContext;
    PWFP_CALLOUT Callout;
    PWFP_FLOW Flow;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    if (flowContext == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    FlowContext = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*FlowContext), WFP_TAG);
    if (FlowContext == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(FlowContext, sizeof(*FlowContext));
    FlowContext->LayerId = layerId;
    FlowContext->Context = flowContext;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Callout = WfpFindCalloutById(calloutId);
    if (Callout == NULL || !Callout->Registered || Callout->FlowDeleteFn == NULL)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else if ((Flow = WfpFindFlowByIdLocked(flowId)) == NULL)
    {
        Status = STATUS_NOT_FOUND;
    }
    else if (WfpFindContextLocked(Flow, layerId, Callout) != NULL)
    {
        Status = STATUS_OBJECT_NAME_EXISTS;
    }
    else
    {
        FlowContext->Callout = Callout;
        Callout->References++;
        InterlockedIncrement(&Callout->FlowContexts);
        InsertTailList(&Flow->Contexts, &FlowContext->Link);
        FlowContext = NULL;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (FlowContext != NULL)
    {
        ExFreePoolWithTag(FlowContext, WFP_TAG);
    }
    return Status;
}

NTSTATUS
NTAPI
FwpsFlowRemoveContext0(
    _In_ UINT64 flowId,
    _In_ UINT16 layerId,
    _In_ UINT32 calloutId)
{
    PWFP_FLOW_CONTEXT FlowContext = NULL;
    PWFP_CALLOUT Callout;
    PWFP_FLOW Flow;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Flow = WfpFindFlowByIdLocked(flowId);
    Callout = WfpFindCalloutById(calloutId);
    if (Flow == NULL)
    {
        Status = STATUS_UNSUCCESSFUL;
    }
    else if (Callout != NULL && (FlowContext = WfpFindContextLocked(Flow, layerId, Callout)) != NULL)
    {
        RemoveEntryList(&FlowContext->Link);
        if (FlowContext->Active != 0)
        {
            FlowContext->Removed = TRUE;
            FlowContext = NULL;
            Status = STATUS_PENDING;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (FlowContext != NULL)
    {
        WfpDeleteFlowContext(FlowContext);
    }
    return Status;
}

/* How long the state of a connectionless endpoint lives after it was last used, and how often the
   sweep that ends such a state runs, in seconds. MEASURED on Windows 11 26100 with a probe driver:
   entries idle for roughly sixty seconds for a peer, and thirty for a group, are taken away by a
   sweep of about twenty-one seconds, so an entry lives somewhere between its own threshold and one
   sweep longer. The sweep here is shorter than the one measured, which only makes the slack around
   the threshold smaller. */
#define WFP_UNICAST_LIFETIME  60
#define WFP_MCAST_LIFETIME    30
#define WFP_SWEEP_SECONDS     15

/* A request made at an authorisation is taken by the state that authorisation creates, which
   happens in the same classify sequence. One still here long after that is an orphan: the
   authorisation it belonged to never made a state, because the endpoint closed under it. */
#define WFP_PENDING_SECONDS   30

static
BOOLEAN
WfpFlowToGroup(
    _In_ const WFP_FLOW *Flow)
{
    /* A group or a broadcast of this subnet is not distinguished from a directed broadcast here,
       because the mask of the sending interface is not part of what the shim hands over. */
    return (Flow->RemoteAddress & 0xf0000000) == 0xe0000000 ||
           Flow->RemoteAddress == 0xffffffff;
}

/* Whether the state of this endpoint is one that ends of its own accord.

   Only the state of a CONNECTIONLESS endpoint does. Everything the lifetimes above were measured
   and written for is a datagram: a state made because a datagram was authorised, ended because no
   datagram used it for a while, and made again by the next datagram, which is authorised afresh.
   A connection has none of that shape. Its state is made when the connection is established and
   ends when the connection closes, and nothing renews it in between - the only place that marks a
   state as used is the datagram lookup below, which a connection reaches exactly once, when it is
   established. Ageing a connection's state would therefore end it about one lifetime after it was
   established whether or not it was carrying anything: every callout holding a flow context on it
   would be told the flow was over while the connection was still up, and the stream path would
   then find no flow for that endpoint and let the rest of the connection past without classifying
   it at all.
   Only UDP is named here, rather than everything that is not TCP, because UDP is what was
   measured. Nothing else reaches this list today: a state is made either by the datagram path or
   by a connection being established. If another connectionless protocol is ever given state here,
   it belongs in this test, with its own measurement. */
static
BOOLEAN
WfpFlowExpires(
    _In_ const WFP_FLOW *Flow)
{
    return Flow->Protocol == IPPROTO_UDP;
}

static
ULONG64
WfpFlowLifetime(
    _In_ const WFP_FLOW *Flow)
{
    BOOLEAN Group = WfpFlowToGroup(Flow);
    ULONG Seconds = Group ? WFP_MCAST_LIFETIME : WFP_UNICAST_LIFETIME;
    ULONG Asked = Group ? Flow->McastBcastLifetime : Flow->UnicastLifetime;

    /* MEASURED in the same runs: a callout asking for an hour at the authorisation keeps its state
       over a silence that would otherwise end it, and one asking for ten seconds loses it after
       about seventeen, where the stack's own sixty would have kept it. So what a callout asks for
       is obeyed either way, and it is read in seconds. A request of zero is not a request. */
    if (Asked != 0)
    {
        Seconds = Asked;
    }
    return (ULONG64)Seconds * 10000000;
}

static
VOID
WfpUnlinkFlowLocked(
    _In_ PWFP_FLOW Flow,
    _Inout_ PLIST_ENTRY FreeList,
    _Inout_ PWFP_FLOW_CONTEXT *Removed)
{
    PWFP_FLOW_CONTEXT FlowContext;
    PLIST_ENTRY ContextEntry;

    while (!IsListEmpty(&Flow->Contexts))
    {
        ContextEntry = RemoveHeadList(&Flow->Contexts);
        FlowContext = CONTAINING_RECORD(ContextEntry, WFP_FLOW_CONTEXT, Link);
        if (FlowContext->Active != 0)
        {
            FlowContext->Removed = TRUE;
        }
        else
        {
            FlowContext->Next = *Removed;
            *Removed = FlowContext;
        }
    }
    RemoveEntryList(&Flow->Link);
    InsertTailList(FreeList, &Flow->Link);
}

static
VOID
WfpReleaseFlows(
    _Inout_ PLIST_ENTRY FreeList,
    _Inout_opt_ PWFP_FLOW_CONTEXT Removed)
{
    PWFP_FLOW_CONTEXT FlowContext;

    while (Removed != NULL)
    {
        FlowContext = Removed;
        Removed = FlowContext->Next;
        WfpDeleteFlowContext(FlowContext);
    }

    while (!IsListEmpty(FreeList))
    {
        ExFreePoolWithTag(RemoveHeadList(FreeList), WFP_TAG);
    }
}

/* Every state whose life is over goes here, on the stack's own account and with no traffic needed,
   which is how Windows ends them: the callouts holding a context on such a state are told through
   their flow delete function at the sweep. */
static KDEFERRED_ROUTINE WfpSweepFlows;

static
VOID
NTAPI
WfpSweepFlows(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    PWFP_PENDING_OPTIONS Pending;
    PWFP_FLOW_CONTEXT Removed = NULL;
    PLIST_ENTRY Entry, NextEntry;
    LIST_ENTRY FreeList, StaleList;
    ULONG64 Now;
    PWFP_FLOW Flow;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);

    InitializeListHead(&FreeList);
    InitializeListHead(&StaleList);
    Now = KeQueryInterruptTime();

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (WfpFlowExpires(Flow) && Now - Flow->LastActivity >= WfpFlowLifetime(Flow))
        {
            WfpUnlinkFlowLocked(Flow, &FreeList, &Removed);
        }
    }

    /* A request whose state was never made has no owner and nothing else to take it away: the
       endpoint it was for is already gone, so its close took away the states it had and found
       nothing of this one. Age is all there is to go on. */
    for (Entry = WfpPendingOptions.Flink; Entry != &WfpPendingOptions; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Pending = CONTAINING_RECORD(Entry, WFP_PENDING_OPTIONS, Link);
        if (Now - Pending->Recorded >= (ULONG64)WFP_PENDING_SECONDS * 10000000)
        {
            RemoveEntryList(&Pending->Link);
            InsertTailList(&StaleList, &Pending->Link);
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    while (!IsListEmpty(&StaleList))
    {
        Pending = CONTAINING_RECORD(RemoveHeadList(&StaleList), WFP_PENDING_OPTIONS, Link);
        ExFreePoolWithTag(Pending, WFP_TAG);
    }

    WfpReleaseFlows(&FreeList, Removed);
}

/* netio defines no DriverUnload and cannot be unloaded, so this timer runs for the life of the
   system and is never cancelled. If netio is ever given an unload, it must cancel this timer and
   KeFlushQueuedDpcs before anything frees WfpFlows. */
VOID
WfpFlowStartup(VOID)
{
    LARGE_INTEGER Due;

    KeInitializeDpc(&WfpSweepDpc, WfpSweepFlows, NULL);
    KeInitializeTimerEx(&WfpSweepTimer, SynchronizationTimer);
    Due.QuadPart = -(LONGLONG)WFP_SWEEP_SECONDS * 10000000;
    KeSetTimerEx(&WfpSweepTimer, Due, WFP_SWEEP_SECONDS * 1000, &WfpSweepDpc);
}

static
VOID
WfpDeleteFlows(
    _In_ ULONG64 EndpointId)
{
    PWFP_FLOW_CONTEXT Removed = NULL;
    PLIST_ENTRY Entry, NextEntry;
    LIST_ENTRY FreeList;
    PWFP_FLOW Flow;
    KIRQL OldIrql;

    InitializeListHead(&FreeList);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->EndpointId != EndpointId)
        {
            continue;
        }

        WfpUnlinkFlowLocked(Flow, &FreeList, &Removed);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    WfpReleaseFlows(&FreeList, Removed);
}

/* What a callout asked for at an authorisation that never made a state goes when the endpoint
   does, so that nothing of a closed endpoint is kept. */
static
VOID
WfpDropPendingOptions(
    _In_ ULONG64 EndpointId)
{
    PWFP_PENDING_OPTIONS Pending;
    PLIST_ENTRY Entry, NextEntry;
    LIST_ENTRY FreeList;
    KIRQL OldIrql;

    InitializeListHead(&FreeList);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpPendingOptions.Flink; Entry != &WfpPendingOptions; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Pending = CONTAINING_RECORD(Entry, WFP_PENDING_OPTIONS, Link);
        if (Pending->EndpointId == EndpointId)
        {
            RemoveEntryList(&Pending->Link);
            InsertTailList(&FreeList, &Pending->Link);
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    while (!IsListEmpty(&FreeList))
    {
        ExFreePoolWithTag(RemoveHeadList(&FreeList), WFP_TAG);
    }
}

VOID
NTAPI
WfpShimEndpointClosed(
    _In_ ULONG64 EndpointId)
{
    WfpPendCancelEndpoint(EndpointId);
    WfpDropPendingOptions(EndpointId);
    WfpRedirectRecordsClose(EndpointId);
    WfpRedirectDropEndpoint(EndpointId);
    if (!IsListEmpty(&WfpFlows))
    {
        WfpDeleteFlows(EndpointId);
    }
}

BOOLEAN
NTAPI
WfpShimDatagramActive(VOID)
{
    return WfpLayerFilters[FWPS_LAYER_ALE_FLOW_ESTABLISHED_V4] != 0 ||
           WfpLayerFilters[FWPS_LAYER_ALE_AUTH_CONNECT_V4] != 0 ||
           WfpLayerFilters[FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V4] != 0 ||
           WfpLayerFilters[FWPS_LAYER_DATAGRAM_DATA_V4] != 0;
}

static
UINT64
WfpFindFlowLocked(
    _In_ const WFP_SHIM_FLOW *Datagram,
    _Inout_ PLIST_ENTRY FreeList,
    _Inout_ PWFP_FLOW_CONTEXT *Removed)
{
    ULONG64 Now = KeQueryInterruptTime();
    PLIST_ENTRY Entry, NextEntry;
    PWFP_FLOW Flow;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->EndpointId == Datagram->EndpointId &&
            Flow->RemoteAddress == Datagram->RemoteAddress &&
            Flow->RemotePort == Datagram->RemotePort &&
            Flow->LocalAddress == Datagram->LocalAddress &&
            Flow->LocalPort == Datagram->LocalPort &&
            Flow->Protocol == Datagram->Protocol)
        {
            /* A state that has gone unused for its whole life is over: it is taken away here, so
               that the datagram which found it is authorised afresh and gets a new one. Windows
               ends such a state on the next send rather than on a timer, which is what this is. */
            if (WfpFlowExpires(Flow) && Now - Flow->LastActivity >= WfpFlowLifetime(Flow))
            {
                WfpUnlinkFlowLocked(Flow, FreeList, Removed);
                return 0;
            }

            Flow->LastActivity = Now;
            return Flow->Id;
        }
    }
    return 0;
}

static
BOOLEAN
WfpFlowExists(
    _In_ const WFP_SHIM_FLOW *Datagram)
{
    PWFP_FLOW_CONTEXT Removed = NULL;
    LIST_ENTRY FreeList;
    UINT64 FlowId;
    KIRQL OldIrql;

    InitializeListHead(&FreeList);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    FlowId = WfpFindFlowLocked(Datagram, &FreeList, &Removed);
    KeReleaseSpinLock(&WfpLock, OldIrql);

    WfpReleaseFlows(&FreeList, Removed);
    return FlowId != 0;
}

static
UINT64
WfpGetFlow(
    _In_ const WFP_SHIM_FLOW *Datagram,
    _Out_ PBOOLEAN Created)
{
    PWFP_PENDING_OPTIONS Pending, Taken = NULL;
    PWFP_FLOW_CONTEXT Removed = NULL;
    LIST_ENTRY FreeList;
    PLIST_ENTRY Entry;
    PWFP_FLOW New;
    UINT64 FlowId;
    KIRQL OldIrql;

    *Created = FALSE;
    InitializeListHead(&FreeList);
    New = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*New), WFP_TAG);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    FlowId = WfpFindFlowLocked(Datagram, &FreeList, &Removed);

    if (FlowId == 0 && New != NULL)
    {
        RtlZeroMemory(New, sizeof(*New));
        New->Id = FlowId = ++WfpNextFlowId;
        New->EndpointId = Datagram->EndpointId;
        New->LocalAddress = Datagram->LocalAddress;
        New->RemoteAddress = Datagram->RemoteAddress;
        New->LocalPort = Datagram->LocalPort;
        New->RemotePort = Datagram->RemotePort;
        New->Protocol = Datagram->Protocol;
        New->Outbound = Datagram->Outbound;
        New->Loopback = Datagram->Loopback;
        New->LastActivity = KeQueryInterruptTime();
        InitializeListHead(&New->Contexts);

        /* MEASURED on Windows 11 26100: what a callout asks for at the authorisation applies to the
           state that authorisation creates, and does not carry over to a state made later for the
           same endpoint - a request is taken once, by the state it was made for. */
        for (Entry = WfpPendingOptions.Flink; Entry != &WfpPendingOptions; Entry = Entry->Flink)
        {
            Pending = CONTAINING_RECORD(Entry, WFP_PENDING_OPTIONS, Link);
            if (Pending->EndpointId == Datagram->EndpointId)
            {
                New->MulticastStateSet = Pending->MulticastStateSet;
                New->MulticastState = Pending->MulticastState;
                New->LooseSourceMapping = Pending->LooseSourceMapping;
                New->UnicastLifetime = Pending->UnicastLifetime;
                New->McastBcastLifetime = Pending->McastBcastLifetime;
                RemoveEntryList(&Pending->Link);
                Taken = Pending;
                break;
            }
        }
        InsertTailList(&WfpFlows, &New->Link);
        New = NULL;
        *Created = TRUE;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    WfpReleaseFlows(&FreeList, Removed);
    if (Taken != NULL)
    {
        ExFreePoolWithTag(Taken, WFP_TAG);
    }
    if (New != NULL)
    {
        ExFreePoolWithTag(New, WFP_TAG);
    }
    return FlowId;
}

static
VOID
WfpSetValue32(
    _Out_ FWPS_INCOMING_VALUE0 *Value,
    _In_ UINT32 Number)
{
    Value->value.type = FWP_UINT32;
    Value->value.uint32 = Number;
}

static
VOID
WfpSetValue16(
    _Out_ FWPS_INCOMING_VALUE0 *Value,
    _In_ UINT16 Number)
{
    Value->value.type = FWP_UINT16;
    Value->value.uint16 = Number;
}

static
VOID
WfpSetValue8(
    _Out_ FWPS_INCOMING_VALUE0 *Value,
    _In_ UINT8 Number)
{
    Value->value.type = FWP_UINT8;
    Value->value.uint8 = Number;
}

static
PVOID
WfpDatagramLayerData(
    _In_opt_ PVOID Context)
{
    PWFP_DATAGRAM_DATA Data = Context;
    const WFP_SHIM_DATAGRAM *Datagram = Data->Datagram;
    UCHAR Header[80];
    ULONG HeaderLength;

    if (Datagram->Outbound)
    {
        Data->Packet = WfpCreatePacket(Datagram->TransportHeader,
                                       Datagram->TransportHeaderSize,
                                       Datagram->Data,
                                       Datagram->DataLength,
                                       0,
                                       &Datagram->Tag);
    }
    else
    {
        HeaderLength = Datagram->IpHeaderSize + Datagram->TransportHeaderSize;
        if (HeaderLength > sizeof(Header))
        {
            return NULL;
        }
        RtlCopyMemory(Header, Datagram->IpHeader, Datagram->IpHeaderSize);
        RtlCopyMemory(Header + Datagram->IpHeaderSize, Datagram->TransportHeader, Datagram->TransportHeaderSize);
        Data->Packet = WfpCreatePacket(Header,
                                       HeaderLength,
                                       Datagram->Data,
                                       Datagram->DataLength,
                                       HeaderLength,
                                       &Datagram->Tag);
    }
    return Data->Packet != NULL ? Data->Packet->NetBufferList : NULL;
}

/* A copy of the token's user, groups, restricted SIDs and privileges in nonpaged memory, as a
   TOKEN_ACCESS_INFORMATION: the ALE_USER_ID value, checked against filter conditions at any IRQL */
/* The lookup table of a SID_AND_ATTRIBUTES_HASH, as its definition lays it out: for SID i, bit i of
   entry (b & 0xF) and of entry 16 + (b >> 4), b being the low byte of its last subauthority. An
   entry has one bit per SID, so only the first SIDs are hashed. */
static
VOID
WfpSidHashInitialize(
    _In_ PSID_AND_ATTRIBUTES Sids,
    _In_ ULONG Count,
    _Out_ PSID_AND_ATTRIBUTES_HASH Hash)
{
    ULONG Index;
    UCHAR SubAuthorities, Low;

    RtlZeroMemory(Hash, sizeof(*Hash));
    Hash->SidCount = Count;
    Hash->SidAttr = Sids;
    for (Index = 0; Index < Count && Index < sizeof(SID_HASH_ENTRY) * 8; Index++)
    {
        SubAuthorities = *RtlSubAuthorityCountSid(Sids[Index].Sid);
        if (SubAuthorities == 0)
        {
            continue;
        }
        Low = (UCHAR)*RtlSubAuthoritySid(Sids[Index].Sid, SubAuthorities - 1);
        Hash->Hash[Low & 0xF] |= (SID_HASH_ENTRY)1 << Index;
        Hash->Hash[16 + (Low >> 4)] |= (SID_HASH_ENTRY)1 << Index;
    }
}

/* The mandatory policy and the AppContainer of the token, which the kernel exposes only through
   the query by handle. Left zero when they cannot be read. */
static
VOID
WfpQueryTokenPolicy(
    _In_ PACCESS_TOKEN Token,
    _Inout_ PWFP_SHIM_IDENTITY Identity)
{
    union
    {
        TOKEN_MANDATORY_POLICY Policy;
        TOKEN_APPCONTAINER_INFORMATION AppContainer;
        UCHAR Buffer[sizeof(TOKEN_APPCONTAINER_INFORMATION) + SECURITY_MAX_SID_SIZE];
    } Info;
    HANDLE Handle;
    ULONG Length;

    if (!NT_SUCCESS(ObOpenObjectByPointer(Token, OBJ_KERNEL_HANDLE, NULL, TOKEN_QUERY, NULL, KernelMode, &Handle)))
    {
        return;
    }
    if (NT_SUCCESS(ZwQueryInformationToken(Handle, TokenMandatoryPolicy, &Info, sizeof(Info.Policy), &Length)))
    {
        Identity->Access.MandatoryPolicy = Info.Policy;
    }
    if (NT_SUCCESS(ZwQueryInformationToken(Handle, TokenAppContainerSid, &Info, sizeof(Info), &Length)) &&
        Info.AppContainer.TokenAppContainer != NULL &&
        NT_SUCCESS(RtlCopySid(sizeof(Identity->PackageSid), Identity->PackageSid, Info.AppContainer.TokenAppContainer)))
    {
        Identity->Access.PackageSid = (PSID)Identity->PackageSid;
    }
    ZwClose(Handle);
}

static
BOOLEAN
WfpCaptureTokenAccess(
    _In_ PACCESS_TOKEN Token,
    _Inout_ PWFP_SHIM_IDENTITY Identity)
{
    PTOKEN_GROUPS_AND_PRIVILEGES Source, Copy;
    PTOKEN_PRIVILEGES Privileges;
    SIZE_T Length, PrivilegesOffset;
    LONG_PTR Delta;
    ULONG Index;

    if (!NT_SUCCESS(SeQueryInformationToken(Token, TokenGroupsAndPrivileges, (PVOID *)&Source)))
    {
        return FALSE;
    }
    if (Source->SidCount == 0)
    {
        ExFreePool(Source);
        return FALSE;
    }

    Length = sizeof(*Source) + Source->SidLength + Source->RestrictedSidLength + Source->PrivilegeLength;
    PrivilegesOffset = ALIGN_UP_BY(Length, sizeof(ULONG_PTR));
    Copy = ExAllocatePoolWithTag(NonPagedPoolNx,
                                 PrivilegesOffset + FIELD_OFFSET(TOKEN_PRIVILEGES, Privileges[Source->PrivilegeCount]),
                                 WFP_TAG);
    if (Copy == NULL)
    {
        ExFreePool(Source);
        return FALSE;
    }

    /* The block is self-contained: move it, then rebase its pointers */
    RtlCopyMemory(Copy, Source, Length);
    Delta = (PUCHAR)Copy - (PUCHAR)Source;
    Copy->Sids = (PSID_AND_ATTRIBUTES)((PUCHAR)Source->Sids + Delta);
    for (Index = 0; Index < Copy->SidCount; Index++)
    {
        Copy->Sids[Index].Sid = (PSID)((PUCHAR)Source->Sids[Index].Sid + Delta);
    }
    if (Copy->RestrictedSidCount != 0)
    {
        Copy->RestrictedSids = (PSID_AND_ATTRIBUTES)((PUCHAR)Source->RestrictedSids + Delta);
        for (Index = 0; Index < Copy->RestrictedSidCount; Index++)
        {
            Copy->RestrictedSids[Index].Sid = (PSID)((PUCHAR)Source->RestrictedSids[Index].Sid + Delta);
        }
    }
    if (Copy->PrivilegeCount != 0)
    {
        Copy->Privileges = (PLUID_AND_ATTRIBUTES)((PUCHAR)Source->Privileges + Delta);
    }
    Privileges = (PTOKEN_PRIVILEGES)((PUCHAR)Copy + PrivilegesOffset);
    Privileges->PrivilegeCount = Source->PrivilegeCount;
    RtlCopyMemory(Privileges->Privileges, Source->Privileges,
                  Source->PrivilegeCount * sizeof(LUID_AND_ATTRIBUTES));
    ExFreePool(Source);

    Identity->AccessStorage = Copy;
    WfpSidHashInitialize(Copy->Sids, Copy->SidCount, &Identity->SidHash);
    Identity->Access.SidHash = &Identity->SidHash;
    if (Copy->RestrictedSidCount != 0)
    {
        WfpSidHashInitialize(Copy->RestrictedSids, Copy->RestrictedSidCount, &Identity->RestrictedSidHash);
        Identity->Access.RestrictedSidHash = &Identity->RestrictedSidHash;
        Identity->Access.Flags |= TOKEN_IS_RESTRICTED;
    }
    Identity->Access.Privileges = Privileges;
    Identity->Access.AuthenticationId = Copy->AuthenticationId;
    Identity->Access.TokenType = SeTokenType(Token);
    WfpQueryTokenPolicy(Token, Identity);
    Identity->AccessBlob.size = sizeof(Identity->Access);
    Identity->AccessBlob.data = (UINT8 *)&Identity->Access;
    /* The token's user comes first */
    Identity->UserSid = Copy->Sids[0].Sid;
    return TRUE;
}

PWFP_SHIM_IDENTITY
NTAPI
WfpShimCaptureIdentity(VOID)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PUNICODE_STRING ImageName = NULL;
    PACCESS_TOKEN Token;
    PWFP_SHIM_IDENTITY Identity;
    SIZE_T PathBytes = 0;
    PWCHAR Path;
    ULONG Index;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return NULL;
    }
    Token = PsReferencePrimaryToken(Process);
    if (Token == NULL)
    {
        return NULL;
    }
    if (!NT_SUCCESS(SeLocateProcessImageName(Process, &ImageName)))
    {
        ImageName = NULL;
    }
    if (ImageName != NULL && ImageName->Length != 0)
    {
        PathBytes = ImageName->Length + sizeof(WCHAR);
    }

    Identity = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Identity) + PathBytes, WFP_TAG);
    if (Identity != NULL)
    {
        RtlZeroMemory(Identity, sizeof(*Identity));
        Identity->Signature = WFP_IDENTITY_SIGNATURE;
        Identity->References = 1;
        Identity->ProcessId = PsGetCurrentProcessId();
        if (!NT_SUCCESS(SeQuerySessionIdToken(Token, &Identity->SessionId)))
        {
            Identity->SessionId = 0;
        }
        if (PathBytes != 0)
        {
            Path = (PWCHAR)(Identity + 1);
            for (Index = 0; Index < ImageName->Length / sizeof(WCHAR); Index++)
            {
                Path[Index] = RtlDowncaseUnicodeChar(ImageName->Buffer[Index]);
            }
            Path[Index] = UNICODE_NULL;
            Identity->AppId.size = (UINT32)PathBytes;
            Identity->AppId.data = (UINT8 *)Path;
        }
        /* Without it ALE_USER_ID is absent, and a classification with a condition on it fails */
        WfpCaptureTokenAccess(Token, Identity);
        Identity->Token = Token;
        Token = NULL;
    }

    if (Token != NULL)
    {
        PsDereferencePrimaryToken(Token);
    }
    if (ImageName != NULL)
    {
        ExFreePool(ImageName);
    }
    return Identity;
}

VOID
NTAPI
WfpShimReferenceIdentity(
    _In_ PWFP_SHIM_IDENTITY Identity)
{
    InterlockedIncrement(&Identity->References);
}

VOID
NTAPI
WfpShimDereferenceIdentity(
    _In_opt_ PWFP_SHIM_IDENTITY Identity)
{
    if (Identity != NULL && InterlockedDecrement(&Identity->References) == 0)
    {
        if (Identity->AccessStorage != NULL)
        {
            ExFreePoolWithTag(Identity->AccessStorage, WFP_TAG);
        }
        PsDereferencePrimaryToken(Identity->Token);
        ExFreePoolWithTag(Identity, WFP_TAG);
    }
}

/* FWP_ACTRL_MATCH_FILTER is the right an ALE_USER_ID descriptor grants. Being matched by a
   filter is a read of it, not a write: GENERIC_READ and GENERIC_EXECUTE include it, so the
   no-write-up rule of a token below the descriptor's integrity does not take it away. */
static GENERIC_MAPPING WfpUserConditionMapping =
{
    STANDARD_RIGHTS_READ | FWP_ACTRL_MATCH_FILTER,
    STANDARD_RIGHTS_WRITE,
    STANDARD_RIGHTS_EXECUTE | FWP_ACTRL_MATCH_FILTER,
    STANDARD_RIGHTS_REQUIRED | FWP_ACTRL_MATCH_FILTER
};

/* S-1-0-0, the stand-in owner and group of a descriptor that has none. No token holds it, so
   nobody is the owner: an OWNER RIGHTS ACE in such a descriptor applies to no one. */
static const struct
{
    UCHAR Revision;
    UCHAR SubAuthorityCount;
    SID_IDENTIFIER_AUTHORITY IdentifierAuthority;
    ULONG SubAuthority[1];
} WfpNobodySid = { SID_REVISION, 1, SECURITY_NULL_SID_AUTHORITY, { SECURITY_NULL_RID } };

/* An ALE_USER_ID condition matches when the descriptor grants FWP_ACTRL_MATCH_FILTER to the
   classified user: the kernel access check of the endpoint's primary token. PASSIVE_LEVEL only;
   fails when the value is not an identity the engine supplied. */
NTSTATUS
WfpCheckUserAccess(
    _In_ const FWP_BYTE_BLOB *TokenAccess,
    _In_ const FWP_BYTE_BLOB *SecurityDescriptor,
    _Out_ PBOOLEAN Granted)
{
    PWFP_SHIM_IDENTITY Identity = CONTAINING_RECORD(TokenAccess, WFP_SHIM_IDENTITY, AccessBlob);
    SECURITY_SUBJECT_CONTEXT Subject;
    SECURITY_DESCRIPTOR Absolute;
    PSECURITY_DESCRIPTOR Relative;
    ACCESS_MASK GrantedAccess = 0;
    NTSTATUS AccessStatus;
    PSID Owner, Group;
    PACL Dacl, Sacl;
    BOOLEAN DaclPresent, SaclPresent, Defaulted;

    *Granted = FALSE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Identity->Signature != WFP_IDENTITY_SIGNATURE || Identity->AccessBlob.data != (UINT8 *)&Identity->Access ||
        Identity->Token == NULL || SecurityDescriptor->data == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* The access check needs an owner and a group; conditions usually carry only a DACL. Check
       an absolute copy that points into the condition: its DACL and SACL (mandatory label), and
       its owner and group or else the NULL SID. An owner only gains READ_CONTROL and WRITE_DAC,
       which are not the right checked here. The descriptor was validated when the filter was added. */
    Relative = (PSECURITY_DESCRIPTOR)SecurityDescriptor->data;
    if (!NT_SUCCESS(RtlCreateSecurityDescriptor(&Absolute, SECURITY_DESCRIPTOR_REVISION)) ||
        !NT_SUCCESS(RtlGetOwnerSecurityDescriptor(Relative, &Owner, &Defaulted)) ||
        !NT_SUCCESS(RtlGetGroupSecurityDescriptor(Relative, &Group, &Defaulted)) ||
        !NT_SUCCESS(RtlGetDaclSecurityDescriptor(Relative, &DaclPresent, &Dacl, &Defaulted)) ||
        !NT_SUCCESS(RtlGetSaclSecurityDescriptor(Relative, &SaclPresent, &Sacl, &Defaulted)))
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlSetOwnerSecurityDescriptor(&Absolute, Owner != NULL ? Owner : (PSID)&WfpNobodySid, FALSE);
    RtlSetGroupSecurityDescriptor(&Absolute, Group != NULL ? Group : (PSID)&WfpNobodySid, FALSE);
    RtlSetDaclSecurityDescriptor(&Absolute, DaclPresent, Dacl, FALSE);
    if (SaclPresent)
    {
        RtlSetSaclSecurityDescriptor(&Absolute, TRUE, Sacl, FALSE);
    }

    RtlZeroMemory(&Subject, sizeof(Subject));
    Subject.PrimaryToken = Identity->Token;
    Subject.ImpersonationLevel = SecurityAnonymous;
    *Granted = SeAccessCheck(&Absolute,
                             &Subject,
                             FALSE,
                             FWP_ACTRL_MATCH_FILTER,
                             0,
                             NULL,
                             &WfpUserConditionMapping,
                             UserMode,
                             &GrantedAccess,
                             &AccessStatus);
    return STATUS_SUCCESS;
}

/* App id and process id of a classification: from the identity captured when the endpoint was
   created (any IRQL, no allocation, immune to process id reuse), else by looking the process up
   at PASSIVE_LEVEL. Release with WfpFreeProcessPath. */
static
BOOLEAN
WfpGetProcessPath(
    _In_opt_ PWFP_SHIM_IDENTITY Identity,
    _Inout_ PHANDLE ProcessIdInOut,
    _Out_ FWP_BYTE_BLOB *Path)
{
    HANDLE ProcessId = *ProcessIdInOut;
    PUNICODE_STRING ImageName = NULL;
    PEPROCESS Process;
    PWCHAR Buffer;
    ULONG Index;

    Path->size = 0;
    Path->data = NULL;
    if (Identity != NULL)
    {
        *ProcessIdInOut = Identity->ProcessId;
        *Path = Identity->AppId;
        return Path->data != NULL;
    }
    if (ProcessId == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !NT_SUCCESS(PsLookupProcessByProcessId(ProcessId, &Process)))
    {
        return FALSE;
    }

    if (!NT_SUCCESS(SeLocateProcessImageName(Process, &ImageName)))
    {
        ImageName = NULL;
    }
    ObDereferenceObject(Process);
    if (ImageName == NULL)
    {
        return FALSE;
    }

    if (ImageName->Length != 0)
    {
        Buffer = ExAllocatePoolWithTag(NonPagedPoolNx, ImageName->Length + sizeof(WCHAR), WFP_TAG);
        if (Buffer != NULL)
        {
            for (Index = 0; Index < ImageName->Length / sizeof(WCHAR); Index++)
            {
                Buffer[Index] = RtlDowncaseUnicodeChar(ImageName->Buffer[Index]);
            }
            Buffer[Index] = UNICODE_NULL;
            Path->size = ImageName->Length + sizeof(WCHAR);
            Path->data = (UINT8 *)Buffer;
        }
    }
    ExFreePool(ImageName);
    return Path->data != NULL;
}

static
VOID
WfpSetUserId(
    _Out_ FWPS_INCOMING_VALUE0 *Value,
    _In_opt_ PWFP_SHIM_IDENTITY Identity)
{
    if (Identity != NULL && Identity->AccessBlob.data != NULL)
    {
        Value->value.type = FWP_TOKEN_ACCESS_INFORMATION_TYPE;
        Value->value.tokenAccessInformation = &Identity->AccessBlob;
    }
}

static
VOID
WfpFreeProcessPath(
    _In_opt_ PWFP_SHIM_IDENTITY Identity,
    _In_ FWP_BYTE_BLOB *Path)
{
    if (Identity == NULL && Path->data != NULL)
    {
        ExFreePoolWithTag(Path->data, WFP_TAG);
    }
}

static
BOOLEAN
WfpClassifyFlowEstablished(
    _In_ const WFP_SHIM_FLOW *Flow,
    _In_ UINT64 FlowId)
{
    KIRQL DataPathIrql;
    BOOLEAN DataPathRaised;
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_MAX];
    FWPS_INCOMING_METADATA_VALUES0 Metadata;
    FWPS_CLASSIFY_OUT0 ClassifyOut;
    FWP_BYTE_BLOB ProcessPath;
    HANDLE ProcessId = Flow->ProcessId;
    BOOLEAN HavePath;
    UINT64 Interface = (UINT64)Flow->InterfaceType << 48;

    if (WfpLayerFilters[FWPS_LAYER_ALE_FLOW_ESTABLISHED_V4] == 0)
    {
        return TRUE;
    }

    RtlZeroMemory(Values, sizeof(Values));
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_ADDRESS], Flow->LocalAddress);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_PORT], Flow->LocalPort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_PROTOCOL], Flow->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_REMOTE_ADDRESS], Flow->RemoteAddress);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_REMOTE_PORT], Flow->RemotePort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_DESTINATION_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
    Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_DIRECTION],
                  Flow->Outbound ? FWP_DIRECTION_OUTBOUND : FWP_DIRECTION_INBOUND);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_INTERFACE_TYPE], Flow->InterfaceType);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_TUNNEL_TYPE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_FLAGS], Flow->Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    RtlZeroMemory(&Metadata, sizeof(Metadata));
    Metadata.currentMetadataValues = FWPS_METADATA_FIELD_FLOW_HANDLE |
                                     FWPS_METADATA_FIELD_COMPARTMENT_ID |
                                     FWPS_METADATA_FIELD_TRANSPORT_ENDPOINT_HANDLE;
    Metadata.flowHandle = FlowId;
    Metadata.compartmentId = WFP_COMPARTMENT_ID;
    Metadata.transportEndpointHandle = Flow->EndpointId;
    HavePath = WfpGetProcessPath(Flow->Identity, &ProcessId, &ProcessPath);
    if (ProcessId != NULL)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_PROCESS_ID;
        Metadata.processId = (UINT64)(ULONG_PTR)ProcessId;
    }
    if (HavePath)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_PROCESS_PATH;
        Metadata.processPath = &ProcessPath;
        Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_ALE_APP_ID].value.type = FWP_BYTE_BLOB_TYPE;
        Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_ALE_APP_ID].value.byteBlob = &ProcessPath;
    }
    WfpSetUserId(&Values[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_ALE_USER_ID], Flow->Identity);

    DataPathRaised = WfpEnterDataPath(&DataPathIrql);
    WfpClassify(FWPS_LAYER_ALE_FLOW_ESTABLISHED_V4,
                Values,
                FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_MAX,
                &Metadata,
                FlowId,
                NULL,
                NULL,
                &ClassifyOut);
    WfpLeaveDataPath(DataPathRaised, DataPathIrql);
    WfpFreeProcessPath(Flow->Identity, &ProcessPath);
    return ClassifyOut.actionType != FWP_ACTION_BLOCK;
}

static
BOOLEAN
WfpAuthorize(
    _In_ UINT16 LayerId,
    _Inout_updates_(ValueCount) FWPS_INCOMING_VALUE0 *Values,
    _In_ ULONG ValueCount,
    _In_ ULONG AppIdField,
    _In_ ULONG UserIdField,
    _In_ ULONG64 EndpointId,
    _In_opt_ HANDLE ProcessId,
    _In_opt_ PWFP_SHIM_IDENTITY Identity,
    _Inout_opt_ PWFP_CLASSIFY_CONTEXT Context)
{
    FWPS_INCOMING_METADATA_VALUES0 Metadata;
    FWPS_CLASSIFY_OUT0 ClassifyOut;
    FWP_BYTE_BLOB ProcessPath;
    BOOLEAN HavePath;

    RtlZeroMemory(&Metadata, sizeof(Metadata));
    Metadata.currentMetadataValues = FWPS_METADATA_FIELD_COMPARTMENT_ID |
                                     FWPS_METADATA_FIELD_TRANSPORT_ENDPOINT_HANDLE;
    Metadata.compartmentId = WFP_COMPARTMENT_ID;
    Metadata.transportEndpointHandle = EndpointId;
    HavePath = WfpGetProcessPath(Identity, &ProcessId, &ProcessPath);
    if (ProcessId != NULL)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_PROCESS_ID;
        Metadata.processId = (UINT64)(ULONG_PTR)ProcessId;
    }
    if (HavePath)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_PROCESS_PATH;
        Metadata.processPath = &ProcessPath;
        Values[AppIdField].value.type = FWP_BYTE_BLOB_TYPE;
        Values[AppIdField].value.byteBlob = &ProcessPath;
    }
    WfpSetUserId(&Values[UserIdField], Identity);

    if (Context != NULL && Context->CanPend)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_COMPLETION_HANDLE;
        Metadata.completionHandle = Context;
    }
    if (Context != NULL && Context->RedirectRecords != NULL)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_REDIRECT_RECORD_HANDLE;
        Metadata.redirectRecords = Context->RedirectRecords;
    }

    WfpClassifyEx(LayerId, Values, ValueCount, &Metadata, 0, NULL, NULL, Context, &ClassifyOut);
    WfpFreeProcessPath(Identity, &ProcessPath);
    return ClassifyOut.actionType != FWP_ACTION_BLOCK;
}

/* ALE_BIND_REDIRECT_V4, before ALE_RESOURCE_ASSIGNMENT_V4. As on Windows 11 26100 its verdict does
   not decide the bind (a BLOCK there does not fail it); a callout may pend the classify there,
   which holds the bind until the completion. Called at PASSIVE_LEVEL from the address open. */
static
VOID
WfpClassifyBindRedirect(
    _In_ const WFP_SHIM_ENDPOINT *Endpoint)
{
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_MAX];
    WFP_CLASSIFY_CONTEXT Context;
    WFP_PEND_VERDICT Verdict;
    WFP_PEND_RESUME Resume;

    if (WfpLayerFilters[FWPS_LAYER_ALE_BIND_REDIRECT_V4] == 0 || Endpoint->Raw ||
        (Endpoint->Protocol != IPPROTO_TCP && Endpoint->Protocol != IPPROTO_UDP))
    {
        return;
    }
    RtlZeroMemory(Values, sizeof(Values));
    if (!Endpoint->WildcardAddress)
    {
        WfpSetValue32(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_IP_LOCAL_ADDRESS], Endpoint->LocalAddress);
        WfpSetValue8(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    }
    else
    {
        WfpSetValue32(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_IP_LOCAL_ADDRESS], 0);
    }
    WfpSetValue16(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_IP_LOCAL_PORT], Endpoint->LocalPort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_IP_PROTOCOL], Endpoint->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_FLAGS], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_BIND_REDIRECT_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    RtlZeroMemory(&Context, sizeof(Context));
    Context.Magic = WFP_CLASSIFY_CONTEXT_MAGIC;
    Context.CanPend = TRUE;
    Context.Key.LayerId = FWPS_LAYER_ALE_BIND_REDIRECT_V4;
    Context.Key.EndpointId = Endpoint->EndpointId;
    RtlCopyMemory(Context.Key.LocalAddress, &Endpoint->LocalAddress, sizeof(Endpoint->LocalAddress));
    Context.Key.LocalPort = Endpoint->LocalPort;
    Context.Key.Protocol = Endpoint->Protocol;
    (VOID)WfpAuthorize(FWPS_LAYER_ALE_BIND_REDIRECT_V4,
                       Values,
                       FWPS_FIELD_ALE_BIND_REDIRECT_V4_MAX,
                       FWPS_FIELD_ALE_BIND_REDIRECT_V4_ALE_APP_ID,
                       FWPS_FIELD_ALE_BIND_REDIRECT_V4_ALE_USER_ID,
                       Endpoint->EndpointId,
                       Endpoint->ProcessId,
                       Endpoint->Identity,
                       &Context);
    if (Context.Handle != 0 && WfpPendIsPended(&Context))
    {
        /* Whatever the outcome, completed or cancelled, the bind goes on: its verdict is not used */
        (VOID)WfpPendWait(Context.Handle, TRUE, &Verdict, &Resume);
    }
}

BOOLEAN
NTAPI
WfpShimAuthorizeBind(
    _In_ const WFP_SHIM_ENDPOINT *Endpoint)
{
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_MAX];
    UINT64 Interface = (UINT64)Endpoint->InterfaceType << 48;
    UINT32 Flags = 0;

    WfpClassifyBindRedirect(Endpoint);
    if (WfpLayerFilters[FWPS_LAYER_ALE_RESOURCE_ASSIGNMENT_V4] == 0)
    {
        return TRUE;
    }

    RtlZeroMemory(Values, sizeof(Values));
    if (Endpoint->WildcardPort)
    {
        Flags |= FWP_CONDITION_FLAG_IS_WILDCARD_BIND;
    }
    if (Endpoint->WildcardAddress && Endpoint->WildcardPort)
    {
        WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_LOCAL_ADDRESS], 0);
    }
    else if (!Endpoint->WildcardAddress)
    {
        WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_LOCAL_ADDRESS], Endpoint->LocalAddress);
        WfpSetValue8(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
        Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
        Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
    }
    if (Endpoint->Raw)
    {
        Flags |= FWP_CONDITION_FLAG_IS_RAW_ENDPOINT;
    }
    WfpSetValue16(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_LOCAL_PORT], Endpoint->LocalPort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_IP_PROTOCOL], Endpoint->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_ALE_PROMISCUOUS_MODE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_FLAGS], Flags);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_INTERFACE_TYPE], Endpoint->InterfaceType);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_TUNNEL_TYPE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    return WfpAuthorize(FWPS_LAYER_ALE_RESOURCE_ASSIGNMENT_V4,
                        Values,
                        FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_MAX,
                        FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_ALE_APP_ID,
                        FWPS_FIELD_ALE_RESOURCE_ASSIGNMENT_V4_ALE_USER_ID,
                        Endpoint->EndpointId,
                        Endpoint->ProcessId,
                        Endpoint->Identity,
                        NULL);
}

BOOLEAN
NTAPI
WfpShimAuthorizeListen(
    _In_ const WFP_SHIM_ENDPOINT *Endpoint)
{
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_MAX];
    UINT64 Interface = (UINT64)Endpoint->InterfaceType << 48;

    if (WfpLayerFilters[FWPS_LAYER_ALE_AUTH_LISTEN_V4] == 0)
    {
        return TRUE;
    }

    RtlZeroMemory(Values, sizeof(Values));
    if (!Endpoint->WildcardAddress)
    {
        WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_IP_LOCAL_ADDRESS], Endpoint->LocalAddress);
        WfpSetValue8(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
        Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
        Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
    }
    WfpSetValue16(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_IP_LOCAL_PORT], Endpoint->LocalPort);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_FLAGS], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_INTERFACE_TYPE], Endpoint->InterfaceType);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_TUNNEL_TYPE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_LISTEN_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    return WfpAuthorize(FWPS_LAYER_ALE_AUTH_LISTEN_V4,
                        Values,
                        FWPS_FIELD_ALE_AUTH_LISTEN_V4_MAX,
                        FWPS_FIELD_ALE_AUTH_LISTEN_V4_ALE_APP_ID,
                        FWPS_FIELD_ALE_AUTH_LISTEN_V4_ALE_USER_ID,
                        Endpoint->EndpointId,
                        Endpoint->ProcessId,
                        Endpoint->Identity,
                        NULL);
}

static
BOOLEAN
WfpAuthorizeConnect(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Inout_opt_ PWFP_CLASSIFY_CONTEXT Context,
    _In_ BOOLEAN Reauthorize)
{
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_MAX];
    UINT64 Interface = (UINT64)Flow->InterfaceType << 48;
    BOOLEAN Permitted;

    RtlZeroMemory(Values, sizeof(Values));
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_LOCAL_ADDRESS], Flow->LocalAddress);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_LOCAL_PORT], Flow->LocalPort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_PROTOCOL], Flow->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_REMOTE_ADDRESS], Flow->RemoteAddress);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_REMOTE_PORT], Flow->RemotePort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_DESTINATION_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
    Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_FLAGS],
                  (Flow->Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0) |
                  (Reauthorize ? FWP_CONDITION_FLAG_IS_REAUTHORIZE : 0));
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_INTERFACE_TYPE], Flow->InterfaceType);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_TUNNEL_TYPE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_INTERFACE_INDEX], Flow->InterfaceIndex);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_SUB_INTERFACE_INDEX], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_CONNECT_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    /* A connection redirected with a target process carries its redirect records here (as on
       Windows 11 26100) */
    if (Context != NULL)
    {
        Context->RedirectRecords = WfpRedirectRecordsFind(Flow->EndpointId);
    }
    Permitted = WfpAuthorize(FWPS_LAYER_ALE_AUTH_CONNECT_V4,
                             Values,
                             FWPS_FIELD_ALE_AUTH_CONNECT_V4_MAX,
                             FWPS_FIELD_ALE_AUTH_CONNECT_V4_ALE_APP_ID,
                             FWPS_FIELD_ALE_AUTH_CONNECT_V4_ALE_USER_ID,
                             Flow->EndpointId,
                             Flow->ProcessId,
                             Flow->Identity,
                             Context);
    if (Context != NULL)
    {
        WfpRedirectRecordsRelease(Context->RedirectRecords);
        Context->RedirectRecords = NULL;
    }
    return Permitted;
}

static
BOOLEAN
WfpAuthorizeRecvAccept(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Inout_opt_ PWFP_CLASSIFY_CONTEXT Context,
    _In_ BOOLEAN Reauthorize)
{
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_MAX];
    UINT64 Interface = (UINT64)Flow->InterfaceType << 48;

    RtlZeroMemory(Values, sizeof(Values));
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_LOCAL_ADDRESS], Flow->LocalAddress);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_LOCAL_PORT], Flow->LocalPort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_PROTOCOL], Flow->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_REMOTE_ADDRESS], Flow->RemoteAddress);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_REMOTE_PORT], Flow->RemotePort);
    Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
    Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_FLAGS],
                  (Flow->Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0) |
                  (Reauthorize ? FWP_CONDITION_FLAG_IS_REAUTHORIZE : 0));
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_INTERFACE_TYPE], Flow->InterfaceType);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_TUNNEL_TYPE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_INTERFACE_INDEX], Flow->InterfaceIndex);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_SUB_INTERFACE_INDEX], 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    return WfpAuthorize(FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V4,
                        Values,
                        FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_MAX,
                        FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_ALE_APP_ID,
                        FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_ALE_USER_ID,
                        Flow->EndpointId,
                        Flow->ProcessId,
                        Flow->Identity,
                        Context);
}

static
BOOLEAN
WfpAuthorizeActive(
    _In_ BOOLEAN Outbound)
{
    return WfpLayerFilters[Outbound ? FWPS_LAYER_ALE_AUTH_CONNECT_V4 : FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V4] != 0;
}

static
VOID
WfpInitClassifyContext(
    _Out_ PWFP_CLASSIFY_CONTEXT Context,
    _In_ const WFP_SHIM_FLOW *Flow,
    _In_ BOOLEAN CanPend);

/* ALE_CONNECT_REDIRECT_V4, before ALE_AUTH_CONNECT. As on Windows 11 26100 its verdict does not
   decide the connect (a BLOCK there does not fail it); a callout may pend the classify there,
   which holds the connect until the completion. Returns the pended handle, 0 = none. *Denied is
   set when a callout applied the connect request without a target process: as on Windows 11
   26100 the connect then fails at once, whatever the request says. Target, when given, receives
   the remote of a request applied with a target process: as on Windows 11 26100 the connection
   then goes there, whichever process the target names. */
static
UINT64
WfpClassifyConnectRedirect(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PBOOLEAN Denied,
    _Out_opt_ PWFP_SHIM_REDIRECT Target)
{
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_MAX];
    WFP_CLASSIFY_CONTEXT Context;
    WFP_CONNECT_REDIRECT Redirect;
    SOCKADDR_IN *Address;
    BOOLEAN Pended;

    *Denied = FALSE;
    if (WfpLayerFilters[FWPS_LAYER_ALE_CONNECT_REDIRECT_V4] == 0 || Flow->Protocol != IPPROTO_TCP)
    {
        return 0;
    }
    RtlZeroMemory(Values, sizeof(Values));
    WfpSetValue32(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_LOCAL_ADDRESS], Flow->LocalAddress);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_LOCAL_PORT], Flow->LocalPort);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_PROTOCOL], Flow->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_REMOTE_ADDRESS], Flow->RemoteAddress);
    WfpSetValue8(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_DESTINATION_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue16(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_REMOTE_PORT], Flow->RemotePort);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_FLAGS],
                  Flow->Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0);
    WfpSetValue32(&Values[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    RtlZeroMemory(&Redirect, sizeof(Redirect));
    Address = (SOCKADDR_IN *)&Redirect.Original.localAddressAndPort;
    Address->sin_family = AF_INET;
    Address->sin_port = RtlUshortByteSwap(Flow->LocalPort);
    Address->sin_addr.s_addr = RtlUlongByteSwap(Flow->LocalAddress);
    Address = (SOCKADDR_IN *)&Redirect.Original.remoteAddressAndPort;
    Address->sin_family = AF_INET;
    Address->sin_port = RtlUshortByteSwap(Flow->RemotePort);
    Address->sin_addr.s_addr = RtlUlongByteSwap(Flow->RemoteAddress);

    WfpInitClassifyContext(&Context, Flow, TRUE);
    Context.Key.LayerId = FWPS_LAYER_ALE_CONNECT_REDIRECT_V4;
    WfpRedirectBegin(&Redirect, &Context);
    (VOID)WfpAuthorize(FWPS_LAYER_ALE_CONNECT_REDIRECT_V4,
                       Values,
                       FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_MAX,
                       FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_ALE_APP_ID,
                       FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_ALE_USER_ID,
                       Flow->EndpointId,
                       Flow->ProcessId,
                       Flow->Identity,
                       &Context);
    Pended = Context.Handle != 0 && WfpPendIsPended(&Context);
    if (Target != NULL && !Pended && Redirect.Applied && Redirect.TargetPid != 0 &&
        Redirect.Remote.ss_family == AF_INET)
    {
        WfpRedirectRecordsCreate(&Redirect, Flow->EndpointId);
    }
    else
    {
        WfpRedirectRecordsClose(Flow->EndpointId);
    }
    if (Pended && Target != NULL)
    {
        /* A worker may still redirect the connection before it completes the classify */
        WfpRedirectKeep(&Redirect, Context.Handle, Flow->EndpointId);
    }
    else
    {
        WfpRedirectEnd(&Redirect);
    }
    /* A classify that also pended waits for its completion as before */
    *Denied = !Pended && Redirect.Applied && Redirect.TargetPid == 0;
    if (Target != NULL && !Pended && Redirect.Applied && Redirect.TargetPid != 0 &&
        Redirect.Remote.ss_family == AF_INET)
    {
        Address = (SOCKADDR_IN *)&Redirect.Remote;
        Target->Redirected = TRUE;
        Target->RemoteAddress = RtlUlongByteSwap(Address->sin_addr.s_addr);
        Target->RemotePort = RtlUshortByteSwap(Address->sin_port);
    }
    return Pended ? Context.Handle : 0;
}

static
VOID
WfpInitClassifyContext(
    _Out_ PWFP_CLASSIFY_CONTEXT Context,
    _In_ const WFP_SHIM_FLOW *Flow,
    _In_ BOOLEAN CanPend)
{
    RtlZeroMemory(Context, sizeof(*Context));
    Context->Magic = WFP_CLASSIFY_CONTEXT_MAGIC;
    Context->CanPend = CanPend;
    Context->Key.LayerId = Flow->Outbound ? FWPS_LAYER_ALE_AUTH_CONNECT_V4 : FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V4;
    Context->Key.EndpointId = Flow->EndpointId;
    RtlCopyMemory(Context->Key.LocalAddress, &Flow->LocalAddress, sizeof(Flow->LocalAddress));
    RtlCopyMemory(Context->Key.RemoteAddress, &Flow->RemoteAddress, sizeof(Flow->RemoteAddress));
    Context->Key.LocalPort = Flow->LocalPort;
    Context->Key.RemotePort = Flow->RemotePort;
    Context->Key.Protocol = Flow->Protocol;
}

/* One classification of an ALE connection authorization; *Handle is set when a callout pended,
   and the classification is then not permitted. Resume: the completed verdict of an earlier
   pended classification, standing in for the callout of its filter. */
static
BOOLEAN
WfpAuthorizeConnectionOnce(
    _In_ const WFP_SHIM_FLOW *Flow,
    _In_ BOOLEAN CanPend,
    _In_ BOOLEAN Reauthorize,
    _In_opt_ const WFP_PEND_RESUME *Resume,
    _Out_ PUINT64 Handle,
    _Out_opt_ PUINT64 StandingBlock)
{
    WFP_CLASSIFY_CONTEXT Context;
    BOOLEAN Permitted;

    WfpInitClassifyContext(&Context, Flow, CanPend);
    Context.Resume = Resume;
    Permitted = Flow->Outbound ? WfpAuthorizeConnect(Flow, &Context, Reauthorize)
                               : WfpAuthorizeRecvAccept(Flow, &Context, Reauthorize);
    *Handle = (Context.Handle != 0 && WfpPendIsPended(&Context)) ? Context.Handle : 0;
    if (StandingBlock != NULL)
    {
        *StandingBlock = (*Handle != 0) ? Context.StandingBlock : 0;
    }
    return Permitted && *Handle == 0;
}

/* The first classification of an operation pended under a BLOCK: the record that goes with the
   context carries it. Stored while the engine still holds the context, before anyone waits. */
static
VOID
WfpPendStoreStanding(
    _In_ UINT64 Handle,
    _In_ UINT64 StandingBlock)
{
    WFP_PEND_RESUME First;

    if (Handle == 0 || StandingBlock == 0)
    {
        return;
    }
    RtlZeroMemory(&First, sizeof(First));
    First.StandingBlock = StandingBlock;
    WfpPendStoreResume(Handle, &First);
}

/* A pended verdict is never applied on its own. The operation is classified again:
   - after a completed classify, with the same flags as the classification that pended, and
     every verdict completed so far for the operation standing in for its own filter's callout,
     so blocks decided before it, the filters of lower sublayers and the overflow rule still
     apply, and filters that match only a first classification still match;
   - after FwpsCompleteOperation0, or a completion without a verdict, as a reauthorization:
     every callout is asked again, and the verdicts so far are dropped.
   That classification may pend again; the verdicts so far go with the new context, and after
   WFP_PEND_MAX_REPENDS the operation fails closed and only that context is dropped. */
static
BOOLEAN
WfpClassifyAgain(
    _In_ const WFP_SHIM_FLOW *Flow,
    _In_ WFP_PEND_OUTCOME Outcome,
    _In_ const WFP_PEND_VERDICT *Verdict,
    _Inout_ PWFP_PEND_RESUME Resume,
    _Out_ PUINT64 Handle)
{
    ULONG Index;
    UINT64 StandingBlock;

    *Handle = 0;
    if (Outcome == WfpPendReauthorize)
    {
        Resume->Count = 0;
        Resume->Reauthorize = TRUE;
    }
    else
    {
        for (Index = 0; Index < Resume->Count; Index++)
        {
            if (Resume->Verdicts[Index].FilterId == Verdict->FilterId &&
                Resume->Verdicts[Index].CalloutId == Verdict->CalloutId)
            {
                break;
            }
        }
        if (Index == Resume->Count)
        {
            if (Resume->Count == WFP_PEND_MAX_VERDICTS)
            {
                return FALSE;
            }
            Resume->Count++;
        }
        Resume->Verdicts[Index] = *Verdict;
    }

    if (WfpAuthorizeConnectionOnce(Flow, TRUE, Resume->Reauthorize,
                                   (Resume->Count != 0 || Resume->StandingBlock != 0) ? Resume : NULL,
                                   Handle, &StandingBlock))
    {
        return TRUE;
    }
    if (*Handle != 0)
    {
        /* Pended again: bounded, so that a callout that always pends cannot hold the operation
           forever */
        if (++Resume->Repends > WFP_PEND_MAX_REPENDS)
        {
            WfpPendDrop(*Handle);
            *Handle = 0;
            return FALSE;
        }
        if (StandingBlock != 0)
        {
            Resume->StandingBlock = StandingBlock;
        }
        WfpPendStoreResume(*Handle, Resume);
    }
    return FALSE;
}

/* Apply the outcome of a pended context; may classify again and pend again */
static
BOOLEAN
WfpResolvePended(
    _In_ const WFP_SHIM_FLOW *Flow,
    _In_ UINT64 Handle,
    _In_ BOOLEAN CanWait)
{
    WFP_PEND_OUTCOME Outcome;
    WFP_PEND_VERDICT Verdict;
    WFP_PEND_RESUME Resume;

    for (;;)
    {
        Outcome = WfpPendWait(Handle, CanWait, &Verdict, &Resume);
        if (Outcome != WfpPendCompleted && Outcome != WfpPendReauthorize)
        {
            /* Cancelled (fail closed), or still pending (inbound: absorbed) */
            return FALSE;
        }
        if (WfpClassifyAgain(Flow, Outcome, &Verdict, &Resume, &Handle))
        {
            return TRUE;
        }
        if (Handle == 0)
        {
            return FALSE;
        }
    }
}

BOOLEAN
NTAPI
WfpShimAuthorizeConnection(
    _In_ const WFP_SHIM_FLOW *Flow)
{
    WFP_CLASSIFY_CONTEXT Lookup;
    UINT64 Handle, StandingBlock;

    if (!WfpAuthorizeActive(Flow->Outbound))
    {
        return TRUE;
    }
    if (Flow->Outbound)
    {
        /* This caller cannot wait: a callout's attempt to pend fails with STATUS_FWP_CANNOT_PEND */
        return WfpAuthorizeConnectionOnce(Flow, FALSE, FALSE, NULL, &Handle, NULL);
    }

    /* Inbound SYN on the tcpip thread: a pended verdict absorbs the SYN; the peer's
       retransmission, the same flow tuple, finds the context and applies its outcome */
    WfpInitClassifyContext(&Lookup, Flow, TRUE);
    Handle = WfpPendFindInbound(&Lookup.Key);
    if (Handle != 0)
    {
        return WfpResolvePended(Flow, Handle, FALSE);
    }
    if (WfpAuthorizeConnectionOnce(Flow, TRUE, FALSE, NULL, &Handle, &StandingBlock))
    {
        return TRUE;
    }
    WfpPendStoreStanding(Handle, StandingBlock);
    return Handle != 0 ? WfpResolvePended(Flow, Handle, FALSE) : FALSE;
}

/* The first ALE_AUTH_CONNECT classification of an outbound connect */
static
BOOLEAN
WfpAuthorizeConnectFirst(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PUINT64 PendHandle)
{
    UINT64 Handle, StandingBlock;
    BOOLEAN Permitted;

    *PendHandle = 0;
    if (!WfpAuthorizeActive(TRUE))
    {
        return TRUE;
    }
    Permitted = WfpAuthorizeConnectionOnce(Flow, TRUE, FALSE, NULL, &Handle, &StandingBlock);
    WfpPendStoreStanding(Handle, StandingBlock);
    *PendHandle = Handle;
    return Permitted;
}

/* Redirect NULL: a caller that cannot send the connection elsewhere; it goes on unchanged */
static
BOOLEAN
WfpAuthorizeConnectRedirected(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PULONG64 PendHandle,
    _Out_opt_ PWFP_SHIM_REDIRECT Redirect)
{
    WFP_SHIM_FLOW Redirected;
    UINT64 Handle;
    BOOLEAN Denied;

    *PendHandle = 0;
    if (Redirect != NULL)
    {
        RtlZeroMemory(Redirect, sizeof(*Redirect));
    }
    if (Flow->Outbound)
    {
        Handle = WfpClassifyConnectRedirect(Flow, &Denied, Redirect);
        if (Denied)
        {
            return FALSE;
        }
        if (Redirect != NULL && Redirect->Redirected)
        {
            /* ALE_AUTH_CONNECT is classified for the new remote only (as on Windows 11 26100) */
            Redirected = *Flow;
            Redirected.RemoteAddress = Redirect->RemoteAddress;
            Redirected.RemotePort = Redirect->RemotePort;
            Flow = &Redirected;
        }
        if (Handle != 0)
        {
            WFP_PEND_RESUME Redirect;

            RtlZeroMemory(&Redirect, sizeof(Redirect));
            Redirect.Redirect = TRUE;
            WfpPendStoreResume(Handle, &Redirect);
            *PendHandle = Handle;
            return FALSE;
        }
    }
    if (!Flow->Outbound)
    {
        return !WfpAuthorizeActive(FALSE) || WfpShimAuthorizeConnection(Flow);
    }
    return WfpAuthorizeConnectFirst(Flow, PendHandle);
}

BOOLEAN
NTAPI
WfpShimAuthorizeConnect2(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PULONG64 PendHandle)
{
    return WfpAuthorizeConnectRedirected(Flow, PendHandle, NULL);
}

BOOLEAN
NTAPI
WfpShimAuthorizeConnect3(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PULONG64 PendHandle,
    _Out_ PWFP_SHIM_REDIRECT Redirect)
{
    return WfpAuthorizeConnectRedirected(Flow, PendHandle, Redirect);
}

BOOLEAN
NTAPI
WfpShimBeginConnectWait(
    _In_ ULONG64 PendHandle,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait)
{
    KeInitializeEvent(&Wait->Waiter.Event, NotificationEvent, FALSE);
    Wait->Handle = PendHandle;
    Wait->Repends = 0;
    return WfpPendAttach(PendHandle, &Wait->Waiter);
}

/* A connect redirect classify that pended has been completed: what a worker applied meanwhile
   takes effect now, as when the classify applies it before it returns. With a target process
   the connection goes to the written remote and carries the redirect records (as on Windows 11
   26100); without one the connect fails, as without the pend (not measured after a pend).
   FALSE: the connect fails. */
static
BOOLEAN
WfpRedirectResume(
    _Inout_ PWFP_SHIM_FLOW Flow,
    _In_ UINT64 Handle,
    _In_ BOOLEAN CanRedirect)
{
    PWFP_CONNECT_REDIRECT Kept = WfpRedirectTake(Handle);
    BOOLEAN Go = TRUE;

    if (Kept == NULL)
    {
        return TRUE;
    }
    if (Kept->Applied && Kept->TargetPid == 0)
    {
        Go = FALSE;
    }
    else if (Kept->Applied && !CanRedirect)
    {
        DPRINT("WFP: connect redirect after a pend not applied: the caller cannot redirect\n");
    }
    else if (Kept->Applied && Kept->Remote.ss_family == AF_INET)
    {
        SOCKADDR_IN *Address = (SOCKADDR_IN *)&Kept->Remote;

        Flow->RemoteAddress = RtlUlongByteSwap(Address->sin_addr.s_addr);
        Flow->RemotePort = RtlUshortByteSwap(Address->sin_port);
        WfpRedirectRecordsCreate(Kept, Flow->EndpointId);
    }
    WfpRedirectFree(Kept);
    return Go;
}

/* The connect request is not blocked while a callout holds its verdict: the transport returns
   it pending (so the caller's locks are free and the request can be cancelled) and finishes it
   here once the waiter has been notified */
static
WFP_SHIM_CONNECT_RESULT
WfpFinishConnectWait(
    _Inout_ PWFP_SHIM_FLOW Flow,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait,
    _In_ BOOLEAN CanRedirect)
{
    WFP_PEND_OUTCOME Outcome;
    WFP_PEND_VERDICT Verdict;
    WFP_PEND_RESUME Resume;
    UINT64 Handle, Pended = Wait->Handle;

    Outcome = WfpPendWait(Wait->Handle, FALSE, &Verdict, &Resume);
    switch (Outcome)
    {
        case WfpPendCompleted:
        case WfpPendReauthorize:
            if (Resume.Redirect)
            {
                /* The connect redirect classify ended, whatever its verdict: now the first
                   ALE_AUTH_CONNECT classification, for the remote a worker may have written */
                if (!WfpRedirectResume(Flow, Pended, CanRedirect))
                {
                    return WfpShimConnectBlock;
                }
                if (WfpAuthorizeConnectFirst(Flow, &Handle))
                {
                    return WfpShimConnectPermit;
                }
            }
            else if (WfpClassifyAgain(Flow, Outcome, &Verdict, &Resume, &Handle))
            {
                return WfpShimConnectPermit;
            }
            if (Handle == 0)
            {
                return WfpShimConnectBlock;
            }
            /* Pended again (within the bound WfpClassifyAgain keeps) */
            Wait->Repends = Resume.Repends;
            Wait->Handle = Handle;
            if (WfpPendAttach(Handle, &Wait->Waiter))
            {
                return WfpShimConnectPending;
            }
            WfpPendCancelEndpoint(Flow->EndpointId);
            return WfpShimConnectBlock;
        case WfpPendStillPending:
            /* Not reached after a notification; the waiter stays attached and is notified */
            return WfpShimConnectPending;
        default:
            /* Cancelled (endpoint closed, request cancelled, callout gone) */
            return WfpShimConnectBlock;
    }
}

WFP_SHIM_CONNECT_RESULT
NTAPI
WfpShimFinishConnectWait(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait)
{
    WFP_SHIM_FLOW Copy = *Flow;

    return WfpFinishConnectWait(&Copy, Wait, FALSE);
}

WFP_SHIM_CONNECT_RESULT
NTAPI
WfpShimFinishConnectWait2(
    _Inout_ PWFP_SHIM_FLOW Flow,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait)
{
    return WfpFinishConnectWait(Flow, Wait, TRUE);
}

VOID
NTAPI
WfpShimCancelPended(
    _In_ ULONG64 EndpointId)
{
    WfpPendCancelEndpoint(EndpointId);
}

BOOLEAN
NTAPI
WfpShimStreamActive(VOID)
{
    return WfpLayerFilters[FWPS_LAYER_ALE_FLOW_ESTABLISHED_V4] != 0 ||
           WfpLayerFilters[FWPS_LAYER_STREAM_V4] != 0;
}

BOOLEAN
NTAPI
WfpShimEstablishFlow(
    _In_ const WFP_SHIM_FLOW *Flow)
{
    BOOLEAN Created;
    UINT64 FlowId;

    if (!WfpShimStreamActive())
    {
        return TRUE;
    }

    FlowId = WfpGetFlow(Flow, &Created);
    return !Created || WfpClassifyFlowEstablished(Flow, FlowId);
}

static
PVOID
WfpStreamLayerData(
    _In_opt_ PVOID Context)
{
    PWFP_STREAM_DATA Stream = Context;
    static const WFP_SHIM_TAG NoTag;

    if (Stream->Length != 0)
    {
        Stream->Packet = WfpCreatePacket(NULL, 0, Stream->Bytes, Stream->Length, 0, &NoTag);
        if (Stream->Packet != NULL)
        {
            Stream->Data.netBufferListChain = Stream->Packet->NetBufferList;
            Stream->Data.dataOffset.netBufferList = Stream->Packet->NetBufferList;
            Stream->Data.dataOffset.netBuffer = NET_BUFFER_LIST_FIRST_NB(Stream->Packet->NetBufferList);
            Stream->Data.dataOffset.mdl = NET_BUFFER_CURRENT_MDL(Stream->Data.dataOffset.netBuffer);
            Stream->Data.dataOffset.mdlOffset = NET_BUFFER_CURRENT_MDL_OFFSET(Stream->Data.dataOffset.netBuffer);
        }
    }
    return &Stream->IoPacket;
}

/* The endpoint of the TCP connection a flow handle names */
BOOLEAN
WfpFindStreamEndpoint(
    _In_ UINT64 FlowId,
    _Out_ PULONG64 EndpointId)
{
    PWFP_FLOW Flow;
    PLIST_ENTRY Entry;
    BOOLEAN Found = FALSE;
    KIRQL OldIrql;

    *EndpointId = 0;
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = Entry->Flink)
    {
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->Id == FlowId && Flow->Protocol == IPPROTO_TCP)
        {
            *EndpointId = Flow->EndpointId;
            Found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Found;
}

/* One look at what the endpoint has. Takes the record it is given if it needs one, and says
   whether what was asked for has a home now: FALSE only when a record is needed and none was
   given, which is the one case worth looking a second time for. */
static
BOOLEAN
WfpRecordOptionOnce(
    _In_ ULONG64 EndpointId,
    _In_ ULONG Option,
    _In_ ULONG Value,
    _Inout_ PWFP_PENDING_OPTIONS *SpareOut)
{
    PWFP_PENDING_OPTIONS Spare = *SpareOut, Waiting = NULL;
    BOOLEAN Found = FALSE;
    PLIST_ENTRY Entry;
    PWFP_FLOW Flow;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = Entry->Flink)
    {
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->EndpointId != EndpointId)
        {
            continue;
        }
        Found = TRUE;
        switch (Option)
        {
            case FWP_CLASSIFY_OPTION_MULTICAST_STATE:
                Flow->MulticastState = Value;
                Flow->MulticastStateSet = TRUE;
                break;
            case FWP_CLASSIFY_OPTION_LOOSE_SOURCE_MAPPING:
                Flow->LooseSourceMapping = (BOOLEAN)(Value != 0);
                break;
            case FWP_CLASSIFY_OPTION_UNICAST_LIFETIME:
                Flow->UnicastLifetime = Value;
                break;
            case FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME:
                Flow->McastBcastLifetime = Value;
                break;
            default:
                break;
        }
    }

    /* Nothing of that endpoint exists yet: the authorisation that is asking has not created its
       state, so what it asked for waits here for that state to be made. */
    if (!Found)
    {
        for (Entry = WfpPendingOptions.Flink; Entry != &WfpPendingOptions; Entry = Entry->Flink)
        {
            Waiting = CONTAINING_RECORD(Entry, WFP_PENDING_OPTIONS, Link);
            if (Waiting->EndpointId == EndpointId)
            {
                break;
            }
            Waiting = NULL;
        }
        if (Waiting == NULL && Spare != NULL)
        {
            RtlZeroMemory(Spare, sizeof(*Spare));
            Spare->EndpointId = EndpointId;
            InsertTailList(&WfpPendingOptions, &Spare->Link);
            Waiting = Spare;
            Spare = NULL;
        }
    }

    if (Waiting != NULL)
    {
        Waiting->Recorded = KeQueryInterruptTime();
        switch (Option)
        {
            case FWP_CLASSIFY_OPTION_MULTICAST_STATE:
                Waiting->MulticastState = Value;
                Waiting->MulticastStateSet = TRUE;
                break;
            case FWP_CLASSIFY_OPTION_LOOSE_SOURCE_MAPPING:
                Waiting->LooseSourceMapping = (BOOLEAN)(Value != 0);
                break;
            case FWP_CLASSIFY_OPTION_UNICAST_LIFETIME:
                Waiting->UnicastLifetime = Value;
                break;
            case FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME:
                Waiting->McastBcastLifetime = Value;
                break;
            default:
                break;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    *SpareOut = Spare;
    return Found || Waiting != NULL;
}

/* A callout has set a classify option on the traffic of this endpoint. The engine keeps it with the
   state of that endpoint, which is where the information belongs and where the parts of the engine
   that act on it look.
   What is acted upon: a unicast lifetime and a multicast/broadcast lifetime, which decide how long
   the state of a connectionless endpoint lives (WfpFlowLifetime). A loose source mapping needs
   nothing, because state here is already found for a datagram from any source, which is what the
   option asks for. A multicast state is recorded and nothing acts on it; it is not reported back as
   having taken effect.
   A callout sets these during the authorisation, which is before the state that authorisation
   creates exists, so when the endpoint has no state yet what was asked for waits in
   WfpPendingOptions for the first state made for that endpoint to take it.
   UNMEASURED, and worth knowing before anyone relies on it: an option is applied to EVERY state of
   the endpoint, not only to the one being authorised, so a connectionless socket already talking
   to one peer gives a second peer's state the lifetime asked for at the first peer's
   authorisation. That follows from "the state of that endpoint", and the runs on Windows do not
   settle it: the one that set a lifetime at the authorisation used a single peer, and the one with
   several destinations set no lifetime. A run that sets a lifetime at the authorisation of the
   first of two peers, and then measures how long the second peer's state lives, is what would say
   whether Windows scopes a request to the one state or to the endpoint. */
VOID
WfpRecordClassifyOption(
    _In_ ULONG64 EndpointId,
    _In_ ULONG Option,
    _In_ ULONG Value)
{
    PWFP_PENDING_OPTIONS Spare = NULL;

    if (EndpointId == 0)
    {
        return;
    }

    /* Twice at most: the first look says whether a record is needed at all, pool cannot be taken
       with the lock held, and the look is made again after taking it because the state this was
       asked for may have been created in between. */
    if (!WfpRecordOptionOnce(EndpointId, Option, Value, &Spare))
    {
        Spare = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Spare), WFP_TAG);
        if (Spare != NULL)
        {
            (VOID)WfpRecordOptionOnce(EndpointId, Option, Value, &Spare);
        }
    }

    if (Spare != NULL)
    {
        ExFreePoolWithTag(Spare, WFP_TAG);
    }
}

/* Mark the TCP flow a handle names as aborted, and return its endpoint: from then on the stream
   data of the flow is dropped, the data being classified included, while the stack tears the
   connection down. FALSE when the handle names no TCP flow. */
BOOLEAN
WfpAbortStreamFlow(
    _In_ UINT64 FlowId,
    _Out_ PULONG64 EndpointId)
{
    PWFP_FLOW Flow;
    PLIST_ENTRY Entry;
    BOOLEAN Found = FALSE;
    KIRQL OldIrql;

    *EndpointId = 0;
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = Entry->Flink)
    {
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->Id == FlowId && Flow->Protocol == IPPROTO_TCP)
        {
            Flow->Aborted = TRUE;
            *EndpointId = Flow->EndpointId;
            Found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Found;
}

/* TRUE when a callout aborted the flow, possibly from the classify that just ran */
static
BOOLEAN
WfpStreamFlowAborted(
    _In_ UINT64 FlowId)
{
    PWFP_FLOW Flow;
    PLIST_ENTRY Entry;
    BOOLEAN Aborted = FALSE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = Entry->Flink)
    {
        Flow = CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow->Id == FlowId)
        {
            Aborted = Flow->Aborted;
            break;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Aborted;
}

BOOLEAN
NTAPI
WfpShimClassifyStream(
    _In_ ULONG64 EndpointId,
    _In_ ULONG StreamFlags,
    _In_reads_bytes_opt_(Length) const VOID *Data,
    _In_ ULONG Length)
{
    KIRQL DataPathIrql;
    BOOLEAN DataPathRaised;
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_STREAM_V4_MAX];
    FWPS_INCOMING_METADATA_VALUES0 Metadata;
    FWPS_CLASSIFY_OUT0 ClassifyOut;
    WFP_STREAM_DATA Stream;
    PLIST_ENTRY Entry;
    WFP_FLOW Flow;
    BOOLEAN Found = FALSE;
    KIRQL OldIrql;

    if (WfpLayerFilters[FWPS_LAYER_STREAM_V4] == 0)
    {
        return TRUE;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFlows.Flink; Entry != &WfpFlows; Entry = Entry->Flink)
    {
        Flow = *CONTAINING_RECORD(Entry, WFP_FLOW, Link);
        if (Flow.EndpointId == EndpointId && Flow.Protocol == IPPROTO_TCP)
        {
            Found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (!Found)
    {
        return TRUE;
    }
    if (Flow.Aborted)
    {
        return FALSE;
    }

    RtlZeroMemory(Values, sizeof(Values));
    WfpSetValue32(&Values[FWPS_FIELD_STREAM_V4_IP_LOCAL_ADDRESS], Flow.LocalAddress);
    WfpSetValue8(&Values[FWPS_FIELD_STREAM_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue32(&Values[FWPS_FIELD_STREAM_V4_IP_REMOTE_ADDRESS], Flow.RemoteAddress);
    WfpSetValue16(&Values[FWPS_FIELD_STREAM_V4_IP_LOCAL_PORT], Flow.LocalPort);
    WfpSetValue16(&Values[FWPS_FIELD_STREAM_V4_IP_REMOTE_PORT], Flow.RemotePort);
    WfpSetValue32(&Values[FWPS_FIELD_STREAM_V4_DIRECTION],
                  Flow.Outbound ? FWP_DIRECTION_OUTBOUND : FWP_DIRECTION_INBOUND);
    WfpSetValue32(&Values[FWPS_FIELD_STREAM_V4_FLAGS], Flow.Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0);
    WfpSetValue32(&Values[FWPS_FIELD_STREAM_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    RtlZeroMemory(&Metadata, sizeof(Metadata));
    Metadata.currentMetadataValues = FWPS_METADATA_FIELD_FLOW_HANDLE | FWPS_METADATA_FIELD_COMPARTMENT_ID;
    Metadata.flowHandle = Flow.Id;
    Metadata.compartmentId = WFP_COMPARTMENT_ID;

    RtlZeroMemory(&Stream, sizeof(Stream));
    Stream.Bytes = Data;
    Stream.Length = Length;
    if (StreamFlags & WFP_SHIM_STREAM_SEND)
    {
        Stream.Data.flags = FWPS_STREAM_FLAG_SEND |
                            ((StreamFlags & WFP_SHIM_STREAM_DISCONNECT) ? FWPS_STREAM_FLAG_SEND_DISCONNECT : 0);
    }
    else
    {
        Stream.Data.flags = FWPS_STREAM_FLAG_RECEIVE |
                            ((StreamFlags & WFP_SHIM_STREAM_PUSH) ? FWPS_STREAM_FLAG_RECEIVE_PUSH : 0) |
                            ((StreamFlags & WFP_SHIM_STREAM_DISCONNECT) ? FWPS_STREAM_FLAG_RECEIVE_DISCONNECT : 0);
    }
    Stream.Data.dataLength = Length;
    Stream.IoPacket.streamData = &Stream.Data;
    Stream.IoPacket.streamAction = FWPS_STREAM_ACTION_NONE;

    DataPathRaised = WfpEnterDataPath(&DataPathIrql);
    WfpClassify(FWPS_LAYER_STREAM_V4,
                Values,
                FWPS_FIELD_STREAM_V4_MAX,
                &Metadata,
                Flow.Id,
                WfpStreamLayerData,
                &Stream,
                &ClassifyOut);
    WfpLeaveDataPath(DataPathRaised, DataPathIrql);
    if (Stream.Packet != NULL)
    {
        WfpDereferencePacket(Stream.Packet);
    }
    return ClassifyOut.actionType != FWP_ACTION_BLOCK &&
           Stream.IoPacket.streamAction != FWPS_STREAM_ACTION_DROP_CONNECTION &&
           !WfpStreamFlowAborted(Flow.Id);
}

typedef struct _WFP_PACKET_DATA
{
    const WFP_SHIM_PACKET *Packet;
    PWFP_PACKET Copy;
} WFP_PACKET_DATA, *PWFP_PACKET_DATA;

static
PVOID
WfpPacketLayerData(
    _In_opt_ PVOID Context)
{
    PWFP_PACKET_DATA Data = Context;
    const WFP_SHIM_PACKET *Packet = Data->Packet;

    /* the layer data of an IP packet layer is the packet itself, from its IP header */
    Data->Copy = WfpCreatePacket(Packet->Data, Packet->Length, NULL, 0, 0, &Packet->Tag);
    return Data->Copy != NULL ? Data->Copy->NetBufferList : NULL;
}

/* An IP packet the stack is about to receive (INBOUND_IPPACKET) or send (OUTBOUND_IPPACKET). The
   packet is not a flow: these layers have no flow handle, and a callout sees every packet of the
   compartment its filters select, whether or not a socket of the machine carries it. */
BOOLEAN
NTAPI
WfpShimPacketActive(VOID)
{
    /* so the stack does not copy a packet into one run of bytes for a classify nobody asked for */
    return WfpLayerFilters[FWPS_LAYER_INBOUND_IPPACKET_V4] != 0 ||
           WfpLayerFilters[FWPS_LAYER_OUTBOUND_IPPACKET_V4] != 0;
}

BOOLEAN
NTAPI
WfpShimClassifyPacket(
    _In_ const WFP_SHIM_PACKET *Packet)
{
    KIRQL DataPathIrql;
    BOOLEAN DataPathRaised;
    FWPS_INCOMING_VALUE0 Values[max((ULONG)FWPS_FIELD_INBOUND_IPPACKET_V4_MAX, (ULONG)FWPS_FIELD_OUTBOUND_IPPACKET_V4_MAX)];
    FWPS_INCOMING_METADATA_VALUES0 Metadata;
    FWPS_CLASSIFY_OUT0 ClassifyOut;
    WFP_PACKET_DATA Data;
    UINT16 LayerId = Packet->Outbound ? FWPS_LAYER_OUTBOUND_IPPACKET_V4 : FWPS_LAYER_INBOUND_IPPACKET_V4;
    UINT64 Interface = (UINT64)Packet->InterfaceType << 48;
    ULONG Flags = Packet->Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0;

    if (WfpLayerFilters[LayerId] == 0 || Packet->Data == NULL || Packet->Length == 0)
    {
        return TRUE;
    }

    RtlZeroMemory(Values, sizeof(Values));
    if (Packet->Outbound)
    {
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS], Packet->LocalAddress);
        WfpSetValue8(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS], Packet->RemoteAddress);
        Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
        Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_INTERFACE_INDEX], Packet->InterfaceIndex);
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_SUB_INTERFACE_INDEX], Packet->SubInterfaceIndex);
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_FLAGS], Flags);
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_INTERFACE_TYPE], Packet->InterfaceType);
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_TUNNEL_TYPE], 0);
        WfpSetValue32(&Values[FWPS_FIELD_OUTBOUND_IPPACKET_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);
    }
    else
    {
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS], Packet->LocalAddress);
        WfpSetValue8(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS], Packet->RemoteAddress);
        Values[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
        Values[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_INTERFACE_INDEX], Packet->InterfaceIndex);
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_SUB_INTERFACE_INDEX], Packet->SubInterfaceIndex);
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_FLAGS], Flags);
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_INTERFACE_TYPE], Packet->InterfaceType);
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_TUNNEL_TYPE], 0);
        WfpSetValue32(&Values[FWPS_FIELD_INBOUND_IPPACKET_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);
    }

    RtlZeroMemory(&Metadata, sizeof(Metadata));
    Metadata.currentMetadataValues = FWPS_METADATA_FIELD_COMPARTMENT_ID;
    Metadata.compartmentId = WFP_COMPARTMENT_ID;
    if (Packet->HeaderSize != 0)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_IP_HEADER_SIZE;
        Metadata.ipHeaderSize = Packet->HeaderSize;
    }

    Data.Packet = Packet;
    Data.Copy = NULL;
    DataPathRaised = WfpEnterDataPath(&DataPathIrql);
    WfpClassify(LayerId,
                Values,
                Packet->Outbound ? FWPS_FIELD_OUTBOUND_IPPACKET_V4_MAX : FWPS_FIELD_INBOUND_IPPACKET_V4_MAX,
                &Metadata,
                0,
                WfpPacketLayerData,
                &Data,
                &ClassifyOut);
    WfpLeaveDataPath(DataPathRaised, DataPathIrql);
    if (Data.Copy != NULL)
    {
        WfpDereferencePacket(Data.Copy);
    }
    return ClassifyOut.actionType != FWP_ACTION_BLOCK;
}

BOOLEAN
NTAPI
WfpShimClassifyDatagram(
    _In_ const WFP_SHIM_DATAGRAM *Datagram)
{
    KIRQL DataPathIrql;
    BOOLEAN DataPathRaised;
    FWPS_INCOMING_VALUE0 Values[FWPS_FIELD_DATAGRAM_DATA_V4_MAX];
    FWPS_INCOMING_METADATA_VALUES0 Metadata;
    FWPS_CLASSIFY_OUT0 ClassifyOut;
    WFP_DATAGRAM_DATA Data;
    WFP_SHIM_FLOW Flow;
    UINT64 Interface, FlowId;
    UINT32 Direction, Flags;
    BOOLEAN Created;

    if (!WfpShimDatagramActive())
    {
        return TRUE;
    }

    RtlZeroMemory(&Flow, sizeof(Flow));
    Flow.EndpointId = Datagram->EndpointId;
    Flow.Outbound = Datagram->Outbound;
    Flow.Loopback = Datagram->Loopback;
    Flow.Protocol = Datagram->Protocol;
    Flow.LocalAddress = Datagram->LocalAddress;
    Flow.RemoteAddress = Datagram->RemoteAddress;
    Flow.LocalPort = Datagram->LocalPort;
    Flow.RemotePort = Datagram->RemotePort;
    Flow.InterfaceType = Datagram->InterfaceType;
    Flow.ProcessId = Datagram->ProcessId;
    Flow.Identity = Datagram->Identity;
    Flow.InterfaceIndex = Datagram->InterfaceIndex;

    if (WfpAuthorizeActive(Datagram->Outbound) && !WfpFlowExists(&Flow) &&
        !WfpShimAuthorizeConnection(&Flow))
    {
        return FALSE;
    }

    FlowId = WfpGetFlow(&Flow, &Created);
    Direction = Datagram->Outbound ? FWP_DIRECTION_OUTBOUND : FWP_DIRECTION_INBOUND;
    Flags = Datagram->Loopback ? FWP_CONDITION_FLAG_IS_LOOPBACK : 0;
    Interface = (UINT64)Datagram->InterfaceType << 48;

    if (Created && !WfpClassifyFlowEstablished(&Flow, FlowId))
    {
        return FALSE;
    }

    if (WfpLayerFilters[FWPS_LAYER_DATAGRAM_DATA_V4] == 0)
    {
        return TRUE;
    }

    RtlZeroMemory(Values, sizeof(Values));
    WfpSetValue8(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_PROTOCOL], Datagram->Protocol);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_LOCAL_ADDRESS], Datagram->LocalAddress);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_REMOTE_ADDRESS], Datagram->RemoteAddress);
    WfpSetValue8(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_LOCAL_ADDRESS_TYPE], WFP_ADDRESS_TYPE_UNICAST);
    WfpSetValue16(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_LOCAL_PORT], Datagram->LocalPort);
    WfpSetValue16(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_REMOTE_PORT], Datagram->RemotePort);
    Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_LOCAL_INTERFACE].value.type = FWP_UINT64;
    Values[FWPS_FIELD_DATAGRAM_DATA_V4_IP_LOCAL_INTERFACE].value.uint64 = &Interface;
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_INTERFACE_INDEX], Datagram->InterfaceIndex);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_SUB_INTERFACE_INDEX],
                  (Datagram->Outbound || Datagram->Tag.Handle != NULL) ? 0 : 1);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_DIRECTION], Direction);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_FLAGS], Flags);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_INTERFACE_TYPE], Datagram->InterfaceType);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_TUNNEL_TYPE], 0);
    WfpSetValue32(&Values[FWPS_FIELD_DATAGRAM_DATA_V4_COMPARTMENT_ID], WFP_COMPARTMENT_ID);

    RtlZeroMemory(&Metadata, sizeof(Metadata));
    Metadata.currentMetadataValues = FWPS_METADATA_FIELD_FLOW_HANDLE |
                                     FWPS_METADATA_FIELD_TRANSPORT_HEADER_SIZE |
                                     FWPS_METADATA_FIELD_COMPARTMENT_ID |
                                     FWPS_METADATA_FIELD_TRANSPORT_ENDPOINT_HANDLE;
    Metadata.flowHandle = FlowId;
    Metadata.transportHeaderSize = Datagram->TransportHeaderSize;
    Metadata.compartmentId = WFP_COMPARTMENT_ID;
    Metadata.transportEndpointHandle = Datagram->EndpointId;
    if (!Datagram->Outbound)
    {
        Metadata.currentMetadataValues |= FWPS_METADATA_FIELD_IP_HEADER_SIZE;
        Metadata.ipHeaderSize = Datagram->IpHeaderSize;
    }

    Data.Datagram = Datagram;
    Data.Packet = NULL;
    DataPathRaised = WfpEnterDataPath(&DataPathIrql);
    WfpClassify(FWPS_LAYER_DATAGRAM_DATA_V4,
                Values,
                FWPS_FIELD_DATAGRAM_DATA_V4_MAX,
                &Metadata,
                FlowId,
                WfpDatagramLayerData,
                &Data,
                &ClassifyOut);
    WfpLeaveDataPath(DataPathRaised, DataPathIrql);
    if (Data.Packet != NULL)
    {
        WfpDereferencePacket(Data.Packet);
    }
    return ClassifyOut.actionType != FWP_ACTION_BLOCK;
}
