/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Measurement probe for the undocumented WFP injection and option calls
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

/* This is a PROBE, not a test. It asks Windows what it does and prints the answers; it asserts
 * almost nothing, because what the answers should be is exactly what is not known yet. It is meant
 * to be run on Windows 11 and read, and it is deliberately not in the launcher of our own image:
 * every call it makes is still a raising stub there, and a probe that bugchecks measures nothing. */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_probe.h"
#include "../wfp_testmode.h"

#define AF_INET 2
#define PROBE_TAG 'bPfW'
#define PAYLOAD_BYTES 8

DEFINE_GUID(PROBE_SUBLAYER, 0x4a1d9e02, 0x6c73, 0x4f15, 0xb2, 0x44, 0x7e, 0x10, 0x3f, 0x8b, 0xd5, 0x01);
DEFINE_GUID(PROBE_IPPACKET_CALLOUT, 0x4a1d9e02, 0x6c73, 0x4f15, 0xb2, 0x44, 0x7e, 0x10, 0x3f, 0x8b, 0xd5, 0x02);
DEFINE_GUID(PROBE_CONNECT_CALLOUT, 0x4a1d9e02, 0x6c73, 0x4f15, 0xb2, 0x44, 0x7e, 0x10, 0x3f, 0x8b, 0xd5, 0x03);
DEFINE_GUID(PROBE_TRANSPORT_CALLOUT, 0x4a1d9e02, 0x6c73, 0x4f15, 0xb2, 0x44, 0x7e, 0x10, 0x3f, 0x8b, 0xd5, 0x04);
DEFINE_GUID(PROBE_DATAGRAM_CALLOUT, 0x4a1d9e02, 0x6c73, 0x4f15, 0xb2, 0x44, 0x7e, 0x10, 0x3f, 0x8b, 0xd5, 0x05);
DEFINE_GUID(PROBE_FLOW_CALLOUT, 0x4a1d9e02, 0x6c73, 0x4f15, 0xb2, 0x44, 0x7e, 0x10, 0x3f, 0x8b, 0xd5, 0x06);

static HANDLE EngineHandle;
static HANDLE InjectNetwork;
static HANDLE InjectNetworkOther;
static HANDLE InjectTransport;
static NDIS_HANDLE PoolHandle;
static UINT32 CalloutIds[5];
static WFPPROBE_SETUP Setup;
static volatile LONG ArmInjectState;
static volatile LONG ArmOptions;
static volatile LONG ArmAbort;
static volatile LONG OptionsSeen;
static volatile LONG AbortsDone;
static KEVENT InjectDone;
static NTSTATUS InjectStatus;

/* ------------------------------------------------------------------ packets */

typedef struct _PROBE_PACKET
{
    PVOID Buffer;
    PMDL Mdl;
    NET_BUFFER_LIST *Nbl;
    ULONG Length;
} PROBE_PACKET, *PPROBE_PACKET;

static
USHORT
Checksum(
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    ULONG Sum = 0;
    ULONG Index;

    for (Index = 0; Index + 1 < Length; Index += 2)
    {
        Sum += (Data[Index] << 8) | Data[Index + 1];
    }
    if (Index < Length)
    {
        Sum += Data[Index] << 8;
    }
    while (Sum >> 16)
    {
        Sum = (Sum & 0xffff) + (Sum >> 16);
    }
    return (USHORT)~Sum;
}

static
VOID
FreePacket(
    _Inout_ PPROBE_PACKET Packet)
{
    if (Packet->Nbl != NULL)
    {
        FwpsFreeNetBufferList0(Packet->Nbl);
        Packet->Nbl = NULL;
    }
    if (Packet->Mdl != NULL)
    {
        IoFreeMdl(Packet->Mdl);
        Packet->Mdl = NULL;
    }
    if (Packet->Buffer != NULL)
    {
        ExFreePoolWithTag(Packet->Buffer, PROBE_TAG);
        Packet->Buffer = NULL;
    }
}

/* An IPv4 UDP datagram, header included, built by hand so the source address can be one that is
 * not ours. Byte order is written out rather than using htons, which is not available here. */
static
NTSTATUS
BuildPacket(
    _In_ ULONG SourceAddress,
    _In_ ULONG DestinationAddress,
    _In_ USHORT SourcePort,
    _In_ USHORT DestinationPort,
    _In_reads_bytes_(PAYLOAD_BYTES) const CHAR *Payload,
    _Out_ PPROBE_PACKET Packet)
{
    UCHAR *Bytes;
    ULONG Length = 20 + 8 + PAYLOAD_BYTES;
    NTSTATUS Status;

    RtlZeroMemory(Packet, sizeof(*Packet));
    Packet->Buffer = ExAllocatePoolZero(NonPagedPoolNx, Length, PROBE_TAG);
    if (Packet->Buffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Packet->Length = Length;
    Bytes = Packet->Buffer;

    Bytes[0] = 0x45;                         /* version 4, 20 byte header */
    Bytes[1] = 0;                            /* dscp */
    Bytes[2] = (UCHAR)(Length >> 8);
    Bytes[3] = (UCHAR)Length;
    Bytes[4] = 0x4b;                         /* identification, anything */
    Bytes[5] = 0x1d;
    Bytes[6] = 0;                            /* no fragmentation */
    Bytes[7] = 0;
    Bytes[8] = 128;                          /* ttl */
    Bytes[9] = 17;                           /* UDP */
    Bytes[12] = (UCHAR)(SourceAddress >> 24);
    Bytes[13] = (UCHAR)(SourceAddress >> 16);
    Bytes[14] = (UCHAR)(SourceAddress >> 8);
    Bytes[15] = (UCHAR)SourceAddress;
    Bytes[16] = (UCHAR)(DestinationAddress >> 24);
    Bytes[17] = (UCHAR)(DestinationAddress >> 16);
    Bytes[18] = (UCHAR)(DestinationAddress >> 8);
    Bytes[19] = (UCHAR)DestinationAddress;
    Bytes[10] = 0;
    Bytes[11] = 0;
    {
        USHORT Sum = Checksum(Bytes, 20);
        Bytes[10] = (UCHAR)(Sum >> 8);
        Bytes[11] = (UCHAR)Sum;
    }

    Bytes[20] = (UCHAR)(SourcePort >> 8);
    Bytes[21] = (UCHAR)SourcePort;
    Bytes[22] = (UCHAR)(DestinationPort >> 8);
    Bytes[23] = (UCHAR)DestinationPort;
    Bytes[24] = (UCHAR)((8 + PAYLOAD_BYTES) >> 8);
    Bytes[25] = (UCHAR)(8 + PAYLOAD_BYTES);
    Bytes[26] = 0;                           /* no UDP checksum: legal in IPv4 */
    Bytes[27] = 0;
    RtlCopyMemory(&Bytes[28], Payload, PAYLOAD_BYTES);

    Packet->Mdl = IoAllocateMdl(Packet->Buffer, Length, FALSE, FALSE, NULL);
    if (Packet->Mdl == NULL)
    {
        FreePacket(Packet);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(Packet->Mdl);

    Status = FwpsAllocateNetBufferAndNetBufferList0(PoolHandle, 0, 0, Packet->Mdl, 0, Length,
                                                   &Packet->Nbl);
    if (!NT_SUCCESS(Status))
    {
        FreePacket(Packet);
    }
    return Status;
}

static
VOID
NTAPI
InjectComplete(
    _In_ VOID *Context,
    _Inout_ NET_BUFFER_LIST *NetBufferList,
    _In_ BOOLEAN Dispatch)
{
    PPROBE_PACKET Packet = Context;

    UNREFERENCED_PARAMETER(Dispatch);

    InjectStatus = NetBufferList->Status;
    /* the injection took ownership on success, so everything it was given is released here */
    Packet->Nbl = NULL;
    FwpsFreeNetBufferList0(NetBufferList);
    if (Packet->Mdl != NULL)
    {
        IoFreeMdl(Packet->Mdl);
        Packet->Mdl = NULL;
    }
    if (Packet->Buffer != NULL)
    {
        ExFreePoolWithTag(Packet->Buffer, PROBE_TAG);
        Packet->Buffer = NULL;
    }
    KeSetEvent(&InjectDone, IO_NO_INCREMENT, FALSE);
}

/* Each case uses this one packet and waits for its completion before the next, so the completion
 * never writes to memory a case has left behind. */
static PROBE_PACKET ProbePacket;

static
VOID
WaitAndReport(
    _In_ PCSTR Case,
    _In_ NTSTATUS CallStatus)
{
    LARGE_INTEGER Timeout;

    trace("PROBE %s: call returned %08lx\n", Case, CallStatus);
    if (!NT_SUCCESS(CallStatus))
    {
        /* nothing was taken: the list and what it points at are still ours */
        FreePacket(&ProbePacket);
        return;
    }

    Timeout.QuadPart = -20000000; /* 2 s */
    if (KeWaitForSingleObject(&InjectDone, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        /* deliberately leaked rather than freed under a completion that may still run */
        trace("PROBE %s: no completion within 2 s\n", Case);
        return;
    }
    trace("PROBE %s: completion status %08lx\n", Case, InjectStatus);
}

/* ------------------------------------------------------------------ callouts */

static
VOID
ReportOptions(
    _In_ PCSTR Layer,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata)
{
    static const FWP_CLASSIFY_OPTION_TYPE Options[] = {
        FWP_CLASSIFY_OPTION_MULTICAST_STATE,
        FWP_CLASSIFY_OPTION_LOOSE_SOURCE_MAPPING,
        FWP_CLASSIFY_OPTION_UNICAST_LIFETIME,
        FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME
    };
    static const CHAR *Names[] = {
        "MULTICAST_STATE", "LOOSE_SOURCE_MAPPING", "UNICAST_LIFETIME", "MCAST_BCAST_LIFETIME"
    };
    FWP_VALUE0 Value;
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Options); Index++)
    {
        RtlZeroMemory(&Value, sizeof(Value));
        Value.type = FWP_UINT32;
        /* 60 seconds for the two lifetimes, 1 for the other two: all four are plausible values a
           callout would set, so a refusal is about the option and the layer, not the value */
        Value.uint32 = (Options[Index] == FWP_CLASSIFY_OPTION_UNICAST_LIFETIME ||
                        Options[Index] == FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME) ? 60 : 1;
        trace("PROBE C: %s FwpsClassifyOptionSet0(%s) -> %08lx\n", Layer, Names[Index],
              FwpsClassifyOptionSet0(Metadata, Options[Index], &Value));
    }
}

static
VOID
ReportSecurityInformation(
    _In_ PCSTR Layer,
    _In_ NET_BUFFER_LIST *NetBufferList)
{
    static const UINT32 Flags[] = { 0, 1, 2, 3, FWPS_PACKET_LIST_INFORMATION_QUERY_ALL_INBOUND };
    FWPS_PACKET_LIST_INFORMATION0 Information;
    NTSTATUS Status;
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Flags); Index++)
    {
        RtlZeroMemory(&Information, sizeof(Information));
        Status = FwpsGetPacketListSecurityInformation0(NetBufferList, Flags[Index], &Information);
        trace("PROBE C: %s FwpsGetPacketListSecurityInformation0(flags %08lx) -> %08lx, "
              "%lu bytes: %08lx %08lx %08lx %08lx, reinjected %u\n",
              Layer, Flags[Index], Status, (ULONG)sizeof(Information),
              ((const ULONG *)&Information)[0], ((const ULONG *)&Information)[1],
              sizeof(Information) > 8 ? ((const ULONG *)&Information)[2] : 0,
              sizeof(Information) > 12 ? ((const ULONG *)&Information)[3] : 0,
              Information.fwpInformation.isReinjected);
    }
}

static
VOID
NTAPI
IpPacketClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    FWPS_PACKET_INJECTION_STATE Own, Other;
    HANDLE OwnContext = NULL, OtherContext = NULL;

    UNREFERENCED_PARAMETER(Metadata);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    if (!ArmInjectState || LayerData == NULL)
    {
        return;
    }

    Own = FwpsQueryPacketInjectionState0(InjectNetwork, LayerData, &OwnContext);
    Other = FwpsQueryPacketInjectionState0(InjectNetworkOther, LayerData, &OtherContext);
    trace("PROBE A: outbound classify, injection state %d by the injecting handle and %d by another, "
          "local %08lx remote %08lx interface %lu, flags %08lx\n", Own, Other,
          Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32,
          Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32,
          Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_INTERFACE_INDEX].value.uint32,
          Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_FLAGS].value.uint32);
}

static
VOID
NTAPI
ConnectClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    UNREFERENCED_PARAMETER(Values);
    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_PERMIT;
    if (ArmOptions)
    {
        InterlockedIncrement(&OptionsSeen);
        ReportOptions("ALE_AUTH_CONNECT_V4", Metadata);
    }
}

static
VOID
NTAPI
TransportClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    UNREFERENCED_PARAMETER(Values);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    if (!ArmOptions)
    {
        return;
    }
    InterlockedIncrement(&OptionsSeen);
    ReportOptions("OUTBOUND_TRANSPORT_V4", Metadata);
    if (LayerData != NULL)
    {
        ReportSecurityInformation("OUTBOUND_TRANSPORT_V4", LayerData);
    }
}

static
VOID
NTAPI
DatagramClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    UNREFERENCED_PARAMETER(Values);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    if (!ArmOptions)
    {
        return;
    }
    InterlockedIncrement(&OptionsSeen);
    ReportOptions("DATAGRAM_DATA_V4", Metadata);
    if (LayerData != NULL)
    {
        ReportSecurityInformation("DATAGRAM_DATA_V4", LayerData);
    }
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
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Values);
    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_PERMIT;
    if (!ArmAbort)
    {
        return;
    }
    if ((Metadata->currentMetadataValues & FWPS_METADATA_FIELD_FLOW_HANDLE) == 0)
    {
        trace("PROBE D: flow established with no flow handle, metadata %08lx\n",
              Metadata->currentMetadataValues);
        return;
    }

    /* the point of the case: the flow is aborted from inside the classify that established it,
       which is while the connect that caused it has not yet returned to the application */
    Status = FwpsFlowAbort0(Metadata->flowHandle);
    InterlockedIncrement(&AbortsDone);
    trace("PROBE D: FwpsFlowAbort0 from ALE_FLOW_ESTABLISHED_V4 -> %08lx\n", Status);
}

/* ------------------------------------------------------------------ the cases */

static
VOID
CaseSendForeign(VOID)
{
    NTSTATUS Status;

    /* A: a whole packet whose source is not an address of this machine */
    KeClearEvent(&InjectDone);
    Status = BuildPacket(0x0a090909, Setup.RemoteAddress, 55555, Setup.RemotePort, "PROBEA01",
                         &ProbePacket);
    trace("PROBE A: packet built %08lx, %lu bytes, source 10.9.9.9, destination %08lx port %u\n",
          Status, ProbePacket.Length, Setup.RemoteAddress, Setup.RemotePort);
    if (!NT_SUCCESS(Status))
    {
        return;
    }

    InterlockedExchange(&ArmInjectState, 1);
    Status = FwpsInjectNetworkSendAsync0(InjectNetwork, NULL, 0, UNSPECIFIED_COMPARTMENT_ID,
                                         ProbePacket.Nbl, InjectComplete, &ProbePacket);
    WaitAndReport("A", Status);
    InterlockedExchange(&ArmInjectState, 0);
}

static
VOID
InjectReceiveOnce(
    _In_ PCSTR Case,
    _In_ BOOLEAN Transport,
    _In_ ULONG InterfaceIndex,
    _In_reads_bytes_(PAYLOAD_BYTES) const CHAR *Payload)
{
    NTSTATUS Status;

    KeClearEvent(&InjectDone);
    Status = BuildPacket(0x7f000001, 0x7f000001, 55556, Setup.LocalPort, Payload, &ProbePacket);
    if (!NT_SUCCESS(Status))
    {
        trace("PROBE %s: packet build failed %08lx\n", Case, Status);
        return;
    }
    trace("PROBE %s: %s receive injection of UDP 127.0.0.1 -> 127.0.0.1:%u at interface %lu\n",
          Case, Transport ? "transport" : "network", Setup.LocalPort, InterfaceIndex);

    if (Transport)
    {
        Status = FwpsInjectTransportReceiveAsync0(InjectTransport, NULL, NULL, 0, AF_INET,
                                                  UNSPECIFIED_COMPARTMENT_ID,
                                                  (IF_INDEX)InterfaceIndex, 0, ProbePacket.Nbl,
                                                  InjectComplete, &ProbePacket);
    }
    else
    {
        Status = FwpsInjectNetworkReceiveAsync0(InjectNetwork, NULL, 0,
                                                UNSPECIFIED_COMPARTMENT_ID,
                                                (IF_INDEX)InterfaceIndex, 0, ProbePacket.Nbl,
                                                InjectComplete, &ProbePacket);
    }
    WaitAndReport(Case, Status);
}

static
VOID
CaseReceiveInject(VOID)
{
    /* B: the same datagram four ways. The user half reports which of the payloads arrived on its
       socket, so a success status that delivers nothing is visible as such. */
    InjectReceiveOnce("B1 (network, loopback interface)", FALSE, Setup.LoopbackIndex, "PROBEB01");
    InjectReceiveOnce("B2 (network, real interface)", FALSE, Setup.RealIndex, "PROBEB02");
    InjectReceiveOnce("B3 (transport, loopback interface)", TRUE, Setup.LoopbackIndex, "PROBEB03");
    InjectReceiveOnce("B4 (transport, real interface)", TRUE, Setup.RealIndex, "PROBEB04");
    trace("PROBE B: loopback interface %lu luid %I64x, real interface %lu luid %I64x\n",
          Setup.LoopbackIndex, Setup.LoopbackLuid, Setup.RealIndex, Setup.RealLuid);
}

/* ------------------------------------------------------------------ plumbing */

/* Windows refuses a callout with no notify function: every registration in the first run of this
   probe failed with FWP_E_NULL_POINTER and nothing was measured. It is called when a filter that
   uses the callout is added or removed, and a probe has nothing to do with either. */
static
NTSTATUS
NTAPI
ProbeNotify(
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
NTSTATUS
AddCallout(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ const GUID *CalloutKey,
    _In_ const GUID *LayerKey,
    _In_ FWPS_CALLOUT_CLASSIFY_FN3 ClassifyFn,
    _Out_ UINT32 *CalloutId)
{
    FWPS_CALLOUT3 Callout;
    FWPM_CALLOUT0 Management;
    NTSTATUS Status;

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = *CalloutKey;
    Callout.classifyFn = ClassifyFn;
    Callout.notifyFn = ProbeNotify;
    Status = FwpsCalloutRegister3(DeviceObject, &Callout, CalloutId);
    if (!NT_SUCCESS(Status))
    {
        trace("PROBE: FwpsCalloutRegister3 refused the callout: %08lx\n", Status);
        return Status;
    }

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = *CalloutKey;
    Management.displayData.name = L"LiberNT WFP probe callout";
    Management.displayData.description = L"LiberNT WFP probe callout";
    Management.applicableLayer = *LayerKey;
    return FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL);
}

static
NTSTATUS
AddFilter(
    _In_ const GUID *LayerKey,
    _In_ const GUID *CalloutKey,
    _In_ FWP_ACTION_TYPE Action)
{
    FWPM_FILTER0 Filter;

    RtlZeroMemory(&Filter, sizeof(Filter));
    Filter.layerKey = *LayerKey;
    Filter.displayData.name = L"LiberNT WFP probe filter";
    Filter.displayData.description = L"LiberNT WFP probe filter";
    Filter.action.type = Action;
    Filter.action.calloutKey = *CalloutKey;
    Filter.subLayerKey = PROBE_SUBLAYER;
    Filter.weight.type = FWP_EMPTY;
    return FwpmFilterAdd0(EngineHandle, &Filter, NULL, NULL);
}

static
VOID
ProbeSetup(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    NET_BUFFER_LIST_POOL_PARAMETERS Pool;
    FWPM_SUBLAYER0 SubLayer;
    FWPM_SESSION0 Session;
    NTSTATUS Status;

    RtlZeroMemory(&Pool, sizeof(Pool));
    Pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.fAllocateNetBuffer = TRUE;
    Pool.PoolTag = PROBE_TAG;
    PoolHandle = NdisAllocateNetBufferListPool(NULL, &Pool);
    ok(PoolHandle != NULL, "no net buffer list pool\n");

    Status = FwpsInjectionHandleCreate0(AF_INET, FWPS_INJECTION_TYPE_NETWORK, &InjectNetwork);
    trace("PROBE: network injection handle %08lx\n", Status);
    Status = FwpsInjectionHandleCreate0(AF_INET, FWPS_INJECTION_TYPE_NETWORK, &InjectNetworkOther);
    trace("PROBE: second network injection handle %08lx\n", Status);
    Status = FwpsInjectionHandleCreate0(AF_INET, FWPS_INJECTION_TYPE_TRANSPORT, &InjectTransport);
    trace("PROBE: transport injection handle %08lx\n", Status);

    RtlZeroMemory(&Session, sizeof(Session));
    Session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    Status = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &Session, &EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        EngineHandle = NULL;
        return;
    }

    RtlZeroMemory(&SubLayer, sizeof(SubLayer));
    SubLayer.subLayerKey = PROBE_SUBLAYER;
    SubLayer.displayData.name = L"LiberNT WFP probe sublayer";
    SubLayer.displayData.description = L"LiberNT WFP probe sublayer";
    SubLayer.weight = 0x100;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = AddCallout(DeviceObject, &PROBE_IPPACKET_CALLOUT, &FWPM_LAYER_OUTBOUND_IPPACKET_V4,
                        IpPacketClassify, &CalloutIds[0]);
    trace("PROBE: outbound IP packet callout %08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        trace("PROBE: outbound IP packet filter %08lx\n",
              AddFilter(&FWPM_LAYER_OUTBOUND_IPPACKET_V4, &PROBE_IPPACKET_CALLOUT,
                        FWP_ACTION_CALLOUT_INSPECTION));
    }

    Status = AddCallout(DeviceObject, &PROBE_CONNECT_CALLOUT, &FWPM_LAYER_ALE_AUTH_CONNECT_V4,
                        ConnectClassify, &CalloutIds[1]);
    trace("PROBE: connect callout %08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        trace("PROBE: connect filter %08lx\n",
              AddFilter(&FWPM_LAYER_ALE_AUTH_CONNECT_V4, &PROBE_CONNECT_CALLOUT,
                        FWP_ACTION_CALLOUT_TERMINATING));
    }

    Status = AddCallout(DeviceObject, &PROBE_TRANSPORT_CALLOUT, &FWPM_LAYER_OUTBOUND_TRANSPORT_V4,
                        TransportClassify, &CalloutIds[2]);
    trace("PROBE: outbound transport callout %08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        trace("PROBE: outbound transport filter %08lx\n",
              AddFilter(&FWPM_LAYER_OUTBOUND_TRANSPORT_V4, &PROBE_TRANSPORT_CALLOUT,
                        FWP_ACTION_CALLOUT_INSPECTION));
    }

    Status = AddCallout(DeviceObject, &PROBE_DATAGRAM_CALLOUT, &FWPM_LAYER_DATAGRAM_DATA_V4,
                        DatagramClassify, &CalloutIds[3]);
    trace("PROBE: datagram callout %08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        trace("PROBE: datagram filter %08lx\n",
              AddFilter(&FWPM_LAYER_DATAGRAM_DATA_V4, &PROBE_DATAGRAM_CALLOUT,
                        FWP_ACTION_CALLOUT_INSPECTION));
    }

    Status = AddCallout(DeviceObject, &PROBE_FLOW_CALLOUT, &FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4,
                        FlowClassify, &CalloutIds[4]);
    trace("PROBE: flow established callout %08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        trace("PROBE: flow established filter %08lx\n",
              AddFilter(&FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4, &PROBE_FLOW_CALLOUT,
                        FWP_ACTION_CALLOUT_TERMINATING));
    }
}

static
VOID
ProbeTeardown(VOID)
{
    ULONG Index;

    if (EngineHandle != NULL)
    {
        FwpmEngineClose0(EngineHandle);
        EngineHandle = NULL;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(CalloutIds); Index++)
    {
        if (CalloutIds[Index] != 0)
        {
            trace("PROBE: unregister callout %lu -> %08lx\n", Index,
                  FwpsCalloutUnregisterById0(CalloutIds[Index]));
            CalloutIds[Index] = 0;
        }
    }
    if (InjectNetwork != NULL)
    {
        FwpsInjectionHandleDestroy0(InjectNetwork);
        InjectNetwork = NULL;
    }
    if (InjectNetworkOther != NULL)
    {
        FwpsInjectionHandleDestroy0(InjectNetworkOther);
        InjectNetworkOther = NULL;
    }
    if (InjectTransport != NULL)
    {
        FwpsInjectionHandleDestroy0(InjectTransport);
        InjectTransport = NULL;
    }
    if (PoolHandle != NULL)
    {
        NdisFreeNetBufferListPool(PoolHandle);
        PoolHandle = NULL;
    }
}

static
NTSTATUS
TestMessageHandler(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    UNREFERENCED_PARAMETER(OutLength);

    switch (ControlCode)
    {
        case IOCTL_WFPPROBE_SETUP:
            if (Buffer == NULL || InLength < sizeof(WFPPROBE_SETUP))
            {
                return STATUS_INVALID_PARAMETER;
            }
            RtlCopyMemory(&Setup, Buffer, sizeof(Setup));
            KeInitializeEvent(&InjectDone, NotificationEvent, FALSE);
            ProbeSetup(DeviceObject);
            break;

        case IOCTL_WFPPROBE_SEND_FOREIGN:
            CaseSendForeign();
            break;

        case IOCTL_WFPPROBE_RECV_INJECT:
            CaseReceiveInject();
            break;

        case IOCTL_WFPPROBE_OPTIONS_ARM:
            OptionsSeen = 0;
            InterlockedExchange(&ArmOptions, 1);
            break;

        case IOCTL_WFPPROBE_OPTIONS_DONE:
            InterlockedExchange(&ArmOptions, 0);
            trace("PROBE C: %ld classifications reported their options\n", OptionsSeen);
            break;

        case IOCTL_WFPPROBE_ABORT_ARM:
            AbortsDone = 0;
            InterlockedExchange(&ArmAbort, 1);
            break;

        case IOCTL_WFPPROBE_ABORT_DONE:
            InterlockedExchange(&ArmAbort, 0);
            trace("PROBE D: %ld flows aborted from the established classify\n", AbortsDone);
            break;

        case IOCTL_WFPPROBE_TEARDOWN:
            ProbeTeardown();
            break;

        default:
            return STATUS_NOT_SUPPORTED;
    }

    return STATUS_SUCCESS;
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

    *DeviceName = L"WfpProbe";
    /* traced, not asserted: on Windows there is no such device, and the probe is meant to run there */
    trace("PROBE: enforcement mode off -> %08lx\n", WfpTestSetMode(0));
    KmtRegisterMessageHandler(0, NULL, TestMessageHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);

    ProbeTeardown();
    (VOID)WfpTestSetMode(0);
}
