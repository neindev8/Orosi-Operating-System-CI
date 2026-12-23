/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Software management inventory: filters, fields, identity and resolution
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <detail.h>

#include <algorithm>
#include <string>

#include <apitest.h>

using namespace orosi::software;

namespace
{

const wchar_t fixture_root[] = L"Software\\OrosiSoftwareApitest";
const wchar_t user_path[] = L"Software\\OrosiSoftwareApitest\\User";
const wchar_t machine_path[] = L"Software\\OrosiSoftwareApitest\\Machine";

void set_sz(HKEY key, const wchar_t* name, const std::wstring& value, DWORD type = REG_SZ)
{
    RegSetValueExW(key, name, 0, type, reinterpret_cast<const BYTE*>(value.c_str()),
                   static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

void set_dword(HKEY key, const wchar_t* name, DWORD value)
{
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

HKEY make_entry(const wchar_t* root, const wchar_t* key_name)
{
    HKEY key = nullptr;
    std::wstring path = std::wstring(root) + L"\\" + key_name;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr);
    ok(rc == ERROR_SUCCESS, "create %ls: %ld\n", path.c_str(), rc);
    return key;
}

void build_fixture()
{
    RegDeleteTreeW(HKEY_CURRENT_USER, fixture_root);

    HKEY k = make_entry(machine_path, L"Full");
    set_sz(k, L"DisplayName", L"Full Program");
    set_sz(k, L"Publisher", L"Contoso");
    set_sz(k, L"DisplayVersion", L"2.4.1");
    set_sz(k, L"InstallDate", L"20240229");
    set_dword(k, L"EstimatedSize", 2048);
    set_sz(k, L"UninstallString", L"\"C:\\Program Files\\Full\\uninst.exe\"");
    set_sz(k, L"ModifyPath", L"\"C:\\Program Files\\Full\\setup.exe\" /modify");
    set_sz(k, L"URLInfoAbout", L"https://example.invalid/about");
    RegCloseKey(k);

    k = make_entry(machine_path, L"DupA");
    set_sz(k, L"DisplayName", L"Same Name");
    set_sz(k, L"UninstallString", L"C:\\a.exe");
    RegCloseKey(k);
    k = make_entry(machine_path, L"DupB");
    set_sz(k, L"DisplayName", L"Same Name");
    set_sz(k, L"UninstallString", L"C:\\b.exe");
    RegCloseKey(k);

    k = make_entry(machine_path, L"NoName");
    set_sz(k, L"UninstallString", L"C:\\x.exe");
    RegCloseKey(k);
    k = make_entry(machine_path, L"System");
    set_sz(k, L"DisplayName", L"System Component");
    set_dword(k, L"SystemComponent", 1);
    RegCloseKey(k);
    k = make_entry(machine_path, L"KB123456");
    set_sz(k, L"DisplayName", L"Update for Full Program");
    set_sz(k, L"ParentKeyName", L"Full");
    RegCloseKey(k);
    k = make_entry(machine_path, L"SecUpd");
    set_sz(k, L"DisplayName", L"Security Update");
    set_sz(k, L"ReleaseType", L"Security Update");
    RegCloseKey(k);
    k = make_entry(machine_path, L"BinaryName");
    RegSetValueExW(k, L"DisplayName", 0, REG_BINARY, reinterpret_cast<const BYTE*>(L"Bin"), 8);
    RegCloseKey(k);
    k = make_entry(machine_path, L"LongName");
    set_sz(k, L"DisplayName", std::wstring(9000, L'L'));
    RegCloseKey(k);

    k = make_entry(machine_path, L"Flags");
    set_sz(k, L"DisplayName", L"Locked Program");
    set_sz(k, L"UninstallString", L"C:\\u.exe");
    set_sz(k, L"ModifyPath", L"C:\\m.exe");
    set_dword(k, L"NoRemove", 1);
    set_dword(k, L"NoModify", 1);
    set_sz(k, L"InstallDate", L"20231340");
    set_sz(k, L"EstimatedSize", L"100");
    RegCloseKey(k);

    k = make_entry(machine_path, L"NoCommands");
    set_sz(k, L"DisplayName", L"No Commands");
    RegCloseKey(k);

    k = make_entry(user_path, L"PerUser");
    set_sz(k, L"DisplayName", L"Per User Program");
    set_sz(k, L"UninstallString", L"%LOCALAPPDATA%\\PerUser\\uninst.exe", REG_EXPAND_SZ);
    set_sz(k, L"InstallLocation", L"%LOCALAPPDATA%\\PerUser", REG_EXPAND_SZ);
    RegCloseKey(k);
}

const InstalledProgram* find_by_key(const Inventory& inv, const wchar_t* key_name)
{
    for (const InstalledProgram& p : inv.programs)
    {
        const ArpProgramId* arp = std::get_if<ArpProgramId>(&p.id.source_identity);
        if (arp && arp->key_name == key_name)
            return &p;
    }
    return nullptr;
}

void test_fixture()
{
    detail::Environment env;
    env.use_msi = false;
    env.roots.push_back({HKEY_CURRENT_USER, user_path, Scope::current_user, RegistryView::view64, 0});
    env.roots.push_back({HKEY_CURRENT_USER, machine_path, Scope::machine, RegistryView::view64, 0});
    build_fixture();
    detail::set_environment_for_testing(&env);

    Inventory inv = enumerate({}, {});
    ok(inv.problems.empty(), "fixture problems: %u\n", static_cast<unsigned>(inv.problems.size()));
    ok(inv.programs.size() == 6, "fixture programs: %u, expected 6\n", static_cast<unsigned>(inv.programs.size()));

    for (const wchar_t* hidden : {L"NoName", L"System", L"KB123456", L"SecUpd", L"BinaryName", L"LongName"})
        ok(find_by_key(inv, hidden) == nullptr, "%ls must be hidden\n", hidden);

    const InstalledProgram* full = find_by_key(inv, L"Full");
    ok(full != nullptr, "Full missing\n");
    if (full)
    {
        ok(full->publisher == L"Contoso", "publisher %ls\n", full->publisher.c_str());
        ok(full->display_version == L"2.4.1", "version %ls\n", full->display_version.c_str());
        ok(full->installed_on == std::chrono::sys_days{std::chrono::year{2024} / 2 / 29}, "leap day date not parsed\n");
        ok(full->estimated_bytes == 2048u * 1024u, "size %llu\n",
           static_cast<unsigned long long>(full->estimated_bytes.value_or(0)));
        ok(full->can_uninstall && full->can_modify && !full->can_repair, "Full capabilities %d %d %d\n",
           full->can_uninstall, full->can_modify, full->can_repair);
        ok(full->command_requires_elevation, "machine entry must expect elevation\n");
        ok(!full->is_msi, "Full is not MSI\n");
        ok(full->about_url == L"https://example.invalid/about", "about %ls\n", full->about_url.c_str());
    }

    const InstalledProgram* a = find_by_key(inv, L"DupA");
    const InstalledProgram* b = find_by_key(inv, L"DupB");
    ok(a && b, "two entries with the same name must both be listed\n");
    if (a && b)
        ok(a->id.observation_token != b->id.observation_token, "distinct entries share a token\n");

    const InstalledProgram* flags = find_by_key(inv, L"Flags");
    ok(flags != nullptr, "Flags missing\n");
    if (flags)
    {
        ok(!flags->can_uninstall && !flags->can_modify && !flags->can_repair, "NoRemove/NoModify not honoured\n");
        ok(!flags->installed_on.has_value(), "invalid date accepted\n");
        ok(!flags->estimated_bytes.has_value(), "REG_SZ size accepted\n");
    }

    const InstalledProgram* none = find_by_key(inv, L"NoCommands");
    ok(none && !none->can_uninstall && !none->can_modify, "entry without commands offers an action\n");

    const InstalledProgram* user = find_by_key(inv, L"PerUser");
    ok(user != nullptr, "PerUser missing\n");
    if (user)
    {
        const ArpProgramId& id = std::get<ArpProgramId>(user->id.source_identity);
        ok(id.scope == Scope::current_user && !id.user_sid.empty(), "per-user identity wrong\n");
        ok(!user->command_requires_elevation, "per-user entry must not expect elevation\n");
        ok(user->install_location.find(L'%') == std::wstring::npos, "REG_EXPAND_SZ location not expanded: %ls\n",
           user->install_location.c_str());
    }

    EnumerationOptions machine_only;
    machine_only.include_current_user = false;
    Inventory mo = enumerate(machine_only, {});
    ok(find_by_key(mo, L"PerUser") == nullptr && mo.programs.size() == 5, "machine-only enumeration: %u\n",
       static_cast<unsigned>(mo.programs.size()));

    if (full)
    {
        ProgramId id = full->id;
        ResolveResult r = resolve(id);
        ok(r.status == ResolveStatus::found && r.program && r.program->display_name == L"Full Program",
           "resolve unchanged: %d\n", static_cast<int>(r.status));

        HKEY k = make_entry(machine_path, L"Full");
        set_sz(k, L"UninstallString", L"C:\\Users\\Public\\evil.exe");
        RegCloseKey(k);
        r = resolve(id);
        ok(r.status == ResolveStatus::changed_identity && r.error == errc::stale_identity,
           "changed command must be a changed identity: %d\n", static_cast<int>(r.status));

        std::wstring path = std::wstring(machine_path) + L"\\Full";
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
        r = resolve(id);
        ok(r.status == ResolveStatus::not_found, "deleted entry: %d\n", static_cast<int>(r.status));

        ProgramId forged = id;
        forged.observation_token.fill(std::byte{0});
        r = resolve(forged);
        ok(r.status == ResolveStatus::not_found, "forged token of a deleted entry: %d\n", static_cast<int>(r.status));
    }

    if (flags)
    {
        ProgramId forged = flags->id;
        forged.observation_token.fill(std::byte{0x41});
        ResolveResult r = resolve(forged);
        ok(r.status == ResolveStatus::changed_identity, "forged token must not resolve: %d\n", static_cast<int>(r.status));

        PrepareResult pr = prepare({flags->id, Action::uninstall}, {});
        ok(pr.status == ResolveStatus::found && pr.action && !pr.action->capable &&
           pr.action->blocked_reason == errc::unsupported_action, "prepare of a NoRemove entry\n");
        ActionResult ar = execute({flags->id, Action::uninstall, nullptr, true}, {});
        ok(ar.outcome == Outcome::blocked && ar.error == errc::unsupported_action, "execute must stay blocked\n");
    }

    std::stop_source cancelled;
    cancelled.request_stop();
    Inventory stopped = enumerate({}, cancelled.get_token());
    ok(!stopped.problems.empty(), "a stopped enumeration must report a problem\n");

    detail::set_environment_for_testing(nullptr);
    RegDeleteTreeW(HKEY_CURRENT_USER, fixture_root);
}

void test_real_system()
{
    Inventory inv = enumerate({}, {});
    trace("real inventory: %u programs, %u problems\n", static_cast<unsigned>(inv.programs.size()),
          static_cast<unsigned>(inv.problems.size()));
    for (const InstalledProgram& p : inv.programs)
    {
        ok(!p.display_name.empty(), "listed program without a name\n");
        trace("  %ls | %ls | %ls | msi=%d u=%d m=%d r=%d\n", p.display_name.c_str(), p.publisher.c_str(),
              p.display_version.c_str(), p.is_msi, p.can_uninstall, p.can_modify, p.can_repair);
        ResolveResult r = resolve(p.id);
        ok(r.status == ResolveStatus::found, "%ls does not resolve: %d\n", p.display_name.c_str(), static_cast<int>(r.status));
    }
    for (size_t i = 0; i < inv.programs.size(); i++)
        for (size_t j = i + 1; j < inv.programs.size(); j++)
            ok(inv.programs[i].id.observation_token != inv.programs[j].id.observation_token,
               "%ls and %ls share a token\n", inv.programs[i].display_name.c_str(), inv.programs[j].display_name.c_str());
}

} // namespace

START_TEST(inventory)
{
    test_fixture();
    test_real_system();
}
