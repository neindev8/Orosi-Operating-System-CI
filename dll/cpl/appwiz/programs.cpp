/*
 * PROJECT:     Orosi Programs and Features
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Installed programs page: list, sort, search, uninstall, change and repair
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <orosi/software.h>

#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <windowsx.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "resource.h"

namespace sw = orosi::software;

extern "C" HINSTANCE hApplet;

namespace {

constexpr wchar_t window_class[] = L"OrosiProgramsAndFeatures";
constexpr UINT WM_INVENTORY = WM_APP + 1;
constexpr UINT WM_PF_HOME = WM_APP + 2;
constexpr int column_count = 5;

enum : int
{
    ctl_home = 100,
    ctl_updates,
    ctl_features,
    ctl_heading,
    ctl_text,
    ctl_problem,
    ctl_organize,
    ctl_uninstall,
    ctl_change,
    ctl_repair,
    ctl_search,
    ctl_view,
    ctl_list,
    ctl_icon,
    ctl_title,
    ctl_details
};

enum : int
{
    cmd_details_pane = 200,
    cmd_left_pane,
    cmd_close,
    cmd_refresh,
    cmd_view_large,
    cmd_view_small,
    cmd_view_list,
    cmd_view_details
};

struct Row
{
    sw::InstalledProgram program;
    int icon;
};

struct Page
{
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    HWND list = nullptr;
    HWND focus = nullptr;
    HFONT font = nullptr, bold = nullptr, big = nullptr;
    HIMAGELIST small_icons = nullptr, large_icons = nullptr;
    HICON detail_icon = nullptr;
    HANDLE worker = nullptr;
    std::stop_source stop;
    std::vector<Row> rows;
    int dpi = 96;
    int sort_column = 0;
    bool ascending = true;
    bool details_pane = true;
    bool left_pane = true;
    bool busy = false;
    bool loading = false;
    bool problems = false;
    bool refresh_again = false;
    bool destroyed = false;
    int depth = 0;
    IShellBrowser* browser = nullptr; /* set when the page is a view of an Explorer window */
    Page() = default;
    Page(const Page&) = delete;
    ~Page()
    {
        if (small_icons)
            ImageList_Destroy(small_icons);
        if (large_icons)
            ImageList_Destroy(large_icons);
        if (detail_icon)
            DestroyIcon(detail_icon);
        DeleteObject(font);
        DeleteObject(bold);
        DeleteObject(big);
        if (browser)
            browser->Release();
    }

    int scale(int value) const { return MulDiv(value, dpi, 96); }
    HWND item(int id) const { return GetDlgItem(window, id); }
};

struct LoadRequest
{
    HWND window;
    std::stop_token stop;
};

std::wstring text(const Page& page, UINT id)
{
    const wchar_t* data = nullptr;
    int length = LoadStringW(page.instance, id, reinterpret_cast<LPWSTR>(&data), 0);
    return length > 0 ? std::wstring(data, length) : std::wstring();
}

std::wstring replace(std::wstring format, const wchar_t* token, const std::wstring& value)
{
    size_t at = format.find(token);
    if (at != std::wstring::npos)
        format.replace(at, wcslen(token), value);
    return format;
}

std::wstring date_text(const sw::InstalledProgram& p)
{
    if (!p.installed_on)
        return {};
    std::chrono::year_month_day date{*p.installed_on};
    SYSTEMTIME time{};
    time.wYear = static_cast<WORD>(static_cast<int>(date.year()));
    time.wMonth = static_cast<WORD>(static_cast<unsigned>(date.month()));
    time.wDay = static_cast<WORD>(static_cast<unsigned>(date.day()));
    wchar_t buffer[64];
    if (!GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &time, nullptr, buffer, ARRAYSIZE(buffer)))
        return {};
    return buffer;
}

std::wstring size_text(std::uint64_t bytes)
{
    wchar_t buffer[64];
    if (!StrFormatByteSizeW(static_cast<LONGLONG>(bytes), buffer, ARRAYSIZE(buffer)))
        return {};
    return buffer;
}

std::wstring cell_text(const sw::InstalledProgram& p, int column)
{
    switch (column)
    {
    case 0: return p.display_name;
    case 1: return p.publisher;
    case 2: return date_text(p);
    case 3: return p.estimated_bytes ? size_text(*p.estimated_bytes) : std::wstring();
    default: return p.display_version;
    }
}

int compare_text(const std::wstring& a, const std::wstring& b)
{
    int r = CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, a.c_str(), -1, b.c_str(), -1);
    return r ? r - CSTR_EQUAL : 0;
}

template <typename T> int compare_optional(const std::optional<T>& a, const std::optional<T>& b)
{
    if (a.has_value() != b.has_value())
        return a.has_value() ? 1 : -1;
    if (!a || *a == *b)
        return 0;
    return *a < *b ? -1 : 1;
}

int CALLBACK compare_rows(LPARAM first, LPARAM second, LPARAM data)
{
    Page& page = *reinterpret_cast<Page*>(data);
    const sw::InstalledProgram& a = page.rows[first].program;
    const sw::InstalledProgram& b = page.rows[second].program;
    int r = 0;
    switch (page.sort_column)
    {
    case 0: r = compare_text(a.display_name, b.display_name); break;
    case 1: r = compare_text(a.publisher, b.publisher); break;
    case 2: r = compare_optional(a.installed_on, b.installed_on); break;
    case 3: r = compare_optional(a.estimated_bytes, b.estimated_bytes); break;
    case 4:
    {
        sw::VersionOrder order = sw::compare_versions(a.display_version, b.display_version, sw::VersionScheme::natural_text);
        r = order == sw::VersionOrder::less ? -1 : order == sw::VersionOrder::greater ? 1 : 0;
        break;
    }
    }
    if (!r)
        r = compare_text(a.display_name, b.display_name);
    return page.ascending ? r : -r;
}

HICON load_program_icon(const sw::InstalledProgram& p, bool large)
{
    std::wstring path = p.display_icon;
    if (path.empty() || path.size() >= MAX_PATH)
        return nullptr;
    wchar_t buffer[MAX_PATH];
    lstrcpynW(buffer, path.c_str(), ARRAYSIZE(buffer));
    int index = PathParseIconLocationW(buffer);
    PathUnquoteSpacesW(buffer);
    if (!buffer[0] || buffer[1] != L':')
        return nullptr;
    wchar_t root[] = {buffer[0], L':', L'\\', 0};
    UINT type = GetDriveTypeW(root);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE)
        return nullptr;
    HICON big = nullptr, little = nullptr;
    ExtractIconExW(buffer, index, large ? &big : nullptr, large ? nullptr : &little, 1);
    return large ? big : little;
}

void add_icons(Page& page, Row& row)
{
    HICON fallback = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    HICON little = load_program_icon(row.program, false);
    HICON big = load_program_icon(row.program, true);
    row.icon = ImageList_AddIcon(page.small_icons, little ? little : fallback);
    ImageList_AddIcon(page.large_icons, big ? big : little ? little : fallback);
    if (little)
        DestroyIcon(little);
    if (big)
        DestroyIcon(big);
}

int selected_row(const Page& page)
{
    int index = ListView_GetNextItem(page.list, -1, LVNI_SELECTED);
    if (index < 0)
        return -1;
    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = index;
    if (!ListView_GetItem(page.list, &item))
        return -1;
    return static_cast<int>(item.lParam);
}

std::wstring lower(std::wstring value)
{
    if (!value.empty())
        CharLowerBuffW(value.data(), static_cast<DWORD>(value.size()));
    return value;
}

std::wstring link_markup(const std::wstring& label, const std::wstring& url)
{
    if (url.empty())
        return {};
    std::wstring safe = url.substr(0, 200);
    for (wchar_t& c : safe)
        if (c == L'<' || c == L'>' || c == L'&' || c == L'\r' || c == L'\n')
            c = L' ';
    bool web = !_wcsnicmp(url.c_str(), L"http://", 7) || !_wcsnicmp(url.c_str(), L"https://", 8);
    return label + L" " + (web ? L"<a>" + safe + L"</a>" : safe);
}

struct Details
{
    std::vector<std::wstring> lines;
    std::vector<std::wstring> urls;
};

void show_details(Page& page)
{
    int row = selected_row(page);
    bool is_row = row >= 0;
    std::wstring title, body;
    std::vector<std::wstring> urls;
    HICON icon = nullptr;

    if (is_row)
    {
        const sw::InstalledProgram& p = page.rows[row].program;
        title = p.display_name;
        if (!p.publisher.empty())
            title += L"    " + p.publisher;
        std::vector<std::wstring> parts;
        if (!p.display_version.empty())
            parts.push_back(text(page, IDS_PF_PRODUCT_VERSION) + L" " + p.display_version);
        if (p.estimated_bytes)
            parts.push_back(text(page, IDS_PF_SIZE_LABEL) + L" " + size_text(*p.estimated_bytes));
        if (!p.help_telephone.empty())
            parts.push_back(text(page, IDS_PF_PHONE) + L" " + p.help_telephone);
        for (size_t i = 0; i < parts.size(); i++)
            body += (i ? L"      " : L"") + parts[i];
        body += L"\n";
        const std::pair<UINT, const std::wstring*> links[] = {
            {IDS_PF_HELP_LINK, &p.help_link}, {IDS_PF_SUPPORT_LINK, &p.about_url}, {IDS_PF_UPDATE_LINK, &p.update_url}};
        for (const auto& link : links)
        {
            std::wstring markup = link_markup(text(page, link.first), *link.second);
            if (markup.empty())
                continue;
            if (markup.find(L"<a>") != std::wstring::npos)
                urls.push_back(*link.second);
            body += markup + L"      ";
        }
        icon = ImageList_GetIcon(page.large_icons, page.rows[row].icon, ILD_NORMAL);
    }
    else
    {
        title = text(page, IDS_PF_INSTALLED_TITLE);
        std::uint64_t total = 0;
        for (const Row& r : page.rows)
            total += r.program.estimated_bytes.value_or(0);
        if (page.loading && page.rows.empty())
            body = text(page, IDS_PF_LOADING);
        else
        {
            body = replace(text(page, IDS_PF_COUNT), L"%1", std::to_wstring(page.rows.size()));
            if (total)
                body += L"      " + text(page, IDS_PF_TOTAL_SIZE) + L" " + size_text(total);
        }
    }

    SetWindowTextW(page.item(ctl_title), title.c_str());
    HWND details = page.item(ctl_details);
    SetWindowTextW(details, body.c_str());
    auto* stored = reinterpret_cast<std::vector<std::wstring>*>(GetWindowLongPtrW(details, GWLP_USERDATA));
    delete stored;
    SetWindowLongPtrW(details, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(new std::vector<std::wstring>(std::move(urls))));
    SendDlgItemMessageW(page.window, ctl_icon, STM_SETICON, reinterpret_cast<WPARAM>(icon), 0);
    if (page.detail_icon)
        DestroyIcon(page.detail_icon);
    page.detail_icon = icon;
}

void layout(Page& page);

void update_commands(Page& page)
{
    int row = selected_row(page);
    const sw::InstalledProgram* p = row >= 0 ? &page.rows[row].program : nullptr;
    const std::pair<int, bool> buttons[] = {
        {ctl_uninstall, p && p->can_uninstall}, {ctl_change, p && p->can_modify}, {ctl_repair, p && p->can_repair}};
    for (const auto& button : buttons)
    {
        ShowWindow(page.item(button.first), button.second ? SW_SHOWNA : SW_HIDE);
        EnableWindow(page.item(button.first), button.second && !page.busy);
    }
    layout(page);
}

void fill_list(Page& page)
{
    wchar_t query[128];
    GetWindowTextW(page.item(ctl_search), query, ARRAYSIZE(query));
    std::wstring wanted = lower(query);

    int previous = selected_row(page);
    SendMessageW(page.list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(page.list);
    int shown = 0;
    for (size_t i = 0; i < page.rows.size(); i++)
    {
        const sw::InstalledProgram& p = page.rows[i].program;
        if (!wanted.empty() && lower(p.display_name).find(wanted) == std::wstring::npos &&
            lower(p.publisher).find(wanted) == std::wstring::npos &&
            lower(p.display_version).find(wanted) == std::wstring::npos)
            continue;
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
        item.iItem = shown++;
        item.pszText = const_cast<LPWSTR>(p.display_name.c_str());
        item.iImage = page.rows[i].icon;
        item.lParam = static_cast<LPARAM>(i);
        int index = ListView_InsertItem(page.list, &item);
        for (int column = 1; column < column_count; column++)
        {
            std::wstring value = cell_text(p, column);
            ListView_SetItemText(page.list, index, column, const_cast<LPWSTR>(value.c_str()));
        }
    }
    ListView_SortItems(page.list, compare_rows, reinterpret_cast<LPARAM>(&page));
    if (previous >= 0)
    {
        LVFINDINFOW find{};
        find.flags = LVFI_PARAM;
        find.lParam = previous;
        int index = ListView_FindItem(page.list, -1, &find);
        if (index >= 0)
            ListView_SetItemState(page.list, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    SendMessageW(page.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(page.list, nullptr, TRUE);
}

void sort_arrow(Page& page)
{
    HWND header = ListView_GetHeader(page.list);
    for (int column = 0; column < column_count; column++)
    {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        Header_GetItem(header, column, &item);
        item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (column == page.sort_column)
            item.fmt |= page.ascending ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, column, &item);
    }
}

DWORD WINAPI load_thread(void* parameter)
{
    std::unique_ptr<LoadRequest> request(static_cast<LoadRequest*>(parameter));
    auto inventory = std::make_unique<sw::Inventory>();
    try
    {
        *inventory = sw::enumerate({}, request->stop);
    }
    catch (...)
    {
        inventory->problems.push_back({sw::Source::arp_registry, sw::make_error_code(sw::errc::source_unavailable), {}});
    }
    if (!request->stop.stop_requested() && PostMessageW(request->window, WM_INVENTORY, 0, reinterpret_cast<LPARAM>(inventory.get())))
        inventory.release();
    return 0;
}

void refresh(Page& page)
{
    if (page.stop.stop_requested())
        return;
    if (page.loading)
    {
        page.refresh_again = true;
        return;
    }
    if (page.worker)
    {
        CloseHandle(page.worker);
        page.worker = nullptr;
    }
    auto request = std::make_unique<LoadRequest>(LoadRequest{page.window, page.stop.get_token()});
    page.worker = CreateThread(nullptr, 0, load_thread, request.get(), 0, nullptr);
    if (page.worker)
    {
        request.release();
        page.loading = true;
    }
    show_details(page);
}

void apply_inventory(Page& page, sw::Inventory& inventory)
{
    int previous = selected_row(page);
    sw::ProgramId previous_id{};
    if (previous >= 0)
        previous_id = page.rows[previous].program.id;

    ListView_DeleteAllItems(page.list);
    ImageList_RemoveAll(page.small_icons);
    ImageList_RemoveAll(page.large_icons);
    page.rows.clear();
    for (sw::InstalledProgram& program : inventory.programs)
    {
        Row row{std::move(program), 0};
        add_icons(page, row);
        page.rows.push_back(std::move(row));
    }
    page.problems = !inventory.problems.empty();
    page.loading = false;
    fill_list(page);
    if (previous >= 0)
    {
        for (int i = 0; i < ListView_GetItemCount(page.list); i++)
        {
            LVITEMW item{};
            item.mask = LVIF_PARAM;
            item.iItem = i;
            if (ListView_GetItem(page.list, &item) && page.rows[item.lParam].program.id.observation_token == previous_id.observation_token)
                ListView_SetItemState(page.list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
    update_commands(page);
    show_details(page);
    if (page.refresh_again)
    {
        page.refresh_again = false;
        refresh(page);
    }
}

UINT failure_text(const sw::ActionResult& result)
{
    if (result.error == sw::errc::untrusted_command)
        return IDS_PF_ERR_UNTRUSTED;
    if (result.error == sw::errc::installer_busy)
        return IDS_PF_ERR_BUSY;
    if (result.error == sw::errc::not_found || result.error == sw::errc::stale_identity)
        return IDS_PF_ERR_GONE;
    if (result.error == sw::errc::invalid_registration || result.error == sw::errc::unsupported_action)
        return IDS_PF_ERR_REGISTRATION;
    return IDS_PF_ERR_FAILED;
}

void run_action(Page& page, sw::Action action)
{
    int row = selected_row(page);
    if (row < 0 || page.busy)
        return;
    const sw::InstalledProgram program = page.rows[row].program;
    if ((action == sw::Action::uninstall && !program.can_uninstall) ||
        (action == sw::Action::modify && !program.can_modify) || (action == sw::Action::repair && !program.can_repair))
        return;

    page.busy = true;
    update_commands(page);
    sw::ActionResult result{};
    try
    {
        result = sw::execute({program.id, action, page.window, true}, std::stop_token{});
    }
    catch (...)
    {
        result.outcome = sw::Outcome::failed;
    }
    page.busy = false;

    std::wstring title = text(page, IDS_PF_TITLE);
    if (result.outcome == sw::Outcome::elevation_denied)
    {
        const UINT reason = result.error == sw::errc::elevation_cancelled ? IDS_PF_ERR_PROMPT_CLOSED : IDS_PF_ERR_DENIED;
        MessageBoxW(page.window, (program.display_name + L"\n\n" + text(page, reason)).c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
    }
    else if (result.outcome == sw::Outcome::blocked || result.outcome == sw::Outcome::failed || result.outcome == sw::Outcome::retryable)
    {
        std::wstring message = program.display_name + L"\n\n" + text(page, failure_text(result));
        if (result.native_exit_code)
            message += L"\n\n" + replace(text(page, IDS_PF_EXIT_CODE), L"%1", std::to_wstring(*result.native_exit_code));
        MessageBoxW(page.window, message.c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
    }
    else if (result.reboot == sw::Reboot::required)
    {
        MessageBoxW(page.window, text(page, IDS_PF_REBOOT).c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
    }
    update_commands(page);
    if (result.outcome != sw::Outcome::cancelled)
        refresh(page);
}

HWND create(Page& page, const wchar_t* type, const std::wstring& caption, DWORD style, int id, DWORD extended = 0)
{
    HWND control = CreateWindowExW(extended, type, caption.c_str(), WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, page.window,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), page.instance, nullptr);
    if (control)
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(page.font), FALSE);
    return control;
}

int text_width(const Page& page, HWND control, HFONT font)
{
    wchar_t caption[256];
    GetWindowTextW(control, caption, ARRAYSIZE(caption));
    HDC dc = GetDC(control);
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, caption, lstrlenW(caption), &size);
    SelectObject(dc, old);
    ReleaseDC(control, dc);
    return size.cx;
}

void place(const Page& page, int id, int x, int y, int width, int height)
{
    SetWindowPos(page.item(id), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void layout(Page& page)
{
    if (!page.list)
        return;
    RECT client{};
    GetClientRect(page.window, &client);
    int width = client.right, height = client.bottom;
    int s8 = page.scale(8), line = page.scale(20), button = page.scale(28);

    int left = 0;
    if (page.left_pane)
    {
        left = page.scale(210);
        int y = page.scale(20);
        for (int id : {ctl_home, ctl_updates, ctl_features})
        {
            place(page, id, page.scale(16), y, left - page.scale(24), 2 * line);
            y += 2 * line + s8;
        }
    }
    for (int id : {ctl_home, ctl_updates, ctl_features})
        ShowWindow(page.item(id), page.left_pane ? SW_SHOWNA : SW_HIDE);

    int x = left + page.scale(20), inner = std::max(width - x - page.scale(12), page.scale(200));
    int y = page.scale(20);
    place(page, ctl_heading, x, y, inner, page.scale(28));
    y += page.scale(36);
    place(page, ctl_text, x, y, inner, 2 * line);
    y += 2 * line + s8;
    ShowWindow(page.item(ctl_problem), page.problems ? SW_SHOWNA : SW_HIDE);
    if (page.problems)
    {
        place(page, ctl_problem, x, y, inner, line);
        y += line + s8;
    }

    int bx = x;
    for (int id : {ctl_organize, ctl_uninstall, ctl_change, ctl_repair})
    {
        if (!(GetWindowLongW(page.item(id), GWL_STYLE) & WS_VISIBLE))
            continue;
        int w = text_width(page, page.item(id), page.font) + page.scale(28);
        place(page, id, bx, y, w, button);
        bx += w + page.scale(4);
    }
    int view_width = text_width(page, page.item(ctl_view), page.font) + page.scale(28);
    int search_width = std::min(page.scale(220), std::max(width - bx - view_width - page.scale(24), page.scale(80)));
    place(page, ctl_view, width - view_width - s8, y, view_width, button);
    place(page, ctl_search, width - view_width - search_width - 2 * s8, y + page.scale(2), search_width, page.scale(24));
    y += button + s8;

    int pane = page.details_pane ? page.scale(84) : 0;
    place(page, ctl_list, left, y, width - left, std::max(height - y - pane, page.scale(60)));
    for (int id : {ctl_icon, ctl_title, ctl_details})
        ShowWindow(page.item(id), page.details_pane ? SW_SHOWNA : SW_HIDE);
    if (page.details_pane)
    {
        int top = height - pane + page.scale(10);
        place(page, ctl_icon, left + page.scale(16), top + page.scale(8), page.scale(32), page.scale(32));
        int tx = left + page.scale(64), tw = std::max(width - tx - s8, page.scale(100));
        place(page, ctl_title, tx, top, tw, line);
        place(page, ctl_details, tx, top + line + page.scale(2), tw, pane - line - page.scale(14));
    }
    InvalidateRect(page.window, nullptr, TRUE);
}

void add_columns(Page& page)
{
    const UINT names[column_count] = {IDS_PF_COL_NAME, IDS_PF_COL_PUBLISHER, IDS_PF_COL_DATE, IDS_PF_COL_SIZE, IDS_PF_COL_VERSION};
    const int widths[column_count] = {260, 180, 100, 80, 110};
    for (int i = 0; i < column_count; i++)
    {
        std::wstring name = text(page, names[i]);
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        column.fmt = i == 3 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        column.cx = page.scale(widths[i]);
        column.pszText = name.data();
        ListView_InsertColumn(page.list, i, &column);
    }
}

void create_controls(Page& page)
{
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
    LOGFONTW face = metrics.lfMessageFont;
    page.font = CreateFontIndirectW(&face);
    face.lfWeight = FW_SEMIBOLD;
    page.bold = CreateFontIndirectW(&face);
    face.lfWeight = FW_NORMAL;
    face.lfHeight = MulDiv(face.lfHeight, 4, 3);
    page.big = CreateFontIndirectW(&face);

    wchar_t path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, ARRAYSIZE(path));
    bool features = length && length < MAX_PATH - 24 && PathAppendW(path, L"OptionalFeatures.exe") &&
                    GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;

    create(page, WC_LINK, L"<a>" + text(page, IDS_PF_HOME) + L"</a>", WS_TABSTOP, ctl_home);
    create(page, L"STATIC", text(page, IDS_PF_UPDATES), WS_DISABLED, ctl_updates);
    create(page, features ? WC_LINK : L"STATIC",
           features ? L"<a>" + text(page, IDS_PF_FEATURES) + L"</a>" : text(page, IDS_PF_FEATURES),
           features ? WS_TABSTOP : WS_DISABLED, ctl_features);
    create(page, L"STATIC", text(page, IDS_PF_HEADING), SS_NOPREFIX, ctl_heading);
    SendDlgItemMessageW(page.window, ctl_heading, WM_SETFONT, reinterpret_cast<WPARAM>(page.big), FALSE);
    create(page, L"STATIC", text(page, IDS_PF_INSTRUCTION), SS_NOPREFIX, ctl_text);
    create(page, L"STATIC", text(page, IDS_PF_PARTIAL), SS_NOPREFIX, ctl_problem);

    create(page, L"BUTTON", text(page, IDS_PF_ORGANIZE) + L" \u25BE", WS_TABSTOP | BS_PUSHBUTTON, ctl_organize);
    create(page, L"BUTTON", text(page, IDS_PF_UNINSTALL), WS_TABSTOP | BS_PUSHBUTTON, ctl_uninstall);
    create(page, L"BUTTON", text(page, IDS_PF_CHANGE), WS_TABSTOP | BS_PUSHBUTTON, ctl_change);
    create(page, L"BUTTON", text(page, IDS_PF_REPAIR), WS_TABSTOP | BS_PUSHBUTTON, ctl_repair);
    create(page, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, ctl_search, WS_EX_CLIENTEDGE);
    std::wstring cue = text(page, IDS_PF_SEARCH);
    SendDlgItemMessageW(page.window, ctl_search, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(cue.c_str()));
    SendDlgItemMessageW(page.window, ctl_search, EM_SETLIMITTEXT, 100, 0);
    create(page, L"BUTTON", text(page, IDS_PF_VIEW) + L" \u25BE", WS_TABSTOP | BS_PUSHBUTTON, ctl_view);

    page.list = create(page, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
                       ctl_list);
    ListView_SetExtendedListViewStyle(page.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP |
                                                 LVS_EX_LABELTIP);
    page.small_icons = ImageList_Create(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), ILC_COLOR32 | ILC_MASK, 32, 32);
    page.large_icons = ImageList_Create(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), ILC_COLOR32 | ILC_MASK, 32, 32);
    ListView_SetImageList(page.list, page.small_icons, LVSIL_SMALL);
    ListView_SetImageList(page.list, page.large_icons, LVSIL_NORMAL);
    add_columns(page);
    sort_arrow(page);

    create(page, L"STATIC", L"", SS_ICON | SS_REALSIZEIMAGE, ctl_icon);
    create(page, L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, ctl_title);
    SendDlgItemMessageW(page.window, ctl_title, WM_SETFONT, reinterpret_cast<WPARAM>(page.bold), FALSE);
    create(page, WC_LINK, L"", WS_TABSTOP, ctl_details);
}

void popup(Page& page, int anchor, HMENU menu)
{
    RECT rect{};
    GetWindowRect(page.item(anchor), &rect);
    int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, rect.left, rect.bottom, 0, page.window, nullptr);
    DestroyMenu(menu);
    if (command)
        SendMessageW(page.window, WM_COMMAND, command, 0);
}

void append(Page& page, HMENU menu, int command, UINT string, bool checked = false)
{
    AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), command, text(page, string).c_str());
}

void organize_menu(Page& page)
{
    HMENU menu = CreatePopupMenu();
    HMENU panes = CreatePopupMenu();
    append(page, panes, cmd_details_pane, IDS_PF_DETAILS_PANE, page.details_pane);
    append(page, panes, cmd_left_pane, IDS_PF_LEFT_PANE, page.left_pane);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(panes), text(page, IDS_PF_LAYOUT).c_str());
    append(page, menu, cmd_refresh, IDS_PF_REFRESH);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    append(page, menu, cmd_close, IDS_PF_CLOSE);
    popup(page, ctl_organize, menu);
}

void set_view(Page& page, int command)
{
    DWORD view = command == cmd_view_large ? LV_VIEW_ICON : command == cmd_view_small ? LV_VIEW_SMALLICON :
                 command == cmd_view_list ? LV_VIEW_LIST : LV_VIEW_DETAILS;
    ListView_SetView(page.list, view);
    if (view == LV_VIEW_ICON || view == LV_VIEW_SMALLICON)
        ListView_Arrange(page.list, LVA_DEFAULT);
}

void view_menu(Page& page)
{
    HMENU menu = CreatePopupMenu();
    DWORD view = ListView_GetView(page.list);
    append(page, menu, cmd_view_large, IDS_PF_VIEW_LARGE, view == LV_VIEW_ICON);
    append(page, menu, cmd_view_small, IDS_PF_VIEW_SMALL, view == LV_VIEW_SMALLICON);
    append(page, menu, cmd_view_list, IDS_PF_VIEW_LIST, view == LV_VIEW_LIST);
    append(page, menu, cmd_view_details, IDS_PF_VIEW_DETAILS, view == LV_VIEW_DETAILS);
    popup(page, ctl_view, menu);
}

void context_menu(Page& page, LPARAM position)
{
    int row = selected_row(page);
    if (row < 0)
        return;
    const sw::InstalledProgram& p = page.rows[row].program;
    HMENU menu = CreatePopupMenu();
    if (p.can_uninstall)
        append(page, menu, ctl_uninstall, IDS_PF_UNINSTALL);
    if (p.can_modify)
        append(page, menu, ctl_change, IDS_PF_CHANGE);
    if (p.can_repair)
        append(page, menu, ctl_repair, IDS_PF_REPAIR);
    POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (point.x == -1 && point.y == -1)
    {
        RECT rect{};
        ListView_GetItemRect(page.list, ListView_GetNextItem(page.list, -1, LVNI_SELECTED), &rect, LVIR_LABEL);
        point = {rect.left, rect.bottom};
        ClientToScreen(page.list, &point);
    }
    int command = GetMenuItemCount(menu) && !page.busy
                      ? TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, page.window, nullptr)
                      : 0;
    DestroyMenu(menu);
    if (command)
        SendMessageW(page.window, WM_COMMAND, command, 0);
}

void on_command(Page& page, int id, int code)
{
    switch (id)
    {
    case ctl_organize: organize_menu(page); break;
    case ctl_view: view_menu(page); break;
    case ctl_uninstall: run_action(page, sw::Action::uninstall); break;
    case ctl_change: run_action(page, sw::Action::modify); break;
    case ctl_repair: run_action(page, sw::Action::repair); break;
    case ctl_search:
        if (code == EN_CHANGE)
        {
            fill_list(page);
            update_commands(page);
            show_details(page);
        }
        break;
    case cmd_details_pane: page.details_pane = !page.details_pane; layout(page); break;
    case cmd_left_pane: page.left_pane = !page.left_pane; layout(page); break;
    case cmd_refresh: refresh(page); break;
    case cmd_close: PostMessageW(GetAncestor(page.window, GA_ROOT), WM_CLOSE, 0, 0); break;
    case IDCANCEL: SetDlgItemTextW(page.window, ctl_search, L""); break;
    case cmd_view_large:
    case cmd_view_small:
    case cmd_view_list:
    case cmd_view_details: set_view(page, id); break;
    }
}

LRESULT on_notify(Page& page, NMHDR* header)
{
    if (header->idFrom == ctl_list)
    {
        if (header->code == LVN_ITEMCHANGED)
        {
            auto* change = reinterpret_cast<NMLISTVIEW*>(header);
            if ((change->uChanged & LVIF_STATE) && ((change->uOldState ^ change->uNewState) & LVIS_SELECTED))
            {
                update_commands(page);
                show_details(page);
            }
        }
        else if (header->code == LVN_COLUMNCLICK)
        {
            int column = reinterpret_cast<NMLISTVIEW*>(header)->iSubItem;
            page.ascending = column == page.sort_column ? !page.ascending : true;
            page.sort_column = column;
            ListView_SortItems(page.list, compare_rows, reinterpret_cast<LPARAM>(&page));
            sort_arrow(page);
        }
        else if (header->code == NM_DBLCLK || header->code == NM_RETURN)
        {
            run_action(page, sw::Action::uninstall);
        }
        else if (header->code == LVN_KEYDOWN && reinterpret_cast<NMLVKEYDOWN*>(header)->wVKey == VK_DELETE)
        {
            run_action(page, sw::Action::uninstall);
        }
    }
    else if (header->code == NM_CLICK || header->code == NM_RETURN)
    {
        if (header->idFrom == ctl_home)
        {
            /* Posted: browsing destroys this view and with it the link being handled */
            if (page.browser)
                PostMessageW(page.window, WM_PF_HOME, 0, 0);
            else
                ShellExecuteW(page.window, nullptr, L"control.exe", nullptr, nullptr, SW_SHOWNORMAL);
        }
        else if (header->idFrom == ctl_features)
            ShellExecuteW(page.window, nullptr, L"OptionalFeatures.exe", nullptr, nullptr, SW_SHOWNORMAL);
        else if (header->idFrom == ctl_details)
        {
            auto* urls = reinterpret_cast<std::vector<std::wstring>*>(GetWindowLongPtrW(header->hwndFrom, GWLP_USERDATA));
            int index = reinterpret_cast<NMLINK*>(header)->item.iLink;
            if (urls && index >= 0 && index < static_cast<int>(urls->size()))
                ShellExecuteW(page.window, L"open", (*urls)[index].c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    return 0;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    Page* page = reinterpret_cast<Page*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        page = static_cast<Page*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        page->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(page));
    }
    if (!page)
        return DefWindowProcW(window, message, wparam, lparam);

    switch (message)
    {
    case WM_CREATE: create_controls(*page); return 0;
    case WM_SIZE: layout(*page); return 0;
    case WM_GETMINMAXINFO:
    {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize = {page->scale(640), page->scale(400)};
        return 0;
    }
    case WM_COMMAND: on_command(*page, LOWORD(wparam), HIWORD(wparam)); return 0;
    case WM_NOTIFY: return on_notify(*page, reinterpret_cast<NMHDR*>(lparam));
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wparam) == page->list)
            context_menu(*page, lparam);
        return 0;
    case WM_CTLCOLORSTATIC:
    {
        HDC dc = reinterpret_cast<HDC>(wparam);
        SetBkMode(dc, TRANSPARENT);
        if (GetDlgCtrlID(reinterpret_cast<HWND>(lparam)) == ctl_heading)
            SetTextColor(dc, GetSysColor(COLOR_HOTLIGHT));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE)
            page->focus = GetFocus();
        else if (page->focus)
            SetFocus(page->focus);
        return 0;
    case WM_INVENTORY:
    {
        std::unique_ptr<sw::Inventory> inventory(reinterpret_cast<sw::Inventory*>(lparam));
        apply_inventory(*page, *inventory);
        return 0;
    }
    case WM_CLOSE:
        if (!page->busy)
            DestroyWindow(window);
        return 0;
    case WM_DESTROY:
    {
        page->stop.request_stop();
        if (page->worker)
        {
            WaitForSingleObject(page->worker, INFINITE);
            CloseHandle(page->worker);
            page->worker = nullptr;
        }
        MSG pending;
        while (PeekMessageW(&pending, window, WM_INVENTORY, WM_INVENTORY, PM_REMOVE))
            delete reinterpret_cast<sw::Inventory*>(pending.lParam);
        delete reinterpret_cast<std::vector<std::wstring>*>(GetWindowLongPtrW(page->item(ctl_details), GWLP_USERDATA));
        return 0;
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

constexpr wchar_t view_class[] = L"OrosiProgramsAndFeaturesView";
constexpr UINT WM_PF_EDITKEY = WM_APP + 3;

/* The keys both hosts share; true when the message is used up */
bool page_key(Page& page, MSG& message)
{
    if (message.message == WM_KEYDOWN && (message.hwnd == page.window || IsChild(page.window, message.hwnd)))
    {
        if (message.wParam == VK_F5)
        {
            refresh(page);
            return true;
        }
        if (message.wParam == VK_F3 || (message.wParam == 'F' && GetKeyState(VK_CONTROL) < 0))
        {
            SetFocus(page.item(ctl_search));
            return true;
        }
        if (message.wParam == VK_RETURN && message.hwnd == page.list)
        {
            run_action(page, sw::Action::uninstall);
            return true;
        }
    }
    return false;
}

/* The browser can destroy the view while an uninstaller or a message box pumps
   messages, so the page is freed only when no handler of it is on the stack */
LRESULT CALLBACK view_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    Page* page = reinterpret_cast<Page*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
        page = static_cast<Page*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
    if (!page)
        return DefWindowProcW(window, message, wparam, lparam);

    ++page->depth;
    LRESULT result = 0;
    if (message == WM_PF_EDITKEY)
    {
        if (wparam == VK_F5)
            refresh(*page);
        else if (wparam == VK_ESCAPE)
            SetDlgItemTextW(window, ctl_search, L"");
        else if (wparam == VK_TAB)
            SetFocus(GetNextDlgTabItem(window, page->item(ctl_search), GetKeyState(VK_SHIFT) < 0));
    }
    else if (message == WM_PF_HOME)
    {
        PIDLIST_ABSOLUTE pidl = nullptr;
        IShellBrowser* browser = page->browser;
        if (browser && SUCCEEDED(SHGetSpecialFolderLocation(window, CSIDL_CONTROLS, &pidl)))
        {
            browser->AddRef();
            browser->BrowseObject(pidl, SBSP_SAMEBROWSER | SBSP_ABSOLUTE);
            browser->Release();
            ILFree(pidl);
        }
    }
    else if (message != WM_GETMINMAXINFO && message != WM_CLOSE && message != WM_ACTIVATE)
    {
        result = window_proc(window, message, wparam, lparam);
    }
    else
    {
        result = DefWindowProcW(window, message, wparam, lparam);
    }
    if (message == WM_NCDESTROY)
    {
        page->destroyed = true;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    if (--page->depth == 0 && page->destroyed)
        delete page;
    return result;
}

/* Explorer dispatches an edit control's keys without asking the view */
LRESULT CALLBACK search_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    if (message == WM_KEYDOWN && (wparam == VK_TAB || wparam == VK_ESCAPE || wparam == VK_F5))
    {
        SendMessageW(GetParent(window), WM_PF_EDITKEY, wparam, 0);
        return 0;
    }
    if (message == WM_CHAR && (wparam == VK_TAB || wparam == VK_ESCAPE))
        return 0;
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(window, search_proc, id);
    return DefSubclassProc(window, message, wparam, lparam);
}

HWND create_view(HINSTANCE instance, HWND parent, const RECT& rect, IShellBrowser* browser)
{
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_LINK_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);

    auto page = std::make_unique<Page>();
    page->instance = instance;
    HDC screen = GetDC(nullptr);
    page->dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = view_proc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    cls.lpszClassName = view_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return nullptr;

    page->browser = browser;
    if (browser)
        browser->AddRef();
    Page* raw = page.release(); /* view_proc frees it */
    HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, view_class, nullptr,
                                  WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, rect.left, rect.top,
                                  rect.right - rect.left, rect.bottom - rect.top, parent, nullptr, instance, raw);
    if (window)
    {
        SetWindowSubclass(raw->item(ctl_search), search_proc, 0, 0);
        update_commands(*raw);
        refresh(*raw);
    }
    return window;
}

void run_page(HINSTANCE instance)
{
    if (HWND existing = FindWindowW(window_class, nullptr))
    {
        if (IsIconic(existing))
            ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return;
    }

    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_LINK_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);

    Page page;
    page.instance = instance;
    HDC screen = GetDC(nullptr);
    page.dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = window_proc;
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_CPLSYSTEM));
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    cls.lpszClassName = window_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return;

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int width = std::min<int>(page.scale(980), work.right - work.left);
    int height = std::min<int>(page.scale(620), work.bottom - work.top);
    std::wstring title = text(page, IDS_PF_TITLE);
    HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, window_class, title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                  work.left + (work.right - work.left - width) / 2,
                                  work.top + (work.bottom - work.top - height) / 2, width, height, nullptr, nullptr, instance,
                                  &page);
    if (window)
    {
        ShowWindow(window, SW_SHOWNORMAL);
        update_commands(page);
        refresh(page);
        SetFocus(page.list);

        MSG message;
        while (IsWindow(window) && GetMessageW(&message, nullptr, 0, 0) > 0)
        {
            if (page_key(page, message))
                continue;
            if (!IsDialogMessageW(window, &message))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }

    UnregisterClassW(window_class, instance);
}

} // namespace

extern "C" void ShowProgramsAndFeatures(HINSTANCE instance)
{
    try
    {
        run_page(instance);
    }
    catch (...)
    {
        OutputDebugStringW(L"appwiz: Programs and Features stopped on an exception\n");
    }
}

/* The page as a child of an Explorer window (shell32, the Programs and Features folder) */
extern "C" HWND WINAPI ProgramsAndFeaturesCreateView(HWND parent, const RECT* rect, IShellBrowser* browser)
{
    try
    {
        return create_view(hApplet, parent, *rect, browser);
    }
    catch (...)
    {
        return nullptr;
    }
}

/* A key from the hosting browser; TRUE when the page used it */
extern "C" BOOL WINAPI ProgramsAndFeaturesTranslateKey(HWND view, MSG* message)
{
    wchar_t name[ARRAYSIZE(view_class) + 1];
    if (!message || GetWindowThreadProcessId(view, nullptr) != GetCurrentThreadId() ||
        !GetClassNameW(view, name, ARRAYSIZE(name)) || wcscmp(name, view_class))
        return FALSE;
    Page* page = reinterpret_cast<Page*>(GetWindowLongPtrW(view, GWLP_USERDATA));
    if (!page)
        return FALSE;

    ++page->depth;
    BOOL used = FALSE;
    try
    {
        used = page_key(*page, *message) || (IsChild(view, message->hwnd) && IsDialogMessageW(view, message));
    }
    catch (...)
    {
    }
    if (--page->depth == 0 && page->destroyed)
        delete page;
    return used;
}
