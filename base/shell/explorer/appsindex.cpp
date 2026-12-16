/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     All apps index: Start Menu programs enumerator, cache and change watcher
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include "appsindex.h"

#include <winnls.h>
#include <winuser.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <strsafe.h>
#include <stdlib.h>

#define APPSINDEX_DEBOUNCE_MS   250
#define APPSINDEX_DEBOUNCE_MAX  2000
#define APPSINDEX_MAX_WATCH     (MAXIMUM_WAIT_OBJECTS - 2)

APPSINDEX_ENTRY::~APPSINDEX_ENTRY()
{
    for (SIZE_T i = 0; i < Children.GetCount(); i++)
        delete Children[i];
}

CAppsSnapshot::~CAppsSnapshot()
{
    for (SIZE_T i = 0; i < Entries.GetCount(); i++)
        delete Entries[i];
}

LONG
CAppsSnapshot::Release()
{
    LONG cRef = InterlockedDecrement(&m_cRef);
    if (cRef == 0)
        delete this;
    return cRef;
}

UINT
CAppsSnapshot::FindGroup(WCHAR Group) const
{
    for (SIZE_T i = 0; i < Entries.GetCount(); i++)
    {
        if (Entries[i]->Group == Group)
            return (UINT)i;
    }
    return (UINT)-1;
}

WCHAR
CAppsIndex::GroupOf(LPCWSTR pszName)
{
    while (*pszName == L' ')
        pszName++;
    if (!*pszName || IS_HIGH_SURROGATE(*pszName))
        return APPSINDEX_GROUP_SYMBOL;

    /* Decomposing first turns accented letters (Á, Ñ) into their base letter. */
    WCHAR Folded[4] = { 0 };
    WCHAR Base = *pszName;
    if (FoldStringW(MAP_COMPOSITE, pszName, 1, Folded, _countof(Folded)) > 0)
        Base = Folded[0];

    WORD Type = 0;
    if (!GetStringTypeW(CT_CTYPE1, &Base, 1, &Type))
        return APPSINDEX_GROUP_SYMBOL;
    if (Type & C1_DIGIT)
        return APPSINDEX_GROUP_DIGIT;
    if (!(Type & C1_ALPHA))
        return APPSINDEX_GROUP_SYMBOL;
    CharUpperBuffW(&Base, 1);
    return Base;
}

static int
AppsGroupRank(WCHAR Group)
{
    if (Group == APPSINDEX_GROUP_SYMBOL)
        return 0;
    if (Group == APPSINDEX_GROUP_DIGIT)
        return 1;
    return 2 + Group;
}

static int __cdecl
AppsCompare(const void *a, const void *b)
{
    const APPSINDEX_ENTRY *pa = *(APPSINDEX_ENTRY* const*)a;
    const APPSINDEX_ENTRY *pb = *(APPSINDEX_ENTRY* const*)b;
    int ra = AppsGroupRank(pa->Group), rb = AppsGroupRank(pb->Group);
    if (ra != rb)
        return ra < rb ? -1 : 1;
    int r = CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, pa->Name, -1, pb->Name, -1);
    if (r == CSTR_LESS_THAN)
        return -1;
    if (r == CSTR_GREATER_THAN)
        return 1;
    return lstrcmpiW(pa->Path, pb->Path);
}

static VOID
AppsSort(CAtlArray<APPSINDEX_ENTRY*> &List)
{
    if (List.GetCount() > 1)
        qsort(List.GetData(), List.GetCount(), sizeof(APPSINDEX_ENTRY*), AppsCompare);
}

static APPSINDEX_ENTRY *
AppsFind(CAtlArray<APPSINDEX_ENTRY*> &List, LPCWSTR pszName, BOOL bFolder)
{
    for (SIZE_T i = 0; i < List.GetCount(); i++)
    {
        if (List[i]->bFolder == bFolder && List[i]->Name.CompareNoCase(pszName) == 0)
            return List[i];
    }
    return NULL;
}

static BOOL
AppsResolveName(LPCWSTR pszValue, CStringW &Name)
{
    if (!pszValue[0])
        return FALSE;
    if (pszValue[0] != L'@')
    {
        Name = pszValue;
        return TRUE;
    }

    WCHAR szExpanded[MAX_PATH * 2], szText[MAX_PATH];
    if (!ExpandEnvironmentStringsW(pszValue, szExpanded, _countof(szExpanded)))
        return FALSE;
    if (FAILED(SHLoadIndirectString(szExpanded, szText, _countof(szText), NULL)) || !szText[0])
        return FALSE;
    Name = szText;
    return TRUE;
}

/* desktop.ini [LocalizedFileNames] gives the display name of a file in that folder. */
static VOID
AppsLocalizedFileName(LPCWSTR pszIni, LPCWSTR pszFile, CStringW &Name)
{
    WCHAR szValue[MAX_PATH * 2];
    if (GetPrivateProfileStringW(L"LocalizedFileNames", pszFile, L"", szValue, _countof(szValue), pszIni))
        AppsResolveName(szValue, Name);
}

static VOID
AppsLocalizedFolderName(LPCWSTR pszDir, CStringW &Name)
{
    WCHAR szIni[MAX_PATH], szValue[MAX_PATH * 2];
    if (FAILED(StringCchPrintfW(szIni, _countof(szIni), L"%s\\desktop.ini", pszDir)) ||
        GetFileAttributesW(szIni) == INVALID_FILE_ATTRIBUTES)
    {
        return;
    }
    if (GetPrivateProfileStringW(L".ShellClassInfo", L"LocalizedResourceName", L"", szValue, _countof(szValue), szIni))
        AppsResolveName(szValue, Name);
}

static BOOL
AppsIsExcluded(LPCWSTR pszPath, const LPCWSTR *pExclude, UINT cExclude)
{
    for (UINT i = 0; i < cExclude; i++)
    {
        if (pExclude[i] && pExclude[i][0] && lstrcmpiW(pszPath, pExclude[i]) == 0)
            return TRUE;
    }
    return FALSE;
}

static BOOL
AppsIsLauncher(LPCWSTR pszFile)
{
    LPCWSTR pszExt = PathFindExtensionW(pszFile);
    return lstrcmpiW(pszExt, L".lnk") == 0 || lstrcmpiW(pszExt, L".url") == 0;
}

static BOOL
AppsStopped(HANDLE hStop)
{
    return hStop && WaitForSingleObject(hStop, 0) == WAIT_OBJECT_0;
}

/* Adds the shortcuts in pszDir to List. Subfolders are added as folder entries when
   pFolders is not NULL, or flattened into List when it is (contents of a top folder). */
static VOID
AppsEnumDir(LPCWSTR pszDir, BOOL bCommon, BOOL bFilesOnly,
            CAtlArray<APPSINDEX_ENTRY*> &List, CAtlArray<APPSINDEX_ENTRY*> *pFolders,
            const LPCWSTR *pExclude, UINT cExclude, UINT Depth, HANDLE hStop)
{
    WCHAR szSpec[MAX_PATH], szIni[MAX_PATH];
    WIN32_FIND_DATAW wfd;
    BOOL bHasIni = FALSE;

    if (AppsStopped(hStop) || Depth > 16 || FAILED(StringCchPrintfW(szSpec, _countof(szSpec), L"%s\\*", pszDir)))
        return;
    StringCchPrintfW(szIni, _countof(szIni), L"%s\\desktop.ini", pszDir);

    HANDLE hFind = FindFirstFileW(szSpec, &wfd);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        /* A slow or redirected folder must not hold up Shutdown */
        if (AppsStopped(hStop))
            break;
        if (wfd.cFileName[0] == L'.' &&
            (!wfd.cFileName[1] || (wfd.cFileName[1] == L'.' && !wfd.cFileName[2])))
        {
            continue;
        }
        if (lstrcmpiW(wfd.cFileName, L"desktop.ini") == 0)
        {
            bHasIni = TRUE;
            continue;
        }
        if (wfd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)
            continue;

        WCHAR szFull[MAX_PATH];
        if (FAILED(StringCchPrintfW(szFull, _countof(szFull), L"%s\\%s", pszDir, wfd.cFileName)))
            continue;

        if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (bFilesOnly || AppsIsExcluded(szFull, pExclude, cExclude))
                continue;
            if (!pFolders)
            {
                AppsEnumDir(szFull, bCommon, FALSE, List, NULL, pExclude, cExclude, Depth + 1, hStop);
                continue;
            }

            CStringW Name(wfd.cFileName);
            AppsLocalizedFolderName(szFull, Name);
            APPSINDEX_ENTRY *pFolder = AppsFind(*pFolders, Name, TRUE);
            if (!pFolder)
            {
                pFolder = new APPSINDEX_ENTRY();
                pFolder->bFolder = TRUE;
                pFolder->bCommon = bCommon;
                pFolder->Name = Name;
                pFolder->Path = szFull;
                pFolder->Created = ((ULONGLONG)wfd.ftCreationTime.dwHighDateTime << 32) |
                                   wfd.ftCreationTime.dwLowDateTime;
                pFolders->Add(pFolder);
            }
            AppsEnumDir(szFull, bCommon, FALSE, pFolder->Children, NULL, pExclude, cExclude, Depth + 1, hStop);
            continue;
        }

        if (!AppsIsLauncher(wfd.cFileName))
            continue;

        APPSINDEX_ENTRY *pItem = new APPSINDEX_ENTRY();
        pItem->bCommon = bCommon;
        pItem->Path = szFull;
        pItem->Created = ((ULONGLONG)wfd.ftCreationTime.dwHighDateTime << 32) |
                         wfd.ftCreationTime.dwLowDateTime;
        WCHAR szName[MAX_PATH];
        StringCchCopyW(szName, _countof(szName), wfd.cFileName);
        PathRemoveExtensionW(szName);
        pItem->Name = szName;
        /* desktop.ini may be listed after the shortcuts, so names are resolved below. */
        pItem->Group = 0;
        List.Add(pItem);
    } while (FindNextFileW(hFind, &wfd));
    FindClose(hFind);

    for (SIZE_T i = 0; i < List.GetCount(); i++)
    {
        APPSINDEX_ENTRY *pItem = List[i];
        if (pItem->bFolder || pItem->Group != 0)
            continue;
        if (bHasIni)
            AppsLocalizedFileName(szIni, PathFindFileNameW(pItem->Path), pItem->Name);
        pItem->Group = CAppsIndex::GroupOf(pItem->Name);
    }
}

/* The first entry with a name wins: per-user roots come before the all-users ones. */
static VOID
AppsDedup(CAtlArray<APPSINDEX_ENTRY*> &List)
{
    CAtlArray<APPSINDEX_ENTRY*> Kept;
    for (SIZE_T i = 0; i < List.GetCount(); i++)
    {
        APPSINDEX_ENTRY *p = List[i];
        if (!p->bFolder && AppsFind(Kept, p->Name, FALSE))
        {
            delete p;
            continue;
        }
        Kept.Add(p);
    }
    List.SetCount(Kept.GetCount());
    for (SIZE_T i = 0; i < Kept.GetCount(); i++)
        List[i] = Kept[i];
}

CAppsSnapshot *
CAppsIndex::Build(const APPSINDEX_ROOT *pRoots, UINT cRoots, const LPCWSTR *pExclude, UINT cExclude,
                  HANDLE hStop)
{
    DWORD dwStart = GetTickCount();
    CAppsSnapshot *pSnap = new CAppsSnapshot();
    CAtlArray<APPSINDEX_ENTRY*> Folders;

    for (UINT i = 0; i < cRoots; i++)
    {
        if (pRoots[i].Path.IsEmpty())
            continue;
        AppsEnumDir(pRoots[i].Path, pRoots[i].bCommon, pRoots[i].bFilesOnly,
                    pSnap->Entries, &Folders, pExclude, cExclude, 0, hStop);
    }
    if (AppsStopped(hStop))
    {
        for (SIZE_T i = 0; i < Folders.GetCount(); i++)
            delete Folders[i];
        pSnap->Release();
        return NULL;
    }
    AppsDedup(pSnap->Entries);

    for (SIZE_T i = 0; i < Folders.GetCount(); i++)
    {
        APPSINDEX_ENTRY *pFolder = Folders[i];
        AppsDedup(pFolder->Children);
        if (pFolder->Children.GetCount() == 0)
        {
            delete pFolder;
            continue;
        }
        AppsSort(pFolder->Children);
        pFolder->Group = GroupOf(pFolder->Name);
        pSnap->AppCount += (ULONG)pFolder->Children.GetCount();
        pSnap->FolderCount++;
        pSnap->Entries.Add(pFolder);
    }

    for (SIZE_T i = 0; i < pSnap->Entries.GetCount(); i++)
    {
        if (!pSnap->Entries[i]->bFolder)
            pSnap->AppCount++;
    }
    AppsSort(pSnap->Entries);
    pSnap->BuildMs = GetTickCount() - dwStart;
    return pSnap;
}

int
CAppsIndex::GetIconIndex(APPSINDEX_ENTRY *pEntry, BOOL bLarge)
{
    volatile LONG *pCache = bLarge ? &pEntry->LargeIcon : &pEntry->SmallIcon;
    LONG Index = *pCache;
    if (Index != APPSINDEX_ICON_UNKNOWN)
        return Index;

    /* The system image list owns the icon, so the index costs no GDI handle here. */
    SHFILEINFOW sfi = { 0 };
    UINT Flags = SHGFI_SYSICONINDEX | (bLarge ? SHGFI_LARGEICON : SHGFI_SMALLICON);
    Index = SHGetFileInfoW(pEntry->Path, 0, &sfi, sizeof(sfi), Flags) ? sfi.iIcon : -1;
    InterlockedExchange(pCache, Index);
    return Index;
}

CAppsIndex::CAppsIndex()
    : m_pSnap(NULL), m_hwndNotify(NULL), m_uMsg(0), m_hThread(NULL),
      m_hStop(NULL), m_hRefresh(NULL), m_hReady(NULL), m_Generation(0)
{
    InitializeCriticalSection(&m_cs);
}

CAppsIndex::~CAppsIndex()
{
    Shutdown();
    DeleteCriticalSection(&m_cs);
}

static VOID
AppsAddDefaultRoot(CAtlArray<APPSINDEX_ROOT> &Roots, int csidl, BOOL bCommon, BOOL bFilesOnly)
{
    WCHAR szPath[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, csidl, NULL, SHGFP_TYPE_CURRENT, szPath)))
        return;
    APPSINDEX_ROOT Root;
    Root.Path = szPath;
    Root.bCommon = bCommon;
    Root.bFilesOnly = bFilesOnly;
    Roots.Add(Root);
}

HRESULT
CAppsIndex::Initialize(HWND hwndNotify, UINT uMsg, const APPSINDEX_ROOT *pRoots, UINT cRoots,
                       const LPCWSTR *pExclude, UINT cExclude)
{
    if (m_hThread)
        return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);

    m_hwndNotify = hwndNotify;
    m_uMsg = uMsg;
    m_Roots.SetCount(0);
    m_Exclude.SetCount(0);

    if (pRoots)
    {
        for (UINT i = 0; i < cRoots; i++)
            m_Roots.Add(pRoots[i]);
        for (UINT i = 0; i < cExclude; i++)
            m_Exclude.Add(CStringW(pExclude[i]));
    }
    else
    {
        AppsAddDefaultRoot(m_Roots, CSIDL_STARTMENU, FALSE, TRUE);
        AppsAddDefaultRoot(m_Roots, CSIDL_PROGRAMS, FALSE, FALSE);
        AppsAddDefaultRoot(m_Roots, CSIDL_COMMON_STARTMENU, TRUE, TRUE);
        AppsAddDefaultRoot(m_Roots, CSIDL_COMMON_PROGRAMS, TRUE, FALSE);

        static const int Startup[] = { CSIDL_STARTUP, CSIDL_COMMON_STARTUP };
        for (UINT i = 0; i < _countof(Startup); i++)
        {
            WCHAR szPath[MAX_PATH];
            if (SUCCEEDED(SHGetFolderPathW(NULL, Startup[i], NULL, SHGFP_TYPE_CURRENT, szPath)))
                m_Exclude.Add(CStringW(szPath));
        }
    }

    m_hStop = CreateEventW(NULL, TRUE, FALSE, NULL);
    m_hRefresh = CreateEventW(NULL, FALSE, FALSE, NULL);
    m_hReady = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!m_hStop || !m_hRefresh || !m_hReady)
    {
        Shutdown();
        return E_OUTOFMEMORY;
    }

    m_hThread = CreateThread(NULL, 0, ThreadProc, this, 0, NULL);
    if (!m_hThread)
    {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        Shutdown();
        return hr;
    }
    return S_OK;
}

VOID
CAppsIndex::Shutdown()
{
    if (m_hThread)
    {
        SetEvent(m_hStop);
        WaitForSingleObject(m_hThread, INFINITE);
        CloseHandle(m_hThread);
        m_hThread = NULL;
    }
    if (m_hStop) { CloseHandle(m_hStop); m_hStop = NULL; }
    if (m_hRefresh) { CloseHandle(m_hRefresh); m_hRefresh = NULL; }
    if (m_hReady) { CloseHandle(m_hReady); m_hReady = NULL; }

    EnterCriticalSection(&m_cs);
    CAppsSnapshot *pOld = m_pSnap;
    m_pSnap = NULL;
    LeaveCriticalSection(&m_cs);
    if (pOld)
        pOld->Release();
    m_hwndNotify = NULL;
}

CAppsSnapshot *
CAppsIndex::AcquireSnapshot()
{
    EnterCriticalSection(&m_cs);
    CAppsSnapshot *pSnap = m_pSnap;
    if (pSnap)
        pSnap->AddRef();
    LeaveCriticalSection(&m_cs);
    return pSnap;
}

BOOL
CAppsIndex::WaitReady(DWORD dwMilliseconds)
{
    return m_hReady && WaitForSingleObject(m_hReady, dwMilliseconds) == WAIT_OBJECT_0;
}

VOID
CAppsIndex::Refresh()
{
    if (m_hRefresh)
        SetEvent(m_hRefresh);
}

VOID
CAppsIndex::Publish(CAppsSnapshot *pSnap)
{
    EnterCriticalSection(&m_cs);
    pSnap->Generation = ++m_Generation;
    CAppsSnapshot *pOld = m_pSnap;
    m_pSnap = pSnap;
    LeaveCriticalSection(&m_cs);

    if (pOld)
        pOld->Release();
    SetEvent(m_hReady);
    if (m_hwndNotify && m_uMsg)
        PostMessageW(m_hwndNotify, m_uMsg, pSnap->Generation, 0);
}

DWORD WINAPI
CAppsIndex::ThreadProc(LPVOID pv)
{
    static_cast<CAppsIndex*>(pv)->Run();
    return 0;
}

VOID
CAppsIndex::Run()
{
    CAtlArray<LPCWSTR> Exclude;
    for (SIZE_T i = 0; i < m_Exclude.GetCount(); i++)
        Exclude.Add(m_Exclude[i]);

    /* Watch before the first build, so a change made during it is not lost. */
    HANDLE Handles[MAXIMUM_WAIT_OBJECTS];
    DWORD cWatch = 0;
    Handles[0] = m_hStop;
    Handles[1] = m_hRefresh;
    for (SIZE_T i = 0; i < m_Roots.GetCount() && cWatch < APPSINDEX_MAX_WATCH; i++)
    {
        HANDLE h = FindFirstChangeNotificationW(m_Roots[i].Path, !m_Roots[i].bFilesOnly,
                                                FILE_NOTIFY_CHANGE_FILE_NAME |
                                                FILE_NOTIFY_CHANGE_DIR_NAME |
                                                FILE_NOTIFY_CHANGE_ATTRIBUTES |
                                                FILE_NOTIFY_CHANGE_LAST_WRITE);
        if (h != INVALID_HANDLE_VALUE)
            Handles[2 + cWatch++] = h;
    }

    CAppsSnapshot *pSnap = Build(m_Roots.GetData(), (UINT)m_Roots.GetCount(),
                                 Exclude.GetData(), (UINT)Exclude.GetCount(), m_hStop);
    if (pSnap)
        Publish(pSnap);

    while (pSnap)
    {
        DWORD cHandles = 2 + cWatch;
        DWORD Wait = WaitForMultipleObjects(cHandles, Handles, FALSE, INFINITE);
        if (Wait == WAIT_OBJECT_0 || Wait == WAIT_FAILED)
            break;

        /* Coalesce a burst (an installer writes many shortcuts) into one rebuild. */
        DWORD dwFirst = GetTickCount();
        BOOL bStop = FALSE;
        for (;;)
        {
            if (Wait >= WAIT_OBJECT_0 + 2 && Wait < WAIT_OBJECT_0 + cHandles)
            {
                DWORD Index = Wait - WAIT_OBJECT_0;
                if (!FindNextChangeNotification(Handles[Index]))
                {
                    FindCloseChangeNotification(Handles[Index]);
                    Handles[Index] = Handles[2 + cWatch - 1];
                    cWatch--;
                    cHandles--;
                }
            }
            if (GetTickCount() - dwFirst >= APPSINDEX_DEBOUNCE_MAX)
                break;
            Wait = WaitForMultipleObjects(cHandles, Handles, FALSE, APPSINDEX_DEBOUNCE_MS);
            if (Wait == WAIT_TIMEOUT)
                break;
            if (Wait == WAIT_OBJECT_0 || Wait == WAIT_FAILED)
            {
                bStop = TRUE;
                break;
            }
        }
        if (bStop)
            break;

        pSnap = Build(m_Roots.GetData(), (UINT)m_Roots.GetCount(),
                      Exclude.GetData(), (UINT)Exclude.GetCount(), m_hStop);
        if (pSnap)
            Publish(pSnap);
    }

    for (DWORD i = 0; i < cWatch; i++)
        FindCloseChangeNotification(Handles[2 + i]);
}
