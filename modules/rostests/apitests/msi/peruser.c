/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A caller without administrator rights installs and removes a per-user package
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <msi.h>
#include <msidefs.h>
#include <msiquery.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <strsafe.h>
#include "peruser.h"

#define PRODUCT  L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1224}"
#define SQUASHED L"45A2B1E6E7B0B5C4C916D2A3F1C72142"
#define UPGRADE_SQUASHED L"45A2B1E6E7B0B5C4C916D2A3F1C72152"
#define COMPONENT_SQUASHED L"45A2B1E6E7B0B5C4C916D2A3F1C72162"

#define OTHER_PRODUCT  L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1228}"
#define OTHER_PACKAGE  L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1229}"
#define OTHER_SQUASHED L"45A2B1E6E7B0B5C4C916D2A3F1C72182"

#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" PRODUCT
#define USER_PRODUCT  L"Software\\Microsoft\\Installer\\Products\\" SQUASHED
#define INSTALLER_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Installer\\"

#define SEQUENCE(action, number) \
    L"INSERT INTO `InstallExecuteSequence` (`Action`, `Sequence`) VALUES ('" action L"', " number L")"

#define CONDITION(action, condition, number) \
    L"INSERT INTO `InstallExecuteSequence` (`Action`, `Condition`, `Sequence`) VALUES ('" action L"', '" condition L"', " number L")"

static const PCWSTR Queries[] =
{
    L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` CHAR(0) NOT NULL PRIMARY KEY `Property`)",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '" PRODUCT L"')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('UpgradeCode', '{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1225}')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductName', 'msi_apitest peruser')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductVersion', '1.0.0')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductLanguage', '1033')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('Manufacturer', 'Orosi')",
    L"CREATE TABLE `Directory` (`Directory` CHAR(72) NOT NULL, `Directory_Parent` CHAR(72), `DefaultDir` CHAR(255) NOT NULL LOCALIZABLE PRIMARY KEY `Directory`)",
    L"INSERT INTO `Directory` (`Directory`, `Directory_Parent`, `DefaultDir`) VALUES ('TARGETDIR', '', 'SourceDir')",
    L"CREATE TABLE `Feature` (`Feature` CHAR(38) NOT NULL, `Feature_Parent` CHAR(38), `Title` CHAR(64), `Description` CHAR(255), `Display` SHORT, `Level` SHORT NOT NULL, `Directory_` CHAR(72), `Attributes` SHORT NOT NULL PRIMARY KEY `Feature`)",
    L"INSERT INTO `Feature` (`Feature`, `Feature_Parent`, `Title`, `Description`, `Display`, `Level`, `Directory_`, `Attributes`) VALUES ('f', '', '', '', 0, 1, '', 0)",
    L"CREATE TABLE `Component` (`Component` CHAR(72) NOT NULL, `ComponentId` CHAR(38), `Directory_` CHAR(72) NOT NULL, `Attributes` SHORT NOT NULL, `Condition` CHAR(255), `KeyPath` CHAR(72) PRIMARY KEY `Component`)",
    L"INSERT INTO `Component` (`Component`, `ComponentId`, `Directory_`, `Attributes`, `Condition`, `KeyPath`) VALUES ('c', '{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1226}', 'TARGETDIR', 4, '', 'r')",
    L"CREATE TABLE `FeatureComponents` (`Feature_` CHAR(38) NOT NULL, `Component_` CHAR(72) NOT NULL PRIMARY KEY `Feature_`, `Component_`)",
    L"INSERT INTO `FeatureComponents` (`Feature_`, `Component_`) VALUES ('f', 'c')",
    L"CREATE TABLE `Registry` (`Registry` CHAR(72) NOT NULL, `Root` SHORT NOT NULL, `Key` CHAR(255) NOT NULL, `Name` CHAR(255), `Value` CHAR(0), `Component_` CHAR(72) NOT NULL PRIMARY KEY `Registry`)",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('r', 1, 'Software\\msi_apitest peruser', 'a', '1', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('p', 1, 'Software\\msi_apitest peruser', 'p', '[ProgramFilesFolder]', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('q', 1, 'Software\\msi_apitest peruser', 'q', '[ProgramFiles64Folder]', 'c')",
    L"INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES ('o', 1, 'Software\\msi_apitest peruser', 'o', '[CommonFilesFolder]', 'c')",
    L"CREATE TABLE `Media` (`DiskId` SHORT NOT NULL, `LastSequence` LONG NOT NULL, `DiskPrompt` CHAR(64), `Cabinet` CHAR(255), `VolumeLabel` CHAR(32), `Source` CHAR(72) PRIMARY KEY `DiskId`)",
    L"CREATE TABLE `InstallExecuteSequence` (`Action` CHAR(72) NOT NULL, `Condition` CHAR(255), `Sequence` SHORT PRIMARY KEY `Action`)",
    SEQUENCE(L"CostInitialize", L"100"),
    SEQUENCE(L"FileCost", L"200"),
    SEQUENCE(L"CostFinalize", L"300"),
    SEQUENCE(L"InstallValidate", L"350"),
    SEQUENCE(L"InstallInitialize", L"400"),
    SEQUENCE(L"ProcessComponents", L"410"),
    SEQUENCE(L"UnpublishFeatures", L"420"),
    SEQUENCE(L"RemoveRegistryValues", L"425"),
    SEQUENCE(L"WriteRegistryValues", L"427"),
    SEQUENCE(L"RegisterUser", L"428"),
    SEQUENCE(L"RegisterProduct", L"430"),
    SEQUENCE(L"PublishFeatures", L"440"),
    SEQUENCE(L"PublishProduct", L"450"),
    SEQUENCE(L"InstallFinalize", L"600"),
    L"CREATE TABLE `CustomAction` (`Action` CHAR(72) NOT NULL, `Type` SHORT NOT NULL, `Source` CHAR(72), `Target` CHAR(255) PRIMARY KEY `Action`)",
    L"INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES ('stop1', 1058, 'TARGETDIR', '[SystemFolder]cmd.exe /c exit 1')",
    L"INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES ('stop2', 1058, 'TARGETDIR', '[SystemFolder]cmd.exe /c exit 1')",
    CONDITION(L"stop1", L"STOP=1", L"436"),
    CONDITION(L"stop2", L"STOP=2", L"461"),
};

static WCHAR UserSid[128];

static BOOL create_package(PCWSTR path, PCWSTR template)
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
        res = MsiSummaryInfoSetPropertyW(summary, PID_TEMPLATE, VT_LPSTR, 0, NULL, template) == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_REVNUMBER, VT_LPSTR, 0, NULL,
                                         L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1227}") == ERROR_SUCCESS &&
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

HANDLE create_standard_token(void)
{
    BYTE buffer[SECURITY_MAX_SID_SIZE], user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(buffer);
    SID_AND_ATTRIBUTES admins = { buffer, 0 };
    HANDLE token, restricted = NULL;
    BOOL member = FALSE;
    PWSTR sid;

    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, buffer, &size) ||
        !CheckTokenMembership(NULL, buffer, &member) || !member)
        return NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &token))
        return NULL;
    if (GetTokenInformation(token, TokenUser, user, sizeof(user), &size) &&
        ConvertSidToStringSidW(((TOKEN_USER *)user)->User.Sid, &sid))
    {
        StringCbCopyW(UserSid, sizeof(UserSid), sid);
        LocalFree(sid);
        if (!CreateRestrictedToken(token, DISABLE_MAX_PRIVILEGE, 1, &admins, 0, NULL, 0, NULL, &restricted))
            restricted = NULL;
    }
    CloseHandle(token);
    return restricted;
}

UINT run_as(HANDLE token, PCWSTR package, PCWSTR properties)
{
    WCHAR self[MAX_PATH], command[3 * MAX_PATH];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    DWORD code = ~0u;

    GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
    StringCbPrintfW(command, sizeof(command), L"\"%ls\" peruser \"%ls\" \"%ls\"", self, package, properties);
    if (!CreateProcessAsUserW(token, self, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process))
    {
        ok(FALSE, "CreateProcessAsUserW: %lu\n", GetLastError());
        return code;
    }
    ok(WaitForSingleObject(process.hProcess, 120000) == WAIT_OBJECT_0, "The install did not end\n");
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code;
}

static BOOL key_exists(HKEY root, PCWSTR path, REGSAM view)
{
    HKEY key;

    if (RegOpenKeyExW(root, path, 0, KEY_READ | view, &key) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static BOOL get_string(PCWSTR path, PCWSTR name, REGSAM view, PWSTR value, DWORD size)
{
    DWORD type;
    HKEY key;
    LONG r;

    value[0] = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ | view, &key) != ERROR_SUCCESS)
        return FALSE;
    size -= sizeof(WCHAR);
    ZeroMemory(value, size + sizeof(WCHAR));
    r = RegQueryValueExW(key, name, NULL, &type, (BYTE *)value, &size);
    RegCloseKey(key);
    return r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ);
}

static void check_present(HANDLE token, PCWSTR step, REGSAM view, BOOL present, PWSTR local_package)
{
    WCHAR path[512], value[MAX_PATH];
    HANDLE file, thread_token;
    DWORD attributes, estimated, size;
    UINT i;
    HKEY key;

    ok(key_exists(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, view) == present, "%ls: Uninstall key of the machine\n", step);
    ok(!key_exists(HKEY_CURRENT_USER, UNINSTALL_KEY, view), "%ls: Uninstall key of the user\n", step);
    ok(key_exists(HKEY_CURRENT_USER, USER_PRODUCT, 0) == present, "%ls: product of the user\n", step);
    ok(!key_exists(HKEY_LOCAL_MACHINE, INSTALLER_KEY L"UserData\\S-1-5-18\\Products\\" SQUASHED, KEY_WOW64_64KEY),
       "%ls: product of the machine\n", step);
    ok(get_string(INSTALLER_KEY L"UpgradeCodes\\" UPGRADE_SQUASHED, SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)) == present,
       "%ls: upgrade code of the machine\n", step);
    StringCbPrintfW(path, sizeof(path), INSTALLER_KEY L"UserData\\%ls\\Components\\" COMPONENT_SQUASHED, UserSid);
    ok(get_string(path, SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)) == present, "%ls: component\n", step);
    StringCbPrintfW(path, sizeof(path), INSTALLER_KEY L"UserData\\%ls\\Products\\" SQUASHED L"\\Features", UserSid);
    ok(get_string(path, L"f", KEY_WOW64_64KEY, value, sizeof(value)) == present, "%ls: feature\n", step);

    if (!present)
    {
        for (i = 0; i < 50 && GetFileAttributesW(local_package) != INVALID_FILE_ATTRIBUTES; i++)
            Sleep(100);
        attributes = GetFileAttributesW(local_package);
        ok(attributes == INVALID_FILE_ATTRIBUTES, "%ls: '%ls' is still there\n", step, local_package);
        return;
    }

    get_string(UNINSTALL_KEY, L"DisplayName", view, value, sizeof(value));
    ok(!wcscmp(value, L"msi_apitest peruser"), "%ls: DisplayName '%ls'\n", step, value);
    get_string(UNINSTALL_KEY, L"UninstallString", view, value, sizeof(value));
    ok(!wcsicmp(value, L"MsiExec.exe /I" PRODUCT), "%ls: UninstallString '%ls'\n", step, value);
    estimated = 0;
    size = sizeof(estimated);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, KEY_QUERY_VALUE | view, &key) == ERROR_SUCCESS)
    {
        RegQueryValueExW(key, L"EstimatedSize", NULL, NULL, (BYTE *)&estimated, &size);
        RegCloseKey(key);
    }
    ok(estimated != 0, "%ls: no EstimatedSize\n", step);

    StringCbPrintfW(path, sizeof(path), INSTALLER_KEY L"UserData\\%ls\\Products\\" SQUASHED L"\\InstallProperties", UserSid);
    ok(get_string(path, L"LocalPackage", KEY_WOW64_64KEY, local_package, MAX_PATH * sizeof(WCHAR)), "%ls: LocalPackage\n", step);
    if (DuplicateTokenEx(token, TOKEN_IMPERSONATE | TOKEN_QUERY, NULL, SecurityImpersonation, TokenImpersonation, &thread_token))
    {
        if (SetThreadToken(NULL, thread_token))
        {
            file = CreateFileW(local_package, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            ok(file != INVALID_HANDLE_VALUE, "%ls: '%ls' cannot be read: %lu\n", step, local_package, GetLastError());
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
            file = CreateFileW(local_package, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            ok(file == INVALID_HANDLE_VALUE, "%ls: the user can write '%ls'\n", step, local_package);
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
            RevertToSelf();
        }
        CloseHandle(thread_token);
    }
}

static void check_folder(PCWSTR properties, PCWSTR name, int csidl, PCWSTR user_folder)
{
    WCHAR expected[MAX_PATH] = L"", value[MAX_PATH] = L"";
    DWORD size = sizeof(value);
    LONG r;

    if (wcsstr(properties, L"MSIINSTALLPERUSER=1"))
    {
        SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, expected);
        StringCbCatW(expected, sizeof(expected), user_folder);
    }
    else if (csidl == CSIDL_PROGRAM_FILES && ExpandEnvironmentStringsW(L"%ProgramW6432%\\", expected, ARRAYSIZE(expected)) &&
             expected[0] != L'%')
    {
        /* a 32-bit program gets the x86 folder for the CSIDL */
    }
    else
    {
        SHGetFolderPathW(NULL, csidl, NULL, 0, expected);
        StringCbCatW(expected, sizeof(expected), L"\\");
    }
    r = RegGetValueW(HKEY_CURRENT_USER, L"Software\\msi_apitest peruser", name, RRF_RT_REG_SZ, NULL, value, &size);
    ok(!r && !wcsicmp(value, expected), "'%ls' %ls: %ld '%ls', expected '%ls'\n", properties, name, r, value, expected);
}

static void test_package(HANDLE token, PCWSTR package, PCWSTR properties, REGSAM view)
{
    WCHAR local_package[MAX_PATH] = L"";
    INSTALLSTATE state;
    UINT r;

    r = run_as(token, package, properties);
    ok(r == ERROR_SUCCESS, "Install '%ls': %u\n", properties, r);
    state = MsiQueryProductStateW(PRODUCT);
    ok(state == INSTALLSTATE_DEFAULT, "Install '%ls': state %d\n", properties, state);
    check_present(token, L"Install", view, TRUE, local_package);
    check_folder(properties, L"p", CSIDL_PROGRAM_FILESX86, L"\\Programs\\");
    check_folder(properties, L"o", CSIDL_PROGRAM_FILES_COMMONX86, L"\\Programs\\Common\\");
    if (view == KEY_WOW64_64KEY)
        check_folder(properties, L"q", CSIDL_PROGRAM_FILES, L"\\Programs\\");

    r = run_as(token, package, L"REMOVE=ALL");
    ok(r == ERROR_SUCCESS, "Removal '%ls': %u\n", properties, r);
    state = MsiQueryProductStateW(PRODUCT);
    ok(state == INSTALLSTATE_UNKNOWN, "Removal '%ls': state %d\n", properties, state);
    check_present(token, L"Removal", view, FALSE, local_package);

    if (state != INSTALLSTATE_UNKNOWN)
        MsiInstallProductW(package, L"REMOVE=ALL");
}

static UINT count_packages(void)
{
    WCHAR path[MAX_PATH];
    WIN32_FIND_DATAW data;
    HANDLE find;
    UINT count = 0;

    GetSystemWindowsDirectoryW(path, ARRAYSIZE(path));
    StringCbCatW(path, sizeof(path), L"\\Installer\\*.msi");
    find = FindFirstFileW(path, &data);
    if (find == INVALID_HANDLE_VALUE)
        return 0;
    do
        count++;
    while (FindNextFileW(find, &data));
    FindClose(find);
    return count;
}

/* STOP=1: after RegisterProduct, STOP=2: after PublishProduct. token: NULL for the caller */
static void test_rollback(HANDLE token, PCWSTR package, PCWSTR properties, REGSAM view)
{
    WCHAR path[512];
    UINT i, r, count = count_packages();

    r = token ? run_as(token, package, properties) : MsiInstallProductW(package, properties);
    ok(r == ERROR_INSTALL_FAILURE, "'%ls': %u\n", properties, r);
    ok(MsiQueryProductStateW(PRODUCT) == INSTALLSTATE_UNKNOWN, "'%ls': the product is there\n", properties);
    check_present(token, properties, view, FALSE, L"");
    StringCbPrintfW(path, sizeof(path), INSTALLER_KEY L"UserData\\%ls\\Products\\" SQUASHED, UserSid);
    ok(!key_exists(HKEY_LOCAL_MACHINE, path, KEY_WOW64_64KEY), "'%ls': data of the user\n", properties);
    ok(!key_exists(HKEY_CURRENT_USER, L"Software\\msi_apitest peruser", 0), "'%ls': key of the package\n", properties);
    for (i = 0; i < 50 && count_packages() > count; i++)
        Sleep(100);
    ok(count_packages() == count, "'%ls': %u packages, before %u\n", properties, count_packages(), count);
}

static BOOL make_other_product(PCWSTR package)
{
    MSIHANDLE db, view, info;
    WCHAR query[256];
    BOOL res = FALSE;

    if (MsiOpenDatabaseW(package, (LPCWSTR)MSIDBOPEN_TRANSACT, &db) != ERROR_SUCCESS)
        return FALSE;
    StringCbPrintfW(query, sizeof(query), L"UPDATE `Property` SET `Value` = '%ls' WHERE `Property` = 'ProductCode'",
                     OTHER_PRODUCT);
    if (MsiDatabaseOpenViewW(db, query, &view) == ERROR_SUCCESS)
    {
        res = MsiViewExecute(view, 0) == ERROR_SUCCESS;
        MsiViewClose(view);
        MsiCloseHandle(view);
    }
    if (res && MsiGetSummaryInformationW(db, NULL, 1, &info) == ERROR_SUCCESS)
    {
        res = MsiSummaryInfoSetPropertyW(info, PID_REVNUMBER, VT_LPSTR, 0, NULL, OTHER_PACKAGE) == ERROR_SUCCESS &&
              MsiSummaryInfoPersist(info) == ERROR_SUCCESS;
        MsiCloseHandle(info);
    }
    res = res && MsiDatabaseCommit(db) == ERROR_SUCCESS;
    MsiCloseHandle(db);
    return res;
}

static void test_shared_upgrade_code(PCWSTR package)
{
    WCHAR value[MAX_PATH];
    UINT r;

    r = MsiInstallProductW(package, L"ACTION=INSTALL");
    ok(r == ERROR_SUCCESS, "First product: %u\n", r);
    if (!make_other_product(package))
    {
        skip("Cannot change the package\n");
        MsiConfigureProductW(PRODUCT, 0, INSTALLSTATE_ABSENT);
        return;
    }
    r = MsiInstallProductW(package, L"ACTION=INSTALL");
    ok(r == ERROR_SUCCESS, "Second product: %u\n", r);
    ok(get_string(INSTALLER_KEY L"UpgradeCodes\\" UPGRADE_SQUASHED, OTHER_SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)),
       "The second product has no upgrade code\n");
    r = MsiConfigureProductW(OTHER_PRODUCT, 0, INSTALLSTATE_ABSENT);
    ok(r == ERROR_SUCCESS, "Removal of the second product: %u\n", r);
    ok(!get_string(INSTALLER_KEY L"UpgradeCodes\\" UPGRADE_SQUASHED, OTHER_SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)),
       "The second product still has its upgrade code\n");
    ok(get_string(INSTALLER_KEY L"UpgradeCodes\\" UPGRADE_SQUASHED, SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)),
       "The first product has lost its upgrade code\n");
    r = MsiConfigureProductW(PRODUCT, 0, INSTALLSTATE_ABSENT);
    ok(r == ERROR_SUCCESS, "Removal of the first product: %u\n", r);
}

static void stop_service(void)
{
    SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE service = OpenServiceW(manager, L"msiserver", SERVICE_STOP | SERVICE_QUERY_STATUS);
    SERVICE_STATUS status;
    UINT i;

    ControlService(service, SERVICE_CONTROL_STOP, &status);
    for (i = 0; i < 100 && QueryServiceStatus(service, &status) && status.dwCurrentState != SERVICE_STOPPED; i++)
        Sleep(100);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
}

/* old: registered before msi.dll wrote the UpgradeCode value */
static void test_elevated_first(HANDLE token, PCWSTR package, BOOL old)
{
    WCHAR path[512], value[MAX_PATH];
    HKEY key;
    UINT r;

    r = MsiInstallProductW(package, L"ACTION=INSTALL");
    ok(r == ERROR_SUCCESS, "Install: %u\n", r);
    ok(get_string(INSTALLER_KEY L"UpgradeCodes\\" UPGRADE_SQUASHED, SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)),
       "The product has no upgrade code\n");
    if (old)
    {
        StringCbPrintfW(path, sizeof(path), INSTALLER_KEY L"UserData\\%ls\\Products\\" SQUASHED L"\\InstallProperties", UserSid);
        ok(!RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &key), "No '%ls'\n", path);
        RegDeleteValueW(key, L"UpgradeCode");
        RegCloseKey(key);
        stop_service();
    }
    r = run_as(token, package, L"REMOVE=ALL");
    ok(r == ERROR_SUCCESS, "Removal: %u\n", r);
    ok(MsiQueryProductStateW(PRODUCT) == INSTALLSTATE_UNKNOWN, "The product is there\n");
    ok(!get_string(INSTALLER_KEY L"UpgradeCodes\\" UPGRADE_SQUASHED, SQUASHED, KEY_WOW64_64KEY, value, sizeof(value)),
       "The product still has its upgrade code\n");
}

static void test_user_before_machine(HANDLE token, PCWSTR package)
{
    static const WCHAR machine_product[] = L"Software\\Classes\\Installer\\Products\\" SQUASHED;
    HKEY key;
    LONG res;
    UINT r;

    r = run_as(token, package, L"ACTION=INSTALL");
    ok(r == ERROR_SUCCESS, "Install: %u\n", r);
    res = RegCreateKeyExW(HKEY_LOCAL_MACHINE, machine_product, 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, NULL, &key, NULL);
    ok(!res, "Key of the machine: %ld\n", res);
    if (!res)
    {
        RegSetValueExW(key, L"ProductName", 0, REG_SZ, (const BYTE *)L"machine", sizeof(L"machine"));
        RegCloseKey(key);
    }
    r = run_as(token, package, L"REMOVE=ALL");
    ok(r == ERROR_SUCCESS, "Removal: %u\n", r);
    ok(!key_exists(HKEY_CURRENT_USER, USER_PRODUCT, 0), "The product of the user is still there\n");
    ok(key_exists(HKEY_LOCAL_MACHINE, machine_product, KEY_WOW64_64KEY), "The product of the machine is gone\n");
    res = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, machine_product, KEY_WOW64_64KEY, 0);
    ok(!res, "Key of the machine is not removed: %ld\n", res);
    if (MsiQueryProductStateW(PRODUCT) != INSTALLSTATE_UNKNOWN)
        MsiConfigureProductW(PRODUCT, 0, INSTALLSTATE_ABSENT);
}

static void test_key_without_product(PCWSTR package)
{
    HKEY key;
    LONG res;
    UINT r;

    r = MsiInstallProductW(package, L"ALLUSERS=1");
    ok(r == ERROR_SUCCESS, "Install: %u\n", r);
    res = RegCreateKeyExW(HKEY_CURRENT_USER, USER_PRODUCT, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL);
    ok(!res, "Key of the user: %ld\n", res);
    if (!res)
    {
        RegSetValueExW(key, L"ProductName", 0, REG_SZ, (const BYTE *)L"user", sizeof(L"user"));
        RegCloseKey(key);
    }
    r = MsiConfigureProductW(PRODUCT, 0, INSTALLSTATE_ABSENT);
    /* on Windows 11 the key hides the product of the machine */
    ok(r == (is_reactos() ? ERROR_SUCCESS : ERROR_UNKNOWN_PRODUCT), "Removal: %u\n", r);
    ok(key_exists(HKEY_LOCAL_MACHINE, L"Software\\Classes\\Installer\\Products\\" SQUASHED, KEY_WOW64_64KEY) == !is_reactos(),
       "The product of the machine\n");
    RegDeleteTreeW(HKEY_CURRENT_USER, USER_PRODUCT);
    if (MsiQueryProductStateW(PRODUCT) != INSTALLSTATE_UNKNOWN)
        MsiConfigureProductW(PRODUCT, 0, INSTALLSTATE_ABSENT);
}

START_TEST(peruser)
{
    WCHAR temp[MAX_PATH], package[MAX_PATH];
    SYSTEM_INFO info;
    HANDLE token;
    PWSTR *args;
    INT count;
    UINT r;

    args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (args && count == 4)
    {
        MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
        ExitProcess(MsiInstallProductW(args[2], args[3]));
    }
    LocalFree(args);

    token = create_standard_token();
    if (!token)
    {
        skip("Cannot create a token without administrator rights\n");
        return;
    }
    MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
    GetTempPathW(ARRAYSIZE(temp), temp);
    StringCbPrintfW(package, sizeof(package), L"%lsmsi_peruser.msi", temp);

    if (create_package(package, L"Intel;1033"))
    {
        test_package(token, package, L"ACTION=INSTALL", KEY_WOW64_32KEY);
        test_package(token, package, L"ALLUSERS=2 MSIINSTALLPERUSER=1", KEY_WOW64_32KEY);
        test_rollback(NULL, package, L"STOP=1", KEY_WOW64_32KEY);
        test_rollback(NULL, package, L"STOP=2", KEY_WOW64_32KEY);
        /* Windows 11 undoes the registration with the rights of the user, which fails */
        if (is_reactos())
        {
            test_rollback(token, package, L"STOP=1", KEY_WOW64_32KEY);
            test_rollback(token, package, L"STOP=2", KEY_WOW64_32KEY);
        }
        else
        {
            skip("Windows Installer\n");
        }
        test_elevated_first(token, package, FALSE);
        test_elevated_first(token, package, TRUE);
        test_user_before_machine(token, package);
        test_key_without_product(package);
        r = run_as(token, package, L"ALLUSERS=2");
        ok(r == ERROR_INSTALL_FAILURE, "ALLUSERS=2: %u\n", r);
        ok(MsiQueryProductStateW(PRODUCT) == INSTALLSTATE_UNKNOWN, "ALLUSERS=2: the product is there\n");
    }
    else
    {
        skip("Cannot create the 32-bit package\n");
    }

    GetNativeSystemInfo(&info);
    if (info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64)
        skip("No 64-bit packages here\n");
    else if (create_package(package, L"x64;1033"))
    {
        test_package(token, package, L"ACTION=INSTALL", KEY_WOW64_64KEY);
        test_package(token, package, L"ALLUSERS=2 MSIINSTALLPERUSER=1", KEY_WOW64_64KEY);
    }
    else
        skip("Cannot create the 64-bit package\n");

    if (create_package(package, L"Intel;1033"))
        test_shared_upgrade_code(package);
    else
        skip("Cannot create the package\n");

    DeleteFileW(package);
    CloseHandle(token);
}
