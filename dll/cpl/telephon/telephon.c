/*
 *
 * PROJECT:         ReactOS Software Control Panel
 * FILE:            dll/cpl/telephon/telephon.c
 * PURPOSE:         ReactOS Software Control Panel
 * PROGRAMMER:      Dmitry Chapyshev (dmitry@reactos.org)
 * UPDATE HISTORY:
 *    10-19-2007  Created
 */

#define WIN32_NO_STATUS
#include <stdarg.h>
#include <stdlib.h>
#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <cpl.h>

#include "resource.h"

typedef LONG (CALLBACK* LPINTERNALCONFIG)(HWND, UINT, LPARAM, LPARAM);

static HINSTANCE hApplet;

static void
ShowUnavailable(HWND hwndCPl)
{
    WCHAR szTitle[128];
    WCHAR szText[256];

    if (!LoadStringW(hApplet, IDS_CPLSYSTEMNAME, szTitle, _countof(szTitle)) ||
        !LoadStringW(hApplet, IDS_NOTAVAILABLE, szText, _countof(szText)))
        return;

    MessageBoxW(hwndCPl, szText, szTitle, MB_OK | MB_ICONINFORMATION);
}

/* Control Panel Callback */
LONG CALLBACK
CPlApplet(HWND hwndCPl, UINT uMsg, LPARAM lParam1, LPARAM lParam2)
{
    LPINTERNALCONFIG lpInternalConfig;
    HINSTANCE hTapi32;
    CPLINFO *CPlInfo;

    switch (uMsg)
    {
        case CPL_INIT:
            return TRUE;

        case CPL_GETCOUNT:
            return 1;

        case CPL_INQUIRE:
            CPlInfo = (CPLINFO*)lParam2;
            CPlInfo->lData = 0;
            CPlInfo->idIcon = IDI_CPLSYSTEM;
            CPlInfo->idName = IDS_CPLSYSTEMNAME;
            CPlInfo->idInfo = IDS_CPLSYSTEMDESCRIPTION;
            break;

        case CPL_DBLCLK:
        {
            hTapi32 = LoadLibraryW(L"tapi32.dll");
            lpInternalConfig = hTapi32 ? (LPINTERNALCONFIG) GetProcAddress(hTapi32, "internalConfig") : NULL;
            if (!lpInternalConfig)
            {
                if (hTapi32)
                    FreeLibrary(hTapi32);
                ShowUnavailable(hwndCPl);
                return 0;
            }

            lpInternalConfig(hwndCPl, 0, 0, 0);
            FreeLibrary(hTapi32);
            return TRUE;
        }
    }

    return FALSE;
}

BOOL WINAPI
DllMain(HINSTANCE hinstDLL, DWORD dwReason, LPVOID lpvReserved)
{
    if (dwReason == DLL_PROCESS_ATTACH)
        hApplet = hinstDLL;
    return TRUE;
}
