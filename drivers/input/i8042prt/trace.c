/*
 * PROJECT:     LiberNT PS/2 controller driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test-only ring buffer of mouse traffic, dumped to the registry
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "i8042prt.h"

#define TRACE_ENTRIES 512
#define TRACE_MOUSE_BYTES 300
#define TRACE_PERIOD_MS 15000

typedef struct _I8042_TRACE_ENTRY
{
    ULONG Tick;
    UCHAR Kind;
    UCHAR A;
    UCHAR B;
    UCHAR Pad;
} I8042_TRACE_ENTRY;

static I8042_TRACE_ENTRY TraceRing[TRACE_ENTRIES];
static volatile LONG TraceCount;
static volatile LONG TraceMouse;
static LONG TraceDumped;
static KTIMER TraceTimer;
static KDPC TraceDpc;
static WORK_QUEUE_ITEM TraceWork;
static volatile LONG TraceWorkQueued;
static UNICODE_STRING TraceKey;
static WCHAR TraceKeyBuffer[260];

VOID
I8042Trace(
    IN UCHAR Kind,
    IN UCHAR A,
    IN UCHAR B)
{
    LONG Index;
    ULONG Slot;
    LARGE_INTEGER Tick;

    if (Kind == 'M' && InterlockedIncrement(&TraceMouse) > TRACE_MOUSE_BYTES)
        return;

    Index = InterlockedIncrement(&TraceCount) - 1;
    Slot = (ULONG)Index % TRACE_ENTRIES;
    KeQueryTickCount(&Tick);
    TraceRing[Slot].Tick = Tick.LowPart;
    TraceRing[Slot].Kind = Kind;
    TraceRing[Slot].A = A;
    TraceRing[Slot].B = B;
}

static VOID NTAPI
I8042TraceWorker(
    IN PVOID Context)
{
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Value = RTL_CONSTANT_STRING(L"TraceDump");
    HANDLE Key;
    LONG Count = TraceCount;
    ULONG Used, Start, Size, i;
    PUCHAR Buffer;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Context);

    if (Count != TraceDumped)
    {
        Used = min((ULONG)Count, TRACE_ENTRIES);
        Start = (ULONG)Count > TRACE_ENTRIES ? (ULONG)Count % TRACE_ENTRIES : 0;
        Size = sizeof(ULONG) + Used * sizeof(I8042_TRACE_ENTRY);
        Buffer = ExAllocatePoolWithTag(PagedPool, Size, I8042PRT_TAG);
        if (Buffer)
        {
            *(PULONG)Buffer = (ULONG)Count;
            for (i = 0; i < Used; i++)
                RtlCopyMemory(Buffer + sizeof(ULONG) + i * sizeof(I8042_TRACE_ENTRY),
                              &TraceRing[(Start + i) % TRACE_ENTRIES],
                              sizeof(I8042_TRACE_ENTRY));

            InitializeObjectAttributes(&Attributes, &TraceKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
            Status = ZwCreateKey(&Key, KEY_SET_VALUE, &Attributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
            if (NT_SUCCESS(Status))
            {
                ZwSetValueKey(Key, &Value, 0, REG_BINARY, Buffer, Size);
                ZwClose(Key);
                TraceDumped = Count;
            }
            ExFreePoolWithTag(Buffer, I8042PRT_TAG);
        }
    }
    InterlockedExchange(&TraceWorkQueued, 0);
}

static VOID NTAPI
I8042TraceDpc(
    IN PKDPC Dpc,
    IN PVOID Context,
    IN PVOID Arg1,
    IN PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    if (TraceCount != TraceDumped && InterlockedExchange(&TraceWorkQueued, 1) == 0)
        ExQueueWorkItem(&TraceWork, DelayedWorkQueue);
}

VOID
I8042TraceInit(
    IN PUNICODE_STRING RegistryPath)
{
    LARGE_INTEGER Due;

    RtlInitEmptyUnicodeString(&TraceKey, TraceKeyBuffer, sizeof(TraceKeyBuffer));
    RtlAppendUnicodeStringToString(&TraceKey, RegistryPath);
    RtlAppendUnicodeToString(&TraceKey, L"\\Parameters");

    ExInitializeWorkItem(&TraceWork, I8042TraceWorker, NULL);
    KeInitializeDpc(&TraceDpc, I8042TraceDpc, NULL);
    KeInitializeTimerEx(&TraceTimer, SynchronizationTimer);
    Due.QuadPart = -(LONGLONG)TRACE_PERIOD_MS * 10000;
    KeSetTimerEx(&TraceTimer, Due, TRACE_PERIOD_MS, &TraceDpc);
    I8042Trace('B', 0, 0);
}
