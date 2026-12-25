/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests for DRAWTEXTPARAMS.uiLengthDrawn of DrawTextEx
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"

#define HEIGHT_COUNT 4

static const UINT s_Flags[] =
{
    0,
    DT_WORDBREAK,
    DT_WORDBREAK | DT_EDITCONTROL,
    DT_WORDBREAK | DT_NOPREFIX,
    DT_WORDBREAK | DT_NOCLIP,
    DT_WORDBREAK | DT_EXPANDTABS,
    DT_WORDBREAK | DT_CALCRECT,
    DT_WORDBREAK | DT_EDITCONTROL | DT_CALCRECT,
    DT_SINGLELINE,
    DT_SINGLELINE | DT_CALCRECT,
    DT_SINGLELINE | DT_END_ELLIPSIS,
    DT_WORDBREAK | DT_END_ELLIPSIS,
    DT_WORDBREAK | DT_EXPANDTABS | DT_NOPREFIX | DT_EDITCONTROL | DT_EXTERNALLEADING | DT_BOTTOM,
    DT_WORDBREAK | DT_EXPANDTABS | DT_NOPREFIX | DT_EDITCONTROL | DT_CALCRECT | DT_NOCLIP | DT_BOTTOM,
};

/* Windows 11 26100, Tahoma -13: lines (return value / line height) and uiLengthDrawn for a box of
 * 3/5 of the text width that is one pixel too low for a line, one line, a bit over two and ten lines
 * high. DT_CALCRECT has the first height only. */
static const struct
{
    PCWSTR Text;
    struct { USHORT Lines, Drawn; } Expected[_countof(s_Flags)][HEIGHT_COUNT];
} s_Tests[] =
{
    {
        L"Only when there is great stuff worth sharing, we will share it with you. ",
        {
            { { 1, 73 }, { 1, 73 }, { 1, 73 }, { 1, 73 } },
            { { 1, 37 }, { 2, 73 }, { 2, 73 }, { 2, 73 } },
            { { 1, 37 }, { 1, 37 }, { 2, 73 }, { 2, 73 } },
            { { 1, 37 }, { 2, 73 }, { 2, 73 }, { 2, 73 } },
            { { 2, 73 }, { 2, 73 }, { 2, 73 }, { 2, 73 } },
            { { 1, 37 }, { 2, 73 }, { 2, 73 }, { 2, 73 } },
            { { 2, 73 } },
            { { 2, 73 } },
            { { 1, 73 }, { 1, 73 }, { 1, 73 }, { 1, 73 } },
            { { 1, 73 } },
            { { 1, 43 }, { 1, 43 }, { 1, 43 }, { 1, 43 } },
            { { 1, 43 }, { 2, 73 }, { 2, 73 }, { 2, 73 } },
            { { 1, 37 }, { 1, 37 }, { 2, 73 }, { 2, 73 } },
            { { 2, 73 } },
        }
    },
    {
        L"one two",
        {
            { { 1, 7 }, { 1, 7 }, { 1, 7 }, { 1, 7 } },
            { { 1, 4 }, { 2, 7 }, { 2, 7 }, { 2, 7 } },
            { { 1, 4 }, { 1, 4 }, { 2, 7 }, { 2, 7 } },
            { { 1, 4 }, { 2, 7 }, { 2, 7 }, { 2, 7 } },
            { { 2, 7 }, { 2, 7 }, { 2, 7 }, { 2, 7 } },
            { { 1, 4 }, { 2, 7 }, { 2, 7 }, { 2, 7 } },
            { { 2, 7 } },
            { { 2, 7 } },
            { { 1, 7 }, { 1, 7 }, { 1, 7 }, { 1, 7 } },
            { { 1, 7 } },
            { { 1, 5 }, { 1, 5 }, { 1, 5 }, { 1, 5 } },
            { { 1, 5 }, { 2, 7 }, { 2, 7 }, { 2, 7 } },
            { { 1, 4 }, { 1, 4 }, { 2, 7 }, { 2, 7 } },
            { { 2, 7 } },
        }
    },
    {
        L"first line\r\nsecond line\r\n\r\nfourth",
        {
            { { 1, 12 }, { 2, 25 }, { 3, 27 }, { 4, 33 } },
            { { 1, 6 }, { 2, 12 }, { 3, 19 }, { 6, 33 } },
            { { 1, 6 }, { 1, 6 }, { 2, 12 }, { 8, 33 } },
            { { 1, 6 }, { 2, 12 }, { 3, 19 }, { 6, 33 } },
            { { 6, 33 }, { 6, 33 }, { 6, 33 }, { 6, 33 } },
            { { 1, 6 }, { 2, 12 }, { 3, 19 }, { 6, 33 } },
            { { 6, 33 } },
            { { 8, 33 } },
            { { 1, 33 }, { 1, 33 }, { 1, 33 }, { 1, 33 } },
            { { 1, 33 } },
            { { 1, 6 }, { 1, 6 }, { 1, 6 }, { 1, 6 } },
            { { 1, 6 }, { 2, 12 }, { 3, 17 }, { 6, 33 } },
            { { 1, 6 }, { 1, 6 }, { 2, 12 }, { 8, 33 } },
            { { 8, 33 } },
        }
    },
    {
        L"&File and &Edit words",
        {
            { { 1, 21 }, { 1, 21 }, { 1, 21 }, { 1, 21 } },
            { { 1, 16 }, { 2, 21 }, { 2, 21 }, { 2, 21 } },
            { { 1, 16 }, { 1, 16 }, { 2, 21 }, { 2, 21 } },
            { { 1, 10 }, { 2, 21 }, { 2, 21 }, { 2, 21 } },
            { { 2, 21 }, { 2, 21 }, { 2, 21 }, { 2, 21 } },
            { { 1, 16 }, { 2, 21 }, { 2, 21 }, { 2, 21 } },
            { { 2, 21 } },
            { { 2, 21 } },
            { { 1, 21 }, { 1, 21 }, { 1, 21 }, { 1, 21 } },
            { { 1, 21 } },
            { { 1, 16 }, { 1, 16 }, { 1, 16 }, { 1, 16 } },
            { { 1, 16 }, { 2, 21 }, { 2, 21 }, { 2, 21 } },
            { { 1, 10 }, { 1, 10 }, { 2, 21 }, { 2, 21 } },
            { { 2, 21 } },
        }
    },
    {
        L"Averyveryverylongwordwithoutanybreakinside end",
        {
            { { 1, 46 }, { 1, 46 }, { 1, 46 }, { 1, 46 } },
            { { 1, 43 }, { 2, 46 }, { 2, 46 }, { 2, 46 } },
            { { 1, 27 }, { 1, 27 }, { 2, 46 }, { 2, 46 } },
            { { 1, 43 }, { 2, 46 }, { 2, 46 }, { 2, 46 } },
            { { 2, 46 }, { 2, 46 }, { 2, 46 }, { 2, 46 } },
            { { 1, 43 }, { 2, 46 }, { 2, 46 }, { 2, 46 } },
            { { 2, 46 } },
            { { 2, 46 } },
            { { 1, 46 }, { 1, 46 }, { 1, 46 }, { 1, 46 } },
            { { 1, 46 } },
            { { 1, 28 }, { 1, 28 }, { 1, 28 }, { 1, 28 } },
            { { 1, 28 }, { 2, 46 }, { 2, 46 }, { 2, 46 } },
            { { 1, 27 }, { 1, 27 }, { 2, 46 }, { 2, 46 } },
            { { 2, 46 } },
        }
    },
    {
        L"two  spaces   and more    here",
        {
            { { 1, 30 }, { 1, 30 }, { 1, 30 }, { 1, 30 } },
            { { 1, 18 }, { 2, 30 }, { 2, 30 }, { 2, 30 } },
            { { 1, 18 }, { 1, 18 }, { 2, 30 }, { 2, 30 } },
            { { 1, 18 }, { 2, 30 }, { 2, 30 }, { 2, 30 } },
            { { 2, 30 }, { 2, 30 }, { 2, 30 }, { 2, 30 } },
            { { 1, 18 }, { 2, 30 }, { 2, 30 }, { 2, 30 } },
            { { 2, 30 } },
            { { 2, 30 } },
            { { 1, 30 }, { 1, 30 }, { 1, 30 }, { 1, 30 } },
            { { 1, 30 } },
            { { 1, 19 }, { 1, 19 }, { 1, 19 }, { 1, 19 } },
            { { 1, 19 }, { 2, 30 }, { 2, 30 }, { 2, 30 } },
            { { 1, 18 }, { 1, 18 }, { 2, 30 }, { 2, 30 } },
            { { 2, 30 } },
        }
    },
};

START_TEST(DrawTextLength)
{
    DRAWTEXTPARAMS Params;
    TEXTMETRICW Metrics;
    BITMAPINFO Info = { { sizeof(BITMAPINFOHEADER), 900, -400, 1, 32 } };
    WCHAR Buffer[200], FaceName[LF_FACESIZE];
    HBITMAP Bitmap;
    PVOID Bits;
    HFONT Font;
    HDC Dc;
    SIZE Size;
    RECT Rect;
    int t, f, h, Height, Lines;

    Dc = CreateCompatibleDC(NULL);
    Bitmap = CreateDIBSection(Dc, &Info, DIB_RGB_COLORS, &Bits, NULL, 0);
    Font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Tahoma");
    ok(Dc && Bitmap && Font, "No drawing objects\n");
    SelectObject(Dc, Bitmap);
    SelectObject(Dc, Font);
    GetTextMetricsW(Dc, &Metrics);
    GetTextFaceW(Dc, _countof(FaceName), FaceName);
    ok(!_wcsicmp(FaceName, L"Tahoma"), "Font is %S\n", FaceName);
    ok_long(Metrics.tmHeight, 16);

    for (t = 0; t < _countof(s_Tests); t++)
    {
        /* The text with line breaks is measured by its first line */
        PCWSTR LineEnd = wcschr(s_Tests[t].Text, L'\r');
        int Length = LineEnd ? (int)(LineEnd - s_Tests[t].Text) : (int)wcslen(s_Tests[t].Text);

        GetTextExtentPoint32W(Dc, s_Tests[t].Text, Length, &Size);
        for (f = 0; f < _countof(s_Flags); f++)
        {
            for (h = 0; h < ((s_Flags[f] & DT_CALCRECT) ? 1 : HEIGHT_COUNT); h++)
            {
                Height = Metrics.tmHeight;
                Height = (h == 0) ? Height - 1 : (h == 1) ? Height : (h == 2) ? 2 * Height + 3 : 10 * Height;
                SetRect(&Rect, 0, 0, Size.cx * 3 / 5, Height);
                ZeroMemory(&Params, sizeof(Params));
                Params.cbSize = sizeof(Params);
                Params.uiLengthDrawn = 777;
                wcscpy(Buffer, s_Tests[t].Text);
                Lines = DrawTextExW(Dc, Buffer, -1, &Rect, s_Flags[f], &Params) / Metrics.tmHeight;
                ok(Lines == s_Tests[t].Expected[f][h].Lines && Params.uiLengthDrawn == s_Tests[t].Expected[f][h].Drawn,
                   "text %d flags %x height %d: %d lines, %u characters, expected %u and %u\n", t, s_Flags[f], Height,
                   Lines, Params.uiLengthDrawn, s_Tests[t].Expected[f][h].Lines, s_Tests[t].Expected[f][h].Drawn);
            }
        }
    }

    DeleteDC(Dc);
    DeleteObject(Bitmap);
    DeleteObject(Font);
}
