/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for ReadDirectoryChangesW: which read reports a change
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"

#define NAMES_LENGTH 512

static WCHAR Dir[MAX_PATH];
static BYTE Buffer[2][2048];
static OVERLAPPED Ov[2];

static HANDLE OpenDir(void)
{
    return CreateFileW(Dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
}

static void Touch(PCWSTR Name)
{
    WCHAR Path[MAX_PATH];
    HANDLE File;

    StringCchPrintfW(Path, _countof(Path), L"%s\\%s", Dir, Name);
    File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "Creating %S failed: %lu\n", Name, GetLastError());
    CloseHandle(File);
}

static BOOL StartRead(HANDLE Handle, ULONG Index, ULONG Length)
{
    ResetEvent(Ov[Index].hEvent);
    memset(Buffer[Index], 0xCC, sizeof(Buffer[Index]));
    return ReadDirectoryChangesW(Handle, Buffer[Index], Length, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, NULL, &Ov[Index], NULL);
}

/* Ends a read: its error, or 0 and the names in one string, for example "+a +b" */
static DWORD EndRead(HANDLE Handle, ULONG Index, PWSTR Names, PDWORD Bytes)
{
    static const WCHAR Signs[] = L"?+-*<>";
    FILE_NOTIFY_INFORMATION *Info = (PVOID)Buffer[Index];

    Names[0] = 0;
    *Bytes = 0;
    if (WaitForSingleObject(Ov[Index].hEvent, 2000) != WAIT_OBJECT_0)
        return WAIT_TIMEOUT;
    if (!GetOverlappedResult(Handle, &Ov[Index], Bytes, FALSE))
        return GetLastError();
    if (*Bytes == 0)
        return 0;
    for (;;)
    {
        StringCchPrintfW(Names + wcslen(Names), NAMES_LENGTH - wcslen(Names), L"%s%c%.*s", Names[0] ? L" " : L"",
                         Info->Action <= 5 ? Signs[Info->Action] : L'?',
                         (int)(Info->FileNameLength / sizeof(WCHAR)), Info->FileName);
        if (!Info->NextEntryOffset)
            return 0;
        Info = (PVOID)((PBYTE)Info + Info->NextEntryOffset);
    }
}

#define ok_read(Handle, Index, ExpError, ExpNames) do { \
    WCHAR _Names[NAMES_LENGTH]; DWORD _Bytes, _Error = EndRead(Handle, Index, _Names, &_Bytes); \
    ok(_Error == (ExpError), "Error %lu, expected %lu\n", _Error, (DWORD)(ExpError)); \
    ok(!wcscmp(_Names, ExpNames), "Names '%S', expected '%S'\n", _Names, ExpNames); \
} while (0)

START_TEST(ReadDirectoryChanges)
{
    WCHAR Temp[MAX_PATH], Other[MAX_PATH], Names[NAMES_LENGTH];
    HANDLE Handle;
    DWORD Bytes, Error;
    ULONG i;

    GetTempPathW(_countof(Temp), Temp);
    StringCchPrintfW(Dir, _countof(Dir), L"%srdc%lu", Temp, GetCurrentProcessId());
    ok(CreateDirectoryW(Dir, NULL), "CreateDirectoryW failed: %lu\n", GetLastError());
    for (i = 0; i < 2; i++)
        Ov[i].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

    /* Changes before the first read are not reported, those between two reads are */
    Handle = OpenDir();
    ok(Handle != INVALID_HANDLE_VALUE, "Opening the directory failed: %lu\n", GetLastError());
    Touch(L"a");
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    Touch(L"b");
    ok_read(Handle, 0, 0, L"+b");
    Touch(L"c");
    Touch(L"d");
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    ok_read(Handle, 0, 0, L"+c +d");

    /* The changes after a cancelled read go to the next one */
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    ok(CancelIoEx(Handle, &Ov[0]), "Error %lu\n", GetLastError());
    ok_read(Handle, 0, ERROR_OPERATION_ABORTED, L"");
    Touch(L"e");
    Touch(L"f");
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    ok_read(Handle, 0, 0, L"+e +f");

    /* Two reads wait: one change ends the older one only; without it the other gets the change */
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    ok(StartRead(Handle, 1, 2048), "Error %lu\n", GetLastError());
    Touch(L"g");
    ok_read(Handle, 0, 0, L"+g");
    ok(WaitForSingleObject(Ov[1].hEvent, 100) == WAIT_TIMEOUT, "The second read has ended\n");
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    ok(CancelIoEx(Handle, &Ov[1]), "Error %lu\n", GetLastError());
    ok_read(Handle, 1, ERROR_OPERATION_ABORTED, L"");
    Touch(L"h");
    ok_read(Handle, 0, 0, L"+h");

    /* A rename is one report with both names */
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    StringCchPrintfW(Temp, _countof(Temp), L"%s\\h", Dir);
    StringCchPrintfW(Other, _countof(Other), L"%s\\i", Dir);
    ok(MoveFileW(Temp, Other), "Error %lu\n", GetLastError());
    ok_read(Handle, 0, 0, L"<h >i");

    /* More changes than the buffer of the first read holds: success without data */
    for (i = 0; i < 2; i++)
    {
        ok(StartRead(Handle, 0, 64), "Error %lu\n", GetLastError());
        Error = EndRead(Handle, 0, Names, &Bytes);
        trace("small read: error %lu, %lu bytes, names '%S'\n", Error, Bytes, Names);
        if (Error == WAIT_TIMEOUT)
        {
            CancelIoEx(Handle, &Ov[0]);
            EndRead(Handle, 0, Names, &Bytes);
        }
        Touch(i ? L"long-name-number-two-that-does-not-fit-into-sixty-four-bytes" : L"long-name-number-one-that-does-not-fit-into-sixty-four-bytes");
    }
    CloseHandle(Handle);

    Handle = OpenDir();
    ok(StartRead(Handle, 0, 64), "Error %lu\n", GetLastError());
    Touch(L"another-long-name-that-does-not-fit-into-sixty-four-bytes-at-all");
    Error = EndRead(Handle, 0, Names, &Bytes);
    ok(Error == 0 && Bytes == 0, "Error %lu, %lu bytes\n", Error, Bytes);
    Touch(L"j");
    ok(StartRead(Handle, 0, 64), "Error %lu\n", GetLastError());
    ok_read(Handle, 0, 0, L"+j");

    /* Closing the handle ends the read */
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    CloseHandle(Handle);
    ok(WaitForSingleObject(Ov[0].hEvent, 2000) == WAIT_OBJECT_0, "The read has not ended\n");
    ok(Ov[0].Internal == STATUS_NOTIFY_CLEANUP, "Status %Ix\n", Ov[0].Internal);

    /* Deleting the watched directory ends the read */
    StringCchPrintfW(Temp, _countof(Temp), L"%s\\sub", Dir);
    ok(CreateDirectoryW(Temp, NULL), "Error %lu\n", GetLastError());
    StringCchCatW(Dir, _countof(Dir), L"\\sub");
    Handle = OpenDir();
    ok(StartRead(Handle, 0, 2048), "Error %lu\n", GetLastError());
    ok(RemoveDirectoryW(Dir), "Error %lu\n", GetLastError());
    Error = EndRead(Handle, 0, Names, &Bytes);
    ok(Error == ERROR_ACCESS_DENIED, "Error %lu, names '%S'\n", Error, Names);
    ok(!StartRead(Handle, 0, 2048) && GetLastError() == ERROR_ACCESS_DENIED, "Error %lu\n", GetLastError());
    CloseHandle(Handle);

    *wcsrchr(Dir, L'\\') = 0;
    StringCchPrintfW(Temp, _countof(Temp), L"%s\\*", Dir);
    {
        WIN32_FIND_DATAW Data;
        HANDLE Find = FindFirstFileW(Temp, &Data);
        if (Find != INVALID_HANDLE_VALUE)
        {
            do
            {
                StringCchPrintfW(Other, _countof(Other), L"%s\\%s", Dir, Data.cFileName);
                DeleteFileW(Other);
            } while (FindNextFileW(Find, &Data));
            FindClose(Find);
        }
    }
    ok(RemoveDirectoryW(Dir), "Error %lu\n", GetLastError());
    for (i = 0; i < 2; i++)
        CloseHandle(Ov[i].hEvent);
}
