/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     The 32-bit and the 64-bit view of the classes of a user
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <sddl.h>
#include <strsafe.h>

#define CLASS   L"{5D0C7A3E-91B4-4E0F-8A26-C1F27B9E6D01}"
#define CLASSES L"Software\\Classes\\"
#define WOW     L"Wow6432Node\\"

LONG WINAPI RegOpenUserClassesRoot(HANDLE token, DWORD options, REGSAM access, PHKEY key);

static const PCWSTR Names[] =
{
    L".apitestview", L"apitest.view", L"*", L"AppID", L"CLSID", L"Component Categories", L"Directory", L"DirectShow",
    L"FileType", L"Installer", L"Interface", L"Media Type", L"MediaFoundation", L"MIME", L"PROTOCOLS", L"Record",
    L"SystemFileAssociations", L"TypeLib",
};

static const REGSAM Views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };

static const BOOL Is32 = sizeof(PVOID) == 4;

static BOOL is_32bit_view(REGSAM view)
{
    return view ? view == KEY_WOW64_32KEY : Is32;
}

static BOOL exists(PCWSTR name)
{
    HKEY key;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, name, 0, KEY_READ | KEY_WOW64_64KEY, &key))
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static void put_class(PCWSTR name, PCWSTR value)
{
    HKEY key;
    LONG r;

    r = RegCreateKeyExW(HKEY_CURRENT_USER, name, 0, NULL, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, NULL, &key, NULL);
    ok(r == ERROR_SUCCESS, "%ls: %ld\n", name, r);
    if (r)
        return;
    RegSetValueExW(key, NULL, 0, REG_SZ, (const BYTE *)value, (lstrlenW(value) + 1) * sizeof(WCHAR));
    RegCloseKey(key);
}

static void check_view_todo(PCSTR path, REGSAM view, HKEY root, PCWSTR name, BOOL expect32, BOOL todo)
{
    WCHAR value[16] = L"";
    DWORD size = sizeof(value);
    HKEY key;
    LONG r;

    r = RegOpenKeyExW(root, name, 0, KEY_QUERY_VALUE | view, &key);
    if (!r)
    {
        r = RegQueryValueExW(key, NULL, NULL, NULL, (BYTE *)value, &size);
        RegCloseKey(key);
    }
    todo_if(is_reactos() && todo)
        ok(!r && !wcscmp(value, expect32 ? L"32" : L"64"), "%s, view %lx: error %ld, value '%ls'\n", path, view, r, value);
}

static void check_view(PCSTR path, REGSAM view, HKEY root, PCWSTR name, BOOL expect32)
{
    check_view_todo(path, view, root, name, expect32, FALSE);
}

static void check_missing(PCWSTR name, REGSAM view)
{
    HKEY key;
    LONG r;

    r = RegOpenKeyExW(HKEY_CURRENT_USER, name, 0, KEY_READ | view, &key);
    ok(r == ERROR_FILE_NOT_FOUND, "%ls, view %lx: %ld\n", name, view, r);
    if (!r)
        RegCloseKey(key);
}

static DWORD WINAPI create_thread(PVOID event)
{
    HKEY key;
    LONG r;

    WaitForSingleObject(event, INFINITE);
    r = RegCreateKeyExW(HKEY_CURRENT_USER, CLASSES L"CLSID\\" CLASS, 0, NULL, 0, KEY_READ | KEY_WOW64_32KEY, NULL, &key, NULL);
    if (!r)
        RegCloseKey(key);
    return r;
}

static BOOL delete_empty_node(void)
{
    UINT i;

    for (i = 0; i < ARRAYSIZE(Names); i++)
    {
        WCHAR name[128];

        StringCbPrintfW(name, sizeof(name), CLASSES WOW L"%ls", Names[i]);
        RegDeleteKeyExW(HKEY_CURRENT_USER, name, KEY_WOW64_64KEY, 0);
    }
    RegDeleteKeyExW(HKEY_CURRENT_USER, CLASSES L"Wow6432Node", KEY_WOW64_64KEY, 0);
    return !exists(CLASSES L"Wow6432Node");
}

static void test_first_class(void)
{
    HANDLE event, threads[4];
    DWORD code;
    UINT i, j;

    if (!delete_empty_node())
    {
        skip("The user has 32-bit classes\n");
        return;
    }
    put_class(CLASSES L"CLSID\\" CLASS, L"64");
    check_missing(CLASSES L"CLSID\\" CLASS, KEY_WOW64_32KEY);
    ok(!exists(CLASSES L"Wow6432Node"), "Opening a class created Wow6432Node\n");
    RegDeleteKeyExW(HKEY_CURRENT_USER, CLASSES L"CLSID\\" CLASS, KEY_WOW64_64KEY, 0);

    for (i = 0; i < 10; i++)
    {
        event = CreateEventW(NULL, TRUE, FALSE, NULL);
        for (j = 0; j < ARRAYSIZE(threads); j++)
            threads[j] = CreateThread(NULL, 0, create_thread, event, 0, NULL);
        SetEvent(event);
        WaitForMultipleObjects(ARRAYSIZE(threads), threads, TRUE, 30000);
        for (j = 0; j < ARRAYSIZE(threads); j++)
        {
            GetExitCodeThread(threads[j], &code);
            ok(code == ERROR_SUCCESS, "Thread %u: %lu\n", j, code);
            CloseHandle(threads[j]);
        }
        CloseHandle(event);
        ok(exists(CLASSES WOW L"CLSID\\" CLASS), "No separate class\n");
        ok(!exists(CLASSES L"CLSID\\" CLASS), "The class is shared\n");
        RegDeleteKeyExW(HKEY_CURRENT_USER, CLASSES WOW L"CLSID\\" CLASS, KEY_WOW64_64KEY, 0);
        ok(delete_empty_node(), "Wow6432Node is not empty\n");
    }
}

static void test_names(void)
{
    WCHAR name[128], shared[128], separate[128];
    BOOL redirected, expect;
    HKEY key;
    UINT i, j;
    LONG r;

    for (i = 0; i < ARRAYSIZE(Names); i++)
    {
        redirected = !wcscmp(Names[i], L"CLSID") || !wcscmp(Names[i], L"DirectShow") || !wcscmp(Names[i], L"Interface") ||
                     !wcscmp(Names[i], L"Media Type") || !wcscmp(Names[i], L"MediaFoundation");
        StringCbPrintfW(shared, sizeof(shared), CLASSES L"%ls\\apitest_view", Names[i]);
        StringCbPrintfW(separate, sizeof(separate), CLASSES WOW L"%ls\\apitest_view", Names[i]);
        for (j = 0; j < ARRAYSIZE(Views); j++)
        {
            StringCbCopyW(name, sizeof(name), shared);
            r = RegCreateKeyExW(HKEY_CURRENT_USER, name, 0, NULL, 0, KEY_READ | Views[j], NULL, &key, NULL);
            if (!r)
                RegCloseKey(key);
            expect = redirected && is_32bit_view(Views[j]);
            ok(r == ERROR_SUCCESS, "%ls, view %lx: %ld\n", Names[i], Views[j], r);
            ok(exists(shared) == !expect, "%ls, view %lx: shared %d\n", Names[i], Views[j], expect);
            ok(exists(separate) == expect, "%ls, view %lx: separate %d\n", Names[i], Views[j], !expect);
            RegDeleteKeyExW(HKEY_CURRENT_USER, shared, KEY_WOW64_64KEY, 0);
            RegDeleteKeyExW(HKEY_CURRENT_USER, separate, KEY_WOW64_64KEY, 0);
        }
        StringCbPrintfW(shared, sizeof(shared), CLASSES L"%ls", Names[i]);
        if (i < 2)
            RegDeleteKeyExW(HKEY_CURRENT_USER, shared, KEY_WOW64_64KEY, 0);
    }
}

static void test_paths(PCWSTR sid)
{
    WCHAR name[256];
    HANDLE token;
    HKEY key;
    UINT i;
    LONG r;

    put_class(CLASSES L"CLSID\\" CLASS, L"64");
    put_class(CLASSES WOW L"CLSID\\" CLASS, L"32");
    OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &token);
    for (i = 0; i < ARRAYSIZE(Views); i++)
    {
        check_view("HKCU", Views[i], HKEY_CURRENT_USER, CLASSES L"CLSID\\" CLASS, is_32bit_view(Views[i]));
        StringCbPrintfW(name, sizeof(name), L"%ls\\" CLASSES L"CLSID\\" CLASS, sid);
        check_view("HKU", Views[i], HKEY_USERS, name, is_32bit_view(Views[i]));
        StringCbPrintfW(name, sizeof(name), L"%ls_Classes\\CLSID\\" CLASS, sid);
        check_view_todo("HKU _Classes", Views[i], HKEY_USERS, name, is_32bit_view(Views[i]), TRUE);
        check_view("HKCR", Views[i], HKEY_CLASSES_ROOT, L"CLSID\\" CLASS, is_32bit_view(Views[i]));
        check_view("HKCU Wow6432Node", Views[i], HKEY_CURRENT_USER, CLASSES WOW L"CLSID\\" CLASS, TRUE);
        check_view("HKCR Wow6432Node", Views[i], HKEY_CLASSES_ROOT, WOW L"CLSID\\" CLASS, TRUE);
        r = RegOpenUserClassesRoot(token, 0, KEY_READ, &key);
        ok(r == ERROR_SUCCESS, "RegOpenUserClassesRoot: %ld\n", r);
        if (!r)
        {
            check_view("RegOpenUserClassesRoot", Views[i], key, L"CLSID\\" CLASS, is_32bit_view(Views[i]));
            RegCloseKey(key);
        }
        r = RegOpenUserClassesRoot(token, 0, KEY_READ | Views[i], &key);
        ok(r == ERROR_SUCCESS, "RegOpenUserClassesRoot, view %lx: %ld\n", Views[i], r);
        if (!r)
        {
            check_view_todo("RegOpenUserClassesRoot with view", 0, key, L"CLSID\\" CLASS, Is32 && is_32bit_view(Views[i]), Is32 && !is_32bit_view(Views[i]));
            RegCloseKey(key);
        }
        if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0, KEY_READ, &key))
        {
            check_view("Classes handle", Views[i], key, L"CLSID\\" CLASS, is_32bit_view(Views[i]));
            check_view("Classes handle Wow6432Node", Views[i], key, WOW L"CLSID\\" CLASS, TRUE);
            RegCloseKey(key);
        }
        if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0, KEY_READ | Views[i], &key))
        {
            check_view_todo("Classes handle with view", 0, key, L"CLSID\\" CLASS, is_32bit_view(Views[i]), is_32bit_view(Views[i]) != Is32);
            RegCloseKey(key);
        }
        if (!RegOpenKeyExW(HKEY_CURRENT_USER, CLASSES L"CLSID", 0, KEY_READ, &key))
        {
            check_view("CLSID handle", Views[i], key, CLASS, Is32 || is_32bit_view(Views[i]));
            RegCloseKey(key);
        }
        if (!RegOpenKeyExW(HKEY_CURRENT_USER, CLASSES L"CLSID", 0, KEY_READ | Views[i], &key))
        {
            check_view("CLSID handle with view", 0, key, CLASS, is_32bit_view(Views[i]));
            RegCloseKey(key);
        }
        check_missing(CLASSES L"CLSID\\{5D0C7A3E-91B4-4E0F-8A26-C1F27B9E6D02}", Views[i]);
        check_missing(CLASSES L"apitest_missing", Views[i]);
    }
    CloseHandle(token);

    r = RegDeleteKeyExW(HKEY_CURRENT_USER, CLASSES L"CLSID\\" CLASS, KEY_WOW64_32KEY, 0);
    ok(r == ERROR_SUCCESS, "Delete: %ld\n", r);
    ok(exists(CLASSES L"CLSID\\" CLASS), "The 64-bit class is gone\n");
    ok(!exists(CLASSES WOW L"CLSID\\" CLASS), "The 32-bit class is there\n");
    RegDeleteKeyExW(HKEY_CURRENT_USER, CLASSES L"CLSID\\" CLASS, KEY_WOW64_64KEY, 0);
    RegDeleteKeyExW(HKEY_CURRENT_USER, CLASSES WOW L"CLSID\\" CLASS, KEY_WOW64_64KEY, 0);
}

typedef HRESULT (WINAPI *COINITIALIZE)(PVOID, DWORD);
typedef HRESULT (WINAPI *COGETCLASSOBJECT)(REFCLSID, DWORD, PVOID, REFIID, PVOID *);

static HRESULT get_class_object(void)
{
    static const CLSID clsid = { 0x5D0C7A3E, 0x91B4, 0x4E0F, { 0x8A, 0x26, 0xC1, 0xF2, 0x7B, 0x9E, 0x6D, 0x01 } };
    static const IID factory = { 1, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
    HMODULE ole32 = LoadLibraryW(L"ole32.dll");
    COINITIALIZE initialize = (COINITIALIZE)GetProcAddress(ole32, "CoInitializeEx");
    COGETCLASSOBJECT get = (COGETCLASSOBJECT)GetProcAddress(ole32, "CoGetClassObject");
    PVOID object;

    initialize(NULL, 0);
    return get(&clsid, 1, NULL, &factory, &object);
}

/* The classes of a user do not count for COM above medium integrity */
static HRESULT run_com(void)
{
    WCHAR self[MAX_PATH], command[MAX_PATH + 32];
    BYTE medium[SECURITY_MAX_SID_SIZE];
    TOKEN_MANDATORY_LABEL label = { { medium, SE_GROUP_INTEGRITY } };
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    DWORD size = sizeof(medium), code = 0;
    HANDLE token, copy;
    BOOL ret;

    CreateWellKnownSid(WinMediumLabelSid, NULL, medium, &size);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &token))
        return 0;
    ret = DuplicateTokenEx(token, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenPrimary, &copy);
    CloseHandle(token);
    ok(ret, "DuplicateTokenEx: %lu\n", GetLastError());
    if (!ret)
        return 0;
    ret = SetTokenInformation(copy, TokenIntegrityLevel, &label, sizeof(label) + size);
    ok(ret, "TokenIntegrityLevel: %lu\n", GetLastError());
    GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
    StringCbPrintfW(command, sizeof(command), L"\"%ls\" RegUserClasses com", self);
    ret = CreateProcessAsUserW(copy, self, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process);
    ok(ret, "CreateProcessAsUserW: %lu\n", GetLastError());
    CloseHandle(copy);
    if (!ret)
        return 0;
    ok(WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0, "The process did not end\n");
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code;
}

static void test_com(void)
{
    static const PCWSTR servers[][2] =
    {
        { L"oleaut32.dll", L"apitest_missing.dll" }, { L"apitest_missing.dll", L"oleaut32.dll" },
        { L"oleaut32.dll", NULL }, { NULL, L"oleaut32.dll" },
    };
    static const PCWSTR keys[] = { CLASSES L"CLSID\\" CLASS, CLASSES WOW L"CLSID\\" CLASS };
    PCWSTR server;
    WCHAR name[256];
    HRESULT hr, expect;
    UINT i, j;

    for (i = 0; i < ARRAYSIZE(servers); i++)
    {
        for (j = 0; j < 2; j++)
        {
            if (!servers[i][j])
                continue;
            StringCbPrintfW(name, sizeof(name), L"%ls\\InprocServer32", keys[j]);
            put_class(name, servers[i][j]);
        }
        server = servers[i][Is32];
        expect = !server ? REGDB_E_CLASSNOTREG : wcscmp(server, L"oleaut32.dll") ? HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND) : CLASS_E_CLASSNOTAVAILABLE;
        hr = run_com();
        todo_if(is_reactos() && expect == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND))
            ok(hr == expect, "Servers %u: %08lx, expected %08lx\n", i, hr, expect);
        for (j = 0; j < 2; j++)
        {
            StringCbPrintfW(name, sizeof(name), L"%ls\\InprocServer32", keys[j]);
            RegDeleteKeyExW(HKEY_CURRENT_USER, name, KEY_WOW64_64KEY, 0);
            RegDeleteKeyExW(HKEY_CURRENT_USER, keys[j], KEY_WOW64_64KEY, 0);
        }
    }
}

START_TEST(RegUserClasses)
{
    BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(buffer);
    SYSTEM_INFO info;
    HANDLE token;
    PWSTR sid;
    char **argv;

    if (winetest_get_mainargs(&argv) > 2 && !strcmp(argv[2], "com"))
        ExitProcess(get_class_object());
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) ||
        !GetTokenInformation(token, TokenUser, buffer, size, &size) ||
        !ConvertSidToStringSidW(((TOKEN_USER *)buffer)->User.Sid, &sid))
    {
        skip("No user\n");
        return;
    }
    CloseHandle(token);
    GetNativeSystemInfo(&info);
    if (info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL)
    {
        skip("One view only\n");
        LocalFree(sid);
        return;
    }
    test_first_class();
    test_names();
    test_paths(sid);
    test_com();
    delete_empty_node();
    LocalFree(sid);
}
