/*
 * PROJECT:     LiberNT Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bugcheck report, display surface and renderer interface
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#pragma once

#define KI_CRASH_REPORT_VERSION 1

typedef enum _KI_CRASH_DUMP_STATE
{
    KiCrashDumpPreparing = 0,
    KiCrashDumpWriting,
    KiCrashDumpFinalizing,
    KiCrashDumpWrittenUnverified,
    KiCrashDumpSaved,
    KiCrashDumpFailed,
    KiCrashDumpNoTarget,
    KiCrashDumpNoTargetNoRecord,
    KiCrashDumpDisabled,
    KiCrashDumpUnsupported
} KI_CRASH_DUMP_STATE;

typedef enum _KI_CRASH_DUMP_TYPE
{
    KiCrashDumpTypeNone = 0,
    KiCrashDumpTypeFull,
    KiCrashDumpTypeKernel,
    KiCrashDumpTypeActive
} KI_CRASH_DUMP_TYPE;

typedef enum _KI_CRASH_MODULE_CONFIDENCE
{
    KiCrashModuleNone = 0,
    KiCrashModuleFromTrapPc,
    KiCrashModuleAttributed
} KI_CRASH_MODULE_CONFIDENCE;

typedef enum _KI_CRASH_MODE
{
    KiCrashModeNormal = 0,
    KiCrashModeDeveloper,
    KiCrashModeText
} KI_CRASH_MODE;

typedef enum _KI_CRASH_STYLE
{
    KiCrashStyleOrosiBlue = 0,
    KiCrashStyleObsidian,
    KiCrashStyleServer
} KI_CRASH_STYLE;

typedef enum _KI_CRASH_LANGUAGE
{
    KiCrashLanguageEnglish = 0,
    KiCrashLanguageSpanish
} KI_CRASH_LANGUAGE;

typedef enum _KI_CRASH_TIER
{
    KiCrashTierG1 = 0,
    KiCrashTierG1Reduced,
    KiCrashTierG2,
    KiCrashTierG3,
    KiCrashTierSerialOnly
} KI_CRASH_TIER;

typedef struct _KI_CRASH_PROFILE
{
    KI_CRASH_MODE Mode;
    KI_CRASH_STYLE Style;
    KI_CRASH_LANGUAGE Language;
    ULONG Flags;
} KI_CRASH_PROFILE, *PKI_CRASH_PROFILE;

#define KI_CRASH_PROFILE_FORCE_TIER_MASK   0x0000000F
#define KI_CRASH_PROFILE_FORCE_TIER        0x00000010
#define KI_CRASH_PROFILE_RESOURCES_READY   0x00000020

typedef struct _KI_CRASH_DUMP_INFO
{
    KI_CRASH_DUMP_STATE State;
    KI_CRASH_DUMP_TYPE Type;
    ULONG Percent;
    NTSTATUS Status;
    CHAR Path[128];
} KI_CRASH_DUMP_INFO, *PKI_CRASH_DUMP_INFO;

#define KI_CRASH_RESTART_SOON   MAXULONG

typedef struct _KI_CRASH_REPORT
{
    ULONG Version;
    ULONG BugCheckCode;
    ULONG_PTR Parameters[4];
    PCSTR SymbolicName;
    CHAR HardErrorCaption[128];
    CHAR HardErrorMessage[256];

    KI_CRASH_MODULE_CONFIDENCE ModuleConfidence;
    CHAR ModuleName[64];
    ULONG_PTR ModuleOffset;

    CHAR ProcessName[16];
    ULONG_PTR ProcessId;
    ULONG_PTR ThreadId;
    ULONG Processor;
    ULONG ProcessorCount;
    KIRQL Irql;
    BOOLEAN DebuggerAttached;
    BOOLEAN DoubleFault;
    ULONG_PTR InstructionPointer;
    NTSTATUS ExceptionCode;
    ULONG_PTR ExceptionAddress;
    PKTRAP_FRAME TrapFrame;
    PCONTEXT Context;

    ULONG BuildNumber;
    ULONG LbiRevision;
    USHORT Architecture;
    ULONG64 IncidentHash;

    KI_CRASH_DUMP_INFO Dump;
    ULONG RestartSeconds; /* 0: not known to restart, KI_CRASH_RESTART_SOON: no number */
} KI_CRASH_REPORT, *PKI_CRASH_REPORT;
typedef const KI_CRASH_REPORT *PCKI_CRASH_REPORT;

extern KI_CRASH_REPORT KiCrashReport;
extern KI_CRASH_PROFILE KiCrashProfile;
extern KI_CRASH_TIER KiCrashTierCeiling;
extern BOOLEAN KiCrashTierForced;
extern ULONG64 KiCrashBootNonce;
extern ULONG KiCrashLbiBuild;

FORCEINLINE
ULONG
KiCrashIncidentTag(
    _In_ ULONG64 Hash)
{
    return (ULONG)((Hash ^ (Hash >> 16) ^ (Hash >> 32) ^ (Hash >> 48)) & 0xFFFF);
}

FORCEINLINE
ULONG
KiCrashIncidentBuild(
    _In_ const KI_CRASH_REPORT *Report)
{
    return Report->LbiRevision ? Report->LbiRevision : Report->BuildNumber;
}

PCSTR
NTAPI
KiCrashTierName(
    _In_ KI_CRASH_TIER Tier);

typedef enum _KI_CRASH_SURFACE_KIND
{
    KiCrashSurfaceNone = 0,
    KiCrashSurfaceLinear32,
    KiCrashSurfaceVga16,
    KiCrashSurfaceTextOnly
} KI_CRASH_SURFACE_KIND;

typedef
VOID
(NTAPI *PKI_CRASH_SURFACE_FLUSH)(
    _In_opt_ PVOID Context,
    _In_ ULONG Left,
    _In_ ULONG Top,
    _In_ ULONG Right,
    _In_ ULONG Bottom);

typedef struct _KI_CRASH_SURFACE
{
    KI_CRASH_SURFACE_KIND Kind;
    KI_CRASH_TIER Tier;
    PUCHAR Base;
    ULONG Stride;
    ULONG BitsPerPixel;
    ULONG Width;
    ULONG Height;
    ULONG Dpi;
    PKI_CRASH_SURFACE_FLUSH Flush;
    PVOID FlushContext;
} KI_CRASH_SURFACE, *PKI_CRASH_SURFACE;
typedef const KI_CRASH_SURFACE *PCKI_CRASH_SURFACE;

BOOLEAN
NTAPI
KiCrashRenderFrame(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE Surface);

VOID
NTAPI
KiCrashRenderProgress(
    _In_ PCKI_CRASH_REPORT Report,
    _In_ const KI_CRASH_PROFILE *Profile,
    _In_ PCKI_CRASH_SURFACE Surface);

VOID
NTAPI
KiCrashScreenProgress(
    _In_ KI_CRASH_DUMP_STATE State,
    _In_ ULONG Percent,
    _In_ NTSTATUS Status);
