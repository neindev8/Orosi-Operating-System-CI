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

typedef struct _WFP_SCRATCH
{
    UINT64 Number[2];
    FWP_BYTE_BLOB Blob[2];
    FWP_RANGE0 Range;
} WFP_SCRATCH, *PWFP_SCRATCH;

static
NTSTATUS
WfpDecodeValue(
    _In_ PUCHAR Base,
    _In_ ULONG Length,
    _In_ const WFP_IOCTL_VALUE *Encoded,
    _Out_ FWP_CONDITION_VALUE0 *Value,
    _Out_ PUINT64 Number,
    _Out_ FWP_BYTE_BLOB *Blob)
{
    PUCHAR Data = NULL;
    PCWSTR Text;

    RtlZeroMemory(Value, sizeof(*Value));
    Value->type = Encoded->Type;
    switch (Encoded->Type)
    {
        case FWP_EMPTY:
            return STATUS_SUCCESS;

        case FWP_UINT8:
            Value->uint8 = (UINT8)Encoded->Number;
            return STATUS_SUCCESS;

        case FWP_UINT16:
            Value->uint16 = (UINT16)Encoded->Number;
            return STATUS_SUCCESS;

        case FWP_UINT32:
            Value->uint32 = (UINT32)Encoded->Number;
            return STATUS_SUCCESS;

        case FWP_UINT64:
            *Number = Encoded->Number;
            Value->uint64 = Number;
            return STATUS_SUCCESS;

        default:
            break;
    }

    if (Encoded->Offset > Length || Encoded->Size > Length - Encoded->Offset ||
        (Encoded->Offset & (sizeof(UINT64) - 1)) != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    Data = Base + Encoded->Offset;

    switch (Encoded->Type)
    {
        case FWP_BYTE_ARRAY16_TYPE:
            if (Encoded->Size != sizeof(FWP_BYTE_ARRAY16))
            {
                return STATUS_INVALID_PARAMETER;
            }
            Value->byteArray16 = (FWP_BYTE_ARRAY16 *)Data;
            return STATUS_SUCCESS;

        case FWP_BYTE_ARRAY6_TYPE:
            if (Encoded->Size != sizeof(FWP_BYTE_ARRAY6))
            {
                return STATUS_INVALID_PARAMETER;
            }
            Value->byteArray6 = (FWP_BYTE_ARRAY6 *)Data;
            return STATUS_SUCCESS;

        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            Blob->size = Encoded->Size;
            Blob->data = Data;
            Value->byteBlob = Blob;
            return STATUS_SUCCESS;

        case FWP_SID:
            if (Encoded->Size < RtlLengthRequiredSid(0) ||
                Encoded->Size < RtlLengthRequiredSid(((PISID)Data)->SubAuthorityCount) ||
                !RtlValidSid((PSID)Data))
            {
                return STATUS_INVALID_PARAMETER;
            }
            Value->sid = (SID *)Data;
            return STATUS_SUCCESS;

        case FWP_UNICODE_STRING_TYPE:
            Text = (PCWSTR)Data;
            if (Encoded->Size < sizeof(WCHAR) || (Encoded->Size % sizeof(WCHAR)) != 0 ||
                Text[Encoded->Size / sizeof(WCHAR) - 1] != UNICODE_NULL)
            {
                return STATUS_INVALID_PARAMETER;
            }
            Value->unicodeString = (LPWSTR)Data;
            return STATUS_SUCCESS;

        case FWP_V4_ADDR_MASK:
            if (Encoded->Size != sizeof(FWP_V4_ADDR_AND_MASK))
            {
                return STATUS_INVALID_PARAMETER;
            }
            Value->v4AddrMask = (FWP_V4_ADDR_AND_MASK *)Data;
            return STATUS_SUCCESS;

        case FWP_V6_ADDR_MASK:
            if (Encoded->Size != sizeof(FWP_V6_ADDR_AND_MASK))
            {
                return STATUS_INVALID_PARAMETER;
            }
            Value->v6AddrMask = (FWP_V6_ADDR_AND_MASK *)Data;
            return STATUS_SUCCESS;

        default:
            return STATUS_FWP_TYPE_MISMATCH;
    }
}

NTSTATUS
WfpAddFilter(
    _In_ HANDLE Session,
    _In_ PWFP_IOCTL_FILTER Encoded,
    _In_ ULONG Length,
    _Out_ PUINT64 Id)
{
    FWPM_FILTER_CONDITION0 *Conditions = NULL;
    PWFP_SCRATCH Scratch = NULL;
    FWPM_FILTER0 Filter;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Index;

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

    for (Index = 0; NT_SUCCESS(Status) && Index < Encoded->ConditionCount; Index++)
    {
        Conditions[Index].fieldKey = Encoded->Conditions[Index].FieldKey;
        Conditions[Index].matchType = Encoded->Conditions[Index].MatchType;
        if (Encoded->Conditions[Index].High.Type == FWP_EMPTY)
        {
            Status = WfpDecodeValue((PUCHAR)Encoded,
                                    Length,
                                    &Encoded->Conditions[Index].Value,
                                    &Conditions[Index].conditionValue,
                                    &Scratch[Index].Number[0],
                                    &Scratch[Index].Blob[0]);
            continue;
        }

        Status = WfpDecodeValue((PUCHAR)Encoded,
                                Length,
                                &Encoded->Conditions[Index].Value,
                                (FWP_CONDITION_VALUE0 *)&Scratch[Index].Range.valueLow,
                                &Scratch[Index].Number[0],
                                &Scratch[Index].Blob[0]);
        if (NT_SUCCESS(Status))
        {
            Status = WfpDecodeValue((PUCHAR)Encoded,
                                    Length,
                                    &Encoded->Conditions[Index].High,
                                    (FWP_CONDITION_VALUE0 *)&Scratch[Index].Range.valueHigh,
                                    &Scratch[Index].Number[1],
                                    &Scratch[Index].Blob[1]);
        }
        Conditions[Index].conditionValue.type = FWP_RANGE_TYPE;
        Conditions[Index].conditionValue.rangeValue = &Scratch[Index].Range;
    }

    if (NT_SUCCESS(Status))
    {
        RtlZeroMemory(&Filter, sizeof(Filter));
        Filter.filterKey = Encoded->FilterKey;
        Filter.flags = Encoded->Flags;
        Filter.providerKey = Encoded->HasProvider ? &Encoded->ProviderKey : NULL;
        Filter.layerKey = Encoded->LayerKey;
        Filter.subLayerKey = Encoded->SubLayerKey;
        Filter.weight.type = Encoded->WeightType;
        if (Encoded->WeightType == FWP_UINT8)
        {
            Filter.weight.uint8 = (UINT8)Encoded->Weight;
        }
        else if (Encoded->WeightType == FWP_UINT64)
        {
            Filter.weight.uint64 = &Encoded->Weight;
        }
        Filter.numFilterConditions = Encoded->ConditionCount;
        Filter.filterCondition = Conditions;
        Filter.action.type = Encoded->ActionType;
        Filter.action.calloutKey = Encoded->ActionKey;
        Filter.rawContext = Encoded->RawContext;
        Status = FwpmFilterAdd0(Session, &Filter, NULL, Id);
    }
#ifndef WFP_PEND_NO_RUST
    else
    {
        /* Accepted by the Rust check, refused by the C decoder: the two disagree */
        DPRINT1("WFP: filter add request accepted by the Rust check, refused by the C decoder: 0x%lx\n", Status);
    }
#endif

    if (Conditions != NULL)
    {
        ExFreePoolWithTag(Conditions, WFP_TAG);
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
    PWSTR Strings[3];
    NTSTATUS Status;
    ULONG Index, Used = Callout ? sizeof(WFP_IOCTL_CALLOUT_RESULT) : sizeof(*Result);
    SIZE_T Length;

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
        Strings[2] = NULL;
        Data = &Callout->providerData;
    }
    else if (Provider)
    {
        Result->Key = Provider->providerKey;
        Result->Flags = Provider->flags;
        Display = &Provider->displayData;
        Strings[2] = Provider->serviceName;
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
        Strings[2] = NULL;
        Data = &SubLayer->providerData;
    }

    OutputLength = min(OutputLength, WFP_QUERY_MAX_BYTES);
    Strings[0] = Display->name;
    Strings[1] = Display->description;
    Status = STATUS_BUFFER_TOO_SMALL;
    for (Index = 0; Index < RTL_NUMBER_OF(Strings); Index++)
    {
        if (!Strings[Index])
            continue;
        if (OutputLength - Used < sizeof(WCHAR) ||
            !NT_SUCCESS(RtlStringCchLengthW(Strings[Index], (OutputLength - Used) / sizeof(WCHAR), &Length)))
            goto Exit;
        Result->StringBytes[Index] = (ULONG)((Length + 1) * sizeof(WCHAR));
        RtlCopyMemory((PUCHAR)Result + Used, Strings[Index], Result->StringBytes[Index]);
        Used += Result->StringBytes[Index];
    }
    if (Data->size > OutputLength - Used)
        goto Exit;
    Result->DataBytes = Data->size;
    if (Data->size)
        RtlCopyMemory((PUCHAR)Result + Used, Data->data, Data->size);
    *Information = Used + Data->size;
    Status = STATUS_SUCCESS;
Exit:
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
    BOOLEAN Providers, Callouts;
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
    if (InputLength != (Callouts && Code == IOCTL_WFP_ENUM_OPEN ?
                        sizeof(WFP_IOCTL_CALLOUT_OPEN) : sizeof(Cursor)))
        return STATUS_INVALID_PARAMETER;
    if (Cursor.Kind == IOCTL_WFP_SA_QUERY)
        return WfpSaEnumerate(Session, &File->SaContexts, &File->SaCursors, Code,
                              &Cursor, Buffer, OutputLength, Information);
    if (!Providers && !Callouts && Cursor.Kind != IOCTL_WFP_SUBLAYER_GET_KEY)
        return STATUS_INVALID_PARAMETER;
    if (Code == IOCTL_WFP_ENUM_OPEN)
    {
        if (OutputLength < sizeof(UINT64))
            return STATUS_BUFFER_TOO_SMALL;
        if (Cursor.HasProvider > 1 || (Providers && Cursor.HasProvider))
            return STATUS_INVALID_PARAMETER;
        if (Cursor.HasProvider)
            Template.providerKey = &Cursor.Provider;
        if (Callouts)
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
    if (Code == IOCTL_WFP_ENUM_CLOSE && Callouts)
        return FwpmCalloutDestroyEnumHandle0(Session, Id);
    if (Code == IOCTL_WFP_ENUM_CLOSE)
        return Providers ? FwpmProviderDestroyEnumHandle0(Session, Id) :
                           FwpmSubLayerDestroyEnumHandle0(Session, Id);
    if (Cursor.Requested > WFP_ENUM_PAGE_LIMIT)
        return STATUS_INVALID_PARAMETER;
    if (OutputLength < sizeof(*Page) + Cursor.Requested * WFP_QUERY_MAX_BYTES)
        return STATUS_BUFFER_TOO_SMALL;
    if (Callouts)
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
            File->Transaction = FALSE;
            return Status;

        case IOCTL_WFP_FILTER_ADD:
            if (OutputLength < sizeof(UINT64))
            {
                return STATUS_BUFFER_TOO_SMALL;
            }
            Status = WfpAddFilter(File->Session, Buffer, InputLength, &FilterId);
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
            return FwpmProviderAdd0(File->Session, &Provider, NULL);

        case IOCTL_WFP_PROVIDER_DELETE:
            return FwpmProviderDeleteByKey0(File->Session, &Object->Key);

        case IOCTL_WFP_SUBLAYER_ADD:
            RtlZeroMemory(&SubLayer, sizeof(SubLayer));
            SubLayer.subLayerKey = Object->Key;
            SubLayer.flags = Object->Flags;
            SubLayer.weight = Object->Weight;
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
