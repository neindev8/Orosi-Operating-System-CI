/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     The installation context follows a choice made in the user interface sequence
 * COPYRIGHT:   Copyright 2027 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <msi.h>
#include <msidefs.h>
#include <msiquery.h>
#include <shlobj.h>
#include <strsafe.h>

#define PRODUCT L"{7A4C0D12-3E5F-4B68-9A1D-5C2E7F8B3301}"
#define RECORD_KEY L"Software\\msi_apitest scope"
#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" PRODUCT

#define UI(action, number) \
    L"INSERT INTO `InstallUISequence` (`Action`, `Sequence`) VALUES ('" action L"', " number L")"
#define EXEC(action, number) \
    L"INSERT INTO `InstallExecuteSequence` (`Action`, `Sequence`) VALUES ('" action L"', " number L")"

static const PCWSTR Queries[] =
{
    L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` CHAR(0) NOT NULL PRIMARY KEY `Property`)",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '" PRODUCT L"')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('UpgradeCode', '{7A4C0D12-3E5F-4B68-9A1D-5C2E7F8B3302}')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductName', 'msi_apitest scope')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductVersion', '1.0.0')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductLanguage', '1033')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('Manufacturer', 'Orosi')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ALLUSERS', '2')",
    L"CREATE TABLE `Directory` (`Directory` CHAR(72) NOT NULL, `Directory_Parent` CHAR(72), `DefaultDir` CHAR(255) NOT NULL LOCALIZABLE PRIMARY KEY `Directory`)",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('TARGETDIR', '', 'SourceDir')",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('ProgramFilesFolder', 'TARGETDIR', 'PFiles')",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('INSTALLDIR', 'ProgramFilesFolder', 'scope')",
    L"CREATE TABLE `Feature` (`Feature` CHAR(38) NOT NULL, `Feature_Parent` CHAR(38), `Title` CHAR(64), `Description` CHAR(255), `Display` SHORT, `Level` SHORT NOT NULL, `Directory_` CHAR(72), `Attributes` SHORT NOT NULL PRIMARY KEY `Feature`)",
    L"INSERT INTO `Feature` (`Feature`, `Feature_Parent`, `Title`, `Description`, `Display`, `Level`, `Directory_`, `Attributes`) VALUES ('f', '', '', '', 0, 1, '', 0)",
    L"CREATE TABLE `Component` (`Component` CHAR(72) NOT NULL, `ComponentId` CHAR(38), `Directory_` CHAR(72) NOT NULL, `Attributes` SHORT NOT NULL, `Condition` CHAR(255), `KeyPath` CHAR(72) PRIMARY KEY `Component`)",
    L"INSERT INTO `Component` (`Component`, `ComponentId`, `Directory_`, `Attributes`, `Condition`, `KeyPath`) VALUES ('c', '{7A4C0D12-3E5F-4B68-9A1D-5C2E7F8B3303}', 'INSTALLDIR', 4, '', 'a')",
    L"CREATE TABLE `FeatureComponents` (`Feature_` CHAR(38) NOT NULL, `Component_` CHAR(72) NOT NULL PRIMARY KEY `Feature_`, `Component_`)",
    L"INSERT INTO `FeatureComponents` (`Feature_`, `Component_`) VALUES ('f', 'c')",
    L"CREATE TABLE `Registry` (`Registry` CHAR(72) NOT NULL, `Root` SHORT NOT NULL, `Key` CHAR(255) NOT NULL, `Name` CHAR(255), `Value` CHAR(0), `Component_` CHAR(72) NOT NULL PRIMARY KEY `Registry`)",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('a', 1, '" RECORD_KEY L"', 'a', '[ALLUSERS]', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('u', 1, '" RECORD_KEY L"', 'u', '[MSIINSTALLPERUSER]', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('d', 1, '" RECORD_KEY L"', 'd', '[INSTALLDIR]', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('p', 1, '" RECORD_KEY L"', 'p', '[Privileged]', 'c')",
    L"CREATE TABLE `Media` (`DiskId` SHORT NOT NULL, `LastSequence` LONG NOT NULL, `DiskPrompt` CHAR(64), `Cabinet` CHAR(255), `VolumeLabel` CHAR(32), `Source` CHAR(72) PRIMARY KEY `DiskId`)",
    L"CREATE TABLE `CustomAction` (`Action` CHAR(72) NOT NULL, `Type` SHORT NOT NULL, `Source` CHAR(72), `Target` CHAR(255) PRIMARY KEY `Action`)",
    L"INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES ('choose', 51, 'MSIINSTALLPERUSER', '[CHOICE]')",
    L"CREATE TABLE `InstallUISequence` (`Action` CHAR(72) NOT NULL, `Condition` CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)",
    UI(L"CostInitialize", L"100"),
    UI(L"FileCost", L"200"),
    UI(L"CostFinalize", L"300"),
    UI(L"choose", L"310"),
    UI(L"ExecuteAction", L"400"),
    L"CREATE TABLE `InstallExecuteSequence` (`Action` CHAR(72) NOT NULL, `Condition` CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)",
    EXEC(L"CostInitialize", L"100"),
    EXEC(L"FileCost", L"200"),
    EXEC(L"CostFinalize", L"300"),
    EXEC(L"InstallValidate", L"350"),
    EXEC(L"InstallInitialize", L"400"),
    EXEC(L"ProcessComponents", L"410"),
    EXEC(L"UnpublishFeatures", L"420"),
    EXEC(L"RemoveRegistryValues", L"425"),
    EXEC(L"WriteRegistryValues", L"427"),
    EXEC(L"RegisterUser", L"428"),
    EXEC(L"RegisterProduct", L"430"),
    EXEC(L"PublishFeatures", L"440"),
    EXEC(L"PublishProduct", L"450"),
    EXEC(L"InstallFinalize", L"600"),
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
            MsiViewClose(view);
            MsiCloseHandle(view);
        }
    }
    if (res && MsiGetSummaryInformationW(db, NULL, 5, &summary) == ERROR_SUCCESS)
    {
        res = MsiSummaryInfoSetPropertyW(summary, PID_TEMPLATE, VT_LPSTR, 0, NULL, L"Intel;1033") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_REVNUMBER, VT_LPSTR, 0, NULL,
                                         L"{7A4C0D12-3E5F-4B68-9A1D-5C2E7F8B3304}") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_PAGECOUNT, VT_I4, 500, NULL, NULL) == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_WORDCOUNT, VT_I4, 10, NULL, NULL) == ERROR_SUCCESS &&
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

static BOOL key_exists(HKEY root, PCWSTR path)
{
    HKEY key;

    if (RegOpenKeyExW(root, path, 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static void get_record(PCWSTR name, PWSTR value, DWORD size)
{
    value[0] = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, RECORD_KEY, name, RRF_RT_REG_SZ, NULL, value, &size))
        StringCbCopyW(value, size, L"<none>");
}

static BOOL has_context(MSIINSTALLCONTEXT context)
{
    WCHAR name[MAX_PATH];
    DWORD size = ARRAYSIZE(name);

    return MsiGetProductInfoExW(PRODUCT, NULL, context, INSTALLPROPERTY_INSTALLEDPRODUCTNAMEW, name, &size) == ERROR_SUCCESS;
}

/* machine: where the package ends up when the choice made in the UI sequence is followed */
static void test_choice(PCWSTR package, INSTALLUILEVEL level, PCWSTR properties, BOOL machine)
{
    WCHAR a[16], u[16], p[16], d[MAX_PATH], local[MAX_PATH];
    PCWSTR step = properties[0] ? properties : L"(nothing)";
    UINT r;

    if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local) == S_OK)
        StringCbCatW(local, sizeof(local), L"\\Programs\\scope\\");
    else
        local[0] = 0;

    MsiSetInternalUI(level, NULL);
    r = MsiInstallProductW(package, properties);
    ok(r == ERROR_SUCCESS, "%ls: install %u\n", step, r);
    if (r != ERROR_SUCCESS)
        return;

    ok(has_context(MSIINSTALLCONTEXT_MACHINE) == machine, "%ls: registered for the machine: %d\n", step, !machine);
    ok(has_context(MSIINSTALLCONTEXT_USERUNMANAGED) == !machine, "%ls: registered for the user: %d\n", step, machine);
    ok(key_exists(HKEY_LOCAL_MACHINE, UNINSTALL_KEY) == machine, "%ls: uninstall key of the machine\n", step);
    ok(key_exists(HKEY_CURRENT_USER, UNINSTALL_KEY) == !machine, "%ls: uninstall key of the user\n", step);

    get_record(L"a", a, sizeof(a));
    get_record(L"u", u, sizeof(u));
    get_record(L"p", p, sizeof(p));
    get_record(L"d", d, sizeof(d));
    trace("%ls: ALLUSERS '%ls' MSIINSTALLPERUSER '%ls' Privileged '%ls' INSTALLDIR '%ls'\n", step, a, u, p, d);
    ok(!wcscmp(a, machine ? L"1" : L""), "%ls: ALLUSERS '%ls' in the execute sequence\n", step, a);
    ok(!wcscmp(u, machine ? L"" : L"1"), "%ls: MSIINSTALLPERUSER '%ls' in the execute sequence\n", step, u);
    if (machine)
        ok(!wcsstr(d, L"\\Programs\\"), "%ls: INSTALLDIR '%ls' is in the profile\n", step, d);
    else
        ok(local[0] && !wcsicmp(d, local), "%ls: INSTALLDIR '%ls', expected '%ls'\n", step, d, local);

    MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
    r = MsiConfigureProductExW(PRODUCT, INSTALLLEVEL_DEFAULT, INSTALLSTATE_ABSENT, NULL);
    ok(r == ERROR_SUCCESS, "%ls: removal %u\n", step, r);
    ok(!has_context(MSIINSTALLCONTEXT_MACHINE) && !has_context(MSIINSTALLCONTEXT_USERUNMANAGED),
       "%ls: still registered after the removal\n", step);
    RegDeleteKeyW(HKEY_CURRENT_USER, RECORD_KEY);
}

START_TEST(scope)
{
    WCHAR temp[MAX_PATH], package[MAX_PATH];
    BOOL admin = FALSE;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(sid);

    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, sid, &size) || !CheckTokenMembership(NULL, sid, &admin) || !admin)
    {
        skip("Installing for the machine needs an administrator\n");
        return;
    }
    if (has_context(MSIINSTALLCONTEXT_MACHINE) || has_context(MSIINSTALLCONTEXT_USERUNMANAGED))
    {
        skip("The test product is still installed\n");
        return;
    }
    GetTempPathW(ARRAYSIZE(temp), temp);
    StringCbPrintfW(package, sizeof(package), L"%lsmsi_scope.msi", temp);
    if (!create_package(package))
    {
        skip("Cannot create the package\n");
        return;
    }

    /* without the UI sequence the command line decides */
    test_choice(package, INSTALLUILEVEL_NONE, L"", TRUE);
    test_choice(package, INSTALLUILEVEL_NONE, L"MSIINSTALLPERUSER=1", FALSE);
    test_choice(package, INSTALLUILEVEL_NONE, L"CHOICE=1", TRUE);

    /* the UI sequence sets MSIINSTALLPERUSER to CHOICE before ExecuteAction */
    test_choice(package, INSTALLUILEVEL_REDUCED, L"", TRUE);
    test_choice(package, INSTALLUILEVEL_REDUCED, L"CHOICE=1", FALSE);
    test_choice(package, INSTALLUILEVEL_REDUCED, L"MSIINSTALLPERUSER=1 CHOICE=1", FALSE);
    test_choice(package, INSTALLUILEVEL_REDUCED, L"MSIINSTALLPERUSER=1", TRUE);

    MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
    DeleteFileW(package);
}
