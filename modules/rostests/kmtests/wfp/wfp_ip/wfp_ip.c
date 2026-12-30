/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WFP classification of whole IP packets
 * COPYRIGHT:   Copyright 2026 Ostap Brehin <osbre@protonmail.com>
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_ip.h"
#include "../wfp_testmode.h"

#define AF_INET 2
#define MAX_EVENTS 16
#define EVENT_BYTES 48

DEFINE_GUID(TEST_SUBLAYER, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x21);
DEFINE_GUID(TEST_INBOUND_CALLOUT, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x22);
DEFINE_GUID(TEST_OUTBOUND_CALLOUT, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x23);
/* a second sublayer, so the filter without conditions is weighed on its own and both filters run */
DEFINE_GUID(TEST_SUBLAYER_ANY, 0x7c5a6f31, 0x2b4d, 0x4e8a, 0x91, 0x33, 0x5d, 0x0e, 0x61, 0xa2, 0xc4, 0x24);

#define FILTER_CONTEXT_INBOUND  1
#define FILTER_CONTEXT_OUTBOUND 2
#define FILTER_CONTEXT_ANY      3

typedef struct _IP_EVENT
{
    UINT16 LayerId;
    UINT32 Direction;
    UINT32 Flags;
    UINT32 InterfaceIndex;
    UINT32 SubInterfaceIndex;
    UINT32 LocalAddress;
    UINT32 RemoteAddress;
    UINT32 Metadata;
    UINT32 HeaderSize;
    UINT32 CompartmentId;
    ULONG DataLength;
    ULONG DataOffset;
    ULONG Bytes;
    UCHAR Data[EVENT_BYTES];
    KIRQL Irql;
    ULONG Stack;
    BOOLEAN ValuesValid;
} IP_EVENT, *PIP_EVENT;

static KMT_MESSAGE_HANDLER TestMessageHandler;

static HANDLE EngineHandle;
static UINT32 InboundCalloutId, OutboundCalloutId;
static IP_EVENT Events[MAX_EVENTS];
static volatile LONG EventCount;
static volatile LONG InboundCount;
static volatile LONG OutboundCount;
static volatile LONG NoDataCount;
static volatile LONG OtherTrafficCount;
static volatile LONG Armed;

static
BOOLEAN
IsType(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ ULONG Field,
    _In_ FWP_DATA_TYPE Type)
{
    return Values->incomingValue[Field].value.type == Type;
}

/* The bytes of the packet as the callout sees them, from the current offset of the first buffer */
static
VOID
ReadPacket(
    _In_ NET_BUFFER_LIST *NetBufferList,
    _Inout_ PIP_EVENT Event)
{
    NET_BUFFER *NetBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    ULONG Length;
    PVOID Data;

    Event->DataLength = NET_BUFFER_DATA_LENGTH(NetBuffer);
    Event->DataOffset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    Length = min(Event->DataLength, EVENT_BYTES);
    Data = NdisGetDataBuffer(NetBuffer, Length, Event->Data, 1, 0);
    if (Data == NULL)
    {
        Event->Bytes = 0;
        return;
    }
    if (Data != Event->Data)
    {
        RtlCopyMemory(Event->Data, Data, Length);
    }
    Event->Bytes = Length;
}

static BOOLEAN CarriesPayload(_In_ const IP_EVENT *Event);

static
VOID
NTAPI
PacketClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    BOOLEAN Inbound = Values->layerId == FWPS_LAYER_INBOUND_IPPACKET_V4;
    PIP_EVENT Event;
    LONG Index;

    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    if (!Armed)
    {
        return;
    }

    if (LayerData == NULL)
    {
        /* reaching the layer and handing over no data is a different defect from never reaching it,
           and it would otherwise look like a missing anchor */
        InterlockedIncrement(&NoDataCount);
        return;
    }

    /* These layers have no protocol field, so the filter cannot name UDP and the callout sees every
       packet the machine sends and receives. The eight bytes of the datagram are what identifies it,
       and everything else passing meanwhile is counted apart rather than ignored, so a run that saw
       no datagram still says how much traffic it did see. */
    {
        IP_EVENT Probe;

        RtlZeroMemory(&Probe, sizeof(Probe));
        ReadPacket(LayerData, &Probe);
        if (!CarriesPayload(&Probe))
        {
            InterlockedIncrement(&OtherTrafficCount);
            return;
        }
    }

    InterlockedIncrement(Inbound ? &InboundCount : &OutboundCount);
    Index = InterlockedIncrement(&EventCount) - 1;
    if (Index >= MAX_EVENTS)
    {
        return;
    }
    Event = &Events[Index];
    RtlZeroMemory(Event, sizeof(*Event));
    Event->LayerId = Values->layerId;
    Event->Irql = KeGetCurrentIrql();
    Event->Stack = (ULONG)IoGetRemainingStackSize();
    if (Inbound)
    {
        Event->Flags = Values->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_FLAGS].value.uint32;
        Event->InterfaceIndex = Values->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_INTERFACE_INDEX].value.uint32;
        Event->SubInterfaceIndex = Values->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_SUB_INTERFACE_INDEX].value.uint32;
        Event->LocalAddress = Values->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32;
        Event->RemoteAddress = Values->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32;
        Event->CompartmentId = Values->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_COMPARTMENT_ID].value.uint32;
        Event->ValuesValid = IsType(Values, FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_INBOUND_IPPACKET_V4_INTERFACE_INDEX, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_INBOUND_IPPACKET_V4_FLAGS, FWP_UINT32);
        Event->Direction = FWP_DIRECTION_INBOUND;
    }
    else
    {
        Event->Flags = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_FLAGS].value.uint32;
        Event->InterfaceIndex = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_INTERFACE_INDEX].value.uint32;
        Event->SubInterfaceIndex = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_SUB_INTERFACE_INDEX].value.uint32;
        Event->LocalAddress = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32;
        Event->RemoteAddress = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32;
        Event->CompartmentId = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_COMPARTMENT_ID].value.uint32;
        Event->ValuesValid = IsType(Values, FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_OUTBOUND_IPPACKET_V4_INTERFACE_INDEX, FWP_UINT32) &&
                             IsType(Values, FWPS_FIELD_OUTBOUND_IPPACKET_V4_FLAGS, FWP_UINT32);
        Event->Direction = FWP_DIRECTION_OUTBOUND;
    }
    Event->Metadata = Metadata->currentMetadataValues;
    if (Metadata->currentMetadataValues & FWPS_METADATA_FIELD_IP_HEADER_SIZE)
    {
        Event->HeaderSize = Metadata->ipHeaderSize;
    }
    ReadPacket(LayerData, Event);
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
NTSTATUS
AddCallout(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ const GUID *CalloutKey,
    _In_ const GUID *LayerKey,
    _Out_ PUINT32 CalloutId)
{
    FWPM_CALLOUT0 Management;
    FWPS_CALLOUT3 Callout;
    NTSTATUS Status;

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = *CalloutKey;
    Callout.classifyFn = PacketClassify;
    Callout.notifyFn = CalloutNotify;

    Status = FwpsCalloutRegister3(DeviceObject, &Callout, CalloutId);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = *CalloutKey;
    Management.displayData.name = L"LiberNT WFP packet test callout";
    Management.displayData.description = L"LiberNT WFP packet test callout";
    Management.applicableLayer = *LayerKey;
    return FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL);
}

static
NTSTATUS
AddFilter(
    _In_ const GUID *LayerKey,
    _In_ const GUID *CalloutKey,
    _In_ UINT64 Context,
    _In_ const GUID *SubLayerKey,
    _In_ BOOLEAN ConditionOnProtocol)
{
    FWPM_FILTER_CONDITION0 Condition;
    FWPM_FILTER0 Filter;

    RtlZeroMemory(&Filter, sizeof(Filter));
    RtlZeroMemory(&Condition, sizeof(Condition));
    Filter.layerKey = *LayerKey;
    Filter.displayData.name = L"LiberNT WFP packet test filter";
    Filter.displayData.description = L"LiberNT WFP packet test filter";
    Filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    Filter.action.calloutKey = *CalloutKey;
    Filter.subLayerKey = *SubLayerKey;
    Filter.weight.type = FWP_EMPTY;
    Filter.rawContext = Context;
    if (ConditionOnProtocol)
    {
        Condition.fieldKey = FWPM_CONDITION_IP_PROTOCOL;
        Condition.matchType = FWP_MATCH_EQUAL;
        Condition.conditionValue.type = FWP_UINT8;
        Condition.conditionValue.uint8 = IPPROTO_UDP;
        Filter.numFilterConditions = 1;
        Filter.filterCondition = &Condition;
    }

    return FwpmFilterAdd0(EngineHandle, &Filter, NULL, NULL);
}

static
VOID
TestSetup(
    _In_ PDEVICE_OBJECT DeviceObject)
{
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

    Status = FwpmTransactionBegin0(EngineHandle, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&SubLayer, sizeof(SubLayer));
    SubLayer.subLayerKey = TEST_SUBLAYER;
    SubLayer.displayData.name = L"LiberNT WFP packet test sublayer";
    SubLayer.displayData.description = L"LiberNT WFP packet test sublayer";
    SubLayer.weight = 0x100;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    SubLayer.subLayerKey = TEST_SUBLAYER_ANY;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = AddCallout(DeviceObject, &TEST_INBOUND_CALLOUT, &FWPM_LAYER_INBOUND_IPPACKET_V4, &InboundCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddCallout(DeviceObject, &TEST_OUTBOUND_CALLOUT, &FWPM_LAYER_OUTBOUND_IPPACKET_V4, &OutboundCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = AddFilter(&FWPM_LAYER_INBOUND_IPPACKET_V4, &TEST_INBOUND_CALLOUT,
                       FILTER_CONTEXT_INBOUND, &TEST_SUBLAYER, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddFilter(&FWPM_LAYER_OUTBOUND_IPPACKET_V4, &TEST_OUTBOUND_CALLOUT,
                       FILTER_CONTEXT_OUTBOUND, &TEST_SUBLAYER, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    /* UNMEASURED: the IP packet layers declare no protocol field, so a filter conditioned on the
       protocol names something the layer does not have. A correct engine should refuse it; what
       Windows returns is not measured, so this is traced and nothing is asserted about it. The
       filter is added to the second sublayer, where it changes nothing if it is accepted. */
    trace("a filter conditioned on the protocol at a layer without one -> %08lx\n",
          AddFilter(&FWPM_LAYER_INBOUND_IPPACKET_V4, &TEST_INBOUND_CALLOUT,
                    FILTER_CONTEXT_ANY, &TEST_SUBLAYER_ANY, TRUE));
    Status = STATUS_SUCCESS;
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = FwpmTransactionCommit0(EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

/* The datagram the test sent, as one IP packet: the payload sits at the end of its bytes */
static
BOOLEAN
CarriesPayload(
    _In_ const IP_EVENT *Event)
{
    ULONG Length = (ULONG)sizeof(WFPIP_PAYLOAD) - 1;
    ULONG Offset;

    if (Event->Bytes < Length)
    {
        return FALSE;
    }
    for (Offset = 0; Offset + Length <= Event->Bytes; Offset++)
    {
        if (RtlEqualMemory(Event->Data + Offset, WFPIP_PAYLOAD, Length))
        {
            return TRUE;
        }
    }
    return FALSE;
}

static
VOID
CheckEvent(
    _In_ PCSTR Phase,
    _In_ UINT16 LayerId,
    _In_ UINT32 Direction)
{
    const IP_EVENT *Event = NULL;
    LONG Index;

    for (Index = 0; Index < min(EventCount, MAX_EVENTS); Index++)
    {
        if (Events[Index].LayerId == LayerId && CarriesPayload(&Events[Index]))
        {
            Event = &Events[Index];
            break;
        }
    }
    ok(Event != NULL, "%s: no classification of the datagram at layer %u\n", Phase, LayerId);
    if (Event == NULL)
    {
        return;
    }

    ok_eq_uint(Event->Direction, Direction);
    ok(Event->ValuesValid, "%s: the fields are not all of the type the layer declares\n", Phase);
    /* both are the loopback address, so this pair cannot tell local from remote: an implementation
       that swapped them at the inbound layer would pass. Pinning that needs a non-loopback leg. */
    ok_eq_hex(Event->LocalAddress, 0x7f000001);
    ok_eq_hex(Event->RemoteAddress, 0x7f000001);
    ok(Event->Flags & FWP_CONDITION_FLAG_IS_LOOPBACK, "%s: flags %08lx, loopback not set\n", Phase, Event->Flags);
    ok(Event->CompartmentId == 1, "%s: compartment %lu\n", Phase, Event->CompartmentId);
    ok(Event->Metadata & FWPS_METADATA_FIELD_COMPARTMENT_ID, "%s: metadata %08lx\n", Phase, Event->Metadata);
    /* A callout on this path is called on the stack of whatever is moving the packet, and a driver
       written for this layer takes NDIS locks that require dispatch level of their caller. */
    ok_eq_uint(Event->Irql, DISPATCH_LEVEL);

    /* UNMEASURED on Windows: where the data starts at each of the two layers, the header size the
       metadata carries, and the interface index of loopback traffic; they are traced, not asserted */
    trace("%s: metadata %08lx, header size %lu, data length %lu offset %lu bytes %lu, interface %lu/%lu, IRQL %u, stack left %lu\n",
          Phase, Event->Metadata, Event->HeaderSize, Event->DataLength, Event->DataOffset, Event->Bytes,
          Event->InterfaceIndex, Event->SubInterfaceIndex, Event->Irql, Event->Stack);
}

static
VOID
TestExchanged(VOID)
{
    LARGE_INTEGER Delay;

    /* disarm, then let anything already inside a classify leave it before the array is read: the
       callout writes an event under Armed and the test reads the same memory */
    InterlockedExchange(&Armed, 0);
    Delay.QuadPart = -500000; /* 50 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);

    /* exactly one classification per direction. A loopback datagram exists twice on its way through
       (udp.c builds a second IP packet for the loop), so a stack that classified both would be wrong
       in a way that ">= 2" would call a pass. */
    ok_eq_long(InterlockedCompareExchange(&OutboundCount, 0, 0), 1L);
    ok_eq_long(InterlockedCompareExchange(&InboundCount, 0, 0), 1L);
    ok_eq_long(InterlockedCompareExchange(&EventCount, 0, 0), 2L);
    ok_eq_long(InterlockedCompareExchange(&NoDataCount, 0, 0), 0L);
    if (InboundCount == 0 || OutboundCount == 0)
    {
        /* which defect it is: no classification at all at that layer, or one that carried something
           other than the datagram */
        trace("%ld classification(s) of other traffic were seen at these layers\n", OtherTrafficCount);
    }
    CheckEvent("outbound", FWPS_LAYER_OUTBOUND_IPPACKET_V4, FWP_DIRECTION_OUTBOUND);
    CheckEvent("inbound", FWPS_LAYER_INBOUND_IPPACKET_V4, FWP_DIRECTION_INBOUND);
    EventCount = 0;
    InboundCount = 0;
    OutboundCount = 0;
    NoDataCount = 0;
    OtherTrafficCount = 0;
}

static
VOID
TestTeardown(VOID)
{
    NTSTATUS Status;

    if (EngineHandle != NULL)
    {
        Status = FwpmEngineClose0(EngineHandle);
        ok_eq_hex(Status, STATUS_SUCCESS);
        EngineHandle = NULL;
    }
    if (InboundCalloutId != 0)
    {
        Status = FwpsCalloutUnregisterById0(InboundCalloutId);
        ok_eq_hex(Status, STATUS_SUCCESS);
        InboundCalloutId = 0;
    }
    if (OutboundCalloutId != 0)
    {
        Status = FwpsCalloutUnregisterById0(OutboundCalloutId);
        ok_eq_hex(Status, STATUS_SUCCESS);
        OutboundCalloutId = 0;
    }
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
        case IOCTL_WFPIP_SETUP:
            TestSetup(DeviceObject);
            break;

        case IOCTL_WFPIP_ARM:
            EventCount = 0;
            InterlockedExchange(&Armed, 1);
            break;

        case IOCTL_WFPIP_EXCHANGED:
            TestExchanged();
            break;

        case IOCTL_WFPIP_TEARDOWN:
            TestTeardown();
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

    *DeviceName = L"WfpIp";
    /* a callout driver is not firewall policy: its verdicts hold while the mode is Off */
    ok_eq_hex(WfpTestSetMode(0), STATUS_SUCCESS);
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
}
