/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows 11 style Start menu host (StartMenuStyle 1)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <commctrl.h>
#include "appsindex.h"

/* Geometry at 96 dpi, measured on Windows 11 */
enum
{
    SM3_WIDTH = 642,            /* with the 1 px border */
    SM3_HEIGHT = 670,
    SM3_GAP = 12,               /* menu bottom to taskbar top */
    SM3_RADIUS = 8,
    SM3_SEARCH_X = 33,
    SM3_SEARCH_Y = 34,
    SM3_SEARCH_W = 573,
    SM3_SEARCH_H = 30,
    SM3_SEARCH_GLYPH_X = 22,    /* from the pill's left edge */
    SM3_SEARCH_TEXT_X = 43,
    SM3_HEADER_X = 64,
    SM3_PINNED_Y = 111,         /* top of the header text */
    SM3_ALLAPPS_X = 498,
    SM3_ALLAPPS_Y = 106,
    SM3_ALLAPPS_W = 77,
    SM3_ALLAPPS_H = 22,
    SM3_RECOMMENDED_Y = 431,
    SM3_MORE_X = 512,           /* "More >" button on the Recommended header line */
    SM3_MORE_Y = 426,
    SM3_MORE_W = 63,
    SM3_MORE_H = 22,
    SM3_SEPARATOR_Y = 605,
    SM3_BOTTOM_Y = 606,         /* bottom bar, 62 tall, to the border */
    SM3_AVATAR_X = 64,
    SM3_AVATAR_Y = 621,
    SM3_AVATAR_D = 30,
    SM3_NAME_X = 108,
    SM3_POWER_X = 560,          /* 16x16 glyph */
    SM3_POWER_Y = 629,
    SM3_POWER_D = 16,
    SM3_EDGE_MARGIN = 12,
    SM3_HOT_PAD = 12,           /* hover rectangle around the bottom bar glyphs */
    SM3_SLIDE = 9,
    SM3_ANIM_MS = 150,
    SM3_TIMER_ANIM = 1,
    SM3_IDC_SEARCH = 1000,

    /* Pinned grid: 6 x 3 cells per page, icon above a two-line label */
    SM3_GRID_X = 32,
    SM3_GRID_Y = 141,           /* the icon row of the reference starts 12 px lower */
    SM3_GRID_COLS = 6,
    SM3_GRID_ROWS = 3,
    SM3_CELL_W = 96,
    SM3_CELL_H = 84,
    SM3_CELL_RADIUS = 4,
    SM3_CELL_ICON = 32,
    SM3_CELL_ICON_Y = 12,
    SM3_CELL_LABEL_Y = 52,      /* two lines, 17 px apart, end inside the cell */
    SM3_CELL_LABEL_H = 32,
    SM3_DOTS_X = 623,           /* page dots, a column centred on the grid height */
    SM3_DOT_D = 4,
    SM3_DOT_ACTIVE_D = 6,
    SM3_DOT_GAP = 12,

    /* All apps page: the list fills the grid and Recommended area */
    SM3_LIST_Y = 141,
    SM3_LIST_X = 52,            /* hover fill; icons and headers start 12 px further in */
    SM3_LIST_RIGHT = 590,
    SM3_ROW_H = 36,
    SM3_ROW_ICON = 24,
    SM3_ROW_INDENT = 24,        /* children of an open folder */
    SM3_SCROLL_X = 606,
    SM3_SCROLL_W = 3,
    SM3_JUMP_COLS = 4,
    SM3_JUMP_W = 96,
    SM3_JUMP_H = 56,
    SM3_JUMP_CELLS = 28         /* &, #, A-Z */
};

#define WM_SM3_APPSCHANGED (WM_APP + 0x31)

enum SM3ROWKIND { SM3R_HEADER, SM3R_APP, SM3R_FOLDER, SM3R_CHILD };

/* One line of the All apps list; pEntry lives as long as the host's snapshot */
struct SM3ROW
{
    int Kind;
    WCHAR Group;
    APPSINDEX_ENTRY *pEntry;
};

static WCHAR
SM3JumpGroup(int iCell)
{
    if (iCell == 0)
        return APPSINDEX_GROUP_SYMBOL;
    if (iCell == 1)
        return APPSINDEX_GROUP_DIGIT;
    return (WCHAR)(L'A' + iCell - 2);
}

enum SM3ANIMPHASE { SM3A_NONE, SM3A_OPEN, SM3A_CLOSE };
enum SM3HOT
{
    SM3H_NONE, SM3H_ALLAPPS, SM3H_MORE, SM3H_POWER, SM3H_USER, SM3H_BACK,
    SM3H_PIN0 = 100,        /* + visible pin index */
    SM3H_JUMP0 = 5000,      /* + jump grid cell */
    SM3H_ROW0 = 10000,      /* + All apps row */
    SM3H_RES0 = 20000       /* + search result index */
};

static inline BOOL SM3IsPinHit(int iHit) { return iHit >= SM3H_PIN0 && iHit < SM3H_JUMP0; }
static inline BOOL SM3IsJumpHit(int iHit) { return iHit >= SM3H_JUMP0 && iHit < SM3H_ROW0; }
static inline BOOL SM3IsRowHit(int iHit) { return iHit >= SM3H_ROW0 && iHit < SM3H_RES0; }

/* Search results: at most this many, the best match drawn large on top */
enum { SM3_RESULTS_MAX = 18, SM3_RES_ROW_H = 36, SM3_RES_BEST_H = 64, SM3_RES_HEADER_H = 30 };


/* Keyboard focus zones, in Tab order */
enum SM3FOCUS { SM3F_SEARCH, SM3F_PINS, SM3F_ALLAPPS, SM3F_MORE, SM3F_USER, SM3F_POWER, SM3F_LIST };

/* The pinned list a new profile starts with, in grid order */
static const START_PIN_DEFAULT g_StartPinDefaults[] =
{
    { L"%SystemRoot%\\explorer.exe", IDS_SM3_PIN_EXPLORER },
    { L"%SystemRoot%\\ImmersiveControlPanel\\systemsettings.exe", IDS_SM3_PIN_SETTINGS },
    { L"%SystemRoot%\\system32\\control.exe", IDS_SM3_PIN_CONTROL },
    { L"%SystemRoot%\\system32\\notepad.exe", IDS_SM3_PIN_NOTEPAD },
    { L"%SystemRoot%\\system32\\calc.exe", IDS_SM3_PIN_CALC },
    { L"%SystemRoot%\\system32\\mspaint.exe", IDS_SM3_PIN_PAINT },
    { L"%SystemRoot%\\system32\\wordpad.exe", IDS_SM3_PIN_WORDPAD },
    { L"%SystemRoot%\\system32\\cmd.exe", IDS_SM3_PIN_CMD },
    { L"%SystemRoot%\\system32\\taskmgr.exe", IDS_SM3_PIN_TASKMGR },
    { L"%SystemRoot%\\system32\\orosi_platform\\mplay32.exe", IDS_SM3_PIN_MPLAY },
};

/* One pinned program: its shortcut in the Start pinned list and what the cell shows */
struct SM3PIN
{
    WCHAR szShortcut[MAX_PATH];
    WCHAR szName[MAX_PATH];
    HICON hIcon;
};

struct SM3PALETTE
{
    COLORREF Border, MenuBg, BottomBg, Sep;
    COLORREF SearchFill, SearchBorder, ButtonFill, ButtonBorder;
    COLORREF Text, Cue, Accent, HotFill, AvatarBg, AvatarFg;
    COLORREF CellHover, CellPressed, Dot;    /* pinned grid */
};

/* Colours from the reference light and dark captures */
static const SM3PALETTE g_SM3PalLight =
{
    RGB(190, 190, 190), RGB(242, 242, 242), RGB(238, 238, 238), RGB(224, 224, 224),
    RGB(255, 255, 255), RGB(228, 228, 228), RGB(255, 255, 255), RGB(228, 228, 228),
    RGB( 26,  26,  26), RGB( 96,  96,  96), RGB(  0, 103, 192), RGB(229, 229, 229),
    RGB(204, 204, 204), RGB(255, 255, 255),
    RGB(251, 251, 251), RGB(249, 249, 249), RGB(134, 134, 134)
};
static const SM3PALETTE g_SM3PalDark =
{
    RGB( 64,  64,  64), RGB( 36,  36,  36), RGB( 28,  28,  28), RGB( 25,  25,  25),
    RGB( 32,  32,  32), RGB( 51,  51,  51), RGB( 49,  49,  49), RGB( 58,  58,  58),
    RGB(255, 255, 255), RGB(160, 160, 160), RGB( 76, 160, 232), RGB( 48,  48,  48),
    RGB( 96,  96,  96), RGB(255, 255, 255),
    RGB( 49,  49,  49), RGB( 45,  45,  45), RGB(155, 155, 155)
};
static SM3PALETTE g_SM3Pal = g_SM3PalLight;
static HBRUSH g_SM3EditBrush = NULL;

static VOID
SM3ClassicPalette(SM3PALETTE *pPal)
{
    pPal->Border = GetSysColor(COLOR_3DDKSHADOW);
    pPal->MenuBg = GetSysColor(COLOR_MENU);
    pPal->BottomBg = GetSysColor(COLOR_3DFACE);
    pPal->Sep = GetSysColor(COLOR_3DSHADOW);
    pPal->SearchFill = GetSysColor(COLOR_WINDOW);
    pPal->SearchBorder = GetSysColor(COLOR_3DSHADOW);
    pPal->ButtonFill = GetSysColor(COLOR_3DFACE);
    pPal->ButtonBorder = GetSysColor(COLOR_3DSHADOW);
    pPal->Text = GetSysColor(COLOR_MENUTEXT);
    pPal->Cue = GetSysColor(COLOR_GRAYTEXT);
    pPal->Accent = GetSysColor(COLOR_HIGHLIGHT);
    pPal->HotFill = GetSysColor(COLOR_3DLIGHT);
    pPal->AvatarBg = GetSysColor(COLOR_3DSHADOW);
    pPal->AvatarFg = GetSysColor(COLOR_3DFACE);
    pPal->CellHover = GetSysColor(COLOR_3DLIGHT);
    pPal->CellPressed = GetSysColor(COLOR_3DSHADOW);
    pPal->Dot = GetSysColor(COLOR_GRAYTEXT);
}

/* Same choice as the Orosi menu: the taskbar material decides, else the colour scheme */
static VOID
SM3SelectPalette(VOID)
{
    COLORREF crTaskbar;

    if (IsAppThemed())
    {
        g_SM3Pal = (DwmSettingsReadColorScheme() == DWM_COLOR_SCHEME_DARK) ? g_SM3PalDark : g_SM3PalLight;
        if (ShellGetTaskbarMaterial(&crTaskbar))
            g_SM3Pal = ShellColorIsLight(crTaskbar) ? g_SM3PalLight : g_SM3PalDark;
    }
    else
    {
        SM3ClassicPalette(&g_SM3Pal);
    }

    if (g_SM3EditBrush)
        DeleteObject(g_SM3EditBrush);
    g_SM3EditBrush = CreateSolidBrush(g_SM3Pal.SearchFill);
}

static double
SM3EaseOut(double t)
{
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    double u = 1.0 - t;
    return 1.0 - u * u * u;
}

static double
SM3EaseIn(double t)
{
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return t * t * t;
}

typedef CWinTraits<WS_POPUP | WS_CLIPCHILDREN,
                   WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED> CStartMenu3Traits;

class CStartMenu3Wnd;
static VOID StartMenu3DestroyInstance(CStartMenu3Wnd *pMenu);
static VOID StartMenu3FinalRelease(CStartMenu3Wnd *pMenu);

class CStartMenu3Wnd :
    public CWindowImpl<CStartMenu3Wnd, CWindow, CStartMenu3Traits>
{
public:
    DECLARE_WND_CLASS_EX(L"StartMenu3", CS_DROPSHADOW, COLOR_WINDOW)

    ITrayWindow *m_Tray;
    HWND m_hwndTray;
    HWND m_hwndEdit;
    HFONT m_hFontText;      /* search cue, user name */
    HFONT m_hFontHeader;    /* Pinned, Recommended */
    HFONT m_hFontSmall;     /* All apps */
    int m_iDpi;
    SIZE m_size;

    RECT m_rcSearch, m_rcAllApps, m_rcMore, m_rcPower, m_rcUser, m_rcName;
    BOOL m_bClamped;            /* the monitor is too short for the full menu: no Recommended */
    int m_iHot;
    int m_iPressed;
    BOOL m_bTracking;
    BOOL m_bInMenu;
    BOOL m_bDestroyPending;
    BOOL m_bDeleteOnFinal;

    int m_AnimPhase;
    ULONGLONG m_AnimT0;
    ULONGLONG m_LastDismiss;
    POINT m_ptFinal;
    int m_dxSlide, m_dySlide;
    UINT m_uPosition;
    WCHAR m_szUser[128];

    CAtlArray<SM3PIN> m_Pins;   /* the Start pinned list, in list order */
    int m_iPage;
    RECT m_rcGrid;
    int m_iFocus;               /* SM3FOCUS zone the keyboard is in */
    int m_iSel;                 /* visible pin index while the grid has focus */
    CStartMenuSearch m_Search;
    CAtlArray<SIZE_T> m_Results;    /* search item indexes, best match first */
    CAtlArray<RECT> m_ResRects;     /* row of each result that fits the menu */
    BOOL m_bSearch;                 /* the search box has text: results replace the pinned view */
    BOOL m_bIndexFresh;
    int m_iResSel;
    CComPtr<IContextMenu2> m_ContextMenu2;  /* the pin's shell menu while it is up */
    CComPtr<IContextMenu3> m_ContextMenu3;

    /* All apps page (the list comes from the index, built off the UI thread) */
    CAppsIndex m_Apps;
    CAppsSnapshot *m_pApps;     /* backs m_Rows */
    CAtlArray<SM3ROW> m_Rows;
    CAtlArray<CStringW> m_Expanded;     /* open folders, by path */
    BOOL m_bAllApps;
    BOOL m_bJump;
    int m_iScroll;              /* pixels */
    int m_iRowSel;
    int m_iJumpSel;
    RECT m_rcList;
    HIMAGELIST m_himlLarge;

    CStartMenu3Wnd() :
        m_Tray(NULL), m_hwndTray(NULL), m_hwndEdit(NULL),
        m_hFontText(NULL), m_hFontHeader(NULL), m_hFontSmall(NULL),
        m_iDpi(96), m_bClamped(FALSE), m_iHot(SM3H_NONE), m_iPressed(SM3H_NONE),
        m_bTracking(FALSE), m_bInMenu(FALSE), m_bDestroyPending(FALSE), m_bDeleteOnFinal(FALSE),
        m_AnimPhase(SM3A_NONE), m_AnimT0(0), m_LastDismiss(0),
        m_dxSlide(0), m_dySlide(0), m_uPosition(ABE_BOTTOM), m_iPage(0),
        m_iFocus(SM3F_SEARCH), m_iSel(-1), m_bSearch(FALSE), m_bIndexFresh(FALSE), m_iResSel(-1),
        m_pApps(NULL), m_bAllApps(FALSE), m_bJump(FALSE), m_iScroll(0), m_iRowSel(-1), m_iJumpSel(0),
        m_himlLarge(NULL)
    {
        ZeroMemory(&m_rcList, sizeof(m_rcList));
        ZeroMemory(&m_rcGrid, sizeof(m_rcGrid));
        ZeroMemory(&m_size, sizeof(m_size));
        ZeroMemory(&m_ptFinal, sizeof(m_ptFinal));
        ZeroMemory(&m_rcSearch, sizeof(m_rcSearch));
        ZeroMemory(&m_rcAllApps, sizeof(m_rcAllApps));
        ZeroMemory(&m_rcMore, sizeof(m_rcMore));
        ZeroMemory(&m_rcPower, sizeof(m_rcPower));
        ZeroMemory(&m_rcUser, sizeof(m_rcUser));
        ZeroMemory(&m_rcName, sizeof(m_rcName));
        m_szUser[0] = UNICODE_NULL;
    }

    int Sc(int v) const { return MulDiv(v, m_iDpi, 96); }
    int MenuW() const { return Sc(SM3_WIDTH); }
    int MenuH() const { return Sc(SM3_HEIGHT); }

    BOOL Init(ITrayWindow *pTray, HWND hwndTray)
    {
        m_Tray = pTray;
        m_hwndTray = hwndTray;
        return Create(hwndTray, CWindow::rcDefault, NULL) != NULL;
    }

    VOID Term()
    {
        /* OnFinalMessage deletes this object from inside the destroy when no
           frame of the window is on the stack, so the ATL member, which still
           clears m_hWnd afterwards, must not be used: destroy the raw handle
           and touch nothing of the object after the call */
        HWND hwnd = m_hWnd;
        if (hwnd && ::IsWindow(hwnd))
            ::DestroyWindow(hwnd);
    }

    /* A live style switch can tear the host down from inside a popup menu's
       modal loop: end the menu and let the caller finish the destruction */
    BOOL DeferDestroy()
    {
        if (!m_bInMenu)
            return FALSE;
        m_bDestroyPending = TRUE;
        EndMenu();
        return TRUE;
    }

    /* ATL calls this once the outermost message frame of the window has
       unwound, so the object can be freed here and nowhere earlier */
    virtual void OnFinalMessage(HWND) override
    {
        if (m_bDeleteOnFinal)
            StartMenu3FinalRelease(this);
    }

    BOOL IsMenuVisible()
    {
        return IsWindow() && IsWindowVisible() && m_AnimPhase != SM3A_CLOSE;
    }

    VOID BuildFonts()
    {
        NONCLIENTMETRICSW ncm;
        LOGFONTW lf;

        ncm.cbSize = sizeof(ncm);
        ZeroMemory(&lf, sizeof(lf));
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
            lf = ncm.lfMenuFont;

        StringCchCopyW(lf.lfFaceName, _countof(lf.lfFaceName), L"Segoe UI");
        lf.lfItalic = FALSE;
        lf.lfQuality = ANTIALIASED_QUALITY;

        lf.lfHeight = -Sc(14);
        lf.lfWeight = FW_NORMAL;
        m_hFontText = CreateFontIndirectW(&lf);

        lf.lfWeight = FW_SEMIBOLD;
        m_hFontHeader = CreateFontIndirectW(&lf);

        lf.lfHeight = -Sc(12);
        lf.lfWeight = FW_NORMAL;
        m_hFontSmall = CreateFontIndirectW(&lf);
    }

    VOID DestroyFonts()
    {
        if (m_hFontText) { DeleteObject(m_hFontText); m_hFontText = NULL; }
        if (m_hFontHeader) { DeleteObject(m_hFontHeader); m_hFontHeader = NULL; }
        if (m_hFontSmall) { DeleteObject(m_hFontSmall); m_hFontSmall = NULL; }
    }

    /* Rounded corners: a layered window with LWA_ALPHA has no per pixel alpha */
    /* The window may be shorter than the design when the monitor is: the bottom
       bar and everything in it keep their distance from the bottom edge */
    int FromBottom(int yDesign) const { return m_size.cy - Sc(SM3_HEIGHT - yDesign); }

    VOID ApplyRegion()
    {
        int w = m_size.cx, h = m_size.cy;
        HRGN hrgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, Sc(SM3_RADIUS) * 2, Sc(SM3_RADIUS) * 2);
        /* The window owns the region only when the call succeeds */
        if (hrgn && !SetWindowRgn(hrgn, IsWindowVisible()))
            DeleteObject(hrgn);
    }

    VOID Layout()
    {
        SetRect(&m_rcSearch, Sc(SM3_SEARCH_X), Sc(SM3_SEARCH_Y),
                Sc(SM3_SEARCH_X + SM3_SEARCH_W), Sc(SM3_SEARCH_Y + SM3_SEARCH_H));
        SetRect(&m_rcAllApps, Sc(SM3_ALLAPPS_X), Sc(SM3_ALLAPPS_Y),
                Sc(SM3_ALLAPPS_X + SM3_ALLAPPS_W), Sc(SM3_ALLAPPS_Y + SM3_ALLAPPS_H));
        SetRect(&m_rcMore, Sc(SM3_MORE_X), Sc(SM3_MORE_Y),
                Sc(SM3_MORE_X + SM3_MORE_W), Sc(SM3_MORE_Y + SM3_MORE_H));
        SetRect(&m_rcPower, Sc(SM3_POWER_X - SM3_HOT_PAD), FromBottom(SM3_POWER_Y - SM3_HOT_PAD),
                Sc(SM3_POWER_X + SM3_POWER_D + SM3_HOT_PAD), FromBottom(SM3_POWER_Y + SM3_POWER_D + SM3_HOT_PAD));
        SetRect(&m_rcUser, Sc(SM3_AVATAR_X), FromBottom(SM3_AVATAR_Y),
                Sc(SM3_AVATAR_X + SM3_AVATAR_D), FromBottom(SM3_AVATAR_Y + SM3_AVATAR_D));
        SetRect(&m_rcName, Sc(SM3_NAME_X), FromBottom(SM3_AVATAR_Y),
                Sc(SM3_POWER_X - SM3_HOT_PAD), FromBottom(SM3_AVATAR_Y + SM3_AVATAR_D));
        SetRect(&m_rcGrid, Sc(SM3_GRID_X), Sc(SM3_GRID_Y),
                Sc(SM3_GRID_X + SM3_GRID_COLS * SM3_CELL_W), Sc(SM3_GRID_Y + SM3_GRID_ROWS * SM3_CELL_H));
        /* A clamped menu cuts the grid at the bottom bar: nothing under the bar
           is hit or painted as a cell */
        if (m_rcGrid.bottom > FromBottom(SM3_SEPARATOR_Y))
            m_rcGrid.bottom = FromBottom(SM3_SEPARATOR_Y);
        SetRect(&m_rcList, Sc(SM3_LIST_X), Sc(SM3_LIST_Y), Sc(SM3_LIST_RIGHT), FromBottom(SM3_SEPARATOR_Y) - Sc(8));
        if (m_rcList.bottom < m_rcList.top)
            m_rcList.bottom = m_rcList.top;

        if (m_hwndEdit)
        {
            int cy = Sc(20);
            int y = (m_rcSearch.top + m_rcSearch.bottom - cy) / 2;
            ::SetWindowPos(m_hwndEdit, NULL,
                           m_rcSearch.left + Sc(SM3_SEARCH_TEXT_X), y,
                           m_rcSearch.right - Sc(14) - (m_rcSearch.left + Sc(SM3_SEARCH_TEXT_X)), cy,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    HRESULT Popup(const RECT *prcBtn, UINT uPos)
    {
        if (!IsWindow())
            return E_FAIL;
        if (IsMenuVisible())
            return S_FALSE;

        ULONGLONG now = GetTickCount64();
        if (now - m_LastDismiss < 300)
            return S_FALSE;

        m_uPosition = uPos;
        SM3SelectPalette();

        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        POINT ptRef = { prcBtn->left, prcBtn->top };
        GetMonitorInfoW(MonitorFromPoint(ptRef, MONITOR_DEFAULTTONEAREST), &mi);

        int gap = Sc(SM3_GAP);

        /* A short monitor clamps the menu between the gap and the taskbar, as the
           reference does; the Recommended section is then left out */
        int w = MenuW(), h = MenuH();
        int hAvail = (uPos == ABE_BOTTOM || uPos == ABE_TOP)
                         ? (uPos == ABE_BOTTOM ? prcBtn->top - mi.rcMonitor.top : mi.rcMonitor.bottom - prcBtn->bottom) - 2 * gap
                         : mi.rcMonitor.bottom - mi.rcMonitor.top - 2 * gap;
        m_bClamped = hAvail < h;
        if (m_bClamped)
        {
            /* Never below the search pill plus the bottom bar */
            int hMin = Sc(SM3_SEARCH_Y + SM3_SEARCH_H + SM3_HEIGHT - SM3_BOTTOM_Y);
            h = hAvail > hMin ? hAvail : hMin;
        }
        m_size.cx = w;
        m_size.cy = h;
        ApplyRegion();
        int x, y;
        m_dxSlide = 0;
        m_dySlide = 0;
        switch (uPos)
        {
            case ABE_TOP:
                x = StartMenu_AnchorX(prcBtn, w, Sc(SM3_EDGE_MARGIN));
                y = prcBtn->bottom + gap;
                m_dySlide = -Sc(SM3_SLIDE);
                break;
            case ABE_LEFT:
                x = prcBtn->right + gap;
                y = prcBtn->top;
                m_dxSlide = -Sc(SM3_SLIDE);
                break;
            case ABE_RIGHT:
                x = prcBtn->left - gap - w;
                y = prcBtn->top;
                m_dxSlide = Sc(SM3_SLIDE);
                break;
            default:
                x = StartMenu_AnchorX(prcBtn, w, Sc(SM3_EDGE_MARGIN));
                y = prcBtn->top - gap - h;
                m_dySlide = Sc(SM3_SLIDE);
                break;
        }

        if (x + w > mi.rcMonitor.right) x = mi.rcMonitor.right - w;
        if (x < mi.rcMonitor.left) x = mi.rcMonitor.left;
        if (y + h > mi.rcMonitor.bottom) y = mi.rcMonitor.bottom - h;
        if (y < mi.rcMonitor.top) y = mi.rcMonitor.top;

        m_ptFinal.x = x;
        m_ptFinal.y = y;
        m_iHot = SM3H_NONE;
        m_iPressed = SM3H_NONE;
        m_bAllApps = FALSE;
        m_bJump = FALSE;

        Layout();
        m_bIndexFresh = FALSE;
        ::SetWindowTextW(m_hwndEdit, L"");
        ::ShowWindow(m_hwndEdit, SW_SHOW);

        m_AnimPhase = SM3A_OPEN;
        m_AnimT0 = now;

        SetLayeredWindowAttributes(m_hWnd, 0, 0, LWA_ALPHA);
        SetWindowPos(HWND_TOPMOST, x + m_dxSlide, y + m_dySlide, w, h,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        ::SetForegroundWindow(m_hWnd);
        ::SetFocus(m_hwndEdit);

        InvalidateRect(NULL, FALSE);
        SetTimer(SM3_TIMER_ANIM, 16, NULL);
        return S_OK;
    }

    VOID Hide()
    {
        if (!IsWindow() || !IsWindowVisible())
            return;
        if (m_AnimPhase == SM3A_CLOSE)
            return;

        Tray_OnStartMenuDismissed(m_Tray);

        m_AnimPhase = SM3A_CLOSE;
        m_AnimT0 = GetTickCount64();
        SetTimer(SM3_TIMER_ANIM, 16, NULL);
    }

    VOID FinishHide()
    {
        m_AnimPhase = SM3A_NONE;
        ShowWindow(SW_HIDE);
        ::SetWindowTextW(m_hwndEdit, L"");
        m_iHot = SM3H_NONE;
        m_iPressed = SM3H_NONE;
        m_iFocus = SM3F_SEARCH;
        m_iSel = -1;
        m_bAllApps = FALSE;
        m_bJump = FALSE;
        m_iRowSel = -1;
        EndSearch();
    }

    /* ---- All apps page ---------------------------------------------------------- */

    VOID ReleaseApps()
    {
        m_Rows.SetCount(0);
        if (m_pApps)
        {
            m_pApps->Release();
            m_pApps = NULL;
        }
    }

    BOOL IsExpanded(const APPSINDEX_ENTRY *pFolder) const
    {
        for (SIZE_T i = 0; i < m_Expanded.GetCount(); i++)
        {
            if (m_Expanded[i].CompareNoCase(pFolder->Path) == 0)
                return TRUE;
        }
        return FALSE;
    }

    VOID AddRow(int Kind, WCHAR Group, APPSINDEX_ENTRY *pEntry)
    {
        SM3ROW Row = { Kind, Group, pEntry };
        m_Rows.Add(Row);
    }

    /* Takes the newest build and lays out the rows: a header per group, then its
       apps and folders, with the children of open folders under them */
    VOID RefreshRows()
    {
        CStringW SelPath;
        if (m_iRowSel >= 0 && (SIZE_T)m_iRowSel < m_Rows.GetCount() && m_Rows[m_iRowSel].pEntry)
            SelPath = m_Rows[m_iRowSel].pEntry->Path;

        CAppsSnapshot *pNew = m_Apps.AcquireSnapshot();
        ReleaseApps();
        m_pApps = pNew;
        m_iRowSel = -1;
        if (!m_pApps)
            return;

        WCHAR LastGroup = 0;
        for (SIZE_T i = 0; i < m_pApps->Entries.GetCount(); i++)
        {
            APPSINDEX_ENTRY *p = m_pApps->Entries[i];
            if (p->Group != LastGroup)
            {
                AddRow(SM3R_HEADER, p->Group, NULL);
                LastGroup = p->Group;
            }
            AddRow(p->bFolder ? SM3R_FOLDER : SM3R_APP, p->Group, p);
            if (p->bFolder && IsExpanded(p))
            {
                for (SIZE_T j = 0; j < p->Children.GetCount(); j++)
                    AddRow(SM3R_CHILD, p->Group, p->Children[j]);
            }
        }

        for (SIZE_T i = 0; !SelPath.IsEmpty() && i < m_Rows.GetCount(); i++)
        {
            if (m_Rows[i].pEntry && SelPath.CompareNoCase(m_Rows[i].pEntry->Path) == 0)
            {
                m_iRowSel = (int)i;
                break;
            }
        }
        ClampScroll();
    }

    int RowH() const { return Sc(SM3_ROW_H); }
    int ListH() const { return m_rcList.bottom - m_rcList.top; }
    int ContentH() const { return (int)m_Rows.GetCount() * RowH(); }

    VOID ClampScroll()
    {
        int iMax = ContentH() - ListH();
        if (m_iScroll > iMax)
            m_iScroll = iMax;
        if (m_iScroll < 0)
            m_iScroll = 0;
    }

    RECT RowRect(int iRow) const
    {
        RECT rc = m_rcList;
        rc.top = m_rcList.top + iRow * RowH() - m_iScroll;
        rc.bottom = rc.top + RowH();
        return rc;
    }

    VOID EnsureRowVisible(int iRow)
    {
        int yTop = iRow * RowH();
        if (yTop < m_iScroll)
            m_iScroll = yTop;
        else if (yTop + RowH() > m_iScroll + ListH())
            m_iScroll = yTop + RowH() - ListH();
        ClampScroll();
    }

    VOID ShowAllApps(BOOL bKeyboard)
    {
        m_bAllApps = TRUE;
        m_bJump = FALSE;
        m_iScroll = 0;
        m_iRowSel = -1;
        m_iHot = SM3H_NONE;
        RefreshRows();
        if (bKeyboard && m_Rows.GetCount())
        {
            m_iFocus = SM3F_LIST;
            m_iRowSel = 0;
        }
        else
        {
            m_iFocus = SM3F_SEARCH;
            ::SetFocus(m_hwndEdit);
        }
        InvalidateRect(NULL, FALSE);
    }

    VOID ShowMain()
    {
        m_bAllApps = FALSE;
        m_bJump = FALSE;
        m_iRowSel = -1;
        m_iHot = SM3H_NONE;
        m_iFocus = SM3F_SEARCH;
        ::SetFocus(m_hwndEdit);
        InvalidateRect(NULL, FALSE);
    }

    BOOL GroupPresent(WCHAR Group) const
    {
        return m_pApps && m_pApps->FindGroup(Group) != (UINT)-1;
    }

    VOID OpenJump()
    {
        m_bJump = TRUE;
        m_iJumpSel = 0;
        for (int i = 0; i < SM3_JUMP_CELLS; i++)
        {
            if (m_iRowSel >= 0 && (SIZE_T)m_iRowSel < m_Rows.GetCount() &&
                SM3JumpGroup(i) == m_Rows[m_iRowSel].Group)
            {
                m_iJumpSel = i;
                break;
            }
        }
        InvalidateRect(NULL, FALSE);
    }

    /* The chosen letter's header goes to the top of the list */
    VOID JumpTo(int iCell)
    {
        WCHAR Group = SM3JumpGroup(iCell);
        if (!GroupPresent(Group))
            return;
        m_bJump = FALSE;
        for (SIZE_T i = 0; i < m_Rows.GetCount(); i++)
        {
            if (m_Rows[i].Kind == SM3R_HEADER && m_Rows[i].Group == Group)
            {
                m_iScroll = (int)i * RowH();
                ClampScroll();
                if (m_iFocus == SM3F_LIST)
                    m_iRowSel = (int)i;
                break;
            }
        }
        InvalidateRect(NULL, FALSE);
    }

    RECT JumpRect(int iCell) const
    {
        int cRows = (SM3_JUMP_CELLS + SM3_JUMP_COLS - 1) / SM3_JUMP_COLS;
        int x0 = (m_rcList.left + m_rcList.right - Sc(SM3_JUMP_COLS * SM3_JUMP_W)) / 2;
        int y0 = m_rcList.top + (ListH() - Sc(cRows * SM3_JUMP_H)) / 2;
        if (y0 < m_rcList.top)
            y0 = m_rcList.top;
        RECT rc;
        rc.left = x0 + Sc((iCell % SM3_JUMP_COLS) * SM3_JUMP_W);
        rc.top = y0 + Sc((iCell / SM3_JUMP_COLS) * SM3_JUMP_H);
        rc.right = rc.left + Sc(SM3_JUMP_W);
        rc.bottom = rc.top + Sc(SM3_JUMP_H);
        return rc;
    }

    VOID ToggleFolder(int iRow)
    {
        CStringW Path = m_Rows[iRow].pEntry->Path;
        BOOL bFound = FALSE;
        for (SIZE_T i = 0; i < m_Expanded.GetCount(); i++)
        {
            if (m_Expanded[i].CompareNoCase(Path) == 0)
            {
                for (SIZE_T j = i + 1; j < m_Expanded.GetCount(); j++)
                    m_Expanded[j - 1] = m_Expanded[j];
                m_Expanded.SetCount(m_Expanded.GetCount() - 1);
                bFound = TRUE;
                break;
            }
        }
        if (!bFound)
            m_Expanded.Add(Path);
        m_iRowSel = iRow;
        RefreshRows();
        if (m_iRowSel < 0)
            m_iRowSel = iRow < (int)m_Rows.GetCount() ? iRow : (int)m_Rows.GetCount() - 1;
        InvalidateRect(NULL, FALSE);
    }

    VOID ActivateRow(int iRow)
    {
        if (iRow < 0 || (SIZE_T)iRow >= m_Rows.GetCount())
            return;
        const SM3ROW &Row = m_Rows[iRow];
        if (Row.Kind == SM3R_HEADER)
        {
            OpenJump();
            return;
        }
        if (Row.Kind == SM3R_FOLDER)
        {
            ToggleFolder(iRow);
            return;
        }

        WCHAR szPath[MAX_PATH];
        StringCchCopyW(szPath, _countof(szPath), Row.pEntry->Path);
        Hide();
        if ((INT_PTR)ShellExecuteW(NULL, NULL, szPath, NULL, NULL, SW_SHOWNORMAL) > 32)
            StartMenuUsage_SetLastUsed(SM2_RECENT_LINK_KEY, szPath);
    }

    VOID ScrollBy(int dy)
    {
        POINT pt;

        m_iScroll += dy;
        ClampScroll();
        /* The row under a still cursor changes with the scroll */
        if (m_bTracking && GetCursorPos(&pt) && ScreenToClient(&pt))
            m_iHot = HitTest(pt);
        InvalidateRect(NULL, FALSE);
    }

    /* Keys while the list or the jump grid has the focus; TRUE when taken */
    BOOL OnListKey(UINT vk)
    {
        if (m_bJump)
        {
            switch (vk)
            {
                case VK_LEFT:  if (m_iJumpSel > 0) m_iJumpSel--; break;
                case VK_RIGHT: if (m_iJumpSel + 1 < SM3_JUMP_CELLS) m_iJumpSel++; break;
                case VK_UP:    if (m_iJumpSel >= SM3_JUMP_COLS) m_iJumpSel -= SM3_JUMP_COLS; break;
                case VK_DOWN:  if (m_iJumpSel + SM3_JUMP_COLS < SM3_JUMP_CELLS) m_iJumpSel += SM3_JUMP_COLS; break;
                case VK_RETURN:
                case VK_SPACE:
                    JumpTo(m_iJumpSel);
                    break;
                default:
                    return FALSE;
            }
            InvalidateRect(NULL, FALSE);
            return TRUE;
        }

        int cRows = (int)m_Rows.GetCount();
        int cPage = ListH() / RowH();
        if (cPage < 1)
            cPage = 1;
        if (cRows == 0)
            return FALSE;
        if (m_iRowSel < 0 || m_iRowSel >= cRows)
            m_iRowSel = 0;

        switch (vk)
        {
            case VK_UP:
                if (m_iRowSel == 0)
                {
                    SetFocusZone(SM3F_SEARCH);
                    ::SetFocus(m_hwndEdit);
                    return TRUE;
                }
                m_iRowSel--;
                break;
            case VK_DOWN:
                if (m_iRowSel + 1 < cRows)
                    m_iRowSel++;
                break;
            case VK_PRIOR:
                m_iRowSel = m_iRowSel > cPage ? m_iRowSel - cPage : 0;
                break;
            case VK_NEXT:
                m_iRowSel = m_iRowSel + cPage < cRows ? m_iRowSel + cPage : cRows - 1;
                break;
            case VK_HOME:
                m_iRowSel = 0;
                break;
            case VK_END:
                m_iRowSel = cRows - 1;
                break;
            case VK_RIGHT:
                if (m_Rows[m_iRowSel].Kind == SM3R_FOLDER && !IsExpanded(m_Rows[m_iRowSel].pEntry))
                    ToggleFolder(m_iRowSel);
                break;
            case VK_LEFT:
                while (m_iRowSel > 0 && m_Rows[m_iRowSel].Kind == SM3R_CHILD)
                    m_iRowSel--;
                if (m_Rows[m_iRowSel].Kind == SM3R_FOLDER && IsExpanded(m_Rows[m_iRowSel].pEntry))
                    ToggleFolder(m_iRowSel);
                break;
            case VK_RETURN:
            case VK_SPACE:
                ActivateRow(m_iRowSel);
                return TRUE;
            default:
                return FALSE;
        }
        EnsureRowVisible(m_iRowSel);
        InvalidateRect(NULL, FALSE);
        return TRUE;
    }

    VOID DrawRowIcon(HDC hdc, APPSINDEX_ENTRY *pEntry, int x, int y)
    {
        int iIcon = CAppsIndex::GetIconIndex(pEntry, TRUE);
        if (iIcon < 0 || !m_himlLarge)
            return;
        /* The system list holds 32 px icons; the row shows them at 24 px */
        HICON hIcon = ImageList_GetIcon(m_himlLarge, iIcon, ILD_NORMAL);
        if (hIcon)
        {
            DrawIconEx(hdc, x, y, hIcon, Sc(SM3_ROW_ICON), Sc(SM3_ROW_ICON), 0, NULL, DI_NORMAL);
            DestroyIcon(hIcon);
        }
    }

    VOID FillHot(HDC hdc, const RECT &rc, BOOL bPressed)
    {
        HBRUSH hbr = CreateSolidBrush(bPressed ? g_SM3Pal.CellPressed : g_SM3Pal.CellHover);
        HGDIOBJ hbrOld = SelectObject(hdc, hbr);
        HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
        RoundRect(hdc, rc.left, rc.top, rc.right + 1, rc.bottom + 1, Sc(SM3_CELL_RADIUS) * 2, Sc(SM3_CELL_RADIUS) * 2);
        SelectObject(hdc, hPenOld);
        SelectObject(hdc, hbrOld);
        DeleteObject(hbr);
    }

    VOID DrawFolderChevron(HDC hdc, const RECT &rc, BOOL bOpen)
    {
        int x = rc.right - Sc(24), cy = (rc.top + rc.bottom) / 2;
        HPEN hPen = CreatePen(PS_SOLID, 1, g_SM3Pal.Text);
        HGDIOBJ hPenOld = SelectObject(hdc, hPen);
        if (bOpen)
        {
            MoveToEx(hdc, x - Sc(4), cy + Sc(2), NULL);
            LineTo(hdc, x, cy - Sc(2));
            LineTo(hdc, x + Sc(5), cy + Sc(3));
        }
        else
        {
            MoveToEx(hdc, x - Sc(4), cy - Sc(2), NULL);
            LineTo(hdc, x, cy + Sc(2));
            LineTo(hdc, x + Sc(5), cy - Sc(3));
        }
        SelectObject(hdc, hPenOld);
        DeleteObject(hPen);
    }

    VOID DrawAllApps(HDC hdc)
    {
        int iSaved = SaveDC(hdc);
        IntersectClipRect(hdc, m_rcList.left, m_rcList.top, m_rcList.right, m_rcList.bottom);

        if (m_bJump)
        {
            for (int i = 0; i < SM3_JUMP_CELLS; i++)
            {
                RECT rc = JumpRect(i);
                BOOL bPresent = GroupPresent(SM3JumpGroup(i));
                if (bPresent && (m_iHot == SM3H_JUMP0 + i || (m_iFocus == SM3F_LIST && m_iJumpSel == i)))
                    FillHot(hdc, rc, m_iPressed == SM3H_JUMP0 + i);
                WCHAR sz[2] = { SM3JumpGroup(i), 0 };
                DrawTextAt(hdc, m_hFontHeader, bPresent ? g_SM3Pal.Text : g_SM3Pal.Cue, sz, &rc, DT_CENTER | DT_VCENTER);
            }
            RestoreDC(hdc, iSaved);
            return;
        }

        int iFirst = m_iScroll / RowH();
        int iLast = (m_iScroll + ListH()) / RowH();
        for (int i = iFirst; i <= iLast && (SIZE_T)i < m_Rows.GetCount(); i++)
        {
            const SM3ROW &Row = m_Rows[i];
            RECT rc = RowRect(i);
            if (m_iHot == SM3H_ROW0 + i || (m_iFocus == SM3F_LIST && m_iRowSel == i))
                FillHot(hdc, rc, m_iPressed == SM3H_ROW0 + i);

            int x = rc.left + Sc(12);
            if (Row.Kind == SM3R_HEADER)
            {
                WCHAR sz[2] = { Row.Group, 0 };
                RECT rcText = { x, rc.top, rc.right, rc.bottom };
                DrawTextAt(hdc, m_hFontHeader, g_SM3Pal.Text, sz, &rcText, DT_LEFT | DT_VCENTER);
                continue;
            }

            if (Row.Kind == SM3R_CHILD)
                x += Sc(SM3_ROW_INDENT);
            DrawRowIcon(hdc, Row.pEntry, x, rc.top + (RowH() - Sc(SM3_ROW_ICON)) / 2);
            RECT rcText = { x + Sc(SM3_ROW_ICON + 12), rc.top, rc.right - Sc(36), rc.bottom };
            DrawTextAt(hdc, m_hFontText, g_SM3Pal.Text, Row.pEntry->Name, &rcText,
                       DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            if (Row.Kind == SM3R_FOLDER)
                DrawFolderChevron(hdc, rc, IsExpanded(Row.pEntry));
        }
        RestoreDC(hdc, iSaved);

        /* A thin scroll thumb while the list is longer than the page */
        int cy = ContentH();
        if (cy > ListH() && ListH() > 0)
        {
            int hThumb = MulDiv(ListH(), ListH(), cy);
            if (hThumb < Sc(24))
                hThumb = Sc(24);
            int yThumb = m_rcList.top + MulDiv(m_iScroll, ListH() - hThumb, cy - ListH());
            RECT rcThumb = { Sc(SM3_SCROLL_X), yThumb, Sc(SM3_SCROLL_X + SM3_SCROLL_W), yThumb + hThumb };
            HBRUSH hbr = CreateSolidBrush(g_SM3Pal.Dot);
            HGDIOBJ hbrOld = SelectObject(hdc, hbr);
            HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
            RoundRect(hdc, rcThumb.left, rcThumb.top, rcThumb.right + 1, rcThumb.bottom + 1, Sc(3), Sc(3));
            SelectObject(hdc, hPenOld);
            SelectObject(hdc, hbrOld);
            DeleteObject(hbr);
        }
    }

    /* ---- Search results --------------------------------------------------------- */

    VOID EndSearch()
    {
        m_bSearch = FALSE;
        m_Results.SetCount(0);
        m_ResRects.SetCount(0);
        m_iResSel = -1;
    }

    static int ResultGroup(SMSEARCHKIND Kind)
    {
        return Kind == SMSK_APP ? IDS_SMS_APPS : (Kind == SMSK_SETTING ? IDS_SMS_SETTINGS : IDS_SMS_DOCUMENTS);
    }

    /* Rows top-down: Best match, then each kind under its own header; rows that do not fit are left out */
    VOID LayoutResults()
    {
        int x0 = Sc(SM3_HEADER_X), x1 = m_size.cx - Sc(SM3_HEADER_X);
        int y = m_rcSearch.bottom + Sc(16) + Sc(SM3_RES_HEADER_H);
        int yMax = FromBottom(SM3_SEPARATOR_Y) - Sc(8);
        SMSEARCHKIND LastKind = SMSK_COUNT;

        m_ResRects.SetCount(0);
        for (SIZE_T i = 0; i < m_Results.GetCount(); i++)
        {
            SMSEARCHKIND Kind = m_Search.Item(m_Results[i])->Kind;
            int h = Sc(i == 0 ? SM3_RES_BEST_H : SM3_RES_ROW_H);

            if (i > 0 && (i == 1 || Kind != LastKind))
                y += Sc(8) + Sc(SM3_RES_HEADER_H);
            if (y + h > yMax)
                break;
            RECT rc = { x0, y, x1, y + h };
            m_ResRects.Add(rc);
            y += h;
            LastKind = Kind;
        }
        if (m_iResSel >= (int)m_ResRects.GetCount())
            m_iResSel = (int)m_ResRects.GetCount() - 1;
    }

    VOID UpdateSearch()
    {
        WCHAR szText[256];

        ::GetWindowTextW(m_hwndEdit, szText, _countof(szText));
        if (!szText[0])
        {
            EndSearch();
            InvalidateRect(NULL, FALSE);
            return;
        }
        if (!m_bIndexFresh)
        {
            m_Search.Refresh();
            m_bIndexFresh = TRUE;
        }
        m_Search.Query(szText, m_Results, SM3_RESULTS_MAX);

        CAtlArray<SIZE_T> Ordered;
        if (m_Results.GetCount())
            Ordered.Add(m_Results[0]);
        for (int k = SMSK_APP; k < SMSK_COUNT; k++)
        {
            for (SIZE_T i = 1; i < m_Results.GetCount(); i++)
            {
                if (m_Search.Item(m_Results[i])->Kind == k)
                    Ordered.Add(m_Results[i]);
            }
        }
        m_Results.SetCount(0);
        for (SIZE_T i = 0; i < Ordered.GetCount(); i++)
            m_Results.Add(Ordered[i]);

        m_bSearch = TRUE;
        m_bAllApps = FALSE;
        m_bJump = FALSE;
        m_iRowSel = -1;
        m_iResSel = m_Results.GetCount() ? 0 : -1;
        m_iFocus = SM3F_SEARCH;
        m_iHot = SM3H_NONE;
        LayoutResults();
        InvalidateRect(NULL, FALSE);
    }

    VOID LaunchResult(int iRow)
    {
        if (iRow < 0 || iRow >= (int)m_ResRects.GetCount())
            return;
        SIZE_T idx = m_Results[iRow];
        Hide();
        m_Search.Launch(NULL, idx);
    }

    VOID MoveResult(int delta)
    {
        int c = (int)m_ResRects.GetCount();
        if (!c)
            return;
        m_iResSel = (m_iResSel + delta + c) % c;
        InvalidateRect(NULL, FALSE);
    }

    VOID DrawResults(HDC hdc)
    {
        RECT rcText;
        SMSEARCHKIND LastKind = SMSK_COUNT;

        if (!m_ResRects.GetCount())
        {
            WCHAR szText[256], szLine[320];
            ::GetWindowTextW(m_hwndEdit, szText, _countof(szText));
            StringCchPrintfW(szLine, _countof(szLine), SM2Str(IDS_SMS_NORESULTS), szText);
            SetRect(&rcText, Sc(SM3_HEADER_X), m_rcSearch.bottom + Sc(24), m_size.cx - Sc(SM3_HEADER_X),
                    m_rcSearch.bottom + Sc(60));
            DrawTextAt(hdc, m_hFontText, g_SM3Pal.Cue, szLine, &rcText, DT_LEFT | DT_TOP | DT_END_ELLIPSIS);
            return;
        }

        for (SIZE_T i = 0; i < m_ResRects.GetCount(); i++)
        {
            SMSEARCHITEM *pItem = m_Search.Item(m_Results[i]);
            RECT rc = m_ResRects[i];

            if (i == 0 || i == 1 || pItem->Kind != LastKind)
            {
                SetRect(&rcText, rc.left, rc.top - Sc(SM3_RES_HEADER_H), rc.right, rc.top - Sc(6));
                DrawTextAt(hdc, m_hFontHeader, g_SM3Pal.Text,
                           SM2Str(i == 0 ? IDS_SMS_BESTMATCH : ResultGroup(pItem->Kind)), &rcText,
                           DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
            }
            LastKind = pItem->Kind;

            if (m_iHot == SM3H_RES0 + (int)i || m_iResSel == (int)i)
            {
                HBRUSH hbr = CreateSolidBrush(m_iPressed == SM3H_RES0 + (int)i ? g_SM3Pal.CellPressed : g_SM3Pal.CellHover);
                HGDIOBJ hbrOld = SelectObject(hdc, hbr);
                HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
                RoundRect(hdc, rc.left, rc.top, rc.right + 1, rc.bottom + 1,
                          Sc(SM3_CELL_RADIUS) * 2, Sc(SM3_CELL_RADIUS) * 2);
                SelectObject(hdc, hPenOld);
                SelectObject(hdc, hbrOld);
                DeleteObject(hbr);
            }

            int cx = Sc(i == 0 ? 32 : 16);
            HICON hIcon = (i == 0) ? m_Search.LargeIcon(m_Results[i]) : m_Search.SmallIcon(m_Results[i]);
            int xText = rc.left + Sc(12) + cx + Sc(12);
            if (hIcon)
                DrawIconEx(hdc, rc.left + Sc(12), (rc.top + rc.bottom - cx) / 2, hIcon, cx, cx, 0, NULL, DI_NORMAL);

            if (i == 0)
            {
                static const UINT KindIds[] = { IDS_SMS_KIND_APP, IDS_SMS_KIND_SETTING, IDS_SMS_KIND_FILE };
                SetRect(&rcText, xText, rc.top + Sc(10), rc.right - Sc(12), (rc.top + rc.bottom) / 2 + Sc(2));
                DrawTextAt(hdc, m_hFontText, g_SM3Pal.Text, pItem->Name, &rcText,
                           DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS);
                SetRect(&rcText, xText, (rc.top + rc.bottom) / 2 + Sc(2), rc.right - Sc(12), rc.bottom - Sc(8));
                DrawTextAt(hdc, m_hFontSmall, g_SM3Pal.Cue, SM2Str(KindIds[pItem->Kind]), &rcText,
                           DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
            else
            {
                SetRect(&rcText, xText, rc.top, rc.right - Sc(12), rc.bottom);
                DrawTextAt(hdc, m_hFontText, g_SM3Pal.Text, pItem->Name, &rcText,
                           DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
        }
    }

    /* ---- Pinned grid ------------------------------------------------------------ */

    int PerPage() const { return SM3_GRID_COLS * SM3_GRID_ROWS; }

    int PageCount() const
    {
        return (int)((m_Pins.GetCount() + PerPage() - 1) / PerPage());
    }

    int VisibleCount() const
    {
        int cLeft = (int)m_Pins.GetCount() - m_iPage * PerPage();
        return cLeft < 0 ? 0 : (cLeft > PerPage() ? PerPage() : cLeft);
    }

    RECT CellRect(int iVisible) const
    {
        RECT rc;
        int col = iVisible % SM3_GRID_COLS, row = iVisible / SM3_GRID_COLS;
        rc.left = Sc(SM3_GRID_X + col * SM3_CELL_W);
        rc.top = Sc(SM3_GRID_Y + row * SM3_CELL_H);
        rc.right = Sc(SM3_GRID_X + (col + 1) * SM3_CELL_W);
        rc.bottom = Sc(SM3_GRID_Y + (row + 1) * SM3_CELL_H);
        return rc;
    }

    static BOOL CALLBACK AddPinCallback(PCWSTR pszShortcut, PCWSTR pszTarget, PCWSTR pszAppId,
                                        const FILETIME *pCreationTime, LPARAM lParam)
    {
        CAtlArray<SM3PIN> *pPins = (CAtlArray<SM3PIN> *)lParam;
        SM3PIN Pin;
        SHFILEINFOW sfi;

        ZeroMemory(&Pin, sizeof(Pin));
        if (FAILED(StringCchCopyW(Pin.szShortcut, _countof(Pin.szShortcut), pszShortcut)))
            return TRUE;
        StringCchCopyW(Pin.szName, _countof(Pin.szName), PathFindFileNameW(pszShortcut));
        PathRemoveExtensionW(Pin.szName);

        ZeroMemory(&sfi, sizeof(sfi));
        if (SHGetFileInfoW(pszShortcut, 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON))
            Pin.hIcon = sfi.hIcon;
        pPins->Add(Pin);
        return TRUE;
    }

    VOID FreePins()
    {
        for (SIZE_T i = 0; i < m_Pins.GetCount(); i++)
        {
            if (m_Pins[i].hIcon)
                DestroyIcon(m_Pins[i].hIcon);
        }
        m_Pins.SetCount(0);
    }

    VOID ReloadPins()
    {
        FreePins();
        /* The policy that hides Pin to Start also hides the pinned section */
        if (!StartPin_IsDisabled())
        {
            StartPin_SeedDefaults(g_StartPinDefaults, _countof(g_StartPinDefaults));
            StartPin_Enum(AddPinCallback, (LPARAM)&m_Pins);
        }
        if (m_iPage >= PageCount())
            m_iPage = PageCount() ? PageCount() - 1 : 0;
        if (IsWindow())
            InvalidateRect(NULL, FALSE);
    }

    VOID LaunchPin(int iVisible)
    {
        int idx = m_iPage * PerPage() + iVisible;
        WCHAR szPath[MAX_PATH];

        if (idx < 0 || (SIZE_T)idx >= m_Pins.GetCount())
            return;
        StringCchCopyW(szPath, _countof(szPath), m_Pins[idx].szShortcut);
        Hide();
        if ((INT_PTR)ShellExecuteW(NULL, NULL, szPath, NULL, NULL, SW_SHOWNORMAL) > 32)
            StartMenuUsage_SetLastUsed(SM2_RECENT_LINK_KEY, szPath);
    }

    /* The shortcut's own shell menu; Unpin from Start and Pin to Taskbar come from shell32 */
    VOID ShowPinContextMenu(int iVisible, POINT ptScreen)
    {
        int idx = m_iPage * PerPage() + iVisible;
        if (idx < 0 || (SIZE_T)idx >= m_Pins.GetCount())
            return;
        WCHAR szPath[MAX_PATH];
        StringCchCopyW(szPath, _countof(szPath), m_Pins[idx].szShortcut);
        ShowItemContextMenu(szPath, ptScreen);
    }

    /* The shell menu of a pinned or listed item: Pin to Start, Pin to taskbar,
       Open file location and the rest come from shell32 */
    VOID ShowItemContextMenu(LPCWSTR pszPath, POINT ptScreen)
    {
        CComHeapPtr<ITEMIDLIST> pidl;
        if (FAILED(SHParseDisplayName(pszPath, NULL, &pidl, 0, NULL)))
            return;
        CComPtr<IShellFolder> Parent;
        PCUITEMID_CHILD pidlChild;
        if (FAILED(SHBindToParent(pidl, IID_PPV_ARG(IShellFolder, &Parent), &pidlChild)))
            return;
        CComPtr<IContextMenu> Menu;
        if (FAILED(Parent->GetUIObjectOf(m_hWnd, 1, &pidlChild, IID_IContextMenu, NULL, (void **)&Menu)))
            return;

        HMENU hMenu = CreatePopupMenu();
        if (!hMenu)
            return;
        const UINT idFirst = 1, idLast = 0x7fff;
        if (FAILED(Menu->QueryContextMenu(hMenu, 0, idFirst, idLast, CMF_NORMAL)) || GetMenuItemCount(hMenu) == 0)
        {
            DestroyMenu(hMenu);
            return;
        }

        /* Owner-drawn and dynamic submenus (Send to) need the menu messages forwarded */
        m_ContextMenu2.Release();
        m_ContextMenu3.Release();
        Menu->QueryInterface(IID_PPV_ARG(IContextMenu3, &m_ContextMenu3));
        if (!m_ContextMenu3)
            Menu->QueryInterface(IID_PPV_ARG(IContextMenu2, &m_ContextMenu2));

        m_bInMenu = TRUE;
        UINT idCmd = TrackPopupMenuEx(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, ptScreen.x, ptScreen.y, m_hWnd, NULL);
        m_bInMenu = FALSE;
        m_ContextMenu3.Release();
        m_ContextMenu2.Release();
        DestroyMenu(hMenu);

        if (m_bDestroyPending)
        {
            StartMenu3DestroyInstance(this);
            return;
        }
        if (idCmd < idFirst)
            return;

        WCHAR szVerb[64] = L"";
        Menu->GetCommandString(idCmd - idFirst, GCS_VERBW, NULL, (LPSTR)szVerb, _countof(szVerb));
        if (lstrcmpiW(szVerb, L"startpin") && lstrcmpiW(szVerb, L"startunpin") &&
            lstrcmpiW(szVerb, L"taskbarpin") && lstrcmpiW(szVerb, L"taskbarunpin"))
            Hide();

        CMINVOKECOMMANDINFOEX Info = { sizeof(Info) };
        Info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        Info.hwnd = m_hWnd;
        Info.lpVerb = MAKEINTRESOURCEA(idCmd - idFirst);
        Info.lpVerbW = MAKEINTRESOURCEW(idCmd - idFirst);
        Info.nShow = SW_SHOWNORMAL;
        Info.ptInvoke = ptScreen;
        Menu->InvokeCommand((LPCMINVOKECOMMANDINFO)&Info);
        /* A pin change comes back through StartMenu3_PinsChanged */
    }

    VOID DrawPins(HDC hdc)
    {
        int cVisible = VisibleCount();

        /* Cells end at the grid rectangle, which a clamped menu cuts at the bottom bar */
        int iSaved = SaveDC(hdc);
        IntersectClipRect(hdc, m_rcGrid.left, m_rcGrid.top, m_rcGrid.right, m_rcGrid.bottom);

        for (int i = 0; i < cVisible; i++)
        {
            const SM3PIN &Pin = m_Pins[m_iPage * PerPage() + i];
            RECT rc = CellRect(i);

            if (m_iHot == SM3H_PIN0 + i || (m_iFocus == SM3F_PINS && m_iSel == i))
            {
                HBRUSH hbr = CreateSolidBrush(m_iPressed == SM3H_PIN0 + i ? g_SM3Pal.CellPressed : g_SM3Pal.CellHover);
                HGDIOBJ hbrOld = SelectObject(hdc, hbr);
                HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
                RoundRect(hdc, rc.left, rc.top, rc.right + 1, rc.bottom + 1,
                          Sc(SM3_CELL_RADIUS) * 2, Sc(SM3_CELL_RADIUS) * 2);
                SelectObject(hdc, hPenOld);
                SelectObject(hdc, hbrOld);
                DeleteObject(hbr);
            }

            int cx = Sc(SM3_CELL_ICON);
            if (Pin.hIcon)
                DrawIconEx(hdc, (rc.left + rc.right - cx) / 2, rc.top + Sc(SM3_CELL_ICON_Y), Pin.hIcon, cx, cx, 0, NULL, DI_NORMAL);

            RECT rcLabel = { rc.left + Sc(4), rc.top + Sc(SM3_CELL_LABEL_Y),
                             rc.right - Sc(4), rc.top + Sc(SM3_CELL_LABEL_Y + SM3_CELL_LABEL_H) };
            HGDIOBJ hOld = SelectObject(hdc, m_hFontSmall);
            SetTextColor(hdc, g_SM3Pal.Text);
            /* Two centred lines, wrapped on words, clipped like the reference */
            DrawTextW(hdc, Pin.szName, -1, &rcLabel, DT_CENTER | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(hdc, hOld);
        }

        RestoreDC(hdc, iSaved);

        /* Page dots: one colour, the current page's dot is the larger one */
        int cPages = PageCount();
        if (cPages > 1)
        {
            int yFirst = (m_rcGrid.top + m_rcGrid.bottom) / 2 - (cPages - 1) * Sc(SM3_DOT_GAP) / 2;
            HBRUSH hbr = CreateSolidBrush(g_SM3Pal.Dot);
            HGDIOBJ hbrOld = SelectObject(hdc, hbr);
            HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
            for (int p = 0; p < cPages; p++)
            {
                int d = Sc(p == m_iPage ? SM3_DOT_ACTIVE_D : SM3_DOT_D);
                int x = Sc(SM3_DOTS_X) - d / 2, y = yFirst + p * Sc(SM3_DOT_GAP) - d / 2;
                Ellipse(hdc, x, y, x + d + 1, y + d + 1);
            }
            SelectObject(hdc, hPenOld);
            SelectObject(hdc, hbrOld);
            DeleteObject(hbr);
        }
    }

    /* ---- Keyboard --------------------------------------------------------------- */

    /* Next zone in the reference's Tab order (search, grid, All apps, account);
       the grid is skipped while it has nothing to show, the power button is
       reached with Right from the account */
    int NextFocusZone(int iZone, int dir) const
    {
        static const int MainOrder[] = { SM3F_SEARCH, SM3F_PINS, SM3F_ALLAPPS, SM3F_MORE, SM3F_USER };
        static const int AppsOrder[] = { SM3F_SEARCH, SM3F_LIST, SM3F_ALLAPPS, SM3F_USER };
        const int *Order = m_bAllApps ? AppsOrder : MainOrder;
        if (iZone == SM3F_POWER)
            iZone = SM3F_USER;
        const int cZones = m_bAllApps ? (int)_countof(AppsOrder) : (int)_countof(MainOrder);
        int i = 0;

        while (i < cZones && Order[i] != iZone)
            i++;
        for (int n = 0; n < cZones; n++)
        {
            i = (i + dir + cZones) % cZones;
            if (Order[i] == SM3F_PINS && VisibleCount() == 0)
                continue;
            if (Order[i] == SM3F_LIST && m_Rows.GetCount() == 0)
                continue;
            if (Order[i] == SM3F_MORE && m_bClamped)
                continue;
            return Order[i];
        }
        return SM3F_SEARCH;
    }

    VOID SetFocusZone(int iZone)
    {
        m_iFocus = iZone;
        if (iZone == SM3F_PINS)
        {
            if (m_iSel < 0 || m_iSel >= VisibleCount())
                m_iSel = 0;
        }
        else
        {
            m_iSel = -1;
        }
        if (iZone == SM3F_LIST && m_Rows.GetCount())
        {
            if (m_iRowSel < 0 || (SIZE_T)m_iRowSel >= m_Rows.GetCount())
                m_iRowSel = m_iScroll / RowH();
            if ((SIZE_T)m_iRowSel >= m_Rows.GetCount())
                m_iRowSel = (int)m_Rows.GetCount() - 1;
            EnsureRowVisible(m_iRowSel);
        }
        InvalidateRect(NULL, FALSE);
    }

    VOID TurnPage(int dir)
    {
        int iPage = m_iPage + dir;

        if (iPage < 0 || iPage >= PageCount())
            return;
        m_iPage = iPage;
        m_iHot = SM3H_NONE;
        if (m_iSel >= VisibleCount())
            m_iSel = VisibleCount() - 1;
        InvalidateRect(NULL, FALSE);
    }

    /* An arrow inside the grid, as the reference moves: Up past the first row goes
       to the search box, Down past the last row turns the page in the same column,
       Left and Right run through the cells in reading order and across pages */
    VOID MoveSel(int dx, int dy)
    {
        int cVisible = VisibleCount();
        if (cVisible == 0 || m_iSel < 0)
            return;

        int col = m_iSel % SM3_GRID_COLS, row = m_iSel / SM3_GRID_COLS;
        int cRows = (cVisible + SM3_GRID_COLS - 1) / SM3_GRID_COLS;

        if (dy < 0 && row == 0)
        {
            SetFocusZone(SM3F_SEARCH);
            return;
        }
        if (dy > 0 && (row == cRows - 1 || m_iSel + SM3_GRID_COLS >= cVisible))
        {
            if (m_iPage + 1 < PageCount())
            {
                TurnPage(1);
                m_iSel = col < VisibleCount() ? col : VisibleCount() - 1;
                InvalidateRect(NULL, FALSE);
            }
            return;
        }
        if (dx > 0 && m_iSel == cVisible - 1)
        {
            if (m_iPage + 1 < PageCount())
            {
                TurnPage(1);
                m_iSel = 0;
                InvalidateRect(NULL, FALSE);
            }
            return;
        }
        if (dx < 0 && m_iSel == 0)
        {
            if (m_iPage > 0)
            {
                TurnPage(-1);
                m_iSel = VisibleCount() - 1;
                InvalidateRect(NULL, FALSE);
            }
            return;
        }

        int iNew = m_iSel + dx + dy * SM3_GRID_COLS;
        if (iNew < 0)
            iNew = 0;
        if (iNew >= cVisible)
            iNew = cVisible - 1;
        m_iSel = iNew;
        InvalidateRect(NULL, FALSE);
    }

    /* Keys the search box hands over; TRUE when the menu took the key */
    BOOL OnEditKey(UINT vk)
    {
        BOOL bShift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        switch (vk)
        {
            case VK_ESCAPE:
                if (m_bJump)
                {
                    m_bJump = FALSE;
                    InvalidateRect(NULL, FALSE);
                }
                else if (m_bAllApps)
                {
                    ShowMain();
                }
                else
                {
                    Hide();
                }
                return TRUE;
            case VK_TAB:
                if (m_bSearch)
                    SetFocusZone(m_iFocus == SM3F_SEARCH ? SM3F_USER : SM3F_SEARCH);
                else
                    SetFocusZone(NextFocusZone(m_iFocus, bShift ? -1 : 1));
                return TRUE;
            case VK_F10:
                if (!bShift)
                    return FALSE;
                /* fall through */
            case VK_APPS:
                if (m_iFocus == SM3F_LIST && !m_bJump && m_iRowSel >= 0 && (SIZE_T)m_iRowSel < m_Rows.GetCount() &&
                    m_Rows[m_iRowSel].pEntry && m_Rows[m_iRowSel].Kind != SM3R_FOLDER)
                {
                    RECT rc = RowRect(m_iRowSel);
                    POINT pt = { rc.left + Sc(SM3_ROW_ICON + 24), (rc.top + rc.bottom) / 2 };
                    ClientToScreen(&pt);
                    CStringW Path = m_Rows[m_iRowSel].pEntry->Path;
                    ShowItemContextMenu(Path, pt);
                }
                else if (m_iFocus == SM3F_PINS && m_iSel >= 0 && m_iSel < VisibleCount())
                {
                    RECT rc = CellRect(m_iSel);
                    POINT pt = { (rc.left + rc.right) / 2, rc.top + Sc(SM3_CELL_LABEL_Y) };
                    ClientToScreen(&pt);
                    ShowPinContextMenu(m_iSel, pt);
                }
                return TRUE;
        }

        if (m_iFocus == SM3F_SEARCH && m_bSearch)
        {
            /* While searching the caret stays in the box: arrows walk the results, Enter opens */
            switch (vk)
            {
                case VK_DOWN:
                    MoveResult(1);
                    return TRUE;
                case VK_UP:
                    MoveResult(-1);
                    return TRUE;
                case VK_RETURN:
                    LaunchResult(m_iResSel);
                    return TRUE;
            }
            return FALSE;
        }

        if (m_iFocus == SM3F_SEARCH)
        {
            /* The edit keeps its caret keys; Down leaves it */
            if (vk == VK_DOWN)
            {
                SetFocusZone(NextFocusZone(SM3F_SEARCH, 1));
                return TRUE;
            }
            return FALSE;
        }

        if (m_iFocus == SM3F_LIST)
            return OnListKey(vk);

        BOOL bPins = (m_iFocus == SM3F_PINS);
        switch (vk)
        {
            case VK_LEFT:
                if (bPins) MoveSel(-1, 0);
                else if (m_iFocus == SM3F_POWER) SetFocusZone(SM3F_USER);
                else SetFocusZone(NextFocusZone(m_iFocus, -1));
                return TRUE;
            case VK_RIGHT:
                if (bPins) MoveSel(1, 0);
                else if (m_iFocus == SM3F_USER) SetFocusZone(SM3F_POWER);
                else SetFocusZone(NextFocusZone(m_iFocus, 1));
                return TRUE;
            case VK_UP:
                if (bPins) MoveSel(0, -1); else SetFocusZone(NextFocusZone(m_iFocus, -1));
                return TRUE;
            case VK_DOWN:
                if (bPins) MoveSel(0, 1); else SetFocusZone(NextFocusZone(m_iFocus, 1));
                return TRUE;
            case VK_PRIOR:
                if (bPins) TurnPage(-1);
                return TRUE;
            case VK_NEXT:
                if (bPins) TurnPage(1);
                return TRUE;
            case VK_HOME:
                if (bPins) { m_iSel = 0; InvalidateRect(NULL, FALSE); }
                return TRUE;
            case VK_END:
                if (bPins) { m_iSel = VisibleCount() - 1; InvalidateRect(NULL, FALSE); }
                return TRUE;
            case VK_RETURN:
            case VK_SPACE:
                if (bPins)
                    LaunchPin(m_iSel);
                else if (m_iFocus == SM3F_POWER)
                    ShowPowerMenu();
                else if (m_iFocus == SM3F_ALLAPPS && m_bAllApps)
                    ShowMain();
                else if (m_iFocus == SM3F_ALLAPPS)
                    ShowAllApps(TRUE);
                else if (m_iFocus == SM3F_USER)
                    ShowUserMenu();
                return TRUE;
        }
        return FALSE;
    }

    VOID DrawFocus(HDC hdc)
    {
        RECT rc;

        switch (m_iFocus)
        {
            case SM3F_PINS:
                if (m_bSearch || m_iSel < 0 || m_iSel >= VisibleCount())
                    return;
                rc = CellRect(m_iSel);
                break;
            case SM3F_LIST:
                if (m_bJump)
                {
                    rc = JumpRect(m_iJumpSel);
                    break;
                }
                if (m_iRowSel < 0 || (SIZE_T)m_iRowSel >= m_Rows.GetCount())
                    return;
                rc = RowRect(m_iRowSel);
                if (rc.top < m_rcList.top || rc.bottom > m_rcList.bottom)
                    return;
                break;
            case SM3F_ALLAPPS:
                rc = m_rcAllApps;
                InflateRect(&rc, Sc(4), Sc(4));
                break;
            case SM3F_MORE:
                rc = m_rcMore;
                InflateRect(&rc, Sc(4), Sc(4));
                break;
            case SM3F_USER:
                rc = m_rcUser;
                rc.right = m_rcName.right;
                InflateRect(&rc, Sc(6), Sc(6));
                break;
            case SM3F_POWER:
                rc = m_rcPower;
                break;
            default:
                return;
        }

        /* The reference ring is the text colour, 2 px, on the cell edge */
        HPEN hPen = CreatePen(PS_SOLID, Sc(2), g_SM3Pal.Text);
        HGDIOBJ hPenOld = SelectObject(hdc, hPen);
        HGDIOBJ hbrOld = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, Sc(SM3_CELL_RADIUS) * 2, Sc(SM3_CELL_RADIUS) * 2);
        SelectObject(hdc, hbrOld);
        SelectObject(hdc, hPenOld);
        DeleteObject(hPen);
    }

    int HitTest(POINT pt)
    {
        if (m_bSearch)
        {
            for (SIZE_T i = 0; i < m_ResRects.GetCount(); i++)
            {
                if (PtInRect(&m_ResRects[i], pt))
                    return SM3H_RES0 + (int)i;
            }
            if (PtInRect(&m_rcPower, pt))
                return SM3H_POWER;
            if (PtInRect(&m_rcUser, pt) || PtInRect(&m_rcName, pt))
                return SM3H_USER;
            return SM3H_NONE;
        }
        if (m_bAllApps)
        {
            if (PtInRect(&m_rcAllApps, pt))
                return SM3H_BACK;
            if (PtInRect(&m_rcList, pt))
            {
                if (m_bJump)
                {
                    for (int i = 0; i < SM3_JUMP_CELLS; i++)
                    {
                        RECT rc = JumpRect(i);
                        if (PtInRect(&rc, pt))
                            return GroupPresent(SM3JumpGroup(i)) ? SM3H_JUMP0 + i : SM3H_NONE;
                    }
                    return SM3H_NONE;
                }
                int iRow = (pt.y - m_rcList.top + m_iScroll) / RowH();
                if (iRow >= 0 && (SIZE_T)iRow < m_Rows.GetCount())
                    return SM3H_ROW0 + iRow;
                return SM3H_NONE;
            }
            if (PtInRect(&m_rcPower, pt))
                return SM3H_POWER;
            if (PtInRect(&m_rcUser, pt) || PtInRect(&m_rcName, pt))
                return SM3H_USER;
            return SM3H_NONE;
        }
        if (PtInRect(&m_rcGrid, pt))
        {
            int col = (pt.x - m_rcGrid.left) / Sc(SM3_CELL_W);
            int row = (pt.y - m_rcGrid.top) / Sc(SM3_CELL_H);
            int i = row * SM3_GRID_COLS + col;
            if (col < SM3_GRID_COLS && i < VisibleCount())
                return SM3H_PIN0 + i;
            return SM3H_NONE;
        }
        if (PtInRect(&m_rcAllApps, pt))
            return SM3H_ALLAPPS;
        if (!m_bClamped && PtInRect(&m_rcMore, pt))
            return SM3H_MORE;
        if (PtInRect(&m_rcPower, pt))
            return SM3H_POWER;
        if (PtInRect(&m_rcUser, pt) || PtInRect(&m_rcName, pt))
            return SM3H_USER;
        return SM3H_NONE;
    }

    VOID ShowPowerMenu()
    {
        HMENU hMenu = CreatePopupMenu();
        if (!hMenu)
            return;

        if (StartMenuPower_IsCommandAllowed(SM2F_SLEEP))
            AppendMenuW(hMenu, MF_STRING, SM2F_SLEEP, SM2Str(IDS_SM2_SLEEP));
        if (StartMenuPower_IsCommandAllowed(SM2F_HIBERNATE))
            AppendMenuW(hMenu, MF_STRING, SM2F_HIBERNATE, SM2Str(IDS_SM2_HIBERNATE));
        if (StartMenuPower_IsCommandAllowed(SM2F_SHUTDOWN))
            AppendMenuW(hMenu, MF_STRING, SM2F_SHUTDOWN, SM2Str(IDS_SM2_SHUTDOWN));
        if (StartMenuPower_IsCommandAllowed(SM2F_RESTART))
            AppendMenuW(hMenu, MF_STRING, SM2F_RESTART, SM2Str(IDS_SM2_RESTART));

        POINT pt = { m_rcPower.right, m_rcPower.top };
        ClientToScreen(&pt);

        m_bInMenu = TRUE;
        int nCmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, m_hWnd, NULL);
        m_bInMenu = FALSE;
        DestroyMenu(hMenu);

        if (m_bDestroyPending)
        {
            StartMenu3DestroyInstance(this);
            return;
        }

        if (nCmd)
        {
            Hide();
            StartMenuPower_DoCommand(m_hwndTray, nCmd);
        }
        else if (::GetForegroundWindow() != m_hWnd)
        {
            Hide();
        }
    }

    /* The account flyout: account settings, then lock and sign out */
    VOID ShowUserMenu()
    {
        enum { SM3U_ACCOUNT = 0x100 };
        HMENU hMenu = CreatePopupMenu();
        if (!hMenu)
            return;

        AppendMenuW(hMenu, MF_STRING, SM3U_ACCOUNT, SM2Str(IDS_SM3_ACCOUNTSETTINGS));
        AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
        if (StartMenuPower_IsCommandAllowed(SM2F_LOCK))
            AppendMenuW(hMenu, MF_STRING, SM2F_LOCK, SM2Str(IDS_SM2_LOCK));
        if (StartMenuPower_IsCommandAllowed(SM2F_LOGOFF))
            AppendMenuW(hMenu, MF_STRING, SM2F_LOGOFF, SM2Str(IDS_SM3_SIGNOUT));

        POINT pt = { m_rcUser.left, m_rcUser.top };
        ClientToScreen(&pt);

        m_bInMenu = TRUE;
        int nCmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, m_hWnd, NULL);
        m_bInMenu = FALSE;
        DestroyMenu(hMenu);

        if (m_bDestroyPending)
        {
            StartMenu3DestroyInstance(this);
            return;
        }

        if (nCmd == SM3U_ACCOUNT)
        {
            Hide();
            ShellExecuteW(NULL, NULL, L"ms-settings:yourinfo", NULL, NULL, SW_SHOWNORMAL);
        }
        else if (nCmd)
        {
            Hide();
            StartMenuPower_DoCommand(m_hwndTray, nCmd);
        }
        else if (::GetForegroundWindow() != m_hWnd)
        {
            Hide();
        }
    }

    /* Painting */

    VOID DrawTextAt(HDC hdc, HFONT hFont, COLORREF cr, LPCWSTR psz, const RECT *prc, UINT uFmt)
    {
        HGDIOBJ hOld = SelectObject(hdc, hFont);
        RECT rc = *prc;
        SetTextColor(hdc, cr);
        DrawTextW(hdc, psz, -1, &rc, uFmt | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, hOld);
    }

    VOID DrawSearchPill(HDC hdc)
    {
        HPEN hPen = CreatePen(PS_SOLID, 1, g_SM3Pal.SearchBorder);
        HBRUSH hbr = CreateSolidBrush(g_SM3Pal.SearchFill);
        HGDIOBJ hPenOld = SelectObject(hdc, hPen);
        HGDIOBJ hbrOld = SelectObject(hdc, hbr);
        int r = m_rcSearch.bottom - m_rcSearch.top;
        RoundRect(hdc, m_rcSearch.left, m_rcSearch.top, m_rcSearch.right, m_rcSearch.bottom, r, r);
        SelectObject(hdc, hbrOld);
        SelectObject(hdc, hPenOld);
        DeleteObject(hbr);
        DeleteObject(hPen);

        /* Magnifier: a ring and a handle towards the bottom right */
        int cx = m_rcSearch.left + Sc(SM3_SEARCH_GLYPH_X);
        int cy = (m_rcSearch.top + m_rcSearch.bottom) / 2 - Sc(1);
        int rad = Sc(5);
        hPen = CreatePen(PS_SOLID, Sc(2), g_SM3Pal.Accent);
        hPenOld = SelectObject(hdc, hPen);
        hbrOld = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Ellipse(hdc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
        MoveToEx(hdc, cx + rad - Sc(1), cy + rad - Sc(1), NULL);
        LineTo(hdc, cx + rad + Sc(4), cy + rad + Sc(4));
        SelectObject(hdc, hbrOld);
        SelectObject(hdc, hPenOld);
        DeleteObject(hPen);
    }

    /* The small "text >" buttons on the section header lines (All apps, More) */
    VOID DrawChevronButton(HDC hdc, const RECT &rcButton, UINT idsText, BOOL bHot, BOOL bBack = FALSE)
    {
        HPEN hPen = CreatePen(PS_SOLID, 1, g_SM3Pal.ButtonBorder);
        HBRUSH hbr = CreateSolidBrush(bHot ? g_SM3Pal.HotFill : g_SM3Pal.ButtonFill);
        HGDIOBJ hPenOld = SelectObject(hdc, hPen);
        HGDIOBJ hbrOld = SelectObject(hdc, hbr);
        RoundRect(hdc, rcButton.left, rcButton.top, rcButton.right, rcButton.bottom, Sc(8), Sc(8));
        SelectObject(hdc, hbrOld);
        SelectObject(hdc, hPenOld);
        DeleteObject(hbr);
        DeleteObject(hPen);

        RECT rc = rcButton;
        rc.left += Sc(bBack ? 24 : 12);
        rc.right -= Sc(bBack ? 8 : 20);
        DrawTextAt(hdc, m_hFontSmall, g_SM3Pal.Text, SM2Str(idsText), &rc, DT_LEFT | DT_VCENTER);

        /* Chevron: after the text, or before it on Back */
        int cy = (rcButton.top + rcButton.bottom) / 2;
        hPen = CreatePen(PS_SOLID, 1, g_SM3Pal.Text);
        hPenOld = SelectObject(hdc, hPen);
        if (bBack)
        {
            int x = rcButton.left + Sc(14);
            MoveToEx(hdc, x, cy - Sc(4), NULL);
            LineTo(hdc, x - Sc(4), cy);
            LineTo(hdc, x + 1, cy + Sc(5));
        }
        else
        {
            int x = rcButton.right - Sc(14);
            MoveToEx(hdc, x, cy - Sc(4), NULL);
            LineTo(hdc, x + Sc(4), cy);
            LineTo(hdc, x - 1, cy + Sc(5));
        }
        SelectObject(hdc, hPenOld);
        DeleteObject(hPen);
    }

    VOID DrawAvatar(HDC hdc)
    {
        HBRUSH hbr = CreateSolidBrush(g_SM3Pal.AvatarBg);
        HGDIOBJ hbrOld = SelectObject(hdc, hbr);
        HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
        Ellipse(hdc, m_rcUser.left, m_rcUser.top, m_rcUser.right + 1, m_rcUser.bottom + 1);
        SelectObject(hdc, hbrOld);
        DeleteObject(hbr);

        /* Head and shoulders, clipped to the circle */
        HRGN hrgn = CreateEllipticRgn(m_rcUser.left, m_rcUser.top, m_rcUser.right + 1, m_rcUser.bottom + 1);
        SaveDC(hdc);
        SelectClipRgn(hdc, hrgn);
        hbr = CreateSolidBrush(g_SM3Pal.AvatarFg);
        hbrOld = SelectObject(hdc, hbr);
        int d = m_rcUser.right - m_rcUser.left;
        int cx = (m_rcUser.left + m_rcUser.right) / 2;
        int headR = d * 17 / 100;
        int headCy = m_rcUser.top + d * 38 / 100;
        Ellipse(hdc, cx - headR, headCy - headR, cx + headR + 1, headCy + headR + 1);
        int bodyR = d * 32 / 100;
        int bodyTop = headCy + headR + Sc(2);
        Ellipse(hdc, cx - bodyR, bodyTop, cx + bodyR + 1, bodyTop + bodyR * 2);
        SelectObject(hdc, hbrOld);
        DeleteObject(hbr);
        RestoreDC(hdc, -1);
        DeleteObject(hrgn);
        SelectObject(hdc, hPenOld);
    }

    VOID DrawPowerButton(HDC hdc)
    {
        if (m_iHot == SM3H_POWER)
        {
            HBRUSH hbr = CreateSolidBrush(g_SM3Pal.HotFill);
            HGDIOBJ hbrOld = SelectObject(hdc, hbr);
            HGDIOBJ hPenOld = SelectObject(hdc, GetStockObject(NULL_PEN));
            RoundRect(hdc, m_rcPower.left, m_rcPower.top, m_rcPower.right + 1, m_rcPower.bottom + 1, Sc(8), Sc(8));
            SelectObject(hdc, hPenOld);
            SelectObject(hdc, hbrOld);
            DeleteObject(hbr);
        }

        /* Power glyph: an open ring with the stem through the gap at the top */
        int x0 = Sc(SM3_POWER_X), y0 = FromBottom(SM3_POWER_Y), d = Sc(SM3_POWER_D);
        int cx = x0 + d / 2, cy = y0 + d / 2;
        HPEN hPen = CreatePen(PS_SOLID, Sc(2), g_SM3Pal.Text);
        HGDIOBJ hPenOld = SelectObject(hdc, hPen);
        HGDIOBJ hbrOld = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        SetArcDirection(hdc, AD_CLOCKWISE);
        Arc(hdc, x0 + 1, y0 + 1, x0 + d, y0 + d,
            cx + d * 3 / 10, y0, cx - d * 3 / 10, y0);
        MoveToEx(hdc, cx, y0 - 1, NULL);
        LineTo(hdc, cx, cy);
        SelectObject(hdc, hbrOld);
        SelectObject(hdc, hPenOld);
        DeleteObject(hPen);
    }

    LRESULT OnPaint(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(&ps);
        RECT rc;
        GetClientRect(&rc);

        HDC hdcMem = CreateCompatibleDC(hdc);
        HBITMAP hbm = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
        HGDIOBJ hbmOld = SelectObject(hdcMem, hbm);
        SetBkMode(hdcMem, TRANSPARENT);

        HBRUSH hbr = CreateSolidBrush(g_SM3Pal.MenuBg);
        FillRect(hdcMem, &rc, hbr);
        DeleteObject(hbr);

        RECT rcBottom = { 0, FromBottom(SM3_BOTTOM_Y), rc.right, rc.bottom };
        hbr = CreateSolidBrush(g_SM3Pal.BottomBg);
        FillRect(hdcMem, &rcBottom, hbr);
        DeleteObject(hbr);

        RECT rcSep = { 1, FromBottom(SM3_SEPARATOR_Y), rc.right - 1, FromBottom(SM3_SEPARATOR_Y) + 1 };
        hbr = CreateSolidBrush(g_SM3Pal.Sep);
        FillRect(hdcMem, &rcSep, hbr);
        DeleteObject(hbr);

        DrawSearchPill(hdcMem);

        if (m_bSearch)
            DrawResults(hdcMem);
        else
            DrawHome(hdcMem);
        DrawAvatar(hdcMem);
        DrawTextAt(hdcMem, m_hFontText, g_SM3Pal.Text, m_szUser, &m_rcName, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
        DrawPowerButton(hdcMem);
        DrawFocus(hdcMem);

        /* Border, inside the rounded region */
        HPEN hPen = CreatePen(PS_SOLID, 1, g_SM3Pal.Border);
        HGDIOBJ hPenOld = SelectObject(hdcMem, hPen);
        HGDIOBJ hbrOld = SelectObject(hdcMem, GetStockObject(NULL_BRUSH));
        RoundRect(hdcMem, 0, 0, rc.right, rc.bottom, Sc(SM3_RADIUS) * 2, Sc(SM3_RADIUS) * 2);
        SelectObject(hdcMem, hbrOld);
        SelectObject(hdcMem, hPenOld);
        DeleteObject(hPen);

        BitBlt(hdc, 0, 0, rc.right, rc.bottom, hdcMem, 0, 0, SRCCOPY);
        SelectObject(hdcMem, hbmOld);
        DeleteObject(hbm);
        DeleteDC(hdcMem);
        EndPaint(&ps);
        return 0;
    }

    /* The pinned view: Pinned, Recommended and All apps */
    VOID DrawHome(HDC hdcMem)
    {
        RECT rcText;
        SetRect(&rcText, Sc(SM3_HEADER_X), Sc(SM3_PINNED_Y) - Sc(4), m_rcAllApps.left, Sc(SM3_PINNED_Y) + Sc(18));
        if (m_bAllApps)
        {
            DrawTextAt(hdcMem, m_hFontHeader, g_SM3Pal.Text, SM2Str(IDS_SM3_ALLAPPS), &rcText, DT_LEFT | DT_TOP);
            DrawChevronButton(hdcMem, m_rcAllApps, IDS_SM3_BACK, m_iHot == SM3H_BACK, TRUE);
            DrawAllApps(hdcMem);
            return;
        }

        DrawTextAt(hdcMem, m_hFontHeader, g_SM3Pal.Text, SM2Str(IDS_SM3_PINNED), &rcText, DT_LEFT | DT_TOP);

        /* Recommended: on the reference the section stays empty, header and More
           button only, and it is left out when the monitor clamps the menu */
        if (!m_bClamped)
        {
            SetRect(&rcText, Sc(SM3_HEADER_X), Sc(SM3_RECOMMENDED_Y) - Sc(4), m_rcMore.left, Sc(SM3_RECOMMENDED_Y) + Sc(18));
            DrawTextAt(hdcMem, m_hFontHeader, g_SM3Pal.Text, SM2Str(IDS_SM3_RECOMMENDED), &rcText, DT_LEFT | DT_TOP);
            DrawChevronButton(hdcMem, m_rcMore, IDS_SM3_MORE, m_iHot == SM3H_MORE);
        }

        DrawPins(hdcMem);
        DrawChevronButton(hdcMem, m_rcAllApps, IDS_SM3_ALLAPPS, m_iHot == SM3H_ALLAPPS);
    }

    LRESULT OnEraseBkgnd(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        return 1;
    }

    /* The search box: cue text while empty, Esc closes the menu */
    static LRESULT CALLBACK EditSubclassProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
    {
        CStartMenu3Wnd *pThis = (CStartMenu3Wnd *)dwRefData;

        switch (uMsg)
        {
            case WM_KEYDOWN:
                if (pThis->OnEditKey((UINT)wParam))
                    return 0;
                break;

            case WM_PAINT:
            {
                LRESULT lRet = DefSubclassProc(hwnd, uMsg, wParam, lParam);
                if (::GetWindowTextLengthW(hwnd) == 0)
                {
                    HDC hdc = ::GetDC(hwnd);
                    if (hdc)
                    {
                        RECT rc;
                        ::GetClientRect(hwnd, &rc);
                        SetBkMode(hdc, TRANSPARENT);
                        pThis->DrawTextAt(hdc, pThis->m_hFontText, g_SM3Pal.Cue,
                                          SM2Str(IDS_SM3_SEARCH), &rc, DT_LEFT | DT_VCENTER);
                        ::ReleaseDC(hwnd, hdc);
                    }
                }
                return lRet;
            }

            case WM_CHAR:
                if (wParam == L'\t' || wParam == L'\r')
                    return 0;   /* taken as keys above; keep the edit quiet */
                if (pThis->m_iFocus != SM3F_SEARCH)
                {
                    if (wParam == L' ')
                        return 0;   /* Space acted on the focused element */
                    if (wParam >= L' ')
                        pThis->SetFocusZone(SM3F_SEARCH);   /* typing goes to the search box */
                }
                /* fall through */
            case WM_KEYUP:
                if (::GetWindowTextLengthW(hwnd) <= 1)
                    ::InvalidateRect(hwnd, NULL, TRUE);
                break;
        }
        return DefSubclassProc(hwnd, uMsg, wParam, lParam);
    }

    LRESULT OnCreate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        m_iDpi = (int)ShellGetDpiForWindow(m_hWnd);
        if (m_iDpi <= 0)
            m_iDpi = 96;
        m_size.cx = MenuW();
        m_size.cy = MenuH();

        BuildFonts();
        SM3SelectPalette();

        if (!GetCurrentLoggedOnUserName(m_szUser, _countof(m_szUser)))
            StringCchCopyW(m_szUser, _countof(m_szUser), L"User");

        m_hwndEdit = CreateWindowExW(0, L"EDIT", L"",
                                     WS_CHILD | ES_AUTOHSCROLL | ES_LEFT,
                                     0, 0, 10, 10,
                                     m_hWnd, (HMENU)(INT_PTR)SM3_IDC_SEARCH,
                                     hExplorerInstance, NULL);
        if (m_hwndEdit)
        {
            ::SendMessageW(m_hwndEdit, WM_SETFONT, (WPARAM)m_hFontText, FALSE);
            SetWindowSubclass(m_hwndEdit, EditSubclassProc, 1, (DWORD_PTR)this);
        }

        Layout();
        ApplyRegion();
        ReloadPins();

        SHFILEINFOW sfi = { 0 };
        WCHAR szWindows[MAX_PATH];
        if (!GetWindowsDirectoryW(szWindows, _countof(szWindows)))
            StringCchCopyW(szWindows, _countof(szWindows), L"C:\\");
        m_himlLarge = (HIMAGELIST)SHGetFileInfoW(szWindows, 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_LARGEICON);
        m_Apps.Initialize(m_hWnd, WM_SM3_APPSCHANGED);
        return 0;
    }

    /* A newer build of the index: the open page takes it, a hidden one waits */
    LRESULT OnAppsChanged(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        if (m_bAllApps)
        {
            RefreshRows();
            InvalidateRect(NULL, FALSE);
        }
        else
        {
            ReleaseApps();
        }
        return 0;
    }

    LRESULT OnDestroy(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        KillTimer(SM3_TIMER_ANIM);
        if (m_hwndEdit)
        {
            RemoveWindowSubclass(m_hwndEdit, EditSubclassProc, 1);
            m_hwndEdit = NULL;
        }
        DestroyFonts();
        FreePins();
        ReleaseApps();
        m_Apps.Shutdown();
        return 0;
    }

    LRESULT OnThemeChanged(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        SM3SelectPalette();
        InvalidateRect(NULL, TRUE);
        return 0;
    }

    /* Monitor DPI or display layout changed: rebuild the scaled resources */
    LRESULT OnDpiChange(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        bHandled = FALSE;

        int iNewDpi = (int)ShellGetDpiForWindow(m_hWnd);
        if (iNewDpi <= 0 || iNewDpi == m_iDpi)
            return 0;

        m_iDpi = iNewDpi;
        DestroyFonts();
        BuildFonts();
        if (m_hwndEdit)
            ::SendMessageW(m_hwndEdit, WM_SETFONT, (WPARAM)m_hFontText, TRUE);
        /* Full design size until the next Popup clamps it to the monitor again */
        m_size.cx = MenuW();
        m_size.cy = MenuH();
        m_bClamped = FALSE;
        Layout();
        if (m_bSearch)
            LayoutResults();
        ApplyRegion();
        if (IsWindowVisible())
            SetWindowPos(NULL, 0, 0, m_size.cx, m_size.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(NULL, TRUE);
        return 0;
    }

    LRESULT OnTimer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        if (wParam != SM3_TIMER_ANIM)
            return 0;

        ULONGLONG now = GetTickCount64();
        double t = (double)(now - m_AnimT0) / (double)SM3_ANIM_MS;

        if (m_AnimPhase == SM3A_OPEN)
        {
            double p = SM3EaseOut(t);
            SetLayeredWindowAttributes(m_hWnd, 0, (BYTE)(255.0 * p), LWA_ALPHA);
            SetWindowPos(NULL, m_ptFinal.x + (int)(m_dxSlide * (1.0 - p)),
                         m_ptFinal.y + (int)(m_dySlide * (1.0 - p)), 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (t >= 1.0)
            {
                m_AnimPhase = SM3A_NONE;
                KillTimer(SM3_TIMER_ANIM);
            }
        }
        else if (m_AnimPhase == SM3A_CLOSE)
        {
            double p = SM3EaseIn(t);
            SetLayeredWindowAttributes(m_hWnd, 0, (BYTE)(255.0 * (1.0 - p)), LWA_ALPHA);
            SetWindowPos(NULL, m_ptFinal.x + (int)(m_dxSlide * p),
                         m_ptFinal.y + (int)(m_dySlide * p), 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (t >= 1.0)
            {
                KillTimer(SM3_TIMER_ANIM);
                FinishHide();
            }
        }
        else
        {
            KillTimer(SM3_TIMER_ANIM);
        }
        return 0;
    }

    LRESULT OnMouseMove(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        int iHot = HitTest(pt);

        if (!m_bTracking)
        {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, m_hWnd, 0 };
            TrackMouseEvent(&tme);
            m_bTracking = TRUE;
        }
        if (iHot != m_iHot)
        {
            m_iHot = iHot;
            InvalidateRect(NULL, FALSE);
        }
        return 0;
    }

    LRESULT OnMouseLeave(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        m_bTracking = FALSE;
        if (m_iHot != SM3H_NONE)
        {
            m_iHot = SM3H_NONE;
            InvalidateRect(NULL, FALSE);
        }
        return 0;
    }

    LRESULT OnLButtonDown(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        m_iPressed = HitTest(pt);
        if (m_iPressed == SM3H_NONE)
            ::SetFocus(m_hwndEdit);
        else if (m_iPressed >= SM3H_RES0)
        {
            m_iResSel = m_iPressed - SM3H_RES0;
            InvalidateRect(NULL, FALSE);
        }
        else if (SM3IsPinHit(m_iPressed))
        {
            m_iFocus = SM3F_PINS;
            m_iSel = m_iPressed - SM3H_PIN0;
        }
        else if (SM3IsRowHit(m_iPressed))
        {
            m_iFocus = SM3F_LIST;
            m_iRowSel = m_iPressed - SM3H_ROW0;
        }
        if (m_iPressed != SM3H_NONE)
            InvalidateRect(NULL, FALSE);
        return 0;
    }

    LRESULT OnLButtonUp(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        int iHit = HitTest(pt);
        int iPressed = m_iPressed;
        m_iPressed = SM3H_NONE;

        if (iHit != iPressed)
            return 0;

        if (iHit >= SM3H_RES0)
            LaunchResult(iHit - SM3H_RES0);
        else if (SM3IsPinHit(iHit))
            LaunchPin(iHit - SM3H_PIN0);
        else if (SM3IsRowHit(iHit))
            ActivateRow(iHit - SM3H_ROW0);
        else if (SM3IsJumpHit(iHit))
            JumpTo(iHit - SM3H_JUMP0);
        else if (iHit == SM3H_ALLAPPS)
            ShowAllApps(FALSE);
        else if (iHit == SM3H_BACK)
            ShowMain();
        else if (iHit == SM3H_POWER)
            ShowPowerMenu();
        else if (iHit == SM3H_USER)
            ShowUserMenu();
        else
            InvalidateRect(NULL, FALSE);
        return 0;
    }

    LRESULT OnRButtonUp(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        int iHit = HitTest(pt);

        if (SM3IsPinHit(iHit))
        {
            ClientToScreen(&pt);
            ShowPinContextMenu(iHit - SM3H_PIN0, pt);
        }
        else if (SM3IsRowHit(iHit))
        {
            const SM3ROW &Row = m_Rows[iHit - SM3H_ROW0];
            if (Row.pEntry && Row.Kind != SM3R_FOLDER)
            {
                /* The menu can rebuild the rows (a pin change), so it gets its own copy */
                CStringW Path = Row.pEntry->Path;
                ClientToScreen(&pt);
                ShowItemContextMenu(Path, pt);
            }
        }
        return 0;
    }

    LRESULT OnMouseWheel(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        if (m_bSearch)
            return 0;
        if (m_bAllApps)
        {
            if (!m_bJump)
                ScrollBy(-MulDiv(GET_WHEEL_DELTA_WPARAM(wParam), 3 * RowH(), WHEEL_DELTA));
            return 0;
        }
        TurnPage(GET_WHEEL_DELTA_WPARAM(wParam) < 0 ? 1 : -1);
        return 0;
    }

    LRESULT OnKeyDown(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        OnEditKey((UINT)wParam);
        return 0;
    }

    LRESULT OnContextMenuMessage(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        return StartMenuShellMenu_HandleMessage(m_ContextMenu2, m_ContextMenu3, uMsg, wParam, lParam, bHandled);
    }

    LRESULT OnActivate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        if (LOWORD(wParam) == WA_INACTIVE && !m_bInMenu && IsMenuVisible())
        {
            m_LastDismiss = GetTickCount64();
            Hide();
        }
        return 0;
    }

    LRESULT OnSetFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        if (m_hwndEdit)
            ::SetFocus(m_hwndEdit);
        return 0;
    }

    LRESULT OnCtlColorEdit(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        HDC hdc = (HDC)wParam;
        if (!g_SM3EditBrush)
            SM3SelectPalette();
        SetTextColor(hdc, g_SM3Pal.Text);
        SetBkColor(hdc, g_SM3Pal.SearchFill);
        return (LRESULT)g_SM3EditBrush;
    }

    LRESULT OnSearchChange(WORD wNotifyCode, WORD wID, HWND hWndCtl, BOOL &bHandled)
    {
        UpdateSearch();
        return 0;
    }

    LRESULT OnClose(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
    {
        Hide();
        return 0;
    }

    BEGIN_MSG_MAP(CStartMenu3Wnd)
        MESSAGE_HANDLER(WM_CREATE, OnCreate)
        MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
        MESSAGE_HANDLER(WM_THEMECHANGED, OnThemeChanged)
        MESSAGE_HANDLER(WM_SETTINGCHANGE, OnDpiChange)
        MESSAGE_HANDLER(WM_DISPLAYCHANGE, OnDpiChange)
        MESSAGE_HANDLER(WM_PAINT, OnPaint)
        MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBkgnd)
        MESSAGE_HANDLER(WM_TIMER, OnTimer)
        MESSAGE_HANDLER(WM_MOUSEMOVE, OnMouseMove)
        MESSAGE_HANDLER(WM_MOUSELEAVE, OnMouseLeave)
        MESSAGE_HANDLER(WM_LBUTTONDOWN, OnLButtonDown)
        MESSAGE_HANDLER(WM_LBUTTONUP, OnLButtonUp)
        MESSAGE_HANDLER(WM_RBUTTONUP, OnRButtonUp)
        MESSAGE_HANDLER(WM_MOUSEWHEEL, OnMouseWheel)
        MESSAGE_HANDLER(WM_KEYDOWN, OnKeyDown)
        MESSAGE_HANDLER(WM_INITMENUPOPUP, OnContextMenuMessage)
        MESSAGE_HANDLER(WM_DRAWITEM, OnContextMenuMessage)
        MESSAGE_HANDLER(WM_MEASUREITEM, OnContextMenuMessage)
        MESSAGE_HANDLER(WM_MENUCHAR, OnContextMenuMessage)
        MESSAGE_HANDLER(WM_ACTIVATE, OnActivate)
        MESSAGE_HANDLER(WM_SETFOCUS, OnSetFocus)
        MESSAGE_HANDLER(WM_CTLCOLOREDIT, OnCtlColorEdit)
        COMMAND_HANDLER(SM3_IDC_SEARCH, EN_CHANGE, OnSearchChange)
        MESSAGE_HANDLER(WM_CLOSE, OnClose)
        MESSAGE_HANDLER(WM_SM3_APPSCHANGED, OnAppsChanged)
    END_MSG_MAP()
};

static CStartMenu3Wnd *g_pStartMenu3 = NULL;

HRESULT StartMenu3_Create(IN ITrayWindow *Tray, IN HWND hwndTray)
{
    if (g_pStartMenu3)
        return S_FALSE;

    CStartMenu3Wnd *pMenu = new CStartMenu3Wnd();
    if (!pMenu)
        return E_OUTOFMEMORY;

    if (!pMenu->Init(Tray, hwndTray))
    {
        delete pMenu;
        return E_FAIL;
    }

    g_pStartMenu3 = pMenu;
    return S_OK;
}

HRESULT StartMenu3_Popup(IN const RECT *prcStartBtn, IN UINT uPosition)
{
    if (!g_pStartMenu3)
        return E_FAIL;
    return g_pStartMenu3->Popup(prcStartBtn, uPosition);
}

VOID StartMenu3_Hide(VOID)
{
    if (g_pStartMenu3)
        g_pStartMenu3->Hide();
}

BOOL StartMenu3_IsVisible(VOID)
{
    return g_pStartMenu3 && g_pStartMenu3->IsMenuVisible();
}

VOID StartMenu3_PinsChanged(VOID)
{
    if (g_pStartMenu3)
        g_pStartMenu3->ReloadPins();
}

static VOID StartMenu3FinalRelease(CStartMenu3Wnd *pMenu)
{
    delete pMenu;

    /* The edit brush is shared: a host created meanwhile keeps it */
    if (!g_pStartMenu3 && g_SM3EditBrush)
    {
        DeleteObject(g_SM3EditBrush);
        g_SM3EditBrush = NULL;
    }
}

static VOID StartMenu3DestroyInstance(CStartMenu3Wnd *pMenu)
{
    if (pMenu->IsWindow())
    {
        /* Deleted from OnFinalMessage: inside DestroyWindow when no frame of
           the window is on the stack, else when the outermost one unwinds */
        pMenu->m_bDeleteOnFinal = TRUE;
        pMenu->Term();
    }
    else
    {
        StartMenu3FinalRelease(pMenu);
    }
}

VOID StartMenu3_Destroy(VOID)
{
    CStartMenu3Wnd *pMenu = g_pStartMenu3;

    g_pStartMenu3 = NULL;
    if (pMenu && !pMenu->DeferDestroy())
        StartMenu3DestroyInstance(pMenu);
}
