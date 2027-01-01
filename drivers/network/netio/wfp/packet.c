/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform packet helpers and injection
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "wfp.h"

#define NDEBUG
#include <reactos/debug.h>

#pragma pack(push, 1)
typedef struct _WFP_IPV4_HEADER
{
    UCHAR VersionAndLength;
    UCHAR TypeOfService;
    USHORT TotalLength;
    USHORT Identification;
    USHORT FlagsAndOffset;
    UCHAR TimeToLive;
    UCHAR Protocol;
    USHORT Checksum;
    ULONG SourceAddress;
    ULONG DestinationAddress;
} WFP_IPV4_HEADER, *PWFP_IPV4_HEADER;
#pragma pack(pop)

#define WFP_DEFAULT_TTL 128

static LIST_ENTRY WfpPackets = { &WfpPackets, &WfpPackets };
static LIST_ENTRY WfpInjections = { &WfpInjections, &WfpInjections };
static WFP_SHIM_DISPATCH WfpShim;
static WFP_SHIM_STREAM_DISPATCH WfpShimStream;

VOID
NTAPI
WfpShimRegisterStream(
    _In_opt_ const WFP_SHIM_STREAM_DISPATCH *Dispatch)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (Dispatch != NULL)
    {
        WfpShimStream = *Dispatch;
    }
    else
    {
        RtlZeroMemory(&WfpShimStream, sizeof(WfpShimStream));
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
}

VOID
NTAPI
WfpShimRegister(
    _In_opt_ const WFP_SHIM_DISPATCH *Dispatch)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (Dispatch != NULL)
    {
        WfpShim = *Dispatch;
    }
    else
    {
        RtlZeroMemory(&WfpShim, sizeof(WfpShim));
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
}

static
PWFP_PACKET
WfpFindPacketLocked(
    _In_ const NET_BUFFER_LIST *NetBufferList)
{
    PWFP_PACKET Packet;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpPackets.Flink; Entry != &WfpPackets; Entry = Entry->Flink)
    {
        Packet = CONTAINING_RECORD(Entry, WFP_PACKET, Link);
        if (Packet->NetBufferList == NetBufferList)
        {
            return Packet;
        }
    }
    return NULL;
}

PWFP_PACKET
WfpCreatePacket(
    _In_reads_bytes_opt_(HeaderLength) const VOID *Header,
    _In_ ULONG HeaderLength,
    _In_reads_bytes_opt_(DataLength) const VOID *Data,
    _In_ ULONG DataLength,
    _In_ ULONG DataOffset,
    _In_ const WFP_SHIM_TAG *Tag)
{
    ULONG Length = HeaderLength + DataLength;
    PWFP_PACKET Packet;
    KIRQL OldIrql;

    if (WfpNblPool == NULL || Length == 0)
    {
        return NULL;
    }

    Packet = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Packet) + Length, WFP_TAG);
    if (Packet == NULL)
    {
        return NULL;
    }

    RtlZeroMemory(Packet, sizeof(*Packet));
    Packet->Buffer = Packet + 1;
    RtlCopyMemory(Packet->Buffer, Header, HeaderLength);
    RtlCopyMemory((PUCHAR)Packet->Buffer + HeaderLength, Data, DataLength);

    Packet->Mdl = IoAllocateMdl(Packet->Buffer, Length, FALSE, FALSE, NULL);
    if (Packet->Mdl == NULL)
    {
        ExFreePoolWithTag(Packet, WFP_TAG);
        return NULL;
    }
    MmBuildMdlForNonPagedPool(Packet->Mdl);

    Packet->NetBufferList = NdisAllocateNetBufferAndNetBufferList(WfpNblPool,
                                                                  0,
                                                                  0,
                                                                  Packet->Mdl,
                                                                  DataOffset,
                                                                  Length - DataOffset);
    if (Packet->NetBufferList == NULL)
    {
        IoFreeMdl(Packet->Mdl);
        ExFreePoolWithTag(Packet, WFP_TAG);
        return NULL;
    }

    Packet->References = 1;
    Packet->Owned = TRUE;
    Packet->Tag = *Tag;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    InsertTailList(&WfpPackets, &Packet->Link);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Packet;
}

VOID
WfpDereferencePacket(
    _In_ PWFP_PACKET Packet)
{
    BOOLEAN Free;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Free = (--Packet->References == 0);
    if (Free)
    {
        RemoveEntryList(&Packet->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (!Free)
    {
        return;
    }

    if (Packet->Owned)
    {
        NdisFreeNetBufferList(Packet->NetBufferList);
        IoFreeMdl(Packet->Mdl);
    }
    ExFreePoolWithTag(Packet, WFP_TAG);
}

VOID
NTAPI
FwpsReferenceNetBufferList0(
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ BOOLEAN intendToModify)
{
    PWFP_PACKET Packet;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(intendToModify);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Packet = WfpFindPacketLocked(netBufferList);
    if (Packet != NULL)
    {
        Packet->References++;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
}

VOID
NTAPI
FwpsDereferenceNetBufferList0(
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ BOOLEAN dispatchLevel)
{
    PWFP_PACKET Packet;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(dispatchLevel);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Packet = WfpFindPacketLocked(netBufferList);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (Packet != NULL)
    {
        WfpDereferencePacket(Packet);
    }
}

NTSTATUS
NTAPI
FwpsAllocateCloneNetBufferList0(
    _Inout_ NET_BUFFER_LIST *originalNetBufferList,
    _In_opt_ NDIS_HANDLE netBufferListPoolHandle,
    _In_opt_ NDIS_HANDLE netBufferPoolHandle,
    _In_ ULONG allocateCloneFlags,
    _Outptr_ NET_BUFFER_LIST **netBufferList)
{
    if (originalNetBufferList == NULL || netBufferList == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    *netBufferList = NdisAllocateCloneNetBufferList(originalNetBufferList,
                                                    netBufferListPoolHandle,
                                                    netBufferPoolHandle,
                                                    allocateCloneFlags);
    return *netBufferList != NULL ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

VOID
NTAPI
FwpsFreeCloneNetBufferList0(
    _In_ NET_BUFFER_LIST *netBufferList,
    _In_ ULONG freeCloneFlags)
{
    NdisFreeCloneNetBufferList(netBufferList, freeCloneFlags);
}

NTSTATUS
NTAPI
FwpsAllocateNetBufferAndNetBufferList0(
    _In_ NDIS_HANDLE poolHandle,
    _In_ USHORT contextSize,
    _In_ USHORT contextBackFill,
    _In_opt_ MDL *mdlChain,
    _In_ ULONG dataOffset,
    _In_ SIZE_T dataLength,
    _Outptr_ NET_BUFFER_LIST **netBufferList)
{
    if (netBufferList == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    *netBufferList = NdisAllocateNetBufferAndNetBufferList(poolHandle,
                                                           contextSize,
                                                           contextBackFill,
                                                           mdlChain,
                                                           dataOffset,
                                                           dataLength);
    return *netBufferList != NULL ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

VOID
NTAPI
FwpsFreeNetBufferList0(
    _In_ NET_BUFFER_LIST *netBufferList)
{
    NdisFreeNetBufferList(netBufferList);
}

/* Putting a group of fragments back together on the way through. The forward layers are
   registered here, so a callout can add a filter at one, but nothing in the stack classifies at
   them: a packet being forwarded is never offered to a callout, so no callout here is ever handed
   a fragment group, and there is nothing for this to be given to work on. It answers plainly
   rather than raising, which is something a caller can act on. When the forward layers gain a
   classify this has to become real along with them. */
_IRQL_requires_max_(DISPATCH_LEVEL)
NTSTATUS
NTAPI
FwpsReassembleForwardFragmentGroup0(
    _In_ ADDRESS_FAMILY addressFamily,
    _Inout_ NET_BUFFER_LIST *fragmentGroupNblChain,
    _In_opt_ NDIS_HANDLE netBufferAndNetBufferListPoolHandle,
    _In_ ULONG dataBackFill,
    _In_ ULONG flags,
    _Outptr_ NET_BUFFER_LIST **reassembledNbl)
{
    UNREFERENCED_PARAMETER(addressFamily);
    UNREFERENCED_PARAMETER(fragmentGroupNblChain);
    UNREFERENCED_PARAMETER(netBufferAndNetBufferListPoolHandle);
    UNREFERENCED_PARAMETER(dataBackFill);
    UNREFERENCED_PARAMETER(flags);

    UNREFERENCED_PARAMETER(reassembledNbl);

    /* Measured on Windows 11 26100: called at a classify with that classify NBL, no pool handle,
       no backfill and no flags, it answers STATUS_FWP_INVALID_PARAMETER and leaves the out
       pointer untouched - a sentinel written there beforehand survived the call. So this leaves
       it alone too: the platform rejects the arguments rather than declining the service, and a
       caller must not be taught to rely on a clearing that does not happen. Only that one
       argument pattern was measured, and the pool
       handle is what tells it apart, so only it gets the measured answer. */
    if (netBufferAndNetBufferListPoolHandle == NULL)
    {
        return STATUS_FWP_INVALID_PARAMETER;
    }

    /* UNMEASURED: nobody has called this with a pool handle on the platform, so there is no
       measured answer to give. Not-supported is this stack speaking for itself, which is why it
       says so here and why the test does not assert it. */
    return STATUS_NOT_SUPPORTED;
}

/* The other half of FwpsVirtualIfTunnelInfoSet0, which lives beside the IPsec entry points and
   still refuses. This one cannot, because the platform does not: measured on Windows 11 26100 with
   the record prefilled 0xFF, the call returns STATUS_SUCCESS and writes the whole record as
   ZEROS. No tunnel is reported as an empty record, not as a refusal, and a caller told
   not-supported would draw the wrong conclusion about a machine that simply has no tunnel on this
   packet. There is no IPsec in this stack, so the record here is always the empty one.

   It sits here rather than next to its setter because it needs the typed record and fwp_ipsec.c
   includes nothing but ntifs.h deliberately.

   One difference from the platform, kept on purpose: Windows does not validate the pointer and
   BUGCHECKS 0xD1 on a NULL record, reproduced in two separate runs. We refuse instead. A
   differential test has to skip that case on Windows rather than bring the machine down. */
NTSTATUS
NTAPI
FwpsVirtualIfTunnelInfoGet0(
    _In_ CONST FWPS_INCOMING_METADATA_VALUES0 *metadata,
    _Out_ IPSEC_VIRTUAL_IF_TUNNEL_INFO0 *virtualIfTunnelInfo)
{
    UNREFERENCED_PARAMETER(metadata);

    if (virtualIfTunnelInfo == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* The record and nothing past it: two UINT64s, the tunnel id and the traffic selector id. */
    RtlZeroMemory(virtualIfTunnelInfo, sizeof(IPSEC_VIRTUAL_IF_TUNNEL_INFO0));
    return STATUS_SUCCESS;
}

static
PWFP_INJECTION
WfpFindInjectionLocked(
    _In_ HANDLE Handle)
{
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpInjections.Flink; Entry != &WfpInjections; Entry = Entry->Flink)
    {
        if (Entry == (PLIST_ENTRY)Handle)
        {
            return CONTAINING_RECORD(Entry, WFP_INJECTION, Link);
        }
    }
    return NULL;
}

NTSTATUS
NTAPI
FwpsInjectionHandleCreate0(
    _In_opt_ ADDRESS_FAMILY addressFamily,
    _In_ UINT32 flags,
    _Out_ HANDLE *injectionHandle)
{
    PWFP_INJECTION Injection;
    KIRQL OldIrql;

    if (injectionHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *injectionHandle = NULL;

    WfpInitialize();

    Injection = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Injection), WFP_TAG);
    if (Injection == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Injection, sizeof(*Injection));
    Injection->Family = addressFamily;
    Injection->Flags = flags != 0 ? flags :
                       (FWPS_INJECTION_TYPE_TRANSPORT | FWPS_INJECTION_TYPE_STREAM | FWPS_INJECTION_TYPE_FORWARD);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    InsertTailList(&WfpInjections, &Injection->Link);
    KeReleaseSpinLock(&WfpLock, OldIrql);

    *injectionHandle = Injection;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpsInjectionHandleDestroy0(
    _In_ HANDLE injectionHandle)
{
    PWFP_INJECTION Injection;
    LARGE_INTEGER Interval;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Injection = WfpFindInjectionLocked(injectionHandle);
    if (Injection != NULL)
    {
        Injection->Closing = TRUE;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (Injection == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    Interval.QuadPart = -10 * 1000;
    while (Injection->Pending != 0)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    RemoveEntryList(&Injection->Link);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    ExFreePoolWithTag(Injection, WFP_TAG);
    return STATUS_SUCCESS;
}

/* What a callout may tell the engine about the traffic it has just classified. Measured on Windows
   11 26100: all four options are accepted at every layer that was tried, the two ALE layers and the
   outbound transport layer included, so the option is not checked against the layer being
   classified. A loose source mapping asks for what this engine already does, since datagram state
   here is found for a datagram from any source, and a multicast state is recorded with the state of
   the endpoint and acted upon by nothing. The two lifetimes ARE acted upon: WfpRecordClassifyOption
   keeps them with the state of the endpoint, and WfpFlowLifetime decides from them how long that
   state lives, against the measurement recorded beside those constants. None of the three is
   reported back to the caller as having taken effect. A caller asking for something this stack would have to lie about - an option it does not
   know, or no value at all - is refused rather than accepted. */
NTSTATUS
NTAPI
FwpsClassifyOptionSet0(
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *inMetadataValues,
    _In_ const FWP_CLASSIFY_OPTION_TYPE option,
    _In_ const FWP_VALUE0 *newValue)
{
    ULONG64 EndpointId;

    if (inMetadataValues == NULL || newValue == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (newValue->type != FWP_UINT32)
    {
        /* UNMEASURED: every option here carries a 32-bit value, so another type is a caller's
           mistake rather than something to act on. What Windows answers is queued for measurement. */
        return STATUS_INVALID_PARAMETER;
    }

    switch (option)
    {
        case FWP_CLASSIFY_OPTION_MULTICAST_STATE:
        case FWP_CLASSIFY_OPTION_LOOSE_SOURCE_MAPPING:
        case FWP_CLASSIFY_OPTION_UNICAST_LIFETIME:
        case FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME:
            break;
        default:
            /* UNMEASURED: an option this engine does not know. Refused rather than accepted
               silently, so a caller is not told that something took effect which never will.
               What Windows answers is queued for measurement. */
            return STATUS_NOT_SUPPORTED;
    }

    EndpointId = (inMetadataValues->currentMetadataValues & FWPS_METADATA_FIELD_TRANSPORT_ENDPOINT_HANDLE)
                 ? inMetadataValues->transportEndpointHandle : 0;
    WfpRecordClassifyOption(EndpointId, option, newValue->uint32);
    return STATUS_SUCCESS;
}

/* The two query bits whose combination Windows refuses. They are named here and not in the public
   header on purpose: the two FWPS_PACKET_LIST_INFORMATION_QUERY_ALL_ values this tree carries came
   from its own declaration of the interface rather than from the kit, so they cannot be used to
   work out what the single bits are called or what they are worth, and a public name with a wrong
   value compiles cleanly and then asks Windows-written code the wrong question. What is known is
   measured: a query carrying either bit alone is accepted, a query carrying both is refused, and
   bits nothing defines are ignored. Public names pending a reading of the kit's own fwpsk.h.
   Measured on Windows 11 26100. */
#define WFP_QUERY_FLAG_FIRST  0x00000001
#define WFP_QUERY_FLAG_SECOND 0x00000002

/* What the stack knows about a packet list beyond the packet itself. Measured on Windows 11 26100
   for traffic with no IPsec: the query is accepted with no flags, with the first bit and with the
   second, and reports eight zero bytes; the two together are refused with
   STATUS_FWP_INVALID_FLAGS; and bits the query does not define are ignored rather than
   refused. This stack has no IPsec at all, so zero is not a placeholder but the answer:
   nothing in it was secured. The one field it can fill is whether the
   list was injected, which the engine knows from the tag it put on the packet.
   UNMEASURED: that Windows reports a list carrying an injection tag as reinjected. The measurement
   covered traffic that was not injected, where both it and this engine report zero. The field names
   what it holds and the engine knows the answer, so it is filled rather than left at zero; a run
   that injects a list is queued for the next measurement. */
NTSTATUS
NTAPI
FwpsGetPacketListSecurityInformation0(
    _In_ NET_BUFFER_LIST *packetList,
    _In_ UINT32 queryFlags,
    _Inout_ FWPS_PACKET_LIST_INFORMATION0 *packetInformation)
{
    PWFP_PACKET Packet;
    KIRQL OldIrql;

    if (packetList == NULL || packetInformation == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if ((queryFlags & WFP_QUERY_FLAG_FIRST) != 0 && (queryFlags & WFP_QUERY_FLAG_SECOND) != 0)
    {
        return STATUS_FWP_INVALID_FLAGS;
    }

    RtlZeroMemory(packetInformation, sizeof(*packetInformation));

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Packet = WfpFindPacketLocked(packetList);
    if (Packet != NULL && (Packet->Tag.Handle != NULL || Packet->Tag.Previous != NULL))
    {
        packetInformation->fwpInformation.isReinjected = 1;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return STATUS_SUCCESS;
}

FWPS_PACKET_INJECTION_STATE
NTAPI
FwpsQueryPacketInjectionState0(
    _In_ HANDLE injectionHandle,
    _In_ const NET_BUFFER_LIST *netBufferList,
    _Out_opt_ HANDLE *injectionContext)
{
    FWPS_PACKET_INJECTION_STATE State = FWPS_PACKET_NOT_INJECTED;
    PWFP_PACKET Packet;
    KIRQL OldIrql;

    if (injectionContext != NULL)
    {
        *injectionContext = NULL;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Packet = WfpFindPacketLocked(netBufferList);
    if (Packet != NULL && (Packet->Tag.Handle != NULL || Packet->Tag.Previous != NULL))
    {
        if (Packet->Tag.Handle == injectionHandle)
        {
            State = FWPS_PACKET_INJECTED_BY_SELF;
            if (injectionContext != NULL)
            {
                *injectionContext = Packet->Tag.Context;
            }
        }
        else if (Packet->Tag.Previous == injectionHandle)
        {
            State = FWPS_PACKET_PREVIOUSLY_INJECTED_BY_SELF;
        }
        else
        {
            State = FWPS_PACKET_INJECTED_BY_OTHER;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return State;
}

static
VOID
NTAPI
WfpInjectComplete(
    _In_ PVOID Context,
    _In_ NTSTATUS Status)
{
    PWFP_PACKET Packet = Context;
    PWFP_INJECTION Injection = Packet->Injection;
    BOOLEAN Done;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (!NT_SUCCESS(Status) && NT_SUCCESS(Packet->Status))
    {
        Packet->Status = Status;
    }
    Done = (--Packet->Pending == 0);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (!Done)
    {
        return;
    }

    Packet->NetBufferList->Status = Packet->Status;
    Packet->CompletionFn(Packet->CompletionContext,
                         Packet->NetBufferList,
                         KeGetCurrentIrql() == DISPATCH_LEVEL);
    WfpDereferencePacket(Packet);
    InterlockedDecrement(&Injection->Pending);
}

static
NTSTATUS
WfpInject(
    _In_ HANDLE InjectionHandle,
    _In_opt_ HANDLE InjectionContext,
    _In_ BOOLEAN Send,
    _In_ ULONG64 EndpointId,
    _In_ ULONG RemoteAddress,
    _In_ ULONG InterfaceIndex,
    _Inout_ NET_BUFFER_LIST *NetBufferList,
    _In_ FWPS_INJECT_COMPLETE0 CompletionFn,
    _In_opt_ HANDLE CompletionContext)
{
    PWFP_PACKET Packet, Existing;
    PWFP_INJECTION Injection;
    WFP_SHIM_DISPATCH Shim;
    PNET_BUFFER NetBuffer;
    NTSTATUS Status = STATUS_SUCCESS;
    PVOID Buffer, Data;
    ULONG Length, Queued = 0;
    KIRQL OldIrql;

    if (NetBufferList == NULL || CompletionFn == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Packet = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Packet), WFP_TAG);
    if (Packet == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Packet, sizeof(*Packet));
    Packet->NetBufferList = NetBufferList;
    Packet->References = 1;
    Packet->Pending = 1;
    Packet->CompletionFn = CompletionFn;
    Packet->CompletionContext = CompletionContext;
    Packet->Tag.Handle = InjectionHandle;
    Packet->Tag.Context = InjectionContext;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Shim = WfpShim;
    Injection = WfpFindInjectionLocked(InjectionHandle);
    if (Injection == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    else if (Injection->Closing)
    {
        Status = STATUS_FWP_INJECT_HANDLE_CLOSING;
    }
    else if (Shim.InjectSend == NULL || Shim.InjectReceive == NULL || Shim.InjectSendPacket == NULL)
    {
        Status = STATUS_FWP_TCPIP_NOT_READY;
    }
    else if (WfpFindPacketLocked(NetBufferList) != NULL &&
             !WfpFindPacketLocked(NetBufferList)->Owned)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else
    {
        Existing = WfpFindPacketLocked(NetBufferList);
        if (Existing == NULL && NetBufferList->ParentNetBufferList != NULL)
        {
            Existing = WfpFindPacketLocked(NetBufferList->ParentNetBufferList);
        }
        if (Existing != NULL && Existing->Tag.Handle != InjectionHandle)
        {
            Packet->Tag.Previous = Existing->Tag.Handle != NULL ? Existing->Tag.Handle : Existing->Tag.Previous;
        }
        Packet->Injection = Injection;
        InterlockedIncrement(&Injection->Pending);
        InsertHeadList(&WfpPackets, &Packet->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Packet, WFP_TAG);
        return Status;
    }

    for (NetBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
         NetBuffer != NULL && NT_SUCCESS(Status);
         NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
    {
        Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
        Buffer = Length != 0 ? ExAllocatePoolWithTag(NonPagedPoolNx, Length, WFP_TAG) : NULL;
        Data = Buffer != NULL ? NdisGetDataBuffer(NetBuffer, Length, Buffer, 1, 0) : NULL;
        if (Data == NULL)
        {
            Status = Length != 0 ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
        }
        else
        {
            KeAcquireSpinLock(&WfpLock, &OldIrql);
            Packet->Pending++;
            KeReleaseSpinLock(&WfpLock, OldIrql);

            if (Send && EndpointId == 0)
            {
                /* MEASURED on Windows 11 26100: at the outbound classify of a packet a handle has
                   just injected on the send path, that handle is told the injection is behind it
                   rather than its own, while another handle of the same type is told the packet was
                   injected by somebody else. The packet is already on its way out by the time the
                   layer sees it, so that is what travels with it: the handle as the previous one. */
                WFP_SHIM_TAG Travel = Packet->Tag;

                Travel.Handle = NULL;
                Travel.Previous = InjectionHandle;
                Status = Shim.InjectSendPacket(Data, Length, &Travel, WfpInjectComplete, Packet);
            }
            else if (Send)
            {
                Status = Shim.InjectSend(EndpointId, RemoteAddress, Data, Length, &Packet->Tag, WfpInjectComplete, Packet);
            }
            else
            {
                Status = Shim.InjectReceive(InterfaceIndex, Data, Length, &Packet->Tag, WfpInjectComplete, Packet);
            }

            if (NT_SUCCESS(Status))
            {
                Queued++;
            }
            else
            {
                KeAcquireSpinLock(&WfpLock, &OldIrql);
                Packet->Pending--;
                KeReleaseSpinLock(&WfpLock, OldIrql);
            }
        }

        if (Buffer != NULL)
        {
            ExFreePoolWithTag(Buffer, WFP_TAG);
        }
    }

    if (Queued == 0)
    {
        if (NT_SUCCESS(Status))
        {
            Status = STATUS_INVALID_PARAMETER;
        }
        WfpDereferencePacket(Packet);
        InterlockedDecrement(&Injection->Pending);
        return Status;
    }

    WfpInjectComplete(Packet, Status);
    return STATUS_SUCCESS;
}

static
NTSTATUS
WfpInjectTransportSend(
    _In_ HANDLE InjectionHandle,
    _In_opt_ HANDLE InjectionContext,
    _In_ UINT64 EndpointHandle,
    _In_ UINT32 Flags,
    _In_opt_ const UCHAR *RemoteAddress,
    _In_ ADDRESS_FAMILY AddressFamily,
    _Inout_ NET_BUFFER_LIST *NetBufferList,
    _In_ FWPS_INJECT_COMPLETE0 CompletionFn,
    _In_opt_ HANDLE CompletionContext)
{
    ULONG Address;

    if (Flags != 0 || RemoteAddress == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (AddressFamily != AF_INET)
    {
        return STATUS_NOT_SUPPORTED;
    }

    RtlCopyMemory(&Address, RemoteAddress, sizeof(Address));
    return WfpInject(InjectionHandle,
                     InjectionContext,
                     TRUE,
                     EndpointHandle,
                     RtlUlongByteSwap(Address),
                     0,
                     NetBufferList,
                     CompletionFn,
                     CompletionContext);
}

NTSTATUS
NTAPI
FwpsInjectTransportSendAsync0(
    _In_ HANDLE injectionHandle,
    _In_opt_ HANDLE injectionContext,
    _In_ UINT64 endpointHandle,
    _In_ UINT32 flags,
    _In_opt_ FWPS_TRANSPORT_SEND_PARAMS0 *sendArgs,
    _In_ ADDRESS_FAMILY addressFamily,
    _In_ COMPARTMENT_ID compartmentId,
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ FWPS_INJECT_COMPLETE0 completionFn,
    _In_opt_ HANDLE completionContext)
{
    UNREFERENCED_PARAMETER(compartmentId);

    return WfpInjectTransportSend(injectionHandle,
                                  injectionContext,
                                  endpointHandle,
                                  flags,
                                  sendArgs != NULL ? sendArgs->remoteAddress : NULL,
                                  addressFamily,
                                  netBufferList,
                                  completionFn,
                                  completionContext);
}

NTSTATUS
NTAPI
FwpsInjectTransportSendAsync1(
    _In_ HANDLE injectionHandle,
    _In_opt_ HANDLE injectionContext,
    _In_ UINT64 endpointHandle,
    _In_ UINT32 flags,
    _In_opt_ FWPS_TRANSPORT_SEND_PARAMS1 *sendArgs,
    _In_ ADDRESS_FAMILY addressFamily,
    _In_ COMPARTMENT_ID compartmentId,
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ FWPS_INJECT_COMPLETE0 completionFn,
    _In_opt_ HANDLE completionContext)
{
    UNREFERENCED_PARAMETER(compartmentId);

    return WfpInjectTransportSend(injectionHandle,
                                  injectionContext,
                                  endpointHandle,
                                  flags,
                                  sendArgs != NULL ? sendArgs->remoteAddress : NULL,
                                  addressFamily,
                                  netBufferList,
                                  completionFn,
                                  completionContext);
}

/* The parameters every injection takes and nothing in this stack can honour differently. A value
   that is read and then ignored is the kind of thing that passes review for a year and does the
   wrong thing the week someone adds compartments, so each is refused rather than dropped:
   - flags: no flag is defined for these functions.
   - compartment: everything here is the default compartment, which unspecified also names.
   - sub-interface: accepted whatever it is, and not used to choose anything. This stack does
     report a non-zero one - an inbound datagram classifies with sub-interface 1 - and a callout
     injects with the values it was just handed, so refusing a non-zero one would refuse the
     stack's own number back. The interface index is what names the interface here.
   What Windows returns for each of these three is not measured; the loopback refusal next to them
   now is. */
static
NTSTATUS
WfpCheckInjectionTarget(
    _In_ UINT32 Flags,
    _In_ COMPARTMENT_ID CompartmentId,
    _In_ IF_INDEX SubInterfaceIndex)
{
    if (Flags != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (CompartmentId != UNSPECIFIED_COMPARTMENT_ID && CompartmentId != DEFAULT_COMPARTMENT_ID)
    {
        return STATUS_NOT_SUPPORTED;
    }
    UNREFERENCED_PARAMETER(SubInterfaceIndex);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpsInjectTransportReceiveAsync0(
    _In_ HANDLE injectionHandle,
    _In_opt_ HANDLE injectionContext,
    _In_opt_ PVOID reserved,
    _In_ UINT32 flags,
    _In_ ADDRESS_FAMILY addressFamily,
    _In_ COMPARTMENT_ID compartmentId,
    _In_ IF_INDEX interfaceIndex,
    _In_ IF_INDEX subInterfaceIndex,
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ FWPS_INJECT_COMPLETE0 completionFn,
    _In_opt_ HANDLE completionContext)
{
    NTSTATUS Status;

    if (reserved != NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (addressFamily != AF_INET)
    {
        return STATUS_NOT_SUPPORTED;
    }
    Status = WfpCheckInjectionTarget(flags, compartmentId, subInterfaceIndex);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    return WfpInject(injectionHandle,
                     injectionContext,
                     FALSE,
                     0,
                     0,
                     interfaceIndex,
                     netBufferList,
                     completionFn,
                     completionContext);
}

NTSTATUS
NTAPI
FwpsInjectNetworkSendAsync0(
    _In_ HANDLE injectionHandle,
    _In_opt_ HANDLE injectionContext,
    _In_ UINT32 flags,
    _In_ COMPARTMENT_ID compartmentId,
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ FWPS_INJECT_COMPLETE0 completionFn,
    _In_opt_ HANDLE completionContext)
{
    NTSTATUS Status = WfpCheckInjectionTarget(flags, compartmentId, 0);

    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    /* the data of a network layer send injection starts at the IP header, and the packet goes to
       the outbound path with the addresses it carries: the source is not checked against this
       machine's own, as measured on Windows, and the packet is classified on its way out */
    return WfpInject(injectionHandle,
                     injectionContext,
                     TRUE,
                     0,
                     0,
                     0,
                     netBufferList,
                     completionFn,
                     completionContext);
}

NTSTATUS
NTAPI
FwpsInjectNetworkReceiveAsync0(
    _In_ HANDLE injectionHandle,
    _In_opt_ HANDLE injectionContext,
    _In_ UINT32 flags,
    _In_ COMPARTMENT_ID compartmentId,
    _In_ IF_INDEX interfaceIndex,
    _In_ IF_INDEX subInterfaceIndex,
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ FWPS_INJECT_COMPLETE0 completionFn,
    _In_opt_ HANDLE completionContext)
{
    NTSTATUS Status = WfpCheckInjectionTarget(flags, compartmentId, subInterfaceIndex);

    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    /* the data of a network layer injection starts at the IP header, which is what the receive
       path of the stack expects, so the whole packet goes through the same entry as the transport
       layer injections and is reassembled, checked and demultiplexed like any other arrival */
    return WfpInject(injectionHandle,
                     injectionContext,
                     FALSE,
                     0,
                     0,
                     interfaceIndex,
                     netBufferList,
                     completionFn,
                     completionContext);
}

static
USHORT
WfpChecksum(
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _In_ ULONG Sum)
{
    ULONG Index;

    for (Index = 0; Index + 1 < Length; Index += 2)
    {
        Sum += ((ULONG)Data[Index] << 8) | Data[Index + 1];
    }
    if (Index < Length)
    {
        Sum += (ULONG)Data[Index] << 8;
    }
    while (Sum >> 16)
    {
        Sum = (Sum & 0xFFFF) + (Sum >> 16);
    }
    return RtlUshortByteSwap((USHORT)~Sum);
}

static
VOID
WfpFixTransportChecksum(
    _In_ PNET_BUFFER NetBuffer,
    _In_ PWFP_IPV4_HEADER Header,
    _In_ ULONG HeaderLength)
{
    ULONG Length = NET_BUFFER_DATA_LENGTH(NetBuffer) - HeaderLength;
    ULONG Offset, Minimum, Sum = 0;
    PUCHAR Transport, Data, Storage;
    USHORT Checksum;

    switch (Header->Protocol)
    {
        case IPPROTO_UDP:
            Offset = 6;
            Minimum = 8;
            break;

        case IPPROTO_TCP:
            Offset = 16;
            Minimum = 20;
            break;

        case IPPROTO_ICMP:
            Offset = 2;
            Minimum = 4;
            break;

        default:
            return;
    }
    if (Length < Minimum)
    {
        return;
    }

    NdisAdvanceNetBufferDataStart(NetBuffer, HeaderLength, FALSE, NULL);
    Transport = NdisGetDataBuffer(NetBuffer, Minimum, NULL, 1, 0);
    Storage = Transport != NULL ? ExAllocatePoolWithTag(NonPagedPoolNx, Length, WFP_TAG) : NULL;
    if (Storage != NULL)
    {
        Transport[Offset] = 0;
        Transport[Offset + 1] = 0;
        Data = NdisGetDataBuffer(NetBuffer, Length, Storage, 1, 0);
        if (Data != NULL)
        {
            if (Header->Protocol != IPPROTO_ICMP)
            {
                Sum = RtlUshortByteSwap((USHORT)(Header->SourceAddress & 0xFFFF)) +
                      RtlUshortByteSwap((USHORT)(Header->SourceAddress >> 16)) +
                      RtlUshortByteSwap((USHORT)(Header->DestinationAddress & 0xFFFF)) +
                      RtlUshortByteSwap((USHORT)(Header->DestinationAddress >> 16)) +
                      Header->Protocol + Length;
            }
            Checksum = WfpChecksum(Data, Length, Sum);
            if (Checksum == 0 && Header->Protocol == IPPROTO_UDP)
            {
                Checksum = 0xFFFF;
            }
            RtlCopyMemory(&Transport[Offset], &Checksum, sizeof(Checksum));
        }
        ExFreePoolWithTag(Storage, WFP_TAG);
    }
    NdisRetreatNetBufferDataStart(NetBuffer, HeaderLength, 0, NULL);
}

NTSTATUS
NTAPI
FwpsConstructIpHeaderForTransportPacket0(
    _Inout_ NET_BUFFER_LIST *netBufferList,
    _In_ ULONG headerIncludeHeaderLength,
    _In_ ADDRESS_FAMILY addressFamily,
    _In_ const UCHAR *sourceAddress,
    _In_ const UCHAR *remoteAddress,
    _In_ IPPROTO nextProtocol,
    _In_opt_ UINT64 endpointHandle,
    _In_opt_ const WSACMSGHDR *controlData,
    _In_ ULONG controlDataLength,
    _In_ UINT32 flags,
    _Reserved_ PVOID reserved,
    _In_opt_ IF_INDEX interfaceIndex,
    _In_opt_ IF_INDEX subInterfaceIndex)
{
    PWFP_IPV4_HEADER Header;
    PNET_BUFFER NetBuffer;
    ULONG HeaderLength;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(endpointHandle);
    UNREFERENCED_PARAMETER(controlData);
    UNREFERENCED_PARAMETER(controlDataLength);
    UNREFERENCED_PARAMETER(flags);
    UNREFERENCED_PARAMETER(interfaceIndex);
    UNREFERENCED_PARAMETER(subInterfaceIndex);

    if (netBufferList == NULL || sourceAddress == NULL || remoteAddress == NULL || reserved != NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (addressFamily != AF_INET)
    {
        return STATUS_NOT_SUPPORTED;
    }

    NetBuffer = NET_BUFFER_LIST_FIRST_NB(netBufferList);
    if (headerIncludeHeaderLength != 0 && (NetBuffer == NULL || NET_BUFFER_NEXT_NB(NetBuffer) != NULL))
    {
        return STATUS_INVALID_PARAMETER;
    }

    for (; NetBuffer != NULL; NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
    {
        HeaderLength = headerIncludeHeaderLength;
        if (HeaderLength == 0)
        {
            HeaderLength = sizeof(WFP_IPV4_HEADER);
            Status = NdisRetreatNetBufferDataStart(NetBuffer, HeaderLength, 0, NULL);
            if (!NT_SUCCESS(Status))
            {
                return Status;
            }
        }
        else if (HeaderLength < sizeof(WFP_IPV4_HEADER) || HeaderLength > NET_BUFFER_DATA_LENGTH(NetBuffer))
        {
            return STATUS_INVALID_PARAMETER;
        }

        Header = NdisGetDataBuffer(NetBuffer, HeaderLength, NULL, 1, 0);
        if (Header == NULL)
        {
            return STATUS_INVALID_PARAMETER;
        }

        if (headerIncludeHeaderLength == 0)
        {
            RtlZeroMemory(Header, sizeof(*Header));
            Header->VersionAndLength = 0x45;
            Header->TimeToLive = WFP_DEFAULT_TTL;
        }
        Header->TotalLength = RtlUshortByteSwap((USHORT)NET_BUFFER_DATA_LENGTH(NetBuffer));
        Header->Protocol = (UCHAR)nextProtocol;
        RtlCopyMemory(&Header->SourceAddress, sourceAddress, sizeof(Header->SourceAddress));
        RtlCopyMemory(&Header->DestinationAddress, remoteAddress, sizeof(Header->DestinationAddress));
        Header->Checksum = 0;
        Header->Checksum = WfpChecksum((const UCHAR *)Header, HeaderLength, 0);
        WfpFixTransportChecksum(NetBuffer, Header, HeaderLength);
    }
    return STATUS_SUCCESS;
}

VOID
NTAPI
FwpsCopyStreamDataToBuffer0(
    _In_ const FWPS_STREAM_DATA0 *calloutStreamData,
    _Inout_ PVOID buffer,
    _In_ SIZE_T bytesToCopy,
    _Out_ SIZE_T *bytesCopied)
{
    PNET_BUFFER_LIST NetBufferList;
    PNET_BUFFER NetBuffer;
    SIZE_T Copied = 0, Chunk, Left;
    ULONG MdlOffset, Available;
    BOOLEAN First;
    PUCHAR Source;
    PMDL Mdl;

    Left = min(bytesToCopy, calloutStreamData->dataLength);
    First = calloutStreamData->dataOffset.netBufferList != NULL;
    for (NetBufferList = First ? calloutStreamData->dataOffset.netBufferList : calloutStreamData->netBufferListChain;
         NetBufferList != NULL && Left != 0;
         NetBufferList = NET_BUFFER_LIST_NEXT_NBL(NetBufferList))
    {
        for (NetBuffer = First ? calloutStreamData->dataOffset.netBuffer : NET_BUFFER_LIST_FIRST_NB(NetBufferList);
             NetBuffer != NULL && Left != 0;
             NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
        {
            Available = NET_BUFFER_DATA_LENGTH(NetBuffer);
            Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
            MdlOffset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
            if (First)
            {
                Available -= min(Available, calloutStreamData->dataOffset.netBufferOffset);
                Mdl = calloutStreamData->dataOffset.mdl;
                MdlOffset = calloutStreamData->dataOffset.mdlOffset;
                First = FALSE;
            }
            while (Mdl != NULL && Available != 0 && Left != 0)
            {
                Chunk = min(MmGetMdlByteCount(Mdl) - MdlOffset, Available);
                Chunk = min(Chunk, Left);
                Source = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
                if (Source == NULL)
                {
                    *bytesCopied = Copied;
                    return;
                }
                RtlCopyMemory((PUCHAR)buffer + Copied, Source + MdlOffset, Chunk);
                Copied += Chunk;
                Left -= Chunk;
                Available -= (ULONG)Chunk;
                MdlOffset = 0;
                Mdl = Mdl->Next;
            }
        }
    }
    *bytesCopied = Copied;
}

/* Stream data clones (FwpsCloneStreamData0): one net buffer list holding a copy of the indicated
   bytes, from the data offset on. A copy, not a reference: a callout that takes data out of the
   stream keeps the clone after the classify that indicated the data has returned, and the stack
   frees what it indicated then. The NBL's ProtocolReserved[0] points at the clone that owns the
   NBL, its MDL and the bytes, so FwpsDiscardClonedStreamData0 refuses an NBL it did not make.
   Given both a list pool and a net buffer pool, the list and its net buffer come from each, as the
   call documents; otherwise the list, with its net buffer, comes from the given or the engine's pool. */

#define WFP_STREAM_CLONE_MAGIC 0x6e6c4353

typedef struct _WFP_STREAM_CLONE
{
    ULONG Magic;
    PMDL Mdl;
    PNET_BUFFER_LIST NetBufferList;
    PNET_BUFFER NetBuffer;      /* from the caller's net buffer pool, or NULL */
} WFP_STREAM_CLONE, *PWFP_STREAM_CLONE;

NTSTATUS
NTAPI
FwpsCloneStreamData0(
    _Inout_ FWPS_STREAM_DATA0 *calloutStreamData,
    _In_opt_ NDIS_HANDLE netBufferListPoolHandle,
    _In_opt_ NDIS_HANDLE netBufferPoolHandle,
    _In_ ULONG allocateCloneFlags,
    _Outptr_ NET_BUFFER_LIST **netBufferListChain)
{
    PWFP_STREAM_CLONE Clone;
    NDIS_HANDLE Pool;
    SIZE_T Length, Copied = 0;
    PVOID Bytes;

    if (netBufferListChain == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *netBufferListChain = NULL;
    /* allocateCloneFlags is reserved and must be zero */
    if (calloutStreamData == NULL || allocateCloneFlags != 0 || calloutStreamData->dataLength == 0 ||
        calloutStreamData->dataLength > MAXULONG - sizeof(WFP_STREAM_CLONE))
    {
        return STATUS_INVALID_PARAMETER;
    }
    Pool = netBufferListPoolHandle != NULL ? netBufferListPoolHandle : WfpNblPool;
    if (Pool == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Length = calloutStreamData->dataLength;
    Clone = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Clone) + Length, WFP_TAG);
    if (Clone == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Clone, sizeof(*Clone));
    Bytes = Clone + 1;
    FwpsCopyStreamDataToBuffer0(calloutStreamData, Bytes, Length, &Copied);
    if (Copied != Length)
    {
        /* the indication describes fewer bytes than it says */
        ExFreePoolWithTag(Clone, WFP_TAG);
        return STATUS_INVALID_PARAMETER;
    }

    Clone->Mdl = IoAllocateMdl(Bytes, (ULONG)Length, FALSE, FALSE, NULL);
    if (Clone->Mdl == NULL)
    {
        ExFreePoolWithTag(Clone, WFP_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(Clone->Mdl);

    if (netBufferListPoolHandle != NULL && netBufferPoolHandle != NULL)
    {
        Clone->NetBufferList = NdisAllocateNetBufferList(netBufferListPoolHandle, 0, 0);
        Clone->NetBuffer = NdisAllocateNetBuffer(netBufferPoolHandle, Clone->Mdl, 0, Length);
        if (Clone->NetBufferList != NULL && Clone->NetBuffer != NULL)
        {
            NET_BUFFER_LIST_FIRST_NB(Clone->NetBufferList) = Clone->NetBuffer;
        }
        else
        {
            if (Clone->NetBuffer != NULL)
            {
                NdisFreeNetBuffer(Clone->NetBuffer);
            }
            if (Clone->NetBufferList != NULL)
            {
                NdisFreeNetBufferList(Clone->NetBufferList);
            }
            Clone->NetBufferList = NULL;
        }
    }
    else
    {
        Clone->NetBufferList = NdisAllocateNetBufferAndNetBufferList(Pool, 0, 0, Clone->Mdl, 0, Length);
    }
    if (Clone->NetBufferList == NULL)
    {
        IoFreeMdl(Clone->Mdl);
        ExFreePoolWithTag(Clone, WFP_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Clone->Magic = WFP_STREAM_CLONE_MAGIC;
    Clone->NetBufferList->ProtocolReserved[0] = Clone;
    NET_BUFFER_LIST_NEXT_NBL(Clone->NetBufferList) = NULL;

    *netBufferListChain = Clone->NetBufferList;
    return STATUS_SUCCESS;
}

VOID
NTAPI
FwpsDiscardClonedStreamData0(
    _Inout_ NET_BUFFER_LIST *netBufferListChain,
    _In_ UINT32 allocateCloneFlags,
    _In_ BOOLEAN dispatchLevel)
{
    PNET_BUFFER_LIST NetBufferList, Next;
    PWFP_STREAM_CLONE Clone;

    UNREFERENCED_PARAMETER(allocateCloneFlags);
    UNREFERENCED_PARAMETER(dispatchLevel);

    for (NetBufferList = netBufferListChain; NetBufferList != NULL; NetBufferList = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(NetBufferList);
        Clone = NetBufferList->ProtocolReserved[0];
        if (Clone == NULL || Clone->Magic != WFP_STREAM_CLONE_MAGIC || Clone->NetBufferList != NetBufferList)
        {
            /* not one of ours: a callout bug; leave it rather than free foreign memory */
            DPRINT1("NBL %p is not a stream data clone\n", NetBufferList);
            continue;
        }
        Clone->Magic = 0;
        NetBufferList->ProtocolReserved[0] = NULL;
        NET_BUFFER_LIST_NEXT_NBL(NetBufferList) = NULL;
        if (Clone->NetBuffer != NULL)
        {
            NET_BUFFER_LIST_FIRST_NB(NetBufferList) = NULL;
            NdisFreeNetBuffer(Clone->NetBuffer);
        }
        NdisFreeNetBufferList(NetBufferList);
        IoFreeMdl(Clone->Mdl);
        ExFreePoolWithTag(Clone, WFP_TAG);
    }
}

/* Stream injection (FwpsStreamInjectAsync0): the first dataLength bytes of the chain are copied
   and handed to the stack, which writes them to the connection or queues them for the application.
   The chain completes to the callout when the stack is done with them. The injected data is not
   indicated to stream callouts again. Injection of a disconnect, of expedited data and into an
   IPv6 stream is not implemented and is refused. */
NTSTATUS
NTAPI
FwpsStreamInjectAsync0(
    _In_ HANDLE injectionHandle,
    _In_opt_ HANDLE injectionContext,
    _In_ UINT32 flags,
    _In_ UINT64 flowId,
    _In_ UINT32 calloutId,
    _In_ UINT16 layerId,
    _In_ UINT32 streamFlags,
    _Inout_opt_ NET_BUFFER_LIST *netBufferList,
    _In_ SIZE_T dataLength,
    _In_ FWPS_INJECT_COMPLETE0 completionFn,
    _In_opt_ HANDLE completionContext)
{
    const UINT32 Unsupported = FWPS_STREAM_FLAG_RECEIVE_EXPEDITED | FWPS_STREAM_FLAG_RECEIVE_DISCONNECT |
                               FWPS_STREAM_FLAG_RECEIVE_ABORT | FWPS_STREAM_FLAG_SEND_EXPEDITED |
                               FWPS_STREAM_FLAG_SEND_DISCONNECT | FWPS_STREAM_FLAG_SEND_ABORT;
    WFP_SHIM_STREAM_DISPATCH Shim;
    PWFP_INJECTION Injection = NULL;
    PWFP_PACKET Packet;
    NET_BUFFER_LIST *List;
    NET_BUFFER *NetBuffer;
    ULONG64 EndpointId;
    PUCHAR Buffer, Part;
    ULONG Length, Copied = 0, Chunk;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN Send;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(calloutId);

    if (flags != 0 || completionFn == NULL || netBufferList == NULL || dataLength == 0 || dataLength > MAXULONG)
    {
        return STATUS_INVALID_PARAMETER;
    }
    switch (streamFlags & (FWPS_STREAM_FLAG_SEND | FWPS_STREAM_FLAG_RECEIVE))
    {
        case FWPS_STREAM_FLAG_SEND:
            Send = TRUE;
            break;
        case FWPS_STREAM_FLAG_RECEIVE:
            Send = FALSE;
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }
    if (layerId == FWPS_LAYER_STREAM_V6 || (streamFlags & Unsupported) != 0)
    {
        return STATUS_NOT_SUPPORTED;
    }
    if (layerId != FWPS_LAYER_STREAM_V4)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!WfpFindStreamEndpoint(flowId, &EndpointId))
    {
        return STATUS_FWP_NOT_FOUND;
    }

    Length = (ULONG)dataLength;
    Buffer = ExAllocatePoolWithTag(NonPagedPoolNx, Length, WFP_TAG);
    if (Buffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (List = netBufferList; List != NULL && Copied < Length; List = NET_BUFFER_LIST_NEXT_NBL(List))
    {
        for (NetBuffer = NET_BUFFER_LIST_FIRST_NB(List);
             NetBuffer != NULL && Copied < Length;
             NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
        {
            Chunk = min(NET_BUFFER_DATA_LENGTH(NetBuffer), Length - Copied);
            if (Chunk == 0)
            {
                continue;
            }
            Part = NdisGetDataBuffer(NetBuffer, Chunk, Buffer + Copied, 1, 0);
            if (Part == NULL)
            {
                break;
            }
            if (Part != Buffer + Copied)
            {
                RtlCopyMemory(Buffer + Copied, Part, Chunk);
            }
            Copied += Chunk;
        }
    }
    if (Copied != Length)
    {
        ExFreePoolWithTag(Buffer, WFP_TAG);
        return STATUS_INVALID_PARAMETER;
    }

    Packet = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Packet), WFP_TAG);
    if (Packet == NULL)
    {
        ExFreePoolWithTag(Buffer, WFP_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Packet, sizeof(*Packet));
    Packet->NetBufferList = netBufferList;
    Packet->References = 1;
    Packet->Pending = 2;    /* this call, and the stack's completion */
    Packet->CompletionFn = completionFn;
    Packet->CompletionContext = completionContext;
    Packet->Tag.Handle = injectionHandle;
    Packet->Tag.Context = injectionContext;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Shim = WfpShimStream;
    Injection = WfpFindInjectionLocked(injectionHandle);
    if (Injection == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    else if (Injection->Closing)
    {
        Status = STATUS_FWP_INJECT_HANDLE_CLOSING;
    }
    else if (!(Injection->Flags & FWPS_INJECTION_TYPE_STREAM))
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else if (Shim.StreamInject == NULL)
    {
        Status = STATUS_FWP_TCPIP_NOT_READY;
    }
    else if (WfpFindPacketLocked(netBufferList) != NULL)
    {
        /* the stack's own indication, not data the callout owns */
        Status = STATUS_INVALID_PARAMETER;
    }
    else
    {
        Packet->Injection = Injection;
        InterlockedIncrement(&Injection->Pending);
        InsertHeadList(&WfpPackets, &Packet->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Packet, WFP_TAG);
        ExFreePoolWithTag(Buffer, WFP_TAG);
        return Status;
    }

    Status = Shim.StreamInject(EndpointId, Send, Buffer, Length, WfpInjectComplete, Packet);
    ExFreePoolWithTag(Buffer, WFP_TAG);
    if (Status != STATUS_PENDING)
    {
        WfpDereferencePacket(Packet);
        InterlockedDecrement(&Injection->Pending);
        return NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status;
    }

    WfpInjectComplete(Packet, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

/* FwpsFlowAbort0: the stack drops the TCP connection behind the flow without a reset to the peer,
   and the stream data of the flow, the data being classified included, goes nowhere. The local
   owner sees the connection reset. Only TCP flows are known to the stream interface; any other
   handle is not found. */
NTSTATUS
NTAPI
FwpsFlowAbort0(
    _In_ UINT64 flowId)
{
    WFP_SHIM_STREAM_DISPATCH Shim;
    ULONG64 EndpointId;
    KIRQL OldIrql;

    if (!WfpAbortStreamFlow(flowId, &EndpointId))
    {
        return STATUS_FWP_NOT_FOUND;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Shim = WfpShimStream;
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (Shim.FlowAbort == NULL)
    {
        return STATUS_FWP_TCPIP_NOT_READY;
    }
    return Shim.FlowAbort(EndpointId);
}
