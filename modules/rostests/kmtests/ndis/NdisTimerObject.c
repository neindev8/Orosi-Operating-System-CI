/*
 * PROJECT:     Orosi kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     NDIS timer object tests
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#define NDIS60 1
#include <kmt_test.h>
#include <ndis.h>

typedef struct _TIMER_TEST
{
    KEVENT Entered;
    volatile LONG Leave;
    volatile LONG Calls;
} TIMER_TEST, *PTIMER_TEST;

static
VOID
NTAPI
TestTimerFunction(
    _In_ PVOID SystemSpecific1,
    _In_ PVOID FunctionContext,
    _In_ PVOID SystemSpecific2,
    _In_ PVOID SystemSpecific3)
{
    PTIMER_TEST Test = FunctionContext;
    ULONG Spins;

    UNREFERENCED_PARAMETER(SystemSpecific1);
    UNREFERENCED_PARAMETER(SystemSpecific2);
    UNREFERENCED_PARAMETER(SystemSpecific3);

    InterlockedIncrement(&Test->Calls);
    KeSetEvent(&Test->Entered, IO_NO_INCREMENT, FALSE);
    for (Spins = 0; !Test->Leave && Spins < 100000; Spins++)
        KeStallExecutionProcessor(10);
}

static
NDIS_HANDLE
AllocateTimer(
    _In_ PTIMER_TEST Test)
{
    NDIS_TIMER_CHARACTERISTICS Characteristics;
    NDIS_HANDLE Timer = NULL;
    NDIS_STATUS Status;

    KeInitializeEvent(&Test->Entered, SynchronizationEvent, FALSE);
    Test->Leave = 1;
    Test->Calls = 0;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_TIMER_CHARACTERISTICS;
    Characteristics.Header.Revision = 1;
    Characteristics.Header.Size = NDIS_SIZEOF_TIMER_CHARACTERISTICS_REVISION_1;
    Characteristics.AllocationTag = 'tTmK';
    Characteristics.TimerFunction = TestTimerFunction;
    Characteristics.FunctionContext = Test;
    Status = NdisAllocateTimerObject(NULL, &Characteristics, &Timer);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    return Timer;
}

static
VOID
FreeTimer(
    _In_ NDIS_HANDLE Timer,
    _In_ KIRQL Irql)
{
    KIRQL OldIrql;

    KeRaiseIrql(Irql, &OldIrql);
    NdisFreeTimerObject(Timer);
    ok_eq_uint(KeGetCurrentIrql(), Irql);
    KeLowerIrql(OldIrql);
}

static
VOID
TestFree(
    _In_ KIRQL Irql)
{
    TIMER_TEST Test;
    NDIS_HANDLE Timer;
    LARGE_INTEGER Due, Delay;

    /* Never set */
    Timer = AllocateTimer(&Test);
    if (skip(Timer != NULL, "No timer\n"))
        return;
    FreeTimer(Timer, Irql);
    ok_eq_long(Test.Calls, 0);

    /* Waiting to expire */
    Timer = AllocateTimer(&Test);
    if (skip(Timer != NULL, "No timer\n"))
        return;
    Due.QuadPart = -500 * 10000LL;
    ok_eq_bool(NdisSetTimerObject(Timer, Due, 0, NULL), FALSE);
    FreeTimer(Timer, Irql);
    Delay.QuadPart = -700 * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok_eq_long(Test.Calls, 0);

    /* Expired */
    Timer = AllocateTimer(&Test);
    if (skip(Timer != NULL, "No timer\n"))
        return;
    Due.QuadPart = -10000LL;
    ok_eq_bool(NdisSetTimerObject(Timer, Due, 0, NULL), FALSE);
    KeWaitForSingleObject(&Test.Entered, Executive, KernelMode, FALSE, NULL);
    FreeTimer(Timer, Irql);
    ok_eq_long(Test.Calls, 1);
    Delay.QuadPart = -50 * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
}

/* Freed at DISPATCH_LEVEL on one processor while its function runs on another one */
static
VOID
TestFreeWhileRunning(VOID)
{
    TIMER_TEST Test;
    NDIS_HANDLE Timer;
    LARGE_INTEGER Due, Delay;
    KAFFINITY OldAffinity;

    if (skip(KeNumberProcessors > 1, "Needs two processors\n"))
        return;

    Timer = AllocateTimer(&Test);
    if (skip(Timer != NULL, "No timer\n"))
        return;
    Test.Leave = 0;
    OldAffinity = KeSetSystemAffinityThreadEx(1);
    Due.QuadPart = -10000LL;
    NdisSetTimerObject(Timer, Due, 0, NULL);
    KeSetSystemAffinityThreadEx(2);
    KeWaitForSingleObject(&Test.Entered, Executive, KernelMode, FALSE, NULL);
    FreeTimer(Timer, DISPATCH_LEVEL);
    Test.Leave = 1;
    KeRevertToUserAffinityThreadEx(OldAffinity);
    Delay.QuadPart = -100 * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok_eq_long(Test.Calls, 1);
}

START_TEST(NdisTimerObject)
{
    ULONG Round;

    for (Round = 0; Round < 3; Round++)
    {
        TestFree(PASSIVE_LEVEL);
        TestFree(DISPATCH_LEVEL);
        TestFreeWhileRunning();
    }
}
