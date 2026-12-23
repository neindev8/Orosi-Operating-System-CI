/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Explorer windows and tabs on a removable drive that is pulled
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Needs a removable drive and a host that pulls it and plugs it again between cases:
 *   EXPLORER_RM_DRIVE  the drive, for example E:
 *   EXPLORER_RM_SYNC   a folder the host can read (the host sees "ready-<case>" and pulls the drive)
 * Without both variables the test is skipped.
 */

#include <apitest.h>

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>

#define CABINET_CLASS L"CabinetWClass"
#define MAX_WINDOWS   16
#define LIMIT_MS      4000

typedef enum { StayAsIs, GoThisPc, Close } EXPECT;

static WCHAR g_Drive[4];
static WCHAR g_Sync[MAX_PATH];
static WCHAR g_ThisPcTitle[MAX_PATH];

static void Pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG msg;

    while ((LONG)(GetTickCount() - end) < 0)
    {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(20);
    }
}

typedef struct { HWND List[MAX_WINDOWS]; int Count; } WINDOWS;

static BOOL CALLBACK CollectProc(HWND hwnd, LPARAM lParam)
{
    WINDOWS *w = (WINDOWS *)lParam;
    WCHAR cls[32];

    if (GetClassNameW(hwnd, cls, _countof(cls)) && !wcscmp(cls, CABINET_CLASS) && w->Count < MAX_WINDOWS)
        w->List[w->Count++] = hwnd;
    return TRUE;
}

static BOOL Contains(const WINDOWS *w, HWND hwnd)
{
    int i;

    for (i = 0; i < w->Count; i++)
        if (w->List[i] == hwnd)
            return TRUE;
    return FALSE;
}

static BOOL TitleHas(HWND hwnd, PCWSTR name)
{
    WCHAR title[MAX_PATH];
    WCHAR want[MAX_PATH + 16];

    swprintf(want, _countof(want), L"%s - ", name);
    return IsWindow(hwnd) && GetWindowTextW(hwnd, title, _countof(title)) &&
           (!wcscmp(title, name) || wcsstr(title, want) == title);
}

static void CloseAll(void)
{
    WINDOWS w = { { 0 }, 0 };
    int i;

    EnumWindows(CollectProc, (LPARAM)&w);
    for (i = 0; i < w.Count; i++)
        PostMessageW(w.List[i], WM_CLOSE, 0, 0);
    Pump(1500);
}

static HWND OpenWindow(PCWSTR path)
{
    WINDOWS before = { { 0 }, 0 };
    DWORD end = GetTickCount() + 20000;

    EnumWindows(CollectProc, (LPARAM)&before);
    if (!_wcsnicmp(path, L"shell:", 6))
    {
        WCHAR cmd[MAX_PATH + 32];
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi;

        swprintf(cmd, _countof(cmd), L"explorer.exe %s", path);
        if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    else
    {
        ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
    }
    while ((LONG)(GetTickCount() - end) < 0)
    {
        WINDOWS now = { { 0 }, 0 };
        int i;

        Pump(200);
        EnumWindows(CollectProc, (LPARAM)&now);
        for (i = 0; i < now.Count; i++)
        {
            WCHAR title[MAX_PATH];

            if (!Contains(&before, now.List[i]) && GetWindowTextW(now.List[i], title, _countof(title)))
            {
                Pump(1000);
                return now.List[i];
            }
        }
    }
    return NULL;
}

static void Key(WORD vk, BOOL control)
{
    INPUT in[4] = { 0 };
    int n = 0;

    if (control)
    {
        in[n].type = INPUT_KEYBOARD;
        in[n++].ki.wVk = VK_CONTROL;
    }
    in[n].type = INPUT_KEYBOARD;
    in[n++].ki.wVk = vk;
    in[n].type = INPUT_KEYBOARD;
    in[n].ki.wVk = vk;
    in[n++].ki.dwFlags = KEYEVENTF_KEYUP;
    if (control)
    {
        in[n].type = INPUT_KEYBOARD;
        in[n].ki.wVk = VK_CONTROL;
        in[n++].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    SendInput(n, in, sizeof(INPUT));
    Pump(300);
}

static void TypeText(PCWSTR text)
{
    for (; *text; text++)
    {
        INPUT in[2] = { 0 };

        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wScan = in[1].ki.wScan = *text;
        in[0].ki.dwFlags = KEYEVENTF_UNICODE;
        in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        Pump(30);
    }
}

static void Goto(HWND hwnd, PCWSTR path)
{
    SetForegroundWindow(hwnd);
    Pump(300);
    Key('L', TRUE);
    TypeText(path);
    Key(VK_RETURN, FALSE);
    Pump(1500);
}

static void NewTabOn(HWND hwnd, PCWSTR path)
{
    SetForegroundWindow(hwnd);
    Pump(300);
    Key('T', TRUE);
    Pump(700);
    Goto(hwnd, path);
}

static void WaitDrive(BOOL present)
{
    DWORD end = GetTickCount() + 90000;

    while ((LONG)(GetTickCount() - end) < 0 && (GetDriveTypeW(g_Drive) != DRIVE_NO_ROOT_DIR) != present)
        Pump(200);
}

static void Ready(PCWSTR name)
{
    WCHAR path[MAX_PATH];
    HANDLE file;

    swprintf(path, _countof(path), L"%sready-%s", g_Sync, name);
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE)
    {
        DWORD written;

        WriteFile(file, "x", 1, &written, NULL);
        CloseHandle(file);
    }
}

static int CountDialogs(void)
{
    int n = 0;
    HWND h = NULL;

    while ((h = FindWindowExW(NULL, h, L"#32770", NULL)) != NULL)
        if (IsWindowVisible(h))
            n++;
    return n;
}

typedef struct { HWND Window; EXPECT Expect; PCWSTR Tail; } CHECK;

static BOOL InState(const CHECK *check)
{
    switch (check->Expect)
    {
        case Close: return !IsWindow(check->Window);
        case GoThisPc: return TitleHas(check->Window, g_ThisPcTitle);
        default: return TitleHas(check->Window, check->Tail);
    }
}

/* The host pulls the drive once "ready-<name>" exists; the clock starts when the letter is gone.
 * Every window must be in its final state, never a dialog, and a window that moves must do so within the limit. */
static void PullAndCheck(PCWSTR name, CHECK *checks, int count)
{
    DWORD start, reached[4] = { 0 };
    int i, dialogs = CountDialogs();

    Ready(name);
    WaitDrive(FALSE);
    start = GetTickCount();
    while ((LONG)(GetTickCount() - (start + LIMIT_MS)) < 0)
    {
        Pump(100);
        for (i = 0; i < count; i++)
        {
            if (!reached[i] && checks[i].Expect != StayAsIs && InState(&checks[i]))
            {
                reached[i] = GetTickCount() - start + 1;
                trace("case %ls window %d reached its state after %lu ms\n", name, i, reached[i] - 1);
            }
        }
    }
    for (i = 0; i < count; i++)
    {
        ok(checks[i].Window != NULL, "case %ls: window %d did not open\n", name, i);
        ok(InState(&checks[i]), "case %ls: window %d is not in the Windows 11 state after %d ms\n", name, i, LIMIT_MS);
        ok(checks[i].Expect == StayAsIs || reached[i], "case %ls: window %d was too slow\n", name, i);
    }
    ok(CountDialogs() == dialogs, "case %ls: a dialog appeared\n", name);
    WaitDrive(TRUE);
    Pump(3000);
}

static void Prepare(void)
{
    CloseAll();
    WaitDrive(TRUE);
}

START_TEST(RemovedDrive)
{
    WCHAR root[8], dir[MAX_PATH], windir[MAX_PATH], cwin[MAX_PATH], cname[MAX_PATH];
    HWND ref, a, b, c;
    CHECK chk[2];
    PCWSTR sync = _wgetenv(L"EXPLORER_RM_SYNC");
    PCWSTR drive = _wgetenv(L"EXPLORER_RM_DRIVE");

    if (!sync || !drive || !drive[0])
    {
        skip("EXPLORER_RM_DRIVE and EXPLORER_RM_SYNC are not set\n");
        return;
    }
    swprintf(g_Drive, _countof(g_Drive), L"%c:\\", drive[0]);
    wcscpy(g_Sync, sync);
    swprintf(root, _countof(root), L"%c:\\", drive[0]);
    swprintf(dir, _countof(dir), L"%sfolder", root);
    CreateDirectoryW(dir, NULL);
    GetWindowsDirectoryW(windir, _countof(windir));
    wcscpy(cwin, windir);
    wcscpy(cname, wcsrchr(windir, L'\\') + 1);

    CloseAll();
    ref = OpenWindow(L"shell:MyComputerFolder");
    ok(ref != NULL, "This PC window did not open\n");
    if (ref)
    {
        WCHAR title[MAX_PATH], *sep;

        GetWindowTextW(ref, title, _countof(title));
        sep = wcsstr(title, L" - ");
        if (sep)
            *sep = UNICODE_NULL;
        wcscpy(g_ThisPcTitle, title);
    }
    CloseAll();

    /* A: one window on the root, nothing else: it goes to This PC */
    Prepare();
    a = OpenWindow(root);
    chk[0].Window = a; chk[0].Expect = GoThisPc; chk[0].Tail = NULL;
    PullAndCheck(L"A", chk, 1);

    /* B: one window on a folder of the drive: it closes */
    Prepare();
    a = OpenWindow(dir);
    chk[0].Window = a; chk[0].Expect = Close; chk[0].Tail = NULL;
    PullAndCheck(L"B", chk, 1);

    /* C: a window on the root that went into the folder: it closes */
    Prepare();
    a = OpenWindow(root);
    Goto(a, dir);
    chk[0].Window = a; chk[0].Expect = Close; chk[0].Tail = NULL;
    PullAndCheck(L"C", chk, 1);

    /* E: This PC is open elsewhere: the root window closes, This PC stays */
    Prepare();
    ref = OpenWindow(L"shell:MyComputerFolder");
    a = OpenWindow(root);
    chk[0].Window = a; chk[0].Expect = Close; chk[0].Tail = NULL;
    chk[1].Window = ref; chk[1].Expect = StayAsIs; chk[1].Tail = g_ThisPcTitle;
    PullAndCheck(L"E", chk, 2);

    /* F: a window on C:\Windows is open: the root window closes, it stays */
    Prepare();
    b = OpenWindow(cwin);
    a = OpenWindow(root);
    chk[0].Window = a; chk[0].Expect = Close; chk[0].Tail = NULL;
    chk[1].Window = b; chk[1].Expect = StayAsIs; chk[1].Tail = cname;
    PullAndCheck(L"F", chk, 2);

    /* G: This PC and C:\Windows are open: the root window closes */
    Prepare();
    ref = OpenWindow(L"shell:MyComputerFolder");
    b = OpenWindow(cwin);
    a = OpenWindow(root);
    chk[0].Window = a; chk[0].Expect = Close; chk[0].Tail = NULL;
    chk[1].Window = b; chk[1].Expect = StayAsIs; chk[1].Tail = cname;
    PullAndCheck(L"G", chk, 2);

    /* D1: tab 1 on the root, tab 2 (active) on C:\Windows, no This PC view: the window stays, tab 1 becomes This PC */
    Prepare();
    a = OpenWindow(root);
    NewTabOn(a, cwin);
    chk[0].Window = a; chk[0].Expect = StayAsIs; chk[0].Tail = cname;
    PullAndCheck(L"D1", chk, 1);
    SetForegroundWindow(a);
    Key(VK_TAB, TRUE);
    Pump(500);
    ok(TitleHas(a, g_ThisPcTitle), "case D1: the first tab did not become This PC\n");

    /* D2: tab 1 on C:\Windows, tab 2 (active) on the root, This PC open elsewhere: the tab is removed, the window stays */
    Prepare();
    ref = OpenWindow(L"shell:MyComputerFolder");
    c = OpenWindow(cwin);
    NewTabOn(c, root);
    chk[0].Window = c; chk[0].Expect = StayAsIs; chk[0].Tail = cname;
    chk[1].Window = ref; chk[1].Expect = StayAsIs; chk[1].Tail = g_ThisPcTitle;
    PullAndCheck(L"D2", chk, 2);
    SetForegroundWindow(c);
    Key(VK_TAB, TRUE);
    Pump(500);
    ok(TitleHas(c, cname), "case D2: the removed tab left a second tab behind\n");

    CloseAll();
}
