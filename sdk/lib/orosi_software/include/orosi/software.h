/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Installed programs: inventory, identity, version order, actions (contract v1)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace orosi::software {

inline constexpr unsigned api_version = 1;

enum class Scope { current_user, machine };
enum class RegistryView { view32, view64 };
enum class MsiContext { user_managed, user_unmanaged, machine };
enum class Source { arp_registry, windows_installer };
enum class Action { uninstall, modify, repair };
enum class VersionOrder { less, equal, greater, unordered };

struct ArpProgramId {
    Scope scope;
    RegistryView view;
    std::wstring user_sid;
    std::wstring key_name;
};

struct MsiProgramId {
    GUID product_code;
    MsiContext context;
    std::wstring user_sid;
};

struct ProgramId {
    std::variant<ArpProgramId, MsiProgramId> source_identity;
    std::array<std::byte, 32> observation_token;
};

struct InstalledProgram {
    ProgramId id;
    std::wstring display_name, publisher, display_version;
    std::wstring display_icon, install_location;
    std::wstring help_link, help_telephone, about_url, update_url;
    std::optional<std::chrono::sys_days> installed_on;
    std::optional<std::uint64_t> estimated_bytes;
    bool is_msi;
    bool can_uninstall, can_modify, can_repair;
    bool command_requires_elevation;
};

enum class errc {
    not_found = 1,
    stale_identity,
    source_unavailable,
    partial_inventory,
    unsupported_action,
    invalid_registration,
    untrusted_command,
    access_denied,
    elevation_cancelled,
    launch_failed,
    installer_busy,
    installer_failed,
    result_unknown,
};

const std::error_category& software_category() noexcept;
std::error_code make_error_code(errc e) noexcept;

struct EnumerationOptions {
    bool include_current_user = true;
    bool include_machine = true;
};

struct SourceProblem {
    Source source;
    std::error_code code;
    std::wstring location;
};

struct Inventory {
    std::vector<InstalledProgram> programs;
    std::vector<SourceProblem> problems;
};

enum class ResolveStatus { found, not_found, access_failure, changed_identity, source_unavailable };

struct ResolveResult {
    ResolveStatus status;
    std::optional<InstalledProgram> program;
    std::error_code error;
};

Inventory enumerate(const EnumerationOptions& options, std::stop_token stop);
ResolveResult resolve(const ProgramId& id);

enum class VersionScheme { windows_installer, dotted_numeric, natural_text };

VersionOrder compare_versions(std::wstring_view a, std::wstring_view b, VersionScheme scheme) noexcept;

struct PrepareRequest {
    ProgramId program;
    Action action;
};

enum class ElevationExpectation { none, may_request, required, blocked };

struct PreparedAction {
    ProgramId program;
    Action action;
    Scope scope;
    std::wstring display_name, publisher;
    bool capable;
    std::error_code blocked_reason;
    ElevationExpectation elevation;
};

struct PrepareResult {
    ResolveStatus status;
    std::optional<PreparedAction> action;
    std::error_code error;
};

struct ActionRequest {
    ProgramId program;
    Action action;
    HWND owner;
    bool interactive = true;
};

enum class Outcome { completed, launched_untracked, cancelled, elevation_denied, blocked, retryable, failed };
enum class Reboot { none, required, initiated, unknown };
enum class ChangeState { no, yes, unknown };

struct ActionResult {
    Outcome outcome;
    std::error_code error;
    std::optional<std::uint32_t> native_exit_code;
    Reboot reboot;
    ChangeState inventory_changed;
};

PrepareResult prepare(const PrepareRequest& request, std::stop_token stop);
ActionResult execute(const ActionRequest& request, std::stop_token stop);

} // namespace orosi::software

template <>
struct std::is_error_code_enum<orosi::software::errc> : std::true_type {};
