/*
 *    ShellView
 *
 *    Copyright 1998,1999    <juergen.schmied@debitel.net>
 *    Copyright 2022         Russell Johnson <russell.johnson@superdark.net>
 *    Copyright 2026         Ahmed ARIF <arif.ing@outlook.com>
 *
 * This is the view visualizing the data provided by the shellfolder.
 * No direct access to data from pidls should be done from here.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 *
 * FIXME: CheckToolbar: handle the "new folder" and "folder up" button
 */

/*
TODO:
- When editing starts on item, set edit text to for editing value.
- Fix shell view to handle view mode popup exec.
- The background context menu should have a pidl just like foreground menus. This
   causes crashes when dynamic handlers try to use the NULL pidl.
- Reorder of columns doesn't work - might be bug in comctl32
*/

#include "precomp.h"

/* Thumbnail results from CLSID_Thumbnail (defined in precomp.h by the generator side) */
#ifndef SHV_THUMBNAIL
#define SHV_THUMBNAIL (WM_USER + 0x1115)
#endif

#include <atlwin.h>
#include <ui/rosctrls.h>
#include <orosi_commctrl.h>
#include <perhist.h>
#include <uxtheme.h>
#include <vssym32.h>
#include <shdispid.h>
#include <reactos/dwmsettings.h>
#include <propsys.h>
#include <propvarutil.h>
#include "CChooseDetailsDialog.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell);

static const WCHAR ExplorerContentBackdropOwner[] =
    L"ReactOS.Shell.ExplorerContentBackdropOwner";

// It would be easier to allocate these from 1 and up but the original code used the entire
// FCIDM_SHVIEWFIRST..FCIDM_SHVIEWLAST range when dealing with IContextMenu and to avoid
// breaking anything relying on this we will allocate our ranges from the end instead.
enum  {
    DEFVIEW_ARRANGESORT_MAXENUM = 9, // Limit the number of the visible columns we will display in the submenu
    DEFVIEW_ARRANGESORT_MAX = DEFVIEW_ARRANGESORT_MAXENUM + 1, // Reserve one extra for the current sort-by column
    DVIDM_ARRANGESORT_LAST = FCIDM_SHVIEWLAST,
    DVIDM_ARRANGESORT_FIRST = DVIDM_ARRANGESORT_LAST - (DEFVIEW_ARRANGESORT_MAX - 1),
    // Ascending and Descending of the Sort by menu, then Group by: the columns, (None), the direction
    DVIDM_SORTDIR_DESCENDING = DVIDM_ARRANGESORT_FIRST - 1,
    DVIDM_SORTDIR_ASCENDING = DVIDM_ARRANGESORT_FIRST - 2,
    DVIDM_GROUPBY_DESCENDING = DVIDM_ARRANGESORT_FIRST - 3,
    DVIDM_GROUPBY_ASCENDING = DVIDM_ARRANGESORT_FIRST - 4,
    DVIDM_GROUPBY_NONE = DVIDM_ARRANGESORT_FIRST - 5,
    DVIDM_GROUPBY_FIRST = DVIDM_GROUPBY_NONE - DEFVIEW_ARRANGESORT_MAXENUM,
    DVIDM_GROUPBY_MORE = DVIDM_GROUPBY_FIRST - 1, // More... opens Choose Details
    DVIDM_COMMDLG_SELECT = DVIDM_GROUPBY_MORE - 1,
    DEFVIEW_CLIENT_MAX = 0x100,
    DVIDM_CLIENT_LAST = DVIDM_COMMDLG_SELECT - 1,
    DVIDM_CLIENT_FIRST = DVIDM_CLIENT_LAST - (DEFVIEW_CLIENT_MAX - 1),

    DVIDM_CONTEXTMENU_LAST = DVIDM_CLIENT_FIRST - 1,
    // FIXME: FCIDM_SHVIEWFIRST is 0 and using that with QueryContextMenu is a
    // bad idea because it hides bugs related to the ids in ici.lpVerb.
    // CONTEXT_MENU_BASE_ID acknowledges this but failed to apply the fix everywhere.
    DVIDM_CONTEXTMENU_FIRST = FCIDM_SHVIEWFIRST,
};
#undef FCIDM_SHVIEWLAST // Don't use this constant, change DVIDM_CONTEXTMENU_LAST if you need a new id.

struct LISTVIEW_SORT_INFO
{
    INT8    Direction;
    bool    bLoadedFromViewState;
    bool    bColumnIsFolderColumn;
    UINT8   Reserved; // Unused
    INT     ListColumn;
    INT     FolderColumn; // Only valid during a sorting operation

    enum { UNSPECIFIEDCOLUMN = -1 };
    void Reset()
    {
        *(UINT*)this = 0;
        ListColumn = UNSPECIFIEDCOLUMN;
    }
};

// For the context menu of the def view, the id of the items are based on 1 because we need
// to call TrackPopupMenu and let it use the 0 value as an indication that the menu was canceled
#define CONTEXT_MENU_BASE_ID 1
#define DEFVIEW_ENUM_BATCH_ITEMS 8
#define DEFVIEW_ENUM_BATCH_MS 2
#define DEFVIEW_FILL_TIMER_ID 0x1113
#define DEFVIEW_FILL_RETRY_TIMER_ID 0x1114
#define DEFVIEW_FILL_YIELD_MS 50
#define DEFVIEW_THUMB_TIMER_ID 0x1115
#define DEFVIEW_THUMB_BATCH 32      /* thumbnail requests per timer tick */
#define DEFVIEW_THUMB_SIZE 96       /* the Thumbnails view: icons at 96 px */
#define DEFVIEW_THUMB_SCAN_TIMER_ID 0x1116
#define DEFVIEW_GROUP_TIMER_ID 0x1117
#define DEFVIEW_GROUP_DELAY_MS 60   /* regroup once the items stop changing */
#define DEFVIEW_THUMB_SCAN_MS 100   /* after a paint shows items not asked for yet */
/* Retained thumbnails: a large folder must not exhaust the GDI handle quota.
   Off-screen ones above the budget go back to their icons. */
#define DEFVIEW_THUMB_MAX_BITMAPS 1000
#define DEFVIEW_THUMB_MAX_BYTES (32 * 1024 * 1024)
/* Requests still out for items scrolled away: above this the generator queue
   is restarted so that what is on screen comes first */
#define DEFVIEW_THUMB_MAX_STALE 64
/* The request id is the list-view item id with a generation in the top byte:
   the list view reuses ids, so an old result must not land on a new item */
#define DEFVIEW_THUMB_ID_MASK 0x00FFFFFF
#define DEFVIEW_THUMB_GEN_SHIFT 24

/* comctl32 exports it (ordinal 326); the PSDK header lacks it */
EXTERN_C BOOL WINAPI DSA_DeleteItem(HDSA hdsa, INT nIndex);

struct GROUPTEXT
{
    WCHAR Text[96];
};

/* One item's value of the property column being sorted (see CDefView::BuildPropSortCache) */
struct DEFVIEW_PROPSORTITEM { LPARAM Pidl; PROPVARIANT Value; BOOL Folder; };

struct PERSISTCOLUMNS
{
    enum { MAXCOUNT = 100 };
    static const UINT SIG = ('R' << 0) | ('O' << 8) | ('S' << 16) | (('c') << 24);
    UINT Signature;
    UINT Count;
    UINT Columns[MAXCOUNT];
};

struct PERSISTCLASSICVIEWSTATE
{
    static const UINT SIG = ('R' << 0) | ('O' << 8) | ('S' << 16) | (('c' ^ 'v' ^ 's') << 24);
    UINT Signature;
    WORD SortColId;
    INT8 SortDir;
    static const UINT VALIDFWF = FWF_AUTOARRANGE | FWF_SNAPTOGRID | FWF_NOGROUPING; // Note: The desktop applies FWF_NOICONS when appropriate
    FOLDERSETTINGS FolderSettings;
};

static UINT
GetContextMenuFlags(IShellBrowser *pSB, SFGAOF sfgao)
{
    UINT cmf = CMF_NORMAL;
    if (GetKeyState(VK_SHIFT) < 0)
        cmf |= CMF_EXTENDEDVERBS;
    if (sfgao & SFGAO_CANRENAME)
        cmf |= CMF_CANRENAME;
    HWND hwnd = NULL;
    if (pSB && SUCCEEDED(pSB->GetControlWindow(FCW_TREE, &hwnd)) && hwnd)
        cmf |= CMF_EXPLORE;
    return cmf;
}

// Convert client coordinates to listview coordinates
static void
ClientToListView(HWND hwndLV, POINT *ppt)
{
    POINT Origin = {};

    // FIXME: LVM_GETORIGIN is broken. See CORE-17266
    if (!ListView_GetOrigin(hwndLV, &Origin))
        return;

    ppt->x += Origin.x;
    ppt->y += Origin.y;
}

static HBITMAP
CreateDragIconBitmap(HIMAGELIST himl, INT iIcon, SIZE *pSize)
{
    INT cx, cy;
    if (!ImageList_GetIconSize(himl, &cx, &cy) || cx <= 0 || cy <= 0)
        return NULL;

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = cx;
    bmi.bmiHeader.biHeight = -cy;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    DWORD *pBlack = NULL, *pWhite = NULL, *pImage = NULL;
    HDC hdc = CreateCompatibleDC(NULL);
    if (!hdc)
        return NULL;
    HBITMAP hbmBlack = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, (void **)&pBlack, NULL, 0);
    HBITMAP hbmWhite = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, (void **)&pWhite, NULL, 0);
    HBITMAP hbmImage = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, (void **)&pImage, NULL, 0);
    if (hbmBlack && hbmWhite && hbmImage && pBlack && pWhite && pImage)
    {
        HGDIOBJ hbmOld = SelectObject(hdc, hbmBlack);
        PatBlt(hdc, 0, 0, cx, cy, BLACKNESS);
        ImageList_Draw(himl, iIcon, hdc, 0, 0, ILD_NORMAL);
        SelectObject(hdc, hbmWhite);
        PatBlt(hdc, 0, 0, cx, cy, WHITENESS);
        ImageList_Draw(himl, iIcon, hdc, 0, 0, ILD_NORMAL);
        SelectObject(hdc, hbmOld);
        GdiFlush();

        for (INT i = 0; i < cx * cy; ++i)
        {
            DWORD Black = pBlack[i], White = pWhite[i], Pixel = 0;
            INT Alpha = 0;
            for (INT Shift = 0; Shift < 24; Shift += 8)
                Alpha += 255 - (INT)((White >> Shift) & 0xFF) + (INT)((Black >> Shift) & 0xFF);
            Alpha = min(max(Alpha / 3, 0), 255);
            if (Alpha)
            {
                for (INT Shift = 0; Shift < 24; Shift += 8)
                    Pixel |= (DWORD)min((INT)((Black >> Shift) & 0xFF) * 255 / Alpha, 255) << Shift;
                Pixel |= (DWORD)Alpha << 24;
            }
            pImage[i] = Pixel;
        }
        pSize->cx = cx;
        pSize->cy = cy;
    }
    else if (hbmImage)
    {
        DeleteObject(hbmImage);
        hbmImage = NULL;
    }
    if (hbmBlack)
        DeleteObject(hbmBlack);
    if (hbmWhite)
        DeleteObject(hbmWhite);
    DeleteDC(hdc);
    return hbmImage;
}

// Helper struct to automatically cleanup the IContextMenu
// We want to explicitly reset the Site, so there are no circular references
struct MenuCleanup
{
    CComPtr<IContextMenu> &m_pCM;
    HMENU &m_hMenu;

    MenuCleanup(CComPtr<IContextMenu> &pCM, HMENU& menu)
        : m_pCM(pCM), m_hMenu(menu)
    {
    }
    ~MenuCleanup()
    {
        if (m_pCM)
        {
            IUnknown_SetSite(m_pCM, NULL);
            m_pCM.Release();
        }
        if (m_hMenu)
        {
            DestroyMenu(m_hMenu);
            m_hMenu = NULL;
        }
    }
};

static BOOL AppendMenuItem(HMENU hMenu, UINT MF, UINT Id, LPCWSTR String, SIZE_T Data = 0)
{
    MENUITEMINFOW mii;
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_TYPE | MIIM_ID | MIIM_DATA | MIIM_STATE;
    mii.fState = MF & (MFS_CHECKED | MFS_DISABLED);
    mii.fType = MF & ~mii.fState;
    mii.wID = Id;
    mii.dwTypeData = const_cast<LPWSTR>(String);
    mii.dwItemData = Data;
    return InsertMenuItemW(hMenu, -1, TRUE, &mii);
}

static SIZE_T GetMenuItemDataById(HMENU hMenu, UINT Id)
{
    MENUITEMINFOW mii;
    mii.cbSize = FIELD_OFFSET(MENUITEMINFOW, hbmpItem);
    mii.fMask = MIIM_DATA;
    if (GetMenuItemInfoW(hMenu, Id, FALSE, &mii))
        return mii.dwItemData;
    else
        return 0;
}

static HMENU GetSubmenuByID(HMENU hmenu, UINT id)
{
    MENUITEMINFOW mii = {sizeof(mii), MIIM_SUBMENU};
    if (::GetMenuItemInfoW(hmenu, id, FALSE, &mii))
        return mii.hSubMenu;

    return NULL;
}

/* ReallyGetMenuItemID returns the id of an item even if it opens a submenu,
   GetMenuItemID returns -1 if the specified item opens a submenu */
static UINT ReallyGetMenuItemID(HMENU hmenu, int i)
{
    MENUITEMINFOW mii = {sizeof(mii), MIIM_ID};
    if (::GetMenuItemInfoW(hmenu, i, TRUE, &mii))
        return mii.wID;

    return UINT_MAX;
}

static UINT CalculateCharWidth(HWND hwnd)
{
    UINT ret = 0;
    HDC hDC = GetDC(hwnd);
    if (hDC)
    {
        HGDIOBJ hOrg = SelectObject(hDC, (HGDIOBJ)SendMessage(hwnd, WM_GETFONT, 0, 0));
        ret = GdiGetCharDimensions(hDC, NULL, NULL);
        SelectObject(hDC, hOrg);
        ReleaseDC(hwnd, hDC);
    }
    return ret;
}

/* Folder content follows AppsUseLightTheme, as on Windows; the classic system colors stay light.
 * Refreshed with the view's appearance (settings and color changes). */
static int g_DefViewDark = -1;

static inline BOOL DefViewIsDark()
{
    if (g_DefViewDark < 0)
        g_DefViewDark = ShellAppsUseDarkMode();
    return g_DefViewDark;
}

static inline COLORREF DefViewSysColor(UINT Index)
{
    if (DefViewIsDark())
    {
        switch (Index)
        {
            case COLOR_WINDOW:       return RGB(32, 32, 32);
            case COLOR_WINDOWTEXT:   return RGB(240, 240, 240);
            case COLOR_APPWORKSPACE: return RGB(24, 24, 24);
            case COLOR_3DSHADOW:     return RGB(16, 16, 16);
        }
    }
    return GetSysColor(Index);
}

static inline COLORREF GetViewColor(COLORREF Clr, UINT SysFallback)
{
    return Clr != CLR_INVALID ? Clr : DefViewSysColor(SysFallback);
}

#define VID_Default ( *(const SHELLVIEWID*)&IID_CDefView )
extern HRESULT ShellViewIdToFolderViewMode(const SHELLVIEWID *pVid);
extern const SHELLVIEWID* FolderViewModeToShellViewId(UINT FVM);

class CDefViewFillItems
{
public:
    struct ITEM
    {
        PITEMID_CHILD pidl;
        ITEM *next;
    };
    ITEM *head, *tail;
    SIZE_T count;

    CDefViewFillItems() : head(NULL), tail(NULL), count(0) {}
    ~CDefViewFillItems() { Clear(); }

    HRESULT Add(PITEMID_CHILD pidl)
    {
        ITEM *item = static_cast<ITEM *>(SHAlloc(sizeof(*item)));
        if (!item)
            return E_OUTOFMEMORY;
        item->pidl = pidl;
        item->next = NULL;
        if (tail)
            tail->next = item;
        else
            head = item;
        tail = item;
        ++count;
        return S_OK;
    }

    void Take(CDefViewFillItems &source)
    {
        Clear();
        head = source.head;
        tail = source.tail;
        count = source.count;
        source.head = source.tail = NULL;
        source.count = 0;
    }

    void Clear()
    {
        while (head)
        {
            ITEM *item = head;
            head = item->next;
            ILFree(item->pidl);
            SHFree(item);
        }
        tail = NULL;
        count = 0;
    }

private:
    CDefViewFillItems(const CDefViewFillItems &);
    CDefViewFillItems &operator=(const CDefViewFillItems &);
};

struct DEFVIEW_FILL_ITEM
{
    ULONG_PTR pidl;
    SIZE_T ordinal;
};

static int __cdecl CompareFillPidlPointers(const void *left, const void *right)
{
    ULONG_PTR a = static_cast<const DEFVIEW_FILL_ITEM *>(left)->pidl;
    ULONG_PTR b = static_cast<const DEFVIEW_FILL_ITEM *>(right)->pidl;
    return (a > b) - (a < b);
}

struct DEFVIEW_FILL_ORDER
{
    DEFVIEW_FILL_ITEM *items;
    SIZE_T count;

    const DEFVIEW_FILL_ITEM *Find(LPARAM pidl) const
    {
        DEFVIEW_FILL_ITEM key = {static_cast<ULONG_PTR>(pidl), 0};
        return count ? static_cast<const DEFVIEW_FILL_ITEM *>(
            bsearch(&key, items, count, sizeof(*items), CompareFillPidlPointers)) : NULL;
    }
};

static INT CALLBACK CompareFillListItems(LPARAM left, LPARAM right, LPARAM context)
{
    const DEFVIEW_FILL_ORDER *order = reinterpret_cast<const DEFVIEW_FILL_ORDER *>(context);
    const DEFVIEW_FILL_ITEM *a = order->Find(left), *b = order->Find(right);
    if (a && b)
        return (a->ordinal > b->ordinal) - (a->ordinal < b->ordinal);
    return (b != NULL) - (a != NULL);
}

class CDefView :
    public CWindowImpl<CDefView, CWindow, CControlWinTraits>,
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IShellView3,
    public IFolderView2,
    public IShellFolderView,
    public IOleCommandTarget,
    public IDropTarget,
    public IDropSource,
    public IViewObject,
    public IServiceProvider,
    public IFolderFilterSite,
    public IPersistHistory,
    public IPersistFolder
{
private:
    CComPtr<IShellFolder>     m_pSFParent;
    CComPtr<IEnumIDList>      m_pEnumIDList;
    CComPtr<IShellFolder2>    m_pSF2Parent;
    CComPtr<IShellDetails>    m_pSDParent;
    CComPtr<IShellFolderViewCB> m_pShellFolderViewCB;
    CComPtr<IShellBrowser>    m_pShellBrowser;
    CComPtr<ICommDlgBrowser>  m_pCommDlgBrowser;
    CComPtr<IFolderFilter>    m_pFolderFilter;
    CComPtr<IShellFolderViewDual> m_pShellFolderViewDual;
    ClipboardViewerChain      m_ClipboardChain;
    CListView                 m_ListView;
    HWND                      m_hWndParent;
    FOLDERSETTINGS            m_FolderSettings;
    HMENU                     m_hMenu;                // Handle to the menu bar of the browser
    HMENU                     m_hMenuArrangeModes;    // Handle to the popup menu with the arrange modes
    HMENU                     m_hMenuViewModes;       // Handle to the popup menu with the view modes
    HMENU                     m_hContextMenu;         // Handle to the open context menu
    BOOL                      m_bmenuBarInitialized;
    UINT                      m_idClientLast;
    UINT                      m_uState;
    UINT                      m_cidl;
    PCUITEMID_CHILD          *m_apidl;
    PIDLIST_ABSOLUTE          m_pidlParent;
    HDPA                      m_LoadColumnsList;
    HDPA                      m_ListToFolderColMap;
    HDPA                      m_PropColumns;        // PROPERTYKEY* of the property-backed columns (folder column PROPCOL_FLAG | index)
    PIDLIST_ABSOLUTE          m_PropCachePidl;      // the item whose property store is cached
    CComPtr<IPropertyStore>   m_PropCacheStore;
    DEFVIEW_PROPSORTITEM     *m_PropSort;          // values of the sorted property, one per item, by pidl (while sorting)
    UINT                      m_PropSortCount;
    LISTVIEW_SORT_INFO        m_sortInfo;
    INT                       m_GroupFolderCol;     // Folder column the items are grouped by, -1 for none
    INT8                      m_GroupDir;           // 1 ascending, -1 descending
    BOOL                      m_GroupPending;       // A regrouping is queued on the timer
    HDPA                      m_GroupCollapsed;     // Texts of the groups the user collapsed
    GROUPTEXT                *m_GroupTexts;         // Text of each group, by group id
    UINT                      m_GroupTextCount;
    ULONG                     m_hNotify;            // Change notification handle
    HACCEL                    m_hAccel;
    DWORD                     m_dwAspects;
    DWORD                     m_dwAdvf;
    CComPtr<IAdviseSink>      m_pAdvSink;
    // for drag and drop
    CComPtr<IDataObject>      m_pSourceDataObject;
    CComPtr<IDropTarget>      m_pCurDropTarget;     // The sub-item, which is currently dragged over
    CComPtr<IDataObject>      m_pCurDataObject;     // The dragged data-object
    CComPtr<IDropTargetHelper> m_pDropTargetHelper;
    LONG                      m_iDragOverItem;      // Dragged over item's index, if m_pCurDropTarget != NULL
    UINT                      m_cScrollDelay;       // Send a WM_*SCROLL msg every 250 ms during drag-scroll
    POINT                     m_ptLastMousePos;     // Mouse position at last DragOver call
    POINT                     m_ptFirstMousePos;    // Mouse position when the drag operation started
    DWORD                     m_grfKeyState;
    //
    CComPtr<IContextMenu>     m_pCM;
    CComPtr<IContextMenu>     m_pFileMenu;

    BOOL                      m_isEditing;
    signed char               m_SpecialFolder;
    bool                      m_isFullStatusBar;
    bool                      m_ScheduledStatusbarUpdate;
    bool                      m_HasCutItems;
    bool                      m_IsComputerFolder;
    bool                      m_ComputerNeedsFinalArrange;
    struct COMPUTER_TILE
    {
        PITEMID_CHILD pidl;
        INT iconSize;
        HICON icon;
        INT drawWidth;
        INT drawHeight;
        WCHAR name[MAX_PATH];
        BOOL hasSpace;
        ULARGE_INTEGER freeBytes;
        ULARGE_INTEGER totalBytes;
    };
    CSimpleArray<COMPUTER_TILE> m_ComputerTiles;
    bool                      m_ExplorerMaterialActive;
    DWORD                     m_DetailsCompactMode;
    COLORREF                  m_ExplorerMaterialBack;
    INT                       m_ExplorerMaterialOpacity;
    HWND                      m_ExplorerBackdropWindow;
    HWND                      m_hWndTasks; // folder task pane (CDefViewTasks.cpp), or NULL
    RECT                      m_ComputerFoldersHeader;
    RECT                      m_ComputerDrivesHeader;
    RECT                      m_ComputerLocationsHeader;

    CLSID m_Category;
    BOOL  m_Destroyed;
    BOOL  m_FillListIsRefresh;
    ULONG m_FillListGeneration;
    BOOL m_FillListRedrawOff;
    DWORD m_FillListLastYield;
    CDefViewFillItems m_FillItems;
    BOOL m_FillListPreserveItems;
    BOOL m_FillListRetryUsed;
    BOOL m_FillListRetryPending;
    BOOL m_FillListCommitting;
    BOOL m_FillListRefreshPending;
    BOOL m_FillListErrorDialog;
    CSimpleArray<PITEMID_CHILD> m_AddedDuringFill;
    DWORD m_dwPositionCookie;
    struct ITEM_POSITION
    {
        PITEMID_CHILD pidl;
        POINT point;
    };
    CSimpleArray<ITEM_POSITION> m_SavedItemPositions;
    SFVM_CUSTOMVIEWINFO_DATA  m_viewinfo_data;

    HICON                     m_hMyComputerIcon;
    INT                       m_IconSize;
    INT                       m_cTileColumns;         // -1 until known
    UINT                      m_TileColumns[2];       // list columns shown under the name in Tiles
    INT                       m_himlViewSize;
    HIMAGELIST                m_himlView;
    BOOL                      m_himlViewOwned;
    struct SIZED_VIEW_LIST
    {
        INT Size;
        HIMAGELIST List;
        BYTE *Scaled;
        INT ScaledCount;
    };
    SIZED_VIEW_LIST           m_SizedLists[4];
    SIZED_VIEW_LIST          *m_SizedCurrent;
    INT                       m_SizedListCount;
    INT                       m_SizedListNext;
    WNDPROC                   m_ListViewOrigProc;
    INT                       m_GestureZoomDistance;
    struct THUMB_ENTRY
    {
        DWORD Id;       // list-view unique item id
        HBITMAP hbm;    // NULL while the request is pending
        BOOL bAlpha;    // 32 bpp with a (premultiplied) alpha channel
        BOOL bNone;     // no thumbnail for this item: never ask again
        DWORD Gen;      // generation of the outstanding request
        DWORD cb;       // bitmap bytes
        DWORD Used;     // last drawn (m_ThumbUseClock)
    };
    CComPtr<IThumbnail3>      m_pThumbnail;
    BOOL                      m_ThumbArmed;         // Init(m_hWnd, SHV_THUMBNAIL) done
    BOOL                      m_ThumbUnavailable;   // no generator: icons only
    INT                       m_ThumbSize;          // requested size, 0 = no thumbnails
    INT                       m_ThumbBitmaps;       // entries holding a bitmap
    HDSA                      m_hdsaThumbs;         // THUMB_ENTRY sorted by Id
    CSimpleArray<DWORD>       m_ThumbQueue;         // ids still to request
    INT                       m_ThumbQueuePos;
    SIZE_T                    m_ThumbBytes;         // bytes held by the retained bitmaps
    DWORD                     m_ThumbGen;
    DWORD                     m_ThumbUseClock;
    BOOL                      m_ThumbScanPending;

    HRESULT _MergeToolbar();
    void _MergeMenus();
    void _UnmergeMenus();
    BOOL _Sort(int Col = -1);
    int _GetGroupKind(int listCol);
    void _MakeGroupKey(struct GROUPKEY &key, int kind, int item, int listCol);
    void _ClearGroupCollapsed();
    void ApplyGrouping();
    void ScheduleGrouping();
    void SetGroupColumn(int listCol, INT8 dir);
    void FillGroupByMenu(HMENU hmenu);
    HRESULT ShowChooseDetails();
    /* Property-backed columns: a folder column id PROPCOL_FLAG | index into m_PropColumns, whose
       header comes from the property description and whose cells come from the item property store */
    enum { PROPCOL_FLAG = 0x8000 };
    static BOOL IsPropColumn(UINT FoldCol) { return (FoldCol & PROPCOL_FLAG) && FoldCol < 0x10000; }
    const PROPERTYKEY *PropColumnKey(UINT FoldCol);
    int FindPropColumn(const PROPERTYKEY &Key);
    int FindOrAddPropColumn(const PROPERTYKEY &Key);
    void ClearPropColumns();
    void DropPropCache();
    HRESULT GetItemPropertyStore(PCUITEMID_CHILD pidl, IPropertyStore **ppStore);
    HRESULT GetPropColumnDetails(PCUITEMID_CHILD pidl, UINT FoldCol, SHELLDETAILS &sd);
    int ComparePropColumn(PCUITEMID_CHILD pidl1, PCUITEMID_CHILD pidl2);
    BOOL BuildPropSortCache();
    void FreePropSortCache();
    const DEFVIEW_PROPSORTITEM *FindPropSortItem(PCUITEMID_CHILD pidl) const;
    void GetColumnMenuOrder(UINT *order, UINT *pcount);
    HRESULT _DoFolderViewCB(UINT uMsg, WPARAM wParam, LPARAM lParam);
    HRESULT _GetSnapToGrid();
    void _MoveSelectionOnAutoArrange(POINT pt);
    INT _FindInsertableIndexFromPoint(POINT pt);
    void _HandleStatusBarResize(int width);
    void _ForceStatusBarResize();
    void _DoCopyToMoveToFolder(BOOL bCopy);
    HRESULT ContinueFillList(ULONG Generation);
    void FinishFillList();
    HRESULT CommitFillList(ULONG Generation);
    HRESULT FailFillList(HRESULT Error, ULONG Generation);
    void ClearSavedItemPositions();
    void CaptureItemPositions();
    void ApplySavedItemPositions();
    void MoveItemToFreeSlot(INT nItem);
    void MoveItemsIntoView();
    HRESULT LoadItemPositions(IStream *pStream);
    HRESULT SaveItemPositions(IStream *pStream);
    void FireFolderViewEvent(DISPID dispid);
    void CancelFillList();
    void RecordAddedDuringFill(PCUITEMID_CHILD pidl);
    BOOL IsAddedDuringFill(PCUITEMID_CHILD pidl);
    void ClearAddedDuringFill();
    bool IsComputerTileView() const;
    void ApplyListViewMode();
    void InitTileColumns();
    void UpdateTileColumns();
    UINT ComputerViewDpi() const;
    SIZED_VIEW_LIST *GetSizedViewImageList(INT cx);
    BOOL EnsureViewIcon(INT index);
    void EnsureViewIconForItem(INT iItem);
    void InvalidateSizedViewIcons();
    void DestroySizedViewImageLists();
    void ApplyViewIconSize();
    INT GetZoomStep() const;
    void ZoomView(INT iDelta);
    static LRESULT CALLBACK ListViewInputHook(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
    bool LoadExplorerContentMaterial();
    void ClearExplorerContentBackdrop(bool RestoreNonClient);
    void RefreshExplorerContentAppearance();
    COLORREF ComputerViewBackgroundColor() const;
    COLORREF ExplorerContentTextColor() const;
    HICON GetComputerItemIcon(PCUITEMID_CHILD pidl, INT size, INT &drawWidth, INT &drawHeight);
    const COMPUTER_TILE *GetComputerTile(PCUITEMID_CHILD pidl, INT iconSize);
    void ClearComputerTiles();
    void ArrangeComputerView();
    INT ComputerItemFromPoint(POINT point);
    void DrawComputerHeader(HDC hdc, const RECT &rect, UINT id, UINT count);
    void DrawComputerItem(NMLVCUSTOMDRAW *pDraw);
    INT GetThumbnailSize();
    THUMB_ENTRY *FindThumbnail(DWORD Id, INT *pIndex = NULL);
    BOOL HasThumbnail(INT iItem);
    void RestoreItemIcon(INT iItem);
    void FreeThumbnails(BOOL bRestoreIcons);
    void CancelThumbnailRequests();
    void ResetThumbnails();
    void ShutdownThumbnails();
    void UpdateThumbnailMode();
    void StartThumbnailRequests();
    void PumpThumbnailQueue(INT cMax);
    void RequestThumbnail(INT iItem);
    void DropThumbnail(INT iItem, BOOL bRestoreIcon);
    void DrawThumbnail(NMLVCUSTOMDRAW *pDraw);
    void ScheduleThumbnailScan();
    void GetThumbnailKeepRect(RECT *prc);
    void EvictThumbnails();
    void DropStaleThumbnailRequests();
    BOOL IsDesktop() const { return m_FolderSettings.fFlags & FWF_DESKTOP; }

    inline BOOL IsSpecialFolder(int &csidl) const
    {
        csidl = m_SpecialFolder;
        return m_SpecialFolder >= 0;
    }

public:
    CDefView();
    ~CDefView();
    HRESULT WINAPI Initialize(IShellFolder *shellFolder);
    HRESULT IncludeObject(PCUITEMID_CHILD pidl);
    HRESULT OnDefaultCommand();
    HRESULT OnStateChange(UINT uFlags);
    void UpdateStatusbar();
    void UpdateStatusbarLocation();
    void CheckToolbar();
    BOOL CreateList();
    void UpdateListColors();
    void UpdateDetailsMetrics(BOOL bForce);
    BOOL InitList();
    static INT CALLBACK ListViewCompareItems(LPARAM lParam1, LPARAM lParam2, LPARAM lpData);

    HRESULT MapFolderColumnToListColumn(UINT FoldCol);
    HRESULT MapListColumnToFolderColumn(UINT ListCol);
    HRESULT GetDetailsByFolderColumn(PCUITEMID_CHILD pidl, UINT FoldCol, SHELLDETAILS &sd);
    HRESULT GetDetailsByListColumn(PCUITEMID_CHILD pidl, UINT ListCol, SHELLDETAILS &sd);
    HRESULT LoadColumn(UINT FoldCol, UINT ListCol, BOOL Insert, UINT ForceWidth = 0);
    HRESULT LoadColumns(SIZE_T *pColList = NULL, UINT ColListCount = 0);
    void ColumnListChanged();
    SFGAOF GetItemAttributes(PCUITEMID_CHILD pidl, UINT Query);
    SFGAOF GetItemAttributes(int i, UINT Query);
    void RefreshGhostedState();
    PCUITEMID_CHILD _PidlByItem(int i);
    PCUITEMID_CHILD _PidlByItem(LVITEM& lvItem);
    int LV_FindItemByPidl(PCUITEMID_CHILD pidl);
    int LV_AddItem(PCUITEMID_CHILD pidl, HRESULT *Result = NULL, PITEMID_CHILD *InsertedPidl = NULL);
    BOOLEAN LV_DeleteItem(PCUITEMID_CHILD pidl);
    BOOLEAN LV_RenameItem(PCUITEMID_CHILD pidlOld, PCUITEMID_CHILD pidlNew);
    BOOL LV_UpdateItem(INT nItem, PCUITEMID_CHILD pidl);
    BOOL LV_UpdateItem(PCUITEMID_CHILD pidl);
    void LV_RefreshItem(INT iItem);
    void LV_RefreshItems();
    HRESULT FillList(BOOL IsRefreshCommand = TRUE, BOOL IsRetry = FALSE);
    HRESULT FillFileMenu();
    HRESULT FillEditMenu();
    HRESULT FillViewMenu();
    HRESULT FillArrangeAsMenu(HMENU hmenuArrange);
    void CheckArrangeItems(HMENU hmenu);
    void CheckDesktopViewMenu(HMENU hmenuView);
    HRESULT CheckViewMode(HMENU hmenuView);
    LRESULT DoColumnContextMenu(LRESULT lParam);
    HRESULT SelectAndPositionItem(int Idx, UINT fSVSI, POINT *ppt);
    UINT GetSelections();
    SFGAOF GetSelectionAttributes(SFGAOF Query);
    HRESULT OpenSelectedItems(PCSTR pszVerb = NULL);
    void OnDeactivate();
    void DoActivate(UINT uState);
    HRESULT drag_notify_subitem(DWORD grfKeyState, POINTL pt, DWORD *pdwEffect);
    HRESULT InvokeContextMenuCommand(CComPtr<IContextMenu>& pCM, LPCSTR lpVerb, POINT* pt = NULL, bool TryMapVerb = false);
    HRESULT GetViewItems(UINT uFlags, CSimpleArray<PCUITEMID_CHILD> &Items);
    HRESULT FindListColumnByKey(REFPROPERTYKEY key, int *pListCol);
    void ApplyFolderFlags(DWORD dwOldFlags);
    LRESULT OnExplorerCommand(UINT uCommand, BOOL bUseSelection);
    FOLDERVIEWMODE GetDefaultViewMode();
    BOOL GetFolderTypeDefaultView(FOLDERVIEWMODE *pMode, INT *pIconSize);
    HRESULT GetDefaultViewStream(DWORD Stgm, IStream **ppStream);
    HRESULT LoadViewState();
    HRESULT SaveViewState(IStream *pStream);
    void UpdateFolderViewFlags();
    UINT GetItemActivateFlags();

    DWORD GetCommDlgViewFlags()
    {
        CComPtr<ICommDlgBrowser2> pcdb2;
        if (m_pCommDlgBrowser && SUCCEEDED(m_pCommDlgBrowser->QueryInterface(IID_PPV_ARG(ICommDlgBrowser2, &pcdb2))))
        {
            DWORD flags;
            if (SUCCEEDED(pcdb2->GetViewFlags(&flags)))
                return flags;
        }
        return 0;
    }

    static inline bool IsSupportedFolderViewMode(int Mode)
    {
        return Mode >= FVM_FIRST && Mode <= FVM_TILE; // Icons to Tiles, Thumbnails included; no Thumbstrip yet
    }
    /* Modes the list view can show (Content is shown as report) */
    static inline bool IsShowableFolderViewMode(int Mode)
    {
        return IsSupportedFolderViewMode(Mode) || Mode == FVM_CONTENT;
    }

    // *** IOleWindow methods ***
    STDMETHOD(GetWindow)(HWND *lphwnd) override;
    STDMETHOD(ContextSensitiveHelp)(BOOL fEnterMode) override;

    // *** IShellView methods ***
    STDMETHOD(TranslateAccelerator)(MSG *pmsg) override;
    STDMETHOD(EnableModeless)(BOOL fEnable) override;
    STDMETHOD(UIActivate)(UINT uState) override;
    STDMETHOD(Refresh)() override;
    STDMETHOD(CreateViewWindow)(IShellView *psvPrevious, LPCFOLDERSETTINGS pfs, IShellBrowser *psb, RECT *prcView, HWND *phWnd) override;
    STDMETHOD(DestroyViewWindow)() override;
    STDMETHOD(GetCurrentInfo)(LPFOLDERSETTINGS pfs) override;
    STDMETHOD(AddPropertySheetPages)(DWORD dwReserved, LPFNSVADDPROPSHEETPAGE pfn, LPARAM lparam) override;
    STDMETHOD(SaveViewState)() override;
    STDMETHOD(SelectItem)(PCUITEMID_CHILD pidlItem, SVSIF uFlags) override;
    STDMETHOD(GetItemObject)(UINT uItem, REFIID riid, void **ppv) override;

    // *** IShellView2 methods ***
    STDMETHOD(GetView)(SHELLVIEWID *pVid, ULONG view_type) override;
    STDMETHOD(CreateViewWindow2)(LPSV2CVW2_PARAMS view_params) override;
    STDMETHOD(HandleRename)(LPCITEMIDLIST pidl) override;
    STDMETHOD(SelectAndPositionItem)(LPCITEMIDLIST item, UINT flags, POINT *point) override;

    // *** IShellView3 methods ***
    STDMETHOD(CreateViewWindow3)(
        IShellBrowser *psb,
        IShellView *psvPrevious,
        SV3CVW3_FLAGS view_flags,
        FOLDERFLAGS mask,
        FOLDERFLAGS flags,
        FOLDERVIEWMODE mode,
        const SHELLVIEWID *view_id,
        const RECT *prcView,
        HWND *hwnd) override;

    // *** IFolderView methods ***
    STDMETHOD(GetCurrentViewMode)(UINT *pViewMode) override;
    STDMETHOD(SetCurrentViewMode)(UINT ViewMode) override;
    STDMETHOD(GetFolder)(REFIID riid, void **ppv) override;
    STDMETHOD(Item)(int iItemIndex, PITEMID_CHILD *ppidl) override;
    STDMETHOD(ItemCount)(UINT uFlags, int *pcItems) override;
    STDMETHOD(Items)(UINT uFlags, REFIID riid, void **ppv) override;
    STDMETHOD(GetSelectionMarkedItem)(int *piItem) override;
    STDMETHOD(GetFocusedItem)(int *piItem) override;
    STDMETHOD(GetItemPosition)(PCUITEMID_CHILD pidl, POINT *ppt) override;
    STDMETHOD(GetSpacing)(POINT *ppt) override;
    STDMETHOD(GetDefaultSpacing)(POINT *ppt) override;
    STDMETHOD(GetAutoArrange)() override;
    STDMETHOD(SelectItem)(int iItem, DWORD dwFlags) override;
    STDMETHOD(SelectAndPositionItems)(UINT cidl, PCUITEMID_CHILD_ARRAY apidl, POINT *apt, DWORD dwFlags) override;

    // *** IFolderView2 methods ***
    STDMETHOD(SetGroupBy)(REFPROPERTYKEY key, BOOL ascending) override;
    STDMETHOD(GetGroupBy)(PROPERTYKEY *pkey, BOOL *ascending) override;
    STDMETHOD(SetViewProperty)(PCUITEMID_CHILD pidl, REFPROPERTYKEY propkey, REFPROPVARIANT propvar) override;
    STDMETHOD(GetViewProperty)(PCUITEMID_CHILD pidl, REFPROPERTYKEY propkey, PROPVARIANT *propvar) override;
    STDMETHOD(SetTileViewProperties)(PCUITEMID_CHILD pidl, LPCWSTR prop_list) override;
    STDMETHOD(SetExtendedTileViewProperties)(PCUITEMID_CHILD pidl, LPCWSTR prop_list) override;
    STDMETHOD(SetText)(FVTEXTTYPE type, LPCWSTR text) override;
    STDMETHOD(SetCurrentFolderFlags)(DWORD mask, DWORD flags) override;
    STDMETHOD(GetCurrentFolderFlags)(DWORD *flags) override;
    STDMETHOD(GetSortColumnCount)(int *columns) override;
    STDMETHOD(SetSortColumns)(const SORTCOLUMN *columns, int count) override;
    STDMETHOD(GetSortColumns)(SORTCOLUMN *columns, int count) override;
    STDMETHOD(GetItem)(int item, REFIID riid, void **ppv) override;
    STDMETHOD(GetVisibleItem)(int start, BOOL previous, int *item) override;
    STDMETHOD(GetSelectedItem)(int start, int *item) override;
    STDMETHOD(GetSelection)(BOOL none_implies_folder, IShellItemArray **array) override;
    STDMETHOD(GetSelectionState)(PCUITEMID_CHILD pidl, DWORD *flags) override;
    STDMETHOD(InvokeVerbOnSelection)(LPCSTR verb) override;
    STDMETHOD(SetViewModeAndIconSize)(FOLDERVIEWMODE mode, int size) override;
    STDMETHOD(GetViewModeAndIconSize)(FOLDERVIEWMODE *mode, int *size) override;
    STDMETHOD(SetGroupSubsetCount)(UINT visible_rows) override;
    STDMETHOD(GetGroupSubsetCount)(UINT *visible_rows) override;
    STDMETHOD(IsMoveInSameFolder)() override;
    STDMETHOD(DoRename)() override;

    // *** IShellFolderView methods ***
    STDMETHOD(Rearrange)(LPARAM sort) override;
    STDMETHOD(GetArrangeParam)(LPARAM *sort) override;
    STDMETHOD(ArrangeGrid)() override;
    STDMETHOD(AutoArrange)() override;
    STDMETHOD(AddObject)(PITEMID_CHILD pidl, UINT *item) override;
    STDMETHOD(GetObject)(PITEMID_CHILD *pidl, UINT item) override;
    STDMETHOD(RemoveObject)(PITEMID_CHILD pidl, UINT *item) override;
    STDMETHOD(GetObjectCount)(UINT *count) override;
    STDMETHOD(SetObjectCount)(UINT count, UINT flags) override;
    STDMETHOD(UpdateObject)(PITEMID_CHILD pidl_old, PITEMID_CHILD pidl_new, UINT *item) override;
    STDMETHOD(RefreshObject)(PITEMID_CHILD pidl, UINT *item) override;
    STDMETHOD(SetRedraw)(BOOL redraw) override;
    STDMETHOD(GetSelectedCount)(UINT *count) override;
    STDMETHOD(GetSelectedObjects)(PCUITEMID_CHILD **pidl, UINT *items) override;
    STDMETHOD(IsDropOnSource)(IDropTarget *drop_target) override;
    STDMETHOD(GetDragPoint)(POINT *pt) override;
    STDMETHOD(GetDropPoint)(POINT *pt) override;
    STDMETHOD(MoveIcons)(IDataObject *obj) override;
    STDMETHOD(SetItemPos)(PCUITEMID_CHILD pidl, POINT *pt) override;
    STDMETHOD(IsBkDropTarget)(IDropTarget *drop_target) override;
    STDMETHOD(SetClipboard)(BOOL move) override;
    STDMETHOD(SetPoints)(IDataObject *obj) override;
    STDMETHOD(GetItemSpacing)(ITEMSPACING *spacing) override;
    STDMETHOD(SetCallback)(IShellFolderViewCB *new_cb, IShellFolderViewCB **old_cb) override;
    STDMETHOD(Select)(UINT flags) override;
    STDMETHOD(QuerySupport)(UINT *support) override;
    STDMETHOD(SetAutomationObject)(IDispatch *disp) override;

    // *** IOleCommandTarget methods ***
    STDMETHOD(QueryStatus)(const GUID *pguidCmdGroup, ULONG cCmds, OLECMD prgCmds[], OLECMDTEXT *pCmdText) override;
    STDMETHOD(Exec)(const GUID *pguidCmdGroup, DWORD nCmdID, DWORD nCmdexecopt, VARIANT *pvaIn, VARIANT *pvaOut) override;

    // *** IDropTarget methods ***
    STDMETHOD(DragEnter)(IDataObject *pDataObj, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) override;
    STDMETHOD(DragOver)(DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) override;
    STDMETHOD(DragLeave)() override;
    STDMETHOD(Drop)(IDataObject *pDataObj, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) override;

    // *** IDropSource methods ***
    STDMETHOD(QueryContinueDrag)(BOOL fEscapePressed, DWORD grfKeyState) override;
    STDMETHOD(GiveFeedback)(DWORD dwEffect) override;

    // *** IViewObject methods ***
    STDMETHOD(Draw)(DWORD dwDrawAspect, LONG lindex, void *pvAspect, DVTARGETDEVICE *ptd,
                                           HDC hdcTargetDev, HDC hdcDraw, LPCRECTL lprcBounds, LPCRECTL lprcWBounds,
                                           BOOL (STDMETHODCALLTYPE *pfnContinue)(ULONG_PTR dwContinue), ULONG_PTR dwContinue) override;
    STDMETHOD(GetColorSet)(DWORD dwDrawAspect, LONG lindex, void *pvAspect,
            DVTARGETDEVICE *ptd, HDC hicTargetDev, LOGPALETTE **ppColorSet) override;
    STDMETHOD(Freeze)(DWORD dwDrawAspect, LONG lindex, void *pvAspect, DWORD *pdwFreeze) override;
    STDMETHOD(Unfreeze)(DWORD dwFreeze) override;
    STDMETHOD(SetAdvise)(DWORD aspects, DWORD advf, IAdviseSink *pAdvSink) override;
    STDMETHOD(GetAdvise)(DWORD *pAspects, DWORD *pAdvf, IAdviseSink **ppAdvSink) override;

    // *** IServiceProvider methods ***
    STDMETHOD(QueryService)(REFGUID guidService, REFIID riid, void **ppvObject) override;

    // *** IFolderFilterSite methods ***
    STDMETHOD(SetFilter)(IUnknown *punk) override;

    STDMETHOD(GetClassID)(CLSID *pClassID) override;
    STDMETHOD(Initialize)(PCIDLIST_ABSOLUTE pidl) override;
    STDMETHOD(LoadHistory)(IStream *pStream, IBindCtx *pbc) override;
    STDMETHOD(SaveHistory)(IStream *pStream) override;
    STDMETHOD(SetPositionCookie)(DWORD dwPositioncookie) override;
    STDMETHOD(GetPositionCookie)(DWORD *pdwPositioncookie) override;

    // Message handlers
    LRESULT OnShowWindow(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnGetDlgCode(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnDestroy(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnEraseBackground(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnPrintClient(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnSysColorChange(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnGetShellBrowser(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnNCCreate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnCreate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnContextMenu(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnSize(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnActivate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnSetFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnKillFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnCommand(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnNotify(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    BOOL IsOwnFolder(PCIDLIST_ABSOLUTE pidl);
    LRESULT OnChangeNotify(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnUpdateStatusbar(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnFillList(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnTimer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnArrangeComputer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnThumbnail(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnTaskPaneFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnMenuMessage(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnSettingChange(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnCtlColorEdit(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnInitMenuPopup(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnChangeCBChain(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);
    LRESULT OnDrawClipboard(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled);

    virtual VOID OnFinalMessage(HWND) override;

    static ATL::CWndClassInfo& GetWndClassInfo()
    {
        static ATL::CWndClassInfo wc =
        {
            {   sizeof(WNDCLASSEX), CS_PARENTDC, StartWindowProc,
                0, 0, NULL, NULL,
                LoadCursor(NULL, IDC_ARROW), NULL, NULL, L"SHELLDLL_DefView", NULL
            },
            NULL, NULL, IDC_ARROW, TRUE, 0, _T("")
        };
        return wc;
    }

    virtual WNDPROC GetWindowProc() override
    {
        return WindowProc;
    }

    static LRESULT CALLBACK WindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
    {
        CDefView *pThis;
        LRESULT  result;

        // Must hold a reference during message handling
        pThis = reinterpret_cast<CDefView *>(hWnd);
        pThis->AddRef();
        result = CWindowImpl<CDefView, CWindow, CControlWinTraits>::WindowProc(hWnd, uMsg, wParam, lParam);
        pThis->Release();
        return result;
    }

    BEGIN_MSG_MAP(CDefView)
    MESSAGE_HANDLER(WM_SIZE, OnSize)
    MESSAGE_HANDLER(WM_SETFOCUS, OnSetFocus)
    MESSAGE_HANDLER(WM_KILLFOCUS, OnKillFocus)
    MESSAGE_HANDLER(WM_NCCREATE, OnNCCreate)
    MESSAGE_HANDLER(WM_CREATE, OnCreate)
    MESSAGE_HANDLER(WM_ACTIVATE, OnActivate)
    MESSAGE_HANDLER(WM_NOTIFY, OnNotify)
    MESSAGE_HANDLER(WM_COMMAND, OnCommand)
    MESSAGE_HANDLER(SHV_CHANGE_NOTIFY, OnChangeNotify)
    MESSAGE_HANDLER(SHV_UPDATESTATUSBAR, OnUpdateStatusbar)
    MESSAGE_HANDLER(SHV_FILL_LIST, OnFillList)
    MESSAGE_HANDLER(WM_TIMER, OnTimer)
    MESSAGE_HANDLER(SHV_ARRANGE_COMPUTER, OnArrangeComputer)
    MESSAGE_HANDLER(SHV_THUMBNAIL, OnThumbnail)
    MESSAGE_HANDLER(SHV_TASKPANE_FOCUS, OnTaskPaneFocus)
    MESSAGE_HANDLER(WM_CONTEXTMENU, OnContextMenu)
    MESSAGE_HANDLER(WM_DRAWITEM, OnMenuMessage)
    MESSAGE_HANDLER(WM_MEASUREITEM, OnMenuMessage)
    MESSAGE_HANDLER(WM_SHOWWINDOW, OnShowWindow)
    MESSAGE_HANDLER(WM_GETDLGCODE, OnGetDlgCode)
    MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
    MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBackground)
    MESSAGE_HANDLER(WM_PRINTCLIENT, OnPrintClient)
    MESSAGE_HANDLER(WM_SYSCOLORCHANGE, OnSysColorChange)
    MESSAGE_HANDLER(CWM_GETISHELLBROWSER, OnGetShellBrowser)
    MESSAGE_HANDLER(WM_SETTINGCHANGE, OnSettingChange)
    MESSAGE_HANDLER(WM_CTLCOLOREDIT, OnCtlColorEdit)
    MESSAGE_HANDLER(WM_INITMENUPOPUP, OnInitMenuPopup)
    MESSAGE_HANDLER(WM_CHANGECBCHAIN, OnChangeCBChain)
    MESSAGE_HANDLER(WM_DRAWCLIPBOARD, OnDrawClipboard)
    END_MSG_MAP()

    BEGIN_COM_MAP(CDefView)
    // Windows returns E_NOINTERFACE for IOleWindow
    // COM_INTERFACE_ENTRY_IID(IID_IOleWindow, IOleWindow)
    COM_INTERFACE_ENTRY_IID(IID_IShellView, IShellView)
    COM_INTERFACE_ENTRY_IID(IID_CDefView, IShellView)
    COM_INTERFACE_ENTRY_IID(IID_IShellView2, IShellView2)
    COM_INTERFACE_ENTRY_IID(IID_IShellView3, IShellView3)
    COM_INTERFACE_ENTRY_IID(IID_IFolderView, IFolderView)
    COM_INTERFACE_ENTRY_IID(IID_IFolderView2, IFolderView2)
    COM_INTERFACE_ENTRY_IID(IID_IFolderFilterSite, IFolderFilterSite)
    COM_INTERFACE_ENTRY_IID(IID_IShellFolderView, IShellFolderView)
    COM_INTERFACE_ENTRY_IID(IID_IOleCommandTarget, IOleCommandTarget)
    COM_INTERFACE_ENTRY_IID(IID_IDropTarget, IDropTarget)
    COM_INTERFACE_ENTRY_IID(IID_IDropSource, IDropSource)
    COM_INTERFACE_ENTRY_IID(IID_IViewObject, IViewObject)
    COM_INTERFACE_ENTRY_IID(IID_IServiceProvider, IServiceProvider)
    COM_INTERFACE_ENTRY_IID(IID_IPersistHistory, IPersistHistory)
    COM_INTERFACE_ENTRY_IID(IID_IPersist, IPersistFolder)
    COM_INTERFACE_ENTRY_IID(IID_IPersistFolder, IPersistFolder)
    END_COM_MAP()
};

#define ID_LISTVIEW     1


// windowsx.h
#define GET_WM_COMMAND_ID(wp, lp)       LOWORD(wp)
#define GET_WM_COMMAND_HWND(wp, lp)     (HWND)(lp)
#define GET_WM_COMMAND_CMD(wp, lp)      HIWORD(wp)

typedef void (CALLBACK *PFNSHGETSETTINGSPROC)(LPSHELLFLAGSTATE lpsfs, DWORD dwMask);

CDefView::CDefView() :
    m_ListView(),
    m_hWndParent(NULL),
    m_hMenu(NULL),
    m_hMenuArrangeModes(NULL),
    m_hMenuViewModes(NULL),
    m_hContextMenu(NULL),
    m_bmenuBarInitialized(FALSE),
    m_idClientLast(DVIDM_CLIENT_FIRST),
    m_uState(0),
    m_cidl(0),
    m_apidl(NULL),
    m_pidlParent(NULL),
    m_LoadColumnsList(NULL),
    m_hNotify(0),
    m_hAccel(NULL),
    m_dwAspects(0),
    m_dwAdvf(0),
    m_iDragOverItem(0),
    m_cScrollDelay(0),
    m_isEditing(FALSE),
    m_SpecialFolder(-1),
    m_isFullStatusBar(true),
    m_ScheduledStatusbarUpdate(false),
    m_HasCutItems(false),
    m_IsComputerFolder(false),
    m_ComputerNeedsFinalArrange(false),
    m_ExplorerMaterialActive(false),
    m_DetailsCompactMode(MAXDWORD),
    m_ExplorerMaterialBack(0),
    m_ExplorerMaterialOpacity(255),
    m_ExplorerBackdropWindow(NULL),
    m_hWndTasks(NULL),
    m_Destroyed(FALSE),
    m_FillListIsRefresh(FALSE),
    m_FillListGeneration(0),
    m_FillListRedrawOff(FALSE),
    m_FillListLastYield(0),
    m_FillListPreserveItems(FALSE),
    m_FillListRetryUsed(FALSE),
    m_FillListRetryPending(FALSE),
    m_FillListCommitting(FALSE),
    m_FillListRefreshPending(FALSE),
    m_FillListErrorDialog(FALSE),
    m_dwPositionCookie(0),
    m_hMyComputerIcon(NULL),
    m_IconSize(0),
    m_cTileColumns(-1),
    m_himlViewSize(0),
    m_himlView(NULL),
    m_himlViewOwned(FALSE),
    m_SizedCurrent(NULL),
    m_SizedListCount(0),
    m_SizedListNext(0),
    m_ListViewOrigProc(NULL),
    m_GestureZoomDistance(0),
    m_ThumbArmed(FALSE),
    m_ThumbUnavailable(FALSE),
    m_ThumbSize(0),
    m_ThumbBitmaps(0),
    m_hdsaThumbs(NULL),
    m_ThumbQueuePos(0),
    m_ThumbBytes(0),
    m_ThumbGen(0),
    m_ThumbUseClock(0),
    m_ThumbScanPending(FALSE)
{
    ZeroMemory(m_SizedLists, sizeof(m_SizedLists));
    ZeroMemory(&m_FolderSettings, sizeof(m_FolderSettings));
    m_FolderSettings.ViewMode = FVM_TILE;
    m_FolderSettings.fFlags = FWF_USESEARCHFOLDER;
    ZeroMemory(&m_ptLastMousePos, sizeof(m_ptLastMousePos));
    ZeroMemory(&m_Category, sizeof(m_Category));
    SetRectEmpty(&m_ComputerFoldersHeader);
    SetRectEmpty(&m_ComputerDrivesHeader);
    SetRectEmpty(&m_ComputerLocationsHeader);
    m_viewinfo_data.clrText = CLR_INVALID;
    m_viewinfo_data.clrTextBack = CLR_INVALID;
    m_viewinfo_data.hbmBack = NULL;

    m_sortInfo.Reset();
    m_GroupFolderCol = -1;
    m_GroupDir = 1;
    m_GroupPending = FALSE;
    m_GroupCollapsed = NULL;
    m_GroupTexts = NULL;
    m_GroupTextCount = 0;
    m_ListToFolderColMap = DPA_Create(0);
    m_PropColumns = DPA_Create(0);
    m_PropCachePidl = NULL;
    m_PropSort = NULL;
    m_PropSortCount = 0;
    m_hMyComputerIcon = LoadIconW(shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_COMPUTER_DESKTOP));
}

CDefView::~CDefView()
{
    TRACE(" destroying IShellView(%p)\n", this);

    ClearSavedItemPositions();
    ClearAddedDuringFill();

    _DoFolderViewCB(SFVM_VIEWRELEASE, 0, 0);

    if (m_viewinfo_data.hbmBack)
    {
        ::DeleteObject(m_viewinfo_data.hbmBack);
        m_viewinfo_data.hbmBack = NULL;
    }

    if (m_hWnd)
    {
        DestroyViewWindow();
    }

    DestroySizedViewImageLists();
    ShutdownThumbnails();
    if (m_hdsaThumbs)
        DSA_Destroy(m_hdsaThumbs);
    _ClearGroupCollapsed();
    if (m_GroupCollapsed)
        DPA_Destroy(m_GroupCollapsed);
    LocalFree(m_GroupTexts);

    SHFree(m_apidl);
    DPA_Destroy(m_LoadColumnsList);
    DPA_Destroy(m_ListToFolderColMap);
    ClearPropColumns();
    DPA_Destroy(m_PropColumns);
    DropPropCache();
}

HRESULT WINAPI CDefView::Initialize(IShellFolder *shellFolder)
{
    CLSID clsid;

    m_pSFParent = shellFolder;
    shellFolder->QueryInterface(IID_PPV_ARG(IShellFolder2, &m_pSF2Parent));
    shellFolder->QueryInterface(IID_PPV_ARG(IShellDetails, &m_pSDParent));
    m_IsComputerFolder = SUCCEEDED(IUnknown_GetClassID(shellFolder, &clsid)) && IsEqualCLSID(clsid, CLSID_MyComputer);
    m_ComputerNeedsFinalArrange = m_IsComputerFolder;

    return S_OK;
}

bool CDefView::IsComputerTileView() const
{
    return m_IsComputerFolder && m_FolderSettings.ViewMode == FVM_ICON;
}

/* Puts the list view in the view of m_FolderSettings.ViewMode (the style bits
   cannot express Tiles, and leaving Tiles needs LVM_SETVIEW too) */
void CDefView::ApplyListViewMode()
{
    DWORD dwView;

    /* This PC draws its own tiles in icon mode */
    if (m_IsComputerFolder && (m_FolderSettings.ViewMode == FVM_TILE || m_FolderSettings.ViewMode == FVM_THUMBNAIL))
        m_FolderSettings.ViewMode = FVM_ICON;

    switch (m_FolderSettings.ViewMode)
    {
        case FVM_ICON:      dwView = LV_VIEW_ICON;      break;
        case FVM_THUMBNAIL: dwView = LV_VIEW_ICON;      break;
        case FVM_SMALLICON: dwView = LV_VIEW_SMALLICON; break;
        case FVM_LIST:      dwView = LV_VIEW_LIST;      break;
        case FVM_TILE:      dwView = LV_VIEW_TILE;      break;
        default:            dwView = LV_VIEW_DETAILS;   break;
    }
    if (dwView == LV_VIEW_TILE)
    {
        LVTILEVIEWINFO tvi = { sizeof(tvi) };
        tvi.dwMask = LVTVIM_COLUMNS;
        tvi.dwFlags = LVTVIF_AUTOSIZE;
        tvi.cLines = _countof(m_TileColumns);
        m_ListView.SendMessageW(LVM_SETTILEVIEWINFO, 0, (LPARAM)&tvi);
    }
    m_ListView.SendMessageW(LVM_SETVIEW, dwView, 0);
}

/* Tiles show two detail columns under the name: Type and Size in a file system
   folder (as Windows), else the first two folder columns. They are folder
   columns, mapped to the list columns shown now (the user can change those). */
void CDefView::InitTileColumns()
{
    const UINT FolderCols[2] = { m_SpecialFolder == -1 ? 2u : 1u, m_SpecialFolder == -1 ? 1u : 2u };
    HRESULT hr;

    m_cTileColumns = 0;
    for (UINT i = 0; i < _countof(FolderCols); ++i)
    {
        hr = MapFolderColumnToListColumn(FolderCols[i]);
        if (SUCCEEDED(hr) && hr > 0)
            m_TileColumns[m_cTileColumns++] = (UINT)hr;
    }
}

/* The list columns changed: point the tiles of every item at the new indices */
void CDefView::UpdateTileColumns()
{
    LVTILEINFO ti = { sizeof(ti) };

    if (m_cTileColumns < 0 || !m_ListView)
        return;
    InitTileColumns();
    ti.cColumns = m_cTileColumns;
    ti.puColumns = m_TileColumns;
    for (INT i = 0, count = m_ListView.GetItemCount(); i < count; ++i)
    {
        ti.iItem = i;
        m_ListView.SendMessageW(LVM_SETTILEINFO, 0, (LPARAM)&ti);
    }
}

static bool IsComputerDriveItem(PCUITEMID_CHILD pidl)
{
    return _ILIsDrive(pidl) && _ILIsPidlSimple(pidl);
}

static bool IsComputerDeviceItem(PCUITEMID_CHILD pidl)
{
    return IsComputerDriveItem(pidl) || (pidl && pidl->mkid.cb > sizeof(WORD) && pidl->mkid.abID[0] == PT_DELEGATE);
}

static bool IsComputerFolderItem(PCUITEMID_CHILD pidl)
{
    return _ILIsDrive(pidl) && !_ILIsPidlSimple(pidl);
}

UINT CDefView::ComputerViewDpi() const
{
    HDC hdc = ::GetDC(m_ListView);
    UINT dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc)
        ::ReleaseDC(m_ListView, hdc);
    return dpi ? dpi : 96;
}

static bool IsExplorerCabinetWindow(HWND Window)
{
    WCHAR ClassName[32];

    return GetClassNameW(Window, ClassName, _countof(ClassName)) &&
           (!lstrcmpW(ClassName, L"CabinetWClass") ||
            !lstrcmpW(ClassName, L"ExploreWClass"));
}

static bool IsHighContrastEnabled()
{
    HIGHCONTRASTW HighContrast = { sizeof(HighContrast) };

    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(HighContrast),
                                 &HighContrast, 0) &&
           (HighContrast.dwFlags & HCF_HIGHCONTRASTON);
}

bool CDefView::LoadExplorerContentMaterial()
{
    return DwmSettingsLoadSchemeMaterial(DwmSettingsReadAppsColorScheme(),
                                         &m_ExplorerMaterialBack,
                                         &m_ExplorerMaterialOpacity);
}

void CDefView::ClearExplorerContentBackdrop(bool RestoreNonClient)
{
    HWND Window = m_ExplorerBackdropWindow;

    m_ExplorerBackdropWindow = NULL;
    m_ExplorerMaterialActive = false;
    if (!::IsWindow(Window) || GetPropW(Window, ExplorerContentBackdropOwner) != m_hWnd)
        return;

    RemovePropW(Window, ExplorerContentBackdropOwner);
    DwmSettingsClearContentBackdrop(Window);
    if (RestoreNonClient)
        SendMessageW(Window, WM_THEMECHANGED, 0, 0);
    ::RedrawWindow(Window, NULL, NULL,
                   RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}

void CDefView::RefreshExplorerContentAppearance()
{
    HWND Root = GetAncestor(m_hWnd, GA_ROOT);

    g_DefViewDark = ShellAppsUseDarkMode();
    bool WasActive = m_ExplorerMaterialActive;
    bool Eligible;

    Eligible = !(m_FolderSettings.fFlags & (FWF_DESKTOP | FWF_TRANSPARENT)) &&
               m_viewinfo_data.hbmBack == NULL && !IsHighContrastEnabled() &&
               ::IsWindow(Root) && IsExplorerCabinetWindow(Root) &&
               GetPropW(Root, DWM_PROP_CONTENT_BACKDROP) && LoadExplorerContentMaterial();

    if (!Eligible)
    {
        ClearExplorerContentBackdrop(true);
    }
    else
    {
        if (m_ExplorerBackdropWindow && m_ExplorerBackdropWindow != Root)
            ClearExplorerContentBackdrop(true);
        m_ExplorerBackdropWindow = Root;
        m_ExplorerMaterialActive = true;

        if (!SetPropW(Root, ExplorerContentBackdropOwner, m_hWnd) ||
            !DwmSettingsSetContentBackdrop(Root, m_ExplorerMaterialBack,
                                           m_ExplorerMaterialOpacity))
        {
            ClearExplorerContentBackdrop(true);
        }
    }

    if (!WasActive && !m_ExplorerMaterialActive)
    {
        if (m_ListView.IsWindow())
            UpdateListColors();
        return;
    }

    if (m_ListView.IsWindow())
    {
        UpdateListColors();
        m_ListView.InvalidateRect(NULL, TRUE);
    }
    if (::IsWindow(Root))
        ::RedrawWindow(Root, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
}

COLORREF CDefView::ComputerViewBackgroundColor() const
{
    COLORREF color = GetViewColor(m_viewinfo_data.clrTextBack, COLOR_WINDOW);
    if (m_ExplorerMaterialActive)
        return m_ExplorerMaterialBack;
    if (!IsComputerTileView())
        return color;

    HIGHCONTRASTW highContrast = { sizeof(highContrast) };
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(highContrast), &highContrast, 0) &&
        (highContrast.dwFlags & HCF_HIGHCONTRASTON))
    {
        return color;
    }

    const INT brightness = GetRValue(color) + GetGValue(color) + GetBValue(color);
    if (brightness < 128 * 3)
    {
        COLORREF workspace = DefViewSysColor(COLOR_APPWORKSPACE);
        const INT workspaceBrightness = GetRValue(workspace) + GetGValue(workspace) + GetBValue(workspace);
        if (workspaceBrightness < brightness)
            return workspace;

        return RGB(max(0, GetRValue(color) - 8), max(0, GetGValue(color) - 8), max(0, GetBValue(color) - 8));
    }

    return color;
}

COLORREF CDefView::ExplorerContentTextColor() const
{
    if (!m_ExplorerMaterialActive)
        return GetViewColor(m_viewinfo_data.clrText, COLOR_WINDOWTEXT);

    const INT Brightness = GetRValue(m_ExplorerMaterialBack) * 299 +
                           GetGValue(m_ExplorerMaterialBack) * 587 +
                           GetBValue(m_ExplorerMaterialBack) * 114;
    return Brightness < 128000 ? RGB(255, 255, 255) : RGB(0, 0, 0);
}

HICON CDefView::GetComputerItemIcon(PCUITEMID_CHILD pidl, INT size, INT &drawWidth, INT &drawHeight)
{
    CComPtr<IExtractIconW> extractIcon;
    HICON icon = NULL;
    WCHAR location[MAX_PATH];
    INT iconIndex;
    UINT flags;

    drawWidth = drawHeight = size;
    HRESULT hr = m_pSFParent->GetUIObjectOf(m_ListView, 1, &pidl, IID_NULL_PPV_ARG(IExtractIconW, &extractIcon));
    if (SUCCEEDED(hr))
        hr = extractIcon->GetIconLocation(GIL_FORSHELL, location, _countof(location), &iconIndex, &flags);
    if (SUCCEEDED(hr))
    {
        HRESULT extractHr = extractIcon->Extract(location, iconIndex, &icon, NULL, MAKELONG(size, GetSystemMetrics(SM_CXSMICON)));
        if (!icon || extractHr != S_OK)
        {
            if (icon)
                DestroyIcon(icon);
            icon = NULL;
            if (!(flags & GIL_NOTFILENAME))
                SHDefExtractIconW(location, iconIndex, flags, &icon, NULL, MAKELONG(size, GetSystemMetrics(SM_CXSMICON)));
        }
    }
    if (icon)
        return icon;

    const INT image = SHMapPIDLToSystemImageListIndex(m_pSFParent, pidl, 0);
    HIMAGELIST imageList = ListView_GetImageList(m_ListView, LVSIL_NORMAL);
    if (imageList && image >= 0)
    {
        ImageList_GetIconSize(imageList, &drawWidth, &drawHeight);
        icon = ImageList_GetIcon(imageList, image, ILD_TRANSPARENT);
    }
    return icon;
}

void CDefView::ArrangeComputerView()
{
    if (!IsComputerTileView() || !m_ListView)
        return;

    const UINT dpi = ComputerViewDpi();
    const INT margin = MulDiv(14, dpi, 96);
    const INT headerHeight = MulDiv(25, dpi, 96);
    const INT headerGap = MulDiv(9, dpi, 96);
    const INT minTileWidth = MulDiv(198, dpi, 96);
    const INT tileHeight = MulDiv(68, dpi, 96);
    const INT groupGap = MulDiv(8, dpi, 96);
    RECT client;
    ::GetClientRect(m_ListView, &client);

    /* Fit compact tiles, then share the remaining width between columns. */
    const INT availableWidth = max(0, client.right - (margin * 2));
    const INT columns = max(1, availableWidth / minTileWidth);
    const INT tileWidth = max(minTileWidth, availableWidth / columns);
    INT listIconWidth = GetSystemMetrics(SM_CXICON);
    INT listIconHeight;
    HIMAGELIST imageList = ListView_GetImageList(m_ListView, LVSIL_NORMAL);
    if (imageList)
        ImageList_GetIconSize(imageList, &listIconWidth, &listIconHeight);
    const INT itemPositionOffset = (tileWidth - listIconWidth) / 2;
    INT folderCount = 0, driveCount = 0, locationCount = 0;
    const INT itemCount = m_ListView.GetItemCount();
    for (INT i = 0; i < itemCount; ++i)
    {
        PCUITEMID_CHILD pidl = _PidlByItem(i);
        if (IsComputerFolderItem(pidl))
            ++folderCount;
        else if (IsComputerDeviceItem(pidl))
            ++driveCount;
        else
            ++locationCount;
    }

    m_ListView.ModifyStyle(LVS_AUTOARRANGE, 0);
    m_ListView.SetRedraw(FALSE);
    ListView_SetIconSpacing(m_ListView, tileWidth, tileHeight);

    /* SetItemPosition takes client coordinates, while the group layout is in
     * unscrolled view coordinates. Redraw is disabled so the scroll position
     * stays fixed until all items have been moved and the range is updated. */
    const INT scrollX = ::GetScrollPos(m_ListView, SB_HORZ);
    const INT scrollY = ::GetScrollPos(m_ListView, SB_VERT);
    SetRectEmpty(&m_ComputerFoldersHeader);
    SetRectEmpty(&m_ComputerDrivesHeader);
    SetRectEmpty(&m_ComputerLocationsHeader);

    INT y = margin;
    if (folderCount)
    {
        SetRect(&m_ComputerFoldersHeader, margin, y, client.right - margin, y + headerHeight);
        y += headerHeight + headerGap;
        INT slot = 0;
        for (INT i = 0; i < itemCount; ++i)
        {
            if (!IsComputerFolderItem(_PidlByItem(i)))
                continue;
            POINT point = { margin + ((slot % columns) * tileWidth) + itemPositionOffset, y + ((slot / columns) * tileHeight) + 2 };
            point.x -= scrollX;
            point.y -= scrollY;
            m_ListView.SetItemPosition(i, &point);
            ++slot;
        }
        y += (((folderCount + columns - 1) / columns) * tileHeight) + groupGap;
    }

    if (driveCount)
    {
        SetRect(&m_ComputerDrivesHeader, margin, y, client.right - margin, y + headerHeight);
        y += headerHeight + headerGap;
        INT slot = 0;
        for (INT i = 0; i < itemCount; ++i)
        {
            if (!IsComputerDeviceItem(_PidlByItem(i)))
                continue;
            POINT point = { margin + ((slot % columns) * tileWidth) + itemPositionOffset, y + ((slot / columns) * tileHeight) + 2 };
            point.x -= scrollX;
            point.y -= scrollY;
            m_ListView.SetItemPosition(i, &point);
            ++slot;
        }
        y += (((driveCount + columns - 1) / columns) * tileHeight) + groupGap;
    }

    if (locationCount)
    {
        SetRect(&m_ComputerLocationsHeader, margin, y, client.right - margin, y + headerHeight);
        y += headerHeight + headerGap;
        INT slot = 0;
        for (INT i = 0; i < itemCount; ++i)
        {
            PCUITEMID_CHILD pidl = _PidlByItem(i);
            if (IsComputerFolderItem(pidl) || IsComputerDeviceItem(pidl))
                continue;
            POINT point = { margin + ((slot % columns) * tileWidth) + itemPositionOffset, y + ((slot / columns) * tileHeight) + 2 };
            point.x -= scrollX;
            point.y -= scrollY;
            m_ListView.SetItemPosition(i, &point);
            ++slot;
        }
    }

    m_ListView.SetRedraw(TRUE);
}

INT CDefView::ComputerItemFromPoint(POINT point)
{
    if (!IsComputerTileView())
        return -1;

    const DWORD spacing = ListView_GetItemSpacing(m_ListView, FALSE);
    const INT tileWidth = LOWORD(spacing);
    const INT tileHeight = HIWORD(spacing);
    INT iconWidth = GetSystemMetrics(SM_CXICON);
    INT iconHeight;
    HIMAGELIST imageList = ListView_GetImageList(m_ListView, LVSIL_NORMAL);
    if (imageList)
        ImageList_GetIconSize(imageList, &iconWidth, &iconHeight);
    const INT itemPositionOffset = (tileWidth - iconWidth) / 2;

    for (INT i = 0; i < m_ListView.GetItemCount(); ++i)
    {
        POINT position;
        if (!m_ListView.GetItemPosition(i, &position))
            continue;
        RECT tile = { position.x - itemPositionOffset, position.y - 2,
                      position.x - itemPositionOffset + tileWidth, position.y - 2 + tileHeight };
        if (PtInRect(&tile, point))
            return i;
    }
    return -1;
}

void CDefView::DrawComputerHeader(HDC hdc, const RECT &rect, UINT id, UINT count)
{
    if (IsRectEmpty(&rect))
        return;

    WCHAR format[80], text[96];
    if (!LoadStringW(shell32_hInstance, id, format, _countof(format)))
        return;
    StringCchPrintfW(text, _countof(text), format, count);

    HFONT font = (HFONT)m_ListView.SendMessage(WM_GETFONT);
    LOGFONTW logFont;
    HFONT headingFont = NULL;
    if (font && ::GetObjectW(font, sizeof(logFont), &logFont))
    {
        logFont.lfWeight = FW_SEMIBOLD;
        headingFont = CreateFontIndirectW(&logFont);
    }
    HGDIOBJ oldFont = headingFont ? SelectObject(hdc, headingFont) : NULL;
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ExplorerContentTextColor());

    RECT textRect = rect;
    DrawTextW(hdc, text, -1, &textRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_CALCRECT);
    const INT textHeight = textRect.bottom - textRect.top;
    textRect.top = rect.top + ((rect.bottom - rect.top - textHeight) / 2);
    textRect.bottom = textRect.top + textHeight;
    DrawTextW(hdc, text, -1, &textRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    RECT lineRect = rect;
    lineRect.left = min(textRect.right + MulDiv(10, ComputerViewDpi(), 96), rect.right);
    lineRect.top = rect.top + ((rect.bottom - rect.top) / 2);
    lineRect.bottom = lineRect.top + 1;
    SetDCBrushColor(hdc, DefViewSysColor(COLOR_3DSHADOW));
    FillRect(hdc, &lineRect, (HBRUSH)GetStockObject(DC_BRUSH));

    if (oldFont)
        SelectObject(hdc, oldFont);
    if (headingFont)
        DeleteObject(headingFont);
}

const CDefView::COMPUTER_TILE *CDefView::GetComputerTile(PCUITEMID_CHILD pidl, INT iconSize)
{
    UINT size = ILGetSize(pidl);
    for (int i = 0; i < m_ComputerTiles.GetSize(); i++)
    {
        const COMPUTER_TILE &tile = m_ComputerTiles[i];
        if (tile.iconSize == iconSize && ILGetSize(tile.pidl) == size && !memcmp(tile.pidl, pidl, size))
            return &m_ComputerTiles[i];
    }

    COMPUTER_TILE tile = {};
    tile.pidl = ILClone(pidl);
    if (!tile.pidl)
        return NULL;
    tile.iconSize = iconSize;
    tile.icon = GetComputerItemIcon(pidl, iconSize, tile.drawWidth, tile.drawHeight);

    SHELLDETAILS details;
    if (SUCCEEDED(GetDetailsByFolderColumn(pidl, 0, details)))
        StrRetToStrNW(tile.name, _countof(tile.name), &details.str, NULL);

    WCHAR drive[MAX_PATH];
    if (IsComputerDriveItem(pidl) && _ILGetDrive(pidl, drive, _countof(drive)))
        tile.hasSpace = GetDiskFreeSpaceExW(drive, &tile.freeBytes, &tile.totalBytes, NULL) && tile.totalBytes.QuadPart;

    if (!m_ComputerTiles.Add(tile))
    {
        if (tile.icon)
            DestroyIcon(tile.icon);
        ILFree(tile.pidl);
        return NULL;
    }
    return &m_ComputerTiles[m_ComputerTiles.GetSize() - 1];
}

void CDefView::ClearComputerTiles()
{
    for (int i = 0; i < m_ComputerTiles.GetSize(); i++)
    {
        if (m_ComputerTiles[i].icon)
            DestroyIcon(m_ComputerTiles[i].icon);
        ILFree(m_ComputerTiles[i].pidl);
    }
    m_ComputerTiles.RemoveAll();
}

void CDefView::DrawComputerItem(NMLVCUSTOMDRAW *pDraw)
{
    const INT item = (INT)pDraw->nmcd.dwItemSpec;
    PCUITEMID_CHILD pidl = _PidlByItem(item);
    if (!pidl)
        return;

    const UINT dpi = ComputerViewDpi();
    const INT padding = MulDiv(6, dpi, 96);
    const INT iconSize = MulDiv(48, dpi, 96);
    const INT textGap = MulDiv(10, dpi, 96);
    RECT itemRect = pDraw->nmcd.rc;
    InflateRect(&itemRect, -padding, -padding);

    const BOOL selected = !!(pDraw->nmcd.uItemState & CDIS_SELECTED);
    const BOOL hot = !!(pDraw->nmcd.uItemState & CDIS_HOT);
    HIGHCONTRASTW highContrast = { sizeof(highContrast) };
    const BOOL isHighContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(highContrast), &highContrast, 0) &&
                                (highContrast.dwFlags & HCF_HIGHCONTRASTON);
    if (selected || hot)
    {
        const COLORREF background = ComputerViewBackgroundColor();
        COLORREF fillColor, borderColor;
        if (isHighContrast && selected)
        {
            fillColor = GetSysColor(COLOR_HIGHLIGHT);
            borderColor = GetSysColor(COLOR_HIGHLIGHTTEXT);
        }
        else
        {
            const BOOL darkView = GetRValue(background) + GetGValue(background) + GetBValue(background) < (128 * 3);
            const INT delta = selected && hot ? 32 : selected ? 24 : 14;
            const INT direction = darkView ? 1 : -1;
            fillColor = RGB(max(0, min(255, GetRValue(background) + direction * delta)), max(0, min(255, GetGValue(background) + direction * delta)), max(0, min(255, GetBValue(background) + direction * delta)));
            borderColor = RGB(max(0, min(255, GetRValue(fillColor) + direction * 16)), max(0, min(255, GetGValue(fillColor) + direction * 16)), max(0, min(255, GetBValue(fillColor) + direction * 16)));
        }

        HBRUSH fillBrush = CreateSolidBrush(fillColor);
        HPEN borderPen = CreatePen(PS_SOLID, 1, borderColor);
        HGDIOBJ oldBrush = SelectObject(pDraw->nmcd.hdc, fillBrush);
        HGDIOBJ oldPen = SelectObject(pDraw->nmcd.hdc, borderPen);
        const INT radius = max(4, MulDiv(6, dpi, 96));
        RoundRect(pDraw->nmcd.hdc, itemRect.left, itemRect.top, itemRect.right, itemRect.bottom, radius, radius);
        SelectObject(pDraw->nmcd.hdc, oldPen);
        SelectObject(pDraw->nmcd.hdc, oldBrush);
        DeleteObject(borderPen);
        DeleteObject(fillBrush);
    }

    const COMPUTER_TILE *tile = GetComputerTile(pidl, iconSize);
    if (!tile)
        return;
    const INT iconLeft = itemRect.left + ((iconSize - tile->drawWidth) / 2);
    const INT iconTop = itemRect.top + ((itemRect.bottom - itemRect.top - tile->drawHeight) / 2);
    if (tile->icon)
        DrawIconEx(pDraw->nmcd.hdc, iconLeft, iconTop, tile->icon, tile->drawWidth, tile->drawHeight, 0, NULL, DI_NORMAL);

    RECT textRect = itemRect;
    textRect.left += iconSize + textGap;
    SetBkMode(pDraw->nmcd.hdc, TRANSPARENT);
    SetTextColor(pDraw->nmcd.hdc, isHighContrast && selected ?
                 GetSysColor(COLOR_HIGHLIGHTTEXT) : ExplorerContentTextColor());

    RECT nameRect = textRect;
    if (!IsComputerDriveItem(pidl))
        nameRect.top += ((nameRect.bottom - nameRect.top) - MulDiv(20, dpi, 96)) / 2;
    nameRect.bottom = nameRect.top + MulDiv(20, dpi, 96);
    DrawTextW(pDraw->nmcd.hdc, tile->name, -1, &nameRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

    if (IsComputerDriveItem(pidl))
    {
        ULARGE_INTEGER freeBytes = tile->freeBytes, totalBytes = tile->totalBytes;
        if (tile->hasSpace)
        {
            RECT barRect = textRect;
            barRect.top += MulDiv(24, dpi, 96);
            barRect.bottom = barRect.top + max(4, MulDiv(10, dpi, 96));
            barRect.right -= padding;
            const COLORREF viewColor = ComputerViewBackgroundColor();
            const BOOL darkView = GetRValue(viewColor) + GetGValue(viewColor) + GetBValue(viewColor) < (128 * 3);
            HBRUSH borderBrush = CreateSolidBrush(darkView ? RGB(145, 145, 145) : RGB(112, 112, 112));
            HBRUSH remainingBrush = CreateSolidBrush(darkView ? RGB(68, 68, 68) : RGB(226, 226, 226));
            FrameRect(pDraw->nmcd.hdc, &barRect, borderBrush);
            InflateRect(&barRect, -1, -1);
            FillRect(pDraw->nmcd.hdc, &barRect, remainingBrush);

            const ULONGLONG usedBytes = totalBytes.QuadPart - min(totalBytes.QuadPart, freeBytes.QuadPart);
            RECT usedRect = barRect;
            usedRect.right = usedRect.left + (INT)((usedBytes * (barRect.right - barRect.left)) / totalBytes.QuadPart);
            const BOOL lowSpace = freeBytes.QuadPart <= totalBytes.QuadPart / 10;
            HBRUSH usedBrush = CreateSolidBrush(lowSpace ? RGB(203, 52, 52) : RGB(42, 130, 218));
            FillRect(pDraw->nmcd.hdc, &usedRect, usedBrush);
            if (usedRect.right > barRect.left && usedRect.right < barRect.right)
            {
                RECT boundaryRect = { usedRect.right, barRect.top, usedRect.right + 1, barRect.bottom };
                FillRect(pDraw->nmcd.hdc, &boundaryRect, borderBrush);
            }
            DeleteObject(usedBrush);
            DeleteObject(remainingBrush);
            DeleteObject(borderBrush);

            WCHAR freeText[32], totalText[32], format[80], capacityText[128];
            StrFormatByteSizeW(freeBytes.QuadPart, freeText, _countof(freeText));
            StrFormatByteSizeW(totalBytes.QuadPart, totalText, _countof(totalText));
            if (LoadStringW(shell32_hInstance, IDS_COMPUTER_FREE_SPACE, format, _countof(format)))
                StringCchPrintfW(capacityText, _countof(capacityText), format, freeText, totalText);
            else
                StringCchPrintfW(capacityText, _countof(capacityText), L"%s / %s", freeText, totalText);
            RECT capacityRect = textRect;
            capacityRect.top = barRect.bottom + MulDiv(3, dpi, 96);
            DrawTextW(pDraw->nmcd.hdc, capacityText, -1, &capacityRect, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }

    if ((pDraw->nmcd.uItemState & CDIS_FOCUS) && (pDraw->nmcd.uItemState & CDIS_SELECTED))
        DrawFocusRect(pDraw->nmcd.hdc, &itemRect);
}

// ##### helperfunctions for communication with ICommDlgBrowser #####

HRESULT CDefView::IncludeObject(PCUITEMID_CHILD pidl)
{
    HRESULT ret = S_OK;
    if (m_pCommDlgBrowser && !(GetCommDlgViewFlags() & CDB2GVF_NOINCLUDEITEM))
    {
        TRACE("ICommDlgBrowser::IncludeObject pidl=%p\n", pidl);
        ret = m_pCommDlgBrowser->IncludeObject(this, pidl);
        TRACE("-- returns 0x%08x\n", ret);
    }
    else if (m_pFolderFilter)
    {
        ret = m_pFolderFilter->ShouldShow(m_pSFParent, m_pidlParent, pidl);
    }
    return ret;
}

HRESULT CDefView::OnDefaultCommand()
{
    HRESULT ret = S_FALSE;

    if (m_pCommDlgBrowser.p != NULL)
    {
        TRACE("ICommDlgBrowser::OnDefaultCommand\n");
        ret = m_pCommDlgBrowser->OnDefaultCommand(this);
        TRACE("-- returns 0x%08x\n", ret);
    }

    return ret;
}

HRESULT CDefView::OnStateChange(UINT uFlags)
{
    HRESULT ret = S_FALSE;

    if (m_pCommDlgBrowser.p != NULL)
    {
        TRACE("ICommDlgBrowser::OnStateChange flags=%x\n", uFlags);
        ret = m_pCommDlgBrowser->OnStateChange(this, uFlags);
        TRACE("--\n");
    }

    return ret;
}
/**********************************************************
 *    set the toolbar of the filedialog buttons
 *
 * - activates the buttons from the shellbrowser according to
 *   the view state
 */
void CDefView::CheckToolbar()
{
    LRESULT result;

    TRACE("\n");

    if (m_pCommDlgBrowser != NULL)
    {
        m_pShellBrowser->SendControlMsg(FCW_TOOLBAR, TB_CHECKBUTTON,
                                      FCIDM_TB_SMALLICON, (m_FolderSettings.ViewMode == FVM_LIST) ? TRUE : FALSE, &result);
        m_pShellBrowser->SendControlMsg(FCW_TOOLBAR, TB_CHECKBUTTON,
                                      FCIDM_TB_REPORTVIEW, (m_FolderSettings.ViewMode == FVM_DETAILS) ? TRUE : FALSE, &result);
        m_pShellBrowser->SendControlMsg(FCW_TOOLBAR, TB_ENABLEBUTTON,
                                      FCIDM_TB_SMALLICON, TRUE, &result);
        m_pShellBrowser->SendControlMsg(FCW_TOOLBAR, TB_ENABLEBUTTON,
                                      FCIDM_TB_REPORTVIEW, TRUE, &result);
    }
}

void CDefView::UpdateStatusbar()
{
    WCHAR szFormat[MAX_PATH];
    WCHAR szPartText[MAX_PATH];
    UINT cSelectedItems;

    if (!m_ListView)
        return;

    cSelectedItems = m_ListView.GetSelectedCount();
    if (cSelectedItems)
    {
        LoadStringW(shell32_hInstance, IDS_OBJECTS_SELECTED, szFormat, _countof(szFormat));
        StringCchPrintfW(szPartText, _countof(szPartText), szFormat, cSelectedItems);
    }
    else
    {
        LoadStringW(shell32_hInstance, IDS_OBJECTS, szFormat, _countof(szFormat));
        StringCchPrintfW(szPartText, _countof(szPartText), szFormat, m_ListView.GetItemCount());
    }

    LRESULT lResult;
    m_pShellBrowser->SendControlMsg(FCW_STATUS, SB_SETTEXT, 0, (LPARAM)szPartText, &lResult);

    // Don't bother with the extra processing if we only have one StatusBar part
    if (m_isFullStatusBar)
    {
        UINT64 uTotalFileSize = 0;
        WORD uFileFlags = LVNI_ALL;
        INT nItem = -1;
        bool bIsOnlyFoldersSelected = true;

        // If we have something selected then only count selected file sizes
        if (cSelectedItems)
        {
            uFileFlags = LVNI_SELECTED;
        }

        while ((nItem = m_ListView.GetNextItem(nItem, uFileFlags)) >= 0)
        {
            PCUITEMID_CHILD pidl = _PidlByItem(nItem);

            uTotalFileSize += _ILGetFileSize(pidl, NULL, 0);

            if (!_ILIsFolder(pidl))
            {
                bIsOnlyFoldersSelected = false;
            }
        }

        // Don't show the file size text if there is 0 bytes in the folder
        // OR we only have folders selected
        if ((cSelectedItems && !bIsOnlyFoldersSelected) || uTotalFileSize)
            StrFormatByteSizeW(uTotalFileSize, szPartText, _countof(szPartText));
        else
            *szPartText = 0;

        m_pShellBrowser->SendControlMsg(FCW_STATUS, SB_SETTEXT, 1, (LPARAM)szPartText, &lResult);
    }

    SFGAOF att = 0;
    if (cSelectedItems > 0)
    {
        UINT maxquery = 42; // Checking the attributes can be slow, only check small selections (_DoCopyToMoveToFolder will verify the full array)
        att = SFGAO_CANCOPY | SFGAO_CANMOVE;
        if (cSelectedItems <= maxquery && (!GetSelections() || FAILED(m_pSFParent->GetAttributesOf(m_cidl, m_apidl, &att))))
            att = 0;
    }
    m_pShellBrowser->SendControlMsg(FCW_TOOLBAR, TB_ENABLEBUTTON, FCIDM_SHVIEW_COPYTO, (att & SFGAO_CANCOPY) != 0, &lResult);
    m_pShellBrowser->SendControlMsg(FCW_TOOLBAR, TB_ENABLEBUTTON, FCIDM_SHVIEW_MOVETO, (att & SFGAO_CANMOVE) != 0, &lResult);
}

void CDefView::UpdateStatusbarLocation()
{
    LRESULT lResult;
    LPARAM pIcon = NULL;
    WCHAR szPartText[MAX_PATH];
    *szPartText = 0;
    if (m_isFullStatusBar)
    {
        // If we are in a Recycle Bin then show no text for the location part
        int csidl;
        if (!IsSpecialFolder(csidl) || (csidl != CSIDL_NETWORK && csidl != CSIDL_BITBUCKET))
        {
            LoadStringW(shell32_hInstance, IDS_MYCOMPUTER, szPartText, _countof(szPartText));
            pIcon = (LPARAM)m_hMyComputerIcon;
        }
        /*else if (csidl == CSIDL_NETWORK) // TODO: Figure out the type of share (My Computer/Local Intranet/Internet?)
        {
            ImageList_GetIconSize(ListView_GetImageList(m_ListView, LVSIL_SMALL), &x, &y);
            pIcon = (LPARAM)LoadImage(shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_MY_NETWORK_PLACES),
                                      IMAGE_ICON, x, y, LR_SHARED);
        }*/
    }
    m_pShellBrowser->SendControlMsg(FCW_STATUS, SB_SETICON, 2, pIcon, &lResult);
    m_pShellBrowser->SendControlMsg(FCW_STATUS, SB_SETTEXT, 2, (LPARAM)szPartText, &lResult);
}

LRESULT CDefView::OnUpdateStatusbar(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    m_ScheduledStatusbarUpdate = false;
    UpdateStatusbar();
    return 0;
}

LRESULT CDefView::OnArrangeComputer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    ArrangeComputerView();
    if (IsComputerTileView())
        m_ListView.InvalidateRect(NULL, TRUE);
    return 0;
}


// ##### helperfunctions for initializing the view #####

// creates the list view window
BOOL CDefView::CreateList()
{
    DWORD dwStyle, dwExStyle, ListExStyle;
    TRACE("%p\n", this);

    dwStyle = WS_TABSTOP | WS_VISIBLE | WS_CHILDWINDOW | WS_CLIPSIBLINGS | WS_CLIPCHILDREN |
              LVS_SHAREIMAGELISTS | LVS_EDITLABELS;
    dwExStyle = (m_FolderSettings.fFlags & FWF_NOCLIENTEDGE) ? 0 : WS_EX_CLIENTEDGE;
    ListExStyle = LVS_EX_INFOTIP | LVS_EX_LABELTIP;

    if (m_FolderSettings.fFlags & FWF_DESKTOP)
    {
        m_FolderSettings.fFlags |= FWF_NOCLIENTEDGE | FWF_NOSCROLL;
        dwStyle |= LVS_ALIGNLEFT;
        // LVS_EX_REGIONAL?
    }
    else
    {
        dwStyle |= LVS_SHOWSELALWAYS; // MSDN says FWF_SHOWSELALWAYS is deprecated, always turn on for folders
        dwStyle |= (m_FolderSettings.fFlags & FWF_ALIGNLEFT) ? LVS_ALIGNLEFT : LVS_ALIGNTOP;
#if 0 // FIXME: Temporarily disabled until ListView is fixed (CORE-19624, CORE-19818)
        ListExStyle |= LVS_EX_DOUBLEBUFFER;
#endif
    }

    switch (m_FolderSettings.ViewMode)
    {
        case FVM_ICON:
        case FVM_THUMBNAIL:
            dwStyle |= LVS_ICON;
            break;
        case FVM_DETAILS:
            dwStyle |= LVS_REPORT;
            break;
        case FVM_SMALLICON:
            dwStyle |= LVS_SMALLICON;
            break;
        case FVM_LIST:
            dwStyle |= LVS_LIST;
            break;
        case FVM_CONTENT:
            dwStyle |= LVS_REPORT;
            break;
        case FVM_TILE:
            dwStyle |= LVS_ICON; /* LVM_SETVIEW below */
            break;
        default:
            dwStyle |= LVS_LIST;
            break;
    }

    if ((m_FolderSettings.fFlags & FWF_AUTOARRANGE) && !IsComputerTileView())
        dwStyle |= LVS_AUTOARRANGE;

    if (m_FolderSettings.fFlags & FWF_SNAPTOGRID)
        ListExStyle |= LVS_EX_SNAPTOGRID;

    if (m_FolderSettings.fFlags & FWF_SINGLESEL)
        dwStyle |= LVS_SINGLESEL;

    if (m_FolderSettings.fFlags & FWF_FULLROWSELECT)
        ListExStyle |= LVS_EX_FULLROWSELECT;

    ListExStyle |= GetItemActivateFlags();
    if (ListExStyle & LVS_EX_ONECLICKACTIVATE)
        ListExStyle |= SHELL_GetIconUnderlineFlags();

    if (m_FolderSettings.fFlags & FWF_NOCOLUMNHEADER)
        dwStyle |= LVS_NOCOLUMNHEADER;

    /* The desktop (FWF_NOSCROLL) must not grow scroll bars when an icon is
       placed beyond the work area */
    if (m_FolderSettings.fFlags & FWF_NOSCROLL)
        dwStyle |= LVS_NOSCROLL;

#if 0
    // FIXME: Because this is a negative, everyone gets the new flag by default unless they
    // opt out. This code should be enabled when shell looks like Vista instead of 2003
    if (!(m_FolderSettings.fFlags & FWF_NOHEADERINALLVIEWS))
        ListExStyle |= LVS_EX_HEADERINALLVIEWS;
#endif

    if (m_FolderSettings.fFlags & FWF_NOCLIENTEDGE)
        dwExStyle &= ~WS_EX_CLIENTEDGE;

    RECT rcListView = {0,0,0,0};
    m_ListView.Create(m_hWnd, rcListView, L"FolderView", dwStyle, dwExStyle, ID_LISTVIEW);

    if (!m_ListView)
        return FALSE;

    /* Theme the list items (LVP_LISTITEM: LISS_HOT/SELECTED/HOTSELECTED/SELECTEDNOTFOCUS) the
     * same way real Explorer does, in every view including the desktop -- no separate code path
     * needed, matching how Vista-11 draw the icon hover/selection highlight. No-ops under a
     * theme with no ListView.ListItem part (e.g. Classic), falling back to the control's own
     * classic drawing. */
    SetWindowTheme(m_ListView, L"Explorer", NULL);

    m_ListView.SetExtendedListViewStyle(ListExStyle);
    ApplyListViewMode();

    /* Enumeration finishes asynchronously, after the desktop can be shown.
     * Make its list view transparent before the first paint instead of
     * covering the wallpaper with COLOR_WINDOW until FinishFillList. */
    if (m_FolderSettings.fFlags & FWF_DESKTOP)
        UpdateListColors();

    /*  UpdateShellSettings(); */
    m_ListViewOrigProc = (WNDPROC)::SetWindowLongPtrW(m_ListView.m_hWnd, GWLP_WNDPROC, (LONG_PTR)ListViewInputHook);
    SetPropW(m_ListView.m_hWnd, L"CDefViewHost", (HANDLE)this);
    {
        GESTURECONFIG gestureConfig = { GID_ZOOM, GC_ZOOM, 0 };
        SetGestureConfig(m_ListView.m_hWnd, 0, 1, &gestureConfig, sizeof(gestureConfig));
    }
    return TRUE;
}

void CDefView::UpdateListColors()
{
    if (m_FolderSettings.fFlags & FWF_DESKTOP)
    {
        /* Check if drop shadows option is enabled */
        BOOL bDropShadow = FALSE;
        DWORD cbDropShadow = sizeof(bDropShadow);

        /*
         * The desktop ListView always take the default desktop colours, by
         * remaining transparent and letting user32/win32k paint itself the
         * desktop background color, if any.
         */
        m_ListView.SetBkColor(CLR_NONE);

        SHGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                     L"ListviewShadow", NULL, &bDropShadow, &cbDropShadow);
        if (bDropShadow)
        {
            /* Set the icon background transparent */
            m_ListView.SetTextBkColor(CLR_NONE);
            m_ListView.SetTextColor(RGB(255, 255, 255));
            m_ListView.SetExtendedListViewStyle(LVS_EX_TRANSPARENTSHADOWTEXT, LVS_EX_TRANSPARENTSHADOWTEXT);
        }
        else
        {
            /* Set the icon background as the same colour as the desktop */
            COLORREF crDesktop = GetSysColor(COLOR_DESKTOP);
            m_ListView.SetTextBkColor(crDesktop);
            if (GetRValue(crDesktop) + GetGValue(crDesktop) + GetBValue(crDesktop) > 128 * 3)
                m_ListView.SetTextColor(RGB(0, 0, 0));
            else
                m_ListView.SetTextColor(RGB(255, 255, 255));
            m_ListView.SetExtendedListViewStyle(0, LVS_EX_TRANSPARENTSHADOWTEXT);
        }
    }
    else
    {
        m_ListView.SetTextBkColor(ComputerViewBackgroundColor());
        m_ListView.SetTextColor(ExplorerContentTextColor());

        /* Classic controls stay light; a dark folder view asks for the dark items and column header */
        SetWindowTheme(m_ListView, DefViewIsDark() ? L"DarkMode_Explorer" : L"Explorer", NULL);
        SetWindowTheme(ListView_GetHeader(m_ListView.m_hWnd), DefViewIsDark() ? L"DarkMode_ItemsView" : L"ItemsView", NULL);

        UpdateDetailsMetrics(TRUE);

        // Background is painted by the parent via WM_PRINTCLIENT
        m_ListView.SetExtendedListViewStyle(LVS_EX_TRANSPARENTBKGND, LVS_EX_TRANSPARENTBKGND);
    }
}

/* Details view proportions of Windows 11 File Explorer, measured at 96 dpi on the W11 guest
 * (informes/EXPLORER-PROPORTIONS.md): 28 px rows with Compact view off, 21 px with it on
 * (HKCU ...\Explorer\Advanced UseCompactMode), and a 25 px column header in both. The classic
 * list view row was the font height plus 1 (17 px) and the header the font height plus 4 (20 px).
 * Without bForce, only a change of UseCompactMode is applied (WM_SETTINGCHANGE). */
void CDefView::UpdateDetailsMetrics(BOOL bForce)
{
    if (!m_ListView.IsWindow() || (m_FolderSettings.fFlags & FWF_DESKTOP))
        return;

    DWORD dwCompact = 0, cbCompact = sizeof(dwCompact);
    if (SHGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                    L"UseCompactMode", NULL, &dwCompact, &cbCompact) != ERROR_SUCCESS)
        dwCompact = 0;
    dwCompact = !!dwCompact;
    if (!bForce && dwCompact == m_DetailsCompactMode)
        return;
    m_DetailsCompactMode = dwCompact;

    HDC hdcList = ::GetDC(m_ListView);
    const int dpi = hdcList ? GetDeviceCaps(hdcList, LOGPIXELSY) : 96;
    if (hdcList)
        ::ReleaseDC(m_ListView, hdcList);
    /* the header first: the row message lays the header out again */
    ::SendMessageW(ListView_GetHeader(m_ListView.m_hWnd), HDM_OROSI_SETMINHEIGHT, MulDiv(25, dpi, 96), 0);
    m_ListView.SendMessageW(LVM_OROSI_SETMINITEMHEIGHT, MulDiv(dwCompact ? 21 : 28, dpi, 96), 0);
    m_ListView.SendMessageW(LVM_OROSI_SETREPORTTOPGAP, MulDiv(dwCompact ? 6 : 4, dpi, 96), 0);
    m_ListView.SendMessageW(LVM_OROSI_SETROWBANDINSET, dwCompact ? 0 : MulDiv(2, dpi, 96), dwCompact ? MulDiv(1, dpi, 96) : 0);
    m_ListView.SendMessageW(LVM_OROSI_SETREPORTLEFTGAP, MulDiv(12, dpi, 96), 0);
    m_ListView.SendMessageW(LVM_OROSI_SETFOCUSFRAME, TRUE, 0);
}

// adds all needed columns to the shellview
BOOL CDefView::InitList()
{
    HIMAGELIST big_icons, small_icons;

    TRACE("%p\n", this);

    m_ListView.DeleteAllItems();

    Shell_GetImageLists(&big_icons, &small_icons);
    m_ListView.SetImageList(big_icons, LVSIL_NORMAL);
    m_ListView.SetImageList(small_icons, LVSIL_SMALL);

    m_hMenuArrangeModes = CreateMenu();

    SIZE_T *pColumns = m_LoadColumnsList ? (SIZE_T*)DPA_GetPtrPtr(m_LoadColumnsList) : NULL;
    UINT ColumnCount = pColumns ? DPA_GetPtrCount(m_LoadColumnsList) : 0;
    LoadColumns(pColumns, ColumnCount);
    if (m_sortInfo.bColumnIsFolderColumn)
    {
        m_sortInfo.bColumnIsFolderColumn = FALSE;
        HRESULT hr = MapFolderColumnToListColumn(m_sortInfo.ListColumn);
        m_sortInfo.ListColumn = SUCCEEDED(hr) ? hr : 0;
    }
    ApplyViewIconSize();
    return TRUE;
}

/**********************************************************
* Column handling
*/
static HRESULT SHGetLVColumnSubItem(HWND List, UINT Col)
{
    LVCOLUMN lvc;
    lvc.mask = LVCF_SUBITEM;
    if (!ListView_GetColumn(List, Col, &lvc))
        return E_FAIL;
    else
        return lvc.iSubItem;
}

HRESULT CDefView::MapFolderColumnToListColumn(UINT FoldCol)
{
    // This function is only called during column management, performance is not critical.
    for (UINT i = 0;; ++i)
    {
        HRESULT r = SHGetLVColumnSubItem(m_ListView.m_hWnd, i);
        if ((UINT)r == FoldCol)
            return i;
        else if (FAILED(r))
            return r;
    }
}

HRESULT CDefView::MapListColumnToFolderColumn(UINT ListCol)
{
    // This function is called every time a LVITEM::iSubItem is mapped to
    // a folder column (calls to GetDetailsOf etc.) and should be fast.
    if (m_ListToFolderColMap)
    {
        UINT count = DPA_GetPtrCount(m_ListToFolderColMap);
        if (ListCol < count)
        {
            HRESULT col = (INT)(INT_PTR)DPA_FastGetPtr(m_ListToFolderColMap, ListCol);
            assert(col >= 0 && col == SHGetLVColumnSubItem(m_ListView.m_hWnd, ListCol));
            return col;
        }
        else if (count)
        {
            TRACE("m_ListToFolderColMap cache miss while mapping %d\n", ListCol);
        }
    }
    return SHGetLVColumnSubItem(m_ListView.m_hWnd, ListCol);
}

HRESULT CDefView::GetDetailsByFolderColumn(PCUITEMID_CHILD pidl, UINT FoldCol, SHELLDETAILS &sd)
{
    if (IsPropColumn(FoldCol))
        return GetPropColumnDetails(pidl, FoldCol, sd);
    // According to learn.microsoft.com/en-us/windows/win32/shell/sfvm-getdetailsof
    // the query order is IShellFolder2, IShellDetails, SFVM_GETDETAILSOF.
    HRESULT hr = E_FAIL;
    if (m_pSF2Parent)
    {
        hr = m_pSF2Parent->GetDetailsOf(pidl, FoldCol, &sd);
    }
    if (FAILED(hr) && m_pSDParent)
    {
        hr = m_pSDParent->GetDetailsOf(pidl, FoldCol, &sd);
    }
#if 0 // TODO
    if (FAILED(hr))
    {
        FIXME("Try SFVM_GETDETAILSOF\n");
    }
#endif
    return hr;
}

HRESULT CDefView::GetDetailsByListColumn(PCUITEMID_CHILD pidl, UINT ListCol, SHELLDETAILS &sd)
{
    HRESULT hr = MapListColumnToFolderColumn(ListCol);
    if (SUCCEEDED(hr))
        return GetDetailsByFolderColumn(pidl, hr, sd);
    ERR("Unable to determine folder column from list column %d\n", (int) ListCol);
    return hr;
}

HRESULT CDefView::LoadColumn(UINT FoldCol, UINT ListCol, BOOL Insert, UINT ForceWidth)
{
    WCHAR buf[MAX_PATH];
    SHELLDETAILS sd;
    HRESULT hr;

    sd.str.uType = !STRRET_WSTR; // Make sure "uninitialized" uType is not WSTR
    hr = GetDetailsByFolderColumn(NULL, FoldCol, sd);
    if (FAILED(hr))
        return hr;
    hr = StrRetToStrNW(buf, _countof(buf), &sd.str, NULL);
    if (FAILED(hr))
        return hr;

    UINT chavewidth = CalculateCharWidth(m_ListView.m_hWnd);
    if (!chavewidth)
        chavewidth = 6; // 6 is a reasonable default fallback

    LVCOLUMN lvc;
    lvc.mask = LVCF_TEXT | LVCF_FMT | LVCF_WIDTH | LVCF_SUBITEM;
    lvc.pszText = buf;
    lvc.fmt = sd.fmt;
    lvc.cx = ForceWidth ? ForceWidth : (sd.cxChar * chavewidth); // FIXME: DPI?
    lvc.iSubItem = FoldCol; // Used by MapFolderColumnToListColumn & MapListColumnToFolderColumn
    if ((int)ListCol == -1)
    {
        assert(Insert); // You can insert at the end but you can't change something that is not there
        if (Insert)
            ListCol = 0x7fffffff;
    }
    if (Insert)
        ListView_InsertColumn(m_ListView.m_hWnd, ListCol, &lvc);
    else
        ListView_SetColumn(m_ListView.m_hWnd, ListCol, &lvc);
    return S_OK;
}

HRESULT CDefView::LoadColumns(SIZE_T *pColList, UINT ColListCount)
{
    HWND hWndHdr = ListView_GetHeader(m_ListView.m_hWnd);
    UINT newColCount = 0, oldColCount = Header_GetItemCount(hWndHdr);
    UINT width = 0, foldCol, i;
    HRESULT hr = S_FALSE;

    m_ListView.SetRedraw(FALSE);
    for (i = 0, foldCol = 0;; ++foldCol)
    {
        if (newColCount >= 0xffff)
            break; // CompareIDs limit reached

        if (pColList)
        {
            if (i >= ColListCount)
                break;
            width = HIWORD(pColList[i]);
            foldCol = LOWORD(pColList[i++]);
        }

        SHCOLSTATEF state = 0;
        if (!m_pSF2Parent || FAILED(m_pSF2Parent->GetDefaultColumnState(foldCol, &state)))
            state = SHCOLSTATE_TYPE_STR | SHCOLSTATE_ONBYDEFAULT;

        if (foldCol == 0)
        {
            // Force the first column
        }
        else if (state & SHCOLSTATE_HIDDEN)
        {
            continue;
        }
        else if (!pColList && !(state & SHCOLSTATE_ONBYDEFAULT))
        {
            continue;
        }

        bool insert = newColCount >= oldColCount;
        UINT listCol = insert ? -1 : newColCount;
        if (!insert && listCol != 0 && SHGetLVColumnSubItem(m_ListView.m_hWnd, listCol) != (HRESULT)foldCol)
        {
            /* Another folder column takes this slot: drop it and everything after it and insert from
               here on, since the list view keeps the cached subitem texts per slot (and LVM_SETCOLUMN
               leaves the subitem) and a deleted slot would only shift the stale columns along */
            while (oldColCount > listCol)
                ListView_DeleteColumn(m_ListView.m_hWnd, --oldColCount);
            insert = true;
        }
        hr = LoadColumn(foldCol, listCol, insert, width);
        if (FAILED(hr))
        {
            if (!pColList)
                hr = S_OK; // No more items, we are done
            break;
        }
        ++newColCount;
    }
    for (i = oldColCount; i > newColCount; --i)
    {
        ListView_DeleteColumn(m_ListView.m_hWnd, i - 1); // from the end, the indices below stay put
    }

    m_ListView.SetRedraw(TRUE);
    ColumnListChanged();
    assert(SUCCEEDED(MapFolderColumnToListColumn(0))); // We don't allow turning off the Name column
    if (m_LoadColumnsList)
    {
        DPA_Destroy(m_LoadColumnsList);
        m_LoadColumnsList = NULL;
    }
    return hr;
}

void CDefView::ColumnListChanged()
{
    HDPA cache = m_ListToFolderColMap;
    m_ListToFolderColMap = NULL; // No cache while we are building the cache
    DPA_DeleteAllPtrs(cache);
    for (UINT i = 0;; ++i)
    {
        HRESULT hr = MapListColumnToFolderColumn(i);
        if (FAILED(hr))
            break; // No more columns
        if (!DPA_SetPtr(cache, i, (void*)(INT_PTR) hr))
            break; // Cannot allow holes in the cache, must stop now.
    }
    m_ListToFolderColMap = cache;
    UpdateTileColumns();

    for (;;)
    {
        if (!RemoveMenu(m_hMenuArrangeModes, 0, MF_BYPOSITION))
            break;
    }
    HMENU hMenu = GetSubmenuByID(m_hMenu, FCIDM_MENU_VIEW);
    if (hMenu)
    {
        hMenu = GetSubmenuByID(hMenu, FCIDM_SHVIEW_ARRANGE);
        for (UINT i = DVIDM_ARRANGESORT_FIRST; i <= DVIDM_ARRANGESORT_LAST && hMenu; ++i)
        {
            RemoveMenu(hMenu, i, MF_BYCOMMAND);
        }
        if (hMenu)
        {
            RemoveMenu(hMenu, DVIDM_SORTDIR_ASCENDING, MF_BYCOMMAND);
            RemoveMenu(hMenu, DVIDM_SORTDIR_DESCENDING, MF_BYCOMMAND);
        }
        if ((int) GetMenuItemID(hMenu, 0) <= 0)
            RemoveMenu(hMenu, 0, MF_BYPOSITION); // Separator
    }
    WCHAR buf[MAX_PATH];
    LVCOLUMN lvc;
    lvc.mask = LVCF_TEXT;
    lvc.pszText = buf;
    lvc.cchTextMax = _countof(buf);
    UINT sortOrder[DEFVIEW_ARRANGESORT_MAXENUM], sortCount = 0;
    GetColumnMenuOrder(sortOrder, &sortCount);
    for (UINT k = 0; k < sortCount; ++k)
    {
        UINT listCol = sortOrder[k];
        if (!ListView_GetColumn(m_ListView.m_hWnd, listCol, &lvc))
            continue;
        HRESULT foldCol = MapListColumnToFolderColumn(listCol);
        assert(SUCCEEDED(foldCol));
        DBG_UNREFERENCED_LOCAL_VARIABLE(foldCol);
        AppendMenuItem(m_hMenuArrangeModes, MF_STRING,
                       DVIDM_ARRANGESORT_FIRST + listCol, lvc.pszText, listCol);
    }

    ListView_RedrawItems(m_ListView.m_hWnd, 0, 0x7fffffff);
    m_ListView.InvalidateRect(NULL, TRUE);
}

/*************************************************************************
 * ShellView_ListViewCompareItems
 *
 * Compare Function for the Listview (FileOpen Dialog)
 *
 * PARAMS
 *     lParam1       [I] the first ItemIdList to compare with
 *     lParam2       [I] the second ItemIdList to compare with
 *     lpData        [I] The column ID for the header Ctrl to process
 *
 * RETURNS
 *     A negative value if the first item should precede the second,
 *     a positive value if the first item should follow the second,
 *     or zero if the two items are equivalent
 */
INT CALLBACK CDefView::ListViewCompareItems(LPARAM lParam1, LPARAM lParam2, LPARAM lpData)
{
    PCUIDLIST_RELATIVE pidl1 = reinterpret_cast<PCUIDLIST_RELATIVE>(lParam1);
    PCUIDLIST_RELATIVE pidl2 = reinterpret_cast<PCUIDLIST_RELATIVE>(lParam2);
    CDefView *pThis = reinterpret_cast<CDefView*>(lpData);

    if (IsPropColumn((UINT)pThis->m_sortInfo.FolderColumn))
        return pThis->ComparePropColumn(pidl1, pidl2); // applies the direction itself

    HRESULT hres = pThis->m_pSFParent->CompareIDs(pThis->m_sortInfo.FolderColumn, pidl1, pidl2);
    if (FAILED_UNEXPECTEDLY(hres))
        return 0;

    SHORT nDiff = HRESULT_CODE(hres);
    return nDiff * pThis->m_sortInfo.Direction;
}

BOOL CDefView::_Sort(int Col)
{
    HWND hHeader;
    HDITEM hColumn;
    int prevCol = m_sortInfo.ListColumn;
    m_sortInfo.bLoadedFromViewState = FALSE;

    // FIXME: Is this correct? Who sets this style?
    // And if it is set, should it also block sorting using the menu?
    // Any why should it block sorting when the view is loaded initially?
    if (m_ListView.GetWindowLongPtr(GWL_STYLE) & LVS_NOSORTHEADER)
        return TRUE;

    hHeader = ListView_GetHeader(m_ListView.m_hWnd);
    if (Col != -1)
    {
        if (Col >= Header_GetItemCount(hHeader))
        {
            ERR("Sort column out of range\n");
            return FALSE;
        }

        if (prevCol == Col)
            m_sortInfo.Direction *= -1;
        else
            m_sortInfo.Direction = 0;
        m_sortInfo.ListColumn = Col;
    }
    if (!m_sortInfo.Direction)
        m_sortInfo.Direction += 1;

    /* If the sorting column changed, remove the sorting style from the old column */
    if (prevCol != -1 && prevCol != m_sortInfo.ListColumn)
    {
        hColumn.mask = HDI_FORMAT;
        Header_GetItem(hHeader, prevCol, &hColumn);
        hColumn.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        Header_SetItem(hHeader, prevCol, &hColumn);
    }

    /* Set the sorting style on the new column */
    hColumn.mask = HDI_FORMAT;
    Header_GetItem(hHeader, m_sortInfo.ListColumn, &hColumn);
    hColumn.fmt &= ~(HDF_SORTDOWN | HDF_SORTUP);
    hColumn.fmt |= (m_sortInfo.Direction > 0 ?  HDF_SORTUP : HDF_SORTDOWN);
    Header_SetItem(hHeader, m_sortInfo.ListColumn, &hColumn);

    m_sortInfo.FolderColumn = MapListColumnToFolderColumn(m_sortInfo.ListColumn);
    ASSERT(m_sortInfo.Direction == 1 || m_sortInfo.Direction == -1);
    // A property column: read every item's value once (one property store each)
    // before the sort, instead of two stores per comparison
    BOOL propSort = IsPropColumn((UINT)m_sortInfo.FolderColumn) && BuildPropSortCache();
    BOOL sorted = m_ListView.SortItems(ListViewCompareItems, this);
    if (propSort)
        FreePropSortCache();
    return sorted;
}

static int __cdecl ComparePropSortItems(const void *a, const void *b)
{
    LPARAM pa = ((const DEFVIEW_PROPSORTITEM *)a)->Pidl, pb = ((const DEFVIEW_PROPSORTITEM *)b)->Pidl;
    return pa < pb ? -1 : pa > pb ? 1 : 0;
}

BOOL CDefView::BuildPropSortCache()
{
    const PROPERTYKEY *key = PropColumnKey((UINT)m_sortInfo.FolderColumn);
    int count = m_ListView.GetItemCount();
    FreePropSortCache();
    if (!key || count <= 0)
        return FALSE;
    m_PropSort = (DEFVIEW_PROPSORTITEM *)LocalAlloc(LPTR, count * sizeof(DEFVIEW_PROPSORTITEM));
    if (!m_PropSort)
        return FALSE;
    for (int i = 0; i < count; ++i)
    {
        DEFVIEW_PROPSORTITEM &item = m_PropSort[m_PropSortCount];
        PCUITEMID_CHILD pidl = _PidlByItem(i);
        if (!pidl)
            continue;
        item.Pidl = (LPARAM)pidl;
        PropVariantInit(&item.Value);
        SFGAOF attrs = SFGAO_FOLDER;
        item.Folder = SUCCEEDED(m_pSFParent->GetAttributesOf(1, &pidl, &attrs)) && (attrs & SFGAO_FOLDER);
        CComPtr<IPropertyStore> pStore;
        if (SUCCEEDED(GetItemPropertyStore(pidl, &pStore)))
            pStore->GetValue(*key, &item.Value);
        ++m_PropSortCount;
    }
    qsort(m_PropSort, m_PropSortCount, sizeof(DEFVIEW_PROPSORTITEM), ComparePropSortItems);
    return TRUE;
}

void CDefView::FreePropSortCache()
{
    for (UINT i = 0; i < m_PropSortCount; ++i)
        PropVariantClear(&m_PropSort[i].Value);
    LocalFree(m_PropSort);
    m_PropSort = NULL;
    m_PropSortCount = 0;
}

const DEFVIEW_PROPSORTITEM *CDefView::FindPropSortItem(PCUITEMID_CHILD pidl) const
{
    DEFVIEW_PROPSORTITEM probe = { (LPARAM)pidl };
    return (const DEFVIEW_PROPSORTITEM *)bsearch(&probe, m_PropSort, m_PropSortCount, sizeof(DEFVIEW_PROPSORTITEM), ComparePropSortItems);
}

/*************************************************************************
 * Group by: the folder items are put in real list view groups, ordered and
 * named like the Windows 11 Explorer does (letters for the name, time
 * buckets for the date, size classes, the text for any other column).
 */
enum GROUPKIND { GK_TEXT, GK_NAME, GK_DATE, GK_SIZE };

struct GROUPKEY
{
    UINT64 Rank;
    WCHAR Text[96];
};

static const GROUPKEY *g_GroupSortKeys; // for the qsort compare, the view runs on one thread

static int __cdecl CompareGroupKeys(const void *a, const void *b)
{
    const GROUPKEY &ka = g_GroupSortKeys[*(const UINT *)a], &kb = g_GroupSortKeys[*(const UINT *)b];
    if (ka.Rank != kb.Rank)
        return ka.Rank < kb.Rank ? -1 : 1;
    return lstrcmpiW(ka.Text, kb.Text);
}

static void LoadGroupText(UINT id, LPCWSTR fallback, LPWSTR buf, UINT cch)
{
    if (!LoadStringW(shell32_hInstance, id, buf, cch) || !buf[0])
        StringCchCopyW(buf, cch, fallback);
}

static void SetGroupKey(GROUPKEY &key, UINT64 rank, UINT id, LPCWSTR fallback)
{
    key.Rank = rank;
    LoadGroupText(id, fallback, key.Text, _countof(key.Text));
}

static UINT64 DayNumber(const FILETIME &ft)
{
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart / (864000000000ULL); // 100 ns units per day
}

int CDefView::_GetGroupKind(int listCol)
{
    HRESULT hr = MapListColumnToFolderColumn(listCol);
    SHCOLUMNID scid;
    if (m_pSF2Parent && SUCCEEDED(hr) && SUCCEEDED(m_pSF2Parent->MapColumnToSCID((UINT)hr, &scid)) &&
        scid.fmtid == FMTID_Storage)
    {
        switch (scid.pid)
        {
            case PID_STG_NAME: return GK_NAME;
            case PID_STG_SIZE: return GK_SIZE;
            case PID_STG_WRITETIME: return GK_DATE;
        }
    }
    return listCol == 0 ? GK_NAME : GK_TEXT;
}

void CDefView::_MakeGroupKey(GROUPKEY &key, int kind, int item, int listCol)
{
    PCUITEMID_CHILD pidl = _PidlByItem(item);
    WIN32_FIND_DATAW wfd = {};
    bool haveData = pidl && SUCCEEDED(SHGetDataFromIDListW(m_pSFParent, pidl, SHGDFIL_FINDDATA, &wfd, sizeof(wfd)));
    WCHAR text[MAX_PATH];

    if (kind == GK_NAME)
    {
        text[0] = UNICODE_NULL;
        ListView_GetItemText(m_ListView.m_hWnd, item, 0, text, _countof(text));
        WCHAR c = text[0];
        if (c >= L'0' && c <= L'9')
            SetGroupKey(key, 1, IDS_GROUP_NUMBERS, L"0-9");
        else if (IsCharAlphaW(c))
        {
            WCHAR up[2] = { c, 0 };
            CharUpperW(up);
            key.Rank = 100 + (UINT64)up[0];
            key.Text[0] = up[0];
            key.Text[1] = UNICODE_NULL;
        }
        else
            SetGroupKey(key, 0, IDS_GROUP_SYMBOLS, L"&");
        return;
    }
    if (kind == GK_DATE)
    {
        if (!haveData)
        {
            SetGroupKey(key, 0, IDS_GROUP_UNSPECIFIED, L"Unspecified");
            return;
        }
        SYSTEMTIME stNow, stThen;
        FILETIME ftLocal, ftNow;
        GetLocalTime(&stNow);
        SystemTimeToFileTime(&stNow, &ftNow);
        FileTimeToLocalFileTime(&wfd.ftLastWriteTime, &ftLocal);
        FileTimeToSystemTime(&ftLocal, &stThen);
        UINT64 today = DayNumber(ftNow), then = DayNumber(ftLocal);
        // Monday based week: 1 Jan 1601 was a Monday, so day / 7 counts whole weeks that start on a Monday
        UINT64 weekNow = today / 7, weekThen = then / 7;
        UINT rank, id;
        LPCWSTR fb;
        if (then >= today)                    { rank = 7; id = IDS_GROUP_TODAY;       fb = L"Today"; }
        else if (then + 1 == today)           { rank = 6; id = IDS_GROUP_YESTERDAY;   fb = L"Yesterday"; }
        else if (weekThen == weekNow)         { rank = 5; id = IDS_GROUP_THISWEEK;    fb = L"Earlier this week"; }
        else if (weekThen + 1 == weekNow)     { rank = 4; id = IDS_GROUP_LASTWEEK;    fb = L"Last week"; }
        else if (stThen.wYear == stNow.wYear && stThen.wMonth == stNow.wMonth)
                                              { rank = 3; id = IDS_GROUP_THISMONTH;   fb = L"Earlier this month"; }
        else if ((stThen.wYear == stNow.wYear && stThen.wMonth + 1 == stNow.wMonth) ||
                 (stThen.wYear + 1 == stNow.wYear && stThen.wMonth == 12 && stNow.wMonth == 1))
                                              { rank = 2; id = IDS_GROUP_LASTMONTH;   fb = L"Last month"; }
        else if (stThen.wYear == stNow.wYear) { rank = 1; id = IDS_GROUP_THISYEAR;    fb = L"Earlier this year"; }
        else                                  { rank = 0; id = IDS_GROUP_LONGAGO;     fb = L"A long time ago"; }
        SetGroupKey(key, rank, id, fb);
        return;
    }
    if (kind == GK_SIZE)
    {
        if (!haveData || (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        {
            SetGroupKey(key, 0, IDS_GROUP_UNSPECIFIED, L"Unspecified");
            return;
        }
        UINT64 size = ((UINT64)wfd.nFileSizeHigh << 32) | wfd.nFileSizeLow;
        if (size == 0)                      SetGroupKey(key, 1, IDS_GROUP_EMPTY, L"Empty");
        else if (size <= 10ULL * 1024)      SetGroupKey(key, 2, IDS_GROUP_TINY, L"Tiny (0 \x2013 10 KB)");
        else if (size <= 100ULL * 1024)     SetGroupKey(key, 3, IDS_GROUP_SMALL, L"Small (10 \x2013 100 KB)");
        else if (size <= 1024ULL * 1024)    SetGroupKey(key, 4, IDS_GROUP_MEDIUM, L"Medium (100 KB \x2013 1 MB)");
        else if (size <= 16ULL * 1024 * 1024)  SetGroupKey(key, 5, IDS_GROUP_LARGE, L"Large (1 \x2013 16 MB)");
        else if (size <= 128ULL * 1024 * 1024) SetGroupKey(key, 6, IDS_GROUP_HUGE, L"Huge (16 \x2013 128 MB)");
        else                                SetGroupKey(key, 7, IDS_GROUP_GIGANTIC, L"Gigantic (> 128 MB)");
        return;
    }
    text[0] = UNICODE_NULL;
    ListView_GetItemText(m_ListView.m_hWnd, item, listCol, text, _countof(text));
    key.Rank = 0;
    if (text[0])
        StringCchCopyW(key.Text, _countof(key.Text), text);
    else
        LoadGroupText(IDS_GROUP_UNSPECIFIED, L"Unspecified", key.Text, _countof(key.Text));
}

void CDefView::_ClearGroupCollapsed()
{
    if (!m_GroupCollapsed)
        return;
    for (int i = DPA_GetPtrCount(m_GroupCollapsed) - 1; i >= 0; --i)
        LocalFree(DPA_GetPtr(m_GroupCollapsed, i));
    DPA_DeleteAllPtrs(m_GroupCollapsed);
}

/* Fills the list view groups from the items and the grouping column */
void CDefView::ApplyGrouping()
{
    m_GroupPending = FALSE;
    if (!m_ListView.m_hWnd)
        return;
    KillTimer(DEFVIEW_GROUP_TIMER_ID);

    int listCol = -1;
    if (m_GroupFolderCol >= 0)
    {
        HRESULT hr = MapFolderColumnToListColumn(m_GroupFolderCol);
        if (SUCCEEDED(hr))
            listCol = (int)hr;
    }
    int count = m_ListView.GetItemCount();
    if (listCol < 0 || m_FolderSettings.ViewMode == FVM_LIST)
    {
        if (ListView_IsGroupViewEnabled(m_ListView.m_hWnd))
        {
            ListView_RemoveAllGroups(m_ListView.m_hWnd);
            ListView_EnableGroupView(m_ListView.m_hWnd, FALSE);
        }
        return;
    }

    // Remember which groups the user collapsed
    if (!m_GroupCollapsed)
        m_GroupCollapsed = DPA_Create(8);
    if (ListView_IsGroupViewEnabled(m_ListView.m_hWnd))
    {
        _ClearGroupCollapsed();
        for (UINT k = 0; k < m_GroupTextCount; ++k)
        {
            if (ListView_GetGroupState(m_ListView.m_hWnd, k, LVGS_COLLAPSED) & LVGS_COLLAPSED)
            {
                LPWSTR dup = StrDupW(m_GroupTexts[k].Text);
                if (dup && DPA_AppendPtr(m_GroupCollapsed, dup) < 0)
                    LocalFree(dup);
            }
        }
    }
    LocalFree(m_GroupTexts);
    m_GroupTexts = NULL;
    m_GroupTextCount = 0;

    int kind = _GetGroupKind(listCol);
    GROUPKEY *keys = count ? (GROUPKEY *)LocalAlloc(LPTR, sizeof(GROUPKEY) * (count)) : NULL;
    UINT *order = count ? (UINT *)LocalAlloc(LPTR, sizeof(UINT) * (count)) : NULL;
    UINT *groupOf = count ? (UINT *)LocalAlloc(LPTR, sizeof(UINT) * (count)) : NULL;
    if (count && (!keys || !order || !groupOf))
    {
        LocalFree(keys);
        LocalFree(order);
        LocalFree(groupOf);
        return;
    }

    for (int i = 0; i < count; ++i)
    {
        _MakeGroupKey(keys[i], kind, i, listCol);
        order[i] = i;
    }
    g_GroupSortKeys = keys;
    if (count)
        qsort(order, count, sizeof(UINT), CompareGroupKeys);

    // Unique keys in ascending order: groupOf[item] is the position in that list
    UINT unique = 0;
    for (int n = 0; n < count; ++n)
    {
        if (n > 0 && !CompareGroupKeys(&order[n - 1], &order[n]))
            groupOf[order[n]] = unique - 1;
        else
            groupOf[order[n]] = unique++;
    }
    UINT *firstOfGroup = unique ? (UINT *)LocalAlloc(LPTR, sizeof(UINT) * (unique)) : NULL;
    UINT *sizeOfGroup = unique ? (UINT *)LocalAlloc(LPTR, sizeof(UINT) * (unique)) : NULL;
    if (unique && (!firstOfGroup || !sizeOfGroup))
    {
        LocalFree(firstOfGroup);
        LocalFree(sizeOfGroup);
        LocalFree(keys);
        LocalFree(order);
        LocalFree(groupOf);
        return;
    }
    for (UINT g = 0; g < unique; ++g)
        sizeOfGroup[g] = 0;
    for (int n = 0; n < count; ++n)
    {
        UINT g = groupOf[order[n]];
        if (!sizeOfGroup[g])
            firstOfGroup[g] = order[n];
        ++sizeOfGroup[g];
    }

    m_GroupTexts = unique ? (GROUPTEXT *)LocalAlloc(LPTR, sizeof(GROUPTEXT) * (unique)) : NULL;
    m_GroupTextCount = m_GroupTexts ? unique : 0;

    SendMessage(m_ListView.m_hWnd, WM_SETREDRAW, FALSE, 0);
    ListView_RemoveAllGroups(m_ListView.m_hWnd);
    ListView_EnableGroupView(m_ListView.m_hWnd, TRUE);
    for (UINT pos = 0; pos < unique; ++pos)
    {
        // Descending shows the last group first; the ids stay the ascending position
        UINT g = m_GroupDir < 0 ? unique - 1 - pos : pos;
        const GROUPKEY &key = keys[firstOfGroup[g]];
        WCHAR header[128];
        StringCchCopyW(header, _countof(header), key.Text);
        if (m_GroupTexts)
            StringCchCopyW(m_GroupTexts[g].Text, _countof(m_GroupTexts[g].Text), key.Text);
        UINT state = LVGS_COLLAPSIBLE;
        for (int c = DPA_GetPtrCount(m_GroupCollapsed) - 1; c >= 0; --c)
        {
            if (!lstrcmpiW((LPCWSTR)DPA_GetPtr(m_GroupCollapsed, c), key.Text))
            {
                state |= LVGS_COLLAPSED;
                break;
            }
        }
        LVGROUP lvg = {};
        lvg.cbSize = sizeof(lvg);
        lvg.mask = LVGF_HEADER | LVGF_GROUPID | LVGF_STATE;
        lvg.pszHeader = header;
        lvg.iGroupId = (int)g;
        lvg.stateMask = LVGS_COLLAPSIBLE | LVGS_COLLAPSED;
        lvg.state = state;
        ListView_InsertGroup(m_ListView.m_hWnd, -1, &lvg);
    }
    for (int i = 0; i < count; ++i)
    {
        LVITEMW lvi = {};
        lvi.mask = LVIF_GROUPID;
        lvi.iItem = i;
        lvi.iGroupId = (int)groupOf[i];
        ListView_SetItem(m_ListView.m_hWnd, &lvi);
    }
    SendMessage(m_ListView.m_hWnd, WM_SETREDRAW, TRUE, 0);
    m_ListView.InvalidateRect(NULL, TRUE);

    LocalFree(firstOfGroup);
    LocalFree(sizeOfGroup);
    LocalFree(keys);
    LocalFree(order);
    LocalFree(groupOf);
}

void CDefView::ScheduleGrouping()
{
    if (m_GroupFolderCol < 0 || m_GroupPending || !m_ListView.m_hWnd)
        return;
    m_GroupPending = TRUE;
    if (!SetTimer(DEFVIEW_GROUP_TIMER_ID, DEFVIEW_GROUP_DELAY_MS))
        m_GroupPending = FALSE;
}

/* The list column to group by, or -1 to show no groups */
void CDefView::SetGroupColumn(int listCol, INT8 dir)
{
    int folderCol = -1;
    if (listCol >= 0)
    {
        HRESULT hr = MapListColumnToFolderColumn(listCol);
        if (FAILED(hr))
            return;
        folderCol = (int)hr;
    }
    if (folderCol != m_GroupFolderCol)
        _ClearGroupCollapsed();
    m_GroupFolderCol = folderCol;
    if (dir)
        m_GroupDir = dir;
    ApplyGrouping();
}

void CDefView::FillGroupByMenu(HMENU hmenu)
{
    while (RemoveMenu(hmenu, 0, MF_BYPOSITION))
        ;
    WCHAR buf[MAX_PATH], text[80];
    LVCOLUMN lvc;
    lvc.mask = LVCF_TEXT;
    lvc.pszText = buf;
    lvc.cchTextMax = _countof(buf);
    UINT current = DVIDM_GROUPBY_NONE;
    int curListCol = -1;
    if (m_GroupFolderCol >= 0)
    {
        HRESULT hr = MapFolderColumnToListColumn(m_GroupFolderCol);
        if (SUCCEEDED(hr))
            curListCol = (int)hr;
    }
    UINT order[DEFVIEW_ARRANGESORT_MAXENUM], n = 0;
    GetColumnMenuOrder(order, &n);
    for (UINT k = 0; k < n; ++k)
    {
        UINT listCol = order[k];
        if (!ListView_GetColumn(m_ListView.m_hWnd, listCol, &lvc))
            continue;
        AppendMenuItem(hmenu, MF_STRING, DVIDM_GROUPBY_FIRST + listCol, lvc.pszText, listCol);
        if ((int)listCol == curListCol)
            current = DVIDM_GROUPBY_FIRST + listCol;
    }
    if (curListCol >= 0)
    {
        LoadGroupText(IDS_GROUP_NONE, L"(None)", text, _countof(text));
        AppendMenuItem(hmenu, MF_STRING, DVIDM_GROUPBY_NONE, text);
    }
    AppendMenu(hmenu, MF_SEPARATOR, 0, NULL);
    LoadGroupText(IDS_SORT_ASCENDING, L"&Ascending", text, _countof(text));
    AppendMenuItem(hmenu, MF_STRING, DVIDM_GROUPBY_ASCENDING, text);
    LoadGroupText(IDS_SORT_DESCENDING, L"&Descending", text, _countof(text));
    AppendMenuItem(hmenu, MF_STRING, DVIDM_GROUPBY_DESCENDING, text);
    if (curListCol < 0)
    {
        EnableMenuItem(hmenu, DVIDM_GROUPBY_ASCENDING, MF_BYCOMMAND | MF_GRAYED);
        EnableMenuItem(hmenu, DVIDM_GROUPBY_DESCENDING, MF_BYCOMMAND | MF_GRAYED);
    }
    AppendMenu(hmenu, MF_SEPARATOR, 0, NULL);
    LoadGroupText(IDS_CHOOSEDETAILS_MORE, L"More...", text, _countof(text));
    AppendMenuItem(hmenu, MF_STRING, DVIDM_GROUPBY_MORE, text);
    CheckMenuRadioItem(hmenu, DVIDM_GROUPBY_FIRST, DVIDM_GROUPBY_NONE, current, MF_BYCOMMAND);
    CheckMenuRadioItem(hmenu, DVIDM_GROUPBY_ASCENDING, DVIDM_GROUPBY_DESCENDING,
                       m_GroupDir < 0 ? DVIDM_GROUPBY_DESCENDING : DVIDM_GROUPBY_ASCENDING, MF_BYCOMMAND);
}

/* The columns the Sort by and Group by menus offer, the Explorer ones first:
   Name, Date modified, Type, Size (the order of the Windows 11 menus) */
void CDefView::GetColumnMenuOrder(UINT *order, UINT *pcount)
{
    UINT n = 0, cols = 0;
    LVCOLUMN lvc;
    lvc.mask = LVCF_WIDTH;
    while (cols < DEFVIEW_ARRANGESORT_MAXENUM && ListView_GetColumn(m_ListView.m_hWnd, cols, &lvc))
        ++cols;
    bool used[DEFVIEW_ARRANGESORT_MAXENUM] = {};
    static const DWORD wanted[] = { PID_STG_NAME, PID_STG_WRITETIME, PID_STG_STORAGETYPE, PID_STG_SIZE };
    for (UINT w = 0; w < _countof(wanted); ++w)
    {
        for (UINT c = 0; c < cols; ++c)
        {
            HRESULT hr = MapListColumnToFolderColumn(c);
            SHCOLUMNID scid;
            if (!used[c] && m_pSF2Parent && SUCCEEDED(hr) && SUCCEEDED(m_pSF2Parent->MapColumnToSCID((UINT)hr, &scid)) &&
                scid.fmtid == FMTID_Storage && scid.pid == wanted[w])
            {
                used[c] = true;
                order[n++] = c;
                break;
            }
        }
    }
    for (UINT c = 0; c < cols; ++c)
    {
        if (!used[c])
            order[n++] = c;
    }
    *pcount = n;
}

SFGAOF CDefView::GetItemAttributes(PCUITEMID_CHILD pidl, UINT Query)
{
    SFGAOF Attr = (SFGAOF)Query;
    return SUCCEEDED(m_pSFParent->GetAttributesOf(1, &pidl, &Attr)) ? (Attr & Query) : 0;
}

SFGAOF CDefView::GetItemAttributes(int i, UINT Query)
{
    PCUITEMID_CHILD pItem = _PidlByItem(i);
    return pItem ? GetItemAttributes(pItem, Query) : 0;
}

PCUITEMID_CHILD CDefView::_PidlByItem(int i)
{
    if (!m_ListView)
        return nullptr;
    return reinterpret_cast<PCUITEMID_CHILD>(m_ListView.GetItemData(i));
}

PCUITEMID_CHILD CDefView::_PidlByItem(LVITEM& lvItem)
{
    if (!m_ListView)
        return nullptr;
    return reinterpret_cast<PCUITEMID_CHILD>(lvItem.lParam);
}

int CDefView::LV_FindItemByPidl(PCUITEMID_CHILD pidl)
{
    ASSERT(m_ListView && m_pSFParent);

    int cItems = m_ListView.GetItemCount();
    LPARAM lParam = m_pSF2Parent ? SHCIDS_CANONICALONLY : 0;
    for (int i = 0; i < cItems; i++)
    {
        PCUITEMID_CHILD currentpidl = _PidlByItem(i);
        HRESULT hr = m_pSFParent->CompareIDs(lParam, pidl, currentpidl);
        if (SUCCEEDED(hr))
        {
            if (hr == S_EQUAL)
                return i;
        }
        else
        {
#if DBG
            for (i = 0; pidl && i < cItems; i++)
            {
                currentpidl = _PidlByItem(i);
                if (currentpidl && currentpidl->mkid.cb == pidl->mkid.cb && !memcmp(currentpidl, pidl, pidl->mkid.cb))
                    DbgPrint("Matched item #%d, broken CompareIDs?\n", i);
            }
#endif
            break;
        }
    }
    return -1;
}

int CDefView::LV_AddItem(PCUITEMID_CHILD pidl, HRESULT *Result, PITEMID_CHILD *InsertedPidl)
{
    WCHAR text[MAX_PATH];
    LVITEMW lvItem;

    TRACE("(%p)(pidl=%p)\n", this, pidl);

    ASSERT(m_ListView);

    HRESULT hr;
    if (InsertedPidl)
        *InsertedPidl = NULL;
    if (!Result)
        Result = &hr;
    *Result = E_INVALIDARG;
    if (!pidl)
        return -1;
    ULONG Generation = m_FillListGeneration;
    *Result = _DoFolderViewCB(SFVM_ADDINGOBJECT, 0, (LPARAM)pidl);
    if (*Result == S_FALSE)
        return -1;
    *Result = E_OUTOFMEMORY;

    lvItem.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
    lvItem.iItem = m_ListView.GetItemCount();             // add item to lists end
    lvItem.iSubItem = 0;
    lvItem.lParam = reinterpret_cast<LPARAM>(ILClone(pidl)); // set item's data
    if (!lvItem.lParam)
        return -1;
    lvItem.pszText = LPSTR_TEXTCALLBACKW;                 // get text on a callback basis
    /* List mode measures every callback label before its first paint. Resolve
       labels while the enumeration is already split into bounded batches. */
    if (m_FolderSettings.ViewMode == FVM_LIST)
    {
        SHELLDETAILS details;

        if (SUCCEEDED(GetDetailsByListColumn(pidl, 0, details)) &&
            SUCCEEDED(StrRetToBufW(&details.str, pidl, text, _countof(text))))
        {
            lvItem.pszText = text;
        }
    }
    /* Class icons are resolved here, inside the bounded enumeration batches; a per-instance
       icon (exe, dll) is only extracted when its item is painted, like the thumbnails. */
    {
        BOOL pending = FALSE;
        lvItem.iImage = m_pEnumIDList ? SHELL_MapPIDLToImageIndexAsync(m_pSFParent, pidl, &pending)
                                      : SHMapPIDLToSystemImageListIndex(m_pSFParent, pidl, 0);
        if (pending)
            lvItem.iImage = I_IMAGECALLBACK; // extracted on first paint by LVN_GETDISPINFO
        else
            EnsureViewIcon(lvItem.iImage);
    }
    lvItem.stateMask = LVIS_CUT;
    if (m_HasCutItems)
    {
        lvItem.mask |= LVIF_STATE;
        lvItem.state = GetItemAttributes(pidl, SFGAO_HIDDEN | SFGAO_GHOSTED) ? LVIS_CUT : 0;
    }

    if (m_cTileColumns < 0)
        InitTileColumns();
    if (m_cTileColumns > 0)
    {
        lvItem.mask |= LVIF_COLUMNS;
        lvItem.cColumns = m_cTileColumns;
        lvItem.puColumns = m_TileColumns;
    }

    if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
    {
        ILFree(reinterpret_cast<PITEMID_CHILD>(lvItem.lParam));
        *Result = E_ABORT;
        return -1;
    }
    int nItem = m_ListView.InsertItem(&lvItem);
    *Result = nItem < 0 ? E_FAIL : S_OK;
    if (nItem >= 0 && InsertedPidl)
        *InsertedPidl = reinterpret_cast<PITEMID_CHILD>(lvItem.lParam);
    if (nItem < 0)
        ILFree(reinterpret_cast<PITEMID_CHILD>(lvItem.lParam)); // the list did not take it
    else if (m_ThumbSize && !m_pEnumIDList)
        RequestThumbnail(nItem); // added after the fill (FinishFillList asks for the others)
    return nItem;
}

BOOLEAN CDefView::LV_DeleteItem(PCUITEMID_CHILD pidl)
{
    int nIndex;

    TRACE("(%p)(pidl=%p)\n", this, pidl);

    ASSERT(m_ListView);

    nIndex = LV_FindItemByPidl(pidl);
    if (nIndex < 0)
        return FALSE;

    _DoFolderViewCB(SFVM_REMOVINGOBJECT, 0, (LPARAM)pidl);

    return m_ListView.DeleteItem(nIndex);
}

BOOLEAN CDefView::LV_RenameItem(PCUITEMID_CHILD pidlOld, PCUITEMID_CHILD pidlNew)
{
    int nItem;
    LVITEMW lvItem;

    TRACE("(%p)(pidlold=%p pidlnew=%p)\n", this, pidlOld, pidlNew);

    ASSERT(m_ListView);

    nItem = LV_FindItemByPidl(pidlOld);

    if (-1 != nItem)
    {
        lvItem.mask = LVIF_PARAM; // only the pidl
        lvItem.iItem = nItem;
        lvItem.iSubItem = 0;
        m_ListView.GetItem(&lvItem);

        // Store old pidl until new item is replaced
        LPVOID oldPidl = reinterpret_cast<LPVOID>(lvItem.lParam);

        lvItem.mask = LVIF_PARAM | LVIF_IMAGE | LVIF_TEXT;
        lvItem.iItem = nItem;
        lvItem.iSubItem = 0;
        lvItem.lParam = reinterpret_cast<LPARAM>(ILClone(pidlNew)); // set item's data
        lvItem.pszText = LPSTR_TEXTCALLBACKW;
        lvItem.iImage = SHMapPIDLToSystemImageListIndex(m_pSFParent, pidlNew, 0);
        EnsureViewIcon(lvItem.iImage);
        DropThumbnail(nItem, FALSE);
        m_ListView.SetItem(&lvItem);
        m_ListView.Update(nItem);
        if (m_ThumbSize && !m_pEnumIDList)
            RequestThumbnail(nItem);

        // Now that the new item is in place, we can safely release the old pidl
        SHFree(oldPidl);

        ScheduleGrouping();
        return TRUE; // FIXME: better handling
    }

    return FALSE;
}

BOOL CDefView::LV_UpdateItem(INT nItem, PCUITEMID_CHILD pidl)
{
    BOOL bResult = FALSE;
    LVITEMW lvItem;
    if (nItem >= 0)
    {
        _DoFolderViewCB(SFVM_UPDATINGOBJECT, nItem, (LPARAM)pidl);

        lvItem.mask = LVIF_IMAGE;
        lvItem.iItem = nItem;
        lvItem.iSubItem = 0;
        lvItem.iImage = SHMapPIDLToSystemImageListIndex(m_pSFParent, pidl, 0);
        lvItem.stateMask = LVIS_CUT;
        if (m_HasCutItems)
        {
            lvItem.mask |= LVIF_STATE;
            lvItem.state = GetItemAttributes(pidl, SFGAO_HIDDEN | SFGAO_GHOSTED) ? LVIS_CUT : 0;
        }
        EnsureViewIcon(lvItem.iImage);
        PCUITEMID_CHILD pidlOld = _PidlByItem(nItem);
        if (pidlOld && (lvItem.lParam = reinterpret_cast<LPARAM>(ILClone(pidl))) != NULL)
            lvItem.mask |= LVIF_PARAM;
        DropThumbnail(nItem, FALSE); // the content may have changed
        bResult = m_ListView.SetItem(&lvItem);
        if (bResult && lvItem.lParam && pidlOld)
            ILFree(const_cast<PUITEMID_CHILD>(pidlOld));
        for (UINT i = 0; m_ListView.SetItemText(nItem, i, LPSTR_TEXTCALLBACK); ++i) {} // Update all columns
        if (m_ThumbSize && !m_pEnumIDList)
            RequestThumbnail(nItem);
        ScheduleGrouping();
    }
    return bResult;
}

BOOL CDefView::LV_UpdateItem(PCUITEMID_CHILD pidl)
{
    TRACE("(%p)(pidl=%p)\n", this, pidl);
    ASSERT(m_ListView);
    INT nItem = LV_FindItemByPidl(pidl);
    return nItem >= 0 ? LV_UpdateItem(nItem, pidl) : FALSE;
}

void CDefView::LV_RefreshItem(INT iItem)
{
    ASSERT(m_ListView);

    LVITEMW lvItem = { LVIF_IMAGE };
    lvItem.iItem = iItem;
    lvItem.iImage = I_IMAGECALLBACK;
    m_ListView.SetItem(&lvItem);
    for (UINT iCol = 0; m_ListView.SetItemText(iItem, iCol, LPSTR_TEXTCALLBACK); ++iCol) {}
    m_ListView.Update(iItem);
}

void CDefView::LV_RefreshItems()
{
    ASSERT(m_ListView);

    InvalidateSizedViewIcons();
    for (INT iItem = -1;;)
    {
        iItem = ListView_GetNextItem(m_ListView, iItem, LVNI_ALL);
        if (iItem == -1)
            break;

        LV_RefreshItem(iItem);
    }
}

///
// - gets the objectlist from the shellfolder
// - sorts the list
// - fills the list into the view
void CDefView::RecordAddedDuringFill(PCUITEMID_CHILD pidl)
{
    if (!m_pEnumIDList)
        return;
    PITEMID_CHILD copy = ILClone(pidl);
    if (copy && !m_AddedDuringFill.Add(copy))
        ILFree(copy);
}

BOOL CDefView::IsAddedDuringFill(PCUITEMID_CHILD pidl)
{
    LPARAM lParam = m_pSF2Parent ? SHCIDS_CANONICALONLY : 0;
    for (int i = 0; i < m_AddedDuringFill.GetSize(); ++i)
    {
        if (m_pSFParent->CompareIDs(lParam, pidl, m_AddedDuringFill[i]) == S_EQUAL)
            return TRUE;
    }
    return FALSE;
}

void CDefView::ClearAddedDuringFill()
{
    for (int i = 0; i < m_AddedDuringFill.GetSize(); ++i)
        ILFree(m_AddedDuringFill[i]);
    m_AddedDuringFill.RemoveAll();
}

void CDefView::CancelFillList()
{
    if (++m_FillListGeneration == 0)
        ++m_FillListGeneration;
    if (m_hWnd)
    {
        KillTimer(DEFVIEW_FILL_TIMER_ID);
        KillTimer(DEFVIEW_FILL_RETRY_TIMER_ID);
    }
    m_FillListRetryPending = FALSE;
    m_pEnumIDList.Release();
    m_FillItems.Clear();
    ClearAddedDuringFill();
    if (m_FillListRedrawOff)
    {
        m_FillListRedrawOff = FALSE;
        if (m_ListView)
            m_ListView.SetRedraw(TRUE);
    }
}

void CDefView::FinishFillList()
{
    int sortCol = -1;

    if (!m_FillListIsRefresh && !m_sortInfo.bLoadedFromViewState)
    {
        m_sortInfo.Direction = 0;
        sortCol = 0;
        if (m_pSF2Parent)
        {
            ULONG folderSortCol = sortCol, dummy;
            HRESULT hr = m_pSF2Parent->GetDefaultColumn(NULL, &folderSortCol, &dummy);
            if (SUCCEEDED(hr))
                hr = MapFolderColumnToListColumn(folderSortCol);
            if (SUCCEEDED(hr))
                sortCol = (int)hr;
        }
    }
    _Sort(sortCol);
    ApplyGrouping();

    if (m_viewinfo_data.hbmBack)
    {
        ::DeleteObject(m_viewinfo_data.hbmBack);
        m_viewinfo_data.hbmBack = NULL;
    }

    m_viewinfo_data.cbSize = sizeof(m_viewinfo_data);
    _DoFolderViewCB(SFVM_GET_CUSTOMVIEWINFO, 0, (LPARAM)&m_viewinfo_data);

    RefreshExplorerContentAppearance();
    if (!(m_FolderSettings.fFlags & FWF_DESKTOP))
        m_ListView.InvalidateRect(NULL, TRUE);

    if (m_FillListIsRefresh)
        UpdateStatusbarLocation();
    UpdateStatusbar();

    _DoFolderViewCB(SFVM_LISTREFRESHED, 0, 0);

    ApplySavedItemPositions();
    if (IsDesktop())
        MoveItemsIntoView();
    ArrangeComputerView();
    if (m_ListView.GetItemCount() > 0 && m_ListView.GetNextItem(-1, LVNI_FOCUSED) < 0)
        m_ListView.SetItemState(0, LVIS_FOCUSED, LVIS_FOCUSED);
    /* The icons are up as placeholders: now ask for the thumbnails */
    m_ThumbSize = GetThumbnailSize();
    StartThumbnailRequests();
    FireFolderViewEvent(DISPID_FILELISTENUMDONE);
}

void CDefView::ClearSavedItemPositions()
{
    for (int i = 0; i < m_SavedItemPositions.GetSize(); ++i)
        ILFree(m_SavedItemPositions[i].pidl);
    m_SavedItemPositions.RemoveAll();
}

void CDefView::CaptureItemPositions()
{
    ClearSavedItemPositions();
    if (!m_ListView || GetAutoArrange() == S_OK || IsComputerTileView())
        return;
    if (m_FolderSettings.ViewMode != FVM_ICON && m_FolderSettings.ViewMode != FVM_SMALLICON &&
        m_FolderSettings.ViewMode != FVM_THUMBNAIL)
        return;

    for (int i = 0; i < m_ListView.GetItemCount(); ++i)
    {
        ITEM_POSITION position;
        PCUITEMID_CHILD pidl = _PidlByItem(i);
        if (!pidl || !m_ListView.GetItemPosition(i, &position.point))
            continue;
        position.pidl = ILClone(pidl);
        if (position.pidl && !m_SavedItemPositions.Add(position))
            ILFree(position.pidl);
    }
}

void CDefView::ApplySavedItemPositions()
{
    if (m_ListView && GetAutoArrange() == S_FALSE && !IsComputerTileView())
    {
        const INT nCount = m_ListView.GetItemCount();
        CComHeapPtr<BOOL> pbPlaced;
        if (nCount > 0)
            pbPlaced.AllocateBytes(nCount * sizeof(BOOL));
        if (pbPlaced)
            ZeroMemory(pbPlaced, nCount * sizeof(BOOL));

        for (int i = 0; i < m_SavedItemPositions.GetSize(); ++i)
        {
            int nItem = LV_FindItemByPidl(m_SavedItemPositions[i].pidl);
            if (nItem >= 0)
            {
                m_ListView.SetItemPosition(nItem, &m_SavedItemPositions[i].point);
                if (pbPlaced && nItem < nCount)
                    pbPlaced[nItem] = TRUE;
            }
        }

        if (pbPlaced && m_SavedItemPositions.GetSize() > 0)
        {
            for (INT i = 0; i < nCount; ++i)
            {
                if (!pbPlaced[i])
                    MoveItemToFreeSlot(i);
            }
        }
    }
    ClearSavedItemPositions();
}

void CDefView::MoveItemToFreeSlot(INT nItem)
{
    if (nItem < 0 || !m_ListView || GetAutoArrange() == S_OK || IsComputerTileView())
        return;
    if (m_FolderSettings.ViewMode != FVM_ICON && m_FolderSettings.ViewMode != FVM_SMALLICON &&
        m_FolderSettings.ViewMode != FVM_THUMBNAIL)
        return;

    const INT nCount = m_ListView.GetItemCount();
    RECT rcIcon, rcClient;
    POINT ptItem, ptOrigin;
    if (!ListView_GetItemRect(m_ListView, nItem, &rcIcon, LVIR_ICON) ||
        !ListView_GetItemPosition(m_ListView, nItem, &ptItem) ||
        !ListView_GetOrigin(m_ListView, &ptOrigin) ||
        !m_ListView.GetClientRect(&rcClient))
    {
        return;
    }

    const INT dx = rcIcon.left - ptItem.x, dy = rcIcon.top - ptItem.y;
    const INT cxIcon = rcIcon.right - rcIcon.left, cyIcon = rcIcon.bottom - rcIcon.top;
    auto IsFree = [&](POINT pt) -> BOOL
    {
        RECT rcSlot = { pt.x + dx, pt.y + dy, pt.x + dx + cxIcon, pt.y + dy + cyIcon };
        for (INT i = 0; i < nCount; ++i)
        {
            RECT rcOther, rcHit;
            if (i != nItem && ListView_GetItemRect(m_ListView, i, &rcOther, LVIR_ICON) &&
                IntersectRect(&rcHit, &rcSlot, &rcOther))
            {
                return FALSE;
            }
        }
        return TRUE;
    };

    if (IsFree(ptItem))
        return;

    RECT rcBounds;
    if (!ListView_GetItemRect(m_ListView, nItem, &rcBounds, LVIR_BOUNDS))
        return;
    const INT cx = rcBounds.right - rcBounds.left, cy = rcBounds.bottom - rcBounds.top;
    if (cx <= 0 || cy <= 0)
        return;

    const BOOL bAlignLeft = (m_ListView.GetStyle() & LVS_ALIGNMASK) == LVS_ALIGNLEFT;
    const INT nLines = max(1, bAlignLeft ? (INT)(rcClient.bottom / cy) : (INT)(rcClient.right / cx));
    for (INT nSlot = 0; nSlot <= nCount + nLines; ++nSlot)
    {
        const INT nMajor = nSlot / nLines, nMinor = nSlot % nLines;
        POINT pt;
        pt.x = (bAlignLeft ? nMajor : nMinor) * cx + (ptItem.x - rcBounds.left) - ptOrigin.x;
        pt.y = (bAlignLeft ? nMinor : nMajor) * cy + (ptItem.y - rcBounds.top) - ptOrigin.y;
        if (IsFree(pt))
        {
            m_ListView.SetItemPosition(nItem, &pt);
            return;
        }
    }
}

void CDefView::MoveItemsIntoView()
{
    if (!m_ListView || GetAutoArrange() == S_OK || IsComputerTileView())
        return;
    if (m_FolderSettings.ViewMode != FVM_ICON && m_FolderSettings.ViewMode != FVM_SMALLICON &&
        m_FolderSettings.ViewMode != FVM_THUMBNAIL)
        return;

    RECT rcClient;
    if (!m_ListView.GetClientRect(&rcClient) || IsRectEmpty(&rcClient))
        return;

    const INT nCount = m_ListView.GetItemCount();
    for (INT i = 0; i < nCount; ++i)
    {
        RECT rcItem;
        POINT pt;
        if (!ListView_GetItemRect(m_ListView, i, &rcItem, LVIR_BOUNDS) ||
            !ListView_GetItemPosition(m_ListView, i, &pt))
        {
            continue;
        }

        INT dx = 0, dy = 0;
        if (rcItem.right > rcClient.right)
            dx = rcClient.right - rcItem.right;
        if (rcItem.left + dx < rcClient.left)
            dx = rcClient.left - rcItem.left;
        if (rcItem.bottom > rcClient.bottom)
            dy = rcClient.bottom - rcItem.bottom;
        if (rcItem.top + dy < rcClient.top)
            dy = rcClient.top - rcItem.top;
        if (!dx && !dy)
            continue;

        if (_GetSnapToGrid() == S_OK)
        {
            const INT cx = rcItem.right - rcItem.left, cy = rcItem.bottom - rcItem.top;
            if (cx > 0 && cy > 0)
            {
                INT x = ((rcItem.left + dx + cx / 2) / cx) * cx;
                INT y = ((rcItem.top + dy + cy / 2) / cy) * cy;
                if (x + cx > rcClient.right)
                    x -= cx;
                if (y + cy > rcClient.bottom)
                    y -= cy;
                if (x >= rcClient.left && y >= rcClient.top)
                {
                    dx = x - rcItem.left;
                    dy = y - rcItem.top;
                }
            }
        }

        pt.x += dx;
        pt.y += dy;
        m_ListView.SetItemPosition(i, &pt);
        MoveItemToFreeSlot(i);
    }
}

HRESULT CDefView::LoadItemPositions(IStream *pStream)
{
    ClearSavedItemPositions();
    for (;;)
    {
        PIDLIST_RELATIVE pidl = NULL;
        HRESULT hr = ILLoadFromStream(pStream, &pidl);
        if (FAILED(hr))
            return hr;

        ITEM_POSITION position;
        ULONG read = 0;
        hr = pStream->Read(&position.point, sizeof(position.point), &read);
        if (!pidl)
        {
            if (FAILED(hr) || read != sizeof(position.point))
                return S_OK;
            continue;
        }
        if (FAILED(hr) || read != sizeof(position.point) || ILIsEmpty(pidl) || !ILIsSingle(pidl))
        {
            ILFree(pidl);
            ClearSavedItemPositions();
            return FAILED(hr) ? hr : HResultFromWin32(ERROR_INVALID_DATA);
        }
        position.pidl = static_cast<PITEMID_CHILD>(pidl);
        if (!m_SavedItemPositions.Add(position))
        {
            ILFree(pidl);
            return E_OUTOFMEMORY;
        }
    }
}

HRESULT CDefView::SaveItemPositions(IStream *pStream)
{
    HRESULT hr = S_OK;
    for (int i = 0; SUCCEEDED(hr) && i < m_ListView.GetItemCount(); ++i)
    {
        POINT point;
        PCUITEMID_CHILD pidl = _PidlByItem(i);
        if (!pidl || !m_ListView.GetItemPosition(i, &point))
            continue;
        hr = ILSaveToStream(pStream, pidl);
        if (SUCCEEDED(hr))
            hr = pStream->Write(&point, sizeof(point), NULL);
    }
    return hr;
}

void CDefView::FireFolderViewEvent(DISPID dispid)
{
    CComPtr<IConnectionPointContainer> pCPC;
    CComPtr<IConnectionPoint> pCP;
    CComPtr<IEnumConnections> pEnum;
    CONNECTDATA cd;

    if (!m_pShellFolderViewDual ||
        FAILED(m_pShellFolderViewDual->QueryInterface(IID_PPV_ARG(IConnectionPointContainer, &pCPC))) ||
        FAILED(pCPC->FindConnectionPoint(DIID_DShellFolderViewEvents, &pCP)) ||
        FAILED(pCP->EnumConnections(&pEnum)))
    {
        return;
    }

    while (pEnum->Next(1, &cd, NULL) == S_OK)
    {
        CComPtr<IDispatch> pDispatch;
        if (SUCCEEDED(cd.pUnk->QueryInterface(IID_PPV_ARG(IDispatch, &pDispatch))))
        {
            DISPPARAMS params = {};
            pDispatch->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params, NULL, NULL, NULL);
        }
        cd.pUnk->Release();
    }
}

HRESULT CDefView::CommitFillList(ULONG Generation)
{
    CDefViewFillItems Items;
    CComHeapPtr<DEFVIEW_FILL_ITEM> NewItems;
    if (m_FillItems.count && !NewItems.Allocate(m_FillItems.count))
        return E_OUTOFMEMORY;
    DEFVIEW_FILL_ORDER Order = {NewItems, 0};
    Items.Take(m_FillItems);
    m_FillListCommitting = TRUE;
    m_ListView.SetRedraw(FALSE);
    m_FillListRedrawOff = TRUE;
    HRESULT hr = S_OK;
    for (CDefViewFillItems::ITEM *item = Items.head; item; item = item->next)
    {
        HRESULT Result;
        PITEMID_CHILD InsertedPidl;
        LV_AddItem(item->pidl, &Result, &InsertedPidl);
        if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
        {
            hr = E_ABORT;
            break;
        }
        if (FAILED(Result))
        {
            hr = Result;
            break;
        }
        if (InsertedPidl)
        {
            NewItems[Order.count].pidl = reinterpret_cast<ULONG_PTR>(InsertedPidl);
            NewItems[Order.count].ordinal = Order.count;
            ++Order.count;
        }
    }
    if (!m_Destroyed && m_ListView && Generation == m_FillListGeneration)
    {
        if (Order.count)
            qsort(NewItems, Order.count, sizeof(*Order.items), CompareFillPidlPointers);
        if (SUCCEEDED(hr) && Order.count &&
            !ListView_SortItems(m_ListView.m_hWnd, CompareFillListItems, &Order))
            hr = E_FAIL;
        for (INT i = m_ListView.GetItemCount() - 1; i >= 0; --i)
        {
            BOOL Added = Order.Find(reinterpret_cast<LPARAM>(_PidlByItem(i))) != NULL;
            if (Added == FAILED(hr))
                m_ListView.DeleteItem(i);
            if (m_Destroyed || Generation != m_FillListGeneration)
            {
                hr = E_ABORT;
                break;
            }
        }
    }
    if (!m_Destroyed && m_ListView)
    {
        m_ListView.SetRedraw(TRUE);
        m_ListView.InvalidateRect(NULL, FALSE);
    }
    m_FillListRedrawOff = FALSE;
    m_FillListCommitting = FALSE;
    if (SUCCEEDED(hr))
    {
        ClearComputerTiles();
        ResetThumbnails();
    }
    return hr;
}

HRESULT CDefView::FailFillList(HRESULT Error, ULONG Generation)
{
    if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
        return E_ABORT;
    ERR("Folder enumeration failed: generation=%lu hr=%08lx retained=%d\n",
        Generation, Error, m_ListView.GetItemCount());
    CancelFillList();
    m_FillListRefreshPending = FALSE;
    Generation = m_FillListGeneration;
    UpdateStatusbar();
    if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
        return E_ABORT;
    if (Error == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return Error;
    if (!m_FillListRetryUsed)
    {
        m_FillListRetryUsed = TRUE;
        if (SetTimer(DEFVIEW_FILL_RETRY_TIMER_ID, 200))
        {
            m_FillListRetryPending = TRUE;
            return Error;
        }
    }
    Generation = m_FillListGeneration;
    m_FillListErrorDialog = TRUE;
    int Choice = ShellMessageBoxW(shell32_hInstance, m_hWnd,
        MAKEINTRESOURCEW(IDS_FOLDER_READ_ERROR), MAKEINTRESOURCEW(IDS_FILE_EXPLORER),
        MB_RETRYCANCEL | MB_ICONERROR);
    m_FillListErrorDialog = FALSE;
    m_FillListRefreshPending = FALSE;
    if (Choice == IDRETRY && !m_Destroyed && Generation == m_FillListGeneration)
        PostMessage(SHV_FILL_LIST, m_FillListIsRefresh, 0);
    return Error;
}

HRESULT CDefView::ContinueFillList(ULONG Generation)
{
    if (Generation != m_FillListGeneration || !m_pEnumIDList ||
        m_Destroyed || !m_ListView)
        return E_ABORT;
    if (m_FillListCommitting)
        return S_OK;
    CComPtr<IShellView> KeepAlive(this);
    CComPtr<IEnumIDList> Enumerator = m_pEnumIDList;
    if (ListView_GetEditControl(m_ListView.m_hWnd) &&
        SetTimer(DEFVIEW_FILL_TIMER_ID, USER_TIMER_MINIMUM))
        return S_OK;

    DWORD BatchStart = GetTickCount();
    ULONG BatchCount = 0;
    do
    {
        PITEMID_CHILD pidl = NULL;
        ULONG Fetched = 0;
        HRESULT hr = Enumerator->Next(1, &pidl, &Fetched);
        if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
        {
            if (SUCCEEDED(hr) && Fetched == 1)
                ILFree(pidl);
            return E_ABORT;
        }
        if (FAILED(hr))
            return FailFillList(hr, Generation);
        if (hr == S_FALSE && Fetched == 0)
        {
            hr = m_FillListPreserveItems ? CommitFillList(Generation) : S_OK;
            if (FAILED(hr))
                return FailFillList(hr, Generation);
            m_pEnumIDList.Release();
            ClearAddedDuringFill();
            FinishFillList();
            if (m_FillListRefreshPending && !m_Destroyed)
            {
                m_FillListRefreshPending = FALSE;
                PostMessage(SHV_FILL_LIST, TRUE, 0);
            }
            return S_OK;
        }
        if (hr != S_OK || Fetched != 1 || !pidl)
        {
            if (Fetched == 1)
                ILFree(pidl);
            return FailFillList(E_UNEXPECTED, Generation);
        }
        hr = IncludeObject(pidl);
        if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
        {
            ILFree(pidl);
            return E_ABORT;
        }
        if (hr == S_OK && m_FillListPreserveItems)
            hr = m_FillItems.Add(pidl);
        else
        {
            if (hr == S_OK && !(IsAddedDuringFill(pidl) && LV_FindItemByPidl(pidl) >= 0))
                LV_AddItem(pidl, &hr);
            ILFree(pidl);
            pidl = NULL;
        }
        if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
            return E_ABORT;
        if (FAILED(hr))
        {
            ILFree(pidl);
            return FailFillList(hr, Generation);
        }
        ++BatchCount;
    } while (BatchCount < DEFVIEW_ENUM_BATCH_ITEMS &&
             GetTickCount() - BatchStart < DEFVIEW_ENUM_BATCH_MS);

    if (!m_FillListPreserveItems && (ULONG)m_ListView.GetItemCount() <= BatchCount)
    {
        m_ListView.InvalidateRect(NULL, FALSE);
        m_ListView.UpdateWindow();
        if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
            return E_ABORT;
    }
    if (GetTickCount() - m_FillListLastYield >= DEFVIEW_FILL_YIELD_MS &&
        HIWORD(GetQueueStatus(QS_KEY | QS_MOUSEBUTTON | QS_PAINT)))
    {
        m_FillListLastYield = GetTickCount();
        if (SetTimer(DEFVIEW_FILL_TIMER_ID, USER_TIMER_MINIMUM))
            return S_OK;
    }
    if (!PostMessage(SHV_FILL_LIST, 0, Generation))
    {
        DWORD Error = GetLastError();
        return FailFillList(Error ? HRESULT_FROM_WIN32(Error) : E_FAIL, Generation);
    }
    return S_OK;
}

HRESULT CDefView::FillList(BOOL IsRefreshCommand, BOOL IsRetry)
{
    if (m_FillListCommitting || m_FillListErrorDialog)
    {
        m_FillListRefreshPending = TRUE;
        return E_PENDING;
    }
    CComPtr<IShellView> KeepAlive(this);
    CancelFillList();
    ULONG Generation = m_FillListGeneration;
    if (!IsRetry)
        m_FillListRetryUsed = FALSE;
    m_FillListRefreshPending = FALSE;
    m_FillListIsRefresh = IsRefreshCommand;
    m_FillListPreserveItems = m_ListView.GetItemCount() != 0;
    if (!m_FillListPreserveItems)
    {
        ClearComputerTiles();
        ResetThumbnails();
    }
    DropPropCache();
    if (IsComputerTileView())
        m_ComputerNeedsFinalArrange = true;
    CComPtr<IEnumIDList> Enumerator;
    DWORD dFlags = SHCONTF_NONFOLDERS |
        ((m_FolderSettings.fFlags & FWF_NOSUBFOLDERS) ? 0 : SHCONTF_FOLDERS);
    SHELLSTATE shellstate;
    SHGetSetSettings(&shellstate, SSF_SHOWALLOBJECTS | SSF_SHOWSUPERHIDDEN, FALSE);
    if (GetCommDlgViewFlags() & CDB2GVF_SHOWALLFILES)
        shellstate.fShowAllObjects = shellstate.fShowSuperHidden = TRUE;
    if (shellstate.fShowAllObjects)
    {
        dFlags |= SHCONTF_INCLUDEHIDDEN;
        m_ListView.SendMessageW(LVM_SETCALLBACKMASK, LVIS_CUT, 0);
    }
    if (shellstate.fShowSuperHidden)
    {
        dFlags |= SHCONTF_INCLUDESUPERHIDDEN;
        m_ListView.SendMessageW(LVM_SETCALLBACKMASK, LVIS_CUT, 0);
    }
    HRESULT hr = m_pSFParent->EnumObjects(m_hWnd, dFlags, &Enumerator);
    if (Generation != m_FillListGeneration || m_Destroyed || !m_ListView)
        return E_ABORT;
    if (hr == S_FALSE)
    {
        hr = CommitFillList(Generation);
        if (FAILED(hr))
            return FailFillList(hr, Generation);
        FinishFillList();
        return S_OK;
    }
    if (FAILED(hr))
        return FailFillList(hr, Generation);
    if (hr != S_OK || !Enumerator)
        return FailFillList(E_UNEXPECTED, Generation);
    m_pEnumIDList = Enumerator;
    if (!PostMessage(SHV_FILL_LIST, 0, Generation))
        return ContinueFillList(Generation);
    return S_OK;
}

LRESULT CDefView::OnFillList(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    UNREFERENCED_PARAMETER(uMsg);
    bHandled = TRUE;
    if (lParam != 0)
        ContinueFillList((ULONG)lParam);
    else
        FillList((BOOL)wParam);
    return 0;
}

LRESULT CDefView::OnTimer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (wParam == DEFVIEW_FILL_RETRY_TIMER_ID)
    {
        bHandled = TRUE;
        KillTimer(DEFVIEW_FILL_RETRY_TIMER_ID);
        if (m_FillListRetryPending && !m_pEnumIDList)
        {
            m_FillListRetryPending = FALSE;
            FillList(m_FillListIsRefresh, TRUE);
        }
        return 0;
    }
    if (wParam == DEFVIEW_THUMB_TIMER_ID)
    {
        bHandled = TRUE;
        PumpThumbnailQueue(DEFVIEW_THUMB_BATCH);
        return 0;
    }
    if (wParam == DEFVIEW_THUMB_SCAN_TIMER_ID)
    {
        bHandled = TRUE;
        KillTimer(DEFVIEW_THUMB_SCAN_TIMER_ID);
        m_ThumbScanPending = FALSE;
        if (m_ThumbSize && !m_pEnumIDList)
            StartThumbnailRequests();
        return 0;
    }
    if (wParam == DEFVIEW_GROUP_TIMER_ID)
    {
        bHandled = TRUE;
        KillTimer(DEFVIEW_GROUP_TIMER_ID);
        if (m_pEnumIDList)
            SetTimer(DEFVIEW_GROUP_TIMER_ID, DEFVIEW_GROUP_DELAY_MS); // still filling: the end of the fill regroups
        else
            ApplyGrouping();
        return 0;
    }
    if (wParam != DEFVIEW_FILL_TIMER_ID)
    {
        bHandled = FALSE;
        return 0;
    }
    bHandled = TRUE;
    KillTimer(DEFVIEW_FILL_TIMER_ID);
    ContinueFillList(m_FillListGeneration);
    return 0;
}

LRESULT CDefView::OnShowWindow(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (m_ListView.IsWindow())
        m_ListView.UpdateWindow();
    bHandled = FALSE;
    return 0;
}

LRESULT CDefView::OnGetDlgCode(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    return m_ListView.SendMessageW(uMsg, 0, 0);
}

LRESULT CDefView::OnDestroy(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (!m_Destroyed)
    {
        m_Destroyed = TRUE;
        if (m_ListViewOrigProc && m_ListView.m_hWnd)
        {
            ::SetWindowLongPtrW(m_ListView.m_hWnd, GWLP_WNDPROC, (LONG_PTR)m_ListViewOrigProc);
            RemovePropW(m_ListView.m_hWnd, L"CDefViewHost");
            m_ListViewOrigProc = NULL;
        }
        DestroySizedViewImageLists();
        ShutdownThumbnails();
        ClearExplorerContentBackdrop(true);
        CancelFillList();
        ClearComputerTiles();
        m_hWndTasks = NULL; // a child: destroyed with us
        RevokeDragDrop(m_hWnd);
        SHChangeNotifyDeregister(m_hNotify);
        m_hNotify = NULL;
        m_ClipboardChain.Unhook(m_hWnd);
        if (m_pFileMenu)
        {
            IUnknown_SetSite(m_pFileMenu, NULL);
            m_pFileMenu = NULL;
        }
        if (m_hMenu)
        {
            DestroyMenu(m_hMenu);
            m_hMenu = NULL;
        }
        SHFree(m_pidlParent);
        m_pidlParent = NULL;
    }
    bHandled = FALSE;
    return 0;
}

LRESULT CDefView::OnEraseBackground(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    /* redirect to parent */
    if (m_FolderSettings.fFlags & (FWF_DESKTOP | FWF_TRANSPARENT))
        return SendMessageW(GetParent(), WM_ERASEBKGND, wParam, lParam);

    bHandled = FALSE;
    return 0;
}

static VOID
DrawTileBitmap(HDC hDC, LPCRECT prc, HBITMAP hbm, INT nWidth, INT nHeight, INT dx, INT dy)
{
    INT x0 = prc->left, y0 = prc->top, x1 = prc->right, y1 = prc->bottom;
    x0 += dx;
    y0 += dy;

    HDC hMemDC = CreateCompatibleDC(hDC);
    HGDIOBJ hbmOld = SelectObject(hMemDC, hbm);

    for (INT y = y0; y < y1; y += nHeight)
    {
        for (INT x = x0; x < x1; x += nWidth)
        {
            BitBlt(hDC, x, y, nWidth, nHeight, hMemDC, 0, 0, SRCCOPY);
        }
    }

    SelectObject(hMemDC, hbmOld);
    DeleteDC(hMemDC);
}

LRESULT CDefView::OnPrintClient(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    HDC hDC = (HDC)wParam;

    RECT rc;
    ::GetClientRect(m_ListView, &rc);

    if (m_viewinfo_data.hbmBack)
    {
        BITMAP bm;
        if (::GetObject(m_viewinfo_data.hbmBack, sizeof(BITMAP), &bm))
        {
            INT dx = -(::GetScrollPos(m_ListView, SB_HORZ) % bm.bmWidth);
            INT dy = -(::GetScrollPos(m_ListView, SB_VERT) % bm.bmHeight);
            DrawTileBitmap(hDC, &rc, m_viewinfo_data.hbmBack, bm.bmWidth, bm.bmHeight, dx, dy);
        }
    }
    else
    {
        SHFillRectClr(hDC, &rc, ComputerViewBackgroundColor());
    }

    bHandled = TRUE;

    return TRUE;
}

LRESULT CDefView::OnSysColorChange(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    /* Update desktop labels color */
    RefreshExplorerContentAppearance();

    /* Forward WM_SYSCOLORCHANGE to common controls */
    return m_ListView.SendMessageW(uMsg, 0, 0);
}

LRESULT CDefView::OnGetShellBrowser(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    return reinterpret_cast<LRESULT>(m_pShellBrowser.p);
}

LRESULT CDefView::OnNCCreate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    this->AddRef();
    bHandled = FALSE;
    return 0;
}

VOID CDefView::OnFinalMessage(HWND)
{
    this->Release();
}

LRESULT CDefView::OnCreate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    CComPtr<IDropTarget>     pdt;
    CComPtr<IPersistFolder2> ppf2;

    TRACE("%p\n", this);

    if (SUCCEEDED(QueryInterface(IID_PPV_ARG(IDropTarget, &pdt))))
    {
        if (FAILED(RegisterDragDrop(m_hWnd, pdt)))
            ERR("Error Registering DragDrop\n");
    }

    /* register for receiving notifications */
    m_pSFParent->QueryInterface(IID_PPV_ARG(IPersistFolder2, &ppf2));
    if (ppf2)
    {
        ppf2->GetCurFolder(&m_pidlParent);
    }

    if (CreateList())
    {
        if (InitList())
        {
            if (!PostMessage(SHV_FILL_LIST, FALSE, 0))
                FillList(FALSE);
        }
    }

    /* Folder links (Fonts...): only in an Explorer file window (SID_SCabinetFrame),
       not on the desktop or in file dialogs */
    CComPtr<IOleCommandTarget> pCabinet;
    if (!IsDesktop() &&
        SUCCEEDED(IUnknown_QueryService(m_pShellBrowser, SID_SCabinetFrame, IID_PPV_ARG(IOleCommandTarget, &pCabinet))))
    {
        m_hWndTasks = DefViewTasks_Create(m_hWnd, m_pSFParent, m_hWndParent, static_cast<IShellView *>(this));
    }

    RefreshExplorerContentAppearance();

    if (m_FolderSettings.fFlags & FWF_DESKTOP)
    {
        HWND hwndSB;
        m_pShellBrowser->GetWindow(&hwndSB);
        SetShellWindowEx(hwndSB, m_ListView);
    }

    // Set up change notification
    LPITEMIDLIST pidlTarget = NULL;
    LONG fEvents = 0;
    HRESULT hr = _DoFolderViewCB(SFVM_GETNOTIFY, (WPARAM)&pidlTarget, (LPARAM)&fEvents);
    if (FAILED(hr) || (!pidlTarget && !fEvents)) // FIXME: MSDN says both zero means no notifications
    {
        pidlTarget = m_pidlParent;
        fEvents = SHCNE_ALLEVENTS;
    }
    SHChangeNotifyEntry ntreg = {};
    hr = _DoFolderViewCB(SFVM_QUERYFSNOTIFY, 0, (LPARAM)&ntreg);
    if (FAILED(hr))
    {
        ntreg.fRecursive = FALSE;
        ntreg.pidl = pidlTarget;
    }
    m_hNotify = SHChangeNotifyRegister(m_hWnd,
                                       SHCNRF_InterruptLevel | SHCNRF_ShellLevel |
                                       SHCNRF_NewDelivery,
                                       fEvents, SHV_CHANGE_NOTIFY,
                                       1, &ntreg);

    m_hAccel = LoadAcceleratorsW(shell32_hInstance, MAKEINTRESOURCEW(IDA_SHELLVIEW));

    int bForceFullStatusBar = false;
    BOOL bIsFileSystem = SHGetAttributes(NULL, m_pidlParent, SFGAO_FILESYSTEM) & SFGAO_FILESYSTEM;
    m_SpecialFolder = bIsFileSystem ? -1 : 0x7f; // FS folder or "generic" CSIDL
    if (_ILIsDesktop(m_pidlParent))
    {
        m_SpecialFolder = CSIDL_DESKTOP;
    }
    else if (IsEqualPersistClassID(ppf2, CLSID_RecycleBin))
    {
        m_SpecialFolder = bForceFullStatusBar = CSIDL_BITBUCKET;
    }
    else if (bIsFileSystem)
    {
        CComHeapPtr<ITEMIDLIST> pidlNet(SHCloneSpecialIDList(NULL, CSIDL_NETWORK, FALSE));
        if (ILIsParent(pidlNet, m_pidlParent, FALSE) && ILGetSize(pidlNet) < ILGetSize(m_pidlParent))
            m_SpecialFolder = CSIDL_NETWORK;
    }
    m_isFullStatusBar = bIsFileSystem || bForceFullStatusBar;
    _ForceStatusBarResize(); // This handles changing StatusBar parts
    UpdateStatusbar();
    UpdateStatusbarLocation();

    return S_OK;
}

// #### Handling of the menus ####

HRESULT CDefView::FillFileMenu()
{
    HMENU hFileMenu = GetSubmenuByID(m_hMenu, FCIDM_MENU_FILE);
    if (!hFileMenu)
        return E_FAIL;

    /* Cleanup the items added previously */
    for (int i = GetMenuItemCount(hFileMenu) - 1; i >= 0; i--)
    {
        UINT id = GetMenuItemID(hFileMenu, i);
        if (id < FCIDM_BROWSERFIRST || id > FCIDM_BROWSERLAST)
            DeleteMenu(hFileMenu, i, MF_BYPOSITION);
    }

    // In case we still have this left over, clean it up
    if (m_pFileMenu)
    {
        IUnknown_SetSite(m_pFileMenu, NULL);
        m_pFileMenu.Release();
    }
    UINT selcount = m_ListView.GetSelectedCount();
    // Store context menu in m_pFileMenu and keep it to invoke the selected command later on
    HRESULT hr = GetItemObject(selcount ? SVGIO_SELECTION : SVGIO_BACKGROUND, IID_PPV_ARG(IContextMenu, &m_pFileMenu));
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;

    HMENU hmenu = CreatePopupMenu();
    if (!hmenu)
        return E_OUTOFMEMORY;

    UINT cmf = GetContextMenuFlags(m_pShellBrowser, GetSelectionAttributes(SFGAO_CANRENAME));
    hr = m_pFileMenu->QueryContextMenu(hmenu, 0, DVIDM_CONTEXTMENU_FIRST, DVIDM_CONTEXTMENU_LAST, cmf);
    if (FAILED_UNEXPECTEDLY(hr))
    {
        ::DestroyMenu(hmenu);
        return hr;
    }

    // TODO: filter or something
    if (!selcount)
    {
        DeleteMenu(hmenu, FCIDM_SHVIEW_VIEW, MF_BYCOMMAND);
        DeleteMenu(hmenu, FCIDM_SHVIEW_ARRANGE, MF_BYCOMMAND);
        DeleteMenu(hmenu, FCIDM_SHVIEW_REFRESH, MF_BYCOMMAND);
    }

    Shell_MergeMenus(hFileMenu, hmenu, 0, 0, 0xFFFF, MM_ADDSEPARATOR | MM_SUBMENUSHAVEIDS);
    ::DestroyMenu(hmenu);
    return S_OK;
}

HRESULT CDefView::FillEditMenu()
{
    HMENU hEditMenu = GetSubmenuByID(m_hMenu, FCIDM_MENU_EDIT);
    if (!hEditMenu)
        return E_FAIL;

    HMENU hmenuContents = ::LoadMenuW(shell32_hInstance, L"MENU_003");
    if (!hmenuContents)
        return E_FAIL;

    Shell_MergeMenus(hEditMenu, hmenuContents, 0, 0, 0xFFFF, 0);

    ::DestroyMenu(hmenuContents);

    return S_OK;
}

HRESULT CDefView::FillViewMenu()
{
    HMENU hViewMenu = GetSubmenuByID(m_hMenu, FCIDM_MENU_VIEW);
    if (!hViewMenu)
        return E_FAIL;

    if (!m_hMenuViewModes)
        m_hMenuViewModes = ::LoadMenuW(shell32_hInstance, L"MENU_001");
    if (!m_hMenuViewModes)
        return E_FAIL;

    if (!(m_FolderSettings.fFlags & FWF_DESKTOP))
        DefView_InsertGroupByMenu(m_hMenuViewModes);
    UINT i = SHMenuIndexFromID(hViewMenu, FCIDM_MENU_VIEW_SEP_OPTIONS);
    Shell_MergeMenus(hViewMenu, m_hMenuViewModes, i, 0, 0xFFFF, MM_ADDSEPARATOR | MM_DONTREMOVESEPS | MM_SUBMENUSHAVEIDS);

    return S_OK;
}

HRESULT CDefView::FillArrangeAsMenu(HMENU hmenuArrange)
{
    bool forceMerge = false;
    UINT currentSortId = DVIDM_ARRANGESORT_FIRST + m_sortInfo.ListColumn;

    // Make sure the column we currently sort by is in the menu
    RemoveMenu(m_hMenuArrangeModes, DVIDM_ARRANGESORT_LAST, MF_BYCOMMAND);
    if (m_sortInfo.ListColumn >= DEFVIEW_ARRANGESORT_MAXENUM)
    {
        C_ASSERT(DEFVIEW_ARRANGESORT_MAXENUM < DEFVIEW_ARRANGESORT_MAX);
        C_ASSERT(DVIDM_ARRANGESORT_FIRST + DEFVIEW_ARRANGESORT_MAXENUM == DVIDM_ARRANGESORT_LAST);
        WCHAR buf[MAX_PATH];
        LVCOLUMN lvc;
        buf[0] = UNICODE_NULL; // in case the column cannot be read
        lvc.mask = LVCF_TEXT;
        lvc.pszText = buf;
        lvc.cchTextMax = _countof(buf);
        currentSortId = DVIDM_ARRANGESORT_LAST;
        forceMerge = true;
        ListView_GetColumn(m_ListView.m_hWnd, m_sortInfo.ListColumn, &lvc);
        AppendMenuItem(m_hMenuArrangeModes, MF_STRING, currentSortId, lvc.pszText, m_sortInfo.ListColumn);
    }

    // Prepend the sort-by items unless they are aleady there (the desktop's
    // Sort by menu starts with a placeholder separator)
    UINT idFirst = GetMenuItemID(hmenuArrange, 0);
    if (idFirst == FCIDM_SHVIEW_AUTOARRANGE || idFirst == (UINT)-1 || forceMerge)
    {
        Shell_MergeMenus(hmenuArrange, m_hMenuArrangeModes, 0, 0, 0xFFFF, MM_ADDSEPARATOR);
        int last = GetMenuItemCount(hmenuArrange) - 1;
        MENUITEMINFOW mii = { sizeof(mii), MIIM_FTYPE };
        if (last > 0 && GetMenuItemInfoW(hmenuArrange, last, TRUE, &mii) && (mii.fType & MFT_SEPARATOR))
            DeleteMenu(hmenuArrange, last, MF_BYPOSITION);
    }

    CheckMenuRadioItem(hmenuArrange,
                       DVIDM_ARRANGESORT_FIRST, DVIDM_ARRANGESORT_LAST,
                       currentSortId, MF_BYCOMMAND);

    // Ascending and Descending go after the columns, like the Windows 11 Sort by menu
    if (GetMenuState(hmenuArrange, DVIDM_SORTDIR_ASCENDING, MF_BYCOMMAND) == (UINT)-1)
    {
        int posLast = -1;
        for (int p = 0, c = GetMenuItemCount(hmenuArrange); p < c; ++p)
        {
            UINT id = GetMenuItemID(hmenuArrange, p);
            if (id >= DVIDM_ARRANGESORT_FIRST && id <= DVIDM_ARRANGESORT_LAST)
                posLast = p;
        }
        if (posLast >= 0)
        {
            WCHAR text[64];
            MENUITEMINFOW sep = { sizeof(sep), MIIM_FTYPE };
            sep.fType = MFT_SEPARATOR;
            InsertMenuItemW(hmenuArrange, posLast + 1, TRUE, &sep);
            LoadGroupText(IDS_SORT_ASCENDING, L"&Ascending", text, _countof(text));
            MENUITEMINFOW mii = { sizeof(mii), MIIM_ID | MIIM_STRING | MIIM_FTYPE };
            mii.fType = MFT_STRING;
            mii.wID = DVIDM_SORTDIR_ASCENDING;
            mii.dwTypeData = text;
            InsertMenuItemW(hmenuArrange, posLast + 2, TRUE, &mii);
            LoadGroupText(IDS_SORT_DESCENDING, L"&Descending", text, _countof(text));
            mii.wID = DVIDM_SORTDIR_DESCENDING;
            mii.dwTypeData = text;
            InsertMenuItemW(hmenuArrange, posLast + 3, TRUE, &mii);
        }
    }
    // no leading, trailing or doubled separators
    for (int p = GetMenuItemCount(hmenuArrange) - 1; p >= 0; --p)
    {
        MENUITEMINFOW sepInfo = { sizeof(sepInfo), MIIM_FTYPE };
        if (!GetMenuItemInfoW(hmenuArrange, p, TRUE, &sepInfo) || !(sepInfo.fType & MFT_SEPARATOR))
            continue;
        bool prevSep = false;
        if (p > 0)
        {
            MENUITEMINFOW prevInfo = { sizeof(prevInfo), MIIM_FTYPE };
            prevSep = GetMenuItemInfoW(hmenuArrange, p - 1, TRUE, &prevInfo) && (prevInfo.fType & MFT_SEPARATOR);
        }
        if (p == 0 || p == GetMenuItemCount(hmenuArrange) - 1 || prevSep)
            DeleteMenu(hmenuArrange, p, MF_BYPOSITION);
    }
    CheckMenuRadioItem(hmenuArrange, DVIDM_SORTDIR_DESCENDING, DVIDM_SORTDIR_ASCENDING,
                       m_sortInfo.Direction < 0 ? DVIDM_SORTDIR_DESCENDING : DVIDM_SORTDIR_ASCENDING, MF_BYCOMMAND);

    CheckArrangeItems(hmenuArrange);
    return S_OK;
}

/* Auto arrange and Align to grid: in Arrange Icons By, or in the desktop View menu */
void CDefView::CheckArrangeItems(HMENU hmenu)
{
    if (m_FolderSettings.ViewMode == FVM_DETAILS || m_FolderSettings.ViewMode == FVM_LIST)
    {
        EnableMenuItem(hmenu, FCIDM_SHVIEW_AUTOARRANGE, MF_BYCOMMAND | MF_GRAYED);
        EnableMenuItem(hmenu, FCIDM_SHVIEW_ALIGNTOGRID, MF_BYCOMMAND | MF_GRAYED);
    }
    else
    {
        EnableMenuItem(hmenu, FCIDM_SHVIEW_AUTOARRANGE, MF_BYCOMMAND);
        EnableMenuItem(hmenu, FCIDM_SHVIEW_ALIGNTOGRID, MF_BYCOMMAND);

        if (GetAutoArrange() == S_OK)
            CheckMenuItem(hmenu, FCIDM_SHVIEW_AUTOARRANGE, MF_CHECKED);
        else
            CheckMenuItem(hmenu, FCIDM_SHVIEW_AUTOARRANGE, MF_UNCHECKED);

        if (_GetSnapToGrid() == S_OK)
            CheckMenuItem(hmenu, FCIDM_SHVIEW_ALIGNTOGRID, MF_CHECKED);
        else
            CheckMenuItem(hmenu, FCIDM_SHVIEW_ALIGNTOGRID, MF_UNCHECKED);
    }
}

/* Desktop View menu (Windows 11): Large 96, Medium 48, Small 32 px, arrange items, Show desktop icons */
void CDefView::CheckDesktopViewMenu(HMENU hmenuView)
{
    INT size = m_IconSize > 0 ? m_IconSize : GetSystemMetrics(SM_CXICON);
    UINT id = size >= 72 ? FCIDM_SHVIEW_DESKTOP_LARGEICONS :
              size >= 40 ? FCIDM_SHVIEW_DESKTOP_MEDIUMICONS : FCIDM_SHVIEW_DESKTOP_SMALLICONS;
    SHELLSTATE ss = {};

    CheckMenuRadioItem(hmenuView, FCIDM_SHVIEW_DESKTOP_LARGEICONS, FCIDM_SHVIEW_DESKTOP_SMALLICONS, id, MF_BYCOMMAND);
    CheckArrangeItems(hmenuView);
    SHGetSetSettings(&ss, SSF_HIDEICONS, FALSE);
    CheckMenuItem(hmenuView, FCIDM_SHVIEW_DESKTOP_SHOWICONS, ss.fHideIcons ? MF_UNCHECKED : MF_CHECKED);
}

HRESULT CDefView::CheckViewMode(HMENU hmenuView)
{
    if (m_FolderSettings.ViewMode >= FVM_FIRST && m_FolderSettings.ViewMode <= FVM_LAST)
    {
        UINT iItemFirst = FCIDM_SHVIEW_BIGICON;
        UINT iItemLast = iItemFirst + FVM_LAST - FVM_FIRST;
        UINT iItem = iItemFirst + m_FolderSettings.ViewMode - FVM_FIRST;
        CheckMenuRadioItem(hmenuView, iItemFirst, iItemLast, iItem, MF_BYCOMMAND);
    }

    return S_OK;
}

static CHOOSEDETAILS_ENTRY *AddDetailEntry(CHOOSEDETAILS_ENTRY **entries, UINT *count, UINT *capacity)
{
    if (*count == *capacity)
    {
        UINT cap = *capacity ? *capacity * 2 : 64;
        SIZE_T bytes = cap * sizeof(**entries);
        CHOOSEDETAILS_ENTRY *p = *entries ? (CHOOSEDETAILS_ENTRY *)LocalReAlloc(*entries, bytes, LMEM_MOVEABLE | LMEM_ZEROINIT)
                                          : (CHOOSEDETAILS_ENTRY *)LocalAlloc(LPTR, bytes);
        if (!p)
            return NULL;
        *entries = p;
        *capacity = cap;
    }
    return &(*entries)[(*count)++];
}

/* Choose Details: the shown columns in the view's order, the other columns the folder offers, then every
 * named viewable property the property system knows, shown through the item property store when
 * checked. OK rebuilds the columns and saves the view. */
HRESULT CDefView::ShowChooseDetails()
{
    CHOOSEDETAILS_ENTRY *entries = NULL;
    UINT count = 0, capacity = 0, listCols = 0;
    LVCOLUMN lvc;
    HRESULT hr;

    if (!m_ListView.m_hWnd)
        return E_UNEXPECTED;
    lvc.mask = LVCF_WIDTH;
    while (ListView_GetColumn(m_ListView.m_hWnd, listCols, &lvc))
        ++listCols;

    for (UINT pass = 0; pass < 2; ++pass)
    {
        for (UINT k = 0;; ++k)
        {
            UINT foldCol = k;
            WCHAR name[128];
            SHELLDETAILS sd;

            if (pass == 0)
            {
                if (k >= listCols)
                    break;
                HRESULT mapped = MapListColumnToFolderColumn(k);
                if (FAILED(mapped))
                    continue;
                foldCol = (UINT)mapped;
            }
            else if (SUCCEEDED(MapFolderColumnToListColumn(k)))
            {
                continue; // shown, listed in the first pass
            }
            sd.str.uType = !STRRET_WSTR;
            if (FAILED(GetDetailsByFolderColumn(NULL, foldCol, sd)) ||
                FAILED(StrRetToStrNW(name, _countof(name), &sd.str, NULL)))
            {
                if (pass == 0)
                    continue;
                break; // no more folder columns
            }
            if (pass == 1)
            {
                SHCOLSTATEF state = 0;
                if (m_pSF2Parent && SUCCEEDED(m_pSF2Parent->GetDefaultColumnState(foldCol, &state)) &&
                    (state & SHCOLSTATE_HIDDEN))
                    continue;
            }
            CHOOSEDETAILS_ENTRY *e = AddDetailEntry(&entries, &count, &capacity);
            if (!e)
            {
                LocalFree(entries);
                return E_OUTOFMEMORY;
            }
            lstrcpynW(e->Name, name, _countof(e->Name));
            e->FolderColumn = (int)foldCol;
            e->Shown = pass == 0;
            e->Width = 0;
            if (pass == 0 && ListView_GetColumn(m_ListView.m_hWnd, k, &lvc))
                e->Width = lvc.cx;
        }
    }

    CComPtr<IPropertyDescriptionList> pList;
    if (SUCCEEDED(PSEnumeratePropertyDescriptions(PDEF_VIEWABLE, IID_PPV_ARG(IPropertyDescriptionList, &pList))))
    {
        UINT n = 0;
        pList->GetCount(&n);
        for (UINT i = 0; i < n; ++i)
        {
            CComPtr<IPropertyDescription> pDesc;
            PROPERTYKEY key;
            LPWSTR name = NULL;

            if (FAILED(pList->GetAt(i, IID_PPV_ARG(IPropertyDescription, &pDesc))) || FAILED(pDesc->GetPropertyKey(&key)))
                continue;
            if (m_pSF2Parent && SUCCEEDED(SHELL_MapSCIDToColumn(m_pSF2Parent, reinterpret_cast<const SHCOLUMNID *>(&key))))
                continue; // a folder column, listed above
            int propCol = FindPropColumn(key);
            if (propCol >= 0 && SUCCEEDED(MapFolderColumnToListColumn((UINT)propCol)))
                continue; // a shown property column, listed in the first pass
            if (FAILED(pDesc->GetDisplayName(&name)) || !name)
                continue;
            if (*name)
            {
                CHOOSEDETAILS_ENTRY *e = AddDetailEntry(&entries, &count, &capacity);
                if (!e)
                {
                    CoTaskMemFree(name);
                    LocalFree(entries);
                    return E_OUTOFMEMORY;
                }
                lstrcpynW(e->Name, name, _countof(e->Name));
                e->FolderColumn = -1;
                e->HasKey = TRUE;
                e->Key = key;
                e->Shown = FALSE;
                e->Width = 0;
            }
            CoTaskMemFree(name);
        }
    }

    hr = SHELL_ChooseDetailsDialog(GetAncestor(m_hWnd, GA_ROOT), entries, count);
    if (hr == S_OK)
    {
        HRESULT sortFoldCol = MapListColumnToFolderColumn(m_sortInfo.ListColumn);
        SIZE_T *cols = (SIZE_T *)LocalAlloc(LPTR, (count + 1) * sizeof(*cols));
        UINT n = 0;

        if (cols)
        {
            for (UINT i = 0; i < count; ++i)
            {
                int foldCol = entries[i].FolderColumn;
                // Only a checked property becomes a column: the table (and the PropCols
                // stream) holds what the view shows, not every listed property
                if (foldCol < 0 && entries[i].HasKey && entries[i].Shown)
                    foldCol = FindOrAddPropColumn(entries[i].Key);
                if (entries[i].Shown && foldCol >= 0)
                    cols[n++] = MAKELONG(foldCol, min(entries[i].Width, 0xffffu));
            }
            if (n)
                LoadColumns(cols, n);
            LocalFree(cols);
        }
        // Keep sorting on the same folder column while it is shown, else by the first column
        HRESULT sortListCol = SUCCEEDED(sortFoldCol) ? MapFolderColumnToListColumn((UINT)sortFoldCol) : E_FAIL;
        m_sortInfo.ListColumn = SUCCEEDED(sortListCol) ? (int)sortListCol : 0;
        _Sort(-1); // the same column and direction, on the new column set
        SaveViewState();
    }
    LocalFree(entries);
    return hr;
}

const PROPERTYKEY *CDefView::PropColumnKey(UINT FoldCol)
{
    UINT index = FoldCol & ~PROPCOL_FLAG;
    if (!IsPropColumn(FoldCol) || !m_PropColumns || index >= (UINT)DPA_GetPtrCount(m_PropColumns))
        return NULL;
    return (const PROPERTYKEY *)DPA_GetPtr(m_PropColumns, index);
}

int CDefView::FindPropColumn(const PROPERTYKEY &Key)
{
    for (int i = 0, n = m_PropColumns ? DPA_GetPtrCount(m_PropColumns) : 0; i < n; ++i)
    {
        if (IsEqualPropertyKey(*(const PROPERTYKEY *)DPA_GetPtr(m_PropColumns, i), Key))
            return PROPCOL_FLAG | i;
    }
    return -1;
}

int CDefView::FindOrAddPropColumn(const PROPERTYKEY &Key)
{
    int found = FindPropColumn(Key);
    if (found >= 0)
        return found;
    if (!m_PropColumns || DPA_GetPtrCount(m_PropColumns) >= (int)PERSISTCOLUMNS::MAXCOUNT)
        return -1;
    PROPERTYKEY *copy = (PROPERTYKEY *)LocalAlloc(LPTR, sizeof(*copy));
    if (!copy)
        return -1;
    *copy = Key;
    int index = DPA_AppendPtr(m_PropColumns, copy);
    if (index < 0)
    {
        LocalFree(copy);
        return -1;
    }
    return PROPCOL_FLAG | index;
}

void CDefView::ClearPropColumns()
{
    for (int i = 0, n = m_PropColumns ? DPA_GetPtrCount(m_PropColumns) : 0; i < n; ++i)
        LocalFree(DPA_GetPtr(m_PropColumns, i));
    if (m_PropColumns)
        DPA_DeleteAllPtrs(m_PropColumns);
}

void CDefView::DropPropCache()
{
    m_PropCacheStore.Release();
    ILFree(m_PropCachePidl);
    m_PropCachePidl = NULL;
}

/* The item's property store, kept for the item asked for last: the view asks for every property
 * column of a row in a run, and creating the store reads the file and its property handler. */
HRESULT CDefView::GetItemPropertyStore(PCUITEMID_CHILD pidl, IPropertyStore **ppStore)
{
    *ppStore = NULL;
    if (!pidl || !m_pidlParent)
        return E_INVALIDARG;
    PIDLIST_ABSOLUTE pidlFull = ILCombine(m_pidlParent, pidl);
    if (!pidlFull)
        return E_OUTOFMEMORY;
    if (m_PropCachePidl && m_PropCacheStore && ILIsEqual(m_PropCachePidl, pidlFull))
    {
        ILFree(pidlFull);
        *ppStore = m_PropCacheStore;
        (*ppStore)->AddRef();
        return S_OK;
    }
    CComPtr<IShellItem2> pItem;
    CComPtr<IPropertyStore> pStore;
    HRESULT hr = SHCreateItemFromIDList(pidlFull, IID_PPV_ARG(IShellItem2, &pItem));
    if (SUCCEEDED(hr))
        hr = pItem->GetPropertyStore(GPS_BESTEFFORT, IID_PPV_ARG(IPropertyStore, &pStore));
    if (FAILED(hr))
    {
        ILFree(pidlFull);
        return hr;
    }
    DropPropCache();
    m_PropCachePidl = pidlFull;
    m_PropCacheStore = pStore;
    *ppStore = m_PropCacheStore;
    (*ppStore)->AddRef();
    return S_OK;
}

HRESULT CDefView::GetPropColumnDetails(PCUITEMID_CHILD pidl, UINT FoldCol, SHELLDETAILS &sd)
{
    const PROPERTYKEY *key = PropColumnKey(FoldCol);
    if (!key)
        return E_INVALIDARG;
    sd.fmt = LVCFMT_LEFT;
    sd.cxChar = 20;
    sd.str.uType = STRRET_WSTR;
    sd.str.pOleStr = NULL;
    if (!pidl)
    {
        // The column header: the property's display name and default width
        CComPtr<IPropertyDescription> pDesc;
        CComHeapPtr<WCHAR> name;
        HRESULT hr = PSGetPropertyDescription(*key, IID_PPV_ARG(IPropertyDescription, &pDesc));
        if (FAILED(hr))
            return hr;
        if (FAILED(hr = pDesc->GetDisplayName(&name)))
            return hr;
        UINT width = 0;
        VARTYPE vt = VT_EMPTY;
        if (SUCCEEDED(pDesc->GetDefaultColumnWidth(&width)) && width)
            sd.cxChar = (int)width;
        if (SUCCEEDED(pDesc->GetPropertyType(&vt)) &&
            (vt == VT_I2 || vt == VT_I4 || vt == VT_I8 || vt == VT_UI2 || vt == VT_UI4 || vt == VT_UI8 || vt == VT_R4 || vt == VT_R8))
            sd.fmt = LVCFMT_RIGHT;
        return SHStrDupW(name, &sd.str.pOleStr);
    }
    CComPtr<IPropertyStore> pStore;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    HRESULT hr = GetItemPropertyStore(pidl, &pStore);
    if (SUCCEEDED(hr))
        hr = pStore->GetValue(*key, &pv);
    if (SUCCEEDED(hr) && pv.vt != VT_EMPTY && pv.vt != VT_NULL)
    {
        CComHeapPtr<WCHAR> text;
        if (SUCCEEDED(PSFormatForDisplayAlloc(*key, pv, PDFF_DEFAULT, &text)))
        {
            PropVariantClear(&pv);
            return SHStrDupW(text, &sd.str.pOleStr);
        }
    }
    PropVariantClear(&pv);
    // No value: an empty cell, like Windows shows for an item without the property
    return SHStrDupW(L"", &sd.str.pOleStr);
}

/* Sort by a property column, from the values cached for this sort: folders before files with the
   direction (descending puts them last, as the built-in columns and Windows do), items without
   the property last whatever the direction, the direction between values. Without the cache (no
   store, no items) the order is left alone. */
int CDefView::ComparePropColumn(PCUITEMID_CHILD pidl1, PCUITEMID_CHILD pidl2)
{
    const DEFVIEW_PROPSORTITEM *a = FindPropSortItem(pidl1), *b = FindPropSortItem(pidl2);
    if (!a || !b)
        return 0;
    if (a->Folder != b->Folder)
        return (a->Folder ? -1 : 1) * m_sortInfo.Direction;
    BOOL emptyA = a->Value.vt == VT_EMPTY, emptyB = b->Value.vt == VT_EMPTY;
    if (emptyA || emptyB)
        return emptyA == emptyB ? 0 : emptyA ? 1 : -1;
    return PropVariantCompareEx(a->Value, b->Value, PVCU_DEFAULT, PVCF_DEFAULT) * m_sortInfo.Direction;
}

LRESULT CDefView::DoColumnContextMenu(LPARAM lParam)
{
    const UINT maxItems = 15; // Feels about right
    const UINT idMore = 0x1337;
    UINT idFirst = idMore + 1, idLast = idFirst;
    UINT foldColOfId[maxItems] = { 0 };
    UINT lastValidListCol = 0; // Keep track of where the new column should be inserted
    POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    HWND hWndHdr = ListView_GetHeader(m_ListView.m_hWnd);

    if (lParam == ~0)
    {
        RECT r;
        ::GetWindowRect(hWndHdr, &r);
        pt.x = r.left + ((r.right - r.left) / 2);
        pt.y = r.top + ((r.bottom - r.top) / 2);
    }

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu)
        return 0;

    for (UINT foldCol = 0;; ++foldCol)
    {
        WCHAR buf[MAX_PATH];
        SHELLDETAILS sd;
        sd.str.uType = !STRRET_WSTR;
        if (FAILED(GetDetailsByFolderColumn(NULL, foldCol, sd)))
            break;
        if (FAILED(StrRetToStrNW(buf, _countof(buf), &sd.str, NULL)))
            break;

        SHCOLSTATEF state = 0;
        if (!m_pSF2Parent || FAILED(m_pSF2Parent->GetDefaultColumnState(foldCol, &state)))
            state = 0;

        UINT mf = MF_STRING;
        HRESULT listCol = MapFolderColumnToListColumn(foldCol);

        if (foldCol == 0)
            mf |= MF_CHECKED | MF_GRAYED | MF_DISABLED; // Force column 0
        else if (state & (SHCOLSTATE_SECONDARYUI | SHCOLSTATE_HIDDEN))
            continue;
        else if (SUCCEEDED(listCol))
            mf |= MF_CHECKED;

        if (AppendMenuItem(hMenu, mf, idLast, buf, lastValidListCol + 1))
        {
            foldColOfId[idLast - idFirst] = foldCol; // ids are dense, folder columns may be skipped
            idLast++;
            if (SUCCEEDED(listCol))
                lastValidListCol = listCol;
        }

        if (idLast - idFirst == maxItems)
            break;
    }

    // The property columns the view shows, checked; the others are reached through More...
    const UINT idPropFirst = idMore - PERSISTCOLUMNS::MAXCOUNT;
    for (UINT i = 0, n = m_PropColumns ? DPA_GetPtrCount(m_PropColumns) : 0; i < n && i < PERSISTCOLUMNS::MAXCOUNT; ++i)
    {
        UINT propCol = PROPCOL_FLAG | i;
        WCHAR buf[MAX_PATH];
        SHELLDETAILS sd;
        sd.str.uType = !STRRET_WSTR;
        if (FAILED(MapFolderColumnToListColumn(propCol)) ||
            FAILED(GetDetailsByFolderColumn(NULL, propCol, sd)) ||
            FAILED(StrRetToStrNW(buf, _countof(buf), &sd.str, NULL)))
            continue;
        AppendMenuW(hMenu, MF_STRING | MF_CHECKED, idPropFirst + i, buf);
    }

    {
        // More... opens Choose Details with every column, like Windows
        WCHAR more[64];
        LoadGroupText(IDS_CHOOSEDETAILS_MORE, L"More...", more, _countof(more));
        InsertMenuW(hMenu, -1, MF_SEPARATOR, 0, NULL);
        InsertMenuW(hMenu, -1, MF_STRING, idMore, more);
    }

    // A cludge to force the cursor to update so we are not stuck with "size left/right" if
    // the right-click was on a column divider.
    ::PostMessage(m_ListView.m_hWnd, WM_SETCURSOR, (WPARAM) m_ListView.m_hWnd, HTCLIENT);

    // Note: Uses the header as the owner so CDefView::OnInitMenuPopup does not mess us up.
    UINT idCmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_RIGHTBUTTON,
                                pt.x, pt.y, 0, hWndHdr, NULL);
    if (idCmd == idMore)
    {
        ShowChooseDetails();
    }
    else if (idCmd >= idPropFirst && idCmd < idMore)
    {
        // A shown property column: unchecking hides it
        HRESULT listCol = MapFolderColumnToListColumn(PROPCOL_FLAG | (idCmd - idPropFirst));
        if (SUCCEEDED(listCol))
        {
            ListView_DeleteColumn(m_ListView.m_hWnd, listCol);
            ColumnListChanged();
        }
    }
    else if (idCmd >= idFirst && idCmd < idLast)
    {
        UINT foldCol = foldColOfId[idCmd - idFirst];
        HRESULT listCol = MapFolderColumnToListColumn(foldCol);
        if (SUCCEEDED(listCol))
        {
            ListView_DeleteColumn(m_ListView.m_hWnd, listCol);
        }
        else
        {
            listCol = (UINT) GetMenuItemDataById(hMenu, idCmd);
            LoadColumn(foldCol, listCol, TRUE);
        }
        ColumnListChanged();
    }
    DestroyMenu(hMenu);
    return 0;
}

/**********************************************************
*   ShellView_GetSelections()
*
* - fills the m_apidl list with the selected objects
*
* RETURNS
*  number of selected items
*/
UINT CDefView::GetSelections()
{
    UINT count = m_ListView.GetSelectedCount();
    if (count > m_cidl || !count || !m_apidl) // !count to free possibly large cache, !m_apidl to make sure m_apidl is a valid pointer
    {
        SHFree(m_apidl);
        m_apidl = static_cast<PCUITEMID_CHILD*>(SHAlloc(count * sizeof(PCUITEMID_CHILD)));
        if (!m_apidl)
        {
            m_cidl = 0;
            return 0;
        }
    }
    m_cidl = count;

    TRACE("-- Items selected =%u\n", m_cidl);

    ASSERT(m_ListView);

    UINT i = 0;
    int lvIndex = -1;
    while ((lvIndex = m_ListView.GetNextItem(lvIndex, LVNI_SELECTED)) > -1)
    {
        m_apidl[i] = _PidlByItem(lvIndex);
        i++;
        if (i == m_cidl)
             break;
        TRACE("-- selected Item found\n");
    }

    return m_cidl;
}

SFGAOF CDefView::GetSelectionAttributes(SFGAOF Query)
{
    if (!GetSelections())
        return 0;
    SFGAOF Attr = Query;
    return SUCCEEDED(m_pSFParent->GetAttributesOf(m_cidl, m_apidl, &Attr)) ? (Attr & Query) : 0;
}

HRESULT CDefView::InvokeContextMenuCommand(CComPtr<IContextMenu>& pCM, LPCSTR lpVerb, POINT* pt, bool TryMapVerb)
{
    CMINVOKECOMMANDINFOEX cmi;

    ZeroMemory(&cmi, sizeof(cmi));
    cmi.cbSize = sizeof(cmi);
    cmi.hwnd = m_hWnd;
    cmi.lpVerb = lpVerb;
    cmi.nShow = SW_SHOW;

    WCHAR szverbW[sizeof("properties")];
    static const WORD verbmap[] = { FCIDM_SHVIEW_DELETE, FCIDM_SHVIEW_RENAME,
                                    FCIDM_SHVIEW_PROPERTIES, FCIDM_SHVIEW_CREATELINK,
                                    FCIDM_SHVIEW_CUT, FCIDM_SHVIEW_COPY, FCIDM_SHVIEW_INSERT };
    for (SIZE_T i = 0; TryMapVerb && i < _countof(verbmap); ++i)
    {
        if (cmi.lpVerb != MAKEINTRESOURCEA(verbmap[i]))
            continue;
        if (PCSTR pszverbA = MapFcidmCmdToVerb((UINT_PTR)cmi.lpVerb))
        {
            // Map our internal commands to canonical verbs so non-shell32 menus can understand us
            SHAnsiToUnicode(pszverbA, szverbW, _countof(szverbW));
            cmi.lpVerb = pszverbA;
            cmi.lpVerbW = szverbW;
            break;
        }
    }

    if (GetKeyState(VK_SHIFT) < 0)
        cmi.fMask |= CMIC_MASK_SHIFT_DOWN;

    if (GetKeyState(VK_CONTROL) < 0)
        cmi.fMask |= CMIC_MASK_CONTROL_DOWN;

    if (pt)
    {
        cmi.fMask |= CMIC_MASK_PTINVOKE;
        cmi.ptInvoke = *pt;
    }

    WCHAR szDirW[MAX_PATH] = L"";
    CHAR szDirA[MAX_PATH];
    if (SUCCEEDED(_DoFolderViewCB(SFVM_GETCOMMANDDIR, _countof(szDirW), (LPARAM)szDirW)) &&
        *szDirW != UNICODE_NULL)
    {
        SHUnicodeToAnsi(szDirW, szDirA, _countof(szDirA));
        cmi.fMask |= CMIC_MASK_UNICODE;
        cmi.lpDirectory = szDirA;
        cmi.lpDirectoryW = szDirW;
    }

    HRESULT hr = pCM->InvokeCommand((LPCMINVOKECOMMANDINFO)&cmi);
    // Most of our callers will do this, but if they would forget (File menu!)
    IUnknown_SetSite(pCM, NULL);
    pCM.Release();

    if (FAILED_UNEXPECTEDLY(hr))
        return hr;

    return S_OK;
}

HRESULT CDefView::OpenSelectedItems(PCSTR pszVerb)
{
    HMENU hMenu;
    UINT uCommand;
    HRESULT hResult;

    ERR("OpenSelectedItems: %u selected, focused item %d\n", m_ListView.GetSelectedCount(), m_ListView.GetNextItem(-1, LVNI_FOCUSED));
    if (m_ListView.GetSelectedCount() == 0)
        return S_OK;

    hResult = OnDefaultCommand();
    if (hResult == S_OK)
        return hResult;

    hMenu = CreatePopupMenu();
    if (!hMenu)
        return E_FAIL;

    CComPtr<IContextMenu> pCM;
    hResult = GetItemObject(SVGIO_SELECTION, IID_PPV_ARG(IContextMenu, &pCM));
    MenuCleanup _(pCM, hMenu);
    if (FAILED_UNEXPECTEDLY(hResult))
        return hResult;

    UINT cmf = CMF_DEFAULTONLY | GetContextMenuFlags(m_pShellBrowser, 0);
    hResult = pCM->QueryContextMenu(hMenu, 0, DVIDM_CONTEXTMENU_FIRST, DVIDM_CONTEXTMENU_LAST, cmf);
    if (FAILED_UNEXPECTEDLY(hResult))
        return hResult;

    uCommand = GetMenuDefaultItem(hMenu, FALSE, 0);
    if (uCommand == (UINT)-1 && !pszVerb)
    {
        ERR("GetMenuDefaultItem returned -1\n");
        return E_FAIL;
    }
    if (!pszVerb)
        pszVerb = MAKEINTRESOURCEA(uCommand);
    ERR("OpenSelectedItems: default command id %u (%d items in the menu, verb %p)\n", uCommand, GetMenuItemCount(hMenu), pszVerb);

    InvokeContextMenuCommand(pCM, pszVerb, NULL);

    return hResult;
}

LRESULT CDefView::OnContextMenu(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    POINT pt = { pt.x = GET_X_LPARAM(lParam), pt.y = GET_Y_LPARAM(lParam) };
    UINT    uCommand;
    HRESULT hResult;

    ERR("OnContextMenu %p at %d,%d (%u selected)\n", this, pt.x, pt.y, m_ListView.GetSelectedCount());

    if (m_hContextMenu != NULL)
    {
        ERR("HACK: Aborting context menu in nested call\n");
        return 0;
    }

    HWND hWndHdr = ListView_GetHeader(m_ListView.m_hWnd);
    RECT r;
    if (::GetWindowRect(hWndHdr, &r) && PtInRect(&r, pt) && ::IsWindowVisible(hWndHdr))
    {
        return DoColumnContextMenu(lParam);
    }

    m_hContextMenu = CreatePopupMenu();
    if (!m_hContextMenu)
        return E_FAIL;

    if (lParam != ~0) // unless app key (menu key) was pressed
    {
        LV_HITTESTINFO hittest = { pt };
        ScreenToClient(&hittest.pt);
        m_ListView.HitTest(&hittest);

        // Right-Clicked item is selected? If selected, no selection change.
        // If not selected, then reset the selection and select the item.
        if ((hittest.flags & LVHT_ONITEM) &&
            m_ListView.GetItemState(hittest.iItem, LVIS_SELECTED) != LVIS_SELECTED)
        {
            SelectItem(hittest.iItem, SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE);
        }
    }

    UINT count = m_ListView.GetSelectedCount();
    // In case we still have this left over, clean it up
    hResult = GetItemObject(count ? SVGIO_SELECTION : SVGIO_BACKGROUND, IID_PPV_ARG(IContextMenu, &m_pCM));
    MenuCleanup _(m_pCM, m_hContextMenu);
    if (FAILED_UNEXPECTEDLY(hResult))
        return 0;

    UINT cmf = GetContextMenuFlags(m_pShellBrowser, GetSelectionAttributes(SFGAO_CANRENAME));
    // Use 1 as the first id we want. 0 means that user canceled the menu
    hResult = m_pCM->QueryContextMenu(m_hContextMenu, 0, CONTEXT_MENU_BASE_ID, DVIDM_CONTEXTMENU_LAST, cmf);
    if (FAILED_UNEXPECTEDLY(hResult))
        return 0;

    if (m_pCommDlgBrowser && !(GetCommDlgViewFlags() & CDB2GVF_NOSELECTVERB))
    {
        HMENU hMenuSource = LoadMenuW(_AtlBaseModule.GetResourceInstance(), MAKEINTRESOURCEW(IDM_DVSELECT));
        Shell_MergeMenus(m_hContextMenu, GetSubMenu(hMenuSource, 0), 0, DVIDM_COMMDLG_SELECT, 0xffff, MM_ADDSEPARATOR | MM_DONTREMOVESEPS);
        DestroyMenu(hMenuSource);
        SetMenuDefaultItem(m_hContextMenu, DVIDM_COMMDLG_SELECT, MF_BYCOMMAND);
        // TODO: ICommDlgBrowser2::GetDefaultMenuText == S_OK
    }

    // There is no position requested, so try to find one
    if (lParam == ~0)
    {
        HWND hFocus = ::GetFocus();
        int lvIndex = -1;

        if (hFocus == m_ListView.m_hWnd || m_ListView.IsChild(hFocus))
        {
            // Is there an item focused and selected?
            lvIndex = m_ListView.GetNextItem(-1, LVNI_SELECTED | LVNI_FOCUSED);
            // If not, find the first selected item
            if (lvIndex < 0)
                lvIndex = m_ListView.GetNextItem(-1, LVNI_SELECTED);
        }

        // We got something
        if (lvIndex > -1)
        {
            // Find the center of the icon
            RECT rc = { LVIR_ICON };
            m_ListView.SendMessage(LVM_GETITEMRECT, lvIndex, (LPARAM)&rc);
            pt.x = (rc.right + rc.left) / 2;
            pt.y = (rc.bottom + rc.top) / 2;
        }
        else
        {
            // We have to drop it somewhere
            pt.x = pt.y = 0;
        }

        m_ListView.ClientToScreen(&pt);
    }

    CComPtr<ICommDlgBrowser2> pcdb2;
    if (m_pCommDlgBrowser && SUCCEEDED(m_pCommDlgBrowser->QueryInterface(IID_PPV_ARG(ICommDlgBrowser2, &pcdb2))))
        pcdb2->Notify(static_cast<IShellView*>(this), CDB2N_CONTEXTMENU_START);

    // This runs the message loop, calling back to us with f.e. WM_INITPOPUP (hence why m_hContextMenu and m_pCM exist)
    uCommand = TrackPopupMenu(m_hContextMenu,
                              TPM_LEFTALIGN | TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_RIGHTBUTTON,
                              pt.x, pt.y, 0, m_hWnd, NULL);
    if (uCommand >= DVIDM_GROUPBY_MORE && uCommand <= DVIDM_ARRANGESORT_LAST)
    {
        SendMessage(WM_COMMAND, uCommand, 0);
    }
    else if (uCommand != 0 && !(uCommand == DVIDM_COMMDLG_SELECT && OnDefaultCommand() == S_OK))
    {
        InvokeContextMenuCommand(m_pCM, MAKEINTRESOURCEA(uCommand - CONTEXT_MENU_BASE_ID), &pt);
    }

    if (pcdb2)
        pcdb2->Notify(static_cast<IShellView*>(this), CDB2N_CONTEXTMENU_DONE);
    return 0;
}

LRESULT CDefView::OnExplorerCommand(UINT uCommand, BOOL bUseSelection)
{
    HRESULT hResult;
    HMENU hMenu = NULL;

    CComPtr<IContextMenu> pCM;
    hResult = GetItemObject(bUseSelection ? SVGIO_SELECTION : SVGIO_BACKGROUND, IID_PPV_ARG(IContextMenu, &pCM));
    if (FAILED_UNEXPECTEDLY(hResult))
        return 0;

    MenuCleanup _(pCM, hMenu);

    if ((uCommand != FCIDM_SHVIEW_DELETE) && (uCommand != FCIDM_SHVIEW_RENAME))
    {
        hMenu = CreatePopupMenu();
        if (!hMenu)
            return 0;

        hResult = pCM->QueryContextMenu(hMenu, 0, DVIDM_CONTEXTMENU_FIRST, DVIDM_CONTEXTMENU_LAST, CMF_NORMAL);
        if (FAILED_UNEXPECTEDLY(hResult))
            return 0;
    }

    if (bUseSelection)
    {
        // FIXME: we should cache this
        SFGAOF rfg = SFGAO_BROWSABLE | SFGAO_CANCOPY | SFGAO_CANLINK | SFGAO_CANMOVE | SFGAO_CANDELETE | SFGAO_CANRENAME | SFGAO_HASPROPSHEET | SFGAO_FILESYSTEM | SFGAO_FOLDER;
        hResult = m_pSFParent->GetAttributesOf(m_cidl, m_apidl, &rfg);
        if (FAILED_UNEXPECTEDLY(hResult))
            return 0;

        if (!(rfg & SFGAO_CANMOVE) && uCommand == FCIDM_SHVIEW_CUT)
            return 0;
        if (!(rfg & SFGAO_CANCOPY) && uCommand == FCIDM_SHVIEW_COPY)
            return 0;
        if (!(rfg & SFGAO_CANDELETE) && uCommand == FCIDM_SHVIEW_DELETE)
            return 0;
        if (!(rfg & SFGAO_CANRENAME) && uCommand == FCIDM_SHVIEW_RENAME)
            return 0;
        if (!(rfg & SFGAO_HASPROPSHEET) && uCommand == FCIDM_SHVIEW_PROPERTIES)
            return 0;
    }

    // FIXME: We should probably use the objects position?
    InvokeContextMenuCommand(pCM, MAKEINTRESOURCEA(uCommand), NULL, true);
    return 0;
}

// ##### message handling #####

LRESULT CDefView::OnSize(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    WORD wWidth, wHeight;

    wWidth  = LOWORD(lParam);
    wHeight = HIWORD(lParam);

    TRACE("%p width=%u height=%u\n", this, wWidth, wHeight);

    // WM_SIZE can come before WM_CREATE
    if (!m_ListView)
        return 0;

    /* Resize the ListView to fit our window, right of the task pane if there is one */
    int xList = DefViewTasks_Layout(m_hWndTasks, wWidth, wHeight);
    ::MoveWindow(m_ListView, xList, 0, wWidth - xList, wHeight, TRUE);
    if (!xList && m_hWndTasks && ::GetFocus() == m_hWndTasks) // the pane just hid
        m_ListView.SetFocus();
    if (IsDesktop())
        MoveItemsIntoView();
    ArrangeComputerView();

    _DoFolderViewCB(SFVM_SIZE, 0, 0);

    _ForceStatusBarResize();
    UpdateStatusbar();

    return 0;
}

// internal
void CDefView::_MergeMenus()
{
    if (!m_pShellBrowser)
        return;

    if (!m_hMenu)
    {
        OLEMENUGROUPWIDTHS omw = { { 0, 0, 0, 0, 0, 0 } };

        m_hMenu = CreateMenu();
        if (!m_hMenu)
            return;
        m_pShellBrowser->InsertMenusSB(m_hMenu, &omw);
    }

    FillEditMenu();
    FillViewMenu();

    QCMINFO qcm = { m_hMenu, 0, DVIDM_CLIENT_FIRST, DVIDM_CLIENT_LAST, NULL };
    m_idClientLast = DVIDM_CLIENT_FIRST;
    if (SUCCEEDED(_DoFolderViewCB(SFVM_MERGEMENU, 0, (LPARAM)&qcm)))
        m_idClientLast = min(qcm.idCmdFirst, (UINT)DVIDM_CLIENT_LAST + 1);

    m_pShellBrowser->SetMenuSB(m_hMenu, NULL, m_hWnd);
    m_bmenuBarInitialized = TRUE;
}

void CDefView::_UnmergeMenus()
{
    if (!m_hMenu)
        return;

    _DoFolderViewCB(SFVM_UNMERGEFROMMENU, 0, (LPARAM)m_hMenu);
    m_idClientLast = DVIDM_CLIENT_FIRST;

    if (m_pShellBrowser)
    {
        m_pShellBrowser->SetMenuSB(NULL, NULL, NULL);
        m_pShellBrowser->RemoveMenusSB(m_hMenu);
    }

    DestroyMenu(m_hMenu);
    m_hMenu = NULL;
    m_bmenuBarInitialized = FALSE;
}

void CDefView::OnDeactivate()
{
    TRACE("%p\n", this);

    if (m_uState != SVUIA_DEACTIVATE)
    {
        _UnmergeMenus();
        m_uState = SVUIA_DEACTIVATE;
    }
}

void CDefView::DoActivate(UINT uState)
{
    TRACE("%p uState=%x\n", this, uState);

    // don't do anything if the state isn't really changing
    if (m_uState == uState)
    {
        return;
    }

    if (uState == SVUIA_DEACTIVATE)
    {
        OnDeactivate();
    }
    else
    {
        if (!m_bmenuBarInitialized)
            _MergeMenus();

        if (SVUIA_ACTIVATE_FOCUS == uState)
        {
            m_ListView.SetFocus();
        }
    }

    m_uState = uState;
    TRACE("--\n");
}

void CDefView::_DoCopyToMoveToFolder(BOOL bCopy)
{
    if (GetSelections())
        CCopyMoveToMenu::DoCopyMoveToFolder(bCopy, m_hWnd, static_cast<IDropTarget*>(this),
                                            m_pSFParent, m_cidl, m_apidl);
}

LRESULT CDefView::OnActivate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    DoActivate(SVUIA_ACTIVATE_FOCUS);
    return 0;
}

LRESULT CDefView::OnSetFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    TRACE("%p\n", this);

    /* Tell the browser one of our windows has received the focus. This
    should always be done before merging menus (OnActivate merges the
    menus) if one of our windows has the focus.*/

    m_pShellBrowser->OnViewWindowActive(this);
    DoActivate(SVUIA_ACTIVATE_FOCUS);

    /* Set the focus to the listview */
    m_ListView.SetFocus();

    /* Notify the ICommDlgBrowser interface */
    OnStateChange(CDBOSC_SETFOCUS);

    return 0;
}

/* A task pane link has the focus: the view is still the active one (menus,
   accelerator routing), but the list view must not take the focus back */
LRESULT CDefView::OnTaskPaneFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (m_pShellBrowser)
        m_pShellBrowser->OnViewWindowActive(this);
    if (!m_bmenuBarInitialized)
        _MergeMenus();
    m_uState = SVUIA_ACTIVATE_FOCUS;
    return 0;
}

LRESULT CDefView::OnKillFocus(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    TRACE("(%p) stub\n", this);

    DoActivate(SVUIA_ACTIVATE_NOFOCUS);
    /* Notify the ICommDlgBrowser */
    OnStateChange(CDBOSC_KILLFOCUS);

    return 0;
}

// the CmdID's are the ones from the context menu
LRESULT CDefView::OnCommand(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (m_FillListCommitting)
        return 0;
    DWORD dwCmdID;
    DWORD dwCmd;
    HWND  hwndCmd;
    int   nCount;

    dwCmdID = GET_WM_COMMAND_ID(wParam, lParam);
    dwCmd = GET_WM_COMMAND_CMD(wParam, lParam);
    hwndCmd = GET_WM_COMMAND_HWND(wParam, lParam);

    TRACE("(%p)->(0x%08x 0x%08x %p) stub\n", this, dwCmdID, dwCmd, hwndCmd);

    if (dwCmdID >= DVIDM_CLIENT_FIRST && dwCmdID < m_idClientLast)
    {
        _DoFolderViewCB(SFVM_INVOKECOMMAND, dwCmdID - DVIDM_CLIENT_FIRST, 0);
        return 0;
    }

    if (dwCmdID >= DVIDM_ARRANGESORT_FIRST && dwCmdID <= DVIDM_ARRANGESORT_LAST)
    {
        UINT listCol = (UINT)GetMenuItemDataById(m_hMenuArrangeModes, dwCmdID);
        _Sort(listCol);
        return 0;
    }

    if (dwCmdID == DVIDM_SORTDIR_ASCENDING || dwCmdID == DVIDM_SORTDIR_DESCENDING)
    {
        m_sortInfo.Direction = dwCmdID == DVIDM_SORTDIR_ASCENDING ? 1 : -1;
        m_sortInfo.bLoadedFromViewState = FALSE;
        if (m_sortInfo.ListColumn == LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN)
            _Sort(0);
        else
            _Sort(-1);
        return 0;
    }

    if (dwCmdID == DVIDM_GROUPBY_MORE)
    {
        ShowChooseDetails();
        return 0;
    }

    if (dwCmdID >= DVIDM_GROUPBY_FIRST && dwCmdID <= DVIDM_GROUPBY_NONE)
    {
        if (dwCmdID == DVIDM_GROUPBY_NONE)
            SetGroupColumn(-1, 0);
        else
        {
            UINT listCol = dwCmdID - DVIDM_GROUPBY_FIRST;
            // Dates start with the newest group like Windows, the rest with the first
            SetGroupColumn((int)listCol, _GetGroupKind((int)listCol) == GK_DATE ? -1 : 1);
        }
        return 0;
    }

    if (dwCmdID == DVIDM_GROUPBY_ASCENDING || dwCmdID == DVIDM_GROUPBY_DESCENDING)
    {
        if (m_GroupFolderCol >= 0)
        {
            m_GroupDir = dwCmdID == DVIDM_GROUPBY_ASCENDING ? 1 : -1;
            ApplyGrouping();
        }
        return 0;
    }

    switch (dwCmdID)
    {
        case FCIDM_SHVIEW_BIGICON:    C_ASSERT(FCIDM_SHVIEW_BIGICON == 0x7029);
        case FCIDM_SHVIEW_SMALLICON:  C_ASSERT(FCIDM_SHVIEW_SMALLICON == 0x702A);
        case FCIDM_SHVIEW_LISTVIEW:   C_ASSERT(FCIDM_SHVIEW_LISTVIEW == 0x702B);
        case FCIDM_SHVIEW_REPORTVIEW: C_ASSERT(FCIDM_SHVIEW_REPORTVIEW == 0x702C);
        case 0x702D:
        case FCIDM_SHVIEW_TILEVIEW:   C_ASSERT(FCIDM_SHVIEW_TILEVIEW == 0x702E);
        case 0x702F:
            SetCurrentViewMode(dwCmdID - FCIDM_SHVIEW_BIGICON + 1);
            break;
        case FCIDM_SHVIEW_SNAPTOGRID:
            m_ListView.Arrange(LVA_SNAPTOGRID);
            break;
        case FCIDM_SHVIEW_DESKTOP_LARGEICONS:
        case FCIDM_SHVIEW_DESKTOP_MEDIUMICONS:
        case FCIDM_SHVIEW_DESKTOP_SMALLICONS:
            SetViewModeAndIconSize(FVM_ICON, dwCmdID == FCIDM_SHVIEW_DESKTOP_LARGEICONS ? 96 :
                                             dwCmdID == FCIDM_SHVIEW_DESKTOP_MEDIUMICONS ? 48 : 32);
            break;
        case FCIDM_SHVIEW_DESKTOP_SHOWICONS:
        {
            SHELLSTATE ss = {};
            SHGetSetSettings(&ss, SSF_HIDEICONS, FALSE);
            ss.fHideIcons = !ss.fHideIcons;
            SHGetSetSettings(&ss, SSF_HIDEICONS, TRUE);
            m_ListView.ShowWindow(ss.fHideIcons ? SW_HIDE : SW_SHOW);
            break;
        }
        case FCIDM_SHVIEW_ALIGNTOGRID:
            if (_GetSnapToGrid() == S_OK)
                m_ListView.SetExtendedListViewStyle(0, LVS_EX_SNAPTOGRID);
            else
                ArrangeGrid();
            break;
        case FCIDM_SHVIEW_AUTOARRANGE:
            if (GetAutoArrange() == S_OK)
                m_ListView.ModifyStyle(LVS_AUTOARRANGE, 0);
            else
                AutoArrange();
            break;
        case FCIDM_SHVIEW_SELECTALL:
            if (_DoFolderViewCB(SFVM_CANSELECTALL, 0, 0) != S_FALSE)
                m_ListView.SetItemState(-1, LVIS_SELECTED, LVIS_SELECTED);
            break;
        case FCIDM_SHVIEW_INVERTSELECTION:
            nCount = m_ListView.GetItemCount();
            for (int i=0; i < nCount; i++)
                m_ListView.SetItemState(i, m_ListView.GetItemState(i, LVIS_SELECTED) ^ LVIS_SELECTED, LVIS_SELECTED);
            break;
        case FCIDM_SHVIEW_DESELECTALL:
            m_ListView.SetItemState(-1, 0, LVIS_SELECTED);
            break;
        case FCIDM_SHVIEW_REFRESH:
            Refresh();
            break;
        case FCIDM_SHVIEW_DELETE:
        case FCIDM_SHVIEW_CUT:
        case FCIDM_SHVIEW_COPY:
        case FCIDM_SHVIEW_RENAME:
        case FCIDM_SHVIEW_PROPERTIES:
            if (SHRestricted(REST_NOVIEWCONTEXTMENU))
                return 0;
            return OnExplorerCommand(dwCmdID, TRUE);
        case FCIDM_SHVIEW_COPYTO: C_ASSERT(FCIDM_SHVIEW_COPYTO == 0x701e);
        case FCIDM_SHVIEW_MOVETO: C_ASSERT(FCIDM_SHVIEW_MOVETO == 0x701f);
            _DoCopyToMoveToFolder(dwCmdID == FCIDM_SHVIEW_COPYTO);
            return 0;
        case FCIDM_SHVIEW_INSERT:
        case FCIDM_SHVIEW_UNDO:
        case FCIDM_SHVIEW_INSERTLINK:
        case FCIDM_SHVIEW_NEWFOLDER:
            return OnExplorerCommand(dwCmdID, FALSE);
        default:
            // WM_COMMAND messages from file menu are routed to CDefView to let m_pFileMenu handle them
            if (m_pFileMenu && dwCmd == 0)
            {
                HMENU Dummy = NULL;
                MenuCleanup _(m_pFileMenu, Dummy);
                InvokeContextMenuCommand(m_pFileMenu, MAKEINTRESOURCEA(dwCmdID), NULL);
            }
    }

    return 0;
}

static BOOL
SelectExtOnRename(void)
{
    HKEY hKey;
    LONG error;
    DWORD dwValue = FALSE, cbValue;

    error = RegOpenKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_EXPLORER, 0, KEY_READ, &hKey);
    if (error)
        return dwValue;

    cbValue = sizeof(dwValue);
    RegQueryValueExW(hKey, L"SelectExtOnRename", NULL, NULL, (LPBYTE)&dwValue, &cbValue);

    RegCloseKey(hKey);
    return !!dwValue;
}

LRESULT CDefView::OnNotify(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    UINT             CtlID;
    LPNMHDR          lpnmh;
    LPNMLISTVIEW     lpnmlv;
    NMLVDISPINFOW    *lpdi;
    PCUITEMID_CHILD  pidl;
    BOOL             unused;

    CtlID = wParam;
    lpnmh = (LPNMHDR)lParam;
    lpnmlv = (LPNMLISTVIEW)lpnmh;
    lpdi = (NMLVDISPINFOW *)lpnmh;

    if (m_FillListCommitting && lpnmh->code != LVN_GETDISPINFOW &&
        lpnmh->code != LVN_DELETEITEM && lpnmh->code != LVN_DELETEALLITEMS)
        return 0;

    TRACE("%p CtlID=%u lpnmh->code=%x\n", this, CtlID, lpnmh->code);

    switch (lpnmh->code)
    {
        case NM_SETFOCUS:
            TRACE("-- NM_SETFOCUS %p\n", this);
            OnSetFocus(0, 0, 0, unused);
            break;
        case NM_KILLFOCUS:
            TRACE("-- NM_KILLFOCUS %p\n", this);
            OnDeactivate();
            /* Notify the ICommDlgBrowser interface */
            OnStateChange(CDBOSC_KILLFOCUS);
            break;
        case NM_CUSTOMDRAW:
            TRACE("-- NM_CUSTOMDRAW %p\n", this);
            if (lpnmh->hwndFrom == m_ListView && IsComputerTileView())
            {
                NMLVCUSTOMDRAW *pDraw = (NMLVCUSTOMDRAW *)lpnmh;
                if (pDraw->nmcd.dwDrawStage == CDDS_PREPAINT)
                {
                    if (m_ComputerNeedsFinalArrange)
                    {
                        m_ComputerNeedsFinalArrange = false;
                        PostMessage(SHV_ARRANGE_COMPUTER, 0, 0);
                        return CDRF_SKIPDEFAULT;
                    }

                    UINT folderCount = 0, driveCount = 0, locationCount = 0;
                    for (INT i = 0; i < m_ListView.GetItemCount(); ++i)
                    {
                        PCUITEMID_CHILD pidl = _PidlByItem(i);
                        if (IsComputerFolderItem(pidl))
                            ++folderCount;
                        else if (IsComputerDeviceItem(pidl))
                            ++driveCount;
                        else
                            ++locationCount;
                    }
                    RECT foldersHeader = m_ComputerFoldersHeader;
                    RECT drivesHeader = m_ComputerDrivesHeader;
                    RECT locationsHeader = m_ComputerLocationsHeader;
                    const INT scrollX = ::GetScrollPos(m_ListView, SB_HORZ);
                    const INT scrollY = ::GetScrollPos(m_ListView, SB_VERT);
                    OffsetRect(&foldersHeader, -scrollX, -scrollY);
                    OffsetRect(&drivesHeader, -scrollX, -scrollY);
                    OffsetRect(&locationsHeader, -scrollX, -scrollY);
                    DrawComputerHeader(pDraw->nmcd.hdc, foldersHeader, IDS_COMPUTER_FOLDERS, folderCount);
                    DrawComputerHeader(pDraw->nmcd.hdc, drivesHeader, IDS_COMPUTER_DEVICES_AND_DRIVES, driveCount);
                    DrawComputerHeader(pDraw->nmcd.hdc, locationsHeader, IDS_COMPUTER_SYSTEM_LOCATIONS, locationCount);
                    return CDRF_NOTIFYITEMDRAW;
                }
                if (pDraw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT)
                {
                    DrawComputerItem(pDraw);
                    return CDRF_SKIPDEFAULT;
                }
            }
            else if (lpnmh->hwndFrom == m_ListView && (m_ExplorerMaterialActive || m_SizedCurrent || m_ThumbSize || m_ThumbBitmaps))
            {
                NMLVCUSTOMDRAW *pDraw = (NMLVCUSTOMDRAW *)lpnmh;
                if (pDraw->nmcd.dwDrawStage == CDDS_PREPAINT)
                    return CDRF_NOTIFYITEMDRAW;
                if (pDraw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && m_SizedCurrent)
                    EnsureViewIconForItem((INT)pDraw->nmcd.dwItemSpec);
                if (pDraw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && m_ExplorerMaterialActive &&
                    (pDraw->nmcd.uItemState & CDIS_SELECTED) && ::GetFocus() != m_ListView)
                {
                    const COLORREF Key = m_ExplorerMaterialBack;
                    const BYTE Ink = GetRValue(ExplorerContentTextColor()) >= 128 ? 255 : 0;
                    pDraw->nmcd.uItemState &= ~CDIS_SELECTED;
                    pDraw->clrTextBk = RGB(GetRValue(Key) + (Ink - GetRValue(Key)) * 0x14 / 255,
                                           GetGValue(Key) + (Ink - GetGValue(Key)) * 0x14 / 255,
                                           GetBValue(Key) + (Ink - GetBValue(Key)) * 0x14 / 255);
                    pDraw->clrText = ExplorerContentTextColor();
                }
                /* The thumbnail goes over the item, in place of its icon; an item
                   scrolled into view that was never asked for starts a scan */
                if (pDraw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && (m_ThumbSize || m_ThumbBitmaps))
                {
                    THUMB_ENTRY *entry = FindThumbnail(ListView_MapIndexToID(m_ListView.m_hWnd, (INT)pDraw->nmcd.dwItemSpec));
                    if (entry && entry->hbm)
                        return CDRF_NOTIFYPOSTPAINT;
                    if (!entry && m_ThumbSize && !m_ThumbUnavailable && !m_pEnumIDList)
                        ScheduleThumbnailScan();
                }
                if (pDraw->nmcd.dwDrawStage == CDDS_ITEMPOSTPAINT)
                    DrawThumbnail(pDraw);
            }
            return CDRF_DODEFAULT;
        case NM_RELEASEDCAPTURE:
            TRACE("-- NM_RELEASEDCAPTURE %p\n", this);
            break;
        case NM_CLICK:
            TRACE("-- NM_CLICK %p\n", this);
            if (lpnmh->hwndFrom == m_ListView && IsComputerTileView())
            {
                NMITEMACTIVATE *activate = (NMITEMACTIVATE *)lpnmh;
                INT item = ComputerItemFromPoint(activate->ptAction);
                if (item >= 0 && item != activate->iItem)
                    SelectItem(item, SVSI_DESELECTOTHERS | SVSI_SELECT | SVSI_FOCUSED);
            }
            break;
        case NM_RCLICK:
            TRACE("-- NM_RCLICK %p\n", this);
            if (lpnmh->hwndFrom == m_ListView && IsComputerTileView())
            {
                NMITEMACTIVATE *activate = (NMITEMACTIVATE *)lpnmh;
                INT item = ComputerItemFromPoint(activate->ptAction);
                if (item >= 0 && item != activate->iItem)
                    SelectItem(item, SVSI_DESELECTOTHERS | SVSI_SELECT | SVSI_FOCUSED);
            }
            break;
        case NM_DBLCLK:
            ERR("NM_DBLCLK %p (item %d)\n", this, ((NMITEMACTIVATE *)lpnmh)->iItem);
            if (lpnmh->hwndFrom == m_ListView && IsComputerTileView())
            {
                NMITEMACTIVATE *activate = (NMITEMACTIVATE *)lpnmh;
                INT item = ComputerItemFromPoint(activate->ptAction);
                if (item >= 0 && activate->iItem < 0)
                {
                    SelectItem(item, SVSI_DESELECTOTHERS | SVSI_SELECT | SVSI_FOCUSED);
                    OpenSelectedItems(NULL);
                }
            }
            break;
        case NM_RETURN:
            ERR("NM_RETURN %p\n", this);
            break;
        case HDN_ENDTRACKW:
            TRACE("-- HDN_ENDTRACKW %p\n", this);
            //nColumn1 = m_ListView.GetColumnWidth(0);
            //nColumn2 = m_ListView.GetColumnWidth(1);
            break;
        case LVN_DELETEITEM:
            TRACE("-- LVN_DELETEITEM %p\n", this);
            /*delete the pidl because we made a copy of it*/
            SHFree(reinterpret_cast<LPVOID>(lpnmlv->lParam));
            DropThumbnail(lpnmlv->iItem, FALSE);
            ScheduleGrouping();
            break;
        case LVN_DELETEALLITEMS:
            TRACE("-- LVN_DELETEALLITEMS %p\n", this);
            FreeThumbnails(FALSE);
            return FALSE;
        case LVN_INSERTITEM:
            TRACE("-- LVN_INSERTITEM (STUB)%p\n", this);
            ScheduleGrouping();
            break;
        case LVN_ITEMACTIVATE:
            ERR("LVN_ITEMACTIVATE %p (item %d)\n", this, ((NMITEMACTIVATE *)lpnmh)->iItem);
            OpenSelectedItems(((NMITEMACTIVATE *)lpnmh)->uKeyFlags & LVKF_ALT ? "properties" : NULL);
            break;
        case LVN_COLUMNCLICK:
        {
            UINT foldercol = MapListColumnToFolderColumn(lpnmlv->iSubItem);
            HRESULT hr = S_FALSE;
            if (m_pSDParent)
                hr = m_pSDParent->ColumnClick(foldercol);
            if (hr != S_OK)
                hr = _DoFolderViewCB(SFVM_COLUMNCLICK, foldercol, 0);
            if (hr != S_OK)
                _Sort(lpnmlv->iSubItem);
            break;
        }
        case LVN_GETINFOTIPW:
        {
            // The item's infotip: its IQueryInfo tip, else the default Windows one from the folder's
            // Type, Size and Date modified columns; appended after the unfolded label the control placed
            NMLVGETINFOTIPW *tip = (NMLVGETINFOTIPW *)lpnmh;
            CComHeapPtr<WCHAR> text;
            pidl = _PidlByItem(tip->iItem);
            if (pidl && tip->pszText && tip->cchTextMax > 0 &&
                SHELL_QueryInfoTipAlloc(m_pSFParent, QITIPF_DEFAULT, pidl, &text) != S_OK)
            {
                static const DWORD pids[] = { PID_STG_STORAGETYPE, PID_STG_SIZE, PID_STG_WRITETIME }; // W11 order
                WCHAR composed[INFOTIPSIZE];
                UINT used = 0;
                BOOL full = FALSE;
                composed[0] = UNICODE_NULL;
                for (UINT k = 0; k < _countof(pids) && m_pSF2Parent && !full; ++k)
                {
                    for (UINT foldCol = 0; foldCol < 64; ++foldCol)
                    {
                        SHCOLUMNID scid;
                        if (FAILED(m_pSF2Parent->MapColumnToSCID(foldCol, &scid)))
                            break;
                        if (scid.fmtid != FMTID_Storage || scid.pid != pids[k])
                            continue;
                        SHELLDETAILS sdName, sdValue;
                        WCHAR name[80], value[MAX_PATH];
                        sdName.str.uType = sdValue.str.uType = !STRRET_WSTR;
                        if (FAILED(GetDetailsByFolderColumn(NULL, foldCol, sdName)) ||
                            FAILED(StrRetToStrNW(name, _countof(name), &sdName.str, NULL)) ||
                            FAILED(GetDetailsByFolderColumn(pidl, foldCol, sdValue)) ||
                            FAILED(StrRetToStrNW(value, _countof(value), &sdValue.str, pidl)) || !value[0])
                            break;
                        if (FAILED(StringCchPrintfW(composed + used, _countof(composed) - used,
                                                    used ? L"\n%s: %s" : L"%s: %s", name, value)))
                        {
                            composed[used] = UNICODE_NULL; // the row does not fit: keep the rows so far
                            full = TRUE;
                        }
                        else
                            used = lstrlenW(composed);
                        break;
                    }
                }
                if (composed[0])
                    SHStrDupW(composed, &text);
            }
            if (pidl && tip->pszText && tip->cchTextMax > 0 && text && *text)
            {
                int used = (tip->dwFlags & LVGIT_UNFOLDED) ? lstrlenW(tip->pszText) : 0;
                if (used && used + 2 < tip->cchTextMax)
                {
                    tip->pszText[used++] = L'\r';
                    tip->pszText[used++] = L'\n';
                }
                else
                    used = 0;
                lstrcpynW(tip->pszText + used, text, tip->cchTextMax - used);
            }
            break;
        }

        case LVN_GETDISPINFOA:
        case LVN_GETDISPINFOW:
            TRACE("-- LVN_GETDISPINFO %p\n", this);
            pidl = _PidlByItem(lpdi->item);

            if (lpdi->item.mask & LVIF_TEXT)    /* text requested */
            {
                SHELLDETAILS sd;
                if (FAILED_UNEXPECTEDLY(GetDetailsByListColumn(pidl, lpdi->item.iSubItem, sd)))
                    break;

                if (lpnmh->code == LVN_GETDISPINFOA)
                {
                    /* shouldn't happen */
                    NMLVDISPINFOA *lpdiA = (NMLVDISPINFOA *)lpnmh;
                    StrRetToStrNA( lpdiA->item.pszText, lpdiA->item.cchTextMax, &sd.str, NULL);
                    TRACE("-- text=%s\n", lpdiA->item.pszText);
                }
                else /* LVN_GETDISPINFOW */
                {
                    StrRetToStrNW( lpdi->item.pszText, lpdi->item.cchTextMax, &sd.str, NULL);
                    TRACE("-- text=%s\n", debugstr_w(lpdi->item.pszText));
                }
            }
            if (lpdi->item.mask & LVIF_IMAGE)
            {
                /* An item showing its thumbnail draws no icon under it */
                if (lpdi->item.iSubItem == 0 && HasThumbnail(lpdi->item.iItem))
                {
                    lpdi->item.iImage = I_IMAGENONE;
                }
                else
                {
                    lpdi->item.iImage = SHMapPIDLToSystemImageListIndex(m_pSFParent, pidl, 0);
                    EnsureViewIcon(lpdi->item.iImage);
                }
            }
            if (lpdi->item.mask & LVIF_STATE)
            {
                if ((lpdi->item.stateMask & LVIS_CUT) && GetItemAttributes(pidl, SFGAO_HIDDEN | SFGAO_GHOSTED))
                    lpdi->item.state |= LVIS_CUT;
            }
            lpdi->item.mask |= LVIF_DI_SETITEM;
            break;
        case LVN_ITEMCHANGED:
            TRACE("-- LVN_ITEMCHANGED %p\n", this);
            if ((lpnmlv->uOldState ^ lpnmlv->uNewState) & (LVIS_SELECTED | LVIS_FOCUSED))
            {
                OnStateChange(CDBOSC_SELCHANGE); // browser will get the IDataObject
                // FIXME: Use LVIS_DROPHILITED instead in drag_notify_subitem
                if (!m_ScheduledStatusbarUpdate && (m_iDragOverItem == -1 || m_pCurDropTarget == NULL))
                {
                    m_ScheduledStatusbarUpdate = true;
                    PostMessage(SHV_UPDATESTATUSBAR, 0, 0);
                }
                _DoFolderViewCB(SFVM_SELECTIONCHANGED, NULL/* FIXME */, NULL/* FIXME */);
                if ((lpnmlv->uOldState ^ lpnmlv->uNewState) & LVIS_SELECTED)
                    FireFolderViewEvent(DISPID_SELECTIONCHANGED);
            }
            break;
        case LVN_BEGINDRAG:
        case LVN_BEGINRDRAG:
            TRACE("-- LVN_BEGINDRAG\n");
            if (GetSelections())
            {
                CComPtr<IDataObject> pda;
                DWORD dwAttributes = SFGAO_CANCOPY | SFGAO_CANLINK;
                DWORD dwEffect = DROPEFFECT_MOVE;

                if (SUCCEEDED(m_pSFParent->GetUIObjectOf(m_hWnd, m_cidl, m_apidl, IID_NULL_PPV_ARG(IDataObject, &pda))))
                {
                    LPNMLISTVIEW params = (LPNMLISTVIEW)lParam;

                    if (SUCCEEDED(m_pSFParent->GetAttributesOf(m_cidl, m_apidl, &dwAttributes)))
                        dwEffect |= dwAttributes & (SFGAO_CANCOPY | SFGAO_CANLINK);

                    CComPtr<IAsyncOperation> piaso;
                    if (SUCCEEDED(pda->QueryInterface(IID_PPV_ARG(IAsyncOperation, &piaso))))
                        piaso->SetAsyncMode(TRUE);

                    DWORD dwEffect2;

                    m_pSourceDataObject = pda;
                    m_ptFirstMousePos = params->ptAction;
                    ClientToScreen(&m_ptFirstMousePos);
                    ::ClientToListView(m_ListView, &m_ptFirstMousePos);

                    HIMAGELIST big_icons, small_icons;
                    Shell_GetImageLists(&big_icons, &small_icons);
                    PCUITEMID_CHILD pidl = _PidlByItem(params->iItem);
                    int iIcon = SHMapPIDLToSystemImageListIndex(m_pSFParent, pidl, 0);
                    SHDRAGIMAGE shdi = {};
                    RECT rcIcon;

                    shdi.hbmpDragImage = CreateDragIconBitmap(big_icons, iIcon, &shdi.sizeDragImage);
                    shdi.crColorKey = CLR_NONE;
                    if (shdi.hbmpDragImage)
                    {
                        CComPtr<IDragSourceHelper> pDragSourceHelper;

                        if (ListView_GetItemRect(m_ListView, params->iItem, &rcIcon, LVIR_ICON))
                        {
                            shdi.ptOffset.x = params->ptAction.x - (rcIcon.left + rcIcon.right - shdi.sizeDragImage.cx) / 2;
                            shdi.ptOffset.y = params->ptAction.y - (rcIcon.top + rcIcon.bottom - shdi.sizeDragImage.cy) / 2;
                        }
                        if (FAILED(ShellObjectCreator<CDropTargetHelper>(IID_PPV_ARG(IDragSourceHelper, &pDragSourceHelper))) ||
                            FAILED(pDragSourceHelper->InitializeFromBitmap(&shdi, pda)))
                        {
                            DeleteObject(shdi.hbmpDragImage);
                        }
                    }
                    DoDragDrop(pda, this, dwEffect, &dwEffect2);
                    m_pSourceDataObject.Release();
                }
            }
            break;
        case LVN_BEGINLABELEDITW:
        {
            TRACE("-- LVN_BEGINLABELEDITW %p\n", this);
            HWND hEdit = ListView_GetEditControl(m_ListView);
            pidl = _PidlByItem(lpdi->item);
            DWORD fAttr = pidl ? GetItemAttributes(pidl, SFGAO_CANRENAME | SFGAO_FOLDER | SFGAO_FILESYSTEM) : 0;
            if (!hEdit || !(fAttr & SFGAO_CANRENAME))
            {
                MessageBeep(0xffffffff);
                return TRUE;
            }
            // its scroll parts and border follow the view, as the list view itself does
            SetWindowTheme(hEdit, DefViewIsDark() ? L"DarkMode_Explorer" : L"Explorer", NULL);

            WCHAR szName[MAX_PATH], *pszText = lpdi->item.pszText;
            if (SUCCEEDED(DisplayNameOfW(m_pSFParent, pidl, SHGDN_FOREDITING | SHGDN_INFOLDER,
                                         szName, _countof(szName))))
            {
                pszText = szName;
                ::SetWindowText(hEdit, pszText);
            }

            // smartass-renaming: See CORE-15242
            if (!(fAttr & SFGAO_FOLDER) && (fAttr & SFGAO_FILESYSTEM) &&
                (lpdi->item.mask & LVIF_TEXT) && !SelectExtOnRename())
            {
                CComHeapPtr<ITEMIDLIST_RELATIVE> pidlFull(ILCombine(m_pidlParent, pidl));
                WCHAR szFullPath[MAX_PATH];
                if (SHGetPathFromIDListW(pidlFull, szFullPath) && !SHELL_FS_HideExtension(szFullPath))
                {
                    LPWSTR pchDotExt = PathFindExtensionW(pszText);
                    ::PostMessageW(hEdit, EM_SETSEL, 0, pchDotExt - pszText);
                    ::PostMessageW(hEdit, EM_SCROLLCARET, 0, 0);
                }
            }

            INT cchLimit = 0;
            _DoFolderViewCB(SFVM_GETNAMELENGTH, (WPARAM)pidl, (LPARAM)&cchLimit);
            if (cchLimit)
                ::SendMessageW(hEdit, EM_SETLIMITTEXT, cchLimit, 0);
            SHLimitInputEdit(hEdit, m_pSFParent);
            m_isEditing = TRUE;
            return FALSE;
        }
        case LVN_ENDLABELEDITW:
        {
            TRACE("-- LVN_ENDLABELEDITW %p\n", this);
            m_isEditing = FALSE;
            if (!lpdi->item.pszText)
                return TRUE;

            pidl = _PidlByItem(lpdi->item);
            // We have to copy the old PIDL because SetNameOf might generate a SHCNE_UPDATEITEM
            // and that notification can cause us to call LV_UpdateItem and free the old PIDL too soon.
            CComHeapPtr<ITEMIDLIST_ABSOLUTE> pidlOld(ILClone(pidl));
            if (!pidlOld)
            {
                SHELL_ErrorBox(lpdi->hdr.hwndFrom, E_OUTOFMEMORY);
                return FALSE;
            }
            PITEMID_CHILD pidlNew = NULL;
            HRESULT hr = m_pSFParent->SetNameOf(0, pidlOld, lpdi->item.pszText, SHGDN_INFOLDER, &pidlNew);
            if (SUCCEEDED(hr) && pidlNew)
            {
                RecordAddedDuringFill(pidlNew);
                int iNew = LV_FindItemByPidl(pidlNew);
                // Otherwise a SHCNE has updated the item already
                if (iNew == lpdi->item.iItem || iNew < 0)
                    LV_UpdateItem(lpdi->item.iItem, pidlNew); // stores its own copy
                ILFree(pidlNew);
                OnStateChange(CDBOSC_RENAME);
            }
            else
            {
                ::PostMessageW(m_ListView, LVM_EDITLABEL, lpdi->item.iItem, 0); // Renaming failed, let the user try again
            }
            return FALSE;
        }
        default:
            TRACE("-- %p WM_COMMAND %x unhandled\n", this, lpnmh->code);
            break;
    }

    return 0;
}

// This is just a quick hack to make the desktop work correctly.
// ITranslateShellChangeNotify's IsChildID is undocumented, but most likely the
// way that a folder should know if it should update upon a change notification.
// It is exported by merged folders at a minimum.
static BOOL ILIsParentOrSpecialParent(PCIDLIST_ABSOLUTE pidl1, PCIDLIST_ABSOLUTE pidl2)
{
    if (!pidl1 || !pidl2)
        return FALSE;
    if (ILIsParent(pidl1, pidl2, TRUE))
        return TRUE;

    CComHeapPtr<ITEMIDLIST_ABSOLUTE> pidl2Clone(ILClone(pidl2));
    ILRemoveLastID(pidl2Clone);
    return ILIsEqual(pidl1, pidl2Clone);
}

// Changes of the watched folder itself are delivered too, but a folder is not one of its own items.
// The desktop shows two folders: the user's and the common one.
BOOL CDefView::IsOwnFolder(PCIDLIST_ABSOLUTE pidl)
{
    WCHAR szPath[MAX_PATH], szOwn[MAX_PATH];

    if (_ILIsDesktop(pidl) || ILIsEqual(pidl, m_pidlParent))
        return TRUE;
    if (!SHGetPathFromIDListW(pidl, szPath))
        return FALSE;
    if (SHGetPathFromIDListW(m_pidlParent, szOwn) && !lstrcmpiW(szPath, szOwn))
        return TRUE;
    return _ILIsDesktop(m_pidlParent) &&
           SHGetSpecialFolderPathW(NULL, szOwn, CSIDL_COMMON_DESKTOPDIRECTORY, FALSE) &&
           !lstrcmpiW(szPath, szOwn);
}

LRESULT CDefView::OnChangeNotify(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (m_FillListCommitting || m_FillListErrorDialog)
    {
        m_FillListRefreshPending = TRUE;
        return 0;
    }
    DropPropCache();
    // The change notify can come before WM_CREATE
    if (!m_ListView)
        return FALSE;

    if (m_pEnumIDList)
        m_FillListRefreshPending = TRUE;
    HANDLE hChange = (HANDLE)wParam;
    DWORD dwProcID = (DWORD)lParam;
    PIDLIST_ABSOLUTE *Pidls;
    LONG lEvent;
    HANDLE hLock = SHChangeNotification_Lock(hChange, dwProcID, &Pidls, &lEvent);
    if (hLock == NULL)
    {
        ERR("hLock == NULL\n");
        return FALSE;
    }
    lEvent &= ~SHCNE_INTERRUPT;
    TRACE("(%p)(%p,%p,%p) %#x\n", this, Pidls[0], Pidls[1], lParam, lEvent);

    if (m_ComputerTiles.GetSize())
    {
        ClearComputerTiles();
        m_ListView.InvalidateRect(NULL, FALSE);
    }

    if (_DoFolderViewCB(SFVM_FSNOTIFY, (WPARAM)Pidls, lEvent) == S_FALSE)
    {
        SHChangeNotification_Unlock(hLock);
        return FALSE;
    }

    // Translate child IDLs.
    // SHSimpleIDListFromPathW creates fake PIDLs (lacking some attributes)
    HRESULT hr;
    PITEMID_CHILD child0 = NULL, child1 = NULL;
    CComHeapPtr<ITEMIDLIST_RELATIVE> pidl0Temp, pidl1Temp;
    // A drive is an item of This PC only: elsewhere it is a blank row that stops LV_FindItemByPidl
    const BOOL bComputerView = _ILIsMyComputer(m_pidlParent) && _ILIsPidlSimple(m_pidlParent);
    BOOL bForeignDrive = FALSE;
    if (lEvent != SHCNE_UPDATEIMAGE && lEvent < SHCNE_EXTENDED_EVENT)
    {
        if (_ILIsSpecialFolder(Pidls[0]) || ILIsParentOrSpecialParent(m_pidlParent, Pidls[0]))
        {
            child0 = ILFindLastID(Pidls[0]);
            hr = SHGetRealIDL(m_pSFParent, child0, &pidl0Temp);
            if (SUCCEEDED(hr))
                child0 = pidl0Temp;
            else if (_ILIsDrive(child0) && !bComputerView)
            {
                child0 = NULL;
                bForeignDrive = TRUE;
            }
        }
        if (_ILIsSpecialFolder(Pidls[1]) || ILIsParentOrSpecialParent(m_pidlParent, Pidls[1]))
        {
            child1 = ILFindLastID(Pidls[1]);
            hr = SHGetRealIDL(m_pSFParent, child1, &pidl1Temp);
            if (SUCCEEDED(hr))
                child1 = pidl1Temp;
            else if (_ILIsDrive(child1) && !bComputerView)
                child1 = NULL;
        }
    }

    switch (lEvent)
    {
        case SHCNE_MKDIR:
        case SHCNE_CREATE:
        case SHCNE_DRIVEADD:
            if (!child0 || IsOwnFolder(Pidls[0]))
                break;
            if (LV_FindItemByPidl(child0) < 0)
            {
                RecordAddedDuringFill(child0);
                MoveItemToFreeSlot(LV_AddItem(child0));
            }
            else
            {
                LV_UpdateItem(child0);
            }
            break;
        case SHCNE_RMDIR:
        case SHCNE_DELETE:
        case SHCNE_DRIVEREMOVED:
            if (child0)
                LV_DeleteItem(child0);
            break;
        case SHCNE_RENAMEFOLDER:
        case SHCNE_RENAMEITEM:
            if (child0 && child1)
                LV_RenameItem(child0, child1);
            else if (child0)
                LV_DeleteItem(child0);
            else if (child1 && !IsOwnFolder(Pidls[1]))
            {
                RecordAddedDuringFill(child1);
                MoveItemToFreeSlot(LV_AddItem(child1));
            }
            break;
        case SHCNE_UPDATEITEM:
            if (child0)
                LV_UpdateItem(child0);
            break;
        case SHCNE_UPDATEIMAGE:
        case SHCNE_MEDIAINSERTED:
        case SHCNE_MEDIAREMOVED:
        case SHCNE_ASSOCCHANGED:
            LV_RefreshItems();
            break;
        case SHCNE_UPDATEDIR:
        case SHCNE_ATTRIBUTES:
            if (lEvent == SHCNE_UPDATEDIR && Pidls[0] && ILIsEqual(Pidls[0], m_pidlParent))
                Refresh();
            else if (child0)
                LV_UpdateItem(child0);
            else if (!bForeignDrive)
                Refresh();
            UpdateStatusbar();
            break;
        case SHCNE_FREESPACE:
            UpdateStatusbar();
            break;
    }

    ArrangeComputerView();

    SHChangeNotification_Unlock(hLock);
    return TRUE;
}

LRESULT CDefView::OnMenuMessage(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    if (!m_pCM)
    {
        /* no menu */
        ERR("no context menu\n");
        return FALSE;
    }
    LRESULT result = 0;
    HRESULT hres = SHForwardContextMenuMsg(m_pCM, uMsg, wParam, lParam, &result, TRUE);
    return SUCCEEDED(hres);
}

/* The in-place rename edit (the list view forwards its WM_CTLCOLOREDIT) follows the view:
 * dark fill and light text in dark mode, the classic colors otherwise. */
LRESULT CDefView::OnCtlColorEdit(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    HDC hdc = (HDC)wParam;
    if (!DefViewIsDark() || !m_ListView || (HWND)lParam != ListView_GetEditControl(m_ListView))
    {
        bHandled = FALSE;
        return 0;
    }
    SetTextColor(hdc, DefViewSysColor(COLOR_WINDOWTEXT));
    SetBkColor(hdc, DefViewSysColor(COLOR_WINDOW));
    SetDCBrushColor(hdc, DefViewSysColor(COLOR_WINDOW));
    return (LRESULT)GetStockObject(DC_BRUSH);
}

LRESULT CDefView::OnSettingChange(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    ClearComputerTiles();

    /* Wallpaper setting affects drop shadows effect */
    if (wParam == SPI_SETDESKWALLPAPER ||
        wParam == SPI_SETHIGHCONTRAST || wParam == 0)
        RefreshExplorerContentAppearance();

    /* "Always show icons, never thumbnails" (SHELLSTATE fIconsOnly) */
    if (wParam == 0)
        UpdateThumbnailMode();

    /* Compact view (UseCompactMode) applies to open windows, as on Windows 11 */
    if (wParam == 0)
        UpdateDetailsMetrics(FALSE);

    UINT ListExMask = LVS_EX_TRACKSELECT | LVS_EX_ONECLICKACTIVATE;
    UINT ListExBits = GetItemActivateFlags();
    if (wParam == SPI_GETICONTITLELOGFONT ||
        (lParam && !lstrcmpiW((PWSTR)lParam, REGSTR_PATH_EXPLORER L"\\IconUnderline")))
    {
        ListExMask |= LVS_EX_UNDERLINEHOT | LVS_EX_UNDERLINECOLD;
        ListExBits |= SHELL_GetIconUnderlineFlags();
    }
    if (((UINT)m_ListView.SendMessage(LVM_GETEXTENDEDLISTVIEWSTYLE, 0, 0) & ListExMask) != ListExBits)
        m_ListView.SetExtendedListViewStyle(ListExBits, ListExMask);
    m_ListView.SendMessage(uMsg, wParam, lParam);
    return S_OK;
}

LRESULT CDefView::OnInitMenuPopup(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    HMENU hmenu = (HMENU) wParam;
    int nPos = LOWORD(lParam);
    UINT menuItemId;

    if (m_isEditing)
        ListView_CancelEditLabel(m_ListView);
    if (m_pCM)
        OnMenuMessage(uMsg, wParam, lParam, bHandled);
    if (m_idClientLast != DVIDM_CLIENT_FIRST)
        _DoFolderViewCB(SFVM_INITMENUPOPUP, MAKEWPARAM(DVIDM_CLIENT_FIRST, nPos), (LPARAM)hmenu);

    HMENU hViewMenu = GetSubmenuByID(m_hMenu, FCIDM_MENU_VIEW);

    if (GetSelections() == 0)
    {
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_CUT, MF_GRAYED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_COPY, MF_GRAYED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_RENAME, MF_GRAYED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_COPYTO, MF_GRAYED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_MOVETO, MF_GRAYED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_DELETE, MF_GRAYED);
    }
    else
    {
        // FIXME: Check copyable
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_CUT, MF_ENABLED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_COPY, MF_ENABLED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_RENAME, MF_ENABLED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_COPYTO, MF_ENABLED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_MOVETO, MF_ENABLED);
        ::EnableMenuItem(hmenu, FCIDM_SHVIEW_DELETE, MF_ENABLED);
    }

    /* Lets try to find out what the hell wParam is */
    if (hmenu == GetSubMenu(m_hMenu, nPos))
        menuItemId = ReallyGetMenuItemID(m_hMenu, nPos);
    else if (hViewMenu && hmenu == GetSubMenu(hViewMenu, nPos))
        menuItemId = ReallyGetMenuItemID(hViewMenu, nPos);
    else if (m_hContextMenu && hmenu == GetSubMenu(m_hContextMenu, nPos))
        menuItemId = ReallyGetMenuItemID(m_hContextMenu, nPos);
    else
        return FALSE;

    switch (menuItemId)
    {
    case FCIDM_MENU_FILE:
        FillFileMenu();
        break;
    case FCIDM_MENU_VIEW:
    case FCIDM_SHVIEW_VIEW:
        CheckViewMode(hmenu);
        if (m_FolderSettings.fFlags & FWF_DESKTOP)
            CheckDesktopViewMenu(hmenu);
        break;
    case FCIDM_SHVIEW_ARRANGE:
        FillArrangeAsMenu(hmenu);
        break;
    case FCIDM_SHVIEW_GROUPBY:
        FillGroupByMenu(hmenu);
        break;
    }

    return FALSE;
}

LRESULT CDefView::OnChangeCBChain(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    bHandled = TRUE;
    return m_ClipboardChain.HandleChangeCBChain(wParam, lParam);
}

LRESULT CDefView::OnDrawClipboard(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    bHandled = TRUE;
    const LRESULT res = m_ClipboardChain.HandleDrawClipboard(wParam, lParam);
    if (m_HasCutItems)
    {
        m_ClipboardChain.Unhook(m_hWnd);
        m_HasCutItems = false;
        m_ListView.SetItemState(-1, 0, LVIS_CUT); // Somebody copied or pasted, nothing can be "cut" anymore
        m_ListView.SendMessageW(LVM_SETCALLBACKMASK, m_ListView.SendMessageW(LVM_GETCALLBACKMASK, 0, 0) | LVIS_CUT, 0);
    }
    return res;
}

void CDefView::RefreshGhostedState()
{
    for (UINT i = 0, c = m_ListView.GetItemCount(); i < c; ++i)
        m_ListView.SetItemState(i, GetItemAttributes(i, SFGAO_HIDDEN | SFGAO_GHOSTED) ? LVIS_CUT : 0, LVIS_CUT);
}

// The INTERFACE of the IShellView object

HRESULT WINAPI CDefView::GetWindow(HWND *phWnd)
{
    TRACE("(%p)\n", this);

    *phWnd = m_hWnd;

    return S_OK;
}

HRESULT WINAPI CDefView::ContextSensitiveHelp(BOOL fEnterMode)
{
    FIXME("(%p) stub\n", this);

    return E_NOTIMPL;
}

// FIXME: use the accel functions
HRESULT WINAPI CDefView::TranslateAccelerator(LPMSG lpmsg)
{
    if (m_isEditing)
        return S_FALSE;

    /* The view's keys (Del, F2, Ctrl+X...) act on the list's selection: not while a task link has the focus */
    BOOL bTaskPaneFocus = m_hWndTasks && ::GetFocus() == m_hWndTasks;
    if (lpmsg->message >= WM_KEYFIRST && lpmsg->message <= WM_KEYLAST && !bTaskPaneFocus)
    {
        if (::TranslateAcceleratorW(m_hWnd, m_hAccel, lpmsg) != 0)
            return S_OK;

        TRACE("-- key=0x%04lx\n", lpmsg->wParam);
    }

    return m_pShellBrowser ? m_pShellBrowser->TranslateAcceleratorSB(lpmsg, 0) : S_FALSE;
}

HRESULT WINAPI CDefView::EnableModeless(BOOL fEnable)
{
    FIXME("(%p)\n", this);
    return E_NOTIMPL;
}

HRESULT WINAPI CDefView::UIActivate(UINT uState)
{
    TRACE("(%p)->(state=%x)\n", this, uState);

    // don't do anything if the state isn't changing
    if (m_uState == uState)
        return S_OK;

    // OnActivate handles the menu merging and internal state
    DoActivate(uState);

    // only do this if we are active
    if (uState != SVUIA_DEACTIVATE)
    {
        _ForceStatusBarResize();

        // Set the text for the status bar
        UpdateStatusbar();
    }

    return S_OK;
}

HRESULT WINAPI CDefView::Refresh()
{
    if (m_FillListCommitting || m_FillListErrorDialog)
    {
        m_FillListRefreshPending = TRUE;
        return E_PENDING;
    }
    TRACE("(%p)\n", this);

    if (!m_pEnumIDList)
        CaptureItemPositions();

    _DoFolderViewCB(SFVM_LISTREFRESHED, TRUE, 0);

    if (m_bmenuBarInitialized)
    {
        _UnmergeMenus();
        _MergeMenus();
    }

    HRESULT hr = FillList();
    DefViewTasks_Refresh(m_hWndTasks);

    if (m_bmenuBarInitialized)
    {
        _UnmergeMenus();
        _MergeMenus();
    }

    return hr;
}

HRESULT WINAPI CDefView::CreateViewWindow(IShellView *lpPrevView, LPCFOLDERSETTINGS lpfs, IShellBrowser *psb, RECT *prcView, HWND *phWnd)
{
    return CreateViewWindow3(psb, lpPrevView, SV3CVW3_DEFAULT,
        (FOLDERFLAGS)lpfs->fFlags, (FOLDERFLAGS)lpfs->fFlags, (FOLDERVIEWMODE)lpfs->ViewMode, NULL, prcView, phWnd);
}

HRESULT WINAPI CDefView::DestroyViewWindow()
{
    TRACE("(%p)\n", this);

    /* Make absolutely sure all our UI is cleaned up */
    UIActivate(SVUIA_DEACTIVATE);

    if (m_hAccel)
    {
        // MSDN: Accelerator tables loaded from resources are freed automatically when application terminates
        m_hAccel = NULL;
    }

    if (m_hMenuArrangeModes)
    {
        DestroyMenu(m_hMenuArrangeModes);
        m_hMenuArrangeModes = NULL;
    }

    if (m_hMenuViewModes)
    {
        DestroyMenu(m_hMenuViewModes);
        m_hMenuViewModes = NULL;
    }

    _UnmergeMenus();

    if (m_hWnd)
        _DoFolderViewCB(SFVM_WINDOWCLOSING, (WPARAM)m_hWnd, 0);

    if (m_ListView)
        m_ListView.DestroyWindow();

    if (m_hWnd)
        DestroyWindow();

    if (m_pShellFolderViewDual)
    {
        CComPtr<IShellService> pShellService;
        if (SUCCEEDED(m_pShellFolderViewDual->QueryInterface(IID_PPV_ARG(IShellService, &pShellService))))
            pShellService->SetOwner(NULL);
        m_pShellFolderViewDual.Release();
    }

    m_pShellBrowser.Release();
    m_pCommDlgBrowser.Release();

    return S_OK;
}

HRESULT WINAPI CDefView::GetCurrentInfo(LPFOLDERSETTINGS lpfs)
{
    TRACE("(%p)->(%p) vmode=%x flags=%x\n", this, lpfs,
          m_FolderSettings.ViewMode, m_FolderSettings.fFlags);

    if (!lpfs)
        return E_INVALIDARG;

    *lpfs = m_FolderSettings;
    return S_OK;
}

HRESULT WINAPI CDefView::AddPropertySheetPages(DWORD dwReserved, LPFNADDPROPSHEETPAGE lpfn, LPARAM lparam)
{
    TRACE("(%p)->(0x%lX, %p, %p)\n", this, dwReserved, lpfn, lparam);

    SFVM_PROPPAGE_DATA Data = { dwReserved, lpfn, lparam };
    _DoFolderViewCB(SFVM_ADDPROPERTYPAGES, 0, (LPARAM)&Data);
    return S_OK;
}

static HRESULT Read(IStream *pS, LPVOID buffer, ULONG cb)
{
    ULONG read;
    HRESULT hr = pS->Read(buffer, cb, &read);
    return FAILED(hr) ? hr : (cb == read ? S_OK : HResultFromWin32(ERROR_MORE_DATA));
}

static BOOL GetItemPositionsName(LPWSTR pszName, UINT cchName)
{
    static const WCHAR szPrefix[] = L"ItemPos";
    const UINT cchPrefix = _countof(szPrefix) - 1;
    if (FAILED(StringCchCopyW(pszName, cchName, szPrefix)))
        return FALSE;
    return SHGetPerScreenResName(pszName + cchPrefix, cchName - cchPrefix, 0) > 0;
}

static DWORD ReadDWORD(IPropertyBag *pPB, LPCWSTR name, DWORD def)
{
    DWORD value;
    HRESULT hr = SHPropertyBag_ReadDWORD(pPB, name, &value);
    return SUCCEEDED(hr) ? value : def;
}

HRESULT CDefView::GetDefaultViewStream(DWORD Stgm, IStream **ppStream)
{
    CLSID clsid;
    HRESULT hr = IUnknown_GetClassID(m_pSFParent, &clsid);
    if (SUCCEEDED(hr))
    {
        WCHAR path[MAX_PATH], name[39];
        wsprintfW(path, L"%s\\%s", REGSTR_PATH_EXPLORER, L"Streams\\Default");
        StringFromGUID2(clsid, name, 39);
        *ppStream = SHOpenRegStream2W(HKEY_CURRENT_USER, path, name, Stgm);
        hr = *ppStream ? S_OK : E_FAIL;
    }
    return hr;
}

static HRESULT LoadColumnsStream(PERSISTCOLUMNS &cols, IStream *pS)
{
    HRESULT hr = Read(pS, &cols, FIELD_OFFSET(PERSISTCOLUMNS, Columns));
    if (FAILED(hr))
        return hr;
    if (cols.Signature != PERSISTCOLUMNS::SIG || cols.Count > cols.MAXCOUNT)
        return HResultFromWin32(ERROR_INVALID_DATA);
    return Read(pS, &cols.Columns, sizeof(*cols.Columns) * cols.Count);
}

HRESULT CDefView::LoadViewState()
{
    PERSISTCLASSICVIEWSTATE cvs;
    PERSISTCOLUMNS cols;
    CComPtr<IStream> pS;
    CComPtr<IPropertyBag> pPB;
    bool fallback = false;
    HRESULT hrColumns = E_FAIL;
    INT savedIconSize = 0;
    HRESULT hr = IUnknown_QueryServicePropertyBag(m_pShellBrowser, SHGVSPB_FOLDER, IID_PPV_ARG(IPropertyBag, &pPB));
    if (SUCCEEDED(hr))
    {
        DWORD data;
        if (FAILED(hr = SHPropertyBag_ReadDWORD(pPB, L"Mode", &data)))
            goto loadfallback;
        cvs.FolderSettings.ViewMode = data;
        savedIconSize = (INT)ReadDWORD(pPB, L"IconSize", 0);
        cvs.FolderSettings.fFlags = ReadDWORD(pPB, L"FFlags", FWF_NOGROUPING);
        data = ReadDWORD(pPB, L"Sort", ~0ul);
        cvs.SortColId = data != ~0ul ? (WORD)data : LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN;
        cvs.SortDir = (INT8)ReadDWORD(pPB, L"SortDir", 1);
        data = ReadDWORD(pPB, L"GroupBy", ~0ul);
        m_GroupFolderCol = data != ~0ul ? (INT)data : -1;
        m_GroupDir = (INT8)ReadDWORD(pPB, L"GroupDir", 1) < 0 ? -1 : 1;
        if (SUCCEEDED(hrColumns = SHPropertyBag_ReadStream(pPB, L"ColInfo", &pS)))
            hrColumns = LoadColumnsStream(cols, pS);
        CComPtr<IStream> pPropCols;
        ClearPropColumns();
        if (SUCCEEDED(SHPropertyBag_ReadStream(pPB, L"PropCols", &pPropCols)))
        {
            UINT propCount = 0;
            if (SUCCEEDED(Read(pPropCols, &propCount, sizeof(propCount))) && propCount <= PERSISTCOLUMNS::MAXCOUNT)
            {
                for (UINT i = 0; i < propCount; ++i)
                {
                    PROPERTYKEY key;
                    if (FAILED(Read(pPropCols, &key, sizeof(key))))
                        break;
                    FindOrAddPropColumn(key);
                }
            }
        }
    }
    else
    {
        if (FAILED(hr = (m_pShellBrowser ? m_pShellBrowser->GetViewStateStream(STGM_READ, &pS) : E_UNEXPECTED)))
        {
        loadfallback:
            hr = GetDefaultViewStream(STGM_READ, &pS);
            fallback = true;
        }
        if (FAILED(hr) || FAILED(hr = Read(pS, &cvs, sizeof(cvs))))
            return hr;
        if (cvs.Signature != cvs.SIG)
            return HResultFromWin32(ERROR_INVALID_DATA);
        hrColumns = LoadColumnsStream(cols, pS);
    }
    /* A saved mode we cannot show (Tile or Thumbstrip from an older build) would
       come up as List: keep the folder type default instead */
    if (IsShowableFolderViewMode(cvs.FolderSettings.ViewMode))
    {
        m_FolderSettings.ViewMode = cvs.FolderSettings.ViewMode;
        /* The saved view replaces the folder type default, icon size included
           (a bag saved without IconSize means the standard size) */
        m_IconSize = (m_FolderSettings.ViewMode == FVM_ICON && savedIconSize >= 16 && savedIconSize <= 256)
                   ? savedIconSize : 0;
    }
    m_FolderSettings.fFlags &= ~cvs.VALIDFWF;
    m_FolderSettings.fFlags |= cvs.FolderSettings.fFlags & cvs.VALIDFWF;
    if (pPB && !(m_FolderSettings.fFlags & FWF_AUTOARRANGE))
    {
        WCHAR name[MAX_PATH];
        CComPtr<IStream> pItemPos;
        if (GetItemPositionsName(name, _countof(name)) &&
            SUCCEEDED(SHPropertyBag_ReadStream(pPB, name, &pItemPos)))
        {
            LoadItemPositions(pItemPos);
        }
    }
    if (SUCCEEDED(hrColumns))
    {
        BOOL failed = FALSE;
        if ((m_LoadColumnsList = DPA_Create(cols.Count)) != NULL)
        {
            UINT kept = 0;
            for (UINT i = 0; i < cols.Count; ++i)
            {
                UINT foldCol = LOWORD(cols.Columns[i]);
                if (IsPropColumn(foldCol) && !PropColumnKey(foldCol))
                    continue; // a property column this view no longer knows
                failed |= !DPA_SetPtr(m_LoadColumnsList, kept++, UlongToPtr(cols.Columns[i]));
            }
            cols.Count = kept;
        }
        if (failed || !cols.Count)
        {
            DPA_Destroy(m_LoadColumnsList);
            m_LoadColumnsList = NULL;
        }
    }
    m_sortInfo.bLoadedFromViewState = !fallback && m_LoadColumnsList && (int)cvs.SortColId != LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN;
    m_sortInfo.bColumnIsFolderColumn = TRUE;
    m_sortInfo.Direction = cvs.SortDir > 0 ? 1 : -1;
    m_sortInfo.ListColumn = cvs.SortColId;
    return hr;
}

HRESULT CDefView::SaveViewState(IStream *pStream)
{
    if (!m_ListView.m_hWnd)
        return E_UNEXPECTED;
    int sortcol = MapListColumnToFolderColumn(m_sortInfo.ListColumn);
    PERSISTCLASSICVIEWSTATE cvs;
    cvs.SortColId = sortcol >= 0 ? (WORD)sortcol : 0;
    cvs.SortDir = m_sortInfo.Direction;
    PERSISTCOLUMNS cols;
    cols.Signature = PERSISTCOLUMNS::SIG;
    cols.Count = 0;
    LVCOLUMN lvc;
    lvc.mask = LVCF_WIDTH;
    for (UINT i = 0, j = 0; i < PERSISTCOLUMNS::MAXCOUNT && ListView_GetColumn(m_ListView, j, &lvc); ++j)
    {
        HRESULT hr = MapListColumnToFolderColumn(j);
        if (SUCCEEDED(hr))
        {
            cols.Columns[i] = MAKELONG(hr, lvc.cx);
            cols.Count = ++i;
        }
    }
    UINT cbColumns = FIELD_OFFSET(PERSISTCOLUMNS, Columns) + (sizeof(*cols.Columns) * cols.Count);
    UpdateFolderViewFlags();

    IPropertyBag *pPB;
    HRESULT hr = S_OK;
    if (pStream)
    {
        pStream->AddRef();
        goto stream;
    }
    hr = IUnknown_QueryServicePropertyBag(m_pShellBrowser, SHGVSPB_FOLDER, IID_PPV_ARG(IPropertyBag, &pPB));
    if (SUCCEEDED(hr))
    {
        UINT uViewMode;
        GetCurrentViewMode(&uViewMode);
        hr = SHPropertyBag_WriteDWORD(pPB, L"Mode", uViewMode);
        if (uViewMode == FVM_ICON && m_IconSize > 0)
            SHPropertyBag_WriteDWORD(pPB, L"IconSize", m_IconSize);
        else
            SHPropertyBag_Delete(pPB, L"IconSize");
        SHPropertyBag_WriteDWORD(pPB, L"FFlags", m_FolderSettings.fFlags);
        SHPropertyBag_WriteDWORD(pPB, L"Sort", cvs.SortColId);
        SHPropertyBag_WriteDWORD(pPB, L"SortDir", cvs.SortDir);
        if (m_GroupFolderCol >= 0)
        {
            SHPropertyBag_WriteDWORD(pPB, L"GroupBy", (DWORD)m_GroupFolderCol);
            SHPropertyBag_WriteDWORD(pPB, L"GroupDir", (DWORD)(INT)m_GroupDir);
        }
        else
        {
            SHPropertyBag_Delete(pPB, L"GroupBy");
            SHPropertyBag_Delete(pPB, L"GroupDir");
        }
        pStream = cols.Count ? SHCreateMemStream((LPBYTE)&cols, cbColumns) : NULL;
        if (!pStream || FAILED(SHPropertyBag_WriteStream(pPB, L"ColInfo", pStream)))
            SHPropertyBag_Delete(pPB, L"ColInfo");
        // The keys of the property-backed columns, in the order the column ids refer to
        UINT propCount = DPA_GetPtrCount(m_PropColumns);
        CComPtr<IStream> pPropCols;
        if (propCount && (pPropCols = SHCreateMemStream(NULL, 0)) != NULL)
        {
            ULONG written;
            pPropCols->Write(&propCount, sizeof(propCount), &written);
            for (UINT i = 0; i < propCount; ++i)
                pPropCols->Write(DPA_GetPtr(m_PropColumns, i), sizeof(PROPERTYKEY), &written);
            LARGE_INTEGER zero = { { 0 } };
            pPropCols->Seek(zero, STREAM_SEEK_SET, NULL);
            if (FAILED(SHPropertyBag_WriteStream(pPB, L"PropCols", pPropCols)))
                SHPropertyBag_Delete(pPB, L"PropCols");
        }
        else
            SHPropertyBag_Delete(pPB, L"PropCols");
        WCHAR name[MAX_PATH];
        if (GetItemPositionsName(name, _countof(name)))
        {
            CComPtr<IStream> pItemPos;
            HRESULT hrItemPos = E_FAIL;
            if (GetAutoArrange() == S_FALSE && !IsComputerTileView())
            {
                pItemPos.Attach(SHCreateMemStream(NULL, 0));
                hrItemPos = pItemPos ? SaveItemPositions(pItemPos) : E_OUTOFMEMORY;
            }
            if (FAILED(hrItemPos) || FAILED(SHPropertyBag_WriteStream(pPB, name, pItemPos)))
                SHPropertyBag_Delete(pPB, name);
        }
        pPB->Release();
    }
    else if (SUCCEEDED(hr = (m_pShellBrowser ? m_pShellBrowser->GetViewStateStream(STGM_WRITE, &pStream) : E_UNEXPECTED)))
    {
    stream:
        ULONG written;
        cvs.Signature = cvs.SIG;
        cvs.FolderSettings = m_FolderSettings;
        hr = pStream->Write(&cvs, sizeof(cvs), &written);
        if (SUCCEEDED(hr))
            hr = pStream->Write(&cols, cbColumns, &written);
    }
    // TODO: else if (SUCCEEDED(_DoFolderViewCB(SFVM_GETCOLUMNSTREAM)))
    if (pStream)
        pStream->Release();
    return hr;
}

HRESULT STDMETHODCALLTYPE CDefView::GetClassID(CLSID *pClassID)
{
    if (!pClassID)
        return E_POINTER;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::Initialize(PCIDLIST_ABSOLUTE pidl)
{
    if (!pidl || !m_pidlParent || !ILIsEqual(pidl, m_pidlParent))
        return E_FAIL;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::LoadHistory(IStream *pStream, IBindCtx *pbc)
{
    PERSISTCLASSICVIEWSTATE cvs;
    ULONG cbRead = 0;

    if (!pStream)
        return E_INVALIDARG;
    HRESULT hr = pStream->Read(&cvs, sizeof(cvs), &cbRead);
    if (FAILED(hr))
        return hr;
    if (cbRead != sizeof(cvs) || cvs.Signature != cvs.SIG)
        return HResultFromWin32(ERROR_INVALID_DATA);

    SetCurrentViewMode(cvs.FolderSettings.ViewMode);
    SetCurrentFolderFlags(cvs.VALIDFWF, cvs.FolderSettings.fFlags);
    if (m_ListView)
    {
        hr = MapFolderColumnToListColumn(cvs.SortColId);
        if (SUCCEEDED(hr))
        {
            m_sortInfo.ListColumn = hr;
            m_sortInfo.Direction = cvs.SortDir;
            _Sort(-1);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SaveHistory(IStream *pStream)
{
    if (!pStream)
        return E_INVALIDARG;
    return SaveViewState(pStream);
}

HRESULT STDMETHODCALLTYPE CDefView::SetPositionCookie(DWORD dwPositioncookie)
{
    m_dwPositionCookie = dwPositioncookie;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetPositionCookie(DWORD *pdwPositioncookie)
{
    if (!pdwPositioncookie)
        return E_POINTER;
    *pdwPositioncookie = m_dwPositionCookie;
    return S_OK;
}

HRESULT WINAPI CDefView::SaveViewState()
{
    if (!(m_FolderSettings.fFlags & FWF_NOBROWSERVIEWSTATE))
        return SaveViewState(NULL);
    return S_FALSE;
}

#define UPDATEFOLDERVIEWFLAGS(bits, bit, set) ( (bits) = ((bits) & ~(bit)) | ((set) ? (bit) : 0) )
void CDefView::UpdateFolderViewFlags()
{
    UPDATEFOLDERVIEWFLAGS(m_FolderSettings.fFlags, FWF_AUTOARRANGE, GetAutoArrange() == S_OK);
    UPDATEFOLDERVIEWFLAGS(m_FolderSettings.fFlags, FWF_SNAPTOGRID, _GetSnapToGrid() == S_OK);
    UPDATEFOLDERVIEWFLAGS(m_FolderSettings.fFlags, FWF_NOGROUPING, !ListView_IsGroupViewEnabled(m_ListView.m_hWnd));
}

UINT CDefView::GetItemActivateFlags()
{
    SHELLSTATE ss;
    SHGetSetSettings(&ss, SSF_DOUBLECLICKINWEBVIEW | SSF_WIN95CLASSIC, FALSE);
    return ((m_FolderSettings.fFlags & FWF_SINGLECLICKACTIVATE) || (!ss.fDoubleClickInWebView && !ss.fWin95Classic))
            ? (LVS_EX_TRACKSELECT | LVS_EX_ONECLICKACTIVATE) : 0;
}

HRESULT WINAPI CDefView::SelectItem(PCUITEMID_CHILD pidl, UINT uFlags)
{
    int i;

    TRACE("(%p)->(pidl=%p, 0x%08x) stub\n", this, pidl, uFlags);

    if (!m_ListView)
    {
        ERR("!m_ListView\n");
        return E_FAIL;
    }

    i = LV_FindItemByPidl(pidl);
    if (i == -1)
        return S_OK;

    LVITEMW lvItem = {0};
    lvItem.mask = LVIF_STATE;
    lvItem.stateMask = LVIS_SELECTED | LVIS_FOCUSED;

    while (m_ListView.GetItem(&lvItem))
    {
        if (lvItem.iItem == i)
        {
            if (uFlags & SVSI_SELECT)
                lvItem.state |= LVIS_SELECTED;
            else
                lvItem.state &= ~LVIS_SELECTED;

            if (uFlags & SVSI_FOCUSED)
                lvItem.state |= LVIS_FOCUSED;
            else
                lvItem.state &= ~LVIS_FOCUSED;
        }
        else
        {
            if (uFlags & SVSI_DESELECTOTHERS)
            {
                lvItem.state &= ~LVIS_SELECTED;
            }
            lvItem.state &= ~LVIS_FOCUSED;
        }

        m_ListView.SetItem(&lvItem);
        lvItem.iItem++;
    }

    if (uFlags & SVSI_ENSUREVISIBLE)
        m_ListView.EnsureVisible(i, FALSE);

    if((uFlags & SVSI_EDIT) == SVSI_EDIT)
        m_ListView.EditLabel(i);

    return S_OK;
}

HRESULT WINAPI CDefView::GetItemObject(UINT uItem, REFIID riid, LPVOID *ppvOut)
{
    HRESULT hr = E_NOINTERFACE;

    TRACE("(%p)->(uItem=0x%08x,\n\tIID=%s, ppv=%p)\n", this, uItem, debugstr_guid(&riid), ppvOut);

    if (!ppvOut)
        return E_INVALIDARG;

    *ppvOut = NULL;

    switch (uItem)
    {
        case SVGIO_BACKGROUND:
            if (IsEqualIID(riid, IID_IContextMenu))
            {
                hr = CDefViewBckgrndMenu_CreateInstance(m_pSFParent, riid, ppvOut);
                if (FAILED_UNEXPECTEDLY(hr))
                    return hr;

                IUnknown_SetSite(*((IUnknown**)ppvOut), (IShellView *)this);
            }
            else if (IsEqualIID(riid, IID_IDispatch))
            {
                if (m_pShellFolderViewDual == NULL)
                {
                    hr = CDefViewDual_Constructor(IID_PPV_ARG(IShellFolderViewDual, &m_pShellFolderViewDual));
                    if (FAILED_UNEXPECTEDLY(hr))
                        return hr;

                    CComPtr<IShellService> pShellService;
                    if (SUCCEEDED(m_pShellFolderViewDual->QueryInterface(IID_PPV_ARG(IShellService, &pShellService))))
                        pShellService->SetOwner(static_cast<IShellView *>(this));
                }
                hr = m_pShellFolderViewDual->QueryInterface(riid, ppvOut);
            }
            else if (IsEqualIID(riid, IID_IPersistHistory))
            {
                hr = QueryInterface(riid, ppvOut);
            }
            break;
        case SVGIO_SELECTION:
            GetSelections();
            hr = m_pSFParent->GetUIObjectOf(m_hWnd, m_cidl, m_apidl, riid, 0, ppvOut);
            if (FAILED_UNEXPECTEDLY(hr))
                return hr;

            if (IsEqualIID(riid, IID_IContextMenu))
                IUnknown_SetSite(*((IUnknown**)ppvOut), (IShellView *)this);

            break;
    }

    TRACE("-- (%p)->(interface=%p)\n", this, *ppvOut);

    return hr;
}

/*
 * Folder types, as Windows: each file system folder has a type (Generic,
 * Documents, Pictures, ...) and HKLM\...\Explorer\FolderTypes\{type}\TopViews
 * gives its default view. The type comes from desktop.ini [ViewState]
 * FolderType, else from the known folder (FolderDescriptions\{id}\FolderTypeID
 * overrides the built-in type), else Generic.
 */
#define REGSTR_PATH_FOLDERTYPES REGSTR_PATH_EXPLORER L"\\FolderTypes"

static const GUID FOLDERTYPEID_DownloadsLocal =
    { 0x885a186e, 0xa440, 0x4ada, { 0x81, 0x2b, 0xdb, 0x87, 0x1b, 0x94, 0x22, 0x59 } };

static const struct
{
    GUID Folder;
    const GUID *Type;
} g_KnownFolderTypes[] =
{
    /* FOLDERID_Documents */
    { { 0xfdd39ad0, 0x238f, 0x46af, { 0xad, 0xb4, 0x6c, 0x85, 0x48, 0x03, 0x69, 0xc7 } }, &FOLDERTYPEID_Documents },
    /* FOLDERID_Downloads */
    { { 0x374de290, 0x123f, 0x4565, { 0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b } }, &FOLDERTYPEID_DownloadsLocal },
    /* FOLDERID_Music */
    { { 0x4bd8d571, 0x6d19, 0x48d3, { 0xbe, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0e, 0x43 } }, &FOLDERTYPEID_Music },
    /* FOLDERID_Pictures */
    { { 0x33e28130, 0x4e1e, 0x4676, { 0x83, 0x5a, 0x98, 0x39, 0x5c, 0x3b, 0xc3, 0xbb } }, &FOLDERTYPEID_Pictures },
    /* FOLDERID_Videos */
    { { 0x18989b1d, 0x99b5, 0x455b, { 0x84, 0x1c, 0xab, 0x7c, 0x74, 0xe4, 0xdd, 0xfc } }, &FOLDERTYPEID_Videos },
};

/* desktop.ini FolderType: a GUID or a CanonicalName under FolderTypes */
static BOOL
FolderTypeFromName(PCWSTR pszName, GUID *pType)
{
    WCHAR szKey[64], szCanonical[64];
    HKEY hTypes;
    DWORD i, cch, cb;
    BOOL bFound = FALSE;

    if (pszName[0] == L'{')
        return SUCCEEDED(CLSIDFromString(pszName, pType));

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, REGSTR_PATH_FOLDERTYPES, 0, KEY_READ, &hTypes) != ERROR_SUCCESS)
        return FALSE;
    for (i = 0; !bFound; ++i)
    {
        cch = _countof(szKey);
        if (RegEnumKeyExW(hTypes, i, szKey, &cch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        cb = sizeof(szCanonical);
        if (SHRegGetValueW(hTypes, szKey, L"CanonicalName", SRRF_RT_REG_SZ, NULL, szCanonical, &cb) == ERROR_SUCCESS &&
            !_wcsicmp(szCanonical, pszName))
        {
            bFound = SUCCEEDED(CLSIDFromString(szKey, pType));
        }
    }
    RegCloseKey(hTypes);
    return bFound;
}

static BOOL
GetFolderTypeOfIDList(PCIDLIST_ABSOLUTE pidl, GUID *pType)
{
    WCHAR szPath[MAX_PATH], szIni[MAX_PATH], szValue[64], szKey[128], szGuid[40];
    DWORD cb;
    UINT i;

    if (!SHGetPathFromIDListW(pidl, szPath))
        return FALSE; /* not a file system folder: its view callback decides */

    /* desktop.ini is honoured only in read-only or system folders */
    if (PathIsSystemFolderW(szPath, 0) &&
        PathCombineW(szIni, szPath, L"desktop.ini") &&
        GetPrivateProfileStringW(L"ViewState", L"FolderType", NULL, szValue, _countof(szValue), szIni) &&
        FolderTypeFromName(szValue, pType))
    {
        return TRUE;
    }

    /* Compare targets, not PIDLs: the same folder can be reached through a
       virtual item (My Documents) or through its path */
    for (i = 0; i < _countof(g_KnownFolderTypes); ++i)
    {
        PWSTR pszKnown = NULL;
        BOOL bMatch;

        if (FAILED(SHGetKnownFolderPath(g_KnownFolderTypes[i].Folder, KF_FLAG_DONT_VERIFY, NULL, &pszKnown)))
            continue;
        bMatch = !lstrcmpiW(pszKnown, szPath);
        CoTaskMemFree(pszKnown);
        if (!bMatch)
            continue;

        *pType = *g_KnownFolderTypes[i].Type;
        StringFromGUID2(g_KnownFolderTypes[i].Folder, szGuid, _countof(szGuid));
        StringCchPrintfW(szKey, _countof(szKey), L"%s\\FolderDescriptions\\%s", REGSTR_PATH_EXPLORER, szGuid);
        cb = sizeof(szValue);
        if (SHRegGetValueW(HKEY_LOCAL_MACHINE, szKey, L"FolderTypeID", SRRF_RT_REG_SZ, NULL, szValue, &cb) == ERROR_SUCCESS)
            CLSIDFromString(szValue, pType);
        return TRUE;
    }

    *pType = FOLDERTYPEID_Generic;
    return TRUE;
}

BOOL CDefView::GetFolderTypeDefaultView(FOLDERVIEWMODE *pMode, INT *pIconSize)
{
    PIDLIST_ABSOLUTE pidl = NULL;
    GUID Type;
    WCHAR szGuid[40], szKey[200];
    DWORD dwMode, dwSize, cb;
    BOOL bFound;

    *pIconSize = 0;
    if (m_FolderSettings.fFlags & FWF_DESKTOP)
        return FALSE;
    if (FAILED(SHGetIDListFromObject(m_pSFParent, &pidl)))
        return FALSE;
    bFound = GetFolderTypeOfIDList(pidl, &Type);
    ILFree(pidl);
    if (!bFound)
        return FALSE;

    StringFromGUID2(Type, szGuid, _countof(szGuid));
    StringCchPrintfW(szKey, _countof(szKey),
                     L"%s\\%s\\TopViews\\{00000000-0000-0000-0000-000000000000}",
                     REGSTR_PATH_FOLDERTYPES, szGuid);
    cb = sizeof(dwMode);
    if (SHRegGetValueW(HKEY_LOCAL_MACHINE, szKey, L"LogicalViewMode", SRRF_RT_REG_DWORD, NULL, &dwMode, &cb) != ERROR_SUCCESS)
        return FALSE;

    switch (dwMode)
    {
        case FLVM_DETAILS: *pMode = FVM_DETAILS; break;
        case FLVM_TILES:   *pMode = FVM_TILE;    break;
        case FLVM_ICONS:   *pMode = FVM_ICON;    break;
        case FLVM_LIST:    *pMode = FVM_LIST;    break;
        case FLVM_CONTENT: *pMode = FVM_CONTENT; break;
        default:           return FALSE;
    }
    if (!IsSupportedFolderViewMode(*pMode))
        return FALSE;

    cb = sizeof(dwSize);
    if (*pMode == FVM_ICON &&
        SHRegGetValueW(HKEY_LOCAL_MACHINE, szKey, L"IconSize", SRRF_RT_REG_DWORD, NULL, &dwSize, &cb) == ERROR_SUCCESS &&
        dwSize >= 16 && dwSize <= 256)
    {
        *pIconSize = (INT)dwSize;
    }
    return TRUE;
}

FOLDERVIEWMODE CDefView::GetDefaultViewMode()
{
    FOLDERVIEWMODE mode = (m_FolderSettings.fFlags & FWF_DESKTOP) ? FVM_ICON : FVM_DETAILS;
    FOLDERVIEWMODE temp = FVM_AUTO;
    INT iconSize;
    /* A folder whose view callback names a mode (Control Panel, Find) keeps it */
    if (SUCCEEDED(_DoFolderViewCB(SFVM_DEFVIEWMODE, 0, (LPARAM)&temp)) && IsSupportedFolderViewMode(temp))
    {
        mode = temp;
    }
    else if (GetFolderTypeDefaultView(&temp, &iconSize))
    {
        mode = temp;
        if (iconSize > 0)
            m_IconSize = iconSize;
    }
    return mode;
}

HRESULT STDMETHODCALLTYPE CDefView::GetCurrentViewMode(UINT *pViewMode)
{
    TRACE("(%p)->(%p), stub\n", this, pViewMode);

    if (!pViewMode)
        return E_INVALIDARG;

    *pViewMode = m_FolderSettings.ViewMode;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetCurrentViewMode(UINT ViewMode)
{
    DWORD dwStyle;
    TRACE("(%p)->(%u), stub\n", this, ViewMode);

    /* It's not redundant to check FVM_AUTO because it's a (UINT)-1 */
    if ((INT)ViewMode == FVM_AUTO)
        ViewMode = GetDefaultViewMode();
    if ((INT)ViewMode < FVM_FIRST || (INT)ViewMode > FVM_LAST)
        return S_OK;
    /* Do not show a mode we cannot draw as List, nor save it for the folder */
    if (!IsShowableFolderViewMode(ViewMode))
        return E_NOTIMPL;
    /* This PC draws its own tiles in icon mode */
    if (m_IsComputerFolder && (ViewMode == FVM_TILE || ViewMode == FVM_THUMBNAIL))
        ViewMode = FVM_ICON;

    /* Windows before Vista uses LVM_SETVIEW and possibly
       LVM_SETEXTENDEDLISTVIEWSTYLE to set the style of the listview,
       while later versions seem to accomplish this through other
       means. */
    switch (ViewMode)
    {
        case FVM_ICON:      dwStyle = LVS_ICON;      break;
        case FVM_THUMBNAIL: dwStyle = LVS_ICON;      break;
        case FVM_SMALLICON: dwStyle = LVS_SMALLICON; break;
        case FVM_LIST:      dwStyle = LVS_LIST;      break;
        case FVM_DETAILS:   dwStyle = LVS_REPORT;    break;
        case FVM_CONTENT:   dwStyle = LVS_REPORT;    break;
        case FVM_TILE:      dwStyle = LVS_ICON;      break;
        default:
            FIXME("ViewMode %d not implemented\n", ViewMode);
            dwStyle = LVS_LIST;
            break;
    }

    bool wasComputerTileView = IsComputerTileView();

    /* This will not necessarily be the actual mode set above.
       This mimics the behavior of Windows XP. */
    m_FolderSettings.ViewMode = ViewMode;
    m_ListView.ModifyStyle(LVS_TYPEMASK, dwStyle);
    ApplyListViewMode();
    if (IsComputerTileView())
    {
        m_ComputerNeedsFinalArrange = true;
        m_ListView.ModifyStyle(LVS_AUTOARRANGE, 0);
        ArrangeComputerView();
    }
    else
    {
        if (wasComputerTileView && (m_FolderSettings.fFlags & FWF_AUTOARRANGE))
            m_ListView.ModifyStyle(0, LVS_AUTOARRANGE);
        ListView_SetIconSpacing(m_ListView, -1, -1);
        if (GetAutoArrange() == S_OK)
            m_ListView.Arrange(LVA_DEFAULT);
        m_ListView.InvalidateRect(NULL, TRUE);
    }
    ApplyViewIconSize();
    CheckToolbar();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetFolder(REFIID riid, void **ppv)
{
    if (m_pSFParent == NULL)
        return E_FAIL;

    return m_pSFParent->QueryInterface(riid, ppv);
}

HRESULT STDMETHODCALLTYPE CDefView::Item(int iItemIndex, PITEMID_CHILD *ppidl)
{
    PCUITEMID_CHILD pidl = _PidlByItem(iItemIndex);
    if (pidl)
    {
        *ppidl = ILClone(pidl);
        return S_OK;
    }

    *ppidl = 0;
    return E_INVALIDARG;
}

HRESULT STDMETHODCALLTYPE CDefView::ItemCount(UINT uFlags, int *pcItems)
{
    TRACE("(%p)->(%u %p)\n", this, uFlags, pcItems);
    if (uFlags != SVGIO_ALLVIEW && uFlags != SVGIO_SELECTION)
        FIXME("some flags unsupported, %x\n", uFlags & ~(SVGIO_ALLVIEW | SVGIO_SELECTION));
    if ((uFlags & SVGIO_TYPE_MASK) == SVGIO_SELECTION)
        *pcItems = m_ListView.GetSelectedCount();
    else
        *pcItems = m_ListView.GetItemCount();
    return S_OK;
}

HRESULT CDefView::GetViewItems(UINT uFlags, CSimpleArray<PCUITEMID_CHILD> &Items)
{
    int lvIndex = -1;

    if (!m_ListView)
        return E_FAIL;

    switch (uFlags & SVGIO_TYPE_MASK)
    {
        case SVGIO_SELECTION:
            while ((lvIndex = m_ListView.GetNextItem(lvIndex, LVNI_SELECTED)) > -1)
            {
                if (!Items.Add(_PidlByItem(lvIndex)))
                    return E_OUTOFMEMORY;
            }
            return S_OK;
        case SVGIO_ALLVIEW:
        case SVGIO_CHECKED:
            for (lvIndex = 0; lvIndex < m_ListView.GetItemCount(); lvIndex++)
            {
                if ((uFlags & SVGIO_TYPE_MASK) == SVGIO_CHECKED && !ListView_GetCheckState(m_ListView, lvIndex))
                    continue;
                if (!Items.Add(_PidlByItem(lvIndex)))
                    return E_OUTOFMEMORY;
            }
            return S_OK;
    }
    return E_INVALIDARG;
}

HRESULT STDMETHODCALLTYPE CDefView::Items(UINT uFlags, REFIID riid, void **ppv)
{
    CSimpleArray<PCUITEMID_CHILD> items;
    HRESULT hr;

    if (!ppv)
        return E_POINTER;
    *ppv = NULL;

    hr = GetViewItems(uFlags, items);
    if (FAILED(hr))
        return hr;

    if (IsEqualIID(riid, IID_IEnumIDList))
    {
        CComPtr<CEnumIDListBase> pEnum;
        hr = ShellObjectCreator(pEnum);
        if (FAILED_UNEXPECTEDLY(hr))
            return hr;
        for (int i = 0; i < items.GetSize(); i++)
        {
            LPITEMIDLIST pidl = ILClone(items[i]);
            if (!pidl || !pEnum->AddToEnumList(pidl))
            {
                ILFree(pidl);
                return E_OUTOFMEMORY;
            }
        }
        return pEnum->QueryInterface(riid, ppv);
    }

    if (!items.GetSize())
        return HRESULT_FROM_WIN32(ERROR_NO_DATA);

    if (IsEqualIID(riid, IID_IDataObject))
        return m_pSFParent->GetUIObjectOf(m_hWnd, items.GetSize(), items.GetData(), riid, NULL, ppv);

    if (IsEqualIID(riid, IID_IShellItemArray))
        return SHCreateShellItemArray(m_pidlParent, m_pSFParent, items.GetSize(), items.GetData(), (IShellItemArray **)ppv);

    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSelectionMarkedItem(int *piItem)
{
    TRACE("(%p)->(%p)\n", this, piItem);

    *piItem = m_ListView.GetSelectionMark();

    return *piItem >= 0 ? S_OK : S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDefView::GetFocusedItem(int *piItem)
{
    TRACE("(%p)->(%p)\n", this, piItem);

    *piItem = m_ListView.GetNextItem(-1, LVNI_FOCUSED);

    return *piItem >= 0 ? S_OK : S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDefView::GetItemPosition(PCUITEMID_CHILD pidl, POINT *ppt)
{
    if (!m_ListView)
    {
        ERR("!m_ListView\n");
        return E_FAIL;
    }

    int lvIndex = LV_FindItemByPidl(pidl);
    if (lvIndex == -1 || ppt == NULL)
        return E_INVALIDARG;

    m_ListView.GetItemPosition(lvIndex, ppt);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSpacing(POINT *ppt)
{
    TRACE("(%p)->(%p)\n", this, ppt);

    if (!m_ListView)
    {
        ERR("!m_ListView\n");
        return S_FALSE;
    }

    if (ppt)
    {
        SIZE spacing;
        m_ListView.GetItemSpacing(spacing);

        ppt->x = spacing.cx;
        ppt->y = spacing.cy;
    }

    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetDefaultSpacing(POINT *ppt)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::GetAutoArrange()
{
    return ((m_ListView.GetStyle() & LVS_AUTOARRANGE) ? S_OK : S_FALSE);
}

HRESULT CDefView::_GetSnapToGrid()
{
    DWORD dwExStyle = (DWORD)m_ListView.SendMessage(LVM_GETEXTENDEDLISTVIEWSTYLE, 0, 0);
    return ((dwExStyle & LVS_EX_SNAPTOGRID) ? S_OK : S_FALSE);
}

HRESULT STDMETHODCALLTYPE CDefView::SelectItem(int iItem, DWORD dwFlags)
{
    LVITEMW lvItem;

    TRACE("(%p)->(%d, %x)\n", this, iItem, dwFlags);

    lvItem.state = 0;
    lvItem.stateMask = LVIS_SELECTED;

    if (dwFlags & SVSI_ENSUREVISIBLE)
        m_ListView.EnsureVisible(iItem, 0);

    /* all items */
    if (dwFlags & SVSI_DESELECTOTHERS)
        m_ListView.SetItemState(-1, 0, LVIS_SELECTED);

    /* this item */
    if (dwFlags & SVSI_SELECT)
        lvItem.state |= LVIS_SELECTED;

    if (dwFlags & SVSI_FOCUSED)
        lvItem.stateMask |= LVIS_FOCUSED;

    m_ListView.SetItemState(iItem, lvItem.state, lvItem.stateMask);

    if ((dwFlags & SVSI_EDIT) == SVSI_EDIT)
        m_ListView.EditLabel(iItem);

    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SelectAndPositionItems(UINT cidl, PCUITEMID_CHILD_ARRAY apidl, POINT *apt, DWORD dwFlags)
{
    ASSERT(m_ListView);
    m_ListView.SetItemState(-1, 0, LVIS_SELECTED); // Reset the selection
    for (UINT i = 0 ; i < cidl; i++)
    {
        int lvIndex = LV_FindItemByPidl(apidl[i]);
        if (lvIndex != -1)
            SelectAndPositionItem(lvIndex, dwFlags, apt ? &apt[i] : NULL);
    }
    return S_OK;
}


// IFolderView2 implementation

HRESULT STDMETHODCALLTYPE CDefView::SetGroupBy(REFPROPERTYKEY key, BOOL ascending)
{
    if (IsEqualGUID(key.fmtid, GUID_NULL) && key.pid == 0)
        return S_OK;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::GetGroupBy(PROPERTYKEY *pkey, BOOL *ascending)
{
    if (!pkey)
        return E_POINTER;
    pkey->fmtid = GUID_NULL;
    pkey->pid = 0;
    if (ascending)
        *ascending = TRUE;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetViewProperty(PCUITEMID_CHILD pidl, REFPROPERTYKEY propkey, REFPROPVARIANT propvar)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::GetViewProperty(PCUITEMID_CHILD pidl, REFPROPERTYKEY propkey, PROPVARIANT *propvar)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetTileViewProperties(PCUITEMID_CHILD pidl, LPCWSTR prop_list)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetExtendedTileViewProperties(PCUITEMID_CHILD pidl, LPCWSTR prop_list)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetText(FVTEXTTYPE type, LPCWSTR text)
{
    return E_NOTIMPL;
}

void CDefView::ApplyFolderFlags(DWORD dwOldFlags)
{
    DWORD dwChanged = dwOldFlags ^ m_FolderSettings.fFlags;
    DWORD dwFlags = m_FolderSettings.fFlags;

    if (!m_ListView)
        return;

    if ((dwChanged & FWF_AUTOARRANGE) && !IsComputerTileView())
        m_ListView.ModifyStyle((dwFlags & FWF_AUTOARRANGE) ? 0 : LVS_AUTOARRANGE, (dwFlags & FWF_AUTOARRANGE) ? LVS_AUTOARRANGE : 0);
    if (dwChanged & FWF_SINGLESEL)
        m_ListView.ModifyStyle((dwFlags & FWF_SINGLESEL) ? 0 : LVS_SINGLESEL, (dwFlags & FWF_SINGLESEL) ? LVS_SINGLESEL : 0);
    if (dwChanged & FWF_NOCOLUMNHEADER)
        m_ListView.ModifyStyle((dwFlags & FWF_NOCOLUMNHEADER) ? 0 : LVS_NOCOLUMNHEADER, (dwFlags & FWF_NOCOLUMNHEADER) ? LVS_NOCOLUMNHEADER : 0);
    if (dwChanged & FWF_SNAPTOGRID)
        m_ListView.SetExtendedListViewStyle(LVS_EX_SNAPTOGRID, (dwFlags & FWF_SNAPTOGRID) ? LVS_EX_SNAPTOGRID : 0);
    if (dwChanged & FWF_FULLROWSELECT)
        m_ListView.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT, (dwFlags & FWF_FULLROWSELECT) ? LVS_EX_FULLROWSELECT : 0);
    if (dwChanged & FWF_CHECKSELECT)
        m_ListView.SetExtendedListViewStyle(LVS_EX_CHECKBOXES, (dwFlags & FWF_CHECKSELECT) ? LVS_EX_CHECKBOXES : 0);
    if (dwChanged & FWF_NOCLIENTEDGE)
        m_ListView.ModifyStyleEx((dwFlags & FWF_NOCLIENTEDGE) ? WS_EX_CLIENTEDGE : 0, (dwFlags & FWF_NOCLIENTEDGE) ? 0 : WS_EX_CLIENTEDGE, SWP_FRAMECHANGED);
    if (dwChanged & (FWF_AUTOARRANGE | FWF_SNAPTOGRID))
        m_ListView.Arrange(LVA_DEFAULT);
}

HRESULT STDMETHODCALLTYPE CDefView::SetCurrentFolderFlags(DWORD mask, DWORD flags)
{
    DWORD dwOldFlags = m_FolderSettings.fFlags;

    m_FolderSettings.fFlags = (dwOldFlags & ~mask) | (flags & mask);
    ApplyFolderFlags(dwOldFlags);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetCurrentFolderFlags(DWORD *flags)
{
    if (flags)
        *flags = m_FolderSettings.fFlags;
    return S_OK;
}

HRESULT CDefView::FindListColumnByKey(REFPROPERTYKEY key, int *pListCol)
{
    if (!m_pSF2Parent)
        return E_NOTIMPL;

    for (UINT FoldCol = 0;; FoldCol++)
    {
        SHCOLUMNID scid;
        if (FAILED(m_pSF2Parent->MapColumnToSCID(FoldCol, &scid)))
            break;
        if (!IsEqualGUID(scid.fmtid, key.fmtid) || scid.pid != key.pid)
            continue;
        HRESULT hr = MapFolderColumnToListColumn(FoldCol);
        if (FAILED(hr))
            return hr;
        *pListCol = hr;
        return S_OK;
    }
    return E_INVALIDARG;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSortColumnCount(int *columns)
{
    if (!columns)
        return E_POINTER;
    *columns = (m_sortInfo.ListColumn != LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN) ? 1 : 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetSortColumns(const SORTCOLUMN *columns, int count)
{
    int ListCol;
    HRESULT hr;

    if (!columns || count < 1)
        return E_INVALIDARG;

    hr = FindListColumnByKey(columns[0].propkey, &ListCol);
    if (FAILED(hr))
        return hr;

    if (!_Sort(ListCol))
        return E_FAIL;
    if ((m_sortInfo.Direction > 0) != (columns[0].direction == SORT_ASCENDING) && !_Sort(ListCol))
        return E_FAIL;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSortColumns(SORTCOLUMN *columns, int count)
{
    SHCOLUMNID scid;
    HRESULT hr;

    if (!columns || count < 1)
        return E_INVALIDARG;
    if (m_sortInfo.ListColumn == LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN || !m_pSF2Parent)
        return E_FAIL;

    hr = m_pSF2Parent->MapColumnToSCID(MapListColumnToFolderColumn(m_sortInfo.ListColumn), &scid);
    if (FAILED(hr))
        return hr;
    columns[0].propkey.fmtid = scid.fmtid;
    columns[0].propkey.pid = scid.pid;
    columns[0].direction = (m_sortInfo.Direction < 0) ? SORT_DESCENDING : SORT_ASCENDING;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetItem(int item, REFIID riid, void **ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = NULL;

    PCUITEMID_CHILD pidl = _PidlByItem(item);
    if (!pidl)
        return E_INVALIDARG;

    CComPtr<IShellItem> psi;
    HRESULT hr = SHCreateShellItem(m_pidlParent, m_pSFParent, pidl, &psi);
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;
    return psi->QueryInterface(riid, ppv);
}

HRESULT STDMETHODCALLTYPE CDefView::GetVisibleItem(int start, BOOL previous, int *item)
{
    int count, next;

    if (!item)
        return E_POINTER;
    *item = -1;
    if (!m_ListView)
        return E_FAIL;

    count = m_ListView.GetItemCount();
    if (previous)
        next = (start < 0) ? count - 1 : start - 1;
    else
        next = start + 1;
    if (next < 0 || next >= count)
        return S_FALSE;
    *item = next;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSelectedItem(int start, int *item)
{
    if (!item)
        return E_POINTER;
    *item = -1;
    if (!m_ListView)
        return E_FAIL;

    *item = m_ListView.GetNextItem(start, LVNI_SELECTED);
    return (*item == -1) ? S_FALSE : S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSelection(BOOL none_implies_folder, IShellItemArray **array)
{
    CSimpleArray<PCUITEMID_CHILD> items;
    HRESULT hr;

    if (!array)
        return E_POINTER;
    *array = NULL;

    hr = GetViewItems(SVGIO_SELECTION, items);
    if (FAILED(hr))
        return hr;

    if (items.GetSize())
        return SHCreateShellItemArray(m_pidlParent, m_pSFParent, items.GetSize(), items.GetData(), array);
    if (none_implies_folder && m_pidlParent)
        return SHCreateShellItemArrayFromIDLists(1, (PCIDLIST_ABSOLUTE_ARRAY)&m_pidlParent, array);
    return E_FAIL;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSelectionState(PCUITEMID_CHILD pidl, DWORD *flags)
{
    if (!flags)
        return E_POINTER;
    *flags = 0;
    if (!m_ListView)
        return E_FAIL;

    int lvIndex = LV_FindItemByPidl(pidl);
    if (lvIndex == -1)
        return E_INVALIDARG;

    UINT state = m_ListView.GetItemState(lvIndex, LVIS_SELECTED | LVIS_FOCUSED);
    if (state & LVIS_SELECTED)
        *flags |= SVSI_SELECT;
    if (state & LVIS_FOCUSED)
        *flags |= SVSI_FOCUSED;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::InvokeVerbOnSelection(LPCSTR verb)
{
    if (!verb)
        return OpenSelectedItems(NULL);

    if (m_ListView.GetSelectedCount() == 0)
        return S_OK;

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu)
        return E_OUTOFMEMORY;

    CComPtr<IContextMenu> pCM;
    HRESULT hr = GetItemObject(SVGIO_SELECTION, IID_PPV_ARG(IContextMenu, &pCM));
    MenuCleanup _(pCM, hMenu);
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;

    hr = pCM->QueryContextMenu(hMenu, 0, DVIDM_CONTEXTMENU_FIRST, DVIDM_CONTEXTMENU_LAST,
                               CMF_NORMAL | GetContextMenuFlags(m_pShellBrowser, 0));
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;
    return InvokeContextMenuCommand(pCM, verb, NULL);
}

struct VIEWZOOMSTEP
{
    FOLDERVIEWMODE Mode;
    INT IconSize;
};

static const VIEWZOOMSTEP s_ZoomSteps[] =
{
    { FVM_DETAILS, 16 },
    { FVM_LIST, 16 },
    { FVM_SMALLICON, 16 },
    { FVM_ICON, 48 },
    { FVM_ICON, 96 },
    { FVM_ICON, 256 },
    { FVM_ICON, 384 },
};

HRESULT STDMETHODCALLTYPE CDefView::SetViewModeAndIconSize(FOLDERVIEWMODE mode, int size)
{
    if (size <= 0)
        size = 32;  /* 96-DPI units, like the saved folder settings */
    m_IconSize = size;
    return SetCurrentViewMode(mode);
}

HRESULT STDMETHODCALLTYPE CDefView::GetViewModeAndIconSize(FOLDERVIEWMODE *mode, int *size)
{
    if (!mode && !size)
        return E_POINTER;
    if (mode)
        *mode = (FOLDERVIEWMODE)m_FolderSettings.ViewMode;
    if (size)
    {
        switch (m_FolderSettings.ViewMode)
        {
            case FVM_ICON:
                if (m_IconSize > 0)
                    *size = m_IconSize;
                else if (m_himlView)
                    *size = m_himlViewSize;
                else
                    *size = GetSystemMetrics(SM_CXICON);
                break;
            case FVM_THUMBNAIL:
                *size = DEFVIEW_THUMB_SIZE;
                break;
            case FVM_TILE:
                *size = 48;
                break;
            case FVM_CONTENT:
                *size = 32;
                break;
            default:
                *size = GetSystemMetrics(SM_CXSMICON);
                break;
        }
    }
    return S_OK;
}

/* Scale an icon to a view size that no system image list carries (60 px "Large icons" on a
   125 % display, for instance). GDI StretchBlt leaves the alpha channel behind, so the scaled
   image used to be stored fully transparent and the view showed labels without icons. Average
   the source pixels in software, premultiplied, and hand the image list straight BGRA with its
   alpha; comctl32 rebuilds the mask from that alpha. */
static BOOL
ReadIconPlane(HBITMAP bitmap, INT cx, INT cy, WORD bpp, BYTE **bits, INT *stride)
{
    struct
    {
        BITMAPINFOHEADER bmiHeader;
        RGBQUAD bmiColors[2];   /* GetDIBits writes both palette entries for the 1 bpp mask read */
    } info;
    HDC dc;
    BOOL ok;

    ZeroMemory(&info, sizeof(info));
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = cx;
    info.bmiHeader.biHeight = -cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = bpp;
    info.bmiHeader.biCompression = BI_RGB;
    *stride = ((cx * bpp + 31) / 32) * 4;
    *bits = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)(*stride) * cy);
    if (!*bits)
        return FALSE;
    dc = CreateCompatibleDC(NULL);
    if (!dc)
    {
        HeapFree(GetProcessHeap(), 0, *bits);
        *bits = NULL;
        return FALSE;
    }
    /* bpp 1 reads the AND mask with the two default colours; GetDIBits fills bmiColors for it */
    ok = GetDIBits(dc, bitmap, 0, cy, *bits, (BITMAPINFO *)&info, DIB_RGB_COLORS) == cy;
    DeleteDC(dc);
    if (!ok)
    {
        HeapFree(GetProcessHeap(), 0, *bits);
        *bits = NULL;
    }
    return ok;
}

static HBITMAP
ScaleIconWithAlpha(HBITMAP color, HBITMAP mask, INT srcCx, INT srcCy, INT dstCx, INT dstCy)
{
    BYTE *src = NULL, *msk = NULL, *dst;
    INT srcStride = 0, mskStride = 0, x, y, sx, sy;
    BOOL hasAlpha = FALSE;
    BITMAPINFO info;
    HBITMAP result = NULL;

    if (srcCx <= 0 || srcCy <= 0 || dstCx <= 0 || dstCy <= 0)
        return NULL;
    if (!ReadIconPlane(color, srcCx, srcCy, 32, &src, &srcStride))
        return NULL;
    for (y = 0; y < srcCy && !hasAlpha; y++)
        for (x = 0; x < srcCx; x++)
            if (src[y * srcStride + x * 4 + 3])
            {
                hasAlpha = TRUE;
                break;
            }
    /* An icon without an alpha channel is opaque where its AND mask is clear */
    if (!hasAlpha)
    {
        if (!mask || !ReadIconPlane(mask, srcCx, srcCy, 1, &msk, &mskStride))
        {
            HeapFree(GetProcessHeap(), 0, src);
            return NULL;
        }
        for (y = 0; y < srcCy; y++)
            for (x = 0; x < srcCx; x++)
                src[y * srcStride + x * 4 + 3] = (msk[y * mskStride + x / 8] & (0x80 >> (x % 8))) ? 0 : 255;
        HeapFree(GetProcessHeap(), 0, msk);
    }

    ZeroMemory(&info, sizeof(info));
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = dstCx;
    info.bmiHeader.biHeight = -dstCy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    result = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, (void **)&dst, NULL, 0);
    if (!result)
    {
        HeapFree(GetProcessHeap(), 0, src);
        return NULL;
    }

    for (y = 0; y < dstCy; y++)
    {
        INT y0 = y * srcCy / dstCy, y1 = max(y0 + 1, (y + 1) * srcCy / dstCy);
        for (x = 0; x < dstCx; x++)
        {
            INT x0 = x * srcCx / dstCx, x1 = max(x0 + 1, (x + 1) * srcCx / dstCx);
            ULONGLONG b = 0, g = 0, r = 0, a = 0, n = (ULONGLONG)(x1 - x0) * (y1 - y0);
            BYTE *out = dst + ((SIZE_T)y * dstCx + x) * 4;

            for (sy = y0; sy < y1; sy++)
                for (sx = x0; sx < x1; sx++)
                {
                    const BYTE *in = src + (SIZE_T)sy * srcStride + (SIZE_T)sx * 4;
                    b += (ULONGLONG)in[0] * in[3];
                    g += (ULONGLONG)in[1] * in[3];
                    r += (ULONGLONG)in[2] * in[3];
                    a += in[3];
                }
            if (a)
            {
                out[0] = (BYTE)(b / a);
                out[1] = (BYTE)(g / a);
                out[2] = (BYTE)(r / a);
                out[3] = (BYTE)(a / n);
            }
            else
                out[0] = out[1] = out[2] = out[3] = 0;
        }
    }
    HeapFree(GetProcessHeap(), 0, src);
    GdiFlush();
    return result;
}

static BOOL
ReplaceIconScaled(HIMAGELIST dest, INT index, HIMAGELIST srcList, HIMAGELIST fallback, INT cx)
{
    INT srcCx = 0, srcCy = 0;
    HICON icon;
    ICONINFO info;
    HBITMAP colorBitmap;
    BOOL result = FALSE;

    ImageList_GetIconSize(srcList, &srcCx, &srcCy);
    icon = ImageList_GetIcon(srcList, index, ILD_TRANSPARENT);
    if (!icon && fallback)
    {
        icon = ImageList_GetIcon(fallback, index, ILD_TRANSPARENT);
        ImageList_GetIconSize(fallback, &srcCx, &srcCy);
    }
    if (!icon)
        return FALSE;
    if (GetIconInfo(icon, &info))
    {
        colorBitmap = info.hbmColor ? ScaleIconWithAlpha(info.hbmColor, info.hbmMask, srcCx, srcCy, cx, cx) : NULL;
        if (colorBitmap)
        {
            /* The mask argument only has to exist; comctl32 derives the real one from the alpha */
            result = ImageList_Replace(dest, index, colorBitmap, info.hbmMask);
            DeleteObject(colorBitmap);
        }
        if (info.hbmColor)
            DeleteObject(info.hbmColor);
        if (info.hbmMask)
            DeleteObject(info.hbmMask);
    }
    DestroyIcon(icon);
    return result;
}

static HIMAGELIST
GetScaleSourceList(HIMAGELIST bigList)
{
    HIMAGELIST srcList;
    INT srcCx = 0, srcCy = 0;

    srcList = SIC_GetImageList(SHIL_JUMBO);
    if (srcList && ImageList_GetIconSize(srcList, &srcCx, &srcCy) && srcCx >= 256)
        return srcList;
    srcList = SIC_GetImageList(SHIL_EXTRALARGE);
    if (srcList && ImageList_GetIconSize(srcList, &srcCx, &srcCy))
        return srcList;
    return bigList;
}

CDefView::SIZED_VIEW_LIST *CDefView::GetSizedViewImageList(INT cx)
{
    const INT capacity = (INT)_countof(m_SizedLists);
    SIZED_VIEW_LIST *entry;
    BOOL appended = FALSE;
    INT i;

    for (i = 0; i < m_SizedListCount; i++)
    {
        if (m_SizedLists[i].Size == cx && m_SizedLists[i].List)
            return &m_SizedLists[i];
    }
    if (m_SizedListCount < capacity)
    {
        entry = &m_SizedLists[m_SizedListCount];
        appended = TRUE;
    }
    else
    {
        HIMAGELIST inUse = ListView_GetImageList(m_ListView, LVSIL_NORMAL);

        if (m_SizedLists[m_SizedListNext].List == inUse)
            m_SizedListNext = (m_SizedListNext + 1) % capacity;
        entry = &m_SizedLists[m_SizedListNext];
        m_SizedListNext = (m_SizedListNext + 1) % capacity;
        if (entry->List)
            ImageList_Destroy(entry->List);
        if (entry->Scaled)
            HeapFree(GetProcessHeap(), 0, entry->Scaled);
    }
    ZeroMemory(entry, sizeof(*entry));
    entry->List = ImageList_Create(cx, cx, ILC_COLOR32 | ILC_MASK, 1, 0x20);
    if (!entry->List)
        return NULL;
    entry->Size = cx;
    if (appended)
        m_SizedListCount++;
    return entry;
}

BOOL CDefView::EnsureViewIcon(INT index)
{
    SIZED_VIEW_LIST *entry = m_SizedCurrent;
    HIMAGELIST bigList, smallList;

    if (!entry || index < 0)
        return FALSE;
    Shell_GetImageLists(&bigList, &smallList);
    if (index >= entry->ScaledCount)
    {
        INT count = ImageList_GetImageCount(smallList);
        BYTE *scaled;

        if (index >= count || !ImageList_SetImageCount(entry->List, count))
            return FALSE;
        if (entry->Scaled)
            scaled = (BYTE *)HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, entry->Scaled, count);
        else
            scaled = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count);
        if (!scaled)
            return FALSE;
        entry->Scaled = scaled;
        entry->ScaledCount = count;
    }
    if (entry->Scaled[index])
        return TRUE;
    entry->Scaled[index] = TRUE;
    return ReplaceIconScaled(entry->List, index, GetScaleSourceList(bigList), bigList, entry->Size);
}

void CDefView::InvalidateSizedViewIcons()
{
    for (INT i = 0; i < m_SizedListCount; i++)
    {
        if (m_SizedLists[i].Scaled)
            ZeroMemory(m_SizedLists[i].Scaled, m_SizedLists[i].ScaledCount);
    }
}

void CDefView::EnsureViewIconForItem(INT iItem)
{
    LVITEMW item;

    if (!m_SizedCurrent || !m_ListView || iItem < 0)
        return;
    item.mask = LVIF_IMAGE;
    item.iItem = iItem;
    item.iSubItem = 0;
    if (m_ListView.GetItem(&item))
        EnsureViewIcon(item.iImage);
}

void CDefView::DestroySizedViewImageLists()
{
    for (INT i = 0; i < m_SizedListCount; i++)
    {
        if (m_SizedLists[i].List)
            ImageList_Destroy(m_SizedLists[i].List);
        if (m_SizedLists[i].Scaled)
            HeapFree(GetProcessHeap(), 0, m_SizedLists[i].Scaled);
    }
    ZeroMemory(m_SizedLists, sizeof(m_SizedLists));
    m_SizedListCount = 0;
    m_SizedListNext = 0;
    m_SizedCurrent = NULL;
    m_himlView = NULL;
    m_himlViewOwned = FALSE;
    m_himlViewSize = 0;
}

/* Thumbnails (Windows 7+): in the large icon views a file shows a picture of
   its content. The background generator (CLSID_Thumbnail, IThumbnail3) posts
   SHV_THUMBNAIL with a bitmap the view owns (wParam) for a list-view unique
   item id (lParam). Until a thumbnail arrives, and when there is none, the item
   keeps its icon. */
INT CDefView::GetThumbnailSize()
{
    SHELLSTATE ss;
    INT size;

    /* Never in This PC */
    if (m_Destroyed || !m_ListView.m_hWnd || m_IsComputerFolder)
        return 0;
    switch (m_FolderSettings.ViewMode)
    {
        case FVM_ICON:
            size = m_IconSize > 0 ? m_IconSize : GetSystemMetrics(SM_CXICON);
            if (size < (IsDesktop() ? 32 : 48))
                return 0;
            break;
        case FVM_THUMBNAIL:
            size = DEFVIEW_THUMB_SIZE;
            break;
        case FVM_TILE:
            size = 48;
            break;
        default:
            return 0;
    }
    ZeroMemory(&ss, sizeof(ss));
    SHGetSetSettings(&ss, SSF_ICONSONLY, FALSE);
    return ss.fIconsOnly ? 0 : size;
}

CDefView::THUMB_ENTRY *CDefView::FindThumbnail(DWORD Id, INT *pIndex)
{
    INT lo = 0, hi = m_hdsaThumbs ? DSA_GetItemCount(m_hdsaThumbs) : 0;

    while (lo < hi)
    {
        INT mid = (lo + hi) / 2;
        THUMB_ENTRY *entry = (THUMB_ENTRY *)DSA_GetItemPtr(m_hdsaThumbs, mid);
        if (entry->Id == Id)
        {
            if (pIndex)
                *pIndex = mid;
            return entry;
        }
        if (entry->Id < Id)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (pIndex)
        *pIndex = lo;
    return NULL;
}

BOOL CDefView::HasThumbnail(INT iItem)
{
    THUMB_ENTRY *entry;

    if (!m_ThumbBitmaps || iItem < 0 || !m_ListView.m_hWnd)
        return FALSE;
    entry = FindThumbnail(ListView_MapIndexToID(m_ListView.m_hWnd, iItem));
    return entry && entry->hbm;
}

/* The item draws its icon again (LVN_GETDISPINFO gives it) */
void CDefView::RestoreItemIcon(INT iItem)
{
    LVITEMW item;

    if (iItem < 0 || !m_ListView.m_hWnd)
        return;
    item.mask = LVIF_IMAGE;
    item.iItem = iItem;
    item.iSubItem = 0;
    item.iImage = I_IMAGECALLBACK;
    m_ListView.SetItem(&item);
}

void CDefView::FreeThumbnails(BOOL bRestoreIcons)
{
    INT count = m_hdsaThumbs ? DSA_GetItemCount(m_hdsaThumbs) : 0;

    for (INT i = 0; i < count; i++)
    {
        THUMB_ENTRY *entry = (THUMB_ENTRY *)DSA_GetItemPtr(m_hdsaThumbs, i);
        if (!entry->hbm)
            continue;
        ::DeleteObject(entry->hbm);
        entry->hbm = NULL;
        if (bRestoreIcons && m_ListView.m_hWnd)
            RestoreItemIcon((INT)ListView_MapIDToIndex(m_ListView.m_hWnd, entry->Id));
    }
    if (m_hdsaThumbs)
        DSA_DeleteAllItems(m_hdsaThumbs);
    m_ThumbBitmaps = 0;
    m_ThumbBytes = 0;
    m_ThumbQueue.RemoveAll();
    m_ThumbQueuePos = 0;
    m_ThumbScanPending = FALSE;
    if (m_hWnd)
    {
        KillTimer(DEFVIEW_THUMB_TIMER_ID);
        KillTimer(DEFVIEW_THUMB_SCAN_TIMER_ID);
    }
}

/* Nothing is posted after Init(NULL, 0); what was posted before is stale */
void CDefView::CancelThumbnailRequests()
{
    MSG msg;

    if (m_pThumbnail && m_ThumbArmed)
        m_pThumbnail->Init(NULL, 0);
    m_ThumbArmed = FALSE;
    if (m_hWnd)
    {
        while (PeekMessageW(&msg, m_hWnd, SHV_THUMBNAIL, SHV_THUMBNAIL, PM_REMOVE))
        {
            if (msg.wParam)
                ::DeleteObject((HBITMAP)msg.wParam);
        }
    }
}

/* Drop every thumbnail and pending request; the view stays usable */
void CDefView::ResetThumbnails()
{
    CancelThumbnailRequests();
    FreeThumbnails(TRUE);
}

/* Navigation away or destruction: the generator goes too */
void CDefView::ShutdownThumbnails()
{
    CancelThumbnailRequests();
    m_pThumbnail.Release();
    FreeThumbnails(FALSE);
    m_ThumbSize = 0;
}

/* The view mode, icon size or a setting changed */
void CDefView::UpdateThumbnailMode()
{
    INT size = GetThumbnailSize();

    if (size == m_ThumbSize)
        return;
    ResetThumbnails();
    m_ThumbSize = size;
    if (size && !m_pEnumIDList)
        StartThumbnailRequests();
}

/* Queue the visible items and those one page around them, the visible ones
   first: those go out now, the others on a timer so the UI thread never
   stalls. Items further away are asked for when a paint shows them. */
void CDefView::StartThumbnailRequests()
{
    CSimpleArray<DWORD> Near;
    RECT rcClient, rcKeep, rcItem, rcTmp;
    INT count, cVisible = 0;

    m_ThumbQueue.RemoveAll();
    m_ThumbQueuePos = 0;
    if (m_hWnd)
        KillTimer(DEFVIEW_THUMB_TIMER_ID);
    if (!m_ThumbSize || m_ThumbUnavailable || m_Destroyed || !m_ListView.m_hWnd)
        return;
    count = m_ListView.GetItemCount();
    if (count <= 0)
        return;
    DropStaleThumbnailRequests();
    m_ListView.GetClientRect(&rcClient);
    GetThumbnailKeepRect(&rcKeep);
    for (INT i = 0; i < count; i++)
    {
        DWORD Id = ListView_MapIndexToID(m_ListView.m_hWnd, i);
        if (FindThumbnail(Id))
            continue;
        if (!ListView_GetItemRect(m_ListView.m_hWnd, i, &rcItem, LVIR_BOUNDS))
            continue;
        if (IntersectRect(&rcTmp, &rcItem, &rcClient))
        {
            m_ThumbQueue.Add(Id);
            cVisible++;
        }
        else if (IntersectRect(&rcTmp, &rcItem, &rcKeep))
        {
            Near.Add(Id);
        }
    }
    for (INT i = 0; i < Near.GetSize(); i++)
        m_ThumbQueue.Add(Near[i]);
    PumpThumbnailQueue(cVisible);
    if (m_ThumbQueuePos < m_ThumbQueue.GetSize())
        SetTimer(DEFVIEW_THUMB_TIMER_ID, USER_TIMER_MINIMUM);
}

void CDefView::PumpThumbnailQueue(INT cMax)
{
    while (cMax-- > 0 && m_ThumbQueuePos < m_ThumbQueue.GetSize() &&
           m_ThumbSize && !m_ThumbUnavailable && m_ListView.m_hWnd)
    {
        INT iItem = (INT)ListView_MapIDToIndex(m_ListView.m_hWnd, m_ThumbQueue[m_ThumbQueuePos++]);
        if (iItem >= 0)
            RequestThumbnail(iItem);
    }
    if (m_ThumbQueuePos >= m_ThumbQueue.GetSize() || !m_ThumbSize || m_ThumbUnavailable)
    {
        m_ThumbQueue.RemoveAll();
        m_ThumbQueuePos = 0;
        if (m_hWnd)
            KillTimer(DEFVIEW_THUMB_TIMER_ID);
    }
}

void CDefView::RequestThumbnail(INT iItem)
{
    CComPtr<IShellItem> psi;
    PCUITEMID_CHILD pidl;
    THUMB_ENTRY entry;
    INT index;
    HRESULT hr;

    if (!m_ThumbSize || m_ThumbUnavailable || m_Destroyed || iItem < 0 || !m_ListView.m_hWnd)
        return;
    ZeroMemory(&entry, sizeof(entry));
    entry.Id = ListView_MapIndexToID(m_ListView.m_hWnd, iItem);
    if (entry.Id > DEFVIEW_THUMB_ID_MASK || FindThumbnail(entry.Id, &index))
        return;
    if (!m_hdsaThumbs && !(m_hdsaThumbs = DSA_Create(sizeof(THUMB_ENTRY), 64)))
        return;
    /* File system files only (no folder thumbnails yet); the others are
       remembered so that painting them does not scan again */
    pidl = _PidlByItem(iItem);
    if (!pidl || GetItemAttributes(pidl, SFGAO_FILESYSTEM | SFGAO_FOLDER) != SFGAO_FILESYSTEM)
    {
        entry.bNone = TRUE;
        DSA_InsertItem(m_hdsaThumbs, index, &entry);
        return;
    }
    if (!m_pThumbnail &&
        FAILED(CoCreateInstance(CLSID_Thumbnail, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IThumbnail3, &m_pThumbnail))))
    {
        m_ThumbUnavailable = TRUE;
        return;
    }
    if (!m_ThumbArmed)
    {
        if (FAILED(m_pThumbnail->Init(m_hWnd, SHV_THUMBNAIL)))
        {
            m_pThumbnail.Release();
            m_ThumbUnavailable = TRUE;
            return;
        }
        m_ThumbArmed = TRUE;
    }
    if (FAILED(SHCreateShellItem(NULL, m_pSFParent, pidl, &psi)))
    {
        entry.bNone = TRUE; // painting it must not scan again
        DSA_InsertItem(m_hdsaThumbs, index, &entry);
        return;
    }
    entry.Gen = (++m_ThumbGen) & 0xFF;
    hr = m_pThumbnail->GetBitmapFromShellItem(psi, entry.Id | (entry.Gen << DEFVIEW_THUMB_GEN_SHIFT),
                                              m_ThumbSize, m_ThumbSize);
    if (hr == E_NOTIMPL)
    {
        m_ThumbUnavailable = TRUE; // no generator in this build: keep the icons
        return;
    }
    entry.bNone = FAILED(hr);
    DSA_InsertItem(m_hdsaThumbs, index, &entry);
}

/* The item is going away or changing: forget its thumbnail and request */
void CDefView::DropThumbnail(INT iItem, BOOL bRestoreIcon)
{
    THUMB_ENTRY *entry;
    INT index = 0;

    if (iItem < 0 || !m_hdsaThumbs || !m_ListView.m_hWnd || !DSA_GetItemCount(m_hdsaThumbs))
        return;
    entry = FindThumbnail(ListView_MapIndexToID(m_ListView.m_hWnd, iItem), &index);
    if (!entry)
        return;
    if (entry->hbm)
    {
        ::DeleteObject(entry->hbm);
        --m_ThumbBitmaps;
        m_ThumbBytes -= entry->cb;
        if (bRestoreIcon)
            RestoreItemIcon(iItem);
    }
    DSA_DeleteItem(m_hdsaThumbs, index);
}

/* The generator works first in, first out: after a long scroll it would
   extract every page scrolled past before the one on screen. When too many
   outstanding requests are for items away from the view, cancel them all
   (Init(NULL, 0)) and forget them; the next requests start with what is
   visible and the items scrolled past are asked for again when shown. */
void CDefView::DropStaleThumbnailRequests()
{
    RECT rcKeep, rcItem, rcTmp;
    INT count = m_hdsaThumbs ? DSA_GetItemCount(m_hdsaThumbs) : 0, cStale = 0;

    if (!m_ThumbArmed || !count)
        return;
    GetThumbnailKeepRect(&rcKeep);
    for (INT i = 0; i < count && cStale <= DEFVIEW_THUMB_MAX_STALE; i++)
    {
        THUMB_ENTRY *entry = (THUMB_ENTRY *)DSA_GetItemPtr(m_hdsaThumbs, i);
        INT iItem;

        if (entry->hbm || entry->bNone)
            continue;
        iItem = (INT)ListView_MapIDToIndex(m_ListView.m_hWnd, entry->Id);
        if (iItem < 0 || !ListView_GetItemRect(m_ListView.m_hWnd, iItem, &rcItem, LVIR_BOUNDS) ||
            !IntersectRect(&rcTmp, &rcItem, &rcKeep))
        {
            cStale++;
        }
    }
    if (cStale <= DEFVIEW_THUMB_MAX_STALE)
        return;

    /* Results already posted are dropped too: their items are asked for again */
    CancelThumbnailRequests();
    for (INT i = count - 1; i >= 0; i--)
    {
        THUMB_ENTRY *entry = (THUMB_ENTRY *)DSA_GetItemPtr(m_hdsaThumbs, i);
        if (!entry->hbm && !entry->bNone)
            DSA_DeleteItem(m_hdsaThumbs, i);
    }
}

/* A paint showed an item never asked for (scrolling, resizing, arranging) */
void CDefView::ScheduleThumbnailScan()
{
    if (m_ThumbScanPending || !m_hWnd)
        return;
    m_ThumbScanPending = SetTimer(DEFVIEW_THUMB_SCAN_TIMER_ID, DEFVIEW_THUMB_SCAN_MS) != 0;
}

/* What stays: the client area and one page on each side of it, along the
   direction the view scrolls (sideways with LVS_ALIGNLEFT) */
void CDefView::GetThumbnailKeepRect(RECT *prc)
{
    m_ListView.GetClientRect(prc);
    if (m_ListView.GetStyle() & LVS_ALIGNLEFT)
        InflateRect(prc, prc->right - prc->left, 0);
    else
        InflateRect(prc, 0, prc->bottom - prc->top);
}

static int __cdecl CompareThumbUse(const void *p1, const void *p2)
{
    const ULONGLONG a = *(const ULONGLONG *)p1, b = *(const ULONGLONG *)p2;
    return a < b ? -1 : a > b;
}

/* Over the budget: drop the least recently drawn thumbnails away from the
   visible page, down to 7/8 of the budget; their items show icons again and
   are asked for again when scrolled back into view */
void CDefView::EvictThumbnails()
{
    ULONGLONG *pOrder;
    RECT rcKeep, rcItem, rcTmp;
    INT count, cOrder = 0;

    if (m_ThumbBitmaps <= DEFVIEW_THUMB_MAX_BITMAPS && m_ThumbBytes <= DEFVIEW_THUMB_MAX_BYTES)
        return;
    count = m_hdsaThumbs ? DSA_GetItemCount(m_hdsaThumbs) : 0;
    pOrder = count ? (ULONGLONG *)LocalAlloc(LMEM_FIXED, count * sizeof(ULONGLONG)) : NULL;
    if (!pOrder)
        return;
    GetThumbnailKeepRect(&rcKeep);
    for (INT i = 0; i < count; i++)
    {
        THUMB_ENTRY *entry = (THUMB_ENTRY *)DSA_GetItemPtr(m_hdsaThumbs, i);
        INT iItem;

        if (!entry->hbm)
            continue;
        iItem = (INT)ListView_MapIDToIndex(m_ListView.m_hWnd, entry->Id);
        if (iItem >= 0 && ListView_GetItemRect(m_ListView.m_hWnd, iItem, &rcItem, LVIR_BOUNDS) &&
            IntersectRect(&rcTmp, &rcItem, &rcKeep))
        {
            continue;
        }
        pOrder[cOrder++] = ((ULONGLONG)entry->Used << 32) | entry->Id;
    }
    qsort(pOrder, cOrder, sizeof(ULONGLONG), CompareThumbUse);
    for (INT i = 0; i < cOrder; i++)
    {
        if (m_ThumbBitmaps <= DEFVIEW_THUMB_MAX_BITMAPS * 7 / 8 && m_ThumbBytes <= DEFVIEW_THUMB_MAX_BYTES / 8 * 7)
            break;
        DWORD Id = (DWORD)pOrder[i];
        INT iItem = (INT)ListView_MapIDToIndex(m_ListView.m_hWnd, Id);
        INT index;
        THUMB_ENTRY *entry = FindThumbnail(Id, &index);

        if (!entry || !entry->hbm)
            continue;
        ::DeleteObject(entry->hbm);
        --m_ThumbBitmaps;
        m_ThumbBytes -= entry->cb;
        DSA_DeleteItem(m_hdsaThumbs, index);
        RestoreItemIcon(iItem);
    }
    LocalFree(pOrder);
}

static BOOL ThumbnailHasAlpha(HBITMAP hbm)
{
    DIBSECTION ds;
    const BYTE *row;

    if (::GetObjectW(hbm, sizeof(ds), &ds) != sizeof(ds) || ds.dsBm.bmBitsPixel != 32 || !ds.dsBm.bmBits)
        return FALSE;
    row = (const BYTE *)ds.dsBm.bmBits;
    for (LONG y = 0; y < abs(ds.dsBm.bmHeight); y++, row += ds.dsBm.bmWidthBytes)
    {
        for (LONG x = 0; x < ds.dsBm.bmWidth; x++)
        {
            if (row[x * 4 + 3])
                return TRUE;
        }
    }
    return FALSE;
}

LRESULT CDefView::OnThumbnail(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL &bHandled)
{
    HBITMAP hbm = (HBITMAP)wParam;
    const DWORD Id = (DWORD)lParam & DEFVIEW_THUMB_ID_MASK;
    const DWORD Gen = (DWORD)lParam >> DEFVIEW_THUMB_GEN_SHIFT;
    THUMB_ENTRY *entry = NULL;
    LVITEMW item;
    BITMAP bm;
    INT iItem = -1, index = 0;

    if (!hbm)
        return 0;
    if (m_ThumbSize && !m_Destroyed && m_ListView.m_hWnd)
        entry = FindThumbnail(Id, &index);
    if (entry && (entry->Gen != Gen || entry->bNone))
    {
        /* For an earlier item with the same id: the current request stays */
        ::DeleteObject(hbm);
        return 0;
    }
    if (entry)
        iItem = (INT)ListView_MapIDToIndex(m_ListView.m_hWnd, Id);
    if (iItem < 0)
    {
        /* Not asked for (any more), or the item is gone */
        if (entry)
        {
            if (entry->hbm)
            {
                ::DeleteObject(entry->hbm);
                --m_ThumbBitmaps;
                m_ThumbBytes -= entry->cb;
            }
            DSA_DeleteItem(m_hdsaThumbs, index);
        }
        ::DeleteObject(hbm);
        return 0;
    }
    if (entry->hbm)
    {
        ::DeleteObject(entry->hbm);
        m_ThumbBytes -= entry->cb;
    }
    else
    {
        ++m_ThumbBitmaps;
    }
    entry->hbm = hbm;
    entry->bAlpha = ThumbnailHasAlpha(hbm);
    entry->cb = ::GetObjectW(hbm, sizeof(bm), &bm) ? (DWORD)bm.bmWidthBytes * (DWORD)abs(bm.bmHeight) : 0;
    entry->Used = ++m_ThumbUseClock;
    m_ThumbBytes += entry->cb;

    item.mask = LVIF_IMAGE;
    item.iItem = iItem;
    item.iSubItem = 0;
    item.iImage = I_IMAGENONE;
    m_ListView.SetItem(&item);
    /* May give this one back its icon if it is already far off-screen */
    EvictThumbnails();
    ListView_RedrawItems(m_ListView.m_hWnd, iItem, iItem);
    return 0;
}

/* CDDS_ITEMPOSTPAINT: the list view drew the selection and the label but no
   icon; put the thumbnail in the icon box, aspect kept, never enlarged,
   centered and standing on the label as in Windows */
void CDefView::DrawThumbnail(NMLVCUSTOMDRAW *pDraw)
{
    const INT iItem = (INT)pDraw->nmcd.dwItemSpec;
    HDC hdc = pDraw->nmcd.hdc, hdcMem;
    THUMB_ENTRY *entry;
    HGDIOBJ hOld;
    RECT rcIcon;
    BITMAP bm;
    INT cx, cy, boxCx, boxCy, x, y;
    UINT state;

    if (!HasThumbnail(iItem))
        return;
    entry = FindThumbnail(ListView_MapIndexToID(m_ListView.m_hWnd, iItem));
    entry->Used = ++m_ThumbUseClock;
    if (!ListView_GetItemRect(m_ListView.m_hWnd, iItem, &rcIcon, LVIR_ICON) ||
        !::GetObjectW(entry->hbm, sizeof(bm), &bm) || bm.bmWidth <= 0 || !bm.bmHeight)
    {
        return;
    }
    bm.bmHeight = abs(bm.bmHeight);
    boxCx = rcIcon.right - rcIcon.left;
    boxCy = rcIcon.bottom - rcIcon.top;
    if (boxCx <= 0 || boxCy <= 0)
        return;
    cx = bm.bmWidth;
    cy = bm.bmHeight;
    if (cx > boxCx || cy > boxCy)
    {
        if ((LONGLONG)cx * boxCy > (LONGLONG)cy * boxCx)
        {
            cy = max(MulDiv(cy, boxCx, cx), 1);
            cx = boxCx;
        }
        else
        {
            cx = max(MulDiv(cx, boxCy, cy), 1);
            cy = boxCy;
        }
    }
    x = rcIcon.left + (boxCx - cx) / 2;
    y = rcIcon.bottom - cy;

    state = m_ListView.GetItemState(iItem, LVIS_SELECTED | LVIS_CUT);
    hdcMem = CreateCompatibleDC(hdc);
    if (!hdcMem)
        return;
    hOld = SelectObject(hdcMem, entry->hbm);
    if (entry->bAlpha || (state & LVIS_CUT))
    {
        BLENDFUNCTION bf;
        bf.BlendOp = AC_SRC_OVER;
        bf.BlendFlags = 0;
        bf.SourceConstantAlpha = (state & LVIS_CUT) ? 128 : 255;
        bf.AlphaFormat = entry->bAlpha ? AC_SRC_ALPHA : 0;
        GdiAlphaBlend(hdc, x, y, cx, cy, hdcMem, 0, 0, bm.bmWidth, bm.bmHeight, bf);
    }
    else
    {
        POINT ptOrg;
        INT oldMode = SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, &ptOrg);
        StretchBlt(hdc, x, y, cx, cy, hdcMem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SetBrushOrgEx(hdc, ptOrg.x, ptOrg.y, NULL);
        SetStretchBltMode(hdc, oldMode);
    }
    SelectObject(hdcMem, hOld);

    /* A themed list item has its selection box around the thumbnail already;
       the classic look tints the image instead, as ILD_SELECTED does to icons */
    if ((state & LVIS_SELECTED) && ::GetFocus() == m_ListView.m_hWnd &&
        !IsThemePartDefined(GetWindowTheme(m_ListView.m_hWnd), LVP_LISTITEM, 0))
    {
        HBITMAP hbmTint = CreateCompatibleBitmap(hdc, 1, 1);
        if (hbmTint)
        {
            BLENDFUNCTION bf = { AC_SRC_OVER, 0, 96, 0 };
            hOld = SelectObject(hdcMem, hbmTint);
            SetPixel(hdcMem, 0, 0, GetSysColor(COLOR_HIGHLIGHT));
            GdiAlphaBlend(hdc, x, y, cx, cy, hdcMem, 0, 0, 1, 1, bf);
            SelectObject(hdcMem, hOld);
            ::DeleteObject(hbmTint);
        }
    }
    DeleteDC(hdcMem);
}

void CDefView::ApplyViewIconSize()
{
    HIMAGELIST bigList, smallList;
    FOLDERVIEWMODE mode;
    INT bigSize, iconSize;
    HWND hHeader;
    LARGE_INTEGER Start, End, Frequency;

    if (!m_ListView.m_hWnd)
        return;
    QueryPerformanceCounter(&Start);
    Shell_GetImageLists(&bigList, &smallList);
    mode = (FOLDERVIEWMODE)m_FolderSettings.ViewMode;
    bigSize = GetSystemMetrics(SM_CXICON);
    /* Thumbnails is the icon view at the thumbnail size; Tiles shows 48 px
       icons (and 48 px thumbnails) as Windows */
    iconSize = mode == FVM_THUMBNAIL ? DEFVIEW_THUMB_SIZE : mode == FVM_TILE ? 48 : m_IconSize;
    /* View sizes are 96-DPI values, like the folder settings they are saved in; the image
       lists are physical. At 125 % "Large icons" (48) is the 60 px system list, as in Windows. */
    if (iconSize > 0)
        iconSize = MulDiv(iconSize, ComputerViewDpi(), 96);
    if ((mode == FVM_ICON || mode == FVM_THUMBNAIL || mode == FVM_TILE) && !IsComputerTileView() &&
        iconSize > 0 && iconSize != bigSize)
    {
        if (!m_himlView || m_himlViewSize != iconSize)
        {
            HIMAGELIST shared = NULL;
            INT cx = 0, cy = 0;

            if (iconSize == bigSize * 3 / 2)
                shared = SIC_GetImageList(SHIL_EXTRALARGE);
            else if (iconSize == 256)
                shared = SIC_GetImageList(SHIL_JUMBO);
            if (shared && (!ImageList_GetIconSize(shared, &cx, &cy) || cx != iconSize))
                shared = NULL;
            m_himlView = shared;
            m_himlViewOwned = FALSE;
            m_SizedCurrent = NULL;
            if (!shared)
            {
                SIZED_VIEW_LIST *entry = GetSizedViewImageList(iconSize);

                if (entry)
                {
                    m_himlView = entry->List;
                    m_himlViewOwned = TRUE;
                    m_SizedCurrent = entry;
                }
            }
            m_himlViewSize = iconSize;
        }
        m_ListView.SetImageList(m_himlView ? m_himlView : bigList, LVSIL_NORMAL);
    }
    else
    {
        m_himlView = NULL;
        m_himlViewOwned = FALSE;
        m_himlViewSize = 0;
        m_SizedCurrent = NULL;
        m_ListView.SetImageList(bigList, LVSIL_NORMAL);
    }
    if (mode == FVM_CONTENT)
        m_ListView.SetImageList(bigList, LVSIL_SMALL);
    else
        m_ListView.SetImageList(smallList, LVSIL_SMALL);
    hHeader = ListView_GetHeader(m_ListView.m_hWnd);
    if (hHeader)
        ::ShowWindow(hHeader, mode == FVM_CONTENT ? SW_HIDE : SW_SHOW);
    if ((mode == FVM_ICON || mode == FVM_THUMBNAIL) && !IsComputerTileView())
    {
        m_ListView.SetTextBkColor(CLR_NONE);
        m_ListView.Arrange(LVA_DEFAULT);
    }
    UpdateThumbnailMode();
    m_ListView.InvalidateRect(NULL, TRUE);
    QueryPerformanceCounter(&End);
    QueryPerformanceFrequency(&Frequency);
    TRACE("ApplyViewIconSize: mode %d, %d px, %d items, %d system images, %I64d us\n",
          mode, m_IconSize, m_ListView.GetItemCount(), ImageList_GetImageCount(smallList),
          (End.QuadPart - Start.QuadPart) * 1000000 / Frequency.QuadPart);
}

INT CDefView::GetZoomStep() const
{
    FOLDERVIEWMODE mode = (FOLDERVIEWMODE)m_FolderSettings.ViewMode;

    if ((mode == FVM_ICON || mode == FVM_THUMBNAIL) && !IsComputerTileView())
    {
        INT size = mode == FVM_THUMBNAIL ? DEFVIEW_THUMB_SIZE :
                   m_IconSize > 0 ? m_IconSize : GetSystemMetrics(SM_CXICON);
        INT best = 3, bestDiff = INT_MAX;
        for (INT i = 0; i < (INT)_countof(s_ZoomSteps); i++)
        {
            if (s_ZoomSteps[i].Mode != FVM_ICON)
                continue;
            INT diff = size - s_ZoomSteps[i].IconSize;
            if (diff < 0)
                diff = -diff;
            if (diff < bestDiff)
            {
                bestDiff = diff;
                best = i;
            }
        }
        return best;
    }
    for (INT i = 0; i < (INT)_countof(s_ZoomSteps); i++)
        if (s_ZoomSteps[i].Mode == mode)
            return i;
    return 0;
}

void CDefView::ZoomView(INT iDelta)
{
    INT step;

    if (m_FolderSettings.fFlags & FWF_DESKTOP)
        return;
    step = GetZoomStep() + iDelta;
    if (step < 0)
        step = 0;
    if (step >= (INT)_countof(s_ZoomSteps))
        step = (INT)_countof(s_ZoomSteps) - 1;
    SetViewModeAndIconSize(s_ZoomSteps[step].Mode, s_ZoomSteps[step].IconSize);
}

LRESULT CALLBACK CDefView::ListViewInputHook(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    CDefView *pThis = (CDefView*)GetPropW(hwnd, L"CDefViewHost");

    if (pThis)
    {
        if (uMsg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL))
        {
            INT delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (delta)
                pThis->ZoomView(delta > 0 ? 1 : -1);
            return 0;
        }
        if (uMsg == WM_GESTURE)
        {
            GESTUREINFO gi;

            ZeroMemory(&gi, sizeof(gi));
            gi.cbSize = sizeof(gi);
            if (GetGestureInfo((HGESTUREINFO)lParam, &gi))
            {
                // Only a gesture handled here is closed here: the list view's own
                // handling of any other one closes it (DefWindowProc)
                if (gi.dwID == GID_ZOOM)
                {
                    CloseGestureInfoHandle((HGESTUREINFO)lParam);
                    INT dist = (INT)(gi.ullArguments & 0xFFFF);
                    if (gi.dwFlags & GF_BEGIN)
                        pThis->m_GestureZoomDistance = dist;
                    else if (!(gi.dwFlags & GF_END))
                    {
                        if (dist - pThis->m_GestureZoomDistance >= 25)
                        {
                            pThis->ZoomView(1);
                            pThis->m_GestureZoomDistance = dist;
                        }
                        else if (pThis->m_GestureZoomDistance - dist >= 25)
                        {
                            pThis->ZoomView(-1);
                            pThis->m_GestureZoomDistance = dist;
                        }
                    }
                    return 0;
                }
            }
        }
        if (pThis->m_ListViewOrigProc)
            return CallWindowProcW(pThis->m_ListViewOrigProc, hwnd, uMsg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

HRESULT STDMETHODCALLTYPE CDefView::SetGroupSubsetCount(UINT visible_rows)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::GetGroupSubsetCount(UINT *visible_rows)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::IsMoveInSameFolder()
{
    return m_pSourceDataObject ? S_OK : S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDefView::DoRename()
{
    if (!m_ListView)
        return E_FAIL;

    int lvIndex = m_ListView.GetNextItem(-1, LVNI_FOCUSED);
    if (lvIndex == -1)
        lvIndex = m_ListView.GetNextItem(-1, LVNI_SELECTED);
    if (lvIndex == -1 || !(GetItemAttributes(lvIndex, SFGAO_CANRENAME) & SFGAO_CANRENAME))
        return E_FAIL;
    return m_ListView.EditLabel(lvIndex) ? S_OK : E_FAIL;
}

// IShellView2 implementation

HRESULT STDMETHODCALLTYPE CDefView::GetView(SHELLVIEWID *pVid, ULONG view_type)
{
    if (view_type == SV2GV_DEFAULTVIEW)
    {
        *pVid = VID_Default;
        return S_OK;
    }
    if (view_type == SV2GV_CURRENTVIEW)
    {
        view_type = m_FolderSettings.ViewMode; /* already a FOLDERVIEWMODE */
    }
    else
    {
        /* A view index: the n-th view mode */
        if ((int)view_type < 0)
            return E_UNEXPECTED;
        view_type += FVM_FIRST;
    }
    if (!IsSupportedFolderViewMode(view_type))
        return E_INVALIDARG;
    *pVid = *FolderViewModeToShellViewId(view_type);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::CreateViewWindow2(LPSV2CVW2_PARAMS view_params)
{
    return CreateViewWindow3(view_params->psbOwner, view_params->psvPrev,
        SV3CVW3_DEFAULT, (FOLDERFLAGS)view_params->pfs->fFlags, (FOLDERFLAGS)view_params->pfs->fFlags,
        (FOLDERVIEWMODE)view_params->pfs->ViewMode, view_params->pvid, view_params->prcView, &view_params->hwndView);
}

HRESULT STDMETHODCALLTYPE CDefView::CreateViewWindow3(IShellBrowser *psb, IShellView *psvPrevious, SV3CVW3_FLAGS view_flags, FOLDERFLAGS mask, FOLDERFLAGS flags, FOLDERVIEWMODE mode, const SHELLVIEWID *view_id, const RECT *prcView, HWND *hwnd)
{
    const UINT SUPPORTED_SV3CVW3 = SV3CVW3_FORCEVIEWMODE | SV3CVW3_FORCEFOLDERFLAGS;
    const UINT IGNORE_FWF = FWF_OWNERDATA; // FIXME: Support this

    *hwnd = NULL;

    TRACE("(%p)->(shlview=%p shlbrs=%p rec=%p hwnd=%p vmode=%x flags=%x)\n", this, psvPrevious, psb, prcView, hwnd, mode, flags);
    if (prcView != NULL)
        TRACE("-- left=%i top=%i right=%i bottom=%i\n", prcView->left, prcView->top, prcView->right, prcView->bottom);

    /* Validate the Shell Browser */
    if (psb == NULL || m_hWnd)
        return E_UNEXPECTED;

    if (view_flags & ~SUPPORTED_SV3CVW3)
        FIXME("unsupported view flags 0x%08x\n", view_flags & ~SUPPORTED_SV3CVW3);

    /* Set up the member variables */
    m_pShellBrowser = psb;
    m_FolderSettings.ViewMode = mode;
    m_FolderSettings.fFlags = (mask & flags) & ~IGNORE_FWF;

    if (view_id)
    {
        FOLDERVIEWMODE temp = (FOLDERVIEWMODE)ShellViewIdToFolderViewMode(view_id);
        if (IsSupportedFolderViewMode(temp))
            mode = temp;
        else if (*view_id == VID_Default)
            mode = FVM_AUTO;
        else
            FIXME("Ignoring unrecognized VID %s\n", debugstr_guid(view_id));
    }
    if (mode == FVM_AUTO)
        m_FolderSettings.ViewMode = GetDefaultViewMode();

    if (!IsSupportedFolderViewMode(m_FolderSettings.ViewMode))
    {
        ERR("Ignoring %s FVM %u\n", FolderViewModeToShellViewId(m_FolderSettings.ViewMode)
            ? "unsupported" : "invalid", m_FolderSettings.ViewMode);
        m_FolderSettings.ViewMode = FVM_ICON;
    }
    const UINT requestedViewMode = m_FolderSettings.ViewMode;

    /* Get our parent window */
    m_pShellBrowser->GetWindow(&m_hWndParent);
    _DoFolderViewCB(SFVM_HWNDMAIN, 0, (LPARAM)m_hWndParent);

    /* Try to get the ICommDlgBrowserInterface, adds a reference !!! */
    m_pCommDlgBrowser = NULL;
    if (SUCCEEDED(m_pShellBrowser->QueryInterface(IID_PPV_ARG(ICommDlgBrowser, &m_pCommDlgBrowser))))
    {
        TRACE("-- CommDlgBrowser\n");
    }

    LoadViewState();
    /* Windows 11: the desktop defaults to Medium icons, 48 px. A size the user
       chose (saved IconSize) is kept as it is */
    if ((m_FolderSettings.fFlags & FWF_DESKTOP) && m_FolderSettings.ViewMode == FVM_ICON && m_IconSize == 0)
        m_IconSize = 48;
    if (view_flags & SV3CVW3_FORCEVIEWMODE)
        m_FolderSettings.ViewMode = requestedViewMode;
    if (view_flags & SV3CVW3_FORCEFOLDERFLAGS)
        m_FolderSettings.fFlags = (mask & flags) & ~IGNORE_FWF;

    RECT rcView = *prcView;
    Create(m_hWndParent, rcView, NULL, WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_TABSTOP, 0, 0U);
    if (m_hWnd == NULL)
        return E_FAIL;

    *hwnd = m_hWnd;

    CheckToolbar();

    if (!*hwnd)
        return E_FAIL;

    _DoFolderViewCB(SFVM_WINDOWCREATED, (WPARAM)m_hWnd, 0);

    SetWindowPos(HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    UpdateWindow();

    _MergeMenus();

    _MergeToolbar();

    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::HandleRename(LPCITEMIDLIST pidl)
{
    if (!pidl)
    {
        int idx = m_ListView.GetNextItem(-1, LVNI_SELECTED | LVNI_FOCUSED);
        if (idx < 0)
            idx = m_ListView.GetNextItem(-1, LVNI_SELECTED);
        pidl = _PidlByItem(idx);
    }
    if (ILFindLastID(pidl) != pidl)
        return E_INVALIDARG;
    return SelectItem(pidl, SVSI_EDIT | SVSI_ENSUREVISIBLE | SVSI_FOCUSED | SVSI_SELECT);
}

HRESULT CDefView::SelectAndPositionItem(int Idx, UINT fSVSI, POINT *ppt)
{
    if (Idx == -1)
        return fSVSI == SVSI_DESELECTOTHERS ? SelectItem(-2, fSVSI) : E_INVALIDARG;
    if (ppt)
        m_ListView.SetItemPosition(Idx, ppt);
    return SelectItem(Idx, fSVSI); // After SetItemPosition for SVSI_ENSUREVISIBLE
}

HRESULT STDMETHODCALLTYPE CDefView::SelectAndPositionItem(LPCITEMIDLIST item, UINT flags, POINT *point)
{
    if (!item)
        return SelectAndPositionItem(-1, flags, point);
    int idx = LV_FindItemByPidl(item);
    return idx != -1 ? SelectAndPositionItem(idx, flags, point) : S_FALSE;
}

// IShellFolderView implementation

HRESULT STDMETHODCALLTYPE CDefView::Rearrange(LPARAM sort)
{
    _Sort(LOWORD(sort & SHCIDS_COLUMNMASK));
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetArrangeParam(LPARAM *sort)
{
    int col = m_sortInfo.ListColumn;
    *sort = col != LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN ? col : 0;
    return col != LISTVIEW_SORT_INFO::UNSPECIFIEDCOLUMN ? S_OK : S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDefView::ArrangeGrid()
{
    m_ListView.SetExtendedListViewStyle(LVS_EX_SNAPTOGRID, LVS_EX_SNAPTOGRID);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::AutoArrange()
{
    m_ListView.ModifyStyle(0, LVS_AUTOARRANGE);
    m_ListView.Arrange(LVA_DEFAULT);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::AddObject(PITEMID_CHILD pidl, UINT *item)
{
    if (m_FillListCommitting)
    {
        m_FillListRefreshPending = TRUE;
        return E_PENDING;
    }
    TRACE("(%p)->(%p %p)\n", this, pidl, item);
    if (!m_ListView)
    {
        ERR("!m_ListView\n");
        return E_FAIL;
    }
    *item = LV_AddItem(pidl);
    return (int)*item >= 0 ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE CDefView::GetObject(PITEMID_CHILD *pidl, UINT item)
{
    TRACE("(%p)->(%p %d)\n", this, pidl, item);
    return Item(item, pidl);
}

HRESULT STDMETHODCALLTYPE CDefView::RemoveObject(PITEMID_CHILD pidl, UINT *item)
{
    if (m_FillListCommitting)
    {
        m_FillListRefreshPending = TRUE;
        return E_PENDING;
    }
    TRACE("(%p)->(%p %p)\n", this, pidl, item);

    if (!m_ListView)
    {
        ERR("!m_ListView\n");
        return E_FAIL;
    }

    if (pidl)
    {
        *item = LV_FindItemByPidl(ILFindLastID(pidl));
        m_ListView.DeleteItem(*item);
    }
    else
    {
        *item = 0;
        m_ListView.DeleteAllItems();
    }

    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetObjectCount(UINT *count)
{
    TRACE("(%p)->(%p)\n", this, count);
    *count = m_ListView.GetItemCount();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetObjectCount(UINT count, UINT flags)
{
    FIXME("(%p)->(%d %x) stub\n", this, count, flags);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::UpdateObject(PITEMID_CHILD pidl_old, PITEMID_CHILD pidl_new, UINT *item)
{
    FIXME("(%p)->(%p %p %p) stub\n", this, pidl_old, pidl_new, item);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::RefreshObject(PITEMID_CHILD pidl, UINT *item)
{
    FIXME("(%p)->(%p %p) stub\n", this, pidl, item);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetRedraw(BOOL redraw)
{
    TRACE("(%p)->(%d)\n", this, redraw);
    if (m_ListView)
        m_ListView.SetRedraw(redraw);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSelectedCount(UINT *count)
{
    *count = m_ListView.GetSelectedCount();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetSelectedObjects(PCUITEMID_CHILD **pidl, UINT *items)
{
    TRACE("(%p)->(%p %p)\n", this, pidl, items);

    *items = GetSelections();

    if (*items)
    {
        *pidl = static_cast<PCUITEMID_CHILD *>(LocalAlloc(0, *items * sizeof(PCUITEMID_CHILD)));
        if (!*pidl)
        {
            return E_OUTOFMEMORY;
        }

        // It's documented that caller shouldn't free the PIDLs, only the array itself
        memcpy(*pidl, m_apidl, *items * sizeof(PCUITEMID_CHILD));
    }

    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::IsDropOnSource(IDropTarget *drop_target)
{
    if ((m_iDragOverItem == -1 || m_pCurDropTarget == NULL) &&
        (m_pSourceDataObject.p))
    {
        return S_OK;
    }

    return S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDefView::GetDragPoint(POINT *pt)
{
    if (!pt)
        return E_INVALIDARG;

    *pt = m_ptFirstMousePos;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::GetDropPoint(POINT *pt)
{
    FIXME("(%p)->(%p) stub\n", this, pt);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::MoveIcons(IDataObject *obj)
{
    TRACE("(%p)->(%p)\n", this, obj);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetItemPos(PCUITEMID_CHILD pidl, POINT *pt)
{
    FIXME("(%p)->(%p %p) stub\n", this, pidl, pt);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::IsBkDropTarget(IDropTarget *drop_target)
{
    FIXME("(%p)->(%p) stub\n", this, drop_target);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetClipboard(BOOL move)
{
    if (!move)
        return S_OK;

    UINT CutCount = 0;
    for (int i = -1; (i = m_ListView.GetNextItem(i, LVNI_SELECTED)) != -1;)
    {
        if (!CutCount++)
        {
            // Turn off the LVIS_CUT LVM_SETCALLBACKMASK optimization
            m_ListView.SendMessageW(LVM_SETCALLBACKMASK, m_ListView.SendMessageW(LVM_GETCALLBACKMASK, 0, 0) & ~LVIS_CUT, 0);
            RefreshGhostedState();
        }
        m_ListView.SetItemState(i, LVIS_CUT, LVIS_CUT);
    }
    if (CutCount)
    {
        m_ClipboardChain.Hook(m_hWnd);
        m_HasCutItems = true;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetPoints(IDataObject *obj)
{
    FIXME("(%p)->(%p) stub\n", this, obj);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::GetItemSpacing(ITEMSPACING *spacing)
{
    FIXME("(%p)->(%p) stub\n", this, spacing);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::SetCallback(IShellFolderViewCB  *new_cb, IShellFolderViewCB **old_cb)
{
    if (old_cb)
        *old_cb = m_pShellFolderViewCB.Detach();

    m_pShellFolderViewCB = new_cb;
    m_pFolderFilter = NULL;
    if (new_cb)
        new_cb->QueryInterface(IID_PPV_ARG(IFolderFilter, &m_pFolderFilter));
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::Select(UINT flags)
{
    FIXME("(%p)->(%d) stub\n", this, flags);
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDefView::QuerySupport(UINT *support)
{
    TRACE("(%p)->(%p)\n", this, support);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetAutomationObject(IDispatch *disp)
{
    FIXME("(%p)->(%p) stub\n", this, disp);
    return E_NOTIMPL;
}

HRESULT WINAPI CDefView::QueryStatus(const GUID *pguidCmdGroup, ULONG cCmds, OLECMD *prgCmds, OLECMDTEXT *pCmdText)
{
    FIXME("(%p)->(%p(%s) 0x%08x %p %p\n",
          this, pguidCmdGroup, debugstr_guid(pguidCmdGroup), cCmds, prgCmds, pCmdText);

    if (!prgCmds)
        return E_INVALIDARG;
    if (pguidCmdGroup)
        return OLECMDERR_E_UNKNOWNGROUP;

    for (UINT i = 0; i < cCmds; i++)
        prgCmds[i].cmdf = (prgCmds[i].cmdID == OLECMDID_REFRESH) ? OLECMDF_ENABLED : 0;

    return OLECMDERR_E_UNKNOWNGROUP;
}

///
// ISVOleCmdTarget_Exec(IOleCommandTarget)
//
// nCmdID is the OLECMDID_* enumeration
HRESULT WINAPI CDefView::Exec(const GUID *pguidCmdGroup, DWORD nCmdID, DWORD nCmdexecopt, VARIANT *pvaIn, VARIANT *pvaOut)
{
    FIXME("(%p)->(\n\tTarget GUID:%s Command:0x%08x Opt:0x%08x %p %p)\n",
          this, debugstr_guid(pguidCmdGroup), nCmdID, nCmdexecopt, pvaIn, pvaOut);

    if (!pguidCmdGroup)
        return (nCmdID == OLECMDID_REFRESH) ? Refresh() : OLECMDERR_E_UNKNOWNGROUP;

    if (IsEqualCLSID(*pguidCmdGroup, m_Category))
    {
        if (nCmdID == FCIDM_SHVIEW_AUTOARRANGE)
        {
            if (V_VT(pvaIn) != VT_INT_PTR)
                return OLECMDERR_E_NOTSUPPORTED;

            TPMPARAMS params;
            params.cbSize = sizeof(params);
            params.rcExclude = *(RECT*) V_INTREF(pvaIn);

            if (m_hMenuViewModes)
            {
                // Duplicate all but the last two items of the view modes menu
                HMENU hmenuViewPopup = CreatePopupMenu();
                Shell_MergeMenus(hmenuViewPopup, m_hMenuViewModes, 0, 0, 0xFFFF, 0);
                DeleteMenu(hmenuViewPopup, GetMenuItemCount(hmenuViewPopup) - 1, MF_BYPOSITION);
                DeleteMenu(hmenuViewPopup, GetMenuItemCount(hmenuViewPopup) - 1, MF_BYPOSITION);
                CheckViewMode(hmenuViewPopup);
                TrackPopupMenuEx(hmenuViewPopup, TPM_LEFTALIGN | TPM_TOPALIGN, params.rcExclude.left, params.rcExclude.bottom, m_hWndParent, &params);
                ::DestroyMenu(hmenuViewPopup);
            }

            // pvaOut is VT_I4 with value 0x403 (cmd id of the new mode maybe?)
            V_VT(pvaOut) = VT_I4;
            V_I4(pvaOut) = 0x403;
        }
    }

    if (IsEqualIID(*pguidCmdGroup, CGID_Explorer) &&
            (nCmdID == 0x29) &&
            (nCmdexecopt == 4) && pvaOut)
        return S_OK;

    if (IsEqualIID(*pguidCmdGroup, CGID_ShellDocView) &&
            (nCmdID == 9) &&
            (nCmdexecopt == 0))
        return 1;

    if (IsEqualIID(*pguidCmdGroup, CGID_DefView))
    {
        CComPtr<IStream> pStream;
        WCHAR SubKey[MAX_PATH];
        switch (nCmdID)
        {
            case DVCMDID_SET_DEFAULTFOLDER_SETTINGS:
                SHDeleteKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\ShellNoRoam\\Bags");
                if (SUCCEEDED(GetDefaultViewStream(STGM_WRITE, &pStream)))
                    SaveViewState(pStream);
                return S_OK;
            case DVCMDID_RESET_DEFAULTFOLDER_SETTINGS:
                PathCombineW(SubKey, REGSTR_PATH_EXPLORER, L"Streams\\Default");
                SHDeleteKey(HKEY_CURRENT_USER, SubKey);
                SHDeleteKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\ShellNoRoam\\Bags");
                m_FolderSettings.fFlags |= FWF_NOBROWSERVIEWSTATE; // Don't let this folder save itself
                return S_OK;
        }
    }

    return OLECMDERR_E_UNKNOWNGROUP;
}

/**********************************************************
 * ISVDropTarget implementation
 */

/******************************************************************************
 * drag_notify_subitem [Internal]
 *
 * Figure out the shellfolder object, which is currently under the mouse cursor
 * and notify it via the IDropTarget interface.
 */

#define SCROLLAREAWIDTH 20

HRESULT CDefView::drag_notify_subitem(DWORD grfKeyState, POINTL pt, DWORD *pdwEffect)
{
    LONG lResult;
    HRESULT hr;
    RECT clientRect;

    /* The key state on drop doesn't have MK_LBUTTON or MK_RBUTTON because it
       reflects the key state after the user released the button, so we need
       to remember the last key state when the button was pressed */
    m_grfKeyState = grfKeyState;

    // Map from global to client coordinates and query the index of the
    // listview-item, which is currently under the mouse cursor.
    LVHITTESTINFO htinfo = {{pt.x, pt.y}, LVHT_ONITEM};
    ScreenToClient(&htinfo.pt);
    lResult = m_ListView.HitTest(&htinfo);

    /* Send WM_*SCROLL messages every 250 ms during drag-scrolling */
    ::GetClientRect(m_ListView, &clientRect);
    if (htinfo.pt.x == m_ptLastMousePos.x && htinfo.pt.y == m_ptLastMousePos.y &&
            (htinfo.pt.x < SCROLLAREAWIDTH || htinfo.pt.x > clientRect.right - SCROLLAREAWIDTH ||
             htinfo.pt.y < SCROLLAREAWIDTH || htinfo.pt.y > clientRect.bottom - SCROLLAREAWIDTH))
    {
        m_cScrollDelay = (m_cScrollDelay + 1) % 5; // DragOver is called every 50 ms
        if (m_cScrollDelay == 0)
        {
            /* Mouse did hover another 250 ms over the scroll-area */
            if (htinfo.pt.x < SCROLLAREAWIDTH)
                m_ListView.SendMessageW(WM_HSCROLL, SB_LINEUP, 0);

            if (htinfo.pt.x > clientRect.right - SCROLLAREAWIDTH)
                m_ListView.SendMessageW(WM_HSCROLL, SB_LINEDOWN, 0);

            if (htinfo.pt.y < SCROLLAREAWIDTH)
                m_ListView.SendMessageW(WM_VSCROLL, SB_LINEUP, 0);

            if (htinfo.pt.y > clientRect.bottom - SCROLLAREAWIDTH)
                m_ListView.SendMessageW(WM_VSCROLL, SB_LINEDOWN, 0);
        }
    }
    else
    {
        m_cScrollDelay = 0; // Reset, if cursor is not over the listview's scroll-area
    }

    m_ptLastMousePos = htinfo.pt;
    ::ClientToListView(m_ListView, &m_ptLastMousePos);

    /* We need to check if we drag the selection over itself */
    if (lResult != -1 && m_pSourceDataObject.p != NULL)
    {
        PCUITEMID_CHILD pidl = _PidlByItem(lResult);

        for (UINT i = 0; i < m_cidl; i++)
        {
            if (pidl == m_apidl[i])
            {
                /* The item that is being draged is hovering itself. */
                lResult = -1;
                break;
            }
        }
    }

    // If we are still over the previous sub-item, notify it via DragOver and return
    if (m_pCurDropTarget && lResult == m_iDragOverItem)
        return m_pCurDropTarget->DragOver(grfKeyState, pt, pdwEffect);

    // We've left the previous sub-item, notify it via DragLeave and release it
    if (m_pCurDropTarget)
    {
        PCUITEMID_CHILD pidl = _PidlByItem(m_iDragOverItem);
        if (pidl)
            SelectItem(pidl, 0);

        m_pCurDropTarget->DragLeave();
        m_pCurDropTarget.Release();
    }

    m_iDragOverItem = lResult;

    if (lResult == -1)
    {
        // We are not above one of the listview's subitems. Bind to the
        // parent folder's DropTarget interface.
        hr = m_pSFParent->CreateViewObject(NULL, IID_PPV_ARG(IDropTarget,&m_pCurDropTarget));
    }
    else
    {
        // Query the relative PIDL of the shellfolder object represented
        // by the currently dragged over listview-item ...
        PCUITEMID_CHILD pidl = _PidlByItem(lResult);

        // ... and bind m_pCurDropTarget to the IDropTarget interface of an UIObject of this object
        hr = m_pSFParent->GetUIObjectOf(m_ListView, 1, &pidl, IID_NULL_PPV_ARG(IDropTarget, &m_pCurDropTarget));
    }

    IUnknown_SetSite(m_pCurDropTarget, (IShellView *)this);

    // If anything failed, m_pCurDropTarget should be NULL now, which ought to be a save state
    if (FAILED(hr))
    {
        *pdwEffect = DROPEFFECT_NONE;
        return hr;
    }

    if (m_iDragOverItem != -1)
    {
        SelectItem(m_iDragOverItem, SVSI_SELECT);
    }

    // Notify the item just entered via DragEnter
    return m_pCurDropTarget->DragEnter(m_pCurDataObject, grfKeyState, pt, pdwEffect);
}

HRESULT WINAPI CDefView::DragEnter(IDataObject *pDataObject, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect)
{
    if (*pdwEffect == DROPEFFECT_NONE)
        return S_OK;

    /* Get a hold on the data object for later calls to DragEnter on the sub-folders */
    m_pCurDataObject = pDataObject;

    HRESULT hr = drag_notify_subitem(grfKeyState, pt, pdwEffect);
    if (SUCCEEDED(hr))
    {
        POINT ptScreen = {pt.x, pt.y};
        if (!m_pDropTargetHelper)
            ShellObjectCreator<CDropTargetHelper>(IID_PPV_ARG(IDropTargetHelper, &m_pDropTargetHelper));
        if (m_pDropTargetHelper)
            m_pDropTargetHelper->DragEnter(m_hWnd, pDataObject, &ptScreen, *pdwEffect);
    }

    return hr;
}

HRESULT WINAPI CDefView::DragOver(DWORD grfKeyState, POINTL pt, DWORD *pdwEffect)
{
    POINT ptScreen = {pt.x, pt.y};
    HRESULT hr = drag_notify_subitem(grfKeyState, pt, pdwEffect);
    if (m_pDropTargetHelper)
        m_pDropTargetHelper->DragOver(&ptScreen, *pdwEffect);
    return hr;
}

HRESULT WINAPI CDefView::DragLeave()
{
    if (m_pDropTargetHelper)
        m_pDropTargetHelper->DragLeave();

    if (m_pCurDropTarget)
    {
        m_pCurDropTarget->DragLeave();
        m_pCurDropTarget.Release();
    }

    if (m_pCurDataObject != NULL)
    {
        m_pCurDataObject.Release();
    }

    m_iDragOverItem = 0;

    return S_OK;
}

INT CDefView::_FindInsertableIndexFromPoint(POINT pt)
{
    RECT rcBound;
    INT i, nCount = m_ListView.GetItemCount();
    DWORD dwSpacing;
    INT dx, dy;
    BOOL bSmall = ((m_ListView.GetStyle() & LVS_TYPEMASK) != LVS_ICON);

    // FIXME: LVM_GETORIGIN is broken. See CORE-17266
    pt.x += m_ListView.GetScrollPos(SB_HORZ);
    pt.y += m_ListView.GetScrollPos(SB_VERT);

    if (m_ListView.GetStyle() & LVS_ALIGNLEFT)
    {
        // vertically
        for (i = 0; i < nCount; ++i)
        {
            dwSpacing = ListView_GetItemSpacing(m_ListView, bSmall);
            dx = LOWORD(dwSpacing);
            dy = HIWORD(dwSpacing);
            ListView_GetItemRect(m_ListView, i, &rcBound, LVIR_SELECTBOUNDS);
            rcBound.right = rcBound.left + dx;
            rcBound.bottom = rcBound.top + dy;
            if (pt.x < rcBound.right && pt.y < (rcBound.top + rcBound.bottom) / 2)
            {
                return i;
            }
        }
        for (i = nCount - 1; i >= 0; --i)
        {
            ListView_GetItemRect(m_ListView, i, &rcBound, LVIR_SELECTBOUNDS);
            if (rcBound.left < pt.x && rcBound.top < pt.y)
            {
                return i + 1;
            }
        }
    }
    else
    {
        // horizontally
        for (i = 0; i < nCount; ++i)
        {
            dwSpacing = ListView_GetItemSpacing(m_ListView, bSmall);
            dx = LOWORD(dwSpacing);
            dy = HIWORD(dwSpacing);
            ListView_GetItemRect(m_ListView, i, &rcBound, LVIR_SELECTBOUNDS);
            rcBound.right = rcBound.left + dx;
            rcBound.bottom = rcBound.top + dy;
            if (pt.y < rcBound.bottom && pt.x < rcBound.left)
            {
                return i;
            }
            if (pt.y < rcBound.bottom && pt.x < rcBound.right)
            {
                return i + 1;
            }
        }
        for (i = nCount - 1; i >= 0; --i)
        {
            ListView_GetItemRect(m_ListView, i, &rcBound, LVIR_SELECTBOUNDS);
            if (rcBound.left < pt.x && rcBound.top < pt.y)
            {
                return i + 1;
            }
        }
    }

    return nCount;
}

void CDefView::_HandleStatusBarResize(int nWidth)
{
    LRESULT lResult;

    if (!m_isFullStatusBar)
    {
        int nPartArray[] = {-1};
        m_pShellBrowser->SendControlMsg(FCW_STATUS, SB_SETPARTS, _countof(nPartArray), (LPARAM)nPartArray, &lResult);
        return;
    }

    int nFileSizePartLength = 125;
    const int nLocationPartLength = 150;
    const int nRightPartsLength = nFileSizePartLength + nLocationPartLength;
    int nObjectsPartLength = nWidth - nRightPartsLength;

    // If the window is small enough just divide each part into thirds
    // to match the behavior of Windows Server 2003
    if (nObjectsPartLength <= nLocationPartLength)
        nObjectsPartLength = nFileSizePartLength = nWidth / 3;

    int nPartArray[] = {nObjectsPartLength, nObjectsPartLength + nFileSizePartLength, -1};

    m_pShellBrowser->SendControlMsg(FCW_STATUS, SB_SETPARTS, _countof(nPartArray), (LPARAM)nPartArray, &lResult);
}

void CDefView::_ForceStatusBarResize()
{
    // Get the handle for the status bar
    HWND fStatusBar;
    m_pShellBrowser->GetControlWindow(FCW_STATUS, &fStatusBar);

    // Get the size of our status bar
    RECT statusBarSize;
    ::GetWindowRect(fStatusBar, &statusBarSize);

    // Resize the status bar
    _HandleStatusBarResize(statusBarSize.right - statusBarSize.left);
}

typedef CSimpleMap<LPARAM, INT> CLParamIndexMap;

static INT CALLBACK
SelectionMoveCompareFunc(LPARAM lParam1, LPARAM lParam2, LPARAM lParamSort)
{
    CLParamIndexMap *pmap = (CLParamIndexMap *)lParamSort;
    INT i1 = pmap->Lookup(lParam1), i2 = pmap->Lookup(lParam2);
    if (i1 < i2)
        return -1;
    if (i1 > i2)
        return 1;
    return 0;
}

void CDefView::_MoveSelectionOnAutoArrange(POINT pt)
{
    // get insertable index from position
    INT iPosition = _FindInsertableIndexFromPoint(pt);

    // create identity mapping of indexes
    CSimpleArray<INT> array;
    INT nCount = m_ListView.GetItemCount();
    for (INT i = 0; i < nCount; ++i)
    {
        array.Add(i);
    }

    // re-ordering mapping
    INT iItem = -1;
    while ((iItem = m_ListView.GetNextItem(iItem, LVNI_SELECTED)) >= 0)
    {
        INT iFrom = iItem, iTo = iPosition;
        if (iFrom < iTo)
            --iTo;
        if (iFrom >= nCount)
            iFrom = nCount - 1;
        if (iTo >= nCount)
            iTo = nCount - 1;

        // shift indexes by swapping (like a bucket relay)
        if (iFrom < iTo)
        {
            for (INT i = iFrom; i < iTo; ++i)
            {
                // swap array[i] and array[i + 1]
                INT tmp = array[i];
                array[i] = array[i + 1];
                array[i + 1] = tmp;
            }
        }
        else
        {
            for (INT i = iFrom; i > iTo; --i)
            {
                // swap array[i] and array[i - 1]
                INT tmp = array[i];
                array[i] = array[i - 1];
                array[i - 1] = tmp;
            }
        }
    }

    // create mapping (ListView's lParam to index) from array
    CLParamIndexMap map;
    for (INT i = 0; i < nCount; ++i)
    {
        LPARAM lParam = m_ListView.GetItemData(array[i]);
        map.Add(lParam, i);
    }

    // finally sort
    m_ListView.SortItems(SelectionMoveCompareFunc, &map);
}

HRESULT WINAPI CDefView::Drop(IDataObject* pDataObject, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect)
{
    if (m_pDropTargetHelper)
    {
        POINT ptScreen = {pt.x, pt.y};
        m_pDropTargetHelper->Drop(pDataObject, &ptScreen, *pdwEffect);
    }

    if ((IsDropOnSource(NULL) == S_OK) &&
        (*pdwEffect & DROPEFFECT_MOVE) &&
        (m_grfKeyState & MK_LBUTTON))
    {
        if (m_pCurDropTarget)
        {
            m_pCurDropTarget->DragLeave();
            m_pCurDropTarget.Release();
        }

        POINT ptDrop = { pt.x, pt.y };
        ::ScreenToClient(m_ListView, &ptDrop);
        ::ClientToListView(m_ListView, &ptDrop);
        m_ptLastMousePos = ptDrop;

        m_ListView.SetRedraw(FALSE);
        if (m_ListView.GetStyle() & LVS_AUTOARRANGE)
        {
            _MoveSelectionOnAutoArrange(m_ptLastMousePos);
        }
        else
        {
            POINT ptItem;
            INT iItem = -1;
            while ((iItem = m_ListView.GetNextItem(iItem, LVNI_SELECTED)) >= 0)
            {
                if (m_ListView.GetItemPosition(iItem, &ptItem))
                {
                    ptItem.x += m_ptLastMousePos.x - m_ptFirstMousePos.x;
                    ptItem.y += m_ptLastMousePos.y - m_ptFirstMousePos.y;
                    m_ListView.SetItemPosition(iItem, &ptItem);
                }
            }
        }
        m_ListView.SetRedraw(TRUE);
    }
    else if (m_pCurDropTarget)
    {
        m_pCurDropTarget->Drop(pDataObject, grfKeyState, pt, pdwEffect);
        m_pCurDropTarget.Release();
    }

    m_pCurDataObject.Release();
    m_iDragOverItem = 0;
    return S_OK;
}

HRESULT WINAPI CDefView::QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState)
{
    TRACE("(%p)\n", this);

    if (fEscapePressed)
        return DRAGDROP_S_CANCEL;
    else if (!(grfKeyState & MK_LBUTTON) && !(grfKeyState & MK_RBUTTON))
        return DRAGDROP_S_DROP;
    else
        return S_OK;
}

HRESULT WINAPI CDefView::GiveFeedback(DWORD dwEffect)
{
    TRACE("(%p)\n", this);

    return DRAGDROP_S_USEDEFAULTCURSORS;
}

HRESULT WINAPI CDefView::Draw(DWORD dwDrawAspect, LONG lindex, void *pvAspect, DVTARGETDEVICE *ptd, HDC hdcTargetDev, HDC hdcDraw, LPCRECTL lprcBounds, LPCRECTL lprcWBounds, BOOL (CALLBACK *pfnContinue)(ULONG_PTR dwContinue), ULONG_PTR dwContinue)
{
    FIXME("Stub: this=%p\n", this);
    return E_NOTIMPL;
}

HRESULT WINAPI CDefView::GetColorSet(DWORD dwDrawAspect, LONG lindex, void *pvAspect, DVTARGETDEVICE *ptd, HDC hicTargetDevice, LOGPALETTE **ppColorSet)
{
    FIXME("Stub: this=%p\n", this);
    return E_NOTIMPL;
}

HRESULT WINAPI CDefView::Freeze(DWORD dwDrawAspect, LONG lindex, void *pvAspect, DWORD *pdwFreeze)
{
    FIXME("Stub: this=%p\n", this);
    return E_NOTIMPL;
}

HRESULT WINAPI CDefView::Unfreeze(DWORD dwFreeze)
{
    FIXME("Stub: this=%p\n", this);
    return E_NOTIMPL;
}

HRESULT WINAPI CDefView::SetAdvise(DWORD aspects, DWORD advf, IAdviseSink *pAdvSink)
{
    FIXME("partial stub: %p 0x%08x 0x%08x %p\n", this, aspects, advf, pAdvSink);

    // FIXME: we set the AdviseSink, but never use it to send any advice
    m_pAdvSink = pAdvSink;
    m_dwAspects = aspects;
    m_dwAdvf = advf;

    return S_OK;
}

HRESULT WINAPI CDefView::GetAdvise(DWORD *pAspects, DWORD *pAdvf, IAdviseSink **ppAdvSink)
{
    TRACE("this=%p pAspects=%p pAdvf=%p ppAdvSink=%p\n", this, pAspects, pAdvf, ppAdvSink);

    if (ppAdvSink)
    {
        *ppAdvSink = m_pAdvSink;
        m_pAdvSink.p->AddRef();
    }

    if (pAspects)
        *pAspects = m_dwAspects;

    if (pAdvf)
        *pAdvf = m_dwAdvf;

    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::SetFilter(IUnknown *punk)
{
    m_pFolderFilter.Release();
    if (punk)
    {
        HRESULT hr = punk->QueryInterface(IID_PPV_ARG(IFolderFilter, &m_pFolderFilter));
        if (FAILED(hr))
            return hr;
    }
    if (m_ListView)
        Refresh();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDefView::QueryService(REFGUID guidService, REFIID riid, void **ppvObject)
{
    if (IsEqualIID(guidService, SID_SFolderView))
        return QueryInterface(riid, ppvObject);
    return m_pShellBrowser ? IUnknown_QueryService(m_pShellBrowser, guidService, riid, ppvObject) : E_NOINTERFACE;
}

HRESULT CDefView::_MergeToolbar()
{
    CComPtr<IExplorerToolbar> ptb;
    HRESULT hr = S_OK;

    hr = IUnknown_QueryService(m_pShellBrowser, IID_IExplorerToolbar, IID_PPV_ARG(IExplorerToolbar, &ptb));
    if (FAILED(hr))
        return hr;

    m_Category = CGID_DefViewFrame;

    hr = ptb->SetCommandTarget(static_cast<IOleCommandTarget*>(this), &m_Category, 0);
    if (FAILED(hr))
        return hr;

    if (hr == S_FALSE)
        return S_OK;

#if 0
    hr = ptb->AddButtons(&m_Category, buttonsCount, buttons);
    if (FAILED(hr))
        return hr;
#endif

    return S_OK;
}

HRESULT CDefView::_DoFolderViewCB(UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    HRESULT hr = E_NOTIMPL;

    if (m_pShellFolderViewCB)
    {
        hr = m_pShellFolderViewCB->MessageSFVCB(uMsg, wParam, lParam);
    }

    return hr;
}

HRESULT CDefView_CreateInstance(IShellFolder *pFolder, REFIID riid, LPVOID * ppvOut)
{
    return ShellObjectCreatorInit<CDefView>(pFolder, riid, ppvOut);
}

HRESULT WINAPI SHCreateShellFolderView(const SFV_CREATE *pcsfv, IShellView **ppsv)
{
    CComPtr<IShellView> psv;
    HRESULT hRes;

    if (!ppsv)
        return E_INVALIDARG;

    *ppsv = NULL;

    if (!pcsfv || pcsfv->cbSize != sizeof(*pcsfv))
        return E_INVALIDARG;

    TRACE("sf=%p outer=%p callback=%p\n",
      pcsfv->pshf, pcsfv->psvOuter, pcsfv->psfvcb);

    hRes = CDefView_CreateInstance(pcsfv->pshf, IID_PPV_ARG(IShellView, &psv));
    if (FAILED(hRes))
        return hRes;

    if (pcsfv->psfvcb)
    {
        CComPtr<IShellFolderView> sfv;
        if (SUCCEEDED(psv->QueryInterface(IID_PPV_ARG(IShellFolderView, &sfv))))
        {
            sfv->SetCallback(pcsfv->psfvcb, NULL);
        }
    }

    *ppsv = psv.Detach();
    return hRes;
}
