/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Uninstall registry reader: roots, bounded values, user identity
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "detail.h"

#include <sddl.h>

#include <atomic>
#include <cwchar>
#include <memory>

namespace orosi::software::detail {

namespace {

constexpr wchar_t uninstall_path[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
constexpr DWORD max_value_bytes = 16 * 1024;

std::atomic<const Environment*> test_environment{nullptr};

Environment make_default_environment()
{
    Environment env;
    RegistryView native = is_64bit_os() ? RegistryView::view64 : RegistryView::view32;

    env.roots.push_back({HKEY_CURRENT_USER, uninstall_path, Scope::current_user, native, 0});
    if (is_64bit_os())
    {
        env.roots.push_back({HKEY_LOCAL_MACHINE, uninstall_path, Scope::machine, RegistryView::view64, KEY_WOW64_64KEY});
        env.roots.push_back({HKEY_LOCAL_MACHINE, uninstall_path, Scope::machine, RegistryView::view32, KEY_WOW64_32KEY});
    }
    else
    {
        env.roots.push_back({HKEY_LOCAL_MACHINE, uninstall_path, Scope::machine, RegistryView::view32, 0});
    }
    return env;
}

struct KeyCloser {
    void operator()(HKEY key) const noexcept { RegCloseKey(key); }
};
using UniqueKey = std::unique_ptr<std::remove_pointer_t<HKEY>, KeyCloser>;

std::optional<std::wstring> read_string(HKEY key, const wchar_t* name, bool expand)
{
    DWORD type = 0, bytes = 0;

    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS)
        return std::nullopt;
    if ((type != REG_SZ && type != REG_EXPAND_SZ) || bytes > max_value_bytes)
        return std::nullopt;

    std::wstring value(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD got = bytes;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(value.data()), &got) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || got > bytes)
    {
        return std::nullopt;
    }
    value.resize(got / sizeof(wchar_t));
    while (!value.empty() && value.back() == L'\0')
        value.pop_back();
    if (value.find(L'\0') != std::wstring::npos)
        return std::nullopt;

    if (expand && type == REG_EXPAND_SZ && !value.empty())
    {
        DWORD need = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
        if (need == 0 || need > max_value_bytes / sizeof(wchar_t))
            return std::nullopt;
        std::wstring expanded(need, L'\0');
        DWORD wrote = ExpandEnvironmentStringsW(value.c_str(), expanded.data(), need);
        if (wrote == 0 || wrote > need)
            return std::nullopt;
        expanded.resize(wrote - 1);
        return expanded;
    }
    return value;
}

std::optional<DWORD> read_dword(HKEY key, const wchar_t* name)
{
    DWORD type = 0, value = 0, bytes = sizeof(value);

    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes) != ERROR_SUCCESS ||
        type != REG_DWORD || bytes != sizeof(value))
    {
        return std::nullopt;
    }
    return value;
}

std::wstring string_or_empty(HKEY key, const wchar_t* name, bool expand)
{
    return read_string(key, name, expand).value_or(std::wstring());
}

int hex_digit(wchar_t c)
{
    if (c >= L'0' && c <= L'9')
        return c - L'0';
    if (c >= L'a' && c <= L'f')
        return c - L'a' + 10;
    if (c >= L'A' && c <= L'F')
        return c - L'A' + 10;
    return -1;
}

} // namespace

const Environment& environment()
{
    static const Environment default_environment = make_default_environment();
    const Environment* replacement = test_environment.load();
    return replacement ? *replacement : default_environment;
}

void set_environment_for_testing(const Environment* replacement)
{
    test_environment.store(replacement);
}

bool is_64bit_os()
{
#if defined(_WIN64)
    return true;
#else
    BOOL wow = FALSE;
    return IsWow64Process(GetCurrentProcess(), &wow) && wow;
#endif
}

std::wstring current_user_sid()
{
    HANDLE token = nullptr;
    std::wstring result;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return result;

    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (bytes != 0 && bytes <= 4096)
    {
        std::vector<BYTE> buffer(bytes);
        LPWSTR text = nullptr;
        if (GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text))
        {
            result = text;
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return result;
}

ReadStatus read_arp_facts(const ArpRoot& root, const std::wstring& key_name, ArpFacts& facts, LONG& native)
{
    std::wstring path = root.path + L"\\" + key_name;
    HKEY raw = nullptr;

    native = RegOpenKeyExW(root.hive, path.c_str(), 0, KEY_QUERY_VALUE | root.wow, &raw);
    if (native == ERROR_FILE_NOT_FOUND)
        return ReadStatus::not_found;
    if (native == ERROR_ACCESS_DENIED)
        return ReadStatus::access_denied;
    if (native != ERROR_SUCCESS)
        return ReadStatus::failed;
    UniqueKey key(raw);

    facts = ArpFacts{};
    facts.key_name = key_name;
    facts.display_name = string_or_empty(raw, L"DisplayName", false);
    facts.publisher = string_or_empty(raw, L"Publisher", false);
    facts.display_version = string_or_empty(raw, L"DisplayVersion", false);
    facts.display_icon = string_or_empty(raw, L"DisplayIcon", true);
    facts.install_location = string_or_empty(raw, L"InstallLocation", true);
    facts.help_link = string_or_empty(raw, L"HelpLink", false);
    facts.help_telephone = string_or_empty(raw, L"HelpTelephone", false);
    facts.about_url = string_or_empty(raw, L"URLInfoAbout", false);
    facts.update_url = string_or_empty(raw, L"URLUpdateInfo", false);
    facts.install_date = string_or_empty(raw, L"InstallDate", false);
    facts.release_type = string_or_empty(raw, L"ReleaseType", false);
    facts.parent_key_name = string_or_empty(raw, L"ParentKeyName", false);
    facts.uninstall_string = string_or_empty(raw, L"UninstallString", false);
    facts.quiet_uninstall_string = string_or_empty(raw, L"QuietUninstallString", false);
    facts.modify_path = string_or_empty(raw, L"ModifyPath", false);
    facts.estimated_size_kib = read_dword(raw, L"EstimatedSize");
    facts.system_component = read_dword(raw, L"SystemComponent").value_or(0);
    facts.windows_installer = read_dword(raw, L"WindowsInstaller").value_or(0);
    facts.no_remove = read_dword(raw, L"NoRemove").value_or(0);
    facts.no_modify = read_dword(raw, L"NoModify").value_or(0);
    facts.no_repair = read_dword(raw, L"NoRepair").value_or(0);
    return ReadStatus::ok;
}

std::optional<GUID> parse_guid(std::wstring_view text)
{
    static constexpr int groups[] = {8, 4, 4, 4, 12};
    GUID guid{};
    unsigned char bytes[16];
    size_t pos = 1, out = 0;

    if (text.size() != 38 || text.front() != L'{' || text.back() != L'}')
        return std::nullopt;
    for (size_t g = 0; g < 5; g++)
    {
        if (g != 0)
        {
            if (text[pos] != L'-')
                return std::nullopt;
            pos++;
        }
        for (int i = 0; i < groups[g]; i += 2)
        {
            int hi = hex_digit(text[pos]), lo = hex_digit(text[pos + 1]);
            if (hi < 0 || lo < 0)
                return std::nullopt;
            bytes[out++] = static_cast<unsigned char>(hi * 16 + lo);
            pos += 2;
        }
    }
    guid.Data1 = (DWORD(bytes[0]) << 24) | (DWORD(bytes[1]) << 16) | (DWORD(bytes[2]) << 8) | bytes[3];
    guid.Data2 = static_cast<WORD>((bytes[4] << 8) | bytes[5]);
    guid.Data3 = static_cast<WORD>((bytes[6] << 8) | bytes[7]);
    for (int i = 0; i < 8; i++)
        guid.Data4[i] = bytes[8 + i];
    return guid;
}

std::wstring guid_text(const GUID& guid)
{
    wchar_t text[39];
    swprintf(text, 39, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             static_cast<unsigned long>(guid.Data1), guid.Data2, guid.Data3,
             guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
             guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return text;
}

} // namespace orosi::software::detail
