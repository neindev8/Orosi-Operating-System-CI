/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the locale data exports and the file version of msvcp140
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <winver.h>

static const char *const Ids[] =
{
    "?id@?$messages@D@std@@2V0locale@2@A",
    "?id@?$messages@G@std@@2V0locale@2@A",
    "?id@?$messages@_W@std@@2V0locale@2@A",
    "?id@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A",
    "?id@?$money_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@2V0locale@2@A",
    "?id@?$money_get@_WV?$istreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@2V0locale@2@A",
    "?id@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A",
    "?id@?$money_put@GV?$ostreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@2V0locale@2@A",
    "?id@?$money_put@_WV?$ostreambuf_iterator@_WU?$char_traits@_W@std@@@std@@@std@@2V0locale@2@A",
    "?id@?$moneypunct@D$00@std@@2V0locale@2@A",
    "?id@?$moneypunct@D$0A@@std@@2V0locale@2@A",
    "?id@?$moneypunct@G$00@std@@2V0locale@2@A",
    "?id@?$moneypunct@G$0A@@std@@2V0locale@2@A",
    "?id@?$moneypunct@_W$00@std@@2V0locale@2@A",
    "?id@?$moneypunct@_W$0A@@std@@2V0locale@2@A",
};

static const struct
{
    const char *Name;
    BOOLEAN Value;
} Intl[] =
{
    { "?intl@?$moneypunct@D$00@std@@2_NB", TRUE },
    { "?intl@?$moneypunct@D$0A@@std@@2_NB", FALSE },
    { "?intl@?$moneypunct@G$00@std@@2_NB", TRUE },
    { "?intl@?$moneypunct@G$0A@@std@@2_NB", FALSE },
    { "?intl@?$moneypunct@_W$00@std@@2_NB", TRUE },
    { "?intl@?$moneypunct@_W$0A@@std@@2_NB", FALSE },
};

static BOOL is_own_file(HMODULE Module, VS_FIXEDFILEINFO *Info)
{
    WCHAR Path[MAX_PATH];
    BYTE Data[4096];
    WCHAR *Company;
    VOID *Fixed;
    UINT Length;

    if (!GetModuleFileNameW(Module, Path, ARRAYSIZE(Path)) ||
        !GetFileVersionInfoW(Path, 0, sizeof(Data), Data) ||
        !VerQueryValueW(Data, L"\\", &Fixed, &Length) ||
        !VerQueryValueW(Data, L"\\StringFileInfo\\040904B0\\CompanyName", (VOID **)&Company, &Length))
    {
        return FALSE;
    }
    *Info = *(VS_FIXEDFILEINFO *)Fixed;
    return !wcscmp(Company, L"Leeway Open Software");
}

START_TEST(exports)
{
    VS_FIXEDFILEINFO Info;
    HMODULE Module;
    BOOLEAN *Data;
    ULONG i;

    Module = LoadLibraryW(L"msvcp140.dll");
    if (!Module)
    {
        skip("msvcp140.dll is not installed\n");
        return;
    }

    for (i = 0; i < ARRAYSIZE(Ids); i++)
        ok(GetProcAddress(Module, Ids[i]) != NULL, "%s is missing\n", Ids[i]);

    for (i = 0; i < ARRAYSIZE(Intl); i++)
    {
        Data = (BOOLEAN *)GetProcAddress(Module, Intl[i].Name);
        ok(Data != NULL, "%s is missing\n", Intl[i].Name);
        if (Data)
            ok(*Data == Intl[i].Value, "%s is %u\n", Intl[i].Name, *Data);
    }

    /* 14.0.23026 is the first release; its package must replace our file */
    if (is_own_file(Module, &Info))
        ok(Info.dwFileVersionMS == MAKELONG(0, 14) && HIWORD(Info.dwFileVersionLS) < 23026,
           "Version %lx.%lx\n", Info.dwFileVersionMS, Info.dwFileVersionLS);

    FreeLibrary(Module);
}
