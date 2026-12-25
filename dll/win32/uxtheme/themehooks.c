/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS uxtheme.dll
 * FILE:            dll/win32/uxtheme/themehooks.c
 * PURPOSE:         uxtheme user api hook functions
 * PROGRAMMER:      Giannis Adamopoulos
 */

#include "uxthemep.h"
#include <reactos/colorscheme.h>
#include <stdarg.h>
#include <stdio.h>

/* TEMPORARY diagnostic instrumentation (TH markers), not for landing. */
static VOID
ThDbg(const char *fmt, ...)
{
    char buf[300];
    va_list ap;
    FILE *f;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    f = fopen("C:\\WATCH.LOG", "a");
    if (f) { fprintf(f, "TH %s\n", buf); fclose(f); }
    f = fopen("COM1", "a");
    if (f) { fprintf(f, "TH %s\n", buf); fclose(f); }
}

USERAPIHOOK g_user32ApiHook;
BYTE gabDWPmessages[UAHOWP_MAX_SIZE];
BYTE gabMSGPmessages[UAHOWP_MAX_SIZE];
BYTE gabDLGPmessages[UAHOWP_MAX_SIZE];
BOOL g_bThemeHooksActive = FALSE;

#define WND_DATA_BUCKETS 64

typedef struct _WND_DATA_ENTRY
{
    struct _WND_DATA_ENTRY *Next;
    HWND hWnd;
    PWND_DATA Data;
    ULONG References;
    ULONG AppRegionGeneration;
    ULONG AppRegionOperations;
} WND_DATA_ENTRY, *PWND_DATA_ENTRY;

static PWND_DATA_ENTRY g_WndDataBuckets[WND_DATA_BUCKETS];
static SRWLOCK g_WndDataLock = SRWLOCK_INIT;

static PWND_DATA_ENTRY *
ThemeWndDataBucket(HWND hWnd)
{
    return &g_WndDataBuckets[((ULONG_PTR)hWnd >> 1) % WND_DATA_BUCKETS];
}

static PWND_DATA
ThemeFindWndData(HWND hWnd)
{
    PWND_DATA_ENTRY Entry;
    PWND_DATA pwndData = NULL;

    AcquireSRWLockShared(&g_WndDataLock);
    for (Entry = *ThemeWndDataBucket(hWnd); Entry; Entry = Entry->Next)
    {
        if (Entry->hWnd == hWnd)
        {
            pwndData = Entry->Data;
            break;
        }
    }
    ReleaseSRWLockShared(&g_WndDataLock);

    return pwndData;
}

PWND_DATA ThemeGetWndData(HWND hWnd)
{
    PWND_DATA_ENTRY Entry, *Bucket;
    PWND_DATA pwndData;

    pwndData = ThemeFindWndData(hWnd);
    if (pwndData != NULL)
        return pwndData;

    Entry = HeapAlloc(GetProcessHeap(), 0, sizeof(*Entry));
    pwndData = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WND_DATA));
    if (Entry == NULL || pwndData == NULL)
    {
        HeapFree(GetProcessHeap(), 0, Entry);
        HeapFree(GetProcessHeap(), 0, pwndData);
        return NULL;
    }

    AcquireSRWLockExclusive(&g_WndDataLock);
    Bucket = ThemeWndDataBucket(hWnd);
    for (Entry->Next = *Bucket; Entry->Next; Entry->Next = Entry->Next->Next)
    {
        if (Entry->Next->hWnd == hWnd)
        {
            PWND_DATA pExisting = Entry->Next->Data;

            ReleaseSRWLockExclusive(&g_WndDataLock);
            HeapFree(GetProcessHeap(), 0, Entry);
            HeapFree(GetProcessHeap(), 0, pwndData);
            return pExisting;
        }
    }
    Entry->hWnd = hWnd;
    Entry->Data = pwndData;
    Entry->References = 1;
    Entry->AppRegionGeneration = 0;
    Entry->AppRegionOperations = 0;
    Entry->Next = *Bucket;
    *Bucket = Entry;
    ReleaseSRWLockExclusive(&g_WndDataLock);

    return pwndData;
}

static PWND_DATA_ENTRY
ThemeReferenceWndData(HWND hWnd)
{
    PWND_DATA_ENTRY Entry;

    if (!ThemeGetWndData(hWnd))
        return NULL;
    AcquireSRWLockExclusive(&g_WndDataLock);
    for (Entry = *ThemeWndDataBucket(hWnd); Entry; Entry = Entry->Next)
    {
        if (Entry->hWnd == hWnd)
        {
            ++Entry->References;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_WndDataLock);
    return Entry;
}

static BOOL
ThemeWndDataCurrentLocked(PWND_DATA_ENTRY Entry)
{
    PWND_DATA_ENTRY Current;

    for (Current = *ThemeWndDataBucket(Entry->hWnd); Current; Current = Current->Next)
        if (Current == Entry)
            return TRUE;
    return FALSE;
}

static void
ThemeDereferenceWndData(PWND_DATA_ENTRY Entry)
{
    BOOL Free;

    AcquireSRWLockExclusive(&g_WndDataLock);
    Free = --Entry->References == 0;
    ReleaseSRWLockExclusive(&g_WndDataLock);
    if (Free)
    {
        HeapFree(GetProcessHeap(), 0, Entry->Data);
        HeapFree(GetProcessHeap(), 0, Entry);
    }
}

static void ThemeDestroyWndDataInternal(HWND hWnd, BOOL ClearRegion)
{
    PWND_DATA_ENTRY Entry = NULL, *Link;
    PWND_DATA pwndData;
    DWORD ProcessId;

    /*Do not destroy WND_DATA of a window that belong to another process */
    GetWindowThreadProcessId(hWnd, &ProcessId);
    if(ProcessId != GetCurrentProcessId())
    {
        return;
    }

    AcquireSRWLockExclusive(&g_WndDataLock);
    for (Link = ThemeWndDataBucket(hWnd); *Link; Link = &(*Link)->Next)
    {
        if ((*Link)->hWnd == hWnd)
        {
            Entry = *Link;
            *Link = Entry->Next;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_WndDataLock);

    if (Entry == NULL)
    {
        return;
    }

    pwndData = Entry->Data;

    if (ClearRegion && pwndData->HasThemeRgn)
    {
        g_user32ApiHook.SetWindowRgn(hWnd, 0, TRUE);
    }

    if (pwndData->hTabBackgroundBrush != NULL)
    {
        DeleteObject(pwndData->hTabBackgroundBrush);
    }

    if (pwndData->hTabBackgroundBmp != NULL)
    {
        DeleteObject(pwndData->hTabBackgroundBmp);
    }

    if (pwndData->hthemeWindow)
    {
        CloseThemeData(pwndData->hthemeWindow);
    }

    if (pwndData->hthemeScrollbar)
    {
        CloseThemeData(pwndData->hthemeScrollbar);
    }

    if (pwndData->hthemeTab)
    {
        CloseThemeData(pwndData->hthemeTab);
    }

    ThemeDereferenceWndData(Entry);
}

void ThemeDestroyWndData(HWND hWnd)
{
    ThemeDestroyWndDataInternal(hWnd, TRUE);
}

HTHEME GetNCCaptionTheme(HWND hWnd, DWORD style)
{
    PWND_DATA pwndData;

    /* We only get the theme for the window class if the window has a caption */
    if((style & WS_CAPTION) != WS_CAPTION)
        return NULL;

    /* Get theme data for this window */
    pwndData = ThemeGetWndData(hWnd);
    if (pwndData == NULL)
        return NULL;

    if (!(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT))
    {
        if (pwndData->hthemeWindow)
        {
            CloseThemeData(pwndData->hthemeWindow);
            pwndData->hthemeWindow = NULL;
        }
        return NULL;
    }

    /* The frame is light unless the window asks for a dark one; reopen when that request changes */
    if (pwndData->hthemeWindow && pwndData->bNcThemeDark != UXTHEME_WindowWantsDarkFrame(hWnd))
    {
        CloseThemeData(pwndData->hthemeWindow);
        pwndData->hthemeWindow = NULL;
    }

    /* If the theme data was not cached, open it now */
    if (!pwndData->hthemeWindow)
    {
        pwndData->bNcThemeDark = UXTHEME_WindowWantsDarkFrame(hWnd);
        pwndData->hthemeWindow = UXTHEME_OpenNcThemeData(hWnd, L"WINDOW", OTD_NONCLIENT);
        ThDbg("ncget hwnd=%p opened htheme=%p", hWnd, pwndData->hthemeWindow);
    }

    return pwndData->hthemeWindow;
}

HTHEME GetNCScrollbarTheme(HWND hWnd, DWORD style)
{
    PWND_DATA pwndData;

    /* We only get the theme for the scrollbar class if the window has a scrollbar */
    if((style & (WS_HSCROLL|WS_VSCROLL)) == 0)
        return NULL;

    /* Get theme data for this window */
    pwndData = ThemeGetWndData(hWnd);
    if (pwndData == NULL)
        return NULL;

    if (!(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT))
    {
        if (pwndData->hthemeScrollbar)
        {
            CloseThemeData(pwndData->hthemeScrollbar);
            pwndData->hthemeScrollbar = NULL;
        }
        return NULL;
    }

    /* If the theme data was not cached, open it now */
    if (!pwndData->hthemeScrollbar)
        pwndData->hthemeScrollbar = UXTHEME_OpenNcThemeData(hWnd, L"SCROLLBAR", OTD_NONCLIENT);

    return pwndData->hthemeScrollbar;
}

static BOOL CALLBACK ThemeCleanupChildWndContext (HWND hWnd, LPARAM msg)
{
    ThemeDestroyWndData(hWnd);
    return TRUE;
}

static BOOL CALLBACK ThemeCleanupWndContext(HWND hWnd, LPARAM msg)
{
    if (hWnd == NULL)
    {
        EnumWindows (ThemeCleanupWndContext, 0);
    }
    else
    {
        DWORD ProcessId;

        ThemeDestroyWndData(hWnd);
        EnumChildWindows (hWnd, ThemeCleanupChildWndContext, 0);
        GetWindowThreadProcessId(hWnd, &ProcessId);
        if (ProcessId == GetCurrentProcessId())
            UXTHEME_ClearNonClientLiquidProperties(hWnd);
    }

    return TRUE;
}

static BOOL SetThemeRegion(HWND hWnd, BOOL Force)
{
    HTHEME hTheme;
    RECT rcWindow;
    HRGN hrgn = NULL, hrgn1 = NULL;
    int CaptionHeight, iPart;
    WINDOWINFO wi;
    BOOL Ret = FALSE;

    TRACE("SetThemeRegion %d\n", hWnd);

    wi.cbSize = sizeof(wi);
    if (!GetWindowInfo(hWnd, &wi))
        return FALSE;

    /* Get the caption part id */
    if (wi.dwStyle & WS_MINIMIZE)
        iPart = WP_MINCAPTION;
    else if (wi.dwExStyle & WS_EX_TOOLWINDOW)
        iPart = WP_SMALLCAPTION;
    else if (wi.dwStyle & WS_MAXIMIZE)
        iPart = WP_MAXCAPTION;
    else
        iPart = WP_CAPTION;

    CaptionHeight = wi.cyWindowBorders;
    CaptionHeight += GetSystemMetrics(wi.dwExStyle & WS_EX_TOOLWINDOW ? SM_CYSMCAPTION : SM_CYCAPTION );

    rcWindow = wi.rcWindow;
    rcWindow.right -= rcWindow.left;
    rcWindow.bottom = CaptionHeight;
    rcWindow.top = 0;
    rcWindow.left = 0;

    hTheme = GetNCCaptionTheme(hWnd, wi.dwStyle);
    if (!hTheme || FAILED(GetThemeBackgroundRegion(hTheme, 0, iPart, FS_ACTIVE, &rcWindow, &hrgn)) || !hrgn)
        goto Cleanup;

    rcWindow = wi.rcWindow;
    rcWindow.right -= rcWindow.left;
    rcWindow.bottom -= rcWindow.top;
    rcWindow.top = CaptionHeight;
    rcWindow.left = 0;
    hrgn1 = CreateRectRgnIndirect(&rcWindow);
    if (!hrgn1 || CombineRgn(hrgn, hrgn, hrgn1, RGN_OR) == ERROR)
        goto Cleanup;

    if (!Force && GetWindowRgn(hWnd, hrgn1) != ERROR && EqualRgn(hrgn, hrgn1))
    {
        Ret = TRUE;
        goto Cleanup;
    }

    Ret = g_user32ApiHook.SetWindowRgn(hWnd, hrgn, TRUE) != 0;
    if (Ret)
        hrgn = NULL;

Cleanup:
    if (hrgn1)
        DeleteObject(hrgn1);
    if (hrgn)
        DeleteObject(hrgn);
    return Ret;
}

int OnPostWinPosChanged(HWND hWnd, WINDOWPOS* pWinPos)
{
    PWND_DATA_ENTRY Entry;
    PWND_DATA pwndData;
    DWORD style;
    ULONG Generation;
    BOOL Ret, Clear, Force;

    style = GetWindowLongW(hWnd, GWL_STYLE);
    if((style & WS_CAPTION)!=WS_CAPTION)
    {
        /* Drop the theme region once the caption is gone, e.g. when going fullscreen */
        pwndData = ThemeFindWndData(hWnd);
        if (pwndData && pwndData->HasThemeRgn && !pwndData->UpdatingRgn)
        {
            pwndData->HasThemeRgn = FALSE;
            /* Rebuild it once the caption returns, even without a size change */
            pwndData->DirtyThemeRegion = TRUE;
            pwndData->UpdatingRgn = TRUE;
            g_user32ApiHook.SetWindowRgn(hWnd, 0, TRUE);
            pwndData->UpdatingRgn = FALSE;
        }
        return 0;
    }

    /* Get theme data for this window */
    Entry = ThemeReferenceWndData(hWnd);
    if (Entry == NULL)
        return 0;
    pwndData = Entry->Data;
    Clear = (style & WS_CAPTION) != WS_CAPTION || !UXTHEME_IsAppThemed() ||
            !(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT) ||
            (!(style & WS_CHILD) && IsCompositionActive());
    AcquireSRWLockExclusive(&g_WndDataLock);
    if (!ThemeWndDataCurrentLocked(Entry))
        goto Unlock;

    /* We don't touch the shape of the window if the application sets it on its own */
    if (pwndData->HasAppDefinedRgn != FALSE)
        goto Unlock;

    /* Calling SetWindowRgn will call SetWindowPos again so we need to avoid this recursion */
    if (pwndData->UpdatingRgn != FALSE)
        goto Unlock;

    /* A former caption must not keep clipping a borderless window to the
     * old themed frame, even when the style change did not resize it. */
    if (Clear)
    {
        if (!pwndData->HasThemeRgn)
            goto Unlock;
    }
    else
    {
        /* Do not rebuild an unchanged themed frame. */
        if ((pWinPos->flags & SWP_NOSIZE) != 0 && pwndData->DirtyThemeRegion == FALSE)
            goto Unlock;
    }

    Generation = Entry->AppRegionGeneration;
    Force = pwndData->DirtyThemeRegion;
    pwndData->UpdatingRgn = TRUE;
    ReleaseSRWLockExclusive(&g_WndDataLock);
    Ret = Clear ? g_user32ApiHook.SetWindowRgn(hWnd, 0, TRUE) != 0 : SetThemeRegion(hWnd, Force);
    AcquireSRWLockExclusive(&g_WndDataLock);
    if (ThemeWndDataCurrentLocked(Entry))
    {
        if (Entry->AppRegionGeneration == Generation)
        {
            if (Ret)
                pwndData->HasThemeRgn = !Clear;
            if (!Clear)
                pwndData->DirtyThemeRegion = !Ret;
        }
        pwndData->UpdatingRgn = FALSE;
    }

Unlock:
    ReleaseSRWLockExclusive(&g_WndDataLock);
    ThemeDereferenceWndData(Entry);
    return 0;
}

/**********************************************************************
 *      Hook Functions
 */

static void
ThemeMarkPrintClient(HWND hWnd, UINT Msg)
{
    ULONG flags;

    if (Msg != WM_PRINTCLIENT)
        return;

    flags = HandleToUlong(GetPropW(hWnd, UXTHEME_PARENTBKGND_PROP));
    if (flags & UXTHEME_PARENTBKGND_DRAWING)
        SetPropW(hWnd, UXTHEME_PARENTBKGND_PROP, UlongToHandle(flags | UXTHEME_PARENTBKGND_UNHANDLED));
}

static LRESULT CALLBACK
ThemeDefWindowProcW(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    PWND_DATA pwndData;

    ThemeMarkPrintClient(hWnd, Msg);
    pwndData = ThemeFindWndData(hWnd);

    if(!UXTHEME_IsAppThemed() ||
       !(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT) ||
       (pwndData && pwndData->HasAppDefinedRgn))
    {
        return g_user32ApiHook.DefWindowProcW(hWnd,
                                            Msg,
                                            wParam,
                                            lParam);
    }

    return ThemeWndProc(hWnd,
                        Msg,
                        wParam,
                        lParam,
                        g_user32ApiHook.DefWindowProcW);
}

static LRESULT CALLBACK
ThemeDefWindowProcA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    PWND_DATA pwndData;

    ThemeMarkPrintClient(hWnd, Msg);
    pwndData = ThemeFindWndData(hWnd);

    if(!UXTHEME_IsAppThemed() ||
       !(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT) ||
       (pwndData && pwndData->HasAppDefinedRgn))
    {
        return g_user32ApiHook.DefWindowProcA(hWnd,
                                            Msg,
                                            wParam,
                                            lParam);
    }

    return ThemeWndProc(hWnd,
                        Msg,
                        wParam,
                        lParam,
                        g_user32ApiHook.DefWindowProcA);
}

static VOID
ThemeDwmUpdateThemedFrame(HWND hWnd)
{
    if (GetAncestor(hWnd, GA_PARENT) != GetDesktopWindow())
        return;

    if (UXTHEME_IsAppThemed() && GetNCCaptionTheme(hWnd, GetWindowLongW(hWnd, GWL_STYLE)))
        SetPropW(hWnd, DWM_PROP_THEMED_FRAME, (HANDLE)1);
    else
        RemovePropW(hWnd, DWM_PROP_THEMED_FRAME);
    ThemeDwmUpdateFrameInsets(hWnd);
}

static BOOL CALLBACK
ThemeNotifyColorScheme(HWND hWnd, LPARAM lParam)
{
    SendNotifyMessageW(hWnd, WM_SYSCOLORCHANGE, 0, 0);
    SendNotifyMessageW(hWnd, WM_THEMECHANGED, TRUE, 0);
    return TRUE;
}

static BOOL CALLBACK
ThemeNotifyProcessColorScheme(HWND hWnd, LPARAM lParam)
{
    DWORD ProcessId = 0;

    GetWindowThreadProcessId(hWnd, &ProcessId);
    if (ProcessId == GetCurrentProcessId())
    {
        ThemeNotifyColorScheme(hWnd, lParam);
        EnumChildWindows(hWnd, ThemeNotifyColorScheme, lParam);
    }
    return TRUE;
}

/* Scroll bar controls (SB_CTL): user32 paints them classic and has no draw hook, so the
   theme paints them on WM_PAINT / WM_PRINTCLIENT instead. Size boxes and grips stay classic. */
static BOOL
ThemeIsScrollBarControl(HWND hWnd)
{
    static ATOM ScrollBarAtom = 0;

    if (ScrollBarAtom == 0)
    {
        WNDCLASSEXW wcx = { sizeof(wcx) };

        /* GetClassInfoEx returns the class atom */
        ScrollBarAtom = (ATOM)GetClassInfoExW(NULL, L"ScrollBar", &wcx);
    }
    if (ScrollBarAtom == 0 || (ATOM)GetClassLongPtrW(hWnd, GCW_ATOM) != ScrollBarAtom)
        return FALSE;
    if (GetWindowLongW(hWnd, GWL_STYLE) & (SBS_SIZEBOX | SBS_SIZEGRIP))
        return FALSE;
    return UXTHEME_IsAppThemed() && IsThemeActive();
}

/* Returns TRUE when it painted, so the classic paint is skipped; FALSE leaves it to user32.
   ThumbPos >= 0: user32 is dragging the thumb and asks for it at that offset (SBPRF_THUMBPOS) */
static BOOL
ThemePaintScrollBarControl(HWND hWnd, HDC hdcIn, INT ThumbPos)
{
    DRAW_CONTEXT context = { 0 };
    SCROLLBARINFO sbi = { sizeof(sbi) };
    PAINTSTRUCT ps;
    HTHEME theme;
    HDC hdc = hdcIn;

    if (!ThemeGetWndData(hWnd))
        return FALSE;
    /* the control's own theme: SetWindowTheme (DarkMode_Explorer, ContentLight) applies */
    theme = OpenThemeData(hWnd, L"SCROLLBAR");
    if (!theme)
        return FALSE;
    if (!hdc)
        hdc = BeginPaint(hWnd, &ps);
    if (hdc)
    {
        context.hWnd = hWnd;
        context.hDC = hdc;
        context.scrolltheme = theme;
        context.wi.cbSize = sizeof(context.wi);
        GetWindowInfo(hWnd, &context.wi);
        if (GetScrollBarInfo(hWnd, OBJID_CLIENT, &sbi))
        {
            if (ThumbPos >= 0)
            {
                sbi.xyThumbBottom = ThumbPos + sbi.xyThumbBottom - sbi.xyThumbTop;
                sbi.xyThumbTop = ThumbPos;
            }
            ThemeDrawScrollBarEx(&context, SB_CTL, &sbi, NULL);
        }
        if (!hdcIn)
            EndPaint(hWnd, &ps);
    }
    CloseThemeData(theme);
    return hdc != NULL;
}

static LRESULT CALLBACK
ThemePreWindowProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, ULONG_PTR ret,PDWORD unknown)
{
    if (Msg == WM_WINDOWPOSCHANGING || Msg == WM_WINDOWPOSCHANGED)
    {
        PWND_DATA_ENTRY Entry;
        BOOL InternalRegion = FALSE;

        AcquireSRWLockShared(&g_WndDataLock);
        for (Entry = *ThemeWndDataBucket(hWnd); Entry; Entry = Entry->Next)
        {
            if (Entry->hWnd == hWnd)
            {
                InternalRegion = Entry->Data->UpdatingRgn && Entry->AppRegionOperations == 0;
                break;
            }
        }
        ReleaseSRWLockShared(&g_WndDataLock);
        if (InternalRegion)
        {
            *(LRESULT *)ret = 0;
            return TRUE;
        }
    }

    switch(Msg)
    {
        case WM_PAINT:
            if (ThemeIsScrollBarControl(hWnd) && ThemePaintScrollBarControl(hWnd, (HDC)wParam, -1))
            {
                *(LRESULT *)ret = 0;
                return TRUE;
            }
            break;
        case WM_PRINTCLIENT:
            /* also how user32 asks the theme to paint a scroll bar control it would draw
               itself (clicks, arrows, the thumb while dragging): 1 = painted themed */
            if (ThemeIsScrollBarControl(hWnd) &&
                ThemePaintScrollBarControl(hWnd, (HDC)wParam,
                                           (lParam & SBPRF_THUMBPOS) ? (INT)SBPRF_GETTHUMBPOS(lParam) : -1))
            {
                *(LRESULT *)ret = 1;
                return TRUE;
            }
            break;
        case WM_SETTINGCHANGE:
            SCROLL_ResetOverlaySetting();
            /* the thin scroll bar switch: repaint this window's bars and its children's at once */
            if (lParam && !lstrcmpiW((LPCWSTR)lParam, L"DynamicScrollbars"))
                RedrawWindow(hWnd, NULL, NULL, RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
            if (lParam && !lstrcmpiW((LPCWSTR)lParam, L"ImmersiveColorSet") &&
                UserSetLightColorScheme(TRUE))
            {
                EnumWindows(ThemeNotifyProcessColorScheme, 0);
            }
            break;
        case WM_CREATE:
        case WM_STYLECHANGED:
        case WM_SIZE:
        case WM_WINDOWPOSCHANGED:
        {
            if (Msg == WM_STYLECHANGED)
                ThemeDwmUpdateThemedFrame(hWnd);
            if(UXTHEME_IsAppThemed() && (GetThemeAppProperties() & STAP_ALLOW_NONCLIENT))
                ThemeCalculateCaptionButtonsPos(hWnd, NULL);
            break;
        }
        case WM_THEMECHANGED:
        {
            PWND_DATA pwndData = ThemeGetWndData(hWnd);

            if (GetAncestor(hWnd, GA_PARENT) == GetDesktopWindow())
                UXTHEME_ReloadTheme(TRUE);

            if (pwndData == NULL)
                return 0;

            if (pwndData->hTabBackgroundBrush != NULL)
            {
                DeleteObject(pwndData->hTabBackgroundBrush);
                pwndData->hTabBackgroundBrush = NULL;
            }

            if (pwndData->hTabBackgroundBmp != NULL)
            {
                DeleteObject(pwndData->hTabBackgroundBmp);
                pwndData->hTabBackgroundBmp = NULL;
            }

            if (pwndData->hthemeWindow)
            {
                CloseThemeData(pwndData->hthemeWindow);
                pwndData->hthemeWindow = NULL;
            }

            if (pwndData->hthemeScrollbar)
            {
                CloseThemeData(pwndData->hthemeScrollbar);
                pwndData->hthemeScrollbar = NULL;
            }

            ThemeDwmUpdateThemedFrame(hWnd);
            if(UXTHEME_IsAppThemed() && (GetThemeAppProperties() & STAP_ALLOW_NONCLIENT))
                ThemeCalculateCaptionButtonsPos(hWnd, NULL);

            pwndData->DirtyThemeRegion = TRUE;
            break;
        }
        case WM_DWMCOMPOSITIONCHANGED:
        {
            PWND_DATA pwndData = ThemeGetWndData(hWnd);

            if (pwndData == NULL)
                return 0;

            /* Reopening the window theme re-evaluates the composition gate and the Liquid properties. */
            if (pwndData->hthemeWindow)
            {
                CloseThemeData(pwndData->hthemeWindow);
                pwndData->hthemeWindow = NULL;
            }

            ThemeDwmUpdateThemedFrame(hWnd);
            pwndData->DirtyThemeRegion = TRUE;
            break;
        }
        case WM_NCCREATE:
        {
            PWND_DATA pwndData = ThemeGetWndData(hWnd);
            if (pwndData == NULL)
                return 0;
            pwndData->DirtyThemeRegion = TRUE;
            ThemeDwmUpdateThemedFrame(hWnd);
        }
    }

    return 0;
}


static LRESULT CALLBACK
ThemePostWindowProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, ULONG_PTR ret,PDWORD unknown)
{
    switch(Msg)
    {
        case WM_THEMECHANGED:
        {
            DWORD style = GetWindowLongW(hWnd, GWL_STYLE);
            UXTHEME_DestroyDialogBrush(hWnd);

            if ((style & WS_CAPTION) == WS_CAPTION)
            {
                SetWindowPos(hWnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER);
                RedrawWindow(hWnd, NULL, NULL, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE);
            }
            else if (style & (WS_HSCROLL | WS_VSCROLL))
            {
                RedrawWindow(hWnd, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
            }
            return 0;
        }
        case WM_DWMCOMPOSITIONCHANGED:
        {
            if ((GetWindowLongW(hWnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION)
            {
                SetWindowPos(hWnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER);
                RedrawWindow(hWnd, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
            }
            return 0;
        }
        case WM_WINDOWPOSCHANGED:
        {
            return OnPostWinPosChanged(hWnd, (WINDOWPOS*)lParam);
        }
        case WM_PAINT:
        {
            ThemeDwmRepaintCaptionButtons(hWnd);
            return 0;
        }
        case WM_LBUTTONDOWN:     /* user32 tracks the click inside it: done by now */
        case WM_CAPTURECHANGED:
        case WM_LBUTTONUP:
        case WM_KEYUP:
        case WM_ENABLE:
        case SBM_SETPOS:
        case SBM_SETRANGEREDRAW:
        case SBM_SETRANGE:
        case SBM_SETSCROLLINFO:
        case SBM_ENABLE_ARROWS:
        {
            /* Redraw themed scrollbar, respecting redraw flag and drag state */
            if (ThemeIsScrollBarControl(hWnd))
            {
                BOOL bRedraw = TRUE;
                BOOL bDragging = (GetCapture() == hWnd);

                /* Check redraw flag based on message */
                if (Msg == SBM_SETPOS || Msg == SBM_SETSCROLLINFO)
                    bRedraw = (Msg == SBM_SETPOS) ? (BOOL)lParam : (BOOL)wParam;
                else if (Msg == SBM_SETRANGE)
                    bRedraw = FALSE;  /* SBM_SETRANGE never redraws */
                /* SBM_SETRANGEREDRAW and SBM_ENABLE_ARROWS always redraw */

                if (bRedraw && !bDragging)
                    RedrawWindow(hWnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
                else if (bRedraw && bDragging)
                    InvalidateRect(hWnd, NULL, FALSE);  /* Queue redraw, will apply when drag ends */
            }
            return 0;
        }
        case WM_NCDESTROY:
        {
            UXTHEME_DestroyDialogBrush(hWnd);
            ThemeDestroyWndDataInternal(hWnd, FALSE);
            return 0;
        }
    }

    return 0;
}

HRESULT GetDiaogTextureBrush(HTHEME theme, HWND hwnd, HDC hdc, HBRUSH* result, BOOL changeOrigin)
{
    PWND_DATA pwndData;

    pwndData = ThemeGetWndData(hwnd);
    if (pwndData == NULL)
        return E_FAIL;

    if (pwndData->hTabBackgroundBrush == NULL)
    {
        HBITMAP hbmp;
        RECT dummy, bmpRect;
        BOOL hasImageAlpha;
        HRESULT hr;

        GetClientRect(hwnd, &dummy);
        hr = UXTHEME_LoadImage(theme, TABP_BODY, 0, &dummy, FALSE, &hbmp, &bmpRect,
                               &hasImageAlpha, NULL, NULL);
        if (FAILED(hr))
            return hr;

        if (changeOrigin)
        {
            /* Unfortunately SetBrushOrgEx doesn't work at all */
            RECT rcWindow, rcParent;
            UINT y;
            HDC hdcPattern, hdcHackPattern;
            HBITMAP hbmpOld1, hbmpold2, hbmpHack;

            GetWindowRect(hwnd, &rcWindow);
            GetWindowRect(GetParent(hwnd), &rcParent);
            y = (rcWindow.top - rcParent.top) % bmpRect.bottom;

            hdcPattern = CreateCompatibleDC(hdc);
            EnterCriticalSection(&MSSTYLES_ImageLock);
            hbmpOld1 = (HBITMAP)SelectObject(hdcPattern, hbmp);

            hdcHackPattern = CreateCompatibleDC(hdc);
            hbmpHack = CreateCompatibleBitmap(hdc, bmpRect.right, bmpRect.bottom);
            hbmpold2 = (HBITMAP)SelectObject(hdcHackPattern, hbmpHack);

            BitBlt(hdcHackPattern, 0, 0, bmpRect.right, bmpRect.bottom - y, hdcPattern, 0, y, SRCCOPY);
            BitBlt(hdcHackPattern, 0, bmpRect.bottom - y, bmpRect.right, y, hdcPattern, 0, 0, SRCCOPY);

            hbmpold2 = (HBITMAP)SelectObject(hdcHackPattern, hbmpold2);
            hbmpOld1 = (HBITMAP)SelectObject(hdcPattern, hbmpOld1);
            LeaveCriticalSection(&MSSTYLES_ImageLock);

            DeleteDC(hdcPattern);
            DeleteDC(hdcHackPattern);

            /* Keep the handle of the bitmap we created so that it can be used later */
            pwndData->hTabBackgroundBmp = hbmpHack;
            hbmp = hbmpHack;
        }

        /* hbmp is cached so there is no need to free it */
        pwndData->hTabBackgroundBrush = CreatePatternBrush(hbmp);
    }

    if (!pwndData->hTabBackgroundBrush)
        return E_FAIL;

    *result = pwndData->hTabBackgroundBrush;
    return S_OK;
}

void HackFillStaticBg(HWND hwnd, HDC hdc, HBRUSH* result)
{
    RECT rcStatic;

    GetClientRect(hwnd, &rcStatic);
    FillRect(hdc, &rcStatic, *result);

    SetBkMode (hdc, TRANSPARENT);
    *result = GetStockObject (NULL_BRUSH);
}

extern ATOM atDialogHook;
#define uxtheme_dlg_hook_prop ((LPCWSTR)MAKEINTATOM(atDialogHook))

static LRESULT CALLBACK
ThemeDlgPreWindowProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, ULONG_PTR ret,PDWORD unknown)
{
    LRESULT *pResult = (LRESULT *)ret;
    WNDPROC dlgproc;
    HBRUSH brush;
    LRESULT lr;
    POINT org, old_org;
    RECT rect;
    HDC hdc;

    switch (Msg)
    {
        case WM_ERASEBKGND:
        {
            if (!IsThemeDialogTextureEnabled(hWnd))
                return 0;
            if (GetPropW(hWnd, uxtheme_dlg_hook_prop))
                return 0;
            dlgproc = (WNDPROC)GetWindowLongPtrW(hWnd, DWLP_DLGPROC);
            if (!dlgproc)
                return 0;
            SetPropW(hWnd, uxtheme_dlg_hook_prop, (HANDLE)1);
            SetWindowLongPtrW(hWnd, DWLP_MSGRESULT, 0);
            lr = LOWORD(CallWindowProcW(dlgproc, hWnd, Msg, wParam, lParam));
            if (lr || !IsWindow(hWnd))
            {
                if (IsWindow(hWnd))
                {
                    *pResult = GetWindowLongPtrW(hWnd, DWLP_MSGRESULT);
                    RemovePropW(hWnd, uxtheme_dlg_hook_prop);
                }
                else
                    *pResult = lr;
                return TRUE;
            }
            brush = UXTHEME_GetDialogBackgroundBrush(hWnd, TRUE);
            hdc = (HDC)wParam;
            if (!brush)
            {
                brush = (HBRUSH)SendMessageW(hWnd, WM_CTLCOLORDLG, wParam, (LPARAM)hWnd);
                if (!brush)
                    brush = (HBRUSH)DefWindowProcW(hWnd, WM_CTLCOLORDLG, wParam, (LPARAM)hWnd);
                if (brush)
                {
                    GetClientRect(hWnd, &rect);
                    DPtoLP(hdc, (LPPOINT)&rect, 2);
                    FillRect(hdc, &rect, brush);
                }
                RemovePropW(hWnd, uxtheme_dlg_hook_prop);
                *pResult = TRUE;
                return TRUE;
            }
            GetViewportOrgEx(hdc, &org);
            SetBrushOrgEx(hdc, org.x, org.y, &old_org);
            GetClientRect(hWnd, &rect);
            FillRect(hdc, &rect, brush);
            SetBrushOrgEx(hdc, old_org.x, old_org.y, NULL);
            RemovePropW(hWnd, uxtheme_dlg_hook_prop);
            *pResult = TRUE;
            return TRUE;
        }
        case WM_CTLCOLORMSGBOX:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        {
            if (!IsThemeDialogTextureEnabled(hWnd))
                return 0;
            if (GetPropW(hWnd, uxtheme_dlg_hook_prop))
                return 0;
            dlgproc = (WNDPROC)GetWindowLongPtrW(hWnd, DWLP_DLGPROC);
            if (!dlgproc)
                return 0;
            SetPropW(hWnd, uxtheme_dlg_hook_prop, (HANDLE)1);
            lr = CallWindowProcW(dlgproc, hWnd, Msg, wParam, lParam);
            if (IsWindow(hWnd))
                RemovePropW(hWnd, uxtheme_dlg_hook_prop);
            if (lr || !IsWindow(hWnd))
            {
                *pResult = lr;
                return TRUE;
            }
            brush = UXTHEME_GetDialogBackgroundBrush(hWnd, FALSE);
            if (!brush)
            {
                *pResult = DefWindowProcW(hWnd, Msg, wParam, lParam);
                return TRUE;
            }
            hdc = (HDC)wParam;
            SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
            SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
            SetBkMode(hdc, TRANSPARENT);
            org.x = 0;
            org.y = 0;
            MapWindowPoints((HWND)lParam, hWnd, &org, 1);
            SetBrushOrgEx(hdc, -org.x, -org.y, NULL);
            *pResult = (LRESULT)brush;
            return TRUE;
        }
    }
    return 0;
}

static LRESULT CALLBACK
ThemeDlgPostWindowProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, ULONG_PTR ret,PDWORD unknown)
{
    return 0;
}

int WINAPI ThemeSetWindowRgn(HWND hWnd, HRGN hRgn, BOOL bRedraw)
{
    PWND_DATA_ENTRY Entry = ThemeReferenceWndData(hWnd);
    PWND_DATA pwndData;
    ULONG Generation;
    BOOL HadAppRegion, HadThemeRegion, WasDirty;
    int Ret;

    if (!Entry)
        return g_user32ApiHook.SetWindowRgn(hWnd, hRgn, bRedraw);
    pwndData = Entry->Data;
    AcquireSRWLockExclusive(&g_WndDataLock);
    if (!ThemeWndDataCurrentLocked(Entry))
    {
        ReleaseSRWLockExclusive(&g_WndDataLock);
        ThemeDereferenceWndData(Entry);
        return g_user32ApiHook.SetWindowRgn(hWnd, hRgn, bRedraw);
    }
    Generation = ++Entry->AppRegionGeneration;
    HadAppRegion = pwndData->HasAppDefinedRgn;
    HadThemeRegion = pwndData->HasThemeRgn;
    WasDirty = pwndData->DirtyThemeRegion;
    pwndData->HasAppDefinedRgn = hRgn != NULL;
    pwndData->HasThemeRgn = FALSE;
    if (!hRgn)
        pwndData->DirtyThemeRegion = TRUE;
    ++Entry->AppRegionOperations;
    ReleaseSRWLockExclusive(&g_WndDataLock);
    Ret = g_user32ApiHook.SetWindowRgn(hWnd, hRgn, bRedraw);
    AcquireSRWLockExclusive(&g_WndDataLock);
    --Entry->AppRegionOperations;
    if (ThemeWndDataCurrentLocked(Entry))
    {
        if (!Ret && Entry->AppRegionGeneration == Generation)
        {
            Entry->AppRegionGeneration = Generation - 1;
            pwndData->HasAppDefinedRgn = HadAppRegion;
            pwndData->HasThemeRgn = HadThemeRegion;
            pwndData->DirtyThemeRegion = WasDirty;
        }
    }
    ReleaseSRWLockExclusive(&g_WndDataLock);
    ThemeDereferenceWndData(Entry);
    return Ret;
}

BOOL WINAPI ThemeGetScrollInfo(HWND hwnd, int fnBar, LPSCROLLINFO lpsi)
{
    PWND_DATA pwndData;
    DWORD style;
    BOOL ret;

    /* Avoid creating a window context if it is not needed */
    if(!UXTHEME_IsAppThemed() || !(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT))
        goto dodefault;

    style = GetWindowLongW(hwnd, GWL_STYLE);
    if((style & (WS_HSCROLL|WS_VSCROLL))==0)
        goto dodefault;

    pwndData = ThemeGetWndData(hwnd);
    if (pwndData == NULL)
        goto dodefault;

    /*
     * Uxtheme needs to handle the tracking of the scrollbar itself
     * This means than if an application needs to get the track position
     * with GetScrollInfo, it will get wrong data. So uxtheme needs to
     * hook it and set the correct tracking position itself
     */
    ret = g_user32ApiHook.GetScrollInfo(hwnd, fnBar, lpsi);
    if ( lpsi &&
        (lpsi->fMask & SIF_TRACKPOS) &&
         pwndData->SCROLL_TrackingWin == hwnd &&
         pwndData->SCROLL_TrackingBar == fnBar)
    {
        lpsi->nTrackPos = pwndData->SCROLL_TrackingVal;
    }
    return ret;

dodefault:
    return g_user32ApiHook.GetScrollInfo(hwnd, fnBar, lpsi);
}

INT WINAPI ThemeSetScrollInfo(HWND hWnd, int fnBar, LPCSCROLLINFO lpsi, BOOL bRedraw)
{
    PWND_DATA pwndData;
    SCROLLINFO siout;
    LPSCROLLINFO lpsiout = &siout;
    BOOL IsThemed = FALSE;

    pwndData = ThemeGetWndData(hWnd);

    if (!pwndData)
        goto dodefault;

    if (pwndData->hthemeScrollbar)
        IsThemed = TRUE;

    memcpy(&siout, lpsi, sizeof(SCROLLINFO));
    if (IsThemed)
        siout.fMask |= SIF_THEMED;

dodefault:
    return g_user32ApiHook.SetScrollInfo(hWnd, fnBar, lpsiout, bRedraw);
}

/**********************************************************************
 *      Exports
 */

VOID WINAPI
ThemeDwmFrameChanged(HWND hWnd)
{
    gabMSGPmessages[WM_PAINT / 8] |= (1 << (WM_PAINT % 8));
    ThemeDwmUpdateCaptionButtons(hWnd);
}

static BOOL CALLBACK
ThemePostThemeChangedToProcess(HWND hWnd, LPARAM lParam)
{
    DWORD dwProcessId = 0;

    GetWindowThreadProcessId(hWnd, &dwProcessId);
    if (dwProcessId == (DWORD)(ULONG_PTR)lParam)
        PostMessageW(hWnd, WM_THEMECHANGED, 0, 0);
    return TRUE;
}

BOOL CALLBACK
ThemeInitApiHook(UAPIHK State, PUSERAPIHOOK puah)
{
    if (!puah || State != uahLoadInit)
    {
        ThDbg("uahstop pre-reload tid=%lu", GetCurrentThreadId());
        UXTHEME_ReloadTheme(FALSE);
        ThDbg("uahstop pre-cleanup tid=%lu", GetCurrentThreadId());
        ThemeCleanupWndContext(NULL, 0);
        ThDbg("uahstop done tid=%lu", GetCurrentThreadId());
        g_bThemeHooksActive = FALSE;
        return TRUE;
    }

    g_bThemeHooksActive = TRUE;

    /* Store the original functions from user32 */
    g_user32ApiHook = *puah;

    puah->DefWindowProcA = ThemeDefWindowProcA;
    puah->DefWindowProcW = ThemeDefWindowProcW;
    puah->PreWndProc = ThemePreWindowProc;
    puah->PostWndProc = ThemePostWindowProc;
    puah->PreDefDlgProc = ThemeDlgPreWindowProc;
    puah->PostDefDlgProc = ThemeDlgPostWindowProc;
    puah->DefWndProcArray.MsgBitArray  = gabDWPmessages;
    puah->DefWndProcArray.Size = UAHOWP_MAX_SIZE;
    puah->WndProcArray.MsgBitArray = gabMSGPmessages;
    puah->WndProcArray.Size = UAHOWP_MAX_SIZE;
    puah->DlgProcArray.MsgBitArray = gabDLGPmessages;
    puah->DlgProcArray.Size = UAHOWP_MAX_SIZE;

    puah->SetWindowRgn = ThemeSetWindowRgn;
    puah->GetScrollInfo = ThemeGetScrollInfo;
    puah->SetScrollInfo = ThemeSetScrollInfo;

    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCPAINT);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCACTIVATE);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCMOUSEMOVE);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCMOUSELEAVE);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCHITTEST);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_GETTITLEBARINFOEX);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCLBUTTONDOWN);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCUAHDRAWCAPTION);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCUAHDRAWFRAME);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_SETTEXT);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_WINDOWPOSCHANGED);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_CONTEXTMENU);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_STYLECHANGED);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_SETICON);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_NCDESTROY);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_SYSCOMMAND);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_CTLCOLORMSGBOX);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_CTLCOLORBTN);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_CTLCOLORSTATIC);
    UAH_HOOK_MESSAGE(puah->DefWndProcArray, WM_PRINTCLIENT);

    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_CREATE);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_SETTINGCHANGE);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_PAINT);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_PRINTCLIENT);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_LBUTTONDOWN);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_CAPTURECHANGED);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_LBUTTONUP);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_KEYUP);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_ENABLE);
    UAH_HOOK_MESSAGE(puah->WndProcArray, SBM_SETPOS);
    UAH_HOOK_MESSAGE(puah->WndProcArray, SBM_SETRANGE);
    UAH_HOOK_MESSAGE(puah->WndProcArray, SBM_SETRANGEREDRAW);
    UAH_HOOK_MESSAGE(puah->WndProcArray, SBM_SETSCROLLINFO);
    UAH_HOOK_MESSAGE(puah->WndProcArray, SBM_ENABLE_ARROWS);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_DRAWITEM);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_MEASUREITEM);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_WINDOWPOSCHANGING);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_WINDOWPOSCHANGED);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_STYLECHANGING);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_STYLECHANGED);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_NCCREATE);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_NCDESTROY);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_NCPAINT);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_MENUCHAR);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_MDISETMENU);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_THEMECHANGED);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_DWMCOMPOSITIONCHANGED);
    UAH_HOOK_MESSAGE(puah->WndProcArray, WM_UAHINIT);

    puah->DlgProcArray.MsgBitArray = gabDLGPmessages;
    puah->DlgProcArray.Size = UAHOWP_MAX_SIZE;

    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_INITDIALOG);
    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_CTLCOLORMSGBOX);
    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_CTLCOLORBTN);
    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_CTLCOLORDLG);
    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_CTLCOLORSTATIC);
    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_ERASEBKGND);
    UAH_HOOK_MESSAGE(puah->DlgProcArray, WM_PRINTCLIENT);

    UXTHEME_LoadThemeIfChanged();

    /* The hook is usually injected into a process lazily, on its first
     * DefWindowProc, long after the session theme was established at logon.
     * Top-level windows this process created before the hook loaded were
     * painted unhooked, and the very WM_THEMECHANGED that triggered the load
     * was dispatched by the still-unhooked DefWindowProc (WM_THEMECHANGED is a
     * WndProcArray message only, so RealDefWindowProc did nothing with it), so
     * they keep their classic frame.  Post a fresh WM_THEMECHANGED to this
     * process's own top-level windows so they are re-evaluated now that the
     * hook is active.  It must be Post, not Send: InitUserApiHook holds the
     * user-api-hook critical section across this callback, so a synchronous
     * message could deadlock. */
    EnumWindows(ThemePostThemeChangedToProcess, (LPARAM)(ULONG_PTR)GetCurrentProcessId());

    return TRUE;
}

typedef BOOL (WINAPI *PREGISTER_UAH)(PUSERAPIHOOKINFO puah);

static BOOL CALLBACK
ThemeSendThemeChanged(HWND hWnd, LPARAM lParam)
{
    SendNotifyMessageW(hWnd, WM_THEMECHANGED, 0, 0);
    return TRUE;
}

static BOOL CALLBACK
ThemeSendThemeChangedTree(HWND hWnd, LPARAM lParam)
{
    SendNotifyMessageW(hWnd, WM_THEMECHANGED, 0, 0);
    EnumChildWindows(hWnd, ThemeSendThemeChanged, 0);
    return TRUE;
}

/*
 * ThemeHooksInstall() runs in the Themes server, which lives in winlogon, so
 * its thread sits on the Winlogon desktop and the broadcast above only reaches
 * that desktop.  Windows already created on the interactive "Default" desktop
 * before the active visual style was established at logon (for example an
 * Explorer that started while the Themes service was still coming up) were
 * painted unthemed and will not repaint on their own.  Post a single
 * WM_THEMECHANGED to the Default desktop so those pre-existing windows pick up
 * the session theme.  This fires once when the hooks are installed, not once
 * per process, so it does not cause a broadcast storm, and SendNotifyMessage
 * keeps a hung client from stalling winlogon.
 */
static VOID
ThemeBroadcastToInteractiveDesktop(VOID)
{
    HDESK hDesk;

    hDesk = OpenDesktopW(L"Default", 0, FALSE, DESKTOP_READOBJECTS);
    if (!hDesk)
        return;

    EnumDesktopWindows(hDesk, ThemeSendThemeChangedTree, 0);
    CloseDesktop(hDesk);
}

BOOL WINAPI
ThemeHooksInstall()
{
    PREGISTER_UAH register_hook;
    USERAPIHOOKINFO uah;
    BOOL ret;

    /* ReactOS exports the Server 2003-style ABI for every version persona. */
    register_hook = (PREGISTER_UAH)GetProcAddress(GetModuleHandleW(L"user32.dll"), "RegisterUserApiHook");
    if (!register_hook)
        return FALSE;

    uah.m_size = sizeof(uah);
    uah.m_dllname1 = L"uxtheme.dll";
    uah.m_funname1 = L"ThemeInitApiHook";
    uah.m_dllname2 = NULL;
    uah.m_funname2 = NULL;
    ret = register_hook(&uah);

    UXTHEME_broadcast_theme_changed (NULL, TRUE);
    ThemeBroadcastToInteractiveDesktop();

    return ret;
}

BOOL WINAPI
ThemeHooksRemove()
{
    typedef BOOL (WINAPI *PUNREGISTER_UAH)(VOID);
    PUNREGISTER_UAH unregister_hook;
    BOOL ret = FALSE;

    unregister_hook = (PUNREGISTER_UAH)GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                                      "UnregisterUserApiHook");
    if (unregister_hook)
        ret = unregister_hook();

    UXTHEME_broadcast_theme_changed (NULL, FALSE);

    return ret;
}

INT WINAPI ClassicSystemParametersInfoW(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni)
{
    if (g_bThemeHooksActive)
    {
        return g_user32ApiHook.SystemParametersInfoW(uiAction, uiParam, pvParam, fWinIni);
    }

    return SystemParametersInfoW(uiAction, uiParam, pvParam, fWinIni);
}

INT WINAPI ClassicSystemParametersInfoA(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni)
{
    if (g_bThemeHooksActive)
    {
        return g_user32ApiHook.SystemParametersInfoA(uiAction, uiParam, pvParam, fWinIni);
    }

    return SystemParametersInfoA(uiAction, uiParam, pvParam, fWinIni);
}

INT WINAPI ClassicGetSystemMetrics(int nIndex)
{
    if (g_bThemeHooksActive)
    {
        return g_user32ApiHook.GetSystemMetrics(nIndex);
    }

    return GetSystemMetrics(nIndex);
}

BOOL WINAPI ClassicAdjustWindowRectEx(LPRECT lpRect, DWORD dwStyle, BOOL bMenu, DWORD dwExStyle)
{
    if (g_bThemeHooksActive)
    {
        return g_user32ApiHook.AdjustWindowRectEx(lpRect, dwStyle, bMenu, dwExStyle);
    }

    return AdjustWindowRectEx(lpRect, dwStyle, bMenu, dwExStyle);
}
