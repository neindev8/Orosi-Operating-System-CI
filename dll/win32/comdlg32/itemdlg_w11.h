/*
 * Orosi: the Windows 11 Common Item Dialog frame of the item dialog (itemdlg.c includes this after FileDialogImpl).
 * The navigation row (back, forward, up, the address crumbs, refresh, search), the command row (Organize, New folder,
 * view, help), the navigation pane (the shell NamespaceTreeControl, as File Explorer) and the light/dark theme.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <dwmapi.h>
#include <uxtheme.h>
#include <knownfolders.h>
#include <windowsx.h>
#include <strsafe.h>

#define W11_REFRESHBAR     0x5a02
#define W11_SEARCH         0x5a03
#define W11_COMMANDS       0x5a04
#define W11_VIEWBAR        0x5a05
#define W11_CRUMB_TEXT     64
#define W11_REFRESH        0x5a21
#define W11_ORGANIZE       0x5a22
#define W11_NEWFOLDER      0x5a23
#define W11_VIEWMODE       0x5a24
#define W11_HELP           0x5a25
#define W11_PROPERTIES     0x5a26
#define W11_VIEW_FIRST     0x5a30 /* + FOLDERVIEWMODE */
#define W11_HIDEFOLDERS    0x5a40
#define W11_NAVPANE_WIDTH  154
#define W11_CRUMB_MAX      16
#define W11_DWMWA_DARK     20
#ifndef TBCDRF_USECDCOLORS
#define TBCDRF_USECDCOLORS 0x00800000
#endif

static IFolderView *w11_folder_view(FileDialogImpl *This);
static void update_layout(FileDialogImpl *This);

static inline FileDialogImpl *impl_from_w11_events(INameSpaceTreeControlEvents *iface)
{
    return CONTAINING_RECORD(iface, FileDialogImpl, w11_events);
}

static int w11_px(FileDialogImpl *This, int n)
{
    return MulDiv(n, This->dpi_x ? This->dpi_x : USER_DEFAULT_SCREEN_DPI, USER_DEFAULT_SCREEN_DPI);
}

static BOOL w11_dark_mode(void)
{
    DWORD light = 1, size = sizeof(light);
    HIGHCONTRASTW hc = { sizeof(hc) };

    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0);
    if (hc.dwFlags & HCF_HIGHCONTRASTON)
        return FALSE;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    return light == 0;
}

static COLORREF w11_text_color(FileDialogImpl *This)
{
    return This->w11_dark ? RGB(245, 245, 245) : RGB(0, 0, 0);
}

static COLORREF w11_bg_color(FileDialogImpl *This)
{
    return This->w11_dark ? RGB(32, 32, 32) : GetSysColor(COLOR_3DFACE);
}

static COLORREF w11_field_color(FileDialogImpl *This)
{
    return This->w11_dark ? RGB(43, 43, 43) : RGB(255, 255, 255);
}

/* INameSpaceTreeControlEvents: a click in the navigation pane browses the view there */
static HRESULT WINAPI w11ev_QueryInterface(INameSpaceTreeControlEvents *iface, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_INameSpaceTreeControlEvents))
    {
        *ppv = iface;
        INameSpaceTreeControlEvents_AddRef(iface);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI w11ev_AddRef(INameSpaceTreeControlEvents *iface)
{
    return IFileDialog2_AddRef(&impl_from_w11_events(iface)->IFileDialog2_iface);
}

static ULONG WINAPI w11ev_Release(INameSpaceTreeControlEvents *iface)
{
    return IFileDialog2_Release(&impl_from_w11_events(iface)->IFileDialog2_iface);
}

static HRESULT WINAPI w11ev_OnItemClick(INameSpaceTreeControlEvents *iface, IShellItem *psi, NSTCEHITTEST hit, NSTCECLICKTYPE click)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnPropertyItemCommit(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnItemStateChanging(INameSpaceTreeControlEvents *iface, IShellItem *psi, NSTCITEMSTATE mask, NSTCITEMSTATE state)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnItemStateChanged(INameSpaceTreeControlEvents *iface, IShellItem *psi, NSTCITEMSTATE mask, NSTCITEMSTATE state)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnSelectionChanged(INameSpaceTreeControlEvents *iface, IShellItemArray *psia)
{
    FileDialogImpl *This = impl_from_w11_events(iface);
    IShellItem *psi;
    SFGAOF attr = 0;

    if (This->w11_syncing || !This->peb || !psia)
        return S_OK;
    if (FAILED(IShellItemArray_GetItemAt(psia, 0, &psi)))
        return S_OK;
    if (SUCCEEDED(IShellItem_GetAttributes(psi, SFGAO_FOLDER, &attr)) && (attr & SFGAO_FOLDER))
        IExplorerBrowser_BrowseToObject(This->peb, (IUnknown *)psi, SBSP_DEFBROWSER);
    IShellItem_Release(psi);
    return S_OK;
}

static HRESULT WINAPI w11ev_OnKeyboardInput(INameSpaceTreeControlEvents *iface, UINT msg, WPARAM wparam, LPARAM lparam)
{
    return S_FALSE;
}

static HRESULT WINAPI w11ev_OnBeforeExpand(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnAfterExpand(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnBeginLabelEdit(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_FALSE;
}

static HRESULT WINAPI w11ev_OnEndLabelEdit(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnGetToolTip(INameSpaceTreeControlEvents *iface, IShellItem *psi, LPWSTR tip, int cch)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI w11ev_OnBeforeItemDelete(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnItemAdded(INameSpaceTreeControlEvents *iface, IShellItem *psi, BOOL root)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnItemDeleted(INameSpaceTreeControlEvents *iface, IShellItem *psi, BOOL root)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnBeforeContextMenu(INameSpaceTreeControlEvents *iface, IShellItem *psi, REFIID riid, void **ppv)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI w11ev_OnAfterContextMenu(INameSpaceTreeControlEvents *iface, IShellItem *psi, IContextMenu *pcm, REFIID riid, void **ppv)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI w11ev_OnBeforeStateImageChange(INameSpaceTreeControlEvents *iface, IShellItem *psi)
{
    return S_OK;
}

static HRESULT WINAPI w11ev_OnGetDefaultIconIndex(INameSpaceTreeControlEvents *iface, IShellItem *psi, int *def, int *open)
{
    return E_NOTIMPL;
}

static const INameSpaceTreeControlEventsVtbl w11_events_vtbl =
{
    w11ev_QueryInterface, w11ev_AddRef, w11ev_Release,
    w11ev_OnItemClick, w11ev_OnPropertyItemCommit, w11ev_OnItemStateChanging, w11ev_OnItemStateChanged,
    w11ev_OnSelectionChanged, w11ev_OnKeyboardInput, w11ev_OnBeforeExpand, w11ev_OnAfterExpand,
    w11ev_OnBeginLabelEdit, w11ev_OnEndLabelEdit, w11ev_OnGetToolTip, w11ev_OnBeforeItemDelete,
    w11ev_OnItemAdded, w11ev_OnItemDeleted, w11ev_OnBeforeContextMenu, w11ev_OnAfterContextMenu,
    w11ev_OnBeforeStateImageChange, w11ev_OnGetDefaultIconIndex
};

/* the edit shows while it has focus or text; otherwise the dialog paints the cue in the field */
static void w11_cue_update(FileDialogImpl *This, HWND edit)
{
    if (!This)
        return;
    if (GetWindowTextLengthW(edit) == 0 && GetFocus() != edit)
    {
        ShowWindow(edit, SW_HIDE);
        InvalidateRect(This->dlg_hwnd, &This->w11_search_rc, TRUE);
    }
}

static LRESULT CALLBACK w11_search_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR ref)
{
    FileDialogImpl *This = (FileDialogImpl *)ref;
    LRESULT result;

    result = DefSubclassProc(hwnd, msg, wparam, lparam);
    if (msg == WM_KILLFOCUS)
        w11_cue_update(This, hwnd);
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(hwnd, w11_search_proc, id);
    return result;
}

static HWND w11_toolbar(FileDialogImpl *This, HWND parent, UINT id, DWORD extra)
{
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL,
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_TOOLTIPS |
                              CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN | extra,
                              0, 0, 0, 0, parent, (HMENU)(UINT_PTR)id, COMDLG32_hInstance, NULL);
    if (!tb)
        return NULL;
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(tb, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS | TBSTYLE_EX_DRAWDDARROWS);
    SendMessageW(tb, TB_SETMAXTEXTROWS, 1, 0);
    SendMessageW(tb, TB_SETBITMAPSIZE, 0, MAKELPARAM(16, 16));
    SendMessageW(tb, WM_SETFONT, (WPARAM)This->w11_font, FALSE);
    return tb;
}

static void w11_load(UINT id, WCHAR *text, int count)
{
    if (!LoadStringW(COMDLG32_hInstance, id, text, count))
        text[0] = 0;
}

/* wide enough for either text of the folders toggle, so it keeps its size when clicked */
static int w11_hidefolders_width(FileDialogImpl *This)
{
    static const UINT ids[] = { IDS_HIDE_FOLDERS, IDS_BROWSE_FOLDERS };
    int width = w11_px(This, 100);
    HFONT font = (HFONT)SendMessageW(This->w11_hidefolders, WM_GETFONT, 0, 0);
    HDC dc = GetDC(This->w11_hidefolders);
    HGDIOBJ old = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    WCHAR text[64];
    SIZE size;
    UINT i;

    for (i = 0; i < ARRAY_SIZE(ids); i++)
    {
        w11_load(ids[i], text, ARRAY_SIZE(text));
        if (GetTextExtentPoint32W(dc, text, lstrlenW(text), &size))
            width = max(width, size.cx + w11_px(This, 24));
    }
    SelectObject(dc, old);
    ReleaseDC(This->w11_hidefolders, dc);
    return width;
}

static void w11_text_button(HWND tb, int id, const WCHAR *text, BYTE style)
{
    TBBUTTON b;

    memset(&b, 0, sizeof(b));
    b.iBitmap = I_IMAGENONE;
    b.idCommand = id;
    b.fsState = TBSTATE_ENABLED;
    b.fsStyle = BTNS_SHOWTEXT | BTNS_AUTOSIZE | style;
    /* the string pool of the toolbar: a double-NUL terminated string */
    {
        WCHAR pool[260];
        int n = lstrlenW(text);
        if (n > 257) n = 257;
        memcpy(pool, text, n * sizeof(WCHAR));
        pool[n] = 0;
        pool[n + 1] = 0;
        b.iString = SendMessageW(tb, TB_ADDSTRINGW, 0, (LPARAM)pool);
    }
    SendMessageW(tb, TB_ADDBUTTONSW, 1, (LPARAM)&b);
}

static void w11_image_button(HWND tb, int id, int image, BYTE style)
{
    TBBUTTON b;

    memset(&b, 0, sizeof(b));
    b.iBitmap = image;
    b.idCommand = id;
    b.fsState = TBSTATE_ENABLED;
    b.fsStyle = style;
    SendMessageW(tb, TB_ADDBUTTONSW, 1, (LPARAM)&b);
}

static void w11_apply_theme(FileDialogImpl *This)
{
    HWND hwnd = This->dlg_hwnd, tree, c;
    BOOL dark = This->w11_dark;
    const WCHAR *theme = dark ? L"DarkMode_Explorer" : L"Explorer";
    static const int ids[] = { W11_SEARCH, W11_REFRESHBAR, W11_COMMANDS, W11_VIEWBAR, IDC_NAV_TOOLBAR,
                               IDC_FILENAME, IDC_FILETYPE, IDOK, IDCANCEL };
    UINT i;

    DwmSetWindowAttribute(hwnd, W11_DWMWA_DARK, &dark, sizeof(dark));
    for (i = 0; i < ARRAY_SIZE(ids); i++)
        if ((c = GetDlgItem(hwnd, ids[i])))
            SetWindowTheme(c, theme, NULL);
    tree = This->w11_navpane ? FindWindowExW(This->w11_navpane, NULL, WC_TREEVIEWW, NULL) : NULL;
    if (tree)
    {
        SetWindowTheme(tree, theme, NULL);
        TreeView_SetBkColor(tree, w11_bg_color(This));
        TreeView_SetTextColor(tree, w11_text_color(This));
        TreeView_SetItemHeight(tree, max(w11_px(This, 26), TreeView_GetItemHeight(tree)));
    }
}

static void w11_set_fonts(FileDialogImpl *This)
{
    static const int ids[] = { IDC_FILENAME, IDC_FILETYPE, IDC_FILENAMESTATIC, IDOK, IDCANCEL, W11_SEARCH };
    UINT i;
    HWND c;

    for (i = 0; i < ARRAY_SIZE(ids); i++)
        if ((c = GetDlgItem(This->dlg_hwnd, ids[i])))
            SendMessageW(c, WM_SETFONT, (WPARAM)This->w11_font, TRUE);
}

static void w11_create(FileDialogImpl *This, HWND hwnd)
{
    WCHAR text[64];
    static const KNOWNFOLDERID *const roots[] =
    {
        &FOLDERID_Desktop, &FOLDERID_Downloads, &FOLDERID_Documents, &FOLDERID_Pictures, &FOLDERID_Music,
        &FOLDERID_Videos, &FOLDERID_ComputerFolder, &FOLDERID_NetworkFolder
    };
    LOGFONTW lf;
    RECT rc = { 0, 0, 0, 0 };
    TBADDBITMAP tbab;
    IOleWindow *window;
    int std_images, view_images;
    UINT i;

    This->w11_events.lpVtbl = &w11_events_vtbl;
    This->w11_nstc = NULL;
    This->w11_navpane = This->w11_refreshbar = NULL;
    This->w11_cuewnd = NULL;
    This->w11_search = This->w11_commands = This->w11_viewbar = NULL;
    SetRectEmpty(&This->w11_addr_rc);
    SetRectEmpty(&This->w11_search_rc);
    This->w11_cue[0] = 0;
    This->w11_cookie = 0;
    This->w11_crumb_count = 0;
    This->w11_syncing = FALSE;
    This->w11_viewmode = FVM_DETAILS;
    This->w11_dark = w11_dark_mode();
    This->w11_bg = CreateSolidBrush(w11_bg_color(This));
    This->w11_field = CreateSolidBrush(w11_field_color(This));
    This->w11_line = CreateSolidBrush(This->w11_dark ? RGB(70, 70, 70) : RGB(200, 200, 200));

    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -MulDiv(9, This->dpi_y ? This->dpi_y : USER_DEFAULT_SCREEN_DPI, 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lstrcpyW(lf.lfFaceName, L"Segoe UI");
    This->w11_font = CreateFontIndirectW(&lf);

    /* The address bar: a frame, the crumbs on it, the refresh button, the search box */
    This->w11_refreshbar = w11_toolbar(This, hwnd, W11_REFRESHBAR, 0);
    tbab.hInst = HINST_COMMCTRL;
    tbab.nID = IDB_STD_SMALL_COLOR;
    std_images = (int)SendMessageW(This->w11_refreshbar, TB_ADDBITMAP, 0, (LPARAM)&tbab);
    w11_image_button(This->w11_refreshbar, W11_REFRESH, std_images + STD_REDOW, BTNS_BUTTON);
    SendMessageW(This->w11_refreshbar, TB_AUTOSIZE, 0, 0);
    This->w11_search = CreateWindowExW(0, WC_EDITW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP | ES_AUTOHSCROLL,
                                       0, 0, 0, 0, hwnd, (HMENU)W11_SEARCH, COMDLG32_hInstance, NULL);
    SetWindowSubclass(This->w11_search, w11_search_proc, 1, (DWORD_PTR)This);
    ShowWindow(This->w11_search, SW_HIDE);
    w11_load(IDS_SEARCH, This->w11_cue, ARRAY_SIZE(This->w11_cue));

    /* The command row: Organize, New folder; the view and help buttons at the right */
    This->w11_commands = w11_toolbar(This, hwnd, W11_COMMANDS, TBSTYLE_LIST);
    w11_load(IDS_ORGANIZE, text, ARRAY_SIZE(text));
    w11_text_button(This->w11_commands, W11_ORGANIZE, text, BTNS_WHOLEDROPDOWN);
    w11_load(IDS_NEW_FOLDER, text, ARRAY_SIZE(text));
    w11_text_button(This->w11_commands, W11_NEWFOLDER, text, BTNS_BUTTON);
    SendMessageW(This->w11_commands, TB_AUTOSIZE, 0, 0);
    This->w11_viewbar = w11_toolbar(This, hwnd, W11_VIEWBAR, 0);
    tbab.nID = IDB_VIEW_SMALL_COLOR;
    view_images = (int)SendMessageW(This->w11_viewbar, TB_ADDBITMAP, 0, (LPARAM)&tbab);
    tbab.nID = IDB_STD_SMALL_COLOR;
    std_images = (int)SendMessageW(This->w11_viewbar, TB_ADDBITMAP, 0, (LPARAM)&tbab);
    w11_image_button(This->w11_viewbar, W11_VIEWMODE, view_images + VIEW_DETAILS, BTNS_WHOLEDROPDOWN);
    w11_image_button(This->w11_viewbar, W11_HELP, std_images + STD_HELP, BTNS_BUTTON);
    SendMessageW(This->w11_viewbar, TB_AUTOSIZE, 0, 0);

    /* The navigation pane: the shell tree of File Explorer */
    if (SUCCEEDED(CoCreateInstance(&CLSID_NamespaceTreeControl, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_INameSpaceTreeControl, (void **)&This->w11_nstc)))
    {
        if (SUCCEEDED(INameSpaceTreeControl_Initialize(This->w11_nstc, hwnd, &rc,
                                                        NSTCS_HASEXPANDOS | NSTCS_ROOTHASEXPANDO | /* no NSTCS_SINGLECLICKEXPAND: the Windows 11 behaviour, as the cabinet */
                                                        NSTCS_FULLROWSELECT | NSTCS_SHOWSELECTIONALWAYS | NSTCS_AUTOHSCROLL)))
        {
            INameSpaceTreeControl_SetTheme(This->w11_nstc, L"Explorer");
            for (i = 0; i < ARRAY_SIZE(roots); i++)
            {
                IShellItem *item;
                if (SUCCEEDED(SHGetKnownFolderItem(roots[i], KF_FLAG_DEFAULT, NULL, &IID_IShellItem, (void **)&item)))
                {
                    INameSpaceTreeControl_AppendRoot(This->w11_nstc, item,
                                                     i < 6 ? 0 : SHCONTF_FOLDERS | SHCONTF_NAVIGATION_ENUM,
                                                     NSTCRS_VISIBLE, NULL);
                    IShellItem_Release(item);
                }
            }
            INameSpaceTreeControl_TreeAdvise(This->w11_nstc, (IUnknown *)&This->w11_events, &This->w11_cookie);
            if (SUCCEEDED(INameSpaceTreeControl_QueryInterface(This->w11_nstc, &IID_IOleWindow, (void **)&window)))
            {
                IOleWindow_GetWindow(window, &This->w11_navpane);
                IOleWindow_Release(window);
            }
        }
        else
        {
            INameSpaceTreeControl_Release(This->w11_nstc);
            This->w11_nstc = NULL;
        }
    }

    /* Windows 11: the "Hide Folders" / "Browse Folders" toggle at the left of the button row */
    This->w11_folders_hidden = FALSE;
    This->w11_savedh = 0;
    This->w11_hidefolders = NULL;
    w11_load(IDS_HIDE_FOLDERS, text, ARRAY_SIZE(text));
    if (This->dlg_type == ITEMDLG_TYPE_SAVE) /* the Win11 Open dialog has no such button */
        This->w11_hidefolders = CreateWindowExW(0, WC_BUTTONW, text,
                                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                0, 0, 0, 0, hwnd, (HMENU)W11_HIDEFOLDERS, COMDLG32_hInstance, NULL);
    if (This->w11_hidefolders)
        SendMessageW(This->w11_hidefolders, WM_SETFONT, SendMessageW(GetDlgItem(hwnd, IDCANCEL), WM_GETFONT, 0, 0), 0);

    w11_set_fonts(This);
    w11_apply_theme(This);
}

static void w11_destroy(FileDialogImpl *This)
{
    UINT i;

    if (This->w11_nstc)
    {
        if (This->w11_cookie)
            INameSpaceTreeControl_TreeUnadvise(This->w11_nstc, This->w11_cookie);
        INameSpaceTreeControl_Release(This->w11_nstc);
        This->w11_nstc = NULL;
        This->w11_navpane = NULL;
    }
    for (i = 0; i < This->w11_crumb_count; i++)
        IShellItem_Release(This->w11_crumbs[i]);
    This->w11_crumb_count = 0;
    if (This->w11_bg) DeleteObject(This->w11_bg);
    if (This->w11_field) DeleteObject(This->w11_field);
    if (This->w11_line) DeleteObject(This->w11_line);
    if (This->w11_font) DeleteObject(This->w11_font);
    This->w11_bg = This->w11_field = This->w11_line = NULL;
    This->w11_font = NULL;
}

/* The crumbs: the last three levels of the current folder, « for the rest; the search box names the folder */
static void w11_update_address(FileDialogImpl *This)
{
    WCHAR text[64];
    IShellItem *chain[W11_CRUMB_MAX], *cur;
    UINT n = 0, i, shown;
    LPWSTR name;

    if (!This->dlg_hwnd)
        return;
    for (i = 0; i < This->w11_crumb_count; i++)
        IShellItem_Release(This->w11_crumbs[i]);
    This->w11_crumb_count = 0;

    cur = This->psi_folder;
    if (!cur)
    {
        /* before the first navigation event: the folder of the view */
        IFolderView *fv = w11_folder_view(This);
        if (fv)
        {
            if (FAILED(IFolderView_GetFolder(fv, &IID_IShellItem, (void **)&cur)))
                cur = NULL;
            IFolderView_Release(fv);
        }
        if (!cur)
            return;
    }
    else
        IShellItem_AddRef(cur);
    while (cur && n < W11_CRUMB_MAX)
    {
        IShellItem *parent = NULL;
        chain[n++] = cur;
        if (FAILED(IShellItem_GetParent(cur, &parent)))
            parent = NULL;
        cur = parent;
    }
    if (cur)
        IShellItem_Release(cur);

    shown = min(n, 3);
    if (n > shown)
    {
        /* « goes one level above the shown crumbs */
        This->w11_crumbs[This->w11_crumb_count] = chain[shown];
        IShellItem_AddRef(chain[shown]);
        lstrcpyW(This->w11_crumb_text[This->w11_crumb_count], L"\x00ab");
        This->w11_crumb_count++;
    }
    for (i = shown; i > 0; i--)
    {
        IShellItem *item = chain[i - 1];
        if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &name)))
        {
            This->w11_crumbs[This->w11_crumb_count] = item;
            IShellItem_AddRef(item);
            lstrcpynW(This->w11_crumb_text[This->w11_crumb_count], name, W11_CRUMB_TEXT);
            This->w11_crumb_count++;
            if (i == 1)
            {
                w11_load(IDS_SEARCH_IN, text, ARRAY_SIZE(text));
                _snwprintf(This->w11_cue, ARRAY_SIZE(This->w11_cue) - 1, text, name);
                This->w11_cue[ARRAY_SIZE(This->w11_cue) - 1] = 0;
                InvalidateRect(This->dlg_hwnd, &This->w11_search_rc, TRUE);
            }
            CoTaskMemFree(name);
        }
    }
    for (i = 0; i < n; i++)
        IShellItem_Release(chain[i]);
    InvalidateRect(This->dlg_hwnd, &This->w11_addr_rc, TRUE);
}

/* The crumbs in the address field: name › name › name; the rects stay for the clicks */
static void w11_draw_crumbs(FileDialogImpl *This, HDC dc)
{
    RECT field = This->w11_addr_rc, rc;
    SIZE size;
    HFONT old;
    UINT i;
    int x, pad = w11_px(This, 8), gap = w11_px(This, 6);

    if (IsRectEmpty(&field))
        return;
    old = (HFONT)SelectObject(dc, This->w11_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, w11_text_color(This));
    x = field.left + pad;
    for (i = 0; i < This->w11_crumb_count; i++)
    {
        const WCHAR *text = This->w11_crumb_text[i];
        GetTextExtentPoint32W(dc, text, lstrlenW(text), &size);
        SetRect(&rc, x, field.top, x + size.cx + gap, field.bottom);
        if (rc.right > field.right - pad)
            rc.right = field.right - pad;
        This->w11_crumb_rc[i] = rc;
        rc.left += gap / 2;
        DrawTextW(dc, text, -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
        x = This->w11_crumb_rc[i].right + gap;
        if (i + 1 < This->w11_crumb_count)
        {
            SetRect(&rc, x, field.top, x + w11_px(This, 10), field.bottom);
            DrawTextW(dc, L"\x203a", -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
            x = rc.right + gap;
        }
        if (x >= field.right - pad)
            break;
    }
    SelectObject(dc, old);
}

/* A click on a crumb browses there: TRUE when handled */
static BOOL w11_on_lbuttondown(FileDialogImpl *This, LPARAM lparam)
{
    POINT pt = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
    UINT i;

    if (!This)
        return FALSE;
    if (PtInRect(&This->w11_search_rc, pt) && This->w11_search)
    {
        ShowWindow(This->w11_search, SW_SHOW);
        SetFocus(This->w11_search);
        InvalidateRect(This->dlg_hwnd, &This->w11_search_rc, TRUE);
        return TRUE;
    }
    if (!PtInRect(&This->w11_addr_rc, pt))
        return FALSE;
    for (i = 0; i < This->w11_crumb_count; i++)
        if (PtInRect(&This->w11_crumb_rc[i], pt) && This->peb)
        {
            IExplorerBrowser_BrowseToObject(This->peb, (IUnknown *)This->w11_crumbs[i], SBSP_DEFBROWSER);
            return TRUE;
        }
    return TRUE;
}

/* After a navigation: the crumbs, and the navigation pane follows the folder when it is in the tree */
static void w11_folder_changed(FileDialogImpl *This)
{
    if (!This->dlg_hwnd)
        return;
    w11_update_address(This);
    if (This->w11_nstc && This->psi_folder)
    {
        This->w11_syncing = TRUE;
        INameSpaceTreeControl_SetItemState(This->w11_nstc, This->psi_folder, NSTCIS_SELECTED, NSTCIS_SELECTED);
        This->w11_syncing = FALSE;
    }
}

/* The navigation and command rows; toolbar_rc comes back as the band they take (its bottom is the body top) */
static void w11_layout_top(FileDialogImpl *This, const RECT *dialog, RECT *band)
{
    HWND nav = GetDlgItem(This->dlg_hwnd, IDC_NAV_TOOLBAR);
    int pad = w11_px(This, 8), gap = w11_px(This, 6), row = w11_px(This, 30), search_w = w11_px(This, 210);
    int y = pad, x = pad, nav_w = 0, refresh_w = w11_px(This, 30), cmd_w = 0, view_w = 0;
    SIZE size;
    RECT r;
    HDWP hdwp;

    if (This->w11_folders_hidden)
    {
        /* Hide Folders: the address, search and command rows are gone */
        SetRectEmpty(&This->w11_addr_rc);
        SetRectEmpty(&This->w11_search_rc);
        SetRect(band, dialog->left, dialog->top, dialog->right, dialog->top);
        InvalidateRect(This->dlg_hwnd, NULL, TRUE);
        return;
    }
    hdwp = BeginDeferWindowPos(9);

    if (nav)
    {
        SendMessageW(nav, TB_GETMAXSIZE, 0, (LPARAM)&size);
        nav_w = size.cx;
        if (hdwp) hdwp = DeferWindowPos(hdwp, nav, NULL, x, y, nav_w, row, SWP_NOZORDER | SWP_NOACTIVATE);
        x += nav_w + gap;
    }
    r.left = x; r.top = y; r.right = dialog->right - pad - search_w - gap - refresh_w - gap; r.bottom = y + row;
    if (r.right < r.left + w11_px(This, 80)) r.right = r.left + w11_px(This, 80);
    This->w11_addr_rc = r;
    if (hdwp && This->w11_refreshbar)
        hdwp = DeferWindowPos(hdwp, This->w11_refreshbar, NULL, r.right + gap, y, refresh_w, row, SWP_NOZORDER | SWP_NOACTIVATE);
    SetRect(&This->w11_search_rc, dialog->right - pad - search_w, y, dialog->right - pad, y + row);
    if (This->w11_search)
    {
        SetWindowPos(This->w11_search, HWND_TOP, dialog->right - pad - search_w + w11_px(This, 6), y + (row - w11_px(This, 18)) / 2, search_w - w11_px(This, 36), w11_px(This, 18), SWP_NOACTIVATE);
    }

    y += row + gap;
    if (This->w11_commands)
    {
        SendMessageW(This->w11_commands, TB_GETMAXSIZE, 0, (LPARAM)&size);
        cmd_w = size.cx;
        if (hdwp) hdwp = DeferWindowPos(hdwp, This->w11_commands, NULL, pad, y, cmd_w, row, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (This->w11_viewbar)
    {
        SendMessageW(This->w11_viewbar, TB_GETMAXSIZE, 0, (LPARAM)&size);
        view_w = size.cx;
        if (hdwp) hdwp = DeferWindowPos(hdwp, This->w11_viewbar, NULL, dialog->right - pad - view_w, y, view_w, row, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (hdwp)
        EndDeferWindowPos(hdwp);
    InvalidateRect(This->dlg_hwnd, NULL, TRUE);

    band->left = dialog->left;
    band->right = dialog->right;
    band->top = dialog->top;
    band->bottom = y + row;
}

static void w11_layout_navpane(FileDialogImpl *This, int x, int y, int w, int h)
{
    if (This->w11_navpane)
        SetWindowPos(This->w11_navpane, NULL, x, y, w, max(1, h), SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Navigation pane width: 154 on Save As (Win11 golden), 200 on the Open dialog */
static int w11_navw(FileDialogImpl *This)
{
    return w11_px(This, This->dlg_type == ITEMDLG_TYPE_SAVE ? W11_NAVPANE_WIDTH : 200);
}

/* Work area (monitor minus taskbar) of the monitor the dialog is on */
static void w11_work_area(HWND hwnd, RECT *work)
{
    MONITORINFO mi = { sizeof(mi) };
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);

    if (mon && GetMonitorInfoW(mon, &mi))
        *work = mi.rcWork;
    else if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, work, 0))
        SetRect(work, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
}

static void w11_default_size(FileDialogImpl *This)
{
    HWND owner = GetParent(This->dlg_hwnd);
    RECT area, work, cur;
    BOOL sv = This->dlg_type == ITEMDLG_TYPE_SAVE;
    int w = sv ? w11_px(This, 640) : w11_px(This, 940), h = sv ? w11_px(This, 480) : w11_px(This, 620), x, y;

    w11_work_area(This->dlg_hwnd, &work);
    if (!owner || IsIconic(owner) || !GetWindowRect(owner, &area))
        area = work;
    GetWindowRect(This->dlg_hwnd, &cur);
    w = max(w, cur.right - cur.left);
    h = max(h, cur.bottom - cur.top);
    w = min(w, work.right - work.left);
    h = min(h, work.bottom - work.top);
    x = area.left + ((area.right - area.left) - w) / 2;
    y = area.top + ((area.bottom - area.top) - h) / 2;
    x = max(work.left, min(x, work.right - w));
    y = max(work.top, min(y, work.bottom - h));
    SetWindowPos(This->dlg_hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static IFolderView *w11_folder_view(FileDialogImpl *This)
{
    IFolderView *fv = NULL;

    if (This->peb && FAILED(IExplorerBrowser_GetCurrentView(This->peb, &IID_IFolderView, (void **)&fv)))
        fv = NULL;
    return fv;
}

static void w11_refresh_view(FileDialogImpl *This)
{
    IShellView *sv = NULL;

    if (This->peb && SUCCEEDED(IExplorerBrowser_GetCurrentView(This->peb, &IID_IShellView, (void **)&sv)))
    {
        IShellView_Refresh(sv);
        IShellView_Release(sv);
    }
}

static void w11_new_folder(FileDialogImpl *This)
{
    LPWSTR path, dir;
    WCHAR name[64];
    size_t cch;
    UINT i;

    if (!This->psi_folder || FAILED(IShellItem_GetDisplayName(This->psi_folder, SIGDN_FILESYSPATH, &path)))
        return;
    /* the folder path comes from the shell (deep paths, shares, \\?\ paths): the buffer follows its length */
    w11_load(IDS_NEW_FOLDER, name, ARRAY_SIZE(name));
    cch = lstrlenW(path) + lstrlenW(name) + 16;
    dir = malloc(cch * sizeof(WCHAR));
    for (i = 1; dir && i < 100; i++)
    {
        HRESULT hr = i == 1 ? StringCchPrintfW(dir, cch, L"%s\\%s", path, name)
                            : StringCchPrintfW(dir, cch, L"%s\\%s (%u)", path, name, i);
        if (FAILED(hr))
            break;
        if (CreateDirectoryW(dir, NULL))
            break;
        if (GetLastError() != ERROR_ALREADY_EXISTS)
            break;
    }
    free(dir);
    CoTaskMemFree(path);
    w11_refresh_view(This);
}

static void w11_folder_properties(FileDialogImpl *This)
{
    SHELLEXECUTEINFOW sei;
    PIDLIST_ABSOLUTE pidl;

    if (!This->psi_folder || FAILED(SHGetIDListFromObject((IUnknown *)This->psi_folder, &pidl)))
        return;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_IDLIST;
    sei.hwnd = This->dlg_hwnd;
    sei.lpVerb = L"properties";
    sei.lpIDList = pidl;
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
    ILFree(pidl);
}

static void w11_dropdown(FileDialogImpl *This, NMTOOLBARW *nm)
{
    WCHAR text[64];
    HMENU menu = CreatePopupMenu();
    RECT rc;
    POINT pt;
    UINT id;

    if (!menu)
        return;
    SendMessageW(nm->hdr.hwndFrom, TB_GETRECT, nm->iItem, (LPARAM)&rc);
    pt.x = rc.left;
    pt.y = rc.bottom;
    ClientToScreen(nm->hdr.hwndFrom, &pt);
    if (nm->iItem == W11_ORGANIZE)
    {
        w11_load(IDS_MENU_NEW_FOLDER, text, ARRAY_SIZE(text));
        AppendMenuW(menu, MF_STRING, W11_NEWFOLDER, text);
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        w11_load(IDS_PROPERTIES, text, ARRAY_SIZE(text));
        AppendMenuW(menu, MF_STRING, W11_PROPERTIES, text);
    }
    else
    {
        static const struct { FOLDERVIEWMODE mode; UINT text; } modes[] =
        {
            { FVM_ICON, IDS_LARGE_ICONS }, { FVM_SMALLICON, IDS_SMALL_ICONS }, { FVM_LIST, IDS_LIST },
            { FVM_DETAILS, IDS_DETAILS }, { FVM_TILE, IDS_TILES }
        };
        UINT i;
        for (i = 0; i < ARRAY_SIZE(modes); i++)
        {
            w11_load(modes[i].text, text, ARRAY_SIZE(text));
            AppendMenuW(menu, MF_STRING | (This->w11_viewmode == (UINT)modes[i].mode ? MF_CHECKED : 0),
                        W11_VIEW_FIRST + modes[i].mode, text);
        }
    }
    id = TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD, pt.x, pt.y, 0, This->dlg_hwnd, NULL);
    DestroyMenu(menu);
    if (id)
        SendMessageW(This->dlg_hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
}

/* WM_COMMAND of the frame: TRUE when handled */
static BOOL w11_on_command(FileDialogImpl *This, UINT id)
{
    WCHAR text[64];
    if (id >= W11_VIEW_FIRST && id < W11_VIEW_FIRST + 16)
    {
        IFolderView *fv = w11_folder_view(This);
        This->w11_viewmode = id - W11_VIEW_FIRST;
        if (fv)
        {
            IFolderView_SetCurrentViewMode(fv, This->w11_viewmode);
            IFolderView_Release(fv);
        }
        return TRUE;
    }
    switch (id)
    {
    case W11_HIDEFOLDERS:
    {
        HWND tops[6];
        RECT wr, cr;
        int i, h;

        This->w11_folders_hidden = !This->w11_folders_hidden;
        tops[0] = This->w11_navpane; tops[1] = GetDlgItem(This->dlg_hwnd, IDC_NAV_TOOLBAR);
        tops[2] = This->w11_refreshbar; tops[3] = This->w11_search;
        tops[4] = This->w11_commands; tops[5] = This->w11_viewbar;
        for (i = 0; i < 6; i++)
            if (tops[i])
            {
                /* the search edit only shows with text, else the hint the dialog paints stays covered */
                BOOL show = !This->w11_folders_hidden && (tops[i] != This->w11_search || GetWindowTextLengthW(tops[i]));
                ShowWindow(tops[i], show ? SW_SHOW : SW_HIDE);
            }
        w11_load(This->w11_folders_hidden ? IDS_BROWSE_FOLDERS : IDS_HIDE_FOLDERS, text, ARRAY_SIZE(text));
        SetWindowTextW(This->w11_hidefolders, text);
        /* Windows collapses the dialog to the bottom panel (143 px client) and restores the height on Browse Folders */
        GetWindowRect(This->dlg_hwnd, &wr);
        GetClientRect(This->dlg_hwnd, &cr);
        if (This->w11_folders_hidden)
        {
            This->w11_savedh = wr.bottom - wr.top;
            h = (wr.bottom - wr.top) - cr.bottom + w11_px(This, 143);
        }
        else
            h = This->w11_savedh > 0 ? This->w11_savedh : w11_px(This, 480);
        SetWindowPos(This->dlg_hwnd, NULL, 0, 0, wr.right - wr.left, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        update_layout(This);
        /* the children moved with the collapsed window are not repainted otherwise */
        RedrawWindow(This->dlg_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        return TRUE;
    }
    case W11_REFRESH:    w11_refresh_view(This); return TRUE;
    case W11_NEWFOLDER:  w11_new_folder(This); return TRUE;
    case W11_PROPERTIES: w11_folder_properties(This); return TRUE;
    case W11_HELP:       return TRUE;
    case W11_ORGANIZE:
    case W11_VIEWMODE:   return TRUE;
    }
    return FALSE;
}

/* WM_NOTIFY: toolbar dropdowns and the toolbar text colour in the dark theme */
static INT_PTR w11_on_notify(FileDialogImpl *This, LPARAM lparam)
{
    NMHDR *hdr = (NMHDR *)lparam;

    if (!This || !hdr)
        return FALSE;
    if (hdr->code == TBN_DROPDOWN)
    {
        w11_dropdown(This, (NMTOOLBARW *)lparam);
        SetWindowLongPtrW(This->dlg_hwnd, DWLP_MSGRESULT, TBDDRET_DEFAULT);
        return TRUE;
    }
    if (hdr->code == NM_CUSTOMDRAW && (hdr->hwndFrom == This->w11_commands ||
                                       hdr->hwndFrom == This->w11_viewbar || hdr->hwndFrom == This->w11_refreshbar ||
                                       hdr->hwndFrom == GetDlgItem(This->dlg_hwnd, IDC_NAV_TOOLBAR)))
    {
        NMTBCUSTOMDRAW *cd = (NMTBCUSTOMDRAW *)lparam;
        LRESULT result = CDRF_DODEFAULT;

        if (cd->nmcd.dwDrawStage == CDDS_PREERASE)
        {
            /* the toolbar background: the field under the crumbs, the dialog colour elsewhere */
            RECT rc;
            GetClientRect(hdr->hwndFrom, &rc);
            FillRect(cd->nmcd.hdc, &rc, This->w11_bg);
            result = CDRF_SKIPDEFAULT;
        }
        else if (cd->nmcd.dwDrawStage == CDDS_PREPAINT)
            result = CDRF_NOTIFYITEMDRAW;
        else if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT)
        {
            cd->clrText = w11_text_color(This);
            result = TBCDRF_USECDCOLORS;
        }
        SetWindowLongPtrW(This->dlg_hwnd, DWLP_MSGRESULT, result);
        return TRUE;
    }
    return FALSE;
}

/* The dialog background, with the address and search fields (a field with a thin border) under their controls */
static INT_PTR w11_on_erasebkgnd(FileDialogImpl *This, WPARAM wparam)
{
    HDC dc = (HDC)wparam;
    RECT rc;

    if (!This || !This->w11_bg || !GetClientRect(This->dlg_hwnd, &rc))
        return FALSE;
    FillRect(dc, &rc, This->w11_bg);
    if (!IsRectEmpty(&This->w11_addr_rc))
    {
        FillRect(dc, &This->w11_addr_rc, This->w11_field);
        FrameRect(dc, &This->w11_addr_rc, This->w11_line);
        w11_draw_crumbs(This, dc);
    }
    if (!IsRectEmpty(&This->w11_search_rc))
    {
        RECT rc2 = This->w11_search_rc;
        int glass = w11_px(This, 7), cx = rc2.right - w11_px(This, 16), cy = (rc2.top + rc2.bottom) / 2 - w11_px(This, 2);
        HPEN pen = CreatePen(PS_SOLID, w11_px(This, 1), This->w11_dark ? RGB(200, 200, 200) : RGB(90, 90, 90));
        HGDIOBJ oldpen, oldbrush, oldfont;

        FillRect(dc, &rc2, This->w11_field);
        FrameRect(dc, &rc2, This->w11_line);
        /* the glass */
        oldpen = SelectObject(dc, pen);
        oldbrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, cx - glass, cy - glass, cx, cy);
        MoveToEx(dc, cx - 1, cy - 1, NULL);
        LineTo(dc, cx + glass / 2, cy + glass / 2);
        SelectObject(dc, oldbrush);
        SelectObject(dc, oldpen);
        DeleteObject(pen);
        if (!IsWindowVisible(This->w11_search) && This->w11_cue[0])
        {
            rc2.left += w11_px(This, 8);
            rc2.right = cx - glass - w11_px(This, 6);
            oldfont = SelectObject(dc, This->w11_font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, This->w11_dark ? RGB(160, 160, 160) : RGB(110, 110, 110));
            DrawTextW(dc, This->w11_cue, -1, &rc2, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject(dc, oldfont);
        }
    }
    SetWindowLongPtrW(This->dlg_hwnd, DWLP_MSGRESULT, TRUE);
    return TRUE;
}

static INT_PTR w11_on_ctlcolor(FileDialogImpl *This, UINT msg, WPARAM wparam, LPARAM lparam)
{
    HDC dc = (HDC)wparam;
    HWND ctl = (HWND)lparam;
    BOOL field = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX || ctl == This->w11_search;

    if (!This || !This->w11_bg)
        return FALSE;
    SetTextColor(dc, w11_text_color(This));
    SetBkColor(dc, field ? w11_field_color(This) : w11_bg_color(This));
    return (INT_PTR)(field ? This->w11_field : This->w11_bg);
}
