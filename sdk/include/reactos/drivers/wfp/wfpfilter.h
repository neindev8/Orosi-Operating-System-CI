/*
 * PROJECT:     LiberNT WFP management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Encode and decode pointer-free WFP filter conditions
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 *              Copyright 2027 LeewayOpenSoftware
 */
#pragma once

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
                Encoded->Size < RtlLengthRequiredSid(((SID *)Data)->SubAuthorityCount) ||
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

static NTSTATUS
WfpDecodeFilter(PWFP_IOCTL_FILTER Encoded, ULONG Length, FWPM_FILTER_CONDITION0 *Conditions,
                PWFP_SCRATCH Scratch, FWPM_FILTER0 *Output)
{
    ULONG Index;
    NTSTATUS Status = STATUS_SUCCESS;
    FWPM_FILTER0 Filter;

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
        *Output = Filter;
    }
    return Status;
}

static
BOOLEAN
WfpEncodeValue(
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_opt_ PWFP_IOCTL_VALUE Encoded,
    _In_opt_ PUCHAR Base,
    _Inout_ PULONG Offset,
    _In_ ULONG Capacity)
{
    const VOID *Data = NULL;
    ULONG Size = 0, Aligned;
    ULONG64 Number = 0;

    switch (Value->type)
    {
        case FWP_EMPTY:
            break;

        case FWP_UINT8:
            Number = Value->uint8;
            break;

        case FWP_UINT16:
            Number = Value->uint16;
            break;

        case FWP_UINT32:
            Number = Value->uint32;
            break;

        case FWP_UINT64:
            if (Value->uint64 == NULL)
            {
                return FALSE;
            }
            Number = *Value->uint64;
            break;

        case FWP_BYTE_ARRAY16_TYPE:
            Data = Value->byteArray16;
            Size = sizeof(FWP_BYTE_ARRAY16);
            break;

        case FWP_BYTE_ARRAY6_TYPE:
            Data = Value->byteArray6;
            Size = sizeof(FWP_BYTE_ARRAY6);
            break;

        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            if (Value->byteBlob == NULL)
            {
                return FALSE;
            }
            Data = Value->byteBlob->data;
            Size = Value->byteBlob->size;
            break;

        case FWP_SID:
            if (Value->sid == NULL || !RtlValidSid(Value->sid))
            {
                return FALSE;
            }
            Data = Value->sid;
            Size = RtlLengthSid(Value->sid);
            break;

        case FWP_UNICODE_STRING_TYPE:
            if (Value->unicodeString == NULL)
            {
                return FALSE;
            }
            Data = Value->unicodeString;
            while (Size < Capacity / sizeof(WCHAR) && Value->unicodeString[Size])
                Size++;
            if (Size == Capacity / sizeof(WCHAR))
                return FALSE;
            Size = (Size + 1) * sizeof(WCHAR);
            break;

        case FWP_V4_ADDR_MASK:
            Data = Value->v4AddrMask;
            Size = sizeof(FWP_V4_ADDR_AND_MASK);
            break;

        case FWP_V6_ADDR_MASK:
            Data = Value->v6AddrMask;
            Size = sizeof(FWP_V6_ADDR_AND_MASK);
            break;

        default:
            return FALSE;
    }

    if ((Size != 0 && Data == NULL) || Size > Capacity)
    {
        return FALSE;
    }

    Aligned = (Size + sizeof(UINT64) - 1) & ~(sizeof(UINT64) - 1);
    if (*Offset > Capacity || Aligned > Capacity - *Offset)
        return FALSE;

    if (Encoded != NULL)
    {
        Encoded->Type = Value->type;
        Encoded->Size = Size;
        Encoded->Offset = Size != 0 ? *Offset : 0;
        Encoded->Number = Number;
        if (Size != 0)
        {
            RtlCopyMemory(Base + *Offset, Data, Size);
        }
    }
    *Offset += Aligned;
    return TRUE;
}

static
BOOLEAN
WfpEncodeCondition(
    _In_ const FWPM_FILTER_CONDITION0 *Condition,
    _Out_opt_ PWFP_IOCTL_CONDITION Encoded,
    _In_opt_ PUCHAR Base,
    _Inout_ PULONG Offset,
    _In_ ULONG Capacity)
{
    const FWP_RANGE0 *Range;

    if (Encoded != NULL)
    {
        RtlZeroMemory(Encoded, sizeof(*Encoded));
        Encoded->FieldKey = Condition->fieldKey;
        Encoded->MatchType = Condition->matchType;
    }

    if (Condition->conditionValue.type != FWP_RANGE_TYPE)
    {
        return WfpEncodeValue(&Condition->conditionValue, Encoded != NULL ? &Encoded->Value : NULL, Base, Offset, Capacity);
    }

    Range = Condition->conditionValue.rangeValue;
    if (Range == NULL || Range->valueHigh.type == FWP_EMPTY)
    {
        return FALSE;
    }
    return WfpEncodeValue((const FWP_CONDITION_VALUE0 *)&Range->valueLow,
                          Encoded != NULL ? &Encoded->Value : NULL,
                          Base,
                          Offset, Capacity) &&
           WfpEncodeValue((const FWP_CONDITION_VALUE0 *)&Range->valueHigh,
                          Encoded != NULL ? &Encoded->High : NULL,
                          Base,
                          Offset, Capacity);
}

static BOOLEAN
WfpEncodeFilter(const FWPM_FILTER0 *filter, PWFP_IOCTL_FILTER Encoded, ULONG Total, ULONG *Used)
{
    ULONG Count = filter->numFilterConditions;
    ULONG Offset, Index;
    ULONG Fixed = FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions);

    if (Total < Fixed || Count > (Total - Fixed) / sizeof(WFP_IOCTL_CONDITION))
        return FALSE;
    Fixed += Count * sizeof(WFP_IOCTL_CONDITION);
    Encoded->FilterKey = filter->filterKey;
    Encoded->Flags = filter->flags;
    if (filter->providerKey != NULL)
    {
        Encoded->HasProvider = TRUE;
        Encoded->ProviderKey = *filter->providerKey;
    }
    Encoded->LayerKey = filter->layerKey;
    Encoded->SubLayerKey = filter->subLayerKey;
    Encoded->ActionKey = filter->action.calloutKey;
    Encoded->ActionType = filter->action.type;
    Encoded->WeightType = filter->weight.type;
    if (filter->weight.type == FWP_UINT8)
    {
        Encoded->Weight = filter->weight.uint8;
    }
    else if (filter->weight.type == FWP_UINT64 && filter->weight.uint64 != NULL)
    {
        Encoded->Weight = *filter->weight.uint64;
    }
    Encoded->RawContext = filter->rawContext;
    Encoded->ConditionCount = Count;

    Offset = Fixed;
    for (Index = 0; Index < Count; Index++)
    {
        if (!WfpEncodeCondition(&filter->filterCondition[Index], &Encoded->Conditions[Index],
                                (PUCHAR)Encoded, &Offset, Total))
        {
            return FALSE;
        }
    }

    *Used = Offset;
    return TRUE;
}
