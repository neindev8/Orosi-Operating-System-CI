/*
 * PROJECT:     LiberNT Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bugcheck presentation engine: G1 true-colour renderer (Phase I, S4).
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include <ntoskrnl.h>
#include <reactos/buildno.h>
#include "crashpres.h"
#include "crashstr.h"

#define CR_MIX_UNIT   256

static
ULONG
CrMix(
    _In_ ULONG A,
    _In_ ULONG B,
    _In_ ULONG T)
{
    ULONG ia = CR_MIX_UNIT - T;
    ULONG r = (((A >> 16) & 0xFF) * ia + ((B >> 16) & 0xFF) * T) / CR_MIX_UNIT;
    ULONG g = (((A >> 8) & 0xFF) * ia + ((B >> 8) & 0xFF) * T) / CR_MIX_UNIT;
    ULONG b = (((A) & 0xFF) * ia + ((B) & 0xFF) * T) / CR_MIX_UNIT;
    return (r << 16) | (g << 8) | b;
}

static
const BOOT_FONT_GLYPH *
CrGlyph(
    _In_ const BOOT_FONT_RENDERER *Face,
    _In_ UCHAR Ch)
{
    const BOOT_FONT_GLYPH *g;

    if (!Face->Enabled || Face->BitmapBuffer == NULL)
        return NULL;
    g = &Face->Glyphs[Ch];
    return g->Valid ? g : NULL;
}

static
const unsigned char *
CrGlyphBits(
    _In_ const BOOT_FONT_RENDERER *Face,
    _In_ const BOOT_FONT_GLYPH *G)
{
    ULONG size;

    if (!Face->Enabled || Face->BitmapBuffer == NULL || !G->Valid)
        return NULL;
    if (G->Width > G->Pitch)
        return NULL;
    if (G->BitmapOffset > Face->BitmapSize)
        return NULL;
    size = (ULONG)G->Pitch * G->Height;
    if (size > Face->BitmapSize - G->BitmapOffset)
        return NULL;
    return Face->BitmapBuffer + G->BitmapOffset;
}

FORCEINLINE
PULONG
CrPixel32(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ LONG X,
    _In_ LONG Y)
{
    if (X < 0 || Y < 0 || (ULONG)X >= S->Width || (ULONG)Y >= S->Height)
        return NULL;
    return (PULONG)(S->Base + (SIZE_T)Y * S->Stride + (SIZE_T)X * sizeof(ULONG));
}

static
VOID
CrFillRect(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG W,
    _In_ LONG H,
    _In_ ULONG Color)
{
    LONG px, py, x1, y1;

    if (W <= 0 || H <= 0)
        return;
    x1 = X + W;
    y1 = Y + H;
    if (X < 0) X = 0;
    if (Y < 0) Y = 0;
    if (x1 > (LONG)S->Width) x1 = (LONG)S->Width;
    if (y1 > (LONG)S->Height) y1 = (LONG)S->Height;
    for (py = Y; py < y1; py++)
    {
        PULONG row = (PULONG)(S->Base + (SIZE_T)py * S->Stride + (SIZE_T)X * sizeof(ULONG));
        for (px = X; px < x1; px++)
            *row++ = Color;
    }
}

static
VOID
CrFillRectRounded(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG W,
    _In_ LONG H,
    _In_ ULONG Color,
    _In_ LONG R)
{
    LONG cxl, cxr, cyt, cyb, dx, dy, r2;
    LONG px, py, x1, y1;

    if (R <= 0 || W < 2 * R || H < 2 * R)
    {
        CrFillRect(S, X, Y, W, H, Color);
        return;
    }
    CrFillRect(S, X + R, Y, W - 2 * R, H, Color);
    CrFillRect(S, X, Y + R, R, H - 2 * R, Color);
    CrFillRect(S, X + W - R, Y + R, R, H - 2 * R, Color);

    cxl = X + R; cxr = X + W - R - 1;
    cyt = Y + R; cyb = Y + H - R - 1;
    r2 = R * R;
    x1 = X + W; y1 = Y + H;
    for (py = Y; py < y1; py++)
    {
        LONG ccy = (py < cyt) ? cyt : (py > cyb) ? cyb : py;
        if (ccy == py)
            continue;
        dy = py - ccy;
        for (px = X; px < x1; px++)
        {
            PULONG p;
            LONG ccx = (px < cxl) ? cxl : (px > cxr) ? cxr : px;
            if (ccx == px)
                continue;
            dx = px - ccx;
            if (dx * dx + dy * dy > r2)
                continue;
            p = CrPixel32(S, px, py);
            if (p)
                *p = Color;
        }
    }
}

static
VOID
CrGradientV(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ ULONG Top,
    _In_ ULONG Bottom)
{
    ULONG y, span = (S->Height > 1) ? S->Height - 1 : 1;

    for (y = 0; y < S->Height; y++)
        CrFillRect(S, 0, (LONG)y, (LONG)S->Width, 1, CrMix(Top, Bottom, y * CR_MIX_UNIT / span));
}

static
VOID
CrBlitGlyph(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const BOOT_FONT_RENDERER *Face,
    _In_ const BOOT_FONT_GLYPH *G,
    _In_ LONG PenX,
    _In_ LONG BaselineY,
    _In_ ULONG Color)
{
    const unsigned char *bits;
    LONG gx, gy, dstX0, dstY0;

    if (!G->Valid || G->Width == 0 || G->Height == 0)
        return;
    bits = CrGlyphBits(Face, G);
    if (bits == NULL)
        return;
    dstX0 = PenX + G->Left;
    dstY0 = BaselineY - G->Top;
    for (gy = 0; gy < (LONG)G->Height; gy++)
    {
        const unsigned char *srow = bits + (SIZE_T)gy * G->Pitch;
        LONG py = dstY0 + gy;
        for (gx = 0; gx < (LONG)G->Width; gx++)
        {
            ULONG cov = srow[gx];
            PULONG p;
            if (cov == 0)
                continue;
            p = CrPixel32(S, dstX0 + gx, py);
            if (p == NULL)
                continue;
            *p = (cov >= 0xFF) ? Color : CrMix(*p, Color, cov + (cov >> 7));
        }
    }
}

static
LONG
CrTextWidthN(
    _In_ const CR_RESOURCES *Res,
    _In_ CR_FACE_ID FaceId,
    _In_ const WCHAR *Str,
    _In_ ULONG Count,
    _In_ LONG Tracking)
{
    const BOOT_FONT_RENDERER *Face = &Res->Faces[FaceId];
    LONG w = 0;
    ULONG i;

    for (i = 0; i < Count && Str[i]; i++)
    {
        const BOOT_FONT_GLYPH *g = CrGlyph(Face, CrUnicodeToCp437(Res, Str[i]));
        if (g)
            w += g->Advance + Tracking;
    }
    return (w > 0 && Tracking) ? w - Tracking : w;
}

static
VOID
CrDrawTextN(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const CR_RESOURCES *Res,
    _In_ CR_FACE_ID FaceId,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ ULONG Color,
    _In_ const WCHAR *Str,
    _In_ ULONG Count,
    _In_ LONG Tracking)
{
    const BOOT_FONT_RENDERER *Face = &Res->Faces[FaceId];
    LONG penX = X, baseY = Y + (LONG)Face->Baseline;
    ULONG i;

    for (i = 0; i < Count && Str[i]; i++)
    {
        UCHAR cp = CrUnicodeToCp437(Res, Str[i]);
        const BOOT_FONT_GLYPH *g = CrGlyph(Face, cp);
        if (g == NULL)
            continue;
        CrBlitGlyph(S, Face, g, penX, baseY, Color);
        penX += g->Advance + Tracking;
    }
}

FORCEINLINE
VOID
CrDrawText(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const CR_RESOURCES *Res,
    _In_ CR_FACE_ID FaceId,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ ULONG Color,
    _In_ const WCHAR *Str)
{
    CrDrawTextN(S, Res, FaceId, X, Y, Color, Str, 0xFFFFFFFF, 0);
}

static
VOID
CrDrawAnsi(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const CR_RESOURCES *Res,
    _In_ CR_FACE_ID FaceId,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ ULONG Color,
    _In_ PCSTR Str,
    _In_ LONG MaxX)
{
    const BOOT_FONT_RENDERER *Face = &Res->Faces[FaceId];
    LONG penX = X, baseY = Y + (LONG)Face->Baseline;
    ULONG i;

    for (i = 0; Str[i]; i++)
    {
        const BOOT_FONT_GLYPH *g = CrGlyph(Face, (unsigned char)Str[i]);
        if (g == NULL)
            continue;
        if (penX + (LONG)g->Advance > MaxX)
            break;
        CrBlitGlyph(S, Face, g, penX, baseY, Color);
        penX += g->Advance;
    }
}

static
VOID
CrFmtHex(
    _Out_writes_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _In_ ULONG Value,
    _In_ ULONG Digits,
    _In_ BOOLEAN Prefix)
{
    static const WCHAR Hex[] = L"0123456789ABCDEF";
    ULONG i = 0, d;

    if (Cch == 0)
        return;
    if (Prefix && Cch > 2)
    {
        Buf[i++] = L'0';
        Buf[i++] = L'x';
    }
    for (d = Digits; d > 0 && i < Cch - 1; d--)
        Buf[i++] = Hex[(Value >> ((d - 1) * 4)) & 0xF];
    Buf[i] = UNICODE_NULL;
}

static
ULONG
CrFmtUInt(
    _Out_writes_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _In_ ULONG Value)
{
    WCHAR tmp[12];
    ULONG n = 0, i = 0;

    do {
        tmp[n++] = (WCHAR)(L'0' + (Value % 10));
        Value /= 10;
    } while (Value && n < RTL_NUMBER_OF(tmp));
    while (n > 0 && i < Cch - 1)
        Buf[i++] = tmp[--n];
    Buf[i] = UNICODE_NULL;
    return i;
}

static
VOID
CrFmtIncident(
    _Out_writes_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _In_ ULONG Build,
    _In_ ULONG64 Hash)
{
    ULONG i;

    if (Cch < 13)
    {
        if (Cch) Buf[0] = UNICODE_NULL;
        return;
    }
    Buf[0] = L'O'; Buf[1] = L'R'; Buf[2] = L'-';
    i = 3 + CrFmtUInt(&Buf[3], Cch - 3, Build);
    if (i < Cch - 6)
    {
        Buf[i++] = L'-';
        CrFmtHex(&Buf[i], Cch - i, KiCrashIncidentTag(Hash), 4, FALSE);
    }
}

typedef struct _CR_STYLE
{
    BOOLEAN Big;
    BOOLEAN Panel3;
    BOOLEAN Gradient;
    const WCHAR *Name;
} CR_STYLE;

static const WCHAR CrNameOrosi[] = L"OROSI";
static const WCHAR CrNameServer[] = L"OROSI SERVER";
static const WCHAR CrNameDev[] = L"Orosi - Kernel Diagnostics";

static
VOID
CrGetStyle(
    _In_ CR_PALSET Pal,
    _Out_ CR_STYLE *Out)
{
    Out->Big = (Pal == CrPalSetOrosi);
    Out->Panel3 = (Pal == CrPalSetOrosi);
    Out->Gradient = (Pal == CrPalSetOrosi);
    Out->Name = (Pal == CrPalSetServer) ? CrNameServer :
                (Pal == CrPalSetDev) ? CrNameDev : CrNameOrosi;
}

typedef struct _CR_DUMPVIEW
{
    LONG Percent;
    CR_STR_ID Line[2];
    ULONG Lines;
} CR_DUMPVIEW;

static
VOID
CrDumpView(
    _In_ PCKI_CRASH_REPORT Report,
    _Out_ CR_DUMPVIEW *V)
{
    ULONG pct = min(Report->Dump.Percent, 100);

    switch (Report->Dump.State)
    {
        case KiCrashDumpPreparing:
            V->Percent = 0; V->Line[0] = CrStr_st_prep; V->Lines = 1; break;
        case KiCrashDumpWriting:
            V->Percent = (LONG)pct; V->Line[0] = CrStr_st_write; V->Lines = 1; break;
        case KiCrashDumpFinalizing:
            /* TODO: a dedicated finalizing string; the write label with ~95% is the fallback */
            V->Percent = (LONG)pct; V->Line[0] = CrStr_st_write; V->Lines = 1; break;
        case KiCrashDumpWrittenUnverified:
            V->Percent = 100; V->Line[0] = CrStr_st_unverified_0; V->Line[1] = CrStr_st_unverified_1; V->Lines = 2; break;
        case KiCrashDumpSaved:
            V->Percent = 100; V->Line[0] = CrStr_st_done; V->Lines = 1; break;
        case KiCrashDumpFailed:
            V->Percent = -1; V->Line[0] = CrStr_st_failed_0; V->Line[1] = CrStr_st_failed_1; V->Lines = 2; break;
        case KiCrashDumpNoTarget:
            V->Percent = -1; V->Line[0] = CrStr_st_nodump_0; V->Line[1] = CrStr_st_nodump_1; V->Lines = 2; break;
        case KiCrashDumpNoTargetNoRecord:
            V->Percent = -1; V->Line[0] = CrStr_st_norec_0; V->Line[1] = CrStr_st_norec_1; V->Lines = 2; break;
        case KiCrashDumpDisabled:
        case KiCrashDumpUnsupported:
        default:
            /* TODO: distinct Disabled/Unsupported statements; no-dump is the safe fallback */
            V->Percent = -1; V->Line[0] = CrStr_st_nodump_0; V->Line[1] = CrStr_st_nodump_1; V->Lines = 2; break;
    }
}

static
VOID
CrDrawThickLine(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ LONG X0,
    _In_ LONG Y0,
    _In_ LONG X1,
    _In_ LONG Y1,
    _In_ LONG Width,
    _In_ ULONG Color)
{
    LONG dx = X1 - X0, dy = Y1 - Y0;
    LONG steps = max(dx < 0 ? -dx : dx, dy < 0 ? -dy : dy);
    LONG i;

    if (steps == 0)
        steps = 1;
    for (i = 0; i <= steps; i++)
    {
        CrFillRect(S,
                   X0 + dx * i / steps - Width / 2,
                   Y0 + dy * i / steps - Width / 2,
                   Width,
                   Width,
                   Color);
    }
}

static
VOID
CrDrawLogo(
    _In_ PCKI_CRASH_SURFACE S,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Size,
    _In_ ULONG Accent,
    _In_ ULONG Bg,
    _In_ BOOLEAN Rounded)
{
    static const SHORT Pts[][2] = { { 200, 500 }, { 370, 500 }, { 460, 270 }, { 560, 730 }, { 640, 500 }, { 800, 500 } };
    LONG t = Size * 7 / 100;
    LONG r = Rounded ? (Size * 24 / 100) : 0;
    LONG w = Size * 75 / 1000;
    ULONG i;

    if (t < 2) t = 2;
    if (w < 2) w = 2;
    CrFillRectRounded(S, X, Y, Size, Size, Accent, r);
    CrFillRectRounded(S, X + t, Y + t, Size - 2 * t, Size - 2 * t, Bg, r > t ? r - t : 0);
    for (i = 0; i + 1 < RTL_NUMBER_OF(Pts); i++)
    {
        CrDrawThickLine(S,
                        X + Size * Pts[i][0] / 1000, Y + Size * Pts[i][1] / 1000,
                        X + Size * Pts[i + 1][0] / 1000, Y + Size * Pts[i + 1][1] / 1000,
                        w, Accent);
    }
}

/* The build with its stage, or the bare version when the stage does not fit in Room pixels; a
   screen too narrow even for the bare version is not handled */
static
const WCHAR *
CrBuildLabel(
    _In_ const CR_RESOURCES *Res,
    _In_ LONG Room)
{
    const WCHAR *full = OROSI_VERSION_WSTR OROSI_STAGE_SUFFIX_WSTR;

    if (CrTextWidthN(Res, CrFaceBody, full, 0xFFFFFFFF, 0) <= Room)
        return full;
    return OROSI_VERSION_WSTR;
}

static
VOID
CrAppendAnsi(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ PCSTR Str,
    _In_ ULONG MaxChars);

static
VOID
CrAppendFmt(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ const WCHAR *Fmt,
    _In_ ULONG Value);

static
VOID
CrFmtRestart(
    _Out_writes_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _In_ const WCHAR * const *T,
    _In_ ULONG Seconds)
{
    ULONG n = 0;

    CrAppendFmt(Buf, Cch, &n, T[Seconds == KI_CRASH_RESTART_SOON ? CrStr_restart_soon : CrStr_restart], Seconds);
}

static
VOID
CrRenderNormalG1(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const CR_RESOURCES *Res)
{
    CR_PALSET palset = CrPaletteSelect(Profile);
    const ULONG *pal = CrPalette16[palset];
    ULONG lang = (Profile->Language == KiCrashLanguageSpanish) ? 1 : 0;
    const WCHAR * const *T = CrStrings[lang];
    CR_STYLE style;
    CR_DUMPVIEW dv;
    WCHAR buf[64], restart[64];
    ULONG n;

    ULONG bg = pal[CrPalBg];
    ULONG text = pal[CrPalText];
    ULONG dim = pal[CrPalSecondary];
    ULONG accent = pal[CrPalAccent];
    ULONG track = pal[CrPalTrack];
    ULONG panel = pal[CrPalPanel];
    ULONG bgc, subcol, footcol;

    LONG W = (LONG)S->Width, H = (LONG)S->Height;
    CR_FIX sw = CR_DIV(CR_FROM_INT(W), CR_FROM_INT(CR_REF_W));
    CR_FIX sh = CR_DIV(CR_FROM_INT(H), CR_FROM_INT(CR_REF_H));
    CR_FIX s = (sw < sh) ? sw : sh;
    LONG logo = CR_SCALE(54, s), brandPx = CR_SCALE(21, s), titlePx = CR_SCALE(48, s);
    LONG subPx = CR_SCALE(21, s), pctPx = CR_SCALE(48, s), statPx = CR_SCALE(21, s);
    LONG labPx = CR_SCALE(15, s), valPx = CR_SCALE(21, s);
    LONG cw, mx, y, block, bh, pad, ph;

    CrGetStyle(palset, &style);
    CrDumpView(Report, &dv);

    if (style.Gradient)
    {
        CrGradientV(S, CR_OROSI_GRAD_TOP, CR_OROSI_GRAD_BOTTOM);
        bgc = CrMix(CR_OROSI_GRAD_TOP, CR_OROSI_GRAD_BOTTOM, 26);
    }
    else
    {
        CrFillRect(S, 0, 0, W, H, bg);
        bgc = bg;
    }
    subcol = CrMix(text, dim, 90);
    footcol = CrMix(dim, bg, 64);

    cw = W - 2 * CR_SCALE(56, s);
    if (cw > CR_SCALE(1120, s)) cw = CR_SCALE(1120, s);
    mx = (W - cw) / 2;
    block = style.Big ? CR_SCALE(640, s) : CR_SCALE(560, s);
    y = (H - block) * 85 / 200;
    if (y < CR_SCALE(36, s)) y = CR_SCALE(36, s);

    if (Report->RestartSeconds)
        CrFmtRestart(restart, RTL_NUMBER_OF(restart), T, Report->RestartSeconds);

    CrDrawLogo(S, mx, y, logo, accent, bgc, style.Gradient);
    CrDrawTextN(S, Res, CrFaceBrand, mx + logo + CR_SCALE(22, s),
                y + (logo - brandPx) / 2 - 2, text, style.Name, 0xFFFFFFFF, CR_SCALE(3, s));
    y += logo + CR_SCALE(58, s);

    CrDrawText(S, Res, CrFaceTitle, mx, y, text, style.Big ? T[CrStr_title_a] : T[CrStr_title_b]);
    y += titlePx * 132 / 100;
    if (style.Big)
    {
        CrDrawText(S, Res, CrFaceBody, mx, y, subcol, T[CrStr_sub_a_0]);
        y += subPx * 155 / 100;
        if (Report->RestartSeconds || dv.Percent >= 0)
        {
            CrDrawText(S, Res, CrFaceBody, mx, y, subcol, Report->RestartSeconds ? restart : T[CrStr_sub_a_1]);
            y += subPx * 155 / 100;
        }
    }
    else
    {
        CrDrawText(S, Res, CrFaceBody, mx, y, dim,
                   Report->RestartSeconds ? restart :
                   (palset == CrPalSetServer) ? T[CrStr_sub_srv] : T[CrStr_sub_b]);
        y += subPx * 155 / 100;
    }
    y += CR_SCALE(26, s);

    bh = CR_SCALE(6, s);
    if (bh < 4) bh = 4;
    if (dv.Percent < 0)
    {
        ULONG li;
        CrFillRect(S, mx, y, CR_SCALE(4, s) < 1 ? 1 : CR_SCALE(4, s), statPx * 29 / 10, pal[CrPalWarning]);
        for (li = 0; li < dv.Lines; li++)
        {
            CrDrawText(S, Res, CrFaceBody, mx + CR_SCALE(18, s), y + 2,
                       (li == 0) ? text : dim, T[dv.Line[li]]);
            y += statPx * 145 / 100;
        }
        y += statPx * 3 / 10 + CR_SCALE(22, s);
    }
    else
    {
        {
            ULONG n = (ULONG)CrFmtUInt(buf, RTL_NUMBER_OF(buf), (ULONG)dv.Percent);
            if (n < RTL_NUMBER_OF(buf) - 1) { buf[n] = L'%'; buf[n + 1] = UNICODE_NULL; }
        }
        CrDrawText(S, Res, CrFaceTitle, mx, y, text, buf);
        y += pctPx * 122 / 100;
        CrFillRectRounded(S, mx, y, cw, bh, track, style.Gradient ? bh / 2 : 0);
        if (dv.Percent > 0)
            CrFillRectRounded(S, mx, y, cw * dv.Percent / 100, bh, accent, style.Gradient ? bh / 2 : 0);
        y += bh + statPx * 9 / 10;
        CrDrawText(S, Res, CrFaceBody, mx, y, dim, T[dv.Line[0]]);
        y += statPx * 14 / 10 + CR_SCALE(22, s);
    }

    pad = CR_SCALE(22, s);
    ph = style.Panel3 ? (labPx * 11 / 10 + valPx * 29 / 10 + CR_SCALE(22, s))
                      : (labPx * 11 / 10 + valPx * 19 / 10 + CR_SCALE(20, s));
    CrFillRectRounded(S, mx, y, cw, ph, panel, style.Gradient ? CR_SCALE(10, s) : 0);
    if (style.Panel3)
    {
        LONG c0 = mx + pad, c1 = mx + cw * 385 / 1000, c2 = mx + cw * 72 / 100;
        LONG vy = y + pad * 7 / 10 + labPx * 15 / 10;
        CrDrawText(S, Res, CrFaceLabel, c0, y + pad * 7 / 10, dim, T[CrStr_l_stop]);
        CrDrawText(S, Res, CrFaceLabel, c1, y + pad * 7 / 10, dim, T[CrStr_l_inc]);
        CrDrawText(S, Res, CrFaceLabel, c2, y + pad * 7 / 10, dim, T[CrStr_l_build]);
        if (Report->SymbolicName && Report->SymbolicName[0])
        {
            CR_FACE_ID nf = CrFaceBody;

            /* a long name drops to the label face before it would be clipped */
            n = 0;
            CrAppendAnsi(buf, RTL_NUMBER_OF(buf), &n, Report->SymbolicName, RTL_NUMBER_OF(buf) - 1);
            if (CrTextWidthN(Res, CrFaceBody, buf, 0xFFFFFFFF, 0) > c1 - pad - c0)
                nf = CrFaceLabel;
            CrDrawAnsi(S, Res, nf, c0, vy, text, Report->SymbolicName, c1 - pad);
        }
        CrFmtHex(buf, RTL_NUMBER_OF(buf), Report->BugCheckCode, 8, TRUE);
        CrDrawText(S, Res, CrFaceBody, c0, vy + valPx * 12 / 10, text, buf);
        CrFmtIncident(buf, RTL_NUMBER_OF(buf), KiCrashIncidentBuild(Report), Report->IncidentHash);
        CrDrawText(S, Res, CrFaceBody, c1, vy, text, buf);
        CrDrawText(S, Res, CrFaceBody, c2, vy, text, CrBuildLabel(Res, mx + cw - pad - c2));
    }
    else
    {
        LONG vy = y + pad * 6 / 10 + labPx * 15 / 10;
        LONG bw;
        const WCHAR *bl;
        CrDrawText(S, Res, CrFaceLabel, mx + pad, y + pad * 6 / 10, dim, T[CrStr_l_stop]);
        CrFmtHex(buf, RTL_NUMBER_OF(buf), Report->BugCheckCode, 8, TRUE);
        CrDrawText(S, Res, CrFaceBody, mx + pad, vy, text, buf);
        CrFmtIncident(buf, RTL_NUMBER_OF(buf), KiCrashIncidentBuild(Report), Report->IncidentHash);
        bw = CrTextWidthN(Res, CrFaceBody, buf, 0xFFFFFFFF, 0);
        CrDrawText(S, Res, CrFaceBody, mx + (cw - bw) / 2, vy, text, buf);
        bl = CrBuildLabel(Res, cw / 2 - bw / 2 - 2 * pad);
        bw = CrTextWidthN(Res, CrFaceBody, bl, 0xFFFFFFFF, 0);
        CrDrawText(S, Res, CrFaceBody, mx + cw - pad - bw, vy, text, bl);
    }
    y += ph;

    {
        LONG fy = H - CR_SCALE(46, s);
        LONG fw;
        const WCHAR *fr = (Report->Dump.State == KiCrashDumpSaved) ? T[CrStr_foot_r_done] : T[CrStr_foot_r];
        if (fy < y + CR_SCALE(18, s)) fy = y + CR_SCALE(18, s);
        CrDrawText(S, Res, CrFaceFooter, mx, fy, footcol, T[CrStr_foot_l]);
        fw = CrTextWidthN(Res, CrFaceFooter, fr, 0xFFFFFFFF, 0);
        CrDrawText(S, Res, CrFaceFooter, mx + cw - fw, fy, footcol, fr);
    }

    if (S->Flush)
        S->Flush(S->FlushContext, 0, 0, S->Width, S->Height);
}

static
VOID
CrAppend(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ const WCHAR *Str)
{
    while (*Str && *Pos + 1 < Cch)
        Buf[(*Pos)++] = *Str++;
    Buf[*Pos] = UNICODE_NULL;
}

static
VOID
CrAppendAnsi(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ PCSTR Str,
    _In_ ULONG MaxChars)
{
    while (MaxChars-- && *Str && *Pos + 1 < Cch)
        Buf[(*Pos)++] = (WCHAR)(UCHAR)*Str++;
    Buf[*Pos] = UNICODE_NULL;
}

static
VOID
CrAppendUInt(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ ULONG Value)
{
    if (*Pos + 1 < Cch)
        *Pos += CrFmtUInt(&Buf[*Pos], Cch - *Pos, Value);
}

/* 0x + the native pointer width in hex digits */
static
VOID
CrAppendPtr(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ ULONG_PTR Value)
{
    WCHAR h[20];

#ifdef _WIN64
    CrFmtHex(h, RTL_NUMBER_OF(h), (ULONG)(Value >> 32), 8, TRUE);
    CrAppend(Buf, Cch, Pos, h);
    CrFmtHex(h, RTL_NUMBER_OF(h), (ULONG)Value, 8, FALSE);
#else
    CrFmtHex(h, RTL_NUMBER_OF(h), (ULONG)Value, 8, TRUE);
#endif
    CrAppend(Buf, Cch, Pos, h);
}

/* copies a table string, replacing "%d" with Value and "%%" with "%" */
static
VOID
CrAppendFmt(
    _Inout_updates_(Cch) PWSTR Buf,
    _In_ ULONG Cch,
    _Inout_ PULONG Pos,
    _In_ const WCHAR *Fmt,
    _In_ ULONG Value)
{
    while (*Fmt && *Pos + 1 < Cch)
    {
        if (Fmt[0] == L'%' && Fmt[1] == L'd')
        {
            CrAppendUInt(Buf, Cch, Pos, Value);
            Fmt += 2;
            continue;
        }
        if (Fmt[0] == L'%' && Fmt[1] == L'%')
            Fmt++;
        Buf[(*Pos)++] = *Fmt++;
    }
    Buf[*Pos] = UNICODE_NULL;
}

/* rows of the developer layout; a row past the maximum lands in the scratch slot and is not drawn */
#define CR_DEV_MAX_ROWS  9
#define CR_DEV_ROW_DONE(n)  do { if ((n) < CR_DEV_MAX_ROWS) (n)++; } while (0)

/*
 * Developer mode (mockups/render.py render_dev, owner reference 3): the stop code and symbolic name, then
 * one row per fact the report holds reliably, the dump progress and the footer. Rows the report cannot
 * fill reliably (subsystem, diagnostic context, stack hash, crash record) are left out, never invented.
 */
static
VOID
CrRenderDevG1(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const CR_RESOURCES *Res)
{
    const ULONG *pal = CrPalette16[CrPalSetDev];
    ULONG lang = (Profile->Language == KiCrashLanguageSpanish) ? 1 : 0;
    const WCHAR * const *T = CrStrings[lang];
    CR_STYLE style;
    CR_DUMPVIEW dv;
    static WCHAR buf[160];
    WCHAR h[24];
    ULONG n, i;

    ULONG bg = pal[CrPalBg];
    ULONG text = pal[CrPalText];
    ULONG dim = pal[CrPalSecondary];
    ULONG accent = pal[CrPalAccent];
    ULONG track = pal[CrPalTrack];
    ULONG rule = CrMix(bg, track, 141);

    LONG W = (LONG)S->Width, H = (LONG)S->Height;
    CR_FIX sw = CR_DIV(CR_FROM_INT(W), CR_FROM_INT(CR_REF_W));
    CR_FIX sh = CR_DIV(CR_FROM_INT(H), CR_FROM_INT(CR_REF_H));
    CR_FIX s = (sw < sh) ? sw : sh;
    LONG logo = CR_SCALE(30, s), headPx = CR_SCALE(21, s), titlePx = CR_SCALE(48, s);
    LONG rowPx = CR_SCALE(21, s), rowH = CR_SCALE(35, s), progPx = CR_SCALE(21, s);
    LONG mx = CR_SCALE(44, s), cw = W - 2 * mx, y = CR_SCALE(20, s);
    LONG vc, lw, bh, fy;

    /* static, not on the stack: the kernel stack frame limit is 1 KB, and only the bugchecking processor renders */
    static struct
    {
        CR_STR_ID Label;
        WCHAR Value[96];
    } rows[CR_DEV_MAX_ROWS + 1]; /* the last slot is scratch: a fact past CR_DEV_MAX_ROWS is written there and dropped */
    ULONG nrows = 0;

    CrGetStyle(CrPalSetDev, &style);
    CrDumpView(Report, &dv);
    CrFillRect(S, 0, 0, W, H, bg);

    /* header: logo, product name, "Developer mode" on the right */
    CrDrawLogo(S, mx, y, logo, accent, bg, FALSE);
    CrDrawTextN(S, Res, CrFaceBrand, mx + logo + CR_SCALE(10, s), y + (logo - headPx) / 2 - 2, text,
                style.Name, 0xFFFFFFFF, 0);
    lw = CrTextWidthN(Res, CrFaceBody, T[CrStr_dev_tag], 0xFFFFFFFF, 0);
    CrDrawText(S, Res, CrFaceBody, mx + cw - lw, y + (logo - headPx) / 2 - 2, dim, T[CrStr_dev_tag]);
    y += logo + CR_SCALE(20, s);

    if (Report->RestartSeconds)
        CrFmtRestart(buf, RTL_NUMBER_OF(buf), T, Report->RestartSeconds);
    CrDrawText(S, Res, CrFaceBrand, mx, y, text, Report->RestartSeconds ? buf : T[CrStr_dev_head]);
    y += headPx * 16 / 10;
    CrFillRect(S, mx, y, cw, CR_SCALE(2, s) < 1 ? 1 : CR_SCALE(2, s), track);
    y += CR_SCALE(12, s);

    /* BUGCHECK 0x........ and the symbolic name */
    n = 0;
    CrAppend(buf, RTL_NUMBER_OF(buf), &n, T[CrStr_bugcheck]);
    CrAppend(buf, RTL_NUMBER_OF(buf), &n, L" ");
    CrFmtHex(h, RTL_NUMBER_OF(h), Report->BugCheckCode, 8, TRUE);
    CrAppend(buf, RTL_NUMBER_OF(buf), &n, h);
    CrDrawText(S, Res, CrFaceBody, mx, y, accent, buf);
    y += rowPx * 14 / 10;
    if (Report->SymbolicName && Report->SymbolicName[0])
    {
        CrDrawAnsi(S, Res, CrFaceTitle, mx, y, text, Report->SymbolicName, mx + cw);
        y += titlePx * 125 / 100;
    }
    if (Report->HardErrorMessage[0])
    {
        CrDrawAnsi(S, Res, CrFaceBody, mx, y, text, Report->HardErrorMessage, mx + cw);
        y += rowPx * 14 / 10;
    }

    /* Architecture */
    rows[nrows].Label = CrStr_rows_0;
    n = 0;
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n,
             (Report->Architecture == IMAGE_FILE_MACHINE_AMD64) ? L"AMD64" :
             (Report->Architecture == IMAGE_FILE_MACHINE_I386) ? L"x86" : L"-");
    CR_DEV_ROW_DONE(nrows);

    /* Build / LBI */
    rows[nrows].Label = CrStr_rows_1;
    n = 0;
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, OROSI_VERSION_WSTR OROSI_STAGE_SUFFIX_WSTR);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L" (");
    CrAppendUInt(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->BuildNumber);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L")");
    CR_DEV_ROW_DONE(nrows);

    /* Process */
    if (Report->ProcessName[0])
    {
        rows[nrows].Label = CrStr_rows_2;
        n = 0;
        CrAppendAnsi(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->ProcessName,
                     sizeof(Report->ProcessName));
        CR_DEV_ROW_DONE(nrows);
    }

    /* Exception */
    if (Report->ExceptionCode != 0)
    {
        rows[nrows].Label = CrStr_rows_5;
        CrFmtHex(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), (ULONG)Report->ExceptionCode, 8, TRUE);
        CR_DEV_ROW_DONE(nrows);
    }

    /* Parameters */
    rows[nrows].Label = CrStr_rows_6;
    n = 0;
    for (i = 0; i < 4; i++)
    {
        if (i)
            CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L", ");
        CrAppendPtr(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->Parameters[i]);
    }
    CR_DEV_ROW_DONE(nrows);

    /* Processor */
    rows[nrows].Label = CrStr_rows_7;
    n = 0;
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L"CPU ");
    CrAppendUInt(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->Processor);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L"/");
    CrAppendUInt(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->ProcessorCount);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L", IRQL ");
    CrAppendUInt(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->Irql);
    if (Report->InstructionPointer)
    {
        CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L", IP ");
        CrAppendPtr(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->InstructionPointer);
    }
    CR_DEV_ROW_DONE(nrows);

    /* Module: named only when the stop attributed it */
    rows[nrows].Label = CrStr_rows_8;
    n = 0;
    if (Report->ModuleConfidence == KiCrashModuleAttributed && Report->ModuleName[0])
        CrAppendAnsi(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->ModuleName,
                     sizeof(Report->ModuleName));
    else
        CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, T[CrStr_mod_none]);
    CR_DEV_ROW_DONE(nrows);

    /* Thread */
    if (Report->ThreadId)
    {
        rows[nrows].Label = CrStr_rows_9;
        n = 0;
        CrAppendPtr(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, Report->ThreadId);
        CR_DEV_ROW_DONE(nrows);
    }

    /* Incident (full ID) */
    rows[nrows].Label = CrStr_rows_13;
    CrFmtIncident(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), KiCrashIncidentBuild(Report),
                  Report->IncidentHash);
    n = (ULONG)wcslen(rows[nrows].Value);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, L" / ");
    CrFmtHex(h, RTL_NUMBER_OF(h), (ULONG)(Report->IncidentHash >> 32), 8, FALSE);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, h);
    CrFmtHex(h, RTL_NUMBER_OF(h), (ULONG)Report->IncidentHash, 8, FALSE);
    CrAppend(rows[nrows].Value, RTL_NUMBER_OF(rows[nrows].Value), &n, h);
    CR_DEV_ROW_DONE(nrows);

    /* label column as wide as the widest label used, at least 26% of the content width */
    vc = mx + cw * 26 / 100;
    for (i = 0; i < nrows; i++)
    {
        lw = mx + CrTextWidthN(Res, CrFaceBody, T[rows[i].Label], 0xFFFFFFFF, 0) + CR_SCALE(24, s);
        if (lw > vc)
            vc = lw;
    }
    for (i = 0; i < nrows; i++)
    {
        CR_FACE_ID vf = CrFaceBody;

        /* a long value (the four parameters) drops to the label face before it would be clipped */
        if (CrTextWidthN(Res, CrFaceBody, rows[i].Value, 0xFFFFFFFF, 0) > mx + cw - vc)
            vf = CrFaceLabel;
        CrFillRect(S, mx, y + rowH - 1, cw, 1, rule);
        CrDrawText(S, Res, CrFaceBody, mx, y + (rowH - rowPx) / 2 - 1, dim, T[rows[i].Label]);
        CrDrawText(S, Res, vf, vc, y + (rowH - rowPx) / 2 - 1, text, rows[i].Value);
        y += rowH;
    }

    /* the dump as its own row: real state and real percentage only */
    CrFillRect(S, mx, y + rowH - 1, cw, 1, rule);
    CrDrawText(S, Res, CrFaceBody, mx, y + (rowH - rowPx) / 2 - 1, dim, T[CrStr_rows_11]);
    n = 0;
    if (dv.Percent < 0)
        CrAppend(buf, RTL_NUMBER_OF(buf), &n,
                 (Report->Dump.State == KiCrashDumpFailed) ? T[CrStr_dump_status_3] : T[CrStr_dump_status_2]);
    else if (dv.Percent >= 100)
        CrAppend(buf, RTL_NUMBER_OF(buf), &n, T[CrStr_dump_status_1]);
    else
        CrAppendFmt(buf, RTL_NUMBER_OF(buf), &n, T[CrStr_dump_status_0], (ULONG)dv.Percent);
    CrDrawText(S, Res, CrFaceBody, vc, y + (rowH - rowPx) / 2 - 1, text, buf);
    y += rowH + CR_SCALE(14, s);

    bh = CR_SCALE(6, s);
    if (bh < 4) bh = 4;
    if (dv.Percent < 0)
    {
        ULONG li;
        CrFillRect(S, mx, y - 2, CR_SCALE(4, s) < 1 ? 1 : CR_SCALE(4, s), progPx * 28 / 10, pal[CrPalWarning]);
        for (li = 0; li < dv.Lines; li++)
        {
            CrDrawText(S, Res, CrFaceBody, mx + CR_SCALE(12, s), y, (li == 0) ? text : dim, T[dv.Line[li]]);
            y += progPx * 14 / 10;
        }
    }
    else
    {
        CrDrawText(S, Res, CrFaceBody, mx, y, dim, (dv.Percent >= 100) ? T[CrStr_dev_prog_done] : T[CrStr_dev_prog]);
        n = (ULONG)CrFmtUInt(buf, RTL_NUMBER_OF(buf), (ULONG)dv.Percent);
        buf[n] = L'%';
        buf[n + 1] = UNICODE_NULL;
        lw = CrTextWidthN(Res, CrFaceBrand, buf, 0xFFFFFFFF, 0);
        CrDrawText(S, Res, CrFaceBrand, mx + cw - lw, y, text, buf);
        y += progPx * 15 / 10;
        CrFillRect(S, mx, y, cw, bh, track);
        if (dv.Percent > 0)
            CrFillRect(S, mx, y, cw * dv.Percent / 100, bh, accent);
        y += bh;
    }

    fy = H - CR_SCALE(40, s);
    if (fy < y + CR_SCALE(14, s))
        fy = y + CR_SCALE(14, s);
    CrDrawText(S, Res, CrFaceFooter, mx, fy, CrMix(dim, bg, 64), T[CrStr_dev_foot]);

    if (S->Flush)
        S->Flush(S->FlushContext, 0, 0, S->Width, S->Height);
}

static
VOID
CrRenderG1(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE S,
    _In_ const CR_RESOURCES *Res)
{
    if (Profile->Mode == KiCrashModeDeveloper)
        CrRenderDevG1(Report, Profile, S, Res);
    else
        CrRenderNormalG1(Report, Profile, S, Res);
}

static
BOOLEAN
CrValidateLinear32(
    _In_ PCKI_CRASH_SURFACE S)
{
    if (S->Kind != KiCrashSurfaceLinear32 || S->BitsPerPixel != 32)
        return FALSE;
    if (S->Base == NULL || S->Width == 0 || S->Height == 0)
        return FALSE;
    if ((ULONGLONG)S->Stride < (ULONGLONG)S->Width * sizeof(ULONG))
        return FALSE;
    return TRUE;
}

static
BOOLEAN
CrG1Usable(
    _In_ const CR_RESOURCES *Res,
    _In_ PCKI_CRASH_SURFACE S)
{
    if (!CrValidateLinear32(S))
        return FALSE;
    if (Res->FontBuildWidth != S->Width || Res->FontBuildHeight != S->Height)
        return FALSE;
    if (!Res->FaceValid[CrFaceTitle] || !Res->FaceValid[CrFaceBody] || !Res->FaceValid[CrFaceBrand])
        return FALSE;
    return TRUE;
}

BOOLEAN
NTAPI
KiCrashRenderFrame(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE Surface)
{
    const CR_RESOURCES *Res = CrResources();

    if (Report == NULL || Profile == NULL || Surface == NULL)
        return FALSE;
    if (Res == NULL || Res->Ready != CR_RESOURCES_READY)
        return FALSE;

    switch (Surface->Tier)
    {
        case KiCrashTierG1:
            if (!CrG1Usable(Res, Surface))
                return FALSE;
            /* TODO: the connected-debugger split layout (render_dev_split) */
            CrRenderG1(Report, Profile, Surface, Res);
            return TRUE;

        case KiCrashTierG1Reduced:
            /* TODO: flat 16-palette variant (no gradient, no rounded corners) */
            return FALSE;
        case KiCrashTierG2:
            /* TODO: VGA planar 16-colour bitmap tier */
            return FALSE;
        case KiCrashTierG3:
            /* TODO: 80x25 text tier (text_* strings) */
            return FALSE;
        default:
            return FALSE;
    }
}

VOID
NTAPI
KiCrashRenderProgress(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE Surface)
{
    const CR_RESOURCES *Res = CrResources();

    if (Report == NULL || Profile == NULL || Surface == NULL)
        return;
    if (Res == NULL || Res->Ready != CR_RESOURCES_READY)
        return;
    if (Surface->Tier != KiCrashTierG1 || !CrG1Usable(Res, Surface))
        return;
    /* TODO: repaint only the progress band once its rectangle is cached from the frame layout; the full repaint is correct but does more work than needed */
    CrRenderG1(Report, Profile, Surface, Res);
}

/* EOF */
