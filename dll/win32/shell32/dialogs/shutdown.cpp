/*
 * PROJECT:     Orosi shell32.dll
 * LICENSE:     GPL-2.0-or-later (see COPYING in the top level directory)
 * PURPOSE:     Shut Down Windows dialog: shutdown-option gating and saved state.
 * COPYRIGHT:   Origin: ReactOS msgina/shutdown.c - Lee Schroeder (spaceseel at gmail dot com),
 *                      Hermes Belusca-Maito (hermes.belusca@sfr.fr),
 *                      Arnav Bhatt (arnavbhatt288 at gmail dot com),
 *                      Ahmed ARIF <arif.ing@outlook.com>.
 *              Copyright 2026 Leeway Open Software
 *
 * On Vista+ the desktop "Shut Down Windows" dialog (Alt+F4) lives in shell32,
 * not in the logon UI. The option-gating and saved-selection logic here is the
 * portable half of the old msgina implementation; the power-capability probe
 * and the privilege test use shell32's own helpers (IsPwr*Allowed /
 * SHTestTokenPrivilegeW) instead of the native power/token calls.
 */

#include "precomp.h"

#include "shutdown.h"
#include "shelldpi.h"
#include <powrprof.h>

EXTERN_C BOOL WINAPI SHTestTokenPrivilegeW(_In_opt_ HANDLE hToken, _In_ LPCWSTR lpName);

static LONG
ReadPolicyDword(
    _In_ HKEY hRoot,
    _In_ PCWSTR pPolicyKey,
    _In_ PCWSTR ValueName,
    _Out_ PDWORD pValue)
{
    HKEY hKey;
    DWORD dwValue, dwType, dwSize = sizeof(dwValue);
    LONG rc;

    rc = RegOpenKeyExW(hRoot, pPolicyKey, 0, KEY_QUERY_VALUE, &hKey);
    if (rc != ERROR_SUCCESS)
        return rc;

    rc = RegQueryValueExW(hKey, ValueName, NULL, &dwType, (LPBYTE)&dwValue, &dwSize);
    RegCloseKey(hKey);

    if (rc == ERROR_SUCCESS && dwType == REG_DWORD)
    {
        *pValue = dwValue;
        return ERROR_SUCCESS;
    }
    return ERROR_NOT_FOUND;
}

/* HKEY_LOCAL_MACHINE policies trump HKEY_CURRENT_USER ones (as in Windows). */
LONG
ShellGetPolicyDWORD(
    _In_ PCWSTR pPolicyKey,
    _In_ PCWSTR ValueName,
    _Out_ PDWORD pValue)
{
    *pValue = 0;

    if (ReadPolicyDword(HKEY_LOCAL_MACHINE, pPolicyKey, ValueName, pValue) == ERROR_SUCCESS)
        return ERROR_SUCCESS;

    return ReadPolicyDword(HKEY_CURRENT_USER, pPolicyKey, ValueName, pValue);
}

DWORD
ShellGetAllowedShutdownOptions(VOID)
{
    DWORD Options = 0;
    DWORD dwPolicyValue = 0;

    /* Log off, unless the Explorer policy forbids it. */
    ShellGetPolicyDWORD(L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer",
                        L"NoLogoff", &dwPolicyValue);
    if (dwPolicyValue == 0)
        Options |= SHELL_SHUTDOWN_LOGOFF;

    /* Shutdown/restart (and the power options) need the shutdown privilege. */
    if (!SHTestTokenPrivilegeW(NULL, SE_SHUTDOWN_NAME))
        return Options;

    /* NoClose removes shut down / restart / sleep / hibernate (log off may remain). */
    dwPolicyValue = 0;
    ShellGetPolicyDWORD(L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer",
                        L"NoClose", &dwPolicyValue);
    if (dwPolicyValue != 0)
        return Options;

    Options |= SHELL_SHUTDOWN_POWER_OFF | SHELL_SHUTDOWN_REBOOT;

    if (IsPwrSuspendAllowed())
        Options |= SHELL_SHUTDOWN_SLEEP;
    if (IsPwrHibernateAllowed())
        Options |= SHELL_SHUTDOWN_HIBERNATE;

    return Options;
}

/* --- The classic "Shut Down Windows" dialog (on Vista+ it lives in shell32). --- */

struct SHUTDOWN_DLG_CTX
{
    DWORD Options;
    DWORD Selected;
    HBITMAP hBanner;    /* The Orosi wordmark, a 32 bit premultiplied DIB section. */
    SIZE BannerSize;
};

/* The banner above the prompt: the wordmark variant that fits the dialog's DPI. */
static VOID
ShutdownLoadBanner(HWND hDlg, SHUTDOWN_DLG_CTX *Ctx)
{
    HWND hBanner = GetDlgItem(hDlg, IDC_SHUTDOWN_BANNER);
    UINT Id = SHELL_WordmarkIdForDpi(SHELL_GetDpi(hDlg));
    BITMAP bm;
    RECT rcBanner, rcClient;
    POINT pt;

    if (!hBanner)
        return;
    Ctx->hBanner = (HBITMAP)LoadImageW(shell32_hInstance, MAKEINTRESOURCEW(Id), IMAGE_BITMAP, 0, 0,
                                       LR_CREATEDIBSECTION);
    if (!Ctx->hBanner || !GetObjectW(Ctx->hBanner, sizeof(bm), &bm))
    {
        ShowWindow(hBanner, SW_HIDE);
        return;
    }
    Ctx->BannerSize.cx = bm.bmWidth;
    Ctx->BannerSize.cy = bm.bmHeight;

    /* Centre the picture at its natural size: the slot in the template only fixes its top. */
    GetWindowRect(hBanner, &rcBanner);
    pt.x = rcBanner.left;
    pt.y = rcBanner.top;
    ScreenToClient(hDlg, &pt);
    GetClientRect(hDlg, &rcClient);
    SetWindowPos(hBanner, NULL, (rcClient.right - bm.bmWidth) / 2, pt.y, bm.bmWidth, bm.bmHeight,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

static VOID
ShutdownDrawBanner(const DRAWITEMSTRUCT *pDraw, const SHUTDOWN_DLG_CTX *Ctx)
{
    HDC hdcMem;
    HGDIOBJ hOld;
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};

    /* The dialog paints its own face first (it has no transparent controls), then the wordmark blends in. */
    FillRect(pDraw->hDC, &pDraw->rcItem, GetSysColorBrush(COLOR_3DFACE));
    if (!Ctx || !Ctx->hBanner)
        return;
    hdcMem = CreateCompatibleDC(pDraw->hDC);
    if (!hdcMem)
        return;
    hOld = SelectObject(hdcMem, Ctx->hBanner);
    GdiAlphaBlend(pDraw->hDC, pDraw->rcItem.left, pDraw->rcItem.top,
                  min(Ctx->BannerSize.cx, pDraw->rcItem.right - pDraw->rcItem.left),
                  min(Ctx->BannerSize.cy, pDraw->rcItem.bottom - pDraw->rcItem.top),
                  hdcMem, 0, 0,
                  min(Ctx->BannerSize.cx, pDraw->rcItem.right - pDraw->rcItem.left),
                  min(Ctx->BannerSize.cy, pDraw->rcItem.bottom - pDraw->rcItem.top), bf);
    SelectObject(hdcMem, hOld);
    DeleteDC(hdcMem);
}

static UINT
ShutdownChoiceDescription(DWORD Code)
{
    switch (Code)
    {
        case SHELL_SHUTDOWN_LOGOFF:    return IDS_SHUTDOWN_LOGOFF_DESC;
        case SHELL_SHUTDOWN_POWER_OFF: return IDS_SHUTDOWN_POWEROFF_DESC;
        case SHELL_SHUTDOWN_REBOOT:    return IDS_SHUTDOWN_REBOOT_DESC;
        case SHELL_SHUTDOWN_SLEEP:     return IDS_SHUTDOWN_SLEEP_DESC;
        case SHELL_SHUTDOWN_HIBERNATE: return IDS_SHUTDOWN_HIBERNATE_DESC;
    }
    return 0;
}

static VOID
ShutdownShowDescription(HWND hDlg)
{
    HWND hCombo = GetDlgItem(hDlg, IDC_SHUTDOWN_ACTION);
    WCHAR szText[256] = L"";
    int iSel = (int)SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
    UINT Id = (iSel == CB_ERR) ? 0 :
        ShutdownChoiceDescription((DWORD)SendMessageW(hCombo, CB_GETITEMDATA, iSel, 0));

    if (Id != 0)
        LoadStringW(shell32_hInstance, Id, szText, _countof(szText));
    SetDlgItemTextW(hDlg, IDC_SHUTDOWN_DESC, szText);
}

static VOID
ShutdownShowHelp(HWND hDlg)
{
    HWND hCombo = GetDlgItem(hDlg, IDC_SHUTDOWN_ACTION);
    WCHAR szText[2048], szLine[320], szTitle[64];
    int i, Count = (int)SendMessageW(hCombo, CB_GETCOUNT, 0, 0);

    szText[0] = UNICODE_NULL;
    LoadStringW(shell32_hInstance, IDS_SHUTDOWN_HELP_INTRO, szText, _countof(szText));
    for (i = 0; i < Count; i++)
    {
        WCHAR szName[128] = L"";
        UINT Id = ShutdownChoiceDescription((DWORD)SendMessageW(hCombo, CB_GETITEMDATA, i, 0));
        WCHAR szDesc[256] = L"";

        SendMessageW(hCombo, CB_GETLBTEXT, i, (LPARAM)szName);
        if (Id != 0)
            LoadStringW(shell32_hInstance, Id, szDesc, _countof(szDesc));
        StringCchPrintfW(szLine, _countof(szLine), L"\n\n%s\n%s", szName, szDesc);
        StringCchCatW(szText, _countof(szText), szLine);
    }
    LoadStringW(shell32_hInstance, IDS_SHUTDOWN_HELP_TITLE, szTitle, _countof(szTitle));
    MessageBoxW(hDlg, szText, szTitle, MB_OK | MB_ICONINFORMATION);
}

static VOID
ShutdownAddChoice(HWND hCombo, UINT StringId, DWORD Code, const SHUTDOWN_DLG_CTX *Ctx)
{
    WCHAR szText[128];
    int iIndex;

    if (!(Ctx->Options & Code))
        return;
    if (!LoadStringW(shell32_hInstance, StringId, szText, _countof(szText)))
        return;

    iIndex = (int)SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)szText);
    if (iIndex < 0)
        return;
    SendMessageW(hCombo, CB_SETITEMDATA, iIndex, (LPARAM)Code);
    if (Code == Ctx->Selected)
        SendMessageW(hCombo, CB_SETCURSEL, iIndex, 0);
}

static INT_PTR CALLBACK
ShutdownDlgProc(HWND hDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    SHUTDOWN_DLG_CTX *Ctx;
    HWND hCombo;

    switch (uMsg)
    {
        case WM_INITDIALOG:
            Ctx = (SHUTDOWN_DLG_CTX *)lParam;
            SetWindowLongPtrW(hDlg, DWLP_USER, (LONG_PTR)Ctx);
            ShutdownLoadBanner(hDlg, Ctx);
            hCombo = GetDlgItem(hDlg, IDC_SHUTDOWN_ACTION);
            /* Windows order: Sign out, Sleep, Hibernate, Shut down, Restart (Switch user is not offered). */
            ShutdownAddChoice(hCombo, IDS_SHUTDOWN_LOGOFF, SHELL_SHUTDOWN_LOGOFF, Ctx);
            ShutdownAddChoice(hCombo, IDS_SHUTDOWN_SLEEP, SHELL_SHUTDOWN_SLEEP, Ctx);
            ShutdownAddChoice(hCombo, IDS_SHUTDOWN_HIBERNATE, SHELL_SHUTDOWN_HIBERNATE, Ctx);
            ShutdownAddChoice(hCombo, IDS_SHUTDOWN_POWEROFF, SHELL_SHUTDOWN_POWER_OFF, Ctx);
            ShutdownAddChoice(hCombo, IDS_SHUTDOWN_REBOOT, SHELL_SHUTDOWN_REBOOT, Ctx);
            if (SendMessageW(hCombo, CB_GETCURSEL, 0, 0) == CB_ERR)
                SendMessageW(hCombo, CB_SETCURSEL, 0, 0);
            ShutdownShowDescription(hDlg);
            /* The desktop posts its Alt+F4 to the tray thread, which then owns this dialog while the
               desktop thread still has the foreground; take it so the keyboard (Esc, Enter) reaches us. */
            SetForegroundWindow(hDlg);
            return TRUE;

        case WM_DRAWITEM:
            if (wParam == IDC_SHUTDOWN_BANNER)
            {
                ShutdownDrawBanner((const DRAWITEMSTRUCT *)lParam,
                                   (const SHUTDOWN_DLG_CTX *)GetWindowLongPtrW(hDlg, DWLP_USER));
                return TRUE;
            }
            break;

        case WM_DESTROY:
            Ctx = (SHUTDOWN_DLG_CTX *)GetWindowLongPtrW(hDlg, DWLP_USER);
            if (Ctx && Ctx->hBanner)
            {
                DeleteObject(Ctx->hBanner);
                Ctx->hBanner = NULL;
            }
            break;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDOK:
                {
                    int iSel;
                    Ctx = (SHUTDOWN_DLG_CTX *)GetWindowLongPtrW(hDlg, DWLP_USER);
                    hCombo = GetDlgItem(hDlg, IDC_SHUTDOWN_ACTION);
                    iSel = (int)SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
                    Ctx->Selected = (iSel == CB_ERR) ? 0 :
                        (DWORD)SendMessageW(hCombo, CB_GETITEMDATA, iSel, 0);
                    EndDialog(hDlg, IDOK);
                    return TRUE;
                }
                case IDCANCEL:
                    EndDialog(hDlg, IDCANCEL);
                    return TRUE;
                case IDHELP:
                    ShutdownShowHelp(hDlg);
                    return TRUE;
                case IDC_SHUTDOWN_ACTION:
                    if (HIWORD(wParam) == CBN_SELCHANGE)
                        ShutdownShowDescription(hDlg);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

DWORD
ShellShutdownWindowsDialog(HWND hWndOwner, DWORD dwExcludeOptions)
{
    SHUTDOWN_DLG_CTX Ctx;

    /* Windows 11 opens on Shut down every time and keeps no choice (win11-shutdown-dialog.md). */
    RtlZeroMemory(&Ctx, sizeof(Ctx));
    Ctx.Options = ShellGetAllowedShutdownOptions() & ~dwExcludeOptions;
    Ctx.Selected = SHELL_SHUTDOWN_POWER_OFF;
    if (Ctx.Options == 0)
        return 0;

    if (DialogBoxParamW(shell32_hInstance, MAKEINTRESOURCEW(IDD_SHUTDOWN),
                        hWndOwner, ShutdownDlgProc, (LPARAM)&Ctx) != IDOK)
        return 0;

    return Ctx.Selected;
}
