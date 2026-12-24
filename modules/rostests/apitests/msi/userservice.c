/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     What the installer service accepts from a user
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <winsvc.h>
#include <winioctl.h>
#include <rpc.h>
#include <sddl.h>
#include <strsafe.h>
#include "msiuser_c.h"

#define ENTRY_GUID     L"{6E1B2A54-0B7E-4C5B-9C61-2D3A1F7C1230}"
#define ENTRY_SQUASHED L"45A2B1E6E7B0B5C4C916D2A3F1C72103"
#define COMP_SQUASHED  L"45A2B1E6E7B0B5C4C916D2A3F1C72113"
#define CODE_TAIL      L"E7B0B5C4C916D2A3F1C72103"
#define UPGRADE_CODES  L"Software\\Microsoft\\Windows\\CurrentVersion\\Installer\\UpgradeCodes\\"
#define UNINSTALL      L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
#define USERDATA       L"Software\\Microsoft\\Windows\\CurrentVersion\\Installer\\UserData\\"
#define VIEW64         (KEY_READ | KEY_WOW64_64KEY)

LONG __stdcall NtCreateLowBoxToken(PHANDLE Token, HANDLE Existing, DWORD Access, PVOID Attributes, PSID Package,
                                   ULONG Count, PVOID Capabilities, ULONG HandleCount, HANDLE *Handles);

static const GUID Product = { 0x6E1B2A54, 0x0B7E, 0x4C5B, { 0x9C, 0x61, 0x2D, 0x3A, 0x1F, 0x7C, 0x12, 0x30 } };
static const GUID Component = { 0x6E1B2A54, 0x0B7E, 0x4C5B, { 0x9C, 0x61, 0x2D, 0x3A, 0x1F, 0x7C, 0x12, 0x31 } };
static const GUID Zero;
static handle_t Binding;
static WCHAR UserSid[128], Package[MAX_PATH];

void * __RPC_USER midl_user_allocate(SIZE_T size) { return malloc(size); }
void __RPC_USER midl_user_free(void *pointer) { free(pointer); }

static LONG WINAPI rpc_filter(EXCEPTION_POINTERS *pointers)
{
    return I_RpcExceptionFilter(pointers->ExceptionRecord->ExceptionCode);
}

#define RPC_CALL(r, call) \
    _SEH2_TRY { r = call; } _SEH2_EXCEPT(rpc_filter(_SEH2_GetExceptionInformation())) { r = _SEH2_GetExceptionCode(); } _SEH2_END

static DWORD connect_service(void)
{
    WCHAR protocol[] = L"ncalrpc", endpoint[] = MSIUSER_ENDPOINT;
    BYTE system[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(system);
    RPC_SECURITY_QOS_V3_W qos = { RPC_C_SECURITY_QOS_VERSION_3, 0, RPC_C_QOS_IDENTITY_DYNAMIC,
                                  RPC_C_IMP_LEVEL_IMPERSONATE, 0, { NULL }, system };
    RPC_WSTR text;
    DWORD r;

    CreateWellKnownSid(WinLocalSystemSid, NULL, system, &size);
    r = RpcStringBindingComposeW(NULL, protocol, NULL, endpoint, NULL, &text);
    if (r) return r;
    r = RpcBindingFromStringBindingW(text, &Binding);
    RpcStringFreeW(&text);
    if (r) return r;
    return RpcBindingSetAuthInfoExW(Binding, NULL, RPC_C_AUTHN_LEVEL_NONE, RPC_C_AUTHN_WINNT, NULL, 0,
                                    (RPC_SECURITY_QOS *)&qos);
}

static void disconnect(void)
{
    if (Binding)
        RpcBindingFree(&Binding);
}

static void set_text(MSIUSER_STRING *string, PCWSTR text)
{
    string->Buffer = (PWSTR)text;
    string->Length = lstrlenW(text);
}

static void init_product(MSIUSER_PRODUCT *product, PCWSTR package)
{
    ZeroMemory(product, sizeof(*product));
    product->ProductCode = Product;
    product->Platform = MsiUserPlatformX86;
    set_text(&product->DisplayName, L"msi_apitest userservice");
    set_text(&product->DisplayVersion, L"1.0");
    product->Package.Buffer = (PWSTR)package;
    product->Package.Length = lstrlenW(package);
}

static DWORD register_product(MSIUSER_PRODUCT *product)
{
    DWORD r;

    RPC_CALL(r, RMsiUserRegisterProduct(Binding, product));
    return r;
}

static DWORD register_path(PCWSTR package)
{
    MSIUSER_PRODUCT product;

    init_product(&product, package);
    return register_product(&product);
}

static DWORD set_component(const GUID *product, const GUID *component, DWORD flags, PCWSTR path, DWORD length)
{
    MSIUSER_COMPONENT request = { *component, flags, { length, (PWSTR)path } };
    DWORD r;

    RPC_CALL(r, RMsiUserSetComponents(Binding, (GUID *)product, 1, &request));
    return r;
}

static DWORD set_feature(PCWSTR name, PCWSTR components)
{
    MSIUSER_FEATURE request;
    DWORD r;

    set_text(&request.Name, name);
    request.Components.Buffer = (PWSTR)components;
    request.Components.Length = lstrlenW(components);
    RPC_CALL(r, RMsiUserSetFeatures(Binding, (GUID *)&Product, 1, &request));
    return r;
}

static DWORD remove_product(const GUID *product)
{
    DWORD r;

    RPC_CALL(r, RMsiUserRemoveProduct(Binding, (GUID *)product));
    return r;
}

static BOOL key_exists(PCWSTR path, REGSAM access)
{
    HKEY key;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, &key)) return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static PCWSTR user_path(PCWSTR tail)
{
    static WCHAR path[512];

    StringCbPrintfW(path, sizeof(path), USERDATA L"%ls\\%ls", UserSid, tail);
    return path;
}

static BOOL get_value(PCWSTR path, PCWSTR name, REGSAM access, PWSTR value)
{
    DWORD size = MAX_PATH * sizeof(WCHAR);

    value[0] = 0;
    return !RegGetValueW(HKEY_LOCAL_MACHINE, path, name,
                         RRF_RT_ANY | RRF_NOEXPAND | (access & KEY_WOW64_32KEY ? RRF_SUBKEY_WOW6432KEY : RRF_SUBKEY_WOW6464KEY),
                         NULL, value, &size);
}

static BOOL set_value(PCWSTR path, PCWSTR name, REGSAM view, PCWSTR value)
{
    HKEY key;
    LONG r;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_WRITE | view, NULL, &key, NULL)) return FALSE;
    r = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, (lstrlenW(value) + 1) * sizeof(WCHAR));
    RegCloseKey(key);
    return !r;
}

static BOOL set_number(PCWSTR path, PCWSTR name, REGSAM view, DWORD value)
{
    HKEY key;
    LONG r;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_WRITE | view, NULL, &key, NULL)) return FALSE;
    r = RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
    RegCloseKey(key);
    return !r;
}

static void delete_key(PCWSTR path, REGSAM view)
{
    HKEY key;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_ALL_ACCESS | view, &key)) return;
    RegDeleteTreeW(key, NULL);
    RegCloseKey(key);
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, path, view, 0);
}

static HANDLE impersonation(HANDLE token)
{
    HANDLE result = NULL;

    DuplicateTokenEx(token, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenImpersonation, &result);
    return result;
}

static BOOL set_integrity(HANDLE token, WELL_KNOWN_SID_TYPE type)
{
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(sid);
    TOKEN_MANDATORY_LABEL label = { { sid, SE_GROUP_INTEGRITY } };

    return CreateWellKnownSid(type, NULL, sid, &size) &&
           SetTokenInformation(token, TokenIntegrityLevel, &label, sizeof(label) + size);
}

static HANDLE create_user_token(HANDLE self)
{
    BYTE admins[SECURITY_MAX_SID_SIZE], user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(admins);
    SID_AND_ATTRIBUTES disabled = { admins, 0 };
    HANDLE primary, token;
    PWSTR sid;

    if (!GetTokenInformation(self, TokenUser, user, sizeof(user), &size) ||
        !ConvertSidToStringSidW(((TOKEN_USER *)user)->User.Sid, &sid))
        return NULL;
    StringCbCopyW(UserSid, sizeof(UserSid), sid);
    LocalFree(sid);
    size = sizeof(admins);
    CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, admins, &size);
    if (!CreateRestrictedToken(self, DISABLE_MAX_PRIVILEGE, 1, &disabled, 0, NULL, 0, NULL, &primary))
        return NULL;
    set_integrity(primary, WinMediumLabelSid);
    token = impersonation(primary);
    CloseHandle(primary);
    return token;
}

static void test_rights(HANDLE token)
{
    static const struct { DWORD access; BOOL granted; } tests[] =
    {
        { SERVICE_START, TRUE },
        { SERVICE_QUERY_STATUS, TRUE },
        { SERVICE_STOP, FALSE },
        { SERVICE_PAUSE_CONTINUE, FALSE },
        { SERVICE_CHANGE_CONFIG, FALSE },
        { DELETE, FALSE },
        { WRITE_DAC, FALSE },
        { WRITE_OWNER, FALSE },
    };
    SC_HANDLE manager, service;
    UINT i;

    SetThreadToken(NULL, token);
    manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    ok(manager != NULL, "OpenSCManagerW: %lu\n", GetLastError());
    for (i = 0; i < ARRAYSIZE(tests); i++)
    {
        SetLastError(0);
        service = OpenServiceW(manager, L"msiserver", tests[i].access);
        ok((service != NULL) == tests[i].granted, "Access %#lx: %lu\n", tests[i].access, GetLastError());
        if (service)
            CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
    RevertToSelf();
}

static BOOL start_service(void)
{
    SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE service = OpenServiceW(manager, L"msiserver", SERVICE_START | SERVICE_QUERY_STATUS);
    SERVICE_STATUS status = { 0 };
    UINT i;

    StartServiceW(service, 0, NULL);
    for (i = 0; i < 100 && QueryServiceStatus(service, &status) && status.dwCurrentState != SERVICE_RUNNING; i++)
        Sleep(100);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return status.dwCurrentState == SERVICE_RUNNING;
}

static void test_caller(PCSTR name, HANDLE token)
{
    DWORD r;

    if (token ? !SetThreadToken(NULL, token) : !ImpersonateAnonymousToken(GetCurrentThread()))
    {
        skip("%s: %lu\n", name, GetLastError());
        return;
    }
    disconnect();
    r = connect_service();
    if (!r)
        r = remove_product(&Product);
    ok(r != ERROR_SUCCESS && r != ERROR_UNKNOWN_PRODUCT, "%s: %lu\n", name, r);
    if (!r || r == ERROR_UNKNOWN_PRODUCT)
        r = register_path(Package);
    RevertToSelf();
    ok(!key_exists(user_path(L"Products\\" ENTRY_SQUASHED), VIEW64), "%s: product registered\n", name);
    trace("%s: %lu\n", name, r);
    if (token)
        CloseHandle(token);
}

static void test_callers(HANDLE self, HANDLE user)
{
    SID_IDENTIFIER_AUTHORITY authority = { { 0, 0, 0, 0, 0, 15 } };
    BYTE everyone[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(everyone);
    SID_AND_ATTRIBUTES restricting = { everyone, 0 };
    HANDLE token = NULL, primary = NULL;
    PSID package;

    DuplicateTokenEx(user, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenImpersonation, &token);
    if (token && !set_integrity(token, WinLowLabelSid))
    {
        CloseHandle(token);
        token = NULL;
    }
    ok(token != NULL, "Low integrity: no token: %lu\n", GetLastError());
    if (token)
        test_caller("Low integrity", token);

    CreateWellKnownSid(WinWorldSid, NULL, everyone, &size);
    token = NULL;
    if (CreateRestrictedToken(self, 0, 0, NULL, 0, NULL, 1, &restricting, &primary))
    {
        token = impersonation(primary);
        CloseHandle(primary);
    }
    ok(token != NULL, "Restricted: no token: %lu\n", GetLastError());
    if (token)
        test_caller("Restricted", token);

    token = primary = NULL;
    if (AllocateAndInitializeSid(&authority, 8, SECURITY_APP_PACKAGE_BASE_RID, 1, 2, 3, 4, 5, 6, 7, &package))
    {
        if (NtCreateLowBoxToken(&primary, self, TOKEN_ALL_ACCESS, NULL, package, 0, NULL, 0, NULL) >= 0)
        {
            token = impersonation(primary);
            CloseHandle(primary);
        }
        FreeSid(package);
    }
    ok(token != NULL, "AppContainer: no token: %lu\n", GetLastError());
    if (token)
        test_caller("AppContainer", token);

    test_caller("Anonymous", NULL);
    disconnect();
}

static void test_values(HANDLE user)
{
    WCHAR directory[MAX_PATH], stream[MAX_PATH + 8], device[MAX_PATH + 8], text[2048];
    MSIUSER_COMPONENT *many;
    MSIUSER_PRODUCT product;
    PCWSTR paths[] = { L"", L"package.msi", L"C:package.msi", L"\\package.msi", device, stream, directory,
                       L"\\\\.\\pipe\\msi_apitest", L"C:/package.msi", L"\\\\server" };
    DWORD r;
    UINT i;

    GetTempPathW(ARRAYSIZE(directory), directory);
    StringCbPrintfW(stream, sizeof(stream), L"%ls::$DATA", Package);
    StringCbPrintfW(device, sizeof(device), L"\\\\?\\%ls", Package);

    SetThreadToken(NULL, user);
    ok(!(r = connect_service()), "connect: %lu\n", r);

    for (i = 0; i < ARRAYSIZE(paths); i++)
    {
        r = register_path(paths[i]);
        ok(r != ERROR_SUCCESS, "Package '%ls' accepted\n", paths[i]);
    }

    init_product(&product, Package);
    product.ProductCode = Zero;
    ok((r = register_product(&product)) == ERROR_INVALID_PARAMETER, "No product code: %lu\n", r);
    init_product(&product, Package);
    product.Flags = 0x10;
    ok((r = register_product(&product)) == ERROR_INVALID_PARAMETER, "Unknown flag: %lu\n", r);
    init_product(&product, Package);
    product.Platform = 2;
    ok((r = register_product(&product)) != ERROR_SUCCESS, "Unknown platform: %lu\n", r);
    init_product(&product, Package);
    product.Comments.Length = 5;
    ok((r = register_product(&product)) != ERROR_SUCCESS, "Length without text: %lu\n", r);
    init_product(&product, Package);
    product.Comments.Buffer = (PWSTR)L"a\0b";
    product.Comments.Length = 3;
    ok((r = register_product(&product)) != ERROR_SUCCESS, "Zero inside a text: %lu\n", r);
    for (i = 0; i < ARRAYSIZE(text); i++)
        text[i] = L'x';
    init_product(&product, Package);
    product.Comments.Buffer = text;
    product.Comments.Length = MSIUSER_MAX_STRING + 1;
    ok((r = register_product(&product)) != ERROR_SUCCESS, "Text too long: %lu\n", r);

    ok((r = set_component(&Zero, &Component, 0, L"C:\\a", 4)) != ERROR_SUCCESS, "No product code: %lu\n", r);
    ok((r = set_component(&Product, &Zero, 0, L"C:\\a", 4)) != ERROR_SUCCESS, "No component: %lu\n", r);
    ok((r = set_component(&Product, &Component, 4, L"C:\\a", 4)) != ERROR_SUCCESS, "Unknown flag: %lu\n", r);
    ok((r = set_component(&Product, &Component, 0, NULL, 4)) != ERROR_SUCCESS, "Length without text: %lu\n", r);
    ok((r = set_component(&Product, &Component, 0, L"C:\0a", 4)) != ERROR_SUCCESS, "Zero inside a path: %lu\n", r);
    many = calloc(MSIUSER_MAX_BATCH + 1, sizeof(*many));
    for (i = 0; i <= MSIUSER_MAX_BATCH; i++)
        many[i].ComponentId = Component;
    RPC_CALL(r, RMsiUserSetComponents(Binding, (GUID *)&Product, 0, many));
    ok(r != ERROR_SUCCESS, "No components: %lu\n", r);
    RPC_CALL(r, RMsiUserSetComponents(Binding, (GUID *)&Product, MSIUSER_MAX_BATCH + 1, many));
    ok(r != ERROR_SUCCESS, "Too many components: %lu\n", r);
    free(many);
    ok((r = set_feature(L"f", L"")) == ERROR_UNKNOWN_PRODUCT, "Feature without a product: %lu\n", r);
    ok((r = remove_product(&Product)) == ERROR_UNKNOWN_PRODUCT, "Removal without a product: %lu\n", r);
    ok((r = remove_product(&Zero)) == ERROR_INVALID_PARAMETER, "Removal without a code: %lu\n", r);
    RevertToSelf();

    ok(!key_exists(user_path(L"Products\\" ENTRY_SQUASHED), VIEW64), "A product is registered\n");
    ok(!key_exists(user_path(L"Components\\" COMP_SQUASHED), VIEW64), "A component is registered\n");
    ok(!key_exists(UNINSTALL ENTRY_GUID, KEY_READ | KEY_WOW64_32KEY), "An uninstall entry is there\n");
}

static void test_registration(HANDLE user)
{
    static const WCHAR permanent[] = L"00000000000000000000000000000000";
    WCHAR first[MAX_PATH], second[MAX_PATH], value[MAX_PATH], name[257];
    HANDLE file;
    HKEY key;
    DWORD r;

    SetThreadToken(NULL, user);
    ok(!(r = set_component(&Product, &Component, MSIUSER_COMPONENT_PERMANENT, L"C:\\a", 4)), "Component: %lu\n", r);
    ok(!(r = register_path(Package)), "Register: %lu\n", r);
    ok(!(r = set_feature(L"f", L"abc")), "Feature: %lu\n", r);
    ok(get_value(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties"), L"LocalPackage", KEY_WOW64_64KEY, first),
       "No package\n");
    file = CreateFileW(first, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok(file != INVALID_HANDLE_VALUE, "'%ls': %lu\n", first, GetLastError());
    CloseHandle(file);
    file = CreateFileW(first, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(file == INVALID_HANDLE_VALUE, "'%ls' can be changed\n", first);
    r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, user_path(L"Products\\" ENTRY_SQUASHED), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &key);
    ok(r == ERROR_ACCESS_DENIED, "Product key: %lu\n", r);
    r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL ENTRY_GUID, 0, KEY_SET_VALUE | KEY_WOW64_32KEY, &key);
    ok(r == ERROR_ACCESS_DENIED, "Uninstall key: %lu\n", r);
    ok(get_value(user_path(L"Components\\" COMP_SQUASHED), ENTRY_SQUASHED, KEY_WOW64_64KEY, value) && !wcscmp(value, L"C:\\a"),
       "Component '%ls'\n", value);
    ok(get_value(user_path(L"Components\\" COMP_SQUASHED), permanent, KEY_WOW64_64KEY, value), "No permanent mark\n");
    ok(!get_value(UNINSTALL ENTRY_GUID, L"LocalPackage", KEY_WOW64_32KEY, value), "LocalPackage in the uninstall entry\n");

    for (r = 0; r < 256; r++)
        name[r] = L'x';
    name[256] = 0;
    ok((r = set_feature(name, L"")) == ERROR_INVALID_PARAMETER, "Feature with 256 characters: %lu\n", r);
    name[255] = 0;
    ok(!(r = set_feature(name, L"")), "Feature with 255 characters: %lu\n", r);

    ok(!(r = register_path(Package)), "Register again: %lu\n", r);
    get_value(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties"), L"LocalPackage", KEY_WOW64_64KEY, second);
    ok(GetFileAttributesW(second) != INVALID_FILE_ATTRIBUTES, "'%ls' is missing\n", second);
    ok(GetFileAttributesW(first) == INVALID_FILE_ATTRIBUTES, "'%ls' is still there\n", first);
    ok(register_path(L"C:\\msi_apitest is not there.msi") != ERROR_SUCCESS, "Missing package accepted\n");
    ok(GetFileAttributesW(second) != INVALID_FILE_ATTRIBUTES, "'%ls' is gone\n", second);

    file = CreateFileW(second, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    RevertToSelf();
    CloseHandle(file);
    for (r = 0; r < 50 && GetFileAttributesW(second) != INVALID_FILE_ATTRIBUTES; r++)
        Sleep(100);
    ok(GetFileAttributesW(second) == INVALID_FILE_ATTRIBUTES, "'%ls' is still there\n", second);
    ok(!key_exists(user_path(L"Products\\" ENTRY_SQUASHED), VIEW64), "The product is still there\n");
    ok(!key_exists(UNINSTALL ENTRY_GUID, KEY_READ | KEY_WOW64_32KEY), "The uninstall entry is still there\n");
    ok(get_value(user_path(L"Components\\" COMP_SQUASHED), permanent, KEY_WOW64_64KEY, value), "The permanent component is gone\n");
    ok(!get_value(user_path(L"Components\\" COMP_SQUASHED), ENTRY_SQUASHED, KEY_WOW64_64KEY, value), "The component is still there\n");
    delete_key(user_path(L"Components\\" COMP_SQUASHED), KEY_WOW64_64KEY);
}

/* Without rights for anybody */
static BOOL create_closed_key(PCWSTR path)
{
    SECURITY_ATTRIBUTES attributes = { sizeof(attributes) };
    HKEY key;
    LONG r;

    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P", SDDL_REVISION_1, &attributes.lpSecurityDescriptor, NULL))
        return FALSE;
    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, NULL, 0, READ_CONTROL | KEY_WOW64_64KEY, &attributes, &key, NULL);
    LocalFree(attributes.lpSecurityDescriptor);
    if (!r)
        RegCloseKey(key);
    return !r;
}

static void delete_closed_key(PCWSTR path)
{
    PSECURITY_DESCRIPTOR descriptor;
    HKEY key;

    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;KA;;;BA)", SDDL_REVISION_1, &descriptor, NULL))
        return;
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, WRITE_DAC | KEY_WOW64_64KEY, &key))
    {
        RegSetKeySecurity(key, DACL_SECURITY_INFORMATION, descriptor);
        RegCloseKey(key);
    }
    LocalFree(descriptor);
    delete_key(path, KEY_WOW64_64KEY);
}

static DWORD register_code(UINT number, PCWSTR version)
{
    MSIUSER_PRODUCT product;

    init_product(&product, Package);
    set_text(&product.DisplayVersion, version);
    if (number)
    {
        product.UpgradeCode = Product;
        product.UpgradeCode.Data1 = 0x7E000000 + number;
    }
    return register_product(&product);
}

static BOOL has_code(UINT number)
{
    WCHAR path[512], value[MAX_PATH];

    StringCbPrintfW(path, sizeof(path), UPGRADE_CODES L"%01u00000E7" CODE_TAIL, number);
    return get_value(path, ENTRY_SQUASHED, KEY_WOW64_64KEY, value);
}

static void test_upgrade_codes(HANDLE user)
{
    static const WCHAR other[] = USERDATA L"S-1-5-21-1-2-3-1000\\Products\\" ENTRY_SQUASHED;
    static const PCWSTR names[] = { L"ProductID", L"RegCompany", L"RegOwner", L"LocalPackage" };
    WCHAR path[512], value[MAX_PATH];
    DWORD r;
    UINT i;

    SetThreadToken(NULL, user);
    ok(!(r = register_code(1, L"1.0")), "First code: %lu\n", r);
    ok(has_code(1), "The first code is missing\n");
    ok(!(r = register_code(2, L"1.0")), "Second code: %lu\n", r);
    ok(!has_code(1), "The first code is still there\n");
    ok(has_code(2), "The second code is missing\n");
    RevertToSelf();

    ok(create_closed_key(UPGRADE_CODES L"300000E7" CODE_TAIL), "No closed key\n");
    SetThreadToken(NULL, user);
    ok((r = register_code(3, L"3.0")) == ERROR_ACCESS_DENIED, "Third code: %lu\n", r);
    ok(has_code(2), "The second code is gone\n");
    ok(get_value(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties"), L"DisplayVersion", KEY_WOW64_64KEY, value) &&
       !wcscmp(value, L"1.0"), "Version of the product: '%ls'\n", value);
    ok(get_value(UNINSTALL ENTRY_GUID, L"DisplayVersion", KEY_WOW64_32KEY, value) && !wcscmp(value, L"1.0"),
       "Version of the uninstall entry: '%ls'\n", value);
    ok(!(r = register_code(0, L"1.0")), "No code: %lu\n", r);
    ok(!has_code(2), "The second code is still there\n");
    ok(!(r = register_code(2, L"1.0")), "Second code: %lu\n", r);
    RevertToSelf();

    /* another user has the same product with the same code */
    StringCbPrintfW(path, sizeof(path), L"%ls\\InstallProperties", other);
    set_value(path, L"DisplayVersion", KEY_WOW64_64KEY, L"2.0");
    set_value(path, L"UninstallString", KEY_WOW64_64KEY, L"MsiExec.exe /X" ENTRY_GUID);
    set_number(path, L"WindowsInstaller", KEY_WOW64_64KEY, 1);
    set_value(path, L"UpgradeCode", KEY_WOW64_64KEY, L"200000E7" CODE_TAIL);
    for (i = 0; i < ARRAYSIZE(names); i++)
        set_value(path, names[i], KEY_WOW64_64KEY, L"");
    SetThreadToken(NULL, user);
    ok(!(r = register_code(1, L"1.0")), "First code: %lu\n", r);
    ok(has_code(1) && has_code(2), "A code is missing: %d %d\n", has_code(1), has_code(2));
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    ok(!has_code(1) && has_code(2), "Codes after the removal: %d %d\n", has_code(1), has_code(2));
    ok((r = register_code(3, L"3.0")) == ERROR_ACCESS_DENIED, "Third code: %lu\n", r);
    ok(get_value(UNINSTALL ENTRY_GUID, L"DisplayVersion", KEY_WOW64_32KEY, value) && !wcscmp(value, L"2.0"),
       "Uninstall entry of the other user: '%ls'\n", value);
    RevertToSelf();
    ok(!key_exists(user_path(L"Products\\" ENTRY_SQUASHED), VIEW64), "The product is registered\n");

    /* the other user has installed it without the service */
    delete_key(other, KEY_WOW64_64KEY);
    set_value(path, L"DisplayVersion", KEY_WOW64_64KEY, L"4.0");
    set_value(path, L"UninstallString", KEY_WOW64_64KEY, L"MsiExec.exe /X" ENTRY_GUID);
    set_number(path, L"WindowsInstaller", KEY_WOW64_64KEY, 1);
    SetThreadToken(NULL, user);
    ok((r = register_code(3, L"3.0")) == ERROR_ACCESS_DENIED, "Third code: %lu\n", r);
    ok(get_value(UNINSTALL ENTRY_GUID, L"DisplayVersion", KEY_WOW64_32KEY, value) && !wcscmp(value, L"4.0"),
       "Uninstall entry of the other user: '%ls'\n", value);
    RevertToSelf();
    delete_key(other, KEY_WOW64_64KEY);
    delete_key(USERDATA L"S-1-5-21-1-2-3-1000", KEY_WOW64_64KEY);
    delete_key(UNINSTALL ENTRY_GUID, KEY_WOW64_32KEY);

    SetThreadToken(NULL, user);
    ok((r = register_code(3, L"3.0")) == ERROR_ACCESS_DENIED, "Third code: %lu\n", r);
    RevertToSelf();
    ok(!key_exists(UNINSTALL ENTRY_GUID, KEY_READ | KEY_WOW64_32KEY), "An uninstall entry is there\n");
    delete_closed_key(UPGRADE_CODES L"300000E7" CODE_TAIL);
    delete_key(UPGRADE_CODES L"200000E7" CODE_TAIL, KEY_WOW64_64KEY);
}

static void test_no_remove(HANDLE user)
{
    MSIUSER_PRODUCT product;
    WCHAR value[MAX_PATH];
    DWORD r;

    init_product(&product, Package);
    product.Flags = MSIUSER_NO_REMOVE;
    SetThreadToken(NULL, user);
    ok(!(r = register_product(&product)), "Register: %lu\n", r);
    ok(!get_value(UNINSTALL ENTRY_GUID, L"UninstallString", KEY_WOW64_32KEY, value), "Removal command: '%ls'\n", value);
    ok(!(r = register_product(&product)), "Register again: %lu\n", r);
    RevertToSelf();

    set_value(UNINSTALL ENTRY_GUID, L"UninstallString", KEY_WOW64_32KEY, L"MsiExec.exe /X" ENTRY_GUID);
    SetThreadToken(NULL, user);
    ok((r = register_product(&product)) == ERROR_ALREADY_EXISTS, "NoRemove with a removal command: %lu\n", r);
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    RevertToSelf();
    delete_key(UNINSTALL ENTRY_GUID, KEY_WOW64_32KEY);
}

/* The first package on a new system */
static void test_no_folder(HANDLE user)
{
    WCHAR folder[MAX_PATH], moved[MAX_PATH];
    HANDLE file;
    DWORD r;

    GetSystemWindowsDirectoryW(folder, ARRAYSIZE(folder));
    StringCbCatW(folder, sizeof(folder), L"\\Installer");
    StringCbPrintfW(moved, sizeof(moved), L"%ls.msi_apitest", folder);
    if (!MoveFileW(folder, moved) && GetLastError() != ERROR_FILE_NOT_FOUND)
    {
        skip("The folder is in use: %lu\n", GetLastError());
        return;
    }
    SetThreadToken(NULL, user);
    ok(!(r = register_path(Package)), "Register: %lu\n", r);
    ok(GetFileAttributesW(folder) != INVALID_FILE_ATTRIBUTES, "The folder is missing\n");
    StringCbCatW(folder, sizeof(folder), L"\\a");
    file = CreateFileW(folder, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED, "The user can write to the folder\n");
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    RevertToSelf();
    DeleteFileW(folder);
    folder[lstrlenW(folder) - 2] = 0;
    ok(RemoveDirectoryW(folder), "The folder is not empty: %lu\n", GetLastError());
    if (GetFileAttributesW(moved) != INVALID_FILE_ATTRIBUTES)
        ok(MoveFileW(moved, folder), "The old folder is not back: %lu\n", GetLastError());
}

static void test_others(HANDLE user)
{
    WCHAR value[MAX_PATH];
    DWORD r;

    /* an entry that the service did not make */
    set_value(UNINSTALL ENTRY_GUID, L"DisplayName", KEY_WOW64_32KEY, L"somebody");
    SetThreadToken(NULL, user);
    ok((r = register_path(Package)) != ERROR_SUCCESS, "Entry of somebody else: %lu\n", r);
    r = remove_product(&Product);
    RevertToSelf();
    ok(get_value(UNINSTALL ENTRY_GUID, L"DisplayName", KEY_WOW64_32KEY, value) && !wcscmp(value, L"somebody"),
       "Entry of somebody else changed: '%ls'\n", value);
    ok(!key_exists(user_path(L"Products\\" ENTRY_SQUASHED), VIEW64), "The product is registered\n");

    /* a product of the machine */
    set_value(USERDATA L"S-1-5-18\\Products\\" ENTRY_SQUASHED L"\\InstallProperties", L"DisplayName", KEY_WOW64_64KEY, L"somebody");
    SetThreadToken(NULL, user);
    ok((r = register_path(Package)) != ERROR_SUCCESS, "Product of the machine: %lu\n", r);
    ok((r = set_component(&Product, &Component, 0, L"C:\\a", 4)) != ERROR_SUCCESS, "Component of the machine: %lu\n", r);
    RevertToSelf();
    ok(get_value(UNINSTALL ENTRY_GUID, L"DisplayName", KEY_WOW64_32KEY, value) && !wcscmp(value, L"somebody"),
       "Entry of the machine changed: '%ls'\n", value);
    delete_key(USERDATA L"S-1-5-18\\Products\\" ENTRY_SQUASHED, KEY_WOW64_64KEY);
    delete_key(UNINSTALL ENTRY_GUID, KEY_WOW64_32KEY);
}

static void test_limits(HANDLE user)
{
    MSIUSER_COMPONENT components[15];
    WCHAR *path = malloc(MSIUSER_MAX_PATH * sizeof(WCHAR));
    MSIUSER_PRODUCT product;
    DWORD r = 0, count;
    UINT i, j;

    SetThreadToken(NULL, user);
    init_product(&product, Package);
    for (count = 0; count < 600; count++)
    {
        product.ProductCode.Data1 = 0x7E000000 + count;
        if ((r = register_product(&product)))
            break;
    }
    ok(r == ERROR_NOT_ENOUGH_QUOTA && count >= 400 && count <= 512, "%lu products, then %lu\n", count, r);
    for (i = 0; i < count; i++)
    {
        product.ProductCode.Data1 = 0x7E000000 + i;
        if ((r = remove_product(&product.ProductCode)))
            break;
    }
    ok(i == count, "Removal of product %u: %lu\n", i, r);

    for (i = 0; i < MSIUSER_MAX_PATH; i++)
        path[i] = L'x';
    path[0] = L'C'; path[1] = L':'; path[2] = L'\\';
    for (i = 0; i < 60; i++)
    {
        for (j = 0; j < ARRAYSIZE(components); j++)
        {
            components[j].ComponentId = Component;
            components[j].ComponentId.Data1 = 0x7E000000 + i * ARRAYSIZE(components) + j;
            components[j].Flags = 0;
            components[j].KeyPath.Buffer = path;
            components[j].KeyPath.Length = MSIUSER_MAX_PATH;
        }
        RPC_CALL(r, RMsiUserSetComponents(Binding, (GUID *)&Product, ARRAYSIZE(components), components));
        if (r)
            break;
    }
    ok(r == ERROR_NOT_ENOUGH_QUOTA && i >= 16, "%u MB of text, then %lu\n", i, r);
    r = remove_product(&Product);
    trace("Removal of the components: %lu\n", r);
    RevertToSelf();
    ok(!key_exists(user_path(L"Components\\000000E7E7B0B5C4C916D2A3F1C72113"), VIEW64), "A component is still there\n");
    free(path);
}

static BOOL create_file(PCWSTR path, LONGLONG length)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    LARGE_INTEGER size;
    DWORD returned;
    BOOL res;

    size.QuadPart = length;
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    DeviceIoControl(file, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &returned, NULL);
    res = SetFilePointerEx(file, size, NULL, FILE_BEGIN) && SetEndOfFile(file);
    CloseHandle(file);
    return res;
}

struct registration
{
    HANDLE token;
    PCWSTR package;
    DWORD result;
};

static DWORD WINAPI register_thread(void *context)
{
    struct registration *registration = context;

    SetThreadToken(NULL, registration->token);
    registration->result = register_path(registration->package);
    RevertToSelf();
    return 0;
}

static void test_large(HANDLE user)
{
    struct registration registration = { user };
    WCHAR large[MAX_PATH];
    BOOL refused = FALSE;
    HANDLE thread;
    DWORD r;

    StringCbPrintfW(large, sizeof(large), L"%ls.large", Package);
    if (!create_file(large, 0x80000000LL))
    {
        skip("No large file: %lu\n", GetLastError());
        return;
    }
    SetThreadToken(NULL, user);
    r = register_path(large);
    ok(r == ERROR_FILE_TOO_LARGE, "2 GB: %lu\n", r);
    RevertToSelf();

    create_file(large, 256 << 20);
    registration.package = large;
    thread = CreateThread(NULL, 0, register_thread, &registration, 0, NULL);
    while (WaitForSingleObject(thread, 5) == WAIT_TIMEOUT)
    {
        SetThreadToken(NULL, user);
        if (set_component(&Product, &Component, 0, L"C:\\a", 4) == ERROR_INSTALL_ALREADY_RUNNING)
            refused = TRUE;
        RevertToSelf();
    }
    CloseHandle(thread);
    ok(registration.result == ERROR_SUCCESS, "256 MB: %lu\n", registration.result);
    ok(refused, "Two calls of one user at the same time\n");
    SetThreadToken(NULL, user);
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    RevertToSelf();
    DeleteFileW(large);
}

static BOOL stop_service(void)
{
    SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE service = OpenServiceW(manager, L"msiserver", SERVICE_STOP | SERVICE_QUERY_STATUS);
    SERVICE_STATUS status = { 0 };
    UINT i;

    ControlService(service, SERVICE_CONTROL_STOP, &status);
    for (i = 0; i < 100 && QueryServiceStatus(service, &status) && status.dwCurrentState != SERVICE_STOPPED; i++)
        Sleep(100);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return status.dwCurrentState == SERVICE_STOPPED;
}

/* Another user has a product from a time without the UpgradeCode value */
static void test_old_product(HANDLE user)
{
    static const WCHAR other[] = USERDATA L"S-1-5-21-1-2-3-1000\\Products\\" ENTRY_SQUASHED;
    WCHAR path[512], value[MAX_PATH] = L"";
    DWORD r;
    UINT i;

    StringCbPrintfW(path, sizeof(path), L"%ls\\InstallProperties", other);
    set_value(path, L"DisplayVersion", KEY_WOW64_64KEY, L"1.0");
    set_value(UPGRADE_CODES L"400000E7" CODE_TAIL, ENTRY_SQUASHED, KEY_WOW64_64KEY, L"");
    disconnect();
    ok(stop_service() && start_service(), "The service does not start again\n");
    connect_service();
    SetThreadToken(NULL, user);
    ok((r = remove_product(&Component)) == ERROR_UNKNOWN_PRODUCT, "The service answers %lu\n", r);
    RevertToSelf();
    ok(get_value(path, L"UpgradeCode", KEY_WOW64_64KEY, value) && !wcscmp(value, L"400000E7" CODE_TAIL),
       "Code of the old product: '%ls'\n", value);

    SetThreadToken(NULL, user);
    ok(!(r = register_code(4, L"1.0")), "Same code: %lu\n", r);
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    ok(has_code(4), "The code of the other user is gone\n");
    for (i = 1; i <= 3; i++)
        ok(!(r = register_code(i, L"1.0")), "Code %u: %lu\n", i, r);
    ok(!has_code(1) && !has_code(2) && has_code(3) && has_code(4), "Codes: %d %d %d %d\n",
       has_code(1), has_code(2), has_code(3), has_code(4));
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    ok(!has_code(3) && has_code(4), "Codes after the removal: %d %d\n", has_code(3), has_code(4));
    RevertToSelf();
    delete_key(other, KEY_WOW64_64KEY);
    delete_key(USERDATA L"S-1-5-21-1-2-3-1000", KEY_WOW64_64KEY);
    delete_key(UNINSTALL ENTRY_GUID, KEY_WOW64_32KEY);
    delete_key(UPGRADE_CODES L"400000E7" CODE_TAIL, KEY_WOW64_64KEY);
}

static void test_interrupted(HANDLE user)
{
    WCHAR orphan[MAX_PATH], other[MAX_PATH], copy[MAX_PATH], value[MAX_PATH], path[512];
    HKEY key;
    DWORD r;

    GetWindowsDirectoryW(orphan, ARRAYSIZE(orphan));
    StringCbCopyW(other, sizeof(other), orphan);
    StringCbCatW(orphan, sizeof(orphan), L"\\Installer\\u0badf00d.msi");
    StringCbCatW(other, sizeof(other), L"\\Installer\\0badf00d.msi");

    SetThreadToken(NULL, user);
    ok(!(r = register_path(Package)), "Register: %lu\n", r);
    RevertToSelf();
    StringCbCopyW(path, sizeof(path), user_path(L"Products\\" ENTRY_SQUASHED));
    get_value(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties"), L"LocalPackage", KEY_WOW64_64KEY, copy);
    disconnect();
    if (!stop_service())
    {
        ok(FALSE, "The service does not stop\n");
        return;
    }
    ok(create_file(orphan, 1) && create_file(other, 1), "No files: %lu\n", GetLastError());
    set_value(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties.new"), L"a", KEY_WOW64_64KEY, L"b");
    ok(!RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_ALL_ACCESS | KEY_WOW64_64KEY, &key), "No product\n");
    ok(!(r = RegRenameKey(key, L"InstallProperties", L"InstallProperties.old")), "Rename: %lu\n", r);
    RegCloseKey(key);

    ok(start_service(), "The service does not start\n");
    connect_service();
    SetThreadToken(NULL, user);
    ok((r = remove_product(&Component)) == ERROR_UNKNOWN_PRODUCT, "The service answers %lu\n", r);
    RevertToSelf();
    ok(GetFileAttributesW(orphan) == INVALID_FILE_ATTRIBUTES, "'%ls' is still there\n", orphan);
    ok(GetFileAttributesW(other) != INVALID_FILE_ATTRIBUTES, "'%ls' is gone\n", other);
    ok(GetFileAttributesW(copy) != INVALID_FILE_ATTRIBUTES, "'%ls' is gone\n", copy);
    ok(get_value(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties"), L"LocalPackage", KEY_WOW64_64KEY, value) &&
       !wcscmp(value, copy), "The properties are not back: '%ls'\n", value);
    ok(!key_exists(user_path(L"Products\\" ENTRY_SQUASHED L"\\InstallProperties.new"), VIEW64), "New properties are still there\n");
    SetThreadToken(NULL, user);
    ok(!(r = remove_product(&Product)), "Remove: %lu\n", r);
    RevertToSelf();
    ok(!key_exists(path, VIEW64), "The product is still there\n");
    DeleteFileW(orphan);
    DeleteFileW(other);
}

static DWORD call_endpoint(BOOL checked)
{
    RPC_SECURITY_QOS qos = { RPC_C_SECURITY_QOS_VERSION, 0, RPC_C_QOS_IDENTITY_DYNAMIC, RPC_C_IMP_LEVEL_IDENTIFY };
    DWORD r = connect_service();

    if (!r && !checked)
        r = RpcBindingSetAuthInfoExW(Binding, NULL, RPC_C_AUTHN_LEVEL_NONE, RPC_C_AUTHN_WINNT, NULL, 0, &qos);
    if (!r)
        r = remove_product(&Product);
    disconnect();
    return r;
}

static void open_endpoint(void)
{
    WCHAR protocol[] = L"ncalrpc", endpoint[] = MSIUSER_ENDPOINT;

    if (!RpcServerUseProtseqEpW(protocol, RPC_C_PROTSEQ_MAX_REQS_DEFAULT, endpoint, NULL) &&
        !RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, TRUE))
        Sleep(60000);
    ExitProcess(0);
}

/* A program of a user has the endpoint before the service */
static void test_endpoint(HANDLE user)
{
    WCHAR command[MAX_PATH + 32], module[MAX_PATH];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    HANDLE primary = NULL;
    DWORD r = 0;
    UINT i;

    disconnect();
    if (!stop_service())
    {
        skip("The service does not stop\n");
        return;
    }
    GetModuleFileNameW(NULL, module, ARRAYSIZE(module));
    StringCbPrintfW(command, sizeof(command), L"\"%ls\" userservice endpoint", module);
    if (!DuplicateTokenEx(user, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenPrimary, &primary) ||
        !CreateProcessAsUserW(primary, NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process))
    {
        skip("No process of the user: %lu\n", GetLastError());
        CloseHandle(primary);
        return;
    }
    for (i = 0; i < 100 && (r = call_endpoint(FALSE)) == RPC_S_SERVER_UNAVAILABLE; i++)
        Sleep(100);
    ok(r == RPC_S_UNKNOWN_IF, "The other program answers %lu\n", r);
    r = call_endpoint(TRUE);
    ok(r != ERROR_SUCCESS && r != RPC_S_UNKNOWN_IF && r != RPC_S_SERVER_UNAVAILABLE, "The other program is accepted: %lu\n", r);
    trace("With the check of the owner: %lu\n", r);
    TerminateProcess(process.hProcess, 0);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(primary);
    ok(start_service(), "The service does not start\n");
}

START_TEST(userservice)
{
    HANDLE self, user, file;
    BYTE admins[SECURITY_MAX_SID_SIZE];
    DWORD r, size = sizeof(admins);
    BOOL member = FALSE;
    PWSTR command = GetCommandLineW();

    if (wcslen(command) > 9 && !wcscmp(command + wcslen(command) - 9, L" endpoint"))
        open_endpoint();

    CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, admins, &size);
    if (!CheckTokenMembership(NULL, admins, &member) || !member)
    {
        skip("Needs an administrator\n");
        return;
    }
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &self) || !(user = create_user_token(self)))
    {
        skip("No token of a user: %lu\n", GetLastError());
        return;
    }
    test_rights(user);
    if (!start_service())
    {
        ok(FALSE, "The service does not start\n");
        return;
    }
    r = connect_service();
    if (!r)
        r = remove_product(&Product);
    disconnect();
    if (r == RPC_S_SERVER_UNAVAILABLE && !is_reactos())
    {
        skip("Another installer service\n");
        return;
    }
    ok(r == ERROR_UNKNOWN_PRODUCT, "The service answers %lu\n", r);

    GetEnvironmentVariableW(L"PUBLIC", Package, MAX_PATH);
    StringCbCatW(Package, sizeof(Package), L"\\msi_apitest.msi");
    file = CreateFileW(Package, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(file != INVALID_HANDLE_VALUE, "'%ls': %lu\n", Package, GetLastError());
    WriteFile(file, "package", 7, &size, NULL);
    CloseHandle(file);

    test_callers(self, user);
    test_values(user);
    test_registration(user);
    test_upgrade_codes(user);
    test_no_remove(user);
    test_no_folder(user);
    test_others(user);
    test_large(user);
    test_limits(user);
    test_interrupted(user);
    test_old_product(user);
    test_endpoint(user);
    disconnect();
    DeleteFileW(Package);
    CloseHandle(user);
    CloseHandle(self);
}
