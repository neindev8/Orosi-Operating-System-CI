/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test what a phonebook the caller named and that is not there says
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <apitest.h>

#include <ras.h>
#include <raserror.h>
#include <strsafe.h>

#define TEST_ENTRY L"NrgPhonebookPathEntry"

/* A path in the temp directory with no file on it. */
static BOOL
MissingBook(WCHAR *Path, SIZE_T Count)
{
    WCHAR Directory[MAX_PATH];
    DWORD Length = GetTempPathW(ARRAYSIZE(Directory), Directory);

    if (!Length || Length >= ARRAYSIZE(Directory))
        return FALSE;
    if (FAILED(StringCchPrintfW(Path, Count, L"%snrg-absent-%lu.pbk", Directory,
                                GetCurrentProcessId())))
        return FALSE;
    DeleteFileW(Path);
    return GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES;
}

START_TEST(PhonebookPath)
{
    WCHAR Path[MAX_PATH];
    RASENTRYNAMEW Entries[4];
    DWORD Error, Bytes, Count;

    if (!MissingBook(Path, ARRAYSIZE(Path)))
    {
        skip("Could not make a path with no phonebook on it\n");
        return;
    }

    /* A phonebook the caller named and that is not there is not an empty
     * phonebook. Reporting success with no entries tells a caller that
     * mistyped a path that its phonebook is empty, and leaves it nothing to
     * act on. */
    Bytes = 0;
    Count = 0xdeadbeef;
    Error = RasEnumEntriesW(NULL, Path, NULL, &Bytes, &Count);
    ok(Error != ERROR_SUCCESS,
       "RasEnumEntriesW reported success for a phonebook that is not there\n");

    ZeroMemory(Entries, sizeof(Entries));
    Entries[0].dwSize = sizeof(Entries[0]);
    Bytes = sizeof(Entries);
    Count = 0xdeadbeef;
    Error = RasEnumEntriesW(NULL, Path, Entries, &Bytes, &Count);
    ok(Error != ERROR_SUCCESS,
       "RasEnumEntriesW with a buffer reported success for a phonebook that is "
       "not there\n");

    /* Worse than a wrong count: "free" is the answer that invites a write. */
    Error = RasValidateEntryNameW(Path, TEST_ENTRY);
    ok(Error != ERROR_SUCCESS,
       "RasValidateEntryNameW called a name free in a phonebook it could not "
       "open\n");

    /* The control. The two default phonebooks are a different thing: a fresh
     * install has neither, absence there means no entries, and refusing them
     * would be the same defect pointing the other way. */
    Bytes = 0;
    Count = 0xdeadbeef;
    Error = RasEnumEntriesW(NULL, NULL, NULL, &Bytes, &Count);
    ok(Error == ERROR_SUCCESS || Error == ERROR_BUFFER_TOO_SMALL,
       "RasEnumEntriesW on the default phonebooks returned %lu\n", Error);
    if (Error == ERROR_SUCCESS || Error == ERROR_BUFFER_TOO_SMALL)
        ok(Count != 0xdeadbeef, "the entry count was left untouched\n");

    Error = RasValidateEntryNameW(NULL, TEST_ENTRY);
    ok(Error == ERROR_SUCCESS || Error == ERROR_ALREADY_EXISTS,
       "RasValidateEntryNameW on the default phonebooks returned %lu\n", Error);

    /* And the argument shape is still refused by shape, not by phonebook. */
    Count = 0;
    Error = RasEnumEntriesW(NULL, Path, NULL, NULL, &Count);
    ok(Error == ERROR_INVALID_PARAMETER,
       "RasEnumEntriesW without a size returned %lu\n", Error);
    Error = RasValidateEntryNameW(Path, L"");
    ok(Error == ERROR_INVALID_NAME,
       "RasValidateEntryNameW with an empty name returned %lu\n", Error);
}
