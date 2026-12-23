/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Error conditions, read-only action preparation, action execution
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "detail.h"

#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <vector>

namespace orosi::software {

namespace {

class SoftwareCategory final : public std::error_category {
public:
    const char* name() const noexcept override { return "orosi.software"; }

    std::string message(int value) const override
    {
        switch (static_cast<errc>(value))
        {
        case errc::not_found: return "The program is not installed";
        case errc::stale_identity: return "The program registration changed";
        case errc::source_unavailable: return "The installed-program source could not be read";
        case errc::partial_inventory: return "Only part of the installed programs could be read";
        case errc::unsupported_action: return "The action is not supported for this program";
        case errc::invalid_registration: return "The program registration is invalid";
        case errc::untrusted_command: return "The uninstall command is not trusted";
        case errc::access_denied: return "Access denied";
        case errc::elevation_cancelled: return "The administrator prompt was cancelled";
        case errc::launch_failed: return "The installer could not be started";
        case errc::installer_busy: return "Another installation is in progress";
        case errc::installer_failed: return "The installer reported a failure";
        case errc::result_unknown: return "The result of the installer is unknown";
        }
        return "Unknown software management error";
    }
};

} // namespace

const std::error_category& software_category() noexcept
{
    static const SoftwareCategory category;
    return category;
}

std::error_code make_error_code(errc e) noexcept
{
    return std::error_code(static_cast<int>(e), software_category());
}

namespace {

ActionResult result(Outcome outcome, std::error_code error, ChangeState changed = ChangeState::no)
{
    return ActionResult{outcome, error, std::nullopt, Reboot::none, changed};
}

bool action_capable(const InstalledProgram& p, Action action)
{
    switch (action)
    {
    case Action::uninstall: return p.can_uninstall;
    case Action::modify: return p.can_modify;
    case Action::repair: return p.can_repair;
    }
    return false;
}

Scope scope_of(const ProgramId& id)
{
    if (const MsiProgramId* msi = std::get_if<MsiProgramId>(&id.source_identity))
        return msi->context == MsiContext::machine ? Scope::machine : Scope::current_user;
    return std::get<ArpProgramId>(id.source_identity).scope;
}

detail::PlanResult plan_for(const InstalledProgram& p, Action action, detail::Privilege privilege)
{
    if (!action_capable(p, action))
        return detail::PlanResult{std::nullopt, make_error_code(errc::unsupported_action)};
    if (const MsiProgramId* msi = std::get_if<MsiProgramId>(&p.id.source_identity))
        return detail::plan_msi(msi->product_code, msi->context, action, privilege);

    const ArpProgramId& arp = std::get<ArpProgramId>(p.id.source_identity);
    detail::ArpRoot root;
    detail::ArpFacts facts;
    if (!detail::arp_source(arp, root, facts))
        return detail::PlanResult{std::nullopt, make_error_code(errc::stale_identity)};
    const std::wstring& command = action == Action::modify ? facts.modify_path : facts.uninstall_string;
    detail::CommandSource source{root.scope, root.hive, root.path, root.wow, facts.key_name};
    return detail::plan_command(source, command, action, privilege);
}

bool spanish()
{
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH;
}

bool confirm(HWND owner, const InstalledProgram& p, Action action, Scope scope, bool elevate)
{
    bool es = spanish();
    std::wstring verb;
    switch (action)
    {
    case Action::uninstall: verb = es ? L"\u00bfDesinstalar este programa?" : L"Uninstall this program?"; break;
    case Action::modify: verb = es ? L"\u00bfCambiar este programa?" : L"Change this program?"; break;
    case Action::repair: verb = es ? L"\u00bfReparar este programa?" : L"Repair this program?"; break;
    }
    std::wstring text = verb + L"\n\n" + p.display_name;
    if (!p.publisher.empty())
        text += (es ? L"\nEditor: " : L"\nPublisher: ") + p.publisher;
    if (scope == Scope::machine)
        text += es ? L"\nInstalado para todos los usuarios" : L"\nInstalled for all users";
    else
        text += es ? L"\nInstalado solo para este usuario" : L"\nInstalled for this user only";
    if (elevate)
        text += es ? L"\n\nSe pedir\u00e1 permiso de administrador." : L"\n\nAdministrator permission will be requested.";
    const wchar_t* title = es ? L"Programas y caracter\u00edsticas" : L"Programs and Features";
    return MessageBoxW(owner, text.c_str(), title, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

bool pump_wait(DWORD milliseconds)
{
    MsgWaitForMultipleObjects(0, nullptr, FALSE, milliseconds, QS_ALLINPUT);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        if (msg.message == WM_QUIT)
        {
            PostQuitMessage(static_cast<int>(msg.wParam));
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

ULONGLONG creation_time(HANDLE process)
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user))
        return 0;
    return (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

struct ProcessEntry {
    DWORD pid, parent;
    bool operator==(const ProcessEntry&) const = default;
};

std::vector<ProcessEntry> running_processes()
{
    std::vector<ProcessEntry> processes;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return processes;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry))
        processes.push_back({entry.th32ProcessID, entry.th32ParentProcessID});
    CloseHandle(snapshot);
    return processes;
}

struct Tracked {
    ProcessEntry entry;
    HANDLE handle;
};

enum class WaitEnd { finished, program_gone, left_running, stopped };

constexpr ULONGLONG gone_check_interval = 2000;
constexpr ULONGLONG gone_grace = 10000;
constexpr ULONGLONG children_limit = 300000;

template <typename Gone>
WaitEnd wait_for_tree(HANDLE root, DWORD root_pid, bool root_only, const std::vector<ProcessEntry>& before,
                      const std::stop_token& stop, Gone program_gone)
{
    WaitEnd end = WaitEnd::finished;
    ULONGLONG next_check = 0;
    ULONGLONG gone_since = 0;
    ULONGLONG root_ended = 0;
    std::vector<Tracked> tracked{{{root_pid, 0}, root}};
    ULONGLONG root_created = creation_time(root);
    for (;;)
    {
        std::vector<ProcessEntry> now_running = running_processes();
        for (const ProcessEntry& entry : now_running)
        {
            auto known = [&](DWORD pid) {
                return std::any_of(tracked.begin(), tracked.end(), [&](const Tracked& t) { return t.entry.pid == pid; });
            };
            if (root_only || !known(entry.parent) || known(entry.pid))
                continue;
            HANDLE child = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.pid);
            if (child ? creation_time(child) < root_created
                      : std::find(before.begin(), before.end(), entry) != before.end())
            {
                if (child)
                    CloseHandle(child);
                continue;
            }
            tracked.push_back({entry, child});
        }
        bool running = std::any_of(tracked.begin(), tracked.end(), [&](const Tracked& t) {
            if (t.handle)
                return WaitForSingleObject(t.handle, 0) == WAIT_TIMEOUT;
            return now_running.empty() || std::find(now_running.begin(), now_running.end(), t.entry) != now_running.end();
        });
        if (!running)
            break;
        if (stop.stop_requested())
        {
            end = WaitEnd::stopped;
            break;
        }
        ULONGLONG now = GetTickCount64();
        if (!root_ended && WaitForSingleObject(root, 0) == WAIT_OBJECT_0)
            root_ended = now;
        if (root_ended && !gone_since && now >= next_check)
        {
            if (program_gone())
                gone_since = now;
            next_check = now + gone_check_interval;
        }
        if (gone_since && now - gone_since >= gone_grace)
        {
            end = WaitEnd::program_gone;
            break;
        }
        if (root_ended && now - root_ended >= children_limit)
        {
            end = WaitEnd::left_running;
            break;
        }
        if (!pump_wait(200))
        {
            end = WaitEnd::stopped;
            break;
        }
    }
    for (size_t i = 1; i < tracked.size(); i++)
    {
        if (tracked[i].handle)
            CloseHandle(tracked[i].handle);
    }
    return end;
}

ChangeState rescan(const ProgramId& id)
{
    ResolveResult r = resolve(id);
    switch (r.status)
    {
    case ResolveStatus::found: return ChangeState::no;
    case ResolveStatus::not_found:
    case ResolveStatus::changed_identity: return ChangeState::yes;
    default: return ChangeState::unknown;
    }
}

bool same_plan(const detail::CommandPlan& a, const detail::CommandPlan& b)
{
    return a.executable == b.executable && a.arguments == b.arguments && a.directory == b.directory &&
           a.elevate == b.elevate && a.msi == b.msi && a.identity == b.identity &&
           a.payload_identity == b.payload_identity;
}

} // namespace

PrepareResult prepare(const PrepareRequest& request, std::stop_token stop)
{
    if (stop.stop_requested())
        return PrepareResult{ResolveStatus::source_unavailable, std::nullopt, std::make_error_code(std::errc::operation_canceled)};

    ResolveResult resolved = resolve(request.program);
    if (resolved.status != ResolveStatus::found)
        return PrepareResult{resolved.status, std::nullopt, resolved.error};

    const InstalledProgram& p = *resolved.program;
    PreparedAction action{};
    action.program = p.id;
    action.action = request.action;
    action.display_name = p.display_name;
    action.publisher = p.publisher;
    action.scope = scope_of(p.id);
    action.capable = action_capable(p, request.action);
    detail::PlanResult plan = plan_for(p, request.action, detail::process_privilege());
    if (!plan.plan)
    {
        action.blocked_reason = plan.error;
        action.elevation = ElevationExpectation::blocked;
    }
    else
        action.elevation = plan.plan->elevate ? ElevationExpectation::required : ElevationExpectation::none;
    return PrepareResult{ResolveStatus::found, std::move(action), {}};
}

ActionResult execute(const ActionRequest& request, std::stop_token stop)
{
    if (!request.interactive)
        return result(Outcome::blocked, make_error_code(errc::unsupported_action));

    ResolveResult resolved = resolve(request.program);
    if (resolved.status != ResolveStatus::found)
        return result(Outcome::blocked, resolved.error ? resolved.error : make_error_code(errc::not_found));
    const InstalledProgram& p = *resolved.program;
    detail::PlanResult planned = plan_for(p, request.action, detail::process_privilege());
    if (!planned.plan)
        return result(Outcome::blocked, planned.error);

    if (stop.stop_requested() || !confirm(request.owner, p, request.action, scope_of(p.id), planned.plan->elevate))
        return result(Outcome::cancelled, make_error_code(std::errc::operation_canceled));
    if (stop.stop_requested())
        return result(Outcome::cancelled, make_error_code(std::errc::operation_canceled));

    ResolveResult again = resolve(request.program);
    if (again.status != ResolveStatus::found)
        return result(Outcome::blocked, make_error_code(errc::stale_identity));
    detail::PlanResult recheck = plan_for(*again.program, request.action, detail::process_privilege());
    if (!recheck.plan)
        return result(Outcome::blocked, recheck.error);
    if (!same_plan(*planned.plan, *recheck.plan))
        return result(Outcome::blocked, make_error_code(errc::untrusted_command));
    detail::CommandPlan& plan = *recheck.plan;

    std::vector<ProcessEntry> before = running_processes();
    HANDLE process = nullptr;
    DWORD pid = 0;
    if (plan.elevate)
    {
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        info.hwnd = request.owner;
        info.lpVerb = L"runas";
        info.lpFile = plan.executable.c_str();
        info.lpParameters = plan.arguments.c_str();
        info.lpDirectory = plan.directory.c_str();
        info.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&info))
        {
            DWORD error = GetLastError();
            if (error == ERROR_CANCELLED)
                return result(Outcome::elevation_denied, make_error_code(errc::elevation_cancelled));
            if (error == ERROR_ACCESS_DISABLED_BY_POLICY)
                return result(Outcome::elevation_denied, make_error_code(errc::access_denied));
            return result(Outcome::failed, make_error_code(errc::launch_failed));
        }
        process = info.hProcess;
        pid = process ? GetProcessId(process) : 0;
    }
    else
    {
        std::wstring command_line = L"\"" + plan.executable + L"\"";
        if (!plan.arguments.empty())
            command_line += L" " + plan.arguments;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(plan.executable.c_str(), command_line.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            plan.directory.c_str(), &si, &pi))
        {
            if (GetLastError() == ERROR_ELEVATION_REQUIRED)
                return result(Outcome::blocked, make_error_code(errc::untrusted_command));
            return result(Outcome::failed, make_error_code(errc::launch_failed));
        }
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        pid = pi.dwProcessId;
    }
    /* An uninstaller deletes its own file, which the pins would prevent. */
    planned.plan->pin.reset();
    plan.pin.reset();
    if (!process)
        return ActionResult{Outcome::launched_untracked, make_error_code(errc::result_unknown), std::nullopt, Reboot::unknown,
                            ChangeState::unknown};

    WaitEnd end = wait_for_tree(process, pid, plan.msi, before, stop, [&] {
        return request.action == Action::uninstall && resolve(request.program).status == ResolveStatus::not_found;
    });
    if (end == WaitEnd::stopped || end == WaitEnd::left_running)
    {
        CloseHandle(process);
        return ActionResult{Outcome::launched_untracked, make_error_code(errc::result_unknown), std::nullopt, Reboot::unknown,
                            rescan(request.program)};
    }
    DWORD code = 0;
    BOOL have_code = GetExitCodeProcess(process, &code);
    CloseHandle(process);
    if (!have_code)
        return ActionResult{Outcome::failed, make_error_code(errc::result_unknown), std::nullopt, Reboot::unknown,
                            rescan(request.program)};

    ActionResult r{Outcome::completed, {}, code, Reboot::none, ChangeState::unknown};
    if (plan.msi)
    {
        switch (code)
        {
        case ERROR_SUCCESS: break;
        case ERROR_SUCCESS_REBOOT_INITIATED: r.reboot = Reboot::initiated; break;
        case ERROR_SUCCESS_REBOOT_REQUIRED: r.reboot = Reboot::required; break;
        case ERROR_INSTALL_USEREXIT: r.outcome = Outcome::cancelled; r.error = std::make_error_code(std::errc::operation_canceled); break;
        case ERROR_INSTALL_ALREADY_RUNNING: r.outcome = Outcome::retryable; r.error = make_error_code(errc::installer_busy); break;
        default: r.outcome = Outcome::failed; r.error = make_error_code(errc::installer_failed); break;
        }
    }
    else if (code != 0)
    {
        r.outcome = Outcome::failed;
        r.error = make_error_code(errc::installer_failed);
    }
    r.inventory_changed = r.outcome == Outcome::cancelled ? ChangeState::unknown : rescan(request.program);
    return r;
}

} // namespace orosi::software
