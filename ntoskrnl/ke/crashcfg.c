/*
 * PROJECT:     LiberNT Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bugcheck crash-screen configuration resolved at boot
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#include <reactos/buildno.h>
#include <internal/crashscr.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

ULONG KiCrashDisplayParameters = MAXULONG;
ULONG KiCrashScreenStyleReg = MAXULONG;
ULONG KiCrashScreenLangReg = MAXULONG;

ULONG KiCrashScreenMode = CRASH_SCREEN_MODE_NORMAL;
ULONG KiCrashScreenStyle = CRASH_SCREEN_STYLE_OROSI;
ULONG KiCrashScreenLang = CRASH_SCREEN_LANG_EN;

KI_CRASH_TIER KiCrashTierCeiling = KiCrashTierG1;
BOOLEAN KiCrashTierForced = FALSE;
ULONG64 KiCrashBootNonce;
ULONG KiCrashLbiBuild;

static BOOLEAN KiCrashScreenConfigResolved = FALSE;

static const struct
{
    PCSTR Name;
    KI_CRASH_TIER Tier;
} KiCrashTierNames[] =
{
    { "G1", KiCrashTierG1 },
    { "G1REDUCED", KiCrashTierG1Reduced },
    { "G2", KiCrashTierG2 },
    { "G3", KiCrashTierG3 },
    { "SERIAL", KiCrashTierSerialOnly },
};

/* FUNCTIONS *****************************************************************/

static
BOOLEAN
KiFindCrashLoadOption(
    _In_z_ PCSTR Prefix,
    _Out_ PCSTR *Value,
    _Out_ PSIZE_T ValueLength)
{
    const SIZE_T PrefixLength = strlen(Prefix);
    PCSTR Current;
    SIZE_T OptionLength;

    if (!KeLoaderBlock || !KeLoaderBlock->LoadOptions)
        return FALSE;

    Current = KeLoaderBlock->LoadOptions;
    while (*Current)
    {
        Current += strspn(Current, " \t/");
        OptionLength = strcspn(Current, " \t/");

        if (OptionLength > PrefixLength &&
            _strnicmp(Current, Prefix, PrefixLength) == 0)
        {
            *Value = Current + PrefixLength;
            *ValueLength = OptionLength - PrefixLength;
            return TRUE;
        }

        Current += OptionLength;
    }

    return FALSE;
}

static
BOOLEAN
KiGetCrashScreenLoadOption(
    _Out_ PULONG Mode)
{
    PCSTR Value;
    SIZE_T ValueLength;

    if (!KiFindCrashLoadOption("CRASHSCREEN=", &Value, &ValueLength))
        return FALSE;

    if (ValueLength == 6 && _strnicmp(Value, "NORMAL", 6) == 0)
    {
        *Mode = CRASH_SCREEN_MODE_NORMAL;
        return TRUE;
    }
    if (ValueLength == 9 && _strnicmp(Value, "DEVELOPER", 9) == 0)
    {
        *Mode = CRASH_SCREEN_MODE_DEVELOPER;
        return TRUE;
    }
    if (ValueLength == 4 && _strnicmp(Value, "TEXT", 4) == 0)
    {
        *Mode = CRASH_SCREEN_MODE_TEXT;
        return TRUE;
    }

    return FALSE;
}

static
VOID
KiResolveCrashTierCeiling(VOID)
{
    PCSTR Value;
    SIZE_T ValueLength;
    ULONG Index;

    KiCrashTierCeiling = KiCrashTierG1;
    KiCrashTierForced = FALSE;

    if (!KiFindCrashLoadOption("CRASHTIER=", &Value, &ValueLength))
        return;

    for (Index = 0; Index < RTL_NUMBER_OF(KiCrashTierNames); Index++)
    {
        if (ValueLength == strlen(KiCrashTierNames[Index].Name) &&
            _strnicmp(Value, KiCrashTierNames[Index].Name, ValueLength) == 0)
        {
            KiCrashTierCeiling = KiCrashTierNames[Index].Tier;
            KiCrashTierForced = TRUE;
            return;
        }
    }

    DbgPrint("CRASHTIER: ignored '%.*s'\n", (int)min(ValueLength, 32), Value);
}

static
ULONG
KiParseLbiBuild(
    _In_z_ PCSTR Lbi)
{
    ULONG Value = 0;

    while (*Lbi >= '0' && *Lbi <= '9' && Value < 100000)
        Value = Value * 10 + (ULONG)(*Lbi++ - '0');

    return (*Lbi == ANSI_NULL || *Lbi == '.') ? Value : 0;
}

PCSTR
NTAPI
KiCrashTierName(
    _In_ KI_CRASH_TIER Tier)
{
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(KiCrashTierNames); Index++)
    {
        if (KiCrashTierNames[Index].Tier == Tier)
            return KiCrashTierNames[Index].Name;
    }

    return "?";
}

VOID
NTAPI
KeResolveCrashScreenConfig(VOID)
{
    ULONG Mode, Style, Lang, OptionMode;
    NT_PRODUCT_TYPE ProductType;

    if (KiCrashScreenConfigResolved)
        return;

    Mode = CRASH_SCREEN_MODE_NORMAL;
#if DBG
    /* Release candidates and releases (no stage name) are normal installations, whatever the build type */
    if (OROSI_STAGE_STR[0] != ANSI_NULL && strncmp(OROSI_STAGE_STR, "RC ", 3) != 0)
        Mode = CRASH_SCREEN_MODE_DEVELOPER;
#endif
    Style = CRASH_SCREEN_STYLE_AUTO;
    Lang = CRASH_SCREEN_LANG_EN;

    if (KiCrashDisplayParameters != MAXULONG && KiCrashDisplayParameters != 0)
        Mode = CRASH_SCREEN_MODE_DEVELOPER;

    if (KiCrashScreenStyleReg != MAXULONG)
        Style = KiCrashScreenStyleReg;

    if (KiCrashScreenLangReg != MAXULONG)
        Lang = KiCrashScreenLangReg;

    if (KiGetCrashScreenLoadOption(&OptionMode))
        Mode = OptionMode;

    KiResolveCrashTierCeiling();

    if (Style == CRASH_SCREEN_STYLE_AUTO)
    {
        ProductType = SharedUserData->NtProductType;
        Style = (ProductType == NtProductLanManNt || ProductType == NtProductServer)
                ? CRASH_SCREEN_STYLE_SERVER
                : CRASH_SCREEN_STYLE_OROSI;
    }

    if (Mode > CRASH_SCREEN_MODE_TEXT)
        Mode = CRASH_SCREEN_MODE_NORMAL;
    if (Style < CRASH_SCREEN_STYLE_OROSI || Style > CRASH_SCREEN_STYLE_SERVER)
        Style = CRASH_SCREEN_STYLE_OROSI;
    if (Lang > CRASH_SCREEN_LANG_ES)
        Lang = CRASH_SCREEN_LANG_EN;

    KiCrashScreenMode = Mode;
    KiCrashScreenStyle = Style;
    KiCrashScreenLang = Lang;

    KiCrashLbiBuild = KiParseLbiBuild(LIBERNT_LBI_BUILD_STR);
    KiCrashBootNonce = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart ^
                       ((ULONG64)KeQueryInterruptTime() << 17);

    KiCrashScreenConfigResolved = TRUE;
}

ULONG
NTAPI
KeGetCrashScreenMode(VOID)
{
    /* Lazy net only: the eager boot call must run while LoadOptions is still valid. */
    if (!KiCrashScreenConfigResolved)
        KeResolveCrashScreenConfig();
    return KiCrashScreenMode;
}

ULONG
NTAPI
KeGetCrashScreenStyle(VOID)
{
    if (!KiCrashScreenConfigResolved)
        KeResolveCrashScreenConfig();
    return KiCrashScreenStyle;
}

ULONG
NTAPI
KeGetCrashScreenLang(VOID)
{
    if (!KiCrashScreenConfigResolved)
        KeResolveCrashScreenConfig();
    return KiCrashScreenLang;
}

/* EOF */
