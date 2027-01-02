/*
 * PROJECT:     LiberNT WFP management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bounded management strings and provider data
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */
#pragma once

static __inline BOOLEAN
WfpPackFields(PUCHAR Buffer, ULONG Capacity, ULONG Lengths[3], ULONG *DataBytes,
              const FWPM_DISPLAY_DATA0 *Display, PCWSTR Service, const FWP_BYTE_BLOB *Data,
              ULONG *Written)
{
    PCWSTR Strings[3] = {Display->name, Display->description, Service};
    ULONG Index, Used = 0, Count, Size = Data->size;
    PUCHAR Bytes = Data->data;

    if (Size > Capacity || (Size && !Bytes))
        return FALSE;
    Capacity -= Size;
    for (Index = 0; Index < 3; Index++)
    {
        Lengths[Index] = 0;
        if (!Strings[Index])
            continue;
        Count = 0;
        do
        {
            if (Count == (Capacity - Used) / sizeof(WCHAR))
                return FALSE;
        } while (Strings[Index][Count++]);
        Lengths[Index] = Count * sizeof(WCHAR);
        RtlCopyMemory(Buffer + Used, Strings[Index], Lengths[Index]);
        Used += Lengths[Index];
    }
    *DataBytes = Size;
    if (Size)
        RtlCopyMemory(Buffer + Used, Bytes, Size);
    *Written = Used + Size;
    return TRUE;
}

static __inline BOOLEAN
WfpReadFields(PUCHAR Buffer, ULONG Size, const ULONG Lengths[3], ULONG DataBytes,
              PWSTR Strings[3], FWP_BYTE_BLOB *Data)
{
    ULONG Index, Char, Count;

    for (Index = 0; Index < 3; Index++)
    {
        Strings[Index] = NULL;
        if (!Lengths[Index])
            continue;
        if (Lengths[Index] > Size || Lengths[Index] % sizeof(WCHAR))
            return FALSE;
        Strings[Index] = (PWSTR)Buffer;
        Count = Lengths[Index] / sizeof(WCHAR);
        if (Strings[Index][Count - 1])
            return FALSE;
        for (Char = 0; Char + 1 < Count; Char++)
            if (!Strings[Index][Char])
                return FALSE;
        Buffer += Lengths[Index];
        Size -= Lengths[Index];
    }
    if (DataBytes != Size)
        return FALSE;
    Data->size = Size;
    Data->data = Size ? Buffer : NULL;
    return TRUE;
}
