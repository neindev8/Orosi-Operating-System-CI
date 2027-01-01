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
        if (Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND)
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

static DWORD
EnumEntries(LPCWSTR Path, void *Buffer, DWORD *Bytes, DWORD *Count, BOOL Ansi)
{
    PHONEBOOK *Books;
    DWORD Size = Ansi ? sizeof(RASENTRYNAMEA) : sizeof(RASENTRYNAMEW);
    DWORD Error, Index, Total = 0, Capacity;
    WCHAR *Name;

    if (!Bytes || !Count)
        return ERROR_INVALID_PARAMETER;
    Capacity = *Bytes;
    if (Buffer && Capacity >= sizeof(DWORD) && *(DWORD *)Buffer != Size)
        return ERROR_INVALID_SIZE;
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
                    Entry->dwFlags = Books[Index].Flags;
                    if (!WideCharToMultiByte(CP_ACP, 0, Name, -1, Entry->szEntryName,
                                             ARRAYSIZE(Entry->szEntryName), NULL, NULL) ||
                        !WideCharToMultiByte(CP_ACP, 0, Books[Index].Path, -1, Entry->szPhonebookPath,
                                             ARRAYSIZE(Entry->szPhonebookPath), NULL, NULL))
                    {
                        Error = GetLastError();
                        break;
                    }
                }
                else
                {
                    RASENTRYNAMEW *Entry = (RASENTRYNAMEW *)Cursor;
                    Entry->dwSize = Size;
                    Entry->dwFlags = Books[Index].Flags;
                    StringCchCopyW(Entry->szEntryName, ARRAYSIZE(Entry->szEntryName), Name);
                    StringCchCopyW(Entry->szPhonebookPath, ARRAYSIZE(Entry->szPhonebookPath), Books[Index].Path);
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
CheckEntry(LPCWSTR Path, LPCWSTR Entry, BOOL Delete)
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
                if (!Delete)
                    Error = ERROR_ALREADY_EXISTS;
                else if (!WritePrivateProfileStringW(Name, NULL, NULL, Books[Index].Path))
                    Error = ERROR_CANNOT_WRITE_PHONEBOOK;
                goto Done;
            }
        }
    }
    if (Delete)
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
    return CheckEntry(Path ? Wide : NULL, Name, Delete);
}

DWORD WINAPI
RasValidateEntryNameW(LPCWSTR Path, LPCWSTR Entry)
{
    return CheckEntry(Path, Entry, FALSE);
}

DWORD WINAPI
RasValidateEntryNameA(LPCSTR Path, LPCSTR Entry)
{
    return CheckEntryA(Path, Entry, FALSE);
}

DWORD WINAPI
RasDeleteEntryW(LPCWSTR Path, LPCWSTR Entry)
{
    return CheckEntry(Path, Entry, TRUE);
}

DWORD WINAPI
RasDeleteEntryA(LPCSTR Path, LPCSTR Entry)
{
    return CheckEntryA(Path, Entry, TRUE);
}
