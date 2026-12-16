/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     All apps index: Start Menu programs enumerator, cache and change watcher
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#pragma once

#include <windows.h>
#include <atlbase.h>
#include <atlstr.h>
#include <atlcoll.h>

#define APPSINDEX_GROUP_SYMBOL  L'&'
#define APPSINDEX_GROUP_DIGIT   L'#'
#define APPSINDEX_ICON_UNKNOWN  (-2)

struct APPSINDEX_ENTRY
{
    CStringW Name;
    CStringW Path;
    WCHAR Group;
    BOOL bFolder;
    BOOL bCommon;
    ULONGLONG Created;
    volatile LONG SmallIcon;
    volatile LONG LargeIcon;
    CAtlArray<APPSINDEX_ENTRY*> Children;

    APPSINDEX_ENTRY()
        : Group(APPSINDEX_GROUP_SYMBOL), bFolder(FALSE), bCommon(FALSE), Created(0),
          SmallIcon(APPSINDEX_ICON_UNKNOWN), LargeIcon(APPSINDEX_ICON_UNKNOWN) {}
    ~APPSINDEX_ENTRY();
};

/* One immutable build of the index. Readers keep it alive with AddRef/Release. */
class CAppsSnapshot
{
public:
    CAtlArray<APPSINDEX_ENTRY*> Entries;
    ULONG Generation;
    ULONG AppCount;
    ULONG FolderCount;
    DWORD BuildMs;

    CAppsSnapshot() : Generation(0), AppCount(0), FolderCount(0), BuildMs(0), m_cRef(1) {}
    LONG AddRef() { return InterlockedIncrement(&m_cRef); }
    LONG Release();
    UINT FindGroup(WCHAR Group) const;

private:
    ~CAppsSnapshot();
    volatile LONG m_cRef;
};

struct APPSINDEX_ROOT
{
    CStringW Path;
    BOOL bCommon;
    BOOL bFilesOnly;
};

class CAppsIndex
{
public:
    CAppsIndex();
    ~CAppsIndex();

    /* pRoots NULL = the per-user and all-users Start Menu and Programs folders.
       After each build, uMsg is posted to hwndNotify with wParam = generation. */
    HRESULT Initialize(HWND hwndNotify, UINT uMsg,
                       const APPSINDEX_ROOT *pRoots = NULL, UINT cRoots = 0,
                       const LPCWSTR *pExclude = NULL, UINT cExclude = 0);
    VOID Shutdown();

    /* Returns NULL until the first build is done. The caller releases the result. */
    CAppsSnapshot *AcquireSnapshot();
    BOOL WaitReady(DWORD dwMilliseconds);
    VOID Refresh();

    /* Returns NULL when hStop is signalled before the build is done. */
    static CAppsSnapshot *Build(const APPSINDEX_ROOT *pRoots, UINT cRoots,
                                const LPCWSTR *pExclude, UINT cExclude, HANDLE hStop = NULL);
    static WCHAR GroupOf(LPCWSTR pszName);
    static int GetIconIndex(APPSINDEX_ENTRY *pEntry, BOOL bLarge);

private:
    static DWORD WINAPI ThreadProc(LPVOID pv);
    VOID Run();
    VOID Publish(CAppsSnapshot *pSnap);

    CRITICAL_SECTION m_cs;
    CAppsSnapshot *m_pSnap;
    CAtlArray<APPSINDEX_ROOT> m_Roots;
    CAtlArray<CStringW> m_Exclude;
    HWND m_hwndNotify;
    UINT m_uMsg;
    HANDLE m_hThread;
    HANDLE m_hStop;
    HANDLE m_hRefresh;
    HANDLE m_hReady;
    ULONG m_Generation;
};
