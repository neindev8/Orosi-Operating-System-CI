/*
 * PROJECT:     Orosi ODBC Control Panel Applet
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     ODBC Data Source Administrator
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "odbccp32.h"

#include <winnls.h>
#include <winreg.h>
#include <winver.h>
#include <shlobj.h>
#include <odbcinst.h>
#include <strsafe.h>
#include <limits.h>

enum DsnKind { DSN_USER, DSN_SYSTEM, DSN_FILE };

#define MAX_DSN_NAME 32

typedef struct
{
    enum DsnKind kind;
    WCHAR name[MAX_DSN_NAME + 1];
    WCHAR description[256];
    WCHAR driver[256];
    BOOL isNew;
} DSN_EDIT;

static const WCHAR kOdbcIni[] = L"Software\\ODBC\\ODBC.INI";
static const WCHAR kSources[] = L"Software\\ODBC\\ODBC.INI\\ODBC Data Sources";
static const WCHAR kInst[] = L"SOFTWARE\\ODBC\\ODBCINST.INI";
static const WCHAR kDrivers[] = L"SOFTWARE\\ODBC\\ODBCINST.INI\\ODBC Drivers";

static HKEY
KindRoot(enum DsnKind kind)
{
    return kind == DSN_USER ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
}

static void
Message(HWND hwnd, UINT id, UINT flags)
{
    WCHAR title[128], text[256];

    LoadStringW(hApplet, IDS_ADMINTITLE, title, _countof(title));
    LoadStringW(hApplet, id, text, _countof(text));
    MessageBoxW(hwnd, text, title, flags);
}

static BOOL
DriverValue(LPCWSTR driver, LPCWSTR value, LPWSTR out, DWORD cch)
{
    WCHAR path[MAX_PATH];
    DWORD cb = cch * sizeof(WCHAR);

    if (FAILED(StringCchPrintfW(path, _countof(path), L"%s\\%s", kInst, driver)))
        return FALSE;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path, value, RRF_RT_REG_SZ, NULL, out, &cb) != ERROR_SUCCESS)
        return FALSE;
    return out[0] != L'\0';
}

static BOOL
HasSetup(LPCWSTR driver)
{
    WCHAR setup[MAX_PATH];
    return DriverValue(driver, L"Setup", setup, _countof(setup));
}

static void
FileDsnDir(LPWSTR dir, DWORD cch)
{
    DWORD cb = cch * sizeof(WCHAR);
    WCHAR raw[MAX_PATH];

    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ODBC\\ODBC.INI\\ODBC File DSN", L"DefaultDSNDir",
                     RRF_RT_REG_SZ, NULL, dir, &cb) == ERROR_SUCCESS && dir[0])
        return;
    ExpandEnvironmentStringsW(L"%CommonProgramFiles%\\ODBC\\Data Sources", raw, _countof(raw));
    StringCchCopyW(dir, cch, raw);
}

static BOOL
FileDsnPath(LPCWSTR name, LPWSTR path, DWORD cch)
{
    WCHAR dir[MAX_PATH];

    FileDsnDir(dir, _countof(dir));
    return SUCCEEDED(StringCchPrintfW(path, cch, L"%s\\%s.dsn", dir, name));
}

static BOOL
ValidName(LPCWSTR name)
{
    if (!name[0])
        return FALSE;
    for (; *name; name++)
    {
        if (wcschr(L"[]{}(),;?*=!@\\/:\"<>|", *name))
            return FALSE;
    }
    return TRUE;
}

static void
LoadEdit(DSN_EDIT *edit)
{
    WCHAR path[MAX_PATH];
    DWORD cb;

    if (edit->kind == DSN_FILE)
    {
        if (!FileDsnPath(edit->name, path, _countof(path)))
            return;
        GetPrivateProfileStringW(L"ODBC", L"DRIVER", L"", edit->driver, _countof(edit->driver), path);
        GetPrivateProfileStringW(L"ODBC", L"DESCRIPTION", L"", edit->description,
                                 _countof(edit->description), path);
        return;
    }

    cb = sizeof(edit->driver);
    RegGetValueW(KindRoot(edit->kind), kSources, edit->name, RRF_RT_REG_SZ, NULL, edit->driver, &cb);
    if (FAILED(StringCchPrintfW(path, _countof(path), L"%s\\%s", kOdbcIni, edit->name)))
        return;
    cb = sizeof(edit->description);
    RegGetValueW(KindRoot(edit->kind), path, L"Description", RRF_RT_REG_SZ, NULL, edit->description, &cb);
}

static BOOL
SetString(HKEY key, LPCWSTR name, LPCWSTR value)
{
    return RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value,
                          (DWORD)((wcslen(value) + 1) * sizeof(WCHAR))) == ERROR_SUCCESS;
}

static BOOL
RemoveDsn(enum DsnKind kind, LPCWSTR name)
{
    WCHAR path[MAX_PATH];
    HKEY key;
    LONG err;

    if (kind == DSN_FILE)
        return FileDsnPath(name, path, _countof(path)) && DeleteFileW(path);

    if (RegOpenKeyExW(KindRoot(kind), kSources, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return FALSE;
    err = RegDeleteValueW(key, name);
    RegCloseKey(key);
    if (err != ERROR_SUCCESS)
        return FALSE;
    if (FAILED(StringCchPrintfW(path, _countof(path), L"%s\\%s", kOdbcIni, name)))
        return FALSE;
    err = RegDeleteTreeW(KindRoot(kind), path);
    return err == ERROR_SUCCESS || err == ERROR_FILE_NOT_FOUND;
}

static BOOL
SaveDsn(const DSN_EDIT *edit, LPCWSTR oldName)
{
    WCHAR path[MAX_PATH], dll[MAX_PATH];
    HKEY key;
    BOOL ok;

    if (oldName && wcscmp(oldName, edit->name) != 0 && !RemoveDsn(edit->kind, oldName))
        return FALSE;

    if (edit->kind == DSN_FILE)
    {
        WCHAR dir[MAX_PATH];

        FileDsnDir(dir, _countof(dir));
        SHCreateDirectoryExW(NULL, dir, NULL);
        if (!FileDsnPath(edit->name, path, _countof(path)))
            return FALSE;
        return WritePrivateProfileStringW(L"ODBC", L"DRIVER", edit->driver, path) &&
               WritePrivateProfileStringW(L"ODBC", L"DESCRIPTION", edit->description, path);
    }

    if (RegCreateKeyExW(KindRoot(edit->kind), kSources, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) !=
        ERROR_SUCCESS)
        return FALSE;
    ok = SetString(key, edit->name, edit->driver);
    RegCloseKey(key);
    if (!ok || FAILED(StringCchPrintfW(path, _countof(path), L"%s\\%s", kOdbcIni, edit->name)))
        return FALSE;

    if (RegCreateKeyExW(KindRoot(edit->kind), path, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) !=
        ERROR_SUCCESS)
        return FALSE;
    if (!DriverValue(edit->driver, L"Driver", dll, _countof(dll)))
        dll[0] = L'\0';
    ok = SetString(key, L"Driver", dll) && SetString(key, L"Description", edit->description);
    RegCloseKey(key);
    return ok;
}

static INT_PTR CALLBACK
EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    DSN_EDIT *edit = (DSN_EDIT*)GetWindowLongPtrW(hwnd, DWLP_USER);

    switch (msg)
    {
        case WM_INITDIALOG:
            edit = (DSN_EDIT*)lParam;
            SetWindowLongPtrW(hwnd, DWLP_USER, lParam);
            SetDlgItemTextW(hwnd, IDC_DSNNAME, edit->name);
            SetDlgItemTextW(hwnd, IDC_DSNDESC, edit->description);
            SetDlgItemTextW(hwnd, IDC_DSNDRIVER, edit->driver);
            SendDlgItemMessageW(hwnd, IDC_DSNNAME, EM_LIMITTEXT, MAX_DSN_NAME, 0);
            SendDlgItemMessageW(hwnd, IDC_DSNDESC, EM_LIMITTEXT, _countof(edit->description) - 1, 0);
            return TRUE;

        case WM_COMMAND:
            if (LOWORD(wParam) == IDOK)
            {
                WCHAR oldName[_countof(edit->name)];

                StringCchCopyW(oldName, _countof(oldName), edit->name);
                GetDlgItemTextW(hwnd, IDC_DSNNAME, edit->name, _countof(edit->name));
                GetDlgItemTextW(hwnd, IDC_DSNDESC, edit->description, _countof(edit->description));
                if (!ValidName(edit->name))
                {
                    StringCchCopyW(edit->name, _countof(edit->name), oldName);
                    Message(hwnd, IDS_BADNAME, MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                if (!SaveDsn(edit, edit->isNew ? NULL : oldName))
                {
                    Message(hwnd, IDS_SAVEFAILED, MB_OK | MB_ICONERROR);
                    return TRUE;
                }
                EndDialog(hwnd, IDOK);
                return TRUE;
            }
            if (LOWORD(wParam) == IDCANCEL)
            {
                EndDialog(hwnd, IDCANCEL);
                return TRUE;
            }
            break;
    }
    return FALSE;
}

static void
AddColumn(HWND list, int index, UINT textId, int width)
{
    WCHAR text[64];
    LVCOLUMNW col = { 0 };

    LoadStringW(hApplet, textId, text, _countof(text));
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    col.pszText = text;
    col.cx = width;
    col.iSubItem = index;
    SendMessageW(list, LVM_INSERTCOLUMNW, index, (LPARAM)&col);
}

static void
AddRow(HWND list, LPCWSTR first, LPCWSTR second, LPCWSTR third)
{
    LVITEMW item = { 0 };
    int row;

    item.mask = LVIF_TEXT;
    item.iItem = INT_MAX;
    item.pszText = (LPWSTR)first;
    row = (int)SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&item);
    if (row < 0)
        return;
    item.iItem = row;
    item.iSubItem = 1;
    item.pszText = (LPWSTR)second;
    SendMessageW(list, LVM_SETITEMTEXTW, row, (LPARAM)&item);
    if (third)
    {
        item.iSubItem = 2;
        item.pszText = (LPWSTR)third;
        SendMessageW(list, LVM_SETITEMTEXTW, row, (LPARAM)&item);
    }
}

static void
FillDrivers(HWND list)
{
    WCHAR name[256];
    DWORD i, cchName, type;
    HKEY key;

    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDrivers, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    for (i = 0;; i++)
    {
        WCHAR file[MAX_PATH], date[64] = L"";
        WIN32_FILE_ATTRIBUTE_DATA attr;

        LONG rc;

        cchName = _countof(name);
        rc = RegEnumValueW(key, i, name, &cchName, NULL, &type, NULL, NULL);
        if (rc == ERROR_MORE_DATA)
            continue;
        if (rc != ERROR_SUCCESS)
            break;
        if (!DriverValue(name, L"Driver", file, _countof(file)))
            file[0] = L'\0';
        if (file[0] && GetFileAttributesExW(file, GetFileExInfoStandard, &attr))
        {
            SYSTEMTIME st;
            FILETIME local;

            FileTimeToLocalFileTime(&attr.ftLastWriteTime, &local);
            FileTimeToSystemTime(&local, &st);
            GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, date, _countof(date));
        }
        AddRow(list, name, file, date);
    }
    RegCloseKey(key);
}

static void
FillDsns(HWND list, enum DsnKind kind)
{
    WCHAR name[MAX_DSN_NAME + 1], driver[256];
    DWORD i, cchName, cbData, type;
    HKEY key;

    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);

    if (kind == DSN_FILE)
    {
        WCHAR dir[MAX_PATH], pattern[MAX_PATH];
        WIN32_FIND_DATAW fd;
        HANDLE find;

        FileDsnDir(dir, _countof(dir));
        if (FAILED(StringCchPrintfW(pattern, _countof(pattern), L"%s\\*.dsn", dir)))
            return;
        find = FindFirstFileW(pattern, &fd);
        if (find == INVALID_HANDLE_VALUE)
            return;
        do
        {
            DSN_EDIT edit = { DSN_FILE };
            WCHAR *dot = wcsrchr(fd.cFileName, L'.');

            if (dot)
                *dot = L'\0';
            if (FAILED(StringCchCopyW(edit.name, _countof(edit.name), fd.cFileName)))
                continue;
            LoadEdit(&edit);
            AddRow(list, edit.name, edit.driver, NULL);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        return;
    }

    if (RegOpenKeyExW(KindRoot(kind), kSources, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    for (i = 0;; i++)
    {
        LONG rc;

        cchName = _countof(name);
        cbData = sizeof(driver) - sizeof(WCHAR);
        rc = RegEnumValueW(key, i, name, &cchName, NULL, &type, (BYTE*)driver, &cbData);
        if (rc == ERROR_MORE_DATA)
            continue;
        if (rc != ERROR_SUCCESS)
            break;
        if (type != REG_SZ)
            continue;
        driver[cbData / sizeof(WCHAR)] = L'\0';
        AddRow(list, name, driver, NULL);
    }
    RegCloseKey(key);
}

static INT_PTR CALLBACK
SelectDriverProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    HWND list = GetDlgItem(hwnd, IDC_DRIVERLIST);

    switch (msg)
    {
        case WM_INITDIALOG:
            SetWindowLongPtrW(hwnd, DWLP_USER, lParam);
            SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
            AddColumn(list, 0, IDS_COLNAME, 220);
            AddColumn(list, 1, IDS_COLFILE, 180);
            FillDrivers(list);
            return TRUE;

        case WM_NOTIFY:
            if (((LPNMHDR)lParam)->idFrom == IDC_DRIVERLIST && ((LPNMHDR)lParam)->code == NM_DBLCLK)
                PostMessageW(hwnd, WM_COMMAND, IDOK, 0);
            break;

        case WM_COMMAND:
            if (LOWORD(wParam) == IDOK)
            {
                DSN_EDIT *edit = (DSN_EDIT*)GetWindowLongPtrW(hwnd, DWLP_USER);
                int sel = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
                LVITEMW item = { 0 };

                if (sel < 0)
                {
                    Message(hwnd, IDS_PICKDRIVER, MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
                item.pszText = edit->driver;
                item.cchTextMax = _countof(edit->driver);
                SendMessageW(list, LVM_GETITEMTEXTW, sel, (LPARAM)&item);
                EndDialog(hwnd, IDOK);
                return TRUE;
            }
            if (LOWORD(wParam) == IDCANCEL)
            {
                EndDialog(hwnd, IDCANCEL);
                return TRUE;
            }
            break;
    }
    return FALSE;
}

static BOOL
SelectedName(HWND list, LPWSTR name, int cch)
{
    LVITEMW item = { 0 };
    int sel = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);

    if (sel < 0)
        return FALSE;
    item.pszText = name;
    item.cchTextMax = cch;
    SendMessageW(list, LVM_GETITEMTEXTW, sel, (LPARAM)&item);
    return name[0] != L'\0';
}

static BOOL
SetupRequest(HWND hwnd, enum DsnKind kind, WORD user, WORD system, const DSN_EDIT *edit)
{
    WCHAR attrs[MAX_DSN_NAME + 8] = L"";

    if (kind == DSN_FILE || !HasSetup(edit->driver))
        return FALSE;
    if (edit->name[0])
        StringCchPrintfW(attrs, _countof(attrs) - 1, L"DSN=%s", edit->name);
    attrs[wcslen(attrs) + 1] = L'\0';
    SQLConfigDataSourceW(hwnd, kind == DSN_USER ? user : system, edit->driver, attrs);
    return TRUE;
}

static void
OnAdd(HWND page, enum DsnKind kind)
{
    DSN_EDIT edit = { kind };

    edit.isNew = TRUE;
    if (DialogBoxParamW(hApplet, MAKEINTRESOURCEW(IDD_SELDRIVER), page, SelectDriverProc, (LPARAM)&edit) != IDOK)
        return;
    if (!SetupRequest(page, kind, ODBC_ADD_DSN, ODBC_ADD_SYS_DSN, &edit))
        DialogBoxParamW(hApplet, MAKEINTRESOURCEW(IDD_DSNEDIT), page, EditProc, (LPARAM)&edit);
}

static void
OnConfigure(HWND page, enum DsnKind kind, LPCWSTR name)
{
    DSN_EDIT edit = { kind };

    StringCchCopyW(edit.name, _countof(edit.name), name);
    LoadEdit(&edit);
    if (!SetupRequest(page, kind, ODBC_CONFIG_DSN, ODBC_CONFIG_SYS_DSN, &edit))
        DialogBoxParamW(hApplet, MAKEINTRESOURCEW(IDD_DSNEDIT), page, EditProc, (LPARAM)&edit);
}

static void
OnRemove(HWND page, enum DsnKind kind, LPCWSTR name)
{
    WCHAR title[128], format[128], text[256];
    DSN_EDIT edit = { kind };

    LoadStringW(hApplet, IDS_ADMINTITLE, title, _countof(title));
    LoadStringW(hApplet, IDS_CONFIRMREMOVE, format, _countof(format));
    StringCchPrintfW(text, _countof(text), format, name);
    if (MessageBoxW(page, text, title, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;

    StringCchCopyW(edit.name, _countof(edit.name), name);
    LoadEdit(&edit);
    if (SetupRequest(page, kind, ODBC_REMOVE_DSN, ODBC_REMOVE_SYS_DSN, &edit))
        return;
    if (!RemoveDsn(kind, name))
        Message(page, IDS_SAVEFAILED, MB_OK | MB_ICONERROR);
}

static void
UpdateButtons(HWND page)
{
    BOOL any = SendDlgItemMessageW(page, IDC_DSNLIST, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) >= 0;

    EnableWindow(GetDlgItem(page, IDC_REMOVE), any);
    EnableWindow(GetDlgItem(page, IDC_CONFIGURE), any);
}

static INT_PTR CALLBACK
DsnPageProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    enum DsnKind kind = (enum DsnKind)GetWindowLongPtrW(hwnd, DWLP_USER);
    HWND list = GetDlgItem(hwnd, IDC_DSNLIST);
    WCHAR name[MAX_DSN_NAME + 1] = L"";

    switch (msg)
    {
        case WM_INITDIALOG:
        {
            WCHAR help[512];
            static const UINT helpIds[] = { IDS_HELPUSER, IDS_HELPSYSTEM, IDS_HELPFILE };

            kind = (enum DsnKind)((LPPROPSHEETPAGEW)lParam)->lParam;
            SetWindowLongPtrW(hwnd, DWLP_USER, kind);
            SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
            AddColumn(list, 0, IDS_COLNAME, 170);
            AddColumn(list, 1, IDS_COLDRIVER, 220);
            LoadStringW(hApplet, helpIds[kind], help, _countof(help));
            SetDlgItemTextW(hwnd, IDC_DSNHELP, help);
            FillDsns(list, kind);
            UpdateButtons(hwnd);
            return TRUE;
        }

        case WM_NOTIFY:
            if (((LPNMHDR)lParam)->idFrom == IDC_DSNLIST)
            {
                if (((LPNMHDR)lParam)->code == LVN_ITEMCHANGED)
                    UpdateButtons(hwnd);
                else if (((LPNMHDR)lParam)->code == NM_DBLCLK && SelectedName(list, name, _countof(name)))
                {
                    OnConfigure(hwnd, kind, name);
                    FillDsns(list, kind);
                    UpdateButtons(hwnd);
                }
            }
            break;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDC_ADD:
                    OnAdd(hwnd, kind);
                    break;
                case IDC_REMOVE:
                    if (!SelectedName(list, name, _countof(name)))
                        return TRUE;
                    OnRemove(hwnd, kind, name);
                    break;
                case IDC_CONFIGURE:
                    if (!SelectedName(list, name, _countof(name)))
                        return TRUE;
                    OnConfigure(hwnd, kind, name);
                    break;
                default:
                    return FALSE;
            }
            FillDsns(list, kind);
            UpdateButtons(hwnd);
            return TRUE;
    }
    return FALSE;
}

static INT_PTR CALLBACK
DriversPageProc(HWND hwnd, UINT msg, [[maybe_unused]] WPARAM wParam, [[maybe_unused]] LPARAM lParam)
{
    if (msg == WM_INITDIALOG)
    {
        HWND list = GetDlgItem(hwnd, IDC_DRIVERLIST);

        SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
        AddColumn(list, 0, IDS_COLNAME, 170);
        AddColumn(list, 1, IDS_COLFILE, 170);
        AddColumn(list, 2, IDS_COLDATE, 80);
        FillDrivers(list);
        return TRUE;
    }
    return FALSE;
}

static void
GetFileVersionText(LPCWSTR path, LPWSTR text, size_t cch)
{
    DWORD size, handle;
    void *data;
    VS_FIXEDFILEINFO *info;
    UINT len;

    text[0] = L'\0';
    size = path[0] ? GetFileVersionInfoSizeW(path, &handle) : 0;
    if (!size)
        return;
    data = HeapAlloc(GetProcessHeap(), 0, size);
    if (!data)
        return;
    if (GetFileVersionInfoW(path, 0, size, data) &&
        VerQueryValueW(data, L"\\", (void **)&info, &len) && len >= sizeof(*info))
    {
        StringCchPrintfW(text, cch, L"%u.%u.%u.%u",
                         HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                         HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    }
    HeapFree(GetProcessHeap(), 0, data);
}

static INT_PTR CALLBACK
AboutPageProc(HWND hwnd, UINT msg, [[maybe_unused]] WPARAM wParam, [[maybe_unused]] LPARAM lParam)
{
    if (msg == WM_INITDIALOG)
    {
        static const LPCWSTR files[] = { L"odbc32.dll", L"odbccp32.dll", L"odbccp32.cpl" };
        HWND list = GetDlgItem(hwnd, IDC_ABOUTLIST);
        size_t i;

        SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
        AddColumn(list, 0, IDS_COLFILE, 140);
        AddColumn(list, 1, IDS_COLVERSION, 80);
        AddColumn(list, 2, IDS_COLPATH, 250);
        for (i = 0; i < _countof(files); i++)
        {
            WCHAR path[MAX_PATH];
            WCHAR version[64];

            if (!SearchPathW(NULL, files[i], NULL, _countof(path), path, NULL))
                path[0] = L'\0';
            GetFileVersionText(path, version, _countof(version));
            AddRow(list, files[i], version, path);
        }
        SendMessageW(list, LVM_SETCOLUMNWIDTH, 2, MAKELPARAM(LVSCW_AUTOSIZE_USEHEADER, 0));
        return TRUE;
    }
    return FALSE;
}

void
ShowAdministrator(HWND parent)
{
    static const struct { UINT dialog; DLGPROC proc; LPARAM param; } pages[] =
    {
        { IDD_DSNPAGE, DsnPageProc, DSN_USER },
        { IDD_DSNPAGE, DsnPageProc, DSN_SYSTEM },
        { IDD_DSNPAGE, DsnPageProc, DSN_FILE },
        { IDD_DRIVERS, DriversPageProc, 0 },
        { IDD_ABOUT, AboutPageProc, 0 },
    };
    static const UINT titles[] = { IDS_TABUSER, IDS_TABSYSTEM, IDS_TABFILE, IDS_TABDRIVERS, IDS_TABABOUT };
    PROPSHEETPAGEW psp[_countof(pages)];
    PROPSHEETHEADERW psh = { 0 };
    size_t i;

    ZeroMemory(psp, sizeof(psp));
    for (i = 0; i < _countof(pages); i++)
    {
        psp[i].dwSize = sizeof(psp[i]);
        psp[i].dwFlags = PSP_USETITLE;
        psp[i].hInstance = hApplet;
        psp[i].pszTemplate = MAKEINTRESOURCEW(pages[i].dialog);
        psp[i].pfnDlgProc = pages[i].proc;
        psp[i].pszTitle = MAKEINTRESOURCEW(titles[i]);
        psp[i].lParam = pages[i].param;
    }

    psh.dwSize = sizeof(psh);
    psh.dwFlags = PSH_PROPSHEETPAGE | PSH_NOAPPLYNOW | PSH_USEICONID;
    psh.hwndParent = parent;
    psh.hInstance = hApplet;
    psh.pszIcon = MAKEINTRESOURCEW(IDI_CPLODBC);
    psh.pszCaption = MAKEINTRESOURCEW(IDS_ADMINTITLE);
    psh.nPages = _countof(pages);
    psh.ppsp = psp;
    PropertySheetW(&psh);
}
