/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Live Start menu style switch: explorer survives and its handles stay flat
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>

#include <windows.h>

#define TWM_OPENSTARTMENU   (WM_USER + 260)
#define ADVANCED_KEY        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced"
#define POLICY_KEY          L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"
#define CYCLES              5
#define HANDLE_SLACK        16

enum { MODE_CLOSED, MODE_OPEN, MODE_POPUP, MODE_COUNT };

static const char *ModeName[MODE_COUNT] = { "closed", "open", "popup" };
static const DWORD Styles[] = { 0, 1, 7 };

static HWND g_hwndTray;
static DWORD g_Pid;
static HANDLE g_hProcess;

static LPCWSTR
StartClass(DWORD Style)
{
    switch (Style)
    {
        case 1:  return L"StartMenu3";
        case 7:  return L"BaseBar";
        default: return L"StartMenu2";
    }
}

static HWND
FindVisible(LPCWSTR Class)
{
    HWND hwnd = NULL;

    while ((hwnd = FindWindowExW(NULL, hwnd, Class, NULL)) != NULL)
    {
        if (IsWindowVisible(hwnd))
            return hwnd;
    }
    return NULL;
}

static HWND
WaitVisible(LPCWSTR Class, DWORD Timeout)
{
    DWORD Start = GetTickCount();
    HWND hwnd;

    while (!(hwnd = FindVisible(Class)))
    {
        if (GetTickCount() - Start > Timeout)
            return NULL;
        Sleep(50);
    }
    return hwnd;
}

static VOID
Key(WORD Vk, BOOL Shift)
{
    INPUT In[4] = { 0 };
    UINT n = 0;

    if (Shift)
    {
        In[n].type = INPUT_KEYBOARD;
        In[n++].ki.wVk = VK_SHIFT;
    }
    In[n].type = INPUT_KEYBOARD;
    In[n++].ki.wVk = Vk;
    In[n].type = INPUT_KEYBOARD;
    In[n].ki.wVk = Vk;
    In[n++].ki.dwFlags = KEYEVENTF_KEYUP;
    if (Shift)
    {
        In[n].type = INPUT_KEYBOARD;
        In[n].ki.wVk = VK_SHIFT;
        In[n++].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    SendInput(n, In, sizeof(INPUT));
    Sleep(150);
}

static BOOL
ExplorerAlive(VOID)
{
    HWND hwndTray = FindWindowW(L"Shell_TrayWnd", NULL);
    DWORD Pid = 0;

    if (hwndTray != g_hwndTray || !IsWindow(hwndTray))
        return FALSE;
    GetWindowThreadProcessId(hwndTray, &Pid);
    return Pid == g_Pid && WaitForSingleObject(g_hProcess, 0) == WAIT_TIMEOUT;
}

static VOID
SetStyle(DWORD Style)
{
    HKEY hKey;
    DWORD_PTR Result;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, ADVANCED_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, L"StartMenuStyle", 0, REG_DWORD, (const BYTE *)&Style, sizeof(Style));
        RegCloseKey(hKey);
    }
    /* What Settings sends after it writes a taskbar value */
    SendMessageTimeoutW(g_hwndTray, WM_SETTINGCHANGE, 0, (LPARAM)L"TraySettings",
                        SMTO_ABORTIFHUNG, 5000, &Result);
    Sleep(400);
}

/* Opens a popup menu inside the host's own message loop; FALSE when this host has none to open */
static BOOL
OpenPopup(DWORD Style, HWND hwndStart)
{
    /* The keys below go to the foreground window: the Start host, not this console */
    SetForegroundWindow(hwndStart);
    Sleep(150);
    if (GetForegroundWindow() != hwndStart)
        trace("style %lu: Start host %p is not the foreground window (%p)\n", Style, hwndStart, GetForegroundWindow());

    switch (Style)
    {
        case 1:
            /* Search box -> account (Shift+Tab), account -> power (Right), Enter: power menu */
            Key(VK_TAB, TRUE);
            Key(VK_RIGHT, FALSE);
            Key(VK_RETURN, FALSE);
            break;
        case 0:
            /* Keyboard context menu on the first item that has one */
            PostMessageW(hwndStart, WM_CONTEXTMENU, (WPARAM)hwndStart, MAKELPARAM(-1, -1));
            break;
        default:
            /* Classic band: context menu on the first item */
            Key(VK_DOWN, FALSE);
            Key(VK_APPS, FALSE);
            break;
    }
    return WaitVisible(L"#32768", 3000) != NULL;
}

/* One 0 -> 1 -> 7 -> 0 round in a mode; FALSE when explorer went away */
static BOOL
Cycle(int Mode, int Round)
{
    for (UINT i = 0; i < _countof(Styles); i++)
    {
        DWORD Style = Styles[i];
        DWORD Next = Styles[(i + 1) % _countof(Styles)];
        HWND hwndStart = NULL;
        int cEsc = 0;

        SetStyle(Style);
        if (Mode != MODE_CLOSED)
        {
            PostMessageW(g_hwndTray, TWM_OPENSTARTMENU, 0, 0);
            hwndStart = WaitVisible(StartClass(Style), 3000);
            ok(hwndStart != NULL, "%s round %d: style %lu Start did not open\n", ModeName[Mode], Round, Style);
            if (hwndStart && Mode == MODE_POPUP && !OpenPopup(Style, hwndStart))
            {
                skip("%s round %d: style %lu showed no popup\n", ModeName[Mode], Round, Style);
            }
        }

        /* The switch itself: arrives while Start (and its popup) is up */
        SetStyle(Next);
        if (!ExplorerAlive())
        {
            ok(FALSE, "%s round %d: explorer restarted switching %lu -> %lu\n", ModeName[Mode], Round, Style, Next);
            return FALSE;
        }
        /* Per step, so a growth points at the host that left it */
        trace("%s round %d: %lu -> %lu: GDI %lu USER %lu\n", ModeName[Mode], Round, Style, Next,
              GetGuiResources(g_hProcess, GR_GDIOBJECTS), GetGuiResources(g_hProcess, GR_USEROBJECTS));
        ok(FindVisible(L"#32768") == NULL, "%s round %d: a popup outlived the %lu host\n", ModeName[Mode], Round, Style);
        /* A popup left over would take the keys of the next step */
        while (FindVisible(L"#32768") && cEsc++ < 4)
            Key(VK_ESCAPE, FALSE);
        if (hwndStart)
            ok(!IsWindow(hwndStart) || !IsWindowVisible(hwndStart),
               "%s round %d: the %lu host window is still shown\n", ModeName[Mode], Round, Style);

        /* Leave nothing open for the next step */
        if (FindVisible(StartClass(Next)))
            PostMessageW(g_hwndTray, TWM_OPENSTARTMENU, 0, 0);
        Sleep(200);
    }
    return TRUE;
}

static BOOL
PolicySet(VOID)
{
    DWORD Value, cb = sizeof(Value);

    return RegGetValueW(HKEY_LOCAL_MACHINE, POLICY_KEY, L"StartMenuStyle", RRF_RT_REG_DWORD, NULL, &Value, &cb) == ERROR_SUCCESS ||
           (cb = sizeof(Value), RegGetValueW(HKEY_CURRENT_USER, POLICY_KEY, L"StartMenuStyle", RRF_RT_REG_DWORD, NULL, &Value, &cb) == ERROR_SUCCESS);
}

START_TEST(StartMenuSwitch)
{
    DWORD Saved = 0, cb = sizeof(Saved);
    BOOL bHadValue;
    DWORD Gdi[CYCLES], User[CYCLES];

    g_hwndTray = FindWindowW(L"Shell_TrayWnd", NULL);
    if (!g_hwndTray)
    {
        skip("No taskbar\n");
        return;
    }
    if (PolicySet())
    {
        skip("StartMenuStyle is set by policy\n");
        return;
    }
    GetWindowThreadProcessId(g_hwndTray, &g_Pid);
    g_hProcess = OpenProcess(PROCESS_QUERY_INFORMATION | SYNCHRONIZE, FALSE, g_Pid);
    ok(g_hProcess != NULL, "OpenProcess(explorer %lu) failed: %lu\n", g_Pid, GetLastError());
    if (!g_hProcess)
        return;

    bHadValue = RegGetValueW(HKEY_CURRENT_USER, ADVANCED_KEY, L"StartMenuStyle", RRF_RT_REG_DWORD,
                             NULL, &Saved, &cb) == ERROR_SUCCESS;

    for (int Mode = 0; Mode < MODE_COUNT; Mode++)
    {
        for (int Round = 0; Round < CYCLES; Round++)
        {
            if (!Cycle(Mode, Round))
                goto Done;
            Gdi[Round] = GetGuiResources(g_hProcess, GR_GDIOBJECTS);
            User[Round] = GetGuiResources(g_hProcess, GR_USEROBJECTS);
            trace("%s round %d: explorer GDI %lu USER %lu\n", ModeName[Mode], Round, Gdi[Round], User[Round]);
        }
        /* Round 0 warms caches (fonts, icons); later rounds must not grow */
        ok(Gdi[CYCLES - 1] <= Gdi[1] + HANDLE_SLACK, "%s: GDI grew %lu -> %lu\n", ModeName[Mode], Gdi[1], Gdi[CYCLES - 1]);
        ok(User[CYCLES - 1] <= User[1] + HANDLE_SLACK, "%s: USER grew %lu -> %lu\n", ModeName[Mode], User[1], User[CYCLES - 1]);
    }

Done:
    if (bHadValue)
    {
        SetStyle(Saved);
    }
    else
    {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, ADVANCED_KEY, L"StartMenuStyle");
        SetStyle(0);
        RegDeleteKeyValueW(HKEY_CURRENT_USER, ADVANCED_KEY, L"StartMenuStyle");
    }
    ok(ExplorerAlive(), "explorer is gone at the end\n");
    CloseHandle(g_hProcess);
}
