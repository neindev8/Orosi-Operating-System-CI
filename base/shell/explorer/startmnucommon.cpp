/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Pieces every Start menu host shares: the usage recorder behind the
 *              recent-apps lists and the power commands
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <powrprof.h>
#include "startmnucommon.h"

/* ---- usage recorder: last-used times keyed by path, read by the recent lists ---- */

BOOL
StartMenuUsage_NormalizePath(LPCWSTR pszPath, CStringW &Path)
{
    WCHAR szExpanded[MAX_PATH], szFull[MAX_PATH];
    LPCWSTR pszExpanded = pszPath;

    if (!pszPath || !*pszPath)
        return FALSE;

    DWORD cch = ExpandEnvironmentStringsW(pszPath, szExpanded, _countof(szExpanded));
    if (cch && cch <= _countof(szExpanded))
        pszExpanded = szExpanded;

    cch = GetFullPathNameW(pszExpanded, _countof(szFull), szFull, NULL);
    if (cch && cch < _countof(szFull))
        Path = szFull;
    else
        Path = pszExpanded;

    return !Path.IsEmpty();
}

ULONGLONG
StartMenuUsage_GetLastUsed(LPCWSTR pszKey, LPCWSTR pszPath)
{
    ULONGLONG Time = 0;
    DWORD cbData = sizeof(Time), dwType = 0;

    if (SHGetValueW(HKEY_CURRENT_USER, pszKey, pszPath,
                    &dwType, &Time, &cbData) != ERROR_SUCCESS ||
        dwType != REG_QWORD || cbData != sizeof(Time))
    {
        return 0;
    }
    return Time;
}

VOID
StartMenuUsage_SetLastUsed(LPCWSTR pszKey, LPCWSTR pszPath)
{
    FILETIME ft;
    ULARGE_INTEGER Time;

    GetSystemTimeAsFileTime(&ft);
    Time.LowPart = ft.dwLowDateTime;
    Time.HighPart = ft.dwHighDateTime;
    SHSetValueW(HKEY_CURRENT_USER, pszKey, pszPath,
                REG_QWORD, &Time.QuadPart, sizeof(Time.QuadPart));
}

VOID StartMenuUsage_RecordWindow(IN HWND hWnd)
{
    DWORD dwProcessId;
    WCHAR szPath[MAX_PATH];
    DWORD cchPath = _countof(szPath);

    if (!hWnd || !GetWindowThreadProcessId(hWnd, &dwProcessId))
        return;

    HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, dwProcessId);
    if (!hProcess)
        hProcess = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, dwProcessId);
    if (!hProcess)
        return;

    szPath[0] = 0;
    if (QueryFullProcessImageNameW(hProcess, 0, szPath, &cchPath))
    {
        CStringW Path;
        if (StartMenuUsage_NormalizePath(szPath, Path))
            StartMenuUsage_SetLastUsed(SM2_RECENT_EXE_KEY, Path);
    }
    CloseHandle(hProcess);
}

/* ---- power commands: shutdown, restart, log off, lock, sleep, hibernate ---- */

static DWORD
SM2ExitWindows(UINT uFlags)
{
    HANDLE hToken;
    TOKEN_PRIVILEGES tp;
    TOKEN_PRIVILEGES PreviousState;
    DWORD cbPreviousState = sizeof(PreviousState);
    DWORD dwError;

    if (uFlags == EWX_LOGOFF)
        return ExitWindowsEx(uFlags, SHTDN_REASON_MAJOR_OTHER) ? ERROR_SUCCESS : GetLastError();

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken))
        return GetLastError();

    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid))
    {
        dwError = GetLastError();
        CloseHandle(hToken);
        return dwError;
    }

    /* A successful return can still mean that the token lacks the privilege. */
    if (!AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(PreviousState), &PreviousState, &cbPreviousState))
    {
        dwError = GetLastError();
        CloseHandle(hToken);
        return dwError;
    }
    dwError = GetLastError();
    if (dwError != ERROR_SUCCESS)
    {
        CloseHandle(hToken);
        return dwError;
    }

    /* Let Winlogon end the session normally, including application vetoes. */
    dwError = ExitWindowsEx(uFlags, SHTDN_REASON_MAJOR_OTHER) ? ERROR_SUCCESS : GetLastError();

    /* Explorer survives a cancelled shutdown: restore its original privileges. */
    if (!AdjustTokenPrivileges(hToken, FALSE, &PreviousState, 0, NULL, NULL) &&
        dwError == ERROR_SUCCESS)
    {
        dwError = GetLastError();
    }

    CloseHandle(hToken);
    return dwError;
}

static DWORD WINAPI
SM2SuspendThread(LPVOID lpParameter)
{
    HANDLE hToken;
    TOKEN_PRIVILEGES tp;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken))
    {
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid))
            AdjustTokenPrivileges(hToken, FALSE, &tp, 0, NULL, NULL);
        CloseHandle(hToken);
    }

    SetSuspendState(lpParameter != NULL, FALSE, FALSE);
    return 0;
}

static BOOL
SM2IsModernStandby()
{
    SYSTEM_POWER_CAPABILITIES Capabilities;

    return GetPwrCapabilities(&Capabilities) && Capabilities.AoAc;
}

BOOL StartMenuPower_IsCommandAllowed(IN INT nCmd)
{
    if (nCmd == SM2F_SLEEP)
        return IsPwrSuspendAllowed() || SM2IsModernStandby();
    if (nCmd == SM2F_HIBERNATE)
        return IsPwrHibernateAllowed();
    return TRUE;
}

static DWORD
SM2Suspend(BOOL bHibernate)
{
    HANDLE hThread;

    if (!bHibernate && SM2IsModernStandby())
    {
        DefWindowProcW(GetDesktopWindow(), WM_SYSCOMMAND, SC_MONITORPOWER, 2);
        return ERROR_SUCCESS;
    }

    hThread = CreateThread(NULL, 0, SM2SuspendThread, bHibernate ? (LPVOID)1 : NULL, 0, NULL);
    if (hThread == NULL)
        return GetLastError();

    CloseHandle(hThread);
    return ERROR_SUCCESS;
}

VOID
StartMenuPower_DoCommand(HWND hwndOwner, int nCmd)
{
    static BOOL bInProgress = FALSE;
    DWORD dwError = ERROR_SUCCESS;
    UINT nAction;

    /* ExitWindowsEx can pump messages while the shutdown request is pending. */
    if (bInProgress)
        return;

    switch (nCmd)
    {
        case SM2F_SHUTDOWN:
            nAction = IDS_SM2_SHUTDOWN;
            break;
        case SM2F_RESTART:
            nAction = IDS_SM2_RESTART;
            break;
        case SM2F_LOGOFF:
            nAction = IDS_SM2_LOGOFF;
            break;
        case SM2F_LOCK:
            nAction = IDS_SM2_LOCK;
            break;
        case SM2F_SLEEP:
            nAction = IDS_SM2_SLEEP;
            break;
        case SM2F_HIBERNATE:
            nAction = IDS_SM2_HIBERNATE;
            break;
        default:
            return;
    }

    bInProgress = TRUE;
    switch (nCmd)
    {
        case SM2F_SHUTDOWN:
        case SM2F_RESTART:
            if (SHRestricted(REST_NOCLOSE))
                dwError = ERROR_ACCESS_DISABLED_BY_POLICY;
            else
                dwError = SM2ExitWindows(nCmd == SM2F_RESTART ? EWX_REBOOT : EWX_POWEROFF);
            break;
        case SM2F_LOGOFF:
            dwError = SM2ExitWindows(EWX_LOGOFF);
            break;
        case SM2F_LOCK:
            if (!LockWorkStation())
                dwError = GetLastError();
            break;
        case SM2F_SLEEP:
            dwError = SM2Suspend(FALSE);
            break;
        case SM2F_HIBERNATE:
            dwError = SM2Suspend(TRUE);
            break;
    }

    if (dwError != ERROR_SUCCESS && dwError != ERROR_CANCELLED)
    {
        WCHAR szError[512];
        if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, dwError, 0, szError, _countof(szError), NULL))
            StringCchPrintfW(szError, _countof(szError), SM2Str(IDS_SM2_ERROR), dwError);
        ::MessageBoxW(hwndOwner, szError, SM2Str(nAction), MB_OK | MB_ICONERROR);
    }
    bInProgress = FALSE;
}

/* ---- Shell context menus --------------------------------------------------------- */

LRESULT StartMenuShellMenu_HandleMessage(IN IContextMenu2 *pMenu2, IN IContextMenu3 *pMenu3,
                                         IN UINT uMsg, IN WPARAM wParam, IN LPARAM lParam, OUT BOOL &bHandled)
{
    if (pMenu3)
    {
        LRESULT lResult = 0;
        HRESULT hr = pMenu3->HandleMenuMsg2(uMsg, wParam, lParam, &lResult);
        bHandled = SUCCEEDED(hr);
        return lResult;
    }
    if (pMenu2)
    {
        HRESULT hr = pMenu2->HandleMenuMsg(uMsg, wParam, lParam);
        bHandled = SUCCEEDED(hr);
        return 0;
    }
    bHandled = FALSE;
    return 0;
}

/* Every Start style centres its menu on the Start button of a horizontal taskbar and
   keeps it cxMargin inside the work area of that button's monitor; returns the menu's left edge */
int StartMenu_AnchorX(IN const RECT *prcStartBtn, IN int cxMenu, IN int cxMargin)
{
    MONITORINFO mi = { sizeof(mi) };
    int x = (prcStartBtn->left + prcStartBtn->right - cxMenu) / 2;

    if (!GetMonitorInfoW(MonitorFromRect(prcStartBtn, MONITOR_DEFAULTTONEAREST), &mi))
        return x;
    if (x + cxMenu > mi.rcWork.right - cxMargin)
        x = mi.rcWork.right - cxMargin - cxMenu;
    if (x < mi.rcWork.left + cxMargin)
        x = mi.rcWork.left + cxMargin;
    return x;
}
