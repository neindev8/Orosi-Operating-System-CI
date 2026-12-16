/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Start menu search: apps, Settings pages and recent files
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

enum SMSEARCHKIND { SMSK_APP, SMSK_SETTING, SMSK_FILE, SMSK_COUNT };

struct SMSEARCHITEM
{
    SMSEARCHKIND Kind;
    CStringW Name;
    CStringW Target;            /* file path, or an ms-settings: URI */
    CStringW Keywords;
    LPITEMIDLIST pidl;          /* Control Panel items are opened by their absolute pidl */
    HICON hSmallIcon;
    HICON hLargeIcon;
    BOOL bIconTried;

    SMSEARCHITEM() : Kind(SMSK_APP), pidl(NULL), hSmallIcon(NULL), hLargeIcon(NULL), bIconTried(FALSE) {}
    ~SMSEARCHITEM();
};

class CStartMenuSearch
{
public:
    CStartMenuSearch() : m_bControlPanelLoaded(FALSE) {}
    ~CStartMenuSearch() { Clear(); }

    /* Apps and recent files are read again on every call; Control Panel items once */
    VOID Refresh();
    VOID Clear();

    /* Indexes into the item list, best match first */
    VOID Query(LPCWSTR pszQuery, CAtlArray<SIZE_T> &Results, SIZE_T cMax);

    SMSEARCHITEM *Item(SIZE_T i) { return m_Items[i]; }
    SIZE_T Count() const { return m_Items.GetCount(); }

    HICON SmallIcon(SIZE_T i);
    HICON LargeIcon(SIZE_T i);
    BOOL Launch(HWND hwndOwner, SIZE_T i);

private:
    CAtlArray<SMSEARCHITEM*> m_Items;
    BOOL m_bControlPanelLoaded;

    VOID DropKind(SMSEARCHKIND Kind);
    VOID AddApps();
    VOID AddSettings();
    VOID AddControlPanel();
    VOID AddRecent();
    VOID LoadIcons(SMSEARCHITEM *pItem);
};

typedef BOOL (CALLBACK *SM2_PROGRAM_CALLBACK)(LPCWSTR pszName, LPCWSTR pszPath, LPARAM lParam);
VOID StartMenu2_EnumPrograms(IN SM2_PROGRAM_CALLBACK pfnCallback, IN LPARAM lParam);
