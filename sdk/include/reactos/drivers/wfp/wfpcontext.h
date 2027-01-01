/*
 * PROJECT:     LiberNT Windows Filtering Platform
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bounded serialization of general provider contexts
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */
#pragma once

typedef struct _WFP_CONTEXT_WIRE
{
    UINT64 Id;
    GUID Key;
    GUID Provider;
    ULONG HasProvider;
    ULONG Flags;
    ULONG Length[4];
} WFP_CONTEXT_WIRE;

static __inline ULONG
WfpPackContext(WFP_CONTEXT_WIRE *Wire, ULONG Capacity, const FWPM_PROVIDER_CONTEXT0 *Context)
{
    const WCHAR *Text[2] = {Context->displayData.name, Context->displayData.description};
    const FWP_BYTE_BLOB *Blobs[2] = {&Context->providerData, Context->dataBuffer};
    ULONG Used = sizeof(*Wire), Index, Length;

    if (Capacity < Used || Capacity > WFP_QUERY_MAX_BYTES ||
        Context->type != FWPM_GENERAL_CONTEXT || !Context->dataBuffer)
        return 0;
    RtlZeroMemory(Wire, sizeof(*Wire));
    Wire->Id = Context->providerContextId;
    Wire->Key = Context->providerContextKey;
    Wire->Flags = Context->flags;
    if (Context->providerKey)
    {
        Wire->HasProvider = 1;
        Wire->Provider = *Context->providerKey;
    }
    for (Index = 0; Index < 2; Index++)
    {
        if (!Text[Index])
            continue;
        Length = 0;
        do
        {
            if (Length == (Capacity - Used) / sizeof(WCHAR))
                return 0;
        } while (Text[Index][Length++]);
        Length *= sizeof(WCHAR);
        RtlCopyMemory((PUCHAR)Wire + Used, Text[Index], Length);
        Wire->Length[Index] = Length;
        Used += Length;
    }
    for (Index = 0; Index < 2; Index++)
    {
        Length = Blobs[Index]->size;
        if (Length > Capacity - Used || (Length && !Blobs[Index]->data))
            return 0;
        if (Length)
            RtlCopyMemory((PUCHAR)Wire + Used, Blobs[Index]->data, Length);
        Wire->Length[Index + 2] = Length;
        Used += Length;
    }
    return Used;
}

static __inline BOOLEAN
WfpUnpackContext(WFP_CONTEXT_WIRE *Wire, ULONG Size, FWPM_PROVIDER_CONTEXT0 *Context, FWP_BYTE_BLOB *Data)
{
    ULONG Index, Length, Used = sizeof(*Wire);
    PUCHAR Fields[4] = {NULL};

    if (Size < Used || Size > WFP_QUERY_MAX_BYTES || Wire->HasProvider > 1)
        return FALSE;
    for (Index = 0; Index < 4; Index++)
    {
        Length = Wire->Length[Index];
        if (!Length)
            continue;
        if (Length > Size - Used)
            return FALSE;
        Fields[Index] = (PUCHAR)Wire + Used;
        if (Index < 2)
        {
            ULONG Char, Count = Length / sizeof(WCHAR);
            PWCHAR Text = (PWCHAR)Fields[Index];
            if (Length % sizeof(WCHAR) || Text[Count - 1])
                return FALSE;
            for (Char = 0; Char + 1 < Count; Char++)
                if (!Text[Char])
                    return FALSE;
        }
        Used += Length;
    }
    if (Used != Size)
        return FALSE;
    RtlZeroMemory(Context, sizeof(*Context));
    Context->providerContextKey = Wire->Key;
    Context->providerContextId = Wire->Id;
    Context->flags = Wire->Flags;
    Context->type = FWPM_GENERAL_CONTEXT;
    Context->displayData.name = (PWCHAR)Fields[0];
    Context->displayData.description = (PWCHAR)Fields[1];
    Context->providerKey = Wire->HasProvider ? &Wire->Provider : NULL;
    Context->providerData.size = Wire->Length[2];
    Context->providerData.data = Fields[2];
    Data->size = Wire->Length[3];
    Data->data = Fields[3];
    Context->dataBuffer = Data;
    return TRUE;
}
