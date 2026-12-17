/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         GPL - See COPYING in the top level directory
 * PURPOSE:         Test for printer device contexts (CreateDC on a printer)
 */

#include "precomp.h"

#define PRINTER_NAME L"Dummy Printer On LPT1"
#define NUM_DCS 40

void Test_PrinterDC()
{
    HDC ahdc[NUM_DCS], hdc, hdcMem;
    DEVMODEW dm;
    DOCINFOW di = { sizeof(di), L"test", NULL, NULL, 0 };
    int i, w, h, dpi, ret;
    DWORD gdi1, gdi2;

    hdc = CreateDCW(L"WINSPOOL", PRINTER_NAME, NULL, NULL);
    if (!hdc)
    {
        skip("Printer '%ls' not available\n", PRINTER_NAME);
        return;
    }

    /* Caps come from the paper, not from the screen */
    ok_int(GetDeviceCaps(hdc, TECHNOLOGY), DT_RASPRINTER);
    dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    ok(dpi >= 72, "dpi = %d\n", dpi);
    ok_int(GetDeviceCaps(hdc, LOGPIXELSY), dpi);
    w = GetDeviceCaps(hdc, HORZRES);
    h = GetDeviceCaps(hdc, VERTRES);
    ok(w > 0 && h > w, "portrait paper expected, %dx%d\n", w, h);
    ok_int(GetDeviceCaps(hdc, PHYSICALWIDTH), w);
    ok_int(GetDeviceCaps(hdc, PHYSICALHEIGHT), h);
    ok(GetDeviceCaps(hdc, HORZSIZE) > 0, "HORZSIZE\n");
    ok_int(GetDeviceCaps(hdc, BITSPIXEL), 1);
    ok_int(GetDeviceCaps(hdc, PLANES), 1);
    ok_int(GetDeviceCaps(hdc, NUMCOLORS), 2);
    ok_int(GetDeviceCaps(hdc, SIZEPALETTE), 0);
    ok_int(GetDeviceCaps(hdc, ASPECTX), dpi);
    ok_int(GetDeviceCaps(hdc, ASPECTY), dpi);
    ok_int(GetDeviceCaps(hdc, ASPECTXY), MulDiv(dpi, 1414214, 1000000));

    /* Printing is not available yet and must fail honestly */
    SetLastError(0);
    ret = StartDocW(hdc, &di);
    ok(ret <= 0, "StartDoc returned %d\n", ret);
    ok(GetLastError() != 0, "no last error\n");

    /* ResetDC switches orientation */
    memset(&dm, 0, sizeof(dm));
    dm.dmSize = sizeof(dm);
    dm.dmFields = DM_ORIENTATION;
    dm.dmOrientation = DMORIENT_LANDSCAPE;
    ok(ResetDCW(hdc, &dm) == hdc, "ResetDC failed\n");
    ok_int(GetDeviceCaps(hdc, HORZRES), h);
    ok_int(GetDeviceCaps(hdc, VERTRES), w);
    dm.dmOrientation = DMORIENT_PORTRAIT;
    ok(ResetDCW(hdc, &dm) == hdc, "ResetDC failed\n");
    ok_int(GetDeviceCaps(hdc, HORZRES), w);

    /* More DCs than any fixed table */
    for (i = 0; i < NUM_DCS; i++)
    {
        ahdc[i] = CreateDCW(L"WINSPOOL", PRINTER_NAME, NULL, NULL);
        ok(ahdc[i] != NULL, "CreateDC %d failed\n", i);
        if (ahdc[i])
            ok_int(GetDeviceCaps(ahdc[i], TECHNOLOGY), DT_RASPRINTER);
    }
    for (i = 0; i < NUM_DCS; i++)
        if (ahdc[i]) DeleteDC(ahdc[i]);

    /* A deleted handle must not keep printer caps */
    DeleteDC(hdc);
    for (i = 0; i < 16; i++)
    {
        hdcMem = CreateCompatibleDC(NULL);
        ok_int(GetDeviceCaps(hdcMem, TECHNOLOGY), DT_RASDISPLAY);
        DeleteDC(hdcMem);
    }

    /* No leaks */
    gdi1 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (i = 0; i < 200; i++)
    {
        hdc = CreateDCW(L"WINSPOOL", PRINTER_NAME, NULL, NULL);
        ok(hdc != NULL, "CreateDC failed\n");
        if (hdc) DeleteDC(hdc);
    }
    gdi2 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    ok_int(gdi2, gdi1);
}

START_TEST(PrinterDC)
{
    Test_PrinterDC();
}
