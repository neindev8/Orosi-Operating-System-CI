/*
 * ReactOS Explorer
 *
 * Copyright 2013 - Edijs Kolesnikovics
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

TaskbarSettings g_TaskbarSettings;

/* Set while Save broadcasts "TraySettings", so the tray window does not re-apply its own write */
static BOOL s_bBroadcasting = FALSE;

BOOL TaskbarSettings::IsBroadcasting()
{
    return s_bBroadcasting;
}

BOOL TaskbarSettings::Save()
{
    SHSetValueW(hkExplorer, NULL, L"EnableAutoTray", REG_DWORD, &bHideInactiveIcons, sizeof(bHideInactiveIcons));
    SHSetValueW(hkExplorer, L"Advanced", L"PreferDateOverWeekday", REG_DWORD, &bPreferDate, sizeof(bPreferDate));
    SHSetValueW(hkExplorer, L"Advanced", L"ShowSeconds", REG_DWORD, &bShowSeconds, sizeof(bShowSeconds));
    SHSetValueW(hkExplorer, L"Advanced", L"TaskbarGlomming", REG_DWORD, &bGroupButtons, sizeof(bGroupButtons));
    SHSetValueW(hkExplorer, L"Advanced", L"TaskbarGlomLevel", REG_DWORD, &dwTaskbarGlomLevel, sizeof(dwTaskbarGlomLevel));
    BOOL bAllowSizeMove = !bLock;
    SHSetValueW(hkExplorer, L"Advanced", L"TaskbarSizeMove", REG_DWORD, &bAllowSizeMove, sizeof(bAllowSizeMove));
    sr.cbSize = sizeof(sr);
    SHSetValueW(hkExplorer, L"Advanced", L"TaskbarSmallIcons", REG_DWORD, &bSmallIcons, sizeof(bSmallIcons));
    DWORD dwCompact = eCompactTrayIcons;
    SHSetValueW(hkExplorer, L"Advanced", L"CompactTrayIcons", REG_DWORD, &dwCompact, sizeof(dwCompact));
    SHSetValueW(hkExplorer, L"Advanced", L"TaskbarSd", REG_DWORD, &bShowDesktopButton, sizeof(bShowDesktopButton));
    SHSetValueW(hkExplorer, L"Advanced", L"MMTaskbarEnabled", REG_DWORD, &bMMTaskbarEnabled, sizeof(bMMTaskbarEnabled));
    DWORD dwMMMode = uMMTaskbarMode;
    SHSetValueW(hkExplorer, L"Advanced", L"MMTaskbarMode", REG_DWORD, &dwMMMode, sizeof(dwMMMode));
    SHSetValueW(hkExplorer, L"StuckRects2", L"Settings", REG_BINARY, &sr, sizeof(sr));

    /* Windows 10 keeps the same blob, 8 bytes longer, under StuckRects3 */
    {
        TW_STUCKRECTS3 sr3;

        ZeroMemory(&sr3, sizeof(sr3));
        CopyMemory(&sr3, &sr, sizeof(sr));
        sr3.cbSize = sizeof(sr3);
        SHSetValueW(hkExplorer, L"StuckRects3", L"Settings", REG_BINARY, &sr3, sizeof(sr3));
    }

    /* TODO: AutoHide writes something to HKEY_CURRENT_USER\Software\Microsoft\Internet Explorer\Desktop\Components\0 figure out what and why */

    /* Let the Settings app and other readers refresh, as Windows does; the tray
     * window itself receives this too and must not re-apply its own write */
    if (!s_bBroadcasting)
    {
        s_bBroadcasting = TRUE;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"TraySettings",
                            SMTO_ABORTIFHUNG, 1000, NULL);
        s_bBroadcasting = FALSE;
    }
    return TRUE;
}

BOOL TaskbarSettings::Load()
{
    DWORD dwRet, cbSize, dwValue = NULL;

    cbSize = sizeof(dwValue);
    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"TaskbarSizeMove", NULL, &dwValue, &cbSize);
    bLock = (dwRet == ERROR_SUCCESS) ? (dwValue == 0) : TRUE;

    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"PreferDateOverWeekday", NULL, &dwValue, &cbSize);
    bPreferDate = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : FALSE; /* This is opt-in setting */

    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"ShowSeconds", NULL, &dwValue, &cbSize);
    bShowSeconds = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : FALSE;

    cbSize = sizeof(dwValue);
    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"TaskbarGlomLevel", NULL, &dwValue, &cbSize);
    if (dwRet == ERROR_SUCCESS && dwValue <= TASKBAR_GLOM_NEVER)
    {
        dwTaskbarGlomLevel = dwValue;
        bGroupButtons = (dwTaskbarGlomLevel != TASKBAR_GLOM_NEVER);
    }
    else
    {
        cbSize = sizeof(dwValue);
        dwRet = SHGetValueW(hkExplorer, L"Advanced", L"TaskbarGlomming", NULL, &dwValue, &cbSize);
        bGroupButtons = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : TRUE;
        dwTaskbarGlomLevel = bGroupButtons ? TASKBAR_GLOM_ALWAYS : TASKBAR_GLOM_NEVER;
    }

    cbSize = sizeof(dwValue);
    dwRet = SHGetValueW(hkExplorer, NULL, L"EnableAutoTray", NULL, &dwValue, &cbSize);
    bHideInactiveIcons = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : TRUE;

    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"TaskbarSmallIcons", NULL, &dwValue, &cbSize);
    bSmallIcons = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : TRUE;

    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"CompactTrayIcons", NULL, &dwValue, &cbSize);
    if (dwRet == ERROR_SUCCESS && dwValue <= TIM_Max)
        eCompactTrayIcons = static_cast<TrayIconsMode>(dwValue);
    else
        eCompactTrayIcons = TIM_Default;

    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"TaskbarSd", NULL, &dwValue, &cbSize);
    bShowDesktopButton = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : TRUE;

    BOOL bRepaired = FALSE;
    cbSize = sizeof(dwValue);
    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"MMTaskbarEnabled", NULL, &dwValue, &cbSize);
    bMMTaskbarEnabled = (dwRet == ERROR_SUCCESS) ? (dwValue != 0) : FALSE;

    cbSize = sizeof(dwValue);
    dwRet = SHGetValueW(hkExplorer, L"Advanced", L"MMTaskbarMode", NULL, &dwValue, &cbSize);
    uMMTaskbarMode = (dwRet == ERROR_SUCCESS && dwValue <= 2) ? dwValue : 0;

    /* Start menu host: the policy twin wins over the user value;
       only the styles that exist are accepted, anything else is the Orosi menu */
    dwStartMenuStyle = 0;
    cbSize = sizeof(dwValue);
    dwRet = SHGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer",
                        L"StartMenuStyle", NULL, &dwValue, &cbSize);
    if (dwRet != ERROR_SUCCESS)
    {
        cbSize = sizeof(dwValue);
        dwRet = SHGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer",
                            L"StartMenuStyle", NULL, &dwValue, &cbSize);
    }
    if (dwRet != ERROR_SUCCESS)
    {
        cbSize = sizeof(dwValue);
        dwRet = SHGetValueW(hkExplorer, L"Advanced", L"StartMenuStyle", NULL, &dwValue, &cbSize);
    }
    if (dwRet == ERROR_SUCCESS && (dwValue == 0 || dwValue == 1 || dwValue == 7))
        dwStartMenuStyle = dwValue;

    /* A profile written by Windows 10 has StuckRects3; ours has both */
    {
        TW_STUCKRECTS3 sr3;

        cbSize = sizeof(sr3);
        dwRet = SHGetValueW(hkExplorer, L"StuckRects3", L"Settings", NULL, &sr3, &cbSize);
        if (dwRet == ERROR_SUCCESS && sr3.cbSize == sizeof(sr3) && cbSize == sizeof(sr3))
        {
            CopyMemory(&sr, &sr3, sizeof(sr));
            sr.cbSize = sizeof(sr);
            cbSize = sizeof(sr);
        }
        else
        {
            cbSize = sizeof(sr);
            dwRet = SHGetValueW(hkExplorer, L"StuckRects2", L"Settings", NULL, &sr, &cbSize);
        }
    }

    /* Make sure we have correct values here */
    if (dwRet != ERROR_SUCCESS || sr.cbSize != sizeof(sr) || cbSize != sizeof(sr))
    {
        sr.Position = ABE_BOTTOM;
        sr.AutoHide = FALSE;
        sr.AlwaysOnTop = TRUE;
        sr.SmSmallIcons = FALSE;
        sr.HideClock = FALSE;
        sr.Rect.left = sr.Rect.top = 0;
        sr.Rect.bottom = sr.Rect.right = 1;
        sr.Size.cx = sr.Size.cy = 0;
        bRepaired = TRUE;
    }
    else
    {
        if (sr.Position > ABE_BOTTOM)
        {
            sr.Position = ABE_BOTTOM;
            bRepaired = TRUE;
        }
    }

    sr.cbSize = sizeof(sr);

    if (bRepaired)
        Save();

    return TRUE;
}

/* EOF */
