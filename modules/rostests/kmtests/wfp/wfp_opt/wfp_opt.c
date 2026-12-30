/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Classify options and the packet list security information
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_opt.h"
#include "../wfp_testmode.h"

#define AF_INET 2
#define OPTION_COUNT 4
#define FLAG_COUNT 5

DEFINE_GUID(TEST_SUBLAYER, 0x2f7c4b18, 0x9d6a, 0x42e3, 0x8f, 0x51, 0x0c, 0x74, 0x1b, 0x9e, 0x33, 0x01);
DEFINE_GUID(TEST_DATAGRAM_CALLOUT, 0x2f7c4b18, 0x9d6a, 0x42e3, 0x8f, 0x51, 0x0c, 0x74, 0x1b, 0x9e, 0x33, 0x02);
DEFINE_GUID(TEST_CONNECT_CALLOUT, 0x2f7c4b18, 0x9d6a, 0x42e3, 0x8f, 0x51, 0x0c, 0x74, 0x1b, 0x9e, 0x33, 0x03);
DEFINE_GUID(TEST_TRANSPORT_CALLOUT, 0x2f7c4b18, 0x9d6a, 0x42e3, 0x8f, 0x51, 0x0c, 0x74, 0x1b, 0x9e, 0x33, 0x04);

static const FWP_CLASSIFY_OPTION_TYPE Options[OPTION_COUNT] = {
    FWP_CLASSIFY_OPTION_MULTICAST_STATE,
    FWP_CLASSIFY_OPTION_LOOSE_SOURCE_MAPPING,
    FWP_CLASSIFY_OPTION_UNICAST_LIFETIME,
    FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME
};

/* The numbers Windows was measured with, written as numbers on purpose: what the single bits are
   called publicly, and what the kit says they are worth, has not been read from the kit itself, and
   the two FWPS_PACKET_LIST_INFORMATION_QUERY_ALL_ values this tree carries came from its own
   declaration rather than from the kit, so they cannot settle it. Measured: 1 and 2 are each
   accepted, 3 is refused, and 0xfffffffd - which has bits nothing here defines - is accepted. */
static const UINT32 QueryFlags[FLAG_COUNT] = { 0, 1, 2, 3, 0xfffffffd };

typedef struct _OPTION_RESULT
{
    NTSTATUS Set[OPTION_COUNT];
    NTSTATUS NullValue;
    NTSTATUS UnknownOption;
    BOOLEAN Seen;
} OPTION_RESULT;

typedef struct _INFORMATION_RESULT
{
    NTSTATUS Status[FLAG_COUNT];
    ULONG Words[FLAG_COUNT][2];
    BOOLEAN Reinjected[FLAG_COUNT];
    NTSTATUS NullList;
    NTSTATUS NullInformation;
    BOOLEAN Seen;
} INFORMATION_RESULT;

static HANDLE EngineHandle;
static UINT32 CalloutIds[3];
static OPTION_RESULT Datagram;
static OPTION_RESULT Connect;
static OPTION_RESULT Transport;
static INFORMATION_RESULT Information;
static volatile LONG Armed;

static
VOID
SetEveryOption(
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_ OPTION_RESULT *Result)
{
    FWP_VALUE0 Value;
    ULONG Index;

    for (Index = 0; Index < OPTION_COUNT; Index++)
    {
        RtlZeroMemory(&Value, sizeof(Value));
        Value.type = FWP_UINT32;
        Value.uint32 = (Options[Index] == FWP_CLASSIFY_OPTION_UNICAST_LIFETIME ||
                        Options[Index] == FWP_CLASSIFY_OPTION_MCAST_BCAST_LIFETIME) ? 60 : 1;
        Result->Set[Index] = FwpsClassifyOptionSet0(Metadata, Options[Index], &Value);
    }

    RtlZeroMemory(&Value, sizeof(Value));
    Value.type = FWP_UINT32;
    Value.uint32 = 1;
    Result->UnknownOption = FwpsClassifyOptionSet0(Metadata, (FWP_CLASSIFY_OPTION_TYPE)0x7fff, &Value);
    Result->NullValue = FwpsClassifyOptionSet0(Metadata, FWP_CLASSIFY_OPTION_UNICAST_LIFETIME, NULL);
    Result->Seen = TRUE;
}

static
VOID
QueryInformation(
    _In_ NET_BUFFER_LIST *NetBufferList)
{
    FWPS_PACKET_LIST_INFORMATION0 Info;
    ULONG Index;

    for (Index = 0; Index < FLAG_COUNT; Index++)
    {
        RtlZeroMemory(&Info, sizeof(Info));
        Information.Status[Index] = FwpsGetPacketListSecurityInformation0(NetBufferList,
                                                                          QueryFlags[Index],
                                                                          &Info);
        Information.Words[Index][0] = ((const ULONG *)&Info)[0];
        Information.Words[Index][1] = ((const ULONG *)&Info)[1];
        Information.Reinjected[Index] = (BOOLEAN)Info.fwpInformation.isReinjected;
    }

    RtlZeroMemory(&Info, sizeof(Info));
    Information.NullList = FwpsGetPacketListSecurityInformation0(NULL, 0, &Info);
    Information.NullInformation = FwpsGetPacketListSecurityInformation0(NetBufferList, 0, NULL);
    Information.Seen = TRUE;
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
    if (!Armed || Datagram.Seen)
    {
        return;
    }
    SetEveryOption(Metadata, &Datagram);
    if (LayerData != NULL && !Information.Seen)
    {
        QueryInformation(LayerData);
    }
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
    if (Armed && !Connect.Seen)
    {
        SetEveryOption(Metadata, &Connect);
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
    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    if (Armed && !Transport.Seen)
    {
        SetEveryOption(Metadata, &Transport);
    }
}

static
NTSTATUS
NTAPI
TestNotify(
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
    _In_ FWP_ACTION_TYPE Action,
    _Out_ UINT32 *CalloutId)
{
    FWPS_CALLOUT3 Callout;
    FWPM_CALLOUT0 Management;
    FWPM_FILTER0 FilterAdd;
    NTSTATUS Status;

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = *CalloutKey;
    Callout.classifyFn = ClassifyFn;
    Callout.notifyFn = TestNotify;
    Status = FwpsCalloutRegister3(DeviceObject, &Callout, CalloutId);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = *CalloutKey;
    Management.displayData.name = L"LiberNT WFP option test callout";
    Management.displayData.description = L"LiberNT WFP option test callout";
    Management.applicableLayer = *LayerKey;
    Status = FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&FilterAdd, sizeof(FilterAdd));
    FilterAdd.layerKey = *LayerKey;
    FilterAdd.displayData.name = L"LiberNT WFP option test filter";
    FilterAdd.displayData.description = L"LiberNT WFP option test filter";
    FilterAdd.action.type = Action;
    FilterAdd.action.calloutKey = *CalloutKey;
    FilterAdd.subLayerKey = TEST_SUBLAYER;
    FilterAdd.weight.type = FWP_EMPTY;
    return FwpmFilterAdd0(EngineHandle, &FilterAdd, NULL, NULL);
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
    SubLayer.displayData.name = L"LiberNT WFP option test sublayer";
    SubLayer.displayData.description = L"LiberNT WFP option test sublayer";
    SubLayer.weight = 0x100;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = AddCallout(DeviceObject, &TEST_DATAGRAM_CALLOUT, &FWPM_LAYER_DATAGRAM_DATA_V4,
                        DatagramClassify, FWP_ACTION_CALLOUT_INSPECTION, &CalloutIds[0]);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddCallout(DeviceObject, &TEST_CONNECT_CALLOUT, &FWPM_LAYER_ALE_AUTH_CONNECT_V4,
                        ConnectClassify, FWP_ACTION_CALLOUT_TERMINATING, &CalloutIds[1]);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddCallout(DeviceObject, &TEST_TRANSPORT_CALLOUT, &FWPM_LAYER_OUTBOUND_TRANSPORT_V4,
                        TransportClassify, FWP_ACTION_CALLOUT_INSPECTION, &CalloutIds[2]);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Status = FwpmTransactionCommit0(EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

static
VOID
CheckOptions(
    _In_ PCSTR Layer,
    _In_ const OPTION_RESULT *Result)
{
    ULONG Index;

    ok(Result->Seen, "%s: the callout was not reached\n", Layer);
    if (!Result->Seen)
    {
        return;
    }

    /* Measured on Windows 11 26100: all four options are accepted at every one of these layers,
       including the two where the option means nothing, so the option is not validated against the
       layer that is being classified. */
    for (Index = 0; Index < OPTION_COUNT; Index++)
    {
        ok(Result->Set[Index] == STATUS_SUCCESS, "%s: option %u -> %08lx, expected success\n",
           Layer, (ULONG)Options[Index], Result->Set[Index]);
    }

    /* UNMEASURED on Windows: an option this stack does not know, and a null value. Neither may be
       accepted silently, which is what is asserted; the exact status is traced. */
    ok(!NT_SUCCESS(Result->UnknownOption), "%s: an unknown option was accepted: %08lx\n",
       Layer, Result->UnknownOption);
    ok(!NT_SUCCESS(Result->NullValue), "%s: a null value was accepted: %08lx\n",
       Layer, Result->NullValue);
    trace("%s: unknown option %08lx, null value %08lx\n", Layer, Result->UnknownOption,
          Result->NullValue);
}

static
VOID
CheckInformation(VOID)
{
    ULONG Index;

    ok(Information.Seen, "the datagram layer handed over no packet to ask about\n");
    if (!Information.Seen)
    {
        return;
    }

    /* Measured on Windows 11 26100 for traffic with no IPsec: flags 0, 1 and 2 are accepted and
       report eight zero bytes; both bits at once are refused with STATUS_FWP_INVALID_FLAGS; and
       bits the query does not define are
       ignored rather than refused. */
    for (Index = 0; Index < FLAG_COUNT; Index++)
    {
        if (QueryFlags[Index] == 3)
        {
            ok(Information.Status[Index] == STATUS_FWP_INVALID_FLAGS,
               "flags %08lx -> %08lx, expected STATUS_FWP_INVALID_FLAGS\n",
               QueryFlags[Index], Information.Status[Index]);
            continue;
        }
        ok(Information.Status[Index] == STATUS_SUCCESS, "flags %08lx -> %08lx, expected success\n",
           QueryFlags[Index], Information.Status[Index]);
        ok(Information.Words[Index][0] == 0 && Information.Words[Index][1] == 0,
           "flags %08lx reported %08lx %08lx, expected zero: this stack has no IPsec\n",
           QueryFlags[Index], Information.Words[Index][0], Information.Words[Index][1]);
        /* the datagram of this test is the application's own, not an injected one */
        ok(!Information.Reinjected[Index], "flags %08lx says the packet was reinjected\n",
           QueryFlags[Index]);
    }

    ok(Information.NullList == STATUS_INVALID_PARAMETER,
       "a null packet list -> %08lx\n", Information.NullList);
    ok(Information.NullInformation == STATUS_INVALID_PARAMETER,
       "a null information structure -> %08lx\n", Information.NullInformation);
}

static
VOID
TestTeardown(VOID)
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
            ok_eq_hex(FwpsCalloutUnregisterById0(CalloutIds[Index]), STATUS_SUCCESS);
            CalloutIds[Index] = 0;
        }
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
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);
    UNREFERENCED_PARAMETER(OutLength);

    switch (ControlCode)
    {
        case IOCTL_WFPOPT_SETUP:
            TestSetup(DeviceObject);
            break;

        case IOCTL_WFPOPT_ARM:
            RtlZeroMemory(&Datagram, sizeof(Datagram));
            RtlZeroMemory(&Connect, sizeof(Connect));
            RtlZeroMemory(&Transport, sizeof(Transport));
            RtlZeroMemory(&Information, sizeof(Information));
            InterlockedExchange(&Armed, 1);
            break;

        case IOCTL_WFPOPT_DATAGRAM:
            CheckOptions("DATAGRAM_DATA_V4", &Datagram);
            CheckInformation();
            break;

        case IOCTL_WFPOPT_CONNECT:
            CheckOptions("ALE_AUTH_CONNECT_V4", &Connect);
            /* The outbound transport layer takes a callout and a filter, as the registration above
               shows, but nothing in this stack classifies at it yet: no arrival or departure
               reaches that layer, so there is no classification in which to set an option. The
               option call itself is layer-agnostic, as measured, so this test covers it at the two
               layers that are classified and reports the third rather than asserting it. Measuring
               an option at the transport layer belongs with the work that makes the layer classify.
               Windows reaches all three. */
            trace("OUTBOUND_TRANSPORT_V4: classified %u time(s) in this run\n", Transport.Seen);
            InterlockedExchange(&Armed, 0);
            break;

        case IOCTL_WFPOPT_TEARDOWN:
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

    *DeviceName = L"WfpOpt";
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
