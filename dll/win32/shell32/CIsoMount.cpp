/*
 * PROJECT:     Orosi shell32
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Mount verb of .iso and .img disc image files
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Language: C++ (COM verb handler over the virtdisk API, bound at run time).
 */

#include "precomp.h"
#include <initguid.h>
#include <virtdisk.h>
#include <winioctl.h>
#include <ntddstor.h>

WINE_DEFAULT_DEBUG_CHANNEL(shell);

typedef DWORD (WINAPI *PFN_OPENVD)(PVIRTUAL_STORAGE_TYPE, PCWSTR, VIRTUAL_DISK_ACCESS_MASK, OPEN_VIRTUAL_DISK_FLAG,
                                  POPEN_VIRTUAL_DISK_PARAMETERS, PHANDLE);
typedef DWORD (WINAPI *PFN_ATTACHVD)(HANDLE, PSECURITY_DESCRIPTOR, ATTACH_VIRTUAL_DISK_FLAG, ULONG,
                                    PATTACH_VIRTUAL_DISK_PARAMETERS, LPOVERLAPPED);
typedef DWORD (WINAPI *PFN_PATHVD)(HANDLE, PULONG, PWSTR);

/* A disc image is always opened as an ISO device: an .img has no type of its own (Windows needs the same). */
static DWORD
MountImage(PCWSTR path, ULONG *cdromNumber)
{
    VIRTUAL_STORAGE_TYPE type;
    OPEN_VIRTUAL_DISK_PARAMETERS params;
    ATTACH_VIRTUAL_DISK_PARAMETERS attach;
    WCHAR physical[MAX_PATH];
    ULONG size = sizeof(physical);
    HANDLE disk = NULL;
    DWORD err;

    HMODULE module = LoadLibraryW(L"virtdisk.dll");
    if (!module)
        return ERROR_MOD_NOT_FOUND;
    PFN_OPENVD pOpen = (PFN_OPENVD)GetProcAddress(module, "OpenVirtualDisk");
    PFN_ATTACHVD pAttach = (PFN_ATTACHVD)GetProcAddress(module, "AttachVirtualDisk");
    PFN_PATHVD pPath = (PFN_PATHVD)GetProcAddress(module, "GetVirtualDiskPhysicalPath");
    if (!pOpen || !pAttach || !pPath)
    {
        FreeLibrary(module);
        return ERROR_PROC_NOT_FOUND;
    }

    type.DeviceId = VIRTUAL_STORAGE_TYPE_DEVICE_ISO;
    type.VendorId = VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT;
    ZeroMemory(&params, sizeof(params));
    params.Version = OPEN_VIRTUAL_DISK_VERSION_1;
    ZeroMemory(&attach, sizeof(attach));
    attach.Version = ATTACH_VIRTUAL_DISK_VERSION_1;

    err = pOpen(&type, path, VIRTUAL_DISK_ACCESS_READ, OPEN_VIRTUAL_DISK_FLAG_NONE, &params, &disk);
    if (!err)
    {
        /* Read-only and permanent, as the Windows shell mounts: the drive outlives this process. */
        err = pAttach(disk, NULL, (ATTACH_VIRTUAL_DISK_FLAG)(ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY | ATTACH_VIRTUAL_DISK_FLAG_PERMANENT_LIFETIME),
                      0, &attach, NULL);
        if (!err)
        {
            err = pPath(disk, &size, physical);
            if (!err && !_wcsnicmp(physical, L"\\\\.\\CDROM", 9))
                *cdromNumber = wcstoul(physical + 9, NULL, 10);
            else if (!err)
                err = ERROR_DEV_NOT_EXIST;
        }
        CloseHandle(disk);
    }
    FreeLibrary(module);
    return err;
}

/* The drive letter of a CD-ROM number, found through the storage device number of each CD drive. */
static WCHAR
FindDriveLetter(ULONG cdromNumber)
{
    for (WCHAR letter = L'A'; letter <= L'Z'; letter++)
    {
        WCHAR root[] = { letter, L':', L'\\', 0 }, device[] = { L'\\', L'\\', L'.', L'\\', letter, L':', 0 };
        STORAGE_DEVICE_NUMBER number;
        DWORD bytes;

        if (GetDriveTypeW(root) != DRIVE_CDROM)
            continue;
        HANDLE file = CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (file == INVALID_HANDLE_VALUE)
            continue;
        BOOL ok = DeviceIoControl(file, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &number, sizeof(number), &bytes, NULL);
        CloseHandle(file);
        if (ok && number.DeviceType == FILE_DEVICE_CD_ROM && number.DeviceNumber == cdromNumber)
            return letter;
    }
    return 0;
}

static void
ShowMountError(HWND owner, DWORD err)
{
    WCHAR title[128], text[256];

    if (!LoadStringW(shell32_hInstance, IDS_MOUNT_ERROR_TITLE, title, _countof(title)))
        lstrcpyW(title, L"Couldn't Mount File");
    if (err == ERROR_FILE_CORRUPT)
    {
        if (!LoadStringW(shell32_hInstance, IDS_MOUNT_ERROR_CORRUPT, text, _countof(text)))
            lstrcpyW(text, L"The disc image file is corrupted.");
    }
    else if (!LoadStringW(shell32_hInstance, IDS_MOUNT_ERROR_GENERIC, text, _countof(text)))
    {
        lstrcpyW(text, L"Sorry, there was a problem mounting the file.");
    }
    MessageBoxW(owner, text, title, MB_OK | MB_ICONERROR);
}

HRESULT CIsoMount::MountAll(IShellItemArray *psia, BOOL bShowUI)
{
    DWORD count = 0;
    HRESULT hrResult = S_OK;

    if (!psia || FAILED(psia->GetCount(&count)) || !count)
        return E_FAIL;
    for (DWORD i = 0; i < count; i++)
    {
        CComPtr<IShellItem> item;
        LPWSTR path = NULL;
        ULONG number = 0;
        DWORD err;

        if (FAILED(psia->GetItemAt(i, &item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            continue;
        err = MountImage(path, &number);
        CoTaskMemFree(path);
        if (err)
        {
            TRACE("mount failed: %lu\n", err);
            if (bShowUI)
            {
                HWND owner = NULL;
                if (m_pSite)
                    IUnknown_GetWindow(m_pSite, &owner);
                ShowMountError(owner, err);
            }
            /* Windows reports the failure in its box only: Execute still returns S_OK. */
            continue;
        }
        if (bShowUI)
        {
            /* The mount is asynchronous for the volume manager: wait briefly for the letter, then open it. */
            for (int tries = 0; tries < 50; tries++)
            {
                WCHAR letter = FindDriveLetter(number);
                if (letter)
                {
                    WCHAR root[] = { letter, L':', L'\\', 0 };
                    ShellExecuteW(NULL, L"open", root, NULL, NULL, SW_SHOWNORMAL);
                    break;
                }
                Sleep(100);
            }
        }
    }
    return hrResult;
}

HRESULT WINAPI CIsoMount::Execute()
{
    return MountAll(m_pSelection, !m_bNoUI);
}

HRESULT WINAPI CIsoMount::SetSelection(IShellItemArray *psia)
{
    m_pSelection = psia;
    return S_OK;
}

HRESULT WINAPI CIsoMount::GetSelection(REFIID riid, void **ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = NULL;
    if (!m_pSelection)
        return E_FAIL;
    return m_pSelection->QueryInterface(riid, ppv);
}

HRESULT WINAPI CIsoMount::SetSite(IUnknown *pUnkSite)
{
    m_pSite = pUnkSite;
    return S_OK;
}

HRESULT WINAPI CIsoMount::GetSite(REFIID riid, void **ppvSite)
{
    if (!ppvSite)
        return E_POINTER;
    *ppvSite = NULL;
    if (!m_pSite)
        return E_FAIL;
    return m_pSite->QueryInterface(riid, ppvSite);
}

HRESULT WINAPI CIsoMount::GetTitle(IShellItemArray *psiItemArray, LPWSTR *ppszName)
{
    WCHAR text[64];

    if (!ppszName)
        return E_POINTER;
    if (!LoadStringW(shell32_hInstance, IDS_MOUNT, text, _countof(text)))
        lstrcpyW(text, L"Mount");
    return SHStrDupW(text, ppszName);
}

HRESULT WINAPI CIsoMount::GetCanonicalName(GUID *pguidCommandName)
{
    if (!pguidCommandName)
        return E_POINTER;
    *pguidCommandName = CLSID_IsoMountCommand;
    return S_OK;
}

HRESULT WINAPI CIsoMount::GetState(IShellItemArray *psiItemArray, BOOL fOkToBeSlow, EXPCMDSTATE *pCmdState)
{
    if (!pCmdState)
        return E_POINTER;
    *pCmdState = ECS_ENABLED;
    return S_OK;
}

HRESULT WINAPI CIsoMount::Invoke(IShellItemArray *psiItemArray, IBindCtx *pbc)
{
    return MountAll(psiItemArray, TRUE);
}

HRESULT WINAPI CIsoMount::GetFlags(EXPCMDFLAGS *pFlags)
{
    if (!pFlags)
        return E_POINTER;
    *pFlags = ECF_DEFAULT;
    return S_OK;
}
