/*
 * PROJECT:     LiberNT personalization
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Writer for the per-user accent colour registry model
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Model measured on Windows 11 26100 (one accent change, all values):
 *   HKCU\Software\Microsoft\Windows\DWM
 *     ColorizationColor, ColorizationAfterglow  ARGB, alpha from the theme
 *     ColorizationColorBalance 0x59, AfterglowBalance 0xa, BlurBalance 1
 *     AccentColor                               ABGR, alpha FF
 *   HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Accent
 *     AccentPalette    8 x RGBA, entry 3 is the shade Windows keeps
 *     StartColorMenu   ABGR of palette entry 4
 *     AccentColorMenu  same value as AccentColor
 */

#pragma once

#include <windows.h>

#define ACCENT_PALETTE_SIZE 32
#define ACCENT_PREVALENCE_KEEP 0xFFFFFFFFu

typedef struct _ACCENT_COLOR
{
    COLORREF Accent;                    /* RGB the theme asked for */
    BYTE Alpha;                         /* ColorizationColor alpha */
    BOOL HasPalette;                    /* theme gave the palette itself */
    BYTE Palette[ACCENT_PALETTE_SIZE];
    DWORD Prevalence;                   /* 0, 1 or ACCENT_PREVALENCE_KEEP */
} ACCENT_COLOR;

/* Palettes Windows 11 26100 wrote for these input colours (0078D4 and E81123 are
 * the stock swatches). Bytes are R G B A per entry; for a custom
 * colour entry 3 is computed by Windows, not the input, and entry 7 is 881798. */
static const struct
{
    COLORREF Accent;
    BYTE Palette[ACCENT_PALETTE_SIZE];
} AccentMeasured[] =
{
    { RGB(0x00, 0x78, 0xD4), /* ramp2-400078D4.txt */
      { 0x99, 0xEB, 0xFF, 0x00, 0x4C, 0xC2, 0xFF, 0x00, 0x00, 0x91, 0xF8, 0x00, 0x00, 0x78, 0xD4, 0x00, 0x00, 0x67, 0xC0, 0x00, 0x00, 0x3E, 0x92, 0x00, 0x00, 0x1A, 0x68, 0x00, 0xF7, 0x63, 0x0C, 0x00 } },
    { RGB(0x00, 0x00, 0x00), /* ramp2-C4000000.txt */
      { 0x6B, 0x6B, 0x6B, 0xFF, 0x59, 0x59, 0x59, 0xFF, 0x4C, 0x4C, 0x4C, 0xFF, 0x3F, 0x3F, 0x3F, 0xFF, 0x33, 0x33, 0x33, 0xFF, 0x26, 0x26, 0x26, 0xFF, 0x14, 0x14, 0x14, 0xFF, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0x00, 0x00, 0xFF), /* ramp2-C40000FF.txt */
      { 0xE5, 0xB3, 0xFF, 0x00, 0xC1, 0x91, 0xFF, 0x00, 0x84, 0x55, 0xFF, 0x00, 0x6C, 0x3E, 0xFF, 0x00, 0x48, 0x1C, 0xFF, 0x00, 0x1F, 0x00, 0xF0, 0x00, 0x09, 0x00, 0xBE, 0x00, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0x00, 0xFF, 0x00), /* ramp2-C400FF00.txt */
      { 0x39, 0xFF, 0x23, 0x00, 0x13, 0xF8, 0x00, 0x00, 0x03, 0xAE, 0x00, 0x00, 0x00, 0x92, 0x00, 0x00, 0x00, 0x7A, 0x00, 0x00, 0x00, 0x5B, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0x80, 0x80, 0x80), /* ramp2-C4808080.txt */
      { 0x80, 0x80, 0x80, 0xFF, 0x80, 0x80, 0x80, 0xFF, 0x80, 0x80, 0x80, 0xFF, 0x80, 0x80, 0x80, 0xFF, 0x7F, 0x7F, 0x7F, 0xFF, 0x7F, 0x7F, 0x7F, 0xFF, 0x7F, 0x7F, 0x7F, 0xFF, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0xFF, 0x00, 0x00), /* ramp2-C4FF0000.txt */
      { 0xFF, 0x92, 0x67, 0x00, 0xFF, 0x65, 0x45, 0x00, 0xFF, 0x15, 0x0B, 0x00, 0xF4, 0x00, 0x00, 0x00, 0xD2, 0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x77, 0x00, 0x00, 0x00, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0xFF, 0xFF, 0x00), /* ramp2-C4FFFF00.txt */
      { 0xFD, 0xFF, 0x00, 0x00, 0xD3, 0xD9, 0x00, 0x00, 0x8C, 0x97, 0x00, 0x00, 0x72, 0x7F, 0x00, 0x00, 0x60, 0x65, 0x00, 0x00, 0x4A, 0x44, 0x00, 0x00, 0x30, 0x1D, 0x00, 0x00, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0xFF, 0xFF, 0xFF), /* ramp2-C4FFFFFF.txt */
      { 0xEA, 0xEA, 0xEA, 0xFF, 0xD8, 0xD8, 0xD8, 0xFF, 0xCC, 0xCC, 0xCC, 0xFF, 0xBF, 0xBF, 0xBF, 0xFF, 0xB2, 0xB2, 0xB2, 0xFF, 0xA5, 0xA5, 0xA5, 0xFF, 0x93, 0x93, 0x93, 0xFF, 0x88, 0x17, 0x98, 0x00 } },
    { RGB(0xE8, 0x11, 0x23), /* ramp2-FFE81123.txt */
      { 0xFB, 0x9D, 0x8B, 0x00, 0xF4, 0x67, 0x62, 0x00, 0xEF, 0x27, 0x33, 0x00, 0xE8, 0x11, 0x23, 0x00, 0xD2, 0x0E, 0x1E, 0x00, 0x9E, 0x09, 0x12, 0x00, 0x6F, 0x03, 0x06, 0x00, 0x69, 0x79, 0x7E, 0x00 } },
};

static __inline BYTE
AccentMix(BYTE From, BYTE To, UINT Percent)
{
    return (BYTE)((From * (100 - Percent) + To * Percent + 50) / 100);
}

/* A colour in the table gets Windows own palette. Any other colour gets a linear mix with the accent as entry 3 and
 * entry 7 = 881798, the value Windows writes for every custom colour; Windows computes entry 3 and the ramp from
 * the colour in a way not yet reproduced, so this is an approximation. */
static __inline void
AccentColorDerivePalette(COLORREF Accent, BYTE Palette[ACCENT_PALETTE_SIZE])
{
    static const UINT Mix[7] = { 70, 45, 20, 0, 15, 45, 70 };
    BYTE Rgb[3] = { GetRValue(Accent), GetGValue(Accent), GetBValue(Accent) };
    UINT Entry, Channel;

    for (Entry = 0; Entry < ARRAYSIZE(AccentMeasured); Entry++)
    {
        if (AccentMeasured[Entry].Accent == Accent)
        {
            CopyMemory(Palette, AccentMeasured[Entry].Palette, ACCENT_PALETTE_SIZE);
            return;
        }
    }
    ZeroMemory(Palette, ACCENT_PALETTE_SIZE);
    for (Entry = 0; Entry < 7; Entry++)
    {
        for (Channel = 0; Channel < 3; Channel++)
            Palette[Entry * 4 + Channel] = AccentMix(Rgb[Channel], Entry < 3 ? 0xFF : 0x00, Mix[Entry]);
    }
    Palette[28] = 0x88; Palette[29] = 0x17; Palette[30] = 0x98; Palette[31] = 0x00;
}

static __inline LONG
AccentSetDword(PCWSTR Key, PCWSTR Name, DWORD Value)
{
    HKEY Handle;
    LONG Error = RegCreateKeyExW(HKEY_CURRENT_USER, Key, 0, NULL, 0, KEY_SET_VALUE, NULL, &Handle, NULL);

    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegSetValueExW(Handle, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value));
    RegCloseKey(Handle);
    return Error;
}

static __inline HRESULT
AccentColorWrite(const ACCENT_COLOR *Accent)
{
    static const WCHAR Dwm[] = L"Software\\Microsoft\\Windows\\DWM";
    static const WCHAR Explorer[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    static const WCHAR Personalize[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    BYTE Palette[ACCENT_PALETTE_SIZE];
    DWORD Argb, Abgr, Menu;
    BYTE Alpha;
    HKEY Handle;
    LONG Error;

    if (Accent == NULL)
        return E_INVALIDARG;
    if (Accent->HasPalette)
        CopyMemory(Palette, Accent->Palette, sizeof(Palette));
    else
        AccentColorDerivePalette(Accent->Accent, Palette);
    /* Measured on two points only: FF -> C4 and 40 -> 40. Values between them are unmeasured; this is not a clamp. */
    Alpha = Accent->Alpha == 0xFF ? 0xC4 : Accent->Alpha;
    Argb = ((DWORD)Alpha << 24) | ((DWORD)GetRValue(Accent->Accent) << 16) |
           ((DWORD)GetGValue(Accent->Accent) << 8) | GetBValue(Accent->Accent);
    Abgr = 0xFF000000u | (DWORD)(Accent->Accent & 0xFFFFFF);
    Menu = 0xFF000000u | ((DWORD)Palette[18] << 16) | ((DWORD)Palette[17] << 8) | Palette[16];

    Error = AccentSetDword(Dwm, L"ColorizationColor", Argb);
    if (Error == ERROR_SUCCESS) Error = AccentSetDword(Dwm, L"ColorizationAfterglow", Argb);
    if (Error == ERROR_SUCCESS) Error = AccentSetDword(Dwm, L"ColorizationColorBalance", 0x59);
    if (Error == ERROR_SUCCESS) Error = AccentSetDword(Dwm, L"ColorizationAfterglowBalance", 0xA);
    if (Error == ERROR_SUCCESS) Error = AccentSetDword(Dwm, L"ColorizationBlurBalance", 1);
    if (Error == ERROR_SUCCESS) Error = AccentSetDword(Dwm, L"AccentColor", Abgr);
    if (Error == ERROR_SUCCESS && Accent->Prevalence != ACCENT_PREVALENCE_KEEP)
    {
        Error = AccentSetDword(Dwm, L"ColorPrevalence", Accent->Prevalence);
        if (Error == ERROR_SUCCESS)
            Error = AccentSetDword(Personalize, L"ColorPrevalence", Accent->Prevalence);
    }
    if (Error != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(Error);

    Error = RegCreateKeyExW(HKEY_CURRENT_USER, Explorer, 0, NULL, 0, KEY_SET_VALUE, NULL, &Handle, NULL);
    if (Error != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(Error);
    Error = RegSetValueExW(Handle, L"AccentPalette", 0, REG_BINARY, Palette, sizeof(Palette));
    if (Error == ERROR_SUCCESS)
        Error = RegSetValueExW(Handle, L"StartColorMenu", 0, REG_DWORD, (const BYTE *)&Menu, sizeof(Menu));
    if (Error == ERROR_SUCCESS)
        Error = RegSetValueExW(Handle, L"AccentColorMenu", 0, REG_DWORD, (const BYTE *)&Abgr, sizeof(Abgr));
    RegCloseKey(Handle);
    return HRESULT_FROM_WIN32(Error);
}
