/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Installed-program inventory, identity tokens and resolution
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "detail.h"

#include <bcrypt.h>

#include <algorithm>
#include <cwctype>
#include <mutex>

namespace orosi::software::detail {

namespace {

bool contains_ci(const std::wstring& haystack, std::wstring_view needle)
{
    if (needle.size() > haystack.size())
        return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); i++)
    {
        if (CompareStringOrdinal(haystack.c_str() + i, static_cast<int>(needle.size()),
                                 needle.data(), static_cast<int>(needle.size()), TRUE) == CSTR_EQUAL)
        {
            return true;
        }
    }
    return false;
}

std::optional<std::chrono::sys_days> parse_install_date(const std::wstring& text)
{
    if (text.size() != 8 || !std::all_of(text.begin(), text.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        return std::nullopt;
    int y = std::stoi(text.substr(0, 4));
    unsigned m = static_cast<unsigned>(std::stoi(text.substr(4, 2)));
    unsigned d = static_cast<unsigned>(std::stoi(text.substr(6, 2)));
    std::chrono::year_month_day ymd{std::chrono::year{y}, std::chrono::month{m}, std::chrono::day{d}};
    if (y < 1980 || !ymd.ok())
        return std::nullopt;
    return std::chrono::sys_days{ymd};
}

struct TokenKey {
    std::once_flag once;
    unsigned char key[32] = {};
    bool ready = false;
};

TokenKey& token_key()
{
    static TokenKey key;
    std::call_once(key.once, [&] {
        key.ready = BCRYPT_SUCCESS(BCryptGenRandom(nullptr, key.key, sizeof(key.key), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
    });
    return key;
}

void append_field(std::wstring& out, std::wstring_view field)
{
    out += std::to_wstring(field.size());
    out += L':';
    out += field;
    out += L'|';
}

std::wstring identity_text(const ProgramId& id)
{
    std::wstring text;

    if (const ArpProgramId* arp = std::get_if<ArpProgramId>(&id.source_identity))
    {
        append_field(text, L"arp");
        append_field(text, arp->scope == Scope::machine ? L"machine" : L"user");
        append_field(text, arp->view == RegistryView::view64 ? L"64" : L"32");
        append_field(text, arp->user_sid);
        append_field(text, arp->key_name);
    }
    else
    {
        const MsiProgramId& msi = std::get<MsiProgramId>(id.source_identity);
        append_field(text, L"msi");
        append_field(text, guid_text(msi.product_code));
        append_field(text, std::to_wstring(static_cast<int>(msi.context)));
        append_field(text, msi.user_sid);
    }
    return text;
}

ArpRoot root_for(const ArpProgramId& id, bool& matched)
{
    for (const ArpRoot& root : environment().roots)
    {
        if (root.scope == id.scope && root.view == id.view)
        {
            matched = true;
            return root;
        }
    }
    matched = false;
    return {};
}

ResolveResult status_only(ResolveStatus status, std::error_code error)
{
    return ResolveResult{status, std::nullopt, error};
}

ResolveResult finish_resolve(const ProgramId& id, const ArpRoot& root, const ArpFacts& facts,
                             std::optional<MsiContext> msi)
{
    if (excluded(facts))
        return status_only(ResolveStatus::changed_identity, make_error_code(errc::stale_identity));
    InstalledProgram program = make_program(root, facts, msi);
    if (program.id.observation_token == std::array<std::byte, 32>{})
        return status_only(ResolveStatus::source_unavailable, make_error_code(errc::source_unavailable));
    if (program.id.source_identity.index() != id.source_identity.index() ||
        identity_text(program.id) != identity_text(id) ||
        program.id.observation_token != id.observation_token)
    {
        return status_only(ResolveStatus::changed_identity, make_error_code(errc::stale_identity));
    }
    return ResolveResult{ResolveStatus::found, std::move(program), {}};
}

} // namespace

bool excluded(const ArpFacts& facts)
{
    if (facts.display_name.empty() || facts.system_component == 1 || !facts.parent_key_name.empty())
        return true;
    for (std::wstring_view kind : {L"Update", L"Hotfix", L"Security Update", L"Service Pack"})
    {
        if (contains_ci(facts.release_type, kind))
            return true;
    }
    return false;
}

std::array<std::byte, 32> observation_token(const ProgramId& id, const ArpFacts& facts)
{
    std::array<std::byte, 32> token{};
    TokenKey& key = token_key();
    std::wstring text = identity_text(id);

    for (std::wstring_view f : {std::wstring_view(facts.display_name), std::wstring_view(facts.publisher),
                                std::wstring_view(facts.uninstall_string), std::wstring_view(facts.quiet_uninstall_string),
                                std::wstring_view(facts.modify_path), std::wstring_view(facts.parent_key_name),
                                std::wstring_view(facts.release_type)})
    {
        append_field(text, f);
    }
    for (DWORD v : {facts.no_remove, facts.no_modify, facts.no_repair, facts.windows_installer, facts.system_component})
        append_field(text, std::to_wstring(v));

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (key.ready &&
        BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
    {
        if (BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, key.key, sizeof(key.key), 0)) &&
            BCRYPT_SUCCESS(BCryptHashData(hash, reinterpret_cast<PUCHAR>(text.data()),
                                          static_cast<ULONG>(text.size() * sizeof(wchar_t)), 0)))
        {
            BCryptFinishHash(hash, reinterpret_cast<PUCHAR>(token.data()), static_cast<ULONG>(token.size()), 0);
        }
        if (hash)
            BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return token;
}

InstalledProgram make_program(const ArpRoot& root, const ArpFacts& facts, std::optional<MsiContext> msi)
{
    InstalledProgram p{};
    std::wstring sid = root.scope == Scope::current_user ? current_user_sid() : std::wstring();
    std::optional<GUID> code = msi ? parse_guid(facts.key_name) : std::nullopt;

    if (code)
        p.id.source_identity = MsiProgramId{*code, *msi, *msi == MsiContext::machine ? std::wstring() : sid};
    else
        p.id.source_identity = ArpProgramId{root.scope, root.view, sid, facts.key_name};
    p.id.observation_token = observation_token(p.id, facts);

    p.display_name = facts.display_name;
    p.publisher = facts.publisher;
    p.display_version = facts.display_version;
    p.display_icon = facts.display_icon;
    p.install_location = facts.install_location;
    p.help_link = facts.help_link;
    p.help_telephone = facts.help_telephone;
    p.about_url = facts.about_url;
    p.update_url = facts.update_url;
    p.installed_on = parse_install_date(facts.install_date);
    if (facts.estimated_size_kib)
        p.estimated_bytes = static_cast<std::uint64_t>(*facts.estimated_size_kib) * 1024u;

    p.is_msi = code.has_value();
    p.can_uninstall = facts.no_remove != 1 && (p.is_msi || !facts.uninstall_string.empty());
    p.can_modify = facts.no_modify != 1 && (p.is_msi || !facts.modify_path.empty());
    p.can_repair = facts.no_repair != 1 && p.is_msi;
    p.command_requires_elevation = root.scope == Scope::machine;
    return p;
}

bool arp_source(const ArpProgramId& id, ArpRoot& root, ArpFacts& facts)
{
    bool matched = false;
    root = root_for(id, matched);
    LONG native = 0;
    return matched && read_arp_facts(root, id.key_name, facts, native) == ReadStatus::ok;
}

} // namespace orosi::software::detail

namespace orosi::software {

using namespace detail;

Inventory enumerate(const EnumerationOptions& options, std::stop_token stop)
{
    Inventory inventory;
    const Environment& env = environment();
    MsiView msi;

    if (env.use_msi)
    {
        msi = query_msi_products();
        if (msi.error)
            inventory.problems.push_back({Source::windows_installer, msi.error, L"msi.dll"});
    }
    std::wstring sid = current_user_sid();

    for (const ArpRoot& root : env.roots)
    {
        if ((root.scope == Scope::current_user && !options.include_current_user) ||
            (root.scope == Scope::machine && !options.include_machine))
        {
            continue;
        }
        HKEY key = nullptr;
        LONG rc = RegOpenKeyExW(root.hive, root.path.c_str(), 0, KEY_ENUMERATE_SUB_KEYS | root.wow, &key);
        if (rc == ERROR_FILE_NOT_FOUND)
            continue;
        if (rc != ERROR_SUCCESS)
        {
            inventory.problems.push_back({Source::arp_registry, std::error_code(rc, std::system_category()), root.path});
            continue;
        }
        for (DWORD index = 0;; index++)
        {
            if (stop.stop_requested())
            {
                inventory.problems.push_back({Source::arp_registry, std::make_error_code(std::errc::operation_canceled), root.path});
                RegCloseKey(key);
                return inventory;
            }
            WCHAR name[256];
            DWORD chars = static_cast<DWORD>(std::size(name));
            rc = RegEnumKeyExW(key, index, name, &chars, nullptr, nullptr, nullptr, nullptr);
            if (rc == ERROR_NO_MORE_ITEMS)
                break;
            if (rc == ERROR_MORE_DATA)
                continue;
            if (rc != ERROR_SUCCESS)
            {
                inventory.problems.push_back({Source::arp_registry, std::error_code(rc, std::system_category()), root.path});
                break;
            }
            ArpFacts facts;
            LONG native = 0;
            ReadStatus read = read_arp_facts(root, name, facts, native);
            if (read == ReadStatus::not_found)
                continue;
            if (read != ReadStatus::ok)
            {
                inventory.problems.push_back({Source::arp_registry, std::error_code(native, std::system_category()),
                                              root.path + L"\\" + name});
                continue;
            }
            if (excluded(facts))
                continue;

            std::optional<MsiContext> context;
            std::optional<GUID> code = parse_guid(facts.key_name);
            if (code && facts.windows_installer == 1 && msi.available)
                context = msi_context_for(msi, *code, root.scope, sid);

            InstalledProgram program = make_program(root, facts, context);
            if (program.is_msi)
            {
                const MsiProgramId& mine = std::get<MsiProgramId>(program.id.source_identity);
                bool duplicate = std::any_of(inventory.programs.begin(), inventory.programs.end(), [&](const InstalledProgram& other) {
                    const MsiProgramId* theirs = std::get_if<MsiProgramId>(&other.id.source_identity);
                    return theirs && IsEqualGUID(theirs->product_code, mine.product_code) &&
                           theirs->context == mine.context && theirs->user_sid == mine.user_sid;
                });
                if (duplicate)
                    continue;
            }
            inventory.programs.push_back(std::move(program));
        }
        RegCloseKey(key);
    }
    return inventory;
}

ResolveResult resolve(const ProgramId& id)
{
    const Environment& env = environment();
    std::wstring sid = current_user_sid();

    if (const ArpProgramId* arp = std::get_if<ArpProgramId>(&id.source_identity))
    {
        bool matched = false;
        ArpRoot root = root_for(*arp, matched);
        if (!matched || (arp->scope == Scope::current_user && arp->user_sid != sid))
            return status_only(ResolveStatus::source_unavailable, make_error_code(errc::source_unavailable));
        ArpFacts facts;
        LONG native = 0;
        switch (read_arp_facts(root, arp->key_name, facts, native))
        {
        case ReadStatus::ok: break;
        case ReadStatus::not_found: return status_only(ResolveStatus::not_found, make_error_code(errc::not_found));
        case ReadStatus::access_denied: return status_only(ResolveStatus::access_failure, std::error_code(native, std::system_category()));
        default: return status_only(ResolveStatus::source_unavailable, std::error_code(native, std::system_category()));
        }
        std::optional<MsiContext> context;
        std::optional<GUID> code = parse_guid(facts.key_name);
        if (code && facts.windows_installer == 1 && env.use_msi)
        {
            MsiView msi = query_msi_products();
            if (msi.available)
                context = msi_context_for(msi, *code, root.scope, sid);
        }
        return finish_resolve(id, root, facts, context);
    }

    const MsiProgramId& msi = std::get<MsiProgramId>(id.source_identity);
    Scope scope = msi.context == MsiContext::machine ? Scope::machine : Scope::current_user;
    if (scope == Scope::current_user && msi.user_sid != sid)
        return status_only(ResolveStatus::source_unavailable, make_error_code(errc::source_unavailable));
    if (!env.use_msi)
        return status_only(ResolveStatus::source_unavailable, make_error_code(errc::source_unavailable));

    std::error_code error;
    if (!msi_product_known(msi.product_code, msi.context, msi.user_sid, error))
    {
        if (error)
            return status_only(ResolveStatus::source_unavailable, error);
        return status_only(ResolveStatus::not_found, make_error_code(errc::not_found));
    }

    std::wstring key_name = guid_text(msi.product_code);
    bool any_root_read = false;
    for (const ArpRoot& root : env.roots)
    {
        if (root.scope != scope)
            continue;
        ArpFacts facts;
        LONG native = 0;
        ReadStatus read = read_arp_facts(root, key_name, facts, native);
        if (read == ReadStatus::not_found)
        {
            any_root_read = true;
            continue;
        }
        if (read == ReadStatus::access_denied)
            return status_only(ResolveStatus::access_failure, std::error_code(native, std::system_category()));
        if (read != ReadStatus::ok)
            return status_only(ResolveStatus::source_unavailable, std::error_code(native, std::system_category()));
        if (facts.windows_installer != 1)
            return status_only(ResolveStatus::changed_identity, make_error_code(errc::stale_identity));
        return finish_resolve(id, root, facts, msi.context);
    }
    return status_only(any_root_read ? ResolveStatus::not_found : ResolveStatus::source_unavailable,
                       make_error_code(any_root_read ? errc::not_found : errc::source_unavailable));
}

} // namespace orosi::software
