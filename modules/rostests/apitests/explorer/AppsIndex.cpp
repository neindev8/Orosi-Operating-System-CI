/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     All apps index: enumeration, names, groups, cache, change watcher, open time
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include <apitest.h>

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>

#include "appsindex.h"
#include <strsafe.h>

#define WM_APPSINDEX (WM_APP + 7)

static WCHAR g_Base[MAX_PATH], g_User[MAX_PATH], g_Common[MAX_PATH], g_Top[MAX_PATH], g_Perf[MAX_PATH];
static WCHAR g_Startup[MAX_PATH];
static WCHAR g_Target[MAX_PATH];

static void
Join(WCHAR *pszOut, LPCWSTR pszDir, LPCWSTR pszRel)
{
    StringCchPrintfW(pszOut, MAX_PATH, L"%s\\%s", pszDir, pszRel);
}

static void
MakeDir(LPCWSTR pszDir, LPCWSTR pszRel)
{
    WCHAR szPath[MAX_PATH];
    Join(szPath, pszDir, pszRel);
    SHCreateDirectoryExW(NULL, szPath, NULL);
}

static BOOL
MakeLink(LPCWSTR pszDir, LPCWSTR pszRel)
{
    WCHAR szPath[MAX_PATH];
    IShellLinkW *pLink = NULL;
    IPersistFile *pFile = NULL;
    HRESULT hr;

    Join(szPath, pszDir, pszRel);
    hr = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&pLink);
    if (FAILED(hr))
        return FALSE;
    pLink->SetPath(g_Target);
    hr = pLink->QueryInterface(IID_IPersistFile, (void **)&pFile);
    if (SUCCEEDED(hr))
    {
        hr = pFile->Save(szPath, TRUE);
        pFile->Release();
    }
    pLink->Release();
    return SUCCEEDED(hr);
}

static void
MakeFile(LPCWSTR pszDir, LPCWSTR pszRel, const char *pszText)
{
    WCHAR szPath[MAX_PATH];
    DWORD cb;
    Join(szPath, pszDir, pszRel);
    HANDLE h = CreateFileW(szPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE)
    {
        WriteFile(h, pszText, (DWORD)strlen(pszText), &cb, NULL);
        CloseHandle(h);
    }
}

static void
DeleteTree(LPCWSTR pszDir)
{
    WCHAR szSpec[MAX_PATH], szFull[MAX_PATH];
    WIN32_FIND_DATAW wfd;
    Join(szSpec, pszDir, L"*");
    HANDLE hFind = FindFirstFileW(szSpec, &wfd);
    if (hFind != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!wcscmp(wfd.cFileName, L".") || !wcscmp(wfd.cFileName, L".."))
                continue;
            Join(szFull, pszDir, wfd.cFileName);
            SetFileAttributesW(szFull, FILE_ATTRIBUTE_NORMAL);
            if (wfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                DeleteTree(szFull);
            else
                DeleteFileW(szFull);
        } while (FindNextFileW(hFind, &wfd));
        FindClose(hFind);
    }
    RemoveDirectoryW(pszDir);
}

static APPSINDEX_ENTRY *
FindEntry(CAtlArray<APPSINDEX_ENTRY*> &List, LPCWSTR pszName)
{
    for (SIZE_T i = 0; i < List.GetCount(); i++)
    {
        if (List[i]->Name.CompareNoCase(pszName) == 0)
            return List[i];
    }
    return NULL;
}

static int
GroupRank(WCHAR Group)
{
    if (Group == APPSINDEX_GROUP_SYMBOL)
        return 0;
    if (Group == APPSINDEX_GROUP_DIGIT)
        return 1;
    return 2 + Group;
}

static void
BuildFixture(void)
{
    WCHAR szIni[MAX_PATH];

    MakeLink(g_User, L"Zeta App.lnk");
    MakeLink(g_User, L"\x00E1pice.lnk");          /* ápice */
    MakeLink(g_User, L"\x00D1" L"and\x00FA.lnk");     /* Ñandú */
    MakeLink(g_User, L"7-Zip.lnk");
    MakeLink(g_User, L"_tool.lnk");
    MakeLink(g_User, L"Shared.lnk");
    MakeLink(g_Common, L"Shared.lnk");
    MakeLink(g_Common, L"Common Only.lnk");
    MakeFile(g_User, L"readme.txt", "x");
    MakeFile(g_User, L"Web.url", "[InternetShortcut]\r\nURL=http://localhost/\r\n");
    MakeLink(g_User, L"Hidden.lnk");
    WCHAR szHidden[MAX_PATH];
    Join(szHidden, g_User, L"Hidden.lnk");
    SetFileAttributesW(szHidden, FILE_ATTRIBUTE_HIDDEN);

    MakeDir(g_User, L"Accessories");
    MakeDir(g_Common, L"Accessories\\System Tools");
    MakeLink(g_User, L"Accessories\\Paint.lnk");
    MakeLink(g_Common, L"Accessories\\Notepad.lnk");
    MakeLink(g_Common, L"Accessories\\System Tools\\Defrag.lnk");
    MakeDir(g_User, L"Empty");
    MakeDir(g_User, L"Startup");
    MakeLink(g_User, L"Startup\\Boot.lnk");

    MakeDir(g_User, L"Loc");
    MakeLink(g_User, L"Loc\\x.lnk");
    MakeLink(g_User, L"Loc\\y.lnk");
    Join(szIni, g_User, L"Loc\\desktop.ini");
    WritePrivateProfileStringW(L".ShellClassInfo", L"LocalizedResourceName", L"Localized Folder", szIni);
    WritePrivateProfileStringW(L"LocalizedFileNames", L"x.lnk", L"Equis", szIni);
    WritePrivateProfileStringW(L"LocalizedFileNames", L"y.lnk", L"@%SystemRoot%\\system32\\shell32.dll,-21798", szIni);
    SetFileAttributesW(szIni, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);

    MakeLink(g_Top, L"Top.lnk");
    MakeDir(g_Top, L"Sub");
    MakeLink(g_Top, L"Sub\\NotListed.lnk");
}

static void
TestBuild(const APPSINDEX_ROOT *Roots, UINT cRoots, const LPCWSTR *Exclude)
{
    CAppsSnapshot *pSnap = CAppsIndex::Build(Roots, cRoots, Exclude, 1);
    ok(pSnap != NULL, "Build returned NULL\n");
    if (!pSnap)
        return;

    CAtlArray<APPSINDEX_ENTRY*> &E = pSnap->Entries;
    APPSINDEX_ENTRY *p;

    ok(FindEntry(E, L"Zeta App") != NULL, "Zeta App missing\n");
    ok(FindEntry(E, L"Web") != NULL, ".url shortcut missing\n");
    ok(FindEntry(E, L"readme") == NULL, "a .txt file is listed\n");
    ok(FindEntry(E, L"Hidden") == NULL, "a hidden shortcut is listed\n");
    ok(FindEntry(E, L"Empty") == NULL, "an empty folder is listed\n");
    ok(FindEntry(E, L"Startup") == NULL, "the excluded Startup folder is listed\n");
    ok(FindEntry(E, L"Top") != NULL, "a shortcut at the top of a files-only root is missing\n");
    ok(FindEntry(E, L"Sub") == NULL, "a folder of a files-only root is listed\n");
    ok(FindEntry(E, L"Common Only") != NULL, "all-users shortcut missing\n");

    int cShared = 0;
    for (SIZE_T i = 0; i < E.GetCount(); i++)
    {
        if (E[i]->Name.CompareNoCase(L"Shared") == 0)
        {
            cShared++;
            ok(!E[i]->bCommon, "the per-user copy should win\n");
        }
    }
    ok(cShared == 1, "Shared listed %d times\n", cShared);

    p = FindEntry(E, L"Accessories");
    ok(p && p->bFolder, "Accessories folder missing\n");
    if (p && p->bFolder)
    {
        ok(p->Children.GetCount() == 3, "Accessories has %u items\n", (UINT)p->Children.GetCount());
        if (p->Children.GetCount() == 3)
        {
            ok(!wcscmp(p->Children[0]->Name, L"Defrag"), "child 0 is %ls\n", (LPCWSTR)p->Children[0]->Name);
            ok(!wcscmp(p->Children[1]->Name, L"Notepad"), "child 1 is %ls\n", (LPCWSTR)p->Children[1]->Name);
            ok(!wcscmp(p->Children[2]->Name, L"Paint"), "child 2 is %ls\n", (LPCWSTR)p->Children[2]->Name);
        }
        ok(p->Group == L'A', "Accessories group %lc\n", (wint_t)(p->Group));
    }

    p = FindEntry(E, L"Localized Folder");
    ok(p && p->bFolder, "LocalizedResourceName not used for the folder name\n");
    if (p && p->bFolder)
    {
        WCHAR szExpanded[MAX_PATH], szExpected[MAX_PATH] = L"";
        ExpandEnvironmentStringsW(L"@%SystemRoot%\\system32\\shell32.dll,-21798", szExpanded, _countof(szExpanded));
        ok(FindEntry(p->Children, L"Equis") != NULL, "literal LocalizedFileNames value not used\n");
        if (FAILED(SHLoadIndirectString(szExpanded, szExpected, _countof(szExpected), NULL)) || !szExpected[0])
            skip("shell32 string 21798 is not available\n");
        else
            ok(FindEntry(p->Children, szExpected) != NULL,
               "indirect LocalizedFileNames value not used (expected %ls)\n", szExpected);
    }

    p = FindEntry(E, L"\x00E1pice");
    ok(p && p->Group == L'A', "a-acute pice group %lc\n", (wint_t)(p ? p->Group : L'?'));
    p = FindEntry(E, L"\x00D1" L"and\x00FA");
    ok(p && p->Group == L'N', "N-tilde andu group %lc\n", (wint_t)(p ? p->Group : L'?'));
    p = FindEntry(E, L"7-Zip");
    ok(p && p->Group == APPSINDEX_GROUP_DIGIT, "7-Zip group %lc\n", (wint_t)(p ? p->Group : L'?'));
    p = FindEntry(E, L"_tool");
    ok(p && p->Group == APPSINDEX_GROUP_SYMBOL, "_tool group %lc\n", (wint_t)(p ? p->Group : L'?'));
    p = FindEntry(E, L"Zeta App");
    ok(p && p->Group == L'Z', "Zeta group %lc\n", (wint_t)(p ? p->Group : L'?'));

    BOOL bOrdered = TRUE;
    for (SIZE_T i = 1; i < E.GetCount(); i++)
    {
        if (GroupRank(E[i - 1]->Group) > GroupRank(E[i]->Group))
            bOrdered = FALSE;
    }
    ok(bOrdered, "entries are not grouped in & # A-Z order\n");
    ok(E.GetCount() > 0 && E[0]->Group == APPSINDEX_GROUP_SYMBOL, "the first group is not &\n");
    ok(pSnap->FindGroup(L'Z') != (UINT)-1, "FindGroup(Z) failed\n");
    ok(pSnap->FindGroup(L'Q') == (UINT)-1, "FindGroup(Q) found an empty group\n");
    /* 9 top shortcuts, 3 in Accessories, 2 in Loc */
    ok(pSnap->AppCount == 14, "AppCount %lu\n", pSnap->AppCount);
    ok(pSnap->FolderCount == 2, "FolderCount %lu\n", pSnap->FolderCount);

    pSnap->Release();
}

static BOOL
WaitIndexMsg(HWND hwnd, DWORD dwTimeout, ULONG *pGeneration)
{
    DWORD dwStart = GetTickCount();
    for (;;)
    {
        MSG msg;
        while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_APPSINDEX)
            {
                if (pGeneration)
                    *pGeneration = (ULONG)msg.wParam;
                return TRUE;
            }
            DispatchMessageW(&msg);
        }
        DWORD dwElapsed = GetTickCount() - dwStart;
        if (dwElapsed >= dwTimeout)
            return FALSE;
        MsgWaitForMultipleObjects(0, NULL, FALSE, dwTimeout - dwElapsed, QS_POSTMESSAGE);
    }
}

static int
DrainIndexMsgs(HWND hwnd, DWORD dwQuiet)
{
    int c = 0;
    while (WaitIndexMsg(hwnd, dwQuiet, NULL))
        c++;
    return c;
}

static BOOL
HasEntry(CAppsIndex &Index, LPCWSTR pszName)
{
    CAppsSnapshot *pSnap = Index.AcquireSnapshot();
    BOOL bFound = pSnap && FindEntry(pSnap->Entries, pszName) != NULL;
    if (pSnap)
        pSnap->Release();
    return bFound;
}

static void
TestWatcher(const APPSINDEX_ROOT *Roots, UINT cRoots, const LPCWSTR *Exclude, HWND hwnd)
{
    CAppsIndex Index;
    ULONG Gen = 0, Gen2 = 0;
    WCHAR szA[MAX_PATH], szB[MAX_PATH];

    ok(Index.AcquireSnapshot() == NULL, "a snapshot before Initialize\n");
    ok(Index.Initialize(hwnd, WM_APPSINDEX, Roots, cRoots, Exclude, 1) == S_OK, "Initialize failed\n");
    ok(Index.WaitReady(10000), "first build not ready\n");
    ok(WaitIndexMsg(hwnd, 5000, &Gen), "no message for the first build\n");
    ok(Gen == 1, "first generation %lu\n", Gen);

    MakeLink(g_User, L"New One.lnk");
    ok(WaitIndexMsg(hwnd, 5000, &Gen2), "no rebuild after a new shortcut\n");
    DrainIndexMsgs(hwnd, 800);
    ok(HasEntry(Index, L"New One"), "new shortcut not in the index\n");
    ok(Gen2 > Gen, "generation did not grow (%lu -> %lu)\n", Gen, Gen2);

    Join(szA, g_User, L"New One.lnk");
    Join(szB, g_User, L"Renamed One.lnk");
    MoveFileW(szA, szB);
    ok(WaitIndexMsg(hwnd, 5000, NULL), "no rebuild after a rename\n");
    DrainIndexMsgs(hwnd, 800);
    ok(HasEntry(Index, L"Renamed One") && !HasEntry(Index, L"New One"), "rename not picked up\n");

    DeleteFileW(szB);
    ok(WaitIndexMsg(hwnd, 5000, NULL), "no rebuild after a delete\n");
    DrainIndexMsgs(hwnd, 800);
    ok(!HasEntry(Index, L"Renamed One"), "deleted shortcut still listed\n");

    MakeLink(g_Common, L"Accessories\\System Tools\\Deep.lnk");
    ok(WaitIndexMsg(hwnd, 5000, NULL), "no rebuild after a change in a nested all-users folder\n");
    DrainIndexMsgs(hwnd, 800);
    CAppsSnapshot *pSnap = Index.AcquireSnapshot();
    APPSINDEX_ENTRY *pAcc = pSnap ? FindEntry(pSnap->Entries, L"Accessories") : NULL;
    ok(pAcc && FindEntry(pAcc->Children, L"Deep") != NULL, "nested shortcut not picked up\n");

    /* A held snapshot stays valid while newer builds replace it. */
    UINT Before = pSnap ? (UINT)pSnap->Entries.GetCount() : 0;
    for (int i = 0; i < 50; i++)
    {
        WCHAR szName[MAX_PATH];
        StringCchPrintfW(szName, _countof(szName), L"Burst %02d.lnk", i);
        MakeLink(g_User, szName);
    }
    ok(WaitIndexMsg(hwnd, 5000, NULL), "no rebuild after a burst\n");
    int cMore = DrainIndexMsgs(hwnd, 1500);
    ok(cMore <= 3, "a burst of 50 shortcuts caused %d extra rebuilds\n", cMore);
    ok(HasEntry(Index, L"Burst 49"), "last burst shortcut missing\n");
    if (pSnap)
    {
        ok((UINT)pSnap->Entries.GetCount() == Before, "a held snapshot changed\n");
        pSnap->Release();
    }

    DWORD dwStart = GetTickCount();
    Index.Shutdown();
    DWORD dwStop = GetTickCount() - dwStart;
    ok(dwStop < 1000, "Shutdown took %lu ms\n", dwStop);
    ok(Index.AcquireSnapshot() == NULL, "a snapshot after Shutdown\n");
}

static void
TestPerf(HWND hwnd)
{
    APPSINDEX_ROOT Root;
    UINT cLinks = 0;
    WCHAR szRel[MAX_PATH];

    for (int f = 0; f < 32; f++)
    {
        StringCchPrintfW(szRel, _countof(szRel), L"Vendor %02d", f);
        MakeDir(g_Perf, szRel);
        for (int i = 0; i < 10; i++)
        {
            StringCchPrintfW(szRel, _countof(szRel), L"Vendor %02d\\Tool %02d-%02d.lnk", f, f, i);
            cLinks += MakeLink(g_Perf, szRel);
        }
    }
    for (int i = 0; i < 20; i++)
    {
        StringCchPrintfW(szRel, _countof(szRel), L"App %c%02d.lnk", L'A' + i, i);
        cLinks += MakeLink(g_Perf, szRel);
    }
    ok(cLinks == 340, "created %u shortcuts\n", cLinks);

    Root.Path = g_Perf;
    Root.bCommon = FALSE;
    Root.bFilesOnly = FALSE;

    DWORD Best = MAXDWORD;
    for (int i = 0; i < 3; i++)
    {
        CAppsSnapshot *pSnap = CAppsIndex::Build(&Root, 1, NULL, 0);
        ok(pSnap && pSnap->AppCount == 340, "perf AppCount %lu\n", pSnap ? pSnap->AppCount : 0);
        if (pSnap)
        {
            if (pSnap->BuildMs < Best)
                Best = pSnap->BuildMs;
            pSnap->Release();
        }
    }

    CAppsIndex Index;
    ok(Index.Initialize(hwnd, WM_APPSINDEX, &Root, 1, NULL, 0) == S_OK, "perf Initialize failed\n");
    ok(Index.WaitReady(10000), "perf build not ready\n");
    DrainIndexMsgs(hwnd, 300);

    LARGE_INTEGER Freq, t0, t1, t2;
    QueryPerformanceFrequency(&Freq);
    QueryPerformanceCounter(&t0);
    CAppsSnapshot *pSnap = Index.AcquireSnapshot();
    UINT cWalk = 0;
    for (SIZE_T i = 0; pSnap && i < pSnap->Entries.GetCount(); i++)
        cWalk += 1 + (UINT)pSnap->Entries[i]->Children.GetCount();
    QueryPerformanceCounter(&t1);
    /* A first page of All apps shows about 24 rows. */
    int cIcons = 0;
    for (SIZE_T i = 0; pSnap && i < pSnap->Entries.GetCount() && cIcons < 24; i++, cIcons++)
        CAppsIndex::GetIconIndex(pSnap->Entries[i], FALSE);
    QueryPerformanceCounter(&t2);

    ULONG usOpen = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / Freq.QuadPart);
    ULONG usIcons = (ULONG)((t2.QuadPart - t1.QuadPart) * 1000000 / Freq.QuadPart);
    trace("APPSINDEX-PERF shortcuts=%u folders=32 build_ms=%lu open_us=%lu icons24_us=%lu walked=%u\n",
          cLinks, Best, usOpen, usIcons, cWalk);
    ok(Best < 2000, "building 340 shortcuts took %lu ms\n", Best);
    ok(usOpen < 5000, "opening the cached index took %lu us\n", usOpen);
    if (pSnap)
        pSnap->Release();

    /* Rebuilds must not leak handles; the icon cache costs no GDI object per entry. */
    DWORD hBefore = 0, hAfter = 0;
    GetProcessHandleCount(GetCurrentProcess(), &hBefore);
    DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD userBefore = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    for (int i = 0; i < 5; i++)
    {
        Index.Refresh();
        WaitIndexMsg(hwnd, 5000, NULL);
        pSnap = Index.AcquireSnapshot();
        for (SIZE_T j = 0; pSnap && j < pSnap->Entries.GetCount(); j++)
            CAppsIndex::GetIconIndex(pSnap->Entries[j], FALSE);
        if (pSnap)
            pSnap->Release();
    }
    DrainIndexMsgs(hwnd, 300);
    GetProcessHandleCount(GetCurrentProcess(), &hAfter);
    DWORD gdiAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD userAfter = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    ok(hAfter <= hBefore + 2, "handles %lu -> %lu over 5 rebuilds\n", hBefore, hAfter);
    ok(gdiAfter == gdiBefore, "GDI objects %lu -> %lu over 5 rebuilds\n", gdiBefore, gdiAfter);
    ok(userAfter == userBefore, "USER objects %lu -> %lu over 5 rebuilds\n", userBefore, userAfter);
    trace("APPSINDEX-HANDLES kernel %lu->%lu gdi %lu->%lu user %lu->%lu\n",
          hBefore, hAfter, gdiBefore, gdiAfter, userBefore, userAfter);
    Index.Shutdown();
}

static void
TestDefaultRoots(HWND hwnd)
{
    CAppsIndex Index;
    ok(Index.Initialize(hwnd, WM_APPSINDEX) == S_OK, "default Initialize failed\n");
    ok(Index.WaitReady(15000), "default build not ready\n");
    CAppsSnapshot *pSnap = Index.AcquireSnapshot();
    ok(pSnap != NULL, "no default snapshot\n");
    if (pSnap)
    {
        trace("APPSINDEX-DEFAULT apps=%lu folders=%lu build_ms=%lu\n",
              pSnap->AppCount, pSnap->FolderCount, pSnap->BuildMs);
        ok(FindEntry(pSnap->Entries, L"Startup") == NULL, "the Startup folder is listed\n");
        pSnap->Release();
    }
    Index.Shutdown();
    DrainIndexMsgs(hwnd, 100);
}

START_TEST(AppsIndex)
{
    WCHAR szTemp[MAX_PATH];

    CoInitialize(NULL);
    GetTempPathW(_countof(szTemp), szTemp);
    StringCchPrintfW(g_Base, _countof(g_Base), L"%sappsindex_%lu", szTemp, GetCurrentProcessId());
    Join(g_User, g_Base, L"User");
    Join(g_Common, g_Base, L"Common");
    Join(g_Top, g_Base, L"Top");
    Join(g_Perf, g_Base, L"Perf");
    Join(g_Startup, g_User, L"Startup");
    GetSystemDirectoryW(g_Target, _countof(g_Target));
    PathAppendW(g_Target, L"notepad.exe");
    SHCreateDirectoryExW(NULL, g_User, NULL);
    SHCreateDirectoryExW(NULL, g_Common, NULL);
    SHCreateDirectoryExW(NULL, g_Top, NULL);
    SHCreateDirectoryExW(NULL, g_Perf, NULL);

    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ok(hwnd != NULL, "no message window\n");

    BuildFixture();

    APPSINDEX_ROOT Roots[3];
    Roots[0].Path = g_Top;    Roots[0].bCommon = FALSE; Roots[0].bFilesOnly = TRUE;
    Roots[1].Path = g_User;   Roots[1].bCommon = FALSE; Roots[1].bFilesOnly = FALSE;
    Roots[2].Path = g_Common; Roots[2].bCommon = TRUE;  Roots[2].bFilesOnly = FALSE;
    LPCWSTR Exclude[1] = { g_Startup };

    TestBuild(Roots, _countof(Roots), Exclude);

    /* A build asked to stop gives up and returns nothing */
    HANDLE hStop = CreateEventW(NULL, TRUE, TRUE, NULL);
    ok(CAppsIndex::Build(Roots, _countof(Roots), Exclude, 1, hStop) == NULL, "a stopped build returned a snapshot\n");
    CloseHandle(hStop);
    TestWatcher(Roots, _countof(Roots), Exclude, hwnd);
    TestPerf(hwnd);
    TestDefaultRoots(hwnd);

    DestroyWindow(hwnd);
    DeleteTree(g_Base);
    CoUninitialize();
}
