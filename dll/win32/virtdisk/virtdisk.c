/*
 * PROJECT:     Orosi virtual disk API
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     OpenVirtualDisk, AttachVirtualDisk, DetachVirtualDisk for ISO images
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <windows.h>
#include <winerror.h>
#include <virtdisk.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <ntddstor.h>
#include <reactos/isohba.h>

#define ISO_SECTOR      2048
#define ISO_VD_FIRST    16
#define ISO_VD_LAST     31
#define ATTACH_KNOWN    (ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY | ATTACH_VIRTUAL_DISK_FLAG_NO_DRIVE_LETTER | \
                         ATTACH_VIRTUAL_DISK_FLAG_PERMANENT_LIFETIME | ATTACH_VIRTUAL_DISK_FLAG_NO_LOCAL_HOST)

typedef struct _VDISK
{
    struct _VDISK *Next;
    HANDLE File;
    ULONG DeviceId;
    ULONG Access;
    LONG Unit;                  /* CD-ROM number once attached, -1 before */
} VDISK;

static SRWLOCK g_Lock = SRWLOCK_INIT;
static VDISK *g_List;

/* One request to the control device of the virtual DVD-ROM adapter. */
static DWORD AdapterCall(ISOHBA_REQUEST *Req)
{
    DWORD bytes;
    HANDLE dev = CreateFileW(ISOHBA_WIN32_NAME, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, 0, NULL);

    if (dev == INVALID_HANDLE_VALUE)
        return ERROR_VIRTDISK_PROVIDER_NOT_FOUND;
    if (!DeviceIoControl(dev, IOCTL_ISOHBA_REQUEST, Req, sizeof(*Req), Req, sizeof(*Req), &bytes, NULL))
    {
        DWORD err = GetLastError();
        CloseHandle(dev);
        return err;
    }
    CloseHandle(dev);
    return ERROR_SUCCESS;
}

/* The CD-ROM that the adapter created: our target and LUN, vendor Msft, a file-backed virtual bus. */
static LONG FindUnit(void)
{
    LONG unit;

    for (unit = 0; unit < 64; unit++)
    {
        WCHAR name[32];
        SCSI_ADDRESS addr;
        STORAGE_PROPERTY_QUERY query;
        BYTE prop[512];
        DWORD bytes;
        HANDLE h;
        BOOL ok;
        STORAGE_DEVICE_DESCRIPTOR *desc = (STORAGE_DEVICE_DESCRIPTOR *)prop;

        wsprintfW(name, L"\\\\.\\CDROM%ld", unit);
        h = CreateFileW(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        ZeroMemory(&query, sizeof(query));
        query.PropertyId = StorageDeviceProperty;
        query.QueryType = PropertyStandardQuery;
        ok = DeviceIoControl(h, IOCTL_SCSI_GET_ADDRESS, NULL, 0, &addr, sizeof(addr), &bytes, NULL) &&
             addr.TargetId == ISOHBA_TARGET && addr.Lun == ISOHBA_LUN &&
             DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), prop, sizeof(prop), &bytes, NULL) &&
             desc->BusType == BusTypeFileBackedVirtual;
        CloseHandle(h);
        if (ok)
            return unit;
    }
    return -1;
}

static DWORD BackendAttach(VDISK *Disk, ULONG Flags)
{
    ISOHBA_REQUEST req;
    WCHAR full[MAX_PATH + 8]; /* paths over ISOHBA_PATH_MAX are refused */
    DWORD err, n, i;

    UNREFERENCED_PARAMETER(Flags);
    n = GetFinalPathNameByHandleW(Disk->File, full, ARRAYSIZE(full), VOLUME_NAME_NT);
    if (!n || n >= ARRAYSIZE(full))
        return ERROR_PATH_NOT_FOUND;
    ZeroMemory(&req, sizeof(req));
    req.Command = ISOHBA_CMD_ATTACH;
    req.Flags = 1;
    lstrcpynW(req.Path, full, ARRAYSIZE(req.Path));
    err = AdapterCall(&req);
    if (err == ERROR_VIRTDISK_PROVIDER_NOT_FOUND)
        return err;
    if (err)
        return err;
    /* The CD-ROM appears when the bus change is processed. */
    for (i = 0; i < 100; i++)
    {
        Disk->Unit = FindUnit();
        if (Disk->Unit >= 0)
            return ERROR_SUCCESS;
        Sleep(100);
    }
    /* Do not leave an attached disc that no handle owns. */
    ZeroMemory(&req, sizeof(req));
    req.Command = ISOHBA_CMD_DETACH;
    AdapterCall(&req);
    return ERROR_TIMEOUT;
}

static DWORD BackendDetach(VDISK *Disk)
{
    ISOHBA_REQUEST req;
    DWORD err;

    ZeroMemory(&req, sizeof(req));
    req.Command = ISOHBA_CMD_DETACH;
    err = AdapterCall(&req);
    if (err == ERROR_VIRTDISK_PROVIDER_NOT_FOUND)
        err = ERROR_NOT_READY;      /* no adapter: nothing is attached */
    if (!err || err == ERROR_NOT_READY)
        Disk->Unit = -1;
    return err;
}

/* Handles are plain file handles and CloseHandle is not seen here: an entry outlives its handle,
   and a reused value is taken for the old disk until the next open. A device handle removes both. */
static VDISK *Lookup(HANDLE Handle, BOOL Remove)
{
    VDISK **link, *disk;

    for (link = &g_List; (disk = *link) != NULL; link = &disk->Next)
    {
        if (disk->File == Handle)
        {
            if (Remove)
                *link = disk->Next;
            return disk;
        }
    }
    return NULL;
}

static BOOL HasExtension(PCWSTR Path, PCWSTR Ext)
{
    SIZE_T len = lstrlenW(Path), elen = lstrlenW(Ext);

    return len > elen && !lstrcmpiW(Path + len - elen, Ext);
}

static BOOL ReadAt(HANDLE File, ULONGLONG Offset, PVOID Buffer, DWORD Size)
{
    LARGE_INTEGER pos;
    DWORD got;

    pos.QuadPart = Offset;
    return SetFilePointerEx(File, pos, NULL, FILE_BEGIN) && ReadFile(File, Buffer, Size, &got, NULL) && got == Size;
}

/* An ISO 9660 or UDF image carries a recognition descriptor in its first sixteen sectors after the system area. */
static BOOL LooksLikeIso(HANDLE File)
{
    BYTE id[5];
    ULONG sector;

    for (sector = ISO_VD_FIRST; sector <= ISO_VD_LAST; sector++)
    {
        if (!ReadAt(File, (ULONGLONG)sector * ISO_SECTOR + 1, id, sizeof(id)))
            return FALSE;
        if (!memcmp(id, "CD001", 5) || !memcmp(id, "BEA01", 5))
            return TRUE;
    }
    return FALSE;
}

static BOOL LooksLikeVhd(HANDLE File)
{
    BYTE id[8];

    return ReadAt(File, 0, id, sizeof(id)) && (!memcmp(id, "conectix", 8) || !memcmp(id, "vhdxfile", 8));
}

DWORD WINAPI OpenVirtualDisk(PVIRTUAL_STORAGE_TYPE Type, PCWSTR Path, VIRTUAL_DISK_ACCESS_MASK Access,
                             OPEN_VIRTUAL_DISK_FLAG Flags, POPEN_VIRTUAL_DISK_PARAMETERS Params, PHANDLE Handle)
{
    ULONG dev;
    HANDLE file;
    VDISK *disk, *stale;
    DWORD err;

    if (!Type || !Path || !Handle)
        return ERROR_INVALID_PARAMETER;
    UNREFERENCED_PARAMETER(Flags);
    *Handle = NULL;
    if (Params && Params->Version > OPEN_VIRTUAL_DISK_VERSION_2)
        return ERROR_INVALID_PARAMETER;

    dev = Type->DeviceId;
    if (dev == VIRTUAL_STORAGE_TYPE_DEVICE_UNKNOWN)
    {
        /* The type comes from the extension; a raw .img needs the caller to name it. */
        if (HasExtension(Path, L".iso"))
            dev = VIRTUAL_STORAGE_TYPE_DEVICE_ISO;
        else if (HasExtension(Path, L".vhd"))
            dev = VIRTUAL_STORAGE_TYPE_DEVICE_VHD;
        else if (HasExtension(Path, L".vhdx"))
            dev = VIRTUAL_STORAGE_TYPE_DEVICE_VHDX;
        else
            return ERROR_VIRTDISK_PROVIDER_NOT_FOUND;
    }
    if (dev > VIRTUAL_STORAGE_TYPE_DEVICE_VHDX)
        return ERROR_VIRTDISK_PROVIDER_NOT_FOUND;

    file = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return GetLastError();

    if (dev != VIRTUAL_STORAGE_TYPE_DEVICE_ISO)
    {
        /* Only ISO is mountable here: a real VHD is unsupported, anything else is corrupt as for Windows. */
        err = LooksLikeVhd(file) ? ERROR_NOT_SUPPORTED : ERROR_FILE_CORRUPT;
        CloseHandle(file);
        return err;
    }
    if (!LooksLikeIso(file))
    {
        CloseHandle(file);
        return ERROR_FILE_CORRUPT;
    }

    disk = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*disk));
    if (!disk)
    {
        err = ERROR_NOT_ENOUGH_MEMORY;
        CloseHandle(file);
        return err;
    }
    disk->File = file;
    disk->DeviceId = dev;
    disk->Access = Access;
    disk->Unit = -1;

    AcquireSRWLockExclusive(&g_Lock);
    stale = Lookup(file, TRUE);
    if (stale)
        HeapFree(GetProcessHeap(), 0, stale);
    disk->Next = g_List;
    g_List = disk;
    ReleaseSRWLockExclusive(&g_Lock);

    *Handle = file;
    return ERROR_SUCCESS;
}

DWORD WINAPI AttachVirtualDisk(HANDLE Handle, PSECURITY_DESCRIPTOR Sd, ATTACH_VIRTUAL_DISK_FLAG Flags,
                               ULONG ProviderFlags, PATTACH_VIRTUAL_DISK_PARAMETERS Params, LPOVERLAPPED Overlapped)
{
    VDISK *disk;
    DWORD err;

    UNREFERENCED_PARAMETER(Sd);
    UNREFERENCED_PARAMETER(ProviderFlags);
    UNREFERENCED_PARAMETER(Params);
    UNREFERENCED_PARAMETER(Overlapped);

    if (Flags & ~ATTACH_KNOWN)
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&g_Lock);
    disk = Lookup(Handle, FALSE);
    if (!disk)
        err = ERROR_INVALID_HANDLE;
    else if (!(disk->Access & VIRTUAL_DISK_ACCESS_ATTACH_RO) || !(Flags & ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY))
        err = ERROR_ACCESS_DENIED;      /* an ISO is read-only: Windows refuses a read-write attach */
    else
        err = BackendAttach(disk, Flags);
    ReleaseSRWLockExclusive(&g_Lock);
    return err;
}

DWORD WINAPI DetachVirtualDisk(HANDLE Handle, DETACH_VIRTUAL_DISK_FLAG Flags, ULONG ProviderFlags)
{
    VDISK *disk;
    DWORD err;

    UNREFERENCED_PARAMETER(ProviderFlags);
    if (Flags != DETACH_VIRTUAL_DISK_FLAG_NONE)
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&g_Lock);
    disk = Lookup(Handle, FALSE);
    if (!disk)
        err = ERROR_INVALID_HANDLE;
    else if (!(disk->Access & VIRTUAL_DISK_ACCESS_DETACH))
        err = ERROR_ACCESS_DENIED;
    else
        err = BackendDetach(disk);
    ReleaseSRWLockExclusive(&g_Lock);
    return err;
}

DWORD WINAPI GetVirtualDiskPhysicalPath(HANDLE Handle, PULONG Size, PWSTR Path)
{
    VDISK *disk;
    WCHAR text[32];
    ULONG need;
    DWORD err = ERROR_SUCCESS;

    if (!Size || (*Size && !Path))
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockShared(&g_Lock);
    disk = Lookup(Handle, FALSE);
    if (!disk)
        err = ERROR_INVALID_HANDLE;
    else if (disk->Unit < 0)
        err = ERROR_DEV_NOT_EXIST;
    else
    {
        PWSTR end;
        WCHAR digits[12];
        int n = 0;
        ULONG unit = disk->Unit;

        lstrcpyW(text, L"\\\\.\\CDROM");
        do
            digits[n++] = L'0' + unit % 10;
        while (unit /= 10);
        for (end = text + lstrlenW(text); n; )
            *end++ = digits[--n];
        *end = UNICODE_NULL;
        need = (lstrlenW(text) + 1) * sizeof(WCHAR);
        if (*Size < need)
            err = ERROR_INSUFFICIENT_BUFFER;
        else
            lstrcpyW(Path, text);
        *Size = need;
    }
    ReleaseSRWLockShared(&g_Lock);
    return err;
}
