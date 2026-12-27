/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows Filtering Platform pended classification test (callout driver)
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_pend.h"

DEFINE_GUID(PEND_SUBLAYER, 0x4f2a8d61, 0x93c1, 0x4b7e, 0xa5, 0x20, 0x6e, 0x3d, 0x18, 0xb4, 0x7c, 0x01);
DEFINE_GUID(PEND_CONNECT_CALLOUT, 0x4f2a8d61, 0x93c1, 0x4b7e, 0xa5, 0x20, 0x6e, 0x3d, 0x18, 0xb4, 0x7c, 0x02);
DEFINE_GUID(PEND_ACCEPT_CALLOUT, 0x4f2a8d61, 0x93c1, 0x4b7e, 0xa5, 0x20, 0x6e, 0x3d, 0x18, 0xb4, 0x7c, 0x03);

static KMT_MESSAGE_HANDLER TestMessageHandler;

static HANDLE EngineHandle;
static UINT32 ConnectCalloutId, AcceptCalloutId;
static volatile LONG Mode;

/* What the callouts saw for the connection of the current mode */
static volatile LONG Classifies, Reauthorizations, MissingCompletionHandle;
static NTSTATUS AcquireStatus, PendStatus, BogusOperationStatus, BogusClassifyStatus;
static UINT64 PendedClassify;
static HANDLE PendedOperation;
static UINT64 LastHandle;

/* The worker completes a pended context after a delay, as a real callout would after asking
   its user-mode service */
static PETHREAD Worker;
static KEVENT WorkerWake;
static volatile LONG WorkerStop;
static volatile LONG WorkPending;

static
VOID
NTAPI
WorkerRoutine(
    _In_ PVOID Context)
{
    LARGE_INTEGER Delay;
    FWPS_CLASSIFY_OUT0 Out;

    UNREFERENCED_PARAMETER(Context);

    for (;;)
    {
        KeWaitForSingleObject(&WorkerWake, Executive, KernelMode, FALSE, NULL);
        if (WorkerStop)
        {
            break;
        }
        if (!InterlockedExchange(&WorkPending, 0))
        {
            continue;
        }

        Delay.QuadPart = -300 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);

        switch (Mode)
        {
            case WFPPEND_MODE_CLASSIFY_PERMIT:
            case WFPPEND_MODE_CLASSIFY_BLOCK:
                RtlZeroMemory(&Out, sizeof(Out));
                Out.actionType = (Mode == WFPPEND_MODE_CLASSIFY_PERMIT) ? FWP_ACTION_PERMIT : FWP_ACTION_BLOCK;
                Out.rights = (Mode == WFPPEND_MODE_CLASSIFY_PERMIT) ? FWPS_RIGHT_ACTION_WRITE : 0;
                FwpsCompleteClassify0(PendedClassify, 0, &Out);
                FwpsReleaseClassifyHandle0(PendedClassify);
                break;

            case WFPPEND_MODE_OPERATION_REAUTH:
            case WFPPEND_MODE_INBOUND_OPERATION:
                FwpsCompleteOperation0(PendedOperation, NULL);
                break;
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
UINT32
Flags(
    _In_ const FWPS_INCOMING_VALUES0 *In,
    _In_ ULONG Field)
{
    if (Field >= In->valueCount || In->incomingValue[Field].value.type != FWP_UINT32)
    {
        return 0;
    }
    return In->incomingValue[Field].value.uint32;
}

static
VOID
PendClassify(
    _In_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _Inout_ FWPS_CLASSIFY_OUT0 *Out,
    _In_ BOOLEAN Complete)
{
    UINT64 Handle = 0;

    AcquireStatus = FwpsAcquireClassifyHandle0((void *)ClassifyContext, 0, &Handle);
    if (!NT_SUCCESS(AcquireStatus))
    {
        Out->actionType = FWP_ACTION_BLOCK;
        return;
    }
    PendStatus = FwpsPendClassify0(Handle, Filter->filterId, 0, Out);
    if (!NT_SUCCESS(PendStatus))
    {
        FwpsReleaseClassifyHandle0(Handle);
        Out->actionType = FWP_ACTION_BLOCK;
        return;
    }
    Out->actionType = FWP_ACTION_BLOCK;
    Out->flags |= FWPS_CLASSIFY_OUT_FLAG_ABSORB;
    PendedClassify = Handle;
    LastHandle = Handle;
    if (Complete)
    {
        InterlockedExchange(&WorkPending, 1);
        KeSetEvent(&WorkerWake, IO_NO_INCREMENT, FALSE);
    }
}

static
VOID
PendOperation(
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Meta,
    _Inout_ FWPS_CLASSIFY_OUT0 *Out)
{
    HANDLE Context = NULL;

    if (!(Meta->currentMetadataValues & FWPS_METADATA_FIELD_COMPLETION_HANDLE))
    {
        InterlockedIncrement(&MissingCompletionHandle);
        Out->actionType = FWP_ACTION_BLOCK;
        return;
    }
    PendStatus = FwpsPendOperation0(Meta->completionHandle, &Context);
    if (!NT_SUCCESS(PendStatus))
    {
        Out->actionType = FWP_ACTION_BLOCK;
        return;
    }
    Out->actionType = FWP_ACTION_BLOCK;
    Out->flags |= FWPS_CLASSIFY_OUT_FLAG_ABSORB;
    PendedOperation = Context;
    LastHandle = (UINT64)(ULONG_PTR)Context;
    InterlockedExchange(&WorkPending, 1);
    KeSetEvent(&WorkerWake, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
ConnectClassify(
    _In_ const FWPS_INCOMING_VALUES0 *In,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Meta,
    _Inout_opt_ void *LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *Out)
{
    FWPS_CLASSIFY_OUT0 Scratch;
    HANDLE Bogus;

    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(FlowContext);

    InterlockedIncrement(&Classifies);
    Out->actionType = FWP_ACTION_PERMIT;
    if (Flags(In, FWPS_FIELD_ALE_AUTH_CONNECT_V4_FLAGS) & FWP_CONDITION_FLAG_IS_REAUTHORIZE)
    {
        /* The reauthorization after FwpsCompleteOperation0: decide now */
        InterlockedIncrement(&Reauthorizations);
        return;
    }

    switch (Mode)
    {
        case WFPPEND_MODE_CLASSIFY_PERMIT:
        case WFPPEND_MODE_CLASSIFY_BLOCK:
            PendClassify(ClassifyContext, Filter, Out, TRUE);
            break;
        case WFPPEND_MODE_NEVER:
            PendClassify(ClassifyContext, Filter, Out, FALSE);
            break;
        case WFPPEND_MODE_OPERATION_REAUTH:
            PendOperation(Meta, Out);
            break;
        case WFPPEND_MODE_CANNOT_PEND:
            BogusOperationStatus = FwpsPendOperation0(NULL, &Bogus);
            RtlZeroMemory(&Scratch, sizeof(Scratch));
            BogusClassifyStatus = FwpsPendClassify0(0xDEAD0001ULL, Filter->filterId, 0, &Scratch);
            break;
    }
}

static
VOID
NTAPI
AcceptClassify(
    _In_ const FWPS_INCOMING_VALUES0 *In,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Meta,
    _Inout_opt_ void *LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *Out)
{
    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    Out->actionType = FWP_ACTION_PERMIT;
    if (Mode != WFPPEND_MODE_INBOUND_OPERATION)
    {
        return;
    }
    InterlockedIncrement(&Classifies);
    if (Flags(In, FWPS_FIELD_ALE_AUTH_RECV_ACCEPT_V4_FLAGS) & FWP_CONDITION_FLAG_IS_REAUTHORIZE)
    {
        InterlockedIncrement(&Reauthorizations);
        return;
    }
    PendOperation(Meta, Out);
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
    _In_ FWPS_CALLOUT_CLASSIFY_FN3 Classify,
    _Out_ PUINT32 CalloutId)
{
    FWPM_CALLOUT0 Management;
    FWPS_CALLOUT3 Callout;
    NTSTATUS Status;

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = *CalloutKey;
    Callout.classifyFn = Classify;
    Callout.notifyFn = CalloutNotify;
    Status = FwpsCalloutRegister3(DeviceObject, &Callout, CalloutId);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    RtlZeroMemory(&Management, sizeof(Management));
    Management.calloutKey = *CalloutKey;
    Management.displayData.name = L"LiberNT WFP pend test callout";
    Management.applicableLayer = *LayerKey;
    return FwpmCalloutAdd0(EngineHandle, &Management, NULL, NULL);
}

static
NTSTATUS
AddFilter(
    _In_ const GUID *LayerKey,
    _In_ const GUID *CalloutKey,
    _In_ const GUID *PortField)
{
    FWPM_FILTER_CONDITION0 Conditions[2];
    FWPM_FILTER0 Filter;

    RtlZeroMemory(&Filter, sizeof(Filter));
    RtlZeroMemory(Conditions, sizeof(Conditions));
    Filter.layerKey = *LayerKey;
    Filter.displayData.name = L"LiberNT WFP pend test filter";
    Filter.action.type = FWP_ACTION_CALLOUT_TERMINATING;
    Filter.action.calloutKey = *CalloutKey;
    Filter.subLayerKey = PEND_SUBLAYER;
    Filter.weight.type = FWP_EMPTY;
    /* Once the callout is gone (unload phase) the port is reachable again */
    Filter.flags = FWPM_FILTER_FLAG_PERMIT_IF_CALLOUT_UNREGISTERED;
    Conditions[0].fieldKey = FWPM_CONDITION_IP_PROTOCOL;
    Conditions[0].matchType = FWP_MATCH_EQUAL;
    Conditions[0].conditionValue.type = FWP_UINT8;
    Conditions[0].conditionValue.uint8 = IPPROTO_TCP;
    Conditions[1].fieldKey = *PortField;
    Conditions[1].matchType = FWP_MATCH_EQUAL;
    Conditions[1].conditionValue.type = FWP_UINT16;
    Conditions[1].conditionValue.uint16 = WFPPEND_SERVER_PORT;
    Filter.numFilterConditions = 2;
    Filter.filterCondition = Conditions;
    return FwpmFilterAdd0(EngineHandle, &Filter, NULL, NULL);
}

static
VOID
TestSetup(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    FWPM_SUBLAYER0 SubLayer;
    FWPM_SESSION0 Session;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Thread;
    NTSTATUS Status;

    KeInitializeEvent(&WorkerWake, SynchronizationEvent, FALSE);
    WorkerStop = 0;
    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, &Attributes, NULL, NULL, WorkerRoutine, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ObReferenceObjectByHandle(Thread, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&Worker, NULL);
        ZwClose(Thread);
    }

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
    SubLayer.subLayerKey = PEND_SUBLAYER;
    SubLayer.displayData.name = L"LiberNT WFP pend test sublayer";
    SubLayer.weight = 0x200;
    Status = FwpmSubLayerAdd0(EngineHandle, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddCallout(DeviceObject, &PEND_CONNECT_CALLOUT, &FWPM_LAYER_ALE_AUTH_CONNECT_V4, ConnectClassify, &ConnectCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddCallout(DeviceObject, &PEND_ACCEPT_CALLOUT, &FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4, AcceptClassify, &AcceptCalloutId);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddFilter(&FWPM_LAYER_ALE_AUTH_CONNECT_V4, &PEND_CONNECT_CALLOUT, &FWPM_CONDITION_IP_REMOTE_PORT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = AddFilter(&FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4, &PEND_ACCEPT_CALLOUT, &FWPM_CONDITION_IP_LOCAL_PORT);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpmTransactionCommit0(EngineHandle);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

static
VOID
SetMode(
    _In_ ULONG NewMode)
{
    Classifies = 0;
    Reauthorizations = 0;
    MissingCompletionHandle = 0;
    AcquireStatus = PendStatus = BogusOperationStatus = BogusClassifyStatus = STATUS_PENDING;
    PendedClassify = 0;
    PendedOperation = NULL;
    InterlockedExchange(&Mode, NewMode);
}

static
VOID
Check(
    _In_ ULONG Ran,
    _Out_opt_ PUINT64 Handle)
{
    switch (Ran)
    {
        case WFPPEND_MODE_CLASSIFY_PERMIT:
        case WFPPEND_MODE_CLASSIFY_BLOCK:
        case WFPPEND_MODE_NEVER:
            ok_eq_hex(AcquireStatus, STATUS_SUCCESS);
            ok_eq_hex(PendStatus, STATUS_SUCCESS);
            /* A completed classify is applied as is: no reauthorization */
            ok_eq_long(Reauthorizations, 0L);
            ok(Classifies >= 1, "Classifies %ld\n", Classifies);
            break;
        case WFPPEND_MODE_OPERATION_REAUTH:
        case WFPPEND_MODE_INBOUND_OPERATION:
            ok_eq_long(MissingCompletionHandle, 0L);
            ok_eq_hex(PendStatus, STATUS_SUCCESS);
            /* FwpsCompleteOperation0 makes the engine reauthorize, with the flag set */
            ok_eq_long(Reauthorizations, 1L);
            break;
        case WFPPEND_MODE_CANNOT_PEND:
            ok_eq_hex(BogusOperationStatus, STATUS_INVALID_PARAMETER);
            ok_eq_hex(BogusClassifyStatus, STATUS_INVALID_HANDLE);
            break;
    }
    if (Handle != NULL)
    {
        *Handle = LastHandle;
    }
}

static
VOID
LateCompletion(
    _In_ UINT64 Stale)
{
    FWPS_CLASSIFY_OUT0 Out;

    /* A context of a callout that was unloaded: completing and releasing it must change nothing */
    RtlZeroMemory(&Out, sizeof(Out));
    Out.actionType = FWP_ACTION_PERMIT;
    Out.rights = FWPS_RIGHT_ACTION_WRITE;
    FwpsCompleteClassify0(Stale, 0, &Out);
    FwpsReleaseClassifyHandle0(Stale);
    FwpsCompleteOperation0((HANDLE)(ULONG_PTR)Stale, NULL);
    ok(TRUE, "late completion of %I64x returned\n", Stale);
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
        /* Cancels whatever is still pended: the waiting connect fails closed */
        if (ConnectCalloutId != 0)
        {
            Status = FwpsCalloutUnregisterById0(ConnectCalloutId);
            ok_eq_hex(Status, STATUS_SUCCESS);
        }
        Status = FwpsCalloutUnregisterById0(AcceptCalloutId);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
    if (Worker != NULL)
    {
        WorkerStop = 1;
        KeSetEvent(&WorkerWake, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Worker, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Worker);
        Worker = NULL;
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

    *DeviceName = L"WfpPend";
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
    ULONG Value = 0;

    if (Buffer != NULL && InLength >= sizeof(ULONG))
    {
        Value = *(PULONG)Buffer;
    }

    switch (ControlCode)
    {
        case IOCTL_WFPPEND_SETUP:
            TestSetup(DeviceObject);
            break;
        case IOCTL_WFPPEND_MODE:
            SetMode(Value);
            break;
        case IOCTL_WFPPEND_CHECK:
            if (Buffer != NULL && *OutLength >= sizeof(UINT64))
            {
                Check(Value, (PUINT64)Buffer);
                *OutLength = sizeof(UINT64);
            }
            else
            {
                Check(Value, NULL);
                *OutLength = 0;
            }
            break;
        case IOCTL_WFPPEND_UNREGISTER:
            /* The connect callout goes away with a context still pended: it fails closed */
            ok_eq_hex(FwpsCalloutUnregisterById0(ConnectCalloutId), STATUS_SUCCESS);
            ConnectCalloutId = 0;
            break;
        case IOCTL_WFPPEND_LATE:
            if (Buffer == NULL || InLength < sizeof(UINT64))
            {
                return STATUS_INVALID_PARAMETER;
            }
            LateCompletion(*(PUINT64)Buffer);
            break;
        case IOCTL_WFPPEND_TEARDOWN:
            TestTeardown();
            break;
        default:
            return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}
