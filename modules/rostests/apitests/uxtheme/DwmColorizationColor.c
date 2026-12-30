/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     DwmGetColorizationColor result for the stored colour and balance
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Expected values come from Windows 11 26100 runs filed in
 * shared/libernt/theme-colorization: win11-26100-ramp2-<colour>.txt and
 * win11-26100-dwmgetcolorizationcolor-alpha.txt and
 * ...-alpha-round2.txt. A balance above 100 gives 2B00223C. The alpha is exact; the
 * colour channels are a fit and are checked within a tolerance.
 */

#include <apitest.h>
#include <dwmapi.h>

#define DWM_KEY L"Software\\Microsoft\\Windows\\DWM"
#define CHANNEL_TOLERANCE 8

static const struct
{
    DWORD Stored;
    DWORD Balance;
    DWORD Expected;
} Rows[] =
{
    { 0xC4000000, 89, 0xE3000000 }, { 0xC40000FF, 89, 0xE30000E5 }, { 0xC400FF00, 89, 0xE300F300 },
    { 0xC4FF0000, 89, 0xE3E80000 }, { 0xC4FFFF00, 89, 0xE3F8F800 }, { 0xC4FFFFFF, 89, 0xE3FAFAFA },
    { 0xC4808080, 89, 0xE3787878 }, { 0xC4E81123, 89, 0xE3D41020 }, { 0xC40078D4, 89, 0xE3006FC4 },
    { 0x400078D4, 20, 0x3300192C }, { 0x800078D4, 53, 0x87004275 }, { 0xC00078D4, 87, 0xDE006DC0 },
    { 0x200078D4, 3, 0x08000407 }, { 0x600078D4, 36, 0x5C002D4F }, { 0xA00078D4, 70, 0xB300579A },
    { 0xE00078D4, 103, 0x2B00223C }, { 0x0078D4, 120, 0x2B00223C },
};

static DWORD
GetDword(HKEY Key, PCWSTR Name, BOOL *Present)
{
    DWORD Value = 0, Size = sizeof(Value);

    *Present = RegQueryValueExW(Key, Name, NULL, NULL, (BYTE *)&Value, &Size) == ERROR_SUCCESS;
    return Value;
}

static void
SetDword(HKEY Key, PCWSTR Name, DWORD Value)
{
    RegSetValueExW(Key, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value));
}

START_TEST(DwmColorizationColor)
{
    HKEY Key;
    BOOL HadColor, HadBalance;
    DWORD OldColor, OldBalance, Color;
    BOOL Opaque;
    HRESULT hr;
    UINT i, Shift;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, DWM_KEY, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &Key, NULL) != ERROR_SUCCESS)
    {
        skip("Cannot open the DWM key\n");
        return;
    }
    OldColor = GetDword(Key, L"ColorizationColor", &HadColor);
    OldBalance = GetDword(Key, L"ColorizationColorBalance", &HadBalance);

    hr = DwmGetColorizationColor(NULL, &Opaque);
    ok(hr == E_INVALIDARG, "NULL colour: hr = %08lx\n", hr);

    for (i = 0; i < ARRAYSIZE(Rows); i++)
    {
        SetDword(Key, L"ColorizationColor", Rows[i].Stored);
        SetDword(Key, L"ColorizationColorBalance", Rows[i].Balance);
        Color = 0;
        Opaque = FALSE;
        hr = DwmGetColorizationColor(&Color, &Opaque);
        ok(hr == S_OK, "row %u: hr = %08lx\n", i, hr);
        ok(Opaque == TRUE, "row %u: opaque = %d\n", i, Opaque);
        ok((Color >> 24) == (Rows[i].Expected >> 24), "row %u: alpha %02lx, expected %02lx\n",
           i, Color >> 24, Rows[i].Expected >> 24);
        for (Shift = 0; Shift <= 16; Shift += 8)
        {
            int Got = (Color >> Shift) & 0xFF, Want = (Rows[i].Expected >> Shift) & 0xFF;

            ok(abs(Got - Want) <= CHANNEL_TOLERANCE, "row %u: channel at %u is %02x, expected %02x\n", i, Shift, Got, Want);
        }
    }

    if (HadColor) SetDword(Key, L"ColorizationColor", OldColor); else RegDeleteValueW(Key, L"ColorizationColor");
    if (HadBalance) SetDword(Key, L"ColorizationColorBalance", OldBalance); else RegDeleteValueW(Key, L"ColorizationColorBalance");
    RegCloseKey(Key);
}
