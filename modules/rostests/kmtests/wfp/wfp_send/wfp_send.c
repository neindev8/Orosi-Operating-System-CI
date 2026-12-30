/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A network layer send injection, and what the stack makes of it
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_send.h"
#include "../wfp_testmode.h"

#define AF_INET 2
#define SEND_TAG 'dnSW'
#define PAYLOAD_BYTES 8

DEFINE_GUID(TEST_SUBLAYER, 0x5c93e8a1, 0x47d2, 0x4b06, 0x9e, 0x3f, 0x62, 0x80, 0x1a, 0x55, 0x77, 0x01);
DEFINE_GUID(TEST_PACKET_CALLOUT, 0x5c93e8a1, 0x47d2, 0x4b06, 0x9e, 0x3f, 0x62, 0x80, 0x1a, 0x55, 0x77, 0x02);

typedef struct _SEND_PACKET
{
    PVOID Buffer;
    PMDL Mdl;
    PNET_BUFFER_LIST Nbl;
    ULONG Length;
} SEND_PACKET, *PSEND_PACKET;

static HANDLE EngineHandle;
static HANDLE PoolHandle;
static HANDLE InjectHandle;
static HANDLE InjectOther;
static UINT32 CalloutId;
static SEND_PACKET Packet;
static KEVENT InjectDone;
static volatile LONG Armed;

/* what the injected packet looked like when it came back round to be classified */
static NTSTATUS CallStatus = STATUS_UNSUCCESSFUL;
static NTSTATUS CompletionStatus = STATUS_UNSUCCESSFUL;
static BOOLEAN Seen;
static FWPS_PACKET_INJECTION_STATE StateOwn;
static FWPS_PACKET_INJECTION_STATE StateOther;
static ULONG SeenLocal;
static ULONG SeenRemote;
static ULONG SeenInterface;
static ULONG SeenFlags;

static
USHORT
Checksum(
    _In_reads_bytes_(Length) const UCHAR *Bytes,
    _In_ ULONG Length)
{
    ULONG Sum = 0;
    ULONG Index;

    for (Index = 0; Index + 1 < Length; Index += 2)
    {
        Sum += ((ULONG)Bytes[Index] << 8) | Bytes[Index + 1];
    }
    if (Index < Length)
    {
        Sum += (ULONG)Bytes[Index] << 8;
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
    _Inout_ PSEND_PACKET Target)
{
    if (Target->Nbl != NULL)
    {
        FwpsFreeNetBufferList0(Target->Nbl);
        Target->Nbl = NULL;
    }
    if (Target->Mdl != NULL)
    {
        IoFreeMdl(Target->Mdl);
        Target->Mdl = NULL;
    }
    if (Target->Buffer != NULL)
    {
        ExFreePoolWithTag(Target->Buffer, SEND_TAG);
        Target->Buffer = NULL;
    }
}

static
NTSTATUS
BuildPacket(
    _Out_ PSEND_PACKET Target)
{
    UCHAR *Bytes;
    ULONG Length = 20 + 8 + PAYLOAD_BYTES;
    USHORT Sum;
    NTSTATUS Status;

    RtlZeroMemory(Target, sizeof(*Target));
    Target->Buffer = ExAllocatePoolZero(NonPagedPoolNx, Length, SEND_TAG);
    if (Target->Buffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Target->Length = Length;
    Bytes = Target->Buffer;

    Bytes[0] = 0x45;
    Bytes[2] = (UCHAR)(Length >> 8);
    Bytes[3] = (UCHAR)Length;
    Bytes[4] = 0x4b;
    Bytes[5] = 0x1d;
    Bytes[8] = 128;
    Bytes[9] = 17;
    Bytes[12] = (UCHAR)(WFPSEND_SOURCE >> 24);
    Bytes[13] = (UCHAR)(WFPSEND_SOURCE >> 16);
    Bytes[14] = (UCHAR)(WFPSEND_SOURCE >> 8);
    Bytes[15] = (UCHAR)WFPSEND_SOURCE;
    Bytes[16] = (UCHAR)(WFPSEND_DESTINATION >> 24);
    Bytes[17] = (UCHAR)(WFPSEND_DESTINATION >> 16);
    Bytes[18] = (UCHAR)(WFPSEND_DESTINATION >> 8);
    Bytes[19] = (UCHAR)WFPSEND_DESTINATION;
    Sum = Checksum(Bytes, 20);
    Bytes[10] = (UCHAR)(Sum >> 8);
    Bytes[11] = (UCHAR)Sum;

    Bytes[20] = (UCHAR)(55555 >> 8);
    Bytes[21] = (UCHAR)55555;
    Bytes[22] = (UCHAR)(WFPSEND_PORT >> 8);
    Bytes[23] = (UCHAR)WFPSEND_PORT;
    Bytes[24] = (UCHAR)((8 + PAYLOAD_BYTES) >> 8);
    Bytes[25] = (UCHAR)(8 + PAYLOAD_BYTES);
    RtlCopyMemory(&Bytes[28], "SENDINJ1", PAYLOAD_BYTES);

    Target->Mdl = IoAllocateMdl(Target->Buffer, Length, FALSE, FALSE, NULL);
    if (Target->Mdl == NULL)
    {
        FreePacket(Target);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(Target->Mdl);

    Status = FwpsAllocateNetBufferAndNetBufferList0(PoolHandle, 0, 0, Target->Mdl, 0, Length,
                                                   &Target->Nbl);
    if (!NT_SUCCESS(Status))
    {
        FreePacket(Target);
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
    PSEND_PACKET Target = Context;

    UNREFERENCED_PARAMETER(Dispatch);

    CompletionStatus = NetBufferList->Status;
    Target->Nbl = NULL;
    FwpsFreeNetBufferList0(NetBufferList);
    if (Target->Mdl != NULL)
    {
        IoFreeMdl(Target->Mdl);
        Target->Mdl = NULL;
    }
    if (Target->Buffer != NULL)
    {
        ExFreePoolWithTag(Target->Buffer, SEND_TAG);
        Target->Buffer = NULL;
    }
    KeSetEvent(&InjectDone, IO_NO_INCREMENT, FALSE);
}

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
    HANDLE OwnContext = NULL;
    HANDLE OtherContext = NULL;

    UNREFERENCED_PARAMETER(Metadata);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    if (InterlockedCompareExchange(&Armed, 1, 1) != 1 || LayerData == NULL)
    {
        return;
    }
    if (Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32 !=
        WFPSEND_SOURCE)
    {
        return;
    }

    StateOwn = FwpsQueryPacketInjectionState0(InjectHandle, LayerData, &OwnContext);
    StateOther = FwpsQueryPacketInjectionState0(InjectOther, LayerData, &OtherContext);
    SeenLocal = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32;
    SeenRemote =
        Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32;
    SeenInterface =
        Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_INTERFACE_INDEX].value.uint32;
    SeenFlags = Values->incomingValue[FWPS_FIELD_OUTBOUND_IPPACKET_V4_FLAGS].value.uint32;
    Seen = TRUE;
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
VOID
TestSetup(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    FWPS_CALLOUT3 Callout;
    FWPM_CALLOUT0 Management;
    FWPM_FILTER0 FilterAdd;
    FWPM_SUBLAYER0 SubLayer;
    FWPM_SESSION0 Session;
    NET_BUFFER_LIST_POOL_PARAMETERS Pool;
    NTSTATUS Status;

    KeInitializeEvent(&InjectDone, NotificationEvent, FALSE);

    RtlZeroMemory(&Pool, sizeof(Pool));
    Pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.fAllocateNetBuffer = TRUE;
    Pool.PoolTag = SEND_TAG;
    PoolHandle = NdisAllocateNetBufferListPool(NULL, &Pool);
    ok(PoolHandle != NULL, "no net buffer list pool\n");

    Status = FwpsInjectionHandleCreate0(AF_INET, FWPS_INJECTION_TYPE_NETWORK, &InjectHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpsInjectionHandleCreate0(AF_INET, FWPS_INJECTION_TYPE_NETWORK, &InjectOther);
    ok_eq_hex(Status, STATUS_SUCCESS);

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
    SubLayer.displayData.name = L"LiberNT WFP send injection test sublayer";
    SubLayer.displayData.description = L"LiberNT WFP send injection test sublayer";
    SubLayer.weight = 0x100;
    ok_eq_hex(FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL), STATUS_SUCCESS);

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = TEST_PACKET_CALLOUT;
    Callout.classifyFn = PacketClassify;
    Callout.notifyFn = TestNotify;
    ok_eq_hex(FwpsCalloutRegister3(DeviceObject, &Callout, &CalloutId), STATUS_SUCCESS);

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = TEST_PACKET_CALLOUT;
    Management.displayData.name = L"LiberNT WFP send injection test callout";
    Management.displayData.description = L"LiberNT WFP send injection test callout";
    Management.applicableLayer = FWPM_LAYER_OUTBOUND_IPPACKET_V4;
    ok_eq_hex(FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL), STATUS_SUCCESS);

    RtlZeroMemory(&FilterAdd, sizeof(FilterAdd));
    FilterAdd.layerKey = FWPM_LAYER_OUTBOUND_IPPACKET_V4;
    FilterAdd.displayData.name = L"LiberNT WFP send injection test filter";
    FilterAdd.displayData.description = L"LiberNT WFP send injection test filter";
    FilterAdd.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    FilterAdd.action.calloutKey = TEST_PACKET_CALLOUT;
    FilterAdd.subLayerKey = TEST_SUBLAYER;
    FilterAdd.weight.type = FWP_EMPTY;
    ok_eq_hex(FwpmFilterAdd0(EngineHandle, &FilterAdd, NULL, NULL), STATUS_SUCCESS);

    ok_eq_hex(FwpmTransactionCommit0(EngineHandle), STATUS_SUCCESS);
}

static
VOID
TestInject(VOID)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Status = BuildPacket(&Packet);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return;
    }

    KeClearEvent(&InjectDone);
    InterlockedExchange(&Armed, 1);
    CallStatus = FwpsInjectNetworkSendAsync0(InjectHandle, NULL, 0, UNSPECIFIED_COMPARTMENT_ID,
                                             Packet.Nbl, InjectComplete, &Packet);
    if (NT_SUCCESS(CallStatus))
    {
        Timeout.QuadPart = -50000000;    /* five seconds is far longer than a send needs */
        (VOID)KeWaitForSingleObject(&InjectDone, Executive, KernelMode, FALSE, &Timeout);
    }
    else
    {
        FreePacket(&Packet);
    }
    InterlockedExchange(&Armed, 0);
}

static
VOID
TestCheck(VOID)
{
    /* Measured on Windows 11 26100 with a probe driver, runs 2 and 3: the call is accepted and the
       completion reports success, even though the source address in the packet belongs to nobody
       here - a network layer send injection is not checked against the machine's own addresses. */
    ok_eq_hex(CallStatus, STATUS_SUCCESS);
    ok_eq_hex(CompletionStatus, STATUS_SUCCESS);

    /* Measured in the same runs: the injected packet is classified again on its way out, with the
       addresses of the packet itself and no flags. */
    ok(Seen, "the injected packet was not classified on its way out\n");
    if (!Seen)
    {
        return;
    }

    ok_eq_hex(SeenLocal, WFPSEND_SOURCE);
    ok_eq_hex(SeenRemote, WFPSEND_DESTINATION);
    ok_eq_hex(SeenFlags, 0);

    /* Measured in the same runs, and worth stating as numbers because the two names involved sit in
       an order this tree has not read from the kit: asked with the handle that injected, the state
       is 3, and asked with another handle of the same type it is 2. In this tree's declaration
       those are PREVIOUSLY_INJECTED_BY_SELF and INJECTED_BY_OTHER. So an injector is told its
       injection is behind it by the time the packet is classified, not that it is its own. */
    ok_eq_int((int)StateOwn, 3);
    ok_eq_int((int)StateOther, 2);

    trace("the injected packet left on interface %lu\n", SeenInterface);
}

static
VOID
TestTeardown(VOID)
{
    FreePacket(&Packet);
    if (EngineHandle != NULL)
    {
        FwpmEngineClose0(EngineHandle);
        EngineHandle = NULL;
    }
    if (CalloutId != 0)
    {
        ok_eq_hex(FwpsCalloutUnregisterById0(CalloutId), STATUS_SUCCESS);
        CalloutId = 0;
    }
    if (InjectHandle != NULL)
    {
        FwpsInjectionHandleDestroy0(InjectHandle);
        InjectHandle = NULL;
    }
    if (InjectOther != NULL)
    {
        FwpsInjectionHandleDestroy0(InjectOther);
        InjectOther = NULL;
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
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);
    UNREFERENCED_PARAMETER(OutLength);

    switch (ControlCode)
    {
        case IOCTL_WFPSEND_SETUP:
            TestSetup(DeviceObject);
            break;

        case IOCTL_WFPSEND_INJECT:
            TestInject();
            break;

        case IOCTL_WFPSEND_CHECK:
            TestCheck();
            break;

        case IOCTL_WFPSEND_TEARDOWN:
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

    *DeviceName = L"WfpSend";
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
