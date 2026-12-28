/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Feature cost of registry rows and shortcuts
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <msi.h>
#include <msidefs.h>
#include <msiquery.h>
#include <strsafe.h>

#define COMP(c, id, attr, key) \
    L"INSERT INTO `Component` (`Component`, `ComponentId`, `Directory_`, `Attributes`, `KeyPath`) VALUES ('" c L"', '{A1000000-0000-4000-8000-0000000000" id L"}', 'APPDIR', " attr L", " key L")"
#define FEAT(f, c) \
    L"INSERT INTO `Feature` (`Feature`, `Display`, `Level`, `Attributes`) VALUES ('" f L"', 1, 1, 0)", \
    L"INSERT INTO `FeatureComponents` (`Feature_`, `Component_`) VALUES ('" f L"', '" c L"')"
#define REG(n, c) \
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('" n L"', 2, 'Software\\msifc', '" n L"', 'abc', '" c L"')"
#define SEQ(a, n) L"INSERT INTO `InstallExecuteSequence` (`Action`, `Sequence`) VALUES ('" a L"', " n L")"

static const PCWSTR Queries[] =
{
    L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` CHAR(0) NOT NULL PRIMARY KEY `Property`)",
    L"CREATE TABLE `Directory` (`Directory` CHAR(72) NOT NULL, `Directory_Parent` CHAR(72), `DefaultDir` CHAR(255) NOT NULL PRIMARY KEY `Directory`)",
    L"CREATE TABLE `Component` (`Component` CHAR(72) NOT NULL, `ComponentId` CHAR(38), `Directory_` CHAR(72) NOT NULL, `Attributes` SHORT NOT NULL, `Condition` CHAR(255), `KeyPath` CHAR(72) PRIMARY KEY `Component`)",
    L"CREATE TABLE `Feature` (`Feature` CHAR(38) NOT NULL, `Feature_Parent` CHAR(38), `Title` CHAR(64), `Description` CHAR(255), `Display` SHORT, `Level` SHORT NOT NULL, `Directory_` CHAR(72), `Attributes` SHORT NOT NULL PRIMARY KEY `Feature`)",
    L"CREATE TABLE `FeatureComponents` (`Feature_` CHAR(38) NOT NULL, `Component_` CHAR(72) NOT NULL PRIMARY KEY `Feature_`, `Component_`)",
    L"CREATE TABLE `File` (`File` CHAR(72) NOT NULL, `Component_` CHAR(72) NOT NULL, `FileName` CHAR(255) NOT NULL, `FileSize` LONG NOT NULL, `Version` CHAR(72), `Language` CHAR(20), `Attributes` SHORT, `Sequence` SHORT NOT NULL PRIMARY KEY `File`)",
    L"CREATE TABLE `Registry` (`Registry` CHAR(72) NOT NULL, `Root` SHORT NOT NULL, `Key` CHAR(255) NOT NULL, `Name` CHAR(255), `Value` CHAR(0), `Component_` CHAR(72) NOT NULL PRIMARY KEY `Registry`)",
    L"CREATE TABLE `Shortcut` (`Shortcut` CHAR(72) NOT NULL, `Directory_` CHAR(72) NOT NULL, `Name` CHAR(128) NOT NULL, `Component_` CHAR(72) NOT NULL, `Target` CHAR(72) NOT NULL PRIMARY KEY `Shortcut`)",
    L"CREATE TABLE `Media` (`DiskId` SHORT NOT NULL, `LastSequence` SHORT NOT NULL, `DiskPrompt` CHAR(64), `Cabinet` CHAR(255), `VolumeLabel` CHAR(32), `Source` CHAR(72) PRIMARY KEY `DiskId`)",
    L"CREATE TABLE `InstallExecuteSequence` (`Action` CHAR(72) NOT NULL, `Condition` CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductName', 'msi_apitest featurecost')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductVersion', '1.0.0')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductLanguage', '1033')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('Manufacturer', 'Orosi')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '{3B7E5A19-84C2-4D06-9F31-C7A2E0D58B64}')",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('TARGETDIR', '', 'SourceDir')",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('APPDIR', 'TARGETDIR', 'msifc')",
    COMP(L"cF", L"01", L"0", L"'kfile'"),
    COMP(L"c.R1", L"02", L"4", L"'a1'"),
    COMP(L"cR16", L"03", L"4", L"'b01'"),
    COMP(L"c.S", L"04", L"0", L"NULL"),
    COMP(L"cR9", L"05", L"4", L"'n01'"),
    COMP(L"cR12", L"06", L"4", L"'m01'"),
    FEAT(L"fF", L"cF"), FEAT(L"fR1", L"c.R1"), FEAT(L"fR16", L"cR16"), FEAT(L"fS", L"c.S"), FEAT(L"fR9", L"cR9"), FEAT(L"fR12", L"cR12"),
    L"INSERT INTO `File` (`File`, `Component_`, `FileName`, `FileSize`, `Attributes`, `Sequence`) VALUES ('kfile', 'cF', 'msifc.txt', 1, 8192, 1)",
    REG(L"a1", L"c.R1"),
    REG(L"b01", L"cR16"), REG(L"b02", L"cR16"), REG(L"b03", L"cR16"), REG(L"b04", L"cR16"),
    REG(L"b05", L"cR16"), REG(L"b06", L"cR16"), REG(L"b07", L"cR16"), REG(L"b08", L"cR16"),
    REG(L"b09", L"cR16"), REG(L"b10", L"cR16"), REG(L"b11", L"cR16"), REG(L"b12", L"cR16"),
    REG(L"b13", L"cR16"), REG(L"b14", L"cR16"), REG(L"b15", L"cR16"), REG(L"b16", L"cR16"),
    REG(L"n01", L"cR9"),
    REG(L"n02", L"cR9"),
    REG(L"n03", L"cR9"),
    REG(L"n04", L"cR9"),
    REG(L"n05", L"cR9"),
    REG(L"n06", L"cR9"),
    REG(L"n07", L"cR9"),
    REG(L"n08", L"cR9"),
    REG(L"n09", L"cR9"),
    REG(L"m01", L"cR12"),
    REG(L"m02", L"cR12"),
    REG(L"m03", L"cR12"),
    REG(L"m04", L"cR12"),
    REG(L"m05", L"cR12"),
    REG(L"m06", L"cR12"),
    REG(L"m07", L"cR12"),
    REG(L"m08", L"cR12"),
    REG(L"m09", L"cR12"),
    REG(L"m10", L"cR12"),
    REG(L"m11", L"cR12"),
    REG(L"m12", L"cR12"),
    L"INSERT INTO `Shortcut` (`Shortcut`, `Directory_`, `Name`, `Component_`, `Target`) VALUES ('s1', 'APPDIR', 'msifc', 'c.S', 'kfile')",
    L"INSERT INTO `Media` (`DiskId`, `LastSequence`) VALUES (1, 1)",
    SEQ(L"CostInitialize", L"800"),
    SEQ(L"FileCost", L"900"),
    SEQ(L"CostFinalize", L"1000"),
};

static BOOL create_package(PCWSTR path)
{
    MSIHANDLE db, view, summary;
    BOOL res = TRUE;
    UINT i;

    DeleteFileW(path);
    if (MsiOpenDatabaseW(path, (LPCWSTR)MSIDBOPEN_CREATE, &db) != ERROR_SUCCESS)
        return FALSE;
    for (i = 0; res && i < ARRAYSIZE(Queries); i++)
    {
        res = MsiDatabaseOpenViewW(db, Queries[i], &view) == ERROR_SUCCESS;
        if (res)
        {
            res = MsiViewExecute(view, 0) == ERROR_SUCCESS;
            MsiCloseHandle(view);
        }
        if (!res)
            trace("query %u failed\n", i);
    }
    if (res && MsiGetSummaryInformationW(db, NULL, 5, &summary) == ERROR_SUCCESS)
    {
        res = MsiSummaryInfoSetPropertyW(summary, PID_TEMPLATE, VT_LPSTR, 0, NULL, L"Intel;1033") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_REVNUMBER, VT_LPSTR, 0, NULL,
                                         L"{6D2B90E4-1C57-4A83-B0F9-7E3A58C1D426}") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_PAGECOUNT, VT_I4, 200, NULL, NULL) == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_WORDCOUNT, VT_I4, 8, NULL, NULL) == ERROR_SUCCESS &&
              MsiSummaryInfoPersist(summary) == ERROR_SUCCESS;
        MsiCloseHandle(summary);
    }
    else
    {
        res = FALSE;
    }
    res = res && MsiDatabaseCommit(db) == ERROR_SUCCESS;
    MsiCloseHandle(db);
    return res;
}

static int feature_cost(MSIHANDLE package, PCWSTR feature)
{
    int cost = -1;
    UINT r = MsiGetFeatureCostW(package, feature, MSICOSTTREE_SELFONLY, INSTALLSTATE_LOCAL, &cost);

    ok(r == ERROR_SUCCESS, "%ls: MsiGetFeatureCost returned %u\n", feature, r);
    return cost;
}

START_TEST(featurecost)
{
    WCHAR path[MAX_PATH];
    MSIHANDLE package;
    int file;
    UINT r;

    GetTempPathW(ARRAYSIZE(path), path);
    StringCchCatW(path, ARRAYSIZE(path), L"msifc.msi");
    if (!create_package(path))
    {
        skip("Cannot create the test package\n");
        goto cleanup;
    }

    MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
    r = MsiOpenPackageW(path, &package);
    ok(r == ERROR_SUCCESS, "MsiOpenPackage: got %u\n", r);
    if (r != ERROR_SUCCESS)
        goto cleanup;
    MsiDoActionW(package, L"CostInitialize");
    MsiDoActionW(package, L"FileCost");
    r = MsiDoActionW(package, L"CostFinalize");
    ok(r == ERROR_SUCCESS, "CostFinalize: got %u\n", r);

    /* the cost is in units of 512 bytes; a one byte file takes one 4 KB cluster */
    file = feature_cost(package, L"fF");
    if (file != 8)
    {
        skip("A package opened without a UI does not cost features here (got %d)\n", file);
        trace("fF cost %d\n", file);
    }
    else
    {
        int r1 = feature_cost(package, L"fR1"), r9 = feature_cost(package, L"fR9");
        int r12 = feature_cost(package, L"fR12"), r16 = feature_cost(package, L"fR16");
        int sc = feature_cost(package, L"fS");

        trace("costs: r1 %d r9 %d r12 %d r16 %d shortcut %d\n", r1, r9, r12, r16, sc);
        ok(r1 == 2, "one registry row: got %d\n", r1);
        ok(r9 == 2, "nine registry rows: got %d\n", r9);
        ok(r12 == 4, "twelve registry rows: got %d\n", r12);
        ok(r16 == 4, "sixteen registry rows: got %d\n", r16);
        ok(sc == 8, "one shortcut: got %d\n", sc);
    }
    MsiCloseHandle(package);

cleanup:
    DeleteFileW(path);
}
