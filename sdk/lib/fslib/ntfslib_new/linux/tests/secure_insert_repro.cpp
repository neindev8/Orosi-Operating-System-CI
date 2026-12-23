/*
 * PROJECT:     LiberNT NTFS library
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 * PURPOSE:     DIAGNOSTIC (row 5): reproduce the $Secure insert that corrupts
 *              $SII/$SDH when a new file gets a security descriptor that is not
 *              already in $Secure. Formats (or opens) a volume, creates files,
 *              sets novel SDs, and reports every status.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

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
        {
            perror("pwrite");
            return (NTSTATUS)0xC0000001;
        }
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

bool
FormatImage(const char* Path, ULONG BytesPerSector, ULONG SectorsPerCluster)
{
    const ULONGLONG SizeBytes = 32ULL * 1024 * 1024;
    HostContext Host;
    NtfsFormatParameters Parameters;
    WCHAR Label[] = { 'S', 'E', 'C', 'R', 'E', 'P', 'R', 'O', 0 };
    NTSTATUS Status;

    Host.Descriptor = open(Path, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0644);
    if (Host.Descriptor < 0)
    {
        perror("open");
        return false;
    }
    if (ftruncate(Host.Descriptor, static_cast<off_t>(SizeBytes)) != 0)
    {
        perror("ftruncate");
        close(Host.Descriptor);
        return false;
    }

    std::memset(&Parameters, 0, sizeof(Parameters));
    Parameters.TotalSectors = SizeBytes / BytesPerSector;
    Parameters.BytesPerSector = BytesPerSector;
    Parameters.SectorsPerCluster = SectorsPerCluster;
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
    std::printf("format: 0x%lx\n", (unsigned long)Status);
    return NT_SUCCESS(Status);
}

bool
Run(const char* Path, ULONG Iterations)
{
    PNtfsVolume Volume = NULL;
    ULONG BytesPerSector = 0;
    UCHAR ReadBack[512];
    NTSTATUS Status;
    bool Ok = false;

    Status = NtfsDiskInitializeLinuxWritable(Path, &BytesPerSector);
    std::printf("disk init: 0x%lx (bps=%lu)\n", (unsigned long)Status, (unsigned long)BytesPerSector);
    if (!NT_SUCCESS(Status))
        return false;
    NtfsSetReadOnlyMode(FALSE);
    Status = NtfsProbePartitionAndOpenVolume(BytesPerSector, &Volume);
    std::printf("open volume: 0x%lx (IsReadOnly=%d)\n", (unsigned long)Status,
                Volume ? (int)NtfsVolumeIsReadOnly(Volume) : -1);
    if (!NT_SUCCESS(Status))
        goto Out;

    for (ULONG Iter = 0; Iter < Iterations; Iter++)
    {
        WCHAR DirPath[8];
        ULONG NameLength = 0;
        PNtfsFileRecord File = NULL;
        ULONG ReadBackLength = sizeof(ReadBack);

        DirPath[NameLength++] = 0x5c;
        DirPath[NameLength++] = 0x7a;
        DirPath[NameLength++] = (WCHAR)(0x30 + (Iter / 10) % 10);
        DirPath[NameLength++] = (WCHAR)(0x30 + Iter % 10);
        DirPath[NameLength] = 0;

        Status = NtfsMasterFileTableCreateFile(NtfsVolumeGetMft(Volume),
                                               DirPath, NameLength, TRUE, 0, &File);
        if (!NT_SUCCESS(Status))
        {
            std::printf("create #%lu failed: 0x%lx\n", (unsigned long)Iter, (unsigned long)Status);
            goto Out;
        }

        Status = NtfsFileRecordReadSecurityDescriptor(File, ReadBack, &ReadBackLength);
        if (!NT_SUCCESS(Status))
        {
            std::printf("read SD #%lu failed: 0x%lx\n", (unsigned long)Iter, (unsigned long)Status);
            NtfsFileRecordDestroy(File);
            goto Out;
        }
        {
            ULONG OwnerOff = *(ULONG*)(ReadBack + 4);
            UCHAR SubAuthCount = ReadBack[OwnerOff + 1];
            ULONG LastSub = OwnerOff + 8 + (SubAuthCount - 1) * 4;
            *(ULONG*)(ReadBack + LastSub) ^= (0x11111111u * (Iter + 1));
        }
        Status = NtfsFileRecordSetSecurityDescriptor(File, ReadBack, ReadBackLength);
        std::printf("SetSD #%lu: 0x%lx\n", (unsigned long)Iter, (unsigned long)Status);
        NtfsFileRecordDestroy(File);
        if (!NT_SUCCESS(Status))
            goto Out;
    }
    Ok = true;

Out:
    if (Volume)
        NtfsVolumeDestroy(Volume);
    NtfsDiskCloseLinux();
    return Ok;
}

} // namespace

int
main(int argc, char** argv)
{
    const char* Path = (argc > 1) ? argv[1] : "secure_insert_repro.img";
    ULONG BytesPerSector = (argc > 2) ? (ULONG)strtoul(argv[2], nullptr, 10) : 512;
    bool NoFormat = (argc > 3) && std::strcmp(argv[3], "noformat") == 0;
    ULONG SectorsPerCluster = (argc > 4) ? (ULONG)strtoul(argv[4], nullptr, 10) : 8;
    ULONG Iterations = (argc > 5) ? (ULONG)strtoul(argv[5], nullptr, 10) : 1;

    if (!NoFormat && !FormatImage(Path, BytesPerSector, SectorsPerCluster))
        return 1;
    if (!Run(Path, Iterations))
        return 1;
    std::printf("done\n");
    return 0;
}
