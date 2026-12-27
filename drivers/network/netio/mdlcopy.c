/*
 * PROJECT:     NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Copies between flat buffers and MDL chains
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Offsets count from the start of the first MDL of a chain and run on into the
 * MDLs linked after it. Each call reports in *BytesCopied what it copied; it
 * copies what fits and returns STATUS_BUFFER_TOO_SMALL when the chain ends early.
 */

#include <ntifs.h>

/* Find the MDL that holds Offset and the offset inside it */
static PMDL
NetioMdlSeek(
    _In_opt_ PMDL Mdl,
    _Inout_ PSIZE_T Offset)
{
    while (Mdl != NULL && *Offset >= MmGetMdlByteCount(Mdl))
    {
        *Offset -= MmGetMdlByteCount(Mdl);
        Mdl = Mdl->Next;
    }
    return Mdl;
}

static PUCHAR
NetioMdlAddress(
    _In_ PMDL Mdl)
{
    return MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority | MdlMappingNoExecute);
}

NTSTATUS
NTAPI
RtlCopyBufferToMdl(
    _In_reads_bytes_(BytesToCopy) const VOID *SourceBuffer,
    _In_ PMDL TargetMdl,
    _In_ SIZE_T TargetOffset,
    _In_ SIZE_T BytesToCopy,
    _Out_ PSIZE_T BytesCopied)
{
    const UCHAR *Source = SourceBuffer;
    SIZE_T Done = 0, Chunk;
    PMDL Mdl;
    PUCHAR Target;

    *BytesCopied = 0;
    Mdl = NetioMdlSeek(TargetMdl, &TargetOffset);
    while (Done < BytesToCopy && Mdl != NULL)
    {
        Chunk = min(BytesToCopy - Done, MmGetMdlByteCount(Mdl) - TargetOffset);
        if (Chunk != 0)
        {
            Target = NetioMdlAddress(Mdl);
            if (Target == NULL)
            {
                *BytesCopied = Done;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            RtlCopyMemory(Target + TargetOffset, Source + Done, Chunk);
            Done += Chunk;
        }
        TargetOffset = 0;
        Mdl = Mdl->Next;
    }
    *BytesCopied = Done;
    return Done == BytesToCopy ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

NTSTATUS
NTAPI
RtlCopyMdlToBuffer(
    _In_ PMDL SourceMdl,
    _In_ SIZE_T SourceOffset,
    _Out_writes_bytes_(BytesToCopy) PVOID TargetBuffer,
    _In_ SIZE_T BytesToCopy,
    _Out_ PSIZE_T BytesCopied)
{
    PUCHAR Target = TargetBuffer;
    SIZE_T Done = 0, Chunk;
    PMDL Mdl;
    PUCHAR Source;

    *BytesCopied = 0;
    Mdl = NetioMdlSeek(SourceMdl, &SourceOffset);
    while (Done < BytesToCopy && Mdl != NULL)
    {
        Chunk = min(BytesToCopy - Done, MmGetMdlByteCount(Mdl) - SourceOffset);
        if (Chunk != 0)
        {
            Source = NetioMdlAddress(Mdl);
            if (Source == NULL)
            {
                *BytesCopied = Done;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            RtlCopyMemory(Target + Done, Source + SourceOffset, Chunk);
            Done += Chunk;
        }
        SourceOffset = 0;
        Mdl = Mdl->Next;
    }
    *BytesCopied = Done;
    return Done == BytesToCopy ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

NTSTATUS
NTAPI
RtlCopyMdlToMdl(
    _In_ PMDL SourceMdl,
    _In_ SIZE_T SourceOffset,
    _In_ PMDL TargetMdl,
    _In_ SIZE_T TargetOffset,
    _In_ SIZE_T BytesToCopy,
    _Out_ PSIZE_T BytesCopied)
{
    SIZE_T Done = 0, Chunk;
    PMDL Source, Target;
    PUCHAR SourceVa, TargetVa;

    *BytesCopied = 0;
    Source = NetioMdlSeek(SourceMdl, &SourceOffset);
    Target = NetioMdlSeek(TargetMdl, &TargetOffset);
    while (Done < BytesToCopy && Source != NULL && Target != NULL)
    {
        Chunk = min(BytesToCopy - Done,
                    min(MmGetMdlByteCount(Source) - SourceOffset, MmGetMdlByteCount(Target) - TargetOffset));
        if (Chunk != 0)
        {
            SourceVa = NetioMdlAddress(Source);
            TargetVa = NetioMdlAddress(Target);
            if (SourceVa == NULL || TargetVa == NULL)
            {
                *BytesCopied = Done;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            RtlCopyMemory(TargetVa + TargetOffset, SourceVa + SourceOffset, Chunk);
            Done += Chunk;
            SourceOffset += Chunk;
            TargetOffset += Chunk;
        }
        if (SourceOffset >= MmGetMdlByteCount(Source))
        {
            Source = Source->Next;
            SourceOffset = 0;
        }
        if (TargetOffset >= MmGetMdlByteCount(Target))
        {
            Target = Target->Next;
            TargetOffset = 0;
        }
    }
    *BytesCopied = Done;
    return Done == BytesToCopy ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}
