/*
 * PROJECT:     Orosi Windows Installer service
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Registers the products that a user installs for themselves
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <windows.h>
#include <sddl.h>
#include <strsafe.h>
#include <ntsecapi.h>
#include <msiuser_s.h>

#include "userproducts.h"

#define INSTALLER_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Installer"
#define USERDATA_KEY INSTALLER_KEY L"\\UserData"
#define UPGRADE_KEY INSTALLER_KEY L"\\UpgradeCodes"
#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"
#define MACHINE_SID L"S-1-5-18"

#define KEY_SDDL L"O:SYG:SYD:P(A;OICI;KR;;;WD)(A;OICI;KA;;;SY)(A;OICI;KA;;;BA)"
#define FOLDER_SDDL L"O:BAG:SYD:P(A;OICI;0x1200a9;;;WD)(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
#define FILE_SDDL L"O:BAG:SYD:P(A;;0x1200a9;;;WD)(A;;FA;;;SY)(A;;FA;;;BA)"

static const ULONGLONG MaxPackageSize = 0x7FFFFFFFULL;
static const ULONGLONG MaxUserPackages = 4ULL << 30;
static const ULONGLONG MinFreeSpace = 512ULL << 20;
static const DWORD MaxSidText = 187;
static const DWORD MaxProducts = 512;
static const DWORD MaxComponents = 65536;
static const DWORD MaxFeatures = 4096;
static const DWORD MaxOpenCopies = 8;
static const DWORD MaxValueName = 255;
static const ULONGLONG MaxUserText = 32ULL << 20;
static const UINT MaxRequestSize = 1 << 20;

static const WCHAR Verbs[] = { L'I', L'X' };
static const PCWSTR InternalValues[] = { L"LocalPackage", L"ProductID", L"RegCompany", L"RegOwner", L"UpgradeCode" };
static const REGSAM Views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };

static CRITICAL_SECTION RegistrationLock;

extern "C" void * __RPC_USER midl_user_allocate(SIZE_T Length)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Length);
}

extern "C" void __RPC_USER midl_user_free(void *Pointer)
{
    HeapFree(GetProcessHeap(), 0, Pointer);
}

namespace
{

class Lock
{
public:
    Lock() { EnterCriticalSection(&RegistrationLock); }
    ~Lock() { LeaveCriticalSection(&RegistrationLock); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
};

class File
{
public:
    explicit File(HANDLE Handle = INVALID_HANDLE_VALUE) : m_Handle(Handle) {}
    ~File() { Close(); }
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    void Close()
    {
        if (m_Handle != INVALID_HANDLE_VALUE)
            CloseHandle(m_Handle);
        m_Handle = INVALID_HANDLE_VALUE;
    }
    void Attach(HANDLE Handle) { Close(); m_Handle = Handle; }
    bool IsOpen() const { return m_Handle != INVALID_HANDLE_VALUE; }
    HANDLE Get() const { return m_Handle; }

private:
    HANDLE m_Handle;
};

class Key
{
public:
    Key() : m_Key(NULL) {}
    ~Key() { Close(); }
    Key(const Key &) = delete;
    Key &operator=(const Key &) = delete;
    void Close()
    {
        if (m_Key)
            RegCloseKey(m_Key);
        m_Key = NULL;
    }
    HKEY Get() const { return m_Key; }
    LONG Open(HKEY Root, PCWSTR Path, REGSAM Access)
    {
        Close();
        return RegOpenKeyExW(Root, Path, 0, Access, &m_Key);
    }
    LONG Create(HKEY Root, PCWSTR Path, REGSAM Access, SECURITY_ATTRIBUTES *Security = NULL)
    {
        Close();
        return RegCreateKeyExW(Root, Path, 0, NULL, 0, Access, Security, &m_Key, NULL);
    }
    LONG SetString(PCWSTR Name, PCWSTR Value, DWORD Type = REG_SZ) const
    {
        return RegSetValueExW(m_Key, Name, 0, Type, reinterpret_cast<const BYTE *>(Value),
                              (lstrlenW(Value) + 1) * sizeof(WCHAR));
    }
    LONG SetDword(PCWSTR Name, DWORD Value) const
    {
        return RegSetValueExW(m_Key, Name, 0, REG_DWORD, reinterpret_cast<const BYTE *>(&Value), sizeof(Value));
    }
    bool GetString(PCWSTR Name, PWSTR Value, DWORD Count) const
    {
        DWORD Type, Size = (Count - 1) * sizeof(WCHAR);

        ZeroMemory(Value, Count * sizeof(WCHAR));
        return RegQueryValueExW(m_Key, Name, NULL, &Type, reinterpret_cast<BYTE *>(Value), &Size) == ERROR_SUCCESS &&
               (Type == REG_SZ || Type == REG_EXPAND_SZ);
    }
    bool GetDword(PCWSTR Name, DWORD *Value) const
    {
        DWORD Type, Size = sizeof(*Value);

        return RegQueryValueExW(m_Key, Name, NULL, &Type, reinterpret_cast<BYTE *>(Value), &Size) == ERROR_SUCCESS &&
               Type == REG_DWORD && Size == sizeof(*Value);
    }

private:
    HKEY m_Key;
};

class Security
{
public:
    explicit Security(PCWSTR Sddl)
    {
        m_Attributes.nLength = sizeof(m_Attributes);
        m_Attributes.bInheritHandle = FALSE;
        m_Attributes.lpSecurityDescriptor = NULL;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(Sddl, SDDL_REVISION_1,
                                                                  &m_Attributes.lpSecurityDescriptor, NULL))
        {
            m_Attributes.lpSecurityDescriptor = NULL;
        }
    }
    ~Security() { LocalFree(m_Attributes.lpSecurityDescriptor); }
    Security(const Security &) = delete;
    Security &operator=(const Security &) = delete;
    bool IsValid() const { return m_Attributes.lpSecurityDescriptor != NULL; }
    SECURITY_ATTRIBUTES *Get() { return &m_Attributes; }

private:
    SECURITY_ATTRIBUTES m_Attributes;
};

struct Caller
{
    WCHAR Sid[MaxSidText];
};

/* One request at a time for each user, so that nobody can keep all threads busy */
class Turn
{
public:
    explicit Turn(const Caller &Who) : m_Slot(NULL)
    {
        Lock Guard;
        WCHAR (*Free)[MaxSidText] = NULL;

        for (auto &Slot : s_Active)
        {
            if (!Slot[0])
                Free = &Slot;
            else if (!_wcsicmp(Slot, Who.Sid))
                return;
        }
        if (!Free)
            return;
        StringCchCopyW(*Free, _countof(*Free), Who.Sid);
        m_Slot = *Free;
    }
    ~Turn()
    {
        Lock Guard;

        if (m_Slot)
            m_Slot[0] = UNICODE_NULL;
    }
    Turn(const Turn &) = delete;
    Turn &operator=(const Turn &) = delete;
    bool IsMine() const { return m_Slot != NULL; }

private:
    static WCHAR s_Active[32][MaxSidText];
    PWSTR m_Slot;
};

WCHAR Turn::s_Active[32][MaxSidText];

}

static bool GetTokenDword(HANDLE Token, TOKEN_INFORMATION_CLASS Class, DWORD *Value)
{
    DWORD Length;

    return GetTokenInformation(Token, Class, Value, sizeof(*Value), &Length) != FALSE;
}

static DWORD CheckCallerToken(HANDLE Token, Caller *Result)
{
    static const WELL_KNOWN_SID_TYPE Refused[] =
    {
        WinLocalSystemSid, WinLocalServiceSid, WinNetworkServiceSid, WinAnonymousSid
    };
    BYTE User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    BYTE Label[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    DWORD Length, Value;
    PWSTR Text;
    PSID Sid;

    if (!GetTokenDword(Token, TokenImpersonationLevel, &Value) || Value < SecurityImpersonation)
        return ERROR_ACCESS_DENIED;
    if (!GetTokenInformation(Token, TokenUser, User, sizeof(User), &Length))
        return ERROR_ACCESS_DENIED;
    Sid = reinterpret_cast<TOKEN_USER *>(User)->User.Sid;
    for (WELL_KNOWN_SID_TYPE Type : Refused)
    {
        if (IsWellKnownSid(Sid, Type))
            return ERROR_ACCESS_DENIED;
    }
    if (!GetTokenDword(Token, TokenIsAppContainer, &Value) || Value != 0)
        return ERROR_ACCESS_DENIED;
    SetLastError(ERROR_SUCCESS);
    if (IsTokenRestricted(Token) || GetLastError() != ERROR_SUCCESS)
        return ERROR_ACCESS_DENIED;
    if (!GetTokenInformation(Token, TokenIntegrityLevel, Label, sizeof(Label), &Length))
        return ERROR_ACCESS_DENIED;
    Sid = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(Label)->Label.Sid;
    if (*GetSidSubAuthority(Sid, *GetSidSubAuthorityCount(Sid) - 1) < SECURITY_MANDATORY_MEDIUM_RID)
        return ERROR_ACCESS_DENIED;

    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(User)->User.Sid, &Text))
        return ERROR_ACCESS_DENIED;
    Length = SUCCEEDED(StringCchCopyW(Result->Sid, _countof(Result->Sid), Text)) ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
    LocalFree(Text);
    return Length;
}

static DWORD IdentifyCaller(handle_t Binding, Caller *Result)
{
    HANDLE Token = NULL;
    BOOL Opened;
    DWORD Error;

    if (RpcImpersonateClient(Binding) != RPC_S_OK)
        return ERROR_ACCESS_DENIED;
    Opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token);
    if (RpcRevertToSelf() != RPC_S_OK)
        ExitProcess(ERROR_ACCESS_DENIED);
    if (!Opened)
        return ERROR_ACCESS_DENIED;
    Error = CheckCallerToken(Token, Result);
    CloseHandle(Token);
    return Error;
}

static RPC_STATUS CALLBACK CheckCaller(RPC_IF_HANDLE, void *Context)
{
    Caller Ignored;

    return IdentifyCaller(static_cast<handle_t>(Context), &Ignored) == ERROR_SUCCESS ? RPC_S_OK : RPC_S_ACCESS_DENIED;
}

/* The order of the digits in the names of the Installer keys */
static void SquashGuid(const GUID &Guid, PWSTR Squashed)
{
    static const BYTE Order[32] =
    {
        8, 7, 6, 5, 4, 3, 2, 1, 13, 12, 11, 10, 18, 17, 16, 15,
        21, 20, 23, 22, 26, 25, 28, 27, 30, 29, 32, 31, 34, 33, 36, 35
    };
    WCHAR Text[39];
    UINT i;

    StringFromGUID2(Guid, Text, _countof(Text));
    for (i = 0; i < _countof(Order); i++)
        Squashed[i] = Text[Order[i]];
    Squashed[i] = UNICODE_NULL;
}

static bool IsNullGuid(const GUID &Guid)
{
    static const GUID Null = {};

    return IsEqualGUID(Guid, Null) != FALSE;
}

/* A counted string becomes a terminated one; an embedded zero is an error */
static PWSTR CopyText(DWORD Length, const WCHAR *Buffer)
{
    PWSTR Text;

    if (Length && !Buffer)
        return NULL;
    for (DWORD i = 0; i < Length; i++)
    {
        if (!Buffer[i])
            return NULL;
    }
    Text = static_cast<PWSTR>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (Length + 1) * sizeof(WCHAR)));
    if (Text && Length)
        CopyMemory(Text, Buffer, Length * sizeof(WCHAR));
    return Text;
}

namespace
{

class Text
{
public:
    explicit Text(const MSIUSER_STRING &String)
        : m_Text(String.Length <= MSIUSER_MAX_STRING ? CopyText(String.Length, String.Buffer) : NULL) {}
    explicit Text(const MSIUSER_PATH &Path)
        : m_Text(Path.Length <= MSIUSER_MAX_PATH ? CopyText(Path.Length, Path.Buffer) : NULL) {}
    ~Text() { HeapFree(GetProcessHeap(), 0, m_Text); }
    Text(const Text &) = delete;
    Text &operator=(const Text &) = delete;
    PCWSTR Get() const { return m_Text; }

private:
    PWSTR m_Text;
};

struct ProductPaths
{
    WCHAR Guid[39];
    WCHAR Squashed[33];
    WCHAR Uninstall[128];
    WCHAR User[256];

    ProductPaths(const GUID &Product, const Caller &Who)
    {
        StringFromGUID2(Product, Guid, _countof(Guid));
        SquashGuid(Product, Squashed);
        StringCchPrintfW(Uninstall, _countof(Uninstall), UNINSTALL_KEY L"\\%ls", Guid);
        StringCchPrintfW(User, _countof(User), USERDATA_KEY L"\\%ls\\Products\\%ls", Who.Sid, Squashed);
    }
};

}

static bool GetInstallerFolder(PWSTR Path, size_t Count)
{
    UINT Length = GetSystemWindowsDirectoryW(Path, static_cast<UINT>(Count));

    return Length != 0 && Length < Count && SUCCEEDED(StringCchCatW(Path, Count, L"\\Installer\\"));
}

/* A copy of a package made by this service: a plain file name in the Installer folder */
static bool IsPackageCopy(PCWSTR Path)
{
    WCHAR Folder[MAX_PATH];
    PCWSTR Name;
    size_t Length;

    if (!GetInstallerFolder(Folder, _countof(Folder)))
        return false;
    Length = wcslen(Folder);
    if (_wcsnicmp(Path, Folder, Length))
        return false;
    Name = Path + Length;
    Length = wcslen(Name);
    return Length > 4 && !wcspbrk(Name, L"\\/:") && !_wcsicmp(Name + Length - 4, L".msi");
}

/* Copies that somebody still has open, usually the installer that has just removed the product */
struct OpenCopy
{
    OpenCopy *Next;
    Caller Owner;
    WCHAR Path[MAX_PATH];
};
static OpenCopy *OpenCopies;
static bool OpenCopiesThread;

static bool IsDeleted(PCWSTR Path)
{
    return DeleteFileW(Path) || GetLastError() == ERROR_FILE_NOT_FOUND;
}

static DWORD CountOpenCopies(const Caller &Who)
{
    DWORD Count = 0;
    Lock Guard;

    for (OpenCopy **Link = &OpenCopies; *Link;)
    {
        OpenCopy *Copy = *Link;

        if (IsDeleted(Copy->Path))
        {
            *Link = Copy->Next;
            HeapFree(GetProcessHeap(), 0, Copy);
            continue;
        }
        if (!_wcsicmp(Copy->Owner.Sid, Who.Sid))
            Count++;
        Link = &Copy->Next;
    }
    return Count;
}

static DWORD WINAPI DeleteOpenCopies(void *)
{
    static const Caller Nobody = {};

    for (;;)
    {
        Sleep(1000);
        CountOpenCopies(Nobody);
        Lock Guard;
        if (!OpenCopies)
        {
            OpenCopiesThread = false;
            return 0;
        }
    }
}

static void DeletePackageCopy(PCWSTR Path, const Caller &Owner)
{
    OpenCopy *Copy;
    HANDLE Thread;

    if (!*Path || !IsPackageCopy(Path) || IsDeleted(Path))
        return;
    Copy = static_cast<OpenCopy *>(HeapAlloc(GetProcessHeap(), 0, sizeof(*Copy)));
    if (!Copy)
        return;
    Copy->Owner = Owner;
    StringCchCopyW(Copy->Path, _countof(Copy->Path), Path);

    Lock Guard;
    Copy->Next = OpenCopies;
    OpenCopies = Copy;
    if (OpenCopiesThread)
        return;
    Thread = CreateThread(NULL, 0, DeleteOpenCopies, NULL, 0, NULL);
    OpenCopiesThread = Thread != NULL;
    if (Thread)
        CloseHandle(Thread);
}

static bool IsProductOfMachine(PCWSTR Squashed)
{
    WCHAR Path[256];
    Key Product;

    StringCchPrintfW(Path, _countof(Path), USERDATA_KEY L"\\" MACHINE_SID L"\\Products\\%ls\\InstallProperties",
                     Squashed);
    if (Product.Open(HKEY_LOCAL_MACHINE, Path, KEY_READ | KEY_WOW64_64KEY) != ERROR_FILE_NOT_FOUND)
        return true;
    StringCchPrintfW(Path, _countof(Path), L"Software\\Classes\\Installer\\Products\\%ls", Squashed);
    return Product.Open(HKEY_LOCAL_MACHINE, Path, KEY_READ | KEY_WOW64_64KEY) != ERROR_FILE_NOT_FOUND;
}

/* Except: a user who does not count, or NULL. Code: only products with this upgrade code */
static bool IsProductOfUsers(PCWSTR Squashed, PCWSTR Except, Key *Properties = NULL, PCWSTR Code = NULL)
{
    WCHAR Sid[MaxSidText], Path[256], Value[64];
    Key Users, Product;
    DWORD Length;
    LONG Error;

    if (Users.Open(HKEY_LOCAL_MACHINE, USERDATA_KEY, KEY_READ | KEY_WOW64_64KEY) != ERROR_SUCCESS)
        return false;
    for (DWORD i = 0;; i++)
    {
        Length = _countof(Sid);
        Error = RegEnumKeyExW(Users.Get(), i, Sid, &Length, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
            return false;
        if (Error != ERROR_SUCCESS && Error != ERROR_MORE_DATA)
            return true;
        if (Error != ERROR_SUCCESS || !_wcsicmp(Sid, MACHINE_SID) || (Except && !_wcsicmp(Sid, Except)))
            continue;
        StringCchPrintfW(Path, _countof(Path), L"%ls\\Products\\%ls\\InstallProperties", Sid, Squashed);
        if (Product.Open(Users.Get(), Path, KEY_READ | KEY_WOW64_64KEY) != ERROR_SUCCESS)
            continue;
        if (Code && (!Product.GetString(L"UpgradeCode", Value, _countof(Value)) || _wcsicmp(Value, Code)))
            continue;
        if (Properties)
            Properties->Open(Users.Get(), Path, KEY_READ | KEY_WOW64_64KEY);
        return true;
    }
}

static bool HasUserProduct(const ProductPaths &Paths)
{
    WCHAR Path[300];
    Key Product;

    StringCchPrintfW(Path, _countof(Path), L"%ls\\InstallProperties", Paths.User);
    return Product.Open(HKEY_LOCAL_MACHINE, Path, KEY_READ | KEY_WOW64_64KEY) == ERROR_SUCCESS;
}

/* What the caller has stored, names and data. A key that cannot be counted is full */
static ULONGLONG GetTextSize(HKEY Parent, PCWSTR Path, UINT Depth = 0)
{
    DWORD Length, NameLength, DataLength, Values;
    ULONGLONG Total = 0;
    WCHAR Name[MaxValueName + 1];
    Key Current;
    LONG Error;

    Error = Current.Open(Parent, Path, KEY_READ | KEY_WOW64_64KEY);
    if (Error == ERROR_FILE_NOT_FOUND)
        return 0;
    if (Depth > 8 || Error != ERROR_SUCCESS ||
        RegQueryInfoKeyW(Current.Get(), NULL, NULL, NULL, NULL, NULL, NULL, &Values, &NameLength, &DataLength,
                         NULL, NULL) != ERROR_SUCCESS)
    {
        return MaxUserText;
    }
    if (Values > 1)
    {
        for (DWORD i = 0; i < Values; i++)
        {
            Length = _countof(Name);
            DataLength = 0;
            if (RegEnumValueW(Current.Get(), i, Name, &Length, NULL, NULL, NULL, &DataLength) != ERROR_SUCCESS)
                return MaxUserText;
            Total += Length * sizeof(WCHAR) + DataLength;
        }
    }
    else
    {
        Total = NameLength * sizeof(WCHAR) + DataLength;
    }
    for (DWORD i = 0;; i++)
    {
        Length = _countof(Name);
        Error = RegEnumKeyExW(Current.Get(), i, Name, &Length, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
            return Total;
        if (Error != ERROR_SUCCESS)
            return MaxUserText;
        Total += Length * sizeof(WCHAR) + GetTextSize(Current.Get(), Name, Depth + 1);
    }
}

/* The size is counted once and then follows the additions of the same user. Call with the lock held. */
static bool ReserveText(const Caller &Who, ULONGLONG Size)
{
    static WCHAR Sid[MaxSidText];
    static ULONGLONG Used;
    WCHAR Path[256];

    if (_wcsicmp(Sid, Who.Sid) || Used + Size > MaxUserText)
    {
        StringCchPrintfW(Path, _countof(Path), USERDATA_KEY L"\\%ls", Who.Sid);
        Used = GetTextSize(HKEY_LOCAL_MACHINE, Path);
        StringCchCopyW(Sid, _countof(Sid), Who.Sid);
    }
    if (Used + Size > MaxUserText)
        return false;
    Used += Size;
    return true;
}

static DWORD CountSubkeys(PCWSTR Path)
{
    DWORD Count = 0;
    Key Parent;

    if (Parent.Open(HKEY_LOCAL_MACHINE, Path, KEY_READ | KEY_WOW64_64KEY) == ERROR_SUCCESS)
        RegQueryInfoKeyW(Parent.Get(), NULL, NULL, NULL, &Count, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    return Count;
}

/* Except: the product whose copy is about to be replaced */
static ULONGLONG GetUserPackagesSize(const Caller &Who, PCWSTR Except)
{
    WCHAR Path[256], Name[64], Package[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA Data;
    ULONGLONG Total = 0;
    Key Products, Properties;
    DWORD Length;

    StringCchPrintfW(Path, _countof(Path), USERDATA_KEY L"\\%ls\\Products", Who.Sid);
    if (Products.Open(HKEY_LOCAL_MACHINE, Path, KEY_READ | KEY_WOW64_64KEY) != ERROR_SUCCESS)
        return 0;
    for (DWORD i = 0;; i++)
    {
        Length = _countof(Name);
        if (RegEnumKeyExW(Products.Get(), i, Name, &Length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            return Total;
        if (!_wcsicmp(Name, Except))
            continue;
        StringCchPrintfW(Path, _countof(Path), L"%ls\\InstallProperties", Name);
        if (Properties.Open(Products.Get(), Path, KEY_READ | KEY_WOW64_64KEY) == ERROR_SUCCESS &&
            Properties.GetString(L"LocalPackage", Package, _countof(Package)) &&
            GetFileAttributesExW(Package, GetFileExInfoStandard, &Data))
        {
            Total += (static_cast<ULONGLONG>(Data.nFileSizeHigh) << 32) | Data.nFileSizeLow;
        }
    }
}

static DWORD CreateInstallerFolder(PCWSTR Folder)
{
    Security Rights(FOLDER_SDDL);

    if (!Rights.IsValid())
        return ERROR_NOT_ENOUGH_MEMORY;
    if (CreateDirectoryW(Folder, Rights.Get()) || GetLastError() == ERROR_ALREADY_EXISTS)
        return ERROR_SUCCESS;
    return GetLastError();
}

static DWORD CreatePackageFile(PWSTR Path, File &Target)
{
    WCHAR Folder[MAX_PATH];
    Security Rights(FILE_SDDL);
    ULONG Number;
    DWORD Error = ERROR_FILE_EXISTS;

    if (!Rights.IsValid() || !GetInstallerFolder(Folder, _countof(Folder)))
        return ERROR_NOT_ENOUGH_MEMORY;
    for (UINT Try = 0; Try < 32 && Error == ERROR_FILE_EXISTS; Try++)
    {
        if (!RtlGenRandom(&Number, sizeof(Number)))
            return ERROR_GEN_FAILURE;
        if (FAILED(StringCchPrintfW(Path, MAX_PATH, L"%lsu%08lx.msi", Folder, Number)))
            return ERROR_FILENAME_EXCED_RANGE;
        Target.Attach(CreateFileW(Path, GENERIC_WRITE, 0, Rights.Get(), CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL));
        if (Target.IsOpen())
            return ERROR_SUCCESS;
        Error = GetLastError();
    }
    return Error;
}

/* A full path with a drive letter or a share, without a device or stream name */
static bool IsPlainPath(PCWSTR Path)
{
    PCWSTR Share;

    if (((Path[0] >= L'A' && Path[0] <= L'Z') || (Path[0] >= L'a' && Path[0] <= L'z')) &&
        Path[1] == L':' && Path[2] == L'\\')
    {
        return !wcspbrk(Path + 2, L":/*?\"<>|");
    }
    if (Path[0] != L'\\' || Path[1] != L'\\' || !Path[2] || wcspbrk(Path + 2, L":/*?\"<>|"))
        return false;
    if (Path[2] == L'\\' || (Path[2] == L'.' && Path[3] == L'\\'))
        return false;
    Share = wcschr(Path + 2, L'\\');
    return Share && Share[1] && Share[1] != L'\\' && wcschr(Share + 1, L'\\');
}

static bool HasFreeSpace(PCWSTR Folder, ULONGLONG Size)
{
    ULARGE_INTEGER Free;

    return GetDiskFreeSpaceExW(Folder, NULL, NULL, &Free) && Free.QuadPart >= Size + MinFreeSpace;
}

static DWORD CopyPackage(handle_t Binding, PCWSTR Source, const Caller &Who, const ProductPaths &Paths, PWSTR Path)
{
    static const DWORD BufferSize = 64 * 1024;
    static const ULONGLONG CheckEvery = 16ULL << 20;
    LARGE_INTEGER Size;
    ULONGLONG Total = 0, NextCheck = CheckEvery;
    DWORD Error, Read, Written;
    WCHAR Folder[MAX_PATH];
    File Input, Output;
    BYTE *Buffer;

    if (!IsPlainPath(Source))
        return ERROR_BAD_PATHNAME;
    if (RpcImpersonateClient(Binding) != RPC_S_OK)
        return ERROR_ACCESS_DENIED;
    Input.Attach(CreateFileW(Source, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                             FILE_FLAG_SEQUENTIAL_SCAN | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL));
    Error = GetLastError();
    if (RpcRevertToSelf() != RPC_S_OK)
        ExitProcess(ERROR_ACCESS_DENIED);
    if (!Input.IsOpen())
        return Error;

    if (GetFileType(Input.Get()) != FILE_TYPE_DISK || !GetFileSizeEx(Input.Get(), &Size))
        return ERROR_BAD_FILE_TYPE;
    if (static_cast<ULONGLONG>(Size.QuadPart) > MaxPackageSize)
        return ERROR_FILE_TOO_LARGE;
    if (CountOpenCopies(Who) >= MaxOpenCopies ||
        GetUserPackagesSize(Who, Paths.Squashed) + Size.QuadPart > MaxUserPackages)
        return ERROR_NOT_ENOUGH_QUOTA;
    if (!GetInstallerFolder(Folder, _countof(Folder)))
        return ERROR_PATH_NOT_FOUND;
    Error = CreateInstallerFolder(Folder);
    if (Error != ERROR_SUCCESS)
        return Error;
    if (!HasFreeSpace(Folder, Size.QuadPart))
        return ERROR_DISK_FULL;

    Error = CreatePackageFile(Path, Output);
    if (Error != ERROR_SUCCESS)
        return Error;
    Buffer = static_cast<BYTE *>(HeapAlloc(GetProcessHeap(), 0, BufferSize));
    if (!Buffer)
        Error = ERROR_NOT_ENOUGH_MEMORY;
    while (Error == ERROR_SUCCESS)
    {
        if (!ReadFile(Input.Get(), Buffer, BufferSize, &Read, NULL))
            Error = GetLastError();
        else if (Read == 0)
            break;
        else if ((Total += Read) > static_cast<ULONGLONG>(Size.QuadPart))
            Error = ERROR_FILE_INVALID;
        else if (!WriteFile(Output.Get(), Buffer, Read, &Written, NULL) || Written != Read)
            Error = ERROR_WRITE_FAULT;
        else if (Total >= NextCheck)
        {
            NextCheck += CheckEvery;
            if (!HasFreeSpace(Folder, 0))
                Error = ERROR_DISK_FULL;
        }
    }
    HeapFree(GetProcessHeap(), 0, Buffer);
    Output.Close();
    if (Error != ERROR_SUCCESS)
        DeleteFileW(Path);
    return Error;
}

static LONG WriteProductValues(const Key &Target, const MSIUSER_PRODUCT &Product, const ProductPaths &Paths)
{
    const struct
    {
        PCWSTR Name;
        const MSIUSER_STRING *Value;
    } Strings[] =
    {
        { L"AuthorizedCDFPrefix", &Product.AuthorizedCdfPrefix },
        { L"Comments", &Product.Comments },
        { L"Contact", &Product.Contact },
        { L"DisplayName", &Product.DisplayName },
        { L"DisplayVersion", &Product.DisplayVersion },
        { L"HelpLink", &Product.HelpLink },
        { L"HelpTelephone", &Product.HelpTelephone },
        { L"InstallLocation", &Product.InstallLocation },
        { L"InstallSource", &Product.InstallSource },
        { L"Publisher", &Product.Publisher },
        { L"ProductID", &Product.ProductId },
        { L"Readme", &Product.Readme },
        { L"RegCompany", &Product.RegCompany },
        { L"RegOwner", &Product.RegOwner },
        { L"Size", &Product.Size },
        { L"URLInfoAbout", &Product.UrlInfoAbout },
        { L"URLUpdateInfo", &Product.UrlUpdateInfo },
    };
    const struct
    {
        PCWSTR Name;
        DWORD Value;
        bool Write;
    } Numbers[] =
    {
        { L"EstimatedSize", Product.EstimatedSize, true },
        { L"Language", Product.Language, true },
        { L"Version", Product.Version, true },
        { L"VersionMajor", Product.Version >> 24, true },
        { L"VersionMinor", (Product.Version >> 16) & 0xFF, true },
        { L"WindowsInstaller", 1, true },
        { L"NoRemove", 1, (Product.Flags & MSIUSER_NO_REMOVE) != 0 },
        { L"NoRepair", 1, (Product.Flags & MSIUSER_NO_REPAIR) != 0 },
        { L"NoModify", 1, (Product.Flags & MSIUSER_NO_MODIFY) != 0 },
        { L"SystemComponent", 1, (Product.Flags & MSIUSER_SYSTEM_COMPONENT) != 0 },
    };
    WCHAR Buffer[64];
    SYSTEMTIME Time;
    LONG Error;

    for (const auto &String : Strings)
    {
        Text Value(*String.Value);

        if (!Value.Get())
            return ERROR_INVALID_PARAMETER;
        Error = Target.SetString(String.Name, Value.Get());
        if (Error != ERROR_SUCCESS)
            return Error;
    }
    for (const auto &Number : Numbers)
    {
        Error = Number.Write ? Target.SetDword(Number.Name, Number.Value) : ERROR_SUCCESS;
        if (Error != ERROR_SUCCESS)
            return Error;
    }

    GetLocalTime(&Time);
    StringCchPrintfW(Buffer, _countof(Buffer), L"%04u%02u%02u", Time.wYear, Time.wMonth, Time.wDay);
    Error = Target.SetString(L"InstallDate", Buffer);
    if (Error != ERROR_SUCCESS || (Product.Flags & MSIUSER_NO_REMOVE))
        return Error;
    StringCchPrintfW(Buffer, _countof(Buffer), L"MsiExec.exe /%lc%ls",
                     (Product.Flags & MSIUSER_NO_MODIFY) ? L'X' : L'I', Paths.Guid);
    Error = Target.SetString(L"ModifyPath", Buffer, REG_EXPAND_SZ);
    if (Error == ERROR_SUCCESS)
        Error = Target.SetString(L"UninstallString", Buffer, REG_EXPAND_SZ);
    return Error;
}

static LONG DeleteTree(PCWSTR Parent, PCWSTR Name, REGSAM View)
{
    Key ParentKey;
    LONG Error = ParentKey.Open(HKEY_LOCAL_MACHINE, Parent, KEY_ALL_ACCESS | View);

    if (Error == ERROR_SUCCESS)
        Error = RegDeleteTreeW(ParentKey.Get(), Name);
    return Error;
}

static LONG OpenUninstallKey(const ProductPaths &Paths, REGSAM View, Key &Entry)
{
    return Entry.Open(HKEY_LOCAL_MACHINE, Paths.Uninstall, KEY_READ | View);
}

/* Entries of programs with their own setup can have a product code as their name */
static bool IsOwnUninstallEntry(const ProductPaths &Paths, REGSAM View)
{
    WCHAR Value[64], Expected[64];
    DWORD Number;
    Key Entry;

    if (OpenUninstallKey(Paths, View, Entry) != ERROR_SUCCESS ||
        !Entry.GetDword(L"WindowsInstaller", &Number) || Number != 1)
    {
        return false;
    }
    if (Entry.GetDword(L"NoRemove", &Number) && Number == 1)
        return !Entry.GetString(L"UninstallString", Value, _countof(Value));
    if (!Entry.GetString(L"UninstallString", Value, _countof(Value)))
        return false;
    for (WCHAR Verb : Verbs)
    {
        StringCchPrintfW(Expected, _countof(Expected), L"MsiExec.exe /%lc%ls", Verb, Paths.Guid);
        if (!_wcsicmp(Value, Expected))
            return true;
    }
    return false;
}

static LONG WriteUninstallEntry(const Key &Properties, const ProductPaths &Paths, REGSAM View)
{
    Security Rights(KEY_SDDL);
    Key Entry;
    LONG Error;

    if (!Rights.IsValid())
        return ERROR_NOT_ENOUGH_MEMORY;
    Error = DeleteTree(UNINSTALL_KEY, Paths.Guid, View);
    if (Error != ERROR_SUCCESS && Error != ERROR_FILE_NOT_FOUND)
        return Error;
    Error = Entry.Create(HKEY_LOCAL_MACHINE, Paths.Uninstall, KEY_ALL_ACCESS | View, Rights.Get());
    if (Error == ERROR_SUCCESS)
        Error = RegCopyTreeW(Properties.Get(), NULL, Entry.Get());
    for (PCWSTR Name : InternalValues)
    {
        if (Error != ERROR_SUCCESS)
            break;
        Error = RegDeleteValueW(Entry.Get(), Name);
        if (Error == ERROR_FILE_NOT_FOUND)
            Error = ERROR_SUCCESS;
    }
    if (Error != ERROR_SUCCESS)
        DeleteTree(UNINSTALL_KEY, Paths.Guid, View);
    return Error;
}

static LONG SetUpgradeCode(PCWSTR Code, const ProductPaths &Paths)
{
    Security Rights(KEY_SDDL);
    WCHAR Path[160];
    Key Upgrade;
    LONG Error;

    if (!*Code)
        return ERROR_SUCCESS;
    if (!Rights.IsValid())
        return ERROR_NOT_ENOUGH_MEMORY;
    StringCchPrintfW(Path, _countof(Path), UPGRADE_KEY L"\\%ls", Code);
    Error = Upgrade.Create(HKEY_LOCAL_MACHINE, Path, KEY_ALL_ACCESS | KEY_WOW64_64KEY, Rights.Get());
    return Error == ERROR_SUCCESS ? Upgrade.SetString(Paths.Squashed, L"") : Error;
}

/* The code stays while another user has the same product with it */
static void RemoveUpgradeCode(PCWSTR Code, const ProductPaths &Paths, const Caller &Who)
{
    Key Codes, Upgrade;
    DWORD Values;

    if (!*Code || IsProductOfUsers(Paths.Squashed, Who.Sid, NULL, Code) ||
        Codes.Open(HKEY_LOCAL_MACHINE, UPGRADE_KEY, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS ||
        Upgrade.Open(Codes.Get(), Code, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS)
    {
        return;
    }
    RegDeleteValueW(Upgrade.Get(), Paths.Squashed);
    if (RegQueryInfoKeyW(Upgrade.Get(), NULL, NULL, NULL, NULL, NULL, NULL, &Values, NULL, NULL, NULL, NULL) ==
        ERROR_SUCCESS && Values == 0)
    {
        Upgrade.Close();
        RegDeleteTreeW(Codes.Get(), Code);
    }
}

/* The strings in the order of the interface */
static bool AreStringsValid(const MSIUSER_PRODUCT &Product, ULONGLONG *Size)
{
    const MSIUSER_STRING *Strings[] =
    {
        &Product.DisplayName, &Product.DisplayVersion, &Product.Publisher, &Product.Comments, &Product.Contact,
        &Product.HelpLink, &Product.HelpTelephone, &Product.InstallLocation, &Product.InstallSource, &Product.Readme,
        &Product.Size, &Product.UrlInfoAbout, &Product.UrlUpdateInfo, &Product.AuthorizedCdfPrefix,
        &Product.ProductId, &Product.RegOwner, &Product.RegCompany,
    };

    *Size = 2048;
    for (const MSIUSER_STRING *String : Strings)
    {
        Text Value(*String);

        if (!Value.Get())
            return false;
        *Size += String->Length * sizeof(WCHAR);
    }
    return true;
}

/* The machine's product stays as it is, unless the user had the product first */
static bool IsLeftToMachine(const ProductPaths &Paths)
{
    return IsProductOfMachine(Paths.Squashed) && !HasUserProduct(Paths);
}

static LONG RegisterProduct(const MSIUSER_PRODUCT &Product, const Caller &Who, const ProductPaths &Paths,
                            PCWSTR Package, ULONGLONG TextSize)
{
    const REGSAM View = Product.Platform == MsiUserPlatformX86 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
    WCHAR Products[256], OldPackage[MAX_PATH] = L"", Code[64] = L"", OldCode[64] = L"";
    Security Rights(KEY_SDDL);
    Key User, Staged, Previous, Entry;
    bool Replaces, OfMachine, HadEntry, Moved = false;
    LONG Error;

    if (!Rights.IsValid())
        return ERROR_NOT_ENOUGH_MEMORY;
    if (IsLeftToMachine(Paths))
        return ERROR_ACCESS_DENIED;
    OfMachine = IsProductOfMachine(Paths.Squashed);
    HadEntry = OpenUninstallKey(Paths, View, Entry) != ERROR_FILE_NOT_FOUND;
    if (!OfMachine && HadEntry &&
        (!IsProductOfUsers(Paths.Squashed, NULL) || !IsOwnUninstallEntry(Paths, View)))
    {
        return ERROR_ALREADY_EXISTS;
    }
    Entry.Close();
    StringCchPrintfW(Products, _countof(Products), USERDATA_KEY L"\\%ls\\Products", Who.Sid);
    Replaces = HasUserProduct(Paths);
    if ((!Replaces && CountSubkeys(Products) >= MaxProducts) || !ReserveText(Who, TextSize))
        return ERROR_NOT_ENOUGH_QUOTA;

    Error = User.Create(HKEY_LOCAL_MACHINE, Paths.User, KEY_ALL_ACCESS | KEY_WOW64_64KEY, Rights.Get());
    if (Error != ERROR_SUCCESS)
        return Error;
    if (Previous.Open(User.Get(), L"InstallProperties", KEY_READ | KEY_WOW64_64KEY) == ERROR_SUCCESS)
    {
        Previous.GetString(L"LocalPackage", OldPackage, _countof(OldPackage));
        Previous.GetString(L"UpgradeCode", OldCode, _countof(OldCode));
    }
    Previous.Close();
    if (OfMachine)
        StringCchCopyW(Code, _countof(Code), OldCode);
    else if (!IsNullGuid(Product.UpgradeCode))
        SquashGuid(Product.UpgradeCode, Code);

    RegDeleteTreeW(User.Get(), L"InstallProperties.new");
    RegDeleteTreeW(User.Get(), L"InstallProperties.old");
    Error = Staged.Create(User.Get(), L"InstallProperties.new", KEY_ALL_ACCESS | KEY_WOW64_64KEY, Rights.Get());
    if (Error == ERROR_SUCCESS)
        Error = WriteProductValues(Staged, Product, Paths);
    if (Error == ERROR_SUCCESS)
        Error = Staged.SetString(L"LocalPackage", Package);
    if (Error == ERROR_SUCCESS)
        Error = Staged.SetString(L"UpgradeCode", Code);
    Staged.Close();
    if (Error == ERROR_SUCCESS && Replaces)
    {
        Error = RegRenameKey(User.Get(), L"InstallProperties", L"InstallProperties.old");
        Moved = Error == ERROR_SUCCESS;
    }
    if (Error == ERROR_SUCCESS)
        Error = RegRenameKey(User.Get(), L"InstallProperties.new", L"InstallProperties");
    if (Error == ERROR_SUCCESS)
        Error = Staged.Open(User.Get(), L"InstallProperties", KEY_READ | KEY_WOW64_64KEY);
    if (Error == ERROR_SUCCESS && !OfMachine)
        Error = WriteUninstallEntry(Staged, Paths, View);
    Staged.Close();
    if (Error == ERROR_SUCCESS)
        Error = SetUpgradeCode(Code, Paths);

    if (Error == ERROR_SUCCESS)
    {
        RegDeleteTreeW(User.Get(), L"InstallProperties.old");
        if (_wcsicmp(OldCode, Code))
            RemoveUpgradeCode(OldCode, Paths, Who);
        if (_wcsicmp(OldPackage, Package))
            DeletePackageCopy(OldPackage, Who);
        return ERROR_SUCCESS;
    }

    RegDeleteTreeW(User.Get(), L"InstallProperties.new");
    if (Moved || !Replaces)
        RegDeleteTreeW(User.Get(), L"InstallProperties");
    if (Moved)
        RegRenameKey(User.Get(), L"InstallProperties.old", L"InstallProperties");
    if (!Replaces)
    {
        User.Close();
        DeleteTree(Products, Paths.Squashed, KEY_WOW64_64KEY);
    }
    if (OfMachine)
        return Error;
    if (HadEntry && (Previous.Open(User.Get(), L"InstallProperties", KEY_READ | KEY_WOW64_64KEY) == ERROR_SUCCESS ||
                     IsProductOfUsers(Paths.Squashed, Who.Sid, &Previous)) && Previous.Get())
    {
        WriteUninstallEntry(Previous, Paths, View);
    }
    else if (!HadEntry)
    {
        DeleteTree(UNINSTALL_KEY, Paths.Guid, View);
    }
    return Error;
}

static LONG SetComponents(const ProductPaths &Paths, const Caller &Who, DWORD Count,
                          const MSIUSER_COMPONENT *Components)
{
    WCHAR Path[256], Squashed[33];
    Security Rights(KEY_SDDL);
    Key Parent, Component;
    ULONGLONG Size = 0;
    DWORD Values, Existing;
    LONG Error;

    if (!Rights.IsValid())
        return ERROR_NOT_ENOUGH_MEMORY;
    if (IsLeftToMachine(Paths))
        return ERROR_ACCESS_DENIED;
    for (DWORD i = 0; i < Count; i++)
    {
        Text Value(Components[i].KeyPath);

        if (!Value.Get() || IsNullGuid(Components[i].ComponentId) ||
            (Components[i].Flags & ~(MSIUSER_COMPONENT_REMOVE | MSIUSER_COMPONENT_PERMANENT)))
        {
            return ERROR_INVALID_PARAMETER;
        }
        if (!(Components[i].Flags & MSIUSER_COMPONENT_REMOVE))
            Size += 2 * (Components[i].KeyPath.Length + 33) * sizeof(WCHAR);
    }
    if (Size && !ReserveText(Who, Size))
        return ERROR_NOT_ENOUGH_QUOTA;

    StringCchPrintfW(Path, _countof(Path), USERDATA_KEY L"\\%ls\\Components", Who.Sid);
    Error = Parent.Create(HKEY_LOCAL_MACHINE, Path, KEY_ALL_ACCESS | KEY_WOW64_64KEY, Rights.Get());
    if (Error != ERROR_SUCCESS)
        return Error;
    Existing = CountSubkeys(Path);

    for (DWORD i = 0; i < Count; i++)
    {
        SquashGuid(Components[i].ComponentId, Squashed);
        if (Components[i].Flags & MSIUSER_COMPONENT_REMOVE)
        {
            if (Component.Open(Parent.Get(), Squashed, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS)
                continue;
            RegDeleteValueW(Component.Get(), Paths.Squashed);
            Error = RegQueryInfoKeyW(Component.Get(), NULL, NULL, NULL, NULL, NULL, NULL, &Values,
                                     NULL, NULL, NULL, NULL);
            Component.Close();
            if (Error == ERROR_SUCCESS && Values == 0)
                RegDeleteTreeW(Parent.Get(), Squashed);
            continue;
        }

        Text Value(Components[i].KeyPath);
        if (!Value.Get())
            return ERROR_NOT_ENOUGH_MEMORY;
        if (Component.Open(Parent.Get(), Squashed, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS)
        {
            if (Existing >= MaxComponents)
                return ERROR_NOT_ENOUGH_QUOTA;
            Error = Component.Create(Parent.Get(), Squashed, KEY_ALL_ACCESS | KEY_WOW64_64KEY, Rights.Get());
            if (Error != ERROR_SUCCESS)
                return Error;
            Existing++;
        }
        Error = RegQueryInfoKeyW(Component.Get(), NULL, NULL, NULL, NULL, NULL, NULL, &Values, NULL, NULL, NULL, NULL);
        if (Error == ERROR_SUCCESS && Values >= MaxProducts)
            Error = ERROR_NOT_ENOUGH_QUOTA;
        if (Error == ERROR_SUCCESS)
            Error = Component.SetString(Paths.Squashed, Value.Get());
        if (Error == ERROR_SUCCESS && (Components[i].Flags & MSIUSER_COMPONENT_PERMANENT))
            Error = Component.SetString(L"00000000000000000000000000000000", Value.Get());
        if (Error != ERROR_SUCCESS)
            return Error;
    }
    return ERROR_SUCCESS;
}

static void RemoveComponents(const ProductPaths &Paths, const Caller &Who)
{
    WCHAR Path[256], Name[64];
    Key Parent, Component;
    DWORD Length, Values, Index = 0;

    StringCchPrintfW(Path, _countof(Path), USERDATA_KEY L"\\%ls\\Components", Who.Sid);
    if (Parent.Open(HKEY_LOCAL_MACHINE, Path, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS)
        return;
    for (;;)
    {
        Length = _countof(Name);
        if (RegEnumKeyExW(Parent.Get(), Index++, Name, &Length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            return;
        if (Component.Open(Parent.Get(), Name, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS ||
            RegDeleteValueW(Component.Get(), Paths.Squashed) != ERROR_SUCCESS)
        {
            continue;
        }
        if (RegQueryInfoKeyW(Component.Get(), NULL, NULL, NULL, NULL, NULL, NULL, &Values, NULL, NULL, NULL, NULL) ==
            ERROR_SUCCESS && Values == 0)
        {
            Component.Close();
            if (RegDeleteTreeW(Parent.Get(), Name) == ERROR_SUCCESS)
                Index--;
        }
    }
}

static LONG RemoveProduct(const ProductPaths &Paths, const Caller &Who)
{
    WCHAR Products[256], Package[MAX_PATH] = L"", Code[64] = L"";
    Key User, Properties;
    LONG Error;

    RemoveComponents(Paths, Who);
    Error = User.Open(HKEY_LOCAL_MACHINE, Paths.User, KEY_READ | KEY_WOW64_64KEY);
    if (Error == ERROR_FILE_NOT_FOUND)
        return ERROR_UNKNOWN_PRODUCT;
    if (Error != ERROR_SUCCESS)
        return Error;
    if (Properties.Open(User.Get(), L"InstallProperties", KEY_READ | KEY_WOW64_64KEY) == ERROR_SUCCESS)
    {
        Properties.GetString(L"LocalPackage", Package, _countof(Package));
        Properties.GetString(L"UpgradeCode", Code, _countof(Code));
    }
    Properties.Close();
    User.Close();

    /* The entry goes first: an entry without a product would refuse the next registration */
    if (!IsProductOfMachine(Paths.Squashed) && !IsProductOfUsers(Paths.Squashed, Who.Sid))
    {
        for (REGSAM View : Views)
        {
            if (IsOwnUninstallEntry(Paths, View))
                DeleteTree(UNINSTALL_KEY, Paths.Guid, View);
        }
    }
    if (!IsProductOfMachine(Paths.Squashed))
        RemoveUpgradeCode(Code, Paths, Who);

    StringCchPrintfW(Products, _countof(Products), USERDATA_KEY L"\\%ls\\Products", Who.Sid);
    Error = DeleteTree(Products, Paths.Squashed, KEY_WOW64_64KEY);
    if (Error != ERROR_SUCCESS)
        return Error;
    DeletePackageCopy(Package, Who);
    return ERROR_SUCCESS;
}

extern "C" DWORD __stdcall RMsiUserRegisterProduct(handle_t hBinding, MSIUSER_PRODUCT *Product)
{
    WCHAR Package[MAX_PATH];
    ULONGLONG TextSize;
    SYSTEM_INFO Info;
    Caller Who;
    DWORD Error;

    Error = IdentifyCaller(hBinding, &Who);
    if (Error != ERROR_SUCCESS)
        return Error;
    if (IsNullGuid(Product->ProductCode) || (Product->Flags & ~MSIUSER_FLAGS) ||
        (Product->Platform != MsiUserPlatformX86 && Product->Platform != MsiUserPlatformX64))
    {
        return ERROR_INVALID_PARAMETER;
    }
    GetNativeSystemInfo(&Info);
    if (Product->Platform == MsiUserPlatformX64 && Info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL)
        return ERROR_INSTALL_PLATFORM_UNSUPPORTED;

    Text Source(Product->Package);
    if (!Source.Get() || !*Source.Get() || !AreStringsValid(*Product, &TextSize))
        return ERROR_INVALID_PARAMETER;

    Turn Mine(Who);
    if (!Mine.IsMine())
        return ERROR_INSTALL_ALREADY_RUNNING;
    ProductPaths Paths(Product->ProductCode, Who);
    if (IsLeftToMachine(Paths))
        return ERROR_ACCESS_DENIED;
    Error = CopyPackage(hBinding, Source.Get(), Who, Paths, Package);
    if (Error != ERROR_SUCCESS)
        return Error;

    Lock Guard;
    Error = RegisterProduct(*Product, Who, Paths, Package, TextSize);
    if (Error != ERROR_SUCCESS)
        DeletePackageCopy(Package, Who);
    return Error;
}

extern "C" DWORD __stdcall RMsiUserSetComponents(handle_t hBinding, GUID *ProductCode, DWORD Count,
                                                 MSIUSER_COMPONENT *Components)
{
    Caller Who;
    DWORD Error = IdentifyCaller(hBinding, &Who);

    if (Error != ERROR_SUCCESS)
        return Error;
    if (IsNullGuid(*ProductCode) || Count == 0 || Count > MSIUSER_MAX_BATCH)
        return ERROR_INVALID_PARAMETER;

    ProductPaths Paths(*ProductCode, Who);
    Turn Mine(Who);
    if (!Mine.IsMine())
        return ERROR_INSTALL_ALREADY_RUNNING;
    Lock Guard;
    return SetComponents(Paths, Who, Count, Components);
}

extern "C" DWORD __stdcall RMsiUserSetFeatures(handle_t hBinding, GUID *ProductCode, DWORD Count,
                                               MSIUSER_FEATURE *Features)
{
    WCHAR Path[256];
    Security Rights(KEY_SDDL);
    Caller Who;
    Key Parent;
    ULONGLONG Size = 0;
    DWORD Values, Error = IdentifyCaller(hBinding, &Who);

    if (Error != ERROR_SUCCESS)
        return Error;
    if (IsNullGuid(*ProductCode) || Count == 0 || Count > MSIUSER_MAX_BATCH)
        return ERROR_INVALID_PARAMETER;
    if (!Rights.IsValid())
        return ERROR_NOT_ENOUGH_MEMORY;

    ProductPaths Paths(*ProductCode, Who);
    for (DWORD i = 0; i < Count; i++)
    {
        Text Name(Features[i].Name), Value(Features[i].Components);

        if (!Name.Get() || !*Name.Get() || Features[i].Name.Length > MaxValueName || !Value.Get())
            return ERROR_INVALID_PARAMETER;
        Size += (Features[i].Name.Length + Features[i].Components.Length + 1) * sizeof(WCHAR);
    }

    Turn Mine(Who);
    if (!Mine.IsMine())
        return ERROR_INSTALL_ALREADY_RUNNING;
    Lock Guard;
    if (!HasUserProduct(Paths))
        return ERROR_UNKNOWN_PRODUCT;
    if (!ReserveText(Who, Size))
        return ERROR_NOT_ENOUGH_QUOTA;
    StringCchPrintfW(Path, _countof(Path), L"%ls\\Features", Paths.User);
    Error = Parent.Create(HKEY_LOCAL_MACHINE, Path, KEY_ALL_ACCESS | KEY_WOW64_64KEY, Rights.Get());
    if (Error == ERROR_SUCCESS)
        Error = RegQueryInfoKeyW(Parent.Get(), NULL, NULL, NULL, NULL, NULL, NULL, &Values, NULL, NULL, NULL, NULL);
    if (Error == ERROR_SUCCESS && Values + Count > MaxFeatures)
        Error = ERROR_NOT_ENOUGH_QUOTA;
    for (DWORD i = 0; Error == ERROR_SUCCESS && i < Count; i++)
    {
        Text Name(Features[i].Name), Value(Features[i].Components);

        if (!Name.Get() || !Value.Get())
            Error = ERROR_NOT_ENOUGH_MEMORY;
        else
            Error = Parent.SetString(Name.Get(), Value.Get());
    }
    return Error;
}

extern "C" DWORD __stdcall RMsiUserRemoveProduct(handle_t hBinding, GUID *ProductCode)
{
    Caller Who;
    DWORD Error = IdentifyCaller(hBinding, &Who);

    if (Error != ERROR_SUCCESS)
        return Error;
    if (IsNullGuid(*ProductCode))
        return ERROR_INVALID_PARAMETER;

    ProductPaths Paths(*ProductCode, Who);
    Turn Mine(Who);
    if (!Mine.IsMine())
        return ERROR_INSTALL_ALREADY_RUNNING;
    Lock Guard;
    return RemoveProduct(Paths, Who);
}

class CodesOfProducts
{
public:
    CodesOfProducts() : m_First(NULL), m_IsRead(false), m_IsComplete(false) {}
    ~CodesOfProducts()
    {
        while (m_First)
        {
            Code *Next = m_First->Next;
            HeapFree(GetProcessHeap(), 0, m_First);
            m_First = Next;
        }
    }
    CodesOfProducts(const CodesOfProducts &) = delete;
    CodesOfProducts &operator=(const CodesOfProducts &) = delete;
    /* An empty string without a code, NULL when the codes cannot be read */
    PCWSTR Find(PCWSTR Product)
    {
        if (!m_IsRead)
            m_IsComplete = Read();
        m_IsRead = true;
        for (const Code *Entry = m_First; Entry; Entry = Entry->Next)
        {
            if (!_wcsicmp(Entry->Product, Product))
                return Entry->Name;
        }
        return m_IsComplete ? L"" : NULL;
    }

private:
    struct Code { Code *Next; WCHAR Name[40], Product[40]; } *m_First;
    bool m_IsRead, m_IsComplete;

    bool Read()
    {
        WCHAR Name[40], Product[40];
        Code **Last = &m_First;
        Key Codes, Upgrade;
        DWORD Length;
        LONG Error;

        Error = Codes.Open(HKEY_LOCAL_MACHINE, UPGRADE_KEY, KEY_READ | KEY_WOW64_64KEY);
        if (Error != ERROR_SUCCESS)
            return Error == ERROR_FILE_NOT_FOUND;
        for (DWORD i = 0;; i++)
        {
            Length = _countof(Name);
            Error = RegEnumKeyExW(Codes.Get(), i, Name, &Length, NULL, NULL, NULL, NULL);
            if (Error == ERROR_MORE_DATA)
                continue;
            if (Error != ERROR_SUCCESS)
                return Error == ERROR_NO_MORE_ITEMS;
            if (Upgrade.Open(Codes.Get(), Name, KEY_READ | KEY_WOW64_64KEY) != ERROR_SUCCESS)
                return false;
            for (DWORD j = 0;; j++)
            {
                Length = _countof(Product);
                Error = RegEnumValueW(Upgrade.Get(), j, Product, &Length, NULL, NULL, NULL, NULL);
                if (Error == ERROR_MORE_DATA)
                    continue;
                if (Error == ERROR_NO_MORE_ITEMS)
                    break;
                if (Error != ERROR_SUCCESS)
                    return false;
                *Last = static_cast<Code *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Code)));
                if (!*Last)
                    return false;
                StringCchCopyW((*Last)->Name, _countof((*Last)->Name), Name);
                StringCchCopyW((*Last)->Product, _countof((*Last)->Product), Product);
                Last = &(*Last)->Next;
            }
        }
    }
};

/* Products that an older msi.dll registered have no such value */
static void AddUpgradeCode(const Key &Product, PCWSTR Squashed, CodesOfProducts &Codes)
{
    Key Properties;
    PCWSTR Code;

    if (Properties.Open(Product.Get(), L"InstallProperties", KEY_READ | KEY_SET_VALUE | KEY_WOW64_64KEY) == ERROR_SUCCESS &&
        RegQueryValueExW(Properties.Get(), L"UpgradeCode", NULL, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND)
    {
        Code = Codes.Find(Squashed);
        if (Code)
            Properties.SetString(L"UpgradeCode", Code);
    }
}

/* Ends what a stopped service left: half-written properties and copies that no product names */
static void CleanUp()
{
    CodesOfProducts Codes;
    WCHAR Sid[MaxSidText], Name[64], Path[256], Package[MAX_PATH], Folder[MAX_PATH];
    WIN32_FIND_DATAW Data;
    Key Users, Products, Product, Properties;
    DWORD Length;
    HANDLE Find;
    struct Named { Named *Next; WCHAR Path[MAX_PATH]; } *Known = NULL, *Entry;
    bool Complete = true;
    LONG Error;

    if (!GetInstallerFolder(Folder, _countof(Folder)))
        return;
    Length = Users.Open(HKEY_LOCAL_MACHINE, USERDATA_KEY, KEY_READ | KEY_WOW64_64KEY);
    if (Length != ERROR_SUCCESS && Length != ERROR_FILE_NOT_FOUND)
        return;
    for (DWORD i = 0; Users.Get(); i++)
    {
        Length = _countof(Sid);
        Error = RegEnumKeyExW(Users.Get(), i, Sid, &Length, NULL, NULL, NULL, NULL);
        if (Error != ERROR_SUCCESS)
        {
            Complete = Complete && Error == ERROR_NO_MORE_ITEMS;
            break;
        }
        StringCchPrintfW(Path, _countof(Path), L"%ls\\Products", Sid);
        Error = Products.Open(Users.Get(), Path, KEY_ALL_ACCESS | KEY_WOW64_64KEY);
        if (Error != ERROR_SUCCESS)
        {
            Complete = Complete && Error == ERROR_FILE_NOT_FOUND;
            continue;
        }
        for (DWORD j = 0;; j++)
        {
            Length = _countof(Name);
            Error = RegEnumKeyExW(Products.Get(), j, Name, &Length, NULL, NULL, NULL, NULL);
            if (Error != ERROR_SUCCESS)
            {
                Complete = Complete && Error == ERROR_NO_MORE_ITEMS;
                break;
            }
            if (Product.Open(Products.Get(), Name, KEY_ALL_ACCESS | KEY_WOW64_64KEY) != ERROR_SUCCESS)
            {
                Complete = false;
                continue;
            }
            if (Properties.Open(Product.Get(), L"InstallProperties", KEY_READ | KEY_WOW64_64KEY) != ERROR_SUCCESS)
            {
                RegRenameKey(Product.Get(), L"InstallProperties.old", L"InstallProperties");
                Error = Properties.Open(Product.Get(), L"InstallProperties", KEY_READ | KEY_WOW64_64KEY);
                Complete = Complete && (Error == ERROR_SUCCESS || Error == ERROR_FILE_NOT_FOUND);
            }
            RegDeleteTreeW(Product.Get(), L"InstallProperties.new");
            if (!Properties.Get())
                continue;
            RegDeleteTreeW(Product.Get(), L"InstallProperties.old");
            if (_wcsicmp(Sid, MACHINE_SID))
                AddUpgradeCode(Product, Name, Codes);
            if (!Properties.GetString(L"LocalPackage", Package, _countof(Package)))
                continue;
            Entry = static_cast<Named *>(HeapAlloc(GetProcessHeap(), 0, sizeof(*Entry)));
            if (!Entry)
            {
                Complete = false;
                continue;
            }
            StringCchCopyW(Entry->Path, _countof(Entry->Path), Package);
            Entry->Next = Known;
            Known = Entry;
        }
    }

    StringCchPrintfW(Path, _countof(Path), L"%lsu????????.msi", Folder);
    Find = Complete ? FindFirstFileW(Path, &Data) : INVALID_HANDLE_VALUE;
    if (Find != INVALID_HANDLE_VALUE)
    {
        do
        {
            StringCchPrintfW(Package, _countof(Package), L"%ls%ls", Folder, Data.cFileName);
            for (Entry = Known; Entry && _wcsicmp(Entry->Path, Package); Entry = Entry->Next);
            if (!Entry)
                IsDeleted(Package);
        } while (FindNextFileW(Find, &Data));
        FindClose(Find);
    }
    while (Known)
    {
        Entry = Known->Next;
        HeapFree(GetProcessHeap(), 0, Known);
        Known = Entry;
    }
}

extern "C" DWORD StartUserProductServer(void)
{
    RPC_STATUS Status;

    InitializeCriticalSection(&RegistrationLock);
    CleanUp();
    Status = RpcServerUseProtseqEpW(reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"ncalrpc")),
                                    RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                    reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(MSIUSER_ENDPOINT)), NULL);
    if (Status != RPC_S_OK && Status != RPC_S_DUPLICATE_ENDPOINT)
        return Status;
    Status = RpcServerRegisterIf2(IMsiUser_v1_0_s_ifspec, NULL, NULL, RPC_IF_ALLOW_LOCAL_ONLY,
                                  RPC_C_LISTEN_MAX_CALLS_DEFAULT, MaxRequestSize, CheckCaller);
    if (Status != RPC_S_OK)
        return Status;
    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, TRUE);
    return Status == RPC_S_ALREADY_LISTENING ? RPC_S_OK : Status;
}

extern "C" void StopUserProductServer(void)
{
    RpcMgmtStopServerListening(NULL);
    RpcServerUnregisterIf(IMsiUser_v1_0_s_ifspec, NULL, TRUE);
    RpcMgmtWaitServerListen();
}
