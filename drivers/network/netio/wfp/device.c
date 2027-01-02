/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform management device for user-mode clients
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "wfp.h"

#include <wdmsec.h>
#include <drivers/wfp/wfpioctl.h>
#include <drivers/wfp/wfpcontext.h>
#include <drivers/wfp/wfpmgmt.h>

typedef struct _WFP_FILE
{
    FAST_MUTEX Lock;
    HANDLE Session;
    LIST_ENTRY SaContexts;
    LIST_ENTRY SaCursors;
    BOOLEAN Dynamic;
    BOOLEAN Transaction;
    PACCESS_TOKEN Token;   /* effective token of the opener, referenced */
} WFP_FILE, *PWFP_FILE;

#ifndef WFP_PEND_NO_RUST
#define NDEBUG
#include <reactos/debug.h>

/* wfp/pend-rs (ioctl.rs) checks a whole filter add request; it reads the layout at these offsets */
INT32 __cdecl wfp_ioctl_validate_filter(const UCHAR *Buffer, ULONG Length);
C_ASSERT(sizeof(WFP_IOCTL_VALUE) == 24);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_VALUE, Type) == 0);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_VALUE, Size) == 4);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_VALUE, Offset) == 8);
C_ASSERT(sizeof(WFP_IOCTL_CONDITION) == 72);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_CONDITION, Value) == 24);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_CONDITION, High) == 48);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_FILTER, ConditionCount) == 92);
C_ASSERT(FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions) == 120);
#endif

#include <drivers/wfp/wfpfilter.h>

static NTSTATUS
WfpCaptureFilter(
    _In_ PWFP_IOCTL_FILTER Encoded,
    _In_ ULONG Length,
    _Out_ FWPM_FILTER0 *Filter)
{
    FWPM_FILTER_CONDITION0 *Conditions = NULL;
    PWFP_SCRATCH Scratch = NULL;
    NTSTATUS Status = STATUS_SUCCESS;

#ifndef WFP_PEND_NO_RUST
    /* The Rust check decides; the C checks below stay as its oracle (and for builds without it) */
    Status = wfp_ioctl_validate_filter((const UCHAR *)Encoded, Length);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
#endif
    if (Length < FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions) ||
        Encoded->ConditionCount > (Length - FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions)) / sizeof(WFP_IOCTL_CONDITION))
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (Encoded->ConditionCount != 0)
    {
        Conditions = ExAllocatePoolWithTag(PagedPool,
                                           Encoded->ConditionCount * (sizeof(*Conditions) + sizeof(*Scratch)),
                                           WFP_TAG);
        if (Conditions == NULL)
        {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Scratch = (PWFP_SCRATCH)(Conditions + Encoded->ConditionCount);
    }

    Status = WfpDecodeFilter(Encoded, Length, Conditions, Scratch, Filter);
    if (NT_SUCCESS(Status))
        return Status;
#ifndef WFP_PEND_NO_RUST
    else
    {
        /* Accepted by the Rust check, refused by the C decoder: the two disagree */
        DPRINT1("WFP: filter accepted by the Rust check, refused by the C decoder: 0x%lx\n", Status);
    }
#endif

    if (Conditions != NULL)
    {
        ExFreePoolWithTag(Conditions, WFP_TAG);
    }
    return Status;
}

static NTSTATUS
WfpPackFilter(FWPM_FILTER0 *Filter, PVOID Buffer, ULONG Length, PULONG_PTR Information);

static NTSTATUS
WfpAddFilterWithData(
    _In_ HANDLE Session,
    _In_ PWFP_IOCTL_FILTER Encoded,
    _In_ ULONG Length,
    _In_opt_ FWPM_DISPLAY_DATA0 *Display,
    _In_opt_ FWP_BYTE_BLOB *Data,
    _Out_ PUINT64 Id)
{
    FWPM_FILTER0 Filter;
    NTSTATUS Status = WfpCaptureFilter(Encoded, Length, &Filter);
    ULONG_PTR Bytes;
    PVOID Packed;

    if (!NT_SUCCESS(Status))
        return Status;
    if (Display)
        Filter.displayData = *Display;
    if (Data)
        Filter.providerData = *Data;

    /* Every filter must be readable back: a query or an enum page slot holds
     * at most WFP_QUERY_MAX_BYTES, and a filter that does not fit would fail
     * every read of it and every enum page it lands on. */
    Packed = ExAllocatePoolWithTag(PagedPool, WFP_QUERY_MAX_BYTES, WFP_TAG);
    if (Packed == NULL)
        Status = STATUS_INSUFFICIENT_RESOURCES;
    else
    {
        Status = WfpPackFilter(&Filter, Packed, WFP_QUERY_MAX_BYTES, &Bytes);
        ExFreePoolWithTag(Packed, WFP_TAG);
        if (!NT_SUCCESS(Status))
            Status = STATUS_INVALID_PARAMETER;
    }
    if (NT_SUCCESS(Status))
        Status = FwpmFilterAdd0(Session, &Filter, NULL, Id);
    if (Filter.filterCondition)
        ExFreePoolWithTag(Filter.filterCondition, WFP_TAG);
    return Status;
}

NTSTATUS
WfpAddFilter(HANDLE Session, PWFP_IOCTL_FILTER Encoded, ULONG Length, PUINT64 Id)
{
    return WfpAddFilterWithData(Session, Encoded, Length, NULL, NULL, Id);
}

static NTSTATUS
WfpOpenFilterCursor(HANDLE Session, WFP_IOCTL_FILTER_OPEN *Open, ULONG Length,
                    ULONG OutputLength, PULONG_PTR Information)
{
    FWPM_FILTER_ENUM_TEMPLATE0 Template = {0};
    FWPM_FILTER0 Match;
    ULONG Offset = FIELD_OFFSET(WFP_IOCTL_FILTER_OPEN, Match);
    HANDLE Id;
    NTSTATUS Status;

    if (OutputLength < sizeof(UINT64))
        return STATUS_BUFFER_TOO_SMALL;
    if (Length < Offset + FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions) ||
        Length > WFP_QUERY_MAX_BYTES || Open->HasCallout > 1 || Open->Cursor.HasProvider > 1)
        return STATUS_INVALID_PARAMETER;
    Status = WfpCaptureFilter(&Open->Match, Length - Offset, &Match);
    if (!NT_SUCCESS(Status))
        return Status;
    Template.enumType = Open->EnumType;
    Template.flags = Open->Flags;
    Template.providerKey = Open->Cursor.HasProvider ? &Open->Cursor.Provider : NULL;
    Template.layerKey = Match.layerKey;
    Template.actionMask = Open->ActionMask;
    Template.calloutKey = Open->HasCallout ? &Match.action.calloutKey : NULL;
    Template.numFilterConditions = Match.numFilterConditions;
    Template.filterCondition = Match.filterCondition;
    Status = FwpmFilterCreateEnumHandle0(Session, &Template, &Id);
    if (Match.filterCondition)
        ExFreePoolWithTag(Match.filterCondition, WFP_TAG);
    if (NT_SUCCESS(Status))
    {
        *(UINT64 *)Open = (ULONG_PTR)Id;
        *Information = sizeof(UINT64);
    }
    return Status;
}

static
NTSTATUS
WfpPackObject(
    _In_opt_ FWPM_PROVIDER0 *Provider,
    _In_opt_ FWPM_SUBLAYER0 *SubLayer,
    _In_opt_ FWPM_CALLOUT0 *Callout,
    _Out_ PWFP_IOCTL_QUERY_RESULT Result,
    _In_ ULONG OutputLength,
    _Out_ PULONG_PTR Information)
{
    FWPM_DISPLAY_DATA0 *Display;
    FWP_BYTE_BLOB *Data;
    ULONG Bytes, Used = Callout ? sizeof(WFP_IOCTL_CALLOUT_RESULT) : sizeof(*Result);

    if (OutputLength < Used)
        return STATUS_BUFFER_TOO_SMALL;

    RtlZeroMemory(Result, Used);
    if (Callout)
    {
        WFP_IOCTL_CALLOUT_RESULT *Wire = (WFP_IOCTL_CALLOUT_RESULT *)Result;
        Wire->Id = Callout->calloutId;
        Wire->Layer = Callout->applicableLayer;
        Result->Key = Callout->calloutKey;
        Result->Flags = Callout->flags;
        if (Callout->providerKey)
        {
            Result->HasProvider = TRUE;
            Result->ProviderKey = *Callout->providerKey;
        }
        Display = &Callout->displayData;
        Data = &Callout->providerData;
    }
    else if (Provider)
    {
        Result->Key = Provider->providerKey;
        Result->Flags = Provider->flags;
        Display = &Provider->displayData;
        Data = &Provider->providerData;
    }
    else
    {
        Result->Key = SubLayer->subLayerKey;
        Result->Flags = SubLayer->flags;
        Result->Weight = SubLayer->weight;
        if (SubLayer->providerKey)
        {
            Result->HasProvider = TRUE;
            Result->ProviderKey = *SubLayer->providerKey;
        }
        Display = &SubLayer->displayData;
        Data = &SubLayer->providerData;
    }

    OutputLength = min(OutputLength, WFP_QUERY_MAX_BYTES);
    if (!WfpPackFields((PUCHAR)Result + Used, OutputLength - Used, Result->StringBytes,
                       &Result->DataBytes, Display, Provider ? Provider->serviceName : NULL, Data, &Bytes))
        return STATUS_BUFFER_TOO_SMALL;
    *Information = Used + Bytes;
    return STATUS_SUCCESS;
}

static NTSTATUS
WfpPackFilter(FWPM_FILTER0 *Filter, PVOID Buffer, ULONG Length, PULONG_PTR Information)
{
    WFP_IOCTL_FILTER_RESULT *Wire = Buffer;
    FWPM_PROVIDER0 Metadata = {0};
    ULONG Offset = FIELD_OFFSET(WFP_IOCTL_FILTER_RESULT, Filter);
    ULONG_PTR Extra;
    NTSTATUS Status;

    Length = min(Length, WFP_QUERY_MAX_BYTES);
    if (Length < Offset + FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions))
        return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(Wire, Length);
    Wire->Id = Filter->filterId;
    if (!WfpEncodeFilter(Filter, &Wire->Filter, Length - Offset, &Wire->FilterBytes))
        return STATUS_NOT_SUPPORTED;
    Offset += Wire->FilterBytes;
    Metadata.displayData = Filter->displayData;
    Metadata.providerData = Filter->providerData;
    Status = WfpPackObject(&Metadata, NULL, NULL, (PWFP_IOCTL_QUERY_RESULT)((PUCHAR)Wire + Offset),
                           Length - Offset, &Extra);
    if (NT_SUCCESS(Status))
        *Information = Offset + Extra;
    return Status;
}

static NTSTATUS
WfpQueryFilter(HANDLE Session, ULONG Code, PVOID Buffer, ULONG InputLength,
               ULONG OutputLength, PULONG_PTR Information)
{
    FWPM_FILTER0 *Filter;
    NTSTATUS Status;

    if (Code == IOCTL_WFP_FILTER_GET_ID && InputLength == sizeof(UINT64))
        Status = FwpmFilterGetById0(Session, *(UINT64 *)Buffer, &Filter);
    else if (Code == IOCTL_WFP_FILTER_GET_KEY && InputLength == sizeof(GUID))
        Status = FwpmFilterGetByKey0(Session, Buffer, &Filter);
    else
        return STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(Status))
        return Status;
    Status = WfpPackFilter(Filter, Buffer, OutputLength, Information);
    FwpmFreeMemory0((void **)&Filter);
    return Status;
}

static NTSTATUS
WfpQueryObject(HANDLE Session, ULONG Code, PWFP_IOCTL_QUERY_RESULT Result,
               ULONG InputLength, ULONG OutputLength, PULONG_PTR Information)
{
    FWPM_PROVIDER0 *Provider = NULL;
    FWPM_SUBLAYER0 *SubLayer = NULL;
    NTSTATUS Status;

    if (InputLength != sizeof(GUID))
        return STATUS_INVALID_PARAMETER;
    if (Code == IOCTL_WFP_PROVIDER_GET_KEY)
        Status = FwpmProviderGetByKey0(Session, &Result->Key, &Provider);
    else
        Status = FwpmSubLayerGetByKey0(Session, &Result->Key, &SubLayer);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = WfpPackObject(Provider, SubLayer, NULL, Result, OutputLength, Information);
    if (Provider)
        FwpmFreeMemory0((void **)&Provider);
    if (SubLayer)
        FwpmFreeMemory0((void **)&SubLayer);
    return Status;
}

static NTSTATUS
WfpQueryCallout(HANDLE Session, ULONG Code, PVOID Buffer, ULONG InputLength,
                ULONG OutputLength, PULONG_PTR Information)
{
    FWPM_CALLOUT0 **Entries;
    HANDLE Cursor;
    UINT32 Count, Index;
    BOOLEAN ById = Code == IOCTL_WFP_CALLOUT_GET_ID;
    NTSTATUS Status;

    if (InputLength != (ById ? sizeof(UINT32) : sizeof(GUID)))
        return STATUS_INVALID_PARAMETER;
    Status = FwpmCalloutCreateEnumHandle0(Session, NULL, &Cursor);
    if (!NT_SUCCESS(Status))
        return Status;
    for (;;)
    {
        Status = FwpmCalloutEnum0(Session, Cursor, WFP_ENUM_PAGE_LIMIT, &Entries, &Count);
        if (!NT_SUCCESS(Status))
            break;
        if (!Count)
        {
            if (Entries)
                FwpmFreeMemory0((void **)&Entries);
            Status = STATUS_FWP_CALLOUT_NOT_FOUND;
            break;
        }
        for (Index = 0; Index < Count; Index++)
        {
            if (ById ? Entries[Index]->calloutId == *(UINT32 *)Buffer :
                       IsEqualGUID(&Entries[Index]->calloutKey, (GUID *)Buffer))
            {
                Status = WfpPackObject(NULL, NULL, Entries[Index], Buffer, OutputLength, Information);
                break;
            }
        }
        FwpmFreeMemory0((void **)&Entries);
        if (Index != Count)
            break;
    }
    FwpmCalloutDestroyEnumHandle0(Session, Cursor);
    return Status;
}

static NTSTATUS
WfpCursorControl(PWFP_FILE File, ULONG Code, PVOID Buffer, ULONG InputLength,
                 ULONG OutputLength, PULONG_PTR Information)
{
    HANDLE Session = File->Session;
    WFP_IOCTL_CURSOR Cursor;
    WFP_IOCTL_PAGE *Page = Buffer;
    FWPM_SUBLAYER_ENUM_TEMPLATE0 Template = {0};
    HANDLE Id = NULL;
    BOOLEAN Providers, Callouts, Filters;
    FWPM_CALLOUT_ENUM_TEMPLATE0 CalloutTemplate = {0};
    PVOID *Entries = NULL;
    ULONG Index;
    UINT32 Count = 0;
    ULONG_PTR Used = sizeof(*Page), Length;
    NTSTATUS Status;

    if (InputLength < sizeof(Cursor))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&Cursor, Buffer, sizeof(Cursor));
    Providers = Cursor.Kind == IOCTL_WFP_PROVIDER_GET_KEY;
    Callouts = Cursor.Kind == IOCTL_WFP_CALLOUT_GET_KEY;
    Filters = Cursor.Kind == IOCTL_WFP_FILTER_GET_KEY;
    if (Filters && Code == IOCTL_WFP_ENUM_OPEN && InputLength != sizeof(Cursor))
        return WfpOpenFilterCursor(Session, Buffer, InputLength, OutputLength, Information);
    if (Cursor.Kind == IOCTL_WFP_SA_QUERY)
    {
        BOOLEAN Extended = Code == IOCTL_WFP_ENUM_OPEN && InputLength == sizeof(WFP_IOCTL_SA_OPEN);
        if (!Extended && InputLength != sizeof(Cursor))
            return STATUS_INVALID_PARAMETER;
        return WfpSaEnumerate(Session, &File->SaContexts, &File->SaCursors, Code,
                              &Cursor, Extended ? Buffer : NULL, Buffer, OutputLength, Information);
    }
    if (InputLength != (Callouts && Code == IOCTL_WFP_ENUM_OPEN ?
                        sizeof(WFP_IOCTL_CALLOUT_OPEN) : sizeof(Cursor)))
        return STATUS_INVALID_PARAMETER;
    if (!Providers && !Callouts && !Filters && Cursor.Kind != IOCTL_WFP_SUBLAYER_GET_KEY)
        return STATUS_INVALID_PARAMETER;
    if (Code == IOCTL_WFP_ENUM_OPEN)
    {
        if (OutputLength < sizeof(UINT64))
            return STATUS_BUFFER_TOO_SMALL;
        if (Cursor.HasProvider > 1 || ((Providers || Filters) && Cursor.HasProvider))
            return STATUS_INVALID_PARAMETER;
        if (Cursor.HasProvider)
            Template.providerKey = &Cursor.Provider;
        if (Filters)
            Status = FwpmFilterCreateEnumHandle0(Session, NULL, &Id);
        else if (Callouts)
        {
            CalloutTemplate.layerKey = ((WFP_IOCTL_CALLOUT_OPEN *)Buffer)->Layer;
            CalloutTemplate.providerKey = Template.providerKey;
            Status = FwpmCalloutCreateEnumHandle0(Session, &CalloutTemplate, &Id);
        }
        else if (Providers)
            Status = FwpmProviderCreateEnumHandle0(Session, NULL, &Id);
        else
            Status = FwpmSubLayerCreateEnumHandle0(Session, &Template, &Id);
        if (NT_SUCCESS(Status))
        {
            *(PUINT64)Buffer = (ULONG_PTR)Id;
            *Information = sizeof(UINT64);
        }
        return Status;
    }
    Id = (HANDLE)(ULONG_PTR)Cursor.Id;
    if (!Id || (UINT64)(ULONG_PTR)Id != Cursor.Id)
        return STATUS_INVALID_HANDLE;
    if (Code == IOCTL_WFP_ENUM_CLOSE && Filters)
        return FwpmFilterDestroyEnumHandle0(Session, Id);
    if (Code == IOCTL_WFP_ENUM_CLOSE && Callouts)
        return FwpmCalloutDestroyEnumHandle0(Session, Id);
    if (Code == IOCTL_WFP_ENUM_CLOSE)
        return Providers ? FwpmProviderDestroyEnumHandle0(Session, Id) :
                           FwpmSubLayerDestroyEnumHandle0(Session, Id);
    if (Cursor.Requested > WFP_ENUM_PAGE_LIMIT)
        return STATUS_INVALID_PARAMETER;
    if (OutputLength < sizeof(*Page) + Cursor.Requested * WFP_QUERY_MAX_BYTES)
        return STATUS_BUFFER_TOO_SMALL;
    if (Filters)
        Status = FwpmFilterEnum0(Session, Id, Cursor.Requested, (FWPM_FILTER0 ***)&Entries, &Count);
    else if (Callouts)
        Status = FwpmCalloutEnum0(Session, Id, Cursor.Requested, (FWPM_CALLOUT0 ***)&Entries, &Count);
    else if (Providers)
        Status = FwpmProviderEnum0(Session, Id, Cursor.Requested, (FWPM_PROVIDER0 ***)&Entries, &Count);
    else
        Status = FwpmSubLayerEnum0(Session, Id, Cursor.Requested, (FWPM_SUBLAYER0 ***)&Entries, &Count);
    if (!NT_SUCCESS(Status))
        return Status;
    RtlZeroMemory(Page, sizeof(*Page));
    Page->Count = Count;
    for (Index = 0; Index < Count; Index++)
    {
        ULONG_PTR Aligned;
        if (Filters)
            Status = WfpPackFilter(Entries[Index], (PUCHAR)Buffer + Used, WFP_QUERY_MAX_BYTES, &Length);
        else
            Status = WfpPackObject(Providers ? Entries[Index] : NULL,
                                   Providers || Callouts ? NULL : Entries[Index],
                                   Callouts ? Entries[Index] : NULL,
                                   (PWFP_IOCTL_QUERY_RESULT)((PUCHAR)Buffer + Used),
                                   WFP_QUERY_MAX_BYTES, &Length);
        if (!NT_SUCCESS(Status))
            break;
        Page->Length[Index] = (ULONG)Length;
        Aligned = ALIGN_UP_BY(Length, sizeof(UINT64));
        RtlZeroMemory((PUCHAR)Buffer + Used + Length, Aligned - Length);
        Used += Aligned;
    }
    if (Entries)
        FwpmFreeMemory0((void **)&Entries);
    if (NT_SUCCESS(Status))
        *Information = Used;
    return Status;
}

static NTSTATUS
WfpContextControl(HANDLE Session, ULONG Code, PVOID Buffer, ULONG InputLength,
                  ULONG OutputLength, PULONG_PTR Information)
{
    FWPM_PROVIDER_CONTEXT0 Input, *Result = NULL;
    FWPM_PROVIDER_CONTEXT3 Context = {0};
    FWP_BYTE_BLOB Data;
    NTSTATUS Status;
    UINT64 Id;

    if (Code == IOCTL_WFP_CONTEXT_ADD)
    {
        if (OutputLength < sizeof(Id))
            return STATUS_BUFFER_TOO_SMALL;
        if (!WfpUnpackContext(Buffer, InputLength, &Input, &Data))
            return STATUS_INVALID_PARAMETER;
        if (Input.flags)
            return STATUS_NOT_SUPPORTED;
        Context.providerContextKey = Input.providerContextKey;
        Context.displayData = Input.displayData;
        Context.providerKey = Input.providerKey;
        Context.providerData = Input.providerData;
        Context.type = FWPM_GENERAL_CONTEXT;
        Context.dataBuffer = &Data;
        Status = FwpmProviderContextAdd3(Session, &Context, NULL, &Id);
        if (NT_SUCCESS(Status))
        {
            *(PUINT64)Buffer = Id;
            *Information = sizeof(Id);
        }
        return Status;
    }
    if (InputLength != sizeof(Id))
        return STATUS_INVALID_PARAMETER;
    Id = *(PUINT64)Buffer;
    if (Code == IOCTL_WFP_CONTEXT_DELETE_ID)
        return FwpmProviderContextDeleteById0(Session, Id);
    Status = FwpmProviderContextGetById0(Session, Id, &Result);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Result->type != FWPM_GENERAL_CONTEXT)
        Status = STATUS_NOT_SUPPORTED;
    else
    {
        *Information = WfpPackContext(Buffer, min(OutputLength, WFP_QUERY_MAX_BYTES), Result);
        if (!*Information)
            Status = STATUS_BUFFER_TOO_SMALL;
    }
    FwpmFreeMemory0((void **)&Result);
    return Status;
}

static
NTSTATUS
WfpDeviceControl(
    _In_ PWFP_FILE File,
    _In_ ULONG ControlCode,
    _Inout_ PVOID Buffer,
    _In_ ULONG InputLength,
    _In_ ULONG OutputLength,
    _Out_ PULONG_PTR Information)
{
    PWFP_IOCTL_OBJECT Object = Buffer;
    PWSTR Strings[3] = {NULL};
    FWPM_DISPLAY_DATA0 Display = {0};
    FWP_BYTE_BLOB Data = {0};
    FWPM_PROVIDER0 Provider;
    FWPM_SUBLAYER0 SubLayer;
    FWPM_CALLOUT0 Callout;
    FWPM_SESSION0 Session;
    NTSTATUS Status;
    UINT64 FilterId;
    UINT32 CalloutId;

    *Information = 0;

    if (ControlCode == IOCTL_WFP_BFE_CLAIM || ControlCode == IOCTL_WFP_BFE_READY)
    {
        BOOLEAN Ready = ControlCode == IOCTL_WFP_BFE_READY;
        if (InputLength || OutputLength || Ready != (File->Session != NULL))
            return STATUS_INVALID_PARAMETER;
        return WfpBfeRegister(File, File->Token, Ready);
    }

    if (ControlCode == IOCTL_WFP_OPEN)
    {
        if (FwpmBfeStateGet0() != FWPM_SERVICE_RUNNING && !WfpBfeOwner(File))
            return STATUS_FWP_NOT_FOUND;
        if (InputLength < sizeof(WFP_IOCTL_OPEN) || File->Session != NULL)
        {
            return STATUS_INVALID_PARAMETER;
        }

        RtlZeroMemory(&Session, sizeof(Session));
        Session.flags = ((PWFP_IOCTL_OPEN)Buffer)->Flags;
        Session.txnWaitTimeoutInMSec = ((PWFP_IOCTL_OPEN)Buffer)->TransactionTimeout;
        Status = FwpmEngineOpen0(NULL, 0, NULL, &Session, &File->Session);
        if (NT_SUCCESS(Status))
            File->Dynamic = (Session.flags & FWPM_SESSION_FLAG_DYNAMIC) != 0;
        return Status;
    }

    /* Device-level controls that need no WFP session. The mode switch is the
     * enforcement master control (LocalSystem only, checked in WfpSetEnforcementMode);
     * the event enum is read-gated by the device ACL (SYSTEM + Administrators). */
    if (ControlCode == IOCTL_WFP_SET_MODE)
    {
        return WfpSetEnforcementMode(File->Token, Buffer, InputLength);
    }

    if (ControlCode == IOCTL_WFP_EVENT_ENUM)
    {
        return WfpEnumEvents(Buffer, OutputLength, Information);
    }

#ifdef WFP_TEST_HOOKS
    /* Test images: reload the boot-time set from the test store. The caller gives the firewall
       state, so the live EnableFirewall is never read or changed. */
    if (ControlCode == IOCTL_WFP_TEST_BOOT_RELOAD)
    {
        ULONG Armed;
        NTSTATUS ReloadStatus;

        if (InputLength < sizeof(WFP_IOCTL_BOOT_RELOAD) || OutputLength < sizeof(WFP_IOCTL_BOOT_RESULT))
        {
            return STATUS_INVALID_PARAMETER;
        }
        Armed = ((PWFP_IOCTL_BOOT_RELOAD)Buffer)->Armed;
        ReloadStatus = WfpLoadBootSet(WFP_BOOT_TEST_STORE_KEY, Armed != 0, (PWFP_IOCTL_BOOT_RESULT)Buffer);
        if (NT_SUCCESS(ReloadStatus))
        {
            *Information = sizeof(WFP_IOCTL_BOOT_RESULT);
        }
        return ReloadStatus;
    }

    if (ControlCode == IOCTL_WFP_TEST_PEND_USED)
    {
        if (OutputLength < sizeof(ULONG))
        {
            return STATUS_BUFFER_TOO_SMALL;
        }
        *(PULONG)Buffer = WfpPendUsed();
        *Information = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    if (ControlCode == IOCTL_WFP_TEST_CANCEL_AFTER_CALLOUT)
    {
        if (InputLength < sizeof(ULONG))
        {
            return STATUS_INVALID_PARAMETER;
        }
        WfpTestArmCancelAfterCallout(*(PULONG)Buffer != 0);
        return STATUS_SUCCESS;
    }
#else
    if (ControlCode == IOCTL_WFP_TEST_BOOT_RELOAD ||
        ControlCode == IOCTL_WFP_TEST_PEND_USED ||
        ControlCode == IOCTL_WFP_TEST_CANCEL_AFTER_CALLOUT)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
#endif

    if (ControlCode == IOCTL_WFP_GET_MODE)
    {
        if (OutputLength < sizeof(ULONG))
        {
            return STATUS_BUFFER_TOO_SMALL;
        }
        *(PULONG)Buffer = WfpCurrentMode();
        *Information = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    if (File->Session == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    if (ControlCode == IOCTL_WFP_ADD_WITH_DATA)
    {
        WFP_IOCTL_ADD *Add = Buffer;
        ULONG Remaining;

        if (InputLength < sizeof(*Add) || Add->ObjectBytes > InputLength - sizeof(*Add) ||
            Add->ObjectBytes > 1024 * 1024 || (Add->ObjectBytes & 1))
            return STATUS_INVALID_PARAMETER;
        Remaining = InputLength - sizeof(*Add) - Add->ObjectBytes;
        if (Add->Code != IOCTL_WFP_FILTER_ADD &&
            (Add->ObjectBytes != sizeof(WFP_IOCTL_OBJECT) ||
             (Add->Code != IOCTL_WFP_PROVIDER_ADD && Add->Code != IOCTL_WFP_SUBLAYER_ADD &&
              Add->Code != IOCTL_WFP_CALLOUT_ADD)))
            return STATUS_INVALID_PARAMETER;
        Object = (PWFP_IOCTL_OBJECT)(Add + 1);
        if (Remaining > WFP_QUERY_MAX_BYTES ||
            !WfpReadFields((PUCHAR)Object + Add->ObjectBytes, Remaining, Add->StringBytes,
                           Add->DataBytes, Strings, &Data) ||
            (Strings[2] && Add->Code != IOCTL_WFP_PROVIDER_ADD))
            return STATUS_INVALID_PARAMETER;
        Display.name = Strings[0];
        Display.description = Strings[1];
        ControlCode = Add->Code;
        InputLength = Add->ObjectBytes;
    }
    switch (ControlCode)
    {
        case IOCTL_WFP_CONTEXT_ADD:
        case IOCTL_WFP_CONTEXT_GET_ID:
        case IOCTL_WFP_CONTEXT_DELETE_ID:
            return WfpContextControl(File->Session, ControlCode, Buffer, InputLength, OutputLength, Information);

        case IOCTL_WFP_SA_CREATE:
        case IOCTL_WFP_SA_DELETE:
        case IOCTL_WFP_SA_QUERY:
            if (ControlCode != IOCTL_WFP_SA_QUERY)
            {
                if (File->Dynamic)
                    return STATUS_FWP_DYNAMIC_SESSION_IN_PROGRESS;
                if (File->Transaction)
                    return STATUS_FWP_TXN_IN_PROGRESS;
            }
            return WfpSaControl(File->Session, &File->SaContexts, ControlCode, Buffer,
                                InputLength, OutputLength, Information);

        case IOCTL_WFP_ENUM_OPEN:
        case IOCTL_WFP_ENUM_NEXT:
        case IOCTL_WFP_ENUM_CLOSE:
            return WfpCursorControl(File, ControlCode, Buffer, InputLength, OutputLength, Information);

        case IOCTL_WFP_FILTER_GET_KEY:
        case IOCTL_WFP_FILTER_GET_ID:
            return WfpQueryFilter(File->Session, ControlCode, Buffer, InputLength, OutputLength, Information);

        case IOCTL_WFP_CALLOUT_GET_KEY:
        case IOCTL_WFP_CALLOUT_GET_ID:
            return WfpQueryCallout(File->Session, ControlCode, Buffer, InputLength, OutputLength, Information);

        case IOCTL_WFP_PROVIDER_GET_KEY:
        case IOCTL_WFP_SUBLAYER_GET_KEY:
            return WfpQueryObject(File->Session, ControlCode, Buffer, InputLength, OutputLength, Information);

        case IOCTL_WFP_TRANSACTION_BEGIN:
            Status = FwpmTransactionBegin0(File->Session, InputLength >= sizeof(ULONG) ? *(PULONG)Buffer : 0);
            if (NT_SUCCESS(Status))
                File->Transaction = TRUE;
            return Status;

        case IOCTL_WFP_TRANSACTION_COMMIT:
        case IOCTL_WFP_TRANSACTION_ABORT:
            Status = ControlCode == IOCTL_WFP_TRANSACTION_COMMIT ?
                     FwpmTransactionCommit0(File->Session) : FwpmTransactionAbort0(File->Session);
            /* Follow the engine, not the result: the transaction is over only
             * when the engine says this session no longer has one */
            File->Transaction = WfpSessionInTransaction(File->Session);
            return Status;

        case IOCTL_WFP_FILTER_ADD:
            if (OutputLength < sizeof(UINT64))
            {
                return STATUS_BUFFER_TOO_SMALL;
            }
            Status = WfpAddFilterWithData(File->Session, (PWFP_IOCTL_FILTER)Object, InputLength,
                                          &Display, &Data, &FilterId);
            if (NT_SUCCESS(Status))
            {
                *(PUINT64)Buffer = FilterId;
                *Information = sizeof(UINT64);
            }
            return Status;

        case IOCTL_WFP_FILTER_DELETE_ID:
            if (InputLength < sizeof(UINT64))
            {
                return STATUS_INVALID_PARAMETER;
            }
            return FwpmFilterDeleteById0(File->Session, *(PUINT64)Buffer);

        case IOCTL_WFP_CALLOUT_DELETE_ID:
            if (InputLength < sizeof(UINT32))
            {
                return STATUS_INVALID_PARAMETER;
            }
            return FwpmCalloutDeleteById0(File->Session, *(PUINT32)Buffer);

        case IOCTL_WFP_FILTER_GET_STATS:
            if (InputLength < sizeof(UINT64) || OutputLength < sizeof(WFP_IOCTL_FILTER_STATS))
            {
                return STATUS_BUFFER_TOO_SMALL;
            }
            {
                WFP_IOCTL_FILTER_STATS Stats;
                Status = WfpQueryFilterStats(*(PUINT64)Buffer, &Stats);
                if (NT_SUCCESS(Status))
                {
                    RtlCopyMemory(Buffer, &Stats, sizeof(Stats));
                    *Information = sizeof(Stats);
                }
                return Status;
            }

        default:
            break;
    }

    if (InputLength < sizeof(WFP_IOCTL_OBJECT))
    {
        return STATUS_INVALID_PARAMETER;
    }

    switch (ControlCode)
    {
        case IOCTL_WFP_PROVIDER_ADD:
            RtlZeroMemory(&Provider, sizeof(Provider));
            Provider.providerKey = Object->Key;
            Provider.flags = Object->Flags;
            Provider.displayData = Display;
            Provider.providerData = Data;
            Provider.serviceName = Strings[2];
            return FwpmProviderAdd0(File->Session, &Provider, NULL);

        case IOCTL_WFP_PROVIDER_DELETE:
            return FwpmProviderDeleteByKey0(File->Session, &Object->Key);

        case IOCTL_WFP_SUBLAYER_ADD:
            RtlZeroMemory(&SubLayer, sizeof(SubLayer));
            SubLayer.subLayerKey = Object->Key;
            SubLayer.flags = Object->Flags;
            SubLayer.weight = Object->Weight;
            SubLayer.displayData = Display;
            SubLayer.providerData = Data;
            SubLayer.providerKey = Object->HasProvider ? &Object->ProviderKey : NULL;
            return FwpmSubLayerAdd0(File->Session, &SubLayer, NULL);

        case IOCTL_WFP_SUBLAYER_DELETE:
            return FwpmSubLayerDeleteByKey0(File->Session, &Object->Key);

        case IOCTL_WFP_CALLOUT_ADD:
            if (OutputLength < sizeof(UINT32))
            {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(&Callout, sizeof(Callout));
            Callout.calloutKey = Object->Key;
            Callout.flags = Object->Flags;
            Callout.applicableLayer = Object->LayerKey;
            Callout.displayData = Display;
            Callout.providerData = Data;
            Callout.providerKey = Object->HasProvider ? &Object->ProviderKey : NULL;
            Status = FwpmCalloutAdd0(File->Session, &Callout, NULL, &CalloutId);
            if (NT_SUCCESS(Status))
            {
                *(PUINT32)Buffer = CalloutId;
                *Information = sizeof(UINT32);
            }
            return Status;

        case IOCTL_WFP_CALLOUT_DELETE_KEY:
            return FwpmCalloutDeleteByKey0(File->Session, &Object->Key);

        case IOCTL_WFP_FILTER_DELETE_KEY:
            return FwpmFilterDeleteByKey0(File->Session, &Object->Key);

        default:
            return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static
NTSTATUS
NTAPI
WfpDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PWFP_FILE File = Stack->FileObject->FsContext;
    PIO_SECURITY_CONTEXT SecurityContext;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG_PTR Information = 0;

    UNREFERENCED_PARAMETER(DeviceObject);

    switch (Stack->MajorFunction)
    {
        case IRP_MJ_CREATE:
            /* The handle keeps the identity of whoever opened it: requests on it are decided
               by that identity, not by the thread that sends them. */
            SecurityContext = Stack->Parameters.Create.SecurityContext;
            if (SecurityContext == NULL || SecurityContext->AccessState == NULL)
            {
                Status = STATUS_ACCESS_DENIED;
                break;
            }
            File = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*File), WFP_TAG);
            if (File == NULL)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            ExInitializeFastMutex(&File->Lock);
            InitializeListHead(&File->SaContexts);
            InitializeListHead(&File->SaCursors);
            File->Dynamic = FALSE;
            File->Transaction = FALSE;
            File->Session = NULL;
            File->Token = SeQuerySubjectContextToken(&SecurityContext->AccessState->SubjectSecurityContext);
            ObReferenceObject(File->Token);
            Stack->FileObject->FsContext = File;
            break;

        case IRP_MJ_CLEANUP:
            KeEnterCriticalRegion();
            ExAcquireFastMutexUnsafe(&File->Lock);
            WfpBfeDisconnect(File);
            if (File->Session != NULL)
            {
                WfpSaCloseCursors(&File->SaCursors);
                WfpSaCleanup(&File->SaContexts);
                FwpmEngineClose0(File->Session);
                File->Session = NULL;
            }
            ExReleaseFastMutexUnsafe(&File->Lock);
            KeLeaveCriticalRegion();
            break;

        case IRP_MJ_CLOSE:
            ObDereferenceObject(File->Token);
            ExFreePoolWithTag(File, WFP_TAG);
            Stack->FileObject->FsContext = NULL;
            break;

        case IRP_MJ_DEVICE_CONTROL:
            KeEnterCriticalRegion();
            ExAcquireFastMutexUnsafe(&File->Lock);
            Status = WfpDeviceControl(File,
                                      Stack->Parameters.DeviceIoControl.IoControlCode,
                                      Irp->AssociatedIrp.SystemBuffer,
                                      Stack->Parameters.DeviceIoControl.InputBufferLength,
                                      Stack->Parameters.DeviceIoControl.OutputBufferLength,
                                      &Information);
            ExReleaseFastMutexUnsafe(&File->Lock);
            KeLeaveCriticalRegion();
            break;

        default:
            Status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
WfpCreateDevice(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(WFP_ENGINE_DEVICE_NAME);
    UNICODE_STRING LinkName = RTL_CONSTANT_STRING(WFP_ENGINE_SYMLINK_NAME);
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    WfpBfeInitialize();
    Status = IoCreateDeviceSecure(DriverObject,
                                  0,
                                  &DeviceName,
                                  FILE_DEVICE_NETWORK,
                                  FILE_DEVICE_SECURE_OPEN,
                                  FALSE,
                                  &SDDL_DEVOBJ_SYS_ALL_ADM_ALL,
                                  NULL,
                                  &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = IoCreateSymbolicLink(&LinkName, &DeviceName);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(DeviceObject);
        return Status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE] = WfpDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = WfpDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = WfpDispatch;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = WfpDispatch;
    DeviceObject->Flags |= DO_BUFFERED_IO;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
