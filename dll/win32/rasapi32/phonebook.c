/*
 * PROJECT:     LiberNT Remote Access Service
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Enumerate and validate phonebook entries
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <windows.h>
#include <ras.h>
#include <raserror.h>
#include <shlobj.h>
#include <strsafe.h>

#define PBK_NAME_CHARS 32768
#define PBK_MAX_SECTIONS 4096
#define PBK_MAX_BYTES (1024 * 1024)
#define PBK_ALL_USERS 1

typedef struct _PHONEBOOK
{
    WCHAR Path[MAX_PATH + 1];
    WCHAR Names[PBK_NAME_CHARS];
    DWORD Flags;
} PHONEBOOK;

static DWORD
ReadBook(PHONEBOOK *Book, LPCWSTR Path, BOOL Common)
{
    WIN32_FILE_ATTRIBUTE_DATA Info;
    DWORD Length, Sections = 0;
    WCHAR *Name, *Next, *Write;
    WCHAR Value[2];

    if (Path)
    {
        Length = GetFullPathNameW(Path, ARRAYSIZE(Book->Path), Book->Path, NULL);
        if (!Length || Length >= ARRAYSIZE(Book->Path))
            return ERROR_INVALID_NAME;
    }
    else
    {
        if (FAILED(SHGetFolderPathW(NULL, Common ? CSIDL_COMMON_APPDATA : CSIDL_APPDATA,
                                    NULL, SHGFP_TYPE_CURRENT, Book->Path)) ||
            FAILED(StringCchCatW(Book->Path, ARRAYSIZE(Book->Path),
                                 L"\\Microsoft\\Network\\Connections\\Pbk\\rasphone.pbk")))
            return ERROR_CANNOT_OPEN_PHONEBOOK;
    }

    Book->Flags = Common ? PBK_ALL_USERS : 0;
    if (!GetFileAttributesExW(Book->Path, GetFileExInfoStandard, &Info))
    {
        DWORD Error = GetLastError();

        /* Absence means two different things here, and which one depends on who
         * named the file. The two default books are missing on any machine with
         * no RAS entries, so their absence IS no entries. A book the caller
         * named is a path the caller believes in: answering "no entries" for a
         * path that is not there hides the mistake, and RasValidateEntryName
         * would go on to call every name free in a book it never opened, which
         * is the answer that invites a write. */
        if ((Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND) && !Path)
            return ERROR_SUCCESS;
        return ERROR_CANNOT_OPEN_PHONEBOOK;
    }
    if ((Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || Info.nFileSizeHigh ||
        Info.nFileSizeLow > PBK_MAX_BYTES)
        return ERROR_CANNOT_LOAD_PHONEBOOK;

    Length = GetPrivateProfileSectionNamesW(Book->Names, PBK_NAME_CHARS, Book->Path);
    if (Length >= PBK_NAME_CHARS - 2)
        return ERROR_CANNOT_LOAD_PHONEBOOK;

    Write = Book->Names;
    for (Name = Book->Names; *Name; Name = Next)
    {
        Next = Name + wcslen(Name) + 1;
        if (++Sections > PBK_MAX_SECTIONS)
            return ERROR_CANNOT_LOAD_PHONEBOOK;
        if (Next - Name > RAS_MaxEntryName + 1 ||
            !GetPrivateProfileStringW(Name, L"MEDIA", NULL, Value, ARRAYSIZE(Value), Book->Path) ||
            !GetPrivateProfileStringW(Name, L"DEVICE", NULL, Value, ARRAYSIZE(Value), Book->Path))
            continue;
        MoveMemory(Write, Name, (Next - Name) * sizeof(WCHAR));
        Write += Next - Name;
    }
    *Write = 0;
    return ERROR_SUCCESS;
}

static DWORD
ReadBooks(LPCWSTR Path, PHONEBOOK **Books)
{
    DWORD Error;
    PHONEBOOK *Data = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 2 * sizeof(*Data));

    if (!Data)
        return ERROR_NOT_ENOUGH_MEMORY;
    Error = ReadBook(Data, Path, FALSE);
    if (!Error && !Path)
        Error = ReadBook(Data + 1, NULL, TRUE);
    if (Error)
        HeapFree(GetProcessHeap(), 0, Data);
    else
        *Books = Data;
    return Error;
}

/* The structure sizes earlier versions defined, which callers built for
 * them still pass: RASENTRYNAME before Windows 2000 had no flags and no
 * phonebook path, and RASENTRY grew in Windows NT 4.0 SP, 2000 and XP. */
#define RAS_ENTRYNAME_V400(T) FIELD_OFFSET(T, dwFlags)
#define RAS_ENTRY_V400(T) FIELD_OFFSET(T, dwSubEntries)
#define RAS_ENTRY_V401(T) FIELD_OFFSET(T, dwType)
#define RAS_ENTRY_V500(T) FIELD_OFFSET(T, dwfOptions2)

static DWORD
EnumEntries(LPCWSTR Path, void *Buffer, DWORD *Bytes, DWORD *Count, BOOL Ansi)
{
    PHONEBOOK *Books;
    DWORD Size = Ansi ? sizeof(RASENTRYNAMEA) : sizeof(RASENTRYNAMEW);
    DWORD Old = Ansi ? RAS_ENTRYNAME_V400(RASENTRYNAMEA) : RAS_ENTRYNAME_V400(RASENTRYNAMEW);
    DWORD Error, Index, Total = 0, Capacity;
    WCHAR *Name;

    if (!Bytes || !Count)
        return ERROR_INVALID_PARAMETER;
    Capacity = *Bytes;
    if (Buffer && Capacity >= sizeof(DWORD))
    {
        if (*(DWORD *)Buffer != Size && *(DWORD *)Buffer != Old)
            return ERROR_INVALID_SIZE;
        Size = *(DWORD *)Buffer;
    }
    Error = ReadBooks(Path, &Books);
    if (Error)
        return Error;

    for (Index = 0; Index < 2; Index++)
        for (Name = Books[Index].Names; *Name; Name += wcslen(Name) + 1)
            Total++;

    *Bytes = Total * Size;
    *Count = Total;
    if (Total && (!Buffer || Capacity < *Bytes))
        Error = ERROR_BUFFER_TOO_SMALL;
    else
    {
        BYTE *Cursor = Buffer;

        for (Index = 0; Index < 2 && !Error; Index++)
        {
            for (Name = Books[Index].Names; *Name; Name += wcslen(Name) + 1)
            {
                ZeroMemory(Cursor, Size);
                if (Ansi)
                {
                    RASENTRYNAMEA *Entry = (RASENTRYNAMEA *)Cursor;
                    Entry->dwSize = Size;
                    if (Size != Old)
                        Entry->dwFlags = Books[Index].Flags;
                    if (!WideCharToMultiByte(CP_ACP, 0, Name, -1, Entry->szEntryName,
                                             ARRAYSIZE(Entry->szEntryName), NULL, NULL) ||
                        (Size != Old &&
                         !WideCharToMultiByte(CP_ACP, 0, Books[Index].Path, -1, Entry->szPhonebookPath,
                                              ARRAYSIZE(Entry->szPhonebookPath), NULL, NULL)))
                    {
                        Error = GetLastError();
                        break;
                    }
                }
                else
                {
                    RASENTRYNAMEW *Entry = (RASENTRYNAMEW *)Cursor;
                    Entry->dwSize = Size;
                    StringCchCopyW(Entry->szEntryName, ARRAYSIZE(Entry->szEntryName), Name);
                    if (Size != Old)
                    {
                        Entry->dwFlags = Books[Index].Flags;
                        StringCchCopyW(Entry->szPhonebookPath, ARRAYSIZE(Entry->szPhonebookPath), Books[Index].Path);
                    }
                }
                Cursor += Size;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Books);
    return Error;
}

DWORD WINAPI
RasEnumEntriesW(LPCWSTR Reserved, LPCWSTR Path, LPRASENTRYNAMEW Buffer, LPDWORD Bytes, LPDWORD Count)
{
    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    return EnumEntries(Path, Buffer, Bytes, Count, FALSE);
}

DWORD WINAPI
RasEnumEntriesA(LPCSTR Reserved, LPCSTR Path, LPRASENTRYNAMEA Buffer, LPDWORD Bytes, LPDWORD Count)
{
    WCHAR Wide[MAX_PATH + 1];

    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    if (Path && !MultiByteToWideChar(CP_ACP, 0, Path, -1, Wide, ARRAYSIZE(Wide)))
        return ERROR_INVALID_NAME;
    return EnumEntries(Path ? Wide : NULL, Buffer, Bytes, Count, TRUE);
}

static DWORD
FindEntry(LPCWSTR Path, LPCWSTR Entry, WCHAR *BookPath)
{
    PHONEBOOK *Books;
    DWORD Index, Error;
    WCHAR *Name;

    if (!Entry || !*Entry)
        return ERROR_INVALID_NAME;
    for (Index = 0; Entry[Index]; Index++)
        if (Index >= RAS_MaxEntryName || Entry[Index] < 32 || wcschr(L"\\/:*?\"<>|[]", Entry[Index]))
            return ERROR_INVALID_NAME;

    Error = ReadBooks(Path, &Books);
    if (Error)
        return Error;
    for (Index = 0; Index < 2; Index++)
    {
        for (Name = Books[Index].Names; *Name; Name += wcslen(Name) + 1)
        {
            if (!lstrcmpiW(Name, Entry))
            {
                if (BookPath)
                    CopyMemory(BookPath, Books[Index].Path, sizeof(Books[Index].Path));
                goto Done;
            }
        }
    }
    Error = ERROR_CANNOT_FIND_PHONEBOOK_ENTRY;
Done:
    HeapFree(GetProcessHeap(), 0, Books);
    return Error;
}

static DWORD
CheckEntryA(LPCSTR Path, LPCSTR Entry, BOOL Delete)
{
    WCHAR Wide[MAX_PATH + 1], Name[RAS_MaxEntryName + 1];

    if (!Entry || !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Entry, -1, Name, ARRAYSIZE(Name)) ||
        (Path && !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Path, -1, Wide, ARRAYSIZE(Wide))))
        return ERROR_INVALID_NAME;
    return Delete ? RasDeleteEntryW(Path ? Wide : NULL, Name) :
                    RasValidateEntryNameW(Path ? Wide : NULL, Name);
}

DWORD WINAPI
RasValidateEntryNameW(LPCWSTR Path, LPCWSTR Entry)
{
    DWORD Error = FindEntry(Path, Entry, NULL);
    if (Error == ERROR_CANNOT_FIND_PHONEBOOK_ENTRY)
        return ERROR_SUCCESS;
    return Error ? Error : ERROR_ALREADY_EXISTS;
}

DWORD WINAPI
RasValidateEntryNameA(LPCSTR Path, LPCSTR Entry)
{
    return CheckEntryA(Path, Entry, FALSE);
}

DWORD WINAPI
RasDeleteEntryW(LPCWSTR Path, LPCWSTR Entry)
{
    WCHAR Book[MAX_PATH + 1];
    DWORD Error = FindEntry(Path, Entry, Book);
    if (Error)
        return Error;
    return WritePrivateProfileStringW(Entry, NULL, NULL, Book) ? ERROR_SUCCESS : ERROR_CANNOT_WRITE_PHONEBOOK;
}

DWORD WINAPI
RasDeleteEntryA(LPCSTR Path, LPCSTR Entry)
{
    return CheckEntryA(Path, Entry, TRUE);
}

static DWORD
ReadNumber(LPCWSTR Book, LPCWSTR Name, LPCWSTR Field, DWORD *Number)
{
    WCHAR Text[12];
    DWORD Index, Value = 0;
    DWORD Length = GetPrivateProfileStringW(Name, Field, L"0", Text, ARRAYSIZE(Text), Book);
    if (!Length || Length >= ARRAYSIZE(Text) - 1)
        return ERROR_CORRUPT_PHONEBOOK;
    for (Index = 0; Index < Length; Index++)
    {
        DWORD Digit = Text[Index] - L'0';
        if (Digit > 9 || Value > (MAXDWORD - Digit) / 10)
            return ERROR_CORRUPT_PHONEBOOK;
        Value = Value * 10 + Digit;
    }
    *Number = Value;
    return ERROR_SUCCESS;
}

static DWORD
ReadProperties(LPCWSTR Book, LPCWSTR Name, RASENTRYW *Entry)
{
    WCHAR Device[RAS_MaxDeviceName + 2], Phone[RAS_MaxPhoneNumber + 2];
    DWORD Error = ReadNumber(Book, Name, L"Type", &Entry->dwType);

    if (Error)
        return Error;
    if (GetPrivateProfileStringW(Name, L"DEVICE", NULL, Device, ARRAYSIZE(Device), Book) >=
        ARRAYSIZE(Entry->szDeviceName) || !Device[0])
        return ERROR_CORRUPT_PHONEBOOK;
    if (GetPrivateProfileStringW(Name, L"PhoneNumber", L"", Phone, ARRAYSIZE(Phone), Book) >=
        ARRAYSIZE(Entry->szLocalPhoneNumber))
        return ERROR_CORRUPT_PHONEBOOK;
    if (!Entry->dwType)
    {
        if (!lstrcmpiW(Device, L"vpn"))
            Entry->dwType = RASET_Vpn;
        else if (!lstrcmpiW(Device, L"modem"))
            Entry->dwType = RASET_Phone;
    }
    if (Entry->dwType != RASET_Vpn && Entry->dwType != RASET_Phone)
        return ERROR_NOT_SUPPORTED;
    Entry->dwSize = sizeof(*Entry);
    StringCchCopyW(Entry->szDeviceType, ARRAYSIZE(Entry->szDeviceType),
                   Entry->dwType == RASET_Vpn ? L"vpn" : L"modem");
    StringCchCopyW(Entry->szDeviceName, ARRAYSIZE(Entry->szDeviceName), Device);
    StringCchCopyW(Entry->szLocalPhoneNumber, ARRAYSIZE(Entry->szLocalPhoneNumber), Phone);
    Error = ReadNumber(Book, Name, L"CountryID", &Entry->dwCountryID);
    if (!Error)
        Error = ReadNumber(Book, Name, L"CountryCode", &Entry->dwCountryCode);
    if (!Error)
        Error = ReadNumber(Book, Name, L"DataEncryption", &Entry->dwEncryptionType);
    if (!Error && Entry->dwType == RASET_Vpn)
        Error = ReadNumber(Book, Name, L"VpnStrategy", &Entry->dwVpnStrategy);
    return Error;
}

static DWORD
GetProperties(LPCWSTR Path, LPCWSTR Name, void *Output, DWORD *Size, DWORD *DeviceSize,
              BOOL Ansi, WCHAR *Resolved)
{
    WCHAR Book[MAX_PATH + 1];
    RASENTRYW Entry = {0};
    RASENTRYA Narrow = {0};
    DWORD Required = Ansi ? sizeof(Narrow) : sizeof(Entry), Capacity, Error;

    if (!Size || !Name || !Name[0])
        return ERROR_INVALID_PARAMETER;
    Capacity = *Size;
    if (Output && Capacity >= sizeof(DWORD))
    {
        DWORD Given = *(DWORD *)Output;
        if (Given != Required &&
            (Ansi ? Given != RAS_ENTRY_V400(RASENTRYA) && Given != RAS_ENTRY_V401(RASENTRYA) &&
                    Given != RAS_ENTRY_V500(RASENTRYA) :
                    Given != RAS_ENTRY_V400(RASENTRYW) && Given != RAS_ENTRY_V401(RASENTRYW) &&
                    Given != RAS_ENTRY_V500(RASENTRYW)))
            return ERROR_INVALID_SIZE;
        /* An older structure gets the fields it has */
        Required = Given;
    }
    Error = FindEntry(Path, Name, Book);
    if (Error)
        return Error;
    Error = ReadProperties(Book, Name, &Entry);
    if (Error)
        return Error;
    if (Resolved)
        CopyMemory(Resolved, Book, sizeof(Book));
    *Size = Required;
    if (DeviceSize)
        *DeviceSize = 0;
    if (!Output || Capacity < Required)
        return ERROR_BUFFER_TOO_SMALL;
    if (!Ansi)
    {
        Entry.dwSize = Required;
        CopyMemory(Output, &Entry, Required);
        return ERROR_SUCCESS;
    }
    Narrow.dwSize = Required;
    Narrow.dwType = Entry.dwType;
    Narrow.dwCountryID = Entry.dwCountryID;
    Narrow.dwCountryCode = Entry.dwCountryCode;
    Narrow.dwEncryptionType = Entry.dwEncryptionType;
    Narrow.dwVpnStrategy = Entry.dwVpnStrategy;
    if (!WideCharToMultiByte(CP_ACP, 0, Entry.szDeviceType, -1, Narrow.szDeviceType,
                             ARRAYSIZE(Narrow.szDeviceType), NULL, NULL) ||
        !WideCharToMultiByte(CP_ACP, 0, Entry.szDeviceName, -1, Narrow.szDeviceName,
                             ARRAYSIZE(Narrow.szDeviceName), NULL, NULL) ||
        !WideCharToMultiByte(CP_ACP, 0, Entry.szLocalPhoneNumber, -1, Narrow.szLocalPhoneNumber,
                             ARRAYSIZE(Narrow.szLocalPhoneNumber), NULL, NULL))
        return GetLastError();
    CopyMemory(Output, &Narrow, Required);
    return ERROR_SUCCESS;
}

DWORD WINAPI
RasGetEntryPropertiesW(LPCWSTR Path, LPCWSTR Name, LPRASENTRYW Entry, LPDWORD Size,
                       LPBYTE Device, LPDWORD DeviceSize)
{
    UNREFERENCED_PARAMETER(Device);
    return GetProperties(Path, Name, Entry, Size, DeviceSize, FALSE, NULL);
}

DWORD WINAPI
RasGetEntryPropertiesA(LPCSTR Path, LPCSTR Name, LPRASENTRYA Entry, LPDWORD Size,
                       LPBYTE Device, LPDWORD DeviceSize)
{
    WCHAR Wide[MAX_PATH + 1], Section[RAS_MaxEntryName + 1];
    UNREFERENCED_PARAMETER(Device);
    if (!Name)
        return ERROR_INVALID_PARAMETER;
    if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Name, -1, Section, ARRAYSIZE(Section)) ||
        (Path && !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Path, -1, Wide, ARRAYSIZE(Wide))))
        return ERROR_INVALID_NAME;
    return GetProperties(Path ? Wide : NULL, Section, Entry, Size, DeviceSize, TRUE, NULL);
}

static BOOL
ValidPhone(LPCWSTR Phone)
{
    size_t Length;
    if (FAILED(StringCchLengthW(Phone, RAS_MaxPhoneNumber + 1, &Length)) ||
        !Length || Phone[0] == L' ' || Phone[Length - 1] == L' ')
        return FALSE;
    while (*Phone)
    {
        if (*Phone < 32 || *Phone == L'"' || *Phone == L'\'')
            return FALSE;
        Phone++;
    }
    return TRUE;
}

DWORD WINAPI
RasSetEntryPropertiesW(LPCWSTR Path, LPCWSTR Name, LPRASENTRYW Entry, DWORD Size,
                       LPBYTE Device, DWORD DeviceSize)
{
    WCHAR Book[MAX_PATH + 1];
    RASENTRYW Current = {0};
    DWORD Error;

    if (!Entry || !Name || !Name[0])
        return ERROR_INVALID_PARAMETER;
    if (Size < sizeof(*Entry) || Entry->dwSize != sizeof(*Entry))
        return ERROR_INVALID_SIZE;
    if (Size != sizeof(*Entry) || Device || DeviceSize || Entry->dwAlternateOffset)
        return ERROR_NOT_SUPPORTED;
    if (!ValidPhone(Entry->szLocalPhoneNumber))
        return ERROR_INVALID_PARAMETER;
    Error = FindEntry(Path, Name, Book);
    if (Error)
        return Error == ERROR_CANNOT_FIND_PHONEBOOK_ENTRY ? ERROR_NOT_SUPPORTED : Error;
    Error = ReadProperties(Book, Name, &Current);
    if (Error)
        return Error;
    CopyMemory(Current.szLocalPhoneNumber, Entry->szLocalPhoneNumber, sizeof(Current.szLocalPhoneNumber));
    if (memcmp(&Current, Entry, sizeof(Current)))
        return ERROR_NOT_SUPPORTED;
    if (!WritePrivateProfileStringW(Name, L"PhoneNumber", Entry->szLocalPhoneNumber, Book))
        return ERROR_CANNOT_WRITE_PHONEBOOK;
    return ERROR_SUCCESS;
}

DWORD WINAPI
RasSetEntryPropertiesA(LPCSTR Path, LPCSTR Name, LPRASENTRYA Entry, DWORD Size,
                       LPBYTE Device, DWORD DeviceSize)
{
    WCHAR Wide[MAX_PATH + 1], Section[RAS_MaxEntryName + 1];
    RASENTRYA Current = {0};
    WCHAR Book[MAX_PATH + 1], Phone[RAS_MaxPhoneNumber + 1];
    DWORD Bytes = sizeof(Current), Error;

    if (!Entry || !Name || !Name[0])
        return ERROR_INVALID_PARAMETER;
    if (Size < sizeof(*Entry) || Entry->dwSize != sizeof(*Entry))
        return ERROR_INVALID_SIZE;
    if (Size != sizeof(*Entry) || Device || DeviceSize || Entry->dwAlternateOffset)
        return ERROR_NOT_SUPPORTED;
    if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Name, -1, Section, ARRAYSIZE(Section)) ||
        (Path && !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Path, -1, Wide, ARRAYSIZE(Wide))))
        return ERROR_INVALID_NAME;
    Current.dwSize = sizeof(Current);
    Error = GetProperties(Path ? Wide : NULL, Section, &Current, &Bytes, NULL, TRUE, Book);
    if (Error)
        return Error == ERROR_CANNOT_FIND_PHONEBOOK_ENTRY ? ERROR_NOT_SUPPORTED : Error;
    CopyMemory(Current.szLocalPhoneNumber, Entry->szLocalPhoneNumber, sizeof(Current.szLocalPhoneNumber));
    if (memcmp(&Current, Entry, sizeof(Current)))
        return ERROR_NOT_SUPPORTED;
    if (!memchr(Entry->szLocalPhoneNumber, 0, sizeof(Entry->szLocalPhoneNumber)) ||
        !MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, Entry->szLocalPhoneNumber, -1,
                             Phone, ARRAYSIZE(Phone)) || !ValidPhone(Phone))
        return ERROR_INVALID_PARAMETER;
    if (!WritePrivateProfileStringW(Section, L"PhoneNumber", Phone, Book))
        return ERROR_CANNOT_WRITE_PHONEBOOK;
    return ERROR_SUCCESS;
}
