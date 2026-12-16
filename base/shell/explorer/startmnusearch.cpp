/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Start menu search: apps, Settings pages and recent files
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"

SMSEARCHITEM::~SMSEARCHITEM()
{
    if (pidl)
        ILFree(pidl);
    if (hSmallIcon)
        DestroyIcon(hSmallIcon);
    if (hLargeIcon)
        DestroyIcon(hLargeIcon);
}

VOID CStartMenuSearch::Clear()
{
    for (SIZE_T i = 0; i < m_Items.GetCount(); i++)
        delete m_Items[i];
    m_Items.SetCount(0);
    m_bControlPanelLoaded = FALSE;
}

VOID CStartMenuSearch::DropKind(SMSEARCHKIND Kind)
{
    SIZE_T j = 0;

    for (SIZE_T i = 0; i < m_Items.GetCount(); i++)
    {
        if (m_Items[i]->Kind == Kind && !m_Items[i]->pidl)
            delete m_Items[i];
        else
            m_Items[j++] = m_Items[i];
    }
    m_Items.SetCount(j);
}

static BOOL CALLBACK
AddAppCallback(LPCWSTR pszName, LPCWSTR pszPath, LPARAM lParam)
{
    CAtlArray<SMSEARCHITEM*> *pItems = (CAtlArray<SMSEARCHITEM*> *)lParam;
    SMSEARCHITEM *pItem = new SMSEARCHITEM();

    pItem->Kind = SMSK_APP;
    pItem->Name = pszName;
    pItem->Target = pszPath;
    pItems->Add(pItem);
    return TRUE;
}

VOID CStartMenuSearch::AddApps()
{
    StartMenu2_EnumPrograms(AddAppCallback, (LPARAM)&m_Items);
}

/* Each entry of the name table is "Title|ms-settings page|keywords" */
VOID CStartMenuSearch::AddSettings()
{
    for (UINT id = IDS_SMS_SETTINGS_FIRST; id <= IDS_SMS_SETTINGS_LAST; id++)
    {
        WCHAR szEntry[256];
        if (!LoadStringW(hExplorerInstance, id, szEntry, _countof(szEntry)) || !szEntry[0])
            continue;

        LPWSTR pszUri = wcschr(szEntry, L'|');
        if (!pszUri)
            continue;
        *pszUri++ = UNICODE_NULL;
        LPWSTR pszKeywords = wcschr(pszUri, L'|');
        if (pszKeywords)
            *pszKeywords++ = UNICODE_NULL;

        SMSEARCHITEM *pItem = new SMSEARCHITEM();
        pItem->Kind = SMSK_SETTING;
        pItem->Name = szEntry;
        pItem->Target = L"ms-settings:";
        pItem->Target += pszUri;
        pItem->Keywords = pszKeywords ? pszKeywords : L"";
        m_Items.Add(pItem);
    }
}

/* The applets of the Control Panel namespace, by their display names */
VOID CStartMenuSearch::AddControlPanel()
{
    CComHeapPtr<ITEMIDLIST> pidlPanel;
    CComPtr<IShellFolder> Desktop, Panel;
    CComPtr<IEnumIDList> Enum;
    LPITEMIDLIST pidlChild;

    m_bControlPanelLoaded = TRUE;
    if (FAILED(SHGetSpecialFolderLocation(NULL, CSIDL_CONTROLS, &pidlPanel)) ||
        FAILED(SHGetDesktopFolder(&Desktop)) ||
        FAILED(Desktop->BindToObject(pidlPanel, NULL, IID_PPV_ARG(IShellFolder, &Panel))) ||
        Panel->EnumObjects(NULL, SHCONTF_NONFOLDERS | SHCONTF_FOLDERS, &Enum) != S_OK)
        return;

    while (Enum->Next(1, &pidlChild, NULL) == S_OK)
    {
        STRRET str;
        WCHAR szName[MAX_PATH];

        if (SUCCEEDED(Panel->GetDisplayNameOf(pidlChild, SHGDN_NORMAL, &str)) &&
            SUCCEEDED(StrRetToBufW(&str, pidlChild, szName, _countof(szName))) && szName[0])
        {
            SMSEARCHITEM *pItem = new SMSEARCHITEM();
            pItem->Kind = SMSK_SETTING;
            pItem->Name = szName;
            pItem->pidl = ILCombine(pidlPanel, pidlChild);
            if (pItem->pidl)
                m_Items.Add(pItem);
            else
                delete pItem;
        }
        ILFree(pidlChild);
    }
}

VOID CStartMenuSearch::AddRecent()
{
    WCHAR szDir[MAX_PATH], szSpec[MAX_PATH];
    WIN32_FIND_DATAW wfd;
    HANDLE hFind;

    if (FAILED(SHGetFolderPathW(NULL, CSIDL_RECENT, NULL, SHGFP_TYPE_CURRENT, szDir)) ||
        FAILED(StringCchPrintfW(szSpec, _countof(szSpec), L"%s\\*.lnk", szDir)))
        return;
    hFind = FindFirstFileW(szSpec, &wfd);
    if (hFind == INVALID_HANDLE_VALUE)
        return;
    do
    {
        WCHAR szName[MAX_PATH], szFull[MAX_PATH];

        if (wfd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN))
            continue;
        if (FAILED(StringCchPrintfW(szFull, _countof(szFull), L"%s\\%s", szDir, wfd.cFileName)))
            continue;
        StringCchCopyW(szName, _countof(szName), wfd.cFileName);
        PathRemoveExtensionW(szName);

        SMSEARCHITEM *pItem = new SMSEARCHITEM();
        pItem->Kind = SMSK_FILE;
        pItem->Name = szName;
        pItem->Target = szFull;
        m_Items.Add(pItem);
    } while (FindNextFileW(hFind, &wfd));
    FindClose(hFind);
}

VOID CStartMenuSearch::Refresh()
{
    DropKind(SMSK_APP);
    DropKind(SMSK_SETTING);
    DropKind(SMSK_FILE);
    AddApps();
    AddSettings();
    if (!m_bControlPanelLoaded)
        AddControlPanel();
    AddRecent();
}

/* 0 = no match; higher is better: whole name, start of name, start of a word, inside */
static int
MatchScore(LPCWSTR pszText, LPCWSTR pszQuery, int cchQuery)
{
    if (!pszText[0])
        return 0;
    if (lstrcmpiW(pszText, pszQuery) == 0)
        return 4;
    if (StrCmpNIW(pszText, pszQuery, cchQuery) == 0)
        return 3;
    for (LPCWSTR p = pszText + 1; *p; p++)
    {
        if (!IsCharAlphaNumericW(p[-1]) && IsCharAlphaNumericW(*p) && StrCmpNIW(p, pszQuery, cchQuery) == 0)
            return 2;
    }
    return StrStrIW(pszText, pszQuery) ? 1 : 0;
}

struct SMSEARCHHIT
{
    SIZE_T Index;
    int Score;
    int Kind;
    int cchName;
};

static int __cdecl
CompareHits(const void *a, const void *b)
{
    const SMSEARCHHIT *x = (const SMSEARCHHIT *)a, *y = (const SMSEARCHHIT *)b;

    if (x->Score != y->Score)
        return y->Score - x->Score;
    if (x->Kind != y->Kind)
        return x->Kind - y->Kind;
    if (x->cchName != y->cchName)
        return x->cchName - y->cchName;
    return x->Index < y->Index ? -1 : (x->Index > y->Index ? 1 : 0);
}

VOID CStartMenuSearch::Query(LPCWSTR pszQuery, CAtlArray<SIZE_T> &Results, SIZE_T cMax)
{
    CAtlArray<SMSEARCHHIT> Hits;
    CStringW Query(pszQuery);
    int cchQuery;

    Results.SetCount(0);
    Query.Trim();
    cchQuery = Query.GetLength();
    if (!cchQuery)
        return;

    for (SIZE_T i = 0; i < m_Items.GetCount(); i++)
    {
        SMSEARCHITEM *pItem = m_Items[i];
        int score = MatchScore(pItem->Name, Query, cchQuery) * 2;
        int kw = MatchScore(pItem->Keywords, Query, cchQuery);

        if (kw >= 2 && score < kw * 2 - 1)
            score = kw * 2 - 1;
        if (!score)
            continue;

        BOOL bDuplicate = FALSE;
        for (SIZE_T j = 0; j < Hits.GetCount(); j++)
        {
            SMSEARCHITEM *pOther = m_Items[Hits[j].Index];
            if (pOther->Kind == pItem->Kind && pOther->Name.CompareNoCase(pItem->Name) == 0)
            {
                bDuplicate = TRUE;
                break;
            }
        }
        if (bDuplicate)
            continue;

        SMSEARCHHIT Hit = { i, score, (int)pItem->Kind, pItem->Name.GetLength() };
        Hits.Add(Hit);
    }

    if (Hits.GetCount() > 1)
        qsort(Hits.GetData(), Hits.GetCount(), sizeof(SMSEARCHHIT), CompareHits);
    for (SIZE_T i = 0; i < Hits.GetCount() && Results.GetCount() < cMax; i++)
        Results.Add(Hits[i].Index);
}

VOID CStartMenuSearch::LoadIcons(SMSEARCHITEM *pItem)
{
    SHFILEINFOW sfi;
    WCHAR szPath[MAX_PATH];
    LPCWSTR pszPath = pItem->Target;
    UINT uFlags = 0;

    if (pItem->bIconTried)
        return;
    pItem->bIconTried = TRUE;

    if (pItem->pidl)
    {
        pszPath = (LPCWSTR)pItem->pidl;
        uFlags = SHGFI_PIDL;
    }
    else if (pItem->Kind == SMSK_SETTING)
    {
        if (!ExpandEnvironmentStringsW(L"%SystemRoot%\\ImmersiveControlPanel\\SystemSettings.exe",
                                       szPath, _countof(szPath)))
            return;
        pszPath = szPath;
    }

    ZeroMemory(&sfi, sizeof(sfi));
    if (SHGetFileInfoW(pszPath, 0, &sfi, sizeof(sfi), uFlags | SHGFI_ICON | SHGFI_SMALLICON))
        pItem->hSmallIcon = sfi.hIcon;
    ZeroMemory(&sfi, sizeof(sfi));
    if (SHGetFileInfoW(pszPath, 0, &sfi, sizeof(sfi), uFlags | SHGFI_ICON | SHGFI_LARGEICON))
        pItem->hLargeIcon = sfi.hIcon;
}

HICON CStartMenuSearch::SmallIcon(SIZE_T i)
{
    LoadIcons(m_Items[i]);
    return m_Items[i]->hSmallIcon;
}

HICON CStartMenuSearch::LargeIcon(SIZE_T i)
{
    LoadIcons(m_Items[i]);
    return m_Items[i]->hLargeIcon;
}

BOOL CStartMenuSearch::Launch(HWND hwndOwner, SIZE_T i)
{
    SMSEARCHITEM *pItem = m_Items[i];
    SHELLEXECUTEINFOW sei = { sizeof(sei) };

    sei.hwnd = hwndOwner;
    sei.nShow = SW_SHOWNORMAL;
    if (pItem->pidl)
    {
        sei.fMask = SEE_MASK_IDLIST;
        sei.lpIDList = pItem->pidl;
    }
    else
    {
        sei.lpFile = pItem->Target;
    }
    if (!ShellExecuteExW(&sei))
        return FALSE;
    if (pItem->Kind == SMSK_APP)
        StartMenuUsage_SetLastUsed(SM2_RECENT_LINK_KEY, pItem->Target);
    return TRUE;
}
