/*
 * PROJECT:     Orosi Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bugcheck presentation engine: boot-built constants, palettes and
 *              fixed-point helpers (Phase I, steps S3/S4).
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 *
 * Design authority: hive BUGCHECK-PRESENTATION-SPEC.md (SS4-SS6), DESIGN.md SS3-SS6,
 * palette data generated from mockups/out/palettes16.json. The report, profile,
 * surface and renderer entry points are the FROZEN S1 contract in
 * <internal/crashscr.h> (bd81ffea); this header adds only presentation-private
 * constant data and helpers and redefines none of those types.
 *
 * Crash-path rules (DESIGN.md SS7, charter SS3/SS5, review red-pen): HIGH_LEVEL,
 * other CPUs frozen, no heap, no pageable data, NO float (fixed point only),
 * bounds-checked blits, no recursion, locals <= 1 KB per frame and call depth
 * <= 4 in the renderer (build the renderer sources with -Wframe-larger-than=1024).
 * A renderer fault is a nested stop owned by the kernel (A1), NEVER caught here:
 * each KiCrashRenderFrame validates its preconditions and returns FALSE before
 * the first pixel instead of recovering after a fault. This header holds only
 * read-only data prepared while the system is healthy; nothing here allocates
 * or reads the registry/locale at crash time.
 */

#pragma once

#include <internal/crashscr.h>           /* Ryan S1: KI_CRASH_REPORT/PROFILE/SURFACE/TIER */
#include <drivers/bootvid/crashres.h>

const CR_RESOURCES *
CrResources(VOID);

/* ntoskrnl-internal: Phase1 caches VidQueryCrashResources() here once; bootvid never calls it. */
VOID
NTAPI
KiCacheCrashResources(
    _In_opt_ const CR_RESOURCES *Resources);

/* ------------------------------------------------------------------------- *
 *  Fixed point (16.16). The reference grid is 1280x800 design units; the
 *  global scale s = min(W/1280, H/800) and every position/size derived from it
 *  is accumulated in 16.16. inbvgop.c uses float constants at boot; those must
 *  NOT be copied into the crash path (TECH-PLAN step 4 / red-pen M4).
 * ------------------------------------------------------------------------- */

typedef LONG CR_FIX;                          /* Q16.16 signed fixed point      */

#define CR_FRAC_BITS   16
#define CR_ONE         (1L << CR_FRAC_BITS)    /* 1.0 in Q16.16                 */
#define CR_HALF        (CR_ONE >> 1)

#define CR_FROM_INT(i) ((CR_FIX)((LONG)(i) << CR_FRAC_BITS))
#define CR_TO_INT(f)   ((LONG)((f) >> CR_FRAC_BITS))                 /* floor  */
#define CR_ROUND(f)    ((LONG)(((f) + CR_HALF) >> CR_FRAC_BITS))     /* nearest*/

/* Product/quotient via a 64-bit intermediate so a 16.16 * 16.16 does not
 * overflow. All operands stay well inside LONG range for our geometry. */
#define CR_MUL(a, b)   ((CR_FIX)(((LONGLONG)(a) * (LONGLONG)(b)) >> CR_FRAC_BITS))
#define CR_DIV(a, b)   ((CR_FIX)((((LONGLONG)(a)) << CR_FRAC_BITS) / (LONGLONG)(b)))

/* Scale a design-unit integer by the fixed-point scale s (also Q16.16). */
#define CR_SCALE(units, s)  CR_TO_INT(CR_MUL(CR_FROM_INT(units), (s)))

/* s = min(W/1280, H/800) in Q16.16, computed without float. */
#define CR_REF_W  1280
#define CR_REF_H  800

/* ------------------------------------------------------------------------- *
 *  Palette set selector. The frozen KI_CRASH_STYLE has three values
 *  (OrosiBlue/Obsidian/Server); developer mode uses a fourth "dev slate" look
 *  regardless of style. CrPaletteSelect() maps (Mode, Style) onto these rows.
 * ------------------------------------------------------------------------- */

typedef enum _CR_PALSET
{
    CrPalSetOrosi = 0,
    CrPalSetObsidian = 1,
    CrPalSetServer = 2,
    CrPalSetDev = 3,
    CrPalSetCount = 4
} CR_PALSET;

FORCEINLINE
CR_PALSET
CrPaletteSelect(
    _In_ const KI_CRASH_PROFILE *Profile)
{
    if (Profile->Mode == KiCrashModeDeveloper)
        return CrPalSetDev;
    switch (Profile->Style)
    {
        case KiCrashStyleObsidian: return CrPalSetObsidian;
        case KiCrashStyleServer:   return CrPalSetServer;
        default:                   return CrPalSetOrosi;
    }
}

/* ------------------------------------------------------------------------- *
 *  Colour. True-colour tokens (tier G1, KiCrashSurfaceLinear32) are 0x00RRGGBB
 *  via the native row blit. The 16 palette entries (G1Reduced / G2) are the
 *  DESIGN.md SS5 table generated from mockups/out/palettes16.json; entries 6-12
 *  are the blend ramp that stands in for anti-aliasing on the indexed path.
 * ------------------------------------------------------------------------- */

typedef enum _CR_PAL
{
    CrPalBg = 0,            /* background                                     */
    CrPalPanel = 1,
    CrPalTrack = 2,         /* progress-bar track                             */
    CrPalAccent = 3,        /* bar fill, logo                                 */
    CrPalText = 4,
    CrPalSecondary = 5,
    CrPalTextBg25 = 6,      /* text over bg, 25% coverage ramp                */
    CrPalTextBg50 = 7,
    CrPalTextBg75 = 8,
    CrPalSecBg50 = 9,       /* secondary over bg, 50%                         */
    CrPalTextPanel50 = 10,  /* text over panel, 50%                           */
    CrPalSecPanel50 = 11,   /* secondary over panel, 50%                      */
    CrPalAccentBg50 = 12,   /* accent over bg, 50%                            */
    CrPalWarning = 13,      /* amber (dump not saved)                         */
    CrPalBlack = 14,
    CrPalDarkBg = 15,       /* darkened bg (gradient low end / shadow)        */
    CrPalCount = 16
} CR_PAL;

/* 0x00RRGGBB, indexed [CR_PALSET][CR_PAL]. Read-only; one row per palette set. */
static const ULONG CrPalette16[CrPalSetCount][CrPalCount] =
{
    /* CrPalSetOrosi */
    { 0x00143A78, 0x000E2854, 0x0037507A, 0x00A8D9FF, 0x00FFFFFF, 0x00AAC4EA,
      0x00C4CEDD, 0x008A9CBC, 0x004F6B9A, 0x005F7FB1, 0x008694AA, 0x005C769F,
      0x005E8ABC, 0x00F2B84B, 0x00000000, 0x000A1D3C },
    /* CrPalSetObsidian */
    { 0x00171E29, 0x00222D3C, 0x003A4657, 0x008AAFF1, 0x00F2F5FA, 0x00A3AFC0,
      0x00BBBFC6, 0x00848A92, 0x004E545D, 0x005D6674, 0x008A919B, 0x00626E7E,
      0x0050668D, 0x00F2B84B, 0x00000000, 0x000C0F14 },
    /* CrPalSetServer */
    { 0x00123F4E, 0x000E303D, 0x00355B68, 0x0090D7D9, 0x00F0FAFA, 0x00A4CBD0,
      0x00B8CBCF, 0x00819CA4, 0x004A6E79, 0x005B858F, 0x007F959C, 0x00597E86,
      0x00518B94, 0x00F2B84B, 0x00000000, 0x00092027 },
    /* CrPalSetDev */
    { 0x00111B2A, 0x0018263A, 0x002F3845, 0x0092B9ED, 0x00F1F4F9, 0x009AA9BD,
      0x00B9BEC5, 0x00818892, 0x0049515E, 0x00566274, 0x00848D9A, 0x0059687C,
      0x00526A8C, 0x00F2B84B, 0x00000000, 0x00080E15 }
};

/* G1 true-colour gradient endpoints for the Orosi style (DESIGN.md SS5),
 * top->bottom. Gradient and rounded corners are the true-colour tier only;
 * losing them (G1Reduced and below) never loses a field. */
#define CR_OROSI_GRAD_TOP     0x00174A94
#define CR_OROSI_GRAD_BOTTOM  0x00102650

/* ------------------------------------------------------------------------- *
 *  Geometry (design units on the 1280x800 reference, scaled by s). From
 *  DESIGN.md SS3 and BUGCHECK-PRESENTATION-SPEC.md SS5.2.
 * ------------------------------------------------------------------------- */

#define CR_CONTENT_MAX_W   1120     /* centred content column, max width      */
#define CR_TEXT_MIN_UNITS  15       /* never draw text below this (SS5.1)      */
#define CR_BAR_HEIGHT      6        /* progress bar height                    */

/* Vertical rhythm between the composition groups (SS5.2): logo->title,
 * title->progress, within progress group, progress->panel. */
#define CR_GAP_BRAND_TITLE   58
#define CR_GAP_TITLE_PROG    26
#define CR_GAP_PROG_INNER    22
#define CR_GAP_PROG_PANEL    42

/* Face sizes in design units (DESIGN.md SS4). Only the selected mode's faces
 * are rasterised at boot (S3). */
#define CR_FACE_TITLE        48     /* Light: title, percentage digits        */
#define CR_FACE_BODY         21     /* Regular: explanation, status, values   */
#define CR_FACE_BRAND        21     /* Semibold letter-spaced: brand          */
#define CR_FACE_LABEL        15     /* Semibold: panel labels                 */
#define CR_FACE_FOOTER       15     /* Regular: footer                        */
#define CR_FACE_DEV_HEAD     28     /* Bold: dev heading, symbolic name       */
#define CR_FACE_DEV_HDR      21     /* Bold: dev header, percentage           */
#define CR_FACE_DEV_MONO     18     /* Mono (lucon): hex, paths               */

/* Developer split layout (MODES.md SS6 / SPEC SS5.3): left report pane width as
 * a percentage of total; below this many px per pane the console is dropped and
 * the debugger writes to serial only. The console is an InbvSetScrollRegion on
 * the right pane (no AppendDebuggerText); KDBG text scrolls only there. */
#define CR_DEV_SPLIT_LEFT_PCT   46
#define CR_DEV_SPLIT_MIN_PANE   640

/* EOF */
