/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Timer wheel exports of netio.sys, called at DISPATCH_LEVEL under a spin lock
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <kmt_test.h>

#include "netio_rs.h"

typedef struct _TW_BUCKET
{
    LIST_ENTRY List;
    ULONG MinDue;
} TW_BUCKET;

typedef struct _TW_WHEEL
{
    ULONG Processed;
    ULONG Current;
    ULONG Hint;
    PLIST_ENTRY Cursor;
    USHORT Mask;
    USHORT TimersPerEntry;
    USHORT Version;
    USHORT Flags;
    ULONG EnumBucket;
    LIST_ENTRY EnumMarker;
    TW_BUCKET Buckets[ANYSIZE_ARRAY];
} TW_WHEEL, *PTW_WHEEL;

typedef struct _TW_ENTRY
{
    LIST_ENTRY Link;
    ULONG Due;
    ULONG Timers[ANYSIZE_ARRAY];
} TW_ENTRY, *PTW_ENTRY;

#define TW_BUCKETS 16

#ifdef _WIN64
C_ASSERT(FIELD_OFFSET(TW_WHEEL, Cursor) == 0x10);
C_ASSERT(FIELD_OFFSET(TW_WHEEL, Buckets) == 0x38);
C_ASSERT(FIELD_OFFSET(TW_ENTRY, Timers) == 0x14);
#else
C_ASSERT(FIELD_OFFSET(TW_WHEEL, Cursor) == 0x0C);
C_ASSERT(FIELD_OFFSET(TW_WHEEL, Buckets) == 0x24);
C_ASSERT(FIELD_OFFSET(TW_ENTRY, Timers) == 0x0C);
#endif

#define TWIMP(Ret, Name, Args) DECLSPEC_IMPORT Ret NTAPI Name Args
TWIMP(BOOLEAN, RtlInitializeTimerWheel, (PTW_WHEEL, USHORT, USHORT, ULONG, ULONG));
TWIMP(BOOLEAN, RtlInitializeTimerWheelEntry, (PTW_WHEEL, PTW_ENTRY, ULONG, BOOLEAN));
TWIMP(BOOLEAN, RtlIndicateTimerWheelEntryTimerStart, (PTW_WHEEL, PTW_ENTRY));
TWIMP(BOOLEAN, RtlCleanupTimerWheelEntry, (PTW_WHEEL, PTW_ENTRY, PBOOLEAN));
TWIMP(BOOLEAN, RtlUpdateCurrentTimerWheelTick, (PTW_WHEEL, ULONG));
TWIMP(PTW_ENTRY, RtlGetNextExpiredTimerWheelEntry, (PTW_WHEEL));
TWIMP(BOOLEAN, RtlReturnTimerWheelEntry, (PTW_WHEEL, PTW_ENTRY));
TWIMP(ULONG, RtlGetNextExpirationTimerWheelTick, (PTW_WHEEL));
TWIMP(BOOLEAN, RtlSuspendTimerWheel, (PTW_WHEEL));
TWIMP(BOOLEAN, RtlResumeTimerWheel, (PTW_WHEEL, ULONG));
TWIMP(BOOLEAN, RtlIsTimerWheelSuspended, (PTW_WHEEL));
TWIMP(BOOLEAN, RtlInitializeTimerWheelEnumeration, (PTW_WHEEL));
TWIMP(PTW_ENTRY, RtlEnumerateNextTimerWheelEntry, (PTW_WHEEL));
TWIMP(VOID, RtlEndTimerWheelEnumeration, (PTW_WHEEL));

static VOID
TwEntry(PTW_WHEEL W, PTW_ENTRY E)
{
    RtlZeroMemory(E, sizeof(*E));
    ok_eq_bool(RtlInitializeTimerWheelEntry(W, E, 0, FALSE), FALSE);
    ok_eq_pointer(E->Link.Flink, &E->Link);
}

static BOOLEAN
TwStart(PTW_WHEEL W, PTW_ENTRY E, ULONG Tick)
{
    E->Timers[0] = Tick;
    return RtlIndicateTimerWheelEntryTimerStart(W, E);
}

static VOID
TwBody(PTW_WHEEL W)
{
    TW_ENTRY A, B, C, D;
    PTW_ENTRY Got;
    BOOLEAN Changed;
    ULONG Count;

    /* Validation, state */
    ok_eq_bool(RtlInitializeTimerWheel(W, 3, 1, 1, 100), FALSE);
    ok_eq_bool(RtlInitializeTimerWheel(W, TW_BUCKETS, 0, 0, 100), FALSE);
    ok_eq_bool(RtlInitializeTimerWheel(W, TW_BUCKETS, 1, 1, 0), TRUE);
    ok_eq_ulong(W->Processed, 1UL);
    ok_eq_ulong(W->Current, 1UL);
    ok_eq_uint(W->Flags, 1);
    ok_eq_uint(W->Version, 1);
    ok_eq_bool(RtlInitializeTimerWheel(W, TW_BUCKETS, 1, 1, 100), TRUE);

    /* Hint and results */
    TwEntry(W, &A);
    TwEntry(W, &B);
    TwEntry(W, &C);
    ok_eq_bool(TwStart(W, &A, 120), TRUE);
    ok_eq_ulong(W->Hint, 120UL);
    ok_eq_ulong(A.Due, 120UL);
    ok_eq_bool(TwStart(W, &B, 130), FALSE);
    ok_eq_bool(TwStart(W, &C, 110), TRUE);
    ok_eq_ulong(RtlGetNextExpirationTimerWheelTick(W), 110UL);

    /* Suspend refused while queued */
    ok_eq_bool(RtlSuspendTimerWheel(W), FALSE);

    /* Expiry in insertion order, requeue and remove */
    ok_eq_bool(RtlUpdateCurrentTimerWheelTick(W, 120), TRUE);
    ok_eq_bool(RtlUpdateCurrentTimerWheelTick(W, 120), FALSE);
    Got = RtlGetNextExpiredTimerWheelEntry(W);
    ok_eq_pointer(Got, &C);
    C.Timers[0] = 0;
    ok_eq_bool(RtlReturnTimerWheelEntry(W, Got), TRUE);
    ok_eq_ulong(C.Due, 0UL);
    Got = RtlGetNextExpiredTimerWheelEntry(W);
    ok_eq_pointer(Got, &A);
    A.Timers[0] = 200;
    ok_eq_bool(RtlReturnTimerWheelEntry(W, Got), TRUE);
    ok_eq_ulong(A.Due, 200UL);
    ok_eq_pointer(RtlGetNextExpiredTimerWheelEntry(W), NULL);
    ok_eq_uint(W->Flags & 1, 1);
    ok_eq_bool(RtlReturnTimerWheelEntry(W, &C), FALSE);

    /* Cleanup and hint */
    ok_eq_bool(RtlCleanupTimerWheelEntry(W, &C, &Changed), FALSE);
    ok_eq_bool(Changed, FALSE);
    ok_eq_ulong(RtlGetNextExpirationTimerWheelTick(W), 130UL);
    ok_eq_bool(RtlCleanupTimerWheelEntry(W, &B, &Changed), TRUE);
    /* Whether the hint is reported changed is covered by the host tests of the rules */

    /* Enumeration */
    TwEntry(W, &D);
    TwStart(W, &D, 300);
    ok_eq_bool(RtlInitializeTimerWheelEnumeration(W), TRUE);
    ok_eq_bool(RtlInitializeTimerWheelEnumeration(W), FALSE);
    Count = 0;
    while ((Got = RtlEnumerateNextTimerWheelEntry(W)) != NULL)
    {
        ok(Got == &A || Got == &D, "unexpected entry %p\n", (PVOID)Got);
        Count++;
    }
    ok_eq_ulong(Count, 2UL);
    RtlEndTimerWheelEnumeration(W);
    ok_eq_pointer(W->EnumMarker.Flink, &W->EnumMarker);

    /* Remove everything, suspend and resume */
    RtlCleanupTimerWheelEntry(W, &A, &Changed);
    RtlCleanupTimerWheelEntry(W, &D, &Changed);
    ok_eq_bool(RtlSuspendTimerWheel(W), TRUE);
    ok_eq_bool(RtlIsTimerWheelSuspended(W), TRUE);
    ok_eq_bool(RtlResumeTimerWheel(W, 0), TRUE);
    ok_eq_ulong(W->Current, 1UL);
    ok_eq_bool(RtlResumeTimerWheel(W, 5), FALSE);
}

VOID
NetioRsTimerWheelTest(VOID)
{
    PTW_WHEEL W;
    KSPIN_LOCK Lock;
    KIRQL OldIrql;
    SIZE_T Size = FIELD_OFFSET(TW_WHEEL, Buckets) + sizeof(TW_BUCKET) * TW_BUCKETS;

    W = ExAllocatePoolWithTag(NonPagedPool, Size, 'wTsK');
    if (!skip(W != NULL, "no memory\n"))
    {
        KeInitializeSpinLock(&Lock);
        KeAcquireSpinLock(&Lock, &OldIrql);
        TwBody(W);
        KeReleaseSpinLock(&Lock, OldIrql);
        ExFreePoolWithTag(W, 'wTsK');
    }
}
