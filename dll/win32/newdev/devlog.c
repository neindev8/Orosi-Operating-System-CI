/*
 * PROJECT:     Orosi New Device installer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Device install text log (%SystemRoot%\INF\setupapi.dev.log)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "newdev_private.h"

#include <winnls.h>
#include <stdio.h>

/* A full log is set aside under a dated name, like Windows does */
#define DEVLOG_MAX_FILE_SIZE (16 * 1024 * 1024)
#define DEVLOG_MAX_SECTION_CHARS (64 * 1024)

static VOID
DevLogAppend(
    IN OUT PNEWDEV_LOG Log,
    IN LPCWSTR Text)
{
    SIZE_T Length = wcslen(Text);
    SIZE_T Needed;
    PWSTR Buffer;

    if (Log->Failed)
        return;
    Needed = Log->Length + Length + 1;
    if (Needed > DEVLOG_MAX_SECTION_CHARS)
        return;
    if (Needed > Log->Capacity)
    {
        SIZE_T Capacity = max(Needed, Log->Capacity * 2);
        Capacity = max(Capacity, 1024);
        Buffer = Log->Buffer ? HeapReAlloc(GetProcessHeap(), 0, Log->Buffer, Capacity * sizeof(WCHAR))
                             : HeapAlloc(GetProcessHeap(), 0, Capacity * sizeof(WCHAR));
        if (!Buffer)
        {
            Log->Failed = TRUE;
            return;
        }
        Log->Buffer = Buffer;
        Log->Capacity = Capacity;
    }
    memcpy(Log->Buffer + Log->Length, Text, Length * sizeof(WCHAR));
    Log->Length += Length;
    Log->Buffer[Log->Length] = UNICODE_NULL;
}

static VOID
DevLogTimeStamp(
    OUT PWSTR Text,
    IN SIZE_T Count,
    IN const SYSTEMTIME *Time)
{
    _snwprintf(Text, Count, L"%04u/%02u/%02u %02u:%02u:%02u.%03u",
               Time->wYear, Time->wMonth, Time->wDay,
               Time->wHour, Time->wMinute, Time->wSecond, Time->wMilliseconds);
    Text[Count - 1] = UNICODE_NULL;
}

VOID
DevLogBegin(
    OUT PNEWDEV_LOG Log,
    IN LPCWSTR Kind,
    IN LPCWSTR InstanceId)
{
    WCHAR Stamp[32];

    ZeroMemory(Log, sizeof(*Log));
    GetLocalTime(&Log->Start);
    DevLogTimeStamp(Stamp, ARRAYSIZE(Stamp), &Log->Start);
    DevLogAppend(Log, L">>>  [");
    DevLogAppend(Log, Kind);
    DevLogAppend(Log, L" - ");
    DevLogAppend(Log, InstanceId ? InstanceId : L"");
    DevLogAppend(Log, L"]\r\n>>>  Section start ");
    DevLogAppend(Log, Stamp);
    DevLogAppend(Log, L"\r\n");
    Log->Active = TRUE;
}

VOID
DevLogPrint(
    IN OUT PNEWDEV_LOG Log,
    IN BOOL Error,
    IN LPCWSTR Format,
    ...)
{
    WCHAR Line[1024];
    PWSTR Next;
    va_list Args;

    if (!Log->Active)
        return;
    va_start(Args, Format);
    _vsnwprintf(Line, ARRAYSIZE(Line) - 1, Format, Args);
    va_end(Args);
    Line[ARRAYSIZE(Line) - 1] = UNICODE_NULL;
    /* Device strings must not start lines of their own */
    for (Next = Line; *Next; Next++)
    {
        if (*Next < L' ')
            *Next = L'?';
    }
    DevLogAppend(Log, Error ? L"!!!  ndv: " : L"     ndv: ");
    DevLogAppend(Log, Line);
    DevLogAppend(Log, L"\r\n");
}

VOID
DevLogMultiSz(
    IN OUT PNEWDEV_LOG Log,
    IN LPCWSTR Title,
    IN LPCWSTR MultiSz)
{
    LPCWSTR Id;

    if (!Log->Active)
        return;
    DevLogPrint(Log, FALSE, L"%s", Title);
    for (Id = MultiSz; Id && *Id; Id += wcslen(Id) + 1)
        DevLogPrint(Log, FALSE, L"     %s", Id);
}

static HANDLE
DevLogOpenFile(VOID)
{
    WCHAR Path[MAX_PATH];
    WCHAR Saved[MAX_PATH];
    HANDLE hFile;
    LARGE_INTEGER Size;
    SYSTEMTIME Now;
    UINT Length;

    Length = GetSystemWindowsDirectoryW(Path, ARRAYSIZE(Path));
    if (Length == 0 || Length + 24 >= ARRAYSIZE(Path))
        return INVALID_HANDLE_VALUE;
    wcscat(Path, L"\\INF\\setupapi.dev.log");

    hFile = CreateFileW(Path, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (hFile != INVALID_HANDLE_VALUE && GetFileSizeEx(hFile, &Size) && Size.QuadPart > DEVLOG_MAX_FILE_SIZE)
    {
        CloseHandle(hFile);
        hFile = INVALID_HANDLE_VALUE;
        GetLocalTime(&Now);
        wcscpy(Saved, Path);
        Saved[wcslen(Saved) - 4] = UNICODE_NULL;
        _snwprintf(Saved + wcslen(Saved), ARRAYSIZE(Saved) - wcslen(Saved) - 1, L".%04u%02u%02u_%02u%02u%02u.log",
                   Now.wYear, Now.wMonth, Now.wDay, Now.wHour, Now.wMinute, Now.wSecond);
        Saved[ARRAYSIZE(Saved) - 1] = UNICODE_NULL;
        MoveFileExW(Path, Saved, 0);
    }
    if (hFile == INVALID_HANDLE_VALUE)
    {
        /* Only the creator writes the header */
        hFile = CreateFileW(Path, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile != INVALID_HANDLE_VALUE)
        {
            SYSTEM_INFO Info;
            CHAR Header[256];
            DWORD Written;

            GetNativeSystemInfo(&Info);
            _snprintf(Header, sizeof(Header) - 1,
                      "[Device Install Log]\r\n     Architecture = %s\r\n\r\n[BeginLog]\r\n\r\n",
                      Info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "amd64" : "x86");
            Header[sizeof(Header) - 1] = '\0';
            WriteFile(hFile, Header, (DWORD)strlen(Header), &Written, NULL);
        }
        else if (GetLastError() == ERROR_FILE_EXISTS)
        {
            hFile = CreateFileW(Path, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        }
    }
    return hFile;
}

VOID
DevLogEnd(
    IN OUT PNEWDEV_LOG Log,
    IN BOOL Success,
    IN DWORD Error)
{
    SYSTEMTIME Now;
    WCHAR Stamp[32];
    WCHAR Status[48];
    HANDLE hFile;
    PCHAR Utf8;
    int Bytes;
    DWORD Written;

    if (!Log->Active)
        return;
    GetLocalTime(&Now);
    DevLogTimeStamp(Stamp, ARRAYSIZE(Stamp), &Now);
    if (Success)
        wcscpy(Status, L"SUCCESS");
    else
        _snwprintf(Status, ARRAYSIZE(Status) - 1, L"FAILURE(0x%08lx)", Error);
    Status[ARRAYSIZE(Status) - 1] = UNICODE_NULL;
    DevLogAppend(Log, L"<<<  Section end ");
    DevLogAppend(Log, Stamp);
    DevLogAppend(Log, L"\r\n<<<  [Exit status: ");
    DevLogAppend(Log, Status);
    DevLogAppend(Log, L"]\r\n\r\n");

    /* One write per section keeps concurrent installs from interleaving */
    if (!Log->Failed && Log->Length)
    {
        Bytes = WideCharToMultiByte(CP_UTF8, 0, Log->Buffer, (int)Log->Length, NULL, 0, NULL, NULL);
        Utf8 = Bytes > 0 ? HeapAlloc(GetProcessHeap(), 0, Bytes) : NULL;
        if (Utf8 && WideCharToMultiByte(CP_UTF8, 0, Log->Buffer, (int)Log->Length, Utf8, Bytes, NULL, NULL) == Bytes)
        {
            hFile = DevLogOpenFile();
            if (hFile != INVALID_HANDLE_VALUE)
            {
                WriteFile(hFile, Utf8, (DWORD)Bytes, &Written, NULL);
                CloseHandle(hFile);
            }
        }
        if (Utf8)
            HeapFree(GetProcessHeap(), 0, Utf8);
    }
    if (Log->Buffer)
        HeapFree(GetProcessHeap(), 0, Log->Buffer);
    ZeroMemory(Log, sizeof(*Log));
}
