/*
 * PROJECT:     Orosi shell32
 * PURPOSE:     One place for the DPI reads and scale steps shell32 shares
 * COPYRIGHT:   See COPYING in the top level directory
 */

#ifndef _SHELL32_SHELLDPI_H_
#define _SHELL32_SHELLDPI_H_

#include "shresdef.h"

/* The system DPI as the window's DC sees it, never 0 (96 when no DC is available) */
static __inline UINT
SHELL_GetDpi(_In_opt_ HWND hWnd)
{
    UINT Dpi = 0;
    HDC hdc = GetDC(hWnd);

    if (hdc)
    {
        Dpi = (UINT)GetDeviceCaps(hdc, LOGPIXELSX);
        ReleaseDC(hWnd, hdc);
    }
    return Dpi ? Dpi : 96;
}

/*
 * The art plateau for a DPI. Windows scale steps are 100/125/150/175/200% and art ships at 100,
 * 150 and 200%: a step without its own art takes the next larger plateau (125% -> 150, 175% -> 200).
 */
static __inline UINT
SHELL_DpiArtPercent(_In_ UINT Dpi)
{
    if (Dpi >= 168)
        return 200;
    if (Dpi >= 120)
        return 150;
    return 100;
}

/* The Orosi wordmark bitmap for a DPI */
static __inline UINT
SHELL_WordmarkIdForDpi(_In_ UINT Dpi)
{
    switch (SHELL_DpiArtPercent(Dpi))
    {
        case 200: return IDB_OROSI_WORDMARK_200;
        case 150: return IDB_OROSI_WORDMARK_150;
        default: return IDB_OROSI_WORDMARK;
    }
}

#endif /* _SHELL32_SHELLDPI_H_ */
