/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows Filtering Platform classification value probe (callout driver).
 *              Records every incoming value of the ALE classifications of one process, so
 *              the same test run on two systems can be compared field by field.
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_values.h"

DEFINE_GUID(VALUES_SUBLAYER, 0x8d2c5e13, 0x47b9, 0x4f61, 0x9a, 0x3e, 0x51, 0xc7, 0x08, 0xe4, 0x2b, 0x01);
DEFINE_GUID(VALUES_CALLOUT_RA, 0x8d2c5e13, 0x47b9, 0x4f61, 0x9a, 0x3e, 0x51, 0xc7, 0x08, 0xe4, 0x2b, 0x02);
DEFINE_GUID(VALUES_CALLOUT_LISTEN, 0x8d2c5e13, 0x47b9, 0x4f61, 0x9a, 0x3e, 0x51, 0xc7, 0x08, 0xe4, 0x2b, 0x03);
DEFINE_GUID(VALUES_CALLOUT_CONNECT, 0x8d2c5e13, 0x47b9, 0x4f61, 0x9a, 0x3e, 0x51, 0xc7, 0x08, 0xe4, 0x2b, 0x04);
DEFINE_GUID(VALUES_CALLOUT_ACCEPT, 0x8d2c5e13, 0x47b9, 0x4f61, 0x9a, 0x3e, 0x51, 0xc7, 0x08, 0xe4, 0x2b, 0x05);

static KMT_MESSAGE_HANDLER TestMessageHandler;

static HANDLE EngineHandle;
static UINT32 CalloutIds[4];
static KSPIN_LOCK LogLock;
static volatile ULONG64 ArmedProcessId;
static WFPVALUES_LOG Log;

static
ULONG64
ValueOf(
    _In_ const FWP_VALUE0 *Value)
{
    switch (Value->type)
    {
        case FWP_UINT8: return Value->uint8;
        case FWP_UINT16: return Value->uint16;
        case FWP_UINT32: return Value->uint32;
        case FWP_INT8: return (ULONG64)(LONG64)Value->int8;
        case FWP_INT16: return (ULONG64)(LONG64)Value->int16;
        case FWP_INT32: return (ULONG64)(LONG64)Value->int32;
        case FWP_UINT64: return Value->uint64 != NULL ? *Value->uint64 : 0;
        case FWP_INT64: return Value->int64 != NULL ? (ULONG64)*Value->int64 : 0;
        case FWP_BYTE_ARRAY16_TYPE: return 16;
        case FWP_BYTE_ARRAY6_TYPE: return 6;
        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            return Value->byteBlob != NULL ? Value->byteBlob->size : 0;
        case FWP_SID: return Value->sid != NULL ? 8 + 4 * (ULONG64)Value->sid->SubAuthorityCount : 0;
        default: return 0;
    }
}

static
VOID
NTAPI
RecordClassify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Meta,
    _Inout_opt_ void *LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *Out)
{
    WFPVALUES_ENTRY *Entry;
    KIRQL OldIrql, Irql = KeGetCurrentIrql();
    ULONG Index, Count;

    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);
    UNREFERENCED_PARAMETER(Out);

    if (ArmedProcessId == 0 || !FWPS_IS_METADATA_FIELD_PRESENT(Meta, FWPS_METADATA_FIELD_PROCESS_ID) ||
        Meta->processId != ArmedProcessId)
    {
        return;
    }

    KeAcquireSpinLock(&LogLock, &OldIrql);
    if (Log.Count < WFPVALUES_MAX_ENTRIES)
    {
        Entry = &Log.Entries[Log.Count];
        Count = min(Values->valueCount, WFPVALUES_MAX_VALUES);
        Entry->LayerId = Values->layerId;
        Entry->ValueCount = Values->valueCount;
        Entry->Irql = Irql;
        for (Index = 0; Index < Count; Index++)
        {
            Entry->Values[Index].Type = Values->incomingValue[Index].value.type;
            Entry->Values[Index].Value = ValueOf(&Values->incomingValue[Index].value);
        }
    }
    Log.Count++;
    KeReleaseSpinLock(&LogLock, OldIrql);
}

/* The engine resolves a filter condition's field key to an index with the layer's own field
   table, and a callout reads inFixedValues->incomingValue[] at the index the header gave the same
   field. The two have to agree. A field missing from a layer's table is refused outright here, as
   FwpmFilterAdd0 has no index to resolve the key to; a field missing from the middle is worse and
   is not visible from this side, because every later field still resolves, just to the index of
   its neighbour.

   The conditions below are the ones a layer is least likely to be asked for and so the ones most
   easily left out. They are checked at the layers that offer them on Windows 11 26100. The filter
   is added inside a transaction that is then abandoned, so a condition that does resolve leaves
   nothing behind in the engine. */
static const struct
{
    const GUID *Layer;
    const GUID *Condition;
} FieldKeys[] =
{
    { &FWPM_LAYER_ALE_RESOURCE_ASSIGNMENT_V4, &FWPM_CONDITION_ALE_SIO_FIREWALL_SYSTEM_PORT },
    { &FWPM_LAYER_ALE_AUTH_LISTEN_V4, &FWPM_CONDITION_ALE_SIO_FIREWALL_SYSTEM_PORT },
    { &FWPM_LAYER_INBOUND_TRANSPORT_V4, &FWPM_CONDITION_CURRENT_PROFILE_ID },
    { &FWPM_LAYER_OUTBOUND_TRANSPORT_V4, &FWPM_CONDITION_CURRENT_PROFILE_ID },
};

static
VOID
CheckFieldKeys(VOID)
{
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(FieldKeys); Index++)
    {
        FWPM_FILTER_CONDITION0 Condition;
        FWPM_FILTER0 Filter;
        NTSTATUS Status;

        Status = FwpmTransactionBegin0(EngineHandle, 0);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
        {
            continue;
        }

        RtlZeroMemory(&Condition, sizeof(Condition));
        Condition.fieldKey = *FieldKeys[Index].Condition;
        Condition.matchType = FWP_MATCH_EQUAL;
        Condition.conditionValue.type = FWP_UINT32;
        Condition.conditionValue.uint32 = 1;

        RtlZeroMemory(&Filter, sizeof(Filter));
        Filter.layerKey = *FieldKeys[Index].Layer;
        Filter.displayData.name = L"LiberNT WFP field key probe filter";
        Filter.action.type = FWP_ACTION_BLOCK;
        Filter.subLayerKey = VALUES_SUBLAYER;
        Filter.weight.type = FWP_EMPTY;
        Filter.numFilterConditions = 1;
        Filter.filterCondition = &Condition;

        Status = FwpmFilterAdd0(EngineHandle, &Filter, NULL, NULL);
        ok(Status == STATUS_SUCCESS,
           "condition %u is not a field of its layer: %lx, so a filter cannot ask for it\n",
           Index, Status);

        FwpmTransactionAbort0(EngineHandle);
    }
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

/* An inspection callout on every classification of the layer */
static
NTSTATUS
AddProbe(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ const GUID *CalloutKey,
    _In_ const GUID *LayerKey,
    _Out_ PUINT32 CalloutId)
{
    FWPM_CALLOUT0 Management;
    FWPS_CALLOUT3 Callout;
    FWPM_FILTER0 Filter;
    NTSTATUS Status;

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = *CalloutKey;
    Callout.classifyFn = RecordClassify;
    Callout.notifyFn = CalloutNotify;
    Status = FwpsCalloutRegister3(DeviceObject, &Callout, CalloutId);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = *CalloutKey;
    Management.displayData.name = L"LiberNT WFP value probe callout";
    Management.applicableLayer = *LayerKey;
    Status = FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&Filter, sizeof(Filter));
    Filter.layerKey = *LayerKey;
    Filter.displayData.name = L"LiberNT WFP value probe filter";
    Filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    Filter.action.calloutKey = *CalloutKey;
    Filter.subLayerKey = VALUES_SUBLAYER;
    Filter.weight.type = FWP_EMPTY;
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

    KeInitializeSpinLock(&LogLock);
    RtlZeroMemory(&Log, sizeof(Log));
    ArmedProcessId = 0;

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
    SubLayer.subLayerKey = VALUES_SUBLAYER;
    SubLayer.displayData.name = L"LiberNT WFP value probe sublayer";
    SubLayer.weight = 0x200;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_hex(AddProbe(DeviceObject, &VALUES_CALLOUT_RA, &FWPM_LAYER_ALE_RESOURCE_ASSIGNMENT_V4, &CalloutIds[0]), STATUS_SUCCESS);
    ok_eq_hex(AddProbe(DeviceObject, &VALUES_CALLOUT_LISTEN, &FWPM_LAYER_ALE_AUTH_LISTEN_V4, &CalloutIds[1]), STATUS_SUCCESS);
    ok_eq_hex(AddProbe(DeviceObject, &VALUES_CALLOUT_CONNECT, &FWPM_LAYER_ALE_AUTH_CONNECT_V4, &CalloutIds[2]), STATUS_SUCCESS);
    ok_eq_hex(AddProbe(DeviceObject, &VALUES_CALLOUT_ACCEPT, &FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4, &CalloutIds[3]), STATUS_SUCCESS);
    Status = FwpmTransactionCommit0(EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

static
VOID
TestTeardown(VOID)
{
    ULONG Index;

    ArmedProcessId = 0;
    if (EngineHandle != NULL)
    {
        /* Last, so that adding and abandoning a filter cannot disturb what the scenarios above
           recorded. */
        CheckFieldKeys();

        FwpmEngineClose0(EngineHandle);
        EngineHandle = NULL;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(CalloutIds); Index++)
    {
        if (CalloutIds[Index] != 0)
        {
            FwpsCalloutUnregisterById0(CalloutIds[Index]);
            CalloutIds[Index] = 0;
        }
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

    *DeviceName = L"WfpValues";
    KmtRegisterMessageHandler(0, NULL, TestMessageHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);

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
    KIRQL OldIrql;

    switch (ControlCode)
    {
        case IOCTL_WFPVALUES_SETUP:
            TestSetup(DeviceObject);
            break;
        case IOCTL_WFPVALUES_ARM:
            if (Buffer == NULL || InLength < sizeof(ULONG))
            {
                return STATUS_INVALID_PARAMETER;
            }
            KeAcquireSpinLock(&LogLock, &OldIrql);
            /* Arming starts a new log; disarming keeps it for the query */
            if (*(PULONG)Buffer != 0)
            {
                Log.Count = 0;
            }
            ArmedProcessId = *(PULONG)Buffer;
            KeReleaseSpinLock(&LogLock, OldIrql);
            break;
        case IOCTL_WFPVALUES_QUERY:
            if (Buffer == NULL || *OutLength < sizeof(Log))
            {
                return STATUS_BUFFER_TOO_SMALL;
            }
            KeAcquireSpinLock(&LogLock, &OldIrql);
            RtlCopyMemory(Buffer, &Log, sizeof(Log));
            KeReleaseSpinLock(&LogLock, OldIrql);
            *OutLength = sizeof(Log);
            break;
        case IOCTL_WFPVALUES_TEARDOWN:
            TestTeardown();
            break;
        default:
            return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}
