/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WFP pended classifications and pended operations
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 *
 * The state of every pended context lives in the wfp-pend Rust crate (pend-rs), which is called
 * with WfpPendLock held and never touches anything but the table. This file owns the table
 * memory, the lock, the waiter events and the Fwps* exports.
 *
 * Waiter protocol: the engine side that applies a verdict attaches a waiter (a
 * WFP_SHIM_PEND_WAITER: an event to signal, or a notification routine for the asynchronous
 * outbound connect; none for the inbound SYN path, which polls on retransmission). Completion and
 * cancellation get the waiter from the crate and signal or notify it while still holding
 * WfpPendLock; the waiter reads the outcome and detaches under the same lock, so it cannot go
 * away between the two.
 */

#include "wfp.h"

#define NDEBUG
#include <reactos/debug.h>

#define WFP_PEND_CAPACITY 1024

/* The wfp-pend crate (pend-rs/src/lib.rs) */
SIZE_T __cdecl wfp_pend_table_bytes(UINT32 Capacity);
VOID __cdecl wfp_pend_init(PUCHAR Table, UINT32 Capacity);
UINT64 __cdecl wfp_pend_acquire(PUCHAR Table, const WFP_PEND_KEY *Key);
INT32 __cdecl wfp_pend_classify(PUCHAR Table, UINT64 Handle, UINT64 Now, UINT64 Timeout);
UINT64 __cdecl wfp_pend_operation(PUCHAR Table, const WFP_PEND_KEY *Key, UINT64 Now, UINT64 Timeout);
INT32 __cdecl wfp_pend_attach_waiter(PUCHAR Table, UINT64 Handle, ULONG_PTR Waiter);
INT32 __cdecl wfp_pend_complete(PUCHAR Table, UINT64 Handle, UCHAR Kind, UINT32 Action, UINT32 Rights, ULONG_PTR *Waiter);
INT32 __cdecl wfp_pend_release(PUCHAR Table, UINT64 Handle);
INT32 __cdecl wfp_pend_result(PUCHAR Table, UINT64 Handle, UINT64 Now, UINT32 *Action, UINT32 *Rights, UCHAR *Reason);
INT32 __cdecl wfp_pend_detach_waiter(PUCHAR Table, UINT64 Handle);
UINT32 __cdecl wfp_pend_cancel(PUCHAR Table, UINT32 Selector, UINT64 Id, ULONG_PTR *Waiters, UINT32 Max);
UINT64 __cdecl wfp_pend_find(PUCHAR Table, UINT64 EndpointId, UINT64 FlowKey, UINT16 LayerId);
UINT32 __cdecl wfp_pend_layer(PUCHAR Table, UINT64 Handle);
UINT32 __cdecl wfp_pend_used(PUCHAR Table);
UINT32 __cdecl wfp_pend_compact(UINT64 Handle);
UINT64 __cdecl wfp_pend_expand(PUCHAR Table, UINT32 Compact);

#ifdef WFP_PEND_NO_RUST
/* Built without the Rust part (a diagnostic build, or an architecture the crate does not support):
   the table is never created, so every Fwps* pend call fails or is a no-op. These stand-ins only
   satisfy the linker and are never reached. */
SIZE_T __cdecl wfp_pend_table_bytes(UINT32 Capacity) { UNREFERENCED_PARAMETER(Capacity); return 0; }
VOID __cdecl wfp_pend_init(PUCHAR Table, UINT32 Capacity) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Capacity); }
UINT64 __cdecl wfp_pend_acquire(PUCHAR Table, const WFP_PEND_KEY *Key) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Key); return 0; }
INT32 __cdecl wfp_pend_classify(PUCHAR Table, UINT64 Handle, UINT64 Now, UINT64 Timeout) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); UNREFERENCED_PARAMETER(Now); UNREFERENCED_PARAMETER(Timeout); return STATUS_NOT_SUPPORTED; }
UINT64 __cdecl wfp_pend_operation(PUCHAR Table, const WFP_PEND_KEY *Key, UINT64 Now, UINT64 Timeout) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Key); UNREFERENCED_PARAMETER(Now); UNREFERENCED_PARAMETER(Timeout); return 0; }
INT32 __cdecl wfp_pend_attach_waiter(PUCHAR Table, UINT64 Handle, ULONG_PTR Waiter) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); UNREFERENCED_PARAMETER(Waiter); return STATUS_NOT_SUPPORTED; }
INT32 __cdecl wfp_pend_complete(PUCHAR Table, UINT64 Handle, UCHAR Kind, UINT32 Action, UINT32 Rights, ULONG_PTR *Waiter) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); UNREFERENCED_PARAMETER(Kind); UNREFERENCED_PARAMETER(Action); UNREFERENCED_PARAMETER(Rights); if (Waiter) *Waiter = 0; return STATUS_NOT_SUPPORTED; }
INT32 __cdecl wfp_pend_release(PUCHAR Table, UINT64 Handle) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); return STATUS_NOT_SUPPORTED; }
INT32 __cdecl wfp_pend_result(PUCHAR Table, UINT64 Handle, UINT64 Now, UINT32 *Action, UINT32 *Rights, UCHAR *Reason) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); UNREFERENCED_PARAMETER(Now); UNREFERENCED_PARAMETER(Action); UNREFERENCED_PARAMETER(Rights); UNREFERENCED_PARAMETER(Reason); return STATUS_NOT_SUPPORTED; }
INT32 __cdecl wfp_pend_detach_waiter(PUCHAR Table, UINT64 Handle) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); return STATUS_NOT_SUPPORTED; }
UINT32 __cdecl wfp_pend_cancel(PUCHAR Table, UINT32 Selector, UINT64 Id, ULONG_PTR *Waiters, UINT32 Max) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Selector); UNREFERENCED_PARAMETER(Id); UNREFERENCED_PARAMETER(Waiters); UNREFERENCED_PARAMETER(Max); return 0; }
UINT64 __cdecl wfp_pend_find(PUCHAR Table, UINT64 EndpointId, UINT64 FlowKey, UINT16 LayerId) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(EndpointId); UNREFERENCED_PARAMETER(FlowKey); UNREFERENCED_PARAMETER(LayerId); return 0; }
UINT32 __cdecl wfp_pend_layer(PUCHAR Table, UINT64 Handle) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Handle); return 0xFFFF; }
UINT32 __cdecl wfp_pend_used(PUCHAR Table) { UNREFERENCED_PARAMETER(Table); return 0; }
UINT32 __cdecl wfp_pend_compact(UINT64 Handle) { UNREFERENCED_PARAMETER(Handle); return 0; }
UINT64 __cdecl wfp_pend_expand(PUCHAR Table, UINT32 Compact) { UNREFERENCED_PARAMETER(Table); UNREFERENCED_PARAMETER(Compact); return 0; }
#endif

#define WFP_PEND_KIND_CLASSIFY  1
#define WFP_PEND_KIND_OPERATION 2
#define WFP_PEND_CANCEL_BY_ENDPOINT 1
#define WFP_PEND_CANCEL_BY_CALLOUT  2
#define WFP_PEND_ACTION_REAUTHORIZE 0xFFFFFFFF

static PUCHAR WfpPendTable;
static KSPIN_LOCK WfpPendLock;

/* Deadline for a pended context, in 100 ns units; 0 = none. Windows behaviour is still to be
   measured; until then no context completes on time alone, only on teardown or unload. */
static UINT64 WfpPendTimeout;

/* Called by the crate's panic handler; unreachable in a build that passed the FORBID_PANIC gate */
DECLSPEC_NORETURN
VOID
__cdecl
WfpPendFatalStop(
    _In_reads_bytes_opt_(FileLength) const UCHAR *File,
    _In_ SIZE_T FileLength,
    _In_ ULONG Line)
{
    KeBugCheckEx(0x4C524D00, 0x10, (ULONG_PTR)File, (ULONG_PTR)FileLength, Line);
}

static
UINT64
WfpPendNow(VOID)
{
    return KeQueryInterruptTime();
}

NTSTATUS
WfpPendInitialize(VOID)
{
    SIZE_T Bytes = wfp_pend_table_bytes(WFP_PEND_CAPACITY);
    PUCHAR Table;

    KeInitializeSpinLock(&WfpPendLock);
#ifdef WFP_PEND_NO_RUST
    UNREFERENCED_PARAMETER(Bytes);
    UNREFERENCED_PARAMETER(Table);
    return STATUS_NOT_SUPPORTED;
#endif
    Table = ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, WFP_TAG);
    if (Table == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Table, Bytes);
    wfp_pend_init(Table, WFP_PEND_CAPACITY);
    WfpPendTable = Table;
    return STATUS_SUCCESS;
}

static
BOOLEAN
WfpPendLayerCanPend(
    _In_ UINT32 LayerId)
{
    /* The layers whose caller in tcpip can wait for (outbound connect) or absorb and
       reauthorize on retransmission (inbound SYN) a pended verdict */
    return LayerId == FWPS_LAYER_ALE_AUTH_CONNECT_V4 ||
           LayerId == FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V4;
}

static
PWFP_CLASSIFY_CONTEXT
WfpPendContext(
    _In_opt_ PVOID ClassifyContext)
{
    PWFP_CLASSIFY_CONTEXT Context = ClassifyContext;

    if (Context == NULL || Context->Magic != WFP_CLASSIFY_CONTEXT_MAGIC)
    {
        return NULL;
    }
    return Context;
}

static
VOID
WfpPendKeyFromContext(
    _In_ const WFP_CLASSIFY_CONTEXT *Context,
    _Out_ PWFP_PEND_KEY Key)
{
    RtlZeroMemory(Key, sizeof(*Key));
    Key->EndpointId = Context->EndpointId;
    Key->FlowKey = Context->FlowKey;
    Key->FilterId = Context->FilterId;
    Key->CalloutId = Context->CalloutId;
    Key->LayerId = Context->LayerId;
}

static
VOID
WfpPendSignal(
    _In_ ULONG_PTR Waiter)
{
    PWFP_SHIM_PEND_WAITER Entry = (PWFP_SHIM_PEND_WAITER)Waiter;

    /* WfpPendLock is held: the waiter cannot have detached */
    if (Entry == NULL)
    {
        return;
    }
    if (Entry->Notify != NULL)
    {
        Entry->Notify(Entry->Context);
    }
    else
    {
        KeSetEvent(&Entry->Event, IO_NO_INCREMENT, FALSE);
    }
}

NTSTATUS
NTAPI
FwpsAcquireClassifyHandle0(
    _In_ void *classifyContext,
    _In_ UINT32 flags,
    _Out_ UINT64 *classifyHandle)
{
    PWFP_CLASSIFY_CONTEXT Context = WfpPendContext(classifyContext);
    WFP_PEND_KEY Key;
    KIRQL OldIrql;
    UINT64 Handle;

    if (classifyHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *classifyHandle = 0;
    if (Context == NULL || flags != 0 || WfpPendTable == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Context->Handle != 0)
    {
        /* One pended context per classify */
        return STATUS_FWP_CANNOT_PEND;
    }

    WfpPendKeyFromContext(Context, &Key);
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    Handle = wfp_pend_acquire(WfpPendTable, &Key);
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
    if (Handle == 0)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Context->Handle = Handle;
    Context->PendKind = WFP_PEND_KIND_CLASSIFY;
    *classifyHandle = Handle;
    return STATUS_SUCCESS;
}

VOID
NTAPI
FwpsReleaseClassifyHandle0(
    _In_ UINT64 classifyHandle)
{
    KIRQL OldIrql;

    if (WfpPendTable == NULL)
    {
        return;
    }
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    wfp_pend_release(WfpPendTable, classifyHandle);
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
}

NTSTATUS
NTAPI
FwpsPendClassify0(
    _In_ UINT64 classifyHandle,
    _In_ UINT64 filterId,
    _In_ UINT32 flags,
    _Inout_ FWPS_CLASSIFY_OUT0 *classifyOut)
{
    NTSTATUS Status;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(filterId);

    if (classifyOut == NULL || flags != 0 || WfpPendTable == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    if (!WfpPendLayerCanPend(wfp_pend_layer(WfpPendTable, classifyHandle)))
    {
        Status = wfp_pend_layer(WfpPendTable, classifyHandle) == 0xFFFF ? STATUS_INVALID_HANDLE : STATUS_FWP_CANNOT_PEND;
    }
    else
    {
        Status = wfp_pend_classify(WfpPendTable, classifyHandle, WfpPendNow(), WfpPendTimeout);
    }
    KeReleaseSpinLock(&WfpPendLock, OldIrql);

    if (NT_SUCCESS(Status))
    {
        classifyOut->actionType = FWP_ACTION_BLOCK;
        classifyOut->flags |= FWPS_CLASSIFY_OUT_FLAG_ABSORB;
    }
    return Status;
}

VOID
NTAPI
FwpsCompleteClassify0(
    _In_ UINT64 classifyHandle,
    _In_ UINT32 flags,
    _In_opt_ const FWPS_CLASSIFY_OUT0 *classifyOut)
{
    ULONG_PTR Waiter;
    UINT32 Action, Rights;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(flags);

    if (WfpPendTable == NULL)
    {
        return;
    }

    /* Without a verdict the engine reauthorizes, and the callout decides then */
    if (classifyOut != NULL &&
        (classifyOut->actionType == FWP_ACTION_PERMIT || classifyOut->actionType == FWP_ACTION_BLOCK))
    {
        Action = classifyOut->actionType;
        Rights = classifyOut->rights;
    }
    else
    {
        Action = WFP_PEND_ACTION_REAUTHORIZE;
        Rights = 0;
    }

    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    if (wfp_pend_complete(WfpPendTable, classifyHandle, WFP_PEND_KIND_CLASSIFY, Action, Rights, &Waiter) == STATUS_SUCCESS)
    {
        WfpPendSignal(Waiter);
    }
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
}

NTSTATUS
NTAPI
FwpsPendOperation0(
    _In_ HANDLE completionHandle,
    _Out_ HANDLE *completionContext)
{
    PWFP_CLASSIFY_CONTEXT Context = WfpPendContext(completionHandle);
    WFP_PEND_KEY Key;
    KIRQL OldIrql;
    UINT64 Handle;

    if (completionContext == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *completionContext = NULL;
    if (Context == NULL || WfpPendTable == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Context->CanPend || !WfpPendLayerCanPend(Context->LayerId) || Context->Handle != 0)
    {
        return STATUS_FWP_CANNOT_PEND;
    }

    WfpPendKeyFromContext(Context, &Key);
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    Handle = wfp_pend_operation(WfpPendTable, &Key, WfpPendNow(), WfpPendTimeout);
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
    if (Handle == 0)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Context->Handle = Handle;
    Context->PendKind = WFP_PEND_KIND_OPERATION;
#ifdef _WIN64
    *completionContext = (HANDLE)(ULONG_PTR)Handle;
#else
    /* A 32-bit HANDLE holds the compact form (16 bits of generation), expanded on completion */
    *completionContext = (HANDLE)(ULONG_PTR)wfp_pend_compact(Handle);
#endif
    return STATUS_SUCCESS;
}

VOID
NTAPI
FwpsCompleteOperation0(
    _In_ HANDLE completionContext,
    _In_opt_ PNET_BUFFER_LIST netBufferList)
{
    ULONG_PTR Waiter;
    UINT64 Handle;
    KIRQL OldIrql;

    /* The absorbed packet is not reinjected: the operation is reauthorized when it is attempted
       again (the outbound connect waits for this; an inbound SYN is retransmitted by the peer).
       The net buffer list stays the caller's. */
    UNREFERENCED_PARAMETER(netBufferList);

    if (WfpPendTable == NULL)
    {
        return;
    }
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
#ifdef _WIN64
    Handle = (UINT64)(ULONG_PTR)completionContext;
#else
    Handle = wfp_pend_expand(WfpPendTable, (UINT32)(ULONG_PTR)completionContext);
#endif
    if (wfp_pend_complete(WfpPendTable, Handle, WFP_PEND_KIND_OPERATION,
                          WFP_PEND_ACTION_REAUTHORIZE, 0, &Waiter) == STATUS_SUCCESS)
    {
        WfpPendSignal(Waiter);
    }
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
}

BOOLEAN
WfpPendIsPended(
    _In_ const WFP_CLASSIFY_CONTEXT *Context)
{
    INT32 Result;
    KIRQL OldIrql;

    if (Context->Handle == 0 || WfpPendTable == NULL)
    {
        return FALSE;
    }
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    Result = wfp_pend_result(WfpPendTable, Context->Handle, WfpPendNow(), NULL, NULL, NULL);
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
    /* Acquired but never pended reads as STATUS_INVALID_DEVICE_STATE; a dead handle as invalid */
    return Result == STATUS_PENDING || Result == STATUS_SUCCESS || Result == STATUS_CANCELLED;
}

WFP_PEND_OUTCOME
WfpPendWait(
    _In_ UINT64 Handle,
    _In_ BOOLEAN CanWait,
    _Out_ PUINT32 Action)
{
    WFP_SHIM_PEND_WAITER Waiter;
    WFP_PEND_OUTCOME Outcome;
    UINT32 Rights;
    UCHAR Reason = 0;
    INT32 Result;
    KIRQL OldIrql;

    *Action = FWP_ACTION_BLOCK;
    if (WfpPendTable == NULL)
    {
        return WfpPendCancelled;
    }

    if (CanWait)
    {
        ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
        KeInitializeEvent(&Waiter.Event, NotificationEvent, FALSE);
        Waiter.Notify = NULL;
        Waiter.Context = NULL;
    }

    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    /* Inbound polling: the waiter may already be attached from the first SYN */
    Result = wfp_pend_attach_waiter(WfpPendTable, Handle, CanWait ? (ULONG_PTR)&Waiter : 0);
    if (CanWait && Result != STATUS_SUCCESS)
    {
        /* Nobody would signal this event (stale handle, or another waiter holds the context):
           fail closed now instead of waiting forever. The waiter hold is not ours to detach. */
        KeReleaseSpinLock(&WfpPendLock, OldIrql);
        return WfpPendCancelled;
    }
    for (;;)
    {
        Result = wfp_pend_result(WfpPendTable, Handle, WfpPendNow(), Action, &Rights, &Reason);
        if (Result != STATUS_PENDING || !CanWait)
        {
            break;
        }
        KeClearEvent(&Waiter.Event);
        KeReleaseSpinLock(&WfpPendLock, OldIrql);
        if (WfpPendTimeout != 0)
        {
            LARGE_INTEGER Timeout;

            /* Re-check periodically: the crate cancels a context once its deadline passes */
            Timeout.QuadPart = -(LONGLONG)min(WfpPendTimeout, 10000000ULL);
            KeWaitForSingleObject(&Waiter.Event, Executive, KernelMode, FALSE, &Timeout);
        }
        else
        {
            KeWaitForSingleObject(&Waiter.Event, Executive, KernelMode, FALSE, NULL);
        }
        KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    }

    switch (Result)
    {
        case STATUS_SUCCESS:
            Outcome = (*Action == WFP_PEND_ACTION_REAUTHORIZE) ? WfpPendReauthorize :
                      (*Action == FWP_ACTION_PERMIT) ? WfpPendPermit : WfpPendBlock;
            break;
        case STATUS_PENDING:
            Outcome = WfpPendStillPending;
            break;
        default:
            /* Cancelled (endpoint closed, callout unregistered, deadline) or gone: fail closed */
            Outcome = WfpPendCancelled;
            break;
    }
    if (Outcome != WfpPendStillPending)
    {
        wfp_pend_detach_waiter(WfpPendTable, Handle);
    }
    KeReleaseSpinLock(&WfpPendLock, OldIrql);

    if (Outcome == WfpPendCancelled)
    {
        DPRINT("WFP: pended context %I64x cancelled (reason %u): blocked\n", Handle, Reason);
    }
    return Outcome;
}

/* Attaches an asynchronous waiter: TRUE means it is signalled or notified exactly once, now if the
   context has already left the pended state */
BOOLEAN
WfpPendAttach(
    _In_ UINT64 Handle,
    _In_ PWFP_SHIM_PEND_WAITER Waiter)
{
    UINT32 Action, Rights;
    UCHAR Reason = 0;
    KIRQL OldIrql;

    if (WfpPendTable == NULL)
    {
        return FALSE;
    }

    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    if (wfp_pend_attach_waiter(WfpPendTable, Handle, (ULONG_PTR)Waiter) != STATUS_SUCCESS)
    {
        KeReleaseSpinLock(&WfpPendLock, OldIrql);
        return FALSE;
    }
    if (wfp_pend_result(WfpPendTable, Handle, WfpPendNow(), &Action, &Rights, &Reason) != STATUS_PENDING)
    {
        /* Completed or cancelled before the waiter came: no later signal would reach it */
        WfpPendSignal((ULONG_PTR)Waiter);
    }
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
    return TRUE;
}

UINT64
WfpPendFindInbound(
    _In_ UINT64 EndpointId,
    _In_ UINT64 FlowKey,
    _In_ UINT16 LayerId)
{
    UINT64 Handle;
    KIRQL OldIrql;

    if (WfpPendTable == NULL)
    {
        return 0;
    }
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    Handle = wfp_pend_find(WfpPendTable, EndpointId, FlowKey, LayerId);
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
    return Handle;
}

static
VOID
WfpPendCancel(
    _In_ UINT32 Selector,
    _In_ UINT64 Id)
{
    ULONG_PTR Waiters[16];
    UINT32 Count, Index;
    KIRQL OldIrql;

    if (WfpPendTable == NULL)
    {
        return;
    }
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    do
    {
        Count = wfp_pend_cancel(WfpPendTable, Selector, Id, Waiters, RTL_NUMBER_OF(Waiters));
        for (Index = 0; Index < Count; Index++)
        {
            WfpPendSignal(Waiters[Index]);
        }
    } while (Count == RTL_NUMBER_OF(Waiters));
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
}

VOID
WfpPendCancelEndpoint(
    _In_ UINT64 EndpointId)
{
    WfpPendCancel(WFP_PEND_CANCEL_BY_ENDPOINT, EndpointId);
}

VOID
WfpPendCancelCallout(
    _In_ UINT32 CalloutId)
{
    WfpPendCancel(WFP_PEND_CANCEL_BY_CALLOUT, CalloutId);
}

ULONG
WfpPendUsed(VOID)
{
    ULONG Used;
    KIRQL OldIrql;

    if (WfpPendTable == NULL)
    {
        return 0;
    }
    KeAcquireSpinLock(&WfpPendLock, &OldIrql);
    Used = wfp_pend_used(WfpPendTable);
    KeReleaseSpinLock(&WfpPendLock, OldIrql);
    return Used;
}
