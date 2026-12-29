/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests the ISO paths of the virtdisk API against the Windows 11 measurement
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <initguid.h>
#include <virtdisk.h>
#include <stdio.h>
#include <winioctl.h>
#include <reactos/isohba.h>

#define ISO_SECTOR 2048
#define ISO_SECTORS 22

typedef DWORD (WINAPI *OPEN_FN)(PVIRTUAL_STORAGE_TYPE, PCWSTR, VIRTUAL_DISK_ACCESS_MASK, OPEN_VIRTUAL_DISK_FLAG, POPEN_VIRTUAL_DISK_PARAMETERS, PHANDLE);
typedef DWORD (WINAPI *ATTACH_FN)(HANDLE, PSECURITY_DESCRIPTOR, ATTACH_VIRTUAL_DISK_FLAG, ULONG, PATTACH_VIRTUAL_DISK_PARAMETERS, LPOVERLAPPED);
typedef DWORD (WINAPI *DETACH_FN)(HANDLE, DETACH_VIRTUAL_DISK_FLAG, ULONG);
typedef DWORD (WINAPI *PATH_FN)(HANDLE, PULONG, PWSTR);

static OPEN_FN pOpen;
static ATTACH_FN pAttach;
static DETACH_FN pDetach;
static PATH_FN pPath;

static void put_both32(BYTE *p, ULONG v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
    p[4] = v >> 24; p[5] = v >> 16; p[6] = v >> 8; p[7] = v;
}

static void put_both16(BYTE *p, USHORT v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 8; p[3] = v;
}

static BYTE *dir_record(BYTE *p, ULONG extent, ULONG size, BYTE flags, const char *name, BYTE namelen)
{
    p[0] = 33 + namelen + !(namelen & 1);
    put_both32(p + 2, extent);
    put_both32(p + 10, size);
    p[18] = 126; p[19] = 1; p[20] = 1;
    p[25] = flags;
    put_both16(p + 28, 1);
    p[32] = namelen;
    memcpy(p + 33, name, namelen);
    return p + p[0];
}

/* A small ISO 9660 image: PVD, terminator, root directory, HELLO.TXT. */
static void make_iso(BYTE *img)
{
    BYTE *pvd = img + 16 * ISO_SECTOR, *dir = img + 18 * ISO_SECTOR, *p;
    static const char text[] = "hello iso\r\n";

    memset(img, 0, ISO_SECTORS * ISO_SECTOR);
    pvd[0] = 1; memcpy(pvd + 1, "CD001", 5); pvd[6] = 1;
    memset(pvd + 8, ' ', 64); memcpy(pvd + 40, "TESTISO", 7);
    put_both32(pvd + 80, ISO_SECTORS);
    put_both16(pvd + 120, 1); put_both16(pvd + 124, 1); put_both16(pvd + 128, ISO_SECTOR);
    put_both32(pvd + 132, 10);
    pvd[140] = 20; pvd[151] = 21;
    dir_record(pvd + 156, 18, ISO_SECTOR, 2, "\0", 1);
    memset(pvd + 190, ' ', 623 + 128 * 0);
    memcpy(pvd + 813, "2026010100000000", 16); memcpy(pvd + 830, "2026010100000000", 16);
    memcpy(pvd + 847, "0000000000000000", 16); memcpy(pvd + 864, "0000000000000000", 16);
    pvd[881] = 1;
    img[17 * ISO_SECTOR] = 255; memcpy(img + 17 * ISO_SECTOR + 1, "CD001", 5); img[17 * ISO_SECTOR + 6] = 1;
    p = dir_record(dir, 18, ISO_SECTOR, 2, "\0", 1);
    p = dir_record(p, 18, ISO_SECTOR, 2, "\1", 1);
    dir_record(p, 19, sizeof(text) - 1, 0, "HELLO.TXT;1", 11);
    memcpy(img + 19 * ISO_SECTOR, text, sizeof(text) - 1);
    /* little- and big-endian path tables: the root entry only */
    img[20 * ISO_SECTOR] = 1; img[20 * ISO_SECTOR + 2] = 18; img[20 * ISO_SECTOR + 6] = 1;
    img[21 * ISO_SECTOR] = 1; img[21 * ISO_SECTOR + 5] = 18; img[21 * ISO_SECTOR + 7] = 1;
}

static BOOL write_file(const WCHAR *path, const BYTE *data, DWORD size)
{
    DWORD n;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    WriteFile(h, data, size, &n, NULL);
    CloseHandle(h);
    return n == size;
}

static DWORD open_disk(const WCHAR *path, ULONG dev, VIRTUAL_DISK_ACCESS_MASK access, HANDLE *h)
{
    VIRTUAL_STORAGE_TYPE type;
    OPEN_VIRTUAL_DISK_PARAMETERS params;

    type.DeviceId = dev;
    type.VendorId = dev ? VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT : VIRTUAL_STORAGE_TYPE_VENDOR_UNKNOWN;
    memset(&params, 0, sizeof(params));
    params.Version = OPEN_VIRTUAL_DISK_VERSION_1;
    *h = NULL;
    return pOpen(&type, path, access, OPEN_VIRTUAL_DISK_FLAG_NONE, &params, h);
}

static DWORD attach_disk(HANDLE h, ATTACH_VIRTUAL_DISK_FLAG flags)
{
    ATTACH_VIRTUAL_DISK_PARAMETERS params;

    memset(&params, 0, sizeof(params));
    params.Version = ATTACH_VIRTUAL_DISK_VERSION_1;
    return pAttach(h, NULL, flags, 0, &params, NULL);
}

static void test_open(const WCHAR *iso, const WCHAR *img, const WCHAR *bad)
{
    HANDLE h, ex;
    DWORD ret;

    ret = open_disk(iso, VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_SUCCESS, "iso as ISO: %lu\n", ret);
    if (!ret) CloseHandle(h);

    ret = open_disk(iso, VIRTUAL_STORAGE_TYPE_DEVICE_UNKNOWN, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_SUCCESS, "iso with unknown type is picked by extension: %lu\n", ret);
    if (!ret) CloseHandle(h);

    ret = open_disk(img, VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_SUCCESS, "img as ISO: %lu\n", ret);
    if (!ret) CloseHandle(h);

    ret = open_disk(img, VIRTUAL_STORAGE_TYPE_DEVICE_UNKNOWN, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_VIRTDISK_PROVIDER_NOT_FOUND, "img with unknown type: %lx\n", ret);
    ok(h == NULL, "handle %p\n", h);

    ret = open_disk(bad, VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_FILE_CORRUPT, "corrupt iso: %lu\n", ret);

    ret = open_disk(iso, VIRTUAL_STORAGE_TYPE_DEVICE_VHD, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_FILE_CORRUPT, "iso as VHD: %lu\n", ret);

    ex = CreateFileW(iso, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(ex != INVALID_HANDLE_VALUE, "exclusive open: %lu\n", GetLastError());
    ret = open_disk(iso, VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_SHARING_VIOLATION, "iso in use: %lu\n", ret);
    if (ex != INVALID_HANDLE_VALUE) CloseHandle(ex);

    {
        VIRTUAL_STORAGE_TYPE type;
        OPEN_VIRTUAL_DISK_PARAMETERS params;

        type.DeviceId = VIRTUAL_STORAGE_TYPE_DEVICE_ISO;
        type.VendorId = VIRTUAL_STORAGE_TYPE_VENDOR_UNKNOWN;
        memset(&params, 0, sizeof(params));
        params.Version = OPEN_VIRTUAL_DISK_VERSION_1;
        ret = pOpen(&type, iso, VIRTUAL_DISK_ACCESS_READ, OPEN_VIRTUAL_DISK_FLAG_NONE, &params, &h);
        ok(ret == ERROR_SUCCESS, "unknown vendor is not checked for an ISO: %lu\n", ret);
        if (!ret) CloseHandle(h);

        type.VendorId = VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT;
        params.Version = 99;
        ret = pOpen(&type, iso, VIRTUAL_DISK_ACCESS_READ, OPEN_VIRTUAL_DISK_FLAG_NONE, &params, &h);
        ok(ret == ERROR_INVALID_PARAMETER, "bad parameters version: %lu\n", ret);

        ret = pOpen(&type, iso, VIRTUAL_DISK_ACCESS_READ, OPEN_VIRTUAL_DISK_FLAG_NONE, NULL, &h);
        ok(ret == ERROR_SUCCESS, "NULL parameters: %lu\n", ret);
        if (!ret) CloseHandle(h);
    }

    ret = open_disk(L"C:\\no\\such\\file.iso", VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_READ, &h);
    ok(ret == ERROR_PATH_NOT_FOUND || ret == ERROR_FILE_NOT_FOUND, "missing file: %lu\n", ret);
}

/* A power-down and power-up of the adapter must not unmount the image: it is still readable afterwards. */
static void test_power_cycle(const WCHAR *phys)
{
    HANDLE adapter = CreateFileW(ISOHBA_WIN32_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE dev;
    ISOHBA_REQUEST req;
    BYTE *buf = VirtualAlloc(NULL, 4 * ISO_SECTOR, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD bytes;

    ok(adapter != INVALID_HANDLE_VALUE, "open the adapter: %lu\n", GetLastError());
    if (adapter == INVALID_HANDLE_VALUE)
        return;
    dev = CreateFileW(phys, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    ok(dev != INVALID_HANDLE_VALUE, "open %ls before the cycle: %lu\n", phys, GetLastError());
    if (dev != INVALID_HANDLE_VALUE)
    {
        SetFilePointer(dev, 16 * ISO_SECTOR, NULL, FILE_BEGIN);
        ok(ReadFile(dev, buf, ISO_SECTOR, &bytes, NULL) && bytes == ISO_SECTOR, "read before the cycle: %lu\n", GetLastError());
        CloseHandle(dev);
    }
    ZeroMemory(&req, sizeof(req));
    req.Command = ISOHBA_CMD_CYCLE;
    ok(DeviceIoControl(adapter, IOCTL_ISOHBA_REQUEST, &req, sizeof(req), &req, sizeof(req), &bytes, NULL),
       "adapter power cycle: %lu\n", GetLastError());
    CloseHandle(adapter);

    dev = CreateFileW(phys, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    ok(dev != INVALID_HANDLE_VALUE, "open %ls after the cycle: %lu\n", phys, GetLastError());
    if (dev == INVALID_HANDLE_VALUE)
        return;
    ok(DeviceIoControl(dev, IOCTL_STORAGE_CHECK_VERIFY, NULL, 0, NULL, 0, &bytes, NULL),
       "media after the cycle: %lu\n", GetLastError());
    SetFilePointer(dev, 16 * ISO_SECTOR, NULL, FILE_BEGIN);
    ok(ReadFile(dev, buf, ISO_SECTOR, &bytes, NULL) && bytes == ISO_SECTOR, "read after the cycle: %lu\n", GetLastError());
    CloseHandle(dev);
}

static void test_eject(const WCHAR *phys)
{
    HANDLE dev = CreateFileW(phys, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD bytes;

    ok(dev != INVALID_HANDLE_VALUE, "open %ls: %lu\n", phys, GetLastError());
    if (dev == INVALID_HANDLE_VALUE)
        return;
    ok(DeviceIoControl(dev, IOCTL_STORAGE_CHECK_VERIFY, NULL, 0, NULL, 0, &bytes, NULL), "check verify: %lu\n", GetLastError());
    /* Windows keeps the device after an eject; the media is gone */
    ok(DeviceIoControl(dev, IOCTL_STORAGE_EJECT_MEDIA, NULL, 0, NULL, 0, &bytes, NULL), "eject: %lu\n", GetLastError());
    ok(!DeviceIoControl(dev, IOCTL_STORAGE_CHECK_VERIFY, NULL, 0, NULL, 0, &bytes, NULL) &&
       GetLastError() == ERROR_NOT_READY, "check verify after eject: %lu\n", GetLastError());
    CloseHandle(dev);
}

static void test_attach(const WCHAR *iso)
{
    HANDLE h;
    DWORD ret;
    WCHAR phys[MAX_PATH];
    ULONG size = sizeof(phys);

    ret = open_disk(iso, VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_READ, &h);
    if (ret)
    {
        skip("open failed: %lu\n", ret);
        return;
    }
    ret = pPath(h, &size, phys);
    ok(ret == ERROR_DEV_NOT_EXIST, "physical path of an unattached image: %lu\n", ret);
    ret = attach_disk(h, ATTACH_VIRTUAL_DISK_FLAG_NONE);
    ok(ret == ERROR_ACCESS_DENIED, "attach without READ_ONLY: %lu\n", ret);
    ret = attach_disk(h, ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY | ATTACH_VIRTUAL_DISK_FLAG_PERMANENT_LIFETIME);
    if (ret)
    {
        skip("the kernel side (virtual DVD-ROM device) is missing: %lu\n", ret);
        CloseHandle(h);
        return;
    }
    size = sizeof(phys);
    ret = pPath(h, &size, phys);
    ok(ret == ERROR_SUCCESS, "physical path: %lu\n", ret);
    ok(!wcsncmp(phys, L"\\\\.\\CDROM", 9), "path %ls\n", phys);
    CloseHandle(h);
    test_power_cycle(phys);
    test_eject(phys);

    ret = open_disk(iso, VIRTUAL_STORAGE_TYPE_DEVICE_ISO, VIRTUAL_DISK_ACCESS_DETACH, &h);
    ok(ret == ERROR_SUCCESS, "reopen to detach: %lu\n", ret);
    if (!ret)
    {
        /* a permanent attach outlives its handle; detaching it succeeds, a second detach finds nothing */
        ret = pDetach(h, DETACH_VIRTUAL_DISK_FLAG_NONE, 0);
        ok(ret == ERROR_SUCCESS, "detach: %lu\n", ret);
        ret = pDetach(h, DETACH_VIRTUAL_DISK_FLAG_NONE, 0);
        ok(ret == ERROR_NOT_READY, "detach of an unattached image: %lu\n", ret);
        CloseHandle(h);
    }
}

static void test_adapter_access(void)
{
    HANDLE tok = NULL, rtok = NULL, imp = NULL, dev;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(sid), err;
    SID_AND_ATTRIBUTES disable;

    /* the adapter control device is for administrators; a token without them must be refused */
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &tok) ||
        !CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, sid, &size))
    {
        skip("token setup failed: %lu\n", GetLastError());
        return;
    }
    disable.Sid = sid;
    disable.Attributes = 0;
    if (!CreateRestrictedToken(tok, DISABLE_MAX_PRIVILEGE, 1, &disable, 0, NULL, 0, NULL, &rtok) ||
        !DuplicateTokenEx(rtok, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenImpersonation, &imp))
    {
        skip("restricted token failed: %lu\n", GetLastError());
        goto done;
    }
    ok(SetThreadToken(NULL, imp), "SetThreadToken: %lu\n", GetLastError());
    dev = CreateFileW(L"\\\\.\\ISOHBA", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    err = GetLastError();
    SetThreadToken(NULL, NULL);
    if (dev != INVALID_HANDLE_VALUE)
        CloseHandle(dev);
    ok(dev == INVALID_HANDLE_VALUE && err == ERROR_ACCESS_DENIED, "restricted open of the adapter: %p %lu\n", dev, err);
done:
    if (imp) CloseHandle(imp);
    if (rtok) CloseHandle(rtok);
    CloseHandle(tok);
}

START_TEST(virtdisk)
{
    HMODULE mod = LoadLibraryW(L"virtdisk.dll");
    WCHAR dir[MAX_PATH], iso[MAX_PATH], img[MAX_PATH], bad[MAX_PATH];
    BYTE *data;
    DWORD i;

    ok(mod != NULL, "virtdisk.dll is missing: %lu\n", GetLastError());
    if (!mod)
        return;
    pOpen = (OPEN_FN)GetProcAddress(mod, "OpenVirtualDisk");
    pAttach = (ATTACH_FN)GetProcAddress(mod, "AttachVirtualDisk");
    pDetach = (DETACH_FN)GetProcAddress(mod, "DetachVirtualDisk");
    pPath = (PATH_FN)GetProcAddress(mod, "GetVirtualDiskPhysicalPath");
    ok(pOpen && pAttach && pDetach && pPath, "missing exports\n");
    if (!(pOpen && pAttach && pDetach && pPath))
        return;

    GetTempPathW(MAX_PATH, dir);
    wsprintfW(iso, L"%svdtest%lu.iso", dir, GetCurrentProcessId());
    wsprintfW(img, L"%svdtest%lu.img", dir, GetCurrentProcessId());
    wsprintfW(bad, L"%svdbad%lu.iso", dir, GetCurrentProcessId());
    data = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 1024 * 1024);
    make_iso(data);
    ok(write_file(iso, data, ISO_SECTORS * ISO_SECTOR), "iso written\n");
    ok(write_file(img, data, ISO_SECTORS * ISO_SECTOR), "img written\n");
    for (i = 0; i < 1024 * 1024; i++)
        data[i] = (BYTE)(i * 131 + 7);
    ok(write_file(bad, data, 1024 * 1024), "corrupt written\n");
    HeapFree(GetProcessHeap(), 0, data);

    test_open(iso, img, bad);
    test_attach(iso);
    test_adapter_access();

    DeleteFileW(iso);
    DeleteFileW(img);
    DeleteFileW(bad);
    FreeLibrary(mod);
}
