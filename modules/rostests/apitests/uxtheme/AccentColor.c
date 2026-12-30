/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Registry values the accent writer leaves for a theme colour
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Expected values come from Windows 11 26100 runs filed in
 * shared/libernt/theme-colorization: win11-26100-ramp2-ff0000.txt (accent
 * FF0000 at alpha C4, palette as Windows derived it) and win11-26100-run1.txt
 * (E81123 and 0078D4). The user's own accent values are saved before the test
 * and put back afterwards.
 */

#include <apitest.h>
#include <wingdi.h>
#include <winuser.h>
#include <reactos/accentcolor.h>

#define DWM_KEY    L"Software\\Microsoft\\Windows\\DWM"
#define ACCENT_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent"
#define PERS_KEY   L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"

static const BYTE RedPalette[ACCENT_PALETTE_SIZE] =
{
    0xFF, 0x92, 0x67, 0x00, 0xFF, 0x65, 0x45, 0x00, 0xFF, 0x15, 0x0B, 0x00, 0xF4, 0x00, 0x00, 0x00,
    0xD2, 0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x77, 0x00, 0x00, 0x00, 0x88, 0x17, 0x98, 0x00,
};

typedef struct _SAVED_VALUE
{
    PCWSTR Key, Name;
    DWORD Type, Size;
    BYTE Data[ACCENT_PALETTE_SIZE];
    BOOL Present;
} SAVED_VALUE;

static SAVED_VALUE Saved[] =
{
    { DWM_KEY, L"ColorizationColor" }, { DWM_KEY, L"ColorizationAfterglow" },
    { DWM_KEY, L"ColorizationColorBalance" }, { DWM_KEY, L"ColorizationAfterglowBalance" },
    { DWM_KEY, L"ColorizationBlurBalance" }, { DWM_KEY, L"AccentColor" }, { DWM_KEY, L"ColorPrevalence" },
    { PERS_KEY, L"ColorPrevalence" }, { ACCENT_KEY, L"AccentPalette" }, { ACCENT_KEY, L"StartColorMenu" },
    { ACCENT_KEY, L"AccentColorMenu" },
};

static void
SaveValues(void)
{
    UINT i;

    for (i = 0; i < ARRAYSIZE(Saved); i++)
    {
        Saved[i].Size = sizeof(Saved[i].Data);
        Saved[i].Present = RegGetValueW(HKEY_CURRENT_USER, Saved[i].Key, Saved[i].Name, RRF_RT_ANY | RRF_NOEXPAND,
                                        &Saved[i].Type, Saved[i].Data, &Saved[i].Size) == ERROR_SUCCESS;
    }
}

static void
RestoreValues(void)
{
    UINT i;
    HKEY Key;

    for (i = 0; i < ARRAYSIZE(Saved); i++)
    {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, Saved[i].Key, 0, KEY_SET_VALUE, &Key) != ERROR_SUCCESS)
            continue;
        if (Saved[i].Present)
            RegSetValueExW(Key, Saved[i].Name, 0, Saved[i].Type, Saved[i].Data, Saved[i].Size);
        else
            RegDeleteValueW(Key, Saved[i].Name);
        RegCloseKey(Key);
    }
}

static DWORD
GetDword(PCWSTR Key, PCWSTR Name, DWORD Missing)
{
    DWORD Value = Missing, Size = sizeof(Value);

    if (RegGetValueW(HKEY_CURRENT_USER, Key, Name, RRF_RT_REG_DWORD, NULL, &Value, &Size) != ERROR_SUCCESS)
        return Missing;
    return Value;
}

START_TEST(AccentColor)
{
    ACCENT_COLOR Accent = { RGB(0xFF, 0x00, 0x00), 0xC4, TRUE, { 0 }, 1 };
    BYTE Palette[ACCENT_PALETTE_SIZE];
    DWORD Size = sizeof(Palette);
    HRESULT hr;

    SaveValues();
    CopyMemory(Accent.Palette, RedPalette, sizeof(RedPalette));
    hr = AccentColorWrite(&Accent);
    ok(hr == S_OK, "AccentColorWrite returned 0x%08lx\n", hr);

    ok(GetDword(DWM_KEY, L"ColorizationColor", 0) == 0xC4FF0000, "ColorizationColor\n");
    ok(GetDword(DWM_KEY, L"ColorizationAfterglow", 0) == 0xC4FF0000, "ColorizationAfterglow\n");
    ok(GetDword(DWM_KEY, L"ColorizationColorBalance", 0) == 0x59, "ColorBalance\n");
    ok(GetDword(DWM_KEY, L"ColorizationAfterglowBalance", 0) == 0xA, "AfterglowBalance\n");
    ok(GetDword(DWM_KEY, L"ColorizationBlurBalance", 0) == 1, "BlurBalance\n");
    ok(GetDword(DWM_KEY, L"AccentColor", 0) == 0xFF0000FF, "AccentColor is ABGR, alpha FF\n");
    ok(GetDword(DWM_KEY, L"ColorPrevalence", 9) == 1, "DWM ColorPrevalence\n");
    ok(GetDword(PERS_KEY, L"ColorPrevalence", 9) == 1, "Personalize ColorPrevalence\n");
    ok(GetDword(ACCENT_KEY, L"StartColorMenu", 0) == 0xFF0000D2, "StartColorMenu is palette entry 4, ABGR\n");
    ok(GetDword(ACCENT_KEY, L"AccentColorMenu", 0) == 0xFF0000FF, "AccentColorMenu equals AccentColor\n");

    ZeroMemory(Palette, sizeof(Palette));
    ok(RegGetValueW(HKEY_CURRENT_USER, ACCENT_KEY, L"AccentPalette", RRF_RT_REG_BINARY, NULL, Palette, &Size) ==
       ERROR_SUCCESS && Size == sizeof(Palette), "AccentPalette is 32 bytes\n");
    ok(!memcmp(Palette, RedPalette, sizeof(Palette)), "AccentPalette is the theme's palette\n");

    Accent.Prevalence = ACCENT_PREVALENCE_KEEP;
    Accent.Alpha = 0x40;
    Accent.Accent = RGB(0x00, 0x78, 0xD4);
    Accent.HasPalette = FALSE;
    hr = AccentColorWrite(&Accent);
    ok(hr == S_OK, "second write returned 0x%08lx\n", hr);
    ok(GetDword(DWM_KEY, L"ColorizationColor", 0) == 0x400078D4, "alpha follows the theme\n");
    ok(GetDword(PERS_KEY, L"ColorPrevalence", 9) == 1, "KEEP leaves ColorPrevalence alone\n");
    Size = sizeof(Palette);
    ok(RegGetValueW(HKEY_CURRENT_USER, ACCENT_KEY, L"AccentPalette", RRF_RT_REG_BINARY, NULL, Palette, &Size) ==
       ERROR_SUCCESS && Size == sizeof(Palette), "derived palette is 32 bytes\n");
    ok(Palette[12] == 0x00 && Palette[13] == 0x78 && Palette[14] == 0xD4, "derived entry 3 is the accent\n");
    RestoreValues();
}
