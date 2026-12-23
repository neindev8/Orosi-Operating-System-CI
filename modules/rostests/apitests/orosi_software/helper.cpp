/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Drives software management actions end to end in a test VM
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <orosi/software.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <thread>

using namespace orosi::software;

namespace
{

const wchar_t demo_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\OrosiSoftwareDemo";

const char* outcome_name(Outcome o)
{
    switch (o)
    {
    case Outcome::completed: return "completed";
    case Outcome::launched_untracked: return "launched_untracked";
    case Outcome::cancelled: return "cancelled";
    case Outcome::elevation_denied: return "elevation_denied";
    case Outcome::blocked: return "blocked";
    case Outcome::retryable: return "retryable";
    case Outcome::failed: return "failed";
    }
    return "?";
}

const char* change_name(ChangeState c)
{
    return c == ChangeState::yes ? "yes" : c == ChangeState::no ? "no" : "unknown";
}

const char* scope_name(const ProgramId& id)
{
    if (const MsiProgramId* msi = std::get_if<MsiProgramId>(&id.source_identity))
        return msi->context == MsiContext::machine ? "machine-msi" : "user-msi";
    return std::get<ArpProgramId>(id.source_identity).scope == Scope::machine ? "machine" : "user";
}

const InstalledProgram* find_one(const Inventory& inv, const wchar_t* part)
{
    const InstalledProgram* found = nullptr;
    for (const InstalledProgram& p : inv.programs)
        if (p.display_name.find(part) != std::wstring::npos)
        {
            if (found)
            {
                std::printf("AMBIGUOUS %ls\n", part);
                return nullptr;
            }
            found = &p;
        }
    if (!found)
        std::printf("NOT-LISTED %ls\n", part);
    return found;
}

Action parse_action(const wchar_t* text)
{
    if (!_wcsicmp(text, L"modify"))
        return Action::modify;
    if (!_wcsicmp(text, L"repair"))
        return Action::repair;
    return Action::uninstall;
}

int list()
{
    Inventory inv = enumerate({}, {});
    for (const SourceProblem& p : inv.problems)
        std::printf("PROBLEM source=%d %s\n", static_cast<int>(p.source), p.code.message().c_str());
    for (const InstalledProgram& p : inv.programs)
        std::printf("PROGRAM %ls | %ls | %ls | %s | msi=%d u=%d m=%d r=%d elev=%d\n", p.display_name.c_str(),
                    p.publisher.c_str(), p.display_version.c_str(), scope_name(p.id), p.is_msi, p.can_uninstall,
                    p.can_modify, p.can_repair, p.command_requires_elevation);
    std::printf("COUNT %u\n", static_cast<unsigned>(inv.programs.size()));
    return 0;
}

int prepare_only(Action action, const wchar_t* part)
{
    Inventory inv = enumerate({}, {});
    const InstalledProgram* p = find_one(inv, part);
    if (!p)
        return 2;
    PrepareResult r = prepare({p->id, action}, {});
    if (!r.action)
    {
        std::printf("PREPARE status=%d %s\n", static_cast<int>(r.status), r.error.message().c_str());
        return 1;
    }
    std::printf("PREPARE %ls capable=%d elevation=%d blocked=%s\n", p->display_name.c_str(), r.action->capable,
                static_cast<int>(r.action->elevation),
                r.action->blocked_reason ? r.action->blocked_reason.message().c_str() : "no");
    return 0;
}

BOOL CALLBACK answer_window(HWND hwnd, LPARAM lparam)
{
    DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    if (tid != static_cast<DWORD>(lparam) || !IsWindowVisible(hwnd))
        return TRUE;
    wchar_t title[128] = {};
    GetWindowTextW(hwnd, title, 128);
    std::printf("CONFIRM %ls\n", title);
    PostMessageW(hwnd, WM_COMMAND, IDYES, 0);
    return FALSE;
}

int run(Action action, const wchar_t* part, bool answer)
{
    Inventory inv = enumerate({}, {});
    const InstalledProgram* p = find_one(inv, part);
    if (!p)
        return 2;
    ProgramId id = p->id;
    std::wstring name = p->display_name;
    std::wstring folder = p->install_location;
    ActionResult result{};
    DWORD worker_tid = 0;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread worker([&] {
        worker_tid = GetCurrentThreadId();
        SetEvent(ready);
        result = execute({id, action, nullptr, true}, {});
    });
    WaitForSingleObject(ready, INFINITE);
    bool answered = !answer;
    HANDLE thread = OpenThread(SYNCHRONIZE, FALSE, worker_tid);
    while (WaitForSingleObject(thread, 250) == WAIT_TIMEOUT)
        if (!answered)
            answered = !EnumWindows(answer_window, worker_tid);
    worker.join();
    CloseHandle(thread);
    CloseHandle(ready);
    std::printf("RESULT %ls outcome=%s error=%s native=%ld reboot=%d changed=%s\n", name.c_str(),
                outcome_name(result.outcome), result.error ? result.error.message().c_str() : "none",
                result.native_exit_code ? static_cast<long>(*result.native_exit_code) : -1L,
                static_cast<int>(result.reboot), change_name(result.inventory_changed));
    Inventory after = enumerate({}, {});
    bool listed = false;
    for (const InstalledProgram& q : after.programs)
        listed = listed || q.display_name == name;
    std::printf("AFTER %ls listed=%d folder=%s\n", name.c_str(), listed,
                folder.empty() ? "unknown" : GetFileAttributesW(folder.c_str()) == INVALID_FILE_ATTRIBUTES ? "gone" : "present");
    return 0;
}

int peruser_install()
{
    wchar_t local[MAX_PATH], self[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) || !GetModuleFileNameW(nullptr, self, MAX_PATH))
        return 1;
    std::wstring dir = std::wstring(local) + L"\\OrosiSoftwareDemo";
    std::wstring exe = dir + L"\\uninstall.exe";
    CreateDirectoryW(dir.c_str(), nullptr);
    if (!CopyFileW(self, exe.c_str(), FALSE))
        return 1;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, demo_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr))
        return 1;
    auto put = [&](const wchar_t* name, const std::wstring& value) {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    };
    put(L"DisplayName", L"Orosi Software Demo (per user)");
    put(L"Publisher", L"Leeway Open Software");
    put(L"DisplayVersion", L"1.0");
    put(L"InstallLocation", dir);
    put(L"UninstallString", L"\"" + exe + L"\" /peruser-uninstall");
    RegCloseKey(key);
    std::printf("PERUSER-INSTALLED %ls\n", exe.c_str());
    return 0;
}

/* Like NSIS: a copy in the temporary folder deletes the program while the first process has already ended. */
int peruser_uninstall()
{
    wchar_t temp[MAX_PATH], self[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp) || !GetModuleFileNameW(nullptr, self, MAX_PATH))
        return 1;
    std::wstring copy = std::wstring(temp) + L"orosi_software_demo_uninstall.exe";
    if (!CopyFileW(self, copy.c_str(), FALSE))
        return 1;
    std::wstring line = L"\"" + copy + L"\" /peruser-remove \"" + self + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(copy.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, temp, &si, &pi))
        return 1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

int peruser_remove(const std::wstring& program)
{
    for (int i = 0; i < 100 && !DeleteFileW(program.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND; i++)
        Sleep(100);
    RemoveDirectoryW(program.substr(0, program.find_last_of(L'\\')).c_str());
    return RegDeleteTreeW(HKEY_CURRENT_USER, demo_key) == ERROR_SUCCESS ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc >= 2 && !_wcsicmp(argv[1], L"/peruser-uninstall"))
        return peruser_uninstall();
    if (argc >= 3 && !_wcsicmp(argv[1], L"/peruser-remove"))
        return peruser_remove(argv[2]);
    if (argc >= 2 && !_wcsicmp(argv[1], L"peruser-install"))
        return peruser_install();
    if (argc >= 2 && !_wcsicmp(argv[1], L"list"))
        return list();
    if (argc >= 4 && !_wcsicmp(argv[1], L"prepare"))
        return prepare_only(parse_action(argv[2]), argv[3]);
    if (argc >= 4 && !_wcsicmp(argv[1], L"run"))
        return run(parse_action(argv[2]), argv[3], true);
    if (argc >= 4 && !_wcsicmp(argv[1], L"run-noanswer"))
        return run(parse_action(argv[2]), argv[3], false);
    std::printf("usage: orosi_software_helper list | prepare <action> <name> | run <action> <name> | peruser-install\n");
    return 2;
}
