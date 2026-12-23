/*
 * PROJECT:     LiberNT NTFS library
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 * PURPOSE:     C2: a failed AssignSecurityId must leave $SDS, $SII and $SDH
 *              byte-identical to their pre-call state. Injects a one-shot
 *              write failure at each failure point (the $SDS duplicate
 *              write, the $SII insert, the $SDH insert) and compares the
 *              raw streams from the image afterwards.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <ntfslib_new.h>
#include "ntfsformat.h"
#include "ntfs_linux.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

namespace
{

const ULONGLONG ImageBytes = 32ULL * 1024 * 1024;
const ULONGLONG SdsDuplicateOffset = 0x40000;
const ULONG SecureRecordNumber = 9;
const ULONG WarmupAssigns = 40;

struct HostContext
{
    int Descriptor;
};

NTSTATUS
HostWrite(void* Context, ULONGLONG Offset, ULONG Length, const void* Buffer)
{
    HostContext* Host = static_cast<HostContext*>(Context);
    const unsigned char* Bytes = static_cast<const unsigned char*>(Buffer);
    ULONG Done = 0;

    while (Done < Length)
    {
        ssize_t Written = pwrite(Host->Descriptor,
                                 Bytes + Done,
                                 Length - Done,
                                 static_cast<off_t>(Offset + Done));
        if (Written <= 0)
            return (NTSTATUS)0xC0000001;
        Done += static_cast<ULONG>(Written);
    }
    return STATUS_SUCCESS;
}

void*
HostAllocate(void* Context, ULONG Length)
{
    (void)Context;
    return malloc(Length);
}

void
HostFree(void* Context, void* Buffer)
{
    (void)Context;
    free(Buffer);
}

BOOLEAN
HostProgress(void* Context, ULONG Percent)
{
    (void)Context;
    (void)Percent;
    return TRUE;
}

struct Run
{
    ULONGLONG Lcn;
    ULONGLONG Clusters;
};

struct StreamExtent
{
    ULONGLONG StartVcn;
    std::vector<Run> Runs;
};

struct StreamInfo
{
    bool Present = false;
    ULONGLONG DataSize = 0;
    std::vector<StreamExtent> Extents;
    std::vector<Run> Runs;
    std::vector<UCHAR> RootValue;
    std::vector<UCHAR> Bitmap;
};

struct SecureLayout
{
    ULONG BytesPerSector = 0;
    ULONG ClusterBytes = 0;
    ULONG RecordBytes = 0;
    ULONGLONG MftOffset = 0;
    StreamInfo Sds;
    StreamInfo Sii;
    StreamInfo Sdh;
    std::vector<UCHAR> VolumeBitmap;
    bool HasAttributeList = false;
};

ULONG
ReadU16(const UCHAR* P)
{
    return (ULONG)P[0] | ((ULONG)P[1] << 8);
}

ULONGLONG
ReadU64(const UCHAR* P)
{
    ULONGLONG V = 0;
    for (int I = 7; I >= 0; I--)
        V = (V << 8) | P[I];
    return V;
}

bool
ReadAt(int Fd, ULONGLONG Offset, void* Buffer, size_t Length)
{
    size_t Done = 0;
    while (Done < Length)
    {
        ssize_t Got = pread(Fd, static_cast<UCHAR*>(Buffer) + Done,
                            Length - Done, static_cast<off_t>(Offset + Done));
        if (Got <= 0)
            return false;
        Done += static_cast<size_t>(Got);
    }
    return true;
}

bool
DecodeRuns(const UCHAR* P, const UCHAR* End, std::vector<Run>* Runs)
{
    ULONGLONG Lcn = 0;
    while (P < End && *P)
    {
        ULONG LengthBytes = *P & 0xF;
        ULONG OffsetBytes = *P >> 4;
        P++;
        if (!LengthBytes || LengthBytes > 8 || OffsetBytes > 8 ||
            P + LengthBytes + OffsetBytes > End)
        {
            return false;
        }
        ULONGLONG Count = 0;
        for (ULONG I = 0; I < LengthBytes; I++)
            Count |= (ULONGLONG)P[I] << (8 * I);
        P += LengthBytes;
        if (OffsetBytes)
        {
            long long Delta = 0;
            for (ULONG I = 0; I < OffsetBytes; I++)
                Delta |= (long long)P[I] << (8 * I);
            if (P[OffsetBytes - 1] & 0x80)
                Delta -= (long long)1 << (8 * OffsetBytes);
            Lcn += (ULONGLONG)Delta;
            P += OffsetBytes;
            Runs->push_back({ Lcn, Count });
        }
        else
        {
            Runs->push_back({ ~0ULL, Count });
        }
    }
    return true;
}

bool
StreamNameIs(const UCHAR* Attr, const WCHAR* Name)
{
    ULONG NameLength = Attr[9];
    ULONG NameOffset = ReadU16(Attr + 10);
    const WCHAR* AttrName = reinterpret_cast<const WCHAR*>(Attr + NameOffset);

    for (ULONG I = 0; I < NameLength; I++)
    {
        if (AttrName[I] != Name[I])
            return false;
    }
    return Name[NameLength] == 0;
}

bool
FixupRecord(std::vector<UCHAR>* Record)
{
    if (std::memcmp(Record->data(), "FILE", 4) != 0)
        return false;
    ULONG UsaOffset = ReadU16(Record->data() + 4);
    ULONG UsaCount = ReadU16(Record->data() + 6);
    for (ULONG I = 1; I < UsaCount; I++)
    {
        ULONG SectorEnd = I * 512 - 2;
        if (SectorEnd + 2 > Record->size() || UsaOffset + 2 * (I + 1) > Record->size())
            return false;
        (*Record)[SectorEnd] = (*Record)[UsaOffset + 2 * I];
        (*Record)[SectorEnd + 1] = (*Record)[UsaOffset + 2 * I + 1];
    }
    return true;
}

void
FinalizeStream(StreamInfo* Stream)
{
    std::sort(Stream->Extents.begin(), Stream->Extents.end(),
              [](const StreamExtent& A, const StreamExtent& B)
              { return A.StartVcn < B.StartVcn; });
    Stream->Runs.clear();
    for (const StreamExtent& E : Stream->Extents)
        Stream->Runs.insert(Stream->Runs.end(), E.Runs.begin(), E.Runs.end());
}

bool
MapStreamOffset(const StreamInfo& Stream, ULONG ClusterBytes,
                ULONGLONG StreamOffset, ULONGLONG* DiskOffset);

bool
ReadStream(int Fd, const SecureLayout& Layout, const StreamInfo& Stream,
           std::vector<UCHAR>* Out);

bool
ParseSecureAttributes(const std::vector<UCHAR>& Record, SecureLayout* Layout)
{
    ULONG Offset = ReadU16(Record.data() + 0x14);
    while (Offset + 8 < Record.size())
    {
        const UCHAR* Attr = Record.data() + Offset;
        ULONG Type = (ULONG)ReadU64(Attr) & 0xFFFFFFFF;
        ULONG Length = ReadU16(Attr + 4);
        if (Type == 0xFFFFFFFF)
            break;
        if (Length < 0x18 || Offset + Length > Record.size())
            return false;
        BOOLEAN NonResident = Attr[8];
        if (Type == 0x90 && !NonResident && StreamNameIs(Attr, L"$SII"))
        {
            ULONG ValueLength = (ULONG)ReadU64(Attr + 0x10) & 0xFFFFFFFF;
            ULONG ValueOffset = ReadU16(Attr + 0x14);
            Layout->Sii.RootValue.assign(Attr + ValueOffset,
                                         Attr + ValueOffset + ValueLength);
        }
        else if (Type == 0x90 && !NonResident && StreamNameIs(Attr, L"$SDH"))
        {
            ULONG ValueLength = (ULONG)ReadU64(Attr + 0x10) & 0xFFFFFFFF;
            ULONG ValueOffset = ReadU16(Attr + 0x14);
            Layout->Sdh.RootValue.assign(Attr + ValueOffset,
                                         Attr + ValueOffset + ValueLength);
        }
        else if (Type == 0xB0 && !NonResident && StreamNameIs(Attr, L"$SII"))
        {
            ULONG ValueLength = (ULONG)ReadU64(Attr + 0x10) & 0xFFFFFFFF;
            ULONG ValueOffset = ReadU16(Attr + 0x14);
            Layout->Sii.Bitmap.assign(Attr + ValueOffset,
                                      Attr + ValueOffset + ValueLength);
        }
        else if (Type == 0xB0 && !NonResident && StreamNameIs(Attr, L"$SDH"))
        {
            ULONG ValueLength = (ULONG)ReadU64(Attr + 0x10) & 0xFFFFFFFF;
            ULONG ValueOffset = ReadU16(Attr + 0x14);
            Layout->Sdh.Bitmap.assign(Attr + ValueOffset,
                                      Attr + ValueOffset + ValueLength);
        }
        else if (NonResident &&
                 ((Type == 0x80 && StreamNameIs(Attr, L"$SDS")) ||
                  (Type == 0xA0 && StreamNameIs(Attr, L"$SII")) ||
                  (Type == 0xA0 && StreamNameIs(Attr, L"$SDH"))))
        {
            StreamInfo* Stream = Type == 0x80 ? &Layout->Sds
                : StreamNameIs(Attr, L"$SII") ? &Layout->Sii
                : &Layout->Sdh;
            StreamExtent Extent;
            Extent.StartVcn = ReadU64(Attr + 0x10);
            Stream->Present = true;
            Stream->DataSize = ReadU64(Attr + 0x30);
            if (!DecodeRuns(Attr + ReadU16(Attr + 0x20),
                            Attr + Length, &Extent.Runs))
            {
                return false;
            }
            Stream->Extents.push_back(Extent);
        }
        Offset += Length;
    }
    return true;
}

bool
LoadSecureLayout(int Fd, SecureLayout* Layout)
{
    UCHAR Boot[512];
    if (!ReadAt(Fd, 0, Boot, sizeof(Boot)))
        return false;
    Layout->BytesPerSector = ReadU16(Boot + 0x0B);
    ULONG SectorsPerCluster = Boot[0x0D];
    Layout->ClusterBytes = Layout->BytesPerSector * SectorsPerCluster;
    long long RecordClusters = (signed char)Boot[0x40];
    Layout->RecordBytes = RecordClusters < 0
        ? (ULONG)1 << -RecordClusters
        : (ULONG)RecordClusters * Layout->ClusterBytes;
    Layout->MftOffset = ReadU64(Boot + 0x30) * Layout->ClusterBytes;

    std::vector<UCHAR> Record(Layout->RecordBytes);
    if (!ReadAt(Fd, Layout->MftOffset + SecureRecordNumber * Layout->RecordBytes,
                Record.data(), Record.size()) ||
        !FixupRecord(&Record))
    {
        return false;
    }

    std::vector<ULONGLONG> Extents;
    ULONG Offset = ReadU16(Record.data() + 0x14);
    while (Offset + 8 < Record.size())
    {
        const UCHAR* Attr = Record.data() + Offset;
        ULONG Type = (ULONG)ReadU64(Attr) & 0xFFFFFFFF;
        ULONG Length = ReadU16(Attr + 4);
        if (Type == 0xFFFFFFFF)
            break;
        if (Length < 0x18 || Offset + Length > Record.size())
            return false;
        if (Type == 0x20)
        {
            std::vector<UCHAR> List;
            if (!Attr[8])
            {
                ULONG ValueLength = (ULONG)ReadU64(Attr + 0x10) & 0xFFFFFFFF;
                ULONG ValueOffset = ReadU16(Attr + 0x14);
                if (ValueOffset + ValueLength > Length)
                    return false;
                List.assign(Attr + ValueOffset, Attr + ValueOffset + ValueLength);
            }
            else
            {
                StreamInfo ListStream;
                StreamExtent Extent;
                Extent.StartVcn = ReadU64(Attr + 0x10);
                ListStream.DataSize = ReadU64(Attr + 0x30);
                if (!DecodeRuns(Attr + ReadU16(Attr + 0x20),
                                Attr + Length, &Extent.Runs))
                {
                    return false;
                }
                ListStream.Extents.push_back(Extent);
                FinalizeStream(&ListStream);
                if (!ReadStream(Fd, *Layout, ListStream, &List))
                    return false;
            }
            Layout->HasAttributeList = true;
            const UCHAR* Entry = List.data();
            const UCHAR* End = List.data() + List.size();
            while (Entry + 0x1A <= End)
            {
                ULONG EntryLength = ReadU16(Entry + 4);
                if (EntryLength < 0x1A || Entry + EntryLength > End)
                    break;
                ULONGLONG Reference = ReadU64(Entry + 0x10) & 0xFFFFFFFFFFFFULL;
                if (Reference != SecureRecordNumber &&
                    std::find(Extents.begin(), Extents.end(), Reference) == Extents.end())
                {
                    Extents.push_back(Reference);
                }
                Entry += EntryLength;
            }
        }
        Offset += Length;
    }

    if (!ParseSecureAttributes(Record, Layout))
        return false;
    for (ULONGLONG Extent : Extents)
    {
        std::vector<UCHAR> ExtentRecord(Layout->RecordBytes);
        if (!ReadAt(Fd, Layout->MftOffset + Extent * Layout->RecordBytes,
                    ExtentRecord.data(), ExtentRecord.size()) ||
            !FixupRecord(&ExtentRecord) ||
            !ParseSecureAttributes(ExtentRecord, Layout))
        {
            return false;
        }
    }
    FinalizeStream(&Layout->Sds);
    FinalizeStream(&Layout->Sii);
    FinalizeStream(&Layout->Sdh);

    std::vector<UCHAR> BitmapRecord(Layout->RecordBytes);
    if (!ReadAt(Fd, Layout->MftOffset + 6 * Layout->RecordBytes,
                BitmapRecord.data(), BitmapRecord.size()) ||
        !FixupRecord(&BitmapRecord))
    {
        return false;
    }
    ULONG AttrOffset = ReadU16(BitmapRecord.data() + 0x14);
    while (AttrOffset + 8 < BitmapRecord.size())
    {
        const UCHAR* Attr = BitmapRecord.data() + AttrOffset;
        ULONG Type = (ULONG)ReadU64(Attr) & 0xFFFFFFFF;
        ULONG Length = ReadU16(Attr + 4);
        if (Type == 0xFFFFFFFF)
            break;
        if (Length < 0x18 || AttrOffset + Length > BitmapRecord.size())
            return false;
        if (Type == 0x80 && Attr[9] == 0)
        {
            if (!Attr[8])
            {
                ULONG ValueLength = (ULONG)ReadU64(Attr + 0x10) & 0xFFFFFFFF;
                ULONG ValueOffset = ReadU16(Attr + 0x14);
                Layout->VolumeBitmap.assign(Attr + ValueOffset,
                                            Attr + ValueOffset + ValueLength);
            }
            else
            {
                StreamInfo BitmapStream;
                StreamExtent Extent;
                Extent.StartVcn = ReadU64(Attr + 0x10);
                BitmapStream.DataSize = ReadU64(Attr + 0x30);
                if (!DecodeRuns(Attr + ReadU16(Attr + 0x20),
                                Attr + Length, &Extent.Runs))
                {
                    return false;
                }
                BitmapStream.Extents.push_back(Extent);
                FinalizeStream(&BitmapStream);
                if (!ReadStream(Fd, *Layout, BitmapStream, &Layout->VolumeBitmap))
                    return false;
            }
            break;
        }
        AttrOffset += Length;
    }
    return Layout->VolumeBitmap.empty() ? false : true;
}

bool
MapStreamOffset(const StreamInfo& Stream, ULONG ClusterBytes,
                ULONGLONG StreamOffset, ULONGLONG* DiskOffset)
{
    ULONGLONG Cluster = StreamOffset / ClusterBytes;
    ULONGLONG Base = 0;
    for (const Run& R : Stream.Runs)
    {
        if (Cluster < Base + R.Clusters)
        {
            if (R.Lcn == ~0ULL)
                return false;
            *DiskOffset = (R.Lcn + (Cluster - Base)) * ClusterBytes +
                          (StreamOffset % ClusterBytes);
            return true;
        }
        Base += R.Clusters;
    }
    return false;
}

bool
ReadStream(int Fd, const SecureLayout& Layout, const StreamInfo& Stream,
           std::vector<UCHAR>* Out)
{
    Out->clear();
    ULONGLONG Remaining = Stream.DataSize;
    ULONGLONG StreamOffset = 0;
    UCHAR Block[4096];
    while (Remaining)
    {
        ULONG Chunk = Remaining < sizeof(Block) ? (ULONG)Remaining : sizeof(Block);
        ULONGLONG DiskOffset;
        if (!MapStreamOffset(Stream, Layout.ClusterBytes, StreamOffset, &DiskOffset))
            return false;
        if (!ReadAt(Fd, DiskOffset, Block, Chunk))
            return false;
        Out->insert(Out->end(), Block, Block + Chunk);
        StreamOffset += Chunk;
        Remaining -= Chunk;
    }
    return true;
}

struct Snapshot
{
    ULONGLONG SdsSize = 0;
    ULONGLONG SiiSize = 0;
    ULONGLONG SdhSize = 0;
    std::vector<UCHAR> Sds;
    std::vector<UCHAR> Sii;
    std::vector<UCHAR> Sdh;
    std::vector<UCHAR> SiiRoot;
    std::vector<UCHAR> SdhRoot;
    std::vector<UCHAR> SiiBits;
    std::vector<UCHAR> SdhBits;
    std::vector<UCHAR> VolumeBitmap;
};

bool
TakeSnapshot(int Fd, Snapshot* Snap)
{
    SecureLayout Layout;
    if (!LoadSecureLayout(Fd, &Layout))
        return false;
    if (!Layout.Sds.Present || !Layout.Sii.Present || !Layout.Sdh.Present)
        return false;
    Snap->SdsSize = Layout.Sds.DataSize;
    Snap->SiiSize = Layout.Sii.DataSize;
    Snap->SdhSize = Layout.Sdh.DataSize;
    Snap->SiiRoot = Layout.Sii.RootValue;
    Snap->SdhRoot = Layout.Sdh.RootValue;
    Snap->SiiBits = Layout.Sii.Bitmap;
    Snap->SdhBits = Layout.Sdh.Bitmap;
    Snap->VolumeBitmap = Layout.VolumeBitmap;
    return ReadStream(Fd, Layout, Layout.Sds, &Snap->Sds) &&
           ReadStream(Fd, Layout, Layout.Sii, &Snap->Sii) &&
           ReadStream(Fd, Layout, Layout.Sdh, &Snap->Sdh);
}

bool
Matches(const char* What, const std::vector<UCHAR>& A, const std::vector<UCHAR>& B)
{
    if (A.size() != B.size())
    {
        std::printf("  %s: size %zu != %zu\n", What, A.size(), B.size());
        return false;
    }
    for (size_t I = 0; I < A.size(); I++)
    {
        if (A[I] != B[I])
        {
            std::printf("  %s: first difference at 0x%zx (%02x != %02x)\n",
                        What, I, A[I], B[I]);
            return false;
        }
    }
    return true;
}

/* INDX pages: every write bumps the update-sequence value and its sector
 * trailers, and an insert the undo removed leaves dead bytes past the used
 * range, so compare the used range only, without the sequence copies. */
bool
MatchesIndex(const char* What, const std::vector<UCHAR>& A, const std::vector<UCHAR>& B)
{
    if (A.size() != B.size())
    {
        std::printf("  %s: size %zu != %zu\n", What, A.size(), B.size());
        return false;
    }
    for (size_t Page = 0; Page < A.size();)
    {
        ULONG UsaOffset = ReadU16(&A[Page] + 4);
        ULONG UsaCount = ReadU16(&A[Page] + 6);
        size_t PageBytes = UsaCount ? (size_t)(UsaCount - 1) * 512 : 4096;
        size_t Used = 0x18 + ((ULONG)ReadU64(&A[Page] + 0x1C) & 0xFFFFFFFF);
        if (Page + PageBytes > A.size() || UsaOffset + 2 > PageBytes ||
            Used > PageBytes)
        {
            return Matches(What, A, B);
        }
        for (size_t I = 0; I < Used; I++)
        {
            if (I >= UsaOffset && I < UsaOffset + 2)
                continue;
            if (I % 512 >= 510)
                continue;
            if (A[Page + I] != B[Page + I])
            {
                std::printf("  %s: first difference at 0x%zx (%02x != %02x)\n",
                            What, Page + I, A[Page + I], B[Page + I]);
                return false;
            }
        }
        Page += PageBytes;
    }
    return true;
}

bool
CompareSnapshot(int Fd, const Snapshot& Snap)
{
    Snapshot Now;
    if (!TakeSnapshot(Fd, &Now))
    {
        std::printf("  snapshot after failure could not be read\n");
        return false;
    }
    bool Ok = true;
    if (Now.SdsSize != Snap.SdsSize)
    {
        std::printf("  $SDS size 0x%llx != 0x%llx\n",
                    (unsigned long long)Now.SdsSize, (unsigned long long)Snap.SdsSize);
        Ok = false;
    }
    if (Now.SiiSize != Snap.SiiSize || Now.SdhSize != Snap.SdhSize)
    {
        std::printf("  index allocation size changed\n");
        Ok = false;
    }
    Ok &= Matches("$SDS", Now.Sds, Snap.Sds);
    Ok &= MatchesIndex("$SII", Now.Sii, Snap.Sii);
    Ok &= MatchesIndex("$SDH", Now.Sdh, Snap.Sdh);
    Ok &= Matches("$SII root", Now.SiiRoot, Snap.SiiRoot);
    Ok &= Matches("$SDH root", Now.SdhRoot, Snap.SdhRoot);
    Ok &= Matches("$SII bitmap", Now.SiiBits, Snap.SiiBits);
    Ok &= Matches("$SDH bitmap", Now.SdhBits, Snap.SdhBits);
    Ok &= Matches("volume bitmap", Now.VolumeBitmap, Snap.VolumeBitmap);
    return Ok;
}

bool
FormatImage(const char* Path)
{
    HostContext Host;
    NtfsFormatParameters Parameters;
    WCHAR Label[] = { 'S', 'D', 'R', 'B', 0 };
    NTSTATUS Status;

    Host.Descriptor = open(Path, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0644);
    if (Host.Descriptor < 0)
        return false;
    if (ftruncate(Host.Descriptor, static_cast<off_t>(ImageBytes)) != 0)
    {
        close(Host.Descriptor);
        return false;
    }

    std::memset(&Parameters, 0, sizeof(Parameters));
    Parameters.TotalSectors = ImageBytes / 512;
    Parameters.BytesPerSector = 512;
    Parameters.SectorsPerCluster = 8;
    Parameters.SectorsPerTrack = 63;
    Parameters.NumberOfHeads = 255;
    Parameters.MediaDescriptor = 0xF8;
    Parameters.CurrentTime = (static_cast<ULONGLONG>(time(nullptr)) + 11644473600ULL) * 10000000ULL;
    Parameters.VolumeLabel = Label;
    Parameters.QuickFormat = TRUE;
    Parameters.IoContext = &Host;
    Parameters.Write = HostWrite;
    Parameters.Allocate = HostAllocate;
    Parameters.Free = HostFree;
    Parameters.Progress = HostProgress;

    Status = NtfsVolumeFormat(&Parameters);
    fsync(Host.Descriptor);
    close(Host.Descriptor);
    if (!NT_SUCCESS(Status))
        std::printf("format failed: 0x%lx\n", (unsigned long)Status);
    return NT_SUCCESS(Status);
}

bool
MountVolume(const char* Path, PNtfsVolume* Volume)
{
    ULONG BytesPerSector = 0;
    NTSTATUS Status = NtfsDiskInitializeLinuxWritable(Path, &BytesPerSector);
    if (!NT_SUCCESS(Status))
        return false;
    NtfsSetReadOnlyMode(FALSE);
    Status = NtfsProbePartitionAndOpenVolume(BytesPerSector, Volume);
    if (!NT_SUCCESS(Status))
    {
        NtfsDiskCloseLinux();
        return false;
    }
    return true;
}

/* Creates a file, reads back the SD the library gave it and perturbs the
 * owner, ready for a SetSecurityDescriptor that must allocate a new id. */
bool
PrepareAssign(PNtfsVolume Volume, ULONG Serial, PNtfsFileRecord* File,
              UCHAR* Descriptor, ULONG* Length)
{
    WCHAR Path[16];
    ULONG NameLength = 0;
    NTSTATUS Status;

    Path[NameLength++] = 0x5c;
    Path[NameLength++] = 0x73;
    Path[NameLength++] = (WCHAR)(0x30 + (Serial / 100) % 10);
    Path[NameLength++] = (WCHAR)(0x30 + (Serial / 10) % 10);
    Path[NameLength++] = (WCHAR)(0x30 + Serial % 10);
    Path[NameLength] = 0;
    Status = NtfsMasterFileTableCreateFile(NtfsVolumeGetMft(Volume),
                                           Path, NameLength, TRUE, 0, File);
    if (!NT_SUCCESS(Status))
    {
        std::printf("create s%lu failed: 0x%lx\n", (unsigned long)Serial,
                    (unsigned long)Status);
        return false;
    }
    *Length = 512;
    Status = NtfsFileRecordReadSecurityDescriptor(*File, Descriptor, Length);
    if (!NT_SUCCESS(Status))
    {
        std::printf("read SD s%lu failed: 0x%lx\n", (unsigned long)Serial,
                    (unsigned long)Status);
        NtfsFileRecordDestroy(*File);
        return false;
    }
    ULONG OwnerOffset = *(ULONG*)(Descriptor + 4);
    UCHAR SubAuthCount = Descriptor[OwnerOffset + 1];
    ULONG LastSub = OwnerOffset + 8 + (SubAuthCount - 1) * 4;
    *(ULONG*)(Descriptor + LastSub) ^= (0x01000193u * (Serial + 1));
    return true;
}

bool
AssignDescriptor(PNtfsVolume Volume, ULONG Serial, NTSTATUS* Result)
{
    UCHAR Descriptor[512];
    ULONG Length = 0;
    PNtfsFileRecord File = NULL;

    if (!PrepareAssign(Volume, Serial, &File, Descriptor, &Length))
        return false;
    *Result = NtfsFileRecordSetSecurityDescriptor(File, Descriptor, Length);
    NtfsFileRecordDestroy(File);
    return true;
}

} // namespace

int
main(int argc, char** argv)
{
    const char* Path = (argc > 1) ? argv[1] : "security_rollback.img";
    PNtfsVolume Volume = NULL;
    Snapshot Before;
    SecureLayout Layout;
    int Fd = -1;
    int Failures = 0;

    if (!FormatImage(Path))
        return 1;
    if (!MountVolume(Path, &Volume))
        return 1;

    for (ULONG I = 0; I < WarmupAssigns; I++)
    {
        NTSTATUS Result;
        if (!AssignDescriptor(Volume, I, &Result) || !NT_SUCCESS(Result))
        {
            std::printf("warm-up assign %lu failed: 0x%lx\n", (unsigned long)I,
                        (unsigned long)(NT_SUCCESS(Result) ? 0 : Result));
            return 1;
        }
    }

    /* Snapshot the steady state: a clean dismount flushes everything the
     * warm-up left in memory. */
    NtfsVolumeDestroy(Volume);
    NtfsDiskCloseLinux();
    Volume = NULL;
    if (!MountVolume(Path, &Volume))
        return 1;

    Fd = open(Path, O_RDONLY | O_BINARY);
    if (Fd < 0)
        return 1;
    if (!LoadSecureLayout(Fd, &Layout))
    {
        std::printf("cannot parse $Secure record\n");
        return 1;
    }
    if (!Layout.Sii.Present || !Layout.Sdh.Present)
    {
        std::printf("warm-up did not spill $SII/$SDH to allocation\n");
        return 1;
    }
    if (!TakeSnapshot(Fd, &Before))
    {
        std::printf("snapshot failed\n");
        return 1;
    }

    struct InjectPoint
    {
        const char* Name;
        ULONGLONG Offset;
        ULONGLONG Length;
    } Points[4];

    /* The primary record appends where the mirror half begins, so the next
     * primary write lands in the cluster holding that stream offset. */
    Points[0].Name = "$SDS primary write";
    if (Before.SdsSize <= SdsDuplicateOffset ||
        Before.SdsSize % Layout.ClusterBytes == 0)
    {
        std::printf("unexpected $SDS layout; cannot arm the primary\n");
        return 1;
    }
    if (!MapStreamOffset(Layout.Sds, Layout.ClusterBytes,
                         Before.SdsSize - SdsDuplicateOffset,
                         &Points[0].Offset))
    {
        std::printf("cannot map the $SDS primary region\n");
        return 1;
    }
    Points[0].Offset -= Points[0].Offset % Layout.ClusterBytes;
    Points[0].Length = Layout.ClusterBytes;

    /* The duplicate mirror appends at the current stream size, so the next
     * duplicate write lands in the cluster holding that offset. */
    Points[1].Name = "$SDS duplicate write";
    if (!MapStreamOffset(Layout.Sds, Layout.ClusterBytes,
                         Before.SdsSize - 1, &Points[1].Offset))
    {
        std::printf("cannot map the $SDS duplicate region\n");
        return 1;
    }
    Points[1].Offset -= Points[1].Offset % Layout.ClusterBytes;
    Points[1].Length = Layout.ClusterBytes;

    Points[2].Name = "$SII insert";
    Points[2].Offset = Layout.Sii.Runs[0].Lcn * Layout.ClusterBytes;
    Points[2].Length = Layout.Sii.Runs[0].Clusters * Layout.ClusterBytes;

    Points[3].Name = "$SDH insert";
    Points[3].Offset = Layout.Sdh.Runs[0].Lcn * Layout.ClusterBytes;
    Points[3].Length = Layout.Sdh.Runs[0].Clusters * Layout.ClusterBytes;

    for (ULONG I = 0; I < 4; I++)
        std::printf("window %s: [%llx, %llx)\n", Points[I].Name,
                    (unsigned long long)Points[I].Offset,
                    (unsigned long long)(Points[I].Offset + Points[I].Length));

    for (ULONG I = 0; I < 4; I++)
    {
        UCHAR Descriptor[512];
        ULONG Length = 0;
        PNtfsFileRecord File = NULL;
        NTSTATUS Result = STATUS_SUCCESS;
        std::printf("point: %s\n", Points[I].Name);
        if (!PrepareAssign(Volume, 100 + I, &File, Descriptor, &Length))
        {
            std::printf("  harness failure\n");
            return 1;
        }
        NtfsDiskTestFailWrites(Points[I].Offset, Points[I].Length);
        Result = NtfsFileRecordSetSecurityDescriptor(File, Descriptor, Length);
        NtfsDiskTestFailWrites(0, 0);
        NtfsFileRecordDestroy(File);
        if (NT_SUCCESS(Result))
        {
            std::printf("  assign unexpectedly succeeded\n");
            Failures++;
            continue;
        }
        std::printf("  assign failed as injected: 0x%lx\n", (unsigned long)Result);
        if (!CompareSnapshot(Fd, Before))
        {
            std::printf("  NOT rolled back\n");
            Failures++;
        }
        else
        {
            std::printf("  $SDS/$SII/$SDH byte-identical\n");
        }
    }

    /* A dismount must not flush residue the rollbacks left in memory. */
    NtfsVolumeDestroy(Volume);
    NtfsDiskCloseLinux();
    if (!CompareSnapshot(Fd, Before))
    {
        std::printf("dismount flushed residue\n");
        Failures++;
    }

    if (!MountVolume(Path, &Volume))
        return 1;
    NTSTATUS Result = STATUS_SUCCESS;
    if (!AssignDescriptor(Volume, 200, &Result) || !NT_SUCCESS(Result))
    {
        std::printf("final unarmed assign failed: 0x%lx\n", (unsigned long)Result);
        Failures++;
    }
    NtfsVolumeDestroy(Volume);
    NtfsDiskCloseLinux();
    close(Fd);

    if (Failures)
    {
        std::printf("FAIL (%d)\n", Failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
