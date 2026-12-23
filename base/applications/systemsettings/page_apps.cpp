/*
 * PROJECT:     LiberNT Settings
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Apps pages: installed apps, default apps and startup apps
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "settings.h"
#include <algorithm>
#include <orosi/software.h>

#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define APPROVED_RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"
#define APPROVED_FOLDER_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder"

namespace sw = orosi::software;

static int SortOrder;

static HICON
AppIcon(const std::wstring &source)
{
    WCHAR path[MAX_PATH * 2];
    HICON icon = NULL;
    int index;

    if (source.empty())
        return NULL;
    ExpandEnvironmentStringsW(source.c_str(), path, _countof(path));
    PathUnquoteSpacesW(path);
    index = PathParseIconLocationW(path);
    PathUnquoteSpacesW(path);
    if (!path[0] || path[1] != L':')
        return NULL;
    if (ExtractIconExW(path, index, &icon, NULL, 1) != 1)
        icon = NULL;
    return icon;
}

static std::wstring
DateText(const std::chrono::sys_days &day)
{
    std::chrono::year_month_day date{day};
    SYSTEMTIME time = { };
    WCHAR text[64];

    time.wYear = (WORD)static_cast<int>(date.year());
    time.wMonth = (WORD)static_cast<unsigned>(date.month());
    time.wDay = (WORD)static_cast<unsigned>(date.day());
    if (!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &time, NULL, text, _countof(text), NULL))
        return std::wstring();
    return text;
}

static void
RunAction(SettingsHost *host, sw::ProgramId id, sw::Action action, std::wstring name)
{
    static bool busy;

    if (busy)
        return;
    busy = true;
    sw::ActionResult result = sw::execute({ id, action, host->Window(), true }, std::stop_token());
    busy = false;
    if (result.outcome == sw::Outcome::blocked || result.outcome == sw::Outcome::failed ||
        result.outcome == sw::Outcome::retryable)
    {
        std::wstring text = name + L"\n\n" + Str(IDS_APP_ACTION_FAILED);
        MessageBoxW(host->Window(), text.c_str(), Str(IDS_PAGE_INSTALLED).c_str(), MB_OK | MB_ICONWARNING);
    }
    if (result.outcome != sw::Outcome::cancelled)
        host->Refresh();
}

void
BuildApps(PageBuilder &page)
{
    page.Group();
    page.Navigate(Str(IDS_PAGE_INSTALLED), Str(IDS_INSTALLED_DESC), L"apps_list_20_regular", PageId::InstalledApps)
        .Keywords = Str(IDS_INSTALLED_KEYWORDS);
    page.Navigate(Str(IDS_PAGE_DEFAULT_APPS), Str(IDS_DEFAULT_APPS_DESC), L"apps_add_in_20_regular", PageId::DefaultApps);
    page.Navigate(Str(IDS_PAGE_STARTUP), Str(IDS_STARTUP_DESC), L"rocket_20_regular", PageId::Startup);
    page.Group(Str(IDS_RELATED));
    page.Link(Str(IDS_APP_STORE), Str(IDS_APP_STORE_DESC), L"arrow_download_20_regular", [](int) { Launch(L"rapps.exe"); });
}

void
BuildInstalledApps(PageBuilder &page)
{
    SettingsHost *host = page.Host;
    std::vector<std::wstring> orders;
    ULONGLONG total = 0;

    orders.push_back(Str(IDS_SORT_NAME));
    orders.push_back(Str(IDS_SORT_SIZE));
    orders.push_back(Str(IDS_SORT_DATE));
    page.Group();
    page.Choice(Str(IDS_SORT_BY), std::wstring(), L"arrow_sort_20_regular", orders, SortOrder,
                [](int index) { SortOrder = index; });
    if (page.Indexing)
        return;
    sw::Inventory inventory = sw::enumerate({}, std::stop_token());
    std::vector<sw::InstalledProgram> &apps = inventory.programs;
    std::sort(apps.begin(), apps.end(), [](const sw::InstalledProgram &a, const sw::InstalledProgram &b)
              {
                  if (SortOrder == 1 && a.estimated_bytes != b.estimated_bytes)
                      return a.estimated_bytes.value_or(0) > b.estimated_bytes.value_or(0);
                  if (SortOrder == 2 && a.installed_on != b.installed_on)
                      return a.installed_on > b.installed_on;
                  return lstrcmpiW(a.display_name.c_str(), b.display_name.c_str()) < 0;
              });
    for (size_t i = 0; i < apps.size(); i++)
        total += apps[i].estimated_bytes.value_or(0);
    page.Group(apps.size() == 1 ? Str(IDS_APP_FOUND) : Format(IDS_APPS_FOUND, (UINT)apps.size()));
    if (total)
        page.Groups.back().Title += L" \x00B7 " + Bytes(total);
    if (!inventory.problems.empty())
        page.Text(Str(IDS_APPS_PARTIAL));
    else if (apps.empty())
        page.Text(Str(IDS_NO_APPS));
    for (size_t i = 0; i < apps.size(); i++)
    {
        const sw::InstalledProgram &app = apps[i];
        std::wstring detail = app.publisher;
        std::vector<sw::Action> actions;
        if (!app.display_version.empty())
            detail += (detail.empty() ? L"" : L" \x00B7 ") + app.display_version;
        if (app.installed_on)
            detail += (detail.empty() ? L"" : L" \x00B7 ") + DateText(*app.installed_on);
        if (app.estimated_bytes)
            detail += (detail.empty() ? L"" : L" \x00B7 ") + Bytes(*app.estimated_bytes);
        if (app.can_modify)
            actions.push_back(sw::Action::modify);
        if (app.can_repair)
            actions.push_back(sw::Action::repair);
        if (app.can_uninstall)
            actions.push_back(sw::Action::uninstall);
        SettingRow &row = page.Button(app.display_name, detail, L"apps_20_regular", std::wstring(),
                                      [host, id = app.id, name = app.display_name, actions](int action)
                                      {
                                          if (action >= 0 && action < (int)actions.size())
                                              RunAction(host, id, actions[action], name);
                                      });
        for (size_t j = 0; j < actions.size(); j++)
            row.Actions.push_back(Str(actions[j] == sw::Action::modify ? IDS_MODIFY :
                                      actions[j] == sw::Action::repair ? IDS_REPAIR : IDS_UNINSTALL));
        row.Image = AppIcon(app.display_icon);
        row.Keywords = app.publisher;
    }
}

static const LPCWSTR DefaultTypes[] =
{
    L".htm", L".html", L".pdf", L".txt", L".jpg", L".png", L".gif", L".bmp", L".mp3", L".wav", L".mp4", L".avi",
    L".zip", L".7z", L".xml", L".json",
};

static const LPCWSTR DefaultProtocols[] = { L"http", L"https", L"mailto", L"ftp" };

static std::wstring
Association(LPCWSTR item, ASSOCSTR what, ASSOCF flags)
{
    WCHAR text[512];
    DWORD size = _countof(text);

    if (FAILED(AssocQueryStringW(flags, what, item, NULL, text, &size)))
        return std::wstring();
    return text;
}

static void
ChooseDefault(HWND owner, const std::wstring &extension)
{
    std::wstring file = L"file" + extension;
    OPENASINFO info = { file.c_str(), NULL, OAIF_ALLOW_REGISTRATION | OAIF_REGISTER_EXT | OAIF_FORCE_REGISTRATION };

    SHOpenWithDialog(owner, &info);
}

void
BuildDefaultApps(PageBuilder &page)
{
    SettingsHost *host = page.Host;

    page.Group();
    page.Button(Str(IDS_DEFAULT_BY_TYPE), Str(IDS_DEFAULT_BY_TYPE_DESC), L"apps_add_in_20_regular", Str(IDS_CHOOSE),
                [host](int)
                {
                    std::wstring extension;
                    if (!InputBox(host->Window(), Str(IDS_DEFAULT_BY_TYPE), Str(IDS_ENTER_EXTENSION), extension) ||
                        extension.empty())
                        return;
                    if (extension[0] != L'.')
                        extension.insert(extension.begin(), L'.');
                    ChooseDefault(host->Window(), extension);
                });
    page.Group(Str(IDS_FILE_TYPES));
    for (UINT i = 0; i < _countof(DefaultTypes); i++)
    {
        std::wstring extension = DefaultTypes[i];
        std::wstring app = page.Indexing ? std::wstring() : Association(DefaultTypes[i], ASSOCSTR_FRIENDLYAPPNAME, 0);
        std::wstring type = page.Indexing ? std::wstring() : Association(DefaultTypes[i], ASSOCSTR_FRIENDLYDOCNAME, 0);
        SettingRow &row = page.Navigate(extension, type, L"document_20_regular", PageId::None);
        row.Value = app.empty() ? Str(IDS_CHOOSE_DEFAULT) : app;
        row.Invoke = [host, extension](int) { ChooseDefault(host->Window(), extension); };
    }
    page.Group(Str(IDS_LINK_TYPES));
    for (UINT i = 0; i < _countof(DefaultProtocols); i++)
    {
        std::wstring app = page.Indexing ? std::wstring() :
                           Association(DefaultProtocols[i], ASSOCSTR_FRIENDLYAPPNAME, ASSOCF_IS_PROTOCOL);
        page.Info(DefaultProtocols[i], app.empty() ? Str(IDS_NONE) : app, L"globe_20_regular");
    }
}

struct StartupItem
{
    std::wstring Name;
    std::wstring Command;
    HKEY Root;
    bool Folder;
    bool Enabled;
};

static bool
StartupApproved(HKEY root, LPCWSTR key, const std::wstring &name)
{
    BYTE data[32];
    DWORD size = sizeof(data);

    if (RegGetValueW(root, key, name.c_str(), RRF_RT_REG_BINARY, NULL, data, &size) != ERROR_SUCCESS || size < 1)
        return true;
    return !(data[0] & 1);
}

static void
SetStartupApproved(HWND owner, const StartupItem &item, bool enabled)
{
    BYTE data[12] = { enabled ? (BYTE)2 : (BYTE)3 };
    FILETIME now;
    LSTATUS result;

    if (!enabled)
    {
        GetSystemTimeAsFileTime(&now);
        CopyMemory(&data[4], &now, sizeof(now));
    }
    result = RegSetKeyValueW(item.Root, item.Folder ? APPROVED_FOLDER_KEY : APPROVED_RUN_KEY, item.Name.c_str(),
                             REG_BINARY, data, sizeof(data));
    if (result != ERROR_SUCCESS)
        ShowError(owner, (DWORD)result);
}

static void
CollectRun(HKEY root, REGSAM view, std::vector<StartupItem> &items)
{
    HKEY key;
    WCHAR name[256], command[2048];

    if (RegOpenKeyExW(root, RUN_KEY, 0, KEY_READ | view, &key) != ERROR_SUCCESS)
        return;
    for (DWORD i = 0; ; i++)
    {
        DWORD nameLength = _countof(name), size = sizeof(command), type;
        StartupItem item;

        if (RegEnumValueW(key, i, name, &nameLength, NULL, &type, (BYTE *)command, &size) != ERROR_SUCCESS)
            break;
        if (type != REG_SZ && type != REG_EXPAND_SZ)
            continue;
        command[min(size / sizeof(WCHAR), (DWORD)_countof(command) - 1)] = UNICODE_NULL;
        item.Name = name;
        item.Command = command;
        item.Root = root;
        item.Folder = false;
        item.Enabled = StartupApproved(root, APPROVED_RUN_KEY, item.Name);
        items.push_back(item);
    }
    RegCloseKey(key);
}

static void
CollectFolder(int csidl, HKEY root, std::vector<StartupItem> &items)
{
    WCHAR folder[MAX_PATH];
    WIN32_FIND_DATAW data;
    HANDLE find;

    if (FAILED(SHGetFolderPathW(NULL, csidl, NULL, SHGFP_TYPE_CURRENT, folder)))
        return;
    find = FindFirstFileW((std::wstring(folder) + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return;
    do
    {
        StartupItem item;
        if (data.cFileName[0] == L'.' || (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)))
            continue;
        item.Name = data.cFileName;
        item.Command = std::wstring(folder) + L"\\" + data.cFileName;
        item.Root = root;
        item.Folder = true;
        item.Enabled = StartupApproved(root, APPROVED_FOLDER_KEY, item.Name);
        items.push_back(item);
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

void
BuildStartup(PageBuilder &page)
{
    SettingsHost *host = page.Host;
    std::vector<StartupItem> items;

    page.Group();
    page.Text(Str(IDS_STARTUP_INTRO));
    if (page.Indexing)
        return;
    CollectRun(HKEY_CURRENT_USER, 0, items);
    CollectRun(HKEY_LOCAL_MACHINE, 0, items);
    CollectFolder(CSIDL_STARTUP, HKEY_CURRENT_USER, items);
    CollectFolder(CSIDL_COMMON_STARTUP, HKEY_LOCAL_MACHINE, items);
    std::sort(items.begin(), items.end(), [](const StartupItem &a, const StartupItem &b)
              { return lstrcmpiW(a.Name.c_str(), b.Name.c_str()) < 0; });
    page.Group(Str(IDS_PAGE_STARTUP));
    if (items.empty())
        page.Text(Str(IDS_NO_STARTUP));
    for (size_t i = 0; i < items.size(); i++)
    {
        StartupItem item = items[i];
        SettingRow &row = page.Toggle(item.Folder ? std::wstring(PathFindFileNameW(item.Name.c_str())) : item.Name,
                                      item.Command, L"rocket_20_regular", item.Enabled,
                                      [host, item](int on) { SetStartupApproved(host->Window(), item, on != 0); });
        row.Enabled = item.Root == HKEY_CURRENT_USER || IsAdmin();
    }
}
