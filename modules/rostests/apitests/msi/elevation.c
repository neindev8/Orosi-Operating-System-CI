/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     MsiRunningElevated and MsiTrueAdminUser follow the caller's token
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <msi.h>
#include <msidefs.h>
#include <msiquery.h>
#include <strsafe.h>

static const PCWSTR Queries[] =
{
    L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` CHAR(0) NOT NULL PRIMARY KEY `Property`)",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductName', 'msi_apitest elevation')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductVersion', '1.0.0')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductLanguage', '1033')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('Manufacturer', 'Orosi')",
    L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '{7C1D9E52-3A64-4B18-8E0F-52D9A6B3C471}')",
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
    }
    if (res && MsiGetSummaryInformationW(db, NULL, 5, &summary) == ERROR_SUCCESS)
    {
        res = MsiSummaryInfoSetPropertyW(summary, PID_TEMPLATE, VT_LPSTR, 0, NULL, L"Intel;1033") == ERROR_SUCCESS &&
              MsiSummaryInfoSetPropertyW(summary, PID_REVNUMBER, VT_LPSTR, 0, NULL,
                                         L"{1B4E8A07-6D23-4C95-A1F8-30E7B9D2C654}") == ERROR_SUCCESS &&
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

static BOOL property_is_set(MSIHANDLE package, PCWSTR name)
{
    WCHAR value[16] = L"";
    DWORD size = ARRAYSIZE(value);

    return MsiGetPropertyW(package, name, value, &size) == ERROR_SUCCESS && value[0] == L'1';
}

/* An administrator whose token is filtered is a true administrator that does not run elevated */
static void token_state(BOOL *elevated, BOOL *true_admin)
{
    SID_IDENTIFIER_AUTHORITY nt = { SECURITY_NT_AUTHORITY };
    TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
    PSID admins = NULL;
    HANDLE token;
    DWORD size;
    BOOL member = FALSE;

    *elevated = *true_admin = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return;
    if (!GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &size))
        type = TokenElevationTypeDefault;
    CloseHandle(token);
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                 0, 0, 0, 0, 0, 0, &admins))
    {
        if (!CheckTokenMembership(NULL, admins, &member))
            member = FALSE;
        FreeSid(admins);
    }
    *elevated = type != TokenElevationTypeLimited && member;
    *true_admin = *elevated || type == TokenElevationTypeLimited;
}

START_TEST(elevation)
{
    WCHAR path[MAX_PATH];
    MSIHANDLE package;
    BOOL elevated, true_admin;
    UINT r;

    GetTempPathW(ARRAYSIZE(path), path);
    StringCchCatW(path, ARRAYSIZE(path), L"msielev.msi");
    if (!create_package(path))
    {
        skip("Cannot create the test package\n");
        return;
    }

    MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
    r = MsiOpenPackageW(path, &package);
    ok(r == ERROR_SUCCESS, "MsiOpenPackage: got %u\n", r);
    if (r == ERROR_SUCCESS)
    {
        token_state(&elevated, &true_admin);
        ok(property_is_set(package, L"MsiRunningElevated") == elevated,
           "MsiRunningElevated: expected %d\n", elevated);
        ok(property_is_set(package, L"MsiTrueAdminUser") == true_admin,
           "MsiTrueAdminUser: expected %d\n", true_admin);
        ok(property_is_set(package, L"AdminUser") == elevated,
           "AdminUser: expected %d\n", elevated);
        ok(property_is_set(package, L"Privileged") == elevated,
           "Privileged: expected %d\n", elevated);
        MsiCloseHandle(package);
    }
    DeleteFileW(path);
}
