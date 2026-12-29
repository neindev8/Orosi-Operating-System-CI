/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A package missing a file its INF copies is refused and leaves nothing in the driver store
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#define UNICODE
#define _UNICODE

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <winreg.h>
#include <stdio.h>
#include <setupapi.h>

static const WCHAR MissingInf[] =
    L"[Version]\r\n"
    L"Signature=\"$Windows NT$\"\r\n"
    L"Class=System\r\n"
    L"ClassGuid={4d36e97d-e325-11ce-bfc1-08002be10318}\r\n"
    L"Provider=%Provider%\r\n"
    L"DriverVer=01/01/2026,1.0.0.0\r\n"
    L"CatalogFile=lnmiss.cat\r\n"
    L"\r\n"
    L"[SourceDisksNames]\r\n"
    L"1 = %DiskName%\r\n"
    L"\r\n"
    L"[SourceDisksFiles]\r\n"
    L"lnmiss.sys = 1\r\n"
    L"lnmiss.dat = 1\r\n"
    L"\r\n"
    L"[DestinationDirs]\r\n"
    L"LnMiss.CopyFiles = 12\r\n"
    L"\r\n"
    L"[LnMissInst]\r\n"
    L"CopyFiles = LnMiss.CopyFiles\r\n"
    L"\r\n"
    L"[LnMiss.CopyFiles]\r\n"
    L"lnmiss.sys\r\n"
    L"lnmiss.dat\r\n"
    L"\r\n"
    L"[Strings]\r\n"
    L"Provider = \"Leeway Open Software\"\r\n"
    L"DiskName = \"LnMiss test disk\"\r\n";

static const WCHAR NoEntryInf[] =
    L"[Version]\r\n"
    L"Signature=\"$Windows NT$\"\r\n"
    L"Class=System\r\n"
    L"ClassGuid={4d36e97d-e325-11ce-bfc1-08002be10318}\r\n"
    L"Provider=%Provider%\r\n"
    L"DriverVer=01/01/2026,1.0.0.0\r\n"
    L"CatalogFile=lnmiss.cat\r\n"
    L"\r\n"
    L"[SourceDisksNames]\r\n"
    L"1 = %DiskName%\r\n"
    L"\r\n"
    L"[SourceDisksFiles]\r\n"
    L"lnmiss.sys = 1\r\n"
    L"\r\n"
    L"[DestinationDirs]\r\n"
    L"LnMiss.CopyFiles = 12\r\n"
    L"\r\n"
    L"[LnMissInst]\r\n"
    L"CopyFiles = LnMiss.CopyFiles\r\n"
    L"\r\n"
    L"[LnMiss.CopyFiles]\r\n"
    L"lnmiss.sys\r\n"
    L"lnmiss.dat\r\n"
    L"\r\n"
    L"[Strings]\r\n"
    L"Provider = \"Leeway Open Software\"\r\n"
    L"DiskName = \"LnMiss test disk\"\r\n";

static const WCHAR SubDirInf[] =
    L"[Version]\r\n"
    L"Signature=\"$Windows NT$\"\r\n"
    L"Class=System\r\n"
    L"ClassGuid={4d36e97d-e325-11ce-bfc1-08002be10318}\r\n"
    L"Provider=%Provider%\r\n"
    L"DriverVer=01/01/2026,1.0.0.0\r\n"
    L"CatalogFile=lnmiss.cat\r\n"
    L"\r\n"
    L"[SourceDisksNames]\r\n"
    L"1 = %DiskName%,,,sub\r\n"
    L"\r\n"
    L"[SourceDisksFiles]\r\n"
    L"lnmiss.sys = 1\r\n"
    L"lnmiss.dat = 1\r\n"
    L"\r\n"
    L"[DestinationDirs]\r\n"
    L"LnMiss.CopyFiles = 12\r\n"
    L"\r\n"
    L"[LnMissInst]\r\n"
    L"CopyFiles = LnMiss.CopyFiles\r\n"
    L"\r\n"
    L"[LnMiss.CopyFiles]\r\n"
    L"lnmiss.sys\r\n"
    L"lnmiss.dat\r\n"
    L"\r\n"
    L"[Strings]\r\n"
    L"Provider = \"Leeway Open Software\"\r\n"
    L"DiskName = \"LnMiss test disk\"\r\n";

static BOOL
WriteBytes(PCWSTR Path, const void *Data, DWORD Size)
{
    DWORD Written = 0;
    HANDLE hFile = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL Ret;

    if (hFile == INVALID_HANDLE_VALUE)
        return FALSE;
    Ret = WriteFile(hFile, Data, Size, &Written, NULL) && Written == Size;
    CloseHandle(hFile);
    return Ret;
}

static BOOL
FileRepositoryHasPrefix(PCWSTR Prefix)
{
    WCHAR Root[MAX_PATH], Pattern[MAX_PATH];
    WIN32_FIND_DATAW Find;
    HANDLE hFind;

    if (!GetWindowsDirectoryW(Root, ARRAYSIZE(Root)))
        return FALSE;
    _snwprintf(Pattern, ARRAYSIZE(Pattern), L"%s\\System32\\DriverStore\\FileRepository\\%s*", Root, Prefix);
    Pattern[ARRAYSIZE(Pattern) - 1] = UNICODE_NULL;
    hFind = FindFirstFileW(Pattern, &Find);
    if (hFind == INVALID_HANDLE_VALUE)
        return FALSE;
    FindClose(hFind);
    return TRUE;
}

static void
RunCase(PCWSTR InfText, DWORD InfBytes)
{
    WCHAR Temp[MAX_PATH], Dir[MAX_PATH], InfPath[MAX_PATH], SysPath[MAX_PATH], Published[MAX_PATH], Store[MAX_PATH];
    DWORD Error, Required = 0;
    BOOL Ret;

    if (!GetTempPathW(ARRAYSIZE(Temp), Temp))
        return;
    _snwprintf(Dir, ARRAYSIZE(Dir), L"%slnmisstest", Temp);
    Dir[ARRAYSIZE(Dir) - 1] = UNICODE_NULL;
    if (!CreateDirectoryW(Dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return;
    _snwprintf(InfPath, ARRAYSIZE(InfPath), L"%s\\lnmiss.inf", Dir);
    _snwprintf(SysPath, ARRAYSIZE(SysPath), L"%s\\lnmiss.sys", Dir);
    InfPath[ARRAYSIZE(InfPath) - 1] = SysPath[ARRAYSIZE(SysPath) - 1] = UNICODE_NULL;

    ok(WriteBytes(InfPath, InfText, InfBytes), "writing the INF: %lu\n", GetLastError());
    ok(WriteBytes(SysPath, "LnMiss fake driver binary\n", 26), "writing the binary: %lu\n", GetLastError());

    /* lnmiss.dat is named by CopyFiles but is not in the folder; the catalog is named but absent too */
    SetLastError(0xdeadbeef);
    Ret = SetupCopyOEMInfW(InfPath, NULL, SPOST_NONE, 0, Published, ARRAYSIZE(Published), NULL, NULL);
    Error = GetLastError();
    ok(!Ret, "a package missing lnmiss.dat was published as %ls\n", Published);
    ok(Error == ERROR_FILE_NOT_FOUND, "SetupCopyOEMInfW error %lu, expected %d\n", Error, ERROR_FILE_NOT_FOUND);

    SetLastError(0xdeadbeef);
    Ret = SetupGetInfDriverStoreLocationW(L"lnmiss.inf", NULL, NULL, Store, ARRAYSIZE(Store), &Required);
    ok(!Ret, "lnmiss.inf is in the driver store: %ls\n", Store);
    ok(!FileRepositoryHasPrefix(L"lnmiss"), "a lnmiss folder was left in the FileRepository\n");

    if (Ret)
        SetupUninstallOEMInfW(Published, SUOI_FORCEDELETE, NULL);
    DeleteFileW(InfPath);
    DeleteFileW(SysPath);
    RemoveDirectoryW(Dir);
}

START_TEST(DrvStoreMissingFile)
{
    RunCase(MissingInf, sizeof(MissingInf) - sizeof(WCHAR));
}

/* CopyFiles names a file that has no SourceDisksFiles entry: it is looked for beside the INF */
START_TEST(DrvStoreMissingNoEntry)
{
    RunCase(NoEntryInf, sizeof(NoEntryInf) - sizeof(WCHAR));
}

/* The disk path of SourceDisksNames counts: the files sit beside the INF, not under sub */
START_TEST(DrvStoreMissingSubDir)
{
    RunCase(SubDirInf, sizeof(SubDirInf) - sizeof(WCHAR));
}
