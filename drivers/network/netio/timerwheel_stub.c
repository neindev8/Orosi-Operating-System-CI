/*
 * PROJECT:     Orosi netio.sys
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Timer wheel exports of a build without the Rust part
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <ntddk.h>

/* The wheel is implemented in timerwheel-rs; without it every export reports failure. */

BOOLEAN NTAPI RtlInitializeTimerWheel(PVOID Wheel, USHORT Slots, USHORT TimersPerEntry, ULONG_PTR Reserved, ULONG StartTick)
{
    return FALSE;
}

BOOLEAN NTAPI RtlInitializeTimerWheelEntry(PVOID Wheel, PVOID Entry, ULONG DueTick, BOOLEAN Insert)
{
    return FALSE;
}

VOID NTAPI RtlCleanupTimerWheel(PVOID Wheel)
{
}

BOOLEAN NTAPI RtlIsTimerWheelSuspended(PVOID Wheel)
{
    return FALSE;
}

BOOLEAN NTAPI RtlSuspendTimerWheel(PVOID Wheel)
{
    return FALSE;
}

BOOLEAN NTAPI RtlResumeTimerWheel(PVOID Wheel, ULONG Tick)
{
    return FALSE;
}

BOOLEAN NTAPI RtlUpdateCurrentTimerWheelTick(PVOID Wheel, ULONG Tick)
{
    return FALSE;
}

ULONG NTAPI RtlGetNextExpirationTimerWheelTick(PVOID Wheel)
{
    return 0;
}

PVOID NTAPI RtlGetNextExpiredTimerWheelEntry(PVOID Wheel)
{
    return NULL;
}

BOOLEAN NTAPI RtlIndicateTimerWheelEntryTimerStart(PVOID Wheel, PVOID Entry)
{
    return FALSE;
}

BOOLEAN NTAPI RtlReturnTimerWheelEntry(PVOID Wheel, PVOID Entry)
{
    return FALSE;
}

BOOLEAN NTAPI RtlCleanupTimerWheelEntry(PVOID Wheel, PVOID Entry, PBOOLEAN NextExpirationChanged)
{
    if (NextExpirationChanged)
        *NextExpirationChanged = FALSE;
    return FALSE;
}

BOOLEAN NTAPI RtlInitializeTimerWheelEnumeration(PVOID Wheel)
{
    return FALSE;
}

PVOID NTAPI RtlEnumerateNextTimerWheelEntry(PVOID Wheel)
{
    return NULL;
}

VOID NTAPI RtlEndTimerWheelEnumeration(PVOID Wheel)
{
}
