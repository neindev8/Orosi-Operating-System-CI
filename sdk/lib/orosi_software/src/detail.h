/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Internal types shared by the inventory, identity and action sources
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#include <orosi/software.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace orosi::software::detail {

struct ArpRoot {
    HKEY hive;
    std::wstring path;
    Scope scope;
    RegistryView view;
    REGSAM wow;
};

struct ArpFacts {
    std::wstring key_name;
    std::wstring display_name, publisher, display_version;
    std::wstring display_icon, install_location;
    std::wstring help_link, help_telephone, about_url, update_url;
    std::wstring install_date, release_type, parent_key_name;
    std::wstring uninstall_string, quiet_uninstall_string, modify_path;
    std::optional<DWORD> estimated_size_kib;
    DWORD system_component = 0;
    DWORD windows_installer = 0;
    DWORD no_remove = 0, no_modify = 0, no_repair = 0;
};

enum class ReadStatus { ok, not_found, access_denied, failed };

struct MsiProduct {
    GUID code;
    MsiContext context;
    std::wstring user_sid;
};

struct MsiView {
    bool available = false;
    std::error_code error;
    std::vector<MsiProduct> products;
};

struct Environment {
    std::vector<ArpRoot> roots;
    bool use_msi = true;
};

const Environment& environment();
void set_environment_for_testing(const Environment* replacement);

std::wstring current_user_sid();
bool is_64bit_os();

ReadStatus read_arp_facts(const ArpRoot& root, const std::wstring& key_name, ArpFacts& facts, LONG& native);
std::optional<GUID> parse_guid(std::wstring_view text);
std::wstring guid_text(const GUID& guid);

MsiView query_msi_products();
std::optional<MsiContext> msi_context_for(const MsiView& msi, const GUID& code, Scope scope, const std::wstring& sid);
bool msi_product_known(const GUID& code, MsiContext context, const std::wstring& sid, std::error_code& error);

bool excluded(const ArpFacts& facts);

std::array<std::byte, 32> observation_token(const ProgramId& id, const ArpFacts& facts);

InstalledProgram make_program(const ArpRoot& root, const ArpFacts& facts, std::optional<MsiContext> msi);

struct FileIdentity {
    DWORD volume = 0;
    DWORD index_high = 0, index_low = 0;
    bool operator==(const FileIdentity&) const = default;
};

struct CommandPlan {
    std::wstring executable;
    std::wstring arguments;
    std::wstring directory;
    bool elevate = false;
    bool msi = false;
    FileIdentity identity, payload_identity;
    std::shared_ptr<void> pin;
};

struct PlanResult {
    std::optional<CommandPlan> plan;
    std::error_code error;
};

struct CommandSource {
    Scope scope;
    HKEY hive;
    std::wstring key_path;
    REGSAM wow;
    std::wstring key_name;
};

bool arp_source(const ArpProgramId& id, ArpRoot& root, ArpFacts& facts);
enum class Privilege { standard, elevated_split, elevated_only };

Privilege process_privilege();
PlanResult plan_msi(const GUID& product, MsiContext context, Action action, Privilege privilege);
PlanResult plan_command(const CommandSource& source, const std::wstring& command, Action action, Privilege privilege);

} // namespace orosi::software::detail
