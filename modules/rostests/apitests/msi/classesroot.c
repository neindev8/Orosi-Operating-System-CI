/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Where a package registers its classes and file types
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#define COBJMACROS
#include <windows.h>
#include <ole2.h>
#include <oleauto.h>
#include <aclapi.h>
#include <sddl.h>
#include <msi.h>
#include <msidefs.h>
#include <msiquery.h>
#include <strsafe.h>
#include "peruser.h"

#define PRODUCT L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1230}"
#define UPGRADE L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1237}"
#define FAMILY  L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1238}"
#define CLASS   L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1233}"
#define ROWCLSID L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1234}"
#define APPID   L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1235}"
#define TYPELIB L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1236}"

#define SEQUENCE(action, number) \
    L"INSERT INTO `InstallExecuteSequence` (`Action`, `Sequence`) VALUES ('" action L"', " number L")"

#define CONDITION(action, condition, number) \
    L"INSERT INTO `InstallExecuteSequence` (`Action`, `Condition`, `Sequence`) VALUES ('" action L"', '" condition L"', " number L")"

static const PCWSTR Queries[] =
{
    L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` CHAR(0) NOT NULL PRIMARY KEY `Property`)",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '" PRODUCT L"')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('UpgradeCode', '" FAMILY L"')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductName', 'msi_apitest classesroot')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductVersion', '1.0.0')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductLanguage', '1033')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('Manufacturer', 'Orosi')",
    L"CREATE TABLE `Directory` (`Directory` CHAR(72) NOT NULL, `Directory_Parent` CHAR(72), `DefaultDir` CHAR(255) NOT NULL LOCALIZABLE PRIMARY KEY `Directory`)",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('TARGETDIR', '', 'SourceDir')",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('LocalAppDataFolder', 'TARGETDIR', '.')",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('D', 'LocalAppDataFolder', 'msiclass:.')",
    L"CREATE TABLE `Feature` (`Feature` CHAR(38) NOT NULL, `Feature_Parent` CHAR(38), `Title` CHAR(64), `Description` CHAR(255), `Display` SHORT, `Level` SHORT NOT NULL, `Directory_` CHAR(72), `Attributes` SHORT NOT NULL PRIMARY KEY `Feature`)",
    L"INSERT INTO `Feature` (`Feature`, `Feature_Parent`, `Title`, `Description`, `Display`, `Level`, `Directory_`, `Attributes`) VALUES ('f', '', '', '', 0, 1, '', 0)",
    L"CREATE TABLE `Component` (`Component` CHAR(72) NOT NULL, `ComponentId` CHAR(38), `Directory_` CHAR(72) NOT NULL, `Attributes` SHORT NOT NULL, `Condition` CHAR(255), `KeyPath` CHAR(72) PRIMARY KEY `Component`)",
    NULL,
    L"CREATE TABLE `FeatureComponents` (`Feature_` CHAR(38) NOT NULL, `Component_` CHAR(72) NOT NULL PRIMARY KEY `Feature_`, `Component_`)",
    L"INSERT INTO `FeatureComponents` (`Feature_`, `Component_`) VALUES ('f', 'c')",
    L"CREATE TABLE `File` (`File` CHAR(72) NOT NULL, `Component_` CHAR(72) NOT NULL, `FileName` CHAR(255) NOT NULL LOCALIZABLE, `FileSize` LONG NOT NULL, `Version` CHAR(72), `Language` CHAR(20), `Attributes` SHORT, `Sequence` LONG NOT NULL PRIMARY KEY `File`)",
    L"INSERT INTO `File` (`File`, `Component_`, `FileName`, `FileSize`, `Attributes`, `Sequence`) VALUES ('t', 'c', 'msiclass.tlb', 1000, 8192, 1)",
    L"CREATE TABLE `Media` (`DiskId` SHORT NOT NULL, `LastSequence` LONG NOT NULL, `DiskPrompt` CHAR(64), `Cabinet` CHAR(255), `VolumeLabel` CHAR(32), `Source` CHAR(72) PRIMARY KEY `DiskId`)",
    L"INSERT INTO `Media` (`DiskId`, `LastSequence`) VALUES (1, 1)",
    L"CREATE TABLE `Registry` (`Registry` CHAR(72) NOT NULL, `Root` SHORT NOT NULL, `Key` CHAR(255) NOT NULL, `Name` CHAR(255), `Value` CHAR(0), `Component_` CHAR(72) NOT NULL PRIMARY KEY `Registry`)",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('r1', 0, '.msiclassrow', '', 'msiclass.row', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('r2', 0, 'CLSID\\" ROWCLSID L"\\InprocServer32', '', 'x', 'c')",
    L"CREATE TABLE `Class` (`CLSID` CHAR(38) NOT NULL, `Context` CHAR(32) NOT NULL, `Component_` CHAR(72) NOT NULL, `ProgId_Default` CHAR(255), `Description` CHAR(255) LOCALIZABLE, `AppId_` CHAR(38), `FileTypeMask` CHAR(255), `Icon_` CHAR(72), `IconIndex` SHORT, `DefInprocHandler` CHAR(32), `Argument` CHAR(255), `Feature_` CHAR(38) NOT NULL, `Attributes` SHORT PRIMARY KEY `CLSID`, `Context`, `Component_`)",
    L"INSERT INTO `Class` (`CLSID`, `Context`, `Component_`, `ProgId_Default`, `Description`, `AppId_`, `FileTypeMask`, `Feature_`) VALUES ('" CLASS L"', 'LocalServer32', 'c', 'msiclass.prog', 'class', '" APPID L"', '0,2,FFFF,1234', 'f')",
    L"CREATE TABLE `AppId` (`AppId` CHAR(38) NOT NULL, `RemoteServerName` CHAR(255), `LocalService` CHAR(255), `ServiceParameters` CHAR(255), `DllSurrogate` CHAR(255), `ActivateAtStorage` SHORT, `RunAsInteractiveUser` SHORT PRIMARY KEY `AppId`)",
    L"INSERT INTO `AppId` (`AppId`, `RunAsInteractiveUser`) VALUES ('" APPID L"', 1)",
    L"CREATE TABLE `ProgId` (`ProgId` CHAR(255) NOT NULL, `ProgId_Parent` CHAR(255), `Class_` CHAR(38), `Description` CHAR(255) LOCALIZABLE, `Icon_` CHAR(72), `IconIndex` SHORT PRIMARY KEY `ProgId`)",
    L"INSERT INTO `ProgId` (`ProgId`, `Class_`, `Description`) VALUES ('msiclass.prog', '" CLASS L"', 'program')",
    L"CREATE TABLE `Extension` (`Extension` CHAR(255) NOT NULL, `Component_` CHAR(72) NOT NULL, `ProgId_` CHAR(255), `MIME_` CHAR(64), `Feature_` CHAR(38) NOT NULL PRIMARY KEY `Extension`, `Component_`)",
    L"INSERT INTO `Extension` (`Extension`, `Component_`, `ProgId_`, `MIME_`, `Feature_`) VALUES ('msiclassext', 'c', 'msiclass.prog', 'application/x-msiclass', 'f')",
    L"CREATE TABLE `Verb` (`Extension_` CHAR(255) NOT NULL, `Verb` CHAR(32) NOT NULL, `Sequence` SHORT, `Command` CHAR(255) LOCALIZABLE, `Argument` CHAR(255) LOCALIZABLE PRIMARY KEY `Extension_`, `Verb`)",
    L"INSERT INTO `Verb` (`Extension_`, `Verb`, `Sequence`, `Command`, `Argument`) VALUES ('msiclassext', 'open', 1, 'Open', '%1')",
    L"CREATE TABLE `MIME` (`ContentType` CHAR(64) NOT NULL, `Extension_` CHAR(255) NOT NULL, `CLSID` CHAR(38) PRIMARY KEY `ContentType`)",
    L"INSERT INTO `MIME` (`ContentType`, `Extension_`, `CLSID`) VALUES ('application/x-msiclass', 'msiclassext', '" CLASS L"')",
    L"CREATE TABLE `TypeLib` (`LibID` CHAR(38) NOT NULL, `Language` SHORT NOT NULL, `Component_` CHAR(72) NOT NULL, `Version` LONG, `Description` CHAR(128) LOCALIZABLE, `Directory_` CHAR(72), `Feature_` CHAR(38) NOT NULL, `Cost` LONG PRIMARY KEY `LibID`, `Language`, `Component_`)",
    L"INSERT INTO `TypeLib` (`LibID`, `Language`, `Component_`, `Version`, `Description`, `Feature_`) VALUES ('" TYPELIB L"', 0, 'c', 256, 'library', 'f')",
    L"CREATE TABLE `InstallExecuteSequence` (`Action` CHAR(72) NOT NULL, `Condition` CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)",
    SEQUENCE(L"CostInitialize", L"100"),
    SEQUENCE(L"FileCost", L"200"),
    SEQUENCE(L"CostFinalize", L"300"),
    SEQUENCE(L"InstallValidate", L"350"),
    SEQUENCE(L"InstallInitialize", L"400"),
    SEQUENCE(L"ProcessComponents", L"410"),
    SEQUENCE(L"UnpublishFeatures", L"420"),
    CONDITION(L"UnregisterTypeLibraries", L"LIBRARY=1", L"421"),
    SEQUENCE(L"RemoveRegistryValues", L"422"),
    SEQUENCE(L"UnregisterClassInfo", L"423"),
    SEQUENCE(L"UnregisterExtensionInfo", L"424"),
    SEQUENCE(L"UnregisterProgIdInfo", L"425"),
    SEQUENCE(L"UnregisterMIMEInfo", L"426"),
    SEQUENCE(L"RemoveFiles", L"427"),
    SEQUENCE(L"InstallFiles", L"430"),
    SEQUENCE(L"RegisterClassInfo", L"431"),
    SEQUENCE(L"RegisterExtensionInfo", L"432"),
    SEQUENCE(L"RegisterProgIdInfo", L"433"),
    SEQUENCE(L"RegisterMIMEInfo", L"434"),
    SEQUENCE(L"WriteRegistryValues", L"435"),
    CONDITION(L"RegisterTypeLibraries", L"LIBRARY=1", L"436"),
    SEQUENCE(L"RegisterUser", L"437"),
    SEQUENCE(L"RegisterProduct", L"438"),
    SEQUENCE(L"PublishFeatures", L"439"),
    SEQUENCE(L"PublishProduct", L"440"),
    SEQUENCE(L"InstallFinalize", L"600"),
};

static const PCWSTR UpgradeQueries[] =
{
    L"UPDATE `Property` SET `Value` = '" UPGRADE L"' WHERE `Property` = 'ProductCode'",
    L"UPDATE `Property` SET `Value` = '2.0.0' WHERE `Property` = 'ProductVersion'",
    L"UPDATE `Component` SET `ComponentId` = '{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C123A}' WHERE `Component` = 'c'",
    L"UPDATE `Registry` SET `Value` = 'msiclass.new' WHERE `Registry` = 'r1'",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('SystemFolder', 'TARGETDIR', '.')",
    L"CREATE TABLE `Upgrade` (`UpgradeCode` CHAR(38) NOT NULL, `VersionMin` CHAR(20), `VersionMax` CHAR(20), `Language` CHAR(255), `Attributes` LONG NOT NULL, `Remove` CHAR(255), `ActionProperty` CHAR(72) NOT NULL PRIMARY KEY `UpgradeCode`, `VersionMin`, `VersionMax`, `Language`, `Attributes`)",
    L"INSERT INTO `Upgrade` (`UpgradeCode`, `VersionMin`, `VersionMax`, `Attributes`, `ActionProperty`) VALUES ('" FAMILY L"', '1.0.0', '2.0.0', 256, 'OLDPRODUCT')",
    L"CREATE TABLE `CustomAction` (`Action` CHAR(72) NOT NULL, `Type` SHORT NOT NULL, `Source` CHAR(72), `Target` CHAR(255) PRIMARY KEY `Action`)",
    L"INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES ('fail', 1058, 'SystemFolder', '[SystemFolder]cmd.exe /c exit 1')",
    SEQUENCE(L"FindRelatedProducts", L"50"),
    SEQUENCE(L"RemoveExistingProducts", L"405"),
    SEQUENCE(L"fail", L"590"),
};

static const PCWSTR Keys[] =
{
    L".msiclassrow",
    L"CLSID\\" ROWCLSID,
    L"CLSID\\" CLASS,
    L"AppID\\" APPID,
    L"FileType\\" CLASS,
    L"msiclass.prog",
    L"msiclass.prog\\shell\\open\\command",
    L".msiclassext",
    L"MIME\\Database\\Content Type\\application/x-msiclass",
    L"TypeLib\\" TYPELIB,
};

#define VIEW64  0x5
#define VIEW32  0xA
#define MACHINE 0x3
#define USER    0xC

static BOOL create_library(PCWSTR path)
{
    ICreateTypeLib2 *library;
    HRESULT hr;
    GUID guid;

    IIDFromString(TYPELIB, &guid);
    hr = CreateTypeLib2(sizeof(void *) == 8 ? SYS_WIN64 : SYS_WIN32, path, &library);
    if (FAILED(hr))
        return FALSE;
    ICreateTypeLib2_SetGuid(library, &guid);
    ICreateTypeLib2_SetVersion(library, 1, 0);
    ICreateTypeLib2_SetLcid(library, 0);
    ICreateTypeLib2_SetName(library, (LPOLESTR)L"msiclass");
    hr = ICreateTypeLib2_SaveAllChanges(library);
    ICreateTypeLib2_Release(library);
    return SUCCEEDED(hr);
}

static BOOL create_package(PCWSTR path, BOOL win64, BOOL upgrade)
{
    MSIHANDLE db, view, summary;
    WCHAR component[256];
    UINT i, count = ARRAYSIZE(Queries) + (upgrade ? ARRAYSIZE(UpgradeQueries) : 0);
    BOOL res = TRUE;
    PCWSTR query;

    StringCbPrintfW(component, sizeof(component),
                    L"INSERT INTO `Component` (`Component`, `ComponentId`, `Directory_`, `Attributes`, `KeyPath`) "
                    L"VALUES ('c', '{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1232}', 'D', %u, 't')",
                    win64 ? msidbComponentAttributes64bit : 0);
    DeleteFileW(path);
    if (MsiOpenDatabaseW(path, (LPCWSTR)MSIDBOPEN_CREATE, &db) != ERROR_SUCCESS)
        return FALSE;
    for (i = 0; res && i < count; i++)
    {
        query = i < ARRAYSIZE(Queries) ? Queries[i] : UpgradeQueries[i - ARRAYSIZE(Queries)];
        res = MsiDatabaseOpenViewW(db, query ? query : component, &view) == ERROR_SUCCESS;
        if (res)
        {
            res = MsiViewExecute(view, 0) == ERROR_SUCCESS;
            MsiViewClose(view);
            MsiCloseHandle(view);
        }
        if (!res)
            trace("Query %u failed\n", i);
    }
    if (res && MsiGetSummaryInformationW(db, NULL, 5, &summary) == ERROR_SUCCESS)
    {
        res = MsiSummaryInfoSetPropertyW(summary, PID_TEMPLATE, VT_LPSTR, 0, NULL, win64 ? L"x64;1033" : L"Intel;1033") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_REVNUMBER, VT_LPSTR, 0, NULL,
                                         upgrade ? L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1239}"
                                                 : L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1231}") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_PAGECOUNT, VT_I4, 500, NULL, NULL) == ERROR_SUCCESS &&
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

static UINT find_key(PCWSTR name)
{
    static const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
    WCHAR path[256];
    UINT i, found = 0;
    HKEY key;

    StringCbPrintfW(path, sizeof(path), L"Software\\Classes\\%ls", name);
    for (i = 0; i < 4; i++)
    {
        if (!RegOpenKeyExW(i < 2 ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, path, 0, KEY_READ | views[i & 1], &key))
        {
            found |= 1 << i;
            RegCloseKey(key);
        }
    }
    return found;
}

static BOOL Native32;

static void check_keys(PCSTR step, PCWSTR properties, UINT expected, UINT library, BOOL win64, BOOL user_key)
{
    UINT i, found, wanted;
    BOOL separate;

    for (i = 0; i < ARRAYSIZE(Keys); i++)
    {
        wanted = expected;
        separate = !Native32 && !wcsncmp(Keys[i], L"CLSID\\", 6);
        if (separate)
            wanted &= win64 ? VIEW64 : VIEW32;
        else if (!wcsncmp(Keys[i], L"TypeLib\\", 8))
            wanted = library;
        else if (!i && user_key)
            wanted |= USER;
        found = find_key(Keys[i]);
        ok(found == wanted, "%s '%ls', %s: %ls is at %x, expected %x\n", win64 ? "64-bit" : "32-bit", properties, step,
           Keys[i], found, wanted);
    }
}

static void test_install(HANDLE token, PCWSTR package, PCWSTR properties, BOOL win64, UINT place, BOOL user_key)
{
    BOOL library = wcsstr(properties, L"LIBRARY=1") != NULL, success = !token || !library;
    PCWSTR removal = library ? L"REMOVE=ALL LIBRARY=1" : L"REMOVE=ALL";
    UINT r;

    r = token ? run_as(token, package, properties) : MsiInstallProductW(package, properties);
    ok(r == (success ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE), "%s '%ls': install %u\n", token ? "standard" : "elevated", properties, r);
    check_keys("installed", properties, success ? place : 0, success && library ? MACHINE : 0, win64, user_key);
    if (success)
    {
        r = token ? run_as(token, package, removal) : MsiInstallProductW(package, removal);
        ok(r == ERROR_SUCCESS, "%s '%ls': removal %u\n", token ? "standard" : "elevated", properties, r);
        check_keys("removed", properties, 0, 0, win64, user_key);
    }
    if (MsiQueryProductStateW(PRODUCT) != INSTALLSTATE_UNKNOWN)
        MsiConfigureProductW(PRODUCT, 0, INSTALLSTATE_ABSENT);
}

static void test_failed_upgrade(PCWSTR package, PCWSTR upgrade, PCWSTR properties, BOOL win64, UINT place)
{
    HKEY root = place == USER ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    WCHAR value[64] = L"";
    DWORD size = sizeof(value);
    UINT r;

    r = MsiInstallProductW(package, properties);
    ok(r == ERROR_SUCCESS, "'%ls': install %u\n", properties, r);
    r = RegSetKeyValueW(root, L"Software\\Classes\\.msiclassrow", NULL, REG_SZ, L"changed", sizeof(L"changed"));
    ok(r == ERROR_SUCCESS, "'%ls': change %u\n", properties, r);
    r = MsiInstallProductW(upgrade, properties);
    ok(r == ERROR_INSTALL_FAILURE, "'%ls': upgrade %u\n", properties, r);
    ok(MsiQueryProductStateW(PRODUCT) == INSTALLSTATE_DEFAULT, "'%ls': no old product\n", properties);
    check_keys("restored", properties, place, 0, win64, FALSE);
    r = RegGetValueW(root, L"Software\\Classes\\.msiclassrow", NULL, RRF_RT_REG_SZ, NULL, value, &size);
    ok(!r && !wcscmp(value, L"changed"), "'%ls': error %u, value '%ls'\n", properties, r, value);
    if (MsiQueryProductStateW(UPGRADE) != INSTALLSTATE_UNKNOWN)
        MsiConfigureProductW(UPGRADE, 0, INSTALLSTATE_ABSENT);
    r = MsiInstallProductW(package, L"REMOVE=ALL");
    ok(r == ERROR_SUCCESS, "'%ls': removal %u\n", properties, r);
    check_keys("removed after the upgrade", properties, 0, 0, win64, FALSE);
}

#define NODE L"Software\\Classes\\Wow6432Node"

static BOOL delete_node(void)
{
    HKEY key;

    RegDeleteKeyExW(HKEY_CURRENT_USER, NODE L"\\CLSID", KEY_WOW64_64KEY, 0);
    RegDeleteKeyExW(HKEY_CURRENT_USER, NODE, KEY_WOW64_64KEY, 0);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, NODE, 0, KEY_READ | KEY_WOW64_64KEY, &key))
        return TRUE;
    RegCloseKey(key);
    return FALSE;
}

static PWSTR get_security(PCWSTR name)
{
    const SECURITY_INFORMATION info = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    PSECURITY_DESCRIPTOR descriptor;
    PWSTR string = NULL;
    HKEY key;
    LONG r;

    r = RegOpenKeyExW(HKEY_CURRENT_USER, name, 0, READ_CONTROL | KEY_WOW64_64KEY, &key);
    ok(r == ERROR_SUCCESS, "%ls: %ld\n", name, r);
    if (r)
        return NULL;
    r = GetSecurityInfo(key, SE_REGISTRY_KEY, info, NULL, NULL, NULL, NULL, &descriptor);
    ok(r == ERROR_SUCCESS, "%ls: security %ld\n", name, r);
    if (!r)
    {
        ConvertSecurityDescriptorToStringSecurityDescriptorW(descriptor, SDDL_REVISION_1, info, &string, NULL);
        LocalFree(descriptor);
    }
    RegCloseKey(key);
    return string;
}

static HANDLE create_impersonation_token(HANDLE token)
{
    HANDLE copy = NULL;

    ok(DuplicateTokenEx(token, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenImpersonation, &copy), "Token: %lu\n", GetLastError());
    return copy;
}

/* The user must keep the rights to the 32-bit classes which an installation creates first */
static void test_security(HANDLE token, HANDLE installer, PCWSTR package)
{
    static const PCWSTR names[] = { NODE, NODE L"\\CLSID" };
    PWSTR user[2] = { NULL }, installed;
    HANDLE thread = create_impersonation_token(token);
    HKEY key;
    UINT i, r;

    if (!delete_node())
    {
        skip("The user has 32-bit classes\n");
        CloseHandle(thread);
        return;
    }
    SetThreadToken(NULL, thread);
    r = RegCreateKeyExW(HKEY_CURRENT_USER, NODE L"\\CLSID", 0, NULL, 0, KEY_READ | KEY_WOW64_64KEY, NULL, &key, NULL);
    SetThreadToken(NULL, NULL);
    ok(r == ERROR_SUCCESS, "Create as the user: %u\n", r);
    if (!r)
        RegCloseKey(key);
    for (i = 0; i < 2; i++)
        user[i] = get_security(names[i]);
    ok(delete_node(), "The key is still there\n");

    r = installer ? run_as(installer, package, L"ACTION=INSTALL") : MsiInstallProductW(package, L"ACTION=INSTALL");
    ok(r == ERROR_SUCCESS, "Install: %u\n", r);
    for (i = 0; i < 2; i++)
    {
        installed = get_security(names[i]);
        ok(installed && user[i] && !wcscmp(wcsstr(installed, L"D:"), wcsstr(user[i], L"D:")), "%s, %ls: '%ls', by the user '%ls'\n",
           installer ? "standard" : "elevated", names[i], installed, user[i]);
        if (installer)
            ok(installed && user[i] && !wcscmp(installed, user[i]), "%ls: owner '%ls', by the user '%ls'\n", names[i], installed, user[i]);
        else
            ok(installed && !wcsncmp(installed, L"O:BAD:", 6), "%ls: owner '%ls'\n", names[i], installed);
        LocalFree(installed);
        LocalFree(user[i]);
    }

    SetThreadToken(NULL, thread);
    r = RegCreateKeyExW(HKEY_CURRENT_USER, NODE L"\\CLSID\\apitest", 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, NULL, &key, NULL);
    ok(r == ERROR_SUCCESS, "Create below: %u\n", r);
    if (!r)
    {
        r = RegSetValueExW(key, NULL, 0, REG_SZ, (const BYTE *)L"", sizeof(WCHAR));
        ok(r == ERROR_SUCCESS, "Write: %u\n", r);
        RegCloseKey(key);
    }
    r = RegDeleteKeyExW(HKEY_CURRENT_USER, NODE L"\\CLSID\\apitest", KEY_WOW64_64KEY, 0);
    ok(r == ERROR_SUCCESS, "Delete: %u\n", r);
    SetThreadToken(NULL, NULL);
    CloseHandle(thread);

    r = installer ? run_as(installer, package, L"REMOVE=ALL") : MsiInstallProductW(package, L"REMOVE=ALL");
    ok(r == ERROR_SUCCESS, "Removal: %u\n", r);
}

START_TEST(classesroot)
{
    WCHAR temp[MAX_PATH], package[MAX_PATH], upgrade[MAX_PATH], library[MAX_PATH];
    SYSTEM_INFO info;
    HANDLE token;
    HKEY key;
    UINT i;

    GetNativeSystemInfo(&info);
    Native32 = info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL;
    token = create_standard_token();
    if (!token)
    {
        skip("Cannot create a token without administrator rights\n");
        return;
    }
    MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
    GetTempPathW(ARRAYSIZE(temp), temp);
    StringCbPrintfW(package, sizeof(package), L"%lsmsiclass.msi", temp);
    StringCbPrintfW(upgrade, sizeof(upgrade), L"%lsmsiclass2.msi", temp);
    StringCbPrintfW(library, sizeof(library), L"%lsmsiclass.tlb", temp);
    ok(create_library(library), "No type library\n");

    for (i = 0; i < (Native32 ? 1 : 2); i++)
    {
        if (!create_package(package, i, FALSE) || !create_package(upgrade, i, TRUE))
        {
            skip("Cannot create the package\n");
            continue;
        }
        if (!i && !Native32)
        {
            test_security(token, token, package);
            test_security(token, NULL, package);
        }
        test_install(token, package, L"ACTION=INSTALL", i, USER, FALSE);
        test_install(token, package, L"ALLUSERS=2 MSIINSTALLPERUSER=1", i, USER, FALSE);
        test_install(NULL, package, L"ACTION=INSTALL", i, USER, FALSE);
        test_install(token, package, L"LIBRARY=1", i, USER, FALSE);
        test_install(NULL, package, L"LIBRARY=1", i, USER, FALSE);
        test_install(NULL, package, L"ALLUSERS=1 LIBRARY=1", i, MACHINE, FALSE);
        test_install(NULL, package, L"ALLUSERS=1", i, MACHINE, FALSE);
        test_install(NULL, package, L"ALLUSERS=2", i, MACHINE, FALSE);
        RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.msiclassrow", 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL);
        RegCloseKey(key);
        test_install(NULL, package, L"ALLUSERS=1", i, MACHINE, TRUE);
        RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Classes\\.msiclassrow");
        test_failed_upgrade(package, upgrade, L"ACTION=INSTALL", i, USER);
        test_failed_upgrade(package, upgrade, L"ALLUSERS=1", i, MACHINE);
    }
    DeleteFileW(package);
    DeleteFileW(upgrade);
    DeleteFileW(library);
    CloseHandle(token);
}
