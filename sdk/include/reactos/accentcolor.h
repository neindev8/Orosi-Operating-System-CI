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

/* Measured palettes (Windows 11 26100): 0078D4 and E81123 in win11-26100-run1.txt, FF0000 in
 * win11-26100-ramp2-ff0000.txt. */
static const BYTE AccentBluePalette[ACCENT_PALETTE_SIZE] =
{
    0x99, 0xEB, 0xFF, 0x00, 0x4C, 0xC2, 0xFF, 0x00, 0x00, 0x91, 0xF8, 0x00, 0x00, 0x78, 0xD4, 0x00,
    0x00, 0x67, 0xC0, 0x00, 0x00, 0x3E, 0x92, 0x00, 0x00, 0x1A, 0x68, 0x00, 0xF7, 0x63, 0x0C, 0x00,
};
static const BYTE AccentRedPalette[ACCENT_PALETTE_SIZE] =
{
    0xFB, 0x9D, 0x8B, 0x00, 0xF4, 0x67, 0x62, 0x00, 0xEF, 0x27, 0x33, 0x00, 0xE8, 0x11, 0x23, 0x00,
    0xD2, 0x0E, 0x1E, 0x00, 0x9E, 0x09, 0x12, 0x00, 0x6F, 0x03, 0x06, 0x00, 0x69, 0x79, 0x7E, 0x00,
};

static const BYTE AccentPureRedPalette[ACCENT_PALETTE_SIZE] =
{
    0xFF, 0x92, 0x67, 0x00, 0xFF, 0x65, 0x45, 0x00, 0xFF, 0x15, 0x0B, 0x00, 0xF4, 0x00, 0x00, 0x00,
    0xD2, 0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x77, 0x00, 0x00, 0x00, 0x88, 0x17, 0x98, 0x00,
};

static __inline BYTE
AccentMix(BYTE From, BYTE To, UINT Percent)
{
    return (BYTE)((From * (100 - Percent) + To * Percent + 50) / 100);
}

/* Entry 3 is the accent. For an unmeasured colour entries 0-2 and 4-6 are mixes and entry 7 is borrowed from the
 * blue palette; Windows varies entry 7 per colour (F7630C blue, 69797E red, 881798 pure red). Placeholder until
 * the ramp is measured. */
static __inline void
AccentColorDerivePalette(COLORREF Accent, BYTE Palette[ACCENT_PALETTE_SIZE])
{
    static const UINT Mix[7] = { 70, 45, 20, 0, 15, 45, 70 };
    BYTE Rgb[3] = { GetRValue(Accent), GetGValue(Accent), GetBValue(Accent) };
    UINT Entry, Channel;

    if (Accent == RGB(0x00, 0x78, 0xD4))
    {
        CopyMemory(Palette, AccentBluePalette, ACCENT_PALETTE_SIZE);
        return;
    }
    if (Accent == RGB(0xE8, 0x11, 0x23))
    {
        CopyMemory(Palette, AccentRedPalette, ACCENT_PALETTE_SIZE);
        return;
    }
    if (Accent == RGB(0xFF, 0x00, 0x00))
    {
        CopyMemory(Palette, AccentPureRedPalette, ACCENT_PALETTE_SIZE);
        return;
    }
    ZeroMemory(Palette, ACCENT_PALETTE_SIZE);
    for (Entry = 0; Entry < 7; Entry++)
    {
        for (Channel = 0; Channel < 3; Channel++)
            Palette[Entry * 4 + Channel] = AccentMix(Rgb[Channel], Entry < 3 ? 0xFF : 0x00, Mix[Entry]);
    }
    CopyMemory(&Palette[28], &AccentBluePalette[28], 4);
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
    HKEY Handle;
    LONG Error;

    if (Accent == NULL)
        return E_INVALIDARG;
    if (Accent->HasPalette)
        CopyMemory(Palette, Accent->Palette, sizeof(Palette));
    else
        AccentColorDerivePalette(Accent->Accent, Palette);
    Argb = ((DWORD)Accent->Alpha << 24) | ((DWORD)GetRValue(Accent->Accent) << 16) |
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
