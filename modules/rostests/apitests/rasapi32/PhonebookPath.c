/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test that a phonebook the caller named and that is not there is empty
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <apitest.h>

#include <ras.h>
#include <raserror.h>
#include <strsafe.h>

#define TEST_ENTRY L"NrgPhonebookPathEntry"

/* A path in the temp directory with no file on it, or (InDirectory) a path
   whose directory is not there either. */
static BOOL
MissingBook(WCHAR *Path, SIZE_T Count, BOOL InDirectory)
{
    WCHAR Directory[MAX_PATH];
    DWORD Length = GetTempPathW(ARRAYSIZE(Directory), Directory);

    if (!Length || Length >= ARRAYSIZE(Directory))
        return FALSE;
    if (FAILED(StringCchPrintfW(Path, Count,
                                InDirectory ? L"%snrg-absent-%lu\\x.pbk" : L"%snrg-absent-%lu.pbk",
                                Directory, GetCurrentProcessId())))
        return FALSE;
    if (!InDirectory)
        DeleteFileW(Path);
    return GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES;
}

/* What Windows 11 26100 answers for a named book that is not there, file or
   directory (net/win11-26100-ras-missing-empty-pbk.txt): an empty book. Both
   out-parameters are written, the entry name is free. */
static void
TestEmptyBook(const WCHAR *Path, const char *What)
{
    RASENTRYNAMEW Entries[4];
    DWORD Error, Bytes, Count;

    Bytes = 0;
    Count = 0xAAAA;
    Error = RasEnumEntriesW(NULL, Path, NULL, &Bytes, &Count);
    ok(Error == ERROR_SUCCESS, "%s: RasEnumEntriesW without a buffer returned %lu\n", What, Error);
    ok(Bytes == 0, "%s: size %lu, expected 0\n", What, Bytes);
    ok(Count == 0, "%s: count %lu, expected 0\n", What, Count);

    ZeroMemory(Entries, sizeof(Entries));
    Entries[0].dwSize = sizeof(Entries[0]);
    Bytes = sizeof(Entries);
    Count = 0xAAAA;
    Error = RasEnumEntriesW(NULL, Path, Entries, &Bytes, &Count);
    ok(Error == ERROR_SUCCESS, "%s: RasEnumEntriesW with a buffer returned %lu\n", What, Error);
    ok(Bytes == 0, "%s: size %lu, expected 0\n", What, Bytes);
    ok(Count == 0, "%s: count %lu, expected 0\n", What, Count);

    Error = RasValidateEntryNameW(Path, TEST_ENTRY);
    ok(Error == ERROR_SUCCESS, "%s: RasValidateEntryNameW returned %lu\n", What, Error);
}

START_TEST(PhonebookPath)
{
    WCHAR Path[MAX_PATH];
    DWORD Error, Bytes, Count;

    if (MissingBook(Path, ARRAYSIZE(Path), TRUE))
        TestEmptyBook(Path, "missing directory");
    else
        skip("Could not make a path with no directory on it\n");

    if (!MissingBook(Path, ARRAYSIZE(Path), FALSE))
    {
        skip("Could not make a path with no phonebook on it\n");
        return;
    }
    TestEmptyBook(Path, "missing file");

    /* The control: the two default phonebooks, which a fresh install has
     * neither of. */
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
