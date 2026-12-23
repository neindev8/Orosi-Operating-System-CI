/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Software management: hostile uninstall and modify commands are refused
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <detail.h>

#include <aclapi.h>
#include <sddl.h>

#include <string>

#include <apitest.h>

using namespace orosi::software;
using detail::CommandSource;
using detail::PlanResult;
using detail::Privilege;

namespace
{

const wchar_t fixture_root[] = L"Software\\OrosiSoftwareCommandApitest";

std::wstring system_dir()
{
    wchar_t buffer[MAX_PATH];
    GetSystemDirectoryW(buffer, MAX_PATH);
    return buffer;
}

std::wstring public_dir()
{
    wchar_t buffer[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"PUBLIC", buffer, MAX_PATH);
    return (n && n < MAX_PATH) ? std::wstring(buffer) : std::wstring(L"C:\\Users\\Public");
}

std::wstring program_files_dir()
{
    wchar_t buffer[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"ProgramFiles", buffer, MAX_PATH);
    return (n && n < MAX_PATH) ? std::wstring(buffer) : std::wstring(L"C:\\Program Files");
}

const char* name_of(const std::error_code& e)
{
    if (!e)
        return "none";
    if (e.category() != software_category())
        return "foreign";
    switch (static_cast<errc>(e.value()))
    {
    case errc::untrusted_command: return "untrusted_command";
    case errc::invalid_registration: return "invalid_registration";
    case errc::unsupported_action: return "unsupported_action";
    case errc::source_unavailable: return "source_unavailable";
    default: return "other";
    }
}

void expect_refused(const CommandSource& source, const std::wstring& command, errc expected, Privilege privilege,
                    Action action = Action::uninstall)
{
    PlanResult r = detail::plan_command(source, command, action, privilege);
    ok(!r.plan && r.error == expected, "%ls: plan=%d error=%s, expected %s\n", command.c_str(), r.plan.has_value(),
       name_of(r.error), name_of(make_error_code(expected)));
}

void expect_planned(const CommandSource& source, const std::wstring& command, Privilege privilege, bool expect_elevate,
                    const std::wstring& expect_args)
{
    PlanResult r = detail::plan_command(source, command, Action::uninstall, privilege);
    ok(r.plan.has_value(), "%ls: refused with %s\n", command.c_str(), name_of(r.error));
    if (!r.plan)
        return;
    ok(r.plan->elevate == expect_elevate, "%ls: elevate=%d\n", command.c_str(), r.plan->elevate);
    ok(r.plan->arguments == expect_args, "%ls: arguments '%ls'\n", command.c_str(), r.plan->arguments.c_str());
    ok(r.plan->executable.size() > 3 && r.plan->executable[1] == L':', "%ls: executable '%ls' not absolute\n",
       command.c_str(), r.plan->executable.c_str());
}

bool protect_file(const std::wstring& path)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200a9;;;BU)",
                                                              SDDL_REVISION_1, &sd, nullptr))
        return false;
    BOOL set = SetFileSecurityW(path.c_str(), OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    return set;
}

bool folder_takes_new_files(std::wstring path)
{
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr,
                              &sd) != ERROR_SUCCESS)
        return true;
    bool open = !dacl;
    for (DWORD i = 0; dacl && i < dacl->AceCount; i++)
    {
        ACCESS_ALLOWED_ACE* ace = nullptr;
        if (!GetAce(dacl, i, reinterpret_cast<void**>(&ace)) || ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
            (ace->Header.AceFlags & INHERIT_ONLY_ACE))
            continue;
        PSID sid = reinterpret_cast<PSID>(&ace->SidStart);
        if ((ace->Mask & (FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_DELETE_CHILD | GENERIC_WRITE | GENERIC_ALL)) &&
            (IsWellKnownSid(sid, WinWorldSid) || IsWellKnownSid(sid, WinAuthenticatedUserSid) ||
             IsWellKnownSid(sid, WinBuiltinUsersSid)))
            open = true;
    }
    LocalFree(sd);
    return open;
}

} // namespace

START_TEST(command)
{
    const std::wstring sys = system_dir();
    const std::wstring pub = public_dir();
    const std::wstring planted = pub + L"\\orosi_sw_planted.exe";
    const std::wstring planted_rapps_dir = pub + L"\\orosi_sw_rapps";
    const std::wstring planted_rapps = planted_rapps_dir + L"\\rapps.exe";
    ok(CopyFileW((sys + L"\\notepad.exe").c_str(), planted.c_str(), FALSE), "plant copy: %lu\n", GetLastError());
    CreateDirectoryW(planted_rapps_dir.c_str(), nullptr);
    CopyFileW((sys + L"\\notepad.exe").c_str(), planted_rapps.c_str(), FALSE);

    CommandSource machine{Scope::machine, HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion",
                          KEY_WOW64_64KEY, L"Uninstall"};
    CommandSource user{Scope::current_user, HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion", 0,
                       L"Uninstall"};

    HKEY k = nullptr;
    RegCreateKeyExW(HKEY_CURRENT_USER, (std::wstring(fixture_root) + L"\\Entry").c_str(), 0, nullptr, 0,
                    KEY_ALL_ACCESS, nullptr, &k, nullptr);
    if (k)
        RegCloseKey(k);
    CommandSource writable_key{Scope::machine, HKEY_CURRENT_USER, fixture_root, 0, L"Entry"};

    const std::wstring notepad = L"\"" + sys + L"\\notepad.exe\"";
    expect_planned(machine, notepad + L" /p x.txt", Privilege::standard, true, L"/p x.txt");
    expect_planned(machine, notepad, Privilege::elevated_split, false, L"");
    expect_planned(machine, L"%SystemRoot%\\system32\\notepad.exe /a", Privilege::standard, true, L"/a");
    expect_planned(user, L"\"" + planted + L"\" /S", Privilege::standard, false, L"/S");
    expect_planned(machine, notepad + L" & calc.exe", Privilege::standard, true, L"& calc.exe");

    expect_refused(machine, L"\"" + sys + L"\\cmd.exe\" /c del C:\\x", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"cmd /c calc", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"notepad.exe", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\WindowsPowerShell\\v1.0\\powershell.exe\" -c x", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\mshta.exe\" http://example.invalid/x.hta", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\\\\server\\share\\uninst.exe /S", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\\\\?\\C:\\Windows\\notepad.exe", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"C:/Windows/notepad.exe", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\..\\setup.bat\"", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + planted + L"\" /S", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + planted + L"\" /S", errc::untrusted_command, Privilege::elevated_split);
    expect_refused(user, L"\"" + planted + L"\" /S", errc::untrusted_command, Privilege::elevated_split);
    expect_refused(user, L"\"" + planted + L"\" /S", errc::untrusted_command, Privilege::elevated_only);
    wchar_t local[MAX_PATH];
    DWORD local_length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (local_length && local_length < MAX_PATH)
    {
        const std::wstring own = std::wstring(local) + L"\\orosi_sw_own.exe";
        ok(CopyFileW((sys + L"\\notepad.exe").c_str(), own.c_str(), FALSE), "own copy: %lu\n", GetLastError());
        expect_planned(user, L"\"" + own + L"\" /S", Privilege::elevated_only, false, L"/S");
        expect_refused(user, L"\"" + own + L"\" /S", errc::untrusted_command, Privilege::elevated_split);
        DeleteFileW(own.c_str());
    }
    else
        skip("no LOCALAPPDATA\n");
    const std::wstring drive_root = sys.substr(0, 3);
    const std::wstring in_root = drive_root + L"orosi_sw_root.exe";
    if (CopyFileW((sys + L"\\notepad.exe").c_str(), in_root.c_str(), FALSE) && protect_file(in_root))
    {
        bool open = folder_takes_new_files(drive_root);
        trace("the root of the system drive %s\n", open ? "is open to users" : "is protected");
        if (open)
            expect_refused(machine, L"\"" + in_root + L"\" /S", errc::untrusted_command, Privilege::standard);
        else
            expect_planned(machine, L"\"" + in_root + L"\" /S", Privilege::standard, true, L"/S");
    }
    else
        skip("no protected file in the root: %lu\n", GetLastError());
    DeleteFileW(in_root.c_str());

    expect_refused(writable_key, notepad, errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\notepad.exe", errc::invalid_registration, Privilege::standard);
    expect_refused(machine, notepad + L"x", errc::invalid_registration, Privilege::standard);
    expect_refused(machine, L"", errc::invalid_registration, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\orosi_sw_missing.exe\"", errc::invalid_registration, Privilege::standard);
    expect_refused(machine, notepad, errc::unsupported_action, Privilege::standard, Action::repair);

    expect_refused(machine, L"MsiExec.exe /X{00000000-0000-0000-0000-000000000001}", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\msiexec.exe\" /i C:\\Users\\Public\\x.msi", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"" + sys + L"\\msiexec.exe\" /x{00000000-0000-0000-0000-000000000001}",
                   errc::untrusted_command, Privilege::standard);

    const std::wstring rapps = L"\"" + sys + L"\\rapps.exe\"";
    if (GetFileAttributesW((sys + L"\\rapps.exe").c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        expect_planned(machine, rapps + L" /UNINSTALL /K \"M64\\Uninstall\"", Privilege::standard, true, L"/UNINSTALL /K \"M64\\Uninstall\"");
        expect_planned(machine, rapps + L" /UNINSTALL /S /K \"M32\\Uninstall\"", Privilege::elevated_split, false,
                       L"/UNINSTALL /S /K \"M32\\Uninstall\"");
        expect_refused(machine, rapps + L" /UNINSTALL /K \"M64\\Other\"", errc::untrusted_command, Privilege::standard);
        expect_refused(machine, rapps + L" /UNINSTALL /K \"U64\\Uninstall\"", errc::untrusted_command, Privilege::standard);
        expect_refused(machine, rapps + L" /INSTALL evil", errc::untrusted_command, Privilege::standard);
    }
    else
        skip("rapps.exe is not in the system directory\n");
    expect_refused(machine, L"\"" + planted_rapps + L"\" /UNINSTALL /K \"M64\\Uninstall\"", errc::untrusted_command, Privilege::standard);
    expect_refused(user, L"\"" + planted_rapps + L"\" /UNINSTALL /K \"U64\\Uninstall\"", errc::untrusted_command, Privilege::standard);

    HANDLE writer = CreateFileW(planted.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    ok(writer != INVALID_HANDLE_VALUE, "open planted copy for writing: %lu\n", GetLastError());
    expect_refused(user, L"\"" + planted + L"\"", errc::untrusted_command, Privilege::standard);
    if (writer != INVALID_HANDLE_VALUE)
        CloseHandle(writer);
    {
        PlanResult held = detail::plan_command(user, L"\"" + planted + L"\"", Action::uninstall, Privilege::standard);
        ok(held.plan.has_value(), "planted copy without a writer: %s\n", name_of(held.error));
        HANDLE late = CreateFileW(planted.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        ok(late == INVALID_HANDLE_VALUE, "a planned executable can be opened for writing\n");
        if (late != INVALID_HANDLE_VALUE)
            CloseHandle(late);
    }

    const std::wstring dll_dir = program_files_dir() + L"\\Orosi Software Apitest";
    const std::wstring dll = dll_dir + L"\\maintain.dll";
    const std::wstring planted_dll = pub + L"\\orosi_sw_planted.dll";
    const std::wstring rundll = L"\"" + sys + L"\\rundll32.exe\" ";
    ok(CreateDirectoryW(dll_dir.c_str(), nullptr), "create the protected folder: %lu\n", GetLastError());
    ok(CopyFileW((sys + L"\\version.dll").c_str(), dll.c_str(), FALSE), "protected DLL: %lu\n", GetLastError());
    ok(CopyFileW((sys + L"\\version.dll").c_str(), planted_dll.c_str(), FALSE), "planted DLL: %lu\n", GetLastError());
    const std::wstring dll_args = L"\"" + dll + L"\",RemoveFixture one two";
    expect_planned(machine, rundll + dll_args, Privilege::standard, true, dll_args);
    expect_planned(machine, L"RunDll32 " + dll_args, Privilege::standard, true, dll_args);
    expect_planned(user, L"rundll32.exe \"" + planted_dll + L"\",Remove", Privilege::standard, false,
                   L"\"" + planted_dll + L"\",Remove");
    expect_refused(machine, rundll + L"\"" + planted_dll + L"\",Remove", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, rundll + L"maintain.dll,Remove", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, rundll + L"\"" + dll + L"\"", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, rundll + dll + L",Remove", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, rundll + L"shell32.dll,ShellExec_RunDLL " + planted, errc::untrusted_command, Privilege::standard);
    expect_refused(machine, rundll + L"\"" + sys + L"\\shell32.dll\",ShellExec_RunDLL " + planted, errc::untrusted_command,
                   Privilege::standard);
    expect_refused(machine, rundll + L"dfshim.dll,ShArpMaintain x", errc::untrusted_command, Privilege::standard);
    DeleteFileW(dll.c_str());
    DeleteFileW(planted_dll.c_str());
    RemoveDirectoryW(dll_dir.c_str());

    expect_refused(machine, L"\"" + sys + L"\\notepad.exe:x.exe\"", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"C:notepad.exe", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"https://example.invalid/x.exe", errc::untrusted_command, Privilege::standard);
    expect_refused(user, L"Fixture\\remove.exe /S", errc::untrusted_command, Privilege::standard);
    expect_refused(machine, L"\"C:\\Aster\\" + std::wstring(1, wchar_t(0xD800)) + L".exe\"", errc::invalid_registration,
                   Privilege::standard);
    expect_refused(machine, notepad + std::wstring(L"\0 /S", 4), errc::invalid_registration, Privilege::standard);

    PlanResult user_msi = detail::plan_msi(GUID{0x12345678, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}},
                                           MsiContext::user_unmanaged, Action::uninstall, Privilege::elevated_split);
    ok(!user_msi.plan && user_msi.error == errc::untrusted_command, "per-user msi from an elevated caller: %s\n",
       name_of(user_msi.error));
    user_msi = detail::plan_msi(GUID{0x12345678, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}}, MsiContext::user_unmanaged,
                                Action::uninstall, Privilege::standard);
    ok(user_msi.plan && !user_msi.plan->elevate, "per-user msi: %s\n", name_of(user_msi.error));

    PlanResult msi = detail::plan_msi(GUID{0x12345678, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}}, MsiContext::machine,
                                      Action::repair, Privilege::standard);
    ok(msi.plan && msi.plan->msi && msi.plan->elevate && msi.plan->arguments.rfind(L"/fomus {", 0) == 0,
       "msi repair plan: %ls\n", msi.plan ? msi.plan->arguments.c_str() : L"(none)");
    msi = detail::plan_msi(GUID{0x12345678, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}}, MsiContext::machine, Action::uninstall,
                           Privilege::standard);
    ok(msi.plan && msi.plan->arguments == L"/x {12345678-1234-5678-0102-030405060708} /qb", "msi uninstall plan: %ls\n",
       msi.plan ? msi.plan->arguments.c_str() : L"(none)");

    DeleteFileW(planted.c_str());
    DeleteFileW(planted_rapps.c_str());
    RemoveDirectoryW(planted_rapps_dir.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, fixture_root);
}
