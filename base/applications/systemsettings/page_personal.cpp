/*
 * PROJECT:     LiberNT Settings
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Personalization pages: mode, effects, background, taskbar and fonts
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "settings.h"
#include <undocuser.h>
extern "C"
{
#include "../../system/dwm/settings.h"
}
#include <commdlg.h>
#include <shobjidl.h>
#include <leewayui/display_backend.h>
#include <algorithm>

#define PERSONALIZE_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"
#define EXPLORER_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer"
#define ADVANCED_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced"
#define DESKTOP_KEY L"Control Panel\\Desktop"
#define ACCESSIBILITY_KEY L"Control Panel\\Accessibility"
#define THEMES_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes"
/* The logon curtain's clock position; the same key and value logonuihost reads (gfx.h LUH_LOCK_KEY). */
#define LOCK_SCREEN_KEY L"SOFTWARE\\Orosi\\LockScreen"

static void
NotifyCompositor()
{
    HWND compositor = FindWindowExW(HWND_MESSAGE, NULL, DWM_SETTINGS_CLASS, NULL);
    DWORD_PTR reply = 0;

    if (compositor)
        SendMessageTimeoutW(compositor, WM_SETTINGCHANGE, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &reply);
}

/* Custom was picked while both modes were still equal: keep showing the two mode rows */
static bool CustomModeChosen;

static bool
SystemModeDark()
{
    return DwmSettingsReadColorScheme() == DWM_COLOR_SCHEME_DARK;
}

static bool
AppsModeDark()
{
    return DwmSettingsReadAppsColorScheme() == DWM_COLOR_SCHEME_DARK;
}

/* As on Windows: SystemUsesLightTheme drives the shell (taskbar, Start, notification area) and
   AppsUseLightTheme the app windows; Light and Dark set both, Custom sets them apart */
static void
SetModes(bool systemDark, bool appsDark)
{
    DwmSettingsSetDword(REACTOS_PERSONALIZE_KEY, L"AppsUseLightTheme", !appsDark);
    DwmSettingsSetDword(REACTOS_PERSONALIZE_KEY, L"SystemUsesLightTheme", !systemDark);
    DwmSettingsSetDword(REACTOS_DWM_SETTINGS_KEY, REACTOS_DWM_COLOR_SCHEME,
                        systemDark ? DWM_COLOR_SCHEME_DARK : DWM_COLOR_SCHEME_LIGHT);
    BroadcastSetting(L"ImmersiveColorSet");
    BroadcastSetting(REACTOS_DWM_SETTINGS_KEY);
}

static void
SetEffect(DWORD effect, bool on)
{
    DwmSettingsWrite(effect, on);
    if (effect == DWM_EFFECT_ACRYLIC)
    {
        DwmSettingsWrite(DWM_EFFECT_BLUR, on);
        WriteDword(HKEY_CURRENT_USER, PERSONALIZE_KEY, L"EnableTransparency", on);
        BroadcastSetting(L"ImmersiveColorSet");
    }
    NotifyCompositor();
}

static DWORD
CurrentEffects(PageBuilder &page)
{
    DWORD effects = DWM_EFFECT_ALL;

    if (!page.Indexing)
        DwmSettingsRead(&effects);
    return effects;
}

static void
AddTransparencyToggle(PageBuilder &page, DWORD effects)
{
    page.Toggle(Str(IDS_TRANSPARENCY), Str(IDS_TRANSPARENCY_DESC), L"window_apps_20_regular",
                (effects & DWM_EFFECT_ACRYLIC) != 0, [](int on) { SetEffect(DWM_EFFECT_ACRYLIC, on != 0); });
}

/* Accessibility > Visual effects, where Windows 11 keeps them */
void
AddEffectToggles(PageBuilder &page)
{
    DWORD effects = CurrentEffects(page);

    AddTransparencyToggle(page, effects);
    /* the value Windows 11 keeps for its own slim scroll bars; off unless the user turns it on */
    page.Toggle(Str(IDS_THIN_SCROLLBARS), Str(IDS_THIN_SCROLLBARS_DESC), L"arrow_sort_20_regular",
                ReadDword(HKEY_CURRENT_USER, ACCESSIBILITY_KEY, L"DynamicScrollbars", 0) != 0,
                [](int on)
                {
                    WriteDword(HKEY_CURRENT_USER, ACCESSIBILITY_KEY, L"DynamicScrollbars", on != 0);
                    BroadcastSetting(L"DynamicScrollbars");
                });
    page.Toggle(Str(IDS_ANIMATIONS), Str(IDS_ANIMATIONS_DESC), L"slide_text_20_regular",
                (effects & DWM_EFFECT_ANIMATIONS) != 0, [](int on) { SetEffect(DWM_EFFECT_ANIMATIONS, on != 0); });
    page.Toggle(Str(IDS_SHADOWS), Str(IDS_SHADOWS_DESC), L"window_multiple_20_regular",
                (effects & DWM_EFFECT_SHADOWS) != 0, [](int on) { SetEffect(DWM_EFFECT_SHADOWS, on != 0); });
    page.Toggle(Str(IDS_CONTENT_BLUR), Str(IDS_CONTENT_BLUR_DESC), L"window_apps_20_regular",
                (effects & DWM_EFFECT_CONTENT_BLUR) != 0, [](int on) { SetEffect(DWM_EFFECT_CONTENT_BLUR, on != 0); });
}

static std::wstring
CurrentWallpaper(LWALL_STYLE *style);

/* desk.cpl shows a converted copy (OriginalWallpaper) and keeps the picture it came from in ConvertedWallpaper */
static std::wstring
SourceWallpaper(const std::wstring &current)
{
    std::wstring copy = ReadString(HKEY_CURRENT_USER, DESKTOP_KEY, L"OriginalWallpaper");
    std::wstring source = ReadString(HKEY_CURRENT_USER, DESKTOP_KEY, L"ConvertedWallpaper");

    if (!current.empty() && !source.empty() && !lstrcmpiW(copy.c_str(), current.c_str()))
        return source;
    return current;
}

/* The wallpaper cropped to fill a width x height screen, as Windows 11 fills it */
static HICON
DecodePreview(const std::wstring &path, INT width, INT height)
{
    Gdiplus::Bitmap source(path.c_str(), FALSE);
    HICON icon = NULL;
    UINT w = source.GetWidth(), h = source.GetHeight();

    if (source.GetLastStatus() != Gdiplus::Ok || !w || !h || width <= 0 || height <= 0)
        return NULL;
    Gdiplus::Bitmap target(width, height, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics graphics(&target);
        Gdiplus::REAL sx = 0, sy = 0, sw = (Gdiplus::REAL)w, sh = (Gdiplus::REAL)h;

        if ((ULONGLONG)w * height > (ULONGLONG)h * width)
        {
            sw = (Gdiplus::REAL)h * width / height;
            sx = (w - sw) / 2;
        }
        else
        {
            sh = (Gdiplus::REAL)w * height / width;
            sy = (h - sh) / 2;
        }
        graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        graphics.DrawImage(&source, Gdiplus::RectF(0, 0, (Gdiplus::REAL)width, (Gdiplus::REAL)height), sx, sy, sw, sh,
                           Gdiplus::UnitPixel);
    }
    if (target.GetHICON(&icon) != Gdiplus::Ok)
        return NULL;
    return icon;
}

/* Every rebuild (a tile click, a settings change, the refresh timer) asks again; decode a picture only when it,
   its size or its write time changed, and keep the 16 used last. The caller frees the copy it gets. */
static HICON
PreviewImage(const std::wstring &path, INT width, INT height)
{
    struct Entry
    {
        std::wstring Path;
        INT Width, Height;
        FILETIME Written;
        HICON Icon;
    };
    static std::vector<Entry> cache;
    WIN32_FILE_ATTRIBUTE_DATA data;
    Entry entry;

    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return NULL;
    for (size_t i = 0; i < cache.size(); i++)
    {
        if (cache[i].Width != width || cache[i].Height != height || lstrcmpiW(cache[i].Path.c_str(), path.c_str()))
            continue;
        if (!CompareFileTime(&cache[i].Written, &data.ftLastWriteTime))
        {
            /* most recently used last; the oldest goes first when the cache is full */
            entry = cache[i];
            cache.erase(cache.begin() + i);
            cache.push_back(entry);
            return entry.Icon ? CopyIcon(entry.Icon) : NULL;
        }
        if (cache[i].Icon)
            DestroyIcon(cache[i].Icon);
        cache.erase(cache.begin() + i);
        break;
    }
    entry.Path = path;
    entry.Width = width;
    entry.Height = height;
    entry.Written = data.ftLastWriteTime;
    entry.Icon = DecodePreview(path, width, height);
    if (cache.size() >= 16)
    {
        if (cache.front().Icon)
            DestroyIcon(cache.front().Icon);
        cache.erase(cache.begin());
    }
    cache.push_back(entry);
    return entry.Icon ? CopyIcon(entry.Icon) : NULL;
}

static void
AddPreview(PageBuilder &page)
{
    LWALL_STYLE style = LWALL_FILL;
    std::wstring wallpaper;

    if (page.Indexing)
        return;
    wallpaper = CurrentWallpaper(&style);
    SettingRow &row = page.Preview();
    row.Position = (int)GetSysColor(COLOR_DESKTOP);
    if (!wallpaper.empty())
    {
        SettingsHost *host = page.Host;
        int inset = 2 * host->Scale(PREVIEW_INSET);

        row.Image = PreviewImage(wallpaper, host->Scale(PREVIEW_WIDTH) - inset, host->Scale(PREVIEW_HEIGHT) - inset);
    }
}

struct ThemeFile
{
    std::wstring Path;
    std::wstring Name;
    std::wstring Wallpaper;
    /* [VisualStyles] SystemMode / AppMode, as Windows 11 themes carry them; absent = keep the current mode */
    int SystemDark = -1;
    int AppsDark = -1;
    /* [Control Panel\Colors] Background, for a theme with no wallpaper */
    COLORREF Background = CLR_INVALID;
};

static int
ThemeMode(LPCWSTR key, const std::wstring &path)
{
    WCHAR mode[16];

    GetPrivateProfileStringW(L"VisualStyles", key, L"", mode, _countof(mode), path.c_str());
    if (!lstrcmpiW(mode, L"Dark"))
        return 1;
    if (!lstrcmpiW(mode, L"Light"))
        return 0;
    return -1;
}

/* Where Windows keeps the themes a user saves or adds: %LOCALAPPDATA%\Microsoft\Windows\Themes */
static std::wstring
UserThemesFolder(bool create)
{
    WCHAR local[MAX_PATH];
    std::wstring folder;

    if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA | (create ? CSIDL_FLAG_CREATE : 0), NULL, 0, local)))
        return std::wstring();
    folder = std::wstring(local) + L"\\Microsoft\\Windows\\Themes";
    if (create)
        SHCreateDirectoryExW(NULL, folder.c_str(), NULL);
    return folder;
}

static void
AddThemeFolder(const std::wstring &folder, std::vector<ThemeFile> &themes)
{
    WIN32_FIND_DATAW data;
    HANDLE find;

    if (folder.empty())
        return;
    find = FindFirstFileW((folder + L"\\*.theme").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return;
    do
    {
        ThemeFile theme;
        WCHAR text[MAX_PATH], expanded[MAX_PATH];

        theme.Path = folder + L"\\" + data.cFileName;
        GetPrivateProfileStringW(L"Theme", L"DisplayName", L"", text, _countof(text), theme.Path.c_str());
        if (text[0] == L'@' && SUCCEEDED(SHLoadIndirectString(text, expanded, _countof(expanded), NULL)))
            StringCchCopyW(text, _countof(text), expanded);
        theme.Name = text[0] ? std::wstring(text) : std::wstring(data.cFileName, PathFindExtensionW(data.cFileName));
        GetPrivateProfileStringW(L"Control Panel\\Desktop", L"Wallpaper", L"", text, _countof(text), theme.Path.c_str());
        if (text[0] && ExpandEnvironmentStringsW(text, expanded, _countof(expanded)))
            theme.Wallpaper = expanded;
        theme.SystemDark = ThemeMode(L"SystemMode", theme.Path);
        theme.AppsDark = ThemeMode(L"AppMode", theme.Path);
        GetPrivateProfileStringW(L"Control Panel\\Colors", L"Background", L"", text, _countof(text), theme.Path.c_str());
        {
            int r, g, b;

            if (swscanf(text, L"%d %d %d", &r, &g, &b) == 3)
                theme.Background = RGB(r, g, b);
        }
        themes.push_back(theme);
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

/* The .theme files Orosi installs in %SystemRoot%\Resources\Themes, then the user's own */
static std::vector<ThemeFile>
ThemeFiles()
{
    std::vector<ThemeFile> themes;
    WCHAR windows[MAX_PATH];

    if (GetWindowsDirectoryW(windows, _countof(windows)))
        AddThemeFolder(std::wstring(windows) + L"\\Resources\\Themes", themes);
    AddThemeFolder(UserThemesFolder(false), themes);
    std::sort(themes.begin(), themes.end(),
              [](const ThemeFile &a, const ThemeFile &b) { return lstrcmpiW(a.Name.c_str(), b.Name.c_str()) < 0; });
    return themes;
}

/* desk.cpl applies the theme's visual style, colors, wallpaper and mode; the WM_SETTINGCHANGE it sends rebuilds the page */
static void
ApplyTheme(const ThemeFile &theme)
{
    std::wstring file = theme.Path.find(L' ') == std::wstring::npos ? theme.Path : L"\"" + theme.Path + L"\"";

    Launch(L"control.exe", (L"desk.cpl,,/Action:ActivateMSTheme /file:" + file).c_str());
}

/* CON, NUL, COM1 and the like open the device, whatever extension follows */
static bool
IsDeviceName(const std::wstring &base)
{
    static const PCWSTR Names[] = { L"CON", L"PRN", L"AUX", L"NUL" };
    std::wstring stem = base.substr(0, base.find(L'.'));

    stem.erase(stem.find_last_not_of(L' ') + 1);
    for (PCWSTR n : Names)
        if (!_wcsicmp(stem.c_str(), n))
            return true;
    return stem.size() == 4 && (!_wcsnicmp(stem.c_str(), L"COM", 3) || !_wcsnicmp(stem.c_str(), L"LPT", 3)) &&
           stem[3] >= L'1' && stem[3] <= L'9';
}

/* Windows 11 Save: asks for a name, then the current wallpaper, desktop color and mode go to <name>.theme in the
   user's themes; a name already there is replaced */
static void
SaveCurrentTheme(HWND owner)
{
    static const WCHAR Unicode = 0xFEFF;
    std::wstring folder, path, wallpaper, name = Str(IDS_CUSTOM_THEME), base;
    LWALL_STYLE style;
    COLORREF color = GetSysColor(COLOR_DESKTOP);
    WCHAR text[64];
    HANDLE file;
    DWORD written;

    if (!InputBox(owner, Str(IDS_SAVE_THEME_TITLE), Str(IDS_THEME_NAME), name))
        return;
    name.erase(0, name.find_first_not_of(L" \t"));
    name.erase(name.find_last_not_of(L" \t.") + 1);
    if (name.empty())
        return;
    /* DisplayName keeps the name as typed; the file name drops what a path cannot hold */
    for (WCHAR ch : name)
        base += (ch < L' ' || wcschr(L"\\/:*?\"<>|", ch)) ? L'_' : ch;
    if (IsDeviceName(base))
        base.insert(base.begin(), L'_');
    folder = UserThemesFolder(true);
    if (folder.empty())
        return;
    path = folder + L"\\" + base + L".theme";
    /* a UTF-16 file keeps WritePrivateProfileString from narrowing the names */
    file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return;
    WriteFile(file, &Unicode, sizeof(Unicode), &written, NULL);
    CloseHandle(file);
    wallpaper = SourceWallpaper(CurrentWallpaper(&style));
    WritePrivateProfileStringW(L"Theme", L"DisplayName", name.c_str(), path.c_str());
    WritePrivateProfileStringW(L"Control Panel\\Desktop", L"Wallpaper", wallpaper.c_str(), path.c_str());
    WritePrivateProfileStringW(L"Control Panel\\Desktop", L"WallpaperStyle",
                               ReadString(HKEY_CURRENT_USER, DESKTOP_KEY, L"WallpaperStyle").c_str(), path.c_str());
    WritePrivateProfileStringW(L"Control Panel\\Desktop", L"TileWallpaper",
                               ReadString(HKEY_CURRENT_USER, DESKTOP_KEY, L"TileWallpaper").c_str(), path.c_str());
    StringCchPrintfW(text, _countof(text), L"%u %u %u", GetRValue(color), GetGValue(color), GetBValue(color));
    WritePrivateProfileStringW(L"Control Panel\\Colors", L"Background", text, path.c_str());
    WritePrivateProfileStringW(L"VisualStyles", L"SystemMode", SystemModeDark() ? L"Dark" : L"Light", path.c_str());
    WritePrivateProfileStringW(L"VisualStyles", L"AppMode", AppsModeDark() ? L"Dark" : L"Light", path.c_str());
    WritePrivateProfileStringW(L"MasterThemeSelector", L"MTSM", L"DABJDKT", path.c_str());
    WritePrivateProfileStringW(NULL, NULL, NULL, path.c_str());
    WriteString(HKEY_CURRENT_USER, THEMES_KEY, L"CurrentTheme", path);
}

/* The theme in use: its wallpaper is the desktop's, or it has none and the desktop is its solid color */
static bool
ThemeInUse(const ThemeFile &theme, const std::wstring &wallpaper)
{
    if (!theme.Wallpaper.empty())
        return !lstrcmpiW(theme.Wallpaper.c_str(), wallpaper.c_str());
    return wallpaper.empty() && (theme.Background == CLR_INVALID || theme.Background == GetSysColor(COLOR_DESKTOP));
}

/* Tiles for the installed themes: picture (or solid color), the mini-window in the theme's mode, the current one */
static void
FillThemeTiles(SettingRow &row, const std::vector<ThemeFile> &themes, INT width, INT height)
{
    LWALL_STYLE style;
    std::wstring wallpaper = SourceWallpaper(CurrentWallpaper(&style));
    std::wstring applied = ReadString(HKEY_CURRENT_USER, THEMES_KEY, L"CurrentTheme");
    int fallback = -1;

    for (size_t i = 0; i < themes.size(); i++)
    {
        bool dark = themes[i].AppsDark >= 0 ? themes[i].AppsDark == 1 : themes[i].SystemDark == 1;

        row.Options.push_back(themes[i].Name);
        row.Images.push_back(themes[i].Wallpaper.empty() ? NULL : PreviewImage(themes[i].Wallpaper, width, height));
        row.TilesDark.push_back(dark);
        row.TileColors.push_back(themes[i].Background == CLR_INVALID ? GetSysColor(COLOR_DESKTOP) : themes[i].Background);
        /* two themes can share a wallpaper; the one applied last wins, then the first that matches */
        if (ThemeInUse(themes[i], wallpaper))
        {
            if (!lstrcmpiW(themes[i].Path.c_str(), applied.c_str()))
                row.Selected = (int)i;
            else if (fallback < 0)
                fallback = (int)i;
        }
    }
    if (row.Selected < 0)
        row.Selected = fallback;
    row.Invoke = [themes](int index)
    {
        if (index >= 0 && index < (int)themes.size())
            ApplyTheme(themes[index]);
    };
}

/* Landing page: the installed themes as tiles beside the preview; a click applies one */
static void
AddPreviewThemes(PageBuilder &page)
{
    std::vector<ThemeFile> themes;
    SettingsHost *host = page.Host;
    int inset = 2 * host->Scale(TILE_INSET);

    AddPreview(page);
    if (page.Indexing || page.Groups.empty() || page.Groups.back().Rows.empty())
        return;
    themes = ThemeFiles();
    if (themes.empty())
        return;
    SettingRow &row = page.Groups.back().Rows.back();
    row.Title = Str(IDS_SELECT_THEME);
    FillThemeTiles(row, themes, host->Scale(TILE_WIDTH) - inset, host->Scale(TILE_HEIGHT) - inset);
}

/* A small mock of the desktop for one Start menu style: Windows 11 centred and floating, Orosi at the left edge */
static HICON
StartStylePreview(bool win11, int width, int height)
{
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, width, height);
    HBITMAP mask = CreateBitmap(width, height, 1, 1, NULL);
    HGDIOBJ oldBitmap = SelectObject(dc, color);
    HGDIOBJ pen = SelectObject(dc, GetStockObject(NULL_PEN));
    int bar = height / 7;
    int bodyBottom = height - bar;
    int panelWidth = win11 ? width * 50 / 100 : width * 42 / 100;
    int panelHeight = (bodyBottom * (win11 ? 62 : 72)) / 100;
    int panelLeft = win11 ? (width - panelWidth) / 2 : 0;
    int panelBottom = win11 ? bodyBottom - bar / 2 - 2 : bodyBottom;
    int button = bar * 6 / 10;
    int x = win11 ? (width - 4 * (button + 3)) / 2 : 3;
    int y = bodyBottom + (bar - button) / 2;
    auto fill = [&](int l, int t, int r, int b, COLORREF rgb, int round)
    {
        HBRUSH brush = CreateSolidBrush(rgb);
        HGDIOBJ old = SelectObject(dc, brush);

        if (round)
            RoundRect(dc, l, t, r + 1, b + 1, round, round);
        else
            Rectangle(dc, l, t, r + 1, b + 1);
        SelectObject(dc, old);
        DeleteObject(brush);
    };
    ICONINFO info = { TRUE, 0, 0, mask, color };
    HICON icon;

    fill(0, 0, width - 1, height - 1, RGB(52, 86, 138), 0);
    fill(0, bodyBottom, width - 1, height - 1, RGB(32, 32, 32), 0);
    fill(panelLeft, panelBottom - panelHeight, panelLeft + panelWidth - 1, panelBottom, RGB(243, 243, 243),
         win11 ? 8 : 0);
    for (int i = 0; i < 3; i++)
    {
        int top = panelBottom - panelHeight + 6 + i * (panelHeight / 4);

        fill(panelLeft + 6, top, panelLeft + panelWidth - 7, top + panelHeight / 8, RGB(208, 208, 208), 0);
    }
    for (int i = 0; i < 4; i++)
        fill(x + i * (button + 3), y, x + i * (button + 3) + button - 1, y + button - 1,
             i ? RGB(190, 190, 190) : RGB(0, 120, 215), 0);
    SelectObject(dc, pen);
    SelectObject(dc, oldBitmap);
    icon = CreateIconIndirect(&info);
    DeleteObject(color);
    DeleteObject(mask);
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return icon;
}

/* Personalization > Start: the style of the Start menu; Explorer swaps the menu on a TraySettings broadcast and a policy wins */
void
BuildStart(PageBuilder &page)
{
    static const WCHAR PolicyKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
    SettingsHost *host = page.Host;
    int inset = 2 * host->Scale(TILE_INSET);
    int width = host->Scale(GRID_TILE_WIDTH) - inset, height = host->Scale(GRID_TILE_HEIGHT) - inset - host->Scale(TILE_CAPTION);
    DWORD policy = ReadDword(HKEY_LOCAL_MACHINE, PolicyKey, L"StartMenuStyle", 0xFFFFFFFF);
    DWORD value;

    if (policy == 0xFFFFFFFF)
        policy = ReadDword(HKEY_CURRENT_USER, PolicyKey, L"StartMenuStyle", 0xFFFFFFFF);
    value = policy != 0xFFFFFFFF ? policy : ReadDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"StartMenuStyle", 0);
    page.Group();
    SettingRow &row = page.Tiles(Str(IDS_START_STYLE), Str(IDS_START_STYLE_DESC));
    row.Captions = true;
    row.Options.push_back(Str(IDS_START_STYLE_WIN11));
    row.Options.push_back(Str(IDS_START_STYLE_OROSI));
    /* the classic band (7) is not offered: neither tile is marked while it is in use */
    row.Selected = value == 1 ? 0 : (value == 0 ? 1 : -1);
    if (!page.Indexing)
    {
        row.Images.push_back(StartStylePreview(true, width, height));
        row.Images.push_back(StartStylePreview(false, width, height));
    }
    row.Enabled = policy == 0xFFFFFFFF;
    row.Invoke = [](int index)
    {
        if ((index == 0 || index == 1) &&
            WriteDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"StartMenuStyle", index == 0 ? 1 : 0))
            BroadcastSetting(L"TraySettings");
    };
    if (policy != 0xFFFFFFFF)
        page.Text(Str(IDS_START_STYLE_POLICY));
}

void
BuildPersonalization(PageBuilder &page)
{
    AddPreviewThemes(page);

    page.Group();
    page.Navigate(Str(IDS_PAGE_BACKGROUND), Str(IDS_BACKGROUND_DESC), L"image_20_regular", PageId::Background)
        .Keywords = Str(IDS_BACKGROUND_KEYWORDS);
    page.Navigate(Str(IDS_PAGE_COLORS), Str(IDS_COLORS_DESC), L"color_20_regular", PageId::Colors)
        .Keywords = Str(IDS_COLORS_KEYWORDS);
    page.Navigate(Str(IDS_PAGE_THEMES), Str(IDS_THEMES_DESC), L"paint_brush_20_regular", PageId::Themes)
        .Keywords = Str(IDS_THEMES_KEYWORDS);
    page.Navigate(Str(IDS_PAGE_LOCKSCREEN), Str(IDS_LOCKSCREEN_DESC), L"lock_closed_20_regular", PageId::LockScreen)
        .Keywords = Str(IDS_LOCKSCREEN_KEYWORDS);
    page.Navigate(Str(IDS_PAGE_TASKBAR), Str(IDS_TASKBAR_DESC), L"panel_bottom_20_regular", PageId::Taskbar);
    page.Navigate(Str(IDS_PAGE_START), Str(IDS_START_DESC), L"apps_20_regular", PageId::Start);
    page.Navigate(Str(IDS_PAGE_FONTS), Str(IDS_FONTS_DESC), L"text_font_20_regular", PageId::Fonts);
}

/* Mode, transparency and accent: Personalization > Colors on Windows 11 */
static void
AddModeRows(PageBuilder &page)
{
    std::vector<std::wstring> modes;
    bool systemDark = SystemModeDark(), appsDark = AppsModeDark();
    bool custom = CustomModeChosen || systemDark != appsDark;
    SettingsHost *host = page.Host;

    modes.push_back(Str(IDS_LIGHT));
    modes.push_back(Str(IDS_DARK));
    {
        std::vector<std::wstring> choices = modes;

        choices.push_back(Str(IDS_MODE_CUSTOM));
        page.Choice(Str(IDS_MODE), Str(IDS_MODE_DESC), L"dark_theme_20_regular", choices,
                    custom ? 2 : appsDark ? 1 : 0,
                    [host](int index)
                    {
                        CustomModeChosen = index == 2;
                        if (index == 2)
                            host->SetTimerRefresh(1);
                        else
                            SetModes(index == 1, index == 1);
                    }).Keywords = Str(IDS_MODE_KEYWORDS);
    }
    if (custom)
    {
        page.Choice(Str(IDS_MODE_SYSTEM), Str(IDS_MODE_SYSTEM_DESC), L"dark_theme_20_regular", modes,
                    systemDark ? 1 : 0, [](int index) { SetModes(index == 1, AppsModeDark()); });
        page.Choice(Str(IDS_MODE_APPS), Str(IDS_MODE_APPS_DESC), L"dark_theme_20_regular", modes,
                    appsDark ? 1 : 0, [](int index) { SetModes(SystemModeDark(), index == 1); });
    }
}

static const UINT FitNames[LWALL_STYLE_COUNT] =
{
    IDS_FIT_FILL, IDS_FIT_FIT, IDS_FIT_STRETCH, IDS_FIT_TILE, IDS_FIT_CENTER
};

static std::wstring
CurrentWallpaper(LWALL_STYLE *style)
{
    WCHAR path[MAX_PATH] = L"";

    LWallGetCurrent(path, _countof(path), style);
    return path;
}

static void
ShowWallpaperFailed(HWND owner)
{
    TASKDIALOGCONFIG config = { sizeof(config) };
    std::wstring title = Str(IDS_APP_TITLE), heading = Str(IDS_ERROR_HEADING), text = Str(IDS_WALLPAPER_FAILED);

    config.hwndParent = owner;
    config.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW;
    config.dwCommonButtons = TDCBF_OK_BUTTON;
    config.pszWindowTitle = title.c_str();
    config.pszMainIcon = TD_ERROR_ICON;
    config.pszMainInstruction = heading.c_str();
    config.pszContent = text.c_str();
    TaskDialogIndirect(&config, NULL, NULL, NULL);
}

static void
SetWallpaper(HWND owner, const std::wstring &path, LWALL_STYLE style)
{
    if (!LWallSet(path.c_str(), style))
        ShowWallpaperFailed(owner);
}

static void
SetWallpaper(HWND owner, const std::wstring &path)
{
    LWALL_STYLE style = LWALL_FILL;
    WCHAR current[MAX_PATH];

    if (!LWallGetCurrent(current, _countof(current), &style))
        style = LWALL_FILL;
    SetWallpaper(owner, path, style);
}

static HICON
Thumbnail(const std::wstring &path, int size)
{
    IShellItemImageFactory *factory = NULL;
    HBITMAP bitmap = NULL;
    HICON icon = NULL;
    SIZE extent = { size, size };

    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), NULL, IID_PPV_ARG(IShellItemImageFactory, &factory))))
    {
        if (SUCCEEDED(factory->GetImage(extent, SIIGBF_BIGGERSIZEOK, &bitmap)))
        {
            ICONINFO info = { TRUE };
            BITMAP data;
            GetObjectW(bitmap, sizeof(data), &data);
            info.hbmColor = bitmap;
            info.hbmMask = CreateBitmap(data.bmWidth, data.bmHeight, 1, 1, NULL);
            icon = CreateIconIndirect(&info);
            DeleteObject(info.hbmMask);
            DeleteObject(bitmap);
        }
        factory->Release();
    }
    return icon;
}

static void
CollectImages(const std::wstring &folder, int depth, std::vector<std::wstring> &images)
{
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &data);

    if (find == INVALID_HANDLE_VALUE)
        return;
    do
    {
        std::wstring path = folder + L"\\" + data.cFileName;
        LPCWSTR extension = PathFindExtensionW(data.cFileName);
        if (data.cFileName[0] == L'.')
            continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (depth > 0)
                CollectImages(path, depth - 1, images);
            continue;
        }
        if (!lstrcmpiW(extension, L".jpg") || !lstrcmpiW(extension, L".jpeg") || !lstrcmpiW(extension, L".png") ||
            !lstrcmpiW(extension, L".bmp"))
            images.push_back(path);
    } while (FindNextFileW(find, &data) && images.size() < 48);
    FindClose(find);
}

static const COLORREF BackgroundColors[] =
{
    RGB(0x00, 0x00, 0x00), RGB(0x20, 0x20, 0x20), RGB(0x00, 0x2B, 0x55), RGB(0x00, 0x63, 0xB1),
    RGB(0x00, 0x78, 0x73), RGB(0x10, 0x7C, 0x10), RGB(0x5C, 0x2D, 0x91), RGB(0x88, 0x17, 0x98),
    RGB(0xC3, 0x00, 0x52), RGB(0xCA, 0x50, 0x10), RGB(0x76, 0x76, 0x76), RGB(0x3A, 0x6E, 0xA5),
};

static const UINT BackgroundColorNames[] =
{
    IDS_COLOR_BLACK, IDS_COLOR_GRAPHITE, IDS_COLOR_NAVY, IDS_COLOR_BLUE, IDS_COLOR_TEAL, IDS_COLOR_GREEN,
    IDS_COLOR_PURPLE, IDS_COLOR_ORCHID, IDS_COLOR_RUBY, IDS_COLOR_ORANGE, IDS_COLOR_GRAY, IDS_COLOR_STEEL,
};

static void
SetBackgroundColor(COLORREF color)
{
    INT element = COLOR_DESKTOP;

    SetSysColors(1, &element, &color);
    WriteString(HKEY_CURRENT_USER, L"Control Panel\\Colors", L"Background",
                Printf(L"%u %u %u", GetRValue(color), GetGValue(color), GetBValue(color)));
    SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)L"", SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
}

static bool
BrowseImage(HWND owner, std::wstring &path)
{
    WCHAR file[MAX_PATH] = L"";
    std::wstring filter = Str(IDS_IMAGE_FILTER);
    OPENFILENAMEW ofn = { sizeof(ofn) };

    std::replace(filter.begin(), filter.end(), L'|', L'\0');
    filter.push_back(L'\0');
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = file;
    ofn.nMaxFile = _countof(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn))
        return false;
    path = file;
    return true;
}

void
BuildBackground(PageBuilder &page)
{
    SettingsHost *host = page.Host;
    LWALL_STYLE style = LWALL_FILL;
    std::wstring wallpaper = page.Indexing ? std::wstring() : CurrentWallpaper(&style);
    std::vector<std::wstring> kinds, fits, colors, images;
    bool picture = !wallpaper.empty();
    int fit = page.Indexing ? -1 : (int)style, colorIndex = -1;
    WCHAR windows[MAX_PATH];

    if (!page.Indexing)
    {
        SettingRow &hero = page.Hero(picture ? std::wstring(PathFindFileNameW(wallpaper.c_str())) : Str(IDS_SOLID_COLOR),
                                     picture ? wallpaper : Str(IDS_NO_PICTURE), L"image_20_regular");
        if (picture)
            hero.Image = Thumbnail(wallpaper, 64);
    }
    kinds.push_back(Str(IDS_PICTURE));
    kinds.push_back(Str(IDS_SOLID_COLOR));
    page.Group();
    page.Choice(Str(IDS_BACKGROUND_KIND), std::wstring(), L"image_20_regular", kinds, picture ? 0 : 1,
                [host](int index)
                {
                    if (index == 1)
                        SetBackgroundColor(GetSysColor(COLOR_DESKTOP));
                    else
                    {
                        std::wstring path;
                        if (BrowseImage(host->Window(), path))
                            SetWallpaper(host->Window(), path);
                    }
                });
    if (picture || page.Indexing)
    {
        for (UINT i = 0; i < LWALL_STYLE_COUNT; i++)
            fits.push_back(Str(FitNames[i]));
        page.Choice(Str(IDS_FIT), Str(IDS_FIT_DESC), L"image_edit_20_regular", fits, fit,
                    [host, wallpaper](int index)
                    {
                        SetWallpaper(host->Window(), wallpaper, (LWALL_STYLE)index);
                    });
        page.Button(Str(IDS_BROWSE_PHOTOS), Str(IDS_BROWSE_PHOTOS_DESC), L"folder_open_20_regular", Str(IDS_BROWSE),
                    [host](int)
                    {
                        std::wstring path;
                        if (BrowseImage(host->Window(), path))
                            SetWallpaper(host->Window(), path);
                    });
        if (!page.Indexing && GetWindowsDirectoryW(windows, _countof(windows)))
            CollectImages(std::wstring(windows) + L"\\Web\\Wallpaper", 2, images);
        if (!images.empty())
            page.Group(Str(IDS_GALLERY));
        for (size_t i = 0; i < images.size(); i++)
        {
            std::wstring path = images[i];
            SettingRow &row = page.Button(PathFindFileNameW(path.c_str()), std::wstring(), NULL,
                                          Str(lstrcmpiW(path.c_str(), wallpaper.c_str()) ? IDS_USE : IDS_IN_USE),
                                          [host, path](int) { SetWallpaper(host->Window(), path); });
            row.Image = Thumbnail(path, 48);
            row.Enabled = lstrcmpiW(path.c_str(), wallpaper.c_str()) != 0;
        }
    }
    if (!picture || page.Indexing)
    {
        COLORREF current = GetSysColor(COLOR_DESKTOP);
        for (UINT i = 0; i < _countof(BackgroundColors); i++)
        {
            colors.push_back(Str(BackgroundColorNames[i]));
            if (BackgroundColors[i] == current)
                colorIndex = (int)i;
        }
        if (colorIndex < 0)
        {
            colors.push_back(Printf(L"RGB(%u, %u, %u)", GetRValue(current), GetGValue(current), GetBValue(current)));
            colorIndex = (int)colors.size() - 1;
        }
        page.Choice(Str(IDS_BACKGROUND_COLOR), std::wstring(), L"color_20_regular", colors, colorIndex,
                    [](int index)
                    {
                        if (index < (int)_countof(BackgroundColors))
                            SetBackgroundColor(BackgroundColors[index]);
                    });
    }
}

#define ACCENT_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent"

static const BYTE DefaultAccentPalette[32] =
{
    0x99, 0xEB, 0xFF, 0x00, 0x4C, 0xC2, 0xFF, 0x00, 0x00, 0x91, 0xF8, 0x00, 0x00, 0x78, 0xD4, 0x00,
    0x00, 0x67, 0xC0, 0x00, 0x00, 0x3E, 0x92, 0x00, 0x00, 0x1A, 0x68, 0x00, 0xF7, 0x63, 0x0C, 0x00,
};

static const COLORREF AccentColors[] =
{
    RGB(0x00, 0x78, 0xD4), RGB(0x87, 0x64, 0xB8), RGB(0xE3, 0x00, 0x8C), RGB(0xD1, 0x34, 0x38),
    RGB(0xF7, 0x63, 0x0C), RGB(0xFF, 0xB9, 0x00), RGB(0x10, 0x7C, 0x10), RGB(0x76, 0x76, 0x76),
};

static const UINT AccentNames[] =
{
    IDS_ACCENT_BLUE, IDS_ACCENT_PURPLE, IDS_ACCENT_PINK, IDS_ACCENT_RED, IDS_ACCENT_ORANGE, IDS_ACCENT_YELLOW,
    IDS_ACCENT_GREEN, IDS_ACCENT_GRAPHITE,
};

static COLORREF
MixColor(COLORREF color, COLORREF with, UINT percent)
{
    return RGB((GetRValue(color) * (100 - percent) + GetRValue(with) * percent + 50) / 100,
               (GetGValue(color) * (100 - percent) + GetGValue(with) * percent + 50) / 100,
               (GetBValue(color) * (100 - percent) + GetBValue(with) * percent + 50) / 100);
}

static void
SetAccentColor(UINT index)
{
    static const UINT Mix[] = { 70, 45, 20, 0, 15, 45, 70 };
    BYTE palette[32];
    HKEY key;

    if (index == 0)
    {
        CopyMemory(palette, DefaultAccentPalette, sizeof(palette));
    }
    else
    {
        ZeroMemory(palette, sizeof(palette));
        for (UINT i = 0; i < 8; i++)
        {
            COLORREF color = AccentColors[index];

            if (i < 3)
                color = MixColor(color, RGB(0xFF, 0xFF, 0xFF), Mix[i]);
            else if (i > 3 && i < 7)
                color = MixColor(color, RGB(0x00, 0x00, 0x00), Mix[i]);
            palette[i * 4] = GetRValue(color);
            palette[i * 4 + 1] = GetGValue(color);
            palette[i * 4 + 2] = GetBValue(color);
        }
    }
    if (RegCreateKeyExW(HKEY_CURRENT_USER, ACCENT_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
        return;
    RegSetValueExW(key, L"AccentPalette", 0, REG_BINARY, palette, sizeof(palette));
    RegCloseKey(key);
    BroadcastSetting(L"ImmersiveColorSet");
}

static int
CurrentAccent()
{
    BYTE palette[32];
    DWORD size = sizeof(palette);

    if (RegGetValueW(HKEY_CURRENT_USER, ACCENT_KEY, L"AccentPalette", RRF_RT_REG_BINARY, NULL, palette, &size) !=
            ERROR_SUCCESS || size < sizeof(palette))
        return 0;
    for (UINT i = 0; i < _countof(AccentColors); i++)
    {
        if (RGB(palette[12], palette[13], palette[14]) == AccentColors[i])
            return (int)i;
    }
    return -1;
}

void
BuildColors(PageBuilder &page)
{
    std::vector<std::wstring> names;
    int current = page.Indexing ? 0 : CurrentAccent();

    for (UINT i = 0; i < _countof(AccentNames); i++)
        names.push_back(Str(AccentNames[i]));
    if (current < 0)
    {
        names.push_back(Str(IDS_ACCENT_CUSTOM));
        current = (int)names.size() - 1;
    }
    AddPreview(page);
    page.Group();
    AddModeRows(page);
    AddTransparencyToggle(page, CurrentEffects(page));
    page.Choice(Str(IDS_ACCENT_COLOR), Str(IDS_ACCENT_COLOR_DESC), L"color_20_regular", names, current,
                [](int index)
                {
                    if (index < (int)_countof(AccentColors))
                        SetAccentColor((UINT)index);
                }).Keywords = Str(IDS_COLORS_KEYWORDS);

    {
        int captionAlign = CAPTIONALIGN_LEFT;
        std::vector<std::wstring> aligns;

        if (!page.Indexing)
            SystemParametersInfoW(SPI_GETCAPTIONALIGNMENT, 0, &captionAlign, 0);
        aligns.push_back(Str(IDS_CAPTION_ALIGN_LEFT));
        aligns.push_back(Str(IDS_CAPTION_ALIGN_CENTER));
        page.Choice(Str(IDS_CAPTION_ALIGN), Str(IDS_CAPTION_ALIGN_DESC), L"text_font_20_regular", aligns,
                    captionAlign == CAPTIONALIGN_CENTER ? 1 : 0,
                    [](int index)
                    {
                        SystemParametersInfoW(SPI_SETCAPTIONALIGNMENT,
                                              index == 1 ? CAPTIONALIGN_CENTER : CAPTIONALIGN_LEFT,
                                              NULL, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
                    }).Keywords = Str(IDS_CAPTION_ALIGN_KEYWORDS);
    }
}

#define SOUND_SCHEMES_KEY L"AppEvents\\Schemes"

static std::wstring
CurrentSoundScheme()
{
    std::wstring scheme = ReadString(HKEY_CURRENT_USER, SOUND_SCHEMES_KEY, NULL);
    WCHAR display[MAX_PATH] = L"";
    DWORD size = sizeof(display), loaded;
    HKEY key;

    if (scheme.empty())
        return Str(IDS_NONE);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, (std::wstring(SOUND_SCHEMES_KEY L"\\Names\\") + scheme).c_str(), 0, KEY_READ,
                      &key) == ERROR_SUCCESS)
    {
        if (RegLoadMUIStringW(key, L"", display, sizeof(display), &loaded, 0, NULL) != ERROR_SUCCESS &&
            RegQueryValueExW(key, NULL, NULL, NULL, (BYTE *)display, &size) != ERROR_SUCCESS)
            display[0] = UNICODE_NULL;
        RegCloseKey(key);
    }
    return display[0] ? std::wstring(display) : scheme;
}

/* Personalization > Themes: what the current theme is made of, the installed themes, desktop icons */
void
BuildThemes(PageBuilder &page)
{
    static const UINT PointerNames[] = { IDS_POINTER_WHITE, IDS_POINTER_BLACK, IDS_POINTER_INVERTED, IDS_POINTER_CUSTOM };
    std::wstring background, color, pointer, sounds;

    if (!page.Indexing)
    {
        LWALL_STYLE style;
        std::wstring wallpaper = SourceWallpaper(CurrentWallpaper(&style));
        int accent = CurrentAccent();
        COLORREF ignored;

        background = wallpaper.empty() ? Str(IDS_SOLID_COLOR) : std::wstring(PathFindFileNameW(wallpaper.c_str()));
        color = Str(accent >= 0 ? AccentNames[accent] : IDS_ACCENT_CUSTOM);
        pointer = Str(PointerNames[(int)CurrentPointerStyle(&ignored)]);
        sounds = CurrentSoundScheme();
    }
    if (page.Indexing)
    {
        page.Group();
        page.Navigate(Str(IDS_PAGE_BACKGROUND), background, L"image_20_regular", PageId::Background);
        page.Navigate(Str(IDS_THEME_COLOR), color, L"color_20_regular", PageId::Colors);
        page.Navigate(Str(IDS_THEME_SOUNDS), sounds, L"speaker_2_20_regular", PageId::Sound);
        page.Navigate(Str(IDS_THEME_POINTER), pointer, L"cursor_20_regular", PageId::Accessibility);
    }
    else
    {
        static const PageId Targets[] = { PageId::Background, PageId::Colors, PageId::Sound, PageId::Accessibility };
        SettingsHost *host = page.Host;

        AddPreview(page);
        if (!page.Groups.empty() && !page.Groups.back().Rows.empty())
        {
            SettingRow &row = page.Groups.back().Rows.back();

            /* STLport (MSVC) has no brace assignment for vectors */
            const std::wstring options[4] = { Str(IDS_PAGE_BACKGROUND), Str(IDS_THEME_COLOR), Str(IDS_THEME_SOUNDS),
                                              Str(IDS_THEME_POINTER) };
            const std::wstring values[4] = { background, color, sounds, pointer };
            static const LPCWSTR icons[4] = { L"image_20_regular", L"color_20_regular", L"speaker_2_20_regular",
                                              L"cursor_20_regular" };

            row.Options.assign(options, options + 4);
            row.CellValues.assign(values, values + 4);
            row.CellIcons.assign(icons, icons + 4);
            row.Invoke = [host](int index)
            {
                if (index >= 0 && index < (int)_countof(Targets))
                    host->Open(Targets[index], std::wstring());
            };
        }

        std::vector<ThemeFile> themes = ThemeFiles();
        if (!themes.empty())
        {
            int inset = 2 * host->Scale(TILE_INSET);

            page.Group();
            SettingRow &grid = page.Tiles(Str(IDS_CURRENT_THEME), Str(IDS_CURRENT_THEME_DESC));
            FillThemeTiles(grid, themes, host->Scale(GRID_TILE_WIDTH) - inset, host->Scale(GRID_TILE_HEIGHT) - inset);
        }
        else
            page.Group();
        page.Button(Str(IDS_SAVE_THEME), Str(IDS_SAVE_THEME_DESC), L"arrow_download_20_regular", Str(IDS_SAVE),
                    [host](int) { SaveCurrentTheme(host->Window()); });
        page.Button(Str(IDS_MORE_THEMES), Str(IDS_MORE_THEMES_DESC), L"folder_open_20_regular", Str(IDS_BROWSE_THEMES),
                    [](int)
                    {
                        std::wstring folder = UserThemesFolder(true);

                        if (!folder.empty())
                            Launch(L"explorer.exe", (L"\"" + folder + L"\"").c_str());
                    });
    }

    page.Group(Str(IDS_RELATED));
    page.Link(Str(IDS_DESKTOP_ICON_SETTINGS), std::wstring(), L"desktop_20_regular",
              [](int) { Launch(L"control.exe", L"desk.cpl,,/Action:DesktopIcons"); })
        .Keywords = Str(IDS_THEMES_KEYWORDS);
    page.Navigate(Str(IDS_CONTRAST_THEMES), Str(IDS_CONTRAST_THEMES_DESC), L"dark_theme_20_regular",
                  PageId::Accessibility);
}

struct ScreenSaver
{
    std::wstring Path;
    std::wstring Name;
};

static std::vector<ScreenSaver>
ScreenSavers()
{
    std::vector<ScreenSaver> savers;
    WCHAR directory[MAX_PATH];
    WIN32_FIND_DATAW data;
    HANDLE find;

    if (!GetSystemDirectoryW(directory, _countof(directory)))
        return savers;
    find = FindFirstFileW((std::wstring(directory) + L"\\*.scr").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return savers;
    do
    {
        ScreenSaver saver;
        WCHAR name[256];
        HMODULE module;

        saver.Path = std::wstring(directory) + L"\\" + data.cFileName;
        saver.Name = data.cFileName;
        saver.Name.erase(saver.Name.rfind(L'.'));
        module = LoadLibraryExW(saver.Path.c_str(), NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (module)
        {
            if (LoadStringW(module, 1, name, _countof(name)) > 0)
                saver.Name = name;
            FreeLibrary(module);
        }
        savers.push_back(saver);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(savers.begin(), savers.end(),
              [](const ScreenSaver &a, const ScreenSaver &b) { return lstrcmpiW(a.Name.c_str(), b.Name.c_str()) < 0; });
    return savers;
}

static const UINT ScreenSaverMinutes[] = { 1, 2, 3, 5, 10, 15, 20, 30, 45, 60 };

static void
SetScreenSaver(const std::wstring &path)
{
    if (path.empty())
    {
        HKEY key;

        if (RegOpenKeyExW(HKEY_CURRENT_USER, DESKTOP_KEY, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS)
        {
            RegDeleteValueW(key, L"SCRNSAVE.EXE");
            RegCloseKey(key);
        }
    }
    else
    {
        WriteString(HKEY_CURRENT_USER, DESKTOP_KEY, L"SCRNSAVE.EXE", path);
    }
    SystemParametersInfoW(SPI_SETSCREENSAVEACTIVE, !path.empty(), NULL, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
}

/*
 * Where the logon curtain puts its clock: one machine-wide value, so only an administrator
 * changes it. Others see the current choice greyed, with the reason in its description.
 */
static void
LockClockChoice(PageBuilder &page)
{
    SettingsHost *host = page.Host;
    std::vector<std::wstring> positions;
    bool admin = false;
    int position = 0;

    if (!page.Indexing)
    {
        admin = IsAdmin();
        position = ReadDword(HKEY_LOCAL_MACHINE, LOCK_SCREEN_KEY, L"ClockPosition", 0) == 1 ? 1 : 0;
    }
    positions.push_back(Str(IDS_LOCK_CLOCK_TOP));
    positions.push_back(Str(IDS_LOCK_CLOCK_BOTTOM_LEFT));

    page.Group(Str(IDS_PAGE_LOCKSCREEN));
    page.Choice(Str(IDS_LOCK_CLOCK), Str(admin || page.Indexing ? IDS_LOCK_CLOCK_DESC : IDS_LOCK_CLOCK_ADMIN_DESC),
                L"clock_20_regular", positions, position,
                [host](int index)
                {
                    if (!WriteDword(HKEY_LOCAL_MACHINE, LOCK_SCREEN_KEY, L"ClockPosition", index == 1 ? 1 : 0))
                        ShowError(host->Window(), ERROR_ACCESS_DENIED);
                }).Enabled = admin;
}

void
BuildLockScreen(PageBuilder &page)
{
    std::vector<ScreenSaver> savers;
    std::vector<std::wstring> names, waits;
    std::wstring current;
    BOOL active = FALSE, secure = FALSE;
    UINT timeout = 600;
    int selected = 0, wait = 0;

    if (!page.Indexing)
    {
        savers = ScreenSavers();
        current = ReadString(HKEY_CURRENT_USER, DESKTOP_KEY, L"SCRNSAVE.EXE");
        SystemParametersInfoW(SPI_GETSCREENSAVEACTIVE, 0, &active, 0);
        SystemParametersInfoW(SPI_GETSCREENSAVETIMEOUT, 0, &timeout, 0);
        SystemParametersInfoW(SPI_GETSCREENSAVESECURE, 0, &secure, 0);
    }
    names.push_back(Str(IDS_NONE));
    for (size_t i = 0; i < savers.size(); i++)
    {
        names.push_back(savers[i].Name);
        if (active && !lstrcmpiW(savers[i].Path.c_str(), current.c_str()))
            selected = (int)i + 1;
    }
    for (UINT i = 0; i < _countof(ScreenSaverMinutes); i++)
    {
        waits.push_back(Format(ScreenSaverMinutes[i] == 1 ? IDS_MINUTE : IDS_MINUTES, (ULONG)ScreenSaverMinutes[i]));
        if (ScreenSaverMinutes[i] * 60 <= timeout)
            wait = (int)i;
    }

    LockClockChoice(page);

    page.Group(Str(IDS_SCREEN_SAVER));
    page.Choice(Str(IDS_SCREEN_SAVER), Str(IDS_SCREEN_SAVER_DESC), L"desktop_20_regular", names, selected,
                [savers](int index)
                {
                    SetScreenSaver(index > 0 && index <= (int)savers.size() ? savers[index - 1].Path : std::wstring());
                }).Keywords = Str(IDS_LOCKSCREEN_KEYWORDS);
    if (selected == 0)
        return;
    page.Choice(Str(IDS_SCREEN_SAVER_WAIT), Str(IDS_SCREEN_SAVER_WAIT_DESC), L"clock_20_regular", waits, wait,
                [](int index)
                {
                    SystemParametersInfoW(SPI_SETSCREENSAVETIMEOUT, ScreenSaverMinutes[index] * 60, NULL,
                                          SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
                });
    page.Toggle(Str(IDS_SCREEN_SAVER_SECURE), Str(IDS_SCREEN_SAVER_SECURE_DESC), L"lock_closed_20_regular",
                secure != FALSE,
                [](int on)
                {
                    SystemParametersInfoW(SPI_SETSCREENSAVESECURE, on != 0, NULL, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
                });
    page.Button(Str(IDS_PREVIEW), Str(IDS_SCREEN_SAVER_PREVIEW_DESC), L"desktop_20_regular", Str(IDS_PREVIEW),
                [current](int) { Launch(current.c_str(), L"/s"); });
}

static void
SetTaskbarValue(LPCWSTR key, LPCWSTR value, DWORD data)
{
    WriteDword(HKEY_CURRENT_USER, key, value, data);
    BroadcastSetting(L"TraySettings");
}

static void
AddTaskbarToggle(PageBuilder &page, UINT title, UINT detail, LPCWSTR icon, LPCWSTR key, LPCWSTR value,
                 DWORD fallback, bool invert)
{
    DWORD data = ReadDword(HKEY_CURRENT_USER, key, value, fallback);
    std::wstring keyText = key, valueText = value;

    page.Toggle(Str(title), detail ? Str(detail) : std::wstring(), icon, invert ? data == 0 : data != 0,
                [keyText, valueText, invert](int on)
                {
                    SetTaskbarValue(keyText.c_str(), valueText.c_str(), invert ? !on : (on != 0));
                });
}

void
BuildTaskbar(PageBuilder &page)
{
    APPBARDATA bar = { sizeof(bar) };
    UINT_PTR state;

    bar.hWnd = FindWindowW(L"Shell_TrayWnd", NULL);
    state = page.Indexing ? 0 : SHAppBarMessage(ABM_GETSTATE, &bar);
    page.Group(Str(IDS_TASKBAR_BEHAVIORS));
    {
        std::vector<std::wstring> aligns;

        aligns.push_back(Str(IDS_CAPTION_ALIGN_LEFT));
        aligns.push_back(Str(IDS_CAPTION_ALIGN_CENTER));
        page.Choice(Str(IDS_TASKBAR_ALIGN), Str(IDS_TASKBAR_ALIGN_DESC), L"panel_bottom_20_regular", aligns,
                    ReadDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"TaskbarAl", 1) != 0 ? 1 : 0,
                    [](int index) { SetTaskbarValue(ADVANCED_KEY, L"TaskbarAl", index == 1); });
    }
    page.Toggle(Str(IDS_AUTOHIDE), Str(IDS_AUTOHIDE_DESC), L"panel_bottom_20_regular", (state & ABS_AUTOHIDE) != 0,
                [state](int on)
                {
                    APPBARDATA bar = { sizeof(bar) };
                    bar.hWnd = FindWindowW(L"Shell_TrayWnd", NULL);
                    bar.lParam = on ? (state | ABS_AUTOHIDE) : (state & ~ABS_AUTOHIDE);
                    SHAppBarMessage(ABM_SETSTATE, &bar);
                }).Enabled = page.Indexing || bar.hWnd != NULL;
    AddTaskbarToggle(page, IDS_LOCK_TASKBAR, IDS_LOCK_TASKBAR_DESC, L"lock_closed_20_regular", ADVANCED_KEY,
                     L"TaskbarSizeMove", 0, true);
    AddTaskbarToggle(page, IDS_SMALL_BUTTONS, 0, L"apps_20_regular", ADVANCED_KEY, L"TaskbarSmallIcons", 1, false);
    {
        DWORD glomLevel = ReadDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"TaskbarGlomLevel", 0);
        std::vector<std::wstring> modes;

        if (glomLevel > 2)
            glomLevel = ReadDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"TaskbarGlomming", 1) ? 0 : 2;
        modes.push_back(Str(IDS_COMBINE_ALWAYS));
        modes.push_back(Str(IDS_COMBINE_WHEN_FULL));
        modes.push_back(Str(IDS_COMBINE_NEVER));
        page.Choice(Str(IDS_COMBINE_BUTTONS), Str(IDS_COMBINE_BUTTONS_DESC), L"window_multiple_20_regular", modes,
                    glomLevel, [](int index)
                    {
                        WriteDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"TaskbarGlomLevel", index);
                        WriteDword(HKEY_CURRENT_USER, ADVANCED_KEY, L"TaskbarGlomming", index != 2);
                        BroadcastSetting(L"TraySettings");
                    });
    }
    AddTaskbarToggle(page, IDS_SHOW_DESKTOP_CORNER, IDS_SHOW_DESKTOP_CORNER_DESC, L"desktop_20_regular", ADVANCED_KEY,
                     L"TaskbarSd", 1, false);

    page.Group(Str(IDS_SYSTEM_TRAY));
    AddTaskbarToggle(page, IDS_SHOW_SECONDS, 0, L"clock_20_regular", ADVANCED_KEY, L"ShowSeconds", 0, false);
    AddTaskbarToggle(page, IDS_HIDE_INACTIVE_ICONS, IDS_HIDE_INACTIVE_ICONS_DESC, L"apps_list_20_regular", EXPLORER_KEY,
                     L"EnableAutoTray", 1, false);
}

static int CALLBACK
FontFamilyProc(const LOGFONTW *font, const TEXTMETRICW *metrics, DWORD type, LPARAM parameter)
{
    std::vector<std::pair<std::wstring, DWORD>> *families = (std::vector<std::pair<std::wstring, DWORD>> *)parameter;

    UNREFERENCED_PARAMETER(metrics);
    if (font->lfFaceName[0] == L'@')
        return 1;
    for (size_t i = 0; i < families->size(); i++)
    {
        if (!lstrcmpiW((*families)[i].first.c_str(), font->lfFaceName))
            return 1;
    }
    families->push_back(std::make_pair(std::wstring(font->lfFaceName), type));
    return 1;
}

static void
InstallFont(HWND owner)
{
    WCHAR file[MAX_PATH] = L"", fonts[MAX_PATH];
    std::wstring filter = Str(IDS_FONT_FILTER), target, name;
    OPENFILENAMEW ofn = { sizeof(ofn) };

    std::replace(filter.begin(), filter.end(), L'|', L'\0');
    filter.push_back(L'\0');
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = file;
    ofn.nMaxFile = _countof(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn) || FAILED(SHGetFolderPathW(NULL, CSIDL_FONTS, NULL, SHGFP_TYPE_CURRENT, fonts)))
        return;
    target = std::wstring(fonts) + L"\\" + PathFindFileNameW(file);
    if (!CopyFileW(file, target.c_str(), TRUE) && GetLastError() != ERROR_FILE_EXISTS)
    {
        ShowError(owner, GetLastError());
        return;
    }
    if (!AddFontResourceW(target.c_str()))
    {
        ShowError(owner, ERROR_INVALID_DATA);
        return;
    }
    name = PathFindFileNameW(file);
    name = name.substr(0, name.find_last_of(L'.')) + L" (TrueType)";
    if (!WriteString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", name.c_str(),
                     PathFindFileNameW(file)))
        ShowError(owner, ERROR_ACCESS_DENIED);
    SendMessageTimeoutW(HWND_BROADCAST, WM_FONTCHANGE, 0, 0, SMTO_ABORTIFHUNG, 2000, NULL);
}

void
BuildFonts(PageBuilder &page)
{
    SettingsHost *host = page.Host;
    std::vector<std::pair<std::wstring, DWORD>> families;
    LOGFONTW query = { };
    HDC dc;

    page.Group();
    page.Button(Str(IDS_INSTALL_FONT), Str(IDS_INSTALL_FONT_DESC), L"add_circle_20_regular", Str(IDS_BROWSE),
                [host](int) { InstallFont(host->Window()); });
    page.Link(Str(IDS_FONTS_FOLDER), Str(IDS_FONTS_FOLDER_DESC), L"folder_open_20_regular",
              [](int)
              {
                  WCHAR path[MAX_PATH];
                  if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_FONTS, NULL, SHGFP_TYPE_CURRENT, path)))
                      ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
              });
    if (page.Indexing)
        return;
    dc = GetDC(NULL);
    query.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(dc, &query, FontFamilyProc, (LPARAM)&families, 0);
    ReleaseDC(NULL, dc);
    std::sort(families.begin(), families.end(), [](const std::pair<std::wstring, DWORD> &a,
                                                   const std::pair<std::wstring, DWORD> &b)
              { return lstrcmpiW(a.first.c_str(), b.first.c_str()) < 0; });
    page.Group(Format(IDS_FONT_COUNT, (UINT)families.size()));
    for (size_t i = 0; i < families.size(); i++)
    {
        UINT type = (families[i].second & TRUETYPE_FONTTYPE) ? IDS_FONT_TRUETYPE :
                    ((families[i].second & RASTER_FONTTYPE) ? IDS_FONT_RASTER : IDS_FONT_VECTOR);
        page.Info(families[i].first, Str(type), L"text_font_20_regular");
    }
}
