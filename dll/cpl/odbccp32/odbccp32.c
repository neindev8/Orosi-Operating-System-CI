/*
 * PROJECT:         ReactOS ODBC Control Panel Applet
 * FILE:            dll/cpl/odbccp32/odbccp32.c
 * PURPOSE:         applet initialization
 * PROGRAMMER:      Johannes Anderwald
 */

#include "odbccp32.h"

HINSTANCE hApplet = NULL;

LONG
CALLBACK
CPlApplet(HWND hwndCpl,
          UINT uMsg,
          [[maybe_unused]] LPARAM lParam1,
          LPARAM lParam2)
{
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
            CPlInfo->idIcon = IDI_CPLODBC;
            CPlInfo->idName = IDS_CPLNAME;
            CPlInfo->idInfo = IDS_CPLDESCRIPTION;
            return 0;

        case CPL_DBLCLK:
            ShowAdministrator(hwndCpl);
            return 0;
    }

    return FALSE;
}


BOOL
WINAPI
DllMain(HINSTANCE hinstDLL,
        DWORD dwReason,
        [[maybe_unused]] LPVOID lpReserved)
{
    INITCOMMONCONTROLSEX InitControls;

    switch(dwReason)
    {
        case DLL_PROCESS_ATTACH:
        case DLL_THREAD_ATTACH:
        {
            InitControls.dwSize = sizeof(INITCOMMONCONTROLSEX);
            InitControls.dwICC = ICC_LISTVIEW_CLASSES | ICC_UPDOWN_CLASS | ICC_BAR_CLASSES;
            InitCommonControlsEx(&InitControls);

            hApplet = hinstDLL;
            break;
        }
    }

    return TRUE;
}
