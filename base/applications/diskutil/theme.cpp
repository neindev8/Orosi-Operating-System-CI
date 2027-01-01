/*
 * PROJECT:     Orosi Disk Utility
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Theme (approved light/dark tokens), fonts and drawing helpers
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "app.h"

#include <objbase.h>
#include <gdiplus.h>
#include <reactos/dwmsettings.h>

Theme g_theme;

int Sc(int px)
{
    return MulDiv(px, g_theme.Dpi, 96);
}

COLORREF Mix(COLORREF a, COLORREF b, int pctB)
{
    int pa = 100 - pctB;
    return RGB((GetRValue(a) * pa + GetRValue(b) * pctB) / 100,
               (GetGValue(a) * pa + GetGValue(b) * pctB) / 100,
               (GetBValue(a) * pa + GetBValue(b) * pctB) / 100);
}

bool ThemeSystemDark()
{
    /* apps follow the app setting, as on Win11; the system scheme is the fallback */
    DWORD light;
    if (DwmSettingsQueryDword(REACTOS_PERSONALIZE_KEY, L"AppsUseLightTheme", &light))
        return light == 0;
    return DwmSettingsReadAppsColorScheme() == DWM_COLOR_SCHEME_DARK;
}

static const WCHAR *PickFace()
{
    /* Selawik is the Orosi UI face; anything else is a fallback */
    static const WCHAR *tries[] = { L"Selawik", L"Segoe UI", L"Tahoma" };
    HDC dc = GetDC(NULL);
    const WCHAR *pick = L"MS Shell Dlg 2";

    for (const WCHAR *face : tries)
    {
        LOGFONTW lf = {};
        lf.lfHeight = -12;
        StringCchCopyW(lf.lfFaceName, LF_FACESIZE, face);
        HFONT f = CreateFontIndirectW(&lf);
        HGDIOBJ old = SelectObject(dc, f);
        WCHAR got[LF_FACESIZE] = L"";
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, old);
        DeleteObject(f);
        if (lstrcmpiW(got, face) == 0)
        {
            pick = face;
            break;
        }
    }
    ReleaseDC(NULL, dc);
    return pick;
}

static HFONT MakeFont(const WCHAR *face, int pt10, int weight)
{
    LOGFONTW lf = {};
    lf.lfHeight = -MulDiv(pt10, g_theme.Dpi, 720);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    StringCchCopyW(lf.lfFaceName, LF_FACESIZE, face);
    return CreateFontIndirectW(&lf);
}

void ThemeFree()
{
    HFONT *fonts[] = { &g_theme.Body, &g_theme.BodySemi, &g_theme.Small, &g_theme.SmallSemi, &g_theme.Group,
                       &g_theme.Title, &g_theme.Mono };
    for (HFONT *f : fonts)
    {
        if (*f)
            DeleteObject(*f);
        *f = NULL;
    }
}

void ThemeLoad(bool dark, int dpi)
{
    ThemeFree();
    g_theme.Dark = dark;
    g_theme.Dpi = dpi < 96 ? 96 : dpi;

    /* Tokens from the owner-approved proposal */
    if (!dark)
    {
        g_theme.Win = RGB(0xEE, 0xF1, 0xF6);   g_theme.Side = RGB(0xE6, 0xEA, 0xF1);
        g_theme.Card = RGB(0xFF, 0xFF, 0xFF);  g_theme.Card2 = RGB(0xF7, 0xF9, 0xFC);
        g_theme.Line = RGB(0xD9, 0xDF, 0xE8);  g_theme.Text = RGB(0x16, 0x20, 0x2E);
        g_theme.Sub = RGB(0x5B, 0x67, 0x79);   g_theme.Faint = RGB(0x8C, 0x97, 0xA8);
        g_theme.Accent = RGB(0x2F, 0x6B, 0xFF); g_theme.Accent2 = RGB(0x8A, 0x3F, 0xFC);
        g_theme.Cyan = RGB(0x13, 0xB8, 0xE8);  g_theme.Sel = RGB(0xDC, 0xE6, 0xFF);
        g_theme.Ok = RGB(0x1E, 0x9E, 0x62);    g_theme.Warn = RGB(0xC7, 0x7A, 0x00);
        g_theme.Bad = RGB(0xD2, 0x3B, 0x4B);   g_theme.Hatch = RGB(0xC9, 0xD1, 0xDD);
        g_theme.Hover = RGB(0xE3, 0xE9, 0xF3); g_theme.Dis = RGB(0xA9, 0xB2, 0xC0);
    }
    else
    {
        g_theme.Win = RGB(0x15, 0x18, 0x1E);   g_theme.Side = RGB(0x1B, 0x1F, 0x27);
        g_theme.Card = RGB(0x22, 0x27, 0x31);  g_theme.Card2 = RGB(0x1D, 0x22, 0x2B);
        g_theme.Line = RGB(0x32, 0x39, 0x46);  g_theme.Text = RGB(0xE8, 0xEC, 0xF3);
        g_theme.Sub = RGB(0xA3, 0xAD, 0xBD);   g_theme.Faint = RGB(0x74, 0x80, 0x93);
        g_theme.Accent = RGB(0x5C, 0x8D, 0xFF); g_theme.Accent2 = RGB(0xA2, 0x6B, 0xFF);
        g_theme.Cyan = RGB(0x3C, 0xCB, 0xF2);  g_theme.Sel = RGB(0x28, 0x34, 0x5A);
        g_theme.Ok = RGB(0x3C, 0xC4, 0x8A);    g_theme.Warn = RGB(0xE9, 0xA2, 0x3B);
        g_theme.Bad = RGB(0xF0, 0x62, 0x72);   g_theme.Hatch = RGB(0x3A, 0x43, 0x52);
        g_theme.Hover = RGB(0x2A, 0x30, 0x3B); g_theme.Dis = RGB(0x59, 0x62, 0x73);
    }
    /* ESP, MSR, recovery, data x4, other */
    static const COLORREF part[8] = { RGB(0x7A, 0x86, 0x99), RGB(0x9A, 0xA6, 0xB8), RGB(0x13, 0xA9, 0xC9),
                                      RGB(0x2F, 0x6B, 0xFF), RGB(0x8A, 0x3F, 0xFC), RGB(0x1E, 0x9E, 0x62),
                                      RGB(0xC7, 0x7A, 0x00), RGB(0x5B, 0x67, 0x79) };
    for (int i = 0; i < 8; i++)
        g_theme.Part[i] = part[i];

    const WCHAR *face = PickFace();
    g_theme.Body = MakeFont(face, 98, FW_NORMAL);
    g_theme.BodySemi = MakeFont(face, 98, FW_SEMIBOLD);
    g_theme.Small = MakeFont(face, 86, FW_NORMAL);
    g_theme.SmallSemi = MakeFont(face, 86, FW_SEMIBOLD);
    g_theme.Group = MakeFont(face, 80, FW_SEMIBOLD);
    g_theme.Title = MakeFont(face, 165, FW_SEMIBOLD);
    g_theme.Mono = MakeFont(L"Cascadia Mono", 88, FW_NORMAL);
}

/* ---- drawing ---- */

static Gdiplus::Color GpColor(COLORREF c, BYTE a = 255)
{
    return Gdiplus::Color(a, GetRValue(c), GetGValue(c), GetBValue(c));
}

static void RoundPath(Gdiplus::GraphicsPath &path, const RECT &r, int radius)
{
    float x = (float)r.left, y = (float)r.top, w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    float d = (float)(radius * 2);

    if (d > w) d = w;
    if (d > h) d = h;
    if (d <= 0)
    {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

void FillRound(HDC dc, const RECT &r, int radius, COLORREF fill)
{
    Gdiplus::Graphics g(dc);
    Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
    Gdiplus::SolidBrush brush(GpColor(fill));

    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    RoundPath(path, r, radius);
    g.FillPath(&brush, &path);
}

void FrameRound(HDC dc, const RECT &r, int radius, COLORREF line, float width)
{
    Gdiplus::Graphics g(dc);
    Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
    Gdiplus::Pen pen(GpColor(line), width);
    RECT in = { r.left, r.top, r.right - 1, r.bottom - 1 };

    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    RoundPath(path, in, radius);
    g.DrawPath(&pen, &path);
}

void FillHatch(HDC dc, const RECT &r, int radius, COLORREF line)
{
    Gdiplus::Graphics g(dc);
    Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
    Gdiplus::Pen pen(GpColor(line), (float)Sc(2));
    float step = (float)Sc(8);
    float h = (float)(r.bottom - r.top);

    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    RoundPath(path, r, radius);
    g.SetClip(&path);
    for (float x = (float)r.left - h; x < (float)r.right; x += step)
        g.DrawLine(&pen, x, (float)r.bottom, x + h, (float)r.top);
    g.ResetClip();
    Gdiplus::Pen dash(GpColor(line), 1.0f);
    dash.SetDashStyle(Gdiplus::DashStyleDash);
    g.DrawPath(&dash, &path);
}

/* Toolbar line glyphs from the approved proposal, on a 24-unit grid */
void DrawGlyph(HDC dc, Cmd glyph, const RECT &r, COLORREF color)
{
    Gdiplus::Graphics g(dc);
    float s = (float)(r.right - r.left) / 24.0f;
    Gdiplus::Pen pen(GpColor(color), 1.6f * s);

    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    g.TranslateTransform((float)r.left, (float)r.top);
    g.ScaleTransform(s, s);
    pen.SetWidth(1.6f);

    auto line = [&](float x1, float y1, float x2, float y2) { g.DrawLine(&pen, x1, y1, x2, y2); };
    auto poly = [&](const float *pts, int count, bool closed)
    {
        std::vector<Gdiplus::PointF> p;
        for (int i = 0; i + 1 < count; i += 2)
            p.push_back(Gdiplus::PointF(pts[i], pts[i + 1]));
        if (closed)
            g.DrawPolygon(&pen, p.data(), (INT)p.size());
        else
            g.DrawLines(&pen, p.data(), (INT)p.size());
    };
    auto rrect = [&](float x, float y, float w, float h, float rad)
    {
        Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
        float d = rad * 2;
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x + w - d, y, d, d, 270, 90);
        path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path.AddArc(x, y + h - d, d, d, 90, 90);
        path.CloseFigure();
        g.DrawPath(&pen, &path);
    };

    switch (glyph)
    {
        case CmdInfo:
            g.DrawEllipse(&pen, 3.0f, 3.0f, 18.0f, 18.0f);
            line(12, 11, 12, 17);
            line(12, 7.5f, 12, 7.7f);
            break;
        case CmdMount:
            { static const float p_[] = { 5, 14, 19, 14, 17.5f, 19, 6.5f, 19 }; poly(p_, (int)ARRAYSIZE(p_), true); }
            line(12, 3, 12, 11);
            { static const float p_[] = { 8.5f, 7.5f, 12, 11, 15.5f, 7.5f }; poly(p_, (int)ARRAYSIZE(p_), false); }
            break;
        case CmdUnmount:
            { static const float p_[] = { 5, 14, 19, 14, 17.5f, 19, 6.5f, 19 }; poly(p_, (int)ARRAYSIZE(p_), true); }
            line(12, 11, 12, 3);
            { static const float p_[] = { 8.5f, 6.5f, 12, 3, 15.5f, 6.5f }; poly(p_, (int)ARRAYSIZE(p_), false); }
            break;
        case CmdPartition:
        case CmdInitialize:
            rrect(3, 7, 18, 10, 2);
            line(10, 7, 10, 17);
            line(15, 7, 15, 17);
            break;
        case CmdFormat:
            rrect(4, 4, 16, 16, 3);
            line(8, 9, 16, 9);
            line(8, 13, 13, 13);
            { static const float p_[] = { 14, 17, 16, 19, 20, 15 }; poly(p_, (int)ARRAYSIZE(p_), false); }
            break;
        case CmdResize:
            rrect(3, 7, 18, 10, 2);
            line(13, 7, 13, 17);
            { static const float p_[] = { 16, 10, 18, 12, 16, 14 }; poly(p_, (int)ARRAYSIZE(p_), false); }
            break;
        case CmdFirstAid:
            { static const float p_[] = { 12, 21, 7.5f, 18, 5, 14.5f, 5, 10.8f, 5, 6, 12, 3, 19, 6, 19, 10.8f, 19, 14.5f, 16.5f, 18 }; poly(p_, (int)ARRAYSIZE(p_), true); }
            line(12, 8, 12, 14);
            line(9, 11, 15, 11);
            break;
        case CmdRestore:
            g.DrawArc(&pen, 4.0f, 4.0f, 16.0f, 16.0f, 200.0f, 300.0f);
            { static const float p_[] = { 4, 4, 4, 8, 8, 8 }; poly(p_, (int)ARRAYSIZE(p_), false); }
            { static const float p_[] = { 12, 8, 12, 12, 15, 14 }; poly(p_, (int)ARRAYSIZE(p_), false); }
            break;
        case CmdCreateImage:
            rrect(5, 3, 14, 18, 2);
            g.DrawEllipse(&pen, 8.8f, 8.8f, 6.4f, 6.4f);
            break;
        case CmdEject:
            { static const float p_[] = { 12, 5, 5, 13, 19, 13 }; poly(p_, (int)ARRAYSIZE(p_), true); }
            line(5, 18, 19, 18);
            break;
        case CmdErase:
            { static const float p_[] = { 4, 16, 13, 7, 19, 13, 13, 19, 8, 19 }; poly(p_, (int)ARRAYSIZE(p_), true); }
            line(9, 19, 20, 19);
            break;
        case CmdMore:
            g.DrawEllipse(&pen, 5.0f, 11.0f, 2.0f, 2.0f);
            g.DrawEllipse(&pen, 11.0f, 11.0f, 2.0f, 2.0f);
            g.DrawEllipse(&pen, 17.0f, 11.0f, 2.0f, 2.0f);
            break;
        default:
            break;
    }
}

void DrawShield(HDC dc, const RECT &r)
{
    HICON shield = (HICON)LoadImageW(NULL, MAKEINTRESOURCEW(32518) /* IDI_SHIELD */, IMAGE_ICON,
                                     r.right - r.left, r.bottom - r.top, LR_SHARED);
    if (shield)
        DrawIconEx(dc, r.left, r.top, shield, r.right - r.left, r.bottom - r.top, 0, NULL, DI_NORMAL);
}

void DrawText1(HDC dc, const std::wstring &s, RECT r, HFONT f, COLORREF c, UINT flags)
{
    HGDIOBJ old = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

int TextWidth(HDC dc, const std::wstring &s, HFONT f)
{
    SIZE sz = {};
    HGDIOBJ old = SelectObject(dc, f);
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

HICON DeviceIcon(int icon, int size)
{
    static const UINT ids[IconCount] = { IDI_DISK, IDI_DISKPLAIN, IDI_OPTICAL, IDI_USB, IDI_VIRTUAL };
    if (icon < 0 || icon >= IconCount)
        icon = IconDisk;
    return (HICON)LoadImageW(g_hinst, MAKEINTRESOURCEW(ids[icon]), IMAGE_ICON, size, size, LR_SHARED);
}
