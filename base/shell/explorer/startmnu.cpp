/*
 * ReactOS Explorer
 *
 * Copyright 2006 - 2007 Thomas Weidenmueller <w3seek@reactos.org>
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
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "precomp.h"

HRESULT
UpdateStartMenu(IN OUT IMenuPopup *pMenuPopup,
                IN HBITMAP hbmBanner  OPTIONAL,
                IN BOOL bSmallIcons,
                IN BOOL bRefresh)
{
    CComPtr<IBanneredBar> pbb;
    HRESULT hRet;

    hRet = pMenuPopup->QueryInterface(IID_PPV_ARG(IBanneredBar, &pbb));
    if (SUCCEEDED(hRet))
    {
        hRet = pbb->SetBitmap(hbmBanner);

        /* Update the icon size */
        hRet = pbb->SetIconSize(bSmallIcons ? BMICON_SMALL : BMICON_LARGE);
    }

    if (bRefresh)
    {
        FIXME("Refresh the Start menu with communicating with SHELL32\n");
        // TODO: TRAYCMD_RELOAD_STARTMENUCFG
    }

    return hRet;
}

IMenuPopup*
CreateStartMenu(IN ITrayWindow *Tray,
                OUT IMenuBand **ppMenuBand,
                IN HBITMAP hbmBanner OPTIONAL,
                IN BOOL bSmallIcons)
{
    HRESULT hr;
    CComPtr<IMenuPopup> pMp;
    CComPtr<IUnknown> pSms;
    CComPtr<IMenuBand> pMb;
    CComPtr<IInitializeObject> pIo;
    CComPtr<IUnknown> pUnk;
    CComPtr<IBandSite> pBs;
    DWORD dwBandId = 0;

    hr = CStartMenuSite_CreateInstance(Tray, IID_PPV_ARG(IUnknown, &pSms));
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    hr = _CStartMenu_CreateInstance(IID_PPV_ARG(IMenuPopup, &pMp));
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    /* Set the menu site so we can handle messages */
    hr = IUnknown_SetSite(pMp, pSms);
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    /* Initialize the menu object */
    hr = pMp->QueryInterface(IID_PPV_ARG(IInitializeObject, &pIo));
    if (SUCCEEDED(hr))
        hr = pIo->Initialize();
    else
        hr = S_OK;

    /* Everything is initialized now. Let's get the IMenuBand interface. */
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    hr = pMp->GetClient(&pUnk);
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    hr = pUnk->QueryInterface(IID_PPV_ARG(IBandSite, &pBs));
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    /* Finally we have the IBandSite interface, there's only one
       band in it that apparently provides the IMenuBand interface */
    hr = pBs->EnumBands(0, &dwBandId);
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    hr = pBs->GetBandObject(dwBandId, IID_PPV_ARG(IMenuBand, &pMb));
    if (FAILED_UNEXPECTEDLY(hr))
        return NULL;

    UpdateStartMenu(pMp, hbmBanner, bSmallIcons, FALSE);

    *ppMenuBand = pMb.Detach();

    return pMp.Detach();
}

/* ---- The classic band as a Start menu host (StartMenuStyle 7) ----------------------- */

static CComPtr<IMenuPopup> g_ClassicPopup;
static CComPtr<IMenuBand> g_ClassicBand;
static ITrayWindow *g_ClassicTray = NULL;
static HWND g_hwndClassicTray = NULL;

HRESULT ClassicStartMenu_Create(IN ITrayWindow *Tray, IN HWND hwndTray)
{
    HBITMAP hbmBanner;
    IMenuBand *pBand = NULL;

    if (g_ClassicPopup)
        return S_FALSE;

    g_ClassicTray = Tray;
    g_hwndClassicTray = hwndTray;
    hbmBanner = LoadBitmapW(hExplorerInstance, MAKEINTRESOURCEW(IDB_STARTMENU));
    g_ClassicPopup.Attach(CreateStartMenu(Tray, &pBand, hbmBanner, g_TaskbarSettings.sr.SmSmallIcons));
    g_ClassicBand.Attach(pBand);
    return g_ClassicPopup ? S_OK : E_FAIL;
}

HRESULT ClassicStartMenu_Popup(IN const RECT *prcStartBtn, IN UINT uPosition)
{
    POINTL pt;
    RECTL rcExclude;
    DWORD dwFlags = 0;

    if (!g_ClassicPopup)
        return E_FAIL;

    rcExclude.left = prcStartBtn->left;
    rcExclude.top = prcStartBtn->top;
    rcExclude.right = prcStartBtn->right;
    rcExclude.bottom = prcStartBtn->bottom;
    switch (uPosition)
    {
    case ABE_BOTTOM:
        pt.x = rcExclude.left;
        pt.y = rcExclude.top;
        dwFlags |= MPPF_TOP;
        break;
    case ABE_TOP:
        pt.x = rcExclude.left;
        pt.y = rcExclude.bottom;
        dwFlags |= MPPF_BOTTOM;
        break;
    case ABE_LEFT:
        pt.x = rcExclude.right;
        pt.y = rcExclude.top;
        dwFlags |= MPPF_RIGHT;
        break;
    case ABE_RIGHT:
    default:
        pt.x = rcExclude.left;
        pt.y = rcExclude.top;
        dwFlags |= MPPF_LEFT;
        break;
    }

    HRESULT hr = g_ClassicPopup->Popup(&pt, &rcExclude, dwFlags);
    HWND hwndStartMenu;
    RECT rcMenu;

    if (SUCCEEDED(hr) && (uPosition == ABE_TOP || uPosition == ABE_BOTTOM) &&
        SUCCEEDED(IUnknown_GetWindow(g_ClassicPopup, &hwndStartMenu)) && ::GetWindowRect(hwndStartMenu, &rcMenu))
    {
        ::SetWindowPos(hwndStartMenu, NULL, StartMenu_AnchorX(prcStartBtn, rcMenu.right - rcMenu.left, 0), rcMenu.top,
                       0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return hr;
}

VOID ClassicStartMenu_Hide(VOID)
{
    if (g_ClassicPopup)
        g_ClassicPopup->OnSelect(MPOS_CANCELLEVEL);
}

BOOL ClassicStartMenu_IsVisible(VOID)
{
    HWND hwndStartMenu;

    if (!g_ClassicPopup || FAILED_UNEXPECTEDLY(IUnknown_GetWindow(g_ClassicPopup, &hwndStartMenu)))
        return FALSE;
    return ::IsWindowVisible(hwndStartMenu);
}

VOID ClassicStartMenu_Destroy(VOID)
{
    if (g_ClassicPopup)
    {
        CComPtr<IBanneredBar> pbb;

        /* The desk bar deletes a banner only when the next one replaces it,
           never in its destructor, so take ours back first */
        if (SUCCEEDED(g_ClassicPopup->QueryInterface(IID_PPV_ARG(IBanneredBar, &pbb))))
            pbb->SetBitmap(NULL);

        /* The desk bar, its band site and the band hold each other through
           their site pointers; a bare Release leaves all three alive with
           their windows. Cutting the site closes the band, tears the band
           site down and destroys both windows. */
        IUnknown_SetSite(g_ClassicPopup, NULL);
    }
    g_ClassicBand.Release();
    g_ClassicPopup.Release();
    g_ClassicTray = NULL;
    g_hwndClassicTray = NULL;
}

/* The band is built for one icon size: applied settings mean a new band */
VOID ClassicStartMenu_SettingsChanged(VOID)
{
    ITrayWindow *Tray = g_ClassicTray;
    HWND hwndTray = g_hwndClassicTray;

    if (!g_ClassicPopup)
        return;
    ClassicStartMenu_Hide();
    // FIXME: Please re-use the start menu (UpdateStartMenu, TRAYCMD_RELOAD_STARTMENUCFG)
    ClassicStartMenu_Destroy();
    ClassicStartMenu_Create(Tray, hwndTray);
}

VOID ClassicStartMenu_RefreshSettings(VOID)
{
    if (g_ClassicPopup)
        IUnknown_Exec(g_ClassicPopup, CLSID_MenuBand, 0x10000000, 0, NULL, NULL);
}

BOOL ClassicStartMenu_TranslateMenuMessage(IN OUT MSG *pMsg, OUT LRESULT *plRet)
{
    return g_ClassicBand && g_ClassicBand->TranslateMenuMessage(pMsg, plRet) == S_OK;
}

BOOL ClassicStartMenu_IsMenuMessage(IN MSG *pMsg)
{
    return g_ClassicBand && g_ClassicBand->IsMenuMessage(pMsg) == S_OK;
}
